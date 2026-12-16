/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <include/reshade.hpp>
#include <ffx_api/ffx_upscale.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>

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
uint32_t optimal_calls = 0;
ffxContext* last_context = nullptr;
ffxApiHeader* last_next = nullptr;
using Ratio = float (*)(uint32_t);
using Size = int32_t (*)(uint32_t*, uint32_t*, uint32_t, uint32_t, uint32_t);
Ratio child_ratio = nullptr;
Size child_size = nullptr;
float inner_ratio = 0.f;
Extent inner_size{};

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
    if (args.pOutUpscaleRatio) *args.pOutUpscaleRatio = 1.5f;
  }
  if (desc->type == abi::GET_SIZE) {
    const auto& args = *reinterpret_cast<SizeQuery*>(desc);
    if (args.pOutRenderWidth) *args.pOutRenderWidth = GAME.width;
    if (args.pOutRenderHeight) *args.pOutRenderHeight = GAME.height;
  }
  return FFX_API_RETURN_OK;
}

#define TEST_EXPORT __declspec(dllexport) __declspec(noinline)
TEST_EXPORT float ffxFsr2GetUpscaleRatioFromQualityMode(uint32_t mode) {
  return mode >= 1 && mode <= 4 ? 1.5f : 0.f;
}
TEST_EXPORT int32_t ffxFsr2GetRenderResolutionFromQualityMode(uint32_t* w, uint32_t* h, uint32_t, uint32_t, uint32_t mode) {
  if (fail || !w || !h || mode == 0) return -8;
  *w = GAME.width;
  *h = GAME.height;
  return 0;
}
TEST_EXPORT float ffxFsr3UpscalerGetUpscaleRatioFromQualityMode(uint32_t mode) {
  return mode == 0 ? 1.f : 1.5f;
}
TEST_EXPORT int32_t ffxFsr3UpscalerGetRenderResolutionFromQualityMode(
    uint32_t* w, uint32_t* h, uint32_t dw, uint32_t dh, uint32_t mode) {
  *w = mode == 0 ? dw : GAME.width;
  *h = mode == 0 ? dh : GAME.height;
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
  *low = TARGET;
  *high = UPPER;
  return 0;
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
  sr::quality_mode = 1;
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 1.5f);
  sr::enabled = true;
  sr::quality_mode = 0;
  CHECK(query(nullptr, &size_query.header) == 0 && actual == GAME);
  sr::quality_mode = 1;
  available = false;
  CHECK(ratio2(1) == 1.5f && input(module, &DISPLAY, 103, &actual) == 0 && actual == GAME && !optimal_calls);
  available = true;
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 2.f && !last_context && last_next == &version);
  ffxContext context = module;
  CHECK(query(&context, &size_query.header) == 0 && actual == TARGET && last_context == &context);
  const auto ffx = QueryCount(sr::Source::FFX);
  CHECK(ffx == 2 && sr::SizeQuerySnapshot(sr::Source::FFX).original == GAME);
  CHECK(ratio2(0) == 0.f && ratio2(1) == 2.f);
  CHECK(size2(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 1) == 0 && actual == TARGET);
  const auto fsr2 = QueryCount(sr::Source::FFX) - ffx;
  CHECK(fsr2 == 2);
  CHECK(ratio3(0) == 2.f && inner_ratio == 1.f);
  CHECK(size3(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 0) == 0 && actual == TARGET && inner_size == DISPLAY);
  const auto fsr3 = QueryCount(sr::Source::FFX) - fsr2 - ffx;
  CHECK(fsr3 == 2);
  Extent low{}, high{};
  {
    const sr::ProviderCallScope scope;
    CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == GAME);
  }
  CHECK(input(module, &DISPLAY, 103, &actual) == 0 && actual == TARGET);
  CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == TARGET && low == TARGET && high == UPPER);
  const auto xess = QueryCount(sr::Source::XESS);
  CHECK(xess == 2 && optimal_calls == 3);
  sr::quality_mode = 6;
  CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == GAME && low == TARGET && high == UPPER);
  CHECK(input(module, &DISPLAY, 103, &actual) == 0 && actual == GAME);
  CHECK(sr::SizeQuerySnapshot(sr::Source::XESS).returned == GAME);
  CHECK(input(module, &DISPLAY, 999, &actual) == 0 && actual == GAME && optimal_calls == 5);
  size_query.pOutRenderWidth = nullptr;
  CHECK(query(nullptr, &size_query.header) == 0 && actual == Extent{GAME.width, DISPLAY.height});
  ratio_query.qualityMode = 99;
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 1.5f);
  ffxApiHeader other{FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT};
  CHECK(query(nullptr, &other) == 0);
  CHECK(QueryCount(sr::Source::FFX) == 7);
  fail = true;
  actual = {};
  ratio_query.qualityMode = 1;
  CHECK(query(nullptr, &ratio_query.header) == FFX_API_RETURN_ERROR_PARAMETER && ratio == 1.5f);
  CHECK(size2(&actual.width, &actual.height, DISPLAY.width, DISPLAY.height, 1) == -8 && actual == Extent{});
  CHECK(optimal(module, &DISPLAY, 103, &actual, &low, &high) == -7 && actual == Extent{});
  CHECK(input(module, &DISPLAY, 103, &actual) == -6 && actual == Extent{} && optimal_calls == 6);
  CHECK(QueryCount(sr::Source::FFX) == 7 && QueryCount(sr::Source::XESS) == 4);
  fail = false;
  sizes::Uninstall();
  CHECK(query(nullptr, &ratio_query.header) == 0 && ratio == 1.5f && ratio2(1) == 1.5f);
  CHECK(child_ratio(0) == 1.f && optimal(module, &DISPLAY, 103, &actual, &low, &high) == 0 && actual == GAME);
  std::printf("SR PROVIDER SIZE PASS ffx=%u fsr2=%u fsr3=%u xess=%u\n", ffx, fsr2, fsr3, xess);
}
