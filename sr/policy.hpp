/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include <nvsdk_ngx.h>

#include "driver.hpp"
#include "ngx_report.hpp"
#include "render_size.hpp"
#include "runtime_identity.hpp"
#include "source.hpp"

namespace renodx::addons::dlss5::sr {

enum class Api : uint8_t { DX12, DX11, VULKAN };

inline std::atomic_uint32_t preset{0};

struct Settings {
  bool enabled = false;
  int preset = 0;
  int quality = -1;
  bool operator==(const Settings&) const = default;
};

inline constexpr bool ValidPreset(uint32_t value) { return value == 0 || (value >= 10 && value <= 13); }

inline Settings ReadSettings() {
  const auto hint = preset.load();
  const auto mode = quality_mode.load();
  return {.enabled = enabled.load(),
          .preset = (ValidPreset(hint) ? static_cast<int>(hint) : 0),
          .quality = (ValidQualityMode(mode) ? static_cast<int>(mode) - 1 : -1)};
}

// The translated dispatch owns this snapshot from scratch sizing through
// creation. A concurrent menu edit must only affect its next dispatch.
struct SourceScope {
  Source source;
  Settings settings;
  // State returned to the upscaler client, distinct from NGX's own UAV.
  uint32_t output_state;
  RuntimeIdentity runtime;
  const SourceScope* previous;
  static inline thread_local const SourceScope* current = nullptr;

  SourceScope(Source origin, const Settings& requested, uint32_t output = UINT32_MAX, RuntimeIdentity identity = {})
      : source(origin), settings(requested), output_state(output), runtime(identity), previous(std::exchange(current, this)) {}
  ~SourceScope() { current = previous; }
  SourceScope(const SourceScope&) = delete;
  SourceScope& operator=(const SourceScope&) = delete;
};

inline constexpr std::array PRESET_KEYS = {
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality,
    NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,
};

inline void ApplySettings(NVSDK_NGX_Parameter* parameters, const Settings& settings) {
  if (parameters == nullptr || !settings.enabled) return;
  if (settings.quality >= 0 && settings.quality < static_cast<int>(PRESET_KEYS.size())) {
    parameters->Set(NVSDK_NGX_Parameter_PerfQualityValue, settings.quality);
  }
  if (settings.preset != 0 && ValidPreset(static_cast<uint32_t>(settings.preset))) {
    for (const auto* key : PRESET_KEYS) {
      parameters->Set(key, static_cast<unsigned int>(settings.preset));
    }
  }
}

// Owned by the same create record as the game's handle, never inferred
// from DLSS-like evaluation inputs. A reused handle receives a fresh token.
struct Binding {
  uint64_t token = 0;
  Source source = Source::NATIVE;
  Api api = Api::DX12;
  Settings requested;
  int create_preset = -1;
  int create_quality = -1;
  int ngx_preset = -1;
  bool ngx_preset_override = false;
  uint32_t render_width = 0;
  uint32_t render_height = 0;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  RuntimeIdentity runtime{};
};

struct Status : Binding {
  bool active = false;
  bool pending = false;
  uint64_t creates = 0;
  uint64_t evaluations = 0;
  uint64_t successes = 0;
  uint32_t last_result = 0;
};

struct Observation {
  std::shared_mutex mutex;
  Status status;
};
inline Observation observation;

inline Status Snapshot() {
  std::shared_lock lock(observation.mutex);
  auto result = observation.status;
  const auto current = ReadSettings();
  const auto applied = [](const Settings& settings) {
    return (settings.enabled ? std::pair{settings.preset, settings.quality} : std::pair{0, -1});
  };
  result.pending = result.active && applied(current) != applied(result.requested);
  return result;
}

inline uint32_t Dimension(const NVSDK_NGX_Parameter* parameters, const char* key, uint32_t fallback = 0) {
  uint32_t value = 0;
  if (parameters == nullptr || NVSDK_NGX_FAILED(parameters->Get(key, &value)) || value == 0) return fallback;
  return value;
}

template <typename Create>
inline NVSDK_NGX_Result CallCreate(Api api, NVSDK_NGX_Feature feature, NVSDK_NGX_Parameter* parameters,
                                   NVSDK_NGX_Handle** output_handle, Binding* binding, Create&& real,
                                   HMODULE feature_module = nullptr) {
  const auto invoke = [&](Binding* request) {
    internal::NgxCreateReport report(request != nullptr);
    const auto result = real();
    if (request != nullptr && NVSDK_NGX_SUCCEED(result) && *output_handle != nullptr) {
      request->runtime = ResolveRuntime(parameters, MergeRuntime(report.runtime, request->runtime), feature_module);
    }
    if (request != nullptr && !report.ambiguous && report.preset > 0) {
      request->ngx_preset = report.preset;
      request->ngx_preset_override = report.applied;
    }
    return result;
  };
  if (feature != NVSDK_NGX_Feature_SuperSampling || parameters == nullptr || output_handle == nullptr) return invoke(nullptr);
  const auto* scope = SourceScope::current;
  const auto settings = (scope != nullptr ? scope->settings : ReadSettings());
  // Preserve the SDK-owned map's identity. NGX has no per-key erase API.
  // An absent hint is restored to the documented Default (0). Never invent
  // a missing quality value on a native caller's incomplete parameter map.
  struct Restore {
    NVSDK_NGX_Parameter* parameters;
    std::array<uint32_t, PRESET_KEYS.size()> hints{};
    int quality = -1;
    bool restore_hints = false;
    ~Restore() {
      if (quality >= 0) {
        parameters->Set(NVSDK_NGX_Parameter_PerfQualityValue, quality);
      }
      if (restore_hints) {
        for (size_t index = 0; index < PRESET_KEYS.size(); ++index) {
          parameters->Set(PRESET_KEYS[index], hints[index]);
        }
      }
    }
  } restore{.parameters = parameters};
  if (scope == nullptr && settings.enabled) {
    auto overrides = settings;
    if (settings.quality >= 0 && (NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &restore.quality))
                                 || restore.quality < 0)) {
      overrides.quality = -1;
      restore.quality = -1;
    }
    if (settings.preset != 0) {
      restore.restore_hints = true;
      for (size_t index = 0; index < PRESET_KEYS.size(); ++index) {
        if (NVSDK_NGX_FAILED(parameters->Get(PRESET_KEYS[index], &restore.hints[index]))) {
          restore.hints[index] = NVSDK_NGX_DLSS_Hint_Render_Preset_Default;
        }
      }
    }
    ApplySettings(parameters, overrides);
  }
  Binding request{
      .source = (scope != nullptr ? scope->source : Source::NATIVE),
      .api = api,
      .requested = settings,
      .render_width = Dimension(parameters, NVSDK_NGX_Parameter_Width),
      .render_height = Dimension(parameters, NVSDK_NGX_Parameter_Height),
      .output_width = Dimension(parameters, NVSDK_NGX_Parameter_OutWidth),
      .output_height = Dimension(parameters, NVSDK_NGX_Parameter_OutHeight),
      .runtime = scope != nullptr ? scope->runtime : RuntimeIdentity{},
  };
  int quality = -1;
  if (NVSDK_NGX_SUCCEED(parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &quality))
      && quality >= 0 && quality < static_cast<int>(PRESET_KEYS.size())) {
    request.create_quality = quality;
    uint32_t hint = 0;
    if (NVSDK_NGX_SUCCEED(parameters->Get(PRESET_KEYS[quality], &hint)) && hint <= INT32_MAX) {
      request.create_preset = static_cast<int>(hint);
    }
  }
  const auto result = invoke(&request);
  if (NVSDK_NGX_SUCCEED(result) && *output_handle != nullptr) {
    std::unique_lock lock(observation.mutex);
    request.token = ++observation.status.creates;
    *binding = request;
  }
  return result;
}

inline void ObserveEvaluation(const Binding& binding, const NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Result result) {
  if (binding.token == 0) return;
  auto current = binding;
  current.render_width = Dimension(
      parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, binding.render_width);
  current.render_height = Dimension(
      parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, binding.render_height);
  bool changed = false;
  {
    std::unique_lock lock(observation.mutex);
    auto& status = observation.status;
    changed = status.token != current.token || status.active != NVSDK_NGX_SUCCEED(result);
    static_cast<Binding&>(status) = current;
    ++status.evaluations;
    status.last_result = static_cast<uint32_t>(result);
    status.active = NVSDK_NGX_SUCCEED(result);
    if (status.active) {
      ++status.successes;
    }
  }
  if (changed) {
    InvalidateDriverStatus();
  }
  if (NVSDK_NGX_SUCCEED(result) && (binding.requested.enabled || enabled.load())) {
    RequestDriverRefresh();
  }
}

inline void Forget(const Binding& binding) {
  if (binding.token == 0) return;
  {
    std::unique_lock lock(observation.mutex);
    if (binding.token != observation.status.token) return;
    observation.status.active = false;
  }
  InvalidateDriverStatus();
}

}  // namespace renodx::addons::dlss5::sr
