/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include <include/reshade.hpp>
#include "../../utils/data.hpp"
#include "../../utils/hash.hpp"
#include "../brand.h"

namespace renodx::addons::dlss5::sr::dev_compute_dx11 {

struct Status {
  uint32_t generation = 0;
  bool enabled = false;
  uint32_t dispatches = 0;
  uint32_t frames = 0;
  uint32_t unknown = 0;
};

namespace internal {
using Microsoft::WRL::ComPtr;
namespace api = reshade::api;

struct Shader {
  uint32_t crc = 0;
  size_t bytes = 0;
};
// Creation can precede the diagnostic window. Never retain the bytecode or
// a reference to the shader. CSGetShader resolves the actual dispatch state.
inline utils::data::ParallelFlatHashMap<uint64_t, Shader, std::shared_mutex> shaders;

struct Readback {
  ComPtr<ID3D11Buffer> staging;
  Status stamp;
  uint64_t sequence = 0;
  uint32_t crc = 0;
};
// One luminance and one sharpening pass per recorded frame. Never retain
// the game's context, constant buffer, or a mapping after the callback.
using Readbacks = std::array<Readback, 6>;

struct Capture {
  std::shared_mutex mutex;
  Status status;
  ULONGLONG deadline = 0;
  uint64_t device = 0;
  uint64_t swapchain = 0;
  std::vector<uint64_t> resources;
  Readbacks pending;
  uint32_t sampled = 0;
  uint32_t drain_attempts = 0;
  std::atomic_bool armed = false;

  bool Active(Readbacks& retired) {
    if (status.enabled && GetTickCount64() >= deadline) Disable(retired);
    return status.enabled;
  }
  void Disable(Readbacks& retired) {
    status.enabled = false;
    armed.store(false, std::memory_order_release);
    resources.clear();
    // Releasing the last buffer reference may enter the driver or ReShade.
    // Move it to a caller-local batch that outlives the capture lock.
    retired.swap(pending);
  }
};
inline Capture capture;

inline bool IsDx11(api::device* device) {
  return device != nullptr && device->get_api() == api::device_api::d3d11;
}

inline void OnInitPipeline(api::device* device, api::pipeline_layout, uint32_t count,
                           const api::pipeline_subobject* objects, api::pipeline pipeline) {
  if (!IsDx11(device) || pipeline.handle == 0 || !objects) return;
  for (uint32_t i = 0; i < count; ++i) {
    const auto& object = objects[i];
    if (object.type != api::pipeline_subobject_type::compute_shader || object.count != 1 || !object.data) continue;
    const auto& cs = *static_cast<const api::shader_desc*>(object.data);
    if (!cs.code || !cs.code_size) return;
    try {
      if (shaders.size() >= 8192) {
        shaders.erase(pipeline.handle);
        return;
      }
      const auto crc = utils::hash::ComputeCRC32(static_cast<const uint8_t*>(cs.code), cs.code_size);
      shaders.insert_or_assign(pipeline.handle, Shader{crc, cs.code_size});
    } catch (...) {
      // A missing entry is reported as unknown. No shader is replaced.
      shaders.erase(pipeline.handle);
    }
  }
}

inline void OnDestroyPipeline(api::device* device, api::pipeline pipeline) {
  if (IsDx11(device)) shaders.erase(pipeline.handle);
}

// IDs are local to a window. A destroyed object's address can be reused
// immediately, so retire its number without shifting any other IDs.
inline void OnDestroyResource(api::device* device, api::resource resource) {
  if (!capture.armed.load(std::memory_order_acquire) || !IsDx11(device)) return;
  std::unique_lock lock(capture.mutex);
  if (!capture.status.enabled) return;
  const auto it = std::ranges::find(capture.resources, resource.handle);
  if (it != capture.resources.end()) *it = 0;
}

inline uint32_t ResourceId(uint32_t generation, ID3D11Resource* object) {
  if (!object) return 0;
  const auto key = reinterpret_cast<uintptr_t>(object);
  std::unique_lock lock(capture.mutex);
  if (generation != capture.status.generation || !capture.status.enabled) return 0;
  auto& ids = capture.resources;
  const auto it = std::ranges::find(ids, key);
  if (it != ids.end()) return static_cast<uint32_t>(it - ids.begin()) + 1;
  if (ids.size() >= 8192) return 0;
  ids.push_back(key);
  return static_cast<uint32_t>(ids.size());
}

inline void OnDestroySwapchain(api::swapchain* chain, bool) {
  if (!capture.armed.load(std::memory_order_acquire) || !chain || !IsDx11(chain->get_device())) return;
  const auto swapchain = chain->get_native();
  Readbacks retired;
  std::unique_lock lock(capture.mutex);
  if (capture.swapchain == swapchain) capture.Disable(retired);
}

// Keep each ReShade log message bounded even when UE leaves high slots bound.
struct Record {
  Status stamp;
  uint64_t sequence = 0;
  std::string slots;

  void Write(const std::string& text) const {
    const auto line = std::format(NR_NEXUS_NAME ": SR_CS11 g={} f={} n={} {}",
                                  stamp.generation, stamp.frames + 1, stamp.dispatches, text);
    reshade::log::message(reshade::log::level::info, line.c_str());
  }
  void Add(std::string entry) {
    if (slots.size() + entry.size() > 800) {
      Write(slots);
      slots.clear();
    }
    if (!slots.empty()) slots += ' ';
    slots += entry;
  }
  void View(char kind, UINT index, ID3D11View* view, DXGI_FORMAT format, UINT dimension,
            UINT mip, UINT levels, UINT slice, UINT slices) {
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    const auto id = ResourceId(stamp.generation, resource.Get());
    auto entry = std::format("{}{}=#{}:fmt{}:dim{}", kind, index, id, unsigned(format), dimension);
    ComPtr<ID3D11Texture2D> texture;
    if (SUCCEEDED(resource.As(&texture))) {
      D3D11_TEXTURE2D_DESC desc{};
      texture->GetDesc(&desc);
      entry += std::format(":{}x{}:m{}+{}:a{}+{}:r{}:s{}", std::max(1u, desc.Width >> mip),
                           std::max(1u, desc.Height >> mip), mip, levels == UINT_MAX ? desc.MipLevels - mip : levels,
                           slice, slices == UINT_MAX ? desc.ArraySize - slice : slices, unsigned(desc.Format), desc.SampleDesc.Count);
    }
    Add(std::move(entry));
  }
};

inline void QueueConstants(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Buffer* buffer,
                           const Record& record, Shader cs) {
  // Only these two observed UE FSR2 shaders have a known b0 contract.
  // Dispatch ordinals can move as unrelated effects enter or leave a frame.
  const bool luminance = cs.crc == 0x0ded57abu && cs.bytes == 22400;
  const bool sharpen = cs.crc == 0x0a8cb43eu && cs.bytes == 14300;
  if ((!luminance && !sharpen) || record.stamp.frames >= 3) return;
  const auto slot = record.stamp.frames * 2 + unsigned(sharpen);
  {
    std::unique_lock lock(capture.mutex);
    if (!capture.status.enabled || capture.status.generation != record.stamp.generation
        || (capture.sampled & (1u << slot)) != 0) return;
    capture.sampled |= (1u << slot);
  }
  // D3D11 constant buffers require a full copy. Read only the 144-byte
  // FSR2 parameter block from staging, excluding unrelated trailing data.
  const D3D11_BUFFER_DESC desc{.ByteWidth = 256, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
  Readback sample{.stamp = record.stamp, .sequence = record.sequence, .crc = cs.crc};
  const auto result = device->CreateBuffer(&desc, nullptr, &sample.staging);
  if (FAILED(result)) {
    record.Write(std::format("b0_create={:08x} seq={}", uint32_t(result), record.sequence));
    return;
  }
  context->CopyResource(sample.staging.Get(), buffer);
  std::unique_lock lock(capture.mutex);
  if (capture.status.enabled && capture.status.generation == record.stamp.generation) {
    capture.pending[slot] = std::move(sample);
  }
}

inline bool ReadConstants(const Readback& sample, bool last) {
  // Resolve the unique immediate context of the device that made the
  // staging copy. A presentation proxy need not expose that context.
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  sample.staging->GetDevice(&device);
  device->GetImmediateContext(&context);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const auto result = context->Map(sample.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING && !last) return false;
  const Record record{.stamp = sample.stamp, .sequence = sample.sequence};
  if (FAILED(result)) {
    record.Write(std::format("b0_map={:08x} seq={}", uint32_t(result), sample.sequence));
    return true;
  }
  std::array<uint32_t, 36> words;
  std::memcpy(words.data(), mapped.pData, sizeof(words));
  context->Unmap(sample.staging.Get(), 0);
  auto line = std::format("b0_crc={:08x} seq={}", sample.crc, sample.sequence);
  const auto graph = rhi11::frames.Read(sample.sequence);
  if (graph.context) {
    const auto& values = graph.values;
    line += std::format(" graph={} jitter={},{} mv={},{} pre={} ms={} sharpen={} reset={}",
        graph.context, values.jitter_x, values.jitter_y, values.scale_x, values.scale_y,
        values.pre_exposure, values.milliseconds, values.sharpen, values.reset);
  }
  for (size_t i = 0; i < words.size(); ++i) line += std::format(" {}={:08x}", i * sizeof(uint32_t), words[i]);
  record.Write(line);
  return true;
}

inline void OnPresent(api::command_queue*, api::swapchain* chain, const api::rect*, const api::rect*,
                      uint32_t, const api::rect*) {
  if (!capture.armed.load(std::memory_order_acquire) || !chain || !IsDx11(chain->get_device())) return;
  const auto device = chain->get_device()->get_native();
  const auto swapchain = chain->get_native();
  Readbacks work;
  uint32_t generation = 0;
  bool last = false;
  {
    std::unique_lock lock(capture.mutex);
    if (!capture.Active(work)) return;
    if (capture.device == 0) {
      capture.device = device;
      capture.swapchain = swapchain;
      return;
    }
    if (device != capture.device || swapchain != capture.swapchain) return;
    if (capture.status.frames < 3) ++capture.status.frames;
    else last = ++capture.drain_attempts >= 4;
    generation = capture.status.generation;
    work.swap(capture.pending);
  }
  for (auto& sample : work) {
    if (!sample.staging) continue;
    try {
      if (!ReadConstants(sample, last)) continue;
    } catch (...) {
      // Logging failures must not escape the Present callback.
    }
    sample.staging.Reset();
  }
  Readbacks retired;
  std::unique_lock lock(capture.mutex);
  if (!capture.status.enabled || capture.status.generation != generation) return;
  for (size_t i = 0; i < work.size(); ++i) {
    if (work[i].staging) capture.pending[i] = std::move(work[i]);
  }
  if (capture.status.frames >= 3 && (last || std::ranges::none_of(capture.pending, [](const auto& item) {
        return item.staging != nullptr;
      }))) capture.Disable(retired);
}

struct Bindings {
  std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> inputs{};
  std::array<ID3D11UnorderedAccessView*, D3D11_1_UAV_SLOT_COUNT> outputs{};
  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> constants{};
  ~Bindings() {
    for (auto* view : inputs) if (view) view->Release();
    for (auto* view : outputs) if (view) view->Release();
    for (auto* buffer : constants) if (buffer) buffer->Release();
  }
};

inline void Describe(ID3D11DeviceContext* context, Record& record, Shader cs, UINT x, UINT y, UINT z) {
  Bindings bound;
  ComPtr<ID3D11Device> device;
  context->GetDevice(&device);
  const auto level = device->GetFeatureLevel();
  const UINT uavs = level >= D3D_FEATURE_LEVEL_11_1 ? D3D11_1_UAV_SLOT_COUNT
                    : level >= D3D_FEATURE_LEVEL_11_0 ? D3D11_PS_CS_UAV_REGISTER_COUNT : D3D11_CS_4_X_UAV_REGISTER_COUNT;
  context->CSGetShaderResources(0, static_cast<UINT>(bound.inputs.size()), bound.inputs.data());
  context->CSGetUnorderedAccessViews(0, uavs, bound.outputs.data());
  constexpr UINT COUNT = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
  std::array<UINT, COUNT> first{}, counts{};
  ComPtr<ID3D11DeviceContext1> ranged;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&ranged)))) {
    ranged->CSGetConstantBuffers1(0, COUNT, bound.constants.data(), first.data(), counts.data());
  } else {
    context->CSGetConstantBuffers(0, COUNT, bound.constants.data());
  }
  const auto count = [](const auto& slots) { return std::ranges::count_if(slots, [](auto* value) { return value != nullptr; }); };
  record.Write(std::format("crc={:08x} bytes={} grid={}x{}x{} srv={} uav={} cb={} cb1={} seq={}",
      cs.crc, cs.bytes, x, y, z, count(bound.inputs), count(bound.outputs), count(bound.constants), int(ranged != nullptr),
      record.sequence));
  for (UINT i = 0; i < bound.inputs.size(); ++i) {
    auto* view = bound.inputs[i];
    if (!view) continue;
    D3D11_SHADER_RESOURCE_VIEW_DESC d{};
    view->GetDesc(&d);
    UINT mip = 0, levels = 1, slice = 0, slices = 1;
    if (d.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
      mip = d.Texture2D.MostDetailedMip;
      levels = d.Texture2D.MipLevels;
    } else if (d.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) {
      mip = d.Texture2DArray.MostDetailedMip;
      levels = d.Texture2DArray.MipLevels;
      slice = d.Texture2DArray.FirstArraySlice;
      slices = d.Texture2DArray.ArraySize;
    } else if (d.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY) {
      slice = d.Texture2DMSArray.FirstArraySlice;
      slices = d.Texture2DMSArray.ArraySize;
    } else if (d.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE) {
      mip = d.TextureCube.MostDetailedMip;
      levels = d.TextureCube.MipLevels;
      slices = 6;
    } else if (d.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBEARRAY) {
      mip = d.TextureCubeArray.MostDetailedMip;
      levels = d.TextureCubeArray.MipLevels;
      slice = d.TextureCubeArray.First2DArrayFace;
      slices = d.TextureCubeArray.NumCubes == UINT_MAX ? UINT_MAX : 6u * d.TextureCubeArray.NumCubes;
    }
    record.View('t', i, view, d.Format, d.ViewDimension, mip, levels, slice, slices);
  }
  for (UINT i = 0; i < uavs; ++i) {
    auto* view = bound.outputs[i];
    if (!view) continue;
    D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
    view->GetDesc(&d);
    const bool array = d.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
    const UINT mip = array ? d.Texture2DArray.MipSlice : d.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D ? d.Texture2D.MipSlice : 0;
    record.View('u', i, view, d.Format, d.ViewDimension, mip, 1, array ? d.Texture2DArray.FirstArraySlice : 0,
                array ? d.Texture2DArray.ArraySize : 1);
  }
  for (UINT i = 0; i < COUNT; ++i) {
    auto* buffer = bound.constants[i];
    if (!buffer) continue;
    D3D11_BUFFER_DESC d{};
    buffer->GetDesc(&d);
    const auto offset = first[i] * 16u;
    const auto bytes = ranged ? std::min(counts[i] * 16u, d.ByteWidth - std::min(d.ByteWidth, offset)) : d.ByteWidth;
    if (i == 0 && d.ByteWidth == 256 && offset == 0 && bytes == 256 && (d.BindFlags & D3D11_BIND_CONSTANT_BUFFER)) {
      QueueConstants(device.Get(), context, buffer, record, cs);
    }
    record.Add(std::format("b{}=#{}:bytes{}:range{}+{}", i, ResourceId(record.stamp.generation, buffer), d.ByteWidth, offset, bytes));
  }
  if (!record.slots.empty()) record.Write(record.slots);
}

inline bool OnDispatch(api::command_list* commands, uint32_t x, uint32_t y, uint32_t z) {
  if (!capture.armed.load(std::memory_order_acquire) || !commands || !IsDx11(commands->get_device())) return false;
  const auto device = commands->get_device()->get_native();
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(commands->get_native());
  if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
  ComPtr<ID3D11ComputeShader> shader;
  context->CSGetShader(&shader, nullptr, nullptr);
  Shader cs;
  shaders.if_contains(reinterpret_cast<uintptr_t>(shader.Get()), [&](const auto& entry) { cs = entry.second; });
  Record record;
  Readbacks retired;
  {
    std::unique_lock lock(capture.mutex);
    if (!capture.Active(retired) || capture.status.frames >= 3 || !capture.device || device != capture.device) return false;
    if (!cs.bytes) ++capture.status.unknown;
    ++capture.status.dispatches;
    record.stamp = capture.status;
  }
  bool failed = false;
  try {
    record.sequence = rhi11::LatestSequence();
    Describe(context, record, cs, x, y, z);
  } catch (...) {
    failed = true;
  }
  if (failed || record.stamp.dispatches >= 512) {
    std::unique_lock lock(capture.mutex);
    if (capture.status.generation == record.stamp.generation) capture.Disable(retired);
  }
  return false;
}
}  // namespace internal

inline Status Arm() {
  auto& state = internal::capture;
  internal::Readbacks retired;
  std::unique_lock lock(state.mutex);
  state.Disable(retired);
  state.status = {.generation = state.status.generation + 1, .enabled = true};
  state.device = state.swapchain = 0;
  state.sampled = state.drain_attempts = 0;
  state.deadline = GetTickCount64() + 2000;
  state.armed.store(true, std::memory_order_release);
  return state.status;
}

inline Status Snapshot() {
  auto& state = internal::capture;
  internal::Readbacks retired;
  std::unique_lock lock(state.mutex);
  state.Active(retired);
  return state.status;
}

inline Status Stop() {
  auto& state = internal::capture;
  internal::Readbacks retired;
  std::unique_lock lock(state.mutex);
  state.Disable(retired);
  return state.status;
}

inline void Install() {
  reshade::register_event<reshade::addon_event::init_pipeline>(internal::OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(internal::OnDestroyPipeline);
  reshade::register_event<reshade::addon_event::destroy_resource>(internal::OnDestroyResource);
  reshade::register_event<reshade::addon_event::destroy_swapchain>(internal::OnDestroySwapchain);
  reshade::register_event<reshade::addon_event::present>(internal::OnPresent);
  reshade::register_event<reshade::addon_event::dispatch>(internal::OnDispatch);
}

inline void AbandonAtProcessExit() noexcept {
  for (auto& readback : internal::capture.pending) readback.staging.Detach();
}

inline void Uninstall() {
  Stop();
  reshade::unregister_event<reshade::addon_event::dispatch>(internal::OnDispatch);
  reshade::unregister_event<reshade::addon_event::present>(internal::OnPresent);
  reshade::unregister_event<reshade::addon_event::destroy_swapchain>(internal::OnDestroySwapchain);
  reshade::unregister_event<reshade::addon_event::destroy_resource>(internal::OnDestroyResource);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline>(internal::OnDestroyPipeline);
  reshade::unregister_event<reshade::addon_event::init_pipeline>(internal::OnInitPipeline);
  internal::shaders.clear();
}

}  // namespace renodx::addons::dlss5::sr::dev_compute_dx11
#endif
