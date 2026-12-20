/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// This helper is included inside vk after the active Present owner is known.
inline uint32_t RecordNativePresentGuides(
    VkCommandBuffer commands, const NVSDK_NGX_Parameter* parameters,
    const FeatureState& feature, uint32_t create_flags) {
  using namespace reshade::api;
  const auto policy = present_guides.load(std::memory_order_relaxed);
  const bool fg = VulkanFgGuidesRequested();
  const bool nr = enabled.load(std::memory_order_relaxed) && hook_point.load(std::memory_order_relaxed) == kHookPresent
      && policy != kPresentGuidesNever && temporal_vulkan_present_ready.load(std::memory_order_relaxed);
  const bool dlaa = EffectiveNativeDlaaEnabled();
  if (!fg && !nr && !dlaa) return 0;

  auto* block = const_cast<NVSDK_NGX_Parameter*>(parameters);
  const auto get_resource = [&](const char* name) -> const NVSDK_NGX_ImageViewInfo_VK* {
    void* pointer = nullptr;
    if (NVSDK_NGX_FAILED(block->Get(name, &pointer)) || pointer == nullptr) return nullptr;
    const auto& resource = *static_cast<const NVSDK_NGX_Resource_VK*>(pointer);
    if (resource.Type != NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW) return nullptr;
    const auto& image = resource.Resource.ImageViewInfo;
    if (image.Image == VK_NULL_HANDLE || image.ImageView == VK_NULL_HANDLE || image.Width == 0 || image.Height == 0) return nullptr;
    return &image;
  };
  const auto* output = get_resource(NVSDK_NGX_Parameter_Output);
  if (output == nullptr || output->SubresourceRange.baseMipLevel != 0 || output->SubresourceRange.baseArrayLayer != 0) return 0;
  command_list* list = nullptr;
  reshade::api::device* api = nullptr;
  {
    std::shared_lock lock(command_lists_mutex);
    if (const auto found = command_lists.find(commands); found != command_lists.end()) {
      list = found->second.list;
      api = found->second.device;
    }
  }
  if (list == nullptr || api == nullptr) return 0;
  const auto* shadow = list->get_private_data<ComputeShadow>();
  if (shadow == nullptr) return 0;
  const auto native = reinterpret_cast<VkDevice>(api->get_native());
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto diagnose_depth = [&](bool has_owner) {
    const auto* input = get_resource(NVSDK_NGX_Parameter_Depth);
    if (!input || (input->Format != VK_FORMAT_D24_UNORM_S8_UINT && !fg)) return;
    const auto& events = shadow->depth_pass_diagnostics;
    const auto tracked = shadow->image_states.find(reinterpret_cast<uint64_t>(input->Image));
    const bool exact_end = shadow->native_depth_pass.ended.image == input->Image;
    const bool explicit_layout = tracked != shadow->image_states.end();
    const bool informative = exact_end || explicit_layout || events.nested_public_begins != 0;
    static std::array<std::atomic_int64_t, 4> next_observation{};
    auto& next = next_observation[(has_owner ? 2 : 0) + (informative ? 1 : 0)];
    const auto now = SteadyNowNs();
    auto earliest = next.load(std::memory_order_relaxed);
    if (now < earliest || !next.compare_exchange_strong(earliest, now + 2'000'000'000, std::memory_order_relaxed)) return;
    try {
      size_t windows = 0, acquired = 0;
      {
        std::shared_lock lock(present_windows.mutex);
        for (const auto& [identity, window] : present_windows.windows) {
          if (window->device.device != native || !window->mfg || !window->Output().fg || window->extent.width != output->Width
              || window->extent.height != output->Height) continue;
          ++windows;
          std::shared_lock slots(window->native_guides_mutex);
          for (const auto& item : window->images) {
            if (item.acquire_id != 0 && item.acquire_id != item.presented_acquire) ++acquired;
          }
        }
      }
      const auto describe = [&](const NVSDK_NGX_ImageViewInfo_VK* view) -> std::string {
        if (!view) return "missing";
        const resource image{reinterpret_cast<uint64_t>(view->Image)};
        const auto state = shadow->image_states.find(image.handle);
        return std::to_string(view->Width) + "x" + std::to_string(view->Height)
            + "/" + std::to_string(view->Format) + "/" + std::to_string(static_cast<uint32_t>(api->get_resource_desc(image).usage))
            + "/" + std::to_string(state == shadow->image_states.end() ? -1 : static_cast<int32_t>(state->second.layout));
      };
      Log(reshade::log::level::info, std::string("NexusVkDepthRoot owner=")
          + (has_owner ? "window" : "offscreen_or_unavailable")
          + " begins=" + std::to_string(events.native_begins)
          + " public_inside=" + std::to_string(events.nested_public_begins)
          + " public_preserved=" + std::to_string(events.preserved_public_begins)
          + " ends=" + std::to_string(events.native_ends)
          + " exact_end=" + std::to_string(exact_end)
          + " explicit=" + std::to_string(explicit_layout)
          + " mfg_windows=" + std::to_string(windows)
          + " acquired=" + std::to_string(acquired)
          + " sr=" + describe(output)
          + " motion=" + describe(get_resource(NVSDK_NGX_Parameter_MotionVectors))
          + " depth=" + describe(input));
    } catch (...) {}
  };
#endif
  std::shared_ptr<PresentWindow> owner;
  PresentSlot* slot = nullptr;
  bool has_owner = false;
  {
    std::shared_lock lock(present_windows.mutex);
    size_t matching_outputs = 0;
    for (const auto& [identity, window] : present_windows.windows) {
      if (window->device.device != native
          || (!window->CanPresentNr() && !window->Output().fg && (!dlaa || !window->dlaa_color))) continue;
      const auto image = std::ranges::find_if(window->images, [&](const PresentSlot& item) { return item.image == output->Image; });
      if (image != window->images.end()) {
        owner = window;
        slot = &*image;
        break;
      }
      if ((fg || nr) && window->extent.width == output->Width && window->extent.height == output->Height) {
        ++matching_outputs;
        const auto route = window->Output();
        if (route.dxgi && ((fg && route.fg) || (nr && route.video))) {
          owner = window;
        }
      }
    }
    // A full-size SR intermediate can feed a single active DXGI output.
    // The acquisition below and its actual queue submission delimit use.
    if (!slot && matching_outputs != 1) owner.reset();
    // A retired window can outlive its borrowed DXGI presenter. Read the
    // installed route while the registry still protects that presenter.
    has_owner = owner != nullptr && owner->device.game_queue != VK_NULL_HANDLE
        && ((nr && owner->CanPresentNr()) || (fg && owner->Output().fg) || (dlaa && owner->dlaa_color));
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  diagnose_depth(has_owner);
#endif
  if (!has_owner) return 0;
  std::shared_lock calls(owner->calls);
  if (!owner->accepting) return 0;
  // Sub-view output must never supply whole-window motion or depth.
  const auto& extent = owner->extent;
  const bool cropped_output = GetInt(parameters, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects,
                                      feature.output_subrects_enabled ? 1 : 0) != 0;
  if (output->Width != extent.width || output->Height != extent.height
      || (feature.declared_output_width != 0 && feature.declared_output_width != extent.width)
      || (feature.declared_output_height != 0 && feature.declared_output_height != extent.height)
      || (cropped_output && (GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X) != 0
                         || GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y) != 0))) return 0;

  const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(owner->device.device_proc(native, "vkCmdPipelineBarrier"));
  const auto copy = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(owner->device.device_proc(native, "vkCmdCopyImageToBuffer"));
  if (barrier == nullptr || copy == nullptr) return 0;
  std::unique_lock lock(owner->native_guides_mutex);
  const bool intermediate = slot == nullptr;
  if (intermediate) {
    for (auto& image : owner->images) {
      if (!image.acquire_id || image.acquire_id == image.presented_acquire) continue;
      if (slot) return 0;
      slot = &image;
    }
  }
  if (!slot || !slot->acquire_id || slot->acquire_id == slot->presented_acquire) return 0;
  const auto motion = get_resource(NVSDK_NGX_Parameter_MotionVectors);
  const auto depth = get_resource(NVSDK_NGX_Parameter_Depth);
  if (motion == nullptr && depth == nullptr) return 0;

  auto reuse = std::ranges::find_if(slot->native_guides, [&](const auto& record) {
    return record->acquire != slot->acquire_id && record->proof->recording_ended.load(std::memory_order_acquire);
  });
  if (reuse == slot->native_guides.end()) {
    reuse = slot->native_guides.emplace(slot->native_guides.end(), std::make_unique<PresentNativeRecording>());
  }
  auto& record = **reuse;
  record.api = api;
  record.acquire = slot->acquire_id;
  record.intermediate = intermediate;
  record.guides = {};
  record.proof = std::make_shared<GuideSubmitProof>();
  record.proof->expected = owner->device.game_queue;
  guide_submissions.Register(commands, record.proof);
  const auto snapshot = [&](const NVSDK_NGX_ImageViewInfo_VK* input, uint32_t index, uint32_t x, uint32_t y,
                             uint32_t width, uint32_t height) {
    if (input == nullptr || width == 0 || height == 0 || x > input->Width || width > input->Width - x
        || y > input->Height || height > input->Height - y || input->Image == output->Image) {
      return vulkan_backend::NativeGuidePlane{};
    }
    const auto& subresource = input->SubresourceRange;
    if (subresource.levelCount != 1 || subresource.layerCount != 1) return vulkan_backend::NativeGuidePlane{};
    const reshade::api::resource image{reinterpret_cast<uint64_t>(input->Image)};
    const auto desc = api->get_resource_desc(image);
    std::optional<ComputeShadow::ImageState> state;
    if (const auto explicit_state=shadow->image_states.find(image.handle); explicit_state!=shadow->image_states.end()) {
      state = explicit_state->second;
    } else if (index==1 && input->Format==VK_FORMAT_D24_UNORM_S8_UINT) {
      const auto& final = shadow->native_depth_pass.ended;
      if (final.image == input->Image) {
        state = ComputeShadow::ImageState{final.state.layout, final.state.aspects};
      }
    }
    // When a different recording prepared depth, we have the NGX sampled
    // view but no proof of the attachment layout to transition for a copy.
    const bool sample_depth = !state && index == 1 && owner->mfg
        && (subresource.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) != 0
        && desc.type == resource_type::texture_2d && desc.texture.samples == 1
        && (desc.usage & resource_usage::shader_resource) != 0
        && state_restore.load(std::memory_order_relaxed) != 0 && owner->sr_depth.Ensure(api);
    if (!sample_depth && (!state || state->layout == VK_IMAGE_LAYOUT_UNDEFINED
        || state->layout == VK_IMAGE_LAYOUT_PREINITIALIZED || (desc.usage & resource_usage::copy_source) == 0)) {
      return vulkan_backend::NativeGuidePlane{};
    }
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t bytes = 0;
    VkImageAspectFlags copy_aspects = subresource.aspectMask;
    uint32_t pitch_alignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    if (sample_depth) {
      format = DXGI_FORMAT_R32_FLOAT;
      bytes = 4;
    } else if (index == 0 && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
      switch (input->Format) {
        case VK_FORMAT_R16G16_SFLOAT: format = DXGI_FORMAT_R16G16_FLOAT; bytes = 4; break;
        case VK_FORMAT_R32G32_SFLOAT: format = DXGI_FORMAT_R32G32_FLOAT; bytes = 8; break;
        case VK_FORMAT_R16G16_SNORM: format = DXGI_FORMAT_R16G16_SNORM; bytes = 4; break;
        default: break;
      }
    } else if (index == 1 && input->Format == VK_FORMAT_D24_UNORM_S8_UINT) {
      const auto packed = vulkan_backend::D24S8Transfer(
          subresource.aspectMask, state->aspects, state->layout);
      if (!packed) return vulkan_backend::NativeGuidePlane{};
      copy_aspects = packed;
      format = DXGI_FORMAT_R24G8_TYPELESS;
      bytes = 4;
      pitch_alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
    } else if (index == 1 && subresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT) {
      switch (input->Format) {
        case VK_FORMAT_D32_SFLOAT: format = DXGI_FORMAT_R32_FLOAT; bytes = 4; break;
        case VK_FORMAT_D16_UNORM: format = DXGI_FORMAT_R16_UNORM; bytes = 2; break;
        default: break;
      }
    } else if (index == 1 && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
      switch (input->Format) {
        case VK_FORMAT_R32_SFLOAT: format = DXGI_FORMAT_R32_FLOAT; bytes = 4; break;
        case VK_FORMAT_R16_SFLOAT: format = DXGI_FORMAT_R16_FLOAT; bytes = 2; break;
        case VK_FORMAT_R16_UNORM: format = DXGI_FORMAT_R16_UNORM; bytes = 2; break;
        default: break;
      }
    }
    if (bytes == 0 || width > (UINT32_MAX - (pitch_alignment - 1u)) / bytes) return vulkan_backend::NativeGuidePlane{};
    const uint32_t pitch = (width * bytes + (pitch_alignment - 1u)) & ~(pitch_alignment - 1u);
    auto transition_range = subresource;
    if (format == DXGI_FORMAT_R24G8_TYPELESS) {
      transition_range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    const uint64_t required = uint64_t{pitch} * height;
    auto& memory = record.buffers[index];
    if (memory.handle == 0 || record.capacity[index] < required) {
      reshade::api::resource replacement;
      resource_desc allocation(required, memory_heap::gpu_only, resource_usage::copy_source | resource_usage::copy_dest);
      if (index == 1 && owner->mfg) {
        allocation.usage |= resource_usage::unordered_access;
        allocation.buffer.stride = sizeof(float);
      }
      if (!api->create_resource(allocation, nullptr, resource_usage::copy_dest, &replacement)) return vulkan_backend::NativeGuidePlane{};
      if (memory.handle != 0) {
        api->destroy_resource(memory);
      }
      memory = replacement;
      record.capacity[index] = required;
    }
    const auto buffer = reinterpret_cast<VkBuffer>(memory.handle);
    if (sample_depth) {
      const auto& sampler = owner->sr_depth;
      const resource_view sampled{reinterpret_cast<uint64_t>(input->ImageView)};
      const buffer_range destination{memory, 0, required};
      const uint32_t constants[]{x, y, width, height, pitch / bytes};
      const VkBufferMemoryBarrier writable{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .buffer = buffer, .size = required};
      barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
          0, nullptr, 1, &writable, 0, nullptr);
      list->bind_pipeline(pipeline_stage::all_compute, sampler.program);
      list->push_descriptors(shader_stage::all_compute, sampler.layout, 0,
          {{}, 0, 0, 1, descriptor_type::texture_shader_resource_view, &sampled});
      list->push_descriptors(shader_stage::all_compute, sampler.layout, 0,
          {{}, 1, 0, 1, descriptor_type::shader_storage_buffer, &destination});
      list->push_constants(shader_stage::all_compute, sampler.layout, 1, 0, 5, constants);
      list->dispatch((width + 15u) / 16u, (height + 15u) / 16u, 1);
      RestoreComputeState(list);
      return vulkan_backend::NativeGuidePlane{.buffer = buffer, .format = format, .extent = {width, height},
          .row_bytes = pitch, .pixel_bytes = bytes};
    }
    VkImageMemoryBarrier transition{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = state->layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = input->Image, .subresourceRange = transition_range};
    const VkBufferMemoryBarrier writable{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = buffer, .size = required};
    barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        0, nullptr, 1, &writable, 1, &transition);
    const VkBufferImageCopy region{.bufferRowLength = pitch / bytes, .bufferImageHeight = height,
        .imageSubresource = {.aspectMask = copy_aspects, .mipLevel = subresource.baseMipLevel,
            .baseArrayLayer = subresource.baseArrayLayer, .layerCount = 1},
        .imageOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0},
        .imageExtent = {width, height, 1}};
    copy(commands, input->Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    std::swap(transition.oldLayout, transition.newLayout);
    transition.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    transition.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
        0, nullptr, 0, nullptr, 1, &transition);
    return vulkan_backend::NativeGuidePlane{.buffer = buffer, .format = format, .extent = {width, height},
        .row_bytes = pitch, .pixel_bytes = bytes};
  };
  const uint32_t render_width = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,
                                       depth != nullptr ? depth->Width : extent.width);
  const uint32_t render_height = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height,
                                        depth != nullptr ? depth->Height : extent.height);
  if (motion != nullptr) {
    const auto x = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X);
    const auto y = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y);
    const auto geometry = ResolveMotionWindow(create_flags, x, y, render_width, render_height,
        extent.width, extent.height, motion->Width, motion->Height);
    FeatureState scale;
    scale.has_motion_scale_x = GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_MV_Scale_X, scale.motion_scale_x);
    scale.has_motion_scale_y = GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_MV_Scale_Y, scale.motion_scale_y);
    ResolveMotionScale(&scale);
    if (!geometry.outside && geometry.width != 0 && geometry.height != 0
        && std::isfinite(scale.motion_scale_x) && std::isfinite(scale.motion_scale_y)) {
      record.guides.motion = snapshot(motion, 0, x, y, geometry.width, geometry.height);
      record.guides.motion_to_uv_x = scale.motion_scale_x / geometry.width;
      record.guides.motion_to_uv_y = scale.motion_scale_y / geometry.height;
    }
  }
  if (depth != nullptr) {
    record.guides.depth = snapshot(depth, 1, GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X),
        GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y), render_width, render_height);
    record.guides.depth_inverted = ResolveDepthInverted(create_flags);
  }
  auto& guides = record.guides;
  guides.motion_jittered = (create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
  float jitter_x = 0.f, jitter_y = 0.f;
  guides.jitter_known = render_width != 0 && render_height != 0
      && GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_Jitter_Offset_X, jitter_x)
      && GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_Jitter_Offset_Y, jitter_y)
      && std::isfinite(jitter_x) && std::isfinite(jitter_y);
  if (guides.jitter_known) {
    guides.jitter_u = jitter_x / render_width;
    guides.jitter_v = jitter_y / render_height;
  }
  return (guides.motion.buffer != VK_NULL_HANDLE && (!guides.motion_jittered || guides.jitter_known) ? 1u : 0u)
      | (guides.depth.buffer != VK_NULL_HANDLE ? 2u : 0u);
}
