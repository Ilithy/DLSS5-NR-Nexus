/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

#include "standalone_xefg_output_factory.hpp"
#include "standalone_xefg_staged_output.hpp"
#include "xefg_streamline_host.hpp"
#include "xefg_streamline_provider.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

// Intel consumes the tagged guides immediately. SL consumes the same values
// later on the presentation queue, when the matching I...B group is complete.
struct Inputs {
  Frame frame;
  std::array<ComPtr<ID3D12Resource>, 2> guides;
  standalone_xefg_output::BaseFrame retained_base;
  std::span<const D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints{};

  bool Record(ID3D12Device* device, ID3D12GraphicsCommandList* commands, const Frame& source) noexcept {
    frame = source;
    const std::array textures{&frame.motion, &frame.depth};
    for (size_t i = 0; i < textures.size(); ++i) {
      auto& texture = *textures[i];
      const auto description = texture.texture->GetDesc();
      const auto allocated = (guides[i] != nullptr ? guides[i]->GetDesc() : D3D12_RESOURCE_DESC{});
      if (allocated.Width != description.Width || allocated.Height != description.Height
          || allocated.Format != description.Format || allocated.MipLevels != description.MipLevels) {
        constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
        auto copy = description;
        copy.Flags = D3D12_RESOURCE_FLAG_NONE;
        guides[i].Reset();
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &copy,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&guides[i])))) return false;
      }
    }
    for (size_t i = 0; i < textures.size(); ++i) {
      auto& texture = *textures[i];
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {texture.texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, texture.state,
                         D3D12_RESOURCE_STATE_COPY_SOURCE}};
      if (texture.state != D3D12_RESOURCE_STATE_COPY_SOURCE) commands->ResourceBarrier(1, &barrier);
      // Explicitly leave the snapshot in COMMON for the cross-queue handoff.
      D3D12_RESOURCE_BARRIER destination{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {guides[i].Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST}};
      commands->ResourceBarrier(1, &destination);
      commands->CopyResource(guides[i].Get(), texture.texture);
      std::swap(destination.Transition.StateBefore, destination.Transition.StateAfter);
      commands->ResourceBarrier(1, &destination);
      if (texture.state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        commands->ResourceBarrier(1, &barrier);
      }
      texture.texture = guides[i].Get();
      texture.state = D3D12_RESOURCE_STATE_COMMON;
    }
    return true;
  }
};

struct Submission {
  Receipt host;
  ProviderReceipt provider;
  bool interpolated = false;
};

// One physical writer serializes all submissions and disables the proxy
// before handing the HWND to a base-only receiver or resizing the chain.
class Session : public standalone_xefg_output::PresentationProxy {
 public:
  explicit Session(bool ordered_snapshot_queue = false) noexcept : ordered_snapshot_queue_(ordered_snapshot_queue) {}
  bool UsesOrderedSnapshotQueue() const noexcept { return ordered_snapshot_queue_; }
  virtual bool Supports(const DXGI_SWAP_CHAIN_DESC1& description, DXGI_COLOR_SPACE_TYPE color_space,
                        uint32_t interpolations) const noexcept {
    return host.Supports(description, color_space, interpolations);
  }
  bool Unavailable() const noexcept { return unavailable_.load(std::memory_order_acquire) || host.ColorOnlyRejected(); }
  struct OutputEvidence {
    uint64_t Generated() const noexcept { return submitted_.load(std::memory_order_relaxed) >> 4; }
    uint32_t Multiplier() const noexcept { return static_cast<uint32_t>(submitted_.load(std::memory_order_relaxed) & 15u); }
    uint32_t RejectedMultiplier() const noexcept { return rejected_.load(std::memory_order_relaxed); }
    void SetRejectedMultiplier(uint32_t multiplier) noexcept { rejected_.store(multiplier, std::memory_order_relaxed); }

    void Confirm(uint32_t multiplier) noexcept {
      auto old = submitted_.load(std::memory_order_relaxed);
      // A Vulkan window retains the same evidence across physical writer
      // handoff; counting the confirmed group does not sample its request.
      do {
        const auto total = (old >> 4) + multiplier - 1;
        if (submitted_.compare_exchange_weak(old, (total << 4) | multiplier,
                                            std::memory_order_relaxed)) break;
      } while (true);
    }

   private:
    std::atomic_uint64_t submitted_{0};
    std::atomic_uint32_t rejected_{0};
  };

  void EnableLiveMultiplier(bool allowed, std::shared_ptr<OutputEvidence> evidence = {}) noexcept {
    output_evidence_ = std::move(evidence);
    live_multiplier_.store(allowed, std::memory_order_relaxed);
    rejected_interpolations_.store(0, std::memory_order_relaxed);
  }
  uint32_t TakeRejectedInterpolations() noexcept { return rejected_interpolations_.exchange(0); }
  void PublishRejectedMultiplier(uint32_t multiplier) noexcept {
    if (output_evidence_ != nullptr) output_evidence_->SetRejectedMultiplier(multiplier);
  }

  HRESULT BeginFrame(uint64_t epoch, uint64_t sequence, bool before_input = true) noexcept {
    return Unavailable() ? S_FALSE : host.BeginFrame(epoch, sequence, before_input);
  }

  void BeginSubmit(uint64_t epoch, uint64_t sequence) noexcept {
    if (!Unavailable()) host.BeginSubmit(epoch, sequence);
  }

  HRESULT Disable() noexcept final {
    return DisableForHandoff(false);
  }

  HRESULT DisableForHandoff(bool nonblocking) noexcept {
    const auto hr = host.Disable(nonblocking);
    if (FAILED(hr) && hr != DXGI_ERROR_WAS_STILL_DRAWING) unavailable_.store(true, std::memory_order_release);
    return hr;
  }
  virtual HRESULT Close() noexcept { return host.Close(); }

  virtual HRESULT Present(IDXGISwapChain4* chain, UINT interval, UINT flags, const Inputs* inputs,
                          std::span<ID3D12Resource* const> images, Submission* submission) noexcept {
    *submission = {};
    Frame frame = inputs ? inputs->frame : Frame{};
    const bool unavailable = Unavailable();
    ProviderBatch batch{.sequence = frame.source_sequence, .interpolations = frame.interpolations,
                        .state = D3D12_RESOURCE_STATE_COMMON, .reset = frame.constants.resetHistory != 0};
    if (provider.NativeInference()) {
      if (!images.empty() || frame.color_only) frame.enabled = false;
    } else if (images.size() != batch.interpolations || images.size() > batch.images.size()) {
      frame.enabled = false;
    } else {
      std::ranges::copy(images, batch.images.begin());
      if (frame.color_only) batch.footprints = inputs->footprints;
    }
    // Never enable NVIDIA inference for an unbound external batch.
    const bool requested = frame.enabled && !unavailable;
    const bool bound = requested && provider.Begin(batch);
    if (unavailable || (requested && !bound)) {
      // Preserve the VFG source until the writer has retired earlier reads.
      if (frame.color_only) frame.enabled = false;
      else frame = {};
    }
    auto& receipt = submission->host;
    const auto result = host.Present(chain, interval, flags, frame, &receipt);
    if (bound) submission->provider = provider.End(!receipt.enabled ? 1 : receipt.state_valid ? receipt.presented : 0);
    const auto& recorded = submission->provider;
    // The native model has no staged external images to protect from a late
    // callback. A missing phase invalidates this report, not future inference.
    if (!provider.NativeInference()) {
      CompleteProvider(requested, bound, recorded, receipt, result, batch.interpolations, frame.color_only);
    }
    submission->interpolated = result == S_OK && receipt.enabled && receipt.status == 0 && !host.ColorOnlyRejected()
        && receipt.result == sl::Result::eOk && receipt.state_valid && receipt.presented == batch.interpolations + 1
        && recorded.feature_bound && !recorded.incomplete
        && recorded.rejected == 0 && recorded.disabled == 0 && recorded.evaluations != 0
        && recorded.recorded_mask == ((1u << batch.interpolations) - 1u);
    if (submission->interpolated && output_evidence_ != nullptr) {
      output_evidence_->Confirm(receipt.presented);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGStreamline", TraceLoggingLevel(5),
          TraceLoggingPointer(chain, "Output"), TraceLoggingUInt64(frame.source_epoch, "Epoch"),
          TraceLoggingUInt64(frame.source_sequence, "Sequence"), TraceLoggingUInt32(frame.present_id, "PresentId"),
          TraceLoggingUInt32(receipt.token, "Token"), TraceLoggingUInt32(receipt.status, "Status"),
          TraceLoggingBool(receipt.tagged, "Tagged"), TraceLoggingBool(receipt.enabled, "Enabled"),
          TraceLoggingBool(receipt.early_reflex, "EarlyReflex"),
          TraceLoggingInt64(receipt.sleep_begin_qpc, "SleepBeginQpc"),
          TraceLoggingInt64(receipt.sleep_end_qpc, "SleepEndQpc"),
          TraceLoggingInt64(receipt.submit_start_qpc, "SubmitStartQpc"),
          TraceLoggingInt64(receipt.present_begin_qpc, "ProxyPresentBeginQpc"),
          TraceLoggingInt64(receipt.present_end_qpc, "ProxyPresentEndQpc"),
          TraceLoggingBool(receipt.reset, "Reset"), TraceLoggingUInt32(receipt.presented, "Reported"),
          TraceLoggingInt32(static_cast<int32_t>(receipt.result), "SlResult"), TraceLoggingString(receipt.stage, "Stage"),
          TraceLoggingBool(provider.NativeInference(), "NativeDLSSG"),
          TraceLoggingBool(frame.color_only, "ColorOnly"),
          TraceLoggingBool(!batch.footprints.empty(), "PackedOutput"),
          TraceLoggingBool(recorded.feature_bound, "FeatureBound"), TraceLoggingUInt64(recorded.backbuffer_frame_id, "FrameId"),
          TraceLoggingBool(recorded.incomplete, "Incomplete"), TraceLoggingBool(submission->interpolated, "Confirmed"),
          TraceLoggingUInt32(recorded.evaluations, "Evaluations"), TraceLoggingUInt32(recorded.recorded_mask, "RecordedMask"),
          TraceLoggingUInt32(recorded.rejected, "Rejected"), TraceLoggingUInt32(recorded.disabled, "Disabled"),
          TraceLoggingUInt64(receipt.input_value, "InputFenceValue"), TraceLoggingHResult(result, "Result"));
    }
#endif
    return result;
  }

  Provider provider;
  Host host;

 protected:
  // An incomplete binding can receive late Evaluate callbacks until its
  // real NGX Release. Stop generating on this session, but never replay an
  // accepted base or classify an ordinary reset / base-only group as a fault.
  void CompleteProvider(bool requested, bool bound, const ProviderReceipt& receipt,
                        const Receipt& presentation = {}, HRESULT result = E_PENDING,
                        uint32_t interpolations = 0, bool defer_release = false) noexcept {
    const bool refused_count = live_multiplier_.load(std::memory_order_relaxed) && bound && result == S_OK
        && interpolations != 0 && !presentation.enabled && std::string_view(presentation.stage) == "slDLSSGSetOptions"
        && (presentation.activation_result == sl::Result::eErrorInvalidParameter
            || presentation.activation_result == sl::Result::eErrorFeatureNotSupported)
        && !receipt.incomplete && receipt.rejected == 0 && receipt.evaluations == 0;
    if (refused_count) {
      // The rejected rate sent just B and retained no staged callback.
      // Let the managed writer request its last confirmed rate again.
      rejected_interpolations_.store(interpolations);
      return;
    }
    // A refused drain or enable can still present B with zero evaluations.
    // Only these calls decide activation. Busy tokens and invalid per-frame
    // guides can recover on the next source, as can a memory warning.
    const bool failed_activation = presentation.activation_result != sl::Result::eOk
                                   && presentation.activation_result != sl::Result::eWarnOutOfVRAM;
    if (!failed_activation && (!requested || bound) && !receipt.incomplete && receipt.rejected == 0) return;
    unavailable_.store(true, std::memory_order_release);
    // The VFG writer records the GPU read fences after Present returns.
    // It explicitly disables this session once those reads have retired.
    if (!defer_release) Disable();
  }

 private:
  const bool ordered_snapshot_queue_;
  std::atomic_bool unavailable_{false};
  std::atomic_bool live_multiplier_{false};
  std::atomic_uint32_t rejected_interpolations_{0};
  // Installed before starting a physical writer; preserved across its runtime rate changes.
  std::shared_ptr<OutputEvidence> output_evidence_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline
