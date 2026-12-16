/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <sr/driver.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
namespace sr = renodx::addons::dlss5::sr;
using sr::internal::OverrideQuery;

constexpr uint64_t EVALUATED = 1 << 10;
constexpr uint64_t DLL_LOADED = 1 << 3;
constexpr uint64_t DLL_SELECTED = 1 << 4;
constexpr uint64_t PRESET = 1 << 5;
constexpr uint64_t MODE = 1 << 6;
constexpr uint64_t RATIO = 1 << 7;
constexpr uint64_t DLAA = 1 << 14;

OverrideQuery feedback;
int32_t first_result = 0;
int calls = 0;
bool correct_request = true;

int32_t __cdecl FakeRead(OverrideQuery* input) {
  ++calls;
  correct_request &= input->version == (calls == 1 ? 0x20060u : 0x10040u)
      && input->process_id == GetCurrentProcessId() && input->sr_mask == 0 && input->rr_mask == 0
      && input->fg_mask == 0 && input->preset == 0 && input->quality == 0 && input->ratio == 0.f
      && std::ranges::all_of(input->unused, [](uint32_t value) { return value == 0; });
  *input = feedback;
  return (calls == 1 ? first_result : 0);
}
}  // namespace

int main() try {
  const auto require = [](bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
  };
  const auto read = [&](int32_t result = 0) {
    calls = 0;
    first_result = result;
    auto status = sr::internal::ReadOverride(FakeRead);
    require(correct_request && calls == (result == -9 ? 2 : 1), "Wrong process, ABI, retry or reserved fields");
    return status;
  };
  feedback = {.sr_mask = EVALUATED | PRESET | MODE | RATIO | DLAA, .fg_mask = PRESET,
              .ratio = 0.5f, .quality = 0, .preset = 11};
  const auto confirmed = read();
  require(confirmed.available && confirmed.evaluated && confirmed.preset_overridden && confirmed.quality_overridden
              && confirmed.ratio_overridden && confirmed.dlaa_overridden && !confirmed.failed && !confirmed.ambiguous
              && confirmed.preset == 11 && confirmed.quality == 0 && confirmed.ratio == 0.5f,
          "SR evaluation with override feedback");
  require(!confirmed.dll_loaded && !confirmed.dll_selected, "Preset feedback inferred a DLL override");
  feedback.sr_mask |= DLL_LOADED;
  feedback.rr_mask = DLL_LOADED | DLL_SELECTED;
  const auto loaded = read();
  require(loaded.dll_loaded && !loaded.dll_selected && !loaded.ambiguous && loaded.preset == 11,
          "SR load or RR selection mistaken for SR selection");
  feedback.sr_mask |= DLL_SELECTED;
  const auto legacy = read(-9);
  require(legacy.preset == 11 && legacy.dll_loaded && legacy.dll_selected, "Older driver ABI");
  const auto failed = read(-5);
  require(!failed.available && failed.result == -5 && failed.preset == -1 && failed.sr_mask == 0
              && !failed.dll_loaded && !failed.dll_selected,
          "Failed read retained output");
  require(!sr::internal::ReadOverride(nullptr).available, "Missing NVAPI function");
  feedback.rr_mask = EVALUATED;
  const auto shared = read();
  require(shared.ambiguous && shared.dll_loaded && shared.dll_selected
              && shared.preset_overridden && shared.preset == -1 && shared.quality == -1
              && shared.ratio == 0.f, "RR and SR share the value fields");
  feedback.rr_mask = 0;
  for (uint32_t bit = 16; bit <= 20; ++bit) {
    feedback.sr_mask = EVALUATED | PRESET | DLL_LOADED | DLL_SELECTED | (1ull << bit);
    const auto error = read();
    require(error.failed && error.preset == -1 && !error.dll_loaded && !error.dll_selected
                && error.sr_mask == feedback.sr_mask, "SR override failure treated as applied");
  }
  feedback = {.sr_mask = EVALUATED | DLL_SELECTED, .rr_mask = 1ull << 20};
  const auto selected = read();
  require(selected.dll_selected && !selected.dll_loaded && !selected.failed && !selected.preset_overridden,
          "SR DLL selection depended on an unrelated RR failure or invented other feedback");
  // The runtime confirmed preset M for both creates even though the second
  // driver's process report no longer included CREATED or EVALUATE.
  feedback = {.sr_mask = 0x63f, .rr_mask = 0x1f, .preset = 13};
  require(read().preset == 13, "Override while the driver reports evaluation");
  feedback.sr_mask = 0x3f;
  const auto rebuilt = read();
  require(rebuilt.dll_loaded && rebuilt.dll_selected && rebuilt.preset_overridden
              && rebuilt.preset == 13 && !rebuilt.evaluated,
          "Driver override lost across a rebuild or treated as evaluation");
  feedback.sr_mask = EVALUATED;
  const auto normal = read();
  require(!normal.preset_overridden && normal.preset == 13 && normal.quality == -1,
          "A reported SR preset was hidden or treated as an override");
  feedback.sr_mask = 0;
  require(read().preset == -1, "Stale preset without current SR feedback");
  // Observed after clearing only the driver's preset override.
  feedback = {.sr_mask = 0x41f, .rr_mask = 0x1f};
  const auto dll_only = read();
  require(dll_only.evaluated && dll_only.dll_loaded && dll_only.dll_selected
              && !dll_only.preset_overridden && dll_only.preset == -1,
          "DLL selection with an empty driver field inferred a preset");
  feedback = {.rr_mask = PRESET | EVALUATED | DLL_LOADED | DLL_SELECTED,
              .fg_mask = EVALUATED | MODE | DLL_LOADED | DLL_SELECTED, .preset = 13};
  const auto other = read();
  require(!other.evaluated && !other.dll_loaded && !other.dll_selected
              && !other.preset_overridden && !other.quality_overridden && other.preset == -1,
          "RR or FG feedback mistaken for SR");
  feedback = {.sr_mask = EVALUATED | PRESET | MODE | RATIO, .ratio = std::numeric_limits<float>::infinity(),
              .quality = UINT32_MAX, .preset = 0xffffff};
  const auto selectors = read();
  require(selectors.preset_overridden && selectors.preset == -1 && selectors.quality == -1 && selectors.ratio == 0.f,
          "Latest or invalid feedback invented a model, mode or ratio");

  auto& cache = sr::internal::driver_cache;
  require(!cache.Begin(1000), "No SR evaluation requested a query");
  sr::RequestDriverRefresh();
  require(cache.Begin(1000), "Missing first query");
  sr::InvalidateDriverStatus();
  sr::RequestDriverRefresh();
  require(!cache.Begin(1100), "Second query while the first one is in flight");
  cache.Publish(confirmed);
  require(!sr::DriverSnapshot().available && !cache.Begin(1100) && cache.Begin(2000),
          "Feature switch leaked a stale result or bypassed the query rate limit");
  cache.Publish(confirmed);
  sr::RequestDriverRefresh();
  require(sr::DriverSnapshot().preset == 11 && !cache.Begin(2999) && cache.Begin(3000), "Cache or throttle failure");
  cache.Publish(failed);
  require(!sr::DriverSnapshot().available, "Old successful result after NVAPI failure");
  std::cout << "sr-driver: override=verified rr=ambiguous failure=unknown abi=2,1 stale=rejected\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
