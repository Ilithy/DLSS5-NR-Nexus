/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <include/reshade.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "sr/fsr3_dx11.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
namespace provider = sr::fsr3::dx11;
using Microsoft::WRL::ComPtr;

// Independent wire fixtures for the two public x64 context APIs.
template <size_t Count>
struct Backend {
  uintptr_t functions[Count];
  void* scratch;
  size_t bytes;
  ID3D11Device* device;
};
struct CombinedCreate {
  uint32_t flags, width, height, max_width, max_height, display_width, display_height;
  Backend<16> shared, upscaler, interpolation;
  void* message;
  uint32_t format;
};
struct DirectCreate {
  uint32_t flags, width, height, max_width, max_height;
  void* message;
  Backend<26> upscaler;
};
struct Image {
  ID3D11Resource* resource;
  uint32_t type, format, width, height, depth, mips, flags, usage, state;
  wchar_t name[64];
};
struct Inputs {
  void* commands;
  Image color, depth, motion, exposure, reactive, transparency;
};
struct Options {
  float jitter_x, jitter_y, scale_x, scale_y;
  uint32_t width, height, output_width, output_height;
  bool sharpen;
  float sharpness, milliseconds, pre_exposure;
  bool reset;
  float near_z, far_z, fov, meters;
  uint32_t flags;
};
struct CombinedFrame {
  Inputs inputs;
  Image output;
  Options options;
  uint64_t id;
};
struct DirectFrame {
  Inputs inputs;
  Image dilated_depth, dilated_motion, previous_depth, output;
  Options options;
};
static_assert(sizeof(CombinedCreate) == 504 && sizeof(DirectCreate) == 264);
static_assert(sizeof(Image) == 176 && offsetof(Image, name) == 44);
static_assert(sizeof(CombinedFrame) == 1320 && offsetof(CombinedFrame, options) + offsetof(Options, reset) == 1288);
static_assert(sizeof(DirectFrame) == 1840 && offsetof(DirectFrame, options) + offsetof(Options, reset) == 1816);

uint32_t sdk_version = 0x400001, fixture_effect_version = 0xc01004;
int factory_status = 0, combined_status = 0;
int combined_calls = 0, direct_calls = 0, replacements = 0, failures = 0, retirements = 0;
bool fixture_enabled = true;
sr::DispatchResult mode = sr::DispatchResult::SUCCESS;
sr::FrameDx11 accepted;
CombinedFrame last_combined;
DirectFrame last_direct;
int* nested_context = nullptr;
const DirectFrame* nested_frame = nullptr;
int (*direct_dispatch)(int*, const DirectFrame*) = nullptr;

uint32_t SdkVersion(void*) { return sdk_version; }
bool Enabled() noexcept { return fixture_enabled; }
void Retire(sr::Source source, uintptr_t id) noexcept {
  if (source == sr::Source::FFX && id) ++retirements;
}
sr::DispatchResult Evaluate(const sr::FrameDx11& frame) noexcept {
  accepted = frame;
  if (mode == sr::DispatchResult::FAILED) ++failures;
  if (mode != sr::DispatchResult::SUCCESS) return mode;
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
__declspec(dllexport) __declspec(noinline) int ffxGetInterfaceDX11(
    void* table, ID3D11Device* device, void* scratch, size_t bytes, uint32_t count) {
  if (count != 1) return -1;
  const auto fill = [&](auto* output) {
    output->functions[0] = reinterpret_cast<uintptr_t>(&SdkVersion);
    for (uintptr_t index = 1; index < 16; ++index) output->functions[index] = 100 + index;
    output->device = device;
    output->scratch = scratch;
    output->bytes = bytes;
  };
  if (sdk_version <= 0x400001) fill(static_cast<Backend<16>*>(table));
  else fill(static_cast<Backend<26>*>(table));
  return factory_status;
}
// The static combined API has no GetEffectVersion. The same fixture also
// hosts a versioned direct Upscaler with the larger backend table.
__declspec(dllexport) int ffxFsr3SetUpscalerConstant(void*, int, void*) { return 0; }
__declspec(dllexport) int ffxFsr3ContextDispatchFrameGenerationPrepare(void*, const void*) { return 0; }
__declspec(dllexport) uint32_t ffxFsr3UpscalerGetEffectVersion() { return fixture_effect_version; }
__declspec(dllexport) __declspec(noinline) float ffxFsr3GetUpscaleRatioFromQualityMode(uint32_t value) {
  return value == 1 ? 1.5f : 0.f;
}
__declspec(dllexport) __declspec(noinline) float ffxFsr3UpscalerGetUpscaleRatioFromQualityMode(uint32_t value) {
  return value == 1 ? 1.5f : 1.f;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr3ContextCreate(int* context, CombinedCreate* info) {
  if (info->flags & 512) info->shared = info->upscaler;
  *context = 1;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr3ContextDispatchUpscale(int*, const CombinedFrame* input) {
  ++combined_calls;
  std::memcpy(&last_combined, input, sizeof(last_combined));
  if (nested_context) return direct_dispatch(nested_context, nested_frame);
  return combined_status;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr3ContextDestroy(int* context) {
  --*context;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr3UpscalerContextCreate(int* context, const DirectCreate*) {
  *context = 2;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr3UpscalerContextDispatch(int*, const DirectFrame* input) {
  ++direct_calls;
  std::memcpy(&last_direct, input, sizeof(last_direct));
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr3UpscalerContextDestroy(int* context) {
  *context -= 2;
  return 0;
}
}

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FSR3 DX11 failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> commands, deferred;
  CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                    &device, nullptr, &commands)));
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
  const auto mask = texture(96, 54, DXGI_FORMAT_R8_UNORM);
  const auto output = texture(144, 81, DXGI_FORMAT_R32G32B32A32_FLOAT, true);
  CHECK(color && depth && motion && high && exposure && mask && output);
  const auto bind = [](ID3D11Texture2D* resource) {
    D3D11_TEXTURE2D_DESC desc;
    resource->GetDesc(&desc);
    return Image{.resource = resource, .type = 2, .width = desc.Width, .height = desc.Height,
                 .depth = 1, .mips = 1, .state = 2};
  };
  CombinedCreate info{.flags = 512 | 1024 | 4 | 8 | 64, .width = 96, .height = 54,
                      .max_width = 144, .max_height = 81, .display_width = 192, .display_height = 108};
  CombinedFrame frame{.inputs = {commands.Get(), bind(color.Get()), bind(depth.Get()), bind(motion.Get()),
                                 bind(exposure.Get()), bind(mask.Get())},
                      .output = bind(output.Get()),
                      .options = {0.25f, -0.125f, -96.f, 54.f, 96, 54, 144, 81, true, 0.6f, 8.f, 2.f,
                                  false, 0.1f, 100.f, 1.2f, 2.f}, .id = 0x100000001ull};
  int context = 0, direct = 0;
  const auto module = GetModuleHandleW(nullptr);
  const auto factory = reinterpret_cast<decltype(&ffxGetInterfaceDX11)>(GetProcAddress(module, "ffxGetInterfaceDX11"));
  const auto create = reinterpret_cast<decltype(&ffxFsr3ContextCreate)>(GetProcAddress(module, "ffxFsr3ContextCreate"));
  const auto dispatch = reinterpret_cast<decltype(&ffxFsr3ContextDispatchUpscale)>(GetProcAddress(module, "ffxFsr3ContextDispatchUpscale"));
  const auto destroy = reinterpret_cast<decltype(&ffxFsr3ContextDestroy)>(GetProcAddress(module, "ffxFsr3ContextDestroy"));
  const auto direct_create = reinterpret_cast<decltype(&ffxFsr3UpscalerContextCreate)>(GetProcAddress(module, "ffxFsr3UpscalerContextCreate"));
  direct_dispatch = reinterpret_cast<decltype(&ffxFsr3UpscalerContextDispatch)>(GetProcAddress(module, "ffxFsr3UpscalerContextDispatch"));
  const auto direct_destroy = reinterpret_cast<decltype(&ffxFsr3UpscalerContextDestroy)>(GetProcAddress(module, "ffxFsr3UpscalerContextDestroy"));
  CHECK(factory && create && dispatch && destroy && direct_create && direct_dispatch && direct_destroy);
  bool core = true;
  CHECK(!provider::Install(nullptr, Evaluate, Retire, Enabled, &core) && !core);
  CHECK(provider::Install(module, Evaluate, Retire, Enabled, &core) && core);
  core = false;
  CHECK(provider::Install(module, Evaluate, Retire, Enabled, &core) && core);
  const auto ratio = reinterpret_cast<decltype(&ffxFsr3GetUpscaleRatioFromQualityMode)>(
      GetProcAddress(module, "ffxFsr3GetUpscaleRatioFromQualityMode"));
  const auto direct_ratio = reinterpret_cast<decltype(&ffxFsr3UpscalerGetUpscaleRatioFromQualityMode)>(
      GetProcAddress(module, "ffxFsr3UpscalerGetUpscaleRatioFromQualityMode"));
  sr::enabled = true;
  sr::game_ratios[static_cast<size_t>(sr::GameMode::QUALITY)] = 5000;
  CHECK(ratio && direct_ratio && ratio(1) == 2.f && direct_ratio(1) == 2.f);
  fixture_effect_version = 0xc01003;
  CHECK(ratio(1) == 2.f && direct_ratio(1) == 1.5f);
  fixture_effect_version = 0xc01004;
  fixture_enabled = false;
  CHECK(ratio(1) == 1.5f && direct_ratio(1) == 1.5f);
  fixture_enabled = true;
  auto opaque = frame;
  opaque.inputs.commands = &context;
  CHECK(dispatch(&context, &opaque) == 0 && combined_calls == 1);
  factory_status = 19;
  CHECK(factory(&info.upscaler, device.Get(), &context, sizeof(context), 1) == 19);
  CHECK(create(&context, &info) == 0 && dispatch(&context, &frame) == 0 && combined_calls == 2);
  CHECK(ratio(1) == 1.5f && direct_ratio(1) == 2.f);
  CHECK(destroy(&context) == 0);
  factory_status = 0;
  --sdk_version;
  CHECK(factory(&info.upscaler, device.Get(), &context, sizeof(context), 1) == 0);
  CHECK(create(&context, &info) == 0 && dispatch(&context, &frame) == 0 && combined_calls == 3);
  CHECK(destroy(&context) == 0);
  ++sdk_version;
  CHECK(factory(&info.upscaler, device.Get(), &context, sizeof(context), 1) == 0);
  auto conflicting = info;
  conflicting.flags |= 8192;
  CHECK(create(&context, &conflicting) == 0 && dispatch(&context, &frame) == 0 && combined_calls == 4);
  CHECK(destroy(&context) == 0);
  ++info.upscaler.functions[6];
  CHECK(create(&context, &info) == 0 && dispatch(&context, &frame) == 0 && combined_calls == 5);
  CHECK(destroy(&context) == 0);
  --info.upscaler.functions[6];
  auto mixed = info;
  mixed.flags &= ~512u;
  CHECK(create(&context, &mixed) == 0 && dispatch(&context, &frame) == 0 && combined_calls == 6);
  CHECK(destroy(&context) == 0 && retirements == 0 && replacements == 0);

  CHECK(create(&context, &info) == 0 && info.shared.device == device.Get());
  CHECK(ratio(1) == 2.f);
  CHECK(dispatch(&context, &opaque) == 0 && combined_calls == 7);
  opaque.inputs.commands = deferred.Get();
  CHECK(dispatch(&context, &opaque) == 0 && combined_calls == 8);
  CHECK(dispatch(&context, &frame) == 0 && replacements == 1 && combined_calls == 8);
  CHECK(accepted.source == sr::Source::FFX && accepted.context && accepted.immediate == commands.Get());
  CHECK(accepted.color.resource == color.Get() && accepted.motion.resource == motion.Get()
        && accepted.depth.resource == depth.Get() && accepted.bias.resource == mask.Get()
        && accepted.exposure.resource == exposure.Get() && accepted.output.resource == output.Get());
  CHECK(accepted.reset && accepted.hdr && accepted.motion_low_res && accepted.motion_jittered
        && accepted.depth_inverted && accepted.dynamic_resolution && !accepted.auto_exposure);
  CHECK(accepted.jitter_x == 0.25f && accepted.jitter_y == -0.125f && accepted.mv_scale_x == -96.f
        && accepted.mv_scale_y == 54.f && accepted.frame_time_ms == 8.f && accepted.pre_exposure == 2.f);
  CHECK(accepted.render_width == 96 && accepted.render_height == 54
        && accepted.output_width == 144 && accepted.output_height == 81);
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
  frame.options.reset = true;
  CHECK(dispatch(&context, &frame) == 0 && replacements == 3 && accepted.reset);
  frame.options.reset = false;
  fixture_enabled = false;
  combined_status = 17;
  CHECK(dispatch(&context, &frame) == 17 && last_combined.options.reset && retirements == 0);
  combined_status = 0;
  CHECK(dispatch(&context, &frame) == 0 && last_combined.options.reset && retirements == 1);
  last_combined.options.reset = false;
  CHECK(!frame.options.reset && std::memcmp(&last_combined, &frame, sizeof(frame)) == 0);
  CHECK(dispatch(&context, &frame) == 0 && !last_combined.options.reset && combined_calls == 11);
  fixture_enabled = true;

  sdk_version = 0x401004;
  DirectCreate standalone{.flags = 2 | 32, .width = 96, .height = 54, .max_width = 144, .max_height = 81};
  CHECK(factory(&standalone.upscaler, device.Get(), &direct, sizeof(direct), 1) == 0);
  DirectFrame request{.inputs = frame.inputs, .output = frame.output, .options = frame.options};
  request.options.output_width = 128;
  request.options.output_height = 72;
  request.options.pre_exposure = 0.f;
  CHECK(direct_create(&direct, &standalone) == 0);
  CHECK(direct_ratio(1) == 2.f);
  CHECK(direct_dispatch(&direct, &request) == 0 && direct_calls == 1);
  request.inputs.motion = bind(high.Get());
  nested_context = &direct;
  nested_frame = &request;
  frame.options.flags = 1;
  CHECK(dispatch(&context, &frame) == 0 && combined_calls == 12 && direct_calls == 2 && replacements == 3);
  nested_context = nullptr;
  CHECK(direct_dispatch(&direct, &request) == 0 && replacements == 4 && accepted.reset);
  CHECK(accepted.context && accepted.context != first && !accepted.motion_low_res && accepted.auto_exposure
        && accepted.exposure.resource == nullptr && accepted.pre_exposure == 1.f
        && accepted.output_width == 128 && accepted.output_height == 72);
  for (auto field : {&DirectFrame::dilated_depth, &DirectFrame::dilated_motion, &DirectFrame::previous_depth}) {
    auto shared = request;
    shared.*field = bind(depth.Get());
    const int before = direct_calls;
    CHECK(direct_dispatch(&direct, &shared) == 0 && direct_calls == before + 1);
    CHECK(last_direct.options.reset && !shared.options.reset);
    last_direct.options.reset = false;
    CHECK(std::memcmp(&last_direct, &shared, sizeof(shared)) == 0);
    CHECK(direct_dispatch(&direct, &request) == 0 && accepted.reset);
  }
  CHECK(replacements == 7 && direct_calls == 5);
  request.options.output_width = request.options.output_height = 0;
  mode = sr::DispatchResult::FAILED;
  CHECK(direct_dispatch(&direct, &request) == static_cast<int>(0x8000000du) && failures == 1 && direct_calls == 5);
  CHECK(accepted.output_width == 144 && accepted.output_height == 81);
  mode = sr::DispatchResult::BYPASS;
  CHECK(direct_dispatch(&direct, &request) == 0 && direct_calls == 6 && last_direct.options.reset && accepted.reset);
  CHECK(direct_destroy(&direct) == 0 && destroy(&context) == 0 && !direct && !context && retirements == 6);
  fixture_effect_version = 0xc01003;
  CHECK(direct_ratio(1) == 1.5f);
  CHECK(direct_create(&direct, &standalone) == 0 && direct_dispatch(&direct, &request) == 0);
  CHECK(direct_destroy(&direct) == 0 && direct_calls == 7 && retirements == 6);
  fixture_effect_version = 0xc01002;
  CHECK(direct_create(&direct, &standalone) == 0 && direct_dispatch(&direct, &request) == 0);
  CHECK(direct_destroy(&direct) == 0 && direct_calls == 8 && retirements == 6);
  CHECK(direct_ratio(1) == 1.5f);
  sdk_version = 0x401002;
  mode = sr::DispatchResult::SUCCESS;
  CHECK(factory(&standalone.upscaler, device.Get(), &direct, sizeof(direct), 1) == 0);
  CHECK(direct_create(&direct, &standalone) == 0 && direct_dispatch(&direct, &request) == 0);
  CHECK(direct_ratio(1) == 2.f);
  CHECK(direct_destroy(&direct) == 0 && replacements == 8 && accepted.reset && retirements == 7);
  provider::Sweep();
  provider::Uninstall();
  CHECK(ratio(1) == 1.5f && direct_ratio(1) == 1.5f);
  sr::provider_resolution::Uninstall();
  CHECK(direct_dispatch(&direct, &request) == 0 && direct_calls == 9);
  CHECK(dispatch(&context, &frame) == 0 && combined_calls == 13);
  std::printf("SR FSR3 DX11 PASS replaced=%d combined=%d direct=%d failed=%d retired=%d readback=%d\n",
              replacements, combined_calls, direct_calls, failures, retirements, static_cast<int>(readback));
}
