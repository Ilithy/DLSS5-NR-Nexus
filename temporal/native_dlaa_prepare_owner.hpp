/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include "../temporal_client.hpp"
#include "native_dlaa_present_dx12.hpp"

namespace renodx::addons::dlss5::native_dlaa {

// Preparation records official one-time model setup into a private DIRECT
// list. Only the existing owner consumes the result on the exact same queue.
class PreparedFeatureOwnerDx12 {
  struct Work {
    std::shared_ptr<void> lifetime;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    ConfigurationDx12 configuration;
    RuntimeDx12* runtime = nullptr;
    ContextDx12* context = nullptr;
    Status status{.result = Result::BUSY, .reason = "feature_preparation_pending"};
    std::atomic_bool finished{false};
    std::atomic_bool retiring{false};
    bool unresolved = false;
    bool recorded = false;
    bool submitted = false;
    bool unproven = false;
  };
  static constexpr uint64_t PREPARATION_RECORDING = UINT64_MAX;
  std::shared_ptr<Work> work_;

  static void Record(Work* work) noexcept {
    try {
      auto* device = work->runtime->device.Get();
      auto hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&work->allocator));
      if (SUCCEEDED(hr)) {
        hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, work->allocator.Get(), nullptr,
                                       IID_PPV_ARGS(&work->commands));
      }
      // Prepare and bind through the SDK's recording device. Only the
      // native list and a queue-side fence go to the actual DIRECT queue.
      Microsoft::WRL::ComPtr<ID3D12Device> queue_device;
      if (SUCCEEDED(hr)) hr = work->queue->GetDevice(IID_PPV_ARGS(&queue_device));
      if (SUCCEEDED(hr)) hr = queue_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&work->fence));
      if (FAILED(hr)) {
        work->status = {.hresult = hr, .reason = "feature_preparation_recording_unavailable"};
        return;
      }
      while (!work->retiring.load(std::memory_order_acquire)) {
        work->status = ContextDx12::Create(work->runtime, work->configuration, &work->context,
            ContextDx12::ScratchAllocation::DEFER_TO_OWNER);
        if (work->status.result != Result::BUSY) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
      }
      if (work->context == nullptr || work->retiring.load(std::memory_order_acquire)) return;

      work->status = work->context->AllocateScratch();
      if (work->status.result != Result::READY) {
        // Nothing was recorded. Release the SDK parameters without waiting for
        // the output to close, but keep ownership if retirement takes over.
        while (!work->retiring.load(std::memory_order_acquire)) {
          const auto retired = ContextDx12::Destroy(&work->context);
          if (retired.result == Result::RELEASE_FAILED) work->status = retired;
          if (retired.result != Result::BUSY) break;
          std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        return;
      }

      while (!work->retiring.load(std::memory_order_acquire)) {
        const auto result = work->context->PrepareFeature({.commands = work->commands.Get(), .queue = work->queue.Get(),
                                                           .allocator = work->allocator.Get(), .recording = PREPARATION_RECORDING});
        work->status = result.status;
        work->unresolved = result.needs_resolution;
        if (result.status.result != Result::BUSY) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
      }
      const auto closed = work->commands->Close();
      if (FAILED(closed)) {
        work->status = {.hresult = closed, .reason = "feature_preparation_recording_close_failed"};
      }
      work->recorded = (work->status.result == Result::READY && work->unresolved && SUCCEEDED(closed));
    } catch (...) {
      work->status = {.result = Result::FAILED, .reason = "feature_preparation_recording_failed"};
    }
  }

 public:
  Status Start(RuntimeDx12* runtime, const ConfigurationDx12& shape,
               ID3D12CommandQueue* queue, const std::shared_ptr<void>& lifetime) {
    if (runtime == nullptr || lifetime == nullptr || shape.width == 0 || shape.height == 0 || !runtime->Owns(queue)
        || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
      return {.result = Result::UNSUPPORTED, .reason = "feature_preparation_source_unavailable"};
    }
    if (work_ != nullptr) return Read();

    try {
      auto work = std::make_shared<Work>();
      work->lifetime = lifetime;
      work->queue = queue;
      work->configuration = shape;
      work->runtime = runtime;
      std::thread worker([work] {
        Record(work.get());
        work->finished.store(true, std::memory_order_release);
      });
      worker.detach();
      work_ = std::move(work);
    } catch (...) {
      return {.result = Result::FAILED, .reason = "feature_preparation_worker_unavailable"};
    }
    return Read();
  }

  Status Read() const noexcept {
    return (work_ != nullptr && work_->finished.load(std::memory_order_acquire)
                ? work_->status : Status{.result = Result::BUSY, .reason = "feature_preparation_pending"});
  }

  bool Matches(RuntimeDx12* runtime, const ConfigurationDx12& configuration, ID3D12CommandQueue* queue) const noexcept {
    return work_ == nullptr || (work_->runtime == runtime && work_->configuration == configuration && work_->queue.Get() == queue);
  }

  Status Submit(ID3D12CommandQueue* queue) {
    auto* work = work_.get();
    if (work == nullptr || !work->finished.load(std::memory_order_acquire)) return Read();
    if (work->retiring.load(std::memory_order_acquire) || work->queue.Get() != queue) {
      return {.result = Result::BUSY, .reason = "feature_preparation_queue_changed"};
    }
    if (!work->recorded || work->submitted || work->unproven) return work->status;

    temporal_backend::client::ExecuteSceneEditDx12(queue, work->commands.Get());
    const auto hr = queue->Signal(work->fence.Get(), 1);
    // After Execute, a failed Signal is not an abandoned recording. Keep
    // the list, the actual session and any unresolved references together.
    if (FAILED(hr) || !work->context->CommitPreparation(PREPARATION_RECORDING, work->commands.Get(), queue, work->fence.Get(), 1)) {
      work->unproven = true;
      return work->status = {.result = Result::FAILED, .hresult = hr, .reason = "feature_preparation_submission_unconfirmed"};
    }
    work->submitted = true;
    work->unresolved = false;
    return work->status;
  }

  ContextDx12** CompletedFeature() noexcept {
    // ContextDx12 owns allocator/list/fence use once committed. Moving the
    // pointer consumes it without changing the prepared frame history.
    return (work_ != nullptr && work_->finished.load(std::memory_order_acquire) && work_->submitted ? &work_->context : nullptr);
  }

  bool AcknowledgeTransfer() noexcept {
    if (work_ == nullptr || !work_->submitted || work_->context != nullptr) return false;
    work_.reset();
    return true;
  }

  Status Retire() {
    const Status ready{.result = Result::READY, .sdk = NVSDK_NGX_Result_Success};
    if (work_ == nullptr) return ready;
    auto& work = *work_;
    work.retiring.store(true, std::memory_order_release);
    if (!work.finished.load(std::memory_order_acquire)) return {.result = Result::BUSY, .reason = "feature_preparation_retiring"};
    if (work.unproven) return work.status;
    if (work.context != nullptr && work.unresolved) {
      if (FAILED(work.commands->Reset(work.allocator.Get(), nullptr)) || FAILED(work.commands->Close())) {
        return {.result = Result::FAILED, .reason = "feature_preparation_retirement_unconfirmed"};
      }
      const auto discarded = work.context->Discard(PREPARATION_RECORDING);
      if (!discarded.RetirementComplete()) return discarded;
      if (discarded.result == Result::RELEASE_FAILED) work.status = discarded;
      work.unresolved = false;
    }
    if (work.context != nullptr) {
      const auto destroyed = ContextDx12::Destroy(&work.context);
      if (!destroyed.RetirementComplete()) return destroyed;
      if (destroyed.result == Result::RELEASE_FAILED) work.status = destroyed;
    }
    const auto retired = (work.status.result == Result::RELEASE_FAILED ? work.status : ready);
    work_.reset();
    return retired;
  }
};

}  // namespace renodx::addons::dlss5::native_dlaa
