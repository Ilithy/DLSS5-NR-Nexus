/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <atomic>
#include <cstdint>

#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d12.h>
#include <include/reshade.hpp>

#include "standalone_camera_source.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source {

struct Dx11CpuEventCounts {
  uint64_t initial_data = 0;
  uint64_t immediate_updates_seen = 0;
  uint64_t deferred_updates_recorded = 0;
  uint64_t write_maps_seen = 0;
};

inline DeviceQueue SourceIdentity(reshade::api::command_queue* queue) {
  if (queue == nullptr) return {};
  return {.device = queue->get_device()->get_native(), .queue = queue->get_native()};
}

namespace internal {

namespace api = reshade::api;

inline std::atomic_uint64_t d11_initial_data = 0;
inline std::atomic_uint64_t d11_immediate_updates = 0;
inline std::atomic_uint64_t d11_deferred_updates = 0;
inline std::atomic_uint64_t d11_write_maps = 0;

template <typename Callback>
void Observe(Callback&& callback) noexcept {
  if (!observer.Enabled()) return;
  try {
    callback();
  } catch (...) {
    // An interrupted observation can no longer account for all mutations.
    observer.Clear();
  }
}

inline uint64_t ListKey(api::command_list* list) { return reinterpret_cast<uintptr_t>(list); }

inline std::shared_ptr<void> HoldDepth(uint64_t resource) {
  if (resource == 0) return {};
  auto* native = reinterpret_cast<IUnknown*>(resource);
  auto reference = std::shared_ptr<DepthReference>(new DepthReference(native), &RetireDepthReference);
  return {std::move(reference), native};
}

inline std::optional<Dx11DepthSubresource> ReadDx11DepthSubresource(ID3D11DepthStencilView* view) {
  if (view == nullptr) return {};
  D3D11_DEPTH_STENCIL_VIEW_DESC desc;
  view->GetDesc(&desc);
  if (desc.Format == DXGI_FORMAT_UNKNOWN) return {};
  constexpr UINT read_only_flags = D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL;
  Dx11DepthSubresource subresource{.format = static_cast<uint32_t>(desc.Format),
                                   .dimension = static_cast<uint32_t>(desc.ViewDimension),
                                   .flags = desc.Flags & ~read_only_flags};
  switch (desc.ViewDimension) {
    case D3D11_DSV_DIMENSION_TEXTURE1D:
      subresource.mip = desc.Texture1D.MipSlice;
      break;
    case D3D11_DSV_DIMENSION_TEXTURE1DARRAY:
      subresource.mip = desc.Texture1DArray.MipSlice;
      subresource.first_slice = desc.Texture1DArray.FirstArraySlice;
      subresource.slice_count = desc.Texture1DArray.ArraySize;
      break;
    case D3D11_DSV_DIMENSION_TEXTURE2D:
      subresource.mip = desc.Texture2D.MipSlice;
      break;
    case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
      subresource.mip = desc.Texture2DArray.MipSlice;
      subresource.first_slice = desc.Texture2DArray.FirstArraySlice;
      subresource.slice_count = desc.Texture2DArray.ArraySize;
      break;
    case D3D11_DSV_DIMENSION_TEXTURE2DMS:
      break;
    case D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY:
      subresource.first_slice = desc.Texture2DMSArray.FirstArraySlice;
      subresource.slice_count = desc.Texture2DMSArray.ArraySize;
      break;
    default:
      return {};
  }
  if (subresource.slice_count == 0 || subresource.slice_count == UINT32_MAX) return {};
  return subresource;
}

inline DeviceQueue NativeQueueIdentity(ID3D12CommandQueue* queue) {
  const auto native_queue = reinterpret_cast<uintptr_t>(queue);
  if (const auto observed = observer.NativeQueueSource(native_queue)) return *observed;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) return {};
  return {.device = reinterpret_cast<uintptr_t>(device.Get()), .queue = native_queue};
}

inline uint64_t ObserveList(api::command_list* list) {
  auto* device = list->get_device();
  const uint64_t native_device = device->get_native();
  if (!observer.WatchesDevice(native_device)) return 0;
  const uint64_t id = ListKey(list);
  if (observer.HasList(id)) return id;
  const uint64_t native = list->get_native();
  if (native == 0) return 0;
  if (device->get_api() == api::device_api::d3d11) {
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    ListKind kind = ListKind::D11_FINISHED;
    if (SUCCEEDED(reinterpret_cast<IUnknown*>(native)->QueryInterface(IID_PPV_ARGS(&context)))) {
      kind = (context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE ? ListKind::D11_IMMEDIATE : ListKind::D11_DEFERRED);
    }
    observer.AddList(id, native, native_device, kind);
    return id;
  }
  if (device->get_api() == api::device_api::d3d12) {
    const auto type = reinterpret_cast<ID3D12CommandList*>(native)->GetType();
    observer.AddList(id, native, native_device,
                     type == D3D12_COMMAND_LIST_TYPE_DIRECT ? ListKind::D12_DIRECT : ListKind::D12_OTHER);
    return id;
  }
  return 0;
}

inline bool IsObservedBuffer(api::device_api backend, const api::resource_desc& desc) {
  if (desc.type != api::resource_type::buffer || desc.buffer.size < sizeof(Matrix) || desc.buffer.size > MAX_BUFFER_BYTES) return false;
  if (backend == api::device_api::d3d11) return (desc.usage & api::resource_usage::constant_buffer) != api::resource_usage::undefined;
  // D3D12 upload mappings and buffers writable by shaders cannot certify
  // the contents. Only explicit CPU data and same-queue execution can do so.
  return backend == api::device_api::d3d12 && desc.heap == api::memory_heap::gpu_only
         && (desc.usage & api::resource_usage::unordered_access) == api::resource_usage::undefined;
}

inline bool RememberBuffer(api::device* device, api::resource resource) {
  if (resource.handle == 0) return false;
  if (observer.HasBuffer(device->get_native(), resource.handle)) return true;
  const auto desc = device->get_resource_desc(resource);
  if (!IsObservedBuffer(device->get_api(), desc)) return false;
  observer.AddBuffer(device->get_native(), resource.handle, desc.buffer.size);
  return true;
}

inline void OnInitResource(api::device* device, const api::resource_desc& desc, const api::subresource_data* initial,
                           api::resource_usage, api::resource resource) noexcept {
  Observe([&] {
    if (device->get_api() != api::device_api::d3d11 || !observer.WatchesDevice(device->get_native())
        || !IsObservedBuffer(device->get_api(), desc)) return;
    observer.AddBuffer(device->get_native(), resource.handle, desc.buffer.size);
    if (initial != nullptr && initial->data != nullptr) {
      d11_initial_data.fetch_add(1, std::memory_order_relaxed);
      observer.Write(device->get_native(), 0, resource.handle, 0, desc.buffer.size, initial->data);
    }
  });
}

inline void OnDestroyResource(api::device* device, api::resource resource) noexcept {
  Observe([&] { observer.RemoveResource(device->get_native(), resource.handle); });
}

inline void OnDestroyView(api::device* device, api::resource_view view) noexcept {
  Observe([&] { observer.RemoveDepthView(device->get_native(), view.handle); });
}

inline void OnDestroyDevice(api::device* device) noexcept {
  Observe([&] { observer.RemoveDevice(device->get_native()); });
}

inline void OnDestroyQueue(api::command_queue* queue) noexcept {
  Observe([&] { observer.Forget(SourceIdentity(queue)); });
}

inline void OnInitList(api::command_list* list) noexcept {
  Observe([&] { static_cast<void>(ObserveList(list)); });
}

inline void OnDestroyList(api::command_list* list) noexcept {
  Observe([&] { observer.RemoveList(ListKey(list)); });
}

inline void OnCloseList(api::command_list* list) noexcept {
  Observe([&] { observer.CloseList(ListKey(list)); });
}

inline void OnResetList(api::command_list* list) noexcept {
  Observe([&] {
    if (const uint64_t id = ObserveList(list); id != 0) {
      observer.ResetList(id);
    }
  });
}

inline bool OnUpdateBuffer(api::device* device, const void* data, api::resource resource, uint64_t offset, uint64_t size) noexcept {
  Observe([&] {
    if (!observer.WatchesDevice(device->get_native())) return;
    if (RememberBuffer(device, resource) && device->get_api() == api::device_api::d3d11 && data != nullptr && size != 0) {
      d11_immediate_updates.fetch_add(1, std::memory_order_relaxed);
    }
    // ReShade reports the written range, but does not expose the D3D11.1
    // COPY_DISCARD flag. Bytes outside a partial update are unproven.
    observer.Write(device->get_native(), 0, resource.handle, offset, size, data,
                   device->get_api() == api::device_api::d3d11 && size != UINT64_MAX);
  });
  return false;
}

inline bool OnUpdateBufferCommand(api::command_list* list, const void* data, api::resource resource,
                                  uint64_t offset, uint64_t size) noexcept {
  Observe([&] {
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    auto* device = list->get_device();
    if (RememberBuffer(device, resource) && device->get_api() == api::device_api::d3d11 && data != nullptr && size != 0) {
      d11_deferred_updates.fetch_add(1, std::memory_order_relaxed);
    }
    observer.Write(device->get_native(), id, resource.handle, offset, size, data,
                   device->get_api() == api::device_api::d3d11 && size != UINT64_MAX);
  });
  return false;
}

inline void OnMapBuffer(api::device* device, api::resource resource, uint64_t offset,
                        uint64_t size, api::map_access access, void**) noexcept {
  Observe([&] {
    if (access == api::map_access::read_only || !observer.WatchesDevice(device->get_native())) return;
    if (RememberBuffer(device, resource) && device->get_api() == api::device_api::d3d11) {
      d11_write_maps.fetch_add(1, std::memory_order_relaxed);
    }
    observer.MapWrite(device->get_native(), resource.handle, offset, size, access == api::map_access::write_discard);
  });
}

inline void OnUnmapBuffer(api::device* device, api::resource resource) noexcept {
  Observe([&] { observer.Unmap(device->get_native(), resource.handle); });
}

inline bool OnCopyBuffer(api::command_list* list, api::resource, uint64_t, api::resource dest,
                         uint64_t offset, uint64_t size) noexcept {
  Observe([&] {
    const uint64_t id = ObserveList(list);
    if (id != 0) {
      auto* device = list->get_device();
      const bool d11 = device->get_api() == api::device_api::d3d11;
      if (!d11) {
        // This destination can become a tracked CB before submission.
        RememberBuffer(device, dest);
      }
      observer.Write(device->get_native(), id, dest.handle, offset, size, nullptr, d11);
    }
  });
  return false;
}

inline bool OnCopyResource(api::command_list* list, api::resource src, api::resource dest) noexcept {
  return OnCopyBuffer(list, src, 0, dest, 0, UINT64_MAX);
}

inline void OnViewports(api::command_list* list, uint32_t first, uint32_t count, const api::viewport* viewports) noexcept {
  Observe([&] {
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    Viewport viewport;
    if (first == 0 && count == 1 && viewports != nullptr) {
      viewport = {viewports->x, viewports->y, viewports->width, viewports->height, viewports->min_depth, viewports->max_depth};
    }
    observer.BindViewport(id, viewport);
  });
}

inline void OnRenderTargets(api::command_list* list, uint32_t, const api::resource_view*, api::resource_view depth) noexcept {
  Observe([&] {
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    auto* device = list->get_device();
    const uint64_t resource = (depth.handle == 0 ? 0 : device->get_resource_from_view(depth).handle);
    const auto cached = observer.DepthBinding(id, depth.handle);
    if (cached && cached->depth_resource == resource) return;
    auto* dsv = (device->get_api() == api::device_api::d3d11 ? reinterpret_cast<ID3D11DepthStencilView*>(depth.handle) : nullptr);
    observer.BindDepth(id, depth.handle, resource, HoldDepth(resource), ReadDx11DepthSubresource(dsv));
  });
}

inline void OnBeginRenderPass(api::command_list* list, uint32_t, const api::render_pass_render_target_desc*,
                              const api::render_pass_depth_stencil_desc* depth) noexcept {
  OnRenderTargets(list, 0, nullptr, depth != nullptr ? depth->view : api::resource_view{});
}

inline void OnEndRenderPass(api::command_list* list) noexcept {
  OnRenderTargets(list, 0, nullptr, {});
}

inline void OnDescriptors(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                          uint32_t parameter, const api::descriptor_table_update& update) noexcept {
  Observe([&] {
    // Geometry transforms can live in any pre-rasterization stage.
    constexpr auto geometry = api::shader_stage::vertex | api::shader_stage::hull
                              | api::shader_stage::domain | api::shader_stage::geometry
                              | api::shader_stage::mesh | api::shader_stage::amplification;
    if ((stages & geometry) == api::shader_stage{} || update.type != api::descriptor_type::constant_buffer
        || update.descriptors == nullptr) return;
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    auto* device = list->get_device();
    const auto* ranges = static_cast<const api::buffer_range*>(update.descriptors);
    for (uint32_t index = 0; index < update.count; ++index) {
      if (device->get_api() == api::device_api::d3d11 || ranges[index].size != UINT64_MAX) {
        RememberBuffer(device, ranges[index].buffer);
      }
      observer.BindBuffer(id, static_cast<uint32_t>(stages), layout.handle, parameter, update.binding + index,
                          ranges[index].buffer.handle, ranges[index].offset, ranges[index].size);
    }
  });
}

inline void OnTables(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                     uint32_t first, uint32_t count, const api::descriptor_table*) noexcept {
  Observe([&] {
    if ((stages & api::shader_stage::all_graphics) == api::shader_stage{}) return;
    if (const uint64_t id = ObserveList(list); id != 0) {
      observer.BindLayout(id, layout.handle, first, count);
    }
  });
}

inline void OnDestroyLayout(api::device* device, api::pipeline_layout layout) noexcept {
  Observe([&] { observer.RemoveLayout(device->get_native(), layout.handle); });
}

inline void OnConstants(api::command_list* list, api::shader_stage stages, api::pipeline_layout layout,
                        uint32_t parameter, uint32_t first, uint32_t count, const void* values) noexcept {
  Observe([&] {
    if ((stages & api::shader_stage::all_graphics) == api::shader_stage{}) return;
    if (const uint64_t id = ObserveList(list); id != 0) {
      observer.PushConstants(id, static_cast<uint32_t>(stages), layout.handle, parameter, first, count, values);
    }
  });
}

inline bool OnDraw(api::command_list* list, uint32_t count, uint32_t instances, uint32_t, uint32_t) noexcept {
  Observe([&] {
    if (count == 0 || instances == 0) return;
    const uint64_t id = ObserveList(list);
    if (id == 0) return;
    const auto expected = observer.ImmediateBindings(id);
    if (!expected) {
      const Observer::ImmediateDrawBindings inactive;
      observer.DrawGeometry(id, nullptr, false, &inactive);
      return;
    }

    auto* native = reinterpret_cast<ID3D11DeviceContext*>(list->get_native());
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv;
    native->OMGetRenderTargets(0, nullptr, &dsv);
    if (dsv == nullptr) return;
    UINT viewport_count = 0;
    native->RSGetViewports(&viewport_count, nullptr);
    if (viewport_count != 1) return;
    D3D11_VIEWPORT viewport;
    native->RSGetViewports(&viewport_count, &viewport);
    const auto native_dsv = reinterpret_cast<uintptr_t>(dsv.Get());
    auto surface = observer.DepthBinding(id, native_dsv).value_or(Surface{.depth_view = native_dsv});
    if (!surface.depth_owner) {
      Microsoft::WRL::ComPtr<ID3D11Resource> depth;
      dsv->GetResource(&depth);
      surface.depth_resource = reinterpret_cast<uintptr_t>(depth.Get());
      surface.depth_owner = HoldDepth(surface.depth_resource);
      surface.dx11_subresource = ReadDx11DepthSubresource(dsv.Get());
      observer.BindDepth(id, native_dsv, surface.depth_resource, surface.depth_owner, surface.dx11_subresource);
    }
    surface.viewport = {viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height,
                        viewport.MinDepth, viewport.MaxDepth};
    if (expected->ranges.empty()) {
      observer.DrawGeometry(id, &surface, false, &*expected);
      return;
    }

    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ranged;
    if (FAILED(native->QueryInterface(IID_PPV_ARGS(&ranged)))) {
      observer.DrawGeometry(id, &surface, true, &*expected);
      return;
    }
    const bool verified = std::ranges::all_of(expected->ranges, [&ranged](const BindingLocation& binding) {
      Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
      UINT first = 0, count = 0;
      switch (static_cast<api::shader_stage>(binding.stages)) {
        case api::shader_stage::vertex:
          ranged->VSGetConstantBuffers1(binding.slot, 1, &buffer, &first, &count);
          break;
        case api::shader_stage::hull:
          ranged->HSGetConstantBuffers1(binding.slot, 1, &buffer, &first, &count);
          break;
        case api::shader_stage::domain:
          ranged->DSGetConstantBuffers1(binding.slot, 1, &buffer, &first, &count);
          break;
        case api::shader_stage::geometry:
          ranged->GSGetConstantBuffers1(binding.slot, 1, &buffer, &first, &count);
          break;
        default:
          return false;
      }
      if (buffer == nullptr || reinterpret_cast<uintptr_t>(buffer.Get()) != binding.resource
          || static_cast<uint64_t>(first) * 16 != binding.offset) return false;
      D3D11_BUFFER_DESC desc;
      buffer->GetDesc(&desc);
      if (binding.offset >= desc.ByteWidth) return false;
      return std::min(static_cast<uint64_t>(count) * 16, static_cast<uint64_t>(desc.ByteWidth - binding.offset)) == binding.size;
    });
    observer.DrawGeometry(id, &surface, !verified, &*expected);
  });
  return false;
}

inline bool OnDrawIndexed(api::command_list* list, uint32_t count, uint32_t instances, uint32_t, int32_t, uint32_t) noexcept {
  return OnDraw(list, count, instances, 0, 0);
}

inline bool OnIndirect(api::command_list* list, api::indirect_command command, api::resource, uint64_t, uint32_t count, uint32_t) noexcept {
  Observe([&] {
    if (count == 0) return;
    if (const auto id = ObserveList(list); id != 0) {
      observer.IndirectCommands(id, command == api::indirect_command::draw || command == api::indirect_command::draw_indexed);
    }
  });
  return false;
}

inline void OnExecute(api::command_queue* queue, api::command_list* list) noexcept {
  Observe([&] {
    if (queue->get_device()->get_api() != api::device_api::d3d12) return;
    // ReShade reports the list before the native call and cannot order
    // concurrent submissions. Only associate its native recording here.
    static_cast<void>(ObserveList(list));
  });
}

inline void OnExecuteSecondary(api::command_list* parent, api::command_list* child) noexcept {
  Observe([&] {
    const uint64_t parent_id = ObserveList(parent);
    if (parent_id != 0) {
      observer.ExecuteSecondary(parent_id, ObserveList(child));
    }
  });
}

inline bool events_installed = false;

}  // namespace internal

// Process-lifetime totals for watched D3D11 constant buffers. The update
// callbacks observe the native call inputs before execution; they do not
// prove that those bytes were applied or used by a draw.
inline Dx11CpuEventCounts ReadDx11CpuEventCounts() noexcept {
  return {.initial_data = internal::d11_initial_data.load(std::memory_order_relaxed),
          .immediate_updates_seen = internal::d11_immediate_updates.load(std::memory_order_relaxed),
          .deferred_updates_recorded = internal::d11_deferred_updates.load(std::memory_order_relaxed),
          .write_maps_seen = internal::d11_write_maps.load(std::memory_order_relaxed)};
}

// Call on the native queue only after the ordered forward actually submits
// every list and before another submit can overtake this publication.
inline void NativeSubmit(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) noexcept {
  if (queue == nullptr || count == 0 || lists == nullptr) return;
  internal::Observe([&] {
    const auto source = internal::NativeQueueIdentity(queue);
    if (source.device == 0) return;
    observer.NativeSubmit(source, queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT, {lists, count});
  });
}

// The caller reports foreign lists after actual forward. This path only
// invalidates provenance and never adopts foreign draws or payloads.
inline void NativeForeignSubmit(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) noexcept {
  if (queue == nullptr || count == 0 || lists == nullptr) return;
  internal::Observe([&] {
    const auto source = internal::NativeQueueIdentity(queue);
    if (source.device == 0) return;
    observer.NativeForeignSubmit(source, {lists, count});
  });
}

// The producer certifies that this SDK immediate list writes only private
// resources. Registration is scoped to the native list and owning queue.
inline void RegisterPrivateImmediateList(reshade::api::command_queue* queue, reshade::api::command_list* list) noexcept {
  if (queue == nullptr || list == nullptr) return;
  internal::Observe([&] {
    auto* device = queue->get_device();
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12 || list->get_device() != device
        || queue->get_immediate_command_list() != list) return;
    observer.RegisterPrivateImmediateList(SourceIdentity(queue), internal::ListKey(list), list->get_native());
  });
}

inline void InvalidateNativeSubmission(ID3D12CommandQueue* queue) noexcept {
  if (queue == nullptr) return;
  internal::Observe([&] { observer.InvalidateNativeSubmission(internal::NativeQueueIdentity(queue)); });
}

// clang-format off
#define NR_NEXUS_STANDALONE_CAMERA_EVENTS(Event) \
  Event(init_resource, OnInitResource)                          \
  Event(destroy_resource, OnDestroyResource)                    \
  Event(destroy_resource_view, OnDestroyView)                   \
  Event(destroy_device, OnDestroyDevice)                        \
  Event(destroy_command_queue, OnDestroyQueue)                  \
  Event(init_command_list, OnInitList)                          \
  Event(destroy_command_list, OnDestroyList)                    \
  Event(close_command_list, OnCloseList)                        \
  Event(reset_command_list, OnResetList)                        \
  Event(update_buffer_region, OnUpdateBuffer)                   \
  Event(update_buffer_region_command, OnUpdateBufferCommand)    \
  Event(map_buffer_region, OnMapBuffer)                         \
  Event(unmap_buffer_region, OnUnmapBuffer)                     \
  Event(copy_buffer_region, OnCopyBuffer)                       \
  Event(copy_resource, OnCopyResource)                          \
  Event(bind_viewports, OnViewports)                            \
  Event(bind_render_targets_and_depth_stencil, OnRenderTargets) \
  Event(begin_render_pass, OnBeginRenderPass)                   \
  Event(end_render_pass, OnEndRenderPass)                       \
  Event(push_descriptors, OnDescriptors)                        \
  Event(bind_descriptor_tables, OnTables)                       \
  Event(destroy_pipeline_layout, OnDestroyLayout)               \
  Event(push_constants, OnConstants)                            \
  Event(draw, OnDraw)                                           \
  Event(draw_indexed, OnDrawIndexed)                            \
  Event(draw_or_dispatch_indirect, OnIndirect)                  \
  Event(execute_command_list, OnExecute)                        \
  Event(execute_secondary_command_list, OnExecuteSecondary)
// clang-format on

inline void Install() {
  if (internal::events_installed) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  // Isolate generic capture from the virtual-camera path in a DEV comparison.
  bool skip_observer = false;
  if (reshade::get_config_value(nullptr, "RenoDX.DLSS5", "NRDevXeFGSkipCameraObserver", skip_observer)
      && skip_observer) return;
#endif
#define NR_NEXUS_CAMERA_REGISTER(event, callback) reshade::register_event<reshade::addon_event::event>(&internal::callback);
  NR_NEXUS_STANDALONE_CAMERA_EVENTS(NR_NEXUS_CAMERA_REGISTER)
#undef NR_NEXUS_CAMERA_REGISTER
  internal::events_installed = true;
}

inline void UnregisterEvents() {
  if (internal::events_installed) {
#define NR_NEXUS_CAMERA_UNREGISTER(event, callback) reshade::unregister_event<reshade::addon_event::event>(&internal::callback);
    NR_NEXUS_STANDALONE_CAMERA_EVENTS(NR_NEXUS_CAMERA_UNREGISTER)
#undef NR_NEXUS_CAMERA_UNREGISTER
    internal::events_installed = false;
  }
}

inline void Stop() {
  UnregisterEvents();
  observer.Clear();
}

#undef NR_NEXUS_STANDALONE_CAMERA_EVENTS

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_camera_source
