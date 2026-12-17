/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../temporal/standalone_xefg_pacing_policy.hpp"

namespace standalone_xefg_pacing_cases {

template <typename Check>
void Run(Check check) {
  using renodx::addons::dlss5::temporal_backend::standalone_xefg_output::PacingPolicy;
  PacingPolicy policy;
  const auto start_stable = [&]() {
    policy.Reset();
    policy.ObserveSource(100, true);
    policy.ObserveSource(200, true);
    policy.ObserveSource(300, true);
  };

  check(policy.Assign(99).source_entry == 0, "pacing needs an observed source");
  policy.ObserveSource(100, true);
  check(policy.Assign(101).step == 0, "pacing starts without a measured cadence");
  policy.ObserveSource(200, true);
  const auto warming = policy.Assign(201);
  check(warming.source_entry == 200 && warming.step == 0 && policy.Schedule(warming, 0, 201, true) == 201,
        "pacing passes through while cadence settles");

  policy.Reset();
  policy.ObserveSource(100, true);
  policy.ObserveSource(300, true, 100);
  policy.ObserveSource(550, true, 150);
  const auto pressured = policy.Assign(555);
  check(policy.Period(550) == 100 && pressured.source_entry == 550 && pressured.step == 50,
        "known snapshot waits preserve the measured render cadence and the true application stamp");

  start_stable();
  const auto first = policy.Assign(330);
  policy.ObserveSource(300, true);
  policy.ObserveSource(299, true);
  policy.Returned(first.batch, 392);
  policy.ObserveSource(400, true);
  const auto second = policy.Assign(410);
  check(first.batch != 0 && first.batch == second.batch && first.source_entry == 300 && second.source_entry == 300 &&
            first.position == 0 && second.position == 1 && first.step == 50 && second.step == 50,
        "a short return-to-arrival gap retains the original source across a newer app stamp");
  check(policy.Schedule(first, 370, 393, true) == 393 && policy.BatchBase() == 370,
        "the first slot freezes the app GPU base");
  policy.OnSent(394, true, false);
  check(policy.Schedule(second, 408, 411, true) == 420 && policy.BatchBase() == 370,
        "the second slot uses the same base even when given a different GPU stamp");
  check(policy.Schedule(second, 0, 412, false) == 412 && policy.BatchBase() == 370,
        "cancel removes the hold and preserves the batch's frozen base");
  policy.OnSent(412, true, false);
  policy.Returned(second.batch, 413);
  const auto third = policy.Assign(414);
  check(third.batch == first.batch + 1 && third.position == 0 && third.source_entry == 400,
        "a third arrival starts a new burst and consumes the previously unused source");

  start_stable();
  const auto scoped_head = policy.Assign(301, 300);
  policy.Returned(scoped_head.batch, 303);
  policy.ObserveSource(400, true);
  const auto wide_follower = policy.Assign(410);
  policy.Returned(wide_follower.batch, 411);
  const auto next_scoped = policy.Assign(412, 400);
  check(scoped_head.batch != 0 && wide_follower.batch == scoped_head.batch && wide_follower.position == 1 &&
            wide_follower.source_entry == 300 && wide_follower.step == scoped_head.step,
        "a delayed unscoped follower keeps the owned source after a new app stamp");
  check(next_scoped.batch == scoped_head.batch + 1 && next_scoped.source_entry == 400 && next_scoped.position == 0,
        "the scoped callback starts its own batch instead of following the nearby callback");

  start_stable();
  const auto lone_scoped = policy.Assign(301, 300);
  policy.Returned(lone_scoped.batch, 390);
  policy.ObserveSource(400, true);
  const auto close_scoped = policy.Assign(401, 400);
  check(close_scoped.batch == lone_scoped.batch + 1 && close_scoped.source_entry == 400 && close_scoped.position == 0,
        "an exact newer stamp opens a new batch even within the ordinary split");
  check(policy.Assign(402, 399).batch == 0, "an unmatched scoped stamp cannot claim a slot");
  const auto inline_follower = policy.Assign(403, 400);
  check(inline_follower.batch == close_scoped.batch && inline_follower.position == 1 && inline_follower.source_entry == 400,
        "two callbacks in the same scope share the batch and source stamp");
  check(policy.Assign(404, 400).batch == 0, "a third callback in the same scope is unpaced");

  start_stable();
  const auto expired_owner = policy.Assign(301, 300);
  policy.ObserveSource(400, true);
  policy.ObserveSource(500, true);
  check(policy.Assign(500).batch == 0, "an owned batch expires at two base periods");
  const auto after_expiry = policy.Assign(501, 500);
  check(after_expiry.batch == expired_owner.batch + 1 && after_expiry.source_entry == 500 && after_expiry.position == 0,
        "an expired unscoped callback leaves the next exact stamp available");

  start_stable();
  const auto short_batch = policy.Assign(301);
  policy.Returned(short_batch.batch, 315);
  policy.ObserveSource(400, true);
  const auto after_gap = policy.Assign(401);
  check(after_gap.batch == short_batch.batch + 1 && after_gap.position == 0 && after_gap.source_entry == 400,
        "a gap beyond three quarters of a base period opens a fresh batch");
  policy.Returned(after_gap.batch, 402);
  policy.Returned(short_batch.batch, 470);
  policy.ObserveSource(500, true);
  const auto unmatched = policy.Assign(480);
  check(unmatched.batch == after_gap.batch + 1 && unmatched.source_entry == 0,
        "a stale return cannot extend the current batch and no consumed or future source is assigned");
  policy.Returned(unmatched.batch, 481);
  const auto unmatched_second = policy.Assign(501);
  check(unmatched_second.batch == unmatched.batch && unmatched_second.position == 1 && unmatched_second.source_entry == 0,
        "a newer source does not stamp the second slot of an unmatched batch");
  check(policy.Schedule(unmatched_second, 0, 501, true) == 501 && policy.BatchBase() == 0,
        "an unmatched batch drains without a timing target");
  check(policy.Assign(502).source_entry == 500, "the next batch can claim the now-current unused source");

  start_stable();
  check(policy.Assign(500).source_entry == 0, "an old unused stamp expires after a source stall");

  start_stable();
  const auto measured = policy.Assign(301);
  policy.Returned(measured.batch, 303);
  const auto measured_second = policy.Assign(304);
  check(policy.Schedule(measured, 320, 322, true) == 322 && policy.BatchBase() == 320,
        "the first measured batch anchors on GPU time");
  policy.OnSent(322, true, false);
  check(policy.Schedule(measured_second, 0, 323, true) == 370, "a missing second stamp leaves the measured base intact");
  policy.OnSent(370, true, false);
  policy.ObserveSource(400, true);
  const auto fallback = policy.Assign(402);
  policy.Returned(fallback.batch, 403);
  const auto fallback_second = policy.Assign(405);
  check(policy.Schedule(fallback, 0, 425, true) == 425 && policy.BatchBase() == 420,
        "a missing GPU stamp uses the CPU stamp plus the observed GPU offset");
  policy.OnSent(425, true, false);
  check(policy.Schedule(fallback_second, 430, 435, true) == 470 && policy.BatchBase() == 420,
        "a late GPU stamp does not move a batch already anchored by fallback");
  policy.OnSent(470, true, false);
  policy.ObserveSource(500, true);
  const auto jittered = policy.Assign(502);
  check(policy.Schedule(jittered, 535, 540, true) == 540 && policy.BatchBase() == 528,
        "small GPU stamp jitter adjusts the phase without inheriting physical send time");

  start_stable();
  policy.ObserveSource(600, true);
  check(policy.Assign(601).step == 0, "one hitch does not schedule a large hold");
  policy.ObserveSource(700, true);
  check(policy.Assign(701).step == 50, "the established cadence survives one hitch");
  policy.ObserveSource(850, true);
  check(policy.Assign(851).step == 0, "the first changed interval is unpaced");
  policy.ObserveSource(1000, true);
  check(policy.Assign(1001).step == 75, "two similar changed intervals establish the new half period");
  policy.ObserveSource(1150, false);
  check(policy.Assign(1151).source_entry == 0, "leaving 2x clears all source slots");
  policy.ObserveSource(1250, true);
  check(policy.Assign(1251).step == 0, "returning to 2x learns cadence afresh");

  start_stable();
  const auto drain_first = policy.Assign(301);
  policy.Returned(drain_first.batch, 301);
  const auto drain_second = policy.Assign(302);
  check(policy.Schedule(drain_first, 315, 316, true) == 316, "a queue can reach its first hold normally");
  policy.OnSent(316, true, false);
  check(policy.Schedule(drain_second, 315, 320, true) == 365, "the second slot has an outstanding hold");
  check(policy.Schedule(drain_second, 315, 321, false) == 321, "drain cancels an outstanding hold");
  policy.OnSent(321, true, false);
  policy.ObserveSource(400, true);
  const auto resumed_first = policy.Assign(401);
  policy.Returned(resumed_first.batch, 401);
  const auto resumed_second = policy.Assign(402);
  check(policy.Schedule(resumed_first, 410, 411, true) == 411, "the next batch resumes after drain");
  policy.OnSent(411, true, false);
  check(policy.Schedule(resumed_second, 410, 412, true) == 461, "drain leaves no timing debt");

  start_stable();
  const auto blocked_first = policy.Assign(301);
  policy.Returned(blocked_first.batch, 301);
  const auto blocked_second = policy.Assign(302);
  check(policy.Schedule(blocked_first, 310, 311, true) == 311, "the first output can attempt a physical Present");
  policy.OnSent(311, false, true);
  check(policy.Schedule(blocked_first, 310, 312, true) == 312, "a rejected head can retry immediately during catch-up");
  policy.OnSent(312, false, false);
  check(policy.Schedule(blocked_first, 310, 313, true) == 313, "catch-up is retained across a rejected retry");
  policy.OnSent(313, true, false);
  check(policy.Schedule(blocked_second, 310, 314, true) == 360, "an accepted retry restores normal pacing");

  start_stable();
  const auto late_first = policy.Assign(301);
  policy.Returned(late_first.batch, 301);
  const auto late_second = policy.Assign(302);
  check(policy.Schedule(late_first, 310, 350, true) == 350, "a late first slot goes out immediately");
  policy.OnSent(350, true, false);
  check(policy.Schedule(late_second, 310, 351, true) == 375, "the next scheduled flip leaves half a slot after a late release");
  check(policy.Schedule(late_second, 310, 351, false) == 351, "capacity pressure removes the spacing after a late release");

  start_stable();
  const auto stalled_first = policy.Assign(301);
  policy.Returned(stalled_first.batch, 301);
  const auto stalled_second = policy.Assign(302);
  check(policy.Schedule(stalled_first, 310, 412, true) == 412, "a source-sized stall goes out immediately");
  policy.OnSent(412, true, false);
  check(policy.Schedule(stalled_second, 310, 413, true) == 413, "a stalled source does not build up more delay");

  using renodx::addons::dlss5::temporal_backend::standalone_xefg_output::ConfirmedOutputPacing;
  ConfirmedOutputPacing three;
  const ConfirmedOutputPacing::Batch triple{.first = 1, .generation = 1, .source_id = 10, .outputs = 3,
                                           .source_entry = 1000, .period = 120};
  const auto triple_first = three.Schedule(triple, 0, 1120, true, false);
  check(triple_first.target == 1140 && triple_first.expires == 1160 && !triple_first.discard,
        "3x anchors its first ready interpolation with half a slot of headroom");
  three.Sent(triple, 0, 1140, true);
  check(three.Schedule(triple, 1, 1142, true, false).target == 1180,
        "3x targets its second confirmed interpolation one third of a base period later");
  three.Sent(triple, 1, 1180, true);
  check(three.Schedule(triple, 2, 1182, true, false).target == 1220,
        "3x places the base at the end of the confirmed period");
  three.Sent(triple, 2, 1226, true);
  const ConfirmedOutputPacing::Batch next_triple{.first = 4, .generation = 1, .source_id = 11, .outputs = 3,
                                                .source_entry = 1120, .period = 120};
  check(three.Schedule(next_triple, 0, 1242, true, false).target == 1260,
        "an accepted B that is a little late does not shift later slot targets");
  check(three.Schedule(next_triple, 0, 1281, true, false).discard,
        "an I that misses its slot is discarded before physical Present");
  check(!three.Schedule(next_triple, 1, 1281, true, false).discard,
        "a later phase can still meet its own deadline after an expired I");

  ConfirmedOutputPacing four;
  const ConfirmedOutputPacing::Batch quadruple{.first = 1, .generation = 2, .source_id = 20, .outputs = 4,
                                              .source_entry = 2000, .period = 121};
  check(four.Schedule(quadruple, 0, 2080, true, false).target == 2095, "4x starts on its first quarter slot");
  four.Sent(quadruple, 0, 2095, true);
  check(four.Schedule(quadruple, 1, 2096, true, false).target == 2125, "4x pays out its second confirmed phase");
  four.Sent(quadruple, 1, 2125, true);
  check(four.Schedule(quadruple, 2, 2126, true, false).target == 2155, "4x pays out its third confirmed phase");
  check(four.Schedule(quadruple, 3, 2126, true, false).target == 2186, "4x preserves the whole-period base target");
  check(four.Schedule(quadruple, 2, 2126, false, true).discard,
        "receive capacity pressure cancels only a known interpolation");
  const auto drained_base = four.Schedule(quadruple, 3, 2127, false, true);
  check(!drained_base.discard && drained_base.target == 2127,
        "backpressure releases the same group's base without a pacing hold");

  ConfirmedOutputPacing waiting;
  check(waiting.Schedule(quadruple, 0, 2010, true, false, false).expires == 2227
            && waiting.Schedule(quadruple, 0, 2080, true, false).target == 2095,
        "the startup wait respects the source budget and lets the ready fence establish the first clock");
  waiting.Sent(quadruple, 0, 2095, true);
  const auto midpoint = waiting.Schedule(quadruple, 1, 2145, true, false);
  check(!midpoint.discard && midpoint.target == 2145 && midpoint.expires == 2155,
        "a ready midpoint can use room before the later slot and original base target");
  waiting.Sent(quadruple, 1, 2145, true);
  check(waiting.Schedule(quadruple, 2, 2172, true, false, false).discard
            && waiting.Schedule(quadruple, 3, 2172, true, false).target == 2186,
        "the late interpolation cannot consume the reserved room before B");
  waiting.Sent(quadruple, 3, 2215, true);
  const ConfirmedOutputPacing::Batch after_late_base{.first = 5, .generation = 2, .source_id = 21, .outputs = 4,
                                                     .source_entry = 2121, .period = 121};
  const auto following = waiting.Schedule(after_late_base, 1, 2216, true, false, false);
  check(following.target == 2246 && following.expires == 2276,
        "the next source keeps the planned clock after a late real B submission");

  ConfirmedOutputPacing old;
  check(old.Schedule(triple, 0, 1300, true, false).discard, "an old source cannot extend its playout budget");
  const auto old_base = old.Schedule(triple, 2, 1301, true, false);
  check(!old_base.discard && old_base.target == 1301, "the old base remains eligible for immediate submission");
  const auto unknown = old.Schedule({}, 0, 1302, true, true);
  check(!unknown.discard && unknown.target == 1302, "an anonymous callback is never discarded as an I");

  using renodx::addons::dlss5::temporal_backend::standalone_xefg_output::WaitForPacingTarget;
  constexpr std::int64_t frequency = 10'000'000;
  constexpr std::int64_t target = 1'010'000;
  constexpr std::int64_t expires = target + 1500;
  std::int64_t now = target - 10000;
  std::int64_t alarm = 0;
  const auto clock = [&] { return now; };
  const auto oversleep = [&](std::int64_t wake) {
    alarm = wake;
    now = wake + 3500;
    return true;
  };
  const auto pause = [&] {
    now += 50;
    return true;
  };
  check(WaitForPacingTarget(target, expires, frequency, clock, oversleep, pause)
            && alarm == target - 5000 && now == target && now <= expires,
        "a late timer wake can still issue an on-time interpolation without moving its target or deadline");

  now = target - 10000;
  check(WaitForPacingTarget(target, 0, frequency, clock, oversleep, pause)
            && alarm == target && now == target + 3500,
        "a base or legacy output still arms its existing target");
  now = target - 10000;
  check(WaitForPacingTarget(target, target + 7000, frequency, clock, oversleep, pause)
            && alarm == target && now == target + 3500,
        "an interpolation with ample slack still waits only on the timer");

  now = target - 3500;
  alarm = 0;
  check(!WaitForPacingTarget(target, expires, frequency, clock, oversleep, [] { return false; })
            && alarm == 0 && now == target - 3500,
        "cancellation during the short active wait releases the worker");
  now = target - 10000;
  check(!WaitForPacingTarget(target, expires, frequency, clock, [](std::int64_t) { return false; }, pause)
            && now == target - 10000,
        "a cancelled timer wait never enters the active wait");
}

}  // namespace standalone_xefg_pacing_cases
