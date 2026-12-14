/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>

#include "fg_physical_return_cadence.hpp"
#include "standalone_vfg_display_vrr.hpp"
#include "standalone_xefg_direct.hpp"
#include "standalone_xefg_dynamic.hpp"
#include "standalone_xefg_physical_group.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {

struct DisplayHints {
  HMONITOR monitor = nullptr;
  uint32_t profile_limit = 0;
  double nominal_refresh = 0.;
  standalone_vfg::DisplayVrrSample vrr;
  bool profile_limit_known = false;
};

// This reads only the current display and driver profile. No driver query,
// readback or active probing is done on the physical submission thread.
class DynamicDisplayProbe {
 public:
  ~DynamicDisplayProbe() {
    if (work_ != nullptr) {
      WaitForThreadpoolWorkCallbacks(work_, TRUE);
      CloseThreadpoolWork(work_);
    }
  }

  void Bind(HWND window) noexcept {
    window_ = window;
    Read();
  }

  HMONITOR CurrentMonitor() const noexcept {
    return window_ != nullptr ? MonitorFromWindow(window_, MONITOR_DEFAULTTONULL) : nullptr;
  }

  DisplayHints Read() noexcept {
    const auto monitor = CurrentMonitor();
    if (monitor == nullptr) return {};
    const auto now = fg_limit::Clock::now();
    if ((monitor != requested_monitor_ || now >= next_) && !queued_.load(std::memory_order_acquire)) {
      if (work_ == nullptr) {
        work_ = CreateThreadpoolWork(+[](PTP_CALLBACK_INSTANCE, void* address, PTP_WORK) noexcept {
          static_cast<DynamicDisplayProbe*>(address)->Sample();
        }, this, nullptr);
      }
      if (work_ != nullptr) {
        requested_monitor_ = monitor;
        next_ = now + std::chrono::seconds(1);
        queued_.store(true, std::memory_order_release);
        SubmitThreadpoolWork(work_);
      }
    }
    auto hints = Cached();
    return (hints.monitor == monitor ? hints : DisplayHints{.monitor = monitor});
  }

  [[nodiscard]] DisplayHints Cached() const noexcept {
    std::lock_guard lock(mutex_);
    return hints_;
  }

 private:
  void Sample() noexcept {
    DisplayHints sample{.monitor = MonitorFromWindow(window_, MONITOR_DEFAULTTONULL)};
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    if (sample.monitor != nullptr && GetMonitorInfoW(sample.monitor, reinterpret_cast<MONITORINFO*>(&monitor))) {
      DEVMODEW mode{};
      mode.dmSize = sizeof(mode);
      if (EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1) {
        sample.nominal_refresh = mode.dmDisplayFrequency;
      }
      standalone_vfg::DisplayVrrProbe probe;
      sample.vrr = probe.Read(monitor.szDevice);
      const auto profile_limit = probe.ReadProcessFrameRateLimit();
      sample.profile_limit = profile_limit.value_or(0);
      sample.profile_limit_known = profile_limit.has_value();
    }
    {
      std::lock_guard lock(mutex_);
      hints_ = sample;
    }
    queued_.store(false, std::memory_order_release);
  }

  HWND window_ = nullptr;
  HMONITOR requested_monitor_ = nullptr;
  fg_limit::Clock::time_point next_{};
  PTP_WORK work_ = nullptr;
  std::atomic_bool queued_{false};
  mutable std::mutex mutex_;
  DisplayHints hints_;
};

class DynamicReturnClock {
 public:
  using Clock = fg_limit::Clock;

  void Reset() noexcept { *this = {}; }
  [[nodiscard]] uint64_t ScopeEpoch() const noexcept { return scope_epoch_; }

  void ObserveScan(uint32_t refresh_count, int64_t qpc) noexcept {
    if (refresh_count == 0 || qpc <= 0) return;
    if (scan_qpc_ > 0 && qpc > scan_qpc_ && refresh_count > scans_) {
      const auto duration = sdk_direct::internal::ToNs(qpc - scan_qpc_);
      // QPC quantization and scanstat sampling jitter can change the last
      // decimals on every frame without any actual mode change.
      if (duration > 0) measured_refresh_ = std::round(10'000'000'000. * (refresh_count - scans_) / duration) / 10.;
    }
    scan_qpc_ = qpc;
    scans_ = refresh_count;
  }

  dynamic_fg::Limits Observe(const DisplayHints& hints, const PhysicalGroup::Snapshot& pictures, uint32_t nexus) noexcept {
    const auto& base = pictures.phases[0];
    const auto sync = base.sync;
    const bool tearing = (base.flags & DXGI_PRESENT_ALLOW_TEARING) != 0;
    const bool changed_output = hints.monitor != monitor_;
    const bool native_mode_changed = sync_ != sync || tearing_ != tearing;
    const bool nominal_mode_changed = !changed_output && hints.monitor != nullptr && hints.nominal_refresh > 0.
        && nominal_refresh_ > 0. && hints.nominal_refresh != nominal_refresh_;
    // The background read's zero can mean no value was available. Keep
    // testing the last known profile on the same physical route, but don't
    // publish it when this read is ambiguous.
    const auto profile = (hints.profile_limit == 0 && !changed_output && !native_mode_changed
                              && !nominal_mode_changed ? profile_ : hints.profile_limit);
    if (changed_output || profile != profile_ || native_mode_changed || nominal_mode_changed) {
      if ((changed_output && monitor_ != nullptr && hints.monitor != nullptr) || nominal_mode_changed
          || (native_mode_changed && sync_ != PhysicalGroup::INVALID_SYNC && sync != PhysicalGroup::INVALID_SYNC)
          || (profile != profile_ && profile != 0 && clock_.OutputFps() != 0)) {
        ++scope_epoch_;
      }
      clock_ = {};
      last_ = {};
      last_metered_ = false;
      if (changed_output || nominal_mode_changed) {
        measured_refresh_ = 0.;
        scan_qpc_ = 0;
        scans_ = 0;
      }
      monitor_ = hints.monitor;
      profile_ = profile;
      sync_ = sync;
      tearing_ = tearing;
    }
    if (changed_output || hints.nominal_refresh > 0.) {
      nominal_refresh_ = hints.nominal_refresh;
    }
    dynamic_fg::Limits limits{.nexus_output = nexus, .refresh_hz = hints.nominal_refresh};
    if (hints.vrr.status == standalone_vfg::DisplayVrrStatus::OK && hints.vrr.in_vrr_mode) {
      limits.display = dynamic_fg::DisplayMode::VRR;
    } else if (sync == 0 && tearing && hints.nominal_refresh > 0.) {
      limits.display = dynamic_fg::DisplayMode::TEARING;
    } else if (sync == 1 && hints.vrr.status == standalone_vfg::DisplayVrrStatus::OK && !hints.vrr.requested
               && measured_refresh_ > 0.) {
      limits.display = dynamic_fg::DisplayMode::FIXED_FULL_SCAN;
      limits.refresh_hz = measured_refresh_;
    }
    const auto period = (sync == 1 && hints.nominal_refresh > 0.
        ? std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1. / hints.nominal_refresh))
        : Clock::duration{});
    const bool supported = fg_limit::SupportsDriverReturnClock(sync, tearing)
        && (sync == 0 || period > Clock::duration{});
    if (!supported || profile_ == 0 || !pictures.complete_range) {
      if (!supported || profile_ == 0 || clock_.OutputFps() == 0) {
        clock_ = {};
      }
      // Don't join native intervals on either side of a missing range.
      last_ = {};
      last_metered_ = false;
      if (supported && hints.profile_limit != 0) {
        limits.external_output = clock_.OutputFps();
      }
      return limits;
    }

    const auto first = pictures.phases[1].owner;
    // The managed legacy 2x writer is Nexus even with its timer off. Only actual software
    // pacing or an accepted NVIDIA batch makes the native return unsuitable for FRL learning.
    // A single SL proxy return can also span multiple images.
    const bool timed_by_output = pictures.gate_installed || pictures.software_waited || first == PacingOwner::NVIDIA_DRIVER
        || pictures.streamline_presented != 0;
    const auto observe = [&](uint32_t phase) {
      if ((pictures.mask & (1u << phase)) == 0) return;
      const auto& picture = pictures.phases[phase];
      if (picture.entered <= 0 || picture.returned < picture.entered || picture.sync != sync
          || ((picture.flags & DXGI_PRESENT_ALLOW_TEARING) != 0) != tearing) {
        last_ = {};
        return;
      }
      const auto as_time = [](int64_t qpc) { return Clock::time_point(std::chrono::duration_cast<Clock::duration>(
          std::chrono::nanoseconds(sdk_direct::internal::ToNs(qpc)))); };
      const auto returned = as_time(picture.returned);
      // A successful NVAPI batch may itself space the native returns.
      // It cannot establish an independent limiter, but can disconfirm one.
      const bool confirmed = clock_.OutputFps() != 0;
      clock_.Observe(profile_, last_, as_time(picture.entered), returned, phase,
                     nexus == 0 && !timed_by_output && !last_metered_, period);
      if (confirmed && clock_.OutputFps() == 0) {
        ++scope_epoch_;
      }
      last_ = returned;
      last_metered_ = timed_by_output;
    };
    for (uint32_t phase = 1; phase < pictures.phases.size(); ++phase) observe(phase);
    observe(0);
    if (hints.profile_limit != 0) {
      limits.external_output = clock_.OutputFps();
    }
    return limits;
  }

 private:
  fg_limit::PhysicalReturnCadence clock_;
  Clock::time_point last_{};
  HMONITOR monitor_ = nullptr;
  int64_t scan_qpc_ = 0;
  uint64_t scope_epoch_ = 0;
  double measured_refresh_ = 0., nominal_refresh_ = 0.;
  uint32_t profile_ = 0, scans_ = 0, sync_ = PhysicalGroup::INVALID_SYNC;
  bool tearing_ = false, last_metered_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
