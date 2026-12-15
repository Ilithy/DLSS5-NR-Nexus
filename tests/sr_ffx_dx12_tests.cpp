/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <include/reshade.hpp>
#include <ffx_api/dx12/ffx_api_dx12.h>
#include <ffx_api/ffx_upscale.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <utility>

#include "sr/ffx_dx12.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
namespace abi = sr::ffx::internal;
using Microsoft::WRL::ComPtr;

static_assert(abi::CREATE_UPSCALE == FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE);
static_assert(abi::DISPATCH_UPSCALE == FFX_API_DISPATCH_DESC_TYPE_UPSCALE);
static_assert(abi::BACKEND_DX12 == FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12);
static_assert(abi::RUNTIME_ERROR == FFX_API_RETURN_ERROR_RUNTIME_ERROR);
static_assert(abi::DYNAMIC_RESOLUTION == FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION);
static_assert(sizeof(abi::Header) == sizeof(ffxApiHeader) && offsetof(abi::Header, next) == offsetof(ffxApiHeader, pNext));
static_assert(sizeof(abi::Backend) == sizeof(ffxCreateBackendDX12Desc));
static_assert(sizeof(abi::CreateInfo) == sizeof(ffxCreateContextDescUpscale));
static_assert(offsetof(abi::CreateInfo, max_render) == offsetof(ffxCreateContextDescUpscale, maxRenderSize));
static_assert(offsetof(abi::CreateInfo, max_output) == offsetof(ffxCreateContextDescUpscale, maxUpscaleSize));
static_assert(sizeof(abi::Resource) == sizeof(FfxApiResource));
static_assert(offsetof(abi::Resource, state) == offsetof(FfxApiResource, state));
static_assert(sizeof(abi::DispatchInfo) == sizeof(ffxDispatchDescUpscale));
static_assert(offsetof(abi::DispatchInfo, motion) == offsetof(ffxDispatchDescUpscale, motionVectors));
static_assert(offsetof(abi::DispatchInfo, output) == offsetof(ffxDispatchDescUpscale, output));
static_assert(offsetof(abi::DispatchInfo, jitter) == offsetof(ffxDispatchDescUpscale, jitterOffset));
static_assert(offsetof(abi::DispatchInfo, pre_exposure) == offsetof(ffxDispatchDescUpscale, preExposure));
static_assert(offsetof(abi::DispatchInfo, reset) == offsetof(ffxDispatchDescUpscale, reset));
static_assert(offsetof(abi::DispatchInfo, flags) == offsetof(ffxDispatchDescUpscale, flags));

bool enabled = false;
uint32_t created = 0, destroyed = 0, native = 0, other_count = 0;
uint32_t replaced = 0, failed_count = 0, bypassed = 0, retired_count = 0;
uint32_t create_result = 0, destroy_result = 0, game_result = 0;
uintptr_t last_retired = 0;
bool game_reset = false;
const ffxApiHeader* game_input = nullptr;
PfnFfxDispatch forward_dispatch = nullptr;
sr::DispatchResult outcome = sr::DispatchResult::SUCCESS;
sr::FrameDx12 received;

bool Enabled() noexcept { return enabled; }
sr::DispatchResult Evaluate(const sr::FrameDx12& frame) noexcept {
  received = frame;
  switch (outcome) {
    case sr::DispatchResult::SUCCESS: ++replaced; break;
    case sr::DispatchResult::FAILED: ++failed_count; break;
    case sr::DispatchResult::BYPASS: ++bypassed; break;
  }
  return outcome;
}
void Retire(sr::Source source, uintptr_t lifetime) noexcept {
  if (source == sr::Source::FFX) {
    ++retired_count;
    last_retired = lifetime;
  }
}
}  // namespace

// Export the pinned FFX signatures and enter through Detours. The original
// intentionally reuses a context address so a new lifetime cannot inherit SR.
extern "C" {
__declspec(noinline) ffxReturnCode_t ffxCreateContext(
    ffxContext* context, ffxCreateContextDescHeader*, const ffxAllocationCallbacks*) {
  ++created;
  if (create_result == 0) *context = &created;
  return create_result;
}
__declspec(noinline) ffxReturnCode_t ffxDestroyContext(ffxContext* context, const ffxAllocationCallbacks*) {
  ++destroyed;
  if (destroy_result == 0) *context = nullptr;
  return destroy_result;
}
__declspec(noinline) ffxReturnCode_t ffxDispatch(ffxContext* context, const ffxDispatchDescHeader* header) {
  if (forward_dispatch != nullptr) {
    const auto next = std::exchange(forward_dispatch, nullptr);
    return next(context, header);
  }
  game_input = header;
  if (header != nullptr && header->type == FFX_API_DISPATCH_DESC_TYPE_UPSCALE) {
    ++native;
    game_reset = reinterpret_cast<const ffxDispatchDescUpscale*>(header)->reset;
  } else {
    ++other_count;
  }
  return game_result;
}
}

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FFX test failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main() {
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> warp;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
  CHECK(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
  CHECK(SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));
  CHECK(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
  CHECK(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))));
  const auto texture = [&](uint32_t width, uint32_t height, DXGI_FORMAT format) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
        .SampleDesc = {.Count = 1}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    ComPtr<ID3D12Resource> image;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&image));
    return image;
  };
  const auto color = texture(640, 360, DXGI_FORMAT_R16G16B16A16_FLOAT);
  const auto depth = texture(640, 360, DXGI_FORMAT_R32_FLOAT);
  const auto motion = texture(640, 360, DXGI_FORMAT_R16G16_FLOAT);
  const auto full_motion = texture(960, 540, DXGI_FORMAT_R16G16_FLOAT);
  const auto output = texture(960, 540, DXGI_FORMAT_R16G16B16A16_FLOAT);
  const auto exposure = texture(1, 1, DXGI_FORMAT_R32_FLOAT);
  const auto reactive = texture(640, 360, DXGI_FORMAT_R8_UNORM);
  CHECK(color && depth && motion && full_motion && output && exposure && reactive);
  ffxCreateBackendDX12Desc backend{{FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12}, device.Get()};
  ffxOverrideVersion version{{FFX_API_DESC_TYPE_OVERRIDE_VERSION, &backend.header}};
  ffxCreateContextDescUpscale init{
      .header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &version.header},
      .flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED
          | FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION | FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION,
      .maxRenderSize = {640, 360}, .maxUpscaleSize = {960, 540}};
  ffxDispatchDescUpscale frame{
      .header = {FFX_API_DISPATCH_DESC_TYPE_UPSCALE}, .commandList = list.Get(),
      .color = ffxApiGetResourceDX12(color.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ),
      .depth = ffxApiGetResourceDX12(depth.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ),
      .motionVectors = ffxApiGetResourceDX12(motion.Get(), FFX_API_RESOURCE_STATE_COPY_SRC),
      .exposure = ffxApiGetResourceDX12(exposure.Get(), FFX_API_RESOURCE_STATE_GENERIC_READ),
      .reactive = ffxApiGetResourceDX12(reactive.Get(), FFX_API_RESOURCE_STATE_COMMON),
      .output = ffxApiGetResourceDX12(output.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS),
      .jitterOffset = {-0.25f, 0.125f}, .motionVectorScale = {-480.f, 270.f},
      .renderSize = {480, 270}, .frameTimeDelta = 12.5f, .preExposure = 0.75f};
  const auto module = GetModuleHandleW(nullptr);
  const auto create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(module, "ffxCreateContext"));
  const auto dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(module, "ffxDispatch"));
  const auto destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(module, "ffxDestroyContext"));
  CHECK(create && dispatch && destroy);
  CHECK(!sr::ffx::Install(nullptr, Evaluate, Retire, Enabled));
  CHECK(sr::ffx::Install(module, Evaluate, Retire, Enabled));
  CHECK(sr::ffx::Install(module, Evaluate, Retire, Enabled));
  ffxContext context = &created;
  enabled = true;
  create_result = FFX_API_RETURN_ERROR_PARAMETER;
  CHECK(create(&context, &init.header, nullptr) == create_result);
  CHECK(dispatch(&context, &frame.header) == 0 && native == 1 && replaced == 0);
  create_result = 0;
  enabled = false;
  CHECK(create(&context, &init.header, nullptr) == 0 && created == 2);
  CHECK(dispatch(&context, &frame.header) == 0 && native == 2 && game_input == &frame.header);
  enabled = true;
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 1 && native == 2);
  const auto lifetime = received.context;
  CHECK(received.source == sr::Source::FFX && lifetime != 0 && received.command_list == list.Get());
  CHECK(received.hdr && received.depth_inverted && received.motion_low_res && received.motion_jittered
        && received.dynamic_resolution);
  CHECK(received.reset && !received.auto_exposure && received.frame_time_ms == 12.5f && received.pre_exposure == 0.75f);
  CHECK(received.render_width == 480 && received.render_height == 270
        && received.output_width == 960 && received.output_height == 540);
  CHECK(received.mv_scale_x == -480.f && received.mv_scale_y == 270.f
        && received.jitter_x == -0.25f && received.jitter_y == 0.125f);
  CHECK(received.color.resource == color.Get() && received.color.state == D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
  CHECK(received.depth.resource == depth.Get() && received.depth.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  CHECK(received.motion.resource == motion.Get() && received.motion.state == D3D12_RESOURCE_STATE_COPY_SOURCE);
  CHECK(received.output.resource == output.Get() && received.output.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  CHECK(received.bias.resource == reactive.Get() && received.bias.state == D3D12_RESOURCE_STATE_COMMON);
  CHECK(received.exposure.resource == exposure.Get() && received.exposure.state == D3D12_RESOURCE_STATE_GENERIC_READ);
  ffxApiHeader unrelated{FFX_API_DISPATCH_DESC_TYPE_UPSCALE_GENERATEREACTIVEMASK};
  CHECK(dispatch(&context, &unrelated) == 0 && other_count == 1 && game_input == &unrelated);
  unrelated.type = 0x20004;  // Frame generation Prepare
  CHECK(dispatch(&context, &unrelated) == 0 && other_count == 2 && game_input == &unrelated);
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 2 && !received.reset && native == 2);

  // A failed evaluation may have recorded writes and can never be followed
  // by a second upscaler on the same output.
  outcome = sr::DispatchResult::FAILED;
  CHECK(dispatch(&context, &frame.header) == FFX_API_RETURN_ERROR_RUNTIME_ERROR && failed_count == 1 && native == 2);
  outcome = sr::DispatchResult::SUCCESS;
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 3 && received.reset && native == 2);
  outcome = sr::DispatchResult::BYPASS;
  forward_dispatch = dispatch;
  CHECK(dispatch(&context, &frame.header) == 0 && bypassed == 1 && native == 3);
  CHECK(game_reset && !frame.reset && game_input != &frame.header && retired_count == 1 && last_retired == lifetime);
  CHECK(dispatch(&context, &frame.header) == 0 && bypassed == 2 && native == 4 && !game_reset && retired_count == 1);
  outcome = sr::DispatchResult::SUCCESS;
  frame.output.state = 0xffffu;
  CHECK(dispatch(&context, &frame.header) == 0 && native == 5);
  frame.output.state = FFX_API_RESOURCE_STATE_COMPUTE_READ;
  frame.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_PQ;
  CHECK(dispatch(&context, &frame.header) == 0 && native == 6);
  frame.flags = 0;
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 4 && received.reset);
  CHECK(received.output.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  destroy_result = FFX_API_RETURN_ERROR;
  CHECK(destroy(&context, nullptr) == destroy_result && retired_count == 1);
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 5 && !received.reset);
  destroy_result = 0;
  CHECK(destroy(&context, nullptr) == 0 && retired_count == 2 && last_retired == lifetime && !context);

  init.flags = FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
  CHECK(create(&context, &init.header, nullptr) == 0);
  frame.upscaleSize = {800, 450};
  CHECK(dispatch(&context, &frame.header) == 0 && native == 7);  // The low-res MV no longer covers the grid.
  frame.motionVectors = ffxApiGetResourceDX12(full_motion.Get());
  frame.motionVectorScale = {800.f, -450.f};
  frame.reactive = frame.exposure;
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 6 && native == 7);
  CHECK(received.context != lifetime && received.reset && !received.motion_low_res && !received.depth_inverted
        && !received.dynamic_resolution);
  CHECK(received.output_width == 800 && received.output_height == 450 && received.mv_scale_y == -450.f);
  CHECK(received.auto_exposure && !received.exposure.resource && !received.bias.resource);
  enabled = false;
  game_result = FFX_API_RETURN_ERROR_PARAMETER;
  CHECK(dispatch(&context, &frame.header) == game_result && native == 8 && game_reset && retired_count == 2);
  game_result = 0;
  CHECK(dispatch(&context, &frame.header) == 0 && native == 9 && game_reset && retired_count == 3);
  CHECK(destroy(&context, nullptr) == 0 && retired_count == 4);
  enabled = true;
  init.flags = FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
  CHECK(create(&context, &init.header, nullptr) == 0);
  CHECK(dispatch(&context, &frame.header) == 0 && native == 10 && !game_reset);
  CHECK(destroy(&context, nullptr) == 0 && retired_count == 4 && destroyed == 4);
  sr::ffx::Uninstall();
  init.flags = 0;
  CHECK(create(&context, &init.header, nullptr) == 0);
  CHECK(dispatch(&context, &frame.header) == 0 && native == 11 && replaced == 6);
  CHECK(destroy(&context, nullptr) == 0 && retired_count == 4);
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto& counters = abi::hooks.counters;
  CHECK(counters.installed == 1 && counters.seen_create == 4 && counters.seen_dispatch == 19);
  CHECK(counters.last_create_type == abi::CREATE_UPSCALE && counters.last_dispatch_type == abi::DISPATCH_UPSCALE);
  CHECK(counters.created == 3 && counters.calls == 17 && counters.forwarded == 10);
  CHECK(counters.attempted == 9 && counters.replaced == 6 && counters.failed == 1);
  CHECK(counters.invalid_input == 3 && counters.unknown_context == 2);
#endif

  // A lost entry point invalidates the whole set. Hold one callback open
  // for the first scan and make sure retirement proceeds on the next scan
  // even though the game sends no further FFX calls.
  CHECK(sr::ffx::Install(module, Evaluate, Retire, Enabled));
  CHECK(create(&context, &init.header, nullptr) == 0);
  // Falling back after a latched SDK failure must not retire the failure
  // and retry a broken DLSS evaluation on every other frame.
  outcome = sr::DispatchResult::FAILED;
  CHECK(dispatch(&context, &frame.header) == abi::RUNTIME_ERROR && failed_count == 2 && native == 11);
  outcome = sr::DispatchResult::BYPASS;
  CHECK(dispatch(&context, &frame.header) == 0 && game_reset && native == 12 && retired_count == 4);
  CHECK(dispatch(&context, &frame.header) == 0 && !game_reset && native == 13 && retired_count == 4);
  sr::ffx::Sweep();
  CHECK(abi::contexts.size() == 1 && retired_count == 4);
  {
    const auto call = abi::hooks.slots[0].Enter();
    CHECK(call.ready);
    namespace guard = renodx::addons::dlss5::detour_guard;
    CHECK(guard::Detach(abi::hooks.slots[0].hooks[0]) == guard::Removal::kDetached);
    sr::ffx::Sweep();
    CHECK(abi::contexts.size() == 1 && retired_count == 4);
  }
  sr::ffx::Sweep();
  CHECK(abi::contexts.empty() && retired_count == 5);
  CHECK(destroy(&context, nullptr) == 0 && retired_count == 5);
  sr::ffx::Uninstall();
  CHECK(SUCCEEDED(list->Close()));
  std::printf("SR FFX PASS replaced=%u fallback=%u failed=%u retired=%u\n", replaced, native, failed_count, retired_count);
  return 0;
}
