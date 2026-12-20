/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <span>
#include <thread>

#include "fg_source_limit.hpp"
#include "fg_source_wait.hpp"
#include "standalone_xefg_dx12.hpp"
#include "standalone_xefg_dynamic_environment.hpp"
#include "../fg_native_reflex.hpp"
#include "../temporal_backend_api.hpp"
#include "../temporal_depth_policy.hpp"
#include "../temporal_fg_api.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_present {
namespace sdk = standalone_xefg;
using Microsoft::WRL::ComPtr;

inline constexpr dynamic_fg::OutputLimitChoice SelectLinkedOutputLimit(const dynamic_fg::Options& options,
    uint32_t saved, bool has_legacy_interval, dynamic_fg::OutputLinkReference reference, uint32_t applied_auto = 0) noexcept {
  // A legacy XeLL interval is not an independently verified output FPS target.
  // Only a concrete linked target may replace it.
  if (has_legacy_interval) {
    reference.fps = 0;
  }
  return dynamic_fg::SelectLinkedOutputLimit(options, saved, reference, applied_auto);
}

// Camera constants belong to the selected guide domain, including the
// virtual projection paired with relative depth and estimated motion.
struct FrameCamera {
  float view[16]{};
  float projection[16]{};
  std::optional<std::array<float, 2>> jitter_pixels;
  sdk::CameraDomain domain = sdk::CameraDomain::SCENE;
  bool available = false;
  bool reset_history = false;
};

struct FrameInputs {
  sdk::Resource complete_base;
  sdk::Resource motion;
  sdk::Resource depth;
  sdk::Resource hudless;
  sdk::Resource ui;
  FrameCamera camera;
  bool complete_base_known = false;
  float motion_scale_x = 0.f, motion_scale_y = 0.f;
  CameraReadStatusDx12 camera_read;
  CameraDepthMapDx12 depth_map;
  ID3D12Fence* guides_fence = nullptr;
  uint64_t guides_value = 0;
  uint64_t estimate_reference_sequence = 0, nr_workload = 0;
  std::optional<DepthPolicy> shared_depth_policy;
  std::optional<float> relative_depth_device_scale;
  std::shared_ptr<const sdk::EarlyGuides> early_guides;
  fg::input::Lease reflex_input;
  uint32_t reflex_token = 0;
};
using ResolveInputs = void (*)(const WindowFrameDx12*, IDXGISwapChain4*, FrameInputs*, void*) noexcept;
using RetirementFailure = void (*)(void*, xefg_swapchain_result_t, void*) noexcept;
using ObserveInitialization = void (*)(const sdk::InitializationCapacity&, xefg_swapchain_result_t, bool replacing,
                                       void*) noexcept;

struct Options {
  sdk::RuntimePaths paths;
  uint32_t maximum_interpolations = 0;  // Use the runtime device limit.
  bool inverted_depth = true;
  bool motion_in_ndc = false;
  bool motion_contains_jitter = false;
  bool premultiplied_ui = true;
  xefg_swapchain_ui_mode_t ui_mode = XEFG_SWAPCHAIN_UI_MODE_AUTO;
  ResolveInputs resolve = nullptr;
  RetirementFailure retirement_failure = nullptr;
  void* context = nullptr;
  void* resolve_context = nullptr;  // Borrowed only by synchronous Prepare, never by the output worker.
  sdk::Settings settings;
  sdk::QuiesceXeLLGpu quiesce_xell_gpu = nullptr;
  sdk::DeviceIdentity device_identity = nullptr;
  ID3D12CommandQueue* (*native_application_queue)(ID3D12CommandQueue*) noexcept = nullptr;
  std::span<const std::byte> device_depth_shader;
  standalone_xefg_output::CreatePhysical create_paced_output = nullptr;
  IDXGIOutput* restrict_output = nullptr;
  bool high_priority_display_queue = false;
  bool pace_output = true;
  XeFGSelectBaseDx12 select_base = nullptr;
  XeFGSelectBaseWithFlagsDx12 select_base_with_flags = nullptr;
  ObserveInitialization observe_initialization = nullptr;
  standalone_xefg_output::BridgeCopyOrder* bridge_copy_order = nullptr;
  standalone_xefg_output::ResizeBuffersRouteDx12 resize_buffers;
  standalone_xefg_output::OutputChangeRouteDx12 output_change;
  standalone_xefg_output::BeginWindowChangeDx11 begin_window_change_dx11 = nullptr;
  standalone_xefg_output::BeginWindowChangeDx11 begin_explicit_resize_dx11 = nullptr;
  // The DX11 frontend consumes the retained output, writer selection and read receipts.
  bool managed_dx11_bridge = false;
  standalone_xefg_output::ExternalReceiver external_receiver = nullptr;
  // The frontend's arbiter supplies the current cap, including zero upon
  // losing ownership. Sample outside the owner lock, even on a Present retry.
  dynamic_fg::OutputLimitChoice (*read_output_fps)(void*, dynamic_fg::OutputLinkReference, uint32_t applied_auto,
                                                  bool xell_available) noexcept = nullptr;
  bool tensor_acceleration = false;
  sdk::tensor::NativeInterface native_interface = nullptr;
  bool streamline_presentation = false;
  bool require_streamline = false;
  bool live_multiplier = false;
  bool queue_after_game_render = false;
  std::shared_ptr<sdk::streamline::Session> streamline_session;
};

enum class InputState : uint32_t { BASE_ONLY, CAMERA_UNAVAILABLE, BASE_UNAVAILABLE, INITIALIZATION_MISMATCH, GUIDES_UNAVAILABLE, TAGGED, SDK_REJECTED, DEPTH_PAIR_UNAVAILABLE };
struct Diagnostics {
  InputState input = InputState::BASE_ONLY;
  sdk::Receipt submission;
  uint64_t sdk_frames_queued = 0;
  bool low_latency_enabled = false;  // Configured SDK state, not measured effect.
  PacingOwner pacing_owner = PacingOwner::UNCONFIRMED;
  sdk::SettingsStatus settings;
  xefg_swapchain_result_t initialization_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t retirement_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  CameraReadStatusDx12 camera_read;
  xefg_swapchain_result_t resize_begin_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t resize_end_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  std::optional<OutputLimitStatus> output_limit;
  sdk::DynamicStatus dynamic;
  bool driver_limit_configured = false;
  bool tensor_requested = false;
  bool tensor_active = false;
  bool streamline_requested = false;
  bool streamline_hosted = false;
  uint32_t streamline_submitted_multiplier = 0;
  uint32_t delivered_multiplier = 0;  // 0 unknown, 1 base only, otherwise a complete group.
  bool live_rate = false;
};

struct DeferredFrame {
  sdk::Frame frame;
  std::array<ComPtr<ID3D12Resource>, 5> inputs;
  std::array<ComPtr<ID3D12Fence>, 7> fences;

  explicit DeferredFrame(const sdk::Frame& source) : frame(source) {
    const std::array resources{&source.base, &source.motion, &source.depth, &source.hudless, &source.ui};
    for (size_t index = 0; index < resources.size(); ++index) {
      inputs[index] = resources[index]->texture;
      fences[index] = resources[index]->producer_fence;
    }
    fences[resources.size()] = source.producer_fence;
    fences.back() = source.guides_fence;
  }
};

enum class ReplacementPhase { RETIRING, INITIALIZING, COMPLETE };

struct Handoff {
  ComPtr<IDXGIFactory2> factory;
  ComPtr<ID3D12CommandQueue> fg_queue;
  ComPtr<ID3D12CommandQueue> native_application_queue;
  std::optional<DXGI_SWAP_CHAIN_FULLSCREEN_DESC> fullscreen;
  sdk::CreateInfo setup;
  ComPtr<standalone_xefg_output::SwapChain> base;
  uint64_t base_outputs = 0;
  standalone_xefg_output::BaseFrame retry_base;
  ComPtr<ID3D12Fence> transition_read_fence;
  std::unique_ptr<sdk::Window> replacement;
  std::thread worker;
  std::atomic_bool ready{false};
  std::atomic<ReplacementPhase> replacement_phase{ReplacementPhase::COMPLETE};
  std::mutex replacement_completion_mutex;
  std::condition_variable replacement_completed;
  bool waiting_for_resize = false;
  xefg_swapchain_result_t result = XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
  bool reload_compatibility = false;
  uint32_t compatible_interpolations = 0;
  bool base_active = false;
  bool native_resize = false;
  bool resize_preserves_retry = false;
  std::optional<sdk::Settings> refused_cold_request;
  xefg_swapchain_result_t cold_refusal = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  std::optional<uint32_t> last_live_interpolations;

  void RefuseRate(const sdk::Settings& request, xefg_swapchain_result_t result) noexcept {
    refused_cold_request = request;
    cold_refusal = result;
    if (setup.streamline_session != nullptr) setup.streamline_session->PublishRejectedMultiplier(request.interpolations + 1);
  }
  void ClearRateRefusal() noexcept {
    refused_cold_request.reset();
    if (setup.streamline_session != nullptr) setup.streamline_session->PublishRejectedMultiplier(0);
  }

  bool HasBaseRetry() const noexcept { return retry_base.image != nullptr || retry_base.PhysicallyAccepted(); }

  bool RefreshOutput(const void* sdk_writer = nullptr) noexcept {
    DXGI_SWAP_CHAIN_DESC1 actual{};
    if (FAILED(setup.retained_output->RefreshDescription(&actual, sdk_writer))) return false;
    if (sdk_writer != nullptr && FAILED(base->RefreshSdkStorage(sdk_writer, actual))) return false;
    // Recreate the SDK from the game's buffer count. The SDK chooses its own
    // physical count, which the retained factory still checks independently.
    if (!setup.managed_dx11_bridge && setup.description.BufferCount != 0) {
      actual.BufferCount = setup.description.BufferCount;
    }
    setup.description = actual;
    return true;
  }
};

enum class RetirementScope { NONE, SDK_ONLY, WINDOW };

inline HRESULT RetirementFactoryResult(RetirementScope scope, WindowResult result = WindowResult::FAILED) noexcept {
  if (scope == RetirementScope::WINDOW) return DXGI_ERROR_INVALID_CALL;
  if (scope == RetirementScope::SDK_ONLY || result == WindowResult::EXTERNAL_PENDING) return S_FALSE;
  return S_OK;
}

struct Owner {
  std::shared_mutex mutex;
  std::unique_ptr<sdk::Window> window = std::make_unique<sdk::Window>();
  std::unique_ptr<Handoff> handoff;
  std::shared_ptr<standalone_xefg_output::PhysicalOutput> retiring_streamline_output;
  Options options;
  RetirementScope retirement_scope = RetirementScope::WINDOW;
  WindowStatusDx12 status;
  WindowObserverDx12 observer = nullptr;
  void* observer_context = nullptr;
  Diagnostics diagnostics;
  uint32_t next_present_id = 1;
  fg::input::Lease reflex_input;
  fg::native_reflex::FrameIds reflex_ids;
  uint64_t next_sequence = 1;
  bool pending = false;
  std::optional<DeferredFrame> deferred;
  std::optional<HRESULT> prepare_failure;
  std::optional<UINT> retry_flags;
  UINT retry_interval = 0;
  WindowReceiptDx12 receipt;
  fg_limit::SourceClock output_limit_clock;
  fg_limit::OutputLimitWake output_limit_wake;
  uint32_t output_fps = 0;
  bool legacy_interval_active = false, linked_limit_active = false;
  uint32_t last_group_frames = 1;
  std::shared_ptr<sdk::PhysicalGroup> last_group_physical;
  uint64_t output_limit_revision = 0;

  struct DynamicGroup {
    sdk::DynamicOutput::Source source;
    std::shared_ptr<sdk::PhysicalGroup> physical;
    sdk::DisplayHints display;
    uint32_t nexus_fps = 0;
    bool rejected = false, attempted = false;
  };
  sdk::DynamicOutput dynamic;
  sdk::DynamicDisplayProbe display_probe;
  sdk::DynamicReturnClock return_clock;
  dynamic_fg::AutoOutputReference auto_output_reference;
  std::atomic<dynamic_fg::OutputLinkReference> output_link_reference{};
  std::atomic_uint32_t applied_auto_limit{0};
  HMONITOR dynamic_monitor = nullptr;
  sdk::Settings selected;
  sdk::DynamicOutput::Run selected_run;
  sdk::DynamicOutput::Source source_attempt;
  std::deque<DynamicGroup> dynamic_groups;
  std::shared_ptr<sdk::PhysicalGroup> host_receipt, latest_dynamic_physical;

  void ResetDynamic(bool same_output = true) noexcept {
    dynamic.Invalidate(same_output);
    return_clock.Reset();
    auto_output_reference = {};
    output_link_reference.store({}, std::memory_order_release);
    applied_auto_limit.store(0, std::memory_order_release);
    dynamic_groups.clear();
    latest_dynamic_physical.reset();
    source_attempt = {};
    host_receipt.reset();
    diagnostics.delivered_multiplier = 0;
  }

  void SetSource(const WindowFrameDx12& frame) noexcept {
    source_attempt = {.run = selected_run, .epoch = frame.source_epoch, .sequence = frame.source_sequence,
        .color = frame.color_version, .source_ns = (frame.media.identified ? 0 : frame.source_time_ns), .nr_pending = frame.nr_edited};
    host_receipt.reset();
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  void TraceDynamicGroup(const DynamicGroup& group, const sdk::PhysicalGroup::Snapshot& actual,
                         const dynamic_fg::Limits& limits, const sdk::DynamicStatus& before) const noexcept {
    constexpr auto count = sdk::PhysicalGroup::MAX_PICTURES;
    std::array<int64_t, count> entry{}, returned{};
    for (size_t phase = 0; phase < count; ++phase) {
      entry[phase] = actual.phases[phase].entered;
      returned[phase] = actual.phases[phase].returned;
    }
    const auto state = dynamic.Read();
    const auto& run = group.source.run;
    const bool current = run.intent == before.intent && run.multiplier == before.desired && (actual.mask & 1u) != 0;
    const bool applied = current && ((actual.mask & 3u) == 3u || actual.streamline_presented != 0)
        && run.multiplier == group.physical->multiplier;
    const auto goal = (current ? state.goal : dynamic_fg::Goal{});
    const bool closed_window = state.window_serial != 0 && state.window_serial != before.window_serial;
    const auto decision = (current && (state.intent != before.intent || closed_window) ? state.decision : dynamic_fg::Action::HOLD);
    TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGDynamicGroup", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Owner"),
        TraceLoggingUInt64(group.source.epoch, "SourceEpoch"), TraceLoggingUInt64(group.source.sequence, "SourceSequence"),
        TraceLoggingUInt64(group.source.color, "ColorVersion"), TraceLoggingUInt32(group.physical->present_id, "PresentId"),
        TraceLoggingUInt64(run.intent, "Intent"), TraceLoggingUInt32(run.multiplier, "Desired"),
        TraceLoggingUInt32(group.physical->multiplier, "Committed"),
        TraceLoggingUInt32(applied ? run.multiplier : 0, "Applied"),
        TraceLoggingUInt32(actual.mask, "AcceptedMask"), TraceLoggingBool(actual.complete_range, "CompleteRange"),
        TraceLoggingUInt32(actual.streamline_presented, "StreamlinePresented"),
        TraceLoggingBool(group.attempted, "SdkAttempt"), TraceLoggingBool(group.rejected, "SdkRejected"),
        TraceLoggingUInt32(static_cast<uint32_t>(actual.FirstOwner()), "FirstPacingOwner"),
        TraceLoggingBool(actual.gate_installed, "SoftwareGate"), TraceLoggingBool(actual.software_waited, "SoftwareWait"),
        TraceLoggingUInt32(actual.phases[0].sync, "BaseSync"), TraceLoggingUInt32(actual.phases[0].flags, "BaseFlags"),
        TraceLoggingUInt32(actual.phases[1].sync, "FirstSync"), TraceLoggingUInt32(actual.phases[1].flags, "FirstFlags"),
        TraceLoggingInt64Array(entry.data(), count, "PhaseEntryQpc"),
        TraceLoggingInt64Array(returned.data(), count, "PhaseReturnQpc"),
        TraceLoggingInt64(group.source.source_ns, "SourceNs"), TraceLoggingFloat64(group.source.wait_ms, "SourceWaitMs"),
        TraceLoggingUInt64(group.source.nr_workload, "NrWorkload"), TraceLoggingBool(group.source.nr_pending, "NrPending"),
        TraceLoggingUInt32(group.nexus_fps, "NexusLimit"), TraceLoggingUInt32(group.display.profile_limit, "DriverProfileHint"),
        TraceLoggingUInt32(limits.external_output, "ExternalLimit"),
        TraceLoggingUInt32(static_cast<uint32_t>(limits.display), "DisplayMode"),
        TraceLoggingFloat64(goal.requested, "Target"), TraceLoggingFloat64(goal.effective, "Goal"),
        TraceLoggingUInt32(static_cast<uint32_t>(goal.source), "GoalSource"),
        TraceLoggingUInt32(static_cast<uint32_t>(decision), "Decision"),
        TraceLoggingUInt64(state.intent, "NextIntent"), TraceLoggingUInt32(state.desired, "NextDesired"),
        TraceLoggingUInt64(current ? state.window_serial : 0, "WindowSerial"));
  }
#endif

  void DrainDynamic() noexcept {
    while (!dynamic_groups.empty()) {
      auto& group = dynamic_groups.front();
      const auto actual = group.physical->Read();
      if ((actual.mask & 1u) == 0) {
        // Once a newer B is known to have reached the same physical writer,
        // this old attribution is no longer pending. Its outcome is unknown.
        if (std::ranges::none_of(dynamic_groups, [](const DynamicGroup& newer) {
          return (newer.physical->Read().mask & 1u) != 0;
        })) break;
#if defined(NR_NEXUS_DEV_CONTROL)
        if (group.source.run.intent != 0 && xefg_stage_timing::Enabled()) {
          TraceDynamicGroup(group, actual, {}, dynamic.Read());
        }
#endif
      } else {
        if (options.live_multiplier && handoff != nullptr) {
          const auto planned = group.physical->multiplier;
          const bool complete = planned >= dynamic_fg::MIN_MULTIPLIER && planned <= dynamic_fg::MAX_MULTIPLIER
              && (actual.streamline_presented == planned
                  || (actual.complete_range && actual.mask == (1u << planned) - 1u));
          const bool base_only = actual.complete_range && actual.mask == 1u && actual.streamline_presented == 0;
          diagnostics.delivered_multiplier = (complete ? planned : (base_only ? 1u : 0u));
          if (complete) {
            handoff->last_live_interpolations = planned - 1;
          }
        }
        sdk::DynamicOutput::Delivery delivered{.source = group.source, .accepted_mask = actual.mask,
            .multiplier = group.physical->multiplier, .first_owner = actual.FirstOwner(),
            .rejected = group.rejected, .complete_range = actual.complete_range, .attempted = group.attempted,
            .streamline_presented = actual.streamline_presented,
            .evidence = (options.streamline_session != nullptr ? dynamic_fg::Evidence::STREAMLINE_REPORTED
                                                              : dynamic_fg::Evidence::PHYSICAL)};
        for (uint32_t phase = 0; phase < delivered.accepted_ns.size(); ++phase) {
          delivered.accepted_ns[phase] = sdk::sdk_direct::internal::ToNs(actual.phases[phase].returned);
        }
        // A verified fixed-mode prefix remains useful after the player
        // enables Auto on this output. No render or limiter is changed.
        const auto previously = return_clock.ScopeEpoch();
        const auto limits = return_clock.Observe(group.display, actual, group.nexus_fps);
        if (previously != return_clock.ScopeEpoch()) {
          auto_output_reference = {};
        }
        auto_output_reference.Observe(limits,
            group.display.profile_limit_known ? std::optional{group.display.profile_limit} : std::nullopt,
            group.display.monitor != nullptr && group.display.vrr.status == standalone_vfg::DisplayVrrStatus::OK,
            group.display.vrr.enabled && group.display.vrr.requested);
        output_link_reference.store(auto_output_reference.value, std::memory_order_release);
#if defined(NR_NEXUS_DEV_CONTROL)
        const bool traced = group.source.run.intent != 0 && xefg_stage_timing::Enabled();
        const auto before = (traced ? dynamic.Read() : sdk::DynamicStatus{});
#endif
        dynamic.Observe(delivered, limits, return_clock.ScopeEpoch());
#if defined(NR_NEXUS_DEV_CONTROL)
        if (traced) TraceDynamicGroup(group, actual, limits, before);
#endif
        if (group.source.run.intent != 0 && dynamic.Read().intent == group.source.run.intent) {
          latest_dynamic_physical = group.physical;
        }
      }
      dynamic_groups.pop_front();
    }
  }

  void AcceptSource(std::shared_ptr<sdk::PhysicalGroup> physical, bool rejected = false, bool attempted = false) noexcept {
    if (physical == nullptr || source_attempt.sequence == 0 || physical->epoch != source_attempt.epoch
        || physical->sequence != source_attempt.sequence || physical->color != source_attempt.color) return;
    const auto display = display_probe.Read();
    DrainDynamic();
    // Observation is bounded by the existing physical in-flight capacity.
    try {
      dynamic_groups.push_back({source_attempt, std::move(physical), display, output_fps, rejected, attempted});
      if (dynamic_groups.size() > standalone_xefg_output::StagedOutput::SNAPSHOT_CAPACITY) dynamic_groups.pop_front();
    } catch (const std::bad_alloc&) {
      // The accepted B and its source budget stay owned by the original path.
    }
    DrainDynamic();
  }

  uint32_t OutputBudgetFrames() const noexcept {
    if (last_group_physical == nullptr) return last_group_frames;
    const auto group = last_group_physical->Read();
    if (group.streamline_presented != 0) return group.streamline_presented;
    const auto accepted = static_cast<uint32_t>(std::popcount(group.mask));
    // Past B no I can legally be inserted into this source. Before B, an
    // observed I is a lower bound, not permission to release the balance.
    return (group.complete_range ? accepted : (std::max)(last_group_frames, accepted));
  }

  void ResetOutputLimit() noexcept {
    output_limit_clock.Reset();
    last_group_frames = 1;
    last_group_physical.reset();
    ++output_limit_revision;
    diagnostics.output_limit.reset();
    output_limit_wake.Notify();
  }

  void SetOutputFps(uint32_t fps) noexcept {
    if (fps == output_fps) return;
    applied_auto_limit.store(0, std::memory_order_release);
    output_fps = fps;
    linked_limit_active = false;
    ResetOutputLimit();
  }

  [[nodiscard]] dynamic_fg::OutputLinkReference OutputLinkEvidence() const noexcept {
    auto reference = output_link_reference.load(std::memory_order_acquire);
    const auto display = display_probe.Cached();
    if (display.monitor != nullptr) {
      reference.UpdateDriverProfile(display.profile_limit_known ? std::optional{display.profile_limit} : std::nullopt);
      reference.fresh &= display.vrr.status == standalone_vfg::DisplayVrrStatus::OK;
    }
    return reference;
  }

  dynamic_fg::OutputLimitChoice ReadLiveOutputLimit() const noexcept {
    if (options.read_output_fps == nullptr) return {};
    return options.read_output_fps(options.context, OutputLinkEvidence(), applied_auto_limit.load(std::memory_order_acquire),
                                   options.streamline_session == nullptr);
  }

  void SetLiveOutputFps(dynamic_fg::OutputLimitChoice choice) noexcept {
    if (choice.linked && choice.fps != 0 && window != nullptr && (output_fps == 0 || legacy_interval_active)) {
      const auto status = window->ReadSettings();
      if (status.xell_mode_valid) {
        legacy_interval_active = status.xell_minimum_interval_us != 0;
      }
    }
    // The XeLL transition uses its existing SDK receipt. Don't start a
    // second Nexus budget while the previous interval is still in force.
    SetOutputFps(choice.linked && legacy_interval_active ? 0u : choice.fps);
    linked_limit_active = choice.linked && output_fps != 0;
    applied_auto_limit.store(choice.linked_auto ? output_fps : 0u, std::memory_order_release);
  }
};

inline IDXGISwapChain4* OutputControl(void* context) noexcept {
  auto& owner = *static_cast<Owner*>(context);
  std::shared_lock lock(owner.mutex);
  return (owner.window != nullptr ? owner.window->OutputControl() : nullptr);
}

inline sdk::Settings SelectSourceSettings(Owner& owner, sdk::Settings requested) noexcept {
  if (owner.options.streamline_session != nullptr) {
    requested.pacing_mode = sdk::PacingMode::STREAMLINE;
    requested.xell_minimum_interval_us = 0;
  }
  if ((requested.dynamic.enabled || owner.selected.dynamic.enabled)
      && (owner.pending || owner.deferred.has_value() || owner.prepare_failure.has_value()
          || owner.retry_flags.has_value() || (owner.handoff != nullptr && owner.handoff->HasBaseRetry()))) {
    requested.interpolations = owner.selected.interpolations;
    requested.pacing_mode = owner.selected.pacing_mode;
    return requested;
  }
  const auto monitor = owner.display_probe.CurrentMonitor();
  if (monitor != nullptr && owner.dynamic_monitor != monitor) {
    if (owner.dynamic_monitor != nullptr) owner.ResetDynamic(false);
    owner.dynamic_monitor = monitor;
  }
  owner.DrainDynamic();
  if (owner.selected.dynamic.enabled && requested.dynamic.enabled && owner.selected.pacing_mode != requested.pacing_mode) {
    // Unavailability of the strict driver is not a refusal by the Intel
    // route, and its old wait/age samples are not its replacement's either.
    owner.dynamic.Invalidate();
  }
  uint32_t maximum = requested.interpolations + 1;
  if (owner.window != nullptr) {
    const auto actual = owner.window->ReadSettings();
    if (actual.xell_mode_valid) {
      owner.legacy_interval_active = actual.xell_minimum_interval_us != 0;
    }
    const auto limit = (owner.handoff != nullptr ? actual.device_max_interpolations : actual.initialized_max_interpolations);
    if (limit != 0) maximum = limit + 1;
  }
  if (owner.handoff != nullptr) {
    // A managed receiver can rebuild on the same output above the currently
    // allocated count. The next context still has to validate and accept it.
    maximum = (std::max)(maximum, owner.handoff->compatible_interpolations + 1);
  }
  if (owner.options.streamline_session != nullptr) {
    maximum = (std::min)(maximum, owner.options.streamline_session->host.MaximumInterpolations() + 1);
  }
  uint32_t possible = 0;
  for (uint32_t m = dynamic_fg::MIN_MULTIPLIER; m <= (std::min)(maximum, dynamic_fg::MAX_MULTIPLIER); ++m) {
    if (sdk::ResolvePacingAdmission(requested.pacing_mode, m - 1) != sdk::PacingAdmission::UNSUPPORTED) possible |= 1u << m;
  }
  owner.selected_run = owner.dynamic.Select(requested.dynamic, requested.interpolations + 1, possible);
  if (requested.dynamic.enabled && owner.selected_run.multiplier >= dynamic_fg::MIN_MULTIPLIER) {
    requested.interpolations = owner.selected_run.multiplier - 1;
  }
  if (requested.xell_minimum_interval_us != 0) {
    const auto limit = SelectLinkedOutputLimit(requested.dynamic, requested.output_fps, true, owner.OutputLinkEvidence());
    if (limit.linked) {
      requested.xell_minimum_interval_us = 0;
    } else if (owner.linked_limit_active) {
      owner.SetOutputFps(0);
    }
  }
  owner.selected = requested;
  return requested;
}

inline void ObserveBase(ID3D12GraphicsCommandList* commands, ID3D12Resource* color, D3D12_RESOURCE_STATES state,
                        uint64_t epoch, uint64_t sequence, uint64_t version, void* context) noexcept {
  auto& owner = *static_cast<Owner*>(context);
  if (owner.observer != nullptr) {
    const WindowObservationDx12 observation{.commands = commands, .color = color, .color_state = state,
        .backend_sequence = owner.next_sequence, .source_epoch = epoch, .source_sequence = sequence,
        .color_version = version, .generated = false};
    owner.observer(&observation, owner.observer_context);
    ++owner.status.base_callbacks;
  }
}

inline uint32_t AcceptedGroupReservation(const sdk::Receipt& receipt) noexcept {
  const auto possible = (receipt.interpolation_enabled ? (std::max)(1u, receipt.planned_outputs) : 1u);
  const auto sdk_count = receipt.sdk_present.framesPresented;
  // A positively bound history reset cannot interpolate against its old
  // input, and the SDK explicitly reported the one queued seed picture.
  if (receipt.seeded_history && receipt.PresentIdBound() && receipt.present_status_valid
      && receipt.present_status_result == XEFG_SWAPCHAIN_RESULT_SUCCESS && sdk_count == 1
      && receipt.sdk_present.frameGenResult == XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES) return 1;
  if (receipt.physical != nullptr) return possible;
  // A bound SDK status can reduce a queue reservation, but cannot confirm
  // the actual B or any physical interpolation. A late, unsourced or
  // malformed count leaves the original maximum with this accepted source.
  const auto ambiguous = [](xefg_swapchain_result_t result) {
    return result == XEFG_SWAPCHAIN_RESULT_WARNING_FRAMES_ID_MISMATCH
        || result == XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES;
  };
  if (receipt.PresentIdBound() && receipt.present_status_valid && sdk_count > 0 && sdk_count <= possible
      && !ambiguous(receipt.present_status_result.value_or(XEFG_SWAPCHAIN_RESULT_SUCCESS))
      && !ambiguous(receipt.sdk_present.frameGenResult)) {
    return sdk_count;
  }
  return possible;
}

inline fg_limit::Clock::time_point PhysicalEntry(int64_t qpc, fg_limit::Clock::time_point fallback) noexcept {
  if (qpc <= 0) return fallback;
  const auto now = fg_limit::Clock::now();
  const auto elapsed_ns = sdk::sdk_direct::internal::ToNs(sdk::sdk_direct::Qpc() - qpc);
  return elapsed_ns > 0 ? now - std::chrono::nanoseconds(elapsed_ns) : fallback;
}

inline void TranslateReceipt(Owner* owner, const sdk::Receipt& native) {
  owner->receipt.source_epoch = native.source_epoch;
  owner->receipt.source_sequence = native.source_sequence;
  owner->receipt.color_version = native.color_version;
  owner->receipt.first_read_fence = native.first_read_fence;
  owner->receipt.first_read_value = native.first_read_value;
  owner->receipt.first_color_read_submitted = native.color_read_submitted;
  owner->receipt.generation_scheduled = native.GeneratedOutputWasQueued();
  owner->receipt.reset_to_scratch = native.reset_history && native.interpolation_enabled
      && (!native.present_id_result.has_value() || native.PresentIdBound());
  owner->diagnostics.submission = native;
  owner->status.sdk_return_code = static_cast<uint32_t>(native.sdk_result);
  owner->status.enabled = (native.present_status_result.has_value()
      ? native.present_status_valid && native.sdk_present.isFrameGenEnabled != 0 : native.interpolation_enabled);
}

inline WindowResult PrepareResolved(Owner* owner, const sdk::Frame& frame) {
  const bool requested_enabled = frame.enabled;
  sdk::Receipt native;
  const auto result = owner->window->Prepare(frame, &native);
  owner->receipt = {.backend_sequence = owner->next_sequence};
  TranslateReceipt(owner, native);
  owner->pending = SUCCEEDED(native.prepare_result);
  if (native.prepare_result == DXGI_ERROR_WAS_STILL_DRAWING) {
    if (!owner->deferred.has_value()) {
      owner->deferred.emplace(frame);
    }
    owner->receipt.result = WindowResult::WARMING;
    return owner->receipt.result;
  }
  owner->deferred.reset();
  if (FAILED(native.prepare_result)) {
    owner->prepare_failure = native.prepare_result;
    owner->diagnostics.input = InputState::SDK_REJECTED;
    return owner->receipt.result;
  }
  ++owner->status.prepared_sources;
  if (result < 0) {
    owner->diagnostics.input = InputState::SDK_REJECTED;
  } else if (!native.depth_pair_available) {
    owner->diagnostics.input = InputState::DEPTH_PAIR_UNAVAILABLE;
  }
  owner->receipt.result = native.interpolation_enabled ? WindowResult::READY
      : requested_enabled ? WindowResult::WARMING : WindowResult::DISABLED;
  return owner->receipt.result;
}

inline HRESULT CancelPendingLocked(Owner* owner) {
  if (!owner->pending && !owner->deferred.has_value() && !owner->prepare_failure.has_value()
      && !owner->retry_flags.has_value()) return S_OK;
  const auto result = (owner->window != nullptr ? owner->window->CancelPending() : XEFG_SWAPCHAIN_RESULT_SUCCESS);
  owner->pending = false;
  owner->deferred.reset();
  owner->prepare_failure.reset();
  owner->retry_flags.reset();
  if (owner->handoff != nullptr) {
    owner->handoff->retry_base = {};
  }
  ++owner->next_present_id;
  owner->status.sdk_return_code = static_cast<uint32_t>(result);
  owner->status.enabled = false;
  return (result >= 0 ? S_OK : E_FAIL);
}

inline HRESULT CancelPending(void* context) noexcept {
  if (context == nullptr) return E_INVALIDARG;
  auto* owner = static_cast<Owner*>(context);
  std::unique_lock lock(owner->mutex);
  return CancelPendingLocked(owner);
}

// Inspect the unpublished READY owner before Close can release its proxy.
inline RetirementScope ClassifyExternalReadyRetirement(const Owner& owner, HWND window) noexcept {
  auto retained = (owner.handoff != nullptr ? owner.handoff->setup.retained_output : nullptr);
  if (retained == nullptr && owner.window != nullptr) retained = owner.window->RetainPhysicalOutput();
  IDXGISwapChain1* chain = (retained != nullptr ? retained->Chain() : nullptr);
  if (chain == nullptr && owner.window != nullptr) chain = owner.window->SwapChain();
  // A raw SDK proxy may retain a private chain even without a PhysicalOutput.
  // Only a confirmed external identity or an absent chain permits pass-through.
  if (chain == nullptr || (owner.options.external_receiver != nullptr && owner.options.external_receiver(window, chain))) {
    return RetirementScope::SDK_ONLY;
  }
  return RetirementScope::WINDOW;
}

inline bool TryDestroy(void* context, bool background_retry = false) noexcept {
  if (context == nullptr) return true;
  auto* owner = static_cast<Owner*>(context);
  std::unique_lock lock(owner->mutex);
  owner->deferred.reset();
  auto* const handoff = owner->handoff.get();
  const bool has_worker = handoff != nullptr && handoff->worker.joinable();
  const bool retiring_dx11 = has_worker && handoff->setup.managed_dx11_bridge
      && !handoff->ready.load(std::memory_order_acquire);
  // The managed DX11 worker owns the old Window and its fence waits after
  // handoff. Keep the owner registered for retry while that work is pending.
  auto result = XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
  if (!retiring_dx11) {
    if (background_retry && has_worker && handoff->result == XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE) {
      // The proxy's private-data notification runs inside SDK Release. An
      // asynchronous worker must not unload that image while Release unwinds.
      result = XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE;
    } else {
      if (has_worker) handoff->worker.join();
      if (owner->window == nullptr && handoff != nullptr) {
        owner->window = std::move(handoff->replacement);
      }
      result = (owner->window != nullptr ? owner->window->Close() : XEFG_SWAPCHAIN_RESULT_SUCCESS);
    }
  }
  if (result >= 0 && owner->options.streamline_session != nullptr) {
    // A frontend can still own the base wrapper after the SDK has closed.
    // Only references to the physical output count here. Local options
    // also hold the session during an unpublished creation failure.
    if (handoff != nullptr) owner->retiring_streamline_output = std::move(handoff->setup.retained_output);
    owner->window.reset();
    owner->handoff.reset();
    if (owner->retiring_streamline_output.use_count() > 1) {
      result = XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE;
    } else {
      owner->retiring_streamline_output.reset();
      if (FAILED(owner->options.streamline_session->Close())) {
        result = XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
      }
    }
  }
  if (result < 0) {
    owner->diagnostics.retirement_result = result;
    const auto failure = owner->options.retirement_failure;
    auto* callback_context = owner->options.context;
    lock.unlock();
    if (failure != nullptr) {
      failure(context, result, callback_context);
    }
    return false;
  }
  lock.unlock();
  delete owner;
  return true;
}

inline xefg_swapchain_result_t InitializeWindow(sdk::Window* window, const sdk::CreateInfo& setup,
                                               ObserveInitialization observe, void* context,
                                               ID3D12CommandQueue* native_application_queue = nullptr,
                                               bool* foreign_physical_receiver = nullptr) {
  bool refused_external_receiver = false;
  const auto initialize = [&](const sdk::CreateInfo& configuration) {
    sdk::InitializationCapacity capacity;
    const auto result = window->Initialize(configuration, &capacity, native_application_queue);
    refused_external_receiver = capacity.foreign_physical_receiver;
    if (foreign_physical_receiver != nullptr) *foreign_physical_receiver = refused_external_receiver;
    if (observe != nullptr) {
      observe(capacity, result, configuration.retained_output != nullptr, context);
    }
    return result;
  };
  const auto requested = setup.settings.interpolations;
  const bool sdk_pacing = setup.streamline_session == nullptr
      && !sdk::RequestsNexusSoftwarePacing(setup.settings.pacing_mode, requested);
  if (setup.managed_dx11_bridge && sdk_pacing && requested > 1
      && (setup.runtime == nullptr || !setup.runtime->SupportsStagedMultiframe(requested))) {
    if (observe != nullptr && setup.runtime != nullptr) {
      observe({.requested_interpolations = requested, .image_state = setup.runtime->image_state},
          XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED, setup.retained_output != nullptr, context);
    }
    return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
  }
  if (sdk_pacing && (native_application_queue != nullptr || setup.managed_dx11_bridge)
      && setup.runtime != nullptr && setup.runtime->SupportsStagedMultiframe(requested)) {
    auto native = setup;
    native.sdk_native = true;
    // Intel can queue a wait for a future output here. The retained factory
    // must still be able to submit its physical copy on the creation queue
    // while this application queue is waiting for that output.
    if (!setup.managed_dx11_bridge) {
      native.queue = native_application_queue;
    }
    native.maximum_interpolations = requested;
    const auto result = initialize(native);
    if (result >= 0 || refused_external_receiver) return result;
    // Release the unpublished presenter before trying the existing path. A
    // replacement keeps the host's writer and borrows the same physical chain.
    const auto closed = window->Close();
    if (closed < 0) return closed;
    if (setup.managed_dx11_bridge) return result;
  }
  const auto result = initialize(setup);
  if (refused_external_receiver || result != XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT
      || setup.maximum_interpolations != 0 || requested <= 1) return result;
  const auto settings = window->ReadSettings();
  if (settings.interpolation_state != sdk::SettingState::SDK_REJECTED
      || settings.requested.interpolations != requested
      || requested >= settings.initialized_max_interpolations) return result;

  // A context can accept the device-wide maximum at initialization and still
  // reject a smaller mode. Rebuild at that mode before exposing the proxy.
  const auto closed = window->Close();
  if (closed < 0) return closed;
  auto exact = setup;
  exact.maximum_interpolations = requested;
  const auto retry = initialize(exact);
  if (retry >= 0 && window->ReadSettings().applied_interpolations != requested) {
    return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
  }
  return retry;
}

inline bool ActivateHostBaseLocked(Owner& owner, bool pending_retry = false, bool request_changed = false,
                                   bool nonblocking = false) noexcept {
  auto& handoff = *owner.handoff;
  if (!owner.window->TryHandoffTo(handoff.base.Get(), pending_retry ? &handoff.retry_base : nullptr,
                                  request_changed, nonblocking)) return false;
  handoff.base_active = true;
  handoff.native_resize = false;
  handoff.replacement = std::move(owner.window);
  owner.diagnostics.settings = {.requested = owner.diagnostics.settings.requested};
  owner.diagnostics.submission = {};
  owner.diagnostics.delivered_multiplier = 0;
  owner.status.enabled = false;
  return true;
}

inline constexpr uint32_t InitialCompatibilityCapacity(uint32_t requested, bool nvidia_hardware, bool can_handoff) noexcept {
  if (!nvidia_hardware) return 0;
  // A managed 2x start can use the shared 3x/4x profile on the first load,
  // independently of its legacy one-interpolation context.
  return sdk::compatibility::CapacityFor(can_handoff && requested == 1 ? 2u : requested);
}

inline standalone_xefg_output::BridgeCopyOrder* ReceiverBridgeCopyOrder(const Options& options,
                                                                      uint32_t interpolations) noexcept {
  if (options.streamline_session != nullptr) return nullptr;
  if (options.managed_dx11_bridge && (!options.pace_output || interpolations != 1)) return nullptr;
  return options.bridge_copy_order;
}

inline sdk::Settings InitialSettings(const Options& options) noexcept {
  auto initial = options.settings;
  if (options.streamline_session != nullptr) {
    initial.pacing_mode = sdk::PacingMode::STREAMLINE;
    initial.xell_minimum_interval_us = 0;
    // DLSS-G reports its device limit only after the factory has been
    // upgraded. Auto can choose a higher count on the first real source.
    if (initial.dynamic.enabled) initial.interpolations = 1;
  } else if (initial.dynamic.enabled) {
    const auto maximum = std::clamp(initial.dynamic.maximum, dynamic_fg::MIN_MULTIPLIER, dynamic_fg::MAX_MULTIPLIER);
    initial.interpolations = (std::min)(initial.interpolations, maximum - 1);
  }
  return initial;
}

inline WindowResult Create(const CreateWindowDx12* info, const Options& options,
                           void** context, IDXGISwapChain4** output,
                           std::optional<xefg_swapchain_result_t>* initialization = nullptr,
                           bool* retirement_deferred = nullptr,
                           std::shared_ptr<sdk::Runtime> runtime = {}) noexcept {
  if (initialization != nullptr) initialization->reset();
  if (retirement_deferred != nullptr) *retirement_deferred = false;
  if (context == nullptr || output == nullptr) return WindowResult::INVALID_INPUT;
  *context = nullptr;
  *output = nullptr;
  if (info == nullptr || info->abi_version != WINDOW_ABI_VERSION || info->queue == nullptr
      || info->factory == nullptr || info->description == nullptr || info->window == nullptr
      || (runtime == nullptr && options.paths.admit == nullptr)) return WindowResult::INVALID_INPUT;
  std::unique_ptr<Owner> owner;
  const auto retire_failed_create = [&] {
    auto* failed_owner = owner.release();
    if (TryDestroy(failed_owner)) return;
    if (retirement_deferred != nullptr) *retirement_deferred = true;
    // Without a registry callback, the caller owns the failed context and
    // must retry TryDestroy before releasing its runtime reservation.
    if (options.retirement_failure == nullptr) {
      *context = failed_owner;
    }
  };
  try {
    owner = std::make_unique<Owner>();
    owner->options = options;
    owner->diagnostics.tensor_requested = options.tensor_acceleration;
    owner->diagnostics.streamline_requested = options.streamline_presentation;
    owner->display_probe.Bind(info->window);
    owner->SetOutputFps(options.settings.output_fps);
    owner->observer = info->observer;
    owner->observer_context = info->observer_context;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory)))) return WindowResult::INVALID_INPUT;
    const auto initial = InitialSettings(options);
    owner->selected = initial;
    owner->selected_run = {.multiplier = initial.interpolations + 1};
    const auto requested = initial.interpolations;
    if (sdk::ResolvePacingAdmission(initial.pacing_mode, requested) == sdk::PacingAdmission::UNSUPPORTED) {
      return WindowResult::INVALID_INPUT;
    }
    auto* application_queue = info->queue;
    if (options.managed_dx11_bridge && options.native_application_queue != nullptr) {
      application_queue = options.native_application_queue(info->queue);
    }
    const bool valid_bridge = !options.managed_dx11_bridge
        || (application_queue != nullptr && application_queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT);
    const bool can_handoff = valid_bridge && options.select_base != nullptr && options.create_paced_output != nullptr
                             && (info->fullscreen == nullptr || info->fullscreen->Windowed);
    bool nvidia_hardware = false;
    if (runtime == nullptr) {
      if (can_handoff || sdk::compatibility::CapacityFor(requested) != 0) {
        ComPtr<ID3D12Device> device;
        ComPtr<IDXGIFactory4> factory4;
        ComPtr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 description{};
        nvidia_hardware = SUCCEEDED(info->queue->GetDevice(IID_PPV_ARGS(&device)))
            && SUCCEEDED(factory.As(&factory4))
            && SUCCEEDED(factory4->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)))
            && SUCCEEDED(adapter->GetDesc1(&description)) && description.VendorId == 0x10de
            && (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0;
      }
      runtime = sdk::Runtime::Load(options.paths, InitialCompatibilityCapacity(requested, nvidia_hardware, can_handoff));
      if (runtime == nullptr) return WindowResult::FAILED;
    }
    ComPtr<ID3D12CommandQueue> fg_queue;
    const bool software_pacing = sdk::RequestsNexusSoftwarePacing(initial.pacing_mode, requested);
    const bool staged_multiframe = runtime->SupportsStagedMultiframe(requested) || software_pacing;
    if (can_handoff && (options.managed_dx11_bridge
        || ((options.pace_output || nvidia_hardware || software_pacing) && (requested == 1 || staged_multiframe)))) {
      ComPtr<ID3D12Device> device;
      if (SUCCEEDED(application_queue->GetDevice(IID_PPV_ARGS(&device)))) {
        const bool bind_native_output = !options.managed_dx11_bridge && (nvidia_hardware || software_pacing)
            && options.bridge_copy_order == nullptr;
        auto* native_queue = ((options.queue_after_game_render || bind_native_output) && options.native_application_queue != nullptr
            ? options.native_application_queue(info->queue) : nullptr);
        if (native_queue != nullptr && native_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
          native_queue = nullptr;
        }
        if (options.queue_after_game_render && native_queue != nullptr) {
          // On a real D3D12 render queue, Intel's first phase must follow
          // this source's edits before the next source's render work.
          // The actual Streamline Present remains on its own queue.
          fg_queue = native_queue;
        } else {
          const D3D12_COMMAND_QUEUE_DESC description{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
          if (FAILED(device->CreateCommandQueue(&description, IID_PPV_ARGS(&fg_queue)))) fg_queue.Reset();
        }
        if (fg_queue != nullptr) {
          owner->handoff = std::make_unique<Handoff>();
          owner->handoff->reload_compatibility = nvidia_hardware;
          if (runtime->SupportsStagedMultiframe(2)) {
            owner->handoff->compatible_interpolations = (nvidia_hardware ? sdk::compatibility::MAX_INTERPOLATIONS
                                                                        : runtime->compatibility_capacity);
          }
          if (bind_native_output && native_queue != nullptr) {
            owner->handoff->native_application_queue = native_queue;
          }
        }
      }
    }
    if (options.streamline_session != nullptr && owner->handoff == nullptr) return WindowResult::FAILED;
    const auto initial_maximum = (can_handoff && requested == 1
        && (runtime->compatibility_capacity != 0 || (options.managed_dx11_bridge && owner->handoff != nullptr))
        ? 1u : options.maximum_interpolations);
    const auto maximum_interpolations = (owner->handoff != nullptr && staged_multiframe && initial_maximum == 0
        ? requested : initial_maximum);
    sdk::CreateInfo setup{
        .runtime = runtime,
        .queue = (owner->handoff != nullptr ? fg_queue.Get() : info->queue),
        .factory = factory.Get(),
        .window = info->window,
        .description = *info->description,
        .fullscreen = info->fullscreen,
        .color_space = info->color_space,
        .maximum_interpolations = maximum_interpolations,
        .inverted_depth = options.inverted_depth,
        .motion_in_ndc = options.motion_in_ndc,
        .motion_contains_jitter = options.motion_contains_jitter,
        .premultiplied_ui = options.premultiplied_ui,
        .ui_mode = options.ui_mode,
        .observe_base = &ObserveBase,
        .observer_context = owner.get(),
        .settings = initial,
        .quiesce_xell_gpu = options.quiesce_xell_gpu,
        .xell_context = options.context,
        .device_identity = options.device_identity,
        .device_depth_shader = options.device_depth_shader,
        .create_paced_output = (options.pace_output || owner->handoff != nullptr ? options.create_paced_output : nullptr),
        .restrict_output = options.restrict_output,
        .high_priority_display_queue = options.high_priority_display_queue,
        .pace_output = options.pace_output,
        .managed_handoff = owner->handoff != nullptr,
        .application_queue = (owner->handoff != nullptr ? application_queue : nullptr),
        .bridge_copy_order = ReceiverBridgeCopyOrder(options, requested),
        .managed_dx11_bridge = options.managed_dx11_bridge && owner->handoff != nullptr,
        .external_receiver = options.external_receiver,
        .tensor_acceleration = options.tensor_acceleration,
        .native_interface = options.native_interface,
        .streamline_session = options.streamline_session,
    };
    bool foreign_physical_receiver = false;
    auto result = InitializeWindow(owner->window.get(), setup, options.observe_initialization, options.context,
        owner->handoff != nullptr ? owner->handoff->native_application_queue.Get() : nullptr, &foreign_physical_receiver);
    if (!foreign_physical_receiver && setup.streamline_session == nullptr && setup.managed_dx11_bridge && requested > 1
        && (result == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED || result == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT)) {
      auto& handoff = *owner->handoff;
      handoff.RefuseRate(setup.settings, result);
      result = owner->window->Close();
      if (result >= 0) {
        // Nothing is published yet. Try the legacy pair on a retainable
        // output and preserve the failed high request for diagnostics.
        setup.settings.interpolations = 1;
        setup.maximum_interpolations = 1;
        setup.bridge_copy_order = ReceiverBridgeCopyOrder(options, 1);
        result = InitializeWindow(owner->window.get(), setup, options.observe_initialization, options.context,
                                  nullptr, &foreign_physical_receiver);
      }
    }
    if (result >= 0 && owner->handoff != nullptr) {
      auto& handoff = *owner->handoff;
      setup.retained_output = owner->window->RetainPhysicalOutput();
      if (setup.retained_output != nullptr) {
        namespace staged = standalone_xefg_output;
        const auto timing = std::make_shared<staged::Timing>(application_queue, setup.retained_output, false);
        ComPtr<IDXGISwapChain1> base;
        if (staged::SwapChain::Wrap(setup.retained_output->Chain(), factory.Get(), application_queue,
                setup.retained_output->DisplayQueue(), timing.get(), &base) == S_OK) {
          handoff.base = static_cast<staged::SwapChain*>(base.Get());
        }
      }
      const XeFGHandoffDx12 routes{.select_base = options.select_base, .output_control = &OutputControl};
      if (handoff.base != nullptr && options.select_base_with_flags != nullptr) {
        // The original route stays available for an older frontend.
        handoff.base->SetPrivateData(XEFG_SELECT_BASE_WITH_FLAGS_DXGI, sizeof(options.select_base_with_flags),
                                     &options.select_base_with_flags);
      }
      if (handoff.base != nullptr && options.resize_buffers.begin != nullptr && options.resize_buffers.resize != nullptr) {
        handoff.base->SetPrivateData(standalone_xefg_output::RESIZE_BUFFERS_ROUTE_DXGI,
                                     sizeof(options.resize_buffers), &options.resize_buffers);
      }
      if (handoff.base != nullptr && options.output_change.set_color_space != nullptr) {
        handoff.base->SetPrivateData(standalone_xefg_output::OUTPUT_CHANGE_ROUTE_DXGI,
                                     sizeof(options.output_change), &options.output_change);
      }
      if (handoff.base != nullptr && options.managed_dx11_bridge && options.begin_window_change_dx11 != nullptr) {
        handoff.base->SetPrivateData(standalone_xefg_output::BEGIN_WINDOW_CHANGE_DX11_DXGI,
                                     sizeof(options.begin_window_change_dx11), &options.begin_window_change_dx11);
      }
      if (handoff.base != nullptr && options.managed_dx11_bridge && options.begin_explicit_resize_dx11 != nullptr) {
        handoff.base->SetPrivateData(standalone_xefg_output::BEGIN_EXPLICIT_RESIZE_DX11_DXGI,
                                     sizeof(options.begin_explicit_resize_dx11), &options.begin_explicit_resize_dx11);
      }
      if (handoff.base == nullptr || FAILED(handoff.base->SetPrivateData(XEFG_SELECT_BASE_DXGI, sizeof(routes), &routes))
          || (owner->window->UsesNativeOutput() && !owner->window->TakeOutputFrom(nullptr, 0))) {
        setup.retained_output.reset();
        result = owner->window->Close();
        if (result >= 0 && setup.streamline_session != nullptr) result = XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
        if (result >= 0) {
          owner->handoff.reset();
          setup.queue = info->queue;
          setup.managed_handoff = false;
          setup.application_queue = nullptr;
          setup.maximum_interpolations = initial_maximum;
          setup.bridge_copy_order = options.bridge_copy_order;
          setup.managed_dx11_bridge = false;
          if (!options.pace_output) setup.create_paced_output = nullptr;
          result = InitializeWindow(owner->window.get(), setup, options.observe_initialization, options.context,
                                    nullptr, &foreign_physical_receiver);
        }
      } else {
        handoff.factory = factory;
        handoff.fg_queue = fg_queue;
        if (info->fullscreen != nullptr) handoff.fullscreen = *info->fullscreen;
        setup.fullscreen = handoff.fullscreen ? &*handoff.fullscreen : nullptr;
        handoff.setup = std::move(setup);
        const auto selection = owner->window->ReadSettings();
        if (!selection.CanUseManagedReceiver()) {
          // Initialization may report fewer frames after creating the physical
          // chain. Preserve that chain and leave this request refused until it changes.
          owner->diagnostics.settings.requested = selection.requested;
          if (!ActivateHostBaseLocked(*owner)) {
            result = XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
          } else {
            handoff.result = XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
            handoff.ready.store(true, std::memory_order_release);
            owner->diagnostics.settings.interpolation_state = sdk::SettingState::SDK_REJECTED;
            owner->diagnostics.settings.interpolation_result = handoff.result;
          }
        }
      }
    }
    owner->diagnostics.initialization_result = result;
    if (initialization != nullptr) *initialization = result;
    if (result < 0) {
      // The controlled factory rejected the external receiver before it
      // retained a chain or gave a Nexus presenter the HWND.
      if (foreign_physical_receiver) owner->retirement_scope = RetirementScope::SDK_ONLY;
      retire_failed_create();
      return foreign_physical_receiver ? WindowResult::EXTERNAL_PENDING : WindowResult::FAILED;
    }
    owner->diagnostics.streamline_hosted = options.streamline_session != nullptr && owner->handoff != nullptr
        && owner->handoff->setup.retained_output != nullptr
        && owner->handoff->setup.retained_output->Proxy() == options.streamline_session.get();
    if (owner->window != nullptr) {
      owner->diagnostics.settings = owner->window->ReadSettings();
      owner->diagnostics.low_latency_enabled = owner->diagnostics.settings.xell_low_latency_configured;
      const auto& properties = owner->window->Properties();
      owner->status.gpu_memory_bytes = properties.tempBufferHeapSize + properties.tempTextureHeapSize + properties.constantBufferSize;
    }
    // The returned application/frontend reference must precede the owner's
    // remaining proxy reference in destruction order.
    *output = (owner->handoff != nullptr ? static_cast<IDXGISwapChain4*>(owner->handoff->base.Get())
                                         : owner->window->SwapChain());
    (*output)->SetPrivateData(HOST_GUI_READS_END_IN_PREPARE_DXGI,
                              sizeof(HOST_GUI_READS_END_IN_PREPARE_DXGI_VERSION),
                              &HOST_GUI_READS_END_IN_PREPARE_DXGI_VERSION);
    (*output)->AddRef();
    *context = owner.release();
    return WindowResult::READY;
  } catch (...) {
    retire_failed_create();
    return WindowResult::FAILED;
  }
}

inline bool NeedsCompatibilityReload(const sdk::Runtime* runtime, uint32_t count) noexcept {
  // The legacy 2x receiver uses a one-interpolation context even when the
  // window already owns an admitted multiframe image. Keep that admission
  // across the 2x visit so a later high mode can use it again.
  return runtime == nullptr || (sdk::compatibility::CapacityFor(count) != 0 && !runtime->SupportsStagedMultiframe(count));
}

inline void StartReplacementLocked(Owner& owner, const sdk::Settings& requested,
                                   uint32_t maximum_interpolations = 0) noexcept {
  auto* handoff = owner.handoff.get();
  if (handoff->worker.joinable()) return;
  handoff->replacement_phase.store(ReplacementPhase::RETIRING, std::memory_order_relaxed);
  handoff->setup.settings = requested;
  owner.diagnostics.settings.requested = requested;
  owner.diagnostics.settings.interpolation_state = sdk::SettingState::WAITING;
  try {
    handoff->worker = std::thread([handoff, options = &owner.options, maximum_interpolations] {
      try {
        handoff->result = handoff->replacement->Close();
        if (handoff->result >= 0) {
          auto& setup = handoff->setup;
          auto& runtime = setup.runtime;
          const auto count = setup.settings.interpolations;
          const auto capacity = sdk::compatibility::CapacityFor(count);
          if (handoff->reload_compatibility && NeedsCompatibilityReload(runtime.get(), count)) {
            // Close has retired the old SDK and XeLL users. Keep the host's
            // image reservation and run the regular first-load admission again.
            runtime.reset();
            runtime = sdk::Runtime::Load(options->paths, capacity);
          }
          handoff->replacement = std::make_unique<sdk::Window>();
          if (runtime == nullptr) {
            handoff->result = XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
          } else {
            const bool exact_count = sdk::RequestsNexusSoftwarePacing(setup.settings.pacing_mode, count)
                                     || runtime->SupportsStagedMultiframe(count)
                                     || (count == 1 && setup.managed_dx11_bridge)
                                     || (count == 1 && runtime->image_state == sdk::compatibility::State::ENABLED);
            setup.maximum_interpolations = (exact_count ? count : maximum_interpolations);
            setup.bridge_copy_order = ReceiverBridgeCopyOrder(*options, count);
            // Old Close and any runtime reload have already completed. Only
            // this unpublished candidate can use the retained layout now.
            handoff->replacement_phase.store(ReplacementPhase::INITIALIZING, std::memory_order_release);
            handoff->result = InitializeWindow(handoff->replacement.get(), setup,
                                               options->observe_initialization, options->context,
                                               handoff->native_application_queue.Get());
          }
        }
      } catch (...) {
        handoff->result = XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
      }
      {
        std::lock_guard completion(handoff->replacement_completion_mutex);
        handoff->ready.store(true, std::memory_order_release);
        handoff->replacement_phase.store(ReplacementPhase::COMPLETE, std::memory_order_release);
      }
      handoff->replacement_completed.notify_all();
    });
  } catch (...) {
    // B keeps the writer. A subsequent source can retry starting the worker.
  }
}

inline bool SelectBase(void* context, const sdk::Settings& settings, UINT flags = DXGI_PRESENT_DO_NOT_WAIT) noexcept {
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  if (owner.options.read_output_fps == nullptr) {
    owner.SetOutputFps(settings.output_fps);
  }
  if (owner.handoff == nullptr) return false;
  auto& handoff = *owner.handoff;
  const bool nonblocking = owner.options.live_multiplier && (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  if (handoff.waiting_for_resize) return handoff.base_active;
  // An ordinary host retry still lives in the host's current virtual slot.
  // Draining previously admitted work does not settle that request.
  if (handoff.HasBaseRetry() || (handoff.base_active && owner.retry_flags.has_value())) return true;
  // XeSS-FG cannot be enabled on an exclusive swap chain. Keep the current
  // host writer until a mode change or resize proves it is windowed again.
  if (handoff.base_active && !handoff.setup.managed_dx11_bridge && handoff.base != nullptr
      && !handoff.base->OutputMode().Windowed()) return true;
  auto requested = SelectSourceSettings(owner, settings);
  if (owner.options.live_multiplier && owner.options.streamline_session != nullptr) {
    if (owner.window != nullptr) {
      const auto reported = owner.window->ReadStreamlineMultiplier();
      if (reported > 1) handoff.last_live_interpolations = reported - 1;
    }
    const auto rejected = owner.options.streamline_session->TakeRejectedInterpolations();
    if (rejected != 0 && requested.interpolations == rejected) {
      handoff.RefuseRate(requested, XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED);
    }
  }
  if (handoff.refused_cold_request.has_value()) {
    const auto& refused = *handoff.refused_cold_request;
    if (requested.interpolations == refused.interpolations && requested.pacing_mode == refused.pacing_mode) {
      if (requested.dynamic.enabled) owner.dynamic.Refused(owner.selected_run);
      // Reuse the legal fallback until the request or window changes.
      requested.interpolations = handoff.last_live_interpolations.value_or(1);
    } else {
      handoff.ClearRateRefusal();
    }
  }
  if (sdk::ResolvePacingAdmission(requested.pacing_mode, requested.interpolations) == sdk::PacingAdmission::UNSUPPORTED) {
    return handoff.base_active;
  }
  uint32_t maximum_interpolations = 0;
  if (!handoff.base_active) {
    if (owner.deferred.has_value() || owner.prepare_failure.has_value()) return false;
    if (owner.pending) {
      if (!handoff.setup.managed_dx11_bridge || !owner.retry_flags.has_value() || flags != *owner.retry_flags) return false;
      const auto applied = owner.window->ReadSettings().requested;
      if (requested.interpolations == applied.interpolations && requested.pacing_mode == applied.pacing_mode) return false;
      if (!ActivateHostBaseLocked(owner, true, true, nonblocking)) return false;
      handoff.retry_base.interval = owner.retry_interval;
      handoff.retry_base.flags = *owner.retry_flags;
      handoff.transition_read_fence = owner.receipt.first_read_fence;
      owner.receipt.result = WindowResult::WARMING;
      owner.receipt.generation_scheduled = false;
      owner.receipt.reset_to_scratch = false;
      StartReplacementLocked(owner, requested);
      return true;
    }
    owner.diagnostics.settings.requested = requested;
    const auto current = owner.window->ReadSettings();
    const bool changes_route_request = requested.interpolations != current.requested.interpolations
        || requested.pacing_mode != current.requested.pacing_mode;
    const bool may_wait_for_tail = (flags & DXGI_PRESENT_DO_NOT_WAIT) == 0
        && (!handoff.setup.managed_dx11_bridge || !changes_route_request);
    const auto wait_for_tail_at_interpolations = (may_wait_for_tail ? requested.interpolations : 0);
    if (owner.next_present_id != 0 && !owner.window->NeedsBaseHandoff(true, wait_for_tail_at_interpolations)) {
      const auto& runtime = *handoff.setup.runtime;
      const bool native_output = owner.window->UsesNativeOutput();
      const bool changes_compatibility = handoff.reload_compatibility
          && requested.interpolations != current.requested.interpolations
          && NeedsCompatibilityReload(&runtime, requested.interpolations);
      const bool software_pacing = sdk::RequestsNexusSoftwarePacing(requested.pacing_mode, requested.interpolations);
      const bool changes_software_output = changes_route_request && (software_pacing != owner.window->UsesNexusSoftwareOutput());
      const bool unsettled_relay = changes_route_request && handoff.setup.managed_dx11_bridge && native_output
          && owner.window->HasPendingRelayOutput();
      const bool changes_native_output = native_output ? requested.interpolations <= 1
          : changes_route_request && !software_pacing && handoff.setup.streamline_session == nullptr
              && (handoff.native_application_queue != nullptr || handoff.setup.managed_dx11_bridge)
              && runtime.SupportsStagedMultiframe(requested.interpolations);
      const bool changes_receiver = !native_output && requested.interpolations != current.applied_interpolations
          && requested.interpolations <= current.device_max_interpolations
          && (((software_pacing || runtime.SupportsStagedMultiframe(requested.interpolations))
               && requested.interpolations > current.managed_receiver_interpolations)
              || (requested.interpolations == 1 && current.managed_receiver_interpolations != 0));
      // Reuse the current receiver when its staging capacity and image can
      // serve the new group. A change of resource mode needs the host handoff.
      if (changes_compatibility || changes_receiver || changes_native_output || changes_software_output || unsettled_relay) {
        owner.diagnostics.settings = current;
        owner.diagnostics.settings.requested = requested;
        owner.diagnostics.settings.interpolation_state = sdk::SettingState::RECREATE_REQUIRED;
        owner.diagnostics.settings.interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
      } else {
        owner.diagnostics.settings = owner.window->ApplySettings(requested);
        const auto& selection = owner.diagnostics.settings;
        if (selection.interpolation_state == sdk::SettingState::SDK_REJECTED && requested.interpolations > 1) {
          // Rebuild at the count the SDK refused to select between frames.
          maximum_interpolations = requested.interpolations;
        } else if (selection.interpolation_state != sdk::SettingState::RECREATE_REQUIRED) {
          return false;
        }
      }
    }
    if (!ActivateHostBaseLocked(owner, false, false, nonblocking)) return false;
  }
  if (handoff.ready.load(std::memory_order_acquire)) {
    if (handoff.worker.joinable()) handoff.worker.join();
    const bool requested_count_matches = requested.interpolations == handoff.setup.settings.interpolations;
    const bool software_pacing = sdk::RequestsNexusSoftwarePacing(requested.pacing_mode, requested.interpolations);
    const bool same_receiver_request = requested_count_matches
        && software_pacing == sdk::RequestsNexusSoftwarePacing(handoff.setup.settings.pacing_mode, requested.interpolations);
    if (handoff.result >= 0 && same_receiver_request) {
      // Direct policies share a receiver. A software policy change during
      // initialization needs a different receiver before B can yield its writer.
      const auto selection = handoff.replacement->ApplySettings(requested);
      if ((handoff.replacement->UsesNativeOutput() || handoff.replacement->StagedPresenter() != nullptr)
          && software_pacing == handoff.replacement->UsesNexusSoftwareOutput()
          && selection.requested.interpolations == requested.interpolations
          && selection.applied_interpolations == requested.interpolations
          && selection.CanUseManagedReceiver()) {
        auto* const replacement = handoff.replacement.get();
        auto* const output = handoff.base.Get();
        const auto accepted_bases = handoff.base_outputs;
        if (!replacement->TakeOutputFrom(output, accepted_bases)) {
          // A blocking SL Present can keep the base queue continuously occupied
          // after resize. Stop adding B while its last admitted copy drains.
          const bool wait_for_base = handoff.setup.managed_dx11_bridge || handoff.setup.streamline_session != nullptr;
          if (!wait_for_base || (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0 || output == nullptr) return true;
          const auto base = handoff.base;
          lock.unlock();
          const auto drained = base->WaitForHostBaseHandoff(accepted_bases);
          lock.lock();
          if (!drained || !handoff.base_active || !handoff.ready.load(std::memory_order_acquire)
              || handoff.base != base || handoff.base_outputs != accepted_bases || handoff.replacement.get() != replacement) {
            return handoff.base_active;
          }
          if (!replacement->TakeOutputFrom(base.Get(), accepted_bases)) return true;
        }
        owner.window = std::move(handoff.replacement);
        owner.reflex_input = {};
        owner.reflex_ids = {};
        owner.diagnostics.settings = selection;
        owner.next_present_id = 1;
        handoff.base_active = false;
        handoff.transition_read_fence.Reset();
        handoff.ready.store(false, std::memory_order_relaxed);
        return false;
      }
      // A successfully initialized proxy may still have a different SDK selection
      // from the fixed receiver. Remember the refusal while the host owns B.
      handoff.result = XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    }
    if (handoff.result < 0) {
      owner.diagnostics.retirement_result = handoff.result;
      owner.diagnostics.settings.interpolation_state = sdk::SettingState::SDK_REJECTED;
      owner.diagnostics.settings.interpolation_result = handoff.result;
      const bool same_request = requested_count_matches
          && requested.pacing_mode == handoff.setup.settings.pacing_mode
          && requested.xell_minimum_interval_us == handoff.setup.settings.xell_minimum_interval_us;
      if (handoff.result == XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE) {
        if (!handoff.replacement->ProxyRetired()) return true;
      } else if (same_request && handoff.result != XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS) {
        if (owner.options.live_multiplier && handoff.last_live_interpolations
            && requested.interpolations != *handoff.last_live_interpolations) {
          handoff.RefuseRate(requested, handoff.result);
          requested.interpolations = *handoff.last_live_interpolations;
          handoff.ready.store(false, std::memory_order_relaxed);
          StartReplacementLocked(owner, requested);
          return true;
        }
        if (requested.dynamic.enabled && (handoff.result == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED
            || handoff.result == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT)) owner.dynamic.Refused(owner.selected_run);
        return true;
      }
    }
    handoff.ready.store(false, std::memory_order_relaxed);
  }
  StartReplacementLocked(owner, requested, maximum_interpolations);
  return true;
}

inline sdk::Frame BuildGuidedFrame(const WindowFrameDx12* frame, const FrameInputs& inputs,
                                   ApplicationFrameIdentityDxgi application, uint32_t present_id,
                                   const WindowStatusDx12& previous, bool configuration_matches) {
  sdk::Frame native{.base = inputs.complete_base, .motion = inputs.motion, .depth = inputs.depth,
      .hudless = inputs.hudless, .ui = inputs.ui, .producer_fence = frame->producer_fence,
      .producer_value = frame->producer_value, .source_epoch = frame->source_epoch, .source_sequence = frame->source_sequence,
      .color_version = frame->color_version, .application = application, .present_id = present_id,
      .camera_valid = inputs.camera.available, .camera_domain = inputs.camera.domain,
      .enabled = frame->enabled && inputs.complete_base_known && configuration_matches,
      .device_depth = {.scale = inputs.depth_map.scale, .bias = inputs.depth_map.bias},
      .nr_edited = frame->nr_edited, .do_not_wait = frame->do_not_wait,
      .guides_fence = inputs.guides_fence, .guides_value = inputs.guides_value,
      .shared_depth_policy = inputs.shared_depth_policy,
      .relative_depth_device_scale = inputs.relative_depth_device_scale,
      .early_guides = inputs.early_guides};
#if defined(NR_NEXUS_DEV_CONTROL)
  native.estimate_reference_sequence = inputs.estimate_reference_sequence;
#endif
  std::copy(std::begin(inputs.camera.view), std::end(inputs.camera.view), native.constants.viewMatrix);
  std::copy(std::begin(inputs.camera.projection), std::end(inputs.camera.projection), native.constants.projectionMatrix);
  const auto jitter = inputs.camera.jitter_pixels.value_or(std::array{frame->jitter_x, frame->jitter_y});
  native.constants.jitterOffsetX = jitter[0];
  native.constants.jitterOffsetY = jitter[1];
  native.constants.motionVectorScaleX = (inputs.motion_scale_x > 0.f ? inputs.motion_scale_x : frame->motion_scale_x);
  native.constants.motionVectorScaleY = (inputs.motion_scale_y > 0.f ? inputs.motion_scale_y : frame->motion_scale_y);
  if (std::isfinite(frame->frame_time_ms) && frame->frame_time_ms > 0.f) {
    native.constants.frameRenderTime = frame->frame_time_ms;
  }
  const bool reference_mismatch = inputs.estimate_reference_sequence != 0
      && (previous.last_source_epoch != frame->source_epoch
          || previous.last_source_sequence != inputs.estimate_reference_sequence);
  native.constants.resetHistory = (frame->discontinuity || inputs.camera.reset_history || reference_mismatch ? 1u : 0u);
  return native;
}

inline WindowResult Prepare(void* context, const WindowFrameDx12* frame, WindowReceiptDx12* receipt,
                            bool* replaced_pending = nullptr, ApplicationFrameIdentityDxgi application = {},
                            bool* bind_reflex = nullptr) noexcept {
  if (bind_reflex != nullptr) *bind_reflex = false;
  if (replaced_pending != nullptr) {
    *replaced_pending = false;
  }
  if (context == nullptr || frame == nullptr || receipt == nullptr) return WindowResult::INVALID_INPUT;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  if (owner.handoff != nullptr && owner.handoff->base_active) {
    if (owner.handoff->HasBaseRetry() || owner.retry_flags.has_value()) {
      *receipt = owner.receipt;
      return WindowResult::REPEATED;
    }
    owner.SetSource(*frame);
    owner.receipt = {.result = WindowResult::DISABLED, .backend_sequence = owner.next_sequence,
                     .source_epoch = frame->source_epoch, .source_sequence = frame->source_sequence,
                     .color_version = frame->color_version};
    *receipt = owner.receipt;
    return receipt->result;
  }
  if (owner.pending || owner.deferred.has_value() || owner.prepare_failure.has_value()) {
    if (owner.receipt.source_epoch == frame->source_epoch && owner.receipt.source_sequence == frame->source_sequence
        && owner.receipt.color_version == frame->color_version) {
      *receipt = owner.receipt;
      return WindowResult::REPEATED;
    }
    if (FAILED(CancelPendingLocked(&owner))) {
      *receipt = {};
      owner.prepare_failure = E_FAIL;
      return WindowResult::FAILED;
    }
    if (replaced_pending != nullptr) {
      *replaced_pending = true;
    }
  }
  if (owner.next_present_id == 0) {
    *receipt = {};
    return WindowResult::FAILED;
  }
  owner.SetSource(*frame);
  try {
    FrameInputs inputs;
    inputs.motion.texture = frame->motion;
    inputs.depth.texture = frame->depth;
    inputs.ui.texture = frame->ui;
    inputs.complete_base = {.texture = (frame->complete_base != nullptr ? frame->complete_base
                                        : frame->ui == nullptr ? frame->final_color : nullptr),
                            .state = frame->color_state};
    inputs.complete_base_known = inputs.complete_base.texture != nullptr;
    if (owner.options.resolve != nullptr) {
      auto* resolve_context = owner.options.resolve_context ? owner.options.resolve_context : owner.options.context;
      owner.options.resolve(frame, owner.window->SwapChain(), &inputs, resolve_context);
    }
    if (frame->nr_edited && inputs.nr_workload != 0) {
      owner.source_attempt.nr_workload = inputs.nr_workload;
      owner.source_attempt.nr_pending = false;
    }
    owner.diagnostics.camera_read = inputs.camera_read;
    ComPtr<ID3D12Resource> proxy_buffer;
    if (!inputs.complete_base_known || inputs.complete_base.texture == nullptr) {
      if (FAILED(owner.window->SwapChain()->GetBuffer(owner.window->SwapChain()->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&proxy_buffer)))) {
        *receipt = {};
        owner.prepare_failure = DXGI_ERROR_INVALID_CALL;
        return WindowResult::FAILED;
      }
      // The frontend has already queued its complete B into this buffer.
      // An unproven scene/UI decomposition cannot replace it.
      inputs.complete_base = {.texture = proxy_buffer.Get(), .state = D3D12_RESOURCE_STATE_PRESENT};
    }
    const bool configuration_matches = frame->inverted_depth == owner.options.inverted_depth
        && (inputs.ui.texture == nullptr || frame->premultiplied_ui == owner.options.premultiplied_ui);
    owner.diagnostics.input = !frame->enabled ? InputState::BASE_ONLY
        : !inputs.complete_base_known ? InputState::BASE_UNAVAILABLE
        : !configuration_matches ? InputState::INITIALIZATION_MISMATCH
        : !inputs.camera.available ? InputState::CAMERA_UNAVAILABLE
        : inputs.motion.texture == nullptr || inputs.depth.texture == nullptr ? InputState::GUIDES_UNAVAILABLE
        : InputState::TAGGED;
    const bool have_reflex_input = frame->enabled && inputs.reflex_input && inputs.camera.available
        && inputs.complete_base_known && configuration_matches;
    if (have_reflex_input && inputs.reflex_input != owner.reflex_input) owner.reflex_ids = {};
    const auto reflex_token = (have_reflex_input ? std::optional(inputs.reflex_token) : std::nullopt);
    owner.next_present_id = owner.reflex_ids.Present(reflex_token, owner.next_present_id);
    if (owner.next_present_id == 0) {
      *receipt = {};
      return WindowResult::FAILED;
    }
    auto native = BuildGuidedFrame(frame, inputs, application, owner.next_present_id, owner.status, configuration_matches);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGCameraDecision", TraceLoggingLevel(5),
          TraceLoggingUInt64(frame->source_epoch, "Epoch"), TraceLoggingUInt64(frame->source_sequence, "Sequence"),
          TraceLoggingUInt64(frame->color_version, "ColorVersion"), TraceLoggingUInt32(native.present_id, "PresentId"),
          TraceLoggingUInt32(static_cast<uint32_t>(owner.diagnostics.input), "InputState"),
          TraceLoggingUInt32(static_cast<uint32_t>(inputs.camera_read.stage), "ReadStage"),
          TraceLoggingUInt32(static_cast<uint32_t>(inputs.camera_read.fit_code), "FitCode"),
          TraceLoggingBool(native.camera_valid, "CameraValid"),
          TraceLoggingUInt32(static_cast<uint32_t>(native.camera_domain), "CameraDomain"));
    }
#endif
    PrepareResolved(&owner, native);
    if (bind_reflex != nullptr && have_reflex_input && owner.receipt.result == WindowResult::READY) {
      owner.reflex_ids.Confirm(inputs.reflex_token, native.present_id);
      if (inputs.reflex_input != owner.reflex_input) {
        owner.reflex_input = inputs.reflex_input;
        *bind_reflex = true;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (have_reflex_input && xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "NativeFgReflexPresent", TraceLoggingLevel(5),
          TraceLoggingUInt32(inputs.reflex_token, "FrameToken"), TraceLoggingUInt32(native.present_id, "PresentId"),
          TraceLoggingUInt64(native.source_sequence, "Sequence"),
          TraceLoggingUInt32(static_cast<uint32_t>(owner.receipt.result), "Result"));
    }
#endif
    *receipt = owner.receipt;
    return owner.receipt.result;
  } catch (...) {
    *receipt = {};
    owner.prepare_failure = E_FAIL;
    return WindowResult::FAILED;
  }
}

inline HRESULT Present(void* context, UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
  if (context == nullptr) return E_INVALIDARG;
  auto& owner = *static_cast<Owner*>(context);
  const auto read_output_fps = owner.options.read_output_fps;
  const bool test = (flags & DXGI_PRESENT_TEST) != 0;
  const auto live_limit = (!test ? owner.ReadLiveOutputLimit() : dynamic_fg::OutputLimitChoice{});
  std::unique_lock lock(owner.mutex);
  try {
    if (!test && read_output_fps != nullptr) {
      owner.SetLiveOutputFps(live_limit);
    }
    const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
    bool limit_waited = false;
    const auto wait_for_turn = [&] {
      for (;;) {
        // The preceding accepted group owns this reservation even while its tail is unknown.
        const auto due = owner.output_limit_clock.Deadline(owner.output_fps, owner.OutputBudgetFrames());
        const auto now = fg_limit::Clock::now();
        if (due <= now) return true;
        if (nonblocking) return false;
        limit_waited = true;
        const auto wait_start = fg_limit::Clock::now();
        const auto revision = owner.output_limit_revision;
        const auto recheck = (read_output_fps == nullptr ? due : (std::min)(due, now + std::chrono::milliseconds(16)));
        owner.output_limit_wake.Until(lock, recheck);
        owner.source_attempt.wait_ms += std::chrono::duration<double, std::milli>(fg_limit::Clock::now() - wait_start).count();
        if (read_output_fps != nullptr && revision == owner.output_limit_revision) {
          lock.unlock();
          const auto limit = owner.ReadLiveOutputLimit();
          lock.lock();
          if (revision == owner.output_limit_revision) {
            owner.SetLiveOutputFps(limit);
          }
        }
        if (revision != owner.output_limit_revision) {
          limit_waited = false;
        }
      }
    };
    const auto report_limit_busy = [&] {
      // The frontend keeps its closed B. Only a real attempted Present may
      // create an SDK/relay retry ticket or advance the source identity.
      owner.status.last_present_result = DXGI_ERROR_WAS_STILL_DRAWING;
      if (receipt != nullptr) {
        *receipt = owner.receipt;
      }
      return DXGI_ERROR_WAS_STILL_DRAWING;
    };
    const auto account_accepted = [&](uint32_t frames, fg_limit::Clock::time_point entered,
                                       std::shared_ptr<sdk::PhysicalGroup> physical = {}) {
      const auto cap = owner.output_fps;
      if (cap == 0) return;
      // Include time spent entering and returning from the real SDK call.
      owner.output_limit_clock.Accepted(cap, frames, entered, limit_waited);
      owner.last_group_frames = frames;
      owner.last_group_physical = std::move(physical);
      owner.diagnostics.output_limit = OutputLimitStatus{.target_fps = cap, .owner = PacingOwner::NEXUS,
          .software_waits = owner.output_limit_clock.Waits()};
    };
    const auto present_host_base = [&] {
      auto& handoff = *owner.handoff;
      if (test) return handoff.base->Present(sync, flags);
      const bool retrying = handoff.HasBaseRetry();
      const bool different_retry = (retrying
          ? sync != handoff.retry_base.interval || flags != handoff.retry_base.flags
          : owner.retry_flags.has_value() && (sync != owner.retry_interval || flags != *owner.retry_flags));
      if (different_retry) {
        CancelPendingLocked(&owner);
        owner.receipt = {};
        if (receipt != nullptr) *receipt = {};
        return DXGI_ERROR_INVALID_CALL;
      }
      HRESULT result;
      const bool accepted_retry = retrying && handoff.retry_base.PhysicallyAccepted();
      if (!accepted_retry && !wait_for_turn()) return report_limit_busy();
      auto entered = (owner.output_fps == 0 ? fg_limit::Clock::time_point{} : fg_limit::Clock::now());
      auto physical = (retrying ? handoff.retry_base.physical : owner.host_receipt);
      if (!retrying && physical == nullptr && (owner.options.live_multiplier || owner.source_attempt.run.intent != 0)
          && owner.source_attempt.sequence != 0) {
        try {
          physical = std::make_shared<sdk::PhysicalGroup>(owner.source_attempt.epoch, owner.source_attempt.sequence,
              owner.receipt.color_version, owner.next_present_id, owner.source_attempt.run.multiplier);
          owner.host_receipt = physical;
        } catch (const std::bad_alloc&) {
          // Continue the existing physical B path without this observation.
        }
      }
      if (accepted_retry && physical != nullptr && owner.output_fps != 0) {
        entered = PhysicalEntry(physical->Read().phases[0].entered, entered);
      }
      if (retrying) {
        // The SDK can return WAS_STILL_DRAWING after a synchronous relay
        // already got S_OK for this B. This retry only owes the app receipt.
        result = (accepted_retry ? S_OK : handoff.base->PresentRetainedBase(handoff.retry_base));
      } else {
        result = handoff.base->PresentHostBase(sync, flags, physical);
      }
      if (result == S_OK) {
        if (!accepted_retry) ++handoff.base_outputs;  // An already presented B only owes the app receipt.
        ++owner.status.accepted_app_presents;
        owner.status.backend_sequence = owner.next_sequence++;
        owner.status.last_source_epoch = owner.receipt.source_epoch;
        owner.status.last_source_sequence = owner.receipt.source_sequence;
      }
      owner.status.last_present_result = result;
      if (receipt != nullptr) *receipt = owner.receipt;
      if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
        if (handoff.setup.managed_dx11_bridge && !retrying) {
          owner.retry_flags = flags;
          owner.retry_interval = sync;
        }
      } else {
        owner.retry_flags.reset();
        if (retrying) {
          handoff.retry_base = {};
          owner.pending = false;
          ++owner.next_present_id;
        }
        owner.receipt = {};
      }
      if (result == S_OK) {
        owner.AcceptSource(physical);
        account_accepted(1, entered, std::move(physical));
      }
      return result;
    };
    if (owner.handoff != nullptr && owner.handoff->base_active) {
      return present_host_base();
    }
    const auto take_pending_base = [&] {
      if (owner.handoff == nullptr || !ActivateHostBaseLocked(owner, true, false,
          owner.options.live_multiplier && (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0)) return false;
      auto& handoff = *owner.handoff;
      handoff.retry_base.interval = sync;
      handoff.retry_base.flags = flags;
      handoff.transition_read_fence = owner.receipt.first_read_fence;
      owner.receipt.result = WindowResult::WARMING;
      owner.receipt.generation_scheduled = false;
      owner.receipt.reset_to_scratch = false;
      StartReplacementLocked(owner, handoff.replacement->ReadSettings().requested);
      return true;
    };
    if (test) return owner.window->Present(sync, flags, nullptr, nullptr);
    if (owner.retry_flags.has_value() && (sync != owner.retry_interval || flags != *owner.retry_flags)) {
      const auto cancel = CancelPendingLocked(&owner);
      if (receipt != nullptr) *receipt = {};
      return (FAILED(cancel) ? cancel : DXGI_ERROR_INVALID_CALL);
    }
    if (owner.next_present_id == 0) return DXGI_ERROR_INVALID_CALL;
    if (!owner.prepare_failure.has_value() && !wait_for_turn()) return report_limit_busy();
    if (owner.deferred.has_value()) {
      PrepareResolved(&owner, owner.deferred->frame);
    } else if (!owner.pending && !owner.prepare_failure.has_value()) {
      ComPtr<ID3D12Resource> base;
      auto* chain = owner.window->SwapChain();
      if (chain == nullptr) return DXGI_ERROR_INVALID_CALL;
      const auto get = chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&base));
      if (FAILED(get)) return get;
      owner.diagnostics.input = InputState::BASE_ONLY;
      owner.diagnostics.camera_read = {};
      PrepareResolved(&owner, {.base = {.texture = base.Get(), .state = D3D12_RESOURCE_STATE_PRESENT},
          .present_id = owner.next_present_id, .enabled = false, .do_not_wait = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0});
    }
    HRESULT result = DXGI_ERROR_WAS_STILL_DRAWING;
    if (owner.prepare_failure.has_value()) {
      result = *owner.prepare_failure;
      owner.prepare_failure.reset();
    } else if (owner.pending) {
      if (take_pending_base()) return present_host_base();
      sdk::Receipt native;
      const auto entered = (owner.output_fps == 0 ? fg_limit::Clock::time_point{} : fg_limit::Clock::now());
      result = owner.window->Present(sync, flags, nullptr, &native);
      TranslateReceipt(&owner, native);
      if (native.recoverable_output_failure && take_pending_base()) return present_host_base();
      if (result == S_OK) {
        ++owner.status.accepted_app_presents;
        owner.status.backend_sequence = owner.next_sequence++;
        owner.status.last_source_epoch = native.source_epoch;
        owner.status.last_source_sequence = native.source_sequence;
        if (owner.receipt.reset_to_scratch) {
          ++owner.status.reset_dispatches;
        }
        if (native.present_status_valid) {
          owner.diagnostics.sdk_frames_queued += native.sdk_present.framesPresented;
        }
        if (owner.receipt.generation_scheduled) {
          owner.status.generated_dispatches += native.sdk_present.framesPresented - 1;
        }
        owner.AcceptSource(native.physical, native.sdk_result < 0,
            native.planned_outputs == owner.source_attempt.run.multiplier && native.PresentIdBound()
                && native.interpolation_enabled && native.resources_tagged && !native.reset_history);
        account_accepted(AcceptedGroupReservation(native), entered, native.physical);
      }
    }
    owner.status.last_present_result = result;
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
      owner.retry_flags = flags;
      owner.retry_interval = sync;
    } else {
      owner.pending = false;
      owner.retry_flags.reset();
      // Zero marks exhaustion. A replacement context is required before
      // reusing any Intel ID from this context.
      ++owner.next_present_id;
    }
    if (result == S_OK && owner.handoff != nullptr
        && (!owner.window->UsesNativeOutput() || owner.handoff->setup.managed_dx11_bridge)
        && owner.window->NeedsBaseHandoff()) {
      const auto requested = owner.diagnostics.settings.requested;
      // The returning receipt can still be read after the old Window closes.
      owner.handoff->transition_read_fence = owner.receipt.first_read_fence;
      if (ActivateHostBaseLocked(owner, false, false,
          owner.options.live_multiplier && (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0)) {
        owner.receipt.result = WindowResult::WARMING;
        StartReplacementLocked(owner, requested);
      }
    }
    if (receipt != nullptr) *receipt = owner.receipt;
    return result;
  } catch (...) {
    return E_FAIL;
  }
}

inline void Disable(void* context) noexcept {
  if (context == nullptr) return;
  auto& owner = *static_cast<Owner*>(context);
  const auto live_limit = owner.ReadLiveOutputLimit();
  std::unique_lock lock(owner.mutex);
  owner.SetLiveOutputFps(live_limit);
  if (FAILED(CancelPendingLocked(&owner))) return;
  owner.ResetDynamic();
  if (owner.window == nullptr) {
    owner.receipt = {};
    return;
  }
  const auto result = owner.window->Disable();
  owner.status.sdk_return_code = static_cast<uint32_t>(result);
  owner.status.enabled = false;
}
inline void ObservePresent(void* context, HRESULT result) noexcept {
  if (context == nullptr) return;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  owner.status.last_present_result = result;
}
inline HRESULT BeginResizeChecked(void* context, bool preserve_native = false,
                                  bool explicit_dx11_resize = false) noexcept {
  if (context == nullptr) return E_INVALIDARG;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  HRESULT failure = S_OK;
  xefg_swapchain_result_t result;
  bool preserve_retry = false;
  const auto report = [&](const char* step, HRESULT status) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (explicit_dx11_resize && owner.handoff != nullptr && xefg_stage_timing::Enabled()) {
      const auto& handoff = *owner.handoff;
      TraceLoggingWrite(xefg_stage_timing::Provider(), "Dx11XeFGResizeBegin", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(context), "Owner"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(handoff.setup.window), "Window"),
          TraceLoggingUInt32(static_cast<uint32_t>(handoff.replacement_phase.load(std::memory_order_acquire)), "ReplacementPhase"),
          TraceLoggingBool(handoff.base_active, "HostBase"), TraceLoggingString(step, "Step"),
          TraceLoggingInt32(status, "Result"));
    }
#else
    (void)step;
#endif
    return status;
  };
  if (owner.handoff != nullptr) {
    auto& handoff = *owner.handoff;
    if (handoff.setup.managed_dx11_bridge && handoff.worker.joinable()
        && !handoff.ready.load(std::memory_order_acquire)) {
      const auto busy = [&](const char* step) {
        owner.diagnostics.resize_begin_result = XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
        return report(step, DXGI_ERROR_WAS_STILL_DRAWING);
      };
      auto* const base = handoff.base.Get();
      const auto& output = handoff.setup.retained_output;
      if (!explicit_dx11_resize || !preserve_native || !handoff.base_active || owner.window != nullptr
          || base == nullptr || output == nullptr || !output->CanPresent(base) || handoff.waiting_for_resize
          || handoff.worker.get_id() == std::this_thread::get_id()
          || (handoff.HasBaseRetry() && !handoff.retry_base.PhysicallyAccepted())
          || handoff.replacement_phase.load(std::memory_order_acquire) != ReplacementPhase::INITIALIZING) {
        return busy("replacement-busy");
      }

      // The candidate owns its factory and proxy during initialization. Give
      // setup a short window to finish without holding the owner lock. The
      // host can finish any B it already admitted while we wait.
      constexpr auto initialization_budget = std::chrono::milliseconds(250);
      const auto deadline = std::chrono::steady_clock::now() + initialization_budget;
      handoff.waiting_for_resize = true;
      report("replacement-wait", S_OK);
      lock.unlock();
      bool completed = false;
      {
        std::unique_lock completion(handoff.replacement_completion_mutex);
        completed = handoff.replacement_completed.wait_until(completion, deadline, [&] {
          return handoff.replacement_phase.load(std::memory_order_acquire) == ReplacementPhase::COMPLETE;
        });
      }
      lock.lock();
      handoff.waiting_for_resize = false;
      if (!completed) return busy("replacement-timeout");
      if (!handoff.ready.load(std::memory_order_acquire) || !handoff.base_active || owner.window != nullptr
          || handoff.base.Get() != base || !output->CanPresent(base) || !base->CanResizeHostBaseNow()) {
        return busy("replacement-output-changed");
      }
    }
    // The checked DXGI route can leave the live layout and writer in place.
    if (preserve_native && owner.window != nullptr && owner.window->HasPendingRelayOutput()) {
      owner.diagnostics.resize_begin_result = XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
      return report("relay-base-outstanding", DXGI_ERROR_WAS_STILL_DRAWING);
    }
    const bool native_resize = preserve_native && owner.window != nullptr && owner.window->CanResizeNativeInPlace();
    if (native_resize) {
      result = owner.window->BeginResize(&failure);
      if (failure == DXGI_ERROR_WAS_STILL_DRAWING) {
        if (result == XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS) {
          owner.diagnostics.resize_begin_result = result;
          return report("native-prepare-busy", failure);
        }
        failure = E_FAIL;
      }
    } else {
      std::shared_ptr<std::atomic_bool> accepted_retry;
      if (preserve_native && handoff.setup.managed_dx11_bridge && owner.pending && owner.retry_flags.has_value()) {
        if (handoff.retry_base.PhysicallyAccepted()) {
          accepted_retry = handoff.retry_base.physical_acceptance;
        } else if (owner.window != nullptr) {
          accepted_retry = owner.window->RetainAcceptedRelayRetry();
        }
      }
      preserve_retry = accepted_retry != nullptr;
      handoff.retry_base = {};
      if (preserve_retry) {
        // Only the app acknowledgement survives. Resize may release the old
        // SDK, slots and images, so no retry retains an old backbuffer.
        handoff.retry_base = {.source_sequence = owner.receipt.source_sequence,
                              .physical_acceptance = std::move(accepted_retry),
                              .interval = owner.retry_interval, .flags = *owner.retry_flags,
                              .color_version = owner.receipt.color_version};
        handoff.transition_read_fence = owner.receipt.first_read_fence;
      }
      if (handoff.worker.joinable()) handoff.worker.join();
      if (owner.window != nullptr) handoff.replacement = std::move(owner.window);
      result = handoff.replacement->Close();
      handoff.ready.store(false, std::memory_order_relaxed);
      handoff.base_active = true;
      owner.diagnostics.settings = {.requested = owner.diagnostics.settings.requested};
      owner.diagnostics.submission = {};
      if (result >= 0) {
        auto& output = *handoff.setup.retained_output;
        if (!output.CanPresent(handoff.base.Get()) && !output.ChangeWriter(nullptr, handoff.base.Get())) {
          result = XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
        }
      }
      if (result < 0) {
        failure = E_FAIL;
        if (preserve_retry && (result == XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS
                               || result == XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE)) {
          failure = DXGI_ERROR_WAS_STILL_DRAWING;
        } else if (preserve_retry) {
          handoff.retry_base = {};
          preserve_retry = false;
        }
      }
    }
    handoff.native_resize = native_resize;
    handoff.resize_preserves_retry = preserve_retry && SUCCEEDED(failure);
  } else {
    result = owner.window->BeginResize(&failure);
  }
  owner.diagnostics.resize_begin_result = result;
  if (result >= 0 && SUCCEEDED(failure)) {
    owner.ResetOutputLimit();
    owner.ResetDynamic();
  }
  owner.status.sdk_return_code = static_cast<uint32_t>(result);
  owner.status.enabled = false;
  if (!preserve_retry) {
    if (owner.pending || owner.deferred.has_value() || owner.prepare_failure.has_value()) {
      ++owner.next_present_id;
    }
    owner.pending = false;
    owner.deferred.reset();
    owner.prepare_failure.reset();
    owner.retry_flags.reset();
  }
  return report("begin-complete", preserve_retry && SUCCEEDED(failure) ? standalone_xefg_output::RESIZE_PRESERVES_RETRY : failure);
}
inline HRESULT ResizeBuffers(void* context, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) noexcept {
  if (context == nullptr) return E_INVALIDARG;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  if (owner.handoff == nullptr) return E_NOINTERFACE;
  auto& handoff = *owner.handoff;
  if (handoff.native_resize) return owner.window->ResizeNativeBuffers(handoff.base.Get(), count, width, height, format, flags);
  const auto result = handoff.base->ResizeBuffers(count, width, height, format, flags);
  if (SUCCEEDED(result) && handoff.resize_preserves_retry) {
    CancelPendingLocked(&owner);
    owner.receipt = {};
    handoff.resize_preserves_retry = false;
  }
  return result;
}
inline HRESULT SetColorSpace(void* context, DXGI_COLOR_SPACE_TYPE space) noexcept {
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  if (owner.window != nullptr && owner.window->UsesNativeOutput()) return owner.window->SetNativeColorSpace(space);
  if (owner.handoff->resize_preserves_retry) {
    // A color change uses the same begin route, but ends the app attempt.
    CancelPendingLocked(&owner);
    owner.receipt = {};
    owner.handoff->resize_preserves_retry = false;
  }
  return owner.handoff->base->SetColorSpace1(space);
}
inline void BeginResize(void* context) noexcept {
  BeginResizeChecked(context);
}
inline WindowResult EndResize(void* context, DXGI_COLOR_SPACE_TYPE color_space) noexcept {
  if (context == nullptr) return WindowResult::INVALID_INPUT;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  if (owner.handoff != nullptr && owner.handoff->base_active) {
    owner.handoff->resize_preserves_retry = false;
    auto& setup = owner.handoff->setup;
    if (!owner.handoff->RefreshOutput()) return WindowResult::FAILED;
    if (FAILED(owner.handoff->base->SetColorSpace1(color_space))) return WindowResult::FAILED;
    owner.handoff->ClearRateRefusal();
    setup.color_space = color_space;
    return WindowResult::READY;
  }
  const bool native_resize = owner.handoff != nullptr && owner.handoff->native_resize;
  if (native_resize) {
    auto& handoff = *owner.handoff;
    if (!handoff.RefreshOutput(owner.window.get())) return WindowResult::FAILED;
  }
  bool base_ready = false;
  const auto result = owner.window->EndResize(color_space, base_ready);
  owner.diagnostics.resize_end_result = result;
  owner.status.sdk_return_code = static_cast<uint32_t>(result);
  if (!base_ready) return WindowResult::FAILED;
  if (native_resize) {
    auto& handoff = *owner.handoff;
    handoff.setup.color_space = color_space;
    if (result < 0 && !ActivateHostBaseLocked(owner)) return WindowResult::WARMING;
    handoff.native_resize = false;
    return WindowResult::READY;
  }
  return result >= 0 ? WindowResult::READY : WindowResult::WARMING;
}
inline void Query(void* context, WindowStatusDx12* status) noexcept {
  if (context == nullptr || status == nullptr) return;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  *status = owner.status;
  auto* chain = (owner.handoff != nullptr ? owner.handoff->setup.retained_output->Chain() : owner.window->SwapChain());
  status->display_statistics_valid = chain != nullptr && SUCCEEDED(chain->GetFrameStatistics(&status->display_statistics));
  if (status->display_statistics_valid && owner.selected_run.intent != 0) {
    const auto& stats = status->display_statistics;
    owner.return_clock.ObserveScan(stats.SyncRefreshCount, stats.SyncQPCTime.QuadPart);
  }
}
inline sdk::SettingsStatus ApplySettings(void* context, const sdk::Settings& settings) noexcept {
  if (context == nullptr) return {};
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  if (owner.options.read_output_fps == nullptr) {
    owner.SetOutputFps(settings.output_fps);
  }
  if (owner.handoff != nullptr) return owner.diagnostics.settings;
  return owner.window->ApplySettings(SelectSourceSettings(owner, settings));
}

inline Diagnostics QueryDiagnostics(void* context) noexcept {
  if (context == nullptr) return {};
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex);
  owner.DrainDynamic();
  auto diagnostics = owner.diagnostics;
  diagnostics.live_rate = owner.options.live_multiplier && owner.handoff != nullptr;
  diagnostics.dynamic = owner.dynamic.Read();
  diagnostics.driver_limit_configured = owner.OutputLinkEvidence().driver_configured;
  const auto& physical = owner.latest_dynamic_physical;
  if (diagnostics.dynamic.applied != 0 && physical != nullptr
      && physical->epoch == diagnostics.dynamic.source_epoch && physical->sequence == diagnostics.dynamic.source_sequence) {
    diagnostics.dynamic.first_owner = physical->Read().FirstOwner();
  }
  if (owner.window != nullptr) {
    diagnostics.settings = owner.window->ReadSettings();
    diagnostics.pacing_owner = owner.window->ReadPacingOwner();
    diagnostics.streamline_submitted_multiplier = owner.window->ReadStreamlineMultiplier();
    diagnostics.tensor_active = diagnostics.tensor_requested && owner.window->TensorStatistics().submitted_launches != 0;
  }
  if (owner.handoff != nullptr && owner.handoff->refused_cold_request.has_value()) {
    diagnostics.settings.requested = *owner.handoff->refused_cold_request;
    diagnostics.settings.interpolation_state = sdk::SettingState::SDK_REJECTED;
    diagnostics.settings.interpolation_result = owner.handoff->cold_refusal;
  }
  if (owner.options.streamline_session != nullptr && owner.options.streamline_session->Unavailable()) {
    diagnostics.settings.pacing_unavailable = true;
    diagnostics.pacing_owner = PacingOwner::UNCONFIRMED;
  }
  diagnostics.low_latency_enabled = diagnostics.settings.xell_low_latency_configured;
  return diagnostics;
}
// These delegates are only for genuinely observed application stages. The
// caller holds the owning frontend alive while using its borrowed context.
inline uint32_t NextPresentId(void* context) noexcept {
  if (context == nullptr) return 0;
  auto& owner = *static_cast<Owner*>(context);
  std::shared_lock lock(owner.mutex);
  return (owner.window != nullptr ? owner.next_present_id : 0);
}
inline xell_result_t SleepBeforeInput(void* context, uint32_t id) noexcept {
  if (context == nullptr) return XELL_RESULT_ERROR_INVALID_ARGUMENT;
  auto& owner = *static_cast<Owner*>(context);
  std::shared_lock lock(owner.mutex);
  if (owner.window == nullptr || id == 0 || id != owner.next_present_id || owner.pending || owner.deferred.has_value()
      || owner.prepare_failure.has_value()) return XELL_RESULT_ERROR_INVALID_ARGUMENT;
  return owner.window->SleepBeforeInput(id);
}
inline xell_result_t Mark(void* context, uint32_t id, xell_latency_marker_type_t marker) noexcept {
  if (context == nullptr) return XELL_RESULT_ERROR_INVALID_ARGUMENT;
  auto& owner = *static_cast<Owner*>(context);
  std::shared_lock lock(owner.mutex, std::try_to_lock);
  return (lock.owns_lock() && owner.window != nullptr ? owner.window->Mark(id, marker) : XELL_RESULT_ERROR_INVALID_ARGUMENT);
}
inline fg::native_reflex::WaitResult TransferReflexSleep(void* context, const fg::input::Lease& lease,
                                                          uint32_t token, fg::native_reflex::Yield yield) noexcept {
  using fg::native_reflex::WaitResult;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex, std::try_to_lock);
  if (!lock.owns_lock() || owner.reflex_input != lease || owner.window == nullptr || owner.pending
      || owner.deferred.has_value() || owner.prepare_failure.has_value()
      || (owner.handoff != nullptr && owner.handoff->base_active)
      || !owner.diagnostics.settings.xell_low_latency_configured) return WaitResult::ORIGINAL;
  auto* slot = owner.reflex_ids.Reserve(token, owner.next_present_id);
  if (slot == nullptr || !yield()) return WaitResult::ORIGINAL;
  if (slot->attempted) return slot->slept ? WaitResult::TRANSFERRED : WaitResult::FAILED_AFTER_TRANSFER;
  slot->attempted = true;
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool trace = xefg_stage_timing::Enabled();
  const auto started = trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
#endif
  const auto result = owner.window->SleepBeforeInput(slot->id);
  slot->slept = result == XELL_RESULT_SUCCESS;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (trace) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started);
    TraceLoggingWrite(xefg_stage_timing::Provider(), "NativeFgReflexXeLLSleep", TraceLoggingLevel(5),
        TraceLoggingUInt32(token, "FrameToken"), TraceLoggingUInt32(slot->id, "PresentId"),
        TraceLoggingInt32(result, "XeLLResult"), TraceLoggingInt64(elapsed.count(), "ElapsedNs"));
  }
#endif
  return slot->slept ? WaitResult::TRANSFERRED : WaitResult::FAILED_AFTER_TRANSFER;
}

inline void TransferReflexMarker(void* context, const fg::input::Lease& lease, uint32_t token, uint8_t phase) noexcept {
  // SDK Present brackets its own real presentation. Translating the
  // application's separate Present markers would mark that phase twice.
  static constexpr std::array stages{
      XELL_SIMULATION_START, XELL_SIMULATION_END, XELL_RENDERSUBMIT_START, XELL_RENDERSUBMIT_END};
  if (phase >= stages.size()) return;
  auto& owner = *static_cast<Owner*>(context);
  std::unique_lock lock(owner.mutex, std::try_to_lock);
  if (!lock.owns_lock() || owner.reflex_input != lease || owner.window == nullptr
      || (owner.handoff != nullptr && owner.handoff->base_active)) return;
  auto* slot = owner.reflex_ids.Find(token);
  const auto bit = static_cast<uint8_t>(1u << phase);
  if (slot == nullptr || !slot->slept || slot->id < owner.next_present_id || (slot->marks & bit) != 0) return;
  const auto result = owner.window->Mark(slot->id, stages[phase]);
  if (result == XELL_RESULT_SUCCESS) slot->marks |= bit;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled()) {
    TraceLoggingWrite(xefg_stage_timing::Provider(), "NativeFgReflexXeLLMarker", TraceLoggingLevel(5),
        TraceLoggingUInt32(token, "FrameToken"), TraceLoggingUInt32(slot->id, "PresentId"),
        TraceLoggingUInt8(phase, "Phase"), TraceLoggingInt32(result, "XeLLResult"));
  }
#endif
}

inline void Destroy(void* context) noexcept {
  // On a real SDK destruction failure the coordinator retains this exact owner
  // via retirement_failure and retries TryDestroy after returning its references.
  TryDestroy(context);
}
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_present
