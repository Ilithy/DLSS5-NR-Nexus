/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Native DX12 DLSS-G calls handled by the game's own physical Streamline
// presenter. No call here submits a list or acquires a presentation queue.
namespace native_game_xefg {
namespace recording = temporal_backend::standalone_xefg::game_recording;
namespace compatibility = temporal_backend::standalone_xefg::compatibility;
namespace tensor = temporal_backend::standalone_xefg::tensor;
namespace fg_ui_composition = temporal_backend::fg_ui_composition;
using Microsoft::WRL::ComPtr;

inline HMODULE image = nullptr;
inline HMODULE low_latency_image = nullptr;
inline compatibility::Activation activation;
inline bool active = false;
inline std::atomic_uint32_t capacity{0};
inline std::filesystem::path tensor_asset;
inline constexpr uint32_t kLiveCapacity = compatibility::MAX_INTERPOLATIONS;

inline bool Prepare(const std::filesystem::path& source_fg, const std::filesystem::path& source_ll,
                    std::filesystem::path acceleration_asset, uint32_t interpolations) {
  if (active) return interpolations <= capacity;
  if (image || low_latency_image || interpolations == 0) return false;
  const auto fg_path = source_fg.lexically_normal().make_preferred();
  const auto ll_path = source_ll.lexically_normal().make_preferred();
  if (!fg_path.is_absolute() || !ll_path.is_absolute()
      || GetModuleHandleW(fg_path.c_str()) || GetModuleHandleW(ll_path.c_str())
      || !fg::xefg::ReserveStandaloneImages(fg_path.c_str(), ll_path.c_str())) return false;
  constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
  low_latency_image = LoadLibraryExW(ll_path.c_str(), nullptr, flags);
  image = LoadLibraryExW(fg_path.c_str(), nullptr, flags);
  if (image && low_latency_image && fg::xefg::AdmitStandaloneImages(
          fg_path.c_str(), ll_path.c_str(), image, low_latency_image, nullptr)) {
    uint32_t prepared = 0;
    const auto activation_state = activation.Install(image, low_latency_image, fg_path, ll_path, kLiveCapacity);
    if (activation_state == compatibility::State::ENABLED) {
      prepared = kLiveCapacity;
    } else if (interpolations == 1 && !compatibility::HasUnrestoredImage()
               && compatibility::MatchesImage(image, fg_path, compatibility::XEFG_IMAGE)) {
      // The original fixed 2x route does not need the compatibility edits.
      prepared = 1;
    }
    if (prepared != 0) {
      tensor_asset = std::move(acceleration_asset);
      active = true;
      capacity.store(prepared, std::memory_order_release);
      return true;
    }
  }
  if (!compatibility::HasUnrestoredImage()) {
    if (image) FreeLibrary(image);
    if (low_latency_image) FreeLibrary(low_latency_image);
    image = nullptr;
    low_latency_image = nullptr;
    fg::xefg::ReleaseStandaloneImages();
  }
  return false;
}

#if defined(NR_NEXUS_DEV_CONTROL)
struct SlotCopyObservation {
  std::shared_mutex mutex;
  std::atomic_bool armed = false;
  uintptr_t feature = 0;
  uintptr_t device = 0;
  std::array<uintptr_t, 2> sdk_outputs{};
  int64_t expires_ns = 0;
  bool reported_intermediate = false;
  struct Copy {
    uintptr_t source = 0;
    uintptr_t destination = 0;
    output_framerate::OutputIdentity output;
    int64_t recorded_ns = 0;
    uint64_t list = 0;
    uint64_t generation = 0;
    std::shared_ptr<const submission::RecordingStatus> status;
    uint64_t accepted_scope = 0;
    bool completed_before_present = false;
  } copy;
};
inline SlotCopyObservation slot_copy_observation;

inline void ArmSlotCopyObservation(uintptr_t feature, uintptr_t device,
    ID3D12Resource* real, ID3D12Resource* interpolated) {
  auto& state = slot_copy_observation;
  std::lock_guard lock(state.mutex);
  state.feature = feature;
  state.device = device;
  state.sdk_outputs = {
      reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(real)),
      reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(interpolated))};
  state.expires_ns = output_framerate::NowNs() + 2'000'000'000;
  state.reported_intermediate = false;
  state.copy = {};
  state.armed.store(true, std::memory_order_release);
}

inline void ObserveSlotCandidateCopy(ID3D12GraphicsCommandList* list, ID3D12Resource* source_resource, ID3D12Resource* destination_resource,
    uintptr_t source, uintptr_t destination, bool whole) {
  auto& state = slot_copy_observation;
  if (!state.armed.load(std::memory_order_acquire) || !source || !destination || source == destination) return;
  std::lock_guard lock(state.mutex);
  const auto now = output_framerate::NowNs();
  if (now >= state.expires_ns) {
    state.armed.store(false, std::memory_order_release);
    state.copy = {};
    return;
  }
  if (state.copy.list && state.copy.destination == destination) state.copy = {};
  if (!whole || state.copy.list || std::ranges::find(state.sdk_outputs, source) == state.sdk_outputs.end()) return;
  const auto output = output_framerate::FindPresentOutput(state.device, destination);
  if (!output || output.device != state.device) {
    if (!state.reported_intermediate) {
      namespace timing = temporal_backend::xefg_stage_timing;
      state.reported_intermediate = true;
      TraceLoggingWrite(timing::Provider(), "NativeFgXeFGCopyIntermediate", TraceLoggingLevel(5),
          TraceLoggingUInt64(state.feature, "Feature"), TraceLoggingUInt64(source, "SdkOutput"),
          TraceLoggingUInt64(destination, "UnregisteredDestination"));
    }
    return;
  }
  const auto from = source_resource->GetDesc();
  const auto to = destination_resource->GetDesc();
  if (from.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || from.Dimension != to.Dimension
      || from.Width != to.Width || from.Height != to.Height || from.Format != to.Format
      || from.MipLevels != 1 || to.MipLevels != 1 || from.DepthOrArraySize != 1 || to.DepthOrArraySize != 1
      || from.SampleDesc.Count != 1 || to.SampleDesc.Count != 1 || from.SampleDesc.Quality != to.SampleDesc.Quality) return;
  const auto identity = submission::ListIdentity(list, false);
  if (!identity || (identity >> 63)) return;
  const std::lock_guard tracker_lock(submission::tracker_mutex);
  const auto tracked = submission::tracked_lists.find(identity);
  if (tracked == submission::tracked_lists.end()) return;
  const auto recording = tracked->second.generations.find(tracked->second.current);
  if (recording == tracked->second.generations.end() || recording->second.uses.empty()) return;
  state.copy = {.source = source, .destination = destination, .output = output, .recorded_ns = now,
      .list = identity, .generation = recording->first, .status = recording->second.status};
}

inline void ObserveSlotCandidatePresent(const output_framerate::OutputIdentity& output, uintptr_t backbuffer,
    uintptr_t sdk_chain, uint64_t scope, uint64_t physical, int64_t begin_ns, bool before_present) {
  auto& state = slot_copy_observation;
  if (!output || !scope || !physical || !state.armed.load(std::memory_order_acquire)) return;
  std::lock_guard lock(state.mutex);
  if (output_framerate::NowNs() >= state.expires_ns) {
    state.armed.store(false, std::memory_order_release);
    state.copy = {};
    return;
  }
  auto& copy = state.copy;
  if (!copy.list || copy.output != output || copy.destination != backbuffer || copy.recorded_ns >= begin_ns) return;
  if (before_present) {
    // Read a proof the real owner already created. No tracking, fence or GPU work is added.
    const std::lock_guard tracker_lock(submission::tracker_mutex);
    copy.completed_before_present = copy.status && copy.status->completed_healthy
        && copy.status->completed_native_forward && copy.status->completed_submission_count == 1;
    bool queued_once = false;
    if (const auto tracked = submission::tracked_lists.find(copy.list); tracked != submission::tracked_lists.end()) {
      const auto recording = tracked->second.generations.find(copy.generation);
      if (recording != tracked->second.generations.end() && !recording->second.unreserved_submissions
          && recording->second.submissions.size() == 1 && recording->second.submissions.front().healthy_native_forward) {
        const auto fact = submission::ReadSubmission(recording->second.submissions.front());
        copy.completed_before_present = fact.state == submission::SubmissionProofState::kComplete;
        queued_once = fact.state == submission::SubmissionProofState::kInFlight;
      }
    }
    if (copy.completed_before_present || queued_once) copy.accepted_scope = scope;
    return;
  }
  if (copy.accepted_scope != scope) return;
  namespace timing = temporal_backend::xefg_stage_timing;
  // SDK success is not physical DXGI delivery. The ETL reader joins it separately.
  TraceLoggingWrite(timing::Provider(), "NativeFgXeFGCopySdkCandidate", TraceLoggingLevel(5),
      TraceLoggingUInt64(state.feature, "Feature"),
      TraceLoggingUInt64(copy.source, "SdkOutput"),
      TraceLoggingUInt64(copy.destination, "CopiedPhysicalBackbuffer"),
      TraceLoggingUInt64(output.swapchain, "Output"),
      TraceLoggingUInt64(sdk_chain, "SdkSwapchain"),
      TraceLoggingUInt64(output.device, "Device"),
      TraceLoggingUInt64(output.generation, "OutputGeneration"),
      TraceLoggingUInt64(copy.list, "CopyList"),
      TraceLoggingUInt64(copy.generation, "CopyRecording"),
      TraceLoggingUInt64(scope, "SdkPresentCall"),
      TraceLoggingUInt64(physical, "PhysicalPresentCall"),
      TraceLoggingInt64(copy.recorded_ns, "CopyRecordedNs"),
      TraceLoggingInt64(begin_ns, "PresentBeganNs"),
      TraceLoggingBool(copy.completed_before_present, "CompletedBeforeSdkPresent"));
  state.armed.store(false, std::memory_order_release);
  state.copy = {};
}
#endif
struct Slot {
  recording::Source input;
  std::shared_ptr<submission::RecordingStatus> capture;
  std::array<ComPtr<ID3D12Resource>, 7> owned;
  std::optional<native_hdr_pair::Profile> renderer_profile;
  std::array<ComPtr<ID3D12DescriptorHeap>, 5> renderer_heaps;
  bool alpha_plane = false;
  bool hud = false;
};

struct Session {
  tensor::Adapter tensor_adapter;
  recording::Recorder model;
  std::shared_ptr<submission::RecordingStatus> model_recording;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12Resource> flags;
  std::array<ComPtr<ID3D12Resource>, 5> generated;
  ComPtr<ID3D12Resource> regional_composite;
  ComPtr<ID3D12PipelineState> renderer_pipeline;
  std::vector<std::unique_ptr<Slot>> slots;
  size_t source_capacity = 3;
  output_framerate::OutputIdentity capacity_output;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool reported_slot_pressure = false;
#endif
  Slot* current = nullptr;
  Slot* previous = nullptr;
  uint64_t bases_prepared = 0, groups_recorded = 0, phases_recorded = 0, direct_composites = 0;
  uint64_t tensor_recorded_launches = 0;
  uint32_t expected = 1;
  uint32_t total = 0;
  bool paired = false;
  bool bypass = false;
  bool skip_generation = false;
  bool source_rendered = false;
  bool invalid = false;
  uint64_t frame_id = 0;
  uint64_t history_epoch = 0;
  output_framerate::OutputIdentity group_output;
  const void* base_identity = nullptr;
  temporal_guides::Rect base_window;
};

inline std::unordered_map<const NVSDK_NGX_Handle*, std::unique_ptr<Session>> sessions;
struct CreatedFeature {
  ComPtr<ID3D12Device> device;
  output_framerate::OutputIdentity output;
};
inline std::unordered_map<const NVSDK_NGX_Handle*, CreatedFeature> created_features;
// A disconnected owner may leave a replayable recording pinned at unload.
inline auto& retiring = *new std::vector<std::unique_ptr<Session>>;
inline output_framerate::OutputIdentity recorded_output;
inline uint64_t recorded_ns = 0;
inline uint32_t recorded_multiplier = 0;


inline void Collect() {
  std::erase_if(retiring, [](const auto& value) {
    return submission::ResourceReleasable(value.get()) && value->model.Destroy();
  });
}

inline void Retire(std::unique_ptr<Session> session) {
  if (session->bases_prepared) {
    std::ostringstream outcome;
    outcome << "original Streamline XeSS recorder summary: bases_prepared=" << session->bases_prepared
            << " complete_groups_recorded=" << session->groups_recorded << " phases_recorded=" << session->phases_recorded
            << " direct_hud_composites=" << session->direct_composites
            << " source_slots=" << session->slots.size() << '/' << session->source_capacity;
    if (!tensor_asset.empty()) {
      const auto counts = session->tensor_adapter.Stats();
      outcome << " tensor_recorded_launches=" << session->tensor_recorded_launches
              << " tensor_matched_pipelines=" << counts.matched;
    }
    LogPresent(reshade::log::level::info,outcome.str());
  }
  retiring.push_back(std::move(session));
}

inline void Release(const NVSDK_NGX_Handle* handle) {
  auto extracted = sessions.extract(handle);
  if (!extracted.empty()) Retire(std::move(extracted.mapped()));
  Collect();
}

inline void Shutdown() {
  for (auto& [handle, session] : sessions) {
    Retire(std::move(session));
  }
  sessions.clear();
  created_features.clear();
  Collect();
  if (!retiring.empty() || !active) return;
  activation.Retire();
  if (compatibility::HasUnrestoredImage()) return;
  FreeLibrary(image);
  FreeLibrary(low_latency_image);
  low_latency_image = nullptr;
  image = nullptr;
  capacity = 0;
  tensor_asset.clear();
  active = false;
  fg::xefg::ReleaseStandaloneImages();
}

using Region = temporal_guides::Rect;

inline bool SimpleTexture(const D3D12_RESOURCE_DESC& desc) {
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.DepthOrArraySize == 1
      && desc.MipLevels == 1 && desc.SampleDesc.Count == 1 && desc.Width <= UINT32_MAX
      && desc.Format != DXGI_FORMAT_UNKNOWN;
}

inline Region FullRegion(const D3D12_RESOURCE_DESC& desc) {
  return {0, 0, static_cast<uint32_t>(desc.Width), desc.Height};
}

inline std::optional<Region> ReadRegion(const NVSDK_NGX_Parameter* parameters,
    const D3D12_RESOURCE_DESC& desc, const std::array<const char*, 4>& fields, Region fallback) {
  if (!SimpleTexture(desc)) return std::nullopt;
  Region window{GetUInt(parameters, fields[0], fallback.x), GetUInt(parameters, fields[1], fallback.y),
      GetUInt(parameters, fields[2], fallback.width), GetUInt(parameters, fields[3], fallback.height)};
  if (window == Region{}) window = fallback;
  if (!SubrectFits(window.x, window.y, window.width, window.height, desc)) return std::nullopt;
  return window;
}

inline std::optional<Region> ColourRegion(const NVSDK_NGX_Parameter* parameters,
    const D3D12_RESOURCE_DESC& desc, const D3D12_RESOURCE_DESC& base_desc,
    const Region& window, const std::array<const char*, 4>& fields) {
  if (!SimpleTexture(desc)) return std::nullopt;
  return NativeFgColourWindow(parameters, desc, base_desc, window, fields);
}

// NGX's deprecated BackbufferSubrect fields cover both source and outputs.
// The new InputBackbufferSubrect fields do not authorize an output offset.
inline std::optional<Region> OutputRegion(const NVSDK_NGX_Parameter* parameters,
    const D3D12_RESOURCE_DESC& desc, const Region& source, const Region& legacy,
    const std::array<const char*, 4>& fields) {
  if (!SimpleTexture(desc) || desc.Width < source.width || desc.Height < source.height) return std::nullopt;
  const auto compact = desc.Width == source.width && desc.Height == source.height;
  const Region fallback = compact ? FullRegion(desc)
      : (legacy.width == source.width && legacy.height == source.height ? legacy : Region{});
  const auto region = ReadRegion(parameters,desc,fields,fallback);
  if (!region || region->width != source.width || region->height != source.height) return std::nullopt;
  return region;
}

enum class OutsideRegion { Unchanged, CopyBase, Unsupported };

inline OutsideRegion OutputOutsideRegion(const Region& base, const Region& input,
                                         const Region& target, const Region& output, bool only_inside) {
  if (only_inside || output == target) return OutsideRegion::Unchanged;
  if (base == target && input == output) return OutsideRegion::CopyBase;
  return OutsideRegion::Unsupported;
}
enum class PhaseColourDelivery { Interpolate, BaseOnly, Unsupported };

inline PhaseColourDelivery ChoosePhaseColourDelivery(OutsideRegion interpolated, OutsideRegion real,
                                                      uint32_t phase, bool can_disable) {
  if (real == OutsideRegion::Unsupported) return PhaseColourDelivery::Unsupported;
  if (interpolated != OutsideRegion::Unsupported) return PhaseColourDelivery::Interpolate;
  // The feature is already owned after phase one; never mix models mid-pair.
  return phase > 1 && can_disable ? PhaseColourDelivery::BaseOnly : PhaseColourDelivery::Unsupported;
}
inline bool SnapshotAliasesCallerOutput(std::span<ID3D12Resource* const> inputs,
                                       const void* interpolated, const void* writable_real) {
  for (auto* input : inputs) {
    if (!input) continue;
    const auto* identity = renodx::utils::directx::NativeIdentity(input);
    if (identity && (identity == interpolated || identity == writable_real)) return true;
  }
  return false;
}
inline bool PrepareImages(Session* state, const recording::Configuration& requested) {
  if (state->model.Ready() && state->model.Format() != requested) return false;
  const auto prepare_model = [&](ID3D12Device* model_device) {
    return state->model.Setup(image, capacity > 1 ? compatibility::State::ENABLED : compatibility::State::STOCK,
                             capacity, model_device, requested);
  };
  if (!state->model.Ready() && !tensor_asset.empty()
      && state->tensor_adapter.InitializeDevice(state->device.Get(), tensor_asset,
          +[](IUnknown* object) noexcept {
            renodx::utils::directx::NativeFromReShadeProxy(&object);
            return object;
          }) && !prepare_model(state->tensor_adapter.Device())) {
    // This context has not recorded any work. Dispose of it before trying the
    // original device so a rejected accelerator does not change the FG owner.
    if (!state->model.Destroy()) return false;
    state->tensor_adapter.Reset();
  }
  if (!state->model.Ready() && !prepare_model(state->device.Get())) return false;
  if (state->flags) return true;
  constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
  constexpr D3D12_RESOURCE_DESC desc{
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 8, .Height = 1, .DepthOrArraySize = 1,
      .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
  };
  if (FAILED(state->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&state->flags)))) return false;
  const D3D12_RANGE interval{0, 0};
  void* mapped = nullptr;
  if (FAILED(state->flags->Map(0, &interval, &mapped)) || !mapped) return false;
  const uint32_t choices[]{0, 1};
  std::memcpy(mapped, choices, sizeof(choices));
  state->flags->Unmap(0, nullptr);
  return true;
}

#if defined(NR_NEXUS_DEV_CONTROL)
struct SnapshotCpuTiming {
  uint64_t describe = 0, track = 0, barriers = 0, copy = 0;
  static uint64_t Now() { return temporal_backend::xefg_stage_timing::Qpc(); }
};
#endif

inline bool CopyInput(ID3D12GraphicsCommandList* list, ID3D12Device* device, ID3D12Resource* source,
                      D3D12_RESOURCE_STATES source_state, ComPtr<ID3D12Resource>* target, bool depth_plane, const Region* crop
#if defined(NR_NEXUS_DEV_CONTROL)
                      , SnapshotCpuTiming* timing
#endif
                      ) {
#if defined(NR_NEXUS_DEV_CONTROL)
  auto stamp = (timing ? timing->Now() : 0);
  const auto record = [&](uint64_t SnapshotCpuTiming::* stage) {
    if (timing == nullptr) return;
    const auto now = timing->Now();
    timing->*stage += now-stamp;
    stamp=now;
  };
#endif
  if (!source) return false;
  const auto desc = source->GetDesc();
  if (!SimpleTexture(desc)) return false;
  const auto region = (crop != nullptr ? *crop : FullRegion(desc));
  if (crop != nullptr && (depth_plane || !SubrectFits(region.x, region.y, region.width, region.height, desc))) return false;
  constexpr auto state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  if (*target) {
    const auto other = (*target)->GetDesc();
    if (other.Width != region.width || other.Height != region.height || other.Format != desc.Format) target->Reset();
  }
  if (!*target) {
    ID3D12Resource* image = nullptr;
    if (!CreateScratchTexture(device, region.width, region.height, desc.Format,
                              D3D12_RESOURCE_FLAG_NONE, state, &image, L"" NR_NEXUS_NAME " direct XeSS input")) return false;
    target->Attach(image);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (timing) {
    record(&SnapshotCpuTiming::describe);
    submission::TrackUse(list,source);
    submission::TrackUse(list,target->Get());
    record(&SnapshotCpuTiming::track);
    Transition(list,source,source_state,D3D12_RESOURCE_STATE_COPY_SOURCE,0u);
    Transition(list,target->Get(),state,D3D12_RESOURCE_STATE_COPY_DEST,0u);
    record(&SnapshotCpuTiming::barriers);
    D3D12_TEXTURE_COPY_LOCATION input{}, copy{};
    input.pResource=source;
    input.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    copy.pResource=target->Get();
    copy.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX box{region.x,region.y,0,region.x+region.width,region.y+region.height,1};
    list->CopyTextureRegion(&copy,0,0,0,&input,depth_plane ? nullptr : &box);
    record(&SnapshotCpuTiming::copy);
    Transition(list,target->Get(),D3D12_RESOURCE_STATE_COPY_DEST,state,0u);
    Transition(list,source,D3D12_RESOURCE_STATE_COPY_SOURCE,source_state,0u);
    record(&SnapshotCpuTiming::barriers);
    return true;
  }
#endif
  if (depth_plane) {
    // A depth subresource requires a full plane copy and a null source box.
    // The model does not consume the stencil plane.
    submission::TrackUse(list,source);
    submission::TrackUse(list,target->Get());
    Transition(list,source,source_state,D3D12_RESOURCE_STATE_COPY_SOURCE,0u);
    Transition(list,target->Get(),state,D3D12_RESOURCE_STATE_COPY_DEST,0u);
    D3D12_TEXTURE_COPY_LOCATION input{}, copy{};
    input.pResource=source;
    input.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    copy.pResource=target->Get();
    copy.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&copy,0,0,0,&input,nullptr);
    Transition(list,target->Get(),D3D12_RESOURCE_STATE_COPY_DEST,state,0u);
    Transition(list,source,D3D12_RESOURCE_STATE_COPY_SOURCE,source_state,0u);
  } else {
    fg_service::CopyColor(list,target->Get(),state,source,source_state,region.x,region.y,0,0,region.width,region.height);
  }
  return true;
}

inline void ExplainAdmission(const char* reason) {
  // One report per distinct contract failure, not one per interpolated phase.
  static std::unordered_set<std::string_view> seen;
  if (seen.insert(reason).second) LogPresent(reshade::log::level::info,
      std::string("original Streamline XeSS recording unavailable: ") + reason);
}

#if defined(NR_NEXUS_DEV_CONTROL)
struct ScopedPhaseGpuTiming {
  ID3D12GraphicsCommandList* list;
  bool active = false;
  void Mark(uint32_t stage) const {
    if (active) gpu_timers::Mark(list,stage);
  }
  void Tail(bool copied_real) const {
    if (active) gpu_timers::MarkNativeXeFgTail(list,copied_real);
  }
  ~ScopedPhaseGpuTiming() {
    if (active) gpu_timers::End(list);
  }
};

struct ScopedPhaseCpuTiming {
  const std::pair<uint64_t,uint64_t> recording;
  const uint32_t count, phase;
  const uint64_t begin;
  const uint64_t begin_cycles;
  uint64_t snapshot_cycles = 0;
  SnapshotCpuTiming snapshot_cpu;
  uint64_t layout = 0, slot = 0, transition = 0, guides = 0, hud = 0;
  uint64_t snapshots = 0, dependencies = 0, model = 0, composition = 0;
  bool generated = false;
  bool gpu_sample = false;
  ~ScopedPhaseCpuTiming() {
    if (!begin) return;
    namespace timing = temporal_backend::xefg_stage_timing;
    TraceLoggingWrite(timing::Provider(),"GameNativeXeFgPhaseCpu",TraceLoggingLevel(5),
        TraceLoggingUInt64(recording.first,"List"),TraceLoggingUInt64(recording.second,"Recording"),
        TraceLoggingUInt32(count,"Count"),TraceLoggingUInt32(phase,"Phase"),
        TraceLoggingUInt64(begin,"BeginQpc"),TraceLoggingUInt64(layout,"LayoutQpc"),TraceLoggingUInt64(slot,"SlotQpc"),
        TraceLoggingUInt64(transition,"TransitionQpc"),TraceLoggingUInt64(guides,"GuidesQpc"),
        TraceLoggingUInt64(hud,"HudQpc"),TraceLoggingUInt64(snapshots,"SnapshotsQpc"),
        TraceLoggingUInt64(dependencies,"DependenciesQpc"),TraceLoggingUInt64(model,"ModelRecordedQpc"),
        TraceLoggingUInt64(composition,"CompositionQpc"),TraceLoggingUInt64(timing::Qpc(),"EndQpc"),
        TraceLoggingBool(generated,"Generated"),TraceLoggingBool(gpu_sample,"GpuSample"),
        TraceLoggingUInt64(begin_cycles,"BeginCycles"),TraceLoggingUInt64(snapshot_cycles,"SnapshotCycles"),
        TraceLoggingUInt64(snapshot_cpu.describe,"DescribeTicks"),TraceLoggingUInt64(snapshot_cpu.track,"TrackTicks"),
        TraceLoggingUInt64(snapshot_cpu.barriers,"BarrierTicks"),TraceLoggingUInt64(snapshot_cpu.copy,"CopyCallTicks"));
  }
  uint64_t Now() const noexcept { return begin ? temporal_backend::xefg_stage_timing::Qpc() : 0; }
};
#endif

inline std::optional<NVSDK_NGX_Result> Evaluate(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters, const NativePreFgBindings& prepared,
    const void* source_identity, const output_framerate::OutputIdentity& owner, uint64_t history_epoch) {
  if (!active || !list || !handle || !parameters) return {};
  auto found = sessions.find(handle);
  uint32_t count = 1, phase = 1;
  GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, &count);
  GetUIntIfPresent(parameters, NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, &phase);
  if (count == 0 || count > capacity || phase == 0 || phase > count) {
    ExplainAdmission("phase count or index");
    if (found != sessions.end() && !found->second->bypass && found->second->expected > 1
        && found->second->expected <= found->second->total) {
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    }
    return {};
  }
  if (phase == 1 && (!IndependentFgEnabledForEngine(kDlssMfgEngine)
        || fg::input::route.Selected() != fg::input::Source::DLSS_G || fg::xefg::OwnsStream())) return {};
  if (found == sessions.end()) {
    if (phase != 1) return {};
    auto value = std::make_unique<Session>();
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&value->device)))) return {};
    found = sessions.emplace(handle,std::move(value)).first;
  }
  auto& s = *found->second;
  auto* base = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_Backbuffer);
  auto* output = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_OutputInterpolated);
  auto* real = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_OutputReal);
  auto* flags = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_OutputDisableInterpolation);
  const auto list_recording = submission::RecordingIdentity(list);
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace phase_trace = temporal_backend::xefg_stage_timing;
  const auto entry = phase_trace::Enabled() ? phase_trace::ReadThreadPoint() : phase_trace::ThreadPoint{};
  ScopedPhaseCpuTiming timing{list_recording,count,phase,entry.qpc,entry.cycles};
#endif
  // Present NR may substitute the enhanced colour for only the first phase.
  // Use the application's unchanged parameter to recognize later phases.
  const auto* base_identity = source_identity;
  const auto failed = [] { return std::optional<NVSDK_NGX_Result>(NVSDK_NGX_Result_FAIL_InvalidParameter); };
  if (phase != 1 && s.bypass) return {};
  ComPtr<ID3D12Device> caller_device;
  const auto caller_identity = SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&caller_device)))
      ? renodx::utils::directx::NativeIdentity(caller_device.Get()) : nullptr;
  const auto device_identity = reinterpret_cast<uintptr_t>(caller_identity);
  if (caller_identity == nullptr || renodx::utils::directx::NativeIdentity(s.device.Get()) != caller_identity
      || (owner && owner.device != device_identity)) {
    ExplainAdmission("NGX command list device does not own the admitted game output");
    if (phase == 1) { s.bypass = true; s.paired = false; return {}; }
    return failed();
  }
  const auto capacity_owner = (owner ? owner : prepared.observed_output);
#if defined(NR_NEXUS_DEV_CONTROL)
  uintptr_t capacity_native = 0;
  HRESULT capacity_result = S_FALSE;
  uint32_t reported_buffers = 0;
#endif
  if (phase == 1) {
    if (capacity_owner && capacity_owner != s.capacity_output && capacity_owner.device == device_identity) {
      if (const auto native = output_framerate::NativeSwapchain(capacity_owner)) {
        ComPtr<IDXGISwapChain> swapchain;
        DXGI_SWAP_CHAIN_DESC desc{};
        auto query = reinterpret_cast<IUnknown*>(native)->QueryInterface(IID_PPV_ARGS(&swapchain));
        if (SUCCEEDED(query)) query = swapchain->GetDesc(&desc);
#if defined(NR_NEXUS_DEV_CONTROL)
        capacity_native = native;
        capacity_result = query;
        reported_buffers = desc.BufferCount;
#endif
        if (SUCCEEDED(query) && desc.BufferCount != 0
            && desc.BufferCount <= DXGI_MAX_SWAP_CHAIN_BUFFERS) {
          // Keep the previous source in addition to the physical ring. A
          // higher budget allows demand allocation, never eager recreation.
          s.source_capacity = std::max(s.source_capacity, size_t(desc.BufferCount) + 1);
          s.capacity_output = capacity_owner;
        }
      }
    }
  }
  unsigned long long frame_id = 0;
  parameters->Get(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &frame_id);
  int enable = 1;
  if (NVSDK_NGX_FAILED(parameters->Get("DLSSG.EnableInterp", &enable))) {
    uint32_t flag = 1;
    GetUIntIfPresent(parameters, "DLSSG.EnableInterp", &flag);
    enable = flag != 0;
  }
  if (phase == 1) Collect();
  if (!base || !output || output == base || output == real || !list_recording.first || !list_recording.second
      || (flags && (flags->GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || flags->GetDesc().Width < 4))) {
    ExplainAdmission("caller resources or command-list identity");
    if (phase == 1) { s.bypass = true; s.paired = false; return {}; }
    return failed();
  }
  const auto base_desc = base->GetDesc();
  const auto dst_desc = output->GetDesc();
  const auto compatible = [&base_desc](const D3D12_RESOURCE_DESC& desc) {
    return SimpleTexture(desc) && fg_ui_composition::FormatFamily(desc.Format) == fg_ui_composition::FormatFamily(base_desc.Format);
  };
  constexpr std::array backbuffer_fields{NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight};
  constexpr std::array legacy_backbuffer_fields{NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_BackbufferSubrectHeight};
  constexpr std::array interpolated_fields{NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectHeight};
  constexpr std::array real_fields{NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseX,
      NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectWidth,
      NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectHeight};
  const auto legacy = ReadRegion(parameters,base_desc,legacy_backbuffer_fields,FullRegion(base_desc));
  const auto base_window = (legacy ? ReadRegion(parameters,base_desc,backbuffer_fields,*legacy) : std::nullopt);
  const auto out_window = (base_window ? OutputRegion(parameters,dst_desc,*base_window,*legacy,interpolated_fields)
                                      : std::nullopt);
  const auto real_window = (!real || !base_window ? std::optional<Region>{}
      : OutputRegion(parameters,real->GetDesc(),*base_window,*legacy,real_fields));
  const auto* output_identity = renodx::utils::directx::NativeIdentity(output);
  const auto* real_identity = real ? renodx::utils::directx::NativeIdentity(real) : nullptr;
  const bool aliases = !output_identity || output_identity == renodx::utils::directx::NativeIdentity(base)
      || output_identity == real_identity;
  if (!base_window || !out_window || !compatible(dst_desc) || aliases
      || (real && (!real_window || !compatible(real->GetDesc())
                   || (*real_window != *base_window && renodx::utils::directx::SameNativeObject(real, base))))) {
    ExplainAdmission("caller colour geometry or alias");
    if (phase == 1) { s.bypass = true; s.paired = false; return {}; }
    return failed();
  }
  const bool regional = *base_window != FullRegion(base_desc);
  if (!regional && (*out_window != FullRegion(dst_desc) || (real && *real_window != FullRegion(real->GetDesc())))) {
    ExplainAdmission("caller colour geometry or alias");
    if (phase == 1) { s.bypass = true; s.paired = false; return {}; }
    return failed();
  }
  // NGX's default fills the surrounding pixels from the uninterpolated
  // base; UpdateOnlyInsideExtents permits existing destination pixels.
  const bool only_inside = (GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_EvalFlags)
                            & NVSDK_NGX_DLSSG_EvalFlags_UpdateOnlyInsideExtents) != 0;
  const auto base_full = FullRegion(base_desc);
  const auto output_full = FullRegion(dst_desc);
  const auto output_outside = OutputOutsideRegion(base_full, *base_window, output_full, *out_window, only_inside);
  const auto real_outside = real && real_identity != base_identity
      ? OutputOutsideRegion(base_full, *base_window, FullRegion(real->GetDesc()), *real_window, only_inside)
      : OutsideRegion::Unchanged;
  const auto colour_delivery = ChoosePhaseColourDelivery(output_outside, real_outside, phase, flags != nullptr);
  if (colour_delivery == PhaseColourDelivery::Unsupported) {
    ExplainAdmission("no mapping for surrounding base pixels");
    if (phase == 1) { s.bypass = true; s.paired = false; return {}; }
    return failed();
  }
  const Region compact{0, 0, base_window->width, base_window->height};
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto output_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  constexpr auto producer_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
#if defined(NR_NEXUS_DEV_CONTROL)
  const uint64_t source_sample = s.bases_prepared + (phase == 1 ? 1 : 0);
  const ScopedPhaseGpuTiming gpu{list,timing.begin && source_sample != 0 && source_sample % 4 == 0
      && gpu_timers::BeginNativeXeFgPhase(list,s.device.Get(),static_cast<uint32_t>(base_desc.Width),
                                         base_desc.Height,source_sample,phase)};
  timing.gpu_sample=gpu.active;
#endif
  if (phase == 1) {
    // If admission declines this phase, the caller may only use native NGX
    // for this whole group. Invalidate our pair rather than borrowing a frame
    // produced under another ownership or resize interval.
    s.bypass = true;
    const auto reject = [&s](const char* reason) -> std::optional<NVSDK_NGX_Result> {
      s.paired = false;
      ExplainAdmission(reason);
      return {};
    };
    if (s.invalid || base_desc.Width > UINT32_MAX
        || (dst_desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM && dst_desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)) {
      return reject("output format or retired recorder");
    }
    auto* motion = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_MVecs);
    auto* depth = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_Depth);
    auto* game_hudless = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_HUDLess);
    auto* alpha = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_UIAlpha);
    const bool alpha_plane = alpha != nullptr;
    if (!alpha) alpha = PreFgResource(parameters,NVSDK_NGX_DLSSG_Parameter_UI);
    const auto* hudless_identity = game_hudless ? renodx::utils::directx::NativeIdentity(game_hudless) : nullptr;
    const bool hud = game_hudless && hudless_identity != base_identity;
    constexpr std::array hudless_fields{NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseX,
        NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectWidth,
        NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectHeight};
    constexpr std::array ui_fields{NVSDK_NGX_DLSSG_Parameter_UISubrectBaseX,
        NVSDK_NGX_DLSSG_Parameter_UISubrectBaseY, NVSDK_NGX_DLSSG_Parameter_UISubrectWidth,
        NVSDK_NGX_DLSSG_Parameter_UISubrectHeight};
    constexpr std::array alpha_fields{NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectBaseX,
        NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectWidth,
        NVSDK_NGX_DLSSG_Parameter_UIAlphaSubrectHeight};
    auto* application_hudless = prepared.inputs[0].original ? prepared.inputs[0].original.Get() : game_hudless;
    const auto* application_hudless_identity = application_hudless == game_hudless ? hudless_identity
        : renodx::utils::directx::NativeIdentity(application_hudless);
    if (application_hudless && application_hudless_identity == base_identity) {
      const auto application_window = ColourRegion(parameters, application_hudless->GetDesc(), base_desc,
                                                    *base_window, hudless_fields);
      // A second view of B is not the same image if it names a different
      // rectangle. Preserve the application's compositor for that layout.
      if (!application_window || *application_window != *base_window) return reject("aliased HUD-less viewport");
    }
    const auto hudless_window = (hud ? ColourRegion(parameters,game_hudless->GetDesc(),base_desc,*base_window,hudless_fields)
                                     : base_window);
    // NR may already have proved and consumed the game's renderer UI layer.
    // This exact snapshot does not depend on an optional NGX UI parameter.
    const auto* renderer = (hud && !alpha && !regional ? prepared.renderer_hud.get() : nullptr);
    if (renderer != nullptr) {
      const auto scene = renderer->scene->GetDesc();
      const auto ui = renderer->ui->GetDesc();
      if (dst_desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM
          || (dst_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0
          || !prepared.original_backbuffer || !prepared.inputs[0].original
          || scene.Width != base_desc.Width || scene.Height != base_desc.Height
          || ui.Width != base_desc.Width || ui.Height != base_desc.Height) return reject("renderer HUD layout");
      if (!s.renderer_pipeline
          && (!EnsureCodecRootSignature(s.device.Get())
              || !CreateCodecPipelineState(s.device.Get(), __present_renderer_recompose,
                  s.renderer_pipeline.GetAddressOf(), L"" NR_NEXUS_NAME " XeSS renderer HUD",
                  "XeSS renderer HUD", codec_pipeline.root_signature, true))) return reject("renderer HUD pipeline");
      alpha = renderer->ui.Get();
    }
    const auto alpha_window = (renderer != nullptr ? std::optional(FullRegion(alpha->GetDesc()))
        : hud && alpha ? ColourRegion(parameters,alpha->GetDesc(),base_desc,*base_window,
                                      alpha_plane ? alpha_fields : ui_fields) : std::nullopt);
    if (hud && (!alpha_window || !hudless_window || !compatible(game_hudless->GetDesc())
        || (!regional && (*alpha_window != FullRegion(alpha->GetDesc())
                         || *hudless_window != FullRegion(game_hudless->GetDesc()))))) {
#if defined(NR_NEXUS_DEV_CONTROL)
      static bool geometry_reported = false;  // Guarded by the native recorder's runtime lock.
      if (!geometry_reported) {
        geometry_reported = true;
        const auto describe = [](ID3D12Resource* resource, const std::optional<Region>& resolved,
                                 const std::array<const char*, 4>& keys, const NVSDK_NGX_Parameter* parameters) {
          std::ostringstream text;
          if (resource) {
            const auto desc = resource->GetDesc();
            text << desc.Width << 'x' << desc.Height << '/' << static_cast<uint32_t>(desc.Format);
          } else {
            text << "absent";
          }
          text << " declared=";
          for (const auto* key : keys) {
            uint32_t field = 0;
            if (GetUIntIfPresent(parameters, key, &field)) {
              text << field;
            } else {
              text << '-';
            }
            text << '/';
          }
          if (resolved) {
            text << " resolved=" << resolved->x << '/' << resolved->y << '/' << resolved->width << '/' << resolved->height;
          } else {
            text << " resolved=unavailable";
          }
          return text.str();
        };
        std::ostringstream evidence;
        evidence << "native XeSS HUD input: B=" << describe(base,base_window,backbuffer_fields,parameters)
                 << " H=" << describe(game_hudless,hudless_window,hudless_fields,parameters)
                 << " A=" << describe(alpha,alpha_window,alpha_plane ? alpha_fields : ui_fields,parameters)
                 << " alpha_plane=" << alpha_plane << " regional=" << regional << " count=" << count;
        LogPresent(reshade::log::level::info,evidence.str());
      }
#endif
      return reject("actual HUD alpha geometry");
    }
    constexpr std::array motion_fields{NVSDK_NGX_DLSSG_Parameter_MVecsSubrectBaseX,
        NVSDK_NGX_DLSSG_Parameter_MVecsSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_MVecsSubrectWidth,
        NVSDK_NGX_DLSSG_Parameter_MVecsSubrectHeight};
    constexpr std::array depth_fields{NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseX,
        NVSDK_NGX_DLSSG_Parameter_DepthSubrectBaseY, NVSDK_NGX_DLSSG_Parameter_DepthSubrectWidth,
        NVSDK_NGX_DLSSG_Parameter_DepthSubrectHeight};
    const auto motion_window = (motion ? ReadRegion(parameters,motion->GetDesc(),motion_fields,FullRegion(motion->GetDesc()))
                                       : std::nullopt);
    const auto depth_window = (depth ? ReadRegion(parameters,depth->GetDesc(),depth_fields,FullRegion(depth->GetDesc()))
                                     : std::nullopt);
    if (!motion_window || !depth_window || motion_window->width != depth_window->width
        || motion_window->height != depth_window->height
        || (!regional && (*motion_window != FullRegion(motion->GetDesc())
                         || *depth_window != FullRegion(depth->GetDesc())))) return reject("motion/depth geometry");
    float xscale=0, yscale=0;
    if (!GetFloatIfPresent(parameters,NVSDK_NGX_DLSSG_Parameter_MvecScaleX,xscale)
        || !GetFloatIfPresent(parameters,NVSDK_NGX_DLSSG_Parameter_MvecScaleY,yscale)
        || !std::isfinite(xscale) || !std::isfinite(yscale) || !xscale || !yscale) return reject("motion scales");
    const bool jittered = GetUInt(parameters,NVSDK_NGX_DLSSG_Parameter_MvecJittered) != 0;
    if (jittered && count > 1) return reject("jittered multi-frame guides");
    const recording::Configuration requested{
        .width = compact.width, .height = compact.height, .format = dst_desc.Format,
        .flags = (GetUInt(parameters,NVSDK_NGX_DLSSG_Parameter_DepthInverted) != 0 ? 1u : 0u) | (jittered ? 16u : 0u),
        .interpolations = capacity,
    };
    if (s.model.Ready() && s.model.Format() != requested) {
      Release(handle);
      return {};
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    timing.layout=timing.Now();
#endif
    auto* clean = (hud ? game_hudless : base);
    const auto clean_state = (prepared.inputs[0].replacement.Get() == clean || !hud ? read : producer_state);
    // The SDK's exact original clean and composite color are consumed for
    // alpha residuals. The model sees the NR-edited clean color separately.
    auto* original_base = (prepared.original_backbuffer ? prepared.original_backbuffer.Get() : base);
    auto* original_clean = (prepared.inputs[0].original ? prepared.inputs[0].original.Get() : clean);
    const auto original_clean_state = (original_clean==clean ? clean_state : producer_state);
    // All caller colour windows address subresource zero. Disjoint rectangles
    // still cannot serve as both a shader-read snapshot and a UAV destination.
    const std::array inputs{motion, depth, hud ? clean : nullptr, hud ? alpha : nullptr,
                            hud ? original_base : nullptr, hud ? original_clean : nullptr,
                            renderer ? renderer->scene.Get() : nullptr};
    if (SnapshotAliasesCallerOutput(inputs, output_identity, real_identity != base_identity ? real_identity : nullptr)) {
      return reject("caller snapshot aliases writable colour");
    }
    if (!PrepareImages(&s, requested)) { s.invalid = true; return reject("Intel context or output flags"); }
    // A failed growth affects only groups that need the missing image. The
    // already allocated lower rates remain usable on the same context.
    for (uint32_t i = 0; i < count; ++i) {
      if (s.generated[i]) continue;
      ID3D12Resource* data = nullptr;
      if (!CreateScratchTexture(s.device.Get(), requested.width, requested.height, requested.format,
                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, output_state,
                                &data, L"" NR_NEXUS_NAME " direct XeSS output")) return reject("Intel output image growth");
      s.generated[i].Attach(data);
    }
    if (regional && hud && !s.regional_composite) {
      ID3D12Resource* image = nullptr;
      if (!CreateScratchTexture(s.device.Get(),compact.width,compact.height,dst_desc.Format,
              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,output_state,&image,
              L"" NR_NEXUS_NAME " regional XeSS composite")) return reject("regional composite allocation");
      s.regional_composite.Attach(image);
    }
    const auto available_slot = [&s] {
      const auto available = std::ranges::find_if(s.slots,[&s](const auto& slot) {
        return slot.get() != s.current && submission::ResourceReleasable(slot.get());
      });
      return (available != s.slots.end() ? available->get() : nullptr);
    };
    auto* next = available_slot();
    // The ordinary submission retirement already reclaims closed recordings.
    // Do not sweep other queues, control worksets and screenshot proofs on
    // the SDK's first-phase worker while it is trying to hand off a frame.
    // Grow only within the real presentation depth instead; unretired slots
    // remain untouched even if their last GPU fence has completed.
    if (!next && s.slots.size() < s.source_capacity) {
      next = s.slots.emplace_back(std::make_unique<Slot>()).get();
    }
    if (!next) {
#if defined(NR_NEXUS_DEV_CONTROL)
      namespace timing = temporal_backend::xefg_stage_timing;
      if (!s.reported_slot_pressure && timing::Enabled()) {
        s.reported_slot_pressure = true;
        ArmSlotCopyObservation(reinterpret_cast<uintptr_t>(handle), device_identity, real, output);
        TraceLoggingWrite(timing::Provider(), "NativeFgXeFGSlotPressure", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(handle), "Feature"),
            TraceLoggingUInt64(device_identity, "Device"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(base_identity), "SourceColor"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(real)), "SdkOutputReal"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output)), "SdkOutputInterpolated"),
            TraceLoggingUInt64(list_recording.first, "List"),
            TraceLoggingUInt64(list_recording.second, "Recording"),
            TraceLoggingUInt64(frame_id, "SourceFrameId"),
            TraceLoggingUInt64(capacity_owner.swapchain, "CapacityOwner"),
            TraceLoggingUInt64(capacity_owner.device, "CapacityOwnerDevice"),
            TraceLoggingUInt64(capacity_owner.generation, "CapacityOwnerGeneration"),
            TraceLoggingUInt64(s.capacity_output.generation, "AppliedGeneration"),
            TraceLoggingUInt64(capacity_native, "QueriedNativeSwapchain"),
            TraceLoggingHResult(capacity_result, "QueryResult"),
            TraceLoggingUInt32(reported_buffers, "ReportedBuffers"),
            TraceLoggingUInt32(static_cast<uint32_t>(s.source_capacity), "Capacity"));
      }
#endif
      return reject("all source recordings still retained");
    }
    auto& target = *next;
    target.renderer_profile = std::nullopt;
    if (renderer != nullptr) {
      for (uint32_t index = 0; index < count; ++index) {
        if (!fg_service::EnsureNativeLayerHeap(s.device.Get(), target.renderer_heaps[index].GetAddressOf())) {
          return reject("renderer HUD descriptors");
        }
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    timing.slot=timing.Now();
#endif
    submission::TrackUse(list,&s);
    submission::TrackUse(list,&target);
#if defined(NR_NEXUS_DEV_CONTROL)
    timing.transition=timing.Now();
#endif
    const auto snapshot = [&](ID3D12Resource* source, D3D12_RESOURCE_STATES source_state, size_t destination,
                              bool depth_plane = false, const Region* crop = nullptr) {
      // WRL's operator& clears the owned image when converted to ComPtr*.
      return CopyInput(list,s.device.Get(),source,source_state,std::addressof(target.owned[destination]),depth_plane,crop
#if defined(NR_NEXUS_DEV_CONTROL)
                       , (timing.begin ? &timing.snapshot_cpu : nullptr)
#endif
                       );
    };
    if (!snapshot(clean,clean_state,0,false,regional ? std::addressof(*hudless_window) : nullptr)
        || !snapshot(depth,producer_state,1,true)
        || !snapshot(motion,producer_state,2)) return reject("guide snapshots");
#if defined(NR_NEXUS_DEV_CONTROL)
    timing.guides=timing.Now();
#endif
    if (hud) {
      const auto original_base_window = (prepared.original_backbuffer && regional
          && prepared.backbuffer_region == *base_window ? compact : *base_window);
      const auto original_clean_window = (regional ? ColourRegion(parameters,original_clean->GetDesc(),base_desc,
          *base_window,hudless_fields) : hudless_window);
      if (!original_clean_window || !snapshot(original_base,read,3,false,regional ? &original_base_window : nullptr)
          || !snapshot(alpha,producer_state,4,false,regional ? std::addressof(*alpha_window) : nullptr)
          || !snapshot(original_clean,original_clean_state,5,false,
                       regional ? std::addressof(*original_clean_window) : nullptr)) return reject("HUD snapshots");
      if (renderer != nullptr) {
        if (!snapshot(renderer->scene.Get(),native_renderer::kSnapshotState,6)) return reject("renderer scene snapshot");
        target.renderer_profile = renderer->profile;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    timing.hud=timing.Now();
#endif
    target.capture = submission::ObserveRecording(list);
    target.hud = hud;
    target.alpha_plane = alpha_plane;
    target.input = {};
    const auto describe=[](ID3D12Resource* value) {
      const auto desc=value->GetDesc();
      return recording::Image{value,0,0,static_cast<uint32_t>(desc.Width),desc.Height};
    };
    target.input.color=describe(target.owned[0].Get());
    target.input.depth={target.owned[1].Get(),depth_window->x,depth_window->y,depth_window->width,depth_window->height};
    target.input.motion={target.owned[2].Get(),motion_window->x,motion_window->y,motion_window->width,motion_window->height};
    target.input.resolution={static_cast<float>(compact.width),static_cast<float>(compact.height)};
    target.input.motion_scale={xscale,yscale};
    target.input.jitter={GetFloat(parameters,NVSDK_NGX_DLSSG_Parameter_JitterOffsetX),
                         GetFloat(parameters,NVSDK_NGX_DLSSG_Parameter_JitterOffsetY)};
    void* projection=nullptr;
    if (NVSDK_NGX_SUCCEED(parameters->Get(NVSDK_NGX_DLSSG_Parameter_CameraViewToClip,&projection)) && projection) {
      std::memcpy(target.input.projection.data(),projection,sizeof(target.input.projection));
    }
    const bool reset = GetUInt(parameters,NVSDK_NGX_DLSSG_Parameter_Reset) != 0;
    s.source_rendered = GetUInt(parameters,NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames) == 0;
    s.previous=s.current;
    s.current=next;
    ++s.bases_prepared;
    s.expected=1;
    s.total=count;
    s.base_identity=base_identity;
    // The SDK need not Evaluate while Off. The first B after resuming must
    // seed the pair even if the game kept the feature and frame numbers.
    const bool continuing_output = s.group_output == owner && s.history_epoch == history_epoch;
    const bool continuing_viewport = s.base_window == *base_window;
    s.base_window = *base_window;
    s.group_output=owner;
    s.history_epoch=history_epoch;
    const bool sequence = !frame_id || !s.frame_id || frame_id == s.frame_id + 1;
    s.skip_generation=reset || !s.source_rendered || !enable || !s.paired || !sequence || !continuing_output || !continuing_viewport;
    s.frame_id = frame_id;
    s.paired=false;
    s.bypass=false;
  }
  if (phase != s.expected || count != s.total || s.base_identity != base_identity || s.base_window != *base_window
      || s.group_output != owner || (s.frame_id && frame_id && s.frame_id != frame_id)) {
    if (phase != s.expected || count != s.total) ExplainAdmission("nonsequential phase index or count");
    if (s.base_identity != base_identity || s.base_window != *base_window) ExplainAdmission("phase changed original backbuffer or viewport");
    if (s.group_output != owner || (s.frame_id && frame_id && s.frame_id != frame_id)) {
      ExplainAdmission("phase changed game output or source frame number");
    }
    return failed();
  }
  if (!enable || colour_delivery == PhaseColourDelivery::BaseOnly) s.skip_generation = true;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (timing.begin) {
    const auto snapshot_end = phase_trace::ReadThreadPoint();
    timing.snapshots=snapshot_end.qpc;
    timing.snapshot_cycles=snapshot_end.cycles;
  }
#endif
  if (!s.skip_generation && (!s.current || !s.previous || !s.current->capture || !s.previous->capture
      || !submission::DependOnRecorderWrite(list,*s.current->capture,s.current)
      || !submission::DependOnRecorderWrite(list,*s.previous->capture,s.previous)
      || (s.model_recording && !submission::DependOnRecorderWrite(list,*s.model_recording,&s)))) {
    ExplainAdmission("source snapshot not submitted for the consuming command recording");
    s.skip_generation=true;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  timing.dependencies=timing.Now();
  gpu.Mark(1);
#endif
  const auto copy = [&](ID3D12Resource* to, const Region& target, ID3D12Resource* from,
                        D3D12_RESOURCE_STATES source_state, const Region& source) {
    fg_service::CopyColor(list,to,output_state,from,source_state,source.x,source.y,
                          target.x,target.y,target.width,target.height);
  };
  const auto copy_base = [&](ID3D12Resource* to, const Region& target, OutsideRegion outside) {
    if (outside == OutsideRegion::CopyBase) {
      copy(to, base_full, base, read, base_full);
    } else {
      copy(to, target, base, read, *base_window);
    }
  };
  const auto finish = [&]() -> std::optional<NVSDK_NGX_Result> {
    if (real && real_identity != base_identity) copy_base(real, *real_window, real_outside);
    if (flags) {
      submission::TrackUse(list,flags);
      submission::TrackUse(list,s.flags.Get());
      list->CopyBufferRegion(flags,0,s.flags.Get(),s.skip_generation ? 4 : 0,4);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    gpu.Tail(real && real != base);
#endif
    ++s.expected;
    if (phase == count) s.paired = !s.invalid && s.source_rendered && enable;
    return NVSDK_NGX_Result_Success;
  };
  auto* generated=s.generated[phase-1].Get();
  submission::TrackUse(list,&s);
  if (s.current && s.current->renderer_profile
      && (ConcreteResourceFormat(dst_desc.Format) != DXGI_FORMAT_R10G10B10A2_UNORM
          || (dst_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0)) {
    ExplainAdmission("renderer HUD phase has no writable interpolation view");
    // NGX can present the real frame without consuming this I. Do not
    // transition or copy to a target for which the UAV state is illegal.
    if (!flags) return failed();
    s.skip_generation = true;
    return finish();
  }
  if (s.skip_generation) {
    // OutputDisableInterpolation makes this late I unobservable; still
    // deliver the known real surface through finish().
    if (colour_delivery != PhaseColourDelivery::BaseOnly) copy_base(output, *out_window, output_outside);
    return finish();
  }
  const auto& current = *s.current;
  const auto& previous = *s.previous;
  submission::TrackUse(list,&current);
  submission::TrackUse(list,&previous);
  std::array<ID3D12Resource*,5> images{};
  for (uint32_t i=0; i<count; ++i) images[i]=s.generated[i].Get();
  if (!s.tensor_adapter.RecordOnBorrowedList(list, [&](ID3D12GraphicsCommandList* target) noexcept {
        return s.model.Record(target, previous.input, current.input, std::span(images.data(), count), phase - 1);
      }, &s.tensor_recorded_launches)) {
    ExplainAdmission("Intel recording failed at an admitted phase");
    s.invalid=true;
    s.skip_generation=true;
    copy_base(output, *out_window, output_outside);
    return finish();
  }
  s.model_recording=submission::ObserveRecording(list);
#if defined(NR_NEXUS_DEV_CONTROL)
  timing.model=timing.Now();
  gpu.Mark(2);
#endif
  if (current.renderer_profile) {
    const std::array sources{current.owned[3].Get(), current.owned[5].Get(), generated,
                             current.owned[6].Get(), current.owned[4].Get()};
    const std::array<ID3D12Resource*, 2> targets{output, nullptr};
    Transition(list, generated, output_state, read);
    Transition(list, output, output_state, read);
    fg_service::DispatchNativeLayers(s.device.Get(), list, s.renderer_pipeline.Get(), current.renderer_heaps[phase-1].Get(),
        sources, targets, DXGI_FORMAT_R10G10B10A2_UNORM, compact.width, compact.height, &*current.renderer_profile);
    Transition(list, output, read, output_state);
    Transition(list, generated, read, output_state);
    ++s.direct_composites;
  } else if (current.hud) {
    const NativeFgUiWindow layer{current.owned[4].Get(),compact,current.alpha_plane};
    bool composited_in_place = false;
    const bool copy_composite = regional;
    const NativeFgCompositeTarget write{copy_composite ? s.regional_composite.Get() : output,
                                        output_state,&composited_in_place};
    Transition(list,generated,output_state,read);
    const auto ready=ComposePresentPreFg(list,parameters,current.owned[3].Get(),current.owned[5].Get(),
                                       current.owned[3]->GetDesc(),read,generated,&layer,&write);
    Transition(list,generated,read,output_state);
    if (composited_in_place) ++s.direct_composites;
    if (ready != 0) {
      ExplainAdmission("HUD composition failed at an admitted phase");
      s.invalid=true;
      s.skip_generation=true;
      copy_base(output, *out_window, output_outside);
      return finish();
    }
    if (copy_composite) {
      if (output_outside == OutsideRegion::CopyBase) copy_base(output, *out_window, output_outside);
      copy(output, *out_window, write.image, output_state, compact);
    }
  } else {
    if (output_outside == OutsideRegion::CopyBase) copy_base(output, *out_window, output_outside);
    copy(output, *out_window, generated, output_state, compact);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  timing.composition=timing.Now();
  timing.generated=true;
  gpu.Mark(3);
#endif
  ++s.phases_recorded;
  if (phase == count) {
    ++s.groups_recorded;
    recorded_output = owner;
    recorded_ns = SteadyNowNs();
    recorded_multiplier = count + 1;
  }
  static std::atomic_bool seen{false};
  if (!seen.exchange(true)) LogPresent(reshade::log::level::info,
      "original Streamline output: Nexus XeSS recorded the actual generated phase on the caller's command list");
  return finish();
}

}  // namespace native_game_xefg
