/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "xefg_streamline_host.hpp"

namespace renodx::addons::dlss5::temporal_backend {

// One small readback per participating slot, retired on its existing fence.
class ReflexMotionSample {
 public:
  bool Record(ID3D12Device* device, ID3D12GraphicsCommandList* commands,
              const standalone_xefg::streamline::Texture& source, InputMotion::Metric metric = InputMotion::Metric::UV,
              const standalone_xefg::streamline::Texture* guide = nullptr) noexcept {
    if (!RecordCrop(device, commands, source, metric, 0)) return false;
    single_color_ = metric == InputMotion::Metric::COLOR;
    // Direct B needs only half the readback. On an input transition keep
    // its guide in the other half, without another fence or CPU mapping.
    has_guide_ = single_color_ && guide && RecordCrop(device, commands, *guide, InputMotion::Metric::UV, PITCH * HEIGHT);
    return true;
  }

  // The producer owns both single-sample snapshots on this queue.
  // Both are simultaneous-access textures in COMMON, promoted for copy.
  bool RecordColor(ID3D12Device* device, ID3D12GraphicsCommandList* commands,
                   ID3D12Resource* previous, ID3D12Resource* current) noexcept {
    if (!previous || !current || previous == current) return false;
    const auto a = previous->GetDesc();
    const auto b = current->GetDesc();
    if (a.Format != b.Format || a.Width != b.Width || a.Height != b.Height || b.Width < WIDTH || b.Height < HEIGHT
        || b.SampleDesc.Count != 1 || a.SampleDesc.Count != 1) return false;
    if (!Packed(b.Format)) return false;
    if (!Allocate(device)) return false;
    format_ = b.Format;
    single_color_ = false;
    has_guide_ = false;
    const auto left = (static_cast<UINT>(b.Width) - WIDTH) / 3;
    const auto top = (b.Height - HEIGHT) / 3;
    const D3D12_BOX region{left, top, 0, left + WIDTH, top + HEIGHT, 1};
    Copy(commands, previous, region, 0, format_);
    Copy(commands, current, region, PITCH * HEIGHT, format_);
    return true;
  }

  // A direct presenter has only the current B. Its previous sample has
  // already retired on the same queue. Other presenters copy both at once.
  std::optional<uint16_t> Read(const ReflexMotionSample* previous = nullptr,
                               std::optional<uint16_t>* guide = nullptr) const noexcept {
    if (guide) guide->reset();
    const bool guides = format_ == DXGI_FORMAT_R16G16_FLOAT;
    if (single_color_ != (previous != nullptr)) return std::nullopt;
    if (previous && (previous == this || !previous->single_color_ || previous->format_ != format_
                     || !previous->readback_)) return std::nullopt;
    const D3D12_RANGE read{0, PITCH * HEIGHT * (guides || (previous && !has_guide_) ? 1u : 2u)};
    constexpr D3D12_RANGE written{};
    void* mapped = nullptr;
    if (!readback_ || FAILED(readback_->Map(0, &read, &mapped))) return std::nullopt;
    void* reference = nullptr;
    constexpr D3D12_RANGE prior{0, PITCH * HEIGHT};
    if (previous && FAILED(previous->readback_->Map(0, &prior, &reference))) {
      readback_->Unmap(0, &written);
      return std::nullopt;
    }
    std::array<uint16_t, WIDTH * HEIGHT> magnitudes;
    const auto median = [&] {
      const auto middle = magnitudes.begin() + magnitudes.size() / 2;
      std::nth_element(magnitudes.begin(), middle, magnitudes.end());
      return *middle;
    };
    const auto uv = [&](const uint16_t* xy) -> std::optional<uint16_t> {
      // Finite binary16 magnitudes sort in unsigned bit order, including subnormals.
      for (size_t i = 0; i < magnitudes.size(); ++i) {
        const auto magnitude = (std::max)(xy[2 * i] & 0x7fff, xy[2 * i + 1] & 0x7fff);
        if (magnitude >= 0x7c00) return std::nullopt;
        magnitudes[i] = static_cast<uint16_t>(magnitude);
      }
      return median();
    };
    std::optional<uint16_t> result;
    if (guides) {
      result = uv(static_cast<const uint16_t*>(mapped));
    } else {
      const auto* pixels = static_cast<const uint32_t*>(mapped);
      const auto* other = reference ? static_cast<const uint32_t*>(reference) : pixels + magnitudes.size();
      const unsigned bits = format_ == DXGI_FORMAT_R10G10B10A2_UNORM ? 10 : 8;
      const auto mask = (1u << bits) - 1;
      for (size_t i = 0; i < magnitudes.size(); ++i) {
        unsigned difference = 0;
        for (unsigned shift = 0; shift < 3 * bits; shift += bits) {
          const auto a = (pixels[i] >> shift) & mask;
          const auto b = (other[i] >> shift) & mask;
          difference = (std::max)(difference, a > b ? a - b : b - a);
        }
        magnitudes[i] = static_cast<uint16_t>(difference << (10 - bits));
      }
      result = median();
      if (guide && has_guide_) {
        *guide = uv(static_cast<const uint16_t*>(mapped) + magnitudes.size() * 2);
      }
    }
    if (previous) {
      previous->readback_->Unmap(0, &written);
    }
    readback_->Unmap(0, &written);
    return result;
  }

  // A failed queue signal leaves the recorded copy potentially in flight.
  void Abandon() noexcept { readback_.Detach(); }

 private:
  static constexpr UINT WIDTH = 64, HEIGHT = 8;
  static constexpr UINT PITCH = WIDTH * 2 * sizeof(uint16_t);
  static_assert(PITCH % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT == 0);
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  bool single_color_ = false, has_guide_ = false;
  Microsoft::WRL::ComPtr<ID3D12Resource> readback_;

  static bool Packed(DXGI_FORMAT format) noexcept {
    switch (format) {
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return true;
      default: return false;
    }
  }

  bool Allocate(ID3D12Device* device) noexcept {
    if (readback_ != nullptr) return true;
    constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    constexpr D3D12_RESOURCE_DESC buffer{
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = 2 * PITCH * HEIGHT,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {.Count = 1},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_)));
  }

  bool RecordCrop(ID3D12Device* device, ID3D12GraphicsCommandList* commands,
                  const standalone_xefg::streamline::Texture& source, InputMotion::Metric metric, UINT destination) noexcept {
    const auto extent = source.extent;
    if (!device || !commands || !source.texture || extent.x < WIDTH || extent.y < HEIGHT) return false;
    const auto image = source.texture->GetDesc();
    const auto offset = source.offset;
    if (image.SampleDesc.Count != 1 || image.Width < extent.x || image.Height < extent.y
        || offset.x > image.Width - extent.x || offset.y > image.Height - extent.y) return false;
    if (metric == InputMotion::Metric::COLOR ? !Packed(image.Format) : image.Format != DXGI_FORMAT_R16G16_FLOAT) return false;
    if (!Allocate(device)) return false;
    if (destination == 0) format_ = image.Format;

    const auto left = offset.x + (extent.x - WIDTH) / 3;
    const auto top = offset.y + (extent.y - HEIGHT) / 3;
    const D3D12_BOX region{left, top, 0, left + WIDTH, top + HEIGHT, 1};
    D3D12_RESOURCE_BARRIER transition{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {source.texture, 0, source.state, D3D12_RESOURCE_STATE_COPY_SOURCE}};
    const bool change = (source.state & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0;
    if (change) {
      commands->ResourceBarrier(1, &transition);
    }
    Copy(commands, source.texture, region, destination, image.Format);
    if (change) {
      std::swap(transition.Transition.StateBefore, transition.Transition.StateAfter);
      commands->ResourceBarrier(1, &transition);
    }
    return true;
  }

  void Copy(ID3D12GraphicsCommandList* commands, ID3D12Resource* texture, const D3D12_BOX& region,
            UINT offset, DXGI_FORMAT format) const noexcept {
    const D3D12_TEXTURE_COPY_LOCATION source{
        .pResource = texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION destination{
        .pResource = readback_.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = {.Offset = offset, .Footprint = {.Format = format, .Width = WIDTH,
                                                           .Height = HEIGHT, .Depth = 1, .RowPitch = PITCH}}};
    commands->CopyTextureRegion(&destination, 0, 0, 0, &source, &region);
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend
