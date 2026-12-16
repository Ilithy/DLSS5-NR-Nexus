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
  bool operator==(const Settings&) const = default;
};

inline constexpr bool ValidPreset(uint32_t value) { return value == 0 || (value >= 10 && value <= 13); }

inline Settings ReadSettings() {
  const auto hint = preset.load();
  return {.enabled = enabled.load(), .preset = (ValidPreset(hint) ? static_cast<int>(hint) : 0)};
}

// The translated dispatch owns this snapshot from scratch sizing through
// creation. A concurrent menu edit must only affect its next dispatch.
struct SourceScope {
  Source source;
  Settings settings;
  // State returned to the upscaler client, distinct from NGX's own UAV.
  uint32_t output_state;
  RuntimeIdentity runtime;
  GameMode game_mode;
  const SourceScope* previous;
  static inline thread_local const SourceScope* current = nullptr;

  SourceScope(Source origin, const Settings& requested, uint32_t output = UINT32_MAX, RuntimeIdentity identity = {},
              GameMode mode = GameMode::UNKNOWN)
      : source(origin), settings(requested), output_state(output), runtime(identity), game_mode(mode),
        previous(std::exchange(current, this)) {}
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
  GameMode game_mode = GameMode::UNKNOWN;
  bool render_confirmed = false;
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
  const auto applied = [](const Settings& settings) { return settings.enabled ? settings.preset : 0; };
  result.pending = result.active && applied(current) != applied(result.requested);
  return result;
}

inline RenderExtent ReadExtent(const NVSDK_NGX_Parameter* parameters, const char* width, const char* height,
                               const char* encoded_width = nullptr, const char* encoded_height = nullptr) {
  if (!parameters) return {};
  RenderExtent extent{};
  bool has_width = NVSDK_NGX_SUCCEED(parameters->Get(width, &extent.width));
  bool has_height = NVSDK_NGX_SUCCEED(parameters->Get(height, &extent.height));
  // A partial or zero-valued named pair must not borrow stale encoded axes.
  if (!has_width && !has_height && encoded_width && encoded_height) {
    has_width = NVSDK_NGX_SUCCEED(parameters->Get(encoded_width, &extent.width));
    has_height = NVSDK_NGX_SUCCEED(parameters->Get(encoded_height, &extent.height));
  }
  return has_width && has_height && extent.width && extent.height ? extent : RenderExtent{};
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
  // An absent hint is restored to the documented Default (0). The caller's
  // PerfQuality and dimensions are never rewritten during creation.
  struct Restore {
    NVSDK_NGX_Parameter* parameters;
    std::array<uint32_t, PRESET_KEYS.size()> hints{};
    bool restore_hints = false;
    ~Restore() {
      if (restore_hints) {
        for (size_t index = 0; index < PRESET_KEYS.size(); ++index) {
          parameters->Set(PRESET_KEYS[index], hints[index]);
        }
      }
    }
  } restore{.parameters = parameters};
  if (scope == nullptr && settings.enabled && settings.preset != 0) {
    restore.restore_hints = true;
    for (size_t index = 0; index < PRESET_KEYS.size(); ++index) {
      if (NVSDK_NGX_FAILED(parameters->Get(PRESET_KEYS[index], &restore.hints[index]))) {
        restore.hints[index] = NVSDK_NGX_DLSS_Hint_Render_Preset_Default;
      }
    }
    ApplySettings(parameters, settings);
  }
  const auto source = (scope != nullptr ? scope->source : Source::NATIVE);
  const bool native = source == Source::NATIVE;
  const auto render = ReadExtent(parameters, NVSDK_NGX_Parameter_Width, NVSDK_NGX_Parameter_Height,
                                 native ? NVSDK_NGX_EParameter_Width : nullptr, native ? NVSDK_NGX_EParameter_Height : nullptr);
  const auto output = ReadExtent(parameters, NVSDK_NGX_Parameter_OutWidth, NVSDK_NGX_Parameter_OutHeight,
                                 native ? NVSDK_NGX_EParameter_OutWidth : nullptr, native ? NVSDK_NGX_EParameter_OutHeight : nullptr);
  Binding request{
      .source = source,
      .api = api,
      .requested = settings,
      .render_width = render.width, .render_height = render.height,
      .output_width = output.width, .output_height = output.height,
      .runtime = scope != nullptr ? scope->runtime : RuntimeIdentity{},
      .game_mode = (scope != nullptr ? scope->game_mode : GameMode::UNKNOWN),
  };
  int quality = -1;
  auto mode_result = parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &quality);
  if (native && NVSDK_NGX_FAILED(mode_result)) {
    mode_result = parameters->Get(NVSDK_NGX_EParameter_PerfQualityValue, &quality);
  }
  if (NVSDK_NGX_SUCCEED(mode_result) && quality >= 0 && quality < static_cast<int>(PRESET_KEYS.size())) {
    request.create_quality = quality;
    if (native) {
      request.game_mode = GameModeFor(Source::NATIVE, static_cast<uint32_t>(quality));
    }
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
  // A creation extent may be a dynamic upper bound. Never combine one
  // evaluation axis with the other axis from the create record.
  const auto render = ReadExtent(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,
                                NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height);
  current.render_confirmed = NVSDK_NGX_SUCCEED(result) && render.width && render.height
      && render.width <= binding.output_width && render.height <= binding.output_height;
  if (current.render_confirmed) {
    current.render_width = render.width;
    current.render_height = render.height;
  }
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
