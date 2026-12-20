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

#include "runtime_identity.hpp"

namespace renodx::addons::dlss5::sr {

// A Core may load the implementation at SDK Init or defer it until Create.
// Scope observations to that call, including any nested call on this thread.
struct NgxLoadReport {
  static inline thread_local NgxLoadReport* active = nullptr;
  NgxLoadReport* outer;
  RuntimeIdentity runtime;
  RuntimeIdentity video;

  explicit NgxLoadReport(bool observe = true) noexcept : outer(std::exchange(active, observe ? this : nullptr)) {}
  ~NgxLoadReport() { active = outer; }
  NgxLoadReport(const NgxLoadReport&) = delete;
  NgxLoadReport& operator=(const NgxLoadReport&) = delete;
};

namespace internal {

inline RuntimeIdentity ParseRuntimeLog(std::string_view line, std::string_view feature) noexcept {
  constexpr std::string_view ORIGIN = "[NGXSecureLoadFeature:";
  constexpr std::string_view APP = "] app ";
  constexpr std::string_view VERSION = " version: ";
  const auto start = line.find(ORIGIN);
  if (start == line.npos) return {};
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
  if (line.find_first_of("\r\n") != line.npos) return {};

  // Core also reports RR, FG and NR snippets. Consume one complete record
  // in order so its version cannot be taken from a second feature's line.
  auto record = line.substr(start + ORIGIN.size());
  const auto source_line = record.find_first_not_of("0123456789");
  if (source_line == 0 || source_line == record.npos || !record.substr(source_line).starts_with(APP)) return {};
  record.remove_prefix(source_line + APP.size());
  const auto app_id = record.find_first_not_of("0123456789abcdefABCDEF");
  if (app_id == 0 || app_id == record.npos || !record.substr(app_id).starts_with(feature)) return {};
  record.remove_prefix(app_id + feature.size());
  const auto version = record.find(VERSION);
  if (version == 0 || version == record.npos || record.find(ORIGIN) != record.npos
      || record.find(" snippet: ") != record.npos) return {};
  auto digits = record.substr(version + VERSION.size());
  RuntimeIdentity identity{.evidence = RuntimeEvidence::NGX_LOG};
  for (auto* component : {&identity.major, &identity.minor, &identity.patch}) {
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), *component);
    if (parsed.ec != std::errc{}) return {};
    digits.remove_prefix(static_cast<size_t>(parsed.ptr - digits.data()));
    if (component != &identity.patch) {
      if (!digits.starts_with('.')) return {};
      digits.remove_prefix(1);
    }
  }
  return digits.empty() && identity.major != 0 ? identity : RuntimeIdentity{};
}

// NGX may log concurrently and provides neither a handle nor user data.
// Only synchronous reports inside this thread's actual SR Create can be
// attributed to it. A nested non-SR call temporarily masks the outer one.
struct NgxCreateReport : NgxLoadReport {
  static inline thread_local NgxCreateReport* current = nullptr;
  NgxCreateReport* previous;
  int preset = -1;
  bool applied = false;
  bool ambiguous = false;

  explicit NgxCreateReport(bool observe) noexcept
      : NgxLoadReport(observe), previous(std::exchange(current, observe ? this : nullptr)) {}
  ~NgxCreateReport() { current = previous; }
  NgxCreateReport(const NgxCreateReport&) = delete;
  NgxCreateReport& operator=(const NgxCreateReport&) = delete;
};

}  // namespace internal

// Installed only by the pinned owner of a public SDK Init. Never retain
// message storage or reference the session, host, or logging facilities.
inline void NVSDK_CONV ReceiveNgxLog(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature source) noexcept {
  auto* load = NgxLoadReport::active;
  if (load == nullptr || source != NVSDK_NGX_Feature_Reserved_Core || message == nullptr) return;
  const std::string_view line(message);
  load->runtime = MergeRuntime(load->runtime, internal::ParseRuntimeLog(line, " feature dlss snippet: "));
  load->video = MergeRuntime(load->video, internal::ParseRuntimeLog(line, " feature vsr snippet: "));
  auto* report = internal::NgxCreateReport::current;
  if (report == nullptr || report != load || report->ambiguous) return;

  // Per-mode app hints can also appear for RR. The Core reports the SR
  // model separately, including whether an override was actually applied.
  constexpr std::string_view MODEL = "Feature [SuperSampling] Override Reported: ModelPreset, Value: ";
  const auto position = line.find(MODEL);
  if (position == line.npos) return;
  if (line.find("Feature [") != position || line.substr(0, position).find_first_of("\r\n") != line.npos) {
    report->ambiguous = true;
    return;
  }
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
