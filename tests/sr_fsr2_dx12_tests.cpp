/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <include/reshade.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

#include "sr/fsr2.hpp"
#include "sr/fsr2_clock.hpp"

// Standalone FSR 2.0 release and 2.1/2.2 x64 wire fixtures. Export the
// C++ names used by statically linked UE games and enter through Detours.
struct FfxFsr2Context {};
struct FfxFsr2Interface {
  uintptr_t functions[12]{};
  void* scratch{};
  size_t bytes{};
};
struct FfxFsr2ContextDescription {
  uint32_t flags, width, height, output_width, output_height;
  FfxFsr2Interface table;
  void* device;
};
struct FfxFsr2DispatchDescription;

namespace {
namespace sr = renodx::addons::dlss5::sr;
using Microsoft::WRL::ComPtr;

template <size_t Stride>
struct Frame {
  void* commands;
  std::array<std::byte, Stride> textures[7];
  float x, y, scale_x, scale_y;
  uint32_t width, height;
  bool sharpen;
  float sharpness, milliseconds, exposure;
  bool reset;
  float near_plane, far_plane, angle;

  void Bind(size_t slot, ID3D12Resource* texture, uint32_t state) {
    const auto info = texture->GetDesc();
    const uint32_t properties[]{2, 0, static_cast<uint32_t>(info.Width), info.Height, 1, 1, 0, state};
    const uint64_t mapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    auto* data = textures[slot].data();
    std::memcpy(data, &texture, sizeof(texture));
    std::memcpy(data + Stride - 48, properties, sizeof(properties));
    std::memcpy(data + Stride - 8, &mapping, sizeof(mapping));
  }
};
struct Extended {
  Frame<184> input;
  float meters;
  bool reactive;
  alignas(8) std::byte opaque[184];
  float thresholds[4];
};
static_assert(sizeof(Frame<56>) == 456 && sizeof(Frame<184>) == 1352 && sizeof(Extended) == 1560);
static_assert(sizeof(FfxFsr2ContextDescription) == 144);
static_assert(offsetof(Frame<56>, reset) == 440 && offsetof(Frame<184>, reset) == 1336);

bool fixture_requested = true;
int create_count = 0, destroy_count = 0, original_count = 0, replaced_count = 0;
int failed_count = 0, retired_count = 0, bypass_count = 0;
int interface_result = 0;
int original_error = 0;
uintptr_t retired_id = 0;
const void* original_argument = nullptr;
bool observed_reset = false, extended_tail_default = false;
size_t current_size = sizeof(Frame<56>);
sr::FrameDx12 accepted;
sr::DispatchResult dispatch_result = sr::DispatchResult::SUCCESS;

bool Enabled() noexcept { return fixture_requested; }
void Retire(sr::Source source, uintptr_t context) noexcept {
  if (source == sr::Source::FFX && context != 0) {
    retired_id = context;
    ++retired_count;
  }
}
sr::DispatchResult Evaluate(const sr::FrameDx12& frame) noexcept {
  accepted = frame;
  if (dispatch_result == sr::DispatchResult::SUCCESS) ++replaced_count;
  if (dispatch_result == sr::DispatchResult::FAILED) ++failed_count;
  if (dispatch_result == sr::DispatchResult::BYPASS) ++bypass_count;
  return dispatch_result;
}
}  // namespace

extern "C" __declspec(dllexport) __declspec(noinline) float ffxFsr2GetUpscaleRatioFromQualityMode(uint32_t mode) {
  return mode == 1 ? 1.5f : 0.f;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2GetInterfaceDX12(
    FfxFsr2Interface* output, ID3D12Device*, void* scratch, size_t bytes) {
  for (uintptr_t i = 0; i < 12; ++i) output->functions[i] = i + 1;
  output->scratch = scratch;
  output->bytes = bytes;
  return interface_result;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextCreate(
    FfxFsr2Context*, const FfxFsr2ContextDescription*) {
  ++create_count;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextDestroy(FfxFsr2Context*) {
  ++destroy_count;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextDispatch(
    FfxFsr2Context*, const FfxFsr2DispatchDescription* input) {
  original_argument = input;
  if (original_error != 0) return original_error;
  ++original_count;
  const auto* bytes = reinterpret_cast<const std::byte*>(input);
  observed_reset = bytes[current_size == 456 ? 440 : 1336] == std::byte{1};
  if (current_size == sizeof(Extended)) {
    Extended copy;
    std::memcpy(&copy, bytes, sizeof(copy));
    extended_tail_default = !copy.reactive && copy.meters == 0.f;
  }
  return 0;
}

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FSR2 test failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

static int CheckFrameClock() {
  using namespace std::chrono_literals;
  using FrameClock = sr::fsr2::FrameClock;
  using Unit = FrameClock::Unit;
  const FrameClock::Clock::time_point start{};
  FrameClock seconds;
  FrameClock milliseconds;
  FrameClock fast;
  // The first dispatch establishes a time anchor, not the unit.
  CHECK(seconds.Observe(0.011f, start) == 0.011f);
  CHECK(seconds.Observe(0.011577599f, start + 11ms) == 0.011577599f);
  CHECK(seconds.Observe(0.011617001f, start + 25ms) == 0.011617001f);
  CHECK(seconds.unit == Unit::UNKNOWN);
  CHECK(std::abs(seconds.Observe(0.011550996f, start + 37ms) - 11.550996f) < 0.00001f);
  CHECK(seconds.unit == Unit::SECONDS);
  for (int i = 0; i < 6; ++i) {
    CHECK(milliseconds.Observe(11.5f, start + i * 11500us) == 11.5f);
    CHECK(fast.Observe(0.0115f, start + i * 11500ns) == 0.0115f);
  }
  CHECK(milliseconds.unit == Unit::MILLISECONDS && fast.unit == Unit::MILLISECONDS);
  CHECK(seconds.Observe(16.f, start + 53ms) == 16.f && seconds.unit == Unit::UNKNOWN);
  CHECK(seconds.Observe(0.016f, start + 69ms) == 0.016f);
  CHECK(seconds.Observe(0.016f, start + 85ms) == 0.016f);
  CHECK(seconds.Observe(0.016f, start + 101ms) == 16.f);
  CHECK(seconds.Observe(0.016f, start + 3s) == 0.016f && seconds.unit == Unit::UNKNOWN);
  CHECK(seconds.Observe(0.016f, start + 3s) == 0.016f);
  CHECK(seconds.Observe(0.016f, start + 2s) == 0.016f && seconds.unit == Unit::UNKNOWN);
  CHECK(milliseconds.Observe(0.f, start + 80ms) == 0.f && milliseconds.unit == Unit::UNKNOWN);
  CHECK(milliseconds.Observe(-1.f, start + 91ms) == -1.f);
  CHECK(std::isnan(milliseconds.Observe(std::numeric_limits<float>::quiet_NaN(), start + 102ms)));
  CHECK(std::isinf(milliseconds.Observe(std::numeric_limits<float>::infinity(), start + 113ms)));
  CHECK(milliseconds.unit == Unit::UNKNOWN);
  return 0;
}

int main() {
  CHECK(CheckFrameClock() == 0);
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> warp;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
  CHECK(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
  CHECK(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
  CHECK(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
  CHECK(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                           IID_PPV_ARGS(&commands))));
  const auto texture = [&](uint32_t width, uint32_t height, DXGI_FORMAT format) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC info{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = width, .Height = height,
        .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {.Count = 1},
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    ComPtr<ID3D12Resource> image;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &info, D3D12_RESOURCE_STATE_COMMON,
                                    nullptr, IID_PPV_ARGS(&image));
    return image;
  };
  const auto color = texture(96, 54, DXGI_FORMAT_R16G16B16A16_FLOAT);
  const auto depth = texture(96, 54, DXGI_FORMAT_R32_FLOAT);
  const auto motion = texture(96, 54, DXGI_FORMAT_R16G16_FLOAT);
  const auto full_motion = texture(144, 81, DXGI_FORMAT_R16G16_FLOAT);
  const auto exposure = texture(1, 1, DXGI_FORMAT_R32_FLOAT);
  const auto bias = texture(96, 54, DXGI_FORMAT_R8_UNORM);
  const auto output = texture(144, 81, DXGI_FORMAT_R16G16B16A16_FLOAT);
  CHECK(color && depth && motion && full_motion && exposure && bias && output);
  const auto make = [&]<size_t Stride>() {
    Frame<Stride> frame{.commands = commands.Get(), .x = 0.125f, .y = -0.25f, .scale_x = 96.f, .scale_y = -54.f,
                        .width = 96, .height = 54, .milliseconds = 11.f, .exposure = 2.f};
    frame.Bind(0, color.Get(), 2);
    frame.Bind(1, depth.Get(), 2);
    frame.Bind(2, motion.Get(), 2);
    frame.Bind(3, exposure.Get(), 2);
    frame.Bind(4, bias.Get(), 2);
    frame.Bind(6, output.Get(), 1);
    return frame;
  };
  auto compact = make.operator()<56>();
  auto named = make.operator()<184>();
  auto ambiguous = compact;
  for (size_t i = 0; i < 2; ++i) {
    const size_t offset = 8 + 184 * i + 136;
    std::memcpy(reinterpret_cast<std::byte*>(&ambiguous) + offset,
                reinterpret_cast<const std::byte*>(&named) + offset, 24);
  }
  CHECK(sr::fsr2::abi::Request::Identify(&ambiguous) == 0);
  FfxFsr2Context context;
  FfxFsr2ContextDescription creation{.flags = 1 | 4 | 8 | 64, .width = 96, .height = 54,
                                     .output_width = 144, .output_height = 81, .device = device.Get()};
  const auto module = GetModuleHandleW(nullptr);
  // Enter through the public exports. Whole-program optimization can
  // specialize a local noinline fixture with unused pointer arguments.
  const auto get_interface = reinterpret_cast<decltype(&ffxFsr2GetInterfaceDX12)>(GetProcAddress(
      module, "?ffxFsr2GetInterfaceDX12@@YAHPEAUFfxFsr2Interface@@PEAUID3D12Device@@PEAX_K@Z"));
  const auto create = reinterpret_cast<decltype(&ffxFsr2ContextCreate)>(GetProcAddress(
      module, "?ffxFsr2ContextCreate@@YAHPEAUFfxFsr2Context@@PEBUFfxFsr2ContextDescription@@@Z"));
  const auto destroy = reinterpret_cast<decltype(&ffxFsr2ContextDestroy)>(GetProcAddress(
      module, "?ffxFsr2ContextDestroy@@YAHPEAUFfxFsr2Context@@@Z"));
  const auto game_dispatch = reinterpret_cast<decltype(&ffxFsr2ContextDispatch)>(GetProcAddress(
      module, "?ffxFsr2ContextDispatch@@YAHPEAUFfxFsr2Context@@PEBUFfxFsr2DispatchDescription@@@Z"));
  CHECK(get_interface && create && destroy && game_dispatch);
  CHECK(!sr::fsr2::Install(nullptr, Evaluate, Retire, Enabled));
  CHECK(sr::fsr2::Install(module, Evaluate, Retire, Enabled));
  CHECK(sr::fsr2::Install(module, Evaluate, Retire, Enabled));
  const auto ratio = reinterpret_cast<decltype(&ffxFsr2GetUpscaleRatioFromQualityMode)>(
      GetProcAddress(module, "ffxFsr2GetUpscaleRatioFromQualityMode"));
  sr::enabled = true;
  sr::game_ratios[static_cast<size_t>(sr::GameMode::QUALITY)] = 5000;
  CHECK(ratio && ratio(1) == 2.f);
  const auto dispatch = [&](const auto& input) {
    current_size = sizeof(input);
    return game_dispatch(&context, reinterpret_cast<const FfxFsr2DispatchDescription*>(&input));
  };
  CHECK(dispatch(compact) == 0 && original_count == 1);  // No observed creation.
  interface_result = 1;
  CHECK(get_interface(&creation.table, device.Get(), &context, 1) == 1);
  CHECK(create(&context, &creation) == 0);
  CHECK(ratio(1) == 1.5f);
  auto opaque = compact;
  opaque.commands = &context;  // Not a COM object.
  fixture_requested = false;
  original_error = -3;
  CHECK(dispatch(opaque) == -3 && original_argument == &opaque);
  original_error = 0;
  CHECK(dispatch(opaque) == 0 && original_count == 2 && replaced_count == 0 && original_argument == &opaque);
  CHECK(destroy(&context) == 0 && retired_count == 0);
  interface_result = 0;
  CHECK(get_interface(&creation.table, device.Get(), &context, 1) == 0);
  CHECK(sr::fsr2::dx12::interfaces.size() == 1);
  ++creation.table.functions[5];
  CHECK(create(&context, &creation) == 0);
  fixture_requested = true;
  auto unmatched = named;
  CHECK(ratio(1) == 1.5f);
  unmatched.commands = &context;
  CHECK(dispatch(unmatched) == 0 && original_count == 3 && replaced_count == 0 && original_argument == &unmatched);
  CHECK(destroy(&context) == 0 && retired_count == 0);
  --creation.table.functions[5];
  fixture_requested = false;
  CHECK(create(&context, &creation) == 0);
  CHECK(sr::fsr2::internal::contexts.size() == 1);
  sr::fsr2::internal::Context created;
  sr::fsr2::internal::contexts.for_each([&](const auto& pair) { created = pair.second; });
  CHECK(created.device != 0 && created.lifetime != 0);
  CHECK(sr::fsr2::abi::Request::Identify(&compact) == 56);
  CHECK(sr::fsr2::abi::Request::Identify(&named) == 184);
  const sr::fsr2::abi::Request packet{reinterpret_cast<const std::byte*>(&compact), 56};
  CHECK(sr::fsr2::abi::Valid(packet.Values(), created.maximum, created.display));
  auto mapped = sr::fsr2::internal::Describe<sr::FrameDx12>(created, packet.Values());
  CHECK(sr::fsr2::dx12::MapFrame(packet, packet.Values(), created.device, &mapped));
  CHECK(mapped.color.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
        && mapped.output.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  CHECK(dispatch(compact) == 0 && original_count == 4);
  fixture_requested = true;
  CHECK(ratio(1) == 2.f);
  Frame<56> invalid{};
  CHECK(dispatch(invalid) == 0 && original_count == 5);
  CHECK(dispatch(compact) == 0 && replaced_count == 1 && accepted.reset && original_count == 5);
  const auto first_id = accepted.context;
  CHECK(first_id != 0 && accepted.source == sr::Source::FFX && accepted.command_list == commands.Get());
  CHECK(accepted.color.resource == color.Get() && accepted.output.resource == output.Get());
  CHECK(accepted.motion.resource == motion.Get() && accepted.depth.resource == depth.Get());
  CHECK(accepted.exposure.resource == exposure.Get() && accepted.bias.resource == bias.Get());
  CHECK(accepted.render_width == 96 && accepted.render_height == 54 && accepted.output_width == 144
        && accepted.output_height == 81 && accepted.motion_low_res && accepted.motion_jittered && accepted.hdr
        && accepted.depth_inverted && accepted.dynamic_resolution && accepted.frame_time_ms == 11.f);
  CHECK(accepted.jitter_x == 0.125f && accepted.jitter_y == -0.25f && accepted.pre_exposure == 2.f
        && accepted.exposure_scale == 1.f && accepted.mv_scale_x == 96.f && accepted.mv_scale_y == -54.f);
  CHECK(dispatch(compact) == 0 && replaced_count == 2 && !accepted.reset);
  auto bad_motion = compact;
  bad_motion.Bind(2, motion.Get(), 1);
  CHECK(dispatch(bad_motion) == 0 && original_count == 6 && observed_reset && !bad_motion.reset);
  CHECK(retired_count == 1 && retired_id == first_id);
  dispatch_result = sr::DispatchResult::FAILED;
  CHECK(dispatch(compact) == sr::fsr2::abi::BACKEND_ERROR && failed_count == 1 && original_count == 6);
  dispatch_result = sr::DispatchResult::BYPASS;
  CHECK(dispatch(compact) == 0 && original_count == 7 && observed_reset && retired_count == 1);
  CHECK(dispatch(compact) == 0 && original_count == 8 && !observed_reset && bypass_count == 2);
  CHECK(destroy(&context) == 0 && retired_count == 2);
  dispatch_result = sr::DispatchResult::SUCCESS;
  creation.flags = 2 | 32;
  named.Bind(2, full_motion.Get(), 2);
  named.exposure = 0.f;
  CHECK(create(&context, &creation) == 0);
  CHECK(dispatch(named) == 0 && replaced_count == 3 && accepted.context != first_id);
  CHECK(!accepted.motion_low_res && accepted.auto_exposure && accepted.exposure.resource == nullptr
        && accepted.motion.resource == full_motion.Get() && accepted.pre_exposure == 1.f);
  fixture_requested = false;
  CHECK(dispatch(named) == 0 && original_count == 9 && observed_reset && !named.reset && retired_count == 3);
  CHECK(destroy(&context) == 0 && retired_count == 4);
  Extended extended{.input = named, .meters = 0.01f, .reactive = true};
  fixture_requested = true;
  CHECK(create(&context, &creation) == 0);
  CHECK(dispatch(extended) == 0 && replaced_count == 4);
  CHECK(ratio(1) == 2.f);
  sr::fsr2::dx12::Uninstall();
  CHECK(ratio(1) == 1.5f);
  CHECK(sr::fsr2::dx12::Install(module, Evaluate, Retire, Enabled));
  CHECK(ratio(1) == 1.5f);  // A newly loaded factory cannot inherit the old match.
  fixture_requested = false;
  CHECK(dispatch(extended) == 0 && original_count == 10 && observed_reset && extended_tail_default);
  CHECK(extended.reactive && extended.meters == 0.01f && !extended.input.reset && original_argument != &extended);
  CHECK(dispatch(extended) == 0 && original_count == 11 && !observed_reset && !extended_tail_default);
  CHECK(destroy(&context) == 0 && retired_count == 6 && destroy_count == create_count);
  sr::fsr2::Sweep();
  sr::fsr2::Uninstall();
  fixture_requested = true;
  CHECK(ratio(1) == 1.5f);
  sr::provider_resolution::Uninstall();
  CHECK(dispatch(compact) == 0 && original_count == 12 && replaced_count == 4);
  std::printf("SR FSR2 PASS replaced=%d fallback=%d failed=%d retired=%d\n",
              replaced_count, original_count, failed_count, retired_count);
}
