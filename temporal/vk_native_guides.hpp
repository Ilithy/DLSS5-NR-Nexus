/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <utility>

#include "vk_interop.hpp"
#include "vk_native_depth_layout.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan {

// Either a recording-owned snapshot or an SDK image valid through Present.
// Both use the same crop, typed destination and copy footprint. No borrowed
// game image crosses the Vulkan/D3D12 boundary.
struct NativeGuidePlane {
  VkBuffer buffer = VK_NULL_HANDLE;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  VkExtent2D extent{};
  uint32_t row_bytes = 0, pixel_bytes = 0;
  VkImage image = VK_NULL_HANDLE;
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageSubresourceRange range{};
  VkBufferImageCopy region{};

  explicit operator bool() const { return buffer != VK_NULL_HANDLE || image != VK_NULL_HANDLE; }
};

inline NativeGuidePlane DescribeNativeGuide(VkImage image, VkFormat source, VkImageLayout layout,
                                           const VkImageSubresourceRange& subresource, VkImageAspectFlags observed,
                                           bool motion, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  if (!image || !width || !height || layout == VK_IMAGE_LAYOUT_UNDEFINED || layout == VK_IMAGE_LAYOUT_PREINITIALIZED
      || subresource.layerCount != 1 || subresource.levelCount != 1 || x > INT32_MAX || y > INT32_MAX) return {};
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t bytes = 0;
  VkImageAspectFlags copy_aspects = subresource.aspectMask;
  uint32_t pitch_alignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
  if (motion && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
    switch (source) {
      case VK_FORMAT_R16G16_SFLOAT: format = DXGI_FORMAT_R16G16_FLOAT; bytes = 4; break;
      case VK_FORMAT_R32G32_SFLOAT: format = DXGI_FORMAT_R32G32_FLOAT; bytes = 8; break;
      case VK_FORMAT_R16G16_SNORM: format = DXGI_FORMAT_R16G16_SNORM; bytes = 4; break;
      default: break;
    }
  } else if (!motion && source == VK_FORMAT_D24_UNORM_S8_UINT) {
    const auto packed = D24S8Transfer(
        subresource.aspectMask, observed, layout);
    if (!packed) return {};
    copy_aspects = packed;
    format = DXGI_FORMAT_R24G8_TYPELESS;
    bytes = 4;
    pitch_alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
  } else if (!motion && subresource.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT) {
    switch (source) {
      case VK_FORMAT_D32_SFLOAT: format = DXGI_FORMAT_R32_FLOAT; bytes = 4; break;
      case VK_FORMAT_D16_UNORM: format = DXGI_FORMAT_R16_UNORM; bytes = 2; break;
      default: break;
    }
  } else if (!motion && subresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT) {
    switch (source) {
      case VK_FORMAT_R32_SFLOAT: format = DXGI_FORMAT_R32_FLOAT; bytes = 4; break;
      case VK_FORMAT_R16_SFLOAT: format = DXGI_FORMAT_R16_FLOAT; bytes = 2; break;
      case VK_FORMAT_R16_UNORM: format = DXGI_FORMAT_R16_UNORM; bytes = 2; break;
      default: break;
    }
  }
  if (bytes == 0 || width > (UINT32_MAX - (pitch_alignment - 1u)) / bytes) return {};
  const uint32_t pitch = (width * bytes + (pitch_alignment - 1u)) & ~(pitch_alignment - 1u);
  auto transition_range = subresource;
  if (format == DXGI_FORMAT_R24G8_TYPELESS) {
    transition_range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  }
  return {.format = format, .extent = {width, height}, .row_bytes = pitch, .pixel_bytes = bytes,
      .image = image, .layout = layout, .range = transition_range,
      .region = {.bufferRowLength = pitch / bytes, .bufferImageHeight = height,
          .imageSubresource = {.aspectMask = copy_aspects, .mipLevel = subresource.baseMipLevel,
              .baseArrayLayer = subresource.baseArrayLayer, .layerCount = 1},
          .imageOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0}, .imageExtent = {width, height, 1}}};
}

struct NativeGuides {
  NativeGuidePlane motion, depth;
  float motion_to_uv_x = 0.f, motion_to_uv_y = 0.f;
  float jitter_u = 0.f, jitter_v = 0.f;
  bool jitter_known = false, motion_jittered = false, depth_inverted = false;
};

// D3D12 can report a different linear format for a depth plane. Its
// footprint describes the copy, not the identity of the receiving texture.
constexpr bool NativeGuideTransferMatches(const D3D12_SUBRESOURCE_FOOTPRINT& footprint,
                                          DXGI_FORMAT resource_format, const NativeGuidePlane& plane) {
  return footprint.Width == plane.extent.width && footprint.Height == plane.extent.height
      && resource_format == plane.format && footprint.RowPitch == plane.row_bytes;
}

struct NativeGuideTransfer {
  std::unique_ptr<SharedBuffer> staging;
  Microsoft::WRL::ComPtr<ID3D12Resource> texture;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  DXGI_FORMAT resource_format = DXGI_FORMAT_UNKNOWN;
  bool initialized = false;

  bool Ensure(InteropDevice* device, const NativeGuidePlane& plane) {
    if (!plane) return false;
    if (staging != nullptr && NativeGuideTransferMatches(footprint.Footprint, resource_format, plane)) return true;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = plane.extent.width, .Height = plane.extent.height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = plane.format, .SampleDesc = {1, 0}};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    uint64_t bytes = 0;
    device->dx12->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    if (layout.Footprint.RowPitch != plane.row_bytes || bytes == 0) return false;
    Microsoft::WRL::ComPtr<ID3D12Resource> image;
    if (FAILED(device->dx12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&image)))) return false;
    try {
      staging = std::make_unique<SharedBuffer>(device, uint64_t{plane.row_bytes} * plane.extent.height);
    } catch (const std::exception&) {
      return false;
    }
    texture = std::move(image);
    footprint = layout;
    resource_format = plane.format;
    initialized = false;
    return true;
  }

  void Import(ID3D12GraphicsCommandList* commands) {
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = texture.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
    if (initialized) {
      commands->ResourceBarrier(1, &barrier);
    }
    staging->Transition(commands, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = staging->dx12.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
    const D3D12_TEXTURE_COPY_LOCATION target{.pResource = texture.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    commands->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    staging->Transition(commands, D3D12_RESOURCE_STATE_COMMON);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &barrier);
    initialized = true;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
