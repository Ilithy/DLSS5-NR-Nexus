/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <unknwn.h>

#include <algorithm>
#include <bit>
#include <iterator>
#include <cstdint>
#include <optional>

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

enum class DisplayVrrStatus {
  OK,
  OUTPUT_UNAVAILABLE,
  NVAPI_UNAVAILABLE,
  DISPLAY_LOOKUP_FAILED,
  QUERY_FAILED,
};

struct DisplayVrrSample {
  DisplayVrrStatus status = DisplayVrrStatus::OUTPUT_UNAVAILABLE;
  int32_t nvapi_status = 0;
  uint32_t display_id = 0;
  bool possible = false;
  bool enabled = false;
  bool requested = false;
  bool indicator_enabled = false;
  bool in_vrr_mode = false;
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct DriverSleepStatus {
  int32_t result;
  bool low_latency, game_sleep, driver_vsync;
  uint32_t interval_us;
};
#endif

class DisplayVrrProbe {
 public:
  DisplayVrrProbe() noexcept {
    wchar_t path[MAX_PATH]{};
    constexpr wchar_t dll[] = L"\\nvapi64.dll";
    const auto length = GetSystemDirectoryW(path, MAX_PATH);
    if (length == 0 || length > std::size(path) - std::size(dll)) return;
    std::copy_n(dll, std::size(dll), path + length);
    module_ = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module_ == nullptr) {
      load_status_ = -2;  // NVAPI_LIBRARY_NOT_FOUND
      return;
    }

    const auto query = std::bit_cast<QueryInterface>(GetProcAddress(module_, "nvapi_QueryInterface"));
    if (query == nullptr) return;

    const auto initialize = reinterpret_cast<LibraryCall>(query(0x0150E828));
    const auto unload = reinterpret_cast<LibraryCall>(query(0xD22BDD7E));
    const auto display_id = reinterpret_cast<GetDisplayIdCall>(query(0xAE457190));
    const auto get_vrr_info = reinterpret_cast<GetVrrInfoCall>(query(0xDF8FDA57));
    if (initialize == nullptr || unload == nullptr) return;

    load_status_ = initialize();
    if (load_status_ != 0) return;
    query_ = query;
    unload_ = unload;
    get_display_id_ = display_id;
    get_vrr_info_ = get_vrr_info;
  }

  ~DisplayVrrProbe() {
    if (unload_ != nullptr) {
      unload_();
    }
    if (module_ != nullptr) {
      FreeLibrary(module_);
    }
  }

  DisplayVrrProbe(const DisplayVrrProbe&) = delete;
  DisplayVrrProbe& operator=(const DisplayVrrProbe&) = delete;

  [[nodiscard]] DisplayVrrSample Read(const wchar_t* output_name) const noexcept {
    if (output_name == nullptr || *output_name == L'\0') return {};
    if (get_display_id_ == nullptr || get_vrr_info_ == nullptr) {
      return {.status = DisplayVrrStatus::NVAPI_UNAVAILABLE, .nvapi_status = load_status_ == 0 ? -3 : load_status_};
    }

    // DXGI and MONITORINFOEXW supply GDI device names such as \\.\DISPLAY1.
    char name[CCHDEVICENAME]{};
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, output_name, -1,
                            name, CCHDEVICENAME, nullptr, nullptr) == 0) return {};

    uint32_t display_id = 0;
    const auto lookup_status = get_display_id_(name, &display_id);
    if (lookup_status != 0) {
      return {.status = DisplayVrrStatus::DISPLAY_LOOKUP_FAILED, .nvapi_status = lookup_status};
    }

    VrrInfoV1 info{.version = sizeof(VrrInfoV1) | (1u << 16)};
    const auto query_status = get_vrr_info_(display_id, &info);
    if (query_status != 0) {
      return {.status = DisplayVrrStatus::QUERY_FAILED, .nvapi_status = query_status, .display_id = display_id};
    }

    return {
        .status = DisplayVrrStatus::OK,
        .display_id = display_id,
        .possible = (info.flags & (1u << 1)) != 0,
        .enabled = (info.flags & (1u << 0)) != 0,
        .requested = (info.flags & (1u << 2)) != 0,
        .indicator_enabled = (info.flags & (1u << 3)) != 0,
        .in_vrr_mode = (info.flags & (1u << 4)) != 0,
    };
  }

  // Read-only, on VFG model initialization, never on a Present call. A
  // profile is an upper bound to confirm against actual B and I receipts.
  [[nodiscard]] std::optional<uint32_t> ReadProcessFrameRateLimit() const noexcept {
    if (!query_) return {};
    const auto create = reinterpret_cast<int32_t(__cdecl*)(void**)>(query_(0x0694D52E));
    const auto destroy = reinterpret_cast<int32_t(__cdecl*)(void*)>(query_(0xDAD9CFF8));
    const auto load = reinterpret_cast<int32_t(__cdecl*)(void*)>(query_(0x375DBD6B));
    const auto find = reinterpret_cast<int32_t(__cdecl*)(void*, wchar_t*, void**, DrsApplication*)>(query_(0xEEE566B2));
    const auto global = reinterpret_cast<int32_t(__cdecl*)(void*, void**)>(query_(0x617BFF9F));
    const auto read = reinterpret_cast<int32_t(__cdecl*)(void*, void*, uint32_t, DrsSetting*)>(query_(0x73BF8338));
    if (!create || !destroy || !load || !find || !global || !read) return {};
    wchar_t path[2048]{};
    const auto length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (!length || length >= std::size(path)) return {};
    std::replace(path, path + length, L'\\', L'/');
    void* session = nullptr;
    if (create(&session) != 0) return {};
    std::optional<uint32_t> fps;
    if (load(session) == 0) {
      void* profile = nullptr;
      DrsApplication app{.version = sizeof(DrsApplication) | (4u << 16)};
      const auto match = find(session, path, &profile, &app);
      // An unregistered EXE inherits the active global profile. Ambiguous
      // and all other failed matches have no attributable setting.
      if (match == 0 || (match == -166 && global(session, &profile) == 0)) {
        DrsSetting setting{.version = sizeof(DrsSetting) | (1u << 16)};
        if (read(session, profile, 0x10835002, &setting) == 0 && setting.type == 0) {
          const auto current = setting.current[0];
          if (current <= 1023) fps = current;  // FRL_FPS_MAX
        }
      }
    }
    destroy(session);
    return fps;
  }

  [[nodiscard]] DisplayVrrSample Read(HWND hwnd) const noexcept {
    if (hwnd == nullptr) return {};
    const auto monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    if (monitor == nullptr) return {};

    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) return {};
    return Read(info.szDevice);
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  [[nodiscard]] DriverSleepStatus ReadSleepStatus(IUnknown* device) const noexcept {
    // Public NV_GET_SLEEP_STATUS_PARAMS_V1. The remainder of V1 is not
    // needed here; newer drivers write additional fields there.
    struct SleepStatusV1 {
      uint32_t version;
      uint8_t low_latency, fullscreen_vrr, driver_vsync;
      uint32_t interval_us;
      uint8_t game_sleep, reserved[121];
    };
    static_assert(sizeof(SleepStatusV1) == 136 && alignof(SleepStatusV1) == 4);
    if (!query_) return {.result = load_status_};
    using GetSleepStatus = int32_t(__cdecl*)(IUnknown*, SleepStatusV1*);
    const auto read = reinterpret_cast<GetSleepStatus>(query_(0xAEF96CA1));
    if (!read) return {.result = -3};  // NVAPI_NO_IMPLEMENTATION
    SleepStatusV1 state{.version = sizeof(SleepStatusV1) | (1u << 16)};
    const auto result = read(device, &state);
    return {.result = result, .low_latency = result == 0 && state.low_latency != 0,
            .game_sleep = result == 0 && state.game_sleep != 0, .driver_vsync = result == 0 && state.driver_vsync != 0,
            .interval_us = result == 0 ? state.interval_us : 0};
  }
#endif

 private:
  // NV_GET_VRR_INFO_V1 wire layout from NVIDIA's public nvapi.h.
  struct VrrInfoV1 {
    uint32_t version;
    uint32_t flags = 0;
    uint32_t reserved[4]{};
  };
  static_assert(sizeof(VrrInfoV1) == 24 && alignof(VrrInfoV1) == 4);

  // Public NVDRS_APPLICATION_V4 and NVDRS_SETTING_V1, 32-bit aligned.
  struct DrsApplication {
    uint32_t version, predefined;
    wchar_t names[4][2048];
    uint32_t flags;
    wchar_t command_line[2048];
  };
  struct DrsSetting {
    uint32_t version;
    wchar_t name[2048];
    uint32_t id, type, location, current_predefined, predefined_valid;
    uint32_t predefined[1025], current[1025];
  };
  static_assert(sizeof(DrsApplication) == 20492 && sizeof(DrsSetting) == 12320);

  using QueryInterface = void*(__cdecl*)(uint32_t);
  using LibraryCall = int32_t(__cdecl*)();
  using GetDisplayIdCall = int32_t(__cdecl*)(const char*, uint32_t*);
  using GetVrrInfoCall = int32_t(__cdecl*)(uint32_t, VrrInfoV1*);

  HMODULE module_ = nullptr;
  QueryInterface query_ = nullptr;
  LibraryCall unload_ = nullptr;
  GetDisplayIdCall get_display_id_ = nullptr;
  GetVrrInfoCall get_vrr_info_ = nullptr;
  int32_t load_status_ = -3;  // NVAPI_NO_IMPLEMENTATION
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
