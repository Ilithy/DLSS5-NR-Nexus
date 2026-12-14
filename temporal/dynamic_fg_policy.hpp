/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace renodx::addons::dlss5::temporal_backend::dynamic_fg {

inline constexpr uint32_t MIN_MULTIPLIER = 2;
inline constexpr uint32_t MAX_MULTIPLIER = 8;
inline constexpr uint32_t DEFAULT_MAXIMUM = 4;

struct Options {
  bool enabled = false;
  uint32_t maximum = DEFAULT_MAXIMUM;
  uint32_t target_fps = 0;
  bool target_as_limit = false;
  bool operator==(const Options&) const = default;
};

enum class DisplayMode { UNKNOWN, FIXED_FULL_SCAN, VRR, TEARING };

struct Limits {
  uint32_t nexus_output = 0;     // The positive limit executed for this output.
  uint32_t external_output = 0;  // Confirmed on actual B and I submissions.
  uint32_t external_source = 0;  // Not an output ceiling.
  double refresh_hz = 0.;
  DisplayMode display = DisplayMode::UNKNOWN;
  bool operator==(const Limits&) const = default;
};

enum class GoalSource : uint32_t { UNAVAILABLE, CUSTOM, NEXUS_LIMIT, EXTERNAL_LIMIT, FIXED_REFRESH, VRR_HEADROOM, TEARING_REFERENCE };

struct Goal {
  double requested = 0.;
  double effective = 0.;
  GoalSource source = GoalSource::UNAVAILABLE;
};

inline Goal ResolveGoal(const Options& options, const Limits& limits) noexcept {
  const auto lower = [](double a, double b) { return (a > 0. && b > 0. ? std::min(a, b) : std::max(a, b)); };
  const auto final_limit = lower(limits.nexus_output, limits.external_output);
  const double refresh = (std::isfinite(limits.refresh_hz) && limits.refresh_hz > 0. ? limits.refresh_hz : 0.);
  Goal goal;
  if (options.target_fps > 0) {
    goal = {static_cast<double>(options.target_fps), 0., GoalSource::CUSTOM};
  } else if (final_limit > 0.) {
    goal = {final_limit, 0., final_limit == limits.nexus_output ? GoalSource::NEXUS_LIMIT : GoalSource::EXTERNAL_LIMIT};
  } else if (refresh != 0.) {
    switch (limits.display) {
      case DisplayMode::FIXED_FULL_SCAN: goal = {refresh, 0., GoalSource::FIXED_REFRESH}; break;
      case DisplayMode::VRR: {
        const auto reference = std::floor(refresh - refresh * refresh / 3600.);
        if (reference > 0.) goal = {reference, 0., GoalSource::VRR_HEADROOM};
        break;
      }
      case DisplayMode::TEARING: goal = {refresh, 0., GoalSource::TEARING_REFERENCE}; break;
      case DisplayMode::UNKNOWN: break;
    }
  }
  if (goal.requested > 0.) {
    goal.effective = lower(goal.requested, final_limit);
    if (limits.display == DisplayMode::FIXED_FULL_SCAN) goal.effective = lower(goal.effective, refresh);
  }
  return goal;
}

struct OutputLinkReference {
  uint32_t fps = 0;
  bool fresh = false, external = false, driver_configured = false;

  constexpr void UpdateDriverProfile(std::optional<uint32_t> fps) noexcept {
    if (fps) {
      driver_configured = *fps != 0;
    } else {
      fresh = false;
    }
  }
};

struct OutputLimitChoice {
  uint32_t fps = 0;
  bool linked = false, linked_auto = false;
};

constexpr OutputLimitChoice SelectLinkedOutputLimit(const Options& options, uint32_t saved,
    OutputLinkReference reference = {}, uint32_t applied_auto = 0) noexcept {
  if (!options.enabled || !options.target_as_limit || reference.external || reference.driver_configured) return {.fps = saved};
  if (options.target_fps != 0) return {.fps = options.target_fps, .linked = true};
  if (saved != 0 || reference.fps == 0 || (!reference.fresh && reference.fps != applied_auto)) return {.fps = saved};
  return {.fps = reference.fps, .linked = true, .linked_auto = true};
}

// The reference belongs to the physical output, never to its own cap.
// Short observation gaps can retain an existing link but cannot start one.
struct AutoOutputReference {
  DisplayMode display = DisplayMode::UNKNOWN;
  OutputLinkReference value;

  void Observe(Limits limits, std::optional<uint32_t> driver_profile, bool display_verified, bool vrr_requested) noexcept {
    value.fresh = false;
    value.UpdateDriverProfile(driver_profile);
    if (limits.external_output != 0) {
      value.external = true;
    } else if (driver_profile == 0u) {
      value.external = false;
    }
    if (value.external || value.driver_configured) {
      display = DisplayMode::UNKNOWN;
      value.fps = 0;
      return;
    }
    if (!driver_profile || !display_verified || limits.display == DisplayMode::UNKNOWN) return;
    if (value.fps != 0 && ((display == DisplayMode::FIXED_FULL_SCAN && limits.display == display)
                    || (display == DisplayMode::VRR && vrr_requested && limits.display != display))) {
      value.fresh = true;
      return;
    }
    limits.nexus_output = 0;
    const auto target = ResolveGoal({}, limits).effective;
    if (target >= 1. && target <= 1'000'000.) {
      display = limits.display;
      value.fps = static_cast<uint32_t>(target);
      value.fresh = true;
    }
  }
};

struct SourceSupply {
  double observed = 0.;
  double estimate = 0.;
  double possible = 0.;
};

inline SourceSupply EstimateSource(double interval_ms, double waiting_ms,
                                   std::optional<double> exclusive_ms = {}) noexcept {
  if (!(interval_ms > 0.) || !std::isfinite(interval_ms)) return {};
  waiting_ms = std::clamp(waiting_ms, 0., interval_ms);
  const double paid = (exclusive_ms ? std::clamp(*exclusive_ms, 0., waiting_ms) : 0.);
  const auto faster = interval_ms - (exclusive_ms ? paid : waiting_ms);
  return {.observed = 1000. / interval_ms,
          .estimate = (interval_ms > paid ? 1000. / (interval_ms - paid) : 1000. / interval_ms),
          .possible = (faster > 0. ? 1000. / faster : 0.)};
}

enum class Evidence { NONE, SDK_CALIBRATED, PHYSICAL, SCAN, STREAMLINE_REPORTED };

// The target comparison already accounts for the nominal spacing of each
// mode. Penalize additional holds, not the regular cadence at a lower rate.
inline std::optional<double> ExcessHoldP95(std::optional<double> gap_p95, double fps) noexcept {
  if (!gap_p95 || !(fps > 0.) || !std::isfinite(fps)) return std::nullopt;
  return std::max(0., *gap_p95 - 1000. / fps);
}

// All values belong to one closed, attributable interval of the actual mode.
struct Sample {
  uint32_t multiplier = MIN_MULTIPLIER;
  Evidence evidence = Evidence::NONE;
  double seconds = 0., shown = 0., left_fps = 0., right_fps = 0., proxy_error = 0.;
  double source_fps = 0., possible_source_fps = 0.;
  std::array<double, MAX_MULTIPLIER + 1> candidate_source_ceiling{};
  std::optional<double> base_age_p95, gap_p95;
  double age_error = 0., hold_error = 0.;
  uint32_t missing_base = 0, late_phase_mask = 0, groups = 0, pacing_mask = 0;
  std::array<uint32_t, MAX_MULTIPLIER> accepted_phases{}, readable_phases{};
  bool comparable = false;
  bool request_unapplied = false;  // Only attempts belonging to the current request.

  double Fps() const noexcept { return seconds > 0. ? shown / seconds : 0.; }
  double Error() const noexcept {
    if (seconds <= 0.) return 0.;
    return std::max({1. / seconds, std::abs(left_fps - right_fps) / 2., proxy_error});
  }
  bool Valid() const noexcept {
    return comparable && evidence != Evidence::NONE && seconds >= 2. && source_fps > 0.;
  }
};

struct Cost {
  double recovery_seconds = 0.;
  double changes_lost = 0.;
};

enum class Action { HOLD, INITIAL, ADAPT, PROBE_UP, PROBE_DOWN, RESTORE, ACCEPT_TRIAL, REFUSED };

struct Decision {
  uint32_t multiplier = MIN_MULTIPLIER;
  Action action = Action::HOLD;
};

class Controller {
 public:
  void Reset(uint32_t start, uint32_t legal, bool retain_unavailable = false) noexcept {
    *this = {};
    legal_ = legal & ((1u << (MAX_MULTIPLIER + 1)) - (1u << MIN_MULTIPLIER));
    const auto anchor = std::clamp(start, MIN_MULTIPLIER, MAX_MULTIPLIER);
    active_ = AtOrBelow(anchor);
    if (!retain_unavailable && !(legal_ & (1u << active_)) && legal_ != 0) {
      active_ = Neighbors(anchor)[1];
    }
    desired_ = active_;
  }

  [[nodiscard]] uint32_t Desired() const noexcept { return desired_; }
  [[nodiscard]] uint32_t Active() const noexcept { return active_; }
  [[nodiscard]] bool Changing() const noexcept { return desired_ != active_; }

  // Comparison samples can expire without reopening a rejected move.
  void InvalidateSamples() noexcept {
    last_ = {};
    votes_ = 0;
    ClearChangeVotes();
  }

  // A refusal belongs to this output and capability version. The caller resets
  // when the underlying capacity is actually different, not on the next B.
  Decision Refused(uint32_t multiplier) noexcept {
    const auto previous = desired_;
    if (multiplier >= MIN_MULTIPLIER && multiplier <= MAX_MULTIPLIER) {
      legal_ &= ~(1u << multiplier);
      if (desired_ == multiplier) {
        desired_ = AtOrBelow(active_);
      }
    }
    if (trial_.has_value() && trial_->candidate == multiplier) {
      trial_.reset();
    }
    votes_ = 0;
    return {desired_, desired_ != previous ? Action::REFUSED : Action::HOLD};
  }

  using NeighborCosts = std::array<Cost, MAX_MULTIPLIER + 1>;
  Decision Observe(const Sample& actual, const Goal& goal, Cost cost = {},
                   const NeighborCosts* costs_from_current = nullptr) noexcept {
    const auto price = [&](uint32_t next) { return costs_from_current != nullptr ? (*costs_from_current)[next] : cost; };
    const auto multiplier = actual.multiplier;
    if (multiplier < MIN_MULTIPLIER || multiplier > MAX_MULTIPLIER
        || !(legal_ & (1u << multiplier)) || !(goal.effective > 0.)) {
      return {desired_, Action::HOLD};
    }
    if (multiplier != desired_) {
      // Old groups and delayed feedback cannot finish a new trial. Only an
      // interval of new attempts which actually saw this request can do so.
      if (!trial_ || !actual.request_unapplied || actual.seconds < std::max(2., cost.recovery_seconds)) {
        return {desired_, Action::HOLD};
      }
      return RejectTrial(false, multiplier);
    }
    if (restoring_) {
      if (!actual.Valid()) return {desired_, Action::HOLD};
      restoring_ = false;
      active_ = multiplier;
      last_[multiplier] = actual;
      return {desired_, Action::HOLD};
    }

    if (trial_.has_value()) {
      const auto before = trial_->baseline;
      // Missing feedback does not settle a good trial. One completed interval
      // is the observation bound; retirement is still owned by the backend.
      if (actual.seconds < 2.) return {desired_, Action::HOLD};
      if (actual.Valid() && Better(before, actual, goal.effective, cost, true)) {
        last_[multiplier] = actual;
        active_ = multiplier;
        rejected_[multiplier] = {};
        trial_.reset();
        votes_ = 0;
        return {desired_, Action::ACCEPT_TRIAL};
      }
      if (actual.Valid()) last_[multiplier] = actual;
      return RejectTrial(actual.Valid(), multiplier);
    }

    if (!actual.Valid()) {
      votes_ = 0;
      ClearChangeVotes();
      return {desired_, Action::HOLD};
    }
    active_ = multiplier;
    if (const auto& prior = last_[multiplier];
        prior && std::abs(prior->source_fps - actual.source_fps) > prior->Error() + actual.Error()) {
      // A supply change measured at the same multiplier invalidates cross-mode
      // predictions. The other mode's old FPS is not this workload's ceiling.
      last_ = {};
      votes_ = 0;
    }
    last_[multiplier] = actual;
    uint32_t reopening = 0;
    const auto direction = [](double delta, double band) { return (delta > band ? 1 : delta < -band ? -1 : 0); };
    for (uint32_t candidate = MIN_MULTIPLIER; candidate <= MAX_MULTIPLIER; ++candidate) {
      auto& rejection = rejected_[candidate];
      if (rejection.attempts == 0) continue;
      const auto& baseline = rejection.baseline;
      if (baseline.multiplier != multiplier || baseline.evidence != actual.evidence) {
        rejection.change = {};
        continue;
      }
      ++rejection.windows;
      const Change change{.output = direction(actual.Fps() - baseline.Fps(), baseline.Error() + actual.Error()),
          .source = direction(actual.source_fps - baseline.source_fps, 2. * actual.Error()),
          .new_late = actual.late_phase_mask & ~baseline.late_phase_mask,
          .recovered = baseline.late_phase_mask & ~actual.late_phase_mask};
      const auto& previous = rejection.change;
      // A short spike can invalidate rate estimates without making the
      // same rejected move useful. Reopen only on repeated, same-direction
      // evidence against the original mode and output evidence layer.
      if ((change.output != 0 && change.output == previous.output) || (change.source != 0 && change.source == previous.source)
          || (change.new_late & previous.new_late) != 0 || (change.recovered & previous.recovered) != 0) {
        rejection = {};
        last_[candidate].reset();
      } else {
        rejection.change = change;
        if (change.output != 0 || change.source != 0 || change.new_late != 0 || change.recovered != 0) {
          reopening |= 1u << candidate;
        }
      }
    }

    const auto moves = Neighbors(multiplier);
    auto next = multiplier;
    Action action = Action::HOLD;
    for (const auto neighbor : moves) {
      if (neighbor == 0 || rejected_[neighbor].attempts != 0 || !last_[neighbor].has_value()
          || !Better(actual, *last_[neighbor], goal.effective, price(neighbor), false)) continue;
      if (next == multiplier || Better(*last_[next], *last_[neighbor], goal.effective, {}, false)) {
        next = neighbor;
        action = Action::ADAPT;
      }
    }

    if (next == multiplier) {
      const double fps = actual.Fps(), slack = actual.Error();
      const bool near_goal = std::abs(fps - goal.effective) <= slack;
      const auto worth_probe = [&](uint32_t neighbor) {
        if (neighbor == 0) return false;
        const auto transition = price(neighbor);
        const double horizon = std::max(4., transition.recovery_seconds);
        const auto& retry = rejected_[neighbor];
        if (retry.attempts != 0 && (reopening & (1u << neighbor)) == 0
            && (!retry.inconclusive || retry.attempts >= 2 || retry.windows * actual.seconds < horizon)) return false;
        if (last_[neighbor].has_value() && retry.attempts == 0) return false;
        // The measured B rate is not an independent upper bound under a
        // cap. An unknown neighbor gets one bounded comparative trial.
        const double ceiling = actual.candidate_source_ceiling[neighbor];
        if (ceiling > 0. && ceiling * neighbor + slack < std::min(fps, goal.effective)
            && actual.late_phase_mask == 0 && actual.missing_base == 0) return false;
        // At the target, a lower mode can exchange generated slots for
        // fresh game frames. Price only that potential; the trial still has
        // to demonstrate it in B age or long intervals before we keep it.
        const double fresh_base_potential = neighbor < multiplier
            ? std::max(0., std::min(fps, goal.effective) / neighbor - actual.source_fps) : 0.;
        return transition.changes_lost < horizon * std::max(fresh_base_potential, std::abs(fps - goal.effective) - slack)
            || transition.changes_lost == 0.;
      };
      const bool can_probe_up = worth_probe(moves[1]);
      if (worth_probe(moves[0]) && (near_goal || fps > goal.effective + slack
          || actual.late_phase_mask != 0 || actual.missing_base != 0
          || actual.source_fps * moves[0] >= goal.effective - slack
          || (!can_probe_up && fps < goal.effective - slack))) {
        next = moves[0];
        action = Action::PROBE_DOWN;
      } else if (can_probe_up && fps < goal.effective - slack && actual.missing_base == 0) {
        next = moves[1];
        action = Action::PROBE_UP;
      }
    }

    if (next == multiplier) {
      votes_ = 0;
      return {desired_, Action::HOLD};
    }
    votes_ = (next == voted_ ? votes_ + 1 : 1);
    voted_ = next;
    // The first plausible reopening can count as a normal vote but cannot
    // issue a request until the failed move has real corroboration.
    if (votes_ < 2 || (reopening & (1u << next)) != 0) return {desired_, Action::HOLD};
    votes_ = 0;
    ClearChangeVotes();
    desired_ = next;
    trial_ = Trial{actual, next};
    return {desired_, action};
  }

 private:
  struct Trial {
    Sample baseline;
    uint32_t candidate;
  };
  struct Change {
    int output = 0, source = 0;
    uint32_t new_late = 0, recovered = 0;
  };
  struct Rejection {
    Sample baseline;
    uint32_t windows = 0;
    bool inconclusive = false;
    uint32_t attempts = 0;
    Change change;
  };

  void ClearChangeVotes() noexcept {
    for (auto& rejection : rejected_) {
      rejection.change = {};
    }
  }

  Decision RejectTrial(bool measured, uint32_t applied) noexcept {
    auto& rejection = rejected_[trial_->candidate];
    rejection = {.baseline = trial_->baseline, .windows = 0, .inconclusive = !measured,
                 .attempts = rejection.attempts + 1};
    desired_ = trial_->baseline.multiplier;
    trial_.reset();
    restoring_ = applied != desired_;
    votes_ = 0;
    return {desired_, Action::RESTORE};
  }

  static bool Better(const Sample& before, const Sample& after, double goal, Cost cost, bool already_changed) noexcept {
    if (!after.Valid() || after.evidence != before.evidence) return false;
    const double improvement = std::abs(before.Fps() - goal) - std::abs(after.Fps() - goal);
    const double band = before.Error() + after.Error();
    const double horizon = std::max(4., cost.recovery_seconds);
    const auto different = [](auto a, auto b, double band) {
      return (a && b ? (*a > *b + band ? 1 : (*b > *a + band ? -1 : 0)) : 0);
    };
    const auto age = different(after.base_age_p95, before.base_age_p95, after.age_error + before.age_error);
    const auto before_hold = ExcessHoldP95(before.gap_p95, before.Fps());
    const auto after_hold = ExcessHoldP95(after.gap_p95, after.Fps());
    const auto hold = different(after_hold, before_hold, after.hold_error + before.hold_error);
    if (age > 0 || hold > 0 || after.missing_base > before.missing_base) return false;
    if (horizon * (improvement - band) > cost.changes_lost) return true;
    if (std::abs(improvement) > band || after.multiplier >= before.multiplier) return false;
    if (age < 0 || hold < 0 || after.missing_base < before.missing_base) {
      // At the same output rate only the demonstrated increase in fresh Bs
      // can repay a measured output loss. Timing improvements with no lost
      // output still break the tie; prediction error is not a benefit.
      return cost.changes_lost == 0.
          || horizon * std::max(0., after.source_fps - before.source_fps) > cost.changes_lost;
    }
    // A probe at the same throughput needs an observed experience gain.
    // Among known candidates, prefer the smaller neutral mode at zero cost.
    return !already_changed && cost.changes_lost == 0.
        && before.base_age_p95 && after.base_age_p95 && before_hold && after_hold;
  }

  std::array<uint32_t, 2> Neighbors(uint32_t multiplier) const noexcept {
    std::array<uint32_t, 2> result{};
    for (auto lower = multiplier; lower > MIN_MULTIPLIER;) {
      --lower;
      if (legal_ & (1u << lower)) {
        result[0] = lower;
        break;
      }
    }
    for (auto upper = multiplier + 1; upper <= MAX_MULTIPLIER; ++upper) {
      if (legal_ & (1u << upper)) {
        result[1] = upper;
        break;
      }
    }
    return result;
  }

  uint32_t AtOrBelow(uint32_t multiplier) const noexcept {
    while (multiplier > MIN_MULTIPLIER && !(legal_ & (1u << multiplier))) --multiplier;
    return multiplier;  // With no legal mode this is an unapplied request, not a capability.
  }

  uint32_t legal_ = 0;
  uint32_t active_ = MIN_MULTIPLIER, desired_ = MIN_MULTIPLIER, voted_ = MIN_MULTIPLIER, votes_ = 0;
  bool restoring_ = false;
  std::optional<Trial> trial_;
  std::array<std::optional<Sample>, MAX_MULTIPLIER + 1> last_;
  std::array<Rejection, MAX_MULTIPLIER + 1> rejected_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::dynamic_fg
