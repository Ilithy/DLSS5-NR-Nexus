/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "standalone_xefg_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::borrowed {

struct Source {
  uintptr_t output = 0;
  uint64_t generation = 0;
  uint64_t present = 0;
  uint32_t reflex_token = 0;

  explicit operator bool() const noexcept { return output != 0 && generation != 0 && present != 0; }
  bool operator==(const Source&) const = default;
};

struct Phases {
  static constexpr uint32_t MAX_INTERPOLATIONS = 5;

  struct Image {
    ComPtr<ID3D12Resource> texture;
    uint64_t ready_value = 0;
  };

  Source source;
  uint32_t count = 0;
  std::array<Image, MAX_INTERPOLATIONS> images;
  ComPtr<ID3D12Fence> issued;
  // The staging pool may reuse these textures only after the consuming
  // submission retires. A returned CPU Present is not a retirement proof.
  ComPtr<ID3D12Fence> retired;

  bool ReleaseRead() const noexcept { return retired != nullptr && SUCCEEDED(retired->Signal(1)); }
};

// This receiver supplies Intel's proxy swap chain but never owns the HWND
// or presents to its display. The original application remains the only
// owner of physical Streamline delivery and Reflex.
class PhaseSink final : public streamline::Session {
 public:
  PhaseSink() noexcept : Session(true) {}

  bool GeneratedPhasesOnly() const noexcept override { return true; }
  HRESULT Close() noexcept override { return S_OK; }
  uint32_t MaximumInterpolations() const noexcept override { return Phases::MAX_INTERPOLATIONS; }
  bool Supports(const DXGI_SWAP_CHAIN_DESC1& desc, DXGI_COLOR_SPACE_TYPE, uint32_t count) const noexcept override {
    return desc.Width != 0 && desc.Height != 0 && count > 0 && count <= MaximumInterpolations();
  }

  HRESULT Create(IDXGIFactory2* factory, IUnknown* queue, HWND, const DXGI_SWAP_CHAIN_DESC1* options,
                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1** output) noexcept override {
    if (factory == nullptr || queue == nullptr || options == nullptr || output == nullptr) return E_INVALIDARG;
    *output = nullptr;
    if (FAILED(queue->QueryInterface(IID_PPV_ARGS(&writer_))) || FAILED(writer_->GetDevice(IID_PPV_ARGS(&device_)))) {
      return E_NOINTERFACE;
    }
    auto scratch = *options;
    scratch.Scaling = DXGI_SCALING_STRETCH;
    scratch.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scratch.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    scratch.Flags = 0;
    return factory->CreateSwapChainForComposition(writer_.Get(), &scratch, nullptr, output);
  }

  bool Expect(Source source) {
    std::lock_guard lock(mutex_);
    if (!source || expected_) return false;
    expected_ = source;
    published_ = false;
    return true;
  }

  std::shared_ptr<const Phases> Take(Source source, std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    if (expected_ != source) return {};
    changed_.wait_until(lock, deadline, [&] { return expected_ != source || available_ != nullptr; });
    return expected_ == source ? std::exchange(available_, {}) : nullptr;
  }

  void Finish(Source source) {
    std::lock_guard lock(mutex_);
    if (expected_ != source) return;
    if (available_ != nullptr) {
      // Reaching this path means no one borrowed the generated textures.
      available_->ReleaseRead();
      available_.reset();
    }
    expected_.reset();
    changed_.notify_all();
  }

  HRESULT AcceptPhases(const streamline::Inputs* inputs, std::span<const streamline::IssuedPhase> images,
                       ID3D12Fence* issued, streamline::Submission* result) noexcept override {
    if (result == nullptr) return E_POINTER;
    *result = {};
    if (inputs == nullptr || !inputs->frame.enabled || inputs->frame.constants.resetHistory || images.empty()
        || images.size() != inputs->frame.interpolations || images.size() > MaximumInterpolations()) return S_OK;
    if (issued == nullptr) return E_INVALIDARG;
    try {
      std::lock_guard lock(mutex_);
      if (!expected_ || expected_->generation != inputs->frame.source_epoch
          || expected_->present != inputs->frame.source_sequence || published_) return S_OK;
      auto phases = std::make_shared<Phases>();
      phases->source = *expected_;
      phases->count = static_cast<uint32_t>(images.size());
      for (size_t i = 0; i < images.size(); ++i) {
        if (images[i].image == nullptr || images[i].ready_value == 0) return S_OK;
        for (size_t j = 0; j < i; ++j) {
          if (images[i].image == images[j].image) return S_OK;
        }
        phases->images[i] = {.texture = images[i].image, .ready_value = images[i].ready_value};
      }
      phases->issued = issued;
      if (const auto hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&phases->retired)); FAILED(hr)) return hr;
      result->host.input_fence = phases->retired;
      result->host.input_value = 1;
      available_ = std::move(phases);
      published_ = true;
      changed_.notify_one();
      return S_OK;
    } catch (...) {
      return E_OUTOFMEMORY;
    }
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::optional<Source> expected_;
  std::shared_ptr<const Phases> available_;
  ComPtr<ID3D12CommandQueue> writer_;
  ComPtr<ID3D12Device> device_;
  bool published_ = false;
};

class Producer {
 public:
  Producer() : sink_(std::make_shared<PhaseSink>()) {}
  Producer(const Producer&) = delete;
  Producer& operator=(const Producer&) = delete;

  xefg_swapchain_result_t Initialize(CreateInfo info, InitializationCapacity* capacity = nullptr) {
    if (info.queue == nullptr || info.factory == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    // The real game already owns its monitor mode and driver waitable object.
    // The scratch receiver exposes slot readiness through the SDK wrapper.
    info.description.Flags = 0;
    info.settings.pacing_mode = PacingMode::STREAMLINE;
    info.settings.xell_minimum_interval_us = 0;
    info.settings.output_fps = 0;
    info.create_paced_output = +[](IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept { return E_UNEXPECTED; };
    info.streamline_session = sink_;
    info.managed_handoff = true;
    info.application_queue = info.queue;
    return window_.Initialize(info, capacity);
  }

  bool Submit(Source source, Frame frame, Receipt* receipt) {
    if (!sink_->Expect(source)) return false;
    frame.source_epoch = source.generation;
    frame.source_sequence = source.present;
    frame.color_version = source.present;
    if (++next_id_ == 0) next_id_ = 1;
    frame.present_id = next_id_;
    frame.do_not_wait = true;
    if (window_.Prepare(frame, receipt) < 0 || window_.Present(0, 0, nullptr, receipt) != S_OK) {
      sink_->Finish(source);
      return false;
    }
    return true;
  }

  std::shared_ptr<const Phases> Take(Source source, std::chrono::steady_clock::time_point deadline) {
    return sink_->Take(source, deadline);
  }

  void Finish(Source source) { sink_->Finish(source); }
  xefg_swapchain_result_t Close() { return window_.Close(); }

 private:
  std::shared_ptr<PhaseSink> sink_;
  Window window_;
  uint32_t next_id_ = 0;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::borrowed
