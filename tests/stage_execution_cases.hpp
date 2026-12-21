/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <iostream>
#include <map>
#include <memory>
#include <vector>

// Included by fg_native_tests.cpp after its WARP host and model stand-ins.
// This case uses production NR scheduling/shaders and a GPU copy SR consumer;
// neither the model stand-in nor that consumer implements NVIDIA SR/NR.
namespace stage_execution_cases {
namespace addon = renodx::addons::dlss5;

struct Snapshot {
  ComPtr<ID3D12Resource> readback;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pixel_bytes = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

  std::vector<uint8_t> Pixels() const {
    uint8_t* mapped = nullptr;
    Check(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "stage readback map");
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * pixel_bytes);
    for (uint32_t y = 0; y < height; ++y) {
      std::memcpy(pixels.data() + static_cast<size_t>(y) * width * pixel_bytes,
                  mapped + footprint.Offset + static_cast<size_t>(y) * footprint.Footprint.RowPitch,
                  static_cast<size_t>(width) * pixel_bytes);
    }
    readback->Unmap(0, nullptr);
    return pixels;
  }
};

Snapshot Capture(Gpu& gpu, ID3D12Resource* texture, D3D12_RESOURCE_STATES resting_state) {
  const auto desc = texture->GetDesc();
  Snapshot snapshot;
  snapshot.width = static_cast<uint32_t>(desc.Width);
  snapshot.height = desc.Height;
  snapshot.pixel_bytes = addon::screenshot::internal::DiagnosticPixelBytes(desc.Format);
  snapshot.format = desc.Format;
  Check(snapshot.pixel_bytes != 0, "stage capture has a supported pixel format");
  uint64_t bytes = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &snapshot.footprint, nullptr, nullptr, &bytes);
  snapshot.readback = gpu.Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
  gpu.Transition(texture, resting_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
  const D3D12_TEXTURE_COPY_LOCATION from{.pResource = texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  const D3D12_TEXTURE_COPY_LOCATION to{.pResource = snapshot.readback.Get(),
      .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = snapshot.footprint};
  gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, resting_state);
  return snapshot;
}

struct Evaluation {
  const NVSDK_NGX_Handle* handle = nullptr;
  int reset = -1;
  Snapshot input;
  Snapshot output;
  float intensity = 0.f;
  uint32_t style = 0;
  float tone = 0.f;
  std::vector<float> look_strengths;
  std::vector<std::pair<float, float>> result_strengths;
  ID3D12Resource* actual_motion = nullptr;
  ID3D12Resource* actual_depth = nullptr;
  float actual_scale = 0.f;
};
inline std::vector<Evaluation> evaluations;
inline std::map<const NVSDK_NGX_Handle*, uint32_t> presets;
inline bool capture_model_output = false;
inline bool inspect_spatial_guides = false;
inline bool substitute_hdr_shadow_lift = false;
inline uint32_t refused_spatial_create_width = 0;
inline uint32_t refused_spatial_create_height = 0;
inline uint32_t observed_spatial_create_refusals = 0;
using ConstantsFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, const void*, UINT);
inline ConstantsFn real_constants = nullptr;
inline bool observe_constants = false;
inline uint32_t bound_spatial_v6_axes = 0;
inline bool inspect_spatial_pair = false;
inline bool refuse_spatial_pair_tail = false;
inline uint32_t recorded_pair_guides = 0;
inline uint32_t observed_spatial_pair_tail_refusals = 0;

void STDMETHODCALLTYPE ObserveConstants(ID3D12GraphicsCommandList* list, UINT index, UINT count,
                                        const void* data, UINT offset) {
  if (observe_constants && list == model_gpu->list.Get() && index == 2 && count == 16 && offset == 28) {
    ++bound_spatial_v6_axes;
  }
  if (observe_constants && list == model_gpu->list.Get() && index == 2 && offset == 0 && !evaluations.empty()) {
    if (count == sizeof(addon::look::Constants) / 4) {
      addon::look::Constants constants;
      std::memcpy(&constants, data, sizeof(constants));
      evaluations.back().look_strengths.push_back(constants.strength);
    } else if (count == 24) {
      // BindCodec's legacy layout: transfer and colour are dwords 11/12.
      std::array<float, 24> words;
      std::memcpy(words.data(), data, sizeof(words));
      evaluations.back().result_strengths.emplace_back(words[11], words[12]);
    }
  }
  if (observe_constants && inspect_spatial_pair && list == model_gpu->list.Get() && index == 0
      && count == sizeof(addon::foveated_nr::GuideConstants) / sizeof(uint32_t) && offset == 0) {
    addon::foveated_nr::GuideConstants arguments;
    std::memcpy(&arguments, data, sizeof(arguments));
    if (arguments.work_size == std::array{45u, 30u}
        && arguments.depth_view[2] == 8u && arguments.motion_view[2] == 8u) {
      ++recorded_pair_guides;
    }
  }
  real_constants(list, index, count, data, offset);
}

struct ConstantsObserver {
  explicit ConstantsObserver(Gpu& gpu) {
    real_constants = reinterpret_cast<ConstantsFn>((*reinterpret_cast<void***>(gpu.list.Get()))[35]);
    Check(DetourTransactionBegin() == NO_ERROR && DetourUpdateThread(GetCurrentThread()) == NO_ERROR,
          "stage constants observer transaction");
    Check(DetourAttach(reinterpret_cast<PVOID*>(&real_constants), reinterpret_cast<PVOID>(ObserveConstants)) == NO_ERROR
              && DetourTransactionCommit() == NO_ERROR, "stage constants observer attached");
    observe_constants = true;
  }
  ~ConstantsObserver() {
    observe_constants = false;
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    DetourDetach(reinterpret_cast<PVOID*>(&real_constants), reinterpret_cast<PVOID>(ObserveConstants));
    DetourTransactionCommit();
  }
};

NVSDK_NGX_Result NVSDK_CONV Create(ID3D12GraphicsCommandList* list, NVSDK_NGX_Feature feature,
                                 const NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** handle) {
  if (feature == native::kFeatureDlssNr && refused_spatial_create_width != 0
      && native::GetUInt(parameters, NVSDK_NGX_Parameter_Width) == refused_spatial_create_width
      && native::GetUInt(parameters, NVSDK_NGX_Parameter_Height) == refused_spatial_create_height) {
    ++observed_spatial_create_refusals;
    *handle = nullptr;
    return NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
  }
  const auto result = CreateModel(list, feature, parameters, handle);
  if (NVSDK_NGX_SUCCEED(result)) {
    presets[*handle] = native::GetUInt(parameters, "DLSSNR.Hint.Render.Preset");
  }
  return result;
}

NVSDK_NGX_Result NVSDK_CONV Evaluate(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
                                   const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback callback) {
  auto* input = native::GetD3D12Resource(parameters, "DLSSNR.Color");
  Check(input != nullptr, "stage model receives production encoded input");
  evaluations.push_back({.handle = handle, .reset = native::GetInt(parameters, "DLSSNR.Reset", -1),
      .input = Capture(*model_gpu, input, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
      .intensity = native::GetFloat(parameters, "DLSSNR.Intensity"),
      .style = native::GetUInt(parameters, "DLSSNR.Style"),
      .tone = native::GetFloat(parameters, "DLSSNR.LocalToneStrength")});
  if (inspect_spatial_guides) {
    auto& sample = evaluations.back();
    sample.actual_motion = native::GetD3D12Resource(parameters, "DLSSNR.MVec");
    sample.actual_depth = native::GetD3D12Resource(parameters, "DLSSNR.Depth");
    sample.actual_scale = native::GetFloat(parameters, "DLSSNR.MVecScaleX");
  }
  const bool compact_pair = inspect_spatial_pair && evaluations.back().input.width == 45u
      && evaluations.back().input.height == 30u && evaluations.back().actual_scale == 1.f;
  if (compact_pair && refuse_spatial_pair_tail && evaluations.size() == 2u) {
    ++observed_spatial_pair_tail_refusals;
    return NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
  }
  const auto result = EvaluateModel(list, handle, parameters, callback);
  if (NVSDK_NGX_FAILED(result)) return result;
  auto* output = native::GetD3D12Resource(parameters, "DLSSNR.Output");
  const auto input_desc = input->GetDesc();
  const auto output_desc = output->GetDesc();
  Check(input_desc.Width == output_desc.Width && input_desc.Height == output_desc.Height
            && input_desc.Format == output_desc.Format, "identity model has an equal-size encoded input/output contract");
  // Keep the stand-in's call/reset accounting while supplying a distinguishable edit for the dark comparison.
  model_gpu->Transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
  const bool pair_first_edit = (compact_pair && evaluations.size() == 1u);
  if (substitute_hdr_shadow_lift || pair_first_edit) {
    Check(output_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT, "fixture edit substitute uses FP16 proxy data");
    using HalfPixel = std::array<uint16_t, 4>;
    const HalfPixel pixel = (pair_first_edit ? HalfPixel{0x3A00u, 0x3626u, 0x37C8u, 0x3C00u}
                                            : HalfPixel{0x3B33u, 0x3B33u, 0x3B33u, 0x3800u});
    const std::vector<HalfPixel> lift(output_desc.Width * output_desc.Height, pixel);
    auto transfer = model_gpu->CreateTextureTransfer(output);
    model_gpu->UploadTexture(output, transfer, reinterpret_cast<const uint8_t*>(lift.data()),
        lift.size() * sizeof(HalfPixel), output_desc.Width * sizeof(HalfPixel));
    model_gpu->uploads.push_back(std::move(transfer.upload));
  } else {
    model_gpu->Transition(input, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = input, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    model_gpu->Transition(input, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  }
  model_gpu->Transition(output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (capture_model_output) {
    evaluations.back().output = Capture(*model_gpu, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  return result;
}


enum class FoveatedTestColor { SDR, RELATIVE_V6, SCRGB_V6, PQ_V6 };
int RunFoveatedStage(FoveatedTestColor color = FoveatedTestColor::SDR) {
  const bool relative_v6 = color == FoveatedTestColor::RELATIVE_V6;
  const bool scrgb = color == FoveatedTestColor::SCRGB_V6;
  const bool pq = color == FoveatedTestColor::PQ_V6;
  const bool absolute_v6 = scrgb || pq;
  const bool hdr = relative_v6 || absolute_v6;
  const bool fp16 = relative_v6 || scrgb;
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu(false);
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    gpu.device.As(&info);
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::dedupe_mode.store(addon::kDedupePerEvaluate);
    native::hook_point.store(native::kHookUpscaled);
    native::stack_passes.store(1);
    native::nr_follow_input_res.store(false);
    native::nr_resolution_scale.store(.67f);
    native::nr_adaptive_enabled.store(false);
    native::gpu_timers_enabled.store(true);
    native::edit_reuse_enabled.store(false);
    native::control_mask_enabled.store(false);
    if (hdr) {
      native::linear_unit_nits.store(scrgb ? 80.f : 0.f);
      native::source_encoding.store(0u);
      native::display_pedestal.store(0u);
    }
    native::look_mode.store(false);
    native::look_upsample.store(addon::look::kUpsampleClassic);
    native::look_accumulation_mode.store(static_cast<uint32_t>(addon::look::AccumulationMode::OPTICAL_FLOW));
    native::chained_temporal_history.store(true);
    native::preset.store(2);
    native::motion_scale_x_multiplier.store(1.f);
    native::motion_scale_y_multiplier.store(1.f);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = Create;
    native::direct_api.evaluate = Evaluate;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::direct_runtime_requirements.dual_models = true;
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = addon::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = addon::bridge::DestroyOwnedParameters;
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "foveated stage queue completion hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "foveated stage command-list state hooks");
    gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);

    constexpr uint32_t WIDTH = 96, HEIGHT = 64, GUIDE = 8;
    const auto COLOR = (fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT
                             : pq ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM);
    constexpr auto READY = NATIVE_INPUT_STATE;
    constexpr auto OUTPUT_READY = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    const auto texture = [&](UINT width, UINT height, DXGI_FORMAT format, D3D12_RESOURCE_STATES ready) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = format, .SampleDesc = {1, 0}, .Flags = (ready == OUTPUT_READY
              ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE)};
      ComPtr<ID3D12Resource> result;
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          ready, nullptr, IID_PPV_ARGS(&result))), "foveated stage texture");
      return result;
    };
    const auto fill = [&]<typename Pixel>(ID3D12Resource* resource, D3D12_RESOURCE_STATES ready, const Pixel& pixel) {
      const auto desc = resource->GetDesc();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
      uint8_t* mapped = nullptr;
      Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "foveated stage upload map");
      for (uint32_t row = 0; row < desc.Height; ++row) {
        for (uint32_t col = 0; col < desc.Width; ++col) {
          std::memcpy(mapped + footprint.Offset + row * footprint.Footprint.RowPitch + col * sizeof(pixel), &pixel, sizeof(pixel));
        }
      }
      upload->Unmap(0, nullptr);
      gpu.Transition(resource, ready, D3D12_RESOURCE_STATE_COPY_DEST);
      const D3D12_TEXTURE_COPY_LOCATION src{.pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = footprint};
      const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = resource, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      gpu.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
      gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_DEST, ready);
      gpu.uploads.push_back(upload);
    };
    auto source = texture(GUIDE, GUIDE, COLOR, READY);
    auto output = texture(WIDTH, HEIGHT, COLOR, OUTPUT_READY);
    auto depth = texture(GUIDE, GUIDE, DXGI_FORMAT_R32_FLOAT, READY);
    auto motion = texture(GUIDE, GUIDE, DXGI_FORMAT_R16G16_FLOAT, READY);
    constexpr uint32_t PIXEL = 0x9A7C6248u;
    constexpr uint32_t PQ_PIXEL = (2u << 30u) | (570u << 20u) | (500u << 10u) | 420u;
    constexpr std::array<uint16_t, 4> LINEAR_PIXEL{0xB000u, 0x3800u, 0x4000u, 0x3800u};
    constexpr std::array<uint16_t, 4> RELATIVE_DARK_PIXEL{0x1819u, 0x1819u, 0x1819u, 0x3355u};
    if (fp16) {
      fill(source.Get(), READY, LINEAR_PIXEL);
    } else {
      fill(source.Get(), READY, pq ? PQ_PIXEL : PIXEL);
    }
    fill(depth.Get(), READY, 0x3F000000u);
    fill(motion.Get(), READY, 0u);
    gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);

    addon::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_Parameter_Color, source.Get());
    parameters.Set(NVSDK_NGX_Parameter_Output, output.Get());
    parameters.Set(NVSDK_NGX_Parameter_Depth, depth.Get());
    parameters.Set(NVSDK_NGX_Parameter_MotionVectors, motion.Get());
    parameters.Set(NVSDK_NGX_Parameter_Width, GUIDE);
    parameters.Set(NVSDK_NGX_Parameter_Height, GUIDE);
    parameters.Set(NVSDK_NGX_Parameter_OutWidth, WIDTH);
    parameters.Set(NVSDK_NGX_Parameter_OutHeight, HEIGHT);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, GUIDE);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, GUIDE);
    parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
        static_cast<uint32_t>(NVSDK_NGX_DLSS_Feature_Flags_MVLowRes
            | (hdr ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0)));
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, 2.f);
    parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 2.f);
    parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, 0.f);
    parameters.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, 0.f);
    parameters.Set(NVSDK_NGX_Parameter_Reset, 0u);
    const auto* source_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x1FE51});
    native::RegisterCreatedFeatureLocked(source_handle, native::kFeatureDlss, &parameters);
    constexpr uint32_t GLOBAL_W = 64, GLOBAL_H = 43;
    const auto compact = native::FoveatedWorkSize(
        {.width = GLOBAL_W, .height = GLOBAL_H}, addon::foveated_nr::MakeCenterAxes());
    Check(compact.width != 0 && compact.height != 0
        && compact.width < GLOBAL_W && compact.height < GLOBAL_H,
        "fixed 67% cap leaves enough physical room for the spatial mapping");
    capture_model_output = true;
    inspect_spatial_guides = true;
    std::unique_ptr<ConstantsObserver> constants_observer;
    if (hdr) {
      constants_observer = std::make_unique<ConstantsObserver>(gpu);
    }
    enum class Phase : uint32_t {
      UNIFORM, SPATIAL, SAME_GRID_POSITION, CUSTOM_LAYOUT, STOCK_AREA,
      LIFT, PEDESTAL, PROTECTED_LIFT, PROTECTED_PEDESTAL, RESTORE, CREATE_REFUSAL, FEED_V2, ABS_AUTO_BASE, ABS_AUTO,
    };
    std::array<bool, static_cast<size_t>(Phase::ABS_AUTO) + 1u> published_history{};
    std::vector<uint8_t> absolute_auto_reference;
    uint16_t lowest_unrestored_dark = UINT16_MAX;
    uint16_t highest_restored_dark = 0u;
    uint16_t highest_protected_dark = 0u;
    for (const auto phase : {Phase::UNIFORM, Phase::SPATIAL, Phase::SAME_GRID_POSITION, Phase::CUSTOM_LAYOUT,
             Phase::STOCK_AREA, Phase::LIFT, Phase::PEDESTAL, Phase::PROTECTED_LIFT, Phase::PROTECTED_PEDESTAL,
             Phase::RESTORE, Phase::CREATE_REFUSAL,
             Phase::FEED_V2, Phase::ABS_AUTO_BASE, Phase::ABS_AUTO}) {
      const bool layout_change = phase == Phase::SAME_GRID_POSITION || phase == Phase::CUSTOM_LAYOUT || phase == Phase::STOCK_AREA;
      if (hdr && layout_change) continue;
      const bool protected_dark = phase == Phase::PROTECTED_LIFT || phase == Phase::PROTECTED_PEDESTAL;
      const bool compare_dark = protected_dark || phase == Phase::LIFT || phase == Phase::PEDESTAL;
      const bool force_pedestal = phase == Phase::PEDESTAL || phase == Phase::PROTECTED_PEDESTAL;
      const bool refusing_feed = phase == Phase::FEED_V2;
      const bool absolute_auto = phase == Phase::ABS_AUTO;
      const bool absolute_auto_base = phase == Phase::ABS_AUTO_BASE;
      const bool absolute_auto_codec = absolute_auto || absolute_auto_base;
      if ((compare_dark && !relative_v6) || (refusing_feed && !hdr) || (absolute_auto_codec && !absolute_v6)) continue;
      const bool refusing_create = phase == Phase::CREATE_REFUSAL;
      if (absolute_v6 && (refusing_create || phase == Phase::RESTORE)) continue;
      const bool requested_spatial = phase != Phase::UNIFORM && phase != Phase::RESTORE && !absolute_auto_base;
      const bool spatial = requested_spatial && !refusing_create && !refusing_feed && !absolute_auto;
      native::codec_mode.store(absolute_v6 && !absolute_auto_codec ? 3u : hdr ? 2u : 0u);
      substitute_hdr_shadow_lift = compare_dark;
      if (relative_v6) {
        // Isolate the legacy pedestal, then repeat with the same simulated
        // model lift and protection active at both resolve and commit.
        native::hdr_brightness_protection.store(compare_dark && !protected_dark ? 0.f : 1.f);
        native::display_pedestal.store(force_pedestal ? 1u : 0u);
      }
      native::feed_mode.store(refusing_feed ? 2u : 0u);
      refused_spatial_create_width = (refusing_create ? compact.width : 0u);
      refused_spatial_create_height = (refusing_create ? compact.height : 0u);
      native::nr_foveated_enabled.store(requested_spatial);
      if (layout_change) {
        const auto old_configuration = native::configuration_generation.load();
        auto expected = addon::foveated_nr::kDefaultLayout;
        const bool custom = phase == Phase::CUSTOM_LAYOUT;
        if (phase == Phase::SAME_GRID_POSITION) {
          native::kSetFoveatedCenterX.Commit(66.f);
          expected.center_x = 66u;
        } else if (custom) {
          native::kSetFoveatedCenterY.Commit(31.f);
          native::kSetFoveatedTransitionWidth.Commit(7.f);
          native::kSetFoveatedOuterDensity.Commit(155.f);
          native::kSetFoveatedCenterSize.Commit(120.f);
          expected = {.center_x = 66u, .center_y = 31u, .center_size = 120u, .transition = 7u, .outer_density = 155u};
        } else {
          native::ResetSettings({native::kFoveatedLayoutSettings});
        }
        Check(native::ReadFoveatedLayout() == expected && native::nr_foveated_enabled.load()
                  && native::configuration_generation.load() == old_configuration + (custom ? 4u : 1u),
              "position-only and complete-layout changes advance the render configuration once per committed action");
      }
      const uint32_t w = (phase == Phase::CUSTOM_LAYOUT ? 55u : spatial ? compact.width : GLOBAL_W);
      const uint32_t h = (phase == Phase::CUSTOM_LAYOUT ? 38u : spatial ? compact.height : GLOBAL_H);
      bool observed = false, reset = false, accumulated = false;
      uint32_t steady = 0;
      for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 18 && steady < 2; ++attempt) {
        evaluations.clear();
        const auto completed_before = addon::gpu_timers::completed_stats[1].sequence;
        // This fixture stands in for the SDK's per-frame SR evaluate, while
        // ProcessInline still owns all real NR decisions and recording.
        if (auto feature = native::features.find(source_handle); feature != native::features.end()) {
          ++feature->second.sr_sequence;
        }
        if (fp16) {
          fill(output.Get(), OUTPUT_READY, (compare_dark ? RELATIVE_DARK_PIXEL : LINEAR_PIXEL));
        } else {
          fill(output.Get(), OUTPUT_READY, pq ? PQ_PIXEL : PIXEL);
        }
        const auto previous_v6_axes = bound_spatial_v6_axes;
        {
          const addon::EvaluateChainScope outer;
          // The GPU upload above is this fixture's successful SR substitute.
          // Carry the same success flag as the native SR intercept, so
          // ProcessInline attaches its existing delivery to this recording.
          constexpr bool sr_succeeded = true;
          native::ProcessInline(gpu.list.Get(), source_handle, &parameters,
              nullptr, nullptr, nullptr, false
#if defined(NR_NEXUS_DEV_CONTROL)
              , false
#endif
              , nullptr, sr_succeeded);
        }
        const auto final = Capture(gpu, output.Get(), OUTPUT_READY);
        const auto staged_look = native::pending_look_deliveries.size();
        // Only the production D3D12 hooks can issue a native-forward receipt.
        // Poll it after the real queue fence, while this recording still owns it.
        gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK, native::PollBorrowedLookDeliveries,
                   native::PruneCompletedSubmissionUses);
        native::DrainRetiredResources(true);
        // Match the host tick: GC preserves the closed native submission
        // before the timer consumes it; display averaging is asynchronous.
        addon::gpu_timers::Poll(true, false);
        if (evaluations.empty()) continue;
        Check(evaluations.size() == 1, "foveated stage sends one model call per source");
        const auto& eval = evaluations.front();
        Check(eval.input.width == w && eval.input.height == h && eval.output.width == w && eval.output.height == h,
              "real host creates/evaluates the compact or ordinary model dimensions");
        const auto& applied = native::stage_telemetry[1];
        Check(applied.requested_work_width == GLOBAL_W && applied.requested_work_height == GLOBAL_H
            && applied.work_width == w && applied.work_height == h,
              "selected global cap and applied physical dimensions remain distinct");
        const auto& measured = addon::gpu_timers::completed_stats[1];
        const auto& first_pass = measured.passes[0];
        using addon::gpu_timers::SpatialLayout;
        const auto expected_layout = (spatial ? SpatialLayout::CENTER
            : refusing_create ? SpatialLayout::RETRY
            : refusing_feed || absolute_auto ? SpatialLayout::PATH : SpatialLayout::NOT_REQUESTED);
        std::cout << "foveated completed receipt state=" << static_cast<unsigned>(measured.state)
                  << " seq=" << completed_before << ':' << measured.sequence
                  << " fallback=" << static_cast<unsigned>(first_pass.spatial.layout)
                  << " display_state=" << static_cast<unsigned>(addon::gpu_timers::stage_stats[1].state) << '\n';
        Check(measured.valid && measured.sequence > completed_before && measured.total_us >= first_pass.total_us
            && first_pass.state == addon::gpu_timers::SampleState::VALID && first_pass.width == w && first_pass.height == h
            && first_pass.spatial.layout == expected_layout
            && first_pass.spatial.global_width == (requested_spatial ? GLOBAL_W : 0u)
            && first_pass.spatial.global_height == (requested_spatial ? GLOBAL_H : 0u),
              "same completed NR GPU receipt carries the fixed cap, actual work grid and regular recovery reason");
        std::cout << "foveated GPU receipt layout=" << static_cast<unsigned>(expected_layout)
                  << " cap=" << first_pass.spatial.global_width << 'x' << first_pass.spatial.global_height
                  << " actual=" << w << 'x' << h << " total-us=" << measured.total_us << '\n';
        auto& feature = native::features.at(source_handle);
        auto& slot = feature.slots[0];
        auto& history = slot.look_history;
        const auto published_before = history.state.timeline.published;
        const bool pending_before = static_cast<bool>(history.state.pending);
        history.state.Poll();
        const auto published_after = history.state.timeline.published;
        std::cout << "foveated look history phase=" << static_cast<uint32_t>(phase) << " spatial=" << spatial
                  << " source=" << feature.sr_sequence
                  << " current=" << feature.look_source.pair.current.source.sequence
                  << " order_owner=" << static_cast<bool>(feature.look_order)
                  << " queue_hook=" << native::queue_tracking_active.load()
                  << " delivery=" << staged_look << ':' << native::pending_look_deliveries.size()
                  << " reset=" << eval.reset << " dims=" << history.width << 'x' << history.height
                  << " pending=" << pending_before << " published="
                  << published_before << ':' << published_after
                  << " shaped=" << native::look_shaped_passes.load()
                  << " writes=" << native::look_stability_passes.load()
                  << " missing=" << native::look_motion_missing_passes.load() << '\n';
        accumulated |= history.width == w && history.height == h && published_after != 0;
        if (spatial) {
          Check(eval.actual_motion != nullptr && eval.actual_depth != nullptr
              && eval.actual_motion != motion.Get() && eval.actual_depth != depth.Get()
              && eval.actual_motion->GetDesc().Width == w && eval.actual_motion->GetDesc().Height == h
              && eval.actual_depth->GetDesc().Width == w && eval.actual_depth->GetDesc().Height == h
              && eval.actual_scale == 1.f && slot.spatial_model,
              "NGX receives matching physical depth/motion, no double-scaled motion");

        } else {
          Check(eval.actual_motion == motion.Get() && eval.actual_depth == depth.Get()
              && eval.actual_scale == 2.f && !slot.spatial_model, "ordinary route retains original guides and scale");
        }
        const auto pixels = final.Pixels();
        if (hdr) {
          const auto axes_binds = bound_spatial_v6_axes - previous_v6_axes;
          Check(slot.nr_hdr_mode == (pq ? 2u : 1u) && final.format == COLOR && final.pixel_bytes == (fp16 ? 8u : 4u)
                    && axes_binds == (spatial ? (force_pedestal || absolute_v6 ? 3u : 2u) : 0u),
                "the real HDR encoding selects its pack, resolve and appropriate unshaped reduction");
        }
        if (absolute_auto_codec) {
          if (absolute_auto_base && absolute_auto_reference.empty()) {
            absolute_auto_reference = pixels;
          }
          Check(pixels == absolute_auto_reference,
                "absolute HDR Auto request uses the exact normal output of that same existing codec");
          for (size_t p = 0; p < pixels.size(); p += final.pixel_bytes) {
            if (fp16) {
              uint16_t alpha;
              std::memcpy(&alpha, pixels.data() + p + 3u * sizeof(uint16_t), sizeof(alpha));
              Check(alpha == LINEAR_PIXEL[3], "ordinary FP16 preserves source alpha");
            } else {
              uint32_t pixel;
              std::memcpy(&pixel, pixels.data() + p, sizeof(pixel));
              Check((pixel >> 30u) == (PQ_PIXEL >> 30u), "ordinary PQ preserves source alpha");
            }
          }
        } else if (fp16) {
          for (size_t p = 0; p < pixels.size(); p += sizeof(LINEAR_PIXEL)) {
            std::array<uint16_t, 4> observed;
            std::memcpy(observed.data(), pixels.data() + p, sizeof(observed));
            if (compare_dark) {
              Check(observed[3] == RELATIVE_DARK_PIXEL[3], "pedestal comparison preserves native alpha");
              for (size_t channel = 0; channel < 3; ++channel) {
                Check(observed[channel] > 0u && observed[channel] < 0x7C00u,
                      "pedestal comparison preserves positive finite dark light");
                if (eval.reset != 0) continue;
                if (protected_dark) {
                  using DirectX::PackedVector::XMConvertHalfToFloat;
                  const float ratio = XMConvertHalfToFloat(observed[channel]) / XMConvertHalfToFloat(RELATIVE_DARK_PIXEL[channel]);
                  Check(ratio >= .749f && ratio <= 1.335f, "relative HDR protection bounds lift and pedestal together");
                  highest_protected_dark = std::max(highest_protected_dark, observed[channel]);
                } else if (force_pedestal) {
                  highest_restored_dark = std::max(highest_restored_dark, observed[channel]);
                } else {
                  lowest_unrestored_dark = std::min(lowest_unrestored_dark, observed[channel]);
                }
              }
            } else {
              for (size_t channel = 0; channel < observed.size(); ++channel) {
                const int tolerance = (channel == 3 ? 0 : 4);
                Check(std::abs(static_cast<int>(observed[channel]) - static_cast<int>(LINEAR_PIXEL[channel])) <= tolerance,
                      "FP16 identity reaches the final surface, including negative light, highlights and exact alpha");
              }
            }
          }
        } else if (pq) {
          for (size_t p = 0; p < pixels.size(); p += 4) {
            uint32_t observed;
            std::memcpy(&observed, pixels.data() + p, sizeof(observed));
            Check((observed >> 30u) == (PQ_PIXEL >> 30u), "the HDR10 final copy preserves original alpha");
            for (uint32_t channel = 0; channel < 3; ++channel) {
              const int expected = static_cast<int>((PQ_PIXEL >> (channel * 10u)) & 1023u);
              const int received = static_cast<int>((observed >> (channel * 10u)) & 1023u);
              Check(std::abs(received - expected) <= 2, "HDR10 neutral inputs keep their PQ codes within two steps");
            }
          }
        } else {
          for (size_t p = 0; p < pixels.size(); p += 4) {
            for (uint32_t channel = 0; channel < 4; ++channel) {
              const int expected = static_cast<int>((PIXEL >> (channel * 8)) & 255u);
              const int tolerance = (channel == 3 ? 0 : 2);
              Check(std::abs(static_cast<int>(pixels[p + channel]) - expected) <= tolerance,
                    "identity stand-in delivers complete original scene and exact alpha");
            }
          }
        }
        if (!observed) {
          reset = eval.reset == 1;
          observed = true;
        }
        if (eval.reset == 0) ++steady;
      }
      Check(observed && (refusing_feed || absolute_auto_codec || compare_dark || reset) && steady == 2,
            "each layout reaches a stable matching model after its reset when required");
      published_history[static_cast<uint32_t>(phase)] = accumulated;
    }
    const auto published = [&](Phase phase) { return published_history[static_cast<uint32_t>(phase)]; };
    Check(published(Phase::UNIFORM), "ordinary layout publishes matching default optical-flow history");
    Check(published(Phase::SPATIAL), "the default temporal stage uses the compact guide and publishes compact history");
    if (!hdr) {
      Check(published(Phase::SAME_GRID_POSITION) && published(Phase::CUSTOM_LAYOUT) && published(Phase::STOCK_AREA),
            "a different position resets and publishes fresh temporal history even at an unchanged work grid");
    }
    if (absolute_v6) {
      Check(published(Phase::ABS_AUTO_BASE) && published(Phase::ABS_AUTO) && published(Phase::FEED_V2),
            "Auto for absolute HDR or Feed v2 keeps the ordinary geometry and its own history");
    } else {
      Check(published(Phase::RESTORE), "the restored ordinary layout publishes matching default optical-flow history");
    }
    if (relative_v6) {
      Check(published(Phase::FEED_V2), "the Feed v2 case keeps valid ordinary history");
      std::cout << "foveated relative V6 shadow; source-half=" << RELATIVE_DARK_PIXEL[0]
                << " uncorrected-min=" << lowest_unrestored_dark << " corrected-max=" << highest_restored_dark
                << " protected-max=" << highest_protected_dark << '\n';
      Check(published(Phase::LIFT) && published(Phase::PEDESTAL)
                && lowest_unrestored_dark > RELATIVE_DARK_PIXEL[0] + 64u && highest_restored_dark != 0u
                && highest_restored_dark + 64u < lowest_unrestored_dark,
            "real unshaped reduction darkens the same lifted final output without dropping compact history");
      Check(published(Phase::PROTECTED_LIFT) && published(Phase::PROTECTED_PEDESTAL)
                && highest_protected_dark > 0u && highest_protected_dark < lowest_unrestored_dark,
            "relative HDR protection suppresses the same lift with and without the optional pedestal");
    }
    const auto& fallback_owner = native::features.at(source_handle);
    if (!absolute_v6) {
      Check(published(Phase::CREATE_REFUSAL) && observed_spatial_create_refusals == 1
          && native::nr_foveated_enabled.load()
          && native::SpatialRetryMatches(fallback_owner, compact.width, compact.height)
          && !native::SpatialRetryMatches(fallback_owner, compact.width + 1u, compact.height)
          && !fallback_owner.slots[0].failed && !fallback_owner.slots[0].memory_failure,
          "compact Create refusal retries only its geometry; ordinary history and user's request survive");
    }
    refused_spatial_create_width = refused_spatial_create_height = 0u;
    if (!hdr) {
      const auto* adaptive_source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x1FE52});
      native::RegisterCreatedFeatureLocked(adaptive_source, native::kFeatureDlss, &parameters);
      native::nr_adaptive_enabled.store(true);
      native::nr_adaptive_selected_levels.store(2);
      native::nr_foveated_enabled.store(true);
      std::shared_ptr<addon::adaptive_resolution::Session> adaptive;
      using addon::gpu_timers::SpatialLayout;
      std::array<std::array<uint32_t, 2>, 3> measured_physical{};
      std::array<std::array<uint32_t, 2>, 3> selected_global{};
      for (uint32_t phase = 0; phase < 3; ++phase) {
        const uint32_t requested_slot = phase == 1 ? 1u : 0u;
        if (phase != 0) {
          adaptive->Request(requested_slot, native::SteadyNowNs());
        }
        uint32_t steady_deliveries = 0;
        for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 32 && steady_deliveries < 2; ++attempt) {
          evaluations.clear();
          auto& source_feature = native::features.at(adaptive_source);
          ++source_feature.sr_sequence;
          ++native::present_generation;
          const auto completed_before = addon::gpu_timers::completed_stats[1].sequence;
          fill(output.Get(), OUTPUT_READY, PIXEL);
          bool recorded = false;
          {
            const addon::EvaluateChainScope outer;
            recorded = native::ProcessInline(gpu.list.Get(), adaptive_source, &parameters,
                nullptr, nullptr, nullptr, false
#if defined(NR_NEXUS_DEV_CONTROL)
                , false
#endif
                , nullptr, true);
          }
          gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK, native::PollBorrowedLookDeliveries,
                     native::PruneCompletedSubmissionUses);
          native::ResolveAdaptiveBorrowedDeliveries();
          native::DrainRetiredResources(true);
          addon::gpu_timers::Poll(true, false);
          adaptive = source_feature.adaptive_session;
          if (adaptive == nullptr || !recorded || adaptive->failed || !adaptive->TargetReady()
              || adaptive->status.requested != adaptive->ladder.sizes[requested_slot]
              || adaptive->applied_generation != adaptive->status.generation) {
            continue;
          }
          const auto& done = addon::gpu_timers::completed_stats[1];
          if (!done.valid || done.sequence == completed_before) {
            continue;
          }
          const auto applied = adaptive->status.applied[0];
          const auto& receipt = done.passes[0];
          const auto compact_size = native::FoveatedWorkSize(applied, addon::foveated_nr::MakeCenterAxes());
          Check(adaptive->ladder.count == 2 && adaptive->status.applied == adaptive->ladder.sizes[requested_slot]
              && receipt.state == addon::gpu_timers::SampleState::VALID
              && receipt.spatial.layout == SpatialLayout::CENTER
              && receipt.spatial.global_width == applied.width && receipt.spatial.global_height == applied.height
              && receipt.width == compact_size.width && receipt.height == compact_size.height,
              "adaptive keeps the selected uniform tier while the real completed NR work uses the matching compact dimensions");
          Check(std::ranges::any_of(evaluations, [&](const auto& eval) {
            return eval.input.width == compact_size.width && eval.input.height == compact_size.height
                && eval.output.width == compact_size.width && eval.output.height == compact_size.height;
          }), "adaptive spatial completion has a matching recorded model invocation");
          selected_global[phase] = {applied.width, applied.height};
          measured_physical[phase] = {receipt.width, receipt.height};
          ++steady_deliveries;
        }
        if (adaptive != nullptr) {
          std::cout << "foveated adaptive phase=" << phase << " slot=" << requested_slot
                    << " global=" << selected_global[phase][0] << 'x' << selected_global[phase][1]
                    << " actual=" << measured_physical[phase][0] << 'x' << measured_physical[phase][1]
                    << " ready=" << adaptive->TargetReady() << " failed=" << adaptive->failed
                    << " generations=" << adaptive->applied_generation << ':' << adaptive->status.generation
                    << " deliveries=" << steady_deliveries << '\n';
        }
        Check(steady_deliveries == 2, "two actual compact completions attest each selected adaptive tier");
      }
      Check(selected_global[0] == selected_global[2] && measured_physical[0] == measured_physical[2]
          && selected_global[1][0] < selected_global[0][0] && selected_global[1][1] < selected_global[0][1]
          && measured_physical[1][0] < measured_physical[0][0] && measured_physical[1][1] < measured_physical[0][1],
          "active lower tier applies additional Foveated savings and returns to the original compact upper tier");
      native::nr_adaptive_enabled.store(false);
      native::nr_adaptive_selected_levels.store(0);
    }
    if (!hdr) {
      const auto* pair_source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x1FE53});
      native::RegisterCreatedFeatureLocked(pair_source, native::kFeatureDlss, &parameters);
      native::stack_passes.store(2);
      native::pass_stage[0].store(0);
      native::pass_preset[0].store(1);
      native::pass_look_result[0].follow.store(true);
      native::pass_resolution_mode[0].store(0);
      const ConstantsObserver observe_guides(gpu);
      inspect_spatial_pair = true;
      constexpr auto GLOBAL = addon::adaptive_resolution::Size{GLOBAL_W, GLOBAL_H};
      constexpr auto SMALL = addon::adaptive_resolution::Size{WIDTH / 2, HEIGHT / 2};
      enum class PairPhase { ORDINARY, COMPACT, REFUSE_TAIL, FALLBACK, INDEPENDENT };
      using addon::gpu_timers::SpatialLayout;
      for (auto phase : {PairPhase::ORDINARY, PairPhase::COMPACT, PairPhase::REFUSE_TAIL,
                        PairPhase::FALLBACK, PairPhase::INDEPENDENT}) {
        const bool split = phase == PairPhase::INDEPENDENT;
        const bool spatial = phase == PairPhase::COMPACT || phase == PairPhase::REFUSE_TAIL;
        const bool should_refuse = phase == PairPhase::REFUSE_TAIL;
        native::nr_foveated_enabled.store(phase != PairPhase::ORDINARY);
        native::pass_resolution_mode[0].store(split ? 2u : 0u);
        native::pass_resolution_scale[0].store(split ? .5f : 1.f);
        refuse_spatial_pair_tail = should_refuse;
        const auto layout = (spatial ? SpatialLayout::CENTER : split ? SpatialLayout::PATH
            : phase == PairPhase::FALLBACK ? SpatialLayout::RETRY : SpatialLayout::NOT_REQUESTED);
        const std::array expected{(spatial ? compact : GLOBAL), (spatial ? compact : split ? SMALL : GLOBAL)};
        std::array<const NVSDK_NGX_Handle*, 2> previous_handles{};
        std::array<uint64_t, 2> previous_writes{};
        uint32_t completed = 0;
        for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 20; ++attempt) {
          evaluations.clear();
          auto& feature = native::features.at(pair_source);
          ++feature.sr_sequence;
          ++native::present_generation;
          const auto old_timer = addon::gpu_timers::completed_stats[1].sequence;
          const auto old_guides = recorded_pair_guides;
          const auto old_refusals = observed_spatial_pair_tail_refusals;
          fill(output.Get(), OUTPUT_READY, PIXEL);
          {
            const addon::EvaluateChainScope outer;
            native::ProcessInline(gpu.list.Get(), pair_source, &parameters,
                nullptr, nullptr, nullptr, false
#if defined(NR_NEXUS_DEV_CONTROL)
                , false
#endif
                , nullptr, true);
          }
          const auto delivered = Capture(gpu, output.Get(), OUTPUT_READY);
          gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK, native::PollBorrowedLookDeliveries,
                     native::PruneCompletedSubmissionUses);
          native::DrainRetiredResources(true);
          addon::gpu_timers::Poll(true, false);
          const auto& done = addon::gpu_timers::completed_stats[1];
          if (should_refuse) {
            const auto pixels = delivered.Pixels();
            Check(evaluations.size() == 2 && recorded_pair_guides - old_guides == 1
                      && observed_spatial_pair_tail_refusals == old_refusals + 1
                      && native::SpatialRetryMatches(feature, compact.width, compact.height)
                      && !feature.slots[1].failed && !feature.slots[1].memory_failure,
                  "a real recorded second compact invocation is rejected with a geometry-specific retry");
            for (size_t i = 0; i < pixels.size(); i += sizeof(PIXEL)) {
              Check(std::memcmp(pixels.data() + i, &PIXEL, sizeof(PIXEL)) == 0,
                    "a failed tail keeps the complete original source instead of publishing the partial compact edit");
            }
            ++completed;
            break;
          }
          if (evaluations.size() != 2 || !done.valid || done.sequence == old_timer
              || done.passes[0].spatial.layout != layout
              || evaluations[0].input.width != expected[0].width
              || evaluations[1].input.width != expected[1].width) {
            continue;
          }
          Check(evaluations[0].handle != evaluations[1].handle
                    && recorded_pair_guides - old_guides == (spatial ? 1u : 0u),
                "same-grid spatial group packs guides once and uses distinct model features");
          Check(evaluations[0].actual_motion == evaluations[1].actual_motion
                    && evaluations[0].actual_depth == evaluations[1].actual_depth,
                "both compact passes bind the same immutable guides");
          for (uint32_t pass = 0; pass < 2; ++pass) {
            const auto& evaluated = evaluations[pass];
            const auto& measured = done.passes[pass];
            auto& slot = feature.slots[pass];
            auto& history = slot.look_history;
            history.state.Poll();
            const auto completed_history = history.state.timeline.published;
            Check(evaluated.input.height == expected[pass].height
                      && evaluated.output.width == expected[pass].width && evaluated.output.height == expected[pass].height
                      && measured.state == addon::gpu_timers::SampleState::VALID
                      && measured.width == expected[pass].width && measured.height == expected[pass].height
                      && (!spatial || (measured.spatial.layout == SpatialLayout::CENTER
                                      && measured.spatial.global_width == GLOBAL.width
                                      && measured.spatial.global_height == GLOBAL.height)),
                  "each pass has its own actual completion with the physical size and marked global cap");
            Check(evaluated.actual_motion != nullptr && evaluated.actual_depth != nullptr
                      && (evaluated.actual_motion != motion.Get()) == spatial
                      && (evaluated.actual_depth != depth.Get()) == spatial
                      && evaluated.actual_scale == (spatial ? 1.f : 2.f)
                      && slot.spatial_model == spatial,
                  "both passes consume their qualifying native or compact guide contract");
            Check(history.width == expected[pass].width && history.height == expected[pass].height
                      && completed_history > previous_writes[pass],
                  "both model features publish separate usable temporal histories");
            if (completed != 0u) {
              Check(evaluated.handle == previous_handles[pass] && evaluated.reset == 0,
                    "settled pair retains both model features and histories");
            }
            previous_handles[pass] = evaluated.handle;
            previous_writes[pass] = completed_history;
          }
          const auto prior = evaluations[0].input.Pixels();
          const auto next = evaluations[1].input.Pixels();
          std::vector<float> first_input(expected[0].width * 4), second_input(expected[1].width * 4);
          Check(addon::screenshot::internal::DecodeDiagnosticRow(prior.data(), expected[0].width,
                    evaluations[0].input.format, first_input.data())
                && addon::screenshot::internal::DecodeDiagnosticRow(next.data(), expected[1].width,
                    evaluations[1].input.format, second_input.data()), "read both actual model input taps");
          if (spatial) {
            Check(second_input[0] > first_input[0] + .12f,
                  "Pass 2 really consumes the spatial edit written by Pass 1, not the original input");
          }
          const auto pixels = delivered.Pixels();
          for (size_t i = 0; i < pixels.size(); i += sizeof(PIXEL)) {
            Check(pixels[i + 3u] == (PIXEL >> 24u) && (!spatial || pixels[i] > (PIXEL & 255u) + 24u),
                  "the final full-size group color contains the first pass edit with original alpha");
          }
          if (++completed == 2u) break;
        }
        std::cout << "foveated pair phase=" << static_cast<uint32_t>(phase)
                  << " layout=" << static_cast<uint32_t>(layout) << " completions=" << completed
                  << " histories=" << previous_writes[0] << ',' << previous_writes[1] << '\n';
        Check(completed == (should_refuse ? 1u : 2u), "selected pair path reaches its directed completion");
      }
      inspect_spatial_pair = false;
      refuse_spatial_pair_tail = false;
      native::pass_resolution_mode[0].store(0);
      native::stack_passes.store(1);
    }
    inspect_spatial_guides = false;
    capture_model_output = false;
    evaluations.clear();
    native::nr_foveated_enabled.store(false);
    if (info != nullptr) {
      for (uint64_t index = 0; index < info->GetNumStoredMessages(); ++index) {
        size_t bytes = 0;
        info->GetMessage(index, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(index, message, &bytes)), "foveated stage debug message");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                  && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
      }
    }
    std::cout << "foveated-stage-resolution NGX boundary: global=" << GLOBAL_W << 'x' << GLOBAL_H
              << " spatial=" << compact.width << 'x' << compact.height << '\n';
    if (relative_v6) {
      std::cout << "PASS foveated-stage-hdr-relative WARP+MOCK FP16-V6 compact-guides=yes alpha-exact=yes feed2=uniform forced-pedestal=delivered\n";
    } else if (absolute_v6) {
      std::cout << "PASS foveated-stage-hdr-absolute WARP+MOCK encoding=" << (pq ? "PQ10" : "scRGB")
                << " compact-guides=yes alpha-exact=yes auto=uniform feed2=uniform\n";
    } else {
      std::cout << "PASS foveated-stage-resolution WARP+MOCK cap=64x43 compact-guides=yes restore=64x43 default-accumulation=on rejection-fallback=uniform\n";
    }
    return 0;
  } catch (const std::exception& error) {
    inspect_spatial_guides = false;
    capture_model_output = false;
    substitute_hdr_shadow_lift = false;
    std::cerr << "FAIL foveated-stage-resolution: " << error.what() << '\n';
    return 1;
  }
}

int Run(bool resolution_only = false, bool hardware = false, bool mixed_pair_only = false) {
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu(hardware);
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    gpu.device.As(&info);
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::dedupe_mode.store(addon::kDedupePerEvaluate);
    native::nr_follow_input_res.store(false);
    native::nr_resolution_scale.store(1.f);
    native::codec_mode.store(0);
    native::look_mode.store(false);
    native::look_accumulation_mode.store(0);
    native::chained_temporal_history.store(true);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    for (uint32_t pass = 0; pass < 3; ++pass) {
      native::pass_transfer_strength[pass].store(1.f);
      native::pass_color_strength[pass].store(1.f);
      native::pass_look_result[pass].follow.store(true);
    }
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = Create;
    native::direct_api.evaluate = Evaluate;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::direct_runtime_requirements.dual_models = true;
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = addon::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = addon::bridge::DestroyOwnedParameters;
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "stage queue completion hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "stage command-list state hooks");
    gpu.Submit();

    const auto texture = [&](uint32_t size, DXGI_FORMAT format, bool output) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = size, .Height = size, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
          .SampleDesc = {1, 0}, .Flags = (output ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE)};
      ComPtr<ID3D12Resource> result;
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&result))), "stage fixture texture");
      return result;
    };
    auto color = texture(8, DXGI_FORMAT_R8G8B8A8_UNORM, false);
    auto depth = texture(8, DXGI_FORMAT_R32_FLOAT, false);
    auto motion = texture(8, DXGI_FORMAT_R16G16_FLOAT, false);
    gpu.Write(depth.Get(), 0);
    gpu.Write(motion.Get(), 0);
    for (auto* resource : {color.Get(), depth.Get(), motion.Get()}) {
      gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    }
    gpu.Submit();
    uint32_t cases = 0;
    // Dedicated boundary cases keep the SDR matrix's byte oracle unchanged.
    // First is DLAA with Color == Output; second is managed-exposure HDR.
    ConstantsObserver constants_observer(gpu);
    if (resolution_only) {
      capture_model_output = true;
      native::gpu_timers_enabled.store(true);
      {
        // Three independent sources, each with a Render session and inherited Upscaled session.
        std::array<std::array<native::FeatureState, 2>, 3> sources;
        native::pass_resolution_mode[0].store(0);
        for (auto& sessions : sources) {
          for (uint32_t stage = 0; stage < 2; ++stage) {
            auto& session = sessions[stage];
            session.input_width = session.input_height = 8;
            session.output_width = session.output_height = (stage == 0 ? 8u : 16u);
            uint32_t width = 8, height = 8;
            Check(!native::CommitNrResolution(session, width, height, stage), "initialize per-session commit epoch");
          }
        }
        ++native::nr_resolution_commit_epochs[0];
        for (auto& sessions : sources) {
          for (uint32_t stage = 0; stage < 2; ++stage) {
            uint32_t width = 5, height = 5;
            Check(native::CommitNrResolution(sessions[stage], width, height, stage) && width == 5 && height == 5,
                "one global discrete epoch immediately reaches every source and both inherited stage sessions");
            sessions[stage].input_width = sessions[stage].input_height = 5;
          }
        }
        for (auto& sessions : sources) {
          for (uint32_t stage = 0; stage < 2; ++stage) {
            uint32_t width = 4, height = 4;
            Check(!native::CommitNrResolution(sessions[stage], width, height, stage) && width == 5 && height == 5,
                "consumed epoch is local to each session and subsequent slider edits debounce");
          }
        }
        std::cout << "PASS stage-resolution global-commit sources=3 stages=2 (production contract CPU checks)\n";
        native::nr_resolution_scale.store(1.f);
        native::pass_resolution_mode[0].store(1);
        uint32_t width = 0, height = 0;
        native::ComputeNrWorkingResolution(16, 16, 8, 8, width, height, 1);
        Check(width == 8 && height == 8, "independent follow mode uses guide dimensions");
        native::ComputeNrWorkingResolution(8, 8, 16, 16, width, height, 1);
        Check(width == 8 && height == 8, "independent follow mode caps guides at stage dimensions");
        native::pass_resolution_mode[0].store(2);
        native::pass_resolution_scale[0].store(.67f);
        const auto shared_plan = addon::stage_plan::Build({.pass_count = 2});
        Check(!native::ComputeNrGroupWorkingResolution(
                  shared_plan,
                  {.stage = addon::stage_plan::Stage::UPSCALED, .begin = 0, .count = 2},
                  16, 16, 8, 8, &width, &height)
                  && native::stage_telemetry[1].resolution_blocked,
              "different actual sizes in one stage explicitly decline with blocked telemetry");
        native::pass_resolution_mode[0].store(0);
        Check(native::ComputeNrGroupWorkingResolution(
                  shared_plan,
                  {.stage = addon::stage_plan::Stage::UPSCALED, .begin = 0, .count = 2},
                  16, 16, 8, 8, &width, &height)
                  && !native::stage_telemetry[1].resolution_blocked,
              "restoring inheritance clears the unsupported-size status");
      }
      uint32_t completed = 0;
      for (const bool hdr : {false, true}) {
        for (const uint32_t scenario : {0u, 1u, 2u}) {
          const bool mixed = scenario != 2;
          const uint32_t output_size = 16;
          const auto format = (hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM);
          auto source = texture(8, format, false);
          auto output = texture(output_size, format, true);
          gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          const auto write_source = [&](uint8_t sdr, uint16_t half) {
            const auto desc = source->GetDesc();
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
            uint64_t bytes = 0;
            gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
            auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
            uint8_t* mapped = nullptr;
            Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "resolution upload map");
            std::memset(mapped, 0, static_cast<size_t>(bytes));
            for (uint32_t y = 0; y < 8; ++y) {
              auto* row = mapped + footprint.Offset + y * footprint.Footprint.RowPitch;
              if (hdr) {
                for (uint32_t x = 0; x < 32; ++x) std::memcpy(row + x * 2, &half, 2);
              } else {
                std::memset(row, sdr, 32);
              }
            }
            upload->Unmap(0, nullptr);
            gpu.Transition(source.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
            const D3D12_TEXTURE_COPY_LOCATION from{.pResource = upload.Get(),
                .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
            const D3D12_TEXTURE_COPY_LOCATION to{.pResource = source.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
            gpu.uploads.push_back(upload);
          };
          native::hook_point.store(mixed ? native::kHookRender : native::kHookUpscaled);
          native::stack_passes.store(2);
          native::preset.store(scenario == 1 ? 2u : 1u);
          native::pass_preset[0].store(scenario == 1 ? 1u : 2u);
          native::pass_stage[0].store(mixed ? 2u : 0u);
          native::pass_follow[0].store(true);
          native::codec_mode.store(hdr ? 1u : 0u);
          native::feed_mode.store(0);
          native::nr_resolution_scale.store(scenario == 0 ? 1.f : .67f);
          for (uint32_t pass = 0; pass < 3; ++pass) {
            native::pass_resolution_mode[pass].store(0);
            native::pass_resolution_scale[pass].store(1.f);
          }
          if (mixed) {
            native::pass_resolution_mode[0].store(2);
            native::pass_resolution_scale[0].store(scenario == 0 ? .67f : 1.f);
          }
          addon::bridge::OwnedParameters parameters;
          parameters.Set(NVSDK_NGX_Parameter_Color, source.Get());
          parameters.Set(NVSDK_NGX_Parameter_Output, output.Get());
          parameters.Set(NVSDK_NGX_Parameter_Depth, depth.Get());
          parameters.Set(NVSDK_NGX_Parameter_MotionVectors, motion.Get());
          parameters.Set(NVSDK_NGX_Parameter_Width, 8u);
          parameters.Set(NVSDK_NGX_Parameter_Height, 8u);
          parameters.Set(NVSDK_NGX_Parameter_OutWidth, output_size);
          parameters.Set(NVSDK_NGX_Parameter_OutHeight, output_size);
          parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 8u);
          parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 8u);
          parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
              static_cast<uint32_t>(NVSDK_NGX_DLSS_Feature_Flags_MVLowRes
                  | (hdr ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR : 0)));
          parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, 1.f);
          parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 1.f);
          parameters.Set(NVSDK_NGX_Parameter_Reset, 0u);
          const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x5E000} + completed++);
          native::RegisterCreatedFeatureLocked(handle, native::kFeatureDlss, &parameters);
          std::array<const NVSDK_NGX_Handle*, 2> resident{};
          // Change only the Upscaled contract, then restore it, without a global invalidation.
          for (uint32_t phase = 0; phase < (mixed ? 3u : 1u); ++phase) {
            if (mixed) {
              native::pass_resolution_scale[0].store(phase == 1 ? .5f : (scenario == 0 ? .67f : 1.f));
            }
            const uint32_t render_size = (scenario == 0 ? 8u : 5u);
            const uint32_t post_size = (mixed ? (phase == 1 ? 8u : (scenario == 0 ? 11u : 16u)) : 11u);
            const auto timer_start = addon::gpu_timers::measured_total_us;
            const auto samples_start = addon::gpu_timers::published_segments;
            uint32_t steady = 0;
            bool contract_observed = false;
            bool reset_observed = false;
            uint64_t live_bytes = 0;
            const auto initial_workset = native::worksets.find({handle, output.Get(), false});
            uint32_t previous_workset = (initial_workset == native::worksets.end() ? 0u : initial_workset->second.id);
            std::vector<uint32_t> replaced_worksets;
            for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 24 && steady < 2; ++attempt) {
              evaluations.clear();
              write_source(96, 0x3800);
              Snapshot before_sr, after_sr;
              bool swapped = false;
              {
                const addon::EvaluateChainScope outer;
                native::PreSrSwap swap;
                if (mixed) native::ProcessInlinePreSR(gpu.list.Get(), handle, &parameters, swap);
                auto* consumed = native::GetD3D12Resource(&parameters, NVSDK_NGX_Parameter_Color);
                swapped = swap.result != nullptr;
                if (swapped) {
                  Check(consumed == swap.result && consumed->GetDesc().Width == 8,
                        "SR consumes full-stage decoded Render result despite reduced NR size");
                  before_sr = Capture(gpu, consumed, native::kPreSrReadable);
                }
                const auto state = (swapped ? native::kPreSrReadable : NATIVE_INPUT_STATE);
                gpu.Transition(consumed, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
                gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
                const D3D12_TEXTURE_COPY_LOCATION from{.pResource = consumed, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                const D3D12_TEXTURE_COPY_LOCATION to{.pResource = output.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                for (uint32_t y = 0; y < output_size; y += 8) {
                  for (uint32_t x = 0; x < output_size; x += 8) gpu.list->CopyTextureRegion(&to, x, y, 0, &from, nullptr);
                }
                gpu.Transition(consumed, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
                gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                after_sr = Capture(gpu, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                native::RestorePreSrColor(&parameters, swap);
                write_source(208, 0x3a00);
                const auto global_scale = native::nr_resolution_scale.load();
                const auto pass_scale = native::pass_resolution_scale[0].load();
                if (mixed && swapped) {
                  native::nr_resolution_scale.store(.33f);
                  native::pass_resolution_scale[0].store(.33f);
                }
                native::ProcessInline(gpu.list.Get(), handle, &parameters);
                native::nr_resolution_scale.store(global_scale);
                native::pass_resolution_scale[0].store(pass_scale);
              }
              const auto final = Capture(gpu, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
              const auto work = native::worksets.find({handle, output.Get(), false});
              if (work != native::worksets.end()) {
                if (previous_workset != 0 && previous_workset != work->second.id) replaced_worksets.push_back(previous_workset);
                previous_workset = work->second.id;
              }
              gpu.Submit();
              addon::gpu_timers::Poll(true, false);
              native::DrainRetiredResources(true);
              if (evaluations.size() != 2 || (mixed && !swapped)) continue;
              if (evaluations[0].input.width != (mixed ? render_size : post_size)
                  || evaluations[1].input.width != post_size) continue;
              const auto sr_pixels = after_sr.Pixels();
              if (mixed) {
                const auto decoded = before_sr.Pixels();
                for (uint32_t y = 0; y < output_size; ++y) {
                  for (uint32_t x = 0; x < output_size; ++x) {
                    Check(std::memcmp(sr_pixels.data() + (y * output_size + x) * after_sr.pixel_bytes,
                              decoded.data() + ((y % 8) * 8 + x % 8) * before_sr.pixel_bytes, after_sr.pixel_bytes) == 0,
                          "GPU SR readback contains the actual preceding full-size decode");
                  }
                }
              }
              const auto final_pixels = final.Pixels();
              std::vector<float> final_row(output_size * 4), sr_row(output_size * 4);
              for (uint32_t y = 0; y < output_size; ++y) {
                Check(addon::screenshot::internal::DecodeDiagnosticRow(final_pixels.data() + y * output_size * final.pixel_bytes,
                          output_size, final.format, final_row.data()), "resolution final pixels decode");
                Check(addon::screenshot::internal::DecodeDiagnosticRow(sr_pixels.data() + y * output_size * after_sr.pixel_bytes,
                          output_size, after_sr.format, sr_row.data()), "resolution SR pixels decode");
                for (uint32_t x = 0; x < output_size; ++x) {
                  for (uint32_t channel = 0; channel < 3; ++channel) {
                    Check(std::isfinite(final_row[x * 4 + channel]) && sr_row[x * 4 + channel] > .01f
                              && std::abs(final_row[x * 4 + channel] - sr_row[x * 4 + channel]) < .02f,
                          "cross-size output follows SR pixels rather than overwritten source Color");
                  }
                }
              }
              for (uint32_t pass = 0; pass < 2; ++pass) {
                const auto& call = evaluations[pass];
                const auto size = (mixed && pass == 0 ? render_size : post_size);
                Check(call.input.height == size && call.output.width == size && call.output.height == size,
                      "actual GPU NR input/output contracts have the requested group size");
                Check(call.input.Pixels() == call.output.Pixels(), "GPU identity NR result matches this pass input");
                if (pass == 1) reset_observed |= call.reset == 1;
                if (phase > 0 && pass == 0) {
                  Check(call.handle == resident[0] && call.reset == 0, "Upscaled-only resize preserves Render Feature/history");
                }
                if (steady > 0) Check(call.handle == resident[pass] && call.reset == 0, "steady contracts preserve both histories");
              }
              if (phase > 0 && !contract_observed) Check(evaluations[1].handle != resident[1], "resized group rebuilds its Feature");
              contract_observed = true;
              resident = {evaluations[0].handle, evaluations[1].handle};
              if (evaluations[0].reset == 0 && evaluations[1].reset == 0) ++steady;
              live_bytes = 0;
              for (const auto& [key, resources] : native::worksets) {
                if (key.handle == handle) live_bytes += resources.allocated_bytes;
              }
            }
            Check(steady == 2, "resolution case reaches two steady frames within bounded debounce/warmup");
            Check(reset_observed, "new or resized Upscaled Feature begins with History Reset");
            Check(native::stage_telemetry[1].requested_work_width == post_size
                      && native::stage_telemetry[1].requested_work_height == post_size
                      && native::stage_telemetry[1].work_width == post_size
                      && native::stage_telemetry[1].work_height == post_size
                      && !native::stage_telemetry[1].resolution_blocked,
                "telemetry reports requested and applied Upscaled work dimensions");
            for (const auto id : replaced_worksets) {
              for (const auto& retired : native::retired_final_resources) {
                Check(retired.resources.id != id, "superseded workset drains after actual GPU completion and recording reset");
              }
            }
            const auto vram = addon::telemetry::QueryVideoMemory(native::direct_device);
            uint64_t retired_bytes = 0;
            for (const auto& retired : native::retired_final_resources) {
              retired_bytes += retired.resources.allocated_bytes;
            }
            std::cout << "PASS stage-resolution hdr=" << hdr << " mixed=" << mixed << " scenario=" << scenario
                      << " phase=" << phase << " render=" << (mixed ? render_size : 0) << " post=" << post_size
                      << " live_workset_bytes=" << live_bytes
                      << " retired_workset_bytes=" << retired_bytes
                      << " dxgi_valid=" << vram.valid
                      << " dxgi_local_usage_bytes=" << vram.local_usage
                      << " dxgi_local_budget_bytes=" << vram.local_budget
                      << " dxgi_nonlocal_usage_bytes=" << vram.nonlocal_usage
                      << " timer_segments=" << addon::gpu_timers::published_segments - samples_start
                      << " timer_total_us=" << addon::gpu_timers::measured_total_us - timer_start
                      << " timer_available=" << (addon::gpu_timers::published_segments != samples_start)
                      << " timer_scope=warmup-and-readback-instrumented-standins"
                      << " dxgi_scope=process-all-gpu-objects-not-worksets-only\n";
          }
          native::ForgetSourceHandleLocked(handle);
          gpu.Submit();
          native::DrainRetiredResources(true);
        }
      }
      {
        // Isolate the two retirement gates using an empty recording and a controlled receipt.
        // No uncompleted synthetic command list is submitted to the real GPU queue.
        const auto* owner = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x5EF00});
        const native::WorksetKey key{owner, color.Get(), false};
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> receipt;
        Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                  IID_PPV_ARGS(&allocator))), "resolution retirement allocator");
        Check(SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                  allocator.Get(), nullptr, IID_PPV_ARGS(&list))), "resolution retirement recording");
        Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                  IID_PPV_ARGS(&receipt))), "resolution retirement controlled receipt");
        auto* old = native::EnsureWorkset(gpu.device.Get(), owner, color.Get(), 8, 8, 8, 8,
            DXGI_FORMAT_R8G8B8A8_UNORM, 0, 1, 0, false);
        Check(old != nullptr, "resolution retirement initial workset");
        const auto old_id = old->id;
        auto* old_scratch = old->proxy;
        auto* old_heap = old->descriptors;
        native::TrackWorksetRecording(list.Get(), *old);
        Check(SUCCEEDED(list->Close()), "resolution retirement close recording");
        ID3D12CommandList* lists[]{list.Get()};
        const auto pending = submission::BeginSubmission(1, lists);
        Check(pending.size() == 1, "resolution retirement reserves exact submission");
        submission::CompleteSubmission(pending, receipt.Get(), 1);
        auto* current = native::EnsureWorkset(gpu.device.Get(), owner, color.Get(), 5, 5, 8, 8,
            DXGI_FORMAT_R8G8B8A8_UNORM, 0, 1, 0, false);
        Check(current != nullptr && current->id != old_id && current->proxy != old_scratch
                  && current->descriptors != old_heap, "working-size change replaces scratch and immutable descriptors");
        const auto retained = [&] {
          for (const auto& retired : native::retired_final_resources) {
            if (retired.resources.id == old_id) {
              Check(retired.tracker_proof, "resolution retirement uses exact tracker proof");
              return true;
            }
          }
          return false;
        };
        native::DrainRetiredResources(true);
        Check(retained(), "resized workset survives pending submission receipt");
        Check(SUCCEEDED(receipt->Signal(1)), "complete controlled resolution receipt");
        native::DrainRetiredResources(true);
        Check(retained(), "completed replayable recording still owns old workset");
        const auto replay = submission::BeginSubmission(1, lists);
        Check(replay.size() == 1, "resolution retirement reserves replay");
        submission::CompleteSubmission(replay, receipt.Get(), 2);
        Check(SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "discard resolution recording");
        submission::OnCommandListReset(list.Get());
        Check(SUCCEEDED(list->Close()), "close discarded resolution recording");
        native::DrainRetiredResources(true);
        Check(retained(), "reset recording cannot retire a pending replay");
        Check(SUCCEEDED(receipt->Signal(2)), "complete controlled resolution replay");
        native::DrainRetiredResources(true);
        Check(!retained() && submission::ResourceReleasable(old_scratch)
                  && submission::ResourceReleasable(old_heap), "old scratch retires only after both gates release");
        submission::OnCommandListDestroyed(list.Get());
        native::RetireWorkset(key);
        native::DrainRetiredResources(true);
        std::cout << "PASS stage-resolution retirement working-size/replay/reset/receipt (controlled tracker proof)\n";
      }
      if (info != nullptr) {
        for (UINT64 index = 0; index < info->GetNumStoredMessages(); ++index) {
          SIZE_T bytes = 0;
          info->GetMessage(index, nullptr, &bytes);
          std::vector<uint8_t> storage(bytes);
          auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
          Check(SUCCEEDED(info->GetMessage(index, message, &bytes)), "resolution debug message");
          Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                    && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
        }
      }
      std::cout << "PASS stage-resolution cases=" << completed << " hardware=" << hardware
                << " NVIDIA-SR/NR=substituted; allocation statistics exclude vendor model memory; no performance claim\n";
      return 0;
    }
    uint32_t boundary_cases = 0;
    uint32_t partial_warmups = 0;
    uint32_t failed_predecessors = 0;
    for (const bool hdr : {false, true}) {
      if (mixed_pair_only && !hdr) continue;
      const uint32_t count = (mixed_pair_only ? 3u : (hdr ? 2u : 4u));
      const uint32_t render_count = (hdr ? 1u : 2u);
      const auto format = (hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM);
      auto source = texture(8, format, true);
      auto output = (hdr ? texture(8, format, true) : source);
      auto exposure = texture(8, DXGI_FORMAT_R32_FLOAT, false);
      gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      if (hdr) gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      // Upload actual FP16 0.5 RGB / 1 alpha, or R32 exposure 0.5;
      // byte-pattern Gpu::Write is used only for the UNORM fixture.
      const auto write_float = [&](ID3D12Resource* resource, bool half) {
        const auto desc = resource->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        uint64_t bytes = 0;
        gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
        auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
        uint8_t* mapped = nullptr;
        Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "boundary float upload map");
        std::memset(mapped, 0, static_cast<size_t>(bytes));
        for (uint32_t y = 0; y < 8; ++y) {
          for (uint32_t x = 0; x < 8; ++x) {
            if (half) {
              constexpr uint16_t rgba[]{0x3800, 0x3800, 0x3800, 0x3c00};
              std::memcpy(mapped + footprint.Offset + y * footprint.Footprint.RowPitch + x * 8, rgba, sizeof(rgba));
            } else {
              constexpr float value = 0.5f;
              std::memcpy(mapped + footprint.Offset + y * footprint.Footprint.RowPitch + x * 4, &value, sizeof(value));
            }
          }
        }
        upload->Unmap(0, nullptr);
        gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
        const D3D12_TEXTURE_COPY_LOCATION from{.pResource = upload.Get(),
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
        const D3D12_TEXTURE_COPY_LOCATION to{.pResource = resource, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
        gpu.uploads.push_back(upload);
      };
      gpu.Transition(exposure.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      write_float(exposure.Get(), false);
      native::hook_point.store(native::kHookRender);
      native::stack_passes.store(count);
      native::preset.store(1);
      native::codec_mode.store(hdr ? 2u : 0u);
      native::feed_mode.store(hdr ? 2u : 0u);
      native::intensity.store(0.5f);
      native::style.store(0);
      native::local_tone_strength.store(0.125f);
      native::look_mode.store(true);
      native::look_strength.store(0.5f);
      native::transfer_strength.store(0.25f);
      native::color_strength.store(0.25f);
      for (uint32_t pass = 1; pass < 4; ++pass) {
        native::pass_stage[pass - 1].store(pass == render_count ? 2u : 0u);
        native::pass_preset[pass - 1].store((pass & 1u) + 1);
        native::pass_follow[pass - 1].store(false);
        native::pass_intensity[pass - 1].store(0.5f + 0.25f * pass);
        native::pass_style[pass - 1].store(pass % 3);
        native::pass_local_tone[pass - 1].store(0.125f * (pass + 1));
        native::pass_look_result[pass - 1].follow.store(false);
        native::pass_look_result[pass - 1].mode.store(true);
        native::pass_look_result[pass - 1].strength.store(0.5f + 0.125f * pass);
        native::pass_look_result[pass - 1].accumulation_mode.store(0);
        native::pass_transfer_strength[pass - 1].store(0.25f * (pass + 1));
        native::pass_color_strength[pass - 1].store(0.25f * (pass + 1));
      }
      if (mixed_pair_only) {
        native::nr_resolution_scale.store(1.f);
        for (uint32_t pass = 0; pass < 3; ++pass) native::pass_resolution_mode[pass].store(0);
        native::pass_resolution_mode[1].store(2);
        native::pass_resolution_scale[1].store(.67f);
        capture_model_output = true;
      }
      addon::bridge::OwnedParameters parameters;
      parameters.Set(NVSDK_NGX_Parameter_Color, source.Get());
      parameters.Set(NVSDK_NGX_Parameter_Output, output.Get());
      parameters.Set(NVSDK_NGX_Parameter_Depth, depth.Get());
      parameters.Set(NVSDK_NGX_Parameter_MotionVectors, motion.Get());
      parameters.Set(NVSDK_NGX_Parameter_Width, 8u);
      parameters.Set(NVSDK_NGX_Parameter_Height, 8u);
      parameters.Set(NVSDK_NGX_Parameter_OutWidth, 8u);
      parameters.Set(NVSDK_NGX_Parameter_OutHeight, 8u);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 8u);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 8u);
      parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
          static_cast<uint32_t>(NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | (hdr ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR : 0)));
      parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, 1.f);
      parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 1.f);
      parameters.Set(NVSDK_NGX_Parameter_Reset, 0u);
      if (hdr) {
        parameters.Set(NVSDK_NGX_Parameter_ExposureTexture, exposure.Get());
        parameters.Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.f);
        parameters.Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.f);
      }
      const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x5D000} + boundary_cases);
      native::RegisterCreatedFeatureLocked(handle, native::kFeatureDlss, &parameters);
      std::array<const NVSDK_NGX_Handle*, 4> resident{};
      ID3D12Resource* render_commit = nullptr;
      ID3D12Resource* root_commit = nullptr;
      uint32_t steady = 0;
      const auto creates_before = next_handle;
      for (uint32_t attempt = 0; attempt < 20 && steady < 2; ++attempt) {
        evaluations.clear();
        Snapshot render_delivery, sr_delivery;
        if (hdr) {
          write_float(source.Get(), true);
        } else {
          gpu.Transition(source.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Write(source.Get(), 96);
          gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        }
        {
          const addon::EvaluateChainScope outer;
          native::PreSrSwap swap;
          native::ProcessInlinePreSR(gpu.list.Get(), handle, &parameters, swap);
          const auto render_calls = evaluations.size();
          const bool complete = addon::evaluate_chain.render_complete;
          if (!hdr) gpu.Transition(output.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          if (swap.result != nullptr) {
            Check(native::GetD3D12Resource(&parameters, NVSDK_NGX_Parameter_Color) == swap.result,
                  "boundary SR consumes the swapped Color even with Color == Output");
            if (mixed_pair_only) render_delivery = Capture(gpu, swap.result, native::kPreSrReadable);
            gpu.Transition(swap.result, native::kPreSrReadable, D3D12_RESOURCE_STATE_COPY_SOURCE);
            gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
            const D3D12_TEXTURE_COPY_LOCATION from{.pResource = swap.result, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            const D3D12_TEXTURE_COPY_LOCATION to{.pResource = output.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            gpu.Transition(swap.result, D3D12_RESOURCE_STATE_COPY_SOURCE, native::kPreSrReadable);
            gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (mixed_pair_only) sr_delivery = Capture(gpu, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          }
          native::RestorePreSrColor(&parameters, swap);
          const auto before_post = model_calls;
          native::ProcessInline(gpu.list.Get(), handle, &parameters);
          if (!complete) {
            Check(model_calls == before_post, "partial Render warmup never evaluates an Upscaled model");
            for (const auto& slot : native::features.at(handle).slots) {
              Check(slot.pending_reset, "partial predecessor arms root history reset");
            }
            if (render_calls > 0 && render_calls < render_count) ++partial_warmups;
          }
          const auto before_mirror = model_calls;
          {
            const addon::EvaluateChainScope nested;
            native::ProcessInline(gpu.list.Get(), handle, &parameters);
          }
          Check(model_calls == before_mirror, "aliased DLAA stages each run once despite nested Evaluate");
        }
        const auto output_pixels = Capture(gpu, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (!hdr) gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, NATIVE_INPUT_STATE);
        gpu.Submit();
        if (evaluations.size() != count) continue;
        if (mixed_pair_only) {
          Check(render_delivery.readback != nullptr && sr_delivery.readback != nullptr
                    && render_delivery.Pixels() == sr_delivery.Pixels(),
                "mixed three-pass GPU SR consumer copies the real full-stage Render NR result");
          for (uint32_t pass = 0; pass < count; ++pass) {
            const auto size = (pass == 2 ? 5u : 8u);
            Check(evaluations[pass].input.width == size && evaluations[pass].input.height == size
                      && evaluations[pass].output.width == size && evaluations[pass].output.height == size,
                  "mixed three-pass actual model contracts are Render8, Upscaled8, Upscaled5");
          }
        }
        auto& root = native::features.at(handle);
        Check(root.render_session != nullptr, "boundary has an independent Render session");
        bool reset = false;
        for (uint32_t pass = 0; pass < count; ++pass) {
          const auto& call = evaluations[pass];
          const auto& session = (pass < render_count ? *root.render_session : root);
          const uint32_t slot = (pass < render_count ? pass : pass - render_count);
          Check(call.handle == session.slots[slot].handle && presets.at(call.handle) == ((pass & 1u) + 1),
                "boundary model order and logical preset remain correct");
          Check(call.intensity == 0.5f + 0.25f * pass && call.style == pass % 3
                    && call.tone == 0.125f * (pass + 1), "production model parameters use logical pass, not local slot");
          Check(std::find(call.look_strengths.begin(), call.look_strengths.end(), 0.5f + 0.125f * pass)
                    != call.look_strengths.end(), "actual Look shader constants use independent logical pass strength");
          if (!hdr) {
            Check(std::find(call.result_strengths.begin(), call.result_strengths.end(),
                           std::pair{0.25f * (pass + 1), 0.25f * (pass + 1)}) != call.result_strengths.end(),
                  "actual Result shader constants use logical pass transfer and colour strengths");
          }
          if (steady != 0) Check(call.handle == resident[pass], "boundary retains every stage's resident model");
          resident[pass] = call.handle;
          reset |= call.reset != 0;
        }
        if (hdr) {
          Check(root.norm.commit != nullptr && root.render_session->norm.commit != nullptr
                    && root.norm.commit != root.render_session->norm.commit,
                "managed HDR stages own distinct nonempty normalization commit texels");
          Check(root.norm.feed == native::FeedSource::kTexture
                    && root.render_session->norm.feed == native::FeedSource::kTexture,
                "both HDR stages consume the managed exposure texture contract");
          Check(root.input_width == 8 && root.render_session->input_width == 8,
                "HDR stage dimensions remain independent and valid");
          if (steady != 0) {
            Check(root.norm.commit == root_commit && root.render_session->norm.commit == render_commit,
                  "HDR normalization texels retain identity across steady frames");
          }
          root_commit = root.norm.commit;
          render_commit = root.render_session->norm.commit;
          const auto pixels = output_pixels.Pixels();
          std::array<float, 32> row{};
          bool nonblack = false;
          for (uint32_t y = 0; y < 8; ++y) {
            Check(addon::screenshot::internal::DecodeDiagnosticRow(pixels.data() + y * 64, 8, format, row.data()),
                  "HDR boundary readback decodes");
            for (uint32_t x = 0; x < 8; ++x) {
              for (uint32_t channel = 0; channel < 3; ++channel) {
                Check(std::isfinite(row[x * 4 + channel]), "HDR output is finite without imposing an SDR equality oracle");
                nonblack |= row[x * 4 + channel] > 0.f;
              }
            }
          }
          Check(nonblack, "HDR boundary produces a nonblack GPU image");
        }
        if (!reset) ++steady;
      }
      Check(steady == 2 && next_handle == creates_before + count,
            "boundary reaches two stable full model sequences without unexpected recreation");
      if (!hdr) {
        evaluations.clear();
        fail_call = model_calls + 2;
        {
          const addon::EvaluateChainScope outer;
          native::PreSrSwap swap;
          Check(!native::ProcessInlinePreSR(gpu.list.Get(), handle, &parameters, swap)
                    && !addon::evaluate_chain.render_complete && evaluations.size() == 2,
                "second Render model failure leaves the predecessor incomplete");
          gpu.Transition(output.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          const auto before_post = model_calls;
          Check(!native::ProcessInline(gpu.list.Get(), handle, &parameters) && model_calls == before_post,
                "failed Render predecessor never runs Upscaled");
          for (const auto& slot : native::features.at(handle).slots) {
            Check(slot.pending_reset, "failed predecessor resets all following stage histories");
          }
          native::RestorePreSrColor(&parameters, swap);
        }
        fail_call = 0;
        gpu.Submit();
        ++failed_predecessors;
      }
      native::ForgetSourceHandleLocked(handle);
      gpu.Submit();
      ++boundary_cases;
      std::cout << "PASS STAGE_BOUNDARY " << (hdr ? "managed-HDR" : "Color=Output-DLAA")
                << " passes=" << count << " resident_creates=" << next_handle - creates_before
                << " model_parameters=logical-pass look_constants=logical-pass"
                << (hdr ? " norm_commits=distinct-and-retained output=finite-nonblack"
                        : " result_constants=logical-pass") << '\n';
      if (mixed_pair_only) {
        native::DrainRetiredResources(true);
        if (info != nullptr) {
          for (UINT64 index = 0; index < info->GetNumStoredMessages(); ++index) {
            SIZE_T bytes = 0;
            info->GetMessage(index, nullptr, &bytes);
            std::vector<uint8_t> storage(bytes);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            Check(SUCCEEDED(info->GetMessage(index, message, &bytes)), "mixed-pair debug message");
            Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                      && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
          }
        }
        std::cout << "PASS same-stage-mixed-pair HDR Render1(100)->SR->Upscaled2(100)->Upscaled3(67)"
                     " logical-model-look-IDs=verified SR-GPU-handoff=equal hardware=" << hardware << '\n';
        return 0;
      }
    }
    Check(partial_warmups > 0 && failed_predecessors == 1,
          "partial warmup and model failure predecessor gates were both exercised");
    std::cout << "PASS STAGE_BOUNDARY predecessor_gates partial_warmups=" << partial_warmups
              << " failed_predecessors=" << failed_predecessors << '\n';
    native::codec_mode.store(0);
    native::feed_mode.store(0);
    native::look_mode.store(false);
    native::intensity.store(1.f);
    native::style.store(0);
    native::local_tone_strength.store(1.f);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    for (uint32_t pass = 0; pass < 3; ++pass) {
      native::pass_follow[pass].store(true);
      native::pass_look_result[pass].follow.store(true);
      native::pass_transfer_strength[pass].store(1.f);
      native::pass_color_strength[pass].store(1.f);
    }
    // Every legal two-stage grouping is one boundary: zero through count
    // Render passes followed by the remaining Upscaled passes.
    for (uint32_t count = 1; count <= 4; ++count) {
      for (uint32_t render_count = 0; render_count <= count; ++render_count) {
        for (uint32_t models = 0; models < 4; ++models) {
          for (const uint32_t output_size : {8u, 16u}) {
            // One distinct-size representative; the full matrix stays at 8x8.
            if (output_size == 16 && !(count == 2 && render_count == 1 && models == 1)) continue;
            std::cout << "STAGE_CASE passes=" << count << " render=" << render_count
                      << " models=" << models << " output=" << output_size << '\n';
            auto output = texture(output_size, DXGI_FORMAT_R8G8B8A8_UNORM, true);
            gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            native::hook_point.store(render_count == 0 ? native::kHookUpscaled : native::kHookRender);
            native::stack_passes.store(count);
            native::preset.store((models & 1u) + 1);
            for (uint32_t pass = 1; pass < 4; ++pass) {
              native::pass_stage[pass - 1].store(pass < render_count ? 0u : (pass == render_count ? 2u : 0u));
              native::pass_preset[pass - 1].store(((models >> (pass & 1u)) & 1u) + 1);
            }
            addon::bridge::OwnedParameters parameters;
            parameters.Set(NVSDK_NGX_Parameter_Color, color.Get());
            parameters.Set(NVSDK_NGX_Parameter_Output, output.Get());
            parameters.Set(NVSDK_NGX_Parameter_Depth, depth.Get());
            parameters.Set(NVSDK_NGX_Parameter_MotionVectors, motion.Get());
            parameters.Set(NVSDK_NGX_Parameter_Width, 8u);
            parameters.Set(NVSDK_NGX_Parameter_Height, 8u);
            parameters.Set(NVSDK_NGX_Parameter_OutWidth, output_size);
            parameters.Set(NVSDK_NGX_Parameter_OutHeight, output_size);
            parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, 8u);
            parameters.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, 8u);
            parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
                           static_cast<uint32_t>(NVSDK_NGX_DLSS_Feature_Flags_MVLowRes));
            parameters.Set(NVSDK_NGX_Parameter_MV_Scale_X, 1.f);
            parameters.Set(NVSDK_NGX_Parameter_MV_Scale_Y, 1.f);
            parameters.Set(NVSDK_NGX_Parameter_Reset, 0u);
            const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0x5C000} + cases++);
            native::RegisterCreatedFeatureLocked(handle, native::kFeatureDlss, &parameters);
            std::array<const NVSDK_NGX_Handle*, 4> stable_handles{};
            uint32_t stable_frames = 0;
            bool isolate_render_reset = false;
            bool isolated_reset_checked = false;
            for (uint32_t attempt = 0; attempt < 20 && stable_frames < 2; ++attempt) {
              const bool final_capture = count == 2 && render_count == 1 && models == 1 && output_size == 16;
              if (final_capture && attempt % 2 == 0) {
                addon::screenshot::source_mode.store(1);
                Check(addon::screenshot::RequestCapture(), "arm F5 before mixed production execution");
              }
              evaluations.clear();
              gpu.Transition(color.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
              gpu.Write(color.Get(), 96);
              gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
              Snapshot before_sr, after_sr;
              bool swapped = false;
              {
                const addon::EvaluateChainScope outer;
                native::PreSrSwap swap;
                if (render_count != 0) native::ProcessInlinePreSR(gpu.list.Get(), handle, &parameters, swap);
                auto* consumed = native::GetD3D12Resource(&parameters, NVSDK_NGX_Parameter_Color);
                swapped = swap.result != nullptr;
                if (swapped) {
                  Check(consumed == swap.result && consumed != color.Get() && swap.color == color.Get(),
                        "SR mock consumes the parameter block's actual PreSR stand-in");
                  before_sr = Capture(gpu, consumed, native::kPreSrReadable);
                  const auto before_duplicate = model_calls;
                  {
                    const addon::EvaluateChainScope inner;
                    native::PreSrSwap duplicate;
                    Check(!native::ProcessInlinePreSR(gpu.list.Get(), handle, &parameters, duplicate)
                              && duplicate.result == nullptr && model_calls == before_duplicate,
                          "nested PreSR mirror cannot evaluate the Render group twice");
                  }
                }
                const auto input_state = (swapped ? native::kPreSrReadable : NATIVE_INPUT_STATE);
                gpu.Transition(consumed, input_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
                gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
                const D3D12_TEXTURE_COPY_LOCATION from{.pResource = consumed,
                    .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                const D3D12_TEXTURE_COPY_LOCATION to{.pResource = output.Get(),
                    .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                // A deterministic tiled SR surrogate: each copy has equal source
                // and destination extents; no invalid CopyResource resize occurs.
                for (uint32_t y = 0; y < output_size; y += 8) {
                  for (uint32_t x = 0; x < output_size; x += 8) {
                    gpu.list->CopyTextureRegion(&to, x, y, 0, &from, nullptr);
                  }
                }
                gpu.Transition(consumed, D3D12_RESOURCE_STATE_COPY_SOURCE, input_state);
                gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                after_sr = Capture(gpu, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                native::RestorePreSrColor(&parameters, swap);
                Check(native::GetD3D12Resource(&parameters, NVSDK_NGX_Parameter_Color) == color.Get() && swap.color == nullptr,
                      "RestorePreSrColor restores the original game's pointer");
                // Make the original Color disagree with the SR output. The next
                // model must encode SR output, not re-read this old input.
                gpu.Transition(color.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
                gpu.Write(color.Get(), 208);
                gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
                if (render_count < count) {
                  if (final_capture && attempt % 2 != 0) {
                    Check(addon::screenshot::RequestCapture(), "arm F5 between SR consumer and Upscaled");
                  }
                  native::ProcessInline(gpu.list.Get(), handle, &parameters);
                  if (final_capture) {
                    Check(!addon::screenshot::IsArmed() && !addon::screenshot::HasPending(),
                          "production mixed execution rejects F5 without a capture allocation");
                  }
                  const auto before_duplicate = model_calls;
                  {
                    const addon::EvaluateChainScope inner;
                    native::ProcessInline(gpu.list.Get(), handle, &parameters);
                  }
                  Check(model_calls == before_duplicate, "nested Upscaled mirror cannot run the chain again");
                }
              }
              const auto final_output = Capture(gpu, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
              gpu.Submit();
              Check(addon::evaluate_chain.depth == 0 && addon::evaluate_chain.output_count == 0,
                    "outer scope releases all dedupe marks for the next frame");
              Check(evaluations.size() <= count, "one evaluate chain cannot execute more than its logical pass count");
              if (evaluations.size() != count) continue;
              if (render_count != 0 && !swapped) continue;
              const auto sr_pixels = after_sr.Pixels();
              Check(final_output.Pixels() == sr_pixels,
                    "identity model preserves actual SR pixels through every Upscaled pass");
              Check(sr_pixels.front() == 96 && sr_pixels.back() == 96,
                    "SR GPU output retains the consumed input rather than the overwritten original Color");
              if (swapped) {
                const auto pre_pixels = before_sr.Pixels();
                for (uint32_t y = 0; y < output_size; ++y) {
                  for (uint32_t x = 0; x < output_size; ++x) {
                    for (uint32_t channel = 0; channel < 4; ++channel) {
                      Check(sr_pixels[(y * output_size + x) * 4 + channel]
                                == pre_pixels[((y % 8) * 8 + x % 8) * 4 + channel],
                            "GPU readback proves SR mock copied the swapped Color at each pixel");
                    }
                  }
                }
              }
              auto& root = native::features.at(handle);
              const bool mixed = render_count > 0 && render_count < count;
              Check(static_cast<bool>(root.render_session) == mixed,
                    "only mixed chains allocate an independent Render session");
              bool all_steady = true;
              const auto reference_input = evaluations.front().input.Pixels();
              for (uint32_t pass = 0; pass < count; ++pass) {
                const auto& call = evaluations[pass];
                const auto& session = (mixed && pass < render_count ? *root.render_session : root);
                const uint32_t slot = (mixed && pass >= render_count ? pass - render_count : pass);
                Check(call.handle == session.slots[slot].handle
                          && presets.at(call.handle) == (((models >> (pass & 1u)) & 1u) + 1),
                      "logical pass executes once in order with its independent requested A/B model");
                const uint32_t expected_size = (pass < render_count ? 8u : output_size);
                Check(call.input.width == expected_size && call.input.height == expected_size,
                      "model input uses its own stage dimensions");
                const auto pixels = call.input.Pixels();
                Check(call.input.pixel_bytes == evaluations.front().input.pixel_bytes,
                      "stage codec inputs use the same explicit pixel contract");
                // Identity NR on uniform SDR must encode the same GPU colour
                // despite the original overwrite after the SR copy.
                for (size_t byte = 0; byte < pixels.size(); ++byte) {
                  Check(pixels[byte] == reference_input[byte % reference_input.size()],
                        "Upscaled encoded GPU pixels come from SR output, not stale original Color");
                }
                std::vector<float> row(static_cast<size_t>(call.input.width) * 4);
                for (uint32_t y = 0; y < call.input.height; ++y) {
                  Check(addon::screenshot::internal::DecodeDiagnosticRow(
                            pixels.data() + static_cast<size_t>(y) * call.input.width * call.input.pixel_bytes,
                            call.input.width, call.input.format, row.data()), "stage model input pixels decode");
                  for (uint32_t x = 0; x < call.input.width; ++x) {
                    for (uint32_t channel = 0; channel < 3; ++channel) {
                      Check(std::abs(row[x * 4 + channel] - 96.f / 255.f) < 0.002f,
                            "encoded model input matches the SR GPU colour, including Upscaled-only controls");
                    }
                  }
                }
                if (stable_frames != 0) {
                  Check(call.handle == stable_handles[pass], "steady stage contracts retain independent model handles");
                }
                stable_handles[pass] = call.handle;
                all_steady &= call.reset == 0;
                if (isolate_render_reset) {
                  Check(call.reset == (pass == 0 ? 1 : 0),
                        "resetting one Render slot leaves Upscaled and other pass histories intact");
                }
              }
              if (mixed) {
                Check(root.render_session.get() != &root && root.render_session->pass_offset == 0
                          && root.pass_offset == render_count,
                      "stage sessions retain independent logical pass offsets");
                Check(root.render_session->input_width == 8 && root.input_width == output_size,
                      "Render and root dimensions never overwrite one another");
                Check(root.render_session->output_width == 8 && root.output_width == output_size,
                      "Render and root retain their own output dimensions");
                Check(root.render_session->slots[0].handle != root.slots[0].handle
                          && root.render_session->slots[0].parameters != root.slots[0].parameters,
                      "stage sessions never share an NR feature/history handle or parameter block");
              }
              if (isolate_render_reset) {
                isolated_reset_checked = true;
                isolate_render_reset = false;
              }
              if (all_steady) {
                ++stable_frames;
                if (mixed && !isolated_reset_checked) {
                  root.render_session->slots[0].pending_reset = true;
                  isolate_render_reset = true;
                }
              }
            }
            Check(stable_frames == 2, "complete chain reaches two steady submitted frames within bounded warmup");
            Check(render_count == 0 || render_count == count || isolated_reset_checked,
                  "mixed history isolation was exercised after full model warmup");
            native::ForgetSourceHandleLocked(handle);
            gpu.Submit();
          }
        }
      }
    }
    if (info != nullptr) {
      for (UINT64 index = 0; index < info->GetNumStoredMessages(); ++index) {
        SIZE_T bytes = 0;
        info->GetMessage(index, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(index, message, &bytes)), "stage debug message read");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                  && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
      }
    }
    const auto groups_before = native::successful_evaluations.load() + native::successful_pre_sr_evaluations.load();
    const auto sources_before = native::SourceSuccessfulEvaluations();
    native::cost_seen_published = addon::gpu_timers::published_segments;
    native::cost_seen_total_us = addon::gpu_timers::measured_total_us;
    native::cost_window = {.start_ns = 1, .start_evals = groups_before, .start_source_evals = sources_before,
        .presents = 60, .frame_ms = 1200, .chain_ms = 14, .samples = 4};
    native::successful_evaluations.fetch_add(2);
    native::successful_pre_sr_evaluations.fetch_add(2);
    addon::mixed_stage_group_successes.fetch_add(4);
    addon::mixed_stage_source_successes.fetch_add(2);
    native::TickNrCost(1 + native::kCostWindowNs, 0);
    Check(native::nr_cost_gpu_ms.load() == 0.f && native::nr_cost_present_ms.load() == 0.f,
          "separate stage spans remain available in diagnostics without a combined frame-latency estimate");
    std::cout << "PASS stage-chain cases=" << cases << " boundaries=" << boundary_cases
              << " partial_warmups=" << partial_warmups << " failed_predecessors=" << failed_predecessors
              << " production PreSR/Upscaled, WARP copy-consumer/readback; NVIDIA SR/NR substituted\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL stage-chain: " << error.what() << '\n';
    return 1;
  }
}
}  // namespace stage_execution_cases
