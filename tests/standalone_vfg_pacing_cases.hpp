/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

#include "../temporal/standalone_vfg_flip_meter.hpp"
#include "../temporal/standalone_vfg_opportunities.hpp"
#include "../temporal/standalone_vfg_pacing.hpp"
#include "../temporal/standalone_vfg_playout.hpp"

namespace standalone_vfg_pacing_cases {
namespace pacing = renodx::addons::dlss5::temporal_backend::standalone_vfg::pacing;
namespace playout = pacing::playout;

inline void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

inline void CheckContinuous() {
  using namespace playout;
  constexpr std::array samples{5., 5., 5.};
  {
    GameCadence source;
    const auto freeze = [&](double measured) {
      source.Advance(true, true, measured);
      const double period = source.Period();
      return Admit({.source = {1, 2, 9, 3}, .source_at = 0., .source_period_ms = period,
                    .first_image_tail_ms = 1., .multiplier = 3, .sample_model_generation = 3,
                    .first_phase_estimate_ms = 44., .latest_base_at = 40. + period, .natural_base_at = 40.});
    };
    Check(freeze(0.).base_at == 40. && source.Period() == 0. && freeze(24.).base_at == 61. && freeze(24.).base_at == 61.,
          "VFG seeds uncapped group spacing from real source intervals");
    Check(freeze(15.).base_at == 61. && freeze(30.).base_at == 61. && freeze(24.).base_at == 61.,
          "VFG absorbs one compressed owner turn and the following long return without pushing debt forward");
    Check(freeze(12.).base_at == 61. && freeze(12.).base_at == 52.,
          "VFG follows a sustained faster source within two completed intervals");
    source = {};
    Check(freeze(0.).base_at == 40. && freeze(18.).base_at == 57., "VFG never carries pacing history across a source discontinuity");
    source.Advance(false, false, 50.);
    // This owned B already paid at intake, before zero was selected at display.
    source.Advance(false, true, 50.);
    Check(freeze(39.).base_at == 40. && source.Period() == 0. && freeze(24.).base_at == 61.,
          "VFG does not carry a paid 60 FPS group or its boundary interval into uncapped 3x");
  }
  {
    pacing::SampleHistory service;
    for (const double value : {4., 10., 12.}) service.Record(value);
    std::array<double, pacing::MAX_FORECAST_SAMPLES> projected{};
    const auto count = service.ProjectUnfinished(16., 8., projected);
    Check(count == 2 && projected[0] == 26. && projected[1] == 28.
              && service.ProjectUnfinished(16., 14., projected) == 0,
          "VFG freezes admission from actual dispatch and comparable unfinished service");
    const auto group = Admit({.source = {1, 2, 3, 4}, .source_at = 100., .source_period_ms = 20.,
                              .first_image_tail_ms = 1., .base_tail_ms = 2., .multiplier = 2,
                              .sample_model_generation = 4, .first_phase_samples_ms = {projected.data(), count},
                              .latest_base_at = 152., .natural_base_at = 132.});
    Check(group.first_readable_at == 127. && group.base_at == 138., "VFG charges the measured source wait once");
    const Phase unseen{.index = 1, .state = PhaseState::IN_FLIGHT, .readable_at = 137., .tail_ms = 1.};
    const Opportunity slot{.display_at = 138., .writable_at = 136.};
    Check(Choose(group, {.source = group.source, .now = 136., .opportunities = {&slot, 1},
                         .phases = {&unseen, 1}, .base_ready = true}).action == Action::BASE,
          "VFG keeps the original B deadline when a still-unpublished phase exceeds its forecast");
  }
  // The physical buffer is still current after a busy I. Its real copy fence
  // determines whether that work must still fit before B's existing slot.
  const PresentationWork full_copy{.record_ms = .75, .gpu_copy_ms = 3., .submit_ms = .5, .display_ms = 1.};
  for (const bool copy_retired : {false, true}) {
    const auto remaining = full_copy.WithCopyProgress(true, copy_retired);
    const Group group{.source = {1, 2, 3, 4}, .base_at = 30., .base_tail_ms = 2., .step_ms = 5.,
                      .multiplier = 3, .timing = Timing::MEASURED, .natural_base_at = 30.};
    const Opportunity slot{.display_at = 28.5, .writable_at = 26.5};
    const Phase phase{.index = 2, .state = PhaseState::READABLE, .readable_at = 20.,
                      .tail_ms = remaining.gpu_copy_ms + remaining.submit_ms + remaining.display_ms,
                      .submit_tail_ms = remaining.submit_ms, .copy_enqueued = true, .copy_retired = copy_retired};
    const auto choice = Choose(group, {.source = group.source, .now = 26.5, .opportunities = {&slot, 1},
                                       .phases = {&phase, 1}, .last_phase = 1, .base_ready = true, .retry_phase = 2});
    Check((choice.action == Action::IMAGE) == copy_retired,
          "VFG retries a current image before B once its backbuffer copy has retired");
  }
  for (const auto multiplier : {2u, 3u, 4u}) {
    for (uint64_t sequence = 1; sequence <= 2; ++sequence) {
      const auto group = Admit({.source = {1, 2, sequence, 3}, .source_at = 100. + (sequence - 1) * 23.,
                                .source_period_ms = 23., .first_image_tail_ms = .75, .base_tail_ms = .5,
                                .multiplier = multiplier, .sample_model_generation = 3,
                                .first_phase_samples_ms = samples});
      std::array<Phase, 3> phases{};
      for (uint32_t i = 1; i < multiplier; ++i) {
        const auto now = group.PhaseAt(i) - .75;
        phases[i - 1] = {.index = i, .state = PhaseState::READABLE, .readable_at = now, .tail_ms = .75};
        const Opportunity slot{.display_at = group.PhaseAt(i), .writable_at = now};
        const auto result = Choose(group, {.source = group.source, .now = now, .opportunities = {&slot, 1},
                                           .phases = phases, .last_phase = i - 1, .base_ready = true});
        Check(result.action == Action::IMAGE && result.phase == i && result.display_at == slot.display_at,
              "VFG continuous playout sends each verified phase of consecutive sources");
      }
      const auto now = group.base_at - group.base_tail_ms;
      const Opportunity slot{.display_at = group.base_at, .writable_at = now};
      const auto result = Choose(group, {.source = group.source, .now = now, .opportunities = {&slot, 1},
                                         .phases = phases, .last_phase = multiplier - 1, .base_ready = true});
      Check(result.action == Action::BASE && result.display_at == group.base_at,
            "VFG continuous playout preserves the independent B deadline for each source");
    }
  }

  const auto cold = Admit({.source = {1, 2, 3, 3}, .source_at = 20., .source_period_ms = 23.,
                           .first_image_tail_ms = .75, .base_tail_ms = .5, .sample_model_generation = 3});
  constexpr Opportunity cold_slot{.display_at = 20.5, .writable_at = 20.};
  constexpr Phase late_input{.index = 1, .state = PhaseState::IN_FLIGHT, .readable_at = 21., .tail_ms = .75};
  Check(cold.timing == Timing::UNMEASURED && cold.base_at == 20.5
            && Choose(cold, {.source = cold.source, .now = 20., .opportunities = {&cold_slot, 1},
                             .phases = {&late_input, 1}, .base_ready = true}).action == Action::BASE,
        "VFG sends the cold B without reserving an interval for unverified input after B");

  const auto group = Admit({.source = cold.source, .source_at = 20., .source_period_ms = 33.,
                            .first_image_tail_ms = .75, .base_tail_ms = .5, .multiplier = 4,
                            .sample_model_generation = 3, .first_phase_samples_ms = samples});
  constexpr Opportunity early_slot{.display_at = 25.5, .writable_at = 25.};
  constexpr Phase in_flight{.index = 1, .state = PhaseState::IN_FLIGHT, .readable_at = 25., .tail_ms = .75};
  Observation observed{.source = group.source, .now = 25., .opportunities = {&early_slot, 1},
                       .phases = {&in_flight, 1}, .base_ready = true};
  const auto wait = Choose(group, observed);
  Check(wait.action == Action::WAIT && wait.wake_at == group.base_at - group.base_tail_ms - .75,
        "VFG can recheck a reachable live estimate but cannot submit unverified pixels");
  constexpr Phase verified{.index = 2, .state = PhaseState::READABLE, .readable_at = 33.,
                           .tail_ms = .75, .submit_tail_ms = .5};
  constexpr Opportunity second_slot{.display_at = 34., .writable_at = 33.25};
  observed.now = 33.25;
  observed.opportunities = {&second_slot, 1};
  observed.phases = {&verified, 1};
  observed.retry_phase = 2;
  const auto retry_image = Choose(group, observed);
  Check(retry_image.action == Action::IMAGE && retry_image.phase == 2,
        "VFG can preserve a verified I2 after missing I1 and retain the attempted phase on retry");
  observed.successor_base_at = 34.;
  Check(Choose(group, observed).action == Action::BASE,
        "VFG yields to real successor B pressure rather than borrowing its opportunity");
  observed.successor_base_at.reset();
  observed.invalidated = true;
  Check(Choose(group, observed).action == Action::BASE, "VFG preserves the real B when its model pair is invalidated");
  observed.invalidated = false;
  observed.base_retry = true;
  observed.retry_phase = 0;
  observed.phases = {};
  observed.opportunities = {};
  Check(Choose(group, observed).action == Action::WAIT, "VFG never submits a busy B without capacity");
  observed.opportunities = {&second_slot, 1};
  Check(Choose(group, observed).action == Action::RETRY_BASE, "VFG retries the same B when capacity returns");
  observed.older_base_owed = true;
  Check(Choose(group, observed).action == Action::OLDER_BASE, "VFG cannot cross an older B");
  observed.older_base_owed = false;
  observed.source.model_generation++;
  Check(Choose(group, observed).action == Action::WAIT, "VFG discards choices for an obsolete model generation");

  const auto ample = Admit({.source = group.source, .source_at = 30., .source_period_ms = 10.,
                            .first_image_tail_ms = 0., .base_tail_ms = .5, .sample_model_generation = 3,
                            .first_phase_samples_ms = samples, .natural_base_at = 30.});
  constexpr Opportunity live_slot{.display_at = 34.5, .writable_at = 34.};
  constexpr Phase costly_i{.index = 1, .state = PhaseState::READABLE, .readable_at = 33.,
                           .tail_ms = 6.2, .submit_tail_ms = 6.1};
  observed = {.source = ample.source, .now = 34., .opportunities = {&live_slot, 1},
              .phases = {&costly_i, 1}, .base_ready = true};
  const auto base = Choose(ample, observed);
  Check(ample.base_at == 40. && base.action == Action::BASE && base.display_at == 34.5,
        "VFG immediately sends a ready B when a real verified I cannot pay its submission tail");
  observed.base_ready = false;
  Check(Choose(ample, observed).action == Action::WAIT, "VFG does not infer complete B color from its nominal clock");

  const Group handoff{.source = group.source, .base_at = 81.5, .base_tail_ms = .5,
                      .step_ms = 12.5, .multiplier = 4, .timing = Timing::MEASURED};
  constexpr Opportunity open{.display_at = 27., .writable_at = 26.};
  Phase early{.index = 1, .state = PhaseState::READABLE, .readable_at = 26., .tail_ms = 1.};
  Observation current{.source = handoff.source, .now = 26., .opportunities = {&open, 1},
                      .phases = {&early, 1}, .base_ready = true};
  Check(handoff.PhaseAt(1) == 44. && Choose(handoff, current).action == Action::WAIT,
        "VFG uses its source clock without a preceding physical receipt");
  current.previous_base_estimate_at = -2.;
  const auto early_image = Choose(handoff, current);
  Check(early_image.action == Action::IMAGE && early_image.phase == 1 && early_image.preferred_advance_ms == 17.,
        "VFG can submit an already verified I1 into the unused interval after its reference B");
  early.state = PhaseState::IN_FLIGHT;
  Check(Choose(handoff, current).action == Action::WAIT, "VFG cannot advance a predicted image");
  early.state = PhaseState::READABLE;
  early.not_before = 35.;
  Check(Choose(handoff, current).action == Action::WAIT, "VFG preserves the earliest authorized media time");
  early.not_before.reset();
  current.previous_base_output_at = 31.5;
  Check(Choose(handoff, current).action == Action::WAIT, "VFG prefers the confirmed same-image scan to its estimate");
  current.previous_base_output_at.reset();
  constexpr Opportunity base_slot{.display_at = 81.5, .writable_at = 81.};
  current.now = 81.;
  current.opportunities = {&base_slot, 1};
  Check(Choose(handoff, current).action == Action::BASE, "VFG retains the due complete B");

  const Group tail{.source = group.source, .base_at = 30., .base_tail_ms = 4., .step_ms = 3.,
                   .multiplier = 3, .timing = Timing::MEASURED, .natural_base_at = 30.};
  Opportunity writable{.display_at = 28., .writable_at = 24.};
  Phase next_i{.index = 2, .state = PhaseState::READABLE, .readable_at = 23.,
               .tail_ms = 1.5, .submit_tail_ms = 1.};
  Observation remaining{.source = tail.source, .now = 24., .opportunities = {&writable, 1},
                        .phases = {&next_i, 1}, .last_phase = 1, .base_ready = true, .successor_base_at = 34.,
                        .uncapped_base_start = 26.};
  const auto rescued = Choose(tail, remaining);
  Check(rescued.action == Action::IMAGE && rescued.phase == 2 && rescued.display_at == 25.5,
        "VFG uses a writable I2 before its nominal time would consume the reserved B preparation");
  remaining.uncapped_base_start = 23.;
  Check(Choose(tail, remaining).action != Action::IMAGE, "VFG yields when the current B preparation already owns the writer");
  remaining.uncapped_base_start.reset();
  Check(Choose(tail, remaining).action != Action::IMAGE, "VFG preserves the phase preference with a source-paid output cap");
  remaining.uncapped_base_start = 26.;
  remaining.successor_base_at = 27.;
  Check(Choose(tail, remaining).action != Action::IMAGE, "VFG retains the earlier successor bound for I2");
  remaining.successor_base_at = 34.;
  next_i.not_before = 29.;
  Check(Choose(tail, remaining).action != Action::IMAGE, "VFG respects an authorized media phase time");
  next_i.not_before.reset();

  remaining.last_phase_accepted_at = 21.;
  writable = {.display_at = 26., .writable_at = 22.};
  remaining.now = 22.;
  next_i.readable_at = 22.;
  const auto spaced = Choose(tail, remaining);
  Check(spaced.action == Action::WAIT && spaced.wake_at == 22.5,
        "VFG spaces the remaining real handoffs between the actual I1 acceptance and the reserved B start");
  remaining.now = 22.5;
  Check(Choose(tail, remaining).action == Action::IMAGE, "VFG can commit the ready I2 at its adjusted time");
  auto healthy = tail;
  healthy.step_ms = 5.;
  Check(Choose(healthy, remaining).wake_at == 23.5, "VFG keeps an already feasible nominal handoff");
  remaining.uncapped_base_start = 23.;
  remaining.now = 24.;
  Check(Choose(healthy, remaining).action != Action::IMAGE,
        "VFG applies the actual B cutoff even when the source-clock preference fit the frozen one");
  remaining.uncapped_base_start = 26.;
  remaining.now = 26.;
  writable = {.display_at = 30., .writable_at = 26.};
  Check(Choose(tail, remaining).action == Action::BASE, "VFG still starts B at its original deadline");
}

inline void CheckDisplayOpportunities() {
  using namespace pacing;
  constexpr double REFRESH = 1000. / 120.;
  constexpr uint32_t OUTPUT_CAP = 80;
  const FixedOpportunityClock fixed_clock(0, 0, 120, 1, OUTPUT_CAP);
  constexpr std::array<int64_t, 8> ordinals{3, 5, 6, 8, 9, 11, 12, 14};
  auto ordinal = fixed_clock.FirstAllowedAtOrAfter(25.);
  Check(fixed_clock.FirstAtOrAfter(26.) == 4 && fixed_clock.FirstAllowedAtOrAfter(26.) == 5
            && fixed_clock.FirstAtOrAfter(42.) == fixed_clock.FirstAllowedAtOrAfter(42.),
        "VFG cap delay distinguishes the next unfettered refresh from the entitled one");
  for (size_t i = 0; i + 1 < ordinals.size(); ++i) {
    Check(ordinal == ordinals[i], "VFG 120 Hz / 80 FPS uses fractional refresh entitlement");
    const auto next = fixed_clock.NextAllowed(*ordinal);
    Check(next == ordinals[i + 1] && fixed_clock.TimeOf(*next) > fixed_clock.TimeOf(*ordinal),
          "VFG capped fixed-grid opportunities remain distinct across fractional refresh counts");
    ordinal = next;
  }
  const std::array fixed_slots{fixed_clock.TimeOf(3), fixed_clock.TimeOf(5), fixed_clock.TimeOf(6)};
  const auto group = playout::Admit({
      .source = {1, 2, 6, 3}, .source_period_ms = 56., .first_image_tail_ms = 1., .base_tail_ms = .5,
      .sample_model_generation = 3, .first_phase_estimate_ms = 24.25, .fixed_base_slots = fixed_slots});
  const std::array opportunities{
      playout::Opportunity{.display_at = fixed_slots[0], .writable_at = 24.},
      playout::Opportunity{.display_at = fixed_slots[1], .writable_at = 40.},
      playout::Opportunity{.display_at = fixed_slots[2], .writable_at = 49.},
  };
  constexpr playout::Phase i1{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 23.75, .tail_ms = 1.};
  playout::Observation observed{.source = group.source, .now = 24., .opportunities = opportunities,
                                .phases = {&i1, 1}, .base_ready = true, .output = playout::Output::FIXED_GRID};
  const auto fixed = playout::Choose(group, observed);
  Check(fixed.action == playout::Action::IMAGE && fixed.phase == 1 && fixed.display_at == 25.
            && group.PhaseAt(1) > 25. && group.base_at > fixed_slots.back(),
        "VFG sends I1 on the nearest feasible fixed refresh despite a small early phase error");
  observed.last_phase = 1;
  observed.now = 49.5;
  const auto base = playout::Choose(group, observed);
  Check(base.action == playout::Action::BASE && base.display_at == fixed_slots[2],
        "VFG preserves the last feasible fixed slot for B");

  // The output clock is confirmed by composition feedback even with SyncInterval zero.
  const FixedOpportunityClock composed_clock(0, 0., 120, 1);
  const std::array composed_slots{composed_clock.TimeOf(1), composed_clock.TimeOf(2), composed_clock.TimeOf(3)};
  const auto composed = playout::Admit({
      .source = {1, 2, 7, 3}, .source_period_ms = 12., .first_image_tail_ms = .5, .base_tail_ms = .5, .multiplier = 3,
      .sample_model_generation = 3, .first_phase_estimate_ms = 7., .natural_base_at = 25.,
      .fixed_base_slots = composed_slots});
  const std::array composed_opportunities{
      playout::Opportunity{.display_at = composed_slots[0], .writable_at = 7.},
      playout::Opportunity{.display_at = composed_slots[1], .writable_at = composed_slots[0]},
      playout::Opportunity{.display_at = composed_slots[2], .writable_at = composed_slots[1]},
  };
  constexpr std::array ready_at_seven{
      playout::Phase{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 7., .tail_ms = .5},
      playout::Phase{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 7., .tail_ms = .5},
  };
  constexpr std::array actions{playout::Action::IMAGE, playout::Action::IMAGE, playout::Action::BASE};
  for (size_t i = 0; i < actions.size(); ++i) {
    const auto opportunities = std::span(composed_opportunities).subspan(i);
    const auto choice = playout::Choose(composed, {.source = composed.source, .now = composed_slots[i] - .5,
                                                  .opportunities = opportunities, .phases = ready_at_seven,
                                                  .last_phase = static_cast<uint32_t>(i), .base_ready = true,
                                                  .output = playout::Output::FIXED_GRID, .previous_base_output_at = 0.});
    Check(choice.action == actions[i] && choice.display_at == composed_slots[i] && (i == 2 || choice.phase == i + 1),
          "VFG confirmed composed 120 Hz sends distinct 3x phases at 8.333 and 16.667 ms, then B at 25 ms");
  }

  const FixedOpportunityClock tied_clock(0, 0., 125, 1);
  const std::array tied_slots{tied_clock.TimeOf(1), tied_clock.TimeOf(2), tied_clock.TimeOf(3)};
  const auto tied_group = playout::Admit({
      .source = {1, 2, 8, 3}, .source_period_ms = 24., .first_image_tail_ms = .5, .base_tail_ms = .5, .multiplier = 4,
      .sample_model_generation = 3, .first_phase_estimate_ms = 6., .latest_base_at = 24., .natural_base_at = 24.,
      .fixed_base_slots = tied_slots});
  const std::array tied_opportunities{
      playout::Opportunity{.display_at = tied_slots[0], .writable_at = 7.},
      playout::Opportunity{.display_at = tied_slots[1], .writable_at = 8.},
      playout::Opportunity{.display_at = tied_slots[2], .writable_at = 16.},
  };
  constexpr std::array tied_phases{
      playout::Phase{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 6., .tail_ms = .5},
      playout::Phase{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 7., .tail_ms = .5},
      playout::Phase{.index = 3, .state = playout::PhaseState::UNAVAILABLE},
  };
  for (size_t i = 0; i < actions.size(); ++i) {
    const auto opportunities = std::span(tied_opportunities).subspan(i);
    const auto choice = playout::Choose(tied_group, {.source = tied_group.source, .now = tied_slots[i] - .5,
                                                   .opportunities = opportunities, .phases = tied_phases,
                                                   .last_phase = static_cast<uint32_t>(i), .base_ready = true,
                                                   .output = playout::Output::FIXED_GRID, .previous_base_output_at = 0.});
    Check(choice.action == actions[i] && choice.display_at == tied_slots[i] && (i == 2 || choice.phase == i + 1),
          "VFG fixed 125 Hz assigns I1 and I2 to 8 and 16 ms when their nearest refresh ties, then B at 24 ms");
  }

  FixedRefreshClassifier classifier;
  classifier.Reset(120, 1);
  constexpr double QPC_ORIGIN = 1000.;
  for (int64_t refresh = 0; refresh < 8; ++refresh) {
    Check(!classifier.Observe(100 + refresh, QPC_ORIGIN + 10. * refresh, true) && !classifier.IsFixed(),
          "VFG 10 ms feedback does not confirm a reported 120 Hz fixed grid");
  }
  classifier.Reset(120, 1);
  for (int64_t refresh = 0; refresh < 3; ++refresh) {
    const auto time = QPC_ORIGIN + REFRESH * refresh;
    Check(!classifier.Observe(100 + refresh, time, false), "VFG unmatched feedback alone cannot prove fixed output");
    const auto matched = classifier.Observe(100 + refresh, time, true);
    Check(matched == (refresh == 2) && classifier.Observe(100 + refresh, time, true) == matched,
          "VFG uses independent matched samples to confirm the fixed grid");
  }
  Check(!classifier.Observe(103, QPC_ORIGIN + 2 * REFRESH + 10., false) && !classifier.IsFixed(),
        "VFG contradictory real feedback invalidates a confirmed fixed grid");

  VariableRefresh vrr(4, REFRESH);
  constexpr double CAP_PERIOD = 1000. / OUTPUT_CAP;
  const auto observe = [&](double interval, bool queue_backed, bool cap_gap) {
    return CanObserveVariableRefresh(queue_backed, cap_gap) && vrr.Observe(interval);
  };
  Check(!observe(2 * CAP_PERIOD, true, true) && !observe(20., false, false)
            && vrr.PeriodMs() == REFRESH && !vrr.HasObservations(),
        "VFG cap idle and unbacked observations do not affect the VRR seed");
  for (int refresh = 0; refresh < 20; ++refresh) observe(REFRESH, true, false);
  observe(20., true, false);
  Check(std::abs(vrr.PeriodMs() - REFRESH) < 1.e-9, "VFG VRR clock ignores an isolated long interval");
  for (int refresh = 0; refresh < 4; ++refresh) {
    Check(observe(20., true, false), "VFG accepts queue-backed VRR feedback with an active cap");
  }
  Check(vrr.HasObservations() && vrr.PeriodMs() == 20. && std::max(vrr.PeriodMs(), CAP_PERIOD) == 20.,
        "VFG uses sustained 50 Hz observations under an 80 FPS cap");

  const playout::Group variable_group{.source = group.source, .base_at = 50., .base_tail_ms = .5,
                                      .step_ms = 20., .timing = playout::Timing::MEASURED};
  constexpr playout::Opportunity variable_slot{.display_at = 31., .writable_at = 30.};
  constexpr playout::Phase variable_i{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 30.,
                                      .tail_ms = 1.};
  observed = {.source = group.source, .now = 30., .opportunities = {&variable_slot, 1}, .phases = {&variable_i, 1},
              .base_ready = true, .scan_mode = playout::ScanMode::FULL_FRAME, .minimum_full_scan_interval_ms = REFRESH};
  Check(playout::Choose(variable_group, observed).action == playout::Action::IMAGE,
        "VFG sends I when the observed continuous output allows a distinct scan before B");
  observed.minimum_full_scan_interval_ms = vrr.PeriodMs();
  Check(playout::Choose(variable_group, observed).action == playout::Action::BASE,
        "VFG sends B when slower continuous output cannot scan I separately before it");
}

inline void CheckContinuousCap() {
  {
    namespace vfg = renodx::addons::dlss5::temporal_backend::standalone_vfg;
    using namespace std::chrono_literals;
    constexpr auto period = 38461539ns;
    const vfg::Clock::time_point start{};
    auto anchor = start;
    for (int i = 1; i <= 115; ++i) {
      const auto due = anchor + period;
      anchor = vfg::SourcePeriodAnchor(due, due + 286us, period, true);
      Check(anchor == start + i * period, "VFG a source timer wake does not add its overshoot to every following frame");
    }
    const auto due = anchor + period;
    Check(vfg::SourcePeriodAnchor(due, due + 3ms, period, false) == due + 3ms
              && vfg::SourcePeriodAnchor(due, due + period, period, true) == due + period
              && vfg::SourcePeriodAnchor(due, due - 7ms, period, true) == due - 7ms,
          "VFG a late producer, a missed period and a cancelled wait start from the actual return");
  }
  using namespace playout;
  constexpr double PERIOD = 1000. / 104.;
  // Stray PID 46668 / source 1834, in milliseconds from source intake.
  constexpr double I1_CALL = 20.4688, I2_RETURN = 30.5994, I3_READY = 22.8696;
  constexpr double OLD_B_CALL = 40.8330, OLD_B_SCAN = 42.2582, B_DEADLINE = 51.139;
  const Group group{.source = {1, 2, 1834, 7}, .base_at = B_DEADLINE, .base_tail_ms = 1.88,
                    .step_ms = PERIOD, .multiplier = 4, .timing = Timing::MEASURED, .natural_base_at = 18.016};
  const PresentationWork base{.record_ms = .12, .gpu_copy_ms = .33, .submit_ms = .16,
                              .display_ms = OLD_B_SCAN - OLD_B_CALL - .16};
  const PresentationWork image{.record_ms = .12, .gpu_copy_ms = .33, .submit_ms = .16, .display_ms = .9};
  const SubmitBudget budget{.next_at = I1_CALL + 2. * PERIOD, .interval_ms = PERIOD};
  const auto ready_at = budget.next_at - image.record_ms;
  const auto i3 = image.Project(ready_at, budget.next_at);
  const auto after_i3 = budget.After(i3.submit_at);
  const auto with_i3 = base.Project(i3.accepted_at, after_i3.next_at);
  const auto without_i3 = base.Project(I2_RETURN, budget.next_at);
  constexpr double full_scan = 1000. / 120.;
  const PresentationWork scan_work{.submit_ms = .1, .display_ms = .3};
  CappedOutput full_frame{.following_base = scan_work, .first_scan_at = full_scan};
  Check(full_frame.BaseDisplayAt(scan_work, 1., 1.) == full_scan
            && full_frame.BaseDisplayAt(scan_work, 1., 7.) == full_scan
            && std::abs(full_frame.BaseDisplayAt(scan_work, 1., 9.) - 9.4) < 1.e-9,
        "VFG a ready B and its capped counterfactual share the physical full-frame floor; only a later scan is cap wait");
  full_frame.base_call_to_scan_ms = 2.;
  Check(full_frame.BaseDisplayAt(scan_work, 1., 1.) == full_scan
            && std::abs(full_frame.BaseDisplayAt(scan_work, 1., 6.621) - 8.621) < 1.e-9,
        "VFG a measured B call-to-scan tail can carry the capped projection beyond its next full scan");
  full_frame.base_call_to_scan_ms = 0.;
  full_frame.first_scan_at.reset();
  Check(std::abs(full_frame.BaseDisplayAt(scan_work, 1., 1.) - 1.4) < 1.e-9,
        "VFG Sync0 without a distinct whole-scan floor retains the natural B projection");
  Check(I2_RETURN + 2. * PERIOD + OLD_B_SCAN - OLD_B_CALL > B_DEADLINE
            && with_i3.display_at < B_DEADLINE && i3.submit_at == budget.next_at,
        "VFG 104 cap can fit I3 and B within the original deadline on a common submit clock");
  Check(std::abs(with_i3.display_at - without_i3.display_at - PERIOD) < 1.e-9
            && std::abs(with_i3.display_at - OLD_B_SCAN - 8.481953846) < 1.e-7,
        "VFG 104 cap regression charges the extra B age of one occupied submit opportunity");

  Opportunity opportunity{.display_at = without_i3.display_at + 1., .writable_at = ready_at};
  Phase phase{.index = 3, .state = PhaseState::READABLE, .readable_at = I3_READY, .tail_ms = 1.51};
  Observation observed{.source = group.source, .now = ready_at, .opportunities = {&opportunity, 1},
                       .phases = {&phase, 1}, .last_phase = 2, .base_ready = true,
                       .capped_output = CappedOutput{budget, image, base}};
  const auto selected = Choose(group, observed);
  Check(selected.action == Action::IMAGE && selected.phase == 3 && selected.display_at == i3.display_at,
        "VFG readied I3 may be prepared before its cap slot with B still reserved");
  phase.copy_enqueued = phase.copy_retired = true;
  observed.now = budget.next_at;
  Check(Choose(group, observed).action == Action::IMAGE, "VFG does not reapply the copy lead to an already staged I3");
  const auto successor_without_i3 = base.Project(without_i3.accepted_at, budget.After(without_i3.submit_at).next_at);
  const auto successor_with_i3 = base.Project(with_i3.accepted_at, after_i3.After(with_i3.submit_at).next_at);
  Check(with_i3.display_at == successor_without_i3.display_at
            && std::abs(successor_with_i3.display_at - 60.355538462) < 1.e-7,
        "VFG 1834 I3 and B appear to fit if the third capped call is omitted");
  observed.successor_base_at = successor_without_i3.display_at;
  Check(Choose(group, observed).action == Action::BASE,
        "VFG declines I3 rather than pushing the ready successor's 50.74 ms slot to 60.36 ms");
  observed.successor_base_at = 60.5;
  Check(Choose(group, observed).action == Action::IMAGE,
        "VFG keeps I3 when a ready successor has natural slack through its actual third slot");
  observed.successor_base_at = 60.3;
  Check(Choose(group, observed).action == Action::BASE,
        "VFG declines I3 when the third scan exceeds even a later successor deadline");
  auto slower_scan = group;
  slower_scan.base_at = 54.;
  observed.successor_base_at = 61.;
  observed.scan_mode = ScanMode::FULL_FRAME;
  observed.minimum_full_scan_interval_ms = 12.;
  Check(Choose(slower_scan, observed).action == Action::BASE,
        "VFG requires three distinct whole-frame scans even when all three capped calls fit");
  observed.scan_mode = ScanMode::UNCONFIRMED;
  observed.minimum_full_scan_interval_ms.reset();
  observed.successor_base_at.reset();
  observed.capped_output->budget.next_at += .5;
  Check(Choose(group, observed).action == Action::BASE, "VFG falls back to B when cap pressure really displaces I3");
  observed.capped_output->budget = after_i3;
  observed.now = i3.accepted_at;
  observed.last_phase = 3;
  opportunity = {.display_at = with_i3.display_at + 1., .writable_at = observed.now};
  Check(Choose(group, observed).action == Action::BASE,
        "VFG prepares B for its next capped call after I3 without a second deadline wait");
  observed.last_phase = 2;
  phase.state = PhaseState::UNAVAILABLE;
  Check(Choose(group, observed).action == Action::BASE, "VFG does not spend the B slot on an unavailable I3");

  SubmitBudget clock{0., PERIOD};
  for (size_t i = 0; i < 1040; ++i) {
    clock = clock.After(clock.next_at + (i % 2 == 0 ? .6 : 0.));
  }
  Check(std::abs(clock.next_at - 10000.) < 1.e-7, "VFG 104 strict budget retains its original late-wake correction");
  const auto missed_slot = clock.next_at + PERIOD;
  Check(clock.After(missed_slot).next_at == missed_slot + PERIOD, "VFG misses one full slot without banking a second call");
  const auto after_idle = clock.next_at + 50. * PERIOD;
  clock = clock.After(after_idle);
  Check(clock.next_at == after_idle + PERIOD, "VFG 104 budget accrues no slots while idle");
  Check(clock.Earliest(3) == after_idle + PERIOD, "VFG the strict route cannot spend a source group allowance");
  clock.mode = SubmitBudget::Mode::SOURCE_GROUP;
  for (uint32_t phase = 1; phase < 4; ++phase) {
    Check(clock.Earliest(3) <= after_idle + 1.e-9, "VFG paid 4x source can deliver one ready group");
    clock = clock.After(after_idle);
  }
  Check(std::abs(clock.Earliest(3) - after_idle - PERIOD) < 1.e-9,
        "VFG a second source group cannot spend the first group's allowance");
  clock.mode = SubmitBudget::Mode::PER_FRAME;
  Check(clock.Earliest(3) == clock.next_at, "VFG B-only inherits the outstanding group debt without borrowing");

  // Uncapped Nexus native entry medians from the game's 26 FPS reference.
  constexpr std::array GROUP_PICTURES{21.36, 31.05, 42.10, 50.89};
  clock = {GROUP_PICTURES.front(), PERIOD, SubmitBudget::Mode::SOURCE_GROUP};
  for (size_t group_index = 0; group_index < 12; ++group_index) {
    const auto source = group_index * GROUP_PICTURES.size() * PERIOD;
    for (const auto picture : GROUP_PICTURES) {
      const auto sent = source + picture;
      Check(sent >= clock.Earliest(3), "VFG source-paced output keeps the game-cap reference's unclamped phase slots");
      clock = clock.After(sent);
    }
  }
}

inline void CheckBudgetTransitions() {
  using namespace playout;
  constexpr double PERIOD = 1000. / 104.;
  SourceBudgetLease lease;
  lease.Publish(11);
  const auto queued = lease.Current();
  Check(lease.Active(queued), "VFG consumer can see a queued source budget while the producer sleeps");
  Check(lease.Revoke(11) && !lease.Active(queued), "VFG early source return revokes the pending grant");
  lease.Publish(12);
  Check(!lease.Revoke(11) && lease.Active(12), "a late VFG revocation cannot affect a reused intake slot");
  lease.Publish(0);
  Check(!lease.Active(12), "VFG generation invalidation clears the current grant");

  SubmitBudget budget{0., PERIOD, SubmitBudget::Mode::SOURCE_GROUP};
  for (const double submitted_at : {0., 1., 2., 3.}) {
    Check(budget.Earliest(3) <= submitted_at, "VFG one paid 4x group may complete during a short burst");
    budget = budget.After(submitted_at);
  }
  budget.mode = SubmitBudget::Mode::PER_FRAME;
  const pacing::FixedOpportunityClock grid(0, 0., 120, 1, 104);
  const auto fixed_floor = budget.FixedCarryFloor(7., 3.);
  const auto without_carry = grid.FirstAllowedAtOrAfter(7.);
  const auto with_carry = grid.FirstAllowedAtOrAfter(fixed_floor);
  Check(fixed_floor == budget.next_at && without_carry && with_carry && *with_carry > *without_carry
            && grid.Allowed(*with_carry) && grid.TimeOf(*with_carry) >= fixed_floor,
        "VFG carries accepted debt into the existing fractional fixed grid");
  Check(SubmitBudget{3. + PERIOD, PERIOD}.FixedCarryFloor(7., 3.) == 7.,
        "VFG fixed transition after an ordinary call incurs no additional floor");
  Check(budget.FixedCarryFloor(50., 3.) == 50., "VFG expired debt adds no fixed slot restriction");

  // The B after withdrawal has no source grant. It uses the owed slot and
  // keeps its identity if the physical call at that slot comes back busy.
  Check(budget.Earliest(0) == budget.next_at && budget.Earliest(0) > 7.,
        "VFG a cancelled group's B uses its outstanding physical deadline");
  const auto after_base = budget.After(budget.Earliest(0));
  Check(after_base.next_at == budget.next_at + PERIOD && after_base.mode == SubmitBudget::Mode::PER_FRAME,
        "VFG a successful retry spends only one outstanding physical slot");
  Check(after_base.FixedCarryFloor(9., budget.Earliest(0)) == 9.
            && budget.FixedCarryFloor(9., 3.) == budget.next_at,
        "VFG a successful B settles carried source-group debt");
}

inline void CheckRollingPhysicalLimit() {
  namespace vfg = renodx::addons::dlss5::temporal_backend::standalone_vfg;
  using namespace std::chrono_literals;
  const auto start = vfg::Clock::time_point{} + 10s;
  vfg::PhysicalPresentHistory history;
  vfg::PhysicalPresentHistory receipts;
  receipts.Record(start, 40, 0, 1ms);
  receipts.Record(start + 9ms, 41, 1, 2ms);
  const auto* matched = receipts.Match(40, start + 3ms, start + 10ms);
  Check(matched && matched->phase == 0 && matched->matched && matched->display == start + 3ms
            && !receipts.Match(40, start + 4ms, start + 10ms)
            && !receipts.Match(41, start + 8ms, start + 10ms)
            && receipts.Earliest(2) == start + 1s
            && receipts.DisplayCallFloor(2, 500us) == start + 1s + 2500us,
        "VFG a delayed matching ordinal refines that output's one-second display floor, not the newest phase or its call time");
  auto brackets = receipts;
  brackets.ObserveDisplayed(40, start + 10500us);
  Check(!brackets.LatestExactReport(40) && !brackets.LatestExactReport(41),
        "VFG an earlier ordinal report cannot shift the latest picture's slot");
  const auto* exact_report = brackets.ObserveDisplayed(41, start + 11ms);
  Check(brackets.LatestExactReport(41) == start + 11ms && !brackets.LatestExactReport(40),
        "VFG only an exact current ordinal supplies its report bound");
  Check(exact_report && exact_report->ordinal == 41 && exact_report->preceding_report == start + 10500us
            && exact_report->reported_by == start + 11ms && !brackets.ObserveDisplayed(41, start + 12ms),
        "VFG distinguishes a bracket on the OS ordinal report from the scan clock or a skipped ordinal");
  brackets.SetDisplayEpoch(9);
  Check(!brackets.LatestExactReport(41), "VFG an ordinal report is not reused across clock generations");

  {
    vfg::PhysicalPresentHistory samples;
    constexpr uint64_t external = (3ull << 32) | 116;
    // Stray #1997: exact receipt looked like a 21.86-ms tail although the
    // complete source was still in flight. It still owns a physical call.
    samples.Record(start + 306us, 6031, 0, {}, 0, start + 497us, external, false, true);
    samples.Record(start + 32ms, 6032, 0, {}, 0, start + 34ms, external);
    const auto* waiting = samples.Match(6031, start + 22354us, start + 34ms);
    const auto* ready = samples.Match(6032, start + 34596us, start + 35ms);
    Check(waiting && ready && waiting->InDriverClock(external) && !waiting->OrdinaryDriverTail()
              && ready->OrdinaryDriverTail() == 596us && samples.Earliest(2) == start + 1s + 306us,
          "VFG external post-return timing excludes a source-pending B without skipping its physical budget");
  }
  receipts.ObserveDisplayed(41, start + 11ms);
  Check(receipts.DisplayCallFloor(2, 500us) == start + 1s + 11ms,
        "VFG an earlier refresh timestamp cannot retire the rolling display quota before DXGI actually reported that ordinal");
  receipts.SetDisplayEpoch(9);
  receipts.ObserveDisplayed(41, start + 15ms);
  Check(!receipts.Match(41, start + 10ms, start + 15ms) && receipts.DisplayCallFloor(2, 4ms) == start + 1s
            && receipts.Earliest(2) == start + 1s,
        "VFG a mode change preserves the physical calls without training the new phase clock from previous output receipts");
  // Three B/I calls from a paid source expire individually. The source grant
  // can still shape the group, but it cannot create more calls in this window.
  history.Record(start);
  history.Record(start + 1ms);
  history.Record(start + 9ms);
  Check(history.Earliest(3) == start + 1s && history.Earliest(0) == vfg::Clock::time_point{},
        "VFG accepts an elapsed rolling quota and honors explicit unlimited");
  Check(history.Earliest(2) == start + 1s + 1ms && history.Earliest(4) == vfg::Clock::time_point{},
        "VFG reads the allowance from the requested number of successful calls");
  Check(history.Earliest(3, start + 1s) == start + 1s + 1ms
            && history.Earliest(1, start + 1s) == start + 2s,
        "VFG projects the following B after an additional I without consuming that I");
  Check(history.Earliest(3) == start + 1s, "VFG a busy or predicted Present consumes no allowance");
  Check(history.DisplayCallFloor(3, {}, start + 1s, start + 1010ms) == start + 1009ms
            && history.DisplayCallFloor(1, 2ms, start + 1s, start + 1010ms) == start + 2008ms,
        "VFG a ready successor looks up the third shared call; small caps include the proposed new displays");
  history.Record(start + 5s);
  Check(history.Earliest(1) == start + 6s && history.Earliest(2) == vfg::Clock::time_point{},
        "VFG a late wake expires old calls and records just the current success");
  history.Reset();
  Check(history.Earliest(1) == vfg::Clock::time_point{}, "VFG a new physical owner starts without old output history");

  constexpr uint32_t VRR_CAP = 116;
  for (uint32_t i = 0; i < VRR_CAP; ++i) {
    history.Record(start + i * 8600us);
  }
  const playout::SubmitBudget paid{vfg::Milliseconds(start + 998ms), 1000. / VRR_CAP,
                                    playout::SubmitBudget::Mode::SOURCE_GROUP};
  Check(vfg::TimeAt(paid.Earliest(2)) < start + 998ms && history.Earliest(VRR_CAP) == start + 1s,
        "VFG a paid 3x source cannot spend a 117th physical call inside the first second");

  // A 3x source with a VRR ceiling: I1 was submitted at 0 and displayed at
  // 2.9993 ms. I2's 7.5927 ms call and .3058 ms tail gave a 4.8992 ms gap.
  const auto interval = 1000. / VRR_CAP;
  const playout::Group reserved{.base_at = 37., .multiplier = 3};
  const auto first_call = reserved.PaidCallAt(1, interval, 1.3);
  const auto second_call = reserved.PaidCallAt(2, interval, .4);
  const auto base_call = reserved.PaidCallAt(0, interval, 1.7);
  Check(std::abs((second_call + .4) - (first_call + 1.3) - interval) < 1.e-9
            && std::abs((base_call + 1.7) - (second_call + .4) - interval) < 1.e-9
            && std::abs(reserved.PaidCallAt(2, interval, .4, 35.) - second_call + 2.) < 1.e-9,
        "VFG one paid 3x source reserves I1/I2/B with separate display tails and the actual successor bound");
  Check(std::abs(reserved.PaidCallAt(1, interval, 1., {}, 22.) - 26.) < 1.e-9
            && std::abs(reserved.PaidCallAt(2, interval, .5, {}, 28., 1) - 32.) < 1.e-9
            && reserved.PaidCallAt(0, interval, 1.7, {}, 28., 1) == base_call,
        "VFG a late previous B or I redistributes only the remaining I slots, never the current B deadline");
  auto paid_group = reserved;
  paid_group.base_tail_ms = 9.2;
  playout::Phase ready_i2{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 28.,
                          .copy_enqueued = true, .copy_retired = true, .call_to_scan_ms = .3};
  const playout::Opportunity now_writable{.display_at = 37., .writable_at = 28.};
  playout::Observation paying{.source = paid_group.source, .now = 28., .opportunities = {&now_writable, 1},
      .phases = {&ready_i2, 1}, .last_phase = 1, .base_ready = true,
      .paid_output = playout::PaidGroupOutput{.period_ms = interval, .full_scan_ms = 1000. / 120.,
          .base_call_tail_ms = 1.7, .image = {.submit_ms = .1}, .base = {.record_ms = .2, .gpu_copy_ms = .5, .submit_ms = .1}}};
  const auto room = playout::Choose(paid_group, paying);
  Check(room.action == playout::Action::IMAGE && room.phase == 2 && room.display_at
            && std::abs(*room.display_at - (37. - interval)) < 1.e-9,
        "VFG admits staged I2 against the paid group and current B work after the original 9.2 ms forecast expired");
  paying.paid_output->preceding_display = 13.;
  paying.paid_output->preceding_queued = true;
  paying.last_phase_accepted_at = 27.9;
  Check(playout::Choose(paid_group, paying).call_at == room.call_at,
        "VFG an estimated queued predecessor cannot move a paid I earlier than its own source time");
  paying.paid_output->preceding_display.reset();
  paying.paid_output->preceding_queued = false;
  ready_i2.paid_call_floor = 31.;
  Check(playout::Choose(paid_group, paying).action == playout::Action::BASE,
        "VFG an unavailable rolling display slot cannot consume the buffer or delay the reserved B");
  ready_i2.paid_call_floor = 0.;
  paid_group.base_at = 45.;
  paying.successor_base_at = 37.;
  Check(playout::Choose(paid_group, paying).action == playout::Action::BASE,
        "VFG the present B cannot consume the ready successor's 37 ms slot to save I2");
  paying.successor_base_at = 55.;
  Check(playout::Choose(paid_group, paying).action == playout::Action::IMAGE,
        "VFG a ready successor with a later free slot does not discard the current I2");
  {
    // Same-source prefixes observed after editing a cadence preference into a hard floor.
    constexpr double printed_source_lease = 49.3464;
    const playout::Group delayed{.base_at = 38.424, .multiplier = 3};
    playout::Phase picture{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 17.5852,
                            .call_to_scan_ms = .519};
    playout::Opportunity opportunity{.display_at = 38.424, .writable_at = 18.};
    playout::Observation known{.source = delayed.source, .now = 18., .opportunities = {&opportunity, 1},
        .phases = {&picture, 1}, .base_ready = true,
        .paid_output = playout::PaidGroupOutput{.period_ms = interval, .base_call_tail_ms = .8,
            .source_next = printed_source_lease,
            .image = {.record_ms = .25, .gpu_copy_ms = .4, .submit_ms = .15},
            .base = {.record_ms = .25, .gpu_copy_ms = .4, .submit_ms = .15},
            .preceding_display = 13.2231,
            .base_only = {.record_ms = .25, .gpu_copy_ms = .4, .submit_ms = .15}}};
    const auto earlier = playout::Choose(delayed, known);
    Check(earlier.action == playout::Action::IMAGE && earlier.phase == 1 && earlier.call_at && *earlier.call_at < 23.
              && earlier.retained_paid_base_at == delayed.base_at,
          "VFG spends an open paid VRR slot to split a long gap instead of enforcing a stale source meter");
    known.paid_output->retained_base_at = earlier.retained_paid_base_at;
    known.now = *earlier.call_at;
    picture.copy_enqueued = picture.copy_retired = true;
    Check(playout::Choose(delayed, known).action == playout::Action::IMAGE,
          "VFG retains the same B bound when re-evaluating a staged phase at its physical call");
    known.paid_output->successor_without_extra = 48.;
    known.paid_output->after_two_call_floor = 50.;
    known.paid_output->rolling_limit = VRR_CAP;
    Check(playout::Choose(delayed, known).action == playout::Action::BASE,
          "VFG does not borrow the B-after-B rolling allowance from an available successor");
    known.paid_output->retained_base_at.reset();
    known.paid_output->successor_without_extra.reset();
    known.paid_output->following_base_call_floor = 39.4394;
    Check(playout::Choose(delayed, known).action == playout::Action::BASE,
          "VFG a real following-base call floor cannot be waived with a source preference");
    known.paid_output->following_base_call_floor = 0.;
    known.paid_output->preceding_display.reset();
    known.phases = {};
    const auto hot_b = playout::Choose(delayed, known);
    Check(hot_b.action == playout::Action::BASE && hot_b.call_at && *hot_b.call_at < 38.
              && hot_b.retained_paid_base_at == delayed.base_at,
          "VFG the outgoing source prediction cannot keep a real B past its deadline on a cold display clock");
  }
  {
    // Stray 3x -> 4x, the first generated image was accepted but the
    // next evaluation had never reached publication in this model generation.
    const playout::Group hot{.base_at = 46.054, .multiplier = 4};
    playout::Phase next{.index = 2, .state = playout::PhaseState::IN_FLIGHT, .call_to_scan_ms = 1.53,
                        .evaluation_started = true};
    const playout::Opportunity slot{.display_at = 46.054, .writable_at = 17.43};
    playout::Observation input{.source = hot.source, .now = 17.43, .opportunities = {&slot, 1},
        .phases = {&next, 1}, .last_phase = 1, .base_ready = true,
        .paid_output = playout::PaidGroupOutput{.period_ms = interval, .base_call_tail_ms = .35,
            .source_next = 25.8, .image = {.record_ms = .15, .gpu_copy_ms = 1., .submit_ms = .12},
            .base = {.record_ms = .18, .gpu_copy_ms = .9, .submit_ms = .12},
            .preceding_display = 19.272, .base_only = {.record_ms = .18, .gpu_copy_ms = .9, .submit_ms = .12}}};
    const auto cold = playout::Choose(hot, input);
    Check(cold.action == playout::Action::WAIT && cold.wake_at && *cold.wake_at > input.now
              && *cold.wake_at < hot.base_at,
          "VFG preserves a still-open paid opportunity for the next running phase without a publication sample");
    next.evaluation_started = false;
    Check(playout::Choose(hot, input).action == playout::Action::BASE,
          "VFG does not hold the paid base for a cold phase whose evaluation has not begun");
    next.evaluation_started = true;
    auto no_slot = input;
    no_slot.paid_output->following_base_call_floor = hot.base_at;
    Check(playout::Choose(hot, no_slot).action == playout::Action::BASE,
          "VFG a cold phase cannot spend the physical allowance needed by its base");
    no_slot = input;
    no_slot.successor_base_at = 24.;
    Check(playout::Choose(hot, no_slot).action == playout::Action::BASE,
          "VFG keeps the already available successor's time when the cold phase cannot fit");
    input.now = *cold.wake_at;
    Check(playout::Choose(hot, input).action == playout::Action::BASE,
          "VFG does not continue to wait once the cold phase misses its recording opportunity");
    input.now = 19.8;
    next.state = playout::PhaseState::READABLE;
    next.readable_at = input.now;
    const auto ready = playout::Choose(hot, input);
    Check(ready.action == playout::Action::IMAGE && ready.phase == 2 && ready.call_at && *ready.call_at < hot.base_at,
          "VFG a publication before the cold opportunity uses the same paid base reservation");
  }
  {
    // Same-ready synchronized Stray #1303. The copy has completed when its
    // original timer wakes, but the remaining two physical scans no longer fit.
    constexpr double full_scan = 1000. / 120.;
    constexpr double wake_delay = .104;
    const playout::Group synced{.base_at = 47.412, .multiplier = 4};
    playout::Phase image{.index = 3, .state = playout::PhaseState::READABLE, .readable_at = 23.2552,
                         .call_to_scan_ms = 6.908342};
    const playout::Opportunity slot{.display_at = 33.008, .writable_at = 24.832};
    playout::Observation input{.source = synced.source, .now = 24.832, .opportunities = {&slot, 1},
        .phases = {&image, 1}, .last_phase = 2, .base_ready = true,
        .paid_output = playout::PaidGroupOutput{.period_ms = interval, .full_scan_ms = full_scan,
            .first_scan = slot.display_at, .base_call_tail_ms = .36, .source_next = 40.,
            .image = {.record_ms = .135, .gpu_copy_ms = 3.782, .submit_ms = .177},
            .base = {.record_ms = .135, .gpu_copy_ms = 3.782, .submit_ms = .177},
            .preceding_display = 30.617, .preceding_queued = true}};
    const auto before = playout::Choose(synced, input);
    Check(before.action == playout::Action::IMAGE && before.call_at && *before.call_at > 32.1,
          "VFG synchronized real-case equivalent chooses the late nominal I3 before sleeping");
    auto recheck = input;
    image.copy_enqueued = image.copy_retired = true;
    recheck.now = *before.call_at + wake_delay;
    Check(playout::Choose(synced, recheck).action == playout::Action::BASE,
          "VFG the original wake exhausts the two remaining physical scan intervals");
    image.copy_enqueued = image.copy_retired = false;
    input.paid_output->wake_tail_ms = .12;
    const auto early = playout::Choose(synced, input);
    Check(early.action == playout::Action::IMAGE && early.call_at && *early.call_at < *before.call_at
              && *early.display_at >= 30.617 + full_scan,
          "VFG makes room for the measured wake without moving the predecessor's earliest full scan");
    image.copy_enqueued = image.copy_retired = true;
    recheck = input;
    recheck.now = *early.call_at + wake_delay;
    Check(playout::Choose(synced, recheck).phase == 3,
          "VFG a synchronized, already ready terminal I still fits with the same B at its real wake");
    auto finish = recheck;
    finish.last_phase = 3;
    finish.phases = {};
    Check(playout::Choose(synced, finish).display_at == synced.base_at,
          "VFG the earlier wake keeps the original B time");
    input.paid_output->following_base_call_floor = 47.412;
    Check(playout::Choose(synced, input).action == playout::Action::BASE,
          "VFG waking earlier cannot borrow a missing physical B allowance");
    input.paid_output->following_base_call_floor = 0.;
    input.paid_output->preceding_display = 38.1295;
    Check(playout::Choose(synced, input).action == playout::Action::BASE,
          "VFG a genuinely late I2 cannot buy two more synchronized scans");
    input.paid_output->preceding_display = 30.617;
    input.paid_output->full_scan_ms = 0.;
    const auto tearing = playout::Choose(synced, input);
    input.paid_output->wake_tail_ms = 0.;
    Check(tearing.call_at == playout::Choose(synced, input).call_at,
          "VFG synchronized wake compensation does not change the Sync0 route");
  }
  {
    // Stray #1273: I3 was already prepared. Waiting to D - cap_period
    // behind the accepted I2 spent the room the two physical scans could use.
    constexpr double full_scan = 1000. / 120.;
    constexpr double wake_delay = .329;
    const playout::Group synced{.base_at = 48.126, .multiplier = 4};
    playout::Phase image{.index = 3, .state = playout::PhaseState::READABLE, .readable_at = 22.243,
                         .call_to_scan_ms = 5.297212};
    const playout::Opportunity slot{.display_at = 31.381, .writable_at = 23.261};
    playout::Observation input{.source = synced.source, .now = 23.261, .opportunities = {&slot, 1},
        .phases = {&image, 1}, .last_phase = 2, .base_ready = true,
        .paid_output = playout::PaidGroupOutput{.period_ms = interval, .full_scan_ms = full_scan,
            .first_scan = slot.display_at, .base_call_tail_ms = 2., .source_next = 57.53,
            .image = {.record_ms = .134, .gpu_copy_ms = 4.72, .submit_ms = .183},
            .base = {.record_ms = .134, .gpu_copy_ms = 4.72, .submit_ms = .183},
            .preceding_display = 29.257636, .preceding_queued = true, .wake_tail_ms = .1},
        .last_phase_accepted_at = 23.2565};
    const auto selected = playout::Choose(synced, input);
    Check(selected.action == playout::Action::IMAGE && selected.phase == 3
              && selected.call_at && *selected.call_at < 34.
              && selected.display_at && *selected.display_at >= 29.257636 + full_scan,
          "VFG a timed same-pair I2 leaves room for I3 and B without a late nominal cap slot");
    image.copy_enqueued = image.copy_retired = true;
    input.now = *selected.call_at + wake_delay;
    Check(playout::Choose(synced, input).phase == 3,
          "VFG a real same-prefix wake and retired I3 still fit with the frozen B");
    input.paid_output->preceding_queued = false;
    Check(playout::Choose(synced, input).phase == 3,
          "VFG the same wake keeps I3 available after its predecessor reports");
    input.paid_output->preceding_queued = true;
    input.paid_output->following_base_call_floor = 48.126;
    Check(playout::Choose(synced, input).action == playout::Action::BASE,
          "VFG a queued I2 cannot waive the shared counting limit for B");
    input.paid_output->following_base_call_floor = 0.;
    input.paid_output->preceding_display = 36.;
    Check(playout::Choose(synced, input).action == playout::Action::BASE,
          "VFG reaching I3 cannot advance a truly unavailable full scan");
  }
  {
    // Stray #1139: by the first same-ordinal report, its final I was
    // already displayed earlier than estimated and B's copy had retired.
    constexpr double original_due = 50.056;
    const playout::Group synced{.base_at = original_due, .step_ms = interval, .multiplier = 4,
        .natural_base_at = 20.};
    const playout::Opportunity slot{.display_at = 41.16, .writable_at = 37.232};
    playout::Observation input{.source = synced.source, .now = 37.232, .opportunities = {&slot, 1},
        .last_phase = 3, .base_ready = true,
        .paid_output = playout::PaidGroupOutput{.period_ms = interval, .full_scan_ms = 1000. / 120.,
            .first_scan = slot.display_at, .base_call_tail_ms = 1.9, .source_next = 63.,
            .preceding_display = 37.232, .base_only = {.submit_ms = .167}, .preceding_reported = true},
        .last_phase_accepted_at = 32.993};
    const auto base = playout::Choose(synced, input);
    Check(base.action == playout::Action::BASE && base.display_at && base.call_at
              && std::abs(*base.display_at - (37.232 + interval)) < 1.e-6 && *base.call_at < 45.,
          "VFG a reported terminal I frees the next natural B slot inside the same deadline");
    input.paid_output->base_call_floor = 49.;
    Check(playout::Choose(synced, input).display_at == original_due,
          "VFG choosing an earlier B slot does not spend unavailable rolling allowance");
    input.paid_output->base_call_floor = 0.;
    input.paid_output->preceding_reported = false;
    Check(playout::Choose(synced, input).display_at == original_due,
          "VFG an estimate of the final image is not a report for advancing B");
    input.paid_output->preceding_reported = true;
    input.paid_output->full_scan_ms = 0.;
    Check(playout::Choose(synced, input).display_at == original_due,
          "VFG synchronized base feedback does not move the Sync0 target");
  }
  {
    const playout::Group tight{.base_at = 37.332, .multiplier = 3};
    const playout::Phase picture{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 20.3454,
                                  .call_to_scan_ms = 1.432};
    const playout::Opportunity opportunity{.display_at = 29.452, .writable_at = 22.187};
    playout::Observation known{.source = tight.source, .now = 22.187, .opportunities = {&opportunity, 1},
        .phases = {&picture, 1}, .last_phase = 1, .base_ready = true,
        .paid_output = playout::PaidGroupOutput{.period_ms = interval, .base_call_tail_ms = .216,
            .source_next = 29.236 + 2.*interval, .image = {.record_ms = .25, .submit_ms = .12},
            .base = {.record_ms = .2, .submit_ms = .12}, .preceding_display = 22.187,
            .base_only = {.record_ms = .2, .submit_ms = .12}}};
    Check(playout::Choose(tight, known).action == playout::Action::BASE,
          "VFG two approximately 3.63 ms gaps do not justify displacing the shared allowance");
  }
  {
    playout::Group phased{.base_at = 3. * interval, .multiplier = 3};
    std::array pictures{
        playout::Phase{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 8., .call_to_scan_ms = .2},
        playout::Phase{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 8., .call_to_scan_ms = 5.}};
    const playout::Opportunity slot{.display_at = phased.base_at, .writable_at = 8.};
    playout::Observation known{.source = phased.source, .now = 8., .opportunities = {&slot, 1},
        .phases = pictures, .base_ready = true,
        .paid_output = playout::PaidGroupOutput{.period_ms = interval, .base_call_tail_ms = .2, .source_next = 45.,
            .image = {.record_ms = .1, .submit_ms = .1}, .base = {.record_ms = .1, .submit_ms = .1},
            .preceding_display = 0., .base_only = {.record_ms = .1, .submit_ms = .1}}};
    const auto first = playout::Choose(phased, known);
    Check(first.action == playout::Action::IMAGE && first.phase == 1 && first.display_at
              && std::abs(*first.display_at - interval) < 1.e-9,
          "VFG does not exchange a feasible I1 for a later I2 just because one picture splits the initial gap better");
    known.now = *first.call_at + .1;
    known.last_phase = 1;
    known.paid_output->preceding_display = first.display_at;
    known.paid_output->retained_base_at = first.retained_paid_base_at;
    const auto second = playout::Choose(phased, known);
    Check(second.action == playout::Action::IMAGE && second.phase == 2 && second.display_at
              && std::abs(*second.display_at - 2. * interval) < 1.e-9,
          "VFG after I1 acceptance rechecks and retains I2 with the same frozen B");
    known.last_phase = 2;
    Check(playout::Choose(phased, known).display_at == phased.base_at,
          "VFG the same B reservation survives both images");

    known.now = 18.;
    known.paid_output->retained_base_at.reset();
    phased.natural_base_at = 16.;
    const auto complete_group = playout::Choose(phased, known);
    Check(complete_group.action == playout::Action::BASE && complete_group.display_at == phased.base_at
              && !complete_group.retained_paid_base_at,
          "VFG a completed group does not advance B to its earliest natural time and open an across-source gap");
    phased.natural_base_at.reset();
    known.now = 8.;
    known.last_phase = 0;
    known.paid_output->preceding_display = 0.;
    known.paid_output->retained_base_at.reset();
    known.paid_output->full_scan_ms = 1000. / 120.;
    pictures[1].call_to_scan_ms = 9.02;
    const auto earlier_open = playout::Choose(phased, known);
    Check(earlier_open.action == playout::Action::IMAGE && earlier_open.phase == 1 && earlier_open.call_at
              && std::abs(*earlier_open.call_at - 8.1) < 1.e-9,
          "VFG the first image takes the earlier legal slot when its nominal time crowds a known ready next image");
    known.now = *earlier_open.call_at + .1;
    known.last_phase = 1;
    known.paid_output->preceding_display = earlier_open.display_at;
    known.paid_output->retained_base_at = earlier_open.retained_paid_base_at;
    Check(playout::Choose(phased, known).phase == 2,
          "VFG the previously protected next image still reaches the same deadline with its own display tail");

    phased.base_at = 140.;
    const playout::Opportunity later{.display_at = 140., .writable_at = 119.9};
    known.now = 119.9;
    known.opportunities = {&later, 1};
    pictures[0].readable_at = 119.9;
    known.phases = {pictures.data(), 1};
    known.last_phase = 0;
    known.paid_output->preceding_display = 100.;
    known.paid_output->preceding_queued = true;
    known.paid_output->full_scan_ms = 0.;
    known.paid_output->retained_base_at.reset();
    known.paid_output->source_next = 170.;
    const auto before_confirm = playout::Choose(phased, known);
    Check(before_confirm.action == playout::Action::IMAGE && before_confirm.call_at
              && *before_confirm.call_at >= phased.PaidCallAt(1, interval, .2),
          "VFG an earlier candidate does not use an unconfirmed predecessor as permission to advance");
  }
  paying.successor_base_at.reset();
  paying.paid_output.reset();
  paying.base_retry = true;
  paid_group.base_at = 36.;
  paid_group.base_tail_ms = 1.7;
  paying.previous_base_output_at = 0.;
  ready_i2.tail_ms = .3;
  ready_i2.paid_call_floor = paying.now;
  Check(playout::Choose(paid_group, paying).action == playout::Action::IMAGE,
        "VFG a busy B can yield the current backbuffer when the same ready I is allowed now");
  ready_i2.paid_call_floor = paying.now + 1.;
  Check(playout::Choose(paid_group, paying).action != playout::Action::IMAGE,
        "VFG a busy B cannot give its backbuffer to an I that is only allowed a future physical call");
  playout::Group open_group{.base_at = 20., .base_tail_ms = .5, .step_ms = 10., .multiplier = 2,
                            .timing = playout::Timing::MEASURED, .first_image_at = 10.};
  const playout::Phase early{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 5.,
                             .tail_ms = 2., .submit_tail_ms = .4, .call_to_scan_ms = 1.5};
  const playout::Opportunity open_slot{.display_at = 20., .writable_at = 5.};
  playout::Observation open_time{.source = open_group.source, .now = 5., .opportunities = {&open_slot, 1},
                                 .phases = {&early, 1}, .base_ready = true};
  Check(playout::Choose(open_group, open_time).action == playout::Action::WAIT,
        "VFG legacy non-preparing path waits for the start of the I work");
  open_time.prepare_continuous = true;
  const auto staged = playout::Choose(open_group, open_time);
  Check(staged.action == playout::Action::IMAGE && staged.call_at == 8.5 && staged.display_at == 10.,
        "VFG uncapped output prepares a truly readable I now, calls for scan at 10 ms, and preserves the 20 ms B");
  open_group.base_at = 7.;
  Check(playout::Choose(open_group, open_time).action == playout::Action::BASE,
        "VFG early copy does not claim the buffer when the physical I would displace B");
  open_group.base_at = 20.;
  open_group.base_tail_ms = 1.7;
  open_group.first_image_at = 19.1;
  playout::Phase near_b{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 16., .tail_ms = 1.85,
                        .submit_tail_ms = .63, .call_to_scan_ms = .39, .physical_submit_ms = .13};
  open_time.phases = {&near_b, 1};
  open_time.now = 16.;
  open_time.base_retry_tail_ms = 1.7;
  const auto before_b = playout::Choose(open_group, open_time);
  Check(before_b.action == playout::Action::IMAGE && before_b.call_at && *before_b.call_at + .13 <= 18.3 + 1.e-9,
        "VFG a nominal 18.71 ms I call must finish before the 18.30 ms start of the frozen B");
  near_b.copy_enqueued = near_b.copy_retired = true;
  near_b.tail_ms = .39;
  near_b.submit_tail_ms = .13;
  open_time.now = *before_b.call_at;
  const auto at_call = playout::Choose(open_group, open_time);
  Check(at_call.action == playout::Action::IMAGE && at_call.call_at == before_b.call_at,
        "VFG reselects the same feasible staged I at the bounded call after its copy retires");
  open_time.successor_base_at = 19.;
  Check(playout::Choose(open_group, open_time).action == playout::Action::BASE,
        "VFG rechecks the staged I when a newly arrived successor tightens the available slot");
  open_time.successor_base_at.reset();
  open_group.multiplier = 3;
  near_b.index = 2;
  open_time.last_phase = 1;
  open_group.first_image_at = 18. - open_group.step_ms;
  open_time.now = 17.9;
  constexpr double high_period = 1000. / 130.;
  near_b.paid_call_floor = 17.9;
  open_time.source_credit = playout::SourceGroupCredit{
      .budget = {.next_at = 17.9 + 2. * high_period, .interval_ms = high_period,
                 .mode = playout::SubmitBudget::Mode::SOURCE_GROUP},
      .following_base = {.submit_ms = .15, .display_ms = 1.55}, .fps = 130};
  Check(playout::Choose(open_group, open_time).action == playout::Action::BASE,
        "VFG 3x130 on 120 Hz charges the actual selected I before reserving B; 25.59 ms cannot fit D20");
  open_group.base_at = 30.;
  Check(playout::Choose(open_group, open_time).action == playout::Action::IMAGE,
        "VFG above-refresh source credit retains a real I when B can repay before D30");
  open_group.base_at = 25.;
  open_time.source_credit->budget.next_at = 31.05;
  open_time.source_credit->following_base = {.record_ms = .5, .gpu_copy_ms = .9, .submit_ms = .15, .display_ms = 1.};
  open_time.source_credit->following_writable = 23.6;
  Check(playout::Choose(open_group, open_time).action == playout::Action::BASE,
        "VFG when I2 consumes the 130th rolling slot, the B copy can only begin at 23.6 and displays after D25");
  open_time.source_credit->following_writable = 20.;
  Check(playout::Choose(open_group, open_time).action == playout::Action::IMAGE,
        "VFG keeps the same I2 when rolling and source meters jointly allow B's real copy before D25");
  open_group.base_at = 20.;
  near_b.index = 1;
  open_time.last_phase = 0;
  open_time.source_credit->budget.next_at = 17.9 + 2. * high_period;
  open_time.source_credit->following_writable = 23.6;
  Check(playout::Choose(open_group, open_time).action == playout::Action::IMAGE,
        "VFG I now and the real B copy after 23.6 beat B-only at 33.28 despite the frozen target 20");
  near_b.state = playout::PhaseState::IN_FLIGHT;
  Check(playout::Choose(open_group, open_time).action == playout::Action::BASE,
        "VFG does not wait for an unready first I to turn overdue B-only credit into a group");
  near_b.state = playout::PhaseState::READABLE;
  open_time.successor_base_at = 24.;
  Check(playout::Choose(open_group, open_time).action == playout::Action::BASE,
        "VFG does not spend that opening when a ready successor owns it");
  open_time.successor_base_at.reset();
  open_time.scan_mode = playout::ScanMode::FULL_FRAME;
  open_time.minimum_full_scan_interval_ms = 1000. / 120.;
  open_time.source_credit->first_scan = 9. + 1000. / 120.;
  Check(playout::Choose(open_group, open_time).action == playout::Action::IMAGE,
        "VFG a paid full-frame source can show I then B before the hard B-only slot while keeping 120 Hz separation");
  open_time.source_credit->first_scan = 27.;
  Check(playout::Choose(open_group, open_time).action == playout::Action::BASE,
        "VFG yields when the next legal full scan pushes the following B past the hard source credit");
  const playout::SubmitBudget source{.next_at = interval, .interval_ms = interval,
                                      .mode = playout::SubmitBudget::Mode::SOURCE_GROUP};
  Check(source.Earliest(2) < 7.5927, "the paid group can shorten the I1/I2 interval");
  const auto open = playout::SubmitBudget{.next_at = 0., .interval_ms = interval};
  const auto measured = open.WithVrrSpacing(2.9993);
  const auto i2_call = measured.Earliest(2, .3058);
  Check(std::abs((i2_call + .3058) - (2.9993 + interval)) < 1.e-9,
        "a paid source's I2 keeps the requested display gap after a late I1 without paying I2's tail twice");
  const auto b_clock = measured.After(i2_call, .3058);
  Check(std::abs(b_clock.Earliest(0, 1.4) + 1.4 - (2.9993 + 2. * interval)) < 1.e-9,
        "a longer B tail can start earlier than the scan slot without consuming the following scan");
  const auto late = i2_call + .6;
  Check(std::abs(measured.After(late, .3058).Earliest(2, .3058) - late - interval) < 1.e-9
            && source.WithVrrSpacing(-2. * interval).Earliest(0, 1.) == source.next_at,
        "a missed VRR display does not fund a catch-up burst or forgive inherited physical debt");
  auto equal_tail = open.WithVrrSpacing(1.);
  for (uint32_t i = 1; i <= VRR_CAP; ++i) {
    const auto next_call = equal_tail.Earliest(2, 1.);
    Check(std::abs(next_call - i * interval) < 1.e-8, "an equal one-ms tail still delivers 116 pictures/second");
    equal_tail = equal_tail.After(next_call, 1.);
  }
  const auto refresh = 1000. / 120.;
  const auto late_latch = open.WithVrrSpacing(interval + .6, interval, refresh);
  Check(late_latch.next_scan_at == interval + .6 + refresh
            && std::abs(open.WithVrrSpacing(interval + .1, interval, refresh).next_scan_at - 2. * interval) < 1.e-9,
        "a late VRR latch recovers only actual 120/116 headroom, without accumulating each timer wake");
  Check(open.WithVrrSpacing(3. * interval, interval, refresh).next_scan_at == 4. * interval,
        "a missed full VRR interval restarts at actual time rather than claiming idle slots");
}

inline void CheckNaturallyPaidSourceBudget() {
  namespace vfg = renodx::addons::dlss5::temporal_backend::standalone_vfg;
  using namespace std::chrono_literals;
  using namespace playout;
  // PID 50952 / source 2673: 31.9059 ms has elapsed at intake, with a
  // 3/130 s source period. I1 published at 44.4349 ms, B was called at
  // 45.8716 ms, and its planned display was 52.297 ms after source arrival.
  const auto anchor = vfg::Clock::time_point{} + 10s;
  const auto due = anchor + std::chrono::ceil<vfg::Clock::duration>(std::chrono::duration<double>(3. / 130.));
  Check(vfg::SourceBudgetOffer(anchor + 31905900ns, due, false),
        "VFG can use a naturally paid source allowance with the source wait suspended");
  Check(!vfg::SourceBudgetOffer(due - 1us, due, false) && vfg::SourceBudgetOffer(due, due, false)
            && vfg::SourceBudgetOffer(due - 1us, due, true) && !vfg::SourceBudgetOffer(due, {}, true),
        "VFG no-wait source cannot borrow from an unpaid or unidentified interval");

  const Group group{.source = {1, 2, 2673, 7}, .base_at = 52.297, .base_tail_ms = 1.1,
                    .step_ms = 24.458 / 3., .multiplier = 3, .timing = Timing::MEASURED, .natural_base_at = 44.};
  constexpr double READABLE = 44.4349, CAP_INTERVAL = 1000. / 130.;
  constexpr Phase i1{.index = 1, .state = PhaseState::READABLE, .readable_at = READABLE,
                     .tail_ms = 1.1, .submit_tail_ms = .2};
  constexpr Opportunity slot{.display_at = READABLE + 1.11, .writable_at = READABLE};
  // The 1.1 ms copy-to-display costs are illustrative. This exercises the
  // exact chooser and budget paths, rather than predicting a missed scan.
  constexpr PresentationWork work{.record_ms = .03, .submit_ms = .17, .display_ms = .9};
  const SubmitBudget per_frame{.next_at = 16.5153 + CAP_INTERVAL, .interval_ms = CAP_INTERVAL};
  Observation observation{.source = group.source, .now = READABLE, .opportunities = {&slot, 1},
                          .phases = {&i1, 1}, .base_ready = true, .capped_output = CappedOutput{per_frame, work, work}};
  Check(Choose(group, observation).action == Action::BASE,
        "VFG the unpaid physical route reserves B when another per-frame interval does not fit");
  observation.capped_output.reset();
  Check(Choose(group, observation).action == Action::IMAGE,
        "VFG a ready I can use a naturally paid group without extending the B deadline");
  auto paid = per_frame;
  paid.mode = SubmitBudget::Mode::SOURCE_GROUP;
  const auto next = paid.After(READABLE);
  Check(READABLE >= paid.Earliest(2) && READABLE + 1.1 >= next.Earliest(2) && next.next_at > READABLE,
        "VFG shares the paid group time without refunding the physical allowance");
}

inline void CheckDriverGrants() {
  using namespace playout;
  constexpr double p = 1000. / 116.;
  const Source src{1, 2, 1951, 7};
  Group g{.source = src, .base_at = 51.069, .step_ms = p, .multiplier = 3, .timing = Timing::MEASURED};
  const PresentationWork work{.record_ms = .2, .gpu_copy_ms = .4, .submit_ms = .12, .after_receipt_ms = .35};
  DriverReturnBudget driver{.period_ms = p, .last_return = 44.867, .image = work, .base = work};
  const Opportunity slot{.display_at = 45., .writable_at = 44.873};
  Phase image{.index = 2, .state = PhaseState::READABLE, .readable_at = 44.873};
  Observation obs{.source = src, .now = 44.873, .opportunities = {&slot, 1}, .phases = {&image, 1},
                  .last_phase = 1, .base_ready = true, .driver_output = driver};
  Check(Choose(g, obs).action == Action::BASE, "two new physical grants cannot fit a late B");
  obs.base_ready = false;
  obs.base_source_pending = true;
  Check(Choose(g, obs).action != Action::IMAGE, "pending B must still have a genuine next physical grant");
  g.base_at = 63.;
  Check(Choose(g, obs).action == Action::IMAGE, "pending B unnecessarily killed a feasible ready I");
  obs.base_ready = true;
  obs.base_source_pending = false;
  const auto take = Choose(g, obs);
  const double grant = driver.last_return + p;
  const double interruptible_until = grant - p / 8. - work.submit_ms;
  Check(take.action == Action::IMAGE && take.phase == 2 && take.call_at
        && std::abs(*take.call_at - interruptible_until) < 1e-8
        && std::abs(*take.display_at - (grant + .35)) < 1e-8,
        "ready I spent the whole external hold inside DXGI instead of reaching the same admission");
  Check(std::abs(driver.Project(work, obs.now, obs.now, driver.last_return).submit_at - *take.call_at) < 1e-8,
        "the driver projection and the real I call used different physical intervals");
  auto no_image = obs;
  no_image.phases = {};
  const auto take_base = Choose(g, no_image);
  Check(take_base.action == Action::BASE && take_base.call_at
        && std::abs(*take_base.call_at - interruptible_until) < 1e-8
        && std::abs(*take_base.display_at - (grant + .35)) < 1e-8,
        "B should preserve the same external admission without blocking the original window early");
  auto busy = obs;
  busy.base_retry = true;
  Check(Choose(g, busy).action == Action::RETRY_BASE, "a busy B was displaced for an I unable to enter yet");
  busy.now = interruptible_until;
  const auto retry_choice = Choose(g, busy);
  Check(retry_choice.action == Action::IMAGE && retry_choice.call_at == busy.now,
        "a ready I was discarded at the real retry entry despite room for B");
  obs.driver_output->following_local_floor = 70.;
  Check(Choose(g, obs).action == Action::BASE, "a coexisting rolling budget was omitted from the B projection");
  obs.driver_output->following_local_floor = 0.;
  obs.successor_base_at = 69.;
  Check(Choose(g, obs).action == Action::BASE, "I cannot consume the already owed successor grant");
  obs.successor_base_at.reset();
  image.state = PhaseState::IN_FLIGHT; image.readable_at = 49.;
  Check(Choose(g, obs).action == Action::WAIT, "an unfinished image with a reachable slot was discarded");
  image.readable_at = 56.;
  Check(Choose(g, obs).action == Action::BASE, "an estimated late image postponed B");
  {
    const Opportunity open{10., 10.};
    Phase forecast{.index = 1, .state = PhaseState::IN_FLIGHT, .readable_at = 10.};
    const DriverReturnBudget slow_b{.period_ms = 8., .last_return = 0., .image = {.submit_ms = .2},
        .base = {.gpu_copy_ms = 15., .submit_ms = .2}};
    const auto wait = Choose(Group{.source = src, .base_at = 30., .step_ms = 8., .multiplier = 2},
        {.source = src, .now = 10., .opportunities = {&open, 1}, .phases = {&forecast, 1},
         .base_ready = true, .driver_output = slow_b});
    Check(wait.action == Action::WAIT && wait.wake_at && *wait.wake_at <= 15., "wait overran B's actual copy budget");
  }
  {
    // DX12 native trace #1661: CUDA had submitted I before B was committed.
    // Its live ETA had expired; the export became readable shortly after.
    constexpr double observed_publication = 29.124;
    const Group original{.source = src, .base_at = 44.153, .step_ms = 11.155, .multiplier = 2};
    Opportunity slot{22.191, 27.8527};
    Phase gpu{.index = 1, .state = PhaseState::IN_FLIGHT, .evaluation_started = true};
    DriverReturnBudget receipt{.period_ms = p, .last_return = 20.5563, .image = work, .base = work, .wake_tail_ms = .12};
    receipt.base.after_receipt_ms = 2.277;
    Observation frame{.source = src, .now = slot.writable_at, .opportunities = {&slot, 1}, .phases = {&gpu, 1},
                      .base_ready = true, .driver_output = receipt};
    Check(Choose(original, frame).action == Action::BASE, "an unsubmitted SDK call bought time without an ETA");
    gpu.export_submitted = true;
    const auto pick = Choose(original, frame);
    Check(pick.action == Action::WAIT && pick.wake_at && *pick.wake_at > observed_publication
              && *pick.wake_at < original.base_at - p,
          "a submitted CUDA export lost a feasible I + B when its ETA expired");
    frame.base_retry = true;
    Check(Choose(original, frame).action == Action::RETRY_BASE, "an uncertain export displaced a retrying B");
    frame.base_retry = false;
    frame.successor_base_at = 45.;
    Check(Choose(original, frame).action == Action::BASE, "a live export borrowed the ready successor's grant");
    frame.successor_base_at.reset();
    frame.now = slot.writable_at = *pick.wake_at;
    Check(Choose(original, frame).action == Action::BASE, "waiting for a live export moved the original B bound");
    gpu.state = PhaseState::READABLE;
    gpu.readable_at = observed_publication;
    frame.now = slot.writable_at = observed_publication;
    Check(Choose(original, frame).action == Action::IMAGE, "the actual export cannot use the retained driver opportunity");
  }
  {
    // Both CPU Present calls fit D=35, but on the shared GPU queue I's
    // copy finishes at 31.1 and B cannot finish its own copy until 42.1.
    Group bounded{.source = src, .base_at = 35., .step_ms = 8., .multiplier = 2};
    Opportunity slot{20., 20.};
    Phase phase{.index = 1, .state = PhaseState::IN_FLIGHT, .evaluation_started = true, .export_submitted = true};
    const PresentationWork copying{.record_ms = .1, .gpu_copy_ms = 11., .submit_ms = .1};
    const DriverReturnBudget meter{.period_ms = p, .last_return = 10., .image = copying, .base = copying};
    Observation frame{.source = src, .now = slot.writable_at, .opportunities = {&slot, 1}, .phases = {&phase, 1},
                      .base_ready = true, .driver_output = meter};
    Check(Choose(bounded, frame).action == Action::BASE, "a pending image waited on time owed by two serial GPU copies");
    phase.state = PhaseState::READABLE;
    phase.readable_at = 20.;
    Check(Choose(bounded, frame).action == Action::BASE, "CPU acceptance was treated as release of the physical copy queue");
    phase.copy_enqueued = phase.copy_retired = true;
    Check(Choose(bounded, frame).action == Action::IMAGE, "an already retired image copy was charged again");
    phase.copy_enqueued = phase.copy_retired = false;
    phase.state = PhaseState::IN_FLIGHT;
    phase.readable_at.reset();
    bounded.base_at = 44.;
    const auto wait = Choose(bounded, frame);
    Check(wait.action == Action::WAIT && wait.wake_at && std::abs(*wait.wake_at - 21.9) < 1e-8,
          "the last legal recording time omitted the serial GPU tail");
    phase.state = PhaseState::READABLE;
    phase.readable_at = frame.now = slot.writable_at = 21.8;
    Check(Choose(bounded, frame).action == Action::IMAGE, "two serial copies that fit the B deadline were refused");
    phase.readable_at = frame.now = slot.writable_at = 22.;
    Check(Choose(bounded, frame).action == Action::BASE, "a late image consumed the reserved B deadline");

    // A previous B that returned at 10 or an already staged current B can
    // own the physical copy queue until 27. I + B finishes at 49, not 42.1.
    bounded.base_at = 45.;
    phase.readable_at = frame.now = slot.writable_at = 20.;
    Check(Choose(bounded, frame).action == Action::IMAGE, "a retired predecessor copy was charged again");
    frame.driver_output->queued_base_copy_ready_at = 27.;
    Check(Choose(bounded, frame).action == Action::BASE, "a previous B's live GPU copy was priced as retired");
    bounded.base_at = 51.;
    Check(Choose(bounded, frame).action == Action::IMAGE, "a projected live predecessor left a usable I + B grant");
    frame.driver_output->queued_base_copy_ready_at = std::numeric_limits<double>::infinity();
    Check(Choose(bounded, frame).action == Action::BASE, "a pending predecessor with no live estimate offered optional GPU time");
    // A B recorded at 19 follows an unretired B recorded at 16. The
    // second retires at 38, not 30, so adding I plus another B needs 60.
    bounded.base_at = 55.;
    frame.driver_output->queued_base_copy_ready_at = copying.CopyReadyAt(19., copying.CopyReadyAt(16.));
    Check(Choose(bounded, frame).action == Action::BASE, "staged and accepted B copies overlapped on the same queue");
    bounded.base_at = 61.;
    Check(Choose(bounded, frame).action == Action::IMAGE, "the remaining queued work was counted twice");
    frame.driver_output->queued_base_copy_ready_at.reset();

    // The offer prices one I + B, not an in-progress multi-image batch.
    bounded.multiplier = 3;
    frame.last_phase = 1;
    frame.now = slot.writable_at = 20.;
    phase.index = 2;
    phase.state = PhaseState::IN_FLIGHT;
    phase.readable_at.reset();
    Check(Choose(bounded, frame).action == Action::BASE, "the 2x live-export offer changed an existing higher-tier grant");
  }
  {
    // A pending B can outlive the next source arrival on the DX11 bridge.
    // Use the measured I1 forecast and B deadline, with synthetic copy costs.
    constexpr double forecast = 20.396;
    const Group pair{.source = src, .base_at = 38.463, .step_ms = 10.604, .multiplier = 2, .timing = Timing::MEASURED};
    const Opportunity open{.display_at = .5, .writable_at = .5};
    Phase i1{.index = 1, .state = PhaseState::IN_FLIGHT, .readable_at = forecast};
    DriverReturnBudget meter{.period_ms = p, .image = work, .base = work, .wake_tail_ms = .12,
                             .queued_base_copy_ready_at = std::numeric_limits<double>::infinity(),
                             .pending_predecessor = true};
    Observation frame{.source = src, .now = open.writable_at, .opportunities = {&open, 1}, .phases = {&i1, 1},
                      .base_source_pending = true, .driver_output = meter};
    const auto first = Choose(pair, frame);
    Check(first.action == Action::WAIT && first.wake_at == forecast && *first.wake_at > frame.now,
          "a live predecessor closed a feasible 2x pair before the input fence could signal");
    frame.successor_base_at = 35.;
    Check(Choose(pair, frame).action == Action::BASE, "predecessor recovery borrowed the successor's physical grant");
    frame.successor_base_at.reset();
    i1.readable_at = pair.base_at - p;
    Check(Choose(pair, frame).action == Action::BASE, "an unreachable I + B waited for a predecessor");
    i1.readable_at.reset();
    Check(Choose(pair, frame).action == Action::BASE, "an unsubmitted I with no forecast delayed B");
    i1.export_submitted = true;
    const auto submitted = Choose(pair, frame);
    Check(submitted.action == Action::WAIT && submitted.wake_at && *submitted.wake_at > frame.now
              && *submitted.wake_at < pair.base_at - p,
          "a queued CUDA export lost its bounded opportunity behind an outstanding B");
    i1.export_submitted = false;

    frame.base_source_pending = false;
    frame.base_ready = true;
    frame.now = forecast;
    i1.state = PhaseState::READABLE;
    i1.readable_at = forecast;
    const auto held = Choose(pair, frame);
    // With this fixture the next driver grant dominates both GPU copies.
    const auto cutoff = pair.base_at - work.record_ms - work.submit_ms - p - work.after_receipt_ms - meter.wake_tail_ms;
    Check(held.action == Action::WAIT && held.wake_at && *held.wake_at > frame.now
              && std::abs(*held.wake_at - cutoff) < 1e-8,
          "readable I ignored the predecessor or failed to reserve B and the measured wake tail");
    auto expired = frame;
    expired.now = *held.wake_at;
    Check(Choose(pair, expired).action == Action::BASE, "the same unretired predecessor renewed its wait at the cutoff");
    auto retry = frame;
    retry.base_retry = true;
    Check(Choose(pair, retry).action == Action::RETRY_BASE, "a busy B was held for a predecessor");
    retry.base_retry = false;
    retry.retry_phase = 1;
    Check(Choose(pair, retry).action == Action::BASE, "a busy I reopened the predecessor wait");
    auto higher = pair;
    higher.multiplier = 3;
    Check(Choose(higher, frame).action == Action::IMAGE, "2x predecessor recovery delayed a higher multiplier");

    frame.driver_output->queued_base_copy_ready_at.reset();
    frame.driver_output->pending_predecessor = false;
    const auto ready = Choose(pair, frame);
    Check(ready.action == Action::IMAGE && ready.phase == 1, "retiring the predecessor did not release a feasible I1");
    frame.last_phase = 1;
    Check(Choose(pair, frame).action == Action::BASE, "the recovered pair did not finish with its original B");
  }
  {
    // Stray #2209: the driver had not accepted the next picture when I2
    // published. Holding a staged B is revocable; an early DXGI B is not.
    Group salvage{.source = src, .base_at = 45.906, .step_ms = p, .multiplier = 3};
    DriverReturnBudget meter{.period_ms = p, .last_return = 26.491 - p, .image = work, .base = work,
                             .wake_tail_ms = .12};
    Opportunity room{21.847, 21.847};
    Phase pending{.index = 2, .state = PhaseState::IN_FLIGHT};
    Observation choice{.source = src, .now = 21.847, .opportunities = {&room, 1}, .phases = {&pending, 1},
                       .last_phase = 1, .base_ready = true, .driver_output = meter};
    const auto reserve = Choose(salvage, choice);
    Check(reserve.action == Action::BASE && reserve.call_at && *reserve.call_at > 23.075 && *reserve.call_at < 26.491,
          "B locked the grant before the in-flight opportunity could change the picture");
    pending.readable_at = 63.;  // A stale ETA is not evidence that B must enter an uninterruptible driver call.
    Check(Choose(salvage, choice).call_at == reserve.call_at, "a soft forecast spent an already blocked grant");
    pending.state = PhaseState::READABLE; pending.readable_at = 23.075; choice.now = 23.075;
    Check(Choose(salvage, choice).action == Action::IMAGE, "published I2 lost its available grant");
    pending.state = PhaseState::IN_FLIGHT; pending.readable_at.reset();
    choice.now = *reserve.call_at;
    const auto expires = Choose(salvage, choice);
    Check(expires.action == Action::BASE && expires.call_at == choice.now, "no publication rolled B into another grant");
    // Stray #2176: even instant work cannot put I and B inside this original D.
    choice.now = room.writable_at = 30.; choice.driver_output->last_return = 46.430 - 2. * p;
    salvage.base_at = 42.140;
    const auto no_room = Choose(salvage, choice);
    const double first_admission = choice.driver_output->last_return + p;
    Check(no_room.action == Action::BASE && no_room.call_at && *no_room.call_at < first_admission
          && std::abs(*no_room.display_at - (first_admission + work.after_receipt_ms)) < 1e-8,
          "an impossible I delayed B beyond its first real grant");
    salvage.base_at = 57.; choice.successor_base_at = 49.;
    const auto successor_needed = Choose(salvage, choice);
    Check(successor_needed.action == Action::BASE && successor_needed.display_at == no_room.display_at,
          "holding B stole the ready successor's grant");
  }
  {
    // The first copy is already queued before its original-window grant.
    // Waiting for the natural first-image target fits I1+B but loses I2+B.
    Group group{.source = src, .base_at = 40.714, .step_ms = 26.665 / 3., .multiplier = 3,
                .timing = Timing::MEASURED, .first_image_at = 23.312};
    const Opportunity room{19.161, 19.161};
    std::array phases{
        Phase{.index = 1, .state = PhaseState::READABLE, .readable_at = 18.068, .copy_enqueued = true},
        Phase{.index = 2, .state = PhaseState::IN_FLIGHT, .readable_at = 22.}};
    DriverReturnBudget clock{.period_ms = p, .last_return = 10.8801, .image = work, .base = work};
    clock.base.after_receipt_ms = .731;
    Observation o{.source = src, .now = room.writable_at, .opportunities = {&room, 1}, .phases = phases,
                  .base_ready = true, .driver_output = clock};
    const auto take_first = Choose(group, o);
    Check(take_first.action == Action::IMAGE && take_first.phase == 1 && take_first.call_at
          && *take_first.call_at <= clock.last_return + p,
          "an optional first-image delay discarded a reachable following image on the driver's clock");
    phases[1].state = PhaseState::UNAVAILABLE;
    const auto no_second = Choose(group, o);
    Check(no_second.call_at && *no_second.call_at > clock.last_return + p + 1.,
          "an unavailable following phase forced the natural first-image timing earlier");
  }
  {
    // The I and B have different post-acceptance tails on the same physical clock.
    Admission admission{.source = src, .source_at = 0., .source_period_ms = 23.937,
                        .first_image_tail_ms = .85, .base_tail_ms = 2.493, .multiplier = 3,
                        .sample_model_generation = 7, .first_phase_estimate_ms = 18.885,
                        .latest_base_at = 50., .natural_base_at = 20.,
                        .minimum_output_period_ms = p};
    DriverReturnBudget clock{.period_ms = p, .last_return = 12.2256, .image = work, .base = work};
    clock.image.after_receipt_ms = .589;
    clock.base.after_receipt_ms = 1.210;
    const auto admitted = Admit(admission, &clock);
    const auto b_on_third = 12.2256 + 3 * p + 1.210;
    Check(admitted.base_at >= b_on_third - 1e-8, "the last B grant was valued with I1's display tail");
    const Opportunity ready{28.397, 28.397};
    Phase second{.index = 2, .state = PhaseState::READABLE, .readable_at = 23.};
    auto returned = clock;
    returned.last_return = 20.8532;
    Observation choice{.source = src, .now = ready.writable_at, .opportunities = {&ready, 1},
                       .phases = {&second, 1}, .last_phase = 1, .base_ready = true, .driver_output = returned};
    Check(Choose(admitted, choice).action == Action::BASE,
          "a later receipt silently moved the already frozen base deadline");
    namespace vfg = renodx::addons::dlss5::temporal_backend::standalone_vfg;
    using namespace std::chrono_literals;
    vfg::PhysicalReturnCadence observed;
    auto prev = vfg::Clock::now();
    const auto interval = std::chrono::round<vfg::Clock::duration>(std::chrono::duration<double>(1. / 116));
    const std::array offsets{-8500ns, -7000ns, 17700ns, -11600ns};
    for (size_t i = 0; i < offsets.size(); ++i) {
      const auto end = prev + interval + offsets[i];
      observed.Observe(116, prev, prev + (i % 2 ? 1800us : 6000us), end, static_cast<uint32_t>(i % 3));
      prev = end;
    }
    Check(observed.OutputFps() == 116 && observed.ObservedGrantLateness() == 17700ns,
          "the terminal reservation must use only witnessed receipts in this physical rate generation");
    clock.grant_lateness_ms = vfg::Milliseconds(observed.ObservedGrantLateness());
    const auto protected_group = Admit(admission, &clock);
    Check(Choose(protected_group, choice).action == Action::IMAGE,
          "a normal measured driver receipt variation lost a reachable second phase");
    Check(protected_group.first_image_at == admitted.first_image_at && protected_group.preferred_base_at == admitted.preferred_base_at,
          "physical uncertainty became a mandatory wait for an already available image");
    choice.successor_base_at = admitted.base_at + p;
    Check(Choose(protected_group, choice).action == Action::BASE,
          "a ready successor was overruled by a clock estimate");
    admission.latest_base_at = 35.;
    Check(Admit(admission, &clock).base_at == 35., "the driver's group crossed an already owed source deadline");
    Check(admitted.preferred_base_at && *admitted.preferred_base_at < admitted.base_at
          && std::abs(admitted.PhaseAt(1) - (12.2256 + p + .589)) < 1e-8,
          "B's display tail unnecessarily deferred the first image");
  }
  {
    // A ready, retired I2 can use the next driver grant without moving the frozen B or its successor.
    Group group{.source = src, .base_at = 39.252, .step_ms = 27.106 / 3., .multiplier = 3,
                .timing = Timing::MEASURED, .preferred_base_at = 39.252};
    DriverReturnBudget meter{.period_ms = p, .last_return = 20.829,
        .image = {.record_ms = .143, .gpu_copy_ms = .623, .submit_ms = .119, .after_receipt_ms = .35},
        .base = {.record_ms = .143, .gpu_copy_ms = .623, .submit_ms = .119, .after_receipt_ms = .692}};
    Opportunity room{24.991, 24.991};
    Phase ready{.index = 2, .state = PhaseState::READABLE, .readable_at = 19.159,
                .copy_enqueued = true, .copy_retired = true};
    Observation at{.source = src, .now = 24.991, .opportunities = {&room, 1}, .phases = {&ready, 1},
                   .last_phase = 1, .base_ready = true, .driver_output = meter};
    const auto unpaced = Choose(group, at);
    at.driver_output->pacing_source_return = true;
    const auto paced = Choose(group, at);
    Check(paced.action == Action::IMAGE && unpaced.action == Action::IMAGE
          && paced.call_at && unpaced.call_at && *paced.call_at < *unpaced.call_at
          && std::abs(*paced.call_at - (20.829 + p - p / 8. - .119)) < .001,
          "a source already awaiting this driver rate was paced a second time");
    at.now = *paced.call_at + 1.;
    room.writable_at = at.now;
    Check(Choose(group, at).action == Action::IMAGE, "an already staged I was lost before the reserved driver grant");
    at.successor_base_at = 38.;
    Check(Choose(group, at).action == Action::BASE, "two driver grants were used at an owed successor's expense");
    at.successor_base_at.reset();
    at.driver_output->pacing_source_return = false;
    at.now = *unpaced.call_at + 1.;
    room.writable_at = at.now;
    Check(Choose(group, at).action == Action::BASE, "late wake moved a frozen base instead of dropping the image");
    group.base_at = 60.;
    group.preferred_base_at = 60.;
    group.step_ms = 20.;
    at.last_phase = 2;
    const auto slow = Choose(group, at);
    Check(slow.action == Action::BASE && slow.call_at && *slow.call_at > 59.,
          "a naturally slower source lost its final source spacing");
    at.driver_output->pacing_source_return = true;
    Check(Choose(group, at).call_at.value_or(60.) < *slow.call_at,
          "a source paced by the driver unnecessarily held its complete base");
  }
  // A late picture has no external wait left. Time spent on the copy remains outer work.
  const auto natural = driver.Project(work, 67., 67., 44.867);
  Check(std::abs(natural.submit_at - 67.2) < 1e-8 && std::abs(natural.accepted_at - 67.32) < 1e-8,
        "late call paid another driver interval");
  for (double phase : {8., p, 1000. / 144.}) {
    auto m = driver;
    m.period_ms = phase;
    m.wake_tail_ms = .19;
    const double next = m.last_return + phase;
    const auto projected = m.Project(work, m.last_return, m.last_return, m.last_return);
    Check(std::abs(projected.submit_at - (next - phase / 8. - work.submit_ms - .19)) < 1e-8
          && std::abs(projected.accepted_at - next) < 1e-8,
          "moving the external wait changed the physical allowance at another rate");
    Check(projected.submit_at + .19 + work.submit_ms < next - phase / 16.,
          "a disabled driver could self-confirm on the presenter's own new entry clock");
  }
  DriverReturnBudget admission_clock{.period_ms = p, .last_return = 46. - p};
  auto group = Admit({.source = src, .source_at = 0., .source_period_ms = 3*p, .first_image_tail_ms = .2,
      .base_tail_ms = 1., .multiplier = 3, .sample_model_generation = 7, .first_phase_estimate_ms = 31.,
      .latest_base_at = 70., .natural_base_at = 45., .minimum_output_period_ms = p}, &admission_clock);
  Check(std::abs(group.base_at - (46. + 2*p)) < 1e-8 && group.step_ms == p,
        "frozen source group offered windows the physical owner cannot open");
  group = Admit({.source = src, .source_at = 0., .source_period_ms = 3*p, .first_image_tail_ms = .2,
      .base_tail_ms = 1., .multiplier = 3, .sample_model_generation = 7, .first_phase_estimate_ms = 31.,
      .latest_base_at = 51., .natural_base_at = 45., .minimum_output_period_ms = p}, &admission_clock);
  Check(group.base_at == 51., "an older physical group rolled delay through a bounded new B");
}

inline void Run() {
  using renodx::addons::dlss5::temporal_backend::standalone_vfg::ContinueFlipMeter;
  using renodx::addons::dlss5::temporal_backend::standalone_vfg::FlipMeterHandoff;
  using renodx::addons::dlss5::temporal_backend::standalone_vfg::FlipMeterPlan;
  using renodx::addons::dlss5::temporal_backend::standalone_vfg::PlanFlipMeter;
  {
    constexpr double p = 1000. / 116;
    std::array phases{
        playout::Phase{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 4.},
        playout::Phase{.index = 2, .state = playout::PhaseState::IN_FLIGHT, .readable_at = 13., .tail_ms = .5},
        playout::Phase{.index = 3, .state = playout::PhaseState::READABLE, .readable_at = 8., .tail_ms = .5}};
    const std::array open{2., 14., 19., 24.};
    const std::array blocked_second{2., 17., 19., 24.};
    auto plan = PlanFlipMeter(4, 6., 8.65, p, 33., phases, open);
    Check(plan && !PlanFlipMeter(4, 6., 8.65, p, 33., phases, blocked_second),
          "metered whole batch ignored an intermediate rolling grant");
    Check(plan->ReanchorFirst(6.1) && !plan->ReanchorFirst(7.1),
          "late request accepted a batch that spends the existing B deadline");
    const auto remainder = std::span(phases).subspan(1);
    FlipMeterHandoff handoff{.now = 13., .call_floor = 13., .base_due = 33., .base_tail = 1., .base_call_floor = 24., .base_call_tail = .2};
    const auto wait = ContinueFlipMeter(*plan, 2, handoff, remainder);
    Check(wait && wait->action == playout::Action::WAIT && wait->wake_at && *wait->wake_at < 15.,
          "published first picture required all phases ready or did not bound the next phase");
    phases[1].state = playout::PhaseState::READABLE;
    const auto image = ContinueFlipMeter(*plan, 2, handoff, remainder);
    handoff.now = 16.;
    Check(image && image->phase == 2 && !ContinueFlipMeter(*plan, 2, handoff, remainder),
          "metered continuation used a picture after the preparation window");
    handoff.now = 13.;
    handoff.base_due = 31.;
    Check(!ContinueFlipMeter(*plan, 2, handoff, remainder), "metered continuation infringed an existing B window");
    handoff.now = handoff.call_floor = handoff.base_call_floor = 30.;
    handoff.base_due = 33.;
    const auto base = ContinueFlipMeter(*plan, 4, handoff, {});
    handoff.now = 32.;
    Check(base && base->action == playout::Action::BASE && !ContinueFlipMeter(*plan, 4, handoff, {}),
          "metered final B missed its physical estimate instead of taking the ordinary path");

    constexpr double r = 1000. / 120;
    const std::array fixed{playout::Opportunity{r, 0.}, playout::Opportunity{2 * r, r},
                           playout::Opportunity{3 * r, 2 * r}, playout::Opportunity{4 * r, 3 * r}};
    const auto fixed_plan = PlanFlipMeter(4, r, r, r, 4 * r, phases, open, fixed);
    Check(fixed_plan && fixed_plan->DisplayAt(0) == 4 * r,
          "valid fixed slots vanished when the float batch interval was marshalled");
    Check(!PlanFlipMeter(4, r, r, r, 4 * r, phases, open, std::span(fixed).last(3)),
          "fixed metering reused the same refresh or counted a missing one");
  }
  {
    // Stray 4x/116, source 1135. Only I1 is published at this decision;
    // the later values are forecasts and must not be treated as readable.
    constexpr double period = 1000. / 116;
    constexpr double software_first = 27.700, due = 50.598;
    constexpr double hardware_first = 20.6741 + .15 + 2.7798;
    const std::array phases{
        playout::Phase{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 20.6741},
        playout::Phase{.index = 2, .state = playout::PhaseState::IN_FLIGHT, .readable_at = 23.8, .tail_ms = 7.0},
        playout::Phase{.index = 3, .state = playout::PhaseState::IN_FLIGHT, .readable_at = 28., .tail_ms = 7.0}};
    const std::array early_floors{10., 15., 21., 28.};
    const std::array blocked_second{10., 34., 35., 36.};
    const auto hardware = PlanFlipMeter(4, software_first, 35.148 / 4, period, due, phases, early_floors, {}, hardware_first);
    Check(!PlanFlipMeter(4, software_first, 35.148 / 4, period, due, phases, early_floors)
              && hardware && hardware->DisplayAt(1) == hardware_first && hardware->DisplayAt(0) <= due,
          "VFG continues on the verified hardware clock instead of throwing out a batch at the ordinary display target");
    Check(!PlanFlipMeter(4, software_first, 35.148 / 4, period, due, phases, blocked_second, {}, hardware_first)
              && !PlanFlipMeter(4, software_first, 35.148 / 4, period, 48.9, phases, early_floors, {}, hardware_first)
              && !PlanFlipMeter(4, 33.915, 29.563 / 4, period, 50.968, phases, early_floors, {}, 27.1108 + .16 + 2.1134),
          "VFG still rejects a hard rolling floor or a tighter retained B or late first-picture window");
  }
  {
    // Stray source 1138: the old I3 and B ordinals open separate rolling
    // call floors. I3 publication may wake recording before its call floor.
    const FlipMeterPlan plan{.outputs = 4, .batch_ms = 34.655296f, .first_display = 26.275, .base_due = 52.267};
    playout::Phase i3{.index = 3, .state = playout::PhaseState::IN_FLIGHT, .tail_ms = 12.40,
                      .call_to_scan_ms = 1.95, .physical_submit_ms = .193};
    FlipMeterHandoff handoff{.now = 21.9427, .call_floor = 41.5884, .base_due = 52.267, .base_tail = 8.005,
                             .base_call_floor = 44.2618, .base_call_tail = 8.};
    const auto wait = ContinueFlipMeter(plan, 3, handoff, std::span(&i3, 1));
    Check(wait && wait->wake_at && *wait->wake_at > 24.1543 && *wait->wake_at < handoff.call_floor,
          "a delayed native quota destroyed the still-legal preparation window");
    handoff.now = 24.1543;
    i3.state = playout::PhaseState::READABLE;
    const auto image = ContinueFlipMeter(plan, 3, handoff, std::span(&i3, 1));
    Check(image && image->phase == 3 && image->call_at == handoff.call_floor
              && handoff.call_floor + i3.tail_ms > *image->display_at,
          "metered preparation must be early without making an early native call or charging copy twice");
    auto tight = handoff;
    tight.call_floor = 42.;
    Check(!ContinueFlipMeter(plan, 3, tight, std::span(&i3, 1)), "true late I call was allowed to spend the driver slot");
    tight = handoff;
    tight.base_call_floor = 51.;
    Check(!ContinueFlipMeter(plan, 3, tight, std::span(&i3, 1)), "an early copy displaced B's true physical allowance");
    handoff.now = 42.3;
    handoff.call_floor = handoff.base_call_floor;
    const auto base = ContinueFlipMeter(plan, 4, handoff, {});
    Check(base && base->call_at == handoff.base_call_floor && handoff.call_floor + handoff.base_tail > *base->display_at,
          "a future B call floor must not also delay recording the same B");

    const FlipMeterPlan early_base{.outputs = 4, .batch_ms = 34.4f, .first_display = 10., .base_due = 50.};
    const auto early_handoff = FlipMeterHandoff{.now = 20., .call_floor = 26., .base_due = 50., .base_tail = 13.,
                                                .base_call_floor = 32., .base_call_tail = 2.};
    i3.tail_ms = .4;
    i3.call_to_scan_ms = .2;
    Check(!ContinueFlipMeter(early_base, 3, early_handoff, std::span(&i3, 1)),
          "preparing I must leave B's reserved driver slot, not merely its later expiration");
  }
  {
    // FRL holds real acceptance until a driver grant, while the same work can
    // be recorded and the native call can start inside the existing lead.
    constexpr double p = 1000. / 116;
    const playout::PresentationWork work{.record_ms = .2, .gpu_copy_ms = 2., .submit_ms = .2, .after_receipt_ms = .3};
    const playout::DriverReturnBudget driver{.period_ms = p, .last_return = 11., .image = work, .base = work};
    const auto external_entry = driver.EntryFloor(work, 0., driver.last_return);
    const auto external_grant = driver.last_return + p;
    const auto projected = driver.Project(work, 13., 0., driver.last_return);
    using renodx::addons::dlss5::temporal_backend::standalone_vfg::FlipMeterDisplayAfterCall;
    Check(projected.submit_at == external_entry && projected.submit_at < external_grant
              && projected.accepted_at == external_grant
              && FlipMeterDisplayAfterCall(external_entry, .5, .2, external_grant) == projected.display_at,
          "VFG metering reuses the real FRL admission instead of waiting or budgeting it twice");

    constexpr auto frl = (1ull << 32) | 116;
    const FlipMeterPlan plan{.outputs = 4, .batch_ms = 34.483f, .first_display = 11.3, .base_due = 39., .external_clock = frl};
    const playout::Phase i2{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 13., .tail_ms = 2.5,
                            .call_to_scan_ms = .5, .physical_submit_ms = .2};
    FlipMeterHandoff handoff{.now = 13., .call_floor = external_entry, .base_due = 39., .base_tail = 2.5,
                             .base_call_floor = 0., .base_call_tail = .5, .accepted_floor = external_grant,
                             .base_accepted_floor = driver.last_return + 3 * p, .base_submit = .2};
    const auto ok = ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1));
    Check(ok && ok->phase == 2 && ok->call_at == external_entry, "VFG canceled a lawful metered phase behind FRL");
    handoff.first_scan_floor = plan.DisplayAt(2);
    Check(ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1)).has_value(),
          "a metered I can use its actual synchronized opportunity");
    handoff.first_scan_floor = plan.DisplayAt(2) + .1;
    Check(!ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1)),
          "a new same-window full-scan bound can invalidate a proposed metered slot");
    handoff.first_scan_floor.reset();
    handoff.accepted_floor += 1.;
    Check(!ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1)), "VFG counted a DXGI entry as the actual external grant");
    handoff.accepted_floor = external_grant;
    handoff.base_accepted_floor += 1.;
    Check(!ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1)), "VFG reserved a phase without its true external B grant");

    const FlipMeterPlan advanced{.outputs = 4, .batch_ms = 34.483f, .first_display = 10., .base_due = 39., .external_clock = frl};
    const playout::Phase i3{.index = 3, .state = playout::PhaseState::READABLE, .readable_at = 14., .tail_ms = 2.5,
                            .call_to_scan_ms = .4, .physical_submit_ms = .2};
    handoff = {.now = 14., .call_floor = 26.6, .base_due = 39., .base_tail = 2.5, .base_call_floor = 0., .base_call_tail = 1.2,
               .accepted_floor = 11.4 + p, .base_accepted_floor = 11.4 + 2 * p, .base_submit = .2};
    Check(!ContinueFlipMeter(advanced, 3, handoff, std::span(&i3, 1)),
          "VFG fed a late I through an early fictional external grant for the following B");
  }
  {
    // Source 1122's preceding return was 14.0475ms and the ordinary I1
    // projection 28.967ms. Later phase forecasts here price the same prefix.
    constexpr double period = 1000. / 116;
    constexpr double due = 51.326;
    const double first_grant = 14.0475 + period;
    std::array phases{
        playout::Phase{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 21.185},
        playout::Phase{.index = 2, .state = playout::PhaseState::IN_FLIGHT, .readable_at = 26., .tail_ms = 8.},
        playout::Phase{.index = 3, .state = playout::PhaseState::IN_FLIGHT, .readable_at = 31., .tail_ms = 8.}};
    const std::array openings{first_grant + .664, first_grant + period + .664,
                              first_grant + 2 * period + .664, first_grant + 3 * period + .244};
    const auto first = openings.front();
    const auto metered = PlanFlipMeter(4, 28.967, period, period, due, phases, openings, {}, first, true);
    Check(!PlanFlipMeter(4, 28.967, period, period, due, phases, openings, {}, first)
              && metered && metered->DisplayAt(1) == first && metered->DisplayAt(0) <= due,
          "a qualified external tearing batch must not inherit the separate compositor tail");
    auto blocked = openings;
    blocked[3] = due + .01;
    Check(!PlanFlipMeter(4, 28.967, period, period, due, phases, blocked, {}, first, true),
          "the live B projection still has to fit the frozen deadline");
    phases[2].state = playout::PhaseState::UNAVAILABLE;
    Check(!PlanFlipMeter(4, 28.967, period, period, due, phases, openings, {}, first, true),
          "an external allowance cannot replace a real phase");
  }
  {
    // Source 1105: both remaining I were readable when the first native
    // returned, and the next three driver grants could still finish before B.
    constexpr double p = 1000. / 116;
    constexpr auto frl = (5ull << 32) | 116;
    FlipMeterPlan plan{.outputs = 4, .batch_ms = 34.482761f, .first_display = 24.673,
        .base_due = 51.560, .external_clock = frl};
    playout::Phase i2{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 20.8476,
        .tail_ms = 6.8, .call_to_scan_ms = 3.02, .physical_submit_ms = 1.191};
    const playout::PresentationWork work{.record_ms = .10, .gpu_copy_ms = 5.598841, .submit_ms = 1.191, .after_receipt_ms = .244};
    playout::DriverReturnBudget grants{.period_ms = p, .last_return = 23.0592, .image = work, .base = work};
    FlipMeterHandoff handoff{.now = 23.067, .call_floor = 29.492, .base_due = 51.560, .base_tail = 7.524,
        .base_call_floor = 0., .base_call_tail = 1.83, .accepted_floor = grants.last_return + p,
        .base_accepted_floor = grants.last_return + 3 * p, .base_submit = 1.191};
    Check(!ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1)), "the old nominal scan can reject the 1105 input");
    plan.external_tearing = true;
    std::optional<double> latest_call;
    const auto image = ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1), &grants, &latest_call);
    Check(image && image->phase == 2 && image->call_at == handoff.call_floor && latest_call && *latest_call < 33.,
          "the same real I and remaining grants can keep the batch without moving B");
    handoff.base_due = 49.;
    Check(!ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1), &grants),
          "a new ready successor that takes away B's end still defeats an optional I");
    handoff.base_due = 51.560;
    i2.state = playout::PhaseState::IN_FLIGHT;
    const auto wait = ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1), &grants);
    Check(wait && wait->wake_at && !wait->call_at && *wait->wake_at < *latest_call,
          "wait only for a real publication before the last possible copy");
    handoff.now = *latest_call + .01;
    Check(!ContinueFlipMeter(plan, 2, handoff, std::span(&i2, 1), &grants),
          "a late unpublished image cannot keep a metered slot alive");

    // Source 1112 after I3. Resetting here did not advance B's next physical
    // grant, and its copy was already complete at native entry.
    const auto base_submit_at = 47.6678, preceding_return = 40.999;
    plan = {.outputs = 4, .batch_ms = 34.800201f, .first_display = 26.45,
        .base_due = 52.807, .external_clock = frl, .external_tearing = true};
    grants.last_return = preceding_return;
    grants.base = work.WithCopyProgress(true, true);
    handoff = {.now = base_submit_at, .call_floor = base_submit_at, .base_due = 52.807,
        .base_tail = 1.83, .base_call_floor = 0., .base_call_tail = 1.83};
    const auto base = ContinueFlipMeter(plan, 4, handoff, {}, &grants);
    const auto old_slot = plan.DisplayAt(0);
    Check(base && base->action == playout::Action::BASE && base->call_at == base_submit_at
              && base->display_at && *base->display_at < old_slot,
          "the promised terminal B should take the existing real grant without a reset");
    handoff.base_due = 49.;
    const auto owed = ContinueFlipMeter(plan, 4, handoff, {}, &grants);
    Check(owed && owed->call_at == base->call_at && owed->phase == 0,
          "do not postpone the only remaining real B or insert an extra frame when its deadline tightens");
  }
  {
    // cd9 result, source 1110: actual first FRL grant ~25.758ms; a prior
    // same-clock B report left a 1.0972ms residual, but no positive I tail.
    constexpr double period = 1000. / 116;
    constexpr double first = 25.758, due = 54.500, base_residual = 1.0972;
    constexpr std::array stages{
        playout::Phase{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 18.716},
        playout::Phase{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 21.027},
        playout::Phase{.index = 3, .state = playout::PhaseState::READABLE, .readable_at = 23.137}};
    const std::array earliest{first, first + period, first + 2 * period, first + 3 * period + base_residual};
    const auto meter = PlanFlipMeter(4, first, period, period, due, stages, earliest, {}, first, true);
    Check(!PlanFlipMeter(4, first, period, period, due, stages, earliest, {}, first)
              && meter && meter->DisplayAt(1) == first && meter->DisplayAt(0) >= earliest.back()
              && meter->DisplayAt(0) <= due && meter->Step() > 8.98 && meter->Step() < 9.,
          "use the legal batch interval instead of rejecting an arbitrary preferred spacing");
    auto later = earliest;
    later[1] = first + 9.2;
    const auto room = PlanFlipMeter(4, first, period, period, due, stages, later, {}, first, true);
    Check(room && room->DisplayAt(2) >= later[1] && room->DisplayAt(0) <= due
              && !PlanFlipMeter(4, first, period, period, first + 3 * 9.19, stages, later, {}, first, true),
          "the solution must honor every projected slot, not only the terminal B");
  }
  {
    // Uncapped source 1585: the software quote consumes all the interval
    // remaining after 53.089ms. A later entry cannot reuse that exact quote.
    constexpr double due = 70.387, source_step = 27.408 / 4.;
    constexpr std::array phases{
        playout::Phase{.index = 1, .state = playout::PhaseState::READABLE, .readable_at = 49.895},
        playout::Phase{.index = 2, .state = playout::PhaseState::IN_FLIGHT, .readable_at = 52.434},
        playout::Phase{.index = 3, .state = playout::PhaseState::IN_FLIGHT, .readable_at = 60.989}};
    constexpr std::array open{51.802, 54.141, 62.696, 64.};
    auto old = PlanFlipMeter(4, 53.089, source_step, 0., due, phases, open);
    auto prepared = PlanFlipMeter(4, 53.089, source_step, 0., due, phases, open, {}, 51.955, false, true);
    Check(old && !old->ReanchorFirst(53.089 + .05)
              && prepared && prepared->uncapped_tearing && prepared->ReanchorFirst(51.802 + .05)
              && prepared->DisplayAt(0) <= due && prepared->DisplayAt(3) >= open[2],
          "quote a prepared uncapped first frame with room for the physical entry and keep the original B");
    auto unavailable = open;
    unavailable[2] = 66.;
    Check(!PlanFlipMeter(4, 53.089, source_step, 0., due, phases, unavailable, {}, 51.955, false, true)
              && !PlanFlipMeter(4, 53.089, source_step, 0., 68.05, phases, open, {}, 51.955, false, true),
          "a late third image or an earlier competing B independently prevents quoting a full batch");
  }
  {
    const FlipMeterPlan plan{.outputs = 4, .batch_ms = 26.410112f, .first_display = 52.563,
                             .base_due = 72.371, .uncapped_tearing = true};
    constexpr std::array images{
        playout::Phase{.index = 2, .state = playout::PhaseState::READABLE, .readable_at = 53.03,
                      .tail_ms = 2.21, .submit_tail_ms = .33, .call_to_scan_ms = 2.08, .physical_submit_ms = .20},
        playout::Phase{.index = 3, .state = playout::PhaseState::IN_FLIGHT, .readable_at = 61.71,
                      .tail_ms = 2.4, .submit_tail_ms = .37, .call_to_scan_ms = 2.18, .physical_submit_ms = .20}};
    FlipMeterHandoff handoff{.now = 53.04, .call_floor = 0., .base_due = 72.371, .base_tail = 3.35,
                            .base_call_floor = 0., .base_call_tail = 2.3, .wake_tail_ms = .10,
                            .image_copy = {.gpu_copy_ms = 1., .display_ms = .2},
                            .base_copy = {.record_ms = .45, .gpu_copy_ms = 2.05, .display_ms = .85}};
    std::optional<double> latest;
    const auto i2 = ContinueFlipMeter(plan, 2, handoff, images, nullptr, &latest);
    Check(i2 && i2->action == playout::Action::IMAGE && i2->call_at && *i2->call_at > 58.64
              && *i2->call_at < 58.69 && latest && *latest > *i2->call_at,
          "do not turn a ready second frame into an immediate flip on the uncapped driver batch");
    auto mixed_composition = images;
    mixed_composition.front().call_to_scan_ms = 11.16;
    const auto no_compositor_tail = ContinueFlipMeter(plan, 2, handoff, mixed_composition);
    Check(no_compositor_tail && no_compositor_tail->call_at == i2->call_at,
          "ordinary display tail cannot move the offer of a prepared driver picture");
    handoff.now = 59.40;
    const auto after_wake = ContinueFlipMeter(plan, 2, handoff, images, nullptr, &latest);
    Check(after_wake && after_wake->call_at && *after_wake->call_at >= 59.40 && latest && *latest > *after_wake->call_at,
          "a miss of the soft source target must not reset a physically feasible batch");
    handoff.now = 53.04;
    handoff.base_due = 60.4;
    Check(!ContinueFlipMeter(plan, 2, handoff, images, nullptr, &latest),
          "a later image not expected before an actually competing B cannot consume B's turn");
    auto earlier_images = images;
    earlier_images[1].state = playout::PhaseState::READABLE;
    earlier_images[1].readable_at = 53.04;
    const auto early = ContinueFlipMeter(plan, 2, handoff, earlier_images, nullptr, &latest);
    Check(early && early->call_at && *early->call_at < 58.64 && *early->call_at >= handoff.now
              && latest && *latest > *early->call_at,
          "a tighter B keeps the same hardware batch when the real earlier image can fit");
    handoff.now = 63.10;
    handoff.base_due = 72.371;
    handoff.base_copy.record_ms = 0.;
    handoff.base_copy.submit_ms = handoff.base_call_tail = .2;
    handoff.prepared_copy_ready_at = handoff.now;
    const auto base = ContinueFlipMeter(plan, 4, handoff, {}, nullptr, &latest);
    Check(base && base->action == playout::Action::BASE && base->call_at && *base->call_at > 72.06
              && latest && *latest > *base->call_at,
          "a prepared terminal B must not erase the last interval of an uncapped batch");
    handoff.base_due = 67.;
    const auto earlier_base = ContinueFlipMeter(plan, 4, handoff, {});
    Check(earlier_base && earlier_base->call_at && *earlier_base->call_at < 66.9
              && earlier_base->display_at && *earlier_base->display_at == 67.,
          "the same terminal B can advance when a newly ready successor narrows its time");

    playout::Phase last{.index = 3, .state = playout::PhaseState::READABLE, .readable_at = 66.,
                       .copy_enqueued = true, .call_to_scan_ms = 6., .physical_submit_ms = .2};
    handoff.now = 66.;
    handoff.base_due = 72.2;
    handoff.base_call_tail = 1.;
    handoff.base_copy = {.record_ms = .15, .gpu_copy_ms = 2., .display_ms = 1.};
    handoff.prepared_copy_ready_at = 71.;
    Check(!ContinueFlipMeter(plan, 3, handoff, std::span(&last, 1)),
          "an unretired image copy cannot leave its serial GPU work for the same terminal B");
    last.copy_retired = true;
    handoff.prepared_copy_ready_at = handoff.now;
    Check(ContinueFlipMeter(plan, 3, handoff, std::span(&last, 1)).has_value(),
          "a retired copy leaves no duplicate GPU charge when B still fits");
    last.copy_enqueued = last.copy_retired = false;
    handoff.image_copy.gpu_copy_ms = 1.;
    handoff.prepared_copy_ready_at.reset();
    handoff.copy_queue_ready_at = 69.;
    Check(!ContinueFlipMeter(plan, 3, handoff, std::span(&last, 1)),
          "the last accepted image can still owe its predecessors' serial queue work");
    handoff.copy_queue_ready_at = handoff.now;
    Check(ContinueFlipMeter(plan, 3, handoff, std::span(&last, 1)).has_value(),
          "observation of that exact retirement removes old queue work within the same batch");
  }
  {
    // Stray source 1620: a completed B was switched back to software even
    // though this batch still owed it and the original B window was open.
    const FlipMeterPlan plan{.outputs = 4, .batch_ms = 23.468843f, .first_display = 52.138,
                             .base_due = 69.740, .uncapped_tearing = true};
    FlipMeterHandoff handoff{.now = 65.268, .call_floor = 0., .base_due = 69.740, .base_tail = 5.2,
                             .base_call_floor = 0., .base_call_tail = 5.2,
                             .base_copy = {.submit_ms = .169, .display_ms = 3.48},
                             .prepared_copy_ready_at = 64.681};
    std::optional<double> latest;
    const auto owed = ContinueFlipMeter(plan, 4, handoff, {}, nullptr, &latest);
    Check(owed && owed->action == playout::Action::BASE && owed->call_at == handoff.now
              && latest && *latest > handoff.now,
          "the software display estimate cannot reset a retired original B with physical time left");
    handoff.prepared_copy_ready_at = 69.741;
    Check(!ContinueFlipMeter(plan, 4, handoff, {}), "true remaining B copy work must fit the same frozen deadline");
    handoff.prepared_copy_ready_at = 64.681;
    handoff.now = 69.60;
    Check(!ContinueFlipMeter(plan, 4, handoff, {}), "a completed B does not make a missed native deadline feasible");
  }
  CheckDriverGrants();
  {
    using namespace playout;
    constexpr double p = 1000. / 116., scan = 1000. / 120.;
    const PresentationWork work{.record_ms = .2, .gpu_copy_ms = .4, .submit_ms = .15, .after_receipt_ms = .3};
    const Source source{1, 2, 1605, 6};
    Group group{.source = source, .base_at = 43., .step_ms = p, .multiplier = 4};
    const Phase i3{.index = 3, .state = PhaseState::READABLE, .readable_at = 21.};
    const Opportunity opportunity{.display_at = 29., .writable_at = 21.};
    DriverReturnBudget grants{.period_ms = p, .last_return = 20., .image = work, .base = work};
    Observation obs{.source = source, .now = 21., .opportunities = {&opportunity, 1},
                    .phases = {&i3, 1}, .last_phase = 2, .base_ready = true, .driver_output = grants};
    const auto uncoupled = Choose(group, obs);
    Check(uncoupled.action == Action::IMAGE, "the return grants alone leave room for the optional I");
    obs.driver_output->full_scan_ms = scan;
    obs.driver_output->first_scan_at = 36.;
    Check(Choose(group, obs).action == Action::BASE, "Sync1 gives the same B its own full scan after I");
    group.base_at = 46.;
    const auto visible = Choose(group, obs);
    Check(visible.action == Action::IMAGE && visible.display_at == 36. && visible.call_at == uncoupled.call_at,
          "Sync1 schedules distinct scans without adding another native wait to the FRL grant");
    obs.successor_base_at = 52.;
    Check(Choose(group, obs).action == Action::BASE, "Sync1 preserves the confirmed following source");
  }
  {
    namespace vfg = renodx::addons::dlss5::temporal_backend::standalone_vfg;
    using namespace std::chrono_literals;
    const auto period = std::chrono::round<vfg::Clock::duration>(std::chrono::duration<double>(1. / 116));
    const auto initial = vfg::Clock::now();
    {
      const auto scan = vfg::PhysicalReturnCadence::Period(120);
      vfg::PhysicalReturnCadence clock;
      auto last = initial;
      for (uint32_t i = 0; i < 8; ++i) {
        const auto next = last + scan;
        clock.Observe(116, last, last + (i % 2 ? 6100us : 700us), next, i % 3, true, scan);
        last = next;
      }
      Check(!clock.OutputFps() && clock.ReadyForFlipMeter(116),
            "ordinary 120-Hz synchronized returns must not claim an unbound 116-FPS profile");
      Check(vfg::PhysicalReturnCadence::Tolerance(vfg::PhysicalReturnCadence::Period(60), scan) == vfg::Clock::duration{},
            "indistinguishable synchronized return periods are not positive FRL evidence");
      for (uint32_t i = 0; i < 8; ++i) {
        const auto next = last + period + (i % 2 ? 65us : -45us);
        clock.Observe(116, last, last + (i % 2 ? 6100us : 700us), next, i % 3, true, scan);
        last = next;
      }
      Check(clock.OutputFps() == 116 && clock.ObservedGrantLateness() == 65us,
            "actual synchronized B and I returns with measured holds should share the external cadence");
      Check(clock.Observe(116, last, last + 600us, last + period + 65us, 0, true, scan) == 65us,
            "the synchronized path must only charge the work left after the native grant");
    }
    {
      vfg::PhysicalPresentHistory history;
      constexpr uint64_t first = (1ull << 32) | 116, resumed = (3ull << 32) | 116;
      history.Record(initial, 101, 0, {}, 0, initial + 4ms, first);
      history.Record(initial + 9ms, 102, 1, {}, 0, initial + 12ms, resumed);
      const auto* old = history.Match(101, initial + 5ms, initial + 13ms);
      const auto* current = history.Match(102, initial + 13ms, initial + 14ms);
      Check(old && current && !old->InDriverClock(resumed) && current->InDriverClock(resumed)
            && history.Earliest(2) == initial + 1s, "late same-rate receipt retrained another driver generation or erased calls");
    }
    {
      vfg::PhysicalReturnCadence clock;
      Check(clock.ReadyForFlipMeter(0) && !clock.ReadyForFlipMeter(116),
            "VFG treated a configured but unverified profile as either no limiter or an active one");
      auto last = initial;
      for (const bool learn : {false, true}) {
        for (uint32_t i = 0; i < 6; ++i) {
          const auto next = last + period;
          clock.Observe(116, last, last + (i % 2 ? 6100us : 700us), next, i % 3, learn);
          last = next;
        }
        Check(clock.ReadyForFlipMeter(116) == learn && (clock.OutputFps() == 116) == learn,
              "VFG confirmed an external cap from its own flip meter instead of separate native evidence");
      }
      for (uint32_t i = 0; i < 2; ++i) {
        clock.Observe(116, last, last + 1ms, last + 3ms, i, false);
        last += 3ms;
      }
      Check(!clock.ReadyForFlipMeter(116) && clock.OutputFps() == 0,
            "VFG combined flip pacing held an invalid external clock instead of returning to ordinary observation");
      for (uint32_t i = 0; i < 2; ++i) {
        clock.Observe(116, last, last + 1ms, last + 3ms, i);
        last += 3ms;
      }
      Check(clock.ReadyForFlipMeter(116) && clock.OutputFps() == 0,
            "VFG continued suppressing flip metering when this profile was observed not throttling");
    }
    {
      vfg::PhysicalReturnCadence clock;
      auto last = initial;
      for (const unsigned phase : {0u, 1u}) {
        clock.Observe(240, last, last + 9ms, last + 9100us, phase);
        last += 9100us;
      }
      Check(clock.ReadyForFlipMeter(240) && clock.OutputFps() == 0,
            "VFG treated a nonbinding profile at this native source cadence as a permanent metering barrier");
    }
    for (auto hint : {0u, 70u, 116u}) {
      auto last = initial;
      vfg::PhysicalReturnCadence clock;
      for (uint32_t i = 0; i < 8; ++i) {
        const auto next = last + period;
        clock.Observe(hint, last, next - 150us, next, i % 3);
        last = next;
      }
      Check(!clock.OutputFps(), "ordinary coincident returns acquired a physical meter");
      for (uint32_t i = 0; i < 6; ++i) {
        const auto next = last + period;
        clock.Observe(hint, last, last + (i % 2 ? 6100us : 700us), next, i % 3);
        last = next;
      }
      Check(clock.OutputFps() == (hint == 116 ? 116u : 0u), "unattributed or mismatched rate acquired");
      if (hint != 116) continue;
      const auto next = last + period + 90us;
      Check(clock.Observe(hint, last, last + 500us, next, 1) == 90us, "double charged driver-owned wait");
      last = next;
      Check(clock.Observe(hint, last, last + 14ms, last + 17ms, 1) == 3ms, "erased a genuine late workload");
      last += 17ms;
      // The DRS hint may still be set when its limiter stops acting. Feed
      // actual proposed entry times back to the same production recognizer.
      const playout::PresentationWork work{.submit_ms = .15};
      playout::DriverReturnBudget grants{.period_ms = 1000. / hint, .wake_tail_ms = .19};
      for (uint32_t i = 0; i < 2; ++i) {
        const auto entry = last + vfg::TimeAt(grants.Project(work, 0., 0., 0.).submit_at).time_since_epoch() + 190us;
        const auto early = entry + 150us;
        clock.Observe(hint, last, entry, early, i);
        last = early;
      }
      Check(!clock.OutputFps() && clock.ObservedGrantLateness() == vfg::Clock::duration{},
            "entry placement or an old grant observation survived withdrawal of the real limiter");
    }
  }
  CheckContinuous();
  CheckDisplayOpportunities();
  CheckContinuousCap();
  CheckBudgetTransitions();
  CheckRollingPhysicalLimit();
  CheckNaturallyPaidSourceBudget();
}

}  // namespace standalone_vfg_pacing_cases
