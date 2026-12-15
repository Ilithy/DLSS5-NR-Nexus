/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_4.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <DirectXPackedVector.h>

#include "../sr/runtime_dx11.hpp"

namespace sr_runtime_dx11_cases {

namespace addon = renodx::addons::dlss5;
namespace sr = addon::sr;
namespace native = addon::internal;

inline int Run(const char* project_id_path) {
  native::addon_module = GetModuleHandleW(nullptr);
  reshade::internal::get_reshade_module_handle(native::addon_module);
  addon::lastgasp::Install(native::addon_module, native::kAddonVersion);
  Check(renodx::utils::directx::Initialize(), "initialize DirectX loader");
  std::ifstream input(project_id_path);
  std::string project_id;
  Check(input && std::getline(input, project_id) && project_id.size() == 36, "read the caller's test ProjectID");
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context, deferred;
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                  D3D11_SDK_VERSION, &device, nullptr, &context)) && SUCCEEDED(device->CreateDeferredContext(0, &deferred)),
        "create the application's D3D11 hardware contexts");
  const auto* identity = renodx::utils::directx::NativeIdentity(device.Get());
  native::hooks_enabled = true;
  native::d3d11_swapchain_seen = true;
  native::d3d11_present_seen = true;
  native::dx11_source = native::kDx11SourceNative;
  native::hook_point = native::kHookUpscaled;
  native::enabled = false;
  native::stack_passes = 1;
  native::preset = 2;
  native::nr_adaptive_enabled = false;
  native::control_mask_enabled = false;
  native::edit_reuse_enabled = false;
  native::nr_follow_input_res = false;
  native::nr_resolution_scale = 1.f;
  native::look_mode = false;
  native::norm_governor = 0;
  native::dedupe_mode = addon::kDedupePerEvaluate;
  native::InstallHooks();
  Check(native::Dx11NativeRoute(), "production source selects D3D11");

  constexpr uint32_t WIDTH = 640, HEIGHT = 360, OUTPUT_WIDTH = 960, OUTPUT_HEIGHT = 540;
  constexpr auto FP16 = DXGI_FORMAT_R16G16B16A16_FLOAT;
  using Pixel = std::array<uint16_t, 4>;
  std::vector<Pixel> pixels(WIDTH * HEIGHT);
  for (size_t i = 0; i < pixels.size(); ++i) {
    pixels[i] = (i % WIDTH < WIDTH / 2 ? Pixel{0x3c00, 0x3000, 0x3000, 0x3c00}
                                       : Pixel{0x3000, 0x3c00, 0x3000, 0x3c00});
  }
  const auto texture = [&](DXGI_FORMAT format, const auto& values) {
    const D3D11_TEXTURE2D_DESC desc{.Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1,
        .Format = format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    const D3D11_SUBRESOURCE_DATA data{.pSysMem = values.data(), .SysMemPitch = UINT(WIDTH * sizeof(values.front()))};
    ComPtr<ID3D11Texture2D> result;
    Check(SUCCEEDED(device->CreateTexture2D(&desc, &data, &result)), "create a game input texture");
    return result;
  };
  auto color = texture(FP16, pixels);
  auto depth = texture(DXGI_FORMAT_R32_FLOAT, std::vector<float>(WIDTH * HEIGHT, .5f));
  auto motion = texture(DXGI_FORMAT_R16G16_FLOAT, std::vector<uint32_t>(WIDTH * HEIGHT));
  ComPtr<ID3D11Texture2D> output, readback;
  D3D11_TEXTURE2D_DESC desc{.Width = OUTPUT_WIDTH, .Height = OUTPUT_HEIGHT, .MipLevels = 1, .ArraySize = 1,
      .Format = FP16, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &output)), "create the application's SR destination");
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)), "create the downstream texture");
  ComPtr<ID3D11ShaderResourceView> game_srv;
  Check(SUCCEEDED(device->CreateShaderResourceView(color.Get(), nullptr, &game_srv)), "create an application binding");
  context->PSSetShaderResources(5, 1, game_srv.GetAddressOf());
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);
  sr::FrameDx11 frame{
      .source = sr::Source::FFX, .context = 1, .immediate = context.Get(),
      .color = {color.Get()}, .motion = {motion.Get()}, .depth = {depth.Get()}, .output = {output.Get()},
      .render_width = WIDTH, .render_height = HEIGHT, .output_width = OUTPUT_WIDTH, .output_height = OUTPUT_HEIGHT,
      .jitter_x = .25f, .jitter_y = -.25f, .frame_time_ms = 1000.f / 60.f,
      .hdr = true, .auto_exposure = true, .reset = true};
  sr::enabled = false;
  Check(sr::DispatchDx11(frame) == sr::DispatchResult::BYPASS, "disabled conversion");
  sr::enabled = true;
  sr::preset = 11;
  auto invalid = frame;
  invalid.immediate = deferred.Get();
  Check(sr::DispatchDx11(invalid) == sr::DispatchResult::BYPASS, "deferred contexts cannot dispatch NGX");
  invalid = frame;
  invalid.source = sr::Source::NATIVE;
  Check(sr::DispatchDx11(invalid) == sr::DispatchResult::BYPASS, "native DLSS cannot re-enter translation");
  invalid = frame;
  invalid.output.resource = readback.Get();
  Check(sr::DispatchDx11(invalid) == sr::DispatchResult::BYPASS && !sr::HasDeviceDx11(identity),
        "reject non-UAV destinations before device startup");
  const std::vector<Pixel> blank(OUTPUT_WIDTH * OUTPUT_HEIGHT);
  const auto run = [&](bool startup) {
    context->UpdateSubresource(output.Get(), 0, nullptr, blank.data(), UINT(OUTPUT_WIDTH * sizeof(Pixel)), 0);
    const auto before = sr::Snapshot();
    ++native::present_generation;
    auto result = sr::DispatchDx11(frame);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (startup && result == sr::DispatchResult::BYPASS && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      native::InstallHooks();
      result = sr::DispatchDx11(frame);
    }
    Check(result == sr::DispatchResult::SUCCESS, "real NGX SuperSampling on the application's immediate context");
    const auto observed = sr::Snapshot();
    Check(observed.active && observed.api == sr::Api::DX11 && observed.source == frame.source
              && observed.evaluations == before.evaluations + 1 && observed.successes == before.successes + 1
              && observed.create_preset == int(sr::preset.load()) && observed.create_quality == NVSDK_NGX_PerfQuality_Value_MaxQuality
              && observed.render_width == WIDTH && observed.render_height == HEIGHT
              && observed.output_width == OUTPUT_WIDTH && observed.output_height == OUTPUT_HEIGHT,
          "a single D3D11 dispatch carries the shared settings and original dimensions");
    ComPtr<ID3D11ShaderResourceView> restored;
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    context->PSGetShaderResources(5, 1, &restored);
    context->IAGetPrimitiveTopology(&topology);
    Check(restored.Get() == game_srv.Get() && topology == D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP,
          "both the game resource and input assembler state survive NGX");
    context->CopyResource(readback.Get(), output.Get());
    std::vector<Pixel> image(blank.size());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "read the next application copy");
    for (size_t row = 0; row < OUTPUT_HEIGHT; ++row) {
      std::memcpy(image.data() + row * OUTPUT_WIDTH, static_cast<uint8_t*>(mapped.pData) + row * mapped.RowPitch,
                  OUTPUT_WIDTH * sizeof(Pixel));
    }
    context->Unmap(readback.Get(), 0);
    const auto sample = [&](size_t x) {
      const auto& pixel = image[OUTPUT_WIDTH * (OUTPUT_HEIGHT / 2) + x];
      return DirectX::PackedVector::XMConvertHalfToFloat(pixel[0]) - DirectX::PackedVector::XMConvertHalfToFloat(pixel[1]);
    };
    Check(sample(OUTPUT_WIDTH / 4) > 0 && sample(OUTPUT_WIDTH * 3 / 4) < 0,
          "application texture contains the red and green halves at output resolution");
    return image;
  };
  run(true);
  const auto first = sr::Snapshot();
  Check(sr::HasDeviceDx11(identity) && sr::internal::registry11.devices->front().owned, "cold start owns this device");
  std::cout << "D3D11 SR owned hint=" << first.create_preset << " reported=" << first.ngx_preset
            << " applied=" << first.ngx_preset_override << '\n';
  Check(first.ngx_preset < 0 || first.ngx_preset == first.create_preset || first.ngx_preset_override,
        "optional owned NGX preset feedback belongs to this creation");
  sr::preset = 10;
  run(false);
  Check(first.token != sr::Snapshot().token, "switching preset recreates the feature");
  sr::RetireDx11(frame.source, frame.context);
  sr::CollectDx11();
  Check(!sr::Snapshot().active && native::create_contracts.empty(), "completed streams retire on the D3D11 fence");
  Check(!native::bridge_nr_init_generation && native::Shutdown(false) && !sr::HasDeviceDx11(identity),
        "a self-managed SR-only session has no bridge NR context to close");

  const auto& directory = native::AddonDirectory();
  const wchar_t* paths[]{directory.c_str()};
  const NVSDK_NGX_FeatureCommonInfo common{.PathListInfo = {paths, 1},
      .LoggingInfo = {+[](const char*, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {}, NVSDK_NGX_LOGGING_LEVEL_ON, true}};
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_Init_with_ProjectID(project_id.c_str(), NVSDK_NGX_ENGINE_TYPE_CUSTOM,
              "Nexus-SR-fixture", directory.c_str(), device.Get(), &common)), "the game opens its own NGX session");
  native::InstallHooks();
  sr::preset = 11;
  const auto original = run(true);
  const auto borrowed = sr::Snapshot();
  const auto& owner = sr::internal::registry11.devices->front();
  Check(!owner.owned && borrowed.ngx_preset == -1 && owner.streams.size() == 1,
        "the game retains ownership of NGX and the caller's log callback");
  const auto* handle = owner.streams.front().handle;
  native::enabled = true;
  const auto before = native::successful_evaluations.load();
  const auto copies = native::bridge_waits11.load();
  // The ordinary D3D11 bridge can also return the unedited base while
  // Feature 18 is being created. Match the evaluation and the copy on
  // the very same dispatch, then compare the application's next read.
  bool delivered = false;
  for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 8; ++attempt) {
    const auto frame_copies = native::bridge_waits11.load();
    const auto edited = run(false);
    Check(sr::Snapshot().token == borrowed.token, "enabling NR preserves the existing SR feature");
    const auto evaluations = native::successful_evaluations.load() - before;
    const auto returned = native::bridge_waits11.load() - frame_copies;
    std::cout << "D3D11 SR frame=" << attempt << " NR evaluations=" << evaluations << " copies=" << returned
              << " changed=" << (edited != original) << '\n';
    if (!evaluations) continue;
    Check(evaluations == 1 && returned == 1 && edited != original,
          "the first completed NR dispatch writes its own result into the application's SR output");
    const auto& twin = native::bridge_sets.at(handle)[0];
    const auto* parameters = native::features.at(handle).slots[0].parameters;
    Check(twin.motion12 && twin.depth12 && parameters
              && native::GetD3D12Resource(parameters, "DLSSNR.MVec") == twin.motion12
              && native::GetD3D12Resource(parameters, "DLSSNR.Depth") == twin.depth12,
          "the completed NR evaluation used both native D3D11 guide twins");
    delivered = true;
    break;
  }
  Check(delivered, "the real Upscaled NR bridge completes an evaluation");
  const auto nr_image = native::direct_api.module;
  const bool independent = native::independent_bridge_device != nullptr;
  Check(native::CurrentOriginalNrApi() && native::direct_device == native::bridge.device12,
        "ordinary NR runs on the actual bridge device");
  if (independent) {
    Check(native::direct_device == native::independent_bridge_device && native::bridge_nr_init_generation != 0
              && native::bridge_nr_init_generation == native::original_nr_init_generation,
          "the independent bridge owns this successful ordinary NR initialization");
  } else {
    Check(!native::bridge_nr_init_generation, "legacy device creation does not establish context ownership");
  }
  native::enabled = false;
  Check(native::Shutdown(false) && !sr::HasDeviceDx11(identity) && !sr::Snapshot().active
            && !native::bridge_nr_init_generation && !native::independent_bridge_device
            && !native::direct_device && native::owned_original_nr_module == nr_image,
        "release translated streams and NR while the application continues");
  NVSDK_NGX_Parameter* capability = nullptr;
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_GetCapabilityParameters(&capability)) && capability != nullptr
            && NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_DestroyParameters(capability)), "the caller still owns its Core");
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_Shutdown1(device.Get())), "only the game closes its own session");
  std::cout << "D3D11 SR actual_calls=" << sr::Snapshot().evaluations << " NR bridge_copies="
            << native::bridge_waits11.load() - copies << " independent_nr_context=" << independent << '\n';
  std::cout << "PASS case=sr-runtime-dx11 evidence=NATIVE_NGX+NATIVE_GPU\n";
  return 0;
}

}  // namespace sr_runtime_dx11_cases
