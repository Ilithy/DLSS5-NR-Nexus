/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <thread>

#include <bridge_params.hpp>
#include <sr/native_resolution.hpp>
#include <sr/ngx_report.hpp>
#include <sr/policy.hpp>

#include "sr_runtime_identity_cases.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
using renodx::addons::dlss5::bridge::OwnedParameters;

int failures = 0;

void Check(bool pass, std::string_view detail) {
  if (!pass) {
    std::cerr << "FAIL: " << detail << '\n';
    ++failures;
  }
}

int Value(const NVSDK_NGX_Parameter& parameters, const char* key) {
  int value = -1;
  return (NVSDK_NGX_SUCCEED(parameters.Get(key, &value)) ? value : -1);
}
}  // namespace

int main() {
  sr_runtime_identity_cases::Run(Check);
  OwnedParameters parameters;
  parameters.Set(NVSDK_NGX_Parameter_PerfQualityValue, 2);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality, 10u);
  parameters.Set(NVSDK_NGX_Parameter_Width, 1280u);
  parameters.Set(NVSDK_NGX_Parameter_Height, 720u);
  parameters.Set(NVSDK_NGX_Parameter_OutWidth, 1920u);
  parameters.Set(NVSDK_NGX_Parameter_OutHeight, 1080u);
  auto* handle = reinterpret_cast<NVSDK_NGX_Handle*>(&parameters);
  using enum sr::Source;
  constexpr auto DLSS = NVSDK_NGX_Feature_SuperSampling;
  constexpr auto HINT = NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality;
  constexpr auto MODE = NVSDK_NGX_Parameter_PerfQualityValue;
  sr::Binding binding;
  int calls = 0;
  const auto original = [&] {
    ++calls;
    Check(Value(parameters, HINT) == 10 && Value(parameters, MODE) == 2, "pass-through preserves game settings");
    return NVSDK_NGX_Result_Success;
  };
  Check(sr::ReadSettings() == sr::Settings{}, "native defaults");
  sr::CallCreate(sr::Api::DX11, DLSS, &parameters, &handle, &binding, original);
  Check(calls == 1 && binding.token != 0 && binding.api == sr::Api::DX11 && !sr::Snapshot().active,
        "successful create is not an evaluation");
  Check(Value(parameters, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced) == -1,
        "disabled policy never materializes absent hints");
  sr::preset = 8;
  Check(sr::ReadSettings() == sr::Settings{} && !sr::ValidPreset(8), "invalid input cannot become an override");
  sr::enabled = true;
  sr::preset = 11;
  const auto requested = sr::ReadSettings();
  Check(requested == sr::Settings{.enabled = true, .preset = 11}, "only the model hint is requested at creation");
  sr::Binding ignored;
  sr::CallCreate(sr::Api::DX12, NVSDK_NGX_Feature_FrameGeneration, &parameters, &handle, &ignored, original);
  sr::CallCreate(sr::Api::DX12, NVSDK_NGX_Feature_Reserved18, &parameters, &handle, &ignored, original);
  sr::CallCreate(sr::Api::DX12, NVSDK_NGX_Feature_RayReconstruction, &parameters, &handle, &ignored, original);
  sr::CallCreate(sr::Api::DX12, DLSS, nullptr, &handle, &ignored, original);
  sr::ObserveEvaluation(ignored, &parameters, NVSDK_NGX_Result_Success);
  Check(calls == 5 && ignored.token == 0 && sr::Snapshot().evaluations == 0,
        "unregistered, DirectCall, FG, RR and NR cannot claim SR");

  const auto override_seen = [&] {
    ++calls;
    Check(Value(parameters, MODE) == 2 && Value(parameters, HINT) == 11,
          "real create sees the game's original mode and the selected model hint");
    Check(Value(parameters, NVSDK_NGX_Parameter_OutWidth) == 1920 && Value(parameters, NVSDK_NGX_Parameter_Width) == 1280,
          "the preset does not replace the game's dimensions");
    return NVSDK_NGX_Result_Success;
  };
  sr::CallCreate(sr::Api::VULKAN, DLSS, &parameters, &handle, &ignored, [&] {
    override_seen();
    return NVSDK_NGX_Result_Fail;
  });
  Check(ignored.token == 0 && calls == 6 && Value(parameters, HINT) == 10 && Value(parameters, MODE) == 2,
        "failed create restores overrides without a retry or a new token");
  sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &binding, override_seen);
  Check(calls == 7 && Value(parameters, HINT) == 10 && Value(parameters, MODE) == 2,
        "native SR preserves the game's map on success");
  Check(Value(parameters, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced) == 0,
        "missing hint returns to SDK Default after the override");
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 1152u);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 648u);
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  const auto native = sr::Snapshot();
  Check(native.active && !native.pending && native.source == NATIVE && native.create_quality == 2
            && native.game_mode == sr::GameMode::QUALITY && native.render_confirmed
            && native.create_preset == 11 && native.evaluations == 1 && native.successes == 1
            && native.render_width == 1152 && native.render_height == 648
            && native.output_width == 1920 && native.output_height == 1080,
        "actual active rect and creation input belong to the evaluated handle");
  sr::enabled = false;
  const auto pending = sr::Snapshot();
  Check(pending.active && pending.pending && pending.create_preset == 11, "disabling native settings needs a rebuild");

  uint32_t ffx = 0;
  uint32_t xess = 0;
  for (const auto source : {FFX, XESS}) {
    const auto game_mode = (source == FFX ? sr::GameMode::UNKNOWN : sr::GameMode::ULTRA_QUALITY_PLUS);
    const sr::SourceScope scope(source, requested, UINT32_MAX, {}, game_mode);
    sr::ApplySettings(&parameters, requested);
    sr::Binding translated;
    sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &translated, override_seen);
    sr::ObserveEvaluation(translated, &parameters, NVSDK_NGX_Result_Success);
    sr::Forget(binding);
    binding = translated;
    const auto current = sr::Snapshot();
    ffx += current.source == FFX;
    xess += current.source == XESS;
    Check(current.active && current.source == source && current.game_mode == game_mode && current.create_quality == 2
              && current.create_preset == 11 && current.requested == requested,
          "translated dispatch keeps its own snapshot and survives stale release at the same address");
  }
  Check(sr::SourceScope::current == nullptr && calls == 9 && sr::Snapshot().successes == 3,
        "translation ends with one evaluation per dispatch");
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Fail);
  Check(!sr::Snapshot().active && sr::Snapshot().evaluations == 4 && sr::Snapshot().successes == 3,
        "failed evaluation is not an active SR result");
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  sr::Forget(binding);
  const auto released = sr::Snapshot();
  Check(!released.active && !released.pending, "release invalidates runtime and pending state");
  sr::enabled = true;
  parameters.Reset();
  sr::CallCreate(sr::Api::VULKAN, DLSS, &parameters, &handle, &binding, [&] {
    Check(Value(parameters, MODE) == -1 && Value(parameters, HINT) == 11,
          "a missing mode remains absent under an explicit hint");
    return NVSDK_NGX_Result_Success;
  });
  Check(binding.api == sr::Api::VULKAN && binding.game_mode == sr::GameMode::UNKNOWN
            && binding.create_quality == -1 && binding.create_preset == -1
            && Value(parameters, MODE) == -1,
        "missing quality cannot be reported as a confirmed mode or active hint");

  parameters.Set(MODE, 1);
  parameters.Set(NVSDK_NGX_Parameter_Width, 1920u);
  parameters.Set(NVSDK_NGX_Parameter_Height, 1080u);
  parameters.Set(NVSDK_NGX_Parameter_OutWidth, 3840u);
  parameters.Set(NVSDK_NGX_Parameter_OutHeight, 2160u);
  sr::global_ratio = 7500;
  sr::unified_ratio = true;
  sr::CallCreate(sr::Api::DX11, DLSS, &parameters, &handle, &binding, [&] {
    Check(Value(parameters, MODE) == 1 && Value(parameters, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced) == 11,
          "an explicit unified ratio preserves the game's Balanced mode and permits the model override");
    return NVSDK_NGX_Result_Success;
  });
  Check(binding.create_quality == 1 && binding.game_mode == sr::GameMode::BALANCED && binding.create_preset == 11,
        "Balanced belongs to this creation independently of the menu ratio");
  sr::unified_ratio = false;
  sr::global_ratio = 0;
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 1600u);
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  const auto partial = sr::Snapshot();
  Check(!partial.render_confirmed && partial.render_width == 1920 && partial.render_height == 1080 && !partial.pending,
        "a partial evaluation rectangle neither confirms nor mixes in a creation dimension");
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 900u);
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  const auto complete = sr::Snapshot();
  Check(complete.render_confirmed && complete.render_width == 1600 && complete.render_height == 900,
        "both evaluation dimensions confirm the actual frame input");
  sr::Forget(binding);
  parameters.Reset();

  {
    OwnedParameters legacy;
    legacy.Set(NVSDK_NGX_EParameter_PerfQualityValue, 1);
    legacy.Set(NVSDK_NGX_EParameter_Width, 1920u);
    legacy.Set(NVSDK_NGX_EParameter_Height, 1080u);
    legacy.Set(NVSDK_NGX_EParameter_OutWidth, 3840u);
    legacy.Set(NVSDK_NGX_EParameter_OutHeight, 2160u);
    const auto record = [&] {
      sr::Binding result;
      sr::CallCreate(sr::Api::DX12, DLSS, &legacy, &handle, &result, [] { return NVSDK_NGX_Result_Success; });
      return result;
    };
    auto encoded = record();
    Check(encoded.game_mode == sr::GameMode::BALANCED && encoded.render_width == 1920 && encoded.render_height == 1080
              && encoded.output_width == 3840 && encoded.output_height == 2160 && !encoded.render_confirmed
              && Value(legacy, NVSDK_NGX_Parameter_OutWidth) == -1,
          "native encoded creation dimensions are read without writing named keys");
    legacy.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 1600u);
    legacy.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 900u);
    sr::ObserveEvaluation(encoded, &legacy, NVSDK_NGX_Result_Success);
    const auto observed = sr::Snapshot();
    Check(observed.render_confirmed && observed.render_width == 1600 && observed.render_height == 900,
          "an encoded output bounds the evaluated subrect");
    sr::Forget(encoded);
    legacy.Set(NVSDK_NGX_Parameter_Width, 1280u);
    legacy.Set(NVSDK_NGX_Parameter_OutHeight, 1080u);
    const auto mixed = record();
    Check(!mixed.render_width && !mixed.render_height && !mixed.output_width && !mixed.output_height,
          "a partial named pair cannot be filled from encoded dimensions");
    legacy.Set(NVSDK_NGX_Parameter_Height, 720u);
    legacy.Set(NVSDK_NGX_Parameter_OutWidth, 1920u);
    const auto named = record();
    Check(named.render_width == 1280 && named.render_height == 720 && named.output_width == 1920 && named.output_height == 1080,
          "complete named pairs take precedence over older encoded dimensions");
  }

  constexpr auto MODEL_K = "[NGXOverrideStatusCallback:1] Feature [SuperSampling] Override Reported: ModelPreset, "
                           "Value: 11, Requested: Yes, Applied: No, Is Latest: No\r\n";
  constexpr auto MODEL_M = "Feature [SuperSampling] Override Reported: ModelPreset, "
                           "Value: 13, Requested: Yes, Applied: Yes, Is Latest: No";
  const auto log = [](const char* message, NVSDK_NGX_Feature source = NVSDK_NGX_Feature_Reserved_Core) {
    sr::ReceiveNgxLog(message, NVSDK_NGX_LOGGING_LEVEL_ON, source);
  };
  parameters.Set(MODE, 2);
  const auto create = [&](auto emit) {
    sr::Binding response;
    sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &response, [&] {
      emit();
      return NVSDK_NGX_Result_Success;
    });
    return response;
  };
  log(MODEL_M);
  const auto silent = create([&] {
    log(nullptr);
    log(MODEL_K, DLSS);
    log("Feature [RayReconstruction] Override Reported: ModelPreset, Value: 13, Requested: Yes, Applied: Yes");
    log("(Quality) Using App hint Preset K", DLSS);
    std::thread([&] { log(MODEL_M); }).join();
  });
  Check(silent.create_preset == 11 && silent.ngx_preset == -1 && !silent.ngx_preset_override,
        "hints, another thread, wrong component, and earlier reports cannot establish this model");
  const auto confirmed = create([&] {
    log(MODEL_K);
    const auto nested = create([&] { log(MODEL_M); });
    Check(nested.ngx_preset == 13 && nested.ngx_preset_override && nested.create_preset == 11,
          "the nested SR call owns only its explicit override");
    sr::CallCreate(sr::Api::DX12, NVSDK_NGX_Feature_RayReconstruction, &parameters, &handle, &ignored, [&] {
      log(MODEL_M);
      return NVSDK_NGX_Result_Success;
    });
    log(MODEL_K);
  });
  log(MODEL_M);
  sr::ObserveEvaluation(confirmed, &parameters, NVSDK_NGX_Result_Success);
  const auto evaluated = sr::Snapshot();
  Check(evaluated.token == confirmed.token && evaluated.ngx_preset == 11 && !evaluated.ngx_preset_override,
        "a duplicate Core report without an override belongs to the evaluated handle");
  for (const auto* other : {MODEL_M,
            "Feature [SuperSampling] Override Reported: ModelPreset, Value: 11, Requested: Yes, Applied: Yes",
            "Feature [SuperSampling] Override Reported: ModelPreset, Value: 11, Requested: Yes, Applied: Nonsense",
            "Feature [SuperSampling] Override Reported: ModelPreset, Value: 0, Requested: Yes, Applied: No",
            "Feature [SuperSampling] Override Reported: ModelPreset, Value: 11, Requested: No, Applied: No"}) {
    const auto ambiguous = create([&] {
      log(MODEL_K);
      log(other);
      log(MODEL_K);
    });
    Check(ambiguous.ngx_preset == -1 && !ambiguous.ngx_preset_override,
          "malformed, conflicting or unconfirmed reports remain unknown");
  }
  sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &ignored, [&] {
    log(MODEL_M);
    return NVSDK_NGX_Result_Fail;
  });
  const auto reused = create([] {});
  sr::ObserveEvaluation(reused, &parameters, NVSDK_NGX_Result_Success);
  Check(ignored.token == 0 && ignored.ngx_preset == -1 && sr::Snapshot().ngx_preset == -1,
        "neither a previous handle generation nor a failed creation leaks into the next result");
  {
    namespace resolution = sr::native_resolution;
    OwnedParameters query;
    void* const address = &parameters;
    constexpr auto SR_CALLBACK_KEY = NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback;
    constexpr auto LEGACY_CALLBACK_KEY = NVSDK_NGX_EParameter_DLSSOptimalSettingsCallback;
    query.Set(SR_CALLBACK_KEY, address);
    Check(resolution::Callback(&query) == address, "discover the public SR callback");
    query.Set(LEGACY_CALLBACK_KEY, static_cast<void*>(&query));
    Check(!resolution::Callback(&query), "conflicting public and encoded callbacks are ambiguous");
    query.Set(LEGACY_CALLBACK_KEY, address);
    Check(resolution::Callback(&query) == address, "the same callback may have two names");
    query.Set(NVSDK_NGX_Parameter_DLSSDOptimalSettingsCallback, address);
    Check(!resolution::Callback(&query), "reject an ambiguous Ray Reconstruction entry point");

    constexpr auto MIN_WIDTH = NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width;
    constexpr auto MIN_HEIGHT = NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height;
    constexpr auto MAX_WIDTH = NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width;
    constexpr auto MAX_HEIGHT = NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height;
    struct Query {
      int mode = 0;
      sr::RenderExtent original{1920, 1080};
      sr::RenderExtent minimum{1280, 720};
      sr::RenderExtent maximum{3200, 1800};
      bool legacy = false;
      bool fail = false;
      bool explicit_zero = false;
    };
    const auto run_query = [&](const Query& input) {
      query.Reset();
      const auto* width = (input.legacy ? NVSDK_NGX_EParameter_Width : NVSDK_NGX_Parameter_Width);
      const auto* height = (input.legacy ? NVSDK_NGX_EParameter_Height : NVSDK_NGX_Parameter_Height);
      const auto* mode = (input.legacy ? NVSDK_NGX_EParameter_PerfQualityValue : MODE);
      const auto* out_width = (input.legacy ? NVSDK_NGX_EParameter_OutWidth : NVSDK_NGX_Parameter_OutWidth);
      const auto* out_height = (input.legacy ? NVSDK_NGX_EParameter_OutHeight : NVSDK_NGX_Parameter_OutHeight);
      query.Set(input.legacy ? LEGACY_CALLBACK_KEY : SR_CALLBACK_KEY, address);
      query.Set(width, 3840u);
      query.Set(height, 2160u);
      query.Set(mode, input.mode);
      int queries = 0;
      const auto expected = (input.fail ? NVSDK_NGX_Result_FAIL_InvalidParameter : NVSDK_NGX_Result_Success);
      const auto result = resolution::GetOptimalSettings(&query, [&](NVSDK_NGX_Parameter* map) {
        ++queries;
        Check(map == &query && Value(*map, width) == 3840 && Value(*map, height) == 2160
                  && Value(*map, mode) == input.mode, "the game map, display dimensions and mode reach the SDK intact");
        map->Set(out_width, input.original.width);
        map->Set(out_height, input.original.height);
        map->Set(NVSDK_NGX_Parameter_Sharpness, .375f);
        const auto set_bound = [&](const char* key, uint32_t value) {
          if (value || input.explicit_zero) {
            map->Set(key, value);
          }
        };
        set_bound(MIN_WIDTH, input.minimum.width);
        set_bound(MIN_HEIGHT, input.minimum.height);
        set_bound(MAX_WIDTH, input.maximum.width);
        set_bound(MAX_HEIGHT, input.maximum.height);
        return expected;
      });
      Check(queries == 1 && result == expected && Value(query, mode) == input.mode
                && resolution::Callback(&query) == address, "one SDK query preserves its result, mode and callback");
      const auto preserved = [&](const char* key, uint32_t value) {
        return Value(query, key) == (value || input.explicit_zero ? static_cast<int>(value) : -1);
      };
      float sharpness = 0.f;
      Check(preserved(MIN_WIDTH, input.minimum.width) && preserved(MIN_HEIGHT, input.minimum.height)
                && preserved(MAX_WIDTH, input.maximum.width) && preserved(MAX_HEIGHT, input.maximum.height)
                && NVSDK_NGX_SUCCEED(query.Get(NVSDK_NGX_Parameter_Sharpness, &sharpness)) && sharpness == .375f,
            "DRS bounds and sharpness stay exactly as returned by the SDK, including absent fields");
      sr::RenderExtent returned{};
      Check(NVSDK_NGX_SUCCEED(query.Get(out_width, &returned.width))
                && NVSDK_NGX_SUCCEED(query.Get(out_height, &returned.height)), "the game can read its recommendation");
      // Mirror the NGX helper: the game first reads the recommendation,
      // then uses that value as the fallback for each absent dynamic axis.
      if (NVSDK_NGX_SUCCEED(result)) {
        auto maximum = returned;
        auto minimum = returned;
        query.Get(MAX_WIDTH, &maximum.width);
        query.Get(MAX_HEIGHT, &maximum.height);
        query.Get(MIN_WIDTH, &minimum.width);
        query.Get(MIN_HEIGHT, &minimum.height);
        const auto expected_range = [&](sr::RenderExtent bound) {
          if (!input.explicit_zero) {
            if (!bound.width) {
              bound.width = input.original.width;
            }
            if (!bound.height) {
              bound.height = input.original.height;
            }
          }
          return bound;
        };
        Check(minimum == expected_range(input.minimum) && maximum == expected_range(input.maximum),
              "the helper exposes the game's original dynamic range without widening or fixing it");
      }
      return returned;
    };

    constexpr sr::RenderExtent PERFORMANCE{1920, 1080};
    constexpr sr::RenderExtent BALANCED{2227, 1253};
    constexpr sr::RenderExtent QUALITY{2560, 1440};
    constexpr sr::RenderExtent UNIFIED{2880, 1620};
    const Query balanced{.mode = 1, .original = BALANCED};
    const Query quality{.mode = 2, .original = QUALITY};
    const auto previous = sr::SizeQuerySnapshot(NATIVE).size_queries;
    sr::game_ratios[static_cast<size_t>(sr::GameMode::PERFORMANCE)] = 6667;
    sr::game_ratios[static_cast<size_t>(sr::GameMode::QUALITY)] = 5000;
    sr::global_ratio = 7500;
    sr::enabled = false;
    Check(run_query({}) == PERFORMANCE && sr::SizeQuerySnapshot(NATIVE).size_queries == previous,
          "disabled policy passes through without recording");
    sr::enabled = true;
    Check(run_query(balanced) == BALANCED, "an unset Balanced ratio keeps the vendor recommendation");
    const auto unmodified = sr::SizeQuerySnapshot(NATIVE);
    Check(unmodified.size_queries == previous + 1 && unmodified.size_mode == 1
              && !unmodified.size_basis_points && unmodified.original == BALANCED && unmodified.returned == BALANCED,
          "enabled observation includes unmodified game queries");
    Check(run_query(quality) == PERFORMANCE && run_query({}) == QUALITY,
          "a menu querying different modes uses each mode's own ratio");
    const auto observed = sr::SizeQuerySnapshot(NATIVE);
    Check(observed.size_mode == 0 && observed.size_basis_points == 6667 && !observed.size_unified
              && observed.output == sr::RenderExtent{3840, 2160}
              && observed.minimum == sr::RenderExtent{1280, 720} && observed.maximum == sr::RenderExtent{3200, 1800}
              && observed.original == PERFORMANCE && observed.returned == QUALITY,
          "the original, recommended and dynamic sizes remain distinct");
    const auto prior_quality = sr::SizeQuerySnapshot(NATIVE, sr::GameMode::QUALITY);
    Check(prior_quality.size_mode == 2 && prior_quality.size_basis_points == 5000
              && prior_quality.original == QUALITY && prior_quality.returned == PERFORMANCE,
          "a later Performance query cannot overwrite the game's Quality record");
    sr::unified_ratio = true;
    Check(run_query(quality) == UNIFIED && run_query(balanced) == UNIFIED && run_query({}) == UNIFIED
              && sr::SizeQuerySnapshot(NATIVE, sr::GameMode::BALANCED).size_unified,
          "only the explicit unified setting applies a single ratio across game modes");
    const auto valid_queries = sr::SizeQuerySnapshot(NATIVE).size_queries;
    Check(run_query({.mode = 99}) == PERFORMANCE && run_query({.fail = true}) == PERFORMANCE
              && run_query({.original = {4096, 1080}}) == sr::RenderExtent{4096, 1080}
              && sr::SizeQuerySnapshot(NATIVE).size_queries == valid_queries,
          "unknown modes, SDK errors and invalid answers cannot report a successful override");
    sr::global_ratio = 0;
    Check(run_query(quality) == QUALITY, "a blank unified ratio leaves the SDK answer intact");
    sr::unified_ratio = false;
    Check(run_query({.legacy = true}) == QUALITY && Value(query, NVSDK_NGX_Parameter_OutWidth) == -1,
          "legacy encoded fields retain the per-mode setting and do not materialize named outputs");
    for (const auto& incomplete : {Query{.minimum = {}, .maximum = {}}, Query{.maximum = {}}, Query{.minimum = {}},
                                   Query{.minimum = {0, 720}}, Query{.minimum = {1280, 0}},
                                   Query{.maximum = {3200, 0}}, Query{.maximum = {0, 1800}},
                                   Query{.minimum = {}, .maximum = {}, .legacy = true},
                                   Query{.minimum = {1280, 0}, .explicit_zero = true}}) {
      const auto count = sr::SizeQuerySnapshot(NATIVE).size_queries;
      Check(run_query(incomplete) == PERFORMANCE, "missing or zero bounds keep the vendor recommendation");
      const auto unchanged = sr::SizeQuerySnapshot(NATIVE);
      Check(unchanged.size_queries == count + 1 && unchanged.original == PERFORMANCE && unchanged.returned == PERFORMANCE
                && unchanged.minimum == incomplete.minimum && unchanged.maximum == incomplete.maximum,
            "query history reports only supplied axes and no effective size change");
    }
    Check(run_query({.minimum = PERFORMANCE, .maximum = PERFORMANCE}) == PERFORMANCE
              && run_query({.maximum = {3200, 1439}}) == PERFORMANCE
              && run_query({.maximum = {2559, 1800}}) == PERFORMANCE
              && run_query({.maximum = {4096, 2160}}) == PERFORMANCE
              && run_query({.minimum = QUALITY, .maximum = PERFORMANCE}) == PERFORMANCE
              && run_query({.mode = 2, .original = QUALITY, .minimum = {1921, 1080}}) == QUALITY,
          "fixed, malformed or exceeded bounds preserve the entire original recommendation");
    Check(run_query({.maximum = QUALITY}) == QUALITY && run_query(balanced) == BALANCED,
          "inclusive bounds permit their exact endpoint without changing the next mode");
  }
  if (failures != 0) return 1;
  std::cout << "SR policy PASS preset=" << native.create_preset << " quality=" << native.create_quality
            << " native=" << native.successes << " ffx=" << ffx << " xess=" << xess
            << " pending=" << pending.pending << " released=" << !released.active << '\n';
  return 0;
}
