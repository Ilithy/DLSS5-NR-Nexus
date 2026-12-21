/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <shared_mutex>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "../brand.h"
#include "../temporal_fg_api.hpp"
#include "dev_xefg_stage_timing.hpp"
#include "dlss_mfg_live_rate.hpp"
#include "driver_nvapi_meter.hpp"
#include "fg_ui_composition_dx12.hpp"
#include "standalone_vfg_display_vrr.hpp"
#include "dynamic_fg_policy.hpp"
#include "standalone_vfg_flip_meter.hpp"
#include "standalone_vfg_pacing.hpp"
#include "standalone_vfg_forecast.hpp"
#include "standalone_vfg_opportunities.hpp"
#include "standalone_vfg_playout.hpp"
#include "vfg_generator_dx12.hpp"
#include "vfg_scrgb_codec_dx12.hpp"
#include "xefg_streamline_output.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {
using Microsoft::WRL::ComPtr;
namespace sl_output = standalone_xefg::streamline;

inline pacing::exact::Rational ExactMilliseconds(Clock::duration time) {
  return pacing::exact::Rational(time.count(), Clock::period::den) * (Clock::period::num * 1000);
}

inline Clock::time_point TimeFromQpc(int64_t ticks, int64_t frequency) noexcept {
  // MSVC steady_clock uses the QPC epoch. Convert the supplied sample instead
  // of trying to align two successive clock reads.
  static_assert(Clock::period::num == 1);
  const auto whole = (ticks / frequency) * Clock::period::den;
  const auto fraction = (ticks % frequency) * Clock::period::den / frequency;
  return Clock::time_point{Clock::duration{whole + fraction}};
}

struct Settings {
  bool enabled = false;
  uint32_t model = 1;
  uint32_t multiplier = vfg::DEFAULT_MULTIPLIER;
  uint32_t output_fps = 0;
  bool prefer_driver_pacing = false;
  dynamic_fg::Options dynamic;
  bool linked_auto_limit = false;  // Derived for this output; not a saved setting.
  bool operator==(const Settings&) const = default;
};

// An admitted asynchronous source carries its effective multiplier. Zero
// delegates to the legacy fixed path. A fixed source can also carry an explicit
// value while it follows a dynamic source that still owns part of the window.
struct SourceRun {
  uint32_t multiplier = 0;
  bool dynamic = false;
  uint64_t intent = 0, admission = 0, nr_workload = 0;
  bool nr_size_pending = false;
  bool fixed_two_at_admission = false;

  uint32_t Multiplier(const Settings& settings) const noexcept {
    return (multiplier != 0 ? multiplier : settings.multiplier);
  }
};

struct DynamicDelivery {
  struct Picture {
    Clock::time_point returned;
    uint32_t ordinal = 0;
    uint64_t clock_epoch = 0, external_clock = 0;
    PacingOwner pacing = PacingOwner::UNCONFIRMED;
  };

  dynamic_fg::Limits limits;
  SourceRun run;
  uint64_t generation = 0, clock_epoch = 0, external_clock = 0, model_generation = 0;
  uint64_t driver_limit_epoch = 0;
  uint64_t source_epoch = 0, source_sequence = 0;
  uintptr_t display_monitor = 0;
  uint32_t model = 0, sync_interval = 0, driver_limit_hint = 0;
  bool allow_tearing = false, display_observation_missing = false;
  Clock::time_point arrival, completed;
  std::array<Picture, vfg::MAX_MULTIPLIER> pictures;
  uint32_t accepted = 0, gpu_readable = 0, refused_multipliers = 0;
  bool usable = false, nr_edited = false, prefer_driver = false;
  WindowResult preparation = WindowResult::DISABLED;
};

inline bool SameSourceBudget(const Settings& before, const Settings& after, bool ordered_run) noexcept {
  return before.enabled == after.enabled && before.model == after.model && before.output_fps == after.output_fps
      && (ordered_run || (before.multiplier == after.multiplier
                          && before.prefer_driver_pacing == after.prefer_driver_pacing));
}

inline bool SamePhysicalSettings(const Settings& before, const Settings& after, SourceRun run) noexcept {
  return SameSourceBudget(before, after, run.multiplier != 0) && before.prefer_driver_pacing == after.prefer_driver_pacing;
}

inline void MeasureDuration(Clock::duration sample, Clock::duration* estimate) noexcept {
  if (sample <= Clock::duration::zero()) return;
  *estimate = (*estimate > Clock::duration::zero() ? (*estimate * 3 + sample) / 4 : sample);
}

class BaseDisplayTiming {
  enum class Observation { NO_BASE, AWAITING_RECEIPT, RECEIVED };

 public:
  void OnAccepted(bool base) noexcept { observation_ = base ? Observation::AWAITING_RECEIPT : Observation::NO_BASE; }

  void ObserveReceipt(PresentFeedback feedback, Clock::time_point returned, Clock::time_point observed) noexcept {
    if (observation_ != Observation::AWAITING_RECEIPT || feedback != PresentFeedback::DISPLAYED) return;
    observation_ = Observation::RECEIVED;
    // The first matching displayed ordinal bounds the post-Present tail from
    // above, including any copy still in flight. It supplies no scan timestamp.
    MeasureDuration(observed - returned, &receipt_age_);
  }

  void ObserveScan(Clock::duration after_ready) noexcept {
    if (observation_ != Observation::NO_BASE) MeasureDuration(after_ready, &scan_tail_);
  }

  [[nodiscard]] Clock::duration Estimate() const noexcept {
    return receipt_age_ > Clock::duration{} ? std::min(scan_tail_, receipt_age_) : scan_tail_;
  }

 private:
  Clock::duration scan_tail_{}, receipt_age_{};
  Observation observation_ = Observation::NO_BASE;
};

struct Surface {
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  DXGI_ALPHA_MODE alpha = DXGI_ALPHA_MODE_UNSPECIFIED;
  bool operator==(const Surface&) const = default;

  bool IsScRgb() const noexcept {
    return format == DXGI_FORMAT_R16G16B16A16_FLOAT && space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  }

  DXGI_FORMAT GeneratorFormat() const noexcept {
    if (width == 0 || height == 0 || (alpha != DXGI_ALPHA_MODE_UNSPECIFIED && alpha != DXGI_ALPHA_MODE_IGNORE)) {
      return DXGI_FORMAT_UNKNOWN;
    }
    if (format == DXGI_FORMAT_R10G10B10A2_UNORM
        && (space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 || space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)) {
      return format;
    }
    if (space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
        && (format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM)) {
      return format;
    }
    if (IsScRgb()) return DXGI_FORMAT_R10G10B10A2_UNORM;
    return DXGI_FORMAT_UNKNOWN;
  }

  bool SupportsInterpolation() const noexcept {
    return GeneratorFormat() != DXGI_FORMAT_UNKNOWN;
  }
};

struct Source {
  uint64_t epoch = 0, sequence = 0, color_version = 0;
  std::optional<uint32_t> input_slot;
  bool layered = false;
  int64_t media_due_qpc = 0;
  uintptr_t media_clock = 0;
  Clock::time_point arrival;
  Clock::duration late_pacing_time{};
  Clock::time_point source_clock;
};

struct MediaMidpoint {
  Clock::time_point previous_due;
  Clock::time_point target;
  Clock::time_point base_due;
  bool has_ui = false;
  int64_t previous_qpc = 0, current_qpc = 0;
  uint64_t frequency = 0;

  Clock::time_point PhaseDue(uint32_t phase, uint32_t multiplier) const noexcept {
    if (phase * 2 == multiplier) return target;
    return previous_due + (base_due - previous_due) * phase / multiplier;
  }
};

inline std::optional<MediaMidpoint> ResolveMediaMidpoint(int64_t previous, int64_t current, bool has_ui) noexcept {
  if (previous <= 0 || current <= previous) return std::nullopt;
  LARGE_INTEGER qpc{}, frequency{};
  if (!QueryPerformanceCounter(&qpc) || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
    return std::nullopt;
  }
  const auto middle = std::midpoint(previous, current);
  if (current <= qpc.QuadPart) return std::nullopt;
  return MediaMidpoint{.previous_due = TimeFromQpc(previous, frequency.QuadPart),
                       .target = TimeFromQpc(middle, frequency.QuadPart),
                       .base_due = TimeFromQpc(current, frequency.QuadPart), .has_ui = has_ui,
                       .previous_qpc = previous, .current_qpc = current,
                       .frequency = static_cast<uint64_t>(frequency.QuadPart)};
}

struct SharedImage {
  ComPtr<ID3D12Resource> buffer;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
};

struct SourceTextures {
  ComPtr<ID3D12Resource> complete_base, clean, ui, media_ui;
  ComPtr<ID3D12Fence> producer;
  uint64_t full_value = 0, clean_value = 0;
  ComPtr<ID3D12Fence> clean_producer;
};

enum class ModelStage { QUEUED, INPUT_READY, SUBMITTING, CUDA, PUBLISHING, COUNT };
inline constexpr size_t MODEL_STAGE_COUNT = static_cast<size_t>(ModelStage::COUNT);
static_assert(MODEL_STAGE_COUNT <= pacing::MAX_FORECAST_STAGES);

struct PhaseProgress {
  std::array<std::atomic<Clock::time_point>, MODEL_STAGE_COUNT> entered{};
  void Enter(ModelStage stage, Clock::time_point time = Clock::now()) noexcept {
    entered[static_cast<size_t>(stage)].store(time, std::memory_order_release);
  }
};

// Estimate, never certify, a B position from its exact OS ordinal transition.
// The first poll reporting B can occur long after display. Use the preceding
// poll only after that exact B has subsequently been reported on this clock.
struct ReportedBaseTiming {
  uint64_t epoch = 0;
  uint32_t ordinal = 0;
  Clock::time_point anchor, reported_by;
  pacing::SampleHistory tails;
  double tail_ms = 0.;

  void Observe(const PhysicalPresentHistory::Entry& entry) noexcept {
    if (entry.phase != 0 || entry.ordinal == 0 || entry.preceding_report <= entry.called
        || entry.reported_by < entry.preceding_report) return;
    if (epoch != entry.epoch) *this = {};
    epoch = entry.epoch;
    ordinal = entry.ordinal;
    anchor = entry.preceding_report;
    reported_by = entry.reported_by;
    tails.Record(Milliseconds(anchor - entry.called));
    std::array<double, pacing::MAX_FORECAST_SAMPLES> samples{};
    const auto values = tails.Durations();
    std::copy(values.begin(), values.end(), samples.begin());
    std::sort(samples.begin(), samples.begin() + values.size());
    tail_ms = (samples[(values.size() - 1) / 2] + samples[values.size() / 2]) / 2.;
  }

  std::optional<double> Tail(uint64_t clock_epoch) const noexcept {
    return clock_epoch == epoch && tail_ms > 0. ? std::optional(tail_ms) : std::nullopt;
  }

  double Constrain(uint64_t clock_epoch, uint32_t physical_ordinal, double estimate) const noexcept {
    if (!Tail(clock_epoch) || physical_ordinal != ordinal) return estimate;
    return std::clamp(estimate, Milliseconds(anchor), Milliseconds(reported_by));
  }
};

// Correlate each observed SDK milestone with the actual readable publication
// of that phase. Capturing the whole remaining service preserves CPU/GPU overlap.
struct PhasePublicationHistory {
  pacing::SampleHistory from_run, from_submit;

  void Observe(const PhaseProgress& phase, Clock::time_point published) noexcept {
    const auto record = [&](ModelStage stage, pacing::SampleHistory& samples) {
      const auto entered = phase.entered[static_cast<size_t>(stage)].load(std::memory_order_acquire);
      if (entered != Clock::time_point{} && entered < published) samples.Record(Milliseconds(published - entered));
    };
    record(ModelStage::SUBMITTING, from_run);
    record(ModelStage::CUDA, from_submit);
  }

  struct Projection { bool measured = false; std::optional<double> at; };

  Projection Project(const PhaseProgress& phase, Clock::time_point now) const noexcept {
    const auto at = [&](ModelStage stage, const pacing::SampleHistory& history) -> Projection {
      const auto entered = phase.entered[static_cast<size_t>(stage)].load(std::memory_order_acquire);
      if (entered == Clock::time_point{} || entered > now || history.Durations().empty()) return {};
      std::array<double, pacing::MAX_FORECAST_SAMPLES> samples{};
      const auto count = history.ProjectUnfinished(Milliseconds(entered), Milliseconds(now - entered), samples);
      if (count == 0) return {.measured = true};
      const auto mid = samples.begin() + count / 2;
      std::nth_element(samples.begin(), mid, samples.begin() + count);
      return {.measured = true, .at = *mid};
    };
    if (const auto latest = at(ModelStage::CUDA, from_submit); latest.measured) return latest;
    return at(ModelStage::SUBMITTING, from_run);
  }
};

struct Batch {
  uint64_t generation = 0;
  uint32_t previous = 0, current = 0, multiplier = vfg::DEFAULT_MULTIPLIER, model = 1;
  uint64_t reference_sequence = 0;
  uint64_t input_value = 0;
  Clock::time_point queued_at;
  std::atomic<Clock::time_point> dispatch_at{};
  bool queued_behind_model = false, variable_timing = false;
  std::optional<MediaMidpoint> media;
  bool media_full_color = false;
  std::shared_ptr<const SourceTextures> overlay;
  std::array<SharedImage, vfg::MAX_OUTPUT_SLOTS> outputs;
  std::atomic_bool cancelled{false};
  std::atomic_bool finished{false};
  std::atomic_bool inputs_retired{false};
  std::atomic_bool output_closed{false};
  std::atomic_bool base_presented{false};
  std::atomic_bool first_phase_calibration{false};
  std::atomic_uint64_t last_display_read{0};
  // Published by the physical writer before output_closed. The SL input
  // fence is independent of the queue tail that protects this group's B.
  ComPtr<ID3D12Fence> provider_input;
  uint64_t provider_value = 0;
  bool ProviderReadComplete() const noexcept {
    return provider_value == 0 || (provider_input && provider_input->GetCompletedValue() >= provider_value);
  }
  std::array<PhaseProgress, vfg::MAX_OUTPUT_SLOTS> phases;
  // A ready bit publishes a GPU-readable slot. Cleanup signals and SDK Run
  // receipts do not publish pixels or establish that the endpoints differ.
  std::atomic_uint32_t ready_phases{0};
  std::atomic_uint32_t unavailable_phases{0};
  std::array<uint64_t, vfg::MAX_OUTPUT_SLOTS> ready_values{};
#if defined(NR_NEXUS_DEV_CONTROL)
  vfg::RunTraceContext run_trace;
  std::array<uint64_t, vfg::MAX_OUTPUT_SLOTS> ready_qpc{};
  std::atomic_uint64_t input_ready_qpc{0};
  std::atomic_uint32_t submitted_phases{0};
  uint64_t closed_qpc = 0, input_ready_at_close_qpc = 0, input_completed_at_close = 0;
  uint64_t wait_wake_qpc = 0;
  uint32_t wait_phase = 0;
  uint32_t submitted_at_close = 0, ready_at_close = 0, accepted_phases = 0, busy_phases = 0;
  bool finished_at_close = false;
#endif
  // Fixed mode keeps its old combined service history. Dynamic jobs also
  // distinguish an idle model from one that still owes the preceding pair.
  size_t TimingClass() const noexcept {
    const auto offset = std::clamp(multiplier, vfg::MIN_MULTIPLIER, vfg::MAX_MULTIPLIER) - vfg::MIN_MULTIPLIER;
    return 3 * offset + (variable_timing ? (queued_behind_model ? 2 : 1) : 0);
  }

  uint32_t FirstPhase() const noexcept { return media && !media_full_color ? multiplier / 2 : 1; }
  uint32_t EndPhase() const noexcept { return media && !media_full_color ? multiplier / 2 + 1 : multiplier; }

  void Finish(bool retired) noexcept {
    inputs_retired.store(retired, std::memory_order_release);
    finished.store(true, std::memory_order_release);
  }

  bool HoldsInput(uint32_t slot) const noexcept {
    return (previous == slot || current == slot) && !inputs_retired.load(std::memory_order_acquire);
  }
};

inline constexpr auto STREAMLINE_PHASE_WAIT_MAX = std::chrono::milliseconds(67);

// Only a final CUDA submission already in flight at the original deadline
// can finish the group. At 2x that phase is also the first one.
inline Clock::time_point StreamlinePhaseDeadline(const Batch& batch, uint32_t phase,
                                                  Clock::time_point start, Clock::time_point deadline) noexcept {
  if (batch.multiplier < vfg::MIN_MULTIPLIER || batch.multiplier > vfg::MAX_MULTIPLIER
      || phase != batch.multiplier - 1 || batch.FirstPhase() != 1 || batch.EndPhase() != batch.multiplier
      || batch.cancelled.load(std::memory_order_acquire) || batch.finished.load(std::memory_order_acquire)
      || batch.output_closed.load(std::memory_order_acquire)) return deadline;
  const auto prior = (1u << phase) - 2u;
  if ((batch.ready_phases.load(std::memory_order_acquire) & prior) != prior
      || (batch.unavailable_phases.load(std::memory_order_acquire) & (prior | (1u << phase))) != 0) return deadline;
  const auto submitted = batch.phases[phase - 1].entered[static_cast<size_t>(ModelStage::CUDA)].load(std::memory_order_acquire);
  if (submitted == Clock::time_point{} || submitted > deadline) return deadline;
  return std::min(deadline + std::chrono::milliseconds(1), start + STREAMLINE_PHASE_WAIT_MAX);
}

inline bool WaitForStreamlinePhase(const Batch& batch, uint32_t phase, Clock::time_point start, Clock::time_point deadline,
                                   bool nonblocking, auto&& cancelled, auto&& now, auto&& wait) noexcept {
  const auto required = (1u << batch.multiplier) - 2u;
  auto limit = deadline;
  bool checked_tail = false;
  for (;;) {
    const bool finished = batch.finished.load(std::memory_order_acquire);
    if (cancelled() || batch.cancelled.load(std::memory_order_acquire) || batch.output_closed.load(std::memory_order_acquire)
        || (batch.unavailable_phases.load(std::memory_order_acquire) & required) != 0) return false;
    if ((batch.ready_phases.load(std::memory_order_acquire) & (1u << phase)) != 0) return true;
    if (finished || nonblocking) return false;
    const auto at = now();
    if (at >= limit) {
      if (checked_tail) return false;
      checked_tail = true;
      limit = StreamlinePhaseDeadline(batch, phase, start, deadline);
      // Finish could have published the last bit while checking eligibility.
      continue;
    }
    // An event can be unrelated and a timeout can race publication.
    // Both require another observation against the same absolute target.
    const auto result = wait(at, limit);
    if (result != WAIT_OBJECT_0 && result != WAIT_TIMEOUT) return false;
  }
}

struct Images {
  std::array<SharedImage, vfg::INPUT_SLOT_COUNT> inputs;
  ComPtr<ID3D12Fence> input_ready, image_ready, model_read_done;
  std::atomic_uint64_t last_d3d_use{0};
  std::atomic_uint64_t last_model_use{0};
  fg_ui_composition::Compositor compositor;
  std::optional<vfg::ScRgbCodec> sc_rgb;
  bool compositor_ready = false;
  bool packed_on_copy_queue = false;
};

struct GeneratorRequest {
  uint64_t revision = 0;
  Surface surface;
  uint32_t model = 1;
  bool enabled = false;
  bool graphics_context = false;
  bool operator==(const GeneratorRequest&) const = default;
};

struct Worker {
  std::shared_mutex mutex;
  std::condition_variable_any wake;
  std::unique_ptr<void, decltype(&CloseHandle)> input_arrived{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> input_cancelled{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> output_changed{nullptr, &CloseHandle};
  ComPtr<ID3D12Device> device, graphics_context_device;
  ComPtr<ID3D12Fence> d3d_done, display_tail, model_done, packed_model_done;
  std::filesystem::path sdk_directory;
  GeneratorRequest request;
  bool stopping = false;
  bool graphics_context_unavailable = false;
  std::shared_ptr<Images> images;
  std::deque<std::shared_ptr<Batch>> jobs;
  std::shared_ptr<Batch> active_batch;
  VfgAvailability availability = VfgAvailability::DISABLED;
  int32_t runtime_result = 0;
  struct PhaseTiming {
    std::array<std::array<pacing::SampleHistory, MODEL_STAGE_COUNT>, vfg::MAX_OUTPUT_SLOTS> phase_times;
    std::array<pacing::SampleHistory, vfg::MAX_OUTPUT_SLOTS> playout_service_times;
    std::array<PhasePublicationHistory, vfg::MAX_OUTPUT_SLOTS> phase_publication;
    pacing::SampleHistory first_from_dispatch, first_from_busy_queue;
    bool first_phase_timed = false;
  };
  std::array<PhaseTiming, 3 * vfg::MAX_OUTPUT_SLOTS> phase_timing;
  uint64_t timing_generation = 0;
  std::optional<uint64_t> calibration_input;
  std::atomic_uint64_t output_revision{0};
  std::atomic_uint32_t driver_profile_fps{UINT32_MAX};
  [[nodiscard]] std::optional<uint32_t> DriverProfile() const noexcept {
    const auto fps = driver_profile_fps.load(std::memory_order_acquire);
    return (fps == UINT32_MAX ? std::nullopt : std::optional{fps});
  }
  uint64_t output_allocation_failed_generation = 0;
  int32_t output_allocation_result = 0;
  uint32_t refused_dynamic_multipliers = 0;
  bool retrying_evaluation = false;

  PhaseTiming& Timings(const Batch& batch) noexcept { return phase_timing[batch.TimingClass()]; }
  const PhaseTiming& Timings(const Batch& batch) const noexcept { return phase_timing[batch.TimingClass()]; }

  void ResetPhaseTiming(uint64_t generation) noexcept {
    phase_timing.fill({});
    timing_generation = generation;
    calibration_input.reset();
  }

  bool CanTimeClosedPhase(const Batch& batch, uint64_t request_revision) const noexcept {
    return !stopping && request.revision == request_revision && timing_generation == batch.generation
        && !Timings(batch).first_phase_timed && batch.base_presented.load(std::memory_order_acquire)
        && !(batch.first_phase_calibration.load(std::memory_order_acquire)
             && batch.cancelled.load(std::memory_order_acquire));
  }

  void RecordFirstService(const Batch& batch, Clock::time_point observed) noexcept {
    const auto dispatched = batch.dispatch_at.load(std::memory_order_acquire);
    auto& timing = Timings(batch);
    if (dispatched != Clock::time_point{}) timing.first_from_dispatch.Record(Milliseconds(observed - dispatched));
    if (batch.queued_behind_model && batch.queued_at != Clock::time_point{}) {
      timing.first_from_busy_queue.Record(Milliseconds(observed - batch.queued_at));
    }
  }

  void RecordSubmittedPhase(const Batch& batch, uint32_t phase, uint64_t revision) {
    std::unique_lock lock(mutex);
    if (stopping || request.revision != revision || timing_generation != batch.generation
        || (batch.cancelled.load(std::memory_order_acquire) && !batch.base_presented.load(std::memory_order_acquire))) return;

    // These milestones already occurred, even if B overtook the Run. Learn
    // their durations without processing another image from a closed pair.
    const auto& progress = batch.phases[phase - 1].entered;
    auto& samples = Timings(batch).phase_times[phase - 1];
    for (size_t stage = 0; stage < static_cast<size_t>(ModelStage::CUDA); ++stage) {
      const auto entered = progress[stage].load(std::memory_order_acquire);
      const auto advanced = progress[stage + 1].load(std::memory_order_acquire);
      if (entered != Clock::time_point{} && advanced > entered) {
        samples[stage].Record(Milliseconds(advanced - entered));
      }
    }
  }

  // Called once after a successful EndPair with the worker lock held. If B
  // overtook the only Run, its export can still inform the next pair. EndPair
  // is an upper bound on readiness; a later Run would contaminate this sample.
  [[nodiscard]] bool RecordOvertakenExport(const Batch& batch, uint64_t revision, uint64_t exported,
                                         uint64_t completed, Clock::time_point observed) noexcept {
    if (stopping || revision != request.revision || batch.generation != timing_generation
        || exported == 0 || completed == UINT64_MAX || completed < exported
        || !batch.base_presented.load(std::memory_order_acquire)) return false;
    const auto index = batch.FirstPhase() - 1;
    if ((batch.unavailable_phases.load(std::memory_order_acquire) & (1u << (index + 1))) != 0) return false;
    if (batch.queued_at != Clock::time_point{}
        && batch.phases[index].entered[static_cast<size_t>(ModelStage::PUBLISHING)].load(std::memory_order_acquire)
               == Clock::time_point{}) {
      Timings(batch).playout_service_times[index].Record(Milliseconds(observed - batch.queued_at));
      RecordFirstService(batch, observed);
    }
    return true;
  }

  void NotifyOutput() noexcept {
    output_revision.fetch_add(1, std::memory_order_release);
    SetEvent(output_changed.get());
  }

  uint64_t CompletedDisplayReads() const noexcept {
    const auto completed = d3d_done->GetCompletedValue();
    return display_tail != nullptr ? std::max(completed, display_tail->GetCompletedValue()) : completed;
  }

  bool CanReuseOutput(const Batch& batch) const noexcept {
    return batch.inputs_retired.load(std::memory_order_acquire) && batch.output_closed.load(std::memory_order_acquire)
        && CompletedDisplayReads() >= batch.last_display_read.load(std::memory_order_acquire)
        && batch.ProviderReadComplete();
  }

  void Cancel(Batch& batch) const noexcept {
    if (!batch.cancelled.exchange(true, std::memory_order_acq_rel)
        && !batch.finished.load(std::memory_order_acquire)) SetEvent(input_cancelled.get());
  }

  bool AllocationRefused(uint64_t generation, uint32_t dynamic_multiplier = 0) const noexcept {
    return dynamic_multiplier != 0 ? (refused_dynamic_multipliers & (1u << dynamic_multiplier)) != 0
                                   : output_allocation_failed_generation == generation;
  }

  void CancelQueued(bool allocation_only = false) noexcept {
    std::erase_if(jobs, [&](const auto& job) {
      if (allocation_only && !AllocationRefused(job->generation, job->variable_timing ? job->multiplier : 0)) return false;
      Cancel(*job);
      if (timing_generation == job->generation && calibration_input == job->input_value) {
        calibration_input.reset();
      }
      job->Finish(true);
      return true;
    });
  }

  void CancelBatches() noexcept {
    CancelQueued();
    if (active_batch != nullptr) {
      Cancel(*active_batch);
    }
    if (output_changed != nullptr) NotifyOutput();
  }

  void CloseOutput(Batch& batch) noexcept {
    std::unique_lock lock(mutex);
    if (batch.output_closed.exchange(true, std::memory_order_acq_rel)) return;
    // B may be accepted before even the input fence is ready. Let one
    // ordinary pair time its first real Run after B, without publishing it.
    // Explicit teardown still cancels the job and interrupts its fence wait.
    if (!stopping && availability == VfgAvailability::READY && timing_generation == batch.generation
        && !Timings(batch).first_phase_timed && !calibration_input && batch.input_value != 0
        && batch.base_presented.load(std::memory_order_acquire)
        && !batch.finished.load(std::memory_order_acquire) && !batch.cancelled.load(std::memory_order_acquire)) {
      calibration_input = batch.input_value;
      batch.first_phase_calibration.store(true, std::memory_order_release);
    } else {
      Cancel(batch);
    }
    wake.notify_all();
  }

  void Stop() noexcept {
    std::unique_lock lock(mutex);
    stopping = true;
    CancelBatches();
    wake.notify_all();
  }

  HRESULT WaitForInput(ID3D12Fence* fence, const Batch& batch, uint64_t* registered_value) const noexcept {
    // NvVFX_Run can block on a queued CUDA input wait. Keep this wait on the
    // worker and let a closed source pair leave before entering the SDK.
    while (!batch.cancelled.load(std::memory_order_acquire)) {
      const auto completed = fence->GetCompletedValue();
      if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
      if (completed >= batch.input_value) return S_OK;
      if (*registered_value != batch.input_value) {
        const auto result = fence->SetEventOnCompletion(batch.input_value, input_arrived.get());
        if (FAILED(result)) return result;
        *registered_value = batch.input_value;
      }
      const HANDLE events[]{input_cancelled.get(), input_arrived.get()};
      if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
      // A late wake from a prior pair is not this pair's fence completion.
    }
    return S_FALSE;
  }

  void RecordPairResult(uint64_t generation, const vfg::Error& error, bool can_retry_evaluation, bool completed_phase,
                        uint32_t dynamic_multiplier = 0) noexcept {
    if (completed_phase) retrying_evaluation = false;
    if (error.Ok()) {
      if (completed_phase) runtime_result = 0;
      return;
    }
    if (error.status == vfg::Status::OUTPUT_ALLOCATION_FAILED) {
      if (dynamic_multiplier != 0) {
        // Capacity belongs to this generator's actual revision and this M.
        // Other modes and already-published phases are still usable.
        refused_dynamic_multipliers |= 1u << dynamic_multiplier;
      } else {
        output_allocation_failed_generation = generation;
        output_allocation_result = static_cast<int32_t>(error.native_code);
      }
      return;
    }
    runtime_result = static_cast<int32_t>(error.native_code);
    // A safely retired fault gets a fresh source pair. Stop this instance if
    // that retry also fails without completing any phase.
    if (!can_retry_evaluation || retrying_evaluation) availability = VfgAvailability::EVALUATION_FAILED;
    retrying_evaluation = can_retry_evaluation;
  }
};

struct Recording {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  std::shared_ptr<Images> images;
  std::shared_ptr<Batch> batch;
  std::shared_ptr<const SourceTextures> textures;
  ComPtr<ID3D12Resource> source, destination, gui_source, gui_destination;
  fg_ui_composition::Binding gui_binding;
  vfg::ScRgbCodec::Binding color_binding;
  uint64_t value = 0;
  ID3D12Fence* completion = nullptr;
  ComPtr<IUnknown> bridge_clean_read;
  std::atomic_uint64_t* last_use = nullptr;
  std::atomic_uint64_t* last_image_read = nullptr;
  bool submitted = false, recovery = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  xefg_stage_timing::Sample output_sample;
  uint64_t trace_epoch = 0, trace_source = 0, close_end_qpc = 0, execute_qpc = 0, executed_qpc = 0;
  bool trace_output = false;
#endif

  void CommitSubmitted(ID3D12Fence* fence, uint64_t completed_value) noexcept {
    completion = fence;
    value = completed_value;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace_output) {
      output_sample.Submitted(fence, value, trace_epoch, trace_source);
    }
#endif
    if (gui_binding.recorded) {
      gui_binding.CommitSubmitted(fence, value);
    }
    if (color_binding.recorded) {
      color_binding.CommitSubmitted(fence, value);
    }
  }

  void RetireViews() noexcept {
    gui_binding.RetireCompleted();
    color_binding.RetireCompleted();
    images.reset();
    batch.reset();
    textures.reset();
    source.Reset();
    bridge_clean_read.Reset();
    destination.Reset();
    gui_source.Reset();
    gui_destination.Reset();
    last_use = nullptr;
    last_image_read = nullptr;
    completion = nullptr;
    value = 0;
    submitted = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    trace_output = false;
    close_end_qpc = execute_qpc = executed_qpc = 0;
#endif
  }
};

// A proxy may have queued work on a private device queue. A timed-out
// handoff still owns its operands and can be retried by a later resize.
inline HRESULT WaitForStreamlineRead(ID3D12Fence* fence, uint64_t value, bool nonblocking = false) noexcept {
  if (value == 0) return S_OK;
  if (fence == nullptr) return E_INVALIDARG;
  auto completed = fence->GetCompletedValue();
  if (completed < value && !nonblocking) {
    std::unique_ptr<void, decltype(&CloseHandle)> ready(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
    if (!ready) return HRESULT_FROM_WIN32(GetLastError());
    const auto result = fence->SetEventOnCompletion(value, ready.get());
    if (FAILED(result)) return result;
    if (WaitForSingleObject(ready.get(), 1000) == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
    completed = fence->GetCompletedValue();
  }
  if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
  return completed >= value ? S_OK : DXGI_ERROR_WAIT_TIMEOUT;
}

class RecordingPool {
 public:
  HRESULT Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Fence* display_tail = nullptr) noexcept;
  Recording* Start(bool nonblocking, HRESULT* result, bool async_base = false) noexcept;
  HRESULT Submit(Recording* recording, Clock::time_point deadline = {}) noexcept;
  HRESULT SealProviderRead(Batch& batch, Images& images) noexcept;
  HRESULT SignalDisplayTail(uint64_t* value) noexcept;
  HRESULT Drain(bool external_reads = false) noexcept;
  void RetireCompleted() noexcept;
  void AbandonInFlight() noexcept;
  ID3D12Fence* Fence() const noexcept { return fence_.Get(); }

 private:
  HRESULT Seal() noexcept;
  void CommitDisplayTail(uint64_t value) noexcept;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> fence_, display_tail_;
  std::array<Recording, 8> recordings_;
  // The async owner can owe one presenting B and one queued B after a seal failure.
  std::array<Recording, 2> recovery_recordings_;
  Recording* unsealed_ = nullptr;
  HRESULT seal_error_ = S_OK;
  uint64_t value_ = 0;
};

enum class InterpolationEnd : uint32_t { NONE, BASE_PRESENTED, BASE_FAILED, NO_SLOT = 5 };

// The native frontend serializes all calls that can copy or flip this chain.
// The CUDA worker owns neither its queue nor any of its backbuffers.
class Window {
 public:
  using ReadSettings = Settings (*)() noexcept;

  struct PreparedModel {
    std::shared_ptr<Batch> batch;
    std::shared_ptr<Images> images;
    WindowResult result = WindowResult::DISABLED;
    ID3D12Fence* read_fence = nullptr;
    uint64_t read_value = 0, generation = 0, generator_revision = 0;
    bool layered = false;
  };

  struct QueuedBase {
    uint64_t value = 0;
    uint64_t epoch = 0, sequence = 0;
    Clock::time_point arrival;
    Clock::time_point accepted;
    // The consumer has one queued successor. model_ready publishes its
    // immutable model packet until the consumer takes that successor.
    const PreparedModel* model = nullptr;
    const std::atomic_bool* model_ready = nullptr;
  };

  struct Backpressure {
    ID3D12Fence* snapshots;
    const std::atomic<const QueuedBase*>& queued_base;
    const std::atomic_bool& draining;
    const std::atomic_bool& source_cancelled;
    Settings source_settings;
    const pacing::playout::SourceBudgetLease& source_budget;
    uint64_t source_admission;
    uint64_t driver_clock = 0;
    bool accepted_before_source_due = false;
    SourceRun run;
    uint64_t source_epoch = 0, source_sequence = 0;

    bool SourceBudgetMatches(const Settings& settings, uint64_t epoch, uint64_t sequence) const noexcept {
      return SameSourceBudget(source_settings, settings, run.multiplier != 0)
          && (run.multiplier == 0 || (source_epoch == epoch && source_sequence == sequence))
          && source_budget.Active(source_admission);
    }

    bool Cancelled() const noexcept {
      return draining.load(std::memory_order_acquire) || source_cancelled.load(std::memory_order_acquire);
    }

  };

  explicit Window(ReadSettings read_settings) : settings_(read_settings) {}

  [[nodiscard]] dynamic_fg::OutputLinkReference OutputLinkEvidence() const noexcept {
    auto reference = output_link_reference_.load(std::memory_order_acquire);
    if (worker_ != nullptr) {
      reference.UpdateDriverProfile(worker_->DriverProfile());
    }
    reference.external |= static_cast<uint32_t>(driver_clock_.load(std::memory_order_acquire)) != 0;
    return reference;
  }

  [[nodiscard]] Settings OutputSettings() const noexcept {
    auto settings = settings_();
    if (streamline_) {
      auto& output = *streamline_;
      std::scoped_lock lock(output.rate_mutex);
      const auto selected = output.rate.Select(settings.multiplier, output.startup, output.maximum);
      settings.multiplier = selected != 0 ? selected : output.startup;
      settings.enabled = settings.enabled && output.surface_supported && selected != 0 && !output.session->Unavailable();
      settings.output_fps = 0;
      settings.prefer_driver_pacing = false;
      settings.dynamic = {};
      settings.linked_auto_limit = false;
      return settings;
    }
    const auto limit = dynamic_fg::SelectLinkedOutputLimit(settings.dynamic, settings.output_fps,
        (settings.dynamic.enabled && settings.dynamic.target_as_limit ? OutputLinkEvidence() : dynamic_fg::OutputLinkReference{}),
        applied_auto_limit_.load(std::memory_order_acquire));
    settings.output_fps = limit.fps;
    settings.linked_auto_limit = limit.linked_auto;
    return settings;
  }

  [[nodiscard]] uint64_t DriverClock(UINT sync, UINT flags) const noexcept {
    if (!SupportsDriverReturnClock(sync, (flags & DXGI_PRESENT_ALLOW_TEARING) != 0)) return 0;
    const auto token = driver_clock_.load(std::memory_order_acquire);
    return ((token & SYNC_DRIVER_CLOCK_BIT) != 0) == (sync == 1) ? token : 0;
  }

  HRESULT Initialize(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, DXGI_COLOR_SPACE_TYPE space,
                     const wchar_t* sdk_directory, void (*run_worker)(Worker&) = nullptr,
                     ID3D12CommandQueue* input_queue = nullptr, ID3D12Fence* display_tail = nullptr,
                     ID3D12CommandQueue* meter_queue = nullptr, ID3D12Device* graphics_context_device = nullptr,
                     std::shared_ptr<sl_output::Session> session = {});
  ~Window();
  static void TryRetireStreamline(ID3D12Device* device) noexcept;

  // The factory owns failure cleanup until AsyncWindow has started both
  // threads. The physical writer then owns SL for the rest of this chain.
  sl_output::Session* AdoptStreamline() noexcept {
    if (!streamline_) return nullptr;
    streamline_->owns_session = true;
    return streamline_->session.get();
  }

  PreparedModel PrepareModel(const WindowFrameDx12& frame, std::shared_ptr<const SourceTextures> textures,
                             const std::atomic_bool* cancelled = nullptr, ComPtr<IUnknown> clean_borrow = {},
                             SourceRun run = {});
  bool HasCopyPackQueue() const noexcept { return packed_model_recordings_.has_value(); }
  void ReclaimModelCopies() noexcept {
    std::scoped_lock lock(model_mutex_);
    model_recordings_.RetireCompleted();
    if (packed_model_recordings_) packed_model_recordings_->RetireCompleted();
  }
  void CloseModelOutput(const PreparedModel& model) noexcept {
    if (model.batch != nullptr) {
      worker_->CloseOutput(*model.batch);
    }
  }
  HRESULT SignalDisplayTail(uint64_t* value) noexcept { return display_recordings_.SignalDisplayTail(value); }
  WindowResult Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt,
                       Clock::time_point arrival = Clock::now(), uint64_t arrival_qpc = 0,
                       ID3D12Fence* base_ready = nullptr, uint64_t base_ready_value = 0,
                       const PreparedModel* prepared_model = nullptr, Clock::duration intake_wait = {},
                       bool received_uncapped = false, SourceRun run = {});
  HRESULT Present(UINT sync, UINT flags, WindowReceiptDx12* receipt, bool* base_attempted = nullptr,
                  const Backpressure* backpressure = nullptr) noexcept;
  bool HasPendingBase() const noexcept { return pending_.has_value(); }
  HRESULT Test(UINT sync, UINT flags) noexcept {
    std::scoped_lock lock(flip_mutex_);
    return chain_->Present(sync, flags);
  }
  void DisableModel() noexcept {
    std::scoped_lock lock(model_mutex_);
    ApplyModelSettings({});
  }
  void CancelPreparedInterpolation(std::atomic_bool* presenting = nullptr, std::atomic_bool* queued = nullptr) noexcept {
    if (worker_ == nullptr) return;
    std::unique_lock lock(worker_->mutex);
    for (auto* cancelled : {presenting, queued}) {
      if (cancelled != nullptr) cancelled->store(true, std::memory_order_release);
    }
    worker_->CancelBatches();
    worker_->wake.notify_all();
  }
  void NotifySourceAccepted() noexcept {
    worker_->NotifyOutput();
  }
  enum class ResetScope { OUTPUT, SOURCE };
  void Disable(ResetScope scope = ResetScope::OUTPUT) noexcept;
  void BeginResize() noexcept;
  WindowResult EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept { return ConfigureSurface(space, false); }
  struct ClosedMode {
    uint32_t multiplier = 0, model = 0;
    uint64_t stale_driver_clock = 0;
  };
  void DiscardStaleDriverCost(uint64_t clock) noexcept {
    if (!clock || closed_mode_.stale_driver_clock != clock || driver_clock_.load(std::memory_order_acquire) != clock) return;
    // The observed scan contradicts the B return tail alone. The shared
    // submit estimate can contain valid I samples and should survive.
    post_driver_return_[0] = {};
    closed_mode_.stale_driver_clock = 0;
  }
  ClosedMode LastClosedMode() const noexcept { return closed_mode_; }
  std::optional<DynamicDelivery> TakeDynamicDelivery() noexcept { return std::exchange(dynamic_delivery_, std::nullopt); }
  struct StreamlineStatus {
    VfgStatusDxgi model;
    VfgPacingDxgi pacing;
    dlss_mfg::LiveRateStatus rate;
  };
  void Query(WindowStatusDx12* status, StreamlineStatus* writer = nullptr) const noexcept {
    *status = counters_;
    if (writer) *writer = streamline_ ? streamline_->status : StreamlineStatus{};
  }

 private:
  friend struct WindowPacingFixture;
  struct ModelSource {
    Source source;
    std::shared_ptr<const SourceTextures> textures;
    // Only model history may repack this scene. The GUI overlay keeps its
    // own immutable texture and must not retain the Bridge write lease.
    ComPtr<IUnknown> clean_borrow;
    std::shared_ptr<Images> images;
    D3D12_RESOURCE_STATES scene_state = D3D12_RESOURCE_STATE_COMMON;
    bool nr_edited = false;
    bool identified_media = false;
    bool premultiplied_ui = true;
  };

  struct GeneratedCopy {
    uint32_t phase = 0, destination = 0;
    uint64_t read_done = 0;
    Clock::time_point submitted;
  };

  struct MeteredCopy {
    uint64_t read_done;
    double gpu_ready_at;
  };

  struct QueuedSnapshotReady {
    ComPtr<ID3D12Fence> fence;
    uint64_t value, epoch, sequence, driver_clock;
    Clock::time_point at;
  };

  struct BaseReadiness {
    ComPtr<ID3D12Fence> fence;
    uint64_t value = 0, completed = 0;
    Clock::time_point arrival, last_pending, observed_ready;
    bool pending_at_present = false;
    Clock::time_point ready_before_owner;
    uint64_t ready_driver_clock = 0;
    uint64_t display_copy = 0;
    Clock::time_point display_submitted, display_pending, display_ready;
    bool display_copy_after_metered_present = false;

    [[nodiscard]] bool Pending() const noexcept { return fence != nullptr && completed < value; }
  };

  struct SlotTime {
    double time;
    pacing::exact::Rational exact;
  };

  struct BaseTime {
    uint64_t epoch;
    uint64_t sequence;
    uint64_t clock_epoch;
    Clock::time_point at;
  };

  struct Pending {
    Source source;
    SourceRun run;
    DynamicDelivery delivery;
    uint64_t generator_revision = 0;
    ComPtr<ID3D12Resource> base;
    BaseReadiness base_readiness;
    bool base_dependency_queued = false;
    D3D12_RESOURCE_STATES base_state = D3D12_RESOURCE_STATE_COMMON;
    std::shared_ptr<Batch> batch;
    std::shared_ptr<Images> images;
    std::optional<uint32_t> copied_to;
    std::optional<GeneratedCopy> generated_copy;
    std::optional<MeteredCopy> uncapped_meter_copy;
    std::optional<uint32_t> retry_phase;
    std::optional<double> base_retry_recovery_until;
    std::optional<pacing::playout::Group> playout;
    std::optional<FlipMeterPlan> flip_plan;
    std::optional<double> retained_paid_base_at;
    uint64_t playout_clock_epoch = 0;
    double playout_baseline_b = 0.;
    double playout_source_period = 0.;
    uint64_t last_read = 0;
    uint32_t next_phase = 0;
    std::optional<SlotTime> first_base_opportunity;
    uint32_t failed_phases = 0;
    bool async_intake = false;
    bool flip_meter_refused = false;
    bool interpolation_closed = false;
    bool used_optional_slot = false;
    bool base_blocked_by_output_limit = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint64_t arrival_qpc = 0, base_prepared_qpc = 0, previous_phase_reported_qpc = 0;
    uint64_t decision_begin_qpc = 0, decision_end_qpc = 0;
    uint64_t final_color_producer_fence = 0, final_color_producer_value = 0, producer_completed_at_arrival = 0;
    uint32_t previous_phase_reported_ordinal = 0, base_feedback_probes = 0;
    uint32_t phase_feedback_ordinal = 0, deferred_for_predecessor = 0, skipped_for_predecessor = 0;
    int64_t phase_target_us = 0, base_target_us = 0, base_wait_us = 0;
    int64_t balanced_tail_base_probe_us = 0;
    uint32_t considered_phases = 0, remaining_at_close = 0;
    uint32_t reachable_phases = 0, optional_holds = 0;
    uint32_t playout_reason = 0, playout_wake_count = 0;
    uint32_t playout_calibrated_phases = 0, playout_clock_mode = 0;
    uint32_t playout_full_scan_minimum_us = 0;
    bool playout_has_previous_base_scan = false;
    bool playout_exhausted_without_image = false;
    int64_t playout_target_us = 0, playout_base_us = 0, playout_baseline_us = 0;
    int64_t playout_previous_base_scan_us = 0, playout_preferred_advance_us = 0;
    int64_t playout_i1_forecast_us = 0, playout_wait_us = 0, playout_source_period_us = 0;
    int64_t opportunity_us = 0, opportunity_width_us = 0, natural_base_us = 0;
    bool reachable_base = false, fixed_opportunity = false, observed_cadence = false;
    InterpolationEnd end_reason = InterpolationEnd::NONE;
#endif
  };

  void ResetHistory() noexcept;
  void ApplySettings(Settings settings, bool ordered_run = false) noexcept;
  bool ApplyModelSettings(Settings settings, const SourceRun& run = {}) noexcept;
  void PublishStatus() noexcept;
  void AcceptBase(Pending& pending, WindowReceiptDx12* receipt) noexcept;
  WindowResult ConfigureSurface(DXGI_COLOR_SPACE_TYPE space, bool initial) noexcept;
  HRESULT RetireStreamlineInputs() noexcept;
  HRESULT PresentStreamline(Pending& pending, UINT sync, UINT flags, WindowReceiptDx12* receipt, bool* base_attempted,
                            const Backpressure* backpressure) noexcept;
  void CloseInterpolation(Pending& pending, InterpolationEnd reason) noexcept;
  void WaitForTarget(Clock::time_point target, const Backpressure* backpressure, uint64_t display_copy = 0) noexcept;
  void ObserveBaseReadiness(BaseReadiness* base, Clock::time_point now) noexcept;
  HRESULT PrepareBaseCopy(Pending& pending, bool nonblocking) noexcept;
  void ObserveOutput() noexcept;
  void RefreshDisplayVrr() noexcept;
  void RefineSourceToOutput(Clock::duration sample, uint64_t source, bool from_scan) noexcept;
  void ResetDisplayClock() noexcept;
  void AdvancePacingEpoch() noexcept;
  void ResetFlipMeterLocked() noexcept;
  const QueuedBase* ReadySuccessor(const Pending& pending, const Backpressure* backpressure,
                                  uint64_t observe_driver_clock = 0) noexcept {
    if (backpressure == nullptr) return nullptr;
    const auto* next = backpressure->queued_base.load(std::memory_order_acquire);
    if (next == nullptr || next->epoch != pending.source.epoch || next->sequence != pending.source.sequence + 1) {
      return nullptr;
    }
    const auto completed = backpressure->snapshots->GetCompletedValue();
    if (completed == UINT64_MAX || completed < next->value) return nullptr;
    if (observe_driver_clock && (!queued_snapshot_ready_
        || queued_snapshot_ready_->value != next->value
        || queued_snapshot_ready_->fence.Get() != backpressure->snapshots
        || queued_snapshot_ready_->epoch != next->epoch || queued_snapshot_ready_->sequence != next->sequence
        || queued_snapshot_ready_->driver_clock != observe_driver_clock)) {
      queued_snapshot_ready_ = QueuedSnapshotReady{.fence = backpressure->snapshots, .value = next->value,
          .epoch = next->epoch, .sequence = next->sequence, .driver_clock = observe_driver_clock, .at = Clock::now()};
    }
    return next;
  }
  Clock::duration SyncReturnReference(UINT sync) const noexcept;
  uint32_t DriverProbeFps(UINT sync, UINT flags) const noexcept;
  void PublishDriverClock(uint32_t fps) noexcept;
  HRESULT CopyToBackbuffer(ID3D12Resource* texture, D3D12_RESOURCE_STATES state,
                           const SharedImage* image, ID3D12Resource* ui, bool nonblocking,
                           uint32_t* destination_index, uint64_t* last_read,
                           Clock::time_point deadline = {}, ID3D12Resource* staged = nullptr) noexcept;
  HRESULT PresentPhysical(Pending& pending, UINT sync, UINT flags, uint32_t phase,
                          uint32_t buffer_index, uint64_t copy_value,
                          const pacing::playout::SubmitBudget* budget, Clock::time_point budget_target,
                          const Backpressure* source_grant, bool driver_paces_source, bool* source_deferred,
                          const FlipMeterPlan* candidate = nullptr, bool continue_meter = false, double scan_tail = 0.,
                          std::optional<double> latest_meter_call = {}, uint64_t planned_successor = 0) noexcept;

  ReadSettings settings_ = nullptr;
  Settings current_settings_;
  struct StreamlineOutput {
    std::shared_ptr<sl_output::Session> session;
    static constexpr size_t PHASES = sl_output::ProviderBatch{}.images.size();
    std::array<ComPtr<ID3D12Resource>, PHASES> images;
    ComPtr<ID3D12Fence> input_fence;
    uint64_t input_value = 0;
    std::array<std::shared_ptr<Batch>, vfg::OUTPUT_BANK_COUNT> direct_reads;
    ComPtr<ID3D12Device> retirement_device;
    bool surface_supported = false, pending_reads = false, display_drained = false, owns_session = false;
    uint32_t present_id = 0, startup = 0, maximum = 0;
    mutable std::mutex rate_mutex;
    mutable dlss_mfg::LiveRate rate;
    std::optional<dlss_mfg::LiveRateStatus> published_rate;
    StreamlineStatus status;
    HRESULT WaitForInputs(bool nonblocking) const noexcept {
      auto result = WaitForStreamlineRead(input_fence.Get(), input_value, nonblocking);
      for (const auto& read : direct_reads) {
        if (SUCCEEDED(result) && read) {
          result = WaitForStreamlineRead(read->provider_input.Get(), read->provider_value, nonblocking);
        }
      }
      return result;
    }
    ~StreamlineOutput() {
      if (owns_session) session->Close();
    }
  };
  // Host reserves one live SL instance. Never run driver shutdown from DLL detach.
  inline static std::atomic<StreamlineOutput*> retiring_streamline_ = nullptr;
  // Destroyed after the physical chain and all its recorded views.
  std::unique_ptr<StreamlineOutput> streamline_;
  ComPtr<IDXGISwapChain4> chain_;
  ComPtr<ID3D12CommandQueue> queue_;
  std::mutex flip_mutex_;
  ComPtr<ID3D12CommandQueue> meter_queue_;
  nvidia_flip_meter::DriverMeter flip_meter_{
#if defined(NR_NEXUS_DEV_CONTROL)
      +[](ID3D12CommandQueue* queue, UINT outputs, const nvidia_flip_meter::DriverMeter::Receipt& receipt) noexcept {
        namespace trace = xefg_stage_timing;
        if (trace::Enabled()) {
          TraceLoggingWrite(trace::Provider(), "StandaloneVfgFlipMeterRequest", TraceLoggingLevel(5),
              TraceLoggingPointer(queue, "Queue"), TraceLoggingUInt32(outputs, "Outputs"),
              TraceLoggingUInt32(receipt.target.source, "DisplaySource"),
              TraceLoggingInt32(receipt.status, "Status"), TraceLoggingUInt32(receipt.feedback, "Feedback"),
              TraceLoggingBool(receipt.accepted, "Accepted"));
        }
      },
#endif
  };
  std::optional<nvidia_flip_meter::DriverMeter::Target> flip_target_;
  UINT flip_first_ordinal_ = 0;
  Clock::duration flip_first_report_tail_{};
  PacingOwner pacing_owner_ = PacingOwner::UNCONFIRMED;
  VfgPacingDxgi published_pacing_;
  std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, &CloseHandle};
  std::shared_ptr<Worker> worker_;
  uint64_t armed_snapshot_ = 0, armed_base_ = 0, armed_display_copy_ = 0;
  Surface surface_;
  RecordingPool display_recordings_;
  std::mutex model_mutex_;
  RecordingPool model_recordings_;
  ComPtr<ID3D12CommandQueue> input_queue_;
  std::optional<RecordingPool> packed_model_recordings_;
  ComPtr<ID3D12CommandQueue> packed_input_queue_;
  std::optional<ModelSource> model_history_;
  Settings model_settings_;
  uint64_t input_value_ = 0, model_generation_ = 1, generation_ = 1;
  uint64_t pacing_epoch_ = 0, driver_limit_epoch_ = 0;
  uint64_t presented_model_generation_ = 0;
  std::optional<Source> history_;
  std::vector<pacing::SourceKnot> source_knots_;
  std::optional<Clock::duration> source_to_output_;
  uint64_t source_to_output_sample_ = 0;
  bool source_to_output_from_scan_ = false;
  std::optional<Pending> pending_;
  std::optional<QueuedSnapshotReady> queued_snapshot_ready_;
  // At most two accepted B packets can be in flight in AsyncWindow.
  std::array<BaseReadiness, 2> accepted_base_readiness_;
  Clock::time_point last_output_submit_begin_, last_output_submitted_;
  Clock::time_point last_output_scan_;
  uint32_t last_physical_phase_ = 0;
  uint64_t last_physical_epoch_ = 0;
  std::array<Clock::duration, vfg::MAX_OUTPUT_SLOTS + 1> call_to_scan_{};
  std::optional<BaseTime> previous_base_scan_, previous_base_estimate_;
  Clock::time_point last_output_budget_wait_;
  std::optional<double> next_budget_submission_;
  std::optional<double> last_vrr_scan_slot_;
  PhysicalPresentHistory physical_presents_;
  Clock::time_point cap_idle_begin_, cap_idle_end_;
  bool last_output_was_base_ = false;
  bool last_output_metered_ = false;
  bool last_base_used_optional_slot_ = false, output_queued_ = false;
  bool last_output_displayed_ = false;
  Clock::duration source_period_{};
  pacing::playout::GameCadence game_cadence_;
  DXGI_RATIONAL refresh_rate_{};
  HMONITOR monitor_ = nullptr;
  HWND hwnd_ = nullptr;
  UINT pacing_sync_ = 0;
  bool pacing_tearing_ = false;
  std::optional<DisplayVrrProbe> display_vrr_probe_;
  DisplayVrrSample display_vrr_;
  dynamic_fg::AutoOutputReference auto_output_reference_;
  std::atomic<dynamic_fg::OutputLinkReference> output_link_reference_{};
  std::atomic_uint32_t applied_auto_limit_{0};
  Clock::time_point next_vrr_sample_;
  uint32_t refresh_raw_ = 0;
  int64_t refresh_ordinal_ = 0;
  Clock::time_point refresh_clock_at_;
  std::optional<pacing::exact::Rational> refresh_exact_time_;
  pacing::FixedRefreshClassifier fixed_classifier_;
  pacing::FixedOpportunityClock fixed_clock_;
  pacing::VariableRefresh variable_refresh_;
  std::optional<int64_t> last_fixed_slot_;
  pacing::Picture last_picture_{};
  pacing::SampleHistory base_ready_samples_, base_copy_ready_samples_;
  Clock::duration base_copy_gpu_cost_{};
  BaseDisplayTiming base_display_timing_;
  ReportedBaseTiming reported_base_timing_;
  Clock::duration copy_cost_{}, submit_cost_{}, display_cost_{}, output_period_{};
  PhysicalReturnCadence physical_return_clock_;
  std::array<Clock::duration, 2> post_driver_return_{}, post_meter_return_{};
  // Intake sees the new app sync mode before the physical worker can retire the old epoch.
  static constexpr uint64_t SYNC_DRIVER_CLOCK_BIT = 1ull << 63;
  std::atomic_uint64_t driver_clock_{0};
  bool display_foreground_ = false;
  Clock::duration timer_latency_{};
  uint32_t last_output_ordinal_ = 0;
  WindowStatusDx12 counters_;
  VfgStatusDxgi status_;
  std::optional<DynamicDelivery> dynamic_delivery_;
  VfgOutputLimitDxgi output_limit_, published_output_limit_;
#if defined(NR_NEXUS_DEV_CONTROL)
  WindowResult preparation_ = WindowResult::DISABLED;
  uint32_t present_flags_ = 0;
#endif
  uint64_t generated_presents_ = 0;
  uint32_t last_dynamic_multiplier_ = 0;
  ClosedMode closed_mode_;
  std::array<pacing::SampleHistory, vfg::MAX_OUTPUT_SLOTS> playout_service_cache_;
  std::array<PhasePublicationHistory, vfg::MAX_OUTPUT_SLOTS> phase_publication_cache_;
  uint64_t playout_service_generation_ = 0;
  size_t playout_service_timing_class_ = 0;
};

inline D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES from,
                                        D3D12_RESOURCE_STATES to) noexcept {
  return {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         .StateBefore = from, .StateAfter = to}};
}

inline bool MatchesSurface(const D3D12_RESOURCE_DESC& description, const Surface& surface) noexcept {
  const auto family = fg_ui_composition::FormatFamily(surface.format);
  const bool format_matches = description.Format == surface.format
      || (family != DXGI_FORMAT_UNKNOWN && family == fg_ui_composition::FormatFamily(description.Format));
  return description.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && description.Width == surface.width
      && description.Height == surface.height && description.DepthOrArraySize == 1 && description.MipLevels == 1
      && description.SampleDesc.Count == 1 && format_matches;
}

#if defined(NR_NEXUS_DEV_CONTROL)
struct PhaseWorkTiming {
  uint64_t submit_begin = 0, submit_end = 0, cuda_observed = 0, output_readable = 0, published = 0;
};
#endif

// A pair owns at most one submission per generated phase. The SDK worker
// can fill those slots while the completion worker publishes them in order.
class PhasePublisher {
 public:
  struct Work {
    Worker& worker;
    Batch& batch;
    vfg::Generator& generator;
    vfg::PhaseSubmission submitted;
    uint64_t request_revision;
    bool time_after_base = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    PhaseWorkTiming* timing = nullptr;
#endif
  };

  struct Result {
    vfg::Error error;
    bool completed_phase = false;
  };

  PhasePublisher() : thread_([this](std::stop_token stop) { Run(stop); }) {}

  bool Enqueue(const Work& work) {
    std::unique_lock lock(mutex_);
    if (!result_.error.Ok() || submitted_ == work_.size()) return false;
    if (work.batch.cancelled.load(std::memory_order_acquire)
        && (!work.time_after_base || !work.batch.base_presented.load(std::memory_order_acquire))) return false;
    work_[submitted_++].emplace(work);
    wake_.notify_one();
    return true;
  }

  Result Finish() {
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [&] { return retired_ == submitted_; });
    retired_ = submitted_ = 0;
    return std::exchange(result_, {});
  }

 private:
  static Result Publish(const Work& work) {
    auto& batch = work.batch;
    auto& generator = work.generator;
    const auto& submitted = work.submitted;
    const auto phase = submitted.phase;
    const auto needs_completion = [&] {
      if (!batch.output_closed.load(std::memory_order_acquire) && !batch.cancelled.load(std::memory_order_acquire)) {
        return true;
      }
      if (!work.time_after_base) return false;
      std::shared_lock lock(work.worker.mutex);
      return work.worker.CanTimeClosedPhase(batch, work.request_revision);
    };
    if (!needs_completion()) return {};
    Clock::time_point cuda_complete;
    uint64_t* observed_qpc = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (work.timing != nullptr) observed_qpc = &work.timing->cuda_observed;
#endif
    if (const auto error = generator.WaitForPhaseExport(submitted, &cuda_complete, observed_qpc); !error.Ok()) {
      if (error.status == vfg::Status::OUTPUT_NOT_READY) {
        batch.unavailable_phases.fetch_or(1u << phase, std::memory_order_release);
        work.worker.NotifyOutput();
        return {};
      }
      return {.error = error};
    }
    const auto readable_at = Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (work.timing != nullptr) {
      work.timing->output_readable = xefg_stage_timing::Qpc();
    }
#endif
    if (!needs_completion()) return {};
    auto& progress = batch.phases[phase - 1];
    progress.Enter(ModelStage::PUBLISHING, readable_at);
    std::unique_lock publish(work.worker.mutex);
    const bool live = !batch.cancelled.load(std::memory_order_acquire) && !batch.output_closed.load(std::memory_order_acquire);
    // A normal B acceptance can overtake the first Run. Learn from the
    // completed result once so the next pair has a real measured duration.
    const bool measure_closed = work.time_after_base && work.worker.CanTimeClosedPhase(batch, work.request_revision);
    if (!live && !measure_closed) return {.completed_phase = true};
    if (work.worker.timing_generation == batch.generation && work.worker.request.revision == work.request_revision) {
      const auto published = Clock::now();
      auto& timing = work.worker.Timings(batch);
      timing.phase_publication[phase - 1].Observe(progress, published);
      auto& samples = timing.phase_times[phase - 1];
      const auto cuda = static_cast<size_t>(ModelStage::CUDA);
      const auto publishing = static_cast<size_t>(ModelStage::PUBLISHING);
      const auto submitted_at = progress.entered[cuda].load(std::memory_order_acquire);
      if (submitted_at != Clock::time_point{}) {
        samples[cuda].Record(Milliseconds(cuda_complete - submitted_at));
      }
      samples[publishing].Record(Milliseconds(published - readable_at));
      if (batch.queued_at != Clock::time_point{}) {
        timing.playout_service_times[phase - 1].Record(Milliseconds(published - batch.queued_at));
        if (phase == batch.FirstPhase()) work.worker.RecordFirstService(batch, published);
      }
      if (phase == batch.FirstPhase() && !samples[cuda].Durations().empty()) {
        timing.first_phase_timed = true;
      }
    }
    if (!live) return {.completed_phase = true};
    const auto output = generator.OutputSlot(submitted.output_slot);
    batch.outputs[phase - 1] = {.buffer = output.resource, .footprint = output.footprint};
    batch.ready_values[phase - 1] = submitted.submitted_value;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (work.timing != nullptr) {
      const auto published_qpc = xefg_stage_timing::Qpc();
      batch.ready_qpc[phase - 1] = published_qpc;
      work.timing->published = published_qpc;
    }
#endif
    batch.ready_phases.fetch_or(1u << phase, std::memory_order_release);
    work.worker.wake.notify_all();
    work.worker.NotifyOutput();
    return {.completed_phase = true};
  }

  void Run(std::stop_token stop) {
    SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG completion");
    std::unique_lock lock(mutex_);
    while (wake_.wait(lock, stop, [&] { return retired_ < submitted_; })) {
      auto& entry = work_[retired_];
      if (result_.error.Ok()) {
        lock.unlock();
        const auto published = Publish(*entry);
        lock.lock();
        if (!published.error.Ok()) {
          result_.error = published.error;
        }
        result_.completed_phase |= published.completed_phase;
      }
      entry.reset();
      ++retired_;
      if (retired_ == submitted_) {
        wake_.notify_all();
      }
    }
  }

  std::shared_mutex mutex_;
  std::condition_variable_any wake_;
  std::array<std::optional<Work>, vfg::MAX_OUTPUT_SLOTS> work_;
  size_t submitted_ = 0, retired_ = 0;
  Result result_;
  std::jthread thread_;
};

inline void RunGeneratorWorker(Worker& worker) {
  SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG");
  uint64_t revision = 0;
  std::array<std::shared_ptr<Batch>, vfg::OUTPUT_BANK_COUNT> banks;
  std::shared_ptr<Images> images;
  std::unique_ptr<vfg::Generator> generator;
  uint64_t registered_input = 0;
  PhasePublisher publisher;
  const auto retire = [&] {
    if (generator == nullptr) return;
    {
      std::unique_lock lock(worker.mutex);
      worker.wake.wait(lock, [&] {
        return std::ranges::all_of(banks, [](const auto& batch) {
          return batch == nullptr || batch->output_closed.load(std::memory_order_acquire);
        });
      });
    }
    const auto wait_for_fence = [&](ID3D12Fence* fence, uint64_t value) {
      while (fence->GetCompletedValue() < value) {
        if (SUCCEEDED(fence->SetEventOnCompletion(value, nullptr)) || FAILED(worker.device->GetDeviceRemovedReason())) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    };
    const auto last_read = images->last_d3d_use.load(std::memory_order_acquire);
    if (worker.display_tail != nullptr) {
      while (worker.CompletedDisplayReads() < last_read && SUCCEEDED(worker.device->GetDeviceRemovedReason())) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    } else {
      wait_for_fence(worker.d3d_done.Get(), last_read);
    }
    wait_for_fence(images->model_read_done.Get(), images->last_model_use.load(std::memory_order_acquire));
    wait_for_fence(images->input_ready.Get(), registered_input);
    for (const auto& batch : banks) {
      if (batch && batch->provider_input && !batch->ProviderReadComplete()) {
        wait_for_fence(batch->provider_input.Get(), batch->provider_value);
      }
    }
    registered_input = 0;
    generator.reset();
    images.reset();
    banks = {};
  };
  const auto available_bank = [&]() -> std::optional<uint32_t> {
    for (uint32_t index = 0; index < banks.size(); ++index) {
      const auto& previous = banks[index];
      if (previous == nullptr || worker.CanReuseOutput(*previous)) {
        return index;
      }
    }
    return std::nullopt;
  };
  for (;;) {
    std::unique_lock lock(worker.mutex);
    std::optional<uint32_t> bank;
    while (!worker.stopping && worker.request.revision == revision) {
      while (!worker.jobs.empty() && worker.jobs.front()->cancelled.load(std::memory_order_acquire)) {
        worker.jobs.front()->Finish(true);
        worker.jobs.pop_front();
      }
      if (generator == nullptr || worker.availability != VfgAvailability::READY || worker.jobs.empty()) {
        worker.wake.wait(lock);
      } else if ((bank = available_bank()).has_value()) {
        break;
      } else {
        // A physical read fence can retire between display notifications.
        worker.wake.wait_for(lock, std::chrono::milliseconds(1));
      }
    }
    if (worker.stopping) {
      lock.unlock();
      retire();
      return;
    }
    if (worker.request.revision != revision) {
      const auto request = worker.request;
      revision = request.revision;
      worker.retrying_evaluation = false;
      worker.active_batch.reset();
      lock.unlock();
      retire();
      if (!request.enabled) {
        worker.driver_profile_fps.store(UINT32_MAX, std::memory_order_release);
        continue;
      }
      worker.driver_profile_fps.store(DisplayVrrProbe{}.ReadProcessFrameRateLimit().value_or(UINT32_MAX),
                                      std::memory_order_release);
      // Allocate the D3D view holder first: the generator and its descriptors
      // remain owned by this thread even if a model reload invalidates the view.
      images = std::make_shared<Images>();
      vfg::Error error;
      const auto create = vfg::CreateInfo{.device = worker.device.Get(), .width = request.surface.width,
          .height = request.surface.height, .format = request.surface.GeneratorFormat(),
          .model = request.model, .sdk_root = worker.sdk_directory,
          .graphics_context_device = request.graphics_context ? worker.graphics_context_device.Get() : nullptr};
      bool attached_graphics = false;
      generator = vfg::Generator::Create(create, &error, &attached_graphics);
      auto availability = VfgAvailability::MODEL_LOAD_FAILED;
      if (generator != nullptr && request.surface.IsScRgb()) {
        const auto initialized = images->sc_rgb.emplace().Initialize(worker.device.Get(), request.surface.width, request.surface.height);
        if (FAILED(initialized)) {
          availability = VfgAvailability::EVALUATION_FAILED;
          error = {vfg::Status::D3D12_FAILED, "scRGB codec initialization", initialized};
          generator.reset();
        }
      }
      if (generator != nullptr) {
        for (uint32_t slot = 0; slot < images->inputs.size(); ++slot) {
          const auto input = generator->InputSlot(slot);
          images->inputs[slot] = {.buffer = input.resource, .footprint = input.footprint};
        }
        images->input_ready = generator->InputFence();
        images->image_ready = generator->OutputFence();
        images->packed_on_copy_queue = (!images->sc_rgb && worker.packed_model_done != nullptr);
        images->model_read_done = (images->packed_on_copy_queue ? worker.packed_model_done : worker.model_done);
        images->compositor_ready = images->compositor.Initialize(worker.device.Get(), request.surface.format).result
            == fg_ui_composition::Result::READY;
        availability = VfgAvailability::READY;
      } else if (error.status == vfg::Status::SDK_NOT_INSTALLED || error.status == vfg::Status::SDK_VERSION_MISMATCH
                 || error.status == vfg::Status::SDK_LOAD_FAILED || error.status == vfg::Status::ABI_UNAVAILABLE) {
        availability = VfgAvailability::MISSING_RUNTIME;
      } else if (error.status == vfg::Status::DEVICE_UNSUPPORTED || error.status == vfg::Status::DEVICE_REMOVED) {
        availability = VfgAvailability::UNSUPPORTED_DEVICE;
      }
      lock.lock();
      if (!worker.stopping && worker.request.revision == revision) {
        if (generator != nullptr && request.graphics_context && !attached_graphics) {
          worker.graphics_context_unavailable = true;
          worker.request.graphics_context = false;
        }
        worker.availability = availability;
        worker.runtime_result = static_cast<int32_t>(error.native_code);
        if (generator != nullptr) worker.images = images;
      }
      continue;
    }
    auto handled_batch = std::move(worker.jobs.front());
    worker.jobs.pop_front();
    worker.active_batch = handled_batch;
    banks[*bank] = handled_batch;
    auto& batch = *handled_batch;
    batch.dispatch_at.store(Clock::now(), std::memory_order_release);
    lock.unlock();
    vfg::Error error;
    bool can_retry_evaluation = false;
    bool completed_phase = false;
    bool inputs_retired = true;
    uint64_t lone_first_export = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool tracing = xefg_stage_timing::Enabled();
    const auto* run_trace = (tracing ? &batch.run_trace : nullptr);
    const auto stamp = [&] { return (tracing ? xefg_stage_timing::Qpc() : 0); };
    const auto worker_begin = stamp();
    uint64_t bound_at = 0;
    std::array<PhaseWorkTiming, vfg::MAX_OUTPUT_SLOTS> phase_work{};
    const auto observe_input = [&] {
      if (!tracing || batch.input_ready_qpc.load(std::memory_order_relaxed) != 0) return;
      const auto completed = images->input_ready->GetCompletedValue();
      if (completed >= batch.input_value && completed != UINT64_MAX) {
        batch.input_ready_qpc.store(xefg_stage_timing::Qpc(), std::memory_order_release);
      }
    };
#else
    constexpr const vfg::RunTraceContext* run_trace = nullptr;
#endif
    const auto input_status = worker.WaitForInput(images->input_ready.Get(), batch, &registered_input);
    if (FAILED(input_status)) {
      error = {input_status == DXGI_ERROR_DEVICE_REMOVED ? vfg::Status::DEVICE_REMOVED : vfg::Status::D3D12_FAILED,
               "Wait for VFG input", input_status};
    }
    if (input_status == S_OK) {
      const auto ready_at = Clock::now();
      for (auto phase = batch.FirstPhase(); phase < batch.EndPhase(); ++phase) {
        batch.phases[phase - 1].Enter(ModelStage::INPUT_READY, ready_at);
      }
      worker.NotifyOutput();
    }
    if (input_status == S_OK && !batch.cancelled.load(std::memory_order_acquire)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      observe_input();
#endif
      const uint32_t bank_offset = *bank * vfg::MAX_OUTPUT_SLOTS;
      std::optional<uint32_t> last_output_slot;
      if (batch.EndPhase() - batch.FirstPhase() > 1) {
        last_output_slot = bank_offset + batch.EndPhase() - 2;
      }
      error = generator->BindPair(batch.previous, batch.current, batch.input_value, batch.multiplier, last_output_slot);
#if defined(NR_NEXUS_DEV_CONTROL)
      bound_at = stamp();
#endif
      if (error.Ok() && !batch.cancelled.load(std::memory_order_acquire)) {
        for (auto phase = batch.FirstPhase(); phase < batch.EndPhase(); ++phase) {
          if (batch.cancelled.load(std::memory_order_acquire)
              || (phase != batch.FirstPhase() && batch.output_closed.load(std::memory_order_acquire))) break;
#if defined(NR_NEXUS_DEV_CONTROL)
          auto& work = phase_work[phase - 1];
          work.submit_begin = stamp();
#endif
          batch.phases[phase - 1].Enter(ModelStage::SUBMITTING);
          worker.NotifyOutput();
          bool time_after_base = false;
          if (phase == batch.FirstPhase()) {
            std::shared_lock timing_lock(worker.mutex);
            time_after_base = !worker.Timings(batch).first_phase_timed && worker.timing_generation == batch.generation;
          }
          const auto submitted = generator->SubmitPhase(phase, bank_offset + phase - 1, run_trace);
          if (submitted) {
            lone_first_export = (phase == batch.FirstPhase() ? submitted.submitted_value : 0);
            batch.phases[phase - 1].Enter(ModelStage::CUDA);
            worker.RecordSubmittedPhase(batch, phase, revision);
            worker.NotifyOutput();
          }
#if defined(NR_NEXUS_DEV_CONTROL)
          work.submit_end = stamp();
          if (submitted && tracing) {
            batch.submitted_phases.fetch_or(1u << phase, std::memory_order_release);
          }
#endif
          error = submitted.error;
          if (!submitted) break;
          PhasePublisher::Work export_work{
              .worker = worker, .batch = batch, .generator = *generator, .submitted = submitted,
              .request_revision = revision, .time_after_base = time_after_base,
          };
#if defined(NR_NEXUS_DEV_CONTROL)
          export_work.timing = (tracing ? &work : nullptr);
#endif
          if (!publisher.Enqueue(export_work)) break;
        }
      }
      const auto completion = publisher.Finish();
      completed_phase = completion.completed_phase;
      const auto ended = generator->EndPair(&can_retry_evaluation, completion.error);
      inputs_retired = ended.Ok();
      if (!ended.Ok()) {
        error = ended;
      } else if (error.Ok() && !completion.error.Ok()) {
        error = completion.error;
        can_retry_evaluation = true;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto retired_at = stamp();
#endif
    const auto observed = Clock::now();
    lock.lock();
    if (error.Ok() && lone_first_export != 0 && batch.base_presented.load(std::memory_order_acquire)) {
      completed_phase |= worker.RecordOvertakenExport(batch, revision, lone_first_export,
                                                      images->image_ready->GetCompletedValue(), observed);
    }
    if (worker.timing_generation == batch.generation && worker.calibration_input == batch.input_value) {
      worker.calibration_input.reset();
    }
    if (revision == worker.request.revision) {
      worker.RecordPairResult(batch.generation, error, can_retry_evaluation, completed_phase,
                              batch.variable_timing ? batch.multiplier : 0);
      if (worker.availability != VfgAvailability::READY) {
        worker.CancelQueued();
      } else if (error.status == vfg::Status::OUTPUT_ALLOCATION_FAILED) {
        worker.CancelQueued(true);
      }
    }
    // An uncertain CUDA retirement makes this instance ineligible for any
    // later pair. Its mappings stay with the worker until real teardown.
    batch.Finish(inputs_retired);
    worker.wake.notify_all();
    worker.NotifyOutput();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracing) {
      lock.unlock();
      const auto fence = reinterpret_cast<uintptr_t>(images->input_ready.Get());
      for (auto phase = batch.FirstPhase(); phase < batch.EndPhase(); ++phase) {
        const auto& work = phase_work[phase - 1];
        if (phase != batch.FirstPhase() && work.submit_begin == 0) break;
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgDx12Work", TraceLoggingLevel(5),
            TraceLoggingUInt64(batch.generation, "WindowGeneration"), TraceLoggingUInt64(fence, "InputFence"),
            TraceLoggingBool(batch.first_phase_calibration.load(std::memory_order_acquire), "FirstPhaseCalibration"),
            TraceLoggingBool(images->packed_on_copy_queue, "InputPackedOnCopyQueue"),
            TraceLoggingUInt64(batch.input_value, "InputFenceValue"), TraceLoggingUInt32(phase, "Phase"),
            TraceLoggingUInt64(worker_begin, "WorkerBeginQpc"), TraceLoggingUInt64(bound_at, "BoundAtQpc"),
            TraceLoggingUInt64(batch.input_ready_qpc.load(std::memory_order_relaxed), "InputReadyQpc"),
            TraceLoggingUInt64(work.submit_begin, "SubmitBeginQpc"), TraceLoggingUInt64(work.submit_end, "SubmitEndQpc"),
            TraceLoggingUInt64(work.cuda_observed, "CudaObservedQpc"),
            TraceLoggingUInt64(work.output_readable, "OutputReadableQpc"),
            TraceLoggingBool(false, "OnlinePixelWitnessAvailable"),
            TraceLoggingUInt64(work.published, "PhasePublishedQpc"), TraceLoggingUInt64(retired_at, "RetiredAtQpc"));
      }
    }
#endif
  }
}

inline HRESULT RecordingPool::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue,
                                         ID3D12Fence* display_tail) noexcept {
  queue_ = queue;
  display_tail_ = display_tail;
  auto result = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
  if (FAILED(result)) return result;
  const auto description = queue->GetDesc();
  const auto initialize = [&](Recording& recording) {
    auto created = device->CreateCommandAllocator(description.Type, IID_PPV_ARGS(&recording.allocator));
    if (FAILED(created)) return created;
    created = device->CreateCommandList(description.NodeMask, description.Type,
                                        recording.allocator.Get(), nullptr, IID_PPV_ARGS(&recording.commands));
    if (FAILED(created)) return created;
    MarkCameraNeutralCommandsDx12(recording.commands.Get());
    return recording.commands->Close();
  };
  for (auto& recording : recordings_) {
    result = initialize(recording);
    if (FAILED(result)) return result;
  }
  if (display_tail_ != nullptr) {
    for (auto& recording : recovery_recordings_) {
      recording.recovery = true;
      result = initialize(recording);
      if (FAILED(result)) return result;
    }
  }
  return S_OK;
}

inline HRESULT Window::Initialize(ID3D12CommandQueue* queue, IDXGISwapChain4* chain, DXGI_COLOR_SPACE_TYPE space,
                                  const wchar_t* sdk_directory, void (*run_worker)(Worker&),
                                  ID3D12CommandQueue* input_queue, ID3D12Fence* display_tail,
                                  ID3D12CommandQueue* meter_queue, ID3D12Device* graphics_context_device,
                                  std::shared_ptr<sl_output::Session> session) {
  if (queue == nullptr || chain == nullptr || settings_ == nullptr) return E_INVALIDARG;
  auto worker = std::make_shared<Worker>();
  worker->input_arrived.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (worker->input_arrived == nullptr) return HRESULT_FROM_WIN32(GetLastError());
  worker->input_cancelled.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (worker->input_cancelled == nullptr) return HRESULT_FROM_WIN32(GetLastError());
  worker->output_changed.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (worker->output_changed == nullptr) return HRESULT_FROM_WIN32(GetLastError());
  auto result = queue->GetDevice(IID_PPV_ARGS(&worker->device));
  if (FAILED(result)) return result;
  worker->graphics_context_device = graphics_context_device;
  result = display_recordings_.Initialize(worker->device.Get(), queue, display_tail);
  if (FAILED(result)) return result;
  worker->d3d_done = display_recordings_.Fence();
  // Both fences use the same sequence of commands on this physical queue.
  worker->display_tail = display_tail;
  input_queue_ = (input_queue != nullptr ? input_queue : queue);
  result = model_recordings_.Initialize(worker->device.Get(), input_queue_.Get());
  if (FAILED(result)) return result;
  worker->model_done = model_recordings_.Fence();
  if (display_tail != nullptr) {
    // Async snapshots are immutable COMMON textures until our own read fence
    // retires. Upload packed SDR/HDR10 inputs without contending for the
    // graphics queue used for the complete B. scRGB needs the shader path.
    const D3D12_COMMAND_QUEUE_DESC copy_queue{.Type = D3D12_COMMAND_LIST_TYPE_COPY,
                                             .NodeMask = input_queue_->GetDesc().NodeMask};
    if (SUCCEEDED(worker->device->CreateCommandQueue(&copy_queue, IID_PPV_ARGS(&packed_input_queue_)))) {
      if (SUCCEEDED(packed_model_recordings_.emplace().Initialize(worker->device.Get(), packed_input_queue_.Get()))) {
        worker->packed_model_done = packed_model_recordings_->Fence();
      } else {
        packed_model_recordings_.reset();
        packed_input_queue_.Reset();
      }
    }
  }
  if (sdk_directory != nullptr) worker->sdk_directory = sdk_directory;
  chain_ = chain;
  queue_ = queue;
  if (session != nullptr) {
    streamline_ = std::make_unique<StreamlineOutput>();
    auto& output = *streamline_;
    output.session = std::move(session);
    output.startup = settings_().multiplier;
    const auto maximum = output.session->host.MaximumInterpolations();
    output.maximum = maximum == 0 ? static_cast<uint32_t>(output.images.size())
                                 : std::min(maximum, static_cast<uint32_t>(output.images.size()));
  }
  meter_queue_ = meter_queue;
  timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_MODIFY_STATE | SYNCHRONIZE));
  worker_ = worker;
  chain_->GetHwnd(&hwnd_);
  if (ConfigureSurface(space, true) != WindowResult::READY) return E_FAIL;
  source_knots_.reserve(pacing::MAX_SLOTS + 1);
  // The caller pins this module before publication. A stalled CUDA stream
  // can retain its private operands after the game has released the HWND.
  std::thread([worker = std::move(worker), run_worker] {
    try {
      if (run_worker != nullptr) {
        run_worker(*worker);
      } else {
        RunGeneratorWorker(*worker);
      }
    } catch (...) {
      std::unique_lock lock(worker->mutex);
      worker->availability = VfgAvailability::MODEL_LOAD_FAILED;
      worker->runtime_result = E_FAIL;
      worker->wake.notify_all();
    }
  }).detach();
  return S_OK;
}

inline Window::~Window() {
  if (worker_ == nullptr) return;
  // Invalidate generation even if the subsequent D3D tail signal fails.
  // SubmitRecording reserves its read lease before executing the work.
  worker_->Stop();
  BeginResize();
  if (FAILED(static_cast<HRESULT>(counters_.sdk_return_code)) && SUCCEEDED(worker_->device->GetDeviceRemovedReason())) {
    if (!streamline_ || !streamline_->display_drained) display_recordings_.AbandonInFlight();
    model_recordings_.AbandonInFlight();
    if (packed_model_recordings_) packed_model_recordings_->AbandonInFlight();
    if (streamline_ && streamline_->pending_reads) {
      // Keep the provider's command operands alive. Only a proven queue
      // tail permits another acquisition to finish draining the SL reads.
      auto* output = streamline_.release();
      if (output->display_drained && output->owns_session) {
        chain_.Reset();
        // Native DX12 supplies the unwrapped game device. A private bridge
        // already owns its output queue's device without a graphics context.
        output->retirement_device = (worker_->graphics_context_device
            ? worker_->graphics_context_device : worker_->device);
        StreamlineOutput* empty = nullptr;
        retiring_streamline_.compare_exchange_strong(empty, output);
      }
    }
  }
}

inline void Window::TryRetireStreamline(ID3D12Device* device) noexcept {
  auto* output = retiring_streamline_.exchange(nullptr);
  if (!output) return;
  if (device && output->retirement_device.Get() == device && SUCCEEDED(device->GetDeviceRemovedReason())
      && SUCCEEDED(output->WaitForInputs(true))) {
    delete output;
    return;
  }
  StreamlineOutput* empty = nullptr;
  retiring_streamline_.compare_exchange_strong(empty, output);
}

inline void RecordingPool::AbandonInFlight() noexcept {
  // A failed queue tail cannot make a submitted D3D list safe to destroy.
  const auto abandon = [](Recording& recording) {
    recording.allocator.Detach();
    recording.commands.Detach();
    recording.source.Detach();
    if (recording.submitted) {
      // An unprovable read must also keep the Bridge writer's lease busy.
      recording.bridge_clean_read.Detach();
#if defined(NR_NEXUS_DEV_CONTROL)
      // A query heap/readback used by this unresolved list has the same lifetime.
      recording.output_sample.AbandonInFlight();
#endif
    }
    recording.destination.Detach();
    recording.gui_source.Detach();
    recording.gui_destination.Detach();
    recording.gui_binding.layer.Detach();
    recording.gui_binding.shader_views.Detach();
    recording.gui_binding.render_targets.Detach();
    recording.gui_binding.destination.Detach();
    recording.gui_binding.pipeline.Detach();
    recording.gui_binding.root.Detach();
    if (recording.color_binding.recorded) {
      recording.color_binding.AbandonInFlight();
    }
  };
  for (auto& recording : recordings_) abandon(recording);
  for (auto& recording : recovery_recordings_) abandon(recording);
}

inline Recording* RecordingPool::Start(bool nonblocking, HRESULT* result, bool async_base) noexcept {
  // After a failed display seal, only B may attempt recovery. Model copies
  // and the direct (non-async) presenter keep their ordinary receipt contract.
  if (display_tail_ != nullptr && FAILED(seal_error_) && !async_base) {
    *result = seal_error_;
    return nullptr;
  }
  *result = Seal();
  const bool recovery = FAILED(*result) && async_base && display_tail_ != nullptr;
  if (FAILED(*result) && !recovery) return nullptr;
  const auto retirement_value = [](const Recording& recording) {
    return recording.submitted && recording.completion == nullptr ? UINT64_MAX : recording.value;
  };
  auto* slot = recovery ? std::addressof(*std::ranges::min_element(recovery_recordings_, {}, retirement_value))
                        : std::addressof(*std::ranges::min_element(recordings_, {}, retirement_value));
  if (retirement_value(*slot) == UINT64_MAX) return nullptr;
  auto* fence = (slot->completion != nullptr ? slot->completion : fence_.Get());
  auto completed = fence->GetCompletedValue();
  if (completed == UINT64_MAX) {
    *result = DXGI_ERROR_DEVICE_REMOVED;
    return nullptr;
  }
  if (slot->value > completed) {
    if (nonblocking) {
      *result = DXGI_ERROR_WAS_STILL_DRAWING;
      return nullptr;
    }
    *result = fence->SetEventOnCompletion(slot->value, nullptr);
    if (FAILED(*result)) return nullptr;
    completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
      *result = DXGI_ERROR_DEVICE_REMOVED;
      return nullptr;
    }
  }
  slot->RetireViews();
  *result = slot->allocator->Reset();
  if (FAILED(*result)) return nullptr;
  *result = slot->commands->Reset(slot->allocator.Get(), nullptr);
  return (SUCCEEDED(*result) ? slot : nullptr);
}

inline HRESULT RecordingPool::Seal() noexcept {
  if (unsealed_ == nullptr && SUCCEEDED(seal_error_)) return S_OK;
  seal_error_ = queue_->Signal(fence_.Get(), value_);
  if (SUCCEEDED(seal_error_) && unsealed_ != nullptr) {
    unsealed_->CommitSubmitted(fence_.Get(), value_);
    unsealed_ = nullptr;
  }
  return seal_error_;
}

inline HRESULT RecordingPool::SealProviderRead(Batch& batch, Images& images) noexcept {
  // The proxy reads CUDA's actual output bank. Reserve a queue point newer
  // than B before the worker can close this batch, including on a busy flip.
  // AsyncWindow already signals a common display tail after each group.
  const auto read = ++value_;
  batch.last_display_read.store(read, std::memory_order_release);
  images.last_d3d_use.store(read, std::memory_order_release);
  if (!display_tail_) seal_error_ = queue_->Signal(fence_.Get(), read);
  return seal_error_;
}

inline HRESULT RecordingPool::Submit(Recording* recording, Clock::time_point deadline) noexcept {
  const auto close = recording->commands->Close();
#if defined(NR_NEXUS_DEV_CONTROL)
  if (recording->trace_output) recording->close_end_qpc = xefg_stage_timing::Qpc();
#endif
  const bool expired = deadline != Clock::time_point{} && Clock::now() >= deadline;
  if (FAILED(close) || expired) {
    recording->gui_binding.DiscardRecording();
    recording->color_binding.DiscardRecording();
    return (FAILED(close) ? close : S_FALSE);
  }
  // Reserve the lease before Execute. A later signal on either fence must
  // come from this queue after the read it proves.
  recording->value = ++value_;
  for (auto* lease : {recording->last_use, recording->last_image_read}) {
    if (lease != nullptr) {
      lease->store(recording->value, std::memory_order_release);
    }
  }
  ID3D12CommandList* commands = recording->commands.Get();
#if defined(NR_NEXUS_DEV_CONTROL)
  if (recording->trace_output) recording->execute_qpc = xefg_stage_timing::Qpc();
#endif
  queue_->ExecuteCommandLists(1, &commands);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (recording->trace_output) {
    recording->executed_qpc = xefg_stage_timing::Qpc();
    recording->output_sample.RecordCpu(recording->execute_qpc, recording->executed_qpc);
  }
#endif
  recording->submitted = true;
  if (recording->recovery) return S_OK;
  unsealed_ = recording;
  return Seal();
}

inline void RecordingPool::CommitDisplayTail(uint64_t value) noexcept {
  if (unsealed_ != nullptr) {
    unsealed_->CommitSubmitted(display_tail_.Get(), value);
    unsealed_ = nullptr;
  }
  for (auto& recording : recovery_recordings_) {
    if (recording.submitted && recording.completion == nullptr) {
      recording.CommitSubmitted(display_tail_.Get(), value);
    }
  }
}

inline HRESULT RecordingPool::SignalDisplayTail(uint64_t* value) noexcept {
  *value = ++value_;
  const auto result = queue_->Signal(display_tail_.Get(), *value);
  if (SUCCEEDED(result)) CommitDisplayTail(*value);
  return result;
}

inline HRESULT RecordingPool::Drain(bool external_reads) noexcept {
  HRESULT result = S_OK;
  if (display_tail_ != nullptr) {
    const auto completed = display_tail_->GetCompletedValue();
    if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    if (completed >= value_ && !external_reads) {
      CommitDisplayTail(value_);
    } else {
      uint64_t value = 0;
      result = SignalDisplayTail(&value);
      if (SUCCEEDED(result)) {
        result = external_reads ? WaitForStreamlineRead(display_tail_.Get(), value)
                                : display_tail_->SetEventOnCompletion(value, nullptr);
      }
    }
  } else {
    result = Seal();
    if (SUCCEEDED(result) && external_reads) result = queue_->Signal(fence_.Get(), ++value_);
    if (SUCCEEDED(result) && external_reads) {
      result = WaitForStreamlineRead(fence_.Get(), value_);
    } else if (SUCCEEDED(result) && fence_->GetCompletedValue() < value_) {
      result = fence_->SetEventOnCompletion(value_, nullptr);
    }
  }
  if (FAILED(result)) return result;
  for (auto& recording : recordings_) {
    recording.RetireViews();
  }
  for (auto& recording : recovery_recordings_) recording.RetireViews();
  return S_OK;
}

inline void RecordingPool::RetireCompleted() noexcept {
  if (fence_ == nullptr) return;
  const auto completed = fence_->GetCompletedValue();
  if (completed == UINT64_MAX) return;
  for (auto& recording : recordings_) {
    if (&recording != unsealed_ && recording.value <= completed) {
      recording.RetireViews();
    }
  }
}

inline HRESULT Window::CopyToBackbuffer(ID3D12Resource* texture, D3D12_RESOURCE_STATES state,
                                        const SharedImage* image, ID3D12Resource* ui, bool nonblocking,
                                        uint32_t* destination_index, uint64_t* last_read,
                                        Clock::time_point deadline, ID3D12Resource* staged) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool tracing = xefg_stage_timing::Enabled();
  const auto stamp = [tracing]() -> uint64_t { return tracing ? xefg_stage_timing::Qpc() : 0; };
  const auto entry_qpc = stamp();
#endif
  ComPtr<ID3D12Resource> backbuffer = staged;
  HRESULT result = S_OK;
  if (staged == nullptr) {
    *destination_index = chain_->GetCurrentBackBufferIndex();
    result = chain_->GetBuffer(*destination_index, IID_PPV_ARGS(&backbuffer));
    if (FAILED(result)) return result;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto buffer_qpc = stamp();
#endif
  if (texture != nullptr && !MatchesSurface(texture->GetDesc(), surface_)) return E_INVALIDARG;
  const bool async_base = image == nullptr && pending_->async_intake;
  auto* recording = display_recordings_.Start(nonblocking, &result, async_base);
  if (recording == nullptr) return result;
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto slot_qpc = stamp();
  recording->trace_output = tracing;
  if (tracing) {
    recording->trace_epoch = pending_->source.epoch;
    recording->trace_source = pending_->source.sequence;
  }
  auto* gpu = (tracing ? &recording->output_sample : nullptr);
  if (gpu != nullptr) {
    gpu->Start(worker_->device.Get(), queue_.Get(),
               {.group = xefg_stage_timing::VFG_OUTPUT_COPY_GROUP, .epoch = pending_->source.epoch,
                .sequence = pending_->source.sequence, .color_version = pending_->source.color_version}, 3);
    gpu->Mark(recording->commands.Get(), 0);
  }
  const auto probe_qpc = stamp();
#endif
  recording->destination = std::move(backbuffer);
  if (image != nullptr) {
    recording->images = pending_->images;
    recording->batch = pending_->batch;
    recording->last_use = &recording->images->last_d3d_use;
    recording->last_image_read = &recording->batch->last_display_read;
    recording->source = image->buffer;
  } else {
    recording->source = texture;
  }
  if (image != nullptr && recording->images->sc_rgb.has_value()) {
    const auto unpacked = recording->images->sc_rgb->RecordUnpack(recording->commands.Get(), recording->destination.Get(),
        D3D12_RESOURCE_STATE_PRESENT, image->buffer.Get(), image->footprint, &recording->color_binding);
    if (FAILED(unpacked)) {
      recording->commands->Close();
      return unpacked;
    }
  } else {
    const auto source_state = (image != nullptr ? D3D12_RESOURCE_STATE_COMMON : state);
    const bool shared_read = source_state == D3D12_RESOURCE_STATE_COMMON
        && (recording->source->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0;
    const std::array before{
        Transition(recording->destination.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST),
        Transition(recording->source.Get(), source_state, D3D12_RESOURCE_STATE_COPY_SOURCE)};
    // Immutable intake snapshots can be read on both queues. The COPY_SOURCE
    // access promotes from COMMON without an exclusive state transition.
    const auto barriers = (shared_read ? 1u : static_cast<UINT>(before.size()));
    recording->commands->ResourceBarrier(barriers, before.data());
    if (image != nullptr) {
      const D3D12_TEXTURE_COPY_LOCATION source{
          .pResource = image->buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = image->footprint};
      const D3D12_TEXTURE_COPY_LOCATION destination{
          .pResource = recording->destination.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
      recording->commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    } else {
      recording->commands->CopyResource(recording->destination.Get(), recording->source.Get());
    }
    const std::array after{
        Transition(recording->destination.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT),
        Transition(recording->source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, source_state)};
    recording->commands->ResourceBarrier(barriers, after.data());
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (gpu != nullptr) gpu->Mark(recording->commands.Get(), 1);
  const auto color_qpc = stamp();
#endif
  if (ui != nullptr) {
    auto& compositor = pending_->images->compositor;
    const auto descriptors = compositor.PrepareOwnedFfxDescriptors(&recording->gui_binding, ui);
    const auto composition = (descriptors.result != fg_ui_composition::Result::READY ? descriptors
        : compositor.RecordGeneratedForOwnedFfx({
        .commands = recording->commands.Get(), .destination = recording->destination.Get(),
        .layer = ui, .layer_state = D3D12_RESOURCE_STATE_COMMON, .layer_view_format = ui->GetDesc().Format,
        .destination_rect = {.width = surface_.width, .height = surface_.height}},
        worker_->device.Get(), &recording->gui_binding));
    if (composition.result != fg_ui_composition::Result::RECORDED) {
      recording->commands->Close();
      recording->gui_binding.DiscardRecording();
      recording->color_binding.DiscardRecording();
      return E_FAIL;
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto gui_qpc = stamp();
  if (gpu != nullptr) {
    gpu->Mark(recording->commands.Get(), 2);
    gpu->Resolve(recording->commands.Get());
  }
  const auto close_qpc = stamp();
#endif
  result = display_recordings_.Submit(recording, deadline);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (tracing) {
    const auto sealed_qpc = stamp();
    const auto phase = (image != nullptr ? static_cast<uint32_t>(image - pending_->batch->outputs.data()) + 1 : 0u);
    TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgOutputPrepare", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
        TraceLoggingUInt64(pending_->source.epoch, "SourceEpoch"), TraceLoggingUInt64(pending_->source.sequence, "SourceSequence"),
        TraceLoggingUInt32(phase, "Phase"), TraceLoggingBool(ui != nullptr, "HasGui"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(recording->completion), "CopyFence"),
        TraceLoggingUInt64(recording->value, "CopyFenceValue"), TraceLoggingInt32(result, "HResult"),
        TraceLoggingBool(recording->submitted, "Executed"), TraceLoggingUInt64(pending_->decision_begin_qpc, "DecisionBeginQpc"),
        TraceLoggingUInt64(pending_->decision_end_qpc, "DecisionEndQpc"), TraceLoggingUInt64(entry_qpc, "EntryQpc"),
        TraceLoggingUInt64(buffer_qpc, "BufferAcquiredQpc"), TraceLoggingUInt64(slot_qpc, "RecordingAcquiredQpc"),
        TraceLoggingUInt64(probe_qpc, "ProbeSetupEndQpc"), TraceLoggingUInt64(color_qpc, "ColorRecordedQpc"),
        TraceLoggingUInt64(gui_qpc, "GuiRecordedQpc"), TraceLoggingUInt64(close_qpc, "CloseBeginQpc"),
        TraceLoggingUInt64(recording->close_end_qpc, "CloseEndQpc"), TraceLoggingUInt64(recording->execute_qpc, "ExecuteBeginQpc"),
        TraceLoggingUInt64(recording->executed_qpc, "ExecuteEndQpc"), TraceLoggingUInt64(sealed_qpc, "SubmitEndQpc"));
  }
#endif
  // ExecuteCommandLists can succeed before its fence signal fails. Retain
  // that read and invalidate any previous copy of the physical buffer then too.
  if (recording->submitted && staged == nullptr) {
    pending_->copied_to.reset();
    pending_->generated_copy.reset();
    // The copy and the ensuing physical Present are ordered on the same
    // queue. The async owner publishes their independent tail after Present.
    if (async_base && FAILED(result)) return S_OK;
  }
  if (result == S_OK && recording->completion == display_recordings_.Fence()) {
    *last_read = recording->value;
  }
  return result;
}

inline void Window::ResetHistory() noexcept {
  if (pending_.has_value()) {
    CloseInterpolation(*pending_, InterpolationEnd::NO_SLOT);
  }
  history_.reset();
  previous_base_scan_.reset();
  source_knots_.clear();
  source_to_output_.reset();
  source_to_output_sample_ = 0;
  source_to_output_from_scan_ = false;
  queued_snapshot_ready_.reset();
  last_picture_ = {};
  armed_base_ = 0;
  armed_display_copy_ = 0;
  AdvancePacingEpoch();
  source_period_ = {};
  game_cadence_ = {};
  accepted_base_readiness_ = {};
  base_ready_samples_ = {};
  base_copy_ready_samples_ = {};
  base_copy_gpu_cost_ = {};
  base_display_timing_ = {};
  call_to_scan_ = {};
  reported_base_timing_ = {};
  display_cost_ = {};
  generated_presents_ = 0;
  last_dynamic_multiplier_ = 0;
  closed_mode_ = {};
  ++generation_;
  ++counters_.reset_dispatches;
}

inline void Window::ApplySettings(Settings settings, bool ordered_run) noexcept {
  if (current_settings_.enabled != settings.enabled || current_settings_.model != settings.model
      || (!ordered_run && current_settings_.multiplier != settings.multiplier)) {
    ResetHistory();
  }
  if (current_settings_.output_fps != settings.output_fps) {
    AdvancePacingEpoch();
  }
  if (current_settings_.prefer_driver_pacing != settings.prefer_driver_pacing) {
    std::scoped_lock lock(flip_mutex_);
    ResetFlipMeterLocked();
    if (settings.prefer_driver_pacing && meter_queue_ != nullptr) {
      flip_meter_.Prepare();
    }
  }
  current_settings_ = settings;
}

inline bool Window::ApplyModelSettings(Settings settings, const SourceRun& run) noexcept {
  const bool fixed_two = (run.admission != 0 ? run.fixed_two_at_admission && run.Multiplier(settings) == vfg::MIN_MULTIPLIER
                                              : !settings.dynamic.enabled && settings.multiplier == vfg::MIN_MULTIPLIER);
  settings.output_fps = 0;
  settings.prefer_driver_pacing = false;
  settings.dynamic = {};
  const bool changed = model_settings_.enabled != settings.enabled || model_settings_.model != settings.model
      || (run.multiplier == 0 && model_settings_.multiplier != settings.multiplier);
  const bool admit = settings.enabled && surface_.SupportsInterpolation();
  std::unique_lock lock(worker_->mutex);
  const bool graphics_context = admit && fixed_two && worker_->graphics_context_device != nullptr
      && !worker_->graphics_context_unavailable;
  const bool same_model = (admit && worker_->request.enabled && worker_->request.surface == surface_
                           && worker_->request.model == settings.model);
  const bool context_change = same_model && worker_->request.graphics_context != graphics_context;
  if (context_change) {
    const auto has_unclosed_output = [](const auto& batch) {
      return batch != nullptr && !batch->output_closed.load(std::memory_order_acquire)
          && !batch->cancelled.load(std::memory_order_acquire);
    };
    // Changing CUDA scheduling leaves the active pair's accepted source and
    // model contract intact. Keep its old revision until those pictures close.
    if (has_unclosed_output(worker_->active_batch)
        || std::ranges::any_of(worker_->jobs, has_unclosed_output)) return false;
  }
  const bool request_changed = (worker_->request.enabled != admit || (admit && (!same_model || context_change)));
  if (changed) {
    worker_->CancelBatches();
    model_history_.reset();
    ++model_generation_;
  }
  model_settings_ = settings;
  if (changed || request_changed) {
    worker_->ResetPhaseTiming(model_generation_);
  }
  if (request_changed) {
    worker_->CancelBatches();
    model_history_.reset();
    worker_->refused_dynamic_multipliers = 0;
    worker_->request = {.revision = worker_->request.revision + 1, .surface = surface_,
                        .model = settings.model, .enabled = admit, .graphics_context = graphics_context};
    worker_->availability = (admit ? VfgAvailability::WARMING : VfgAvailability::DISABLED);
    worker_->runtime_result = 0;
    worker_->images.reset();
  }
  if (changed || worker_->availability == VfgAvailability::WARMING) {
    worker_->wake.notify_all();
  }
  return true;
}

inline void Window::PublishStatus() noexcept {
  auto status = status_;
  status.generation = generation_;
  status.multiplier = last_dynamic_multiplier_ != 0 ? last_dynamic_multiplier_ : current_settings_.multiplier;
  status.model = current_settings_.model;
  status.generated_presents = generated_presents_;
  if (streamline_) {
    auto& output = *streamline_;
    dlss_mfg::LiveRateStatus rate;
    {
      std::scoped_lock lock(output.rate_mutex);
      rate = output.rate.status;
    }
    if (rate.delivered != 0) status.multiplier = rate.delivered;
    output.status.rate = rate;
    if (output.published_rate != rate
        && SUCCEEDED(chain_->SetPrivateData(dlss_mfg::LIVE_RATE_DXGI, sizeof(rate), &rate))) {
      output.published_rate = rate;
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  status.present_flags = present_flags_;
  status.preparation = preparation_;
  status.prepared_sources = counters_.prepared_sources;
  status.scheduled_pairs = counters_.generated_dispatches;
#endif
  {
    std::shared_lock lock(worker_->mutex);
    status.availability = worker_->availability;
    status.runtime_result = worker_->runtime_result;
    if (!current_settings_.dynamic.enabled && status.availability == VfgAvailability::READY
        && presented_model_generation_ != 0 && worker_->AllocationRefused(presented_model_generation_)) {
      status.availability = VfgAvailability::EVALUATION_FAILED;
      status.runtime_result = worker_->output_allocation_result;
    }
  }
  if (streamline_ && !streamline_->surface_supported) {
    status.availability = surface_.IsScRgb() || !surface_.SupportsInterpolation()
        ? VfgAvailability::UNSUPPORTED_COLOR : VfgAvailability::DISABLED;
    status.runtime_result = DXGI_ERROR_UNSUPPORTED;
  } else if (current_settings_.enabled && !surface_.SupportsInterpolation()) {
    status.availability = VfgAvailability::UNSUPPORTED_COLOR;
  }
  if (status_ != status) {
    if (SUCCEEDED(chain_->SetPrivateData(NVIDIA_VFG_STATUS_DXGI, sizeof(status), &status))) {
      status_ = status;
    }
  }
  if (output_limit_ != published_output_limit_
      && SUCCEEDED(chain_->SetPrivateData(NVIDIA_VFG_OUTPUT_LIMIT_DXGI, sizeof(output_limit_), &output_limit_))) {
    published_output_limit_ = output_limit_;
  }
  const VfgPacingDxgi pacing{.generation = generation_, .owner = pacing_owner_};
  // Vulkan reads the completed group through the writer. Updating separate
  // DXGI private-data entries cannot provide an atomic cross-thread view.
  if (streamline_) {
    streamline_->status.model = status;
    streamline_->status.pacing = pacing;
  }
  if (published_pacing_ != pacing && SUCCEEDED(chain_->SetPrivateData(NVIDIA_VFG_PACING_DXGI, sizeof(pacing), &pacing))) {
    published_pacing_ = pacing;
  }
}

inline void Window::WaitForTarget(Clock::time_point target, const Backpressure* backpressure, uint64_t display_copy) noexcept {
  if (target <= Clock::now()) return;
  const auto changed = worker_->output_changed.get();
  if (pending_ && pending_->base_readiness.Pending()
      && pending_->base_readiness.value != armed_base_) {
    auto& base = pending_->base_readiness;
    if (SUCCEEDED(base.fence->SetEventOnCompletion(base.value, changed))) {
      armed_base_ = base.value;
    }
  }
  if (pending_ && pending_->copied_to && pending_->base_readiness.display_ready == Clock::time_point{}) {
    display_copy = pending_->base_readiness.display_copy;
  }
  if (display_copy != 0 && display_copy != armed_display_copy_) {
    if (SUCCEEDED(worker_->d3d_done->SetEventOnCompletion(display_copy, changed))) {
      armed_display_copy_ = display_copy;
    } else {
      target = std::min(target, Clock::now() + std::chrono::milliseconds(1));
    }
  }
  if (backpressure != nullptr) {
    const auto* next = backpressure->queued_base.load(std::memory_order_acquire);
    if (next != nullptr && next->value != armed_snapshot_
        && SUCCEEDED(backpressure->snapshots->SetEventOnCompletion(next->value, changed))) {
      armed_snapshot_ = next->value;
    }
  }
  // Registering the queue notifications also spends this offer's time.
  const auto remaining = target - Clock::now();
  if (remaining <= Clock::duration::zero()) return;
  const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
  LARGE_INTEGER due{};
  due.QuadPart = -std::max(int64_t{1}, nanoseconds / 100);
  if (timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) {
    const HANDLE events[]{changed, timer_.get()};
    const auto result = WaitForMultipleObjects(2, events, FALSE, INFINITE);
    if (result == WAIT_OBJECT_0 + 1) {
      MeasureDuration(Clock::now() - target, &timer_latency_);
    }
    if (result != WAIT_FAILED) return;
  }
  const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
  if (WaitForSingleObject(changed, static_cast<DWORD>(std::min<int64_t>(milliseconds, INFINITE - 1))) == WAIT_TIMEOUT) {
    MeasureDuration(Clock::now() - target, &timer_latency_);
  }
}

inline Clock::duration Window::SyncReturnReference(UINT sync) const noexcept {
  if (sync != 1 || refresh_rate_.Numerator == 0 || refresh_rate_.Denominator == 0) return {};
  return std::chrono::round<Clock::duration>(std::chrono::duration<double>(
      static_cast<double>(refresh_rate_.Denominator) / refresh_rate_.Numerator));
}

inline uint32_t Window::DriverProbeFps(UINT sync, UINT flags) const noexcept {
  if (!display_foreground_ || !SupportsDriverReturnClock(sync, (flags & DXGI_PRESENT_ALLOW_TEARING) != 0)) return 0;
  const auto hint = worker_->DriverProfile().value_or(0);
  if (!hint || (current_settings_.output_fps && hint >= current_settings_.output_fps)) return 0;
  if (sync == 1) {
    // A confirmed fixed grid keeps the existing fixed-slot scheduler.
    const auto refresh = SyncReturnReference(sync);
    if (fixed_clock_.IsValid() || refresh == Clock::duration{}
        || PhysicalReturnCadence::Tolerance(PhysicalReturnCadence::Period(hint), refresh) == Clock::duration{}) return 0;
  }
  return hint;
}

inline void Window::PublishDriverClock(uint32_t fps) noexcept {
  const auto previous = driver_clock_.load(std::memory_order_relaxed);
  const auto sync_bit = (fps && pacing_sync_ == 1 ? SYNC_DRIVER_CLOCK_BIT : 0ull);
  if (static_cast<uint32_t>(previous) == fps && (previous & SYNC_DRIVER_CLOCK_BIT) == sync_bit) return;
  // Receipts in distinct pacing regimes are not interchangeable. Preserve
  // the admitted B and real physical-call ledger; retire only soft estimates.
  queued_snapshot_ready_.reset();
  submit_cost_ = {};
  post_driver_return_ = {};
  post_meter_return_ = {};
  call_to_scan_ = {};
  base_display_timing_ = {};
  reported_base_timing_ = {};
  display_cost_ = {};
  const auto epoch = (((previous & ~SYNC_DRIVER_CLOCK_BIT) >> 32) + 1) << 32;
  const auto token = (epoch & ~SYNC_DRIVER_CLOCK_BIT) | sync_bit | fps;
  driver_clock_.store(token, std::memory_order_release);
}

inline void Window::ResetFlipMeterLocked() noexcept {
  if (flip_meter_.NeedsReset()) flip_meter_.Reset(meter_queue_.Get());
  if (pending_ && pending_->flip_plan) {
    pending_->flip_plan.reset();
    pending_->flip_meter_refused = true;
  }
  flip_first_ordinal_ = 0;
  flip_first_report_tail_ = {};
  pacing_owner_ = PacingOwner::UNCONFIRMED;
}

inline void Window::AdvancePacingEpoch() noexcept {
  if (flip_meter_.NeedsReset() || pacing_owner_ != PacingOwner::UNCONFIRMED) {
    std::scoped_lock lock(flip_mutex_);
    ResetFlipMeterLocked();
  }
  ++pacing_epoch_;
  physical_return_clock_ = {};
  post_driver_return_ = {};
  PublishDriverClock(0);
}

inline void Window::ResetDisplayClock() noexcept {
  auto_output_reference_ = {};
  output_link_reference_.store({}, std::memory_order_release);
  applied_auto_limit_.store(0, std::memory_order_release);
  base_display_timing_ = {};
  call_to_scan_ = {};
  reported_base_timing_ = {};
  last_vrr_scan_slot_.reset();
  source_to_output_.reset();
  previous_base_scan_.reset();
  display_vrr_ = {};
  next_vrr_sample_ = {};
  source_to_output_sample_ = 0;
  source_to_output_from_scan_ = false;
  last_output_displayed_ = false;
  fixed_clock_ = {};
  last_fixed_slot_.reset();
  refresh_raw_ = 0;
  refresh_ordinal_ = 0;
  refresh_clock_at_ = {};
  refresh_exact_time_.reset();
  refresh_rate_ = {};
  flip_target_.reset();
  cap_idle_begin_ = {};
  cap_idle_end_ = {};
  AdvancePacingEpoch();
  monitor_ = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
  double seed_ms = 0.;
  ComPtr<IDXGIOutput> output;
  DXGI_OUTPUT_DESC monitor{};
  const bool described = SUCCEEDED(chain_->GetContainingOutput(&output)) && SUCCEEDED(output->GetDesc(&monitor));
  if (!described && monitor_ != nullptr) {
    MONITORINFOEXW fallback{};
    fallback.cbSize = sizeof(fallback);
    if (GetMonitorInfoW(monitor_, reinterpret_cast<MONITORINFO*>(&fallback))) {
      std::ranges::copy(fallback.szDevice, monitor.DeviceName);
    }
  }
  if (monitor.DeviceName[0] != L'\0') {
    bool ambiguous_flip_target = false;
    const auto meter_adapter = worker_->device->GetAdapterLuid();
    DEVMODEW mode{.dmSize = sizeof(mode)};
    if (EnumDisplaySettingsW(monitor.DeviceName, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1) {
      seed_ms = 1000. / mode.dmDisplayFrequency;
    }
    try {
      UINT32 path_count = 0, mode_count = 0;
      if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) == ERROR_SUCCESS) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr)
            == ERROR_SUCCESS) {
          for (UINT32 i = 0; i < path_count; ++i) {
            const auto& path = paths[i];
            DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
            name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            name.header.size = sizeof(name);
            name.header.adapterId = path.sourceInfo.adapterId;
            name.header.id = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS
                || CompareStringOrdinal(name.viewGdiDeviceName, -1, monitor.DeviceName, -1, TRUE) != CSTR_EQUAL) {
              continue;
            }
            if (meter_queue_ != nullptr && described && monitor.AttachedToDesktop
                && path.sourceInfo.adapterId.LowPart == meter_adapter.LowPart
                && path.sourceInfo.adapterId.HighPart == meter_adapter.HighPart) {
              const nvidia_flip_meter::DriverMeter::Target target{
                  .adapter = path.sourceInfo.adapterId, .source = path.sourceInfo.id};
              ambiguous_flip_target |= flip_target_ && *flip_target_ != target;
              flip_target_ = target;
            }
            const auto rate = path.targetInfo.refreshRate;
            if (rate.Numerator == 0 || rate.Denominator == 0) continue;
            if (refresh_rate_.Numerator != 0
                && static_cast<uint64_t>(refresh_rate_.Numerator) * rate.Denominator
                    != static_cast<uint64_t>(rate.Numerator) * refresh_rate_.Denominator) {
              refresh_rate_ = {};
              ambiguous_flip_target = true;
              break;
            }
            refresh_rate_ = {rate.Numerator, rate.Denominator};
          }
        }
      }
    } catch (const std::bad_alloc&) {
      refresh_rate_ = {};
    }
    if (ambiguous_flip_target) flip_target_.reset();
    if (refresh_rate_.Numerator != 0) {
      seed_ms = 1000. * refresh_rate_.Denominator / refresh_rate_.Numerator;
    }
  }
  fixed_classifier_.Reset(refresh_rate_.Numerator, refresh_rate_.Denominator);
  variable_refresh_.Reset(current_settings_.multiplier, seed_ms);
  RefreshDisplayVrr();
}


inline void Window::ObserveBaseReadiness(BaseReadiness* base, Clock::time_point now) noexcept {
  if (base->Pending()) {
    base->completed = base->fence->GetCompletedValue();
    if (base->completed == UINT64_MAX) return;
    if (base->Pending()) {
      base->last_pending = now;
    } else {
      base->observed_ready = now;
      if (base->last_pending != Clock::time_point{}) {
        const auto estimated_completion = base->last_pending + (now - base->last_pending) / 2;
        base_ready_samples_.Record(Milliseconds(estimated_completion - base->arrival));
      }
    }
  }
  if (base->display_copy == 0 || base->display_ready != Clock::time_point{}) return;
  const auto completed_copy = worker_->d3d_done->GetCompletedValue();
  if (completed_copy == UINT64_MAX) return;
  if (completed_copy < base->display_copy) {
    base->display_pending = now;
    return;
  }
  base->display_ready = now;
  if (base->display_pending != Clock::time_point{} && !base->display_copy_after_metered_present) {
    // A blocked CPU Present can outlast the copy. Also keep driver flip
    // cadence, which can hold this queue's earlier work, out of software cost.
    const auto copy_start = std::max(base->display_submitted, base->observed_ready);
    MeasureDuration(base->display_pending - copy_start, &base_copy_gpu_cost_);
    const auto completed_at = base->display_pending + (now - base->display_pending) / 2;
    base_copy_ready_samples_.Record(Milliseconds(completed_at - copy_start));
  }
}

inline HRESULT Window::PrepareBaseCopy(Pending& pending, bool nonblocking) noexcept {
  auto& base = pending.base_readiness;
  if (base.fence != nullptr && !pending.base_dependency_queued) {
    const auto ready = queue_->Wait(base.fence.Get(), base.value);
    if (FAILED(ready)) return ready;
    pending.base_dependency_queued = true;
  }
  uint32_t destination = 0;
  uint64_t last_read = 0;
  const auto begin = Clock::now();
  const auto result = CopyToBackbuffer(pending.base.Get(), pending.base_state, nullptr, nullptr, nonblocking,
                                       &destination, &last_read);
  if (result != S_OK) return result;
  MeasureDuration(Clock::now() - begin, &copy_cost_);
  pending.last_read = last_read;
  pending.copied_to = destination;
  pending.generated_copy.reset();
  base.display_copy = last_read;
  base.display_copy_after_metered_present = last_output_metered_ && last_physical_epoch_ == pacing_epoch_;
  base.display_submitted = Clock::now();
  base.display_pending = {};
  base.display_ready = {};
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled()) pending.base_prepared_qpc = xefg_stage_timing::Qpc();
#endif
  return S_OK;
}

inline void Window::RefineSourceToOutput(Clock::duration sample, uint64_t source, bool from_scan) noexcept {
  if (sample < Clock::duration{} || source < source_to_output_sample_
      || (source == source_to_output_sample_ && source_to_output_from_scan_ && !from_scan)) return;
  const auto prior = source_to_output_.value_or(sample);
  const auto next = (from_scan && !source_to_output_from_scan_ ? sample : (prior * 3 + sample) / 4);
  source_to_output_ = next;
  source_to_output_sample_ = source;
  source_to_output_from_scan_ = from_scan;
  for (auto& knot : source_knots_) {
    if (!knot.exact_time) knot.exact_time.emplace(pacing::exact::Rational::FromLegacyMilliseconds(knot.time));
    knot.time += Milliseconds(next - prior);
    knot.exact_time = *knot.exact_time + ExactMilliseconds(next - prior);
  }
}

inline void Window::RefreshDisplayVrr() noexcept {
  const auto reanchor = [&] {
    base_display_timing_ = {};
    call_to_scan_ = {};
    reported_base_timing_ = {};
    last_vrr_scan_slot_.reset();
    fixed_clock_ = {};
    last_fixed_slot_.reset();
    fixed_classifier_.Reset(refresh_rate_.Numerator, refresh_rate_.Denominator);
    previous_base_scan_.reset();
    source_to_output_.reset();
    auto_output_reference_.value.fresh = false;
    output_link_reference_.store(auto_output_reference_.value, std::memory_order_release);
    AdvancePacingEpoch();
  };
  const auto foreground = GetForegroundWindow();
  const bool was_foreground = display_foreground_;
  display_foreground_ = (hwnd_ != nullptr && foreground == hwnd_ && monitor_ != nullptr);
  if (!display_foreground_) {
    if (was_foreground || display_vrr_.status == DisplayVrrStatus::OK) {
      display_vrr_ = {};
      next_vrr_sample_ = {};
      reanchor();
    }
    return;
  }
  const auto now = Clock::now();
  if (now < next_vrr_sample_) return;
  next_vrr_sample_ = now + std::chrono::seconds(1);

  const bool was_active = display_vrr_.status == DisplayVrrStatus::OK && display_vrr_.enabled;
  const bool was_in_mode = display_vrr_.in_vrr_mode;
  display_vrr_ = {};
  DWORD owner = 0;
  DXGI_OUTPUT_DESC description{};
  ComPtr<IDXGIOutput> output;
  if (GetWindowThreadProcessId(hwnd_, &owner) != 0 && owner == GetCurrentProcessId()
      && SUCCEEDED(chain_->GetContainingOutput(&output)) && SUCCEEDED(output->GetDesc(&description))
      && description.Monitor == monitor_) {
    if (!display_vrr_probe_) {
      display_vrr_probe_.emplace();
    }
    display_vrr_ = display_vrr_probe_->Read(description.DeviceName);
  }
  const bool active = display_vrr_.status == DisplayVrrStatus::OK && display_vrr_.enabled;
  if (active != was_active || display_vrr_.in_vrr_mode != was_in_mode) {
    reanchor();
  } else if (display_vrr_.status != DisplayVrrStatus::OK && !fixed_clock_.IsValid() && auto_output_reference_.value.fresh) {
    auto_output_reference_.value.fresh = false;
    output_link_reference_.store(auto_output_reference_.value, std::memory_order_release);
  }
}

inline void Window::ObserveOutput() noexcept {
  const auto now = Clock::now();
  for (auto& base : accepted_base_readiness_) {
    ObserveBaseReadiness(&base, now);
  }
  DXGI_FRAME_STATISTICS statistics{};
  const auto status = chain_->GetFrameStatistics(&statistics);
  physical_presents_.SetDisplayEpoch(pacing_epoch_);
  if (status == S_OK && statistics.PresentRefreshCount != 0) {
    const auto* reported = physical_presents_.ObserveDisplayed(statistics.PresentCount, Clock::now());
    if (reported && !reported->metered && reported->InDriverClock(driver_clock_.load(std::memory_order_relaxed))) {
      reported_base_timing_.Observe(*reported);
    }
    if (reported && reported->metered && reported->phase == 1 && reported->ordinal == flip_first_ordinal_) {
      // Only the exact first I of this batch can price the next contiguous
      // hardware first I. An earlier SyncQPC is not this image's scan.
      flip_first_report_tail_ = reported->reported_by - reported->called;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (reported != nullptr && xefg_stage_timing::Enabled()) {
      LARGE_INTEGER frequency{};
      const bool clock_ok = statistics.SyncQPCTime.QuadPart > 0 && QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0;
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgOrdinalObservation", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
          TraceLoggingUInt64(reported->epoch, "ClockEpoch"), TraceLoggingUInt32(reported->ordinal, "PresentOrdinal"),
          TraceLoggingUInt32(reported->phase, "Phase"),
          TraceLoggingFloat64(reported->preceding_report == Clock::time_point{} ? -1.
              : Milliseconds(reported->preceding_report - reported->called), "PreviousOrdinalPollAfterCallMs"),
          TraceLoggingFloat64(Milliseconds(reported->reported_by - reported->called), "ReportedAfterCallMs"),
          TraceLoggingFloat64(clock_ok ? Milliseconds(TimeFromQpc(statistics.SyncQPCTime.QuadPart, frequency.QuadPart)
                                                       - reported->called) : -1., "SyncClockAfterCallMs"),
          TraceLoggingBool(statistics.SyncRefreshCount == statistics.PresentRefreshCount, "SameRefresh"));
    }
#endif
  }
  const bool has_clock = (status == S_OK && statistics.SyncQPCTime.QuadPart > 0 && statistics.SyncRefreshCount != 0);
  if (status == DXGI_ERROR_FRAME_STATISTICS_DISJOINT || (!has_clock && fixed_clock_.IsValid())) {
    base_display_timing_ = {};
    call_to_scan_ = {};
    reported_base_timing_ = {};
    last_vrr_scan_slot_.reset();
    fixed_clock_ = {};
    last_fixed_slot_.reset();
    refresh_clock_at_ = {};
    refresh_exact_time_.reset();
    fixed_classifier_.Reset(refresh_rate_.Numerator, refresh_rate_.Denominator);
    output_queued_ = false;
    last_output_displayed_ = false;
    AdvancePacingEpoch();
  }
  if (!has_clock) return;
  LARGE_INTEGER frequency{}, qpc{};
  if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&qpc)
      || qpc.QuadPart < statistics.SyncQPCTime.QuadPart || frequency.QuadPart <= 0) return;
  const auto observed_at = TimeFromQpc(qpc.QuadPart, frequency.QuadPart);
  const auto clock_sample = TimeFromQpc(statistics.SyncQPCTime.QuadPart, frequency.QuadPart);
  const auto* recent = (MatchesPresentRefresh(statistics.PresentCount, statistics.PresentCount,
                                               statistics.PresentRefreshCount, statistics.SyncRefreshCount)
                            ? physical_presents_.Match(statistics.PresentCount, clock_sample, observed_at) : nullptr);
  const auto driver_clock = driver_clock_.load(std::memory_order_relaxed);
  if (recent && recent->InDriverClock(driver_clock)) {
    if (!recent->metered) {
      MeasureDuration(recent->display - recent->called, &call_to_scan_[recent->phase]);
      if (const auto tail = recent->OrdinaryDriverTail(); physical_return_clock_.OutputFps() && tail) {
        MeasureDuration(*tail, &post_driver_return_[recent->phase != 0]);
      }
    } else if (pacing_sync_ == 0 && pacing_tearing_ && static_cast<uint32_t>(driver_clock)
               && recent->returned != Clock::time_point{} && recent->reported_by >= recent->display) {
      // Use the matched clock as a metered-path estimate, not the time of
      // the observation or the composited path that runs without metering.
      MeasureDuration(recent->display - recent->returned, &post_meter_return_[recent->phase != 0]);
    }
  }
  const bool matched_scan = last_physical_epoch_ == pacing_epoch_ && MatchesPresentRefresh(last_output_ordinal_, statistics.PresentCount,
                                                  statistics.PresentRefreshCount, statistics.SyncRefreshCount)
      && InPhysicalPresentInterval(clock_sample, last_output_submit_begin_, observed_at);
  const bool previously_queued = output_queued_;
  const auto feedback = ReadPresentFeedback(last_output_ordinal_, statistics.PresentCount, statistics.PresentRefreshCount);
  output_queued_ = feedback == PresentFeedback::QUEUED;
  last_output_displayed_ |= feedback == PresentFeedback::DISPLAYED;
  const auto refresh_delta = static_cast<int32_t>(statistics.SyncRefreshCount - refresh_raw_);
  const auto preceding_refresh = refresh_clock_at_;
  const bool new_clock = (clock_sample > preceding_refresh && (refresh_delta > 0 || preceding_refresh == Clock::time_point{}));
  if (new_clock) {
    if (refresh_clock_at_ == Clock::time_point{}) {
      refresh_ordinal_ = statistics.SyncRefreshCount;
    } else {
      refresh_ordinal_ += refresh_delta;
    }
    refresh_raw_ = statistics.SyncRefreshCount;
    refresh_clock_at_ = clock_sample;
    refresh_exact_time_ = pacing::exact::FromQpc(statistics.SyncQPCTime.QuadPart, 0, frequency.QuadPart);
  }
  if (new_clock || (matched_scan && last_output_scan_ == Clock::time_point{} && refresh_delta == 0)) {
    // SyncInterval zero can still be composited onto a confirmed fixed grid.
    // An application that allows tearing needs separate proof of forced sync.
    const auto fixed = !pacing_tearing_
        && !(display_vrr_.status == DisplayVrrStatus::OK && display_vrr_.enabled)
        && fixed_classifier_.Observe(refresh_ordinal_, Milliseconds(clock_sample), matched_scan);
    if (fixed != fixed_clock_.IsValid()) {
      base_display_timing_ = {};
      if (fixed) {
        fixed_clock_.Reset(refresh_ordinal_, Milliseconds(clock_sample),
                            refresh_rate_.Numerator, refresh_rate_.Denominator, output_limit_.target_fps, 0.,
                            refresh_exact_time_);
      } else {
        fixed_clock_ = {};
      }
      last_fixed_slot_.reset();
      AdvancePacingEpoch();
    }
    const bool queue_backed = (refresh_delta == 1 && previously_queued && last_output_submitted_ <= preceding_refresh);
    const bool cap_gap = (cap_idle_end_ > preceding_refresh && cap_idle_begin_ < clock_sample);
    if (new_clock && preceding_refresh != Clock::time_point{} && !fixed
        && pacing::CanObserveVariableRefresh(queue_backed, cap_gap)) {
      variable_refresh_.Observe(Milliseconds(clock_sample - preceding_refresh));
    }
  }

  if (last_physical_epoch_ != pacing_epoch_) return;
  if (!last_output_metered_) base_display_timing_.ObserveReceipt(feedback, last_output_submitted_, observed_at);
  if (last_output_scan_ != Clock::time_point{} || !matched_scan) return;
  last_output_scan_ = clock_sample;
  if (recent == nullptr && !last_output_metered_) {
    MeasureDuration(last_output_scan_ - last_output_submit_begin_, &call_to_scan_[last_physical_phase_]);
  }
  if (fixed_clock_.IsValid()) {
    const auto retired_slot = refresh_ordinal_ + (last_output_was_base_ && pacing_sync_ > 1 ? pacing_sync_ - 1 : 0);
    if (!last_fixed_slot_ || *last_fixed_slot_ < retired_slot) {
      last_fixed_slot_ = retired_slot;
    }
  }
  if (!last_output_was_base_) {
    if (!last_output_metered_) MeasureDuration(last_output_scan_ - last_output_submitted_, &display_cost_);
    return;
  }
  if (!history_) return;
  if (last_picture_.IsBase() && last_picture_.source == history_->sequence) {
    previous_base_scan_ = BaseTime{.epoch = history_->epoch, .sequence = history_->sequence,
                                   .clock_epoch = pacing_epoch_, .at = clock_sample};
  }
  const auto& base = accepted_base_readiness_[history_->sequence % accepted_base_readiness_.size()];
  if (!last_output_metered_ && base.display_ready != Clock::time_point{}) {
    base_display_timing_.ObserveScan(last_output_scan_ - std::max(base.display_ready, last_output_submitted_));
  }
  if (!last_base_used_optional_slot_ && history_->source_clock != Clock::time_point{}) {
    RefineSourceToOutput(last_output_scan_ - history_->source_clock, history_->sequence, true);
  }
}

inline Window::PreparedModel Window::PrepareModel(
    const WindowFrameDx12& frame, std::shared_ptr<const SourceTextures> textures,
    const std::atomic_bool* cancelled, ComPtr<IUnknown> clean_borrow, SourceRun run) {
  std::scoped_lock admission(model_mutex_);
  if (cancelled != nullptr && cancelled->load(std::memory_order_acquire)) return {};
  const auto settings = OutputSettings();
  const auto multiplier = run.Multiplier(settings);
  const bool model_configured = ApplyModelSettings(settings, run);
  PreparedModel prepared{.generation = model_generation_};
  if (!settings.enabled || !frame.enabled) {
    model_history_.reset();
    return prepared;
  }
  if (!surface_.SupportsInterpolation() || multiplier < vfg::MIN_MULTIPLIER
      || multiplier > vfg::MAX_MULTIPLIER || textures == nullptr || textures->complete_base == nullptr
      || frame.source_epoch == 0 || frame.source_sequence == 0 || frame.color_version == 0
      || frame.color_space != surface_.space
      || textures->producer == nullptr || textures->full_value == 0
      || !MatchesSurface(textures->complete_base->GetDesc(), surface_)) {
    model_history_.reset();
    prepared.result = WindowResult::INVALID_INPUT;
    return prepared;
  }

  const auto media_due = (frame.media.identified && !frame.media.observed_timing ? frame.media.base_due_qpc : 0);
  auto previous = std::move(model_history_);
  if (frame.discontinuity || (previous && (previous->source.epoch != frame.source_epoch
      || previous->source.sequence + 1 != frame.source_sequence || previous->source.color_version >= frame.color_version
      || previous->nr_edited != frame.nr_edited || previous->identified_media != frame.media.identified))) {
    previous.reset();
    ++model_generation_;
    prepared.generation = model_generation_;
    std::unique_lock timing_lock(worker_->mutex);
    worker_->ResetPhaseTiming(model_generation_);
  }
  auto& current = model_history_.emplace(ModelSource{
      .source = {.epoch = frame.source_epoch, .sequence = frame.source_sequence, .color_version = frame.color_version,
                 .media_due_qpc = media_due, .media_clock = frame.media.clock},
      .textures = std::move(textures), .clean_borrow = std::move(clean_borrow),
      .scene_state = frame.color_state, .nr_edited = frame.nr_edited,
      .identified_media = frame.media.identified, .premultiplied_ui = frame.premultiplied_ui,
  });
  if (!model_configured) {
    prepared.result = WindowResult::WARMING;
    return prepared;
  }
  std::shared_ptr<Images> images;
  uint32_t borrowed_inputs = 0;
  {
    std::shared_lock lock(worker_->mutex);
    prepared.generator_revision = worker_->request.revision;
    if (worker_->availability != VfgAvailability::READY || worker_->images == nullptr
        || worker_->AllocationRefused(model_generation_, run.dynamic ? multiplier : 0)) {
      prepared.result = (worker_->availability == VfgAvailability::WARMING ? WindowResult::WARMING : WindowResult::FAILED);
      return prepared;
    }
    images = worker_->images;
    for (uint32_t index = 0; index < images->inputs.size(); ++index) {
      if ((worker_->active_batch != nullptr && worker_->active_batch->HoldsInput(index))
          || std::ranges::any_of(worker_->jobs, [index](const auto& job) { return job->HoldsInput(index); })) {
        borrowed_inputs |= 1u << index;
      }
    }
  }

  const auto has_scene = [&](const ModelSource& source) {
    if (source.textures->clean_producer != nullptr && source.clean_borrow == nullptr) {
      // The Bridge can already reuse the texture. Only its packed copy
      // remains usable, and only by the model image set that owns it.
      return source.images == images && source.source.layered && source.source.input_slot.has_value();
    }
    return source.textures->clean != nullptr && source.textures->clean_value != 0
        && source.textures->clean != source.textures->complete_base
        && MatchesSurface(source.textures->clean->GetDesc(), surface_);
  };
  const auto valid_layer = [&](ID3D12Resource* layer) {
    if (layer == nullptr || !images->compositor_ready) return false;
    const auto desc = layer->GetDesc();
    return desc.Width == surface_.width && desc.Height == surface_.height
        && desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.MipLevels == 1
        && desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1;
  };
  std::optional<MediaMidpoint> media;
  bool media_full_color = false;
  bool media_clean = false;
  if (previous && frame.media.identified && previous->source.media_clock == frame.media.clock) {
    media_clean = multiplier % 2 == 0 && frame.media.interpolation_ui_known
        && has_scene(current) && has_scene(*previous)
        && (current.textures->media_ui == nullptr || valid_layer(current.textures->media_ui.Get()));
    // Both sources have their complete color from the same stage. An extra
    // scene or GUI snapshot does not change the stage of either complete B.
    media_full_color = !media_clean;
    media = ResolveMediaMidpoint(previous->source.media_due_qpc, media_due,
                                 media_clean && current.textures->media_ui != nullptr);
  }
  if (frame.media.identified && !media) {
    prepared.result = WindowResult::MEDIA_BASE_ONLY;
    return prepared;
  }
  const bool ordinary_layer = !frame.media.identified && current.premultiplied_ui && has_scene(current)
      && valid_layer(current.textures->ui.Get()) && (!previous || (previous->premultiplied_ui && has_scene(*previous)
          && valid_layer(previous->textures->ui.Get())));
  const bool clean = ordinary_layer || media_clean;
  prepared.layered = clean;

  std::optional<uint32_t> previous_input;
  if (previous && previous->images == images && previous->source.layered == clean) {
    previous_input = previous->source.input_slot;
    if (previous_input) {
      borrowed_inputs |= 1u << *previous_input;
    }
  }
  const auto claim_input = [&]() -> std::optional<uint32_t> {
    for (uint32_t index = 0; index < images->inputs.size(); ++index) {
      if ((borrowed_inputs & (1u << index)) == 0) {
        borrowed_inputs |= 1u << index;
        return index;
      }
    }
    return std::nullopt;
  };
  const auto current_input = claim_input();
  if (!current_input) {
    prepared.result = WindowResult::WARMING;
    return prepared;
  }
  auto& recordings = (images->packed_on_copy_queue ? *packed_model_recordings_ : model_recordings_);
  auto* input_queue = (images->packed_on_copy_queue ? packed_input_queue_.Get() : input_queue_.Get());
  const auto pack = [&](const ModelSource& model, uint32_t index) -> HRESULT {
    auto* color = (clean ? model.textures->clean.Get() : model.textures->complete_base.Get());
    const auto state = (clean ? model.scene_state : D3D12_RESOURCE_STATE_COMMON);
    const auto value = (clean ? model.textures->clean_value : model.textures->full_value);
    HRESULT result = S_OK;
    auto* recording = recordings.Start(true, &result);
    if (recording == nullptr) return result;
    const auto& input = images->inputs[index];
    recording->images = images;
    recording->textures = model.textures;
    recording->last_use = &images->last_model_use;
    recording->source = color;
    recording->destination = input.buffer;
    if (clean) recording->bridge_clean_read = model.clean_borrow;
    const bool shared_read = state == D3D12_RESOURCE_STATE_COMMON
        && (color->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0;
    if (images->sc_rgb) {
      const auto packed = images->sc_rgb->RecordPack(recording->commands.Get(), color, state,
          input.buffer.Get(), input.footprint, &recording->color_binding, shared_read);
      if (FAILED(packed)) {
        recording->commands->Close();
        return packed;
      }
    } else {
      if (!shared_read) {
        const auto barrier = Transition(color, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        recording->commands->ResourceBarrier(1, &barrier);
      }
      const auto begin = Transition(input.buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      recording->commands->ResourceBarrier(1, &begin);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = color, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                            .SubresourceIndex = 0};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = input.buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                          .PlacedFootprint = input.footprint};
      recording->commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      const auto end = Transition(input.buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      recording->commands->ResourceBarrier(1, &end);
      if (!shared_read) {
        const auto barrier = Transition(color, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
        recording->commands->ResourceBarrier(1, &barrier);
      }
    }
    auto* producer = (clean && model.textures->clean_producer != nullptr
                          ? model.textures->clean_producer.Get() : model.textures->producer.Get());
    result = input_queue->Wait(producer, value);
    if (FAILED(result)) {
      recording->commands->Close();
      recording->color_binding.DiscardRecording();
      return result;
    }
    result = recordings.Submit(recording);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (recording->submitted && recording->bridge_clean_read != nullptr) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgBorrowedCleanPack", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
          TraceLoggingUInt64(model_generation_, "ModelGeneration"),
          TraceLoggingUInt64(model.source.epoch, "SourceEpoch"),
          TraceLoggingUInt64(model.source.sequence, "SourceSequence"),
          TraceLoggingUInt64(model.source.color_version, "ColorVersion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(producer), "ProducerFence"),
          TraceLoggingUInt64(value, "ProducerValue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(recordings.Fence()), "PackFence"),
          TraceLoggingUInt64(recording->value, "PackValue"),
          TraceLoggingBool(images->packed_on_copy_queue, "InputPackedOnCopyQueue"));
    }
#endif
    if (SUCCEEDED(result)) {
      prepared.read_fence = recordings.Fence();
      prepared.read_value = recording->value;
    }
    return result;
  };

  if (previous && !previous_input) {
    if (const auto slot = claim_input(); slot && pack(*previous, *slot) == S_OK) {
      previous_input = slot;
    }
  }
  const auto packed = pack(current, *current_input);
  if (packed != S_OK) {
    prepared.result = (packed == DXGI_ERROR_WAS_STILL_DRAWING ? WindowResult::WARMING : WindowResult::FAILED);
    return prepared;
  }
  current.images = images;
  current.source.input_slot = current_input;
  current.source.layered = clean;
  if (clean) current.clean_borrow.Reset();
  const auto input_value = ++input_value_;
  if (FAILED(input_queue->Signal(images->input_ready.Get(), input_value))) {
    prepared.result = WindowResult::FAILED;
    return prepared;
  }
  if (!previous_input || !previous) {
    prepared.result = WindowResult::WARMING;
    return prepared;
  }
  auto batch = std::make_shared<Batch>();
  batch->generation = model_generation_;
  batch->previous = *previous_input;
  batch->current = *current_input;
  batch->reference_sequence = previous->source.sequence;
  batch->multiplier = multiplier;
  batch->variable_timing = run.dynamic;
  batch->model = settings.model;
  batch->input_value = input_value;
  batch->media = media;
  batch->media_full_color = media_full_color;
  const auto queued = Clock::now();
  batch->queued_at = queued;
  for (auto phase = batch->FirstPhase(); phase < batch->EndPhase(); ++phase) {
    batch->phases[phase - 1].Enter(ModelStage::QUEUED, queued);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  batch->run_trace = {.physical_swapchain = reinterpret_cast<uintptr_t>(chain_.Get()),
      .model_generation = batch->generation, .source_epoch = frame.source_epoch,
      .reference_sequence = previous->source.sequence, .reference_color_version = previous->source.color_version,
      .source_sequence = frame.source_sequence, .color_version = frame.color_version};
#endif
  if (ordinary_layer) {
    batch->overlay = previous->textures;
  } else if (media && media->has_ui) {
    batch->overlay = current.textures;
  }
  {
    std::unique_lock lock(worker_->mutex);
    // Cancellation takes the same worker lock to remove jobs already
    // published. A delayed pack may retire, but must not register a new Run.
    if (cancelled != nullptr && cancelled->load(std::memory_order_acquire)) return prepared;
    if (worker_->images != images || worker_->availability != VfgAvailability::READY
        || worker_->AllocationRefused(model_generation_, run.dynamic ? multiplier : 0)) {
      prepared.result = WindowResult::FAILED;
      return prepared;
    }
    batch->queued_behind_model = !worker_->jobs.empty()
        || (worker_->active_batch != nullptr && !worker_->active_batch->finished.load(std::memory_order_acquire));
    worker_->jobs.push_back(batch);
    worker_->wake.notify_all();
    worker_->NotifyOutput();
  }
  prepared.batch = std::move(batch);
  prepared.images = std::move(images);
  prepared.result = WindowResult::READY;
  return prepared;
}

inline WindowResult Window::Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt,
                                    Clock::time_point now, [[maybe_unused]] uint64_t arrival_qpc,
                                    ID3D12Fence* base_ready, uint64_t base_ready_value,
                                    const PreparedModel* prepared_model, Clock::duration intake_wait,
                                    bool received_uncapped, SourceRun run) {
  *receipt = {.result = WindowResult::DISABLED, .source_epoch = frame.source_epoch,
              .source_sequence = frame.source_sequence, .color_version = frame.color_version};
#if defined(NR_NEXUS_DEV_CONTROL)
  if (arrival_qpc == 0 && xefg_stage_timing::Enabled()) arrival_qpc = xefg_stage_timing::Qpc();
#endif
  const auto settings = OutputSettings();
  ApplySettings(settings, run.multiplier != 0);
  if (pending_ || frame.discontinuity || (history_ && (history_->epoch != frame.source_epoch
      || history_->sequence + 1 != frame.source_sequence || history_->color_version >= frame.color_version))) {
    ResetHistory();
  }
  Clock::duration observed{};
  if (history_ && history_->arrival < now) {
    observed = now - history_->arrival;
    if (observed > history_->late_pacing_time) {
      observed -= history_->late_pacing_time;
    }
    MeasureDuration(observed, &source_period_);
  }
  game_cadence_.Advance(received_uncapped, settings.output_fps == 0 && !frame.media.identified, Milliseconds(observed));

  PreparedModel direct;
  if (prepared_model == nullptr) {
    direct = PrepareModel(frame, std::make_shared<SourceTextures>(SourceTextures{
        .complete_base = frame.complete_base, .clean = frame.final_color, .ui = frame.ui,
        .media_ui = frame.media.interpolation_ui, .producer = frame.producer_fence,
        .full_value = frame.producer_value, .clean_value = frame.producer_value,
    }), nullptr, {}, run);
    if (direct.read_value != 0) {
      receipt->first_read_fence = direct.read_fence;
      receipt->first_read_value = direct.read_value;
      receipt->first_color_read_submitted = true;
    }
  }
  const auto& model = (prepared_model != nullptr ? *prepared_model : direct);
  presented_model_generation_ = model.generation;
  auto& pending = pending_.emplace();
  pending.run = run;
  pending.generator_revision = model.generator_revision;
  pending.delivery.nr_edited = frame.nr_edited;
  pending.base = frame.complete_base;
  pending.base_readiness = {.fence = base_ready, .value = base_ready_value, .arrival = now};
  if (const auto ready = std::exchange(queued_snapshot_ready_, std::nullopt);
      ready && ready->fence.Get() == base_ready && ready->value == base_ready_value
      && ready->epoch == frame.source_epoch && ready->sequence == frame.source_sequence) {
    pending.base_readiness.ready_before_owner = ready->at;
    pending.base_readiness.ready_driver_clock = ready->driver_clock;
  }
  pending.async_intake = prepared_model != nullptr;
  auto source_clock = now;
  if (history_ && history_->source_clock != Clock::time_point{} && now > history_->arrival) {
    const auto interval = now - history_->arrival;
    source_clock = history_->source_clock + std::max(Clock::duration{1}, interval - history_->late_pacing_time);
  }
  pending.source = {.epoch = frame.source_epoch, .sequence = frame.source_sequence,
                    .color_version = frame.color_version, .layered = model.layered, .arrival = now,
                    .late_pacing_time = intake_wait, .source_clock = source_clock};
  pending.images = model.images;
  pending.batch = model.batch;
#if defined(NR_NEXUS_DEV_CONTROL)
  pending.arrival_qpc = arrival_qpc;
  if (arrival_qpc != 0 && settings.enabled && frame.enabled && frame.producer_fence != nullptr && frame.producer_value != 0) {
    pending.final_color_producer_fence = reinterpret_cast<uintptr_t>(frame.producer_fence);
    pending.final_color_producer_value = frame.producer_value;
    pending.producer_completed_at_arrival = frame.producer_fence->GetCompletedValue();
  }
#endif
  if (model.read_value != 0) {
    ++counters_.prepared_sources;
  }
  receipt->result = model.result;
  if (pending.batch != nullptr) {
    pending.next_phase = pending.batch->FirstPhase();
    if (history_ && history_->sequence == pending.batch->reference_sequence && frame.enabled
        && settings.enabled && run.Multiplier(settings) == pending.batch->multiplier && settings.model == pending.batch->model
        && !pending.batch->cancelled.load(std::memory_order_acquire)) {
      ++counters_.generated_dispatches;
      receipt->generation_scheduled = true;
    } else {
      CloseInterpolation(pending, InterpolationEnd::NO_SLOT);
      receipt->result = WindowResult::WARMING;
    }
  }
  counters_.enabled = frame.enabled && settings.enabled;
#if defined(NR_NEXUS_DEV_CONTROL)
  preparation_ = receipt->result;
#endif
  PublishStatus();
  return receipt->result;
}

inline void Window::CloseInterpolation(Pending& pending, [[maybe_unused]] InterpolationEnd reason) noexcept {
  if (pending.interpolation_closed) return;
  pending.interpolation_closed = true;
  if (pending.batch == nullptr) return;
  auto& batch = *pending.batch;
  if (reason == InterpolationEnd::BASE_PRESENTED) batch.base_presented.store(true, std::memory_order_release);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled()) {
    pending.end_reason = reason;
    pending.remaining_at_close = (1u << batch.EndPhase()) - (1u << pending.next_phase);
    batch.closed_qpc = xefg_stage_timing::Qpc();
    batch.input_ready_at_close_qpc = batch.input_ready_qpc.load(std::memory_order_acquire);
    batch.input_completed_at_close = pending.images->input_ready->GetCompletedValue();
    batch.ready_at_close = batch.ready_phases.load(std::memory_order_acquire);
    batch.submitted_at_close = batch.submitted_phases.load(std::memory_order_acquire);
    batch.finished_at_close = batch.finished.load(std::memory_order_acquire);
  }
#endif
  worker_->CloseOutput(batch);
}

inline HRESULT Window::PresentPhysical(
    Pending& pending, UINT sync, UINT flags, uint32_t phase,
    [[maybe_unused]] uint32_t buffer_index, [[maybe_unused]] uint64_t copy_value,
    const pacing::playout::SubmitBudget* budget, Clock::time_point budget_target,
    const Backpressure* source_grant, bool driver_paces_source, bool* source_deferred,
    const FlipMeterPlan* candidate, bool continue_meter, double scan_tail,
    std::optional<double> latest_meter_call, uint64_t planned_successor) noexcept {
  nvidia_flip_meter::DriverMeter::Receipt meter_receipt;
  bool metered = false;
  uint64_t metered_external_clock = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = xefg_stage_timing;
  const bool tracing = trace::Enabled();
  uint64_t begin = 0, end = 0;
#endif
  HRESULT result;
  UINT ordinal = 0;
  Clock::time_point called, returned;
  {
    std::scoped_lock lock(flip_mutex_);
    if (phase == 0) {
      ObserveBaseReadiness(&pending.base_readiness, Clock::now());
      pending.base_readiness.pending_at_present = pending.base_readiness.Pending();
    }
    called = Clock::now();
    const bool uses_source_grant = driver_paces_source
        || (budget != nullptr && budget->mode == pacing::playout::SubmitBudget::Mode::SOURCE_GROUP);
    const auto lease_revoked = [&] {
      return uses_source_grant && source_grant != nullptr && (source_grant->Cancelled()
          || !source_grant->SourceBudgetMatches(current_settings_, pending.source.epoch, pending.source.sequence)
          || (source_grant->driver_clock && source_grant->driver_clock != DriverClock(sync, flags)));
    };
    if (called < budget_target || lease_revoked()) {
      *source_deferred = true;
      return S_FALSE;
    }
    const bool was_configured = flip_meter_.NeedsReset();
    const auto external_clock = (candidate != nullptr ? candidate->external_clock
        : continue_meter && pending.flip_plan ? pending.flip_plan->external_clock : 0ull);
    const auto active_clock = DriverClock(sync, flags);
    const auto external_fps = static_cast<uint32_t>(external_clock);
    const bool clock_matches = (external_fps ? active_clock == external_clock : static_cast<uint32_t>(active_clock) == 0);
    const bool uncapped_meter = (candidate ? candidate->uncapped_tearing
        : continue_meter && pending.flip_plan && pending.flip_plan->uncapped_tearing);
    const bool eligible = current_settings_.prefer_driver_pacing && clock_matches
        && (!uncapped_meter || DriverProbeFps(sync, flags) == 0)
        && (!source_grant || !source_grant->Cancelled()) && SamePhysicalSettings(OutputSettings(), current_settings_, pending.run);
    const auto paint_at = [&](Clock::time_point call) {
      const auto accepted = external_fps ? Milliseconds(last_output_submitted_) + 1000. / external_fps : 0.;
      return FlipMeterDisplayAfterCall(Milliseconds(call), scan_tail, Milliseconds(submit_cost_), accepted);
    };
    std::optional<FlipMeterPlan> started;
    if (candidate != nullptr) {
      if (eligible && flip_target_) {
        started = *candidate;
        if (started->ReanchorFirst(paint_at(called))) {
          meter_receipt = flip_meter_.Configure(meter_queue_.Get(), *flip_target_, candidate->outputs, candidate->batch_ms);
          if (!meter_receipt.accepted || !started->ReanchorFirst(paint_at(Clock::now()))) {
            started.reset();
          }
        } else {
          started.reset();
        }
      }
      if (!started) {
        // The old decision priced I before this request. Re-price the same
        // optional I and its B at the new clock rather than submit it blindly.
        if (flip_meter_.NeedsReset()) ResetFlipMeterLocked();
        pending.flip_meter_refused = true;
        *source_deferred = true;
        return S_FALSE;
      }
    }
    if (continue_meter) {
      if (eligible && pending.flip_plan) {
        const auto next = pending.next_phase == pending.flip_plan->outputs ? 0u : pending.next_phase;
        const auto ready = (pending.flip_plan->external_tearing || pending.flip_plan->uncapped_tearing
            ? (phase == 0 && pending.flip_plan->external_tearing)
                || (latest_meter_call && Milliseconds(Clock::now()) <= *latest_meter_call)
            : paint_at(Clock::now()) <= pending.flip_plan->DisplayAt(phase));
        metered = phase == next && ready;
      }
      if (!metered) {
        // A timed driver choice is not permission to submit B immediately
        // after resetting it. The same copy is still valid for Nexus playout.
        ResetFlipMeterLocked();
        *source_deferred = true;
        return S_FALSE;
      }
    }
    if ((candidate != nullptr || metered)
        && (lease_revoked() || !SamePhysicalSettings(OutputSettings(), current_settings_, pending.run) || (phase && source_grant && source_grant->Cancelled()))) {
      ResetFlipMeterLocked();
      pending.flip_meter_refused = true;
      *source_deferred = true;
      return S_FALSE;
    }
    if (phase != 0 && ((started && (started->external_tearing || started->uncapped_tearing))
        || (metered && (pending.flip_plan->external_tearing || pending.flip_plan->uncapped_tearing)))) {
      // A newly retired successor was absent from the live I-versus-B
      // decision. Reconsider the image before committing to its output.
      if (const auto* next = ReadySuccessor(pending, source_grant, external_clock);
          next != nullptr && next->value != planned_successor) {
        if (started) ResetFlipMeterLocked();
        *source_deferred = true;
        return S_FALSE;
      }
    }
    if (!metered && !started && flip_meter_.NeedsReset()) ResetFlipMeterLocked();
    metered = metered || started.has_value();
    if (metered) metered_external_clock = external_clock;
    // Do not count the display-target lookup or NVAPI call as DXGI/FRL waiting.
    if (candidate != nullptr || was_configured) called = Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracing) begin = trace::Qpc();
#endif
    result = chain_->Present(sync, flags);
    returned = Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (tracing) end = trace::Qpc();
#endif
    if (result == S_OK) {
      if (FAILED(chain_->GetLastPresentCount(&ordinal))) ordinal = 0;
      if (started) {
        pending.flip_plan = started;
        flip_first_ordinal_ = ordinal;
        flip_first_report_tail_ = {};
      }
      if (phase != 0) {
        pacing_owner_ = metered ? PacingOwner::NVIDIA_DRIVER
            : flip_meter_.NeedsReset() ? PacingOwner::UNCONFIRMED : PacingOwner::NEXUS;
      }
    } else if (started || (metered && result != DXGI_ERROR_WAS_STILL_DRAWING && result != S_FALSE)) {
      ResetFlipMeterLocked();
      pending.flip_meter_refused = true;
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (tracing && (candidate != nullptr || metered)) {
    TraceLoggingWrite(trace::Provider(), "StandaloneVfgFlipMeter", TraceLoggingLevel(5),
        TraceLoggingPointer(chain_.Get(), "PhysicalSwapChain"), TraceLoggingPointer(meter_queue_.Get(), "Queue"),
        TraceLoggingUInt64(generation_, "WindowGeneration"), TraceLoggingUInt64(pending.source.epoch, "SourceEpoch"),
        TraceLoggingUInt64(pending.source.sequence, "SourceSequence"), TraceLoggingUInt32(phase, "Phase"),
        TraceLoggingUInt32(ordinal, "PresentOrdinal"), TraceLoggingUInt32(candidate ? candidate->outputs : 0, "Outputs"),
        TraceLoggingFloat64(candidate ? candidate->batch_ms : 0., "BatchPeriodMs"),
        TraceLoggingBool(meter_receipt.called, "Configured"), TraceLoggingInt32(meter_receipt.status, "Status"),
        TraceLoggingUInt32(meter_receipt.feedback, "Feedback"), TraceLoggingUInt32(meter_receipt.target.source, "DisplaySource"),
        TraceLoggingBool(metered && result == S_OK, "DriverAccepted"), TraceLoggingInt32(result, "PresentResult"),
        TraceLoggingUInt64(metered_external_clock, "ExternalDriverClock"),
        TraceLoggingUInt64(begin, "PresentBeginQpc"), TraceLoggingUInt64(end, "PresentEndQpc"));
  }
  if (tracing) {
    // A copy may have been prepared by an earlier decision. Record the actual calling turn separately.
    TraceLoggingWrite(trace::Provider(), "StandaloneVfgOutputChoice", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
        TraceLoggingUInt64(pending.source.epoch, "SourceEpoch"), TraceLoggingUInt64(pending.source.sequence, "SourceSequence"),
        TraceLoggingUInt32(phase, "Phase"), TraceLoggingUInt32(ordinal, "PresentOrdinal"),
        TraceLoggingUInt64(copy_value, "CopyFenceValue"), TraceLoggingUInt64(pending.decision_begin_qpc, "DecisionBeginQpc"),
        TraceLoggingUInt64(pending.decision_end_qpc, "DecisionEndQpc"), TraceLoggingUInt64(begin, "PresentBeginQpc"));
  }
  if (tracing && phase == 0 && ordinal != 0) {
    const auto& copy = pending.base_readiness;
    TraceLoggingWrite(trace::Provider(), "StandaloneVfgBaseCopyAtPresent", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
        TraceLoggingUInt32(ordinal, "PresentOrdinal"), TraceLoggingUInt64(pending.source.sequence, "SourceSequence"),
        TraceLoggingBool(copy.display_copy != 0 && copy.display_ready != Clock::time_point{}, "RetiredBeforeCall"),
        TraceLoggingFloat64(copy.display_ready == Clock::time_point{} ? -1. : Milliseconds(called - copy.display_ready),
                            "SeenReadyBeforeCallMs"),
        TraceLoggingFloat64(copy.display_submitted == Clock::time_point{} ? -1. : Milliseconds(called - copy.display_submitted),
                            "RecordedBeforeCallMs"));
  }
#endif
  if (result == S_OK) {
    if (last_output_submitted_ != Clock::time_point{}) {
      const auto accepted_interval = (budget != nullptr ? called - last_output_submit_begin_ : returned - last_output_submitted_);
      MeasureDuration(accepted_interval, &output_period_);
    }
    auto submit_work = returned - called;
    const auto probe = DriverProbeFps(sync, flags);
    const bool clean_frl_sample = !metered && !last_output_metered_;
    if ((clean_frl_sample && (probe || physical_return_clock_.ConfiguredFps())) || metered_external_clock) {
      const auto previous = last_physical_epoch_ == pacing_epoch_ ? last_output_submitted_ : Clock::time_point{};
      // A combined batch can invalidate its external clock, but must never
      // use its own metered spacing to confirm the independent FRL.
      const auto confirmed_external = physical_return_clock_.OutputFps();
      submit_work = physical_return_clock_.Observe(probe, previous, called, returned, phase, clean_frl_sample,
                                                   SyncReturnReference(sync));
      const auto native_external = physical_return_clock_.OutputFps();
      if (probe != 0 && confirmed_external != 0 && native_external == 0) {
        ++driver_limit_epoch_;
      }
      PublishDriverClock(native_external);
    }
    if (!metered && (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
      // A blocking Present can return after the opportunity it consumed.
      // Its wall time is not all pre-scan work for the following picture.
      MeasureDuration(submit_work, &submit_cost_);
    }
    last_output_submit_begin_ = called;
    last_output_submitted_ = returned;
    if (phase != 0) {
      last_dynamic_multiplier_ = pending.run.dynamic ? pending.run.multiplier : 0;
    }
    pending.delivery.accepted |= 1u << phase;
    if (pending.run.dynamic) {
      pending.delivery.pictures[phase] = {.returned = returned, .ordinal = ordinal, .clock_epoch = pacing_epoch_,
          .external_clock = DriverClock(sync, flags), .pacing = (metered ? PacingOwner::NVIDIA_DRIVER : phase != 0 ? PacingOwner::NEXUS : PacingOwner::UNCONFIRMED)};
    }
    physical_presents_.SetDisplayEpoch(pacing_epoch_);
    // Without a cap there is no rolling quota. Only keep recent physical
    // ordinals to calibrate the actual phase, even when DXGI reports it late.
    const auto predicted_tail = metered ? std::max(call_to_scan_[phase], TimeAt(pending.flip_plan->DisplayAt(phase)) - called)
                                         : call_to_scan_[phase];
    physical_presents_.Record(called, ordinal, phase, predicted_tail,
                              output_limit_.target_fps == 0 ? vfg::MAX_OUTPUT_SLOTS + 1 : 0, returned,
                              driver_clock_.load(std::memory_order_relaxed), metered,
                              phase == 0 && pending.base_readiness.pending_at_present);
    if (budget != nullptr && budget->mode != pacing::playout::SubmitBudget::Mode::VRR_INTERVAL) {
      next_budget_submission_ = budget->After(Milliseconds(called)).next_at;
    } else {
      next_budget_submission_.reset();
    }
    last_vrr_scan_slot_ = (budget != nullptr && budget->mode == pacing::playout::SubmitBudget::Mode::VRR_INTERVAL
                               ? std::optional(budget->next_scan_at) : std::nullopt);
    last_output_ordinal_ = ordinal;
    last_output_scan_ = {};
    last_physical_phase_ = phase;
    last_physical_epoch_ = pacing_epoch_;
    last_output_was_base_ = phase == 0;
    last_output_metered_ = metered;
    base_display_timing_.OnAccepted(last_output_was_base_ && !metered);
    output_queued_ = false;
    last_output_displayed_ = false;
    if (output_limit_.owner == PacingOwner::NEXUS && output_period_ > Clock::duration::zero()) {
      output_limit_.accepted_fps = static_cast<float>(1. / std::chrono::duration<double>(output_period_).count());
    }
  }
  if (phase == 0 && result != DXGI_ERROR_WAS_STILL_DRAWING) {
    CloseInterpolation(pending, result == S_OK ? InterpolationEnd::BASE_PRESENTED : InterpolationEnd::BASE_FAILED);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (tracing) {
    const auto* batch = pending.batch.get();
    const bool generated = phase != 0 && batch != nullptr && history_.has_value();
    TraceLoggingWrite(
        trace::Provider(), "StandaloneVfgDx12Present", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
        TraceLoggingUInt64(batch != nullptr ? batch->generation : generation_, "WindowGeneration"),
        TraceLoggingUInt64(presented_model_generation_, "ModelGeneration"),
        TraceLoggingUInt64(generation_, "OutputGeneration"),
        TraceLoggingUInt64(pending.source.epoch, "SourceEpoch"),
        TraceLoggingUInt64(pending.source.sequence, "SourceSequence"),
        TraceLoggingUInt64(pending.source.color_version, "ColorVersion"),
        TraceLoggingUInt64(generated ? history_->sequence : 0, "ReferenceSequence"),
        TraceLoggingUInt32(phase, "Phase"),
        TraceLoggingUInt32(batch != nullptr ? batch->multiplier : pending.run.Multiplier(current_settings_), "Multiplier"),
        TraceLoggingUInt32(buffer_index, "PhysicalBufferIndex"),
        TraceLoggingUInt32(ordinal, "PresentOrdinal"),
        TraceLoggingUInt32(sync, "SyncInterval"),
        TraceLoggingUInt32(flags, "PresentFlags"),
        TraceLoggingUInt32(output_limit_.target_fps, "OutputLimitFps"),
        TraceLoggingUInt8(static_cast<uint8_t>(output_limit_.owner), "OutputLimitOwner"),
        TraceLoggingUInt64(output_limit_.software_waits, "OutputLimitWaitCount"),
        TraceLoggingInt32(result, "HResult"),
        TraceLoggingUInt64(begin, "PresentBeginQpc"),
        TraceLoggingUInt64(end, "PresentEndQpc"),
        TraceLoggingUInt64(generated ? batch->ready_qpc[phase - 1] : 0, "ImageReadyQpc"),
        TraceLoggingBool(false, "OnlinePixelWitnessAvailable"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(worker_->d3d_done.Get()), "CopyFence"),
        TraceLoggingUInt64(copy_value, "CopyFenceValue"),
        TraceLoggingUInt64(pending.arrival_qpc, "SourceArrivalQpc"),
        TraceLoggingUInt64(!generated ? pending.final_color_producer_fence : 0, "FinalColorProducerFence"),
        TraceLoggingUInt64(!generated ? pending.final_color_producer_value : 0, "FinalColorProducerValue"),
        TraceLoggingUInt64(!generated ? pending.producer_completed_at_arrival : 0, "FinalColorProducerCompletedAtArrival"),
        TraceLoggingBool(!generated && pending.source.layered, "SeparateHostLayer"),
        TraceLoggingUInt32(static_cast<uint32_t>(preparation_), "Preparation"),
        TraceLoggingUInt64(!generated && batch != nullptr ? batch->closed_qpc : 0, "PhaseCloseQpc"),
        TraceLoggingUInt64(!generated && batch != nullptr ? batch->wait_wake_qpc : 0, "LastPhaseWaitWakeQpc"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->wait_phase : 0, "LastWaitPhase"),
        TraceLoggingUInt32(static_cast<uint32_t>(pending.end_reason), "PhaseCloseReason"),
        TraceLoggingUInt32(pending.considered_phases, "ConsideredPhaseMask"),
        TraceLoggingUInt32(pending.reachable_phases, "ReachablePhaseMask"),
        TraceLoggingBool(pending.reachable_base, "ReachableBase"),
        TraceLoggingUInt32(pending.playout_reason, "ProductPlayoutReason"),
        TraceLoggingUInt32(pending.playout_wake_count, "ProductPlayoutWakeCount"),
        TraceLoggingUInt32(pending.playout_calibrated_phases, "ProductPlayoutCalibratedPhaseMask"),
        TraceLoggingUInt32(pending.playout_clock_mode, "ProductPlayoutClockMode"),
        TraceLoggingUInt32(display_vrr_.status == DisplayVrrStatus::OK ? (display_vrr_.enabled ? 2u : 1u) : 0u,
                           "ProductPlayoutDriverVrrState"),
        TraceLoggingUInt32(static_cast<uint32_t>(display_vrr_.status), "ProductPlayoutDriverVrrStatus"),
        TraceLoggingInt32(display_vrr_.nvapi_status, "ProductPlayoutNvapiVrrStatus"),
        TraceLoggingUInt32(display_vrr_.display_id, "ProductPlayoutVrrDisplayId"),
        TraceLoggingBool(display_vrr_.requested, "ProductPlayoutDriverVrrRequested"),
        TraceLoggingBool(display_vrr_.in_vrr_mode, "ProductPlayoutDriverInVrrMode"),
        TraceLoggingUInt32(refresh_rate_.Numerator, "ProductPlayoutRefreshNumerator"),
        TraceLoggingUInt32(refresh_rate_.Denominator, "ProductPlayoutRefreshDenominator"),
        TraceLoggingUInt32(pending.playout_full_scan_minimum_us, "ProductPlayoutFullScanMinimumUs"),
        TraceLoggingBool(pending.playout_has_previous_base_scan, "ProductPlayoutHasPreviousBScan"),
        TraceLoggingBool(pending.playout_exhausted_without_image, "ProductPlayoutExhaustedWithoutImage"),
        TraceLoggingInt64(pending.playout_previous_base_scan_us, "ProductPlayoutPreviousBScanFromArrivalUs"),
        TraceLoggingInt64(pending.playout_preferred_advance_us, "ProductPlayoutPreferredAdvanceUs"),
        TraceLoggingInt64(pending.playout_target_us, "ProductPlayoutTargetFromArrivalUs"),
        TraceLoggingInt64(pending.playout_base_us, "ProductPlayoutBFromArrivalUs"),
        TraceLoggingInt64(pending.playout_baseline_us, "ProductPlayoutBaselineBFromArrivalUs"),
        TraceLoggingInt64(pending.playout_i1_forecast_us, "ProductPlayoutI1ForecastFromArrivalUs"),
        TraceLoggingInt64(pending.playout_wait_us, "ProductPlayoutWaitUs"),
        TraceLoggingInt64(pending.playout_source_period_us, "ProductPlayoutSourcePeriodUs"),
        TraceLoggingBool(pending.fixed_opportunity, "FixedOpportunity"),
        TraceLoggingBool(pending.observed_cadence, "ObservedCadence"),
        TraceLoggingUInt32(pending.optional_holds, "OptionalHoldCount"),
        TraceLoggingBool(pending.first_base_opportunity.has_value(), "HasBaseFirstOpportunity"),
        TraceLoggingInt64(pending.first_base_opportunity
                              ? static_cast<int64_t>(1000. * (pending.first_base_opportunity->time
                                                             - Milliseconds(pending.source.arrival)))
                              : 0, "BaseFirstOpportunityFromArrivalUs"),
        TraceLoggingInt64(pending.opportunity_us, "OpportunityFromArrivalUs"),
        TraceLoggingInt64(pending.opportunity_width_us, "OpportunityWidthUs"),
        TraceLoggingInt64(pending.natural_base_us, "NaturalBaseFromArrivalUs"),
        TraceLoggingUInt32(pending.remaining_at_close, "RemainingPhaseMaskAtClose"),
        TraceLoggingInt64(pending.phase_target_us, "PhaseTargetFromArrivalUs"),
        TraceLoggingUInt64(!generated ? pending.base_prepared_qpc : 0, "BasePreparedQpc"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(pending.base_readiness.fence.Get()), "CompleteBaseFence"),
        TraceLoggingUInt64(pending.base_readiness.value, "CompleteBaseFenceValue"),
        TraceLoggingUInt64(pending.base_readiness.completed, "CompleteBaseFenceCompletedAtPlan"),
        TraceLoggingInt64(!generated ? pending.base_target_us : 0, "BaseTargetFromArrivalUs"),
        TraceLoggingInt64(!generated ? pending.base_wait_us : 0, "BasePacingWaitUs"),
        TraceLoggingInt64(!generated ? pending.balanced_tail_base_probe_us : 0, "BalancedTailBaseProbeFromArrivalUs"),
        TraceLoggingUInt64(!generated ? pending.previous_phase_reported_qpc : 0, "PreviousPhaseReportedQpc"),
        TraceLoggingUInt32(!generated ? pending.previous_phase_reported_ordinal : 0, "PreviousPhaseReportedOrdinal"),
        TraceLoggingUInt32(!generated ? pending.base_feedback_probes : 0, "BaseFeedbackProbes"),
        TraceLoggingUInt32(generated ? pending.phase_feedback_ordinal : 0, "PhaseFeedbackOrdinal"),
        TraceLoggingUInt32(!generated ? pending.deferred_for_predecessor : 0, "DeferredForPredecessorMask"),
        TraceLoggingUInt32(!generated ? pending.skipped_for_predecessor : 0, "SkippedForPredecessorMask"),
        TraceLoggingUInt64(batch != nullptr ? reinterpret_cast<uintptr_t>(pending.images->input_ready.Get()) : 0, "InputFence"),
        TraceLoggingUInt64(!generated && batch != nullptr ? batch->input_ready_at_close_qpc : 0, "InputReadyAtCloseQpc"),
        TraceLoggingUInt64(batch != nullptr ? batch->input_value : 0, "InputFenceValue"),
        TraceLoggingUInt64(!generated && batch != nullptr ? batch->input_completed_at_close : 0, "InputFenceCompletedAtClose"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->submitted_at_close : 0, "SubmittedPhaseMaskAtClose"),
        TraceLoggingUInt64(generated ? reinterpret_cast<uintptr_t>(pending.images->image_ready.Get()) : 0, "ImageFence"),
        TraceLoggingUInt64(generated ? batch->ready_values[phase - 1] : 0, "ImageFenceValue"),
        TraceLoggingUInt64(generated ? pending.images->image_ready->GetCompletedValue() : 0, "ImageFenceCompletedAtPresent"),
        TraceLoggingInt64(std::chrono::duration_cast<std::chrono::microseconds>(pending.source.late_pacing_time).count(), "LatePacingUs"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->ready_at_close : 0, "ReadyPhaseMaskAtClose"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->accepted_phases : 0, "AcceptedPhaseMask"),
        TraceLoggingUInt32(!generated && batch != nullptr ? batch->busy_phases : 0, "BusyPhaseMask"),
        TraceLoggingBool(!generated && batch != nullptr && batch->finished_at_close, "WorkerFinishedAtClose"));
  }
#endif
  return result;
}

inline void Window::AcceptBase(Pending& pending, WindowReceiptDx12* receipt) noexcept {
  ++counters_.accepted_app_presents;
  ++counters_.base_callbacks;
  ++counters_.backend_sequence;
  receipt->backend_sequence = counters_.backend_sequence;
  counters_.last_source_epoch = pending.source.epoch;
  counters_.last_source_sequence = pending.source.sequence;
  if (pending.source.epoch != 0) {
    accepted_base_readiness_[pending.source.sequence % accepted_base_readiness_.size()] = std::move(pending.base_readiness);
    history_ = pending.source;
  } else {
    history_.reset();
  }
}

inline HRESULT Window::PresentStreamline(Pending& pending, UINT sync, UINT flags, WindowReceiptDx12* receipt,
                                         bool* base_attempted, const Backpressure* backpressure) noexcept {
  auto& output = *streamline_;
  auto* batch = pending.batch.get();
  // A blocked SL reader owns only its CUDA bank. Never queue a wait on the
  // display queue, which must still accept B while both banks are occupied.
  for (auto& read : output.direct_reads) {
    if (read && read->ProviderReadComplete()
        && worker_->CompletedDisplayReads() >= read->last_display_read.load(std::memory_order_acquire)) {
      read.reset();
    }
  }
  const auto free_read = std::ranges::find_if(output.direct_reads, [](const auto& read) { return !read; });
  const auto active = [&] {
    return SUCCEEDED(static_cast<HRESULT>(counters_.sdk_return_code)) && counters_.enabled && current_settings_.enabled
        && pending.source.epoch != 0 && pending.source.sequence != 0
        && (backpressure == nullptr || !backpressure->Cancelled())
        && SamePhysicalSettings(OutputSettings(), current_settings_, pending.run);
  };
  const auto cancelled = [&] {
    return batch->cancelled.load(std::memory_order_acquire) || !active();
  };
  std::array<ID3D12Resource*, StreamlineOutput::PHASES> images{};
  std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, StreamlineOutput::PHASES> footprints{};
  auto* gui = (batch == nullptr || !batch->overlay ? nullptr
               : batch->media ? batch->overlay->media_ui.Get() : batch->overlay->ui.Get());
  const bool packed = gui == nullptr && surface_.format == surface_.GeneratorFormat();
  // VFG publishes individual CUDA completions. SL accepts exactly one ordered
  // group. Only GUI composition or conversion needs intermediate textures.
  // The watchdog bounds a stalled model's hold on B.
  bool blocking_wait_failed = false;
  const auto stage = [&] {
    if (free_read == output.direct_reads.end() || batch == nullptr || pending.interpolation_closed
        || !pending.images || !history_ || batch->reference_sequence != history_->sequence
        || batch->multiplier < vfg::MIN_MULTIPLIER
        || batch->multiplier - 1 > output.maximum || batch->FirstPhase() != 1
        || batch->EndPhase() != batch->multiplier || cancelled()) return false;
    const auto budget = source_period_ > Clock::duration{}
        ? std::clamp<Clock::duration>(source_period_ * 2, std::chrono::milliseconds(17), STREAMLINE_PHASE_WAIT_MAX)
        : std::chrono::milliseconds(33);
    const auto start = Clock::now();
    const auto deadline = start + budget;
    const auto wait = [&](Clock::time_point at, Clock::time_point limit) noexcept -> DWORD {
      auto* changed = worker_->output_changed.get();
      const auto remaining = limit - at;
      const auto whole = std::chrono::floor<std::chrono::milliseconds>(remaining).count();
      if (whole > 0) return WaitForSingleObject(changed, static_cast<DWORD>(whole));
      // Do not round a fractional remainder up on every wake. The writer's
      // high-resolution timer also leaves CUDA free to wake us immediately.
      LARGE_INTEGER due{};
      due.QuadPart = -std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count() / 100);
      if (!timer_ || !SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE)) {
        // Keep the coarse fallback only inside the original wait and hard cap.
        const auto observed = Clock::now();
        if (observed >= limit) return WAIT_TIMEOUT;
        if (observed >= deadline || observed + std::chrono::milliseconds(1) > start + STREAMLINE_PHASE_WAIT_MAX) return WAIT_FAILED;
        return WaitForSingleObject(changed, 1);
      }
      const HANDLE events[]{changed, timer_.get()};
      const auto result = WaitForMultipleObjects(2, events, FALSE, 1);
      return result == WAIT_OBJECT_0 + 1 ? WAIT_TIMEOUT : result;
    };
    const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
    for (uint32_t phase = 1; phase < batch->multiplier; ++phase) {
      if (!WaitForStreamlinePhase(*batch, phase, start, deadline, nonblocking,
                                  [&] { return !active(); }, Clock::now, wait)) {
        blocking_wait_failed = !nonblocking;
        return false;
      }
      const auto index = phase - 1;
      const auto ready = batch->ready_values[index];
      const auto completed = pending.images->image_ready->GetCompletedValue();
      if (ready == 0 || completed == UINT64_MAX || completed < ready) return false;
      const auto& source = batch->outputs[index];
      if (packed) {
        images[index] = source.buffer.Get();
        footprints[index] = source.footprint;
        continue;
      }
      // Check as late as possible, when I1 can actually overwrite the
      // composited textures. A busy texture drops only this optional group.
      if (index == 0 && output.input_value != 0) {
        if (!output.input_fence || output.input_fence->GetCompletedValue() < output.input_value) return false;
        output.input_fence.Reset();
        output.input_value = 0;
      }
      auto& image = output.images[index];
      if (image == nullptr) {
        constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
        const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
            .Width = surface_.width, .Height = surface_.height, .DepthOrArraySize = 1, .MipLevels = 1,
            .Format = surface_.format, .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
        if (FAILED(worker_->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&image)))) return false;
      }
      uint64_t read = 0;
      if (CopyToBackbuffer(nullptr, D3D12_RESOURCE_STATE_COMMON, &source, gui, nonblocking,
                           nullptr, &read, {}, image.Get()) != S_OK) return false;
      images[index] = image.Get();
    }
    return !cancelled();
  };
  const bool staged = stage();
  const bool paced = active();
  const auto count = staged && paced ? batch->multiplier - 1 : 0u;
  if (++output.present_id == 0) ++output.present_id;
  sl_output::Inputs inputs;
  inputs.frame = {.base = {.texture = pending.base.Get(), .state = pending.base_state},
                  .source_epoch = pending.source.epoch, .source_sequence = pending.source.sequence,
                  .color_version = pending.source.color_version, .present_id = output.present_id,
                  .interpolations = count, .color_space = surface_.space, .enabled = count != 0, .color_only = true};
  inputs.frame.constants.resetHistory = history_ ? 0u : 1u;
  if (packed && count != 0) inputs.footprints = std::span(footprints).first(count);
  sl_output::Submission submission;
  HRESULT result = S_OK;
  // Passing no source releases SL's resources. A previous busy or rejected
  // Present can still have a GPU input read even if it delivered no image.
  if (!paced && output.pending_reads) {
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0
        && ((output.input_fence && output.input_fence->GetCompletedValue() < output.input_value)
            || std::ranges::any_of(output.direct_reads, [](const auto& read) { return read != nullptr; }))) {
      receipt->generation_scheduled = false;
      return DXGI_ERROR_WAS_STILL_DRAWING;
    }
    result = RetireStreamlineInputs();
    counters_.sdk_return_code = static_cast<uint32_t>(result);
    if (FAILED(result)) receipt->result = WindowResult::FAILED;
  }
  if (SUCCEEDED(result)) {
    std::scoped_lock lock(flip_mutex_);
    if (base_attempted != nullptr) *base_attempted = true;
    result = output.session->Present(chain_.Get(), sync, flags, paced ? &inputs : nullptr,
                                     std::span(images).first(count), &submission);
    if (count != 0) output.pending_reads = true;
  }
  HRESULT retirement = S_OK;
  if (packed && count != 0) {
    batch->provider_input = std::move(submission.host.input_fence);
    batch->provider_value = submission.host.input_value;
    *free_read = pending.batch;
    retirement = display_recordings_.SealProviderRead(*batch, *pending.images);
    if (FAILED(retirement)) counters_.sdk_return_code = static_cast<uint32_t>(retirement);
  } else if (count != 0 && submission.host.input_value != 0) {
    output.input_fence = std::move(submission.host.input_fence);
    output.input_value = submission.host.input_value;
  }
  // Busy owes only B after provider submission or a failed blocking wait.
  // Never replay recorded reads or restart the watchdog on a retry.
  if (result == DXGI_ERROR_WAS_STILL_DRAWING && (count != 0 || blocking_wait_failed)) {
    CloseInterpolation(pending, InterpolationEnd::NO_SLOT);
  }
  const bool confirmed = result == S_OK && SUCCEEDED(retirement) && count != 0 && submission.interpolated
      && submission.host.presented == count + 1;
  {
    std::scoped_lock lock(output.rate_mutex);
    if (confirmed) output.rate.status.delivered = count + 1;
    const auto rejected = output.session->TakeRejectedInterpolations();
    if (rejected != 0) output.rate.Refuse(rejected + 1);
  }
  pacing_owner_ = confirmed ? PacingOwner::STREAMLINE : PacingOwner::UNCONFIRMED;
  counters_.last_present_result = result;
  receipt->generation_scheduled = confirmed;
  if (confirmed) {
    generated_presents_ += count;
    counters_.generated_callbacks += count;
    pending.next_phase = batch->EndPhase();
    receipt->result = WindowResult::READY;
  } else if (receipt->result == WindowResult::READY) {
    receipt->result = WindowResult::WARMING;
  }
  if (result != DXGI_ERROR_WAS_STILL_DRAWING) {
    CloseInterpolation(pending, result == S_OK ? InterpolationEnd::BASE_PRESENTED : InterpolationEnd::BASE_FAILED);
    if (result == S_OK) {
      closed_mode_ = confirmed ? ClosedMode{.multiplier = count + 1, .model = batch->model} : ClosedMode{};
      AcceptBase(pending, receipt);
    } else {
      ResetHistory();
    }
    pending_.reset();
  }
  PublishStatus();
  return result;
}

inline HRESULT Window::Present(UINT sync, UINT flags, WindowReceiptDx12* receipt, bool* base_attempted,
                               const Backpressure* backpressure) noexcept {
  namespace playout = pacing::playout;
  if (base_attempted != nullptr) *base_attempted = false;
  if ((flags & DXGI_PRESENT_TEST) != 0) return Test(sync, flags);
  if (!pending_ || pending_->base == nullptr || receipt == nullptr) return DXGI_ERROR_INVALID_CALL;
#if defined(NR_NEXUS_DEV_CONTROL)
  present_flags_ = flags;
#endif
  auto& pending = *pending_;
  const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  const bool allow_tearing = (flags & DXGI_PRESENT_ALLOW_TEARING) != 0;
  const UINT generated_flags = DXGI_PRESENT_DO_NOT_WAIT | (flags & DXGI_PRESENT_ALLOW_TEARING);
  const auto cancelled = [&] {
    return (backpressure != nullptr && backpressure->Cancelled())
        || (pending.batch != nullptr && pending.batch->cancelled.load(std::memory_order_acquire));
  };
  const auto source_budget_active = [&] {
    return backpressure != nullptr
        && backpressure->SourceBudgetMatches(current_settings_, pending.source.epoch, pending.source.sequence)
        && (!backpressure->driver_clock || backpressure->driver_clock == DriverClock(sync, flags));
  };
  const auto retiring_output = [&] {
    return backpressure != nullptr && backpressure->draining.load(std::memory_order_acquire);
  };
  const auto base_copy_failed = [&](HRESULT result) {
    if (!pending.async_intake && result != DXGI_ERROR_WAS_STILL_DRAWING) {
      CloseInterpolation(pending, InterpolationEnd::BASE_FAILED);
      pending_.reset();
      ResetHistory();
    }
    PublishStatus();
    return result;
  };
  const auto report_base_read = [&] {
    if (pending.last_read != 0) {
      receipt->first_read_fence = worker_->d3d_done.Get();
      receipt->first_read_value = pending.last_read;
    }
  };
  if (streamline_) {
    ApplySettings(OutputSettings(), pending.run.multiplier != 0);
    if (pending.copied_to != chain_->GetCurrentBackBufferIndex()) {
      const auto copied = PrepareBaseCopy(pending, nonblocking);
      if (copied != S_OK) return base_copy_failed(copied);
    }
    report_base_read();
    return PresentStreamline(pending, sync, flags, receipt, base_attempted, backpressure);
  }
  if (pacing_sync_ != sync || pacing_tearing_ != allow_tearing
      || (hwnd_ != nullptr && MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST) != monitor_)) {
    pacing_sync_ = sync;
    pacing_tearing_ = allow_tearing;
    ResetDisplayClock();
  }
  RefreshDisplayVrr();

  for (;;) {
    ApplySettings(OutputSettings(), pending.run.multiplier != 0);
    const bool cancel_output = cancelled();
    const bool retire_output = retiring_output();
    // An actual resize/close drains accepted B and retires the clock.
    // A canceled model/source still owes its B on the live physical clock.
    const auto cap = (!retire_output && current_settings_.enabled
                          && (counters_.enabled || output_limit_.owner == PacingOwner::NEXUS)
                          && surface_.SupportsInterpolation() ? current_settings_.output_fps : 0u);
    applied_auto_limit_.store(current_settings_.linked_auto_limit ? cap : 0u, std::memory_order_release);
    if (cap != output_limit_.target_fps) {
      if (display_vrr_.status == DisplayVrrStatus::OK && display_vrr_.in_vrr_mode) {
        // A new source pacing contract changes queue residency. Timing from
        // the saturated queue is not a display-tail sample of the new one.
        base_display_timing_ = {};
        call_to_scan_ = {};
        reported_base_timing_ = {};
        display_cost_ = {};
      }
      if (cap != 0) game_cadence_ = {};
      output_limit_ = {.target_fps = cap, .owner = (cap != 0 ? PacingOwner::NEXUS : PacingOwner::UNCONFIRMED)};
      last_output_budget_wait_ = {};
      next_budget_submission_.reset();
      last_vrr_scan_slot_.reset();
      // The new cap applies prospectively. The first new call still uses
      // the last physical call as its pacing anchor.
      physical_presents_.Reset();
      output_period_ = {};
      if (fixed_clock_.IsValid()) {
        const auto phase = fixed_clock_.PhaseAt(refresh_ordinal_);
        fixed_clock_.Reset(refresh_ordinal_, Milliseconds(refresh_clock_at_),
                            refresh_rate_.Numerator, refresh_rate_.Denominator, cap, phase, refresh_exact_time_);
      }
      AdvancePacingEpoch();
    }
    ObserveOutput();
    physical_presents_.SetDisplayEpoch(pacing_epoch_);
    const auto sampled = Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
    pending.decision_begin_qpc = (xefg_stage_timing::Enabled() ? xefg_stage_timing::Qpc() : 0);
#endif
    const auto now = Milliseconds(sampled);
    ObserveBaseReadiness(&pending.base_readiness, sampled);
    const bool full_base_ready = !pending.base_readiness.Pending() && pending.base_readiness.completed != UINT64_MAX;
    auto* batch = pending.batch.get();
    const bool paired = (batch != nullptr && pending.images != nullptr && !pending.interpolation_closed && !cancel_output
                         && history_ && pending.source.epoch == history_->epoch
                         && pending.source.sequence == history_->sequence + 1 && batch->reference_sequence == history_->sequence);
    const auto multiplier = (paired ? batch->multiplier : pending.run.Multiplier(current_settings_));
    // At 2x Nexus paces the pair. Keep the player's preference for a later
    // higher-multiplier group, and leave the independent external cap alone.
    const bool prefer_driver_pacing = current_settings_.prefer_driver_pacing && multiplier > vfg::MIN_MULTIPLIER;
    const auto exact_cycle = (history_ ? Milliseconds(pending.source.source_clock - history_->source_clock) : 0.);
    const auto time_of_source = Milliseconds(pending.source.source_clock);
    const double source_step = Milliseconds(source_period_) / std::max(multiplier, 1u);
    const double observed_display_period = variable_refresh_.PeriodMs();
    const double min_display_step = (observed_display_period > 0. ? observed_display_period
                                     : source_step > 0. ? source_step : 1.);
    const double cap_period = (cap != 0 ? 1000. / cap : 0.);
    const bool driver_vrr_active = display_vrr_.status == DisplayVrrStatus::OK && display_vrr_.enabled;
    const bool fixed = (!allow_tearing && !driver_vrr_active && fixed_clock_.IsValid() && !cancel_output
                        && (paired || pending.playout || cap != 0));
    const auto driver_token = DriverClock(sync, flags);
    const auto driver_fps = static_cast<uint32_t>(driver_token);
    const bool driver_group = driver_fps && !fixed && paired && !batch->media && !cancel_output
        && last_physical_epoch_ == pacing_epoch_ && last_output_submitted_ != Clock::time_point{};
    const auto driver_period = driver_group ? 1000. / driver_fps : 0.;
    const bool driver_paces_source = driver_group && backpressure && backpressure->driver_clock != 0
        && backpressure->accepted_before_source_due && source_budget_active();
    const bool source_paced = (!driver_group && !fixed && cap != 0 && paired && !batch->media && source_budget_active());
    const bool vrr_cap = (driver_vrr_active && display_vrr_.in_vrr_mode && cap != 0 && refresh_rate_.Denominator != 0
                          && static_cast<uint64_t>(cap) * refresh_rate_.Denominator <= refresh_rate_.Numerator);
    const bool group_borrow = source_paced;
    const bool paid_vrr = source_paced && vrr_cap;
    const double step = (source_paced ? min_display_step : std::max(min_display_step, cap_period));
    const double fixed_budget_wait_floor = (fixed && cap != 0 && last_output_submitted_ != Clock::time_point{}
                                                ? Milliseconds(last_output_submitted_) + cap_period : now);
    // The flag permits tearing but gives no evidence that any submitted image
    // tore. Without a full-frame contract keep the scan outcome unconfirmed.
    const auto scan_mode = (fixed || (sync != 0 && !allow_tearing)
                                ? playout::ScanMode::FULL_FRAME : playout::ScanMode::UNCONFIRMED);
    const auto full_scan_ms = (scan_mode == playout::ScanMode::FULL_FRAME
        && refresh_rate_.Numerator != 0 && refresh_rate_.Denominator != 0
        ? 1000. * refresh_rate_.Denominator / refresh_rate_.Numerator : 0.);
    const bool prior_scan_here = last_physical_epoch_ == pacing_epoch_ && last_output_scan_ != Clock::time_point{};
    const auto previous_output_lower_bound = prior_scan_here ? last_output_scan_ : last_output_submit_begin_;
    const auto earliest_distinct_scan = (!fixed && full_scan_ms > 0. && previous_output_lower_bound != Clock::time_point{}
        ? Milliseconds(previous_output_lower_bound) + full_scan_ms : now);
    const auto current_buffer = chain_->GetCurrentBackBufferIndex();
    const bool base_staged = pending.copied_to == current_buffer;
    const auto& base_copy = pending.base_readiness;
    const bool staged_copy_pending = base_staged && base_copy.display_copy != 0 && base_copy.display_ready == Clock::time_point{};
    // The source can be ready while the copy into this particular backbuffer
    // is still queued. Only a retired copy can certify its fixed scan slot.
    const bool base_slot_ready = full_base_ready && (!fixed || !staged_copy_pending);
    const auto base_display_cost = base_display_timing_.Estimate();
    const playout::PresentationWork image_work{.record_ms = Milliseconds(copy_cost_),
        .gpu_copy_ms = Milliseconds(base_copy_gpu_cost_), .submit_ms = Milliseconds(submit_cost_),
        .display_ms = (fixed || driver_group ? 0. : Milliseconds(display_cost_ > Clock::duration{} ? display_cost_ : base_display_cost)),
        .after_receipt_ms = (driver_group ? Milliseconds(post_driver_return_[1]) : 0.)};
    const double copy_submit = Milliseconds(copy_cost_ + submit_cost_ + base_copy_gpu_cost_);
    const double image_tail = copy_submit + image_work.display_ms;
    const double base_tail = (base_staged && !staged_copy_pending ? Milliseconds(submit_cost_) : copy_submit)
        + (driver_group ? Milliseconds(post_driver_return_[0]) : fixed ? 0. : Milliseconds(base_display_cost));
    const double timer_tail = Milliseconds(timer_latency_);
    const auto rolling_due = physical_presents_.Earliest(cap);
    const auto rolling_floor = Milliseconds(rolling_due);
    const bool compare_full_scan_budget = vrr_cap && !group_borrow && full_scan_ms > 0. && !cancel_output;
    if (rolling_due > sampled && full_base_ready && !staged_copy_pending && !compare_full_scan_budget) {
      // A ready B held by this shared output budget must not teach the source
      // clock to aim later on subsequent pairs.
      pending.base_blocked_by_output_limit = true;
    }
    std::optional<playout::SubmitBudget> physical_budget;
    const auto previous_call_tail = (prior_scan_here
        ? last_output_scan_ - last_output_submit_begin_ : call_to_scan_[last_physical_phase_]);
    const auto quota_tail = [&](uint32_t phase) {
      if (!vrr_cap) return 0.;
      if (call_to_scan_[phase] > Clock::duration{}) return Milliseconds(call_to_scan_[phase]);
      if (paid_vrr) {
        const auto residual = phase == 0 ? base_display_cost : display_cost_;
        return Milliseconds(submit_cost_ + residual);
      }
      return Milliseconds(previous_call_tail);
    };
    // Scheduling can learn from the polling interval without changing the
    // one-second display ledger or spending the same allowance any earlier.
    const auto call_tail = [&](uint32_t phase) {
      if (paid_vrr && phase == 0) {
        if (const auto observed = reported_base_timing_.Tail(pacing_epoch_)) return *observed;
      }
      return quota_tail(phase);
    };
    if (cap != 0 && !driver_group) {
      auto next_submit = next_budget_submission_.value_or(now);
      if (!next_budget_submission_ && last_output_submit_begin_ != Clock::time_point{}) {
        next_submit = Milliseconds(last_output_submit_begin_) + (vrr_cap ? 0. : cap_period);
      }
      physical_budget = playout::SubmitBudget{next_submit, cap_period};
      if (vrr_cap && !group_borrow && last_output_submit_begin_ != Clock::time_point{}) {
        physical_budget = physical_budget->WithVrrSpacing(Milliseconds(last_output_submit_begin_ + previous_call_tail),
            last_vrr_scan_slot_, 1000. * refresh_rate_.Denominator / refresh_rate_.Numerator);
      }
    }
    std::optional<playout::DriverReturnBudget> driver_output;
    uint64_t predecessor_copy = 0;
    if (driver_group) {
      playout::PresentationWork image{.record_ms = Milliseconds(copy_cost_), .gpu_copy_ms = Milliseconds(base_copy_gpu_cost_),
          .submit_ms = Milliseconds(submit_cost_), .after_receipt_ms = Milliseconds(post_driver_return_[1])};
      auto base = image;
      base.after_receipt_ms = Milliseconds(post_driver_return_[0]);
      const auto local_floor = std::max(rolling_due, vrr_cap ? physical_presents_.DisplayCallFloor(cap, {}) : Clock::time_point{});
      const auto after_image = std::max(physical_presents_.Earliest(cap, sampled),
          vrr_cap ? physical_presents_.DisplayCallFloor(cap, {}, sampled) : Clock::time_point{});
      std::optional<double> queued_base_copy_ready;
      if (multiplier == vfg::MIN_MULTIPLIER) {
        std::array<const BaseReadiness*, 3> queued{};
        size_t count = 0;
        for (const auto& prior : accepted_base_readiness_) {
          if (prior.display_copy != 0 && prior.display_ready == Clock::time_point{}) queued[count++] = &prior;
        }
        if (staged_copy_pending) queued[count++] = &base_copy;
        if (count != 0) {
          const auto done = worker_->d3d_done->GetCompletedValue();
          std::sort(queued.begin(), queued.begin() + count, [](const auto* x, const auto* y) {
            return x->display_copy < y->display_copy;
          });
          for (size_t i = 0; i < count; ++i) {
            const auto& copy = *queued[i];
            if (done != UINT64_MAX && done >= copy.display_copy) continue;
            const auto copy_start = std::max(copy.display_submitted, copy.observed_ready);
            // Fence order is the physical queue order. Later Bs pay their
            // own copy after the remaining work of each unretired predecessor.
            const auto expected = base.CopyReadyAt(Milliseconds(copy_start), queued_base_copy_ready);
            if (done == UINT64_MAX || copy.Pending() || copy.completed == UINT64_MAX
                || copy_start == Clock::time_point{} || expected <= now) {
              // A pending B can otherwise force another immediate B every turn.
              // Recheck the queue when its copy retires or a usable ETA arrives.
              if (done != UINT64_MAX && copy.completed != UINT64_MAX && !pending.run.dynamic
                  && !nonblocking && !pending.retry_phase && !pending.copied_to && !pending.generated_copy) {
                predecessor_copy = queued[count - 1]->display_copy;
              }
              queued_base_copy_ready = std::numeric_limits<double>::infinity();
              break;
            }
            queued_base_copy_ready = expected;
          }
        }
      }
      driver_output.emplace(playout::DriverReturnBudget{
          .period_ms = driver_period, .last_return = Milliseconds(last_output_submitted_), .image = image, .base = base,
          .local_call_floor = Milliseconds(local_floor), .following_local_floor = Milliseconds(after_image), .wake_tail_ms = timer_tail,
          .grant_lateness_ms = Milliseconds(physical_return_clock_.ObservedGrantLateness()), .pacing_source_return = driver_paces_source,
          .full_scan_ms = full_scan_ms, .first_scan_at = earliest_distinct_scan,
          .queued_base_copy_ready_at = queued_base_copy_ready, .pending_predecessor = predecessor_copy != 0});
    }
    const bool external_tearing = driver_output && cap == 0 && sync == 0 && allow_tearing;
    const bool observe_early_snapshot = external_tearing && prefer_driver_pacing && flip_target_;
    // This snapshot was confirmed ready while an older group owned the output.
    // Its B-only clock includes work on this picture, not the older batch's grants.
    std::optional<double> metered_natural;
    if (observe_early_snapshot && full_base_ready && base_copy.ready_driver_clock == driver_token
        && post_meter_return_[0] > Clock::duration{}) {
      metered_natural = Milliseconds(base_copy.ready_before_owner + copy_cost_
                                     + std::max(base_copy_gpu_cost_, submit_cost_) + post_meter_return_[0]);
    }
    std::optional<playout::PaidGroupOutput> paid_output;
    if (paid_vrr && physical_budget && !cancel_output) {
      auto image = image_work;
      // A matched call-to-scan includes the work still outstanding at the
      // call. Keep the separately queued copy, but do not add B's old tail to I.
      image.display_ms = 0.;
      auto base = image;
      base.display_ms = (reported_base_timing_.Tail(pacing_epoch_) || call_to_scan_[0] > Clock::duration{})
          ? 0. : Milliseconds(base_display_cost);
      const auto base_tail_ms = call_tail(0);
      const auto following_floor = std::max(physical_presents_.Earliest(cap, sampled),
          physical_presents_.DisplayCallFloor(cap, TimeAt(quota_tail(0)).time_since_epoch(), sampled));
      paid_output.emplace(playout::PaidGroupOutput{.period_ms = cap_period, .full_scan_ms = full_scan_ms,
          .first_scan = earliest_distinct_scan, .base_call_tail_ms = base_tail_ms,
          .following_base_call_floor = Milliseconds(following_floor), .source_next = physical_budget->next_at,
          .one_per_second = cap == 1,
          .image = image, .base = base,
          .base_only = base.WithCopyProgress(base_staged, base_staged && !staged_copy_pending),
          .base_call_floor = Milliseconds(std::max(rolling_due,
              physical_presents_.DisplayCallFloor(cap, TimeAt(quota_tail(0)).time_since_epoch()))),
          .retained_base_at = (pending.playout_clock_epoch == pacing_epoch_ ? pending.retained_paid_base_at : std::nullopt),
          .following_image_call_floor = Milliseconds(std::max(physical_presents_.Earliest(cap, sampled),
              physical_presents_.DisplayCallFloor(cap, {}, sampled))),
          .after_two_call_floor = Milliseconds(std::max(physical_presents_.Earliest(cap, sampled, sampled),
              physical_presents_.DisplayCallFloor(cap, TimeAt(quota_tail(0)).time_since_epoch(), sampled, sampled))),
          .rolling_limit = cap, .wake_tail_ms = timer_tail});
    }
    // A paid source reserves one group; B-only and unpaid sources reserve
    // individual calls. Both spend the same one-second physical allowance.
    std::optional<playout::CappedOutput> capped_output;
    std::optional<playout::SourceGroupCredit> source_credit;
    if (group_borrow && !vrr_cap && physical_budget && !cancel_output) {
      const bool matched = call_to_scan_[0] > Clock::duration{};
      auto meter = *physical_budget;
      meter.mode = playout::SubmitBudget::Mode::SOURCE_GROUP;
      source_credit = playout::SourceGroupCredit{.budget = meter,
          .following_base = {.record_ms = Milliseconds(copy_cost_), .gpu_copy_ms = Milliseconds(base_copy_gpu_cost_),
                            .submit_ms = Milliseconds(submit_cost_), .display_ms = matched ? 0. : Milliseconds(base_display_cost)},
          .base_call_to_scan_ms = matched ? Milliseconds(call_to_scan_[0]) : 0.,
          .following_writable = Milliseconds(physical_presents_.Earliest(cap, sampled)),
          .successor_writable = Milliseconds(physical_presents_.Earliest(cap, sampled, sampled)),
          .first_scan = full_scan_ms > 0. ? earliest_distinct_scan : 0., .fps = cap};
    }
    playout::PresentationWork capped_base_work;
    if (physical_budget && !fixed && !cancel_output && !group_borrow) {
      const playout::PresentationWork base_work{.record_ms = Milliseconds(copy_cost_),
          .gpu_copy_ms = Milliseconds(base_copy_gpu_cost_), .submit_ms = Milliseconds(submit_cost_),
          .display_ms = Milliseconds(base_display_cost)};
      auto image_work = base_work;
      image_work.after_receipt_ms = Milliseconds(display_cost_);
      capped_output = playout::CappedOutput{.budget = *physical_budget, .image = image_work,
                                            .following_base = base_work,
                                            .first_scan_at = (full_scan_ms > 0. ? std::optional(earliest_distinct_scan) : std::nullopt),
                                            .base_call_to_scan_ms = call_tail(0)};
      capped_output->budget.next_at = std::max(capped_output->budget.next_at, rolling_floor);
      capped_base_work = base_work;
      if (base_staged) {
        capped_base_work.record_ms = 0.;
        if (!staged_copy_pending) capped_base_work.gpu_copy_ms = 0.;
      }
      if (vrr_cap && full_base_ready && !staged_copy_pending) {
        const auto open = capped_output->BaseDisplayAt(capped_base_work, now, now);
        const auto limited = capped_output->BaseDisplayAt(capped_base_work, now,
                                                          capped_output->budget.Earliest(0, call_tail(0)));
        if (limited > open) {
          pending.base_blocked_by_output_limit = true;
          if (!pending.first_base_opportunity && !output_queued_ && !pending.generated_copy
              && (last_picture_.source != pending.source.sequence || last_picture_.IsBase())) {
            // This B is ready on the writable original buffer. Its *uncapped*
            // projected opportunity still teaches the source clock; the wait we own does not.
            pending.first_base_opportunity = SlotTime{open, pacing::exact::Rational::FromLegacyMilliseconds(open)};
          }
        }
      }
    }
    const double carried_floor = (fixed && physical_budget && next_budget_submission_
        && last_output_submit_begin_ != Clock::time_point{}
        ? physical_budget->FixedCarryFloor(now, Milliseconds(last_output_submit_begin_)) : now);
    const auto fixed_carry_floor = (fixed ? std::max(carried_floor, rolling_floor) : carried_floor);
    const double writable = std::max({now, fixed_budget_wait_floor, fixed_carry_floor,
                                      (source_paced ? rolling_floor : now)});

    std::array<playout::Opportunity, pacing::MAX_SLOTS> opportunities{};
    std::array<int64_t, pacing::MAX_SLOTS> ordinals{};
    size_t opportunity_count = 0;
    if (fixed) {
      auto ordinal = fixed_clock_.FirstAtOrAfter(fixed_carry_floor);
      if (ordinal && last_fixed_slot_ && *ordinal <= *last_fixed_slot_) {
        ordinal = *last_fixed_slot_ + 1;
      }
      if (ordinal && !fixed_clock_.Allowed(*ordinal)) {
        ordinal = fixed_clock_.NextAllowed(*ordinal);
      }
      while (ordinal && opportunity_count < opportunities.size()) {
        const auto display = fixed_clock_.TimeOf(*ordinal);
        const auto writable_at = std::max(fixed_carry_floor, display - fixed_clock_.PeriodMs());
        opportunities[opportunity_count] = {.display_at = display, .writable_at = writable_at};
        ordinals[opportunity_count++] = *ordinal;
        ordinal = fixed_clock_.NextAllowed(*ordinal);
      }
    }
    if (opportunity_count == 0) {
      // The current physical owner may attempt this write. Actual backbuffer
      // acquisition and Present report pressure; the estimated B tail is not
      // a minimum time between two writes or proof that either will scan.
      const auto capped_display = (capped_output
          ? capped_output->BaseDisplayAt(capped_base_work, now, capped_output->budget.Earliest(0, call_tail(0))) : now);
      opportunities[0] = {.display_at = std::max({writable + base_tail, earliest_distinct_scan, capped_display}),
                          .writable_at = writable};
      opportunity_count = 1;
    }
    const auto first_base = std::find_if(opportunities.begin(), opportunities.begin() + opportunity_count,
        [&](const auto& opportunity) {
          return std::max(now, opportunity.writable_at) + base_tail <= opportunity.display_at;
        });
    const auto base_opportunities_end = opportunities.begin() + opportunity_count;
    const auto baseline_b = (first_base != base_opportunities_end ? first_base->display_at : opportunities[0].display_at);
    if (!pending.first_base_opportunity && !pending.base_blocked_by_output_limit
        && full_base_ready && !staged_copy_pending && first_base != base_opportunities_end
        && (last_picture_.source != pending.source.sequence || last_picture_.IsBase())
        && first_base->writable_at <= now) {
      const auto i = static_cast<size_t>(first_base - opportunities.begin());
      pending.first_base_opportunity = SlotTime{baseline_b, (fixed ? fixed_clock_.ExactTimeOf(ordinals[i])
          : pacing::exact::Rational::FromLegacyMilliseconds(baseline_b))};
    }

    playout::Choice choice{.action = playout::Action::BASE, .display_at = baseline_b};
    uint32_t published = 0, readable = 0;
    std::array<playout::Phase, vfg::MAX_OUTPUT_SLOTS> phases{};
    size_t phase_count = 0;
    std::optional<double> successor_due, capped_successor_natural;
    std::optional<FlipMeterPlan> flip_candidate;
    bool flip_paces = false;
    bool stale_driver_cost = false;
    bool flip_starts_at_physical_floor = false, prepare_uncapped_flip_first = false;
    double flip_first_tail = 0.;
    std::optional<double> flip_latest_meter_call, flip_prepared_copy_ready;
    const auto* next = ReadySuccessor(pending, backpressure, observe_early_snapshot ? driver_token : 0);
    const auto planned_successor = (next != nullptr ? next->value : 0);
    if (next != nullptr) {
      const auto next_interval = std::max(Clock::duration{1}, next->arrival - pending.source.arrival - pending.source.late_pacing_time);
      const auto natural_next = Milliseconds(pending.source.source_clock + next_interval + source_to_output_.value_or(Clock::duration{}));
      if (capped_output || paid_output) {
        capped_successor_natural = natural_next;
      } else {
        successor_due = std::max(natural_next, baseline_b + (fixed ? step : 0.));
      }
    }
    if (paired) {
      const bool prepare_continuous = !fixed && !batch->media && !capped_output && !paid_output && !cancel_output;
      published = batch->ready_phases.load(std::memory_order_acquire);
      const auto completed = pending.images->image_ready->GetCompletedValue();
      const auto failed = pending.failed_phases | batch->unavailable_phases.load(std::memory_order_acquire);
      const bool finished = batch->finished.load(std::memory_order_acquire);
      const auto completed_copy = (pending.generated_copy || (pending.uncapped_meter_copy
          && pending.flip_plan && pending.flip_plan->uncapped_tearing) ? worker_->d3d_done->GetCompletedValue() : 0);
      if (completed != UINT64_MAX) {
        for (auto i = pending.next_phase; i < batch->EndPhase(); ++i) {
          const auto bit = 1u << i;
          if ((failed & bit) != 0) continue;
          const bool gpu_readable = (published & bit) != 0 && batch->ready_values[i - 1] != 0
              && batch->ready_values[i - 1] <= completed;
          if (!gpu_readable && finished) continue;
          if (gpu_readable) {
            readable |= bit;
          }
          const bool staged = pending.generated_copy && pending.generated_copy->phase == i
              && pending.generated_copy->destination == current_buffer;
          const bool copy_retired = staged && pending.generated_copy->read_done != 0
              && completed_copy >= pending.generated_copy->read_done && completed_copy != UINT64_MAX;
          const auto work = image_work.WithCopyProgress(staged, copy_retired);
          const auto& stages = batch->phases[i - 1].entered;
          const auto evaluation_begin = stages[static_cast<size_t>(ModelStage::SUBMITTING)].load(std::memory_order_acquire);
          const auto export_submitted = stages[static_cast<size_t>(ModelStage::CUDA)].load(std::memory_order_acquire);
          const double phase_call_tail = (driver_group ? Milliseconds(submit_cost_ + post_driver_return_[1]) : prepare_continuous
              ? Milliseconds(call_to_scan_[i] > Clock::duration{} ? call_to_scan_[i] : submit_cost_ + display_cost_)
              : call_tail(i));
          phases[phase_count++] = {.index = i,
                                  .state = (gpu_readable ? playout::PhaseState::READABLE : playout::PhaseState::IN_FLIGHT),
                                  .readable_at = (gpu_readable ? std::optional(now) : std::nullopt),
                                   .tail_ms = (prepare_continuous ? std::max(work.Project(0., 0.).display_at,
                                       work.record_ms + phase_call_tail)
                                       : work.record_ms + work.gpu_copy_ms + work.submit_ms + work.display_ms),
                                  .submit_tail_ms = work.record_ms + work.submit_ms,
                                  .not_before = (batch->media
                                      ? std::optional(Milliseconds(batch->media->PhaseDue(i, batch->multiplier)))
                                      : std::nullopt),
                                   .copy_enqueued = staged, .copy_retired = copy_retired, .call_to_scan_ms = phase_call_tail,
                                   .physical_submit_ms = work.submit_ms,
                                   .evaluation_started = evaluation_begin != Clock::time_point{} && evaluation_begin <= sampled,
                                   .export_submitted = export_submitted != Clock::time_point{} && export_submitted <= sampled};
          if (source_credit) {
            phases[phase_count - 1].paid_call_floor = std::max(rolling_floor, source_credit->budget.Earliest(multiplier - 1));
          } else if (vrr_cap && physical_budget) {
            const auto display_floor = Milliseconds(physical_presents_.DisplayCallFloor(cap, TimeAt(quota_tail(i)).time_since_epoch()));
            phases[phase_count - 1].paid_call_floor = std::max(rolling_floor, display_floor);
            if (!paid_output || !base_slot_ready || pending.retry_phase == 0u
                || (pending.playout && pending.playout_clock_epoch != pacing_epoch_)) {
              auto budget = *physical_budget;
              if (group_borrow) budget.mode = playout::SubmitBudget::Mode::SOURCE_GROUP;
              phases[phase_count - 1].paid_call_floor = std::max(phases[phase_count - 1].paid_call_floor,
                                                               budget.Earliest(multiplier - 1, call_tail(i)));
            }
          }
        }
      }
      const playout::Source identity{generation_, pending.source.epoch, pending.source.sequence, batch->generation};
      if (!pending.playout) {
        if (playout_service_generation_ != batch->generation || playout_service_timing_class_ != batch->TimingClass()) {
          playout_service_timing_class_ = batch->TimingClass();
          playout_service_generation_ = batch->generation;
          playout_service_cache_ = {};
          phase_publication_cache_ = {};
        }
        const auto queued_at = (batch->queued_at == Clock::time_point{} ? now : Milliseconds(batch->queued_at));
        const auto dispatched = batch->dispatch_at.load(std::memory_order_acquire);
        const bool started = dispatched != Clock::time_point{} && dispatched <= sampled;
        std::array<double, pacing::MAX_FORECAST_SAMPLES> i1_timing{};
        size_t conditioned = 0;
        bool measured_service = false;
        {
          std::shared_lock lock(worker_->mutex, std::try_to_lock);
          if (lock.owns_lock() && worker_->timing_generation == batch->generation) {
            const auto& timing = worker_->Timings(*batch);
            playout_service_cache_ = timing.playout_service_times;
            if (prepare_continuous) phase_publication_cache_ = timing.phase_publication;
            if (!batch->media && (started || batch->queued_behind_model)) {
              const auto& history = (started ? timing.first_from_dispatch : timing.first_from_busy_queue);
              const auto stage_at = (started ? Milliseconds(dispatched) : queued_at);
              measured_service = !history.Durations().empty();
              conditioned = history.ProjectUnfinished(std::max(0., stage_at - time_of_source),
                                                       now - stage_at, i1_timing);
            }
          }
        }
        const bool unrestricted_game = !driver_group && cap == 0 && pending.async_intake && prepare_continuous;
        const auto source_cycle = (batch->media ? Milliseconds(batch->media->base_due - batch->media->previous_due)
                                   : unrestricted_game ? game_cadence_.Period()
                                   : exact_cycle > 0. ? exact_cycle : Milliseconds(source_period_));
        const auto first = batch->FirstPhase();
        const bool i1_ready = (readable & (1u << first)) != 0;
        const auto prior = playout_service_cache_[first - 1].Durations();
        size_t first_count = conditioned;
        if (!batch->media && i1_ready) {
          const auto published = batch->phases[first - 1].entered[static_cast<size_t>(ModelStage::PUBLISHING)]
                                     .load(std::memory_order_acquire);
          i1_timing[0] = std::max(0., (published != Clock::time_point{} ? Milliseconds(published) : now) - time_of_source);
          first_count = 1;
        } else if (first_count == 0 && !measured_service) {
          first_count = prior.size();
          for (size_t i = 0; i < first_count; ++i) i1_timing[i] = std::max(0., queued_at - time_of_source) + prior[i];
        }
        // If every observed job finished before the current elapsed time,
        // elapsed time is the only measured lower bound at admission.
        std::optional<double> first_estimate;
        if (i1_ready || measured_service) first_estimate = std::max(0., now - time_of_source);
        double natural_b = baseline_b;
        if (batch->media) {
          natural_b = Milliseconds(batch->media->base_due);
        } else if ((first_count != 0 || measured_service || readable != 0) && source_to_output_) {
          // A source-to-display sample predicts a useful playout interval only
          // once this model has timed a phase or the current pair has an image.
          natural_b = time_of_source + Milliseconds(*source_to_output_);
        }
        if (metered_natural) {
          natural_b = std::min(natural_b, *metered_natural);
        }
        const auto latest_base = (batch->media ? natural_b : natural_b + source_cycle);
        std::array<double, pacing::MAX_SLOTS> fixed_base_slots{};
        size_t fixed_base_count = 0;
        if (fixed) {
          for (const auto& opportunity : std::span(opportunities.data(), opportunity_count)) {
            if (opportunity.display_at > latest_base) break;
            if (std::max(now, opportunity.writable_at) + base_tail <= opportunity.display_at) {
              fixed_base_slots[fixed_base_count++] = opportunity.display_at;
            }
          }
        }
        pending.playout = playout::Admit({
            .source = identity, .source_at = time_of_source, .source_period_ms = source_cycle,
            .first_image_tail_ms = (paid_output ? std::max(paid_output->image.Project(0., 0.).display_at,
                paid_output->image.record_ms + call_tail(1)) : image_tail), .base_tail_ms = base_tail, .multiplier = multiplier,
            .sample_model_generation = playout_service_generation_, .first_phase_samples_ms = {i1_timing.data(), first_count},
            .first_phase_estimate_ms = first_estimate,
            .latest_base_at = latest_base, .natural_base_at = natural_b,
            .fixed_base_slots = {fixed_base_slots.data(), fixed_base_count},
            .minimum_output_period_ms = (driver_output ? std::max(driver_period, full_scan_ms) : paid_output ? cap_period : 0.),
            .physical_writable_at = writable}, driver_output ? &*driver_output : nullptr);
        pending.playout_clock_epoch = pacing_epoch_;
        pending.playout_baseline_b = baseline_b;
        pending.playout_source_period = source_cycle;
      }
      const auto& group = *pending.playout;
      const auto queued_at = Milliseconds(batch->queued_at);
      uint32_t calibrated = 0;
      for (size_t i = 0; i < phase_count; ++i) {
        auto& phase = phases[i];
        const auto durations = playout_service_cache_[phase.index - 1].Durations();
        if (!batch->media && phase.index == batch->FirstPhase() && group.first_readable_at) {
          calibrated |= 1u << phase.index;
          if (phase.state == playout::PhaseState::IN_FLIGHT) phase.readable_at = std::max(now, *group.first_readable_at);
        } else if (!durations.empty() && durations.data() != nullptr && batch->queued_at != Clock::time_point{}) {
          calibrated |= 1u << phase.index;
          if (phase.state == playout::PhaseState::IN_FLIGHT) {
            std::array<double, pacing::MAX_FORECAST_SAMPLES> sorted{};
            std::copy(durations.begin(), durations.end(), sorted.begin());
            std::sort(sorted.begin(), sorted.begin() + durations.size());
            phase.readable_at = std::max(now, queued_at + sorted[durations.size() / 2]);
          }
        }
        if (prepare_continuous && phase.state == playout::PhaseState::IN_FLIGHT) {
          const auto index = phase.index - 1;
          const auto actual_stage = phase_publication_cache_[index].Project(batch->phases[index], sampled);
          if (actual_stage.measured) {
            // A job older than every observation has no measured ETA. A queue
            // average cannot make this still-running phase immediately readable.
            phase.readable_at = actual_stage.at;
            if (actual_stage.at) calibrated |= 1u << phase.index;
            else calibrated &= ~(1u << phase.index);
          }
        }
        // Busy I keeps its identity if the group still has physical room.
        if (pending.retry_phase && *pending.retry_phase != 0 && phase.index != *pending.retry_phase) {
          phase.state = playout::PhaseState::UNAVAILABLE;
        }
      }
      const auto last_phase = (last_picture_.source == pending.source.sequence && !last_picture_.IsBase()
                                   ? last_picture_.phase : 0u);
      const bool invalid = pending.playout_clock_epoch != pacing_epoch_ || cancel_output;
      const bool retry_base = pending.retry_phase == 0u;
      const auto natural_base = group.natural_base_at.value_or(group.base_at);
      const bool use_paid = paid_output && base_slot_ready && !retry_base && !invalid;
      if (capped_successor_natural && capped_output) {
        const auto& cap = *capped_output;
        const auto base_only = capped_base_work.Project(std::max(now, natural_base - group.base_tail_ms),
                                                        cap.budget.Earliest(0, cap.base_call_to_scan_ms));
        const auto next_budget = cap.budget.After(base_only.submit_at, cap.base_call_to_scan_ms);
        const auto successor = cap.following_base.Project(base_only.accepted_at, next_budget.Earliest(0, cap.base_call_to_scan_ms));
        const auto base_scan = std::max(base_only.display_at, earliest_distinct_scan);
        // Spend only slack up to the successor's natural time or lateness
        // the two actual bases already incur without inserting an image.
        successor_due = std::max({*capped_successor_natural, successor.display_at, base_scan + full_scan_ms});
      } else if (capped_successor_natural && use_paid) {
        auto& paid = *paid_output;
        const auto work = paid.base.WithCopyProgress(base_staged, base_staged && !staged_copy_pending);
        const auto base = work.Project(std::max(now, natural_base - base_tail), std::max(rolling_floor, paid.source_next));
        const auto base_scan = std::max({base.display_at, base.submit_at + paid.base_call_tail_ms, paid.first_scan});
        const auto next_call = std::max(paid.following_base_call_floor,
                                        std::max(paid.source_next, base.submit_at) + paid.period_ms);
        const auto successor = paid.base.Project(base.accepted_at, next_call);
        successor_due = std::max({*capped_successor_natural, successor.display_at, successor.submit_at + paid.base_call_tail_ms,
                                  base_scan + std::max(paid.period_ms, paid.full_scan_ms)});
        const auto native_base = work.Project(std::max(now, natural_base - base_tail), paid.base_call_floor);
        const auto native_scan = std::max({native_base.display_at, native_base.submit_at + paid.base_call_tail_ms, paid.first_scan});
        const auto native_successor = paid.base.Project(native_base.accepted_at, paid.following_base_call_floor);
        paid.successor_without_extra = std::max({*capped_successor_natural, native_successor.display_at,
            native_successor.submit_at + paid.base_call_tail_ms, native_scan + std::max(paid.period_ms, paid.full_scan_ms)});
        paid.after_three_call_floor = Milliseconds(std::max(physical_presents_.Earliest(cap, sampled, sampled, sampled),
            physical_presents_.DisplayCallFloor(cap, TimeAt(quota_tail(0)).time_since_epoch(), sampled, sampled, sampled)));
      } else if (capped_successor_natural) {
        successor_due = std::max(*capped_successor_natural, baseline_b);
      }
      const bool exhausted_without_image = finished && readable == 0 && last_phase == 0;
      const auto due = std::max(natural_base, std::min(group.base_at, successor_due.value_or(group.base_at)));
      auto base_slot = due;
      if (fixed) {
        bool found = false;
        for (const auto& opportunity : std::span(opportunities.data(), opportunity_count)) {
          if (opportunity.display_at < natural_base) continue;
          if (opportunity.display_at > due) break;
          if (std::max(now, opportunity.writable_at) + base_tail <= opportunity.display_at) {
            base_slot = opportunity.display_at;
            found = true;
          }
        }
        if (!found && baseline_b >= natural_base) {
          base_slot = baseline_b;
        }
      }
      const auto base_start = (fixed ? std::max(fixed_carry_floor,
                                               pacing::FixedDecisionAt(base_slot, fixed_clock_.PeriodMs(), base_tail, timer_tail))
                                     : std::max(writable, base_slot - base_tail));
      const auto previous_time = [&](const std::optional<BaseTime>& sample) -> std::optional<double> {
        if (sample && sample->epoch == pending.source.epoch && sample->sequence == history_->sequence
            && sample->clock_epoch == pacing_epoch_) return Milliseconds(sample->at);
        return std::nullopt;
      };
      const auto previous_base_output = previous_time(previous_base_scan_);
      const bool last_is_reference_base = last_picture_.IsBase() && last_picture_.source == history_->sequence;
      if (use_paid && (last_is_reference_base || last_phase != 0) && last_physical_epoch_ == pacing_epoch_
          && last_output_submit_begin_ != Clock::time_point{}) {
        // Only I slots use the predecessor; the B deadline remains on its
        // own source clock. A returned call without a scan is an estimate.
        paid_output->preceding_display = (last_output_scan_ != Clock::time_point{} ? Milliseconds(last_output_scan_)
            : std::max(Milliseconds(last_output_submitted_), Milliseconds(last_output_submit_begin_) + call_tail(last_phase)));
        paid_output->preceding_queued = last_output_scan_ == Clock::time_point{} && output_queued_;
        if (last_is_reference_base) {
          paid_output->preceding_display = reported_base_timing_.Constrain(pacing_epoch_, last_output_ordinal_,
              *paid_output->preceding_display);
        } else if (paid_output->full_scan_ms > 0. && last_phase + 1 == multiplier) {
          if (const auto report = physical_presents_.LatestExactReport(last_output_ordinal_)) {
            // Earlier display is possible even if SyncQPCTime could not
            // match the flip. Do not change the rolling display ledger.
            paid_output->preceding_display = std::min(*paid_output->preceding_display, Milliseconds(*report));
            paid_output->preceding_reported = true;
          }
        }
      }
      const auto previous_base_estimate = (!batch->media && last_is_reference_base && !output_queued_
                                               ? previous_time(previous_base_estimate_) : std::nullopt);
      const bool base_source_pending = base_copy.Pending() && !pending.base_dependency_queued && !base_staged;
      const auto image_limit = (retry_base && pending.base_retry_recovery_until
          ? std::min(std::max(group.base_at, *pending.base_retry_recovery_until),
                     successor_due.value_or(std::numeric_limits<double>::infinity())) : due);
      if (!fixed && !source_credit && !base_source_pending && full_scan_ms > 0.
          && earliest_distinct_scan + full_scan_ms > image_limit) {
        // Even an instant I cannot leave room for B after the known
        // predecessor's earliest distinct scan. The write remains available.
        for (auto& phase : std::span(phases.data(), phase_count)) {
          phase.state = playout::PhaseState::UNAVAILABLE;
        }
      }
      choice = playout::Choose(group, {.source = identity, .now = now,
                                      .opportunities = {opportunities.data(), opportunity_count},
                                      .phases = {phases.data(), phase_count}, .last_phase = last_phase,
                                      .base_ready = base_slot_ready, .base_retry = retry_base, .invalidated = invalid,
                                      .successor_base_at = successor_due,
                                      .output = (fixed ? playout::Output::FIXED_GRID : playout::Output::CONTINUOUS),
                                       .capped_output = capped_output, .paid_output = (use_paid ? paid_output : std::nullopt),
                                      .retry_phase = pending.retry_phase.value_or(0),
                                      .previous_base_output_at = previous_base_output,
                                      .scan_mode = scan_mode,
                                      .minimum_full_scan_interval_ms = (full_scan_ms > 0.
                                          ? std::optional(full_scan_ms) : std::nullopt),
                                      .base_source_pending = base_source_pending,
                                      .base_retry_tail_ms = copy_submit + (fixed ? 0. : Milliseconds(base_display_cost)),
                                      .base_retry_recovery_until = pending.base_retry_recovery_until,
                                      .previous_base_estimate_at = previous_base_estimate,
                                      .last_phase_accepted_at = (last_phase != 0 && last_output_submitted_ != Clock::time_point{}
                                          ? std::optional(Milliseconds(last_output_submitted_)) : std::nullopt),
                                      .uncapped_base_start = (!fixed && cap == 0 && base_slot_ready && !base_staged && !batch->media
                                           ? std::optional(base_start) : std::nullopt),
                                       .prepare_continuous = prepare_continuous, .source_credit = source_credit,
                                       .driver_output = driver_output});
      stale_driver_cost = driver_group && cap == 0 && !pending.run.dynamic && !nonblocking && !invalid
          && backpressure && backpressure->driver_clock == driver_token && backpressure->accepted_before_source_due
          && !backpressure->source_admission && !pending.retry_phase && !failed && !batch->queued_behind_model
          && !pending.generated_copy && !pending.flip_meter_refused && !finished && base_source_pending
          && last_is_reference_base && !last_output_metered_ && history_->arrival != Clock::time_point{}
          && playout::StaleDriverBaseCost(group, choice, Milliseconds(pending.source.arrival),
                                         Milliseconds(history_->arrival), previous_base_output,
                                         Milliseconds(post_driver_return_[0]));
      // Both source-group planners have already priced the following B
      // against the physical rolling write and the group's own meter.
      if (cap != 0 && !driver_output && !use_paid && !source_credit && choice.action == playout::Action::IMAGE && base_slot_ready) {
        // Evaluate the next real B against the same history after taking this I.
        // Use the proposed I call, so this also covers caps of one frame/s.
        auto image_call = std::max(sampled, rolling_due);
        if (choice.call_at) image_call = std::max(image_call, TimeAt(*choice.call_at));
        if (capped_output) {
          image_call = std::max(image_call, TimeAt(capped_output->budget.Earliest(0, call_tail(choice.phase))));
        }
        const auto after_image = physical_presents_.Earliest(cap, image_call);
        const auto base_after_window = Milliseconds(after_image) + Milliseconds(submit_cost_)
            + (fixed ? 0. : Milliseconds(base_display_cost));
        if (after_image > std::max(sampled, rolling_due) && base_after_window > image_limit) {
          choice = {.action = (retry_base ? playout::Action::RETRY_BASE : playout::Action::BASE), .display_at = baseline_b};
        }
      }
      if (!fixed && choice.action == playout::Action::IMAGE && choice.display_at) {
        choice.display_at = std::max(*choice.display_at, earliest_distinct_scan);
      }
      if (choice.action == playout::Action::WAIT) {
        if (!driver_output && !use_paid && base_slot_ready && now >= base_start) {
          // The reserved B opportunity wins if an estimate still asks for
          // time. An earlier BASE from Choose keeps its own natural slot.
          choice = {.action = (retry_base ? playout::Action::RETRY_BASE : playout::Action::BASE), .display_at = base_slot};
        } else if (!driver_output && !use_paid && base_start > now) {
          choice.wake_at = std::min(choice.wake_at.value_or(base_start), base_start);
        }
      }
      const auto minimum_step = std::max({full_scan_ms, cap_period, driver_period});
      const auto flip_due = successor_due ? std::min(image_limit, *successor_due - minimum_step) : image_limit;
      const auto native_flags = flags & ~DXGI_PRESENT_DO_NOT_WAIT;
      const auto driver_probe = DriverProbeFps(sync, flags);
      const bool flip_eligible = prefer_driver_pacing && flip_target_
          && !pending.flip_meter_refused && !invalid && !batch->media
          && (driver_output || (driver_fps == 0 && physical_return_clock_.ReadyForFlipMeter(driver_probe)))
          && ((native_flags == 0 && sync <= 1) || (sync == 0 && native_flags == DXGI_PRESENT_ALLOW_TEARING));
      const bool uncapped_tearing = cap == 0 && driver_fps == 0 && driver_probe == 0
          && !fixed && sync == 0 && allow_tearing;
      auto flip_grants = driver_output;
      if (external_tearing) {
        flip_grants->image.after_receipt_ms = Milliseconds(post_meter_return_[1]);
        flip_grants->base.after_receipt_ms = Milliseconds(post_meter_return_[0]);
      }
      if (pending.flip_plan) {
        const bool uncapped_batch = pending.flip_plan->uncapped_tearing;
        const auto phase = pending.next_phase == pending.flip_plan->outputs ? 0u : pending.next_phase;
        if (external_tearing && phase == 0) {
          flip_grants->base = flip_grants->base.WithCopyProgress(base_staged, base_staged && !staged_copy_pending);
        }
        const auto floor = (vrr_cap ? std::max(rolling_due,
            physical_presents_.DisplayCallFloor(cap, TimeAt(quota_tail(phase)).time_since_epoch())) : rolling_due);
        const auto before_base = pending.flip_plan->outputs - pending.next_phase;
        const auto base_floor = physical_presents_.NthBatchFloor(cap, before_base, vrr_cap, TimeAt(quota_tail(0)).time_since_epoch());
        const auto call = (driver_output ? driver_output->EntryFloor(phase == 0 ? driver_output->base : driver_output->image,
                                  Milliseconds(floor), driver_output->last_return) : Milliseconds(floor));
        const bool same_driver = pending.flip_plan->external_clock == (driver_output ? driver_token : 0ull);
        FlipMeterHandoff handoff{.now = now, .call_floor = call, .base_due = flip_due,
            .base_tail = (driver_output && phase != 0 ? driver_output->base.Project(0., 0.).display_at : base_tail),
            .base_call_floor = Milliseconds(base_floor),
            .base_call_tail = (driver_output ? driver_output->base.submit_ms + driver_output->base.after_receipt_ms
                                           : std::max(Milliseconds(submit_cost_), call_tail(0))),
            .accepted_floor = (driver_output ? driver_output->last_return + driver_period : 0.),
            .base_accepted_floor = (driver_output ? driver_output->last_return + (before_base + 1) * driver_period : 0.),
            .base_submit = Milliseconds(submit_cost_),
            .first_scan_floor = (driver_output && full_scan_ms > 0. ? std::optional(earliest_distinct_scan) : std::nullopt),
            .wake_tail_ms = timer_tail};
        if (uncapped_batch) {
          handoff.image_copy = image_work;
          handoff.image_copy.display_ms = 0.;
          handoff.base_copy = handoff.image_copy;
          handoff.base_call_tail = handoff.base_copy.submit_ms;
          const auto retire_at = [&](Clock::time_point submitted) {
            return std::max(now, std::max(handoff.copy_queue_ready_at, Milliseconds(submitted)) + image_work.gpu_copy_ms);
          };
          if (const auto& accepted = pending.uncapped_meter_copy;
              accepted && accepted->read_done != 0 && completed_copy < accepted->read_done) {
            handoff.copy_queue_ready_at = std::max(now, accepted->gpu_ready_at);
          }
          if (phase == 0 && base_staged) {
            handoff.base_copy.record_ms = 0.;
            handoff.prepared_copy_ready_at = (base_copy.display_ready != Clock::time_point{} ? now
                : retire_at(base_copy.display_submitted));
          } else if (phase_count != 0 && phases.front().copy_enqueued) {
            handoff.prepared_copy_ready_at = (phases.front().copy_retired ? now
                : retire_at(pending.generated_copy->submitted));
            flip_prepared_copy_ready = handoff.prepared_copy_ready_at;
          }
        }
        const auto metered_choice = (flip_eligible && same_driver && (!uncapped_batch || uncapped_tearing)
            ? ContinueFlipMeter(*pending.flip_plan, pending.next_phase, handoff, {phases.data(), phase_count},
                                external_tearing ? &*flip_grants : nullptr, &flip_latest_meter_call)
            : std::nullopt);
        if (metered_choice) {
          choice = *metered_choice;
          flip_paces = true;
          if (phase != 0) {
            flip_first_tail = (uncapped_batch ? phases.front().physical_submit_ms
                : std::max(phases.front().call_to_scan_ms, phases.front().physical_submit_ms));
          }
        } else {
          std::scoped_lock lock(flip_mutex_);
          ResetFlipMeterLocked();
        }
      } else if (flip_eligible && full_base_ready && last_phase == 0 && choice.action == playout::Action::IMAGE
                 && choice.phase == 1 && phase_count == multiplier - 1 && (!cap || cap >= multiplier)) {
        prepare_uncapped_flip_first = uncapped_tearing && !phases.front().copy_enqueued;
        const bool confirmed_predecessor = !driver_output && !fixed && last_output_metered_ && last_output_was_base_
            && last_physical_epoch_ == pacing_epoch_ && flip_first_report_tail_ > Clock::duration{}
            && physical_presents_.LatestExactReport(last_output_ordinal_).has_value();
        const auto& first = phases.front();
        flip_first_tail = (uncapped_tearing ? first.physical_submit_ms
            : external_tearing ? first.physical_submit_ms + flip_grants->image.after_receipt_ms
            : std::max(confirmed_predecessor ? Milliseconds(flip_first_report_tail_) : first.call_to_scan_ms,
                       first.physical_submit_ms));
        const double first_display = std::max(choice.display_at.value_or(now), now + flip_first_tail);
        std::array<double, vfg::MAX_MULTIPLIER> earliest_outputs{};
        double projected_return = (flip_grants ? flip_grants->last_return : now);
        auto projected_gpu_ready = now;
        std::optional<double> external_entry_floor, projected_display;
        for (uint32_t index = 0; index < multiplier; ++index) {
          const auto phase = index + 1 < multiplier ? index + 1 : 0u;
          const auto tail = (confirmed_predecessor && index == 0 ? Clock::duration{}
                                                                : TimeAt(quota_tail(phase)).time_since_epoch());
          const auto earliest = physical_presents_.NthBatchFloor(cap, index, vrr_cap, tail);
          if (flip_grants) {
            // I consumes the current destination. B's old staged copy cannot
            // satisfy the terminal handoff after any of these I presents.
            const auto work = (phase == 0 ? flip_grants->base
                : flip_grants->image.WithCopyProgress(phases[index].copy_enqueued, phases[index].copy_retired));
            const auto ready = (phase == 0 ? now : phases[index].readable_at.value_or(now));
            const auto at = flip_grants->Project(work, std::max({now, ready, projected_return}), Milliseconds(earliest),
                                                 projected_return, projected_display);
            if (index == 0) external_entry_floor = flip_grants->EntryFloor(work, Milliseconds(earliest), projected_return);
            earliest_outputs[index] = at.display_at;
            projected_return = at.accepted_at;
            projected_display = at.display_at;
          } else if (uncapped_tearing) {
            const auto work = (phase == 0 ? image_work
                : image_work.WithCopyProgress(phases[index].copy_enqueued, phases[index].copy_retired));
            const auto ready = (phase == 0 ? now : phases[index].readable_at.value_or(now));
            const auto recorded = std::max({now, ready, projected_return}) + work.record_ms;
            projected_return = recorded + work.submit_ms;
            if (index == 0 && first.copy_enqueued) {
              projected_gpu_ready = std::max(now, Milliseconds(pending.generated_copy->submitted) + work.gpu_copy_ms);
            } else {
              projected_gpu_ready = std::max(projected_gpu_ready, recorded) + work.gpu_copy_ms;
            }
            earliest_outputs[index] = std::max(projected_return, projected_gpu_ready);
            if (index == 0) flip_first_tail = earliest_outputs[0] - now;
          } else {
            const double call_to_display = phase == 0 ? std::max(Milliseconds(submit_cost_), call_tail(0))
                : index == 0 ? flip_first_tail : std::max(phases[index].call_to_scan_ms, phases[index].physical_submit_ms);
            earliest_outputs[index] = Milliseconds(earliest) + call_to_display;
          }
        }
        if (!external_tearing && !uncapped_tearing) {
          earliest_outputs[multiplier - 1] = std::max(earliest_outputs[multiplier - 1], now + base_tail);
        }
        // A prepared hardware I has the copy queue and the native handoff
        // costs, not the ordinary compositor's preferred slot. Allow for
        // entering Present after the driver's configuration call.
        const auto uncapped_first = earliest_outputs[0] + first.physical_submit_ms;
        const auto continuing_first = (driver_output ? std::optional(earliest_outputs[0])
            : uncapped_tearing ? std::optional(confirmed_predecessor
                ? std::max(uncapped_first, now + Milliseconds(flip_first_report_tail_) + first.physical_submit_ms) : uncapped_first)
            : confirmed_predecessor ? std::optional(std::max({earliest_outputs[0], earliest_distinct_scan,
                now + (first.copy_enqueued ? 0. : image_work.record_ms) + flip_first_tail})) : std::nullopt);
        const auto driver_due = (continuing_first ? std::min(flip_due, choice.retained_paid_base_at.value_or(flip_due)) : flip_due);
        if (!prepare_uncapped_flip_first) {
          const auto quote = [&](std::optional<double> first_at) {
            return PlanFlipMeter(multiplier, first_display, group.step_ms, minimum_step, driver_due,
                                 {phases.data(), phase_count}, {earliest_outputs.data(), multiplier},
                                 {opportunities.data(), fixed ? opportunity_count : 0}, first_at,
                                 external_tearing, uncapped_tearing);
          };
          flip_candidate = quote(continuing_first);
          if (!flip_candidate && uncapped_tearing && *continuing_first > uncapped_first) {
            flip_candidate = quote(uncapped_first);
          }
        }
        if (flip_candidate && continuing_first) {
          choice.display_at = flip_candidate->DisplayAt(1);
          choice.call_at = external_entry_floor;
          flip_candidate->external_clock = (driver_output ? driver_token : 0ull);
          flip_starts_at_physical_floor = true;
        }
      }
      // The original B-only offset estimate never learns a discretionary
      // delay. Later groups remain anchored to their own source clocks.
      pending.used_optional_slot |= group.base_at > pending.playout_baseline_b;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        const auto from_arrival = [&](double t) {
          return static_cast<int64_t>(1000. * (t - Milliseconds(pending.source.arrival)));
        };
        pending.playout_reason = 1u + static_cast<uint32_t>(choice.action);
        pending.playout_calibrated_phases = calibrated;
        // 4 is driver-reported active VRR; 2 and 3 are other continuous paths
        // with and without attributed cadence observations.
        pending.playout_clock_mode = (driver_vrr_active ? 4u : fixed ? 1u : variable_refresh_.HasObservations() ? 2u : 3u);
        pending.playout_full_scan_minimum_us = static_cast<uint32_t>(1000. * full_scan_ms);
        pending.playout_has_previous_base_scan = previous_base_output.has_value();
        pending.playout_exhausted_without_image = exhausted_without_image;
        pending.playout_previous_base_scan_us = (previous_base_output ? from_arrival(*previous_base_output) : 0);
        pending.playout_preferred_advance_us = static_cast<int64_t>(1000. * choice.preferred_advance_ms);
        pending.playout_base_us = from_arrival(group.base_at);
        pending.playout_baseline_us = from_arrival(pending.playout_baseline_b);
        pending.playout_target_us = from_arrival(choice.display_at.value_or(choice.wake_at.value_or(baseline_b)));
        pending.playout_source_period_us = static_cast<int64_t>(1000. * pending.playout_source_period);
        pending.playout_i1_forecast_us = 0;
        if (phase_count != 0 && phases[0].readable_at) {
          pending.playout_i1_forecast_us = from_arrival(*phases[0].readable_at);
        }
        pending.reachable_phases = readable;
        pending.reachable_base = base_slot_ready;
        if (last_phase != 0 && readable != 0 && (choice.action == playout::Action::IMAGE
            || choice.action == playout::Action::BASE || choice.action == playout::Action::RETRY_BASE)) {
          TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgRemainingHandoff", TraceLoggingLevel(5),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "PhysicalSwapChain"),
              TraceLoggingUInt64(pending.source.epoch, "SourceEpoch"),
              TraceLoggingUInt64(pending.source.sequence, "SourceSequence"),
              TraceLoggingUInt32(last_phase, "LastAcceptedPhase"), TraceLoggingUInt32(readable, "ReadableMask"),
              TraceLoggingUInt32(choice.phase, "ChosenPhase"), TraceLoggingUInt32(pending.playout_reason, "Action"),
              TraceLoggingInt64(from_arrival(now), "DecisionFromArrivalUs"),
              TraceLoggingInt64(from_arrival(Milliseconds(last_output_submitted_)), "LastAcceptanceFromArrivalUs"),
              TraceLoggingInt64(from_arrival(due), "EffectiveBaseDueFromArrivalUs"),
              TraceLoggingInt64(from_arrival(base_start), "BaseStartFromArrivalUs"),
              TraceLoggingFloat64(group.base_tail_ms, "AdmissionBaseTailMs"),
              TraceLoggingFloat64(base_tail, "CurrentBaseTailMs"), TraceLoggingFloat64(image_work.record_ms, "RecordMs"),
              TraceLoggingFloat64(image_work.gpu_copy_ms, "GpuCopyMs"), TraceLoggingFloat64(image_work.submit_ms, "SubmitMs"),
              TraceLoggingFloat64(Milliseconds(base_display_cost), "BaseDisplayMs"),
              TraceLoggingFloat64(image_work.display_ms, "ImageDisplayMs"),
              TraceLoggingFloat64(choice.preferred_advance_ms, "PreferredAdvanceMs"));
        }
        pending.fixed_opportunity = fixed;
        pending.observed_cadence = fixed || variable_refresh_.HasObservations();
        pending.opportunity_us = from_arrival(baseline_b);
        pending.opportunity_width_us = static_cast<int64_t>(step * 1000.);
        pending.natural_base_us = from_arrival(natural_base);
      }
#endif
    }

    if (!SamePhysicalSettings(OutputSettings(), current_settings_, pending.run)) continue;
    if (cancelled()) {
      choice = {.action = playout::Action::BASE, .display_at = now};
      pending.retry_phase.reset();
      flip_paces = false;
      flip_starts_at_physical_floor = false;
    } else if (fixed && !flip_paces && staged_copy_pending && (choice.action == playout::Action::BASE
                                                || choice.action == playout::Action::RETRY_BASE)) {
      choice = {};
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    pending.decision_end_qpc = (pending.decision_begin_qpc != 0 ? xefg_stage_timing::Qpc() : 0);
#endif
    if (fixed && !flip_paces && full_base_ready && !base_staged && !pending.generated_copy
        && first_base == base_opportunities_end && !cancel_output && choice.action != playout::Action::IMAGE) {
      // A long B copy can span refreshes. Start it on the writable buffer;
      // the actual fence will then tell us which remaining slot it can use.
      const auto copy = PrepareBaseCopy(pending, true);
      if (copy == S_OK) continue;
      if (copy != DXGI_ERROR_WAS_STILL_DRAWING && copy != S_FALSE) return base_copy_failed(copy);
    }
    if (choice.action == playout::Action::WAIT || choice.action == playout::Action::OLDER_BASE) {
      if (base_copy.completed == UINT64_MAX || (staged_copy_pending && worker_->d3d_done->GetCompletedValue() == UINT64_MAX)) {
        return base_copy_failed(DXGI_ERROR_DEVICE_REMOVED);
      }
      if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
      const auto target = (choice.wake_at && *choice.wake_at > now
                               ? TimeAt(*choice.wake_at) : sampled + std::chrono::milliseconds(1));
      WaitForTarget(target, backpressure, predecessor_copy);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        ++pending.playout_wake_count;
        pending.playout_wait_us += std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - sampled).count();
      }
#endif
      continue;
    }

    const bool generated = choice.action == playout::Action::IMAGE;
    const uint32_t phase = (generated ? choice.phase : 0u);
    const auto target_display = choice.display_at.value_or(baseline_b);
    std::optional<int64_t> chosen_slot;
    if (fixed && !cancelled()) {
      for (size_t i = 0; i < opportunity_count; ++i) {
        if (opportunities[i].display_at >= target_display) {
          chosen_slot = ordinals[i];
          break;
        }
      }
    }
    if (flip_paces && pending.flip_plan->fixed
        && (!chosen_slot || fixed_clock_.TimeOf(*chosen_slot) != target_display)) {
      std::scoped_lock lock(flip_mutex_);
      ResetFlipMeterLocked();
      continue;
    }
    // A selected fixed slot opens after the preceding refresh. Its latest
    // safe starting time is a deadline, not a wake time for nonblocking calls.
    const auto submit_at = ((cancelled() || flip_paces || flip_starts_at_physical_floor) ? now
        : chosen_slot ? std::max(fixed_carry_floor, target_display - fixed_clock_.PeriodMs()) : writable);
    const auto wait_for_submit = [&](Clock::time_point target, bool budget_wait) {
      if (budget_wait && last_output_budget_wait_ != target) {
        last_output_budget_wait_ = target;
        ++output_limit_.software_waits;
      }
      const auto wait_started = Clock::now();
      WaitForTarget(target, backpressure);
      if (cap != 0 && !output_queued_) {
        cap_idle_begin_ = wait_started;
        cap_idle_end_ = std::min(Clock::now(), target);
      }
    };
    if (submit_at > now) {
      if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
      wait_for_submit(TimeAt(submit_at), cap != 0 && (rolling_floor > now || fixed_carry_floor > now
                                                    || fixed_budget_wait_floor > now || (fixed && step > min_display_step)));
      continue;
    }
    // A legal copy into the owner's current buffer may run during this
    // interval. Consume the output budget only at physical Present.
    const bool delivered_image = (last_picture_.source == pending.source.sequence && !last_picture_.IsBase());
    const auto source_phase_allowance = (group_borrow && (generated || delivered_image) ? multiplier - 1 : 0u);
    const bool retain_paid = paid_output
        && (choice.retained_paid_base_at || (!generated && paid_output->retained_base_at));
    if (source_phase_allowance != 0 || retain_paid) physical_budget->mode = playout::SubmitBudget::Mode::SOURCE_GROUP;
    const auto* submit_budget = (physical_budget ? &*physical_budget : nullptr);
    auto budget_target = (submit_budget != nullptr && !flip_paces && !flip_starts_at_physical_floor && !fixed && !retain_paid
        ? std::max(rolling_due, TimeAt(submit_budget->Earliest(source_phase_allowance, call_tail(phase)))) : rolling_due);
    if (choice.call_at && !cancelled()) budget_target = std::max(budget_target, TimeAt(*choice.call_at));
    if (vrr_cap && !cancelled()) {
      const auto tail = (flip_starts_at_physical_floor ? Clock::duration{} : TimeAt(quota_tail(phase)).time_since_epoch());
      budget_target = std::max(budget_target, physical_presents_.DisplayCallFloor(cap, tail));
    }
    if (retain_paid) {
      // A displaced soft preference does not accrue again for the next
      // source. PresentPhysical still records the actual call and checks the lease.
      physical_budget->next_at = std::min(physical_budget->next_at, Milliseconds(budget_target));
    }

    auto current = chain_->GetCurrentBackBufferIndex();
    if (generated) {
      if (batch == nullptr || (readable & (1u << phase)) == 0) continue;
#if defined(NR_NEXUS_DEV_CONTROL)
      pending.considered_phases |= 1u << phase;
#endif
      if (!pending.generated_copy || pending.generated_copy->phase != phase
          || pending.generated_copy->destination != current) {
        auto* gui = (batch->overlay == nullptr ? nullptr
                     : batch->media ? batch->overlay->media_ui.Get() : batch->overlay->ui.Get());
        GeneratedCopy copy{.phase = phase};
        const auto start = Clock::now();
        const auto deadline = (flip_latest_meter_call ? TimeAt(*flip_latest_meter_call)
            : flip_paces ? TimeAt(target_display - flip_first_tail)
            : chosen_slot ? TimeAt(target_display) - submit_cost_ : Clock::time_point{});
        const auto result = CopyToBackbuffer(nullptr, D3D12_RESOURCE_STATE_COMMON, &batch->outputs[phase - 1], gui, true,
                                             &copy.destination, &copy.read_done, deadline);
        if (result == S_OK) {
          copy.submitted = Clock::now();
          MeasureDuration(copy.submitted - start, &copy_cost_);
          pending.generated_copy = copy;
          if (choice.retained_paid_base_at) pending.retained_paid_base_at = choice.retained_paid_base_at;
          if (prepare_uncapped_flip_first || (flip_paces && pending.flip_plan->uncapped_tearing)) continue;
        } else {
          if (result != DXGI_ERROR_WAS_STILL_DRAWING && result != S_FALSE) {
            pending.failed_phases |= 1u << phase;
            pending.retry_phase.reset();
            continue;
          }
          if (result == S_FALSE && deadline != Clock::time_point{} && Clock::now() >= deadline) {
            if (flip_paces) {
              std::scoped_lock lock(flip_mutex_);
              ResetFlipMeterLocked();
            } else {
              last_fixed_slot_ = chosen_slot;
            }
            continue;
          }
          if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
          WaitForTarget(Clock::now() + std::chrono::milliseconds(1), backpressure);
          continue;
        }
      }
      if (cancelled() || !SamePhysicalSettings(OutputSettings(), current_settings_, pending.run) || ((source_paced || driver_paces_source) && !source_budget_active())) continue;
      if (Clock::now() < budget_target) {
        if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
        wait_for_submit(budget_target, cap != 0);
        continue;
      }
      if (chosen_slot && Milliseconds(Clock::now()) + Milliseconds(submit_cost_) > target_display) {
        last_fixed_slot_ = chosen_slot;
        continue;
      }
      const auto copy = *pending.generated_copy;
      bool source_deferred = false;
      const auto result = PresentPhysical(pending, (sync > 0 ? 1u : 0u), generated_flags, phase, copy.destination, copy.read_done,
                                          fixed ? nullptr : submit_budget, budget_target,
                                          backpressure, driver_paces_source, &source_deferred,
                                          flip_candidate ? &*flip_candidate : nullptr, flip_paces, flip_first_tail,
                                          flip_latest_meter_call, planned_successor);
      if (source_deferred) continue;
      if (result == S_OK) {
        last_fixed_slot_ = chosen_slot;
        last_picture_ = {pending.source.sequence, phase};
        if (choice.retained_paid_base_at) pending.retained_paid_base_at = choice.retained_paid_base_at;
        pending.used_optional_slot = true;
        pending.next_phase = phase + 1;
        if (last_output_metered_ && pending.flip_plan && pending.flip_plan->uncapped_tearing) {
          // The next GPU copy follows this one even when the native call has
          // returned. Carry its projected completion until its fence retires.
          pending.uncapped_meter_copy = MeteredCopy{copy.read_done, flip_prepared_copy_ready.value_or(
              Milliseconds(copy.submitted) + image_work.gpu_copy_ms)};
        }
        pending.generated_copy.reset();
        pending.retry_phase.reset();
        ++generated_presents_;
        ++counters_.generated_callbacks;
#if defined(NR_NEXUS_DEV_CONTROL)
        batch->accepted_phases |= 1u << phase;
#endif
      } else if (result == DXGI_ERROR_WAS_STILL_DRAWING || result == S_FALSE) {
        pending.retry_phase = phase;
#if defined(NR_NEXUS_DEV_CONTROL)
        batch->busy_phases |= 1u << phase;
#endif
        if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
        WaitForTarget(Clock::now() + std::chrono::milliseconds(1), backpressure);
      } else {
        pending.failed_phases |= 1u << phase;
        pending.retry_phase.reset();
      }
      continue;
    }

    if (pending.copied_to != current) {
      const auto copy = PrepareBaseCopy(pending, nonblocking);
      if (copy != S_OK) return base_copy_failed(copy);
      current = *pending.copied_to;
      if (flip_paces && pending.flip_plan->uncapped_tearing) continue;
    }
    const bool cancel_base = cancelled();
    if (cancel_base != cancel_output || retiring_output() != retire_output || !SamePhysicalSettings(OutputSettings(), current_settings_, pending.run)
        || ((source_paced || driver_paces_source) && !source_budget_active())) continue;
    if (choice.retained_paid_base_at) pending.retained_paid_base_at = choice.retained_paid_base_at;
    if (Clock::now() < budget_target) {
      if (nonblocking) return DXGI_ERROR_WAS_STILL_DRAWING;
      wait_for_submit(budget_target, driver_output ? cap != 0 && budget_target == rolling_due : cap != 0);
      continue;
    }
    // While B was being staged, a previously unavailable phase may have
    // become usable. Reprice it and the required B restore against the same
    // frozen group. A busy B keeps priority; never wait for a publication.
    if (paired && !cancel_base && !pending.retry_phase
        && (batch->ready_phases.load(std::memory_order_acquire) & ~published) != 0) continue;
    report_base_read();
    bool source_deferred = false;
    const auto result = PresentPhysical(pending, sync, flags, 0, current, pending.last_read,
                                         fixed ? nullptr : submit_budget, budget_target,
                                           backpressure, driver_paces_source, &source_deferred, nullptr, flip_paces,
                                           (flip_paces && driver_output
                                               ? driver_output->base.submit_ms + driver_output->base.after_receipt_ms
                                               : std::max(Milliseconds(submit_cost_), call_tail(0))),
                                          flip_latest_meter_call);
    if (source_deferred) continue;
    if (base_attempted != nullptr) *base_attempted = true;
    ObserveBaseReadiness(&pending.base_readiness, Clock::now());
    counters_.last_present_result = result;
    const auto external = DriverClock(sync, flags);
    const auto mode = (driver_vrr_active && display_vrr_.in_vrr_mode ? dynamic_fg::DisplayMode::VRR
        : !allow_tearing && fixed_clock_.IsValid() ? dynamic_fg::DisplayMode::FIXED_FULL_SCAN
        : sync == 0 && allow_tearing ? dynamic_fg::DisplayMode::TEARING : dynamic_fg::DisplayMode::UNKNOWN);
    const dynamic_fg::Limits limits{.nexus_output = output_limit_.owner == PacingOwner::NEXUS ? output_limit_.target_fps : 0,
                                   .external_output = static_cast<uint32_t>(external),
                                   .refresh_hz = refresh_rate_.Denominator != 0
                                       ? static_cast<double>(refresh_rate_.Numerator) / refresh_rate_.Denominator : 0.,
                                   .display = mode};
    const auto driver_profile = worker_->DriverProfile();
    if (result == S_OK) {
      // Keep the output reference current even before the player enters Auto.
      auto_output_reference_.Observe(limits, driver_profile,
          display_foreground_ && (display_vrr_.status == DisplayVrrStatus::OK || mode == dynamic_fg::DisplayMode::FIXED_FULL_SCAN),
          display_vrr_.status == DisplayVrrStatus::OK && display_vrr_.enabled && display_vrr_.requested);
      output_link_reference_.store(auto_output_reference_.value, std::memory_order_release);
    }
    if (pending.run.dynamic && result != DXGI_ERROR_WAS_STILL_DRAWING) {
      auto& delivery = pending.delivery;
      delivery.limits = limits;
      delivery.run = pending.run;
      delivery.generation = generation_;
      delivery.clock_epoch = pacing_epoch_;
      delivery.external_clock = external;
      delivery.model_generation = presented_model_generation_;
      delivery.driver_limit_epoch = driver_limit_epoch_;
      delivery.source_epoch = pending.source.epoch;
      delivery.source_sequence = pending.source.sequence;
      delivery.display_monitor = reinterpret_cast<uintptr_t>(monitor_);
      delivery.model = (batch != nullptr ? batch->model : current_settings_.model);
      delivery.sync_interval = sync;
      delivery.driver_limit_hint = driver_profile.value_or(0);
      delivery.allow_tearing = allow_tearing;
      delivery.display_observation_missing = display_foreground_ && display_vrr_.status != DisplayVrrStatus::OK;
      delivery.arrival = pending.source.arrival;
      delivery.completed = (result == S_OK ? last_output_submitted_ : Clock::now());
      delivery.prefer_driver = current_settings_.prefer_driver_pacing;
      delivery.gpu_readable = (batch != nullptr ? batch->ready_phases.load(std::memory_order_acquire) : 0u);
      delivery.usable = counters_.enabled && current_settings_.enabled && surface_.SupportsInterpolation()
          && !cancel_output && !retire_output && pending.source.epoch != 0 && pending.source.sequence != 0;
      delivery.preparation = receipt->result;
      if (pending.generator_revision != 0) {
        std::shared_lock lock(worker_->mutex);
        if (worker_->request.revision == pending.generator_revision) {
          delivery.refused_multipliers = worker_->refused_dynamic_multipliers;
        }
      }
      dynamic_delivery_ = std::move(delivery);
    }
    if (result == S_OK) {
      const bool has_interpolation = (pending.delivery.accepted & ~1u) != 0;
      closed_mode_ = (has_interpolation && batch != nullptr
                          ? ClosedMode{.multiplier = batch->multiplier, .model = batch->model} : ClosedMode{});
      // Recheck the real input after the successful B. A pending fence
      // excludes even a first submission, including a failed Run.
      if (stale_driver_cost && !has_interpolation && !last_output_metered_ && external == driver_token
          && pending.base_readiness.pending_at_present
          && pending.images->input_ready->GetCompletedValue() < batch->input_value) {
        closed_mode_.stale_driver_clock = external;
      }
      last_fixed_slot_ = chosen_slot;
      if (last_fixed_slot_ && sync > 1) *last_fixed_slot_ += sync - 1;
      last_picture_ = {pending.source.sequence, pacing::BASE_PHASE};
      // Start at this B's actual physical handoff. Its copy/submit/scan tail
      // was estimated before the call; time already spent is counted once.
      if (!pending.base_readiness.pending_at_present) {
        const auto handoff = (last_output_metered_ ? std::max(now + base_tail, target_display) : now + base_tail);
        previous_base_estimate_ = BaseTime{.epoch = pending.source.epoch, .sequence = pending.source.sequence,
                                           .clock_epoch = pacing_epoch_,
                                           .at = std::max(last_output_submitted_, TimeAt(handoff))};
      }
      // This S_OK may itself disprove the external clock. Its B is already
      // committed, but a source observation from the old clock cannot train the new one.
      const bool same_meter_clock = metered_natural && DriverClock(sync, flags) == driver_token;
      last_base_used_optional_slot_ = pending.used_optional_slot || pending.base_blocked_by_output_limit || same_meter_clock;
      if (pending.source.sequence != 0) {
        // Prefer the pre-owner observation to a clock sample that includes
        // queue residence. Neither a late call nor its report can teach it.
        if (same_meter_clock) {
          RefineSourceToOutput(TimeAt(std::min(*metered_natural, baseline_b)) - pending.source.source_clock,
                               pending.source.sequence, false);
        } else if (pending.first_base_opportunity) {
          RefineSourceToOutput(TimeAt(pending.first_base_opportunity->time) - pending.source.source_clock,
                               pending.source.sequence, false);
        } else if (!source_to_output_ && !last_base_used_optional_slot_) {
          RefineSourceToOutput(last_output_submitted_ - pending.source.source_clock, pending.source.sequence, false);
        }
      }
      AcceptBase(pending, receipt);
    } else if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
      if (paired && !batch->media && pending.playout && !pending.base_retry_recovery_until
          && pending.playout_source_period > 0.) {
        // Present did not consume B. Anchor once to the preceding real output;
        // a later retry cannot extend the time available to restore this B.
        std::optional<double> prior_base;
        if (previous_base_scan_ && previous_base_scan_->epoch == history_->epoch
            && previous_base_scan_->sequence == history_->sequence && previous_base_scan_->clock_epoch == pacing_epoch_) {
          prior_base = Milliseconds(previous_base_scan_->at);
        } else if (last_picture_.IsBase() && last_picture_.source == history_->sequence
                   && last_output_submitted_ != Clock::time_point{}) {
          prior_base = Milliseconds(last_output_submitted_);
        }
        if (prior_base && pending.playout->natural_base_at) {
          pending.base_retry_recovery_until = std::min(*prior_base, *pending.playout->natural_base_at)
                                            + pending.playout_source_period;
        }
      }
      pending.retry_phase = 0;
      if (!pending.used_optional_slot && pending.first_base_opportunity && pending.first_base_opportunity->time == baseline_b) {
        pending.first_base_opportunity.reset();
      }
    } else {
      ResetHistory();
    }
    if (result != DXGI_ERROR_WAS_STILL_DRAWING) pending_.reset();
    PublishStatus();
    return result;
  }
}

inline HRESULT Window::RetireStreamlineInputs() noexcept {
  // The proxy submits its reads after the final copy. Retire both queues
  // before SL releases its resources, even on a source-only handoff.
  auto& output = *streamline_;
  auto result = display_recordings_.Drain(true);
  output.display_drained = SUCCEEDED(result);
  if (output.display_drained) result = output.WaitForInputs(false);
  if (SUCCEEDED(result)) {
    output.direct_reads = {};
    output.input_fence.Reset();
    output.input_value = 0;
    output.pending_reads = false;
  }
  return result;
}

inline void Window::Disable(ResetScope scope) noexcept {
  if (streamline_) {
    auto result = RetireStreamlineInputs();
    if (SUCCEEDED(result)) result = streamline_->session->Disable();
    counters_.sdk_return_code = static_cast<uint32_t>(result);
  }
  ResetHistory();
  pending_.reset();
  dynamic_delivery_.reset();
  const auto settings = OutputSettings();
  if (scope == ResetScope::OUTPUT || !settings.enabled || settings.output_fps == 0
      || output_limit_.owner != PacingOwner::NEXUS) {
    last_output_submit_begin_ = {};
    last_output_submitted_ = {};
    last_output_ordinal_ = 0;
    last_output_scan_ = {};
    last_output_was_base_ = false;
    last_output_metered_ = false;
    last_output_budget_wait_ = {};
    next_budget_submission_.reset();
    last_vrr_scan_slot_.reset();
    physical_presents_.Reset();
    output_period_ = {};
    fixed_clock_ = {};
    last_fixed_slot_.reset();
    output_limit_ = {};
  }
  if (scope == ResetScope::OUTPUT) {
    DisableModel();
  }
  ApplySettings(settings);
  counters_.enabled = false;
  PublishStatus();
}

inline void Window::BeginResize() noexcept {
  if (worker_ == nullptr) return;
  Disable();
  auto result = streamline_ ? static_cast<HRESULT>(counters_.sdk_return_code) : display_recordings_.Drain();
  if (streamline_ && SUCCEEDED(result)) streamline_->images = {};
  if (SUCCEEDED(result)) {
    std::scoped_lock lock(model_mutex_);
    result = model_recordings_.Drain();
    if (packed_model_recordings_) {
      const auto copy_drain = packed_model_recordings_->Drain();
      if (SUCCEEDED(result)) result = copy_drain;
    }
  }
  counters_.sdk_return_code = static_cast<uint32_t>(result);
  if (FAILED(result)) return;
  ApplySettings({});
  PublishStatus();
}

inline WindowResult Window::ConfigureSurface(DXGI_COLOR_SPACE_TYPE space, bool initial) noexcept {
  if (streamline_ && FAILED(static_cast<HRESULT>(counters_.sdk_return_code))) return WindowResult::FAILED;
  DXGI_SWAP_CHAIN_DESC1 desc{};
  const auto result = chain_->GetDesc1(&desc);
  counters_.sdk_return_code = static_cast<uint32_t>(result);
  if (FAILED(result)) return WindowResult::FAILED;
  // Creation validated the original proxy. Resizes can independently change
  // the color space or fall below DLSS-G's minimum surface dimensions.
  if (streamline_) streamline_->surface_supported = initial || streamline_->session->Supports(desc, space, 1);
  surface_ = {.width = desc.Width, .height = desc.Height, .format = desc.Format, .space = space, .alpha = desc.AlphaMode};
  ApplySettings(OutputSettings());
  ResetDisplayClock();
  {
    std::scoped_lock lock(model_mutex_);
    ApplyModelSettings(current_settings_);
  }
  PublishStatus();
  return WindowResult::READY;
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
