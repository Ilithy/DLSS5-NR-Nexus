/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

#include <include/reshade.hpp>
#include "../../utils/data.hpp"
#include "../../utils/hash.hpp"
#include "compute_batch_dx11.hpp"
#include "fsr2.hpp"

namespace renodx::addons::dlss5::sr::rhi11 {

namespace api = reshade::api;
using Microsoft::WRL::ComPtr;

// A known UE permutation of the standalone FSR 2.0 SM5 graph. The shader
// identities only select a candidate. Require the complete pass order,
// dispatch sizes, subresources, and producer/consumer links on this frame.
struct Kernel {
  uint32_t crc;
  uint32_t bytes;
  uint32_t group;
  bool display;
};
inline constexpr std::array KERNELS = {
    Kernel{0x0ded57ab, 22400, 64, false},  // luminance pyramid
    Kernel{0x0d4f84d1, 1632, 8, false},    // prepare input color
    Kernel{0xe82bebb4, 3688, 8, false},    // reconstruct previous depth
    Kernel{0x7cefa513, 2204, 8, false},    // depth clip
    Kernel{0x6a393ad3, 6172, 8, false},    // lock
    Kernel{0x4b2e0725, 28248, 8, true},    // accumulate for sharpening
    Kernel{0x0a8cb43e, 14300, 16, true},   // RCAS writes the application surface
};
inline constexpr uint32_t UNKNOWN = static_cast<uint32_t>(KERNELS.size());
static_assert(KERNELS.size() == ComputeBatchDx11::CAPACITY + 1);
inline utils::data::ParallelFlatHashMap<uint64_t, uint32_t, std::shared_mutex> known_shaders;

inline void OnPipeline(api::device* device, api::pipeline_layout, uint32_t count,
                       const api::pipeline_subobject* objects, api::pipeline pipeline) {
  if (!device || device->get_api() != api::device_api::d3d11 || !objects || !pipeline.handle) return;
  for (uint32_t i = 0; i < count; ++i) {
    const auto& object = objects[i];
    if (object.type != api::pipeline_subobject_type::compute_shader || object.count != 1 || !object.data) continue;
    const auto& cs = *static_cast<const api::shader_desc*>(object.data);
    if (!cs.code) return;
    for (uint32_t step = 0; step < UNKNOWN; ++step) {
      const auto& kernel = KERNELS[step];
      if (kernel.bytes == cs.code_size
          && kernel.crc == utils::hash::ComputeCRC32(static_cast<const uint8_t*>(cs.code), cs.code_size)) {
        try {
          known_shaders.insert_or_assign(pipeline.handle, step);
        } catch (...) {
          known_shaders.erase(pipeline.handle);
        }
        return;
      }
    }
  }
}

inline void OnDestroyPipeline(api::device* device, api::pipeline pipeline) {
  if (device && device->get_api() == api::device_api::d3d11) {
    known_shaders.erase(pipeline.handle);
  }
}

inline bool Grid(const fsr2::Snapshot& graph, uint32_t step, UINT x, UINT y, UINT z) noexcept {
  if (step >= UNKNOWN || !x || !y || z != 1) return false;
  const auto& kernel = KERNELS[step];
  const auto area = kernel.display ? graph.display : graph.values.render;
  return x == (area.width + kernel.group - 1) / kernel.group && y == (area.height + kernel.group - 1) / kernel.group;
}

inline ComPtr<ID3D11Resource> Image(ID3D11View* view) noexcept {
  ComPtr<ID3D11Resource> image;
  if (view) view->GetResource(&image);
  return image;
}

inline bool SamePlane(ID3D11UnorderedAccessView* writer, ID3D11ShaderResourceView* input) noexcept {
  if (!writer || !input) return false;
  D3D11_UNORDERED_ACCESS_VIEW_DESC written{};
  D3D11_SHADER_RESOURCE_VIEW_DESC read{};
  writer->GetDesc(&written);
  input->GetDesc(&read);
  return written.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D && !written.Texture2D.MipSlice
      && read.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D && !read.Texture2D.MostDetailedMip
      && Image(writer).Get() == Image(input).Get();
}

inline bool Input(ID3D11ShaderResourceView* view, DXGI_FORMAT expected, fsr2::abi::Extent size,
                  ComPtr<ID3D11Resource>* image) noexcept {
  if (!view) return false;
  D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
  view->GetDesc(&desc);
  if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || desc.Texture2D.MostDetailedMip
      || desc.Format != expected) return false;
  *image = Image(view);
  ComPtr<ID3D11Texture2D> texture;
  if (FAILED(image->As(&texture))) return false;
  D3D11_TEXTURE2D_DESC actual{};
  texture->GetDesc(&actual);
  return actual.Width == size.width && actual.Height == size.height
      && actual.ArraySize == 1 && actual.SampleDesc.Count == 1;
}

struct Planes {
  ComPtr<ID3D11Resource> color, motion, depth, output;

  bool Resolve(ID3D11DeviceContext* context, const ComputeBatchDx11& batch, const fsr2::Snapshot& graph) noexcept {
    if (batch.Size() != ComputeBatchDx11::CAPACITY) return false;
    ComPtr<ID3D11ShaderResourceView> exposure;
    ComPtr<ID3D11ShaderResourceView> accumulated;
    ComPtr<ID3D11UnorderedAccessView> destination;
    context->CSGetShaderResources(0, 1, &exposure);
    context->CSGetShaderResources(1, 1, &accumulated);
    context->CSGetUnorderedAccessViews(0, 1, &destination);
    if (!destination || !SamePlane(batch.Uav(5, 0), accumulated.Get())
        || !SamePlane(batch.Uav(0, 3), exposure.Get())
        || !SamePlane(batch.Uav(0, 3), batch.Srv(1, 1)) || !SamePlane(batch.Uav(0, 3), batch.Srv(5, 0))
        || !SamePlane(batch.Uav(1, 1), batch.Srv(4, 2)) || !SamePlane(batch.Uav(1, 1), batch.Srv(5, 6))
        || !SamePlane(batch.Uav(2, 1), batch.Srv(3, 1)) || !SamePlane(batch.Uav(2, 1), batch.Srv(5, 2))) return false;

    // UE has already converted its packed velocity to the actual FSR motion
    // input. Use that and the original depth, never FSR's dilated history.
    if (!Input(batch.Srv(0, 0), DXGI_FORMAT_R16G16B16A16_FLOAT, graph.color, &color)
        || color.Get() != Image(batch.Srv(1, 0)).Get()
        || !Input(batch.Srv(2, 0), DXGI_FORMAT_R16G16_FLOAT, graph.motion, &motion)
        || !Input(batch.Srv(2, 1), DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, graph.depth, &depth)) return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
    destination->GetDesc(&desc);
    if (desc.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D || desc.Texture2D.MipSlice != 0
        || desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) return false;
    output = Image(destination.Get());
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(output.As(&texture))) return false;
    D3D11_TEXTURE2D_DESC actual{};
    texture->GetDesc(&actual);
    return actual.Width == graph.output.width && actual.Height == graph.output.height
        && actual.ArraySize == 1 && actual.SampleDesc.Count == 1
        && output.Get() != Image(accumulated.Get()).Get() && output != color && output != motion && output != depth
        && color != depth && color != motion && motion != depth;
  }
};

}  // namespace renodx::addons::dlss5::sr::rhi11
