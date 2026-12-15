/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <utility>

#include "../temporal_backend_api.hpp"
#include "native_dlaa.hpp"

namespace renodx::addons::dlss5::native_dlaa {

enum class EstimatedMotionDx12 : uint8_t { NONE,
                                           AMD,
                                           NVOF };
enum class FrameJitterDx12 : uint8_t { UNAVAILABLE,
                                       RESOLVED_ZERO,
                                       MEASURED,
                                       EXPERIMENTAL_ZERO };

struct PresentShadersDx12 {
  temporal_backend::Shader prepare, vertex, pixel;
};

struct PresentInputDx12 {
  // This is the one-shot, direct command list owned by the color writer, and
  // its actual submission queue. Source returns to color_state. The owner
  // must restore graphics/compute bindings if it shares the command list.
  ID3D12GraphicsCommandList* commands = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  const temporal_backend::FrameDx12* source = nullptr;
  const temporal_backend::OutputDx12* guides = nullptr;
  PresentShadersDx12 shaders;
  DXGI_FORMAT rtv_format = DXGI_FORMAT_UNKNOWN;
  EstimatedMotionDx12 estimated_motion = EstimatedMotionDx12::NONE;
  FrameJitterDx12 jitter = FrameJitterDx12::UNAVAILABLE;
  uint64_t recording = 0;
  // In source pixels, only supplied for the same measured color sample.
  float jitter_x = 0.f, jitter_y = 0.f;
  float delta_ms = 0.f;
  bool estimated_motion_has_jitter = false;
  // Only the live output owner may transfer a preparation for this source
  // generation. While a requested preparation is pending, pass a null handle
  // through this pointer to avoid falling back to synchronous Feature Create.
  ContextDx12** prepared_feature = nullptr;
  uint64_t prepared_source_generation = 0;
};

struct PresentRecordDx12 {
  Status status;
  bool needs_resolution = false;
  bool recorded_rgb = false;
  bool experimental_zero_jitter = false;
  ID3D12Resource* bound_depth = nullptr;
  uint32_t depth_x = 0, depth_y = 0;
};

namespace internal {

enum PresentFlagDx12 : uint32_t {
  PREPARE_COLOR = 1u,
  EXPAND_GUIDES = 2u,
  PQ = 4u,
  SRGB_INPUT = 8u,
  SRGB_OUTPUT = 16u,
  AMD_CURRENT_ONLY = 32u,
  LDR = 64u,
};

struct PresentConstantsDx12 {
  uint32_t width = 0, height = 0, x = 0, y = 0;
  uint32_t source_width = 0, source_height = 0, guide_width = 0, guide_height = 0;
  uint32_t flags = 0;
  float code_black = 0.f, code_range = 1.f;
  uint32_t reserved = 0;
};
static_assert(sizeof(PresentConstantsDx12) == 12 * sizeof(uint32_t));

inline bool IsSrgb(DXGI_FORMAT format) {
  return format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

inline DXGI_FORMAT RawColorFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
      return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
  }
}

inline void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  if (resource == nullptr || before == after) return;
  const D3D12_RESOURCE_BARRIER barrier{
      .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after}};
  commands->ResourceBarrier(1, &barrier);
}

}  // namespace internal

// One caller-serialized instance per actual destination stream. The existing
// presenter proves color write authority and orders the producer's guides on
// the supplied list/queue; it also prevents producer slots being overwritten
// before this reader's submitted fence. This adapter never presents or waits.
class PresentDx12 {
 public:
  PresentDx12() = default;
  PresentDx12(const PresentDx12&) = delete;
  PresentDx12& operator=(const PresentDx12&) = delete;

  // Render-resolution vectors are not externally dilated, even at 1:1.
  // The actual guide grid affects only material mapping, not Feature Create.
  static ConfigurationDx12 FeatureConfiguration(uint32_t width, uint32_t height, bool hdr, bool mv_has_jitter) {
    return {.width = width, .height = height, .hdr = hdr, .depth_inverted = true,
            .motion_low_resolution = true, .motion_includes_jitter = mv_has_jitter, .auto_exposure = hdr};
  }

  PresentRecordDx12 Record(RuntimeDx12* runtime, const PresentInputDx12& input) {
    using namespace internal;
    const auto* source = input.source;
    const auto* guides = input.guides;
    if (runtime == nullptr || source == nullptr || source->color == nullptr || input.commands == nullptr
        || input.queue == nullptr || input.recording == 0 || source->source_generation == 0
        || source->source_sequence == 0) {
      return {.status = {.result = Result::INVALID_INPUT, .reason = "invalid_color_recording"}};
    }
    if (pending_recording_ != 0) {
      return {.status = {.result = Result::BUSY, .reason = "unresolved_color_recording"}};
    }
    if (source->source_generation == last_generation_ && source->source_sequence <= last_sequence_) {
      return {.status = {.result = Result::REPEATED, .sdk = NVSDK_NGX_Result_Success, .reason = "source_frame_already_consumed"}};
    }
    if (guides == nullptr || guides->result != temporal_backend::Result::READY
        || !guides->motion_ready || !guides->depth_ready || guides->motion == nullptr || guides->depth == nullptr
        || guides->source_generation != source->source_generation || guides->source_sequence != source->source_sequence) {
      return {.status = {.result = Result::BUSY, .reason = "current_guides_not_ready"}};
    }
    if (input.estimated_motion == EstimatedMotionDx12::NONE || guides->motion == source->native_motion) {
      return {.status = {.result = Result::UNSUPPORTED, .reason = "motion_is_not_nexus_estimated"}};
    }
    const bool measured_jitter = input.jitter == FrameJitterDx12::MEASURED;
    if (input.jitter == FrameJitterDx12::UNAVAILABLE || (input.estimated_motion_has_jitter && !measured_jitter)
        || (measured_jitter && (!std::isfinite(input.jitter_x) || !std::isfinite(input.jitter_y)))
        || !std::isfinite(input.delta_ms) || input.delta_ms < 0.f) {
      return {.status = {.result = Result::UNSUPPORTED, .reason = "sampling_phase_unavailable"}};
    }

    const auto desc = source->color->GetDesc();
    const auto motion_desc = guides->motion->GetDesc();
    const auto depth_desc = guides->depth->GetDesc();
    const auto is_texture = [](const D3D12_RESOURCE_DESC& value) {
      return value.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && value.SampleDesc.Count == 1
             && value.DepthOrArraySize == 1 && value.MipLevels == 1
             && (value.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0;
    };
    if (!is_texture(desc) || !is_texture(motion_desc) || !is_texture(depth_desc)
        || !runtime->Owns(source->color) || !runtime->Owns(guides->motion) || !runtime->Owns(guides->depth)
        || !runtime->CanRecord(input.commands) || !runtime->Owns(input.queue)
        || input.commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT
        || input.queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0
        || guides->width == 0 || guides->height == 0
        || motion_desc.Width != guides->width || depth_desc.Width != guides->width
        || motion_desc.Height != guides->height || depth_desc.Height != guides->height
        || (motion_desc.Format != DXGI_FORMAT_R16G16_FLOAT && motion_desc.Format != DXGI_FORMAT_R32G32_FLOAT)
        || (depth_desc.Format != DXGI_FORMAT_R16_FLOAT && depth_desc.Format != DXGI_FORMAT_R32_FLOAT)) {
      return {.status = {.result = Result::INVALID_INPUT, .reason = "invalid_dlaa_material"}};
    }
    const bool use_conflict = input.estimated_motion == EstimatedMotionDx12::AMD && guides->confidence != nullptr;
    if (use_conflict) {
      const auto confidence = guides->confidence->GetDesc();
      if (!is_texture(confidence) || !runtime->Owns(guides->confidence) || confidence.Width != guides->width
          || confidence.Height != guides->height || confidence.Format != DXGI_FORMAT_R16_FLOAT) {
        return {.status = {.result = Result::INVALID_INPUT, .reason = "conflict_material_mismatch"}};
      }
    }
    const auto source_width = static_cast<uint32_t>(desc.Width);
    const bool whole = source->visible_width == 0 && source->visible_height == 0
                       && source->visible_x == 0 && source->visible_y == 0;
    PresentConstantsDx12 constants{
        .width = (whole ? source_width : source->visible_width), .height = (whole ? desc.Height : source->visible_height), .x = source->visible_x, .y = source->visible_y, .source_width = source_width, .source_height = desc.Height, .guide_width = guides->width, .guide_height = guides->height};
    if (constants.width == 0 || constants.height == 0 || uint64_t(constants.x) + constants.width > desc.Width
        || uint64_t(constants.y) + constants.height > desc.Height) {
      return {.status = {.result = Result::INVALID_INPUT, .reason = "invalid_active_color_region"}};
    }
    const auto raw_format = RawColorFormat(desc.Format);
    const auto srv_format = (IsSrgb(desc.Format) ? desc.Format : raw_format);
    const auto rtv_format = (input.rtv_format == DXGI_FORMAT_UNKNOWN ? srv_format : input.rtv_format);
    if (raw_format == DXGI_FORMAT_UNKNOWN || RawColorFormat(rtv_format) != raw_format
        || (rtv_format != raw_format && !IsSrgb(rtv_format))) {
      return {.status = {.result = Result::UNSUPPORTED, .reason = "unsupported_color_view"}};
    }
    const bool hdr_pq = source->color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                        || source->color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
    const bool scrgb = source->color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    const bool studio_sdr = source->color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709
                            || source->color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020;
    const bool sdr = studio_sdr || source->color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                     || source->color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020;
    if (!(sdr || hdr_pq || scrgb) || (hdr_pq && raw_format != DXGI_FORMAT_R10G10B10A2_UNORM)
        || (scrgb && raw_format != DXGI_FORMAT_R16G16B16A16_FLOAT)
        || (studio_sdr && raw_format == DXGI_FORMAT_R16G16B16A16_FLOAT)) {
      return {.status = {.result = Result::UNSUPPORTED, .reason = "unsupported_color_encoding"}};
    }
    const bool studio = studio_sdr || source->color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
    if (studio) {
      const bool ten_bit = raw_format == DXGI_FORMAT_R10G10B10A2_UNORM;
      constants.code_black = (ten_bit ? 64.f / 1023.f : 16.f / 255.f);
      constants.code_range = (ten_bit ? 876.f / 1023.f : 219.f / 255.f);
    }
    const bool prepare_color = hdr_pq || studio || srv_format != desc.Format || IsSrgb(srv_format);
    const bool expand_guides = guides->width != source_width || guides->height != desc.Height;
    constants.flags = (prepare_color ? PREPARE_COLOR : 0u) | (expand_guides ? EXPAND_GUIDES : 0u)
                      | (hdr_pq ? PQ : 0u) | (IsSrgb(srv_format) ? SRGB_INPUT : 0u) | (IsSrgb(rtv_format) ? SRGB_OUTPUT : 0u)
                      | (use_conflict ? AMD_CURRENT_ONLY : 0u) | (sdr ? LDR : 0u);
    const Shape shape{.source_width = source_width, .source_height = desc.Height, .guide_width = guides->width, .guide_height = guides->height, .width = constants.width, .height = constants.height, .x = constants.x, .y = constants.y, .source_format = desc.Format, .rtv_format = rtv_format, .space = source->color_space, .prepare_color = prepare_color, .expand_guides = expand_guides, .mv_has_jitter = input.estimated_motion_has_jitter, .jitter = input.jitter};
    const bool material_changed = runtime_ != nullptr && (runtime_ != runtime || queue_.Get() != input.queue || shape_ != shape);
    if ((material_changed || context_ == nullptr) && input.prepared_feature != nullptr) {
      if (*input.prepared_feature == nullptr) {
        return {.status = {.result = Result::BUSY, .reason = "feature_preparation_pending"}};
      }
      if (input.prepared_source_generation != source->source_generation
          || !(*input.prepared_feature)->PreparedFor(runtime,
              FeatureConfiguration(shape.width, shape.height, !sdr, shape.mv_has_jitter), input.queue)) {
        return {.status = {.result = Result::INVALID_INPUT, .reason = "feature_preparation_mismatch"}};
      }
    }
    if (material_changed) {
      const auto retired = Destroy();
      if (retired.result != Result::READY) return {.status = retired};
    }
    if (runtime_ == nullptr) {
      const auto prepared = Prepare(runtime, input.queue, shape, input.shaders);
      if (prepared.result != Result::READY) return {.status = prepared};
    }
    if (context_ == nullptr) {
      if (input.prepared_feature != nullptr) {
        context_ = std::exchange(*input.prepared_feature, nullptr);
      } else {
        const auto ready = ContextDx12::Create(
            runtime, FeatureConfiguration(shape.width, shape.height, !sdr, shape.mv_has_jitter), &context_);
        if (ready.result != Result::READY) return {.status = ready};
      }
    }
    Collect();
    const auto free = std::find_if(slots_.begin(), slots_.end(), [](const Slot& slot) { return slot.recording == 0; });
    if (free == slots_.end()) return {.status = {.result = Result::BUSY, .reason = "color_recording_slots_in_flight"}};
    const auto index = static_cast<uint32_t>(free - slots_.begin());
    const auto cpu = [&](uint32_t offset) {
      return D3D12_CPU_DESCRIPTOR_HANDLE{views_->GetCPUDescriptorHandleForHeapStart().ptr
                                         + SIZE_T(index * VIEWS_PER_SLOT + offset) * view_increment_};
    };
    const auto gpu = [&](uint32_t offset) {
      return D3D12_GPU_DESCRIPTOR_HANDLE{views_->GetGPUDescriptorHandleForHeapStart().ptr
                                         + UINT64(index * VIEWS_PER_SLOT + offset) * view_increment_};
    };
    const auto make_srv = [&](ID3D12Resource* resource, DXGI_FORMAT format, uint32_t at) {
      const D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = format, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
      runtime->device->CreateShaderResourceView(resource, &view, cpu(at));
    };
    const auto make_uav = [&](ID3D12Resource* resource, DXGI_FORMAT format, uint32_t at) {
      const D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = format, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D, .Texture2D = {}};
      runtime->device->CreateUnorderedAccessView(resource, nullptr, &view, cpu(at));
    };
    auto* commands = input.commands;
    auto& slot = *free;
    slot = {.recording = input.recording, .generation = source->source_generation, .sequence = source->source_sequence, .estimated_motion = input.estimated_motion, .resources = {source->color, guides->motion, guides->depth, (use_conflict ? guides->confidence : nullptr)}};
    pending_recording_ = input.recording;
    ID3D12DescriptorHeap* heaps[]{views_.Get()};
    Transition(commands, source->color, source->color_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (prepare_color || expand_guides) {
      make_srv(source->color, srv_format, 0);
      make_srv(guides->motion, motion_desc.Format, 1);
      make_srv(guides->depth, depth_desc.Format, 2);
      make_uav(color_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 3);
      make_uav(motion_.Get(), DXGI_FORMAT_R16G16_FLOAT, 4);
      make_uav(depth_.Get(), DXGI_FORMAT_R16_FLOAT, 5);
      const std::array work{color_.Get(), motion_.Get(), depth_.Get()};
      for (auto* image : work) Transition(commands, image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      commands->SetDescriptorHeaps(1, heaps);
      commands->SetComputeRootSignature(root_.Get());
      commands->SetPipelineState(prepare_.Get());
      commands->SetComputeRoot32BitConstants(0, sizeof(constants) / sizeof(uint32_t), &constants, 0);
      commands->SetComputeRootDescriptorTable(1, gpu(0));
      commands->SetComputeRootDescriptorTable(2, gpu(3));
      commands->Dispatch((shape.width + 7) / 8, (shape.height + 7) / 8, 1);
      for (auto* image : work) Transition(commands, image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    Transition(commands, output_.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    // The shared producer exports synthesized and native-normalized depth
    // in the near-one convention used by this Feature.
    auto* bound_depth = (expand_guides ? depth_.Get() : guides->depth);
    const auto depth_x = (expand_guides ? 0u : shape.x);
    const auto depth_y = (expand_guides ? 0u : shape.y);
    const auto evaluated = context_->Record({.commands = commands, .queue = input.queue, .color = (prepare_color ? color_.Get() : source->color), .motion = (expand_guides ? motion_.Get() : guides->motion), .depth = bound_depth, .output = output_.Get(), .generation = slot.generation, .sequence = slot.sequence, .recording = input.recording, .color_x = (prepare_color ? 0u : shape.x), .color_y = (prepare_color ? 0u : shape.y), .motion_x = (expand_guides ? 0u : shape.x), .motion_y = (expand_guides ? 0u : shape.y), .depth_x = depth_x, .depth_y = depth_y, .motion_scale_x = static_cast<float>(source_width), .motion_scale_y = static_cast<float>(desc.Height), .jitter_x = (measured_jitter ? input.jitter_x : 0.f), .jitter_y = (measured_jitter ? input.jitter_y : 0.f), .delta_ms = input.delta_ms, .reset = source->reset || input.estimated_motion != last_estimated_motion_});
    slot.sdk_recorded = context_->pending == input.recording;
    const std::array prepared{color_.Get(), motion_.Get(), depth_.Get()};
    for (auto* image : prepared) Transition(commands, image, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                            D3D12_RESOURCE_STATE_COMMON);
    if (evaluated.result != Result::READY) {
      Transition(commands, output_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
      Transition(commands, source->color, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, source->color_state);
      return {.status = evaluated, .needs_resolution = true};
    }

    make_srv(output_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 6);
    make_srv((use_conflict ? guides->confidence : nullptr), DXGI_FORMAT_R16_FLOAT, 7);
    make_srv(nullptr, DXGI_FORMAT_R16_FLOAT, 8);
    const D3D12_RENDER_TARGET_VIEW_DESC rtv{.Format = rtv_format, .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D, .Texture2D = {}};
    const D3D12_CPU_DESCRIPTOR_HANDLE render_view{targets_->GetCPUDescriptorHandleForHeapStart().ptr
                                                  + SIZE_T(index) * target_increment_};
    runtime->device->CreateRenderTargetView(source->color, &rtv, render_view);
    Transition(commands, output_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (use_conflict) {
      Transition(commands, guides->confidence, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    Transition(commands, source->color, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetGraphicsRootSignature(root_.Get());
    commands->SetPipelineState(present_.Get());
    commands->SetGraphicsRoot32BitConstants(0, sizeof(constants) / sizeof(uint32_t), &constants, 0);
    commands->SetGraphicsRootDescriptorTable(1, gpu(6));
    const D3D12_VIEWPORT viewport{static_cast<float>(shape.x), static_cast<float>(shape.y),
                                  static_cast<float>(shape.width), static_cast<float>(shape.height), 0.f, 1.f};
    const D3D12_RECT scissor{static_cast<LONG>(shape.x), static_cast<LONG>(shape.y),
                             static_cast<LONG>(shape.x + shape.width), static_cast<LONG>(shape.y + shape.height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
    commands->OMSetRenderTargets(1, &render_view, FALSE, nullptr);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->DrawInstanced(3, 1, 0, 0);
    Transition(commands, output_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
    if (use_conflict) {
      Transition(commands, guides->confidence, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    Transition(commands, source->color, D3D12_RESOURCE_STATE_RENDER_TARGET, source->color_state);
    slot.rgb_recorded = true;
    return {.status = evaluated, .needs_resolution = true, .recorded_rgb = true,
            .experimental_zero_jitter = input.jitter == FrameJitterDx12::EXPERIMENTAL_ZERO,
            .bound_depth = bound_depth, .depth_x = depth_x, .depth_y = depth_y};
  }

  // Feed the actual owner Signal after ExecuteCommandLists. This private
  // recording cannot be submitted a second time; a failed SDK call can still
  // hold recorded work and must be committed or discarded by the same owner.
  bool Commit(uint64_t recording, ID3D12Fence* fence, uint64_t value) {
    if (recording == 0 || recording != pending_recording_ || fence == nullptr || value == 0) return false;
    if (!runtime_->Owns(fence)) return false;
    const auto slot = std::find_if(slots_.begin(), slots_.end(), [&](const Slot& item) { return item.recording == recording; });
    if (slot == slots_.end() || (slot->sdk_recorded && !context_->Commit(recording, fence, value, false))) return false;
    slot->fence = fence;
    slot->value = value;
    if (slot->rgb_recorded) {
      last_generation_ = slot->generation;
      last_sequence_ = slot->sequence;
      last_estimated_motion_ = slot->estimated_motion;
    }
    pending_recording_ = 0;
    return true;
  }

  // The owner has actually reset or thrown away this unsubmitted list.
  Status Discard(uint64_t recording) {
    if (recording == 0 || recording != pending_recording_) {
      return {.result = Result::INVALID_INPUT, .reason = "no_color_recording_to_discard"};
    }
    const auto slot = std::find_if(slots_.begin(), slots_.end(), [&](const Slot& item) { return item.recording == recording; });
    if (slot == slots_.end()) return {.result = Result::INVALID_INPUT, .reason = "no_color_recording_to_discard"};
    const auto discarded = (slot->sdk_recorded ? context_->Discard(recording)
                                               : Status{.result = Result::READY, .sdk = NVSDK_NGX_Result_Success});
    if (!discarded.RetirementComplete()) return discarded;
    *slot = {};
    pending_recording_ = 0;
    return discarded;
  }

  void Collect() {
    if (context_ != nullptr) context_->Collect();
    for (auto& slot : slots_) {
      if (slot.fence != nullptr && slot.fence->GetCompletedValue() >= slot.value) {
        slot = {};
      }
    }
  }

  void Reset() {
    if (context_ != nullptr) context_->Reset();
  }

  // Keep the object alive on BUSY. Its descriptors, output, and temporary
  // guides are shared only by ordered submissions on this one actual queue.
  Status Destroy() {
    Collect();
    if (std::any_of(slots_.begin(), slots_.end(), [](const Slot& slot) { return slot.recording != 0; })) {
      return {.result = Result::BUSY, .reason = "color_gpu_work_not_retired"};
    }
    const auto retired = ContextDx12::Destroy(&context_);
    if (!retired.RetirementComplete()) return retired;
    runtime_ = nullptr;
    queue_.Reset();
    color_.Reset();
    motion_.Reset();
    depth_.Reset();
    output_.Reset();
    views_.Reset();
    targets_.Reset();
    prepare_.Reset();
    present_.Reset();
    root_.Reset();
    return retired;
  }

 private:
  using Resource = Microsoft::WRL::ComPtr<ID3D12Resource>;
  struct Shape {
    uint32_t source_width, source_height, guide_width, guide_height, width, height, x, y;
    DXGI_FORMAT source_format, rtv_format;
    DXGI_COLOR_SPACE_TYPE space;
    bool prepare_color, expand_guides, mv_has_jitter;
    FrameJitterDx12 jitter;
    bool operator==(const Shape&) const = default;
  };
  struct Slot {
    uint64_t recording = 0, generation = 0, sequence = 0;
    EstimatedMotionDx12 estimated_motion = EstimatedMotionDx12::NONE;
    std::array<Resource, 4> resources;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;
    bool sdk_recorded = false, rgb_recorded = false;
  };
  static constexpr uint32_t VIEWS_PER_SLOT = 9;

  Status Prepare(RuntimeDx12* runtime, ID3D12CommandQueue* queue, const Shape& shape, const PresentShadersDx12& shaders) {
    const bool compute = shape.prepare_color || shape.expand_guides;
    if (shaders.vertex.data == nullptr || shaders.vertex.size == 0 || shaders.pixel.data == nullptr || shaders.pixel.size == 0
        || (compute && (shaders.prepare.data == nullptr || shaders.prepare.size == 0))) {
      return {.result = Result::UNSUPPORTED, .reason = "dlaa_color_shaders_missing"};
    }
    auto* device = runtime->device.Get();
    D3D12_FEATURE_DATA_FORMAT_SUPPORT format_support{.Format = shape.rtv_format};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format_support, sizeof(format_support)))
        || (format_support.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) == 0) {
      return {.result = Result::UNSUPPORTED, .reason = "dlaa_render_target_format_unavailable"};
    }
    const D3D12_DESCRIPTOR_RANGE ranges[]{
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, 0}};
    const D3D12_ROOT_PARAMETER parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
         .Constants = {0, 0, sizeof(internal::PresentConstantsDx12) / sizeof(uint32_t)},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
         .DescriptorTable = {1, &ranges[0]},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
         .DescriptorTable = {1, &ranges[1]},
         .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL}};
    const D3D12_ROOT_SIGNATURE_DESC root{.NumParameters = static_cast<UINT>(std::size(parameters)), .pParameters = parameters};
    Microsoft::WRL::ComPtr<ID3DBlob> serialized;
    auto hr = D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1_0, &serialized, nullptr);
    if (FAILED(hr)) return {.hresult = hr, .reason = "dlaa_color_root_signature_failed"};
    hr = device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_));
    if (FAILED(hr)) return {.hresult = hr, .reason = "dlaa_color_root_signature_failed"};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics{.pRootSignature = root_.Get(),
                                                .VS = {shaders.vertex.data, shaders.vertex.size},
                                                .PS = {shaders.pixel.data, shaders.pixel.size},
                                                .SampleMask = UINT_MAX,
                                                .RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = D3D12_CULL_MODE_NONE, .DepthClipEnable = TRUE},
                                                .DepthStencilState = {.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO,
                                                                      .DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS,
                                                                      .FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                                                                    D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS},
                                                                      .BackFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                                                                   D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS}},
                                                .PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
                                                .NumRenderTargets = 1,
                                                .RTVFormats = {shape.rtv_format},
                                                .SampleDesc = {1, 0}};
    graphics.BlendState.RenderTarget[0] = {.SrcBlend = D3D12_BLEND_ONE, .DestBlend = D3D12_BLEND_ZERO, .BlendOp = D3D12_BLEND_OP_ADD, .SrcBlendAlpha = D3D12_BLEND_ONE, .DestBlendAlpha = D3D12_BLEND_ZERO, .BlendOpAlpha = D3D12_BLEND_OP_ADD, .LogicOp = D3D12_LOGIC_OP_NOOP, .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE};
    hr = device->CreateGraphicsPipelineState(&graphics, IID_PPV_ARGS(&present_));
    if (FAILED(hr)) return {.hresult = hr, .reason = "dlaa_color_pipeline_failed"};
    if (compute) {
      const D3D12_COMPUTE_PIPELINE_STATE_DESC prepare{.pRootSignature = root_.Get(),
                                                      .CS = {shaders.prepare.data, shaders.prepare.size}};
      hr = device->CreateComputePipelineState(&prepare, IID_PPV_ARGS(&prepare_));
      if (FAILED(hr)) return {.hresult = hr, .reason = "dlaa_color_prepare_pipeline_failed"};
    }
    const auto slot_count = static_cast<uint32_t>(slots_.size());
    const D3D12_DESCRIPTOR_HEAP_DESC views{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                           .NumDescriptors = slot_count * VIEWS_PER_SLOT,
                                           .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    const D3D12_DESCRIPTOR_HEAP_DESC targets{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = slot_count};
    hr = device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&views_));
    if (SUCCEEDED(hr)) hr = device->CreateDescriptorHeap(&targets, IID_PPV_ARGS(&targets_));
    if (FAILED(hr)) return {.hresult = hr, .reason = "dlaa_color_descriptors_failed"};
    const auto make_texture = [&](DXGI_FORMAT format, Resource* image) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = shape.width, .Height = shape.height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                             nullptr, IID_PPV_ARGS(image->ReleaseAndGetAddressOf()));
    };
    hr = make_texture(DXGI_FORMAT_R16G16B16A16_FLOAT, &output_);
    if (SUCCEEDED(hr) && shape.prepare_color) hr = make_texture(DXGI_FORMAT_R16G16B16A16_FLOAT, &color_);
    if (SUCCEEDED(hr) && shape.expand_guides) hr = make_texture(DXGI_FORMAT_R16G16_FLOAT, &motion_);
    if (SUCCEEDED(hr) && shape.expand_guides) hr = make_texture(DXGI_FORMAT_R16_FLOAT, &depth_);
    if (FAILED(hr)) return {.hresult = hr, .reason = "dlaa_color_textures_failed"};
    runtime_ = runtime;
    queue_ = queue;
    shape_ = shape;
    view_increment_ = device->GetDescriptorHandleIncrementSize(views.Type);
    target_increment_ = device->GetDescriptorHandleIncrementSize(targets.Type);
    return {.result = Result::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  RuntimeDx12* runtime_ = nullptr;
  ContextDx12* context_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Shape shape_{};
  Resource color_, motion_, depth_, output_;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> prepare_, present_;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> views_, targets_;
  uint32_t view_increment_ = 0, target_increment_ = 0;
  std::array<Slot, temporal_backend::RING_SIZE> slots_{};
  uint64_t pending_recording_ = 0, last_generation_ = 0, last_sequence_ = 0;
  EstimatedMotionDx12 last_estimated_motion_ = EstimatedMotionDx12::NONE;
};

}  // namespace renodx::addons::dlss5::native_dlaa
