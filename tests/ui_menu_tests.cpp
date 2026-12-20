/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#define DEBUG_LEVEL_0

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// The fixture links the pinned ImGui implementation directly. Suppress only
// ReShade's forwarding wrappers while retaining its real header-only host boundary.
#include <deps/imgui/imgui.h>
#include <deps/imgui/imgui_internal.h>
struct TextItem {
  std::string text;
  ImRect rect;
  ImGuiWindow* window;
};
std::vector<TextItem> rendered_text;
std::vector<std::string> tooltip_text;
// Test-local Windows message probe: Unicode hooks see WM_CHAR before an ANSI
// retrieval converts it. No hook is installed in the add-on or other threads.
HWND message_probe_window = nullptr;
std::wstring message_probe_unicode;
LRESULT CALLBACK ObserveUnicodeMessage(int code, WPARAM removed, LPARAM value) {
  if (code >= 0 && removed == PM_REMOVE) {
    const auto* message = reinterpret_cast<const MSG*>(value);
    if (message->hwnd == message_probe_window && message->message == WM_CHAR) {
      message_probe_unicode += static_cast<wchar_t>(message->wParam);
    }
  }
  return CallNextHookEx(nullptr, code, removed, value);
}
LRESULT CALLBACK MessageProbeProcedure(HWND window, UINT message, WPARAM value, LPARAM data) {
  if (message == WM_CHAR) return 0;
  return DefWindowProcA(window, message, value, data);
}
// Substitute only the OS clipboard, retaining the production CF_UNICODETEXT
// allocation/conversion paths. Tests never read or replace the user's clipboard.
namespace clipboard_fixture {
HGLOBAL contents = nullptr;
BOOL WINAPI Open(HWND) { return TRUE; }
BOOL WINAPI Close() { return TRUE; }
HANDLE WINAPI Get(UINT format) { return format == CF_UNICODETEXT ? contents : nullptr; }
BOOL WINAPI Empty() {
  if (contents != nullptr) GlobalFree(contents);
  contents = nullptr;
  return TRUE;
}
HANDLE WINAPI Set(UINT format, HANDLE memory) {
  if (format != CF_UNICODETEXT) return nullptr;
  contents = memory;
  return memory;
}
}  // namespace clipboard_fixture
namespace ImGui {
inline void ObservedTextV(const char* fmt, va_list args) {
  va_list copy;
  va_copy(copy, args);
  char text[4096];
  std::vsnprintf(text, sizeof(text), fmt, copy);
  va_end(copy);
  TextV(fmt, args);
  if ((GetCurrentWindow()->Flags & ImGuiWindowFlags_Tooltip) != 0) tooltip_text.emplace_back(text);
}
inline void ObservedTextUnformatted(const char* begin, const char* end = nullptr) {
  TextUnformatted(begin, end);
  rendered_text.push_back({.text = (end == nullptr ? std::string(begin) : std::string(begin, end)),
                           .rect = ImRect(GetItemRectMin(), GetItemRectMax()),
                           .window = GetCurrentWindow()});
}
inline void ObservedText(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  va_list copy;
  va_copy(copy, args);
  char text[4096];
  std::vsnprintf(text, sizeof(text), fmt, copy);
  va_end(copy);
  TextV(fmt, args);
  va_end(args);
  rendered_text.push_back({.text = text, .rect = ImRect(GetItemRectMin(), GetItemRectMax()), .window = GetCurrentWindow()});
}
inline void ObservedTextDisabled(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  va_list copy;
  va_copy(copy, args);
  char text[4096];
  std::vsnprintf(text, sizeof(text), fmt, copy);
  va_end(copy);
  TextDisabledV(fmt, args);
  va_end(args);
  rendered_text.push_back({.text = text, .rect = ImRect(GetItemRectMin(), GetItemRectMax()), .window = GetCurrentWindow()});
}
inline void ObservedTextColored(const ImVec4& color, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  va_list copy;
  va_copy(copy, args);
  char text[4096];
  std::vsnprintf(text, sizeof(text), fmt, copy);
  va_end(copy);
  TextColoredV(color, fmt, args);
  va_end(args);
  rendered_text.push_back({.text = text, .rect = ImRect(GetItemRectMin(), GetItemRectMax()), .window = GetCurrentWindow()});
}
inline void ObservedTextWrapped(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  va_list copy;
  va_copy(copy, args);
  char text[4096];
  std::vsnprintf(text, sizeof(text), fmt, copy);
  va_end(copy);
  TextWrappedV(fmt, args);
  va_end(args);
  rendered_text.push_back({.text = text, .rect = ImRect(GetItemRectMin(), GetItemRectMax()), .window = GetCurrentWindow()});
}
}  // namespace ImGui
namespace native_window_fixture {
#if defined(NR_NEXUS_DEV_CONTROL)
inline DWORD foreground_process = GetCurrentProcessId();
inline DWORD WINAPI WindowThreadProcessId(HWND, LPDWORD process) {
  if (process != nullptr) {
    *process = foreground_process;
  }
  return GetCurrentThreadId();
}
#endif
inline BOOL WINAPI Show(HWND window, int command) {
  return ShowWindow(window, GetDlgItem(window, 1001) != nullptr ? SW_HIDE : command);
}
inline BOOL WINAPI Foreground(HWND window) {
  if (GetDlgItem(window, 1001) != nullptr) return TRUE;
  return SetForegroundWindow(window);
}
}  // namespace native_window_fixture
#define TextUnformatted ObservedTextUnformatted
#define Text            ObservedText
#define TextDisabled    ObservedTextDisabled
#define TextColored     ObservedTextColored
#define TextWrapped     ObservedTextWrapped
#define TextV           ObservedTextV
#define OpenClipboard clipboard_fixture::Open
#define CloseClipboard clipboard_fixture::Close
#define GetClipboardData clipboard_fixture::Get
#define EmptyClipboard clipboard_fixture::Empty
#define SetClipboardData clipboard_fixture::Set
#define ShowWindow native_window_fixture::Show
#define SetForegroundWindow native_window_fixture::Foreground
#if defined(NR_NEXUS_DEV_CONTROL)
#define GetWindowThreadProcessId native_window_fixture::WindowThreadProcessId
#endif
#undef IMGUI_VERSION_NUM
#include "ui/runtime_monitor.hpp"
#include "dlssnr.hpp"
#include "bridge_params.hpp"
#undef GetWindowThreadProcessId
#undef ShowWindow
#undef SetForegroundWindow
#undef OpenClipboard
#undef CloseClipboard
#undef GetClipboardData
#undef EmptyClipboard
#undef SetClipboardData
#undef TextUnformatted
#undef Text
#undef TextDisabled
#undef TextColored
#undef TextWrapped
#undef TextV
#define IMGUI_VERSION_NUM 19250
#include <deps/imgui/imgui_internal.h>

namespace runtime = renodx::addons::dlss5::internal;
namespace ui = renodx::addons::dlss5::ui;
namespace update = renodx::addons::dlss5::update;
using Json = nlohmann::json;
#include "monitor_performance_cases.hpp"
#define NR_NEXUS_TEST_OUTPUT_RUNTIME_ONLY
#include "adaptive_ui_cases.hpp"
#undef NR_NEXUS_TEST_OUTPUT_RUNTIME_ONLY
#include "monitor_session_cases.hpp"

static std::shared_ptr<update::Release> UpdateUiRelease() {
  return std::make_shared<update::Release>(update::Release{
      .version = "0.7.0",
      .tag = "v0.7.0",
      .published_at = "2026-11-26T10:42:50Z",
      .body = "<a id=\"zh\"></a>\r\n"
              "## 更新日志\r\n"
              "可在游戏中检查正式版。\r\n"
              "- 选择更新包的保存目录。\r\n"
              "\r\n"
              "<!-- Internal comment\r\n"
              "also hidden -->\r\n"
              "<a id=\"en\"></a>## Release notes\r\n"
              "The progress bar reaches 100% when the package is saved.\r\n"
              "1. Choose a folder.\r\n"
              "2. Download the official package.\r\n"
              "Keep a backup of the `renodx-dlss5.addon64` file. <!-- hidden inline -->\r\n",
      .html_url = "https://example.invalid/releases/v0.7.0",
      .asset = update::Asset{.name = "NR-Nexus-v0.7.0-0123abcd-windows-x64.zip",
                             .size = 5242880,
                             .url = "https://example.invalid/update.zip",
                             .id = 100},
  });
}

struct Item {
  ImGuiID id = 0;
  ImRect rect;
  std::string label;
  bool disabled = false;
  ImGuiWindow* window = nullptr;
  ImGuiItemStatusFlags status = 0;
};
std::map<ImGuiID, Item> items;
std::map<std::string, ImRect> snapshot_regions;

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* context, ImGuiID id, const ImRect& rect, const ImGuiLastItemData* last_item) {
  const auto flags = (last_item != nullptr ? last_item->ItemFlags : context->CurrentItemFlags);
  items[id] = {.id = id, .rect = rect, .disabled = (flags & ImGuiItemFlags_Disabled) != 0, .window = context->CurrentWindow};
  if (std::getenv("NR_NEXUS_UI_SNAPSHOTS") != nullptr || std::getenv("NR_NEXUS_DOC_CAPTURES") != nullptr) {
    const auto* window = context->CurrentWindow;
    for (int index = 1; window != nullptr && index < window->IDStack.Size; ++index) {
      for (const auto& [scope, name] : {std::pair{"result_settings", "result_controls"},
                                       {"##pass_chain", "chain"}, {"##pass_editor", "pass_editor"},
                                       {"##quality_columns", "model_controls"}, {"NRPreset", "model_primary"},
                                       {"NRIntensity", "model_primary"}, {"NRTransferStrength", "model_primary"},
                                       {"NRColorStrength", "model_primary"}}) {
        if (window->IDStack[index] != ImHashStr(scope, 0, window->IDStack[index - 1])) continue;
        auto [region, inserted] = snapshot_regions.try_emplace(name, rect);
        if (!inserted) region->second.Add(rect);
      }
    }
  }
  // BeginCombo does not emit ItemInfo in the pinned ImGui version.
  if (context->CurrentWindow != nullptr && !context->CurrentWindow->IDStack.empty()) {
    auto* window = context->CurrentWindow;
    for (const char* label : {"##model", "##theme", "##resolution", "##adaptive_levels", "##nr_pages"}) {
      if (id == window->GetID(label)) {
        items[id].label = label;
      }
    }
    const auto& scope = window->IDStack;
    if (scope.Size >= 2 && id == window->GetID("##value")) {
      for (const auto& keys : renodx::addons::dlss5::look::kAccumulationKeys) {
        if (scope.back() == ImHashStr(keys.mode, 0, scope[scope.Size - 2])) {
          items[id].label = "##look_accumulation_mode";
          break;
        }
      }
    }
  }
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags status) {
  items[id].label = label;
  items[id].status = status;
}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return "test item"; }

extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char*) {}
extern "C" __declspec(dllexport) bool ReShadeGetBasePath(char* path, size_t* size) {
  const std::string base = std::filesystem::current_path().string();
  if (path == nullptr) {
    *size = base.size() + 1;
  } else {
    const size_t length = (std::min)(*size - 1, base.size());
    std::memcpy(path, base.c_str(), length);
    path[length] = '\0';
    *size = length;
  }
  return true;
}
namespace configuration_fixture {
// Opt-in contract model for targeted tests; default cases keep their disk shim.
// Reference: https://github.com/crosire/reshade/blob/18deaa52de0c425a78b329e9cb3c497281cd00ec/source/addon.cpp
bool use_cache = false;
std::map<std::pair<std::string, std::string>, std::string> cache;
std::string dropped_key;
}  // namespace configuration_fixture
extern "C" __declspec(dllexport) bool ReShadeGetConfigValue(
    void*, reshade::api::effect_runtime*, const char* section, const char* key, char* value, size_t* size) {
  if (configuration_fixture::use_cache) {
    const auto found = configuration_fixture::cache.find({section, key});
    if (found == configuration_fixture::cache.end() || found->second.empty()) {
      *size = 0;
      return false;
    }
    if (value == nullptr) {
      *size = found->second.size() + 2;
    } else {
      const size_t copied = (std::min)(*size - 1, found->second.size() + 1);
      std::memcpy(value, found->second.c_str(), copied);
      value[copied] = '\0';
    }
    return true;
  }
  char buffer[32768]{};
  // The pinned ReShade stores an empty INI value as an empty vector and its
  // Add-on getter returns false. Initial-install classification reads the
  // section before any automatic writes, independently of this value query.
  const DWORD count = GetPrivateProfileStringA(section, key, "", buffer, sizeof(buffer), ".\\ReShade.ini");
  if (count == 0) {
    *size = 0;
    return false;
  }
  if (value == nullptr) {
    *size = count + 2;
  } else {
    const size_t copied = (std::min)(*size - 1, static_cast<size_t>(count) + 1);
    std::memcpy(value, buffer, copied);
    value[copied] = '\0';
    *size = copied;
  }
  return true;
}
unsigned configuration_writes = 0;
extern "C" __declspec(dllexport) void ReShadeSetConfigValue(
    void*, reshade::api::effect_runtime*, const char* section, const char* key, const char* value) {
  ++configuration_writes;
  if (configuration_fixture::use_cache) {
    if (configuration_fixture::dropped_key != key) {
      configuration_fixture::cache[{section, key}] = (value == nullptr ? "" : value);
    }
    return;
  }
  if (!WritePrivateProfileStringA(section, key, value, ".\\ReShade.ini")) {
    std::abort();
  }
}

void InitializeMenuConfiguration(bool adaptive_only, const auto& check) {
  // Exercise the production loader before it has a chance to migrate or
  // stamp defaults into a fresh section. All writes stay in the fixture's INI.
  const auto load_theme_case = [&](const char* content, ui::ThemeId expected) {
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ".\\ReShade.ini");
    if (content != nullptr) {
      std::ofstream("ReShade.ini", std::ios::trunc | std::ios::binary) << content;
    } else {
      std::filesystem::remove("ReShade.ini");
    }
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ".\\ReShade.ini");
    runtime::ui_theme_choice = ui::ThemeId::MIDNIGHT_OLED;
    runtime::LoadConfiguration();
    if (runtime::ui_theme_choice.load() != expected) {
      std::printf("theme load case: expected=%s actual=%s ini=%s\n", ui::GetTheme(expected).slug,
                  ui::GetTheme(runtime::ui_theme_choice.load()).slug, (content != nullptr ? content : "<missing file>"));
    }
    check(runtime::ui_theme_choice.load() == expected, "production loader selected the wrong theme for this INI");
  };
  // The independent adaptive process needs the same clean INI, but the
  // main menu process already exercises the migration and persistence cases.
  if (!adaptive_only) {
    load_theme_case(nullptr, ui::ThemeId::CYBER_NEON);
    load_theme_case("", ui::ThemeId::CYBER_NEON);
    load_theme_case("[OTHER]\nValue=1\n", ui::ThemeId::CYBER_NEON);
    const std::string section = std::string("[") + runtime::kConfigSection + "]\n";
    load_theme_case((section + "UiTheme=cyber_neon\nNREditReuse=1\n").c_str(), ui::ThemeId::CYBER_NEON);
    check(runtime::edit_reuse_enabled.load(), "explicit x2 edit reuse survives production INI loading");
    load_theme_case((section + "UiTheme=cyber_neon\nNREditReuse=0\n").c_str(), ui::ThemeId::CYBER_NEON);
    check(!runtime::edit_reuse_enabled.load(), "explicit x2 Off survives production INI loading");
    runtime::edit_reuse_enabled = true;
    load_theme_case((section + "UiTheme=cyber_neon\n").c_str(), ui::ThemeId::CYBER_NEON);
    check(!runtime::edit_reuse_enabled.load(), "an older INI without x2 starts with reuse disabled");
    {
      namespace sr = renodx::addons::dlss5::sr;
      namespace presets = renodx::addons::dlss5::presets;
      namespace adapter = runtime::preset_ui;
      check(sr::ReadSettings() == sr::Settings{}, "missing SR keys keep the game in control");
      const auto video_defaults = [] {
        return !sr::video::Requested() && sr::video::quality == 2u && sr::video::strength == 50u
            && sr::video::passes_before == 0u && sr::video::vulkan_input_percent == 100u;
      };
      check(video_defaults(), "older configurations leave VSR off at the default quality and strength");
      const auto& preset = runtime::kSetDlssSrPreset;
      const auto& quality = runtime::kSetDlssSrQuality;
      const auto& enabled = runtime::kSetUnifiedDlssSr;
      const auto previous = runtime::profile_ui::Snapshot();
      enabled.Commit(1.f);
      preset.Commit(11.f);
      quality.Commit(3.f);
      runtime::LoadConfiguration();
      const auto active = sr::ReadSettings();
      check(active == sr::Settings{.enabled = true, .preset = 11} && quality.Get() == 3.f
                && !sr::unified_ratio && !sr::ResolveRatio(sr::GameMode::QUALITY).basis_points
                && previous == runtime::profile_ui::Snapshot(),
            "an earlier SR mode picks the editor without enabling a render override");
      const auto& balanced = runtime::kSetDlssSrRatios[static_cast<size_t>(sr::GameMode::BALANCED)];
      const auto* balanced_rule = presets::FindRule(balanced.key);
      check(adapter::PreviewValue(balanced_rule, 6667u) == "66.67%"
                && adapter::PreviewValue(balanced_rule, 0u) == ui::Tr("Game default")
                && adapter::PreviewValue(balanced_rule, 3332u) == "3332"
                && adapter::PreviewValue(presets::FindRule(quality.key), 2u) == ui::Tr("Balanced")
                && adapter::PreviewValue(presets::FindRule(quality.key), 8u) == "8",
            "preset previews show game modes and percentages without hiding invalid imports");
      balanced.Commit(6667.f);
      runtime::kSetDlssSrGlobalRatio.Commit(5000.f);
      runtime::LoadConfiguration();
      check(sr::ResolveRatio(sr::GameMode::BALANCED).basis_points == 6667
                && !sr::ResolveRatio(sr::GameMode::QUALITY).basis_points && sr::ReadSettings() == active,
            "the inactive global ratio cannot change the game mode currently open for editing");
      runtime::kSetDlssSrUnifiedRatio.Commit(1.f);
      runtime::LoadConfiguration();
      check(sr::ResolveRatio(sr::GameMode::BALANCED).basis_points == 5000
                && sr::ResolveRatio(sr::GameMode::QUALITY).basis_points == 5000
                && balanced.Get() == 6667.f && sr::ReadSettings() == active,
            "explicit unified ratio survives reload without overwriting saved individual ratios");
      runtime::kSetVideoSrVulkanInput.Commit(50.f);
      runtime::kSetVideoSrVulkanInput.Commit(24.f);
      check(sr::video::RequestedVulkanInputPercent() == 100u, "VSR off leaves Vulkan window sizes unchanged");
      runtime::kSetVideoSrMode.Commit(1.f);
      check(sr::video::RequestedVulkanInputPercent() == 50u, "only VSR fit can request a smaller Vulkan render surface");
      runtime::kSetVideoSrMode.Commit(2.f);
      runtime::kSetVideoSrQuality.Commit(4.f);
      runtime::kSetVideoSrStrength.Commit(65.f);
      runtime::kSetVideoSrPassesBefore.Commit(1.f);
      runtime::LoadConfiguration();
      check(sr::video::mode == 2u && sr::video::quality == 4u && sr::video::strength == 65u
                && sr::video::passes_before == 1u && sr::video::vulkan_input_percent == 50u
                && sr::video::RequestedVulkanInputPercent() == 100u && sr::ReadSettings() == active
                && previous == runtime::profile_ui::Snapshot(),
            "VSR choices survive reload independently of DLSS SR and profile slots");
      check(adapter::PreviewValue(presets::FindRule("NRVideoSRMode"), 2u) == ui::Tr("Deblur only")
                && adapter::PreviewValue(presets::FindRule("NRVideoSRMode"), 3u) == "3"
                && adapter::PreviewValue(presets::FindRule("NRVideoSRStrength"), 65u) == "65%"
                && adapter::PreviewValue(presets::FindRule("NRVideoSRVulkanInput"), 50u) == "50%",
            "VSR preset previews show the mode and percentage while keeping invalid values visible");
      const auto backup = adapter::Capture(presets::Scope::FULL, adapter::Json::object());
      const auto page = adapter::DefaultsDocument(0);
      const auto advanced = adapter::DefaultsDocument(2);
      for (const auto* field : runtime::kDlssSrSettings) {
        check(backup.settings.at(field->key) == adapter::ReadSetting(field->key)
                  && page.settings.contains(field->key) && !advanced.settings.contains(field->key)
                  && !runtime::profile_ui::Managed(field->key),
              "game-specific SR fields are backed up and reset by the Quality page");
      }
      const auto* rule = presets::FindRule(preset.key);
      check(rule != nullptr && adapter::ValidateValue(*rule, 0u) && adapter::ValidateValue(*rule, 13u)
                && !adapter::ValidateValue(*rule, 9u) && !adapter::ValidateValue(*rule, 11.5),
            "preset import skips unavailable DLSS model codes and fractional hints");
      preset.Commit(7.f);
      quality.Commit(8.f);
      balanced.Commit(25.f);
      check(sr::ReadSettings() == active && quality.Get() == 3.f && balanced.Get() == 6667.f,
            "invalid choices cannot replace valid DLSS settings");
      load_theme_case((section + "UiTheme=cyber_neon\nNRUnifiedDLSSSR=1x\nNRDLSSSRPreset=6\n"
                         "NRDLSSSRQuality=2.5\nNRDLSSSRUnifiedRatio=1x\nNRDLSSSRGlobalRatio=3332\n"
                         "NRVideoSRMode=1x\nNRVideoSRQuality=0\nNRVideoSRStrength=101\nNRVideoSRPassesBefore=5\n"
                         "NRVideoSRVulkanInput=101\n"
                         "NRDLSSSRRatioBalanced=6600.1\nNRIndependentFG=2.5\n").c_str(), ui::ThemeId::CYBER_NEON);
      check(sr::ReadSettings() == sr::Settings{} && runtime::kSetIndependentFg.Get() == 0.f
                && !sr::unified_ratio && !sr::global_ratio && !balanced.Get() && !quality.Get(),
            "malformed preferences cannot opt in to SR or native-only FG");
      std::puts("PASS unified DLSS SR settings and game-specific preset scope");
      check(video_defaults(), "malformed VSR keys never opt in and revert each invalid value to its default");
      std::puts("PASS NVIDIA VSR settings and game-specific preset scope");
    }
    // Off and On build the same production loader and request mapping. These
    // assertions cover what is forwarded, not whether a vendor adopted it.
    {
      namespace temporal = renodx::addons::dlss5::temporal_backend;
      const auto& engine = runtime::kSetIndependentDxgiBackend;
      const auto& vfg_multiplier = runtime::kSetIndependentVfgMultiplier;
      const auto& vfg_model = runtime::kSetIndependentVfgModel;
      const auto& motion = runtime::kSetMotionEstimator;
      const auto& amd_detail = runtime::kSetAmdAnalysisDetail;
      const auto& amd_size = runtime::kSetAmdAnalysisSize;
      const auto& nvof_preset = runtime::kSetNvofPreset;
      const auto check_defaults = [&] {
        const auto nvof = runtime::RequestedTemporalNvof();
        check(engine.Get() == 3.f && engine.fallback == 3.f
                  && runtime::independent_fg_startup_engine.load() == 3u && motion.Get() == 1.f && motion.fallback == 1.f,
              "missing backend preferences select DLSS MFG and NVIDIA Optical Flow for startup and reset");
        check(runtime::kSetDlssMfgModel.Get() == 1.f && runtime::kSetDlssMfgModel.fallback == 1.f
                  && runtime::dlss_mfg_startup.load().model == 1u
                  && runtime::kSetDlssMfgMultiplier.Get() == 3.f,
              "missing DLSS MFG settings select XeSS-FG at 3x");
        check(amd_detail.Get() == 1.f && amd_detail.fallback == 1.f && amd_size.Get() == 2.f && amd_size.fallback == 2.f
                  && nvof_preset.Get() == 0.f && nvof_preset.fallback == 0.f,
              "missing tuning selects AMD Fine and Original and NVOF Quality");
        check(nvof.shader.data != nullptr && nvof.quality == temporal::NvofQuality::QUALITY
                  && runtime::RequestedAmdAnalysisSettings() == temporal::AmdAnalysisSettings{},
              "the default NVOF request keeps the existing compatible AMD fallback");
        check(runtime::kSetIndependentFg.Get() == 0.f && runtime::kSetXeFGPresentPacing.Get() == 0.f
                  && runtime::kSetXeFGDx11CopyOrder.Get() == 0.f && runtime::kSetXeFGTensorCore.Get() == 0.f
                  && runtime::kSetXeFGStreamline.Get() == 0.f,
              "backend preferences leave independent frame generation, pacing and copy ordering Off by default");
        check(runtime::kSetXeFGInterpolations.Get() == 1.f && runtime::kSetXeFGInterpolations.fallback == 1.f
                  && runtime::RequestedStandaloneXeFGSettings().interpolations == 1u,
              "a missing XeFG multiplier preference starts at 2x for both the picker and the frontend");
        check(vfg_multiplier.Get() == 2.f && vfg_multiplier.fallback == 2.f
                  && vfg_model.Get() == 1.f && vfg_model.fallback == 1.f,
              "missing NVIDIA VFG preferences start at 2x and Medium");
        check(!runtime::TemporalGuideEstimationEnabled(), "a missing master setting starts estimation Off");
      };
      load_theme_case(nullptr, ui::ThemeId::CYBER_NEON);
      check_defaults();
      load_theme_case((section + "UiTheme=cyber_neon\n").c_str(), ui::ThemeId::CYBER_NEON);
      check_defaults();
      load_theme_case((section + "UiTheme=cyber_neon\nNRMotionEstimator=0\n").c_str(), ui::ThemeId::CYBER_NEON);
      const auto default_amd = runtime::RequestedAmdAnalysisSettings();
      check(runtime::RequestedTemporalNvof().shader.data == nullptr
                && default_amd.quality == temporal::AmdAnalysisQuality::FINE
                && default_amd.size == temporal::AmdAnalysisSize::ORIGINAL_SOURCE,
            "explicit AMD uses its Fine and Original defaults when only the estimator was saved");
      {
        namespace panel = ui::independent_fg_panel;
        check(panel::kDlssMfgModelDisplayOrder == std::array{1u, 0u, 2u}
                  && std::string_view(panel::kDlssMfgModels[0]) == "DLSS-G"
                  && std::string_view(panel::kDlssMfgModels[1]) == "XeSS-FG"
                  && std::string_view(panel::kDlssMfgModels[2]) == "NVIDIA VFG",
              "append VFG without changing the first model or the two stored model IDs");
        for (uint32_t saved_engine = 0; saved_engine <= 3; ++saved_engine) {
          const auto config = section + "UiTheme=cyber_neon\nNRIndependentFGBackend="
              + std::to_string(saved_engine) + "\nNRDLSSMFGModel=0\n";
          load_theme_case(config.c_str(), ui::ThemeId::CYBER_NEON);
          check(runtime::independent_fg_startup_engine.load() == saved_engine
                    && runtime::dlss_mfg_startup.load().model == 0u,
                "a saved engine ID and the explicitly saved NVIDIA model survive the new defaults");
        }
      }
      for (const uint32_t multiplier : {5u, 6u}) {
        const auto config = section + "UiTheme=cyber_neon\nNRIndependentFGBackend=3\nNRDLSSMFGModel=1\nNRDLSSMFGMultiplier="
            + std::to_string(multiplier) + "\n";
        load_theme_case(config.c_str(), ui::ThemeId::CYBER_NEON);
        const auto dlss = runtime::dlss_mfg_startup.load();
        check(engine.Get() == 3.f && dlss.model == 1 && dlss.multiplier == multiplier,
              "DLSS MFG preserves the saved XeSS-FG multiplier at startup");
      }
      std::puts("PASS DLSS MFG engine, model and multiplier load independently");
      {
        namespace panel = ui::independent_fg_panel;
        const auto config = section + "UiTheme=cyber_neon\nNRIndependentFG=1\nNRIndependentFGBackend=3\n"
            "NRDLSSMFGModel=2\nNRDLSSMFGMultiplier=5\nNRIndependentVFGMultiplier=7\nNRIndependentVFGModel=2\n"
            "NRIndependentVFGDynamic=1\nNRIndependentVFGPreferDriverPacing=1\n";
        load_theme_case(config.c_str(), ui::ThemeId::CYBER_NEON);
        const auto installed = runtime::dlss_mfg_startup.load();
        check(installed.model == panel::kDlssMfgVfgModel && installed.multiplier == 5u
                  && runtime::UsesVfgGenerator(runtime::kDlssMfgEngine) && runtime::RequestedIndependentFgEnabled()
                  && runtime::IndependentFgEnabledForEngine(runtime::kDlssMfgEngine)
                  && !runtime::TemporalGuideEstimationEnabled() && !runtime::EffectiveIndependentFgEnabled()
                  && runtime::vk::VulkanFgRequested() && !runtime::vk::VulkanFgGuidesRequested()
                  && !runtime::ExternalIndependentFgGuideFeedEnabled(),
              "DLSS MFG VFG takes Nexus color on Vulkan and DirectX with guide estimation off");
        runtime::kSetDlssMfgMultiplier.Commit(6.f);
        runtime::kSetDlssMfgModel.Commit(1.f);
        check(!runtime::RequestedIndependentFgEnabled() && runtime::IndependentFgEnabledForEngine(runtime::kDlssMfgEngine)
                  && runtime::vk::VulkanFgRequested() && !runtime::vk::VulkanFgGuidesRequested()
                  && runtime::kSetDlssMfgMultiplier.Get() == 6.f && vfg_multiplier.Get() == 7.f && vfg_model.Get() == 2.f
                  && runtime::kSetIndependentVfgDynamic.Get() == 1.f && runtime::kSetVfgPreferDriver.Get() == 1.f,
              "a pending model edit keeps the installed generator active and preserves standalone pacing choices");
        load_theme_case((config + "NRTemporalGuideEstimation=1\n").c_str(), ui::ThemeId::CYBER_NEON);
        check(runtime::TemporalGuideEstimationEnabled() && !runtime::ExternalIndependentFgGuideFeedEnabled()
                  && runtime::vk::VulkanFgRequested() && !runtime::vk::VulkanFgGuidesRequested(),
              "estimation for another feature does not make Vulkan VFG consume guides");
        load_theme_case((config + "NRFrameGenerationInput=1\n").c_str(), ui::ThemeId::CYBER_NEON);
        check(!runtime::vk::VulkanFgRequested(), "Vulkan MFG VFG cannot use game FG input");
        load_theme_case((section + "NRIndependentFG=1\nNRIndependentFGBackend=2\nNRTemporalGuideEstimation=1\n").c_str(),
                        ui::ThemeId::NEXUS_DARK);
        check(!runtime::vk::VulkanFgRequested(), "standalone VFG retains its DirectX route");
        load_theme_case(config.c_str(), ui::ThemeId::CYBER_NEON);
        panel::Runtime actual;
        temporal::VfgStatusDxgi status{.availability = temporal::VfgAvailability::READY, .model = 2, .multiplier = 5,
                                       .generation = 7, .generated_presents = 4};
        temporal::VfgPacingDxgi pacing{.generation = 7, .owner = temporal::PacingOwner::STREAMLINE};
        using Group = temporal::WindowResult;
        using Writer = runtime::vk::VulkanMfg;
        runtime::vk::PresentOutputReceipt writer{.mfg = true, .registered = true, .independent_attached = true,
            .generated_submitted = true, .mfg_live_rate = true, .mfg_submitted_rate = 5,
            .vfg_status = status, .vfg_pacing = pacing, .accepted_output_owner = true,
            .driver = temporal::vulkan::SdkPresentCounts{.base = 2, .generated = 4}};
        check(runtime::ObserveVulkanFg(writer, actual) == Group::READY
                  && actual.generated_submitted && actual.vfg_applied_multiplier == 5 && actual.vfg_loaded_model == 2,
              "VFG reports a delivered group from the current Streamline writer");
        writer.driver->native_result = Writer::PresentResult(DXGI_ERROR_DEVICE_RESET);
        check(writer.driver->native_result == VK_ERROR_DEVICE_LOST && runtime::ObserveVulkanFg(writer, actual) == Group::FAILED
                  && !actual.generated_submitted && !actual.vfg_applied_multiplier,
              "an asynchronous display failure supersedes previously delivered frames");
        writer.driver->native_result = Writer::PresentResult(S_OK);
        writer.vfg_pacing.owner = temporal::PacingOwner::UNCONFIRMED;
        check(runtime::ObserveVulkanFg(writer, actual) == Group::WARMING
                  && !actual.generated_submitted && !actual.vfg_applied_multiplier,
              "a base-only flip clears a previous interpolation receipt");
        ++writer.vfg_status.generation;
        writer.vfg_pacing.owner = temporal::PacingOwner::STREAMLINE;
        check(runtime::ObserveVulkanFg(writer, actual) == Group::WARMING && !actual.generated_submitted,
              "a stale pacing receipt cannot confirm a new VFG generation");
        ++writer.vfg_pacing.generation;
        check(runtime::ObserveVulkanFg(writer, actual) == Group::READY && actual.generated_submitted,
              "a new complete group restores Vulkan VFG status after a writer failure");
        std::puts("PASS Vulkan DLSS MFG VFG color-only routing and Streamline receipt selection");
        std::puts("PASS DLSS MFG VFG model preserves standalone settings");
      }
      const auto old_choices = section + "UiTheme=cyber_neon\nNRIndependentFGBackend=0\nNRMotionEstimator=0\n"
          "NRAmdAnalysisDetail=0\nNRAmdAnalysisSize=0\nNRNvofPreset=1\n";
      load_theme_case(old_choices.c_str(), ui::ThemeId::CYBER_NEON);
      const auto saved_amd = runtime::RequestedAmdAnalysisSettings();
      check(engine.Get() == 0.f && motion.Get() == 0.f && nvof_preset.Get() == 1.f
                && saved_amd.quality == temporal::AmdAnalysisQuality::STANDARD && saved_amd.size == temporal::AmdAnalysisSize::PRESET,
            "older explicit FSR, AMD Standard and Preset, and NVOF Balanced selections survive an upgrade");
      check(runtime::kSetFgInput.Get() == 0.f, "old profiles keep Nexus FG as input");
      load_theme_case((old_choices + "NRFrameGenerationInput=1\n").c_str(), ui::ThemeId::CYBER_NEON);
      check(runtime::kSetFgInput.Get() == 1.f && engine.Get() == 0.f && runtime::kSetIndependentFg.Get() == 0.f,
            "selecting a game's FG protocol does not change the engine or turn on generation");
      load_theme_case((old_choices + "NRFrameGenerationInput=2.5\n").c_str(), ui::ThemeId::CYBER_NEON);
      check(runtime::kSetFgInput.Get() == 0.f, "a partially parsed input never opts into FG conversion");
      std::puts("PASS production FG and motion defaults and saved preferences");
      {
        namespace presets = renodx::addons::dlss5::presets;
        constexpr uint32_t kVfgTestMaxMultiplier = 4;
        for (const auto* setting : {&engine, &vfg_multiplier, &vfg_model, &runtime::kSetFgInput,
                                    &runtime::kSetDlssMfgMultiplier, &runtime::kSetDlssMfgModel}) {
          const auto index = runtime::IndependentFgConfigurationIndex(setting->key);
          const auto* rule = presets::FindRule(setting->key);
          check(index && rule && rule->category == presets::FieldRule::COMPATIBILITY
                    && ui::independent_fg_panel::OwnsSetting(setting->key),
                "the engine and VFG preferences share save tracking and belong to the FG compatibility settings");
          const auto production_maximum = static_cast<uint32_t>(rule->maximum);
          const auto last_test_value = (setting == &vfg_multiplier ? kVfgTestMaxMultiplier : production_maximum);
          for (auto value = static_cast<uint32_t>(rule->minimum); value <= last_test_value; ++value) {
            const auto saved_value = std::to_string(value);
            setting->Commit(static_cast<float>(value));
            {
              std::shared_lock lock(runtime::independent_fg_saved.mutex);
              const auto* saved = runtime::IndependentFgConfigurationFields(&runtime::independent_fg_saved.values)[*index];
              check(saved->requested == value && saved->awaiting_disk && !saved->save_failed,
                    "a successful VFG cache write awaits independent disk confirmation");
            }
            runtime::LoadConfiguration();
            check(setting->Get() == static_cast<float>(value) && runtime::ReadPresentRestoreRaw(setting->key) == saved_value
                      && runtime::ParseIndependentFgConfigurationValue(*index, saved_value) == value
                      && runtime::preset_ui::ValidateValue(*rule, value),
                  "each engine, VFG multiplier or model choice persists and reloads through the production configuration");
          }
          const auto out_of_range = production_maximum + 1;
          setting->Commit(static_cast<float>(out_of_range));
          setting->Commit(rule->minimum + .5f);
          check(setting->Get() == static_cast<float>(last_test_value)
                    && runtime::ReadPresentRestoreRaw(setting->key) == std::to_string(last_test_value)
                    && !runtime::preset_ui::ValidateValue(*rule, out_of_range)
                    && !runtime::preset_ui::ValidateValue(*rule, rule->minimum + .5f),
                "direct setting writes and presets reject fractional and out-of-range choices");
        }
        const auto captured = runtime::preset_ui::Capture(presets::Scope::FULL, runtime::preset_ui::Json::object());
        check(captured.settings.value(runtime::kSetFgInput.key, 0u) == 4u
                  && captured.settings.value(engine.key, 0u) == 3u
                  && captured.settings.value(runtime::kSetDlssMfgModel.key, 0u) == 2u
                  && captured.settings.value(runtime::kSetDlssMfgMultiplier.key, 0u) == 6u
                  && captured.settings.value(vfg_multiplier.key, 0u) == kVfgTestMaxMultiplier
                  && captured.settings.value(vfg_model.key, 0u) == 2u && runtime::kSetXeFGInterpolations.Get() == 1.f,
              "the VFG model preserves the DLSS MFG 6x request without changing the other engines");
        load_theme_case((section + "UiTheme=cyber_neon\nNRIndependentFGBackend=2.5\n"
                          "NRIndependentVFGMultiplier=1\nNRIndependentVFGModel=3\nNRDLSSMFGModel=3\n").c_str(), ui::ThemeId::CYBER_NEON);
        check(engine.Get() == 3.f && vfg_multiplier.Get() == 2.f && vfg_model.Get() == 1.f
                  && runtime::dlss_mfg_startup.load().model == 1u && !runtime::UsesVfgGenerator(runtime::kDlssMfgEngine),
              "invalid saved engine, VFG multiplier and model values fall back to their defaults");
        const auto& driver = runtime::kSetVfgPreferDriver;
        const auto driver_index = runtime::IndependentTemporalParameterIndex(driver.key);
        const auto* driver_rule = presets::FindRule(driver.key);
        check(driver.Get() == 0.f && driver_index && driver_rule && ui::independent_fg_panel::OwnsSetting(driver.key)
                  && !runtime::ParseIndependentTemporalParameterValue(*driver_index, "2"),
              "VFG software pacing remains the default and the driver preference is a boolean");
        const auto xefg_pacing = runtime::kSetXeFGHighMultiplierPacing.Get();
        driver.Commit(1.f);
        runtime::LoadConfiguration();
        check(driver.Get() == 1.f && runtime::ReadPresentRestoreRaw(driver.key) == "1"
                  && runtime::preset_ui::Capture(presets::Scope::FULL, runtime::preset_ui::Json::object())
                          .settings.value(driver.key, false)
                  && runtime::kSetXeFGHighMultiplierPacing.Get() == xefg_pacing,
              "VFG pacing preference round-trips without changing the XeSS-FG setting");
        driver.Commit(0.f);
        runtime::LoadConfiguration();
        check(driver.Get() == 0.f, "disabling driver preference restores the saved Nexus choice");
        const auto& mode = runtime::kSetIndependentVfgDynamic;
        const auto& maximum = runtime::kSetIndependentVfgDynamicMaximum;
        const auto& goal = runtime::kSetIndependentFgDynamicTarget;
        const auto cap = runtime::SavedIndependentFgOutputFps();
        check(mode.Get() == 0.f && maximum.Get() == 4.f && goal.Get() == 0.f,
              "old INIs keep fixed VFG at its saved multiplier; the independent target defaults to Auto");
        vfg_multiplier.Commit(3.f);
        mode.Commit(1.f);
        maximum.Commit(5.f);
        goal.Commit(116.f);
        runtime::LoadConfiguration();
        const auto dynamic = runtime::preset_ui::Capture(presets::Scope::FULL, runtime::preset_ui::Json::object());
        check(mode.Get() == 1.f && maximum.Get() == 5.f && goal.Get() == 116.f
                  && dynamic.settings.at(mode.key) == 1u && dynamic.settings.at(maximum.key) == 5u
                  && dynamic.settings.at(goal.key) == 116u && vfg_multiplier.Get() == 3.f
                  && runtime::SavedIndependentFgOutputFps() == cap,
              "dynamic mode, maximum and soft target round-trip without overwriting the saved fixed choice or the hard cap");
        const presets::Document old{.scope = presets::Scope::FULL,
            .settings = {{vfg_multiplier.key, 7u}}};
        std::string reason;
        check(runtime::preset_ui::Apply(old, true, false, &reason) && mode.Get() == 0.f
                  && vfg_multiplier.Get() == 7.f && maximum.Get() == 5.f && goal.Get() == 116.f,
              "an older VFG preset explicitly selecting a fixed multiplier stays fixed");
        mode.Commit(1.f);
        const presets::Document current{.scope = presets::Scope::FULL,
            .settings = {{vfg_multiplier.key, 6u}, {mode.key, 1u}}};
        check(runtime::preset_ui::Apply(current, true, true, &reason) && vfg_multiplier.Get() == 6.f
                  && runtime::preset_ui::Undo(&reason) && vfg_multiplier.Get() == 7.f && mode.Get() == 1.f,
              "undo restores only the changed saved fixed value; it is not a legacy preset");
        const auto& xe_mode = runtime::kSetIndependentXeFGDynamic;
        const auto& xe_max = runtime::kSetIndependentXeFGDynamicMaximum;
        const auto& xe_fixed = runtime::kSetXeFGInterpolations;
        const auto xe_index = runtime::IndependentTemporalParameterIndex(xe_max.key);
        check(xe_mode.Get() == 0.f && xe_max.Get() == 4.f && xe_index
                  && ui::independent_fg_panel::OwnsSetting(xe_mode.key)
                  && !runtime::ParseIndependentTemporalParameterValue(*xe_index, "1")
                  && runtime::ParseIndependentTemporalParameterValue(*xe_index, "6") == 6.
                  && !runtime::ParseIndependentTemporalParameterValue(*xe_index, "7"),
              "old INIs keep fixed XeFG and the separate Auto maximum accepts 2x to 6x");
        xe_fixed.Commit(2.f);
        xe_mode.Commit(1.f);
        xe_max.Commit(6.f);
        runtime::LoadConfiguration();
        const auto xe_dynamic = runtime::preset_ui::Capture(presets::Scope::FULL, runtime::preset_ui::Json::object());
        check(xe_dynamic.settings.at(xe_mode.key) == 1u && xe_dynamic.settings.at(xe_max.key) == 6u
                  && runtime::ConfiguredXeFGDynamic().maximum == 6u
                  && xe_fixed.Get() == 2.f && mode.Get() == 1.f && maximum.Get() == 5.f && goal.Get() == 116.f
                  && runtime::SavedIndependentFgOutputFps() == cap,
              "XeFG changes its own Auto mode and maximum while preserving the saved fixed value, VFG, shared soft goal and cap");
        const presets::Document old_xe{.scope = presets::Scope::FULL, .settings = {{xe_fixed.key, 1u}}};
        check(runtime::preset_ui::Apply(old_xe, true, false, &reason) && xe_fixed.Get() == 1.f && xe_mode.Get() == 0.f
                  && mode.Get() == 1.f && xe_max.Get() == 6.f,
              "an old XeFG-only preset selects fixed XeFG without disabling VFG Auto");
        xe_mode.Commit(1.f);
        const presets::Document new_xe{.scope = presets::Scope::FULL, .settings = {{xe_fixed.key, 3u}, {xe_mode.key, 1u}}};
        check(runtime::preset_ui::Apply(new_xe, true, true, &reason)
                  && runtime::preset_ui::Undo(&reason) && xe_fixed.Get() == 1.f && xe_mode.Get() == 1.f,
              "undo does not migrate a current XeFG preset's unchanged Auto mode");
        namespace rate = renodx::addons::dlss5::output_framerate;
        constexpr uintptr_t chain = 0x38861, buffer = 0x38862;
        rate::RegisterPresentOutput(chain, 1, 0, std::array{buffer});
        const auto owner = rate::MatchPresentOutput(chain, buffer);
        constexpr int64_t clock = 3000000000ll;
        rate::PublishIndependentVariable(owner, clock, rate::Snapshot{.source = rate::Source::INDEPENDENT_PHYSICAL,
                                     .dynamic = true, .multiplier_variable = true, .rate_comparable = false});
        check(!rate::Read(owner, clock).available && rate::Read(owner, clock).multiplier_variable,
              "pending dynamic output never inherits a fixed multiplier");
        rate::PublishIndependentVariable(owner, clock, rate::Snapshot{.available = true,
            .source = rate::Source::INDEPENDENT_PHYSICAL, .configuration_generation = 7, .window_serial = 8,
            .window_begin_ns = clock - 2017241378ll, .window_end_ns = clock, .fps = 116.,
            .observed_multiplier = 1., .dynamic = true, .multiplier_variable = true, .split_available = true,
            .split_fps = {116., 116.}, .rate_multiplier = 1.});
        const auto actual = rate::Read(owner, clock);
        check(actual.available && actual.multiplier_variable && actual.observed_multiplier == 1.
                  && actual.configuration_generation == 7 && actual.window_serial == 8,
              "NR sees an actual 1x physical sample and opens a new variable output interval");
        const auto next = clock + 2017241378ll;
        check(!rate::Read(owner, next).available && rate::Read(owner, next).multiplier_variable,
              "an inactive physical owner expires without inventing a fixed result");
        rate::PublishIndependentVariable(owner, next, actual);
        const auto still_active = rate::Read(owner, next);
        check(still_active.available && still_active.comparison_valid_until_ns > next && still_active.split_available,
              "an active owner keeps a 2.017-second split sample until the next interval without resetting NR");
        rate::DestroyPresentOutput(chain);
        check(!rate::Read(owner, next).available, "the retired output cannot retain its dynamic measurement");
        std::puts("PASS production NVIDIA VFG configuration and preset ranges");
      }
      {
        namespace presets = renodx::addons::dlss5::presets;
        namespace preset_ui = runtime::preset_ui;
        const auto& limit = runtime::kSetIndependentFgOutputFps;
        const auto* const legacy_key = runtime::kSetXeLLOutputFps.key;
        const auto input = section + "UiTheme=cyber_neon\nNRIndependentXeLLOutputFps=120\n";
        load_theme_case(input.c_str(), ui::ThemeId::CYBER_NEON);
        limit.Persist();
        const auto captured = preset_ui::Capture(presets::Scope::FULL, preset_ui::Json::object());
        check(!runtime::ReadPresentRestoreRaw(limit.key) && !captured.settings.contains(limit.key)
                  && captured.settings.at(legacy_key) == 120u && runtime::ConfiguredXeLLOutputFps() == 120
                  && runtime::RequestedStandaloneXeFGSettings().xell_minimum_interval_us == 8333u
                  && runtime::ConfiguredIndependentFgOutputFps() == 0 && !runtime::profile_ui::Managed(limit.key),
              "legacy INI and full backup preserve the XeFG-only scope and the Local Profile allowlist");
        presets::Document preset{.metadata = preset_ui::Json::object(), .scope = presets::Scope::FULL,
                                 .settings = {{limit.key, 120u}}};
        const auto rows = preset_ui::Preview(preset, true);
        check(std::ranges::any_of(rows, [&](const auto& row) {
                return row.key == limit.key && row.apply && row.before.is_null() && row.after == 120u;
              }), "preview can adopt the existing legacy number into the unified scope");
        std::string error;
        check(preset_ui::Apply(preset, false, false, &error) && !runtime::SavedIndependentFgOutputFps(),
              "compatibility-disabled import preserves absence");
        check(preset_ui::Apply(preset, true, true, &error)
                  && runtime::ConfiguredIndependentFgOutputFps() == 120
                  && runtime::RequestedStandaloneXeFGSettings().output_fps == 120
                  && runtime::RequestedStandaloneXeFGSettings().xell_minimum_interval_us == 0,
              "saving the same number selects the shared output cap and clears the legacy XeLL interval");
        check(preset_ui::Undo(&error) && !runtime::ReadPresentRestoreRaw(limit.key)
                  && !runtime::SavedIndependentFgOutputFps()
                  && runtime::RequestedStandaloneXeFGSettings().xell_minimum_interval_us == 8333u,
              "preset undo restores the absent field and the prior XeFG scope");
        limit.Commit(0.f);
        runtime::LoadConfiguration();
        check(runtime::ReadPresentRestoreRaw(limit.key) == "0" && runtime::SavedIndependentFgOutputFps() == 0u
                  && runtime::RequestedStandaloneXeFGSettings().output_fps == 0
                  && runtime::RequestedStandaloneXeFGSettings().xell_minimum_interval_us == 0
                  && preset_ui::Capture(presets::Scope::FULL, preset_ui::Json::object()).settings.at(limit.key) == 0u,
              "explicit zero persists, suppresses the old XeLL value and exports as a value");
        preset.settings = {{legacy_key, 90u}};
        check(preset_ui::Apply(preset, true, false, &error) && runtime::SavedIndependentFgOutputFps() == 0u
                  && runtime::ReadPresentRestoreRaw(legacy_key) == "90"
                  && runtime::RequestedStandaloneXeFGSettings().xell_minimum_interval_us == 0,
              "legacy-only import updates the dormant XeLL value without displacing unified zero");
        preset.settings = {{limit.key, 2.5}};
        check(!preset_ui::Apply(preset, true, false, &error) && runtime::SavedIndependentFgOutputFps() == 0u,
              "unified output limits reject a fractional preset value");
        load_theme_case((input + "NRIndependentFGOutputFps=1000001\n").c_str(), ui::ThemeId::CYBER_NEON);
        check(!runtime::SavedIndependentFgOutputFps()
                  && runtime::RequestedStandaloneXeFGSettings().xell_minimum_interval_us == 8333u,
              "an invalid unified value preserves the valid legacy scope");
        std::puts("PASS independent FG output limit scope, presets and legacy values");
      }
      const std::string controls =
          "UiTheme=cyber_neon\nNRNativeDlaa=1\nNRIndependentFG=1\nNRMotionEstimator=0\n"
          "NRAmdAnalysisDetail=1\nNRAmdAnalysisSize=3\nNRAmdAnalysisWidth=1280\nNRAmdAnalysisPercent=70\nNRAmdFlowRefinement=1\n"
          "NRNvofPreset=2\nNRNvofOutputGrid=2\nNRNvofAnalysisWidth=1280\nNRNvofTemporalHints=0\n"
          "NRNvofAnalysisSize=4\nNRNvofSourcePercent=60\n"
          "NRIndependentFfxSafetyMarginMs=0.25\nNRIndependentFfxVariance=0.5\nNRIndependentFfxHybridSleep=1\n"
          "NRIndependentFfxHybridSpin=7\nNRIndependentFfxFenceEvent=1\n"
          "NRIndependentFGBackend=1\nNRIndependentXeFGFrames=3\nNRIndependentXeLLOutputFps=125\n";
      load_theme_case((section + controls).c_str(), ui::ThemeId::CYBER_NEON);
      check(runtime::kSetNativeDlaa.Get() == 1.f && runtime::kSetIndependentFg.Get() == 1.f
                && !runtime::EffectiveNativeDlaaEnabled() && !runtime::EffectiveIndependentFgEnabled(),
            "an older INI preserves DLAA and FG requests without enabling their runtime paths");
      const auto& master = runtime::kSetTemporalGuideEstimation;
      const auto* master_rule = renodx::addons::dlss5::presets::FindRule(master.key);
      check(master_rule != nullptr && !runtime::preset_ui::InScope(*master_rule, renodx::addons::dlss5::presets::Scope::FULL, 1),
            "the master remains local when applying even a full preset");
      master.Commit(1.f);
      runtime::LoadConfiguration();
      check(runtime::TemporalGuideEstimationEnabled() && runtime::EffectiveNativeDlaaEnabled()
                && runtime::EffectiveIndependentFgEnabled() && runtime::ReadPresentRestoreRaw(master.key) == "1",
            "explicit master On persists and restores the saved requests");
      master.Commit(0.f);
      runtime::LoadConfiguration();
      check(!runtime::TemporalGuideEstimationEnabled() && !runtime::EffectiveIndependentFgEnabled()
                && !runtime::EffectiveNativeDlaaEnabled() && runtime::ReadPresentRestoreRaw(master.key) == "0"
                && runtime::kSetNativeDlaa.Get() == 1.f && runtime::kSetIndependentFg.Get() == 1.f,
            "explicit master Off persists without overwriting either request");
      std::puts("PASS production guide estimation master configuration and effective requests");
      runtime::kSetIndependentFg.Commit(2.f);
      runtime::LoadConfiguration();
      check(!runtime::TemporalGuideEstimationEnabled() && runtime::RequestedIndependentFgEnabled()
                && !runtime::EffectiveNativeDlaaEnabled() && !runtime::ExternalIndependentFgGuideFeedEnabled()
                && runtime::ReadPresentRestoreRaw("NRIndependentFG") == "2",
            "NRIndependentFG=2 enables native DXGI guides without turning on estimation");
      runtime::kSetIndependentFg.Commit(1.f);
      runtime::LoadConfiguration();
      check(!runtime::RequestedIndependentFgEnabled() && !runtime::TemporalGuideEstimationEnabled(),
            "the old request stays dormant without estimation");
      std::puts("PASS NRIndependentFG=2 enables native DXGI guides without turning on estimation");
      {
        namespace presets = renodx::addons::dlss5::presets;
        namespace panel = ui::independent_fg_panel;
        using Source = renodx::addons::dlss5::fg::input::Source;
        check(panel::SupportsInput(Source::NEXUS, false, panel::Engine::NVIDIA_VFG, 0)
              && panel::SupportsInput(Source::DLSS_G, true, panel::Engine::INTEL_XEFG, 2)
              && !panel::SupportsInput(Source::DLSS_G, true, panel::Engine::INTEL_XEFG, 1)
              && !panel::SupportsInput(Source::DLSS_G, false, panel::Engine::INTEL_XEFG, 2)
              && !panel::SupportsInput(Source::DLSS_G, true, panel::Engine::NVIDIA_VFG, 2),
              "native inputs require a live compatible SDK, renderer and output engine");
        check(panel::SupportsInput(Source::NEXUS, true, panel::Engine::AMD_FSR, 0)
                  && panel::SupportsInput(Source::NEXUS, false, panel::Engine::AMD_FSR, 0),
              "AMD FSR remains available with Nexus FG");
        check(panel::SupportsInput(Source::NEXUS, true, panel::Engine::NVIDIA_DLSS_MFG, 0, panel::kDlssMfgVfgModel)
                  && panel::SupportsInput(Source::NEXUS, false, panel::Engine::NVIDIA_DLSS_MFG, 0, panel::kDlssMfgVfgModel),
              "DLSS MFG VFG accepts Nexus FG color without a game SDK on DX11 and DX12");
        for (const auto source : {Source::DLSS_G, Source::FSR_FG, Source::FSR_30_FG, Source::XESS_FG}) {
          check(panel::SupportsInput(source, true, panel::Engine::NVIDIA_DLSS_MFG, UINT32_MAX)
                    && panel::SupportsInput(source, true, panel::Engine::NVIDIA_DLSS_MFG, UINT32_MAX, 0u)
                    && !panel::SupportsInput(source, true, panel::Engine::NVIDIA_DLSS_MFG, UINT32_MAX, panel::kDlssMfgVfgModel)
                    && !panel::SupportsInput(source, true, panel::Engine::NVIDIA_DLSS_MFG, 0)
                    && !panel::SupportsInput(source, false, panel::Engine::NVIDIA_DLSS_MFG, UINT32_MAX)
                    && panel::SupportsInput(source, true, panel::Engine::INTEL_XEFG, UINT32_MAX)
                    && !panel::SupportsInput(source, false, panel::Engine::INTEL_XEFG, UINT32_MAX)
                    && !panel::SupportsInput(source, true, panel::Engine::AMD_FSR, UINT32_MAX)
                    && !panel::SupportsInput(source, true, panel::Engine::NVIDIA_VFG, UINT32_MAX),
                "game FG conversion requires DX12 XeMFG or DLSS MFG; other renderers accept only Nexus FG");
        }
        namespace adapter = runtime::preset_ui;
        constexpr const char* retired = "NRNativeGuideSingleView";
        const auto* rule = presets::FindRule(retired);
        check(rule && rule->category == presets::FieldRule::EXCLUDED && !adapter::FindSetting(retired)
                  && !runtime::IndependentTemporalParameterIndex(retired) && !panel::OwnsSetting(retired),
              "the old single-view key is recognized only for legacy preset previews");
        for (const auto* value : {"0", "1x", "1"}) {
          check(WritePrivateProfileStringA(runtime::kConfigSection, retired, value, ".\\ReShade.ini") != FALSE,
                "seed the old preference in the isolated INI");
          runtime::LoadConfiguration();
          check(runtime::ReadPresentRestoreRaw(retired) == value && !runtime::RequestedIndependentFgEnabled()
                    && !runtime::TemporalGuideEstimationEnabled(),
                "loading a legacy preference preserves its bytes without activating FG or estimation");
        }
        const presets::Document legacy{.scope = presets::Scope::FULL,
                                       .settings = {{retired, false}, {"NRIndependentFG", 0u}}};
        const auto preview = adapter::Preview(legacy, true);
        std::string error;
        check(std::ranges::any_of(preview, [&](const auto& row) {
                return row.key == retired && !row.apply && std::string_view(row.status) == "Unsupported";
              }) && adapter::Apply(legacy, true, false, &error) && runtime::kSetIndependentFg.Get() == 0.f
                  && runtime::ReadPresentRestoreRaw(retired) == "1",
              "legacy presets flag the retired key as unsupported and still apply supported FG preferences");
        runtime::kSetIndependentFg.Commit(1.f);
        const auto full = adapter::Capture(presets::Scope::FULL, adapter::Json::object());
        const auto page = adapter::DefaultsDocument(static_cast<int>(panel::Page::FRAME_GENERATION));
        check(!full.settings.contains(retired) && !page.settings.contains(retired)
                  && !adapter::DefaultsDocument(2).settings.contains(retired),
              "exports and resets omit the retired preference");
        std::puts("PASS retired single-view setting cannot override automatic guide matching");
      }
      check(runtime::RequestedFfxPacing() == temporal::ffx_pacing::Settings{
          .safety_margin_ms = 0.25f, .variance_factor = 0.5f, .hybrid_sleep = true,
          .hybrid_spin_units = 7, .fence_event_wait = true},
          "all five production FSR pacing fields reach its exact requested settings");
      const auto amd = runtime::RequestedAmdAnalysisSettings();
      check(amd.quality == temporal::AmdAnalysisQuality::FINE && amd.size == temporal::AmdAnalysisSize::FIXED_WIDTH
                && amd.width_limit == 1280 && amd.scale_percent == 70
                && amd.refinement == temporal::AmdFlowRefinement::HIGH && runtime::RequestedTemporalNvof().shader.data == nullptr,
            "AMD selected parameters are applied and dormant NVOF is not requested");
      const auto intel = runtime::RequestedStandaloneXeFGSettings();
      check(runtime::kSetIndependentDxgiBackend.Get() == 1 && intel.interpolations == 3 && intel.xell_minimum_interval_us == 8000,
            "Intel request selects the DXGI engine and maps saved frame count and XeLL FPS");
      const auto& multiplier = runtime::kSetXeFGInterpolations;
      const auto* multiplier_rule = renodx::addons::dlss5::presets::FindRule(multiplier.key);
      check(multiplier_rule != nullptr, "the independent XeFG count has a preset and command rule");
      for (const uint32_t count : {1u, 2u, 3u, 4u, 5u}) {
        multiplier.Commit(static_cast<float>(count));
        check(multiplier.Get() == static_cast<float>(count)
                  && runtime::ReadPresentRestoreRaw(multiplier.key) == std::to_string(count)
                  && runtime::RequestedStandaloneXeFGSettings().interpolations == count
                  && multiplier_rule != nullptr && runtime::preset_ui::ValidateValue(*multiplier_rule, count),
              "committing an available 2x through 6x multiplier saves and forwards its exact count");
        multiplier.Store(count == 1u ? 3.f : 1.f);
        runtime::LoadConfiguration();
        check(multiplier.Get() == static_cast<float>(count)
                  && runtime::RequestedStandaloneXeFGSettings().interpolations == count,
              "the production loader restores each available multiplier");
      }
      for (const char* legacy : {"4", "5"}) {
        check(WritePrivateProfileStringA(runtime::kConfigSection, multiplier.key, legacy, ".\\ReShade.ini") != FALSE,
              "write an old 5x or 6x choice to the isolated INI");
        runtime::LoadConfiguration();
        const auto count = static_cast<uint32_t>(*legacy - '0');
        check(multiplier.Get() == static_cast<float>(count)
                  && runtime::RequestedStandaloneXeFGSettings().interpolations == count
                  && runtime::ReadPresentRestoreRaw(multiplier.key) == std::string_view(legacy),
              "historical 5x and 6x preferences are restored without rewriting their values");
      }
      multiplier.Commit(2.f);
      multiplier.Commit(6.f);
      multiplier.Commit(2.5f);
      check(multiplier.Get() == 2.f && runtime::RequestedStandaloneXeFGSettings().interpolations == 2u
                && runtime::ReadPresentRestoreRaw(multiplier.key) == "2",
            "counts beyond 6x and fractional choices are ignored without disturbing the saved request");
      for (const char* invalid : {"0", "6", "2.5"}) {
        check(WritePrivateProfileStringA(runtime::kConfigSection, multiplier.key, invalid, ".\\ReShade.ini") != FALSE,
              "write a malformed or out-of-range interpolation count to the isolated INI");
        multiplier.Store(3.f);
        runtime::LoadConfiguration();
        check(multiplier.Get() == 1.f && runtime::RequestedStandaloneXeFGSettings().interpolations == 1u,
              "an invalid interpolation count reloads as the 2x default");
      }
      std::puts("PASS production XeFG multiplier live preference");
      const auto& xefg_pacing = runtime::kSetXeFGPresentPacing;
      check(xefg_pacing.Get() == 0.f && xefg_pacing.fallback == 0.f,
            "a missing XeFG pacing preference starts Off and the control resets to Off");
      xefg_pacing.Commit(1.f);
      check(xefg_pacing.Get() == 1.f && runtime::ReadPresentRestoreRaw(xefg_pacing.key) == "1",
            "the XeFG pacing control commits and saves On");
      runtime::LoadConfiguration();
      check(xefg_pacing.Get() == 1.f, "an explicit XeFG pacing On survives the production loader");
      xefg_pacing.Commit(0.f);
      check(xefg_pacing.Get() == 0.f && runtime::ReadPresentRestoreRaw(xefg_pacing.key) == "0",
            "the XeFG pacing control commits and saves Off");
      runtime::LoadConfiguration();
      check(xefg_pacing.Get() == 0.f, "an explicit XeFG pacing Off survives the production loader");
      const auto& high_pacing = runtime::kSetXeFGHighMultiplierPacing;
      const auto* high_pacing_rule = renodx::addons::dlss5::presets::FindRule(high_pacing.key);
      check(high_pacing.Get() == 0.f && high_pacing.fallback == 0.f
                && ui::independent_fg_panel::OwnsSetting(high_pacing.key) && high_pacing_rule != nullptr
                && high_pacing_rule->minimum == 0 && high_pacing_rule->maximum == 3,
            "the high-multiplier default is driver preferred and is owned by the FG profile section");
      for (unsigned choice : {1u, 2u, 3u, 0u}) {
        high_pacing.Commit(static_cast<float>(choice));
        high_pacing.Store(choice == 0u ? 1.f : 0.f);
        runtime::LoadConfiguration();
        check(high_pacing.Get() == static_cast<float>(choice)
                  && runtime::RequestedStandaloneXeFGSettings().pacing_mode == static_cast<temporal::standalone_xefg::PacingMode>(choice)
                  && runtime::ReadPresentRestoreRaw(high_pacing.key) == std::to_string(choice) && xefg_pacing.Get() == 0.f,
              "each high-multiplier choice survives reload and reaches the host request independently of the old 2x switch");
      }
      high_pacing.Commit(1.5f);
      high_pacing.Commit(4.f);
      check(high_pacing.Get() == 0.f && runtime::ReadPresentRestoreRaw(high_pacing.key) == "0",
            "non-enum pacing values do not change the live or persisted preference");
      for (const char* invalid : {"4", "-1", "1.5"}) {
        check(WritePrivateProfileStringA(runtime::kConfigSection, high_pacing.key, invalid, ".\\ReShade.ini") != FALSE,
              "write an out-of-domain high-multiplier preference to the test INI");
        high_pacing.Store(3.f);
        runtime::LoadConfiguration();
        check(high_pacing.Get() == 0.f, "an invalid high-multiplier value loads driver preferred");
      }
      high_pacing.Commit(high_pacing.fallback);
      {
        namespace presets = renodx::addons::dlss5::presets;
        const auto& tensor = runtime::kSetXeFGTensorCore;
        const auto& streamline = runtime::kSetXeFGStreamline;
        for (const auto* setting : {&tensor, &streamline}) {
          const auto index = runtime::IndependentTemporalParameterIndex(setting->key);
          const auto* rule = presets::FindRule(setting->key);
          check(index && setting->fallback == 0.f && ui::independent_fg_panel::OwnsSetting(setting->key)
                    && !runtime::ParseIndependentTemporalParameterValue(*index, "2")
                    && !runtime::ParseIndependentTemporalParameterValue(*index, "0.5")
                    && rule && rule->category == presets::FieldRule::COMPATIBILITY
                    && runtime::preset_ui::ValidateValue(*rule, true) && !runtime::preset_ui::ValidateValue(*rule, 2),
                "each optional XeFG engine setting is a default-off boolean in the FG section");
        }
        high_pacing.Commit(3.f);
        for (const auto& [accelerate, host] : {std::pair{true, false}, {true, true}, {false, true}, {false, false}}) {
          tensor.Commit(accelerate ? 1.f : 0.f);
          streamline.Commit(host ? 1.f : 0.f);
          tensor.Store(accelerate ? 0.f : 1.f);
          streamline.Store(host ? 0.f : 1.f);
          runtime::LoadConfiguration();
          const auto captured = runtime::preset_ui::Capture(presets::Scope::FULL, runtime::preset_ui::Json::object());
          check(runtime::standalone_xefg_tensor_core.load() == accelerate
                    && runtime::standalone_xefg_streamline.load() == host
                    && captured.settings.at(tensor.key) == accelerate && captured.settings.at(streamline.key) == host
                    && high_pacing.Get() == 3.f && xefg_pacing.Get() == 0.f && runtime::kSetXeLLOutputFps.Get() == 125.f,
                "XeFG acceleration and Streamline round-trip independently of pacing and the legacy XeLL preference");
        }
        load_theme_case((section + controls + "NRIndependentXeFGTensorCore=2\nNRIndependentXeFGStreamline=-1\n").c_str(),
                        ui::ThemeId::CYBER_NEON);
        check(tensor.Get() == 0.f && streamline.Get() == 0.f, "invalid XeFG startup preferences leave both features off");
        std::puts("PASS XeFG Tensor Core and Streamline startup settings");
      }
      const auto& xefg_queue_priority = runtime::kSetXeFGDisplayQueuePriority;
      check(xefg_queue_priority.Get() == 0.f && xefg_queue_priority.fallback == 0.f,
            "a missing XeFG output priority starts Normal");
      xefg_queue_priority.Commit(1.f);
      check(runtime::ReadPresentRestoreRaw(xefg_queue_priority.key) == "1",
            "the XeFG display queue saves High");
      runtime::LoadConfiguration();
      check(xefg_queue_priority.Get() == 1.f && xefg_pacing.Get() == 0.f,
            "High survives reload without enabling experimental XeFG pacing");
      xefg_queue_priority.Commit(0.f);
      runtime::LoadConfiguration();
      check(xefg_queue_priority.Get() == 0.f && runtime::ReadPresentRestoreRaw(xefg_queue_priority.key) == "0",
            "an explicit Normal choice survives reload");
      load_theme_case((section + controls + "NRIndependentXeFGDisplayQueuePriority=2\n").c_str(), ui::ThemeId::CYBER_NEON);
      check(xefg_queue_priority.Get() == 0.f, "an invalid XeFG queue priority uses Normal");
      const auto& copy_order = runtime::kSetXeFGDx11CopyOrder;
      check(copy_order.Get() == 0.f && copy_order.fallback == 0.f,
            "a missing DX11 copy ordering preference starts Off and resets to Off");
      copy_order.Commit(1.f);
      runtime::LoadConfiguration();
      check(copy_order.Get() == 1.f && runtime::ReadPresentRestoreRaw(copy_order.key) == "1"
                && xefg_pacing.Get() == 0.f && xefg_queue_priority.Get() == 0.f,
            "the DX11 copy ordering preference persists independently of pacing and priority");
      copy_order.Commit(0.f);
      runtime::LoadConfiguration();
      check(copy_order.Get() == 0.f && runtime::ReadPresentRestoreRaw(copy_order.key) == "0",
            "an explicit DX11 copy ordering Off survives reload");
      load_theme_case((section + controls + "NRIndependentXeFGDx11CopyOrder=2\n").c_str(), ui::ThemeId::CYBER_NEON);
      check(copy_order.Get() == 0.f, "an invalid DX11 copy ordering preference uses Off");
      std::puts("PASS production DX11 XeFG copy ordering preference");
      auto alternate = controls;
      alternate.replace(alternate.find("NRMotionEstimator=0"), sizeof("NRMotionEstimator=0") - 1, "NRMotionEstimator=1");
      alternate.replace(alternate.find("NRNativeDlaa=1"), sizeof("NRNativeDlaa=1") - 1, "NRNativeDlaa=0");
      load_theme_case((section + alternate).c_str(), ui::ThemeId::CYBER_NEON);
      const auto nv = runtime::RequestedTemporalNvof();
      const auto fallback = runtime::RequestedAmdAnalysisSettings();
      check(runtime::kSetNativeDlaa.Get() == 0, "turning off DLAA clears its requested state");
      check(nv.shader.data != nullptr && static_cast<unsigned>(nv.quality) == 2
                && nv.size == temporal::NvofAnalysisSize::FIXED_WIDTH && nv.source_percent == 60
                && nv.tuning.analysis_width_limit == 1280 && nv.tuning.output_grid == 2 && !nv.tuning.temporal_hints,
            "all selected NVOF parameters reach the provider request");
      check(fallback == temporal::AmdAnalysisSettings{} && runtime::kSetAmdFlowRefinement.Get() == 1.f,
            "NVOF keeps its Standard AMD fallback while retaining the saved High quality choice");
      auto legacy = controls;
      constexpr std::string_view refinement_line = "NRAmdFlowRefinement=1\n";
      const auto refinement_start = legacy.find(refinement_line);
      legacy.erase(refinement_start, refinement_line.size());
      for (std::string_view invalid_value : {"", "2", "1.5", "1x", "-1"}) {
        runtime::amd_flow_refinement = 1;
        auto fixture = section + legacy;
        if (!invalid_value.empty()) {
          fixture += "NRAmdFlowRefinement=";
          fixture += invalid_value;
          fixture += '\n';
        }
        load_theme_case(fixture.c_str(), ui::ThemeId::CYBER_NEON);
        auto expected = amd;
        expected.refinement = temporal::AmdFlowRefinement::STANDARD;
        check(runtime::kSetAmdFlowRefinement.Get() == 0.f && runtime::RequestedAmdAnalysisSettings() == expected,
              "missing or invalid AMD refinement uses Standard and preserves all analysis size settings");
      }
      const auto depth_config = section + "ConfigVersion=" + std::to_string(runtime::kConfigVersion) + "\n" + controls;
      for (const std::string_view old : {"", "NRMissingDepthPolicy=1\nNRDepthModelInput=3\n",
                                         "NRMissingDepthPolicy=2\nNRDepthModelInput=1\n",
                                         "NRMissingDepthPolicy=3\nNRDepthModelInput=1x\n"}) {
        load_theme_case((depth_config + std::string(old)).c_str(), ui::ThemeId::CYBER_NEON);
        check(runtime::RequestedTemporalDepthPolicy() == temporal::DepthPolicy::FIXED_PLANE
                  && !runtime::preset_ui::FindSetting("NRMissingDepthPolicy")
                  && !runtime::preset_ui::FindSetting("NRDepthModelInput"),
              "legacy DA2 settings cannot change the fixed-plane player policy");
      }
      std::puts("PASS legacy DA2 settings leave the production policy fixed-plane");
      std::puts("PASS production DLAA and FSR pacing request mapping");
      std::puts("PASS production AMD and NVOF request mapping");
      std::puts("PASS production Intel FG and XeLL request mapping");
    }

    const auto load_monitor_session = [&](const std::string& values) {
      runtime::monitor_visibility_initialized = false;
      load_theme_case((section + "UiTheme=cyber_neon\n" + values).c_str(), ui::ThemeId::CYBER_NEON);
    };
    load_monitor_session("");
    check(!runtime::monitor_requested.load() && !runtime::monitor_visible_preference.load(),
          "first installation keeps the monitor hidden without opening the host overlay");
    load_monitor_session("UiMonitorVisible=1\nUiMonitorKeepVisible=1\n");
    check(runtime::monitor_requested.load() && runtime::monitor_visible_preference.load(),
          "a new game session restores an explicitly visible monitor");
    runtime::monitor_requested = false;
    runtime::LoadConfiguration();
    check(!runtime::monitor_requested.load(), "repeated configuration initialization does not reopen a closed monitor");
    runtime::monitor_requested = true;
    runtime::ToggleMonitor();
    auto* monitor_config_context = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(nullptr);
    runtime::SaveMonitorVisibility();
    ImGui::SetCurrentContext(monitor_config_context);
    bool saved_monitor_visible = true;
    reshade::get_config_value(nullptr, runtime::kConfigSection, "UiMonitorVisible", saved_monitor_visible);
    check(!saved_monitor_visible && !runtime::monitor_visibility_dirty.load(),
          "F11 close persists immediately so normal and abnormal exits retain the choice");
    runtime::ToggleMonitor();
    runtime::SaveMonitorSettings();
    reshade::get_config_value(nullptr, runtime::kConfigSection, "UiMonitorVisible", saved_monitor_visible);
    check(saved_monitor_visible, "F11 open persists without relying on game shutdown");
    runtime::monitor_keep_visible = false;
    runtime::OnReshadeOpenOverlay(nullptr, false, reshade::api::input_source::keyboard);
    runtime::SaveMonitorSettings();
    reshade::get_config_value(nullptr, runtime::kConfigSection, "UiMonitorVisible", saved_monitor_visible);
    check(!runtime::monitor_requested.load() && saved_monitor_visible,
          "Home temporary hiding preserves the player's saved display intent");
    load_monitor_session("UiMonitorVisible=1\nUiMonitorKeepVisible=0\n");
    check(!runtime::monitor_requested.load() && runtime::monitor_visible_preference.load(),
          "restoration respects disabled keep-visible without capturing gameplay input");
    runtime::OnReshadeOpenOverlay(nullptr, true, reshade::api::input_source::keyboard);
    check(runtime::monitor_requested.load(), "the saved intent becomes visible when the player opens Home");
    runtime::OnReshadeOpenOverlay(nullptr, false, reshade::api::input_source::keyboard);
    load_monitor_session("UiMonitorVisible=0\nNRMonitorKey=0\n");
    check(!runtime::monitor_requested.load() && runtime::monitor_hotkey.load() == 0,
          "an explicit hidden choice and an unbound shortcut survive initialization");
    load_monitor_session("");
    check(!runtime::monitor_requested.load(), "a different game's empty configuration cannot inherit visibility");
    load_theme_case((section + "; empty section\n").c_str(), ui::ThemeId::CYBER_NEON);
    load_theme_case((section + "NRIntensity=1.3\n").c_str(), ui::ThemeId::NEXUS_DARK);
    load_theme_case((section + "ConfigVersion=8\n").c_str(), ui::ThemeId::NEXUS_DARK);
    load_theme_case((section + "UiTheme=invalid-theme\nNRIntensity=1.3\n").c_str(), ui::ThemeId::CYBER_NEON);
    load_theme_case((section + "UiTheme=\n").c_str(), ui::ThemeId::NEXUS_DARK);
    const std::string future_ini = section + "ConfigVersion=4294967295\nNRIntensity=1.3\nNRMissingDepthPolicy=2\n";
    load_theme_case(future_ini.c_str(), ui::ThemeId::NEXUS_DARK);
    check(runtime::RequestedTemporalDepthPolicy() == renodx::addons::dlss5::temporal_backend::DepthPolicy::FIXED_PLANE,
          "future schema cannot reactivate the retired depth policy");
    {
      std::ifstream input("ReShade.ini", std::ios::binary);
      const std::string actual((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
      check(actual == future_ini, "future schema theme fallback rewrote the configuration");
    }
    for (const auto& theme : ui::kThemes) {
      load_theme_case((section + "UiTheme=" + theme.slug + "\nNRIntensity=1.3\n").c_str(), theme.id);
      runtime::StoreUiTheme(theme.id);
      char stored[64]{};
      GetPrivateProfileStringA(runtime::kConfigSection, "UiTheme", "missing", stored, sizeof(stored), ".\\ReShade.ini");
      check(std::string(stored) == theme.slug, "StoreUiTheme did not persist the public slug");
      runtime::ui_theme_choice = ui::ThemeId::CYBER_NEON;
      runtime::LoadConfiguration();
      check(runtime::ui_theme_choice.load() == theme.id, "theme preference did not survive production reload");
    }
    for (const auto opacity : {0.f, .8f, 1.f}) {
      load_theme_case((section + "UiTheme=cyber_neon\nUiMonitorOpacity=" + std::to_string(opacity)
          + "\nUiMonitorTrends=1\nUiMonitorHistorySeconds=60\nUiMonitorAnchor=8\nUiMonitorOffsetX=-12\nUiMonitorOffsetY=-9\n").c_str(), ui::ThemeId::CYBER_NEON);
      const auto& monitor = runtime::ui_runtime_monitor_state;
      check(std::abs(monitor.background_opacity - opacity) < .001f && monitor.trends
                && monitor.history_seconds == 60 && monitor.anchor == 8 && monitor.apply_geometry
                && monitor.offset.x == -12.f && monitor.offset.y == -9.f,
            "monitor opacity endpoints, history and anchored position survive production configuration loading");
    }
    load_theme_case((section + "UiTheme=cyber_neon\nUiMonitorOpacity=nan\nUiMonitorHistorySeconds=7\n"
        "UiMonitorAnchor=99\nUiMonitorOffsetX=inf\nUiMonitorOffsetY=nan\nUiMonitorTrendMask=4294967295\n").c_str(), ui::ThemeId::CYBER_NEON);
    check(runtime::ui_runtime_monitor_state.background_opacity == .8f
              && runtime::ui_runtime_monitor_state.history_seconds == 30
              && runtime::ui_runtime_monitor_state.anchor == 8
              && runtime::ui_runtime_monitor_state.offset.x == 0.f
              && runtime::ui_runtime_monitor_state.offset.y == 0.f
              && runtime::ui_runtime_monitor_state.trend_mask == 0x7f,
          "malformed persisted monitor settings are sanitized without disabling the UI");
  }
  load_theme_case("", ui::ThemeId::CYBER_NEON);
  check(runtime::ui_runtime_monitor_state.background_opacity == .8f
            && !runtime::ui_runtime_monitor_state.trends && runtime::ui_runtime_monitor_state.anchor == -1,
        "absent monitor settings retain safe defaults and the existing custom geometry model");
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::puts("production menu phase=initialize");
  namespace driver = renodx::addons::dlss5::driver_game_settings;
  static driver::Snapshot driver_fixture{.status = 0,
      .vsync = {.value = driver::kVsyncApp, .inherited = true, .status = 0},
      .fps = {.value = 0, .inherited = true, .status = 0},
      .gsync = {.value = driver::kGsyncEnabled, .inherited = true, .status = 0}};
  static unsigned driver_fixture_writes = 0;
  ui::driver_settings::state.read = []() { return driver_fixture; };
  ui::driver_settings::state.write = [](driver::Kind kind, std::optional<uint32_t> value) -> int32_t {
    driver::Setting* setting = nullptr;
    uint32_t inherited_value = 0;
    switch (kind) {
      case driver::Kind::VSYNC:
        setting = &driver_fixture.vsync;
        inherited_value = driver::kVsyncApp;
        break;
      case driver::Kind::FPS_LIMIT:
        setting = &driver_fixture.fps;
        break;
      case driver::Kind::GSYNC:
        setting = &driver_fixture.gsync;
        inherited_value = driver::kGsyncEnabled;
        break;
    }
    *setting = {.value = value.value_or(inherited_value),
                 .inherited = !value || (kind == driver::Kind::GSYNC && *value == driver::kGsyncEnabled),
                 .status = 0};
    ++driver_fixture_writes;
    return 0;
  };
  const auto profile_fixture_root = std::filesystem::current_path() / L"profile-fixture-local";
  std::filesystem::create_directories(profile_fixture_root);
  SetEnvironmentVariableW(L"LOCALAPPDATA", profile_fixture_root.c_str());
  try {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ImGui::GetCurrentContext()->TestEngineHookItems = true;
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1800.f, 1300.f);
    io.DeltaTime = 1.f / 60.f;
    ImFontGlyphRangesBuilder ranges_builder;
    ranges_builder.AddRanges(io.Fonts->GetGlyphRangesDefault());
    for (const auto& language : ui::kLanguages) {
      for (const auto& entry : language.table) {
        ranges_builder.AddText(entry.en);
        ranges_builder.AddText(entry.text);
      }
    }
    ranges_builder.AddText("\xef\x80\x8c\xef\x81\xb1\xef\x80\x8d\xef\x84\x8c\xef\x83\xa2");
    ranges_builder.AddText("中文电影画质_日本語_한국어_é_作者_Élodie_日本_巫师3_Witcher_中文描述，混合 café／한글／e\xcc\x81");
    ranges_builder.AddText("我的夜景方案（自定义）");
    ImVector<ImWchar> ranges;
    ranges_builder.BuildRanges(&ranges);
    const char* font_path = "C:/Windows/Fonts/msyh.ttc";
    if (!std::filesystem::exists(font_path)) {
      font_path = "C:/Windows/Fonts/segoeui.ttf";
    }
    io.Fonts->AddFontFromFileTTF(font_path, 18.f, nullptr, ranges.Data);
    // Use real glyph widths for the supported scripts even on a Chinese
    // Windows install. These are fixture-only fonts, never shipped assets.
    ImFontConfig fallback;
    fallback.MergeMode = true;
    for (const char* path : {"C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/malgun.ttf",
                             "C:/Windows/Fonts/leelawui.ttf"}) {
      if (std::filesystem::exists(path)) {
        io.Fonts->AddFontFromFileTTF(path, 18.f, &fallback, ranges.Data);
      }
    }
    ImFont* latin_only_font = io.Fonts->AddFontDefault();
    unsigned char* atlas;
    int atlas_width, atlas_height;
    io.Fonts->GetTexDataAsRGBA32(&atlas, &atlas_width, &atlas_height);
    io.Fonts->SetTexID(1);
    runtime::ui_welcomed = true;
    renodx::addons::dlss5::gpu_timers::comparison_settings = runtime::comparison_ui::CaptureSettings;
    runtime::ui_language_choice = 1;
    runtime::direct_runtime_requirements.file_version = "310.9.16.0";
    runtime::direct_runtime_requirements.dual_models = true;
    // Synthetic capability evidence for menu interaction, never a GPU claim.
    runtime::d3d12_present_seen = true;
    runtime::direct_load_state = runtime::DirectLoadState::Ready;
    runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
    runtime::native_fg_public_off = true;
    const auto* menu_source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xCA9103});
    runtime::created_feature_ids[menu_source] = runtime::kFeatureDlss;
    runtime::EvaluationStagePlan(menu_source);
    runtime::last_input_width = runtime::last_output_width = 3840;
    runtime::last_input_height = runtime::last_output_height = 2160;
    unsigned checks = 0;
    std::function<void()> capture_failure;
    const auto check = [&](bool condition, const char* message) {
      ++checks;
      if (!condition) {
        std::fprintf(stderr, "Assertion failed: %s\n", message);
        try {
          if (capture_failure) capture_failure();
        } catch (const std::exception& diagnostic_error) {
          std::fprintf(stderr, "Capture unavailable: %s\n", diagnostic_error.what());
        }
        throw std::runtime_error(message);
      }
    };
#if defined(NR_NEXUS_DEV_CONTROL)
    if (std::getenv("NR_NEXUS_DEV_CONTROL_ONLY") != nullptr) {
#include "dev_control_runtime_cases.hpp"
      ImGui::DestroyContext();
      return 0;
    }
#endif
    const bool adaptive_only = std::getenv("NR_NEXUS_ADAPTIVE_UI_ONLY") != nullptr;
    InitializeMenuConfiguration(adaptive_only, check);
    runtime::ui_welcomed = true;
    runtime::ui_language_choice = 1;
    float panel_width = 1000.f;
    float panel_height = 1100.f;
    float font_size = 18.f;
    double panel_total_ms = 0.0;
    unsigned panel_frames = 0;
    bool clipped_callback = false;
    bool preset_fixture = false;
    bool preset_latin_font = false;
    const ui::MonitorInputs* monitor_fixture = nullptr;
    const update::Snapshot* update_fixture = nullptr;
    const ui::MonitorInputs* resolution_observed_fixture = nullptr;
    float resolution_observed_bottom = 0.f;
    bool adaptive_editor_fixture = false;
    bool adaptive_pass_fixture = false;
    bool hook_editor_fixture = false;
    bool summary_fixture = false;
    bool fg_route_fixture = false;
    bool fg_route_detailed = false;
    ui::StatusSummaryFields summary_fields;
    bool hud_fixture = false;
    bool independent_hud_fixture = false;
    reshade::api::effect_runtime* overlay_runtime_fixture = nullptr;
    ui::MonitorState synthetic_monitor_state;
    const auto frame = [&](const ui::StatusCard* diagnostic_case = nullptr) {
      items.clear();
      snapshot_regions.clear();
      rendered_text.clear();
      tooltip_text.clear();
      ImGui::GetStyle().FontSizeBase = font_size;
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
      ImGui::SetNextWindowSize(ImVec2(panel_width, panel_height));
      ImGui::Begin("NR Nexus menu fixture", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar
          | (independent_hud_fixture ? ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav : 0));
      auto& context = *ImGui::GetCurrentContext();
      const ImGuiStyle style_before = ImGui::GetStyle();
      const int color_depth = context.ColorStack.Size;
      const int var_depth = context.StyleVarStack.Size;
      const int font_depth = context.FontStack.Size;
      const int disabled_depth = context.DisabledStackSize;
      const int window_depth = context.CurrentWindowStack.Size;
      if (clipped_callback) {
        ImGui::PushClipRect(ImVec2(-10.f, -10.f), ImVec2(-1.f, -1.f), true);
      }
      const auto panel_start = std::chrono::steady_clock::now();
      if (hook_editor_fixture) {
        runtime::DrawSectionHookPoint(ui::kModernText, overlay_runtime_fixture, false);
        runtime::stage_edit::Draw();
      } else if (fg_route_fixture) {
        runtime::DrawFgRoute(false, fg_route_detailed);
      } else if (summary_fixture) {
        ui::DrawStatusSummary(ui::StatusCard{}, 0, summary_fields);
      } else if (adaptive_editor_fixture) {
        const auto* saved_view = runtime::ui_monitor_view;
        runtime::ui_monitor_view = resolution_observed_fixture;
        if (adaptive_pass_fixture) {
          runtime::DrawSectionStackingResolution(ui::kModernText);
        } else {
          runtime::DrawResolutionControls(ui::kModernText);
        }
        runtime::ui_monitor_view = saved_view;
      } else if (resolution_observed_fixture != nullptr) {
        const auto* saved_view = runtime::ui_monitor_view;
        runtime::ui_monitor_view = resolution_observed_fixture;
        runtime::DrawResolutionObserved(ui::kModernText);
        resolution_observed_bottom = ImGui::GetCursorPosY();
        runtime::ui_monitor_view = saved_view;
      } else if (independent_hud_fixture) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.f, 0.f), io.DisplaySize, IM_COL32(6, 14, 25, 255));
        // Synthetic scene marker makes a deliberately hidden HUD distinguishable
        // from a missing or failed capture without fabricating a game image.
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(20.f, io.DisplaySize.y - 52.f),
            ImVec2(280.f, io.DisplaySize.y - 20.f), IM_COL32(13, 34, 48, 255));
        ImGui::GetBackgroundDrawList()->AddText(ImVec2(28.f, io.DisplaySize.y - 46.f),
            IM_COL32(120, 155, 180, 255), "Synthetic host frame");
        runtime::OnHudOverlay(overlay_runtime_fixture);
      } else if (preset_fixture) {
        if (preset_latin_font) ImGui::PushFont(latin_only_font, font_size);
        runtime::RefreshUiLanguage();
        ui::SetTheme(runtime::ui_theme_choice.load());
        ui::StyleScope theme;
        ui::PushPanelTheme(theme);
        ImGui::OpenPopup("###nr_preset_manager");
        if (auto* popup = ImGui::FindWindowByName("###nr_preset_manager")) {
          const ImVec2 size((std::min)(panel_width * 0.94f, font_size * 43.f),
                            (std::min)(panel_height * 0.90f, font_size * 39.f));
          ImGui::SetWindowSize(popup, size);
          ImGui::SetWindowPos(popup, ImVec2((panel_width - size.x) * 0.5f, (panel_height - size.y) * 0.5f));
        }
        runtime::preset_ui::DrawManager();
        if (preset_latin_font) ImGui::PopFont();
      } else if (update_fixture != nullptr) {
        runtime::RefreshUiLanguage();
        ui::SetTheme(runtime::ui_theme_choice.load());
        ui::StyleScope theme;
        ui::PushPanelTheme(theme);
        ui::DrawUpdatePanel(*update_fixture);
        snapshot_regions.insert_or_assign("updates", ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
      } else if (monitor_fixture != nullptr) {
        runtime::RefreshUiLanguage();
        ui::SetTheme(runtime::ui_theme_choice.load());
        ui::StyleScope theme;
        ui::PushPanelTheme(theme);
        ImGui::BeginChild("##r3_window_evidence", ImVec2(io.DisplaySize.x >= 1200.f ? 650.f : 0.f, 0.f));
        const ui::StatusSummaryFields fields{
            .resolution = monitor_fixture->passes[0].actual_size,
            .stage = monitor_fixture->passes[0].execution_proof,
            .gpu = monitor_fixture->passes[0].gpu_cost,
            .fg = monitor_fixture->summary.fg};
        if (ui::DrawStatusSummary(monitor_fixture->card, monitor_fixture->recent.partial ? 1u : 0u, fields)) {
          synthetic_monitor_state.open = !synthetic_monitor_state.open;
        }
        if (io.DisplaySize.x >= 1200.f && synthetic_monitor_state.open && !synthetic_monitor_state.geometry.valid) {
          ImGui::SetNextWindowFocus();
        }
        ui::DrawRuntimeMonitor(*monitor_fixture, &synthetic_monitor_state);
        ImGui::TextWrapped("Synthetic window evidence fixture; no game execution, internal network or GPU performance claim.");
        runtime::DrawModernLayout(nullptr, renodx::addons::dlss5::ComputeNrVerdict(runtime::CollectFunnelInputs()), monitor_fixture->card);
        ImGui::EndChild();
      } else if (diagnostic_case != nullptr) {
        ui::StyleScope theme;
        ui::PushPanelTheme(theme);
        runtime::DrawRuntimeStatus(*diagnostic_case);
      } else {
        runtime::OnOverlay(overlay_runtime_fixture);
        if (hud_fixture) {
          // Font/mesh preparation can exceed a real Toast's lifetime. Capture
          // its initial visible phase without changing production timing.
          runtime::profile_feedback_until_ns = runtime::SteadyNowNs() + runtime::kHudToastNs;
          const auto* focused = ImGui::GetCurrentContext()->NavWindow;
          runtime::OnHudOverlay(nullptr);
          check(ImGui::GetCurrentContext()->NavWindow == focused, "operation HUD must not take navigation focus");
        }
      }
      if (clipped_callback) {
        ImGui::PopClipRect();
      }
      check(std::memcmp(&style_before, &ImGui::GetStyle(), sizeof(style_before)) == 0,
            "production callback did not restore the full host ImGuiStyle");
      check(context.ColorStack.Size == color_depth && context.StyleVarStack.Size == var_depth
                && context.FontStack.Size == font_depth && context.DisabledStackSize == disabled_depth
                && context.CurrentWindowStack.Size == window_depth,
            "production callback leaked an ImGui stack");
      panel_total_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - panel_start).count();
      ++panel_frames;
      ImGui::End();
      ImGui::Render();
      check(ui::style_depth == 0, "production menu leaks a style scope");
      for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        // Native multiline editors own an internal text scroller. The outer
        // input's item bounds, rather than that private cursor, define layout.
        if (std::strstr(window->Name, "##preset_description_") != nullptr) continue;
        if (std::strstr(window->Name, "##issue_steps_") != nullptr
            || std::strstr(window->Name, "##update_original_markdown_") != nullptr) {
          // InputTextMultiline reserves cursor scrolling space beyond its
          // text viewport. Validate the editor bounds, not that private cursor.
          if (window->Active && window->ParentWindow != nullptr) {
            check(window->Pos.x >= window->ParentWindow->InnerRect.Min.x - 1.f
                      && window->Pos.x + window->Size.x <= window->ParentWindow->InnerRect.Max.x + 1.f,
                  "multiline preview extends outside its parent");
          }
          continue;
        }
        if (window->Active && (window->Flags & ImGuiWindowFlags_ChildWindow) != 0
            && (std::strstr(window->Name, "NR Nexus menu fixture") != nullptr
                || std::strstr(window->Name, "nr_preset_manager") != nullptr)) {
          const float overflow = window->DC.CursorMaxPos.x - (window->Pos.x + window->Size.x - window->WindowPadding.x - window->ScrollbarSizes.x);
          if (overflow > 1.f) {
            std::printf("overflow: window=%s width=%.0f font=%.0f page=%d classic=%d scroll_x=%.1f\n",
                        window->Name, panel_width, font_size, runtime::ui_menu_page,
                        runtime::ui_classic_layout.load(), overflow);
            std::printf("  cursor_max=%.1f pos=%.1f size=%.1f padding=%.1f scrollbar=%.1f available=%.1f\n",
                        window->DC.CursorMaxPos.x, window->Pos.x, window->Size.x, window->WindowPadding.x,
                        window->ScrollbarSizes.x, window->WorkRect.GetWidth());
            for (const auto& [id, item] : items) {
              if (item.window == window && item.rect.Max.x > window->InnerRect.Max.x) {
                std::printf("  item=%s rect_min_x=%.1f rect_max_x=%.1f right=%.1f language=%d\n", item.label.c_str(),
                            item.rect.Min.x, item.rect.Max.x, window->InnerRect.Max.x, runtime::ui_language_choice.load());
              }
            }
            for (const TextItem& text : rendered_text) {
              if (text.window == window && text.rect.Max.x > window->InnerRect.Max.x) {
                std::printf("  text=%s rect_max_x=%.1f\n", text.text.c_str(), text.rect.Max.x);
              }
            }
          }
          check(overflow <= 1.f, "production control layout creates horizontal overflow");
        }
      }
    };
    const auto find = [&](const std::string& label) {
      for (const auto& [id, item] : items) {
        if (item.label == label || item.label.starts_with(label + "\n") || item.label.starts_with(label + " (") || item.label.ends_with("###" + label)) {
          return item;
        }
      }
      // Clipped native buttons emit ItemAdd before their visible label info.
      for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (!window->Active || window->IDStack.empty()) continue;
        if (const auto id = window->GetID(label.c_str()); items.contains(id)) return items.at(id);
        const auto id = window->GetID((label.starts_with("##") ? label : "###" + label).c_str());
        if (items.contains(id)) return items.at(id);
      }
      throw std::runtime_error("menu item missing: " + label);
    };
    const auto click = [&](const Item& item) {
      ImVec2 center = item.rect.GetCenter();
      for (int attempt = 0; item.window != nullptr && attempt < 4
           && (center.y < item.window->InnerClipRect.Min.y + 1.f || center.y >= item.window->InnerClipRect.Max.y - 1.f); ++attempt) {
        ImGui::SetScrollY(item.window, item.window->Scroll.y + center.y - item.window->InnerClipRect.GetCenter().y);
        frame();
        frame();
        check(items.contains(item.id), "scrolling lost the target control");
        center = items.at(item.id).rect.GetCenter();
      }
      io.AddMousePosEvent(center.x, center.y);
      frame();
      io.AddMouseButtonEvent(0, true);
      frame();
      io.AddMouseButtonEvent(0, false);
      frame();
      frame();
    };
    const auto hover = [&](const Item& item, const char* expected, const char* excluded) {
      ImVec2 center = item.rect.GetCenter();
      if (center.y < item.window->InnerClipRect.Min.y + 1.f || center.y >= item.window->InnerClipRect.Max.y - 1.f) {
        ImGui::SetScrollY(item.window, item.window->Scroll.y + center.y - item.window->InnerClipRect.GetCenter().y);
        frame();
        frame();
        center = items.at(item.id).rect.GetCenter();
      }
      for (int i = 0; i < 40; ++i) {
        center = items.at(item.id).rect.GetCenter();
        io.AddMousePosEvent(center.x, center.y);
        frame();
      }
      if (std::ranges::find(tooltip_text, expected) == tooltip_text.end()) {
        std::printf("Tooltip target=%s id=%08x hovered=%08x at=%.1f,%.1f expected=%s\n", item.label.c_str(), item.id,
                    ImGui::GetCurrentContext()->HoveredId, center.x, center.y, expected);
        const auto found = items.find(item.id);
        if (found != items.end()) std::printf("  current_rect=%.1f,%.1f..%.1f,%.1f disabled=%d window=%s mouse=%.1f,%.1f\n",
                                              found->second.rect.Min.x, found->second.rect.Min.y, found->second.rect.Max.x, found->second.rect.Max.y,
                                              found->second.disabled, found->second.window->Name, io.MousePos.x, io.MousePos.y);
        for (const auto& value : tooltip_text) std::printf("  actual=%s\n", value.c_str());
      }
      check(std::ranges::find(tooltip_text, expected) != tooltip_text.end(), "candidate tooltip does not describe the hovered choice");
      if (excluded != nullptr) check(std::ranges::find(tooltip_text, excluded) == tooltip_text.end(), "candidate tooltip repeats a different choice");
      for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && (window->Flags & ImGuiWindowFlags_Tooltip) != 0)
          check(window->Size.x < io.DisplaySize.x * 0.7f, "candidate tooltip is wider than its viewport budget");
      }
      io.AddMousePosEvent(-100.f, -100.f);
      frame();
    };
    const auto menu_settings_window = [&]() -> ImGuiWindow* {
      for (auto* window : ImGui::GetCurrentContext()->Windows) {
        const auto* settings_name = std::strstr(window->Name, "/##nr_settings_");
        if (window->Active && settings_name != nullptr && std::strchr(settings_name + 1, '/') == nullptr) return window;
      }
      throw std::runtime_error("menu settings window is missing");
    };
    const char* retention_environment = std::getenv("NR_NEXUS_TEST_RETENTION");
    const std::string retention = (retention_environment == nullptr ? "Standard" : retention_environment);
    if (retention != "Standard" && retention != "Full" && retention != "Acceptance") {
      throw std::runtime_error("Unknown NR_NEXUS_TEST_RETENTION mode");
    }
    std::vector<unsigned char> saved_atlas;
    std::string atlas_file;
    unsigned atlas_count = 0;
    unsigned capture_count = 0;
    const auto capture = [&](const char* name, const ui::StatusCard* diagnostic_case = nullptr, bool settle = true) {
      // Store the actual ImGui mesh and atlas; the optional CPU renderer uses
      // these without substituting HTML controls or a second menu definition.
      const std::string_view requested_capture(name);
      if (requested_capture.find("tooltip") == std::string_view::npos && !ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1)) {
        io.AddMousePosEvent(-100.f, -100.f);
      }
      if (settle) {
        frame(diagnostic_case);
        frame(diagnostic_case);
        frame(diagnostic_case);
      }
      // Settling remains part of the fixture in every mode. Only persistence is gated.
      const std::string_view capture_name(name);
      if (retention == "Standard" && capture_name != "quality-wide" && capture_name != "ux-library-home"
          && capture_name != "ux-restore-confirmation-zh" && capture_name != "presets-narrow-zh"
          && capture_name != "presets-4k-zh" && capture_name != "failure"
          && std::getenv("NR_NEXUS_UX_REPRO") == nullptr && std::getenv("NR_NEXUS_DOC_CAPTURES") == nullptr
          && std::getenv("NR_NEXUS_UI_SNAPSHOTS") == nullptr && std::getenv("NR_NEXUS_STAGE_SWITCH_UI_ONLY") == nullptr) {
        return;
      }
      Json output{{"width", panel_width}, {"height", panel_height}, {"theme", ui::CurrentTheme().slug},
                  {"page", runtime::ui_menu_page}, {"language", runtime::ui_language_choice.load()},
                  {"font_size", font_size}, {"expanded", ui::expand_all_sections}, {"lists", Json::array()}};
      const ImDrawData* data = ImGui::GetDrawData();
      for (const ImDrawList* list : data->CmdLists) {
        Json vertices = Json::array(), indices = Json::array(), commands = Json::array();
        for (const ImDrawVert& vertex : list->VtxBuffer) {
          vertices.push_back({vertex.pos.x, vertex.pos.y, vertex.uv.x, vertex.uv.y, vertex.col});
        }
        for (const ImDrawCmd& command : list->CmdBuffer) {
          if (command.UserCallback == nullptr) {
            commands.push_back({command.IdxOffset, command.ElemCount, command.VtxOffset,
                                command.ClipRect.x, command.ClipRect.y, command.ClipRect.z, command.ClipRect.w});
          }
        }
        for (ImDrawIdx index : list->IdxBuffer) {
          indices.push_back(index);
        }
        output["lists"].push_back({{"vertices", vertices}, {"indices", indices}, {"commands", commands}});
      }
      io.Fonts->GetTexDataAsRGBA32(&atlas, &atlas_width, &atlas_height);
      output["atlas_width"] = atlas_width;
      output["atlas_height"] = atlas_height;
      const size_t atlas_bytes = static_cast<size_t>(atlas_width) * atlas_height * 4;
      if (saved_atlas.size() != atlas_bytes || std::memcmp(saved_atlas.data(), atlas, atlas_bytes) != 0) {
        atlas_file = "atlas-" + std::to_string(atlas_count++) + ".rgba";
        std::ofstream texture(atlas_file, std::ios::binary);
        texture.write(reinterpret_cast<char*>(atlas), static_cast<std::streamsize>(atlas_bytes));
        texture.close();
        if (!texture) throw std::runtime_error("Unable to persist capture atlas");
        saved_atlas.assign(atlas, atlas + atlas_bytes);
      }
      output["atlas_file"] = atlas_file;
      std::ofstream mesh(std::string(name) + ".json");
      mesh << output;
      mesh.close();
      if (!mesh) throw std::runtime_error("Unable to persist capture mesh");
      ++capture_count;
    };
    capture_failure = [&]() {
      // A failing assertion must remain diagnosable even in the lightweight mode.
      if (!ImGui::GetCurrentContext()->WithinFrameScope && ImGui::GetDrawData() != nullptr) {
        capture("failure", nullptr, false);
      } else {
        std::fputs("Capture unavailable during active frame; existing captures and assertion trace retained\n", stderr);
      }
    };

    if (std::getenv("NR_NEXUS_UI_SNAPSHOTS") != nullptr) {
#include "update_ui_cases.hpp"
#include "ui_snapshot_cases.hpp"
    }
    if (std::getenv("NR_NEXUS_MONITOR_PERFORMANCE") != nullptr) {
      RunMonitorPerformanceCases(check);
      ImGui::DestroyContext();
      return 0;
    }

    frame();
    frame();
    if (std::getenv("NR_NEXUS_PROFILE_MENU_COST") != nullptr) {
      namespace profile = runtime::profile_ui;
      const auto deadline = GetTickCount64() + 10000;
      while (profile::Busy()) {
        profile::Tick();
        check(GetTickCount64() < deadline, "profile cost fixture initialization timed out");
        Sleep(1);
      }
      const auto measure = [&](const char* label, const auto& action) {
        for (int warmup = 0; warmup < 8; ++warmup) action();
        const auto start = std::chrono::steady_clock::now();
        for (int sample = 0; sample < 120; ++sample) action();
        std::printf("profile menu CPU %s mean_us=%.3f; synthetic, excludes game/GPU\n", label,
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 120.0);
      };
      runtime::monitor_requested = false;
      measure("Home_FG_off", [&] { frame(); });
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOn;
      runtime::native_fg_public_off = false;
      runtime::native_fg_owns = true;
      measure("Home_FG_on", [&] { frame(); });
      measure("six_slot_validation", [&] {
        for (int index = 0; index < 6; ++index) {
          std::string error;
          profile::SlotAvailable(index, &error);
        }
      });
      runtime::monitor_requested = true;
      runtime::monitor_keep_visible = true;
      runtime::hud_overlay_open = false;
      independent_hud_fixture = true;
      measure("F11_only", [&] { frame(); });
      std::printf("PASS profile menu CPU investigation; checks=%u\n", checks);
      ImGui::DestroyContext();
      return 0;
    }
    if (adaptive_only) {
      {
        namespace adaptive = renodx::addons::dlss5::adaptive_resolution;
        const auto saved_api = runtime::stage_source_api.exchange(renodx::addons::dlss5::capability::Api::VULKAN);
        auto* const saved_output_owner = runtime::monitor_runtime.exchange(nullptr);
        const bool saved_adaptive_enabled = runtime::nr_adaptive_enabled.exchange(true);
        const ui::MonitorInputs resolution_view;
        resolution_observed_fixture = &resolution_view;
        frame();
        resolution_observed_fixture = nullptr;
        const bool kept_adaptive_enabled = runtime::nr_adaptive_enabled.exchange(saved_adaptive_enabled);
        runtime::monitor_runtime = saved_output_owner;
        runtime::stage_source_api = saved_api;
        check(kept_adaptive_enabled && std::ranges::any_of(rendered_text, [](const TextItem& item) {
          return item.text == ui::Tr(adaptive::ReasonText(adaptive::Reason::UNSUPPORTED));
        }) && std::ranges::none_of(rendered_text, [](const TextItem& item) {
          return item.text == ui::Tr(adaptive::ReasonText(adaptive::Reason::COLLECTING));
        }), "Vulkan without an output scope keeps adaptive enabled and shows unsupported sizing in the resolution panel");
      }
#include "adaptive_ui_cases.hpp"
      std::printf("PASS adaptive UI interaction cases; checks=%u\n", checks);
      ImGui::DestroyContext();
      return 0;
    }
    if (std::getenv("NR_NEXUS_STAGE_SWITCH_UI_ONLY") != nullptr) {
      namespace profile = runtime::profile_ui;
      namespace edit = runtime::stage_edit;
      namespace xefg = renodx::addons::dlss5::fg::xefg;
      configuration_fixture::use_cache = true;
      for (const runtime::SettingGroup& group : runtime::kSettingSections) {
        for (const auto* setting : group) {
          setting->Persist();
        }
      }
      runtime::enabled = true;
      runtime::hooks_enabled = true;
      runtime::shutting_down = false;
      runtime::d3d12_present_seen = true;
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kUnknown;
      runtime::native_fg_public_off = false;
      runtime::native_fg_owns = false;
      runtime::auto_fg_fallback_active = false;
      runtime::experimental_present_chain = false;
      runtime::experimental_native_prefg_resolution = false;
      runtime::stage_source_rr = false;
      runtime::present_unusable = false;
      runtime::kSetPresentBlockHudless.Store(1.f);
      runtime::kSetPresentBlockHudless.Persist();
      xefg::internal::stopped = false;
      xefg::internal::owns_stream = true;
      xefg::internal::requested = runtime::fg_service::Requested;
      runtime::last_input_width = 2560;
      runtime::last_input_height = 1440;
      runtime::last_output_width = 3840;
      runtime::last_output_height = 2160;
      for (auto& observed : runtime::stage_telemetry) {
        observed = {};
      }
      runtime::stage_telemetry[1].width = 3840;
      runtime::stage_telemetry[1].height = 2160;
      auto fixture = profile::Snapshot(true);
      fixture.update({{"NRHookPoint", 0u}, {"NRPasses", 2u}, {"NRPass2Stage", 2u},
                      {"NRPreset", 1u}, {"NRPass2Preset", 2u}, {"NRFollowInputRes", false},
                      {"NRResolutionScale", 1.f}, {"NRPass2ResolutionMode", 2u}, {"NRPass2ResolutionScale", 1.f},
                      {"NRAdaptiveEnabled", true}, {"NRAdaptiveTargetFPS", 108.f}, {"NRAdaptiveMinScale", .33f},
                      {"NRControlMaskEnabled", false}, {"NRControlMaskMotionEnabled", false}});
      std::string error;
      const bool applied = profile::ApplySnapshot(fixture, &error);
      if (!applied) {
        std::fprintf(stderr, "R2 fixture rejection: %s\n", error.c_str());
      }
      check(applied, "R2 synthetic configuration applies with XeFG SDK enabled");
      const auto baseline = profile::Snapshot();
      const auto record = [&](const std::string& step) {
        const auto& context = *ImGui::GetCurrentContext();
        const auto* modal = ImGui::FindWindowByName("###nr_stage_change");
        Json popups = Json::array();
        for (const auto& popup : context.OpenPopupStack) {
          popups.push_back({{"id", popup.PopupId}, {"window", popup.Window == nullptr ? "" : popup.Window->Name}});
        }
        bool modal_rendered = false;
        for (const auto* draw_list : ImGui::GetDrawData()->CmdLists) {
          if (modal != nullptr && draw_list == modal->DrawList) {
            modal_rendered = true;
          }
        }
        const Json observed{{"step", step}, {"hook", runtime::hook_point.load()}, {"pass2_stage", runtime::pass_stage[0].load()},
                            {"pending", edit::pending}, {"confirmation_required", edit::confirmation_required},
                            {"error", edit::error}, {"writes", configuration_writes}, {"cache_hook", configuration_fixture::cache.at({runtime::kConfigSection, "NRHookPoint"})},
                            {"profile_loaded", profile::loaded}, {"differences", Json::diff(baseline, profile::Snapshot())},
                            {"frame", context.FrameCount}, {"language", runtime::ui_language_choice.load()},
                            {"mouse", {{"x", io.MousePos.x}, {"y", io.MousePos.y}, {"down", io.MouseDown[0]},
                                       {"clicked", io.MouseClicked[0]}, {"released", io.MouseReleased[0]},
                                       {"active_id", context.ActiveId}, {"hovered_id", context.HoveredId}}},
                            {"open_popups", popups}, {"begin_popup_depth", context.BeginPopupStack.Size},
                            {"modal", {{"id", modal == nullptr ? 0 : modal->ID}, {"popup_id", modal == nullptr ? 0 : modal->PopupId},
                                       {"name", modal == nullptr ? "" : modal->Name}, {"active", modal != nullptr && modal->Active},
                                       {"rendered", modal_rendered}}}};
        std::ofstream("stage-switch-actions.jsonl", std::ios::app) << observed.dump() << '\n';
      };
      const auto cancel_preview = [&](const std::string& step) {
        const auto button = find("cancel_stage_change");
        const auto* modal = ImGui::FindWindowByName("###nr_stage_change");
        check(modal != nullptr && modal->Active && button.window == modal && edit::pending,
              "the real Cancel button belongs to the active pending confirmation modal");
        const ImGuiID popup_id = modal->PopupId;
        const auto writes_before = configuration_writes;
        const auto center = button.rect.GetCenter();
        const auto delta_time = io.DeltaTime;
        io.DeltaTime = .02f;
        io.AddMousePosEvent(center.x, center.y);
        frame();
        record(step + "_hover");
        io.AddMouseButtonEvent(0, true);
        for (int held_frame = 0; held_frame < 6; ++held_frame) {
          frame();
          record(step + "_down_" + std::to_string(held_frame));
          check(io.MouseDown[0] && edit::pending && modal->Active
                    && ImGui::GetCurrentContext()->ActiveId == button.id,
                "a 120 ms real MouseDown holds Cancel without activating its release action");
        }
        io.AddMouseButtonEvent(0, false);
        frame();
        record(step + "_up");
        check(io.MouseReleased[0] && !edit::pending && !edit::confirmation_required
                  && profile::Snapshot() == baseline && configuration_writes == writes_before,
              "real Cancel release clears only the preview and leaves every setting and cache write intact");
        for (int settled_frame = 0; settled_frame < 4; ++settled_frame) {
          frame();
          record(step + "_settled_" + std::to_string(settled_frame));
          bool popup_open = false;
          for (const auto& popup : ImGui::GetCurrentContext()->OpenPopupStack) {
            if (popup.PopupId == popup_id) {
              popup_open = true;
            }
          }
          bool modal_rendered = false;
          for (const auto* draw_list : ImGui::GetDrawData()->CmdLists) {
            if (draw_list == modal->DrawList) {
              modal_rendered = true;
            }
          }
          check(!popup_open && !modal->Active && !modal_rendered
                    && ImGui::GetCurrentContext()->BeginPopupStack.empty()
                    && !edit::pending && profile::Snapshot() == baseline && configuration_writes == writes_before,
                "after Cancel the proposal stays absent from popup stacks, active windows and rendered draw lists");
        }
        io.DeltaTime = delta_time;
      };
      record("baseline");
      check(xefg::Enabled() && !xefg::OwnsStream(),
            "XeFG SDK enabled is distinct from NR owning its stream while the root is Upscaled");
      const auto render = runtime::ProposedStageValues(runtime::kSetHookPoint, 1.f);
      const auto present = runtime::ProposedStageValues(runtime::kSetHookPoint, 2.f);
      check(render == Json{{"NRHookPoint", 1u}} && runtime::CanChooseSetting(runtime::kSetHookPoint, 1.f, &error),
            "R2 Render choice is eligible and retains the explicit Upscaled second pass");
      check(present == Json{{"NRHookPoint", 2u}, {"NRPass2Stage", 3u}}
                && runtime::CanChooseSetting(runtime::kSetHookPoint, 2.f, &error),
            "R2 Present choice is eligible after proposing both stages at matched fixed 100 percent");
      check(edit::Prepare(runtime::kSetHookPoint, 1.f) && !edit::confirmation_required,
            "R2 Render requires no collateral-stage confirmation");
      edit::Cancel();
      check(edit::Prepare(runtime::kSetHookPoint, 2.f) && edit::confirmation_required,
            "R2 Present requires confirmation for the repaired explicit second stage");
      edit::Cancel();
      runtime::ui_language_choice = 1;
      runtime::ui_classic_layout = false;
      runtime::ui_menu_page = 0;
      panel_height = 2400.f;
      io.DisplaySize = ImVec2(panel_width, panel_height);
      frame(); frame();
      check(!find("Render").disabled && !find("Present").disabled, "both R2 stage buttons are enabled in the real menu");
      const auto no_input_writes = configuration_writes;
      hover(find("Render"), ui::text::kHookRenderTip, nullptr);
      check(profile::Snapshot() == baseline && configuration_writes == no_input_writes && !edit::pending,
            "ordinary enabled tooltip without an activation does not submit a stage edit");
      WritePrivateProfileStringA(nullptr, nullptr, nullptr, ".\\ReShade.ini");
      const auto disk_bytes = []() {
        std::ifstream input("ReShade.ini", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
      };
      const auto disk_before = disk_bytes();
      const HANDLE disk_lock = CreateFileA("ReShade.ini", GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
      check(disk_lock != INVALID_HANDLE_VALUE, "targeted test holds a read-share guard on its own synthetic INI");
      const HANDLE disk_writer = CreateFileA("ReShade.ini", GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
      const DWORD disk_error = GetLastError();
      if (disk_writer != INVALID_HANDLE_VALUE) {
        CloseHandle(disk_writer);
      }
      check(disk_writer == INVALID_HANDLE_VALUE && disk_error == ERROR_SHARING_VIOLATION,
            "the synthetic guard really denies physical write access");
      const auto generation = runtime::configuration_generation.load();
      click(find("Render"));
      record("render_committed");
      auto expected = baseline;
      expected.update(render);
      check(profile::Snapshot() == expected && runtime::configuration_generation.load() == generation + 1
                && !edit::pending && edit::error.empty() && disk_bytes() == disk_before,
            "real Render click commits through the cache while physical INI writes are blocked");
      click(find("Upscaled"));
      record("upscaled_returned");
      check(profile::Snapshot() == baseline, "real Upscaled click returns to the exact baseline");
      const auto preview_writes = configuration_writes;
      click(find("Present"));
      record("present_preview");
      check(edit::pending && edit::confirmation_required && profile::Snapshot() == baseline
                && configuration_writes == preview_writes,
            "real Present click opens confirmation before any API cache write");
      frame(); frame();
      check(profile::Snapshot() == baseline && configuration_writes == preview_writes,
            "an unconfirmed Present preview cannot change the runtime or configuration cache");
      cancel_preview("present_cancel");
      record("present_cancelled");
      check(!edit::pending && profile::Snapshot() == baseline, "real Cancel preserves the R2 stage chain");
      runtime::ui_language_choice = 14;
      frame(); frame();
      click(find(ui::Tr("Present")));
      record("present_preview_zh");
      cancel_preview("present_cancel_zh");
      runtime::ui_language_choice = 1;
      frame(); frame();
      configuration_fixture::dropped_key = "NRHookPoint";
      check(edit::Prepare(runtime::kSetHookPoint, 1.f) && !edit::Confirm() && !edit::error.empty()
                && profile::Snapshot() == baseline,
            "direct controller rejection retains the API cache-write failure reason before drawing");
      const auto failed_render_error = edit::error;
      record("controller_render_cache_write_rejected");
      edit::Cancel();
      const auto failed_direct_writes = configuration_writes;
      click(find("Render"));
      record("render_cache_write_dropped");
      check(!edit::pending && profile::Snapshot() == baseline && configuration_writes > failed_direct_writes,
            "a real Render activation attempts the rejected cache write and preserves the runtime chain");
      const auto post_draw_error = edit::error;
      const auto error_visible = [&](const std::string& message) {
        for (const auto& text : rendered_text) {
          if (text.text != ui::Tr(message.c_str()) || text.window == nullptr) continue;
          const auto& clip = text.window->InnerClipRect;
          if (text.rect.Min.x >= clip.Min.x - 1.f && text.rect.Max.x <= clip.Max.x + 1.f
              && text.rect.Min.y >= clip.Min.y - 1.f && text.rect.Max.y <= clip.Max.y + 1.f
              && text.rect.Min.x >= 0.f && text.rect.Max.x <= panel_width
              && text.rect.Min.y >= 0.f && text.rect.Max.y <= panel_height) return true;
        }
        return false;
      };
      for (int stable_frame = 0; stable_frame < 4; ++stable_frame) {
        frame();
        check(edit::error == failed_render_error && error_visible(failed_render_error)
                  && profile::Snapshot() == baseline && !edit::pending,
              "direct rejection remains visible across ordinary no-modal frames");
      }
      capture("stage-direct-error-en");
      runtime::ui_language_choice = 14;
      frame(); frame();
      check(edit::error == failed_render_error && error_visible(failed_render_error),
            "the retained direct rejection is translated and fully inside the Chinese menu clip");
      capture("stage-direct-error-zh");
      runtime::ui_language_choice = 1;
      frame(); frame();
      const auto failed_preview_writes = configuration_writes;
      click(find("Present"));
      record("present_preview_with_dropped_write");
      check(edit::pending && edit::confirmation_required && profile::Snapshot() == baseline
                && configuration_writes == failed_preview_writes && edit::error.empty()
                && !error_visible(failed_render_error),
            "a new Present request clears the old error and opens its pre-write confirmation modal");
      click(find("confirm_stage_change"));
      record("present_confirm_with_dropped_write");
      check(edit::pending && !edit::error.empty() && profile::Snapshot() == baseline,
            "failed confirmed Present keeps its preview open and rolls the entire cache batch back");
      const auto failed_present_error = edit::error;
      for (int stable_frame = 0; stable_frame < 3; ++stable_frame) {
        frame();
        check(edit::pending && edit::error == failed_present_error && error_visible(failed_present_error)
                  && profile::Snapshot() == baseline,
              "Present's rejected confirmation remains visible inside its active modal");
      }
      auto* error_modal = ImGui::FindWindowByName("###nr_stage_change");
      check(error_modal != nullptr && error_modal->Pos.x >= 0.f && error_modal->Pos.y >= 0.f
                && error_modal->Pos.x + error_modal->Size.x <= panel_width
                && error_modal->Pos.y + error_modal->Size.y <= panel_height,
            "the complete rejected confirmation fits inside the recorded capture canvas");
      capture("stage-confirm-error-en");
      const auto dismiss_writes = configuration_writes;
      cancel_preview("rejected_present_cancel");
      check(!edit::pending && edit::error.empty() && profile::Snapshot() == baseline
                && configuration_writes == dismiss_writes,
            "real Cancel clears a rejected Present preview without changing settings");
      click(find("Present"));
      io.AddKeyEvent(ImGuiKey_Escape, true);
      frame();
      io.AddKeyEvent(ImGuiKey_Escape, false);
      frame(); frame();
      check(!edit::pending && edit::error.empty() && profile::Snapshot() == baseline
                && configuration_writes == dismiss_writes,
            "Escape dismisses Present confirmation without committing or retaining a stale error");
      click(find("Present"));
      auto* modal = ImGui::FindWindowByName("###nr_stage_change");
      check(modal != nullptr && items.contains(modal->GetID("#CLOSE")), "the real confirmation title bar exposes its close button");
      auto close = items.at(modal->GetID("#CLOSE"));
      // The title bar is outside the body clip; retain its item across frames
      // without asking the content-scrolling click helper to move the window.
      close.window = nullptr;
      click(close);
      record("present_title_closed");
      check(!edit::pending && edit::error.empty() && profile::Snapshot() == baseline
                && configuration_writes == dismiss_writes,
            "the title-bar close button cancels the preview and leaves saved stages intact");
      click(find("Present"));
      click(find("confirm_stage_change"));
      check(edit::pending && edit::error == failed_present_error && profile::Snapshot() == baseline,
            "the unchanged API rejection remains enforced after dismissing and reopening confirmation");
      configuration_fixture::dropped_key.clear();
      click(find("confirm_stage_change"));
      record("present_confirm_retried");
      expected = baseline;
      expected.update(present);
      check(!edit::pending && profile::Snapshot() == expected && runtime::QueryConfigurationCapability().CanSubmit()
                && xefg::OwnsStream() && runtime::present_block_hudless.load() && disk_bytes() == disk_before
                && edit::error.empty() && !error_visible(failed_present_error),
            "retrying confirmation commits both Present stages and preserves every unrelated R2 setting");
      CloseHandle(disk_lock);
      Json receipt{{"scope", "CPU real ImGui, independent ReShade cache contract model and synthetic runtime evidence"},
                   {"input", "real ImGui MouseDown held for six 20 ms frames, then MouseUp and four subsequent frames"},
                   {"viewport", {{"width", io.DisplaySize.x}, {"height", io.DisplaySize.y}, {"capture_matches_viewport", true}}},
                   {"render", {{"eligible", true}, {"changes", render}, {"confirmation_required", false}}},
                   {"present", {{"eligible", true}, {"changes", present}, {"confirmation_required", true}}},
                   {"physical_guard", {{"write_open_error", disk_error}, {"disk_unchanged", true}, {"cache_runtime_commit", true}}},
                   {"api_write_failure", {{"injected_key", "NRHookPoint"}, {"render_error", failed_render_error},
                                           {"present_modal_still_opened", true}, {"present_error", failed_present_error}}},
                   {"error_lifecycle", {{"status", "preserved_and_visible"}, {"pre_draw_error", failed_render_error},
                                         {"post_draw_error", post_draw_error}, {"direct_visible_frames", 4}, {"modal_visible_frames", 3},
                                         {"new_request_clears_old_error", true}, {"success_clears_error", true},
                                         {"cancel_escape_title_close", "passed"}}},
                   {"cancel_popup_lifecycle", {{"status", "passed"}, {"languages", {"en-US", "zh-CN"}},
                                                {"held_ms", 120}, {"subsequent_frames", 4},
                                                {"assertions", {"preview cleared", "settings unchanged", "cache writes unchanged",
                                                                "popup stack closed", "modal inactive", "draw list absent"}}}},
                   {"actual_execution", "not run; fixture does not prove game API, GPU or visual behavior"}};
      std::ofstream("stage-switch-receipt.json") << receipt.dump(2);
      std::printf("PASS R2 stage-switch UI/cache and visible error lifecycle cases; checks=%u\n", checks);
      configuration_fixture::use_cache = false;
      configuration_fixture::cache.clear();
      ImGui::DestroyContext();
      return 0;
    }
    const char* stage_reentry_only = std::getenv("NR_NEXUS_STAGE_REENTRY_UI_ONLY");
    {
      namespace profile = runtime::profile_ui;
      namespace edit = runtime::stage_edit;
      const auto saved = profile::Snapshot();
      const auto saved_page = runtime::ui_menu_page;
      const auto saved_pass = runtime::ui_selected_pass;
      const auto saved_height = panel_height;
      panel_height = 2400.f;
      const auto ini_bytes = [&]() {
        WritePrivateProfileStringA(nullptr, nullptr, nullptr, ".\\ReShade.ini");
        std::ifstream input("ReShade.ini", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
      };
      for (const auto& [target, hook] : {std::pair{"Present", 2u}, {"Upscaled", 0u}}) {
        if (stage_reentry_only != nullptr && std::string_view(stage_reentry_only) != "all"
            && std::string_view(stage_reentry_only) != target) continue;
        auto fixture = saved;
        fixture.update({{"NRPasses", 2u}, {"NRHookPoint", 1u}, {"NRPass2Stage", 1u},
                        {"NRPass3Stage", 2u}, {"NRPass4Stage", 3u}, {"NRPass2Preset", 1u},
                        {"NRPass2Intensity", .625f}, {"NRPass2ResolutionMode", 0u},
                        {"NRPass2ResolutionScale", .58f}});
        std::string error;
        check(profile::ApplySnapshot(fixture, &error), "stage reentry starts from a supported double Render chain");
        runtime::ui_menu_page = 1;
        runtime::ui_selected_pass = 0;
        frame(); frame();
        click(find("1"));
        check(runtime::stack_passes.load() == 1 && runtime::pass_stage[0].load() == 1,
              "real single-pass click preserves the dormant explicit Render stage");
        click(find("Quality"));
        click(find(target));
        check(runtime::hook_point.load() == hook && runtime::pass_stage[0].load() == 1 && !edit::pending,
              "single-pass root edits preserve dormant stage settings without a collateral preview");
        click(find("Multi-Pass"));
        const auto single = profile::Snapshot();
        const auto ini = ini_bytes();
        const auto write_count = configuration_writes;
        const auto reason = runtime::FormatConfigurationCapabilityError({{"NRPasses", 2u}},
            runtime::QueryConfigurationCapability({{"NRPasses", 2u}}));
        std::printf("stage reentry target=%s count=%u root=%u stored_p2=%u two_pass_disabled=%u reason=%s\n",
            target, runtime::stack_passes.load(), runtime::hook_point.load(), runtime::pass_stage[0].load(),
            find("2").disabled, reason.c_str());
        if (find("2").disabled) {
          hover(find("2"), "A later pass cannot run at an earlier stage", nullptr);
        }
        check(!find("2").disabled, "reactivating a dormant earlier stage offers an execution-chain preview");
        click(find("2"));
        check(edit::pending && edit::confirmation_required && profile::Snapshot() == single
                  && ini_bytes() == ini && configuration_writes == write_count,
              "real two-pass click previews count and repaired stage without publishing or persisting");
        click(find("cancel_stage_change"));
        check(!edit::pending && profile::Snapshot() == single && ini_bytes() == ini
                  && configuration_writes == write_count,
              "cancelling pass reentry preserves every active and dormant setting and exact persistence");
        for (int settled_frame = 0; settled_frame < 4; ++settled_frame) {
          frame();
          const auto* modal = ImGui::FindWindowByName("###nr_stage_change");
          check(modal != nullptr && !modal->Active && ImGui::GetCurrentContext()->OpenPopupStack.empty()
                    && ImGui::GetCurrentContext()->BeginPopupStack.empty() && !edit::pending
                    && profile::Snapshot() == single && ini_bytes() == ini && configuration_writes == write_count,
                "cancelled pass reentry leaves no active modal or popup in subsequent frames");
        }
        click(find("2"));
        click(find("confirm_stage_change"));
        auto expected = single;
        expected.update({{"NRPasses", 2u}, {"NRPass2Stage", hook == 2u ? 3u : 2u}});
        check(!edit::pending && profile::Snapshot() == expected && runtime::QueryConfigurationCapability().CanSubmit(),
              "confirmed pass reentry changes only count and the incompatible newly active stage");
        check(runtime::preset_ui::Undo(&error, &edit::undo) && profile::Snapshot() == single,
              "existing transaction Undo restores the single pass and its original dormant stage");
        edit::Cancel();
        edit::notice.clear();
        edit::undo.clear();
        auto inherited = single;
        inherited["NRPass2Stage"] = 0u;
        check(profile::ApplySnapshot(inherited, &error), "inherited dormant-stage fixture applies");
        frame(); frame();
        click(find("2"));
        auto inherited_pair = inherited;
        inherited_pair["NRPasses"] = 2u;
        check(!edit::pending && profile::Snapshot() == inherited_pair
                  && runtime::QueryConfigurationCapability().CanSubmit(),
              "reactivating an inherited compatible tail changes only pass count without confirmation");
      }
      for (const auto& [key, value] : saved.items()) {
        if (const auto* setting = runtime::preset_ui::FindSetting(key)) {
          setting->Store(value.is_boolean() ? (value.get<bool>() ? 1.f : 0.f) : value.get<float>());
        }
      }
      runtime::ui_menu_page = saved_page;
      runtime::ui_selected_pass = saved_pass;
      panel_height = saved_height;
      profile::observed_snapshot = profile::Snapshot();
      frame(); frame();
    }
    if (stage_reentry_only != nullptr) {
      std::printf("PASS stage reentry UI interaction cases; checks=%u\n", checks);
      ImGui::DestroyContext();
      return 0;
    }
    RunMonitorSessionCases(check, [&](const ui::MonitorInputs& inputs) {
      const auto* saved_fixture = monitor_fixture;
      const auto saved_state = synthetic_monitor_state;
      const auto saved_flush = runtime::flush_profile_storage;
      monitor_fixture = &inputs;
      synthetic_monitor_state.open = true;
      synthetic_monitor_state.detailed = true;
      try {
        frame();
        if (inputs.card.fg_submitted_frames && inputs.card.frame_gen_multiplier > 1) {
          check(std::ranges::any_of(rendered_text, [](const auto& item) {
            return item.text == ui::Tr("NR submitted before FG");
          }) && std::ranges::any_of(rendered_text, [&](const auto& item) {
            return item.text.find(std::to_string(inputs.card.frame_gen_multiplier) + "x") != std::string::npos;
          }), "real status/monitor widgets preserve selected before-FG title and multiplier");
        }
      } catch (...) {
        monitor_fixture = saved_fixture;
        synthetic_monitor_state = saved_state;
        runtime::flush_profile_storage = saved_flush;
        throw;
      }
      monitor_fixture = saved_fixture;
      synthetic_monitor_state = saved_state;
      runtime::flush_profile_storage = saved_flush;
    });
    if (std::getenv("NR_NEXUS_MONITOR_SESSION_ONLY") != nullptr) {
      ui::MonitorInputs resolution_view;
      resolution_view.pass_count = 1;
      resolution_observed_fixture = &resolution_view;
      for (const int language : {0, 13}) {
        ui::SelectLanguage(language);
        for (const float width : {480.f, 1000.f}) {
          panel_width = width;
          runtime::nr_adaptive_enabled = false;
          resolution_view.passes[0].execution_confirmed = true;
          resolution_view.passes[0].actual_size = "1715 x 965 (67%)";
          frame(); frame();
          check(rendered_text.size() == 1 && rendered_text[0].text.find("1715 x 965") != std::string::npos,
                "manual mode displays only completed actual dimensions");
          resolution_view.passes[0].execution_confirmed = false;
          frame(); frame();
          check(rendered_text.size() == 1 && rendered_text[0].text.find(ui::Tr("Pending confirmation")) != std::string::npos,
                "unknown actual dimensions remain pending without an estimated row");
        }
      }
      std::printf("PASS production monitor session evidence cases; checks=%u\n", checks);
      ImGui::DestroyContext();
      return 0;
    }
    if (std::getenv("NR_NEXUS_UX_REPRO") != nullptr) {
      namespace profile = runtime::profile_ui;
      const auto deadline = GetTickCount64() + 10000;
      while (profile::Busy()) {
        profile::Tick();
        check(GetTickCount64() < deadline, "profile initialization timed out in UX repro");
        Sleep(1);
      }
      runtime::ui_language_choice = 14;
      runtime::ui_menu_page = 0;
      panel_width = 650.f;
      panel_height = 1400.f;
      io.DisplaySize = ImVec2(panel_width, panel_height);
      profile::active = 0;
      profile::state.slots[0].overrides["NRIntensity"] = 0.625f;
      frame(); frame();
      const auto lite_center = find(ui::Tr("NR Lite")).rect.GetCenter();
      io.AddMousePosEvent(lite_center.x, lite_center.y); frame();
      io.AddMouseButtonEvent(1, true); frame();
      io.AddMouseButtonEvent(1, false); frame(); frame();
      click(find("restore_profile"));
      capture("ux-restore-repro");
      bool found = false;
      for (const auto* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && (window->Flags & ImGuiWindowFlags_Popup) != 0
            && (window->Flags & ImGuiWindowFlags_Tooltip) == 0) {
          found = true;
          std::printf("restore confirmation width=%.1f height=%.1f font=%.1f\n", window->Size.x, window->Size.y, font_size);
          check(window->Size.x >= font_size * 14.f && window->Size.y < panel_height * 0.6f,
                "restore confirmation collapses into a vertical text strip");
        }
      }
      check(found, "restore confirmation was not opened");
      ImGui::DestroyContext();
      return 0;
    }
    for (const auto& theme : ui::kThemes) {
      const auto previous = ui::CurrentThemeId();
      runtime::StoreUiTheme(theme.id);
      check(ui::CurrentThemeId() == previous, "theme persistence changed visual state outside the overlay frame");
      frame();
      check(ui::CurrentThemeId() == theme.id, "overlay did not apply the saved theme on the next frame");
      clipped_callback = true;
      frame();
      clipped_callback = false;
    }
    runtime::StoreUiTheme(ui::ThemeId::CYBER_NEON);
    frame();
    runtime::ui_menu_page = 3;
    panel_width = 1400.f;
    frame();
    frame();
    click(find("Interface & notifications"));
    for (const auto& theme : ui::kThemes) {
      click(find(theme.name));
      check(runtime::ui_theme_choice.load() == theme.id && ui::CurrentThemeId() == theme.id,
            "clicking the visible theme name did not apply its palette");
      char stored[64]{};
      GetPrivateProfileStringA(runtime::kConfigSection, "UiTheme", "missing", stored, sizeof(stored), ".\\ReShade.ini");
      check(std::string(stored) == theme.slug, "theme selection click did not save its slug");
    }
    click(find(ui::text::kRestoreTheme));
    check(runtime::ui_theme_choice.load() == ui::ThemeId::CYBER_NEON
              && ui::CurrentThemeId() == ui::ThemeId::CYBER_NEON,
          "theme reset did not restore Cyber Neon");
    runtime::ui_menu_page = 0;
    panel_width = 1000.f;
    frame();
    const ui::StatusCard normal_card{.tone = ui::CardTone::kGood, .title = "Normal synthetic state", .body = "Normal synthetic detail"};
    frame(&normal_card);
    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
      check(!window->Active || std::strstr(window->Name, "##nr_status_card") == nullptr,
            "normal Diagnostics still duplicates the large status card");
    }
    const ui::StatusCard warning_card{.tone = ui::CardTone::kWarn, .title = "Synthetic fault", .body = "Synthetic fault details retained", .fix = {"Synthetic repair step"}, .fix_count = 1};
    frame(&warning_card);
    check(std::ranges::any_of(rendered_text, [](const TextItem& item) { return item.text == "Synthetic fault details retained"; }),
          "diagnostic deduplication discarded fault details");
    frame();
    frame();
    for (int page = 0; page < static_cast<int>(ui::independent_fg_panel::kPageOrder.size()); ++page) {
      const int page_id = static_cast<int>(ui::independent_fg_panel::PageAt(page));
      click(find(ui::text::kMenuPages[page]));
      check(runtime::ui_menu_page == page_id, "stable category navigation failed");
      const Item expand = find("expand_all");
      const Item collapse = find("collapse_all");
      check(std::abs(expand.rect.Min.y - collapse.rect.Min.y) <= 0.5f,
            "page tools share one row");
      Item last = collapse;
      if (page_id != static_cast<int>(ui::independent_fg_panel::Page::DIAGNOSTICS)) {
        last = find("reset_page");
        check(std::abs(last.rect.Min.y - collapse.rect.Min.y) <= 0.5f, "page reset shares the fold toolbar row");
        click(last);
        check(!find("cancel_page_reset").disabled, "each editable page has an accessible reset confirmation");
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frame();
        check(!runtime::profile_ui::Resetting(), "Escape started a page reset");
        click(find("reset_page"));
        click(find("cancel_page_reset"));
      } else {
        check(std::ranges::none_of(items, [](const auto& entry) { return entry.second.label.ends_with("###reset_page"); }),
              "Diagnostics has no page reset command");
      }
      const auto* window = last.window;
      check(std::abs(last.rect.Max.x - (window->WorkRect.Max.x - ImGui::GetStyle().ScrollbarSize)) <= 1.f,
            "all page tools align to the right scroller content edge");
    }
    runtime::ui_menu_page = 0;
    frame();
    Item status_entry;
    bool status_found = false;
    for (const auto& [id, item] : items) {
      if (item.label.find("###status_details") != std::string::npos) {
        status_entry = item;
        status_found = true;
      }
    }
    check(status_found, "status navigation entry missing");
    click(status_entry);
    check(runtime::ui_menu_page == 0 && !find("status_open_diagnostics").disabled,
          "nonmodal monitor preserves the page and exposes diagnostics");
    {
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      check(monitor != nullptr && monitor->Active
            && (monitor->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_Modal)) == 0,
            "runtime monitor is an independent nonmodal window");
      const Item enable_control = find("##nr_enable");
      check(!enable_control.disabled, "opening monitor keeps main controls enabled");
      const bool previous_enabled = runtime::enabled.load();
      click(enable_control);
      check(runtime::enabled.load() != previous_enabled && monitor->Active,
            "main NR switch remains interactive while monitor stays open");
      click(find("##nr_enable"));
      check(runtime::enabled.load() == previous_enabled && monitor->Active,
            "main switch can be restored without closing the monitor");
      click(find("status_close"));
      frame();
      check(!monitor->Active, "explicit close stops monitor submission");
      click(find("status_details"));
      check(monitor->Active, "summary entry reopens the nonmodal monitor");
    }
    {
      namespace timers = renodx::addons::dlss5::gpu_timers;
      if (!runtime::ui_runtime_monitor_state.detailed) click(find("monitor_details"));
      const auto original = timers::stage_stats[1];
      const bool was_enabled = runtime::enabled.load();
      runtime::enabled = true;
      auto& sample = timers::stage_stats[1];
      sample = {};
      sample.valid = true;
      sample.state = timers::SampleState::VALID;
      sample.measured_ns = timers::NowNs();
      sample.recorded_ns = sample.measured_ns;
      sample.identity.device_session = timers::device_session;
      runtime::comparison_ui::CaptureSettings(&sample.identity);
      constexpr std::array<uintptr_t, 1> buffers{0xFC971};
      namespace rates = renodx::addons::dlss5::output_framerate;
      rates::RegisterPresentOutput(0xFC970, 0xFC999, 0xFC970, buffers);
      const auto observed_output = rates::MatchPresentOutput(0xFC970, buffers[0]);
      const auto saved_cadence = runtime::monitor_cadence;
      const auto saved_synthetic = synthetic_monitor_state;
      const auto* saved_fixture = monitor_fixture;
      runtime::monitor_cadence.owner = runtime::monitor_runtime.load();
      runtime::monitor_cadence.output = observed_output;
      runtime::monitor_cadence.epoch = runtime::monitor_history_epoch.load();
      sample.identity.display_output_generation = observed_output.generation;
      sample.samples = 1;
      sample.passes[0] = {.id = 0, .model = 1, .width = 640, .height = 360,
          .output_width = 640, .output_height = 360, .eval_us = 100,
          .state = timers::SampleState::VALID};
      runtime::monitor_snapshot.attempted_ns = 0;
      synthetic_monitor_state.open = true;
      synthetic_monitor_state.detailed = true;
      monitor_fixture = &runtime::RefreshMonitorSnapshot(true).monitor;
      frame(); frame();
      const auto measured_pass = [](const TextItem& item) {
        return item.text.find("640x360") != std::string::npos
            || item.text.find("640 x 360") != std::string::npos;
      };
      check(std::ranges::any_of(rendered_text, measured_pass), "details expose dimensions from a GPU-complete pass sample");
      sample.measured_ns -= 3'000'000'000;
      runtime::monitor_snapshot.attempted_ns = 0;
      monitor_fixture = &runtime::RefreshMonitorSnapshot(true).monitor;
      frame(); frame();
      check(std::ranges::none_of(rendered_text, measured_pass), "details reject stale pass dimensions instead of showing configured values as actual");
      sample = original;
      runtime::enabled = was_enabled;
      runtime::monitor_cadence = saved_cadence;
      synthetic_monitor_state = saved_synthetic;
      monitor_fixture = saved_fixture;
      rates::DestroyPresentOutput(0xFC970);
      frame();
    }
    click(find("status_open_diagnostics"));
    check(runtime::ui_menu_page == 2, "status details did not navigate to Diagnostics");
    if (runtime::ui_runtime_monitor_state.open) click(find("status_close"));
    click(find("Quality"));
    const bool enabled_before = runtime::enabled.load();
    click(find("##nr_enable"));
    check(runtime::enabled.load() != enabled_before, "NR switch failed");
    click(find("##nr_enable"));
    check(runtime::enabled.load() == enabled_before, "NR switch restore failed");
    const float own_intensity = runtime::kSetIntensity.Get();
    runtime::StoreUiTheme(ui::ThemeId::FLUENT_LIGHT);
    frame();
    runtime::kSetIntensity.Store(1.3f);
    check(std::none_of(rendered_text.begin(), rendered_text.end(), [](const auto& item) {
      return item.text == "Built-in effect" || item.text == "Mine";
    }), "legacy temporary effect switch remains visible");
    runtime::kSetIntensity.Store(own_intensity);
    {
      namespace profile = runtime::profile_ui;
      const auto original = profile::Snapshot();
      const auto deadline = GetTickCount64() + 10000;
      const auto settle_profiles = [&]() {
        while (profile::Busy() || profile::dirty || profile::pending_action != profile::Action::NONE) {
          profile::Tick();
          check(GetTickCount64() < deadline, "profile UI worker did not settle");
          check(!profile::save_failed, "profile UI save failed");
          Sleep(1);
        }
        frame(); frame();
      };
      settle_profiles();
      check(profile::loaded && profile::active == -1, "first profile UI load changed game association");
      click(find("NR Lite"));
      settle_profiles();
      check(profile::active == 0, "official profile button did not select the fixed Lite slot");
      runtime::kSetIntensity.Commit(0.625f);
      profile::Observe();
      profile::Schedule(true);
      settle_profiles();
      click(find("NR Balanced"));
      settle_profiles();
      click(find("NR Lite"));
      settle_profiles();
      check(profile::Snapshot()["NRIntensity"] == 0.625f, "official quick buttons lost autosaved override");
      profile::active = -1;
      profile::state.selected.clear();
      std::string error;
      check(profile::ApplySnapshot(original, &error), "restore game fixture after profile UI test");
      profile::observed_snapshot = original;
      profile::undo.available = false;
      frame(); frame();
    }
#include "profile_ux_cases.hpp"
#include "profile_menu_cases.hpp"
    const uint32_t old_hook = runtime::hook_point.load();
    const uint32_t old_multiplier = runtime::present_fg_multiplier.load();
    runtime::hook_point = runtime::kHookPresent;
    runtime::present_fg_multiplier = 4;
    runtime::native_fg_owns = true;
    const auto native_inputs = runtime::CollectCardInputs(ComputeNrVerdict(runtime::CollectFunnelInputs()), runtime::SteadyNowNs());
    check(native_inputs.frame_gen_multiplier == 0, "native FG owner reused a stale legacy Present multiplier");
    runtime::native_fg_owns = false;
    runtime::hook_point = old_hook;
    runtime::present_fg_multiplier = old_multiplier;
    hover(find("A"), ui::text::kModelATip, ui::text::kModelBTip);
    hover(find("B"), ui::text::kModelBTip, ui::text::kModelATip);

    // Main zero means Auto; changing the UI must retain legacy stored values.
    for (const auto& [label, value] : {std::pair{"A", 1.f}, {"B", 2.f}, {"Auto", 0.f}}) {
      const auto model_row = find("A").rect.Min.y;
      for (const auto& [id, item] : items) {
        if (item.label == label && std::abs(item.rect.Min.y - model_row) < 1.f) {
          const Item choice = item;
          click(choice);
          break;
        }
      }
      check(runtime::kSetPreset.Get() == value, "main segmented model selection failed");
    }
    runtime::kSetPreset.Store(3.f);
    frame();
    check(runtime::kSetPreset.Get() == 3.f, "legacy model request was rewritten by drawing");
    runtime::kSetPreset.Store(0.f);
    panel_width = 320.f;
    frame();
    frame();
    click(find("##model"));
    hover(find("B"), ui::text::kModelBTip, ui::text::kModelAutoTip);
    click(find("B"));
    check(runtime::kSetPreset.Get() == 2.f, "narrow model dropdown does not preserve B semantics");
    click(find("##model"));
    click(find("Auto"));
    check(runtime::kSetPreset.Get() == 0.f, "narrow main-model zero is not Auto");
    panel_width = 1000.f;
    frame();
    frame();

    const auto fold_open = [&](const char* label) {
      const Item item = find(label);
      return item.window->StateStorage.GetInt(item.id, 0) != 0;
    };
    runtime::kLookResult[0].max_brighten.Store(0.6f);
    click(find("expand_all"));
    check(fold_open(ui::text::kResultLimits),
          "expand all did not reach nested Quality groups");
    click(find("collapse_all"));
    frame();
    check(!fold_open(ui::text::kResultLimits),
          "changed parameters reopened a manually collapsed group");
    click(find(ui::text::kResultLimits));
    check(fold_open(ui::text::kResultLimits), "one-shot collapse prevents later manual opening");
    runtime::ui_language_choice = 3;
    frame();
    check(fold_open(ui::Tr(ui::text::kResultLimits)), "language change lost stable fold state");
    runtime::ui_language_choice = 1;
    runtime::ui_menu_page = 3;
    frame();
    click(find("collapse_all"));
    click(find("expand_all"));
    check(fold_open(ui::text::kHotkeys), "SectionHeader ignores the bulk command");
    click(find("collapse_all"));
    runtime::ui_menu_page = 0;
    frame();
    check(fold_open(ui::text::kResultLimits), "another page changed Quality fold state");
    check(runtime::kLookResult[0].max_brighten.Get() == 0.6f, "fold controls changed a parameter");
    runtime::kLookResult[0].max_brighten.Store(0.f);
    click(find("collapse_all"));

    ImGui::SetScrollY(menu_settings_window(), 0.f);
    frame();
    frame();
    const bool resolution_dropdown = std::ranges::any_of(items, [](const auto& entry) {
      return entry.second.label == "##resolution";
    });
    if (resolution_dropdown) click(find("##resolution"));
    hover(find("nr_resolution_balanced"), ui::text::kResBalancedTip, ui::text::kResQualityTip);
    click(find("nr_resolution_balanced"));
    check(!runtime::nr_follow_input_res.load() && std::abs(runtime::nr_resolution_scale.load() - 0.58f) < 0.001f,
          "resolution preset did not select its original parameter pair");
    if (resolution_dropdown) click(find("##resolution"));
    click(find("nr_resolution_follow"));
    check(runtime::nr_follow_input_res.load() && runtime::nr_resolution_scale.load() == .58f,
          "Follow input did not retain the saved scale");
    check(find("##resolution_scale").disabled, "Follow input leaves the saved scale editable");
    for (const auto& theme : ui::kThemes) {
      runtime::StoreUiTheme(theme.id);
      panel_width = 450.f;
      frame(); frame();
      for (const auto& text : rendered_text) {
        if (text.text != ui::Tr(ui::text::kResolutionSavedScale)) continue;
        for (const auto& [id, item] : items) {
          if (item.window == text.window && item.label == ui::icons::kUndo) {
            check(!item.rect.Overlaps(text.rect), "resolution reset overlaps the wrapped follow-input explanation");
          }
        }
      }
    }
    panel_width = 1000.f;
    frame(); frame();
    click(find("##resolution_scale"));
    check(runtime::nr_resolution_scale.load() == .58f, "disabled follow slider changed the saved scale");
    runtime::nr_follow_input_res = false;
    runtime::nr_resolution_scale = 0.75f;
    frame();
    check(runtime::nr_resolution_scale.load() == 0.75f, "drawing custom resolution changed its saved scale");
    check(!find("##resolution_scale").disabled, "fixed scale slider remains disabled");
    // Both editors must use the same storage without a navigation-triggered commit.
    runtime::stack_passes = 2;
    runtime::ui_selected_pass = 0;
    runtime::ui_menu_page = 1;
    const auto navigation_epoch = runtime::profile_commit_epoch.load();
    frame();
    frame();
    check(runtime::nr_resolution_scale.load() == .75f && runtime::profile_commit_epoch.load() == navigation_epoch,
          "Pass 1 navigation rewrites the shared resolution");
    check(!find("##resolution_scale").disabled, "Pass 1 does not expose the shared scale");
    runtime::nr_resolution_scale = .6705f;
    frame();
    click(find("nr_resolution_quality"));
    check(runtime::nr_resolution_scale.load() == .67f, "Pass 1 preset is not shared with Quality");
    runtime::ui_selected_pass = 1;
    runtime::pass_resolution_mode[0] = 2;
    runtime::pass_resolution_scale[0] = .58f;
    frame();
    check(find("##pass_resolution_scale").id != 0 && runtime::nr_resolution_scale.load() == .67f,
          "independent Pass 2 scale changes the base scale");
    for (int pass = 1; pass < 4; ++pass) {
      runtime::stack_passes = 4;
      runtime::ui_selected_pass = pass;
      runtime::pass_resolution_mode[pass - 1] = 2;
      frame(); frame();
      for (const auto& [label, value] : {std::pair{"100%", 1.f}, {"67%", .67f}, {"58%", .58f}, {"50%", .5f}}) {
        const Item choice = find(label);
        const float previous = runtime::pass_resolution_scale[pass - 1].load();
        click(choice);
        check(std::abs(runtime::pass_resolution_scale[pass - 1].load() - (choice.disabled ? previous : value)) < .0001f,
              "Pass 2-4 presets apply supported values and preserve blocked combinations");
      }
      runtime::pass_resolution_mode[pass - 1] = 0;
    }
    runtime::ui_selected_pass = 1;
    runtime::ui_menu_page = 0;
    frame();
    check(runtime::nr_resolution_scale.load() == .67f, "Quality does not retain the Pass 1 edit");
    const Item render_choice = find("Render");
    const Item upscaled_choice = find("Upscaled");
    const Item present_choice = find("Present");
    check(render_choice.rect.Min.x < upscaled_choice.rect.Min.x && upscaled_choice.rect.Min.x < present_choice.rect.Min.x,
          "Hook Point display order is not Render, Upscaled, Present");
    for (const auto& [label, stored] : {std::pair{"Render", 1u}, {"Upscaled", 0u}, {"Present", 2u}}) {
      click(find(label));
      if (runtime::stage_edit::pending) click(find("confirm_stage_change"));
      check(runtime::hook_point.load() == stored, "Hook Point UI changed historical storage encoding");
      click(find("nr_resolution_follow"));
      check(runtime::nr_follow_input_res.load(), "Follow input is unavailable at a supported Hook Point");
    }
    runtime::pass_resolution_mode[0] = 0;
    runtime::pass_resolution_scale[0] = 1.f;
    runtime::stack_passes = 1;
    runtime::nr_follow_input_res = false;
    runtime::nr_resolution_scale = 1.f;

    // A diagnostic shortcut must select the real Present controls, not a popup.
    runtime::hook_point = runtime::kHookPresent;
    runtime::ui_menu_page = 2;
    frame();
    frame();
    click(find(ui::text::kOpenPresentSettings));
    frame();
    frame();
    check(runtime::ui_menu_page == 0 && !runtime::ui_open_present_settings,
          "Present shortcut did not reach the Quality group");
    hover(find("Optional"), ui::text::kGuideOptional, ui::text::kGuideRequired);
    hover(find("Required"), ui::text::kGuideRequired, ui::text::kGuideNever);
    hover(find("Never"), ui::text::kGuideNever, ui::text::kGuideOptional);
    const float tooltip_panel_width = panel_width;
    const float tooltip_panel_height = panel_height;
    const ImVec2 tooltip_display_size = io.DisplaySize;
    // Keep the stage and appearance rows visible together after testing the shortcut's scroll target.
    panel_width = 1400.f;
    panel_height = 2400.f;
    io.DisplaySize = ImVec2(panel_width, panel_height);
    ImGui::SetScrollY(menu_settings_window(), 0.f);
    frame();
    frame();
    hover(find("Present"), ui::text::kHookPresentTip, ui::text::kHookRenderTip);
    hover(find("Natural"), ui::text::kStyleNaturalTip, ui::text::kStyleCinematicTip);
    click(find("Frame generation"));
    click(find("With game or OptiScaler frame generation"));
    hover(find("Every frame"), ui::text::kFgEveryTip, ui::text::kFgGameTip);
    hover(find("Game frames"), ui::text::kFgGameTip, ui::text::kFgEveryTip);
    hover(find("Stable timing"), ui::text::kFgDetectStableTip, ui::text::kFgDetectAutoTip);
    click(find("Quality"));
    const auto has_text = [&](const char* value) {
      for (const auto& text : rendered_text) {
        if (text.text == value) return true;
      }
      return false;
    };
    const auto switch_for_label = [&](const char* label) {
      const std::string translated_label = ui::Tr(label);
      const auto matches_label = [&](const std::string& displayed) {
        if (displayed == label || displayed == translated_label) return true;
        if (!displayed.ends_with("...")) return false;
        const std::string_view prefix(displayed.data(), displayed.size() - 3);
        return std::string_view(label).starts_with(prefix)
            || std::string_view(translated_label).starts_with(prefix);
      };
      for (const auto& text : rendered_text) {
        if (!matches_label(text.text)) continue;
        for (const auto& [id, item] : items) {
          if (item.label == "##value" && std::abs(item.rect.GetCenter().y - text.rect.GetCenter().y) < 5.f) return item;
        }
      }
      throw std::runtime_error(std::string("switch missing for label: ") + label);
    };
    check(!has_text(ui::text::kNetwork), "Quality still shows unavailable runtime-network readback");
    runtime::ui_menu_page = 2;
    ui::expand_all_sections = true;
    frame();
    frame();
    check(has_text(ui::text::kNetwork), "Detailed diagnostics lost the runtime-network limitation");
    runtime::ui_menu_page = 1;
    ui::expand_all_sections = false;
    frame();
    frame();
    check(!has_text(ui::text::kNetwork) && has_text(ui::text::kResolved),
          "Multi-Pass must retain resolved configuration without runtime-network readback");
    runtime::ui_menu_page = 0;
    frame();
    frame();
    runtime::look_mode = false;
    frame();
    click(find(ui::text::kResultBasic));
    check(has_text(ui::text::kResultStrength), "disabled result parameters cannot be inspected");
    check(!runtime::look_mode.load(), "inspecting result groups enabled result shaping");
    click(find(ui::text::kResultTemporal));
    check(has_text("NR temporal stabilization"), "independent detail stability is missing while look is off");
    runtime::look_mode = true;
    frame();
    check(has_text(ui::text::kResultStrength), "enabling result shaping lost its parameters");

    panel_width = tooltip_panel_width;
    panel_height = tooltip_panel_height;
    io.DisplaySize = tooltip_display_size;
    frame();
    click(find("Multi-Pass"));
    const auto chain_nodes = [&]() {
      std::vector<Item> nodes;
      for (const auto& [id, item] : items) {
        if (item.label.ends_with("###chain_pass")) nodes.push_back(item);
      }
      std::sort(nodes.begin(), nodes.end(), [](const auto& left, const auto& right) {
        if (std::abs(left.rect.Min.y - right.rect.Min.y) > 1.f) return left.rect.Min.y < right.rect.Min.y;
        return left.rect.Min.x < right.rect.Min.x;
      });
      return nodes;
    };
#include "quality_editor_cases.hpp"
#include "resolution_edit_ui_cases.hpp"
    for (unsigned count = 1; count <= 4; ++count) {
      runtime::stack_passes = count;
      frame();
      frame();
      unsigned nodes = 0;
      for (const auto& [id, item] : items) {
        if (item.label.ends_with("###chain_pass")) {
          ++nodes;
          check(item.rect.GetHeight() >= ImGui::GetTextLineHeight() * 3.f,
                "processing card reserves space for title, model and configuration state");
        }
      }
      check(nodes == count, "processing chain must include the single base pass");
      for (unsigned pass = 1; pass <= count; ++pass) {
        click(chain_nodes().at(pass - 1));
        check(runtime::ui_selected_pass == pass - 1, "chain selects the wrong editor");
      }
    }
    runtime::stack_passes = 4;
    frame();
    frame();
    const std::string chain_tip = std::string("Pass 4\n") + ui::text::kChainNote + "\n" + ui::text::kRequest + ": " + ui::text::kInheritModel
        + "\n" + (runtime::pass_follow[2].load() ? ui::text::kStyleFollows : ui::text::kStyleIndependent)
        + "\n" + (runtime::pass_look_result[2].follow.load() ? ui::text::kResultFollows : ui::text::kResultIndependent)
        + "\n" + ui::text::kModelNote + "\n" + ui::text::kChainMarkTip
        + "\n" + ui::text::kEffectiveStage + ": "
        + (runtime::RequestedStagePlan().valid
               ? renodx::addons::dlss5::stage_plan::Name(runtime::RequestedStagePlan().effective[3]) : ui::text::kStageBlocked);
    hover(chain_nodes().at(3), chain_tip.c_str(), nullptr);
    click(chain_nodes().at(1));
    check(runtime::ui_selected_pass == 1, "pass navigation failed");
    check(has_text(ui::text::kPassStage) && std::ranges::any_of(rendered_text, [](const auto& text) {
      return text.text.starts_with(std::string("P2 | ") + ui::Tr("Actual working resolution"));
    }),
          "pass editor identifies its Pass beside the current working-size or pending-confirmation line");
    check(!has_text("Recorded working sizes"), "ordinary pass editor does not repeat historical resolution evidence");
    runtime::ui_menu_page = 2;
    frame(); frame();
    click(find("##Recorded working sizes"));
    {
      const auto historical_hook = runtime::hook_point.load();
      runtime::hook_point = runtime::kHookUpscaled;
      auto& observed = runtime::stage_telemetry[1];
      const auto old_observed = observed;
      auto& sample = renodx::addons::dlss5::gpu_timers::stage_stats[1];
      const auto old_sample = sample;
      observed = {};
      observed.groups = 1;
      observed.pass_begin = 0;
      observed.pass_count = 4;
      observed.width = 1920;
      observed.height = 1080;
      observed.resolved_requests[1] = 2;
      observed.pass_resolutions[1] = {.requested_width = 1286, .requested_height = 724,
                                    .effective_width = 1286, .effective_height = 724, .model_recorded = true};
      sample = {};
      sample.valid = true;
      sample.measured_ns = runtime::SteadyNowNs();
      sample.passes[1] = {.id = 1, .model = 2, .width = 1286, .height = 724,
                         .state = renodx::addons::dlss5::gpu_timers::SampleState::VALID};
      frame();
      const char* historical = "Recent completed GPU sample: 1286x724 (historical; current settings unconfirmed).";
      check(has_text(historical) && has_text(ui::text::kResolutionCurrentPending),
            "recent GPU completion is not distinguished from current configuration");
      runtime::kSetPassResolutionScale[0].Commit(.73456f);
      frame();
      check(has_text(historical) && has_text(ui::text::kResolutionCurrentPending),
            "editing settings falsely certifies a recent historical GPU sample");
      sample.measured_ns = runtime::SteadyNowNs() - 3000000000ll;
      frame();
      check(!has_text(historical), "expired GPU sample is still shown as recent");
      observed.resolution_blocked = true;
      frame();
      check(has_text(ui::text::kStageResolutionBlocked), "same-stage size rejection is hidden");
      observed = old_observed;
      sample = old_sample;
      runtime::hook_point = historical_hook;
    }
    runtime::ui_menu_page = 1;
    frame(); frame();
    const auto saved_hook = runtime::hook_point.load();
    runtime::hook_point = runtime::kHookPresent;
    runtime::kSetPassStage[0].Commit(1.f);
    frame();
    frame();
    const std::string rejected_stage = std::string(ui::text::kStageBlocked) + ": "
        + renodx::addons::dlss5::stage_plan::ReasonText(runtime::RequestedStagePlan().reason);
    check(has_text(rejected_stage.c_str()),
          "invalid backward stage must display plan rejection and reason");
    check(runtime::kSetPassStage[0].Get() == 1.f, "rejected stage request must remain editable and saved");
    runtime::kSetPassStage[0].Commit(0.f);
    runtime::hook_point = saved_hook;
    const float saved_panel_height = panel_height;
    const ImVec2 saved_display_size = io.DisplaySize;
    panel_height = 4000.f;
    io.DisplaySize = ImVec2(panel_width, panel_height);
    frame(); frame();
    std::puts("production menu phase=region-mask inheritance");
    click(switch_for_label(ui::text::kInheritResult));
    check(!runtime::pass_look_result[0].follow.load(), "result inheritance switch failed");
    click(switch_for_label("Adjust NR's look"));
    check(runtime::pass_look_result[0].mode.load() && runtime::look_mode.load(),
          "pass result switch unexpectedly changed the main settings");
    runtime::kLookResult[1].halo.Commit(0.7f);
    click(switch_for_label(ui::text::kInheritResult));
    check(runtime::pass_look_result[0].follow.load() && runtime::pass_look_result[0].halo.load() == 0.7f,
          "result inheritance erased the independent limits");
    click(switch_for_label(ui::text::kInheritResult));
    check(runtime::LookSettingsSnapshots(false)[1].halo == 0.7f,
          "custom results were not restored after disabling inheritance");
    const auto saved_mask_mode = runtime::control_mask_mode.load();
    const auto saved_mask_blend = runtime::control_mask_blend_mode.load();
    const float saved_mask_red = runtime::control_mask_red.load();
    const auto saved_pass_mask_mode = runtime::pass_control_mask[0].mode.load();
    const auto saved_pass_mask_blend = runtime::pass_control_mask[0].blend_mode.load();
    const float saved_pass_mask_red = runtime::pass_control_mask[0].red.load();
    const float saved_pass_mask_near = runtime::pass_control_mask[0].depth_near.load();
    const float saved_pass_mask_far = runtime::pass_control_mask[0].depth_far.load();
    click(chain_nodes().at(0));
    click(find("expand_all"));
    frame(); frame();
    check(has_text(ui::text::kControlMask) && has_text(ui::text::kControlMaskMode),
          "Pass 1 exposes the same region mask controls as Quality");
    click(chain_nodes().at(1));
    click(find("expand_all"));
    frame(); frame();
    float region_y = -1.f, result_y = -1.f;
    for (const auto& text : rendered_text) {
      if (text.text == ui::text::kControlMask) region_y = text.rect.Min.y;
      if (text.text == ui::text::kResultChanged || text.text == ui::text::kResultShaping) result_y = text.rect.Min.y;
    }
    check(region_y >= 0.f && result_y > region_y,
          "later-pass region mask belongs to model appearance before result adjustment");
    check(runtime::pass_control_mask[0].follow.load(),
          "extra-pass ControlMask settings default to Pass 1");
    frame();
    const Item mask_follow_switch = switch_for_label(ui::text::kControlMaskFollowPass1);
    check(!has_text(ui::text::kControlMaskMode),
          "following pass exposes its inheritance switch and hides independent values");
    click(mask_follow_switch);
    frame();
    check(!runtime::pass_control_mask[0].follow.load()
              && has_text(ui::text::kControlMaskMode),
          "turning off ControlMask inheritance exposes that pass's controls");
    const bool saved_auto_mask = runtime::use_auto_mask.load();
    const bool saved_pass_auto_mask = runtime::pass_auto_mask[0].load();
    const bool saved_style_follow = runtime::pass_follow[0].load();
    runtime::use_auto_mask = true;
    runtime::pass_auto_mask[0] = false;
    runtime::pass_follow[0] = true;
    frame();
    check(!has_text(ui::text::kControlMaskCharacterOff),
          "blend guidance resolves inherited Character mask settings");
    runtime::pass_follow[0] = false;
    frame();
    check(has_text(ui::text::kControlMaskCharacterOff),
          "blend guidance resolves independent Character mask settings");
    runtime::use_auto_mask = saved_auto_mask;
    runtime::pass_auto_mask[0] = saved_pass_auto_mask;
    runtime::pass_follow[0] = saved_style_follow;
    runtime::kSetPassControlMaskMode[0].Commit(runtime::kControlMaskDepthFar);
    runtime::kSetPassControlMaskBlendMode[0].Commit(3.f);
    runtime::kSetPassControlMaskRed[0].Commit(0.37f);
    runtime::kSetPassControlMaskDepthNear[0].Commit(0.35f);
    runtime::kSetPassControlMaskDepthFar[0].Commit(0.85f);
    const auto independent_mask = runtime::ResolveControlMaskParameters(1);
    check(independent_mask.mode == runtime::kControlMaskDepthFar
              && independent_mask.blend_mode == 3
              && std::abs(independent_mask.rgb[0] - 0.37f) < 0.001f
              && std::abs(independent_mask.depth_near - 0.35f) < 0.001f
              && std::abs(independent_mask.depth_far - 0.85f) < 0.001f,
          "independent pass ControlMask resolves its own mode and numeric values");
    char saved_mask_value[32]{};
    GetPrivateProfileStringA(runtime::kConfigSection, "NRPass2ControlMaskMode",
                              "missing", saved_mask_value, sizeof(saved_mask_value), ".\\ReShade.ini");
    check(std::string(saved_mask_value) == "5",
          "per-pass ControlMask choice persists under its own config key");
    runtime::kSetPassControlMaskDepthFar[0].Commit(0.99995f);
    runtime::kSetPassControlMaskDepthNear[0].Commit(0.9998f);
    frame(); frame();
    check(has_text("Fade start") && has_text("Fade end"),
          "depth mode exposes stable, usable range controls");
    click(switch_for_label("Fade start"));
    check(runtime::pass_control_mask[0].depth_far.load() == 0.99995f,
          "editing fade start must not move the end");
    click(find("Far scenery"));
    check(runtime::pass_control_mask[0].depth_near.load() == runtime::kControlMaskDepthNearDefault
              && runtime::pass_control_mask[0].depth_far.load() == runtime::kControlMaskDepthFarDefault,
          "distant starting point restores both endpoints without resetting RGB or blend");
    check(runtime::pass_control_mask[0].red.load() == 0.37f
              && runtime::pass_control_mask[0].blend_mode.load() == 3,
          "recovering depth keeps the independent channel and blend choices");
    click(find("Sky / far plane"));
    check(runtime::pass_control_mask[0].depth_near.load() == 0.99999f
              && runtime::pass_control_mask[0].depth_far.load() == 1.f,
          "far-plane starting point retains a non-empty transition");
    click(find("Far scenery"));
    const Item exact_depth = find("Exact depth values");
    if (exact_depth.window->StateStorage.GetInt(exact_depth.id, 0) == 0) {
      click(exact_depth);
    }
    frame(); frame();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    frame();
    click(switch_for_label(ui::text::kNearDepth));
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    io.AddInputCharactersUTF8("0.999900");
    frame(); frame();
    io.AddKeyEvent(ImGuiKey_Enter, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Enter, false);
    frame(); frame();
    check(std::abs(runtime::pass_control_mask[0].depth_near.load() - 0.9999f) < 0.000001f
              && std::abs(runtime::pass_control_mask[0].depth_far.load() - 0.99995f) < 0.000001f,
          "depth sliders accept distinct near-one thresholds through direct numeric input");
    const auto depth_reset = [&](const char* label) {
      const Item slider = switch_for_label(label);
      for (const auto& [id, item] : items) {
        if (item.window == slider.window && item.label == ui::icons::kUndo
            && std::abs(item.rect.Min.y - slider.rect.Min.y) < 1.f) return item;
      }
      throw std::runtime_error(std::string("depth reset missing: ") + label);
    };
    for (const char* label : {"Fade start", "Fade end", ui::text::kNearDepth, ui::text::kFarDepth}) {
      const bool near_endpoint_case = std::string_view(label) == "Fade start" || label == ui::text::kNearDepth;
      runtime::kSetPassControlMaskDepthNear[0].Commit(0.99989f);
      runtime::kSetPassControlMaskDepthFar[0].Commit(0.99997f);
      frame(); frame();
      check(runtime::kSetPassControlMaskDepthNear[0].Modified()
                && runtime::kSetPassControlMaskDepthFar[0].Modified(),
            "meaningful near-one depth changes are not hidden by generic slider tolerance");
      click(depth_reset(label));
      check(runtime::pass_control_mask[0].depth_near.load() == (near_endpoint_case ? runtime::kControlMaskDepthNearDefault : 0.99989f)
                && runtime::pass_control_mask[0].depth_far.load() == (near_endpoint_case ? 0.99997f : runtime::kControlMaskDepthFarDefault),
            "each range and exact-depth row restores only its own endpoint");
    }
    runtime::kSetPassControlMaskDepthNear[0].Commit(0.5f);
    runtime::kSetPassControlMaskDepthFar[0].Commit(0.8f);
    frame(); frame();
    check(depth_reset("Fade start").disabled,
          "an endpoint reset cannot cross the other endpoint");
    click(find("Far scenery"));
    check(runtime::pass_control_mask[0].depth_near.load() == runtime::kControlMaskDepthNearDefault
              && runtime::pass_control_mask[0].depth_far.load() == runtime::kControlMaskDepthFarDefault,
          "paired recovery remains available for incompatible custom endpoints");
    runtime::control_mask_mode = runtime::kControlMaskRect;
    runtime::control_mask_blend_mode = 1;
    runtime::control_mask_red = 0.25f;
    runtime::kSetPassControlMaskFollow[0].Commit(1.f);
    const auto followed_mask = runtime::ResolveControlMaskParameters(1);
    check(followed_mask.mode == runtime::kControlMaskRect
              && followed_mask.blend_mode == 1
              && std::abs(followed_mask.rgb[0] - 0.25f) < 0.001f,
          "following pass resolves the current Pass 1 settings immediately");
    runtime::control_mask_mode = saved_mask_mode;
    runtime::control_mask_blend_mode = saved_mask_blend;
    runtime::control_mask_red = saved_mask_red;
    runtime::kSetPassControlMaskFollow[0].Commit(1.f);
    runtime::kSetPassControlMaskMode[0].Commit(static_cast<float>(saved_pass_mask_mode));
    runtime::kSetPassControlMaskBlendMode[0].Commit(static_cast<float>(saved_pass_mask_blend));
    runtime::kSetPassControlMaskRed[0].Commit(saved_pass_mask_red);
    runtime::kSetPassControlMaskDepthNear[0].Commit(saved_pass_mask_near);
    runtime::kSetPassControlMaskDepthFar[0].Commit(saved_pass_mask_far);
    panel_height = saved_panel_height;
    io.DisplaySize = saved_display_size;
    frame();
    bool model_combo = false;
    for (const auto& [id, item] : items)
      if (item.label == "##model") model_combo = true;
    if (model_combo) click(find("##model"));
    click(find("B"));
    check(runtime::kSetPassPreset[0].Get() == 2.f, "pass model change failed");
    char saved[32]{};
    GetPrivateProfileStringA(runtime::kConfigSection, "NRPass2Preset", "missing", saved, sizeof(saved), ".\\ReShade.ini");
    check(std::string(saved) == "2", "pass model change was not persisted");
    runtime::stack_passes = 1;
    frame();
    check(runtime::ui_selected_pass == 0 && runtime::kSetPassPreset[0].Get() == 2.f,
          "reducing pass count cleared hidden settings or left an invalid selection");
    runtime::stack_passes = 4;
    frame();
    click(chain_nodes().at(1));
    const Item model = model_combo ? find("##model") : find("B");
    bool reset_found = false;
    Item model_reset;
    for (const auto& [id, item] : items) {
      if (item.label == ui::icons::kUndo && std::abs(item.rect.Min.y - model.rect.Min.y) < 1.f) {
        model_reset = item;
        reset_found = true;
        break;
      }
    }
    if (reset_found) {
      click(model_reset);
    }
    check(reset_found && runtime::kSetPassPreset[0].Get() == 0.f, "model reset button failed");
    runtime::direct_runtime_requirements.dual_models = false;
    runtime::kSetPassPreset[0].Store(2.f);
    capture("model-fallback");
    if (model_combo) click(find("##model"));
    check(find("B").disabled, "unsupported model B remains editable");
    hover(find("B"), "B requires DLSS NR 310.9.16. Unsupported selections use A; saved choices are preserved.", ui::text::kModelBTip);
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame();
    runtime::direct_runtime_requirements.file_version.clear();
    frame();
    frame();
    if (model_combo) click(find("##model"));
    check(find("A").disabled && find("B").disabled, "unidentified runtime permits model changes");
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame();
    check(runtime::kSetPassPreset[0].Get() == 2.f,
          "unidentified runtime rewrote the saved request");
    runtime::direct_runtime_requirements.file_version = "310.9.16.0";
    runtime::direct_runtime_requirements.dual_models = true;
    runtime::ui_open_diagnostics = true;
    frame();
    check(runtime::ui_menu_page == 2 && !runtime::ui_open_diagnostics, "status action cannot reach Diagnostics");
    click(find("Advanced"));
    click(find("Development & maintenance"));
    click(find("open_reset_all"));
    click(find("confirm_page_reset"));
    {
      const auto deadline = GetTickCount64() + 10000;
      while (runtime::profile_ui::Resetting() || runtime::profile_ui::Busy()) {
        runtime::profile_ui::Tick();
        if (GetTickCount64() > deadline) throw std::runtime_error("UI reset did not settle.");
        Sleep(1);
      }
      check(!runtime::profile_ui::save_failed, "UI reset must finish its protected persistence");
      frame(); frame();
    }
    check(runtime::stack_passes.load() == 1 && runtime::kSetPassPreset[0].Get() == 0.f,
          "confirmed restore defaults did not reset pass settings");
    check(runtime::ui_theme_choice.load() == ui::ThemeId::CYBER_NEON,
          "restore all resets interface preferences to the built-in theme");
    runtime::stack_passes = 4;

    click(find("developer_view"));
    check(runtime::ui_classic_layout.load(), "Developer view action did not select the classic layout");
    GetPrivateProfileStringA(runtime::kConfigSection, "UiMode", "missing", saved, sizeof(saved), ".\\ReShade.ini");
    check(std::string(saved) == "classic", "Developer view selection was not persisted");

    const float matrix_structure = runtime::local_structure_strength.load();
    const bool matrix_mask = runtime::use_auto_mask.load();
    const bool matrix_skin = runtime::skin_independent.load();
    runtime::local_structure_strength = 2.f;
    runtime::use_auto_mask = true;
    runtime::skin_independent = true;
    runtime::StoreUiTheme(ui::ThemeId::CYBER_NEON);
    std::printf("production menu phase=responsive-matrix start checks=%u frames=%u\n", checks, panel_frames);
    for (bool classic : {false, true}) {
      runtime::ui_classic_layout = classic;
      for (float font : {13.f, 26.f, 39.f}) {
        font_size = font;
        for (float width : {320.f, 450.f, 900.f, 1600.f}) {
          panel_width = width;
          for (int language = 1; language <= ui::kLanguageCount; ++language) {
            runtime::ui_language_choice = language;
            for (int page = 0; page < 4; ++page) {
              runtime::ui_menu_page = page;
              ui::expand_all_sections = (page == 3 || page == 1);
              runtime::pass_look_result[0].follow = false;
              runtime::pass_look_result[0].mode = true;
              for (unsigned hook = 0; hook < 3; ++hook) {
                runtime::hook_point = hook;
                runtime::present_fg_multiplier = hook + 2;
                runtime::nr_cost_gpu_ms = hook * 7.f;
                runtime::streamline_hooks_enabled = (hook == 2);
                runtime::hooks_enabled = true;
                runtime::ui_selected_pass = page;
                runtime::pass_follow[0] = (hook == 0);
                frame();
                frame();
                if (!classic) {
                  ImGuiWindow* settings = nullptr;
                  for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
                    const auto* settings_name = std::strstr(window->Name, "/##nr_settings_");
                    if (window->Active && settings_name != nullptr && std::strchr(settings_name + 1, '/') == nullptr) {
                      settings = window;
                    }
                  }
                  check(settings != nullptr, "settings scroller missing");
                  const float anchor = settings->Pos.y;
                  runtime::enabled = !runtime::enabled.load();
                  runtime::streamline_hooks_enabled = !runtime::streamline_hooks_enabled.load();
                  runtime::present_fg_multiplier = 0;
                  runtime::nr_cost_gpu_ms = 25.f;
                  runtime::health_active_mask = 0;
                  frame();
                  if (std::abs(settings->Pos.y - anchor) > 0.01f) {
                    std::printf("scroller drift: %s page=%d width=%.0f font=%.0f language=%d anchor=%.1f now=%.1f\n",
                                settings->Name, page, width, font, language, anchor, settings->Pos.y);
                  }
                  check(std::abs(settings->Pos.y - anchor) <= 0.01f, "live refresh moved production settings scroller");
                }
              }
            }
          }
        }
      }
    }
    std::printf("production menu phase=responsive-matrix passed checks=%u frames=%u\n", checks, panel_frames);
    runtime::ui_classic_layout = false;
    runtime::ui_menu_page = 2;
    check(runtime::BeginIssueReport("ui-fixture"), "report entry cannot start the description step");
    for (int language = 1; language <= ui::kLanguageCount; ++language) {
      runtime::ui_language_choice = language;
      panel_width = 320.f;
      font_size = 26.f;
      frame();
      frame();
    }
    runtime::CloseIssueReport();
    check(runtime::issue_report::step.load() == runtime::issue_report::Step::kClosed,
          "report description cannot be cancelled");
    runtime::ui_language_choice = 14;
    runtime::local_structure_strength = matrix_structure;
    runtime::use_auto_mask = matrix_mask;
    runtime::skin_independent = matrix_skin;
    runtime::ui_classic_layout = false;
    runtime::ui_language_choice = 1;
    runtime::hook_point = runtime::kHookPresent;
    runtime::stack_passes = 4;
    runtime::ui_selected_pass = 1;
    runtime::pass_look_result[0].follow = false;
    runtime::pass_look_result[0].mode = true;
    io.AddMousePosEvent(-100.f, -100.f);
    unsigned themed_captures = 0;
    for (const auto& theme : ui::kThemes) {
      runtime::StoreUiTheme(theme.id);
      for (const auto& size : {ImVec2(320.f, 13.f), ImVec2(450.f, 26.f), ImVec2(1600.f, 39.f)}) {
        panel_width = size.x;
        font_size = size.y;
        for (int language : {1, 4, 14}) {
          runtime::ui_language_choice = language;
          for (int page = 0; page < 4; ++page) {
            runtime::ui_menu_page = page;
            frame();
            frame();
          }
        }
      }
      runtime::ui_language_choice = 1;
      font_size = 18.f;
      for (float width : {450.f, 1400.f}) {
        panel_width = width;
        for (int page = 0; page < 4; ++page) {
          runtime::ui_menu_page = page;
          for (bool expanded : {false, true}) {
            // Remove prior interaction/matrix fold state to capture genuine
            // default-open groups rather than a previous page's manual edits.
            for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
              window->StateStorage.Clear();
              window->Scroll = ImVec2(0.f, 0.f);
            }
            for (auto& scope : ui::fold_scopes) {
              scope = {};
            }
            ui::expand_all_sections = expanded;
            const std::string name = std::string("theme-") + theme.slug + "-page-" + std::to_string(page)
                + (width < 500.f ? "-narrow" : "-wide") + (expanded ? "-expanded" : "-default");
            capture(name.c_str());
            ++themed_captures;
          }
        }
      }
      panel_width = 450.f;
      runtime::ui_menu_page = 2;
      for (ui::CardTone tone : {ui::CardTone::kWarn, ui::CardTone::kBad}) {
        const ui::StatusCard fault{.tone = tone, .title = "Synthetic diagnostic fault",
                                   .body = "Fixture-only warning/error; no runtime failure inferred.",
                                   .fix = {"Synthetic repair instruction"}, .fix_count = 1};
        const std::string name = std::string("theme-") + theme.slug
            + (tone == ui::CardTone::kWarn ? "-warning" : "-error");
        capture(name.c_str(), &fault);
        ++themed_captures;
      }
      runtime::ui_menu_page = 0;
      ui::expand_all_sections = false;
      frame();
      frame();
      click(find("##model"));
      check(std::ranges::any_of(items, [](const auto& entry) { return entry.second.label == "B"; }),
            "all-theme narrow model popup did not expose its real choices");
      capture((std::string("theme-") + theme.slug + "-popup").c_str(), nullptr, false);
      ++themed_captures;
      io.AddKeyEvent(ImGuiKey_Escape, true);
      frame();
      io.AddKeyEvent(ImGuiKey_Escape, false);
      frame();
      panel_width = 1400.f;
      frame();
      frame();
      const Item model_a = find("A");
      for (int tick = 0; tick < 40; ++tick) {
        const ImVec2 center = items.at(model_a.id).rect.GetCenter();
        io.AddMousePosEvent(center.x, center.y);
        frame();
      }
      check(std::ranges::find(tooltip_text, ui::text::kModelATip) != tooltip_text.end(),
            "all-theme tooltip did not describe the hovered model");
      capture((std::string("theme-") + theme.slug + "-tooltip").c_str(), nullptr, false);
      ++themed_captures;
      io.AddMousePosEvent(-100.f, -100.f);
    }
    check(themed_captures == 140, "seven themes must each capture four pages, both widths/fold states, faults, popup and tooltip");
    std::printf("all-theme capture scenarios=%u; persistence follows retention mode; synthetic fixture, no game/GPU/visual acceptance inferred\n", themed_captures);
    runtime::StoreUiTheme(ui::ThemeId::CYBER_NEON);
    runtime::ui_language_choice = 14;
    ui::expand_all_sections = false;
    panel_width = 1400.f;
    font_size = 18.f;
    runtime::ui_menu_page = 0;
    capture("quality-wide");
    panel_width = 450.f;
    capture("quality-narrow");
    panel_width = 1400.f;
    runtime::ui_menu_page = 1;
    runtime::ui_selected_pass = 1;
    ui::expand_all_sections = true;
    runtime::pass_look_result[0].follow = false;
    runtime::pass_look_result[0].mode = true;
    capture("performance-wide");
    panel_width = 450.f;
    capture("multipass-narrow");
    panel_width = 1400.f;
    runtime::ui_menu_page = 2;
    capture("diagnostics");
    runtime::ui_menu_page = 3;
    capture("advanced");
    // The preset modal is the production implementation. No personal library
    // or clipboard is read: seed only synthetic worker results and documents.
    preset_fixture = true;
    namespace presets = renodx::addons::dlss5::presets;
    namespace manager = runtime::preset_ui;
    // Trace the production input -> snapshot -> worker -> file -> scan ->
    // reload flow with exact UTF-8 bytes, independently of rendered glyphs.
    const auto unicode_root = std::filesystem::current_path() / L"unicode-runtime";
    const auto unicode_local = unicode_root / L"中文用户资料";
    std::filesystem::create_directories(unicode_local);
    check(SetEnvironmentVariableW(L"LOCALAPPDATA", unicode_local.c_str()) != 0, "set isolated Unicode preset library");
    manager::mode = 1;
    manager::save_options = manager::export_options = true;
    runtime::ui_language_choice = 1;
    panel_width = 1400.f;
    panel_height = 1600.f;
    io.DisplaySize = ImVec2(panel_width, panel_height);
    font_size = 18.f;
    const auto input_text = [&](const char* label, const char* text, const char* buffer) {
      frame(); frame();
      click(find(label));
      io.AddKeyEvent(ImGuiMod_Ctrl, true);
      io.AddKeyEvent(ImGuiKey_A, true);
      frame();
      io.AddKeyEvent(ImGuiKey_A, false);
      io.AddKeyEvent(ImGuiMod_Ctrl, false);
      frame();
      io.AddInputCharactersUTF8(text);
      frame(); frame();
      check(std::string(buffer) == text, "ImGui text input changed Unicode bytes");
    };
    const auto finish_job = [&]() {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      for (;;) {
        bool busy;
        {
          std::shared_lock lock(manager::worker.mutex);
          busy = manager::worker.busy;
        }
        if (!busy) break;
        check(std::chrono::steady_clock::now() < deadline, "preset Unicode worker timed out");
        Sleep(1);
      }
      manager::Pump();
      check(manager::worker.error.empty(), "preset Unicode worker failed");
    };
    const auto assisted_entry = [&](const char* label, char* buffer, bool context_menu) {
      namespace native = renodx::addons::dlss5::unicode_input;
      const auto original = std::string(buffer);
      frame(); frame();
      const auto field = find(label);
      if (context_menu) {
        click(field);
        const ImVec2 center = items.at(field.id).rect.GetCenter();
        io.AddMousePosEvent(center.x, center.y);
        io.AddMouseButtonEvent(1, true); frame();
        io.AddMouseButtonEvent(1, false); frame(); frame();
        click(find("Assisted input..."));
      } else {
        const auto button = ImHashStr("###assisted_input", 0, field.id);
        check(items.contains(button), "each input has a unique associated assistance button");
        click(Item(items.at(button)));
      }
      check(native::Busy(), "button and context menu start the existing native worker");
      check(ui::text_input::pending.field == field.id, "both entry points retain the original field ID");
      HWND editor = nullptr;
      DWORD thread = 0;
      {
        std::shared_lock lock(native::internal::state.mutex);
        thread = GetThreadId(native::internal::state.worker);
      }
      for (int attempt = 0; attempt < 1000; ++attempt) {
        EnumThreadWindows(thread, [](HWND window, LPARAM out) -> BOOL {
          if (GetDlgItem(window, 1001) == nullptr) return TRUE;
          *reinterpret_cast<HWND*>(out) = window;
          return FALSE;
        }, reinterpret_cast<LPARAM>(&editor));
        HWND edit = (editor == nullptr ? nullptr : GetDlgItem(editor, native::internal::TEXT_ID));
        if (edit != nullptr && SendMessageW(edit, EM_GETLIMITTEXT, 0, 0) == native::internal::MAX_EDIT_UNITS) break;
        editor = nullptr;
        Sleep(1);
      }
      check(editor != nullptr && IsWindowUnicode(editor) && !IsWindowVisible(editor),
            "entry uses the real Unicode editor while the test keeps it hidden");
      const std::string value = "辅助中文 English123";
      check(SetWindowTextW(GetDlgItem(editor, native::internal::TEXT_ID), L"辅助中文 English123"),
            "set only synthetic native editor text");
      SendMessageW(editor, WM_COMMAND, context_menu ? IDCANCEL : native::internal::APPLY_ID, 0);
      for (int attempt = 0; attempt < 1000 && native::Busy(); ++attempt) { frame(); Sleep(1); }
      frame(); frame();
      check(!native::Busy(), "assisted editor result is consumed without leaving a worker");
      check(std::string(buffer) == (context_menu ? original : value),
            "button Apply returns text and context-menu Cancel preserves the original");
    };
    frame(); frame();
    const auto form_window = find("##Preset name").window;
    const auto hint_before = std::find_if(rendered_text.begin(), rendered_text.end(), [&](const auto& text) {
      return text.window == form_window;
    });
    check(hint_before != rendered_text.end() && std::next(hint_before) != rendered_text.end(), "top instruction exposes its noninteractive text/icon row");
    const auto& hint_after = *std::next(hint_before);
    click({.rect = ImRect(ImVec2(hint_before->rect.Max.x, hint_before->rect.Min.y),
                          ImVec2(hint_after.rect.Min.x, hint_after.rect.Max.y)), .window = form_window});
    check(!renodx::addons::dlss5::unicode_input::Busy() && ui::text_input::pending.field == 0,
          "clicking the explanatory keyboard graphic never starts an editor");
    const auto icon_id = ImHashStr("###assisted_input", 0, find("##Preset name").id);
    hover(Item(items.at(icon_id)), "Assisted input: Open the compatibility text editor for Chinese and other text.", nullptr);
    capture("assisted-keyboard-idle-en", nullptr, false);
    const ImVec2 icon_center = items.at(icon_id).rect.GetCenter();
    io.AddMousePosEvent(icon_center.x, icon_center.y);
    for (int attempt = 0; attempt < 40; ++attempt) frame();
    capture("assisted-keyboard-hover-en", nullptr, false);
    io.AddMousePosEvent(-100.f, -100.f);
    frame();
    for (const auto& [label, buffer] : {std::pair{"##Preset name", manager::name},
                                      std::pair{"##Author (optional)", manager::author},
                                      std::pair{"##Source game (optional)", manager::source_game},
                                      std::pair{"##preset_description", manager::description}}) {
      assisted_entry(label, buffer, false);
      assisted_entry(label, buffer, true);
    }
    input_text("##Preset name", "电影画质_日本語_한국어_é", manager::name);
    input_text("##Author (optional)", "作者_Élodie_日本", manager::author);
    input_text("##Source game (optional)", "巫师3_Witcher_日本語", manager::source_game);
    input_text("##preset_description", "中文描述，混合 café／한글／e\xcc\x81", manager::description);
    // ReShade feeds WM_CHAR through AddInputCharacterUTF16. Exercise that
    // boundary too, rather than relying only on the UTF-8 injection helper.
    click(find("##Preset name"));
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    frame();
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    frame();
    for (const wchar_t character : std::wstring_view(L"中文电影_日本語_한국어_é")) io.AddInputCharacterUTF16(character);
    frame(); frame();
    check(std::string(manager::name) == "中文电影_日本語_한국어_é", "ReShade UTF-16 input boundary changed Chinese bytes");
    WNDCLASSA message_probe_class{};
    message_probe_class.lpfnWndProc = MessageProbeProcedure;
    message_probe_class.hInstance = GetModuleHandleW(nullptr);
    message_probe_class.lpszClassName = "NR-Nexus-Unicode-Input-Test";
    check(RegisterClassA(&message_probe_class) != 0, "register isolated ANSI input window");
    message_probe_window = CreateWindowExA(0, message_probe_class.lpszClassName, "Unicode fixture", 0,
                                          0, 0, 100, 100, nullptr, nullptr, message_probe_class.hInstance, nullptr);
    check(message_probe_window != nullptr && !IsWindowUnicode(message_probe_window), "create hidden ANSI input window");
    const auto message_hook = SetWindowsHookExW(WH_GETMESSAGE, ObserveUnicodeMessage, nullptr, GetCurrentThreadId());
    check(message_hook != nullptr, "install current-test-thread Unicode message observer");
    std::wstring ansi_message_units;
    for (const wchar_t unit : std::wstring_view(L"中文")) {
      check(PostMessageW(message_probe_window, WM_CHAR, unit, 1) != FALSE, "post Unicode character to ANSI window");
    }
    MSG message{};
    while (PeekMessageA(&message, message_probe_window, 0, 0, PM_REMOVE)) {
      if (message.message == WM_CHAR) ansi_message_units += static_cast<wchar_t>(message.wParam);
    }
    check(message_probe_unicode == L"中文" && ansi_message_units != message_probe_unicode,
          "Windows ANSI retrieval must reproduce loss before ReShade's UTF-16 cast");
    check(UnhookWindowsHookEx(message_hook) != FALSE, "remove test Unicode message observer");
    check(DestroyWindow(message_probe_window) != FALSE, "destroy hidden message probe");
    message_probe_window = nullptr;
    check(UnregisterClassA(message_probe_class.lpszClassName, message_probe_class.hInstance) != FALSE,
          "unregister message probe class");
    const auto replace_name_from_utf16 = [&](std::wstring_view value) {
      click(find("##Preset name"));
      io.AddKeyEvent(ImGuiMod_Ctrl, true);
      io.AddKeyEvent(ImGuiKey_A, true);
      frame();
      io.AddKeyEvent(ImGuiKey_A, false);
      io.AddKeyEvent(ImGuiMod_Ctrl, false);
      frame();
      for (const wchar_t unit : value) io.AddInputCharacterUTF16(unit);
      frame(); frame();
    };
    replace_name_from_utf16(ansi_message_units);
    check(std::string(manager::name) != "中文", "ANSI bytes interpreted as UTF-16 must reproduce visible mojibake");
    const std::string ansi_mojibake(manager::name);
    replace_name_from_utf16(message_probe_unicode);
    check(std::string(manager::name) == "中文", "Unicode captured before ANSI conversion must preserve inline input");
    replace_name_from_utf16(L"中文电影_日本語_한국어_é");
    // Exercise the real native worker -> production widget return path. Keep
    // test windows hidden, and never touch the user's clipboard or IME state.
    const auto accept_native_text = [&](const char* value, bool change_original) {
      namespace native = renodx::addons::dlss5::unicode_input;
      namespace input = renodx::addons::dlss5::ui::text_input;
      const auto item = find("##Preset name");
      const auto field = item.window->GetID("##Preset name");
      input::pending = {.field = field, .context = reinterpret_cast<std::uintptr_t>(&io),
                        .initial = manager::name};
      const std::string title = "NR Nexus hidden input integration " + std::to_string(GetCurrentProcessId());
      check(native::internal::StartEditor({.field = field, .value = manager::name, .title = title,
                .label = "Synthetic name", .apply_label = "Apply", .cancel_label = "Cancel",
                .invalid_label = "Invalid", .max_bytes = sizeof(manager::name) - 1}, false),
            "start hidden Unicode editor from production input transaction");
      frame();  // Retire ImGui's active edit state while native editing is busy.
      std::wstring wide_title;
      check(native::internal::Utf8ToWide(title, &wide_title), "native integration title conversion");
      HWND editor = nullptr;
      for (int attempt = 0; attempt < 1000; ++attempt) {
        editor = FindWindowW(nullptr, wide_title.c_str());
        // FindWindow can see the dialog before WM_INITDIALOG has finished.
        // The production text limit is set after its initial text/subclass.
        HWND edit = (editor == nullptr ? nullptr : GetDlgItem(editor, native::internal::TEXT_ID));
        if (edit != nullptr && SendMessageW(edit, EM_GETLIMITTEXT, 0, 0) == native::internal::MAX_EDIT_UNITS) break;
        editor = nullptr;
        Sleep(1);
      }
      check(editor != nullptr, "hidden editor created on its worker thread");
      if (editor != nullptr) {
        std::wstring wide_value;
        check(native::internal::Utf8ToWide(value, &wide_value), "native integration value conversion");
        check(SetDlgItemTextW(editor, native::internal::TEXT_ID, wide_value.c_str()) != FALSE,
              "set synthetic native text");
        if (change_original) std::strcpy(manager::name, "changed meanwhile");
        SendMessageW(editor, WM_COMMAND, native::internal::APPLY_ID, 0);
      }
      for (int attempt = 0; attempt < 1000 && native::Busy(); ++attempt) Sleep(1);
      check(!native::Busy(), "native worker completed before polling its result");
      frame(); frame();
      check(std::string(manager::name) == (change_original ? "changed meanwhile" : value),
            "native return must update its field once and preserve intervening edits");
      check(input::pending.field == 0, "native widget transaction consumed exactly once");
      click(find("##Preset name"));
      frame();
      check(std::string(manager::name) == (change_original ? "changed meanwhile" : value),
            "refocusing inline input must not revive its previous ImGui edit state");
    };
    accept_native_text("中文测试", false);
    accept_native_text("你好世界", true);
    replace_name_from_utf16(L"中文电影_日本語_한국어_é");
    const Json unicode_metadata{{"name", manager::name}, {"author", manager::author},
                                {"description", manager::description}, {"source_game", manager::source_game},
                                {"created_with", NR_NEXUS_NAME " " NR_NEXUS_VERSION}};
    const auto unicode_document = manager::Capture(presets::Scope::QUALITY, unicode_metadata);
    check(unicode_document.metadata == unicode_metadata, "preset capture changed UTF-8 metadata");
    presets::Document unicode_parsed;
    std::string unicode_error;
    const auto unicode_json = presets::Serialize(unicode_document);
    check(presets::Parse(unicode_json, &unicode_parsed, &unicode_error) && unicode_parsed.metadata == unicode_metadata,
          "preset JSON Unicode round trip changed metadata");
    check(runtime::CopyReportText(unicode_json), "Unicode share text clipboard conversion failed");
    check(clipboard_fixture::contents != nullptr, "Unicode share text did not reach CF_UNICODETEXT");
    const auto* unicode_clipboard = static_cast<const wchar_t*>(GlobalLock(clipboard_fixture::contents));
    check(unicode_clipboard != nullptr, "Unicode clipboard could not be inspected");
    const int unicode_clipboard_bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, unicode_clipboard, -1, nullptr, 0, nullptr, nullptr);
    std::string unicode_clipboard_json(unicode_clipboard_bytes, '\0');
    check(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, unicode_clipboard, -1, unicode_clipboard_json.data(), unicode_clipboard_bytes, nullptr, nullptr)
              == unicode_clipboard_bytes, "share text UTF-16 encoding is invalid");
    GlobalUnlock(clipboard_fixture::contents);
    unicode_clipboard_json.pop_back();
    check(presets::Parse(unicode_clipboard_json, &unicode_parsed, &unicode_error) && unicode_parsed.metadata == unicode_metadata,
          "share clipboard changed Unicode metadata");
    click(find("save_preset"));
    finish_job();
    check(manager::active_name == unicode_metadata["name"].get<std::string>(), "saved active name changed Unicode bytes");
    manager::Start(manager::Job::REFRESH);
    finish_job();
    check(manager::files.size() == 1 && manager::files[0].native() == L"中文电影_日本語_한국어_é.nrnexus.json",
          "Unicode filename changed between save and scan");
    const auto unicode_filename = manager::files[0].u8string();
    check(std::string(reinterpret_cast<const char*>(unicode_filename.data()), unicode_filename.size())
              == unicode_metadata["name"].get<std::string>() + ".nrnexus.json", "library label changed Unicode bytes");
    manager::Start(manager::Job::READ, manager::files[0]);
    finish_job();
    check(manager::preview.metadata == unicode_metadata, "reload changed Unicode metadata");
    manager::mode = 1;
    const auto unicode_export_directory = unicode_root / L"中文导出路径_日本語";
    std::filesystem::create_directory(unicode_export_directory);
    const auto unicode_export_path = unicode_export_directory / L"混合_é_한글.nrnexus.json";
    const auto unicode_path_bytes = unicode_export_path.u8string();
    const std::string unicode_path_text(reinterpret_cast<const char*>(unicode_path_bytes.data()), unicode_path_bytes.size());
    frame(); frame();
    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
      if (std::strstr(window->Name, "nr_preset_manager/##preset_content_") != nullptr) ImGui::SetScrollY(window, window->ScrollMax.y);
    }
    frame(); frame();
    input_text("##Export file path", unicode_path_text.c_str(), manager::path);
    click(find("export_preset"));
    finish_job();
    check(presets::ReadFile(unicode_export_path, &unicode_parsed, &unicode_error) && unicode_parsed.metadata == unicode_metadata,
          "Unicode export path input or worker changed the filename/metadata");
    const auto show_library_import_actions = [&]() {
      manager::mode = 2;
      frame(); frame();
      if (!manager::import_path_options) click(find("Enter file path"));
      for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (std::strstr(window->Name, "nr_preset_manager/##preset_content_") != nullptr) {
          ImGui::SetScrollY(window, 0.f);
        }
      }
      frame(); frame();
    };
    show_library_import_actions();
    click(find("read_preset"));
    finish_job();
    check(manager::preview.metadata == unicode_metadata, "explicit Unicode path import changed metadata");
    show_library_import_actions();
    click(find("paste_preset"));
    finish_job();
    check(manager::preview.metadata == unicode_metadata, "native clipboard import changed Unicode metadata");
    clipboard_fixture::Empty();
    check(io.Fonts->Fonts[0]->IsGlyphInFont(0x4E2D) && !latin_only_font->IsGlyphInFont(0x4E2D),
          "font fixture must distinguish Chinese coverage from missing-glyph display");
    manager::mode = 2;
    frame(); frame();
    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
      if (std::strstr(window->Name, "nr_preset_manager/##preset_content_") != nullptr) ImGui::SetScrollY(window, 0.f);
    }
    capture("unicode-covered-font");
    preset_latin_font = true;
    capture("unicode-missing-font");
    check(manager::preview.metadata == unicode_metadata, "font fallback must not rewrite preset data");
    preset_latin_font = false;
    std::ofstream("unicode-stages.json", std::ios::binary)
        << Json{{"input", unicode_metadata}, {"json", unicode_parsed.metadata}, {"reloaded", manager::preview.metadata},
                {"filename", std::string(reinterpret_cast<const char*>(unicode_filename.data()), unicode_filename.size())},
                {"covered_font_has_chinese", true}, {"latin_font_has_chinese", false},
                {"ansi_retrieval_as_utf16", ansi_mojibake}, {"windows_ansi_codepage", GetACP()},
                {"real_os_ime_composition", "not-tested"},
                {"imgui_codepoint_max", IM_UNICODE_CODEPOINT_MAX}}.dump(2);
    manager::files.clear();
    manager::active_name.clear();
    manager::active_settings.clear();
    manager::name[0] = manager::author[0] = manager::description[0] = manager::source_game[0] = '\0';
    std::puts("Unicode production trace passed: ImGui input, metadata, JSON, save, scan, UTF-8 label, reload");
    runtime::ui_classic_layout = false;
    manager::files = {L"Cinematic A+B.nrnexus.json", L"Long cinematic neural rendering sample name.nrnexus.json"};
    manager::selected = manager::files.front();
    manager::preview = {.metadata = {{"name", "Cinematic A+B"}, {"description", "Independent models and result settings"}},
                        .scope = presets::Scope::QUALITY_MULTIPASS,
                        .settings = {{"NRPreset", 1}, {"NRPasses", 2}, {"NRPass2Preset", 2},
                                     {"NRIntensity", 1.25}, {"NRPass2FollowPass1", false},
                                     {"NRPass2LookFollowPass1", false}, {"NRPass2LookColour", 0.75},
                                     {"FutureSetting", true}}};
    manager::have_preview = true;
    manager::rows = manager::Preview(manager::preview, false);
    std::strcpy(manager::name, "Cinematic A+B");
    std::strcpy(manager::author, "Example");
    std::strcpy(manager::description, "Independent models and result settings");
    runtime::profile_ui::state.slots[3].name = "A long custom profile name with literal ## and ### markers";
    ui::expand_all_sections = true;
    unsigned assisted_layout_cases = 0;
    const auto check_assisted_layout = [&]() {
      for (const char* title : {"Preset name", "Author (optional)", "Source game (optional)", "Description (optional)"}) {
        const std::string label = (std::string(title) == "Description (optional)"
                                      ? "##preset_description" : std::string("##") + ui::Tr(title));
        const auto field = find(label);
        const auto id = ImHashStr("###assisted_input", 0, field.id);
        check(items.contains(id), "localized assistance button stays associated with its field");
        const auto& button = items.at(id);
        check(button.window == field.window, "header button remains in the field's form");
        check(button.rect.Min.x >= field.rect.Min.x - 1.f && button.rect.Max.x <= field.rect.Max.x + 2.f,
              "assistance button fits inside the field width");
        const auto heading = std::find_if(rendered_text.begin(), rendered_text.end(), [&](const auto& text) {
          return text.window == button.window && std::fabs(text.rect.Min.y - button.rect.Min.y) <= 0.5f
                 && text.rect.Max.x <= button.rect.Min.x;
        });
        check(heading != rendered_text.end() && button.rect.Min.x - heading->rect.Max.x <= font_size * 0.5f + 1.f,
              "keyboard button stays immediately beside the title");
        check(button.rect.GetWidth() <= font_size * 1.3f + 0.5f, "assistance entry keeps compact icon dimensions");
        // Vertically clipped buttons have bounds but no ItemInfo label.
        check(button.label.empty() || button.label == "###assisted_input", "assistance button has no visible label text");
        check(button.rect.Max.y <= field.rect.Min.y && field.rect.Min.y - button.rect.Min.y <= button.rect.GetHeight() * 1.5f + 2.f,
              "assistance button shares the title row without adding a second row");
        check(button.rect.GetHeight() <= font_size + 0.5f, "assistance button uses a compact single text row");
      }
      const std::string hint = ui::Tr("For Chinese and other text, click %s beside the field.");
      const auto marker = hint.find("%s");
      check(marker != std::string::npos && hint.find("%s", marker + 2) == std::string::npos,
            "each translated single-line hint has one graphical icon placeholder");
      const auto form = find(std::string("##") + ui::Tr("Preset name")).window;
      unsigned count = 0;
      auto before = rendered_text.end();
      for (auto text = rendered_text.begin(); text != rendered_text.end() && std::next(text) != rendered_text.end(); ++text) {
        const auto& next = *std::next(text);
        if (text->window == form && next.window == form
            && std::fabs(text->rect.Min.y - next.rect.Min.y) <= 0.5f
            && std::fabs(next.rect.Min.x - text->rect.Max.x - font_size * 1.25f) <= 1.f) {
          ++count;
          before = text;
        }
      }
      check(count == 1, "the editing area shows the assistance hint exactly once");
      check(before != rendered_text.end() && std::next(before) != rendered_text.end(), "single-line hint has text on both sides of its static icon");
      const auto& after = *std::next(before);
      std::string before_text = before->text;
      std::string after_text = after.text;
      if (before_text.ends_with("...")) before_text.resize(before_text.size() - 3);
      if (after_text.ends_with("...")) after_text.resize(after_text.size() - 3);
      check(hint.substr(0, marker).starts_with(before_text) && hint.substr(marker + 2).starts_with(after_text),
            "hint preserves localized sentence order around the graphical placeholder");
      check(std::fabs(before->rect.Min.y - after.rect.Min.y) <= 0.5f, "hint remains on one line at every tested width and language");
      check(std::fabs(after.rect.Min.x - before->rect.Max.x - font_size * 1.25f) <= 1.f,
            "hint reserves the same keyboard geometry width as the field button");
      ++assisted_layout_cases;
    };
    for (const auto& theme : ui::kThemes) {
      runtime::ui_theme_choice = theme.id;
      for (const int language : {1, 14}) {
        runtime::ui_language_choice = language;
        for (int view = 0; view < 3; ++view) {
          manager::mode = view;
          panel_width = 1100.f;
          panel_height = 1250.f;
          io.DisplaySize = ImVec2(panel_width, panel_height);
          font_size = 18.f;
          capture((std::string("presets-") + theme.slug + "-" + (language == 14 ? "zh-" : "en-") + std::to_string(view)).c_str());
          if (view == 1) check_assisted_layout();
          check(ImGui::GetCurrentContext()->OpenPopupStack.Size == 1, "preset manager did not open as a modal");
        }
      }
    }
    for (int language = 1; language <= ui::kLanguageCount; ++language) {
      runtime::ui_language_choice = language;
      panel_width = 450.f;
      panel_height = 1300.f;
      io.DisplaySize = ImVec2(panel_width, panel_height);
      font_size = 24.f;
      for (int view = 0; view < 3; ++view) {
        manager::mode = view;
        frame(); frame(); frame();
        if (view == 1) check_assisted_layout();
      }
    }
    panel_width = 320.f;
    font_size = 32.f;
    io.DisplaySize = ImVec2(panel_width, panel_height);
    manager::mode = 1;
    for (int language = 1; language <= ui::kLanguageCount; ++language) {
      runtime::ui_language_choice = language;
      frame(); frame(); frame();
      check_assisted_layout();
    }
    runtime::ui_language_choice = 14;
    capture("assisted-presets-narrow-zh");
    panel_width = 450.f;
    font_size = 24.f;
    io.DisplaySize = ImVec2(panel_width, panel_height);
    runtime::ui_language_choice = 14;
    manager::mode = 2;
    capture("presets-narrow-zh");
    panel_width = 3840.f;
    panel_height = 2160.f;
    io.DisplaySize = ImVec2(panel_width, panel_height);
    font_size = 32.f;
    frame(); frame();
    capture("presets-4k-zh");
    std::printf("preset modal: 7 themes, 15 languages, library/export/preview, narrow/4K captures; synthetic environment\n");
    std::printf("assisted input: eight real hidden entry/Apply/Cancel flows; %u localized header layout cases passed\n", assisted_layout_cases);
    std::printf("production menu checks=%u failures=0; category/pass/model/reset/persistence/classic/language/size matrix passed\n", checks);
    std::printf("production menu CPU mean=%.3f ms, frames=%u; includes synthetic test hooks and language changes, excludes GPU rendering\n",
                panel_total_ms / panel_frames, panel_frames);
#include "preset_ux_cases.hpp"
    std::printf("capture retention=%s meshes=%u atlases=%u\n", retention.c_str(), capture_count, atlas_count);
    if (std::getenv("NR_NEXUS_TEST_CAPTURE_FAILURE") != nullptr) check(false, "controlled capture retention failure");
    if (std::getenv("NR_NEXUS_DOC_CAPTURES") != nullptr) {
      // Keep the legacy opt-in's regression coverage. Only the preview entry
      // takes the fast path; both callers share the same production scenes.
      preset_fixture = false;
      preset_latin_font = false;
      clipped_callback = false;
#include "ui_snapshot_cases.hpp"
    }
    ImGui::DestroyContext();
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
}
