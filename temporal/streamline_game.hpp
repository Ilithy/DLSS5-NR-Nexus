/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <psapi.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace renodx::addons::dlss5::temporal_backend::sl_game {

// Unqualified DLL lookup is ambiguous once the output interposer and its
// plugins are loaded. Keep the pre-existing game images alive and use their
// identities for feature discovery until the output host has shut down.
enum Module : size_t { INTERPOSER, COMMON, GENERATION, REFLEX, PCL, COUNT };
inline constexpr std::array<const wchar_t*, COUNT> NAMES{
    L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss_g.dll", L"sl.reflex.dll", L"sl.pcl.dll"};

struct Bindings final {
  std::array<HMODULE, COUNT> images{};
  explicit Bindings(const std::filesystem::path& output) {
    // A destroyed swapchain does not imply that the interposer was
    // unmapped. Windows may return our own image for a basename even
    // after the game has loaded a different one from its directory.
    std::array<HMODULE, COUNT> own{};
    for (size_t i = 0; i < COUNT; ++i) own[i] = GetModuleHandleW((output / NAMES[i]).c_str());
    std::vector<HMODULE> loaded;
    if (own[INTERPOSER]) {
      DWORD bytes = 0;
      if (EnumProcessModules(GetCurrentProcess(), nullptr, 0, &bytes)) {
        loaded.resize(bytes / sizeof(HMODULE));
        if (!EnumProcessModules(GetCurrentProcess(), loaded.data(), bytes, &bytes)) loaded.clear();
        if (bytes / sizeof(HMODULE) < loaded.size()) loaded.resize(bytes / sizeof(HMODULE));
      }
    }
    for (size_t i = 0; i < COUNT; ++i) {
      if (!own[i]) {
        GetModuleHandleExW(0, NAMES[i], &images[i]);
        continue;
      }
      for (auto other : loaded) {
        if (!other || other == own[i]) continue;
        wchar_t name[MAX_PATH]{};
        if (!GetModuleBaseNameW(GetCurrentProcess(), other, name, MAX_PATH) || _wcsicmp(name, NAMES[i])) continue;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(other), &images[i])) break;
      }
    }
  }
  ~Bindings() {
    for (auto image : images) {
      if (image != nullptr) FreeLibrary(image);
    }
  }
  Bindings(const Bindings&) = delete;
  Bindings& operator=(const Bindings&) = delete;
};

inline std::atomic<std::shared_ptr<const Bindings>> game;

// The private DLSS-G plugin checks Sleep against its own frame tokens. A
// game's Reflex Sleep is not visible on that clock, even on the same GPU.
// Preserve the game limiter and Boost when the output host takes the wait.
inline std::atomic_bool output_reflex{false};
inline std::atomic_bool transferable_reflex{false};
inline std::atomic_uint32_t game_limit_us{0};
inline std::atomic_bool game_boost{false};

inline HMODULE Lookup(Module which) noexcept {
  const auto source = game.load(std::memory_order_acquire);
  return source ? source->images[which] : GetModuleHandleW(NAMES[which]);
}

inline bool Reference(Module which, DWORD flags, HMODULE* result) noexcept {
  const auto source = game.load(std::memory_order_acquire);
  if (!source) return GetModuleHandleExW(flags, NAMES[which], result) != FALSE;
  const auto image = source->images[which];
  return image != nullptr && GetModuleHandleExW(flags | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
      reinterpret_cast<LPCWSTR>(image), result) != FALSE;
}

}  // namespace renodx::addons::dlss5::temporal_backend::sl_game
