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
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <DirectXPackedVector.h>
#include <nvsdk_ngx_helpers.h>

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
  // Passing a null list cannot request 11.1, which the DX11 FidelityFX
  // backend needs for its full set of compute UAV slots.
#if defined(NR_NEXUS_TEST_FSR3_DX11_SDK)
  constexpr D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_1};
  constexpr auto level_count = UINT(std::size(levels));
#else
  constexpr const D3D_FEATURE_LEVEL* levels = nullptr;
  constexpr UINT level_count = 0;
#endif
  Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, level_count,
                  D3D11_SDK_VERSION, &device, nullptr, &context)) && SUCCEEDED(device->CreateDeferredContext(0, &deferred)),
        "create the application's D3D11 hardware contexts");
  const auto* identity = renodx::utils::directx::NativeIdentity(device.Get());
  native::hooks_enabled = true;
  native::d3d11_swapchain_seen = false;
  native::d3d11_present_seen = false;
  native::dx11_source = native::kDx11SourceAuto;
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
  native::InstallHooks(false, true);
  Check(!native::Dx11NativeRoute(), "a D3D11 device alone does not determine the presentation route");

  constexpr uint32_t OUTPUT_WIDTH = 960, OUTPUT_HEIGHT = 540;
#if defined(NR_NEXUS_TEST_FSR3_DX11_SDK)
  const auto module_path = native::AddonDirectory() / L"nexus-test-fsr3-dx11.dll";
  const auto module = LoadLibraryExW(module_path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  Check(module != nullptr, "load the DX11 SDK fixture beside the executable");
#endif
  // The SDK appeared after device creation. Its first size query and
  // context creation can both precede the application's first Present.
  native::d3d11_swapchain_seen = true;
  native::InstallHooks(false, true);
  Check(native::Dx11NativeRoute() && !native::d3d11_present_seen, "swapchain scan selects native D3D11");
#if defined(NR_NEXUS_TEST_FSR3_DX11_SDK)
  using QueryFn = int (*)(uint32_t*, uint32_t*, uint32_t, uint32_t, uint32_t);
  const auto query = reinterpret_cast<QueryFn>(GetProcAddress(module, "ffxFsr3GetRenderResolutionFromQualityMode"));
  Check(query != nullptr, "bind the public FSR3 render size query");
  constexpr uint32_t FSR3_BALANCED = 2, FSR3_PERFORMANCE = 3;
  const auto render_size = [&](uint32_t mode) {
    sr::RenderExtent result{};
    Check(query(&result.width, &result.height, OUTPUT_WIDTH, OUTPUT_HEIGHT, mode) == 0,
          "query FSR3 at a fixed presentation resolution");
    return result;
  };
  constexpr auto MODE = sr::GameMode::PERFORMANCE;
  auto& ratio = sr::game_ratios[static_cast<size_t>(MODE)];
  sr::enabled = false;
  const auto original_size = render_size(FSR3_PERFORMANCE);
  const auto balanced_size = render_size(FSR3_BALANCED);
  const auto prior_query = sr::SizeQuerySnapshot(sr::Source::FFX, MODE);
  ratio = 6667;
  sr::enabled = true;
  const auto selected_size = render_size(FSR3_PERFORMANCE);
  Check(render_size(FSR3_BALANCED) == balanced_size && balanced_size != selected_size,
        "the adjacent Balanced mode keeps its SDK recommendation");
  const auto receipt = sr::SizeQuerySnapshot(sr::Source::FFX, MODE);
  Check(original_size == sr::RenderExtent{480, 270} && selected_size == sr::RenderExtent{640, 360}
            && receipt.size_queries == prior_query.size_queries + 1 && receipt.size_mode == static_cast<int>(FSR3_PERFORMANCE)
            && !receipt.size_unified && receipt.size_basis_points == 6667
            && receipt.output == sr::RenderExtent{OUTPUT_WIDTH, OUTPUT_HEIGHT}
            && receipt.original == original_size && receipt.returned == selected_size,
        "only Performance receives the configured render percentage");
  const auto [WIDTH, HEIGHT] = selected_size;
  std::cout << "D3D11 FSR3 query Performance=" << original_size.width << 'x' << original_size.height
            << " basis_points=" << receipt.size_basis_points << " returned=" << WIDTH << 'x' << HEIGHT
            << " Balanced=" << balanced_size.width << 'x' << balanced_size.height
            << " output=" << OUTPUT_WIDTH << 'x' << OUTPUT_HEIGHT << '\n';
#else
  constexpr uint32_t WIDTH = 640, HEIGHT = 360;
#endif
  native::d3d11_present_seen = true;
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
  const auto check_bindings = [&] {
    ComPtr<ID3D11ShaderResourceView> restored;
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    context->PSGetShaderResources(5, 1, &restored);
    context->IAGetPrimitiveTopology(&topology);
    Check(restored.Get() == game_srv.Get() && topology == D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP,
          "both the game resource and input assembler state survive NGX");
  };
  const auto read_output = [&] {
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
    check_bindings();
    return read_output();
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
#if defined(NR_NEXUS_TEST_FSR3_DX11_SDK)
  // Use the warmed device, but a fresh SDK-owned context. None of the
  // three calls below submits a synthetic FrameDx11 to the translator.
  using PrepareFn = int (*)(ID3D11DeviceContext*, ID3D11Texture2D*, ID3D11Texture2D*, ID3D11Texture2D*,
                            ID3D11Texture2D*, void**, const void**);
  using DispatchFn = int (*)(void*, const void*);
  using DestroyFn = int (*)(void*);
  const auto prepare = reinterpret_cast<PrepareFn>(GetProcAddress(module, "NexusPrepareFsr3Dx11"));
  const auto dispatch = reinterpret_cast<DispatchFn>(GetProcAddress(module, "ffxFsr3ContextDispatchUpscale"));
  const auto destroy = reinterpret_cast<DestroyFn>(GetProcAddress(module, "ffxFsr3ContextDestroy"));
  Check(prepare && dispatch && destroy && GetProcAddress(module, "ffxGetInterfaceDX11")
            && GetProcAddress(module, "ffxFsr3ContextCreate"), "bind real FidelityFX SDK exports");
  sr::enabled = false;
  for (auto* input_texture : {color.Get(), motion.Get(), depth.Get()}) {
    D3D11_TEXTURE2D_DESC input_desc{};
    input_texture->GetDesc(&input_desc);
    Check(input_desc.Width == selected_size.width && input_desc.Height == selected_size.height,
          "allocate all three input textures at the size returned by the SDK query");
  }
  void* effect = nullptr;
  const void* request = nullptr;
  Check(prepare(context.Get(), color.Get(), motion.Get(), depth.Get(), output.Get(), &effect, &request) == 0
            && effect && request, "create the real FSR3 upscaling-only effect");
  sr::fsr3::abi::Parameters region{};
  std::memcpy(&region, static_cast<const std::byte*>(request) + offsetof(sr::fsr3::abi::Dispatch, values), sizeof(region));
  Check(region.render.width == WIDTH && region.render.height == HEIGHT
            && region.upscale.width == OUTPUT_WIDTH && region.upscale.height == OUTPUT_HEIGHT,
        "the SDK dispatch consumes the queried input region and keeps the presentation size");
  const auto submit = [&](bool replace) {
    sr::enabled = replace;
    context->ClearState();
    context->UpdateSubresource(output.Get(), 0, nullptr, blank.data(), UINT(OUTPUT_WIDTH * sizeof(Pixel)), 0);
    context->PSSetShaderResources(5, 1, game_srv.GetAddressOf());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);
    ++native::present_generation;
    const auto prior = sr::Snapshot();
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto& counters = sr::fsr3::dx11::internal::Provider<true>::hooks.counters;
    const auto calls = counters.calls.load(), forwarded = counters.forwarded.load(), replaced = counters.replaced.load();
#endif
    Check(dispatch(effect, request) == 0, "dispatch through the FSR3 SDK boundary");
    const auto observed = sr::Snapshot();
    std::cout << "D3D11 FSR3 sdk replace=" << replace << " evaluations=" << observed.evaluations - prior.evaluations
              << " successes=" << observed.successes - prior.successes << '\n';
    Check(observed.evaluations == prior.evaluations + replace && observed.successes == prior.successes + replace,
          "exactly one NGX evaluation on takeover and none on pass-through");
#if defined(NR_NEXUS_DEV_CONTROL)
    std::cout << "D3D11 FSR3 sdk calls=" << counters.calls - calls << " forwarded=" << counters.forwarded - forwarded
              << " replaced=" << counters.replaced - replaced << '\n';
    Check(counters.calls == calls + 1 && counters.forwarded == forwarded + !replace && counters.replaced == replaced + replace,
          "only one provider owns each SDK dispatch");
#endif
    if (replace) {
      check_bindings();
      Check(observed.active && observed.api == sr::Api::DX11 && observed.source == sr::Source::FFX
                && observed.render_confirmed && observed.game_mode == sr::GameMode::UNKNOWN
                && observed.create_preset == int(sr::preset.load()) && observed.create_quality == NVSDK_NGX_PerfQuality_Value_MaxQuality
                && observed.render_width == WIDTH && observed.render_height == HEIGHT
                && observed.output_width == OUTPUT_WIDTH && observed.output_height == OUTPUT_HEIGHT,
            "the FSR3 takeover preserves the input rectangle, output rectangle and unified settings");
      const auto& streams = sr::internal::registry11.devices->front().streams;
      Check(streams.size() == 1 && streams.front().parameters, "one live translated FSR3 stream");
      const auto* parameters = streams.front().parameters;
      Check(addon::bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Color) == color.Get()
                && addon::bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_MotionVectors) == motion.Get()
                && addon::bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Depth) == depth.Get()
                && addon::bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Output) == output.Get(),
            "the NGX parameters reference the SDK's original textures");
    }
    return read_output();
  };
  const auto sdk_before = submit(false);
  const auto translated = submit(true);
  const auto sdk_after = submit(false);
  Check(render_size(FSR3_PERFORMANCE) == original_size, "disabling conversion restores the SDK size recommendation");
  ratio = 0;
  Check(sdk_before != translated && sdk_after != translated, "the downstream copy distinguishes both SDK controls from DLSS");
  context->ClearState();
  Check(destroy(effect) == 0, "release the SDK context after all three downstream reads");
  sr::CollectDx11();
  Check(!sr::Snapshot().active && native::create_contracts.empty()
            && sr::internal::registry11.devices->front().streams.empty(), "no pending SR resources after the fallback and destroy");
  sr::provider_resolution::Uninstall();
  sr::fsr3::dx11::Uninstall();
  Check(FreeLibrary(module), "release the FSR3 test image after hook removal");
  sr::enabled = true;
  context->PSSetShaderResources(5, 1, game_srv.GetAddressOf());
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);
  std::cout << "D3D11 FSR3 SDK 640x360->960x540 OFF_ON_OFF=passed ngx=0,1,0 application_reads=3\n";
#endif
  Check(!native::bridge_nr_init_generation && native::Shutdown(false) && !sr::HasDeviceDx11(identity),
        "a self-managed SR-only session has no bridge NR context to close");

  const auto& directory = native::AddonDirectory();
  const sr::RuntimePaths paths(directory);
  const NVSDK_NGX_FeatureCommonInfo common{.PathListInfo = paths.Info(),
      .LoggingInfo = {+[](const char*, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {}, NVSDK_NGX_LOGGING_LEVEL_ON, true}};
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_Init_with_ProjectID(project_id.c_str(), NVSDK_NGX_ENGINE_TYPE_CUSTOM,
              "Nexus-SR-fixture", directory.c_str(), device.Get(), &common)), "the game opens its own NGX session");
  native::InstallHooks();
  sr::preset = 11;
  // Exercise the game's own SDK entry points before a translated stream
  // has a chance to query the session's capability map.
  sr::RuntimeIdentity native_version;
  try {
    NVSDK_NGX_Parameter* allocated = nullptr;
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_AllocateParameters(&allocated)) && allocated,
          "game allocates an empty D3D11 parameter map");
    std::unique_ptr<NVSDK_NGX_Parameter, decltype(&NVSDK_NGX_D3D11_DestroyParameters)> parameters(
        allocated, &NVSDK_NGX_D3D11_DestroyParameters);
    const auto has_sr_callback = [&] {
      for (const auto* key : {NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, NVSDK_NGX_Parameter_DLSSGetStatsCallback}) {
        void* callback = nullptr;
        if (NVSDK_NGX_SUCCEED(allocated->Get(key, &callback)) && callback) return true;
      }
      return false;
    };
    Check(!has_sr_callback(), "AllocateParameters omits both SR callbacks");
    context->ClearState();
    context->UpdateSubresource(output.Get(), 0, nullptr, blank.data(), UINT(OUTPUT_WIDTH * sizeof(Pixel)), 0);
    ++native::present_generation;
    const auto prior = sr::Snapshot();
    NVSDK_NGX_DLSS_Create_Params creation{
        .Feature = {WIDTH, HEIGHT, OUTPUT_WIDTH, OUTPUT_HEIGHT, NVSDK_NGX_PerfQuality_Value_MaxQuality},
        .InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure
                                | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes,
        .InEnableOutputSubrects = true};
    NVSDK_NGX_Handle* created = nullptr;
    Check(NVSDK_NGX_SUCCEED(NGX_D3D11_CREATE_DLSS_EXT(context.Get(), &created, allocated, &creation)) && created,
          "game creates native D3D11 SR through the public SDK");
    std::unique_ptr<NVSDK_NGX_Handle, decltype(&NVSDK_NGX_D3D11_ReleaseFeature)> feature(
        created, &NVSDK_NGX_D3D11_ReleaseFeature);
    const auto binding = native::create_contracts.at(created).sr_binding;
    Check(!has_sr_callback() && binding.token == prior.creates + 1 && binding.source == sr::Source::NATIVE
              && binding.api == sr::Api::DX11 && binding.create_preset == 11
              && binding.create_quality == NVSDK_NGX_PerfQuality_Value_MaxQuality,
          "the native create keeps the game's map free of capability callbacks and uses the shared preset");
    NVSDK_NGX_D3D11_DLSS_Eval_Params evaluation{
        .Feature = {color.Get(), output.Get()}, .pInDepth = depth.Get(), .pInMotionVectors = motion.Get(),
        .InJitterOffsetX = frame.jitter_x, .InJitterOffsetY = frame.jitter_y,
        .InRenderSubrectDimensions = {WIDTH, HEIGHT}, .InReset = 1, .InFrameTimeDeltaInMsec = frame.frame_time_ms};
    Check(NVSDK_NGX_SUCCEED(NGX_D3D11_EVALUATE_DLSS_EXT(context.Get(), created, allocated, &evaluation)),
          "game evaluates the same native feature once");
    read_output();
    const auto observed = sr::Snapshot();
    native_version = observed.runtime;
    std::cout << "D3D11 SR native allocated_callbacks=0 creates=" << observed.creates - prior.creates
              << " evaluations=" << observed.evaluations - prior.evaluations << " successes=" << observed.successes - prior.successes
              << " version=" << native_version.major << '.' << native_version.minor << '.' << native_version.patch << '.'
              << native_version.revision << " evidence=" << static_cast<unsigned>(native_version.evidence) << std::endl;
    Check(observed.active && observed.token == binding.token && observed.creates == prior.creates + 1
              && observed.evaluations == prior.evaluations + 1 && observed.successes == prior.successes + 1
              && observed.game_mode == sr::GameMode::QUALITY && observed.render_confirmed
              && observed.render_width == WIDTH && observed.render_height == HEIGHT
              && native_version && native_version.evidence == sr::RuntimeEvidence::CALLBACK_IMAGE
              && native_version == binding.runtime && !sr::HasDeviceDx11(identity),
          "one successful native evaluation retains its creation's Core callback identity without translation");
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_ReleaseFeature(feature.release())) && !sr::Snapshot().active
              && native::create_contracts.empty(), "retire the native feature through the game SDK");
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_DestroyParameters(parameters.release())),
          "release the game's original allocated map");
  } catch (...) {
    native::Shutdown(false);
    NVSDK_NGX_D3D11_Shutdown1(device.Get());
    throw;
  }
  context->ClearState();
  context->PSSetShaderResources(5, 1, game_srv.GetAddressOf());
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);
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
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_GetCapabilityParameters(&capability)) && capability,
        "the caller still owns its Core");
  const auto caller_version = sr::ResolveRuntime(capability);
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_DestroyParameters(capability)), "game releases its capability map");
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D11_Shutdown1(device.Get())), "only the game closes its own session");
  Check(caller_version == native_version, "the unhooked caller's capability map confirms the native SR version");
  std::cout << "D3D11 SR actual_calls=" << sr::Snapshot().evaluations << " NR bridge_copies="
            << native::bridge_waits11.load() - copies << " independent_nr_context=" << independent << '\n';
  std::cout << "PASS case=sr-runtime-dx11 evidence=NATIVE_NGX+NATIVE_GPU\n";
  return 0;
}

}  // namespace sr_runtime_dx11_cases
