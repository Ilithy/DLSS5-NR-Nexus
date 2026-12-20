/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "dlss_mfg_live_rate.hpp"
#include "standalone_xefg_present_adapter.hpp"

namespace renodx::addons::dlss5::temporal_backend::dlss_mfg {

using Microsoft::WRL::ComPtr;
namespace sdk = standalone_xefg;
namespace sl_output = standalone_xefg::streamline;
namespace guides = standalone_xefg_present;

// The DXGI frontend already copies each completed base into the current
// physical buffer. Unlike the Intel provider, the NVIDIA model does not need
// a second swap chain, a generated image ring, or a second Present worker.
class Window {
 public:
  Window(std::shared_ptr<sl_output::Session> session, guides::ResolveInputs resolve, uint32_t interpolations,
         uint32_t (*read_rate)() noexcept,
         std::shared_ptr<sl_output::Session::OutputEvidence> evidence = {}, void* resolve_context = nullptr)
      : session_(std::move(session)), resolve_(resolve), resolve_context_(resolve_context), startup_multiplier_(interpolations + 1),
        read_rate_(read_rate), output_evidence_(std::move(evidence)) {}

  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;

  ~Window() {
    if (chain_ != nullptr) {
      if (FAILED(Drain()) && SUCCEEDED(device_->GetDeviceRemovedReason())) {
        // No proof of completion even after resealing the queue. Retain all
        // GPU operands, including the descriptors and command allocators.
        buffers_.release();
      }
      chain_.Reset();
    }
    session_->Close();
  }

  WindowResult Initialize(const CreateWindowDx12& info, std::span<const std::byte> shader, IDXGIOutput* restrict_output,
                          IDXGISwapChain4** output) {
    if (info.queue == nullptr || info.factory == nullptr || info.description == nullptr || resolve_ == nullptr
        || output == nullptr || info.abi_version != WINDOW_ABI_VERSION) return WindowResult::INVALID_INPUT;
    *output = nullptr;
    queue_ = info.queue;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(queue_->GetDevice(IID_PPV_ARGS(&device_))) || FAILED(info.factory->QueryInterface(IID_PPV_ARGS(&factory)))
        || FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))
        || !buffers_->processor.Initialize(device_.Get(), shader)) return WindowResult::FAILED;
    for (auto& slot : buffers_->slots) {
      slot.inputs.reserve(6);
      if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                               IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close())) return WindowResult::FAILED;
    }
    ComPtr<IDXGISwapChain1> proxy;
    const auto hr = session_->Create(factory.Get(), queue_.Get(), info.window, info.description, info.fullscreen,
                                     restrict_output, &proxy);
    if (FAILED(hr) || FAILED(proxy.As(&chain_))) return WindowResult::FAILED;
    if (!session_->provider.NativeInference() || !session_->host.Supports(*info.description, info.color_space, startup_multiplier_ - 1)) {
      return WindowResult::INVALID_INPUT;
    }
    PublishLiveRate();
    return SUCCEEDED(chain_.CopyTo(output)) ? WindowResult::READY : WindowResult::FAILED;
  }

  WindowResult Prepare(const WindowFrameDx12* source, WindowReceiptDx12* receipt) noexcept {
    if (source == nullptr || receipt == nullptr) return WindowResult::INVALID_INPUT;
    pending_ = {};
    *receipt = {.result = WindowResult::WARMING, .backend_sequence = ++status_.backend_sequence,
                .source_epoch = source->source_epoch, .source_sequence = source->source_sequence,
                .color_version = source->color_version};
    if (!source->enabled || source->media.identified || source->motion == nullptr || source->depth == nullptr
        || source->source_epoch == 0 || source->source_sequence == 0 || FAILED(static_cast<HRESULT>(status_.sdk_return_code))) {
      return receipt->result = WindowResult::DISABLED;
    }
    const auto multiplier = (read_rate_ != nullptr
        ? live_rate_.Select(read_rate_(), startup_multiplier_, session_->host.MaximumInterpolations())
        : startup_multiplier_);
    PublishLiveRate();
    // A denied startup rate has no accepted generated-output fallback yet.
    // The frontend presents B normally until the player selects another rate.
    if (multiplier == 0) return receipt->result;

    guides::FrameInputs resolved;
    resolved.complete_base = {.texture = source->complete_base != nullptr ? source->complete_base
                                      : source->ui == nullptr ? source->final_color : nullptr,
                              .state = source->color_state};
    resolved.complete_base_known = resolved.complete_base.texture != nullptr;
    resolved.motion.texture = source->motion;
    resolved.depth.texture = source->depth;
    resolved.ui.texture = source->ui;
    resolve_(source, chain_.Get(), &resolved, resolve_context_);
    if (!resolved.camera.available || !resolved.complete_base_known) return receipt->result;
    if (source->ui && !resolved.hudless.texture && source->final_color != source->complete_base) {
      resolved.hudless = {.texture = source->final_color, .state = source->color_state};
    }
    if (++present_id_ == 0) ++present_id_;
    const auto frame = guides::BuildGuidedFrame(source, resolved, {}, present_id_, status_, true);
    auto& slot = buffers_->slots[next_slot_];
    const auto base = sdk::Extent(frame.base);
    const auto motion = sdk::Extent(frame.motion);
    const auto depth = sdk::Extent(frame.depth);
    if (!base.x || !base.y || !motion.x || !motion.y || motion.x != depth.x || motion.y != depth.y) {
      return receipt->result = WindowResult::INVALID_INPUT;
    }
    if (FAILED(Wait(slot.fence_value)) || FAILED(slot.allocator->Reset())
        || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return receipt->result = WindowResult::FAILED;
    slot.input_motion.Retire(session_->host, &buffers_->previous_motion);
    slot.inputs.clear();
    slot.inputs.emplace_back(frame.motion.texture);
    slot.inputs.emplace_back(frame.depth.texture);
    if (frame.hudless.texture) slot.inputs.emplace_back(frame.hudless.texture);
    if (frame.ui.texture) slot.inputs.emplace_back(frame.ui.texture);
    auto adapted_depth = frame.depth;
    auto adapted_motion = frame.motion;
    auto depth_state = slot.depth_state;
    const bool dilate = motion.x == base.x && motion.y == base.y;
    bool valid = true;
    if (frame.shared_depth_policy || frame.device_depth.Needed()) {
      valid = sdk::RecordGuideDepth(device_.Get(), &buffers_->processor, &slot, frame, source->inverted_depth,
                                    &depth_state, &adapted_depth);
    }
    if (valid && dilate) {
      adapted_motion.texture = sdk::RecordGuideMotion(&buffers_->processor, &slot, frame, adapted_depth, source->inverted_depth);
      adapted_motion.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      valid = adapted_motion.texture != nullptr;
    }
    if (valid && slot.input_motion.RecordDirect(session_->host, device_.Get(), slot.commands.Get(), frame, motion)) {
      slot.inputs.emplace_back(frame.base.texture);
    }
    if (FAILED(slot.commands->Close()) || !valid) return receipt->result = WindowResult::INVALID_INPUT;
    const auto depend = [this](ID3D12Fence* ready, uint64_t value) {
      return ready ? value != 0 && SUCCEEDED(queue_->Wait(ready, value)) : value == 0;
    };
    if (!depend(frame.producer_fence, frame.producer_value) || !depend(frame.guides_fence, frame.guides_value)
        || !depend(frame.depth.producer_fence, frame.depth.producer_value)
        || !depend(frame.motion.producer_fence, frame.motion.producer_value)) return receipt->result = WindowResult::FAILED;

    session_->BeginFrame(frame.source_epoch, frame.source_sequence, false);
    session_->BeginSubmit(frame.source_epoch, frame.source_sequence);
    ID3D12CommandList* work[]{slot.commands.Get()};
    queue_->ExecuteCommandLists(1, work);
    slot.depth_state = depth_state;
    const auto tag = [](const sdk::Resource& image) {
      return sl_output::Texture{image.texture, image.state, image.offset, sdk::Extent(image)};
    };
    pending_.frame = {.base = tag(frame.base), .motion = tag(adapted_motion), .depth = tag(adapted_depth),
                      .hudless = tag(frame.hudless), .ui = tag(frame.ui), .constants = frame.constants,
                      .source_epoch = frame.source_epoch, .source_sequence = frame.source_sequence,
                      .color_version = frame.color_version, .present_id = frame.present_id,
                      .interpolations = multiplier - 1, .color_space = source->color_space,
                      .camera_valid = true, .inverted_depth = source->inverted_depth, .motion_dilated = dilate, .enabled = true};
    ++status_.prepared_sources;
    // Establish a read point even if the frontend cancels this source before
    // Present. Extend it below through the actual SL input-consumption fence.
    if (FAILED(Seal(&slot, receipt))) {
      pending_ = {};
      return receipt->result = WindowResult::FAILED;
    }
    return receipt->result = WindowResult::READY;
  }

  HRESULT Present(UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
    if (flags & DXGI_PRESENT_TEST) return chain_->Present(sync, flags);
    if (!receipt) return E_POINTER;
    status_.enabled = false;
    const auto& frame = pending_.frame;
    sl_output::Submission submission;
    const auto result = session_->Present(chain_.Get(), sync, flags, frame.enabled ? &pending_ : nullptr, {}, &submission);
    const auto& actual = submission.host;
    if (frame.enabled) {
      // This is the SDK's presenting queue, also used for all reads and
      // rewrites of these slots. D3D12 DLSS-G orders that client queue; the
      // input-consumption fence is required for a different writer queue.
      // Seal the same queue tail before releasing or reusing inputs on CPU.
      auto& slot = buffers_->slots[next_slot_];
      const auto sealed = Seal(&slot, receipt);
      if (result == DXGI_ERROR_WAS_STILL_DRAWING) return result;
      receipt->first_color_read_submitted = result == S_OK && actual.tagged && actual.enabled;
      if (receipt->first_color_read_submitted && SUCCEEDED(sealed)) {
        slot.input_motion.Accept();
      }
      next_slot_ = (next_slot_ + 1) % buffers_->slots.size();
      receipt->generation_scheduled = submission.interpolated && SUCCEEDED(sealed);
      receipt->result = (receipt->generation_scheduled ? WindowResult::READY : WindowResult::WARMING);
      status_.enabled = receipt->generation_scheduled;
      if (status_.enabled) {
        status_.generated_dispatches += actual.presented - 1;
        status_.generated_callbacks += actual.presented - 1;
        live_rate_.status.delivered = actual.presented;
        if (output_evidence_ != nullptr) output_evidence_->Confirm(actual.presented);
      } else if (result == S_OK && std::string_view(actual.stage) == "slDLSSGSetOptions"
                 && (actual.activation_result == sl::Result::eErrorInvalidParameter
                     || actual.activation_result == sl::Result::eErrorFeatureNotSupported)) {
        live_rate_.Refuse(frame.interpolations + 1);
      }
      PublishLiveRate();
      if (result == S_OK) {
        status_.last_source_epoch = frame.source_epoch;
        status_.last_source_sequence = frame.source_sequence;
        if (actual.enabled) session_->BeginFrame(frame.source_epoch, frame.source_sequence + 1);
      }
      pending_ = {};
    }
    return result;
  }

  void Observe(HRESULT result) noexcept {
    status_.last_present_result = result;
    if (result != S_OK) status_.enabled = false;
    if (result == S_OK) {
      ++status_.accepted_app_presents;
      ++status_.base_callbacks;
    }
  }

  void Disable() noexcept {
    pending_ = {};
    buffers_->previous_motion.Discard();
    for (auto& slot : buffers_->slots) {
      slot.input_motion.Discard();
    }
    status_.enabled = false;
    status_.last_source_epoch = status_.last_source_sequence = 0;
  }

  HRESULT Drain() noexcept {
    Disable();
    const auto stopped = session_->Disable();
    // A failed signal never extended fence_value_ through the last submit.
    const auto sealed = unfenced_ ? Seal(unfenced_, nullptr) : S_OK;
    const auto drained = FAILED(sealed) ? sealed : Wait(fence_value_);
    status_.sdk_return_code = FAILED(stopped) ? stopped : drained;
    if (SUCCEEDED(drained)) {
      for (auto& slot : buffers_->slots) slot.inputs.clear();
    }
    return drained;
  }

  const WindowStatusDx12& Status() const noexcept { return status_; }

 private:
  HRESULT Wait(uint64_t value) const noexcept {
    if (!value) return S_OK;
    const auto completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    return completed >= value ? S_OK : fence_->SetEventOnCompletion(value, nullptr);
  }

  HRESULT Seal(sdk::GuideSlot* slot, WindowReceiptDx12* receipt) noexcept {
    const auto result = queue_->Signal(fence_.Get(), fence_value_ + 1);
    unfenced_ = FAILED(result) ? slot : nullptr;
    if (SUCCEEDED(result)) {
      slot->fence_value = ++fence_value_;
      if (receipt) {
        receipt->first_read_fence = fence_.Get();
        receipt->first_read_value = fence_value_;
      }
    } else {
      status_.sdk_return_code = result;
    }
    return result;
  }

  void PublishLiveRate() noexcept {
    if (read_rate_ == nullptr) return;
    const auto status = live_rate_.status;
    if (published_rate_ && *published_rate_ == status) return;
    if (output_evidence_ != nullptr) output_evidence_->SetRejectedMultiplier(status.refused);
    if (chain_->SetPrivateData(LIVE_RATE_DXGI, sizeof(status), &status) == S_OK) published_rate_ = status;
  }

  std::shared_ptr<sl_output::Session> session_;
  guides::ResolveInputs resolve_;
  void* resolve_context_;
  uint32_t startup_multiplier_;
  uint32_t (*read_rate_)() noexcept;
  std::shared_ptr<sl_output::Session::OutputEvidence> output_evidence_;
  LiveRate live_rate_;
  std::optional<LiveRateStatus> published_rate_;
  uint32_t present_id_ = 0;
  ComPtr<IDXGISwapChain4> chain_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fence_;
  uint64_t fence_value_ = 0;
  size_t next_slot_ = 0;
  struct GuideBuffers {
    std::array<sdk::GuideSlot, 3> slots;
    sdk::GuideInputMotion previous_motion;
    standalone_xefg_camera::D3D12DeviceDepth processor;
  };
  std::unique_ptr<GuideBuffers> buffers_ = std::make_unique<GuideBuffers>();
  sdk::GuideSlot* unfenced_ = nullptr;
  sl_output::Inputs pending_;
  WindowStatusDx12 status_;
};

inline constexpr WindowFunctionsDx12 Functions(CreateWindowDx12Fn create) {
  return {
      .create = create,
      .prepare = +[](void* owner, const WindowFrameDx12* frame, WindowReceiptDx12* receipt) noexcept {
        return static_cast<Window*>(owner)->Prepare(frame, receipt);
      },
      .disable = +[](void* owner) noexcept { static_cast<Window*>(owner)->Disable(); },
      .observe_present = +[](void* owner, HRESULT result) noexcept { static_cast<Window*>(owner)->Observe(result); },
      .begin_resize = +[](void* owner) noexcept { static_cast<Window*>(owner)->Drain(); },
      .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return WindowResult::READY; },
      .query = +[](void* owner, WindowStatusDx12* status) noexcept { *status = static_cast<Window*>(owner)->Status(); },
      .destroy = +[](void* owner) noexcept { delete static_cast<Window*>(owner); },
      .present = +[](void* owner, UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
        return static_cast<Window*>(owner)->Present(sync, flags, receipt);
      }};
}

}  // namespace renodx::addons::dlss5::temporal_backend::dlss_mfg
