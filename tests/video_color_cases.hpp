/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <DirectXPackedVector.h>

#include <array>
#include <cmath>
#include <cstring>
#include <limits>

#include "d3d12_test_gpu.hpp"

namespace video_color_cases {

inline void Run(d3d12_test::Gpu* gpu) {
  namespace backend = renodx::addons::dlss5::temporal_backend;
  using d3d12_test::Check;
  using DirectX::PackedVector::XMConvertFloatToHalf;
  using DirectX::PackedVector::XMConvertHalfToFloat;
  using Microsoft::WRL::ComPtr;

  renodx::addons::dlss5::internal::video::ColorPass pass;
  const auto output = [&](backend::VideoExtent size, DXGI_FORMAT format) {
    ComPtr<ID3D12Resource> color;
    Check(backend::AllocateVideoColor(gpu->device.Get(), size, format, &color) == S_OK, "video color output allocation");
    return color;
  };
  const auto upload = [&](ID3D12Resource* texture, const auto& pixels) {
    auto transfer = gpu->CreateTextureTransfer(texture);
    gpu->Transition(texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu->UploadTexture(texture, transfer, reinterpret_cast<const uint8_t*>(pixels.data()), sizeof(pixels), transfer.row_bytes);
    gpu->Transition(texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  };
  const auto read = [&](ID3D12Resource* texture, auto* pixels) {
    auto transfer = gpu->CreateTextureTransfer(texture);
    gpu->Transition(texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu->RecordTextureReadback(texture, transfer);
    gpu->Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu->Submit();
    const auto bytes = gpu->ReadTexture(transfer);
    Check(bytes.size() == sizeof(*pixels), "video color readback extent");
    std::memcpy(pixels->data(), bytes.data(), bytes.size());
  };
  backend::VideoFrameDx12 frame{.queue = gpu->queue.Get(), .commands = gpu->list.Get(), .buffer_generation = 1};
  ID3D12Resource* encoded = nullptr;
  ID3D12Resource* enhanced = nullptr;
  {
    auto source = gpu->Texture(2, 2);
    auto target = output({3, 3}, DXGI_FORMAT_R8G8B8A8_UNORM);
    upload(source.Get(), std::array{0xff000000u, 0xff0000fcu, 0xff00fc00u, 0xff00fcfcu});
    frame.input = source.Get();
    frame.output = target.Get();
    Check(pass.Prepare(frame) == S_OK && pass.Encode(frame, source.Get(), &encoded, &enhanced) == S_OK
              && encoded == source.Get() && enhanced == target.Get() && pass.Decode(frame, source.Get()) == S_OK,
          "video SDR passes the native pair directly");
    Check(pass.Fallback(frame, source.Get()) == S_OK, "video cold-start fallback scales SDR");
    std::array<uint32_t, 9> pixels{};
    read(target.Get(), &pixels);
    Check(pixels.front() == 0xff000000u && pixels[4] == 0xff007e7eu && pixels.back() == 0xff00fcfcu,
          "video fallback filters at pixel centers and clamps image borders");
  }
  {
    auto source = gpu->Texture(2, 1, DXGI_FORMAT_R10G10B10A2_UNORM);
    auto edited = gpu->Texture(2, 1, DXGI_FORMAT_R10G10B10A2_UNORM);
    auto target = output({2, 1}, DXGI_FORMAT_R10G10B10A2_UNORM);
    constexpr auto gray = [](UINT code, UINT alpha) { return code | (code << 10) | (code << 20) | (alpha << 30); };
    constexpr std::array original{gray(700, 2), gray(490, 1)};
    upload(edited.Get(), original);
    frame.input = source.Get();
    frame.output = target.Get();
    frame.color_space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    ++frame.buffer_generation;
    Check(pass.Prepare(frame) == S_OK && pass.Encode(frame, edited.Get(), &encoded, &enhanced) == S_OK
              && encoded == edited.Get() && enhanced != target.Get(), "video HDR10 uses the NR input without recoding it");
    upload(enhanced, std::array{gray(1023, 0), gray(300, 3)});
    Check(pass.Decode(frame, edited.Get()) == S_OK, "video HDR10 resolves the simulated model output");
    std::array<uint32_t, 2> copy{};
    read(target.Get(), &copy);
    Check(copy[0] == original[0] && copy[1] == gray(300, 1),
          "video HDR10 limits bright overshoot and preserves ordinary detail and source alpha");
    Check(pass.Fallback(frame, edited.Get()) == S_OK, "video HDR10 can bypass the highlight pass");
    read(target.Get(), &copy);
    Check(copy == original, "video same-size fallback preserves all ten-bit and alpha codes");

    auto large = output({4, 2}, DXGI_FORMAT_R10G10B10A2_UNORM);
    frame.output = large.Get();
    ++frame.buffer_generation;
    Check(pass.Prepare(frame) == S_OK && pass.Encode(frame, edited.Get(), &encoded, &enhanced) == S_OK,
          "video HDR10 resizes its intermediate");
    std::array<uint32_t, 8> pixels{};
    pixels.fill(gray(1023, 3));
    upload(enhanced, pixels);
    Check(pass.Decode(frame, edited.Get()) == S_OK, "video HDR10 resolves scaled highlights");
    read(large.Get(), &pixels);
    Check(pixels[0] == original[0] && (pixels[2] & 1023u) == 700u && pixels[7] == gray(594, 1),
          "video HDR10 uses the local two-by-two footprint and keeps reference white");
    frame.color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    Check(pass.Prepare(frame) == S_OK && pass.Encode(frame, edited.Get(), &encoded, &enhanced) == S_OK
              && enhanced == large.Get() && pass.Decode(frame, edited.Get()) == S_OK, "video ten-bit SDR bypasses PQ processing");
  }

  // Linear BT.709/D65 scRGB, 80 nits per unit. Exercise representable wide
  // gamut, negative light, values above 10,000 nits and independent alpha.
  constexpr std::array chips{
      std::array{0.f, 0.f, 0.f, 0.125f}, std::array{1.f, 1.f, 1.f, 0.25f},
      std::array{12.5f, 12.5f, 12.5f, 0.375f}, std::array{-0.5f, 2.f, 0.125f, 0.5f},
      std::array{-0.25f, 0.f, 0.f, 0.625f}, std::array{160.f, 160.f, 160.f, 0.75f},
      std::array{std::numeric_limits<float>::infinity(), 0.f, 0.f, 0.875f}};
  constexpr UINT count = static_cast<UINT>(chips.size());
  std::array<std::array<uint16_t, 4>, count> samples{};
  for (size_t pixel = 0; pixel < chips.size(); ++pixel) {
    for (size_t channel = 0; channel < 4; ++channel) {
      samples[pixel][channel] = XMConvertFloatToHalf(chips[pixel][channel]);
    }
  }
  auto source = gpu->Texture(count, 1, DXGI_FORMAT_R16G16B16A16_FLOAT);
  auto target = output({count, 1}, DXGI_FORMAT_R16G16B16A16_FLOAT);
  upload(source.Get(), samples);
  frame.input = source.Get();
  frame.output = target.Get();
  frame.color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  ++frame.buffer_generation;
  Check(pass.Prepare(frame) == S_OK && pass.Encode(frame, source.Get(), &encoded, &enhanced) == S_OK
            && encoded != enhanced && encoded->GetDesc().Format == DXGI_FORMAT_R10G10B10A2_UNORM
            && enhanced->GetDesc().Format == DXGI_FORMAT_R10G10B10A2_UNORM,
        "video scRGB uses distinct packed HDR10 operands");
  gpu->Transition(encoded, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu->Transition(enhanced, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu->list->CopyResource(enhanced, encoded);
  // Model substitute changes one black pixel to white. Decode must honor its
  // color while retaining alpha from the original source.
  const D3D12_TEXTURE_COPY_LOCATION from{.pResource = encoded, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
  const D3D12_TEXTURE_COPY_LOCATION to{.pResource = enhanced, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
  constexpr D3D12_BOX white{1, 0, 0, 2, 1, 1};
  gpu->list->CopyTextureRegion(&to, 0, 0, 0, &from, &white);
  gpu->Transition(encoded, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  gpu->Transition(enhanced, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  Check(pass.Decode(frame, source.Get()) == S_OK, "video scRGB decodes the simulated model output");
  read(target.Get(), &samples);
  for (size_t pixel = 0; pixel < chips.size(); ++pixel) {
    for (size_t channel = 0; channel < 3; ++channel) {
      const auto expected = pixel == 0 ? 1.f : pixel == chips.size() - 1 ? 0.f : chips[pixel][channel];
      const auto actual = XMConvertHalfToFloat(samples[pixel][channel]);
      Check(std::abs(actual - expected) < 0.012f + 0.006f * std::abs(expected), "video scRGB luminance and gamut round trip");
    }
    Check(XMConvertHalfToFloat(samples[pixel][3]) == chips[pixel][3], "video scRGB alpha avoids two-bit quantization");
  }
  std::array<uint32_t, count> pq{};
  read(encoded, &pq);
  Check((pq[0] & 1023u) == 0 && std::abs(static_cast<int>(pq[1] & 1023u) - 497) <= 1
            && std::abs(static_cast<int>(pq[2] & 1023u) - 769) <= 1 && (pq[3] & 1023u) > 0
            && (pq[5] & 1023u) == 1023u, "video HDR10 code points for black, 80, 1000 and peak nits");

  pq[0] = 0xffffffffu;
  upload(enhanced, pq);
  Check(pass.Decode(frame, source.Get()) == S_OK, "video scRGB resolves an outlier above local white");
  read(target.Get(), &samples);
  Check(std::abs(XMConvertHalfToFloat(samples[0][0]) - 203.f / 80.f) < 0.01f
            && XMConvertHalfToFloat(samples[0][3]) == chips[0][3],
        "video scRGB limits PQ overshoot in linear light with independent alpha");

  auto wider = output({count * 2, 2}, DXGI_FORMAT_R16G16B16A16_FLOAT);
  frame.output = wider.Get();
  ++frame.buffer_generation;
  ++frame.slot;
  Check(pass.Prepare(frame) == S_OK && pass.Encode(frame, source.Get(), &encoded, &enhanced) == S_OK
            && encoded->GetDesc().Width == count && enhanced->GetDesc().Width == count * 2
            && pass.Fallback(frame, source.Get()) == S_OK, "video failed inference can scale the original after Encode");
  std::array<std::array<uint16_t, 4>, count * 4> scaled{};
  read(wider.Get(), &scaled);
  Check(XMConvertHalfToFloat(scaled[0][0]) == 0.f && XMConvertHalfToFloat(scaled[1][0]) == 0.25f,
        "video fallback interpolates the uncompressed scene after resize");
  ComPtr<ID3D12Resource> held_input(encoded), held_output(enhanced);
  pass.RetireBuffers();
  Check(held_input.Reset() == 0 && held_output.Reset() == 0,
        "video releases both intermediate images after drain, including the unused slot");
}

inline void CheckDelivery(d3d12_test::Gpu* gpu) {
  namespace addon = renodx::addons::dlss5;
  namespace backend = addon::temporal_backend;
  namespace video = addon::sr::video;
  namespace runtime = addon::internal;
  namespace dlss = addon::native_dlaa;
  using d3d12_test::Check;
  using Microsoft::WRL::ComPtr;

  static_assert(video::QualityLevel(false, 1) == 12 && video::QualityLevel(false, 4) == 15);
  static_assert(video::QualityLevel(true, 1) == 1 && video::QualityLevel(true, 4) == 4);
  static unsigned calls = 0, releases = 0;
  static NVSDK_NGX_Handle* const feature_handle = reinterpret_cast<NVSDK_NGX_Handle*>(&calls);
  dlss::RuntimeDx12 core{.device = gpu->device, .video_available = true};
  core.api.capabilities = addon::bridge::AllocateOwnedParameters;
  core.api.destroy_parameters = addon::bridge::DestroyOwnedParameters;
  core.api.create = +[](ID3D12GraphicsCommandList*, NVSDK_NGX_Feature feature, NVSDK_NGX_Parameter*,
                         NVSDK_NGX_Handle** handle) {
    if (feature != NVSDK_NGX_Feature_Reserved16) return NVSDK_NGX_Result_FAIL_FeatureNotSupported;
    *handle = feature_handle;
    return NVSDK_NGX_Result_Success;
  };
  core.api.release = +[](NVSDK_NGX_Handle* handle) {
    if (handle == feature_handle) ++releases;
    return NVSDK_NGX_Result_Success;
  };
  core.api.evaluate = +[](ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* params,
                           PFN_NVSDK_NGX_ProgressCallback) {
    ID3D12Resource* in = nullptr;
    ID3D12Resource* out = nullptr;
    unsigned width = 0, height = 0, out_width = 0, out_height = 0, level = 0;
    float amount = 0.f;
    params->Get(NVSDK_NGX_Parameter_Input1, &in);
    params->Get(NVSDK_NGX_Parameter_Output, &out);
    params->Get(NVSDK_NGX_Parameter_Rect_W, &width);
    params->Get(NVSDK_NGX_Parameter_Rect_H, &height);
    params->Get(NVSDK_NGX_Parameter_OutRect_W, &out_width);
    params->Get(NVSDK_NGX_Parameter_OutRect_H, &out_height);
    params->Get("VSR.QualityLevel", &level);
    params->Get("VSR.ModelStrength", &amount);
    if (!in || !out || in == out || handle != feature_handle || in->GetDesc().Width != width
        || in->GetDesc().Height != height || out->GetDesc().Width != out_width || out->GetDesc().Height != out_height
        || level != (calls == 0 ? 2u : 13u) || amount != (calls == 0 ? 1.f : .5f)) {
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    }
    return ++calls == 3 ? NVSDK_NGX_Result_Fail : NVSDK_NGX_Result_Success;
  };
  auto input = gpu->Texture(8, 4);
  ComPtr<ID3D12Resource> output;
  const auto format = DXGI_FORMAT_R8G8B8A8_UNORM;
  Check(SUCCEEDED(backend::AllocateVideoColor(gpu->device.Get(), {8, 4}, format, &output)), "allocate video base");
  {
    auto feature = video::FeatureDx12::Start(std::make_shared<dlss::SessionDx12>(), &core, {8, 4}, {16, 8}, format, 2);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (feature->Read().result == dlss::Result::BUSY && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    Check(feature->Read().result == dlss::Result::READY && calls == 1, "model warm-up used a private list");
    const auto record = [&](ID3D12Resource* target) {
      return feature->Record(gpu->list.Get(), input.Get(), target, 13, .5f).result;
    };
    Check(record(input.Get()) == dlss::Result::INVALID_INPUT, "an in-place NGX call cannot consume the base");
    Check(record(output.Get()) == dlss::Result::READY && record(output.Get()) == dlss::Result::FAILED && calls == 3,
          "deblur and failure propagation reuse the prepared feature");
    gpu->Submit();
  }
  Check(releases == 1, "release the video feature after the list's last use");
  const auto previous = video::mode.exchange(0);
  {
    runtime::video::Output owner(gpu->device.Get(), addon::sr::Api::DX12, video::Mode::ENHANCE);
    gpu->Write(input.Get(), 59);
    Check(owner.Record({.queue = gpu->queue.Get(), .commands = gpu->list.Get(), .input = input.Get(),
                        .output = output.Get(), .buffer_generation = 1}) == S_FALSE,
          "turning VSR off leaves a complete original base");
    gpu->Submit();
    owner.Submitted(gpu->fence.Get(), gpu->serial);
    owner.Presented(DXGI_ERROR_WAS_STILL_DRAWING);
    Check(video::Snapshot().state == video::State::NOT_ATTACHED, "a busy Present cannot deliver a new image");
    owner.Presented(S_OK);
    const auto state = video::Snapshot();
    Check(state.state == video::State::OFF && state.accepted == 0, "a bypassed base does not count as VSR");
    gpu->ExpectPixels(output.Get(), 59);
  }
  video::mode = previous;
  Check(video::Snapshot().state == video::State::NOT_ATTACHED, "retire output status with its owner");

  {
    runtime::video::DirectSubmission output_queue;
    output_queue.Submitted(gpu->fence.Get(), 1);
    Check(!output_queue.Presented(S_OK, 0, true), "the first copy can overlap the next simulation");
    output_queue.Submitted(gpu->fence.Get(), 3);
    Check(!output_queue.Presented(S_OK, DXGI_PRESENT_TEST, true)
              && !output_queue.Presented(DXGI_ERROR_WAS_STILL_DRAWING, DXGI_PRESENT_DO_NOT_WAIT, true)
              && output_queue.Presented(S_OK, 0, true) == 1,
          "retry uses the previous accepted value, not the latest submission or its predecessor");
    output_queue.Submitted(gpu->fence.Get(), 5);
    Check(!output_queue.Presented(S_OK, DXGI_PRESENT_DO_NOT_WAIT, true), "nonblocking output never waits");
    output_queue.Submitted(gpu->fence.Get(), 6);
    Check(!output_queue.Presented(S_OK, 0, true), "no pacing debt after a nonblocking interval");
    output_queue.Submitted(gpu->fence.Get(), 7);
    Check(!output_queue.Presented(S_OK, 0, false), "background output never waits");
    output_queue.Submitted(gpu->fence.Get(), 8);
    Check(!output_queue.Presented(S_OK, 0, true), "a newly focused window starts with no older work");
    output_queue.Submitted(nullptr, UINT64_MAX);
    Check(!output_queue.Presented(E_FAIL, 0, true), "a failed copy cannot be used for pacing");
  }

  // Model a full 2x window, then a smaller visible region over the same
  // application raster. Do not reinterpret normalized motion as output pixels.
  auto large = gpu->Texture(16, 8);
  auto motion = gpu->Texture(8, 4, DXGI_FORMAT_R16G16_FLOAT);
  auto depth = gpu->Texture(8, 4, DXGI_FORMAT_R16_FLOAT);
  const auto frontend = reinterpret_cast<uintptr_t>(gpu);
  const auto old = runtime::standalone_xefg_frontend.exchange(frontend);
  auto& stream = runtime::present_streams[gpu];
  stream.temporal_frontend = frontend;
  stream.temporal_video_input = {8, 4};
  stream.temporal_epoch = 5;
  auto& pair = stream.temporal_source.pair;
  pair.continuous = true;
  pair.previous.source.sequence = 2;
  pair.current.source.sequence = 3;
  auto& delivery = stream.standalone_guides;
  delivery.standalone_estimate_requested = true;
  delivery.standalone_estimate.motion = motion.Get();
  delivery.standalone_estimate.depth = depth.Get();
  delivery.standalone_estimate.reference_sequence = 2;
  delivery.guides.source_generation = 5;
  delivery.guides.source_sequence = 3;
  delivery.fence = gpu->fence;
  delivery.value = gpu->serial;
  for (const UINT width : {8u, 6u}) {
    pair.current.region = {0, 0, width, 4};
    backend::WindowFrameDx12 frame{.motion = motion.Get(), .depth = depth.Get(), .source_epoch = 5, .source_sequence = 3};
    backend::standalone_xefg_present::FrameInputs inputs{
        .complete_base = {.texture = large.Get()}, .motion = {.texture = motion.Get()},
        .depth = {.texture = depth.Get()}, .complete_base_known = true};
    runtime::ResolveStandaloneXeFGInputs(&frame, nullptr, &inputs, nullptr);
    Check(inputs.camera.available && inputs.motion.extent.x == width && inputs.depth.extent.x == width
              && inputs.complete_base.extent.x == width * 2 && inputs.complete_base.extent.y == 8
              && inputs.motion_scale_x == 8.f && inputs.motion_scale_y == 4.f,
          "XeFG uses full guide pixels for both cropped and full-frame 2x output");
  }
  runtime::present_streams.erase(gpu);
  runtime::standalone_xefg_frontend = old;
}

}  // namespace video_color_cases
