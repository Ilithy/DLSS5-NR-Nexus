/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <include/reshade.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "sr/fsr2.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
using Microsoft::WRL::ComPtr;

// Independent x64 fixtures for the 2.2.1 core and AMD's DX11 backend.
struct Table {
  uintptr_t callbacks[12];
  void* scratch;
  size_t bytes;
};
struct Creation {
  uint32_t flags, width, height, output_width, output_height;
  Table backend;
  ID3D11Device* device;
  void* message;
};
struct Image {
  ID3D11Resource* resource;
  wchar_t name[64];
  uint32_t type, format, width, height, depth, mips, flags, state;
  bool is_depth;
  uint64_t descriptor;
};
struct Dispatch {
  void* commands;
  Image color, depth, motion, exposure, reactive, transparency, output;
  float jitter_x, jitter_y, scale_x, scale_y;
  uint32_t width, height;
  bool sharpen;
  float sharpness, milliseconds, pre_exposure;
  bool reset;
  float near_z, far_z, vertical_fov, meters;
  bool automatic_reactive;
  Image opaque;
  float thresholds[4];
};
static_assert(sizeof(Creation) == 152 && sizeof(Image) == 184);
static_assert(sizeof(Dispatch) == 1560 && offsetof(Dispatch, reset) == 1336);

bool enabled = true, fail = false, original_reset = false;
int factory_status = 0, originals = 0, replacements = 0, failures = 0, retired_count = 0, wrong_api = 0;
sr::FrameDx11 accepted;

bool Enabled() noexcept { return enabled; }
void Retire12(sr::Source, uintptr_t) noexcept { ++wrong_api; }
sr::DispatchResult Evaluate12(const sr::FrameDx12&) noexcept {
  ++wrong_api;
  return sr::DispatchResult::BYPASS;
}
void Retire11(sr::Source source, uintptr_t id) noexcept {
  if (source == sr::Source::FFX && id == accepted.context && id != 0) ++retired_count;
}
sr::DispatchResult Evaluate11(const sr::FrameDx11& frame) noexcept {
  accepted = frame;
  if (fail) {
    ++failures;
    return sr::DispatchResult::FAILED;
  }
  ComPtr<ID3D11Device> device;
  frame.immediate->GetDevice(&device);
  ComPtr<ID3D11UnorderedAccessView> view;
  if (FAILED(device->CreateUnorderedAccessView(frame.output.resource, nullptr, &view))) return sr::DispatchResult::FAILED;
  const float color[]{0.25f, 0.5f, 0.75f, 1.f};
  frame.immediate->ClearUnorderedAccessViewFloat(view.Get(), color);
  ++replacements;
  return sr::DispatchResult::SUCCESS;
}
}  // namespace

extern "C" {
__declspec(dllexport) __declspec(noinline) int ffxFsr2GetInterfaceDX11(
    Table* table, ID3D11Device*, void* scratch, size_t bytes) {
  for (uintptr_t i = 0; i < 12; ++i) table->callbacks[i] = 100 + i;
  table->scratch = scratch;
  table->bytes = bytes;
  return factory_status;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextCreate(int* context, const Creation*) {
  ++*context;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextDispatch(int*, const Dispatch* input) {
  ++originals;
  original_reset = input->reset;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextDestroy(int* context) {
  --*context;
  return 0;
}
}

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FSR2 DX11 failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main() {
  ComPtr<ID3D11Device> device, second;
  ComPtr<ID3D11DeviceContext> commands, other, deferred;
  CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                    &device, nullptr, &commands)));
  CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                    &second, nullptr, &other)));
  CHECK(SUCCEEDED(device->CreateDeferredContext(0, &deferred)));
  const auto texture = [&](UINT width, UINT height, DXGI_FORMAT format, bool writable = false) {
    D3D11_TEXTURE2D_DESC desc{.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1,
                             .Format = format, .SampleDesc = {.Count = 1}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    if (writable) desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> result;
    device->CreateTexture2D(&desc, nullptr, &result);
    return result;
  };
  const auto color = texture(96, 54, DXGI_FORMAT_R16G16B16A16_FLOAT);
  const auto depth = texture(96, 54, DXGI_FORMAT_R32_FLOAT);
  const auto motion = texture(96, 54, DXGI_FORMAT_R16G16_FLOAT);
  const auto high = texture(144, 81, DXGI_FORMAT_R16G16_FLOAT);
  const auto exposure = texture(1, 1, DXGI_FORMAT_R32_FLOAT);
  const auto reactive = texture(96, 54, DXGI_FORMAT_R8_UNORM);
  const auto output = texture(144, 81, DXGI_FORMAT_R32G32B32A32_FLOAT, true);
  CHECK(color && depth && motion && high && exposure && reactive && output);
  const auto bind = [](ID3D11Texture2D* image, uint32_t state = 2) {
    D3D11_TEXTURE2D_DESC desc;
    image->GetDesc(&desc);
    return Image{.resource = image, .type = 2, .width = desc.Width, .height = desc.Height,
                 .depth = 1, .mips = 1, .state = state};
  };
  Creation creation{.flags = 1 | 4 | 8 | 64, .width = 96, .height = 54, .output_width = 144,
                    .output_height = 81, .device = device.Get()};
  Dispatch frame{.commands = commands.Get(), .color = bind(color.Get()), .depth = bind(depth.Get()),
                 .motion = bind(motion.Get()), .exposure = bind(exposure.Get()), .reactive = bind(reactive.Get()),
                 .output = bind(output.Get(), 1), .jitter_x = 0.25f, .jitter_y = -0.125f,
                 .scale_x = -96.f, .scale_y = 54.f, .width = 96, .height = 54, .milliseconds = 8.f,
                 .pre_exposure = 2.f};
  int context = 0;
  const auto module = GetModuleHandleW(nullptr);
  const auto factory = reinterpret_cast<decltype(&ffxFsr2GetInterfaceDX11)>(GetProcAddress(module, "ffxFsr2GetInterfaceDX11"));
  const auto create = reinterpret_cast<decltype(&ffxFsr2ContextCreate)>(GetProcAddress(module, "ffxFsr2ContextCreate"));
  const auto dispatch = reinterpret_cast<decltype(&ffxFsr2ContextDispatch)>(GetProcAddress(module, "ffxFsr2ContextDispatch"));
  const auto destroy = reinterpret_cast<decltype(&ffxFsr2ContextDestroy)>(GetProcAddress(module, "ffxFsr2ContextDestroy"));
  CHECK(factory && create && dispatch && destroy);
  CHECK(sr::fsr2::Install(module, Evaluate12, Retire12, Enabled, Evaluate11, Retire11));
  CHECK(sr::fsr2::Install(module, Evaluate12, Retire12, Enabled, Evaluate11, Retire11));
  CHECK(dispatch(&context, &frame) == 0 && originals == 1);
  auto graph = frame;
  graph.commands = &context;  // Unmatched custom backend, not a COM pointer.
  factory_status = 1;
  CHECK(factory(&creation.backend, device.Get(), &context, sizeof(context)) == 1);
  CHECK(create(&context, &creation) == 0 && dispatch(&context, &graph) == 0 && originals == 2);
  CHECK(destroy(&context) == 0 && retired_count == 0);
  factory_status = 0;
  CHECK(factory(&creation.backend, device.Get(), &context, sizeof(context)) == 0);
  ++creation.backend.callbacks[4];
  CHECK(create(&context, &creation) == 0 && dispatch(&context, &graph) == 0 && originals == 3);
  CHECK(destroy(&context) == 0 && retired_count == 0);
  --creation.backend.callbacks[4];
  enabled = false;
  CHECK(create(&context, &creation) == 0 && dispatch(&context, &frame) == 0 && originals == 4);
  enabled = true;
  auto invalid = frame;
  invalid.commands = other.Get();
  CHECK(dispatch(&context, &invalid) == 0 && originals == 5);
  invalid.commands = deferred.Get();
  CHECK(dispatch(&context, &invalid) == 0 && originals == 6);
  invalid = frame;
  invalid.output.descriptor = 1;
  CHECK(dispatch(&context, &invalid) == 0 && originals == 7);
  CHECK(dispatch(&context, &frame) == 0 && replacements == 1 && originals == 7);
  CHECK(accepted.source == sr::Source::FFX && accepted.context != 0 && accepted.immediate == commands.Get());
  CHECK(accepted.color.resource == color.Get() && accepted.depth.resource == depth.Get()
        && accepted.motion.resource == motion.Get() && accepted.output.resource == output.Get()
        && accepted.exposure.resource == exposure.Get() && accepted.bias.resource == reactive.Get());
  CHECK(accepted.reset && accepted.motion_low_res && accepted.motion_jittered && accepted.hdr
        && accepted.depth_inverted && accepted.dynamic_resolution && !accepted.auto_exposure);
  CHECK(accepted.jitter_x == 0.25f && accepted.jitter_y == -0.125f && accepted.mv_scale_x == -96.f
        && accepted.mv_scale_y == 54.f && accepted.pre_exposure == 2.f && accepted.frame_time_ms == 8.f);
  // Read the exact game texture downstream of the replacement writer.
  D3D11_TEXTURE2D_DESC desc;
  output->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.BindFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
  commands->CopyResource(staging.Get(), output.Get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  CHECK(SUCCEEDED(commands->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
  const auto* pixel = static_cast<const float*>(mapped.pData);
  const bool readback = pixel[0] == 0.25f && pixel[1] == 0.5f && pixel[2] == 0.75f && pixel[3] == 1.f;
  commands->Unmap(staging.Get(), 0);
  CHECK(readback);
  const auto first = accepted.context;
  CHECK(dispatch(&context, &frame) == 0 && replacements == 2 && !accepted.reset);
  enabled = false;
  CHECK(dispatch(&context, &frame) == 0 && originals == 8 && original_reset && !frame.reset && retired_count == 1);
  CHECK(destroy(&context) == 0 && retired_count == 2);
  creation.flags = 2 | 32;
  enabled = true;
  CHECK(create(&context, &creation) == 0 && dispatch(&context, &frame) == 0 && originals == 9);
  frame.motion = bind(high.Get());
  CHECK(dispatch(&context, &frame) == 0 && replacements == 3 && accepted.context != first);
  CHECK(accepted.auto_exposure && !accepted.exposure.resource && !accepted.motion_low_res
        && accepted.motion.resource == high.Get());
  fail = true;
  CHECK(dispatch(&context, &frame) == sr::fsr2::abi::BACKEND_ERROR && failures == 1 && originals == 9);
  CHECK(destroy(&context) == 0 && retired_count == 3 && wrong_api == 0 && context == 0);
  sr::fsr2::Sweep();
  sr::fsr2::Uninstall();
  CHECK(dispatch(&context, &frame) == 0 && originals == 10);
  std::printf("SR FSR2 DX11 PASS replaced=%d fallback=%d failed=%d retired=%d readback=%d\n",
              replacements, originals, failures, retired_count, static_cast<int>(readback));
}
