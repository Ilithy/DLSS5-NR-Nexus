/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <utility>

#include "xefg_tensor_kernels.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::tensor {

// Resolves the borrowed D3D12 face used by NVAPI. All ordinary D3D12 calls
// still pass through the device, list and queue supplied by the host.
using NativeInterface = IUnknown* (*)(IUnknown*) noexcept;

struct Statistics {
  uint64_t pipelines = 0;
  uint64_t matched = 0;
  // Recording counters cover successfully closed lists, including discarded ones.
  uint64_t dispatches = 0;
  uint64_t launches = 0;
  uint64_t fallbacks = 0;
  // Counts each submission of a closed recording. GPU completion requires a fence.
  uint64_t submitted_launches = 0;
  const char* status = "not_initialized";
  int driver_result = 0;
};

namespace internal {
using Microsoft::WRL::ComPtr;

// Only the SDK's device view records this metadata. The PSO owns its tag,
// so recycling a PSO address cannot turn another program into a tensor layer.
inline constexpr GUID LAYER_TAG{0x547c5c46, 0x27cb, 0x4759, {0x88, 0x35, 0xba, 0x76, 0x82, 0x09, 0x10, 0xff}};

struct Execution {
  mutable std::shared_mutex mutex;
  Statistics stats;
  Kernels kernels;
  NativeInterface native = nullptr;

  template <class T>
  T* Resolve(T* object) const noexcept {
    return (native != nullptr && object != nullptr ? static_cast<T*>(native(object)) : object);
  }
};

// These views are private to a single XeFG context. QueryInterface deliberately
// preserves the underlying COM identity. In particular a DXGI factory asking
// for ID3D12CommandQueue must receive the real queue, never the submitting view.
template <class Interface, class Derived>
class View : public Interface {
 public:
  explicit View(Interface* original) noexcept : original_(original) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    return original_->QueryInterface(iid, output);
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references_;
    if (remaining == 0) {
      delete static_cast<Derived*>(this);
    }
    return remaining;
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT* data_size, void* data) override {
    return original_->GetPrivateData(guid, data_size, data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT data_size, const void* data) override {
    return original_->SetPrivateData(guid, data_size, data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown* data) override {
    return original_->SetPrivateDataInterface(guid, data);
  }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR name) override { return original_->SetName(name); }

 protected:
  ComPtr<Interface> original_;

 private:
  std::atomic<ULONG> references_{1};
};

class DECLSPEC_UUID("e2d0ddf0-b3d8-4054-9abb-b37e088563c7") List final : public View<ID3D12GraphicsCommandList, List> {
 public:
  List(ID3D12GraphicsCommandList* list, const std::shared_ptr<Execution>& execution,
       ID3D12PipelineState* initial) noexcept
      : View(list), execution_(execution), launch_list_(execution->Resolve(list)) {
    bindings_.layer = Layer(initial);
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (iid == __uuidof(List)) {
      if (output == nullptr) return E_POINTER;
      *output = this;
      AddRef();
      return S_OK;
    }
    if (iid == __uuidof(ID3D12GraphicsCommandList) || iid == __uuidof(ID3D12CommandList)) {
      if (output == nullptr) return E_POINTER;
      *output = static_cast<ID3D12GraphicsCommandList*>(this);
      AddRef();
      return S_OK;
    }
    return original_->QueryInterface(iid, output);
  }
  uint64_t RecordedLaunches() const noexcept { return counts_.launches; }
  ID3D12CommandList* UnwrapForSubmission(const Execution* owner, uint64_t& launches) const noexcept {
    if (execution_.get() == owner) launches += closed_launches_;
    return original_.Get();
  }
  HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator* allocator, ID3D12PipelineState* initial) override {
    const auto result = original_->Reset(allocator, initial);
    if (SUCCEEDED(result)) {
      bindings_ = {.layer = Layer(initial)};
      counts_ = {};
      closed_launches_ = 0;
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE Close() override {
    const auto result = original_->Close();
    closed_launches_ = (SUCCEEDED(result) ? counts_.launches : 0);
    if (SUCCEEDED(result) && counts_.dispatches != 0) {
      std::unique_lock lock(execution_->mutex);
      auto& stats = execution_->stats;
      stats.dispatches += counts_.dispatches;
      stats.launches += counts_.launches;
      stats.fallbacks += counts_.fallbacks;
      counts_ = {};
    }
    return result;
  }
  void STDMETHODCALLTYPE ClearState(ID3D12PipelineState* initial) override {
    bindings_ = {.layer = Layer(initial)};
    original_->ClearState(initial);
  }
  void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList* bundle) override {
    bindings_ = {};
    original_->ExecuteBundle(bundle);
  }
  void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature* signature, UINT count, ID3D12Resource* arguments,
                                         UINT64 offset, ID3D12Resource* count_buffer, UINT64 count_offset) override {
    bindings_ = {};
    original_->ExecuteIndirect(signature, count, arguments, offset, count_buffer, count_offset);
  }
  void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState* state) override {
    bindings_.layer = Layer(state);
    original_->SetPipelineState(state);
  }
  void STDMETHODCALLTYPE SetDescriptorHeaps(UINT count, ID3D12DescriptorHeap* const* heaps) override {
    ID3D12DescriptorHeap* heap = nullptr;
    for (UINT i = 0; i < count; ++i) {
      if (heaps[i] != nullptr && heaps[i]->GetDesc().Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
        heap = execution_->Resolve(heaps[i]);
      }
    }
    if (bindings_.heap != heap) {
      bindings_.tables = {};
      bindings_.heap = heap;
    }
    original_->SetDescriptorHeaps(count, heaps);
  }
  void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature* signature) override {
    bindings_.tables = {};
    bindings_.mask = 0;
    original_->SetComputeRootSignature(signature);
  }
  void STDMETHODCALLTYPE SetComputeRootDescriptorTable(UINT index, D3D12_GPU_DESCRIPTOR_HANDLE handle) override {
    if (index < bindings_.tables.size()) {
      bindings_.tables[index] = handle;
    }
    original_->SetComputeRootDescriptorTable(index, handle);
  }
  void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT index, UINT value, UINT offset) override {
    if (index == 2 && offset < bindings_.constants.size()) {
      bindings_.constants[offset] = value;
      bindings_.mask |= 1u << offset;
    }
    original_->SetComputeRoot32BitConstant(index, value, offset);
  }
  void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT index, UINT count, const void* data, UINT offset) override {
    if (index == 2 && data != nullptr && offset < bindings_.constants.size()) {
      const auto copied = (std::min)(count, static_cast<UINT>(bindings_.constants.size()) - offset);
      std::memcpy(bindings_.constants.data() + offset, data, sizeof(uint32_t) * copied);
      bindings_.mask |= ((1u << copied) - 1u) << offset;
    }
    original_->SetComputeRoot32BitConstants(index, count, data, offset);
  }
  void STDMETHODCALLTYPE Dispatch(UINT x, UINT y, UINT z) override {
    ++counts_.dispatches;
    const auto& b = bindings_;
    if (b.layer != 0) {
      if (b.tables[0].ptr != 0 && b.tables[1].ptr != 0
          && execution_->kernels.Launch(launch_list_, b.layer, b.heap, b.tables, b.constants, b.mask, x, y, z)) {
        ++counts_.launches;
        return;
      }
      ++counts_.fallbacks;
    }
    original_->Dispatch(x, y, z);
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppv_device) override {
    return original_->GetDevice(riid, ppv_device);
  }
  D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override { return original_->GetType(); }
  void STDMETHODCALLTYPE DrawInstanced(UINT vertex_count_per_instance, UINT instance_count, UINT start_vertex_location,
                                       UINT start_instance_location) override {
    original_->DrawInstanced(vertex_count_per_instance, instance_count, start_vertex_location, start_instance_location);
  }
  void STDMETHODCALLTYPE DrawIndexedInstanced(UINT index_count_per_instance, UINT instance_count,
                                              UINT start_index_location, INT base_vertex_location,
                                              UINT start_instance_location) override {
    original_->DrawIndexedInstanced(index_count_per_instance, instance_count, start_index_location,
                                    base_vertex_location, start_instance_location);
  }
  void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource* destination_buffer, UINT64 destination_offset,
                                          ID3D12Resource* source_buffer, UINT64 source_offset,
                                          UINT64 num_bytes) override {
    original_->CopyBufferRegion(destination_buffer, destination_offset, source_buffer, source_offset, num_bytes);
  }
  void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* destination, UINT destination_x,
                                           UINT destination_y, UINT destination_z,
                                           const D3D12_TEXTURE_COPY_LOCATION* source,
                                           const D3D12_BOX* source_box) override {
    original_->CopyTextureRegion(destination, destination_x, destination_y, destination_z, source, source_box);
  }
  void STDMETHODCALLTYPE CopyResource(ID3D12Resource* destination_resource, ID3D12Resource* source_resource) override {
    original_->CopyResource(destination_resource, source_resource);
  }
  void STDMETHODCALLTYPE CopyTiles(ID3D12Resource* tiled_resource,
                                   const D3D12_TILED_RESOURCE_COORDINATE* tile_region_start_coordinate,
                                   const D3D12_TILE_REGION_SIZE* tile_region_size, ID3D12Resource* buffer,
                                   UINT64 buffer_start_offset_in_bytes, D3D12_TILE_COPY_FLAGS flags) override {
    original_->CopyTiles(tiled_resource, tile_region_start_coordinate, tile_region_size, buffer,
                         buffer_start_offset_in_bytes, flags);
  }
  void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource* destination_resource, UINT destination_subresource,
                                            ID3D12Resource* source_resource, UINT source_subresource,
                                            DXGI_FORMAT format) override {
    original_->ResolveSubresource(destination_resource, destination_subresource, source_resource, source_subresource,
                                  format);
  }
  void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY primitive_topology) override {
    original_->IASetPrimitiveTopology(primitive_topology);
  }
  void STDMETHODCALLTYPE RSSetViewports(UINT num_viewports, const D3D12_VIEWPORT* viewports) override {
    original_->RSSetViewports(num_viewports, viewports);
  }
  void STDMETHODCALLTYPE RSSetScissorRects(UINT num_rects, const D3D12_RECT* rects) override {
    original_->RSSetScissorRects(num_rects, rects);
  }
  void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT blend_factor[4]) override {
    original_->OMSetBlendFactor(blend_factor);
  }
  void STDMETHODCALLTYPE OMSetStencilRef(UINT stencil_ref) override { original_->OMSetStencilRef(stencil_ref); }
  void STDMETHODCALLTYPE ResourceBarrier(UINT num_barriers, const D3D12_RESOURCE_BARRIER* barriers) override {
    original_->ResourceBarrier(num_barriers, barriers);
  }
  void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature* root_signature) override {
    original_->SetGraphicsRootSignature(root_signature);
  }
  void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(UINT root_parameter_index,
                                                        D3D12_GPU_DESCRIPTOR_HANDLE base_descriptor) override {
    original_->SetGraphicsRootDescriptorTable(root_parameter_index, base_descriptor);
  }
  void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT root_parameter_index, UINT source_data,
                                                      UINT dest_offset_in32_bit_values) override {
    original_->SetGraphicsRoot32BitConstant(root_parameter_index, source_data, dest_offset_in32_bit_values);
  }
  void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT root_parameter_index, UINT num32_bit_values_to_set,
                                                       const void* source_data,
                                                       UINT dest_offset_in32_bit_values) override {
    original_->SetGraphicsRoot32BitConstants(root_parameter_index, num32_bit_values_to_set, source_data,
                                             dest_offset_in32_bit_values);
  }
  void STDMETHODCALLTYPE SetComputeRootConstantBufferView(UINT root_parameter_index,
                                                          D3D12_GPU_VIRTUAL_ADDRESS buffer_location) override {
    original_->SetComputeRootConstantBufferView(root_parameter_index, buffer_location);
  }
  void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(UINT root_parameter_index,
                                                           D3D12_GPU_VIRTUAL_ADDRESS buffer_location) override {
    original_->SetGraphicsRootConstantBufferView(root_parameter_index, buffer_location);
  }
  void STDMETHODCALLTYPE SetComputeRootShaderResourceView(UINT root_parameter_index,
                                                          D3D12_GPU_VIRTUAL_ADDRESS buffer_location) override {
    original_->SetComputeRootShaderResourceView(root_parameter_index, buffer_location);
  }
  void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(UINT root_parameter_index,
                                                           D3D12_GPU_VIRTUAL_ADDRESS buffer_location) override {
    original_->SetGraphicsRootShaderResourceView(root_parameter_index, buffer_location);
  }
  void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(UINT root_parameter_index,
                                                           D3D12_GPU_VIRTUAL_ADDRESS buffer_location) override {
    original_->SetComputeRootUnorderedAccessView(root_parameter_index, buffer_location);
  }
  void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(UINT root_parameter_index,
                                                            D3D12_GPU_VIRTUAL_ADDRESS buffer_location) override {
    original_->SetGraphicsRootUnorderedAccessView(root_parameter_index, buffer_location);
  }
  void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* view) override {
    original_->IASetIndexBuffer(view);
  }
  void STDMETHODCALLTYPE IASetVertexBuffers(UINT start_slot, UINT num_views,
                                            const D3D12_VERTEX_BUFFER_VIEW* views) override {
    original_->IASetVertexBuffers(start_slot, num_views, views);
  }
  void STDMETHODCALLTYPE SOSetTargets(UINT start_slot, UINT num_views,
                                      const D3D12_STREAM_OUTPUT_BUFFER_VIEW* views) override {
    original_->SOSetTargets(start_slot, num_views, views);
  }
  void STDMETHODCALLTYPE OMSetRenderTargets(UINT num_render_target_descriptors,
                                            const D3D12_CPU_DESCRIPTOR_HANDLE* render_target_descriptors,
                                            BOOL r_ts_single_handle_to_descriptor_range,
                                            const D3D12_CPU_DESCRIPTOR_HANDLE* depth_stencil_descriptor) override {
    original_->OMSetRenderTargets(num_render_target_descriptors, render_target_descriptors,
                                  r_ts_single_handle_to_descriptor_range, depth_stencil_descriptor);
  }
  void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE depth_stencil_view,
                                               D3D12_CLEAR_FLAGS clear_flags, FLOAT depth, UINT8 stencil,
                                               UINT num_rects, const D3D12_RECT* rects) override {
    original_->ClearDepthStencilView(depth_stencil_view, clear_flags, depth, stencil, num_rects, rects);
  }
  void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE render_target_view,
                                               const FLOAT color_rgba[4], UINT num_rects,
                                               const D3D12_RECT* rects) override {
    original_->ClearRenderTargetView(render_target_view, color_rgba, num_rects, rects);
  }
  void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE view_gpu_handle_in_current_heap,
                                                      D3D12_CPU_DESCRIPTOR_HANDLE view_cpu_handle,
                                                      ID3D12Resource* resource, const UINT values[4], UINT num_rects,
                                                      const D3D12_RECT* rects) override {
    original_->ClearUnorderedAccessViewUint(view_gpu_handle_in_current_heap, view_cpu_handle, resource, values,
                                            num_rects, rects);
  }
  void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE view_gpu_handle_in_current_heap,
                                                       D3D12_CPU_DESCRIPTOR_HANDLE view_cpu_handle,
                                                       ID3D12Resource* resource, const FLOAT values[4], UINT num_rects,
                                                       const D3D12_RECT* rects) override {
    original_->ClearUnorderedAccessViewFloat(view_gpu_handle_in_current_heap, view_cpu_handle, resource, values,
                                             num_rects, rects);
  }
  void STDMETHODCALLTYPE DiscardResource(ID3D12Resource* resource, const D3D12_DISCARD_REGION* region) override {
    original_->DiscardResource(resource, region);
  }
  void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap* query_heap, D3D12_QUERY_TYPE type, UINT index) override {
    original_->BeginQuery(query_heap, type, index);
  }
  void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap* query_heap, D3D12_QUERY_TYPE type, UINT index) override {
    original_->EndQuery(query_heap, type, index);
  }
  void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap* query_heap, D3D12_QUERY_TYPE type, UINT start_index,
                                          UINT num_queries, ID3D12Resource* destination_buffer,
                                          UINT64 aligned_destination_buffer_offset) override {
    original_->ResolveQueryData(query_heap, type, start_index, num_queries, destination_buffer,
                                aligned_destination_buffer_offset);
  }
  void STDMETHODCALLTYPE SetPredication(ID3D12Resource* buffer, UINT64 aligned_buffer_offset,
                                        D3D12_PREDICATION_OP operation) override {
    original_->SetPredication(buffer, aligned_buffer_offset, operation);
  }
  void STDMETHODCALLTYPE SetMarker(UINT metadata, const void* data, UINT size) override {
    original_->SetMarker(metadata, data, size);
  }
  void STDMETHODCALLTYPE BeginEvent(UINT metadata, const void* data, UINT size) override {
    original_->BeginEvent(metadata, data, size);
  }
  void STDMETHODCALLTYPE EndEvent() override { original_->EndEvent(); }

 private:
  static uint8_t Layer(ID3D12PipelineState* state) noexcept {
    uint8_t layer = 0;
    UINT size = sizeof(layer);
    return (state != nullptr && SUCCEEDED(state->GetPrivateData(LAYER_TAG, &size, &layer)) && size == sizeof(layer)
                ? layer
                : 0);
  }
  std::shared_ptr<Execution> execution_;
  ID3D12GraphicsCommandList* launch_list_;
  uint32_t closed_launches_ = 0;
  struct Bindings {
    uint8_t layer = 0;
    ID3D12DescriptorHeap* heap = nullptr;
    std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 2> tables{};
    std::array<uint32_t, 12> constants{};
    uint32_t mask = 0;
  } bindings_;
  struct {
    uint32_t dispatches = 0;
    uint32_t launches = 0;
    uint32_t fallbacks = 0;
  } counts_;
};

class Submission final : public View<ID3D12CommandQueue, Submission> {
 public:
  Submission(ID3D12CommandQueue* queue, const std::shared_ptr<Execution>& execution) noexcept
      : View(queue), execution_(execution) {}
  void STDMETHODCALLTYPE ExecuteCommandLists(UINT count, ID3D12CommandList* const* lists) override {
    // XeFG submits one list per batch. Preserve submission boundaries if it
    // groups lists, and allow a mix of original and adapted recordings.
    std::array<ID3D12CommandList*, 8> local;
    std::unique_ptr<ID3D12CommandList*[]> extra;
    if (count > local.size()) {
      extra.reset(new (std::nothrow) ID3D12CommandList*[count]);
    }
    auto* unwrapped = (extra != nullptr ? extra.get() : local.data());
    uint64_t launches = 0;
    for (UINT i = 0; i < count; ++i) {
      ComPtr<List> adapted;
      auto* list = lists[i];
      if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&adapted)))) {
        list = adapted.Get()->UnwrapForSubmission(execution_.get(), launches);
      }
      // The caller owns the list view until submission returns. In the OOM
      // case the void D3D12 API can still forward each list in order.
      if (count > local.size() && extra == nullptr) {
        original_->ExecuteCommandLists(1, &list);
      } else {
        unwrapped[i] = list;
      }
    }
    if (count <= local.size() || extra != nullptr) {
      original_->ExecuteCommandLists(count, unwrapped);
    }
    if (launches != 0) {
      std::unique_lock lock(execution_->mutex);
      execution_->stats.submitted_launches += launches;
    }
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppv_device) override {
    return original_->GetDevice(riid, ppv_device);
  }
  void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource* resource, UINT num_resource_regions,
                                            const D3D12_TILED_RESOURCE_COORDINATE* resource_region_start_coordinates,
                                            const D3D12_TILE_REGION_SIZE* resource_region_sizes, ID3D12Heap* heap,
                                            UINT num_ranges, const D3D12_TILE_RANGE_FLAGS* range_flags,
                                            const UINT* heap_range_start_offsets, const UINT* range_tile_counts,
                                            D3D12_TILE_MAPPING_FLAGS flags) override {
    original_->UpdateTileMappings(resource, num_resource_regions, resource_region_start_coordinates,
                                  resource_region_sizes, heap, num_ranges, range_flags, heap_range_start_offsets,
                                  range_tile_counts, flags);
  }
  void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource* destination_resource,
                                          const D3D12_TILED_RESOURCE_COORDINATE* destination_region_start_coordinate,
                                          ID3D12Resource* source_resource,
                                          const D3D12_TILED_RESOURCE_COORDINATE* source_region_start_coordinate,
                                          const D3D12_TILE_REGION_SIZE* region_size,
                                          D3D12_TILE_MAPPING_FLAGS flags) override {
    original_->CopyTileMappings(destination_resource, destination_region_start_coordinate, source_resource,
                                source_region_start_coordinate, region_size, flags);
  }
  void STDMETHODCALLTYPE SetMarker(UINT metadata, const void* data, UINT size) override {
    original_->SetMarker(metadata, data, size);
  }
  void STDMETHODCALLTYPE BeginEvent(UINT metadata, const void* data, UINT size) override {
    original_->BeginEvent(metadata, data, size);
  }
  void STDMETHODCALLTYPE EndEvent() override { original_->EndEvent(); }
  HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
    return original_->Signal(fence, value);
  }
  HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* fence, UINT64 value) override { return original_->Wait(fence, value); }
  HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* frequency) override {
    return original_->GetTimestampFrequency(frequency);
  }
  HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64* gpu_timestamp, UINT64* cpu_timestamp) override {
    return original_->GetClockCalibration(gpu_timestamp, cpu_timestamp);
  }
  D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return original_->GetDesc(); }

 private:
  std::shared_ptr<Execution> execution_;
};

class ComputeDevice final : public View<ID3D12Device, ComputeDevice> {
 public:
  ComputeDevice(ID3D12Device* device, const std::shared_ptr<Execution>& execution) noexcept
      : View(device), execution_(execution) {}
  HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* description, REFIID iid,
                                               void** out) override {
    if (iid != __uuidof(ID3D12CommandQueue) || out == nullptr) {
      return original_->CreateCommandQueue(description, iid, out);
    }
    *out = nullptr;
    ComPtr<ID3D12CommandQueue> queue;
    const auto result = original_->CreateCommandQueue(description, IID_PPV_ARGS(&queue));
    if (FAILED(result)) return result;
    *out = new (std::nothrow) Submission(queue.Get(), execution_);
    return (*out != nullptr ? result : E_OUTOFMEMORY);
  }
  HRESULT STDMETHODCALLTYPE CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* description, REFIID iid,
                                                       void** out) override {
    const auto result = original_->CreateComputePipelineState(description, iid, out);
    if (SUCCEEDED(result) && description != nullptr && out != nullptr && *out != nullptr
        && iid == __uuidof(ID3D12PipelineState)) {
      const auto layer = Kernels::Match(description->CS);
      const bool tagged =
          layer != 0
          && SUCCEEDED(static_cast<ID3D12PipelineState*>(*out)->SetPrivateData(LAYER_TAG, sizeof(layer), &layer));
      std::unique_lock lock(execution_->mutex);
      ++execution_->stats.pipelines;
      if (tagged) {
        ++execution_->stats.matched;
      }
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE CreateCommandList(UINT node, D3D12_COMMAND_LIST_TYPE type,
                                              ID3D12CommandAllocator* allocator, ID3D12PipelineState* initial,
                                              REFIID iid, void** out) override {
    if (iid != __uuidof(ID3D12GraphicsCommandList) || type != D3D12_COMMAND_LIST_TYPE_DIRECT || out == nullptr) {
      return original_->CreateCommandList(node, type, allocator, initial, iid, out);
    }
    *out = nullptr;
    ComPtr<ID3D12GraphicsCommandList> list;
    const auto result = original_->CreateCommandList(node, type, allocator, initial, IID_PPV_ARGS(&list));
    if (FAILED(result)) return result;
    *out = new (std::nothrow) List(list.Get(), execution_, initial);
    return (*out != nullptr ? result : E_OUTOFMEMORY);
  }
  UINT STDMETHODCALLTYPE GetNodeCount() override { return original_->GetNodeCount(); }
  HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE type, REFIID riid,
                                                   void** command_allocator) override {
    return original_->CreateCommandAllocator(type, riid, command_allocator);
  }
  HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID riid,
                                                        void** pipeline_state) override {
    return original_->CreateGraphicsPipelineState(desc, riid, pipeline_state);
  }
  HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE feature, void* feature_support_data,
                                                UINT feature_support_data_size) override {
    return original_->CheckFeatureSupport(feature, feature_support_data, feature_support_data_size);
  }
  HRESULT STDMETHODCALLTYPE CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* descriptor_heap_desc, REFIID riid,
                                                 void** ppv_heap) override {
    return original_->CreateDescriptorHeap(descriptor_heap_desc, riid, ppv_heap);
  }
  UINT STDMETHODCALLTYPE GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE descriptor_heap_type) override {
    return original_->GetDescriptorHandleIncrementSize(descriptor_heap_type);
  }
  HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT node_mask, const void* blob_with_root_signature,
                                                SIZE_T blob_length_in_bytes, REFIID riid,
                                                void** ppv_root_signature) override {
    return original_->CreateRootSignature(node_mask, blob_with_root_signature, blob_length_in_bytes, riid,
                                          ppv_root_signature);
  }
  void STDMETHODCALLTYPE CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE dest_descriptor) override {
    original_->CreateConstantBufferView(desc, dest_descriptor);
  }
  void STDMETHODCALLTYPE CreateShaderResourceView(ID3D12Resource* resource, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc,
                                                  D3D12_CPU_DESCRIPTOR_HANDLE dest_descriptor) override {
    original_->CreateShaderResourceView(resource, desc, dest_descriptor);
  }
  void STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D12Resource* resource, ID3D12Resource* counter_resource,
                                                   const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc,
                                                   D3D12_CPU_DESCRIPTOR_HANDLE dest_descriptor) override {
    original_->CreateUnorderedAccessView(resource, counter_resource, desc, dest_descriptor);
  }
  void STDMETHODCALLTYPE CreateRenderTargetView(ID3D12Resource* resource, const D3D12_RENDER_TARGET_VIEW_DESC* desc,
                                                D3D12_CPU_DESCRIPTOR_HANDLE dest_descriptor) override {
    original_->CreateRenderTargetView(resource, desc, dest_descriptor);
  }
  void STDMETHODCALLTYPE CreateDepthStencilView(ID3D12Resource* resource, const D3D12_DEPTH_STENCIL_VIEW_DESC* desc,
                                                D3D12_CPU_DESCRIPTOR_HANDLE dest_descriptor) override {
    original_->CreateDepthStencilView(resource, desc, dest_descriptor);
  }
  void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC* desc,
                                       D3D12_CPU_DESCRIPTOR_HANDLE dest_descriptor) override {
    original_->CreateSampler(desc, dest_descriptor);
  }
  void STDMETHODCALLTYPE CopyDescriptors(UINT num_dest_descriptor_ranges,
                                         const D3D12_CPU_DESCRIPTOR_HANDLE* dest_descriptor_range_starts,
                                         const UINT* dest_descriptor_range_sizes, UINT num_source_descriptor_ranges,
                                         const D3D12_CPU_DESCRIPTOR_HANDLE* source_descriptor_range_starts,
                                         const UINT* source_descriptor_range_sizes,
                                         D3D12_DESCRIPTOR_HEAP_TYPE descriptor_heaps_type) override {
    original_->CopyDescriptors(num_dest_descriptor_ranges, dest_descriptor_range_starts, dest_descriptor_range_sizes,
                               num_source_descriptor_ranges, source_descriptor_range_starts,
                               source_descriptor_range_sizes, descriptor_heaps_type);
  }
  void STDMETHODCALLTYPE CopyDescriptorsSimple(UINT num_descriptors,
                                               D3D12_CPU_DESCRIPTOR_HANDLE dest_descriptor_range_start,
                                               D3D12_CPU_DESCRIPTOR_HANDLE source_descriptor_range_start,
                                               D3D12_DESCRIPTOR_HEAP_TYPE descriptor_heaps_type) override {
    original_->CopyDescriptorsSimple(num_descriptors, dest_descriptor_range_start, source_descriptor_range_start,
                                     descriptor_heaps_type);
  }
  D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo(
      UINT visible_mask, UINT num_resource_descs, const D3D12_RESOURCE_DESC* resource_descs) override {
    return original_->GetResourceAllocationInfo(visible_mask, num_resource_descs, resource_descs);
  }
  D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE GetCustomHeapProperties(UINT node_mask, D3D12_HEAP_TYPE heap_type) override {
    return original_->GetCustomHeapProperties(node_mask, heap_type);
  }
  HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES* heap_properties,
                                                    D3D12_HEAP_FLAGS heap_flags, const D3D12_RESOURCE_DESC* desc,
                                                    D3D12_RESOURCE_STATES initial_resource_state,
                                                    const D3D12_CLEAR_VALUE* optimized_clear_value,
                                                    REFIID riid_resource, void** ppv_resource) override {
    return original_->CreateCommittedResource(heap_properties, heap_flags, desc, initial_resource_state,
                                              optimized_clear_value, riid_resource, ppv_resource);
  }
  HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC* desc, REFIID riid, void** ppv_heap) override {
    return original_->CreateHeap(desc, riid, ppv_heap);
  }
  HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap* heap, UINT64 heap_offset, const D3D12_RESOURCE_DESC* desc,
                                                 D3D12_RESOURCE_STATES initial_state,
                                                 const D3D12_CLEAR_VALUE* optimized_clear_value, REFIID riid,
                                                 void** ppv_resource) override {
    return original_->CreatePlacedResource(heap, heap_offset, desc, initial_state, optimized_clear_value, riid,
                                           ppv_resource);
  }
  HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC* desc, D3D12_RESOURCE_STATES initial_state,
                                                   const D3D12_CLEAR_VALUE* optimized_clear_value, REFIID riid,
                                                   void** ppv_resource) override {
    return original_->CreateReservedResource(desc, initial_state, optimized_clear_value, riid, ppv_resource);
  }
  HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild* object, const SECURITY_ATTRIBUTES* attributes,
                                               DWORD access, LPCWSTR name, HANDLE* handle) override {
    return original_->CreateSharedHandle(object, attributes, access, name, handle);
  }
  HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE nt_handle, REFIID riid, void** ppv_obj) override {
    return original_->OpenSharedHandle(nt_handle, riid, ppv_obj);
  }
  HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR name, DWORD access, HANDLE* nt_handle) override {
    return original_->OpenSharedHandleByName(name, access, nt_handle);
  }
  HRESULT STDMETHODCALLTYPE MakeResident(UINT num_objects, ID3D12Pageable* const* objects) override {
    return original_->MakeResident(num_objects, objects);
  }
  HRESULT STDMETHODCALLTYPE Evict(UINT num_objects, ID3D12Pageable* const* objects) override {
    return original_->Evict(num_objects, objects);
  }
  HRESULT STDMETHODCALLTYPE CreateFence(UINT64 initial_value, D3D12_FENCE_FLAGS flags, REFIID riid,
                                        void** fence) override {
    return original_->CreateFence(initial_value, flags, riid, fence);
  }
  HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override { return original_->GetDeviceRemovedReason(); }
  void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC* resource_desc, UINT first_subresource,
                                               UINT num_subresources, UINT64 base_offset,
                                               D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layouts, UINT* num_rows,
                                               UINT64* row_size_in_bytes, UINT64* total_bytes) override {
    original_->GetCopyableFootprints(resource_desc, first_subresource, num_subresources, base_offset, layouts, num_rows,
                                     row_size_in_bytes, total_bytes);
  }
  HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC* desc, REFIID riid, void** ppv_heap) override {
    return original_->CreateQueryHeap(desc, riid, ppv_heap);
  }
  HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL enable) override { return original_->SetStablePowerState(enable); }
  HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC* desc,
                                                   ID3D12RootSignature* root_signature, REFIID riid,
                                                   void** ppv_command_signature) override {
    return original_->CreateCommandSignature(desc, root_signature, riid, ppv_command_signature);
  }
  void STDMETHODCALLTYPE GetResourceTiling(ID3D12Resource* tiled_resource, UINT* num_tiles_for_entire_resource,
                                           D3D12_PACKED_MIP_INFO* packed_mip_desc,
                                           D3D12_TILE_SHAPE* standard_tile_shape_for_non_packed_mips,
                                           UINT* num_subresource_tilings, UINT first_subresource_tiling_to_get,
                                           D3D12_SUBRESOURCE_TILING* subresource_tilings_for_non_packed_mips) override {
    original_->GetResourceTiling(tiled_resource, num_tiles_for_entire_resource, packed_mip_desc,
                                 standard_tile_shape_for_non_packed_mips, num_subresource_tilings,
                                 first_subresource_tiling_to_get, subresource_tilings_for_non_packed_mips);
  }
  LUID STDMETHODCALLTYPE GetAdapterLuid() override { return original_->GetAdapterLuid(); }

 private:
  std::shared_ptr<Execution> execution_;
};

}  // namespace internal

class Adapter {
 public:
  bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, const std::filesystem::path& fatbin_file,
                  NativeInterface native = nullptr) noexcept {
    if (queue == nullptr || !InitializeDevice(device, fatbin_file, native)) return false;
    queue_.Attach(new (std::nothrow) internal::Submission(queue, execution_));
    if (queue_) return true;
    Reset();
    return false;
  }

  bool InitializeDevice(ID3D12Device* device, const std::filesystem::path& fatbin_file,
                        NativeInterface native = nullptr) noexcept {
    if (device_ != nullptr || device == nullptr) return false;
    try {
      auto execution = std::make_shared<internal::Execution>();
      execution->native = native;
      if (!execution->kernels.Initialize(execution->Resolve(device), fatbin_file)) {
        failure_ = {.status = execution->kernels.Status(), .driver_result = execution->kernels.DriverResult()};
        return false;
      }
      device_.Attach(new internal::ComputeDevice(device, execution));
      execution_ = std::move(execution);
      return true;
    } catch (const std::bad_alloc&) {
      return false;
    }
  }

  // Intercept only the SDK recording. Closing, resetting and submitting the
  // borrowed list still belong to its original owner.
  template <class Record>
  bool RecordOnBorrowedList(ID3D12GraphicsCommandList* list, Record&& record, uint64_t* launched) noexcept {
    Microsoft::WRL::ComPtr<internal::List> view;
    if (execution_ && list) {
      view.Attach(new (std::nothrow) internal::List(list, execution_, nullptr));
    }
    const bool recorded = record(view ? view.Get() : list);
    if (recorded && view && launched) {
      *launched += view->RecordedLaunches();
    }
    return recorded;
  }
  ID3D12Device* Device() const noexcept { return device_.Get(); }
  ID3D12CommandQueue* Queue() const noexcept { return queue_.Get(); }
  Statistics Stats() const noexcept {
    if (!execution_) return failure_;
    std::shared_lock lock(execution_->mutex);
    auto stats = execution_->stats;
    stats.status = execution_->kernels.Status();
    stats.driver_result = execution_->kernels.DriverResult();
    return stats;
  }
  void Reset() noexcept {
    queue_.Reset();
    device_.Reset();
    execution_.reset();
    failure_ = {};
  }

 private:
  Statistics failure_;
  std::shared_ptr<internal::Execution> execution_;
  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::tensor
