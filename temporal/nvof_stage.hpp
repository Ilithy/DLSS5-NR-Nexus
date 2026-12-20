/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <optional>

#include "../temporal_backend_api.hpp"
#include "nvof.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

struct NvofMotionStage {
  using ComResource = Microsoft::WRL::ComPtr<ID3D12Resource>;

  struct Constants {
    uint32_t guide_width, guide_height, analysis_width, analysis_height;
    uint32_t mode, grid, transfer_function, warmed;
    float visible_x, visible_y, offset_x, offset_y;
  };

  struct Upload {
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    ComResource source;
    Microsoft::WRL::ComPtr<ID3D12Fence> source_fence;
    uint64_t value = 0;

    bool Open(ID3D12Device* device) {
      if (FAILED(allocator->Reset())) return false;
      if (commands) return SUCCEEDED(commands->Reset(allocator.Get(), nullptr));
      return SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                                  IID_PPV_ARGS(&commands)));
    }

    bool Close() {
      if (SUCCEEDED(commands->Close())) return true;
      commands.Reset();
      return false;
    }
  };

  struct Product {
    nvof::Receipt receipt;
    Result result = Result::FAILED;
    uint64_t generation = 0, sequence = 0;
    ID3D12Resource* application_color = nullptr;
    bool copied = false;
    bool pending_wait = false;
    bool recorded = false;

    bool Matches(const FrameDx12& frame) const {
      return generation == frame.source_generation && sequence == frame.source_sequence
             && application_color == frame.color;
    }
  };

  nvof::Context optical_flow;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12Fence> upload_fence;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> upload_queue;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
  std::array<Upload, nvof::Context::SLOT_COUNT> conversions;
  std::array<Product, RING_SIZE> products;
  uint64_t submitted = 0;
  uint32_t next_input = 0, descriptor_size = 0, active_grid = 0;
  nvof::Preset preset = nvof::Preset::MEDIUM;
  bool failed = false;

  ~NvofMotionStage() {
    if (upload_fence == nullptr || submitted == 0) return;
    if (failed && upload_queue != nullptr && SUCCEEDED(device->GetDeviceRemovedReason())) {
      upload_queue->Signal(upload_fence.Get(), submitted);
    }
    const auto completed = upload_fence->GetCompletedValue();
    if (completed != UINT64_MAX && completed < submitted) {
      upload_fence->SetEventOnCompletion(submitted, nullptr);
    }
  }

  bool Initialize(ID3D12Device* face, uint32_t width, uint32_t height, const Shader& shader, nvof::Preset selected,
                  uint32_t grid = 4, bool temporal_hints = true, bool fit_device_extent = false) {
    if (face == nullptr || shader.data == nullptr || shader.size == 0) return false;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{.Format = DXGI_FORMAT_R8_UNORM};
    if (FAILED(face->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
        || (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0) return false;
    if (optical_flow.Initialize(face, {.width = width, .height = height, .grid = grid, .preset = selected,
                                    .temporal_hints = temporal_hints}, fit_device_extent) != nvof::Result::READY) return false;
    device = face;
    preset = selected;
    constexpr D3D12_DESCRIPTOR_RANGE ranges[]{
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 6, .BaseShaderRegister = 0},
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 3, .BaseShaderRegister = 0}};
    D3D12_ROOT_PARAMETER params[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
         .Constants = {.ShaderRegister = 0, .Num32BitValues = sizeof(Constants) / sizeof(uint32_t)}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &ranges[0]}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &ranges[1]}}};
    constexpr D3D12_STATIC_SAMPLER_DESC sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .MaxLOD = D3D12_FLOAT32_MAX};
    const D3D12_ROOT_SIGNATURE_DESC signature{
        .NumParameters = 3, .pParameters = params, .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))
        || FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC desc{.pRootSignature = root.Get(),
        .CS = {.pShaderBytecode = shader.data, .BytecodeLength = shader.size}};
    const D3D12_DESCRIPTOR_HEAP_DESC descriptor_heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = (nvof::Context::SLOT_COUNT + RING_SIZE) * 9, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipeline)))
        || FAILED(device->CreateDescriptorHeap(&descriptor_heap, IID_PPV_ARGS(&heap)))
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&upload_fence)))) return false;
    descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (auto& upload : conversions) {
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&upload.allocator)))
          || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, upload.allocator.Get(), nullptr,
                                              IID_PPV_ARGS(&upload.commands)))
          || FAILED(upload.commands->Close())) return false;
    }
    active_grid = optical_flow.configuration.grid;
    return true;
  }

  uint32_t SupportedGridMask() const { return optical_flow.capabilities.SupportedGridMask(); }
  uint32_t ActiveGrid() const { return active_grid; }

  void ReleaseCompletedSources() noexcept {
    if (upload_fence == nullptr) return;
    const auto completed = upload_fence->GetCompletedValue();
    if (completed == UINT64_MAX) return;
    for (auto& upload : conversions) {
      if (upload.value != 0 && completed >= upload.value) {
        upload.source.Reset();
        upload.source_fence.Reset();
      }
    }
  }

  bool Idle() const {
    if (upload_fence == nullptr) return true;
    const auto done = upload_fence->GetCompletedValue();
    return done == UINT64_MAX || (done >= submitted && optical_flow.Idle());
  }

  void Bind(ID3D12GraphicsCommandList* commands, uint32_t page, const Constants& constants, DXGI_FORMAT format,
            const std::array<ID3D12Resource*, 6>& sources, const std::array<ID3D12Resource*, 3>& targets) const {
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += page * 9 * descriptor_size;
    gpu.ptr += page * 9 * descriptor_size;
    const D3D12_GPU_DESCRIPTOR_HANDLE uav{gpu.ptr + 6 * descriptor_size};
    const std::array<DXGI_FORMAT, 6> srv_formats{format, DXGI_FORMAT_R16G16_SINT, DXGI_FORMAT_R16G16_SINT,
        DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM};
    for (size_t i = 0; i < sources.size(); ++i) {
      const D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = srv_formats[i],
          .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          .Texture2D = {.MipLevels = 1}};
      device->CreateShaderResourceView(sources[i], &view, cpu);
      cpu.ptr += descriptor_size;
    }
    constexpr std::array<DXGI_FORMAT, 3> uav_formats{DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16_FLOAT};
    for (size_t i = 0; i < targets.size(); ++i) {
      const D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = uav_formats[i], .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
      device->CreateUnorderedAccessView(targets[i], nullptr, &view, cpu);
      cpu.ptr += descriptor_size;
    }
    ID3D12DescriptorHeap* heaps[]{heap.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(root.Get());
    commands->SetPipelineState(pipeline.Get());
    commands->SetComputeRoot32BitConstants(0, sizeof(Constants) / sizeof(uint32_t), &constants, 0);
    commands->SetComputeRootDescriptorTable(1, gpu);
    commands->SetComputeRootDescriptorTable(2, uav);
  }

  static void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                         D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (before == after) return;
    const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                       .StateBefore = before, .StateAfter = after}};
    commands->ResourceBarrier(1, &barrier);
  }

  bool OrderVectors(Product& product) {
    if (!product.pending_wait) return true;
    if (FAILED(upload_queue->Wait(product.receipt.fence, product.receipt.value))) {
      optical_flow.CancelConsumer(product.receipt);
      product = {};
      failed = true;
      return false;
    }
    product.pending_wait = false;
    return true;
  }

  Result Stage(const StageNvofDx12& stage, const Constants& constants, DXGI_FORMAT format,
               ID3D12Resource* captured_color, D3D12_RESOURCE_STATES* capture_state, bool defer_wait = false) {
    const auto& frame = *stage.source;
    auto& product = products[frame.slot];
    if (product.Matches(frame)) {
      if (!defer_wait && !OrderVectors(product)) return Result::FAILED;
      return product.result;
    }
    if (product.receipt.value != 0) {
      optical_flow.CancelConsumer(product.receipt);
    }
    product = {.generation = frame.source_generation, .sequence = frame.source_sequence, .application_color = frame.color};
    if (failed) return product.result;
    auto* queue = stage.queue;
    if (upload_queue == nullptr) upload_queue = queue;
    if (upload_queue.Get() != queue) return product.result;
    const uint32_t upload_slot = static_cast<uint32_t>(submitted % conversions.size());
    auto& upload = conversions[upload_slot];
    const auto completed = upload_fence->GetCompletedValue();
    if (completed == UINT64_MAX || completed < upload.value) return product.result;
    if (!optical_flow.EnqueueInputWait(queue, next_input) || !upload.Open(device.Get())) return product.result;
    auto* commands = upload.commands.Get();
    auto* const luma = optical_flow.inputs[next_input].texture.Get();
    // Reuse the ordinary estimator snapshot; the main estimator must not
    // repeat this copy. The source need not support an SRV (e.g. DXGI B).
    constexpr auto sr = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    Transition(commands, frame.color, frame.color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(commands, captured_color, *capture_state, D3D12_RESOURCE_STATE_COPY_DEST);
    commands->CopyResource(captured_color, frame.color);
    Transition(commands, frame.color, D3D12_RESOURCE_STATE_COPY_SOURCE, frame.color_state);
    Transition(commands, captured_color, D3D12_RESOURCE_STATE_COPY_DEST, sr);
    Transition(commands, luma, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Bind(commands, upload_slot, constants, format, {captured_color}, {luma});
    commands->Dispatch((constants.analysis_width + 7) / 8, (constants.analysis_height + 7) / 8, 1);
    Transition(commands, luma, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (!upload.Close() || (stage.source_fence != nullptr
        && FAILED(queue->Wait(stage.source_fence, stage.source_value)))) return product.result;
    // Retain the source only after all pre-submit failure points have passed.
    upload.source = frame.color;
    upload.source_fence = stage.source_fence;
    ID3D12CommandList* lists[]{commands};
    queue->ExecuteCommandLists(1, lists);
    *capture_state = sr;
    product.copied = true;
    upload.value = ++submitted;
    if (FAILED(queue->Signal(upload_fence.Get(), upload.value))) {
      failed = true;
      return product.result;
    }
    const auto receipt_status = optical_flow.Execute({.generation = frame.source_generation, .sequence = frame.source_sequence,
        .current_input = next_input, .output_slot = upload_slot, .producer_fence = upload_fence.Get(),
        .producer_value = upload.value, .reset = frame.reset}, &product.receipt);
    if (receipt_status == nvof::Result::WARMING || receipt_status == nvof::Result::READY) {
      next_input ^= 1u;
      product.result = Result::WARMING;
    }
    if (receipt_status == nvof::Result::READY) {
      product.pending_wait = true;
      if (!defer_wait && !OrderVectors(product)) return Result::FAILED;
      product.result = Result::READY;
    }
    return product.result;
  }

  bool Record(const FrameDx12& frame, Constants constants, DXGI_FORMAT format, ID3D12Resource* motion,
              ID3D12Resource* confidence, bool* ready) {
    auto& product = products[frame.slot];
    if (!product.Matches(frame) || (product.result != Result::READY && product.result != Result::WARMING)) return false;
    // The deferred entry keeps the same DIRECT owner. Its independent
    // colour prefix has now been submitted ahead of the first vector read.
    if (!OrderVectors(product)) return false;
    product.recorded = true;
    *ready = (product.result == Result::READY);
    const auto& written = product.receipt;
    constants.mode = 1;
    constants.warmed = (*ready ? 1u : 0u);
    constants.grid = (*ready ? written.grid : 1u);
    const std::array reader{written.motion, written.reverse_motion, written.cost, written.previous_luma, written.current_luma};
    if (*ready) {
      for (auto* item : reader) {
        Transition(frame.commands, item, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      }
    }
    Bind(frame.commands, nvof::Context::SLOT_COUNT + frame.slot, constants, format,
        {nullptr, reader[0], reader[1], reader[2], reader[3], reader[4]}, {nullptr, motion, confidence});
    frame.commands->Dispatch((constants.guide_width + 7) / 8, (constants.guide_height + 7) / 8, 1);
    if (*ready) {
      for (auto* item : reader) {
        Transition(frame.commands, item, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
      }
    }
    return true;
  }

  void Discard(const FrameDx12& frame) {
    auto& product = products[frame.slot];
    if (!product.Matches(frame)) return;
    if (product.receipt.value != 0) {
      optical_flow.CancelConsumer(product.receipt);
    }
    product = {};
    optical_flow.ResetHistory();
  }

  void Commit(const SubmittedDx12& frame) {
    auto& product = products[frame.slot];
    if (product.generation != frame.source_generation || product.sequence != frame.source_sequence
        || product.result != Result::READY || !product.recorded) return;
    if (optical_flow.CommitConsumer(product.receipt, frame.fence, frame.value)) {
      product.receipt = {};
    } else {
      failed = true;
    }
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
