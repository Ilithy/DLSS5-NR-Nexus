/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <utility>

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend {

// A split producer can start its next interval while a message is waiting.
// Distinguish making it through Sleep from also submitting the queued color.
struct InputProgress {
  using Clock = std::chrono::steady_clock;
  enum class Lead { UNKNOWN, CURRENT, NEXT, SERIAL, OVERLAP };
  Lead lead = Lead::UNKNOWN;
  uint64_t started = 0, completed = 0, submitted = 0;
  uint64_t ping = 0, trial = 0;

  void ObservePing() noexcept {
    // Only split, early starts advance completed. A single-threaded pump
    // samples the currently open interval before submitting its own color.
    ping = (std::max)(completed, submitted) + (lead == Lead::NEXT ? 2 : 1);
  }

  bool Submit(uint64_t sequence) noexcept {
    submitted = (std::max)(submitted, sequence);
    if (!ping || sequence < ping) return false;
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

  // A long load can serialize rendering in a menu and leave the old poll
  // queued. Forget that observation on a missed cycle or a faster restart.
  // The trial itself can stretch the following interval, so exclude its
  // duration from both sides of the comparison.
  bool Restart(uint64_t sequence, Clock::duration work, Clock::duration period, Clock::duration prior) noexcept {
    if (prior <= Clock::duration::zero() || sequence <= trial + 2) return false;
    if (work <= prior * 2 && period * 2 >= prior) return false;
    lead = Lead::UNKNOWN;
    return true;
  }
};

// A render-thread wait can leave the window thread sampling a whole interval
// ahead. Move that poll into the producer's idle time. Never wait on
// the window thread from the producer, and never call SL from a window hook.
class WindowInput {
 public:
  using Clock = InputProgress::Clock;
  enum class Stage { SLEEP, SUBMIT };

  WindowInput() = default;
  WindowInput(const WindowInput&) = delete;
  WindowInput& operator=(const WindowInput&) = delete;
  ~WindowInput() { Detach(); }

  void Attach(HWND window, UINT ping) noexcept {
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

  // Take a ping only on submission of an eligible source. A failed Sleep
  // discards its token and a late writer may still own an earlier one.
  bool Advance(Stage stage, uint64_t epoch, uint64_t sequence, bool early) noexcept {
    std::lock_guard lock(mutex_);
    if (active_ != this || !sequence || !epoch) return false;
    auto& s = state_;
    if (s.epoch != epoch) {
      if (stage != Stage::SLEEP || (s.epoch && !early)) return false;
      s = {.epoch = epoch};
      wake_.notify_all();
    }
    if (stage == Stage::SLEEP) {
      if (early) {
        s.started = sequence;
        if (!ping_ && s.measuring && sequence > s.source) {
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

  void OnWake(uint64_t epoch, uint64_t sequence, uint32_t token, Clock::time_point begin, Clock::time_point end) noexcept {
    std::lock_guard lock(mutex_);
    auto& s = state_;
    if (active_ != this || s.epoch != epoch || s.started != sequence || GetCurrentThreadId() == thread_) return;
    const auto previous = std::exchange(s.previous, end);
    s.completed = (std::max)(s.completed, sequence);
    if (previous == Clock::time_point{} || previous >= begin) return;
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
    // A clock without an SL ping needs only the first proof of overlap.
    auto budget = idle;
    if (s.measuring) {
      budget = ping_ ? period + prior : period;
    }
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

 private:
  using Lead = InputProgress::Lead;
  struct State : InputProgress {
    uint64_t epoch = 0;
    uint64_t source = 0, ticket = 0;
    uint32_t token = 0;
    Clock::time_point previous{}, due{};
    Clock::duration period{};
    bool measuring = false;
  };

  // Only one output owns the hook. The callback can outlive unhook;
  // recheck both owner and ticket after every unlock, including during resize.
  static constexpr WPARAM POLL = 0x4E525846u;
  static inline std::mutex mutex_;
  static inline std::condition_variable wake_;
  static inline WindowInput* active_ = nullptr;
  static inline uint64_t ticket_ = 0;

  HWND window_ = nullptr;
  HHOOK hook_ = nullptr;
  DWORD thread_ = 0;
  UINT ping_ = 0;
  State state_;

  static LRESULT CALLBACK OnMessage(int code, WPARAM action, LPARAM data) noexcept {
    if (code == HC_ACTION && action == PM_REMOVE) {
      const auto& msg = *reinterpret_cast<const MSG*>(data);
      const bool poll = msg.message == WM_NULL && !msg.hwnd && msg.wParam == POLL;
      bool observe = poll || msg.message >= 0xc000;
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool trace = xefg_stage_timing::Enabled();
      observe |= trace && (msg.message == WM_INPUT || msg.message == WM_MOUSEMOVE);
#endif
      if (observe) {
        std::unique_lock lock(mutex_);
        auto* owner = active_;
        if (owner && owner->thread_ == GetCurrentThreadId()) {
          auto& s = owner->state_;
          const auto ticket = static_cast<uint64_t>(msg.lParam);
          const bool matched = poll && ticket && s.ticket == ticket;
          if (matched) {
            const auto due = s.due;
            const bool on_time = s.completed <= s.source && s.submitted <= s.source
                                 && Clock::now() < due && GetForegroundWindow() == owner->window_;
            if (on_time) {
              wake_.wait_until(lock, due, [owner, ticket] {
                if (active_ != owner || owner->state_.ticket != ticket) return true;
                const auto& current = owner->state_;
                if (!current.measuring) return current.completed > current.source;
                return (owner->ping_ ? current.submitted : current.started) > current.source;
              });
            }
            if (active_ == owner && s.ticket == ticket) {
              if (on_time && s.measuring) {
                s.Measure(s.source);
              }
              s.ticket = 0;
              s.measuring = false;
            }
          } else if (msg.message && msg.message == owner->ping_ && s.epoch) {
            s.ObservePing();
          }
#if defined(NR_NEXUS_DEV_CONTROL)
          if (trace && active_ == owner && (matched || (msg.message && msg.message == owner->ping_)
                  || msg.message == WM_INPUT || msg.message == WM_MOUSEMOVE)) {
            TraceLoggingWrite(xefg_stage_timing::Provider(), "StreamlineWindowInput", TraceLoggingLevel(5),
                TraceLoggingUInt32(msg.message, "Message"), TraceLoggingUInt32(poll ? s.token : 0, "Token"),
                TraceLoggingUInt32(owner->ping_, "PingId"), TraceLoggingUInt64(s.epoch, "Epoch"),
                TraceLoggingUInt64(s.started, "Started"), TraceLoggingUInt64(s.completed, "Completed"),
                TraceLoggingUInt64(s.submitted, "Submitted"), TraceLoggingUInt64(s.ping, "PingSource"),
                TraceLoggingUInt64(s.trial, "Trial"), TraceLoggingUInt32(static_cast<uint32_t>(s.lead), "Lead"));
          }
#endif
        }
      }
    }
    return CallNextHookEx(nullptr, code, action, data);
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend
