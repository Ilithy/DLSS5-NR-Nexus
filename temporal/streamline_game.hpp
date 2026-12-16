/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace renodx::addons::dlss5::temporal_backend::sl_game {

// Unqualified DLL lookup is ambiguous once the output interposer and its
// plugins are loaded. Keep the pre-existing game images alive and use their
// identities for feature discovery until the output host has shut down.
enum Module : size_t { INTERPOSER, COMMON, GENERATION, REFLEX, PCL, COUNT };
inline constexpr std::array<const wchar_t*, COUNT> NAMES{
    L"sl.interposer.dll", L"sl.common.dll", L"sl.dlss_g.dll", L"sl.reflex.dll", L"sl.pcl.dll"};

struct Bindings final {
  std::array<HMODULE, COUNT> images{};
  Bindings() noexcept {
    for (size_t i = 0; i < COUNT; ++i) GetModuleHandleExW(0, NAMES[i], &images[i]);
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
