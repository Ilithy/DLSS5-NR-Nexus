/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>

// The fixture supplies the producer bindings and an edited H. The native
// color pass, descriptor tables, resource transitions and readback use WARP.
namespace native_renderer_source_cases {
namespace service = native::fg_service;
namespace renderer = native::native_renderer;

#include "native_renderer_calibration_cases.hpp"
#include "native_renderer_shader_cases.hpp"

// A native Reset returns inside the ReShade Reset. Looking up the recording
// between those notifications must not create a second generation.
inline void CheckRecordings(Gpu& gpu) {
  auto owner = std::make_shared<renderer::Device>();
  owner->Request(5, 1);
  owner->graphics_table = *reinterpret_cast<void***>(gpu.list.Get());
  renderer::devices.emplace(gpu.device.Get(), owner);
  renderer::has_renderer = true;
  auto* list = gpu.list.Get();
  const auto before = submission::RecordingIdentity(list);
  submission::OnCommandListReset(list);
  renderer::OnReset(list, nullptr);
  submission::OnCommandListReset(list);
  const auto current = submission::RecordingIdentity(list);
  Check(before.first == current.first && before.second + 1 == current.second,
        "nested Reset returns leave one actual recording");

  auto& recording = renderer::lists.at(list);
  recording.pipeline = {.identity = 17, .count = 1};
  recording.tables[1].ptr = 42;
  renderer::Boundary(list);
  Check(!recording.pipeline && recording.tables[1].ptr == 0,
        "a bundle cannot resurrect the previous graphics bindings");
  const renderer::Plane source{1, DXGI_FORMAT_R16G16B16A16_FLOAT, 5, 1};
  Check(!owner->Reserve({2, DXGI_FORMAT_R10G10B10A2_UNORM, 12, 1})
            && owner->Reserve(source) && owner->Reserve(source) && !owner->Reserve(source),
        "only matching extents consume the bounded producer window");
  owner->Request(5, 1);
  owner->Request(5, 1);
  Check(owner->Reserve(source) && owner->Reserve(source) && !owner->Reserve(source),
        "a paused consumer cannot leave an accumulated capture backlog");
  renderer::OnView(owner.get(), 12, source);
  const renderer::Binding bound{12, renderer::ReadView(owner.get(), 12)};
  renderer::OnView(owner.get(), 13, source);
  Check(bound.Unchanged(*owner), "unrelated descriptor traffic keeps a sampled view valid");
  renderer::OnView(owner.get(), 12, source);
  Check(!bound.Unchanged(*owner), "rewriting a referenced slot invalidates the recorded binding");

  // W was recorded before publication. Its actual submission can be later
  // than the producer and does not need a single addon resource or fence.
  auto pair = std::make_shared<renderer::Snapshot>();
  pair->hudless = 8;
  pair->backbuffer = 9;
  renderer::pool.front() = pair;
  ID3D12CommandList* batch[]{list};
  for (const auto image : {7u, 8u, 9u}) {
    recording.writes.clear();
    recording.RecordWrite(image);
    renderer::Publish(pair);
    Check(pair->current, "publish the new frame after recording W");
    Check(!renderer::SubmittedPair(1, batch, {}) && pair->current == (image == 7),
          "a delayed single-list overwrite of either SDK image revokes the pair");
  }
  const renderer::Plane back{9, DXGI_FORMAT_R10G10B10A2_UNORM, 5, 1};
  const D3D12_CPU_DESCRIPTOR_HANDLE descriptors[]{{12}, {12 + recording.rtv_stride}};
  renderer::OnView(owner.get(), descriptors[1].ptr, back);
  for (bool contiguous : {false, true}) {
    recording.writes.clear();
    renderer::Publish(pair);
    renderer::BindColors(list, 2, descriptors, contiguous);
    Check(pair->current, "binding multiple render targets is not itself a write");
    renderer::OnDraw(list, 3, 1, true);
    Check(!pair->current, "a write to the second attachment revokes the pair");
  }
  renderer::Publish(pair);
  renderer::BindColors(list, 1, descriptors + 1, false);
  renderer::Boundary(list, renderer::BoundaryEffect::POSSIBLE_DRAW);
  Check(!pair->current, "indirect graphics work cannot silently overwrite an SDK color");

  renderer::BindColors(list, 1, descriptors + 1, false);
  renderer::Publish(pair);
  recording.writes.clear();
  recording.frame.intermediate = 1;
  renderer::Boundary(list, renderer::BoundaryEffect::UNKNOWN_LAYOUT);
  Check(pair->current && recording.writes.empty() && !recording.frame.intermediate && !recording.render_target,
        "an unknown layout discards the candidate without writing or qualifying a target");
  renderer::Boundary(list, renderer::BoundaryEffect::POSSIBLE_DRAW);
  Check(!pair->current, "an indirect write after a barrier must still invalidate B");
  renderer::Publish(pair);
  Check(!renderer::SubmittedPair(1, batch, {}) && !pair->current,
        "a deferred indirect write after a barrier revokes a later publication");
  renderer::Publish(pair);
  renderer::Boundary(list);
  renderer::Boundary(list, renderer::BoundaryEffect::POSSIBLE_DRAW);
  Check(pair->current, "clearing OM bindings ends the lifetime of an attachment");
  renderer::Revoke(pair->backbuffer);
  renderer::OnReset(list, nullptr);
  Check(!renderer::lists.contains(list), "an inactive list cannot preserve the previous recording");
  {
    const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
    renderer::ReleaseSnapshots();
  }
  renderer::Publish(pair);
  Check(!pair->current && !renderer::published && !owner->requested && renderer::lists.empty(),
        "retiring Present disarms observers and prevents late publication");
  renderer::devices.clear();
  renderer::has_renderer = false;
}

inline int Run() {
  try {
    using native_hdr_pair::Image;
    constexpr Image kScene = 1, kIntermediate = 2, kHudless = 3, kLayer = 4, kBack = 5, kCopy = 6;
    CheckShaderMetadata();
    CheckCalibration();
    const native_hdr_pair::Display transform{.pipeline = 21, .root = 7, .constants = {12, 65}};
    native_hdr_pair::Sample previous{.scene = kScene, .intermediate = kIntermediate};
    native_hdr_pair::Frame frame;
    Check(!frame.Begin(kIntermediate, kHudless, {}) && !frame.Begin(kHudless, kHudless, transform),
          "a missing pipeline or aliased output cannot establish H");
    Check(frame.Begin(kIntermediate, kHudless, transform)
              && !frame.Output(kIntermediate, kBack, transform)
              && !frame.Composite(kScene, kLayer, kIntermediate, std::array{kScene})
              && frame.Composite(kScene, kLayer, kIntermediate, {}),
          "an intervening write to the scene prevents reuse");
    auto changed = transform;
    changed.constants.back()++;
    Check(!frame.Output(kIntermediate, kBack, changed)
              && !frame.Output(kIntermediate, kBack, {.pipeline = 22, .root = 7, .constants = {12, 65}})
              && frame.Output(kIntermediate, kBack, transform)
              && !frame.Copy(kBack, kCopy) && frame.Copy(kHudless, kCopy) && frame.Matches(previous),
          "only the same transform and a copy of H complete this SDK pair");
    native_hdr_pair::Frame direct;
    Check(direct.Begin(kScene, kHudless, transform) && direct.Copy(kHudless, kCopy)
              && direct.Composite(kScene, kLayer, kIntermediate, {})
              && direct.Output(kIntermediate, kBack, transform) && direct.Matches({}),
          "the same scene can feed both draws directly and H may be copied first");
    Check(!frame.Matches({.scene = kLayer, .intermediate = kIntermediate})
              && !frame.Matches({.scene = kScene, .intermediate = kLayer}),
          "the preceding list must sample this scene into this intermediate");
    for (auto image : {kScene, kIntermediate, kHudless, kLayer, kBack, kCopy}) {
      auto overwritten = frame;
      overwritten.Write(image);
      Check(!overwritten.Matches(previous), "a later write invalidates the producer pair");
    }
    previous.Write(kScene);
    Check(!frame.Matches(previous), "a write in the preceding list invalidates its sample");

    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    Check(renodx::utils::directx::Initialize(), "initialize native HDR color fixture");
    Gpu gpu(false);
    CheckRecordings(gpu);
    submission::OnCommandListReset(gpu.list.Get());
    constexpr auto kPq = DXGI_FORMAT_R10G10B10A2_UNORM;
    constexpr uint32_t kWidth = 7;
    const auto rgb10 = [](uint32_t r, uint32_t g, uint32_t b, uint32_t a = 3u) {
      return r | (g << 10) | (b << 20) | (a << 30);
    };
    const auto upload = [&](ID3D12Resource* texture, const auto& row) {
      auto transfer = gpu.CreateTextureTransfer(texture);
      gpu.Transition(texture, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.UploadTexture(texture, transfer, reinterpret_cast<const uint8_t*>(row.data()), sizeof(row),
                        sizeof(row) / texture->GetDesc().Height);
      gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
    };
    {
      // Exercise pitched, nonblocking row sampling on a different gamut,
      // white point, transfer and straight RGBA8 layer.
      renderer::Snapshot sampled;
      sampled.graph = {.width = 8, .height = 8, .layer = DXGI_FORMAT_R8G8B8A8_UNORM};
      sampled.scene = gpu.Texture(8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT, NATIVE_INPUT_STATE);
      sampled.ui = gpu.Texture(8, 8, sampled.graph.layer, NATIVE_INPUT_STATE);
      auto h = gpu.Texture(8, 8, kPq, NATIVE_INPUT_STATE);
      auto b = gpu.Texture(8, 8, kPq, NATIVE_INPUT_STATE);
      const auto stripes = [](auto a, auto b) {
        std::array<decltype(a), 64> data;
        for (size_t i = 0; i < data.size(); ++i) data[i] = (i / 8 % 2 == 0) ? a : b;
        return data;
      };
      upload(sampled.scene.Get(), stripes(0x3c00340038003000ull, 0x3c003a0030003800ull));
      upload(sampled.ui.Get(), stripes(0x80104020u, 0x40301020u));
      upload(h.Get(), stripes(rgb10(180, 441, 295), rgb10(441, 180, 539)));
      upload(b.Get(), stripes(rgb10(181, 377, 213), rgb10(394, 162, 488)));
      renderer::Measurement measurement;
      Check(!measurement.Qualify(gpu.device.Get(), gpu.list.Get(), h.Get(), b.Get(), &sampled)
                && measurement.rows && !measurement.Qualify(gpu.device.Get(), gpu.list.Get(), h.Get(), b.Get(), &sampled),
            "a pending calibration never counts as a completed match");
      gpu.Submit();
      const auto proof = measurement.Measure();
      Check(proof.gamma == 2.4f && proof.straight == 1.f && proof.bt709 == 0.f && std::abs(proof.white - 240.f) < 2.f,
            "the four captured surfaces identify the straight RGBA8 transform");
      native::ReleaseCom(measurement.rows);
    }

    auto h = gpu.Texture(kWidth, 1, kPq, NATIVE_INPUT_STATE);
    auto b = gpu.Texture(kWidth, 1, kPq, NATIVE_INPUT_STATE);
    fg::FrameInput input{.backbuffer = b.Get(), .hudless = h.Get(), .backbuffer_state = NATIVE_INPUT_STATE, .hudless_state = NATIVE_INPUT_STATE, .color_width = kWidth, .color_height = 1};
    service::Stream stream;
    stream.device = gpu.device.Get();
    stream.native = true;
    auto* slot = &stream.slots.front();
    Check(service::PrepareSurfaces(&stream, slot, input, false, false, nullptr, true), "HDR private color allocation");
    native::native_renderer::Snapshot snapshot;
    snapshot.profile = {2.2f, 203.f, 1.f, 0.f};
    snapshot.scene = gpu.Texture(kWidth, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, NATIVE_INPUT_STATE);
    snapshot.ui = gpu.Texture(kWidth, 1, DXGI_FORMAT_B8G8R8A8_UNORM, NATIVE_INPUT_STATE);
    Check(!service::PrepareNativeColorInputs(&stream, slot, input, &snapshot), "reject expired renderer snapshot");
    snapshot.current = true;
    Check(service::PrepareNativeColorInputs(&stream, slot, input, &snapshot), "prepare renderer HDR composition");

    // FP16 gray 0.5 -> 0.75 and a highlight 2 -> 0.8. The latter is
    // clamped behind the original UI. The measured transmission should
    // reproduce the edited light as soon as it falls below white.
    constexpr uint64_t kGray = 0x3c00380038003800ull, kBright = 0x3c00400040004000ull;
    // A neutral 1/32 scene with two edits. Only the first can remove
    // a negative green residual and still encode the edited HDR10 color.
    constexpr uint64_t kDark = 0x3c00280028002800ull;
    upload(snapshot.scene.Get(), std::array{kGray, kGray, kGray, kBright, kDark, kDark, kGray});
    upload(snapshot.ui.Get(), std::array{0u, 0xffcc6633u, 0x80402010u, 0x80404040u, 0x80282828u, 0x80282828u, 0x80402010u});
    const auto gray = rgb10(438, 438, 438);
    const auto edited = rgb10(527, 527, 527);
    const auto dark = rgb10(64, 64, 64);
    upload(h.Get(), std::array{gray, gray, gray, rgb10(761, 761, 761), dark, dark, gray});
    upload(slot->color[1], std::array{edited, edited, edited, rgb10(542, 542, 542), rgb10(168, 74, 60), rgb10(160, 48, 115), gray});
    const std::array back{rgb10(438, 438, 438, 0), rgb10(506, 412, 304, 1), rgb10(419, 384, 350, 2),
                          rgb10(527, 527, 527, 3), rgb10(242, 242, 242, 1), rgb10(242, 242, 242, 2), rgb10(419, 384, 350, 3)};
    upload(b.Get(), back);
    service::RecordNativeColorInputs(&stream, slot, gpu.list.Get(), input, &snapshot);
    auto transfer = gpu.CreateTextureTransfer(slot->color[0]);
    gpu.Transition(slot->color[0], NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(slot->color[0], transfer);
    gpu.Transition(slot->color[0], D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
    gpu.Submit();
    const auto bytes = gpu.ReadTexture(transfer);
    std::array<uint32_t, kWidth> result{};
    Check(bytes.size() == sizeof(result) && !slot->color_inputs_prepared, "preserve the original SDK binding route");
    std::memcpy(result.data(), bytes.data(), sizeof(result));
    Check(result[0] == rgb10(527, 527, 527, 0) && result[1] == back[1] && result.back() == back.back(),
          "clear HUD uses edited H, opaque HUD and unchanged scene preserve the exact B codes");
    const std::array expected{rgb10(470, 442, 414), rgb10(495, 495, 495), rgb10(265, 233, 239), rgb10(260, 220, 253)};
    for (size_t i = 0; i < expected.size(); ++i) {
      Check(result[i + 2] >> 30 == back[i + 2] >> 30, "preserve B alpha under translucent HUD");
      for (auto shift : {0, 10, 20}) {
        const int channel = (result[i + 2] >> shift) & 1023u;
        const int reference = (expected[i] >> shift) & 1023u;
        Check(std::abs(channel - reference) <= 1, "translucent HUD, highlights and signed colors match the reference");
      }
    }
    native::ReleaseCom(slot->color_heap);
    native::ReleaseCom(slot->original_backbuffer);
    for (auto& texture : slot->color) native::ReleaseCom(texture);
    native::ReleaseCom(stream.renderer_pipeline);
    native::ReleaseCodecPipeline();
    std::cout << "NR_RELEASE_PARITY native-present-renderer-color-reuse native-renderer-sources"
                 " reflective-bindings=checked calibration=measured mismatched-colors=refused pending=bounded mrt=revoked"
                 " nested-reset=one slot-rewrite=refused unrelated-write=accepted late-write=revoked"
                 " clear=edited-H opaque=original-B translucent=HDR10 alpha=preserved\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL native renderer source: " << error.what() << '\n';
    return 1;
  }
}
}  // namespace native_renderer_source_cases
