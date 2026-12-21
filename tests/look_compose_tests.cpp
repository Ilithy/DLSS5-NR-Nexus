/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <DirectXPackedVector.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <filesystem>
#include <tuple>
#include <vector>

#include "d3d12_test_gpu.hpp"
#include "../look_stage.hpp"
#include "../edit_reuse_pipeline.hpp"
#include "../look_accumulation_delivery.hpp"

namespace {
using d3d12_test::Check;
using d3d12_test::ComPtr;
using d3d12_test::Gpu;
using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;
namespace look = renodx::addons::dlss5::look;

constexpr UINT kWidth = 35;
constexpr UINT kHeight = 18;
constexpr UINT kBaseX = 3;
constexpr UINT kBaseY = 2;
constexpr UINT kGuideWidth = kWidth + 6;
constexpr UINT kGuideHeight = kHeight + 4;
constexpr UINT kPixels = kWidth * kHeight;
constexpr UINT kTargetX = 16;  // straddles the 16x16 shader tile's patch border
constexpr UINT kTargetY = 8;
constexpr UINT kTarget = kTargetY * kWidth + kTargetX;
constexpr UINT kTags = ((kWidth + 15) / 16) * ((kHeight + 15) / 16);
constexpr UINT kHistoryWords = kPixels * 3 + kTags;
constexpr float kJitterX = .6f;
constexpr float kJitterY = .6f;
constexpr float kPastBiasX = .16f;
constexpr float kPastBiasY = -.21f;
constexpr float kDeltaA = .039f;
constexpr float kDeltaB = .054f;
constexpr DXGI_FORMAT kColor = DXGI_FORMAT_R32G32B32A32_FLOAT;
constexpr DXGI_FORMAT kOutput = DXGI_FORMAT_R16G16B16A16_FLOAT;

float Decode(float x) {
  return x <= .04045f ? x / 12.92f : std::pow((x + .055f) / 1.055f, 2.4f);
}
float Encode(float x) {
  return x <= .0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.f / 2.4f) - .055f;
}

void Equal(float actual, float expected, float tolerance, const char* name) {
  if (!std::isfinite(actual) || std::abs(actual - expected) > tolerance) {
    std::cerr << name << " actual=" << actual << " expected=" << expected << '\n';
    throw std::runtime_error(name);
  }
}

ComPtr<ID3D12Resource> DefaultUav(Gpu& gpu, D3D12_RESOURCE_DESC desc,
                                D3D12_RESOURCE_STATES initial = D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ComPtr<ID3D12Resource> resource;
  Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
      initial, nullptr, IID_PPV_ARGS(&resource))), "UAV create");
  return resource;
}

ComPtr<ID3D12Resource> NewHistory(Gpu& gpu, UINT words, uint32_t fill = 0) {
  const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = static_cast<uint64_t>(words) * sizeof(uint32_t), .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
      .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  auto result = DefaultUav(gpu, desc, D3D12_RESOURCE_STATE_COPY_DEST);
  auto backing = gpu.Buffer(desc.Width, D3D12_HEAP_TYPE_UPLOAD);
  void* mapped = nullptr;
  const D3D12_RANGE no_read{0, 0};
  Check(SUCCEEDED(backing->Map(0, &no_read, &mapped)), "history initialization upload");
  std::fill_n(static_cast<uint32_t*>(mapped), words, fill);
  backing->Unmap(0, nullptr);
  gpu.list->CopyBufferRegion(result.Get(), 0, backing.Get(), 0, desc.Width);
  gpu.Retain(backing.Get());
  gpu.Transition(result.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  return result;
}

template <class T>
ComPtr<ID3D12Resource> Upload(Gpu& gpu, UINT width, UINT height, DXGI_FORMAT format,
                             const std::vector<T>& pixels) {
  auto resource = gpu.Texture(width, height, format, D3D12_RESOURCE_STATE_COPY_DEST);
  auto transfer = gpu.CreateTextureTransfer(resource.Get());
  gpu.UploadTexture(resource.Get(), transfer, reinterpret_cast<const uint8_t*>(pixels.data()),
                    pixels.size() * sizeof(T), transfer.row_bytes);
  gpu.Transition(resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  return resource;
}

std::vector<float> Colors(const std::vector<float>& proxy, float edit) {
  std::vector<float> pix;
  pix.reserve(proxy.size() * 4);
  for (float p : proxy) {
    const auto v = edit == 0.f ? p : Encode(Decode(p) + edit);
    pix.insert(pix.end(), {v, v, v, 1.f});
  }
  return pix;
}

std::vector<uint32_t> ReadHistory(Gpu& gpu, ID3D12Resource* resource) {
  const auto bytes = static_cast<size_t>(resource->GetDesc().Width);
  auto readback = gpu.Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
  gpu.Transition(resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.list->CopyBufferRegion(readback.Get(), 0, resource, 0, bytes);
  gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  gpu.Submit();
  void* mapped = nullptr;
  const D3D12_RANGE read_range{0, bytes};
  Check(SUCCEEDED(readback->Map(0, &read_range, &mapped)), "history readback");
  std::vector<uint32_t> result(bytes / 4);
  std::memcpy(result.data(), mapped, bytes);
  const D3D12_RANGE no_write{0, 0};
  readback->Unmap(0, &no_write);
  return result;
}

void SubmitAgain(Gpu& gpu, ID3D12GraphicsCommandList* list) {
  ID3D12CommandList* command[]{list};
  gpu.queue->ExecuteCommandLists(1, command);
  Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "native replay signal");
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Check(event != nullptr, "native replay event");
  const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
  const auto wait = SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
  CloseHandle(event);
  Check(wait == WAIT_OBJECT_0, "native replay actual completion");
}

void WriteWords(Gpu& gpu, ID3D12Resource* resource, const std::vector<uint32_t>& words) {
  const uint64_t bytes = words.size() * sizeof(uint32_t);
  Check(resource->GetDesc().Width == bytes, "exact selector history extent");
  auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
  void* data = nullptr;
  const D3D12_RANGE no_read{0, 0};
  Check(SUCCEEDED(upload->Map(0, &no_read, &data)), "selector upload");
  std::memcpy(data, words.data(), bytes);
  upload->Unmap(0, nullptr);
  gpu.Transition(resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.list->CopyBufferRegion(resource, 0, upload.Get(), 0, bytes);
  gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  gpu.Retain(upload.Get());
}

void TestStatusReceipts() {
  look::InvalidateAcceptedStatuses();
  const auto configure = [](look::ColorDelivery* claim, uintptr_t owner, int64_t ns) {
    using SourceKind = renodx::addons::dlss5::internal::present_frame_policy::SourceKind;
    claim->frame = {.output = {.swapchain = owner, .device = 777, .generation = 13},
        .source = {.kind = SourceKind::APPLICATION, .source = owner, .generation = 13, .sequence = 42, .output_epoch = 13},
        .time = {.ticks = ns, .clock = owner}, .region = {.width = 35, .height = 18}};
    claim->configuration = 12;
    claim->recorded_ns = ns;
    claim->statuses[0] = look::Status::NATIVE;
  };
  constexpr int64_t now = 1'000'000'000;
  look::ColorDelivery rejected;
  configure(&rejected, 44, now);
  Check(look::ReadAcceptedStatus(0, 12, now) == look::Status::NONE, "recording alone is not a player status");
  rejected.Resolve(false);
  rejected.Resolve(true);
  Check(look::ReadAcceptedStatus(0, 12, now) == look::Status::NONE, "rejected colour cannot set a player status later");
  look::ColorDelivery accepted;
  configure(&accepted, 44, now);
  accepted.Resolve(true);
  Check(look::ReadAcceptedStatus(0, 12, now) == look::Status::NATIVE, "actual owner receipt publishes consumed motion");
#if defined(NR_NEXUS_DEV_CONTROL)
  look::AcceptedPassReceipt receipt;
  Check(look::ReadAcceptedStatus(0, 12, now, &receipt) == look::Status::NATIVE
            && receipt.frame.output.swapchain == 44 && receipt.frame.source.sequence == 42 && receipt.recorded_ns == now,
        "DEV reads the actual accepted colour owner and source frame");
  look::ColorDelivery tail;
  constexpr int64_t tail_ns = now + 250'000'000;
  configure(&tail, 44, tail_ns);
  tail.frame.source.sequence = 58;
  tail.statuses[0] = look::Status::NONE;
  tail.statuses[1] = look::Status::BUILDING;
  tail.Resolve(true);
  const auto check_pass = [&](uint32_t pass, look::Status expected, uint64_t sequence) {
    return look::ReadAcceptedStatus(pass, 12, tail_ns, &receipt) == expected && receipt.frame.source.sequence == sequence;
  };
  Check(check_pass(0, look::Status::NATIVE, 42) && check_pass(1, look::Status::BUILDING, 58),
        "DEV does not ascribe a later group's frame identity to an earlier Pass");
  Check(look::ReadAcceptedStatus(0, 12, now + 301'000'000, &receipt) == look::Status::NONE
            && receipt.frame.source.sequence == 0,
        "a fresh tail does not make a stale earlier Pass receipt current");
  look::ColorDelivery second_output;
  configure(&second_output, 92, tail_ns);
  second_output.Resolve(true);
  Check(look::ReadAcceptedStatus(0, 12, tail_ns, &receipt) == look::Status::NONE
            && receipt.frame.source.sequence == 0,
        "two live colour owners do not imply an exact selection");
#endif
  look::ColorDelivery old_mode;
  configure(&old_mode, 44, now + 1000);
  look::InvalidateAcceptedStatuses();
  old_mode.Resolve(true);
  Check(look::ReadAcceptedStatus(0, 12, now + 1000) == look::Status::NONE, "old mode's late receipt cannot restore its status");
}

void TestGroupSelection(Gpu& gpu, const wchar_t* shader_path) {
  namespace reuse = renodx::addons::dlss5::edit_reuse;
  ComPtr<ID3DBlob> code, errors, signature;
  const HRESULT compiled = D3DCompileFromFile(shader_path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
      "main", "cs_5_1", D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &code, &errors);
  if (errors != nullptr) std::cerr << static_cast<const char*>(errors->GetBufferPointer()) << '\n';
  Check(SUCCEEDED(compiled), "real selector shader compile");
  Check(SUCCEEDED(reuse::SerializeRootSignature(D3D12SerializeRootSignature, &signature, errors.ReleaseAndGetAddressOf())),
      "production selector root ABI");
  ComPtr<ID3D12RootSignature> root;
  Check(SUCCEEDED(gpu.device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
      IID_PPV_ARGS(&root))), "real selector root");
  ComPtr<ID3D12PipelineState> program;
  const D3D12_COMPUTE_PIPELINE_STATE_DESC state{.pRootSignature = root.Get(),
      .CS = {code->GetBufferPointer(), code->GetBufferSize()}};
  Check(SUCCEEDED(gpu.device->CreateComputePipelineState(&state, IID_PPV_ARGS(&program))), "selector graphics state");

  constexpr UINT kOther = kWidth * (kHeight - 1) + (kWidth - 1);
  constexpr UINT kGood = kWidth + 3;
  constexpr uint32_t kGuideAndEditValid = (1u << 30) | (1u << 31);
  std::vector<uint32_t> edit_words(kHistoryWords, 0);
  for (UINT pixel = 0; pixel < kPixels; ++pixel) edit_words[pixel * 3 + 2] = kGuideAndEditValid | pixel;
  std::fill_n(edit_words.begin() + 3 * kPixels, kTags, 7u);
  auto a = NewHistory(gpu, kHistoryWords);
  auto b = NewHistory(gpu, kHistoryWords);
  WriteWords(gpu, a.Get(), edit_words);
  WriteWords(gpu, b.Get(), edit_words);
  auto first = NewHistory(gpu, kPixels);
  auto second = NewHistory(gpu, kPixels);
  std::vector<uint32_t> validity(kPixels, 1u);
  validity[kTarget] = 0u;
  WriteWords(gpu, first.Get(), validity);
  validity[kTarget] = 1u;
  validity[kOther] = 0u;
  WriteWords(gpu, second.Get(), validity);
  constexpr std::array raw{.375f, .4375f, .625f, .875f};
  constexpr std::array edited{.5f, .25f, .125f, 1.f};
  std::vector<std::array<float, 4>> original_pixels(kPixels, raw), edited_pixels(kPixels, edited);
  auto original = Upload(gpu, kWidth, kHeight, kColor, original_pixels);
  auto desc = original->GetDesc();
  auto output = DefaultUav(gpu, desc, D3D12_RESOURCE_STATE_COPY_DEST);
  auto transfer = gpu.CreateTextureTransfer(output.Get());
  gpu.UploadTexture(output.Get(), transfer, reinterpret_cast<const uint8_t*>(edited_pixels.data()),
      edited_pixels.size() * sizeof(edited_pixels[0]), transfer.row_bytes);
  gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  gpu.Submit();

  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      .NumDescriptors = 7, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  ComPtr<ID3D12DescriptorHeap> heap;
  Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap))), "selector descriptors");
  const auto stride = gpu.device->GetDescriptorHandleIncrementSize(heap_desc.Type);
  const auto at = [&](UINT i) { return D3D12_CPU_DESCRIPTOR_HANDLE{heap->GetCPUDescriptorHandleForHeapStart().ptr + i * stride}; };
  const auto gpu_at = [&](UINT i) { return D3D12_GPU_DESCRIPTOR_HANDLE{heap->GetGPUDescriptorHandleForHeapStart().ptr + i * stride}; };
  for (UINT i = 0; i < 5; ++i) {
    const D3D12_SHADER_RESOURCE_VIEW_DESC srv{.Format = (i == 2 ? DXGI_FORMAT_R32G32_FLOAT : i == 3 ? DXGI_FORMAT_R32_FLOAT : kColor),
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING, .Texture2D = {.MipLevels = 1}};
    gpu.device->CreateShaderResourceView(i == 4 ? original.Get() : nullptr, &srv, at(i));
  }
  D3D12_UNORDERED_ACCESS_VIEW_DESC uav{.Format = kColor, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
  gpu.device->CreateUnorderedAccessView(output.Get(), nullptr, &uav, at(5));
  uav.Format = DXGI_FORMAT_R32G32_FLOAT;
  gpu.device->CreateUnorderedAccessView(nullptr, nullptr, &uav, at(6));
  const auto select = [&](ID3D12GraphicsCommandList* list, ID3D12Resource* validity_buffer) {
    list->SetPipelineState(program.Get());
    list->SetComputeRootSignature(root.Get());
    ID3D12DescriptorHeap* heaps[]{heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, gpu_at(0));
    list->SetComputeRootDescriptorTable(1, gpu_at(5));
    list->SetComputeRootDescriptorTable(2, gpu_at(6));
    for (UINT slot = 3; slot < 6; ++slot) list->SetComputeRootUnorderedAccessView(slot, validity_buffer->GetGPUVirtualAddress());
    std::array<uint32_t, reuse::kReuseConstantCount> constants{kWidth, kHeight, kWidth, kHeight,
        std::bit_cast<uint32_t>(1.f), std::bit_cast<uint32_t>(1.f), 4u};
    constants[12] = kWidth; constants[13] = kHeight; constants[17] = 7u; constants[18] = 7u;
    list->SetComputeRoot32BitConstants(reuse::kReuseRootConstants, static_cast<UINT>(constants.size()), constants.data(), 0);
    const std::array history{a.Get(), b.Get(), validity_buffer, validity_buffer};
    for (UINT slot = 0; slot < history.size(); ++slot) {
      list->SetComputeRootUnorderedAccessView(reuse::kHistoryRootBase + slot, history[slot]->GetGPUVirtualAddress());
    }
    list->Dispatch((kWidth + 7u) / 8u, (kHeight + 7u) / 8u, 1);
    look::UavBarrierAll(list);
  };
  ComPtr<ID3D12CommandAllocator> old_allocator;
  ComPtr<ID3D12GraphicsCommandList> old_selection;
  Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&old_allocator)))
        && SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, old_allocator.Get(), nullptr,
            IID_PPV_ARGS(&old_selection))), "replayable selector list");
  select(old_selection.Get(), first.Get());
  select(old_selection.Get(), second.Get());
  Check(SUCCEEDED(old_selection->Close()), "selector list close");
  SubmitAgain(gpu, old_selection.Get());
  const auto out_a = ReadHistory(gpu, a.Get());
  const auto out_b = ReadHistory(gpu, b.Get());
  const auto edit_bit = (1u << 31);
  edit_words[kTarget * 3 + 2] &= ~edit_bit;
  edit_words[kOther * 3 + 2] &= ~edit_bit;
  Check(out_a == edit_words && out_b == edit_words, "group fallback clears precisely the union of invalid pixels in both halves");
  gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(output.Get(), transfer);
  gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  gpu.Submit();
  const auto image = gpu.ReadTexture(transfer);
  auto pixel = [&](UINT i) { std::array<float, 4> values; std::memcpy(values.data(), image.data() + i * sizeof(values), sizeof(values)); return values; };
  Check(pixel(kTarget) == raw && pixel(kOther) == raw && pixel(kGood) == edited, "fallback colour is exactly original in either layer's invalid pixel");
  edit_words[kTarget * 3 + 2] |= edit_bit;
  edit_words[kOther * 3 + 2] |= edit_bit;
  std::fill_n(edit_words.begin() + 3 * kPixels, kTags, 8u);
  WriteWords(gpu, a.Get(), edit_words);
  WriteWords(gpu, b.Get(), edit_words);
  gpu.Submit();
  SubmitAgain(gpu, old_selection.Get());
  Check(ReadHistory(gpu, a.Get()) == edit_words && ReadHistory(gpu, b.Get()) == edit_words,
      "truly replayed old selector cannot erase any newer history word");
  std::cout << "WARP x2 selection: two layer fallbacks copy exact original and invalidate both candidates; stale GPU replay preserves bytes\n";
}

void CheckDebug(ID3D12InfoQueue* validation) {
  for (UINT64 i = 0; i < validation->GetNumStoredMessages(); ++i) {
    SIZE_T bytes = 0;
    validation->GetMessage(i, nullptr, &bytes);
    std::vector<uint8_t> data(bytes);
    auto* message = reinterpret_cast<D3D12_MESSAGE*>(data.data());
    Check(SUCCEEDED(validation->GetMessage(i, message, &bytes)), "D3D12 debug result");
    if (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR || message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION) {
      std::cerr << message->pDescription << '\n';
      throw std::runtime_error("D3D12 debug layer error");
    }
  }
}

std::array<float, 2> Vector(UINT x, UINT y) {
  return {XMConvertHalfToFloat(XMConvertFloatToHalf(-1.3f + .27f * static_cast<float>((x + 2 * y) % 5))),
          XMConvertHalfToFloat(XMConvertFloatToHalf(.05f + .23f * static_cast<float>((2 * x + y) % 5)))};
}

float Sample(const std::vector<float>& p, float x, float y) {
  x = std::clamp(x, 0.f, static_cast<float>(kWidth - 1));
  y = std::clamp(y, 0.f, static_cast<float>(kHeight - 1));
  const auto x0 = static_cast<UINT>(x), y0 = static_cast<UINT>(y);
  const auto x1 = std::min(x0 + 1, kWidth - 1), y1 = std::min(y0 + 1, kHeight - 1);
  return std::lerp(std::lerp(p[y0 * kWidth + x0], p[y0 * kWidth + x1], x - x0),
                   std::lerp(p[y1 * kWidth + x0], p[y1 * kWidth + x1], x - x0), y - y0);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  try {
    Check(argc == 3, "supply Compose and selector shader paths");
    ComPtr<ID3D12Debug> debug;
    Check(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))), "mandatory D3D12 debug layer");
    debug->EnableDebugLayer();
    Gpu gpu;
    ComPtr<ID3D12InfoQueue> validation;
    Check(SUCCEEDED(gpu.device.As(&validation)), "debug info queue");
    ComPtr<ID3DBlob> bytes;
    ComPtr<ID3DBlob> diagnostics;
    const auto compiled = D3DCompileFromFile(argv[1], nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "cs_5_1", D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &bytes, &diagnostics);
    if (diagnostics != nullptr) std::cerr << static_cast<const char*>(diagnostics->GetBufferPointer()) << '\n';
    Check(SUCCEEDED(compiled), "Compose shader compile");

    ComPtr<ID3DBlob> root_bytes;
    Check(SUCCEEDED(look::SerializeRootSignature(D3D12SerializeRootSignature,
        &root_bytes, diagnostics.ReleaseAndGetAddressOf())), "actual renderer Look shader root ABI");
    ComPtr<ID3D12RootSignature> root;
    Check(SUCCEEDED(gpu.device->CreateRootSignature(0, root_bytes->GetBufferPointer(), root_bytes->GetBufferSize(),
        IID_PPV_ARGS(&root))), "actual shader root");
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipe_desc{.pRootSignature = root.Get(),
        .CS = {bytes->GetBufferPointer(), bytes->GetBufferSize()}};
    ComPtr<ID3D12PipelineState> program;
    Check(SUCCEEDED(gpu.device->CreateComputePipelineState(&pipe_desc, IID_PPV_ARGS(&program))), "actual shader pipeline");

    const auto chain_path = std::filesystem::path(argv[1]).parent_path() / "look_chain_exit.cs_5_1.hlsl";
    const auto chain_compiled = D3DCompileFromFile(chain_path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "cs_5_1", D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, bytes.ReleaseAndGetAddressOf(),
        diagnostics.ReleaseAndGetAddressOf());
    if (diagnostics != nullptr) std::cerr << static_cast<const char*>(diagnostics->GetBufferPointer()) << '\n';
    Check(SUCCEEDED(chain_compiled), "chain exit shader compile");
    auto chain_desc = pipe_desc;
    chain_desc.CS = {bytes->GetBufferPointer(), bytes->GetBufferSize()};
    ComPtr<ID3D12PipelineState> chain_program;
    Check(SUCCEEDED(gpu.device->CreateComputePipelineState(&chain_desc, IID_PPV_ARGS(&chain_program))),
          "actual chain exit shader pipeline");

    std::vector<float> seed(kPixels), next(kPixels);
    std::vector<uint16_t> m(static_cast<size_t>(kGuideWidth) * kGuideHeight * 2, XMConvertFloatToHalf(75.f));
    for (UINT y = 0; y < kHeight; ++y) {
      for (UINT x = 0; x < kWidth; ++x) {
        seed[y * kWidth + x] = .22f + .105f * static_cast<float>((x * 3 + y * 2) % 6);
        const auto v = Vector(x, y);
        const size_t idx = 2u * ((kBaseY + y) * kGuideWidth + kBaseX + x);
        m[idx] = XMConvertFloatToHalf(v[0]);
        m[idx + 1u] = XMConvertFloatToHalf(v[1]);
      }
    }
    for (UINT y = 0; y < kHeight; ++y) {
      for (UINT x = 0; x < kWidth; ++x) {
        const auto v = Vector(x + 1, y + 1);
        next[y * kWidth + x] = Sample(seed, x + v[0] + kPastBiasX, y + v[1] + kPastBiasY);
      }
    }
    auto cut = next;
    cut[kTarget - kWidth - 1] = .94f;  // same target color, only an adjacent raw-guide pixel changes
    auto seed_p = Upload(gpu, kWidth, kHeight, kColor, Colors(seed, 0.f));
    auto seed_n = Upload(gpu, kWidth, kHeight, kColor, Colors(seed, kDeltaA));
    auto next_p = Upload(gpu, kWidth, kHeight, kColor, Colors(next, 0.f));
    auto next_n = Upload(gpu, kWidth, kHeight, kColor, Colors(next, kDeltaB));
    auto cut_p = Upload(gpu, kWidth, kHeight, kColor, Colors(cut, 0.f));
    auto motion = Upload(gpu, kGuideWidth, kGuideHeight, DXGI_FORMAT_R16G16_FLOAT, m);
    std::vector<float> confidence_full(kPixels, 1.f), confidence_reveal(confidence_full);
    confidence_reveal[kTarget] = -.5f;
    auto confidence = Upload(gpu, kWidth, kHeight, DXGI_FORMAT_R32_FLOAT, confidence_full);
    auto reveal = Upload(gpu, kWidth, kHeight, DXGI_FORMAT_R32_FLOAT, confidence_reveal);
    auto low_confidence = Upload(gpu, kWidth, kHeight, DXGI_FORMAT_R32_FLOAT, std::vector<float>(kPixels, .125f));
    auto mid_confidence = Upload(gpu, kWidth, kHeight, DXGI_FORMAT_R32_FLOAT, std::vector<float>(kPixels, .425f));
    std::vector<uint32_t> keep_all(kPixels, 0xffffffffu), blocked_mask(keep_all);
    blocked_mask[kTarget] = 0xffffff00u;
    auto mask = Upload(gpu, kWidth, kHeight, DXGI_FORMAT_R8G8B8A8_UNORM, keep_all);
    auto masked = Upload(gpu, kWidth, kHeight, DXGI_FORMAT_R8G8B8A8_UNORM, blocked_mask);

    auto output_desc = next_p->GetDesc();
    output_desc.Format = kOutput;
    auto output = DefaultUav(gpu, output_desc);
    const auto transfer = gpu.CreateTextureTransfer(output.Get());
    auto a = NewHistory(gpu, kHistoryWords);
    auto b = NewHistory(gpu, kHistoryWords);
    auto masked_b = NewHistory(gpu, kPixels * 4 + kTags);
    auto validity = NewHistory(gpu, kPixels);
    gpu.Submit();

    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = 40, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    ComPtr<ID3D12DescriptorHeap> heap;
    Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap))), "descriptor heap");
    const auto stride = gpu.device->GetDescriptorHandleIncrementSize(heap_desc.Type);
    const auto cpu_start = heap->GetCPUDescriptorHandleForHeapStart();
    const auto gpu_start = heap->GetGPUDescriptorHandleForHeapStart();
    const auto cpu_at = [&](UINT i) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu_start.ptr + i * stride}; };
    const auto gpu_at = [&](UINT i) { return D3D12_GPU_DESCRIPTOR_HANDLE{gpu_start.ptr + i * stride}; };
    const auto srv = [&](UINT i, ID3D12Resource* source) {
      const D3D12_SHADER_RESOURCE_VIEW_DESC d{.Format = source->GetDesc().Format,
          .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
          .Texture2D = {.MipLevels = 1}};
      gpu.device->CreateShaderResourceView(source, &d, cpu_at(i));
    };
    for (const auto& [start, proxy, neural] : std::array{
        std::tuple{0u, seed_p.Get(), seed_n.Get()}, std::tuple{4u, next_p.Get(), next_n.Get()},
        std::tuple{8u, cut_p.Get(), next_n.Get()}}) {
      srv(start, proxy); srv(start + 1, proxy); srv(start + 2, neural); srv(start + 3, proxy);
    }
    for (UINT slot = 0; slot < look::kUavCount; ++slot) {
      D3D12_UNORDERED_ACCESS_VIEW_DESC v{.Format = kOutput, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
      if (slot == 1 || slot == 2 || slot == 8) v.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      if (slot == 3 || slot == 4) v.Format = DXGI_FORMAT_R32G32_FLOAT;
      if (slot == 7) {
        v.Format = DXGI_FORMAT_R32_TYPELESS; v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        v.Buffer = {.NumElements = 1, .Flags = D3D12_BUFFER_UAV_FLAG_RAW};
      }
      gpu.device->CreateUnorderedAccessView(slot == 0 ? output.Get() : nullptr, nullptr, &v, cpu_at(12 + slot));
    }
    srv(21, motion.Get()); srv(22, confidence.Get()); srv(23, reveal.Get()); srv(24, mask.Get()); srv(25, masked.Get());
    srv(30, low_confidence.Get());
    srv(31, mid_confidence.Get());
    constexpr uint32_t kTemporal = 1u << 1, kMotion = 1u << 2, kValid = 1u << 6, kMasked = 1u << 7;
    constexpr uint32_t kConfidence = 1u << 8, kTransportOnly = 1u << 9, kNeutral = 1u << 10;
    constexpr uint32_t kFlags = kNeutral | kTemporal | kMotion;
    struct Dispatch {
      look::Constants c;
      look::AccumulationDispatch a;
    };
    auto stamp = [&](uint32_t flags, UINT write, UINT read, bool jitter = true) {
      auto c = look::MakeConstants(look::Settings{}, {.nr_width = kWidth, .nr_height = kHeight,
          .full_width = kWidth, .full_height = kHeight});
      c.flags |= flags & kConfidence;
      look::AccumulationDispatch a{
          .mode = (flags & kTemporal) != 0 ? look::AccumulationMode::OPTICAL_FLOW : look::AccumulationMode::OFF,
          .read_version = read, .write_version = write, .weight = .7f, .reference_white = 1.f,
          .sampled_mask = (flags & kMasked) != 0, .transport_only = (flags & kTransportOnly) != 0,
          .motion_scale = {1.f, 1.f}, .motion_base = {kBaseX, kBaseY},
          .motion_grid = {kWidth, kHeight},
          .motion_sample_bias = {jitter ? kJitterX : 0.f, jitter ? kJitterY : 0.f},
          .motion_displacement_bias = {kPastBiasX, kPastBiasY}};
      return Dispatch{c, a};
    };
    auto dispatch = [&](ID3D12GraphicsCommandList* list, const Dispatch& c, UINT source,
                        ID3D12Resource* history_in, ID3D12Resource* history_out, UINT conf = 22, UINT msk = 24, bool chain = false) {
      const look::Pipeline pipeline{.root_signature = root.Get(), .compose = chain ? chain_program.Get() : program.Get()};
      const look::Bindings bindings{
          .heap = heap.Get(), .codec_set = gpu_at(source), .look_set = gpu_at(source),
          .uav_table = gpu_at(12), .motion = gpu_at(21),
          .history_in = history_in->GetGPUVirtualAddress(), .history_out = history_out->GetGPUVirtualAddress(),
          .estimated_confidence = gpu_at(conf), .actual_mask = gpu_at(msk),
          .reuse_validity = validity->GetGPUVirtualAddress()};
      look::RecordCompose(list, pipeline, bindings, c.c, nullptr, c.a);
    };
    const auto color = [&] {
      gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(output.Get(), transfer);
      gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      gpu.Submit();
      const auto result = gpu.ReadTexture(transfer);
      uint16_t encoded;
      std::memcpy(&encoded, result.data() + kTarget * 8, sizeof(encoded));
      return XMConvertHalfToFloat(encoded);
    };

    ComPtr<ID3D12CommandAllocator> old_allocator;
    ComPtr<ID3D12GraphicsCommandList> old_list;
    Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&old_allocator)))
          && SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, old_allocator.Get(), nullptr,
              IID_PPV_ARGS(&old_list))), "old real executable command recording");
    dispatch(old_list.Get(), stamp(kFlags, 1, 0), 0, b.Get(), a.Get());
    Check(SUCCEEDED(old_list->Close()), "keep old native command buffer replayable");
    SubmitAgain(gpu, old_list.Get());
    const auto a1 = ReadHistory(gpu, a.Get());
    for (UINT j = 0; j < kTags; ++j) Check(a1[kPixels * 3 + j] == 1, "first owner tag in every tile");

    dispatch(gpu.list.Get(), stamp(kFlags | kValid, 2, 1), 4, a.Get(), b.Get());
    const float stable = color();
    const float q = Encode(Decode(next[kTarget]) + kDeltaB);
    Equal(stable, Encode(Decode(next[kTarget]) + .7f * kDeltaA + .3f * kDeltaB), .0007f,
          "true higher-texture subrect, current jitter and past shift across group boundary");
    Check(std::abs(stable - q) > .005f, "positive control actually changed current Q");

    dispatch(gpu.list.Get(), stamp(kFlags | kValid, 3, 1, false), 4, a.Get(), b.Get());
    Equal(color(), q, .00045f, "wrong jitter rejects actual sampled footprint");
    dispatch(gpu.list.Get(), stamp(kFlags | kValid, 4, 1), 8, a.Get(), b.Get());
    Equal(color(), q, .00045f, "neighbor-only cut rejects complete patch");
    dispatch(gpu.list.Get(), stamp(kFlags | kValid | kConfidence, 5, 1), 4, a.Get(), b.Get(), 23);
    const float p_lin = Decode(next[kTarget]);
    const float trimmed = Encode(p_lin * std::pow((p_lin + kDeltaB) / p_lin, .7f));
    Equal(color(), trimmed, .00055f, "negative reveal rejects history and keeps current confidence protection");
    dispatch(gpu.list.Get(), stamp(kFlags | kValid, 6, 111), 4, a.Get(), b.Get());
    Equal(color(), q, .00045f, "wrong physical generation never supplies old pixels");
    dispatch(gpu.list.Get(), stamp(kNeutral, 0, 0), 4, a.Get(), b.Get());
    Equal(color(), q, .00045f, "no participating motion only returns current Q");
    dispatch(gpu.list.Get(), stamp(kFlags | kTransportOnly | kValid, 7, 1), 4, a.Get(), b.Get());
    Equal(color(), q, .00045f, "invalid edit-reuse pixels keep the current result");
    const auto invalid_reuse = ReadHistory(gpu, b.Get());
    Check((invalid_reuse[kTarget * 3 + 2] & (1u << 31)) == 0u, "invalid transported pixel physically clears history");
    dispatch(gpu.list.Get(), stamp(kFlags | kMasked, 1, 0), 4, a.Get(), masked_b.Get(), 22, 25);
    Equal(color(), q, .00045f, "actual mask R=0 does not rescale current Q");
    const auto mask_words = ReadHistory(gpu, masked_b.Get());
    Check((mask_words[kTarget * 4 + 2] & (1u << 31)) == 0u && mask_words[kTarget * 4 + 3] == 0xffffff00,
          "actual mask is saved while hard bypass clears signed history");

    dispatch(gpu.list.Get(), stamp(kFlags, 8, 0), 4, b.Get(), a.Get());
    Equal(color(), q, .00045f, "new owner writes same physical half");
    const auto newer = ReadHistory(gpu, a.Get());
    Check(newer != a1, "positive control proves new age and different physical pixels");
    for (UINT j = 0; j < kTags; ++j) Check(newer[kPixels * 3 + j] == 8, "new owner tag in every tile");
    SubmitAgain(gpu, old_list.Get());  // no Reset, no fake acknowledgement, same native queue
    const auto replay = ReadHistory(gpu, a.Get());
    Check(replay == newer, "genuinely replayed old commands cannot change any newer physical history word");
    // A negative tap must still change the signed match guide while G_low
    // continues to average only nonnegative light from the very same reads.
    const UINT hdr_width = kWidth * 2, hdr_height = kHeight * 2;
    std::vector<std::array<float, 4>> hdr_scene(hdr_width * hdr_height);
    for (UINT y = 0; y < hdr_height; ++y) {
      for (UINT x = 0; x < hdr_width; ++x) {
        const float light = ((x & 1u) != 0u ? .8f : -.2f);
        hdr_scene[y * hdr_width + x] = {light, light, light, 1.f};
      }
    }
    auto hdr_ref = Upload(gpu, hdr_width, hdr_height, kColor, hdr_scene);
    srv(26, hdr_ref.Get()); srv(27, seed_p.Get()); srv(28, seed_n.Get()); srv(29, seed_p.Get());
    auto hdr = stamp(kFlags, 9, 0);
    hdr.c.flags |= look::kFlagRefLinear | look::kFlagTransport;
    hdr.c.full_size[0] = hdr_width;
    hdr.c.full_size[1] = hdr_height;
    dispatch(gpu.list.Get(), hdr, 26, b.Get(), a.Get());
    gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(output.Get(), transfer);
    gpu.Transition(output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gpu.Submit();
    const auto hdr_color = gpu.ReadTexture(transfer);
    uint16_t packed_guide;
    std::memcpy(&packed_guide, hdr_color.data() + kTarget * 8 + 6, 2);
    Equal(XMConvertHalfToFloat(packed_guide), std::log2(.4f), .001f, "HDR per-tap nonnegative G_low");
    const auto hdr_history = ReadHistory(gpu, a.Get());
    const float compressed = .3f / 1.3f;
    const uint32_t expected = static_cast<uint32_t>(std::lround((.5f + .5f * compressed) * 1023.f));
    const uint32_t packed = hdr_history[kTarget * 3 + 2];
    Check(((packed & 1023u) == expected) && (((packed >> 10u) & 1023u) == expected)
          && (((packed >> 20u) & 1023u) == expected), "HDR signed source-space guide keeps negative taps");
    std::cout << "WARP HDR Compose signed mean .30, nonnegative transport mean .40\n";

    UINT version = 10;
    for (const auto mode : {look::AccumulationMode::OPTICAL_FLOW, look::AccumulationMode::OPTICAL_FLOW_PLUS}) {
      const UINT held_version = version++;
      auto seed_dispatch = stamp(kFlags, held_version, 0);
      seed_dispatch.a.mode = mode;
      dispatch(gpu.list.Get(), seed_dispatch, 0, b.Get(), a.Get());
      const auto held = ReadHistory(gpu, a.Get());
      const auto run_confidence = [&](UINT descriptor, bool read_prior) {
        auto controls = stamp(kFlags | kConfidence | (read_prior ? kValid : 0u),
                              version++, read_prior ? held_version : 0u);
        controls.a.mode = mode;
        dispatch(gpu.list.Get(), controls, 4, a.Get(), b.Get(), descriptor);
        return color();
      };
      const float cold_high = run_confidence(22, false);
      if (mode == look::AccumulationMode::OPTICAL_FLOW) {
        Equal(cold_high, q, .00045f, "fresh ordinary accumulation returns current NR");
      }
      Equal(run_confidence(30, false), cold_high, 0.f, "low ordinary confidence must not dim the current NR edit");
      Equal(run_confidence(31, false), cold_high, 0.f, "partial ordinary confidence must not dim the current NR edit");

      const float warm_high = run_confidence(22, true);
      const float warm_mid = run_confidence(31, true);
      Equal(run_confidence(30, true), cold_high, 0.f, "untrusted ordinary motion ignores old edit but keeps current NR");
      Check(warm_high + .001f < warm_mid && warm_mid + .001f < cold_high,
            "steady historical pixels still respond continuously to ordinary confidence");
      Equal(run_confidence(23, true), trimmed, .00055f, "signed reveal still rejects history and protects current color");
      Check(ReadHistory(gpu, a.Get()) == held, "all confidence cases used identical physical previous history");
      std::cout << "WARP " << (mode == look::AccumulationMode::OPTICAL_FLOW ? "ordinary" : "plus")
                << " estimated confidence: fresh=" << cold_high << ", high history=" << warm_high
                << ", mid history=" << warm_mid << ", low history=current, signed reveal=" << trimmed << '\n';
    }
    for (const auto mode : {look::AccumulationMode::OPTICAL_FLOW, look::AccumulationMode::OPTICAL_FLOW_PLUS}) {
      const auto controls = [&](uint32_t flags, UINT previous) {
        auto result = stamp(flags, version++, previous);
        result.a.mode = mode;
        result.c.strength = result.c.brighten = 0.f;
        result.c.mid_radius = 0;
        return result;
      };
      const auto initial = controls(kFlags, 0);
      dispatch(gpu.list.Get(), initial, 0, b.Get(), a.Get(), 22, 24, true);
      const auto held = ReadHistory(gpu, a.Get());
      const auto run = [&](UINT c, bool warm) {
        const auto d = controls(kFlags | kConfidence, warm ? initial.a.write_version : 0u);
        dispatch(gpu.list.Get(), d, 4, a.Get(), b.Get(), c, 24, true);
        return color();
      };
      const float cold = run(22, false);
      Equal(run(30, false), cold, 0.f, "chain confidence must not revise Raw without prior history");
      Equal(run(31, false), cold, 0.f, "chain intermediate confidence must not revise Raw without prior history");
      Equal(run(23, true), cold, 0.f, "chain signed reveal must reject prior history without trimming Raw again");
      const float high = run(22, true);
      const float mid = run(31, true);
      Equal(run(30, true), cold, 0.f, "chain low confidence must leave the current result");
      Check(high + .001f < mid && mid + .001f < cold, "chain confidence must affect only matched history");
      Check(ReadHistory(gpu, a.Get()) == held, "chain controls used identical previous physical history");
      std::cout << "WARP chain " << (mode == look::AccumulationMode::OPTICAL_FLOW ? "ordinary" : "plus")
                << " fresh=" << cold << ", warm high=" << high << ", warm mid=" << mid << '\n';
    }

    // The same transported edit crosses 1.0: valid on a physical FP16 target,
    // but on a physical UNORM target Raw and its alpha must survive unclamped.
    constexpr auto unorm_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    constexpr uint32_t raw_word = 0x669e9e9eu;
    const auto flat_half = [&](float rgb, float alpha) {
      std::vector<uint16_t> words(kPixels * 4, XMConvertFloatToHalf(rgb));
      for (size_t i = 3; i < words.size(); i += 4) words[i] = XMConvertFloatToHalf(alpha);
      return Upload(gpu, kWidth, kHeight, kOutput, words);
    };
    auto old_base = flat_half(.8f, .4f);
    auto old_raw = flat_half(.995f, .4f);
    auto cur_base = flat_half(.85f, .4f);
    auto raw_unorm = Upload(gpu, kWidth, kHeight, unorm_format, std::vector<uint32_t>(kPixels, raw_word));
    WriteWords(gpu, validity.Get(), std::vector<uint32_t>(kPixels, 1u));
    gpu.Submit();
    const auto range_controls = [&](uint32_t flags, UINT prior, look::ChainOutputRange range) {
      auto d = stamp(flags, version++, prior);
      d.c.strength = d.c.brighten = 0.f;
      d.c.mid_radius = 1;
      d.c.flags |= look::kFlagRefLinear;
      d.c.halo_bright = static_cast<float>(range);
      return d;
    };
    // Transport a known prior edit onto an unchanged current frame. Both arms
    // read the same history, so only the chain exit can change the result.
    for (const float base : {0.f, 1.f / 4096.f, .25f, .375f, 1.f, 2.f}) {
      const float edit = (base >= .375f ? -.125f : .125f);
      auto clean = flat_half(base, .5f);
      auto edited = flat_half(base + edit, .5f);
      srv(32, clean.Get()); srv(33, clean.Get()); srv(34, edited.Get()); srv(35, clean.Get());
      for (UINT slot = 36; slot < 40; ++slot) srv(slot, clean.Get());
      const auto prior = range_controls(kFlags, 0, look::ChainOutputRange::FLOAT16);
      dispatch(gpu.list.Get(), prior, 32, b.Get(), a.Get(), 22, 24, true);
      for (const float strength : {0.f, 1.f}) {
        auto current = range_controls(kFlags | kTransportOnly, prior.a.write_version, look::ChainOutputRange::FLOAT16);
        look::SetChainHdrBrightness(current.c, strength, 1.f, 1.f);
        dispatch(gpu.list.Get(), current, 36, a.Get(), b.Get(), 22, 24, true);
        const float observed = color();
        if (strength == 0.f) {
          Equal(observed, base + edit, .0005f, "unprotected HDR chain transports the prior edit");
        } else if (base == .25f || base == .375f) {
          Check((observed - base) * edit > 0.f && observed >= base * .75f && observed <= base * (4.f / 3.f),
                "protected HDR midtone retains a bounded edit in the original direction");
        } else {
          Equal(observed, base, 0.f, "HDR chain preserves black, near-black and highlights despite history");
        }
      }
    }
    srv(32, old_base.Get()); srv(33, old_base.Get()); srv(34, old_raw.Get()); srv(35, old_base.Get());
    srv(36, cur_base.Get()); srv(37, cur_base.Get()); srv(38, raw_unorm.Get()); srv(39, cur_base.Get());
    const auto range_seed = range_controls(kFlags, 0, look::ChainOutputRange::FLOAT16);
    dispatch(gpu.list.Get(), range_seed, 32, b.Get(), a.Get(), 22, 24, true);
    const uint32_t range_options = kFlags | kTransportOnly;
    const auto float_arm = range_controls(range_options, range_seed.a.write_version, look::ChainOutputRange::FLOAT16);
    dispatch(gpu.list.Get(), float_arm, 36, a.Get(), b.Get(), 22, 24, true);
    const float float_value = color();
    Check(float_value > 1.02f && float_value < 1.08f, "actual FP16 target accepts reconstructed >1 value");
    auto unorm_desc = output_desc;
    unorm_desc.Format = unorm_format;
    auto unorm_target = DefaultUav(gpu, unorm_desc);
    const auto unorm_readback = gpu.CreateTextureTransfer(unorm_target.Get());
    const D3D12_UNORDERED_ACCESS_VIEW_DESC unorm_view{.Format = unorm_format,
        .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
    gpu.device->CreateUnorderedAccessView(unorm_target.Get(), nullptr, &unorm_view, cpu_at(12));
    const auto unorm_arm = range_controls(range_options, range_seed.a.write_version, look::ChainOutputRange::UNORM);
    dispatch(gpu.list.Get(), unorm_arm, 36, a.Get(), b.Get(), 22, 24, true);
    gpu.Transition(unorm_target.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(unorm_target.Get(), unorm_readback);
    gpu.Submit();
    const auto range_color = gpu.ReadTexture(unorm_readback);
    uint32_t unorm_word = 0;
    std::memcpy(&unorm_word, range_color.data() + kTarget * 4, sizeof(unorm_word));
    Check(unorm_word == raw_word, "actual UNORM target keeps exact RGBA Raw instead of clipping an invalid edit");
    const auto range_history = ReadHistory(gpu, b.Get());
    Check((range_history[kTarget * 3 + 2] & (1u << 31u)) == 0u, "range rejection clears edit-valid history");
    std::cout << "WARP chain physical format: FP16=" << float_value << ", UNORM exact RGBA Raw\n";
    TestStatusReceipts();
    TestGroupSelection(gpu, argv[2]);
    CheckDebug(validation.Get());
    std::cout << "WARP Compose positive+negative subrect/jitter/patch/reveal/generation, invalid reuse, bound mask and native A-C-A\n"
              << "stable target " << stable << ", current " << q << ", protected " << trimmed
              << ", compared physical words " << replay.size() << ", completed queue serial " << gpu.serial << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
