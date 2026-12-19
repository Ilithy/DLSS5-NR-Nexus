/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include <sl_dlss_g.h>
#include <sl_reflex.h>

#include "../../utils/directx.hpp"
#include "detour_guard.hpp"
#include "fg_frame.hpp"
#include "fg_input.hpp"
#include "fg_native_delivery.hpp"
#include "fg_native_reflex.hpp"
#include "temporal/streamline_game.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "temporal/dev_xefg_stage_timing.hpp"
#include "temporal/standalone_vfg_display_vrr.hpp"
#endif
#include "lastgasp.hpp"
#include "output_framerate.hpp"
#include "native_fg_frame.hpp"
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
#include "nr_fg_output_probe.hpp"
#endif

namespace renodx::addons::dlss5::fg::native_options {

// These phases describe the SDK's routing decision, not COM completion.
enum class PresentPhase { SDK_BEGIN, SDK_FORWARD, SDK_HANDLED, SDK_FAILED };
// nullopt leaves this swap chain to the game; zero turns an adopted output
// off; any other value is the requested number of physical frames per base.
using GameMfgMultiplier = std::optional<uint32_t> (*)(IDXGISwapChain*) noexcept;
enum class GameMfgPresentPhase { PREPARE, ACCEPTED };
using GameMfgPresent = std::optional<uint32_t> (*)(IDXGISwapChain*,
    const output_framerate::OutputIdentity&, GameMfgPresentPhase) noexcept;

namespace internal {
using OptionsChanged = void (*)(bool enabled) noexcept;
using PresentObserved = void (*)(IDXGISwapChain*, UINT, PresentPhase) noexcept;
using Present = HRESULT (*)(IDXGISwapChain*, UINT, UINT, bool&);
using Present1 = HRESULT (*)(IDXGISwapChain*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*, bool&);
static std::atomic<OptionsChanged> options_changed{nullptr};
static std::atomic<PresentObserved> present_observed{nullptr};
static std::atomic<GameMfgMultiplier> game_mfg_multiplier{nullptr};
static std::atomic<GameMfgPresent> game_mfg_present{nullptr};

struct GameMfgViewport {
  sl::DLSSGOptions requested;
  output_framerate::OutputIdentity output;
  uint32_t forwarded_mode = 0, forwarded_frames = 0;
  uint64_t history_epoch = 0;
  std::optional<uint32_t> controlled;
  output_framerate::OutputIdentity refused_output;
  uint32_t refused_multiplier = 0;
  bool submitted = false;
};
struct GameMfgOptions {
  std::shared_mutex mutex;
  std::unordered_map<uint32_t, GameMfgViewport> viewports;
  uint64_t next_history_epoch = 0;
};
static GameMfgOptions game_mfg_options;

#if defined(NR_NEXUS_DEV_CONTROL)
struct DriverSleepRead {
  const void* device_identity;
  uint64_t source_qpc;
  uint32_t sample;
};
static std::shared_mutex driver_sleep_read_mutex;
static std::optional<DriverSleepRead> pending_driver_sleep_read;
#endif

// Called under the options lock, only after the original SDK accepts the options.
inline void SaveAppliedGameMfgOptions(GameMfgViewport& saved, const output_framerate::OutputIdentity& output,
                                      std::optional<uint32_t> controlled, const sl::DLSSGOptions& forwarded) {
  const auto mode = static_cast<uint32_t>(forwarded.mode);
  const auto off = static_cast<uint32_t>(sl::DLSSGMode::eOff);
  if (!saved.submitted || saved.output != output || saved.controlled.has_value() != controlled.has_value()
      || (saved.forwarded_mode == off) != (mode == off)) {
    saved.history_epoch = ++game_mfg_options.next_history_epoch;
  }
  saved.output = output;
  saved.controlled = controlled;
  saved.forwarded_mode = mode;
  saved.forwarded_frames = forwarded.numFramesToGenerate;
  saved.submitted = true;
}
static std::atomic_bool stopped{false};
static std::atomic_bool decisions_ready{false};
static std::atomic_uint64_t native_create_generation{0};
static thread_local uint32_t present_depth = 0;
static thread_local std::optional<output_framerate::OutputIdentity> options_output;
#if defined(NR_NEXUS_TEST_NATIVE_SDK_CLOCK)
static thread_local int64_t test_now_ns = 0;
#endif

inline int64_t NowNs() {
#if defined(NR_NEXUS_TEST_NATIVE_SDK_CLOCK)
  if (test_now_ns != 0) return test_now_ns;
#endif
  return output_framerate::NowNs();
}

struct State {
  std::shared_mutex mutex;
  PFun_slDLSSGSetOptions* real = nullptr;
  PFun_slDLSSGGetState* get_state = nullptr;
  detour_guard::Record record;
  detour_guard::Record get_state_record;
  Present present = nullptr;
  Present1 present1 = nullptr;
  detour_guard::Record present_record;
  detour_guard::Record present1_record;
  uint64_t create_probe_generation = 0;
  int64_t next_options_lookup_ns = 0;
  bool installed = false;
};
static State state;

// Installation facts are separate from observed calls. These bits never grant
// a frame; the existing bounded source log uses them to explain a missing scope.
enum FrameHook : uint32_t {
  OPTIONS_ATTACHED = 1u << 0,
  REFLEX_ATTACHED = 1u << 1,
  PRESENT_RESOLVED = 1u << 2,
  PRESENT1_RESOLVED = 1u << 3,
  PRESENT_ATTACHED = 1u << 4,
  PRESENT1_ATTACHED = 1u << 5,
  PRESENT_ENTERED = 1u << 6,
  PRESENT_MATCHED = 1u << 7,
  PRESENT_HANDLED = 1u << 8,
  PRESENT_FORWARDED = 1u << 9,
  GET_STATE_ATTACHED = 1u << 10,
  GET_STATE_OBSERVED = 1u << 11,
  CREATE_PROVIDER_SELECTED = 1u << 13,
  CREATE_PROVIDER_AMBIGUOUS = 1u << 14,
  CREATE_STACK_CAPTURED = 1u << 15,
  CREATE_GATEWAY_FOUND = 1u << 16,
  CREATE_IMAGE_REVALIDATED = 1u << 17,
  CREATE_CONFLICTS_WITH_SDK = 1u << 18,
  CHI_BOUNDARIES_ATTACHED = 1u << 19,
  CHI_REQUEST_OBSERVED = 1u << 20,
  CHI_PRESENT_OBSERVED = 1u << 21,
  CHI_BASE_ONLY_OBSERVED = 1u << 22,
};
static std::atomic_uint32_t frame_hooks{0};

inline void NoteFrameHookFacts(uint32_t facts) {
  if ((frame_hooks.load(std::memory_order_relaxed) & facts) != facts) {
    frame_hooks.fetch_or(facts, std::memory_order_relaxed);
  }
}

struct ReflexMarkerHook {
  HMODULE module = nullptr;
  frame_source::SetMarker real = nullptr;
  detour_guard::Record record;
  bool installed = false;
};
static ReflexMarkerHook reflex_marker;
static ReflexMarkerHook pcl_marker;
struct MarkerForwarding {
  frame_source::SetMarker real;
  sl::PCLMarker marker;
  uint32_t frame;
};
static thread_local const MarkerForwarding* forwarding_marker = nullptr;

struct NativeCreateOrigin {
  struct Image {
    HMODULE module;
    uint64_t identity;
  };
  std::array<Image, 24> images{};
  size_t count = 0;
};
static std::mutex native_create_mutex;
static NativeCreateOrigin native_create_origin;

static sl::Result ObserveGameMarker(frame_source::SetMarker real, sl::PCLMarker marker, const sl::FrameToken& frame) {
  if (stopped.load(std::memory_order_acquire)) return real(marker, frame);
  const uint32_t token = static_cast<uint32_t>(frame);
  if (forwarding_marker != nullptr && forwarding_marker->real != real
      && forwarding_marker->marker == marker && forwarding_marker->frame == token) {
    // Reflex can forward the same event through PCL. A distinct reentrant
    // PresentStart still has to invalidate competing frame ownership.
    return real(marker, frame);
  }
  PinRuntimeCallback();
  const MarkerForwarding current{real, marker, token};
  struct Forwarding {
    const MarkerForwarding* previous;
    ~Forwarding() { forwarding_marker = previous; }
  } forwarding{std::exchange(forwarding_marker, &current)};
  const auto result = frame_source::ObserveMarker(real, marker, frame, NowNs);
  if (result == sl::Result::eOk && input::route.Selected() == input::Source::DLSS_G
      && static_cast<uint32_t>(marker) <= static_cast<uint32_t>(sl::PCLMarker::eRenderSubmitEnd)) {
    native_reflex::target.Mark(token, static_cast<uint8_t>(marker));
  }
  return result;
}

static sl::Result HookedReflexMarker(sl::PCLMarker marker, const sl::FrameToken& frame) {
  return ObserveGameMarker(reflex_marker.real, marker, frame);
}

static sl::Result HookedPCLMarker(sl::PCLMarker marker, const sl::FrameToken& frame) {
  return ObserveGameMarker(pcl_marker.real, marker, frame);
}

static const detour_guard::Hook REFLEX_MARKER_HOOK[] = {{
    .name = "slReflexSetMarker", .real = reinterpret_cast<void**>(&reflex_marker.real),
    .detour = reinterpret_cast<void*>(&HookedReflexMarker), .record = &reflex_marker.record,
}};

struct ReflexSleepHook {
  std::mutex mutex;
  PFun_slReflexSetOptions* options = nullptr;
  PFun_slReflexSleep* sleep = nullptr;
  detour_guard::Record options_record, sleep_record;
  std::optional<sl::ReflexOptions> requested;
  bool yielded = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  std::atomic_bool observation_only{false};
#endif
  int64_t next_probe_ns = 0;
};
static ReflexSleepHook reflex_sleep;

inline bool CanTranslateReflex(const sl::ReflexOptions& options) noexcept {
  // A game's explicit Reflex limiter is a separate player choice. Keep it
  // with Reflex rather than introducing a second wait or dropping the cap.
  return options.structVersion == sl::kStructVersion1 && options.next == nullptr && options.frameLimitUs == 0
      && (options.mode == sl::ReflexMode::eLowLatency || options.mode == sl::ReflexMode::eLowLatencyWithBoost);
}

inline bool YieldReflexSleep() noexcept {
  if (reflex_sleep.yielded) return true;
  auto statistics_only = *reflex_sleep.requested;
  statistics_only.mode = sl::ReflexMode::eOff;
  reflex_sleep.yielded = reflex_sleep.options(statistics_only) == sl::Result::eOk;
  return reflex_sleep.yielded;
}

inline void RestoreReflexSleep() noexcept {
  if (reflex_sleep.yielded && reflex_sleep.requested
      && reflex_sleep.options(*reflex_sleep.requested) == sl::Result::eOk) reflex_sleep.yielded = false;
}

static sl::Result HookedGameReflexOptions(const sl::ReflexOptions& options) {
  std::lock_guard lock(reflex_sleep.mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (reflex_sleep.observation_only.load(std::memory_order_acquire)) {
    const auto result = reflex_sleep.options(options);
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "NativeFgReflexGameOptions", TraceLoggingLevel(5),
          TraceLoggingUInt32(static_cast<uint32_t>(options.mode), "Mode"), TraceLoggingUInt32(options.frameLimitUs, "CapUs"),
          TraceLoggingBool(false, "Transferable"), TraceLoggingInt32(static_cast<int32_t>(result), "Result"));
    }
    return result;
  }
#endif
  const bool transferable = !stopped.load(std::memory_order_acquire) && CanTranslateReflex(options);
  sl::Result result;
  if (transferable && reflex_sleep.yielded) {
    auto statistics_only = options;
    statistics_only.mode = sl::ReflexMode::eOff;
    result = reflex_sleep.options(statistics_only);
  } else {
    result = reflex_sleep.options(options);
  }
  if (result == sl::Result::eOk) {
    temporal_backend::sl_game::game_limit_us.store(options.frameLimitUs, std::memory_order_release);
    temporal_backend::sl_game::game_boost.store(options.mode == sl::ReflexMode::eLowLatencyWithBoost, std::memory_order_release);
    if (transferable) {
      reflex_sleep.requested = options;
    } else {
      reflex_sleep.requested.reset();
      reflex_sleep.yielded = false;
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgReflexGameOptions", TraceLoggingLevel(5),
        TraceLoggingUInt32(static_cast<uint32_t>(options.mode), "Mode"), TraceLoggingUInt32(options.frameLimitUs, "CapUs"),
        TraceLoggingBool(transferable, "Transferable"), TraceLoggingInt32(static_cast<int32_t>(result), "Result"));
  }
#endif
  return result;
}

static sl::Result HookedGameReflexSleep(const sl::FrameToken& frame) {
  using native_reflex::WaitResult;
  std::lock_guard lock(reflex_sleep.mutex);
  const auto token = static_cast<uint32_t>(frame);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (reflex_sleep.observation_only.load(std::memory_order_acquire)) {
    namespace trace = temporal_backend::xefg_stage_timing;
    const bool observed = trace::Enabled();
    LARGE_INTEGER begin{}, end{};
    if (observed) QueryPerformanceCounter(&begin);
    const auto result = reflex_sleep.sleep(frame);
    if (observed) {
      QueryPerformanceCounter(&end);
      TraceLoggingWrite(trace::Provider(), "NativeFgReflexGameSleep", TraceLoggingLevel(5),
          TraceLoggingUInt32(token, "FrameToken"), TraceLoggingBool(false, "OptionsKnown"),
          TraceLoggingBool(false, "NativeYielded"), TraceLoggingUInt8(static_cast<uint8_t>(WaitResult::ORIGINAL), "Owner"),
          TraceLoggingInt32(static_cast<int32_t>(result), "ReflexResult"),
          TraceLoggingInt64(begin.QuadPart, "OriginalSleepBeginQpc"), TraceLoggingInt64(end.QuadPart, "OriginalSleepEndQpc"));
    }
    return result;
  }
#endif
  if (temporal_backend::sl_game::output_reflex.load(std::memory_order_acquire)) {
    // The physical writer starts the next interval before returning from
    // Present. The game's own PCL markers continue to identify its input.
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "NativeFgOutputReflex", TraceLoggingLevel(5),
          TraceLoggingUInt32(token, "FrameToken"));
    }
#endif
    return sl::Result::eOk;
  }
  const auto wait = !stopped.load(std::memory_order_acquire) && reflex_sleep.options != nullptr && reflex_sleep.requested
                      ? native_reflex::target.Sleep(token, &YieldReflexSleep) : WaitResult::ORIGINAL;
  if (wait == WaitResult::ORIGINAL) RestoreReflexSleep();
  // SL still receives Sleep and the original PCL markers for statistics.
  // If Intel was called, never perform a second wait for this token.
  const auto result = reflex_sleep.sleep(frame);
  if (wait == WaitResult::FAILED_AFTER_TRANSFER) RestoreReflexSleep();
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgReflexGameSleep", TraceLoggingLevel(5),
        TraceLoggingUInt32(token, "FrameToken"), TraceLoggingBool(reflex_sleep.requested.has_value(), "OptionsKnown"),
        TraceLoggingBool(reflex_sleep.yielded, "NativeYielded"), TraceLoggingUInt8(static_cast<uint8_t>(wait), "Owner"),
        TraceLoggingInt32(static_cast<int32_t>(result), "ReflexResult"));
  }
#endif
  return result;
}

static const detour_guard::Hook REFLEX_SLEEP_HOOKS[] = {
    {.name = "slReflexSetOptions", .real = reinterpret_cast<void**>(&reflex_sleep.options),
     .detour = reinterpret_cast<void*>(&HookedGameReflexOptions), .record = &reflex_sleep.options_record},
    {.name = "slReflexSleep", .real = reinterpret_cast<void**>(&reflex_sleep.sleep),
     .detour = reinterpret_cast<void*>(&HookedGameReflexSleep), .record = &reflex_sleep.sleep_record},
};

static const detour_guard::Hook PCL_MARKER_HOOK[] = {{
    .name = "slPCLSetMarker", .real = reinterpret_cast<void**>(&pcl_marker.real),
    .detour = reinterpret_cast<void*>(&HookedPCLMarker), .record = &pcl_marker.record,
}};

inline uintptr_t CurrentNativeBackbuffer(IUnknown* chain) {
  if (chain == nullptr) return 0;
  Microsoft::WRL::ComPtr<IDXGISwapChain3> swapchain;
  Microsoft::WRL::ComPtr<IUnknown> backbuffer;
  if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&swapchain)))
      || FAILED(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)))) return 0;
  return reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffer.Get()));
}

struct PresentDecisionScope {
  static inline thread_local const PresentDecisionScope* active = nullptr;
  static inline thread_local const PresentDecisionScope* publishing = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  static inline thread_local const PresentDecisionScope* diagnostic_opening = nullptr;
#endif

  IDXGISwapChain* swapchain;
  UINT flags;
  PresentObserved callback = nullptr;
  output_framerate::OutputIdentity output_identity;
  uintptr_t native_swapchain = 0;
  uint64_t binding_generation = 0;
  uint64_t present_call = 0;
  uint64_t physical_call = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  int64_t diagnostic_began_ns = 0;
#endif
  uintptr_t sdk_back_buffer = 0;
  uintptr_t application_back_buffer = 0;
  bool application_tags_conflicting = false;
  std::optional<output_framerate::NativeApplicationFrame> application_frame;
  const PresentDecisionScope* previous = active;
  std::optional<frame_source::SdkScope> frame_scope;

  PresentDecisionScope(IDXGISwapChain* output, UINT present_flags) : swapchain(output), flags(present_flags) {
    const bool observing = !stopped.load(std::memory_order_acquire) && (flags & DXGI_PRESENT_TEST) == 0;
    if (observing) {
      native_swapchain = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(swapchain));
    }
    const bool outermost = present_depth++ == 0;
    if (outermost && observing) {
      output_identity = output_framerate::MatchNativeSwapchain(native_swapchain);
      NoteFrameHookFacts(PRESENT_ENTERED | (output_identity ? PRESENT_MATCHED : 0u));
      const auto call = output_framerate::BeginNativeOutputPresent(output_identity, GetCurrentThreadId(), NowNs());
      binding_generation = call.binding;
      present_call = call.serial;
      physical_call = call.physical_serial;
#if defined(NR_NEXUS_DEV_CONTROL)
      diagnostic_began_ns = output_framerate::NowNs();
#endif
    }
    frame_scope.emplace(native_swapchain, observing && (!outermost || output_identity), NowNs());
    if (outermost && observing) {
      if (output_identity) {
        const bool has_tags = output_framerate::HasNativeApplicationTags(output_identity);
        sdk_back_buffer = CurrentNativeBackbuffer(swapchain);
        if (has_tags && sdk_back_buffer != 0) {
          application_back_buffer = sdk_back_buffer;
          application_frame = output_framerate::TakeNativeApplicationFrame(output_identity, binding_generation,
              application_back_buffer, NowNs(), &application_tags_conflicting);
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      namespace timing = temporal_backend::xefg_stage_timing;
      if (timing::Enabled() && (sdk_back_buffer != 0 || !output_identity)) {
        TraceLoggingWrite(timing::Provider(), "NativeFgXeFGPresentIdentity", TraceLoggingLevel(5),
            TraceLoggingUInt64(native_swapchain, "SdkSwapchain"),
            TraceLoggingUInt64(output_identity.swapchain, "Output"),
            TraceLoggingUInt64(output_identity.device, "Device"),
            TraceLoggingUInt64(output_identity.generation, "OutputGeneration"),
            TraceLoggingUInt64(binding_generation, "BindingGeneration"),
            TraceLoggingUInt64(sdk_back_buffer, "SdkBackbuffer"),
            TraceLoggingUInt64(present_call, "SdkPresentCall"),
            TraceLoggingUInt64(physical_call, "PhysicalPresentCall"));
      }
#endif
      callback = present_observed.load(std::memory_order_acquire);
      if (callback != nullptr) {
#if defined(NR_NEXUS_DEV_CONTROL)
        const auto* opening = std::exchange(diagnostic_opening, this);
#endif
        callback(swapchain, flags, PresentPhase::SDK_BEGIN);
#if defined(NR_NEXUS_DEV_CONTROL)
        diagnostic_opening = opening;
#endif
      }
    }
    active = (!outermost && observing && previous != nullptr && previous->native_swapchain == native_swapchain
        ? previous : this);
  }
  void Publish(HRESULT result, bool skip) const {
    active = previous;
    if (output_identity && !stopped.load(std::memory_order_acquire)) {
      if (SUCCEEDED(result)) {
        NoteFrameHookFacts(skip ? PRESENT_HANDLED : PRESENT_FORWARDED);
      }
      output_framerate::ObserveNativePresent(output_identity, SUCCEEDED(result), NowNs(),
          skip, binding_generation, application_frame,
          {.call = present_call, .first_backbuffer = sdk_back_buffer, .sdk_thread = GetCurrentThreadId(),
           .registered_scope = physical_call != 0, .physical_call = physical_call});
    }
    if (callback != nullptr) {
      const auto* outer = std::exchange(publishing, this);
      callback(swapchain, flags, FAILED(result) ? PresentPhase::SDK_FAILED
          : (skip ? PresentPhase::SDK_HANDLED : PresentPhase::SDK_FORWARD));
      publishing = outer;
    }
  }
  ~PresentDecisionScope() {
    active = previous;
    --present_depth;
  }
};

struct ChiDelivery {
  chi::Entrypoints real;
  detour_guard::Record request;
  detour_guard::Record boundary;
  detour_guard::Record present;
  std::atomic_bool ready{false};
};
static ChiDelivery chi_delivery;
static std::atomic_uint64_t pre_colour_serial{0};

struct ChiBoundary {
  void* context = nullptr;
  uint32_t frame = 0;
  int32_t generated = -1;
};
static thread_local ChiBoundary chi_boundary;
static thread_local output_framerate::OutputIdentity base_only_source;

inline bool ObserveChi(void* context) noexcept {
  return context != nullptr && chi_delivery.ready.load(std::memory_order_acquire)
      && !stopped.load(std::memory_order_acquire)
      && *static_cast<void* const**>(context) == chi_delivery.real.table;
}

static void HookedChiRequest(void* context, uint32_t frame, uint32_t interval, uint32_t flags,
                            const void* parameters) {
  if (ObserveChi(context)) {
    PinRuntimeCallback();
    const auto* present = PresentDecisionScope::active;
    if (present != nullptr && (flags & DXGI_PRESENT_TEST) == 0
        && output_framerate::RecordNativeColourRequest(present->output_identity, present->binding_generation,
            present->present_call, frame, pre_colour_serial.load(std::memory_order_acquire))) {
      NoteFrameHookFacts(CHI_REQUEST_OBSERVED);
    }
  }
  chi_delivery.real.request(context, frame, interval, flags, parameters);
}

static void HookedChiBoundary(void* context, uint32_t frame, int32_t generated, bool begin,
                             uint32_t interval, uint32_t flags, const void* parameters) {
  if (ObserveChi(context)) {
    PinRuntimeCallback();
    chi_boundary = (begin && (flags & DXGI_PRESENT_TEST) == 0 ? ChiBoundary{context, frame, generated}
                                                            : ChiBoundary{});
  }
  chi_delivery.real.boundary(context, frame, generated, begin, interval, flags, parameters);
}

static int HookedChiPresent(void* context, void* swapchain, uint32_t interval, uint32_t flags, void* parameters) {
  const auto outer = std::exchange(base_only_source, {});
  if (ObserveChi(context) && swapchain != nullptr && chi_boundary.context == context
      && (flags & DXGI_PRESENT_TEST) == 0) {
    PinRuntimeCallback();
    // A boundary alone has no swapchain. Consume it only inside the actual
    // native presentation of the exact registered physical chain.
    const auto boundary = std::exchange(chi_boundary, {});
    const auto endpoint = reinterpret_cast<uintptr_t>(
        renodx::utils::directx::NativeIdentity(static_cast<IDXGISwapChain*>(swapchain)));
    const auto output = output_framerate::MatchNativeSwapchain(endpoint);
    if (output) {
      NoteFrameHookFacts(CHI_PRESENT_OBSERVED);
      if (output_framerate::ConsumeNativeBaseOnlySource(output, endpoint, boundary.frame,
              boundary.generated >= 0, pre_colour_serial.load(std::memory_order_acquire))) {
        base_only_source = output;
        NoteFrameHookFacts(CHI_BASE_ONLY_OBSERVED);
      }
    }
  }
  const auto result = chi_delivery.real.present(context, swapchain, interval, flags, parameters);
  base_only_source = outer;
  return result;
}

static const detour_guard::Hook CHI_HOOKS[] = {
    {"CHI delimitPresentRequest", reinterpret_cast<void**>(&chi_delivery.real.request),
        reinterpret_cast<void*>(&HookedChiRequest), &chi_delivery.request},
    {"CHI delimitFrame", reinterpret_cast<void**>(&chi_delivery.real.boundary),
        reinterpret_cast<void*>(&HookedChiBoundary), &chi_delivery.boundary},
    {"CHI present", reinterpret_cast<void**>(&chi_delivery.real.present),
        reinterpret_cast<void*>(&HookedChiPresent), &chi_delivery.present},
};

inline size_t ProbeOptionsBytes(uint64_t version) {
  // sl_dlss_g.h labels the last member added by each version. Copy only
  // through that member, never sizeof(the current type) from an older object.
  using Options = sl::DLSSGOptions;
  switch (version) {
    case 1: return offsetof(Options, onErrorCallback) + sizeof(Options::onErrorCallback);
    case 2: return offsetof(Options, bReserved15) + sizeof(Options::bReserved15);
    case 3: return offsetof(Options, queueParallelismMode) + sizeof(Options::queueParallelismMode);
    case 4: return offsetof(Options, enableUserInterfaceRecomposition) + sizeof(Options::enableUserInterfaceRecomposition);
    case 5: return offsetof(Options, dynamicTargetFrameRate) + sizeof(Options::dynamicTargetFrameRate);
    default: return 0;
  }
}

#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
inline sl::Result ProbeSetOptions(PFun_slDLSSGSetOptions* real, const sl::ViewportHandle& viewport,
                                  const sl::DLSSGOptions& options, bool stopped) {
  const auto bytes = ProbeOptionsBytes(options.structVersion);
  fg_output_probe::NativeReceipt receipt{.stopped = stopped, .version_supported = bytes != 0,
      .viewport = static_cast<uint32_t>(viewport), .struct_version = options.structVersion};
  sl::DLSSGOptions copy;
  const auto* forwarded = &options;
  if (bytes != 0) {
    receipt.mode = static_cast<uint32_t>(options.mode);
    receipt.num_frames = options.numFramesToGenerate;
    receipt.original_flags = static_cast<uint32_t>(options.flags);
    receipt.forwarded_flags = receipt.original_flags;
    if (!stopped && options.mode == sl::DLSSGMode::eOn) {
      std::memcpy(&copy, &options, bytes);
      copy.flags |= sl::DLSSGFlags::eShowOnlyInterpolatedFrame;
      forwarded = &copy;
      receipt.flag_forwarded = true;
      receipt.forwarded_flags = static_cast<uint32_t>(copy.flags);
    }
  }
  const auto result = real(viewport, *forwarded);
  receipt.result = static_cast<int32_t>(result);
  receipt.reason = (stopped ? "stopped" : bytes == 0 ? "struct_version_not_supported"
      : !receipt.flag_forwarded ? "mode_not_on" : result != sl::Result::eOk ? "sdk_failed" : "show_only_forwarded");
  fg_output_probe::RecordNative(receipt, result == sl::Result::eOk);
  return result;
}
#endif

#if defined(NR_NEXUS_DEV_CONTROL)
struct OptionObservation {
  std::atomic_uint32_t calls{}, viewport{}, version{}, requested{}, forwarded{}, result{};
  std::atomic_uintptr_t frontend{};
};
static OptionObservation sl_options;
#endif

inline sl::DLSSGOptions ControlledGameMfgOptions(const sl::DLSSGOptions& original, uint32_t multiplier) noexcept {
  auto options = original;
  if (multiplier == 0 || original.mode == sl::DLSSGMode::eOff) {
    options.mode = sl::DLSSGMode::eOff;
  } else {
    options.mode = sl::DLSSGMode::eOn;
    options.numFramesToGenerate = multiplier - 1;
  }
  return options;
}

inline bool RejectedGameMfgRate(sl::Result result) noexcept {
  return result == sl::Result::eErrorInvalidParameter || result == sl::Result::eErrorFeatureNotSupported;
}

inline void PublishNativeMfgOptions(uint32_t view, const sl::DLSSGOptions& options,
                                    const output_framerate::OutputIdentity& entered_output) {
  output_framerate::ObserveNativeOptions(view, options.structVersion, static_cast<uint32_t>(options.mode),
      options.numFramesToGenerate < UINT32_MAX ? options.numFramesToGenerate + 1 : 0, entered_output);
  if (const auto callback = options_changed.load(std::memory_order_acquire);
      callback != nullptr && output_framerate::NativeViewportOutput(view) == entered_output) {
    const auto previous_output = std::exchange(options_output, entered_output);
    callback(options.mode != sl::DLSSGMode::eOff);
    options_output = previous_output;
  }
}

static sl::Result HookedSetOptions(const sl::ViewportHandle& viewport, const sl::DLSSGOptions& options) {
  const bool observing = !stopped.load(std::memory_order_acquire);
  if (observing) PinRuntimeCallback();
  const auto view = static_cast<uint32_t>(viewport);
  uintptr_t native_output = 0;
  const auto entered_output = output_framerate::NativeViewportOutput(view, &native_output);
  // Known viewports are associated with their own registered native output.
  const auto ticket = !observing || (entered_output && !native_output)
                          ? input::Lease{}
                          : input::route.Begin(input::Source::DLSS_G, view, 0, native_output);
  const auto control = (observing ? game_mfg_multiplier.load(std::memory_order_acquire) : nullptr);
  std::unique_lock cache(game_mfg_options.mutex, std::defer_lock);
  const bool keep_options = observing
      && (control || game_mfg_present.load(std::memory_order_acquire) != nullptr);
  if (keep_options) cache.lock();
  auto controlled_output = entered_output;
  if (control && !controlled_output) {
    if (const auto previous = game_mfg_options.viewports.find(view); previous != game_mfg_options.viewports.end()) {
      controlled_output = previous->second.output;
      native_output = output_framerate::NativeSwapchain(controlled_output);
    }
  }
  Microsoft::WRL::ComPtr<IDXGISwapChain> native_chain;
  auto requested = (control && native_output != 0
      && SUCCEEDED(reinterpret_cast<IUnknown*>(native_output)->QueryInterface(IID_PPV_ARGS(&native_chain)))
          ? control(native_chain.Get()) : std::nullopt);
  const auto bytes = (keep_options || ticket ? ProbeOptionsBytes(options.structVersion) : 0);
  // A game may submit its options before the first output can be adopted.
  const bool cacheable = keep_options && !ticket && bytes != 0 && options.next == nullptr;
  if (requested && cacheable) {
    if (const auto previous = game_mfg_options.viewports.find(view); previous != game_mfg_options.viewports.end()) {
      auto& saved = previous->second;
      if (saved.refused_multiplier != 0 && saved.refused_output == controlled_output && saved.refused_multiplier == *requested
          && options.mode != sl::DLSSGMode::eOff) {
        requested = (saved.output == controlled_output ? saved.controlled : std::nullopt);
      } else {
        saved.refused_multiplier = 0;
      }
    }
  }
  sl::DLSSGOptions copy;
  if (bytes != 0) {
    std::memcpy(&copy, &options, bytes);
  }
  auto* forwarded = &options;
  if (ticket && bytes != 0) {
    copy.mode = sl::DLSSGMode::eOff;
    forwarded = &copy;
  }
  if (requested && cacheable) {
    copy = ControlledGameMfgOptions(copy, *requested);
    forwarded = &copy;
  }
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  auto result = ProbeSetOptions(state.real, viewport, *forwarded, !observing);
#else
  auto result = state.real(viewport, *forwarded);
#endif
  if (requested && cacheable && result != sl::Result::eOk) {
    if (*requested > 1 && forwarded->mode == sl::DLSSGMode::eOn && controlled_output && RejectedGameMfgRate(result)) {
      auto& saved = game_mfg_options.viewports[view];
      saved.refused_output = controlled_output;
      saved.refused_multiplier = *requested;
    }
    // Unsupported requests must not disable the game's existing feature.
    result = state.real(viewport, options);
    forwarded = &options;
  }
  if (cacheable && result == sl::Result::eOk) {
    auto& saved = game_mfg_options.viewports[view];
    std::memcpy(&saved.requested, &options, bytes);
    SaveAppliedGameMfgOptions(saved, native_output != 0 ? controlled_output : output_framerate::OutputIdentity{},
                              forwarded != &options ? requested : std::nullopt, *forwarded);
  } else if (cache.owns_lock()) {
    game_mfg_options.viewports.erase(view);
  }
  if (cache.owns_lock()) cache.unlock();
  input::route.Complete(ticket, bytes != 0 && options.mode != sl::DLSSGMode::eOff,
                        bytes != 0 && result == sl::Result::eOk);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (input::route.Selected() == input::Source::DLSS_G) {
    sl_options.viewport = view;
    sl_options.version = static_cast<uint32_t>(options.structVersion);
    sl_options.requested = static_cast<uint32_t>(options.mode);
    sl_options.forwarded = static_cast<uint32_t>(forwarded->mode);
    sl_options.result = static_cast<uint32_t>(result);
    sl_options.frontend = ticket.frontend;
    ++sl_options.calls;
  }
#endif
  if (result == sl::Result::eOk && observing && options.structVersion >= sl::kStructVersion1) {
    PublishNativeMfgOptions(view, *forwarded, entered_output);
  }
  return result;
}

inline void UpdateGameMfgBeforePresent(IDXGISwapChain* swapchain, UINT flags) noexcept {
  const auto control = game_mfg_multiplier.load(std::memory_order_acquire);
  const auto late = game_mfg_present.load(std::memory_order_acquire);
  if ((!control && !late) || stopped.load(std::memory_order_acquire) || (flags & DXGI_PRESENT_TEST) != 0) return;
  auto desired = control ? control(swapchain) : std::nullopt;
  auto output = output_framerate::MatchNativeSwapchain(
      reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(swapchain)));
  const bool matched_swapchain = static_cast<bool>(output);
  if (!output && desired) {
    output = output_framerate::FindPresentOutput(0, CurrentNativeBackbuffer(swapchain));
  }
  if (!output || (!desired && !late)) return;
  const auto official_view = output_framerate::NativeViewport(output);
  uint32_t selected_view = 0;
  sl::DLSSGOptions applied;
  bool adopted = false;
  {
    std::unique_lock lock(game_mfg_options.mutex);
    const auto find_options = [&] {
      auto entry = game_mfg_options.viewports.end();
      if (official_view) return game_mfg_options.viewports.find(*official_view);
      // An authenticated game Present identifies the swapchain, not the
      // viewport. Untagged options may be used only if there is one live view.
      for (auto candidate = game_mfg_options.viewports.begin(); candidate != game_mfg_options.viewports.end(); ++candidate) {
        if (!candidate->second.submitted || candidate->second.requested.mode == sl::DLSSGMode::eOff) continue;
        if (entry != game_mfg_options.viewports.end()) return game_mfg_options.viewports.end();
        entry = candidate;
      }
      return entry;
    };
    auto entry = find_options();
    if (entry == game_mfg_options.viewports.end()) return;
    selected_view = entry->first;
    if (!desired) {
      const auto tagged_output = output_framerate::NativeViewportOutput(selected_view);
      if (tagged_output && tagged_output != output) return;
      if (!matched_swapchain || entry->second.requested.mode == sl::DLSSGMode::eOff
          || (entry->second.output && entry->second.output != output)) return;
      lock.unlock();
      desired = late(swapchain, output, GameMfgPresentPhase::PREPARE);
      if (!desired || *desired == 1 || !output_framerate::IsCurrentOutput(output)
          || output_framerate::NativeViewport(output) != official_view) return;
      lock.lock();
      entry = find_options();
      const auto current_tag = output_framerate::NativeViewportOutput(selected_view);
      if (current_tag && current_tag != output) return;
      if (entry == game_mfg_options.viewports.end() || entry->first != selected_view
          || entry->second.requested.mode == sl::DLSSGMode::eOff
          || (entry->second.output && entry->second.output != output)) return;
      if (*desired == 0 && (entry->second.output != output || !entry->second.controlled)) return;
      adopted = *desired != 0;
    }
    auto& saved = entry->second;
    if (saved.output && (saved.output.swapchain != output.swapchain || saved.output.device != output.device)) return;
    if (saved.refused_multiplier != 0) {
      if (saved.refused_output == output && saved.refused_multiplier == *desired) return;
      saved.refused_multiplier = 0;
    }
    // An app may set its mode before the first tag establishes the viewport
    // binding. Apply that preserved request on its first known Present.
    applied = ControlledGameMfgOptions(saved.requested, *desired);
    if (saved.output == output && saved.controlled == desired && saved.submitted) {
      // Options may have been applied while the swapchain receipt was not.
      // Retry only the missing receipt; don't reset the game SDK's state.
      if (!adopted) return;
    } else {
      const auto result = state.real(sl::ViewportHandle(selected_view), applied);
      if (result != sl::Result::eOk) {
        if (*desired > 1 && applied.mode == sl::DLSSGMode::eOn && RejectedGameMfgRate(result)) {
          saved.refused_output = output;
          saved.refused_multiplier = *desired;
        }
        return;
      }
      SaveAppliedGameMfgOptions(saved, output, desired, applied);
    }
  }
  if (adopted && !late(swapchain, output, GameMfgPresentPhase::ACCEPTED)) return;
  // The game's Present proves which swapchain may receive options, not
  // which resources its viewport tagged. Use the saved control association
  // for the UI, without enrolling unbound HUDless tags in NR ownership.
  PublishNativeMfgOptions(selected_view, applied, official_view ? output : output_framerate::OutputIdentity{});
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeGameMfgControl", TraceLoggingLevel(5),
        TraceLoggingUInt64(output.swapchain, "SwapChain"), TraceLoggingUInt64(output.generation, "OutputGeneration"),
        TraceLoggingUInt32(selected_view, "Viewport"), TraceLoggingUInt32(*desired, "Requested"),
        TraceLoggingUInt32(static_cast<uint32_t>(applied.mode), "Mode"),
        TraceLoggingUInt32(applied.numFramesToGenerate, "Interpolations"), TraceLoggingBool(official_view.has_value(), "TaggedViewport"));
  }
#endif
}

static sl::Result HookedGetState(const sl::ViewportHandle& viewport, sl::DLSSGState& output,
                                 const sl::DLSSGOptions* options) {
  if (!stopped.load(std::memory_order_acquire)) PinRuntimeCallback();
  const auto query = (!stopped.load(std::memory_order_acquire)
      ? output_framerate::BeginNativeState(static_cast<uint32_t>(viewport)) : output_framerate::NativeStateQuery{});
  const auto result = state.get_state(viewport, output, options);
  // Observe the application's existing call. An extra call would consume the
  // SDK's since-last-call counter and violate its non-thread-safe contract.
  if (!stopped.load(std::memory_order_acquire)) {
    const bool valid = result == sl::Result::eOk && output.structVersion >= sl::kStructVersion1;
    const bool usable = valid && output.status == sl::DLSSGStatus::eOk;
    if (usable) {
      NoteFrameHookFacts(GET_STATE_OBSERVED);
    }
    output_framerate::ObserveNativeState(query, usable, valid ? output.numFramesActuallyPresented : 0, NowNs());
  }
  return result;
}

static HRESULT HookedPresent(IDXGISwapChain* swapchain, UINT interval, UINT flags, bool& skip) {
  if (!stopped.load(std::memory_order_acquire)) PinRuntimeCallback();
  UpdateGameMfgBeforePresent(swapchain, flags);
  const PresentDecisionScope scope(swapchain, flags);
  const HRESULT result = state.present(swapchain, interval, flags, skip);
  scope.Publish(result, skip);
  return result;
}

static HRESULT HookedPresent1(IDXGISwapChain* swapchain, UINT interval, UINT flags,
                              const DXGI_PRESENT_PARAMETERS* parameters, bool& skip) {
  if (!stopped.load(std::memory_order_acquire)) PinRuntimeCallback();
  UpdateGameMfgBeforePresent(swapchain, flags);
  const PresentDecisionScope scope(swapchain, flags);
  const HRESULT result = state.present1(swapchain, interval, flags, parameters, skip);
  scope.Publish(result, skip);
  return result;
}

static const detour_guard::Hook PRESENT_HOOKS[] = {
    {"slHookPresent", reinterpret_cast<void**>(&state.present),
        reinterpret_cast<void*>(&HookedPresent), &state.present_record},
    {"slHookPresent1", reinterpret_cast<void**>(&state.present1),
        reinterpret_cast<void*>(&HookedPresent1), &state.present1_record},
};
}  // namespace internal

inline void ConfigureGameMfg(GameMfgMultiplier control, GameMfgPresent present = nullptr) noexcept {
  internal::game_mfg_present.store(present, std::memory_order_release);
  internal::game_mfg_multiplier.store(control, std::memory_order_release);
}

struct AppliedGameMfgOptions {
  uint32_t multiplier;
  uint64_t history_epoch;
  uint32_t refused_multiplier = 0;
};

inline std::optional<AppliedGameMfgOptions> ReadGameMfgAppliedOptions(const output_framerate::OutputIdentity& output) {
  if (!output_framerate::IsCurrentOutput(output)) return std::nullopt;
  const auto view = output_framerate::NativeViewport(output);
  std::shared_lock lock(internal::game_mfg_options.mutex);
  const auto& viewports = internal::game_mfg_options.viewports;
  const auto entry = (view ? viewports.find(*view) : std::ranges::find_if(viewports, [&](const auto& pair) {
    return pair.second.output == output && pair.second.controlled.has_value();
  }));
  if (entry == viewports.end() || entry->second.output != output || !entry->second.controlled) return std::nullopt;
  const auto& saved = entry->second;
  return AppliedGameMfgOptions{
    .multiplier = (saved.forwarded_mode == static_cast<uint32_t>(sl::DLSSGMode::eOff) ? 0u : saved.forwarded_frames + 1),
    .history_epoch = saved.history_epoch,
    .refused_multiplier = (saved.refused_output == output ? saved.refused_multiplier : 0u),
  };
}

inline uint32_t GameMfgRejectedMultiplier(const output_framerate::OutputIdentity& output) {
  if (!output_framerate::IsCurrentOutput(output)) return 0;
  const auto view = output_framerate::NativeViewport(output);
  std::shared_lock lock(internal::game_mfg_options.mutex);
  const auto& viewports = internal::game_mfg_options.viewports;
  const auto entry = (view ? viewports.find(*view) : std::ranges::find_if(viewports, [&](const auto& pair) {
    return pair.second.refused_output == output && pair.second.refused_multiplier != 0;
  }));
  return (entry != viewports.end() && entry->second.refused_output == output ? entry->second.refused_multiplier : 0u);
}

inline std::optional<uint32_t> GameMfgAppliedMultiplier(const output_framerate::OutputIdentity& output) {
  const auto applied = ReadGameMfgAppliedOptions(output);
  return applied ? std::optional(applied->multiplier) : std::nullopt;
}

inline std::optional<output_framerate::OutputIdentity> ChangedOutput() noexcept {
  return internal::options_output;
}

inline void Configure(void (*callback)(bool enabled) noexcept,
    void (*present)(IDXGISwapChain*, UINT, PresentPhase) noexcept = nullptr) {
  internal::options_changed.store(callback, std::memory_order_release);
  internal::present_observed.store(present, std::memory_order_release);
}

inline void ObserveNativeFeatureCreated() noexcept {
  // Capture the caller's image identity while it is still on the NGX stack.
  // Taking loader references or calling a plug-in gateway must wait for Poll.
  internal::NativeCreateOrigin origin;
  std::array<void*, origin.images.size()> stack{};
  const auto count = CaptureStackBackTrace(1, static_cast<DWORD>(stack.size()), stack.data(), nullptr);
  for (uint16_t frame = 0; frame < count; ++frame) {
    MEMORY_BASIC_INFORMATION mapping{};
    if (VirtualQuery(stack[frame], &mapping, sizeof(mapping)) == 0 || mapping.Type != MEM_IMAGE) continue;
    const auto module = static_cast<HMODULE>(mapping.AllocationBase);
    const auto end = origin.images.begin() + origin.count;
    if (std::find_if(origin.images.begin(), end, [module](const auto& image) { return image.module == module; })
        != end) continue;
    if (const auto identity = detour_guard::ImageIdentity(module); identity != 0) {
      origin.images[origin.count++] = {.module = module, .identity = identity};
    }
  }
  if (origin.count != 0) {
    internal::NoteFrameHookFacts(internal::CREATE_STACK_CAPTURED);
  }
  std::scoped_lock lock(internal::native_create_mutex);
  internal::native_create_origin = origin;
  internal::native_create_generation.fetch_add(1, std::memory_order_release);
}

inline bool LastNativeCreateFromGameMfg() noexcept {
  const auto provider = temporal_backend::sl_game::Lookup(temporal_backend::sl_game::GENERATION);
  if (!provider) return false;
  std::scoped_lock lock(internal::native_create_mutex);
  const auto& origin = internal::native_create_origin;
  const auto identity = detour_guard::ImageIdentity(provider);
  return identity != 0 && std::any_of(origin.images.begin(), origin.images.begin() + origin.count,
      [&](const auto& entry) { return entry.module == provider && entry.identity == identity; });
}

inline output_framerate::OutputIdentity UniqueControlledGameMfgOutput(uintptr_t device) {
  std::shared_lock lock(internal::game_mfg_options.mutex);
  output_framerate::OutputIdentity output;
  for (const auto& [_, options] : internal::game_mfg_options.viewports) {
    if (!options.submitted || !options.controlled || !*options.controlled
        || options.forwarded_mode == static_cast<uint32_t>(sl::DLSSGMode::eOff)
        || options.output.device != device || !output_framerate::IsCurrentOutput(options.output)) continue;
    if (output && output != options.output) return {};
    output = options.output;
  }
  return output;
}

inline bool HasNativeFeatureCreate() noexcept {
  return internal::native_create_generation.load(std::memory_order_acquire) != 0;
}

inline bool ObservesPresentDecisions() noexcept {
  return internal::decisions_ready.load(std::memory_order_acquire)
      && !internal::stopped.load(std::memory_order_acquire);
}

inline output_framerate::OutputIdentity ActivePresentOutput() {
  const auto* present = internal::PresentDecisionScope::active;
  if (!present || !present->output_identity || !present->present_call
      || internal::stopped.load(std::memory_order_acquire)) return {};
  if (output_framerate::MatchNativeSwapchain(present->native_swapchain) != present->output_identity
      || output_framerate::NativeBindingGeneration(present->output_identity) != present->binding_generation) return {};
  return present->output_identity;
}

inline frame_source::Frame CurrentPresentFrame(const void* output, ID3D12Resource* back_buffer) {
  const auto* present = internal::PresentDecisionScope::active;
  if (present == nullptr || !present->output_identity || present->sdk_back_buffer == 0
      || internal::stopped.load(std::memory_order_acquire)) {
    return {.reason = "sdk_present_frame_unavailable"};
  }
  if (reinterpret_cast<uintptr_t>(output) != present->native_swapchain
      || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(back_buffer))
          != present->sdk_back_buffer
      || output_framerate::MatchPresentOutput(present->output_identity.swapchain,
             present->sdk_back_buffer) != present->output_identity
      || output_framerate::NativeBindingGeneration(present->output_identity) != present->binding_generation) {
    return {.reason = "sdk_present_frame_changed"};
  }
  auto marker = frame_source::CurrentFrame(present->native_swapchain, internal::NowNs());
  if (!marker.available) return marker;
  if (present->application_tags_conflicting
      || (present->application_frame && present->application_frame->index != marker.frame)) {
    return {.reason = "sdk_present_start_conflicts_with_backbuffer_tag"};
  }
  // A game can reach the registered rotating backbuffer without a Streamline
  // viewport tag. The live output generation then identifies this lifetime.
  marker.generation = (present->binding_generation != 0 ? present->binding_generation : present->output_identity.generation);
  return marker;
}

inline bool InSdkPresent() noexcept { return internal::present_depth != 0; }

inline void BeginNativePreColour() noexcept {
  if (internal::chi_delivery.ready.load(std::memory_order_acquire)) {
    internal::pre_colour_serial.fetch_add(1, std::memory_order_acq_rel);
  }
}

inline bool IsNativeBaseOnlySource(const output_framerate::OutputIdentity& output) noexcept {
  return output && output == internal::base_only_source;
}

// The successful Streamline tag call is the viewport-to-output evidence.
// Look up the tagged native pointer as a recorded backbuffer before using it.
inline void ObserveBackBufferTags(uint32_t viewport, const sl::ResourceTag* tags, uint32_t count,
                                   std::optional<uint32_t> frame = std::nullopt,
                                   uint64_t resource_generation = 0) {
  if (tags == nullptr) return;
  output_framerate::OutputIdentity output;
  uintptr_t tagged_source = 0;
  uintptr_t tagged_back_buffer = 0;
  bool source_ambiguous = false;
  bool back_buffer_ambiguous = false;
  bool valid_until_present = true;
  bool scaling_output_tagged = false;
  bool back_buffer_has_no_resource = false;
  bool legacy_back_buffer_valid = true;
  const auto valid_persistent_resource = [](sl::ResourceLifecycle lifetime) {
    return lifetime == sl::ResourceLifecycle::eValidUntilPresent
        || lifetime == sl::ResourceLifecycle::eValidUntilEvaluate;
  };
  for (uint32_t index = 0; index < count; ++index) {
    const auto& tag = tags[index];
    if (tag.type == sl::kBufferTypeScalingOutputColor) {
      scaling_output_tagged = true;
      if (valid_persistent_resource(tag.lifecycle) && resource_generation != 0
          && tag.resource != nullptr && tag.resource->native != nullptr
          && tag.resource->type == sl::ResourceType::eTex2d) {
        const auto resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
            reinterpret_cast<IUnknown*>(tag.resource->native)));
        source_ambiguous |= tagged_source != 0 && tagged_source != resource;
        tagged_source = resource;
      } else {
        source_ambiguous = true;
      }
    }
    if (tag.type != sl::kBufferTypeBackbuffer) continue;
    // Streamline accepts extent-only BB tags. Only exact resources can
    // establish a new owner or supply an application's frame token.
    if ((tag.resource != nullptr && tag.resource->native == nullptr)
        || (tag.resource == nullptr && tag.extent)) {
      back_buffer_has_no_resource = true;
      continue;
    }
    if (tag.resource == nullptr || tag.resource->type != sl::ResourceType::eTex2d) {
      output_framerate::ReleaseNativeViewport(viewport, false);
      return;
    }
    const auto back_buffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(tag.resource->native)));
    const auto tagged = output_framerate::FindPresentOutput(0, back_buffer);
    if (!tagged || (output && output != tagged)) {
      output_framerate::ReleaseNativeViewport(viewport, false);
      return;
    }
    output = tagged;
    back_buffer_ambiguous |= tagged_back_buffer != 0 && tagged_back_buffer != back_buffer;
    tagged_back_buffer = back_buffer;
    valid_until_present &= tag.lifecycle == sl::ResourceLifecycle::eValidUntilPresent;
    legacy_back_buffer_valid &= valid_persistent_resource(tag.lifecycle);
  }
  if (back_buffer_has_no_resource && frame) output_framerate::WithdrawNativeApplicationTag(viewport, *frame);
  if (output) {
    output_framerate::BindNativeOutput(output, viewport, frame && !source_ambiguous ? tagged_source : 0, frame,
        {.back_buffer = (back_buffer_ambiguous ? 0 : tagged_back_buffer),
         .index = (valid_until_present && !back_buffer_has_no_resource ? frame : std::nullopt),
         .observed_ns = internal::NowNs()}, resource_generation);
  }
  if (!frame) {
    std::optional<output_framerate::OutputIdentity> legacy_back_buffer;
    if (output) legacy_back_buffer = (legacy_back_buffer_valid && !back_buffer_ambiguous
        ? output : output_framerate::OutputIdentity{});
    output_framerate::ObserveNativeLegacySourceTag(viewport, legacy_back_buffer, scaling_output_tagged,
        source_ambiguous ? 0 : tagged_source, resource_generation);
  }
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline frame_source::Frame CurrentFrame(uintptr_t output_identity) {
  return frame_source::CurrentFrame(output_identity, internal::NowNs());
}
#endif

inline uint32_t FrameHookFacts() {
  return internal::frame_hooks.load(std::memory_order_relaxed);
}

// Terminal logical disable; it does not drain an already executing callback.
// Both images remain pinned and the installed hook continues to pass through.
inline void Stop() noexcept {
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  fg_output_probe::StopNative();
#endif
  internal::stopped.store(true, std::memory_order_release);
  // A pending driver read holds only an identity and scalars. Detach must
  // abandon it without taking the observation mutex under the loader lock.
  input::Expose(input::Source::DLSS_G, false);
  output_framerate::ReleaseNative();
  frame_source::Stop();
  internal::options_changed.store(nullptr, std::memory_order_release);
  internal::present_observed.store(nullptr, std::memory_order_release);
  ConfigureGameMfg(nullptr);
  {
    std::unique_lock lock(internal::game_mfg_options.mutex);
    internal::game_mfg_options.viewports.clear();
  }
  internal::decisions_ready.store(false, std::memory_order_release);
  internal::chi_delivery.ready.store(false, std::memory_order_release);
  for (const auto& hook : internal::CHI_HOOKS) {
    if (hook.record->target != nullptr) {
      detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
    }
  }
  if (internal::state.installed) {
    detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::state.real),
        reinterpret_cast<void*>(&internal::HookedSetOptions), internal::state.record);
    if (internal::state.get_state != nullptr) {
      detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::state.get_state),
          reinterpret_cast<void*>(&internal::HookedGetState), internal::state.get_state_record);
    }
    if (internal::state.present != nullptr) {
      detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::state.present),
          reinterpret_cast<void*>(&internal::HookedPresent), internal::state.present_record);
    }
    if (internal::state.present1 != nullptr) {
      detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::state.present1),
          reinterpret_cast<void*>(&internal::HookedPresent1), internal::state.present1_record);
    }
  }
  {
    std::lock_guard lock(internal::reflex_sleep.mutex);
    internal::RestoreReflexSleep();
  }
  for (const auto& hook : internal::REFLEX_SLEEP_HOOKS) {
    if (hook.record->target != nullptr) detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
  }
  if (internal::pcl_marker.installed) {
    const auto& hook = internal::PCL_MARKER_HOOK[0];
    detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
  }
  if (internal::reflex_marker.installed) {
    detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::reflex_marker.real),
        reinterpret_cast<void*>(&internal::HookedReflexMarker), internal::reflex_marker.record);
  }
}

struct ActiveOptions {
  const void* function = nullptr;
  const void* present = nullptr;
  const void* present1 = nullptr;
  const void* state = nullptr;
  const void* common = nullptr;
};

// Hold the chosen image while checking its gateway and installing the hooks.
inline HMODULE ReferenceOptionsImage(const void* entry) noexcept {
  HMODULE module = nullptr;
  return entry != nullptr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
      reinterpret_cast<LPCWSTR>(entry), &module) ? module : nullptr;
}

namespace internal {
using PluginGateway = void* (*)(const char*);
using ImageReference = std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)>;

inline bool InPluginImage(HMODULE module, uint64_t size, const void* address) {
  return address != nullptr && reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module) < size;
}

inline void* ResolvePluginFunction(PluginGateway gateway, const char* name) {
  // Keep SEH in a scope without C++ objects requiring unwinding (MSVC C2712).
  ++lastgasp::expected_fault_depth;
  __try {
    __try {
      return gateway(name);
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                    ? EXCEPTION_EXECUTE_HANDLER
                    : EXCEPTION_CONTINUE_SEARCH) {
      return nullptr;
    }
  } __finally {
    --lastgasp::expected_fault_depth;
  }
}

inline void* FindLatencyEntry(HMODULE plugin, const char* name) {
  if (plugin == nullptr) return nullptr;
  const auto size = detour_guard::ImageIdentity(plugin) & 0xFFFFFFFFu;
  const auto gateway = reinterpret_cast<PluginGateway>(GetProcAddress(plugin, "slGetPluginFunction"));
  if (!InPluginImage(plugin, size, reinterpret_cast<const void*>(gateway))) return nullptr;
  auto* entry = ResolvePluginFunction(gateway, name);
  return InPluginImage(plugin, size, entry) ? entry : nullptr;
}

inline void PollReflexTranslation(bool output = false) {
  if (stopped.load(std::memory_order_acquire)) return;
  const bool native_translation = native_reflex::active.load(std::memory_order_acquire)
                                  && input::route.Selected() == input::Source::DLSS_G;
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool observe_sleep = temporal_backend::xefg_stage_timing::Enabled()
                             && temporal_backend::xefg_stage_timing::GameReflexObservationEnabled();
#else
  constexpr bool observe_sleep = false;
#endif
  if (!output && !native_translation && !observe_sleep) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (output || native_translation) {
    reflex_sleep.observation_only.store(false, std::memory_order_release);
  }
#endif
  if (reflex_sleep.options != nullptr && reflex_sleep.sleep != nullptr
      && (pcl_marker.installed || (!output && !native_translation))) return;
  const auto now = NowNs();
  if (!output && now < reflex_sleep.next_probe_ns) return;
  reflex_sleep.next_probe_ns = now + 1'000'000'000;
  if (reflex_sleep.options == nullptr && reflex_sleep.sleep == nullptr) {
    HMODULE module = nullptr;
    if (temporal_backend::sl_game::Reference(temporal_backend::sl_game::REFLEX, GET_MODULE_HANDLE_EX_FLAG_PIN, &module)) {
      const auto options = FindLatencyEntry(module, "slReflexSetOptions");
      const auto sleep = FindLatencyEntry(module, "slReflexSleep");
      if (options != nullptr && sleep != nullptr) {
        reflex_sleep.options = reinterpret_cast<PFun_slReflexSetOptions*>(options);
        reflex_sleep.sleep = reinterpret_cast<PFun_slReflexSleep*>(sleep);
#if defined(NR_NEXUS_DEV_CONTROL)
        reflex_sleep.observation_only.store(!output && !native_translation, std::memory_order_release);
#endif
        size_t failed = 0;
        [[maybe_unused]] const auto attached = detour_guard::AttachAll(REFLEX_SLEEP_HOOKS, &failed);
#if defined(NR_NEXUS_DEV_CONTROL)
        if (observe_sleep && !output && !native_translation) {
          namespace trace = temporal_backend::xefg_stage_timing;
          TraceLoggingWrite(trace::Provider(), "NativeFgReflexObservationAttached", TraceLoggingLevel(5),
              TraceLoggingUInt32(static_cast<uint32_t>(attached), "HooksAttached"),
              TraceLoggingUInt32(static_cast<uint32_t>(failed), "HooksFailed"),
              TraceLoggingUInt64(trace::Qpc(), "AttachedQpc"));
        }
#endif
      }
    }
  }
  if ((output || native_translation) && !pcl_marker.installed) {
    HMODULE module = nullptr;
    if (temporal_backend::sl_game::Reference(temporal_backend::sl_game::PCL, GET_MODULE_HANDLE_EX_FLAG_PIN, &module)) {
      if (auto* entry = FindLatencyEntry(module, "slPCLSetMarker")) {
        pcl_marker.real = reinterpret_cast<frame_source::SetMarker>(entry);
        size_t failed = 0;
        pcl_marker.installed = detour_guard::AttachAll(PCL_MARKER_HOOK, &failed) == 1;
        if (pcl_marker.installed) frame_source::Activate();
      }
    }
  }
}

struct OptionsImage {
  ImageReference module{nullptr, FreeLibrary};
  void* options = nullptr;
  void* state = nullptr;
  void* present = nullptr;
  void* present1 = nullptr;
  void* advertised_state = nullptr;
  bool exposes_dlssg_options = false;

  [[nodiscard]] bool HasPresentPair() const noexcept { return present != nullptr && present1 != nullptr; }
};

inline OptionsImage ReadOptionsImage(ImageReference module) {
  const auto plugin = module.get();
  if (plugin == nullptr) return {};
  const auto size = detour_guard::ImageIdentity(plugin) & 0xFFFFFFFFu;
  const auto gateway = reinterpret_cast<PluginGateway>(GetProcAddress(plugin, "slGetPluginFunction"));
  if (!InPluginImage(plugin, size, reinterpret_cast<const void*>(gateway))) return {};
  const auto options = ResolvePluginFunction(gateway, "slDLSSGSetOptions");
  const auto get_state = ResolvePluginFunction(gateway, "slDLSSGGetState");
  const auto present = ResolvePluginFunction(gateway, "slHookPresent");
  const auto present1 = ResolvePluginFunction(gateway, "slHookPresent1");
  OptionsImage image{.module = std::move(module),
      .options = (InPluginImage(plugin, size, options) ? options : nullptr),
      .state = (InPluginImage(plugin, size, get_state) ? get_state : nullptr),
      .present = (InPluginImage(plugin, size, present) ? present : nullptr),
      .present1 = (InPluginImage(plugin, size, present1) ? present1 : nullptr),
      .advertised_state = get_state,
      .exposes_dlssg_options = options != nullptr && get_state != nullptr};
  // Wrapping options does not change which plug-in owns the active Present
  // pair. Never adopt a wrapped SetOptions as the vendor's control endpoint.
  if (image.options == nullptr && (!image.exposes_dlssg_options || !image.HasPresentPair())) return {};
  return image;
}

inline OptionsImage ResolveOptionsImage(ActiveOptions active) {
  // The host's actual Present pair owns physical delivery. An options
  // wrapper may itself expose a different, otherwise valid plug-in gateway.
  if (active.present != nullptr && active.present1 != nullptr) {
    auto paired = ReadOptionsImage(ImageReference(ReferenceOptionsImage(active.present), FreeLibrary));
    if (active.present != paired.present || active.present1 != paired.present1) return {};
    return paired;
  }

  auto direct = ReadOptionsImage(ImageReference(ReferenceOptionsImage(active.function), FreeLibrary));
  if (direct.module == nullptr || direct.options != active.function
      || (active.present != nullptr && active.present != direct.present)
      || (active.present1 != nullptr && active.present1 != direct.present1)) return {};
  return direct;
}

inline const void* StateObservationEntry(const OptionsImage& image, const ActiveOptions& active) {
  if (image.state != nullptr) return image.state;
  // A wrapper can delegate state without owning Present. Observe its existing
  // query only if both the authenticated provider and host publish this ABI.
  if (image.HasPresentPair() && active.state != nullptr && active.state == image.advertised_state
      && active.state != active.function && active.state != image.present && active.state != image.present1) {
    return active.state;
  }
  return nullptr;
}

inline OptionsImage FindCreateProvider(uint64_t generation) {
  NativeCreateOrigin origin;
  {
    std::scoped_lock lock(native_create_mutex);
    if (generation != native_create_generation.load(std::memory_order_relaxed)) return {};
    origin = native_create_origin;
  }
  OptionsImage selected;
  for (size_t index = 0; index < origin.count; ++index) {
    const auto& caller = origin.images[index];
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(caller.module), &module)) continue;
    ImageReference image(module, FreeLibrary);
    if (module != caller.module || detour_guard::ImageIdentity(module) != caller.identity) continue;
    NoteFrameHookFacts(CREATE_IMAGE_REVALIDATED);
    if (GetProcAddress(module, "slGetPluginFunction") == nullptr) continue;
    NoteFrameHookFacts(CREATE_GATEWAY_FOUND);
    auto candidate = ReadOptionsImage(std::move(image));
    if (!candidate.exposes_dlssg_options || !candidate.HasPresentPair()) continue;
    if (selected.module != nullptr) {
      NoteFrameHookFacts(CREATE_PROVIDER_AMBIGUOUS);
      return {};
    }
    selected = std::move(candidate);
  }
  if (selected.module != nullptr) {
    NoteFrameHookFacts(CREATE_PROVIDER_SELECTED);
  }
  return selected;
}
}  // namespace internal

inline bool GameHasMfgProvider(const void* origin, std::span<const void* const> stack) noexcept {
  // A driver update can load several Streamline plugins under the same
  // opaque filename. Authenticate the actual DXGI caller by its own gateway.
  const auto is_provider = [](const void* address) {
    const auto image = internal::ReadOptionsImage(internal::ImageReference(ReferenceOptionsImage(address), FreeLibrary));
    return image.options != nullptr && image.HasPresentPair();
  };
  if (is_provider(origin) || std::ranges::any_of(stack, is_provider)) return true;

  // Some games enter DXGI through the interposer alone.
  HMODULE module = nullptr;
  if (!temporal_backend::sl_game::Reference(temporal_backend::sl_game::GENERATION, 0, &module)) return false;
  const auto game = internal::ReadOptionsImage(internal::ImageReference(module, FreeLibrary));
  return game.options != nullptr && game.HasPresentPair();
}

inline bool PrepareOutputReflex() {
  if (!temporal_backend::sl_game::Lookup(temporal_backend::sl_game::REFLEX)) return true;
  std::lock_guard lock(internal::state.mutex);
  internal::PollReflexTranslation(true);
  return internal::reflex_sleep.sleep != nullptr && internal::reflex_sleep.options != nullptr;
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void QueueDriverSleepRead(const void* device_identity, uint32_t sample) noexcept {
  std::unique_lock lock(internal::driver_sleep_read_mutex);
  if (device_identity && !internal::stopped.load(std::memory_order_acquire) && !internal::pending_driver_sleep_read) {
    internal::pending_driver_sleep_read = internal::DriverSleepRead{.device_identity = device_identity,
        .source_qpc = temporal_backend::xefg_stage_timing::Qpc(), .sample = sample};
  }
}

// The caller is the live ReShade DX12 Present callback, outside runtime and
// options locks. The queued identity is only compared, never dereferenced.
inline void ObserveDriverSleepOnPresent(IUnknown* device) noexcept {
  namespace reflex_timing = temporal_backend::xefg_stage_timing;
  if (!device || internal::stopped.load(std::memory_order_acquire)
      || !reflex_timing::Enabled() || !reflex_timing::GameReflexObservationEnabled()) return;
  {
    std::shared_lock lock(internal::driver_sleep_read_mutex);
    if (!internal::pending_driver_sleep_read) return;
  }
  const auto identity = renodx::utils::directx::NativeIdentity(device);
  std::optional<internal::DriverSleepRead> request;
  {
    std::unique_lock lock(internal::driver_sleep_read_mutex);
    if (internal::pending_driver_sleep_read && internal::pending_driver_sleep_read->device_identity == identity) {
      request.swap(internal::pending_driver_sleep_read);
    }
  }
  if (!request || internal::stopped.load(std::memory_order_acquire)) return;
  renodx::utils::directx::NativeFromReShadeProxy(&device);
  Microsoft::WRL::ComPtr<ID3D12Device> native_device;
  if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(&native_device)))) return;
  const temporal_backend::standalone_vfg::DisplayVrrProbe probe;
  const auto state = probe.ReadSleepStatus(native_device.Get());
  const auto luid = native_device->GetAdapterLuid();
  DWORD foreground = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
  TraceLoggingWrite(reflex_timing::Provider(), "NativeFgReflexDriverSleepStatus", TraceLoggingLevel(5),
      TraceLoggingInt32(state.result, "NvapiResult"), TraceLoggingBool(state.low_latency, "DriverLowLatency"),
      TraceLoggingBool(state.game_sleep, "GameSleepObserved"), TraceLoggingBool(state.driver_vsync, "DriverVsync"),
      TraceLoggingUInt32(state.interval_us, "IntervalUs"),
      TraceLoggingUInt32(luid.LowPart, "AdapterLow"), TraceLoggingInt32(luid.HighPart, "AdapterHigh"),
      TraceLoggingBool(foreground == GetCurrentProcessId(), "ForegroundProcess"),
      TraceLoggingUInt64(request->source_qpc, "SourceQpc"), TraceLoggingUInt32(request->sample, "Sample"));
}
#endif

// Call outside DllMain and without the host's runtime lock: discovery takes
// the loader lock, and AttachAll owns the existing Detours transaction lock.
// Only a real Present can choose a DLSS-G image after Streamline initialization.
// The separately identified Reflex marker may already be visible at device birth.
inline void Poll(ActiveOptions (*active_options_lookup)() noexcept = nullptr) {
  if (internal::stopped.load(std::memory_order_acquire)
      || internal::options_changed.load(std::memory_order_acquire) == nullptr) return;
  // The borrowed reference can be released only after dropping state.mutex.
  internal::OptionsImage active_image;
  internal::ImageReference common_image(nullptr, FreeLibrary);
  chi::Entrypoints common_entrypoints;
  ActiveOptions sdk;
  std::unique_lock lock(internal::state.mutex, std::try_to_lock);
  if (!lock.owns_lock() || internal::stopped.load(std::memory_order_acquire)) return;
  internal::PollReflexTranslation();
  if (internal::state.installed && internal::reflex_marker.installed) return;

  if (!internal::state.installed && active_options_lookup != nullptr) {
    // The packaged image can coexist with a driver-selected OTA module. The
    // Streamline host identifies the image and must be called outside our lock.
    const auto generation = internal::native_create_generation.load(std::memory_order_acquire);
    const bool new_generation = generation != 0 && internal::state.create_probe_generation != generation;
    const auto now = internal::NowNs();
    if (!new_generation && now < internal::state.next_options_lookup_ns) return;
    // Inspect this actual caller once. If the SDK was still starting, its own
    // lookup can succeed later without repeating the stack verification.
    if (new_generation) {
      internal::state.create_probe_generation = generation;
    }
    internal::state.next_options_lookup_ns = now + 1'000'000'000;
    lock.unlock();
    sdk = active_options_lookup();
    active_image = internal::ResolveOptionsImage(sdk);
    if (active_image.module == nullptr && new_generation) {
      active_image = internal::FindCreateProvider(generation);
      if (active_image.module != nullptr) {
        // A single active SDK entry may already identify a different real
        // gateway. An opaque wrapper alone does not contradict Create.
        const auto conflicts = [&](const void* entry, void* internal::OptionsImage::* method) {
          if (entry == nullptr || entry == active_image.*method) return false;
          const auto source = internal::ReadOptionsImage(
              internal::ImageReference(ReferenceOptionsImage(entry), FreeLibrary));
          return source.module != nullptr && entry == source.*method;
        };
        if (conflicts(sdk.present, &internal::OptionsImage::present)
            || conflicts(sdk.present1, &internal::OptionsImage::present1)) {
          internal::NoteFrameHookFacts(internal::CREATE_CONFLICTS_WITH_SDK);
          return;
        }
      }
    }
    if (active_image.module == nullptr) return;
    if (active_image.HasPresentPair() && sdk.common != nullptr) {
      common_image.reset(ReferenceOptionsImage(sdk.common));
      common_entrypoints = chi::ResolveEntryPoints(common_image.get());
    }
    lock.lock();
    if (internal::stopped.load(std::memory_order_acquire)
        || generation != internal::native_create_generation.load(std::memory_order_acquire)) return;
  }
  const HMODULE plugin = active_image.module.get();
  if (!internal::reflex_marker.installed
      && (internal::state.installed || plugin != nullptr
          || (active_options_lookup == nullptr && temporal_backend::sl_game::Lookup(temporal_backend::sl_game::GENERATION) != nullptr))) {
    HMODULE reflex = nullptr;
    if (temporal_backend::sl_game::Reference(temporal_backend::sl_game::REFLEX, GET_MODULE_HANDLE_EX_FLAG_PIN, &reflex)) {
      const auto reflex_size = detour_guard::ImageIdentity(reflex) & 0xFFFFFFFFu;
      const auto reflex_gateway = reinterpret_cast<internal::PluginGateway>(GetProcAddress(reflex, "slGetPluginFunction"));
      if (internal::InPluginImage(reflex, reflex_size, reinterpret_cast<const void*>(reflex_gateway))) {
        void* const marker = internal::ResolvePluginFunction(reflex_gateway, "slReflexSetMarker");
        if (internal::InPluginImage(reflex, reflex_size, marker)
            && !internal::stopped.load(std::memory_order_acquire)) {
          internal::reflex_marker.module = reflex;
          internal::reflex_marker.real = reinterpret_cast<frame_source::SetMarker>(marker);
          size_t failed = 0;
          internal::reflex_marker.installed = detour_guard::AttachAll(internal::REFLEX_MARKER_HOOK, &failed) == 1;
          if (internal::reflex_marker.installed) {
            internal::NoteFrameHookFacts(internal::REFLEX_ATTACHED);
            frame_source::Activate();
            if (internal::stopped.load(std::memory_order_acquire)) {
              detour_guard::Neutralize(reinterpret_cast<void* const*>(&internal::reflex_marker.real),
                  reinterpret_cast<void*>(&internal::HookedReflexMarker), internal::reflex_marker.record);
            }
          }
        }
      }
    }
  }
  if (internal::state.installed || plugin == nullptr) return;
  const bool has_decisions = active_image.HasPresentPair();
  const auto anchor = (has_decisions ? active_image.present : active_image.options);
  HMODULE pinned = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                          reinterpret_cast<LPCWSTR>(anchor), &pinned) || pinned != plugin) return;

  if (internal::stopped.load(std::memory_order_acquire)) return;

  internal::state.real = reinterpret_cast<PFun_slDLSSGSetOptions*>(active_image.options);
  if (active_image.present != nullptr) {
    internal::NoteFrameHookFacts(internal::PRESENT_RESOLVED);
  }
  if (active_image.present1 != nullptr) {
    internal::NoteFrameHookFacts(internal::PRESENT1_RESOLVED);
  }
  internal::state.present = has_decisions ? reinterpret_cast<internal::Present>(active_image.present) : nullptr;
  internal::state.present1 = has_decisions ? reinterpret_cast<internal::Present1>(active_image.present1) : nullptr;
  const detour_guard::Hook hooks[] = {{
      .name = "slDLSSGSetOptions",
      .real = reinterpret_cast<void**>(&internal::state.real),
      .detour = reinterpret_cast<void*>(&internal::HookedSetOptions),
      .record = &internal::state.record,
  }};
  size_t failed = 0;
  internal::state.installed = detour_guard::AttachAll(hooks, &failed) == 1;
  if (internal::state.installed) {
    internal::NoteFrameHookFacts(internal::OPTIONS_ATTACHED);
    input::Expose(input::Source::DLSS_G);
  }
  if (has_decisions) {
    const auto attached = detour_guard::AttachAll(internal::PRESENT_HOOKS, &failed);
    internal::state.installed = internal::state.installed || attached != 0;
    internal::decisions_ready.store(attached == 2, std::memory_order_release);
    if (attached != 0 && internal::state.present_record.target != nullptr) {
      internal::NoteFrameHookFacts(internal::PRESENT_ATTACHED);
    }
    if (attached != 0 && internal::state.present1_record.target != nullptr) {
      internal::NoteFrameHookFacts(internal::PRESENT1_ATTACHED);
    }
  }
  if (internal::decisions_ready.load(std::memory_order_acquire) && common_entrypoints.table != nullptr) {
    HMODULE pinned_common = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                          reinterpret_cast<LPCWSTR>(sdk.common), &pinned_common)
        && pinned_common == common_image.get()) {
      auto& delivery = internal::chi_delivery;
      delivery.real = common_entrypoints;
      const auto attached = detour_guard::AttachAll(internal::CHI_HOOKS, &failed);
      if (attached == std::size(internal::CHI_HOOKS) && !internal::stopped.load(std::memory_order_acquire)) {
        delivery.ready.store(true, std::memory_order_release);
        internal::NoteFrameHookFacts(internal::CHI_BOUNDARIES_ATTACHED);
      } else if (attached != 0) {
        for (const auto& hook : internal::CHI_HOOKS) {
          if (hook.record->target != nullptr) {
            detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
          }
        }
      }
    }
  }
  const auto state_entry = internal::StateObservationEntry(active_image, sdk);
  HMODULE state_module = nullptr;
  if (internal::state.installed && state_entry != nullptr
      && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
          reinterpret_cast<LPCWSTR>(state_entry), &state_module)) {
    internal::state.get_state = reinterpret_cast<PFun_slDLSSGGetState*>(const_cast<void*>(state_entry));
    const detour_guard::Hook state_hooks[] = {{
        .name = "slDLSSGGetState", .real = reinterpret_cast<void**>(&internal::state.get_state),
        .detour = reinterpret_cast<void*>(&internal::HookedGetState), .record = &internal::state.get_state_record,
    }};
    if (detour_guard::AttachAll(state_hooks, &failed) == 1) {
      internal::NoteFrameHookFacts(internal::GET_STATE_ATTACHED);
    }
  }
}

}  // namespace renodx::addons::dlss5::fg::native_options
