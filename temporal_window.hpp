/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

struct Dx11PresentColorTurn {
  reshade::api::command_queue* queue = nullptr;
  reshade::api::swapchain* swapchain = nullptr;
  int64_t application_started_ns = 0;
  bool auto_fallback = false;
};

// Both callbacks run inside the same application Present event.
static thread_local std::vector<Dx11PresentColorTurn> dx11_present_color_turns;

#if defined(NR_NEXUS_DA2_RESEARCH)
static std::shared_mutex temporal_resource_device_install;
static detour_guard::Record temporal_resource_device_record;
static void* real_temporal_resource_device = nullptr;
static std::atomic_bool temporal_resource_device_installed{false};

static HRESULT STDMETHODCALLTYPE GetTemporalResourceDevice(
    ID3D12Resource* resource, REFIID iid, void** output) noexcept {
  using GetDevice = HRESULT(STDMETHODCALLTYPE*)(ID3D12Resource*, REFIID, void**);
  const auto forward = reinterpret_cast<GetDevice>(real_temporal_resource_device);
  if (iid != IID_IUnknown || output == nullptr) return forward(resource, iid, output);
  HMODULE caller = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(_ReturnAddress()), &caller)) return forward(resource, iid, output);
  std::array<wchar_t, MAX_PATH> filename{};
  const auto length = GetModuleFileNameW(caller, filename.data(), static_cast<DWORD>(filename.size()));
  if (length == 0 || length >= filename.size()) return forward(resource, iid, output);
  const auto slash = std::wstring_view(filename.data(), length).find_last_of(L"\\/");
  const auto* base_name = filename.data() + (slash == std::wstring_view::npos ? 0 : slash + 1);
  if (_wcsicmp(base_name, L"DirectML.dll") != 0) return forward(resource, iid, output);

  // The host examines the returned pointer as ID3D12Device. Windows can
  // return a separate canonical IUnknown, with no GetPrivateData slot.
  // Ask the host for the typed interface before returning the native
  // identity expected by DirectML's already supplied native device.
  *output = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Device> typed;
  const auto result = forward(resource, IID_PPV_ARGS(&typed));
  if (FAILED(result) || typed == nullptr) return (FAILED(result) ? result : E_NOINTERFACE);
  auto* native = typed.Get();
  renodx::utils::directx::NativeFromReShadeProxy(&native);
  return native->QueryInterface(iid, output);
}
#endif

inline constexpr GUID kIndependentFrontendEngine{0x475616d1, 0xdddc, 0x491a, {0x85, 0xad, 0x19, 0x21, 0x55, 0x36, 0x8d, 0x13}};

inline bool OtherFgOwnsTemporalOutput(const output_framerate::OutputIdentity& output) {
  const auto native_mode = output_framerate::NativeMode(output);
  return (native_mode && *native_mode != 0) || fg::xefg::Enabled(output) || NativeOwnsPresentOutput(output, nullptr);
}

inline bool IsFullDx11PreEffectsEvent(const reshade::api::rect* source,
    const reshade::api::rect* destination, uint32_t dirty_rect_count) noexcept {
  return source == nullptr && destination == nullptr && dirty_rect_count == 0;
}
struct PreEffectsXeFGDx11Attempt {
  reshade::api::swapchain* logical = nullptr;
  output_framerate::OutputIdentity output;
  uintptr_t application_color = 0;
  uint64_t epoch = 0, sequence = 0;
  bool share_with_nr = false;
  uint64_t partial_capture = 0;
};

inline uintptr_t StandaloneDepthIdentity(uint64_t resource) {
  return resource == 0 ? 0 : reinterpret_cast<uintptr_t>(
      renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(resource)));
}

inline std::pair<FenceRef, uint64_t> StandaloneDx12GuideSubmission(const PresentGuideSet& capture) {
  if (capture.sr_recording == nullptr || !capture.sr_recording->commands_closed.load()
      || !capture.sr_recording->submitted.load() || !capture.observes_scene_writes
      || capture.completed_multiple_queues || StandaloneSceneSuperseded(capture)) return {};
  if (capture.dx12_guide_read_required && (capture.dx12_guide_read == nullptr
      || !capture.dx12_guide_read->forwarded_with_receipt.load(std::memory_order_acquire))) return {};

  std::vector<std::pair<FenceRef, uint64_t>> receipts;
  const auto use = submission::UseSubmissionTokens(capture.marker, &receipts, capture.sr_recording.get(),
                                                   /*require_native_forward=*/true);
  if (use == submission::UseSubmission::kRetiredOnce) {
    receipts.emplace_back(capture.completed_fence, capture.completed_value);
  } else if (use != submission::UseSubmission::kTokens || !capture.completed_fence.empty()) {
    return {};
  }
  // A replay writes the same guide clones. A latest fence, even on the same
  // queue, cannot stand in for the one execution associated with the camera.
  if (receipts.size() != 1 || receipts.front().first.empty() || receipts.front().second == 0
      || receipts.front().first->GetCompletedValue() == UINT64_MAX) return {};
  return std::move(receipts.front());
}

// Called only by the actual NR / FG consumers, after selecting a unique
// source. The game's Wait identifies the ordered scene, but another signal
// can satisfy its value. Fence the captured private textures independently.
inline bool OrderStandaloneDx12GuideRead(const PresentGuideSet& capture, ID3D12CommandQueue* queue) {
  const auto& read = capture.dx12_guide_read;
  if (!read || !read->forwarded_with_receipt.load(std::memory_order_acquire) || !read->HasCurrentFrontend()
      || read->capture_serial != capture.serial || !queue || read->present_queue.Get() != queue) return false;
  if (read->producer_queue.Get() == queue || read->private_ordered) return true;
  if (!read->game_waited.load(std::memory_order_acquire)) return false;
  const auto [fence, value] = StandaloneDx12GuideSubmission(capture);
  if (!value || fence.empty()) return false;
  const auto completed = fence->GetCompletedValue();
  if (completed == UINT64_MAX || (completed < value && FAILED(queue->Wait(fence.fence, value)))) return false;
  read->private_ordered = true;
  return true;
}

inline bool HasSingleStandaloneSr(const PresentGuideSet& capture, const PresentStream& stream,
                                  uintptr_t application_buffer) {
  const auto owner = output_framerate::MatchPresentColorOwner(stream.application_output, application_buffer);
  if (!owner) return false;
  bool observed = false;
  for (const auto& activity : stream.standalone_sr_activity) {
    const auto& observation = activity.observation;
    if (activity.d3d11 != capture.d3d11 || observation.owner != owner || observation.configuration != capture.sr_configuration
        || observation.returned_ns <= stream.standalone_source_begin_ns || observation.returned_ns > stream.application_time_ns) continue;
    // An SR with no usable guides still makes an intermediate color ambiguous.
    if (observed || observation.returned_ns > capture.captured_ns) return false;
    observed = true;
  }
  return observed;
}

inline bool MatchesStandaloneDx12GuideRead(const PresentGuideSet& capture, const PresentStream& stream,
                                           IUnknown* queue, IUnknown* application_color) {
  const auto& read = capture.dx12_guide_read;
  const auto& source = stream.standalone_source;
  const auto& tail = capture.native_copy_tail;
  const bool ordered = !tail.sealed && capture.dx12_ordered_sr_output
      && capture.dx12_ordered_sr_output == stream.application_output;
  const auto application_buffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(application_color));
  const bool reader_matches = read != nullptr && read->HasCurrentFrontend()
      && read->forwarded_with_receipt.load(std::memory_order_acquire)
      && read->capture_serial == capture.serial && (ordered || capture.output == stream.application_output)
      && read->configuration == configuration_generation.load(std::memory_order_relaxed)
      && read->frontend == stream.temporal_frontend && read->frontend == source.frontend
      && (read->application_buffer == application_buffer || (read->application_buffer == 0 && (tail.sealed || ordered)))
      && application_buffer == source.application_color && read->buffer_generation == source.buffer_generation
      && read->present_queue == stream.standalone_dx12_queue
      && renodx::utils::directx::SameNativeObject(read->present_queue.Get(), queue)
      && (renodx::utils::directx::SameNativeObject(read->producer_queue.Get(), queue)
          || (ordered && read->game_waited.load(std::memory_order_acquire)));
  if (!reader_matches) return false;
  if (!tail.sealed && !ordered) return true;
  Microsoft::WRL::ComPtr<ID3D12Resource> color;
  uint64_t generation = 0;
  UINT bytes = sizeof(generation);
  if (FAILED(application_color->QueryInterface(IID_PPV_ARGS(&color)))) return false;
  if (FAILED(color->GetPrivateData(kAdaptiveOutputIdentityGuid, &bytes, &generation))
      || bytes != sizeof(generation)) generation = 0;
  if (ordered) {
    const auto& current = stream.temporal_source.pair.current;
    const auto route = output_framerate::FindSourceOutput(capture.sr_source);
    if ((route && route != stream.application_output) || !HasSingleStandaloneSr(capture, stream, application_buffer)) return false;
    const bool same_scene = stream.temporal_source_new && !stream.temporal_media_source.associated && !stream.temporal_game_reset
        && current.content == temporal_guides::Content::APPLICATION && temporal_guides::Known(current)
        && source.source_epoch == stream.temporal_epoch && source.source_sequence == current.source.sequence
        && current.region.x == 0 && current.region.y == 0 && current.region.width == capture.output_width
        && current.region.height == capture.output_height && capture.native_motion_source != 0
        && capture.native_depth_source != 0 && capture.contract.has_jitter && read->motion && read->depth;
    if (!same_scene) return false;
    if (capture.HasOrderedScene(application_buffer, generation)) return true;
    // A game may draw its final composite directly to the application
    // buffer. The current single-view submission must belong to this
    // frontend/queue and have no conflicting writes.
    if (!stream.temporal_fg_owner || !source.complete_scene || !source.application_attempt || !source.buffer_generation
        || source.buffer_generation != stream.standalone_dx12_buffer_generation
        || !capture.SingleViewSameQueueScene(application_buffer)) return false;
    const auto desc = color->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
        && desc.SampleDesc.Count == 1 && desc.Width == current.region.width && desc.Height == current.region.height;
  }
  return generation != 0 && tail.destination == application_buffer && tail.buffer_generation == source.buffer_generation
      && output_framerate::MatchPresentColorOwner(capture.output, application_buffer) == tail.owner
      && generation == tail.destination_generation;
}

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dx12_guide_observation.hpp"
#endif

inline bool ReplacesOrderedDx11Source(const PresentStream& stream, const PresentGuideSet& candidate) {
  const auto& primary = stream.dx11_ordered_sr_primary;
  return candidate.dx11_ordered_sr_output && primary.handle != 0
      && (primary.handle != candidate.sr_source.handle || primary.generation != candidate.sr_source.generation);
}

inline PresentGuideSet* SelectStandaloneNativeGuides(const PresentStream& stream, IUnknown* color,
                                                   IUnknown* queue, bool d3d11, bool dlaa_source) {
  if ((!stream.temporal_fg_owner && !dlaa_source) || !stream.standalone_source.complete_scene
      || color == nullptr || queue == nullptr) return nullptr;
  const auto resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color));
  PresentGuideSet* selected = nullptr;
  PresentGuideSet* ordered = nullptr;
  bool ordered_ambiguous = false;
  bool saw_intermediate = false;
  for (auto& candidate : present_guide_sets) {
    const bool ordered_candidate = d3d11 && !dlaa_source && candidate.dx11_ordered_sr_output;
    const bool ordered_dx12 = !d3d11 && !dlaa_source && !candidate.native_copy_tail.sealed
        && candidate.dx12_ordered_sr_output == stream.application_output && candidate.dx12_ordered_sr_output;
    const auto copied_scene = (!d3d11 && candidate.native_copy_tail.sealed
        ? candidate.native_copy_tail.destination : 0);
    if (candidate.serial == 0 || candidate.d3d11 != d3d11
        || (!ordered_dx12 && (ordered_candidate ? candidate.dx11_ordered_sr_output : candidate.output) != stream.application_output)
        || (!ordered_candidate && !ordered_dx12 && candidate.sr_source.resource != resource && copied_scene != resource)
        || candidate.sr_configuration != configuration_generation.load(std::memory_order_relaxed)
        || candidate.captured_ns <= stream.standalone_source_begin_ns || candidate.captured_ns > stream.application_time_ns
        || candidate.sr_sequence == 0) continue;
    if (ordered_dx12) {
      if (candidate.output_width != stream.temporal_source.pair.current.region.width
          || candidate.output_height != stream.temporal_source.pair.current.region.height) continue;
      if (saw_intermediate) ordered_ambiguous = true;
      saw_intermediate = true;
    }
    const auto source = features.find(candidate.source_handle);
    if (source == features.end() || source->second.source_generation != candidate.sr_source.generation
        || source->second.sr_sequence != candidate.sr_sequence) continue;
    if (d3d11) {
      if (candidate.sr_context != queue) continue;
      if (ordered_candidate) {
        if (stream.temporal_media_source.associated || stream.temporal_game_reset
            || candidate.output_width != stream.temporal_source.pair.current.region.width
            || candidate.output_height != stream.temporal_source.pair.current.region.height
            || stream.temporal_source.pair.current.region.x != 0 || stream.temporal_source.pair.current.region.y != 0
            || (!candidate.dx11_ordered_motion && !candidate.dx11_ordered_depth)) continue;
        if (ReplacesOrderedDx11Source(stream, candidate)) {
          // A live second view is ambiguous. The game can also recreate the
          // only SR feature without replacing its swapchain or handle address.
          const auto& primary = stream.dx11_ordered_sr_primary;
          const auto previous = features.find(reinterpret_cast<const NVSDK_NGX_Handle*>(primary.handle));
          if (previous != features.end() && previous->second.source_generation == primary.generation) {
            ordered_ambiguous = true;
            continue;
          }
        }
        if (ordered != nullptr && ordered->source_handle != candidate.source_handle) {
          ordered_ambiguous = true;
          continue;
        }
        if (ordered == nullptr || candidate.sr_sequence > ordered->sr_sequence) ordered = &candidate;
        continue;
      }
    } else {
      if (stream.temporal_fg_owner && !candidate.dx12_full_sr_output) continue;
      if (candidate.dx12_guide_read_required && !MatchesStandaloneDx12GuideRead(candidate, stream, queue, color)) continue;
      const auto [fence, value] = StandaloneDx12GuideSubmission(candidate);
      if (value == 0) continue;
      std::shared_lock completions(queue_completion_mutex);
      auto* native_queue = (candidate.dx12_guide_read != nullptr ? candidate.dx12_guide_read->producer_queue.Get()
                                                               : static_cast<ID3D12CommandQueue*>(queue));
      const auto producer = queue_completions.find(native_queue);
      if (producer == queue_completions.end() || fence.fence != producer->second.fence) continue;
      if (ordered_dx12) {
        ordered = &candidate;
        continue;
      }
    }
    if (selected != nullptr) return nullptr;
    selected = &candidate;
  }
  if (selected != nullptr || ordered == nullptr || ordered_ambiguous) return selected;
  if (d3d11 && !HasSingleStandaloneSr(*ordered, stream, resource)) return nullptr;
  const auto device = stream.application_output.device;
  const auto live = std::ranges::count_if(present_streams, [device](const auto& item) {
    return item.second.application_output.device == device && item.second.temporal_fg_owner;
  });
  // The previous Present closes the interval, so an independent snapshot
  // cannot be offered to a later source. The direct proof remains preferred.
  return live == 1 ? ordered : nullptr;
}

// Run once before NR and other effects can change the application image.
// OBSERVE_VIEW is restricted to sampling. Every actual consumer repeats the
// source checks with CONSUME, including the current private reader receipt.
inline bool CanEstimateStandaloneFrame(const PresentStream& stream, const void* device, bool d3d11) {
  if (device == nullptr || !stream.temporal_fg_owner || !stream.standalone_source.complete_scene
      || stream.temporal_media_source.associated
      || stream.temporal_frontend != standalone_xefg_frontend.load(std::memory_order_acquire)) return false;
  const auto configuration = configuration_generation.load(std::memory_order_relaxed);
  if (!stream.standalone_sr_activity.empty()) {
    const auto owner = output_framerate::MatchNativeSwapchain(stream.temporal_frontend);
    if (owner.device == reinterpret_cast<uintptr_t>(device)
        && output_framerate::ResolveRegisteredPresentOutput(owner) == stream.application_output
        && std::ranges::any_of(stream.standalone_sr_activity, [&](const PresentStream::StandaloneSrActivity& activity) {
             const auto& observation = activity.observation;
             return observation.owner == owner && activity.d3d11 == d3d11 && observation.configuration == configuration
                 && observation.returned_ns > stream.standalone_source_begin_ns && observation.returned_ns <= stream.application_time_ns;
           })) return false;
  }
  return std::ranges::none_of(present_guide_sets, [&](const PresentGuideSet& capture) {
    // A game SR execution can be known even when its offscreen output cannot
    // be associated with S. Leave that source on the native investigation path.
    return capture.serial != 0 && !capture.dx11_ordered_sr_output && capture.d3d11 == d3d11 && capture.device_identity == device
        && (!capture.output || capture.output == stream.application_output)
        && capture.sr_sequence != 0 && capture.captured_ns > stream.standalone_source_begin_ns
        && capture.captured_ns <= stream.application_time_ns
        && capture.sr_configuration == configuration;
  });
}

inline void RememberOrderedDx11GuideSource(PresentStream& stream, const PresentGuideSet* capture,
                                          uint64_t epoch, uint64_t sequence) {
  const auto& delivery = stream.standalone_guides;
  if (capture == nullptr || !capture->dx11_ordered_sr_output || !delivery.HasGuides(epoch, sequence)) return;
  if ((capture->dx11_ordered_motion && delivery.guides.motion_ready
       && delivery.motion_source == temporal_backend::MotionSourceDx12::NATIVE)
      || (capture->dx11_ordered_depth && delivery.guides.depth_ready && delivery.native_depth
          && delivery.native_depth_source != 0 && delivery.native_depth_source == capture->native_depth_source)) {
    stream.dx11_ordered_sr_primary = capture->sr_source;
  }
}

// A direct SR capture can supply just motion or just depth. Complete it
// from the same scene before effects change the application color.
inline uint64_t SharedPartialDx11Capture(const PresentGuideSet* guides, reshade::api::color_space space) {
  if (guides == nullptr || guides->standalone_only || !guides->dx11_full_sr_output || guides->dx11_ordered_sr_output
      || (space != reshade::api::color_space::hdr10_pq && space != reshade::api::color_space::scrgb
          && space != reshade::api::color_space::srgb)
      || (guides->motion11 == nullptr) == (guides->depth11 == nullptr)) return 0;
  return guides->serial;
}

inline void SubmitPreEffectsXeFGDx11(const temporal_backend::Dx11PreEffectsSource& captured, void* raw) noexcept {
  const auto& request = *static_cast<const PreEffectsXeFGDx11Attempt*>(raw);
  GuardHook([&] {
    if (captured.queue == nullptr || captured.color == nullptr || captured.application_color == nullptr
        || captured.producer_fence == nullptr || captured.producer_value == 0
        || captured.buffer_generation == 0 || captured.application_attempt == 0) return;
    const BridgeDeviceLock depth_section;
    if (!depth_section.OwnsSection()) return;
    RuntimeLock lock(runtime_mutex);
    const auto entry = present_streams.find(request.logical);
    if (entry == present_streams.end() || request.output != entry->second.application_output
        || captured.queue != bridge.queue) return;
    const auto application_color = reinterpret_cast<uintptr_t>(
        renodx::utils::directx::NativeIdentity(captured.application_color));
    if (application_color == 0 || request.application_color != application_color) return;
    bool share_with_nr = request.share_with_nr;
    if (share_with_nr) {
      D3D11_TEXTURE2D_DESC application_desc{};
      captured.application_color->GetDesc(&application_desc);
      const auto staged_desc = captured.color->GetDesc();
      // The Bridge's own NR inputs describe the unconverted application
      // color. A frontend snapshot that swizzled or changed it is not shared.
      share_with_nr = application_desc.Format == staged_desc.Format && application_desc.Width == staged_desc.Width
          && application_desc.Height == staged_desc.Height && application_desc.SampleDesc.Count == 1
          && staged_desc.SampleDesc.Count == 1;
    }
    auto& stream = entry->second;
    const auto& pair = stream.temporal_source.pair;
    const bool fg_guides = stream.temporal_fg_owner && EffectiveIndependentFgEnabled()
        && !UsesVfgGenerator(stream.temporal_fg_ui.installed_engine)
        && stream.temporal_frontend == reinterpret_cast<uintptr_t>(captured.frontend);
    const bool video_guides = video::UsesGuides() && video::Attached(captured.frontend)
        && stream.standalone_source.Matches(reinterpret_cast<uintptr_t>(captured.frontend), application_color,
            captured.buffer_generation, captured.application_attempt, request.epoch, request.sequence);
    if ((!fg_guides && !video_guides)
        || stream.temporal_epoch != request.epoch || pair.current.source.sequence != request.sequence
        || !stream.temporal_source_new || stream.temporal_source_pending || stream.temporal_media_source.associated
        || stream.temporal_delivery.edited || stream.temporal_delivery.HasGuides(request.epoch, request.sequence)
        || stream.standalone_guides.HasGuides(request.epoch, request.sequence)) return;
    auto* native_guides = SelectStandaloneNativeGuides(stream, captured.application_color,
        renodx::utils::directx::NativeIdentity(bridge.context_native), true, !fg_guides);
    if (request.partial_capture != 0
        && (!share_with_nr || native_guides == nullptr || native_guides->serial != request.partial_capture)) return;
    if (!fg_guides && video::GuideMode() == kPresentGuidesRequired
        && (native_guides == nullptr || native_guides->motion11 == nullptr)) return;
    const bool native_only = !TemporalGuideEstimationEnabled();
    if (native_only && native_guides == nullptr) return;
    if (native_guides != nullptr && native_guides->dx11_ordered_sr_output) share_with_nr = false;
    const bool xefg = fg_guides && standalone_xefg_frontend.load(std::memory_order_acquire) == stream.temporal_frontend;
    const bool virtual_view = !xefg || (native_guides == nullptr
        && CanEstimateStandaloneFrame(stream, renodx::utils::directx::NativeIdentity(bridge.device11_base), true));
    if (request.share_with_nr && !share_with_nr && !virtual_view) return;
    stream.standalone_dx11_early = {.output = request.output, .shared_with_nr = share_with_nr,
        .partial_capture = request.partial_capture,
        .color_space = captured.color_space, .source_epoch = request.epoch, .source_sequence = request.sequence,
        .buffer_generation = captured.buffer_generation, .application_attempt = captured.application_attempt,
        .application_color = application_color, .color = captured.color,
        .producer_fence = captured.producer_fence, .producer_value = captured.producer_value};
    const InjectedCommandScope injected;
    temporal_backend::FrameDx12 frame{.color = captured.color, .color_state = D3D12_RESOURCE_STATE_COMMON,
        .color_space = captured.color_space, .source_generation = request.epoch, .source_sequence = request.sequence,
        .reset = !pair.continuous, .visible_x = pair.current.region.x, .visible_y = pair.current.region.y,
        .visible_width = pair.current.region.width, .visible_height = pair.current.region.height};
    const auto submit = [&] {
      if (video_guides && !fg_guides && !native_only && !native_guides && !share_with_nr
          && sr::video::passes_before.load() == 0
          && stream.standalone_submission.TryStage(captured.queue, frame,
              {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
              captured.producer_fence, captured.producer_value, RequestedTemporalNvof(),
              RequestedAmdAnalysisSettings(), RequestedTemporalDepthPolicy())) return true;
      return stream.standalone_submission.Submit(captured.queue, frame,
          {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
          captured.producer_fence, captured.producer_value, nullptr, RequestedTemporalNvof(),
          (virtual_view ? nullptr : &kStandaloneCameraShader), nullptr, RequestedAmdAnalysisSettings(),
          &kStandaloneSdkDepthShader, nullptr, false, share_with_nr || video_guides, RequestedTemporalDepthPolicy(),
          /*snapshot_for_xefg=*/false, /*early_camera_completion=*/!virtual_view, native_only);
    };
    const auto bind_motion = [&](ID3D12Resource* motion, const FeatureState& contract) {
      if (motion == nullptr) return;
      const auto extent = motion->GetDesc();
      const auto color = captured.color->GetDesc();
      const bool low_resolution = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
      const auto width = static_cast<float>(low_resolution ? contract.input_width : color.Width);
      const auto height = static_cast<float>(low_resolution ? contract.input_height : color.Height);
      if (width <= 0.f || height <= 0.f) return;
      frame.native_motion = motion;
      frame.motion_view_scale_x = width / static_cast<float>(extent.Width);
      frame.motion_view_scale_y = height / static_cast<float>(extent.Height);
      frame.motion_view_offset_x = static_cast<float>(contract.motion_x) / extent.Width;
      frame.motion_view_offset_y = static_cast<float>(contract.motion_y) / extent.Height;
      frame.motion_to_uv_x = contract.motion_scale_x / width;
      frame.motion_to_uv_y = contract.motion_scale_y / height;
      frame.motion_includes_jitter = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
    };
    const bool ordered = native_guides != nullptr && native_guides->dx11_ordered_sr_output;
    if (ordered && ReplacesOrderedDx11Source(stream, *native_guides)) {
      frame.reset = true;
      stream.standalone_dx11_early.reset_capture = native_guides->serial;
    }
    auto* native_motion11 = (native_guides != nullptr && (!ordered || native_guides->dx11_ordered_motion)
        ? native_guides->motion11 : nullptr);
    auto* native_depth11 = (native_guides != nullptr && (!ordered || native_guides->dx11_ordered_depth)
        ? native_guides->depth11 : nullptr);
    const bool captured_pair = native_motion11 != nullptr && native_depth11 != nullptr
        && native_guides->dx11_full_sr_output && native_guides->contract.has_jitter
        && native_guides->native_motion_source != 0 && native_guides->native_depth_source != 0;
    if (native_only && !captured_pair) return;
    if (virtual_view || captured_pair || request.partial_capture != 0) {
      // The completed game SR recording owns the available cloned inputs. Use
      // its own geometry, not the camera observer's separate DSV viewport.
      if (native_guides != nullptr && native_guides->dx11_full_sr_output
          && native_guides->contract.input_width != 0 && native_guides->contract.input_height != 0
          && bridge.context_native != nullptr) {
        if (native_motion11 != nullptr || native_depth11 != nullptr) {
          if (stream.standalone_depth11 == nullptr) {
            stream.standalone_depth11 = std::make_unique<temporal_backend::StandaloneDepthDx11>(
                std::span{reinterpret_cast<const std::byte*>(__bridge_depth.data()), __bridge_depth.size()},
                &renodx::utils::directx::SameNativeObject,
                std::span{reinterpret_cast<const std::byte*>(__bridge_motion.data()), __bridge_motion.size()});
          }
          auto lease = stream.standalone_depth11->Capture(bridge.device11_base, bridge.context_native,
              bridge.device12, captured.queue, native_depth11, request.epoch, request.sequence, native_motion11,
              /*keep_motion_on_invalid_depth=*/true);
          if (lease) {
            const auto& contract = native_guides->contract;
            bool submitted = false;
            auto* motion = lease.Motion12();
            const auto status = lease.SubmitRead([&](ID3D12Resource* depth) {
              bind_motion(motion, contract);
              if (depth != nullptr) {
                const auto extent = depth->GetDesc();
                frame.native_depth = depth;
                frame.native_depth_inverted =
                    (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
                frame.depth_view_scale_x = static_cast<float>(contract.input_width) / extent.Width;
                frame.depth_view_scale_y = static_cast<float>(contract.input_height) / extent.Height;
                frame.depth_view_offset_x = static_cast<float>(contract.depth_x) / extent.Width;
                frame.depth_view_offset_y = static_cast<float>(contract.depth_y) / extent.Height;
              }
              frame.native_jitter_known = contract.has_jitter;
              if (frame.native_jitter_known) {
                frame.native_jitter_u = contract.jitter_x / contract.input_width;
                frame.native_jitter_v = contract.jitter_y / contract.input_height;
              }
              frame.reset |= contract.frame_reset != 0;
              submitted = submit();
            });
            if (SUCCEEDED(status) && submitted) {
              if (stream.standalone_guides.motion_source == temporal_backend::MotionSourceDx12::NATIVE) {
                stream.standalone_guides.native_motion_source = native_guides->native_motion_source;
              }
              if (stream.standalone_guides.native_depth) {
                stream.standalone_guides.native_depth_source = native_guides->native_depth_source;
              }
              if (captured_pair) {
                stream.standalone_guides.StampNativePair(native_guides->serial,
                    native_guides->native_motion_source, native_guides->native_depth_source, request.epoch, request.sequence,
                    {contract.jitter_x, contract.jitter_y});
              }
              if (xefg && (captured_pair || request.partial_capture != 0)) {
                PublishStandaloneStreamlineCamera(stream, StandaloneStreamlineCamera11(stream, native_guides),
                    stream.standalone_guides, native_guides, request.epoch, request.sequence);
              }
              RememberOrderedDx11GuideSource(stream, native_guides, request.epoch, request.sequence);
            } else if (FAILED(status)) {
              stream.standalone_guides = {};
            }
            return;
          }
        }
      }
      submit();
      return;
    }
    bool submitted = false;
    const auto& observed = stream.standalone_camera_frames[request.sequence % stream.standalone_camera_frames.size()];
    const auto explicit_camera = StandaloneStreamlineCamera11(stream, native_guides);
    const bool motion_only = explicit_camera && native_motion11 != nullptr && native_depth11 == nullptr;
    const bool current_depth_view = observed && observed->frame
        == temporal_backend::standalone_xefg_camera::FrameId{request.epoch, request.sequence}
        && observed->surface.depth_resource != 0;
    if ((current_depth_view || motion_only) && bridge.context_native != nullptr) {
      if (stream.standalone_depth11 == nullptr) {
        stream.standalone_depth11 = std::make_unique<temporal_backend::StandaloneDepthDx11>(
            std::span{reinterpret_cast<const std::byte*>(__bridge_depth.data()), __bridge_depth.size()},
            &renodx::utils::directx::SameNativeObject,
            std::span{reinterpret_cast<const std::byte*>(__bridge_motion.data()), __bridge_motion.size()});
      }
      auto* observed_depth = (motion_only ? nullptr : reinterpret_cast<ID3D11Texture2D*>(observed->surface.depth_resource));
      const auto native_depth_identity = StandaloneDepthIdentity(reinterpret_cast<uint64_t>(observed_depth));
      const bool native_depth_known = observed_depth != nullptr && native_guides != nullptr
          && (!ordered || native_guides->dx11_ordered_depth) && native_guides->native_depth_source == native_depth_identity;
      auto guides = stream.standalone_depth11->Capture(bridge.device11_base, bridge.context_native,
          bridge.device12, captured.queue, observed_depth,
          request.epoch, request.sequence, native_motion11,
          /*keep_motion_on_invalid_depth=*/explicit_camera != nullptr);
      if (guides) {
        auto* native_motion = guides.Motion12();
        const auto result = guides.SubmitRead([&](ID3D12Resource* resource) {
          if (resource != nullptr) {
            frame.native_depth = resource;
            // Before validation this orientation is only a reversible gather encoding.
            frame.native_depth_inverted = (native_depth_known
                ? (native_guides->contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0
                : stream.standalone_camera && stream.standalone_camera->depth_direction
                    == temporal_backend::standalone_camera_source::DepthDirection::REVERSED);
            const auto extent = resource->GetDesc();
            const auto& viewport = observed->surface.viewport;
            frame.depth_view_scale_x = viewport.width / static_cast<float>(extent.Width);
            frame.depth_view_scale_y = viewport.height / static_cast<float>(extent.Height);
            frame.depth_view_offset_x = viewport.x / static_cast<float>(extent.Width);
            frame.depth_view_offset_y = viewport.y / static_cast<float>(extent.Height);
          }
          if (explicit_camera && native_guides->contract.input_width != 0 && native_guides->contract.input_height != 0) {
            frame.native_jitter_known = true;
            frame.native_jitter_u = explicit_camera->constants->jitter_x / native_guides->contract.input_width;
            frame.native_jitter_v = explicit_camera->constants->jitter_y / native_guides->contract.input_height;
            frame.reset |= explicit_camera->constants->reset;
          } else if (current_depth_view && observed->jitter_ndc) {
            frame.native_jitter_known = true;
            frame.native_jitter_u = (*observed->jitter_ndc)[0] * .5f;
            frame.native_jitter_v = (*observed->jitter_ndc)[1] * -.5f;
          }
          if (native_guides != nullptr) {
            bind_motion(native_motion, native_guides->contract);
          }
          frame.reset |= native_guides != nullptr && native_guides->contract.frame_reset != 0;
          submitted = submit();
        });
        if (FAILED(result)) {
          stream.standalone_guides = {};
          return;
        }
        if (submitted) {
          if (stream.standalone_guides.native_depth) {
            stream.standalone_guides.native_depth_source = native_depth_identity;
            stream.standalone_guides.native_depth_convention_known =
                native_depth_known || stream.standalone_camera.has_value();
          }
          RememberOrderedDx11GuideSource(stream, native_guides, request.epoch, request.sequence);
          PublishStandaloneStreamlineCamera(stream, explicit_camera, stream.standalone_guides,
                                           native_guides, request.epoch, request.sequence);
        }
        if (FAILED(result) || !submitted) return;
      }
    }
    if (!submitted) submitted = submit();
  });
}

inline void ObserveTemporalApplication(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                                       int64_t application_started_ns = 0,
                                       Dx11PreEffectsFallback* dx11_pre_effects = nullptr,
                                       bool full_dx11_pre_effects_event = false) {
  if (queue == nullptr || swapchain == nullptr || queue->get_device() != swapchain->get_device()
      || queue->get_device() == nullptr || swapchain->get_back_buffer_count() == 0) return;
  const auto api = queue->get_device()->get_api();
  if (api != reshade::api::device_api::d3d12 && api != reshade::api::device_api::d3d11) return;
  using temporal_backend::client::CompanionStatus;
  std::shared_ptr<temporal_backend::client::Module> module;
  CompanionStatus companion;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
    companion = temporal_backend::client::modules.status;
  }

  const auto color = swapchain->get_current_back_buffer();
  if (color.handle == 0) return;
  const auto output = output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain), color.handle);
  if (!output) return;
  auto* frontend = reinterpret_cast<IDXGISwapChain4*>(swapchain->get_native());
  const auto owns = (module == nullptr ? nullptr
      : api == reshade::api::device_api::d3d12 ? module->owns_frontend12 : module->owns_frontend11);
  const bool has_frontend = owns != nullptr && owns(frontend);
  const bool video_output = has_frontend && video::Attached(frontend);
  const bool video_guides = video_output && video::UsesGuides();
  uint32_t installed_engine = UINT32_MAX;
  UINT installed_size = sizeof(installed_engine);
  if (has_frontend && (FAILED(frontend->GetPrivateData(kIndependentFrontendEngine, &installed_size, &installed_engine))
      || installed_size != sizeof(installed_engine) || installed_engine > kDlssMfgEngine)) installed_engine = UINT32_MAX;
  // Direct video uses the same source frontend but has no FG provider.
  const bool own_window = has_frontend && (!video_output || installed_engine != UINT32_MAX);
  const bool vfg_window = UsesVfgGenerator(installed_engine);
  const bool requested = (own_window ? IndependentFgEnabledForEngine(installed_engine) : RequestedIndependentFgEnabled());
#if defined(NR_NEXUS_DA2_RESEARCH)
  if (module != nullptr && api == reshade::api::device_api::d3d12
      && TemporalGuideEstimationEnabled()
      && !temporal_resource_device_installed.load(std::memory_order_acquire)
      && ((own_window && requested && !vfg_window) || ExternalIndependentFgGuideFeedEnabled()
          || EffectiveNativeDlaaEnabled()
          || (enabled.load(std::memory_order_relaxed)
              && present_guides.load(std::memory_order_relaxed) == kPresentGuidesOptional))) {
    auto* resource = reinterpret_cast<ID3D12Resource*>(color.handle);
    void* get_device = (*reinterpret_cast<void***>(resource))[7];
    HMODULE host = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(get_device), &host)
        && GetProcAddress(host, "ReShadeRegisterAddon") != nullptr) {
      std::unique_lock lock(temporal_resource_device_install);
      if (!temporal_resource_device_installed.load(std::memory_order_relaxed) && fg::PinRuntimeCallback()
          && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(get_device), &host)) {
        // Anchor workers can retire after host callbacks are unregistered.
        // The code-only repair must remain reachable until process exit.
        real_temporal_resource_device = get_device;
        const std::array hooks{detour_guard::Hook{.name = "DirectML resource identity",
                                                  .real = &real_temporal_resource_device,
                                                  .detour = reinterpret_cast<void*>(&GetTemporalResourceDevice),
                                                  .record = &temporal_resource_device_record}};
        size_t failed = 0;
        temporal_resource_device_installed.store(detour_guard::AttachAll(hooks, &failed) == hooks.size(),
                                                 std::memory_order_release);
      }
    }
  }
#endif
  temporal_dxgi::StartupReceipt startup;
  UINT startup_size = sizeof(startup);
  if (!own_window && (frontend == nullptr
      || FAILED(frontend->GetPrivateData(temporal_dxgi::INDEPENDENT_STARTUP_INFO, &startup_size, &startup))
      || startup_size != sizeof(startup))) {
    startup = {};
  }
  const bool shared_dlss_mfg = startup.outcome == temporal_dxgi::StartupOutcome::GAME_DLSS_MFG;
  temporal_backend::ApplicationFrameIdentityDxgi application_identity;
  UINT identity_size = sizeof(application_identity);
  if (!has_frontend || FAILED(frontend->GetPrivateData(temporal_backend::APPLICATION_FRAME_IDENTITY_DXGI,
          &identity_size, &application_identity)) || identity_size != sizeof(application_identity)) {
    application_identity = {};
  }
  const auto provider = (api == reshade::api::device_api::d3d12 && !has_frontend
      ? fg::xefg::ReadSourceTemporalAssociation(reinterpret_cast<uintptr_t>(swapchain), frontend)
      : fg::xefg::SourceTemporalAccess{});
  const auto provider_feed = (ExternalIndependentFgGuideFeedEnabled() && fg::xefg::SourceTemporalFeedReady(provider)
      ? provider.Identity() : fg::xefg::SourceTemporalIdentity{});
  const auto provider_application_registration = (provider_feed
      ? output_framerate::MatchPresentColorOwner(output, color.handle)
      : output_framerate::OutputIdentity{});
  const auto provider_backbuffer = (provider_feed ? reinterpret_cast<uintptr_t>(
      renodx::utils::directx::NativeIdentity(reinterpret_cast<ID3D12Resource*>(color.handle))) : 0);
  const bool provider_consumer = provider_feed && provider_application_registration;
  uint32_t width = 0, height = 0;
  if (api == reshade::api::device_api::d3d12) {
    const auto desc = reinterpret_cast<ID3D12Resource*>(color.handle)->GetDesc();
    if (desc.Width > UINT32_MAX || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return;
    width = static_cast<uint32_t>(desc.Width);
    height = desc.Height;
  } else {
    D3D11_TEXTURE2D_DESC desc{};
    reinterpret_cast<ID3D11Texture2D*>(color.handle)->GetDesc(&desc);
    width = desc.Width;
    height = desc.Height;
  }
  if (width == 0 || height == 0) return;
  const auto source_size = temporal_dxgi::ReadSourceSize(frontend, width, height);
  const auto space = swapchain->get_color_space();
  const auto now = (application_started_ns != 0 ? application_started_ns : SteadyNowNs());
  if (api == reshade::api::device_api::d3d11) {
    auto* native = reinterpret_cast<ID3D11Device*>(queue->get_device()->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&native);
    temporal_media::mf::PollBody(native);
  }
  bool capture_pre_effects = false;
  bool camera_hooks_ready = api != reshade::api::device_api::d3d12;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> dx12_guide_queue;
  if (api == reshade::api::device_api::d3d12 && own_window && requested && !vfg_window) {
    auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
      const bool guide_hooks_ready = InstallQueueCompletionHooks(native_queue);
      camera_hooks_ready = (installed_engine == 1 || installed_engine == kDlssMfgEngine) && guide_hooks_ready;
    if (guide_hooks_ready && application_identity.buffer_generation != 0 && TracksNativeGuideQueue(native_queue)) {
      dx12_guide_queue = native_queue;
    }
  }
  PreEffectsXeFGDx11Attempt early_xefg;
  {
    RuntimeLock lock(runtime_mutex);
    auto& stream = present_streams[swapchain];
    if (stream.application_output != output) {
      stream.RetireDx12GuideFrontend();
      stream.standalone_sr_activity.clear();
      ForgetStandaloneCameraSource(stream.standalone_camera_source);
      stream.standalone_camera_source = {};
      stream.standalone_camera_token = 0;
      stream.standalone_camera_frames = {};
      stream.standalone_depth_sources = {};
      stream.standalone_camera_samples_sequence = 0;
      stream.standalone_camera_samples_epoch = 0;
      stream.dx11_ordered_sr_primary = {};
      if (std::exchange(stream.temporal_fg_variable, false)) {
        output_framerate::PublishIndependentVariable(stream.application_output, 0);
      }
      stream.application_output = output;
      stream.application_sequence = 0;
      stream.application_time_ns = 0;
      stream.application_interval_ms = 0.f;
      stream.temporal_source.Reset();
      stream.temporal_fg_status.reset();
      stream.temporal_fg_status_ns = 0;
      ++stream.temporal_fg_pacing_reset;
      stream.temporal_fg_ui = {};
      stream.temporal_fg_cadence = {};
      stream.temporal_external_input_ns = 0;
      stream.temporal_external_input_owner = {};
      stream.temporal_external_fg_motion = {};
      stream.temporal_xefg_ui.reset();
      stream.temporal_xefg_tensor_logged = false;
      stream.temporal_xefg_streamline_logged = false;
      stream.temporal_vfg_status.reset();
      stream.temporal_ffx_pacing.reset();
      stream.temporal_fsr_output_limit.reset();
      stream.temporal_registered_frontend = 0;
      stream.temporal_registered_window = nullptr;
    }
    // The host excludes DXGI TEST and retries for an already prepared
    // DO_NOT_WAIT attempt. The downstream physical FG swaps never reenter it.
    ++stream.application_sequence;
    stream.external_source_frame = {};
    if (provider_consumer && provider_backbuffer != 0) {
      stream.external_source_frame = {.application_output = output,
          .application_registration = provider_application_registration,
          .backbuffer = provider_backbuffer, .application_sequence = stream.application_sequence,
          .sdk = provider_feed, .sdk_output = provider.output, .queue = provider.queue};
    }
    const int64_t previous_application = stream.application_time_ns;
    stream.standalone_source_begin_ns = previous_application;
    stream.application_time_ns = now;
    if (previous_application != 0 && now > previous_application) {
      stream.application_interval_ms = static_cast<float>(now - previous_application) / 1'000'000.f;
    }
    namespace panel = ui::independent_fg_panel;

    const bool external_native = output_framerate::NativeMode(output).value_or(0) != 0;
    const bool foreign = OtherFgOwnsTemporalOutput(output);
    auto& actual = stream.temporal_fg_ui;
    actual.current_output = true;
    const auto external_xefg = (provider.Identity()
        ? fg::xefg::ReadExternalOwner(provider.output, provider) : fg::xefg::ReadExternalOwner(output));
    const bool provider_active = external_xefg != fg::xefg::ObservedOwner::NONE;
    actual.owner = (external_xefg == fg::xefg::ObservedOwner::OPTI ? panel::Owner::OPTI_XEFG
        : provider_active ? panel::Owner::EXTERNAL_XEFG
        : shared_dlss_mfg ? panel::Owner::NEXUS_DLSS_MFG
        : foreign ? (external_native ? panel::Owner::GAME : panel::Owner::UNKNOWN)
        : own_window ? (installed_engine == kDlssMfgEngine ? panel::Owner::NEXUS_DLSS_MFG
            : vfg_window ? panel::Owner::NEXUS_VFG
            : installed_engine == 1 ? panel::Owner::NEXUS_XEFG
            : installed_engine == 0 ? panel::Owner::NEXUS_FSR : panel::Owner::NEXUS_UNKNOWN)
        : panel::Owner::NONE);
    bool known_disabled_at_start = false;
    {
      std::shared_lock config(independent_fg_saved.mutex);
      known_disabled_at_start = independent_fg_saved.values.enabled.adopted == 0u;
    }
    using Startup = temporal_dxgi::StartupOutcome;
    actual.availability = panel::Availability::UNKNOWN;
    actual.attach_requires_restart = false;
    if (own_window || shared_dlss_mfg || foreign || provider_active) {
      actual.availability = panel::Availability::ATTACHED;
    } else if (startup.outcome == Startup::MISSING_COMPONENTS || companion == CompanionStatus::MISSING_OR_INCOMPATIBLE) {
      actual.availability = panel::Availability::MISSING_COMPONENTS;
    } else if (startup.outcome == Startup::FAILED || companion == CompanionStatus::LOAD_FAILED) {
      actual.availability = panel::Availability::FAILED;
    } else if (startup.outcome == Startup::UNSUPPORTED) {
      actual.availability = panel::Availability::UNSUPPORTED;
    } else if (startup.outcome == Startup::NOT_REQUESTED
               || (startup.outcome == Startup::UNKNOWN && known_disabled_at_start && companion == CompanionStatus::READY)) {
      actual.availability = panel::Availability::NOT_ATTACHED;
      actual.attach_requires_restart = true;
    }
    actual.installed_engine = (shared_dlss_mfg ? std::optional(panel::Engine::NVIDIA_DLSS_MFG)
        : installed_engine <= kDlssMfgEngine ? std::optional(static_cast<panel::Engine>(installed_engine)) : std::nullopt);
    actual.dlss = installed_engine == kDlssMfgEngine
        ? std::optional(dlss_mfg_startup.load(std::memory_order_acquire)) : std::nullopt;
    actual.external_input_registered = static_cast<bool>(provider_feed);
    if (!provider_consumer || stream.temporal_external_input_owner != provider_feed) {
      stream.temporal_external_input_ns = 0;
      stream.temporal_external_input_owner = {};
      stream.temporal_external_fg_motion = {};
    }
    actual.external_input_submitted = stream.temporal_external_input_ns != 0
        && now >= stream.temporal_external_input_ns && now - stream.temporal_external_input_ns < 750'000'000;
    if (!own_window) {
      actual.enabled.reset();
      if (!foreign && !requested && actual.attach_requires_restart) actual.enabled = false;
      if (shared_dlss_mfg) {
        const auto applied = fg::native_options::ReadGameMfgAppliedOptions(output);
        const auto accepted = (applied ? std::optional(applied->multiplier) : std::nullopt);
        const auto schedule = output_framerate::Read(output, now);
        const bool native_xefg = dlss_mfg_startup.load(std::memory_order_acquire).model == 1;
        actual.dlss_game_streamline = true;
        actual.dlss_game_multiplier_live = !native_xefg
            || native_game_xefg::capacity.load(std::memory_order_acquire) == native_game_xefg::kLiveCapacity;
        actual.dlss_game_multiplier_accepted = accepted;
        actual.dlss_game_multiplier_refused = (applied ? applied->refused_multiplier
                                                       : fg::native_options::GameMfgRejectedMultiplier(output));
        actual.enabled = (accepted ? std::optional(*accepted > 1) : std::nullopt);
        actual.generation_scheduled = accepted && *accepted > 1 && schedule.declared_multiplier >= 2;
        actual.generated_submitted = accepted && *accepted > 1 && schedule.source == output_framerate::Source::NATIVE_STATE
            && schedule.observed_multiplier >= 2.;
        actual.generated_displayed = false;
        actual.consumed_input = (actual.generation_scheduled || actual.generated_submitted
            ? std::optional(fg::input::Source::DLSS_G) : std::nullopt);
        if (native_xefg) {
          const bool direct = native_game_xefg::recorded_output == output && native_game_xefg::recorded_ns != 0
              && now >= native_game_xefg::recorded_ns && now - native_game_xefg::recorded_ns < 750'000'000;
          actual.dlss.reset();
          if (direct) {
            actual.dlss = panel::DlssMfgChoice{.model = 1, .multiplier = native_game_xefg::recorded_multiplier};
          }
        } else {
          actual.dlss.reset();
          // The game's existing GetState and matching NGX Evaluate identify
          // the active count. A driver override can differ from SetOptions.
          if (actual.generated_submitted && schedule.declared_multiplier > 1
              && std::abs(schedule.observed_multiplier - schedule.declared_multiplier) < 0.1) {
            actual.dlss = panel::DlssMfgChoice{.model = 0, .multiplier = schedule.declared_multiplier};
          }
        }
      }
    }
    const auto registered_frontend = (own_window ? reinterpret_cast<uintptr_t>(frontend) : 0);
    if (registered_frontend != stream.temporal_registered_frontend || !requested || foreign) {
      if (api == reshade::api::device_api::d3d11) stream.standalone_sr_activity.clear();
      stream.temporal_fsr_output_limit.reset();
      if (stream.temporal_xefg_ui) stream.temporal_xefg_ui->output_limit.reset();
      if (stream.temporal_xefg_ui && stream.temporal_xefg_ui->pacing_owner != temporal_backend::PacingOwner::UNCONFIRMED) {
        stream.temporal_xefg_ui->pacing_owner = temporal_backend::PacingOwner::UNCONFIRMED;
        ++stream.temporal_fg_pacing_reset;
      }
    }
    stream.temporal_registered_frontend = registered_frontend;
    stream.temporal_registered_window = own_window ? static_cast<HWND>(swapchain->get_hwnd()) : nullptr;
    stream.temporal_fg_owner = requested && own_window && !foreign;
    if (!stream.temporal_fg_owner && std::exchange(stream.temporal_fg_variable, false)) {
      output_framerate::PublishIndependentVariable(stream.application_output, 0);
    }
    stream.temporal_provider_consumer = provider_consumer;
    stream.temporal_frontend = (stream.temporal_fg_owner ? reinterpret_cast<uintptr_t>(frontend) : 0);
    stream.temporal_video_input = video_output ? temporal_backend::VideoExtent{width, height} : temporal_backend::VideoExtent{};
    stream.temporal_vfg_source = {};
    if ((!vfg_window || !stream.temporal_fg_owner) && stream.temporal_vfg_status.has_value()) {
      stream.temporal_vfg_status.reset();
      stream.temporal_vfg_pacing = {};
      actual.vfg_applied_multiplier.reset();
      actual.vfg_loaded_model.reset();
      actual.vfg_dynamic.reset();
      if (std::exchange(stream.temporal_fg_variable, false)) {
        output_framerate::PublishIndependentVariable(stream.application_output, 0);
      }
      actual.generated_submitted = false;
      ++stream.temporal_fg_pacing_reset;
    }
    auto& guide_frontend = stream.standalone_dx12_guide_frontend;
    const bool guide_owner = stream.temporal_fg_owner && dx12_guide_queue != nullptr;
    if (guide_frontend != nullptr && (!guide_owner || guide_frontend->frontend != stream.temporal_frontend
        || guide_frontend->generation != application_identity.buffer_generation
        || stream.standalone_dx12_queue != dx12_guide_queue)) {
      stream.RetireDx12GuideFrontend();
    }
    stream.standalone_dx12_queue.Reset();
    stream.standalone_dx12_buffer_generation = 0;
    if (guide_owner) {
      stream.standalone_dx12_queue = std::move(dx12_guide_queue);
      stream.standalone_dx12_buffer_generation = application_identity.buffer_generation;
      if (guide_frontend == nullptr) {
        guide_frontend = std::make_shared<native_guide_queue::GuideFrontend>(
            stream.temporal_frontend, stream.standalone_dx12_buffer_generation);
      }
    }
    if (!stream.temporal_fg_owner && stream.standalone_camera_token != 0) {
      ForgetStandaloneCameraSource(stream.standalone_camera_source);
      stream.standalone_camera_source = {};
      stream.standalone_camera_token = 0;
      stream.standalone_camera_frames = {};
      stream.standalone_depth_sources = {};
      stream.standalone_camera_samples_sequence = 0;
    }
    stream.temporal_media_ticket = {};
    stream.temporal_delivery.edited = false;
    stream.temporal_delivery.nr_workload = 0;
    stream.temporal_delivery.nr_used_estimated_guides = false;
    stream.temporal_source_pending = false;
    stream.standalone_submission.CancelStaged();
    stream.standalone_source = {};
    stream.temporal_game_reset = false;
    stream.standalone_camera.reset();
    // No estimator/consumer is available, but this same normal DXGI window
    // still carries its startup and external-owner status into the UI.
    if (module == nullptr) {
      return;
    }
    if (!source_size) {
      stream.temporal_source.Reset();
      stream.temporal_source_new = false;
      return;
    }
    auto& body_delivery = stream.temporal_body_delivery;
    if (body_delivery.guides.body_readback != nullptr && body_delivery.fence != nullptr) {
      const auto completed = body_delivery.fence->GetCompletedValue();
      if (completed == UINT64_MAX) {
        body_delivery.guides = {};
      } else if (completed >= body_delivery.value) {
        const auto source = body_delivery.guides.media_body;
        temporal_media::BodyEvidence evidence{
            .valid_mask = UINT64_MAX, .observed_ns = source.observed_ns, .sample = source.sample};
        const D3D12_RANGE read{0, sizeof(evidence.luminance)};
        const D3D12_RANGE unchanged{0, 0};
        void* values = nullptr;
        auto* readback = body_delivery.guides.body_readback;
        if (SUCCEEDED(readback->Map(0, &read, &values))) {
          std::copy_n(static_cast<const float*>(values), evidence.luminance.size(), evidence.luminance.begin());
          readback->Unmap(0, &unchanged);
          temporal_media::registry.ObserveBody({source.resource, 0}, evidence);
        }
        body_delivery.guides = {};
      }
    }
    const bool nr_present = enabled.load(std::memory_order_relaxed)
                            && hook_point.load(std::memory_order_relaxed) == kHookPresent;
    const bool dlaa_consumer = EffectiveNativeDlaaEnabled();
    if (!dlaa_consumer && stream.dlaa.output != nullptr) stream.dlaa.Retire();
    if (!stream.temporal_fg_owner && !stream.temporal_provider_consumer && !dlaa_consumer && !video_guides) {
      stream.standalone_submission.RetireCompleted(&stream.standalone_guides);
    }
    if (!stream.temporal_fg_owner && !stream.temporal_provider_consumer && !nr_present && !dlaa_consumer) {
      stream.temporal_source.Reset();
      stream.temporal_source_new = false;
      stream.temporal.reset();
      stream.temporal_delivery = {};
      stream.temporal_media_route.reset();
      stream.temporal_body_submission.RetireCompleted(&stream.temporal_body_delivery);
      return;
    }
    const temporal_guides::Frame application{.output = output,
                                             .source = {.kind = present_frame_policy::SourceKind::APPLICATION,
                                                        .source = output.swapchain,
                                                        .generation = output.generation,
                                                        .sequence = stream.application_sequence,
                                                        .output_epoch = output.generation},
                                             .time = {.ticks = now},
                                             .region = {.width = source_size->width, .height = source_size->height},
                                             .encoding = (space == reshade::api::color_space::hdr10_pq ? temporal_guides::Encoding::PQ
                                                          : space == reshade::api::color_space::scrgb  ? temporal_guides::Encoding::SCRGB
                                                                                                       : temporal_guides::Encoding::SDR)};
    const temporal_media::Resource media_resource{color.handle, 0};
    stream.temporal_media_due = {};
    stream.temporal_media_source = temporal_media::registry.Resolve(media_resource, application);
    if (vfg_window && stream.temporal_fg_owner) {
      stream.temporal_vfg_source = {
          .frontend = reinterpret_cast<uintptr_t>(frontend),
          .application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
              reinterpret_cast<IUnknown*>(color.handle))),
          .buffer_generation = application_identity.buffer_generation,
          .application_attempt = application_identity.application_attempt,
          .source_epoch = application_identity.buffer_generation,
          .source_sequence = stream.application_sequence};
    }
    if (!stream.temporal_media_source.associated) {
      stream.temporal_media_route.reset();
      if (const auto media = temporal_media::registry.Inspect(media_resource);
          media && !media->metadata.public_pts && !media->body_evidence) {
        stream.temporal_source_new = false;
        stream.temporal_source_pending = true;
        ForgetStandaloneCameraSource(stream.standalone_camera_source);
        stream.standalone_camera_source = {};
        stream.standalone_camera_token = 0;
        stream.standalone_camera_frames = {};
        stream.standalone_depth_sources = {};
        if (TemporalGuideEstimationEnabled() && api == reshade::api::device_api::d3d12
            && ((stream.temporal_fg_owner && !vfg_window) || stream.temporal_provider_consumer || dlaa_consumer
                || (nr_present && present_guides.load(std::memory_order_relaxed) == kPresentGuidesOptional))
            && body_delivery.guides.body_readback == nullptr) {
          auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
          renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
          const auto color_space = (space == reshade::api::color_space::hdr10_pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                                    : space == reshade::api::color_space::scrgb  ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
          const InjectedCommandScope injected;
          // This backbuffer got the identified media body in native queue
          // order. Sample before NR and effects; do not advance flow while
          // the body fingerprint is in flight.
          stream.temporal_body_submission.Submit(native_queue, {.color = reinterpret_cast<ID3D12Resource*>(color.handle), .color_space = color_space, .visible_x = media->visible.x, .visible_y = media->visible.y, .visible_width = media->visible.width, .visible_height = media->visible.height, .media_body = {.resource = color.handle, .sample = media->metadata.sample, .observed_ns = now}},
                                                 {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &body_delivery);
        }
        return;
      }
    }
    if (stream.temporal_media_source.associated) {
      LARGE_INTEGER counter{}, frequency{};
      if (QueryPerformanceCounter(&counter) && QueryPerformanceFrequency(&frequency)) {
        stream.temporal_media_due = stream.temporal_media_timing.Map(
            stream.temporal_media_source, counter.QuadPart, frequency.QuadPart);
      }
    } else {
      stream.temporal_media_timing = {};
    }
    const auto observed = stream.temporal_source.Observe(stream.temporal_media_source.frame);
    stream.temporal_source_new = observed == temporal_guides::Observation::NEW_FRAME;
    if (stream.temporal_source_new && !stream.temporal_source.pair.continuous) {
      ++stream.temporal_epoch;
      stream.dx11_ordered_sr_primary = {};
    }
    if (api == reshade::api::device_api::d3d11) {
      const bool nr_guides = nr_present && present_guides.load(std::memory_order_relaxed) == kPresentGuidesOptional;
      const auto& guide_context = (nr_present && stream.temporal_delivery.context != nullptr
                                       ? stream.temporal_delivery.context : stream.standalone_guides.context);
      stream.temporal_media_ticket = temporal_media::early_dx11::Observe(
          stream.temporal_media_source, stream.temporal_source.pair, stream.temporal_source_new,
          space == reshade::api::color_space::srgb && (nr_guides || stream.temporal_fg_owner),
          guide_context, &stream.temporal_media_route);
    }
    const auto sequence = stream.temporal_source.pair.current.source.sequence;
    if (((stream.temporal_fg_owner && !vfg_window) || dlaa_consumer || video_guides)
        && stream.temporal_source_new && !stream.temporal_media_source.associated) {
      const auto owner = ordinary_present_attempts.find(swapchain);
      const bool complete = (api == reshade::api::device_api::d3d11
          ? full_dx11_pre_effects_event
          : owner != ordinary_present_attempts.end() && owner->second.pre_effects_full_color);
      stream.standalone_source = {
          .frontend = reinterpret_cast<uintptr_t>(frontend),
          .application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
              reinterpret_cast<IUnknown*>(color.handle))),
          .buffer_generation = application_identity.buffer_generation,
          .application_attempt = application_identity.application_attempt,
          .source_epoch = stream.temporal_epoch, .source_sequence = sequence, .complete_scene = complete};
    }
    namespace camera_source = temporal_backend::standalone_camera_source;
    const auto camera_queue = camera_source::SourceIdentity(queue);
    if (stream.temporal_fg_owner && !vfg_window && (installed_engine == 1 || installed_engine == kDlssMfgEngine)
        && stream.temporal_source_new && !stream.temporal_media_source.associated) {
      std::shared_ptr<StandaloneCameraQueueOrder> camera_order;
      std::unique_lock<std::mutex> camera_submission;
      std::unique_lock<std::shared_mutex> camera_registration;
      bool camera_queue_ready = true;
      if (api == reshade::api::device_api::d3d12) {
        auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
        renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
        camera_queue_ready = camera_hooks_ready;
        if (camera_queue_ready) {
          camera_order = standalone_camera_queue_order.load(std::memory_order_acquire);
          if (camera_order == nullptr || camera_order->queue != native_queue) {
            auto& pending = PendingQueueExecute::ForQueue(native_queue);
            camera_registration = std::unique_lock(pending.mutex);
            auto* execute = pending.first;
            while (execute != nullptr && execute->queue != native_queue) execute = execute->next;
            camera_queue_ready = execute == nullptr;
            if (camera_queue_ready) {
              camera_order = std::make_shared<StandaloneCameraQueueOrder>(native_queue);
              standalone_camera_queue_order.store(camera_order, std::memory_order_release);
            }
          }
        }
        if (camera_queue_ready) {
          camera_submission = std::unique_lock(camera_order->submit_mutex, std::try_to_lock);
          if (camera_submission.owns_lock()) {
            auto* immediate = queue->get_immediate_command_list();
            auto* native = immediate == nullptr ? nullptr : reinterpret_cast<ID3D12GraphicsCommandList*>(immediate->get_native());
            renodx::utils::directx::NativeFromReShadeProxy(&native);
            camera_order->host_immediate_commands = native;
          }
        }
        if (!camera_submission.owns_lock()) {
          ForgetStandaloneCameraSource(camera_queue);
          stream.standalone_camera_token = 0;
          stream.standalone_camera_frames = {};
          stream.standalone_camera.reset();
        }
      }
      if (stream.standalone_camera_source != camera_queue) {
        ForgetStandaloneCameraSource(stream.standalone_camera_source);
        stream.standalone_camera_frames = {};
        stream.standalone_camera_token = 0;
        stream.standalone_camera_source = camera_queue;
      }
      const auto& region = stream.temporal_source.pair.current.region;
      const bool camera_turn = camera_queue_ready
          && (api != reshade::api::device_api::d3d12 || camera_submission.owns_lock());
      const auto observed_views = camera_source::observer.ObservedViews(camera_queue, stream.standalone_camera_token);
      bool native_jitter_known = false;
      uintptr_t native_depth_source = 0;
      if (camera_turn && stream.standalone_camera_token != 0 && stream.standalone_source.complete_scene) {
        auto* native_guides = SelectStandaloneNativeGuides(stream, reinterpret_cast<IUnknown*>(color.handle),
            renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(queue->get_native())),
            api == reshade::api::device_api::d3d11);
        std::optional<std::array<float, 2>> jitter;
        if (native_guides != nullptr && native_guides->contract.has_jitter
            && native_guides->contract.input_width != 0 && native_guides->contract.input_height != 0) {
          jitter = std::array{2.f * native_guides->contract.jitter_x / native_guides->contract.input_width,
                             -2.f * native_guides->contract.jitter_y / native_guides->contract.input_height};
        }
        native_jitter_known = jitter && std::ranges::all_of(*jitter, [](float value) { return std::isfinite(value); });
        if (native_guides != nullptr && (!native_guides->dx11_ordered_sr_output || native_guides->dx11_ordered_depth)) {
          native_depth_source = native_guides->native_depth_source;
        }
        camera_source::FrameTarget target{.source = camera_queue, .frame = {stream.temporal_epoch, sequence},
             .viewport = {static_cast<float>(region.x), static_cast<float>(region.y),
                          static_cast<float>(region.width), static_cast<float>(region.height), 0.f, 1.f},
             .jitter_ndc = jitter};
        bool matching_native_view = true;
        if (native_guides != nullptr && native_depth_source != 0) {
          const auto& contract = native_guides->contract;
          target.viewport = {static_cast<float>(contract.depth_x), static_cast<float>(contract.depth_y),
                             static_cast<float>(contract.input_width), static_cast<float>(contract.input_height), 0.f, 1.f};
          const camera_source::Surface* surface = nullptr;
          for (const auto& candidate : observed_views) {
            if (candidate.viewport != target.viewport
                || StandaloneDepthIdentity(candidate.depth_resource) != native_depth_source) continue;
            if (surface != nullptr && *surface != candidate) { surface = nullptr; break; }
            surface = &candidate;
          }
          if (surface != nullptr) {
            target.depth_resource = surface->depth_resource;
            target.depth_view = surface->depth_view;
          } else {
            // A different DSV with the same dimensions cannot inherit this
            // SR call's jitter or native-depth convention.
            matching_native_view = false;
          }
        }
        const auto view = matching_native_view ? camera_source::observer.SealFrame(stream.standalone_camera_token, target)
                                               : std::optional<camera_source::FrameView>{};
        stream.standalone_camera_frames[sequence % stream.standalone_camera_frames.size()] = view;
        if (view) stream.standalone_camera = camera_source::observer.FreezeSnapshot(*view);
      }
      if (camera_turn) {
        bool observe_matrices = true;
        const void* device11_identity = nullptr;
        if (api == reshade::api::device_api::d3d11) {
          device11_identity = renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(camera_queue.device));
          if (CanEstimateStandaloneFrame(stream, device11_identity, true)) {
            // Keep depth identity and buffer versions available if a native
            // source appears before the next Present. A live feature can need
            // CPU matrices on its next draw even when this frame used estimates.
            observe_matrices = std::ranges::any_of(create_contracts, [device11_identity](const auto& entry) {
              const auto& contract = entry.second;
              return contract.source_device11_identity.Get() == device11_identity
                     && contract.source_type_confirmed && contract.source_generation != 0;
            });
          }
        }
        stream.standalone_camera_token = camera_source::observer.Activate(
            camera_queue, observe_matrices, reinterpret_cast<uintptr_t>(device11_identity));
        if (api == reshade::api::device_api::d3d12) {
          camera_source::RegisterPrivateImmediateList(queue, queue->get_immediate_command_list());
        }
      }
      if (sequence % 120 == 1) {
        const auto status = camera_source::observer.Diagnostics(camera_queue);
        const auto events = camera_source::ReadDx11CpuEventCounts();
        std::ostringstream message;
        message << "Independent XeFG CPU camera source: epoch=" << stream.temporal_epoch << " sequence=" << sequence
                << " status=" << static_cast<unsigned>(status.status) << " legal_updates=" << status.legal_updates
                << " mapped_invalidations=" << status.mapped_invalidations << " views=" << status.matching_views
                << " bound_draw_states=" << status.bound_draw_states << " validated=" << status.validated
                << " observed_views=" << observed_views.size();
        for (size_t index = 0; index < std::min<size_t>(observed_views.size(), 4); ++index) {
          message << " viewport" << index << '=' << observed_views[index].viewport.width << 'x' << observed_views[index].viewport.height
                  << " depth_resource" << index << '=' << observed_views[index].depth_resource
                  << " depth_identity" << index << '=' << StandaloneDepthIdentity(observed_views[index].depth_resource)
                  << " depth_view" << index << '=' << observed_views[index].depth_view;
        }
        message << " native_jitter_known=" << native_jitter_known << " native_depth_source=" << native_depth_source;
        message << " d11_initial_total=" << events.initial_data << " d11_update_total=" << events.immediate_updates_seen
                << " d11_deferred_update_total=" << events.deferred_updates_recorded << " d11_map_total=" << events.write_maps_seen;
        message << " status_epoch=" << status.frame.epoch << " status_sequence=" << status.frame.sequence
                << " draw_high_water=" << status.draw_state_high_water << " draw_budget_hits=" << status.draw_budget_hits
                << " d11_unproven_secondary=" << status.d11_unproven_secondary_executes
                << " replayed_list_budget_hits=" << status.replayed_list_budget_hits
                << " summary_surfaces=" << status.summary_surfaces << " summary_candidates=" << status.summary_candidates
                << " summary_budget_hits=" << status.summary_budget_hits << " deferred_candidates=" << status.deferred_candidates;
        const auto& provenance = status.provenance;
        message << " bindings_unproven=" << provenance.bindings_unproven
                << " first_unproven_draw=" << provenance.first_unproven_draw
                << " cpu_bound_ranges=" << provenance.bound_ranges << " cpu_byte_ranges=" << provenance.cpu_byte_ranges
                << " cpu_never_legal_ranges=" << provenance.never_legal_ranges
                << " cpu_map_invalidated_ranges=" << provenance.map_invalidated_ranges
                << " cpu_overwritten_ranges=" << provenance.overwritten_ranges << " cpu_unknown_ranges=" << provenance.unknown_ranges
                << " matrix_scan_windows=" << provenance.scanned_windows << " matrix_known64_windows=" << provenance.known64_windows
                << " matrix_finite_windows=" << provenance.finite_windows << " matrix_discovery_draws=" << provenance.discovery_draws
                << " matrix_max_v_fields=" << provenance.max_active_v_fields << " matrix_max_p_fields=" << provenance.max_active_p_fields
                << " matrix_v_only_draws=" << provenance.view_only_draws << " matrix_p_only_draws=" << provenance.projection_only_draws
                << " matrix_vp_draws=" << provenance.view_projection_draws;
        Log(reshade::log::level::info, message.str());
      }
    } else if (stream.standalone_camera_token != 0) {
      ForgetStandaloneCameraSource(stream.standalone_camera_source);
      stream.standalone_camera_source = {};
      stream.standalone_camera_token = 0;
      stream.standalone_camera_frames = {};
    }
    const bool fg_guides = stream.temporal_fg_owner && !vfg_window;
    capture_pre_effects = (fg_guides || video_guides) && stream.temporal_source_new
                          && api == reshade::api::device_api::d3d11
                          && !stream.temporal_delivery.HasGuides(stream.temporal_epoch, sequence);
    if (capture_pre_effects && full_dx11_pre_effects_event && !stream.temporal_source_pending
        && !stream.temporal_media_source.associated && !EffectiveNativeDlaaEnabled()
        && !stream.standalone_guides.HasGuides(stream.temporal_epoch, sequence)) {
      const auto* device = renodx::utils::directx::NativeIdentity(
          reinterpret_cast<IUnknown*>(queue->get_device()->get_native()));
      bool share_with_nr = false;
      if (nr_present && !video_guides && dx11_pre_effects != nullptr && bridge.queue != nullptr
          && present_guides.load(std::memory_order_relaxed) == kPresentGuidesOptional
          && bridge_state.load(std::memory_order_acquire) == BridgeState::kUp) {
        // A neutral estimate cannot take priority over native guides.
        share_with_nr = device != nullptr && std::ranges::none_of(present_guide_sets, [device](const auto& guides) {
          return guides.d3d11 && (!guides.dx11_ordered_sr_output || !guides.standalone_only) && guides.device_identity == device
                 && (guides.motion11 != nullptr || guides.depth11 != nullptr);
        });
      }
      const auto application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
          reinterpret_cast<IUnknown*>(color.handle)));
      const bool xefg = fg_guides && stream.temporal_frontend == standalone_xefg_frontend.load(std::memory_order_acquire);
      const auto* native_guides = (nr_present && bridge.context_native != nullptr
          ? SelectStandaloneNativeGuides(stream, reinterpret_cast<IUnknown*>(color.handle),
               renodx::utils::directx::NativeIdentity(bridge.context_native), true, !fg_guides) : nullptr);
      const bool video_reader = video_guides && (fg_guides || (TemporalGuideEstimationEnabled()
          && video::GuideMode() == kPresentGuidesOptional) || (native_guides && native_guides->motion11 != nullptr));
      const auto partial_capture = native_guides != nullptr && fg_guides && !video_guides
          && dx11_pre_effects != nullptr && TemporalGuideEstimationEnabled()
          ? SharedPartialDx11Capture(native_guides, space) : 0;
      const bool ordered_native = native_guides != nullptr && native_guides->dx11_ordered_sr_output;
      share_with_nr = !ordered_native && (share_with_nr || partial_capture != 0);
      if (application_color != 0
          && (!nr_present || video_reader || share_with_nr || ordered_native
              || (xefg && CanEstimateStandaloneFrame(stream, device, true)))) {
        early_xefg = {.logical = swapchain, .output = output, .application_color = application_color,
                      .epoch = stream.temporal_epoch, .sequence = sequence, .share_with_nr = share_with_nr,
                      .partial_capture = partial_capture};
      }
    }
    if (video_guides && !fg_guides) capture_pre_effects = early_xefg.logical != nullptr;
    if (capture_pre_effects && dx11_pre_effects != nullptr && nr_present && !video_guides) {
      *dx11_pre_effects = {.module = module, .frontend = frontend,
                           .generation = stream.temporal_epoch, .sequence = sequence};
      capture_pre_effects = early_xefg.logical != nullptr;
    }
  }
  if (capture_pre_effects) {
    std::shared_lock module_lock(temporal_backend::client::modules.mutex);
    const auto module = temporal_backend::client::modules.current;
    module_lock.unlock();
    if (module != nullptr && module->capture_pre_effects11 != nullptr) {
      const InjectedCommandScope injected;
      if (early_xefg.logical != nullptr && module->capture_pre_effects_with_reader11 != nullptr) {
        module->capture_pre_effects_with_reader11(frontend, &SubmitPreEffectsXeFGDx11, &early_xefg);
      } else {
        module->capture_pre_effects11(frontend);
      }
    }
  }
}

inline void OnHostGuiOverlay(reshade::api::effect_runtime* runtime) {
  if (runtime == nullptr || !temporal_callbacks_active.load(std::memory_order_acquire)
      || shutting_down.load(std::memory_order_acquire) || independent_fg_enabled.load(std::memory_order_relaxed) == 0
      || runtime->get_device() == nullptr) return;
  auto* frontend = reinterpret_cast<IDXGISwapChain4*>(runtime->get_native());
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  if (module == nullptr) return;
  const auto api = runtime->get_device()->get_api();
  if (api == reshade::api::device_api::d3d12) {
    if (module->owns_frontend12 == nullptr || !module->owns_frontend12(frontend)
        || module->observe_host_gui12 == nullptr || module->publish_host_gui12 == nullptr || !fg::PinRuntimeCallback()) return;
    uint32_t engine = UINT32_MAX;
    UINT size = sizeof(engine);
    if (FAILED(frontend->GetPrivateData(kIndependentFrontendEngine, &size, &engine))
        || size != sizeof(engine) || !IndependentFgEnabledForEngine(engine)) return;
    DXGI_SWAP_CHAIN_DESC1 description{};
    if (SUCCEEDED(frontend->GetDesc1(&description))
        && (description.Format == DXGI_FORMAT_R10G10B10A2_UNORM || description.Format == DXGI_FORMAT_R8G8B8A8_UNORM
            || description.Format == DXGI_FORMAT_B8G8R8A8_UNORM)) {
      auto* queue = runtime->get_command_queue();
      auto* list = (queue != nullptr ? queue->get_immediate_command_list() : nullptr);
      if (list != nullptr) {
        auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
        renodx::utils::directx::NativeFromReShadeProxy(&native);
        ObserveStandaloneHostCommands(queue, list);
        GuardHook([&] { InstallCommandListStateHooks(native); });
      }
    }
    host_gui_dx12::Overlay(runtime,
        {.observe = +[](const host_gui_dx12::Draw& draw, void* context) noexcept -> uint64_t {
           auto* owner = static_cast<temporal_backend::client::Module*>(context);
           const temporal_backend::HostGuiDrawDx12 source{.frontend = draw.frontend, .queue = draw.queue,
               .complete_base = draw.complete_base, .buffer_index = draw.buffer_index};
           return owner->observe_host_gui12(&source);
         },
         .publish = +[](uint64_t observation, const host_gui_dx12::Frame& frame, void* context) noexcept {
           auto* owner = static_cast<temporal_backend::client::Module*>(context);
           uint32_t engine = UINT32_MAX;
           UINT size = sizeof(engine);
           const bool high_precision = SUCCEEDED(frame.draw.frontend->GetPrivateData(kIndependentFrontendEngine, &size, &engine))
                                       && size == sizeof(engine) && engine == 0;
           const temporal_backend::HostGuiFrameDx12 source{
               .draw = {.frontend = frame.draw.frontend, .queue = frame.draw.queue,
                        .complete_base = frame.draw.complete_base, .buffer_index = frame.draw.buffer_index},
               .clean_fx = frame.clean_fx, .layer = high_precision ? frame.working_layer : frame.layer,
               .producer_fence = frame.producer_fence,
               .reader_fence = frame.reader_fence, .value = frame.value};
           return owner->publish_host_gui12(observation, &source);
         }, .context = module.get(), .lifetime = module}, queue_tracking_active.load(std::memory_order_acquire));
    return;
  }
  if (api != reshade::api::device_api::d3d11
      || module->owns_frontend11 == nullptr || !module->owns_frontend11(frontend)) return;
  uint32_t installed_engine = UINT32_MAX;
  UINT size = sizeof(installed_engine);
  if (FAILED(frontend->GetPrivateData(kIndependentFrontendEngine, &size, &installed_engine))
      || size != sizeof(installed_engine) || installed_engine > kDlssMfgEngine
      || !IndependentFgEnabledForEngine(installed_engine)) return;
  auto color_space = reshade::api::color_space::unknown;
  {
    RuntimeTryLock lock(runtime_mutex);
    if (lock.owns_lock()) {
      const auto entry = std::ranges::find_if(present_streams, [&](const auto& candidate) {
        const auto& stream = candidate.second;
        return stream.temporal_fg_owner && stream.temporal_frontend == reinterpret_cast<uintptr_t>(frontend)
               && !stream.temporal_media_source.associated;
      });
      if (entry == present_streams.end()) return;
      const auto encoding = entry->second.temporal_source.pair.current.encoding;
      color_space = (encoding == temporal_guides::Encoding::PQ ? reshade::api::color_space::hdr10_pq
                     : encoding == temporal_guides::Encoding::SCRGB ? reshade::api::color_space::scrgb
                                                                     : reshade::api::color_space::srgb);
    } else if (module->observe_host_gui11 == nullptr) {
      return;
    }
  }
  auto* device = reinterpret_cast<ID3D11Device*>(runtime->get_device()->get_native());
  renodx::utils::directx::NativeFromReShadeProxy(&device);
  if (!fg::PinRuntimeCallback()) return;
  GuardHook([&] {
    host_gui_dx11::Overlay(runtime, frontend, module, device, reshade::internal::get_reshade_module_handle(), color_space,
                          {.data = __fg_host_gui_vertex.data(), .size = __fg_host_gui_vertex.size()},
                          {.data = __fg_host_gui_pixel.data(), .size = __fg_host_gui_pixel.size()});
  });
}

enum class StandaloneSourceTurn : uint8_t { NORMAL, BEFORE_NR, EARLY_GUIDES };

// The frame-generation protocol owns the guide pair. Produce the common
// normalized M/D once on the application's queue, before Present NR reads it.
inline void SubmitGameFgGuides(PresentStream& stream, ID3D12CommandQueue* queue, temporal_backend::FrameDx12 frame) {
  using namespace native_fg_input;
  const auto lease = fg::input::route.Current();
  if (!lease || lease.frontend != stream.temporal_frontend || !stream.temporal_fg_owner) return;
  const auto previous = std::exchange(stream.native_input, {});
  auto packet = batch.Take(lease, stream.standalone_source.application_color);
  if (!packet || !stream.standalone_source.complete_scene || stream.temporal_media_source.associated) return;
  const auto& params = *packet->parameters;
  const auto& motion = packet->motion;
  const auto& depth = packet->depth;
  if (motion.identity == depth.identity || !std::isfinite(params.scale_x) || !std::isfinite(params.scale_y)
      || params.scale_x == 0 || params.scale_y == 0 || params.scale_x == sl::INVALID_FLOAT || params.scale_y == sl::INVALID_FLOAT
      || !std::isfinite(params.jitter_x) || !std::isfinite(params.jitter_y)
      || std::abs(params.jitter_x) > .5f || std::abs(params.jitter_y) > .5f) return;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || !motion.Ready(queue, device.Get())
      || !depth.Ready(queue, device.Get())) return;
  const auto motion_size = motion.texture->GetDesc();
  const auto depth_size = depth.texture->GetDesc();
  frame.native_motion = motion.texture.Get();
  frame.native_depth = depth.texture.Get();
  frame.motion_view_scale_x = static_cast<float>(motion.width) / static_cast<float>(motion_size.Width);
  frame.motion_view_scale_y = static_cast<float>(motion.height) / motion_size.Height;
  frame.motion_view_offset_x = static_cast<float>(motion.x) / static_cast<float>(motion_size.Width);
  frame.motion_view_offset_y = static_cast<float>(motion.y) / motion_size.Height;
  frame.motion_to_uv_x = params.pixel_units ? params.scale_x / motion.width : params.scale_x;
  frame.motion_to_uv_y = params.pixel_units ? params.scale_y / motion.height : params.scale_y;
  frame.depth_view_scale_x = static_cast<float>(depth.width) / static_cast<float>(depth_size.Width);
  frame.depth_view_scale_y = static_cast<float>(depth.height) / depth_size.Height;
  frame.depth_view_offset_x = static_cast<float>(depth.x) / static_cast<float>(depth_size.Width);
  frame.depth_view_offset_y = static_cast<float>(depth.y) / depth_size.Height;
  frame.motion_includes_jitter = params.jittered;
  frame.native_depth_inverted = params.inverted;
  frame.native_jitter_known = true;
  frame.native_jitter_u = params.jitter_x / depth.width;
  frame.native_jitter_v = params.jitter_y / depth.height;
  frame.reset |= params.reset || lease != previous.lease || previous.epoch != frame.source_generation
      || previous.sequence + 1 != frame.source_sequence;
  GuideSubmission::ReadPoint read;
  const GuideSubmission::NativeStates states{motion.state, depth.state};
  const InjectedCommandScope injected;
  auto& delivery = stream.standalone_guides;
  const bool submitted = stream.standalone_submission.Submit(queue, frame,
      {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &delivery,
      nullptr, 0, nullptr, {}, nullptr, nullptr, {}, nullptr, &read, false, false,
      std::nullopt, false, false, true, &states);
  if (read) {
    motion.MarkRead(read);
    depth.MarkRead(read);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgGuideSubmit", TraceLoggingLevel(5),
        TraceLoggingUInt64(lease.frontend, "Frontend"), TraceLoggingUInt64(frame.source_generation, "Epoch"),
        TraceLoggingUInt64(frame.source_sequence, "Sequence"), TraceLoggingUInt64(*packet->token, "FrameToken"),
        TraceLoggingUInt32(motion_size.Format, "MotionFormat"), TraceLoggingUInt32(depth_size.Format, "DepthFormat"),
        TraceLoggingUInt32(motion.state, "MotionState"), TraceLoggingUInt32(depth.state, "DepthState"),
        TraceLoggingUInt32(frame.reset, "Reset"), TraceLoggingUInt32(params.reset, "GameReset"),
        TraceLoggingUInt32(params.jittered, "Jittered"), TraceLoggingUInt32(submitted, "Submitted"),
        TraceLoggingUInt32(static_cast<bool>(read), "ReadSubmitted"),
        TraceLoggingUInt32(submitted && delivery.guides.motion_ready, "MotionReady"),
        TraceLoggingUInt32(submitted && delivery.guides.depth_ready, "DepthReady"));
  }
#endif
  if (!submitted || !read || !delivery.HasGuides(frame.source_generation, frame.source_sequence)) return;
  // A reset frame populates history but cannot supply a motion pair. Keep
  // its sequence so the next frame can leave WARMING without exposing it.
  auto& out = stream.native_input;
  out.lease = lease;
  out.epoch = frame.source_generation;
  out.sequence = frame.source_sequence;
  out.token = *packet->token;
  delivery.native_depth_source = depth.identity;
  static uint64_t capture_serial = 0;  // Serialized by the runtime lock; independent of SR capture IDs.
  out.ready = delivery.StampNativePair(++capture_serial, motion.identity, depth.identity,
      frame.source_generation, frame.source_sequence, {params.jitter_x, params.jitter_y});
  if (!out.ready) return;
  // Keep an exact game camera when supplied. Screen-space vectors and the
  // measured jitter also support the existing native-pair camera domain.
  stream.standalone_explicit_camera = {};
  if (params.camera) {
    auto camera = std::make_shared<StreamlineCameraFrame>(StreamlineCameraFrame{
        .frame = static_cast<uint32_t>(out.token), .viewport = static_cast<uint32_t>(lease.context),
        .captured_ns = SteadyNowNs(), .configuration = configuration_generation.load(),
        .constants = params.camera, .confirmed = true});
    stream.standalone_explicit_camera = {.camera = std::move(camera), .frame = {out.epoch, out.sequence},
        .fence = delivery.fence.Get(), .value = delivery.value, .native_motion = motion.identity,
        .native_depth = depth.identity};
  }
  const auto accept_layer = [&](Image& image) {
    return image.width == frame.visible_width && image.height == frame.visible_height
        && image.identity != stream.standalone_source.application_color && image.Ready(queue, device.Get());
  };
  if (accept_layer(packet->hudless)) out.hudless = std::move(packet->hudless);
  if (accept_layer(packet->ui)) out.ui = std::move(packet->ui);
  static std::atomic_bool logged = false;
  if (!logged.exchange(true)) {
    Log(reshade::log::level::info, "Native FG input: source=" + std::to_string(static_cast<uint32_t>(lease.source))
        + " token=" + std::to_string(out.token) + " native motion/depth delivered before Present");
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!trace::Enabled()) return;
  TraceLoggingWrite(trace::Provider(), "NativeFgGuideDelivery", TraceLoggingLevel(5),
      TraceLoggingUInt32(static_cast<uint32_t>(lease.source), "Source"), TraceLoggingUInt64(out.token, "FrameToken"),
      TraceLoggingUInt64(lease.context, "Context"), TraceLoggingUInt64(lease.frontend, "Frontend"),
      TraceLoggingUInt64(out.epoch, "Epoch"), TraceLoggingUInt64(out.sequence, "Sequence"),
      TraceLoggingUInt64(motion.identity, "Motion"), TraceLoggingUInt64(depth.identity, "Depth"),
      TraceLoggingUInt64(out.hudless.identity, "Hudless"), TraceLoggingUInt64(out.ui.identity, "UI"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(delivery.guides.motion), "DeliveredMotion"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(delivery.guides.depth), "DeliveredDepth"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(read.fence.Get()), "Fence"), TraceLoggingUInt64(read.value, "Value"));
#endif
}

inline void RecordStandaloneD3DSource(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                                      StandaloneSourceTurn turn = StandaloneSourceTurn::NORMAL) {
  using renodx::utils::directx::NativeFromReShadeProxy;
  using renodx::utils::directx::NativeIdentity;
  if (queue == nullptr || swapchain == nullptr || queue->get_device() == nullptr
      || queue->get_device() != swapchain->get_device() || swapchain->get_back_buffer_count() == 0) return;
  const auto api = queue->get_device()->get_api();
  const bool bridged = api == reshade::api::device_api::d3d11;
  const bool before_nr = turn == StandaloneSourceTurn::BEFORE_NR;
  const bool early_guides = turn == StandaloneSourceTurn::EARLY_GUIDES;
  if (api != reshade::api::device_api::d3d12 && (!bridged || !before_nr)) return;
  const bool dlaa_requested = EffectiveNativeDlaaEnabled();
  const bool fg_requested = EffectiveIndependentFgEnabled();
  const bool video_guides = early_guides && video::UsesGuides()
      && video::Attached(reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()));
  const bool game_input = !bridged && fg::input::route.Selected() != fg::input::Source::NEXUS;
  if (game_input && !early_guides && !before_nr) return;
  if (early_guides && dlaa_requested && !game_input) return;
  if ((before_nr && (!dlaa_requested || !hooks_enabled.load(std::memory_order_relaxed)))
      || (!before_nr && !fg_requested && !video_guides)) return;
  ID3D11DeviceContext* dx11 = nullptr;
  std::optional<BridgeDeviceLock> dx11_section;
  if (bridged) {
    if (!CurrentOrdinaryPresentAttempt(swapchain)) return;
    dx11 = reinterpret_cast<ID3D11DeviceContext*>(queue->get_native());
    NativeFromReShadeProxy(&dx11);
    if (dx11 == nullptr || EnsureBridgeUp(dx11, false) != kBridgeReady) return;
    dx11_section.emplace(dx11);
    if (!dx11_section->OwnsSection()) return;
  }
  std::optional<ngx_serial::PresentTurn> dlaa_turn;
  if (before_nr) {
    // ReShade owns the presenting queue here. An in-flight SR startup must
    // not spend the normal NR turn's wait budget on every unchanged frame.
    dlaa_turn.emplace(true, std::chrono::milliseconds::zero());
  }
  RuntimeLock lock(runtime_mutex);
  const auto entry = present_streams.find(swapchain);
  if (entry == present_streams.end()) return;
  auto& stream = entry->second;
  const bool fg_guides = stream.temporal_fg_owner && !UsesVfgGenerator(stream.temporal_fg_ui.installed_engine);
  if (!before_nr && !video_guides && UsesVfgGenerator(stream.temporal_fg_ui.installed_engine)) return;
  const auto application_attempt = CurrentOrdinaryPresentAttempt(swapchain);
  const auto owner = ordinary_present_attempts.find(swapchain);
  const bool xefg = stream.temporal_frontend != 0
      && stream.temporal_frontend == standalone_xefg_frontend.load(std::memory_order_acquire);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (game_input && early_guides) {
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      const auto color = swapchain->get_current_back_buffer().handle;
      const auto output = output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain), color);
      TraceLoggingWrite(trace::Provider(), "NativeFgPresentOwner", TraceLoggingLevel(5),
          TraceLoggingUInt64(stream.temporal_frontend, "Frontend"), TraceLoggingUInt64(color, "Buffer"),
          TraceLoggingUInt64(output.generation, "Output"), TraceLoggingUInt64(stream.application_output.generation, "Observed"),
          TraceLoggingUInt64(stream.application_sequence, "Sequence"), TraceLoggingUInt32(stream.temporal_fg_owner, "Own"),
          TraceLoggingUInt64(application_attempt.serial, "Attempt"),
          TraceLoggingUInt32(owner != ordinary_present_attempts.end() && owner->second.pre_effects_full_color, "Full"),
          TraceLoggingUInt32(owner != ordinary_present_attempts.end() && owner->second.event_access.allowed, "Access"));
    }
    native_fg_input::TracePending(stream.temporal_frontend, stream.temporal_epoch,
                                 stream.temporal_source.pair.current.source.sequence,
                                 stream.standalone_source.application_color);
  }
#endif
  if (early_guides) {
    if (!application_attempt || owner == ordinary_present_attempts.end() || owner->second.attempt != application_attempt
        || owner->second.output != stream.application_output || !owner->second.pre_effects_full_color
        || (!video_guides && (!fg_guides || stream.temporal_frontend == 0))
        || (video_guides && !stream.standalone_source.complete_scene)
        || stream.temporal_media_source.associated) return;
  }
  if (before_nr) {
    stream.dlaa.owner_attempt = application_attempt.serial;
    stream.dlaa.written = false;
    stream.prepared_dlaa_amd_analysis = {};
    stream.dlaa.status = {.result = native_dlaa::Result::UNSUPPORTED, .reason = "output_has_no_color_access"};
  }
  if (!stream.temporal_source_new || stream.temporal_source_pending || stream.temporal_delivery.edited) {
    if (before_nr) {
      stream.dlaa.status = {.result = native_dlaa::Result::BUSY, .reason = "current_source_unconfirmed"};
    }
    return;
  }
  if (!before_nr && !stream.temporal_fg_owner && !stream.temporal_provider_consumer && !video_guides) return;
  const auto& pair = stream.temporal_source.pair;
  const auto sequence = pair.current.source.sequence;
  if (stream.temporal_delivery.HasGuides(stream.temporal_epoch, sequence)
      || stream.standalone_guides.HasGuides(stream.temporal_epoch, sequence)) return;
  const auto space = (pair.current.encoding == temporal_guides::Encoding::PQ      ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                      : pair.current.encoding == temporal_guides::Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                  : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  ID3D12CommandQueue* native_queue = nullptr;
  ID3D12Resource* color = nullptr;
  ID3D11Texture2D* color11 = nullptr;
  if (bridged) {
    if (bridge_state.load(std::memory_order_acquire) != BridgeState::kUp || bridge.context_native != dx11
        || bridge.context11 == nullptr || bridge.fence_done12 == nullptr
        || bridge_device_removed.load(std::memory_order_acquire)
        || bridge_tripped.load(std::memory_order_acquire)) return;
    native_queue = bridge.queue;
    color11 = reinterpret_cast<ID3D11Texture2D*>(swapchain->get_current_back_buffer().handle);
    NativeFromReShadeProxy(&color11);
    if (color11 == nullptr) return;
  } else {
    native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    NativeFromReShadeProxy(&native_queue);
    color = reinterpret_cast<ID3D12Resource*>(swapchain->get_current_back_buffer().handle);
    NativeFromReShadeProxy(&color);
    if (color == nullptr) return;
  }
  if (native_queue == nullptr) return;
  if (early_guides && (owner->second.queue != reinterpret_cast<uintptr_t>(NativeIdentity(native_queue))
                     || owner->second.backbuffer != reinterpret_cast<uintptr_t>(NativeIdentity(color)))) return;
  temporal_backend::FrameDx12 frame{
      .color = color, .color_state = D3D12_RESOURCE_STATE_PRESENT, .color_space = space,
      .source_generation = stream.temporal_epoch, .source_sequence = sequence, .reset = !pair.continuous,
      .visible_x = pair.current.region.x, .visible_y = pair.current.region.y,
      .visible_width = pair.current.region.width, .visible_height = pair.current.region.height};
  if (game_input && early_guides && fg_guides) {
    queue->flush_immediate_command_list();
    fg::xefg::WithOrdinaryPresentCommit(owner->second.event_access, [&]() {
      SubmitGameFgGuides(stream, native_queue, frame);
      return stream.native_input.Matches(stream.temporal_frontend, stream.temporal_epoch, sequence);
    });
    if (!video_guides || stream.standalone_guides.HasGuides(stream.temporal_epoch, sequence)) return;
  }
  auto* native_guides = (!bridged ? SelectStandaloneNativeGuides(stream, color, native_queue, false,
      before_nr || (video_guides && !fg_guides)) : nullptr);
  if (video_guides && !fg_guides && video::GuideMode() == kPresentGuidesRequired
      && (native_guides == nullptr || native_guides->motion == nullptr)) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (!bridged && !before_nr) {
    GuardHook([&] { TraceDx12GuideDecision(stream, color, native_queue, native_guides, "StandaloneFG"); });
  }
#endif
  const bool native_only = !TemporalGuideEstimationEnabled();
  if (native_only && (native_guides == nullptr || !native_guides->dx12_full_sr_output
      || (!stream.temporal_fg_owner && !video_guides) || stream.temporal_media_source.associated)) return;
  // A failed late NR receipt cannot show that the application color was
  // untouched. Start estimation only at an entry that owns the unedited S.
  const bool virtual_view = xefg && !bridged && (early_guides || before_nr) && native_guides == nullptr
      && CanEstimateStandaloneFrame(stream, NativeIdentity(reinterpret_cast<IUnknown*>(queue->get_device()->get_native())), false);
  const auto* private_guides = (native_guides != nullptr ? native_guides->dx12_guide_read.get() : nullptr);
  if (native_guides != nullptr) {
    frame.native_motion = (private_guides != nullptr ? private_guides->motion.Get() : native_guides->motion);
    frame.native_depth = (private_guides != nullptr ? private_guides->depth.Get() : native_guides->depth);
  }
  // A private reader can preserve just one SR component. Estimate the missing
  // one before earlier effects in the user's list can change the source color.
  if (turn == StandaloneSourceTurn::NORMAL && owner != ordinary_present_attempts.end()
      && owner->second.attempt == application_attempt && !owner->second.AllowsGuideSource(frame)) return;
  const bool partial_native = (frame.native_motion != nullptr) != (frame.native_depth != nullptr);
  if (early_guides && !video_guides && !native_only && xefg && !virtual_view && !partial_native
      && enabled.load(std::memory_order_relaxed) && hook_point.load(std::memory_order_relaxed) == kHookPresent) return;
  const auto explicit_camera = StandaloneStreamlineCamera(stream, native_guides, color);
  if (native_guides != nullptr) {
    const auto& contract = native_guides->contract;
    if (frame.native_motion != nullptr) {
      const auto size = frame.native_motion->GetDesc();
      const auto color_size = color->GetDesc();
      const bool low_resolution = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
      const float width = static_cast<float>(low_resolution ? contract.input_width : color_size.Width);
      const float height = static_cast<float>(low_resolution ? contract.input_height : color_size.Height);
      frame.motion_view_scale_x = width / static_cast<float>(size.Width);
      frame.motion_view_scale_y = height / size.Height;
      frame.motion_view_offset_x = static_cast<float>(contract.motion_x) / static_cast<float>(size.Width);
      frame.motion_view_offset_y = static_cast<float>(contract.motion_y) / size.Height;
      frame.motion_to_uv_x = contract.motion_scale_x / width;
      frame.motion_to_uv_y = contract.motion_scale_y / height;
      frame.motion_includes_jitter = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
    }
    if (frame.native_depth != nullptr) {
      const auto size = frame.native_depth->GetDesc();
      frame.native_depth_inverted = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
      frame.depth_view_scale_x = static_cast<float>(contract.input_width) / static_cast<float>(size.Width);
      frame.depth_view_scale_y = static_cast<float>(contract.input_height) / size.Height;
      frame.depth_view_offset_x = static_cast<float>(contract.depth_x) / static_cast<float>(size.Width);
      frame.depth_view_offset_y = static_cast<float>(contract.depth_y) / size.Height;
    }
    frame.native_jitter_known = contract.has_jitter && contract.input_width != 0 && contract.input_height != 0;
    if (frame.native_jitter_known) {
      frame.native_jitter_u = (explicit_camera ? explicit_camera->constants->jitter_x : contract.jitter_x)
          / contract.input_width;
      frame.native_jitter_v = (explicit_camera ? explicit_camera->constants->jitter_y : contract.jitter_y)
          / contract.input_height;
    }
    frame.reset |= (explicit_camera ? explicit_camera->constants->reset : contract.frame_reset != 0);
  }
  struct EditTurn {
    native_dlaa::StreamDx12* stream = nullptr;
    native_dlaa::RuntimeDx12* runtime = nullptr;
    uint64_t id = 0;
    float interval_ms = 0.f;
    DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    bool recorded = false;
  };
  EditTurn edit_turn;
  temporal_backend::client::SceneEditDx12 edit;
  if (before_nr) {
    auto& dlaa = stream.dlaa;
    auto* application_queue = (bridged ? NativeIdentity(dx11) : NativeIdentity(native_queue));
    auto* application_color = (bridged ? NativeIdentity(color11) : NativeIdentity(color));
    if (!application_attempt || owner == ordinary_present_attempts.end() || owner->second.attempt != application_attempt
        || owner->second.output != stream.application_output) {
      dlaa.status.reason = "current_color_turn_unconfirmed";
      return;
    }
    if (!owner->second.pre_effects_full_color) {
      dlaa.status.reason = "pre_effects_full_color_unavailable";
      return;
    }
    if (!owner->second.AdmitsNativeDlaa()
        || stream.temporal_media_source.associated || OtherFgOwnsTemporalOutput(stream.application_output)) {
      dlaa.status.reason = "current_color_owned_elsewhere";
      return;
    }
    if (owner->second.queue != reinterpret_cast<uintptr_t>(application_queue)
        || owner->second.backbuffer != reinterpret_cast<uintptr_t>(application_color)) {
      dlaa.status.reason = "current_color_identity_mismatch";
      return;
    }
    // ReShade writes the exact native value to this chain only after a successful SetColorSpace1.
    // Its public color enum no longer distinguishes full from studio range.
    constexpr GUID kReShadeSwapchainColorSpace{
        0x018b57e4, 0x1493, 0x4953, {0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x05, 0xe5}};
    auto dlaa_color_space = space;
    if (auto* chain = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native()); chain != nullptr) {
      DXGI_COLOR_SPACE_TYPE tagged_space{};
      UINT bytes = sizeof(tagged_space);
      if (SUCCEEDED(chain->GetPrivateData(kReShadeSwapchainColorSpace, &bytes, &tagged_space))
          && bytes == sizeof(tagged_space)) {
        dlaa_color_space = tagged_space;
      }
    }
    Microsoft::WRL::ComPtr<ID3D12Device> actual_device;
    if (FAILED(native_queue->GetDevice(IID_PPV_ARGS(&actual_device)))) return;
    auto* native_device = actual_device.Get();
    if (NativeFromReShadeProxy(&native_device)) actual_device = native_device;
    if (dlaa.output != nullptr && dlaa.output->device != actual_device.Get()) dlaa.Retire();
    if (dlaa.output == nullptr) {
      std::shared_ptr<native_dlaa::SessionDx12> session;
      if (bridged) {
        if (bridge.dlaa_session == nullptr) {
          bridge.dlaa_session = std::make_shared<native_dlaa::SessionDx12>();
        }
        session = bridge.dlaa_session;
      } else {
        const auto* identity = renodx::utils::directx::NativeIdentity(actual_device.Get());
        if (identity == nullptr) return;
        session = native_dlaa::SessionDx12::ForDevice(identity);
        if (!session) return;
      }
      using Output = native_dlaa::StreamDx12::Output;
      dlaa.output = std::shared_ptr<Output>(new Output{
          .session = std::move(session), .device = actual_device.Get(),
          .report_release_failure = +[](const native_dlaa::Status& failure) noexcept {
            GuardHook([&] {
              Log(reshade::log::level::warning, std::string("DLAA: ") + failure.reason
                  + " SDK=" + std::to_string(static_cast<uint32_t>(failure.sdk)));
            });
          }}, Output::Retire);
    }
    auto& session = *dlaa.output->session;
    native_dlaa::Status state{.result = native_dlaa::Result::BUSY, .reason = "official_sr_preparing"};
    auto* runtime = session.Read(&state);
    if (runtime == nullptr && state.result == native_dlaa::Result::BUSY && dlaa_turn->owns()
        && !session.Started() && fg::PinRuntimeCallback()) {
      const auto identity = renodx::utils::directx::NativeIdentity(actual_device.Get());
      const auto& symbols = NgxLoaderView();
      auto* recording_device = actual_device.Get();
      bool verified_game_core = false;
      bool waiting_for_proxy = false;
      if (!bridged && symbols.core != nullptr) {
        for (auto& [handle, contract] : create_contracts) {
          if (!contract.source_type_confirmed || contract.source_generation == 0
              || contract.source_device12_identity.Get() != identity || contract.source_recording_device12 == nullptr) continue;
          if (contract.source_recording_device12 != actual_device.Get()) {
            if (contract.source_recording_device12 != dlaa.output->recording_device.Get()) {
              contract.waiting_dlaa_output = dlaa.output;
              waiting_for_proxy = true;
              continue;
            }
            recording_device = dlaa.output->recording_device.Get();
          }
          verified_game_core = true;
          break;
        }
      }
      // The bridge D12 device is ours even if an unrelated game D11 NGX
      // session exists. Only an observed initialization of this device is borrowed.
      const bool cold_device = bridged || symbols.core == nullptr;
      if (verified_game_core || cold_device) {
        session.Start({.device = recording_device, .game_core = (verified_game_core ? symbols.core : nullptr),
                       .owns_device_startup = cold_device && !verified_game_core, .application_data = AddonDirectory(),
                       .identify_device = +[](IUnknown* device) noexcept -> const void* { return NativeIdentity(device); },
                       .may_initialize = (bridged ? nullptr : +[] { return FindNgxCoreModule() == nullptr; }),
                       .keep_initialized_device = bridged, .owned_log = (bridged ? nullptr : &sr::ReceiveNgxLog)});
      } else if (waiting_for_proxy) {
        state = {.result = native_dlaa::Result::BUSY, .reason = "game_sr_recording_device_pending"};
      } else {
        state = {.result = native_dlaa::Result::UNSUPPORTED, .reason = "game_sr_session_unconfirmed"};
      }
    }
    if (dlaa.output->recording_device != nullptr
        && (runtime != nullptr || state.result != native_dlaa::Result::BUSY || session.Started())) {
      dlaa.output->recording_device.Reset();
    }
    dlaa.status = state;
    if (runtime == nullptr) return;
    if (!dlaa_turn->owns()) {
      dlaa.status = {.result = native_dlaa::Result::BUSY, .reason = "ngx_busy"};
      return;
    }
    // The current output's real extent and transfer are known before its
    // optical flow/depth are ready. Feature Create itself consumes no frame.
    const auto configuration = native_dlaa::PresentDx12::FeatureConfiguration(
        frame.visible_width, frame.visible_height,
        dlaa_color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
            || dlaa_color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
            || dlaa_color_space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020,
        false);
    if (!dlaa.output->preparation.Matches(runtime, configuration, native_queue)) {
      dlaa.Retire();
      return;
    }
    if (dlaa.output->prepare_needed) {
      dlaa.status = dlaa.output->preparation.Start(runtime, configuration, native_queue, dlaa.output->session);
    }
    edit_turn = {.stream = &dlaa, .runtime = runtime, .id = application_attempt.serial,
                 .interval_ms = stream.application_interval_ms, .color_space = dlaa_color_space};
    edit = {.context = &edit_turn, .recording_device = runtime->device.Get(),
        .record = +[](void* context, ID3D12CommandQueue* owner, const temporal_backend::FrameDx12& source,
                      const temporal_backend::OutputDx12& guides, temporal_backend::MotionSourceDx12 provenance,
                      temporal_backend::client::DepthBindingDx12) noexcept {
          auto& turn = *static_cast<EditTurn*>(context);
          auto& stream = *turn.stream;
          const auto motion = (provenance == temporal_backend::MotionSourceDx12::AMD_ESTIMATED ? native_dlaa::EstimatedMotionDx12::AMD
                               : provenance == temporal_backend::MotionSourceDx12::NV_ESTIMATED ? native_dlaa::EstimatedMotionDx12::NVOF
                                                                                                : native_dlaa::EstimatedMotionDx12::NONE);
          native_dlaa::ContextDx12* pending_feature = nullptr;
          auto** ready_feature = stream.output->preparation.CompletedFeature();
          auto material_source = source;
          material_source.color_space = turn.color_space;
          const auto record = stream.output->edit.Record(turn.runtime,
              {.commands = source.commands, .queue = owner, .source = &material_source, .guides = &guides,
               .shaders = {.prepare = {.data = __temporal_native_dlaa_prepare.data(), .size = __temporal_native_dlaa_prepare.size()},
                           .vertex = {.data = __temporal_native_dlaa_vertex.data(), .size = __temporal_native_dlaa_vertex.size()},
                           .pixel = {.data = __temporal_native_dlaa_pixel.data(), .size = __temporal_native_dlaa_pixel.size()}},
               .rtv_format = native_dlaa::internal::RawColorFormat(source.color->GetDesc().Format),
               .estimated_motion = motion, .jitter = native_dlaa::FrameJitterDx12::EXPERIMENTAL_ZERO,
               .recording = turn.id, .delta_ms = turn.interval_ms,
               .prepared_feature = (ready_feature != nullptr ? ready_feature : &pending_feature),
               .prepared_source_generation = source.source_generation});
          if (stream.output->preparation.AcknowledgeTransfer()) {
            stream.output->prepare_needed = false;
          }
          stream.status = record.status;
          if (record.status.reason != nullptr && std::string_view(record.status.reason) == "feature_preparation_pending") {
            stream.output->prepare_needed = true;
            const auto preparation = stream.output->preparation.Read();
            if (preparation.result != native_dlaa::Result::READY) stream.status = preparation;
          }
          stream.experimental_jitter = record.experimental_zero_jitter;
          turn.recorded = record.recorded_rgb;
          return record.needs_resolution;
        },
        .settle = +[](void* context, bool executed, ID3D12Fence* fence, uint64_t value) noexcept {
          auto& turn = *static_cast<EditTurn*>(context);
          auto& stream = *turn.stream;
          if (executed) {
            const bool proof = stream.output->edit.Commit(turn.id, fence, value);
            stream.output->unproven_submission = !proof;
            stream.written = proof && turn.recorded;
          } else {
            const auto discarded = stream.output->edit.Discard(turn.id);
            if (discarded.result == native_dlaa::Result::RELEASE_FAILED) {
              stream.status = discarded;
              stream.output->report_release_failure(discarded);
              return;
            }
          }
          if (turn.recorded && !stream.written) {
            stream.status = {.result = native_dlaa::Result::FAILED, .reason = "color_submission_unconfirmed"};
          }
        }};
  }
  const auto submit = [&]() {
    const InjectedCommandScope injected;
    if (before_nr) {
      // This is the admitted owner's graphics queue, ahead of any first
      // Evaluate. CPU recording completed on the worker, never here.
      stream.dlaa.output->preparation.Submit(native_queue);
    }
    temporal_backend::client::GuideSubmission::ReadPoint read_point;
    const auto xefg_frames = ui::independent_fg_panel::NormalizeSavedXeFGInterpolationCount(
        xefg_interpolations.load(std::memory_order_relaxed));
    const bool snapshot_for_xefg = virtual_view && early_guides && xefg_frames >= 2
                                   && xefg_frames <= temporal_backend::standalone_xefg::compatibility::MAX_INTERPOLATIONS;
    if (private_guides && !OrderStandaloneDx12GuideRead(*native_guides, native_queue)) return false;
    if (video_guides && !fg_requested && !native_only && !native_guides && !dlaa_requested
        && sr::video::passes_before.load() == 0
        && stream.standalone_submission.TryStage(native_queue, frame,
            {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
            nullptr, 0, RequestedTemporalNvof(), RequestedAmdAnalysisSettings(), RequestedTemporalDepthPolicy())) return true;
    const bool submitted = stream.standalone_submission.Submit(native_queue, frame,
        {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.standalone_guides,
        nullptr, 0, nullptr, RequestedTemporalNvof(),
        (xefg && !virtual_view && !stream.temporal_media_source.associated ? &kStandaloneCameraShader : nullptr),
        (before_nr ? &edit : nullptr), RequestedAmdAnalysisSettings(), &kStandaloneSdkDepthShader, &read_point,
        false, false, RequestedTemporalDepthPolicy(), snapshot_for_xefg, false, native_only);
    if (submitted && before_nr && stream.dlaa.written
        && stream.standalone_guides.HasGuides(frame.source_generation, frame.source_sequence)) {
      stream.prepared_dlaa_amd_analysis = stream.standalone_guides.scene_edit_amd_analysis;
    }
    if (native_guides != nullptr && read_point) {
      native_guides->standalone_readers.emplace_back(std::move(read_point.fence), read_point.value);
    }
    if (submitted && native_guides != nullptr) {
      stream.standalone_guides.native_depth_source = native_guides->native_depth_source;
      if (private_guides != nullptr) {
        stream.standalone_dx12_guides = {.frame = {stream.temporal_epoch, sequence}, .read = native_guides->dx12_guide_read};
      }
      if (frame.native_jitter_known && native_guides->dx12_full_sr_output) {
        stream.standalone_guides.StampNativePair(native_guides->serial, native_guides->native_motion_source,
            native_guides->native_depth_source, stream.temporal_epoch, sequence,
            {native_guides->contract.jitter_x, native_guides->contract.jitter_y});
      }
      PublishStandaloneStreamlineCamera(stream, explicit_camera, stream.standalone_guides, native_guides,
                                       stream.temporal_epoch, sequence);
    }
    return submitted;
  };
  if (!before_nr) {
    if (early_guides) {
      queue->flush_immediate_command_list();
      fg::xefg::WithOrdinaryPresentCommit(owner->second.event_access, submit);
    } else {
      submit();
    }
    return;
  }
  if (owner == ordinary_present_attempts.end()) return;
  // Drain code already recorded through the host before this source read.
  queue->flush_immediate_command_list();
  if (!bridged) {
    if (!fg::xefg::WithOrdinaryPresentCommit(owner->second.event_access, submit)
        && stream.dlaa.status.result == native_dlaa::Result::READY) {
      stream.dlaa.status = {.result = native_dlaa::Result::BUSY, .reason = "current_color_submission_unconfirmed"};
    }
    return;
  }
  const auto& access = owner->second.event_access;
  if (fg::xefg::QueryOrdinaryPresent(access.swapchain, access.backbuffer, access.output) != access) return;
  const auto completed = bridge.fence_done12->GetCompletedValue();
  if (completed == UINT64_MAX || completed < bridge_pending_delivery_value) return;
  const InjectedCommandScope injected;
  auto& dlaa = stream.dlaa;
  dlaa.output->preparation.Submit(bridge.queue);
  const auto submit_bridge = [&] { return dlaa.output->bridge_dx11.Submit(
      {.bridge = {.context = bridge.context11, .queue = bridge.queue, .input11 = bridge.fence_in11,
                  .input12 = bridge.fence_in12, .done11 = bridge.fence_done11, .done12 = bridge.fence_done12,
                  .value = bridge_submitted_value.load(std::memory_order_relaxed) + 1},
       .application_color = color11,
       .same_device = +[](ID3D11Device* context_device, ID3D11Device* color_device) noexcept {
         return renodx::utils::directx::SameNativeObject(context_device, color_device);
       },
       .frame = frame,
       .guides_shader = {.data = __temporal_guides.data(), .size = __temporal_guides.size()},
       .nvof = RequestedTemporalNvof(), .amd_settings = RequestedAmdAnalysisSettings(),
       .submission = &stream.standalone_submission, .delivery = &stream.standalone_guides,
       .edit = &edit, .edit_committed = &dlaa.written, .depth_policy = RequestedTemporalDepthPolicy()},
      CreateSharedTwin,
      [&](auto&& deliver) { return fg::xefg::WithOrdinaryPresentCommit(access, deliver); }); };
  native_dlaa::BridgeResultDx11 result;
  bool submitted_with_native = false;
  const auto* captured = SelectStandaloneNativeGuides(stream, color11, NativeIdentity(dx11), true, true);
  if (captured != nullptr && (captured->depth11 != nullptr || captured->motion11 != nullptr)) {
    if (stream.standalone_depth11 == nullptr) {
      stream.standalone_depth11 = std::make_unique<temporal_backend::StandaloneDepthDx11>(
          std::span{reinterpret_cast<const std::byte*>(__bridge_depth.data()), __bridge_depth.size()},
          &renodx::utils::directx::SameNativeObject,
          std::span{reinterpret_cast<const std::byte*>(__bridge_motion.data()), __bridge_motion.size()});
    }
    auto native = stream.standalone_depth11->Capture(bridge.device11_base, dx11, bridge.device12, bridge.queue,
        captured->depth11, frame.source_generation, frame.source_sequence, captured->motion11);
    if (native) {
      auto* native_motion = native.Motion12();
      native.SubmitRead([&](ID3D12Resource* depth) {
        const auto& contract = captured->contract;
        if (depth != nullptr) {
          const auto extent = depth->GetDesc();
          frame.native_depth = depth;
          frame.native_depth_inverted = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
          frame.depth_view_scale_x = static_cast<float>(contract.input_width) / extent.Width;
          frame.depth_view_scale_y = static_cast<float>(contract.input_height) / extent.Height;
          frame.depth_view_offset_x = static_cast<float>(contract.depth_x) / extent.Width;
          frame.depth_view_offset_y = static_cast<float>(contract.depth_y) / extent.Height;
        }
        frame.native_jitter_known = contract.has_jitter && contract.input_width != 0 && contract.input_height != 0;
        if (frame.native_jitter_known) {
          frame.native_jitter_u = contract.jitter_x / contract.input_width;
          frame.native_jitter_v = contract.jitter_y / contract.input_height;
        }
        if (native_motion != nullptr) {
          const auto motion = native_motion->GetDesc();
          D3D11_TEXTURE2D_DESC color_desc{};
          color11->GetDesc(&color_desc);
          const bool low_resolution = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
          const float mv_width = static_cast<float>(low_resolution ? contract.input_width : color_desc.Width);
          const float mv_height = static_cast<float>(low_resolution ? contract.input_height : color_desc.Height);
          frame.native_motion = native_motion;
          frame.motion_view_scale_x = mv_width / motion.Width;
          frame.motion_view_scale_y = mv_height / motion.Height;
          frame.motion_view_offset_x = static_cast<float>(contract.motion_x) / motion.Width;
          frame.motion_view_offset_y = static_cast<float>(contract.motion_y) / motion.Height;
          frame.motion_to_uv_x = contract.motion_scale_x / mv_width;
          frame.motion_to_uv_y = contract.motion_scale_y / mv_height;
          frame.motion_includes_jitter = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
        }
        submitted_with_native = true;
        result = submit_bridge();
        if (result.guides_submitted) {
          stream.standalone_guides.native_depth_source = captured->native_depth_source;
          if (xefg && frame.native_jitter_known && captured->dx11_full_sr_output) {
            stream.standalone_guides.StampNativePair(captured->serial, captured->native_motion_source,
                captured->native_depth_source, frame.source_generation, frame.source_sequence,
                {contract.jitter_x, contract.jitter_y});
          }
          PublishStandaloneStreamlineCamera(stream, StandaloneStreamlineCamera11(stream, captured),
              stream.standalone_guides, captured, frame.source_generation, frame.source_sequence);
        }
      });
    }
  }
  if (!submitted_with_native) {
    result = submit_bridge();
  }
  const bool performed_sdk_edit = dlaa.written;
  dlaa.written = result.written;
  if (result.written && stream.standalone_guides.HasGuides(frame.source_generation, frame.source_sequence)) {
    stream.prepared_dlaa_amd_analysis = stream.standalone_guides.scene_edit_amd_analysis;
  }
  if (result.written || !result.guides_submitted || performed_sdk_edit) {
    dlaa.status = result.status;
  }
  if (result.consumed_value != 0) {
    bridge_submitted_value.store(result.consumed_value, std::memory_order_release);
    if (!result.done_queued) {
      bridge_pending_delivery_value = result.consumed_value;
      MarkBridgeLost("the Direct3D 12 DLAA transfer has no completion signal");
    }
  }
  if (performed_sdk_edit && !result.written) {
    dlaa.output->edit.Reset();
  }
}

inline void OnDx11PresentColor(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* swapchain,
    const reshade::api::rect* source, const reshade::api::rect* destination,
    uint32_t dirty_rect_count, const reshade::api::rect*) {
  const auto found = std::ranges::find_if(dx11_present_color_turns.rbegin(), dx11_present_color_turns.rend(),
      [queue, swapchain](const Dx11PresentColorTurn& turn) { return turn.queue == queue && turn.swapchain == swapchain; });
  if (found == dx11_present_color_turns.rend()) return;
  const auto turn = *found;
  dx11_present_color_turns.erase(std::next(found).base());
  if (!temporal_callbacks_active.load(std::memory_order_acquire)
      || shutting_down.load(std::memory_order_acquire)) return;

  Dx11PreEffectsFallback fallback;
  GuardHook([&] {
    ObserveTemporalApplication(queue, swapchain, turn.application_started_ns, &fallback,
                               IsFullDx11PreEffectsEvent(source, destination, dirty_rect_count));
  });
  GuardHook([&] {
    RecordStandaloneD3DSource(queue, swapchain, StandaloneSourceTurn::BEFORE_NR);
    RunPresentPath(queue, swapchain, turn.auto_fallback, OrdinaryPresentColorTurn::AFTER_PRODUCERS, nullptr, &fallback);
    if (!fallback.Needed(nullptr)) return;
    {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(swapchain);
      if (stream == present_streams.end()) return;
      const auto& frame = stream->second;
      if (frame.temporal_frontend != reinterpret_cast<uintptr_t>(fallback.frontend)
          || frame.temporal_epoch != fallback.generation
          || frame.temporal_source.pair.current.source.sequence != fallback.sequence
          || frame.temporal_delivery.edited
          || !fallback.Needed(&frame.temporal_delivery)
          || frame.standalone_guides.HasGuides(fallback.generation, fallback.sequence)) return;
    }
    // A deferred color turn still needs its original guide source now.
    // This is the last point before ReShade effects can change the image.
    const InjectedCommandScope injected;
    fallback.Capture();
  });
  if (PresentHookServes()) {
    last_present_steady_ns.store(SteadyNowNs(), std::memory_order_relaxed);
  }
}

inline void BindTemporalWindowBase(PresentStream* stream, temporal_backend::WindowFrameDx12* frame) {
  frame->source_epoch = stream->temporal_epoch;
  frame->source_sequence = stream->temporal_source.pair.current.source.sequence;
  frame->color_version = ++stream->temporal_color_version;
  frame->nr_edited = stream->temporal_delivery.edited;
}

inline bool FillTemporalWindowFrame(
    PresentStream* stream, const temporal_backend::client::Delivery& delivery, temporal_backend::WindowFrameDx12* frame,
    bool standalone_xefg = false, bool independent_fsr = false) {
  const auto& pair = stream->temporal_source.pair;
  const auto sequence = pair.current.source.sequence;
  const bool guides_current = delivery.HasGuides(stream->temporal_epoch, sequence);
  const bool observed_media = stream->temporal_media_source.associated && !stream->temporal_media_source.metadata.public_pts;
  if (!guides_current && !observed_media) return false;
  if (!standalone_xefg) BindTemporalWindowBase(stream, frame);
  frame->media = {.identified = stream->temporal_media_source.associated,
                  .observed_timing = observed_media,
                  .base_due_qpc = stream->temporal_media_due.base_due_qpc,
                  .clock = stream->temporal_media_due.clock};
  frame->discontinuity = !pair.continuous || stream->temporal_game_reset || delivery.reset;
  const auto current = pair.current.time.Seconds();
  if (current) {
    frame->source_time_ns = static_cast<int64_t>(*current * 1'000'000'000.L);
  }
  if (standalone_xefg) {
    frame->frame_time_ms = temporal_guides::SourceIntervalMs(pair);
  } else {
    frame->frame_time_ms = stream->application_interval_ms;
    if (const auto duration = stream->temporal_media_source.metadata.duration_100ns;
        stream->temporal_media_source.associated && duration && *duration > 0) {
      frame->frame_time_ms = static_cast<float>(*duration) / 10'000.f;
    }
    if (const auto previous = pair.previous.time.Seconds(); pair.continuous && current && previous) {
      frame->frame_time_ms = static_cast<float>((*current - *previous) * 1000.L);
    }
  }
  const auto& guides = delivery.guides;
  if (standalone_xefg && guides_current && !delivery.depth_policy && delivery.standalone_estimate_requested) {
    frame->motion = delivery.standalone_estimate.motion;
    frame->depth = delivery.standalone_estimate.depth;
    frame->enabled = true;
    return true;
  }
  if (guides_current && guides.motion_ready && (guides.depth_ready || independent_fsr)) {
    frame->motion = guides.motion;
    frame->depth = (guides.depth_ready ? guides.depth : nullptr);
    frame->motion_scale_x = static_cast<float>(guides.width);
    frame->motion_scale_y = static_cast<float>(guides.height);
    frame->enabled = standalone_xefg || frame->frame_time_ms > 0.f;
  }
  return frame->enabled || observed_media;
}

inline bool PrepareIndependentWindow(
    IDXGISwapChain4* chain, const temporal_backend::Dx11SourceFrame* bridge_frame, temporal_backend::WindowFrameDx12* frame,
    const temporal_dxgi::Dx12SourceFrame* source_frame = nullptr,
    temporal_backend::Dx11PrepareReceipt* prepare_receipt = nullptr) {
  if (!temporal_callbacks_active.load(std::memory_order_acquire)) return false;
  RuntimeLock lock(runtime_mutex);
  const auto entry = std::ranges::find_if(present_streams, [chain](const auto& item) {
    return item.second.temporal_frontend == reinterpret_cast<uintptr_t>(chain);
  });
  if (entry == present_streams.end()) return false;
  auto& stream = entry->second;
  stream.prepared_fg_motion = {};
  // Only video frontends have the v6 tail. The submitted frame owns this
  // receipt even when no motion estimate was produced for the attempt.
  const auto* video_edit = !stream.temporal_video_input.width ? nullptr
      : source_frame ? &source_frame->video_edit : bridge_frame ? &bridge_frame->video_edit : nullptr;
  const auto apply_video_edit = [&] {
    if (!video_edit) return;
    stream.temporal_delivery.edited = frame->nr_edited = video_edit->nr_edited;
    stream.temporal_delivery.nr_workload = video_edit->nr_workload;
    frame->discontinuity |= video_edit->reset;
  };
  if (UsesVfgGenerator(stream.temporal_fg_ui.installed_engine)) {
    if (prepare_receipt != nullptr) prepare_receipt->pre_effects_not_read = true;
    const auto engine = static_cast<uint32_t>(*stream.temporal_fg_ui.installed_engine);
    if (!IndependentFgEnabledForEngine(engine)
        || OtherFgOwnsTemporalOutput(stream.application_output)) return false;
    auto source = stream.temporal_vfg_source;
    const auto matches_closed_color = [&](const auto& candidate, const ID3D12Resource* closed_color) {
      source.complete_scene = closed_color != nullptr && candidate.producer_fence != nullptr
          && candidate.producer_value != 0 && candidate.producer_fence->GetCompletedValue() != UINT64_MAX;
      return source.Matches(reinterpret_cast<uintptr_t>(candidate.application),
          reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(candidate.application_color)),
          candidate.buffer_generation, candidate.application_attempt, source.source_epoch, source.source_sequence);
    };
    const bool matches = (source_frame != nullptr ? matches_closed_color(*source_frame, source_frame->closed_color)
        : bridge_frame != nullptr && matches_closed_color(*bridge_frame, bridge_frame->shared_color));
    if (!matches) return false;
    frame->color_version = source.application_attempt;
    frame->source_time_ns = stream.application_time_ns;
    frame->frame_time_ms = stream.application_interval_ms;
    frame->discontinuity = stream.temporal_game_reset;
    frame->nr_edited = stream.temporal_delivery.edited;
    apply_video_edit();
    const auto& media = stream.temporal_media_source;
    const auto& pair = stream.temporal_source.pair;
    frame->media = {.identified = media.associated || stream.temporal_source_pending};
    if (frame->media.identified) {
      frame->source_time_ns = 0;
      frame->frame_time_ms = 0.f;
      source.source_epoch = 0;
      source.source_sequence = 0;
      if (media.associated && pair.current.source.sequence == media.frame.source.sequence
          && temporal_guides::SameSequence(pair.current, media.frame)) {
        source.source_epoch = stream.temporal_epoch;
        source.source_sequence = media.frame.source.sequence;
        frame->discontinuity |= stream.temporal_source_new && !pair.continuous;
        frame->media.observed_timing = !media.metadata.public_pts;
        if (const auto pts = media.frame.time.Seconds(); media.metadata.public_pts
            && media.frame.time.kind == temporal_guides::ClockKind::MEDIA_PTS && pts && pts == pair.current.time.Seconds()) {
          const auto pts_ns = *pts * 1'000'000'000.L;
          if (pts_ns >= INT64_MIN && pts_ns < static_cast<long double>(INT64_MAX)) {
            frame->source_time_ns = static_cast<int64_t>(pts_ns);
            frame->frame_time_ms = temporal_guides::SourceIntervalMs(pair);
            frame->media.base_due_qpc = stream.temporal_media_due.base_due_qpc;
            frame->media.clock = stream.temporal_media_due.clock;
          }
        }
      } else {
        frame->discontinuity = true;
      }
    } else if (stream.temporal_source_new && pair.previous.content == temporal_guides::Content::MEDIA) {
      frame->discontinuity = true;
    }
    frame->source_epoch = source.source_epoch;
    frame->source_sequence = source.source_sequence;
    stream.temporal_vfg_source.source_epoch = source.source_epoch;
    stream.temporal_vfg_source.source_sequence = source.source_sequence;
    if (engine == kNvidiaVfgEngine && frame->nr_edited && independent_vfg_dynamic.load(std::memory_order_relaxed) != 0) {
      // This receipt comes from the NR write in this same application turn,
      // rather than a requested resolution or the last UI sample.
      const temporal_backend::VfgNrWorkloadDxgi size{frame->source_epoch, frame->source_sequence,
                                                     frame->color_version, stream.temporal_delivery.nr_workload};
      chain->SetPrivateData(temporal_backend::NVIDIA_VFG_NR_WORKLOAD_DXGI, sizeof(size), &size);
    }
    frame->enabled = true;
    return true;
  }
  if (!EffectiveIndependentFgEnabled()) return false;
  const auto& pair = stream.temporal_source.pair;
  if (stream.temporal_source_pending || !temporal_guides::Known(pair.current)) return false;
  const auto sequence = pair.current.source.sequence;
  const bool standalone_xefg = reinterpret_cast<uintptr_t>(chain) == standalone_xefg_frontend.load(std::memory_order_acquire);
  const auto matches = [&](const auto* source) {
    return source != nullptr && stream.standalone_source.Matches(reinterpret_cast<uintptr_t>(source->application),
        reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(source->application_color)),
        source->buffer_generation, source->application_attempt, stream.temporal_epoch, sequence);
  };
  if (standalone_xefg) {
    if (bridge_frame != nullptr ? !matches(bridge_frame) : !matches(source_frame)) return false;
    // The relay also presents B during warm-up and on missing guides. Keep
    // that same application's identity across both outcomes of Prepare.
    BindTemporalWindowBase(&stream, frame);
  }
  const auto& private_guides = stream.standalone_dx12_guides;
  if (source_frame != nullptr && private_guides.read != nullptr
      && private_guides.frame == temporal_backend::standalone_xefg_camera::FrameId{stream.temporal_epoch, sequence}) {
    const auto capture = std::ranges::find(present_guide_sets, private_guides.read->capture_serial, &PresentGuideSet::serial);
    if ((!standalone_xefg && !matches(source_frame)) || capture == std::end(present_guide_sets) || capture->dx12_guide_read != private_guides.read
        || source_frame->producer_fence == nullptr || source_frame->producer_value == 0
        || source_frame->producer_fence->GetCompletedValue() == UINT64_MAX
        || !MatchesStandaloneDx12GuideRead(*capture, stream, private_guides.read->present_queue.Get(), source_frame->application_color)
        || StandaloneDx12GuideSubmission(*capture).second == 0) return false;
  }
  if (standalone_xefg) {
    if (bridge_frame != nullptr && frame->complete_base != nullptr
        && frame->complete_base != bridge_frame->shared_color
        && frame->producer_fence == bridge_frame->producer_fence
        && frame->producer_value == bridge_frame->producer_value) {
      // A prefilled buffer already has the bridge queue's copy ahead of its
      // consumer. The managed FG receiver imports the shared source itself.
      frame->producer_fence = nullptr;
      frame->producer_value = 0;
    }
    const auto& camera = stream.standalone_explicit_camera;
    if (source_frame != nullptr && camera.dx12_capture_serial != 0
        && camera.frame == temporal_backend::standalone_xefg_camera::FrameId{stream.temporal_epoch, sequence}) {
      const auto capture = std::ranges::find(present_guide_sets, camera.dx12_capture_serial, &PresentGuideSet::serial);
      if (capture == std::end(present_guide_sets) || StandaloneDx12GuideSubmission(*capture).second == 0) return false;
    }
  }
  const auto& early = stream.standalone_dx11_early;
  bool early_source_matches = false;
  if (bridge_frame != nullptr && early.source_epoch == stream.temporal_epoch && early.source_sequence == sequence) {
    const auto application_color = reinterpret_cast<uintptr_t>(
        renodx::utils::directx::NativeIdentity(bridge_frame->application_color));
    if (application_color == 0 || early.application_color != application_color
        || early.buffer_generation != bridge_frame->buffer_generation
        || early.application_attempt != bridge_frame->application_attempt
        || early.color != bridge_frame->pre_effects_color
        || early.producer_fence != bridge_frame->pre_effects_fence
        || early.producer_value != bridge_frame->pre_effects_value
        || !stream.standalone_guides.HasGuides(stream.temporal_epoch, sequence)) {
      // The early guide belongs to a different front-end recording. Do not
      // accept it or start the same input again on that estimation history.
      // The submission slot still owns the recorded resources until retirement.
      stream.standalone_guides = {};
      return false;
    }
    early_source_matches = true;
  }
  auto* delivery = &stream.temporal_delivery;
  const auto& early_delivery = stream.standalone_guides;
  const bool prefer_early_native = early_source_matches
      && early_delivery.HasGuides(stream.temporal_epoch, sequence)
      && (early_delivery.motion_source == temporal_backend::MotionSourceDx12::NATIVE || early_delivery.native_depth)
      && delivery->motion_source != temporal_backend::MotionSourceDx12::NATIVE && !delivery->native_depth;
  const auto& explicit_delivery = stream.standalone_explicit_camera;
  const bool explicit_late_camera = explicit_delivery.camera && explicit_delivery.camera->confirmed
      && explicit_delivery.frame == temporal_backend::standalone_xefg_camera::FrameId{stream.temporal_epoch, sequence}
      && explicit_delivery.fence == delivery->fence.Get() && explicit_delivery.value == delivery->value;
  const bool equivalent_early_native = standalone_xefg && early_source_matches && !explicit_late_camera
      && early_delivery.HasGuides(stream.temporal_epoch, sequence)
      && delivery->HasGuides(stream.temporal_epoch, sequence)
      && early_delivery.motion_source == temporal_backend::MotionSourceDx12::NATIVE
      && delivery->motion_source == temporal_backend::MotionSourceDx12::NATIVE
      && early_delivery.native_depth && delivery->native_depth
      && early_delivery.native_depth_convention_known && delivery->native_depth_convention_known
      && early_delivery.native_depth_inverted == delivery->native_depth_inverted
      && early_delivery.native_pair_capture != 0
      && early_delivery.native_pair_capture == delivery->native_pair_capture
      && early_delivery.native_motion_source != 0
      && early_delivery.native_motion_source == delivery->native_motion_source
      && early_delivery.native_depth_source != 0
      && early_delivery.native_depth_source == delivery->native_depth_source
      && early_delivery.guides.motion != nullptr && early_delivery.guides.motion_ready
      && early_delivery.guides.depth != nullptr && early_delivery.guides.depth_ready
      && early_delivery.guides.width == delivery->guides.width
      && early_delivery.guides.height == delivery->guides.height
      && early_delivery.reset == delivery->reset;
  // NR retains its own delivery. XeFG must not replace an exact earlier
  // native pair with the later equivalent just before its camera read.
  const bool game_input = fg::input::route.Selected() != fg::input::Source::NEXUS;
  if (game_input && (!matches(source_frame)
      || !stream.native_input.Matches(stream.temporal_frontend, stream.temporal_epoch, sequence))) return false;
  // Reuse the original scene's estimate, or let the existing snapshot reader
  // produce it. NR may have estimated from color that already includes effects.
  const bool use_scene_estimate = bridge_frame != nullptr && bridge_frame->pre_effects_color != nullptr
      && video_edit == nullptr && !delivery->native_depth && delivery->motion_source != temporal_backend::MotionSourceDx12::NATIVE;
  if (game_input || use_scene_estimate || prefer_early_native || equivalent_early_native || !delivery->HasGuides(stream.temporal_epoch, sequence)
      || (standalone_xefg && stream.standalone_guides.standalone_estimate_requested
          && stream.standalone_guides.HasGuides(stream.temporal_epoch, sequence))) {
    delivery = &stream.standalone_guides;
  }
  const bool native_only = game_input || !TemporalGuideEstimationEnabled();
  if (native_only && !delivery->HasNativePair(stream.temporal_epoch, sequence)) return false;
  if (!native_only && bridge_frame != nullptr && bridge_frame->pre_effects_color != nullptr
      && stream.temporal_source_new && !delivery->HasGuides(stream.temporal_epoch, sequence)) {
    // FG-only analysis reads the earlier scene snapshot, not the finished
    // color to be presented. The frontend keeps it until this queue read.
    early_source_matches = false;
    const InjectedCommandScope injected;
    const bool virtual_view = standalone_xefg && CanEstimateStandaloneFrame(
        stream, renodx::utils::directx::NativeIdentity(bridge.device11_base), true);
    stream.standalone_submission.Submit(bridge.queue, {.color = bridge_frame->pre_effects_color, .color_state = bridge_frame->pre_effects_state, .color_space = bridge_frame->pre_effects_color_space, .source_generation = stream.temporal_epoch, .source_sequence = sequence, .reset = !pair.continuous, .visible_x = pair.current.region.x, .visible_y = pair.current.region.y, .visible_width = pair.current.region.width, .visible_height = pair.current.region.height},
                                        {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, delivery,
                                        bridge_frame->pre_effects_fence, bridge_frame->pre_effects_value,
                                        &stream.temporal_media_ticket, RequestedTemporalNvof(),
                                        (standalone_xefg && !virtual_view && !stream.temporal_media_source.associated
                                             ? &kStandaloneCameraShader : nullptr),
                                        nullptr, RequestedAmdAnalysisSettings(), &kStandaloneSdkDepthShader,
                                        nullptr, false, false, RequestedTemporalDepthPolicy());
  }
  const bool prepared = FillTemporalWindowFrame(&stream, *delivery, frame, standalone_xefg, !standalone_xefg);
  apply_video_edit();
  if (prepared && frame->enabled && !standalone_xefg) {
    const auto* producer = delivery->context.get();
    const auto& region = pair.current.region;
    if (producer != nullptr && frame->final_color != nullptr && frame->motion != nullptr
        && region.x < producer->width && region.y < producer->height
        && region.width <= producer->width - region.x && region.height <= producer->height - region.y) {
      const auto color = frame->final_color->GetDesc();
      const auto motion = frame->motion->GetDesc();
      // FSR's renderSize and motionVectorScale name the guide raster.
      // Only the generation rectangle follows the larger displayed base.
      const auto raster = stream.temporal_video_input;
      frame->enabled = (raster.width ? raster.width == producer->width && raster.height == producer->height
                                    : color.Width == producer->width && color.Height == producer->height)
          && motion.Width != 0 && motion.Height != 0
          && motion.Width <= color.Width && motion.Height <= color.Height
          && motion.Width == delivery->guides.width && motion.Height == delivery->guides.height;
      if (frame->enabled && frame->depth != nullptr) {
        const auto depth = frame->depth->GetDesc();
        const bool full_depth = region.width == producer->width && region.height == producer->height
            && depth.Width == motion.Width && depth.Height == motion.Height
            && depth.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && depth.DepthOrArraySize == 1
            && depth.SampleDesc.Count == 1 && (depth.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0;
        const bool ordered = full_depth && (delivery->standalone_depth_fence == nullptr
            || (bridge_frame != nullptr && WaitForTemporalPresentDepth(bridge.queue, *delivery)));
        if (!ordered) {
          if (native_only) return false;
          // The independent FSR owner supplies a plane over the full Prepare raster.
          frame->depth = nullptr;
        }
      }
    } else {
      frame->enabled = false;
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (standalone_xefg && prepared && frame->enabled && (bridge_frame != nullptr || source_frame != nullptr)
      && delivery->HasGuides(stream.temporal_epoch, sequence) && trace::Enabled()) {
    const bool native_motion = frame->motion != nullptr && frame->motion == delivery->guides.motion
        && delivery->motion_source == temporal_backend::MotionSourceDx12::NATIVE;
    const bool native_depth = frame->depth != nullptr && frame->depth == delivery->guides.depth && delivery->native_depth;
    TraceLoggingWrite(trace::Provider(), "StandaloneXeFGGuideSource", TraceLoggingLevel(5),
        TraceLoggingUInt64(stream.temporal_epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
        TraceLoggingUInt64(frame->color_version, "ColorVersion"), TraceLoggingBool(bridge_frame != nullptr, "DX11Bridge"),
        TraceLoggingBool(native_motion, "NativeMotion"), TraceLoggingBool(native_depth, "NativeDepth"),
        TraceLoggingBool(delivery->context != nullptr && delivery->context->native_only, "NativeOnly"),
        TraceLoggingUInt64(delivery->guides.dispatched_sources, "EstimationAllowedSources"),
        TraceLoggingUInt64(delivery->native_pair_capture, "SrCapture"),
        TraceLoggingUInt64(delivery->native_motion_source, "SrMotion"),
        TraceLoggingUInt64(delivery->native_depth_source, "SrDepth"),
        TraceLoggingBool(delivery->native_depth_inverted, "SrInvertedDepth"),
        TraceLoggingBool(delivery->native_depth_convention_known, "DepthConventionKnown"),
        TraceLoggingBool(frame->nr_edited, "NrEdited"),
        TraceLoggingUInt64(stream.standalone_source.application_color, "ApplicationColor"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame->motion), "InputMotion"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame->depth), "InputDepth"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(delivery->fence.Get()), "GuideFence"),
        TraceLoggingUInt64(delivery->value, "GuideFenceValue"));
  }
  if (standalone_xefg && source_frame != nullptr && trace::Enabled()) {
    const bool motion_bound = prepared && frame->enabled && frame->motion != nullptr
        && (frame->motion == delivery->guides.motion || frame->motion == delivery->standalone_estimate.motion);
    const auto* read = (private_guides.frame == temporal_backend::standalone_xefg_camera::FrameId{stream.temporal_epoch, sequence}
        ? private_guides.read.get() : nullptr);
    const auto capture = std::ranges::find(present_guide_sets, read ? read->capture_serial : 0, &PresentGuideSet::serial);
    const bool associated = read && capture != std::end(present_guide_sets) && capture->dx12_ordered_sr_output
        && !capture->native_copy_tail.sealed;
    const auto* copy = associated ? [&]() -> const StandaloneSceneWrite* {
      uint64_t generation = 0;
      UINT bytes = sizeof(generation);
      if (!source_frame->application_color
          || FAILED(source_frame->application_color->GetPrivateData(kAdaptiveOutputIdentityGuid, &bytes, &generation))
          || bytes != sizeof(generation) || generation == 0) return nullptr;
      for (const auto& write : capture->dx12_ordered_writes) {
        if (write.resource == stream.standalone_source.application_color && write.resource_generation == generation
            && write.recording->submitted.load()) return &write;
      }
      return nullptr;
    }() : nullptr;
    TraceLoggingWrite(trace::Provider(), "StandaloneXeFGDx12Source", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame->application), "Frontend"),
        TraceLoggingUInt64(source_frame->buffer_generation, "BufferGeneration"),
        TraceLoggingUInt64(source_frame->application_attempt, "ApplicationAttempt"),
        TraceLoggingUInt64(stream.temporal_epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
        TraceLoggingUInt64(frame->color_version, "ColorVersion"),
        TraceLoggingUInt64(stream.standalone_source.application_color, "ApplicationColor"),
        TraceLoggingUInt64(read ? read->capture_serial : 0, "SrCapture"),
        TraceLoggingUInt64(read ? reinterpret_cast<uintptr_t>(read->motion.Get()) : 0, "SnapshotMotion"),
        TraceLoggingUInt64(read ? reinterpret_cast<uintptr_t>(read->depth.Get()) : 0, "SnapshotDepth"),
        TraceLoggingUInt64(read ? reinterpret_cast<uintptr_t>(read->producer_queue.Get()) : 0, "SrQueue"),
        TraceLoggingUInt64(read ? reinterpret_cast<uintptr_t>(read->present_queue.Get()) : 0, "PresentQueue"),
        TraceLoggingBool(read && read->game_waited.load(std::memory_order_acquire), "GameWaited"),
        TraceLoggingBool(read && read->private_ordered, "PrivateOrdered"),
        TraceLoggingBool(associated, "OrderedAssociation"),
        TraceLoggingBool(associated && !copy, "SingleViewSameQueue"),
        TraceLoggingBool(associated && copy && copy->copy_source != capture->sr_source.resource
            && capture->CrossQueueScene(*copy), "CrossQueueScene"),
        TraceLoggingBool(associated && copy && capture->dx12_sr_read.use != StandaloneSrRead::Use::COPY
            && capture->HasOrderedSrRead(*copy), "SrReadTransition"),
        TraceLoggingUInt64(read && capture != std::end(present_guide_sets) ? capture->sr_source.resource : 0, "SrOutput"),
        TraceLoggingUInt64(copy ? copy->copy_source : 0, "FinalCopySource"),
        TraceLoggingUInt64(copy ? copy->copy_source_generation : 0, "FinalCopyGeneration"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame->motion), "InputMotion"),
        TraceLoggingUInt32(motion_bound ? static_cast<uint32_t>(delivery->motion_source) : 0, "MotionSource"),
        TraceLoggingUInt64(motion_bound ? reinterpret_cast<uintptr_t>(delivery->fence.Get()) : 0, "GuideFence"),
        TraceLoggingUInt64(motion_bound ? delivery->value : 0, "GuideFenceValue"));
  }
  if (bridge_frame != nullptr && !standalone_xefg && stream.application_output && trace::Enabled()) {
    const auto& receipt = delivery->amd_analysis.refinement;
    const bool current = delivery->HasGuides(stream.temporal_epoch, sequence) && delivery->context != nullptr;
    const bool bound_motion = current && prepared && frame->enabled && frame->motion != nullptr
                              && frame->motion == delivery->guides.motion;
    // A warming product can explain a rejection even when it supplies no motion texture.
    const bool exact = current && delivery->context->native != nullptr
                       && delivery->motion_source == temporal_backend::MotionSourceDx12::AMD_ESTIMATED
                       && receipt.source_generation == stream.temporal_epoch && receipt.source_sequence == sequence;
    auto* const guide_queue = (delivery == &stream.temporal_delivery ? bridge.queue : stream.standalone_submission.queue.Get());
    TraceLoggingWrite(trace::Provider(), "AmdFlowDx11FsrBinding", TraceLoggingLevel(5),
        TraceLoggingUInt64(stream.application_output.swapchain, "Output"),
        TraceLoggingUInt64(stream.application_output.device, "OutputDevice"),
        TraceLoggingUInt64(stream.application_output.view, "OutputView"),
        TraceLoggingUInt64(stream.application_output.generation, "OutputGeneration"),
        TraceLoggingUInt64(stream.temporal_epoch, "SourceEpoch"),
        TraceLoggingUInt64(sequence, "SourceSequence"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(bridge_frame->application), "Frontend"),
        TraceLoggingUInt64(bridge_frame->buffer_generation, "Generation"),
        TraceLoggingUInt64(bridge_frame->application_attempt, "Attempt"),
        TraceLoggingUInt64(frame->color_version, "ColorVersion"),
        TraceLoggingUInt64(bound_motion ? reinterpret_cast<uintptr_t>(frame->motion) : 0, "Motion"),
        TraceLoggingUInt64(current && prepared && frame->enabled && frame->depth == delivery->guides.depth
            ? reinterpret_cast<uintptr_t>(frame->depth) : 0, "Depth"),
        TraceLoggingBool(current && prepared && frame->enabled && frame->depth != nullptr
            && frame->depth == delivery->guides.depth
            && delivery->depth_binding == temporal_backend::client::DepthBindingDx12::NATIVE, "NativeDepth"),
        TraceLoggingUInt64(current ? reinterpret_cast<uintptr_t>(guide_queue) : 0, "Queue"),
        TraceLoggingUInt64(current ? reinterpret_cast<uintptr_t>(delivery->fence.Get()) : 0, "GuideFence"),
        TraceLoggingUInt64(current ? delivery->value : 0, "GuideValue"),
        TraceLoggingUInt64(exact ? reinterpret_cast<uintptr_t>(delivery->context->native) : 0, "Producer"),
        TraceLoggingUInt64(exact ? receipt.product_id : 0, "Product"),
        TraceLoggingUInt32(bound_motion ? static_cast<uint32_t>(delivery->motion_source) : 0, "MotionSource"),
        TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.requested) : 0, "Requested"),
        TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.write_status) : 0, "WriteSeen"),
        TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.fallback) : 0, "FallbackSeen"),
        TraceLoggingUInt32(exact ? receipt.grid.width : 0, "GridWidth"),
        TraceLoggingUInt32(exact ? receipt.grid.height : 0, "GridHeight"));
  }
#endif
  if (prepared && early_source_matches && prepare_receipt != nullptr) {
    prepare_receipt->pre_effects_not_read = true;
  }
  if (prepared && frame->enabled && frame->motion != nullptr
      && (frame->motion == delivery->guides.motion || frame->motion == delivery->standalone_estimate.motion)
      && delivery->motion_source != temporal_backend::MotionSourceDx12::UNAVAILABLE) {
    stream.prepared_fg_motion = {.epoch = frame->source_epoch, .sequence = frame->source_sequence,
                                 .source = delivery->motion_source, .amd_analysis = delivery->amd_analysis};
  }
  return prepared && (frame->enabled || frame->media.observed_timing);
}

inline bool SubmitOptiTemporalFrame(const fg::xefg::SourceTemporalAccess& access, UINT flags,
                                    const DXGI_PRESENT_PARAMETERS* parameters) noexcept {
  if (access.swapchain == nullptr || access.queue == nullptr || !access.output || access.source_owner == 0
      || (flags & DXGI_PRESENT_TEST) != 0 || !temporal_callbacks_active.load(std::memory_order_acquire)) {
    return false;
  }
  const auto retire = [&access]() noexcept {
    temporal_backend::opti_ffx::Retire(access);
    GuardHook([&] {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(reinterpret_cast<const void*>(access.source_owner));
      if (stream != present_streams.end() && stream->second.external_source_frame.sdk == access.Identity()
          && stream->second.temporal_external_input_owner == access.Identity()) {
        stream->second.temporal_external_input_ns = 0;
        stream->second.temporal_external_input_owner = {};
        stream->second.temporal_external_fg_motion = {};
        stream->second.temporal_fg_ui.external_input_submitted = false;
      }
    });
    return false;
  };
  if (!ExternalIndependentFgGuideFeedEnabled() || access.native_guides) return retire();
  if (parameters != nullptr
      && (parameters->DirtyRectsCount != 0 || parameters->pScrollRect != nullptr || parameters->pScrollOffset != nullptr)) {
    // The existing owner must close a partial image before it can be used
    // as this frame's full interpolation color.
    return retire();
  }
  try {
    Microsoft::WRL::ComPtr<IDXGISwapChain3> chain;
    Microsoft::WRL::ComPtr<ID3D12Resource> color;
    if (FAILED(access.swapchain->QueryInterface(IID_PPV_ARGS(&chain)))
        || FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color)))
        || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get())) != access.backbuffer) {
      return retire();
    }
    temporal_backend::WindowFrameDx12 frame{.final_color = color.Get(), .enabled = false};
    temporal_backend::client::Delivery retained;
    decltype(present_streams.begin()->second.external_source_frame) ticket;
    {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(reinterpret_cast<const void*>(access.source_owner));
      if (stream != present_streams.end() && stream->second.external_source_frame.Matches(access, stream->second.application_output, stream->second.application_sequence)
          && stream->second.temporal_provider_consumer && !stream->second.temporal_source_pending
          && temporal_guides::Known(stream->second.temporal_source.pair.current)) {
        auto& current = stream->second;
        // A DO_NOT_WAIT retry can enter the native hook without another
        // application/FX callback. A prepared frame may only be offered once.
        if (current.external_source_frame.consumed) return false;
        ticket = current.external_source_frame;
        if (output_framerate::ResolveRegisteredPresentOutput(ticket.application_registration) != ticket.application_output
            || current.temporal_source.pair.current.source.sequence != ticket.application_sequence) {
          return false;
        }
        const auto& source = current.temporal_source.pair.current;
        retained = (current.temporal_delivery.HasGuides(current.temporal_epoch, source.source.sequence)
                        ? current.temporal_delivery
                        : current.standalone_guides);
        // External supply still requires the producer's own full-raster depth and coverage receipt.
        const auto& region = source.region;
        const auto& producer = retained.context;
        const bool depth_matches_raster = !retained.depth_policy || retained.native_depth
            || (producer != nullptr && region.x == 0 && region.y == 0
                && region.width == producer->width && region.height == producer->height);
        if (FillTemporalWindowFrame(&current, retained, &frame) && frame.enabled
            && depth_matches_raster
            && retained.ReadDepthCoverage() == temporal_backend::DepthCoverage::FULL) {
          frame.color_space = (source.encoding == temporal_guides::Encoding::PQ      ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
                               : source.encoding == temporal_guides::Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                     : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
          frame.producer_fence = retained.fence.Get();
          frame.producer_value = retained.value;
          if (!current.external_source_frame.Consume()) return false;
          ticket = current.external_source_frame;
        } else {
          frame.enabled = false;
        }
      }
    }
    // Retire outside runtime_mutex; the SDK's Disable callback can revisit
    // the ordinary runtime while releasing its previous color and guides.
    if (!frame.enabled) return retire();
    const auto result = temporal_backend::opti_ffx::Submit(access, frame);
    if (result == temporal_backend::WindowResult::READY || result == temporal_backend::WindowResult::WARMING) {
      RuntimeLock lock(runtime_mutex);
      const auto stream = present_streams.find(reinterpret_cast<const void*>(access.source_owner));
      if (stream != present_streams.end() && stream->second.external_source_frame == ticket
          && stream->second.temporal_epoch == frame.source_epoch
          && stream->second.temporal_source.pair.current.source.sequence == frame.source_sequence) {
        stream->second.temporal_external_input_ns = SteadyNowNs();
        stream->second.temporal_external_input_owner = access.Identity();
        const bool supplied_motion = frame.motion != nullptr && frame.motion == retained.guides.motion
            && retained.guides.motion_ready;
        stream->second.temporal_external_fg_motion = {
            .source = (supplied_motion && retained.motion_source != temporal_backend::MotionSourceDx12::UNAVAILABLE
                ? std::optional{retained.motion_source} : std::nullopt),
            .observed_ns = stream->second.temporal_external_input_ns,
            .configuration = configuration_generation.load(),
            .amd_analysis = (supplied_motion ? retained.amd_analysis : temporal_backend::AmdAnalysisUse{})};
        stream->second.temporal_fg_ui.external_input_submitted = true;
      }
      return true;
    }
  } catch (...) {
  }
  return retire();
}

// Read only under runtime_mutex, from the selected application's actual owner.
inline std::optional<temporal_backend::WindowResult> ReadIndependentDxgiStatus(
    const output_framerate::OutputIdentity& output, int64_t now) {
  if (!output || output.view != 0) return {};
  const auto entry = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
  if (entry == present_streams.end()) return {};
  const auto& stream = entry->second;
  if (stream.application_output != output || !stream.temporal_fg_owner || stream.temporal_fg_status_ns <= 0
      || now < stream.temporal_fg_status_ns
      || now - stream.temporal_fg_status_ns > gpu_timers::internal::kSampleAgeNs) return {};
  return stream.temporal_fg_status;
}

inline const char* IndependentFgStatusText(temporal_backend::WindowResult status) {
  switch (status) {
    case temporal_backend::WindowResult::READY: return "Ready";
    case temporal_backend::WindowResult::DISABLED: return "Off";
    case temporal_backend::WindowResult::INVALID_INPUT: return "Unsupported";
    case temporal_backend::WindowResult::FAILED: return "not running";
    case temporal_backend::WindowResult::HOST_GUI_FAILED: return "Host GUI composition unavailable";
    case temporal_backend::WindowResult::MEDIA_BASE_ONLY: return ui::text::kIndependentFgMediaBaseOnly;
    case temporal_backend::WindowResult::EXTERNAL_PENDING: break;
    case temporal_backend::WindowResult::WARMING:
    case temporal_backend::WindowResult::REPEATED: return "Waiting for first valid frame";
  }
  return "FG activity unconfirmed";
}

inline uint32_t StandaloneOutputFpsIfOwned(uintptr_t frontend, uint32_t fps) noexcept {
  if (fps == 0 || !temporal_callbacks_active.load(std::memory_order_acquire) || !EffectiveIndependentFgEnabled()) return 0;
  const auto output = output_framerate::MatchNativeSwapchain(frontend);
  return output && !OtherFgOwnsTemporalOutput(output)
      && fg::xefg::ReadExternalOwner(output) == fg::xefg::ObservedOwner::NONE ? fps : 0u;
}

inline uint32_t LiveStandaloneDxgiOutputFps(uintptr_t frontend) noexcept {
  return StandaloneOutputFpsIfOwned(frontend, ConfiguredIndependentFgOutputFps());
}

inline uint32_t StandaloneDxgiOutputFps(uintptr_t frontend, ui::independent_fg_panel::Owner backend,
                                        HWND window = nullptr, std::optional<uint32_t> selected_fps = {}) noexcept {
  const auto fps = StandaloneOutputFpsIfOwned(frontend, selected_fps.value_or(ConfiguredIndependentFgOutputFps()));
  if (fps == 0) return 0;
  RuntimeLock lock(runtime_mutex);
  const auto match = std::ranges::find_if(present_streams, [&](const auto& entry) {
    const auto& stream = entry.second;
    return stream.temporal_registered_frontend == frontend && stream.temporal_fg_owner
        && stream.temporal_fg_ui.owner == backend && (window == nullptr || window == stream.temporal_registered_window);
  });
  return match != present_streams.end() ? fps : 0u;
}

inline void UpdateDxgiFfxPacing(IDXGISwapChain4* chain, uint64_t generation) {
  namespace pacing = temporal_backend::ffx_pacing;
  uint32_t engine = UINT32_MAX;
  UINT bytes = sizeof(engine);
  if (chain == nullptr || generation == 0
      || FAILED(chain->GetPrivateData(kIndependentFrontendEngine, &bytes, &engine))
      || bytes != sizeof(engine) || engine != 0) return;
  const auto frontend = reinterpret_cast<uintptr_t>(chain);
  const auto fps = StandaloneDxgiOutputFps(frontend, ui::independent_fg_panel::Owner::NEXUS_FSR);
  // This source may be retained while the player changes an initially zero
  // cap. Retrying the source does not call Prepare or rewrite private data.
  const temporal_backend::OutputLimitRequestDxgi limit{.buffer_generation = generation, .target_fps = fps,
      .read_current = (fg::PinRuntimeCallback() ? &LiveStandaloneDxgiOutputFps : nullptr), .frontend = frontend};
  temporal_backend::OutputLimitRequestDxgi previous_limit;
  UINT limit_bytes = sizeof(previous_limit);
  const bool has_limit = SUCCEEDED(chain->GetPrivateData(temporal_backend::INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI,
                                                         &limit_bytes, &previous_limit)) && limit_bytes == sizeof(previous_limit);
  if (!has_limit || previous_limit != limit) {
    chain->SetPrivateData(temporal_backend::INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI, sizeof(limit), &limit);
  }
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  if (module == nullptr || module->apply_ffx_pacing_dxgi == nullptr) return;
  const auto settings = RequestedFfxPacing();
  pacing::Receipt receipt;
  module->apply_ffx_pacing_dxgi(chain, generation, &settings, &receipt);
  if (receipt.supported_fields == 0) return;
  RuntimeLock lock(runtime_mutex);
  const auto stream = std::ranges::find_if(present_streams, [chain](const auto& entry) {
    return entry.second.temporal_registered_frontend == reinterpret_cast<uintptr_t>(chain);
  });
  if (stream != present_streams.end()) stream->second.temporal_ffx_pacing = receipt;
}

inline bool PrepareIndependentDx11Frame(const temporal_backend::Dx11SourceFrame* source,
                                        temporal_backend::WindowFrameDx12* frame,
                                        temporal_backend::Dx11PrepareReceipt* receipt, void*) noexcept {
  try {
    UpdateDxgiFfxPacing(source->application, source->buffer_generation);
    return PrepareIndependentWindow(source->application, source, frame, nullptr, receipt);
  } catch (...) {
    return false;
  }
}

// The caller holds runtime_mutex and has matched the current application output.
inline std::optional<ui::independent_fg_panel::VfgOutputLimitObservation> ReadIndependentVfgOutputLimit(
    const PresentStream& stream, const output_framerate::OutputIdentity& output, int64_t now) noexcept {
  const auto& observed = stream.temporal_fg_ui.vfg_output_limit;
  if (!output || output.view != 0 || stream.application_output != output || !stream.temporal_fg_owner
      || stream.temporal_fg_ui.owner != ui::independent_fg_panel::Owner::NEXUS_VFG
      || !observed || !stream.temporal_vfg_status || observed->vfg_generation != stream.temporal_vfg_status->generation
      || observed->frontend != stream.temporal_registered_frontend
      || observed->buffer_generation != stream.temporal_fg_cadence.application_generation
      || (stream.temporal_vfg_source.buffer_generation != 0
          && observed->buffer_generation != stream.temporal_vfg_source.buffer_generation)
      || observed->observed_ns <= 0 || now < observed->observed_ns
      || now - observed->observed_ns > output_framerate::PresenterCadence::STALE_NS) return {};
  return observed;
}

inline std::optional<temporal_backend::OutputLimitStatus> ReadIndependentOutputLimit(
    const PresentStream& stream, const output_framerate::OutputIdentity& output, int64_t now) noexcept {
  using ui::independent_fg_panel::Owner;
  if (!output || output.view != 0 || stream.application_output != output || !stream.temporal_fg_owner) return {};
  if (stream.temporal_fg_ui.owner == Owner::NEXUS_VFG) {
    const auto vfg = ReadIndependentVfgOutputLimit(stream, output, now);
    if (!vfg) return {};
    return temporal_backend::OutputLimitStatus{vfg->target_fps, vfg->owner, vfg->software_waits, vfg->accepted_fps};
  }
  if (stream.temporal_registered_frontend == 0 || stream.temporal_fg_status_ns <= 0 || now < stream.temporal_fg_status_ns
      || now - stream.temporal_fg_status_ns > output_framerate::PresenterCadence::STALE_NS) return {};
  if (stream.temporal_fg_ui.owner == Owner::NEXUS_FSR && stream.temporal_fsr_output_limit
      && stream.temporal_fsr_output_limit->buffer_generation == stream.temporal_fg_cadence.application_generation) {
    return stream.temporal_fsr_output_limit->limit;
  }
  if (stream.temporal_fg_ui.owner == Owner::NEXUS_XEFG && stream.temporal_xefg_ui) {
    return stream.temporal_xefg_ui->output_limit;
  }
  return {};
}

inline void PublishIndependentWindowFrame(uintptr_t frontend, uint64_t buffer_generation,
    const temporal_backend::WindowReceiptDx12& receipt, HRESULT result,
    std::optional<uint64_t> submitted_id, double displayed_fps, int64_t display_age_ns, int64_t display_query_ns,
    bool* accepted_owner = nullptr, const temporal_backend::VfgStatusDxgi* vfg = nullptr,
    const temporal_backend::VfgOutputLimitDxgi* vfg_output_limit = nullptr,
    const temporal_backend::OutputLimitStatusDxgi* fsr_output_limit = nullptr,
    const temporal_backend::VfgPacingDxgi* vfg_pacing = nullptr,
    const temporal_backend::VfgDynamicStatusDxgi* vfg_dynamic = nullptr) noexcept {
  if (frontend == 0) return;
  GuardHook([&] {
    RuntimeLock lock(runtime_mutex);
    const auto entry = std::ranges::find_if(present_streams, [frontend](const auto& item) {
      return item.second.temporal_registered_frontend == frontend;
    });
    if (entry == present_streams.end() || entry->second.temporal_registered_frontend == 0) return;
    if (accepted_owner != nullptr) {
      *accepted_owner = entry->second.temporal_fg_owner;
    }
    auto& actual = entry->second.temporal_fg_ui;
    const auto now = SteadyNowNs();
    if (fsr_output_limit != nullptr && buffer_generation != 0 && fsr_output_limit->buffer_generation == buffer_generation
        && actual.owner == ui::independent_fg_panel::Owner::NEXUS_FSR && entry->second.temporal_fg_owner
        && (result == S_OK || result == DXGI_ERROR_WAS_STILL_DRAWING)) {
      entry->second.temporal_fsr_output_limit = *fsr_output_limit;
    } else {
      entry->second.temporal_fsr_output_limit.reset();
    }
    const auto source_generation = entry->second.temporal_vfg_source.buffer_generation;
    if (source_generation == 0 || source_generation == buffer_generation) {
      if (vfg_output_limit != nullptr && vfg != nullptr && vfg->generation != 0 && buffer_generation != 0
          && actual.owner == ui::independent_fg_panel::Owner::NEXUS_VFG && entry->second.temporal_fg_owner
          && (result == S_OK || result == DXGI_ERROR_WAS_STILL_DRAWING)) {
        actual.vfg_output_limit = ui::independent_fg_panel::VfgOutputLimitObservation{
            .target_fps = vfg_output_limit->target_fps, .owner = vfg_output_limit->owner,
            .software_waits = vfg_output_limit->software_waits, .accepted_fps = vfg_output_limit->accepted_fps,
            .frontend = frontend, .buffer_generation = buffer_generation,
            .vfg_generation = vfg->generation, .observed_ns = now};
      } else {
        actual.vfg_output_limit.reset();
      }
    }
    const bool vfg_window = UsesVfgGenerator(actual.installed_engine);
    const bool vfg_streamline = vfg_window && actual.installed_engine == ui::independent_fg_panel::Engine::NVIDIA_DLSS_MFG;
    if (vfg_streamline && vfg == nullptr) {
      entry->second.temporal_vfg_pacing = {};
      actual.generated_submitted = false;
      actual.vfg_applied_multiplier.reset();
      actual.vfg_loaded_model.reset();
    }
    if (vfg != nullptr && vfg_window) {
      auto& previous = entry->second.temporal_vfg_status;
      if (!previous.has_value() || previous->generation != vfg->generation) {
        ++entry->second.temporal_fg_pacing_reset;
        entry->second.temporal_fg_cadence.accepted = {};
      }
      previous = *vfg;
      entry->second.temporal_vfg_pacing = (vfg_pacing != nullptr && vfg_pacing->generation == vfg->generation
          && source_generation == buffer_generation && entry->second.temporal_fg_owner)
          ? *vfg_pacing : temporal_backend::VfgPacingDxgi{};
      const bool ready = actual.ObserveVfg(*vfg, entry->second.temporal_fg_owner,
                                           vfg_streamline ? &entry->second.temporal_vfg_pacing : nullptr);
      actual.vfg_dynamic.reset();
      const bool dynamic_requested = !vfg_streamline && independent_vfg_dynamic.load(std::memory_order_relaxed) != 0
          && entry->second.temporal_fg_owner;
      const bool was_dynamic = std::exchange(entry->second.temporal_fg_variable, dynamic_requested);
      if (dynamic_requested && vfg_dynamic != nullptr && vfg_dynamic->intent != 0 && entry->second.temporal_fg_owner
          && source_generation == buffer_generation && vfg_dynamic->generation == vfg->generation) {
        actual.vfg_dynamic = *vfg_dynamic;
      }
      if (dynamic_requested && entry->second.temporal_fg_owner) {
        actual.vfg_applied_multiplier = (actual.vfg_dynamic && actual.vfg_dynamic->applied
            ? std::optional(actual.vfg_dynamic->applied) : std::nullopt);
        actual.generated_submitted = actual.vfg_applied_multiplier.value_or(0) > 1 && ready;

        const auto measured = actual.vfg_dynamic.value_or(temporal_backend::VfgDynamicStatusDxgi{});
        const bool available = measured.rate_comparable && measured.accepted_fps > 0. && measured.accepted_multiplier >= 1.
            && measured.begin_ns > 0 && measured.end_ns > measured.begin_ns && measured.end_ns <= now;
        output_framerate::PublishIndependentVariable(entry->second.application_output, now, output_framerate::Snapshot{
            .available = available, .reason = (available ? output_framerate::Reason::kREADY : output_framerate::Reason::kWARMUP),
            .source = output_framerate::Source::INDEPENDENT_PHYSICAL, .source_generation = vfg->generation,
            .configuration_generation = measured.intent, .window_serial = measured.window_serial,
            .window_begin_ns = measured.begin_ns, .window_end_ns = measured.end_ns,
            .fps = measured.accepted_fps, .fps_mad = measured.proxy_error, .requested_multiplier = measured.desired,
            .observed_multiplier = measured.accepted_multiplier, .dynamic = true, .maximum_multiplier = measured.maximum,
            .multiplier_variable = true, .split_available = available,
            .split_fps = {measured.split_fps[0], measured.split_fps[1]},
            .rate_multiplier = measured.accepted_multiplier, .rate_comparable = available});
      } else if (was_dynamic) {
        output_framerate::PublishIndependentVariable(entry->second.application_output, 0);
      }
      if (result == DXGI_ERROR_WAS_STILL_DRAWING && actual.generated_submitted) {
        entry->second.temporal_fg_status_ns = now;
      }
    }
    if (result == DXGI_STATUS_OCCLUDED || result == DXGI_ERROR_WAS_STILL_DRAWING) return;
    using temporal_backend::WindowResult;
    auto status = receipt.result;
    if (result != S_OK) {
      status = WindowResult::FAILED;
    } else if (status == WindowResult::READY && (!receipt.first_color_read_submitted || !receipt.generation_scheduled)) {
      // An accepted base alone only describes the application Present.
      status = WindowResult::WARMING;
    }
    auto& cadence = entry->second.temporal_fg_cadence;
    if (cadence.application_generation != buffer_generation) {
      cadence = {.application_generation = buffer_generation};
    }
    if (result == S_OK) ++cadence.application_presents;
    cadence.submitted.Observe(submitted_id, now, false);
    cadence.displayed.PublishDisplay(displayed_fps, display_age_ns, display_query_ns);
    if (status == WindowResult::REPEATED) {
      // A re-presented source counts as a native accepted base, not as
      // generation evidence. It does not change the last source status.
      cadence.accepted.Observe(cadence.application_presents, submitted_id.value_or(0), now, false);
      return;
    }
    const auto& vfg_source = entry->second.temporal_vfg_source;
    const bool same_source = (vfg != nullptr
        ? vfg_source.source_epoch != 0 && receipt.source_epoch == vfg_source.source_epoch
            && receipt.source_sequence == vfg_source.source_sequence && receipt.color_version == vfg_source.application_attempt
        : receipt.source_epoch == entry->second.temporal_epoch
            && receipt.source_sequence == entry->second.temporal_source.pair.current.source.sequence);
    actual.first_color_read_submitted = result == S_OK && same_source && receipt.first_color_read_submitted;
    actual.generation_scheduled = result == S_OK && same_source && receipt.generation_scheduled;
    auto& native = entry->second.native_input;
    actual.consumed_input.reset();
    if (actual.first_color_read_submitted && actual.generation_scheduled) {
      if (fg::input::route.Selected() == fg::input::Source::NEXUS) {
        actual.consumed_input = fg::input::Source::NEXUS;
      } else if (native.Matches(entry->second.temporal_frontend, receipt.source_epoch, receipt.source_sequence)) {
        actual.consumed_input = native.lease.source;
      }
    }
    if (same_source && native.lease && receipt.first_read_fence && receipt.first_read_value) {
      const temporal_backend::client::GuideSubmission::ReadPoint read{receipt.first_read_fence, receipt.first_read_value};
      native.hudless.MarkRead(read);
      native.edited_hudless.MarkRead(read);
      native.edited_ui.MarkRead(read);
      native.ui.MarkRead(read);
    }
    const auto prepared = std::exchange(entry->second.prepared_fg_motion, {});
    using MotionSource = temporal_backend::MotionSourceDx12;
    std::optional<MotionSource> motion;
    temporal_backend::AmdAnalysisUse amd_analysis;
    if (actual.first_color_read_submitted && actual.generation_scheduled
        && prepared.epoch == receipt.source_epoch && prepared.sequence == receipt.source_sequence) {
      motion = prepared.source;
      amd_analysis = prepared.amd_analysis;
    } else if (result == S_OK && status == WindowResult::DISABLED) {
      motion = MotionSource::UNAVAILABLE;
    }
    entry->second.temporal_fg_motion = {.source = motion, .observed_ns = now,
                                        .configuration = configuration_generation.load(), .amd_analysis = amd_analysis};
    if (result == S_OK && status == WindowResult::DISABLED) actual.enabled = false;
    else if (actual.first_color_read_submitted || actual.generation_scheduled) actual.enabled = true;
    entry->second.temporal_fg_status = status;
    entry->second.temporal_fg_status_ns = now;
    if (result != S_OK || status == WindowResult::DISABLED || status == WindowResult::HOST_GUI_FAILED) {
      cadence.accepted = {};
    } else {
      cadence.accepted.Observe(cadence.application_presents, submitted_id.value_or(0), now, actual.generation_scheduled);
    }
  });
}

template <typename Source>
inline void AfterIndependentWindowFrame(
    const Source* source, const temporal_backend::WindowReceiptDx12* receipt, HRESULT result, void*) noexcept {
  if (source == nullptr || receipt == nullptr) return;
  std::optional<uint64_t> submitted_id;
  uint32_t engine = UINT32_MAX;
  UINT size = sizeof(engine);
  HWND window = nullptr;
  const bool matched = SUCCEEDED(source->application->GetPrivateData(kIndependentFrontendEngine, &size, &engine))
      && size == sizeof(engine) && engine <= kDlssMfgEngine
      && SUCCEEDED(source->application->GetHwnd(&window)) && window != nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  if constexpr (std::is_same_v<Source, temporal_dxgi::Dx12SourceFrame>) {
    namespace trace = temporal_backend::xefg_stage_timing;
    if (matched && (engine == 1u || engine == kDlssMfgEngine) && !UsesVfgGenerator(engine) && trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "StandaloneXeFGDx12ApplicationPresent", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source->application), "Frontend"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(window), "Window"),
          TraceLoggingUInt64(source->buffer_generation, "BufferGeneration"),
          TraceLoggingUInt64(source->application_attempt, "ApplicationAttempt"),
          TraceLoggingUInt64(receipt->source_epoch, "Epoch"), TraceLoggingUInt64(receipt->source_sequence, "Sequence"),
          TraceLoggingUInt64(receipt->color_version, "ColorVersion"),
          TraceLoggingUInt64(receipt->backend_sequence, "BackendSequence"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source->producer_fence), "BaseFence"),
          TraceLoggingUInt64(source->producer_value, "BaseFenceValue"),
          TraceLoggingInt32(result, "Result"),
          TraceLoggingUInt32(static_cast<uint32_t>(receipt->result), "WindowResult"));
    }
  }
#endif
  if (matched && result == S_OK && GetForegroundWindow() == window) {
    // Preserve the separate observed multiplier and accepted-role telemetry.
    UINT id = 0;
    if (SUCCEEDED(source->application->GetLastPresentCount(&id)) && id != 0) submitted_id = id;
  }
  bool accepted_owner = false;
  temporal_backend::VfgStatusDxgi vfg;
  UINT vfg_size = sizeof(vfg);
  const bool vfg_current = matched && UsesVfgGenerator(engine)
      && SUCCEEDED(source->application->GetPrivateData(temporal_backend::NVIDIA_VFG_STATUS_DXGI, &vfg_size, &vfg))
      && vfg_size == sizeof(vfg);
  temporal_backend::VfgPacingDxgi vfg_pacing;
  UINT pacing_size = sizeof(vfg_pacing);
  const bool pacing_current = vfg_current
      && SUCCEEDED(source->application->GetPrivateData(temporal_backend::NVIDIA_VFG_PACING_DXGI, &pacing_size, &vfg_pacing))
      && pacing_size == sizeof(vfg_pacing) && vfg_pacing.generation == vfg.generation;
  temporal_backend::VfgOutputLimitDxgi vfg_output_limit;
  UINT limit_size = sizeof(vfg_output_limit);
  temporal_backend::VfgStatusDxgi verified_vfg;
  UINT verified_size = sizeof(verified_vfg);
  // The backend clears the limit record on generation changes. Reject a
  // generation change during the two independent DXGI private-data reads.
  const bool limit_current = vfg_current && engine == kNvidiaVfgEngine
      && SUCCEEDED(source->application->GetPrivateData(
          temporal_backend::NVIDIA_VFG_OUTPUT_LIMIT_DXGI, &limit_size, &vfg_output_limit))
      && limit_size == sizeof(vfg_output_limit)
      && SUCCEEDED(source->application->GetPrivateData(
          temporal_backend::NVIDIA_VFG_STATUS_DXGI, &verified_size, &verified_vfg))
      && verified_size == sizeof(verified_vfg) && verified_vfg.generation == vfg.generation;
  temporal_backend::VfgDynamicStatusDxgi vfg_dynamic;
  UINT dynamic_size = sizeof(vfg_dynamic);
  const bool dynamic_current = vfg_current && engine == kNvidiaVfgEngine
      && independent_vfg_dynamic.load(std::memory_order_relaxed) != 0
      && source->application->GetPrivateData(temporal_backend::NVIDIA_VFG_DYNAMIC_STATUS_DXGI, &dynamic_size, &vfg_dynamic) == S_OK
      && dynamic_size == sizeof(vfg_dynamic) && vfg_dynamic.generation == vfg.generation;
  temporal_backend::OutputLimitStatusDxgi fsr_limit;
  UINT fsr_size = sizeof(fsr_limit);
  const bool fsr_current = matched && engine == 0
      && SUCCEEDED(source->application->GetPrivateData(temporal_backend::INDEPENDENT_FG_OUTPUT_LIMIT_STATUS_DXGI,
                                                       &fsr_size, &fsr_limit)) && fsr_size == sizeof(fsr_limit)
      && fsr_limit.buffer_generation == source->buffer_generation;
  PublishIndependentWindowFrame(reinterpret_cast<uintptr_t>(source->application), source->buffer_generation,
                                *receipt, result, submitted_id, 0., -1, 0, &accepted_owner, (vfg_current ? &vfg : nullptr),
                                (limit_current ? &vfg_output_limit : nullptr), (fsr_current ? &fsr_limit : nullptr),
                                 (pacing_current ? &vfg_pacing : nullptr), (dynamic_current ? &vfg_dynamic : nullptr));
  if (!matched) return;
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  if (module != nullptr && module->accepted_output_dxgi != nullptr) {
    // Bind only; the frontend worker reads its own SDK proxy after this returns.
    module->accepted_output_dxgi(source->application, window, source->buffer_generation, accepted_owner, nullptr);
  }
}

inline constexpr wchar_t INDEPENDENT_XEFG_DX12_DLL[] = L"libxess_fg.dll";
inline constexpr wchar_t INDEPENDENT_XELL_DX12_DLL[] = L"libxell.dll";

static std::shared_mutex standalone_xefg_retirement_mutex;
struct StandaloneXeFGRetirement {
  void* owner = nullptr;
  HWND window = nullptr;
  temporal_backend::standalone_xefg_present::RetirementScope scope;
  bool checking = false;
  bool automatic = false;
};
static std::vector<StandaloneXeFGRetirement> standalone_xefg_retirements;
static PTP_TIMER standalone_xefg_retirement_timer = nullptr;
static bool standalone_xefg_retirement_armed = false;

inline bool RetryStandaloneXeFGRetirements(bool automatic_only = false);
inline void CALLBACK PollStandaloneXeFGRetirements(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) noexcept;

// A replacement worker can finish after the game stops calling this window.
// Poll only DX11 operations in progress. A proxy lifetime notification may run
// from inside the final SDK Release, so it is not an async image-unload signal.
inline void ArmStandaloneXeFGRetirementLocked() noexcept {
  if (standalone_xefg_retirement_armed
      || !std::ranges::any_of(standalone_xefg_retirements, &StandaloneXeFGRetirement::automatic)) return;
  if (standalone_xefg_retirement_timer == nullptr) {
    if (!fg::PinRuntimeCallback()) return;
    standalone_xefg_retirement_timer = CreateThreadpoolTimer(&PollStandaloneXeFGRetirements, nullptr, nullptr);
    if (standalone_xefg_retirement_timer == nullptr) return;
  }
  constexpr int64_t delay = -25 * 10'000;  // Relative, in 100 ns units.
  const auto ticks = static_cast<uint64_t>(delay);
  FILETIME due{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
  standalone_xefg_retirement_armed = true;
  SetThreadpoolTimer(standalone_xefg_retirement_timer, &due, 0, 0);
}

inline void RetainStandaloneXeFGRetirement(void* owner, xefg_swapchain_result_t result, void* window) noexcept {
  const auto* candidate = static_cast<const temporal_backend::standalone_xefg_present::Owner*>(owner);
  const bool automatic = candidate->handoff != nullptr && candidate->handoff->setup.managed_dx11_bridge
      && result == XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
  std::unique_lock lock(standalone_xefg_retirement_mutex);
  const auto entry = std::ranges::find(standalone_xefg_retirements, owner, &StandaloneXeFGRetirement::owner);
  if (entry == standalone_xefg_retirements.end()) {
    standalone_xefg_retirements.push_back({.owner = owner, .window = static_cast<HWND>(window),
                                          .scope = candidate->retirement_scope, .automatic = automatic});
  } else {
    entry->automatic = automatic;
  }
  ArmStandaloneXeFGRetirementLocked();
}

inline auto PendingStandaloneXeFGWindowRetirement(HWND window) {
  using Scope = temporal_backend::standalone_xefg_present::RetirementScope;
  std::shared_lock lock(standalone_xefg_retirement_mutex);
  auto scope = Scope::NONE;
  for (const auto& retirement : standalone_xefg_retirements) {
    if (retirement.window != window) continue;
    if (retirement.scope == Scope::WINDOW) return Scope::WINDOW;
    scope = retirement.scope;
  }
  return scope;
}

inline void ReleaseRestoredStandaloneXeFGImages() noexcept {
  if (!native_game_xefg::active && !temporal_backend::standalone_xefg::compatibility::HasUnrestoredImage()) fg::xefg::ReleaseStandaloneImages();
}

inline bool RetryStandaloneXeFGRetirements(bool automatic_only) {
  std::vector<void*> retiring;
  {
    std::unique_lock lock(standalone_xefg_retirement_mutex);
    retiring.reserve(standalone_xefg_retirements.size());
    for (auto& entry : standalone_xefg_retirements) {
      if (entry.checking || (automatic_only && !entry.automatic)) continue;
      entry.checking = true;
      retiring.push_back(entry.owner);
    }
  }
  for (auto* owner : retiring) {
    // Leave the HWND reserved while TryDestroy checks the real proxy. It can
    // call the retention callback, so check it outside the registry lock.
    const bool finished = temporal_backend::standalone_xefg_present::TryDestroy(owner, automatic_only);
    if (finished) {
      ReleaseRestoredStandaloneXeFGImages();
    }
    {
      std::unique_lock lock(standalone_xefg_retirement_mutex);
      const auto entry = std::ranges::find(standalone_xefg_retirements, owner, &StandaloneXeFGRetirement::owner);
      if (finished) {
        standalone_xefg_retirements.erase(entry);
      } else {
        entry->checking = false;
      }
    }
  }
  std::shared_lock lock(standalone_xefg_retirement_mutex);
  return standalone_xefg_retirements.empty();
}

inline void CALLBACK PollStandaloneXeFGRetirements(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) noexcept {
  try {
    RetryStandaloneXeFGRetirements(true);
  } catch (...) {
    // Factory recovery can still retry a registered owner after an allocation failure.
  }
  std::unique_lock lock(standalone_xefg_retirement_mutex);
  standalone_xefg_retirement_armed = false;
  ArmStandaloneXeFGRetirementLocked();
}

inline auto RecheckStandaloneXeFGWindowRetirement(HWND window) {
  using Scope = temporal_backend::standalone_xefg_present::RetirementScope;
  const auto pending = PendingStandaloneXeFGWindowRetirement(window);
  if (pending == Scope::NONE) return pending;
  RetryStandaloneXeFGRetirements();
  const auto remaining = PendingStandaloneXeFGWindowRetirement(window);
  // The call already encountered an external refusal. Even if that SDK-only
  // retirement just finished, keep this creation with the original factory.
  return (remaining == Scope::NONE && pending == Scope::SDK_ONLY ? pending : remaining);
}

inline void ResolveStandaloneXeFGInputs(const temporal_backend::WindowFrameDx12* frame, IDXGISwapChain4*,
    temporal_backend::standalone_xefg_present::FrameInputs* inputs, void*) noexcept {
  using namespace temporal_backend;
  try {
    if (frame == nullptr || inputs == nullptr || frame->media.identified || !inputs->complete_base_known) return;
    const auto actual_owner = standalone_xefg_frontend.load(std::memory_order_acquire);
    if (actual_owner == 0) return;
    RuntimeLock lock(runtime_mutex);
    const auto stream = std::ranges::find_if(present_streams, [&](const auto& item) {
      return item.second.temporal_frontend == actual_owner && item.second.temporal_epoch == frame->source_epoch
          && item.second.temporal_source.pair.current.source.sequence == frame->source_sequence;
    });
    if (stream == present_streams.end()) return;
    auto& state = stream->second;
    if (frame->nr_edited && state.temporal_delivery.edited && state.temporal_color_version == frame->color_version) {
      inputs->nr_workload = state.temporal_delivery.nr_workload;
    }
    const auto color = inputs->complete_base.texture->GetDesc();
    const auto& visible = state.temporal_source.pair.current.region;
    // SourceSize is in application pixels. The same normalized view maps
    // to the low-resolution guides and the post-VSR complete base.
    const auto raster = state.temporal_video_input;
    const auto width = raster.width ? raster.width : color.Width;
    const auto height = raster.height ? raster.height : color.Height;
    if (color.Width == 0 || color.Width > UINT32_MAX || color.Height == 0
        || visible.width == 0 || visible.height == 0 || uint64_t(visible.x) + visible.width > width
        || uint64_t(visible.y) + visible.height > height) return;
    const auto map_rectangle = [&](auto* resource) {
      if (resource->texture == nullptr) return true;
      const auto size = resource->texture->GetDesc();
      if (size.Width > UINT32_MAX) return false;
      const uint64_t left = uint64_t(visible.x) * size.Width, right = (uint64_t(visible.x) + visible.width) * size.Width;
      const uint64_t top = uint64_t(visible.y) * size.Height, bottom = (uint64_t(visible.y) + visible.height) * size.Height;
      if (left % width != 0 || right % width != 0
          || top % height != 0 || bottom % height != 0 || left == right || top == bottom) return false;
      resource->offset = {static_cast<uint32_t>(left / width), static_cast<uint32_t>(top / height)};
      resource->extent = {static_cast<uint32_t>((right - left) / width),
                          static_cast<uint32_t>((bottom - top) / height)};
      return true;
    };
    // The SDK interpolates only the common active region. Each texture's
    // mapping must land on exact texel boundaries.
    const auto map_inputs = [&] {
      return map_rectangle(&inputs->motion) && map_rectangle(&inputs->depth)
          && map_rectangle(&inputs->hudless) && map_rectangle(&inputs->ui) && map_rectangle(&inputs->complete_base);
    };
    const auto matches = [&](const client::Delivery& delivery) {
      return delivery.HasGuides(frame->source_epoch, frame->source_sequence) && delivery.context != nullptr
             && delivery.guides.motion == frame->motion && delivery.guides.depth == frame->depth;
    };
    const auto& standalone = state.standalone_guides;
    const auto& input = state.native_input;
    const bool converted = input.Matches(actual_owner, frame->source_epoch, frame->source_sequence);
    // Video SR processed the complete frame. Even at 1:1, the game's
    // separate color layers no longer match it. Keep motion and depth.
    if (converted && !raster.width) {
      // A mismatched optional layer would invalidate the complete SDK
      // submission, including an otherwise valid native motion/depth pair.
      const auto use = [&](const native_fg_input::Image& image, auto* resource) {
        if (image.FitsLayer(color)) {
          resource->texture = image.texture.Get();
          resource->state = image.state;
        }
      };
      // Keep the scene and premultiplied game UI in the same color edit.
      // A separate overlay already supplied by the presenter owns its own UI.
      if (!inputs->ui.texture) {
        use(frame->nr_edited ? input.edited_hudless : input.hudless, &inputs->hudless);
        use(frame->nr_edited && inputs->hudless.texture ? input.edited_ui : input.ui, &inputs->ui);
      }
    }
    const auto& delivery = (!converted && matches(state.temporal_delivery) ? state.temporal_delivery : standalone);
    const bool shared_estimate = matches(delivery) && delivery.depth_policy && !delivery.native_depth;
    const bool legacy_estimate = !standalone.depth_policy && standalone.standalone_estimate_requested
        && standalone.HasGuides(frame->source_epoch, frame->source_sequence)
        && standalone.standalone_estimate.motion == frame->motion && standalone.standalone_estimate.depth == frame->depth;
    const bool shared_depth_with_native_motion = shared_estimate && delivery.motion_source == MotionSourceDx12::NATIVE;
    const auto& pair = state.temporal_source.pair;
    if (shared_estimate && (frame->motion == nullptr || frame->depth == nullptr || !delivery.guides.motion_ready
        || !delivery.guides.depth_ready || !pair.continuous || pair.previous.source.sequence == 0
        || (delivery.standalone_depth_fence == nullptr) != (delivery.standalone_depth_value == 0))) return;
    if (!shared_depth_with_native_motion && (shared_estimate || legacy_estimate)) {
      const auto& estimated = (shared_estimate ? delivery : standalone);
      // The producer resolves missing pixels to a whole-domain plane before the Tag list can read it.
      const bool has_pair = frame->motion != nullptr && frame->depth != nullptr;
      const auto reference_sequence = (shared_estimate ? pair.previous.source.sequence
                                                       : estimated.standalone_estimate.reference_sequence);
      if (shared_estimate && estimated.motion_source != MotionSourceDx12::AMD_ESTIMATED
          && estimated.motion_source != MotionSourceDx12::NV_ESTIMATED) return;
      const auto projection = standalone_xefg_camera::VirtualCamera::Projection(visible.width, visible.height);
      if (has_pair) {
        const auto motion = frame->motion->GetDesc();
        const auto depth = frame->depth->GetDesc();
        if (motion.Width != width || motion.Height != height
            || depth.Width != width || depth.Height != height
            || reference_sequence == 0 || !map_inputs()) return;
        inputs->guides_fence = estimated.fence.Get();
        inputs->guides_value = estimated.value;
        inputs->depth.producer_fence = estimated.standalone_depth_fence.Get();
        inputs->depth.producer_value = estimated.standalone_depth_value;
        inputs->early_guides = estimated.xefg_snapshot;
        inputs->estimate_reference_sequence = reference_sequence;
        if (shared_estimate) {
          inputs->shared_depth_policy = estimated.depth_policy;
        }
      }
      std::ranges::copy(standalone_xefg_camera::VirtualCamera::VIEW, inputs->camera.view);
      std::ranges::copy(projection, inputs->camera.projection);
      // Use zero SDK offsets for estimates on the presented scene raster.
      // Native motion keeps its own phase contract.
      inputs->camera.jitter_pixels = std::array{0.f, 0.f};
      inputs->camera.domain = standalone_xefg::CameraDomain::ESTIMATED_GUIDES;
      inputs->camera.available = true;
      inputs->camera_read.stage = CameraReadStageDx12::READY;
      inputs->motion.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      inputs->depth.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      // XeFG takes displacements in pixels of the motion texture, even
      // for a smaller active rectangle or a higher-resolution color.
      inputs->motion_scale_x = static_cast<float>(width);
      inputs->motion_scale_y = static_cast<float>(height);
      return;
    }
    if (frame->motion == nullptr || frame->depth == nullptr) return;
    if (!matches(delivery)) return;
    const auto& module = *delivery.context->module;
    auto* const producer = delivery.context->native;
    // Take provenance from the delivery the window actually selected,
    // including the shared NR bridge. A reused texture or ring slot is
    // insufficient to identify an earlier readback's source frame.
    state.standalone_depth_sources[frame->source_sequence % state.standalone_depth_sources.size()] = {
        .frame = {frame->source_epoch, frame->source_sequence},
        .producer = producer,
        .resource = (delivery.native_depth ? delivery.native_depth_source : 0)};
    inputs->guides_fence = delivery.fence.Get();
    inputs->guides_value = delivery.value;
    namespace camera_source = standalone_camera_source;
    const auto& explicit_delivery = state.standalone_explicit_camera;
    const auto& explicit_receipt = explicit_delivery.camera;
    const bool explicit_camera = explicit_receipt && explicit_receipt->confirmed
        && explicit_receipt->constants && !explicit_receipt->pending_write
        && explicit_receipt->configuration == configuration_generation.load(std::memory_order_relaxed)
        && explicit_delivery.frame == standalone_xefg_camera::FrameId{frame->source_epoch, frame->source_sequence}
        && explicit_delivery.fence == delivery.fence.Get() && explicit_delivery.value == delivery.value
        && delivery.motion_source == MotionSourceDx12::NATIVE
        && explicit_delivery.native_motion != 0 && explicit_delivery.native_motion == delivery.native_motion_source
        && (shared_depth_with_native_motion || (delivery.native_depth && delivery.native_depth_convention_known
            && explicit_delivery.native_depth != 0 && explicit_delivery.native_depth == delivery.native_depth_source
            && delivery.native_depth_inverted == explicit_receipt->constants->depth_inverted));
    if (state.standalone_camera_samples_epoch != frame->source_epoch) {
      state.standalone_camera_samples_epoch = frame->source_epoch;
      state.standalone_camera_samples_sequence = 0;
    }
    if (!explicit_camera && !delivery.context->native_only && module.read_camera_samples != nullptr) {
      CameraSamplesDx12 completed;
      if (module.read_camera_samples(producer, frame->source_epoch, frame->source_sequence, &completed)
          && completed.current.epoch == frame->source_epoch && completed.previous.epoch == frame->source_epoch
          && completed.current.sequence > state.standalone_camera_samples_sequence
          && completed.current.depth == CameraSampleDepthDx12::NATIVE_DEVICE
          && completed.previous.depth == CameraSampleDepthDx12::NATIVE_DEVICE) {
        state.standalone_camera_samples_sequence = completed.current.sequence;
        const auto& previous = state.standalone_camera_frames[completed.previous.sequence % state.standalone_camera_frames.size()];
        const auto& current = state.standalone_camera_frames[completed.current.sequence % state.standalone_camera_frames.size()];
        const auto matches_depth = [&](const camera_source::FrameView& view) {
          const auto& depth = state.standalone_depth_sources[view.frame.sequence % state.standalone_depth_sources.size()];
          return depth.frame == view.frame && depth.producer == producer && depth.resource != 0
              && depth.resource == StandaloneDepthIdentity(view.surface.depth_resource);
        };
        if (previous && current && previous->frame == standalone_xefg_camera::FrameId{completed.previous.epoch, completed.previous.sequence}
            && current->frame == standalone_xefg_camera::FrameId{completed.current.epoch, completed.current.sequence}
            && matches_depth(*previous) && matches_depth(*current)) {
          std::array<standalone_xefg_camera::Sample, CAMERA_SAMPLE_COUNT_DX12> samples;
          static_assert(sizeof(samples) == sizeof(completed.samples));
          std::memcpy(samples.data(), completed.samples, sizeof(samples));
          for (auto& sample : samples) {
            sample.current_depth = (completed.current.native_depth_inverted ? sample.current_depth : 1.f - sample.current_depth);
            sample.previous_depth = (completed.previous.native_depth_inverted ? sample.previous_depth : 1.f - sample.previous_depth);
          }
          camera_source::observer.ValidateCompleted({.previous = *previous, .current = *current,
              .samples = samples, .raw_native_depth = true});
        }
      }
    }
    const auto& current_view = state.standalone_camera_frames[frame->source_sequence % state.standalone_camera_frames.size()];
    if (!explicit_camera && current_view
        && current_view->frame == standalone_xefg_camera::FrameId{frame->source_epoch, frame->source_sequence}) {
      state.standalone_camera = camera_source::observer.FreezeSnapshot(*current_view);
    }
    CameraEstimateDx12 camera;
    bool camera_ready = false;
    const bool observed_camera = !explicit_camera && state.standalone_camera
        && state.standalone_camera->frame.frame == standalone_xefg_camera::FrameId{frame->source_epoch, frame->source_sequence}
        && (shared_depth_with_native_motion
            ? current_view && state.standalone_camera->frame == *current_view
            : delivery.native_depth && delivery.native_depth_convention_known
                && delivery.native_depth_source == StandaloneDepthIdentity(state.standalone_camera->frame.surface.depth_resource)
                && delivery.native_depth_inverted
                    == (state.standalone_camera->depth_direction == camera_source::DepthDirection::REVERSED));
    if (explicit_camera || observed_camera) {
      const auto& view = (explicit_camera ? explicit_receipt->constants->view : state.standalone_camera->view);
      const auto& projection = (explicit_camera ? explicit_receipt->constants->projection : state.standalone_camera->projection);
      std::ranges::copy(view, camera.view);
      std::ranges::copy(projection, camera.projection);
      const bool inverted = (explicit_camera ? explicit_receipt->constants->depth_inverted
          : state.standalone_camera->depth_direction == camera_source::DepthDirection::REVERSED);
      if (!inverted) {
        // The guide output is near-one; use the matching reverse-Z projection.
        for (size_t row = 0; row < 4; ++row) {
          camera.projection[4 * row + 2] = camera.projection[4 * row + 3] - camera.projection[4 * row + 2];
        }
      }
      camera.epoch = frame->source_epoch;
      camera.sequence = frame->source_sequence;
      const auto& visible = state.temporal_source.pair.current.region;
      camera.visible_x = visible.x;
      camera.visible_y = visible.y;
      camera.visible_width = visible.width;
      camera.visible_height = visible.height;
      camera.reset_history = explicit_camera && explicit_receipt->constants->reset;
      inputs->camera_read.stage = CameraReadStageDx12::READY;
      camera_ready = true;
    } else if (delivery.HasNativePair(frame->source_epoch, frame->source_sequence)) {
      // An opportunistic fit can arrive for just one frame. Switching to
      // that pose and back resets interpolation twice. Full SR pairs carry
      // screen-space displacement and phase, so stay in one camera domain
      // until an authored or CPU-validated scene camera is available.
      std::ranges::copy(standalone_xefg_camera::VirtualCamera::VIEW, camera.view);
      std::ranges::copy(standalone_xefg_camera::VirtualCamera::Projection(visible.width, visible.height),
                        camera.projection);
      camera.epoch = frame->source_epoch;
      camera.sequence = frame->source_sequence;
      camera.visible_x = visible.x;
      camera.visible_y = visible.y;
      camera.visible_width = visible.width;
      camera.visible_height = visible.height;
      camera.reset_history = delivery.reset;
      inputs->camera_read.stage = CameraReadStageDx12::DISABLED;
      inputs->camera.domain = standalone_xefg::CameraDomain::SR_APPROXIMATION;
      camera_ready = true;
    } else if (shared_depth_with_native_motion || (delivery.native_depth && !delivery.native_depth_convention_known)) {
      // Synthetic D cannot calibrate the real camera paired with native motion.
      inputs->camera_read.stage = CameraReadStageDx12::CPU_SOURCE_UNAVAILABLE;
    } else if (module.read_camera_with_device_depth != nullptr) {
      camera_ready = module.read_camera_with_device_depth(producer, frame->source_epoch, frame->source_sequence,
          &camera, &inputs->camera_read, &inputs->depth_map);
    } else if (module.read_camera_with_status != nullptr) {
      camera_ready = module.read_camera_with_status(producer, frame->source_epoch, frame->source_sequence,
                                                    &camera, &inputs->camera_read);
    } else if (module.read_camera != nullptr) {
      camera_ready = module.read_camera(producer, frame->source_epoch, frame->source_sequence, &camera);
    }
    if (!camera_ready || camera.epoch != frame->source_epoch || camera.sequence != frame->source_sequence) return;
    const auto motion = frame->motion->GetDesc();
    const auto depth = frame->depth->GetDesc();
    if (camera.visible_x != visible.x || camera.visible_y != visible.y || camera.visible_width != visible.width
        || camera.visible_height != visible.height || motion.Width != depth.Width || motion.Height != depth.Height
        || !map_inputs()) return;
    std::optional<std::array<float, 2>> jitter;
    if (explicit_camera) {
      jitter = std::array{explicit_receipt->constants->jitter_x, explicit_receipt->constants->jitter_y};
    } else if (delivery.native_pair_capture != 0) {
      jitter = delivery.native_jitter_pixels;
    } else if (current_view && current_view->frame == standalone_xefg_camera::FrameId{camera.epoch, camera.sequence}
               && current_view->jitter_ndc && (shared_depth_with_native_motion
                   || (delivery.native_depth && delivery.native_depth_source != 0
                       && delivery.native_depth_source == StandaloneDepthIdentity(current_view->surface.depth_resource)))) {
      const auto& view = *current_view;
      jitter = std::array{.5f * (*view.jitter_ndc)[0] * view.surface.viewport.width,
                          -.5f * (*view.jitter_ndc)[1] * view.surface.viewport.height};
    }
    if (jitter && std::ranges::any_of(*jitter, [](float value) { return !std::isfinite(value) || std::abs(value) > .5f; })) return;
    if (shared_depth_with_native_motion) {
      const auto depth_scale = standalone_xefg_camera::internal::RelativeDeviceDepthScale(camera.projection);
      if (!jitter || !depth_scale) return;
      inputs->shared_depth_policy = delivery.depth_policy;
      inputs->relative_depth_device_scale = *depth_scale;
      inputs->depth.producer_fence = delivery.standalone_depth_fence.Get();
      inputs->depth.producer_value = delivery.standalone_depth_value;
      inputs->estimate_reference_sequence = pair.previous.source.sequence;
    }
    std::copy(std::begin(camera.view), std::end(camera.view), std::begin(inputs->camera.view));
    std::copy(std::begin(camera.projection), std::end(camera.projection), std::begin(inputs->camera.projection));
    inputs->camera.jitter_pixels = jitter;
    inputs->camera.available = true;
    inputs->camera.reset_history = camera.reset_history;
    inputs->motion.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    inputs->depth.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    inputs->motion_scale_x = static_cast<float>(motion.Width);
    inputs->motion_scale_y = static_cast<float>(motion.Height);
    // Use the same owner as the game sleep hook. Editing the next engine in
    // the menu must not transfer a running window's low-latency token.
    if (converted && !sl_game::output_reflex.load(std::memory_order_acquire)
        && input.lease.source == fg::input::Source::DLSS_G
        && fg::native_reflex::active.load(std::memory_order_acquire) && input.lease == fg::input::route.Current()) {
      inputs->reflex_input = input.lease;
      inputs->reflex_token = static_cast<uint32_t>(input.token);
    }
    if (explicit_camera) {
      static std::atomic_bool logged_streamline_camera = false;
      if (!logged_streamline_camera.exchange(true)) {
        Log(reshade::log::level::info, "Independent XeFG accepted Streamline camera: viewport="
            + std::to_string(explicit_receipt->viewport) + " token_frame=" + std::to_string(explicit_receipt->frame)
            + " source_epoch=" + std::to_string(frame->source_epoch)
            + " source_sequence=" + std::to_string(frame->source_sequence));
      }
    }
  } catch (...) {
    return;
  }
}
inline temporal_backend::dynamic_fg::Options ConfiguredXeFGDynamic() noexcept {
  return {.enabled = independent_xefg_dynamic.load(std::memory_order_relaxed) != 0,
          .maximum = independent_xefg_dynamic_maximum.load(std::memory_order_relaxed),
          .target_fps = independent_fg_dynamic_target_fps.load(std::memory_order_relaxed),
          .target_as_limit = independent_xefg_dynamic_target_limit.load(std::memory_order_relaxed) != 0};
}

inline temporal_backend::standalone_xefg::Settings RequestedStandaloneXeFGSettings(void* context = nullptr) noexcept {
  using temporal_backend::standalone_xefg::PacingMode;
  if (context != nullptr) {
    const auto& options = static_cast<temporal_backend::standalone_xefg_present::Owner*>(context)->options;
    if (options.require_streamline) {
      auto settings = options.settings;
      if (options.live_multiplier) settings.interpolations = dlss_mfg_multiplier.load(std::memory_order_relaxed) - 1;
      return settings;
    }
  }
  const auto dynamic = ConfiguredXeFGDynamic();
  const auto cap = ConfiguredIndependentFgOutputFps();
  const auto legacy = ConfiguredXeLLOutputFps();
  return {.interpolations = ui::independent_fg_panel::NormalizeSavedXeFGInterpolationCount(
              xefg_interpolations.load(std::memory_order_relaxed)),
          .xell_minimum_interval_us = (legacy == 0 ? 0u : std::max(1u, 1'000'000u / legacy)),
          .pacing_mode = static_cast<PacingMode>(standalone_xefg_high_multiplier_pacing.load(std::memory_order_relaxed)),
          .output_fps = cap, .dynamic = dynamic};
}

inline void RememberStandaloneXeFGSettings(void* context) noexcept {
  GuardHook([&] {
    const auto frontend = standalone_xefg_frontend.load(std::memory_order_acquire);
    if (frontend == 0) return;
    auto facts = temporal_backend::standalone_xefg_present::QueryDiagnostics(context);
    RuntimeLock lock(runtime_mutex);
    if (standalone_xefg_frontend.load(std::memory_order_acquire) != frontend) return;
    // Pausing interpolation does not detach this window's Intel presenter.
    const auto current = std::ranges::find_if(present_streams, [frontend](const auto& item) {
      return item.second.temporal_registered_frontend == frontend
             && (item.second.temporal_fg_ui.installed_engine == ui::independent_fg_panel::Engine::INTEL_XEFG
                 || item.second.temporal_fg_ui.installed_engine == ui::independent_fg_panel::Engine::NVIDIA_DLSS_MFG);
    });
    if (current != present_streams.end()) {
      auto& stream = current->second;
      using temporal_backend::PacingOwner;
      if (!stream.temporal_fg_owner) facts.pacing_owner = PacingOwner::UNCONFIRMED;
      if (facts.tensor_active && !std::exchange(stream.temporal_xefg_tensor_logged, true)) {
        Log(reshade::log::level::info, "Independent XeFG submitted Tensor Core kernels");
      }
      if (facts.pacing_owner == PacingOwner::STREAMLINE && !std::exchange(stream.temporal_xefg_streamline_logged, true)) {
        Log(reshade::log::level::info, "Independent XeFG confirmed a Streamline group with XeFG interpolation");
      }
      if (facts.pacing_owner == PacingOwner::UNCONFIRMED && stream.temporal_xefg_ui
          && stream.temporal_xefg_ui->pacing_owner != PacingOwner::UNCONFIRMED) {
        ++stream.temporal_fg_pacing_reset;
      }
      const bool dynamic_requested = stream.temporal_fg_owner && !stream.temporal_fg_ui.dlss
          && independent_xefg_dynamic.load(std::memory_order_relaxed) != 0;
      const bool was_dynamic = std::exchange(stream.temporal_fg_variable, dynamic_requested);
      if (dynamic_requested) {
        const auto& measured = facts.dynamic;
        const auto now = SteadyNowNs();
        const bool available = measured.intent != 0 && measured.window_serial != 0 && measured.physical_fps > 0.
            && measured.multiplier_observed >= 1. && measured.window_begin_ns > 0
            && measured.window_end_ns > measured.window_begin_ns && measured.window_end_ns <= now;
        output_framerate::PublishIndependentVariable(stream.application_output, now, output_framerate::Snapshot{
            .available = available, .reason = (available ? output_framerate::Reason::kREADY : output_framerate::Reason::kWARMUP),
            .source = (measured.evidence == temporal_backend::dynamic_fg::Evidence::STREAMLINE_REPORTED
                ? output_framerate::Source::INDEPENDENT_STREAMLINE : output_framerate::Source::INDEPENDENT_PHYSICAL),
            .source_generation = stream.temporal_fg_cadence.application_generation,
            .configuration_generation = measured.intent, .window_serial = measured.window_serial,
            .window_begin_ns = measured.window_begin_ns, .window_end_ns = measured.window_end_ns,
            .fps = measured.physical_fps, .fps_mad = measured.proxy_error, .requested_multiplier = measured.desired,
            .observed_multiplier = measured.multiplier_observed, .dynamic = true,
            .maximum_multiplier = independent_xefg_dynamic_maximum.load(std::memory_order_relaxed),
            .multiplier_variable = true, .split_available = available, .split_fps = measured.split_fps,
            .rate_multiplier = measured.multiplier_observed, .rate_comparable = available});
      } else if (was_dynamic) {
        output_framerate::PublishIndependentVariable(stream.application_output, 0);
      }
      stream.temporal_xefg_ui = std::move(facts);
    }
  });
}

enum class StandaloneXeFGHandoff { NONE, DX12, DX11, DX11_LEGACY };

class NexusStreamlineSession final : public temporal_backend::standalone_xefg::streamline::Session,
                                     public std::enable_shared_from_this<NexusStreamlineSession> {
 public:
  NexusStreamlineSession(std::filesystem::path directory, bool native_inference, bool device_scoped, bool allow_game)
      : Session(allow_game && !native_inference), directory_(std::move(directory)), native_inference_(native_inference),
        device_scoped_(device_scoped), allow_game_(allow_game) {}

  static std::shared_ptr<NexusStreamlineSession> Acquire(const std::filesystem::path& directory,
      ID3D12CommandQueue* queue, bool native_inference, bool device_scoped, bool allow_game) {
    if (queue && !HoldingRuntimeLock()) {
      if (device_scoped) {
        renodx::utils::directx::NativeFromReShadeProxy(&queue);
      }
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      if (queue && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device)))) {
        // A delayed VFG read may now be complete. Close uses runtime_mutex
        // itself and must not be initiated from device destruction.
        if (!shutting_down.load(std::memory_order_acquire) && hooks_enabled.load(std::memory_order_acquire)) {
          temporal_backend::standalone_vfg::Window::TryRetireStreamline(device.Get());
        }
        if (device_scoped) {
          RuntimeLock lock(runtime_mutex);
          if (idle_ && idle_->host.UsesNgxDevice(device.Get()) && native_inference == idle_->native_inference_
              && directory == idle_->directory_ && allow_game == idle_->allow_game_) {
            return std::static_pointer_cast<NexusStreamlineSession>(std::move(std::exchange(idle_, nullptr)->keep_alive_));
          }
        }
      }
    }
    return std::make_shared<NexusStreamlineSession>(directory, native_inference, device_scoped, allow_game);
  }

  static void EndDevice(ID3D12Device* device) noexcept {
    if (!device || HoldingRuntimeLock()) return;
    std::shared_ptr<Session> retired;
    {
      RuntimeLock lock(runtime_mutex);
      if (!idle_ || !idle_->host.UsesNgxDevice(device)) return;
      retired = std::move(std::exchange(idle_, nullptr)->keep_alive_);
    }
    if (FAILED(retired->Session::Close())) Log(reshade::log::level::error, "Streamline device shutdown failed");
  }

  HRESULT Create(IDXGIFactory2* factory, IUnknown* queue, HWND window, const DXGI_SWAP_CHAIN_DESC1* description,
                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* restrict_output,
                 IDXGISwapChain1** output) noexcept override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (!hooks_enabled.load(std::memory_order_acquire) || HoldingRuntimeLock()) return DXGI_ERROR_UNSUPPORTED;
    try {
      // Upgrade the physical factory only. ReShade still owns its application
      // interfaces and the game continues to present to the Nexus front end.
      renodx::utils::directx::NativeFromReShadeProxy(&queue);
      renodx::utils::directx::NativeFromReShadeProxy(&factory);
      Microsoft::WRL::ComPtr<ID3D12CommandQueue> display;
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      if (queue == nullptr || FAILED(queue->QueryInterface(IID_PPV_ARGS(&display)))
          || FAILED(display->GetDevice(IID_PPV_ARGS(&device)))) return DXGI_ERROR_UNSUPPORTED;
      Microsoft::WRL::ComPtr<ID3D12Device> recording;
      // All inference models initialize the same NGX core. A second device
      // face here lets private slShutdown invalidate the game's live handles.
      if (temporal_backend::sl_game::Lookup(temporal_backend::sl_game::COMMON)) {
        // ReShade D3D12Device registers the live application view on its
        // physical device. Confirm the association on this queue, not by GPU LUID.
        static constexpr GUID proxy_id{0x2523aff4, 0x978b, 0x4939, {0xba, 0x16, 0x8e, 0xe8, 0x76, 0xa4, 0xcb, 0x2a}};
        ID3D12Device* view = nullptr;
        UINT bytes = sizeof(view);
        if (device->GetPrivateData(proxy_id, &bytes, &view) == S_OK && bytes == sizeof(view) && view != nullptr) {
          auto* actual = view;
          if (renodx::utils::directx::NativeFromReShadeProxy(&actual) && actual == device.Get()) recording = view;
        }
      }
      if (!provider.Initialize(recording ? recording.Get() : device.Get(), +[](IUnknown* object) noexcept -> const void* {
               return renodx::utils::directx::NativeIdentity(object);
             }, native_inference_)) return DXGI_ERROR_UNSUPPORTED;
      Microsoft::WRL::ComPtr<IDXGISwapChain1> proxy;
      {
        // SL creates its own presentation queue on the recording device.
        // DXGI must retain the physical queue across Present, not a wrapper.
        temporal_dxgi::InternalCreationScope creation(restrict_output, recording ? +[](IUnknown* value) noexcept {
          const bool mapped = renodx::utils::directx::NativeFromReShadeProxy(&value);
#if defined(NR_NEXUS_DEV_CONTROL)
          if (mapped) Log(reshade::log::level::info, "DLSS MFG: bound physical presentation queue");
#else
          (void)mapped;
#endif
          return value;
        } : nullptr);
        sl::PFun_LogMessageCallback* report = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
        report = +[](sl::LogType level, const char* message) {
          if (message == nullptr) return;
          static std::atomic_uint32_t info{0}, problems{0};
          const bool detail = level == sl::LogType::eInfo;
          if ((detail ? info : problems).fetch_add(1, std::memory_order_relaxed) >= 128) return;
          Log(detail ? reshade::log::level::info : reshade::log::level::warning,
              std::string("Streamline output: ") + message);
        };
#endif
        const auto result = host.Initialized()
            ? host.Recreate(factory, queue, window, description, fullscreen, restrict_output, &proxy)
            : host.Create(directory_, factory, queue, window, description, fullscreen, restrict_output, &proxy,
                  report, allow_game_, recording.Get(), allow_game_ ? &fg::native_options::PrepareOutputReflex : nullptr,
                  sr::video::Requested() ? directory_.parent_path() : std::filesystem::path{});
        if (FAILED(result)) {
#if defined(NR_NEXUS_DEV_CONTROL)
          Log(reshade::log::level::warning, std::string("Streamline output creation failed at ")
              + host.LastStage() + " sl=" + std::to_string(static_cast<int>(host.LastResult()))
              + " hr=" + std::to_string(static_cast<int>(result)));
#endif
          return result;
        }
      }
      // slSetD3DDevice loads the NGX core. No feature has been enabled yet.
      // Publish the chain only if the existing NGX interception can route
      // Create, Evaluate and Release for this exact module.
      const auto module = GetModuleHandleW(L"_nvngx.dll");
      if (module == nullptr) return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
      std::wstring path(32768, L'\0');
      const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
      if (length == 0 || length >= path.size()) return E_FAIL;
      path.resize(length);
      {
        RuntimeLock lock(runtime_mutex);
        if (shutting_down.load(std::memory_order_acquire) || !hooks_enabled.load(std::memory_order_acquire)) return E_ABORT;
        SweepNgxSlots(kNgx12Slots);
        int slot = -1;
        if (FindNgxSlot(kNgx12Slots, module, &slot)) {
          if (slot < 0 || !TryHookNgxModule(module, slot, hooked_ngx_module == nullptr, path)) return E_NOINTERFACE;
          ngx_any_hooked.store(true, std::memory_order_relaxed);
        } else {
          const auto it = std::find(std::begin(ngx_slot_module), std::end(ngx_slot_module), module);
          if (it == std::end(ngx_slot_module)) return E_NOINTERFACE;
          slot = static_cast<int>(it - std::begin(ngx_slot_module));
        }
        const auto& real = ngx_slot_real[slot];
        if (real.create == nullptr || real.release == nullptr || real.evaluate == nullptr) return E_NOINTERFACE;
        provider.BindCoreSlot(slot);
      }
      *output = proxy.Detach();
      attached_ = true;
      return S_OK;
    } catch (...) {
      return E_FAIL;
    }
  }

  // runtime_mutex protects this lease. Private slShutdown tears down the
  // process NGX core, including DLSS handles still held by the game's SL.
  static bool NeedsGameCoreLocked() noexcept {
    const auto game = temporal_backend::sl_game::game.load(std::memory_order_acquire);
    return game_dlss_releases_in_flight != 0
        || (game && game->images[temporal_backend::sl_game::COMMON] && !create_contracts.empty());
  }

  static std::shared_ptr<Session> TakeRetiring() noexcept {
    if (!retiring_ || NeedsGameCoreLocked()) return {};
    return std::move(std::exchange(retiring_, nullptr)->keep_alive_);
  }

  HRESULT Close() noexcept override {
    if (!host.Initialized()) return Session::Close();
#if defined(NR_NEXUS_DEV_CONTROL)
    GuardHook([] {
      std::vector<submission::RecordingBlocker> blockers;
      const auto proof = TeardownProof(&blockers);
      Log(reshade::log::level::info, std::string("Streamline output close: NR teardown pending=")
          + (teardown_pending.load(std::memory_order_acquire) ? "1" : "0")
          + " proof=" + std::to_string(static_cast<uint32_t>(proof)));
      LogRecordedWorkBlockers("Streamline close", blockers);
    });
#endif
    const auto result = Disable();
    if (FAILED(result)) return result;
    // Retaining NGX for a live game feature must not reserve the retired
    // window's input hook. A later writer may use a different presenter.
    host.DetachOutput();
    // On a physical D3D12 game device the host may span many swapchains.
    // Its raw-device lease cannot keep the ReShade device wrapper alive.
    // Wrapped game SL sessions and private D3D11 bridges shut down below.
    const bool reuse = attached_ && device_scoped_ && host.PrivateOnly() && !Unavailable();
    if (reuse) {
      provider.Close();
      attached_ = false;
    }
    std::unique_lock source_admission(dx12_source_create_admission, std::defer_lock);
    std::optional<ngx_serial::PresentTurn> close_turn;
    if (reuse && ngx12_call_depth == 0 && ngx_serial::depth == 0 && source_admission.try_lock()) {
      close_turn.emplace(true, std::chrono::milliseconds{0});
    }
    bool early_close = false;
    {
      RuntimeTryLock lock(runtime_mutex);
      if (!lock.owns_lock()) {
        // An existing runtime callback may itself be between entering the
        // create hook and taking source admission. Never wait in that order.
        close_turn.reset();
        if (source_admission.owns_lock()) source_admission.unlock();
        lock.lock();
      }
      const bool nr_drain = teardown_pending.load(std::memory_order_acquire) || teardown_owned.load(std::memory_order_acquire);
      const bool nr_core_in_use = parameter_runtime_via_core.load() || std::ranges::any_of(retired_nr_features,
          [](const RetiredNrFeature& feature) { return feature.via_core; });
      const bool nr_lease = nr_drain && nr_core_in_use;
      // An unused private core must shut down with its drained output, not
      // from ReShade's D3D12 device destructor. Keep reuse only while an
      // existing NGX consumer still needs the initialized core.
      early_close = reuse && !nr_drain && close_turn && close_turn->owns()
          && !nr_core_in_use && create_contracts.empty() && game_dlss_releases_in_flight == 0;
      if (reuse && !nr_drain && !early_close) {
        keep_alive_ = weak_from_this().lock();
        if (!keep_alive_) return E_UNEXPECTED;
        idle_ = this;
        return S_OK;
      }
      if (nr_lease || NeedsGameCoreLocked()) {
        // Host::Create already enforces a single live private SL instance.
        keep_alive_ = weak_from_this().lock();
        if (!keep_alive_) return E_UNEXPECTED;
        retiring_ = this;
        Log(reshade::log::level::info, "Streamline output disabled; retaining NGX until NR and game DLSS release their core features");
        return S_OK;
      }
    }
    if (!early_close) {
      close_turn.reset();
      if (source_admission.owns_lock()) source_admission.unlock();
    }
    const auto closed = Session::Close();
    if (early_close) {
      close_turn.reset();
      source_admission.unlock();
      Log(SUCCEEDED(closed) ? reshade::log::level::info : reshade::log::level::error,
          SUCCEEDED(closed) ? "Private Streamline closed at output retirement"
                            : "Private Streamline shutdown failed at output retirement");
    }
    return closed;
  }

  HRESULT Present(IDXGISwapChain4* chain, UINT interval, UINT flags,
                  const temporal_backend::standalone_xefg::streamline::Inputs* inputs,
                  std::span<ID3D12Resource* const> images,
                  temporal_backend::standalone_xefg::streamline::Submission* submission) noexcept override {
    // Streamline records internal copies to its swap-chain buffers. They
    // consume the game frame; they are not new game-side color producers.
    const InjectedCommandScope injected;
    return Session::Present(chain, interval, flags, inputs, images, submission);
  }

 private:
  // The unresolved lease must never invoke driver shutdown from DLL detach.
  inline static NexusStreamlineSession* idle_ = nullptr;
  inline static NexusStreamlineSession* retiring_ = nullptr;
  std::shared_ptr<Session> keep_alive_;
  const std::filesystem::path directory_;
  const bool native_inference_;
  const bool device_scoped_;
  const bool allow_game_;
  bool attached_ = false;
};

inline void FinishStreamlineGameRelease(bool released) noexcept {
  std::shared_ptr<temporal_backend::standalone_xefg::streamline::Session> retiring;
  {
    RuntimeLock lock(runtime_mutex);
    --game_dlss_releases_in_flight;
    if (!released || teardown_pending.load(std::memory_order_acquire)
        || shutting_down.load(std::memory_order_acquire)) return;
    retiring = NexusStreamlineSession::TakeRetiring();
  }
  if (retiring) {
    const auto result = retiring->Session::Close();
    Log(SUCCEEDED(result) ? reshade::log::level::info : reshade::log::level::error,
        SUCCEEDED(result) ? "Streamline output closed after game DLSS" : "Streamline shutdown failed after game DLSS");
  }
}

struct VulkanMfgBindings {
  std::shared_ptr<temporal_backend::standalone_xefg::streamline::Session::OutputEvidence> evidence;
  void* resolve_context = nullptr;
};

template <bool DeviceScoped, temporal_backend::standalone_xefg_present::ResolveInputs Resolve = &ResolveStandaloneXeFGInputs,
          bool VulkanBridge = false>
inline temporal_backend::WindowResult CreateStandaloneDlssMfg(
    const temporal_backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
  using namespace temporal_backend;
  if (info == nullptr || owner == nullptr || output == nullptr || !info->library_path || !info->queue) {
    return WindowResult::INVALID_INPUT;
  }
  *owner = nullptr;
  *output = nullptr;
  try {
    if (!fg::PinRuntimeCallback()) return WindowResult::FAILED;
    auto session = NexusStreamlineSession::Acquire(info->library_path, info->queue, true, DeviceScoped, true);
    VulkanMfgBindings bridge;
    if constexpr (VulkanBridge) {
      if (info->observer_context == nullptr) return WindowResult::INVALID_INPUT;
      bridge = *static_cast<const VulkanMfgBindings*>(info->observer_context);
    }
    // The installed writer owns the rate independently of the selected game-input adapter.
    auto window = std::make_unique<dlss_mfg::Window>(session, Resolve,
        dlss_mfg_multiplier.load(std::memory_order_relaxed) - 1,
        +[]() noexcept { return dlss_mfg_multiplier.load(std::memory_order_relaxed); },
        std::move(bridge.evidence), bridge.resolve_context);
    auto native = *info;
    renodx::utils::directx::NativeFromReShadeProxy(&native.queue);
    const auto result = window->Initialize(native, {static_cast<const std::byte*>(kStandaloneSdkDepthShader.data),
        kStandaloneSdkDepthShader.size}, temporal_dxgi::internal_restrict_output, output);
    if (result == WindowResult::READY) {
      *owner = window.release();
    } else {
      Log(reshade::log::level::warning, std::string("DLSS MFG startup: ") + session->host.LastStage()
          + " result=" + std::to_string(static_cast<int>(session->host.LastResult()))
          + " maximum=" + std::to_string(session->host.MaximumInterpolations()));
    }
    return result;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

// Streamline makes its output waitable even for non-waitable games. The DX12
// frontend hides that flag and handle while preserving application resize flags.
inline HRESULT BindStreamlineApplicationLatency(IDXGISwapChain4* output) noexcept {
  auto* latency = static_cast<IDXGISwapChain2*>(output);
  return output->SetPrivateData(temporal_backend::XEFG_APPLICATION_LATENCY_CHAIN_DXGI, sizeof(latency), &latency);
}

inline constexpr auto kDlssMfgFunctions = temporal_backend::dlss_mfg::Functions(
    +[](const temporal_backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
      using namespace temporal_backend;
      const auto result = CreateStandaloneDlssMfg<true>(info, owner, output);
      if (result != WindowResult::READY) return result;
      if (SUCCEEDED(BindStreamlineApplicationLatency(*output))) return result;
      std::exchange(*output, nullptr)->Release();
      delete static_cast<dlss_mfg::Window*>(std::exchange(*owner, nullptr));
      return WindowResult::FAILED;
    });

inline temporal_backend::WindowResult PrepareStandaloneXeFGWindow(
    void* context, const temporal_backend::WindowFrameDx12* frame, temporal_backend::WindowReceiptDx12* receipt,
    temporal_backend::ApplicationFrameIdentityDxgi application) noexcept {
  using temporal_backend::WindowResult;
  using temporal_backend::standalone_xefg::SettingState;
  namespace adapter = temporal_backend::standalone_xefg_present;
  const auto settings = adapter::ApplySettings(context, RequestedStandaloneXeFGSettings(context));
  bool replaced_pending, bind_reflex;
  const auto result = adapter::Prepare(context, frame, receipt, &replaced_pending, application, &bind_reflex);
  if (bind_reflex) fg::native_reflex::target.Bind(context, &adapter::TransferReflexSleep, &adapter::TransferReflexMarker);
  // Keep the first Prepare after count invalidation visible. A steady
  // frame replaces the mirror once, with its own SDK status after Present.
  if (result != WindowResult::READY || replaced_pending || !settings.last_sdk_count_valid
      || settings.interpolation_state != SettingState::APPLIED
      || settings.xell_state != SettingState::APPLIED) {
    RememberStandaloneXeFGSettings(context);
  }
  return result;
}

inline temporal_backend::WindowResult CreateStandaloneXeFG(
    const temporal_backend::CreateWindowDx12* window, void** owner, IDXGISwapChain4** output,
    StandaloneXeFGHandoff handoff, bool dlss_mfg,
    temporal_backend::standalone_xefg_output::BridgeCopyOrder* dx11_copy_order = nullptr,
    temporal_backend::standalone_xefg_present::ResolveInputs resolve = &ResolveStandaloneXeFGInputs,
    bool native_render_queue = false, bool live_multiplier = false,
    std::shared_ptr<temporal_backend::standalone_xefg::streamline::Session::OutputEvidence> output_evidence = {},
    void* resolve_context = nullptr) noexcept {
  using namespace temporal_backend;
  const bool managed_handoff = handoff == StandaloneXeFGHandoff::DX11 || handoff == StandaloneXeFGHandoff::DX12;
  const bool dx11 = handoff == StandaloneXeFGHandoff::DX11 || handoff == StandaloneXeFGHandoff::DX11_LEGACY;
  const bool live_output_rate = managed_handoff && (!dlss_mfg || live_multiplier);
  if (window == nullptr || window->library_path == nullptr || window->description == nullptr) {
    return WindowResult::INVALID_INPUT;
  }
  if (dx11 && fg::xefg::HasExternalReceiver(window->window)) return WindowResult::EXTERNAL_PENDING;
  if (fg::xefg::OwnsStream()) return WindowResult::INVALID_INPUT;
  try {
    const auto frame_generation_path = std::filesystem::path(window->library_path).lexically_normal().make_preferred();
    const auto latency_path = frame_generation_path.parent_path() / INDEPENDENT_XELL_DX12_DLL;
    if (!RetryStandaloneXeFGRetirements()) return WindowResult::FAILED;
    const auto create_paced_output = +[](IDXGIFactory2* factory, IUnknown* queue, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
                                         const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* restrict_output,
                                         IDXGISwapChain1** chain) noexcept {
      temporal_dxgi::InternalCreationScope creation(restrict_output);
      return factory->CreateSwapChainForHwnd(queue, hwnd, desc, fullscreen, restrict_output, chain);
    };
    temporal_dxgi::BindXeFGApplicationLatencyFn bind_application_latency = nullptr;
    const bool pace_output = standalone_xefg_present_pacing.load(std::memory_order_relaxed);
    const auto fixed_multiplier = (dlss_mfg && live_multiplier ? dlss_mfg_multiplier.load(std::memory_order_relaxed)
        : dlss_mfg_startup.load(std::memory_order_acquire).multiplier);
    const auto settings = dlss_mfg
        ? standalone_xefg::Settings{.interpolations = fixed_multiplier - 1,
                                    .pacing_mode = standalone_xefg::PacingMode::STREAMLINE}
        : RequestedStandaloneXeFGSettings();
    if (pace_output || managed_handoff || settings.interpolations > 1) {
      // A downlevel companion forwards the Intel proxy's waitable to the game.
      std::shared_lock lock(client::modules.mutex);
      if (const auto& module = client::modules.current; module != nullptr) {
        bind_application_latency = reinterpret_cast<temporal_dxgi::BindXeFGApplicationLatencyFn>(
            GetProcAddress(module->image, temporal_dxgi::BIND_XEFG_APPLICATION_LATENCY));
      }
    }
    const bool tensor = standalone_xefg_tensor_core.load(std::memory_order_relaxed);
    standalone_xefg_present::Options options{
        .paths = {.frame_generation = frame_generation_path, .low_latency = latency_path,
                  .admit = &fg::xefg::AdmitStandaloneImages,
                  .report_failure = +[](const char* stage, int32_t status, HMODULE fg_image, HMODULE ll_image) noexcept {
                    GuardHook([&] {
                      const auto module_path = [](HMODULE image) {
                        if (image == nullptr) return std::string("unmapped");
                        std::vector<wchar_t> file(32768);
                        const auto size = GetModuleFileNameW(image, file.data(), static_cast<DWORD>(file.size()));
                        return size != 0 && size < file.size() ? std::filesystem::path(file.data()).string() : std::string("unavailable");
                      };
                      Log(reshade::log::level::warning, std::string("Independent XeFG runtime load ") + stage
                          + " status=" + std::to_string(status) + " XeFG=" + module_path(fg_image)
                          + " XeLL=" + module_path(ll_image));
                    });
                  },
                  .tensor_fatbin = (tensor ? frame_generation_path.parent_path() / L"xefg_cuda_layers.fatbin"
                                           : std::filesystem::path{})},
         .resolve = resolve, .retirement_failure = &RetainStandaloneXeFGRetirement,
         .context = window->window, .resolve_context = resolve_context,
         .settings = settings,
         .device_identity = +[](IUnknown* device) noexcept -> const void* {
           return renodx::utils::directx::NativeIdentity(device);
         },
         .native_application_queue = +[](ID3D12CommandQueue* queue) noexcept {
           renodx::utils::directx::NativeFromReShadeProxy(&queue);
           return queue;
         },
         .device_depth_shader = {static_cast<const std::byte*>(kStandaloneSdkDepthShader.data),
                                 kStandaloneSdkDepthShader.size},
         .create_paced_output = (bind_application_latency != nullptr ? create_paced_output : nullptr),
         .restrict_output = temporal_dxgi::internal_restrict_output,
         .high_priority_display_queue = pace_output && standalone_xefg_high_priority_display_queue.load(std::memory_order_relaxed),
         .pace_output = pace_output,
         .select_base = (managed_handoff ? +[](void* context) noexcept {
           return standalone_xefg_present::SelectBase(context, RequestedStandaloneXeFGSettings(context));
          } : nullptr),
         .select_base_with_flags = (managed_handoff ? +[](void* context, UINT flags) noexcept {
           return standalone_xefg_present::SelectBase(context, RequestedStandaloneXeFGSettings(context), flags);
          } : nullptr),
         .observe_initialization = +[](const standalone_xefg::InitializationCapacity& capacity,
                                        xefg_swapchain_result_t result, bool replacing, void*) noexcept {
           GuardHook([&] {
             const auto value = [](const auto& field) { return field ? std::to_string(*field) : "unavailable"; };
             const auto level = (result < 0 ? reshade::log::level::warning : reshade::log::level::info);
#if defined(NR_NEXUS_DEV_CONTROL)
             std::string rejection;
             if (const auto& retained = capacity.retained_factory; replacing && retained.rejection != nullptr) {
               rejection = std::string(" retained_rejection=") + retained.rejection;
               if (retained.field != nullptr) {
                 rejection += std::string(" field=") + retained.field + " expected=" + std::to_string(retained.expected)
                     + " observed=" + std::to_string(retained.observed);
               }
             }
#endif
             Log(level, std::string(replacing ? "Independent XeFG replacement context" : "Independent XeFG initial context")
                 + " capacity (interpolated frames): requested=" + std::to_string(capacity.requested_interpolations)
                 + " images=" + std::string(standalone_xefg::compatibility::StateName(capacity.image_state))
                 + " device_max=" + value(capacity.device_max)
                 + " format_result=" + value(capacity.format_query_result)
                 + " format_max=" + value(capacity.format_max)
                 + " submitted_max=" + value(capacity.submitted_max)
                 + " swap_chain_result=" + value(capacity.swap_chain_result)
                 + " readback_result=" + value(capacity.readback_result)
                 + " initialized_max=" + value(capacity.initialized_max)
                 + " post_init_device_max=" + value(capacity.post_init_device_max)
                 + " applied=" + value(capacity.applied_interpolations)
                 + " result=" + std::to_string(result)
                 + " sdk_direct=" + (capacity.sdk_direct ? "1" : "0")
                 + " sdk_queue_relay=" + (capacity.sdk_queue_relay ? "1" : "0")
                 + (capacity.foreign_physical_receiver ? " output_admission=borrowed_external_xefg_receiver" : "")
                 + (replacing ? std::string(" retained_factory=") + capacity.retained_factory.stage
                          + " retained_factory_hr=" + value(capacity.retained_factory.factory_hr)
                          + " retained_transport_hr=" + value(capacity.retained_factory.transport_hr)
#if defined(NR_NEXUS_DEV_CONTROL)
                          + rejection
#endif
                      : ""));
           });
         },
         .bridge_copy_order = (bind_application_latency != nullptr ? dx11_copy_order : nullptr),
         .resize_buffers = {
             .begin = +[](void* context) noexcept {
               const auto result = standalone_xefg_present::BeginResizeChecked(context, true);
               RememberStandaloneXeFGSettings(context);
               return result;
             },
             .resize = &standalone_xefg_present::ResizeBuffers,
          },
          .output_change = {
              .set_color_space = &standalone_xefg_present::SetColorSpace,
          },
          .begin_window_change_dx11 = +[](void* context) noexcept {
            const auto result = standalone_xefg_present::BeginResizeChecked(context);
            RememberStandaloneXeFGSettings(context);
            return result;
          },
          .begin_explicit_resize_dx11 = +[](void* context) noexcept {
            const auto result = standalone_xefg_present::BeginResizeChecked(context, true, true);
            RememberStandaloneXeFGSettings(context);
            return result;
          },
          .managed_dx11_bridge = handoff == StandaloneXeFGHandoff::DX11,
          .external_receiver = dx11 ? &fg::xefg::HasExternalReceiver : nullptr,
          .read_output_fps = +[](void* window_context, temporal_backend::dynamic_fg::OutputLinkReference reference,
                                uint32_t applied_auto, bool xell_available) noexcept {
            auto limit = standalone_xefg_present::SelectLinkedOutputLimit(ConfiguredXeFGDynamic(),
                ConfiguredIndependentFgOutputFps(), xell_available && ConfiguredXeLLOutputFps() != 0, reference, applied_auto);
            limit.fps = StandaloneDxgiOutputFps(standalone_xefg_frontend.load(std::memory_order_acquire),
                ui::independent_fg_panel::Owner::NEXUS_XEFG, static_cast<HWND>(window_context), limit.fps);
            return limit;
          },
          .tensor_acceleration = tensor,
          .native_interface = +[](IUnknown* object) noexcept {
            renodx::utils::directx::NativeFromReShadeProxy(&object);
            return object;
          },
          .streamline_presentation = dlss_mfg || (fg::input::route.Selected() != fg::input::Source::DLSS_G
              && standalone_xefg_streamline.load(std::memory_order_relaxed)),
          .require_streamline = dlss_mfg,
          .live_multiplier = live_output_rate,
          .queue_after_game_render = dlss_mfg && native_render_queue};
    if (dlss_mfg) {
      if (!managed_handoff || !bind_application_latency) return WindowResult::INVALID_INPUT;
      options.read_output_fps = nullptr;
    }
    if (options.streamline_presentation && managed_handoff && bind_application_latency != nullptr) {
      options.streamline_session = NexusStreamlineSession::Acquire(frame_generation_path.parent_path() / L"streamline",
          window->queue, false, dlss_mfg && !dx11, dlss_mfg);
      if (options.streamline_session != nullptr) {
        options.streamline_session->EnableLiveMultiplier(live_output_rate, std::move(output_evidence));
      }
    }
    // Window vtables live in the companion; these concrete calls are owned
    // by this add-on and must remain valid while the application has a window.
    if (!fg::PinRuntimeCallback() || !fg::xefg::ReserveStandaloneImages(frame_generation_path.c_str(), latency_path.c_str())) {
      return WindowResult::FAILED;
    }
    std::optional<xefg_swapchain_result_t> initialization;
    bool retirement_deferred = false;
    HRESULT latency_result = S_OK;
    auto created = standalone_xefg_present::Create(window, options, owner, output, &initialization, &retirement_deferred);
    if (!dlss_mfg && created == WindowResult::FAILED && !retirement_deferred && options.streamline_session != nullptr
        && !fg::xefg::HasExternalReceiver(window->window)) {
      GuardHook([&] {
        const auto& host = options.streamline_session->host;
        Log(reshade::log::level::warning, std::string("Independent XeFG Streamline unavailable at ")
            + host.LastStage() + " result=" + std::to_string(static_cast<int>(host.LastResult()))
            + ", retrying with the saved pacing preference");
      });
      options.streamline_session.reset();
      initialization.reset();
      created = standalone_xefg_present::Create(window, options, owner, output, &initialization, &retirement_deferred);
    }
    if (created == WindowResult::READY && dx11 && fg::xefg::HasExternalReceiver(window->window)) {
      // A legacy SDK path may return its own proxy without using our physical
      // factory. A matching external receiver still owns the target HWND.
      auto* const candidate = static_cast<standalone_xefg_present::Owner*>(*owner);
      candidate->retirement_scope = standalone_xefg_present::ClassifyExternalReadyRetirement(*candidate, window->window);
      std::exchange(*output, nullptr)->Release();
      retirement_deferred = !standalone_xefg_present::TryDestroy(std::exchange(*owner, nullptr));
      created = WindowResult::EXTERNAL_PENDING;
    }
    if (created == WindowResult::READY && bind_application_latency != nullptr) {
      const auto& staged_owner = *static_cast<standalone_xefg_present::Owner*>(*owner);
      if (const auto physical = (staged_owner.handoff != nullptr ? staged_owner.handoff->setup.retained_output
                                                               : staged_owner.window->RetainPhysicalOutput());
          physical != nullptr) {
        // An older frontend can release this reference after destroying the
        // window owner. Route latency through the retained base writer so
        // its SL module outlives the last physical proxy reference.
        latency_result = bind_application_latency(*output, physical->Proxy() != nullptr ? *output : physical->Chain());
      }
      if (FAILED(latency_result)) {
        std::exchange(*output, nullptr)->Release();
        retirement_deferred = !standalone_xefg_present::TryDestroy(std::exchange(*owner, nullptr));
        created = WindowResult::FAILED;
      }
    }
    if (created == WindowResult::READY) {
      if (dx11 && managed_handoff) {
        const XeFGPrepareWithIdentityDx11 prepare = &PrepareStandaloneXeFGWindow;
        (*output)->SetPrivateData(XEFG_PREPARE_WITH_IDENTITY_DX11, sizeof(prepare), &prepare);
      }
      // This resolver selects BACKBUFFER_UITEXTURE when a host UI layer is available.
      (*output)->SetPrivateData(HOST_GUI_COMPLETE_BASE_DXGI, sizeof(HOST_GUI_COMPLETE_BASE_DXGI_VERSION),
                                &HOST_GUI_COMPLETE_BASE_DXGI_VERSION);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (!dx11 && static_cast<standalone_xefg_present::Owner*>(*owner)->handoff != nullptr) {
        const standalone_xefg_output::ObserveFullscreenDx12 observe = +[](bool requested, HRESULT set_result,
                                                                          HRESULT query, BOOL actual) noexcept {
          GuardHook([&] {
            Log(reshade::log::level::info, std::string("Independent XeFG fullscreen requested=")
                + (requested ? "1" : "0") + " set_result=" + std::to_string(set_result)
                + " query_result=" + (FAILED(set_result) ? "unavailable" : std::to_string(query))
                + " actual=" + (query != S_OK ? "unavailable" : actual ? "1" : "0"));
          });
        };
        (*output)->SetPrivateData(standalone_xefg_output::OBSERVE_FULLSCREEN_DXGI, sizeof(observe), &observe);
      }
#endif
    } else {
      if (!retirement_deferred) ReleaseRestoredStandaloneXeFGImages();
      GuardHook([&] {
        if (FAILED(latency_result)) {
          Log(reshade::log::level::warning, "Independent XeFG application latency binding failed: " + std::to_string(latency_result));
        } else {
          Log(reshade::log::level::warning, "Independent XeFG initialization: "
              + (initialization ? "SDK result " + std::to_string(*initialization) : "SDK initialization was not reached"));
        }
      });
    }
    return created;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

template <StandaloneXeFGHandoff Handoff, bool DlssMfg>
inline temporal_backend::WindowResult CreateStandaloneXeFGForOutput(
    const temporal_backend::CreateWindowDx12* window, void** owner, IDXGISwapChain4** output) noexcept {
  constexpr bool dx11 = Handoff == StandaloneXeFGHandoff::DX11 || Handoff == StandaloneXeFGHandoff::DX11_LEGACY;
  auto* const copy_order = (dx11 && standalone_xefg_dx11_copy_order.load(std::memory_order_relaxed)
                                ? &bridge.xefg_copy_order : nullptr);
  return CreateStandaloneXeFG(window, owner, output, Handoff, DlssMfg, copy_order, &ResolveStandaloneXeFGInputs,
                             Handoff == StandaloneXeFGHandoff::DX12, DlssMfg);
}

inline constexpr temporal_backend::WindowFunctionsDx12 kStandaloneXeFGWindowFunctions{
    .create = &CreateStandaloneXeFGForOutput<StandaloneXeFGHandoff::NONE, false>,
    .prepare = +[](void* context, const temporal_backend::WindowFrameDx12* frame, temporal_backend::WindowReceiptDx12* receipt) noexcept {
      return PrepareStandaloneXeFGWindow(context, frame, receipt, {});
    },
    .disable = +[](void* context) noexcept {
      temporal_backend::standalone_xefg_present::Disable(context);
      RememberStandaloneXeFGSettings(context);
    },
    .observe_present = +[](void* context, HRESULT result) noexcept {
      temporal_backend::standalone_xefg_present::ObservePresent(context, result);
      RememberStandaloneXeFGSettings(context);
    },
    .begin_resize = +[](void* context) noexcept {
      temporal_backend::standalone_xefg_present::BeginResize(context);
      RememberStandaloneXeFGSettings(context);
    },
    .end_resize = &temporal_backend::standalone_xefg_present::EndResize,
    .query = &temporal_backend::standalone_xefg_present::Query,
    .destroy = +[](void* context) noexcept {
      fg::native_reflex::target.Unbind(context);
      fg::input::route.Detach(standalone_xefg_frontend.exchange(0, std::memory_order_acq_rel));
      // Failed retirement leaves the known SDK owner and its exact images
      // alive, without attempting to re-use that image for an external context.
      if (temporal_backend::standalone_xefg_present::TryDestroy(context)) {
        ReleaseRestoredStandaloneXeFGImages();
      }
    },
    .present = +[](void* context, UINT sync, UINT flags, temporal_backend::WindowReceiptDx12* receipt) noexcept {
      const auto result = temporal_backend::standalone_xefg_present::Present(context, sync, flags, receipt);
      if ((flags & DXGI_PRESENT_TEST) != 0) RememberStandaloneXeFGSettings(context);
      return result;
    }};

inline std::filesystem::path VfgSdkDirectory(const std::filesystem::path& assets) {
  constexpr wchar_t path_variable[] = L"NR_NEXUS_VFG_SDK_DIR";
  if (const auto size = GetEnvironmentVariableW(path_variable, nullptr, 0); size != 0) {
    std::wstring directory(size, L'\0');
    const auto length = GetEnvironmentVariableW(path_variable, directory.data(), size);
    if (length != 0 && length < size) {
      directory.resize(length);
      return directory;
    }
  }
  // Launchers can start a game without the environment of the requesting shell.
  if (const auto directory = ReadPresentRestoreRaw("NRIndependentVFGSdkDirectory"); directory && !directory->empty()) {
    return std::filesystem::path(std::u8string(directory->begin(), directory->end()));
  }
  return assets / L"nvidia-vfg";
}

struct VfgStreamlineCreate {
  std::filesystem::path directory;
  // The DXGI frontend owns the writer. A Vulkan adapter can query its
  // confirmed output counters while retaining that frontend.
  temporal_backend::standalone_vfg::AsyncWindow* writer = nullptr;
};

inline temporal_backend::WindowResult CreateStandaloneVfg(const temporal_backend::CreateWindowDx12* info, void** owner,
                                                           IDXGISwapChain4** output, bool native_dx12) noexcept {
  using namespace temporal_backend;
  if (info == nullptr || owner == nullptr || output == nullptr || info->queue == nullptr
      || info->factory == nullptr || info->description == nullptr || info->window == nullptr
      || info->queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT || info->description->Stereo
      || info->description->SampleDesc.Count != 1
      || (info->description->Flags & (DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT)) != 0) {
    return WindowResult::INVALID_INPUT;
  }
  *owner = nullptr;
  *output = nullptr;
  try {
    // On a partial startup release the proxy and the writer's references
    // before closing SL. A fully initialized writer takes over both leases.
    struct PendingStreamline {
      std::shared_ptr<NexusStreamlineSession> session;
      ~PendingStreamline() {
        if (session && FAILED(session->Close())) Log(reshade::log::level::error, "VFG Streamline shutdown failed");
      }
    } pending;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> native;
    Microsoft::WRL::ComPtr<IDXGISwapChain4> chain;
    if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory))) || !fg::PinRuntimeCallback()) return WindowResult::FAILED;
    temporal_dxgi::InternalCreationScope creation(temporal_dxgi::internal_restrict_output);
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> presentation_queue;
    if (SUCCEEDED(info->queue->GetDevice(IID_PPV_ARGS(&device))) && device->GetNodeCount() == 1) {
      auto desc = info->queue->GetDesc();
      desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
      device->CreateCommandQueue(&desc, IID_PPV_ARGS(&presentation_queue));
    }
    auto* output_queue = presentation_queue != nullptr ? presentation_queue.Get() : info->queue;
    auto* streamline = static_cast<VfgStreamlineCreate*>(info->observer_context);
    if (streamline != nullptr) {
      auto& session = pending.session;
      session = NexusStreamlineSession::Acquire(streamline->directory, output_queue, false, native_dx12, true);
      session->EnableLiveMultiplier(true);
      const auto result = session->Create(factory.Get(), output_queue, info->window, info->description,
                                          info->fullscreen, temporal_dxgi::internal_restrict_output, &native);
      if (FAILED(result) || native == nullptr || FAILED(native.As(&chain))) {
        Log(reshade::log::level::warning, std::string("DLSS MFG VFG startup: ") + session->host.LastStage()
            + " result=" + std::to_string(static_cast<int>(session->host.LastResult())));
        return result == DXGI_ERROR_UNSUPPORTED ? WindowResult::INVALID_INPUT : WindowResult::FAILED;
      }
      DXGI_SWAP_CHAIN_DESC1 description{};
      if (FAILED(chain->GetDesc1(&description))) return WindowResult::FAILED;
      // Rate requests are checked by the live writer. A rejected initial
      // request can be corrected without recreating the application window.
      if (!session->Supports(description, info->color_space, 1)) return WindowResult::INVALID_INPUT;
      if (FAILED(session->host.PrepareColorOnly())
          || (native_dx12 && FAILED(BindStreamlineApplicationLatency(chain.Get())))) {
        return WindowResult::FAILED;
      }
    } else if (FAILED(factory->CreateSwapChainForHwnd(output_queue, info->window, info->description, info->fullscreen,
                   temporal_dxgi::internal_restrict_output, &native)) || FAILED(native.As(&chain))) {
      return WindowResult::FAILED;
    }
    if (FAILED(chain->SetPrivateData(NVIDIA_VFG_PHYSICAL_OUTPUT, sizeof(NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION),
                                     &NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION))) return WindowResult::FAILED;
    const auto settings = streamline != nullptr ? +[]() noexcept {
      return standalone_vfg::Settings{.enabled = temporal_callbacks_active.load(std::memory_order_acquire)
              && IndependentFgEnabledForEngine(kDlssMfgEngine),
          .model = independent_vfg_model.load(std::memory_order_relaxed),
          .multiplier = dlss_mfg_multiplier.load(std::memory_order_relaxed)};
    } : +[]() noexcept {
      return standalone_vfg::Settings{.enabled = temporal_callbacks_active.load(std::memory_order_acquire)
              && IndependentFgEnabledForEngine(kNvidiaVfgEngine),
          .model = independent_vfg_model.load(std::memory_order_relaxed),
          .multiplier = independent_vfg_multiplier.load(std::memory_order_relaxed),
          .output_fps = ConfiguredIndependentFgOutputFps(),
          .prefer_driver_pacing = independent_vfg_prefer_driver.load(std::memory_order_relaxed),
          .dynamic = {.enabled = independent_vfg_dynamic.load(std::memory_order_relaxed) != 0,
                      .maximum = independent_vfg_dynamic_maximum.load(std::memory_order_relaxed),
                      .target_fps = independent_fg_dynamic_target_fps.load(std::memory_order_relaxed),
                      .target_as_limit = independent_vfg_dynamic_target_limit.load(std::memory_order_relaxed) != 0}};
    };
    auto window = std::make_unique<standalone_vfg::AsyncWindow>(settings);
    auto* meter_queue = (streamline != nullptr ? nullptr : output_queue);
    if (meter_queue != nullptr) renodx::utils::directx::NativeFromReShadeProxy(&meter_queue);
    auto* graphics_context_device = (native_dx12 ? device.Get() : nullptr);
    if (graphics_context_device != nullptr) {
      renodx::utils::directx::NativeFromReShadeProxy(&graphics_context_device);
    }
    if (FAILED(window->Initialize(info->queue, output_queue, chain.Get(), info->color_space, info->library_path,
                                  nullptr, meter_queue, graphics_context_device, pending.session))) return WindowResult::FAILED;
    pending.session.reset();
    if (streamline != nullptr) {
      streamline->writer = window.get();
    }
    *output = chain.Detach();
    *owner = window.release();
    return WindowResult::READY;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

inline constexpr temporal_backend::WindowFunctionsDx12 kStandaloneVfgWindowFunctions{
    .create = +[](const temporal_backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
      return CreateStandaloneVfg(info, owner, output, false);
    },
    .prepare = +[](void* owner, const temporal_backend::WindowFrameDx12* frame,
                   temporal_backend::WindowReceiptDx12* receipt) noexcept {
      try {
        return static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->Prepare(*frame, receipt);
      } catch (...) {
        receipt->result = temporal_backend::WindowResult::FAILED;
        return receipt->result;
      }
    },
    .disable = +[](void* owner) noexcept { static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->Disable(); },
    .observe_present = +[](void*, HRESULT) noexcept {},
    .begin_resize = +[](void* owner) noexcept { static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->BeginResize(); },
    .end_resize = +[](void* owner, DXGI_COLOR_SPACE_TYPE space) noexcept {
      return static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->EndResize(space);
    },
    .query = +[](void* owner, temporal_backend::WindowStatusDx12* status) noexcept {
      static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->Query(status);
    },
    .destroy = +[](void* owner) noexcept { delete static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner); },
    .present = +[](void* owner, UINT sync, UINT flags, temporal_backend::WindowReceiptDx12* receipt) noexcept {
      return static_cast<temporal_backend::standalone_vfg::AsyncWindow*>(owner)->Present(sync, flags, receipt);
    }};

inline HRESULT CreateIndependentDxgi(
    const temporal_dxgi::FactoryRequest* request, IDXGISwapChain4** output, void*) noexcept {
  using namespace temporal_backend;
  using Startup = temporal_dxgi::StartupOutcome;
  if (request == nullptr || output == nullptr || request->description == nullptr || request->window == nullptr
      || request->device_or_queue == nullptr || !temporal_callbacks_active.load(std::memory_order_acquire)
      || !hooks_enabled.load(std::memory_order_relaxed)) return S_FALSE;
  const auto engine = independent_dxgi_backend.load(std::memory_order_relaxed);
  const bool independent = IndependentFgEnabledForEngine(engine);
  const bool use_video = sr::video::Requested();
  const bool direct_video = use_video && !independent;
  const bool dlss_mfg = independent && engine == kDlssMfgEngine;
  const auto dlss_model = dlss_mfg_startup.load(std::memory_order_acquire).model;
  const bool native_dlss = dlss_mfg && dlss_model == 0;
  const bool use_vfg = independent && UsesVfgGenerator(engine);
  const bool use_xefg = independent && (engine == 1 || (dlss_mfg && dlss_model == 1));
  const bool guided = use_xefg || native_dlss;
  const auto game_sl = (dlss_mfg && !use_vfg && fg::input::route.Selected() == fg::input::Source::DLSS_G
      ? sl_game::Lookup(sl_game::INTERPOSER) : nullptr);
  const auto report = [&](const char* outcome, const std::filesystem::path& provider = {}, const char* match = nullptr) {
    if (!guided && !dlss_mfg && !use_video) return;
    GuardHook([&] {
      const auto& description = *request->description;
      std::ostringstream message;
      message << (dlss_mfg ? "DLSS MFG" : guided ? "Independent XeFG" : "VSR")
              << " startup: window=" << request->window << ' '
              << description.Width << 'x' << description.Height << " format=" << description.Format
              << " outcome=" << outcome;
      if (match != nullptr) message << " provider=" << provider.string() << " match=" << match;
      Log(reshade::log::level::info, message.str());
    });
  };
  const auto decline = [&](Startup reason, const std::filesystem::path& provider = {}, const char* match = nullptr) {
    if (request->startup != nullptr) *request->startup = {.outcome = reason, .engine = engine};
    switch (reason) {
      case Startup::MISSING_COMPONENTS: report("missing_components"); break;
      case Startup::UNSUPPORTED: report("unsupported"); break;
      case Startup::FAILED: report("failed"); break;
      case Startup::EXTERNAL_PENDING: report("external_path_pending", provider, match); break;
      case Startup::NOT_REQUESTED: report("not_requested"); break;
      case Startup::GAME_DLSS_MFG: report("game_streamline_owner"); break;
      default: break;
    }
    return S_FALSE;
  };
  using RetirementScope = standalone_xefg_present::RetirementScope;
  const auto route_retirement = [&](RetirementScope scope, WindowResult result = WindowResult::FAILED) {
    const auto route = standalone_xefg_present::RetirementFactoryResult(scope, result);
    if (route == S_FALSE) {
      return decline(Startup::EXTERNAL_PENDING, L"libxess_fg.dll",
                     scope == RetirementScope::SDK_ONLY ? "external_xefg_receiver_sdk_retiring" : "external_xefg_receiver");
    }
    return route;
  };
  try {
    if (const auto route = route_retirement(RecheckStandaloneXeFGWindowRetirement(request->window)); route != S_OK) return route;
    if (!independent && !use_video) return decline(Startup::NOT_REQUESTED);
    if (independent && !AllowsFgInput(fg::input::route.Selected())) return decline(Startup::UNSUPPORTED);
    if (dlss_mfg && !use_vfg && !guided) return decline(Startup::UNSUPPORTED);
    if (dlss_mfg && !use_vfg && independent_fg_startup_engine.load(std::memory_order_acquire) == kDlssMfgEngine
        && fg::input::route.Selected() == fg::input::Source::DLSS_G) {
      fg::native_options::ConfigureGameMfg(+[](IDXGISwapChain* chain) noexcept -> std::optional<uint32_t> {
        temporal_dxgi::StartupReceipt receipt;
        UINT size = sizeof(receipt);
        if (!chain || FAILED(chain->GetPrivateData(temporal_dxgi::INDEPENDENT_STARTUP_INFO, &size, &receipt))
            || size != sizeof(receipt) || receipt.outcome != Startup::GAME_DLSS_MFG) return std::nullopt;
        if (!IndependentFgEnabledForEngine(kDlssMfgEngine)) return 0u;
        const auto installed = dlss_mfg_startup.load(std::memory_order_acquire);
        return (installed.model == 0
                    || native_game_xefg::capacity.load(std::memory_order_acquire) == native_game_xefg::kLiveCapacity)
            ? dlss_mfg_multiplier.load(std::memory_order_relaxed) : installed.multiplier;
      }, +[](IDXGISwapChain* chain, const output_framerate::OutputIdentity& output,
              fg::native_options::GameMfgPresentPhase phase) noexcept -> std::optional<uint32_t> {
        if (!chain || !output_framerate::IsCurrentOutput(output)
            || independent_fg_startup_engine.load(std::memory_order_acquire) != kDlssMfgEngine
            || fg::input::route.Selected() != fg::input::Source::DLSS_G) return std::nullopt;
        uint32_t installed = 0;
        UINT size = sizeof(installed);
        if (SUCCEEDED(chain->GetPrivateData(kIndependentFrontendEngine, &size, &installed))) return std::nullopt;
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))
            || output.device != reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(device.Get()))) {
          return std::nullopt;
        }
        if (!IndependentFgEnabledForEngine(kDlssMfgEngine)) {
          return phase == fg::native_options::GameMfgPresentPhase::PREPARE ? std::optional(0u) : std::nullopt;
        }
        if (phase == fg::native_options::GameMfgPresentPhase::ACCEPTED
            && !temporal_dxgi::RecordUnwrappedStartup(chain, {.outcome = Startup::GAME_DLSS_MFG, .engine = kDlssMfgEngine})) {
          return std::nullopt;
        }
        const auto model = dlss_mfg_startup.load(std::memory_order_acquire);
        return (model.model == 0
                    || native_game_xefg::capacity.load(std::memory_order_acquire) == native_game_xefg::kLiveCapacity)
            ? dlss_mfg_multiplier.load(std::memory_order_relaxed) : model.multiplier;
      });
    }
    // An upstream FG provider can reach the native factory through ReShade's
    // trampoline. Its own creation must not acquire a second presenting owner.
    // A provider DLL merely loaded in the process does not claim this call.
    const auto creation_provider = [](const void* address) -> std::filesystem::path {
      HMODULE caller = nullptr;
      if (address == nullptr
          || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 static_cast<LPCWSTR>(address), &caller)) return {};
      std::array<wchar_t, MAX_PATH> file{};
      const auto length = GetModuleFileNameW(caller, file.data(), static_cast<DWORD>(file.size()));
      if (length == 0 || length == file.size()) return {};
      auto name = std::filesystem::path(file.data()).filename();
      if (fg::input::route.Selected() == fg::input::Source::DLSS_G
          && (_wcsicmp(name.c_str(), L"sl.dlss_g.dll") == 0 || _wcsicmp(name.c_str(), L"nvngx_dlssg.dll") == 0)) {
        if (const auto sl2 = GetModuleHandleW(L"sl.interposer.dll");
            sl2 && GetProcAddress(sl2, "slGetNewFrameToken")) return {};
      }
      if (fg::input::route.Selected() == fg::input::Source::FSR_FG
          && native_fg_input::ffx::configuration.Find(caller).module) return {};
      if (fg::input::route.Selected() == fg::input::Source::XESS_FG && fg::xefg::HasGameHooks(caller)) return {};
      if (_wcsicmp(name.c_str(), L"libxess_fg.dll") == 0
          || _wcsicmp(name.c_str(), L"libxess_fg_dx12.dll") == 0
          || _wcsicmp(name.c_str(), L"nvngx_dlssg.dll") == 0
          || _wcsicmp(name.c_str(), L"sl.dlss_g.dll") == 0
          || _wcsicmp(name.c_str(), L"amd_fidelityfx_dx12.dll") == 0
          || _wcsicmp(name.c_str(), INDEPENDENT_FFX_DX12_DLL) == 0) return name;
      return {};
    };
    if (const auto provider = creation_provider(request->call_origin); !provider.empty()) {
      return decline(Startup::EXTERNAL_PENDING, provider, "direct_call_origin");
    }
    std::array<void*, 12> stack{};
    const auto depth = CaptureStackBackTrace(1, static_cast<DWORD>(stack.size()), stack.data(), nullptr);
    for (auto position = stack.begin(); position != stack.begin() + depth; ++position) {
      if (const auto provider = creation_provider(*position); !provider.empty()) {
        return decline(Startup::EXTERNAL_PENDING, provider, "nested_factory_stack");
      }
    }
    std::shared_ptr<client::Module> module;
    {
      std::shared_lock lock(client::modules.mutex);
      module = client::modules.current;
      if (module == nullptr) return decline(client::modules.status == client::CompanionStatus::MISSING_OR_INCOMPATIBLE
                                              ? Startup::MISSING_COMPONENTS : Startup::FAILED);
    }
    std::filesystem::path library;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    const bool dx12 = SUCCEEDED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&queue)));
    namespace panel = ui::independent_fg_panel;
    if (independent && !panel::SupportsInputRoute(fg::input::route.Selected(), dx12, static_cast<panel::Engine>(engine), dlss_model)) {
      return decline(Startup::UNSUPPORTED);
    }
    if (dx12 && game_sl && GetProcAddress(game_sl, "slGetNewFrameToken") && GetProcAddress(game_sl, "slGetFeatureFunction")) {
      const auto from_streamline = [game_sl](const void* address) {
        MEMORY_BASIC_INFORMATION mapping{};
        return address && VirtualQuery(address, &mapping, sizeof(mapping)) != 0 && mapping.AllocationBase == game_sl;
      };
      if ((from_streamline(request->call_origin)
              || std::any_of(stack.begin(), stack.begin() + depth, from_streamline))
          && fg::native_options::GameHasMfgProvider(request->call_origin, {stack.data(), depth})) {
        if (!native_dlss) {
          const auto request = dlss_mfg_startup.load(std::memory_order_acquire).multiplier;
          RuntimeLock runtime_lock(runtime_mutex);
          const auto tensor_asset = (standalone_xefg_tensor_core.load(std::memory_order_relaxed)
              ? module->assets / L"xefg_cuda_layers.fatbin" : std::filesystem::path{});
          if (!fg::PinRuntimeCallback() || !native_game_xefg::Prepare(
                  module->assets / INDEPENDENT_XEFG_DX12_DLL, module->assets / INDEPENDENT_XELL_DX12_DLL,
                  tensor_asset, request - 1)) {
            return decline(Startup::MISSING_COMPONENTS);
          }
        }
        // The physical output, Reflex and frame tokens remain the game's.
        return decline(Startup::GAME_DLSS_MFG);
      }
      // DLSS-G input and generation share the game's Streamline session.
      // A late provider can still be confirmed by its first accepted Present.
      if (native_dlss) return decline(Startup::EXTERNAL_PENDING, L"sl.interposer.dll", "await_game_dlssg");
    }
    auto create_frontend12 = module->create_frontend12;
    CreateConfiguredFrontendWithReceiptDx11Fn create_vfg_frontend11 = nullptr;
    VfgStreamlineCreate streamline;
    if (native_dlss || (dlss_mfg && use_vfg)) {
      streamline.directory = module->assets / L"streamline";
      if (!std::filesystem::exists(streamline.directory / L"sl.interposer.dll")) return decline(Startup::MISSING_COMPONENTS);
    }
    if (direct_video) {
      if (fg::xefg::HasExternalReceiver(request->window)) return decline(Startup::EXTERNAL_PENDING);
      library = module->assets;
    } else if (use_vfg) {
      if (dx12) {
        create_frontend12 = reinterpret_cast<temporal_dxgi::CreateFrontendDx12Fn>(
            GetProcAddress(module->image, temporal_dxgi::CREATE_NVIDIA_VFG_FRONTEND_DX12));
        if (create_frontend12 == nullptr) return decline(Startup::MISSING_COMPONENTS);
      } else {
        create_vfg_frontend11 = reinterpret_cast<CreateConfiguredFrontendWithReceiptDx11Fn>(
            GetProcAddress(module->image, "NexusTemporalCreateNvidiaVfgMetadataFrontendDx11"));
        if (create_vfg_frontend11 == nullptr) {
          create_vfg_frontend11 = reinterpret_cast<CreateConfiguredFrontendWithReceiptDx11Fn>(
              GetProcAddress(module->image, "NexusTemporalCreateNvidiaVfgFrontendDx11"));
        }
        if (create_vfg_frontend11 == nullptr) return decline(Startup::MISSING_COMPONENTS);
      }
      if (fg::xefg::HasExternalReceiver(request->window)) return decline(Startup::EXTERNAL_PENDING);
      library = VfgSdkDirectory(module->assets);
    } else if (native_dlss) {
      library = std::move(streamline.directory);
    } else {
      // The Opti input uses its canonical basename; this owner uses the pinned signed image.
      library = module->assets / (use_xefg ? INDEPENDENT_XEFG_DX12_DLL : INDEPENDENT_FFX_DX12_DLL);
      if (!std::filesystem::exists(library)
          || (use_xefg && !std::filesystem::exists(module->assets / INDEPENDENT_XELL_DX12_DLL))) {
        return decline(Startup::MISSING_COMPONENTS);
      }
    }
    const auto& functions = (direct_video ? video::kDirectWindowFunctions
        : native_dlss ? kDlssMfgFunctions : use_xefg ? kStandaloneXeFGWindowFunctions
        : use_vfg ? kStandaloneVfgWindowFunctions : module->window);
    if (functions.create == nullptr || functions.prepare == nullptr || functions.present == nullptr) {
      return decline(Startup::MISSING_COMPONENTS);
    }
    // The VFG SDK can live outside the package. Pass the package SL directory
    // separately to the synchronous factory without extending the companion ABI.
    CreateWindowDx12 window{.factory = request->factory, .window = request->window, .description = request->description,
                            .fullscreen = request->fullscreen, .library_path = library.c_str(),
                            .observer_context = (dlss_mfg && use_vfg ? &streamline : nullptr)};
    void* owner = nullptr;
    WindowResult result = WindowResult::INVALID_INPUT;
    if (dx12) {
      if (create_frontend12 == nullptr) return decline(Startup::MISSING_COMPONENTS);
      window.queue = queue.Get();
      auto frontend_functions = functions;
      if (use_vfg) {
        frontend_functions.create = +[](const CreateWindowDx12* info, void** configured, IDXGISwapChain4** chain) noexcept {
          return CreateStandaloneVfg(info, configured, chain, true);
        };
      } else if (use_xefg) {
        if (GetProcAddress(module->image, temporal_dxgi::SUPPORTS_XEFG_HANDOFF) != nullptr) {
          frontend_functions.create = dlss_mfg ? &CreateStandaloneXeFGForOutput<StandaloneXeFGHandoff::DX12, true>
                                               : &CreateStandaloneXeFGForOutput<StandaloneXeFGHandoff::DX12, false>;
        } else if (dlss_mfg) {
          return decline(Startup::MISSING_COMPONENTS);
        }
      }
      auto filter = use_video ? video::MakeOutput(queue.Get(), sr::Api::DX12) : nullptr;
      if (direct_video && !filter) return decline(Startup::UNSUPPORTED);
      temporal_dxgi::CreateFrontendDx12 create{
          .abi_version = filter ? VIDEO_FRONTEND_ABI_VERSION : WINDOW_ABI_VERSION,
          .window = window, .functions = frontend_functions,
          .callbacks = {.prepare = +[](const temporal_dxgi::Dx12SourceFrame* source, WindowFrameDx12* frame, void*) noexcept {
            try {
              UpdateDxgiFfxPacing(source->application, source->buffer_generation);
              return PrepareIndependentWindow(source->application, nullptr, frame, source);
            } catch (...) {
              return false;
            }
          }, .submitted = AfterIndependentWindowFrame<temporal_dxgi::Dx12SourceFrame>, .context = &temporal_callbacks_active},
          .video = filter.Get()};
      if (direct_video) {
        create.callbacks = {};
        create.window.observer_context = filter->Direct();
      }
      result = create_frontend12(&create, &owner, output);
    } else {
      if (!use_vfg && ((guided || direct_video) ? module->create_configured_frontend11 == nullptr
                                                : module->create_frontend11 == nullptr)) {
        return decline(Startup::MISSING_COMPONENTS);
      }
      if (guided && fg::xefg::HasExternalReceiver(request->window)) {
        return decline(Startup::EXTERNAL_PENDING, L"libxess_fg.dll", "registered_external_xefg_hwnd");
      }
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
      if (FAILED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&device)))) return decline(Startup::UNSUPPORTED);
      device->GetImmediateContext(context.GetAddressOf());
      if (context == nullptr || EnsureBridgeUp(context.Get(), false) != kBridgeReady
          || !renodx::utils::directx::SameNativeObject(bridge.device11_base, device.Get())) return decline(Startup::FAILED);
      window.queue = bridge.queue;
      auto filter = use_video ? video::MakeOutput(bridge.queue, sr::Api::DX11) : nullptr;
      if (direct_video && !filter) return decline(Startup::UNSUPPORTED);
      CreateFrontendDx11 create{.abi_version = filter ? VIDEO_FRONTEND_ABI_VERSION : WINDOW_ABI_VERSION,
                                      .application_device = bridge.device11_base,
                                      .application_context = bridge.context_native,
                                      .bridge_device = bridge.device12,
                                      .window = window,
                                      .callbacks = {.prepare = +[](const Dx11SourceFrame* source, WindowFrameDx12* frame,
                                                                  void* context) noexcept {
                                                      return PrepareIndependentDx11Frame(source, frame, nullptr, context);
                                                    },
                                                    .submitted = AfterIndependentWindowFrame<Dx11SourceFrame>,
                                                    .context = &temporal_callbacks_active},
                                      .video = filter.Get()};
      if (direct_video) {
        create.callbacks = {};
        create.window.observer_context = filter->Direct();
      }
      auto dx11_functions = functions;
      if (native_dlss) dx11_functions.create = &CreateStandaloneDlssMfg<false>;
      if (use_xefg && GetProcAddress(module->image, SUPPORTS_XEFG_HANDOFF_DX11) != nullptr) {
        dx11_functions.create = dlss_mfg ? &CreateStandaloneXeFGForOutput<StandaloneXeFGHandoff::DX11, true>
                                         : &CreateStandaloneXeFGForOutput<StandaloneXeFGHandoff::DX11, false>;
      } else if (use_xefg) {
        if (dlss_mfg) return decline(Startup::MISSING_COMPONENTS);
        dx11_functions.create = &CreateStandaloneXeFGForOutput<StandaloneXeFGHandoff::DX11_LEGACY, false>;
      }
      if (use_vfg) {
        const auto prepare_metadata = +[](const Dx11SourceFrame* source, WindowFrameDx12* frame,
                                          Dx11PrepareReceipt* receipt, void*) noexcept {
          try {
            return PrepareIndependentWindow(source->application, source, frame, nullptr, receipt);
          } catch (...) {
            return false;
          }
        };
        result = create_vfg_frontend11(&create, &dx11_functions, prepare_metadata, &owner, output);
      } else if (guided && module->create_configured_frontend_with_receipt11 != nullptr) {
        result = module->create_configured_frontend_with_receipt11(&create, &dx11_functions, &PrepareIndependentDx11Frame,
                                                                   &owner, output);
      } else if (guided || direct_video) {
        result = module->create_configured_frontend11(&create, &dx11_functions, &owner, output);
      } else {
        result = module->create_frontend11(&create, &owner, output);
      }
    }
    if (result != WindowResult::READY || *output == nullptr) {
      if (const auto route = route_retirement(PendingStandaloneXeFGWindowRetirement(request->window), result);
          route != S_OK) return route;
      return decline(result == WindowResult::INVALID_INPUT ? Startup::UNSUPPORTED : Startup::FAILED);
    }
    const HRESULT registered = independent ? (*output)->SetPrivateData(kIndependentFrontendEngine, sizeof(engine), &engine)
                                           : S_FALSE;
    if (FAILED(registered) && dlss_mfg && use_vfg) {
      std::exchange(*output, nullptr)->Release();
      return decline(Startup::FAILED);
    }
    if (SUCCEEDED(registered) && dx12 && guided) {
      fg::input::route.Attach(reinterpret_cast<uintptr_t>(*output), reinterpret_cast<uintptr_t>(request->window));
    }
    if (guided) {
      if (queue != nullptr) {
        auto* native = queue.Get();
        renodx::utils::directx::NativeFromReShadeProxy(&native);
        GuardHook([&] { InstallQueueCompletionHooks(native); });
      }
      standalone_xefg_frontend.store(reinterpret_cast<uintptr_t>(*output), std::memory_order_release);
    }
    report(queue != nullptr ? "attached_dx12" : "attached_dx11");
    // A host may unregister the add-on while an application still owns the
    // frontend. The companion supplies a process-local lease for that vtable,
    // independent of the add-on's replaceable callback registration.
    if (module->retain_frontend_module != nullptr) module->retain_frontend_module();
    return S_OK;
  } catch (...) {
    if (const auto route = route_retirement(PendingStandaloneXeFGWindowRetirement(request->window));
        route != S_OK) return route;
    return decline(Startup::FAILED);
  }
}

inline bool OnCreateTemporalDevice(reshade::api::device_api api, uint32_t&) {
  if (!hooks_enabled.load(std::memory_order_relaxed)) return false;
  if ((independent_fg_enabled.load(std::memory_order_relaxed) != 0 || sr::video::Requested())
      && (api == reshade::api::device_api::d3d12 || api == reshade::api::device_api::d3d11)
      && !bridge_creating_device) {
    GuardHook([] {
      temporal_backend::client::Load();
      std::shared_ptr<temporal_backend::client::Module> module;
      {
        std::shared_lock lock(temporal_backend::client::modules.mutex);
        module = temporal_backend::client::modules.current;
      }
      if (module != nullptr) {
        temporal_dxgi::InstallFactoryCallbacks({.create = CreateIndependentDxgi, .context = &temporal_callbacks_active});
      }
    });
  }
  return false;
}

inline void OnTemporalHostUnload() {
  temporal_backend::standalone_camera_source::Stop();
  standalone_camera_queue_order.store({}, std::memory_order_release);
  host_gui_dx12::UninstallPipelineCapture();
  {
    std::scoped_lock lock(present_fx::tail_registration_mutex);
    temporal_callbacks_active.store(false, std::memory_order_release);
    present_fx::tail_registered.store(false, std::memory_order_release);
  }
  temporal_dxgi::UninstallFactoryCallbacks();
  fg::xefg::ConfigureSourceTemporalFeed(nullptr, nullptr);
  temporal_backend::opti_ffx::Stop();
  temporal_media::mf::Uninstall();
  RetryStandaloneXeFGRetirements();
  {
    RuntimeLock lock(runtime_mutex);
    native_game_xefg::Shutdown();
  }
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::unique_lock lock(temporal_backend::client::modules.mutex);
    module = std::move(temporal_backend::client::modules.current);
  }
  if (module != nullptr) {
    if (module->clear_frontends11 != nullptr) module->clear_frontends11(&temporal_callbacks_active);
    if (module->clear_frontends12 != nullptr) module->clear_frontends12(&temporal_callbacks_active);
  }
  temporal_backend::client::GuideSubmission::CollectRetired();
  temporal_backend::StandaloneDepthDx11::PollRetired();
}
