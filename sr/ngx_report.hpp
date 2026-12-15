/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <charconv>
#include <string_view>
#include <system_error>
#include <utility>

#include <nvsdk_ngx_defs.h>

namespace renodx::addons::dlss5::sr {

namespace internal {

// NGX may log concurrently and provides neither a handle nor user data.
// Only synchronous reports inside this thread's actual SR Create can be
// attributed to it. A nested non-SR call temporarily masks the outer one.
struct NgxCreateReport {
  static inline thread_local NgxCreateReport* current = nullptr;
  NgxCreateReport* previous;
  int preset = -1;
  bool applied = false;
  bool ambiguous = false;

  explicit NgxCreateReport(bool observe) noexcept : previous(std::exchange(current, observe ? this : nullptr)) {}
  ~NgxCreateReport() { current = previous; }
  NgxCreateReport(const NgxCreateReport&) = delete;
  NgxCreateReport& operator=(const NgxCreateReport&) = delete;
};

}  // namespace internal

// Installed only by the pinned owner of a public SDK Init. Never retain
// message storage or reference the session, host, or logging facilities.
inline void NVSDK_CONV ReceiveNgxLog(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature source) noexcept {
  auto* report = internal::NgxCreateReport::current;
  if (report == nullptr || report->ambiguous || source != NVSDK_NGX_Feature_Reserved_Core || message == nullptr) return;

  // Per-mode app hints can also appear for RR. The Core reports the SR
  // model separately, including whether an override was actually applied.
  constexpr std::string_view MODEL = "Feature [SuperSampling] Override Reported: ModelPreset, Value: ";
  const std::string_view line(message);
  const auto position = line.find(MODEL);
  if (position == line.npos) return;
  auto value = line.substr(position + MODEL.size());
  while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) value.remove_suffix(1);
  int preset = 0;
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), preset);
  const std::string_view status(parsed.ptr, value.data() + value.size());
  constexpr std::string_view APPLIED = ", Requested: Yes, Applied: Yes";
  constexpr std::string_view UNCHANGED = ", Requested: Yes, Applied: No";
  const bool applied = status.starts_with(APPLIED);
  if (parsed.ec != std::errc{} || preset < 1 || preset > 15 || (!applied && !status.starts_with(UNCHANGED))) {
    report->ambiguous = true;
    return;
  }
  const auto suffix = status.substr(applied ? APPLIED.size() : UNCHANGED.size());
  if ((!suffix.empty() && suffix != ", Is Latest: Yes" && suffix != ", Is Latest: No")
      || (report->preset > 0 && (report->preset != preset || report->applied != applied))) {
    report->ambiguous = true;
    return;
  }
  report->preset = preset;
  report->applied = applied;
}

}  // namespace renodx::addons::dlss5::sr
