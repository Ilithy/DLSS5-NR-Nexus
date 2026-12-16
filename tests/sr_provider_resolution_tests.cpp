/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <include/reshade.hpp>
#include <ffx_api/ffx_upscale.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "sr/provider_resolution.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
namespace sizes = sr::provider_resolution;
namespace abi = sizes::internal;
using Extent = sr::RenderExtent;
using RatioQuery = ffxQueryDescUpscaleGetUpscaleRatioFromQualityMode;
using SizeQuery = ffxQueryDescUpscaleGetRenderResolutionFromQualityMode;
static_assert(abi::GET_RATIO == FFX_API_QUERY_DESC_TYPE_UPSCALE_GETUPSCALERATIOFROMQUALITYMODE);
static_assert(abi::GET_SIZE == FFX_API_QUERY_DESC_TYPE_UPSCALE_GETRENDERRESOLUTIONFROMQUALITYMODE);
static_assert(sizeof(abi::RatioQuery) == sizeof(RatioQuery));
static_assert(offsetof(abi::RatioQuery, mode) == offsetof(RatioQuery, qualityMode));
static_assert(offsetof(abi::RatioQuery, ratio) == offsetof(RatioQuery, pOutUpscaleRatio));
static_assert(sizeof(abi::SizeQuery) == sizeof(SizeQuery));
static_assert(offsetof(abi::SizeQuery, display) == offsetof(SizeQuery, displayWidth));
static_assert(offsetof(abi::SizeQuery, mode) == offsetof(SizeQuery, qualityMode));
static_assert(offsetof(abi::SizeQuery, width) == offsetof(SizeQuery, pOutRenderWidth));
static_assert(offsetof(abi::SizeQuery, height) == offsetof(SizeQuery, pOutRenderHeight));
static_assert(sizeof(Extent) == 8 && offsetof(Extent, height) == 4);

constexpr Extent DISPLAY{1920, 1080}, GAME{1280, 720}, TARGET{960, 540};
constexpr Extent UPPER{1440, 810};
bool available = true;
bool Enabled() noexcept { return available; }
bool LegacyEnabled(HMODULE module) noexcept { return available && module == GetModuleHandleW(nullptr); }
bool fail = false;
bool fail_range = false;
Extent sdk_minimum = TARGET;
uint32_t optimal_calls = 0;
ffxContext* last_context = nullptr;
ffxApiHeader* last_next = nullptr;
using Ratio = float (*)(uint32_t);
using Size = int32_t (*)(uint32_t*, uint32_t*, uint32_t, uint32_t, uint32_t);
Ratio child_ratio = nullptr;
Size child_size = nullptr;
float inner_ratio = 0.f;
Extent inner_size{};

float SdkRatio(uint32_t mode) {
  constexpr std::array ratios{1.f, 1.5f, 1.7f, 2.f, 3.f};
  return mode < ratios.size() ? ratios[mode] : 1.5f;
}

Extent SdkSize(uint32_t width, uint32_t height, uint32_t mode) {
  const auto ratio = SdkRatio(mode);
  return {static_cast<uint32_t>(static_cast<float>(width) / ratio),
          static_cast<uint32_t>(static_cast<float>(height) / ratio)};
}

template <typename Function>
Function Lookup(const char* name) {
  return reinterpret_cast<Function>(GetProcAddress(GetModuleHandleW(nullptr), name));
}

unsigned QueryCount(sr::Source source) {
  const auto snapshot = sr::SizeQuerySnapshot(source);
  return static_cast<unsigned>(snapshot.size_queries + snapshot.ratio_queries);
}
}  // namespace

// Export real x64 SDK entry signatures and call through GetProcAddress so
// this test checks the installed detours and forwarding, including aliases.
extern "C" {
__declspec(noinline) ffxReturnCode_t ffxQuery(ffxContext* context, ffxQueryDescHeader* desc) {
  if (!desc || fail) return FFX_API_RETURN_ERROR_PARAMETER;
  last_context = context;
  last_next = desc->pNext;
  if (desc->type == abi::GET_RATIO) {
    const auto& args = *reinterpret_cast<RatioQuery*>(desc);
    const auto value = SdkRatio(args.qualityMode);
    if (args.pOutUpscaleRatio) {
      std::memcpy(args.pOutUpscaleRatio, &value, sizeof(value));
    }
  }
  if (desc->type == abi::GET_SIZE) {
    const auto& args = *reinterpret_cast<SizeQuery*>(desc);
    const auto size = SdkSize(args.displayWidth, args.displayHeight, args.qualityMode);
    if (args.pOutRenderWidth) *args.pOutRenderWidth = size.width;
    if (args.pOutRenderHeight) *args.pOutRenderHeight = size.height;
  }
  return FFX_API_RETURN_OK;
}

#define TEST_EXPORT __declspec(dllexport) __declspec(noinline)
TEST_EXPORT float ffxFsr2GetUpscaleRatioFromQualityMode(uint32_t mode) {
  return mode >= 1 && mode <= 4 ? SdkRatio(mode) : 0.f;
}
TEST_EXPORT int32_t ffxFsr2GetRenderResolutionFromQualityMode(
    uint32_t* w, uint32_t* h, uint32_t dw, uint32_t dh, uint32_t mode) {
  if (fail || !w || !h || mode == 0) return -8;
  const auto size = SdkSize(dw, dh, mode);
  *w = size.width;
  *h = size.height;
  return 0;
}
TEST_EXPORT float ffxFsr3UpscalerGetUpscaleRatioFromQualityMode(uint32_t mode) {
  return SdkRatio(mode);
}
TEST_EXPORT int32_t ffxFsr3UpscalerGetRenderResolutionFromQualityMode(
    uint32_t* w, uint32_t* h, uint32_t dw, uint32_t dh, uint32_t mode) {
  const auto size = SdkSize(dw, dh, mode);
  *w = size.width;
  *h = size.height;
  return 0;
}
TEST_EXPORT float ffxFsr3GetUpscaleRatioFromQualityMode(uint32_t mode) {
  inner_ratio = child_ratio(mode);
  return inner_ratio;
}
TEST_EXPORT int32_t ffxFsr3GetRenderResolutionFromQualityMode(uint32_t* w, uint32_t* h, uint32_t dw, uint32_t dh, uint32_t mode) {
  const auto status = child_size(w, h, dw, dh, mode);
  inner_size = {*w, *h};
  return status;
}
TEST_EXPORT int32_t xessGetOptimalInputResolution(void*, const Extent*, uint32_t, Extent* best, Extent* low, Extent* high) {
  ++optimal_calls;
  if (fail) return -7;
  *best = GAME;
  if (low) *low = sdk_minimum;
  if (high) *high = UPPER;
  return fail_range ? -9 : 0;
}
TEST_EXPORT int32_t xessGetInputResolution(void*, const Extent*, uint32_t, Extent* best) {
  if (fail) return -6;
  *best = GAME;
  return 0;
}
#undef TEST_EXPORT
}  // extern "C"

#define CHECK(...) do { if (!(__VA_ARGS__)) { \
  std::fprintf(stderr, "Provider resolution failure at %d: %s\n", __LINE__, #__VA_ARGS__); return 1; } } while (false)

int main() {
  using enum sizes::Kind;
  const auto module = GetModuleHandleW(nullptr);
  const auto query = Lookup<PfnFfxQuery>("ffxQuery");
  const auto ratio2 = Lookup<Ratio>("ffxFsr2GetUpscaleRatioFromQualityMode");
  const auto size2 = Lookup<Size>("ffxFsr2GetRenderResolutionFromQualityMode");
  const auto ratio3 = Lookup<Ratio>("ffxFsr3GetUpscaleRatioFromQualityMode");
  const auto size3 = Lookup<Size>("ffxFsr3GetRenderResolutionFromQualityMode");
  child_ratio = Lookup<Ratio>("ffxFsr3UpscalerGetUpscaleRatioFromQualityMode");
  child_size = Lookup<Size>("ffxFsr3UpscalerGetRenderResolutionFromQualityMode");
  const auto input = Lookup<decltype(&xessGetInputResolution)>("xessGetInputResolution");
  const auto optimal = Lookup<decltype(&xessGetOptimalInputResolution)>("xessGetOptimalInputResolution");
  CHECK(query && ratio2 && size2 && ratio3 && size3 && child_ratio && child_size && input && optimal);
  for (const auto kind : {FFX, XESS}) {
    CHECK(sizes::Install(module, kind, Enabled));
    CHECK(sizes::Install(module, kind, Enabled));
  }
  for (const auto kind : {FSR2, FSR3, FSR3_UPSCALER}) {
    CHECK(sizes::Install(module, kind, LegacyEnabled));
    CHECK(sizes::Install(module, kind, LegacyEnabled));
  }
  constexpr auto core_name = L"ffx_fsr2_api_x64.dll";
  constexpr auto backend_name = L"ffx_fsr2_api_dx12_x64.dll";
  CHECK(sizes::Siblings(L"root/FFX_FSR2_API_X64.dll", L"ROOT/ffx_fsr2_api_dx12_x64.dll", core_name, backend_name));
  CHECK(!sizes::Siblings(L"game/ffx_fsr2_api_x64.dll", L"other/ffx_fsr2_api_dx12_x64.dll", core_name, backend_name));
  CHECK(!sizes::Siblings(L"game/game.exe", L"game/ffx_fsr2_api_dx12_x64.dll", core_name, backend_name));
  CHECK(!sizes::Siblings(L"game/ffx_fsr2_api_x64.dll", L"game/ffx_fsr2_api_vk_x64.dll", core_name, backend_name));
  sizes::Sweep();
  float ratio = 0.f;
  Extent actual{};
  ffxApiHeader version{FFX_API_DESC_TYPE_OVERRIDE_VERSION};
  RatioQuery ratio_query{{abi::GET_RATIO, &version}, 1, &ratio};
  SizeQuery size_query{{abi::GET_SIZE}, DISPLAY.width, DISPLAY.height, 1, &actual.width, &actual.height};
  using enum sr::GameMode;
  const auto configure = [](sr::GameMode mode, uint32_t points) {
    sr::game_ratios[static_cast<size_t>(mode)] = points;
  };
  configure(QUALITY, 5000);
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 1.5f);
  CHECK(QueryCount(sr::Source::FFX) == 0);
  sr::enabled = true;
  configure(QUALITY, 0);
  CHECK(query(nullptr, &size_query.header) == 0 && actual == GAME);
  const auto unmodified = QueryCount(sr::Source::FFX);
  CHECK(unmodified == 1 && sr::SizeQuerySnapshot(sr::Source::FFX).size_basis_points == 0);
  configure(QUALITY, 5000);
  available = false;
  CHECK(ratio2(1) == 1.5f && input(module, &DISPLAY, 103, &actual) == 0 && actual == GAME && !optimal_calls);
  available = true;
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 2.f && !last_context && last_next == &version);
  ffxContext context = module;
  CHECK(query(&context, &size_query.header) == 0 && actual == TARGET && last_context == &context);
  const auto ffx = QueryCount(sr::Source::FFX) - unmodified;
  CHECK(ffx == 2 && sr::SizeQuerySnapshot(sr::Source::FFX).original == GAME);
  CHECK(ratio2(0) == 0.f && ratio2(1) == 2.f);
  CHECK(size2(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 1) == 0 && actual == TARGET);
  const auto fsr2 = QueryCount(sr::Source::FFX) - unmodified - ffx;
  CHECK(fsr2 == 2);
  configure(NATIVE_AA, 5000);
  CHECK(ratio3(0) == 2.f && inner_ratio == 1.f);
  CHECK(size3(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 0) == 0 && actual == TARGET && inner_size == DISPLAY);
  const auto fsr3 = QueryCount(sr::Source::FFX) - unmodified - fsr2 - ffx;
  CHECK(fsr3 == 2);
  configure(NATIVE_AA, 0);
  Extent low{}, high{};
  {
    const sr::ProviderCallScope scope;
    CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == GAME);
  }
  CHECK(input(module, &DISPLAY, 103, &actual) == 0 && actual == TARGET);
  CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == TARGET && low == TARGET && high == UPPER);
  const auto xess = QueryCount(sr::Source::XESS);
  CHECK(xess == 2 && optimal_calls == 3);
  const auto xess_quality = sr::SizeQuerySnapshot(sr::Source::XESS, QUALITY);
  CHECK(xess_quality.minimum == TARGET && xess_quality.maximum == UPPER && xess_quality.size_mode == 103);

  // The same provider can ask for quality at startup and the two DRS
  // endpoints repeatedly. The order must not collapse all three into one.
  sr::global_ratio = 5800;
  for (uint32_t mode : {1u, 1u, 4u, 0u, 4u, 0u}) {
    ratio_query.qualityMode = mode;
    size_query.qualityMode = mode;
    const auto expected = mode == 1 ? TARGET : SdkSize(DISPLAY.width, DISPLAY.height, mode);
    CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == (mode == 1 ? 2.f : SdkRatio(mode)));
    CHECK(query(&context, &size_query.header) == 0 && actual == expected);
    const auto record = sr::SizeQuerySnapshot(sr::Source::FFX);
    CHECK(record.ratio_mode == static_cast<int>(mode) && record.size_mode == record.ratio_mode);
    CHECK(record.ratio_basis_points == (mode == 1 ? 5000u : 0u));
    CHECK(record.size_basis_points == record.ratio_basis_points);
    CHECK(record.returned_ratio == ratio && record.returned == expected);
    CHECK(!record.size_unified && !record.ratio_unified);
  }
  const auto per_mode = sr::SizeQuerySnapshot(sr::Source::FFX, QUALITY);
  CHECK(per_mode.returned == TARGET);
  CHECK(sr::SizeQuerySnapshot(sr::Source::FFX, NATIVE_AA).returned == DISPLAY);
  CHECK(sr::SizeQuerySnapshot(sr::Source::FFX, ULTRA_PERFORMANCE).returned == Extent{640, 360});
  CHECK(ratio2(4) == 3.f && ratio3(0) == 1.f);
  CHECK(size2(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 4) == 0 && actual == Extent{640, 360});

  sr::unified_ratio = true;
  constexpr Extent TRUNCATED{1113, 626}, ROUNDED{1114, 626};
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 10000.f / 5800.f);
  CHECK(query(nullptr, &size_query.header) == 0 && actual == TRUNCATED);
  const auto unified = sr::SizeQuerySnapshot(sr::Source::FFX);
  CHECK(unified.size_unified && unified.ratio_unified);
  CHECK(ratio2(0) == 0.f && ratio2(4) == ratio && ratio3(1) == ratio && child_ratio(0) == ratio);
  CHECK(size2(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 1) == 0 && actual == TRUNCATED);
  CHECK(size3(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 0) == 0 && actual == TRUNCATED);
  CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == ROUNDED);
  CHECK(input(module, &DISPLAY, 106, &actual) == 0 && actual == ROUNDED);
  sr::global_ratio = 0;
  CHECK(ratio2(1) == 1.5f && input(module, &DISPLAY, 103, &actual) == 0 && actual == GAME);
  sr::unified_ratio = false;
  CHECK(ratio2(1) == 2.f && ratio3(0) == 1.f);

  constexpr std::array modes{ULTRA_PERFORMANCE, PERFORMANCE, BALANCED, QUALITY,
                             ULTRA_QUALITY, ULTRA_QUALITY_PLUS, NATIVE_AA};
  constexpr std::array points{5000u, 5100u, 5800u, 6300u, 6900u, 7100u, 7500u};
  for (size_t i = 0; i < modes.size(); ++i) {
    configure(modes[i], points[i]);
  }
  for (size_t i = 0; i < modes.size(); ++i) {
    const auto mode = static_cast<uint32_t>(100 + i);
    const auto expected = sr::TargetRenderSize(points[i], DISPLAY);
    CHECK(input(module, &DISPLAY, mode, &actual) == 0 && actual == expected);
    CHECK(optimal(module, &DISPLAY, mode, &actual, &low, &high) == 0 && actual == expected);
    const auto record = sr::SizeQuerySnapshot(sr::Source::XESS, modes[i]);
    CHECK(record.size_mode == static_cast<int>(mode) && record.size_basis_points == points[i]);
    CHECK(record.original == GAME && record.returned == expected && low == TARGET && high == UPPER);
  }

  configure(QUALITY, 10000);
  CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == GAME && low == TARGET && high == UPPER);
  configure(QUALITY, 3333);
  CHECK(input(module, &DISPLAY, 103, &actual) == 0 && actual == GAME);
  CHECK(sr::SizeQuerySnapshot(sr::Source::XESS).returned == GAME);
  configure(QUALITY, 5800);
  fail_range = true;
  CHECK(input(module, &DISPLAY, 103, &actual) == 0 && actual == GAME);
  CHECK(sr::SizeQuerySnapshot(sr::Source::XESS).minimum == Extent{});
  fail_range = false;
  sdk_minimum = {};
  CHECK(input(module, &DISPLAY, 103, &actual) == 0 && actual == GAME);
  sdk_minimum = TARGET;
  CHECK(optimal(module, &DISPLAY, 103, &actual, nullptr, &high) == 0 && actual == GAME && high == UPPER);
  CHECK(optimal(module, &DISPLAY, 103, &actual, &actual, &high) == 0 && actual == TARGET && high == UPPER);
  CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &low) == 0 && actual == GAME && low == UPPER);
  actual = GAME;
  size_query.qualityMode = 1;
  size_query.pOutRenderWidth = nullptr;
  CHECK(query(nullptr, &size_query.header) == 0 && actual == Extent{GAME.width, TRUNCATED.height});
  CHECK(sr::SizeQuerySnapshot(sr::Source::FFX).returned == Extent{0, TRUNCATED.height});
  const auto ffx_count = QueryCount(sr::Source::FFX);
  const auto xess_count = QueryCount(sr::Source::XESS);
  const auto calls = optimal_calls;
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto before_alias = sizes::dev::Snapshot();
#endif
  SizeQuery in_place{{abi::GET_SIZE}, DISPLAY.width, DISPLAY.height, 1, nullptr, &actual.height};
  in_place.pOutRenderWidth = &in_place.displayWidth;
  CHECK(query(nullptr, &in_place.header) == 0 && in_place.displayWidth == GAME.width && actual.height == GAME.height);
  in_place.displayWidth = DISPLAY.width;
  in_place.pOutRenderWidth = &in_place.displayHeight;
  in_place.pOutRenderHeight = &in_place.displayWidth;
  CHECK(query(nullptr, &in_place.header) == 0);
  CHECK(in_place.displayWidth == GAME.height && in_place.displayHeight == GAME.width);
  // At 1.5x, six display pixels become four. That is also a valid but
  // different game mode and must never select the Ultra Performance ratio.
  in_place = {{abi::GET_SIZE}, DISPLAY.width, 6, 1, &actual.width, &in_place.qualityMode};
  CHECK(query(nullptr, &in_place.header) == 0 && actual.width == GAME.width && in_place.qualityMode == 4);
  RatioQuery in_place_ratio{{abi::GET_RATIO}, 1};
  in_place_ratio.pOutUpscaleRatio = reinterpret_cast<float*>(&in_place_ratio.qualityMode);
  CHECK(query(nullptr, &in_place_ratio.header) == 0 && in_place_ratio.qualityMode == std::bit_cast<uint32_t>(1.5f));
  CHECK(QueryCount(sr::Source::FFX) == ffx_count);
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto after_alias = sizes::dev::Snapshot();
  CHECK(before_alias.size_modes == after_alias.size_modes && before_alias.ratio_modes == after_alias.ratio_modes);
#endif
  CHECK(input(module, &DISPLAY, 999, &actual) == 0 && actual == GAME && optimal_calls == calls);
  ratio_query.qualityMode = 99;
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 1.5f);
  ffxApiHeader other{FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT};
  CHECK(query(nullptr, &other) == 0);
  CHECK(QueryCount(sr::Source::FFX) == ffx_count);
  fail = true;
  ffxApiHeader incomplete{abi::GET_SIZE};
  CHECK(query(nullptr, &incomplete) == FFX_API_RETURN_ERROR_PARAMETER);
  actual = {};
  ratio_query.qualityMode = 1;
  CHECK(query(nullptr, &ratio_query.header) == FFX_API_RETURN_ERROR_PARAMETER && ratio == 1.5f);
  CHECK(size2(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 1) == -8 && actual == Extent{});
  CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == -7 && actual == Extent{});
  CHECK(input(module, &DISPLAY, 103, &actual) == -6 && actual == Extent{} && optimal_calls == calls + 1);
  CHECK(QueryCount(sr::Source::FFX) == ffx_count && QueryCount(sr::Source::XESS) == xess_count);
  fail = false;
  sizes::Uninstall();
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 1.5f && ratio2(1) == 1.5f);
  CHECK(child_ratio(0) == 1.f && optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == GAME);

  // Simulate a 1.0/1.1 export table by leaving the optional symbol unresolved.
  CHECK(abi::xess_input.Install(module, nullptr, nullptr, Enabled,
      {"xessGetInputResolution"}, {"missingOptimalInputResolution"}, []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&abi::Input<Index>)};
      }));
  const auto before_legacy = optimal_calls;
  actual = {};
  CHECK(input(module, &DISPLAY, 103, &actual) == 0 && actual == GAME && optimal_calls == before_legacy);
  const auto legacy = sr::SizeQuerySnapshot(sr::Source::XESS);
  CHECK(legacy.size_queries == xess_count + 1 && legacy.size_mode == 103 && legacy.size_basis_points == 5800);
  CHECK(legacy.original == GAME && legacy.returned == GAME && legacy.minimum == Extent{} && legacy.maximum == Extent{});
  sizes::Uninstall();
  std::printf("SR PROVIDER SIZE PASS ffx=%u fsr2=%u fsr3=%u xess=%u per_mode=%u unified=%u xess_modes=%zu legacy_width=%u\n",
              ffx, fsr2, fsr3, xess, per_mode.size_basis_points, unified.ratio_basis_points, modes.size(), legacy.returned.width);
}
