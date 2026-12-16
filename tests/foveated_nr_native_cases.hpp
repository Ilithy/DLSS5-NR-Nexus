/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

#include "foveated_nr_gpu.hpp"

namespace foveated_nr_native_cases {
using namespace foveated_nr_gpu;
using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;
namespace addon = renodx::addons::dlss5::internal;
namespace serial = renodx::addons::dlss5::ngx_serial;
namespace submission = renodx::addons::dlss5::submission;
using Json = nlohmann::json;
using Rgba = std::array<uint16_t, 4>;
using Motion = std::array<uint16_t, 2>;
constexpr auto RGBA = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr auto DEPTH = DXGI_FORMAT_R32_FLOAT;
constexpr auto MOTION = DXGI_FORMAT_R16G16_FLOAT;
constexpr auto READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto UAV = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto COPY_IN = D3D12_RESOURCE_STATE_COPY_DEST;
constexpr auto COPY_OUT = D3D12_RESOURCE_STATE_COPY_SOURCE;
constexpr uint32_t MODEL = 2;
constexpr uint32_t FLAGS = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
constexpr uint8_t HDR_PROXY = 1;
constexpr UINT WARMUP = 4, FRAMES = 24;

struct GpuMarks {
  UINT capacity;
  ComPtr<ID3D12QueryHeap> heap;
  ComPtr<ID3D12Resource> buffer;
  uint64_t frequency;

  GpuMarks(Gpu& gpu, UINT marks) : capacity(marks), buffer(gpu.Buffer(capacity * sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK)),
                                  frequency(d3d12_test::TimestampFrequency(gpu.queue.Get())) {
    const D3D12_QUERY_HEAP_DESC desc{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = capacity};
    Check(SUCCEEDED(gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap))), "foveated timestamp heap");
  }

  void Mark(Gpu& gpu, UINT index) const {
    Check(index < capacity, "foveated timestamp index");
    gpu.list->EndQuery(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index);
  }
  void Resolve(Gpu& gpu, UINT count) const {
    Check(count <= capacity, "foveated timestamp count");
    gpu.Retain(heap.Get());
    gpu.Retain(buffer.Get());
    gpu.list->ResolveQueryData(heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, count, buffer.Get(), 0);
  }

  std::vector<uint64_t> Read(UINT count) const {
    std::vector<uint64_t> ticks(count);
    uint64_t* mapped = nullptr;
    const D3D12_RANGE read{0, sizeof(uint64_t) * count}, written{0, 0};
    Check(SUCCEEDED(buffer->Map(0, &read, reinterpret_cast<void**>(&mapped))), "foveated timestamp readback");
    std::memcpy(ticks.data(), mapped, read.End);
    buffer->Unmap(0, &written);
    Check(ticks[0] != 0 && std::is_sorted(ticks.begin(), ticks.end()), "foveated queue timestamps are ordered");
    return ticks;
  }

  double Ms(const std::vector<uint64_t>& ticks, size_t a, size_t b) const { return (ticks[b] - ticks[a]) * 1000.0 / frequency; }

  Json FourArmRead() const {
    const auto ticks = Read(5);
    return {{"ticks", ticks}, {"frequency_hz", frequency}, {"pack_and_guides_ms", Ms(ticks, 0, 1)},
        {"evaluate_ms", Ms(ticks, 1, 2)}, {"resolve_ms", Ms(ticks, 2, 3)}, {"writeback_ms", Ms(ticks, 3, 4)},
        {"total_ms", Ms(ticks, 0, 4)}};
  }
};

inline void Submit(Gpu& gpu) {
  gpu.Submit();
  Check(gpu.fence->GetCompletedValue() == gpu.serial && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
        "foveated native healthy fence");
}

template<class Pixel>
void Upload(Gpu& gpu, ID3D12Resource* resource, d3d12_test::TextureTransfer& transfer,
            const std::vector<Pixel>& pixels, D3D12_RESOURCE_STATES initial = READ,
            D3D12_RESOURCE_STATES result = READ) {
  gpu.Transition(resource, initial, COPY_IN);
  gpu.UploadTexture(resource, transfer, reinterpret_cast<const uint8_t*>(pixels.data()),
                    pixels.size() * sizeof(Pixel), transfer.row_bytes);
  gpu.Transition(resource, COPY_IN, result);
}

struct Trajectory {
  std::array<float, 2> camera{}, object{}, jitter{};
  bool cut = false;
  float exposure = 1.0f;
};

inline Trajectory Pose(UINT frame, bool jitter) {
  if (jitter) {
    return {.jitter = {frame % 2 == 0 ? .375f : -.375f, frame % 2 == 0 ? -.25f : .25f}};
  }
  const float t = static_cast<float>(frame);
  if (frame < 4) return {};
  return {.camera = {t < 10.f ? (t - 3.f) * 2.f : (t - 9.f) * 17.f + 12.f,
                     t < 10.f ? (t - 3.f) * -1.f : (t - 9.f) * 4.f - 6.f},
      .object = {(t - 3.f) * 14.f, (t - 3.f) * -3.f}, .cut = frame >= 20,
      .exposure = (frame == 17 ? 1.40f : 1.0f)};
}

struct Source {
  UINT width, height;
  ComPtr<ID3D12Resource> color, depth, motion, target;
  d3d12_test::TextureTransfer color_upload, depth_upload, motion_upload, readback;
  std::vector<Rgba> colors;
  std::vector<float> depths;
  std::vector<Motion> vectors;
  Trajectory now{}, prev{};
  bool new_scene = false;

  Source(Gpu& gpu, UINT w, UINT h) : width(w), height(h), color(gpu.Texture(w, h, RGBA, READ)),
      depth(gpu.Texture(w, h, DEPTH, READ)), motion(gpu.Texture(w, h, MOTION, READ)),
      target(gpu.Texture(w, h, RGBA, COPY_IN)), color_upload(gpu.CreateTextureTransfer(color.Get())),
      depth_upload(gpu.CreateTextureTransfer(depth.Get())), motion_upload(gpu.CreateTextureTransfer(motion.Get())),
      readback(gpu.CreateTextureTransfer(target.Get())), colors(static_cast<size_t>(w) * h), depths(colors.size()),
      vectors(colors.size()) {}

  void Prepare(Gpu& gpu, UINT frame, bool jitter, bool stationary = false, bool mixed_frequencies = false) {
    now = stationary ? Trajectory{} : Pose(frame, jitter);
    prev = stationary ? Trajectory{} : Pose(frame == 0 ? 0 : frame - 1, jitter);
    new_scene = frame == 0 || now.cut != prev.cut;
    const Motion foreground{XMConvertFloatToHalf(prev.object[0] - now.object[0]), XMConvertFloatToHalf(prev.object[1] - now.object[1])};
    const Motion background{XMConvertFloatToHalf(prev.camera[0] - now.camera[0]), XMConvertFloatToHalf(prev.camera[1] - now.camera[1])};
    for (UINT y = 0; y < height; ++y) {
      for (UINT x = 0; x < width; ++x) {
        const float u = (x + now.jitter[0] - now.camera[0]) / width;
        const float v = (y + now.jitter[1] - now.camera[1]) / height;
        const float ox = (x + now.jitter[0] - now.object[0]) / width - .43f;
        const float oy = (y + now.jitter[1] - now.object[1]) / height - .42f;
        const bool front = ox * ox + oy * oy * .68f < .012f;
        const float lines = mixed_frequencies ? .5f + .25f * std::sin(u * 476.f + v * 178.f) + .25f * std::cos(u * 1301.f - v * 405.f)
                                              : .5f + .5f * std::cos(u * 1062.f + v * 321.f);
        const float low = mixed_frequencies ? .5f + .5f * std::cos(u * 32.f + v * 15.f) * std::sin(v * 41.f)
                                            : .5f + .5f * std::cos(u * 39.f) * std::cos(v * 47.f);
        const float detail = (front ? (mixed_frequencies ? .5f + .25f * std::cos(ox * 1026.f + oy * 203.f) + .25f * std::sin(oy * 553.f)
                                                          : .5f + .5f * std::sin(ox * 713.f) * std::cos(oy * 192.f))
                                    : lines);
        const float energy = (front ? .20f : .10f) + .26f * low + .17f * detail;
        const size_t i = static_cast<size_t>(y) * width + x;
        colors[i] = {XMConvertFloatToHalf(energy * now.exposure * (now.cut ? .50f : 1.f)),
            XMConvertFloatToHalf(energy * now.exposure * (front ? .82f : .89f)),
            XMConvertFloatToHalf(energy * now.exposure * (now.cut ? 1.12f : .71f)),
            XMConvertFloatToHalf(.31f + .56f * y / height)};
        depths[i] = (front ? .23f : .72f);
        vectors[i] = (front ? foreground : background);
      }
    }
    Upload(gpu, color.Get(), color_upload, colors);
    Upload(gpu, depth.Get(), depth_upload, depths);
    Upload(gpu, motion.Get(), motion_upload, vectors);
    Submit(gpu);  // Source producer precedes all measured service intervals.
  }
};

struct Arm {
  const char* name;
  Constants parameters{};
  addon::FeatureState feature{};
  ComPtr<ID3D12Resource> proxy, neural, depth, motion, final;
  Binding pack{}, resolve{};

  void Create(Gpu& gpu, Source& source, const ComPtr<ID3D12Resource>& composition = {},
              const ComPtr<ID3D12Resource>& underlay = {}) {
    auto& slot = feature.slots[0];
    const auto w = parameters.work_size[0], h = parameters.work_size[1];
    proxy = MakeUav(gpu, w, h, RGBA);
    neural = MakeUav(gpu, w, h, RGBA);
    depth = MakeUav(gpu, w, h, DEPTH);
    motion = MakeUav(gpu, w, h, MOTION);
    final = (composition != nullptr ? composition : MakeUav(gpu, source.width, source.height, RGBA));
    pack.inputs = {source.color, source.depth, source.motion};
    pack.outputs = {proxy, depth, motion};
    pack.Create(gpu);
    resolve.inputs = {source.color, nullptr, nullptr, proxy, neural, underlay};
    resolve.outputs = {final};
    resolve.Create(gpu);
    {
      const serial::PresentTurn turn(true);
      Check(turn.owns(), "foveated create owns native turn");
      const renodx::addons::dlss5::DirectCallScope direct;
      Check(NVSDK_NGX_SUCCEED(addon::core_allocate_parameters(&slot.parameters)) && slot.parameters != nullptr,
            "foveated feature parameters");
      addon::SetNrCreateParameters(slot.parameters, w, h, w, h, FLAGS, HDR_PROXY != 0, MODEL);
      const auto result = addon::core_create_feature(gpu.list.Get(), addon::kFeatureDlssNr, slot.parameters, &slot.handle);
      Check(NVSDK_NGX_SUCCEED(result) && slot.handle != nullptr, "foveated native feature creation");
      submission::TrackUse(gpu.list.Get(), slot.handle);
    }
    Submit(gpu);
    feature.create_flags = FLAGS;
    slot.nr_preset = MODEL;
    slot.nr_hdr_mode = HDR_PROXY;
    slot.pending_reset = true;
    slot.pending_reset_reasons = addon::kResetCreated;
  }

  void Release() {
    auto& slot = feature.slots[0];
    const serial::PresentTurn turn(true);
    Check(turn.owns() && submission::ResourceReleasable(slot.handle), "foveated release after native fence");
    const renodx::addons::dlss5::DirectCallScope direct;
    if (slot.handle != nullptr) {
      Check(NVSDK_NGX_SUCCEED(addon::core_release_feature(slot.handle)), "foveated native feature release");
      slot.handle = nullptr;
    }
    if (slot.parameters != nullptr) {
      Check(NVSDK_NGX_SUCCEED(addon::core_destroy_parameters(slot.parameters)), "foveated feature parameters release");
      slot.parameters = nullptr;
    }
  }

  NVSDK_NGX_Result RecordLayer(Gpu& gpu, Pipeline& pipeline, const Source& source, const GpuMarks& marks, UINT mark) {
    for (size_t i = 0; i < 2; ++i) {
      parameters.temporal_jitter_delta[i] = (source.now.jitter[i] - source.prev.jitter[i]) * parameters.motion_to_uv[i];
    }
    marks.Mark(gpu, mark);
    pipeline.Dispatch(gpu, pack, parameters, false);
    for (const auto& resource : {proxy, depth, motion}) gpu.Transition(resource.Get(), UAV, READ);
    auto& slot = feature.slots[0];
    const UINT w = parameters.work_size[0], h = parameters.work_size[1];
    addon::FinalResources resources{.proxy = proxy.Get(), .nr_output = neural.Get(), .hdr_mode = HDR_PROXY};
    const addon::EvaluationContract input{.motion = motion.Get(), .depth = depth.Get(), .input_width = w, .input_height = h,
        .output_width = w, .output_height = h, .motion_width = w, .motion_height = h, .depth_width = w, .depth_height = h,
        .create_flags = FLAGS, .motion_scale_x = 1.f, .motion_scale_y = 1.f, .has_jitter = true, .frame_reset = source.new_scene ? 1 : 0};
    const auto result = [&] {
      const serial::PresentTurn turn(true);
      Check(turn.owns(), "foveated evaluate owns native turn");
      const renodx::addons::dlss5::DirectCallScope direct;
      addon::SetEvaluationParameters(feature, slot, 0, addon::history_reset_epoch.load(), resources, input, w, h, w, h);
      submission::TrackUse(gpu.list.Get(), slot.handle);
      marks.Mark(gpu, mark + 1);
      const auto evaluated = addon::core_evaluate_feature(gpu.list.Get(), slot.handle, slot.parameters, nullptr);
      marks.Mark(gpu, mark + 2);
      return evaluated;
    }();
    gpu.Transition(neural.Get(), UAV, READ);
    pipeline.Dispatch(gpu, resolve, parameters, true);
    for (const auto& resource : {proxy, depth, motion, neural}) gpu.Transition(resource.Get(), READ, UAV);
    marks.Mark(gpu, mark + 3);
    return result;
  }

  NVSDK_NGX_Result Record(Gpu& gpu, Pipeline& pipeline, const Source& source, const GpuMarks& marks) {
    const auto result = RecordLayer(gpu, pipeline, source, marks, 0);
    gpu.Transition(final.Get(), UAV, COPY_OUT);
    gpu.Retain(source.target.Get());
    gpu.list->CopyResource(source.target.Get(), final.Get());
    gpu.Transition(final.Get(), COPY_OUT, UAV);
    marks.Mark(gpu, 4);
    marks.Resolve(gpu, 5);
    return result;
  }
};

inline Json Vram(IDXGIAdapter3* adapter) {
  DXGI_QUERY_VIDEO_MEMORY_INFO local{};
  Check(SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)), "foveated local VRAM query");
  return {{"process_local_usage_bytes", local.CurrentUsage}, {"budget_bytes", local.Budget}};
}

inline Rgba Pixel(const std::vector<uint8_t>& bytes, size_t i) {
  Rgba value{};
  std::memcpy(&value, bytes.data() + i * sizeof(Rgba), sizeof(Rgba));
  return value;
}

inline float Luma(const Rgba& value) {
  return .2126f * XMConvertHalfToFloat(value[0]) + .7152f * XMConvertHalfToFloat(value[1]) + .0722f * XMConvertHalfToFloat(value[2]);
}

struct RegionError {
  size_t samples = 0, temporal_samples = 0, disoccluded = 0;
  double luma_squared = 0.0, temporal_squared = 0.0, disoccluded_squared = 0.0;
  float max_abs = 0.0f;

  Json Finish() const {
    return {{"spatial_samples", samples}, {"luma_rmse", std::sqrt(luma_squared / std::max<size_t>(samples, 1))},
        {"max_luma_abs", max_abs}, {"temporal_samples", temporal_samples},
        {"paired_motion_residual_rmse", std::sqrt(temporal_squared / std::max<size_t>(temporal_samples, 1))},
        {"disoccluded_samples", disoccluded}, {"disoccluded_luma_rmse", std::sqrt(disoccluded_squared / std::max<size_t>(disoccluded, 1))}};
  }
};

inline Json Compare(const Source& source, const std::vector<uint8_t>& reference, const std::vector<uint8_t>& candidate,
                    std::vector<float>& current_error, const std::vector<float>& previous_error,
                    const std::vector<float>& previous_depth, const Constants& layout) {
  std::array<RegionError, 4> bands{};
  size_t alpha_changed = 0, outside_edits = 0;
  for (UINT y = 0; y < source.height; ++y) {
    for (UINT x = 0; x < source.width; ++x) {
      const size_t i = static_cast<size_t>(y) * source.width + x;
      const auto a = Pixel(reference, i), b = Pixel(candidate, i);
      const float delta = Luma(b) - Luma(a);
      current_error[i] = delta;
      alpha_changed += b[3] != source.colors[i][3];
      const float u = (x + .5f) / source.width, v = (y + .5f) / source.height;
      const float edge = std::min({u - layout.now_x.support_begin, layout.now_x.support_end - u,
                                  v - layout.now_y.support_begin, layout.now_y.support_end - v});
      outside_edits += edge < 0.f && b != source.colors[i];
      if ((x % 4 != 0) || (y % 4 != 0)) continue;
      const bool center = std::abs(u - .56f) < .15f && std::abs(v - .43f) < .12f;
      const bool ring = std::abs(edge) < .045f;
      const auto px = static_cast<int>(std::round(x + XMConvertHalfToFloat(source.vectors[i][0]) + source.now.jitter[0] - source.prev.jitter[0]));
      const auto py = static_cast<int>(std::round(y + XMConvertHalfToFloat(source.vectors[i][1]) + source.now.jitter[1] - source.prev.jitter[1]));
      const bool has_prev = !source.new_scene && !previous_depth.empty();
      const bool in_bounds = px >= 0 && py >= 0 && px < static_cast<int>(source.width) && py < static_cast<int>(source.height);
      const size_t before = in_bounds ? static_cast<size_t>(py) * source.width + px : 0;
      const bool matched = has_prev && in_bounds && previous_depth[before] == source.depths[i];
      const double dt = matched ? delta - previous_error[before] : 0.0;
      const auto record = [&](RegionError& band) {
        ++band.samples;
        band.luma_squared += delta * delta;
        band.max_abs = std::max(band.max_abs, std::abs(delta));
        if (matched) { ++band.temporal_samples; band.temporal_squared += dt * dt; }
        if (has_prev && !matched) { ++band.disoccluded; band.disoccluded_squared += delta * delta; }
      };
      record(bands[0]);
      record(bands[center ? 1 : 2]);
      if (ring) record(bands[3]);
    }
  }
  Check(alpha_changed == 0 && outside_edits == 0, "foveated alpha and crop exterior preserve source bits");
  return {{"full", bands[0].Finish()}, {"target", bands[1].Finish()}, {"periphery", bands[2].Finish()},
      {"support_boundary", bands[3].Finish()}, {"alpha_changed", alpha_changed}, {"outside_edits", outside_edits}};
}

inline int Run(const char* project_id_path, const char* shader_path) {
  constexpr UINT W = 1920, H = 1080;
  Json report{{"schema", "nr-nexus-foveated-native/1"}, {"status", "Running"}, {"evidence", "NATIVE_GPU+NATIVE_NGX"},
      {"scope", "single color and model pass, synthetic DX12 Upscaled stage source, unit SDR codec, Mask off"},
      {"scope_limits", "no game hook, physical display, HDR output, runtime internal pixels, model identity or DRAM counters"},
      {"writeback", "compact pack through full delivery CopyResource; source upload, fence wait and readback outside GPU interval"},
      {"model_requested", MODEL}, {"create_flags_from_test", FLAGS}, {"use_hdr_model_contract", HDR_PROXY != 0},
      {"motion", "current to previous packed pixels; both source axes; jitter added exactly once to MV; model jitter pair explicitly zero"},
      {"source_size", {W, H}}, {"spatial_sample_stride_xy", 4}, {"temporal_reference", "nearest previous pixel; reject depth change and bounds"},
      {"layout", Json::array()}, {"runs", Json::array()}};
  const auto save = [&] {
    std::ofstream file("foveated-nr-native.json", std::ios::binary | std::ios::trunc);
    file << report.dump(2) << '\n';
    file.close();
    Check(!file.fail(), "foveated native evidence saved");
  };
  try {
    Gpu gpu(true, W, H);
    nr_edit_reuse_present_native_cases::Runtime runtime(gpu, project_id_path);
    report["nr_runtime"] = {{"file_version", addon::direct_runtime_requirements.file_version}, {"sha256", addon::direct_runtime_sha256}};
    const auto sr = renodx::addons::dlss5::sr::PreferredRuntimePath(addon::AddonDirectory());
    report["sr_runtime"] = {{"file_version", addon::ReadNrRuntimeRequirements(sr, gpu.device.Get()).file_version},
                            {"sha256", addon::ComputeRuntimeSha256(sr)}, {"role", "borrowed Core setup; no SR Evaluate in the measured service"}};
    ComPtr<IDXGIAdapter3> adapter;
    Check(SUCCEEDED(gpu.factory->EnumAdapterByLuid(gpu.device->GetAdapterLuid(), IID_PPV_ARGS(&adapter))), "foveated physical adapter");
    DXGI_ADAPTER_DESC desc{};
    LARGE_INTEGER driver{};
    Check(SUCCEEDED(adapter->GetDesc(&desc)) && SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)),
          "foveated physical GPU driver identity");
    report["adapter"] = {{"device", std::filesystem::path(desc.Description).string()}, {"driver_raw", driver.QuadPart}};
    report["process_before_surfaces"] = Vram(adapter.Get());
    addon::stack_passes = 1;
    addon::control_mask_enabled = false;
    addon::look_mode = false;
    addon::use_auto_mask = false;
    const auto uniform = layout::MakeAxis(.5f, .15f, .11f, 1.f);
    const auto x = layout::MakeAxis(.56f, .15f, .11f, .49f), y = layout::MakeAxis(.43f, .12f, .11f, .52f);
    const auto crop_x = layout::MakeAxis(.56f, .15f, .11f, 1.f, .21f, .91f), crop_y = layout::MakeAxis(.43f, .12f, .11f, 1.f, .08f, .78f);
    Constants base{.color_view = {0, 0, W, H}, .depth_view = {0, 0, W, H}, .motion_view = {0, 0, W, H},
        .work_size = {W, H}, .motion_to_uv = {1.0f / W, 1.0f / H}, .now_x = uniform, .now_y = uniform, .prev_x = uniform, .prev_y = uniform};
    Source source(gpu, W, H);
    Pipeline pipeline(gpu, std::filesystem::path(shader_path));
    GpuMarks marks(gpu, 5);
    std::array<Arm, 5> arms{{{"full", base}, {"full_aa", base}, {"uniform", base}, {"nonuniform", base}, {"crop_feather", base}}};
    for (const auto i : {2u, 3u, 4u}) arms[i].parameters.work_size = {1344, 756};
    auto& warped = arms[3].parameters;
    warped.now_x = warped.prev_x = x;
    warped.now_y = warped.prev_y = y;
    auto& crop = arms[4].parameters;
    crop.now_x = crop.prev_x = crop_x;
    crop.now_y = crop.prev_y = crop_y;
    crop.feather_uv = {.035f, .035f};
    try {
      for (auto& arm : arms) {
        const auto begin = addon::SteadyNowNs();
        arm.Create(gpu, source);
        const auto& c = arm.parameters;
        const uint64_t pixels = static_cast<uint64_t>(c.work_size[0]) * c.work_size[1];
        report["layout"].push_back({{"arm", arm.name}, {"actual_work_size", c.work_size}, {"submitted_pixels", pixels},
            {"geometry", {c.now_x.support_begin, c.now_y.support_begin, c.now_x.support_end, c.now_y.support_end}},
            {"known_proxy_guide_neural_final_texture_bytes", pixels * 24 + static_cast<uint64_t>(W) * H * 8},
            {"create_and_gpu_complete_cpu_ms", (addon::SteadyNowNs() - begin) / 1e6}, {"create_fence", gpu.serial}});
      }
      report["process_all_features_warmup_initial"] = Vram(adapter.Get());
      for (const bool jitter : {false, true}) {
        std::array<std::vector<float>, arms.size()> previous_error, current_error;
        for (auto& values : current_error) values.resize(static_cast<size_t>(W) * H);
        std::vector<float> previous_depth;
        auto& run = report["runs"].emplace_back(Json{{"condition", jitter ? "static_alternating_xy_jitter" : "zero_jitter_motion_occlusion_cut"},
            {"warmup", WARMUP}, {"frames", Json::array()}});
        for (UINT frame = 0; frame < FRAMES; ++frame) {
          source.Prepare(gpu, frame, jitter);
          std::array<std::vector<uint8_t>, arms.size()> outputs;
          Json row{{"frame", frame}, {"warmup", frame < WARMUP}, {"jitter", source.now.jitter}, {"camera", source.now.camera},
              {"foreground", source.now.object}, {"reset", source.new_scene}, {"exposure", source.now.exposure}, {"arms", Json::object()}};
          for (size_t order = 0; order < arms.size(); ++order) {
            const size_t index = (order + frame) % arms.size();
            auto& arm = arms[index];
            const auto result = arm.Record(gpu, pipeline, source, marks);
            const auto submit_start = addon::SteadyNowNs();
            Submit(gpu);
            const bool accepted = NVSDK_NGX_SUCCEED(result);
            auto entry = marks.FourArmRead();
            entry.update({{"order", order}, {"requested", 1}, {"emitted", 1}, {"accepted", accepted ? 1 : 0},
                {"completed", accepted ? 1 : 0}, {"api_result", static_cast<uint32_t>(result)},
                {"fence", gpu.serial}, {"cpu_submit_to_fence_ms", (addon::SteadyNowNs() - submit_start) / 1e6},
                {"model_reset", arm.feature.slots[0].model_reset}});
            row["arms"][arm.name] = std::move(entry);
            if (!accepted) { run["frames"].push_back(row); Check(false, "foveated native Evaluate failed"); }
            gpu.Transition(source.target.Get(), COPY_IN, COPY_OUT);
            gpu.RecordTextureReadback(source.target.Get(), source.readback);
            gpu.Transition(source.target.Get(), COPY_OUT, COPY_IN);
            Submit(gpu);
            outputs[index] = gpu.ReadTexture(source.readback);
          }
          for (size_t i = 0; i < arms.size(); ++i) {
            row["arms"][arms[i].name]["quality"] = Compare(source, outputs[0], outputs[i], current_error[i], previous_error[i], previous_depth, arms[i].parameters);
            current_error[i].swap(previous_error[i]);
            current_error[i].resize(static_cast<size_t>(W) * H);
          }
          row["original_quality"] = Compare(source, outputs[0], std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(source.colors.data()),
              reinterpret_cast<const uint8_t*>(source.colors.data() + source.colors.size())), current_error[0], previous_error[0], {}, base);
          previous_depth = source.depths;
          run["frames"].push_back(std::move(row));
        }
        save();
      }
      report["process_steady_all_arms"] = Vram(adapter.Get());
      for (auto& arm : arms) arm.Release();
      runtime.Shutdown();
    } catch (...) {
      if (!gpu.submission_pending && SUCCEEDED(gpu.device->GetDeviceRemovedReason())) {
        gpu.list->Close();
        submission::OnCommandListReset(gpu.list.Get());
        submission::PruneCompletedGenerations();
        for (auto& arm : arms) arm.Release();
        if (runtime.sr_parameters != nullptr) runtime.Shutdown();
      }
      throw;
    }
    report["clean_gpu_and_sdk_release"] = true;
    report["status"] = "Measured";
    save();
    std::cout << "PASS foveated native evidence=NATIVE_GPU+NATIVE_NGX conditions=2 layouts=4 aa=1 frames=" << FRAMES << '\n';
    return 0;
  } catch (const std::exception& error) {
    report["status"] = "Failed";
    report["failure"] = error.what();
    save();
    std::cerr << "FAIL foveated native " << error.what() << '\n';
    return 1;
  }
}
}  // namespace foveated_nr_native_cases
