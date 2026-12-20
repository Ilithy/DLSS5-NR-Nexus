/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>

#include "../temporal/native_dlaa_session.hpp"
#include "../temporal_fg_api.hpp"
#include "video.hpp"

namespace renodx::addons::dlss5::sr::video {

// One feature per presenting stream. The device session is shared with
// native DLAA / translated SR. The Core owns both parameter and feature
// allocations, including those created by a borrowed game session.
class FeatureDx12 {
  using Extent = temporal_backend::VideoExtent;
  using Runtime = native_dlaa::RuntimeDx12;
  using Session = native_dlaa::SessionDx12;
  using Status = native_dlaa::Status;
  using Result = native_dlaa::Result;

  FeatureDx12(std::shared_ptr<Session> session, Runtime* runtime)
      : session_(std::move(session)), runtime_(runtime), identity_(runtime->video_identity) {}

 public:
  FeatureDx12(const FeatureDx12&) = delete;
  FeatureDx12& operator=(const FeatureDx12&) = delete;

  static std::shared_ptr<FeatureDx12> Start(const std::shared_ptr<Session>& session, Runtime* runtime,
                                            Extent input, Extent output, DXGI_FORMAT format, uint32_t level) {
    // MakeOutput pins the add-on before any worker can start. The session
    // also retains the borrowed Core until the last feature has retired.
    std::shared_ptr<FeatureDx12> feature(new FeatureDx12(session, runtime), &Retire);
    std::thread worker([feature, input, output, format, level] {
      try {
        feature->startup_ = feature->Prepare(input, output, format, level, feature);
      } catch (...) {
        feature->startup_ = {.reason = "vsr_preparation_failed"};
      }
      feature->finished_.store(true, std::memory_order_release);
    });
    worker.detach();
    return feature;
  }

  Status Read() const noexcept {
    return finished_.load(std::memory_order_acquire) ? startup_
        : Status{.result = Result::BUSY, .reason = "vsr_preparing"};
  }

  RuntimeIdentity Identity() const noexcept {
    return finished_.load(std::memory_order_acquire) ? identity_ : RuntimeIdentity{};
  }

  // The frontend owns this list and its descriptor bindings. Input and
  // output are distinct, single-sample colour surfaces, both in COMMON.
  Status Record(ID3D12GraphicsCommandList* list, ID3D12Resource* input, ID3D12Resource* output,
                uint32_t level, float amount) noexcept {
    const auto ready = Read();
    if (ready.result != Result::READY) return ready;
    if (!list || !input || !output || input == output || !runtime_->CanRecord(list)) {
      return {.result = Result::INVALID_INPUT, .reason = "vsr_device_mismatch"};
    }
    const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds::zero());
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    return Evaluate(list, input, output, level, amount);
  }

 private:
  bool TryRelease() noexcept {
    if (!handle_ && !parameters_) return true;
    const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds::zero());
    if (!turn.owns()) return false;
    const DirectCallScope direct;
    if (handle_) runtime_->api.release(handle_);
    if (parameters_) runtime_->api.destroy_parameters(parameters_);
    return true;
  }

  // The frontend drains all consuming slots before its last Release. A
  // concurrent game call can still own NGX, so defer the whole session
  // lease instead of waiting on a presentation or teardown thread.
  static void Retire(FeatureDx12* feature) noexcept {
    if (feature->TryRelease()) {
      delete feature;
      return;
    }
    try {
      std::thread worker([feature] {
        while (!feature->TryRelease()) std::this_thread::sleep_for(std::chrono::milliseconds(4));
        delete feature;
      });
      worker.detach();
    } catch (...) {
      // Keep the feature and Core alive if no retirement worker can run.
    }
  }

  Status Evaluate(ID3D12GraphicsCommandList* list, ID3D12Resource* input, ID3D12Resource* output,
                  uint32_t level, float amount) noexcept {
    const auto source = input->GetDesc();
    const auto destination = output->GetDesc();
    auto& params = *parameters_;
    params.Set(NVSDK_NGX_Parameter_Input1, input);
    params.Set(NVSDK_NGX_Parameter_Output, output);
    params.Set(NVSDK_NGX_Parameter_Rect_X, 0u);
    params.Set(NVSDK_NGX_Parameter_Rect_Y, 0u);
    params.Set(NVSDK_NGX_Parameter_Rect_W, static_cast<uint32_t>(source.Width));
    params.Set(NVSDK_NGX_Parameter_Rect_H, source.Height);
    params.Set(NVSDK_NGX_Parameter_OutRect_X, 0u);
    params.Set(NVSDK_NGX_Parameter_OutRect_Y, 0u);
    params.Set(NVSDK_NGX_Parameter_OutRect_W, static_cast<uint32_t>(destination.Width));
    params.Set(NVSDK_NGX_Parameter_OutRect_H, destination.Height);
    params.Set("VSR.QualityLevel", level);
    params.Set("VSR.ModelStrength", amount);

    D3D12_RESOURCE_BARRIER barriers[] = {
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {input, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {output, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS}}};
    list->ResourceBarrier(2, barriers);
    const auto result = runtime_->api.evaluate(list, handle_, parameters_, nullptr);
    for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(2, barriers);
    if (NVSDK_NGX_FAILED(result)) return {.sdk = result, .reason = "vsr_evaluate_failed"};
    return {.result = Result::READY, .sdk = result};
  }

  // Create and first Evaluate can compile kernels. Warm up on disposable
  // surfaces, never on a game image or while holding the presenting queue.
  Status Prepare(Extent input, Extent output, DXGI_FORMAT format, uint32_t level,
                 const std::shared_ptr<FeatureDx12>& worker) {
    using Microsoft::WRL::ComPtr;
    auto* device = runtime_->device.Get();
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12Resource> source, target;
    constexpr D3D12_COMMAND_QUEUE_DESC direct_queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    HRESULT hr = device->CreateCommandQueue(&direct_queue, IID_PPV_ARGS(&queue));
    if (SUCCEEDED(hr)) hr = device->CreateCommandAllocator(direct_queue.Type, IID_PPV_ARGS(&allocator));
    if (SUCCEEDED(hr)) hr = device->CreateCommandList(0, direct_queue.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
    if (SUCCEEDED(hr)) hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (SUCCEEDED(hr)) hr = temporal_backend::AllocateVideoColor(device, input, format, &source);
    if (SUCCEEDED(hr)) hr = temporal_backend::AllocateVideoColor(device, output, format, &target);
    if (FAILED(hr)) return {.hresult = hr, .reason = "vsr_warmup_resources"};
    Status status;
    for (;;) {
      // The worker is the only remaining owner after a stream closes.
      if (worker.use_count() == 1) return {.reason = "vsr_preparation_cancelled"};
      const ngx_serial::PresentTurn turn(true);
      if (!turn.owns()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
        continue;
      }
      const DirectCallScope direct;
      NgxLoadReport load;
      auto result = runtime_->api.capabilities(&parameters_);
      if (NVSDK_NGX_FAILED(result) || !parameters_) return {.sdk = result, .reason = "vsr_parameters_failed"};
      parameters_->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
      parameters_->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
      parameters_->Set(NVSDK_NGX_Parameter_Width, input.width);
      parameters_->Set(NVSDK_NGX_Parameter_Height, input.height);
      parameters_->Set(NVSDK_NGX_Parameter_OutWidth, output.width);
      parameters_->Set(NVSDK_NGX_Parameter_OutHeight, output.height);
      result = runtime_->api.create(list.Get(), NVSDK_NGX_Feature_Reserved16, parameters_, &handle_);
      identity_ = MergeRuntime(identity_, load.video);
      if (NVSDK_NGX_FAILED(result) || !handle_) return {.sdk = result, .reason = "vsr_create_failed"};
      status = Evaluate(list.Get(), source.Get(), target.Get(), level, 1.f);
      break;
    }
    hr = list->Close();
    if (FAILED(hr)) return {.hresult = hr, .reason = "vsr_warmup_close"};
    ID3D12CommandList* lists[]{list.Get()};
    queue->ExecuteCommandLists(1, lists);
    hr = queue->Signal(fence.Get(), 1);
    // Once executed, keep the private list, its surfaces and the NGX
    // feature together until the queue proves completion or the device
    // is removed. The one-off worker can poll even if event setup fails.
    while (fence->GetCompletedValue() == 0 && SUCCEEDED(device->GetDeviceRemovedReason())) {
      if (FAILED(hr)) hr = queue->Signal(fence.Get(), 1);
      if (SUCCEEDED(hr) && SUCCEEDED(fence->SetEventOnCompletion(1, nullptr))) continue;
      std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    hr = device->GetDeviceRemovedReason();
    if (FAILED(hr) || fence->GetCompletedValue() != 1) {
      return {.hresult = FAILED(hr) ? hr : DXGI_ERROR_DEVICE_REMOVED, .reason = "vsr_warmup_submission"};
    }
    return status;
  }

  std::shared_ptr<Session> session_;
  Runtime* runtime_;
  RuntimeIdentity identity_;
  NVSDK_NGX_Handle* handle_ = nullptr;
  NVSDK_NGX_Parameter* parameters_ = nullptr;
  std::atomic_bool finished_{false};
  Status startup_;
};

}  // namespace renodx::addons::dlss5::sr::video
