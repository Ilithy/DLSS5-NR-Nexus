/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include "standalone_vfg_pacing.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing::playout {

struct Source {
  uint64_t output_generation = 0, source_epoch = 0, sequence = 0, model_generation = 0;
  bool operator==(const Source&) const = default;
};

enum class Timing : uint8_t { UNMEASURED, ESTIMATED, MEASURED };
enum class Output : uint8_t { CONTINUOUS, FIXED_GRID };
enum class ScanMode : uint8_t { UNCONFIRMED, FULL_FRAME, TORN_REGIONS };
enum class PhaseState : uint8_t { UNAVAILABLE, IN_FLIGHT, READABLE };
enum class Action : uint8_t { WAIT, IMAGE, BASE, RETRY_BASE, OLDER_BASE };

// A bounded presenter can release the game in alternating short and long
// turns. One displaced arrival is a fact about the previous pair, not the
// period of the next pair. Two new intervals carry a sustained cadence change.
struct GameCadence {
  std::array<double, 3> periods{};
  size_t count = 0, next = 0;
  bool previous_uncapped = false;

  void Advance(bool received_uncapped, bool presenting_uncapped, double period) noexcept {
    if (!received_uncapped || !presenting_uncapped) {
      *this = {};
      return;
    }
    // The first arrival after a transition still spans the old source meter.
    if (!std::exchange(previous_uncapped, true)) return;
    if (!(period > 0.) || !std::isfinite(period)) return;
    periods[next] = period;
    next = (next + 1) % periods.size();
    if (count < periods.size()) ++count;
  }

  double Period() const noexcept {
    if (count < 2) return count ? periods[0] : 0.;
    if (count == 2) return (periods[0] + periods[1]) / 2.;
    return std::clamp(periods[2], std::min(periods[0], periods[1]), std::max(periods[0], periods[1]));
  }
};

struct Admission {
  Source source;
  // Absolute source clock and all durations are in milliseconds on the same timebase.
  double source_at = 0., source_period_ms = 0.;
  double first_image_tail_ms = 0., base_tail_ms = 0.;
  uint32_t multiplier = 2;
  uint64_t sample_model_generation = 0;
  // Actual same-source source-clock to verified/readable I1, newest samples first.
  std::span<const double> first_phase_samples_ms;
  // A real same-generation common-stage estimate or first healthy timing observation.
  std::optional<double> first_phase_estimate_ms;
  // Optional real limit from the owner, such as an already owed successor opportunity.
  std::optional<double> latest_base_at;
  // Absolute no-interpolation presentation time from the source clock.
  std::optional<double> natural_base_at;
  // Discrete allowed slots for this output generation, in chronological order.
  // Include the same fractional-cap grid used by the physical owner.
  std::span<const double> fixed_base_slots;
  double minimum_output_period_ms = 0.;
  double physical_writable_at = 0.;
};

struct Group {
  Source source;
  double base_at = 0., base_tail_ms = 0., step_ms = 0.;
  uint32_t multiplier = 2;
  Timing timing = Timing::UNMEASURED;
  std::optional<double> first_image_at;
  std::optional<double> natural_base_at;
  std::optional<double> first_readable_at;
  // Holding room for B's distinct display tail must not move an image's preferred time.
  std::optional<double> preferred_base_at;

  double PhaseAt(uint32_t index, std::optional<double> previous_base_output_at = {}) const noexcept {
    const auto preferred = preferred_base_at.value_or(base_at);
    if (previous_base_output_at && std::isfinite(*previous_base_output_at)
        && *previous_base_output_at < preferred) {
      return std::lerp(*previous_base_output_at, preferred, static_cast<double>(index) / multiplier);
    }
    if (index == 1 && first_image_at) return *first_image_at;
    return preferred - static_cast<double>(multiplier - index) * step_ms;
  }

  // One source admission has paid for these outputs. Place the whole group
  // against its own reserved B instead of restarting a separate interval at
  // each late I. The rolling output budget remains mandatory at every call.
  double PaidCallAt(uint32_t phase, double output_period, double call_to_scan,
                    std::optional<double> successor_bound = {}, std::optional<double> last_output = {},
                    uint32_t last_phase = 0) const noexcept {
    const auto terminal = std::min(base_at, successor_bound.value_or(base_at));
    if (phase > last_phase && last_phase < multiplier && last_output && std::isfinite(*last_output)) {
      if (*last_output >= terminal) return *last_output - call_to_scan;
      return std::lerp(*last_output, terminal, static_cast<double>(phase - last_phase) / (multiplier - last_phase))
          - call_to_scan;
    }
    const auto remaining = phase == 0 ? 0u : multiplier - phase;
    return terminal - remaining * output_period - call_to_scan;
  }
};

struct Phase {
  uint32_t index = 0;
  PhaseState state = PhaseState::UNAVAILABLE;
  // READABLE means verified pixels, the image fence has retired and the image
  // can be borrowed. IN_FLIGHT may carry a causal estimate in this same field.
  std::optional<double> readable_at;
  double tail_ms = 0.;
  // Optional measured copy-to-acceptance work. The scan tail need not hold
  // back the next write once I is accepted and the owner has capacity.
  std::optional<double> submit_tail_ms;
  // Earliest legal media output time, on the same absolute clock. Ordinary
  // sources leave this empty. A continuous scan estimate cannot clear it.
  std::optional<double> not_before;
  bool copy_enqueued = false, copy_retired = false;
  double call_to_scan_ms = 0.;
  double paid_call_floor = 0.;
  double physical_submit_ms = 0.;
  bool evaluation_started = false;
  bool export_submitted = false;
};

struct SourceBudgetLease {
  std::atomic<uint64_t> admission{0};

  void Publish(uint64_t id) noexcept { admission.store(id, std::memory_order_release); }
  uint64_t Current() const noexcept { return admission.load(std::memory_order_acquire); }
  bool Active(uint64_t id) const noexcept { return id != 0 && Current() == id; }

  bool Revoke(uint64_t id) noexcept {
    return admission.compare_exchange_strong(id, 0, std::memory_order_acq_rel);
  }
};

struct SubmitBudget {
  enum class Mode { PER_FRAME, SOURCE_GROUP, VRR_INTERVAL };

  double next_at = 0., interval_ms = 0.;
  Mode mode = Mode::PER_FRAME;
  double next_scan_at = 0.;
  double refresh_minimum_ms = 0.;

  double Earliest(uint32_t source_phase_allowance, double call_to_scan_ms = 0.) const noexcept {
    if (mode == Mode::VRR_INTERVAL) return std::max(next_at, next_scan_at - call_to_scan_ms);
    // The source budget pays for one group. Only its interpolated phases
    // can borrow; all groups still repay on the same output ledger.
    return next_at - (mode == Mode::SOURCE_GROUP ? source_phase_allowance * interval_ms : 0.);
  }

  SubmitBudget WithVrrSpacing(double previous_display, std::optional<double> last_reserved = {},
                              double refresh_minimum = 0.) const noexcept {
    const auto period_due = last_reserved.value_or(previous_display) + interval_ms;
    // A late latch may recover only the headroom between C and this output's
    // real maximum refresh. A missed whole period cannot fund a catch-up burst.
    const auto minimum = (refresh_minimum > 0. ? refresh_minimum : interval_ms);
    const auto next_scan = (previous_display >= period_due ? previous_display + interval_ms
        : std::max(period_due, previous_display + minimum));
    return {next_at, interval_ms, Mode::VRR_INTERVAL, next_scan, minimum};
  }

  SubmitBudget After(double submitted_at, double call_to_scan_ms = 0.) const noexcept {
    if (mode == Mode::VRR_INTERVAL) {
      return SubmitBudget{submitted_at, interval_ms}.WithVrrSpacing(
          submitted_at + call_to_scan_ms, next_scan_at, refresh_minimum_ms);
    }
    if (mode == Mode::SOURCE_GROUP) return AfterUnpaced(submitted_at);
    // The existing per-frame route preserves its phase through a late wake.
    // After missing a whole interval, idle time no longer funds a correction.
    const auto next = next_at + interval_ms;
    return {submitted_at < next ? next : submitted_at + interval_ms, interval_ms, mode};
  }

  SubmitBudget AfterUnpaced(double submitted_at) const noexcept {
    return {std::max(next_at, submitted_at) + interval_ms, interval_ms, mode};
  }

  double FixedCarryFloor(double now, double last_submit) const noexcept {
    return next_at > last_submit + interval_ms ? std::max(now, next_at) : now;
  }
};

struct PresentationWork {
  double record_ms = 0., gpu_copy_ms = 0., submit_ms = 0., display_ms = 0.;
  double after_receipt_ms = 0.;

  struct Projection {
    double submit_at, accepted_at, display_at;
    double gpu_ready_at = 0.;
  };

  PresentationWork WithCopyProgress(bool enqueued, bool retired) const noexcept {
    auto work = *this;
    if (enqueued) work.record_ms = 0.;
    if (retired) work.gpu_copy_ms = 0.;
    return work;
  }

  double CopyReadyAt(double queued, std::optional<double> preceding = std::nullopt) const noexcept {
    return std::max(queued, preceding.value_or(queued)) + gpu_copy_ms;
  }

  Projection Project(double start, double submit_permitted_at) const noexcept {
    const auto recorded_at = start + record_ms;
    const auto submit_at = std::max(recorded_at, submit_permitted_at);
    const auto accepted_at = submit_at + submit_ms;
    // A backbuffer copy already queued on the physical owner's queue can
    // retire while the cap is waiting for the next Present call.
    const auto gpu_ready = CopyReadyAt(recorded_at);
    const auto display_at = std::max(std::max(gpu_ready, accepted_at) + display_ms, accepted_at + after_receipt_ms);
    return {submit_at, accepted_at, display_at, gpu_ready};
  }
};

struct CappedOutput {
  SubmitBudget budget;
  PresentationWork image, following_base;
  std::optional<double> first_scan_at;
  double base_call_to_scan_ms = 0.;

  double BaseDisplayAt(const PresentationWork& work, double now, double call_at) const noexcept {
    const auto projected = work.Project(now, call_at);
    return std::max({projected.display_at, projected.submit_at + base_call_to_scan_ms,
                     first_scan_at.value_or(projected.display_at)});
  }
};

struct SourceGroupCredit {
  SubmitBudget budget;
  PresentationWork following_base;
  double base_call_to_scan_ms = 0., following_writable = 0., successor_writable = 0., first_scan = 0.;
  uint32_t fps = 0;
};

struct Opportunity {
  // The owner provides these in chronological order and removes unavailable
  // capacity/cap slots. For continuous output display_at may be an estimate;
  // writable_at remains the earliest legal start for actual physical work.
  double display_at = 0., writable_at = 0.;
};

struct PaidGroupOutput {
  double period_ms = 0., full_scan_ms = 0., first_scan = 0.;
  double base_call_tail_ms = 0., following_base_call_floor = 0., source_next = 0.;
  bool one_per_second = false;
  PresentationWork image, base;
  std::optional<double> preceding_display;
  bool preceding_queued = false;
  PresentationWork base_only;
  double base_call_floor = 0.;
  std::optional<double> retained_base_at;
  std::optional<double> successor_without_extra;
  double following_image_call_floor = 0., after_two_call_floor = 0., after_three_call_floor = 0.;
  uint32_t rolling_limit = 0;
  double wake_tail_ms = 0.;
  bool preceding_reported = false;

  double Terminal(const Group& group, std::optional<double> successor) const noexcept {
    // The successor is an already ready, different B. If it has not generated
    // its own I it cannot spend this source's phase credit.
    return successor ? std::min(group.base_at, *successor - std::max(period_ms, full_scan_ms)) : group.base_at;
  }
};

// The driver owns acceptance; record the copy early and keep its avoidable
// wait outside native Present so the game can continue producing the next source.
struct DriverReturnBudget {
  double period_ms = 0., last_return = 0.;
  PresentationWork image, base;
  double local_call_floor = 0., following_local_floor = 0., wake_tail_ms = 0., grant_lateness_ms = 0.;
  bool pacing_source_return = false;
  double full_scan_ms = 0., first_scan_at = 0.;
  std::optional<double> queued_base_copy_ready_at;
  bool pending_predecessor = false;  // An accepted B has an observable, unretired copy fence.

  double EntryFloor(const PresentationWork& work, double requested, double preceding_return) const noexcept {
    // Leave the driver enough time to show that it still owns this cadence;
    // an early return can then withdraw the clock instead of our timer sustaining it.
    const auto lead = PhysicalReturnCadence::MinimumObservableHold(period_ms) + work.submit_ms + wake_tail_ms;
    return std::max(requested, preceding_return + period_ms - lead);
  }

  PresentationWork::Projection Project(const PresentationWork& work, double start,
                                       double call_floor, double preceding_return,
                                       std::optional<double> preceding_display = {},
                                        std::optional<double> preceding_copy_ready = {}) const noexcept {
    const auto recorded = start + work.record_ms;
    const auto called = EntryFloor(work, std::max(recorded, call_floor), preceding_return);
    const auto returned = std::max(called + work.submit_ms, preceding_return + period_ms);
    // Present can return while its backbuffer copy still owns this GPU queue.
    const auto gpu_ready = work.CopyReadyAt(recorded, preceding_copy_ready);
    auto displayed = std::max(gpu_ready, returned) + work.after_receipt_ms;
    if (full_scan_ms > 0.) {
      displayed = std::max(displayed, preceding_display ? *preceding_display + full_scan_ms : first_scan_at);
    }
    return {called, returned, displayed, gpu_ready};
  }
};

struct Observation {
  Source source;
  double now = 0.;
  std::span<const Opportunity> opportunities;
  std::span<const Phase> phases;
  uint32_t last_phase = 0;  // Highest actually accepted I for this source.
  bool base_ready = false, base_retry = false, invalidated = false, older_base_owed = false;
  // Set only for a ready successor with a competing B opportunity. The
  // capped route compares its third physical call against this display time.
  std::optional<double> successor_base_at;
  Output output = Output::CONTINUOUS;
  std::optional<CappedOutput> capped_output;
  std::optional<PaidGroupOutput> paid_output;
  // A retry still needs verified pixels, current write ownership and enough
  // time before B. The owner can pass a smaller tail if the copy is intact.
  uint32_t retry_phase = 0;
  // Previous B's actual or otherwise confirmed output time. A Present receipt
  // by itself is not such a time. This may arrive after Group admission.
  std::optional<double> previous_base_output_at;
  ScanMode scan_mode = ScanMode::UNCONFIRMED;
  // Minimum separation between whole-frame scan starts in the proven active
  // no-tear mode. Use a physical bound, not the measured B→B/source cadence.
  std::optional<double> minimum_full_scan_interval_ms;
  // The independent complete source fence is pending and no B copy is holding
  // the writable backbuffer. A physical retry or outstanding B copy is separate.
  bool base_source_pending = false;
  // B's copy-to-output tail after a successful I takes the current buffer.
  // The already staged B copy cannot be credited to that later opportunity.
  std::optional<double> base_retry_tail_ms;
  // Fixed for this B from the preceding same-source accept/scan and one
  // original source period, capped at this B's natural time plus that period.
  // Only evaluates a currently writable I after a real busy B; never wakes B.
  std::optional<double> base_retry_recovery_until;
  // Same-source physical B acceptance plus its measured output tail. This
  // spacing hint is separate from a matched scan and never grants capacity.
  std::optional<double> previous_base_estimate_at;
  // Successful physical handoff of last_phase for this pair, on the submit clock.
  std::optional<double> last_phase_accepted_at;
  // A ready, unstaged B's current start on the continuous, uncapped route.
  std::optional<double> uncapped_base_start;
  bool prepare_continuous = false;
  // A source may borrow phase credit above the refresh range as well. Its
  // accepted I still advances the shared meter before its own B can submit.
  std::optional<SourceGroupCredit> source_credit;
  std::optional<DriverReturnBudget> driver_output;
};

struct Choice {
  Action action = Action::WAIT;
  uint32_t phase = 0;
  std::optional<double> wake_at;
  std::optional<double> display_at;
  double preferred_advance_ms = 0.;
  std::optional<double> call_at;
  // This decision uses only physical quota and keeps the incumbent B time.
  std::optional<double> retained_paid_base_at;
};

// The whole preceding B, including its producer, scanned sooner than the
// current ready-B estimate alone. Use that scan to discard the old
// estimate while keeping its upstream work out of ready-call samples.
inline bool StaleDriverBaseCost(const Group& group, const Choice& choice, double source_arrival,
                                double preceding_arrival, std::optional<double> preceding_scan, double base_cost) noexcept {
  return group.multiplier > 2 && choice.action == Action::BASE && choice.display_at && *choice.display_at > group.base_at
      && preceding_scan && preceding_arrival < *preceding_scan && *preceding_scan <= source_arrival
      && *preceding_scan - preceding_arrival < base_cost;
}

// Called once at source admission. No displayed/accepted previous-B time enters
// the new source clock. A new lateness observation cannot extend an admitted D.
inline Group Admit(const Admission& input, const DriverReturnBudget* driver = nullptr) noexcept {
  const auto multiplier = std::clamp(input.multiplier, 2u, 8u);
  const auto base_tail = (std::isfinite(input.base_tail_ms) && input.base_tail_ms >= 0. ? input.base_tail_ms : 0.);
  Group group{.source = input.source, .base_at = input.source_at + base_tail,
              .base_tail_ms = base_tail, .multiplier = multiplier};
  if (input.natural_base_at && std::isfinite(*input.natural_base_at)) {
    group.natural_base_at = input.natural_base_at;
  }
  const auto earliest = std::max(group.base_at, group.natural_base_at.value_or(group.base_at));
  const auto limit = (input.latest_base_at && std::isfinite(*input.latest_base_at)
                          ? *input.latest_base_at : std::numeric_limits<double>::infinity());
  const auto align = [&](double target) {
    if (target > limit) return limit;
    for (const auto slot : input.fixed_base_slots) {
      if (std::isfinite(slot) && slot >= target && slot <= limit) return slot;
    }
    return target;
  };
  group.base_at = align(earliest);
  if (!std::isfinite(input.source_at) || !std::isfinite(input.source_period_ms) || input.source_period_ms <= 0.
      || !std::isfinite(input.first_image_tail_ms) || input.first_image_tail_ms < 0.) return group;

  group.step_ms = std::max(input.source_period_ms / multiplier, input.minimum_output_period_ms);
  if (input.sample_model_generation != input.source.model_generation) return group;
  // Match the existing short observed timing history. A single healthy sample
  // may seed the clock; record its quality rather than treating it as a bound.
  std::array<double, 16> samples{};
  size_t count = 0;
  for (const auto sample : input.first_phase_samples_ms) {
    if (!std::isfinite(sample) || sample < 0.) continue;
    samples[count++] = sample;
    if (count == samples.size()) break;
  }
  double readable = 0.;
  if (count != 0) {
    std::sort(samples.begin(), samples.begin() + count);
    readable = (samples[(count - 1) / 2] + samples[count / 2]) / 2.;
    group.timing = (count == 1 ? Timing::ESTIMATED : Timing::MEASURED);
  } else if (input.first_phase_estimate_ms && std::isfinite(*input.first_phase_estimate_ms)
             && *input.first_phase_estimate_ms >= 0.) {
    readable = *input.first_phase_estimate_ms;
    group.timing = Timing::ESTIMATED;
  } else {
    return group;
  }
  group.first_readable_at = input.source_at + readable;
  const auto tail = (multiplier - 1) * group.step_ms;
  auto first = input.source_at + (readable + input.first_image_tail_ms);
  double terminal = earliest;
  if (driver) {
    const auto open = std::max(*group.first_readable_at, input.physical_writable_at);
    const auto image = driver->Project(driver->image, open, driver->local_call_floor, driver->last_return);
    first = image.display_at;
    auto previous = image;
    for (uint32_t i = 2; i < multiplier; ++i) {
      previous = driver->Project(driver->image, previous.accepted_at, driver->following_local_floor,
                                 previous.accepted_at, previous.display_at);
    }
    // The last admitted picture is B. Its own copy and receipt-to-display
    // tail are priced here just as they are when choosing each emitted I.
    const auto base = driver->Project(driver->base, previous.accepted_at, driver->following_local_floor,
                                      previous.accepted_at, previous.display_at);
    // A measured displacement of the grant changes this reservation, not
    // the preferred time of any picture or the entry/acceptance limiter.
    terminal = std::max({earliest, base.display_at,
                         base.accepted_at + driver->grant_lateness_ms + driver->base.after_receipt_ms});
  }
  const auto image_aligned_base = first + tail;
  const auto preferred = align(std::max(earliest, image_aligned_base));
  group.base_at = align(std::max(terminal, image_aligned_base));
  if (driver) group.preferred_base_at = preferred;
  // Preserve the measured first-imaging anchor across fractional subtraction
  // at a large clock origin. A clipped preference shifts the source targets.
  group.first_image_at = (preferred == image_aligned_base ? first : preferred - tail);
  return group;
}

// A paid source already has one ordered group, not a second per-image admission
// budget. Compare I and the B that follows it on that group's actual call slots.
inline Choice ChoosePaidGroup(const Group& group, const Observation& input, const PaidGroupOutput& output) noexcept {
  const double due = output.Terminal(group, input.successor_base_at);
  double wake = std::numeric_limits<double>::infinity();
  const auto writable = std::max(input.now, input.opportunities.front().writable_at);
  const auto following_base = [&](const PresentationWork::Projection& image, double display, bool with_preference) {
    auto floor = output.following_base_call_floor;
    if (output.one_per_second) {
      floor = std::max({floor, image.submit_at + 1000., display + 1000. - output.base_call_tail_ms});
    }
    if (with_preference) {
      floor = std::max(floor, std::max(output.source_next, image.submit_at)
                                   + (2. - group.multiplier) * output.period_ms);
    }
    const auto base = output.base.Project(image.accepted_at, floor);
    return std::max({base.display_at, base.submit_at + output.base_call_tail_ms, display + output.full_scan_ms});
  };

  if (!output.retained_base_at) {
    for (const auto& phase : input.phases) {
      if (phase.index <= input.last_phase || phase.index >= group.multiplier || phase.state == PhaseState::UNAVAILABLE
          || (input.retry_phase && input.retry_phase != phase.index)) continue;
      const bool cold_running = (phase.state == PhaseState::IN_FLIGHT && !phase.readable_at && phase.evaluation_started
          && input.last_phase != 0 && phase.index == input.last_phase + 1);
      if (!cold_running && (!phase.readable_at || !std::isfinite(*phase.readable_at))) continue;
      const auto work = output.image.WithCopyProgress(phase.copy_enqueued, phase.copy_retired);
      auto call = group.PaidCallAt(phase.index, output.period_ms, phase.call_to_scan_ms, due,
                                   output.preceding_display, input.last_phase);
      const bool synchronized_suffix = (output.full_scan_ms > 0. && output.preceding_queued
          && output.preceding_display && input.last_phase_accepted_at
          && *output.preceding_display >= *input.last_phase_accepted_at
          && input.last_phase != 0 && input.last_phase + 1 == phase.index && phase.index + 1 == group.multiplier);
      if (output.preceding_queued && !synchronized_suffix) {
        // A queued predecessor alone cannot move the first image earlier.
        call = std::max(call, group.PaidCallAt(phase.index, output.period_ms, phase.call_to_scan_ms, due));
      }
      const auto call_floor = std::max(phase.paid_call_floor, output.source_next - (group.multiplier - 1) * output.period_ms);
      call = std::max(call, call_floor);
      const auto probe_at = call - work.record_ms;
      // A new model generation has no publication sample for this phase yet.
      // If its evaluation has already begun, keep the next booked opportunity
      // revocable until its normal recording time rather than close on I1 again.
      if (cold_running && probe_at <= writable) continue;
      const double start = std::max(writable, cold_running ? probe_at : *phase.readable_at);
      // This I follows an already accepted I in the same synchronized pair.
      // Reserve a distinct scan from that predecessor, then another for B;
      // a late nominal cap slot is not an additional physical constraint.
      const auto first_scan = (synchronized_suffix
          ? std::max(output.first_scan, *output.preceding_display + output.full_scan_ms)
          : output.first_scan);
      const auto picture_at = [&](const PresentationWork::Projection& image) {
        return std::max({image.display_at, image.submit_at + phase.call_to_scan_ms, first_scan});
      };
      const auto image = work.Project(start, call);
      const auto display = picture_at(image);
      if (display >= due || following_base(image, display, true) > due) continue;
      if (phase.state == PhaseState::READABLE && start <= input.now) {
        if (output.full_scan_ms > 0. && output.wake_tail_ms > 0. && output.preceding_display
            && input.last_phase != 0 && phase.index + 1 == group.multiplier && call > start + work.record_ms) {
          // The synchronized terminal I already fits. Aim its call inside the available
          // time for waking, so a late timer doesn't forfeit the separate scan owed to B.
          const auto late = work.Project(start, call + output.wake_tail_ms);
          const auto overrun = following_base(late, picture_at(late), true) - due;
          if (overrun > 0.) {
            const auto preceding_call = *output.preceding_display + output.full_scan_ms - phase.call_to_scan_ms;
            const auto earlier = std::max({call_floor, preceding_call, start + work.record_ms,
                                           call - std::min(overrun, output.wake_tail_ms)});
            if (earlier < call) {
              return {.action = Action::IMAGE, .phase = phase.index, .display_at = picture_at(work.Project(start, earlier)),
                      .call_at = earlier};
            }
          }
        }
        return {.action = Action::IMAGE, .phase = phase.index, .display_at = display, .call_at = call};
      }
      const auto latest = due - std::max(output.base.record_ms + output.base_call_tail_ms,
                                         output.base.Project(0., 0.).display_at);
      if (input.now < latest) wake = std::min(wake, (start > input.now ? std::min(start, latest) : latest));
    }
  }
  if (std::isfinite(wake)) return {.wake_at = wake};

  const auto soft_floor = output.source_next - (input.last_phase ? group.multiplier - 1 : 0) * output.period_ms;
  if (output.full_scan_ms > 0. && output.preceding_reported && output.preceding_display
      && !output.retained_base_at && input.last_phase + 1 == group.multiplier) {
    // The last I has been reported on this output. An earlier completed pair
    // does not need to keep B waiting until its frozen latest time.
    const auto next_scan = *output.preceding_display + std::max({output.full_scan_ms, output.period_ms, group.step_ms});
    const auto target = std::max(next_scan, group.natural_base_at.value_or(next_scan));
    const auto base = output.base_only.Project(writable,
        std::max({target - output.base_call_tail_ms, output.base_call_floor, soft_floor}));
    const auto display = std::max({base.display_at, base.submit_at + output.base_call_tail_ms, output.first_scan});
    if (display < due) return {.action = Action::BASE, .display_at = display, .call_at = base.submit_at};
  }
  const Choice incumbent{.action = Action::BASE, .display_at = due,
      .call_at = (input.last_phase + 1 == group.multiplier
                      ? std::optional(due - output.base_call_tail_ms) : std::nullopt)};
  const auto base_display = [&](double floor) {
    const auto base = output.base_only.Project(writable, floor);
    return std::max({base.display_at, base.submit_at + output.base_call_tail_ms, output.first_scan});
  };
  const auto incumbent_base = base_display(std::max({output.base_call_floor, soft_floor,
                                                    incumbent.call_at.value_or(writable)}));
  const auto physical_due = (output.successor_without_extra
      ? std::min(due, *output.successor_without_extra - std::max(output.period_ms, output.full_scan_ms)) : due);
  const auto retained = std::min(physical_due, output.retained_base_at.value_or(incumbent_base));
  if (output.retained_base_at && input.last_phase + 1 == group.multiplier) {
    return {.action = Action::BASE, .display_at = retained, .call_at = retained - output.base_call_tail_ms,
            .retained_paid_base_at = retained};
  }
  // Only replace an incumbent B action with an actually ready picture that
  // fits with that B. Two compressed gaps can be worse than the original one.
  if (output.preceding_display && *output.preceding_display < retained) {
    const auto previous = *output.preceding_display;
    const auto error = [&](double gap) {
      const auto delta = gap - output.period_ms;
      return delta * delta;
    };
    const auto successor_fits = [&](double floor) {
      if (!output.successor_without_extra) return true;
      const auto next = output.base.Project(retained - output.base_call_tail_ms + output.base.submit_ms, floor);
      return std::max(next.display_at, next.submit_at + output.base_call_tail_ms) <= *output.successor_without_extra;
    };
    for (const auto& phase : input.phases) {
      if (phase.index <= input.last_phase || phase.index >= group.multiplier || !phase.readable_at
          || !std::isfinite(*phase.readable_at) || *phase.readable_at > input.now || phase.state != PhaseState::READABLE
          || (input.retry_phase && input.retry_phase != phase.index)) continue;
      auto best_error = error(retained - previous);
      Choice best;
      const auto work = output.image.WithCopyProgress(phase.copy_enqueued, phase.copy_retired);
      auto open = std::max(writable + work.record_ms, phase.paid_call_floor);
      const auto target = group.PaidCallAt(phase.index, output.period_ms, phase.call_to_scan_ms, retained,
                                           previous, input.last_phase);
      if (output.preceding_queued) {
        open = std::max(open, group.PaidCallAt(phase.index, output.period_ms, phase.call_to_scan_ms, retained));
      }
      for (const auto call : {open, std::max(open, target)}) {
        const auto image = work.Project(writable, call);
        const auto display = std::max({image.display_at, image.submit_at + phase.call_to_scan_ms, output.first_scan});
        if (display <= previous || display >= retained || following_base(image, display, false) > retained) continue;
        auto next_call_floor = output.after_two_call_floor;
        if (output.one_per_second) {
          next_call_floor = std::max(next_call_floor, retained + 1000.);
        } else if (output.rolling_limit == 2) {
          next_call_floor = std::max({next_call_floor, image.submit_at + 1000.,
                                      display + 1000. - output.base_call_tail_ms});
        }
        if (!successor_fits(next_call_floor)) continue;
        auto cost = error(display - previous) + error(retained - display);
        // Include an already readable next phase when choosing between the
        // two times for this phase. The earlier call may leave a slot that a
        // slightly nicer-looking single interval would consume.
        if (!output.one_per_second) {
          for (const auto& later : input.phases) {
            if (later.index <= phase.index || later.index >= group.multiplier || !later.readable_at
                || !std::isfinite(*later.readable_at) || *later.readable_at > input.now
                || later.state != PhaseState::READABLE) continue;
            const auto next = output.image.Project(image.accepted_at, output.following_image_call_floor);
            const auto next_scan = std::max({next.display_at, next.submit_at + later.call_to_scan_ms,
                                             display + output.full_scan_ms});
            auto B_floor = output.after_two_call_floor;
            if (output.rolling_limit == 2) {
              B_floor = std::max({B_floor, image.submit_at + 1000., display + 1000. - output.base_call_tail_ms});
            }
            const auto base = output.base.Project(next.accepted_at, B_floor);
            if (next_scan <= display || next_scan >= retained
                || std::max({base.display_at, base.submit_at + output.base_call_tail_ms,
                             next_scan + output.full_scan_ms}) > retained) continue;
            auto successor_floor = output.after_three_call_floor;
            if (output.rolling_limit == 2) {
              successor_floor = std::max({successor_floor, next.submit_at + 1000.,
                                          next_scan + 1000. - output.base_call_tail_ms});
            } else if (output.rolling_limit == 3) {
              successor_floor = std::max({successor_floor, image.submit_at + 1000.,
                                          display + 1000. - output.base_call_tail_ms});
            }
            if (successor_fits(successor_floor)) {
              cost = std::min(cost, error(display - previous) + error(next_scan - display) + error(retained - next_scan));
            }
          }
        }
        if (cost >= best_error) continue;
        best_error = cost;
        best = {.action = Action::IMAGE, .phase = phase.index, .display_at = display,
                .call_at = call, .retained_paid_base_at = retained};
      }
      // Taking a later phase discards every earlier one. Compare times for
      // this phase before considering which not-yet-accepted phase to skip.
      if (best.action == Action::IMAGE) return best;
    }
  }
  if (output.retained_base_at) {
    return {.action = Action::BASE, .display_at = retained, .call_at = retained - output.base_call_tail_ms,
            .retained_paid_base_at = retained};
  }
  // Once a phase has displayed, B terminates that already-started cadence.
  // Only a B-only source that would otherwise miss its own deadline can
  // drop the stale preference here; advancing B alone can open a long gap.
  if (input.last_phase == 0 && soft_floor > output.base_call_floor && incumbent_base > group.base_at) {
    const auto possible = base_display(output.base_call_floor);
    if (possible <= physical_due) {
      const auto base_at = std::clamp(group.natural_base_at.value_or(physical_due), possible, physical_due);
      return {.action = Action::BASE, .display_at = base_at, .call_at = base_at - output.base_call_tail_ms,
              .retained_paid_base_at = base_at};
    }
  }
  return incumbent;
}

// Compare the next two real driver admissions before occupying the buffer
// with I. A later source can compete for the following grant, not this B's.
inline Choice ChooseDriverGroup(const Group& group, const Observation& in, const DriverReturnBudget& meter) noexcept {
  const auto bound = in.base_retry && in.base_retry_recovery_until
      ? std::max(group.base_at, *in.base_retry_recovery_until) : group.base_at;
  const auto output_spacing = std::max(meter.period_ms, meter.full_scan_ms);
  const auto due = std::min(bound, in.successor_base_at ? *in.successor_base_at - output_spacing : bound);
  const auto next = meter.last_return + meter.period_ms;
  // A source delivered ahead of its active driver-rate deadline already earns
  // one group at that cadence. Render-arrival jitter is not another output wait.
  const bool pace_slow_source = !meter.pacing_source_return && group.step_ms > meter.period_ms;
  const auto writable = std::max(in.now, in.opportunities.front().writable_at);
  double wake = std::numeric_limits<double>::infinity();
  double revocable_until = writable;
  const bool single_image = group.multiplier == 2;
  // An unknown queue tail cannot authorize I. For a live predecessor only,
  // test whether even immediate retirement would leave time for I and B.
  // Wait on its fence within that offer, then price the real queue again.
  const bool recheck = single_image && meter.pending_predecessor && !in.base_retry && !in.retry_phase
      && !in.invalidated && meter.queued_base_copy_ready_at == std::numeric_limits<double>::infinity();
  const auto copy_floor = (recheck ? std::optional(in.now) : single_image ? meter.queued_base_copy_ready_at : std::nullopt);
  const auto project_image = [&](const PresentationWork& work, double start, double floor) {
    return meter.Project(work, start, floor, meter.last_return, {}, copy_floor);
  };
  const auto project_base = [&](const PresentationWork::Projection& preceding) {
    return meter.Project(meter.base, preceding.accepted_at, meter.following_local_floor,
                         preceding.accepted_at, preceding.display_at,
                         single_image ? std::optional(preceding.gpu_ready_at) : std::nullopt);
  };
  for (const auto& phase : in.phases) {
    if (phase.index <= in.last_phase || phase.index >= group.multiplier || phase.state == PhaseState::UNAVAILABLE
        || (in.retry_phase && in.retry_phase != phase.index)) continue;
    const auto work = meter.image.WithCopyProgress(phase.copy_enqueued, phase.copy_retired);
    if (!recheck && !in.base_retry && phase.state == PhaseState::IN_FLIGHT && next > writable) {
      // The driver will hold an early DXGI call without allowing us to change
      // the image. Keep B staged instead, but only inside that same grant and
      // only if an actual publication could still buy I plus the following B.
      const auto image = project_image(work, writable, meter.local_call_floor);
      const auto base = project_base(image);
      if (image.display_at < due && base.display_at <= due) {
        const auto lead = std::max(meter.base.submit_ms, work.record_ms + work.submit_ms) + meter.wake_tail_ms;
        revocable_until = std::max(revocable_until, next - lead);
      }
    }
    // An exhausted forecast has no ETA. A real export already on the CUDA
    // stream may still signal before the last legal I + B handoff.
    const bool pending_export = single_image && phase.state == PhaseState::IN_FLIGHT && phase.export_submitted && !in.base_retry;
    if (!phase.readable_at && !pending_export) continue;
    if (phase.readable_at && !std::isfinite(*phase.readable_at)) continue;
    const auto start = std::max(writable, phase.readable_at.value_or(writable));
    if (in.base_retry && (phase.state != PhaseState::READABLE || start > in.now)) continue;
    // A slow source can leave more space than the driver needs between pictures.
    auto call_floor = std::max(start, meter.local_call_floor);
    if (!in.base_retry && pace_slow_source) {
      const auto target = group.PhaseAt(phase.index, in.previous_base_output_at) - work.after_receipt_ms;
      if (target > next) call_floor = std::max(call_floor, target - work.submit_ms);
    }
    auto image = project_image(work, start, call_floor);
    auto base = project_base(image);
    const auto earliest_floor = std::max(start, meter.local_call_floor);
    if (call_floor > earliest_floor) {
      // A source-phase preference may spend slack, but not a grant that a
      // later phase can still use before this B. Compare the same ordered
      // suffix, including B's own copy and display cost, at both call times.
      const auto remaining_images = [&](const PresentationWork::Projection& first) {
        std::array<PresentationWork::Projection, 8> earliest{};
        earliest[0] = first;
        size_t count = 0;
        for (const auto& later : in.phases) {
          if (later.index <= phase.index || later.index >= group.multiplier || later.state == PhaseState::UNAVAILABLE
              || !later.readable_at || !std::isfinite(*later.readable_at)) continue;
          for (size_t n = count + 1; n != 0; --n) {
            const auto previous = earliest[n - 1];
            const auto started = std::max(previous.accepted_at, *later.readable_at);
            const auto projected = meter.Project(meter.image, started, meter.following_local_floor,
                                                 previous.accepted_at, previous.display_at);
            const auto terminal = project_base(projected);
            if (projected.display_at >= due || terminal.display_at > due) continue;
            if (n > count || projected.accepted_at < earliest[n].accepted_at
                || (projected.accepted_at == earliest[n].accepted_at && projected.display_at < earliest[n].display_at)) {
              earliest[n] = projected;
              count = std::max(count, n);
            }
          }
        }
        return count;
      };
      const auto early = project_image(work, start, earliest_floor);
      if (base.display_at > due || (early.accepted_at < image.accepted_at
          && remaining_images(early) > remaining_images(image))) {
        call_floor = earliest_floor;
        image = early;
        base = project_base(image);
      }
    }
    const auto entry = meter.EntryFloor(work, call_floor, meter.last_return);
    if (image.display_at >= due || base.display_at > due || (in.base_retry && entry > in.now)) continue;
    if (!recheck && phase.state == PhaseState::READABLE && start <= in.now) {
      return {.action = Action::IMAGE, .phase = phase.index, .display_at = image.display_at, .call_at = entry};
    }
    auto latest = due - meter.base.after_receipt_ms
        - std::max(output_spacing, meter.base.record_ms + std::max(meter.base.submit_ms, meter.base.gpu_copy_ms))
        - work.record_ms - work.submit_ms;
    if (single_image) {
      // At 2x a single I owns all GPU work before B in this offer. Fixed
      // grant floors fit before D; starting at D isolates the I + B tail.
      const auto late_image = project_image(work, due, meter.local_call_floor);
      const auto late_base = project_base(late_image);
      latest = due - (std::max(late_image.display_at, late_base.display_at) - due);
      if (recheck) latest -= meter.wake_tail_ms;
    }
    if (in.now < latest) wake = std::min(wake, start > in.now ? std::min(start, latest) : latest);
  }
  if (std::isfinite(wake)) return {.wake_at = wake};
  // Nothing to gain by waiting for an absent I. Only a genuinely slower
  // source with all its I delivered still needs its remaining source spacing.
  const auto preferred = std::min(due, group.preferred_base_at.value_or(due));
  const auto source_floor = (!in.base_retry && in.last_phase + 1 == group.multiplier && pace_slow_source
      && preferred - meter.base.after_receipt_ms > next
      ? std::max(writable, preferred - meter.base.after_receipt_ms - meter.base.submit_ms) : revocable_until);
  const auto base_call = meter.EntryFloor(meter.base, std::max(meter.local_call_floor, source_floor), meter.last_return);
  auto base_display = std::max(next, base_call + meter.base.submit_ms) + meter.base.after_receipt_ms;
  if (meter.full_scan_ms > 0.) base_display = std::max(base_display, meter.first_scan_at);
  return {.action = in.base_retry ? Action::RETRY_BASE : Action::BASE, .display_at = base_display, .call_at = base_call};
}

// The physical owner consumes only IMAGE/BASE/RETRY_BASE, and advances last_phase
// only on acceptance. A WAIT expires against this same group and may wake earlier
// on real input/image/capacity changes.
inline Choice Choose(const Group& group, const Observation& input) noexcept {
  if (input.older_base_owed) return {.action = Action::OLDER_BASE};
  if (input.source != group.source || !std::isfinite(input.now)) return {};
  if (input.driver_output && !input.invalidated
      && input.output == Output::CONTINUOUS && !input.opportunities.empty()) {
    return ChooseDriverGroup(group, input, *input.driver_output);
  }
  if (input.paid_output && input.base_ready && !input.base_retry && !input.invalidated
      && input.output == Output::CONTINUOUS && !input.opportunities.empty()) {
    return ChoosePaidGroup(group, input, *input.paid_output);
  }

  const bool fixed = input.output == Output::FIXED_GRID;
  const auto* capped = (!fixed && input.capped_output ? &*input.capped_output : nullptr);
  const auto baseline = group.natural_base_at.value_or(-std::numeric_limits<double>::infinity());
  const auto due = std::min(group.base_at, input.successor_base_at.value_or(group.base_at));
  const auto retry_limit = (input.base_retry && input.base_retry_recovery_until
                                && std::isfinite(*input.base_retry_recovery_until)
                            ? std::max(group.base_at, *input.base_retry_recovery_until) : group.base_at);
  // An accepted source without a displayed I cannot borrow credit for its
  // B. If even that physical call is past D, an immediately writable I may
  // unlock the same B strictly earlier. Do not wait for a forecast here.
  const auto no_image_call = input.source_credit ? input.source_credit->budget.Earliest(0) : 0.;
  const bool credit_gap = input.source_credit && !fixed && input.base_ready && !input.base_retry
      && !input.invalidated && input.last_phase == 0 && input.now < no_image_call && no_image_call > group.base_at;
  const auto image_limit = credit_gap ? no_image_call : retry_limit;
  const auto image_due = std::min(image_limit, input.successor_base_at.value_or(image_limit));
  const auto base_cutoff = due - group.base_tail_ms;
  const auto base_action = (input.base_retry ? Action::RETRY_BASE : Action::BASE);
  const auto after_image_base_tail = (input.base_retry
      ? input.base_retry_tail_ms.value_or(group.base_tail_ms) : group.base_tail_ms);
  const Opportunity* next_base = nullptr;
  const Opportunity* reserved_base = nullptr;
  for (const auto& opportunity : input.opportunities) {
    if (!std::isfinite(opportunity.display_at) || !std::isfinite(opportunity.writable_at)
        || (fixed && opportunity.display_at < baseline)
        || std::max(input.now, opportunity.writable_at) > opportunity.display_at - group.base_tail_ms) continue;
    if (next_base == nullptr) next_base = &opportunity;
    if (opportunity.display_at >= baseline && opportunity.display_at <= image_due
        && (!input.base_retry || std::max(input.now, opportunity.writable_at) <= opportunity.display_at - after_image_base_tail)
        && (!input.successor_base_at || opportunity.display_at < *input.successor_base_at)) reserved_base = &opportunity;
  }
  const auto base = [&](Action action, const Opportunity* opportunity) -> Choice {
    if (!input.base_ready || opportunity == nullptr) return {};
    const auto start = (fixed ? opportunity->writable_at : std::max(opportunity->writable_at, baseline - group.base_tail_ms));
    if (start > input.now) return {.wake_at = start};
    return {.action = action, .display_at = std::max(baseline, opportunity->display_at)};
  };
  if (input.invalidated || (input.base_retry && !input.base_ready)) return base(base_action, next_base);
  const bool complete = input.last_phase == group.multiplier - 1;
  if (fixed && complete && !input.base_retry && reserved_base != nullptr) return base(base_action, reserved_base);
  const bool base_due = input.now >= base_cutoff || (fixed && reserved_base == nullptr);
  const bool source_gap = base_due && !input.base_ready && input.base_source_pending && !input.base_retry;
  const bool image_time_left = (input.base_retry
      ? input.now < image_due - after_image_base_tail && (!fixed || reserved_base != nullptr)
      : !base_due);
  if (!image_time_left && !source_gap && !credit_gap) return base(base_action, next_base);
  // A retry can give the current slot to a verified I without reserving
  // a future image slot or changing the immediate B fallback.
  const bool current_image_only = source_gap || credit_gap || input.base_retry;

  const auto interval = input.minimum_full_scan_interval_ms.value_or(0.);
  const auto full_scan_gap = (!fixed && input.scan_mode == ScanMode::FULL_FRAME
                                  && std::isfinite(interval) && interval > 0. ? interval : 0.);
  // Once B has actually missed its opportunity, that time no longer limits
  // I. An independently blocked B opens only the current writable slot; a
  // known successor still owns its own opportunity.
  const auto output_bound = (source_gap ? input.successor_base_at.value_or(std::numeric_limits<double>::infinity())
                                        : fixed ? reserved_base->display_at : image_due);
  const auto last_image_display = output_bound - full_scan_gap;
  const auto latest_base_start = output_bound - after_image_base_tail;
  const auto valid_phase = [&](const Phase& phase) {
    return phase.index > input.last_phase && phase.index < group.multiplier && phase.index < 8
           && phase.state != PhaseState::UNAVAILABLE && phase.readable_at && std::isfinite(*phase.readable_at)
           && std::isfinite(phase.tail_ms) && phase.tail_ms >= 0.
           && (!phase.not_before || std::isfinite(*phase.not_before))
           && (!current_image_only || (phase.state == PhaseState::READABLE && *phase.readable_at <= input.now));
  };
  const auto valid_opportunity = [&](const Opportunity& opportunity) {
    return std::isfinite(opportunity.display_at) && std::isfinite(opportunity.writable_at)
           && (!current_image_only || opportunity.writable_at <= input.now)
           && (!source_gap || !fixed || input.now >= opportunity.display_at - group.base_tail_ms);
  };
  const auto nominal_for = [&](const Phase& phase, const Opportunity& opportunity) {
    const auto nominal = (group.timing == Timing::UNMEASURED && !input.previous_base_output_at
                              ? opportunity.display_at : group.PhaseAt(phase.index, input.previous_base_output_at));
    return std::max(nominal, phase.not_before.value_or(nominal));
  };
  const auto start_for = [&](const Phase& phase, const Opportunity& opportunity) {
    auto start = std::max({input.now, opportunity.writable_at, *phase.readable_at});
    if (!fixed && current_image_only && phase.paid_call_floor > 0.) start = std::max(start, phase.paid_call_floor);
    if (phase.not_before) {
      // Fixed scan slots can accept preparation before their media time.
      // Without a proven scan slot, start only once the media time has arrived.
      start = std::max(start, *phase.not_before - (fixed ? phase.tail_ms : 0.));
    }
    return start;
  };
  double wake = std::numeric_limits<double>::infinity();
  if (fixed) {
    std::array<const Phase*, 8> readable{};
    for (const auto& phase : input.phases) {
      if (!valid_phase(phase) || phase.state != PhaseState::READABLE || *phase.readable_at > input.now) continue;
      readable[phase.index] = &phase;
    }
    struct Assignment {
      const Opportunity* first = nullptr;
      uint32_t phase = 0, count = 0;
      double distance = 0., first_start = 0.;
    };
    const auto better = [&](const Assignment& a, const Assignment& b) {
      if (a.count != b.count) return a.count > b.count;
      if (a.distance != b.distance) return a.distance < b.distance;
      if (a.first == nullptr || b.first == nullptr) return false;
      if (a.first->display_at != b.first->display_at) return a.first->display_at < b.first->display_at;
      if (a.phase == b.phase) return false;
      if (a.phase == input.retry_phase) return true;
      if (b.phase == input.retry_phase) return false;
      return a.phase < b.phase;
    };
    std::array<Assignment, 8> best{};
    // Prefix table: either skip this phase/slot or use both. A match extends
    // only a smaller phase on an earlier slot, so no slot or I can be reused.
    const auto last_index = std::min<size_t>(group.multiplier - 1, best.size() - 1);
    for (const auto& opportunity : input.opportunities) {
      if (opportunity.display_at >= last_image_display) break;
      if (!valid_opportunity(opportunity)) continue;
      const auto cutoff = std::min(opportunity.display_at, latest_base_start);
      const auto earlier = best;
      for (size_t index = 1; index <= last_index; ++index) {
        if (better(best[index - 1], best[index])) best[index] = best[index - 1];
        const auto* phase = readable[index];
        if (phase == nullptr || (phase->not_before && opportunity.display_at < *phase->not_before)) continue;
        const auto start = start_for(*phase, opportunity);
        if (start > cutoff - phase->tail_ms || (current_image_only && start > input.now)) continue;
        auto match = earlier[index - 1];
        if (match.first == nullptr) {
          match.first = &opportunity;
          match.phase = phase->index;
          match.first_start = start;
        }
        ++match.count;
        match.distance += std::abs(opportunity.display_at - nominal_for(*phase, opportunity));
        if (better(match, best[index])) best[index] = match;
      }
    }
    const auto& chosen = best[last_index];
    if (chosen.first != nullptr) {
      if (chosen.first_start <= input.now) {
        return {.action = Action::IMAGE, .phase = chosen.phase, .display_at = chosen.first->display_at};
      }
      wake = chosen.first_start;
    }
  }
  for (const auto& opportunity : input.opportunities) {
    if (fixed && opportunity.display_at >= last_image_display) break;
    if (!valid_opportunity(opportunity)) continue;
    uint32_t ready = 0;
    double expected_display = opportunity.display_at;
    double preferred_advance = 0.;
    std::optional<double> selected_call;
    for (const auto& phase : input.phases) {
      if (!valid_phase(phase)) continue;
      if (fixed && phase.state == PhaseState::READABLE) continue;
      if (fixed && phase.not_before && opportunity.display_at < *phase.not_before) continue;
      const auto original_nominal = nominal_for(phase, opportunity);
      auto nominal = original_nominal;
      if (!fixed && !current_image_only && !input.previous_base_output_at && input.previous_base_estimate_at
          && !phase.not_before && phase.state == PhaseState::READABLE && phase.index == input.last_phase + 1) {
        // An early publication can improve spacing between the preceding B
        // and this group's unchanged B. Keep forecasts on the source clock.
        nominal = std::min(nominal, group.PhaseAt(phase.index, input.previous_base_estimate_at));
      }
      const auto submit_tail = phase.submit_tail_ms.value_or(phase.tail_ms);
      if (!fixed && (!std::isfinite(submit_tail) || submit_tail < 0.)) continue;
      const auto scan_tail = (fixed ? phase.tail_ms : std::max(phase.tail_ms, submit_tail));
      const auto image_cutoff = (fixed ? opportunity.display_at : last_image_display) - scan_tail;
      auto stop = std::min(image_cutoff, latest_base_start - (fixed ? phase.tail_ms : submit_tail));
      auto start = start_for(phase, opportunity);
      const bool can_prepare = input.prepare_continuous && !fixed && !current_image_only && capped == nullptr
          && !phase.not_before && phase.index == input.last_phase + 1
          && phase.state == PhaseState::READABLE && start <= input.now;
      if (!fixed && !current_image_only && capped == nullptr && input.uncapped_base_start && !phase.not_before
          && input.last_phase != 0 && phase.index == input.last_phase + 1 && phase.state == PhaseState::READABLE) {
        const auto base_start = std::min(latest_base_start, *input.uncapped_base_start);
        stop = std::min(stop, base_start - submit_tail);
        const auto preferred = nominal - phase.tail_ms;
        if (start <= stop && (preferred > stop || (full_scan_gap == 0. && preferred >= image_cutoff))) {
          // Keep a feasible nominal phase. If it would miss the reserved B,
          // choose an earlier handoff within the remaining real opening.
          auto earlier = start;
          if (!input.previous_base_output_at && input.last_phase_accepted_at
              && *input.last_phase_accepted_at <= input.now && *input.last_phase_accepted_at < base_start) {
            const auto handoff = std::lerp(*input.last_phase_accepted_at, base_start,
                                           1. / (group.multiplier - input.last_phase));
            const auto spaced = handoff - submit_tail;
            if (spaced < stop) earlier = std::max(earlier, spaced);
          }
          nominal = std::min(nominal, earlier + phase.tail_ms);
        }
      }
      if (!fixed && !source_gap && !credit_gap) {
        const auto preferred_start = nominal - phase.tail_ms;
        // With a real output budget the next call may already have a slot.
        // Prepare the next image for that slot if the pair still fits.
        auto budget_start = (capped != nullptr ? capped->budget.Earliest(0, phase.call_to_scan_ms)
                                                     - capped->image.record_ms : preferred_start);
        if (capped != nullptr && capped->budget.mode == SubmitBudget::Mode::VRR_INTERVAL
            && !phase.not_before && !phase.copy_enqueued && start < budget_start) {
          // A readable I can finish its backbuffer work before the reserved
          // call. Recheck the same opportunity and B after staging; do not flip early.
          budget_start = start;
        }
        start = std::max(start, std::min(preferred_start, budget_start));
      }
      auto image_display = start + scan_tail;
      if (capped != nullptr) {
        const auto work = capped->image.WithCopyProgress(phase.copy_enqueued, phase.copy_retired);
        const auto image = work.Project(start, capped->budget.Earliest(0, phase.call_to_scan_ms));
        const auto base_budget = capped->budget.After(image.submit_at, phase.call_to_scan_ms);
        const auto following_base = capped->following_base.Project(image.accepted_at,
            base_budget.Earliest(0, capped->base_call_to_scan_ms));
        // Copies can start after the preceding receipt. A short corrected
        // submit interval cannot shorten a known whole-frame scan interval.
        image_display = std::max(image.display_at, capped->first_scan_at.value_or(image.display_at));
        if (capped->budget.mode == SubmitBudget::Mode::VRR_INTERVAL) {
          image_display = std::max(image_display, image.submit_at + phase.call_to_scan_ms);
        }
        const auto base_display = std::max({following_base.display_at, image_display + full_scan_gap,
                                            following_base.submit_at + capped->base_call_to_scan_ms});
        if (base_display > output_bound || image_display >= last_image_display) continue;
        if (input.successor_base_at) {
          const auto successor_budget = base_budget.After(following_base.submit_at, capped->base_call_to_scan_ms);
          const auto successor = capped->following_base.Project(following_base.accepted_at,
              successor_budget.Earliest(0, capped->base_call_to_scan_ms));
          const auto successor_display = std::max({successor.display_at, base_display + full_scan_gap,
                                                   successor.submit_at + capped->base_call_to_scan_ms});
          if (successor_display > *input.successor_base_at) continue;
        }
        stop = std::min(last_image_display, output_bound) - work.display_ms;
      } else if (!(can_prepare && phase.copy_enqueued)
                 && (start > stop || (!fixed && full_scan_gap == 0. && start >= image_cutoff))) {
        continue;
      }
      std::optional<double> preparable_call;
      if (can_prepare) {
        // Staging early does not buy a later B. Check the actual I call and
        // its acceptance, then leave time to restore B to the same buffer.
        const auto base_start = std::min({latest_base_start, input.uncapped_base_start.value_or(latest_base_start),
            output_bound - input.base_retry_tail_ms.value_or(after_image_base_tail)});
        const auto first_call = std::max(input.now + std::max(0., submit_tail - phase.physical_submit_ms),
                                         phase.paid_call_floor);
        const auto last_call = base_start - phase.physical_submit_ms;
        if (first_call > last_call) continue;
        const auto actual_call = std::clamp(nominal - phase.call_to_scan_ms, first_call, last_call);
        const auto visible = std::max(input.now + phase.tail_ms, actual_call + phase.call_to_scan_ms);
        if (visible >= last_image_display) continue;
        preparable_call = actual_call;
        image_display = visible;
      }
      if (input.source_credit) {
        const auto& credit = *input.source_credit;
        const auto allowance = group.multiplier - 1;
        const auto image_call = preparable_call.value_or(std::max(
            start + std::max(0., submit_tail - phase.physical_submit_ms), phase.paid_call_floor));
        const auto charged = credit.budget.After(image_call);
        const auto next_write = std::max(credit.following_writable, credit.fps == 1 ? image_call + 1000. : 0.);
        const auto following = credit.following_base.Project(std::max(image_call + phase.physical_submit_ms, next_write),
                                                             charged.Earliest(allowance));
        image_display = std::max(image_display, credit.first_scan);
        const auto following_display = std::max({following.display_at, following.submit_at + credit.base_call_to_scan_ms,
                                                 image_display + full_scan_gap});
        if (following_display > output_bound) continue;
        if (input.successor_base_at) {
          // A different B has no credit for images accepted from this source.
          const auto third_write = std::max(credit.successor_writable, credit.fps == 1 ? following.submit_at + 1000.
                                                            : credit.fps == 2 ? image_call + 1000. : 0.);
          const auto next = credit.following_base.Project(std::max(following.accepted_at, third_write),
                                                         charged.After(following.submit_at).Earliest(0));
          if (std::max({next.display_at, next.submit_at + credit.base_call_to_scan_ms,
                        following_display + full_scan_gap}) > *input.successor_base_at) continue;
        }
      }
      if (current_image_only && start > input.now) continue;
      if (phase.state == PhaseState::READABLE && (start <= input.now || can_prepare)) {
        // A shared cap slot takes the next eligible phase in order. The
        // uncapped path can still salvage a later already-due phase.
        if (ready == input.retry_phase && ready != 0) continue;
        if (phase.index == input.retry_phase || ready == 0 || (capped == nullptr ? phase.index > ready : phase.index < ready)) {
          ready = phase.index;
          selected_call = preparable_call;
          preferred_advance = nominal < original_nominal ? std::max(0., original_nominal - phase.tail_ms - input.now) : 0.;
          if (!fixed) expected_display = (source_gap || capped != nullptr || preparable_call
                                              ? image_display : std::max(nominal, image_display));
        }
      } else {
        const auto next = (start > input.now ? start : stop);
        if (next > input.now) wake = std::min(wake, next);
      }
    }
    if (ready != 0) return {.action = Action::IMAGE, .phase = ready, .display_at = expected_display,
                             .preferred_advance_ms = preferred_advance, .call_at = selected_call};
  }
  if (std::isfinite(wake)) return {.wake_at = wake};
  // A complete sequence keeps its last I-to-B interval. The capped route has
  // already reserved that interval if its period also covers a full scan.
  if (!fixed && !current_image_only && complete && (capped == nullptr || capped->budget.interval_ms < full_scan_gap)
      && latest_base_start > input.now) {
    return {.wake_at = latest_base_start};
  }
  return base(base_action, next_base);
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing::playout
