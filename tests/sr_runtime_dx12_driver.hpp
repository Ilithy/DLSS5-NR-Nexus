/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <nvsdk_ngx.h>
#include <sr/driver.hpp>

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <shared_mutex>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace sr_runtime_dx12_cases {

// This fixture owns SDK initialization. Preserve no callback text. NGX can
// report separate hints for several modes in the same Create call.
inline std::atomic_uint32_t preset_messages = 0;
inline std::atomic_uint32_t sr_preset_messages = 0;
inline std::atomic_uint32_t model_reports = 0;
inline std::atomic_uint32_t applied_reports = 0;
inline std::array<std::atomic_uint32_t, 7> hint_masks{};

inline constexpr NVSDK_NGX_LoggingInfo LOGGING_INFO{
    .LoggingCallback = +[](const char* text, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature source) {
      if (text == nullptr) return;
      const std::string_view line(text);
      if (line.find("Preset") == line.npos && line.find("preset") == line.npos) return;
      preset_messages.fetch_add(1, std::memory_order_relaxed);
      constexpr std::string_view report = "Feature [SuperSampling] Override Reported: ModelPreset, Value: ";
      if (const auto match = line.find(report); match != line.npos) {
        const auto number = line.substr(match + report.size());
        uint32_t value = 0;
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), value);
        if (parsed.ec == std::errc{} && value >= 1 && value <= 15) {
          model_reports.fetch_or(1u << value, std::memory_order_relaxed);
          if (number.find(", Applied: Yes,") != number.npos) {
            applied_reports.fetch_or(1u << value, std::memory_order_relaxed);
          }
        }
      }
      if (source != NVSDK_NGX_Feature_SuperSampling) return;
      sr_preset_messages.fetch_add(1, std::memory_order_relaxed);
      constexpr std::string_view hint = "Using App hint Preset ";
      const auto position = line.find(hint);
      if (position == line.npos || position + hint.size() >= line.size()) return;
      const char letter = line[position + hint.size()];
      if (letter < 'A' || letter > 'O') return;
      constexpr std::array<std::string_view, 6> modes{
          "(Perf)", "(Balanced)", "(Quality)", "(UltraPerf)", "(UltraQuality)", "(DLAA)"};
      size_t mode = 0;
      while (mode < modes.size() && line.find(modes[mode]) == line.npos) ++mode;
      hint_masks[mode].fetch_or(1u << (letter - 'A' + 1), std::memory_order_relaxed);
    },
    .MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_VERBOSE,
    .DisableOtherLoggingSinks = true};

inline void ReportDriver() {
  namespace sr = renodx::addons::dlss5::sr;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    sr::PumpDriverRefresh();
    {
      std::shared_lock lock(sr::internal::driver_cache.mutex);
      if (!sr::internal::driver_cache.busy && !sr::internal::driver_cache.requested.load()) break;
    }
    if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("NVAPI query timed out");
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const auto value = sr::DriverSnapshot();
  std::cout << "SR driver result=" << value.result << " sr_mask=" << value.sr_mask << " rr_mask=" << value.rr_mask
            << " preset=" << value.preset << " quality=" << value.quality << " ratio=" << value.ratio
            << " raw=" << value.reported_preset << '/' << value.reported_mode << '/' << value.reported_ratio
            << " model_mask=" << model_reports.exchange(0) << " applied_mask=" << applied_reports.exchange(0)
            << " preset_messages=" << preset_messages.exchange(0) << " sr_preset_messages=" << sr_preset_messages.exchange(0)
            << " app_hint_masks_by_mode";
  for (auto& mask : hint_masks) {
    std::cout << ' ' << mask.exchange(0);
  }
  std::cout << '\n';
}

}  // namespace sr_runtime_dx12_cases
