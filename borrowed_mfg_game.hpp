/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in the add-on's internal namespace after the native input and
// Present adapters. Only an admitted DX12 game-owned Streamline output uses
// this path. The game retains its original Present proxy and Reflex.
namespace borrowed_mfg_game {

namespace sdk = temporal_backend::standalone_xefg;
namespace phase = sdk::borrowed;
namespace sl_game = temporal_backend::sl_game;
using Microsoft::WRL::ComPtr;

struct Feature {
  int slot = -1;
  uintptr_t device = 0;
};

struct Output {
  ComPtr<ID3D12CommandQueue> queue;
  output_framerate::OutputIdentity identity;
  std::unique_ptr<phase::Producer> producer;
  std::unique_ptr<sdk::streamline::Provider> provider;
  std::array<std::shared_ptr<const phase::Phases>, 8> readers;
  uint64_t previous_present = 0;
  bool depth_inverted = false;
  bool motion_jittered = false;
  bool initialization_failed = false;
  bool reserved_images = false;
  uint8_t nr_passes = 0;

  void PruneReads() {
    for (auto& read : readers) {
      if (read && submission::ResourceReleasable(read.get()) && read->ReleaseRead()) read.reset();
    }
  }

  bool Close() {
    PruneReads();
    if (std::ranges::any_of(readers, [](const auto& read) { return read != nullptr; })) return false;
    provider.reset();
    if (producer != nullptr && producer->Close() < 0) return false;
    if (std::exchange(reserved_images, false)) ReleaseRestoredStandaloneXeFGImages();
    return true;
  }
};

struct Current {
  std::shared_ptr<Output> output;
  phase::Source source;
  const NVSDK_NGX_Handle* handle = nullptr;
  int slot = -1;
  uint32_t count = 0;
  size_t reader_slot = 0;
  bool bound = false;
  bool awaiting = true;
  std::shared_ptr<const phase::Phases> phases;
  std::chrono::steady_clock::time_point deadline;
};

inline std::mutex mutex;
inline std::unordered_map<HWND, std::shared_ptr<Output>> windows;
inline std::unordered_map<const NVSDK_NGX_Handle*, Feature> game_features;
inline std::atomic_bool game_features_observed{false};
inline std::vector<std::shared_ptr<Output>> retiring;
inline thread_local Current current;
// The original Streamline worker records on another thread. The marker is
// set only after the corresponding application B already recorded its NR.
inline std::atomic<const NVSDK_NGX_Handle*> edited_handle{nullptr};
inline std::atomic_int edited_slot{-1};
inline std::atomic_uint64_t accepted_output{0}, accepted_generation{0}, accepted_ns{0};
inline std::atomic_uint64_t early_output{0}, early_generation{0};
inline std::atomic_int64_t early_color_ns{0};

inline void RegisterWindow(HWND window, ID3D12CommandQueue* queue) {
  if (window == nullptr || queue == nullptr) return;
  renodx::utils::directx::NativeFromReShadeProxy(&queue);
  if (queue == nullptr || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
  const std::lock_guard lock(mutex);
  auto& entry = windows[window];
  if (entry && renodx::utils::directx::SameNativeObject(entry->queue.Get(), queue)) return;
  if (entry) retiring.push_back(std::move(entry));
  entry = std::make_shared<Output>();
  entry->queue = queue;
}

inline void RetireOutput(const output_framerate::OutputIdentity& identity, bool resize) {
  if (!identity) return;
  const std::lock_guard lock(mutex);
  for (auto it = windows.begin(); it != windows.end();) {
    if (it->second->identity != identity) {
      ++it;
    } else if (resize) {
      // A resize keeps the actual game queue. The old scratch backing and
      // its readers retire separately from the new output registration.
      auto next = std::make_shared<Output>();
      next->queue = it->second->queue;
      retiring.push_back(std::exchange(it->second, std::move(next)));
      ++it;
    } else {
      retiring.push_back(std::move(it->second));
      it = windows.erase(it);
    }
  }
  std::erase_if(retiring, [](const auto& output) { return output.use_count() == 1 && output->Close(); });
}

inline void RememberFeature(const NVSDK_NGX_Handle* handle, ID3D12GraphicsCommandList* list, int slot) {
  if (handle == nullptr || list == nullptr || fg::native_options::internal::game_mfg_begin.load() == nullptr) return;
  const auto game = sl_game::Lookup(sl_game::GENERATION);
  if (game == nullptr) return;
  std::array<void*, 14> frames{};
  const auto found = CaptureStackBackTrace(1, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
  const auto game_call = std::any_of(frames.begin(), frames.begin() + found, [&](const void* pc) {
    MEMORY_BASIC_INFORMATION mapping{};
    return pc && VirtualQuery(pc, &mapping, sizeof(mapping)) != 0 && mapping.AllocationBase == game;
  });
#if defined(NR_NEXUS_DEV_CONTROL)
  Log(reshade::log::level::info, game_call
      ? "Borrowed game MFG: original Streamline NGX feature recognized"
      : "Borrowed game MFG: FG create did not originate in the registered game module");
#endif
  if (!game_call) return;
  ComPtr<ID3D12Device> device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
  const auto identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(device.Get()));
  if (identity == 0) return;
  std::lock_guard lock(mutex);
  game_features[handle] = {.slot = slot, .device = identity};
  game_features_observed.store(true, std::memory_order_release);
}

inline void ForgetFeature(const NVSDK_NGX_Handle* handle) {
  if (!game_features_observed.load(std::memory_order_acquire)) return;
  const std::lock_guard lock(mutex);
  game_features.erase(handle);
}

inline bool AlreadyEdited(const NVSDK_NGX_Handle* handle, int slot) noexcept {
  return handle != nullptr && edited_handle.load(std::memory_order_acquire) == handle
      && edited_slot.load(std::memory_order_relaxed) == slot;
}

inline bool ActiveModel(const output_framerate::OutputIdentity& output, int64_t now) noexcept {
  const auto last = accepted_ns.load(std::memory_order_acquire);
  return last > 0 && now >= last && now - last < 750'000'000
      && accepted_output.load(std::memory_order_relaxed) == output.swapchain
      && accepted_generation.load(std::memory_order_relaxed) == output.generation;
}

inline bool OwnsEarlyColor(const output_framerate::OutputIdentity& output, int64_t now) noexcept {
  const auto written = early_color_ns.load(std::memory_order_acquire);
  return written > 0 && now >= written && now - written < 750'000'000
      && early_output.load(std::memory_order_relaxed) == output.swapchain
      && early_generation.load(std::memory_order_relaxed) == output.generation;
}

inline ID3D12Resource* ImageForRead(ID3D12GraphicsCommandList* list, uint32_t phase_index, void* payload) noexcept {
  auto& frame = *static_cast<Current*>(payload);
  try {
    if (frame.awaiting) {
      frame.awaiting = false;
      frame.phases = frame.output->producer->Take(frame.source, frame.deadline);
    }
    if (!frame.phases || frame.phases->count != frame.count || phase_index == 0 || phase_index > frame.phases->count
        || !queue_tracking_active.load(std::memory_order_acquire) || !InstallCommandListStateHooks(list)) return nullptr;
    const auto& image = frame.phases->images[phase_index - 1];
    if (!submission::RegisterIssuedGpuDependency(list, frame.phases->issued.Get(), image.ready_value)) return nullptr;
    submission::TrackUse(list, frame.phases.get(), submission::UseKind::kProvider);
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "BorrowedGameMfgPhaseRead", TraceLoggingLevel(5),
          TraceLoggingUInt64(frame.source.present, "ApplicationPresent"), TraceLoggingUInt32(phase_index, "Phase"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(list), "ConsumingList"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame.phases->issued.Get()), "ProducerFence"),
          TraceLoggingUInt64(image.ready_value, "RequestedValue"));
    }
#endif
    return image.texture.Get();
  } catch (...) {
    return nullptr;
  }
}

inline bool Begin(const fg::native_options::GameMfgSource& source, UINT flags) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  const char* decision = "in_flight_or_temporary_output";
  struct Report {
    const fg::native_options::GameMfgSource& source;
    const char*& decision;
    ~Report() {
      namespace trace = temporal_backend::xefg_stage_timing;
      if (trace::Enabled()) {
        TraceLoggingWrite(trace::Provider(), "BorrowedGameMfgBegin", TraceLoggingLevel(5),
            TraceLoggingUInt64(source.present, "ApplicationPresent"), TraceLoggingUInt32(source.token, "Token"),
            TraceLoggingString(decision, "Decision"));
      }
    }
  } report{source, decision};
#define NR_BORROWED_PHASE(decision_text) decision = decision_text
#else
#define NR_BORROWED_PHASE(decision_text)
#endif
  try {
    if (current.output || !source.output || !source.chain || !source.application_color
        || (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) return false;
    auto* const backbuffer = source.application_color.Get();
    NR_BORROWED_PHASE("game_options_unavailable");
    const auto chosen = fg::native_options::GameMfgAppliedMultiplier(source.output);
    if (!chosen || *chosen < 2 || *chosen > phase::Phases::MAX_INTERPOLATIONS + 1) return false;
    NR_BORROWED_PHASE("exact_game_guides_unavailable");
    const auto guides = native_fg_input::TakeGameGuides(source.guides,
        reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffer)), source.token);
    if (!guides || !guides->parameters->camera) return false;
    NR_BORROWED_PHASE("motion_scale_unavailable");
    const auto& params = *guides->parameters;
    if (!std::isfinite(params.scale_x) || !std::isfinite(params.scale_y) || params.scale_x == 0.f || params.scale_y == 0.f
        || params.scale_x == sl::INVALID_FLOAT || params.scale_y == sl::INVALID_FLOAT) return false;
    NR_BORROWED_PHASE("original_swapchain_interface_unavailable");
    ComPtr<IDXGISwapChain4> screen;
    HWND window = nullptr;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (FAILED(source.chain->QueryInterface(IID_PPV_ARGS(&screen))) || FAILED(screen->GetHwnd(&window)) || window == nullptr
        || FAILED(screen->GetDesc1(&desc)) || desc.Width == 0 || desc.Height == 0 || desc.SampleDesc.Count != 1) return false;
    NR_BORROWED_PHASE("application_color_mismatch");
    const auto source_shape = backbuffer->GetDesc();
    ComPtr<ID3D12Device> source_device;
    if (source_shape.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || source_shape.DepthOrArraySize != 1
        || source_shape.SampleDesc.Count != 1 || source_shape.Width != desc.Width || source_shape.Height != desc.Height
        || ConcreteResourceFormat(source_shape.Format) != ConcreteResourceFormat(desc.Format)
        || FAILED(backbuffer->GetDevice(IID_PPV_ARGS(&source_device)))
        || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(source_device.Get()))
            != source.output.device) return false;
    NR_BORROWED_PHASE("application_queue_or_feature_missing");
    std::shared_ptr<Output> owner;
    const NVSDK_NGX_Handle* handle = nullptr;
    int slot = -1;
    {
      const std::lock_guard lock(mutex);
      std::erase_if(retiring, [](const auto& output) { return output.use_count() == 1 && output->Close(); });
      const auto where = windows.find(window);
      if (where == windows.end()) return false;
      owner = where->second;
      if (owner->identity && owner->identity != source.output) return false;
      owner->identity = source.output;
      for (const auto& [feature, binding] : game_features) {
        if (binding.device != source.output.device) continue;
        if (handle != nullptr) return false;
        handle = feature;
        slot = binding.slot;
      }
    }
    NR_BORROWED_PHASE("original_ngx_feature_unavailable");
    if (handle == nullptr || edited_handle.load(std::memory_order_acquire) != nullptr) return false;
    NR_BORROWED_PHASE("retirement_slots_busy");
    owner->PruneReads();
    const auto reader = std::ranges::find(owner->readers, nullptr);
    if (reader == owner->readers.end()) return false;
    const auto reader_slot = static_cast<size_t>(reader - owner->readers.begin());
    NR_BORROWED_PHASE("queue_or_tag_proof_unavailable");
    ComPtr<ID3D12Device> device;
    if (FAILED(owner->queue->GetDevice(IID_PPV_ARGS(&device)))
        || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(device.Get())) != source.output.device
        || !InstallQueueCompletionHooks(owner->queue.Get())
        || !guides->motion.Ready(owner->queue.Get(), device.Get()) || !guides->depth.Ready(owner->queue.Get(), device.Get())) return false;
    NR_BORROWED_PHASE("present_nr_endpoint_not_current");
    const auto host = FindBorrowedGameMfgPresent(source.output, backbuffer, owner->queue.Get());
    if (!host) return false;
    const auto color_space = (host.space == reshade::api::color_space::hdr10_pq ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
        : host.space == reshade::api::color_space::scrgb ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                        : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    NR_BORROWED_PHASE("producer_previously_rejected");
    if (owner->initialization_failed) return false;
    if (owner->producer == nullptr) {
      NR_BORROWED_PHASE("original_factory_unavailable");
      ComPtr<IDXGIFactory2> factory;
      if (FAILED(screen->GetParent(IID_PPV_ARGS(&factory)))) return false;
      std::shared_ptr<temporal_backend::client::Module> module;
      {
        const std::shared_lock lock(temporal_backend::client::modules.mutex);
        module = temporal_backend::client::modules.current;
      }
      if (!module) return false;
      const sdk::RuntimePaths paths{
          .frame_generation = (module->assets / INDEPENDENT_XEFG_DX12_DLL).lexically_normal().make_preferred(),
          .low_latency = (module->assets / INDEPENDENT_XELL_DX12_DLL).lexically_normal().make_preferred(),
          .admit = &fg::xefg::AdmitStandaloneImages,
          .report_failure = +[](const char* stage, int32_t status, HMODULE, HMODULE) noexcept {
            GuardHook([&] { Log(reshade::log::level::warning, std::string("Borrowed game MFG: XeSS runtime ")
                + stage + " result=" + std::to_string(status)); });
          },
          .tensor_fatbin = standalone_xefg_tensor_core.load() ? module->assets / L"xefg_cuda_layers.fatbin" : std::filesystem::path{}};
      NR_BORROWED_PHASE("intel_runtime_reservation_unavailable");
      if (!fg::PinRuntimeCallback()
          || !fg::xefg::ReserveStandaloneImages(paths.frame_generation.c_str(), paths.low_latency.c_str())) return false;
      owner->reserved_images = true;
      NR_BORROWED_PHASE("intel_runtime_unavailable");
      auto runtime = sdk::Runtime::Load(paths, sdk::compatibility::CapacityFor((std::max)(2u, *chosen - 1)));
      if (!runtime) {
        owner->initialization_failed = true;
        owner->Close();
        return false;
      }
      NR_BORROWED_PHASE("scratch_receiver_rejected");
      auto producer = std::make_unique<phase::Producer>();
      sdk::InitializationCapacity capacity;
      const auto initialized = producer->Initialize({.runtime = std::move(runtime), .queue = owner->queue.Get(),
          .factory = factory.Get(), .window = window, .description = desc, .color_space = color_space,
          .maximum_interpolations = *chosen - 1, .inverted_depth = params.inverted, .motion_contains_jitter = params.jittered,
          .ui_mode = XEFG_SWAPCHAIN_UI_MODE_AUTO, .settings = {.interpolations = *chosen - 1},
          .device_identity = +[](IUnknown* object) noexcept -> const void* { return renodx::utils::directx::NativeIdentity(object); },
          .device_depth_shader = {static_cast<const std::byte*>(kStandaloneSdkDepthShader.data), kStandaloneSdkDepthShader.size},
          .tensor_acceleration = standalone_xefg_tensor_core.load()}, &capacity);
      if (initialized < 0) {
        Log(reshade::log::level::warning, "Borrowed game MFG: XeSS producer initialization "
            + std::to_string(initialized) + "; factory=" + std::to_string(capacity.retained_factory.factory_hr.value_or(E_PENDING))
            + "; swapchain=" + std::to_string(capacity.swap_chain_result.value_or(initialized)));
        owner->initialization_failed = true;
        owner->producer = std::move(producer);
        return false;
      }
      owner->producer = std::move(producer);
      owner->depth_inverted = params.inverted;
      owner->motion_jittered = params.jittered;
      NR_BORROWED_PHASE("ngx_provider_setup_failed");
      owner->provider = std::make_unique<sdk::streamline::Provider>();
      if (!owner->provider->Initialize(device.Get(), +[](IUnknown* object) noexcept -> const void* {
            return renodx::utils::directx::NativeIdentity(object);
          }, false, true)) {
        owner->initialization_failed = true;
        owner->provider.reset();
        return false;
      }
    }
    NR_BORROWED_PHASE("ngx_feature_binding_unavailable");
    if (owner->provider == nullptr || owner->depth_inverted != params.inverted || owner->motion_jittered != params.jittered
        || !owner->provider->AdoptExisting(handle, slot)) return false;
    NR_BORROWED_PHASE("present_nr_writeback_unavailable");
    uint8_t nr_passes = 0;
    BorrowedGameMfgLayers layers;
    if (enabled.load(std::memory_order_relaxed) && PresentHookServes(false)) {
      const auto pre_fg = present_pre_fg.load(std::memory_order_relaxed);
      const auto& alpha = guides->ui_alpha;
      if (pre_fg != kPresentPreFgOff && pre_fg != kPresentPreFgTwoPass && guides->hudless.FitsLayer(source_shape)
          && alpha.texture != nullptr && alpha.x == 0 && alpha.y == 0
          && alpha.width == source_shape.Width && alpha.height == source_shape.Height
          && alpha.texture->GetDesc().Width == alpha.width && alpha.texture->GetDesc().Height == alpha.height
          && alpha.identity != guides->hudless.identity && guides->hudless.texture.Get() != backbuffer
          && guides->hudless.Ready(owner->queue.Get(), device.Get()) && alpha.Ready(owner->queue.Get(), device.Get())) {
        layers.hudless = &guides->hudless;
        layers.ui_alpha = &alpha;
      }
      nr_passes = WriteBorrowedGameMfgPresent(host, &layers);
      // Keep the standard game-owned NR route when early exact writeback
      // missed; do not read or publish unedited FG color as an NR result.
      if (nr_passes == 0) {
        early_color_ns.store(0, std::memory_order_release);
        return false;
      }
      edited_slot.store(slot, std::memory_order_relaxed);
      edited_handle.store(handle, std::memory_order_release);
      early_output.store(source.output.swapchain, std::memory_order_relaxed);
      early_generation.store(source.output.generation, std::memory_order_relaxed);
      early_color_ns.store(SteadyNowNs(), std::memory_order_release);
    }
    owner->nr_passes = nr_passes;
    const auto resource = [](const native_fg_input::Image& value) -> sdk::Resource {
      return {.texture = value.texture.Get(), .state = value.state,
              .offset = {value.x, value.y}, .extent = {value.width, value.height}};
    };
    sdk::Frame frame{.base = {.texture = backbuffer, .state = D3D12_RESOURCE_STATE_PRESENT},
        .motion = resource(guides->motion), .depth = resource(guides->depth), .camera_valid = true, .nr_edited = nr_passes != 0};
    // A layer with a different image or edit basis must not undo the
    // enhanced base. The original game still owns its display overlays.
    if (layers.edited_hudless != nullptr) {
      frame.hudless = {.texture = layers.edited_hudless.Get(), .state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
          .extent = {desc.Width, desc.Height}};
    } else if (nr_passes == 0 && guides->hudless.FitsLayer(source_shape)
        && guides->hudless.Ready(owner->queue.Get(), device.Get())) {
      frame.hudless = resource(guides->hudless);
      if (guides->ui.FitsLayer(source_shape) && guides->ui.Ready(owner->queue.Get(), device.Get())) {
        frame.ui = resource(guides->ui);
      }
    }
    std::ranges::copy(params.camera->view, frame.constants.viewMatrix);
    std::ranges::copy(params.camera->projection, frame.constants.projectionMatrix);
    frame.constants.jitterOffsetX = params.jitter_x;
    frame.constants.jitterOffsetY = params.jitter_y;
    frame.constants.motionVectorScaleX = params.pixel_units ? params.scale_x : params.scale_x * desc.Width;
    frame.constants.motionVectorScaleY = params.pixel_units ? params.scale_y : params.scale_y * desc.Height;
    // Successive Presents include the game's Reflex sleep and render cap.
    // Leave the SDK's optional render duration unset without a measurement.
    frame.constants.frameRenderTime = 0.f;
    frame.constants.resetHistory = params.reset || owner->previous_present == 0 || source.present != owner->previous_present + 1;
    current = {.output = owner, .source = {source.output.swapchain, source.output.generation, source.present, source.token},
        .handle = handle, .slot = slot, .count = *chosen - 1, .reader_slot = reader_slot,
        .deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(18)};
    sdk::Receipt receipt;
    NR_BORROWED_PHASE("intel_source_submission_failed");
    if (owner->producer->Submit(current.source, frame, &receipt)) {
      NR_BORROWED_PHASE("seed_or_unconfirmed_intel_output");
      owner->previous_present = source.present;
      if (!frame.constants.resetHistory && receipt.resources_tagged && receipt.sdk_present.framesPresented == *chosen) {
        NR_BORROWED_PHASE("phase_provider_begin");
        current.bound = owner->provider->Begin({.sequence = source.present, .interpolations = current.count,
            .state = D3D12_RESOURCE_STATE_COMMON, .get_image = &ImageForRead, .read_context = &current});
      }
    }
    return true;
  NR_BORROWED_PHASE("exception");
  } catch (...) {
    if (current.output != nullptr) return true;  // The matching End still retires this owned frame.
    edited_handle.store(nullptr, std::memory_order_release);
    return false;
  }
}

#undef NR_BORROWED_PHASE

inline void End(const fg::native_options::GameMfgSource&, HRESULT result, bool handled) noexcept {
  if (!current.output) return;
  auto& owner = *current.output;
  const auto accepted = SUCCEEDED(result) && handled;
  sdk::streamline::ProviderReceipt recorded;
  if (current.bound) recorded = owner.provider->End(accepted ? current.count + 1 : 1);
  owner.producer->Finish(current.source);
  if (current.phases) owner.readers[current.reader_slot] = std::move(current.phases);
  const bool generated = accepted && !recorded.incomplete && recorded.rejected == 0
      && recorded.recorded_mask == ((1u << current.count) - 1);
  if (generated) {
    accepted_output.store(current.source.output, std::memory_order_relaxed);
    accepted_generation.store(current.source.generation, std::memory_order_relaxed);
    accepted_ns.store(SteadyNowNs(), std::memory_order_release);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "BorrowedGameMfgSubmission", TraceLoggingLevel(5),
        TraceLoggingUInt64(current.source.present, "ApplicationPresent"), TraceLoggingUInt32(current.source.reflex_token, "Token"),
        TraceLoggingBool(current.bound, "Bound"), TraceLoggingUInt32(recorded.recorded_mask, "Generated"),
        TraceLoggingUInt32(recorded.evaluations, "Evaluations"), TraceLoggingUInt32(recorded.rejected, "Rejected"),
        TraceLoggingUInt32(owner.nr_passes, "NrPasses"), TraceLoggingBool(handled, "GameHandled"));
  }
#endif
  edited_handle.store(nullptr, std::memory_order_release);
  current = {};
}

}  // namespace borrowed_mfg_game
