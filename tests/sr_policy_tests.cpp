/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <cstdint>
#include <iostream>
#include <string_view>
#include <thread>

#include <bridge_params.hpp>
#include <sr/ngx_report.hpp>
#include <sr/policy.hpp>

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
  OwnedParameters parameters;
  parameters.Set(NVSDK_NGX_Parameter_PerfQualityValue, 1);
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
    Check(Value(parameters, HINT) == 10 && Value(parameters, MODE) == 1, "pass-through preserves game settings");
    return NVSDK_NGX_Result_Success;
  };
  Check(sr::ReadSettings() == sr::Settings{}, "native defaults");
  sr::CallCreate(sr::Api::DX11, DLSS, &parameters, &handle, &binding, original);
  Check(calls == 1 && binding.token != 0 && binding.api == sr::Api::DX11 && !sr::Snapshot().active,
        "successful create is not an evaluation");
  Check(Value(parameters, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced) == -1,
        "disabled policy never materializes absent hints");
  sr::preset = 8;
  sr::quality_mode = 7;
  Check(sr::ReadSettings() == sr::Settings{} && !sr::ValidPreset(8) && !sr::ValidQualityMode(7),
        "invalid input cannot become an override");
  sr::enabled = true;
  sr::preset = 11;
  sr::quality_mode = 3;
  const auto requested = sr::ReadSettings();
  Check(requested == sr::Settings{.enabled = true, .preset = 11, .quality = 2}, "Quality is NGX mode 2");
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
          "real create sees the selected quality and preset together");
    Check(Value(parameters, NVSDK_NGX_Parameter_OutWidth) == 1920 && Value(parameters, NVSDK_NGX_Parameter_Width) == 1280,
          "quality does not replace the game's dimensions");
    return NVSDK_NGX_Result_Success;
  };
  sr::CallCreate(sr::Api::VULKAN, DLSS, &parameters, &handle, &ignored, [&] {
    override_seen();
    return NVSDK_NGX_Result_Fail;
  });
  Check(ignored.token == 0 && calls == 6 && Value(parameters, HINT) == 10 && Value(parameters, MODE) == 1,
        "failed create restores overrides without a retry or a new token");
  sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &binding, override_seen);
  Check(calls == 7 && Value(parameters, HINT) == 10 && Value(parameters, MODE) == 1,
        "native SR preserves the game's map on success");
  Check(Value(parameters, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced) == 0,
        "missing hint returns to SDK Default after the override");
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 1152u);
  parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 648u);
  sr::ObserveEvaluation(binding, &parameters, NVSDK_NGX_Result_Success);
  const auto native = sr::Snapshot();
  Check(native.active && !native.pending && native.source == NATIVE && native.create_quality == 2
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
    const sr::SourceScope scope(source, requested);
    sr::ApplySettings(&parameters, requested);
    sr::Binding translated;
    sr::CallCreate(sr::Api::DX12, DLSS, &parameters, &handle, &translated, override_seen);
    sr::ObserveEvaluation(translated, &parameters, NVSDK_NGX_Result_Success);
    sr::Forget(binding);
    binding = translated;
    const auto current = sr::Snapshot();
    ffx += current.source == FFX;
    xess += current.source == XESS;
    Check(current.active && current.source == source && current.create_preset == 11 && current.requested == requested,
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
  Check(binding.api == sr::Api::VULKAN && binding.create_quality == -1 && binding.create_preset == -1
            && Value(parameters, MODE) == -1,
        "missing quality cannot be reported as a confirmed mode or active hint");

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
  if (failures != 0) return 1;
  std::cout << "SR policy PASS preset=" << native.create_preset << " quality=" << native.create_quality
            << " native=" << native.successes << " ffx=" << ffx << " xess=" << xess
            << " pending=" << pending.pending << " released=" << !released.active << '\n';
  return 0;
}
