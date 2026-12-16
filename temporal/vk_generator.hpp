/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
#include "../temporal_fg_api.hpp"
#include "fsr_prepare_depth_dx12.hpp"
#include "vk_estimator.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan {

struct GeneratorApi {
  CreateGeneratorDx12Fn create = nullptr;
  RecordGeneratorDx12Fn record = nullptr;
  DestroyGeneratorDx12Fn destroy = nullptr;
};

struct GenerationSlot {
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
  VkCommandBuffer export_commands = VK_NULL_HANDLE;
  std::unique_ptr<SharedBuffer> edited_input;
  uint64_t value = 0;
};

struct Generated {
  uint64_t backend_sequence = 0;
  uint64_t ready_value = 0;
  WindowResult status = WindowResult::FAILED;
  int64_t media_middle_due_qpc = 0;
  bool media_identified = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool native_motion = false;
  bool native_depth = false;
#endif
};

// Read the actual post-effects source, then return its layout to the WSI
// owner. The consuming DIRECT queue waits on this submission's shared fence.
inline void ExportPresentedColor(VkCommandBuffer commands, PFN_vkCmdPipelineBarrier barrier,
    PFN_vkCmdCopyImageToBuffer image_to_buffer, uint32_t queue_family, DXGI_FORMAT format,
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, const Source& source, SharedBuffer* input) {
  const VkImageSubresourceRange subresource{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
  VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
      .oldLayout = source.layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = source.color, .subresourceRange = subresource};
  VkBufferMemoryBarrier memory{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
      .dstQueueFamilyIndex = queue_family, .buffer = input->buffer, .size = input->bytes};
  barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
      0, 0, nullptr, 1, &memory, 1, &image);
  const uint32_t pixel_bytes = (format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u);
  const VkBufferImageCopy region{.bufferRowLength = footprint.Footprint.RowPitch / pixel_bytes,
      .bufferImageHeight = source.extent.height, .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
      .imageExtent = {source.extent.width, source.extent.height, 1}};
  image_to_buffer(commands, source.color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, input->buffer, 1, &region);
  std::swap(image.oldLayout, image.newLayout);
  image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  image.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
  memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  memory.dstAccessMask = 0;
  std::swap(memory.srcQueueFamilyIndex, memory.dstQueueFamilyIndex);
  barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      0, 0, nullptr, 1, &memory, 1, &image);
}

struct Generator {
  Estimator* estimator = nullptr;
  GeneratorApi api;
  void* context = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> final_color;
  Microsoft::WRL::ComPtr<ID3D12Resource> generated_color;
  fsr_prepare::Plane fallback_depth;
  std::unique_ptr<SharedBuffer> output;
  std::unique_ptr<SharedFence> input_available;
  std::unique_ptr<SharedFence> output_available;
  std::array<GenerationSlot, RING_SIZE> slots;
  uint64_t sequence = 0;
  uint64_t proposed_value = 0;
  bool previous_edited = false;
  std::optional<DepthPolicy> previous_synthetic_depth_policy;
  DXGI_COLOR_SPACE_TYPE color_space;
  Generated pending;

  Generator(Estimator* owner, const GeneratorApi& functions, DXGI_COLOR_SPACE_TYPE space, const wchar_t* library)
      : estimator(owner), api(functions), color_space(space) {
    if (!owner || !api.create || !api.record || !api.destroy || !library) throw std::runtime_error("Vulkan FI ABI missing");
    auto& device = estimator->device;
    D3D12_RESOURCE_DESC desc = estimator->color->GetDesc();
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    if (FAILED(device.dx12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&final_color)))) {
      throw std::runtime_error("Vulkan FI source allocation failed");
    }
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device.dx12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&generated_color)))) {
      throw std::runtime_error("Vulkan FI output format does not support a D3D12 UAV");
    }
    output = std::make_unique<SharedBuffer>(&device, estimator->source_bytes);
    input_available = std::make_unique<SharedFence>(&device);
    output_available = std::make_unique<SharedFence>(&device, true);
    const VkCommandBufferAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = estimator->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    for (auto& slot : slots) {
      if (FAILED(device.dx12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device.dx12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close())
          || estimator->allocate_commands(device.native.device, &allocation, &slot.export_commands) != VK_SUCCESS) {
        throw std::runtime_error("Vulkan FI submission ring failed");
      }
    }
    const CreateGeneratorDx12 create{.device = device.dx12.Get(), .width = estimator->extent.width,
        .height = estimator->extent.height, .format = estimator->dx12_format, .color_space = space,
        .library_path = library};
    if (api.create(&create, &context) != WindowResult::READY || context == nullptr) {
      throw std::runtime_error("The FidelityFX FI compute context could not be created");
    }
  }

  ~Generator() {
    if (proposed_value != 0 && output_available->dx12->GetCompletedValue() < proposed_value
        && SUCCEEDED(output_available->dx12->SetEventOnCompletion(proposed_value, estimator->event))) {
      WaitForSingleObject(estimator->event, INFINITE);
    }
    if (context != nullptr) {
      api.destroy(context);
    }
  }

  Generated Record(const Source& source, const EstimateReceipt& guides, uint64_t color_version,
      float frame_time_ms, bool edited, bool finalized_after_estimate = false) {
    pending = {};
    if (!guides.dx12.motion_ready || !std::isfinite(frame_time_ms) || frame_time_ms <= 0.f) return pending;
    if (guides.completion_value == 0 || guides.dx12.source_generation != source.source_epoch
        || guides.dx12.source_sequence != source.source_sequence) return pending;
    // The source and normalized motion must still map to the full SDK rasters.
    // An interior view can limit valid depth coverage without changing that mapping.
    const auto& extent = estimator->extent;
    if (source.color == VK_NULL_HANDLE || source.format != estimator->source_format
        || source.extent.width != extent.width || source.extent.height != extent.height
        || guides.dx12.width != extent.width || guides.dx12.height != extent.height
        || !fsr_prepare::MatchesRaster(guides.dx12.source_color, extent.width, extent.height)
        || !fsr_prepare::MatchesRaster(guides.dx12.motion, extent.width, extent.height)
        || guides.dx12.source_color->GetDesc().Format != estimator->dx12_format) return pending;
    const auto& visible = source.visible;
    if (visible.offset.x < 0 || visible.offset.y < 0) return pending;
    const auto x = static_cast<uint32_t>(visible.offset.x);
    const auto y = static_cast<uint32_t>(visible.offset.y);
    const bool default_view = x == 0 && y == 0 && visible.extent.width == 0 && visible.extent.height == 0;
    if (!default_view && (x >= extent.width || y >= extent.height
        || visible.extent.width == 0 || visible.extent.height == 0
        || visible.extent.width > extent.width - x || visible.extent.height > extent.height - y)) return pending;
    const bool full_view = default_view || (visible.extent.width == extent.width && visible.extent.height == extent.height);
    auto* depth = guides.dx12.depth;
    if (!full_view || !guides.dx12.depth_ready
        || !fsr_prepare::MatchesRaster(depth, extent.width, extent.height)) {
      depth = nullptr;
    }
    const auto value = proposed_value + 1;
    auto& slot = slots[value % RING_SIZE];
    // The output can be copied by the subsequent SDK interpolation submit on
    // this graphics queue. The shared input is only reused after that ordered
    // submit, and the allocator waits for its own D3D12 completion.
    if (slot.value != 0 && output_available->dx12->GetCompletedValue() < slot.value) return pending;
    if (depth == nullptr && !fallback_depth.Ensure(estimator->device.dx12.Get(), guides.dx12.motion->GetDesc())) return pending;
    if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return pending;
    bool commands_closed = false;
    const auto close = [&](int*) {
      if (!commands_closed) {
        slot.commands->Close();
      }
    };
    int lifetime = 0;
    const std::unique_ptr<int, decltype(close)> recording(&lifetime, close);
    auto* color = guides.dx12.source_color;
    auto state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (edited || finalized_after_estimate) {
      if (slot.edited_input == nullptr) {
        try {
          slot.edited_input = std::make_unique<SharedBuffer>(&estimator->device, estimator->source_bytes);
        } catch (const std::exception&) {
          return pending;
        }
      }
      auto* input = slot.edited_input.get();
      const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
      if (estimator->reset(slot.export_commands, 0) != VK_SUCCESS || estimator->begin(slot.export_commands, &begin) != VK_SUCCESS) return pending;
      ExportPresentedColor(slot.export_commands, estimator->barrier, estimator->image_to_buffer,
          estimator->queue_family, estimator->dx12_format, estimator->source_footprint, source, input);
      if (estimator->end(slot.export_commands) != VK_SUCCESS) return pending;
      const VkD3D12FenceSubmitInfoKHR values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
          .signalSemaphoreValuesCount = 1, .pSignalSemaphoreValues = &value};
      const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &values,
          .commandBufferCount = 1, .pCommandBuffers = &slot.export_commands,
          .signalSemaphoreCount = 1, .pSignalSemaphores = &input_available->semaphore};
      if (estimator->submit(estimator->graphics_queue, 1, &submit, VK_NULL_HANDLE) != VK_SUCCESS
          || FAILED(estimator->queue->Wait(input_available->dx12.Get(), value))) return pending;
      input->Transition(slot.commands.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = input->dx12.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = estimator->source_footprint};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = final_color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      slot.commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      input->Transition(slot.commands.Get(), D3D12_RESOURCE_STATE_COMMON);
      color = final_color.Get();
      state = D3D12_RESOURCE_STATE_COPY_DEST;
    }

    if (depth == nullptr) {
      depth = fallback_depth.Record(slot.commands.Get());
    }
    const WindowFrameDx12 frame{.final_color = color, .color_state = state,
        .motion = guides.dx12.motion, .depth = depth,
        .source_epoch = source.source_epoch, .source_sequence = source.source_sequence, .color_version = color_version,
        .source_time_ns = source.observed_ns, .frame_time_ms = frame_time_ms,
        .motion_scale_x = static_cast<float>(guides.dx12.width), .motion_scale_y = static_cast<float>(guides.dx12.height),
        .minimum_luminance = source.minimum_luminance, .maximum_luminance = source.maximum_luminance,
        .color_space = color_space, .discontinuity = source.reset, .nr_edited = edited,
        .media = {.identified = source.media_identified, .base_due_qpc = source.media_base_due_qpc, .clock = source.media_clock}};
    const bool synthetic_depth = guides.depth.source != DepthSource::NATIVE;
    const bool depth_policy_changed = synthetic_depth && previous_synthetic_depth_policy.has_value()
        && guides.depth.policy != *previous_synthetic_depth_policy;
    const GeneratorFrameDx12 request{.commands = slot.commands.Get(), .input = &frame,
        .output = generated_color.Get(), .backend_sequence = sequence + 1,
        .reset = source.reset || (edited != previous_edited) || depth_policy_changed};
    // The estimator queues the selected depth (or its whole-view plane) on
    // this same DIRECT queue before Prepare reads it.
    const auto result = api.record(context, &request);
    if (result == WindowResult::READY) {
      D3D12_RESOURCE_BARRIER transition{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = generated_color.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
              .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
      slot.commands->ResourceBarrier(1, &transition);
      output->Transition(slot.commands.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = generated_color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = output->dx12.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = estimator->source_footprint};
      slot.commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      std::swap(transition.Transition.StateBefore, transition.Transition.StateAfter);
      slot.commands->ResourceBarrier(1, &transition);
      output->Transition(slot.commands.Get(), D3D12_RESOURCE_STATE_COMMON);
    }
    if (FAILED(slot.commands->Close())) return pending;
    commands_closed = true;
    if (result == WindowResult::READY || result == WindowResult::WARMING) {
      ID3D12CommandList* submitted[]{slot.commands.Get()};
      estimator->queue->ExecuteCommandLists(1, submitted);
      ++sequence;
      previous_edited = edited;
      if (synthetic_depth) {
        previous_synthetic_depth_policy = guides.depth.policy;
      }
    }
    if (FAILED(estimator->queue->Signal(output_available->dx12.Get(), value))) return pending;
    proposed_value = slot.value = value;
    pending = {.backend_sequence = sequence, .ready_value = value, .status = result,
        .media_middle_due_qpc = source.media_middle_due_qpc, .media_identified = source.media_identified
#if defined(NR_NEXUS_DEV_CONTROL)
        , .native_motion = guides.native_motion && frame.motion == guides.dx12.motion,
        .native_depth = frame.depth != nullptr && guides.depth.source == DepthSource::NATIVE && frame.depth == guides.dx12.depth
#endif
    };
    return pending;
  }

  bool CanPresentInTime(const Generated& frame) const {
    if (!frame.media_identified) return true;
    // The presentation thread must not wait for an unreleased estimator
    // result and thereby move the movie's base frame past its playback time.
    LARGE_INTEGER now{};
    return frame.media_middle_due_qpc > 0 && QueryPerformanceCounter(&now)
        && now.QuadPart < frame.media_middle_due_qpc
        && output_available->dx12->GetCompletedValue() >= frame.ready_value;
  }

  static bool RecordImport(void* context, VkCommandBuffer commands, VkImage,
      VkImage destination, uint64_t sequence, bool, SdkDependency* dependency) noexcept {
    auto* self = static_cast<Generator*>(context);
    if (self == nullptr || self->pending.status != WindowResult::READY
        || self->pending.backend_sequence != sequence || destination == VK_NULL_HANDLE
        || !self->CanPresentInTime(self->pending)) return false;
    const auto& estimator = *self->estimator;
    const VkImageSubresourceRange range{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
    VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = destination, .subresourceRange = range};
    VkBufferMemoryBarrier memory{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
        .dstQueueFamilyIndex = estimator.queue_family, .buffer = self->output->buffer, .size = self->output->bytes};
    estimator.barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        0, nullptr, 1, &memory, 1, &image);
    const uint32_t bytes = (estimator.dx12_format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u);
    const VkBufferImageCopy region{.bufferRowLength = estimator.source_footprint.Footprint.RowPitch / bytes,
        .bufferImageHeight = estimator.extent.height, .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .imageExtent = {estimator.extent.width, estimator.extent.height, 1}};
    estimator.buffer_to_image(commands, self->output->buffer, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    std::swap(image.oldLayout, image.newLayout);
    image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    memory.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    memory.dstAccessMask = 0;
    std::swap(memory.srcQueueFamilyIndex, memory.dstQueueFamilyIndex);
    estimator.barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
        0, nullptr, 1, &memory, 1, &image);
    *dependency = {.semaphore = self->output_available->semaphore, .value = self->pending.ready_value};
    self->pending = {};
    return true;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
