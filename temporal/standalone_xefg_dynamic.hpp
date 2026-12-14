/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <span>

#include "../temporal_fg_api.hpp"
#include "dynamic_fg_feedback.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {

enum class DynamicDelivery { PREPARING, CONFIRMED, BASE_ONLY, UNAVAILABLE };
enum class DynamicStart { FIXED_SETTING, CONFIRMED_OUTPUT, DEFAULT };

struct DynamicStatus {
  uint64_t intent = 0, source_epoch = 0, source_sequence = 0;
  uint32_t desired = 0, applied = 0, last_confirmed = 0, multiplier_seen = 0;
  uint32_t accepted_mask = 0, legal = 0, streamline_presented = 0;
  dynamic_fg::Evidence evidence = dynamic_fg::Evidence::NONE;
  double physical_fps = 0., multiplier_observed = 0., proxy_error = 0.;
  std::array<double, 2> split_fps{};
  int64_t window_begin_ns = 0, window_end_ns = 0;
  uint64_t window_serial = 0;
  dynamic_fg::Goal goal;
  uint32_t external_output = 0;
  DynamicDelivery delivery = DynamicDelivery::PREPARING;
  DynamicStart start = DynamicStart::DEFAULT;
  PacingOwner first_owner = PacingOwner::UNCONFIRMED;
  dynamic_fg::Action decision = dynamic_fg::Action::HOLD;

  // SL owns the intermediate flips, so even a confirmed group has only
  // its base in the mask of physical Presents made directly by Nexus.
  bool BaseOnly() const noexcept { return accepted_mask == 1u && streamline_presented == 0; }
};

class DynamicOutput {
 public:
  struct Run {
    uint64_t intent = 0;
    uint32_t multiplier = 0;
  };
  struct Source {
    Run run;
    uint64_t epoch = 0, sequence = 0, color = 0;
    int64_t source_ns = 0;
    double wait_ms = 0.;
    uint64_t nr_workload = 0;
    bool nr_pending = false;
  };
  struct Delivery {
    Source source;
    uint32_t accepted_mask = 0, multiplier = 0;
    std::array<int64_t, dynamic_fg::MAX_MULTIPLIER> accepted_ns{};
    PacingOwner first_owner = PacingOwner::UNCONFIRMED;
    bool rejected = false, complete_range = true, attempted = false;
    uint32_t streamline_presented = 0;
    dynamic_fg::Evidence evidence = dynamic_fg::Evidence::PHYSICAL;
  };

  Run Select(dynamic_fg::Options options, uint32_t fixed, uint32_t possible) noexcept {
    if (!options.enabled) {
      if (options_.enabled) Invalidate();
      options_ = options;
      return {.multiplier = fixed};
    }
    const auto maximum = std::clamp(options.maximum, dynamic_fg::MIN_MULTIPLIER, dynamic_fg::MAX_MULTIPLIER);
    const auto allowed = possible & ((1u << (maximum + 1)) - (1u << dynamic_fg::MIN_MULTIPLIER));
    if (options_ != options || possible_ != possible || status_.intent == 0) {
      const auto old_requested = status_.desired;
      const auto actual = status_.last_confirmed;
      const bool reconfigure = options_.enabled && status_.intent != 0;
      // An independent 2x request still needs to recover its own pair. In
      // other modes a soft edit starts where this output actually succeeded.
      const bool keep_own_two = reconfigure && old_requested == 2 && status_.applied == 0;
      const auto anchor = (keep_own_two ? 2u : actual != 0 ? actual : reconfigure ? old_requested : fixed);
      status_.start = (actual != 0 ? DynamicStart::CONFIRMED_OUTPUT
                                    : fixed != 0 ? DynamicStart::FIXED_SETTING : DynamicStart::DEFAULT);
      if (possible_ != possible) refused_ &= possible;
      possible_ = possible;
      const auto legal = allowed & ~refused_;
      const auto preferred = (anchor < dynamic_fg::MIN_MULTIPLIER ? dynamic_fg::MIN_MULTIPLIER : anchor);
      const bool own_two_failed = reconfigure && old_requested == 2 && (refused_ & (1u << 2)) != 0;
      policy_.Reset(preferred, legal, own_two_failed);
      status_.legal = legal;
      Issue(policy_.Desired(), dynamic_fg::Action::INITIAL);
      options_ = options;
    }
    return {.intent = status_.intent, .multiplier = status_.desired};
  }

  void Refused(Run run) noexcept {
    if (run.intent == 0 || run.intent != status_.intent || run.multiplier != status_.desired) return;
    refused_ |= 1u << run.multiplier;
    status_.legal &= ~(1u << run.multiplier);
    const auto decision = policy_.Refused(run.multiplier);
    if (decision.multiplier != run.multiplier) {
      Issue(decision.multiplier, decision.action);
    } else {
      status_.applied = 0;
      status_.delivery = DynamicDelivery::UNAVAILABLE;
    }
  }

  void Invalidate(bool same_output = true) noexcept {
    unapplied_ = {};
    const auto last = (same_output ? status_.last_confirmed : 0u);
    status_ = {.last_confirmed = last};
    window_.Reset();
    prior_ = {};
    latest_ = {};
    costs_ = {};
    options_ = {};
    possible_ = 0;
    refused_ = 0;
    confirmed_external_ = 0;
    observed_display_ = dynamic_fg::DisplayMode::UNKNOWN;
    observed_refresh_ = 0.;
    pacing_mask_ = 0;
    scope_initialized_ = false;
    last_base_ns_ = 0;
    conversion_ = {};
  }

  DynamicStatus Read() const noexcept { return status_; }

  void Observe(const Delivery& frame, const dynamic_fg::Limits& limits, uint64_t clock_scope = 0) noexcept {
    const auto& source = frame.source;
    const auto accepted = frame.accepted_mask;
    if (source.sequence == 0 || (latest_.epoch == source.epoch && latest_.sequence >= source.sequence)
        || latest_.epoch > source.epoch || !(accepted & 1u)) return;
    const bool streamline = frame.evidence == dynamic_fg::Evidence::STREAMLINE_REPORTED;
    const bool reported = streamline && accepted == 1 && frame.complete_range && frame.first_owner == PacingOwner::STREAMLINE
        && frame.streamline_presented == frame.multiplier && frame.multiplier >= dynamic_fg::MIN_MULTIPLIER
        && frame.multiplier <= dynamic_fg::MAX_MULTIPLIER;
    const bool paired = (reported || (accepted & 3u) == 3u);
    const bool confirmed = paired && frame.multiplier == source.run.multiplier;
    const auto base = frame.accepted_ns[0];
    const bool consecutive = latest_.epoch == source.epoch && latest_.sequence + 1 == source.sequence;
    const auto preceding_base = (consecutive ? last_base_ns_ : 0);
    latest_ = source;
    last_base_ns_ = base;
    if (paired && (confirmed || source.run.intent == 0)) {
      status_.last_confirmed = frame.multiplier;
    }
    if (source.run.intent == 0 || source.run.intent != status_.intent || source.run.multiplier != status_.desired) return;
    const auto& actual = frame.accepted_ns;
    status_.source_epoch = source.epoch;
    status_.source_sequence = source.sequence;
    status_.accepted_mask = accepted;
    status_.streamline_presented = (reported ? frame.streamline_presented : 0u);
    status_.multiplier_seen = frame.multiplier;
    status_.first_owner = (paired ? frame.first_owner : PacingOwner::UNCONFIRMED);
    status_.applied = confirmed ? frame.multiplier : 0;
    const bool refused = (refused_ & (1u << source.run.multiplier)) != 0;
    status_.delivery = confirmed ? DynamicDelivery::CONFIRMED
        : frame.rejected || refused ? DynamicDelivery::UNAVAILABLE : DynamicDelivery::BASE_ONLY;
    status_.external_output = limits.external_output;
    status_.goal = dynamic_fg::ResolveGoal(options_, limits);

    auto previous_limits = limits_;
    previous_limits.external_output = limits.external_output;
    previous_limits.display = limits.display;
    previous_limits.refresh_hz = limits.refresh_hz;
    const bool external_changed = limits_.external_output != limits.external_output;
    const bool display_observed = limits.display != dynamic_fg::DisplayMode::UNKNOWN;
    const bool display_was_observed = limits_.display != dynamic_fg::DisplayMode::UNKNOWN;
    const bool have_display = observed_display_ != dynamic_fg::DisplayMode::UNKNOWN;
    // Fixed scan statistics are resamples of the same mode. The actual
    // nominal mode and native Sync changes are carried by clock_scope.
    const bool display_changed = display_observed && (limits.display != observed_display_
        || (limits.display != dynamic_fg::DisplayMode::FIXED_FULL_SCAN && limits.refresh_hz != observed_refresh_));
    const bool scope_changed = scope_initialized_ && (limits != previous_limits || display_changed
        || (!source.nr_pending && source.nr_workload != workload_) || source.epoch != source_epoch_
        || clock_scope != clock_scope_ || (external_changed && limits.external_output != 0
            && limits.external_output != confirmed_external_));
    if (scope_changed || (scope_initialized_ && (external_changed || (have_display && display_observed != display_was_observed)))) {
      window_.Reset();
      InvalidateRate();
      prior_ = {};
      unapplied_ = {};
      pacing_mask_ = 0;
      if (scope_changed) {
        confirmed_external_ = 0;
        observed_display_ = dynamic_fg::DisplayMode::UNKNOWN;
        observed_refresh_ = 0.;
        costs_ = {};
        conversion_ = {};
        // A new real constraint needs its own observations.
        policy_.Reset(status_.desired, status_.legal, true);
      } else {
        policy_.InvalidateSamples();
      }
    }
    scope_initialized_ = !source.nr_pending || scope_initialized_;
    limits_ = limits;
    source_epoch_ = source.epoch;
    clock_scope_ = clock_scope;
    if (limits.external_output != 0) {
      confirmed_external_ = limits.external_output;
    }
    if (!source.nr_pending) {
      workload_ = source.nr_workload;
    }
    if (display_observed) {
      observed_display_ = limits.display;
      observed_refresh_ = limits.refresh_hz;
    }
    const bool external_unknown = limits.external_output == 0 && confirmed_external_ != 0;
    const bool display_unknown = !display_observed && observed_display_ != dynamic_fg::DisplayMode::UNKNOWN;
    auto comparison_goal = status_.goal;
    if (external_unknown || display_unknown) {
      // Keep the previous trial's bound for its unresolved observation.
      // The status above still reflects what the latest source can prove.
      auto comparable_limits = limits;
      if (external_unknown) {
        comparable_limits.external_output = confirmed_external_;
      }
      if (display_unknown) {
        comparable_limits.display = observed_display_;
        comparable_limits.refresh_hz = observed_refresh_;
      }
      comparison_goal = dynamic_fg::ResolveGoal(options_, comparable_limits);
    }
    if (!intent_confirmed_ && conversion_.baseline_fps > 0. && conversion_.known) {
      const bool first = conversion_.start_ns == 0;
      if (first) {
        // A retained old B can already have covered part of the handoff.
        conversion_.start_ns = std::max(source.source_ns, preceding_base);
      }
      conversion_.known = consecutive && frame.complete_range
          && source.source_ns > 0 && base > conversion_.start_ns;
      if (conversion_.known && reported) {
        conversion_.accepted += frame.streamline_presented;
      } else if (conversion_.known) {
        for (uint32_t phase = 0; phase < actual.size(); ++phase) {
          if ((accepted & (1u << phase)) != 0 && actual[phase] > conversion_.start_ns && actual[phase] <= base) {
            ++conversion_.accepted;
          }
        }
      }
    }
    if (source.nr_pending) {
      window_.Reset();
      InvalidateRate();
      prior_ = {};
      unapplied_ = {};
      return;
    }
    if (!confirmed) {
      if (!intent_confirmed_) {
        const bool comparable_attempt = frame.attempted && frame.complete_range;
        if (!comparable_attempt || unapplied_.epoch != source.epoch
            || unapplied_.sequence + 1 != source.sequence || base <= unapplied_.base) {
          unapplied_ = {.epoch = source.epoch, .sequence = source.sequence, .base = base, .start = (comparable_attempt ? base : 0)};
          return;
        }
        if (unapplied_.start == 0) unapplied_.start = base;
        unapplied_.sequence = source.sequence;
        unapplied_.base = base;
        const auto duration = Milliseconds(base - unapplied_.start) / 1000.;
        if (duration >= 2.) {
          const auto decision = policy_.Observe({.multiplier = source.run.multiplier, .seconds = duration, .request_unapplied = true},
              comparison_goal, CurrentCost());
          if (decision.multiplier != status_.desired) Issue(decision.multiplier, decision.action);
        }
        return;
      }
    } else if (!intent_confirmed_) {
      intent_confirmed_ = true;
      if (from_ >= dynamic_fg::MIN_MULTIPLIER && from_ != status_.desired && conversion_.known && conversion_.start_ns > 0) {
        const auto seconds = Milliseconds(base - conversion_.start_ns) / 1000.;
        costs_[from_][status_.desired] = {.recovery_seconds = seconds,
            .changes_lost = std::max(0., conversion_.baseline_fps * seconds - conversion_.accepted)};
      }
    }
    if (!frame.complete_range) {
      window_.Reset();
      prior_ = {};
      return;
    }
    const auto previous = prior_;
    prior_ = frame;
    if (previous.source.sequence == 0 || previous.source.epoch != source.epoch
        || previous.source.sequence + 1 != source.sequence || !(base > previous.accepted_ns[0])
        || source.source_ns <= previous.source.source_ns || previous.source.source_ns <= 0
        || base < source.source_ns) {
      window_.Reset();
      return;
    }

    std::array<double, dynamic_fg::MAX_MULTIPLIER> gaps{};
    size_t used = 0;
    auto preceding = previous.accepted_ns[0];
    for (uint32_t phase = 1; phase < source.run.multiplier; ++phase) {
      if (!(accepted & (1u << phase))) continue;
      if (actual[phase] < preceding || actual[phase] > base) {
        window_.Reset();
        return;
      }
      gaps[used++] = Milliseconds(actual[phase] - preceding);
      preceding = actual[phase];
    }
    // SL returns the whole batch in one call. Its count can drive the rate
    // estimate, but B-to-B timing cannot yield the gaps between those images.
    if (!streamline) {
      gaps[used++] = Milliseconds(base - preceding);
    }
    const auto feedback_mask = (reported ? (1u << frame.streamline_presented) - 1u : accepted);
    if (window_.Empty()) window_begin_ns_ = previous.accepted_ns[0];
    auto evidence = window_.Record({.elapsed_ms = Milliseconds(base - previous.accepted_ns[0]),
        .source_interval_ms = Milliseconds(source.source_ns - previous.source.source_ns),
        // A wait after the preceding source entered can affect this interval,
        // but its overlap with game work is unknown. Never subtract it from observed supply.
        .source_wait_ms = previous.source.wait_ms, .base_age_ms = Milliseconds(base - source.source_ns),
        .gaps_ms = std::span(gaps).first(used), .accepted_mask = feedback_mask,
        .pacing_mask = paired && frame.first_owner != PacingOwner::UNCONFIRMED
            ? 1u << static_cast<uint32_t>(frame.first_owner) : 0u},
        source.run.multiplier, frame.evidence);
    if (!evidence) return;
    if (external_unknown || display_unknown) {
      evidence->comparable = false;
    }
    if (evidence->Valid()) {
      if (evidence->pacing_mask != 0) {
        if (pacing_mask_ != 0 && pacing_mask_ != evidence->pacing_mask) {
          policy_.InvalidateSamples();
        }
        pacing_mask_ = evidence->pacing_mask;
      }
      status_.physical_fps = evidence->Fps();
      status_.evidence = evidence->evidence;
      status_.multiplier_observed = evidence->shown / evidence->groups;
      status_.proxy_error = evidence->Error();
      status_.split_fps = {evidence->left_fps, evidence->right_fps};
      status_.window_serial = ++window_serial_;
      status_.window_begin_ns = window_begin_ns_;
      status_.window_end_ns = base;
    } else {
      InvalidateRate();
    }
    const auto decision = policy_.Observe(*evidence, comparison_goal, CurrentCost(), &costs_[source.run.multiplier]);
    status_.decision = decision.action;
    if (decision.multiplier != status_.desired) Issue(decision.multiplier, decision.action);
  }

 private:
  static double Milliseconds(int64_t ns) noexcept { return static_cast<double>(ns) / 1'000'000.; }
  void InvalidateRate() noexcept {
    status_.evidence = dynamic_fg::Evidence::NONE;
    status_.physical_fps = status_.multiplier_observed = status_.proxy_error = 0.;
    status_.window_begin_ns = status_.window_end_ns = 0;
    status_.window_serial = 0;
    status_.split_fps = {};
  }
  dynamic_fg::Cost CurrentCost() const noexcept {
    return from_ <= dynamic_fg::MAX_MULTIPLIER ? costs_[from_][status_.desired] : dynamic_fg::Cost{};
  }

  void Issue(uint32_t multiplier, dynamic_fg::Action action) noexcept {
    from_ = status_.last_confirmed;
    conversion_ = {.baseline_fps = (status_.applied == from_ && status_.window_serial != 0 ? status_.physical_fps : 0.)};
    status_.intent = ++serial_;
    status_.source_epoch = status_.source_sequence = 0;
    status_.desired = multiplier;
    status_.applied = 0;
    status_.accepted_mask = 0;
    status_.streamline_presented = 0;
    status_.multiplier_seen = 0;
    InvalidateRate();
    status_.delivery = DynamicDelivery::PREPARING;
    status_.first_owner = PacingOwner::UNCONFIRMED;
    status_.decision = action;
    window_.Reset();
    prior_ = {};
    pacing_mask_ = 0;
    intent_confirmed_ = false;
    unapplied_ = {};
  }

  struct Unapplied {
    uint64_t epoch = 0, sequence = 0;
    int64_t base = 0, start = 0;
  } unapplied_;
  struct Conversion {
    double baseline_fps = 0.;
    int64_t start_ns = 0;
    uint32_t accepted = 0;
    bool known = true;
  } conversion_;

  dynamic_fg::Options options_;
  dynamic_fg::Limits limits_;
  dynamic_fg::DisplayMode observed_display_ = dynamic_fg::DisplayMode::UNKNOWN;
  double observed_refresh_ = 0.;
  dynamic_fg::Controller policy_;
  dynamic_fg::FeedbackWindow window_;
  std::array<dynamic_fg::Controller::NeighborCosts, dynamic_fg::MAX_MULTIPLIER + 1> costs_{};
  DynamicStatus status_;
  Delivery prior_;
  Source latest_;
  uint64_t serial_ = 0, source_epoch_ = 0, clock_scope_ = 0, workload_ = 0, window_serial_ = 0;
  uint32_t from_ = 0, possible_ = 0, refused_ = 0, confirmed_external_ = 0, pacing_mask_ = 0;
  bool intent_confirmed_ = false, scope_initialized_ = false;
  int64_t last_base_ns_ = 0, window_begin_ns_ = 0;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
