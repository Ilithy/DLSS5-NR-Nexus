/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once
// Included in dlss5::internal by the native D3D12 state observer.
namespace native_renderer_root {

struct TextureSlot {
  uint32_t parameter = 0;
  uint32_t table_offset = 0;
  bool known = false;
};

struct Layout {
  struct Range {
    uint32_t space;
    uint32_t first;
    uint32_t count;
    uint32_t parameter;
    uint32_t offset;
  };

  // Keep fixed-size private data on the root signature. A partial layout
  // could make an ambiguous binding appear unique.
  std::array<Range, D3D12_MAX_ROOT_COST> ranges{};
  uint32_t count = 0;
  uint64_t constant_mask = 0;

  [[nodiscard]] TextureSlot Find(uint32_t space, uint32_t reg) const {
    TextureSlot result{};
    for (uint32_t i = 0; i < count; ++i) {
      const auto& range = ranges[i];
      if (space != range.space || reg < range.first || reg - range.first >= range.count) continue;
      const auto index = reg - range.first;
      if (result.known || index > UINT32_MAX - range.offset) return {};
      result = {.parameter = range.parameter, .table_offset = range.offset + index, .known = true};
    }
    return result;
  }
};

inline const GUID kLayoutGuid = ModuleScopedGuid(
    {0x0995de2a, 0x693d, 0x4294, {0xb5, 0x6b, 0xdb, 0x62, 0x51, 0x28, 0xb6, 0x7f}});

// The original device's CreateRootSignature actually accepted these bytes.
inline void OnCreate(ID3D12RootSignature* root, const void* bytes, size_t length) {
  if (root == nullptr || bytes == nullptr || length == 0) return;
  Microsoft::WRL::ComPtr<ID3D12VersionedRootSignatureDeserializer> parser;
  if (FAILED(D3D12CreateVersionedRootSignatureDeserializer(bytes, length, IID_PPV_ARGS(&parser)))) return;
  const auto* input = parser->GetUnconvertedRootSignatureDesc();
  if (input == nullptr) return;
  D3D12_ROOT_SIGNATURE_DESC1 root1{};
  if (input->Version == D3D_ROOT_SIGNATURE_VERSION_1_2) {
    root1.NumParameters = input->Desc_1_2.NumParameters;
    root1.pParameters = input->Desc_1_2.pParameters;
    root1.Flags = input->Desc_1_2.Flags;
  } else {
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* converted = nullptr;
    if (FAILED(parser->GetRootSignatureDescAtVersion(D3D_ROOT_SIGNATURE_VERSION_1_1, &converted))
        || converted == nullptr) return;
    root1 = converted->Desc_1_1;
  }
  if ((root1.Flags & D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS) != 0
      || root1.NumParameters > D3D12_MAX_ROOT_COST) return;
  Layout metadata;
  for (UINT i = 0; i < root1.NumParameters; ++i) {
    const auto& p = root1.pParameters[i];
    if (p.ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL
        && p.ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL) continue;
    if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
      metadata.constant_mask |= uint64_t{1} << i;
    } else if (p.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
      uint64_t next = 0;
      for (UINT j = 0; j < p.DescriptorTable.NumDescriptorRanges; ++j) {
        const auto& range = p.DescriptorTable.pDescriptorRanges[j];
        if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND) {
          next = range.OffsetInDescriptorsFromTableStart;
        }
        if (next >= UINT32_MAX || range.NumDescriptors == 0) return;
        if (range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV) {
          if (metadata.count == metadata.ranges.size()) return;
          metadata.ranges[metadata.count++] = {.space = range.RegisterSpace,
                                               .first = range.BaseShaderRegister,
                                               .count = range.NumDescriptors,
                                               .parameter = i,
                                               .offset = static_cast<uint32_t>(next)};
        }
        // APPEND advances over every preceding range, including CBVs and UAVs.
        next += range.NumDescriptors;
      }
    }
  }
  if (metadata.count != 0) {
    root->SetPrivateData(kLayoutGuid, sizeof(metadata), &metadata);
  }
}

inline Layout ActualBinding(ID3D12RootSignature* root) {
  Layout layout{};
  UINT size = sizeof(layout);
  if (root == nullptr || FAILED(root->GetPrivateData(kLayoutGuid, &size, &layout)) || size != sizeof(layout)) {
    return {};
  }
  return layout;
}

}  // namespace native_renderer_root

namespace native_renderer {
using native_hdr_pair::Image;

struct Pipeline {
  uint64_t identity = 0;
  std::array<native_renderer_shader::Register, 2> textures{};
  uint32_t count = 0;

  [[nodiscard]] explicit operator bool() const { return identity != 0; }
};

inline const GUID kPixel = ModuleScopedGuid(
    {0x9d504f47, 0xba38, 0x4ad1, {0x89, 0x29, 0x60, 0x57, 0xe6, 0xff, 0x36, 0x21}});
// Descriptor views can predate the first SDK request. Graphics commands
// need observation only once an eligible consumer actually exists.
inline std::atomic_bool has_output_pipeline = false;
inline std::atomic_bool has_renderer = false;
inline constexpr UINT8 kRgbWrites = D3D12_COLOR_WRITE_ENABLE_RED
                                    | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;

inline Pipeline BoundPipeline(ID3D12PipelineState* state) {
  Pipeline known;
  UINT length = sizeof(known);
  if (state != nullptr && SUCCEEDED(state->GetPrivateData(kPixel, &length, &known)) && length == sizeof(known)) {
    return known;
  }
  return {};
}

// Match the actual successful graphics PSO, including replacements below
// the host's pipeline event. A shader name or a requested PSO is insufficient.
inline void OnGraphicsPipeline(ID3D12PipelineState* state, const D3D12_SHADER_BYTECODE& shader,
                               const D3D12_RENDER_TARGET_BLEND_DESC& target, UINT target_count, DXGI_FORMAT format,
                               const D3D12_DEPTH_STENCIL_DESC& depth, UINT sample_mask, UINT sample_count,
                               D3D12_PRIMITIVE_TOPOLOGY_TYPE primitive) {
  const bool output = format == DXGI_FORMAT_R10G10B10A2_UNORM;
  if (state == nullptr || shader.pShaderBytecode == nullptr || target_count != 1
      || (!output && format != DXGI_FORMAT_R16G16B16A16_FLOAT)
      || target.BlendEnable || target.LogicOpEnable || (target.RenderTargetWriteMask & kRgbWrites) != kRgbWrites
      || (output && target.RenderTargetWriteMask != D3D12_COLOR_WRITE_ENABLE_ALL)
      || depth.DepthEnable || depth.StencilEnable || sample_mask != UINT_MAX || sample_count != 1
      || primitive != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE) return;
  const auto bindings = native_renderer_shader::Read(
      {static_cast<const std::byte*>(shader.pShaderBytecode), shader.BytecodeLength});
  if (bindings.count == 0 || (output && bindings.count != 1)) return;

  // Native and host creation notifications can describe the same PSO.
  // The identity belongs to that live object, even if two PSOs share code.
  static std::mutex mutex;
  static uint64_t next_identity = 0;
  std::lock_guard lock(mutex);
  if (BoundPipeline(state)) return;
  const Pipeline pipeline{.identity = ++next_identity, .textures = bindings.textures, .count = bindings.count};
  if (SUCCEEDED(state->SetPrivateData(kPixel, sizeof(pipeline), &pipeline)) && output) {
    has_output_pipeline.store(true, std::memory_order_release);
  }
}

inline void OnHostPipeline(reshade::api::device* device, reshade::api::pipeline_layout,
                           uint32_t count, const reshade::api::pipeline_subobject* objects, reshade::api::pipeline pipeline) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12
      || pipeline.handle == 0 || objects == nullptr) return;
  using Kind = reshade::api::pipeline_subobject_type;
  D3D12_SHADER_BYTECODE ps{};
  D3D12_RENDER_TARGET_BLEND_DESC blend{};
  D3D12_DEPTH_STENCIL_DESC depth{};
  DXGI_FORMAT target = DXGI_FORMAT_UNKNOWN;
  uint32_t samples = 0, mask = UINT_MAX;
  auto topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
  bool has_blend = false, has_depth = false;
  for (uint32_t i = 0; i < count; ++i) {
    const auto& item = objects[i];
    if (item.count == 0 || item.data == nullptr) continue;
    if (item.type == Kind::pixel_shader && item.count == 1) {
      const auto* shader = static_cast<const reshade::api::shader_desc*>(item.data);
      ps = {shader->code, shader->code_size};
    } else if (item.type == Kind::blend_state && item.count == 1) {
      const auto* source = static_cast<const reshade::api::blend_desc*>(item.data);
      blend.BlendEnable = source->blend_enable[0];
      blend.LogicOpEnable = source->logic_op_enable[0];
      blend.RenderTargetWriteMask = source->render_target_write_mask[0];
      has_blend = !source->alpha_to_coverage_enable;
    } else if (item.type == Kind::depth_stencil_state && item.count == 1) {
      const auto* source = static_cast<const reshade::api::depth_stencil_desc*>(item.data);
      depth.DepthEnable = source->depth_enable;
      depth.StencilEnable = source->stencil_enable;
      has_depth = true;
    } else if (item.type == Kind::render_target_formats) {
      if (item.count != 1) return;
      target = static_cast<DXGI_FORMAT>(*static_cast<const reshade::api::format*>(item.data));
    } else if (item.type == Kind::sample_mask && item.count == 1) {
      mask = *static_cast<const uint32_t*>(item.data);
    } else if (item.type == Kind::sample_count && item.count == 1) {
      samples = *static_cast<const uint32_t*>(item.data);
    } else if (item.type == Kind::primitive_topology && item.count == 1) {
      const auto actual = *static_cast<const reshade::api::primitive_topology*>(item.data);
      if (actual == reshade::api::primitive_topology::triangle_list
          || actual == reshade::api::primitive_topology::triangle_strip) {
        topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      }
    } else if (item.type == Kind::geometry_shader || item.type == Kind::domain_shader || item.type == Kind::hull_shader
               || item.type == Kind::mesh_shader || item.type == Kind::amplification_shader) {
      const auto* shader = static_cast<const reshade::api::shader_desc*>(item.data);
      if (shader->code_size != 0) return;
    }
  }
  if (has_blend && has_depth) {
    // ReShade emits this on the currently accepted PSO, not at create-request
    // time; this also includes application PSO streams on the public host.
    OnGraphicsPipeline(reinterpret_cast<ID3D12PipelineState*>(pipeline.handle),
                       ps, blend, 1, target, depth, mask, samples, topology);
  }
}

// A descriptor never owns the texture. Keep its generation and shape, not
// an unretained COM address that might already have been recycled.
struct Plane {
  Image image = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0;
  uint32_t height = 0;
  [[nodiscard]] explicit operator bool() const { return image != 0; }
};

struct View {
  Plane plane;
  uint64_t version = 0;
};

struct Device {
  reshade::api::device* host = nullptr;
  std::atomic_uint32_t requested = 0;
  std::atomic_uint64_t extent = 0;

  void Request(uint32_t width, uint32_t height) {
    extent.store((uint64_t{width} << 32) | height, std::memory_order_relaxed);
    // Allow the next producer and one concurrent recording. Do not let
    // requests accumulate across loading screens or when FG stops.
    requested.store(2, std::memory_order_release);
  }

  bool Reserve(const Plane& target) {
    auto left = requested.load(std::memory_order_acquire);
    if (extent.load(std::memory_order_relaxed) != ((uint64_t{target.width} << 32) | target.height)) return false;
    while (left && !requested.compare_exchange_weak(left, left - 1, std::memory_order_acq_rel)) {
    }
    return left != 0;
  }

  std::atomic<void**> graphics_table = nullptr;
  std::shared_mutex mutex;
  std::unordered_map<SIZE_T, View> descriptors;
  uint64_t next_descriptor = 0;
};

inline const GUID kAllocation = ModuleScopedGuid(
    {0xea62d20e, 0x8cbd, 0x4f81, {0xb8, 0x62, 0x95, 0x7c, 0x27, 0xfc, 0x85, 0xa0}});
inline std::shared_mutex device_mutex;
inline std::unordered_map<ID3D12Device*, std::shared_ptr<Device>> devices;
inline std::atomic_uint64_t next_allocation = 0;

inline std::shared_ptr<Device> FindDevice(ID3D12Device* device) {
  std::shared_lock lock(device_mutex);
  auto at = devices.find(device);
  if (at != devices.end()) return at->second;
  return {};
}

inline Image Identity(ID3D12Resource* resource) {
  Image image = 0;
  UINT size = sizeof(image);
  if (resource == nullptr || FAILED(resource->GetPrivateData(kAllocation, &size, &image))
      || size != sizeof(image)) return 0;
  return image;
}

inline Plane Texture(ID3D12Resource* resource, DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN) {
  if (!resource) return {};
  const auto desc = resource->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.MipLevels != 1 || desc.DepthOrArraySize != 1
      || desc.SampleDesc.Count != 1 || desc.Width == 0 || desc.Width > UINT32_MAX || desc.Height == 0
      || (desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM && desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT
          && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
      || (format != DXGI_FORMAT_UNKNOWN && format != desc.Format)) return {};
  auto image = Identity(resource);
  if (!image) {
    std::unique_lock lock(device_mutex);
    image = Identity(resource);
    if (!image) {
      image = ++next_allocation;
      if (FAILED(resource->SetPrivateData(kAllocation, sizeof(image), &image))) return {};
    }
  }
  return {image, desc.Format, static_cast<uint32_t>(desc.Width), desc.Height};
}

inline void OnView(Device* owner, SIZE_T cpu, const Plane& plane) {
  std::unique_lock lock(owner->mutex);
  if (plane)
    owner->descriptors.insert_or_assign(cpu, View{plane, ++owner->next_descriptor});
  else
    owner->descriptors.erase(cpu);
}

inline void OnCopies(Device* owner, ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                     std::span<const D3D12_CPU_DESCRIPTOR_HANDLE> destinations, const UINT* dst_counts,
                     std::span<const D3D12_CPU_DESCRIPTOR_HANDLE> sources, const UINT* src_counts) {
  if ((type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV && type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
      || sources.empty() || destinations.empty()) return;
  const UINT stride = device->GetDescriptorHandleIncrementSize(type);
  std::unique_lock lock(owner->mutex);
  size_t source_index = 0;
  UINT source_offset = 0;
  for (size_t dest_index = 0; dest_index < destinations.size(); ++dest_index) {
    const UINT destination_count = (dst_counts != nullptr ? dst_counts[dest_index] : 1);
    for (UINT dest_offset = 0; dest_offset < destination_count; ++dest_offset) {
      while (source_index < sources.size() && source_offset >= (src_counts != nullptr ? src_counts[source_index] : 1)) {
        ++source_index;
        source_offset = 0;
      }
      const SIZE_T dest = destinations[dest_index].ptr + static_cast<SIZE_T>(dest_offset) * stride;
      if (source_index < sources.size()) {
        const SIZE_T source = sources[source_index].ptr + static_cast<SIZE_T>(source_offset++) * stride;
        const auto found = owner->descriptors.find(source);
        if (found != owner->descriptors.end()) {
          auto copied = found->second;
          copied.version = ++owner->next_descriptor;
          owner->descriptors.insert_or_assign(dest, copied);
          continue;
        }
      }
      owner->descriptors.erase(dest);
    }
  }
}

inline View ReadView(Device* owner, SIZE_T slot) {
  if (slot == 0) return {};
  std::shared_lock lock(owner->mutex);
  const auto at = owner->descriptors.find(slot);
  return at == owner->descriptors.end() ? View{} : at->second;
}

}  // namespace native_renderer
