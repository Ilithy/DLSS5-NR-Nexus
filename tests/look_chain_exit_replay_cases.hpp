/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#if defined(NR_NEXUS_TEST_NATIVE_NGX) && defined(NR_NEXUS_TEST_LOOK_CHAIN_CLOCK)

#include <charconv>

namespace look_chain_exit_replay_cases {
namespace addon = renodx::addons::dlss5;
namespace fs = std::filesystem;
using Json = nlohmann::json;

struct Plane {
  fs::path path;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_FORMAT footprint_format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0, height = 0, row_bytes = 0;
};

struct Frame {
  std::array<Plane, 4> planes;
  std::array<uint32_t, 4> color_rect{}, motion_rect{}, depth_rect{};
  uint64_t sequence = 0, source = 0, source_generation = 0, output = 0, output_epoch = 0;
  uint64_t recording = 0, recording_generation = 0;
  int64_t source_ns = 0;
  uint32_t in_width = 0, in_height = 0, out_width = 0, out_height = 0, flags = 0, encoding = 0, feed = 0;
  float scale_x = 0, scale_y = 0, jitter_x = 0, jitter_y = 0;
  float pre_exposure = 1, exposure_scale = 1, reference_white_nits = 0, codec_divisor = 0;
  bool has_jitter = false, reset = false;
  addon::screenshot::UpscaledReplayHdrPolicy hdr;
  fs::path metadata;
};

template <typename T>
T Number(std::string_view value) {
  T result{};
  const auto parse = std::from_chars(value.data(), value.data() + value.size(), result);
  Check(parse.ec == std::errc{} && parse.ptr == value.data() + value.size(), "invalid replay metadata number");
  if constexpr (std::is_floating_point_v<T>) {
    Check(std::isfinite(result), "nonfinite replay metadata");
  }
  return result;
}

std::vector<Frame> Read(const fs::path& input) {
  Check(input.is_absolute() && input.root_name() == L"D:" && fs::is_directory(input),
        "replay input is an existing D: directory");
  const auto directory = fs::canonical(input);
  Check(directory.root_name() == L"D:", "resolved input remains on D:");
  std::vector<Frame> frames;
  size_t metadata_count = 0;
  for (const auto& file : fs::directory_iterator(directory)) {
    const auto name = file.path().filename().string();
    metadata_count += name.starts_with("frame-") && name.ends_with(".meta");
  }
  Check(metadata_count >= 24 && metadata_count <= 48, "replay needs a complete 24–48 frame capture");
  for (size_t index = 0; index < metadata_count; ++index) {
    const auto prefix = "frame-" + std::to_string(index);
    Frame f;
    f.metadata = directory / (prefix + ".meta");
    Check(fs::is_regular_file(f.metadata) && fs::canonical(f.metadata).parent_path() == directory
        && fs::file_size(f.metadata) < 16384, "replay metadata path and size");
    std::ifstream meta(f.metadata);
    std::map<std::string, std::string> fields;
    std::string line;
    while (std::getline(meta, line)) {
      const auto split = line.find('=');
      Check(split != std::string::npos && split != 0 && fields.emplace(line.substr(0, split), line.substr(split + 1)).second,
            "malformed or repeated field in replay metadata");
    }
    Check(meta.eof() && fields.at("schema") == "nr-nexus-upscaled-replay-v1"
        && Number<size_t>(fields.at("index")) == index
        && Number<size_t>(fields.at("frames_requested")) == metadata_count
        && fields.at("complete") == "1", "incomplete replay metadata or failed partial burst");
    const auto u32 = [&fields](const char* key) { return Number<uint32_t>(fields.at(key)); };
    const auto u64 = [&fields](const char* key) { return Number<uint64_t>(fields.at(key)); };
    const auto scalar = [&fields](const char* key) { return Number<float>(fields.at(key)); };
    const auto boolean = [&fields](const char* key) {
      const auto& value = fields.at(key);
      Check(value == "0" || value == "1", "invalid replay metadata boolean");
      return value == "1";
    };
    const auto rect = [&fields](const char* key) {
      std::array<uint32_t, 4> value{};
      std::string_view text = fields.at(key);
      for (size_t i = 0; i != value.size(); ++i) {
        const auto end = text.find(',');
        Check((i == value.size() - 1) == (end == text.npos), "invalid replay rectangle");
        value[i] = Number<uint32_t>(text.substr(0, end));
        if (end != text.npos) text.remove_prefix(end + 1);
      }
      return value;
    };
    f.sequence = u64("sequence");
    f.source = u64("source");
    f.source_generation = u64("source_generation");
    f.output = u64("output");
    f.output_epoch = u64("output_epoch");
    f.recording = u64("recording");
    f.recording_generation = u64("recording_generation");
    f.source_ns = Number<int64_t>(fields.at("source_ns"));
    f.in_width = u32("input_width");
    f.in_height = u32("input_height");
    f.out_width = u32("output_width");
    f.out_height = u32("output_height");
    f.flags = u32("create_flags");
    f.encoding = u32("encoding");
    f.feed = u32("feed");
    f.scale_x = scalar("motion_scale_x");
    f.scale_y = scalar("motion_scale_y");
    f.jitter_x = scalar("jitter_x");
    f.jitter_y = scalar("jitter_y");
    f.has_jitter = boolean("has_jitter");
    f.reset = boolean("reset");
    f.pre_exposure = scalar("pre_exposure");
    f.exposure_scale = scalar("exposure_scale");
    f.reference_white_nits = scalar("reference_white_nits");
    f.codec_divisor = scalar("codec_divisor");
    if (f.encoding == 1) {
      f.hdr = {
          .source_unit_nits = scalar("source_unit_nits"),
          .model_divisor = scalar("hdr_model_divisor"),
          .paper_white_scale = scalar("hdr_paper_white_scale"),
          .proxy_anchor_nits = scalar("hdr_proxy_anchor_nits"),
          .chroma_clamp_stops = scalar("hdr_chroma_clamp_stops"),
          .brightness_protection = (fields.contains("hdr_brightness_protection")
              ? scalar("hdr_brightness_protection") : 0.f),
          .norm_slew_stops = scalar("hdr_norm_slew_stops"),
          .norm_attack_stops = scalar("hdr_norm_attack_stops"),
          .norm_release_stops = scalar("hdr_norm_release_stops"),
          .codec_mode = u32("hdr_codec_mode"),
          .feed_mode = u32("hdr_feed_mode"),
          .governor_mode = u32("hdr_governor_mode"),
          .transfer_mode = u32("hdr_transfer_mode"),
          .force_pedestal = boolean("hdr_force_pedestal"),
      };
      Check(f.hdr.source_unit_nits >= 0.f
          && (f.hdr.source_unit_nits == 0.f ? f.hdr.model_divisor == 0.f : f.hdr.model_divisor > 0.f)
          && f.hdr.paper_white_scale > 0.f && f.hdr.proxy_anchor_nits > 0.f && f.reference_white_nits > 0.f
          && f.hdr.chroma_clamp_stops >= 0.f && f.hdr.norm_slew_stops >= 0.f
          && f.hdr.brightness_protection >= 0.f && f.hdr.brightness_protection <= 1.f
          && f.hdr.norm_attack_stops >= 0.f && f.hdr.norm_release_stops >= 0.f
          && f.hdr.codec_mode <= 3u && f.hdr.feed_mode <= 2u && f.hdr.governor_mode <= 3u
          && f.hdr.transfer_mode <= 1u && f.feed <= 2u,
          "linear FP16 requires the captured unit, feed and HDR normalization contract");
    }
    f.color_rect = rect("color_rect");
    f.motion_rect = rect("motion_rect");
    f.depth_rect = rect("depth_rect");
    Check(f.source != 0 && f.source_generation != 0 && f.sequence != 0 && f.source_ns > 0
        && f.recording != 0 && f.has_jitter && f.scale_x != 0.f && f.scale_y != 0.f
        && f.in_width > 0 && f.in_height > 0 && f.encoding <= 2 && f.pre_exposure > 0.f && f.exposure_scale > 0.f,
        "replay requires original native movement, both jitter axes, exposure, and ordered source identity");
    Check(fields.at("C") == "null", "signed estimated confidence needs a Present-owner replay, not native Upscaled");
    const std::array names{"S", "M", "D", "E"};
    for (size_t i = 0; i != names.size(); ++i) {
      const std::string name = names[i];
      const auto& value = fields.at(name);
      if (i == 3 && value == "null") continue;
      Check(value == prefix + "." + name + ".raw", "plane file does not belong to this captured frame");
      auto& plane = f.planes[i];
      plane = {.path = directory / value,
               .format = static_cast<DXGI_FORMAT>(Number<uint32_t>(fields.at(name + ".dxgi"))),
               .width = Number<uint32_t>(fields.at(name + ".width")),
               .height = Number<uint32_t>(fields.at(name + ".height")),
               .row_bytes = Number<uint32_t>(fields.at(name + ".row_bytes"))};
      plane.footprint_format = plane.format;
      const auto footprint = fields.find(name + ".footprint_dxgi");
      const bool packed_depth = addon::screenshot::internal::IsPackedDepth32(plane.format);
      if (packed_depth || footprint != fields.end()) {
        Check(i == 2 && packed_depth && footprint != fields.end(), "packed footprint belongs to original depth plane zero");
        plane.footprint_format = static_cast<DXGI_FORMAT>(Number<uint32_t>(footprint->second));
        Check(plane.footprint_format == DXGI_FORMAT_R32_TYPELESS || plane.footprint_format == DXGI_FORMAT_R32_FLOAT,
              "packed depth plane zero must contain one 32-bit float per pixel");
      }
      const auto pixel_bytes = (plane.format == DXGI_FORMAT_R16G16B16A16_UNORM ? 8u
          : addon::screenshot::internal::DiagnosticPixelBytes(plane.footprint_format));
      Check(plane.width > 0 && plane.height > 0 && plane.width <= 8192 && plane.height <= 8192 && pixel_bytes > 0
          && plane.row_bytes == plane.width * pixel_bytes && fs::canonical(plane.path).parent_path() == directory
          && fs::is_regular_file(plane.path) && fs::file_size(plane.path) == static_cast<uint64_t>(plane.row_bytes) * plane.height,
          "captured plane is an exact tightly packed D3D12 mip");
    }
    const auto fits = [](const auto& bounds, const Plane& p) {
      return bounds[2] > 0 && bounds[3] > 0 && uint64_t(bounds[0]) + bounds[2] <= p.width
          && uint64_t(bounds[1]) + bounds[3] <= p.height;
    };
    Check(f.color_rect == std::array<uint32_t, 4>{0, 0, f.out_width, f.out_height}
        && rect("application_color_rect") == f.color_rect
        && f.planes[0].width == f.out_width && f.planes[0].height == f.out_height
        && fits(f.motion_rect, f.planes[1]) && fits(f.depth_rect, f.planes[2]),
        "replay supports the compact full output S and exact native guide rectangles");
    const DXGI_FORMAT color = f.planes[0].format;
    const bool sdr = f.encoding == 0 && f.feed == 0
        && (color == DXGI_FORMAT_R8G8B8A8_UNORM || color == DXGI_FORMAT_R16G16B16A16_UNORM
            || color == DXGI_FORMAT_R10G10B10A2_UNORM);
    const bool fp16 = f.encoding == 1 && color == DXGI_FORMAT_R16G16B16A16_FLOAT
        && (f.planes[3].path.empty() == (f.feed != static_cast<uint32_t>(native::FeedSource::kTexture)));
    Check((sdr || fp16) && native::FrameHdrMode(color, f.flags) == f.encoding,
        "capture must match the physical SDR or linear FP16 format, feed, and native output contract");
    if (!frames.empty()) {
      const auto& first = frames.front();
      const auto& previous = frames.back();
      Check(f.sequence == previous.sequence + 1 && f.source_ns > previous.source_ns
          && f.source == first.source && f.source_generation == first.source_generation
          && f.output == first.output && f.output_epoch == first.output_epoch
          && f.flags == first.flags && f.encoding == first.encoding && f.feed == first.feed
          && (f.encoding == 0 || (f.hdr == first.hdr && f.reference_white_nits == first.reference_white_nits)),
          "capture changed source/contract, or missed an accepted source frame");
      for (size_t i = 0; i != f.planes.size(); ++i) {
        const auto& a = f.planes[i];
        const auto& b = first.planes[i];
        Check(a.format == b.format && a.footprint_format == b.footprint_format && a.width == b.width && a.height == b.height,
              "capture reallocates a replay plane");
      }
    }
    frames.push_back(std::move(f));
  }
  return frames;
}

int CheckInput(const char* manifest_path) {
  try {
    const auto frames = Read(fs::path(manifest_path));
    std::cout << "PASS Upscaled Look replay input frames=" << frames.size()
              << " encoding=" << frames.front().encoding << " source_unit_nits=" << frames.front().hdr.source_unit_nits
              << " (no GPU)\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL Upscaled Look replay input: " << error.what() << '\n';
    return 1;
  }
}

int Run(const char* project_id_path, const char* manifest_path, const char* output_dir, bool timing) {
  try {
    const auto frames = Read(fs::path(manifest_path));
    const auto& first = frames.front();
    const fs::path destination(output_dir);
    Check(destination.is_absolute() && destination.root_name() == L"D:" && fs::is_directory(destination)
        && fs::canonical(destination).root_name() == L"D:" && fs::is_empty(destination), "replay requires a new empty D: results directory");

    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    native::addon_module = GetModuleHandleW(nullptr);
    Check(renodx::utils::directx::Initialize(), "initialize the native D3D12 replay host");
    Gpu gpu(true);
    native::PrimeNgxLoaderSymbols(gpu.device.Get());
    Check(native::NgxLoaderView().nr_ready && native::NgxLoaderView().nr_requirements.file_version == "310.9.16.0",
          "load the pinned native Feature 18 runtime");
    std::ifstream project_file(project_id_path);
    std::string project_id;
    Check(std::getline(project_file, project_id) && project_id.size() == 36, "read existing NGX replay ProjectID");
    const auto path = native::AddonDirectory().wstring();
    const renodx::addons::dlss5::sr::RuntimePaths paths(path);
    NVSDK_NGX_FeatureCommonInfo common{};
    common.PathListInfo = paths.Info();
    common.LoggingInfo = {control_mask_gpu_cases::NativeNgxSdkLog, NVSDK_NGX_LOGGING_LEVEL_ON, true};
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_Init_with_ProjectID(project_id.c_str(), NVSDK_NGX_ENGINE_TYPE_CUSTOM,
              "NR-Nexus-Look-Chain-Replay-1", path.c_str(), gpu.device.Get(), &common)),
          "initialize isolated public NGX Core");
    native::PrimeNgxLoaderSymbols(gpu.device.Get());
    {
      std::scoped_lock lock(native::runtime_mutex);
      const auto& provider = native::NgxLoaderView();
      Check(provider.core_ready && provider.core_allocate && provider.core_destroy && provider.core_create
                && provider.core_evaluate && provider.core_release, "resolve real native model entry points");
      // Match the owner path used by nr-edit-reuse-history: no live SR is
      // re-evaluated, but the real public Core is responsible for both Feature 18s.
      native::direct_api.module = provider.nr_module;
      native::direct_api.allocate = provider.core_allocate;
      native::direct_api.destroy = provider.core_destroy;
      native::direct_api.create = provider.core_create;
      native::direct_api.evaluate = provider.core_evaluate;
      native::direct_api.release = provider.core_release;
      native::direct_api.borrowed_core_context = false;
      native::direct_load_state = native::DirectLoadState::Ready;
      native::direct_device = gpu.device.Get();
      native::direct_device->AddRef();
      native::direct_device_native = gpu.device.Get();
      native::direct_runtime_requirements = provider.nr_requirements;
      native::direct_runtime_sha256 = provider.nr_sha256;
      Check(native::EnsureDirectRuntime(gpu.list.Get()), "adopt initialized public NGX provider");
    }

    native::enabled = true;
    native::hooks_enabled = true;
    // The offscreen host has no Present. Each fenced arm must actually retire
    // before the next arm starts; do not infer a game shutdown from its resets.
    native::shutdown_quiesce_enabled = false;
    native::dedupe_mode = addon::kDedupePerEvaluate;
    native::hook_point = native::kHookUpscaled;
    native::stack_passes = 2;
    native::preset = 1;
    native::pass_stage[0] = 0;
    native::pass_follow[0] = false;
    native::pass_preset[0] = 2;
    native::nr_follow_input_res = false;
    native::nr_resolution_scale = 1.f;
    native::pass_resolution_mode[0] = 0;
    native::chained_temporal_history = true;
    native::edit_reuse_enabled = false;
    native::nr_adaptive_enabled = false;
    native::control_mask_enabled = false;
    native::native_fg_public_off = true;
    native::native_fg_declaration = native::NativeFgDeclaration::kOff;
    native::codec_mode = first.hdr.codec_mode;
    native::feed_mode = first.hdr.feed_mode;
    native::norm_governor = (first.hdr.governor_mode == 3u ? 2u : first.hdr.governor_mode);
    if (first.encoding == 1) {
      const auto& hdr = first.hdr;
      native::source_encoding = 2u;  // Recorded scene-linear; do not reinterpret the raw bytes.
      native::linear_unit_nits = hdr.source_unit_nits;
      native::paper_white_scale = hdr.paper_white_scale;
      native::proxy_anchor_nits = hdr.proxy_anchor_nits;
      native::diffuse_white_nits = first.reference_white_nits;
      native::chroma_clamp_stops = hdr.chroma_clamp_stops;
      native::hdr_brightness_protection = hdr.brightness_protection;
      native::norm_slew_stops = hdr.norm_slew_stops;
      native::norm_attack_stops = hdr.norm_attack_stops;
      native::norm_release_stops = hdr.norm_release_stops;
      native::norm_cut_aware = (hdr.governor_mode == 3u);
      native::transfer_mode = hdr.transfer_mode;
      native::display_pedestal = (hdr.force_pedestal ? 1u : 0u);
      const native::FinalResources color_contract{.hdr_mode = static_cast<uint8_t>(first.encoding),
          .units = native::InterpretSourceUnits(static_cast<uint8_t>(first.encoding))};
      Check(native::FrameCodecDivisor(color_contract) == hdr.model_divisor,
            "replay must reconstruct the effective fixed or GPU-scaled HDR divisor");
    }
    native::look_upsample = addon::look::kUpsampleClassic;
    native::look_mode = false;
    native::look_accumulation_ms = 80.f;
    native::pass_look_result[0].follow = true;
    native::color_strength = 1.f;
    native::pass_color_strength[0] = 1.f;
    native::gpu_timers_enabled = timing;
    native::cost_meter_enabled = false;
    native::ngx_slot_real[0].evaluate = reinterpret_cast<void*>(nr_edit_reuse_gpu_cases::CopySr);
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get())
        && native::InstallCommandListStateHooks(gpu.list.Get()), "install production queue/list recording proof");

    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    const auto make = [&](const Plane& plane, D3D12_RESOURCE_STATES state) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      auto format = plane.format;
      auto flags = (state == uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
      if (format == DXGI_FORMAT_D32_FLOAT || addon::screenshot::internal::IsPackedDepth32(format)) {
        flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
      }
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = plane.width, .Height = plane.height, .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = format, .SampleDesc = {1, 0}, .Flags = flags};
      ComPtr<ID3D12Resource> resource;
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                        IID_PPV_ARGS(&resource))), "create exact source or output texture");
      return resource;
    };
    std::array<ComPtr<ID3D12Resource>, 4> textures;
    for (size_t i = 0; i != textures.size(); ++i) {
      if (!first.planes[i].path.empty()) textures[i] = make(first.planes[i], NATIVE_INPUT_STATE);
    }
    auto output = make(first.planes[0], uav);
    addon::bridge::OwnedParameters params;
    params.Set(NVSDK_NGX_Parameter_Color, textures[0].Get());
    params.Set(NVSDK_NGX_Parameter_Output, output.Get());
    params.Set(NVSDK_NGX_Parameter_MotionVectors, textures[1].Get());
    params.Set(NVSDK_NGX_Parameter_Depth, textures[2].Get());
    if (textures[3] != nullptr) params.Set(NVSDK_NGX_Parameter_ExposureTexture, textures[3].Get());
    params.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, first.flags);
    params.Set(NVSDK_NGX_Parameter_OutWidth, first.out_width);
    params.Set(NVSDK_NGX_Parameter_OutHeight, first.out_height);
    const auto prepare = [&](const Frame& f) {
      if (f.encoding == 0) {
        native::paper_white_scale = f.codec_divisor;
        native::diffuse_white_nits = f.reference_white_nits;
      }
      // Bound upload allocations to one source frame and keep them alive through
      // the independently completed upload. No raw copy/readback in GPU timing.
      std::array<std::vector<uint8_t>, 4> bytes;
      for (size_t i = 0; i != textures.size(); ++i) {
        if (textures[i] == nullptr) continue;
        const auto& plane = f.planes[i];
        bytes[i].resize(static_cast<size_t>(plane.row_bytes) * plane.height);
        std::ifstream raw(plane.path, std::ios::binary);
        Check(static_cast<bool>(raw.read(reinterpret_cast<char*>(bytes[i].data()),
                                         static_cast<std::streamsize>(bytes[i].size()))), "read sealed native source plane");
      }
      // Each transfer must survive execution; keeping each upload separately
      // also avoids overwriting an upload heap with a second plane.
      std::array<d3d12_test::TextureTransfer, 4> transfers;
      const auto upload = [&](size_t i) {
        if (textures[i] == nullptr) return;
        transfers[i] = gpu.CreateTextureTransfer(textures[i].Get());
        const auto& plane = f.planes[i];
        if (addon::screenshot::internal::IsPackedDepth32(plane.format)) {
          Check(transfers[i].footprint.Footprint.Format == plane.footprint_format
                    && transfers[i].row_bytes == plane.row_bytes,
                "recreated packed depth has the original plane-zero footprint");
        }
        gpu.Transition(textures[i].Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
        gpu.UploadTexture(textures[i].Get(), transfers[i], bytes[i].data(), bytes[i].size(), f.planes[i].row_bytes);
        gpu.Transition(textures[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
      };
      for (size_t i = 0; i != textures.size(); ++i) upload(i);
      gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK);
      params.Set(NVSDK_NGX_Parameter_Width, f.in_width);
      params.Set(NVSDK_NGX_Parameter_Height, f.in_height);
      params.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, f.in_width);
      params.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, f.in_height);
      params.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, f.motion_rect[0]);
      params.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, f.motion_rect[1]);
      params.Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, f.depth_rect[0]);
      params.Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, f.depth_rect[1]);
      params.Set(NVSDK_NGX_Parameter_MV_Scale_X, f.scale_x);
      params.Set(NVSDK_NGX_Parameter_MV_Scale_Y, f.scale_y);
      params.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, f.jitter_x);
      params.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, f.jitter_y);
      params.Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, f.pre_exposure);
      params.Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, f.exposure_scale);
    };

    Json report{{"schema", "nr-nexus-look-chain-replay-result/1"},
                {"scope", "supplied Upscaled input bytes; real Core Feature 18; replay SR callback copies supplied S"},
                {"timing", timing}, {"width", first.out_width}, {"height", first.out_height},
                {"color_dxgi", static_cast<uint32_t>(first.planes[0].format)}, {"hdr_mode", first.encoding},
                {"source_unit_nits", first.hdr.source_unit_nits},
                {"runtime_sha256", native::direct_runtime_sha256}, {"arms", Json::array()}};
    if (first.encoding == 1) {
      report["hdr_contract"] = {{"codec_mode", first.hdr.codec_mode}, {"feed_mode", first.hdr.feed_mode},
          {"resolved_feed", first.feed}, {"governor_mode", first.hdr.governor_mode},
          {"model_divisor", first.hdr.model_divisor}, {"reference_white_nits", first.reference_white_nits}};
    }
    Json source_frames = Json::array();
    for (const auto& f : frames) {
      Json planes = Json::array();
      for (const auto& p : f.planes) {
        planes.push_back(p.path.empty() ? Json(nullptr) : Json(native::ComputeRuntimeSha256(p.path)));
      }
      source_frames.push_back({{"source", f.source}, {"generation", f.source_generation}, {"sequence", f.sequence},
                               {"source_ns", f.source_ns}, {"recording", f.recording},
                               {"recording_generation", f.recording_generation},
                               {"meta_sha256", native::ComputeRuntimeSha256(f.metadata)}, {"plane_sha256", std::move(planes)}});
    }
    report["source_frames"] = std::move(source_frames);
    struct Arm {
      const char* name;
      uint32_t mode;
      bool endpoint;
    };
    // Whole independent histories, with reversed order for the second paired
    // timing block. A' measures drift without swapping live history placement.
    const std::array<Arm, 8> arms{{{"ordinary-a", 1, false}, {"ordinary-b", 1, true}, {"plus-a", 2, false},
        {"plus-b", 2, true}, {"plus-b-repeat", 2, true}, {"plus-a-repeat", 2, false},
        {"ordinary-b-repeat", 1, true}, {"ordinary-a-repeat", 1, false}}};
    const size_t arm_count = timing ? arms.size() : 4;
    constexpr auto stage_index = static_cast<size_t>(addon::stage_plan::Stage::UPSCALED);
    const auto submit = [](Gpu& gpu) {
      gpu.Submit(Gpu::SubmissionOwner::NATIVE_HOOK, +[] {
        native::PollBorrowedLookDeliveries();
        for (auto& [_, owner] : native::features) {
          for (auto& slot : owner.slots) slot.look_history.state.Poll();
        }
      }, +[] {
        native::PruneCompletedSubmissionUses();
        addon::gpu_timers::Poll(true, false);
      });
    };
    const auto run_arm = [&](const Arm& arm, uintptr_t index) {
      native::look_chain_exit_experiment = arm.endpoint;
      native::look_accumulation_mode = arm.mode;
      native::configuration_generation.fetch_add(1);
      const auto* owner = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xE5100} + index);
      prepare(first);
      native::RegisterCreatedFeatureLocked(owner, native::kFeatureDlss, &params);
      const auto evaluate = [&] {
        gpu.list->ClearState(nullptr);
        Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), owner, &params, nullptr)),
              "original captured SR color callback succeeded");
      };
      // Each live slot is first created for the next recording. Both need a
      // successful warm Evaluate before the first common, resetting sample.
      bool ready = false;
      uint32_t feature_warmup = 0;
      params.Set(NVSDK_NGX_Parameter_Reset, 1u);
      for (uint32_t warm = 0; warm < 8u && !ready; ++warm) {
        ++feature_warmup;
        native::look_chain_test_clock_ns = std::max<int64_t>(1, first.source_ns - 8'000'000 + warm * 1'000'000);
        const auto before = native::stage_telemetry[stage_index].accepted;
        evaluate();
        submit(gpu);
        ready = (native::stage_telemetry[stage_index].accepted - before == 2);
      }
      Check(ready, "both real Feature 18 models completed the common warmup");
      Json rows = Json::array();
      for (size_t i = 0; i != frames.size(); ++i) {
        const auto& f = frames[i];
        prepare(f);
        params.Set(NVSDK_NGX_Parameter_Reset, (i == 0 || f.reset) ? 1u : 0u);
        native::look_chain_test_clock_ns = f.source_ns;
        const auto before = native::stage_telemetry[stage_index].accepted;
        const auto previous_timer = addon::gpu_timers::completed_stats[stage_index].sequence;
        const auto record_begin = native::SteadyNowNs();
        evaluate();
        const auto record_end = native::SteadyNowNs();
        std::optional<stage_execution_cases::Snapshot> final;
        if (!timing) final = stage_execution_cases::Capture(gpu, output.Get(), uav);
        submit(gpu);
        const uint64_t accepted = native::stage_telemetry[stage_index].accepted - before;
        Check(accepted == 2, "each accepted replay input completes both real Feature 18 calls");
        Json row{{"frame", i}, {"source_sequence", f.sequence}, {"source_ns", f.source_ns},
                 {"warmup", i < 4}, {"ngx_accepted", accepted}, {"gpu_completed", true}};
        const auto& state = native::features.at(owner);
        if (f.encoding == 1) {
          Check(state.logged_feed == f.feed, "native pipeline resolved the recorded HDR feed");
          row["resolved_feed"] = state.logged_feed;
        }
        auto observations = Json::array();
        for (size_t n = 0; n != 2; ++n) {
          const auto& timeline = state.slots[n].look_history.state.timeline;
          if (timeline.published == 0 || timeline.observation.time.ticks != f.source_ns) continue;
          observations.push_back({{"slot", n + 1}, {"local_source", timeline.observation.source.sequence},
                                  {"chain_passes", timeline.layout.chain_passes}});
        }
        row["look_observations"] = std::move(observations);
        if (arm.mode != 0 && i >= 4 && !f.reset) {
          const auto& actual = row.at("look_observations");
          Check(actual.size() == (arm.endpoint ? 1u : 2u)
              && actual.back().at("chain_passes").get<uint32_t>() == (arm.endpoint ? 2u : 0u),
              "actual accepted placement must agree with the A/B arm");
        }
        if (timing) {
          const auto& sample = addon::gpu_timers::completed_stats[stage_index];
          Check(sample.sequence > previous_timer && sample.recorded_ns >= record_begin && sample.recorded_ns <= record_end
              && sample.total_us != 0, "exact GPU timer matches the current source recording");
          Check(sample.passes[0].id == 0 && sample.passes[1].id == 1
              && sample.passes[0].model == 1 && sample.passes[1].model == 2
              && sample.passes[0].width == f.out_width && sample.passes[0].height == f.out_height
              && sample.passes[1].width == f.out_width && sample.passes[1].height == f.out_height,
              "GPU receipt has both unchanged requested models and exact working grids");
          row.update({{"gpu_sequence", sample.sequence}, {"recorded_ns", sample.recorded_ns},
                      {"gpu_total_us", sample.total_us}, {"eval_us", {sample.passes[0].eval_us, sample.passes[1].eval_us}},
                      {"resolve_us", {sample.passes[0].resolve_us, sample.passes[1].resolve_us}},
                      {"pass_look_us", {sample.passes[0].look_us, sample.passes[1].look_us}},
                      {"chain_look_us", sample.chain_look_measured ? Json(sample.chain_look_us) : Json(nullptr)},
                      {"chain_reference_us", sample.chain_reference_us}, {"commit_us", sample.commit_us},
                      {"copies_us", sample.copies_us}});
#if defined(NR_NEXUS_DEV_CONTROL)
          const auto& work = sample.look_work;
          const bool accepted_color = work.receipt != nullptr
              && work.receipt->verdict.load() == addon::look::ColorAcceptance::ACCEPTED;
          if (arm.mode != 0 && i >= 4 && !f.reset) {
            Check(accepted_color && work.observation_count == (arm.endpoint ? 1u : 2u)
                && work.transport_count == 0 && work.pass_mask == 3u && work.chain_exit == arm.endpoint,
                "the completed query ring slot carries only this accepted two-model Look recording");
          }
          row["actual_look_work"] = {{"observations", work.observation_count}, {"transports", work.transport_count},
              {"pass_mask", work.pass_mask}, {"chain_exit", work.chain_exit}, {"color_accepted", accepted_color}};
#endif
        } else {
          const auto pixels = final->Pixels();
          const auto name = std::string(arm.name) + "-" + std::to_string(i) + ".raw";
          const auto out = destination / name;
          std::ofstream file(out, std::ios::binary);
          file.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
          file.close();
          Check(!file.fail(), "write exact delivered color");
          row.update({{"file", name}, {"sha256", native::ComputeRuntimeSha256(out)}});
        }
        rows.push_back(std::move(row));
        native::DrainRetiredResources(true);
      }
      native::ForgetSourceHandleLocked(owner);
      native::DrainRetiredResources(true);
      report["arms"].push_back({{"name", arm.name}, {"mode", arm.mode}, {"chain_exit", arm.endpoint},
                                {"feature_warmup", feature_warmup}, {"frames", std::move(rows)}});
    };
    if (!timing) run_arm({"spatial-off", 0, false}, 0);
    for (size_t i = 0; i != arm_count; ++i) run_arm(arms[i], i + 1);
    if (timing) {
      const auto quantile = [](std::vector<double> values, double p) {
        Check(!values.empty(), "replay timing requires paired steady samples");
        std::sort(values.begin(), values.end());
        const double position = p * (values.size() - 1);
        const size_t lo = static_cast<size_t>(position);
        const size_t hi = std::min(lo + 1, values.size() - 1);
        return values[lo] + (values[hi] - values[lo]) * (position - lo);
      };
      const auto summary = [&](const std::vector<double>& values) {
        return Json{{"count", values.size()}, {"p50_us", quantile(values, .50)}, {"p95_us", quantile(values, .95)}};
      };
      for (const auto mode : {"ordinary", "plus"}) {
        const auto find = [&](const std::string& name) -> const Json& {
          for (const auto& arm : report.at("arms")) {
            if (arm.at("name") == name) return arm.at("frames");
          }
          throw std::runtime_error("missing timing arm");
        };
        const auto& a = find(std::string(mode) + "-a");
        const auto& b = find(std::string(mode) + "-b");
        const auto& ap = find(std::string(mode) + "-a-repeat");
        const auto& bp = find(std::string(mode) + "-b-repeat");
        std::vector<double> a_values, b_values, delta, aa;
        for (size_t i = 4; i < frames.size(); ++i) {
          if (frames[i].reset) continue;
          const double a0 = a[i].at("gpu_total_us"), a1 = ap[i].at("gpu_total_us");
          const double b0 = b[i].at("gpu_total_us"), b1 = bp[i].at("gpu_total_us");
          a_values.push_back((a0 + a1) * .5);
          b_values.push_back((b0 + b1) * .5);
          delta.push_back((b0 + b1 - a0 - a1) * .5);
          aa.push_back(std::abs(a1 - a0));
        }
        report["paired_timing"][mode] = {{"a", summary(a_values)}, {"b", summary(b_values)},
                                         {"b_minus_a", summary(delta)}, {"a_repeat_abs", summary(aa)}};
      }
    }
    native::ngx_slot_real[0].evaluate = nullptr;
    native::look_chain_test_clock_ns = 0;
    native::look_chain_exit_experiment = false;
    native::direct_device->Release();
    native::direct_device = nullptr;
    native::direct_device_native = nullptr;
    Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_Shutdown1(gpu.device.Get())), "close isolated public NGX Core");
    std::ofstream out(destination / "result.json", std::ios::binary);
    out << report.dump(2) << '\n';
    out.close();
    Check(!out.fail(), "write replay receipts");
    std::cout << "PASS true native Upscaled A/B replay: " << arm_count << " paired arms, "
              << frames.size() << " exact source frames each\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL native Upscaled Look replay: " << error.what() << '\n';
    return 1;
  }
}

}  // namespace look_chain_exit_replay_cases

#endif
