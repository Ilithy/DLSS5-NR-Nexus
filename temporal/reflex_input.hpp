/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend {

// An engine may render a queued simulation snapshot even if its window
// owns Present. Compare consecutive sources after isolated input without
// examining any key, mouse or raw-input contents.
struct InputMotion {
  enum class Metric { UV, COLOR };
  struct Request {
    uint64_t pair = 0;
    bool tracking = false;
  };

  uint64_t since = 0, last = 0, onset = 0, previous_onset = 0;
  struct Partial {
    uint64_t pair = 0;
    uint16_t magnitude = 0;
    Metric metric = Metric::UV;
    bool second = false;
  } pending;
  int votes = 0;

  bool Resolved() const noexcept { return votes == 2 || votes == -2; }

  void OnInput(uint64_t target) noexcept {
    if (Resolved() || target == last) return;
    // The next Sleep can finish before the queued guide has been recorded.
    if (onset && target > onset + 1) previous_onset = onset;
    onset = target > last + 1 ? target : 0;
    last = target;
  }

  // Keep the burst identity with each recorded copy. By the time its fence
  // retires, a new burst may already have started on the window thread.
  uint64_t Pair(uint64_t sequence) const noexcept {
    if (Resolved()) return 0;
    if (previous_onset && sequence == previous_onset + 1) return previous_onset;
    return sequence == onset || sequence == onset + 1 ? onset : 0;
  }

  void Sample(uint64_t pair, uint64_t sequence, uint16_t magnitude, Metric metric = Metric::UV) noexcept {
    if (!pair || pair < since || Resolved() || (sequence != pair && sequence != pair + 1)) return;
    // VFG retires by storage slot, so both samples can be ready in reverse
    // order. Only combine opposite halves of the same input and metric.
    const bool second = sequence != pair;
    if (pending.pair != pair || pending.metric != metric || pending.second == second) {
      pending = {pair, magnitude, metric, second};
      return;
    }
    auto first = pending.magnitude;
    pending = {};
    if (!second) std::swap(first, magnitude);
    const auto low = (std::min)(first, magnitude);
    const auto high = (std::max)(first, magnitude);
    if (metric == Metric::COLOR) {
      // Require a change well above both quantization noise and the
      // adjacent frame's background activity.
      if (high < 16 || high < 4 * low) return;
    } else {
      // For positive normal binary16 UV values, subtracting two exponents
      // divides by four. The lower bound keeps high/4 normal. This accepts
      // small pans from rest without voting on steady camera motion.
      constexpr uint16_t MIN_MOTION = 0x1400;  // 1/1024 of the viewport
      constexpr uint16_t MAX_QUIET = 0x1800;   // 1/512 of the viewport
      if (high < MIN_MOTION || low > MAX_QUIET || low > high - 0x0800) return;
    }
    if (first < magnitude) {
      votes = votes > 0 ? 2 : 1;
    } else {
      votes = votes < 0 ? -2 : -1;
    }
  }
};

// A split producer can start its next interval while a message is waiting.
// Distinguish making it through Sleep from also submitting the queued color.
struct InputProgress {
  using Clock = std::chrono::steady_clock;
  enum class Lead { UNKNOWN, CURRENT, NEXT, SERIAL, OVERLAP };
  enum class Schedule { REFLEX, NATIVE_HANDOFF, SOURCE_LIMITER };
  Lead lead = Lead::UNKNOWN;
  uint64_t started = 0, completed = 0, submitted = 0;
  uint64_t ping = 0, trial = 0;
  bool observed_ping = false, retried_on_input = false;
  InputMotion motion;

  uint64_t Earliest() const noexcept { return (std::max)(completed, submitted) + 1; }

  void ObserveInput() noexcept {
    if (!started && !completed) return;
    // A loading screen can stall the first trial and resume directly at
    // steady cadence. Allow one new measurement on input, never per event.
    if (lead == Lead::SERIAL && !retried_on_input) {
      retried_on_input = true;
      lead = Lead::UNKNOWN;
    }
    if (observed_ping && lead != Lead::NEXT) motion.OnInput(Earliest());
  }

  void ObservePing() noexcept {
    // Only split, early starts advance completed. A single-threaded pump
    // samples the currently open interval before submitting its own color.
    observed_ping = true;
    ping = Earliest() + (lead == Lead::NEXT || motion.votes == 2 ? 1 : 0);
  }

  bool Submit(uint64_t sequence) noexcept {
    submitted = (std::max)(submitted, sequence);
    if (!ping || sequence < ping) return false;
    ping = 0;
    return true;
  }

  bool TakeStartedPing(uint64_t sequence, Schedule schedule) noexcept {
    // Both PCL instances publish in one process. The game may send another
    // probe before render submission. Answer a consumed handoff probe on its
    // own successful SimulationStart without advancing the submit watermark.
    if (schedule != Schedule::NATIVE_HANDOFF || !ping || ping != sequence
        || completed != sequence || submitted >= sequence) return false;
    ping = 0;
    return true;
  }

  void Measure(uint64_t source) noexcept {
    trial = source;
    if (submitted > source) {
      lead = Lead::NEXT;
    } else if (completed > source) {
      lead = Lead::CURRENT;
    } else if (started > source) {
      // We know the wait overlaps, but a long frame may outlast this
      // observation. Use ordinary polls without repeating the trial.
      lead = Lead::OVERLAP;
    } else {
      // No producer progressed during the poll. Do not put the two
      // waits in series again while the same cadence continues.
      lead = Lead::SERIAL;
    }
  }

  Clock::duration PollBudget(Clock::duration work, Clock::duration idle, Schedule schedule) const noexcept {
    auto budget = idle;
    if ((schedule == Schedule::REFLEX && (lead == Lead::CURRENT || lead == Lead::NEXT))
        || (schedule == Schedule::NATIVE_HANDOFF && lead == Lead::OVERLAP)) {
      // After proving overlap we can move part of the game thread's
      // work into the previous producer interval. Leave at least half
      // the observed work interval for input and simulation.
      budget += (std::min)(work / 2, idle);
    }
    // With very little CPU work a timer overshoot can cost a whole ticket.
    // Reserve time for the pump without increasing the wait at high rates.
    const auto period = work + idle;
    const auto handoff = (std::min)(period / 4, Clock::duration(std::chrono::microseconds(2500)));
    return (std::min)(budget, period - handoff);
  }

  // A long load can serialize rendering in a menu and leave the old poll
  // queued. Forget that observation on a missed cycle or a faster restart.
  // The trial itself can stretch the following interval, so exclude its
  // duration from both sides of the comparison.
  bool Restart(uint64_t sequence, Clock::duration work, Clock::duration period, Clock::duration prior) noexcept {
    if (prior <= Clock::duration::zero() || sequence <= trial + 2) return false;
    if (work <= prior * 2 && period * 2 >= prior) return false;
    lead = Lead::UNKNOWN;
    motion = {.since = sequence};
    return true;
  }
};

// A render-thread wait can leave the window thread sampling a whole interval
// ahead. Move that poll into the producer's idle time. Never wait on
// the window thread from the producer, and never call SL from a window hook.
class WindowInput {
 public:
  using Clock = InputProgress::Clock;
  using Schedule = InputProgress::Schedule;
  enum class Stage { SLEEP, SUBMIT };

  WindowInput() = default;
  WindowInput(const WindowInput&) = delete;
  WindowInput& operator=(const WindowInput&) = delete;
  ~WindowInput() {
    Detach();
    StopReceiver();
  }

  // Two SL instances register the same message. Give only our instance
  // a private inbox so its ping cannot also be echoed by the game.
  bool StartReceiver(UINT message) noexcept {
    if (receiver_ || !message) return false;
    try {
      auto context = std::make_unique<std::shared_ptr<Receiver>>(std::make_shared<Receiver>());
      auto& receiver = **context;
      receiver.message = message;
      if (!receiver.stop || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
              reinterpret_cast<LPCWSTR>(&Receive), &receiver.module)) return false;
      receiver_ = *context;
      const auto worker = CreateThread(nullptr, 0, Receive, context.get(), 0, nullptr);
      if (!worker) {
        receiver_.reset();
        FreeLibrary(receiver.module);
        return false;
      }
      context.release();
      CloseHandle(worker);
      return true;
    } catch (...) {
      return false;
    }
  }

  DWORD ReceiverThread() const noexcept {
    return receiver_ ? receiver_->thread.load(std::memory_order_acquire) : 0;
  }

  DWORD AttachedReceiver() const noexcept {
    std::lock_guard lock(mutex_);
    return active_ == this ? ReceiverThread() : 0;
  }

  void StopReceiver() noexcept {
    if (!receiver_) return;
    std::lock_guard lock(mutex_);
    SetEvent(receiver_->stop);
    receiver_.reset();
    state_.reply = 0;
  }

  void Attach(HWND window, UINT ping, Schedule schedule = Schedule::REFLEX) noexcept {
    Detach();
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(window, &process);
    if (!thread || process != GetCurrentProcessId()) return;
    std::lock_guard lock(mutex_);
    if (active_) return;
    hook_ = SetWindowsHookExW(WH_GETMESSAGE, OnMessage, nullptr, thread);
    if (!hook_) return;
    window_ = window;
    thread_ = thread;
    ping_ = ping;
    schedule_ = schedule;
    active_ = this;
  }

  void Detach() noexcept {
    HHOOK hook = nullptr;
    {
      std::lock_guard lock(mutex_);
      if (active_ != this) return;
      active_ = nullptr;
      hook = std::exchange(hook_, nullptr);
      state_ = {};
      wake_.notify_all();
    }
    UnhookWindowsHookEx(hook);
  }

  void Cancel() noexcept {
    std::lock_guard lock(mutex_);
    state_ = {};
    wake_.notify_all();
  }

  InputMotion::Request MotionRequest(uint64_t epoch, uint64_t sequence) const noexcept {
    std::lock_guard lock(mutex_);
    if (active_ != this || state_.epoch != epoch || state_.lead == Lead::NEXT || !state_.started
        || !state_.observed_ping || state_.motion.Resolved()) return {};
    return {.pair = state_.motion.Pair(sequence), .tracking = true};
  }

  void ObserveMotion(uint64_t epoch, uint64_t pair, uint64_t sequence, uint16_t magnitude,
                     InputMotion::Metric metric = InputMotion::Metric::UV) noexcept {
    std::lock_guard lock(mutex_);
    if (active_ == this && state_.epoch == epoch && state_.lead != Lead::NEXT) {
      state_.motion.Sample(pair, sequence, magnitude, metric);
    }
  }

  // A failed Sleep discards its token. A late writer can still submit an
  // earlier source and must not take a ping belonging to a later one.
  bool Advance(Stage stage, uint64_t epoch, uint64_t sequence, bool early) noexcept {
    std::lock_guard lock(mutex_);
    if (active_ != this || !sequence || !epoch) return false;
    auto& s = state_;
    if (s.epoch != epoch) {
      if (stage != Stage::SLEEP || (s.epoch && !early)) return false;
      s = {.epoch = epoch};
      s.motion.since = sequence;
      wake_.notify_all();
    }
    if (stage == Stage::SLEEP) {
      if (early) {
        s.started = sequence;
        if (schedule_ != Schedule::REFLEX && s.measuring && sequence > s.source) {
          wake_.notify_one();
        }
      }
      return false;
    }
    if (s.measuring && sequence > s.source) {
      wake_.notify_one();
    }
    return s.Submit(sequence);
  }

  bool OnWake(uint64_t epoch, uint64_t sequence, uint32_t token, Clock::time_point begin, Clock::time_point end) noexcept {
    std::lock_guard lock(mutex_);
    auto& s = state_;
    if (active_ != this || s.epoch != epoch || s.started != sequence || GetCurrentThreadId() == thread_) return false;
    const auto previous = std::exchange(s.previous, end);
    s.completed = (std::max)(s.completed, sequence);
    if (previous != Clock::time_point{} && previous < begin) {
      SchedulePoll(sequence, token, previous, begin, end);
    }
    return s.TakeStartedPing(sequence, schedule_);
  }

 private:
  void SchedulePoll(uint64_t sequence, uint32_t token, Clock::time_point previous,
                    Clock::time_point begin, Clock::time_point end) noexcept {
    auto& s = state_;
    const auto period = end - previous;
    const auto prior = std::exchange(s.period, period);
    const auto work = begin - previous;
    const auto idle = end - begin;
    if (!s.measuring && s.Restart(sequence, work, period, prior)) {
      s.ticket = 0;
      wake_.notify_one();
      return;
    }
    if (s.ticket) {
      if (!s.measuring) {
        wake_.notify_one();
      }
      return;
    }
    if (prior <= Clock::duration::zero() || idle <= Clock::duration::zero()) return;
    if (s.lead == Lead::SERIAL || GetForegroundWindow() != window_) return;
    // Observe across two actual intervals, stopping at the first independent
    // submission. Do not infer a pipeline from a single short startup Sleep.
    if (s.lead == Lead::UNKNOWN && (idle * 2 <= work || work >= prior)) return;
    s.measuring = s.lead == Lead::UNKNOWN;
    // A native handoff or source limiter only needs proof of overlap.
    // PCL availability must not choose the wait or change its duration.
    const auto trial = schedule_ == Schedule::REFLEX ? period + prior : period;
    const auto budget = s.measuring ? trial : s.PollBudget(work, idle, schedule_);
    // A loading stall must not turn into a long uninterruptible window stall.
    s.due = end + (std::min)(budget, Clock::duration(std::chrono::milliseconds(50)));
    s.source = sequence;
    s.token = token;
    s.ticket = ++ticket_;
    if (!PostThreadMessageW(thread_, WM_NULL, POLL, static_cast<LPARAM>(s.ticket))) {
      s.ticket = 0;
      s.measuring = false;
    }
  }

  using Lead = InputProgress::Lead;
  struct State : InputProgress {
    uint64_t epoch = 0;
    uint64_t source = 0, ticket = 0, reply = 0;
    uint32_t token = 0;
    Clock::time_point previous{}, due{};
    Clock::duration period{};
    bool measuring = false;
  };

  // Only one output owns the hook. The callback can outlive unhook;
  // recheck both owner and ticket after every unlock, including during resize.
  static constexpr WPARAM POLL = 0x4E525846u;
  static constexpr WPARAM PING = 0x4E525850u;
  static inline std::mutex mutex_;
  static inline std::condition_variable wake_;
  static inline WindowInput* active_ = nullptr;
  static inline uint64_t ticket_ = 0;

  HWND window_ = nullptr;
  HHOOK hook_ = nullptr;
  DWORD thread_ = 0;
  UINT ping_ = 0;
  Schedule schedule_ = Schedule::REFLEX;
  State state_;

  struct Receiver {
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HMODULE module = nullptr;
    UINT message = 0;
    std::atomic<DWORD> thread{0};
    ~Receiver() {
      if (stop) CloseHandle(stop);
    }
  };
  std::shared_ptr<Receiver> receiver_;

  static DWORD WINAPI Receive(void* argument) noexcept {
    HMODULE module = nullptr;
    {
      const std::unique_ptr<std::shared_ptr<Receiver>> context(static_cast<std::shared_ptr<Receiver>*>(argument));
      auto& receiver = **context;
      module = receiver.module;
      MSG message{};
      // Publish only after Windows has created a message queue for us.
      PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
      receiver.thread.store(GetCurrentThreadId(), std::memory_order_release);
      while (MsgWaitForMultipleObjectsEx(1, &receiver.stop, INFINITE, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
        if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) continue;
        if (message.hwnd || message.message != receiver.message) continue;
        std::lock_guard lock(mutex_);
        auto* owner = active_;
        if (!owner || owner->receiver_.get() != &receiver || !owner->state_.epoch) continue;
        // Enqueue a private notification, never a second game PCL message.
        // The input consumer is still the window thread, not this thread.
        const auto ticket = ++ticket_;
        if (PostThreadMessageW(owner->thread_, WM_NULL, PING, static_cast<LPARAM>(ticket))) {
          owner->state_.reply = ticket;
        }
      }
      receiver.thread.store(0, std::memory_order_release);
    }
    FreeLibraryAndExitThread(module, 0);
  }

  static LRESULT CALLBACK OnMessage(int code, WPARAM action, LPARAM data) noexcept {
    if (code == HC_ACTION && action == PM_REMOVE) {
      const auto& msg = *reinterpret_cast<const MSG*>(data);
      const bool poll = msg.message == WM_NULL && !msg.hwnd && msg.wParam == POLL;
      const bool relay = msg.message == WM_NULL && !msg.hwnd && msg.wParam == PING;
      const bool input = msg.message == WM_INPUT || msg.message == WM_KEYDOWN;
      bool observe = poll || relay || input || msg.message >= 0xc000;
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool trace = xefg_stage_timing::Enabled();
      observe |= trace && msg.message == WM_MOUSEMOVE;
#endif
      if (observe) {
        std::unique_lock lock(mutex_);
        auto* owner = active_;
        if (owner && owner->thread_ == GetCurrentThreadId()) {
          auto& s = owner->state_;
          const auto ticket = static_cast<uint64_t>(msg.lParam);
          const bool matched = poll && ticket && s.ticket == ticket;
          const bool reply = relay && ticket && s.reply == ticket;
#if defined(NR_NEXUS_DEV_CONTROL)
          const auto poll_begin = trace && matched ? xefg_stage_timing::Qpc() : 0;
          const auto submitted = s.submitted;
#endif
          if (matched) {
            const auto due = s.due;
            const bool on_time = s.completed <= s.source && s.submitted <= s.source
                                 && Clock::now() < due && GetForegroundWindow() == owner->window_;
            if (on_time) {
              wake_.wait_until(lock, due, [owner, ticket] {
                if (active_ != owner || owner->state_.ticket != ticket) return true;
                const auto& current = owner->state_;
                if (!current.measuring) return current.completed > current.source;
                return (owner->schedule_ == Schedule::REFLEX ? current.submitted : current.started) > current.source;
              });
            }
            if (active_ == owner && s.ticket == ticket) {
              if (on_time && s.measuring) {
                s.Measure(s.source);
              }
              s.ticket = 0;
              s.measuring = false;
            }
          } else if (reply || (msg.message && msg.message == owner->ping_ && s.epoch)) {
            if (reply) s.reply = 0;
            s.ObservePing();
          } else if (input) {
            s.ObserveInput();
          }
#if defined(NR_NEXUS_DEV_CONTROL)
          if (trace && active_ == owner && (matched || reply || (msg.message && msg.message == owner->ping_)
                  || input || msg.message == WM_MOUSEMOVE)) {
            TraceLoggingWrite(xefg_stage_timing::Provider(), "StreamlineWindowInput", TraceLoggingLevel(5),
                TraceLoggingUInt32(msg.message, "Message"), TraceLoggingUInt32(poll ? s.token : 0, "Token"),
                TraceLoggingUInt32(reply ? owner->ReceiverThread() : 0, "PingThread"),
                TraceLoggingUInt64(poll_begin, "PollBeginQpc"), TraceLoggingUInt64(submitted, "SubmittedOnRemove"),
                TraceLoggingUInt32(owner->ping_, "PingId"), TraceLoggingUInt64(s.epoch, "Epoch"),
                TraceLoggingUInt64(s.started, "Started"), TraceLoggingUInt64(s.completed, "Completed"),
                TraceLoggingUInt64(s.submitted, "Submitted"), TraceLoggingUInt64(s.ping, "PingSource"),
                TraceLoggingUInt64(s.trial, "Trial"), TraceLoggingUInt32(static_cast<uint32_t>(s.lead), "Lead"),
                TraceLoggingInt32(s.motion.votes, "MotionVotes"));
          }
#endif
        }
      }
    }
    return CallNextHookEx(nullptr, code, action, data);
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend
