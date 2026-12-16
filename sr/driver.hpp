// SPDX-FileCopyrightText: Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <shared_mutex>

namespace renodx::addons::dlss5::sr {

// Process-level feedback only. It cannot identify an individual NGX handle or
// confirm a model from an application's creation hint.
struct DriverStatus {
  bool available = false;
  bool evaluated = false;
  bool dll_loaded = false;
  bool dll_selected = false;
  bool preset_overridden = false;
  bool quality_overridden = false;
  bool ratio_overridden = false;
  bool dlaa_overridden = false;
  bool failed = false;
  bool ambiguous = false;
  int preset = -1;
  int quality = -1;
  float ratio = 0.f;
  uint64_t sr_mask = 0;
  uint64_t rr_mask = 0;
  uint32_t reported_preset = 0;
  uint32_t reported_mode = 0;
  float reported_ratio = 0.f;
  int32_t result = -3;
};

namespace internal {

// The NVAPI V1 and V2 override queries have a common prefix. Keep the FG
// outputs and the reserved tail opaque. See the pinned ABI in THIRD_PARTY_NOTICES.md.
struct OverrideQuery {
  uint32_t version = 0;
  uint32_t process_id = 0;
  uint64_t sr_mask = 0;
  uint64_t rr_mask = 0;
  uint64_t fg_mask = 0;
  float ratio = 0.f;
  uint32_t quality = 0;
  uint32_t preset = 0;
  uint32_t unused[13] = {};
};

static_assert(sizeof(OverrideQuery) == 96 && offsetof(OverrideQuery, preset) == 40);
using GetOverride = int32_t(__cdecl*)(OverrideQuery*);

inline DriverStatus ReadOverride(GetOverride read) noexcept {
  if (read == nullptr) return {};
  OverrideQuery query{.version = (2u << 16) | sizeof(OverrideQuery), .process_id = GetCurrentProcessId()};
  auto result = read(&query);
  if (result == -9) {  // NVAPI_INCOMPATIBLE_STRUCT_VERSION
    query = {.version = (1u << 16) | 64u, .process_id = GetCurrentProcessId()};
    result = read(&query);
  }
  if (result != 0) return {.result = result};

  constexpr uint64_t DLL_LOADED = 1u << 3;
  constexpr uint64_t DLL_SELECTED = 1u << 4;
  constexpr uint64_t PRESET = 1u << 5;
  constexpr uint64_t PERFORMANCE_MODE = 1u << 6;
  constexpr uint64_t RATIO = 1u << 7;
  constexpr uint64_t CREATED = 1u << 9;
  constexpr uint64_t EVALUATE = 1u << 10;
  constexpr uint64_t DLAA = 1u << 14;
  constexpr uint64_t ERRORS = 0x1fu << 16;
  DriverStatus status{
      .available = true,
      .evaluated = (query.sr_mask & EVALUATE) != 0,
      .preset_overridden = (query.sr_mask & PRESET) != 0,
      .quality_overridden = (query.sr_mask & PERFORMANCE_MODE) != 0,
      .ratio_overridden = (query.sr_mask & RATIO) != 0,
      .dlaa_overridden = (query.sr_mask & DLAA) != 0,
      .failed = (query.sr_mask & ERRORS) != 0,
      .ambiguous = (query.rr_mask & (PRESET | PERFORMANCE_MODE | RATIO | CREATED | EVALUATE | DLAA)) != 0,
      .sr_mask = query.sr_mask,
      .rr_mask = query.rr_mask,
      .reported_preset = query.preset,
      .reported_mode = query.quality,
      .reported_ratio = query.ratio,
      .result = result};
  if (status.failed) return status;
  // DLL selection has its own SR feedback bits, even when RR also runs.
  // Loading alone does not establish selection or identify an image path.
  status.dll_loaded = (query.sr_mask & DLL_LOADED) != 0;
  status.dll_selected = (query.sr_mask & DLL_SELECTED) != 0;
  // Rebuilding SR can clear the process-wide EVALUATE bit while NVAPI
  // continues to report the applied override. The caller separately checks
  // its live feature's Evaluate result. RR shares these value fields.
  if (status.ambiguous) return status;
  // A valid RenderPreset on evaluated SR is also reportable without an
  // override. "Latest" is a selector, not a model. Zero is a valid mode
  // (Performance), so only consume that field with explicit mode feedback.
  if ((status.preset_overridden || status.evaluated) && query.preset >= 1 && query.preset <= 15) {
    status.preset = static_cast<int>(query.preset);
  }
  if (status.quality_overridden && query.quality <= 6) {
    status.quality = static_cast<int>(query.quality);
  }
  if (status.ratio_overridden && std::isfinite(query.ratio) && query.ratio > 0.f) {
    status.ratio = query.ratio;
  }
  return status;
}

struct DriverCache {
  std::shared_mutex mutex;
  DriverStatus status;
  uint64_t generation = 0;
  uint64_t pending_generation = 0;
  uint64_t next_query_ms = 0;
  bool busy = false;
  std::atomic_bool requested = false;

  bool Begin(uint64_t now_ms) noexcept {
    if (!requested.load(std::memory_order_relaxed)) return false;
    std::unique_lock lock(mutex, std::try_to_lock);
    if (!lock || busy || now_ms < next_query_ms || !requested.exchange(false, std::memory_order_relaxed)) return false;
    busy = true;
    pending_generation = generation;
    next_query_ms = now_ms + 1000;
    return true;
  }

  void Publish(const DriverStatus& sample) noexcept {
    std::unique_lock lock(mutex);
    if (generation == pending_generation) {
      status = sample;
    }
    busy = false;
  }
};

inline DriverCache driver_cache;

}  // namespace internal

inline DriverStatus DriverSnapshot() noexcept {
  std::shared_lock lock(internal::driver_cache.mutex);
  return internal::driver_cache.status;
}

inline void InvalidateDriverStatus() noexcept {
  auto& cache = internal::driver_cache;
  std::unique_lock lock(cache.mutex);
  ++cache.generation;
  cache.status = {};
  // Multiple SR handles can alternate every frame. Leave the process-level
  // rate limit intact while discarding replies from the previous handle.
  cache.requested.store(false, std::memory_order_relaxed);
}

inline void RequestDriverRefresh() noexcept {
  internal::driver_cache.requested.store(true, std::memory_order_relaxed);
}

// Called on Present, outside the NGX and runtime locks. Keep module loading
// and NVAPI calls off both Evaluate and the UI thread.
inline void PumpDriverRefresh() noexcept {
  if (!internal::driver_cache.Begin(GetTickCount64())) return;
  const auto worker = +[](PTP_CALLBACK_INSTANCE instance, void* context) noexcept {
    FreeLibraryWhenCallbackReturns(instance, static_cast<HMODULE>(context));
    DriverStatus sample{.result = -2};
    wchar_t path[MAX_PATH]{};
    constexpr wchar_t DLL_NAME[] = L"\\nvapi64.dll";
    const auto length = GetSystemDirectoryW(path, MAX_PATH);
    if (length != 0 && length <= std::size(path) - std::size(DLL_NAME)) {
      std::copy_n(DLL_NAME, std::size(DLL_NAME), path + length);
      // The game may already have a different module with this basename.
      if (const auto library = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        using QueryInterface = void*(__cdecl*)(uint32_t);
        using LibraryCall = int32_t(__cdecl*)();
        sample.result = -3;
        if (const auto query = std::bit_cast<QueryInterface>(GetProcAddress(library, "nvapi_QueryInterface"))) {
          const auto initialize = reinterpret_cast<LibraryCall>(query(0x0150e828));
          const auto unload = reinterpret_cast<LibraryCall>(query(0xd22bdd7e));
          if (initialize != nullptr && unload != nullptr) {
            sample.result = initialize();
            if (sample.result == 0) {
              sample = internal::ReadOverride(reinterpret_cast<internal::GetOverride>(query(0x3fd96fba)));
              unload();
            }
          }
        }
        FreeLibrary(library);
      }
    }
    internal::driver_cache.Publish(sample);
  };
  HMODULE self = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(worker), &self)) {
    if (TrySubmitThreadpoolCallback(worker, self, nullptr)) return;
    FreeLibrary(self);
  }
  internal::driver_cache.Publish({});
}

}  // namespace renodx::addons::dlss5::sr
