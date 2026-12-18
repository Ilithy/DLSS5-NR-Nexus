/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside dlss5::internal after present_path.hpp's resource helpers.
#include "present_renderer_measure.hpp"
using NativeParameterInputs = std::array<NativePreFgBindings::ColorBinding, 2>;
struct NativeParameterBorrow {
  uint64_t serial = 0;
  NativeParameterInputs inputs;
};
// Access is serialized under runtime_mutex with surface preparation.
static std::unordered_map<const NVSDK_NGX_Parameter*, NativeParameterBorrow> native_parameter_borrows;
static uint64_t native_parameter_borrow_serial = 0;

inline bool NativeParameterBorrowsResource(const ID3D12Resource* resource) {
  if (resource == nullptr) return false;
  return std::ranges::any_of(native_parameter_borrows, [resource](const auto& borrow) {
    return std::ranges::any_of(borrow.second.inputs, [resource](const auto& input) {
      return input.replacement.Get() == resource;
    });
  });
}

namespace fg_service {

inline constexpr size_t kInitialServiceSlots = 3;

struct Slot {
  present_frame_policy::Frame base_frame;
  present_frame_policy::GroupResult base_frame_group;
  AdaptiveDelivery adaptive_delivery;
  std::array<std::shared_ptr<look::ColorDelivery>, 2> look_deliveries;
  std::pair<uint64_t, uint64_t> adaptive_recording{};
  ID3D12CommandAllocator* allocator = nullptr;
  ID3D12GraphicsCommandList* list = nullptr;
  ID3D12Resource* color[2] = {};
  ID3D12Resource* original_backbuffer = nullptr;
  ID3D12Resource* original_hudless = nullptr;
  ID3D12Resource* native_hudless_delivery = nullptr;
  temporal_guides::Rect native_backbuffer_region;
  temporal_guides::Rect native_hudless_region;
  temporal_guides::Rect native_ui_region;
  const void* native_ui_identity = nullptr;  // Identity only; SDK owns the input.
  bool native_ui_alpha = false;
  ID3D12Resource* coupled_hudless = nullptr;
  ID3D12Resource* coupled_ui = nullptr;
  ID3D12Resource* native_depth_plane = nullptr;
  ID3D12DescriptorHeap* color_heap = nullptr;
  bool color_inputs_prepared = false;
  bool renderer_composition_recorded = false;
  bool pipeline_pending = false;
  bool model_preparation_pending = false;
  bool private_work_recorded = false;
  bool used_native_depth_plane = false;
  std::optional<bool> recorded_neutral_depth_inverted;
  uint64_t fence_value = 0;
  bool quarantined = false;
};

struct NativeInputBinding {
  std::array<const void*, 5> resources{};
  const void* hudless = nullptr;
  std::array<float, 4> motion_and_jitter{};
  std::array<uint32_t, 8> guide_rectangles{};
  bool depth_inverted = false;
  bool motion_jittered = false;
  bool operator==(const NativeInputBinding&) const = default;
};

enum class NativeInputObservation { NONE, WATCHING, OVERWRITTEN };

struct NativeWorkerMonitorColor {
  MonitorDelivery delivery;
  uint64_t binding_generation = 0;
  uint64_t output_options_revision = 0;
  std::shared_ptr<submission::RecordingStatus> recording;
  const void* marker = nullptr;
};

struct XefgMonitorColor {
  MonitorDelivery delivery;
  uint64_t fence_value = 0;
};

struct Stream {
  present_frame_policy::Clock base_frame_clock;
  MonitorDelivery monitor_delivery;
  MonitorDelivery pending_monitor_delivery;
  uint64_t pending_monitor_fence_value = 0;
  // One completed colour plus the private queue's possible outstanding writes.
  // A finished GPU slot can be reset before the monitor observes its receipt.
  std::array<XefgMonitorColor, kInitialServiceSlots + 1> xefg_monitor_colors;
  size_t xefg_monitor_next = 0;
  // The previous accepted colour remains readable while the next recording is in flight.
  std::array<NativeWorkerMonitorColor, 3> native_worker_monitor_colors;
  uint32_t native_worker_monitor_next = 0;
  std::shared_ptr<adaptive_resolution::Session> adaptive_session;
  adaptive_resolution::Frame adaptive_frame;
  AdaptiveDelivery pending_xefg_delivery;
  std::array<std::shared_ptr<look::ColorDelivery>, 2> pending_xefg_look;
  output_framerate::OutputIdentity xefg_delivery_output;
  bool awaiting_xefg_delivery = false;
  output_framerate::OutputIdentity warm_color_owner;
  bool pending_xefg_game_reset = false;
  bool service_recording = false;
  bool service_exit_pending = false;
  bool service_stopped = false;
  uint32_t adaptive_model_roles = 0;
  uint32_t adaptive_required_roles = 0;
  bool adaptive_role_unavailable = false;
  ID3D12Device* device = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Fence* fence = nullptr;
  uint64_t submitted = 0;
  uint64_t epoch = 0;
  uint64_t application_frame = 0;
  std::array<EditReuseMonitorFrame, 2> edit_reuse_monitor;
  uint64_t native_serial = 0;
  uint64_t native_display_epoch = 0;
  uint64_t native_configuration = 0;
  uint64_t native_options_generation = 0;
  bool native_resolution_pair = false;
  bool native_edit_source = false;
  bool native_edit_history = false;
  uint64_t native_edit_frame = 0;
  uint64_t native_edit_source_generation = 0;
  uint64_t native_edit_source_epoch = 0;
  bool native_edit_source_is_tagged = false;
  NativeInputBinding native_edit_inputs;
  NativeInputObservation native_input_observation = NativeInputObservation::NONE;
  const NVSDK_NGX_Parameter* native_pending_parameters = nullptr;
  bool native_pending_redelivery = false;
  NativePreFgBindings native_legacy_bindings;
  uint64_t native_pair_attempt_frame = 0;
  uint64_t native_regional_attempt_frame = 0;
  uint64_t native_regional_attempt_decision = 0;
  std::pair<uint64_t, uint64_t> native_pair_recording{};
  std::shared_ptr<submission::RecordingStatus> native_pair_recording_status;
  const void* native_pair_producer_marker = nullptr;
  std::array<PassResolutionSettings, 2> native_pair_resolutions{};
  FenceRef native_pair_completion;
  uint64_t native_pair_completion_value = 0;
  bool native_pair_discarded = false;
  bool native_pair_replayed = false;
  const NVSDK_NGX_Handle* native_handle = nullptr;
  bool continuing_submission = false;
  uint64_t last_model_frame[2] = {};
  uint64_t last_output_frame[2] = {};
  int64_t diagnostic_logged_ns = 0;
  int64_t gpu_capture_entry_ns = 0;
  bool has_frame = false;
  fg::Result result = fg::Result::NOT_SERVED;
  PresentStream roles[2];
  ID3D12Resource* native_depth_upload = nullptr;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT native_depth_footprint{};
  std::optional<bool> submitted_neutral_depth_inverted;
  // Native inputs live as long as the game's replayable list generations,
  // which need not fit the private XeFG queue's three-slot ring. Appending
  // must preserve cached MFG slot addresses.
  std::deque<Slot> slots{kInitialServiceSlots};
  Slot* cached = nullptr;
  ID3D12Resource* source_backbuffer = nullptr;  // identities only
  ID3D12Resource* source_hudless = nullptr;
  ID3D12Resource* source_ui = nullptr;
  uint64_t source_frame_id = 0;
  uint64_t source_sdk_decision = 0;
  ID3D12PipelineState* color_pipeline = nullptr;
  ID3D12PipelineState* renderer_pipeline = nullptr;
  native_renderer::Measurement renderer_colors;
  bool native = false;
};

// All access is under runtime_mutex; nodes also key NR worksets/history.
static std::map<std::pair<bool, uintptr_t>, Stream> streams;
// Extracted nodes keep role/slot addresses stable while a retired SDK scope
// awaits its own receipt, without occupying a replacement context's key.
static std::multimap<std::pair<bool, uintptr_t>, Stream> pending_service_streams;
static std::map<const NVSDK_NGX_Handle*, uintptr_t> native_bindings;
static std::atomic_uint32_t native_input_watches{0};

// Caller owns runtime_mutex, including when checking explicit-off cleanup.
inline bool HasResources() noexcept {
  return !streams.empty() || !pending_service_streams.empty();
}

inline void SetNativeInputObservation(Stream* stream, NativeInputObservation observation) {
  const auto previous = std::exchange(stream->native_input_observation, observation);
  if (previous == observation) return;
  if (observation == NativeInputObservation::WATCHING) {
    native_input_watches.fetch_add(1, std::memory_order_release);
  } else if (previous == NativeInputObservation::WATCHING) {
    native_input_watches.fetch_sub(1, std::memory_order_release);
  }
}

inline void ObserveNativeInputCopy(ID3D12Resource* destination) {
  if (destination == nullptr || native_input_watches.load(std::memory_order_acquire) == 0) return;
  const auto* identity = renodx::utils::directx::NativeIdentity(destination);
  if (identity == nullptr
      || identity == renodx::utils::directx::NativeIdentity(native_tag_source::NativeBackbufferWrite::destination)) return;
  std::optional<RuntimeLock> lock;
  if (!HoldingRuntimeLock()) {
    lock.emplace(runtime_mutex);
  }
  for (auto& [key, stream] : streams) {
    if (stream.native_input_observation != NativeInputObservation::WATCHING) continue;
    const auto& inputs = stream.native_edit_inputs;
    if (identity != inputs.hudless && std::ranges::find(inputs.resources, identity) == inputs.resources.end()) continue;
    // This invalidates re-delivery of the cached group. Its first SDK
    // consumption and the edit history already produced for it still stand.
    SetNativeInputObservation(&stream, NativeInputObservation::OVERWRITTEN);
  }
}

inline void ResetNativeFrame(Stream* stream) {
  SetNativeInputObservation(stream, NativeInputObservation::NONE);
  stream->native_worker_monitor_colors = {};
  stream->base_frame_clock.complete = false;
  stream->cached = nullptr;
  stream->native_pair_producer_marker = nullptr;
  stream->native_pair_recording_status.reset();
  stream->native_pair_completion = {};
  stream->native_serial = 0;
  stream->continuing_submission = false;
  stream->result = fg::Result::PREPARED;
  for (auto& role : stream->roles) {
    ResetPresentStreamHistory(&role);
  }
}

inline bool OwnerRequested() noexcept {
  return enabled.load(std::memory_order_relaxed)
      && hooks_enabled.load(std::memory_order_acquire)
      && !NrYieldsToForeign() && hook_point.load(std::memory_order_relaxed) == kHookPresent
      && PresentRequestsNativePreFg();
}

inline bool Requested() noexcept {
  return OwnerRequested() && !shutting_down.load(std::memory_order_acquire);
}

inline void PrepareRuntime(ID3D12Device* device) noexcept {
  if (device == nullptr || HoldingRuntimeLock() || !Requested()) return;
  GuardHook([&] {
    renodx::utils::directx::NativeFromReShadeProxy(&device);
    PrimeNgxLoaderSymbols(device);
  });
}

inline bool PrepareCapture(ID3D12GraphicsCommandList* list) noexcept {
  try {
    if (list == nullptr || !IsSupportedInjectionCommandList(list)) return false;
    EnsureForeignEntryInstalls(list);
    if (!queue_tracking_active.load(std::memory_order_acquire)) {
      ID3D12Device* device = nullptr;
      ID3D12CommandQueue* queue = nullptr;
      if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&device)))) {
        D3D12_COMMAND_QUEUE_DESC desc{};
        desc.Type = list->GetType();
        if (SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)))) {
          ID3D12CommandQueue* native_queue = queue;
          renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
          InstallQueueCompletionHooks(native_queue);
        }
      }
      ReleaseCom(queue);
      ReleaseCom(device);
    }
    return queue_tracking_active.load(std::memory_order_acquire)
        && real_queue_execute_command_lists != nullptr && InstallCommandListStateHooks(list);
  } catch (...) {
    return false;
  }
}

// An unsubmitted recording can have created handles and advanced NGX CPU
// history. Rebuild the feature and workset, including their GPU state ledger.
inline void Invalidate(Stream* stream) {
  stream->renderer_colors.Reset();
  SetNativeInputObservation(stream, NativeInputObservation::NONE);
  stream->xefg_monitor_colors = {};
  stream->native_worker_monitor_colors = {};
  stream->base_frame_clock.complete = false;
  stream->adaptive_role_unavailable = false;
  stream->native_edit_history = false;
  if (stream->cached != nullptr) stream->cached->look_deliveries = {};
  stream->cached = nullptr;
  stream->native_pair_producer_marker = nullptr;
  stream->native_pair_recording_status.reset();
  stream->native_pair_completion = {};
  stream->native_serial = 0;
  stream->continuing_submission = false;
  stream->last_model_frame[0] = stream->last_model_frame[1] = 0;
  stream->last_output_frame[0] = stream->last_output_frame[1] = 0;
  stream->result = fg::Result::NOT_SERVED;
  for (auto& role : stream->roles) {
    if (const auto it = features.find(role.Handle()); it != features.end()) {
      ReleaseAdaptiveCache(&it->second, true);
      ReleaseAllNrSlots(it->second, true);
      features.erase(it);
    }
    RetireWorkset({role.Handle(), reinterpret_cast<const ID3D12Resource*>(&role)});
  }
}

inline void Release(Stream* stream) {
  SetNativeInputObservation(stream, NativeInputObservation::NONE);
  for (auto& role : stream->roles) {
    owner_resident_nr_handles.erase(role.Handle());
  }
  for (auto& slot : stream->slots) {
    if (!stream->service_stopped && slot.list != nullptr) {
      // This closes replay eligibility only. Exact submission proofs still
      // retain the objects until the GPU finishes their last submission.
      if (!stream->native) {
        submission::DiscardOwnedRecording(slot.list, submission::RecordingOwner::kXeFg);
      } else if (!slot.quarantined) {
        submission::OnCommandListReset(slot.list);
      }
    }
    for (auto& color : slot.color) RetirePresentResource(&color);
    RetirePresentResource(&slot.original_backbuffer);
    RetirePresentResource(&slot.original_hudless);
    RetirePresentResource(&slot.native_hudless_delivery);
    RetirePresentResource(&slot.coupled_hudless);
    RetirePresentResource(&slot.coupled_ui);
    RetirePresentResource(&slot.native_depth_plane);
    RetirePresentResource(&slot.color_heap);
    // Lists and allocators are referenced by the same exact submission as
    // their resources, rather than released when the callback returns.
    if (slot.list != nullptr) {
      RetirePresentResource(&slot.list);
    }
    if (slot.allocator != nullptr) {
      RetirePresentResource(&slot.allocator);
    }
  }
  Invalidate(stream);
  RetirePresentResource(&stream->color_pipeline);
  RetirePresentResource(&stream->renderer_pipeline);
  RetirePresentResource(&stream->native_depth_upload);
  for (auto& role : stream->roles) {
    RetirePresentResource(&role.neutral_motion);
    RetirePresentResource(&role.neutral_depth);
  }
  ReleaseCom(stream->fence);
  ReleaseCom(stream->queue);
  ReleaseCom(stream->device);
}

inline void CloseServiceRecordings(Stream* stream) {
  stream->service_exit_pending = true;
  if (stream->service_stopped) return;
  for (auto& slot : stream->slots) {
    if (slot.list != nullptr) {
      submission::DiscardOwnedRecording(slot.list, submission::RecordingOwner::kXeFg);
    }
  }
  stream->service_stopped = true;
  stream->xefg_monitor_colors = {};
  stream->base_frame_clock.complete = false;
}

inline void PreservePendingServiceStream(decltype(streams)::iterator it) {
  CloseServiceRecordings(&it->second);
  pending_service_streams.insert(streams.extract(it));
}

// Caller owns runtime_mutex. Only private, disqualified owners are stopped;
// retirement queues retain GPU operands without calling any NGX API here.
inline void RetireServiceStreamsLocked() {
  const bool requested = OwnerRequested();
  const bool keep_resources = shutdown_quiesce_latched.load(std::memory_order_relaxed)
      || (!enabled.load(std::memory_order_relaxed)
          && (disable_release_mode.load(std::memory_order_relaxed) == 0u
              || workset_free_policy.load(std::memory_order_relaxed) != 0u));
  for (auto it = streams.begin(); it != streams.end();) {
    auto& stream = it->second;
    if (it->first.first) {
      ++it;
      continue;
    }
    const bool current = fg::xefg::ServiceContextCurrent(it->first.second, stream.epoch);
    if (!stream.service_exit_pending && !stream.service_stopped && requested && current) {
      ++it;
      continue;
    }
    stream.service_exit_pending = true;
    // Reentrant configuration/core calls must not retire a FeatureState that
    // the entered service is still using. Its scope finishes this exit.
    if (stream.service_recording) {
      ++it;
      continue;
    }
    CloseServiceRecordings(&stream);
    // SDK consumption/rollback is distinct from private replay eligibility.
    // Keep this map node and its role handles stable until that receipt arrives.
    if (stream.awaiting_xefg_delivery) {
      if (!current) {
        const auto pending = it++;
        PreservePendingServiceStream(pending);
      } else {
        ++it;
      }
      continue;
    }
    stream.cached = nullptr;
    // A retained pool can regain this same SDK owner. Only Service rearms its
    // stopped recording/history after the outstanding delivery has settled.
    if (keep_resources || (requested && current)) {
      ++it;
      continue;
    }
    Release(&stream);
    it = streams.erase(it);
  }
  for (auto it = pending_service_streams.begin(); it != pending_service_streams.end();) {
    auto& stream = it->second;
    if (stream.awaiting_xefg_delivery || keep_resources) {
      ++it;
      continue;
    }
    stream.cached = nullptr;
    Release(&stream);
    it = pending_service_streams.erase(it);
  }
}

inline void Retire() noexcept {
  try {
    std::optional<RuntimeLock> lock;
    if (!HoldingRuntimeLock()) {
      lock.emplace(runtime_mutex);
    }
    if (shutting_down.load(std::memory_order_acquire) || !hooks_enabled.load(std::memory_order_acquire)
        || NrYieldsToForeign()) {
      InvalidateOrdinaryPresentAttemptsLocked();
    } else if (!enabled.load(std::memory_order_relaxed)
               || (!PresentHookServes() && !experimental_present_chain.load(std::memory_order_relaxed))) {
      InvalidateOrdinaryPresentAttemptsLocked(0, EffectiveNativeDlaaEnabled());
    }
    if (!HasResources() && present_retired.empty()) return;
    RetireServiceStreamsLocked();
    if (workset_free_policy.load(std::memory_order_relaxed) == 0u
        && !shutdown_quiesce_latched.load(std::memory_order_relaxed)) {
      PruneCompletedSubmissionUses();
      DrainPresentRetired();
    }
  } catch (...) {
  }
}

inline void CopyColor(ID3D12GraphicsCommandList* list, ID3D12Resource* destination,
                      D3D12_RESOURCE_STATES destination_state, ID3D12Resource* source,
                      D3D12_RESOURCE_STATES source_state, uint32_t source_x = 0,
                      uint32_t source_y = 0, uint32_t destination_x = 0, uint32_t destination_y = 0,
                      uint32_t width = 0, uint32_t height = 0) {
  submission::TrackUse(list, source);
  submission::TrackUse(list, destination);
  Transition(list, source, source_state, D3D12_RESOURCE_STATE_COPY_SOURCE, 0u);
  Transition(list, destination, destination_state, D3D12_RESOURCE_STATE_COPY_DEST, 0u);
  D3D12_TEXTURE_COPY_LOCATION from{};
  from.pResource = source;
  from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  D3D12_TEXTURE_COPY_LOCATION to{};
  to.pResource = destination;
  to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  if (width == 0) width = static_cast<uint32_t>(destination->GetDesc().Width);
  if (height == 0) height = destination->GetDesc().Height;
  const D3D12_BOX box{source_x, source_y, 0, source_x + width, source_y + height, 1};
  list->CopyTextureRegion(&to, destination_x, destination_y, 0, &from, &box);
  Transition(list, destination, D3D12_RESOURCE_STATE_COPY_DEST, destination_state, 0u);
  Transition(list, source, D3D12_RESOURCE_STATE_COPY_SOURCE, source_state, 0u);
}

inline bool NeedsNativeColorCoupling(const fg::FrameInput& input,
                                     const NVSDK_NGX_Parameter* parameters, bool ui_recomposition) {
  return parameters != nullptr && !ui_recomposition && input.hudless != nullptr
      && input.hudless != input.backbuffer && input.ui != nullptr
      && PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UIAlpha) == nullptr
      && PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UI) == input.ui;
}

inline bool EnsureNativeLayerHeap(ID3D12Device* device, ID3D12DescriptorHeap** heap) {
  if (!*heap) {
    const D3D12_DESCRIPTOR_HEAP_DESC desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = 9, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap)))) return false;
    const auto cpu = (*heap)->GetCPUDescriptorHandleForHeapStart();
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const D3D12_SHADER_RESOURCE_VIEW_DESC null_srv{
        .Format = DXGI_FORMAT_R16G16_FLOAT, .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
    device->CreateShaderResourceView(nullptr, &null_srv, DescriptorHeapSlot(cpu, 7, stride));
    device->CreateConstantBufferView(nullptr, DescriptorHeapSlot(cpu, 8, stride));
  }
  return true;
}

inline void DispatchNativeLayers(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                                 ID3D12PipelineState* pipeline, ID3D12DescriptorHeap* heap,
                                 const std::array<ID3D12Resource*, 5>& sources,
                                 const std::array<ID3D12Resource*, 2>& outputs, DXGI_FORMAT format,
                                 uint32_t width, uint32_t height, const native_hdr_pair::Profile* renderer = nullptr) {
  constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
  const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  for (uint32_t i = 0; i < sources.size(); ++i) {
    auto* resource = sources[i];
    const D3D12_SHADER_RESOURCE_VIEW_DESC desc{
        .Format = (resource != nullptr ? CodecViewFormat(ConcreteResourceFormat(resource->GetDesc().Format))
                                       : DXGI_FORMAT_R32_FLOAT),
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
    device->CreateShaderResourceView(resource, &desc, DescriptorHeapSlot(cpu, i == 4 ? 6 : i, stride));
    if (resource != nullptr) {
      submission::TrackUse(list, resource);
    }
  }
  for (uint32_t i = 0; i < outputs.size(); ++i) {
    auto* resource = outputs[i];
    const D3D12_UNORDERED_ACCESS_VIEW_DESC desc{
        .Format = format,
        .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
    device->CreateUnorderedAccessView(resource, nullptr, &desc, DescriptorHeapSlot(cpu, 4 + i, stride));
    if (resource != nullptr) {
      submission::TrackUse(list, resource);
      Transition(list, resource, kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
  }
  submission::TrackUse(list, heap);
  submission::TrackUse(list, pipeline);
  submission::TrackUse(list, codec_pipeline.root_signature);
  list->SetDescriptorHeaps(1, &heap);
  list->SetComputeRootSignature(codec_pipeline.root_signature);
  list->SetPipelineState(pipeline);
  const auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
  list->SetComputeRootDescriptorTable(0, gpu);
  list->SetComputeRootDescriptorTable(1, DescriptorHeapSlot(gpu, 4, stride));
  list->SetComputeRootDescriptorTable(3, DescriptorHeapSlot(gpu, 6, stride));
  list->SetComputeRootDescriptorTable(4, DescriptorHeapSlot(gpu, 7, stride));
  list->SetComputeRootDescriptorTable(5, DescriptorHeapSlot(gpu, 8, stride));
  const uint32_t max_code = format == DXGI_FORMAT_R16G16B16A16_UNORM ? 65535u
      : format == DXGI_FORMAT_R10G10B10A2_UNORM ? 1023u : format == DXGI_FORMAT_R8G8B8A8_UNORM ? 255u : 0u;
  const uint32_t size[4]{width, height, renderer == nullptr && outputs[1] == nullptr ? 1u : 0u,
                         renderer == nullptr ? max_code : 0u};
  list->SetComputeRoot32BitConstants(2, 4, size, 0);
  if (renderer != nullptr) {
    static_assert(sizeof(*renderer) == 4 * sizeof(float));
    list->SetComputeRoot32BitConstants(2, 4, renderer, 4);
  }
  list->Dispatch((width + 15) / 16, (height + 15) / 16, 1);
  for (auto* resource : outputs) {
    if (resource != nullptr) {
      Transition(list, resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
    }
  }
}

inline bool PrepareNativeColorInputs(Stream* stream, Slot* slot, const fg::FrameInput& input,
                                     const native_renderer::Snapshot* renderer = nullptr) {
  if (input.color_x != 0 || input.color_y != 0) return false;
  const auto readable = [&](ID3D12Resource* source, DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN) {
    if (source == nullptr) return false;
    const auto desc = source->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
        && desc.Width == input.color_width && desc.Height == input.color_height
        && desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1
        && (format == DXGI_FORMAT_UNKNOWN || (format == desc.Format && desc.MipLevels == 1))
        && (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0;
  };
  if (renderer != nullptr) {
    constexpr auto kPq = DXGI_FORMAT_R10G10B10A2_UNORM;
    if (!renderer->current.load(std::memory_order_acquire) || input.ui != nullptr || !(renderer->profile.gamma > 0.f)
        || !readable(input.backbuffer, kPq) || !readable(input.hudless, kPq)
        || !readable(renderer->scene.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT)
        || !(readable(renderer->ui.Get(), DXGI_FORMAT_B8G8R8A8_UNORM)
             || readable(renderer->ui.Get(), DXGI_FORMAT_R8G8B8A8_UNORM))
        || !readable(slot->color[1], kPq) || !readable(slot->color[0], kPq)
        || (slot->color[0]->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) return false;
    if (stream->renderer_pipeline == nullptr) {
      D3D12_FEATURE_DATA_FORMAT_SUPPORT support{.Format = kPq};
      if (FAILED(stream->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
          || (support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) == 0
          || (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) return false;
    }
    if (!EnsureCodecRootSignature(stream->device)
        || !CreateCodecPipelineState(stream->device, __present_renderer_recompose, &stream->renderer_pipeline,
            L"" NR_NEXUS_NAME " native FG HDR composition", "native FG HDR composition",
            codec_pipeline.root_signature, true)) return false;
  } else {
    // These FG colors are normalized code values, including HDR10/PQ. Float
    // scene-linear inputs require a different range contract, not a clamp.
    for (auto* source : {input.backbuffer, input.hudless, input.ui}) {
      if (!readable(source)) return false;
      switch (CodecViewFormat(ConcreteResourceFormat(source->GetDesc().Format))) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R16G16B16A16_UNORM: break;
        default: return false;
      }
    }
    constexpr auto kFormat = DXGI_FORMAT_R16G16B16A16_UNORM;
    if (!SupportsCodecFormat(stream->device, kFormat)
        || !EnsureCodecRootSignature(stream->device)
        || !CreateCodecPipelineState(stream->device, __native_fg_color, &stream->color_pipeline,
                                    L"DLSS5 native FG color inputs", "native FG color inputs")) return false;
    for (auto** resource : {&slot->coupled_hudless, &slot->coupled_ui}) {
      if (*resource != nullptr && ((*resource)->GetDesc().Width != input.color_width
          || (*resource)->GetDesc().Height != input.color_height || NativeParameterBorrowsResource(*resource))) {
        RetirePresentResource(resource);
      }
      if (*resource == nullptr && !CreateScratchTexture(stream->device, input.color_width, input.color_height,
              kFormat, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, resource, L"DLSS5 coupled FG color")) return false;
    }
  }
  return EnsureNativeLayerHeap(stream->device, &slot->color_heap);
}

inline void RecordNativeColorInputs(Stream* stream, Slot* slot, ID3D12GraphicsCommandList* list,
                                    const fg::FrameInput& input, const native_renderer::Snapshot* renderer = nullptr) {
  constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  // Both operations use the codec tables. Renderer composition writes only B,
  // consuming the exact H result and the two snapshots from its producer.
  std::array<ID3D12Resource*, 5> sources{slot->color[0], input.backbuffer, input.hudless, input.ui, nullptr};
  std::array<ID3D12Resource*, 2> outputs{slot->coupled_hudless, slot->coupled_ui};
  if (renderer != nullptr) {
    sources = {input.backbuffer, input.hudless, slot->color[1], renderer->scene.Get(), renderer->ui.Get()};
    outputs = {slot->color[0], nullptr};
    Transition(list, input.backbuffer, input.backbuffer_state, kRead);
    Transition(list, input.hudless, input.hudless_state, kRead);
  }
  DispatchNativeLayers(stream->device, list, renderer ? stream->renderer_pipeline : stream->color_pipeline,
      slot->color_heap, sources, outputs, renderer ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R16G16B16A16_UNORM,
      input.color_width, input.color_height, renderer ? &renderer->profile : nullptr);
  if (renderer != nullptr) {
    Transition(list, input.hudless, kRead, input.hudless_state);
    Transition(list, input.backbuffer, kRead, input.backbuffer_state);
  }
  slot->color_inputs_prepared = renderer == nullptr;
}

inline bool PrepareSurfaces(Stream* stream, Slot* slot, const fg::FrameInput& input,
                             bool coupled_ui = false, bool need_original_hudless = true,
                             const temporal_guides::Rect* native_hudless_region = nullptr, bool renderer_uav = false) {
  const uint32_t width = input.color_width;
  const uint32_t height = input.color_height;
  D3D12_RESOURCE_DESC hudless_desc{};
  if (input.hudless != nullptr && input.hudless != input.backbuffer) {
    hudless_desc = input.hudless->GetDesc();
    if (native_hudless_region == nullptr) {
      const auto back = input.backbuffer->GetDesc();
      if (input.color_x != 0 || input.color_y != 0 || back.Width != width || back.Height != height
          || hudless_desc.Width != width || hudless_desc.Height != height) return false;
    }
  }
  // Keep the vendor's resource dimensions and subrect parameters unchanged
  // when the edited HUD-less plane is a window in a larger texture.
  const bool pad_hudless = native_hudless_region != nullptr && hudless_desc.Width != 0
      && (native_hudless_region->x != 0 || native_hudless_region->y != 0
          || hudless_desc.Width != width || hudless_desc.Height != height);
  if (slot->native_hudless_delivery != nullptr) {
    const auto have = slot->native_hudless_delivery->GetDesc();
    if (!pad_hudless || have.Width != hudless_desc.Width || have.Height != hudless_desc.Height
        || have.Format != hudless_desc.Format || NativeParameterBorrowsResource(slot->native_hudless_delivery)) {
      RetirePresentResource(&slot->native_hudless_delivery);
    }
  }
  if (pad_hudless && slot->native_hudless_delivery == nullptr
      && !CreateScratchTexture(stream->device, static_cast<uint32_t>(hudless_desc.Width), hudless_desc.Height,
          hudless_desc.Format, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
          &slot->native_hudless_delivery, L"" NR_NEXUS_NAME " native FG HUD-less window")) return false;
  ID3D12Resource** outputs[]{&slot->color[0], &slot->color[1],
                            &slot->original_hudless, &slot->original_backbuffer};
  for (uint32_t i = 0; i < 4; ++i) {
    if (i == 3 && !stream->native) continue;
    if (i == 2 && !need_original_hudless) continue;
    if (coupled_ui && (i == 1 || i == 2)) continue;
    auto* source = (i == 0 || i == 3 ? input.backbuffer : input.hudless);
    if (source == nullptr || ((i == 1 || i == 2) && source == input.backbuffer)) continue;
    auto** output = outputs[i];
    const auto flags = (i == 0 && renderer_uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
    const auto desc = source->GetDesc();
    const bool hudless_surface = native_hudless_region != nullptr && (i == 1 || i == 2);
    const uint32_t x = (hudless_surface ? native_hudless_region->x : input.color_x);
    const uint32_t y = (hudless_surface ? native_hudless_region->y : input.color_y);
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
        || desc.SampleDesc.Count != 1 || !SubrectFits(x, y, width, height, desc)) return false;
    if (*output != nullptr) {
      const auto have = (*output)->GetDesc();
      // An unreturned SDK binding can read this surface again after GPU completion.
      if (have.Width != width || have.Height != height || have.Format != desc.Format
          || (have.Flags & flags) != flags || (stream->native && NativeParameterBorrowsResource(*output))) {
        RetirePresentResource(output);
      }
    }
    if (*output == nullptr
        && !CreateScratchTexture(stream->device, width, height, desc.Format,
                                flags, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                output, L"DLSS5 FG private color")) return false;
  }
  return true;
}

inline bool BeginServiceRecording(Stream* stream, Slot* slot) {
  const auto type = stream->queue->GetDesc().Type;
  if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COMPUTE) return false;
  if (slot->allocator == nullptr && FAILED(stream->device->CreateCommandAllocator(type, IID_PPV_ARGS(&slot->allocator)))) {
    return false;
  }
  if (slot->list == nullptr) {
    if (FAILED(stream->device->CreateCommandList(0, type, slot->allocator, nullptr, IID_PPV_ARGS(&slot->list)))
        || FAILED(slot->list->Close())) return false;
  }
  if (FAILED(slot->allocator->Reset()) || FAILED(slot->list->Reset(slot->allocator, nullptr))) return false;
  submission::OnCommandListReset(slot->list);
  submission::SetRecordingOwner(slot->list, submission::RecordingOwner::kXeFg);
  return true;
}

struct SharedPresentColor {
  PresentStream* owner = nullptr;
  output_framerate::OutputIdentity identity;
  std::shared_ptr<const void> context;
  std::optional<FeatureState> neutral;
  std::optional<WarmPresentColor> recorded;
  uint64_t ordinary_layout_serial = 0;
  bool waits_for_outgoing_queue = false;
  bool model_changed = false;
};

inline bool FullServiceBackbuffer(const fg::FrameInput& input) {
  if (input.hudless != nullptr || input.ui != nullptr || input.ui_composition || input.color_x != 0 || input.color_y != 0) {
    return false;
  }
  const auto desc = input.backbuffer->GetDesc();
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
      && desc.SampleDesc.Count == 1 && desc.Width == input.color_width && desc.Height == input.color_height;
}

inline fg::Result Record(Stream* stream, Slot* slot, ID3D12GraphicsCommandList* list,
                         const fg::FrameInput& input, const PresentTarget& base,
                         bool* output_ready, std::array<NrRecording, 2>* recordings,
                         const NVSDK_NGX_Parameter* native_parameters = nullptr,
                         bool ui_recomposition = true, const fg::FrameInput* service_scope = nullptr,
                         SharedPresentColor* shared = nullptr,
                         const temporal_guides::Rect* native_hudless_region = nullptr,
                         const NativeFgUiWindow* native_ui_window = nullptr,
                         const native_renderer::Snapshot* renderer = nullptr) {
  *output_ready = false;
  *recordings = {};
  slot->adaptive_delivery = {};
  slot->look_deliveries = {};
  slot->adaptive_recording = {};
  slot->color_inputs_prepared = false;
  slot->renderer_composition_recorded = false;
  slot->pipeline_pending = false;
  slot->model_preparation_pending = false;
  slot->private_work_recorded = false;
  slot->used_native_depth_plane = false;
  slot->recorded_neutral_depth_inverted.reset();
  const PipelinePreparationScope pipeline_scope;
  ResolveAdaptiveBorrowedDeliveries();
  if (!enabled.load(std::memory_order_relaxed)) return fg::Result::NOT_SERVED;
  if (nr_adaptive_enabled.load(std::memory_order_relaxed) || codec_pipeline.incremental_preparation) {
    // Runtime/device adoption can release the old global codec. It must run
    // before this CPU-only gate, while no FeatureState references are held.
    auto decline = NrDeclineReason::kNrRuntimeUnavailable;
    if (!EnsureDirectRuntime(list, &decline, base.private_signed_runtime)) {
      present_prefg_attempts.fetch_add(1, std::memory_order_relaxed);
      CountNrDecline(decline);
      return fg::Result::NOT_SERVED;
    }
  }
  if (!nr_adaptive_enabled.load()) {
    stream->adaptive_role_unavailable = false;
  }
  constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const bool has_hudless = input.hudless != nullptr && input.hudless != input.backbuffer;
  const bool coupled_ui = NeedsNativeColorCoupling(input, native_parameters, ui_recomposition);
  const bool may_compose_ui = ui_recomposition && has_hudless && native_parameters != nullptr && input.ui != nullptr
      && (native_hudless_region != nullptr || (input.color_x == 0 && input.color_y == 0));
  const bool may_compose_renderer = renderer != nullptr && stream->native && native_parameters != nullptr
      && has_hudless && ui_recomposition && input.ui == nullptr && native_hudless_region == nullptr
      && native_ui_window == nullptr && present_pre_fg.load(std::memory_order_relaxed) != kPresentPreFgTwoPass;
  const bool may_compose = may_compose_ui || may_compose_renderer;
  const uint32_t guide_mode = diagnostics::GuideMode(
      base.diagnostic.guides, present_guides.load(std::memory_order_relaxed));
  const bool has_motion = input.motion != nullptr && input.guide_width != 0 && input.guide_height != 0
      && guide_mode != kPresentGuidesNever;
  // The native caller supplies guide extents without depth only for verified motion.
  const bool native_depth_plane = stream->native && has_motion && input.depth == nullptr;
  const bool real_depth = has_motion && input.depth != nullptr;
  const bool use_app_motion = real_depth || native_depth_plane;
  if (!use_app_motion && guide_mode == kPresentGuidesRequired) return fg::Result::NOT_SERVED;
  auto base_frame = base.base_frame;
  if (!stream->native && input.has_present_id && input.has_constants && input.application_frame != 0) {
    base_frame = {.kind = present_frame_policy::SourceKind::APPLICATION,
        .source = input.context, .generation = input.epoch, .sequence = input.application_frame,
        .pass_count = EvaluationStagePlan(stream->roles[0].Handle(), false).pass_count,
        .roles = (has_hudless && !coupled_ui ? 3u : 1u)};
  }
  const auto previous_base = stream->base_frame_clock.frame;
  const auto base_claim = (service_scope == nullptr
      ? present_frame_policy::Observe(&stream->base_frame_clock, base_frame)
      : present_frame_policy::Classify(stream->base_frame_clock, base_frame));
  if (base_claim == present_frame_policy::Claim::REPEATED || base_claim == present_frame_policy::Claim::STALE) {
    return fg::Result::NOT_SERVED;
  }
  const uint64_t base_sequence = (present_frame_policy::Known(base_frame) ? base_frame.sequence : input.application_frame);
  FeatureState contract;
  contract.input_width = (use_app_motion ? input.guide_width : input.color_width);
  contract.input_height = (use_app_motion ? input.guide_height : input.color_height);
  contract.motion_x = (use_app_motion ? input.motion_x : 0u);
  contract.motion_y = (use_app_motion ? input.motion_y : 0u);
  contract.depth_x = (real_depth ? input.depth_x : 0u);
  contract.depth_y = (real_depth ? input.depth_y : 0u);
  contract.has_motion_scale_x = true;
  contract.has_motion_scale_y = true;
  contract.motion_scale_x = (use_app_motion ? input.motion_scale_x : static_cast<float>(input.color_width));
  contract.motion_scale_y = (use_app_motion ? input.motion_scale_y : static_cast<float>(input.color_height));
  constexpr uint32_t kDepthInverted = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
  // Missing XeFG guide extents do not imply low-resolution or jittered motion.
  contract.create_flags = (use_app_motion ? input.init_flags
      : (service_scope != nullptr ? (input.init_flags & kDepthInverted) : kDepthInverted));
  auto* const shared_color = (shared != nullptr ? shared->owner : nullptr);
  const bool warm_neutral = shared_color != nullptr && shared->neutral.has_value();
  if (warm_neutral) {
    contract = *shared->neutral;
    if (!EnsureWarmPresentNeutralGuides(shared_color, stream->device, contract)) return fg::Result::FAILED;
  }
  const bool game_reset = input.reset || (service_scope != nullptr && stream->pending_xefg_game_reset);
  contract.frame_reset = (game_reset ? 1 : 0);
  const uint64_t previous_adaptive_layout = stream->adaptive_frame.layout_identity;
  const uint32_t required_model_roles = (may_compose && stream->adaptive_model_roles == 2
      ? 2u : (has_hudless && !coupled_ui ? 3u : 1u));
  const bool missing_prepared_role = nr_adaptive_enabled.load() && (stream->adaptive_required_roles & 2u) != 0 && !has_hudless;
  const auto adaptive_plan = EvaluationStagePlan(stream->roles[0].Handle(), false);
  const stage_plan::Group adaptive_group{.stage = stage_plan::Stage::PRESENT, .count = adaptive_plan.pass_count};
  const auto backbuffer_desc = input.backbuffer->GetDesc();
  const bool native_regional = stream->native && native_parameters != nullptr
      && (input.color_x != 0 || input.color_y != 0
          || input.color_width != backbuffer_desc.Width || input.color_height != backbuffer_desc.Height);
  const bool mask_pipeline = control_mask_enabled.load(std::memory_order_relaxed)
      && nr_model::SupportsControlMask(direct_runtime_requirements.file_version)
      && !base.native_prefg_resolution_pair;
  const bool xefg_edit_reuse_frame = edit_reuse_enabled.load(std::memory_order_relaxed)
      && !stream->native && native_parameters == nullptr && !has_hudless && !input.ui_composition
      && input.fg_enabled && input.has_present_id && input.has_constants && input.application_frame != 0
      && present_frame_policy::Known(base_frame)
      && real_depth && input.color_x == 0 && input.color_y == 0
      && backbuffer_desc.Width == input.color_width && backbuffer_desc.Height == input.color_height;
  bool xefg_adaptive_upper_reuse = false;
  if (xefg_edit_reuse_frame && !mask_pipeline && hook_point.load() == kHookPresent && !base.d3d11_bridge
      && base.stage_execution_plan == nullptr && !base.native_prefg_resolution_pair) {
    auto reuse_inputs = contract;
    reuse_inputs.has_jitter = true;
    reuse_inputs.jitter_x = input.jitter_x;
    reuse_inputs.jitter_y = input.jitter_y;
    auto private_color = backbuffer_desc;
    private_color.Flags = D3D12_RESOURCE_FLAG_NONE;
    const bool hdr10 = base.hdr_mode == 2 && private_color.Format == DXGI_FORMAT_R10G10B10A2_UNORM
        && base.units.encoding == codec::Encoding::Pq && base.units.absolute && base.units.unit_nits == 10000.f
        && base.units.bt2020 && base.hdr_encoding == 4u;
    xefg_adaptive_upper_reuse = EditReuseInputsEligible(adaptive_plan, adaptive_group, reuse_inputs, private_color,
        input.motion->GetDesc(), input.depth->GetDesc(), base.hdr_mode, hdr10,
        nr_model::ResolvePreset(preset.load(), 0, direct_runtime_requirements.dual_models));
  }
  // A renderer snapshot can change the required model roles for this frame
  // without changing the SDK input layout or invalidating the HUDLess cache.
  const auto freeze_adaptive = [&](uint32_t roles) {
    return FreezeAdaptiveFrame(&stream->adaptive_session, adaptive_plan, adaptive_group,
      input.color_width, input.color_height, contract.input_width, contract.input_height,
      reinterpret_cast<uintptr_t>(stream) ^ reinterpret_cast<uintptr_t>(stream->device)
          ^ reinterpret_cast<uintptr_t>(stream->queue) ^ input.epoch ^ static_cast<uint64_t>(base.hdr_mode)
          ^ (static_cast<uint64_t>(backbuffer_desc.Format) * 1099511628211ull) ^ contract.create_flags
          ^ (static_cast<uint64_t>(coupled_ui) << 40) ^ (static_cast<uint64_t>(may_compose_ui) << 41),
      !base.d3d11_bridge && !base.native_prefg_resolution_pair,
      input.application_frame, roles, true, 1, stream->adaptive_model_roles, false, nullptr,
      input.output, input.epoch, {.upper = xefg_adaptive_upper_reuse});
  };
  stream->adaptive_frame = freeze_adaptive(missing_prepared_role ? stream->adaptive_required_roles : required_model_roles);
  if (missing_prepared_role && previous_adaptive_layout == stream->adaptive_frame.layout_identity
      && stream->adaptive_session != nullptr) {
    auto& session = *stream->adaptive_session;
    if (!stream->adaptive_role_unavailable) {
      if (session.trial) {
        session.Request(session.previous_level, SteadyNowNs());
      }
      session.trial = false;
      session.ResetMeasurements();
      session.UpdatePreparation(stream->adaptive_frame.preparation_epoch, 0,
          static_cast<uint32_t>(session.ladder.count), adaptive_resolution::Reason::PREPARING, SteadyNowNs());
      stream->adaptive_role_unavailable = true;
      LogPresent(reshade::log::level::info,
          "NR adaptive paused: required HUDLess input is unavailable; retaining compatible selected resources");
    }
    if (!session.failed && session.preparation_reason != adaptive_resolution::Reason::BUDGET) {
      session.status.reason = adaptive_resolution::Reason::UNSUPPORTED;
    }
    PublishAdaptiveStatus(session.status);
    // Absence pauses only the same resource/composition contract. Real layout
    // changes below retain their normal invalidation and preparation path.
    if (service_scope != nullptr) {
      fg::xefg::ObserveServiceHandoff(*service_scope, {.reason = "adaptive_role_unavailable"});
      return fg::Result::PENDING;
    }
    return fg::Result::PREPARED;
  }
  if (missing_prepared_role) stream->adaptive_frame = freeze_adaptive(required_model_roles);
  if (stream->adaptive_role_unavailable) {
    stream->adaptive_role_unavailable = false;
    if (previous_adaptive_layout == stream->adaptive_frame.layout_identity && stream->adaptive_frame.enabled) {
      for (uint32_t i = 0; i < 2; ++i) {
        if ((required_model_roles & (1u << i)) != 0) {
          ResetPresentStreamHistory(&stream->roles[i]);
        }
      }
      if (stream->adaptive_session->settings.legacy_preparation) {
        stream->adaptive_session->ResetMeasurements();
        stream->adaptive_session->stable_after_ns = SteadyNowNs() + adaptive_resolution::WARMUP_NS;
      }
    }
  }
  if (!nr_adaptive_enabled.load() && stream->adaptive_session != nullptr) {
    for (auto& role : stream->roles) {
      if (const auto feature = features.find(role.Handle()); feature != features.end()
          && feature->second.adaptive_cache != nullptr) {
        auto inactive = stream->adaptive_frame;
        SelectAdaptiveTier(&feature->second, role.Handle(), &inactive, true,
            reinterpret_cast<const ID3D12Resource*>(&role));
      }
    }
  }
  if (previous_adaptive_layout != stream->adaptive_frame.layout_identity) {
    stream->adaptive_model_roles = 0;
    stream->adaptive_required_roles = 0;
    for (auto& role : stream->roles) {
      if (const auto feature = features.find(role.Handle()); feature != features.end()
          && feature->second.adaptive_cache != nullptr
          && feature->second.adaptive_cache->identity != stream->adaptive_frame.layout_identity) {
        ReleaseAdaptiveCache(&feature->second, true);
      }
    }
  }
  if (stream->adaptive_session != nullptr && stream->adaptive_frame.enabled) {
    bool selection_pending = false;
    for (uint32_t i = 0; i < 2; ++i) {
      const auto feature = features.find(stream->roles[i].Handle());
      if (feature == features.end()) continue;
      if (feature->second.adaptive_cache == nullptr) {
        selection_pending |= (required_model_roles & (1u << i)) != 0;
        continue;
      }
      if (!feature->second.adaptive_cache->resident) continue;
      auto& cache = *feature->second.adaptive_cache;
      if ((required_model_roles & (1u << i)) == 0) {
        if (stream->adaptive_session->settings.selected_levels == 0) {
          // Default uses the original ordinary pool. Preserve the inactive
          // upper model, but retire its optional collection and scratch so
          // an old explicit selection cannot permanently consume that pool.
          ActivateAdaptiveTier(&feature->second, 0);
          ReleaseAdaptiveStandby(&cache, true);
          cache.resident = false;
          feature->second.adaptive_cache.reset();
          for (auto it = worksets.begin(); it != worksets.end();) {
            if (it->first.handle != stream->roles[i].Handle()) {
              ++it;
              continue;
            }
            RetireWorksetResources(std::move(it->second));
            it = worksets.erase(it);
          }
          for (auto& model : feature->second.slots) {
            model.pending_reset = true;
            model.pending_reset_reasons |= kResetDimensions;
          }
        }
        continue;
      }
      selection_pending |= cache.count != stream->adaptive_session->ladder.count
          || cache.ladder.sizes != stream->adaptive_session->ladder.sizes;
    }
    if (selection_pending) {
      // A role's normal ProcessInline advances preparation before Record
      // reaches the next role. Adopt existing manual roles and reconcile the
      // shared selection first, so their old scratch is not counted outside
      // the group and an intermediate count cannot latch a false budget failure.
      for (uint32_t i = 0; i < 2; ++i) {
        if ((required_model_roles & (1u << i)) == 0) continue;
        const auto feature = features.find(stream->roles[i].Handle());
        if (feature == features.end() || (feature->second.adaptive_cache != nullptr
            && !feature->second.adaptive_cache->resident)) continue;
        auto selected = stream->adaptive_frame;
        selected.role = 1u << i;
        selected.slot = 0;
        SelectAdaptiveTier(&feature->second, stream->roles[i].Handle(), &selected, true,
            reinterpret_cast<const ID3D12Resource*>(&stream->roles[i]));
      }
    }
  }
  const auto pipeline_wait = [&](PipelinePreparationResult result) {
    present_prefg_attempts.fetch_add(1, std::memory_order_relaxed);
    const bool failed = result == PipelinePreparationResult::FAILED;
    CountNrDecline(failed ? NrDeclineReason::kFailureBackoff : NrDeclineReason::kSlotWarmupMaturation);
    slot->pipeline_pending = true;
    if (service_scope != nullptr) {
      fg::xefg::ObserveServiceHandoff(*service_scope,
          {.reason = (failed ? "pipeline_preparation_failed" : "pipeline_preparation_pending")});
      return (failed ? fg::Result::FAILED : fg::Result::PENDING);
    }
    return fg::Result::PREPARED;
  };
  const auto pipeline_preparation = PrepareAdaptivePipelines(stream->device, stream->adaptive_frame, base.hdr_mode, mask_pipeline);
  if (pipeline_preparation != PipelinePreparationResult::READY) {
    return pipeline_wait(pipeline_preparation);
  }
  if (coupled_ui && stream->color_pipeline == nullptr && stream->adaptive_session != nullptr
      && stream->adaptive_session->failed) {
    // Generic device pipelines may already be healthy, but that does not
    // authorize another attempt at this failed stream's missing color PSO.
    return pipeline_wait(PipelinePreparationResult::FAILED);
  }
  if (coupled_ui && !PrepareNativeColorInputs(stream, slot, input)) {
    if (codec_pipeline.incremental_preparation
        && (codec_pipeline.preparation_failed || pipeline_preparation_opportunity->deferred)) {
      return pipeline_wait(PrepareAdaptivePipelines(stream->device, stream->adaptive_frame, base.hdr_mode, mask_pipeline));
    }
    return fg::Result::NOT_SERVED;
  }
  const bool renderer_ready = may_compose_renderer && PrepareNativeColorInputs(stream, slot, input, renderer);
  if (codec_pipeline.incremental_preparation && pipeline_preparation_opportunity->created) {
    // Native color PSOs share this source's budget with codec/look.
    return pipeline_wait(PrepareAdaptivePipelines(stream->device, stream->adaptive_frame, base.hdr_mode, mask_pipeline));
  }
  if (stream->adaptive_session != nullptr && stream->adaptive_frame.enabled) {
    const size_t requested_slot = stream->adaptive_session->level;
    bool group_ready = true;
    bool missing_role = false;
    bool group_failed = false, group_budget = false;
    bool upper_ready = true;
    std::array<bool, adaptive_resolution::MAX_PREPARED_LEVELS> selected_ready;
    selected_ready.fill(true);
    size_t current_slot = adaptive_resolution::MAX_LEVELS;
    for (uint32_t i = 0; i < 2; ++i) {
      if ((required_model_roles & (1u << i)) == 0) continue;
      const auto feature = features.find(stream->roles[i].Handle());
      if (feature == features.end() || feature->second.adaptive_cache == nullptr
          || feature->second.adaptive_cache->identity != stream->adaptive_frame.layout_identity) {
        group_ready = false;
        missing_role = true;
        upper_ready = false;
        selected_ready.fill(false);
        continue;
      }
      auto& cache = *feature->second.adaptive_cache;
      PollAdaptiveCache(&cache);
      const size_t active = (AdaptiveTierUsable(cache, *stream->adaptive_session, cache.active) ? cache.active : 0u);
      if (current_slot == adaptive_resolution::MAX_LEVELS) {
        current_slot = active;
      } else if (current_slot != active) {
        current_slot = 0;
      }
      group_ready &= !cache.failed && !cache.budget_blocked
          && AdaptiveTierUsable(cache, *stream->adaptive_session, requested_slot);
      group_failed |= cache.failed;
      group_budget |= cache.budget_blocked;
      const auto& upper_state = (cache.active == 0 ? feature->second : cache.tiers[0].state);
      upper_ready &= cache.tiers[0].ready
          && std::none_of(std::begin(upper_state.slots), std::end(upper_state.slots),
              [](const auto& model) { return model.failed; });
      for (size_t tier = 0; tier < stream->adaptive_session->ladder.count; ++tier) {
        selected_ready[tier] &= tier < cache.count && cache.tiers[tier].ready
            && cache.ladder.sizes[tier] == stream->adaptive_session->ladder.sizes[tier];
      }
    }
    if (!stream->adaptive_session->settings.legacy_preparation) {
      uint32_t ready = 0;
      for (size_t tier = 0; tier < stream->adaptive_session->ladder.count; ++tier) ready += selected_ready[tier];
      const auto reason = (group_failed ? adaptive_resolution::Reason::FAILED
          : (group_budget ? adaptive_resolution::Reason::BUDGET : adaptive_resolution::Reason::PREPARING));
      if (stream->adaptive_session->settings.limited_residency) {
        stream->adaptive_session->UpdateTargetPreparation(stream->adaptive_frame.preparation_epoch,
            stream->adaptive_frame.generation, ready, static_cast<uint32_t>(stream->adaptive_session->ladder.count),
            group_ready, reason, SteadyNowNs());
      } else {
        stream->adaptive_session->UpdatePreparation(stream->adaptive_frame.preparation_epoch, ready,
            static_cast<uint32_t>(stream->adaptive_session->ladder.count), reason, SteadyNowNs());
      }
      group_ready &= stream->adaptive_session->TargetReady();
      PublishAdaptiveStatus(stream->adaptive_session->status);
    }
    const bool return_upper = upper_ready && (group_failed || group_budget
        || stream->adaptive_session->preparation_reason == adaptive_resolution::Reason::BUDGET);
    const size_t slot = (return_upper ? 0u : (group_ready ? requested_slot : (missing_role ? 0u : current_slot)));
    stream->adaptive_frame.slot = static_cast<uint32_t>(slot);
    stream->adaptive_frame.sizes = stream->adaptive_session->ladder.sizes[slot];
  }
  const bool private_xefg_neutral = (!use_app_motion && !warm_neutral && service_scope != nullptr);
  const std::optional<bool> synthetic_depth_inverted = (private_xefg_neutral || native_depth_plane
      ? std::optional{ResolveDepthInverted(contract.create_flags)} : std::nullopt);
  if (!use_app_motion && !warm_neutral) {
    auto& role = stream->roles[0];
    const auto flags = (private_xefg_neutral ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE);
    for (auto [surface, format] : {std::pair{&role.neutral_motion, DXGI_FORMAT_R16G16_FLOAT},
                                  std::pair{&role.neutral_depth, DXGI_FORMAT_R32_FLOAT}}) {
      if (*surface != nullptr && ((*surface)->GetDesc().Width != input.color_width
          || (*surface)->GetDesc().Height != input.color_height)) {
        RetirePresentResource(surface);
      }
      if (*surface != nullptr) continue;
      stream->submitted_neutral_depth_inverted.reset();
      if (!CreateScratchTexture(stream->device, input.color_width, input.color_height,
                                format, flags, kRead, surface, L"DLSS5 FG neutral NR guides")) {
        return fg::Result::FAILED;
      }
    }
  }
  auto* motion = (use_app_motion ? input.motion : stream->roles[0].neutral_motion);
  auto* depth = (real_depth ? input.depth : stream->roles[0].neutral_depth);
  // This borrowed NGX list has no ordered same-source model depth receipt.
  const auto depth_policy = (native_depth_plane ? std::optional{RequestedTemporalDepthPolicy()} : std::nullopt);
  if (native_depth_plane) {
    const uint32_t width = contract.input_width;
    const uint32_t height = contract.input_height;
    auto& plane = slot->native_depth_plane;
    if (plane != nullptr && (plane->GetDesc().Width != width || plane->GetDesc().Height != height)) {
      RetirePresentResource(&plane);
    }
    if (plane == nullptr && !CreateScratchTexture(stream->device, width, height, DXGI_FORMAT_R32_FLOAT,
            D3D12_RESOURCE_FLAG_NONE, kRead, &plane, L"NR Pre-FG depth plane")) {
      return fg::Result::FAILED;
    }
    const auto& cached_footprint = stream->native_depth_footprint.Footprint;
    if (stream->native_depth_upload == nullptr || cached_footprint.Width != width || cached_footprint.Height != height) {
      const auto plane_desc = plane->GetDesc();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      stream->device->GetCopyableFootprints(&plane_desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1,
          .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_UNKNOWN, .SampleDesc = {1, 0},
          .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      Microsoft::WRL::ComPtr<ID3D12Resource> upload;
      if (FAILED(stream->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
              D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) return fg::Result::FAILED;
      void* mapped = nullptr;
      const D3D12_RANGE no_read{};
      if (FAILED(upload->Map(0, &no_read, &mapped))) return fg::Result::FAILED;
      auto* row = static_cast<uint8_t*>(mapped) + footprint.Offset;
      for (uint32_t y = 0; y < height; ++y) {
        std::fill_n(reinterpret_cast<float*>(row + uint64_t{y} * footprint.Footprint.RowPitch), width, 0.5f);
      }
      upload->Unmap(0, nullptr);
      RetirePresentResource(&stream->native_depth_upload);
      stream->native_depth_upload = upload.Detach();
      stream->native_depth_footprint = footprint;
    }
    depth = plane;
  }
  if (warm_neutral) {
    RecordWarmPresentNeutralGuides(&shared_color->warm_neutral_guides, list);
    motion = shared_color->warm_neutral_guides.motion;
    depth = shared_color->warm_neutral_guides.depth;
  }
  const auto motion_state = (use_app_motion ? input.motion_state : kRead);
  const auto depth_state = (real_depth ? input.depth_state : kRead);
  if (motion == depth || motion == input.backbuffer || depth == input.backbuffer
      || motion == input.hudless || depth == input.hudless) return fg::Result::NOT_SERVED;
  submission::TrackUse(list, motion);
  submission::TrackUse(list, depth);
  if (native_depth_plane) {
    // Pre-FG records on the SDK's DIRECT or COMPUTE list. The copy orders the
    // full-domain .5 depth before Evaluate without a separate queue submission.
    submission::TrackUse(list, stream->native_depth_upload);
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = stream->native_depth_upload,
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = stream->native_depth_footprint};
    const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = depth, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    Transition(list, depth, kRead, D3D12_RESOURCE_STATE_COPY_DEST, 0);
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    Transition(list, depth, D3D12_RESOURCE_STATE_COPY_DEST, kRead, 0);
    slot->used_native_depth_plane = true;
  }
  if (private_xefg_neutral && synthetic_depth_inverted != stream->submitted_neutral_depth_inverted) {
    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    if (FAILED(stream->device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)))) {
      return fg::Result::FAILED;
    }
    // CPU-only RTVs are consumed by the recording; the tracked textures outlive the queue use.
    const auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
    const float depth_far = (*synthetic_depth_inverted ? 0.f : 1.f);
    for (const auto& [resource, value] : {std::pair{motion, 0.f}, std::pair{depth, depth_far}}) {
      const float clear[4]{value};
      stream->device->CreateRenderTargetView(resource, nullptr, rtv);
      Transition(list, resource, kRead, D3D12_RESOURCE_STATE_RENDER_TARGET, 0u);
      list->ClearRenderTargetView(rtv, clear, 0, nullptr);
      Transition(list, resource, D3D12_RESOURCE_STATE_RENDER_TARGET, kRead, 0u);
    }
    slot->recorded_neutral_depth_inverted = synthetic_depth_inverted;
  }
  Transition(list, motion, motion_state, kRead, 0u);
  Transition(list, depth, depth_state, kRead, 0u);
  const auto restore_guides = [&] {
    Transition(list, depth, kRead, depth_state, 0u);
    Transition(list, motion, kRead, motion_state, 0u);
  };
  // RecordInline checks the workset selected for each actual role after
  // SelectAdaptiveTier. The request is independent of standby preparation.
  const bool native_edit_reuse_frame = stream->native && native_parameters != nullptr
      && base_frame.reuse_edits && present_frame_policy::Known(base_frame) && real_depth && !coupled_ui;
  const bool edit_reuse_frame = xefg_edit_reuse_frame || native_edit_reuse_frame;
  const bool observes_output = (stream->native ? present_frame_policy::Known(base_frame) : edit_reuse_frame);
  base_frame.reuse_edits = edit_reuse_frame;
  if (service_scope == nullptr && base_claim == present_frame_policy::Claim::NEW_FRAME) {
    stream->base_frame_clock.frame.reuse_edits = edit_reuse_frame;
  }
  // Cache descriptors retain their sources. Stage the current original in
  // the existing private slot instead of retaining a DXGI backbuffer across ResizeBuffers.
  const bool borrow_color_inputs = native_parameters == nullptr
      && input.color_x == 0 && input.color_y == 0
      && backbuffer_desc.Width == input.color_width && backbuffer_desc.Height == input.color_height
      && !xefg_edit_reuse_frame;
  if (!borrow_color_inputs) {
    if (!renderer_ready) {
      CopyColor(list, slot->color[0], kRead, input.backbuffer, input.backbuffer_state,
                input.color_x, input.color_y);
    }
    if (has_hudless && !coupled_ui) {
      const uint32_t x = (native_hudless_region != nullptr ? native_hudless_region->x : input.color_x);
      const uint32_t y = (native_hudless_region != nullptr ? native_hudless_region->y : input.color_y);
      CopyColor(list, slot->color[1], kRead, input.hudless, input.hudless_state, x, y);
    }
  }
  if (may_compose_ui) {
    CopyColor(list, slot->original_hudless, kRead, slot->color[1], kRead);
  }
  gate_ever_opened.store(true, std::memory_order_relaxed);
  bool prepared = false;
  bool native_edit_recorded = false;
  uint32_t composed_roles = 0;
  const uint32_t diagnostic_interval = telemetry_seconds.load(std::memory_order_relaxed);
  const int64_t diagnostic_now = (gpu_timers_enabled.load(std::memory_order_relaxed)
      && diagnostic_interval != 0 ? SteadyNowNs() : 0);
  const bool log_frame = diagnostic_now != 0
      && diagnostic_now - stream->diagnostic_logged_ns >= static_cast<int64_t>(diagnostic_interval) * 1'000'000'000;
  if (log_frame) {
    stream->diagnostic_logged_ns = diagnostic_now;
  }
  // Both colors represent the same application frame. A second observation
  // after HUDLess evaluated would advance the global epoch behind its history
  // and reset that role again on the following frame. Model-only preparation
  // below also carries a local Reset which must not become a game scene cut.
  if (service_scope == nullptr && !base.game_frame_observed) ObserveGameFrame(contract);
  bool service_frame_observed = false;
  for (const uint32_t i : {1u, 0u}) {
    if (i == 1 && (!has_hudless || coupled_ui)) continue;
    if (i == 0 && renderer_ready) {
      // A declined composition still needs the original input for B's NR.
      CopyColor(list, slot->color[0], kRead, input.backbuffer, input.backbuffer_state);
    }
    auto& role = stream->roles[i];
    // Public motion relates adjacent application frames, not the last frame
    // for which a busy service could obtain a recording slot or NGX turn.
    // A cache output is a completed base frame without a new model call.
    const uint64_t previous_frame = (observes_output ? stream->last_output_frame[i] : stream->last_model_frame[i]);
    const bool reset_model_history = present_frame_policy::NeedsReset(previous_base, base_frame, previous_frame,
            game_reset || stream->epoch != input.epoch, role.real_guides != use_app_motion)
        || (!present_frame_policy::Known(base_frame) && input.application_frame != 0
            && previous_frame != 0 && input.application_frame != previous_frame + 1);
    const auto* model = (shared_color != nullptr && i == 0 ? shared_color->Handle() : role.Handle());
    FillPresentBlock(&role, slot->color[i], motion, depth, contract,
                     input.color_width, input.color_height, 1.f, contract.frame_reset, false, nullptr, model);
    role.parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, warm_neutral ? 0.f : input.jitter_x);
    role.parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, warm_neutral ? 0.f : input.jitter_y);
    PresentTarget target = base;
    target.base_frame = base_frame;
    target.guide_mode = guide_mode;
    target.look_native_motion = use_app_motion && !warm_neutral && input.motion == motion;
    const bool spatial_single_color = nr_foveated_enabled.load(std::memory_order_relaxed)
        && i == 0 && !has_hudless && !coupled_ui && input.ui == nullptr
        && !input.ui_composition && real_depth && target.look_native_motion
        && input.position_jitter_known
        && (target.hdr_mode == 0 || (target.hdr_mode == 2 && target.hdr_curve == 1u))
        && present_frame_policy::Known(base_frame) && base_frame.pass_count == 1 && base_frame.roles == 1;
    if (!spatial_single_color) {
      target.spatial_frame = {};
    } else if (!stream->native && service_scope != nullptr && input.output && !warm_neutral
               && std::isfinite(input.jitter_x) && std::isfinite(input.jitter_y)) {
      target.spatial_frame = base_frame;
      target.spatial_frame.output_epoch = input.output.generation;
    }
    if (target.look_native_motion) {
      target.temporal_native_jitter_uv = (input.position_jitter_known
          ? std::optional{std::array{input.jitter_x / static_cast<float>(input.guide_width),
                                   input.jitter_y / static_cast<float>(input.guide_height)}}
          : std::nullopt);
      target.look_native_jitter_unknown = !input.position_jitter_known;
    }
    target.synthetic_depth_inverted = synthetic_depth_inverted;
    if (native_depth_plane) {
      target.depth_matches_color = false;
      target.control_mask_present_estimated_depth = nullptr;
    }
    target.adaptive_output = input.output;
    target.native_fg_inputs = native_parameters != nullptr;
    auto adaptive_role = stream->adaptive_frame;
    adaptive_role.role = (i == 0 ? 1u : 2u);
    target.adaptive_frame = &adaptive_role;
    target.game_frame_observed = true;
    target.output_state = kRead;
    target.source_color = (borrow_color_inputs ? (i == 0 ? input.backbuffer : input.hudless) : nullptr);
    target.source_color_state = (i == 0 ? input.backbuffer_state : input.hudless_state);
    target.workset_key = reinterpret_cast<const ID3D12Resource*>(
        shared_color != nullptr && i == 0 ? static_cast<const void*>(&shared_color->warm_color.service_workset_key)
                                          : static_cast<const void*>(&role));
    target.capture_display = false;
    target.warm_neutral_guides = warm_neutral;
    target.ui_correction = i == 0 && base.ui_correction;
    target.guide_serial = (use_app_motion ? input.application_frame + 1 : 0u);
    target.domain = (i == 0 ? present_restore_scope::Domain::PRE_FG_BACKBUFFER
                            : present_restore_scope::Domain::PRE_FG_HUDLESS);
    target.original_identity = reinterpret_cast<uintptr_t>(i == 0 ? input.backbuffer : input.hudless);
    auto& recording = (*recordings)[i];
    const bool recorded_owner_contract = shared_color != nullptr && shared_color->warm_color.owner
        && WarmPresentColorCurrent(shared_color->warm_color, shared->identity, target, input.color_width, input.color_height);
    if (shared_color != nullptr && i == 0 && (!recorded_owner_contract
        || !WarmPresentSlotsMatch(*shared_color, list, contract, target, input.color_width, input.color_height))) {
      const auto existing = features.find(model);
      bool incompatible = false;
      bool pending = false;
      if (existing != features.end()) {
        for (uint32_t pass = 0; pass < 2; ++pass) {
          auto& model_slot = existing->second.slots[pass];
          if (model_slot.handle == nullptr) continue;
          const auto& creation = model_slot.creation_recording;
          const bool discarded = creation != nullptr && creation->closed.load() && !creation->submitted.load();
          pending |= !discarded && !WarmPresentCreationReady(&model_slot, list);
          incompatible |= discarded || (shared_color->warm_color.owner && !recorded_owner_contract)
              || !WarmPresentSlotContractMatches(model_slot, pass, contract, target,
                                                                         input.color_width, input.color_height);
        }
      }
      if (pending || (incompatible && shared->waits_for_outgoing_queue)) {
        slot->model_preparation_pending = true;
        CountNrDecline(NrDeclineReason::kSlotWarmupMaturation);
        fg::xefg::ObserveServiceHandoff(*service_scope, {.reason = "shared_model_preparation_pending"});
        restore_guides();
        return fg::Result::PENDING;
      }
      if (incompatible) {
        // The handles and parameter blocks must retire with their own family.
        // A different runtime flag alone leaves EnsureNrFeature's live slot intact.
        InvalidateWarmPresentColor(shared_color);
        shared->model_changed = true;
      }
      NrModelPreparationResult preparation;
      const bool accepted = PrepareNrModels(list, model, &role.parameters, target, &preparation);
      if (!accepted || preparation.state != NrModelPreparationState::READY) {
        const bool created = accepted && preparation.state == NrModelPreparationState::RECORDED;
        shared->model_changed |= preparation.created_mask != 0;
        recording.prepared = created;
        if (created) {
          recording.model_created_mask = preparation.created_mask;
          shared->recorded = DescribeWarmPresentColor(*shared_color, shared->identity, target, contract,
              input.color_width, input.color_height, true, real_depth, false, &input, shared->context);
          // The independent SR capture proves the layout. The prepared
          // group still uses neutral resources until this SDK supplies guides.
          shared->recorded->has_real_layout |= shared->ordinary_layout_serial != 0;
        } else if (preparation.state == NrModelPreparationState::PENDING) {
          slot->model_preparation_pending = true;
          fg::xefg::ObserveServiceHandoff(*service_scope, {.reason = "shared_model_preparation_pending"});
        }
        restore_guides();
        if (created) return fg::Result::PREPARED;
        if (slot->model_preparation_pending) return fg::Result::PENDING;
        return preparation.state == NrModelPreparationState::FAILED ? fg::Result::FAILED : fg::Result::NOT_SERVED;
      }
    }
    const auto present_group = adaptive_plan.At(stage_plan::Stage::PRESENT);
    if (service_scope != nullptr && !has_hudless && !stream->adaptive_frame.enabled && present_group.count == 1) {
      const auto feature = features.find(role.Handle());
      const auto flags = NrCreateFlags(contract.create_flags, target.hdr_mode != 0);
      const auto configuration = configuration_generation.load(std::memory_order_relaxed);
      const auto unchanged = [&] {
        if (feature == features.end()) return false;
        uint32_t work_width = 0, work_height = 0;
        ComputeNrWorkingResolution(input.color_width, input.color_height, contract.input_width, contract.input_height,
                                   work_width, work_height, present_group.begin);
        const auto& state = feature->second;
        const auto& model = state.slots[0];
        const auto physical = (model.spatial_model
            ? FoveatedWorkSize({.width = work_width, .height = work_height},
                  foveated_nr::MakeCenterAxes(ReadFoveatedLayout()))
            : adaptive_resolution::Sizes::value_type{.width = work_width, .height = work_height});
        const auto physical_flags = (model.spatial_model
            ? NrCreateFlags(contract.create_flags & ~(NVSDK_NGX_DLSS_Feature_Flags_MVJittered
                | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes), target.hdr_mode != 0) : flags);
        const bool current_spatial = !model.spatial_model || (nr_foveated_enabled.load(std::memory_order_relaxed)
            && present_frame_policy::Known(target.spatial_frame) && !control_mask_enabled.load()
            && !look_mode.load() && look_upsample.load() == look::kUpsampleClassic && !edit_reuse_enabled.load());
        return current_spatial && state.input_width == work_width && state.input_height == work_height
            && state.output_width == input.color_width && state.output_height == input.color_height
            && model.handle != nullptr && model.preparation_recording == nullptr
            && model.configuration_generation == configuration && model.nr_hdr_mode == target.hdr_mode
            && model.nr_create_flags == physical_flags
            && (!model.spatial_model || (model.create_input_width == physical.width
                && model.create_input_height == physical.height && model.create_output_width == physical.width
                && model.create_output_height == physical.height));
      };
      if (!unchanged()) {
        fg::xefg::PresentSubmissionFact preparation_fact{.reason = "model_preparation_slot_busy"};
        NrDeclineReason preparation_decline = NrDeclineReason::kCount;
        const auto prepare = [&]() -> NrModelPreparationState {
          auto candidate = std::ranges::find_if(stream->slots, [&](const auto& available) {
            return &available != slot && !available.quarantined && available.fence_value == 0;
          });
          if (candidate == stream->slots.end()) return NrModelPreparationState::PENDING;
          if (!BeginServiceRecording(stream, &*candidate)) {
            candidate->quarantined = true;
            preparation_fact.reason = "model_preparation_recording_failed";
            return NrModelPreparationState::FAILED;
          }
          bool close_attempted = false;
          const auto retire_recording = [&](Slot* prepared) {
            if (!close_attempted && FAILED(prepared->list->Close())) {
              prepared->quarantined = true;
            }
            submission::DiscardOwnedRecording(prepared->list, submission::RecordingOwner::kXeFg);
          };
          std::unique_ptr<Slot, decltype(retire_recording)> retirement(&*candidate, retire_recording);
          NrModelPreparationResult preparation;
          const bool prepared = PrepareNrModels(candidate->list, role.Handle(), &role.parameters, target, &preparation);
          preparation_decline = preparation.decline;
          if (!prepared || preparation.state != NrModelPreparationState::RECORDED) {
            preparation_fact.reason = (preparation.state == NrModelPreparationState::FAILED
                ? "model_preparation_failed" : "model_preparation_pending");
            if (preparation.recording != nullptr) {
              preparation_fact.recording = {preparation.recording->list, preparation.recording->generation};
            }
            return preparation.state;
          }
          close_attempted = true;
          if (FAILED(candidate->list->Close())) {
            candidate->quarantined = true;
            preparation_fact.reason = "model_preparation_close_failed";
            return NrModelPreparationState::FAILED;
          }
          submission::TrackUse(candidate->list, candidate->allocator);
          submission::TrackUse(candidate->list, candidate->list);
          ID3D12CommandList* creation_list = candidate->list;
          renodx::utils::directx::NativeFromReShadeProxy(&creation_list);
          if (!fg::xefg::WithServiceWritePermission(*service_scope, false, [&] {
                stream->queue->ExecuteCommandLists(1, &creation_list);
              })) {
            preparation_fact.reason = "write_permission_revoked";
            return NrModelPreparationState::PENDING;
          }
          candidate->fence_value = ++stream->submitted;
          const bool signaled = SUCCEEDED(stream->queue->Signal(stream->fence, candidate->fence_value));
          preparation_fact = {.reason = (signaled ? "model_preparation_gpu_pending" : "model_preparation_signal_failed"),
              .recording = submission::RecordingIdentity(candidate->list),
              .queue = reinterpret_cast<uintptr_t>(stream->queue), .fence = reinterpret_cast<uintptr_t>(stream->fence),
              .fence_value = candidate->fence_value, .signaled = signaled};
          retirement.reset();
          if (!signaled) {
            candidate->quarantined = true;
            return NrModelPreparationState::FAILED;
          }
          uint64_t completed = stream->fence->GetCompletedValue();
          if (completed < candidate->fence_value) {
            if (HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
              if (SUCCEEDED(stream->fence->SetEventOnCompletion(candidate->fence_value, event))) {
                WaitForSingleObject(event, kPresentSlotWaitMs);
              }
              CloseHandle(event);
            }
            completed = stream->fence->GetCompletedValue();
          }
          preparation_fact.completed_value = completed;
          if (completed == UINT64_MAX) {
            preparation_fact.reason = "model_preparation_device_removed";
            return NrModelPreparationState::FAILED;
          }
          if (completed < candidate->fence_value) return NrModelPreparationState::PENDING;
          // The slot fence proves queue completion. The original tracked
          // creation must also prove every required model on the color list.
          preparation_fact.reason = "model_preparation_proof_pending";
          const auto prepared_feature = features.find(role.Handle());
          if (prepared_feature == features.end() || preparation.required_mask == 0) {
            return NrModelPreparationState::PENDING;
          }
          for (uint32_t pass = 0; pass < kMaxNrPasses; ++pass) {
            if ((preparation.required_mask & (1u << pass)) == 0) continue;
            auto& model = prepared_feature->second.slots[pass];
            if (model.handle == nullptr || (!model.creation_completed && model.preparation_recording == nullptr)
                || !NrModelPreparationReady(&model, list)) return NrModelPreparationState::PENDING;
          }
          return NrModelPreparationState::READY;
        };
        const auto preparation_state = prepare();
        if (preparation_state != NrModelPreparationState::READY) {
          present_prefg_attempts.fetch_add(1, std::memory_order_relaxed);
          CountNrDecline(preparation_decline != NrDeclineReason::kCount ? preparation_decline
              : preparation_state == NrModelPreparationState::FAILED ? NrDeclineReason::kFailureBackoff
                                                                     : NrDeclineReason::kSlotWarmupMaturation);
          slot->model_preparation_pending = true;
          fg::xefg::ObserveServiceHandoff(*service_scope, preparation_fact);
          restore_guides();
          if (preparation_state == NrModelPreparationState::FAILED) return fg::Result::FAILED;
          return preparation_fact.signaled ? fg::Result::PREPARED : fg::Result::PENDING;
        }
      }
    }
    // Independent creation cannot claim the application version or consume
    // its reset. Those facts belong to the actual color-recording attempt.
    if (service_scope != nullptr && !service_frame_observed) {
      present_frame_policy::Observe(&stream->base_frame_clock, base_frame);
      stream->pending_xefg_game_reset = false;
      if (!base.game_frame_observed) ObserveGameFrame(contract);
      service_frame_observed = true;
    }
    if (reset_model_history || (shared_color != nullptr && !shared_color->warm_color.xefg)) {
      ResetPresentStreamHistory(shared_color != nullptr && i == 0 ? shared_color : &role);
    }
    role.real_guides = use_app_motion;
    bool touched = false;
    const EvaluateInFlightScope attempt(true);
    present_prefg_attempts.fetch_add(1, std::memory_order_relaxed);
    const uint64_t previous_capture_serial = screenshot::PendingModelCaptureSerial(list);
    const bool accepted = ProcessInline(list, model, &role.parameters, &touched, &target, &recording);
    slot->private_work_recorded |= shared_color == nullptr && accepted && touched;
    if (recording.adaptive_delivery.frame.delivery != nullptr) {
      stream->adaptive_frame.delivery = recording.adaptive_delivery.frame.delivery;
    }
    if (log_frame) {
      std::ostringstream line;
      line << "NR FG frame: route=" << (stream->native ? "native" : "xefg")
           << " role=" << (i == 1 ? "hudless" : "backbuffer")
           << " context=" << input.context << " epoch=" << input.epoch
           << " application_frame=" << input.application_frame
           << " present_id=" << input.present_id << " tagged_id=" << input.has_present_id
           << " previous_model_frame=" << stream->last_model_frame[i]
           << " previous_output_frame=" << stream->last_output_frame[i]
           << " guides=" << (native_depth_plane ? "real_motion" : (real_depth ? "real" : "neutral"))
           << " guide_frame_basis=" << (stream->native ? "native_fg_input" : "present_id")
           << " guide_serial=" << target.guide_serial << " constants=" << input.has_constants
           << " guide_size=" << contract.input_width << 'x' << contract.input_height
           << " color_size=" << input.color_width << 'x' << input.color_height
           << " color_format=" << backbuffer_desc.Format
           << " motion_format=" << motion->GetDesc().Format
           << " motion_size=" << motion->GetDesc().Width << 'x' << motion->GetDesc().Height
           << " motion_flags=" << motion->GetDesc().Flags
           << " depth_format=" << depth->GetDesc().Format
           << " depth_size=" << depth->GetDesc().Width << 'x' << depth->GetDesc().Height
           << " depth_flags=" << depth->GetDesc().Flags
           << " edit_requested=" << edit_reuse_enabled.load(std::memory_order_relaxed)
           << " edit_frame=" << (xefg_edit_reuse_frame ? base_sequence : 0u)
#if defined(NR_NEXUS_DEV_CONTROL)
           << " native_edit_frame=" << (native_edit_reuse_frame ? base_sequence : 0u)
#endif
           << " edit_refresh=" << edit_reuse_refreshes.load(std::memory_order_relaxed)
           << " edit_reuse=" << edit_reuse_reuses.load(std::memory_order_relaxed)
           << " edit_fallback=" << edit_reuse_fallbacks.load(std::memory_order_relaxed)
           << " motion_base=" << contract.motion_x << ',' << contract.motion_y
           << " depth_base=" << contract.depth_x << ',' << contract.depth_y
           << " motion_scale=" << contract.motion_scale_x << ',' << contract.motion_scale_y
           << " ngx_flags=" << contract.create_flags
           << " jitter=" << input.jitter_x << ',' << input.jitter_y << " input_reset=" << input.reset
           << " evaluate_mask=" << recording.model_evaluate_mask
           << " reset_mask=" << recording.model_reset_mask << " pass_mask=" << recording.model_pass_mask
           << " accepted=" << accepted << " output_ready=" << recording.output_ready
           << " reset_reasons=";
      for (uint32_t pass = 0; pass < kMaxNrPasses; ++pass) {
        if ((recording.model_evaluate_mask & (1u << pass)) == 0) continue;
        line << pass + 1 << ':' << HistoryResetReasonsText(recording.model_reset_reasons[pass]) << ';';
      }
      if (depth_policy.has_value()) {
        line << " depth_policy=" << static_cast<uint32_t>(*depth_policy)
             << " depth_source=" << (*depth_policy == temporal_backend::DepthPolicy::FIXED_PLANE ? "fixed_plane" : "fallback_plane")
             << " depth_reason=native_depth_missing";
      }
      line << " counter_basis=recorded_model_calls_not_GPU_completion";
      Log(reshade::log::level::info, line.str());
    }
    prepared |= recording.prepared;
    if (shared_color != nullptr && i == 0) {
      shared->model_changed |= recording.model_invoked || recording.model_created_mask != 0;
      if (accepted && recording.output_ready && recording.group_complete
          && recording.model_pass_mask == 3u && recording.model_evaluate_mask == 3u) {
        shared->recorded = DescribeWarmPresentColor(*shared_color, shared->identity, target, contract,
            input.color_width, input.color_height, true, real_depth, true, &input, shared->context);
      }
    }
    const bool complete_pair = (shared_color != nullptr && i == 0)
        ? shared->recorded.has_value()
        : (!base.native_prefg_resolution_pair || (NativePreFgResolutionPairAllowed(target)
            && recording.group_complete && recording.model_pass_mask == 3u));
    if (!accepted || !recording.output_ready || !complete_pair || (native_regional && !recording.group_complete)) {
      // Admission and History-order guards can defer a frame before any model
      // call. Actual Evaluate failures latch their own adaptive session.
      restore_guides();
      if (shared_color != nullptr && accepted && prepared) {
        // Shared creates return from PrepareNrModels above. ProcessInline's
        // prepared bit here means the workset was usable, with no new group.
        fg::xefg::ObserveServiceHandoff(*service_scope, {.reason = "shared_model_color_pending"});
        return fg::Result::PENDING;
      }
      if (!accepted || !prepared) return fg::Result::FAILED;
      if (service_scope == nullptr || std::ranges::any_of(*recordings, [](const auto& role_recording) {
            return role_recording.model_created_mask != 0;
          })) return fg::Result::PREPARED;
      return fg::Result::PENDING;
    }
    if (native_edit_reuse_frame) {
      // Native refresh records its anchor on the selected role's active slot.
      // The ordinary Present refresh flag does not describe this route.
      const auto feature = features.find(role.Handle());
      if (feature != features.end()) {
        const auto& anchor = feature->second.slots[0].edit_reuse;
        native_edit_recorded |= anchor != nullptr && anchor->valid && anchor->source_sequence == base_sequence;
      }
    }
    {
      const auto capture_serial = screenshot::PendingModelCaptureSerial(list);
      if (capture_serial != 0 && capture_serial != previous_capture_serial) {
        const auto capture_guide = [&](const char* name, ID3D12Resource* resource) {
          const auto desc = resource->GetDesc();
          if (!screenshot::PrepareDiagnosticPlane(stream->device, name, resource,
                  static_cast<uint32_t>(desc.Width), desc.Height, std::nullopt, true, capture_serial)) return;
          Transition(list, resource, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE, 0u);
          screenshot::RecordDiagnosticPlaneCopy(list, name, resource, capture_serial);
          Transition(list, resource, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead, 0u);
        };
        capture_guide("guide_depth", depth);
        capture_guide("guide_motion", motion);
        uint32_t no_game = 0;
        const bool declared = GetUIntIfPresent(native_parameters,
            NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, &no_game);
        std::scoped_lock lock(screenshot::internal::state_mutex);
        if (screenshot::internal::pending && screenshot::internal::pending->serial == capture_serial) {
          screenshot::internal::pending->meta += "guide_source=native_fg\nguide_real="
              + std::to_string(real_depth) + "\ndepth_plane=" + std::to_string(native_depth_plane)
              + "\nno_game_declared=" + std::to_string(declared)
              + "\nno_game_value=" + std::to_string(no_game) + "\n";
        }
      }
    }
    if (i == 1 && renderer_ready && recording.model_recorded && recording.group_complete && recording.model_pass_mask == 3u
        && recording.model_evaluate_mask == 3u && renderer->current.load(std::memory_order_acquire)) {
      RecordNativeColorInputs(stream, slot, list, input, renderer);
      slot->renderer_composition_recorded = true;
      composed_roles |= 1u;
      break;
    }
    // The SDK's explicit UI surface has its own composition contract.
    if (i == 1 && may_compose_ui) {
      const uint64_t pending_capture_serial = screenshot::PendingModelCaptureSerial(list);
      const uint64_t capture_serial = (pending_capture_serial != previous_capture_serial ? pending_capture_serial : 0);
      bool capture_was_complete = false;
      if (capture_serial != 0) {
        std::scoped_lock lock(screenshot::internal::state_mutex);
        if (screenshot::internal::pending && screenshot::internal::pending->serial == capture_serial) {
          capture_was_complete = screenshot::internal::pending->required_planes_complete;
          // A present may hand off this capture before all five copies are recorded.
          screenshot::internal::pending->required_planes_complete = false;
        }
      }
      const auto capture_plane = [&](const char* name, ID3D12Resource* source, D3D12_RESOURCE_STATES state) {
        if (capture_serial == 0 || source == nullptr) return;
        const auto desc = source->GetDesc();
        if (!screenshot::PrepareDiagnosticPlane(stream->device, name, source,
                static_cast<uint32_t>(desc.Width), desc.Height, std::nullopt, true, capture_serial)) return;
        submission::TrackUse(list, source);
        Transition(list, source, state, D3D12_RESOURCE_STATE_COPY_SOURCE, 0u);
        screenshot::RecordDiagnosticPlaneCopy(list, name, source, capture_serial);
        Transition(list, source, D3D12_RESOURCE_STATE_COPY_SOURCE, state, 0u);
      };
      const char* ui_plane = (input.ui == PreFgResource(native_parameters, NVSDK_NGX_DLSSG_Parameter_UIAlpha)
                                  ? "native_ui_alpha" : "native_ui_color");
      capture_plane(ui_plane, input.ui, input.ui_state);
      capture_plane("native_original_hudless", slot->original_hudless, kRead);
      capture_plane("native_enhanced_hdrhl", slot->color[1], kRead);
      capture_plane("native_pre_compose", slot->color[0], kRead);
      Transition(list, input.ui, input.ui_state, kRead, 0u);
      submission::TrackUse(list, input.ui);
      const uint32_t composed = ComposePresentPreFg(list, native_parameters, slot->color[0],
          slot->original_hudless, slot->color[0]->GetDesc(), kRead, slot->color[1], native_ui_window);
      Transition(list, input.ui, kRead, input.ui_state, 0u);
      capture_plane("native_post_compose", slot->color[0], kRead);
      if (capture_serial != 0) {
        std::scoped_lock lock(screenshot::internal::state_mutex);
        if (screenshot::internal::pending && screenshot::internal::pending->serial == capture_serial) {
          size_t recorded_planes = 0;
          for (const auto& plane : screenshot::internal::pending->planes) {
            if ((plane.name == ui_plane || plane.name == "native_original_hudless"
                 || plane.name == "native_enhanced_hdrhl" || plane.name == "native_pre_compose"
                 || plane.name == "native_post_compose") && plane.recorded && plane.error.empty()) {
              ++recorded_planes;
            }
          }
          screenshot::internal::pending->required_planes_complete = capture_was_complete && recorded_planes == 5;
        }
      }
      if (composed == 0) {
        composed_roles |= 1u;
        break;
      }
      if (native_ui_window != nullptr) {
        // Regional colour is delivered only as a pair built from one edited
        // scene; a busy compositor cannot trigger another NR group on BB.
        restore_guides();
        return fg::Result::PREPARED;
      }
    }
    if (i == 1 && may_compose) {
      if (native_edit_recorded) {
        // The active edit history belongs to HUDLess. Do not publish it next
        // to an independently refreshed BB when this frame's composition fails.
        restore_guides();
        return fg::Result::FAILED;
      }
      stream->adaptive_model_roles = 3;
      if (stream->adaptive_frame.enabled && stream->adaptive_frame.slot != 0) {
        const auto backbuffer = features.find(stream->roles[0].Handle());
        const auto cache = (backbuffer != features.end() ? backbuffer->second.adaptive_cache : nullptr);
        if (cache == nullptr || cache->identity != stream->adaptive_frame.layout_identity
            || cache->failed || cache->budget_blocked
            || !AdaptiveTierUsable(*cache, *stream->adaptive_session, stream->adaptive_frame.slot)
            || !cache->tiers[stream->adaptive_frame.slot].ready) {
          // A new fallback role cannot publish half a lower-resolution frame.
          // Its upper tier matures on the next application frame as a complete pair.
          restore_guides();
          return fg::Result::PREPARED;
        }
      }
    }
  }
  if (coupled_ui) {
    RecordNativeColorInputs(stream, slot, list, input);
    auto& role = stream->roles[1];
    const auto primary = features.find(stream->roles[0].Handle());
    const auto auxiliary = features.find(role.Handle());
    bool models_ready = primary != features.end() && auxiliary != features.end()
        && primary->second.input_width == auxiliary->second.input_width
        && primary->second.input_height == auxiliary->second.input_height;
    if (models_ready) {
      for (uint32_t pass = 0; pass < std::clamp(stack_passes.load(), 1u, kMaxNrPasses); ++pass) {
        const auto& model = auxiliary->second.slots[pass];
        models_ready &= model.handle != nullptr && model.nr_hdr_mode == base.hdr_mode
            && model.nr_create_flags == NrCreateFlags(contract.create_flags, base.hdr_mode != 0)
            && model.configuration_generation == configuration_generation.load();
      }
    }
    if (!models_ready) {
      FillPresentBlock(&role, input.hudless, motion, depth, contract,
                       input.color_width, input.color_height, 1.f, 1);
      PresentTarget target = base;
      auto adaptive_role = stream->adaptive_frame;
      adaptive_role.role = 2;
      target.adaptive_frame = &adaptive_role;
      target.game_frame_observed = true;
      target.source_color = nullptr;
      target.output_state = kRead;
      target.workset_key = reinterpret_cast<const ID3D12Resource*>(&role);
      target.capture_display = false;
      target.ui_correction = false;
      target.domain = present_restore_scope::Domain::PRE_FG_HUDLESS;
      target.original_identity = reinterpret_cast<uintptr_t>(input.hudless);
      AdaptiveRecording future_role;
      RecordInline(list, role.Handle(), &role.parameters, nullptr, &target, nullptr, true, &future_role);
      if (future_role.delivery.frame.delivery != nullptr) {
        ResolveAdaptiveDelivery(future_role.delivery, false);
      }
    }
  }
  restore_guides();
  const uint32_t output_roles = (has_hudless && !coupled_ui ? 3u : 1u);
  const auto group_result = PresentGroupResult(*recordings, output_roles, edit_reuse_frame, composed_roles);
  const bool recorded_edit = std::ranges::any_of(*recordings, [](const auto& recording) {
    return recording.edit_refreshed || recording.edit_reused;
  });
  if (present_frame_policy::Known(base_frame) && !group_result.complete && (stream->native || recorded_edit)) {
    return fg::Result::FAILED;
  }
  if (stream->native) {
    stream->native_edit_history = native_edit_recorded;
  }
  // Composition can consume only HUDLess; a failed composition falls back to
  // two model colors. Freeze the actual complete role set before submission.
  const uint32_t model_roles = output_roles & ~composed_roles;
  const auto& primary_delivery = (*recordings)[(model_roles & 1u) != 0 ? 0u : 1u].adaptive_delivery;
  auto& delivery = slot->adaptive_delivery;
  delivery = primary_delivery;
  delivery.frame.delivery = stream->adaptive_frame.delivery;
  delivery.complete &= group_result.complete;
  for (uint32_t i = 0; i < recordings->size(); ++i) {
    if ((model_roles & (1u << i)) == 0) continue;
    const auto& role = (*recordings)[i].adaptive_delivery;
    delivery.complete &= role.complete && role.frame.role == (1u << i)
        && role.source == stream->roles[i].Handle() && role.output == input.output
        && role.frame.session == delivery.frame.session
        && role.frame.application_frame == delivery.frame.application_frame
        && role.frame.generation == delivery.frame.generation
        && role.frame.preparation_epoch == delivery.frame.preparation_epoch
        && role.frame.layout_identity == delivery.frame.layout_identity
        && (role.frame.delivery == nullptr || role.frame.delivery == delivery.frame.delivery)
        && role.actual == delivery.actual;
  }
  stream->adaptive_model_roles = model_roles;
  stream->adaptive_required_roles = model_roles;
  if (delivery.frame.delivery != nullptr) {
    for (auto& segment : gpu_timers::internal::segments) {
      if (segment.adaptive.delivery == delivery.frame.delivery) {
        segment.adaptive.required_roles = model_roles;
      }
    }
  }
  if (input.application_frame != 0) {
    for (uint32_t i = 0; i < recordings->size(); ++i) {
      if ((*recordings)[i].model_recorded) {
        stream->last_model_frame[i] = base_sequence;
      }
      if ((*recordings)[i].output_ready) {
        stream->last_output_frame[i] = base_sequence;
      }
    }
  }
  *output_ready = true;
  slot->base_frame = base_frame;
  slot->base_frame_group = group_result;
  if (group_result.complete) {
    for (uint32_t i = 0; i < recordings->size(); ++i) {
      if ((model_roles & (1u << i)) != 0) slot->look_deliveries[i] = (*recordings)[i].look_delivery;
    }
  }
  return fg::Result::PREPARED;
}

inline void OnXeFGPresentDelivery(const fg::FrameInput& input, bool succeeded) noexcept {
  GuardHook([&] {
    RuntimeLock lock(runtime_mutex);
    const auto matches = [&](const Stream& stream) {
      return stream.awaiting_xefg_delivery && stream.epoch == input.epoch
          && stream.application_frame == input.application_frame
          && stream.xefg_delivery_output == input.output;
    };
    Stream* pending = nullptr;
    const auto it = streams.find({false, input.context});
    if (it != streams.end() && matches(it->second)) {
      pending = &it->second;
    } else {
      for (auto& [key, stream] : pending_service_streams) {
        if (key.second == input.context && matches(stream)) {
          pending = &stream;
          break;
        }
      }
    }
    if (pending == nullptr) return;
    auto& stream = *pending;
    stream.awaiting_xefg_delivery = false;
    if (!succeeded && stream.warm_color_owner) {
      const auto owner = present_streams.find(reinterpret_cast<const void*>(stream.warm_color_owner.swapchain));
      if (owner != present_streams.end()) {
        const auto& warm = owner->second.warm_color;
        if (warm.owner == stream.warm_color_owner && warm.delivery_context == input.context
            && warm.delivery_epoch == input.epoch && warm.delivery_frame == input.application_frame) {
          ResetPresentStreamHistory(&owner->second, kResetRecovery);
        }
      }
    }
    const auto delivery = std::exchange(stream.pending_xefg_delivery, {});
    auto monitor_delivery = std::exchange(stream.pending_monitor_delivery, {});
    const auto monitor_fence_value = std::exchange(stream.pending_monitor_fence_value, 0);
    for (const auto& claim : std::exchange(stream.pending_xefg_look, {})) {
      if (claim != nullptr) claim->Resolve(succeeded && monitor_fence_value != 0
          && monitor_delivery.output == input.output && stream.base_frame_clock.complete);
    }
    if (succeeded && monitor_fence_value != 0 && monitor_delivery.output == input.output && stream.base_frame_clock.complete
        && monitor_delivery.frame.sequence == input.application_frame) {
      const auto& prior = stream.monitor_delivery;
      if (prior.output != monitor_delivery.output || prior.configuration != monitor_delivery.configuration
          || prior.reset_epoch != monitor_delivery.reset_epoch
          || !present_frame_policy::SameSource(prior.frame, monitor_delivery.frame)
          || prior.frame.sequence + 1 != input.application_frame) {
        // A clean refusal never called us. The next accepted source must not
        // resurrect colour from before that real gap while its fence is pending.
        stream.monitor_delivery = {};
        stream.xefg_monitor_colors = {};
      }
      AcceptMonitorDelivery(&stream.monitor_delivery, monitor_delivery, SteadyNowNs());
      stream.xefg_monitor_colors[stream.xefg_monitor_next] = {stream.monitor_delivery, monitor_fence_value};
      stream.xefg_monitor_next = (stream.xefg_monitor_next + 1) % stream.xefg_monitor_colors.size();
    } else {
      stream.monitor_delivery = {};
      stream.xefg_monitor_colors = {};
    }
    ResolveAdaptiveDelivery(delivery, succeeded);
    if (succeeded) {
      Retire();
      return;
    }
    // The private list was submitted on the SDK queue. Keep its slot and
    // receipts while making the next application frame start fresh history.
    stream.base_frame_clock.complete = false;
    stream.result = fg::Result::FAILED;
    for (auto& receipt : stream.edit_reuse_monitor) {
      if (receipt.delivery_epoch == input.epoch && receipt.sequence == input.application_frame) {
        receipt = {};
      }
    }
    ResetPresentStreamHistory(&stream.roles[0]);
    if (input.hudless != nullptr && input.hudless != input.backbuffer) {
      ResetPresentStreamHistory(&stream.roles[1]);
    }
    Retire();
  });
}

// Caller owns runtime_mutex. An adopted ordinary color has already observed
// its application frame; receive only any still-unobserved raw Reset event.
inline void ObserveOrdinaryHandoffInput(const fg::FrameInput& input, bool reset_observed) {
  const auto existing = streams.find({false, input.context});
  const bool pending = existing != streams.end() && existing->second.pending_xefg_game_reset;
  if (!reset_observed && (pending || (input.has_constants && input.reset))) ObserveGameReset();
  if (existing != streams.end()) existing->second.pending_xefg_game_reset = false;
}

inline fg::Result Service(const fg::FrameInput& input) noexcept {
  try {
    const auto observe = [&](const char* reason) noexcept {
      fg::xefg::ObserveServiceHandoff(input, {.reason = reason});
    };
    const int64_t service_entry_ns = (xefg_gpu_capture_enabled.load(std::memory_order_relaxed) ? SteadyNowNs() : 0);
    observe("service_input_unavailable");
    if (!Requested() || input.queue == nullptr || input.backbuffer == nullptr
        || input.color_width == 0 || input.color_height == 0 || !input.fg_enabled) return fg::Result::NOT_SERVED;
    // AUTO composition may consume HUDLess too. If a mode change happened
    // after an omitted tag, retain the original frame instead of enhancing
    // only one of the SDK's color inputs.
    if (input.ui_composition && (input.ui_mode == 0 || input.ui_mode >= 3) && input.hudless == nullptr) {
      observe("required_hudless_missing");
      return fg::Result::NOT_SERVED;
    }
    const auto* backbuffer_identity = renodx::utils::directx::NativeIdentity(input.backbuffer);
    const auto* hudless_identity = renodx::utils::directx::NativeIdentity(input.hudless);
    if (backbuffer_identity == nullptr || (input.hudless != nullptr && hudless_identity == nullptr)) {
      return fg::Result::NOT_SERVED;
    }
    const bool distinct_hudless = hudless_identity != nullptr && hudless_identity != backbuffer_identity;
    observe("queue_unavailable");
    ID3D12CommandQueue* queue = input.queue;
    renodx::utils::directx::NativeFromReShadeProxy(&queue);
    if (!InstallQueueCompletionHooks(queue)) return fg::Result::NOT_SERVED;
    Microsoft::WRL::ComPtr<ID3D12Device> submit_device;
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&submit_device)))) return fg::Result::FAILED;
    PrepareRuntime(submit_device.Get());
    const BridgeDeviceLock device_lock;
    const ngx_serial::PresentTurn turn(true);
    observe("ngx_turn_unavailable");
    if (!turn.owns()) return fg::Result::NOT_SERVED;
    RuntimeLock lock(runtime_mutex);
    if (!Requested() || !fg::xefg::ServiceContextCurrent(input.context, input.epoch)) {
      observe("write_permission_revoked");
      Retire();
      return fg::Result::NOT_SERVED;
    }
    // The SDK submission queue can already have been unwrapped by its
    // caller. Use the actual current recording object independently of it.
    auto* device = BoundOriginalNrRecordingFace(submit_device.Get());
    const char* face_source = "bound original runtime";
    if (device == nullptr && input.recording_device != nullptr) {
      device = input.recording_device;
      face_source = "current SDK host object";
    }
    Microsoft::WRL::ComPtr<ID3D12Device> ordinary_face;
    output_framerate::OutputIdentity physical_owner;
    if (FullServiceBackbuffer(input)) {
      physical_owner = output_framerate::MatchPresentColorOwner(input.output,
          reinterpret_cast<uintptr_t>(backbuffer_identity));
    }
    const bool managed_color = physical_owner && fg::xefg::ServiceWriteCurrent(input);

    const auto ordinary = present_streams.find(reinterpret_cast<const void*>(physical_owner.swapchain));
    if (device == nullptr && managed_color && ordinary != present_streams.end()) {
      auto& proof = ordinary->second.ordinary_recording_face;
      const auto ordinary_queue = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(present_ring.queue));
      if (proof.BindingCurrent(physical_owner, ordinary_queue, present_ring.fence)
          && renodx::utils::directx::SameNativeObject(proof.device.Get(), submit_device.Get())) {
        const auto completed = proof.fence->GetCompletedValue();
        if (completed != UINT64_MAX && completed >= proof.fence_value) {
          ordinary_face = proof.device;
          device = ordinary_face.Get();
          face_source = "same output ordinary recording";
        } else if (completed == UINT64_MAX) {
          proof = {};
        }
      } else {
        proof = {};
      }
    }
    auto* native_swapchain = input.swapchain;
    const bool known_proxy_output = device == nullptr && renodx::utils::directx::NativeFromReShadeProxy(&native_swapchain);
    const bool needs_recording_face = managed_color || known_proxy_output;
    Microsoft::WRL::ComPtr<ID3D12Device> host_face;
    if (device == nullptr && input.queue != queue) {
      if (FAILED(input.queue->GetDevice(IID_PPV_ARGS(&host_face)))) {
        observe("original_runtime_recording_face_unavailable");
        return fg::Result::NOT_SERVED;
      }
      auto* native_face = host_face.Get();
      if (!needs_recording_face || renodx::utils::directx::NativeFromReShadeProxy(&native_face)) {
        device = host_face.Get();
        face_source = "SDK queue GetDevice";
      }
    }
    if (device == nullptr && managed_color && ordinary != present_streams.end()
        && ordinary->second.ordinary_observed_face_owner == physical_owner) {
      auto* const observed_face = ordinary->second.ordinary_observed_face.Get();
      auto* native_face = observed_face;
      if (renodx::utils::directx::NativeFromReShadeProxy(&native_face)) {
        device = observed_face;
        face_source = "same output ordinary host object";
      }
    }
    if (device == nullptr && !known_proxy_output && input.native_tag_recording_device == submit_device.Get()
        && (direct_device == nullptr || direct_device == submit_device.Get())) {
      // When there is no observed host face, a real native tag list is
      // stronger evidence than the interface returned by bare DXGI GetDevice.
      device = submit_device.Get();
      face_source = "current SDK native tag list";
    }
    if (device == nullptr && needs_recording_face && input.swapchain != nullptr
        && SUCCEEDED(input.swapchain->GetDevice(IID_PPV_ARGS(host_face.ReleaseAndGetAddressOf())))) {
      auto* native_face = host_face.Get();
      if (renodx::utils::directx::NativeFromReShadeProxy(&native_face)) {
        device = host_face.Get();
        face_source = "current swapchain host object";
      }
    }
    if (device == nullptr && needs_recording_face) {
      // A bare queue's GetDevice proves submission ownership, not the cold
      // NGX recording ABI. Let the current frame pass through until proven.
      observe("original_runtime_recording_face_pending");
      return fg::Result::PENDING;
    }
    if (device == nullptr) {
      device = submit_device.Get();
      face_source = "native SDK queue";
    }
    if (device != submit_device.Get() && !renodx::utils::directx::SameNativeObject(device, submit_device.Get())) {
      observe("original_runtime_recording_face_mismatch");
      return fg::Result::NOT_SERVED;
    }
    auto* const recording_device = device;
    if (bridge_pending_delivery_value == 0) {
      ReclaimCompletedBridgeRecordings();
    } else if (!RetireBridgeRecordings()) {
      observe("bridge_recordings_in_flight");
      return fg::Result::NOT_SERVED;
    }
    const std::array<submission::OutputUse, 2> colors{{
        {.resource = backbuffer_identity, .subresource = 0, .version = input.application_frame},
        {.resource = hudless_identity, .subresource = 0, .version = input.application_frame}}};
    const auto targets = std::span{colors}.first(distinct_hudless ? 2 : 1);
    WarmPresentQueueWaits handoff_waits;
    const auto color_ordered = [&](const std::pair<uint64_t, uint64_t>& recording, const PresentStream* shared) {
      FenceRef queue_fence;
      {
        std::shared_lock queue_lock(queue_completion_mutex);
        if (const auto tracked = queue_completions.find(queue); tracked != queue_completions.end()) {
          queue_fence = FenceRef(tracked->second.fence);
        }
      }
      if (shared != nullptr
          ? ProveWarmPresentQueueOrder(*shared, targets, recording, queue_fence.fence, &handoff_waits)
          : submission::OutputWriteOrdered(targets, recording, queue_fence.fence)) return true;
      observe("conflicting_output_recording");
      if (fg::xefg::ObservesServiceHandoff(input)) {
        GuardHook([&] {
          std::vector<submission::RecordingBlocker> blockers;
          submission::OutputWriteOrdered(targets, recording, queue_fence.fence, &blockers);
          char reason[176];
          std::snprintf(reason, sizeof(reason), "XeFG output color context=%llx epoch=%llu application_frame=%llu",
              static_cast<unsigned long long>(input.context), static_cast<unsigned long long>(input.epoch),
              static_cast<unsigned long long>(input.application_frame));
          LogRecordedWorkBlockers(reason, blockers);
        });
      }
      return false;
    };
    observe("previous_sdk_present_pending");
    if (const auto it = streams.find({false, input.context}); it != streams.end()) {
      auto& previous = it->second;
      if (previous.service_recording) return fg::Result::NOT_SERVED;
      if (previous.awaiting_xefg_delivery) {
        if (previous.epoch == input.epoch && previous.xefg_delivery_output == input.output) {
          return fg::Result::NOT_SERVED;
        }
        PreservePendingServiceStream(it);
      }
    }
    observe("private_recording_unavailable");
    auto& stream = streams[{false, input.context}];
    if (stream.device != nullptr && (stream.device != device || stream.queue != queue || stream.epoch != input.epoch)) {
      Release(&stream);
      stream = {};
    }
    if (stream.device == nullptr) {
      std::ostringstream message;
      message << "XeFG NR recording device: source=" << face_source << ", face=" << device
              << ", native submit device=" << submit_device.Get() << ", queue=" << queue
              << ", context=" << input.context << ", epoch=" << input.epoch
              << ", call=" << fg::xefg::ServiceCall(input);
      Log(reshade::log::level::info, message.str());
      stream.device = device;
      device->AddRef();
      stream.queue = queue;
      queue->AddRef();
      stream.epoch = input.epoch;
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&stream.fence)))) {
        Release(&stream);
        stream = {};
        return fg::Result::FAILED;
      }
    }
    if (stream.service_stopped) {
      stream.base_frame_clock = {};
      stream.has_frame = false;
      stream.service_exit_pending = false;
      stream.service_stopped = false;
      stream.continuing_submission = false;
      stream.last_model_frame[0] = stream.last_model_frame[1] = 0;
      stream.last_output_frame[0] = stream.last_output_frame[1] = 0;
      for (auto& role : stream.roles) {
        ResetPresentStreamHistory(&role);
      }
    }
    stream.service_recording = true;
    const auto service_recording = std::unique_ptr<Stream, void (*)(Stream*)>(&stream, [](Stream* active) {
      active->service_recording = false;
      Retire();
    });
    const present_frame_policy::Frame application_base{
        .kind = present_frame_policy::SourceKind::APPLICATION,
        .source = input.context, .generation = input.epoch, .sequence = input.application_frame,
        .pass_count = EvaluationStagePlan(stream.roles[0].Handle(), false).pass_count,
        .roles = (distinct_hudless ? 3u : 1u)};
    const auto application_claim = present_frame_policy::Classify(stream.base_frame_clock, application_base);
    if (application_claim == present_frame_policy::Claim::STALE) {
      observe("stale_application_frame");
      return fg::Result::NOT_SERVED;
    }
    if (application_claim == present_frame_policy::Claim::REPEATED
        || (!present_frame_policy::Known(application_base) && stream.has_frame
            && stream.application_frame == input.application_frame)) {
      observe("repeated_application_frame");
      return fg::Result::NOT_SERVED;
    }
    // A reset tagged only on a preparation frame still belongs to this owner.
    stream.pending_xefg_game_reset |= input.reset;
    const bool service_interval_available = service_entry_ns > stream.gpu_capture_entry_ns
        && stream.gpu_capture_entry_ns != 0 && stream.has_frame
        && input.application_frame == stream.application_frame + 1;
    const double service_interval_ms = (service_interval_available
        ? (service_entry_ns - stream.gpu_capture_entry_ns) / 1e6 : 0.);
    stream.gpu_capture_entry_ns = service_entry_ns;
    stream.has_frame = true;
    stream.application_frame = input.application_frame;
    ResolveAdaptiveDelivery(stream.pending_xefg_delivery, false);
    stream.pending_xefg_delivery = {};
    stream.pending_xefg_look = {};
    stream.awaiting_xefg_delivery = false;
    stream.result = fg::Result::NOT_SERVED;
    const uint64_t completed = stream.fence->GetCompletedValue();
    if (completed == UINT64_MAX) return fg::Result::FAILED;
    bool discarded = false;
    for (auto& candidate : stream.slots) {
      if (candidate.quarantined || candidate.fence_value == 0 || completed < candidate.fence_value
          || candidate.list == nullptr) continue;
      // These lists belong to the XeFG service and are submitted exactly once.
      // Discard all completed recordings, including slots a fast GPU no longer
      // selects. Their replayable uses otherwise block mask-off -> on adoption.
      if (FAILED(candidate.list->Reset(candidate.allocator, nullptr))) {
        candidate.quarantined = true;
        continue;
      }
      submission::OnCommandListReset(candidate.list);
      discarded = true;
      if (FAILED(candidate.list->Close())) {
        candidate.quarantined = true;
        continue;
      }
      candidate.fence_value = 0;
    }
    if (discarded) {
      PruneCompletedSubmissionUses();
    }
    Slot* slot = nullptr;
    for (auto& candidate : stream.slots) {
      if (!candidate.quarantined && (candidate.fence_value == 0
          || completed >= candidate.fence_value)) {
        slot = &candidate;
        break;
      }
    }
    if (slot == nullptr) return stream.result;
    if (!BeginServiceRecording(&stream, slot)) {
      stream.result = fg::Result::FAILED;
      return stream.result;
    }
    slot->model_preparation_pending = false;
    SharedPresentColor shared;
    bool submitted = false;
    bool close_attempted = false;
    const auto close_recording = [&] {
      close_attempted = true;
      return slot->list->Close();
    };
#if defined(NR_NEXUS_DEV_CONTROL)
    present_handoff_capture::Capture handoff_capture;
#endif
    const auto cancel_recording = [&](Slot*) noexcept {
      if (submitted) return;
      try {
        ResolveAdaptiveDelivery(slot->adaptive_delivery, false);
        slot->adaptive_delivery = {};
        if (!close_attempted) {
          if (gpu_timers::internal::current.active) {
            const auto& timing = gpu_timers::internal::segments[gpu_timers::internal::current.idx];
            if (timing.service_scope && timing.service_list == slot->list) {
              gpu_timers::End(slot->list, true);
            }
          }
          close_recording();
        }
        submission::DiscardOwnedRecording(slot->list, submission::RecordingOwner::kXeFg);
        if (shared.model_changed) {
          InvalidateWarmPresentColor(shared.owner);
        }
        if (slot->model_preparation_pending || slot->pipeline_pending || stream.adaptive_role_unavailable) {
          // The abandoned color list has no model work. Keep the earlier
          // preparation and the pipeline session's retry or failure state.
          stream.base_frame_clock.complete = false;
        } else {
          Invalidate(&stream);
        }
      } catch (...) {
      }
    };
    const std::unique_ptr<Slot, decltype(cancel_recording)> cancellation(slot, cancel_recording);
    Microsoft::WRL::ComPtr<ID3D12Device> list_device;
    if (FAILED(slot->list->GetDevice(IID_PPV_ARGS(&list_device))) || list_device.Get() != recording_device) {
      observe("original_runtime_recording_face_mismatch");
      return fg::Result::FAILED;
    }
    auto decline = NrDeclineReason::kNrRuntimeUnavailable;
    if (!EnsureDirectRuntime(slot->list, &decline, false)) {
      present_prefg_attempts.fetch_add(1, std::memory_order_relaxed);
      CountNrDecline(decline);
      if (decline == NrDeclineReason::kRuntimeSwitchPending) {
        observe("runtime_switch_pending");
        return fg::Result::PENDING;
      }
      observe("runtime_unavailable");
      return stream.result;
    }
    fg::FrameInput nr_input = input;
    if (!distinct_hudless) {
      nr_input.hudless = nullptr;
    }
    const bool exact_ui = nr_input.hudless != nullptr && input.ui_composition && input.ui_mode == 3
        && input.ui != nullptr
        && input.color_x == 0 && input.color_y == 0
        && input.ui->GetDesc().Width == input.color_width && input.ui->GetDesc().Height == input.color_height;
    if (!PrepareSurfaces(&stream, slot, nr_input, false, exact_ui)) {
      observe("private_surfaces_unavailable");
      close_recording();
      stream.result = fg::Result::FAILED;
      return stream.result;
    }
    PresentTarget target;
    target.original_signed_runtime = true;
    SnapshotPresentRestoreConfiguration(&target);
    target.adaptive_output = input.output;
    target.swapchain_identity = reinterpret_cast<uintptr_t>(input.swapchain);
    target.swapchain_format = input.backbuffer->GetDesc().Format;
    if (input.color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
      target.hdr_mode = 2;
      target.units = {codec::Encoding::Pq, true, 10000.f, true};
    } else if (input.color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
      target.hdr_mode = 1;
      target.units = {codec::Encoding::Linear, true, 80.f, false};
    } else if (input.color_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) {
      close_recording();
      return stream.result;
    }
    const float mod_white = (present_white_source.load() == 0u ? present_mod_white.load() : 0.f);
    const float white = (present_white_nits.load() > 0.f ? present_white_nits.load()
        : (mod_white > 0.f ? mod_white : (present_sdr_white.load() > 0.f
            ? present_sdr_white.load() : diffuse_white_nits.load())));
    const uint32_t mode = codec_mode.load();
    target.hdr_codec_mode = mode;
    target.hdr_curve = (FrameDisplayCodec(target, mode) ? 1u : (neural_floor_guard.load() ? 2u : 0u));
    target.hdr_white_nits = white;
    target.hdr_white_source = "configured_present_white";
    target.hdr_encoding = V6EncodingConstant(target.units);
    target.hdr_dark_gate = V6DarkGate(target.units);
    target.hdr_pedestal_cap = codec::BlackPedestalCap(target.units);
    target.hdr_pedestal = present_hdr_pedestal::Decide(target.hdr_pedestal.configuration,
        {.actual_present = true, .hdr_mode = target.hdr_mode, .v6_available = mode != 0u,
         .encoding_valid = target.hdr_mode == 2 || target.hdr_mode == 1,
         .absolute_units = target.units.absolute, .unit_nits = target.units.unit_nits,
         .display_codec = target.hdr_curve == 1u, .legacy_mode = target.hdr_pedestal.legacy_mode,
         .debug_bypass = target.diagnostic.bypass_hdr_pedestal});
    target.divisor = (target.hdr_mode != 0 && mode != 1u && mode != 3u
        ? codec::PresentDivisor(target.units, white, paper_white_scale.load(), pq_calibration.load()) : 0.f);
    target.ui_correction = present_ui_correction.load();
    if (physical_owner && WarmPresentBindingLive(recording_device) && WarmPresentColorEligible(target)
        && fg::xefg::ServiceWriteCurrent(input)) {
      shared.context = fg::xefg::ServiceOutputOwner(input);
      if (shared.context != nullptr) {
        const auto guide_mode = diagnostics::GuideMode(target.diagnostic.guides, present_guides.load(std::memory_order_relaxed));
        const bool real_guides = guide_mode != kPresentGuidesNever && input.motion != nullptr && input.depth != nullptr
            && input.guide_width != 0 && input.guide_height != 0;
        const auto owner_key = reinterpret_cast<const void*>(physical_owner.swapchain);
        if (real_guides
            && SubrectFits(input.motion_x, input.motion_y, input.guide_width, input.guide_height, input.motion->GetDesc())
            && SubrectFits(input.depth_x, input.depth_y, input.guide_width, input.guide_height, input.depth->GetDesc())) {
          shared.owner = &present_streams[owner_key];
        } else if (!real_guides && guide_mode == kPresentGuidesOptional) {
          const auto entry = present_streams.find(owner_key);
          const bool current_group = entry != present_streams.end()
              && WarmPresentColorCurrent(entry->second.warm_color, physical_owner, target, input.color_width, input.color_height);
          const bool has_layout = current_group && entry->second.warm_color.has_real_layout;
          if (has_layout) {
            shared.neutral = WarmNeutralGuideContract(entry->second.warm_color, input.color_width, input.color_height);
          }
          if (!current_group && (input.init_flags & (1u << 4)) == 0) {
            const auto now_ns = SteadyNowNs();
            const auto configuration = configuration_generation.load();
            const PresentGuideSet* latest = nullptr;
            for (const auto& set : present_guide_sets) {
              const auto& proof = set.cold_layout;
              if (proof.owner != physical_owner || proof.configuration != configuration || proof.recording == nullptr
                  || set.output_width != input.color_width || set.output_height != input.color_height
                  || now_ns - set.captured_ns > kPresentGuideMaxAgeNs
                  || (latest != nullptr && proof.serial <= latest->cold_layout.serial)) continue;
              latest = &set;
            }
            if (latest != nullptr) {
              const auto& guide = latest->contract;
              constexpr uint32_t layout_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted
                  | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
              const uint32_t flags = guide.create_flags & layout_flags;
              const bool depth_inverted = (flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
              std::vector<std::pair<FenceRef, uint64_t>> tokens;
              const auto marker_proof = submission::UseSubmissionTokens(latest->marker, &tokens, latest->cold_layout.recording.get());
              const bool completed = marker_proof == submission::UseSubmission::kRetiredOnce
                  || (marker_proof == submission::UseSubmission::kTokens && std::ranges::all_of(tokens, [](const auto& token) {
                       const auto value = token.first->GetCompletedValue();
                       return value != UINT64_MAX && value >= token.second;
                     }));
              if (completed && depth_inverted == ((input.init_flags & 1u) != 0)) {
                shared.neutral = WarmNeutralGuideContract({.guide_width = guide.input_width, .guide_height = guide.input_height,
                    .motion_x = guide.motion_x, .motion_y = guide.motion_y, .depth_x = guide.depth_x, .depth_y = guide.depth_y,
                    .flags = flags, .has_real_layout = true}, input.color_width, input.color_height);
                if (shared.neutral) {
                  shared.ordinary_layout_serial = latest->cold_layout.serial;
                }
              }
            }
          }
          if (!has_layout || shared.neutral) {
            shared.owner = &present_streams[owner_key];
          }
        }
        if (shared.owner != nullptr) {
          shared.identity = physical_owner;
        }
      }
    }
    // Inspect this same physical group before touching its slots or history.
    // Publication repeats the proof using the actual recording.
    if (!color_ordered({}, shared.owner)) return fg::Result::NOT_SERVED;
    shared.waits_for_outgoing_queue = !handoff_waits.empty();
    const EvaluateChainScope chain;
    // XeFG init flags are a different ABI from NGX feature flags. Motion
    // scale is already supplied in pixels by XeFG's public constants.
    nr_input.init_flags = ((input.init_flags & 1u) != 0 ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0)
        | ((input.init_flags & (1u << 4)) != 0 ? NVSDK_NGX_DLSS_Feature_Flags_MVJittered : 0)
        | (input.guide_width < input.color_width ? NVSDK_NGX_DLSS_Feature_Flags_MVLowRes : 0);
    if ((input.init_flags & (1u << 3)) != 0) {
      nr_input.motion_scale_x *= static_cast<float>(input.guide_width) * 0.5f;
      nr_input.motion_scale_y *= -static_cast<float>(input.guide_height) * 0.5f;
    }
    bridge::OwnedParameters composition;
    if (exact_ui) composition.Set(NVSDK_NGX_DLSSG_Parameter_UI, input.ui);
    bool output_ready = false;
    std::array<NrRecording, 2> recordings;
    const auto color_desc = input.backbuffer->GetDesc();
    const bool capture_service = xefg_gpu_capture_enabled.load(std::memory_order_relaxed)
        && control_mask_capture::Enabled() && gpu_timers_enabled.load(std::memory_order_relaxed)
        && nr_input.hudless == nullptr && !input.ui_composition && input.has_present_id && input.has_constants
        && input.depth != nullptr && input.motion != nullptr && input.guide_width != 0 && input.guide_height != 0
        && input.color_x == 0 && input.color_y == 0
        && color_desc.Width == input.color_width && color_desc.Height == input.color_height
        && stack_passes.load(std::memory_order_relaxed) == 1;
    const bool capture_timer = capture_service && gpu_timers::Begin(slot->list, device, "present",
        input.color_width, input.color_height, 0, 1, true, true);
    const uint32_t capture_index = gpu_timers::internal::current.idx;
    const auto finish_capture = [&] {
      if (!capture_service) return;
      uint32_t model_evaluates = 0;
      for (uint32_t mask = recordings[0].model_evaluate_mask; mask != 0; mask >>= 1) {
        model_evaluates += mask & 1u;
      }
      control_mask_capture::Context context{
          .requested_model = preset.load(std::memory_order_relaxed),
          .stage = static_cast<uint32_t>(stage_plan::Stage::PRESENT),
          .width = input.color_width, .height = input.color_height,
          .xefg_service = true, .application_frame = input.application_frame,
          .guide_serial = input.application_frame + 1, .stream_epoch = input.epoch,
          .service_entry_ns = service_entry_ns, .service_interval_ms = service_interval_ms,
          .service_interval_available = service_interval_available,
          .model_evaluates = model_evaluates, .refresh = recordings[0].model_recorded,
          .reuse = recordings[0].edit_reused, .output_ready = output_ready};
      std::snprintf(context.runtime_version, sizeof(context.runtime_version), "%s",
                    direct_runtime_requirements.file_version.c_str());
      const uint64_t token = control_mask_capture::Reserve(context,
          (capture_timer ? gpu_timers::internal::segments[capture_index].sequence : 0), service_entry_ns);
      if (capture_timer) {
        gpu_timers::internal::segments[capture_index].diagnostic_token = token;
        gpu_timers::End(slot->list, true);
      } else {
        control_mask_capture::Observe(gpu_timers::Stats{
            .state = gpu_timers::SampleState::PROOF_UNAVAILABLE, .measured_ns = gpu_timers::NowNs()}, token);
      }
    };
    stream.warm_color_owner = {};
    const auto recorded = Record(&stream, slot, slot->list, nr_input, target,
                                 &output_ready, &recordings, exact_ui ? &composition : nullptr, true, &input, &shared);
    const auto submit_neutral_guides = [&](bool signaled) {
      // The next recording uses the same queue; a cancelled or unproven fill cannot prime it.
      if (slot->recorded_neutral_depth_inverted.has_value()) {
        stream.submitted_neutral_depth_inverted = (signaled ? slot->recorded_neutral_depth_inverted : std::nullopt);
      }
      if (signaled && shared.neutral && shared.owner->warm_neutral_guides.upload != nullptr) {
        WarmPresentNeutralGuidesSubmitted(&shared.owner->warm_neutral_guides);
      }
    };
    const auto shared_owner_current = [&] {
      return shared.owner == nullptr || (WarmPresentBindingLive(recording_device)
          && output_framerate::MatchPresentColorOwner(input.output, reinterpret_cast<uintptr_t>(backbuffer_identity))
              == shared.identity);
    };
    const auto remember_shared = [&] {
      if (shared.recorded) {
        if (shared.ordinary_layout_serial != 0) {
          std::ostringstream message;
          message << "XeFG NR prepared with ordinary SR guide layout: capture=" << shared.ordinary_layout_serial
                  << ", " << shared.neutral->input_width << 'x' << shared.neutral->input_height
                  << ", flags=0x" << std::hex << shared.neutral->create_flags << std::dec
                  << ", call=" << fg::xefg::ServiceCall(input);
          LogPresent(reshade::log::level::info, message.str());
        }
        shared.owner->warm_color = std::move(*shared.recorded);
        owner_resident_nr_handles.insert(shared.owner->Handle());
        stream.warm_color_owner = shared.identity;
      }
    };
    uint32_t process_calls = 0;
    uint32_t evaluates = 0;
    uint32_t hudless_processes = 0;
    uint32_t backbuffer_processes = 0;
    const auto count_recording = [&](uint32_t role, const NrRecording& recording) {
      const bool attempted = recording.prepared || recording.model_invoked || recording.model_recorded
          || recording.output_ready || recording.group_complete || recording.model_pass_mask != 0;
      if (!attempted) return;
      ++process_calls;
      if (role == 1) {
        ++hudless_processes;
      } else {
        ++backbuffer_processes;
      }
      uint32_t mask = recording.model_evaluate_mask;
      while (mask != 0) {
        evaluates += mask & 1u;
        mask >>= 1u;
      }
    };
    count_recording(1, recordings[1]);
    count_recording(0, recordings[0]);
    fg::xefg::internal::RecordServiceStats(nr_input.diagnostic_context, process_calls, evaluates,
        hudless_processes, backbuffer_processes,
        hudless_processes != 0 && backbuffer_processes != 0,
        exact_ui && hudless_processes != 0 && backbuffer_processes == 0 && output_ready);
    if (slot->model_preparation_pending) {
      finish_capture();
      if (FAILED(close_recording())) {
        observe("model_preparation_wait_close_failed");
        slot->quarantined = true;
        stream.result = fg::Result::FAILED;
        return stream.result;
      }
      stream.result = recorded;
      return stream.result;
    }
    if (!output_ready) {
      const bool recorded_create = recorded == fg::Result::PREPARED;
      const bool submit_private_work = recorded == fg::Result::PENDING && slot->private_work_recorded;
      if (recorded != fg::Result::PENDING && !recorded_create && !slot->pipeline_pending) {
        observe("model_color_unavailable");
      }
      for (const auto& recording : recordings) {
        ResolveAdaptiveDelivery(recording.adaptive_delivery, false);
      }
      finish_capture();
      const bool closed = SUCCEEDED(close_recording());
      if (!closed && (slot->pipeline_pending || recorded == fg::Result::PENDING || recorded_create)) {
        observe(slot->pipeline_pending ? "pipeline_wait_close_failed"
            : recorded_create ? "model_preparation_close_failed" : "color_pending_close_failed");
        slot->quarantined = true;
        stream.result = fg::Result::FAILED;
        return stream.result;
      }
      if (recorded_create || submit_private_work) {
        // A partial role can record private GPU work while the application
        // frame remains unserved. Only successful Create earns preparation.
        for (uint32_t i = 0; i < recordings.size(); ++i) {
          if (recordings[i].model_invoked) ResetPresentStreamHistory(&stream.roles[i]);
        }
        const auto recording_id = submission::RecordingIdentity(slot->list);
        ID3D12CommandList* list = slot->list;
        renodx::utils::directx::NativeFromReShadeProxy(&list);
        submission::TrackUse(slot->list, slot->allocator);
        submission::TrackUse(slot->list, slot->list);
        if (shared.owner != nullptr && !color_ordered(recording_id, shared.owner)) return fg::Result::NOT_SERVED;
        if (!fg::xefg::WithServiceWritePermission(input, false, [&] {
              if (!shared_owner_current() || !EnqueueWarmPresentQueueWaits(queue, handoff_waits)) return false;
              queue->ExecuteCommandLists(1, &list);
              return true;
            })) {
          observe("write_permission_revoked");
          return fg::Result::NOT_SERVED;
        }
        submitted = true;
        slot->fence_value = ++stream.submitted;
        const bool signaled = SUCCEEDED(queue->Signal(stream.fence, slot->fence_value));
        const auto completed_value = stream.fence->GetCompletedValue();
        const bool submission_proven = signaled && completed_value != UINT64_MAX;
        submit_neutral_guides(submission_proven);
        if (submission_proven) {
          remember_shared();
        } else {
          if (shared.model_changed) {
            InvalidateWarmPresentColor(shared.owner);
          }
          slot->quarantined = true;
        }
        const char* reason = (recorded_create ? "model_preparation_submitted" : "private_work_submitted_without_color");
        if (!signaled) {
          reason = (recorded_create ? "model_preparation_signal_failed" : "private_work_signal_failed");
        } else if (completed_value == UINT64_MAX) {
          reason = (recorded_create ? "model_preparation_device_removed" : "private_work_device_removed");
        }
        fg::xefg::ObserveServiceHandoff(input,
            {.reason = reason,
             .recording = recording_id, .queue = reinterpret_cast<uintptr_t>(queue),
             .fence = reinterpret_cast<uintptr_t>(stream.fence), .fence_value = slot->fence_value,
             .completed_value = completed_value, .signaled = signaled});
        submission::DiscardOwnedRecording(slot->list, submission::RecordingOwner::kXeFg);
      }
      stream.result = (slot->quarantined ? fg::Result::FAILED : recorded);
      return stream.result;
    }
    const auto recording_id = submission::RecordingIdentity(slot->list);
    for (const auto& color : targets) {
      submission::TrackUse(slot->list, color.resource, submission::UseKind::kOutputColor, color);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    {
      const InjectedCommandScope injected;
      handoff_capture.Begin(slot->list, input.backbuffer, 0, input.backbuffer_state,
          {.producer = present_handoff_capture::Producer::XEFG, .output = input.output.swapchain,
           .context = input.context, .epoch = input.epoch, .app_frame = input.application_frame,
           .real_guides = stream.roles[backbuffer_processes != 0 ? 0 : 1].real_guides,
           .source_confirmed = present_frame_policy::Known(slot->base_frame), .output_generation = input.output.generation,
           .call = fg::xefg::ServiceCall(input), .source_sequence = slot->base_frame.sequence},
          RECT{static_cast<LONG>(input.color_x), static_cast<LONG>(input.color_y),
               static_cast<LONG>(input.color_x + input.color_width), static_cast<LONG>(input.color_y + input.color_height)});
    }
#endif
    CopyColor(slot->list, input.backbuffer, input.backbuffer_state, slot->color[0],
              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0, 0, input.color_x, input.color_y,
              input.color_width, input.color_height);
#if defined(NR_NEXUS_DEV_CONTROL)
    {
      const InjectedCommandScope injected;
      const auto& delivered_source = slot->adaptive_delivery;
      handoff_capture.RecordFinal(input.backbuffer_state,
          {.source = (delivered_source.source != nullptr ? reinterpret_cast<uintptr_t>(delivered_source.source)
                                                        : slot->base_frame.source),
           .reset = (recordings[0].model_reset_mask | recordings[1].model_reset_mask) != 0,
           .model_calls = evaluates, .reset_epoch = history_reset_epoch.load(std::memory_order_relaxed),
           .source_generation = (delivered_source.source != nullptr ? delivered_source.source_generation
                                                                   : slot->base_frame.generation),
           .output_ready = output_ready, .group_complete = slot->base_frame_group.complete, .delivery_recorded = true});
    }
#endif
    if (nr_input.hudless != nullptr && nr_input.hudless != input.backbuffer) {
      CopyColor(slot->list, input.hudless, input.hudless_state, slot->color[1],
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0, 0, input.color_x, input.color_y,
                input.color_width, input.color_height);
    }
    finish_capture();
    if (FAILED(close_recording())) {
      observe("private_close_failed");
      ResolveAdaptiveDelivery(slot->adaptive_delivery, false);
      stream.result = fg::Result::FAILED;
      return stream.result;
    }
    submission::TrackUse(slot->list, slot->allocator);
    submission::TrackUse(slot->list, slot->list);
    ID3D12CommandList* list = slot->list;
    renodx::utils::directx::NativeFromReShadeProxy(&list);
    if (!color_ordered(recording_id, shared.owner)) return fg::Result::NOT_SERVED;
    bool handoff_wait_failed = false;
    if (!fg::xefg::WithServiceWritePermission(input, true, [&] {
          if (!shared_owner_current()) return false;
          if (!EnqueueWarmPresentQueueWaits(queue, handoff_waits)) {
            handoff_wait_failed = true;
            return false;
          }
          queue->ExecuteCommandLists(1, &list);
          return true;
        })) {
      observe(handoff_wait_failed ? "handoff_queue_wait_failed" : "write_permission_revoked");
      return fg::Result::NOT_SERVED;
    }
    submitted = true;
    slot->fence_value = ++stream.submitted;
    const bool signaled = SUCCEEDED(queue->Signal(stream.fence, slot->fence_value));
    submit_neutral_guides(signaled);
    fg::xefg::ObserveServiceHandoff(input,
        {.reason = (signaled ? "color_submitted" : "color_signal_failed"),
         .recording = recording_id, .queue = reinterpret_cast<uintptr_t>(queue),
         .fence = reinterpret_cast<uintptr_t>(stream.fence), .fence_value = slot->fence_value,
         .completed_value = stream.fence->GetCompletedValue(), .signaled = signaled});
    submission::DiscardOwnedRecording(slot->list, submission::RecordingOwner::kXeFg);
#if defined(NR_NEXUS_DEV_CONTROL)
    handoff_capture.Submitted(queue, stream.fence, slot->fence_value, signaled);
#endif
    stream.xefg_delivery_output = input.output;
    stream.awaiting_xefg_delivery = true;
    fg::xefg::RegisterDeliveryCallback(OnXeFGPresentDelivery);
    if (!signaled) {
      if (shared.model_changed) {
        InvalidateWarmPresentColor(shared.owner);
      }
      ResolveAdaptiveDelivery(slot->adaptive_delivery, false);
      slot->look_deliveries = {};
      slot->quarantined = true;
      if (slot->adaptive_delivery.frame.enabled) {
        stream.base_frame_clock.complete = false;
        for (auto& role : stream.roles) {
          ResetPresentStreamHistory(&role);
        }
      } else {
        Invalidate(&stream);
      }
      stream.result = fg::Result::FAILED;
      return stream.result;
    }
    stream.result = fg::Result::SUBMITTED;
    remember_shared();
    stream.pending_xefg_delivery = std::exchange(slot->adaptive_delivery, {});
    stream.pending_xefg_look = std::exchange(slot->look_deliveries, {});
    present_frame_policy::Publish(&stream.base_frame_clock, slot->base_frame, true, slot->base_frame_group.complete);
    stream.pending_monitor_delivery = {.output = input.output, .configuration = configuration_generation.load(),
        .reset_epoch = history_reset_epoch.load(), .frame = slot->base_frame, .consumer = MonitorConsumer::XE_FG};
    stream.pending_monitor_fence_value = slot->fence_value;
    if (recordings[0].edit_monitor_delivery != EditReuseDelivery::NONE && nr_input.hudless == nullptr) {
      const auto surface = renodx::utils::directx::NativeIdentity(input.backbuffer);
      StoreEditReuseMonitorFrame(&stream.edit_reuse_monitor, {
          .delivery = recordings[0].edit_monitor_delivery, .reason = recordings[0].edit_monitor_reason,
          .stage = stage_plan::Stage::PRESENT, .configuration = configuration_generation.load(),
          .reset_epoch = history_reset_epoch.load(), .source_generation = input.epoch,
          .sequence = input.application_frame, .delivery_epoch = input.epoch, .recorded_ns = SteadyNowNs(),
          .device = renodx::utils::directx::NativeIdentity(device), .surface = surface,
          .output_width = input.color_width, .output_height = input.color_height, .handed_off = surface != nullptr});
    }
    PublishPresentRestoreOwner(present_restore_scope::Domain::PRE_FG_BACKBUFFER,
        target.restore_decision.reason, target.restore_contract_compatible,
        input.application_frame, target.restore_config_epoch, "fg_service_submitted");
    return stream.result;
  } catch (...) {
    return fg::Result::FAILED;
  }
}

}  // namespace fg_service

static constexpr std::array NATIVE_COLOR_INPUT_KEYS{
    NVSDK_NGX_DLSSG_Parameter_HUDLess, NVSDK_NGX_DLSSG_Parameter_UI};

// Caller holds runtime_mutex. A failed setter never relinquishes the private
// resource while this parameter block can still expose its pointer.
inline bool RestoreNativeParameterInputs(const NVSDK_NGX_Parameter* parameters, NativeParameterInputs* inputs,
                                         bool used_after_original_call) {
  bool restored = true;
  const auto read_binding = [parameters](const char* key) -> std::optional<ID3D12Resource*> {
    ID3D12Resource* resource = nullptr;
    const auto typed = parameters->Get(key, &resource);
    if (NVSDK_NGX_SUCCEED(typed)) return resource;
    void* pointer = nullptr;
    const auto untyped = parameters->Get(key, &pointer);
    if (NVSDK_NGX_SUCCEED(untyped)) return static_cast<ID3D12Resource*>(pointer);
    if (typed == NVSDK_NGX_Result_FAIL_MissingInput && untyped == NVSDK_NGX_Result_FAIL_MissingInput) return nullptr;
    return std::nullopt;
  };
  for (size_t index = 0; index < inputs->size(); ++index) {
    auto& input = (*inputs)[index];
    if (input.replacement == nullptr) continue;
    const char* key = NATIVE_COLOR_INPUT_KEYS[index];
    auto bound = read_binding(key);
    if (bound == input.replacement.Get()) {
      NVSDK_NGX_Parameter_SetVoidPointer(const_cast<NVSDK_NGX_Parameter*>(parameters), key, input.original.Get());
      bound = read_binding(key);
    }
    restored &= bound == input.original.Get();
    if (bound.has_value() && *bound != input.replacement.Get()) {
      if (used_after_original_call) {
        auto* retained = input.replacement.Detach();
        RetirePresentResource(&retained);
      } else {
        input.replacement.Reset();
      }
      input.original.Reset();
    }
  }
  return restored;
}

inline bool RecoverNativePreFgParameters(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Parameter* parameters) {
  const auto borrow = native_parameter_borrows.find(parameters);
  if (borrow == native_parameter_borrows.end()) return true;
  auto& inputs = borrow->second.inputs;
  RestoreNativeParameterInputs(parameters, &inputs, true);
  const bool retained = std::ranges::any_of(inputs, [](const auto& input) { return input.replacement != nullptr; });
  if (retained) {
    for (const auto& input : inputs) submission::TrackUse(list, input.replacement.Get());
  } else {
    native_parameter_borrows.erase(borrow);
  }
  return !retained;
}

inline uint64_t NativePreFgParameterBorrowSerial(const NVSDK_NGX_Parameter* parameters) {
  std::optional<RuntimeLock> lock;
  if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
  const auto borrow = native_parameter_borrows.find(parameters);
  return borrow == native_parameter_borrows.end() ? 0 : borrow->second.serial;
}

inline void RetireNativePreFgParameters(const NVSDK_NGX_Parameter* parameters, uint64_t serial) {
  std::optional<RuntimeLock> lock;
  if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
  const auto borrow = native_parameter_borrows.find(parameters);
  if (borrow == native_parameter_borrows.end() || borrow->second.serial != serial) return;
  for (auto& input : borrow->second.inputs) {
    auto* retained = input.replacement.Detach();
    RetirePresentResource(&retained);
  }
  native_parameter_borrows.erase(borrow);
}

inline void PreserveNativePreFgProof(
    const void* marker, const std::vector<submission::GenerationSubmission>& submissions) {
  native_tag_source::PreserveProof(marker, submissions);
  if (IsPresentGuideMarker(marker) || screenshot::WantsFinalPresent() || experimental_present_chain.load()) {
    PreservePresentCaptureProof(marker, submissions);
  }
  PreservePresentColourProof(marker, submissions);
  // An opt-out must still retain the previous producer's exact receipt so
  // a same-frame rollback never treats a pruned recording as unproven work.
  for (auto& [key, stream] : fg_service::streams) {
    if (stream.native_pair_producer_marker == nullptr || marker != stream.native_pair_producer_marker) continue;
    if (submissions.empty()) {
      stream.native_pair_discarded = true;
      continue;
    }
    for (const auto& proof : submissions) {
      if (std::pair{proof.list_identity, proof.recording_generation} != stream.native_pair_recording) continue;
      if (submissions.size() != 1 || !proof.CanSupplyContents()) {
        stream.native_pair_replayed = true;
        stream.native_pair_completion = {};
        stream.native_pair_completion_value = 0;
        continue;
      }
      stream.native_pair_completion = proof.fence;
      stream.native_pair_completion_value = proof.value;
    }
  }
}

inline void OnNativePresentPassthrough(PresentStream* owner) {
  const auto* feature = std::exchange(owner->native_fg_handle, nullptr);
  const auto binding = fg_service::native_bindings.find(native_fg_owner);
  if ((feature == nullptr || feature != native_fg_owner)
      && (binding == fg_service::native_bindings.end() || binding->second != reinterpret_cast<uintptr_t>(owner))) return;
  native_fg_owner = nullptr;
  native_fg_owner_identity.store(0, std::memory_order_release);
  native_fg_owns.store(false, std::memory_order_release);
  native_fg_marker.store(nullptr, std::memory_order_release);
  native_fg_continuing_submission.store(false, std::memory_order_release);
  native_fg_result.store(fg::Result::NOT_SERVED, std::memory_order_release);
}

inline bool OnNativeOutputOptionsChanged(const output_framerate::OutputIdentity& output, bool mode_enabled) {
  std::optional<RuntimeLock> lock;
  if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
  if (!output) {
    return std::ranges::any_of(present_streams, [](const auto& entry) {
      return entry.second.output && entry.second.native_fg_handle != nullptr;
    });
  }
  const auto owner = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
  if (owner == present_streams.end() || owner->second.output != output) return false;
  auto& present = owner->second;
  if (present.native_options_enabled == mode_enabled) return true;
  const bool reset = present.native_options_enabled.has_value() || !mode_enabled;
  present.native_options_enabled = mode_enabled;
  if (!reset) return true;
  ++present.native_options_revision;
  if (!mode_enabled) OnNativePresentPassthrough(&present);
  const auto context = reinterpret_cast<uintptr_t>(&present);
  const auto stream = fg_service::streams.find({true, context});
  if (stream != fg_service::streams.end() && stream->second.native_pending_parameters == nullptr) {
    fg_service::ResetNativeFrame(&stream->second);
  }
  return true;
}

inline void OnNativeFgFeatureReleased(const NVSDK_NGX_Handle* handle) {
  if (handle == nullptr) return;
  auto output = output_framerate::NativeFeatureOutput(reinterpret_cast<uintptr_t>(handle));
  const auto binding = fg_service::native_bindings.find(handle);
  for (auto& [_, owner] : present_streams) {
    if (!output && (owner.native_fg_handle == handle
            || (binding != fg_service::native_bindings.end() && binding->second == reinterpret_cast<uintptr_t>(&owner)))) {
      output = owner.output;
    }
    if (owner.native_fg_handle == handle) owner.native_fg_handle = nullptr;
  }
  output_framerate::ReleaseNativeFeature(reinterpret_cast<uintptr_t>(handle));
  if (const auto source = created_feature_ids.find(handle);
      source != created_feature_ids.end() && source->second == NVSDK_NGX_Feature_FrameGeneration) {
#if defined(NR_NEXUS_DEV_CONTROL)
    native_ui_alpha_observation::EndScope("fg_handle_released");
#endif
    if (output) native_tag_source::Reset(output);
  }
  if (native_fg_owner == handle) {
    native_fg_owner = nullptr;
    native_fg_owner_identity.store(0, std::memory_order_release);
    native_fg_owns.store(false, std::memory_order_release);
    native_fg_marker.store(nullptr, std::memory_order_release);
    native_fg_continuing_submission.store(false, std::memory_order_release);
    native_fg_result.store(fg::Result::NOT_SERVED, std::memory_order_release);
  }
  if (binding == fg_service::native_bindings.end()) return;
  if (const auto entry = fg_service::streams.find({true, binding->second});
      entry != fg_service::streams.end() && entry->second.native_handle == handle) {
    fg_service::ResetNativeFrame(&entry->second);
    entry->second.renderer_colors.Reset();
    entry->second.native_handle = nullptr;
    entry->second.native_pending_parameters = nullptr;
    entry->second.native_pending_redelivery = false;
  }
  fg_service::native_bindings.erase(binding);
}

// Caller holds runtime_mutex. Native game list generations retain their uses.
inline void RetireNativePresentOwner(PresentStream* owner) {
  OnNativePresentPassthrough(owner);
  if (owner->output) native_tag_source::Reset(owner->output);
  owner->native_color = {};
  owner->ordinary_color = {};
  owner->ordinary_color_guide_serial = 0;
  owner->native_options_enabled.reset();
  owner->native_options_revision = 0;
  const auto context = reinterpret_cast<uintptr_t>(owner);
  for (auto binding = fg_service::native_bindings.begin(); binding != fg_service::native_bindings.end();) {
    if (binding->second == context) {
      output_framerate::ReleaseNativeFeature(reinterpret_cast<uintptr_t>(binding->first));
      if (native_fg_owner == binding->first) {
        native_fg_owner = nullptr;
        native_fg_owner_identity.store(0, std::memory_order_release);
        native_fg_owns.store(false, std::memory_order_release);
        native_fg_marker.store(nullptr, std::memory_order_release);
        native_fg_continuing_submission.store(false, std::memory_order_release);
        native_fg_result.store(fg::Result::NOT_SERVED, std::memory_order_release);
      }
      binding = fg_service::native_bindings.erase(binding);
    } else {
      ++binding;
    }
  }
  if (const auto entry = fg_service::streams.find({true, context}); entry != fg_service::streams.end()) {
    fg_service::Release(&entry->second);
    fg_service::streams.erase(entry);
  }
}

inline void OnNativePresentStreamRetired(PresentStream* owner) {
  RetireNativePresentOwner(owner);
}

inline ID3D12Resource* RunNativePreFg(ID3D12GraphicsCommandList* list,
                                     const NVSDK_NGX_Parameter* parameters,
                                     const NVSDK_NGX_Handle* handle, bool* backbuffer_replaced,
                                     NativePreFgBindings* bindings) {
  uint32_t no_game = 0;
  const bool has_no_game = GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, &no_game);
  if (!has_no_game) {
    no_game = 0;
  }
  // The SDK can enter Evaluate while presenting a menu without a new game
  // frame. That call records no NR colour; do not consume its base-only turn.
  if (no_game == 0) {
    fg::native_options::BeginNativePreColour();
  }
  // Observation only. Log the first unmet condition, rather than attributing
  // a downstream NOT_SERVED verdict to an input that was never inspected.
  struct ExperimentalDiagnostic {
    bool enabled;
    ID3D12GraphicsCommandList* list;
    const NVSDK_NGX_Parameter* parameters;
    const NVSDK_NGX_Handle* handle;
    const char* reason = "entry_contract";
    const PresentStream* owner = nullptr;
    fg_service::Stream* stream = nullptr;
    std::array<NrRecording, 2> recordings{};
#if defined(NR_NEXUS_DEV_CONTROL)
    bool tag_input_eligible = false;
    bool tag_input_claimed = false;
    fg::native_options::frame_source::Frame tag_input_frame{.reason = "input_not_observed"};
    const char* tag_input_claim_reason = "not_attempted";
#endif
    ~ExperimentalDiagnostic() noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
      namespace trace = temporal_backend::xefg_stage_timing;
      if (TraceLoggingProviderEnabled(trace::Provider(), 5, 0)) {
        TraceLoggingWrite(trace::Provider(), "NativeFgNrAdmission", TraceLoggingLevel(5),
            TraceLoggingString(reason, "Reason"),
            TraceLoggingPointer(handle, "Feature"),
            TraceLoggingBool(owner != nullptr, "OutputMatched"),
            TraceLoggingUInt32(recordings[0].model_pass_mask | recordings[1].model_pass_mask, "PassMask"));
      }
#endif
      if (!enabled) return;
      try {
        static std::string last_signature;
        static ULONGLONG last_ms = 0;
        static uint32_t emitted = 0;
        const auto now = GetTickCount64();
        if (emitted >= 64 || (emitted != 0 && now - last_ms < 1000)) return;
        // Throttle observation too: an unchanged signature must not cause
        // resource/parameter queries on every later frame.
        last_ms = now;
        std::ostringstream line;
        line << "native-prefg-experiment reason=" << reason;
        const auto source = created_feature_ids.find(handle);
        line << " feature=" << (source == created_feature_ids.end() ? -1 : static_cast<int>(source->second));
        const auto uir = native_fg_ui_recomposition.find(handle);
        line << " uir=" << (uir == native_fg_ui_recomposition.end() ? -1 : static_cast<int>(uir->second));
        unsigned long long frame = 0;
        const auto frame_result = (parameters != nullptr ? parameters->Get(
            NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &frame) : NVSDK_NGX_Result_FAIL_InvalidParameter);
        static uint32_t identity_probes = 0;
        if (experimental_native_prefg_resolution.load() && parameters != nullptr && source != created_feature_ids.end()
            && source->second == NVSDK_NGX_Feature_FrameGeneration
            && GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames) == 0
            && identity_probes < 3) {
          // The public interface has no key/type enumeration. Compare all
          // documented Get overloads with an unset control, without writing
          // either key or treating a readable value as a proven frame token.
          bool alternate_readable = false;
          const auto probe = [&]<typename T>(const char* key, const char* type, T value) {
            const auto result = parameters->Get(key, &value);
            line << ' ' << type << "=[result=0x" << std::hex << static_cast<uint32_t>(result) << std::dec;
            if (NVSDK_NGX_SUCCEED(result)) {
              if constexpr (std::is_pointer_v<T>) {
                line << " nonnull=" << (value != nullptr);
              } else {
                line << " value=" << value;
              }
            }
            line << ']';
            return NVSDK_NGX_SUCCEED(result);
          };
          line << " identity_probe=" << ++identity_probes << "/3 frame_id_getters={";
          for (const char* key : {NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, "NRNexus.AbsentFrameIdentityControl"}) {
            line << " key=" << key;
            const bool readable_ull = probe(key, "ull", 0ull);
            const bool readable_ui = probe(key, "uint", 0u);
            const bool readable_i = probe(key, "int", 0);
            const bool readable_f = probe(key, "float", 0.f);
            const bool readable_d = probe(key, "double", 0.);
            const bool readable_p = probe(key, "voidp", static_cast<void*>(nullptr));
            const bool readable_11 = probe(key, "d3d11", static_cast<ID3D11Resource*>(nullptr));
            const bool readable_12 = probe(key, "d3d12", static_cast<ID3D12Resource*>(nullptr));
            if (std::string_view(key) == NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID) {
              alternate_readable = readable_ull || readable_ui || readable_i || readable_f
                  || readable_d || readable_p || readable_11 || readable_12;
            }
          }
          line << " } frame_id_class="
               << (NVSDK_NGX_SUCCEED(frame_result) ? "uint64_readable_semantics_unverified"
                   : (alternate_readable ? "alternate_getter_readable_semantics_unverified"
                                         : "unreadable_absence_or_type_unproven"));
          line << " known_backbuffer_control={";
          probe(NVSDK_NGX_DLSSG_Parameter_Backbuffer, "d3d12", static_cast<ID3D12Resource*>(nullptr));
          probe(NVSDK_NGX_DLSSG_Parameter_Backbuffer, "voidp", static_cast<void*>(nullptr));
          line << " }";
        }
        uint32_t index = 1;
        const bool index_available = GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, &index);
        const auto plan = RequestedStagePlan();
        line << " plan_valid=" << plan.valid << " mixed=" << plan.mixed << " passes=" << plan.pass_count
             << " present_passes=" << plan.At(stage_plan::Stage::PRESENT).count
             << " frame_id_available=" << NVSDK_NGX_SUCCEED(frame_result)
             << " frame_id_nonzero=" << (frame != 0)
             << " index_available=" << index_available << " index=" << index
             << " no_game=" << GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames);
        auto* back = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer);
        auto* hudless = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess);
        for (const auto& [name, key] : {std::pair{"back", NVSDK_NGX_DLSSG_Parameter_Backbuffer},
                 {"hudless", NVSDK_NGX_DLSSG_Parameter_HUDLess}, {"ui", NVSDK_NGX_DLSSG_Parameter_UI},
                 {"alpha", NVSDK_NGX_DLSSG_Parameter_UIAlpha}, {"depth", NVSDK_NGX_DLSSG_Parameter_Depth},
                 {"motion", NVSDK_NGX_DLSSG_Parameter_MVecs}}) {
          auto* resource = PreFgResource(parameters, key);
          const auto desc = (resource != nullptr ? resource->GetDesc() : D3D12_RESOURCE_DESC{});
          line << ' ' << name << "=[present=" << (resource != nullptr) << " size=" << desc.Width << 'x' << desc.Height
               << " format=" << static_cast<uint32_t>(desc.Format) << " back_alias="
               << (resource != nullptr && back != nullptr && renodx::utils::directx::SameNativeObject(resource, back))
               << " hudless_alias=" << (resource != nullptr && hudless != nullptr
                   && renodx::utils::directx::SameNativeObject(resource, hudless)) << ']';
        }
        for (uint32_t pass = 0; pass < 2; ++pass) {
          const auto resolution = CurrentPassResolution(pass);
          line << " pass" << pass + 1 << "=[follow=" << resolution.follow_input << " scale=" << resolution.scale << ']';
        }
        for (const char* key : {"DLSSG.MVecsSubrectBaseX", "DLSSG.MVecsSubrectBaseY",
                 "DLSSG.MVecsSubrectWidth", "DLSSG.MVecsSubrectHeight",
                 "DLSSG.DepthSubrectBaseX", "DLSSG.DepthSubrectBaseY"}) {
          uint32_t value = 0;
          const bool available = GetUIntIfPresent(parameters, key, &value);
          line << ' ' << key << "=[available=" << available << " value=" << value << ']';
        }
        for (uint32_t role = 0; role < recordings.size(); ++role) {
          const auto& record = recordings[role];
          line << " plane" << role << "=[prepared=" << record.prepared << " output_ready=" << record.output_ready
               << " model_invoked=" << record.model_invoked << " model_recorded=" << record.model_recorded
               << " edit_reused=" << record.edit_reused
               << " group_complete=" << record.group_complete
               << " model_evaluate_mask=" << record.model_evaluate_mask
               << " model_pass_mask=" << record.model_pass_mask << ']';
        }
        line << " fg_handle=" << handle << " owner=" << owner
             << " frame_id_get_result=" << static_cast<uint32_t>(frame_result)
             << " frame_id_type=uint64"
             << " guide_mode=" << present_guides.load()
             << " queue_tracking=" << queue_tracking_active.load();
#if defined(NR_NEXUS_DEV_CONTROL)
        if (std::string_view(reason) == "owner_missing") {
          const auto tag_observation = native_tag_source::Snapshot();
          line << " tag_input=[eligible:" << tag_input_eligible
               << ",available:" << tag_input_frame.available << ",claimed:" << tag_input_claimed
               << ",token:" << tag_input_frame.frame << ",epoch:" << tag_input_frame.epoch
               << ",reason:" << tag_input_frame.reason << ",pending:" << tag_observation.query_pending
               << ",claim:" << tag_input_claim_reason << ']';
        }
#endif
        if (stream != nullptr && stream->native_pair_producer_marker != nullptr) {
          std::vector<std::pair<FenceRef, uint64_t>> proofs;
          const auto state = submission::UseSubmissionTokens(stream->native_pair_producer_marker, &proofs);
          bool complete = !proofs.empty();
          for (const auto& [fence, value] : proofs) {
            const auto done = fence.fence->GetCompletedValue();
            complete &= done != UINT64_MAX && done >= value;
          }
          line << " producer_state=" << static_cast<uint32_t>(state) << " receipts=" << proofs.size()
               << " receipts_complete=" << complete << " cached=" << (stream->cached != nullptr)
               << " replayed=" << stream->native_pair_replayed << " discarded=" << stream->native_pair_discarded;
        } else {
          line << " producer=unavailable";
        }
        // Frame IDs and recording generations advance every frame. Keep
        // identity/contract/proof changes in the signature, but not counters.
        const auto signature = line.str();
        if (signature == last_signature) return;
        last_signature = signature;
        std::pair<uint64_t, uint64_t> recording{};
        {
          // Never create or advance a recording merely to explain a rejection.
          std::lock_guard lock(submission::tracker_mutex);
          const auto identity = submission::identity_by_pointer.find(list);
          if (identity != submission::identity_by_pointer.end()) {
            const auto state = submission::tracked_lists.find(identity->second);
            if (state != submission::tracked_lists.end()) recording = {identity->second, state->second.current};
          }
        }
        line << " frame_id=" << frame << " recording=" << recording.first << ':' << recording.second;
        line << " gpu_execution=unverified log_budget=" << ++emitted << "/64";
        LogPresent(reshade::log::level::info, line.str());
      } catch (...) {
        // Diagnostic allocation/logging must not change FG execution or unwind.
      }
    }
  } diagnostic{.enabled = experimental_native_prefg_resolution.load(), .list = list,
               .parameters = parameters, .handle = handle};
#if defined(NR_NEXUS_DEV_CONTROL)
  diagnostic.enabled |= edit_reuse_enabled.load() && edit_reuse_fg_experiment.load();
#endif
  if (backbuffer_replaced != nullptr) {
    *backbuffer_replaced = false;
  }
  // The overlay reads atomics without runtime_mutex. Publish a declined
  // recording on exit, not a transient outage before the model is called.
  struct DisplayRecording {
    bool preserve_current = false;
    fg::Result result = fg::Result::NOT_SERVED;
    ~DisplayRecording() {
      if (!preserve_current) {
        native_fg_continuing_submission.store(false, std::memory_order_release);
        native_fg_result.store(result, std::memory_order_release);
      }
    }
  } display_recording;
  diagnostic.reason = "xefg_owns_stream";
  if (fg::xefg::OwnsStream()) return nullptr;
  diagnostic.reason = "prefg_not_requested";
  if (!fg_service::Requested()) return nullptr;
  diagnostic.reason = "command_list_missing";
  if (list == nullptr) return nullptr;
  diagnostic.reason = "queue_tracking_unavailable";
  if (!queue_tracking_active.load(std::memory_order_acquire)) return nullptr;
  auto* backbuffer = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer);
  auto* hudless = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess);
  auto* ui = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UI);
  diagnostic.reason = "backbuffer_missing";
  if (backbuffer == nullptr) return nullptr;
  // FG inputs are NPS and outputs are UAV. Restoring an aliased input would
  // also overwrite FG's output, so reject the unsupported contract up front.
  for (const char* key : {NVSDK_NGX_DLSSG_Parameter_OutputReal,
                          NVSDK_NGX_DLSSG_Parameter_OutputInterpolated}) {
    diagnostic.reason = "fg_output_alias";
    if (auto* output = PreFgResource(parameters, key); output != nullptr
        && (output == backbuffer || renodx::utils::directx::SameNativeObject(output, backbuffer))) return nullptr;
  }
  const auto desc = backbuffer->GetDesc();
  const uint32_t color_x = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseX,
      GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectBaseX));
  const uint32_t color_y = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseY,
      GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectBaseY));
  const uint32_t color_width = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth,
      GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectWidth, static_cast<uint32_t>(desc.Width)));
  const uint32_t color_height = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight,
      GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectHeight, desc.Height));
  diagnostic.reason = "native_color_subrect_invalid";
  if (!SubrectFits(color_x, color_y, color_width, color_height, desc)) {
    display_recording.preserve_current = true;
    return nullptr;
  }
  const temporal_guides::Rect backbuffer_region{color_x, color_y, color_width, color_height};
  const bool regional_color = color_x != 0 || color_y != 0 || color_width != desc.Width || color_height != desc.Height;
  std::optional<temporal_guides::Rect> hudless_region;
  if (regional_color && hudless != nullptr && hudless != backbuffer) {
    constexpr std::array fields{NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseX,
        NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectWidth,
        NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectHeight};
    hudless_region = NativeFgColourWindow(parameters, hudless->GetDesc(), desc, backbuffer_region, fields);
    if (!hudless_region) {
      diagnostic.reason = "native_hudless_subrect_incompatible";
      display_recording.preserve_current = true;
      return nullptr;
    }
  }
  ID3D12Device* device = nullptr;
  diagnostic.reason = "list_device";
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
  auto device_release = std::unique_ptr<ID3D12Device, void (*)(ID3D12Device*)>(device,
      [](ID3D12Device* value) { value->Release(); });
  const auto identity = renodx::utils::directx::NativeIdentity(device);
  const native_tag_source::FrameRoles tagged_roles{
      .back_buffer = backbuffer,
      .depth = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_Depth),
      .motion = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_MVecs),
      .ui = ui,
      .alpha = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UIAlpha),
  };
  auto proved_output = output_framerate::FindPresentOutput(0,
      reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffer)));
  fg::native_options::frame_source::Frame tag_input_frame{.reason = "input_not_observed"};
  bool tag_input_claimed = false;
  uint32_t input_index = 0, input_no_game = 0;
  const auto input_feature = created_feature_ids.find(handle);
  const bool native_edit_requested = edit_reuse_enabled.load();
  if (hook_point.load() == kHookPresent && !fg::xefg::Enabled()
      && handle != nullptr && input_feature != created_feature_ids.end()
      && input_feature->second == NVSDK_NGX_Feature_FrameGeneration
      && hudless != nullptr && identity != nullptr
      && GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, &input_index) && input_index == 1
      && GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, &input_no_game) && input_no_game == 0) {
    const auto recording = submission::RecordingIdentity(list);
    const bool tracked_recording = recording.first != 0 && (recording.first >> 63) == 0 && recording.second != 0;
    tag_input_frame.reason = "recording_identity_unavailable";
    if (tracked_recording) {
      // This is the actual FG input even if NR has no Present owner or is
      // still warming. Claim identity only; all NR admission stays below.
      tag_input_frame = native_tag_source::CurrentFrame(hudless, list, 0, &tagged_roles, proved_output);
      if (tag_input_frame.available) {
        tag_input_claimed = native_tag_source::ClaimFrame(tag_input_frame, hudless, list, tagged_roles, proved_output);
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    diagnostic.tag_input_eligible = tracked_recording;
    diagnostic.tag_input_frame = tag_input_frame;
    diagnostic.tag_input_claimed = tag_input_claimed;
    if (tag_input_frame.available && diagnostic.enabled) {
      diagnostic.tag_input_claim_reason = native_tag_source::Snapshot().claim_reason;
    }
#endif
  }
  if (tag_input_claimed) {
    const auto tagged = output_framerate::NativeViewportOutput(tag_input_frame.viewport);
    if (proved_output && tagged && proved_output != tagged) return nullptr;
    if (tagged) proved_output = tagged;
  }
  PresentStream* owner = nullptr;
  for (auto& [key, candidate] : present_streams) {
    if (!candidate.d3d11 && candidate.prefg_target_valid
        && (!proved_output || candidate.output == proved_output || reinterpret_cast<uintptr_t>(key) == proved_output.swapchain)
        && (candidate.device_identity == identity || candidate.streamline_identity == identity)
        && candidate.backbuffer_width == desc.Width && candidate.backbuffer_height == desc.Height
        && ConcreteResourceFormat(candidate.backbuffer_format) == ConcreteResourceFormat(desc.Format)) {
      diagnostic.reason = "owner_ambiguous";
      if (owner != nullptr) return nullptr;
      owner = &candidate;
    }
  }
  diagnostic.reason = "owner_missing";
  if (owner == nullptr) return nullptr;
  diagnostic.owner = owner;
  uint32_t declared_index = 0;
  const bool has_index = GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, &declared_index);
  const uint32_t index = (has_index ? declared_index : 1u);
  output_framerate::NativeWorkerEvaluation worker_evaluation;
  uint64_t worker_source_serial = 0;
  if (handle != nullptr && bindings != nullptr && no_game == 0 && index == 1
      && !fg::native_options::InSdkPresent() && fg::native_options::ObservesPresentDecisions()) {
    uint32_t generated = 0;
    if (GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, &generated)) {
      worker_evaluation = output_framerate::BeginNativeWorkerEvaluation(owner->output,
          reinterpret_cast<uintptr_t>(owner->native_output_identity), GetCurrentThreadId(), generated, SteadyNowNs());
      if (worker_evaluation.output) {
        static uint64_t next_worker_source = 0;  // runtime_mutex
        worker_source_serial = ++next_worker_source;
        // Keep the one-shot route ticket even if the NR stack declines.
        bindings->worker_evaluation = worker_evaluation;
        bindings->worker_source_serial = worker_source_serial;
      }
    }
  }
  const uint32_t guide_mode = diagnostics::GuideMode(owner->prefg_target.diagnostic.guides,
      present_guides.load(std::memory_order_relaxed));
  const auto public_mode = output_framerate::NativeMode(proved_output);
  const bool public_off = (public_mode ? *public_mode == 0
      : !proved_output && native_fg_public_off.load(std::memory_order_acquire));
  diagnostic.reason = "public_fg_off_without_present_decisions";
  if (public_off && !fg::native_options::ObservesPresentDecisions()) return nullptr;
  const auto backbuffer_identity = renodx::utils::directx::NativeIdentity(backbuffer);
  const auto color_version = (proved_output && proved_output == owner->output
      ? PresentColourVersion(*owner, backbuffer_identity) : 0);
  const auto& ordinary = owner->ordinary_color;
  const auto active_present = ordinary_present_attempts.find(reinterpret_cast<const void*>(ordinary.attempt.owner));
  const bool same_attempt = active_present != ordinary_present_attempts.end()
      && active_present->second.attempt == ordinary.attempt && !active_present->second.producer_conflict;
  if (ordinary.executed && proved_output && ordinary.output == proved_output
      && ordinary.backbuffer == reinterpret_cast<uintptr_t>(backbuffer_identity)
      && (same_attempt || (color_version != 0 && color_version == owner->ordinary_color_guide_serial))) {
    const auto completed = (present_ring.fence != nullptr
            && reinterpret_cast<uintptr_t>(present_ring.fence) == ordinary.submission.fence
        ? present_ring.fence->GetCompletedValue() : ordinary.submission.completed_value);
    const bool ordered = ordinary.proofs_healthy && ordinary.submission.signaled
        && (ordinary.proofs_complete || (completed != UINT64_MAX && completed >= ordinary.submission.fence_value));
    const bool complete = ordinary.output_ready && ordinary.group_complete && ordinary.subresource == 0
        && ordinary.x == color_x && ordinary.y == color_y && ordinary.width == color_width && ordinary.height == color_height
        && (hudless == nullptr || renodx::utils::directx::NativeIdentity(hudless) == backbuffer_identity)
        && ui == nullptr && tagged_roles.alpha == nullptr;
    diagnostic.reason = (ordered && complete && color_version != 0
        ? "ordinary_color_already_delivered" : "ordinary_color_write_owned");
    display_recording.preserve_current = true;
    return nullptr;
  }
  if (proved_output && handle != nullptr && no_game == 0) {
    owner->native_fg_handle = handle;
  }
  auto* current_depth = tagged_roles.depth;
  auto* current_motion = tagged_roles.motion;
  const auto motion_desc = (current_motion != nullptr ? current_motion->GetDesc() : D3D12_RESOURCE_DESC{});
  const uint32_t guide_width = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_MVecsSubrectWidth,
                                       static_cast<uint32_t>(motion_desc.Width));
  const uint32_t guide_height = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_MVecsSubrectHeight, motion_desc.Height);
  const uint32_t motion_x = GetUInt(parameters, "DLSSG.MVecsSubrectBaseX");
  const uint32_t motion_y = GetUInt(parameters, "DLSSG.MVecsSubrectBaseY");
  const bool current_guides = current_depth != nullptr && current_motion != nullptr
      && guide_width != 0 && guide_height != 0 && no_game == 0;
  const auto pair_plan = RequestedStagePlan();
  const bool resolution_pair = !regional_color && experimental_native_prefg_resolution.load()
      && pair_plan.valid && !pair_plan.mixed && pair_plan.pass_count == 2
      && pair_plan.At(stage_plan::Stage::PRESENT).count == 2;
  unsigned long long frame_id = 0;
  if (NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &frame_id))) frame_id = 0;
  const auto sdk_frame = fg::native_options::CurrentPresentFrame(owner->native_output_identity, backbuffer);
#if defined(NR_NEXUS_DEV_CONTROL)
  {
    namespace trace = temporal_backend::xefg_stage_timing;
    if (TraceLoggingProviderEnabled(trace::Provider(), 5, 0)) {
      TraceLoggingWrite(trace::Provider(), "NativeFgNrInputFrame", TraceLoggingLevel(5),
          TraceLoggingUInt64(frame_id, "NgxFrame"), TraceLoggingUInt32(index, "NgxPhase"),
          TraceLoggingBool(sdk_frame.available, "SdkFrameValid"),
          TraceLoggingUInt32(sdk_frame.frame, "SdkFrame"), TraceLoggingString(sdk_frame.reason, "SdkReason"),
          TraceLoggingBool(tag_input_claimed, "TagClaimed"), TraceLoggingUInt32(tag_input_frame.frame, "TagFrame"));
    }
  }
#endif
  uint64_t claimed_tag_epoch = (tag_input_claimed ? tag_input_frame.epoch : 0);
  if (index > 1 || (!tag_input_claimed && !sdk_frame.available && tag_input_frame.epoch != 0)) {
    const auto previous = fg_service::streams.find({true, reinterpret_cast<uintptr_t>(owner)});
    if (previous != fg_service::streams.end() && previous->second.native_edit_source
        && previous->second.native_edit_source_is_tagged && previous->second.native_handle == handle
        && (index > 1 || tag_input_frame.epoch == previous->second.native_edit_source_epoch)) {
      claimed_tag_epoch = previous->second.native_edit_source_epoch;
    }
  }
  const auto tagged_frame = native_tag_source::CurrentFrame(hudless, list, claimed_tag_epoch, &tagged_roles, owner->output);
  const auto tagged_output = (tagged_frame.available
      ? output_framerate::NativeViewportOutput(tagged_frame.viewport) : output_framerate::OutputIdentity{});
  const bool native_tag_frame = tagged_output && tagged_output.device == reinterpret_cast<uintptr_t>(identity)
      && tagged_output == output_framerate::MatchNativeSwapchain(reinterpret_cast<uintptr_t>(owner->native_output_identity));
  if (native_tag_frame && sdk_frame.available && tagged_frame.frame != sdk_frame.frame) {
    diagnostic.reason = "native_tag_conflicts_with_sdk_frame";
    display_recording.preserve_current = true;
    return nullptr;
  }
  const auto native_frame = (native_tag_frame ? tagged_frame : sdk_frame);
  auto* ui_alpha = tagged_roles.alpha;
  uint32_t motion_jittered = 0;
  float jitter_x = 0.f, jitter_y = 0.f, motion_scale_x = 1.f, motion_scale_y = 1.f;
  const bool has_jitter_x = GetFloatIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_JitterOffsetX, jitter_x);
  const bool has_jitter_y = GetFloatIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_JitterOffsetY, jitter_y);
  const bool has_scale_x = GetFloatIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MvecScaleX, motion_scale_x);
  const bool has_scale_y = GetFloatIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MvecScaleY, motion_scale_y);
  const bool has_jitter_flag = GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MvecJittered, &motion_jittered);
  const bool finite_motion_parameters = std::isfinite(jitter_x) && std::isfinite(jitter_y)
      && std::isfinite(motion_scale_x) && std::isfinite(motion_scale_y);
  const bool frame_parameters = has_no_game && no_game == 0 && has_index && index >= 1
      && has_jitter_x && has_jitter_y && has_scale_x && has_scale_y && finite_motion_parameters
      && has_jitter_flag && motion_jittered == 0;
  bool verified_native_motion = false;
  if ((guide_mode == kPresentGuidesRequired || (guide_mode != kPresentGuidesNever && current_depth == nullptr))
      && current_motion != nullptr && no_game == 0 && index >= 1
      && finite_motion_parameters && (motion_jittered == 0 || (has_jitter_x && has_jitter_y))
      && motion_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && motion_desc.DepthOrArraySize == 1
      && motion_desc.SampleDesc.Count == 1 && (motion_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0
      && SubrectFits(motion_x, motion_y, guide_width, guide_height, motion_desc)) {
    const auto* motion_identity = renodx::utils::directx::NativeIdentity(current_motion);
    if (motion_identity != nullptr && motion_identity != backbuffer_identity
        && motion_identity != renodx::utils::directx::NativeIdentity(hudless)
        && motion_identity != renodx::utils::directx::NativeIdentity(ui)
        && motion_identity != renodx::utils::directx::NativeIdentity(ui_alpha)) {
      Microsoft::WRL::ComPtr<ID3D12Device> motion_device;
      if (SUCCEEDED(current_motion->GetDevice(IID_PPV_ARGS(&motion_device)))) {
        const auto* motion_device_identity = renodx::utils::directx::NativeIdentity(motion_device.Get());
        // The owner already relates the recording device's Streamline and native faces.
        verified_native_motion = motion_device_identity != nullptr
            && (motion_device_identity == identity || motion_device_identity == owner->device_identity
                || motion_device_identity == owner->streamline_identity);
      }
    }
  }
  const bool nr_native_guides = current_guides && (guide_mode != kPresentGuidesRequired || verified_native_motion);
  const bool native_depth_fallback = current_depth == nullptr && verified_native_motion
      && (native_frame.available || (has_no_game && frame_id != 0));
  const auto source_feature = created_feature_ids.find(handle);
  const auto uir = native_fg_ui_recomposition.find(handle);
  const bool ui_recomposition = uir != native_fg_ui_recomposition.end() && uir->second;
  const bool coupled_ui = fg_service::NeedsNativeColorCoupling(
      {.backbuffer = backbuffer, .hudless = hudless, .ui = ui}, parameters, ui_recomposition);
  const auto* ui_identity = static_cast<const void*>(nullptr);
  std::optional<NativeFgUiWindow> regional_ui;
  if (hudless_region) {
    // The SDK prefers a separate UI alpha resource when both are supplied.
    auto* const resource = (ui_alpha != nullptr ? ui_alpha : ui);
    if (!ui_recomposition || resource == nullptr || present_pre_fg.load() == kPresentPreFgTwoPass) {
      diagnostic.reason = "native_color_subrect_composition_unavailable";
      display_recording.preserve_current = true;
      return nullptr;
    }
    constexpr std::array alpha_fields{NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectBaseX,
        NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectWidth,
        NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectHeight};
    constexpr std::array ui_fields{NVSDK_NGX_DLSSG_Parameter_UISubrectBaseX, NVSDK_NGX_DLSSG_Parameter_UISubrectBaseY,
        NVSDK_NGX_DLSSG_Parameter_UISubrectWidth, NVSDK_NGX_DLSSG_Parameter_UISubrectHeight};
    const auto ui_desc = resource->GetDesc();
    const auto window = NativeFgColourWindow(parameters, ui_desc, desc, backbuffer_region,
        ui_alpha != nullptr ? alpha_fields : ui_fields);
    ui_identity = renodx::utils::directx::NativeIdentity(resource);
    if (!window || ui_identity == nullptr || (ui_desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) {
      diagnostic.reason = "native_ui_subrect_incompatible";
      display_recording.preserve_current = true;
      return nullptr;
    }
    regional_ui = {.resource = resource, .region = *window, .alpha = ui_alpha != nullptr};
  }
  bool native_edit_source = !regional_color && native_frame.available && frame_parameters
      && source_feature != created_feature_ids.end() && source_feature->second == NVSDK_NGX_Feature_FrameGeneration
      && pair_plan.valid && !pair_plan.mixed && pair_plan.pass_count == 1 && !resolution_pair && !coupled_ui
      && !public_off && (nr_native_guides || native_depth_fallback) && !fg::xefg::Enabled();
  if (native_edit_source && native_tag_frame && index == 1) {
    native_edit_source = claimed_tag_epoch != 0 && tagged_frame.epoch == claimed_tag_epoch
        && tagged_frame.frame == tag_input_frame.frame
        && tagged_frame.generation == tag_input_frame.generation;
  }
  if (native_edit_source && !native_tag_frame && index == 1) {
    native_edit_source = InstallMixedPresentCopyHooks(list);
  }
  fg_service::NativeInputBinding native_inputs;
  if (native_edit_source || native_depth_fallback) {
    native_inputs = {.resources = tagged_roles.Identities(),
        .hudless = renodx::utils::directx::NativeIdentity(hudless),
        .motion_and_jitter = {motion_scale_x, motion_scale_y, jitter_x, jitter_y},
        .guide_rectangles = {
            motion_x, motion_y, guide_width, guide_height,
            GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseX),
            GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseY),
            GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_DepthSubrectWidth),
            GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_DepthSubrectHeight)},
        .depth_inverted = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_DepthInverted) != 0,
        .motion_jittered = motion_jittered != 0};
  }
  // Preserve the producer's uint32 identity including frame zero. Wrap is a
  // discontinuity to the cache, rather than an invented application clock.
  const uint64_t native_edit_sequence = (native_edit_source ? static_cast<uint64_t>(native_frame.frame) + 1 : 0);
  const present_frame_policy::Frame native_base_frame{
      .kind = (native_tag_frame ? present_frame_policy::SourceKind::TAGGED_RESOURCE : present_frame_policy::SourceKind::SDK_SCOPE),
      .source = (native_edit_source ? reinterpret_cast<uintptr_t>(owner->native_output_identity) : 0),
      .generation = native_frame.generation, .sequence = native_edit_sequence,
      .sequence_period = uint64_t{1} << 32,
      .pass_count = pair_plan.pass_count, .roles = (hudless != nullptr && hudless != backbuffer ? 3u : 1u),
      .reuse_edits = native_edit_requested};
#if defined(NR_NEXUS_DEV_CONTROL)
  if (native_edit_requested && edit_reuse_fg_experiment.load()) {
    static int64_t last_observation_ns = 0;
    static uint32_t observations = 0;
    const auto now = SteadyNowNs();
    if (observations < 32 && now - last_observation_ns >= 1'000'000'000) {
      last_observation_ns = now;
      const auto observation = fg::native_options::frame_source::Snapshot();
      const auto tag_observation = native_tag_source::Snapshot();
      std::ostringstream line;
      line << "NR native edit source: available=" << native_frame.available
           << " reason=" << native_frame.reason << " token=" << native_frame.frame
           << " epoch=" << native_frame.epoch << " generation=" << native_frame.generation
           << " parameters=" << frame_parameters << " index=" << declared_index
           << " real_guides=" << current_guides << " route=" << native_edit_source
           << " source_provider=" << (native_tag_frame ? "tagged_resource" : "sdk_scope")
           << " tag_source_reason=" << tagged_frame.reason
           << " tag=[legacy:" << tag_observation.legacy_calls << ",framed:" << tag_observation.for_frame_calls
           << ",legacy_hudless:" << tag_observation.legacy_hudless_calls
           << ",framed_hudless:" << tag_observation.for_frame_hudless_calls
           << ",hudless:" << tag_observation.hudless_calls << ",scopes:" << tag_observation.scope_enters
           << ",copies:" << tag_observation.copy_calls << ",scoped:" << tag_observation.scoped_copies
           << ",matches:" << tag_observation.source_matches << ",published:" << tag_observation.publish_count
           << ",claimed:" << tag_observation.claim_count << ",pending:" << tag_observation.query_pending
           << ",removed:" << tag_observation.removal_count << ",live:" << tag_observation.live_versions
           << ",framed_last:" << tag_observation.last_frame_bound << ",tag_token:" << tag_observation.tag_frame
           << ",tag_viewport:" << tag_observation.tag_viewport << ",token:" << tag_observation.frame
           << ",viewport:" << tag_observation.viewport << ",life:" << tag_observation.lifecycle
           << ",native:" << tag_observation.tag_native << ",source:" << tag_observation.source_identity
           << ",clone:" << tag_observation.clone_identity << ",input:" << tag_observation.query_identity
           << ",list:" << tag_observation.list_identity << ",recording:" << tag_observation.recording_list
           << '/' << tag_observation.recording_generation << ",hooks:" << tag_observation.hooks_ready
           << ",gate:" << tag_observation.gate_reason << ",scope:" << tag_observation.scope_reason
           << ",copy:" << tag_observation.copy_reason << ",finish:" << tag_observation.finish_reason
           << ",claim:" << tag_observation.claim_reason << ",direct_block:" << tag_observation.direct_block_reason
           << ",remove:" << tag_observation.removal_reason << ",resets:" << tag_observation.reset_count << ']'
           << " hook_facts=" << fg::native_options::FrameHookFacts()
           << " sdk_ready=" << fg::native_options::ObservesPresentDecisions()
           << " current_thread=" << observation.current_thread << " tls_depth=" << observation.tls_depth
           << " binding_active=" << observation.binding_active << " binding_available=" << observation.binding_available
           << " marker_published=" << observation.marker_published << " marker_thread=" << observation.marker_thread
           << " sampled_epoch=" << observation.marker_epoch << " marker_reason=" << observation.marker_reason
           << " sdk_enters=" << observation.events.sdk_enters << " sdk_exits=" << observation.events.sdk_exits
           << " sdk_active=" << observation.events.sdk_active
           << " event_sequence=" << observation.events.sequence << " sampled_qpc=" << observation.qpc
           << " feature=" << handle << " output=" << owner->native_output_identity << " list=" << list;
      const auto append_event = [&](const char* name, const fg::native_options::frame_source::Event& event) {
        line << ' ' << name << "=[seq:" << event.sequence << ",qpc:" << event.qpc
             << ",thread:" << event.thread << ",marker:" << event.marker << ",frame:" << event.frame
             << ",output:" << event.output << ",depth:" << event.depth << ",ok:" << event.success << ']';
      };
      append_event("marker_enter", observation.events.marker_enter);
      append_event("marker_return", observation.events.marker_return);
      append_event("sdk_enter", observation.events.sdk_enter);
      append_event("sdk_exit", observation.events.sdk_exit);
      const auto append_gateway = [&](const char* name, const fg::native_options::frame_source::EvaluateBinding& request) {
        line << ' ' << name << "=[call:" << request.call << ",parent:" << request.parent
             << ",feature:" << request.feature << ",frame:" << request.frame
             << ",command_buffer:" << request.command_buffer << ",inputs:" << request.inputs
             << ",depth:" << request.depth << ",dlssg_call:" << request.dlssg_call
             << ",dlssg_frame:" << request.dlssg_frame << ']';
      };
      append_gateway("evaluate_current", observation.current_evaluate);
      const auto& evaluated = observation.evaluations;
      line << " evaluate_calls=" << evaluated.enters << " evaluate_returns=" << evaluated.returns
           << " evaluate_active=" << evaluated.active << " ngx_observed_calls=" << evaluated.ngx_calls
           << " ngx_fg_calls=" << evaluated.ngx_fg_calls << " ngx_fg_nested=" << evaluated.ngx_fg_nested
           << " ngx_fg_under_dlssg=" << evaluated.ngx_fg_under_dlssg;
      for (uint32_t index = 0; index < evaluated.features.size(); ++index) {
        const auto& feature = evaluated.features[index];
        line << " evaluate_bucket" << index << "=[calls:" << feature.enters << ",returns:" << feature.returns
             << ",active:" << feature.active << ",ngx_calls:" << feature.ngx_calls
             << ",ngx_fg_calls:" << feature.ngx_fg_calls << ']';
        for (const auto& [name, event] : {std::pair{"evaluate_enter", &feature.enter},
                 {"evaluate_exit", &feature.returned}}) {
          if (event->request.call == 0) continue;
          const auto event_name = std::string(name) + std::to_string(index);
          line << ' ' << event_name << "=[seq:" << event->cpu.sequence << ",qpc:" << event->cpu.qpc
               << ",thread:" << event->cpu.thread << ",returned:" << event->returned
               << ",result:" << event->result << ']';
          append_gateway((event_name + "_request").c_str(), event->request);
        }
      }
      for (const auto& [name, event] : {std::pair{"ngx_enter", &evaluated.ngx_enter},
               {"ngx_exit", &evaluated.ngx_return}, {"ngx_fg_enter", &evaluated.ngx_fg_enter},
               {"ngx_fg_exit", &evaluated.ngx_fg_return}}) {
        line << ' ' << name << "=[seq:" << event->cpu.sequence << ",qpc:" << event->cpu.qpc
             << ",thread:" << event->cpu.thread << ",call:" << event->call << ",parent:" << event->parent
             << ",depth:" << event->depth << ",slot:" << event->slot << ",c_export:" << event->c_export
             << ",wrapper_delegate:" << event->wrapper_delegate << ",fg_classified:" << event->frame_generation
             << ",handle:" << event->handle << ",list:" << event->command_list
             << ",returned:" << event->returned << ",result:" << event->result << ']';
        append_gateway((std::string(name) + "_gateway").c_str(), event->gateway);
      }
      line << " evaluate_evidence=cpu_api_arguments_and_nesting_only"
           << " ngx_observation_scope=classified_d3d12_forward_paths";
      native_tag_source::AppendPremiseObservation(line);
      line << " log_budget=" << ++observations << "/32";
      LogPresent(reshade::log::level::info, line.str());
    }
  }
#endif
  if (resolution_pair) {
    const auto source = created_feature_ids.find(handle);
    diagnostic.reason = "fg_feature_unrecognized";
    if (handle == nullptr || source == created_feature_ids.end()
        || source->second != NVSDK_NGX_Feature_FrameGeneration) return nullptr;
    diagnostic.reason = "frame_id_uint64_unreadable_or_zero";
    if (frame_id == 0) return nullptr;
    diagnostic.reason = "single_backbuffer_requires_no_hudless_ui";
    if (hudless != nullptr || ui != nullptr
        || PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UIAlpha) != nullptr) return nullptr;
    diagnostic.reason = "real_guides_unavailable";
    if (!current_guides) return nullptr;
    diagnostic.reason = "xefg_enabled";
    if (fg::xefg::Enabled()) return nullptr;
    diagnostic.reason = "guide_mode_never";
    if (guide_mode == kPresentGuidesNever) return nullptr;
    diagnostic.reason = "guide_subrect_invalid";
    if (!SubrectFits(motion_x, motion_y, guide_width, guide_height, motion_desc)
        || !SubrectFits(GetUInt(parameters, "DLSSG.DepthSubrectBaseX"),
                       GetUInt(parameters, "DLSSG.DepthSubrectBaseY"), guide_width, guide_height,
                       current_depth->GetDesc())) return nullptr;
  }
  if (native_sdk_present_input.decision_id != 0
      && native_sdk_present_input.identity == owner->native_output_identity) {
    if (!current_guides) {
      native_sdk_present_input = {.identity = native_sdk_present_input.identity,
          .decision_id = native_sdk_present_input.decision_id, .owner = owner,
          .route_id = owner->native_route_id, .backbuffer = backbuffer, .guides_unavailable = true};
    } else {
      native_sdk_present_input.guides_unavailable = false;
    }
  }
  // Temporary FG stops can return this output to its existing Final Present
  // model. Retain that model, without inventing a new guide contract here.
  owner_resident_nr_handles.insert(owner->Handle());
  owner_resident_nr_handles.insert(owner->Handle(true));
  ComputeStateEnvelope envelope(list);
  envelope.StopCapture();
  diagnostic.reason = "command_state_unproven";
  if (!envelope.CanInject()) return nullptr;
  // NR models belong to the matched output. A game FG feature may restart
  // on focus changes without changing the NR image contract.
  const auto context = (handle != nullptr ? reinterpret_cast<uintptr_t>(owner) : reinterpret_cast<uintptr_t>(parameters));
  auto& stream = fg_service::streams[{true, context}];
  diagnostic.stream = &stream;
  const auto native_claim = present_frame_policy::Classify(stream.base_frame_clock, native_base_frame);
  if (stream.native_pending_parameters != nullptr) {
    diagnostic.reason = "native_sdk_consumer_pending";
    display_recording.preserve_current = true;
    return nullptr;
  }
  if (no_game != 0) {
    if (guide_mode == kPresentGuidesRequired) {
      fg_service::ResetNativeFrame(&stream);
      stream.result = fg::Result::NOT_SERVED;
      native_fg_marker.store(nullptr, std::memory_order_release);
    } else {
      display_recording.preserve_current = true;
    }
    diagnostic.reason = "native_no_game_frame";
    return nullptr;
  }
  if (native_claim == present_frame_policy::Claim::STALE
      || (index > 1 && (native_edit_source || stream.native_edit_source)
          && native_claim != present_frame_policy::Claim::REPEATED)) {
    diagnostic.reason = (native_claim == present_frame_policy::Claim::STALE
        ? "base_frame_stale" : "mfg_frame_unproven_or_mismatched");
    display_recording.preserve_current = true;
    return nullptr;
  }
  if (stream.result == fg::Result::FAILED) {
    fg_service::Invalidate(&stream);
    stream.result = fg::Result::FAILED;
  }
  if (stream.device != nullptr && stream.device != device) {
    fg_service::Release(&stream);
    stream = {};
  }
  if (stream.device == nullptr) {
    stream.device = device;
    device->AddRef();
    stream.native = true;
    if (handle != nullptr) {
      for (auto& role : stream.roles) {
        owner_resident_nr_handles.insert(role.Handle());
      }
    }
  }
  if (handle != nullptr) {
    fg_service::native_bindings[handle] = context;
  }
  if (stream.native_edit_source != native_edit_source
      || (native_edit_source && (stream.native_edit_source_generation != native_frame.generation
          || stream.native_edit_source_is_tagged != native_tag_frame))) {
    // Source changes invalidate fixed edit history. Adaptive worksets keep
    // their own history across missing or changed SDK token scopes.
    if (stream.native_edit_history) fg_service::Invalidate(&stream);
    stream.native_edit_source = native_edit_source;
    stream.native_edit_frame = 0;
    stream.native_edit_source_epoch = 0;
    stream.native_edit_source_generation = native_frame.generation;
    stream.native_edit_source_is_tagged = native_tag_frame;
  }
  if (native_edit_source && native_tag_frame && stream.native_edit_frame == native_edit_sequence
      && stream.native_edit_source_epoch != native_frame.epoch) {
    // A replacement tag for the same token cannot borrow the old pixels.
    fg_service::Invalidate(&stream);
    diagnostic.reason = "native_tag_content_replaced";
    return nullptr;
  }
  if (!native_frame.available && tagged_frame.conflicting) {
    diagnostic.reason = tagged_frame.reason;
    return nullptr;
  }
  const auto configuration = configuration_generation.load(std::memory_order_relaxed);
  const auto current_options_generation = [&] {
    return (proved_output ? owner->native_options_revision
                          : native_fg_options_generation.load(std::memory_order_acquire));
  };
  const auto options_generation = current_options_generation();
  const std::array pair_resolutions{CurrentPassResolution(0), CurrentPassResolution(1)};
  const auto same_resolutions = [](const auto& first, const auto& second) {
    for (size_t i = 0; i < first.size(); ++i) {
      if (first[i].follow_input != second[i].follow_input || first[i].scale != second[i].scale
          || first[i].commit_source != second[i].commit_source || first[i].commit_epoch != second[i].commit_epoch) return false;
    }
    return true;
  };
  if (stream.native_pair_producer_marker != nullptr
      && (stream.native_resolution_pair || stream.native_edit_frame != 0)) {
    const bool same_recording = stream.native_pair_recording == submission::RecordingIdentity(list)
        && stream.native_pair_recording_status != nullptr && !stream.native_pair_recording_status->closed.load()
        && !stream.native_pair_recording_status->submitted.load();
    std::vector<std::pair<FenceRef, uint64_t>> proofs;
    const auto proof = submission::UseSubmissionTokens(stream.native_pair_producer_marker, &proofs);
    bool completed_producer = proof == submission::UseSubmission::kTokens && proofs.size() == 1;
    if (proof == submission::UseSubmission::kComplete && !stream.native_pair_completion.empty()
        && !stream.native_pair_discarded && !stream.native_pair_replayed) {
      const auto completed = stream.native_pair_completion.fence->GetCompletedValue();
      completed_producer = completed != UINT64_MAX && completed >= stream.native_pair_completion_value;
    }
    for (const auto& [fence, value] : proofs) {
      const auto completed = fence.fence->GetCompletedValue();
      completed_producer &= completed != UINT64_MAX && completed >= value;
    }
    // Another list has no known queue ordering here. Poll a single genuine
    // producer completion; an empty/discarded recording is never production.
    if (stream.native_pair_replayed || stream.native_pair_discarded || proofs.size() > 1
        || (!same_recording && !completed_producer)) {
      diagnostic.reason = "producer_discarded_replayed_or_unfinished";
      bool same_frame = frame_id == stream.source_frame_id;
      if (stream.native_edit_source) same_frame = native_edit_sequence == stream.native_edit_frame;
      if (same_frame) {
        // A declined consumer cannot change the producer's submission state.
        display_recording.preserve_current = true;
        return nullptr;
      }
      if (!proofs.empty() && !completed_producer) return nullptr;
      fg_service::Invalidate(&stream);
    }
    bool cached_same_frame = stream.native_resolution_pair && frame_id == stream.source_frame_id;
    cached_same_frame |= stream.native_edit_source && native_edit_sequence == stream.native_edit_frame;
    if (stream.cached != nullptr && cached_same_frame
        && (stream.native_resolution_pair != resolution_pair || stream.native_configuration != configuration
            || stream.native_handle != handle || stream.native_options_generation != options_generation
            || stream.native_display_epoch != history_reset_epoch.load()
            || !same_resolutions(stream.native_pair_resolutions, pair_resolutions))) {
      const auto original_desc = stream.cached->original_backbuffer->GetDesc();
      if (backbuffer == stream.source_backbuffer && desc.Width == original_desc.Width
          && desc.Height == original_desc.Height && desc.Format == original_desc.Format
          && desc.SampleDesc.Count == original_desc.SampleDesc.Count) {
        const native_tag_source::NativeBackbufferWrite write(backbuffer);
        fg_service::CopyColor(list, backbuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                              stream.cached->original_backbuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      }
      fg_service::ResetNativeFrame(&stream);
      diagnostic.reason = "cached_configuration_changed";
      return nullptr;
    }
  }
  if (stream.native_resolution_pair != resolution_pair) fg_service::ResetNativeFrame(&stream);
  if (stream.native_configuration != configuration || stream.native_handle != handle
      || stream.native_options_generation != options_generation) {
    if (stream.native_handle != handle) {
      stream.native_regional_attempt_frame = 0;
      stream.native_regional_attempt_decision = 0;
    }
    fg_service::ResetNativeFrame(&stream);
    stream.renderer_colors.Reset();
    stream.native_configuration = configuration;
    stream.native_options_generation = options_generation;
    stream.native_handle = handle;
    native_fg_marker.store(nullptr, std::memory_order_release);
    native_fg_continuing_submission.store(false, std::memory_order_release);
    native_fg_result.store(fg::Result::PREPARED, std::memory_order_release);
  }
  // NGX DLSS-FG requires NPS for every input on both direct and compute lists.
  constexpr auto input_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const uint64_t sdk_decision = (owner->native_output_identity != nullptr
      && native_sdk_present_input.identity == owner->native_output_identity
      ? native_sdk_present_input.decision_id : 0);
  const bool same_sdk_frame = frame_id == 0 && stream.source_frame_id == 0
      && sdk_decision != 0 && stream.source_sdk_decision == sdk_decision;
  const auto ui_region = (regional_ui ? regional_ui->region : temporal_guides::Rect{});
  const bool ui_alpha_region = regional_ui && regional_ui->alpha;
  const bool same_color_window = stream.cached != nullptr && stream.cached->native_backbuffer_region == backbuffer_region
      && stream.cached->native_hudless_region == hudless_region.value_or(temporal_guides::Rect{})
      && stream.cached->native_ui_region == ui_region && stream.cached->native_ui_identity == ui_identity
      && stream.cached->native_ui_alpha == ui_alpha_region;
  const bool same_frame = (frame_id != 0 && frame_id == stream.source_frame_id) || same_sdk_frame;
  if (same_frame && stream.cached != nullptr && !same_color_window) {
    diagnostic.reason = "native_color_subrect_changed_in_group";
    display_recording.preserve_current = true;
    return nullptr;
  }
  bool repeated_frame = same_frame && same_color_window && stream.result == fg::Result::PREPARED
      && stream.source_backbuffer == backbuffer && stream.source_hudless == hudless && stream.source_ui == ui;
  if (native_edit_source) {
    repeated_frame = native_claim == present_frame_policy::Claim::REPEATED && stream.base_frame_clock.complete
        && stream.cached != nullptr && present_frame_policy::SameSource(stream.cached->base_frame, native_base_frame)
        && stream.cached->base_frame.sequence == native_edit_sequence && stream.cached->base_frame_group.complete
        && (stream.cached->base_frame_group.ready_roles & native_base_frame.roles) == native_base_frame.roles
        && (native_tag_frame ? native_frame.epoch == stream.native_edit_source_epoch
                             : stream.native_input_observation == fg_service::NativeInputObservation::WATCHING)
        && (native_tag_frame || sdk_decision == 0 || stream.source_sdk_decision == 0
            || sdk_decision == stream.source_sdk_decision)
        && (frame_id == 0 || stream.source_frame_id == 0 || frame_id == stream.source_frame_id)
        && stream.result == fg::Result::PREPARED && stream.source_backbuffer == backbuffer
        && stream.source_hudless == hudless && stream.source_ui == ui
        && stream.native_pair_producer_marker != nullptr
        && stream.native_edit_inputs == native_inputs;
    if ((index > 1 || native_edit_sequence == stream.native_edit_frame) && !repeated_frame) {
      diagnostic.reason = "mfg_group_incomplete_or_inputs_changed";
      display_recording.preserve_current = true;
      return nullptr;
    }
  }
  const bool legacy_redelivery = repeated_frame && !native_edit_source && !stream.native_resolution_pair;
  if (legacy_redelivery) {
    // FrameID or SDK scope identifies the image. It cannot order a second
    // borrowed recording behind the producer or close that producer's replay.
    const auto& producer = stream.native_pair_recording_status;
    const auto recording = submission::RecordingIdentity(list);
    bool ordered = producer != nullptr && stream.native_pair_recording == recording
        && !producer->commands_closed.load() && !producer->closed.load() && !producer->submitted.load();
    if (!ordered && producer != nullptr && producer->closed.load() && producer->submitted.load()
        && !stream.native_pair_discarded && !stream.native_pair_replayed) {
      std::vector<std::pair<FenceRef, uint64_t>> receipts;
      const auto proof = submission::UseSubmissionTokens(stream.native_pair_producer_marker, &receipts);
      if (proof == submission::UseSubmission::kComplete) {
        ordered = submission::CanReuseRecordingObjects({stream.native_pair_producer_marker}, recording, producer);
      } else if (proof == submission::UseSubmission::kTokens && receipts.size() == 1
                 && submission::OnlyRecordingUses(stream.native_pair_producer_marker, stream.native_pair_recording)) {
        const auto completed = receipts.front().first->GetCompletedValue();
        ordered = completed != UINT64_MAX && completed >= receipts.front().second;
      }
    }
    if (!ordered) {
      diagnostic.reason = "mfg_producer_unordered";
      display_recording.preserve_current = true;
      return nullptr;
    }
  }
  const auto output_recording = (proved_output ? submission::RecordingIdentity(list) : std::pair<uint64_t, uint64_t>{});
  const submission::OutputUse output_use{.resource = backbuffer_identity, .subresource = 0, .version = color_version};
  if (proved_output && (!repeated_frame || legacy_redelivery)
      && !submission::OutputWriteOrdered(output_use, output_recording, nullptr)) {
    diagnostic.reason = "native_output_recording_pending";
    display_recording.preserve_current = true;
    return nullptr;
  }
  if (!repeated_frame && color_version != 0 && owner->native_color.guide_serial == color_version
      && owner->native_color.output == proved_output && owner->native_color.backbuffer == backbuffer_identity) {
    diagnostic.reason = "native_color_write_owned";
    display_recording.preserve_current = true;
    return nullptr;
  }
  std::shared_ptr<native_renderer::Snapshot> renderer_hud;
  if (index > 1 || repeated_frame) {
    if (stream.native_input_observation == fg_service::NativeInputObservation::OVERWRITTEN) {
      diagnostic.reason = "synchronous_mfg_inputs_overwritten";
      return nullptr;
    }
    if (!repeated_frame) {
      diagnostic.reason = "mfg_frame_unproven_or_mismatched";
      display_recording.preserve_current = true;
      return nullptr;
    }
    diagnostic.reason = "mfg_cache_unavailable";
    if (stream.cached == nullptr && stream.result == fg::Result::PREPARED) {
      display_recording.result = fg::Result::PREPARED;
      return nullptr;
    }
    if (stream.result == fg::Result::FAILED) {
      display_recording.result = fg::Result::FAILED;
    }
    if (stream.cached == nullptr || stream.result != fg::Result::PREPARED
        || stream.source_backbuffer != backbuffer || stream.source_hudless != hudless
        || stream.source_ui != ui
        || (frame_id != 0 && frame_id != stream.source_frame_id)) return nullptr;
    // Reuse bypasses Record. Retain the actual SDK input group for a cached
    // plane and require the same verified motion on its repeat bindings.
    const bool cached_plane = stream.cached->used_native_depth_plane;
    const bool same_plane_inputs = native_depth_fallback && stream.native_edit_inputs == native_inputs
        && (native_tag_frame || stream.native_input_observation == fg_service::NativeInputObservation::WATCHING);
    bool cached_real_guides = stream.roles[0].real_guides;
    if (native_edit_source) {
      // Exact-alpha composition may have delivered only a HUDLess NR role;
      // a reuse frame also has no newly recorded model to count as its role.
      cached_real_guides = false;
      for (const uint32_t role : {0u, 1u}) {
        if (stream.last_output_frame[role] != stream.base_frame_clock.frame.sequence) continue;
        cached_real_guides = stream.roles[role].real_guides;
        if (!cached_real_guides) break;
      }
    }
    const bool current_motion_matches = (cached_plane ? same_plane_inputs : nr_native_guides);
    if ((cached_plane && !same_plane_inputs)
        || (guide_mode == kPresentGuidesRequired && (!cached_real_guides || !current_motion_matches))) {
      fg_service::ResetNativeFrame(&stream);
      stream.result = fg::Result::NOT_SERVED;
      native_fg_marker.store(nullptr, std::memory_order_release);
      diagnostic.reason = "mfg_guides_withdrawn";
      return nullptr;
    }
  } else {
    const bool attempted_region = regional_color
        && (frame_id != 0 ? frame_id == stream.native_regional_attempt_frame
                          : sdk_decision != 0 && sdk_decision == stream.native_regional_attempt_decision);
    if (attempted_region) {
      diagnostic.reason = "native_color_subrect_already_attempted";
      display_recording.preserve_current = true;
      return nullptr;
    }
    if (native_edit_source) {
      if (stream.native_edit_history && stream.native_edit_frame != 0
          && native_edit_sequence != stream.native_edit_frame + 1) {
        for (auto& role : stream.roles) ResetPresentStreamHistory(&role);
      }
      stream.native_edit_frame = native_edit_sequence;
      stream.native_edit_source_epoch = native_frame.epoch;
    }
    // A failed or invalidated pair cannot become a second attempt on the same
    // game frame by changing its pass count or disabling the experiment.
    diagnostic.reason = "frame_already_attempted_or_nonmonotonic";
    if (stream.native_pair_attempt_frame != 0 && frame_id <= stream.native_pair_attempt_frame) return nullptr;
    const bool protect_recording = resolution_pair || native_edit_source;
    if (protect_recording) {
      diagnostic.reason = "first_index_not_one";
      if (index != 1) return nullptr;
      if (resolution_pair) stream.native_pair_attempt_frame = frame_id;
    }
    if (native_edit_source) {
      // Latch this base's own Reset before freezing the epoch below. Record
      // must not mistake that expected change for an external invalidation.
      FeatureState game_frame;
      game_frame.frame_reset = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_Reset);
      ObserveGameFrame(game_frame);
    }
    // Only the same stream's adjacent, queue-proven recording can keep the
    // service active while this list records. A skipped recording breaks it.
    const auto display_epoch = history_reset_epoch.load(std::memory_order_relaxed);
    stream.continuing_submission = stream.native_serial != 0
        && stream.native_serial == native_fg_recording_serial.load(std::memory_order_acquire)
        && stream.native_serial == native_fg_counted_serial.load(std::memory_order_relaxed)
        && stream.native_display_epoch == display_epoch;
    stream.native_serial = 0;
    native_fg_marker.store(nullptr, std::memory_order_release);
    native_fg_result.store(fg::Result::PREPARED, std::memory_order_release);
    fg_service::SetNativeInputObservation(&stream, fg_service::NativeInputObservation::NONE);
    stream.cached = nullptr;
    stream.result = fg::Result::NOT_SERVED;
    fg_service::Slot* slot = nullptr;
    for (auto& candidate : stream.slots) {
      if (submission::ResourceReleasable(candidate.color[0])
          && submission::ResourceReleasable(candidate.color[1])
          && submission::ResourceReleasable(candidate.original_backbuffer)
          && submission::ResourceReleasable(candidate.original_hudless)
          && submission::ResourceReleasable(candidate.native_hudless_delivery)
          && submission::ResourceReleasable(candidate.coupled_hudless)
          && submission::ResourceReleasable(candidate.coupled_ui)
          && submission::ResourceReleasable(candidate.native_depth_plane)
          && submission::ResourceReleasable(candidate.color_heap)) {
        slot = &candidate;
        break;
      }
    }
    if (slot == nullptr) {
      stream.slots.emplace_back();
      slot = &stream.slots.back();
    }
    fg::FrameInput input;
    input.backbuffer = backbuffer;
    // The recorded color already identified its output even when there is no SDK Present callback.
    input.output = (proved_output ? proved_output
                                  : output_framerate::MatchNativeSwapchain(reinterpret_cast<uintptr_t>(owner->native_output_identity)));
    input.hudless = hudless;
    input.backbuffer_state = input_state;
    input.hudless_state = input_state;
    input.depth_state = input_state;
    input.motion_state = input_state;
    input.ui_state = input_state;
    input.depth = current_depth;
    input.motion = current_motion;
    input.ui = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UIAlpha);
    if (input.ui == nullptr) input.ui = PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UI);
    input.color_x = color_x;
    input.color_y = color_y;
    input.color_width = color_width;
    input.color_height = color_height;
    if (nr_native_guides || native_depth_fallback) {
      input.guide_width = guide_width;
      input.guide_height = guide_height;
    }
    input.motion_x = motion_x;
    input.motion_y = motion_y;
    input.depth_x = GetUInt(parameters, "DLSSG.DepthSubrectBaseX");
    input.depth_y = GetUInt(parameters, "DLSSG.DepthSubrectBaseY");
    // FG's declared factors already convert motion to pixels. Only the
    // explicit normalized override applies another resource-size factor.
    const bool normalized_override = present_mvec_units.load() == 1;
    input.motion_scale_x = (has_scale_x ? motion_scale_x : 1.f)
        * (normalized_override ? static_cast<float>(input.guide_width) : 1.f);
    input.motion_scale_y = (has_scale_y ? motion_scale_y : 1.f)
        * (normalized_override ? static_cast<float>(input.guide_height) : 1.f);
    input.init_flags = (GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_DepthInverted) != 0
        ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0)
        | (has_jitter_flag && motion_jittered != 0
            ? NVSDK_NGX_DLSS_Feature_Flags_MVJittered : 0)
        | (input.guide_width < input.color_width ? NVSDK_NGX_DLSS_Feature_Flags_MVLowRes : 0);
    input.reset = GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_Reset) != 0;
    input.jitter_x = (has_jitter_x ? jitter_x : 0.f);
    input.jitter_y = (has_jitter_y ? jitter_y : 0.f);
    input.position_jitter_known = has_jitter_x && has_jitter_y;
    input.application_frame = ++stream.application_frame;
    std::shared_ptr<native_renderer::Snapshot> renderer_source;
    if (index == 1 && !regional_color && !public_off && current_guides && ui_recomposition
        && owner->prefg_target.hdr_mode == 2 && !resolution_pair
        && input.ui == nullptr && hudless != nullptr && hudless != backbuffer
        && pair_plan.valid && !pair_plan.mixed && pair_plan.pass_count == 2
        && pair_plan.At(stage_plan::Stage::PRESENT).count == 2
        && present_pre_fg.load(std::memory_order_relaxed) != kPresentPreFgTwoPass) {
      renderer_source = native_renderer::Take(device, list, hudless, backbuffer);
      if (input.reset) stream.renderer_colors.Reset();
      if (renderer_source && !stream.renderer_colors.Qualify(device, list, hudless, backbuffer, renderer_source.get())) {
        renderer_source.reset();
      }
    }
    diagnostic.reason = "private_surfaces_unavailable";
    const auto* hudless_window = (hudless_region ? &*hudless_region : nullptr);
    const bool need_hudless_copy = ui_recomposition && input.ui != nullptr;
    if (!fg_service::PrepareSurfaces(&stream, slot, input, coupled_ui, need_hudless_copy,
                                     hudless_window, renderer_source != nullptr)) {
      if (renderer_source == nullptr
          || !fg_service::PrepareSurfaces(&stream, slot, input, coupled_ui, need_hudless_copy, hudless_window)) {
        return nullptr;
      }
      renderer_source.reset();
    }
    const auto remember_producer = [&](ID3D12Resource* marker) {
      stream.native_pair_producer_marker = marker;
      stream.native_pair_recording = (marker != nullptr ? submission::RecordingIdentity(list)
                                                       : std::pair<uint64_t, uint64_t>{});
      stream.native_pair_recording_status = (marker != nullptr ? submission::ObserveRecording(list) : nullptr);
      stream.native_pair_completion = {};
      stream.native_pair_completion_value = 0;
      stream.native_pair_discarded = false;
      stream.native_pair_replayed = false;
    };
    if (protect_recording) {
      // Cover feature-only and partial warm-up recordings as well as a final
      // image. Discarding any such recording invalidates its GPU state ledger.
      stream.native_resolution_pair = resolution_pair;
      remember_producer(slot->original_backbuffer);
      submission::TrackUse(list, stream.native_pair_producer_marker);
    }
    bool output_ready = false;
    std::array<NrRecording, 2> recordings;
    PresentTarget target = owner->prefg_target;
#if defined(NR_NEXUS_DEV_CONTROL)
    target.native_prefg_gpu_trace = (index == 1);
#endif
    target.native_prefg_resolution_pair = resolution_pair;
    target.game_frame_observed = native_edit_source;
    if (native_edit_source) {
      target.base_frame = native_base_frame;
      if (index == 1 && nr_native_guides && proved_output && native_base_frame.roles == 1) {
        target.spatial_frame = native_base_frame;
        target.spatial_frame.output_epoch = proved_output.generation;
      }
    }
    // x2's one-pass/coupling/motion-raster restrictions do not define the
    // separate accumulation history. Use the same actual native frame
    // sources, without changing cache or playback eligibility.
    const auto look_settings = LookSettingsSnapshots(true);
    const bool look_frame_proved = index == 1 && native_frame.available && no_game == 0 && !public_off
        && pair_plan.At(stage_plan::Stage::PRESENT).count != 0 && finite_motion_parameters
        && source_feature != created_feature_ids.end() && source_feature->second == NVSDK_NGX_Feature_FrameGeneration
        && (nr_native_guides || native_depth_fallback)
        && (!native_tag_frame || (claimed_tag_epoch != 0 && tagged_frame.epoch == claimed_tag_epoch
            && tagged_frame.frame == tag_input_frame.frame && tagged_frame.generation == tag_input_frame.generation))
        && std::ranges::any_of(look_settings, [](const look::Settings& settings) {
          return settings.accumulation != look::AccumulationMode::OFF;
        });
    if (look_frame_proved) {
      target.look_native_fg_frame = native_base_frame;
      target.look_native_fg_frame.source = reinterpret_cast<uintptr_t>(owner->native_output_identity);
      target.look_native_fg_frame.sequence = static_cast<uint64_t>(native_frame.frame) + 1;
      target.look_native_fg_frame.reuse_edits = false;
    }
    const auto result = fg_service::Record(&stream, slot, list, input, target, &output_ready, &recordings,
                                          parameters, ui_recomposition, nullptr, nullptr, hudless_window,
                                          regional_ui ? &*regional_ui : nullptr, renderer_source.get());
    diagnostic.recordings = recordings;
    if (regional_color && std::ranges::any_of(recordings, [](const auto& recording) {
          return recording.model_evaluate_mask != 0;
        })) {
      stream.native_regional_attempt_frame = frame_id;
      stream.native_regional_attempt_decision = sdk_decision;
    }
    // These commands belong to the game's list and cannot be rolled back.
    // Private colors preserve both game surfaces on any partial failure;
    // discontinuous model history is rebuilt before the next application frame.
    if (!slot->pipeline_pending) {
      envelope.MarkInjectionCommandsRecorded();
    }
    if (native_edit_source || look_frame_proved) {
      const auto current_frame = (native_tag_frame
          ? native_tag_source::CurrentFrame(hudless, list, native_frame.epoch, &tagged_roles, owner->output)
          : fg::native_options::CurrentPresentFrame(owner->native_output_identity, backbuffer));
      if (!current_frame.available || current_frame.epoch != native_frame.epoch
          || current_frame.generation != native_frame.generation || current_frame.frame != native_frame.frame
          || (native_tag_frame && output_framerate::NativeViewportOutput(current_frame.viewport) != tagged_output)) {
        slot->look_deliveries = {};
        if (native_edit_source) {
          fg_service::Invalidate(&stream);
          diagnostic.reason = "native_frame_changed_during_record";
          return nullptr;
        }
      }
    }
    if (protect_recording && (configuration != configuration_generation.load()
         || options_generation != current_options_generation()
        || display_epoch != history_reset_epoch.load()
        || (resolution_pair && !experimental_native_prefg_resolution.load())
        || !same_resolutions(pair_resolutions, std::array{CurrentPassResolution(0), CurrentPassResolution(1)}))) {
      fg_service::Invalidate(&stream);
      diagnostic.reason = "configuration_changed_during_record";
      return nullptr;
    }
    if (!output_ready) {
      for (const auto& recording : recordings) {
        ResolveAdaptiveDelivery(recording.adaptive_delivery, false);
      }
      diagnostic.reason = (result == fg::Result::PREPARED ? "nr_group_warming_or_incomplete" : "nr_group_failed");
      if (result != fg::Result::PREPARED) fg_service::Invalidate(&stream);
      for (uint32_t i = 0; i < recordings.size(); ++i) {
        if (recordings[i].model_invoked) ResetPresentStreamHistory(&stream.roles[i]);
      }
      stream.result = result;
      display_recording.result = result;
      return nullptr;
    }
    if (bindings && slot->renderer_composition_recorded && renderer_source
        && independent_fg_startup_engine.load(std::memory_order_acquire) == kDlssMfgEngine
        && dlss_mfg_startup.load(std::memory_order_acquire).model == 1
        && fg::input::route.Selected() == fg::input::Source::DLSS_G) {
      renderer_hud = std::move(renderer_source);
    }
    // MFG lists share this application image read-only. Save raw B once so
    // their recordings cannot overwrite a snapshot used by another queue.
    fg_service::CopyColor(list, slot->original_backbuffer, input_state, backbuffer, input_state,
                          color_x, color_y);
    if (slot->native_hudless_delivery != nullptr) {
      fg_service::CopyColor(list, slot->native_hudless_delivery, input_state, hudless, input_state);
      fg_service::CopyColor(list, slot->native_hudless_delivery, input_state, slot->color[1], input_state,
                            0, 0, hudless_region->x, hudless_region->y, color_width, color_height);
    }
    slot->native_backbuffer_region = backbuffer_region;
    slot->native_hudless_region = hudless_region.value_or(temporal_guides::Rect{});
    slot->native_ui_region = ui_region;
    slot->native_ui_identity = ui_identity;
    slot->native_ui_alpha = ui_alpha_region;
    stream.cached = slot;
    if (slot->adaptive_delivery.frame.session != nullptr) {
      slot->adaptive_recording = submission::RecordingIdentity(list);
    }
    stream.native_resolution_pair = resolution_pair;
    stream.native_pair_resolutions = pair_resolutions;
    if (!protect_recording) {
      // Only a repeatable base needs a producer receipt on the legacy route.
      remember_producer(frame_id != 0 || sdk_decision != 0 ? slot->original_backbuffer : nullptr);
    }
    stream.source_backbuffer = backbuffer;
    stream.source_hudless = hudless;
    stream.source_ui = ui;
    if (native_edit_source || slot->used_native_depth_plane) {
      stream.native_edit_inputs = native_inputs;
    }
    if (!native_tag_frame && (native_edit_source || (slot->used_native_depth_plane && InstallMixedPresentCopyHooks(list)))) {
      fg_service::SetNativeInputObservation(&stream, fg_service::NativeInputObservation::WATCHING);
    }
    stream.source_frame_id = frame_id;
    stream.source_sdk_decision = sdk_decision;
    stream.result = fg::Result::PREPARED;
    stream.native_serial = native_fg_recording_serial.fetch_add(1, std::memory_order_acq_rel) + 1;
    stream.native_display_epoch = display_epoch;
  }
  if (!repeated_frame) {
    native_fg_display_epoch.store(stream.native_display_epoch, std::memory_order_relaxed);
    native_fg_continuing_submission.store(stream.continuing_submission, std::memory_order_release);
    native_fg_result.store(fg::Result::PREPARED, std::memory_order_release);
  }
  {
    if (proved_output) {
      submission::TrackUse(list, backbuffer, submission::UseKind::kOutputColor, output_use);
    }
    RegisterPresentNativeColourWrite(owner, list, proved_output, backbuffer_identity,
                                     color_version, stream.native_serial, repeated_frame);
    const native_tag_source::NativeBackbufferWrite write(backbuffer);
    fg_service::CopyColor(list, backbuffer, input_state, stream.cached->color[0],
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0, 0,
                          color_x, color_y, color_width, color_height);
  }
  if (backbuffer_replaced != nullptr) *backbuffer_replaced = true;
  if (bindings != nullptr || backbuffer_replaced != nullptr || (hudless != nullptr && hudless != backbuffer)
      || stream.cached->color_inputs_prepared) {
    stream.native_pending_parameters = parameters;
    stream.native_pending_redelivery = repeated_frame;
    if (bindings == nullptr) bindings = &stream.native_legacy_bindings;
    *bindings = {};
    bindings->backbuffer = backbuffer;
    bindings->renderer_hud = std::move(renderer_hud);
    bindings->observed_output = proved_output;
    bindings->original_backbuffer = stream.cached->original_backbuffer;
    bindings->backbuffer_region = backbuffer_region;
    bindings->list = list;
    submission::RecordingIdentity(list);
    bindings->recording = submission::ObserveRecording(list);
    bindings->context = context;
    bindings->serial = stream.native_serial;
    bindings->decision = sdk_decision;
    bindings->redelivery = repeated_frame;
    bindings->worker_evaluation = worker_evaluation;
    bindings->worker_source_serial = worker_source_serial;
  }
  envelope.MarkInjectionCommandsRecorded();
  if (hudless != nullptr && hudless != backbuffer) {
    auto* replacement = stream.cached->color[1];
    if (stream.cached->color_inputs_prepared) {
      replacement = stream.cached->coupled_hudless;
    } else if (stream.cached->native_hudless_delivery != nullptr) {
      replacement = stream.cached->native_hudless_delivery;
    }
    if (bindings != nullptr) {
      bindings->inputs[0].original = hudless;
      bindings->inputs[0].replacement = replacement;
    }
    submission::TrackUse(list, replacement);
    Transition(list, replacement, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, input_state);
    NVSDK_NGX_Parameter_SetVoidPointer(const_cast<NVSDK_NGX_Parameter*>(parameters),
        NVSDK_NGX_DLSSG_Parameter_HUDLess, replacement);
  }
  if (stream.cached->color_inputs_prepared) {
    if (bindings != nullptr) {
      bindings->inputs[1].original = ui;
      bindings->inputs[1].replacement = stream.cached->coupled_ui;
    }
    submission::TrackUse(list, stream.cached->coupled_ui);
    NVSDK_NGX_Parameter_SetVoidPointer(const_cast<NVSDK_NGX_Parameter*>(parameters),
                                      NVSDK_NGX_DLSSG_Parameter_UI, stream.cached->coupled_ui);
  }
  display_recording.preserve_current = true;
  diagnostic.reason = (repeated_frame || index > 1 ? "mfg_cached_output_recorded" : "group_output_recorded");
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace reflex_timing = temporal_backend::xefg_stage_timing;
  if (index == 1 && !repeated_frame && reflex_timing::Enabled() && reflex_timing::GameReflexObservationEnabled()) {
    // Sample only a sustained real pre-FG path, on its own game command-list
    // device. The diagnostic doesn't set a mode or intercept the driver call.
    static uint32_t sleep_samples = 0;  // runtime_mutex
    static int64_t next_sleep_sample = 0;
    if (sleep_samples < 2) {
      const auto now = SteadyNowNs();
      if (next_sleep_sample == 0) next_sleep_sample = now + 8'000'000'000;
      if (now >= next_sleep_sample) {
        next_sleep_sample = now + 2'000'000'000;
        ++sleep_samples;
        ComPtr<ID3D12Device> source_device;
        const auto result = list->GetDevice(IID_PPV_ARGS(&source_device));
        if (SUCCEEDED(result)) {
          const temporal_backend::standalone_vfg::DisplayVrrProbe probe;
          const auto state = probe.ReadSleepStatus(source_device.Get());
          const auto luid = source_device->GetAdapterLuid();
          DWORD foreground = 0;
          GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
          TraceLoggingWrite(reflex_timing::Provider(), "NativeFgReflexDriverSleepStatus", TraceLoggingLevel(5),
              TraceLoggingInt32(state.result, "NvapiResult"), TraceLoggingBool(state.low_latency, "DriverLowLatency"),
              TraceLoggingBool(state.game_sleep, "GameSleepObserved"), TraceLoggingBool(state.driver_vsync, "DriverVsync"),
              TraceLoggingUInt32(state.interval_us, "IntervalUs"),
              TraceLoggingUInt32(luid.LowPart, "AdapterLow"), TraceLoggingInt32(luid.HighPart, "AdapterHigh"),
              TraceLoggingBool(foreground == GetCurrentProcessId(), "ForegroundProcess"),
              TraceLoggingUInt32(sleep_samples, "Sample"));
        }
      }
    }
  }
#endif
  return (hudless != backbuffer ? hudless : nullptr);
}

// This commits only the SDK's real evaluation and output turn, not NR's
// model or GPU submission. Called under runtime_mutex by the outer wrapper.
inline bool AcceptNativeFgWorkerRoute(const NativePreFgBindings* bindings, const NVSDK_NGX_Handle* feature,
    bool succeeded, int64_t now) {
  if (bindings == nullptr || feature == nullptr || !succeeded || bindings->redelivery) return false;
  const auto& ticket = bindings->worker_evaluation;
  if (!ticket.output || ticket.thread != GetCurrentThreadId()) return false;
  const auto owner = present_streams.find(reinterpret_cast<const void*>(ticket.output.swapchain));
  if (owner == present_streams.end() || owner->second.output != ticket.output) return false;
  auto* const swapchain = static_cast<IUnknown*>(const_cast<void*>(owner->second.native_output_identity));
  // The SDK application cursor is unrelated to the worker's current turn.
  const auto worker_backbuffer = fg::native_options::internal::CurrentNativeBackbuffer(swapchain);
  return output_framerate::AcceptNativeWorkerEvaluation(ticket, reinterpret_cast<uintptr_t>(feature),
      bindings->worker_source_serial, worker_backbuffer, now);
}

inline void RestoreNativePreFg(ID3D12GraphicsCommandList* list,
                               const NVSDK_NGX_Parameter* parameters, ID3D12Resource* hudless, bool succeeded,
                                const NVSDK_NGX_Handle* handle, bool backbuffer_replaced,
                                const NativePreFgBindings* bindings) {
  if (InsideDirectCall() || parameters == nullptr) return;
  RuntimeLock lock(runtime_mutex);
  const auto worker_now = (bindings != nullptr && bindings->worker_evaluation.output ? SteadyNowNs() : 0);
  const bool worker_owns_present = AcceptNativeFgWorkerRoute(bindings, handle, succeeded, worker_now);
  auto context = reinterpret_cast<uintptr_t>(parameters);
  if (handle != nullptr) {
    const auto binding = fg_service::native_bindings.find(handle);
    context = (binding == fg_service::native_bindings.end() ? 0 : binding->second);
  }
  const auto it = fg_service::streams.find({true, context});
  const bool wrapper_call = bindings != nullptr;
  NativePreFgBindings legacy;
  if (bindings == nullptr && it != fg_service::streams.end() && it->second.native_pending_parameters == parameters
      && (backbuffer_replaced || hudless != nullptr)) {
    legacy = std::exchange(it->second.native_legacy_bindings, {});
    bindings = &legacy;
  }
  const bool borrowed = bindings != nullptr && bindings->serial != 0;
  bool restored = true;
  if (borrowed) {
    auto inputs = bindings->inputs;
    restored = RestoreNativeParameterInputs(parameters, &inputs, false);
    if (std::ranges::any_of(inputs, [](const auto& input) { return input.replacement != nullptr; })) {
      native_parameter_borrows.insert_or_assign(parameters,
          NativeParameterBorrow{.serial = ++native_parameter_borrow_serial, .inputs = std::move(inputs)});
    }
  }
  if (it == fg_service::streams.end()) return;
  auto& stream = it->second;
  if (borrowed && (context != bindings->context || stream.native_serial != bindings->serial
          || stream.native_pending_parameters != parameters)) return;
  const bool matched_replacement = (borrowed || backbuffer_replaced) && stream.native_pending_parameters == parameters;
  const bool proved_consumption = matched_replacement && stream.native_edit_source;
  bool redelivery = false;
  if (matched_replacement) {
    stream.native_pending_parameters = nullptr;
    redelivery = std::exchange(stream.native_pending_redelivery, false);
  }
  bool rollback_recorded = false;
  if (borrowed && !succeeded && !redelivery && bindings->original_backbuffer != nullptr
      && list != nullptr && list == bindings->list.Get() && bindings->recording != nullptr
      && !bindings->recording->closed.load() && !bindings->recording->commands_closed.load()
      && !bindings->recording->submitted.load()
      && submission::RecordingIdentity(list) == std::pair{bindings->recording->list, bindings->recording->generation}) {
    constexpr auto input_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const native_tag_source::NativeBackbufferWrite write(bindings->backbuffer.Get());
    const auto& region = bindings->backbuffer_region;
    fg_service::CopyColor(list, bindings->backbuffer.Get(), input_state, bindings->original_backbuffer.Get(), input_state,
                          0, 0, region.x, region.y, region.width, region.height);
    rollback_recorded = true;
  }
  // A proved re-delivery writes the already accepted edited BB. Restoring
  // the first replacement's raw snapshot would undo that earlier delivery.
  if (!borrowed && !succeeded && !redelivery && backbuffer_replaced && list != nullptr && stream.cached != nullptr
      && stream.cached->original_backbuffer != nullptr && stream.source_backbuffer != nullptr) {
    constexpr auto input_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const native_tag_source::NativeBackbufferWrite write(stream.source_backbuffer);
    const auto& region = stream.cached->native_backbuffer_region;
    fg_service::CopyColor(list, stream.source_backbuffer, input_state,
                          stream.cached->original_backbuffer, input_state, 0, 0,
                          region.x, region.y, region.width, region.height);
    rollback_recorded = true;
  }
  if (!borrowed && hudless != nullptr && stream.cached != nullptr) {
    NVSDK_NGX_Parameter_SetVoidPointer(const_cast<NVSDK_NGX_Parameter*>(parameters),
                                      NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless);
    if (stream.cached->color_inputs_prepared) {
      NVSDK_NGX_Parameter_SetVoidPointer(const_cast<NVSDK_NGX_Parameter*>(parameters),
                                        NVSDK_NGX_DLSSG_Parameter_UI, stream.source_ui);
    }
  }
  if (!borrowed) {
    restored = (hudless == nullptr || PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless)
        && (stream.cached == nullptr || !stream.cached->color_inputs_prepared
            || PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_UI) == stream.source_ui);
  }
  const bool current_display = native_fg_recording_serial.load(std::memory_order_acquire) == stream.native_serial
      && (wrapper_call ? native_fg_owns.load(std::memory_order_acquire) && native_fg_owner == handle
                       : handle == nullptr || native_fg_owner == nullptr || native_fg_owner == handle);
  const bool same_decision = !borrowed || native_sdk_present_input.decision_id == bindings->decision;
  if (handle != nullptr && matched_replacement && borrowed && !redelivery) {
    SettlePresentNativeColourWrite(reinterpret_cast<PresentStream*>(context), bindings->recording,
                                   bindings->serial, succeeded && restored, rollback_recorded);
  }
  if (succeeded && restored && (borrowed || backbuffer_replaced) && stream.cached != nullptr) {
    if (worker_owns_present && wrapper_call && current_display && borrowed && bindings->recording != nullptr
        && matched_replacement && !redelivery) {
      const auto& ticket = bindings->worker_evaluation;
      if (!proved_consumption && backbuffer_replaced && stream.cached->base_frame_group.complete
          && stream.native_configuration == configuration_generation.load() && context != 0
          && stream.cached->color[0] != nullptr) {
        const auto& owner = *reinterpret_cast<const PresentStream*>(context);
        const auto group = RequestedStagePlan().At(stage_plan::Stage::PRESENT);
        if (owner.output == ticket.output && group.count != 0) {
          // Legacy colour is already accepted by the same native SDK worker.
          // Publish no green state until the matching GPU recording completes.
          auto& sample = stream.native_worker_monitor_colors[stream.native_worker_monitor_next];
          stream.native_worker_monitor_next = (stream.native_worker_monitor_next + 1) % stream.native_worker_monitor_colors.size();
          sample = {
              .delivery = {.output = ticket.output, .configuration = stream.native_configuration,
                  .reset_epoch = stream.native_display_epoch,
                  .frame = {.kind = present_frame_policy::SourceKind::SDK_SCOPE, .source = ticket.output.swapchain,
                      .generation = ticket.output.generation, .sequence = bindings->serial, .output_epoch = ticket.output.generation,
                      .pass_begin = group.begin, .pass_count = group.count, .roles = stream.cached->base_frame_group.ready_roles},
                  .accepted_ns = worker_now, .consumer = MonitorConsumer::NATIVE_FG},
              // A committed worker can own a physical output without an
              // explicit viewport binding. Zero is meaningful for retirement,
              // not a substitute for its known output generation.
              .binding_generation = ticket.binding,
              .output_options_revision = owner.native_options_revision,
              .recording = bindings->recording, .marker = stream.cached->color[0]};
        }
      }
    }
    if (borrowed && !proved_consumption && !redelivery && current_display) {
      const auto* marker = stream.cached->color[0];
      native_fg_marker.store(marker, std::memory_order_release);
      std::vector<std::pair<FenceRef, uint64_t>> receipts;
      const auto proof = submission::UseSubmissionTokens(marker, &receipts, bindings->recording.get());
      if ((proof == submission::UseSubmission::kTokens && receipts.size() == 1
           && receipts.front().first->GetCompletedValue() != UINT64_MAX)
          || proof == submission::UseSubmission::kRetiredOnce) {
        native_fg_result.store(fg::Result::SUBMITTED, std::memory_order_release);
        CountNativeFgSubmission(stream.native_serial);
        native_fg_last_submission_ns.store(SteadyNowNs(), std::memory_order_release);
        native_fg_continuing_submission.store(true, std::memory_order_release);
      }
    }
    if (proved_consumption && !redelivery) {
      const bool ordered = !stream.native_pair_discarded && !stream.native_pair_replayed;
      present_frame_policy::Publish(&stream.base_frame_clock, stream.cached->base_frame, ordered,
          stream.cached->base_frame_group.complete);
      if (stream.base_frame_clock.complete && current_display) {
        if (context != 0 && stream.native_configuration == configuration_generation.load()) {
          const auto& owner = *reinterpret_cast<const PresentStream*>(context);
          AcceptMonitorDelivery(&stream.monitor_delivery,
              {.output = owner.output, .configuration = stream.native_configuration,
               .reset_epoch = stream.native_display_epoch, .frame = stream.cached->base_frame,
               .consumer = MonitorConsumer::NATIVE_FG}, SteadyNowNs());
        }
        native_fg_marker.store(stream.cached->color[0], std::memory_order_release);
        // An SDK may submit its borrowed list before returning acceptance.
        // Count that submission only when the producer has an actual receipt.
        if (stream.native_pair_recording_status != nullptr && stream.native_pair_recording_status->submitted.load()) {
          std::vector<std::pair<FenceRef, uint64_t>> receipts;
          const auto proof = submission::UseSubmissionTokens(stream.native_pair_producer_marker, &receipts);
          if ((proof == submission::UseSubmission::kTokens && receipts.size() == 1)
              || (proof == submission::UseSubmission::kComplete && !stream.native_pair_completion.empty())) {
            native_fg_result.store(fg::Result::SUBMITTED, std::memory_order_release);
            CountNativeFgSubmission(stream.native_serial);
            native_fg_last_submission_ns.store(SteadyNowNs(), std::memory_order_release);
            native_fg_continuing_submission.store(true, std::memory_order_release);
          }
        }
      }
    }
    if (handle != nullptr && same_decision && (!proved_consumption || stream.base_frame_clock.complete)) {
      const auto* owner = reinterpret_cast<const PresentStream*>(context);
      if (native_sdk_present_input.identity != nullptr
          && native_sdk_present_input.identity == owner->native_output_identity) {
        native_sdk_present_input = {.identity = native_sdk_present_input.identity,
            .decision_id = native_sdk_present_input.decision_id,
            .owner = owner, .route_id = owner->native_route_id,
            .backbuffer = stream.source_backbuffer, .marker = stream.cached->color[0], .serial = stream.native_serial,
            .guides_unavailable = native_sdk_present_input.guides_unavailable};
      }
    }
  }
  if (matched_replacement && !redelivery && stream.cached != nullptr) {
    for (auto& claim : std::exchange(stream.cached->look_deliveries, {})) {
      if (claim != nullptr && succeeded && restored && current_display && same_decision
          && stream.cached->base_frame_group.complete
          && (!proved_consumption || stream.base_frame_clock.complete)
          && stream.native_configuration == configuration_generation.load()) {
        const auto recording = borrowed ? bindings->recording : (list != nullptr ? submission::ObserveRecording(list) : nullptr);
        StageBorrowedLookDelivery(recording, std::move(claim));
      }
    }
  }
  bool adaptive_rejected = false;
  if (backbuffer_replaced && !redelivery && list != nullptr && stream.cached != nullptr
      && stream.cached->adaptive_delivery.frame.session != nullptr
      && stream.cached->adaptive_recording == submission::RecordingIdentity(list)) {
    const auto delivery = std::exchange(stream.cached->adaptive_delivery, {});
    if (succeeded && restored) {
      StageAdaptiveBorrowedDelivery(list, delivery);
    } else {
      ResolveAdaptiveDelivery(delivery, false);
      adaptive_rejected = delivery.frame.enabled;
    }
  }
  // Older internal consumers return the borrowed HUDLess without the BB flag.
  // A declined invocation owns neither binding and cannot retract another base.
  if ((!succeeded && !redelivery || !restored) && (backbuffer_replaced || hudless != nullptr)) {
    if (same_decision && native_sdk_present_input.owner == reinterpret_cast<const PresentStream*>(context)) {
      const auto input = native_sdk_present_input;
      native_sdk_present_input = {.identity = input.identity, .decision_id = input.decision_id,
          .owner = (input.guides_unavailable ? input.owner : nullptr),
          .route_id = (input.guides_unavailable ? input.route_id : 0),
          .backbuffer = (input.guides_unavailable ? input.backbuffer : nullptr),
          .guides_unavailable = input.guides_unavailable};
    }
    if (adaptive_rejected) {
      fg_service::ResetNativeFrame(&stream);
    } else {
      fg_service::Invalidate(&stream);
    }
    stream.result = fg::Result::FAILED;
    if (current_display) {
      native_fg_continuing_submission.store(false, std::memory_order_release);
      native_fg_marker.store(nullptr, std::memory_order_release);
      native_fg_result.store(fg::Result::FAILED, std::memory_order_release);
    }
  }
}
