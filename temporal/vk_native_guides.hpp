/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <utility>

#include "vk_interop.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan {

// A recording owns the exact, already cropped bytes of each available field.
// The receiving device may reinterpret single-aspect Vulkan depths as typed
// color SRVs; no depth/stencil attachment or app-borrowed image crosses APIs.
struct NativeGuidePlane {
  VkBuffer buffer = VK_NULL_HANDLE;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  VkExtent2D extent{};
  uint32_t row_bytes = 0, pixel_bytes = 0;
};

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
    if (plane.buffer == VK_NULL_HANDLE) return false;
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
