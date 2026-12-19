/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "../brand.h"
#include "../fg_input.hpp"
#include "../temporal_fg_api.hpp"
#include "../temporal_xefg_pacing_api.hpp"
#include "../temporal/vfg_configuration.hpp"

namespace renodx::addons::dlss5::ui::independent_fg_panel {

// Existing page IDs are also used by snapshots and the profile reset commands.
enum class Page : uint8_t { QUALITY = 0, MULTIPASS = 1, DIAGNOSTICS = 2, ADVANCED = 3, FRAME_GENERATION = 4 };
inline constexpr std::array kPageOrder{Page::QUALITY, Page::MULTIPASS, Page::FRAME_GENERATION, Page::DIAGNOSTICS, Page::ADVANCED};
inline constexpr const char* kPageNames[]{"Quality", "Multi-Pass", "Frame generation", "Diagnostics", "Advanced"};

constexpr int PagePosition(Page page) {
  for (size_t index = 0; index < kPageOrder.size(); ++index) {
    if (kPageOrder[index] == page) return static_cast<int>(index);
  }
  return 0;
}

constexpr Page PageAt(int index) {
  return (index >= 0 && index < static_cast<int>(kPageOrder.size()) ? kPageOrder[index] : Page::QUALITY);
}

constexpr std::optional<int> ResetTarget(Page page) {
  switch (page) {
    case Page::QUALITY: return 0;
    case Page::MULTIPASS: return 1;
    case Page::ADVANCED: return 2;
    case Page::FRAME_GENERATION: return 4;
    case Page::DIAGNOSTICS: return {};
  }
  return {};
}

inline constexpr char kDlssMfgModelKey[] = "NRDLSSMFGModel";
inline constexpr char kDlssMfgMultiplierKey[] = "NRDLSSMFGMultiplier";
inline constexpr uint32_t kDlssMfgVfgModel = 2u;
inline constexpr std::array kDlssMfgModels{"DLSS-G", "XeSS-FG", "NVIDIA VFG"};
inline constexpr std::array kDlssMfgModelDisplayOrder{1u, 0u, kDlssMfgVfgModel};
inline constexpr uint32_t kDefaultDlssMfgModel = kDlssMfgModelDisplayOrder.front();
inline constexpr std::array kDlssMfgMultipliers{"2x", "3x", "4x", "5x", "6x"};
struct DlssMfgChoice {
  uint32_t model = kDefaultDlssMfgModel;
  uint32_t multiplier = 3;
};
inline constexpr char kVfgMultiplierKey[] = "NRIndependentVFGMultiplier";
inline constexpr char kVfgDynamicKey[] = "NRIndependentVFGDynamic";
inline constexpr char kVfgDynamicMaximumKey[] = "NRIndependentVFGDynamicMaxMultiplier";
inline constexpr char kXeFGDynamicKey[] = "NRIndependentXeFGDynamic";
inline constexpr char kXeFGDynamicMaximumKey[] = "NRIndependentXeFGDynamicMaxMultiplier";
inline constexpr char kXeFGTensorCoreKey[] = "NRIndependentXeFGTensorCore";
inline constexpr char kXeFGStreamlineKey[] = "NRIndependentXeFGStreamline";
inline constexpr char kDynamicTargetFpsKey[] = "NRIndependentFGDynamicTargetFps";
inline constexpr char kVfgTargetLimitKey[] = "NRIndependentVFGDynamicTargetLimit";
inline constexpr char kXeFGTargetLimitKey[] = "NRIndependentXeFGDynamicTargetLimit";
inline constexpr uint32_t kDefaultDynamicMaximum = 4;
inline constexpr char kVfgModelKey[] = "NRIndependentVFGModel";
inline constexpr char kVfgPreferDriverKey[] = "NRIndependentVFGPreferDriverPacing";
inline constexpr char kOutputFpsKey[] = "NRIndependentFGOutputFps";
// Saved 1 can predate support for native-only guides and stays dormant
// without estimation. Only an explicit native-only request opts in.
inline constexpr uint32_t kNativeFgRequest = 2;
inline constexpr uint32_t kMaxOutputFps = 1'000'000;
inline constexpr uint32_t kMinVfgMultiplier = temporal_backend::vfg::MIN_MULTIPLIER;
inline constexpr uint32_t kMaxVfgMultiplier = temporal_backend::vfg::MAX_MULTIPLIER;
inline constexpr uint32_t kDefaultVfgMultiplier = temporal_backend::vfg::DEFAULT_MULTIPLIER;
inline constexpr uint32_t kDefaultVfgModel = 1;
inline constexpr std::array kVfgModelNames{"Low", "Medium", "High"};

constexpr bool OwnsSetting(std::string_view key) {
  return key == "NRIndependentFG" || key == "NRIndependentFGBackend" || key == fg::input::kKey || key == "NRPresentFrames"
      || key == "NRPresentFgSource" || key == "NRPresentBlockHudless" || key == kVfgMultiplierKey || key == kVfgModelKey
      || key == kVfgPreferDriverKey || key == kVfgDynamicKey || key == kVfgDynamicMaximumKey || key == kDynamicTargetFpsKey
      || key == kDlssMfgModelKey || key == kDlssMfgMultiplierKey
      || key == kVfgTargetLimitKey || key == kXeFGTargetLimitKey
      || key == "NRIndependentXeFGFrames" || key == kXeFGDynamicKey || key == kXeFGDynamicMaximumKey
      || key == kXeFGTensorCoreKey || key == kXeFGStreamlineKey
      || key == "NRIndependentXeFGPresentPacing"
      || key == "NRIndependentXeFGHighMultiplierPacing"
      || key == "NRIndependentXeFGDx11CopyOrder"
      || key == "NRIndependentXeFGDisplayQueuePriority" || key == "NRIndependentXeLLOutputFps" || key == kOutputFpsKey
      || key == "NRIndependentFfxSafetyMarginMs" || key == "NRIndependentFfxVariance" || key == "NRIndependentFfxHybridSleep"
      || key == "NRIndependentFfxHybridSpin" || key == "NRIndependentFfxFenceEvent";
}

enum class Engine : uint8_t { AMD_FSR = 0, INTEL_XEFG = 1, NVIDIA_VFG = 2, NVIDIA_DLSS_MFG = 3 };
inline constexpr uint32_t kMaxSelectableXeFGInterpolations = temporal_backend::standalone_xefg::MAX_OUTPUT_INTERPOLATIONS;

constexpr bool IsSelectableXeFGInterpolationCount(double count) noexcept {
  return count >= 1 && count <= kMaxSelectableXeFGInterpolations
      && static_cast<uint32_t>(count) == count;
}

constexpr uint32_t NormalizeSavedXeFGInterpolationCount(uint32_t count) noexcept {
  return (IsSelectableXeFGInterpolationCount(count) ? count : 1u);
}

enum class Owner : uint8_t { UNKNOWN, NONE, NEXUS_UNKNOWN, NEXUS_FSR, NEXUS_XEFG, OPTI_XEFG, GAME, EXTERNAL_XEFG, NEXUS_VFG, NEXUS_DLSS_MFG };
constexpr bool IsExternalOwner(Owner owner) {
  return owner == Owner::OPTI_XEFG || owner == Owner::GAME || owner == Owner::EXTERNAL_XEFG;
}

enum class Availability : uint8_t { UNKNOWN, NOT_ATTACHED, ATTACHED, MISSING_COMPONENTS, UNSUPPORTED, FAILED };
enum class VfgFailure : uint8_t { MISSING_RUNTIME, UNSUPPORTED_DEVICE, UNSUPPORTED_COLOR, MODEL_LOAD_FAILED, EVALUATION_FAILED };
enum class Progress : uint8_t {
  UNKNOWN, OFF, STOPPING, RESTART, PREPARING, FIRST_READ, SCHEDULED, SUBMITTED, DISPLAYED, UNAVAILABLE, EXTERNAL_INPUT, BASE_ONLY,
};
enum class RateBasis : uint8_t { NONE, APPLICATION, SUBMITTED, SDK_ESTIMATE, DISPLAYED, PHYSICALLY_ACCEPTED };

struct SettingState {
  uint32_t requested = 0;
  std::optional<uint32_t> confirmed;
  std::optional<uint32_t> adopted;
  bool creation_locked = false;
  bool save_failed = false;
  bool awaiting_disk = false;

  void Confirm(bool read_succeeded, uint32_t actual) {
    const bool matches = read_succeeded && actual == requested;
    if (matches) {
      confirmed = actual;
      awaiting_disk = false;
    }
    save_failed = !matches;
  }

  bool NeedsRestart() const {
    return creation_locked && adopted && requested != *adopted;
  }

  bool SaveConfirmed() const {
    return confirmed && requested == *confirmed && !save_failed;
  }
};

struct Settings {
  SettingState enabled;
  SettingState engine;
  SettingState xefg_single_color;
  SettingState hook_policy;
  SettingState vfg_multiplier;
  SettingState vfg_model;
  SettingState input;
  SettingState dlss_model;
  SettingState dlss_multiplier;
};

struct VfgOutputLimitObservation {
  uint32_t target_fps = 0;
  temporal_backend::PacingOwner owner = temporal_backend::PacingOwner::UNCONFIRMED;
  uint64_t software_waits = 0;
  float accepted_fps = 0.f;
  uintptr_t frontend = 0;
  uint64_t buffer_generation = 0, vfg_generation = 0;
  int64_t observed_ns = 0;
};

struct Runtime {
  bool current_output = false;
  Owner owner = Owner::UNKNOWN;
  Availability availability = Availability::UNKNOWN;
  std::optional<Engine> installed_engine;
  std::optional<fg::input::Source> consumed_input;
  std::optional<bool> enabled;
  bool external_input_registered = false;
  bool external_input_submitted = false;
  bool attach_requires_restart = false;
  bool draining = false;
  bool first_color_read_submitted = false;
  bool generation_scheduled = false;
  bool generated_submitted = false;
  bool generated_displayed = false;
  std::optional<DlssMfgChoice> dlss;
  std::optional<uint32_t> dlss_game_multiplier_accepted;
  uint32_t dlss_game_multiplier_refused = 0;
  bool dlss_game_streamline = false;
  bool dlss_game_multiplier_live = false;
  std::optional<uint32_t> vfg_loaded_model;
  std::optional<uint32_t> vfg_applied_multiplier;
  std::optional<temporal_backend::VfgDynamicStatusDxgi> vfg_dynamic;
  std::optional<VfgFailure> vfg_failure;
  std::optional<VfgOutputLimitObservation> vfg_output_limit;

  bool UsesVfgStreamline() const {
    return owner == Owner::NEXUS_DLSS_MFG && !dlss_game_streamline && dlss && dlss->model == kDlssMfgVfgModel;
  }

  bool ObserveVfg(const temporal_backend::VfgStatusDxgi& status, bool owns_output,
                  const temporal_backend::VfgPacingDxgi* streamline) {
    using temporal_backend::VfgAvailability;
    vfg_failure.reset();
    switch (status.availability) {
      case VfgAvailability::MISSING_RUNTIME: vfg_failure = VfgFailure::MISSING_RUNTIME; break;
      case VfgAvailability::UNSUPPORTED_DEVICE: vfg_failure = VfgFailure::UNSUPPORTED_DEVICE; break;
      case VfgAvailability::UNSUPPORTED_COLOR: vfg_failure = VfgFailure::UNSUPPORTED_COLOR; break;
      case VfgAvailability::MODEL_LOAD_FAILED: vfg_failure = VfgFailure::MODEL_LOAD_FAILED; break;
      case VfgAvailability::EVALUATION_FAILED: vfg_failure = VfgFailure::EVALUATION_FAILED; break;
      default: break;
    }
    const bool ready = owns_output && status.availability == VfgAvailability::READY;
    vfg_loaded_model = (ready ? std::optional(status.model) : std::nullopt);
    // Generated counts survive a later base-only flip. Check the writer's
    // current group and generation before attributing the multiplier to SL.
    generated_submitted = ready && status.generated_presents != 0 && status.multiplier > 1
        && (!streamline || (streamline->generation == status.generation
            && streamline->owner == temporal_backend::PacingOwner::STREAMLINE));
    vfg_applied_multiplier = (generated_submitted ? std::optional(status.multiplier) : std::nullopt);
    return ready;
  }
};

struct Rate {
  RateBasis basis = RateBasis::NONE;
  double fps = 0.;

  bool Available() const { return basis != RateBasis::NONE && std::isfinite(fps) && fps > 0.; }
};

struct Projection {
  Progress progress = Progress::UNKNOWN;
  bool enable_restart = false;
  bool engine_restart = false;
  bool single_color_restart = false;
  bool hook_restart = false;

  bool NeedsRestart() const { return enable_restart || engine_restart || single_color_restart || hook_restart; }
};

inline Projection Project(const Settings& settings, const Runtime& runtime, bool enable_available = true) {
  Projection result;
  if (!runtime.current_output) return result;

  const bool nexus = runtime.owner == Owner::NEXUS_UNKNOWN || runtime.owner == Owner::NEXUS_FSR
      || runtime.owner == Owner::NEXUS_XEFG || runtime.owner == Owner::NEXUS_VFG || runtime.owner == Owner::NEXUS_DLSS_MFG;
  const bool external = IsExternalOwner(runtime.owner);
  const bool unavailable = (!external && runtime.vfg_failure.has_value()) || runtime.availability == Availability::MISSING_COMPONENTS
      || runtime.availability == Availability::UNSUPPORTED || runtime.availability == Availability::FAILED;
  const bool enabled = settings.enabled.requested != 0 && enable_available;
  result.enable_restart = enable_available && !unavailable && !external && !(nexus && runtime.availability == Availability::ATTACHED)
      && settings.enabled.NeedsRestart();
  result.engine_restart = nexus && settings.engine.creation_locked && runtime.installed_engine
      && settings.engine.requested != static_cast<uint32_t>(*runtime.installed_engine);
  result.single_color_restart = settings.xefg_single_color.NeedsRestart();
  result.hook_restart = settings.hook_policy.NeedsRestart();

  if (!enabled) {
    result.progress = (runtime.draining || runtime.enabled.value_or(false) ? Progress::STOPPING : Progress::OFF);
  } else if (unavailable) {
    result.progress = Progress::UNAVAILABLE;
  } else if (external && runtime.external_input_submitted) {
    result.progress = Progress::EXTERNAL_INPUT;
  } else if (runtime.owner == Owner::NEXUS_VFG && runtime.vfg_dynamic
             && runtime.vfg_dynamic->delivery != temporal_backend::VfgDynamicDeliveryState::CONFIRMED) {
    using State = temporal_backend::VfgDynamicDeliveryState;
    const auto delivery = runtime.vfg_dynamic->delivery;
    result.progress = (delivery == State::UNAVAILABLE ? Progress::UNAVAILABLE
                       : delivery == State::BASE_ONLY ? Progress::BASE_ONLY : Progress::PREPARING);
  } else if (runtime.generated_displayed) {
    result.progress = Progress::DISPLAYED;
  } else if (runtime.generated_submitted) {
    result.progress = Progress::SUBMITTED;
  } else if (runtime.generation_scheduled) {
    result.progress = Progress::SCHEDULED;
  } else if (runtime.first_color_read_submitted) {
    result.progress = Progress::FIRST_READ;
  } else if (result.enable_restart) {
    result.progress = Progress::RESTART;
  } else if ((nexus && runtime.availability == Availability::ATTACHED)
      || (external && runtime.external_input_registered)) {
    result.progress = Progress::PREPARING;
  }
  return result;
}

constexpr const char* InputLabel(fg::input::Source source) {
  using fg::input::Source;
  switch (source) {
    case Source::NEXUS: return "Nexus FG";
    case Source::DLSS_G: return "DLSS-G";
    case Source::FSR_FG: return "FSR FG";
    case Source::FSR_30_FG: return "FSR 3.0 FG";
    case Source::XESS_FG: return "XeSS-FG";
  }
  return "Unconfirmed";
}

constexpr bool SupportsInputRoute(fg::input::Source source, bool dx12, Engine engine,
                                  uint32_t dlss_model = kDefaultDlssMfgModel) {
  return source == fg::input::Source::NEXUS
      || (dx12 && (engine == Engine::INTEL_XEFG || (engine == Engine::NVIDIA_DLSS_MFG && dlss_model != kDlssMfgVfgModel))
          && static_cast<uint32_t>(source) <= fg::input::kLastSource);
}

constexpr bool SupportsInput(fg::input::Source source, bool dx12, Engine engine, uint32_t available,
                             uint32_t dlss_model = kDefaultDlssMfgModel) {
  return source == fg::input::Source::NEXUS
      || (SupportsInputRoute(source, dx12, engine, dlss_model) && (available & (1u << static_cast<uint32_t>(source))) != 0);
}

constexpr const char* EngineLabel(Engine engine) {
  switch (engine) {
    case Engine::AMD_FSR: return "AMD FSR";
    case Engine::INTEL_XEFG: return "Intel XeSS-FG";
    case Engine::NVIDIA_DLSS_MFG: return "NVIDIA DLSS MFG";
    case Engine::NVIDIA_VFG: return "NVIDIA VFG";
  }
  return "Unconfirmed";
}

constexpr const char* OwnerLabel(Owner owner) {
  switch (owner) {
    case Owner::NEXUS_UNKNOWN: return NR_NEXUS_NAME " independent FG";
    case Owner::NEXUS_FSR: return NR_NEXUS_NAME " · AMD FSR";
    case Owner::NEXUS_XEFG: return NR_NEXUS_NAME " · Intel XeSS-FG";
    case Owner::NEXUS_DLSS_MFG: return NR_NEXUS_NAME " · NVIDIA DLSS MFG";
    case Owner::NEXUS_VFG: return NR_NEXUS_NAME " · NVIDIA VFG";
    case Owner::OPTI_XEFG: return "OptiScaler · XeFG";
    case Owner::GAME: return "Game frame generation";
    case Owner::EXTERNAL_XEFG: return "External XeSS-FG";
    case Owner::NONE: return "No frame generation owner";
    default: return "Current owner unconfirmed";
  }
}

constexpr const char* ProgressLabel(Progress progress) {
  switch (progress) {
    case Progress::OFF: return "Off";
    case Progress::STOPPING: return "Stopping frame generation";
    case Progress::RESTART: return "Restart the game to attach frame generation";
    case Progress::PREPARING: return "This window is attached; preparing frame generation";
    case Progress::BASE_ONLY: return "Base frames only";
    case Progress::FIRST_READ: return "Frame input read submitted; output unconfirmed";
    case Progress::EXTERNAL_INPUT: return "External frame input submitted; consumption and display unconfirmed";
    case Progress::SCHEDULED: return "Generated frame scheduled";
    case Progress::SUBMITTED: return "Generated frame submitted; display unmeasured";
    case Progress::DISPLAYED: return "Generated frames displayed";
    case Progress::UNAVAILABLE: return "Frame generation unavailable";
    default: return "FG activity unconfirmed";
  }
}

constexpr const char* RateLabel(RateBasis basis) {
  switch (basis) {
    case RateBasis::APPLICATION: return "Game FPS (base frames)";
    case RateBasis::SUBMITTED: return "Submitted FPS";
    case RateBasis::SDK_ESTIMATE: return "Estimated output FPS";
    case RateBasis::DISPLAYED: return "Displayed output FPS";
    case RateBasis::PHYSICALLY_ACCEPTED: return "Physically accepted FPS";
    default: return "Output FPS unmeasured";
  }
}

constexpr const char* RecoveryLabel(Availability availability) {
  switch (availability) {
    case Availability::MISSING_COMPONENTS: return "Install the complete " NR_NEXUS_NAME " package and restart the game.";
    case Availability::UNSUPPORTED: return "This device or format does not support the selected FG engine.";
    case Availability::FAILED: return "Frame generation could not attach to this window. See diagnostics.";
    case Availability::NOT_ATTACHED: return "This window requires frame generation to be attached when it is created.";
    default: return "";
  }
}

constexpr const char* VfgFailureLabel(VfgFailure failure) {
  switch (failure) {
    case VfgFailure::MISSING_RUNTIME: return "Extract the full package with NVIDIA VFG and restart the game.";
    case VfgFailure::UNSUPPORTED_DEVICE: return "This device does not support NVIDIA VFG.";
    case VfgFailure::UNSUPPORTED_COLOR: return "NVIDIA VFG cannot use this color format.";
    case VfgFailure::MODEL_LOAD_FAILED: return "NVIDIA VFG could not load the selected model.";
    case VfgFailure::EVALUATION_FAILED: return "NVIDIA VFG could not generate frames. Base frames are displayed.";
  }
  return "";
}

}  // namespace renodx::addons::dlss5::ui::independent_fg_panel
