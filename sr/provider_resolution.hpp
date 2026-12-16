/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string_view>

#include "module_hooks.hpp"
#include "render_size.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_size_queries.hpp"
#endif

namespace renodx::addons::dlss5::sr::provider_resolution {

enum class Kind { FFX, FSR2, FSR3, FSR3_UPSCALER, XESS };
using LegacyEnabled = bool (*)(HMODULE) noexcept;

// Standalone SDK queries carry no context. Require one unambiguous native
// backend for this core generation once the game has attempted creation.
struct Factory {
  enum Api { DX11, DX12, VK } api = DX11;
  uint64_t generation = 0;
  bool operator==(const Factory&) const = default;
};

template <size_t OptionalCount, typename Dispatch>
struct LegacyCore : ModuleHooks<OptionalCount, 3, Dispatch> {
  std::array<std::atomic_uint64_t, LegacyCore::MAX_MODULES> attempted{};

  std::optional<Factory> ActiveFactory(uint64_t generation, const auto& contexts) const noexcept {
    std::optional<Factory> found;
    contexts.for_each([&](const auto& entry) {
      if (entry.first.first != generation) return;
      const auto factory = entry.second.factory;
      found = found && *found != factory ? Factory{} : factory;
    });
    if (found) return found;
    for (const auto& previous : attempted) {
      if (previous.load(std::memory_order_acquire) == generation) return Factory{};
    }
    return std::nullopt;
  }
};

// Match only the public SDK's sibling DLLs before the first Create. A
// renamed library, an EXE or a different directory needs an observed match.
inline bool Siblings(std::wstring_view core, std::wstring_view backend,
                     std::wstring_view core_name, std::wstring_view backend_name) noexcept {
  const auto prefix = core.find_last_of(L"\\/");
  if (prefix == core.npos || backend.find_last_of(L"\\/") != prefix) return false;
  const auto equal = [](std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() && CompareStringOrdinal(a.data(), static_cast<int>(a.size()),
        b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
  };
  return equal(core.substr(0, prefix), backend.substr(0, prefix))
      && equal(core.substr(prefix + 1), core_name) && equal(backend.substr(prefix + 1), backend_name);
}

inline bool InitialFactory(HMODULE core, auto& backends, const wchar_t* core_name, const wchar_t* backend_name) noexcept {
  auto backend = backends.Find(core);
  if (backend.module) return backend.enabled();
  if (core == GetModuleHandleW(nullptr)) return false;
  const auto candidate = GetModuleHandleW(backend_name);
  if (!candidate) return false;
  backend = backends.Find(candidate);
  if (!backend.module || !backend.enabled()) return false;
  wchar_t a[MAX_PATH], b[MAX_PATH];
  const auto na = GetModuleFileNameW(core, a, MAX_PATH);
  const auto nb = GetModuleFileNameW(candidate, b, MAX_PATH);
  return na && nb && na < MAX_PATH && nb < MAX_PATH && Siblings({a, na}, {b, nb}, core_name, backend_name);
}

inline bool Active(auto& backends, uint64_t generation) noexcept {
  if (!generation) return false;
  const auto backend = backends.Find(nullptr, generation);
  return backend.module && backend.enabled();
}

namespace internal {

// The loader and the upscaler may both export the query. Keep the SDK's
// original calculation, including any version selection, inside the scope.
using Queries = ModuleHooks<0, 1, std::nullptr_t>;
inline Queries ffx, xess_optimal;
inline ModuleHooks<0, 1, std::nullptr_t, LegacyEnabled> legacy_ratio, legacy_size;
inline ModuleHooks<1, 1, std::nullptr_t> xess_input;

inline int Quality(const auto& call, const ProviderCallScope& scope) noexcept {
  if (scope.nested || !call.ready) return -1;
  const int requested = RequestedQuality();
  if (requested < 0) return -1;
  if constexpr (std::is_same_v<decltype(call.slot.enabled), LegacyEnabled>) {
    return call.slot.enabled(call.slot.module) ? requested : -1;
  } else {
    return call.slot.enabled() ? requested : -1;
  }
}

// FidelityFX API 1.1.4 and the 4.1.2 upscaler use the same two descriptors.
// The SDK declares dllexport, so only the ABI tests include its headers.
inline constexpr uint64_t GET_RATIO = 0x10002;
inline constexpr uint64_t GET_SIZE = 0x10003;
struct Header {
  uint64_t type;
  Header* next;
};
struct RatioQuery {
  Header header;
  uint32_t mode;
  float* ratio;
};
struct SizeQuery {
  Header header;
  RenderExtent display;
  uint32_t mode;
  uint32_t* width;
  uint32_t* height;
};

inline float SetRatio(int requested, uint32_t mode, float original) noexcept {
  // Unsupported FSR2 modes (including Native AA) return zero. FFX and
  // FSR3 also accept mode zero and report 1.0 for it.
  if (requested < 0 || mode > 4 || !(original >= 1.f && original <= 3.f)) return original;
  const float result = TargetUpscaleRatio(requested);
  RecordRatioQuery(Source::FFX, requested, original, result);
  return result;
}

inline void SetSize(int requested, uint32_t mode, RenderExtent display, uint32_t* width, uint32_t* height) noexcept {
  // ffxQuery permits either output independently. A zero in the receipt
  // means the game didn't ask the provider for that axis.
  if (requested < 0 || mode > 4 || width == height || !display.width || !display.height
      || display.width > INT32_MAX || display.height > INT32_MAX) return;
  const RenderExtent original{width ? *width : 0, height ? *height : 0};
  const RenderExtent target = TargetRenderSize(requested, display);
  if (!target.width || !target.height) return;
  if (width) *width = target.width;
  if (height) *height = target.height;
  RecordSizeQuery(Source::FFX, requested, display, original, {width ? *width : 0, height ? *height : 0});
}

template <size_t Index>
uint32_t Query(void** context, Header* header) noexcept {
  const auto call = ffx.slots[Index].Enter();
  const auto original = reinterpret_cast<uint32_t (*)(void**, Header*)>(call.slot.real[0]);
  if (!original) return 3;  // FFX_API_RETURN_ERROR_RUNTIME_ERROR
  const ProviderCallScope scope;
  // A null context is a supported global query, often made before Create.
  const auto status = original(context, header);
  if (status != 0 || !header) return status;
  if (header->type == GET_RATIO) {
    const auto& args = *reinterpret_cast<const RatioQuery*>(header);
    const int requested = Quality(call, scope);
#if defined(NR_NEXUS_DEV_CONTROL)
    const dev::Capture capture(call.ready && !scope.nested, call.slot.module, args, requested, status);
#endif
    if (requested >= 0 && args.ratio) *args.ratio = SetRatio(requested, args.mode, *args.ratio);
  } else if (header->type == GET_SIZE) {
    const auto& args = *reinterpret_cast<const SizeQuery*>(header);
    const int requested = Quality(call, scope);
#if defined(NR_NEXUS_DEV_CONTROL)
    const dev::Capture capture(call.ready && !scope.nested, call.slot.module, args, requested, status);
#endif
    SetSize(requested, args.mode, args.display, args.width, args.height);
  }
  return status;
}

template <size_t Index>
float Ratio(uint32_t mode) noexcept {
  const auto call = legacy_ratio.slots[Index].Enter();
  const auto original = reinterpret_cast<float (*)(uint32_t)>(call.slot.real[0]);
  if (!original) return 0.f;
  const ProviderCallScope scope;
  const float ratio = original(mode);
  return SetRatio(Quality(call, scope), mode, ratio);
}

template <size_t Index>
int32_t Size(uint32_t* width, uint32_t* height, uint32_t display_width, uint32_t display_height, uint32_t mode) noexcept {
  const auto call = legacy_size.slots[Index].Enter();
  using Function = int32_t (*)(uint32_t*, uint32_t*, uint32_t, uint32_t, uint32_t);
  const auto original = reinterpret_cast<Function>(call.slot.real[0]);
  if (!original) return -1;
  const ProviderCallScope scope;
  const auto status = original(width, height, display_width, display_height, mode);
  if (status == 0) SetSize(Quality(call, scope), mode, {display_width, display_height}, width, height);
  return status;
}

// XeSS-SR 1.x through 3.x use the same pair of uint32_t coordinates for
// all graphics APIs. Leave the driver's DRS bounds intact for fallback.
using OptimalFn = int32_t (*)(void*, const RenderExtent*, uint32_t, RenderExtent*, RenderExtent*, RenderExtent*);

inline void SetInput(int requested, RenderExtent display, RenderExtent* input,
                     const RenderExtent* minimum, const RenderExtent* maximum) noexcept {
  if (input == minimum || input == maximum) return;
  const auto original = *input;
  const auto target = TargetRenderSize(requested, display);
  if (target.width && target.height
      && (!minimum || (target.width >= minimum->width && target.height >= minimum->height))
      && (!maximum || (target.width <= maximum->width && target.height <= maximum->height))) {
    *input = target;
  }
  RecordSizeQuery(Source::XESS, requested, display, original, *input);
}

template <size_t Index>
int32_t Optimal(void* context, const RenderExtent* display, uint32_t mode, RenderExtent* input,
                RenderExtent* minimum, RenderExtent* maximum) noexcept {
  const auto call = xess_optimal.slots[Index].Enter();
  const auto original = reinterpret_cast<OptimalFn>(call.slot.real[0]);
  if (!original) return -1;
  const ProviderCallScope scope;
  const auto status = original(context, display, mode, input, minimum, maximum);
  if (status == 0 && mode >= 100 && mode <= 106 && display && input && display != input) {
    const int requested = Quality(call, scope);
    if (requested >= 0) SetInput(requested, *display, input, minimum, maximum);
  }
  return status;
}

template <size_t Index>
int32_t Input(void* context, const RenderExtent* display, uint32_t mode, RenderExtent* input) noexcept {
  const auto call = xess_input.slots[Index].Enter();
  using Function = int32_t (*)(void*, const RenderExtent*, uint32_t, RenderExtent*);
  const auto original = reinterpret_cast<Function>(call.slot.real[0]);
  if (!original) return -1;
  const ProviderCallScope scope;
  const auto status = original(context, display, mode, input);
  if (status != 0 || mode < 100 || mode > 106 || !display || !input || display == input) return status;
  const int requested = Quality(call, scope);
  if (requested < 0) return status;
  // The old entry point has no range outputs. When both are exported use
  // the range for the actual context (including legacy scaling factors).
  const auto optimal = reinterpret_cast<OptimalFn>(call.slot.optional[0]);
  if (optimal) {
    RenderExtent preferred{}, minimum{}, maximum{};
    if (optimal(context, display, mode, &preferred, &minimum, &maximum) == 0) {
      SetInput(requested, *display, input, &minimum, &maximum);
    }
  } else {
    SetInput(requested, *display, input, nullptr, nullptr);
  }
  return status;
}

}  // namespace internal

inline bool Install(HMODULE module, Kind kind, EnabledFn requested) noexcept {
  if (kind == Kind::FFX) {
    return internal::ffx.Install(module, nullptr, nullptr, requested, {"ffxQuery"}, {}, []<size_t Index>() {
      return std::array{reinterpret_cast<void*>(&internal::Query<Index>)};
    });
  }
  if (kind == Kind::XESS) {
    const bool optimal = internal::xess_optimal.Install(module, nullptr, nullptr, requested,
        {"xessGetOptimalInputResolution"}, {}, []<size_t Index>() {
          return std::array{reinterpret_cast<void*>(&internal::Optimal<Index>)};
        });
    const bool input = internal::xess_input.Install(module, nullptr, nullptr, requested,
        {"xessGetInputResolution"}, {"xessGetOptimalInputResolution"}, []<size_t Index>() {
          return std::array{reinterpret_cast<void*>(&internal::Input<Index>)};
        });
    return optimal || input;
  }
  return false;
}

inline bool Install(HMODULE module, Kind kind, LegacyEnabled requested) noexcept {
  const auto ratio = [&](const char* name) {
    return internal::legacy_ratio.Install(module, nullptr, nullptr, requested, {name}, {}, []<size_t Index>() {
      return std::array{reinterpret_cast<void*>(&internal::Ratio<Index>)};
    });
  };
  const auto size = [&](const char* name) {
    return internal::legacy_size.Install(module, nullptr, nullptr, requested, {name}, {}, []<size_t Index>() {
      return std::array{reinterpret_cast<void*>(&internal::Size<Index>)};
    });
  };
  bool attached = false;
  if (kind == Kind::FSR2) {
    attached |= ratio("ffxFsr2GetUpscaleRatioFromQualityMode");
    attached |= size("ffxFsr2GetRenderResolutionFromQualityMode");
    attached |= ratio("?ffxFsr2GetUpscaleRatioFromQualityMode@@YAMW4FfxFsr2QualityMode@@@Z");
    attached |= size("?ffxFsr2GetRenderResolutionFromQualityMode@@YAHPEAI0IIW4FfxFsr2QualityMode@@@Z");
    attached |= size("?ffxFsr2GetRenderResolutionFromQualityMode@@YAHPEAH0HHW4FfxFsr2QualityMode@@@Z");
  } else if (kind == Kind::FSR3) {
    attached |= ratio("ffxFsr3GetUpscaleRatioFromQualityMode");
    attached |= size("ffxFsr3GetRenderResolutionFromQualityMode");
  } else if (kind == Kind::FSR3_UPSCALER) {
    attached |= ratio("ffxFsr3UpscalerGetUpscaleRatioFromQualityMode");
    attached |= size("ffxFsr3UpscalerGetRenderResolutionFromQualityMode");
  }
  return attached;
}

inline void Sweep() noexcept {
  internal::ffx.Sweep();
  internal::legacy_ratio.Sweep();
  internal::legacy_size.Sweep();
  internal::xess_optimal.Sweep();
  internal::xess_input.Sweep();
}

inline void Uninstall() noexcept {
  internal::xess_input.Uninstall();
  internal::xess_optimal.Uninstall();
  internal::legacy_size.Uninstall();
  internal::legacy_ratio.Uninstall();
  internal::ffx.Uninstall();
}

}  // namespace renodx::addons::dlss5::sr::provider_resolution
