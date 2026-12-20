/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <iterator>

namespace renodx::addons::dlss5::driver_game_settings {

enum class Kind { VSYNC, FPS_LIMIT, GSYNC };
inline constexpr uint32_t kGsyncDisabled = 0;
inline constexpr uint32_t kGsyncEnabled = 1;
inline constexpr uint32_t kVsyncApp = 0x60925292;
inline constexpr uint32_t kVsyncOff = 0x08416747;
inline constexpr uint32_t kVsyncOn = 0x47814940;
inline constexpr uint32_t kVsyncFast = 0x18888888;
inline constexpr std::array kVsyncValues{kVsyncApp, kVsyncOff, kVsyncOn, kVsyncFast};
inline constexpr uint32_t kMaxFps = 1023;

struct Setting {
  uint32_t value = 0;
  bool inherited = true;  // No user override in the application profile.
  int32_t status = -3;
};

struct Snapshot {
  int32_t status = -3;
  Setting vsync;
  Setting fps;
  uint32_t app_count = 0;
  Setting gsync;
};

constexpr bool ValidValue(Kind kind, uint32_t value) {
  if (kind == Kind::GSYNC) return value <= kGsyncEnabled;
  return kind == Kind::FPS_LIMIT ? value <= kMaxFps
                                : std::find(kVsyncValues.begin(), kVsyncValues.end(), value) != kVsyncValues.end();
}

namespace internal {

constexpr uint32_t SettingId(Kind kind) {
  return kind == Kind::VSYNC ? 0x00A879CF : 0x10835002;
}

struct GsyncField {
  uint32_t id;
  uint32_t disabled_value;
};
inline constexpr GsyncField kGsyncRequestedState{0x10A879AC, 1};
inline constexpr GsyncField kGsyncApplicationMode{0x1194F158, 0};
inline constexpr std::array kGsyncFields{
    GsyncField{0x1094F157, 0}, kGsyncRequestedState,
    GsyncField{0x10A879CF, 1}, kGsyncApplicationMode, GsyncField{0x1094F1F7, 0}};

constexpr int32_t kNotFound = -166;  // NVAPI_EXECUTABLE_NOT_FOUND
constexpr int32_t kSettingNotFound = -160;

// Public NVAPI DRS wire layouts. See NVIDIA/nvapi nvapi.h and nvapi_interface.h.
struct Application {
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
struct Profile {
  uint32_t version;
  wchar_t name[2048];
  uint32_t gpu_support, predefined, app_count, setting_count;
};
static_assert(sizeof(Application) == 20492 && sizeof(DrsSetting) == 12320 && sizeof(Profile) == 4116);

class Session {
 public:
  Session() {
    wchar_t system_path[MAX_PATH]{};
    constexpr wchar_t dll_name[] = L"\\nvapi64.dll";
    const auto size = GetSystemDirectoryW(system_path, MAX_PATH);
    if (size == 0 || size > std::size(system_path) - std::size(dll_name)) return;
    std::copy_n(dll_name, std::size(dll_name), system_path + size);
    module_ = LoadLibraryExW(system_path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module_) return;
    query_ = std::bit_cast<Query>(GetProcAddress(module_, "nvapi_QueryInterface"));
    if (!query_) return;
    const auto initialize = Get<int32_t(__cdecl*)()>(0x0150E828);
    if (!initialize || !Get<int32_t(__cdecl*)()>(0xD22BDD7E)) return;
    status = initialize();
    if (status != 0) return;
    initialized_ = true;
    const auto create = Get<int32_t(__cdecl*)(void**)>(0x0694D52E);
    const auto load = Get<int32_t(__cdecl*)(void*)>(0x375DBD6B);
    if (!create || !load || !Get<int32_t(__cdecl*)(void*)>(0xDAD9CFF8)) {
      status = -3;
      return;
    }
    status = create(&session_);
    if (status == 0) {
      status = load(session_);
    }
    const auto length = GetModuleFileNameW(nullptr, path_, static_cast<DWORD>(std::size(path_)));
    if (!length || length >= std::size(path_)) {
      status = -5;
      return;
    }
    std::replace(path_, path_ + length, L'\\', L'/');
  }

  ~Session() {
    if (session_) {
      Get<int32_t(__cdecl*)(void*)>(0xDAD9CFF8)(session_);
    }
    if (initialized_) {
      Get<int32_t(__cdecl*)()>(0xD22BDD7E)();
    }
    if (module_) {
      FreeLibrary(module_);
    }
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  int32_t Find(Application* output = nullptr) {
    const auto find = Get<int32_t(__cdecl*)(void*, wchar_t*, void**, Application*)>(0xEEE566B2);
    if (!find) return -3;
    Application app{.version = sizeof(Application) | (4u << 16)};
    const auto result = find(session_, path_, &profile_, &app);
    if (result == 0 && output) *output = app;
    return result;
  }

  int32_t ProfileInfo(Profile* profile) {
    const auto info = Get<int32_t(__cdecl*)(void*, void*, Profile*)>(0x61CD6FD6);
    if (!info) return -3;
    *profile = {.version = sizeof(Profile) | (1u << 16)};
    return info(session_, profile_, profile);
  }
  int32_t Global() {
    const auto global = Get<int32_t(__cdecl*)(void*, void**)>(0x617BFF9F);
    if (!global) return -3;
    return global(session_, &profile_);
  }

  int32_t Create() {
    const auto create_profile = Get<int32_t(__cdecl*)(void*, Profile*, void**)>(0xCC176068);
    const auto create_application = Get<int32_t(__cdecl*)(void*, void*, Application*)>(0x4347A9DE);
    if (!create_profile || !create_application) return -3;

    // A path-qualified application association is recommended by NVAPI.
    // Use the full path as the unique profile name rather than reusing a
    // similarly named profile belonging to another executable.
    Profile profile{.version = sizeof(Profile) | (1u << 16)};
    std::copy_n(path_, std::size(path_), profile.name);
    auto result = create_profile(session_, &profile, &profile_);
    if (result != 0) return result;
    Application app{.version = sizeof(Application) | (4u << 16)};
    std::copy_n(path_, std::size(path_), app.names[0]);
    return create_application(session_, profile_, &app);
  }

  Setting ReadRaw(uint32_t id, bool global = false) {
    const auto read = Get<int32_t(__cdecl*)(void*, void*, uint32_t, DrsSetting*)>(0x73BF8338);
    if (!read) return {};
    DrsSetting setting{.version = sizeof(DrsSetting) | (1u << 16)};
    const auto result = read(session_, profile_, id, &setting);
    if (result != 0) return {.status = result};
    if (setting.type != 0) return {.status = -5};
    return {.value = setting.current[0],
            .inherited = global || setting.location != 0 || setting.current_predefined != 0,
            .status = 0};
  }

  Setting Read(Kind kind, bool global = false) {
    if (kind != Kind::GSYNC) return ReadRaw(SettingId(kind), global);
    const auto app_mode = ReadRaw(kGsyncApplicationMode.id, global);
    const auto requested = ReadRaw(kGsyncRequestedState.id, global);
    if (app_mode.status != 0 && app_mode.status != kSettingNotFound) return app_mode;
    if (requested.status != 0 && requested.status != kSettingNotFound) return requested;
    const bool disabled = requested.status == 0 && requested.value == kGsyncRequestedState.disabled_value
        && app_mode.status == 0 && !app_mode.inherited && app_mode.value == kGsyncApplicationMode.disabled_value;
    return {.value = disabled ? kGsyncDisabled : kGsyncEnabled, .inherited = !disabled, .status = 0};
  }

  int32_t Set(Kind kind, std::optional<uint32_t> value) {
    // Only write an application profile, never the global or base profile.
    const auto global = Get<int32_t(__cdecl*)(void*, void**)>(0x617BFF9F);
    const auto base = Get<int32_t(__cdecl*)(void*, void**)>(0xDA8466A0);
    if (!global || !base || !profile_) return -3;
    void* global_profile = nullptr;
    void* base_profile = nullptr;
    auto result = global(session_, &global_profile);
    if (result != 0) return result;
    result = base(session_, &base_profile);
    if (result != 0) return result;
    if (profile_ == global_profile || profile_ == base_profile) return -5;
    if (kind == Kind::GSYNC) {
      // RHI leaves global and monitor G-SYNC policy untouched. Only the
      // current application's five correlated profile fields are updated.
      for (const auto& field : kGsyncFields) {
        const bool disable = value && *value == kGsyncDisabled;
        const auto current = ReadRaw(field.id);
        if (!disable && (current.status == kSettingNotFound || (current.status == 0 && current.inherited))) continue;
        if (current.status != 0 && current.status != kSettingNotFound) return current.status;
        result = SetRaw(field.id, disable ? std::optional<uint32_t>{field.disabled_value} : std::nullopt);
        if (result != 0) return result;
      }
      return 0;
    }
    return SetRaw(SettingId(kind), value);
  }

  int32_t VerifyGsync(bool disable) {
    for (const auto& field : kGsyncFields) {
      const auto setting = ReadRaw(field.id);
      if (!disable && setting.status == kSettingNotFound) continue;
      if (setting.status != 0) return setting.status;
      if (disable ? (setting.inherited || setting.value != field.disabled_value) : !setting.inherited) return -1;
    }
    return 0;
  }

 private:
  int32_t SetRaw(uint32_t id, std::optional<uint32_t> value) {
    if (!value) {
      const auto restore = Get<int32_t(__cdecl*)(void*, void*, uint32_t)>(0x53F0381E);
      if (!restore) return -3;
      return restore(session_, profile_, id);
    }
    const auto set = Get<int32_t(__cdecl*)(void*, void*, DrsSetting*)>(0x577DD202);
    if (!set) return -3;
    DrsSetting setting{.version = sizeof(DrsSetting) | (1u << 16), .id = id};
    setting.current[0] = *value;
    return set(session_, profile_, &setting);
  }

 public:
  int32_t Save() {
    const auto save = Get<int32_t(__cdecl*)(void*)>(0xFCBC7E14);
    return save ? save(session_) : -3;
  }

  int32_t status = -3;

 private:
  friend struct TestAccess;
  template <typename T>
  T Get(uint32_t id) const {
    return reinterpret_cast<T>(query_(id));
  }
  using Query = void*(__cdecl*)(uint32_t);
  HMODULE module_ = nullptr;
  Query query_ = nullptr;
  void* session_ = nullptr;
  void* profile_ = nullptr;
  bool initialized_ = false;
  wchar_t path_[2048]{};
};

}  // namespace internal

// Read-only. Call on opening settings or explicit refresh, not per frame.
inline Snapshot Read() {
  internal::Session session;
  if (session.status != 0) return {.status = session.status};
  auto result = session.Find();
  const bool unregistered = result == internal::kNotFound;
  if (unregistered) {
    result = session.Global();
  }
  if (result != 0) return {.status = result};
  internal::Profile profile{};
  if (!unregistered) {
    result = session.ProfileInfo(&profile);
    if (result != 0) return {.status = result};
  }
  return {.status = 0, .vsync = session.Read(Kind::VSYNC, unregistered),
          .fps = session.Read(Kind::FPS_LIMIT, unregistered), .app_count = profile.app_count,
          .gsync = session.Read(Kind::GSYNC, unregistered)};
}

inline int32_t Write(Kind kind, std::optional<uint32_t> value) {
  if (value && !ValidValue(kind, *value)) return -5;
  {
    internal::Session session;
    if (session.status != 0) return session.status;
    auto result = session.Find();
    if (result == internal::kNotFound) {
      if (!value || (kind == Kind::GSYNC && *value == kGsyncEnabled)) return 0;  // No application override exists.
      result = session.Create();
    }
    if (result != 0) return result;
    if (!value && kind != Kind::GSYNC) {
      const auto current = session.Read(kind);
      if (current.status == internal::kSettingNotFound || (current.status == 0 && current.inherited)) return 0;
      if (current.status != 0) return current.status;
    }
    result = session.Set(kind, value);
    if (result != 0) return result;
    result = session.Save();
    if (result != 0) return result;
  }

  // A fresh session confirms the persisted setting, not the stale write buffer.
  if (kind == Kind::GSYNC) {
    internal::Session session;
    if (session.status != 0) return session.status;
    const auto result = session.Find();
    if (result != 0) return result;
    return session.VerifyGsync(value && *value == kGsyncDisabled);
  }
  const auto snapshot = Read();
  if (snapshot.status != 0) return snapshot.status;
  const auto setting = (kind == Kind::VSYNC ? snapshot.vsync : snapshot.fps);
  if (!value && setting.status == internal::kSettingNotFound) return 0;
  if (setting.status != 0) return setting.status;
  return (value ? (!setting.inherited && setting.value == *value) : setting.inherited) ? 0 : -1;
}

}  // namespace renodx::addons::dlss5::driver_game_settings
