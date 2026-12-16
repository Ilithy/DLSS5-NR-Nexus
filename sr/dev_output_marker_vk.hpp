/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included by the Vulkan codec only in DEV. This pipeline shares the codec
// layout and its device lifetime. All access is serialized by runtime_mutex.
inline reshade::api::pipeline sr_marker_pipeline{};

inline bool AdmitSrMarker(reshade::api::device* device, const NVSDK_NGX_Handle* handle, const FeatureState& feature,
                          const NVSDK_NGX_ImageViewInfo_VK& output, VkImage motion, VkImage depth,
                          uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t encoding) {
  using namespace reshade::api;
  auto& marker = sr_output_marker;
  if (!marker.window.enabled || marker.at_present || marker.api != sr::Api::VULKAN
      || feature.sr_binding.api != sr::Api::VULKAN
      || !marker.Admit(handle, feature.source_generation, feature.sr_binding.token, feature.sr_sequence)) return false;
  if (x || y || width != feature.sr_binding.output_width || height != feature.sr_binding.output_height
      || width != output.Width || height != output.Height) {
    marker.window.Stop("unsupported_output_rect");
    return false;
  }
  marker.width = width;
  marker.height = height;
  marker.output = marker.application_color = reinterpret_cast<uintptr_t>(output.Image);
  marker.sr_motion = reinterpret_cast<uintptr_t>(motion);
  marker.sr_depth = reinterpret_cast<uintptr_t>(depth);
  marker.encoding = static_cast<uint8_t>(encoding);
  switch (output.Format) {
    case VK_FORMAT_R16G16B16A16_SFLOAT: marker.format = DXGI_FORMAT_R16G16B16A16_FLOAT; break;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: marker.format = DXGI_FORMAT_R11G11B10_FLOAT; break;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: marker.format = DXGI_FORMAT_R10G10B10A2_UNORM; break;
    case VK_FORMAT_R8G8B8A8_UNORM: marker.format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
    default: marker.format = DXGI_FORMAT_UNKNOWN; break;
  }
  if (!fg_output_marker::SupportedSurface(marker.format, marker.encoding, fg_output_marker::Surface::SR)) {
    marker.window.Stop("unsupported_surface");
    return false;
  }
  if (!marker.Region().Fits(width, height)) {
    marker.window.Stop("marker_out_of_bounds");
    return false;
  }
  if (sr_marker_pipeline.handle == 0) {
    shader_desc shader{__vk_sr_output_marker.data(), __vk_sr_output_marker.size(), "main"};
    const pipeline_subobject object{pipeline_subobject_type::compute_shader, 1, &shader};
    if (!device->create_pipeline(codec_layout, 1, &object, &sr_marker_pipeline)) {
      marker.window.Stop("marker_pipeline_failed");
      return false;
    }
  }
  return true;
}

inline void RecordSrMarker(reshade::api::command_list* cmd, reshade::api::resource_view original,
                           VkImageView output, float pre_exposure) {
  using namespace reshade::api;
  auto& marker = sr_output_marker;
  const auto roi = marker.Region();
  const auto bits = fg_output_marker::kPatternBits | (1u << 31);
  const float black = marker.encoding == 1 ? 0.f : marker.encoding == 2 ? 0.2996990924f : 0.125f;
  const float white = marker.encoding == 1 ? marker.LinearWhite(pre_exposure)
                                          : marker.encoding == 2 ? 0.62872784f : 4.f;
  const uint32_t constants[]{roi.x, roi.y, marker.after_nr ? ~bits : bits, fg_output_marker::kCellSize,
                             std::bit_cast<uint32_t>(black), std::bit_cast<uint32_t>(white)};
  const resource_view target{reinterpret_cast<uint64_t>(output)};
  cmd->bind_pipeline(pipeline_stage::all_compute, sr_marker_pipeline);
  cmd->push_descriptors(shader_stage::all_compute, codec_layout, 0,
                        {{}, 0, 0, 1, descriptor_type::texture_shader_resource_view, &original});
  cmd->push_descriptors(shader_stage::all_compute, codec_layout, 0,
                        {{}, 4, 0, 1, descriptor_type::texture_unordered_access_view, &target});
  cmd->push_constants(shader_stage::all_compute, codec_layout, 1, 0, static_cast<uint32_t>(std::size(constants)), constants);
  cmd->dispatch(roi.width / 8, roi.height / 8, 1);
  marker.window.Recorded(false, marker.sequence, SteadyNowNs());
}

inline void ObserveSrMarkerInputs(NVSDK_NGX_Parameter* nr, NVSDK_NGX_Result result) {
  auto& marker = sr_output_marker;
  const auto image = [nr](const char* key) -> uintptr_t {
    void* storage = nullptr;
    if (NVSDK_NGX_FAILED(nr->Get(key, &storage)) || storage == nullptr) return 0;
    const auto* value = static_cast<const NVSDK_NGX_Resource_VK*>(storage);
    if (value->Type != NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW) return 0;
    return reinterpret_cast<uintptr_t>(value->Resource.ImageViewInfo.Image);
  };
  marker.nr_motion = image("DLSSNR.MVec");
  marker.nr_depth = image("DLSSNR.Depth");
  ++marker.evaluations;
  if (NVSDK_NGX_SUCCEED(result)) {
    ++marker.accepted;
    marker.native_pairs += marker.sr_motion && marker.sr_depth
        && marker.sr_motion == marker.nr_motion && marker.sr_depth == marker.nr_depth;
  }
}
