/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <iostream>
#include <array>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <string_view>

#include "../temporal/reflex_motion.hpp"
#include "../temporal/standalone_xefg_present_adapter.hpp"
#include "d3d12_test_gpu.hpp"
#include "standalone_xefg_owner_cases.hpp"
#include "standalone_xefg_pacing_cases.hpp"
#include "standalone_xefg_handoff_cases.hpp"
#include "standalone_xefg_direct_cases.hpp"
#include "standalone_xefg_relay_lifetime_cases.hpp"
#include "standalone_xefg_sdk_relay_cases.hpp"
#include "standalone_xefg_selection_cases.hpp"
#include "xefg_streamline_provider_cases.hpp"
#include "xefg_staged_seal_cases.hpp"

int main(int argc, char** argv) {
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "Standalone XeFG fixture mode: DEV\n";
#else
  std::cout << "Standalone XeFG fixture mode: ordinary\n";
#endif
  unsigned checks = 0, failures = 0;
  const auto check = [&](bool passed, std::string_view message) {
    ++checks;
    if (!passed) {
      ++failures;
      std::cerr << "FAIL standalone XeFG: " << message << '\n';
    }
  };
  namespace compatibility = renodx::addons::dlss5::temporal_backend::standalone_xefg::compatibility;
  const auto compatibility_begin = failures;
  constexpr std::array<uint8_t, 3> bytes{'a', 'b', 'c'};
  check(compatibility::MatchesHash(bytes, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"),
        "the compatibility fingerprint matches known SHA-256 bytes");
  check(!compatibility::MatchesHash(bytes, compatibility::XEFG_IMAGE.sha256),
        "a different file cannot satisfy the locked XeFG fingerprint");
  if (failures == compatibility_begin) {
    std::cout << "PASS standalone XeFG locked image fingerprints evidence=CPU\n";
  }
  using renodx::addons::dlss5::temporal_backend::InputProgress;
  using renodx::addons::dlss5::temporal_backend::WindowInput;
  const auto input_begin = failures;
  {
    using Lead = InputProgress::Lead;
    using Schedule = InputProgress::Schedule;
    using namespace std::chrono_literals;
    InputProgress serial{.started = 4, .completed = 4, .submitted = 4};
    serial.Measure(4);
    check(serial.lead == Lead::SERIAL, "a stalled producer does not repeat the trial on every poll");
    serial.ObservePing();
    check(serial.Submit(5), "a serialized producer keeps PCL statistics");
    check(!serial.Restart(5, 53ms, 55ms, 25ms) && !serial.Restart(6, 4ms, 25ms, 55ms)
              && !serial.Restart(7, 5ms, 25ms, 25ms) && serial.lead == Lead::SERIAL,
          "the trial's own delay and a steady serialized interval cannot trigger a new trial");
    check(serial.Restart(8, 130ms, 132ms, 25ms) && serial.lead == Lead::UNKNOWN,
          "a loading stall invalidates a menu's observation before another poll");
    serial.Measure(9);
    serial.ObserveInput();
    check(serial.lead == Lead::UNKNOWN, "an input after a stalled menu trial permits a new measurement");
    check(serial.PollBudget(5ms, 21ms, Schedule::REFLEX) == 23ms
              && serial.PollBudget(10ms, 7ms, Schedule::REFLEX) == 14ms
              && serial.PollBudget(1ms, 7ms, Schedule::REFLEX) == 6ms,
          "input-triggered measurement always leaves dispatch time in the current interval");
    serial.Measure(10);
    serial.ObserveInput();
    check(serial.lead == Lead::SERIAL, "a genuinely serialized game cannot be probed again on every input");
    InputProgress split{.started = 5, .completed = 4, .submitted = 4};
    split.Measure(4);
    check(split.lead == Lead::OVERLAP, "a long Sleep proves overlap without repeating a full trial or assuming a queued source");
    check(split.PollBudget(14ms, 27ms, Schedule::NATIVE_HANDOFF) == 34ms
              && split.PollBudget(14ms, 27ms, Schedule::REFLEX) == 34ms
              && split.PollBudget(14ms, 27ms, Schedule::SOURCE_LIMITER) == 27ms
              && split.PollBudget(14ms, 1ms, Schedule::NATIVE_HANDOFF) == 2ms,
          "both Reflex schedules can use proven overlap without extending a source limiter");
    check(split.PollBudget(17ms, 1ms, Schedule::REFLEX, 13ms, 17ms) == 14ms
              && split.PollBudget(14ms, 3ms, Schedule::REFLEX, 5ms, 18ms) == 12500us
              && split.PollBudget(14ms, 3ms, Schedule::REFLEX, 5ms, 8ms) == 6ms,
          "independent post-submit time can replace a short Sleep within both observed periods");
    check(split.PollBudget(14ms, 1ms, Schedule::NATIVE_HANDOFF, 9ms, 15ms) == 2ms
              && split.PollBudget(14ms, 1ms, Schedule::SOURCE_LIMITER, 9ms, 15ms) == 1ms
              && split.PollBudget(14ms, 1ms, Schedule::REFLEX, 14ms, 15ms) == 2ms
              && split.PollBudget(14ms, 1ms, Schedule::REFLEX, 9ms, 0ms) == 2ms,
          "only a measured submit boundary inside a split private Reflex interval can extend the poll");
    InputProgress retry_clock{.completed = 10};
    const auto start = InputProgress::Clock::time_point{} + 2ms;
    retry_clock.Submit(10, start);
    retry_clock.Submit(9);
    check(retry_clock.submit_start == start, "a late older submission preserves the latest sample");
    retry_clock.Submit(11);
    check(retry_clock.submit_start == InputProgress::Clock::time_point{},
          "submission without a matching early wake cannot lend time from the previous source");
    split.completed = 5;
    split.Measure(4);
    split.ObservePing();
    check(split.lead == Lead::CURRENT && !split.Submit(4) && !split.Submit(5) && split.Submit(6),
          "an old or already started split frame cannot take a newly arrived ping");
    check(split.PollBudget(2ms, 24ms, Schedule::REFLEX) == 23ms && split.PollBudget(1ms, 7ms, Schedule::REFLEX) == 6ms,
          "fast producers leave room for dispatch before the following wake");
    check(split.PollBudget(8ms, 18ms, Schedule::REFLEX) == 22ms
              && split.PollBudget(8ms, 18ms, Schedule::SOURCE_LIMITER) == 18ms
              && split.PollBudget(21ms, 1ms, Schedule::REFLEX) == 2ms,
          "partial overlap only borrows from observed idle time and never consumes the full work interval");
    InputProgress queued{.started = 5, .completed = 5, .submitted = 5};
    queued.Measure(4);
    queued.ObservePing();
    check(queued.lead == Lead::NEXT && !queued.Submit(6) && queued.Submit(7) && !queued.Submit(8),
          "independent submission shifts the target by one even between submit and the next Sleep");
    check(queued.PollBudget(8ms, 18ms, Schedule::REFLEX) == 22ms
              && queued.PollBudget(8ms, 18ms, Schedule::SOURCE_LIMITER) == 18ms
              && queued.PollBudget(1ms, 16ms, Schedule::REFLEX) == 14ms,
          "an independent submission can overlap work while preserving the poll reserve");
    InputProgress handoff{.started = 6, .completed = 5, .submitted = 5};
    handoff.ObservePing();
    check(!handoff.TakeStartedPing(6, Schedule::NATIVE_HANDOFF), "a pending Sleep cannot claim a handoff ping");
    handoff.completed = 6;
    check(!handoff.TakeStartedPing(6, Schedule::REFLEX) && !handoff.TakeStartedPing(5, Schedule::NATIVE_HANDOFF)
              && handoff.TakeStartedPing(6, Schedule::NATIVE_HANDOFF) && handoff.submitted == 5
              && !handoff.TakeStartedPing(6, Schedule::NATIVE_HANDOFF) && !handoff.Submit(6),
          "a confirmed native handoff can echo at the matching start exactly once without publishing submission");
    handoff.ObservePing();
    check(!handoff.TakeStartedPing(6, Schedule::NATIVE_HANDOFF) && handoff.Submit(7),
          "an input after wake can still be consumed on its own submission");
    queued.completed = 9;
    queued.ObservePing();
    check(!queued.Submit(9) && !queued.Submit(10) && queued.Submit(11),
          "a ping between wake and submit skips both the started and queued split frames");
    check(queued.Restart(12, 4ms, 25ms, 80ms) && queued.lead == Lead::UNKNOWN,
          "a faster clock after loading can establish its own queue depth");
    using Motion = renodx::addons::dlss5::temporal_backend::InputMotion;
    InputProgress observed{.lead = Lead::CURRENT, .completed = 4};
    observed.ObserveInput();
    auto& motion = observed.motion;
    check(!motion.Pair(5), "raw messages alone do not request motion evidence");
    observed.ObservePing();
    observed.ObserveInput();
    observed.ObserveInput();
    const auto first = motion.Pair(5);
    const auto second = motion.Pair(6);
    check(!motion.Pair(4) && first == 5 && second == 5 && !motion.Pair(7),
          "a burst samples only the first two eligible guides");
    observed.completed = 7;
    observed.ObserveInput();
    motion.Sample(first, 5, 0);
    motion.Sample(second, 6, 0x2400);
    check(motion.Pair(8) == 8 && motion.votes == 1 && observed.Submit(5),
          "a burst three frames later preserves copies in flight without changing a pending ping");
    auto early_burst = observed;
    early_burst.completed = 9;
    early_burst.ObserveInput();
    check(early_burst.motion.Pair(9) == 8 && early_burst.motion.Pair(10) == 10,
          "a second burst before the prior guide is recorded preserves the isolated pair");
    observed.completed = 10;
    observed.ObserveInput();
    const auto adjacent = motion.Pair(11);
    observed.completed = 11;
    observed.ObserveInput();
    motion.Sample(adjacent, 11, 0);
    check(!motion.Pair(12) && motion.votes == 1, "consecutive raw input invalidates an isolated pair");
    auto held = motion;
    held.OnInput(13);
    held.OnInput(14);
    check(!held.Pair(13) && !held.Pair(14) && held.Pair(15) == 14 && held.Pair(16) == 14 && !held.Pair(17),
          "a continuous burst requests the first two sources after release, not a pair per update");
    auto completed_stop = held;
    completed_stop.OnInput(17);
    check(completed_stop.Pair(16) == 14 && completed_stop.Pair(17) == 17,
          "early wake for new input preserves the last completed quiet source until it is recorded");
    auto resumed = held;
    resumed.OnInput(16);
    check(resumed.Pair(16) == 16 && resumed.Pair(15) == 0, "resuming input interrupts the old release pair");
    auto background = held;
    background.Sample(background.Pair(15), 15, 0);
    background.Sample(background.Pair(16), 16, 0x2400);
    check(background.votes == 1, "new background motion after rest cannot vote for an input offset");
    held.Sample(held.Pair(16), 16, 0);
    held.Sample(held.Pair(15), 15, 0x2400);
    check(held.votes == 2, "queued motion stops on the second quiet source, including reverse retirement");
    auto acceleration = motion;
    acceleration.votes = 0;
    for (const uint64_t source : {30u, 40u}) {
      acceleration.OnInput(source);
      acceleration.Sample(acceleration.Pair(source), source, 12, Motion::Metric::COLOR);
      acceleration.OnInput(source + 1);
      acceleration.Sample(acceleration.Pair(source + 1), source + 1, 85, Motion::Metric::COLOR);
      acceleration.Sample(acceleration.Pair(source + 2), source + 2, 10, Motion::Metric::COLOR);
      acceleration.Sample(acceleration.Pair(source + 3), source + 3, 8, Motion::Metric::COLOR);
    }
    check(!acceleration.votes, "acceleration with adjacent updates followed by rest does not delay future probes");
    observed.completed = 15;
    observed.ObserveInput();
    motion.Sample(motion.Pair(17), 17, 0x2400);
    check(motion.votes == 1, "a missing first guide cannot confirm a lag");
    observed.completed = 20;
    observed.ObserveInput();
    motion.Sample(motion.Pair(21), 21, 0x1800);
    motion.Sample(motion.Pair(22), 22, 0x2000);
    observed.ObservePing();
    check(observed.lead == Lead::CURRENT && !observed.Submit(21) && observed.Submit(22),
          "two delayed motion pairs move only future pings without changing scheduling");
    observed.completed = 25;
    observed.ObserveInput();
    check(!motion.Pair(26), "a resolved split pump stops recording guides");
    check(observed.Restart(26, 89ms, 92ms, 24ms) && !motion.votes,
          "a load discards the old sampling phase");
    motion.Sample(24, 24, 0);
    motion.Sample(24, 25, 0x2400);
    check(!motion.votes, "a prior cadence cannot supply delayed evidence after a restart");
    for (const uint64_t seq : {31, 38}) {
      observed.completed = seq - 1;
      observed.ObserveInput();
      motion.Sample(motion.Pair(seq), seq, 0x2400);
      motion.Sample(motion.Pair(seq + 1), seq + 1, 0);
    }
    observed.ObservePing();
    check(motion.votes == -2 && observed.Submit(38), "confirmed current motion preserves the original assignment");
    InputProgress same_thread{.started = 4, .submitted = 3};
    same_thread.ObservePing();
    same_thread.ObserveInput();
    check(same_thread.motion.Pair(4) == 4 && same_thread.Submit(4),
          "a same-thread pump can supply motion evidence without scheduling another wait");
    Motion small_pan;
    small_pan.Sample(4, 4, 0);
    small_pan.Sample(4, 5, 0x13ff);
    small_pan.Sample(9, 9, 0x1001);
    small_pan.Sample(9, 10, 0x1800);
    check(!small_pan.votes, "weak or continuous movement does not vote");
    small_pan.Sample(13, 13, 0x0c00);
    small_pan.Sample(13, 14, 0x1400);
    small_pan.Sample(18, 18, 0);
    small_pan.Sample(18, 19, 0x1800);
    check(small_pan.votes == 2, "distinct small pans from rest can reveal queued simulation");
    Motion flat;
    flat.Sample(3, 3, 1, Motion::Metric::COLOR);
    flat.Sample(3, 4, 5, Motion::Metric::COLOR, 0x1800);
    check(!flat.votes, "a missing guide cannot be interpreted as a stationary camera");
    flat.Sample(6, 6, 1, Motion::Metric::COLOR, 0);
    flat.Sample(6, 7, 5, Motion::Metric::COLOR, 0x1800);
    check(flat.votes == 1, "a pan over a flat surface can use the two matching motion guides");
    flat.Sample(9, 10, 16, Motion::Metric::COLOR, 0x1800);
    flat.Sample(9, 9, 15, Motion::Metric::COLOR, 0);
    check(flat.votes == 1, "ongoing color changes cannot be overridden by a delayed guide");
    flat.Sample(12, 12, 68, Motion::Metric::COLOR, 0);
    flat.Sample(12, 13, 5, Motion::Metric::COLOR, 0x1800);
    check(flat.votes == -1, "the actual color transition takes precedence over the guide");
    flat.Sample(15, 16, 1, Motion::Metric::COLOR, 0);
    flat.Sample(15, 15, 4, Motion::Metric::COLOR, 0x1800);
    check(flat.votes == -2, "guide fallback preserves source order during reverse retirement");
    Motion color;
    const auto sample_pair = [&](uint64_t source, uint16_t first, uint16_t second) {
      color.OnInput(source);
      color.Sample(source, source, first, Motion::Metric::COLOR);
      color.Sample(source, source + 1, second, Motion::Metric::COLOR);
    };
    sample_pair(3, 0, 2);
    sample_pair(6, 83, 86);
    check(color.votes == 0, "flat and continuously changing colors cannot establish a phase");
    sample_pair(9, 1, 88);
    sample_pair(12, 68, 2);
    check(!color.Resolved(), "contradictory transitions cannot resolve a motion pair");
    sample_pair(15, 80, 4);
    check(color.Resolved() && color.votes == -2, "two early color changes keep pings on the current source");
    color = {};
    sample_pair(18, 3, 82);
    sample_pair(21, 2, 91);
    check(color.Resolved() && color.votes == 2, "two late color changes select the following source");
    color = {};
    color.Sample(11, 12, 86, Motion::Metric::COLOR);
    color.Sample(11, 12, 88, Motion::Metric::COLOR);
    check(!color.votes, "repeating one half of a color pair cannot produce evidence");
    color.Sample(11, 11, 3, Motion::Metric::COLOR);
    color.Sample(15, 16, 90, Motion::Metric::COLOR);
    color.Sample(15, 15, 2, Motion::Metric::COLOR);
    check(color.votes == 2, "reverse retirement retains source order in both pairs");
    same_thread.motion = color;
    same_thread.started = 17;
    same_thread.submitted = 16;
    same_thread.ObservePing();
    check(!same_thread.Submit(17) && same_thread.Submit(18), "a queued simulation can outlive its window poll");
  }
  {
    using Stage = WindowInput::Stage;
    const auto window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, nullptr, nullptr);
    const auto ping = RegisterWindowMessageW(L"NRNexusTest.WindowInput.Ping");
    check(window && ping, "a private thread queue and registered test message are available");
    if (window && ping) {
      WindowInput input;
      input.Attach(window, ping);
      check(!input.Advance(Stage::SLEEP, 4, 1, true), "starting a frame cannot synthesize an input");
      MSG message{};
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_NOREMOVE)
                && !input.Advance(Stage::SUBMIT, 4, 1, true), "peeking a ping does not consume it");
      check(PeekMessageW(&message, window, ping, ping, PM_REMOVE)
                && !input.Advance(Stage::SLEEP, 4, 2, true)
                && input.Advance(Stage::SUBMIT, 4, 2, true)
                && !input.Advance(Stage::SUBMIT, 4, 2, true), "the first consuming source takes the ping once");
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE)
                && !input.Advance(Stage::SLEEP, 5, 1, true)
                && !input.Advance(Stage::SUBMIT, 5, 1, true), "an old ping cannot cross a source epoch");
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE),
            "a second active epoch can see the registered message");
      check(!input.Advance(Stage::SUBMIT, 4, 3, true) && input.Advance(Stage::SUBMIT, 5, 2, true),
            "a previous epoch's late submission cannot replace the live producer or clear its ping");
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE),
            "an active source can receive a ping before suspension");
      input.Cancel();
      check(!input.Advance(Stage::SUBMIT, 5, 2, false), "suspension discards pending input");
      input.Advance(Stage::SLEEP, 5, 8, true);
      input.Advance(Stage::SUBMIT, 5, 7, false);
      for (uint64_t stale : {3u, 5u}) {
        input.ObserveMotion(5, stale, stale, 0);
        input.ObserveMotion(5, stale, stale + 1, 0x2400);
      }
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE)
                && input.Advance(Stage::SUBMIT, 5, 8, true),
            "late guide retirements from before suspension cannot move a resumed ping");
      input.Detach();
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE)
                && !input.Advance(Stage::SUBMIT, 5, 3, false), "a detached writer cannot claim input");

      check(input.StartReceiver(ping), "the second PCL instance has its own inbox");
      const auto until = [](auto ready) {
        const auto end = GetTickCount64() + 2000;
        while (!ready()) {
          if (GetTickCount64() >= end) return false;
          Sleep(1);
        }
        return true;
      };
      const auto started = until([&] { return input.ReceiverThread() != 0; });
      const auto thread = input.ReceiverThread();
      HANDLE worker = thread ? OpenThread(SYNCHRONIZE, FALSE, thread) : nullptr;
      check(started && worker && thread != GetCurrentThreadId(), "the receiver publishes only a live private queue");
      check(!input.AttachedReceiver(), "a private queue without the game hook is not a route");
      WindowInput occupied;
      occupied.Attach(window, ping);
      input.Attach(window, 0);
      check(!input.AttachedReceiver(), "an existing window owner prevents private message delivery");
      occupied.Detach();
      input.Attach(window, 0);
      check(input.AttachedReceiver() == thread, "the actual attached receiver can route PCL pings");
      input.Advance(Stage::SLEEP, 6, 1, true);
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE)
                && message.message == ping && !input.Advance(Stage::SUBMIT, 6, 1, true),
          "the game still receives its own ping, with no private echo");
      const auto thread_messages = reinterpret_cast<HWND>(static_cast<INT_PTR>(-1));
      const auto notify = [&] {
        return thread && PostThreadMessageW(thread, ping, 0, 0)
            && until([&] { return PeekMessageW(&message, thread_messages, 0, 0, PM_NOREMOVE) != FALSE; });
      };
      check(notify() && message.message == WM_NULL && !input.Advance(Stage::SUBMIT, 6, 2, true)
                && PeekMessageW(&message, thread_messages, 0, 0, PM_REMOVE) && message.message == WM_NULL
                && input.Advance(Stage::SUBMIT, 6, 3, true) && !input.Advance(Stage::SUBMIT, 6, 4, true),
          "a private ping counts only once and only after the window consumes it");
      check(notify() && !input.Advance(Stage::SLEEP, 7, 1, true)
                && PeekMessageW(&message, thread_messages, 0, 0, PM_REMOVE) && !input.Advance(Stage::SUBMIT, 7, 1, true),
          "a queued private notification cannot cross a source epoch");
      input.Detach();
      check(!input.AttachedReceiver(), "a detached window never receives the next PCL notification");
      input.StopReceiver();
      check(worker && WaitForSingleObject(worker, 2000) == WAIT_OBJECT_0, "the inbox stops without another message");
      if (worker) CloseHandle(worker);
    }
    if (window) {
      DestroyWindow(window);
    }
  }
  if (failures == input_begin) {
    std::cout << "PASS Reflex window ping consumption and retirement evidence=CPU\n";
  }
  using OutputEvidence = renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline::Session::OutputEvidence;
  const auto evidence_begin = failures;
  OutputEvidence window, replacement;
  check(window.Generated() == 0 && window.Multiplier() == 0, "no Vulkan rate before an actual private delivery");
  window.Confirm(3);
  check(window.Generated() == 2 && window.Multiplier() == 3, "actual Vulkan 3x adds two generated images");
  window.SetRejectedMultiplier(4);
  check(window.Generated() == 2 && window.Multiplier() == 3 && window.RejectedMultiplier() == 4,
        "a refused Vulkan rate preserves the last real output");
  window.SetRejectedMultiplier(0);
  window.Confirm(4);
  check(window.Generated() == 5 && window.Multiplier() == 4 && window.RejectedMultiplier() == 0, "the same window grows from 3x to 4x");
  window.Confirm(3);
  check(window.Generated() == 7 && window.Multiplier() == 3
            && replacement.Generated() == 0 && replacement.Multiplier() == 0,
        "downshift uses the latest actual group and does not seed a different Vulkan window");
  if (failures == evidence_begin) {
    std::cout << "PASS Vulkan XeSS private Streamline live output counter evidence=CPU\n";
  }
  const auto physical_clock_begin = failures;
  standalone_xefg_owner_cases::RunDynamicExternalLimit(check);
  standalone_xefg_owner_cases::RunDynamicWorkload(check);
  standalone_xefg_owner_cases::RunDynamicStability(check);
  if (failures == physical_clock_begin) {
    std::cout << "PASS XeFG Auto clock, workload and trial stability evidence=CPU\n";
    std::cout << "PASS XeFG Streamline complete and base-only group accounting evidence=CPU\n";
  }
  if (argc == 2 && std::string_view(argv[1]) == "--dynamic-only") {
    std::cout << "Standalone XeFG Auto contracts: " << checks << " checks, " << failures << " failures\n";
    return (failures == 0 ? 0 : 1);
  }
  const bool provider_native = argc == 2 && std::string_view(argv[1]) == "--streamline-provider-native";
  const bool provider_only = provider_native || (argc == 2 && std::string_view(argv[1]) == "--streamline-provider");
  const auto provider_begin = failures;
  xefg_streamline_provider_cases::Run(check, provider_native, provider_only);
  if (failures == provider_begin) {
    std::cout << "PASS XeFG Streamline phase outputs evidence=" << (provider_native ? "NATIVE_GPU" : "WARP") << "+MOCK\n";
  }
  if (provider_only) return (failures == 0 ? 0 : 1);
  namespace backend = renodx::addons::dlss5::temporal_backend;
  namespace adapter = backend::standalone_xefg_present;
  namespace sdk = backend::standalone_xefg;
  using Mock = standalone_xefg_owner_cases::Mock;
  const auto routing_begin = failures;
  for (bool tensor : {false, true}) {
    Mock mock;
    mock.max_supported_interpolations = 3;
    // GetNodeCount is the only device query before opening the optional
    // file. An invalid Windows path cannot accidentally select a local build.
    mock.device.Set(7, +[](Mock::Com*) -> UINT { return 1; });
    mock.runtime->tensor_fatbin = L"<missing>/xefg_cuda_layers.fatbin";
    mock.runtime->xellSleep = +[](xell_context_handle_t, uint32_t) { return XELL_RESULT_SUCCESS; };
    const DXGI_SWAP_CHAIN_DESC1 description{
        .Width = 20, .Height = 10, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .BufferCount = 1};
    const backend::CreateWindowDx12 input{
        .queue = mock.queue.As<ID3D12CommandQueue>(), .factory = mock.factory.As<IDXGIFactory2>(),
        .window = reinterpret_cast<HWND>(&mock), .description = &description};
    struct Session final : sdk::streamline::Session {
      using sdk::streamline::Session::CompleteProvider;
      unsigned closes = 0;
      HRESULT Close() noexcept override { return ++closes == 1 ? E_FAIL : S_OK; }
      HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                     const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept override {
        return E_NOTIMPL;
      }
    };
    adapter::Options options{
        .resolve = &Mock::Resolve, .context = &mock,
        .settings = {.interpolations = 2, .xell_minimum_interval_us = 10'000, .pacing_mode = sdk::PacingMode::INTEL_SDK},
        .quiesce_xell_gpu = +[](void*) noexcept { return true; },
        .tensor_acceleration = tensor, .streamline_presentation = true, .streamline_session = std::make_shared<Session>()};
    adapter::Owner selection;
    selection.options = options;
    const auto hosted = adapter::SelectSourceSettings(selection, options.settings);
    check(hosted.pacing_mode == sdk::PacingMode::STREAMLINE && hosted.xell_minimum_interval_us == 0
              && sdk::ResolvePacingAdmission(hosted.pacing_mode, 1) == sdk::PacingAdmission::STREAMLINE
              && sdk::ResolvePacingAdmission(hosted.pacing_mode, 2) == sdk::PacingAdmission::STREAMLINE,
          "an attached Streamline session selects its own timing for both pairs and multiframe batches");
    selection.output_link_reference.store({.fps = 116, .fresh = true});
    selection.options.read_output_fps = +[](void*, backend::dynamic_fg::OutputLinkReference reference,
                                             uint32_t applied, bool xell_available) noexcept {
      return adapter::SelectLinkedOutputLimit({.enabled = true, .target_as_limit = true}, 0, xell_available, reference, applied);
    };
    check(selection.ReadLiveOutputLimit().fps == 116,
          "a saved XeLL interval does not suppress linked Auto while Streamline owns pacing");
    selection.options.streamline_session.reset();
    check(selection.ReadLiveOutputLimit().fps == 0,
          "the fallback honors the saved XeLL limit even if Streamline was requested");
    void* context = nullptr;
    sdk::ComPtr<IDXGISwapChain4> output;
    const auto create = [&] {
      return adapter::Create(&input, options, &context, output.GetAddressOf(), nullptr, nullptr, mock.runtime);
    };
    check(create() == backend::WindowResult::FAILED && context == nullptr && output == nullptr
              && mock.initialized_interpolations.empty(),
          "Streamline cannot publish a window without the managed physical handoff");
    if (!tensor) {
      auto cold = options;
      cold.settings.interpolations = 3;
      check(adapter::InitialSettings(cold).interpolations == 3, "a fixed SL startup keeps the player's full request");
      cold.settings.dynamic.enabled = true;
      cold.settings.dynamic.maximum = 4;
      check(adapter::InitialSettings(cold).interpolations == 1 && cold.settings.interpolations == 3,
            "Auto admits an SL device with only one available interpolation before its limit is known");
      cold.streamline_session.reset();
      check(adapter::InitialSettings(cold).interpolations == 3, "the prior Auto startup count survives SL fallback");
      for (const auto failure : {0, 1, 2}) {
        auto unavailable = std::make_shared<Session>();
        unavailable->CompleteProvider(false, false, {});
        unavailable->CompleteProvider(true, true, {.disabled = 1});
        check(!unavailable->Unavailable(), "warming, disabled and reset batches do not stop SL");
        unavailable->CompleteProvider(true, failure != 0,
                                      {.rejected = (failure == 1 ? 1u : 0u), .incomplete = (failure == 2)});
        unavailable->CompleteProvider(false, false, {});
        adapter::Owner failed;
        failed.options.streamline_session = unavailable;
        failed.diagnostics.streamline_hosted = true;
        failed.diagnostics.pacing_owner = backend::PacingOwner::STREAMLINE;
        const auto status = adapter::QueryDiagnostics(&failed);
        check(unavailable->Unavailable() && unavailable->BeginFrame(1, 2) == S_FALSE
                  && status.settings.pacing_unavailable && status.pacing_owner == backend::PacingOwner::UNCONFIRMED,
              "an unbound, rejected or incomplete group suspends the session without credit for later bases");
      }
      auto session = std::make_shared<Session>();
      auto held = std::make_shared<backend::standalone_xefg_output::PhysicalOutput>(true, session);
      auto* retiring = new adapter::Owner();
      retiring->options.streamline_session = session;
      retiring->handoff = std::make_unique<adapter::Handoff>();
      retiring->handoff->setup.retained_output = held;
      const bool deferred = !adapter::TryDestroy(retiring);
      check(deferred && session->closes == 0, "a frontend reference keeps the physical SL chain alive");
      held.reset();
      const bool retry = deferred && !adapter::TryDestroy(retiring);
      check(retry && session->closes == 1, "a failed SL shutdown retains the owner even while local options hold the session");
      check(retry && adapter::TryDestroy(retiring) && session->closes == 2, "the same owner retries SL shutdown after SDK retirement");
    }
    options.streamline_session.reset();
    const auto fallback = create();
    check(fallback == backend::WindowResult::READY && output.Get() == mock.proxy.As<IDXGISwapChain4>()
              && mock.initialization_factory == input.factory,
          "unpublished Streamline refusal leaves the original XeFG factory and proxy available");
    if (fallback == backend::WindowResult::READY) {
      check(adapter::SleepBeforeInput(context, 1) == XELL_RESULT_SUCCESS
                && adapter::ApplySettings(context, options.settings).xell_state == sdk::SettingState::APPLIED,
            "fallback accepts the saved XeLL interval after a successful pre-input sleep");
      backend::WindowReceiptDx12 receipt;
      const auto submit = [&](uint64_t sequence) {
        const auto frame = mock.Frame(sequence);
        return adapter::Prepare(context, &frame, &receipt) == backend::WindowResult::READY
            && adapter::Present(context, 0, 0, &receipt) == S_OK;
      };
      check(submit(1) && receipt.reset_to_scratch && !receipt.generation_scheduled
                && submit(2) && receipt.generation_scheduled,
            "fallback primes one base then queues the matching interpolation pair");
      const auto actual = adapter::QueryDiagnostics(context);
      const auto stats = static_cast<adapter::Owner*>(context)->window->TensorStatistics();
      const bool preserved = actual.tensor_requested == tensor && !actual.tensor_active && stats.launches == 0 && stats.submitted_launches == 0
                && (!tensor || std::string_view(stats.status) == "fatbin_missing")
                && actual.streamline_requested && !actual.streamline_hosted
                && actual.pacing_owner != backend::PacingOwner::STREAMLINE
                && actual.settings.requested.pacing_mode == sdk::PacingMode::INTEL_SDK
                && actual.settings.xell_minimum_interval_us == options.settings.xell_minimum_interval_us
                && actual.settings.applied_interpolations == 2 && actual.sdk_frames_queued == 4
                && mock.present_calls == 2 && mock.tags.size() == 6;
      if (!preserved) {
        std::cerr << "Tensor fallback: selected=" << tensor << " requested=" << actual.tensor_requested
                  << " active=" << actual.tensor_active << " status=" << stats.status << " launches=" << stats.launches
                  << "/" << stats.submitted_launches << " streamline=" << actual.streamline_requested << "/"
                  << actual.streamline_hosted << " owner=" << static_cast<unsigned>(actual.pacing_owner)
                  << " mode=" << static_cast<unsigned>(actual.settings.requested.pacing_mode)
                  << " interval=" << actual.settings.xell_minimum_interval_us << " I=" << actual.settings.applied_interpolations
                  << " queued=" << actual.sdk_frames_queued << " calls=" << mock.present_calls << " tags=" << mock.tags.size() << "\n";
      }
      check(preserved, "Tensor Off and missing fatbin preserve input tags, 3x Intel output, and saved XeLL timing");
    }
    output.Reset();
    check(adapter::TryDestroy(context) && mock.fg_destroys == 1 && mock.ll_destroys == 1,
          "only the published XeFG context and its XeLL context need retiring");
  }
  if (failures == routing_begin) {
    std::cout << "PASS XeFG Tensor Off and missing fatbin preserve 3x tags and output evidence=MOCK\n";
    std::cout << "PASS XeFG Streamline handoff refusal preserves Intel and XeLL evidence=MOCK\n";
  }
  standalone_xefg_owner_cases::Run(check);
  const auto seal_begin = failures;
  xefg_staged_seal_cases::Run(check);
  if (failures == seal_begin) {
    std::cout << "PASS XeFG Streamline snapshot and guide fence retirement evidence=WARP+MOCK\n";
  }
  const auto motion_begin = failures;
  try {
    d3d12_test::Gpu gpu;
    sdk::GuideInputMotion prior;
    sdk::streamline::Host inactive;
    prior.Accept();
    check(prior.Accepted(), "a source with no active probe can be the next color reference");
    prior.Retire(inactive);
    check(!prior.Accepted(), "a recycled ingress image is no longer a color reference");
    backend::ReflexMotionSample sample;
    constexpr UINT WIDTH = 76, HEIGHT = 14;
    auto motion = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto other = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R16G16_UNORM);
    check(!sample.Record(gpu.device.Get(), gpu.list.Get(), {.texture = other.Get(), .extent = {WIDTH, HEIGHT}})
              && !sample.Record(gpu.device.Get(), gpu.list.Get(), {.texture = motion.Get(), .extent = {63, 8}})
              && !sample.Read(),
          "motion sampling skips unsupported formats and undersized regions");

    // A 70x11 crop at (4,2) puts the sample at (6,3). NaNs outside it
    // catch a misplaced copy. Half the vectors have one component at -0.5,
    // distributed so the median of either component alone would be zero.
    std::array<std::array<uint16_t, 2>, WIDTH * HEIGHT> vectors;
    vectors.fill({0x7e00, 0x7e00});
    for (UINT y = 0; y < 8; ++y) {
      for (UINT x = 0; x < 64; ++x) {
        auto& xy = vectors[(y + 3) * WIDTH + x + 6];
        xy = {};
        if (y >= 4) {
          xy[x % 2] = 0xb800;
        }
      }
    }
    auto transfer = gpu.CreateTextureTransfer(motion.Get());
    const auto read = [&](D3D12_RESOURCE_STATES state) {
      gpu.UploadTexture(motion.Get(), transfer, reinterpret_cast<const uint8_t*>(vectors.data()),
                        sizeof(vectors), WIDTH * sizeof(vectors[0]));
      gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, state);
      d3d12_test::Check(sample.Record(gpu.device.Get(), gpu.list.Get(),
          {.texture = motion.Get(), .state = state, .offset = {4, 2}, .extent = {70, 11}}), "record motion sample");
      gpu.Transition(motion.Get(), state, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.Submit();
      return sample.Read();
    };
    check(read(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0x3800, "motion sample ranks per-vector magnitudes");
    vectors[3 * WIDTH + 6] = {0, 0xfc00};
    check(!read(D3D12_RESOURCE_STATE_COPY_SOURCE), "one infinite component invalidates a reused motion sample");
    vectors[3 * WIDTH + 6] = {0x7e00, 0};
    check(!read(D3D12_RESOURCE_STATE_COPY_SOURCE), "one NaN invalidates the whole motion sample");
    for (const auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM}) {
      auto a = gpu.Texture(WIDTH, HEIGHT, format, D3D12_RESOURCE_STATE_COPY_DEST);
      auto b = gpu.Texture(WIDTH, HEIGHT, format, D3D12_RESOURCE_STATE_COPY_DEST);
      const auto upload = [&](ID3D12Resource* target, uint32_t value) {
        std::array<uint32_t, WIDTH * HEIGHT> pixels;
        pixels.fill(value);
        auto loading = gpu.CreateTextureTransfer(target);
        gpu.UploadTexture(target, loading, reinterpret_cast<const uint8_t*>(pixels.data()), sizeof(pixels), WIDTH * 4);
        gpu.Transition(target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      };
      upload(a.Get(), 0);
      upload(b.Get(), format == DXGI_FORMAT_R10G10B10A2_UNORM ? (3u << 30) | (68u << 20) : (255u << 24) | (17u << 8));
      check(!sample.RecordColor(gpu.device.Get(), gpu.list.Get(), a.Get(), a.Get()),
            "a reused destination cannot supply its own reference");
      d3d12_test::Check(sample.RecordColor(gpu.device.Get(), gpu.list.Get(), a.Get(), b.Get()), "record color pair");
      gpu.Submit();
      check(sample.Read() == 68, "base color change ignores alpha and normalizes the three packed channels");

      backend::ReflexMotionSample reference, current;
      const auto color = backend::InputMotion::Metric::COLOR;
      const auto record = [&](backend::ReflexMotionSample& target, ID3D12Resource* texture) {
        return target.Record(gpu.device.Get(), gpu.list.Get(),
                             {.texture = texture, .offset = {4, 2}, .extent = {70, 11}}, color);
      };
      check(!record(current, motion.Get())
                && !current.Record(gpu.device.Get(), gpu.list.Get(),
                                   {.texture = b.Get(), .offset = {7, 2}, .extent = {70, 11}}, color),
            "an unavailable direct B crop cannot stand in for a guide");
      d3d12_test::Check(record(reference, a.Get()) && record(current, b.Get()), "record individual base crops");
      gpu.Submit();
      check(!current.Read() && !current.Read(&current) && !current.Read(&sample),
            "an unpaired direct sample never uses stale pixels or a different kind of readback");
      check(current.Read(&reference) == 68, "retired direct bases use the same color scale as a staged pair");
      const sdk::streamline::Texture guide{motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, {4, 2}, {70, 11}};
      const auto both = [&] {
        d3d12_test::Check(current.Record(gpu.device.Get(), gpu.list.Get(),
            {.texture = b.Get(), .offset = {4, 2}, .extent = {70, 11}}, color, &guide), "record base and guide");
        gpu.Submit();
      };
      std::optional<uint16_t> uv;
      vectors[3 * WIDTH + 6] = {0x7e00, 0};
      gpu.UploadTexture(motion.Get(), transfer, reinterpret_cast<const uint8_t*>(vectors.data()),
                        sizeof(vectors), WIDTH * sizeof(vectors[0]));
      both();
      check(current.Read(&reference, &uv) == 68 && !uv, "a non-finite guide does not invalidate the color measurement");
      vectors[3 * WIDTH + 6] = {0, 0x3800};
      gpu.UploadTexture(motion.Get(), transfer, reinterpret_cast<const uint8_t*>(vectors.data()),
                        sizeof(vectors), WIDTH * sizeof(vectors[0]));
      both();
      check(current.Read(&reference, &uv) == 68 && uv == 0x3800, "a direct pair can read both halves on one fence");
      std::swap(reference, current);
      d3d12_test::Check(record(current, b.Get()), "reuse the older readback");
      gpu.Submit();
      check(current.Read(&reference, &uv) == 0 && !uv, "recycled slots use the retired reference without stale guides");
    }
  } catch (const std::exception& error) {
    check(false, error.what());
  }
  if (failures == motion_begin) {
    std::cout << "PASS Reflex motion guide crop and magnitude evidence=WARP\n";
    std::cout << "PASS Reflex adjacent base color change evidence=WARP\n";
  }
  standalone_xefg_owner_cases::RunOutputLimit(check);
  standalone_xefg_relay_lifetime_cases::Run(check);
  const auto pacing_begin = failures;
  standalone_xefg_pacing_cases::Run(check);
  if (failures == pacing_begin) {
    std::cout << "PASS standalone XeFG bounded output pacing policy\n";
  }
  const auto first_present_begin = failures;
  standalone_xefg_direct_cases::RunFirstPresentOwnership(check);
  if (failures == first_present_begin) {
    std::cout << "PASS SDK direct first-I submit ownership and Intel fallback evidence=CPU+MOCK\n";
  }
  const auto first_gate_begin = failures;
  standalone_xefg_direct_cases::RunFirstGateFeedback(check);
  if (failures == first_gate_begin) {
    std::cout << "PASS SDK direct first-I readiness feedback and generation isolation evidence=CPU\n";
  }
  const auto relay_begin = failures;
  standalone_xefg_sdk_relay_cases::Run(check);
  if (failures == relay_begin) {
    std::cout << "PASS SDK queue relay retains one writer and forwards DXGI results evidence=WARP+MOCK\n";
  }
  if (standalone_xefg_selection_cases::Run(check)) {
    std::cout << "PASS standalone XeFG five-state directed selections (20) evidence=WARP+MOCK\n";
  }
  const auto auto_selection_begin = failures;
  standalone_xefg_selection_cases::RunDynamic(check);
  if (failures == auto_selection_begin) {
    std::cout << "PASS standalone XeFG Auto 2x physical apply, base-only and recovery evidence=WARP+MOCK\n";
  }
  const auto software_selection_begin = failures;
  standalone_xefg_selection_cases::RunSoftware(check);
  if (failures == software_selection_begin) {
    std::cout << "PASS standalone XeFG software pacing selection, gate and pending base handoff evidence=WARP+MOCK\n";
  }
  const bool handoff = standalone_xefg_handoff_cases::Run() == 0;
  check(handoff, "staged DX12 FG handoff under a held old fence");
  if (handoff) {
    std::cout << "PASS staged DX12 FG handoff evidence=WARP+MOCK\n";
  }
  std::cout << "Standalone XeFG owner contracts: " << checks << " checks, " << failures << " failures\n";
  return (failures == 0 ? 0 : 1);
}
