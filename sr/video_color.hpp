/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in dlssnr.hpp's internal namespace after the Present recorder.
namespace video {

class ColorPass {
  using Frame = temporal_backend::VideoFrameDx12;
  template <class T>
  using ComPtr = Microsoft::WRL::ComPtr<T>;

  enum class Operation : UINT { SCALE, ENCODE, DECODE, RESOLVE_HDR10 };
  // Managed DXGI has separate host and FG slots, each with a spare.
  static constexpr UINT SLOT_COUNT = 2 * (DXGI_MAX_SWAP_CHAIN_BUFFERS + 1);
  static constexpr UINT DESCRIPTORS = 3;
  static constexpr UINT OPERATIONS = static_cast<UINT>(Operation::RESOLVE_HDR10) + 1;

  struct Packed {
    ComPtr<ID3D12Resource> input, output;
  };

 public:
  void RetireBuffers() noexcept { packed_ = {}; }

  HRESULT Prepare(const Frame& frame) noexcept {
    if (frame.input == nullptr || frame.output == nullptr || frame.input == frame.output || frame.commands == nullptr
        || frame.queue == nullptr || frame.slot >= SLOT_COUNT) return E_INVALIDARG;
    const auto source = frame.input->GetDesc();
    const auto target = frame.output->GetDesc();
    if (source.Format != target.Format) return DXGI_ERROR_UNSUPPORTED;
    const bool sc_rgb = source.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    const bool hdr10 = source.Format == DXGI_FORMAT_R10G10B10A2_UNORM
        && frame.color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    if (!sc_rgb && !hdr10) {
      packed_ = {};
      return source.Format == DXGI_FORMAT_R8G8B8A8_UNORM || source.Format == DXGI_FORMAT_R10G10B10A2_UNORM
                 ? S_OK : DXGI_ERROR_UNSUPPORTED;
    }
    if (const auto hr = EnsurePipeline(frame.queue); FAILED(hr)) return hr;
    // Encode, NGX and Decode all execute in order on the same DIRECT queue.
    // The frontend drains before changing formats, dimensions or color
    // space. Only descriptors, not intermediate images, need per-slot storage.
    const auto reserve = [&](const D3D12_RESOURCE_DESC& size, ComPtr<ID3D12Resource>* image) {
      if (*image != nullptr) {
        const auto current = (*image)->GetDesc();
        if (current.Width == size.Width && current.Height == size.Height) return S_OK;
      }
      return temporal_backend::AllocateVideoColor(device_.Get(), {static_cast<UINT>(size.Width), size.Height},
                                                  DXGI_FORMAT_R10G10B10A2_UNORM, image->ReleaseAndGetAddressOf());
    };
    if (sc_rgb) {
      if (const auto hr = reserve(source, std::addressof(packed_.input)); FAILED(hr)) return hr;
    } else {
      packed_.input.Reset();
    }
    if (const auto hr = reserve(target, std::addressof(packed_.output)); FAILED(hr)) return hr;
    return S_OK;
  }

  HRESULT Fallback(const Frame& frame, ID3D12Resource* input) noexcept {
    if (input == nullptr || frame.output == nullptr || input == frame.output || frame.commands == nullptr
        || frame.queue == nullptr || frame.slot >= SLOT_COUNT) return E_INVALIDARG;
    const auto source = input->GetDesc();
    const auto target = frame.output->GetDesc();
    if (source.Format != target.Format) return DXGI_ERROR_UNSUPPORTED;
    if (source.Width == target.Width && source.Height == target.Height) {
      Transition(frame.commands, input, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      Transition(frame.commands, frame.output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      frame.commands->CopyResource(frame.output, input);
      Transition(frame.commands, frame.output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      Transition(frame.commands, input, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      return S_OK;
    }
    if (const auto hr = EnsurePipeline(frame.queue); FAILED(hr)) return hr;
    Dispatch(frame, Operation::SCALE, input, input, frame.output);
    return S_OK;
  }

  HRESULT Encode(const Frame& frame, ID3D12Resource* input, ID3D12Resource** video_input,
                 ID3D12Resource** video_output) noexcept {
    if (video_input == nullptr || video_output == nullptr || input == nullptr || input == frame.output
        || frame.slot >= SLOT_COUNT) return E_INVALIDARG;
    *video_input = packed_.input ? packed_.input.Get() : input;
    *video_output = packed_.output ? packed_.output.Get() : frame.output;
    if (packed_.input) Dispatch(frame, Operation::ENCODE, input, input, *video_input);
    return S_OK;
  }

  HRESULT Decode(const Frame& frame, ID3D12Resource* scene) noexcept {
    if (frame.slot >= SLOT_COUNT || !scene || scene == frame.output) return E_INVALIDARG;
    if (!packed_.output) return S_OK;
    const auto operation = packed_.input ? Operation::DECODE : Operation::RESOLVE_HDR10;
    Dispatch(frame, operation, packed_.output.Get(), scene, frame.output);
    return S_OK;
  }

 private:
  HRESULT EnsurePipeline(ID3D12CommandQueue* queue) noexcept {
    if (views_ != nullptr) return S_OK;
    if (device_ == nullptr) {
      const auto hr = queue->GetDevice(IID_PPV_ARGS(&device_));
      if (FAILED(hr)) return hr;
    }
    if (root_ == nullptr) {
      const auto hr = device_->CreateRootSignature(0, __video_color.data(), __video_color.size(), IID_PPV_ARGS(&root_));
      if (FAILED(hr)) return hr;
    }
    if (pipeline_ == nullptr) {
      const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{
          .pRootSignature = root_.Get(), .CS = {__video_color.data(), __video_color.size()}};
      const auto hr = device_->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pipeline_));
      if (FAILED(hr)) return hr;
    }
    const D3D12_DESCRIPTOR_HEAP_DESC heap{
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = SLOT_COUNT * OPERATIONS * DESCRIPTORS,
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    stride_ = device_->GetDescriptorHandleIncrementSize(heap.Type);
    return device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views_));
  }

  void Dispatch(const Frame& frame, Operation operation, ID3D12Resource* input,
                ID3D12Resource* scene, ID3D12Resource* output) noexcept {
    // Never overwrite an earlier table in the list, even if NGX failed
    // between Encode and Fallback. The frontend retires the slot before reuse.
    const auto offset = (frame.slot * OPERATIONS + static_cast<UINT>(operation)) * DESCRIPTORS * stride_;
    auto cpu = views_->GetCPUDescriptorHandleForHeapStart();
    auto gpu = views_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += offset;
    gpu.ptr += offset;
    device_->CreateShaderResourceView(input, nullptr, cpu);
    cpu.ptr += stride_;
    device_->CreateShaderResourceView(scene, nullptr, cpu);
    cpu.ptr += stride_;
    device_->CreateUnorderedAccessView(output, nullptr, nullptr, cpu);

    D3D12_RESOURCE_BARRIER transitions[]{
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {input, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {output, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {scene, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}}};
    const UINT count = input == scene ? 2 : 3;
    auto* commands = frame.commands;
    commands->ResourceBarrier(count, transitions);
    ID3D12DescriptorHeap* heaps[]{views_.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(root_.Get());
    commands->SetPipelineState(pipeline_.Get());
    commands->SetComputeRoot32BitConstant(0, static_cast<UINT>(operation), 0);
    commands->SetComputeRootDescriptorTable(1, gpu);
    const auto target = output->GetDesc();
    commands->Dispatch((static_cast<UINT>(target.Width) + 7u) / 8u, (target.Height + 7u) / 8u, 1);
    for (auto& barrier : transitions) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(count, transitions);
  }

  Packed packed_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12RootSignature> root_;
  ComPtr<ID3D12PipelineState> pipeline_;
  ComPtr<ID3D12DescriptorHeap> views_;
  UINT stride_ = 0;
};

}  // namespace video
