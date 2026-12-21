/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#define DEBUG_LEVEL_0

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <dlssnr.hpp>

#define NR_NEXUS_TEST_OUTPUT_RUNTIME_ONLY
#include "adaptive_ui_cases.hpp"
#undef NR_NEXUS_TEST_OUTPUT_RUNTIME_ONLY

// Only the ReShade host boundary is substituted. Production LoadConfiguration,
// raw section discovery, registry, typed getters and save decisions remain real.
// Expected integration API: bool internal::SavePresentRestoreScope(scope::Scope).
// The wrapper can select another function name with the same signature.
#ifndef CONFIG_TEST_SCOPE_SAVE
#define CONFIG_TEST_SCOPE_SAVE SavePresentRestoreScope
#endif

namespace {
namespace runtime = renodx::addons::dlss5::internal;
namespace scope = renodx::addons::dlss5::present_restore_scope;

constexpr const char* SCOPE_KEY = "NRPresentRestoreScope";
constexpr const char* VERSION_KEY = "NRPresentRestoreScopeConfigVersion";
std::filesystem::path base_directory;
std::string ini_path;
std::string failed_key;
uint32_t checks = 0;
uint32_t failures = 0;
uint32_t reads = 0;
uint32_t base_queries = 0;
uint32_t non_global_calls = 0;
bool probe_config_concurrency = false;
std::atomic_uint32_t live_config_calls = 0;
std::atomic_bool overlapping_config_calls = false;

struct ConfigCallScope {
  bool probing = probe_config_concurrency;

  ConfigCallScope() {
    if (!probing) return;
    if (live_config_calls.fetch_add(1) != 0) {
      overlapping_config_calls = true;
    }
    Sleep(1);
  }

  ~ConfigCallScope() {
    if (probing) {
      live_config_calls.fetch_sub(1);
    }
  }
};

struct WriteEvent {
  std::string key;
  std::string value;
  bool stored = false;
  bool pair_present_at_global = false;
};
std::vector<WriteEvent> writes;

void Check(bool condition, const char* description) {
  ++checks;
  if (condition) return;
  ++failures;
  std::cerr << "FAIL: " << description << '\n';
}

std::string Read(const char* key) {
  char value[4096]{};
  GetPrivateProfileStringA(runtime::kConfigSection, key, "<absent>", value, sizeof(value), ini_path.c_str());
  return value;
}

std::string Bytes() {
  std::ifstream file(ini_path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

bool WasWritten(const char* key) {
  return std::any_of(writes.begin(), writes.end(), [key](const WriteEvent& event) { return event.key == key; });
}

scope::Configuration Configuration() {
  std::shared_lock lock(runtime::present_restore_configuration.mutex);
  return runtime::present_restore_configuration.scope;
}

void CheckPair(const char* value) {
  Check(Read(SCOPE_KEY) == value, "persisted scope value");
  Check(Read(VERSION_KEY) == "1", "persisted scope schema 1");
}

void CheckInherited() {
  Check(Configuration().inherited, "production load uses CompatibilityInherited");
  Check(!WasWritten(SCOPE_KEY) && !WasWritten(VERSION_KEY), "load does not write scope pair");
}
}  // namespace

extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char* message) {
  std::cout << "production: " << message << '\n';
}

extern "C" __declspec(dllexport) bool ReShadeGetBasePath(char* path, size_t* size) {
  ++base_queries;
  const auto base = base_directory.string();
  if (!path) {
    *size = base.size() + 1;
  } else if (*size != 0) {
    const size_t copied = std::min(*size - 1, base.size());
    std::memcpy(path, base.data(), copied);
    path[copied] = '\0';
    *size = copied;
  }
  return true;
}

extern "C" __declspec(dllexport) bool ReShadeGetConfigValue(
    void*, reshade::api::effect_runtime* effect_runtime, const char* section,
    const char* key, char* value, size_t* size) {
  const ConfigCallScope config_call;
  ++reads;
  if (effect_runtime) ++non_global_calls;
  char buffer[32768]{};
  // Profile enumeration returns the same double-NUL convention as INI lists.
  const DWORD length = GetPrivateProfileStringA(section, key, "", buffer, sizeof(buffer), ini_path.c_str());
  if (length == 0) {
    *size = 0;
    return false;
  }
  // ReShade splits comma-separated config values into a NUL-separated list.
  if (section && key) {
    std::replace(buffer, buffer + length, ',', '\0');
  }
  // Match source/addon.cpp: a query includes an extra terminator; a read
  // reports bytes copied, including the last element's terminator.
  if (!value) {
    *size = length + 2;
  } else if (*size != 0) {
    const size_t copied = std::min(*size - 1, static_cast<size_t>(length) + 1);
    std::memcpy(value, buffer, copied);
    value[copied] = '\0';
    *size = copied;
  }
  return true;
}

extern "C" __declspec(dllexport) void ReShadeSetConfigValue(
    void*, reshade::api::effect_runtime* effect_runtime, const char* section,
    const char* key, const char* value) {
  const ConfigCallScope config_call;
  if (effect_runtime) ++non_global_calls;
  const bool stored = failed_key != key
                      && WritePrivateProfileStringA(section, key, value, ini_path.c_str()) != FALSE;
  WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.c_str());
  writes.push_back({.key = key, .value = (value ? value : "<deleted>"), .stored = stored,
                    .pair_present_at_global = Read(SCOPE_KEY) == "1" && Read(VERSION_KEY) == "1"
                        && Read("NRPresentSdrRestorePolicy") == "1"
                        && Read("NRPresentHdrPedestalPolicy") == "1"
                        && Read("NRDebugBypassSdrRestore") == "0"
                        && Read("NRDebugBypassHdrPedestal") == "0"});
}

int main(int argc, char** argv) {
  try {
    if (argc != 2) throw std::runtime_error("usage: configuration-tests.exe CASE (private cwd required)");
    const std::string test_case = argv[1];
    base_directory = std::filesystem::current_path();
    ini_path = (base_directory / "ReShade.ini").string();
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    const std::string policy_keys =
        "NRPresentSdrRestorePolicy=0\r\nNRPresentSdrRestoreConfigVersion=1\r\n"
        "NRSdrBlackRestore=2\r\nNRPresentHdrPedestalPolicy=2\r\n"
        "NRPresentHdrPedestalConfigVersion=1\r\nNRDisplayPedestal=2\r\n"
        "NRDebugBypassSdrRestore=1\r\nNRDebugBypassHdrPedestal=1\r\n";
    const std::string current_global = "ConfigVersion=" + std::to_string(runtime::kConfigVersion) + "\r\n";
    Check(runtime::kConfigVersion == 9, "production global schema is v9");
    const bool migration = test_case.starts_with("pre8-");
    std::string addon;
    if (migration) {
      addon = "ConfigVersion=7\r\nNRIntensity=0.75\r\nUnregisteredPersistentKnob=42\r\n"
              "NRDebugBypassSdrRestore=1\r\nNRDebugBypassHdrPedestal=1\r\n"
              "NRSdrBlackRestore=2\r\nNRDisplayPedestal=2\r\n";
      if (test_case != "pre8-legacy-key") {
        addon += "NRPresentRestoreScope=0\r\nNRPresentRestoreScopeConfigVersion=1\r\n"
                 "NRPresentSdrRestorePolicy=0\r\nNRPresentSdrRestoreConfigVersion=1\r\n"
                 "NRPresentHdrPedestalPolicy=0\r\nNRPresentHdrPedestalConfigVersion=1\r\n";
      }
      if (test_case == "pre8-future-scope") {
        addon.replace(addon.find("NRPresentRestoreScopeConfigVersion=1"),
                      std::strlen("NRPresentRestoreScopeConfigVersion=1"), "NRPresentRestoreScopeConfigVersion=99");
      }
      if (test_case == "pre8-future-policy") {
        addon.replace(addon.find("NRPresentSdrRestoreConfigVersion=1"),
                      std::strlen("NRPresentSdrRestoreConfigVersion=1"), "NRPresentSdrRestoreConfigVersion=99");
        addon.replace(addon.find("NRPresentHdrPedestalConfigVersion=1"),
                      std::strlen("NRPresentHdrPedestalConfigVersion=1"), "NRPresentHdrPedestalConfigVersion=99");
      }
      if (test_case == "pre8-malformed-sdr-version" || test_case == "pre8-future-sdr-version") {
        addon.replace(addon.find("NRPresentSdrRestoreConfigVersion=1"),
                      std::strlen("NRPresentSdrRestoreConfigVersion=1"),
                      (test_case == "pre8-malformed-sdr-version"
                           ? "NRPresentSdrRestoreConfigVersion=garbage" : "NRPresentSdrRestoreConfigVersion=99"));
      }
    } else if (test_case == "accumulation-existing-empty") {
      addon = "ConfigVersion=8\r\n" + policy_keys;
    } else if (test_case == "accumulation-only-legacy") {
      addon = "NRDetailStability=1\r\n";
    } else if (test_case == "accumulation-layered") {
      addon = "ConfigVersion=8\r\nNRLookMode=0\r\nNRDetailStability=0\r\n"
              "NRPass3LookFollowPass1=0\r\nNRPass3LookMode=1\r\nNRPass3LookStabilize=1\r\n"
              "NRPass3LookStabilizeMs=92\r\nNRPass3DetailStability=1\r\n"
              "NRPass4LookFollowPass1=1\r\nNRPass4LookMode=1\r\nNRPass4LookStabilize=2\r\n"
              "NRPass4LookStabilizeMs=111\r\nNRPass4DetailStability=1\r\n";
    } else if (test_case == "accumulation-explicit-current") {
      addon = "ConfigVersion=8\r\nNRLookMode=1\r\nNRLookStabilize=1\r\nNRLookStabilizeMs=60\r\n"
              "NREditAccumulationMode=2\r\nNREditAccumulationMs=87\r\nNREditAccumulationPreSR=0\r\n"
              "NRPass2LookFollowPass1=0\r\nNRPass2EditAccumulationMode=0\r\n"
              "NRPass3LookFollowPass1=0\r\nNRPass3EditAccumulationMode=3\r\n";
    } else if (test_case == "old-arbitrary") {
      addon = "UnregisteredPersistentKnob=42\r\n";
    } else if (test_case == "old-registry") {
      addon = current_global + "NRIntensity=0.75\r\n";
    } else if (test_case == "v8-legacy-key") {
      addon = current_global + "NRSdrBlackRestore=2\r\n"
              "NRPresentRestoreScope=0\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
    } else if (test_case == "new" || test_case == "fail-scope" || test_case == "fail-version"
               || test_case == "new-reload" || test_case == "empty-section"
               || test_case == "fail-sdr" || test_case == "fail-hdr" || test_case == "fail-bypass"
               || test_case == "fail-sdr-version" || test_case == "fail-hdr-version") {
      // Empty add-on settings; other ReShade sections do not make it an old add-on.
    } else {
      addon = current_global + policy_keys;
      if (test_case == "control-mask-depth") {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
      } else if (test_case == "native-prefg-resolution-config") {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n"
                 "NRExperimentalNativePreFgResolution=1\r\n";
      } else if (test_case == "presets") {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n"
                 "NeuralUplift=0\r\nNRIntensity=0.75\r\nNRPreset=1\r\nNRPasses=2\r\n"
                 "NRLookMode=1\r\nNRLookStrength=1.4\r\nNREditAccumulationMode=0\r\n"
                 "NRPass4LookFollowPass1=0\r\nNRPass4LookMode=1\r\nNRPass4LookStrength=0.42\r\n"
                 "UnregisteredPersistentKnob=42\r\nEnableHooks=0\r\nDX11Source=auto\r\n";
      } else if (test_case == "scope0" || test_case == "select" || test_case == "save-fail-scope"
          || test_case == "save-fail-version" || test_case == "reset") {
        addon += "NRPresentRestoreScope=0\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
        if (test_case == "reset") {
          addon += "UnregisteredPersistentKnob=42\r\nNREditAccumulationMode=0\r\nNRPass2EditAccumulationMode=3\r\n"
                   "NRHdrBrightnessProtection=0\r\n";
        }
      } else if (test_case == "scope1" || test_case == "online-update") {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
      } else if (test_case == "malformed-scope") {
        addon += "NRPresentRestoreScope=garbage\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
      } else if (test_case == "malformed-version") {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=garbage\r\n";
      } else if (test_case == "future-scope") {
        addon += "NRPresentRestoreScope=2\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
      } else if (test_case == "future-version") {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=99\r\n";
      } else if (test_case == "future-global" || test_case == "malformed-global") {
        addon = "ConfigVersion=" + std::string(test_case == "future-global" ? "999" : "garbage")
                + "\r\n" + policy_keys + "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
      } else if (test_case == "future-policy") {
        addon = current_global + "NRPresentSdrRestorePolicy=99\r\nNRPresentSdrRestoreConfigVersion=99\r\n"
                "NRPresentHdrPedestalPolicy=99\r\nNRPresentHdrPedestalConfigVersion=99\r\n"
                "NRPresentRestoreScope=0\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
      } else if (test_case.starts_with("pass-result-")) {
        addon = "ConfigVersion=8\r\n" + policy_keys;
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\nNRLookMode=1\r\nNRLookStrength=1.4\r\nNRLookHalo=0.3\r\nNRLookStabilize=1\r\nNRDetailStability=1\r\n";
        if (test_case == "pass-result-custom") {
          addon += "NRPass2LookFollowPass1=0\r\nNRPass2LookMode=1\r\nNRPass2LookStrength=0.4\r\nNRPass2LookHalo=0.8\r\nNRPass2LookStabilize=2\r\nNRPass2LookStabilizeMs=120\r\nNRPass2DetailStability=1\r\nNRPass3LookFollowPass1=0\r\nNRPass3LookMode=0\r\nNRPass3DetailStability=1\r\n";
        } else if (test_case == "pass-result-invalid") {
          addon += "NRPass2LookFollowPass1=0\r\nNRPass2LookMode=1\r\nNRPass2LookStrength=nan\r\nNRPass2LookHalo=99\r\nNRPass2LookDetailRadius=-1\r\nNRPass2LookStabilize=9\r\nNRPass2LookStabilizeMs=9999\r\nNRPass2DetailStability=9\r\nNRPass2EditAccumulationMode=99\r\nNRPass2EditAccumulationMs=9999\r\n";
        }
      } else if (test_case.starts_with("legacy-core-")) {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n"
                 "NRControlMaskUseCoreContext=1\r\nNRControlMaskEnabled=1\r\nNRHookPoint=";
        addon += (test_case == "legacy-core-render" ? "1" : test_case == "legacy-core-present" ? "2" : "0");
        addon += "\r\n";
      } else if (test_case == "capability-ui") {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
      } else if (test_case.starts_with("nr-resolution-") || test_case == "profiles") {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n"
                 "NRFollowInputRes=0\r\nNRResolutionScale=0.58\r\n";
        if (test_case == "nr-resolution-explicit") {
          addon += "NRPass2ResolutionMode=2\r\nNRPass2ResolutionScale=0.67\r\n"
                   "NRPass3ResolutionMode=1\r\nNRPass3ResolutionScale=0.5\r\n"
                   "NRPass4ResolutionMode=0\r\nNRPass4ResolutionScale=0.33\r\n";
        } else if (test_case == "nr-resolution-invalid") {
          addon += "NRPass2ResolutionMode=99\r\nNRPass2ResolutionScale=nan\r\n"
                   "NRPass3ResolutionMode=99\r\nNRPass3ResolutionScale=2\r\n"
                   "NRPass4ResolutionMode=99\r\nNRPass4ResolutionScale=0.1\r\n";
        }
      } else if (test_case.starts_with("nr-stage-")) {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\nNRHookPoint=1\r\nNRPreset=1\r\nNRPass2Preset=2\r\nNRPass2FollowPass1=1\r\nNRPass2LookFollowPass1=1\r\n";
        if (test_case == "nr-stage-explicit") {
          addon += "NRPass2Stage=2\r\nNRPass3Stage=0\r\nNRPass4Stage=3\r\n";
        } else if (test_case == "nr-stage-invalid") {
          addon += "NRPass2Stage=99\r\nNRPass3Stage=99\r\nNRPass4Stage=99\r\n";
        }
      } else if (test_case.starts_with("nr-model-")) {
        addon += "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n";
        if (test_case == "nr-model-explicit") {
          addon += "NRPreset=1\r\nNRPass2Preset=2\r\nNRPass3Preset=1\r\nNRPass4Preset=0\r\nNRPass2FollowPass1=1\r\n";
        } else if (test_case == "nr-model-invalid") {
          addon += "NRPreset=99\r\nNRPass2Preset=99\r\nNRPass3Preset=3\r\n";
        } else if (test_case == "nr-model-legacy") {
          addon += "NRPreset=3\r\nNRPass2Preset=2\r\n";
        }
      } else if (test_case == "incomplete-pair") {
        addon += "NRPresentRestoreScope=1\r\n";
      } else {
        throw std::runtime_error("unknown case: " + test_case);
      }
    }
    // Existing restore-policy cases model a configuration whose independent
    // XeFG default migration has already completed. Fresh cases exercise it.
    if (!addon.empty()) addon += "NRPresentBlockHudlessConfigVersion=1\r\n";
    if (test_case != "new-reload") {
      std::ofstream fixture(ini_path, std::ios::binary | std::ios::trunc);
      fixture << "[GENERAL]\r\nPresetPath=other.ini\r\n[OTHER.ADDON]\r\nPersistent=17\r\n";
      if (!addon.empty() || test_case == "empty-section") fixture << "[RenoDX.DLSS5]\r\n" << addon;
      if (!fixture) throw std::runtime_error("fixture write failed");
    }
    const auto before = Bytes();
    if (test_case == "fail-scope" || test_case == "pre8-fail-scope") failed_key = SCOPE_KEY;
    if (test_case == "fail-version") failed_key = VERSION_KEY;
    if (test_case == "pre8-fail-sdr" || test_case == "fail-sdr") failed_key = "NRPresentSdrRestorePolicy";
    if (test_case == "pre8-fail-hdr" || test_case == "fail-hdr") failed_key = "NRPresentHdrPedestalPolicy";
    if (test_case == "pre8-fail-bypass" || test_case == "fail-bypass") failed_key = "NRDebugBypassHdrPedestal";
    if (test_case == "pre8-fail-sdr-bypass") failed_key = "NRDebugBypassSdrRestore";
    if (test_case == "fail-sdr-version") failed_key = "NRPresentSdrRestoreConfigVersion";
    if (test_case == "fail-hdr-version") failed_key = "NRPresentHdrPedestalConfigVersion";
    runtime::LoadConfiguration();
    if (test_case == "future-global" || test_case == "malformed-global") {
      namespace updater = renodx::addons::dlss5::update;
      const auto original_create = updater::internal::service.create_thread;
      updater::internal::service.create_thread = +[](LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE,
                                                     LPVOID, DWORD, LPDWORD) -> HANDLE {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
      };
      const auto before_update = Bytes();
      const auto before_writes = writes.size();
      runtime::OnUpdateInit(nullptr);
      runtime::OnUpdatePresent(nullptr);
      updater::internal::service.create_thread = original_create;
      Check(Bytes() == before_update && writes.size() == before_writes,
            "automatic update cooldown preserves future or invalid global configuration read-only protection");
    }
#include "update_configuration_cases.hpp"
    if (test_case == "nr-resolution-adaptive") {
      Check(!runtime::nr_adaptive_enabled.load() && runtime::nr_adaptive_target_fps.load() == 60.f
                && runtime::nr_adaptive_min_scale.load() == .67f && runtime::nr_adaptive_selected_levels.load() == 0
                && !runtime::nr_adaptive_limited_residency.load() && runtime::kSetAdaptiveResourceStrategy.Get() == 0.f,
            "adaptive resolution defaults to Off, 60 output FPS and 67 percent relative minimum");
      const auto original = runtime::profile_ui::Snapshot();
      runtime::kSetAdaptiveEnabled.Commit(1.f);
      runtime::kSetAdaptiveTargetFps.Commit(120.f);
      runtime::kSetAdaptiveMinScale.Commit(.5f);
      runtime::kSetAdaptiveLevelCount.Commit(15.f);
      runtime::kSetAdaptiveLimitedResidency.Commit(1.f);
      runtime::LoadConfiguration();
      Check(runtime::nr_adaptive_enabled.load() && runtime::nr_adaptive_target_fps.load() == 120.f
                && runtime::nr_adaptive_min_scale.load() == .5f && runtime::nr_adaptive_selected_levels.load() == 15
                && runtime::nr_adaptive_limited_residency.load(),
            "adaptive preferences persist and reload through production settings");
      const auto saved = runtime::profile_ui::Snapshot();
      Check(saved.at("NRAdaptiveEnabled") == true && saved.at("NRAdaptiveTargetFPS") == 120.f
                && saved.at("NRAdaptiveMinScale") == .5f && saved.at("NRAdaptiveLevelCount") == 15
                && saved.at("NRAdaptiveLimitedResidency") == true,
            "profiles include adaptive preferences without transient levels or statistics");
      std::string error;
      Check(runtime::profile_ui::ApplySnapshot(original, &error), "profile undo restores adaptive preferences");
      Check(!runtime::nr_adaptive_enabled.load() && runtime::nr_adaptive_target_fps.load() == 60.f
                && runtime::nr_adaptive_selected_levels.load() == 0 && !runtime::nr_adaptive_limited_residency.load(),
            "profile undo restores the original adaptive toggle and target");
      Check(runtime::profile_ui::ApplySnapshot(saved, &error), "profile redo restores adaptive preferences");
      Check(runtime::nr_adaptive_limited_residency.load() && runtime::nr_adaptive_selected_levels.load() == 15,
            "profile redo restores preparation mode without reducing the logical level count");
      Check(WritePrivateProfileStringA(runtime::kConfigSection, "NRAdaptiveTargetFPS", "nan", ini_path.c_str())
                && WritePrivateProfileStringA(runtime::kConfigSection, "NRAdaptiveMinScale", "2", ini_path.c_str()),
            "write invalid adaptive preference fixture");
      runtime::LoadConfiguration();
      Check(runtime::nr_adaptive_target_fps.load() == 60.f && runtime::nr_adaptive_min_scale.load() == 1.f,
            "adaptive target rejects non-finite values and minimum is bounded");
      Check(WritePrivateProfileStringA(runtime::kConfigSection, "NRAdaptiveTargetFPS", "20", ini_path.c_str()),
            "write old target lower-bound fixture");
      runtime::LoadConfiguration();
      Check(runtime::nr_adaptive_target_fps.load() == 30.f, "configuration target lower bound is 30 FPS");
      auto invalid_target = saved;
      invalid_target["NRAdaptiveTargetFPS"] = 20.f;
      Check(!runtime::profile_ui::ApplySnapshot(invalid_target, &error), "preset target below 30 FPS is rejected");
      auto invalid_count = saved;
      invalid_count["NRAdaptiveLevelCount"] = 16;
      Check(!runtime::profile_ui::ApplySnapshot(invalid_count, &error), "preset count outside the offered range is rejected");
      auto invalid_mode = saved;
      invalid_mode["NRAdaptiveLimitedResidency"] = 2;
      Check(!runtime::profile_ui::ApplySnapshot(invalid_mode, &error), "preparation mode requires a boolean preset value");
      namespace presets = renodx::addons::dlss5::presets;
      const auto* strategy_key = runtime::kSetAdaptiveResourceStrategy.key;
      for (const uint32_t strategy : {1u, 2u, 3u, 0u}) {
        const presets::Document preset{.scope = presets::Scope::FULL, .settings = {{strategy_key, strategy}}};
        Check(runtime::preset_ui::Apply(preset, true, false, &error), "Full preset applies explicit resource strategy");
        runtime::LoadConfiguration();
        Check(runtime::preset_ui::ReadSetting(strategy_key) == strategy
                  && runtime::profile_ui::Snapshot().at(strategy_key) == strategy
                  && runtime::nr_adaptive_limited_residency.load() && runtime::nr_adaptive_selected_levels.load() == 15,
              "Strategy persists through INI reload, preserving preparation mode and the chosen level count");
        const auto captured = runtime::preset_ui::Capture(presets::Scope::QUALITY, {{"name", "Resource strategy"}});
        Check(captured.settings.at(strategy_key) == strategy, "Quality export includes the exact strategy, including zero");
        if (strategy == 3) {
          Check(presets::WriteFile(std::filesystem::absolute(base_directory / "resource-strategy.nrnexus.json"), captured, true, &error),
              "Export current resource strategy for the v0.6.0 reader");
        }
      }
      runtime::kSetAdaptiveResourceStrategy.Commit(2.f);
      Check(runtime::profile_ui::ApplySnapshot({{"NRAdaptiveLimitedResidency", true}}, &error)
                && runtime::kSetAdaptiveResourceStrategy.Get() == 2.f,
            "A partial legacy preset preserves the current resource strategy");
      for (const auto* value : {"-1", "4", "1.5", "2junk"}) {
        Check(WritePrivateProfileStringA(runtime::kConfigSection, strategy_key, value, ini_path.c_str()), "Write an invalid strategy to the real INI fixture");
        runtime::LoadConfiguration();
        Check(runtime::kSetAdaptiveResourceStrategy.Get() == 0.f && runtime::nr_adaptive_limited_residency.load(),
              "Invalid resource strategy falls back to the saved ordinary preparation mode");
      }
      for (const presets::Json invalid : {presets::Json(-1), presets::Json(4), presets::Json(1.5), presets::Json(true)}) {
        const presets::Document preset{.scope = presets::Scope::FULL, .settings = {{strategy_key, invalid}}};
        const auto preview = runtime::preset_ui::Preview(preset, true);
        const auto row = std::ranges::find_if(preview, [&](const auto& item) { return item.key == strategy_key; });
        Check(row != preview.end() && !row->apply && std::string_view(row->status) == "Invalid value"
                  && !runtime::profile_ui::ApplySnapshot(preset.settings, &error),
              "Preset preview and profile application reject invalid strategy values");
      }
      runtime::ResetSettings({runtime::kPerformanceSettings});
      Check(!runtime::nr_adaptive_enabled.load() && runtime::nr_adaptive_target_fps.load() == 60.f
                && runtime::nr_adaptive_min_scale.load() == .67f && runtime::nr_adaptive_selected_levels.load() == 0
                && !runtime::nr_adaptive_limited_residency.load(),
            "performance reset restores all adaptive defaults");
      // This CPU-only fixture has no active graphics API for a new manual
      // resolution capability decision. Restore its original stored inputs.
      runtime::kSetFollowInputRes.Commit(original.at("NRFollowInputRes").get<bool>() ? 1.f : 0.f);
      runtime::kSetResolutionScale.Commit(original.at("NRResolutionScale").get<float>());
      runtime::LoadConfiguration();
    }
    if (test_case == "control-mask-depth") {
      auto check_motion = [](const auto& mask, bool enabled, float start, float end, const char* description) {
        Check(mask.motion_enabled == enabled && mask.motion_start == start && mask.motion_end == end, description);
      };
      for (uint32_t pass = 0; pass < runtime::kMaxNrPasses; ++pass) {
        check_motion(runtime::ResolveControlMaskParameters(pass), false, 16.f, 160.f,
                     "missing motion settings resolve to defaults");
      }
      for (const std::string prefix : {std::string("NR"), std::string("NRPass2"),
                                       std::string("NRPass3"), std::string("NRPass4")}) {
        Check(runtime::preset_ui::ReadSetting(prefix + "ControlMaskMotionEnabled") == false
                  && runtime::preset_ui::ReadSetting(prefix + "ControlMaskMotionStart") == 16.f
                  && runtime::preset_ui::ReadSetting(prefix + "ControlMaskMotionEnd") == 160.f,
              "missing stored motion settings use defaults for every pass");
      }
      auto write_motion = [&](const char* prefix, const char* enabled, const char* start, const char* end) {
        for (const auto& [suffix, value] : {std::pair{"ControlMaskMotionEnabled", enabled},
                                            std::pair{"ControlMaskMotionStart", start},
                                            std::pair{"ControlMaskMotionEnd", end}}) {
          Check(WritePrivateProfileStringA(runtime::kConfigSection, (std::string(prefix) + suffix).c_str(),
                                           value, ini_path.c_str()) != FALSE, "write motion fixture");
        }
      };
      runtime::kSetControlMaskMotionEnabled.Commit(1.f);
      runtime::kSetControlMaskMotionStart.Commit(4.f);
      runtime::kSetControlMaskMotionEnd.Commit(32.f);
      runtime::LoadConfiguration();
      check_motion(runtime::ResolveControlMaskParameters(0), true, 4.f, 32.f, "saved motion values reload");
      write_motion("NR", "1", "0", "256");
      runtime::LoadConfiguration();
      check_motion(runtime::ResolveControlMaskParameters(0), true, 0.f, 256.f, "motion range endpoints are valid");
      struct MotionRangeCase {
        const char* start;
        const char* end;
        float expected_start;
        float expected_end;
      };
      for (const auto& range : {MotionRangeCase{"nan", "32", 16.f, 32.f},
                                MotionRangeCase{"4", "inf", 4.f, 160.f},
                                MotionRangeCase{"32", "4", 32.f, 4.f},
                                MotionRangeCase{"4", "4", 4.f, 4.f}}) {
        write_motion("NR", "1", range.start, range.end);
        runtime::LoadConfiguration();
        check_motion(runtime::ResolveControlMaskParameters(0), true, range.expected_start, range.expected_end,
                     "motion endpoints sanitize separately and retain finite ordering");
      }
      write_motion("NR", "1", "4", "32");
      write_motion("NRPass2", "0", "8", "64");
      write_motion("NRPass3", "0", "12", "96");
      Check(WritePrivateProfileStringA(runtime::kConfigSection, "NRPass2ControlMaskFollowPass1", "0", ini_path.c_str()) != FALSE
                && WritePrivateProfileStringA(runtime::kConfigSection, "NRPass3ControlMaskFollowPass1", "1", ini_path.c_str()) != FALSE,
            "write motion inheritance fixtures");
      runtime::LoadConfiguration();
      check_motion(runtime::ResolveControlMaskParameters(1), false, 8.f, 64.f, "pass 2 resolves independent motion values");
      check_motion(runtime::ResolveControlMaskParameters(2), true, 4.f, 32.f, "pass 3 inherits global motion values");

      namespace motion_presets = renodx::addons::dlss5::presets;
      namespace motion_adapter = runtime::preset_ui;
      motion_presets::Document motion_document;
      motion_document.scope = motion_presets::Scope::FULL;
      for (const std::string prefix : {std::string("NR"), std::string("NRPass2"),
                                       std::string("NRPass3"), std::string("NRPass4")}) {
        for (const char* suffix : {"ControlMaskMotionEnabled", "ControlMaskMotionStart", "ControlMaskMotionEnd"}) {
          const auto key = prefix + suffix;
          Check(motion_presets::FindRule(key) != nullptr, "motion preset field is discoverable");
          motion_document.settings[key] = std::string_view(suffix).ends_with("Enabled")
              ? motion_presets::Json(true) : motion_presets::Json(std::string_view(suffix).ends_with("Start") ? 6.f : 48.f);
        }
      }
      std::string motion_error;
      const bool motion_applied = motion_adapter::Apply(motion_document, true, false, &motion_error);
      if (!motion_applied) std::cerr << "Motion preset apply: " << motion_error << '\n';
      Check(motion_applied, "motion preset applies");
      if (motion_applied) {
        const auto motion_capture = motion_adapter::Capture(motion_presets::Scope::FULL, {});
        for (const auto& [key, value] : motion_document.settings.items()) {
          Check(motion_capture.settings.contains(key) && motion_capture.settings[key] == value,
                "motion preset capture preserves applied fields");
        }
        runtime::LoadConfiguration();
        check_motion(runtime::ResolveControlMaskParameters(0), true, 6.f, 48.f, "applied motion preset survives reload");
        check_motion(runtime::ResolveControlMaskParameters(1), true, 6.f, 48.f, "independent pass motion preset survives reload");
      }
      for (const float saved_end : {16.f, 174.56f}) {
        motion_presets::Document legacy_motion;
        legacy_motion.scope = motion_presets::Scope::FULL;
        const float expected_start = (saved_end == 16.f ? 16.f : 2.f);
        const float expected_end = (saved_end == 16.f ? 160.f : saved_end);
        for (uint32_t pass = 0; pass < runtime::kMaxNrPasses; ++pass) {
          legacy_motion.settings[pass == 0 ? runtime::kSetControlMaskMotionStart.key
              : runtime::kSetPassControlMaskMotionStart[pass - 1].key] = 2.f;
          legacy_motion.settings[pass == 0 ? runtime::kSetControlMaskMotionEnd.key
              : runtime::kSetPassControlMaskMotionEnd[pass - 1].key] = saved_end;
        }
        for (const auto& row : motion_adapter::Preview(legacy_motion, true)) {
          if (!legacy_motion.settings.contains(row.key)) continue;
          Check(row.after == (row.key.ends_with("MotionStart") ? expected_start : expected_end),
                "motion preset preview migrates exact old pairs and preserves custom endpoints for every pass");
        }
        Check(motion_adapter::Apply(legacy_motion, true, false, &motion_error), "motion range preset applies");
        runtime::LoadConfiguration();
        const auto captured = motion_adapter::Capture(motion_presets::Scope::FULL, {});
        for (const auto& [key, value] : legacy_motion.settings.items()) {
          Check(captured.settings.at(key) == (key.ends_with("MotionStart") ? expected_start : expected_end),
                "motion preset apply, persistence and capture agree with normalized preview");
        }
      }

      constexpr float near_default = 0.9999f;
      constexpr float far_default = 0.99995f;
      auto check_pair = [](float near_value, float far_value, float expected_near, float expected_far, const char* description) {
        Check(near_value == expected_near && far_value == expected_far, description);
      };
      auto check_all = [&](float expected_near, float expected_far, const char* description) {
        check_pair(runtime::control_mask_depth_near.load(), runtime::control_mask_depth_far.load(),
                   expected_near, expected_far, description);
        for (const auto& mask : runtime::pass_control_mask) {
          check_pair(mask.depth_near.load(), mask.depth_far.load(), expected_near, expected_far, description);
        }
      };
      auto set_all = [&](const char* near_value, const char* far_value) {
        for (const std::string prefix : {std::string("NR"), std::string("NRPass2"),
                                        std::string("NRPass3"), std::string("NRPass4")}) {
          Check(WritePrivateProfileStringA(runtime::kConfigSection, (prefix + "ControlMaskDepthNear").c_str(),
                                          near_value, ini_path.c_str()) != FALSE, "write depth near fixture");
          Check(WritePrivateProfileStringA(runtime::kConfigSection, (prefix + "ControlMaskDepthFar").c_str(),
                                          far_value, ini_path.c_str()) != FALSE, "write depth far fixture");
        }
        runtime::LoadConfiguration();
      };
      check_all(near_default, far_default, "missing depth values use new defaults");
      check_pair(runtime::kSetControlMaskDepthNear.fallback, runtime::kSetControlMaskDepthFar.fallback,
                 near_default, far_default, "global setting fallbacks use new defaults");
      for (uint32_t pass = 0; pass < runtime::kMaxNrPasses - 1; ++pass) {
        check_pair(runtime::kSetPassControlMaskDepthNear[pass].fallback, runtime::kSetPassControlMaskDepthFar[pass].fallback,
                   near_default, far_default, "pass setting fallbacks use new defaults");
      }
      set_all("0.7", "0.9");
      check_all(near_default, far_default, "legacy depth pair migrates to new defaults");
      set_all("0.7", "0.91");
      check_all(0.7f, 0.91f, "legal custom pair with legacy near is preserved");
      set_all("0.8", "0.9");
      check_all(0.8f, 0.9f, "legal custom pair with legacy far is preserved");
      set_all("0.9", "0.9");
      check_all(near_default, far_default, "equal depth values use new defaults");
      set_all("0.95", "0.8");
      check_all(near_default, far_default, "reversed depth values use new defaults");
      set_all("-1", "2");
      check_all(0.f, 1.f, "out-of-range finite depth values retain the existing clamp policy");
      set_all("0.2", "0.8");
      Check(WritePrivateProfileStringA(runtime::kConfigSection, "NRPass2ControlMaskFollowPass1", "0", ini_path.c_str()) != FALSE
                && WritePrivateProfileStringA(runtime::kConfigSection, "NRPass2ControlMaskDepthNear", "0.3", ini_path.c_str()) != FALSE
                && WritePrivateProfileStringA(runtime::kConfigSection, "NRPass2ControlMaskDepthFar", "0.7", ini_path.c_str()) != FALSE
                && WritePrivateProfileStringA(runtime::kConfigSection, "NRPass4ControlMaskFollowPass1", "1", ini_path.c_str()) != FALSE
                && WritePrivateProfileStringA(runtime::kConfigSection, "NRPass4ControlMaskDepthNear", "0.4", ini_path.c_str()) != FALSE
                && WritePrivateProfileStringA(runtime::kConfigSection, "NRPass4ControlMaskDepthFar", "0.6", ini_path.c_str()) != FALSE,
            "write independent and inherited pass fixtures");
      runtime::LoadConfiguration();
      const auto pass2 = runtime::ResolveControlMaskParameters(1);
      const auto pass4 = runtime::ResolveControlMaskParameters(3);
      check_pair(pass2.depth_near, pass2.depth_far, 0.3f, 0.7f, "pass 2 resolves independent depth values");
      check_pair(pass4.depth_near, pass4.depth_far, 0.2f, 0.8f, "pass 4 inherits global depth values");
      check_pair(runtime::pass_control_mask[2].depth_near.load(), runtime::pass_control_mask[2].depth_far.load(),
                 0.4f, 0.6f, "inheritance preserves pass 4 stored custom values");
      namespace adapter = runtime::preset_ui;
      namespace presets = renodx::addons::dlss5::presets;
      presets::Document document;
      document.scope = presets::Scope::FULL;
      for (uint32_t pass = 0; pass < runtime::kMaxNrPasses; ++pass) {
        document.settings[pass == 0 ? runtime::kSetControlMaskDepthNear.key : runtime::kSetPassControlMaskDepthNear[pass - 1].key] = 0.7f;
        document.settings[pass == 0 ? runtime::kSetControlMaskDepthFar.key : runtime::kSetPassControlMaskDepthFar[pass - 1].key] = 0.9f;
      }
      for (const auto& row : adapter::Preview(document, true)) {
        if (!document.settings.contains(row.key)) continue;
        Check(row.after.get<float>() == (row.key.ends_with("DepthNear") ? near_default : far_default),
              "legacy preset preview shows migrated endpoints");
      }
      std::string import_error;
      Check(adapter::Apply(document, true, false, &import_error), "legacy depth preset applies");
      check_all(near_default, far_default, "legacy preset cannot bypass startup depth migration");
      runtime::LoadConfiguration();
      check_all(near_default, far_default, "migrated preset persists and reloads consistently");
      document.settings["NRControlMaskDepthFar"] = 0.91f;
      Check(adapter::Apply(document, true, false, &import_error), "custom depth preset applies");
      check_pair(runtime::control_mask_depth_near.load(), runtime::control_mask_depth_far.load(),
                 0.7f, 0.91f, "custom preset pair is preserved");
    }
    if (test_case.starts_with("legacy-core-")) {
      const uint32_t expected_hook = (test_case == "legacy-core-render" ? 1u
          : test_case == "legacy-core-present" ? 2u : 0u);
      Check(!runtime::control_mask_use_core_context.load(), "legacy P0 key cannot select the production backend");
      Check(runtime::hook_point.load() == expected_hook && runtime::control_mask_enabled.load(),
            "legacy P0 key preserves the requested stage and enabled mask");
      Check(Read("NRControlMaskUseCoreContext") == "1" && !WasWritten("NRControlMaskUseCoreContext"),
            "legacy diagnostic key is retained without writing it back");
      for (const char* value : {"0", static_cast<const char*>(nullptr)}) {
        Check(WritePrivateProfileStringA("RenoDX.DLSS5", "NRControlMaskUseCoreContext", value, ini_path.c_str()),
              "set disabled or absent legacy diagnostic key");
        Check(WritePrivateProfileStringA("RenoDX.DLSS5", "NRControlMaskEnabled", "0", ini_path.c_str()),
              "disable mask independently of the backend");
        runtime::control_mask_use_core_context = true;
        runtime::LoadConfiguration();
        Check(!runtime::control_mask_use_core_context.load() && !runtime::control_mask_enabled.load()
                  && runtime::hook_point.load() == expected_hook,
              "disabled and missing P0 keys use production backend without changing the stage");
        Check(!WasWritten("NRControlMaskUseCoreContext"), "configuration reload does not persist the diagnostic key");
      }
    }
    if (test_case == "native-prefg-resolution-config") {
      Check(runtime::experimental_native_prefg_resolution.load(), "explicit INI enables the experimental PreFG pair");
      Check(Read("NRExperimentalNativePreFgResolution") == "1", "registered experimental key survives configuration load");
      Check(WritePrivateProfileStringA("RenoDX.DLSS5", "NRExperimentalNativePreFgResolution", "0", ini_path.c_str()),
            "write explicit prototype Off");
      runtime::LoadConfiguration();
      Check(!runtime::experimental_native_prefg_resolution.load(), "explicit Off disables the prototype");
      runtime::experimental_native_prefg_resolution.store(true);
      Check(WritePrivateProfileStringA("RenoDX.DLSS5", "NRExperimentalNativePreFgResolution", nullptr, ini_path.c_str()),
            "remove experimental override");
      runtime::LoadConfiguration();
      Check(!runtime::experimental_native_prefg_resolution.load(), "missing key resets to default Off after reload");
    }
    if (test_case.starts_with("nr-resolution-")) {
      const bool explicit_values = test_case == "nr-resolution-explicit";
      for (uint32_t pass = 1; pass < runtime::kMaxNrPasses; ++pass) {
        Check(runtime::pass_resolution_mode[pass - 1].load() == (explicit_values ? (pass == 1 ? 2u : pass == 2 ? 1u : 0u) : 0u),
              "INI resolution mode defaults to inheritance and loads each pass independently");
        const float expected = (explicit_values ? (pass == 1 ? .67f : pass == 2 ? .5f : .33f)
                                               : (test_case == "nr-resolution-invalid" && pass == 3 ? .33f : 1.f));
        Check(std::abs(runtime::pass_resolution_scale[pass - 1].load() - expected) < .0001f,
              "INI resolution scale is independent, bounded and defaults to one");
        uint32_t width = 0, height = 0;
        runtime::ComputeNrWorkingResolution(1920, 1080, 1280, 720, width, height, pass);
        Check(width == (explicit_values ? (pass == 1 ? 1286u : pass == 2 ? 1280u : 1114u) : 1114u)
                  && height == (explicit_values ? (pass == 1 ? 724u : pass == 2 ? 720u : 626u) : 626u),
              "effective settings preserve the original global reference and rounding rules");
      }
      Check(!runtime::nr_follow_input_res.load() && std::abs(runtime::nr_resolution_scale.load() - .58f) < .0001f,
            "pass overrides do not change global resolution");
      const auto saved_hook = runtime::hook_point.load();
      runtime::nr_follow_input_res = true;
      for (const unsigned hook : {1u, 0u, 2u}) {
        runtime::hook_point = hook;
        uint32_t width = 0, height = 0;
        runtime::ComputeNrWorkingResolution(1920, 1080, 1280, 720, width, height);
        Check(width == 1280 && height == 720, "Follow calculation uses Guide dimensions at every configured stage without reinterpreting Hook storage.");
        runtime::ComputeNrWorkingResolution(1920, 1080, 0, 0, width, height);
        Check(width == 1114 && height == 626, "Missing Guide dimensions retain the saved scale fallback instead of inventing a followed size.");
      }
      runtime::hook_point = saved_hook;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = 1.f;
      runtime::pass_resolution_mode[0] = 2;
      runtime::pass_resolution_scale[0] = .67f;
      runtime::pass_resolution_mode[1] = 0;
      renodx::addons::dlss5::stage_plan::Group group{.stage = renodx::addons::dlss5::stage_plan::Stage::UPSCALED,
                                                    .begin = 0, .count = 3};
      const auto group_plan = renodx::addons::dlss5::stage_plan::Build({.pass_count = 3});
      uint32_t width = 0, height = 0;
      Check(!runtime::ComputeNrGroupWorkingResolution(group_plan, group, 1920, 1080, 1280, 720, &width, &height),
            "Three-pass shared resources reject incompatible actual sizes without changing other pass settings.");
      Check(runtime::pass_resolution_mode[0].load() == 2 && runtime::pass_resolution_scale[0].load() == .67f,
            "Rejecting incompatible dimensions retains the user's independent request.");
      runtime::pass_resolution_scale[0] = 1.f;
      Check(runtime::ComputeNrGroupWorkingResolution(group_plan, group, 1920, 1080, 1280, 720, &width, &height),
            "Different modes with matching actual pixels do not create a false resolution conflict.");
      runtime::LoadConfiguration();
    }
    if (test_case == "capability-ui") {
#include "capability_runtime_cases.hpp"
    }
    if (test_case == "profiles") {
#include "profile_runtime_cases.hpp"
      RunProfileRuntimeCases(base_directory / "profile-runtime-cases");
    }
    if (test_case == "presets") {
      {
        namespace profile = runtime::profile_ui;
        namespace data = renodx::addons::dlss5::profiles;
        using data::Json;
        const auto root = base_directory / "amd-refinement-slot";
        std::filesystem::create_directories(root);
        const DWORD required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
        std::wstring previous_appdata(required, L'\0');
        if (required != 0) {
          const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", previous_appdata.data(), required);
          if (length >= required) throw std::runtime_error("LOCALAPPDATA changed during test setup.");
          previous_appdata.resize(length);
        }
        struct AppDataGuard {
          std::wstring previous;
          ~AppDataGuard() { SetEnvironmentVariableW(L"LOCALAPPDATA", previous.empty() ? nullptr : previous.c_str()); }
        } appdata_guard{std::move(previous_appdata)};
        if (!SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str())) {
          throw std::runtime_error("Cannot isolate AMD refinement Slot storage.");
        }
        const auto settle = [] {
          const auto deadline = GetTickCount64() + 10000;
          while (profile::Busy()) {
            profile::Tick();
            if (GetTickCount64() >= deadline) throw std::runtime_error("AMD refinement Slot worker did not settle.");
            Sleep(1);
          }
        };
        profile::Initialize();
        settle();
        if (!profile::loaded) throw std::runtime_error(profile::notice);

        const auto* refinement_key = runtime::kSetAmdFlowRefinement.key;
        const auto saved_intensity = runtime::kSetIntensity.Get();
        const auto saved_refinement = runtime::kSetAmdFlowRefinement.Get();
        const auto saved_width = runtime::kSetAmdAnalysisWidth.Get();
        const auto fixture_path = profile::storage_path;
        const auto fixture_id = profile::game_id;
        auto manifest = profile::state;
        manifest.slots[3] = {.populated = true, .snapshot = {{"NRIntensity", 0.5f}}};
        manifest.slots[4] = {.populated = true, .snapshot = {{refinement_key, 1u}}};
        if (!WritePrivateProfileStringA(runtime::kConfigSection, "ProfileGameId", fixture_id.c_str(), ini_path.c_str())) {
          throw std::runtime_error("Cannot bind the synthetic Slot manifest.");
        }
        const auto reload = [&] {
          std::ofstream stream(fixture_path, std::ios::binary | std::ios::trunc);
          stream << data::internal::Encode(manifest).dump();
          stream.close();
          if (!stream) throw std::runtime_error("Cannot write the synthetic Slot manifest.");
          profile::loaded = false;
          profile::Initialize();
          settle();
          return profile::loaded && profile::writable && profile::storage_path == fixture_path;
        };
        const auto switch_slot = [&](int index, unsigned expected, const char* description) {
          profile::Request(profile::Action::SWITCH, index);
          settle();
          std::cout << "AMD_SLOT " << description << " active=" << profile::active
                    << " requested=" << runtime::kSetAmdFlowRefinement.Get()
                    << " ini=" << Read(refinement_key) << '\n';
          Check(profile::active == index && !profile::dirty && !profile::save_failed
                    && runtime::kSetAmdFlowRefinement.Get() == static_cast<float>(expected)
                    && Read(refinement_key) == std::to_string(expected), description);
        };
        if (!reload()) throw std::runtime_error(profile::notice);
        runtime::kSetAmdAnalysisWidth.Commit(1280.f);
        switch_slot(4, 1u, "Explicit high-quality Slot applies its saved choice.");
        switch_slot(3, 0u, "Activating a legacy Slot resets high quality to Standard.");
        Check(runtime::kSetIntensity.Get() == 0.5f && runtime::kSetAmdAnalysisWidth.Get() == 1280.f,
              "Legacy Slot applies its saved intensity and inherits the missing AMD analysis width.");
        profile::Request(profile::Action::UNDO);
        settle();
        Check(profile::active == 4 && runtime::kSetAmdFlowRefinement.Get() == 1.f && Read(refinement_key) == "1",
              "Undo restores the preceding high-quality Slot and its saved setting.");

        manifest = profile::state;
        manifest.slots[3].snapshot[refinement_key] = 2u;
        manifest.slots[5] = {.populated = true, .snapshot = {{refinement_key, "1"}}};
        const bool invalid_loaded = reload();
        std::cout << "AMD_SLOT invalid manifest loaded=" << invalid_loaded << " notice=" << profile::notice << '\n';
        Check(invalid_loaded, "Invalid refinement values do not prevent loading the Slot manifest.");
        if (invalid_loaded) {
          switch_slot(3, 0u, "An out-of-range refinement in a Slot applies Standard.");
          data::State persisted;
          Check(data::Read(fixture_path, profile::Validate, &persisted)
                    && persisted.slots[3].snapshot.value(refinement_key, 1u) == 0u
                    && persisted.slots[5].snapshot.value(refinement_key, 1u) == 0u,
                "The next Slot save persists valid refinement values for both malformed fields.");
          switch_slot(4, 1u, "An invalid value in another Slot preserves an explicit high-quality choice.");
          switch_slot(5, 0u, "A string refinement in a Slot applies Standard.");
        }
        profile::loaded = false;
        profile::active = -1;
        runtime::kSetIntensity.Commit(saved_intensity);
        runtime::kSetAmdFlowRefinement.Commit(saved_refinement);
        runtime::kSetAmdAnalysisWidth.Commit(saved_width);
        WritePrivateProfileStringA(runtime::kConfigSection, "ProfileGameId", nullptr, ini_path.c_str());
      }
#include "profile_runtime_cases.hpp"
      RunProfileRuntimeCases(base_directory / "profile-runtime-cases");
      namespace presets = renodx::addons::dlss5::presets;
      namespace adapter = runtime::preset_ui;
      namespace ui = renodx::addons::dlss5::ui;
      namespace model = renodx::addons::dlss5::nr_model;
      using Json = presets::Json;
      using Category = presets::FieldRule::Category;
      // These transaction/codec cases require synthetic API/model evidence;
      // the profile suite's scoped environment has already been restored.
      runtime::d3d12_swapchain_seen = true;
      runtime::direct_runtime_requirements.dual_models = true;
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
      runtime::native_fg_public_off = true;
      const auto fixture_root = base_directory;
      const auto fixture_ini = ini_path;
      const auto capture = []() { return adapter::Capture(presets::Scope::FULL, {{"name", "Synthetic test"}}); };
      const auto apply = [](const Json& settings, presets::Scope selected_scope = presets::Scope::FULL,
                            bool compatibility = true) {
        std::string error;
        const bool result = adapter::Apply({.metadata = {{"name", "Synthetic test"}}, .scope = selected_scope,
                                           .settings = settings}, compatibility, true, &error);
        if (!result) {
          std::cerr << "Preset apply: " << error << '\n';
        }
        return result;
      };
      {
        const char* refinement_key = runtime::kSetAmdFlowRefinement.key;
        runtime::kSetAmdFlowRefinement.Commit(1.f);
        auto saved = adapter::Capture(presets::Scope::QUALITY, {{"name", "AMD refinement"}});
        Check(saved.settings.value(refinement_key, 0u) == 1u && Read(refinement_key) == "1",
              "High quality is saved to INI and captured in a Quality preset");
        const auto preview_import = [&](const presets::Document& document) {
          std::string error;
          Check(presets::Parse(presets::Serialize(document), &adapter::worker.document, &error), "read AMD refinement preset");
          adapter::worker.job = adapter::Job::PARSE;
          adapter::worker.ready = true;
          adapter::Pump();
        };
        preview_import(saved);
        Check(adapter::preview.settings.value(refinement_key, 0u) == 1u, "preset import keeps explicit High quality");
        std::string error;
        Check(adapter::Apply({.scope = presets::Scope::QUALITY}, false, false, &error)
                  && adapter::ReadSetting(refinement_key) == 1u,
              "a partial settings transaction keeps the current refinement");
        for (const auto& settings : {Json::object(), Json{{refinement_key, 2u}}, Json{{refinement_key, "1"}}}) {
          preview_import({.scope = presets::Scope::QUALITY, .settings = settings});
          const auto row = std::ranges::find_if(adapter::rows, [&](const auto& item) { return item.key == refinement_key; });
          Check(row != adapter::rows.end() && row->apply && row->before == 1u && row->after == 0u && Read(refinement_key) == "1",
                "missing or invalid imported refinement previews Standard before writing");
          Check(adapter::Apply(adapter::preview, false, true, &error) && Read(refinement_key) == "0"
                    && adapter::ReadSetting(refinement_key) == 0u,
                "applying an old or invalid preset replaces the live High quality choice with Standard");
          Check(adapter::Undo(&error) && adapter::ReadSetting(refinement_key) == 1u,
                "undo restores the previous High quality choice");
        }
        runtime::kSetAmdFlowRefinement.Commit(0.f);
        adapter::have_preview = false;
        adapter::Navigate(0);
      }
      const auto effect_name = [](runtime::SettingEffect effect) {
        switch (effect) {
          case runtime::SettingEffect::kNone: return "none";
          case runtime::SettingEffect::kHostHistory: return "host-history";
          case runtime::SettingEffect::kHistory: return "history";
          case runtime::SettingEffect::kRecreate: return "recreate";
        }
        return "unknown";
      };
      const auto category_name = [](Category category) {
        switch (category) {
          case Category::QUALITY: return "quality";
          case Category::MULTIPASS: return "multipass";
          case Category::COMPATIBILITY: return "compatibility";
          case Category::GENERAL: return "general";
          case Category::EXCLUDED: return "excluded";
        }
        return "unknown";
      };
      std::map<std::string, unsigned> rule_counts;
      for (const auto& rule : presets::FieldRules()) {
        ++rule_counts[rule.key];
      }
      Json inventory = Json::array();
      for (const auto& rule : presets::FieldRules()) {
        const std::string key(rule.key);
        Check(rule_counts[key] == 1, ("Exactly one rule: " + key).c_str());
        Json fallback = nullptr;
        const char* type = "nullable";
        const char* effect = "none";
        const char* source = "native default/nullable";
        if (const auto* setting = adapter::FindSetting(key)) {
          if (setting->b != nullptr) {
            fallback = setting->fallback != 0.f;
            type = "boolean";
          } else if (setting->IsInteger()) {
            fallback = static_cast<uint32_t>(setting->fallback);
            type = "integer";
          } else {
            fallback = setting->fallback;
            type = "number";
          }
          effect = effect_name(setting->effect);
          source = "production Setting::fallback/effect (registry or extras)";
        } else if (key == "UiTheme") {
          fallback = ui::GetTheme(ui::ThemeId::CYBER_NEON).slug;
          type = "string";
        } else if (key == "UiLanguage") {
          fallback = "auto";
          type = "string";
        } else if (key == "UiMode") {
          fallback = "modern";
          type = "string";
        } else if (key == "DedupeMode") {
          fallback = runtime::defaults::kDedupeMode;
          type = "integer";
        } else if (key == "ListStateMode") {
          fallback = runtime::defaults::kListStateMode;
          type = "integer";
        } else if (key == "NRPresentHdrPedestalPolicy") {
          fallback = static_cast<uint32_t>(renodx::addons::dlss5::present_hdr_pedestal::DEFAULT_POLICY);
          type = "integer";
          effect = "host-history";
        } else if (key == "NRPresentRestoreScope") {
          fallback = static_cast<uint32_t>(scope::Configuration{}.scope);
          type = "integer";
          effect = "host-history";
        } else if (key == "EnableHooks") {
          type = "nullable integer";
          effect = "restart";
        } else if (key == "DX11Source" || key == "ForeignNr") {
          type = "nullable string";
          effect = "restart";
        }
        if (!fallback.is_null()) {
          Check(adapter::ValidateValue(rule, fallback), ("Production default fits rule: " + key).c_str());
        }
        const Json current = adapter::ReadSetting(key);
        if (rule.category != Category::EXCLUDED && !current.is_null()) {
          Check(adapter::ValidateValue(rule, current), ("Loaded value fits rule: " + key).c_str());
        }
        inventory.push_back({{"key", key}, {"type", type}, {"default", fallback}, {"default_source", source},
                             {"range", {{"minimum", (std::isfinite(rule.minimum) ? Json(rule.minimum) : Json(nullptr))},
                                        {"maximum", (std::isfinite(rule.maximum) ? Json(rule.maximum) : Json(nullptr))}}},
                             {"category", category_name(rule.category)}, {"pass", rule.pass}, {"effect", effect},
                             {"environment", (rule.category == Category::COMPATIBILITY ? "game/device/runtime; explicit opt-in"
                                               : (rule.category == Category::EXCLUDED ? "session/private/schema; excluded"
                                                                                     : "game INI; portable preset data"))}});
      }
      for (const auto& section : runtime::kSettingSections) {
        for (const auto* setting : section) {
          const bool global_intent = setting == &runtime::kSetFoveatedEnabled || setting->spatial_field != nullptr;
          Check(rule_counts[setting->key] == (global_intent ? 0u : 1u),
                (std::string("Registry coverage: ") + setting->key).c_str());
        }
      }
      for (const auto& setting : adapter::kExtraSettings) {
        Check(rule_counts[setting.key] == 1, (std::string("Extra setting coverage: ") + setting.key).c_str());
      }
      {
        std::ofstream report("preset-field-inventory.json", std::ios::binary);
        report << Json{{"source", "production FieldRules + Setting registry/extras"}, {"fields", inventory}}.dump(2) << '\n';
        Check(static_cast<bool>(report), "Write full private field inventory.");
      }
      for (const auto selected_scope : {presets::Scope::QUALITY, presets::Scope::QUALITY_MULTIPASS, presets::Scope::FULL}) {
        const auto document = adapter::Capture(selected_scope, {{"name", "Scope test"}});
        for (const auto& rule : presets::FieldRules()) {
          const bool expected = rule.category != Category::EXCLUDED
                                && (selected_scope == presets::Scope::FULL || rule.category == Category::QUALITY
                                    || (selected_scope == presets::Scope::QUALITY_MULTIPASS && rule.category == Category::MULTIPASS
                                        && (rule.pass == 0 || rule.pass <= runtime::stack_passes.load())))
                                && (std::string_view(rule.key) != "NRPresentRestoreScope" || !Configuration().inherited)
                                && !adapter::ReadSetting(rule.key).is_null();
          Check(document.settings.contains(rule.key) == expected, (std::string("Scope capture: ") + rule.key).c_str());
        }
      }
      {
        const auto& protection = runtime::kSetHdrBrightnessProtection;
        Check(protection.Get() == 1.f && adapter::DefaultsDocument(2).settings.value(protection.key, -1.f) == 1.f,
              "Missing HDR brightness protection and Advanced reset both use full protection.");
        Check(!protection.AcceptsValue(-0.1f) && !protection.AcceptsValue(1.1f),
              "Typed HDR protection values outside the slider range are rejected.");
        const auto before_history = runtime::history_reset_epoch.load();
        const auto before_generation = runtime::configuration_generation.load();
        protection.Commit(0.f);
        Check(protection.Get() == 0.f && runtime::history_reset_epoch.load() == before_history + 1
                  && runtime::configuration_generation.load() == before_generation,
              "Disabling HDR protection resets history without recreating NR.");
        Check(apply({{protection.key, 0.375f}}), "Full presets can apply fractional HDR protection.");
        runtime::LoadConfiguration();
        Check(capture().settings.value(protection.key, -1.f) == 0.375f,
              "HDR protection survives INI reload and Full preset capture.");
        protection.Commit(protection.fallback);
      }
      const auto stage_original = capture();
      const Json invalid_stages{{"NRPasses", 4u}, {"NRPass2Stage", 2u}, {"NRPass3Stage", 0u}, {"NRPass4Stage", 3u}};
      const auto invalid_stage_bytes = Bytes();
      std::string invalid_stage_error;
      Check(!adapter::Apply({.scope = presets::Scope::QUALITY_MULTIPASS, .settings = invalid_stages},
                            false, false, &invalid_stage_error)
                && !invalid_stage_error.empty() && Bytes() == invalid_stage_bytes
                && capture().settings == stage_original.settings,
            "Unproven four-pass mixed Present request is rejected without changing saved configuration.");
      const Json stage_settings{{"NRPasses", 4u}, {"NRPass2Stage", 2u}, {"NRPass3Stage", 0u}, {"NRPass4Stage", 2u}};
      const presets::Document stage_request{.scope = presets::Scope::QUALITY_MULTIPASS, .settings = stage_settings};
      const auto stage_rows = adapter::Preview(stage_request, false);
      for (const auto& [key, value] : stage_settings.items()) {
        Check(std::any_of(stage_rows.begin(), stage_rows.end(), [&](const auto& row) {
          return row.key == key && row.after == value
              && (std::string_view(row.status) == "Will change" || std::string_view(row.status) == "Unchanged");
        }), ("Stage appears in multipass difference preview: " + key).c_str());
      }
      Check(apply(stage_settings, presets::Scope::QUALITY_MULTIPASS, false), "Apply independent stage settings.");
      const auto stage_captured = capture();
      presets::Document stage_roundtrip;
      Check(presets::Parse(presets::Serialize(stage_captured), &stage_roundtrip)
                && stage_roundtrip.settings == stage_captured.settings, "Stages survive preset export/import.");
      runtime::LoadConfiguration();
      for (const auto& [key, value] : stage_settings.items()) {
        Check(adapter::ReadSetting(key) == value, ("Stage survives configuration reload: " + key).c_str());
      }
      for (const char* key : {"NRPreset", "NRPass2Preset", "NRPass2FollowPass1", "NRPass2LookFollowPass1"}) {
        Check(adapter::ReadSetting(key) == stage_original.settings[key], "Stage edits preserve model/Look/result inheritance.");
      }
      Check(apply({{"NRIntensity", 0.875f}}), "Apply old partial preset without stage fields.");
      for (const auto& [key, value] : stage_settings.items()) {
        Check(adapter::ReadSetting(key) == value, "Absent preset stage fields preserve local choices.");
      }
      std::string stage_error;
      Check(adapter::Undo(&stage_error), "Undo partial preset without changing stages.");
      Check(adapter::Apply(stage_original, true, true, &stage_error), "Restore original configuration before stage undo.");
      Check(apply(stage_settings, presets::Scope::QUALITY_MULTIPASS, false) && adapter::Undo(&stage_error)
                && capture().settings == stage_original.settings, "Stage batch undo restores exact original snapshot.");
      const auto quality_original = capture();
      const Json quality_baseline{{"NRHookPoint", 0u}, {"NRFollowInputRes", true},
                                  {"NRResolutionScale", 1.f}, {"NRLookUpsample", 0u}};
      const Json quality_target{{"NRHookPoint", 2u}, {"NRFollowInputRes", false},
                                {"NRResolutionScale", 0.5f}, {"NRLookUpsample", 3u}};
      for (const auto& [key, value] : quality_target.items()) {
        const auto* rule = presets::FindRule(key);
        Check(rule != nullptr && rule->category == Category::QUALITY,
              ("Explicit Quality classification: " + key).c_str());
      }
      Check(presets::FindRule("NRStyle")->category == Category::QUALITY, "Style remains Quality.");
      for (const auto key : {"NRPresentEncoding", "NRCodecMode", "NRPresentHdrPedestalPolicy", "NRHdrBrightnessProtection", "NRDepthMode",
                             "NRMVecScaleX", "NRMVecScaleY", "NRPresentGuides", "NRPresentFrames",
                             "NRPresentFgSource", "NRPresentUICorrection", "NROutputRect"}) {
        Check(presets::FindRule(key)->category == Category::COMPATIBILITY,
              (std::string("Dedicated compatibility classification remains: ") + key).c_str());
      }
      for (const auto selected_scope : {presets::Scope::QUALITY, presets::Scope::QUALITY_MULTIPASS}) {
        Check(apply(quality_baseline), "Prepare four-field Quality baseline.");
        const auto before_quality = capture();
        const auto before_preview = Bytes();
        const auto before_preview_writes = writes.size();
        const presets::Document requested{.scope = selected_scope, .settings = quality_target};
        const auto quality_rows = adapter::Preview(requested, false);
        for (const auto& [key, value] : quality_target.items()) {
          Check(std::any_of(quality_rows.begin(), quality_rows.end(), [&](const auto& row) {
            return row.key == key && row.apply && row.after == value;
          }), ("Quality preview accepts without compatibility opt-in: " + key).c_str());
        }
        Check(Bytes() == before_preview && writes.size() == before_preview_writes,
              "Four-field preview does not write configuration.");
        Check(apply(quality_target, selected_scope, false), "Quality batch applies all four fields without compatibility opt-in.");
        const auto captured_quality = adapter::Capture(selected_scope, {{"name", "Quality fields"}});
        std::string quality_error;
        const auto quality_path = fixture_root / "quality-fields.nrnexus.json";
        presets::Document reloaded_quality;
        Check(presets::WriteFile(quality_path, captured_quality, true, &quality_error)
                  && presets::ReadFile(quality_path, &reloaded_quality, &quality_error)
                  && reloaded_quality.settings == captured_quality.settings,
              "Quality capture survives production preset file save/reload.");
        runtime::LoadConfiguration();
        for (const auto& [key, value] : quality_target.items()) {
          Check(captured_quality.settings.contains(key) && captured_quality.settings[key] == value
                    && adapter::ReadSetting(key) == value,
                ("Quality capture and INI reload preserve field: " + key).c_str());
        }
        Check(adapter::Undo(&quality_error), "Undo four-field Quality batch after configuration reload.");
        for (const auto& [key, value] : quality_baseline.items()) {
          Check(adapter::ReadSetting(key) == value, ("Quality undo restores field: " + key).c_str());
        }
        Check(adapter::Apply(reloaded_quality, false, true, &quality_error), "Apply reloaded Quality preset without compatibility opt-in.");
        for (const auto& [key, value] : before_quality.settings.items()) {
          if (const auto* rule = presets::FindRule(key);
              rule->category == Category::COMPATIBILITY || rule->category == Category::GENERAL) {
            Check(!captured_quality.settings.contains(key) && adapter::ReadSetting(key) == value,
                  ("Quality file and apply isolate compatibility/general field: " + key).c_str());
          }
        }
        const auto isolated_before = capture();
        const auto isolated_writes = writes.size();
        const Json dedicated{{"NRPresentEncoding", 3u}, {"NRDepthMode", 2u}, {"NRMVecScaleX", -1.f},
                             {"NRPresentFgSource", 2u}, {"NRPresentUICorrection", false},
                             {"UiMode", "classic"}, {"NRToggleKey", 0x70u},
                             {"NRPasses", 4u}, {"NRPass4Preset", 2u}};
        const presets::Document isolated_request{.scope = presets::Scope::QUALITY, .settings = dedicated};
        const auto isolated_rows = adapter::Preview(isolated_request, true);
        for (const auto& [key, value] : dedicated.items()) {
          Check(std::any_of(isolated_rows.begin(), isolated_rows.end(), [&](const auto& row) {
            return row.key == key && !row.apply && std::string_view(row.status) == "Skipped (outside scope)";
          }), ("Quality preview rejects dedicated field even with opt-in: " + key).c_str());
        }
        Check(adapter::Apply(isolated_request, true, true, &quality_error)
                  && capture().settings == isolated_before.settings && writes.size() == isolated_writes,
              "Quality cannot import dedicated compatibility, UI, keys or multipass fields.");

        // Schema v1 predates the expanded Quality field set; absent keys stay local.
        Check(apply({{"NRPreset", 3u}, {"NRPasses", 2u}, {"NRPass2Preset", 2u}}), "Prepare legacy model requests.");
        presets::Document old_v1;
        Check(presets::Parse(presets::Serialize({.scope = selected_scope,
                    .settings = {{"NRStyle", 1u}, {"NRPreset", 3u}, {"NRPasses", 2u}, {"NRPass2Preset", 2u}}}), &old_v1),
              "Read schema v1 Quality preset without the four new fields.");
        const auto old_v1_rows = adapter::Preview(old_v1, false);
        for (const auto& [key, value] : quality_target.items()) {
          Check(!old_v1.settings.contains(key)
                    && std::any_of(old_v1_rows.begin(), old_v1_rows.end(), [&](const auto& row) {
                      return row.key == key && !row.apply && row.before == value;
                    }), ("Missing v1 field previews current value without applying: " + key).c_str());
        }
        const auto legacy_writes = writes.size();
        Check(adapter::Apply(old_v1, false, true, &quality_error), "Apply old v1 with missing Quality fields.");
        runtime::LoadConfiguration();
        for (const auto& [key, value] : quality_target.items()) {
          Check(adapter::ReadSetting(key) == value, ("Missing v1 Quality field stays unchanged: " + key).c_str());
        }
        Check(model::ResolvePreset(3, 0, true) == 1 && model::ResolvePreset(3, 2, false) == 1
                  && adapter::ReadSetting("NRPreset") == 3 && adapter::ReadSetting("NRPass2Preset") == 2
                  && Read("NRPreset") == "3" && Read("NRPass2Preset") == "2",
              "Old v1 preserves historical model and unsupported request instead of writing runtime fallback.");
        Check(std::none_of(writes.begin() + legacy_writes, writes.end(), [&](const auto& event) {
          return quality_target.contains(event.key) || event.key == "NRPreset" || event.key == "NRPass2Preset";
        }), "Missing v1 fields and unchanged raw model requests are never rewritten.");
      }
      Check(apply(quality_original.settings), "Restore configuration after four-field Quality regression.");
      {
        const auto original_enabled = runtime::kSetFoveatedEnabled.Get();
        const auto original_size = runtime::kSetFoveatedCenterSize.Get();
        runtime::kSetFoveatedEnabled.Commit(1.f);
        runtime::kSetFoveatedCenterSize.Commit(125.f);
        const auto layout = runtime::ReadFoveatedLayout();
        Check(runtime::kSetFoveatedEnabled.Get() == 1.f && layout.center_size == 125u,
              "Prepare nondefault global foveated intent through the real settings.");
        const auto full = capture();
        const auto slot = runtime::profile_ui::Snapshot();
        const Json excluded{{"NRFoveatedEnabled", false}, {"NRFoveatedCenterX", 56u}, {"NRFoveatedCenterY", 43u},
                            {"NRFoveatedTransitionWidth", 11u}, {"NRFoveatedCenterSize", 100u},
                            {"NRFoveatedOuterDensity", 100u}};
        for (const auto& [key, value] : excluded.items()) {
          Check(!full.settings.contains(key) && !slot.contains(key), ("Foveated intent stays out of Full/Slot: " + key).c_str());
        }
        const auto ini = Bytes();
        Check(apply(excluded) && Bytes() == ini && runtime::ReadFoveatedLayout() == layout
                  && runtime::kSetFoveatedEnabled.Get() == 1.f,
              "Explicit foveated values in an external Full preset leave the player's global settings untouched.");
        runtime::LoadConfiguration();
        Check(runtime::ReadFoveatedLayout() == layout && runtime::kSetFoveatedEnabled.Get() == 1.f,
              "Foveated settings are read back from their own persistent configuration.");
        runtime::kSetFoveatedCenterSize.Commit(original_size);
        runtime::kSetFoveatedEnabled.Commit(original_enabled);
      }
      const auto saved_passes = runtime::stack_passes.load();
      Check(apply({{"NRPasses", 1u}}), "Prepare multipass expansion preview.");
      const auto floating_passes = adapter::Preview({.scope = presets::Scope::QUALITY_MULTIPASS,
          .settings = {{"NRPasses", 4.0}, {"NRPass4Intensity", 0.93f}}}, true);
      Check(std::any_of(floating_passes.begin(), floating_passes.end(), [](const auto& row) {
        return row.key == "NRPass4Intensity" && row.apply;
      }), "Integral floating pass count uses imported count when previewing active pass fields.");
      Check(apply({{"NRPasses", saved_passes}}), "Restore original pass count.");
      Json excluded = Json::object();
      for (const auto& rule : presets::FieldRules()) {
        if (rule.category == Category::EXCLUDED) {
          excluded[rule.key] = "must remain inert";
        }
      }
      const auto excluded_ini = Bytes();
      const auto excluded_writes = writes.size();
      const auto excluded_runtime = capture();
      Check(apply(excluded) && Bytes() == excluded_ini && writes.size() == excluded_writes
                && capture().settings == excluded_runtime.settings, "Every excluded field is forbidden on import, including full scope.");
      const auto explicit_scope = Read(SCOPE_KEY);
      const auto explicit_scope_version = Read(VERSION_KEY);
      // A missing version keeps a real inherited, writable configuration; a
      // completely absent pair is initialized by the existing v8 load migration.
      WritePrivateProfileStringA(runtime::kConfigSection, VERSION_KEY, nullptr, ini_path.c_str());
      runtime::LoadConfiguration();
      const auto inherited_ini = Bytes();
      const auto inherited_writes = writes.size();
      Check(Configuration().inherited && !capture().settings.contains(SCOPE_KEY), "Full capture omits inherited restore scope.");
      Check(Bytes() == inherited_ini && writes.size() == inherited_writes, "Inherited scope capture does not stamp explicit keys.");
      std::string scope_undo_error;
      const auto inherited_configuration = Configuration();
      for (const uint32_t explicit_value : {0u, 1u}) {
        Check(apply({{SCOPE_KEY, explicit_value}}) && !Configuration().inherited,
              "Explicit scope import replaces inherited state even when its numeric value is unchanged.");
        if (explicit_value == 0) {
          const auto undo_failure_ini = Bytes();
          failed_key = VERSION_KEY;
          Check(!adapter::Undo(&scope_undo_error), "Scope Undo verifies failed deletion of its version key.");
          failed_key.clear();
          Check(Bytes() == undo_failure_ini && !Configuration().inherited
                    && Configuration().scope == scope::Scope::FINAL_PRESENT_ONLY && !adapter::undo.empty(),
                "Failed scope Undo restores disk and retains the runtime state and retry snapshot.");
        }
        Check(adapter::Undo(&scope_undo_error) && Configuration().inherited && Read(SCOPE_KEY) == explicit_scope
                  && Read(VERSION_KEY) == "<absent>" && Configuration().source == inherited_configuration.source
                  && Configuration().reason == inherited_configuration.reason,
              "Undo restores inherited scope, source and original incomplete key pair.");
        const auto inherited_decision = scope::Decide(Configuration(), scope::Domain::PRE_FG_HUDLESS);
        Check(inherited_decision.sdr_policy && !inherited_decision.hdr_policy,
              "Restored inherited scope retains Pre-FG SDR-only semantics.");
      }
      Check(apply({{SCOPE_KEY, 1u}}) && runtime::SavePresentRestoreScope(scope::Scope::FINAL_PRESENT_ONLY),
            "Manually change scope after an inherited-scope import.");
      Check(adapter::Undo(&scope_undo_error) && !Configuration().inherited && Read(SCOPE_KEY) == "0" && Read(VERSION_KEY) == "1",
            "Scope Undo preserves a later explicit manual choice.");
      WritePrivateProfileStringA(runtime::kConfigSection, SCOPE_KEY, explicit_scope.c_str(), ini_path.c_str());
      WritePrivateProfileStringA(runtime::kConfigSection, VERSION_KEY, explicit_scope_version.c_str(), ini_path.c_str());
      runtime::LoadConfiguration();
      const auto kept = capture();
      const auto skipped_sdr = adapter::ReadSetting("NRPresentSdrRestorePolicy");
      const auto skipped_debug = adapter::ReadSetting("NRDebugBypassSdrRestore");
      const auto unknown_before = Read("UnregisteredPersistentKnob");
      Check(apply({{"NRIntensity", 0.8}, {"FutureUnknownSetting", 17}, {"NRDebugBypassSdrRestore", false},
                   {"NRPresentSdrRestorePolicy", 4u}}, presets::Scope::QUALITY), "Apply quality with unknown/excluded/out-of-scope data.");
      Check(adapter::ReadSetting("NRPresentSdrRestorePolicy") == skipped_sdr
                && adapter::ReadSetting("NRDebugBypassSdrRestore") == skipped_debug
                && Read("FutureUnknownSetting") == "<absent>" && Read("UnregisteredPersistentKnob") == unknown_before,
            "Unknown, excluded and out-of-scope keys never write.");
      for (const auto& [key, value] : kept.settings.items()) {
        if (key != "NRIntensity") {
          Check(adapter::ReadSetting(key) == value, ("Missing key remains unchanged: " + key).c_str());
        }
      }
      auto rows = adapter::Preview({.scope = presets::Scope::FULL, .settings = {{"FutureUnknownSetting", true}}}, false);
      Check(std::any_of(rows.begin(), rows.end(), [](const auto& row) {
        return row.key == "FutureUnknownSetting" && !row.apply && std::string_view(row.status) == "Unsupported";
      }), "Preview explains unsupported setting.");
      const auto compatibility_before = adapter::ReadSetting("NRPresentWhiteNits");
      Check(apply({{"NRPresentWhiteNits", 321.f}}, presets::Scope::FULL, false)
                && adapter::ReadSetting("NRPresentWhiteNits") == compatibility_before, "Compatibility requires opt-in.");
      const auto saved = capture();
      const auto defaults_generation = runtime::configuration_generation.load();
      const auto defaults_epoch = runtime::history_reset_epoch.load();
      const auto defaults_bytes = Bytes();
      const auto defaults_writes = writes.size();
      const auto exported = capture();
      Check(exported.settings == saved.settings, "Export reads the actual current user snapshot.");
      Check(defaults_generation == runtime::configuration_generation.load() && defaults_epoch == runtime::history_reset_epoch.load()
                && defaults_bytes == Bytes() && defaults_writes == writes.size(), "Snapshot export has no write/recreate/history side effects.");
      std::string error;
      for (const uint32_t main_model : {1u, 2u}) {
        for (const uint32_t pass_model : {1u, 2u}) {
          for (uint32_t passes = 1; passes <= 4; ++passes) {
            Check(apply({{"NRPreset", main_model}, {"NRPasses", passes}, {"NRLookMode", true}, {"NRLookStrength", 1.25f},
                         {"NREditAccumulationMode", 0u}, {"NRPass2Preset", pass_model}, {"NRPass3Preset", pass_model},
                         {"NRPass4Preset", pass_model}, {"NRPass2FollowPass1", true},
                         {"NRPass2LookFollowPass1", true}, {"NRPass3LookFollowPass1", true}, {"NRPass4LookFollowPass1", true}}),
                  "A/A A/B B/A B/B batch applies for passes 1-4.");
            const auto document = adapter::Capture(presets::Scope::QUALITY_MULTIPASS, {});
            const auto result = runtime::LookSettingsSnapshots(false);
            for (uint32_t pass = 1; pass < 4; ++pass) {
              const std::string prefix = "NRPass" + std::to_string(pass + 1);
              Check(document.settings.contains(prefix + "Preset") == (pass < passes), "Multipass captures only active passes.");
              Check(model::ResolvePreset(runtime::preset.load(), runtime::pass_preset[pass - 1].load(), true) == pass_model,
                    "Appearance inheritance leaves explicit model selection intact.");
              Check(result[pass].strength == result[0].strength && result[pass].strength == 1.25f,
                    "Result inheritance resolves the main snapshot.");
            }
          }
        }
      }
      for (unsigned pass = 2; pass <= 4; ++pass) {
        const auto prefix = "NRPass" + std::to_string(pass);
        const float custom = 0.1f * pass;
        Check(apply({{prefix + "LookFollowPass1", false}, {prefix + "LookMode", true},
                     {prefix + "LookStrength", custom}, {prefix + "DetailStability", 1u}}), "Apply independent pass result.");
        Check(runtime::LookSettingsSnapshots(false)[pass - 1].strength == custom, "Custom pass result resolves independently.");
        Check(apply({{prefix + "LookFollowPass1", true}})
                  && runtime::LookSettingsSnapshots(false)[pass - 1].strength == 1.25f
                  && adapter::ReadSetting(prefix + "LookStrength") == custom, "Result inheritance retains saved custom value.");
      }
      Check(apply({{"NRPasses", 1u}, {"NRPass4LookFollowPass1", false}, {"NRPass4LookStrength", 0.42f}}), "Prepare inactive custom pass 4.");
      const auto full = capture();
      Check(full.settings["NRPass4LookStrength"] == 0.42f && full.settings["NRPass4LookFollowPass1"] == false,
            "Full export retains inactive pass 4 customization.");
      presets::Document decoded;
      Check(presets::Parse(presets::Serialize(full), &decoded) && decoded.settings == full.settings, "Full preset codec round trip.");
      Check(apply({{"NRPreset", 3u}, {"NRPass2Preset", 2u}}), "Apply raw legacy model 3 and unsupported B.");
      const auto legacy = capture();
      Check(presets::Parse(presets::Serialize(legacy), &decoded) && decoded.settings["NRPreset"] == 3
                && decoded.settings["NRPass2Preset"] == 2, "Legacy 3 and B round-trip without runtime fallback rewriting.");
      Check(model::ResolvePreset(3, 0, true) == 1 && model::ResolvePreset(1, 2, false) == 1
                && Read("NRPreset") == "3" && Read("NRPass2Preset") == "2", "Unsupported runtime fallback preserves original disk choices.");
      auto generation = runtime::configuration_generation.load();
      auto history = runtime::history_reset_epoch.load();
      Check(apply({{"NRPreset", 1u}, {"NRPasses", 3u}, {"NRPass2Preset", 1u}, {"NRStyle", 1u}, {"NRIntensity", 0.9f}}),
            "Batch combines multiple recreate and history effects.");
      Check(runtime::configuration_generation.load() == generation + 1 && runtime::history_reset_epoch.load() == history + 1,
            "One batch increments recreate generation and merged history reset exactly once.");
      generation = runtime::configuration_generation.load();
      history = runtime::history_reset_epoch.load();
      Check(apply({{"NRIntensity", 0.7f}, {"NRStyle", 2u}, {"NRLocalTone", 0.8f}}), "History-only batch applies.");
      Check(runtime::configuration_generation.load() == generation && runtime::history_reset_epoch.load() == history + 1,
            "History-only changes merge without recreating features.");
      history = runtime::history_reset_epoch.load();
      Check(apply({{"UiTheme", ui::GetTheme(ui::ThemeId::FLUENT_LIGHT).slug}, {"UiMode", "classic"}, {"UiLanguage", "auto"}}),
            "Ordinary settings apply.");
      Check(runtime::configuration_generation.load() == generation && runtime::history_reset_epoch.load() == history,
            "Ordinary settings cause zero recreate/history requests.");
      const auto invalid_before = Bytes();
      const auto invalid_writes = writes.size();
      Check(!adapter::Apply({.scope = presets::Scope::FULL, .settings = {{"NRIntensity", 99}, {"NRPreset", 2u}}},
                            true, true, &error), "Invalid batch is rejected as a whole.");
      adapter::rows = adapter::Preview({.scope = presets::Scope::FULL, .settings = {{"NRIntensity", 0.2f}}}, true);
      adapter::have_preview = true;
      adapter::have_preview = false;
      adapter::rows.clear();
      Check(Bytes() == invalid_before && writes.size() == invalid_writes
                && runtime::configuration_generation.load() == generation, "Invalid batch and cancelled preview do not write or recreate.");
      const auto rollback_runtime = capture();
      const auto rollback_ini = Bytes();
      generation = runtime::configuration_generation.load();
      history = runtime::history_reset_epoch.load();
      failed_key = "NRIntensity";
      Check(!adapter::Apply({.scope = presets::Scope::FULL, .settings = {{"NRIntensity", 0.25f}, {"NRPreset", 2u}}},
                            true, true, &error), "Injected ReShade write failure rejects batch.");
      Check(WasWritten("NRIntensity") && error.find("restored") != std::string::npos, "Failure injection reached writer and verified rollback.");
      failed_key.clear();
      Check(Bytes() == rollback_ini && capture().settings == rollback_runtime.settings
                && runtime::configuration_generation.load() == generation && runtime::history_reset_epoch.load() == history,
            "Failed write restores disk and leaves runtime/effects unpublished.");
      for (const auto version_key : {"ConfigVersion", "NRPresentSdrRestoreConfigVersion",
                                     "NRPresentHdrPedestalConfigVersion", "NRPresentRestoreScopeConfigVersion"}) {
        const auto restore_bytes = Bytes();
        WritePrivateProfileStringA(runtime::kConfigSection, version_key, "99", ini_path.c_str());
        runtime::LoadConfiguration();
        const auto read_only_ini = Bytes();
        const auto read_only_runtime = capture();
        const auto read_only_writes = writes.size();
        Json settings{{"NRIntensity", 0.3f}};
        if (std::string_view(version_key) == "NRPresentSdrRestoreConfigVersion") {
          settings["NRPresentSdrRestorePolicy"] = (adapter::ReadSetting("NRPresentSdrRestorePolicy") == 0 ? 1u : 0u);
        }
        if (std::string_view(version_key) == "NRPresentHdrPedestalConfigVersion") {
          settings["NRPresentHdrPedestalPolicy"] = (adapter::ReadSetting("NRPresentHdrPedestalPolicy") == 0 ? 1u : 0u);
        }
        if (std::string_view(version_key) == "NRPresentRestoreScopeConfigVersion") {
          settings["NRPresentRestoreScope"] = (adapter::ReadSetting("NRPresentRestoreScope") == 0 ? 1u : 0u);
        }
        Check(!adapter::Apply({.scope = presets::Scope::FULL, .settings = settings}, true, true, &error),
              "Future global/SDR/HDR/scope schema prevents affected batch.");
        Check(Bytes() == read_only_ini && writes.size() == read_only_writes && capture().settings == read_only_runtime.settings,
              "Future schemas remain read-only on disk and in memory.");
        {
          std::ofstream restore(ini_path, std::ios::binary | std::ios::trunc);
          restore << restore_bytes;
        }
        runtime::LoadConfiguration();
      }
      Check(apply({{"NRIntensity", 0.6f}, {"NRStyle", 0u}}), "Prepare undo baseline.");
      Check(apply({{"NRIntensity", 1.1f}, {"NRStyle", 1u}}), "Remember imported changes for Undo.");
      runtime::kSetIntensity.Commit(0.95f);
      Check(adapter::Undo(&error), "Undo applies through production batch writer.");
      Check(runtime::intensity.load() == 0.95f && runtime::style.load() == 0u,
            "Undo restores import but preserves later manual edits.");
      std::map<std::string, std::optional<std::string>> startup_backup;
      for (const auto key : {"EnableHooks", "DX11Source", "ForeignNr"}) {
        startup_backup[key] = runtime::ReadPresentRestoreRaw(key);
        WritePrivateProfileStringA(runtime::kConfigSection, key, nullptr, ini_path.c_str());
      }
      runtime::LoadConfiguration();
      generation = runtime::configuration_generation.load();
      history = runtime::history_reset_epoch.load();
      const auto hooks_before = runtime::hooks_enabled.load();
      const auto streamline_before = runtime::streamline_hooks_enabled.load();
      const auto source_before = runtime::dx11_source.load();
      const auto foreign_before = runtime::foreign_nr_yield.load();
      const auto absent_capture = capture();
      Check(!absent_capture.settings.contains("EnableHooks") && !absent_capture.settings.contains("DX11Source")
                && !absent_capture.settings.contains("ForeignNr"), "Missing startup keys stay nullable in full capture.");
      Check(apply({{"EnableHooks", 0u}, {"DX11Source", "foreign"}, {"ForeignNr", "observe"}}),
            "Startup values import into a game without explicit keys.");
      Check(Read("EnableHooks") == "0" && Read("DX11Source") == "foreign" && Read("ForeignNr") == "observe",
            "Startup import persists explicit choices.");
      Check(runtime::hooks_enabled.load() == hooks_before && runtime::streamline_hooks_enabled.load() == streamline_before
                && runtime::dx11_source.load() == source_before && runtime::foreign_nr_yield.load() == foreign_before
                && runtime::configuration_generation.load() == generation && runtime::history_reset_epoch.load() == history,
            "Startup choices require restart and do not pretend to hot-switch runtime hooks/policy.");
      Check(adapter::Undo(&error) && Read("EnableHooks") == "<absent>" && Read("DX11Source") == "<absent>"
                && Read("ForeignNr") == "<absent>", "Undo restores missing startup keys without stamping auto/default.");
      runtime::LoadConfiguration();
      Check(!capture().settings.contains("EnableHooks") && !capture().settings.contains("DX11Source")
                && !capture().settings.contains("ForeignNr"), "Startup key absence survives reload and capture.");
      for (const auto& [key, value] : startup_backup) {
        WritePrivateProfileStringA(runtime::kConfigSection, key.c_str(), (value ? value->c_str() : nullptr), ini_path.c_str());
      }
      runtime::LoadConfiguration();
      const auto persisted = capture();
      constexpr const char* PRESENT_FRAMES_KEY = "NRPresentFrames";
      const auto captured_present_frames = persisted.settings.find(PRESENT_FRAMES_KEY);
      Check(Read(PRESENT_FRAMES_KEY) == "<absent>" && runtime::present_frames.load() == 0u
                && captured_present_frames != persisted.settings.end()
                && captured_present_frames->is_number_integer() && *captured_present_frames == 0u,
            "The legacy INI key stays absent and Full capture exports the Every present default as integer zero.");
      const auto saved_local_size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
      std::wstring saved_local(saved_local_size, L'\0');
      if (saved_local_size != 0) {
        const auto saved_length = GetEnvironmentVariableW(L"LOCALAPPDATA", saved_local.data(), saved_local_size);
        saved_local.resize(saved_length);
      }
      runtime::LoadConfiguration();
      Check(capture().settings == persisted.settings, "Imported and manually edited values survive reload.");
      const auto game_one_bytes = Bytes();
      const auto local = fixture_root / "local-appdata";
      Check(SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str()) != 0, "Controlled shared preset environment.");
      std::filesystem::path library_one;
      Check(presets::LibraryPath(&library_one, &error), "Resolve game one shared library.");
      Check(presets::WriteFile(library_one / L"shared.nrnexus.json", persisted, false, &error), "Save shared preset from game one.");
      base_directory = fixture_root / "game-two";
      std::filesystem::create_directory(base_directory);
      ini_path = (base_directory / "ReShade.ini").string();
      {
        std::ofstream fixture(ini_path, std::ios::binary);
        fixture << "[GENERAL]\r\nPresetPath=game-two.ini\r\n[OTHER.ADDON]\r\nPersistent=29\r\n"
                   "[RenoDX.DLSS5]\r\n" << current_global << policy_keys
                << "NRPresentRestoreScope=1\r\nNRPresentRestoreScopeConfigVersion=1\r\n"
                   "NRIntensity=0.1\r\nNRPresentFrames=1\r\n";
      }
      runtime::LoadConfiguration();
      Check(runtime::present_frames.load() == 1u, "The legacy INI loads explicit one as Game frames.");
      Check(apply({{"NRIntensity", 0.25f}}) && runtime::intensity.load() == 0.25f
                && runtime::present_frames.load() == 1u && Read(PRESENT_FRAMES_KEY) == "1",
            "A partial preset applies its change and preserves the omitted Game frames setting in memory and on disk.");
      std::filesystem::path library_two;
      Check(presets::LibraryPath(&library_two, &error) && library_two == library_one, "Separate game INIs share one preset library.");
      Check(presets::ReadFile(library_two / L"shared.nrnexus.json", &decoded, &error)
                && adapter::Apply(decoded, true, true, &error), "Game two reads and applies game one's preset.");
      const auto decoded_present_frames = decoded.settings.find(PRESENT_FRAMES_KEY);
      Check(decoded.scope == presets::Scope::FULL && decoded_present_frames != decoded.settings.end()
                && decoded_present_frames->is_number_integer() && *decoded_present_frames == 0u,
            "Full preset file round trip preserves explicit NRPresentFrames integer zero.");
      Check(runtime::intensity.load() == 0.95f && Read("NRIntensity") != "0.1", "Game two writes only its selected INI.");
      Check(runtime::present_frames.load() == 0u && Read(PRESENT_FRAMES_KEY) == "0",
            "Applying the Full preset restores Every present from Game frames and writes the legacy INI value zero.");
      runtime::LoadConfiguration();
      Check(runtime::present_frames.load() == 0u && Read(PRESENT_FRAMES_KEY) == "0",
            "Reloading the restored INI keeps explicit zero as Every present.");
      const auto game_two_bytes = Bytes();
      Check(game_two_bytes.find("Persistent=29") != std::string::npos && game_two_bytes.find("PresetPath=game-two.ini") != std::string::npos,
            "Game two unrelated sections remain intact.");
      base_directory = fixture_root;
      ini_path = fixture_ini;
      Check(Bytes() == game_one_bytes, "Game two import never writes game one's INI.");
      runtime::LoadConfiguration();
      Check(capture().settings == persisted.settings && Read("UnregisteredPersistentKnob") == "42",
            "Game one reload preserves its own values and unrelated add-on keys.");
      Check(Bytes().find("Persistent=17") != std::string::npos && Bytes().find("PresetPath=other.ini") != std::string::npos,
            "Game one other sections remain intact.");
      Check(non_global_calls == 0, "All preset writes use global ReShade boundary for the current game.");
      SetEnvironmentVariableW(L"LOCALAPPDATA", (saved_local_size == 0 ? nullptr : saved_local.c_str()));
      std::ofstream receipt("presets.write-events.tsv");
      for (const auto& event : writes) {
        receipt << event.key << '\t' << event.value << '\t' << event.stored << '\n';
      }
      std::cout << "case=presets reads=" << reads << " writes=" << writes.size() << '\n'
                << checks << " checks, " << failures << " failures\n";
      return (failures == 0 ? 0 : 1);
    }
    if (test_case.starts_with("nr-stage-")) {
      const bool explicit_stage = test_case == "nr-stage-explicit";
      Check(runtime::pass_stage[0] == (explicit_stage ? 2u : 0u)
                && runtime::pass_stage[1] == 0u && runtime::pass_stage[2] == (explicit_stage ? 3u : 0u),
            "Missing and invalid stages inherit; explicit stages load unchanged.");
      Check(runtime::hook_point == runtime::kHookRender && runtime::preset == 1
                && runtime::pass_preset[0] == 2 && runtime::pass_follow[0] && runtime::pass_look_result[0].follow,
            "Stage load preserves hook/model/Look/result choices.");
      for (uint32_t pass = 0; pass < 3; ++pass) {
        const auto generation = runtime::configuration_generation.load();
        const auto setting = runtime::kSetPassStage[pass];
        setting.Commit(1.f);
        Check(runtime::configuration_generation.load() == generation + 1, "Stage commit requests feature recreation.");
        Check(Read(setting.key) == "1", "Stage commit persists raw selection.");
        setting.Commit(0.f);
        Check(Read(setting.key) == "0", "Stage reset persists inheritance.");
      }
      runtime::PersistConfig();
    }
    if (test_case.starts_with("nr-model-")) {
      namespace model = renodx::addons::dlss5::nr_model;
      Check(model::SupportsSmallModel(310, 9, 16, 0), "identified 310.9.16 supports B");
      Check(!model::SupportsSmallModel(310, 8, 3, 0) && !model::SupportsSmallModel(310, 9, 15, 0)
                && !model::SupportsSmallModel(310, 9, 17, 0) && !model::SupportsSmallModel(0, 0, 0, 0),
            "old and unknown runtimes do not expose unverified B capability");
      Check(model::ResolvePreset(0, 0, true) == 2 && model::ResolvePreset(0, 0, false) == 0,
            "automatic is B only on the identified runtime");
      Check(model::ResolvePreset(1, 0, true) == 1 && model::ResolvePreset(2, 0, true) == 2,
            "stack inheritance preserves explicit main A/B");
      Check(model::ResolvePreset(1, 2, true) == 2 && model::ResolvePreset(2, 1, true) == 1,
            "A to B and B to A select independent networks");
      Check(model::ResolvePreset(2, 2, true) == 2 && model::ResolvePreset(1, 1, true) == 1,
            "B to B and A to A remain supported");
      Check(model::ResolvePreset(2, 0, false) == 1 && model::ResolvePreset(1, 2, false) == 1,
            "unsupported B falls back to A for main and explicit stack pass");
      Check(model::ResolvePreset(3, 0, false) == 3 && model::ResolvePreset(3, 0, true) == 1,
            "legacy preset 3 round trips and safely falls back on 310.9.16");
      if (test_case == "nr-model-explicit") {
        Check(runtime::preset == 1 && runtime::pass_preset[0] == 2 && runtime::pass_preset[1] == 1
                  && runtime::pass_preset[2] == 0 && runtime::pass_follow[0],
              "production load preserves explicit pass models independently of appearance sharing");
      } else if (test_case == "nr-model-legacy") {
        Check(runtime::preset == 3 && runtime::pass_preset[0] == 2, "production load preserves legacy main and unsupported B request");
      } else {
        Check(runtime::preset == 0 && runtime::pass_preset[0] == 0 && runtime::pass_preset[1] == 0
                  && runtime::pass_preset[2] == 0, "missing/invalid selections use automatic and inherit defaults");
      }
      runtime::PersistConfig();
      Check(Read("NRPreset") == std::to_string(runtime::preset.load())
                && Read("NRPass2Preset") == std::to_string(runtime::pass_preset[0].load())
                && Read("NRPass3Preset") == std::to_string(runtime::pass_preset[1].load())
                && Read("NRPass4Preset") == std::to_string(runtime::pass_preset[2].load()),
            "production persistence saves raw model choices, not runtime fallback values");
      runtime::stack_passes = 2;
      runtime::direct_runtime_requirements.dual_models = true;
      runtime::preset = 1;
      runtime::pass_preset[0] = 0;
      const uint64_t generation = runtime::configuration_generation.load();
      runtime::kSetPreset.Commit(2.f);
      runtime::kSetPassPreset[0].Commit(1.f);
      Check(runtime::configuration_generation.load() == generation + 2,
            "main and per-pass model changes each trigger production feature recreation");
      if (test_case == "nr-model-explicit") {
        namespace presets = renodx::addons::dlss5::presets;
        runtime::kSetStackPasses.Commit(2.f);
        runtime::kSetPassFollow[0].Commit(1.f);
        const auto epoch = [] { return runtime::history_reset_epoch.load(); };
        const auto generation = runtime::configuration_generation.load();
        const auto configuration = runtime::present_restore_configuration.epoch;
        const auto history = epoch();
        runtime::kSetPassIntensity[2].Commit(0.5f);
        runtime::kSetPassLocalTone[0].Commit(0.5f);
        Check(epoch() == history && runtime::present_restore_configuration.epoch == configuration
                  && std::stof(Read("NRPass4Intensity")) == 0.5f
                  && std::stof(Read("NRPass2LocalTone")) == 0.5f,
              "settings store dormant and inherited values without changing active history or configuration");

        std::string steering_error;
        const auto apply_tone = [&](float value) {
          return runtime::preset_ui::Apply(
              {.scope = presets::Scope::FULL, .settings = {{"NRPass2LocalTone", value}}},
              true, false, &steering_error);
        };
        Check(apply_tone(0.25f) && std::stof(Read("NRPass2LocalTone")) == 0.25f
                  && epoch() == history && runtime::present_restore_configuration.epoch == configuration,
              "preset stores an inherited value without claiming an active change");
        runtime::kSetLocalTone.Commit(0.75f);
        const auto changed = epoch();
        Check(changed == history + 1 && runtime::ReadModelSteering(1).local_tone == 0.75f,
              "a real change to actively inherited model steering resets once");
        runtime::kSetPassFollow[0].Commit(0.f);
        Check(epoch() == changed + 1 && runtime::ReadModelSteering(1).local_tone == 0.25f,
              "forcing a different previously stored steering value resets once");
        const auto explicit_history = epoch();
        Check(apply_tone(0.5f) && epoch() == explicit_history + 1
                  && runtime::configuration_generation.load() == generation,
              "active preset steering resets history without recreating model handles");

        renodx::addons::dlss5::bridge::OwnedParameters model_parameters;
        runtime::NrFeatureSlot slot{.parameters = &model_parameters};
        runtime::SetModelParameters(slot, 1, epoch(), 0, 0, false, 0);
        float sent_tone = 0.f;
        Check(NVSDK_NGX_SUCCEED(model_parameters.Get("DLSSNR.LocalToneStrength", &sent_tone))
                  && sent_tone == 0.5f,
              "the model receives the effective value resolved by the same production reader");
      }
      runtime::kSetPassPreset[0].Commit(0.f);
      Check(runtime::pass_preset[0] == 0 && Read("NRPass2Preset") == "0", "inherit reset is persisted");
      const auto equivalent_generation = runtime::configuration_generation.load();
      const auto equivalent_reset = runtime::history_reset_epoch.load();
      const auto equivalent_restore = runtime::present_restore_configuration.epoch;
      runtime::kSetPreset.Commit(0.f);
      Check(Read("NRPreset") == "0" && runtime::configuration_generation.load() == equivalent_generation
                && runtime::history_reset_epoch.load() == equivalent_reset
                && runtime::present_restore_configuration.epoch == equivalent_restore,
            "B to Auto persists the new choice and preserves both active B histories");
      runtime::kSetPassPreset[0].Commit(2.f);
      Check(Read("NRPass2Preset") == "2" && runtime::configuration_generation.load() == equivalent_generation,
            "explicit B and inherited B share a creation request");
      std::string model_preset_error;
      Check(runtime::preset_ui::Apply(
                {.scope = renodx::addons::dlss5::presets::Scope::QUALITY, .settings = {{"NRPreset", 2}}},
                false, false, &model_preset_error, false, nullptr, true)
                && Read("NRPreset") == "2" && runtime::configuration_generation.load() == equivalent_generation
                && runtime::history_reset_epoch.load() == equivalent_reset
                && runtime::present_restore_configuration.epoch == equivalent_restore,
            "applying the equivalent Auto to B preset preserves the resolved model, history and restore identities");
      renodx::addons::dlss5::bridge::OwnedParameters parameters;
      for (uint32_t selected : {1u, 2u}) {
        runtime::SetNrCreateParameters(&parameters, 640, 360, 640, 360, 0, false, selected);
        uint32_t sent = 99;
        Check(NVSDK_NGX_SUCCEED(parameters.Get("DLSSNR.Hint.Render.Preset", &sent)) && sent == selected,
              "production create block writes the resolved network as an unsigned NGX parameter");
      }
      if (test_case == "nr-model-default") {
        const auto old_declaration = runtime::native_fg_declaration.load();
        const bool old_off = runtime::native_fg_public_off.load();
        const auto old_options_generation = runtime::native_fg_options_generation.load();
        const auto old_options_ns = runtime::native_fg_options_changed_ns.load();
        const auto old_history = runtime::history_reset_epoch.load();
        runtime::native_fg_public_off = false;
        runtime::OnNativeFgOptions(true);
        Check(runtime::native_fg_declaration.load() == runtime::NativeFgDeclaration::kOn
                  && runtime::native_fg_options_generation.load() == old_options_generation
                  && runtime::history_reset_epoch.load() == old_history,
              "first successful On declaration is observable without changing scheduling or history");
        runtime::OnNativeFgOptions(false);
        Check(runtime::native_fg_declaration.load() == runtime::NativeFgDeclaration::kOff
                  && runtime::history_reset_epoch.load() == old_history,
              "public Off remains distinct from unobserved FG and adds no reset without an owner");
        runtime::native_fg_declaration = old_declaration;
        runtime::native_fg_public_off = old_off;
        runtime::native_fg_options_generation = old_options_generation;
        runtime::native_fg_options_changed_ns = old_options_ns;
        const float old_intensity = runtime::intensity.load();
        const float old_structure = runtime::local_structure_strength.load();
        const bool old_mask = runtime::use_auto_mask.load();
        const bool old_independent = runtime::skin_independent.load();
        const bool old_look = runtime::look_mode.load();
        const float old_strength = runtime::look_strength.load();
        auto slot = std::make_unique<runtime::NrFeatureSlot>();
        slot->parameters = &parameters;
        for (uint32_t preset : {1u, 2u}) {
          runtime::SetNrCreateParameters(&parameters, 640, 360, 640, 360, 0, false, preset);
          for (float value : {0.f, 0.5f, 1.f, 1.5f, 2.f}) {
            runtime::intensity = value;
            runtime::SetModelParameters(*slot, 0, runtime::history_reset_epoch.load(), 0, 0, false, 0);
            float sent = -1.f;
            Check(NVSDK_NGX_SUCCEED(parameters.Get("DLSSNR.Intensity", &sent)) && sent == value,
                  "A/B production evaluate block sends the full 0-2 model intensity without a clamp at 1");
          }
        }
        for (bool mask : {false, true}) {
          runtime::use_auto_mask = mask;
          for (bool independent : {false, true}) {
            runtime::skin_independent = independent;
            for (float value : {0.f, 1.f, 1.5f, 2.f}) {
              runtime::local_structure_strength = value;
              runtime::SetModelParameters(*slot, 0, runtime::history_reset_epoch.load(), 0, 0, false, 0);
              float sent = -1.f;
              Check(NVSDK_NGX_SUCCEED(parameters.Get("DLSSNR.LocalStructureStrength", &sent))
                        && sent == (mask && independent ? (std::min)(value, 1.f) : value),
                    "production structure clamp requires both the character mask and independent skin");
            }
          }
        }
        runtime::look_mode = true;
        const renodx::addons::dlss5::look::Frame frame{.nr_width = 640, .nr_height = 360, .full_width = 640, .full_height = 360};
        for (float value : {0.f, 0.5f, 1.f, 1.5f, 2.f}) {
          runtime::look_strength = value;
          const auto settings = runtime::LookSettingsSnapshot(false);
          Check(renodx::addons::dlss5::look::MakeConstants(settings, frame).strength == value,
                "enabled Look Stage preserves the five result-strength values in GPU constants");
        }
        runtime::look_mode = false;
        Check(runtime::LookSettingsSnapshot(false).strength == 1.f && runtime::look_strength.load() == 2.f,
              "disabled result shaping uses neutral strength and retains the saved value");
        runtime::intensity = old_intensity;
        runtime::local_structure_strength = old_structure;
        runtime::use_auto_mask = old_mask;
        runtime::skin_independent = old_independent;
        runtime::look_mode = old_look;
        runtime::look_strength = old_strength;
      }
    }
    using renodx::addons::dlss5::look::AccumulationMode;
    if (test_case == "new" || test_case == "empty-section") {
      const auto after_sr = runtime::LookSettingsSnapshots(true);
      const auto before_sr = runtime::LookSettingsSnapshots(false);
      Check(runtime::kLookResult[0].accumulation_mode.Get() == static_cast<float>(AccumulationMode::OFF)
                && after_sr[0].accumulation == AccumulationMode::OFF && after_sr[0].accumulation_ms == 80.f
                && before_sr[0].accumulation == AccumulationMode::OFF
                && !runtime::temporal_guide_estimation_enabled.load(),
            "first install defaults to Off at 80 ms without enabling guide estimation or pre-SR");
    }
    if (test_case.starts_with("accumulation-")) {
      const auto check = [&] {
        const auto after_sr = runtime::LookSettingsSnapshots(true);
        const auto before_sr = runtime::LookSettingsSnapshots(false);
        if (test_case == "accumulation-existing-empty") {
          Check(runtime::kLookResult[0].accumulation_mode.Get() == static_cast<float>(AccumulationMode::OFF)
                    && after_sr[0].accumulation == AccumulationMode::OFF && after_sr[0].accumulation_ms == 103.f
                    && before_sr[0].accumulation == AccumulationMode::OFF,
                "v8 without a stored choice uses Off while keeping the 103 ms response");
        } else if (test_case == "accumulation-only-legacy") {
          Check(after_sr[0].accumulation == AccumulationMode::OFF,
                "a retired key alone is existing-install evidence and preserves the opt-out");
        } else if (test_case == "accumulation-layered") {
          Check(before_sr[0].accumulation == AccumulationMode::OFF
                    && after_sr[1].accumulation == AccumulationMode::OPTICAL_FLOW
                    && after_sr[1].accumulation_ms == 103.f && before_sr[1].accumulation == AccumulationMode::OFF
                    && runtime::kLookResult[0].accumulation_mode.Get() == static_cast<float>(AccumulationMode::AUTO),
                "the follower keeps the explicit legacy Auto choice");
          Check(before_sr[2].accumulation == AccumulationMode::OPTICAL_FLOW && before_sr[2].accumulation_ms == 92.f,
                "independent pass 3's active manual mode wins over legacy Detail Off");
          Check(before_sr[3].accumulation == AccumulationMode::OFF
                    && after_sr[3].accumulation_ms == 103.f
                    && runtime::pass_look_result[2].accumulation_mode.load() == 1
                    && runtime::pass_look_result[2].accumulation_ms.load() == 111.f
                    && runtime::pass_look_result[2].accumulation_pre_sr.load(),
                "pass 4 inherits without losing its dormant migrated tuple");
        } else {
          Check(after_sr[0].accumulation == AccumulationMode::OPTICAL_FLOW_PLUS && after_sr[0].accumulation_ms == 87.f
                    && before_sr[0].accumulation == AccumulationMode::OFF,
                "explicit current fields independently take precedence over the legacy manual tuple");
          Check(after_sr[1].accumulation == AccumulationMode::OFF
                    && runtime::kLookResult[2].accumulation_mode.Get() == static_cast<float>(AccumulationMode::AUTO)
                    && after_sr[2].accumulation == AccumulationMode::OPTICAL_FLOW,
                "saved Plus, Off and Auto remain distinct for independent passes");
        }
      };
      check();
      Check(Read("ConfigVersion") == std::to_string(runtime::kConfigVersion)
                && Read("NREditAccumulationMode") != "<absent>" && Read("NREditAccumulationMs") != "<absent>"
                && Read("NREditAccumulationPreSR") != "<absent>",
            "migration durably writes the new choices and schema");
      for (const auto& keys : renodx::addons::dlss5::look::kAccumulationKeys) {
        Check(!WasWritten(keys.old_manual) && !WasWritten(keys.old_time)
                  && !WasWritten(keys.old_manual_detail) && !WasWritten(keys.old_detail),
              "retired input fields are never written");
      }
      runtime::LoadConfiguration();
      check();
      if (test_case == "accumulation-layered") {
        runtime::kSetPassLookFollow[2].Commit(0.f);
        const auto before_sr = runtime::LookSettingsSnapshots(false);
        Check(before_sr[3].accumulation == AccumulationMode::OPTICAL_FLOW && before_sr[3].accumulation_ms == 111.f,
              "turning inheritance off exposes the retained pass 4 configuration");
      }
    }
    if (test_case.starts_with("pass-result-")) {
      auto result = runtime::LookSettingsSnapshots(false);
      Check(result[0].strength == 1.4f && result[0].halo == 0.3f
                && result[0].accumulation == AccumulationMode::OPTICAL_FLOW && result[0].accumulation_ms == 60.f,
            "main result controls retain the existing spatial keys and migrate active manual stabilization");
      if (test_case == "pass-result-default") {
        for (uint32_t pass = 1; pass < runtime::kMaxNrPasses; ++pass) {
          Check(runtime::pass_look_result[pass - 1].follow.load()
                    && result[pass].strength == result[0].strength && result[pass].halo == result[0].halo
                    && result[pass].accumulation == result[0].accumulation
                    && result[pass].accumulation_ms == result[0].accumulation_ms,
                "old configuration applies the shared result to every pass unchanged");
        }
      } else if (test_case == "pass-result-custom") {
        Check(result[1].strength == 0.4f && result[1].halo == 0.8f
                  && result[1].accumulation == AccumulationMode::OPTICAL_FLOW && result[1].accumulation_ms == 120.f,
              "pass 2 resolves independent gains, limits and the migrated ordinary temporal mode");
        Check(result[2].strength == 1.f && result[2].halo == 0.f && result[2].accumulation == AccumulationMode::OFF,
              "pass 3 can disable result shaping independently");
        Check(result[3].strength == result[0].strength, "pass 4 continues inheriting the main settings");
        const renodx::addons::dlss5::look::Frame frame{.nr_width = 640, .nr_height = 360, .full_width = 640, .full_height = 360};
        const auto first = renodx::addons::dlss5::look::MakeConstants(result[0], frame);
        const auto second = renodx::addons::dlss5::look::MakeConstants(result[1], frame);
        Check(first.strength == 1.4f && second.strength == 0.4f && first.halo != second.halo,
              "GPU constant generation uses each pass result snapshot");
        runtime::kSetPassLookFollow[0].Commit(1.f);
        result = runtime::LookSettingsSnapshots(false);
        Check(result[1].strength == 1.4f && runtime::pass_look_result[0].strength.load() == 0.4f,
              "enabling inheritance preserves independent stored values");
        runtime::kSetPassLookFollow[0].Commit(0.f);
        runtime::PersistConfig();
        Check(Read("NRPass2LookStrength") == "0.400000" || Read("NRPass2LookStrength") == "0.4",
              "independent result value persists");
        runtime::LoadConfiguration();
        Check(runtime::LookSettingsSnapshots(false)[1].strength == 0.4f,
              "independent result values survive a configuration reload");
        runtime::ResetSettings({runtime::kPassLookResultSettings});
        Check(runtime::pass_look_result[0].follow.load() && runtime::pass_look_result[0].strength.load() == 1.f,
              "result reset restores inheritance and stored defaults");
      } else {
        Check(result[1].strength == 1.f && result[1].halo == 1.f && result[1].detail_radius == 0.25f
                  && result[1].accumulation == AccumulationMode::OFF, "invalid result values use the established defaults");
        Check(runtime::LookSettingsSnapshots(true)[1].accumulation == AccumulationMode::OPTICAL_FLOW
                  && runtime::pass_look_result[0].accumulation_ms.load() == 250.f
                  && !runtime::pass_look_result[0].accumulation_pre_sr.load(),
              "invalid modes use legacy Auto while explicit current response is clamped");
      }
    }
    Check(reads > 0, "production load called real ReShade typed/raw boundary");
    Check(runtime::ReShadeBaseDirectory() == base_directory && base_queries > 0,
          "production raw INI base path is the controlled fixture directory");
    Check(non_global_calls == 0, "configuration I/O targets global INI");

    if (migration || test_case == "old-arbitrary") {
      const bool failed = test_case.find("-fail-") != std::string::npos;
      const bool read_only = test_case == "pre8-future-scope" || test_case == "pre8-future-policy"
          || test_case == "pre8-malformed-sdr-version" || test_case == "pre8-future-sdr-version";
      if (read_only) {
        Check(Read("ConfigVersion") == "7" && !WasWritten("ConfigVersion"), "unsupported schema is not stamped current");
        if (test_case == "pre8-future-scope") {
          Check(Read(VERSION_KEY) == "99" && Read(SCOPE_KEY) == "0", "future scope pair preserved");
          Check(!WasWritten(SCOPE_KEY) && !WasWritten(VERSION_KEY), "future scope receives no writes");
        } else if (test_case == "pre8-future-policy") {
          Check(Read("NRPresentSdrRestorePolicy") == "0" && Read("NRPresentHdrPedestalPolicy") == "0",
                "future policy values preserved");
          Check(!WasWritten("NRPresentSdrRestorePolicy") && !WasWritten("NRPresentHdrPedestalPolicy"),
                "future policies receive no writes");
        } else {
          Check(Read("NRPresentSdrRestoreConfigVersion")
                        == (test_case == "pre8-malformed-sdr-version" ? "garbage" : "99")
                    && Read("NRPresentSdrRestorePolicy") == "0",
                "malformed SDR schema and value preserved");
          Check(!WasWritten("NRPresentSdrRestoreConfigVersion") && !WasWritten("NRPresentSdrRestorePolicy"),
                "malformed SDR schema receives no writes");
          Check(!runtime::present_sdr_restore_config_writable.load(), "malformed SDR schema is runtime read-only");
        }
      } else if (failed) {
        Check(Read("ConfigVersion") == "7" && !WasWritten("ConfigVersion"), "failed migration does not stamp success");
        Check(WasWritten(failed_key.c_str()), "migration failure injection reached actual writer");
        Check(Configuration().scope == scope::Scope::FINAL_PRESENT_ONLY && !Configuration().inherited,
              "failed migration retains previously loaded explicit scope0");
        Check(runtime::present_sdr_restore_policy.load() == 0, "failed migration retains previously loaded SDR policy");
        Check(runtime::debug_bypass_sdr_restore.load() && runtime::debug_bypass_hdr_pedestal.load(),
              "failed migration retains previously loaded bypass state");
      } else {
        CheckPair("1");
        Check(!Configuration().inherited && Configuration().scope == scope::Scope::FINAL_PRESENT_AND_PRE_FG,
              "old configuration migrates to explicit scope1");
        Check(Read("NRPresentSdrRestorePolicy") == "1" && Read("NRPresentHdrPedestalPolicy") == "1",
              "pre8 Legacy and old NRSdrBlackRestore migrate to Off policies");
        Check(Read("NRPresentSdrRestoreConfigVersion") == "1" && Read("NRPresentHdrPedestalConfigVersion") == "1",
              "migrated policies store current schemas");
        Check(Read("NRDebugBypassSdrRestore") == "0" && Read("NRDebugBypassHdrPedestal") == "0",
              "migration clears restore bypass flags");
        Check(Read("ConfigVersion") == std::to_string(runtime::kConfigVersion), "successful migration stamps current schema");
        for (const auto& event : writes) {
          if (event.key == "ConfigVersion") Check(event.pair_present_at_global, "recommended settings verified before stamp");
        }
      }
      Check(Read("UnregisteredPersistentKnob") == "42", "migration preserves unknown setting");
      if (migration) {
        Check(Read("NRIntensity") == "0.75" && Read("NRDisplayPedestal") == "2", "migration preserves unrelated tuning");
      }
    } else if (test_case == "reset") {
      Check(runtime::hdr_brightness_protection.load() == 0.f, "INI can disable HDR brightness protection.");
      Check(Configuration().scope == scope::Scope::FINAL_PRESENT_ONLY
                && runtime::present_sdr_restore_policy.load() == 0
                && runtime::debug_bypass_sdr_restore.load() && runtime::debug_bypass_hdr_pedestal.load(),
            "reset starts from explicit diagnostic choices");
      Check(runtime::features.empty(), "reset host has no GPU features to release");
      namespace profile = runtime::profile_ui;
      namespace data = renodx::addons::dlss5::profiles;
      profile::loaded = profile::writable = true;
      profile::dirty = profile::save_failed = false;
      profile::active = -1;
      profile::game_id = std::string(32, 'a');
      profile::storage_path = base_directory / "reset-profiles" / "slots.json";
      std::filesystem::create_directories(profile::storage_path.parent_path());
      profile::state = data::EmptyState(std::string(64, 'a'));
      profile::defaults_snapshot = profile::Snapshot(true);
      profile::observed_snapshot = profile::Snapshot();
      profile::observed_epoch = runtime::profile_commit_epoch.load();
      profile::observed_reload_epoch = runtime::profile_reload_epoch.load();
      writes.clear();
      profile::Initialize();
      profile::RequestReset(3);
      const auto deadline = GetTickCount64() + 10000;
      while (profile::Resetting() || profile::Busy()) {
        profile::Tick();
        if (GetTickCount64() > deadline) throw std::runtime_error("Reset did not settle.");
        Sleep(1);
      }
      Check(!profile::save_failed && profile::active == -1, "asynchronous reset completes with detached profiles");
      CheckPair("1");
      Check(!Configuration().inherited && Configuration().scope == scope::Scope::FINAL_PRESENT_AND_PRE_FG,
            "reset publishes explicit scope1");
      Check(Read("NRPresentSdrRestorePolicy") == "1" && Read("NRPresentHdrPedestalPolicy") == "1",
            "reset persists SDR Off and HDR Off");
      Check(WasWritten("NRHdrBrightnessProtection") && runtime::hdr_brightness_protection.load() == 1.f,
            "Factory reset restores and saves full HDR brightness protection.");
      Check(Read("NRDebugBypassSdrRestore") == "0" && Read("NRDebugBypassHdrPedestal") == "0",
            "reset persists false restore bypass flags");
      Check(Read("ConfigVersion") == std::to_string(runtime::kConfigVersion), "reset preserves current schema");
      Check(Read("NREditAccumulationMode") == "0" && Read("NRPass2EditAccumulationMode") == "0"
                && std::ranges::all_of(runtime::kLookResult, [](const auto& pass) {
                     return pass.accumulation_mode.Get() == static_cast<float>(AccumulationMode::OFF);
                   })
                && runtime::LookSettingsSnapshots(true)[0].accumulation == AccumulationMode::OFF
                && !runtime::temporal_guide_estimation_enabled.load(),
            "factory reset saves Off for persisted passes and resets the dormant defaults");
      for (const auto& event : writes) {
        if (event.key == "ConfigVersion") Check(event.pair_present_at_global, "reset verifies restore defaults before stamp");
      }
      Check(Read("UnregisteredPersistentKnob") == "42", "reset preserves unregistered key");
    } else if (test_case.starts_with("nr-model-") || test_case.starts_with("nr-stage-") || test_case.starts_with("pass-result-")
               || test_case.starts_with("nr-resolution-") || test_case == "profiles" || test_case == "capability-ui"
               || test_case == "native-prefg-resolution-config" || test_case == "control-mask-depth"
               || test_case.starts_with("legacy-core-")) {
      CheckPair("1");
      Check(!Configuration().inherited && Configuration().scope == scope::Scope::FINAL_PRESENT_AND_PRE_FG,
            "model selection leaves explicit restore scope unchanged");
    } else if (test_case.starts_with("accumulation-")) {
      // Dedicated configuration and persistence assertions above.
    } else if (test_case == "v8-legacy-key") {
      CheckPair("0");
      Check(!Configuration().inherited && Configuration().scope == scope::Scope::FINAL_PRESENT_ONLY,
            "v8 explicit diagnostic scope0 retained with missing SDR policy");
      Check(runtime::present_sdr_restore_policy.load() == 1,
            "v8 missing SDR formal policy loads Off despite legacy NRSdrBlackRestore");
      Check(Bytes() == before && std::all_of(writes.begin(), writes.end(), [](const WriteEvent& event) {
              return event.key == "ConfigVersion" && event.value == std::to_string(runtime::kConfigVersion);
            }), "v8 missing SDR policy preserves explicit configuration; same-version stamp is allowed");
    } else if (test_case == "new" || test_case == "empty-section" || test_case == "old-registry") {
      Check(!Configuration().inherited && Configuration().scope == scope::Scope::FINAL_PRESENT_AND_PRE_FG,
            "new add-on defaults to explicit scope 1");
      CheckPair("1");
      Check(Read("NRPresentSdrRestorePolicy") == "1" && Read("NRPresentHdrPedestalPolicy") == "1",
            "new policies default to Off");
      Check(Read("NRDebugBypassSdrRestore") == "0" && Read("NRDebugBypassHdrPedestal") == "0",
            "new restore bypass defaults false");
      Check(Read("ConfigVersion") == std::to_string(runtime::kConfigVersion), "new initialization global stamp");
      bool saw_global = false;
      for (const auto& event : writes) {
        if (event.key == "ConfigVersion") {
          saw_global = true;
          Check(event.pair_present_at_global, "scope pair durably stored BEFORE global stamp");
        }
      }
      Check(saw_global, "first initialization actually wrote global stamp");
      if (test_case == "old-registry") Check(Read("NRIntensity") == "0.75", "v8 missing scope initialization preserves tuning");
    } else if (test_case == "fail-scope" || test_case == "fail-version" || test_case == "fail-sdr"
               || test_case == "fail-hdr" || test_case == "fail-bypass"
               || test_case == "fail-sdr-version" || test_case == "fail-hdr-version") {
      Check(Read("ConfigVersion") == "<absent>" && !WasWritten("ConfigVersion"), "failed pair has no global stamp");
      const auto loaded = scope::Load({.section_known = true});
      Check(Configuration().scope == loaded.scope && Configuration().inherited == loaded.inherited
                && Configuration().source == loaded.source && !Configuration().initialize_new,
            "failed initialization retains loaded scope classification and clears pending initialization");
      Check(WasWritten(failed_key.c_str()), "failure injection exercised actual pair writer");
    } else if (test_case == "scope0" || test_case == "scope1" || test_case == "new-reload") {
      const bool expanded = test_case == "scope1" || test_case == "new-reload";
      Check(!Configuration().inherited, "persisted explicit scope survives production load/restart");
      Check(Configuration().scope == (expanded ? scope::Scope::FINAL_PRESENT_AND_PRE_FG
                                               : scope::Scope::FINAL_PRESENT_ONLY), "correct loaded scope");
      CheckPair(expanded ? "1" : "0");
      Check(!WasWritten(SCOPE_KEY) && !WasWritten(VERSION_KEY), "valid pair is not reinitialized");
      Check(Bytes() == before, "valid explicit configuration remains byte-preserved on load");
      if (test_case != "new-reload") {
        Check(Read("NRPresentSdrRestorePolicy") == "0" && Read("NRPresentHdrPedestalPolicy") == "2",
              "v8 explicit diagnostic policies retained");
        Check(Read("NRDebugBypassSdrRestore") == "1" && Read("NRDebugBypassHdrPedestal") == "1",
              "v8 explicit diagnostic bypass choices retained");
      }
    } else if (test_case == "select" || test_case == "future-policy" || test_case == "save-fail-scope"
               || test_case == "save-fail-version") {
      const std::vector<const char*> policies = {"NRPresentSdrRestorePolicy", "NRPresentSdrRestoreConfigVersion",
          "NRSdrBlackRestore", "NRPresentHdrPedestalPolicy", "NRPresentHdrPedestalConfigVersion", "NRDisplayPedestal"};
      std::vector<std::string> previous;
      for (const auto* key : policies) previous.push_back(Read(key));
      Check(Bytes() == before, "production load preserves policy fixtures before explicit selection");
      for (const auto* key : policies) Check(!WasWritten(key), "load does not rewrite policy keys");
      writes.clear();
      if (test_case == "save-fail-scope") failed_key = SCOPE_KEY;
      if (test_case == "save-fail-version") failed_key = VERSION_KEY;
      const bool saved = runtime::CONFIG_TEST_SCOPE_SAVE(scope::Scope::FINAL_PRESENT_AND_PRE_FG);
      // ReShade's void setter cannot report a dropped idempotent version write.
      // A previously stored version1 still verifies the complete selected pair.
      const bool expected_saved = test_case != "save-fail-scope";
      Check(saved == expected_saved, "actual explicit save reports verified pair success/failure");
      if (saved) {
        CheckPair("1");
        Check(!Configuration().inherited && Configuration().scope == scope::Scope::FINAL_PRESENT_AND_PRE_FG,
              "successful explicit save publishes selected scope");
      }
      if (!saved) Check(Configuration().scope == scope::Scope::FINAL_PRESENT_ONLY, "failed save does not publish selection");
      for (size_t index = 0; index < policies.size(); ++index) {
        Check(Read(policies[index]) == previous[index] && !WasWritten(policies[index]), "scope selection preserves policy key");
      }
      Check(!WasWritten("ConfigVersion"), "explicit scope save does not stamp global schema");
    } else {
      CheckInherited();
      Check(Bytes() == before, "invalid/future INI remains byte-preserved");
      if (test_case != "malformed-scope" && test_case != "incomplete-pair") {
        Check(!Configuration().writable, "damaged version/future configuration read-only");
        writes.clear();
        Check(!runtime::CONFIG_TEST_SCOPE_SAVE(scope::Scope::FINAL_PRESENT_ONLY), "read-only production save refused");
        Check(writes.empty() && Bytes() == before, "refused save makes no writes");
      }
    }
    if ((migration && test_case.find("-fail-") == std::string::npos
         && test_case != "pre8-future-scope" && test_case != "pre8-future-policy"
         && test_case != "pre8-malformed-sdr-version" && test_case != "pre8-future-sdr-version")
        || test_case == "old-arbitrary" || test_case == "new" || test_case == "empty-section"
        || test_case == "new-reload" || test_case == "old-registry" || test_case == "reset") {
      Check(runtime::present_sdr_restore_policy.load() == 1, "loaded SDR policy is Off after defaults/migration");
      {
        std::shared_lock lock(runtime::hdr_pedestal_policy_state.mutex);
        Check(runtime::hdr_pedestal_policy_state.configuration.policy
                  == renodx::addons::dlss5::present_hdr_pedestal::Policy::OFF,
              "loaded HDR policy is Off after defaults/migration");
      }
      Check(!runtime::debug_bypass_sdr_restore.load() && !runtime::debug_bypass_hdr_pedestal.load(),
            "loaded restore bypass flags are false after defaults/migration");
    }
    if (test_case == "scope0" || test_case == "scope1") {
      Check(runtime::present_sdr_restore_policy.load() == 0, "v8 explicit SDR Legacy remains loaded");
      {
        std::shared_lock lock(runtime::hdr_pedestal_policy_state.mutex);
        Check(runtime::hdr_pedestal_policy_state.configuration.policy
                  == renodx::addons::dlss5::present_hdr_pedestal::Policy::LEGACY_SMOOTH,
              "v8 explicit HDR Smooth remains loaded");
      }
      Check(runtime::debug_bypass_sdr_restore.load() && runtime::debug_bypass_hdr_pedestal.load(),
            "v8 explicit bypass choices remain loaded");
    }
    if (test_case == "scope1") {
      const auto set = [&](const char* key, const char* value) {
        Check(WritePrivateProfileStringA("RenoDX.DLSS5", key, value, ini_path.c_str()) != FALSE,
              "write XeFG migration fixture");
      };
      constexpr const char* key = "NRPresentBlockHudless";
      constexpr const char* marker = "NRPresentBlockHudlessConfigVersion";
      set(key, "0");
      set(marker, nullptr);
      failed_key = key;
      runtime::LoadConfiguration();
      Check(!runtime::present_block_hudless.load() && Read(marker) == "<absent>",
            "failed XeFG default write leaves old choice and no migration stamp");
      failed_key = marker;
      runtime::LoadConfiguration();
      Check(Read(marker) == "<absent>", "failed XeFG stamp remains retryable");
      failed_key.clear();
      runtime::LoadConfiguration();
      Check(runtime::present_block_hudless.load() && Read(key) == "1" && Read(marker) == "1",
            "old explicit false migrates once to single-color default");
      Check(Read("NRPresentSdrRestorePolicy") == "0" && Read("NRPresentHdrPedestalPolicy") == "2",
            "XeFG migration preserves unrelated diagnostic policies");
      runtime::kSetPresentBlockHudless.Commit(false);
      runtime::LoadConfiguration();
      Check(!runtime::present_block_hudless.load() && Read(key) == "0",
            "manual dual-color choice survives configuration reload");
      set(marker, "99");
      runtime::LoadConfiguration();
      Check(!runtime::present_block_hudless.load() && Read(marker) == "99",
            "future XeFG migration marker is preserved");
      set(marker, "garbage");
      runtime::LoadConfiguration();
      Check(!runtime::present_block_hudless.load() && Read(marker) == "garbage",
            "malformed XeFG marker is preserved");
    }
    if (test_case == "new" || test_case == "empty-section") {
      Check(runtime::present_block_hudless.load() && Read("NRPresentBlockHudless") == "1"
                && Read("NRPresentBlockHudlessConfigVersion") == "1",
            "fresh configuration persists single-color default and migration marker");
    }
    char unrelated[64]{};
    GetPrivateProfileStringA("OTHER.ADDON", "Persistent", "", unrelated, sizeof(unrelated), ini_path.c_str());
    Check(std::string(unrelated) == "17", "unrelated add-on section preserved");
    Check(non_global_calls == 0, "all save calls remain global");
    std::ofstream receipt(test_case + ".write-events.tsv");
    for (const auto& event : writes) {
      receipt << event.key << '\t' << event.value << '\t' << event.stored << '\t' << event.pair_present_at_global << '\n';
    }
    std::ofstream before_receipt(test_case + ".before.ini", std::ios::binary);
    before_receipt << before;
    std::ofstream after_receipt(test_case + ".after.ini", std::ios::binary);
    after_receipt << Bytes();
    std::cout << "case=" << test_case << " reads=" << reads << " writes=" << writes.size() << '\n'
              << checks << " checks, " << failures << " failures\n";
    return (failures == 0 ? 0 : 1);
  } catch (const std::exception& exception) {
    std::cerr << "ERROR: " << exception.what() << '\n';
    return 2;
  }
}
