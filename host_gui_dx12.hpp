/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <intrin.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <utility>

#include <deps/imgui/imgui.h>
#include <embed/fg_host_gui_pixel.h>
#include <embed/fg_host_gui_vertex.h>
#include <include/reshade.hpp>

#include "detour_guard.hpp"
#include "../../utils/directx.hpp"
#include "temporal_dxgi.hpp"

namespace renodx::addons::dlss5::host_gui_dx12 {
struct Draw {
  IDXGISwapChain4* frontend = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Resource* complete_base = nullptr;
  uint32_t buffer_index = 0;
};

struct Frame {
  Draw draw;
  ID3D12Resource* clean_fx = nullptr;
  ID3D12Resource* layer = nullptr;
  ID3D12Resource* working_layer = nullptr;
  ID3D12Fence* producer_fence = nullptr;
  ID3D12Fence* reader_fence = nullptr;
  uint64_t value = 0;
};

struct Callbacks {
  // The frontend records an actual GUI draw against its current application
  // attempt, even if it declines capture. A nonzero ticket admits capture
  // and identifies this exact observation to the frontend.
  uint64_t (*observe)(const Draw&, void*) noexcept = nullptr;
  // On acceptance, retain the textures/fences and complete reader_fence at
  // value after the last GPU read, or on the CPU if this frame was discarded
  // without any read. The two textures are in COMMON, B is in PRESENT.
  // Only retain the capture on this native Execute call stack. Prepare and
  // submit its consumer reads from the frontend's turn.
  bool (*publish)(uint64_t ticket, const Frame&, void*) noexcept = nullptr;
  void (*no_draw)(IDXGISwapChain4*, void*) noexcept = nullptr;
  void* context = nullptr;
  // Pins the companion selected for this draw while context is borrowed.
  std::shared_ptr<void> lifetime;
};

namespace internal {
using Microsoft::WRL::ComPtr;
using renodx::utils::directx::NativeFromReShadeProxy;
using renodx::utils::directx::SameNativeObject;

inline constexpr GUID PRECISION_GUI_PSO{0xbd07c263, 0x9c25, 0x4d73, {0xb9, 0x3a, 0x62, 0x9a, 0xaf, 0xc0, 0x7e, 0x47}};
inline constexpr DXGI_FORMAT HDR_LAYER_FORMAT = DXGI_FORMAT_R16G16B16A16_FLOAT;

inline bool SupportsFormat(DXGI_FORMAT format) noexcept {
  return format == DXGI_FORMAT_R10G10B10A2_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM
         || format == DXGI_FORMAT_B8G8R8A8_UNORM;
}

inline bool IsStockGui(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& description) noexcept {
  const auto& blend = description.BlendState.RenderTarget[0];
  const auto& input = description.InputLayout;
  if (description.NumRenderTargets != 1 || !SupportsFormat(description.RTVFormats[0])
      || description.SampleDesc.Count != 1 || description.SampleDesc.Quality != 0
      || description.pRootSignature == nullptr || description.VS.BytecodeLength == 0 || description.PS.BytecodeLength == 0
      || description.GS.BytecodeLength != 0 || description.HS.BytecodeLength != 0 || description.DS.BytecodeLength != 0
      || description.PrimitiveTopologyType != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
      || description.DSVFormat != DXGI_FORMAT_UNKNOWN || description.DepthStencilState.DepthEnable
      || description.DepthStencilState.StencilEnable || !blend.BlendEnable || blend.LogicOpEnable
      || blend.SrcBlend != D3D12_BLEND_SRC_ALPHA || blend.DestBlend != D3D12_BLEND_INV_SRC_ALPHA
      || blend.SrcBlendAlpha != D3D12_BLEND_ONE || blend.DestBlendAlpha != D3D12_BLEND_INV_SRC_ALPHA
      || blend.BlendOp != D3D12_BLEND_OP_ADD || blend.BlendOpAlpha != D3D12_BLEND_OP_ADD
      || blend.RenderTargetWriteMask != D3D12_COLOR_WRITE_ENABLE_ALL
      || input.NumElements != 3 || input.pInputElementDescs == nullptr) return false;
  constexpr std::array semantics{std::string_view("POSITION"), std::string_view("TEXCOORD"), std::string_view("COLOR")};
  constexpr std::array formats{DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM};
  constexpr std::array<uint32_t, 3> offsets{offsetof(ImDrawVert, pos), offsetof(ImDrawVert, uv), offsetof(ImDrawVert, col)};
  for (size_t index = 0; index < semantics.size(); ++index) {
    const auto& element = input.pInputElementDescs[index];
    if (element.SemanticName == nullptr || element.SemanticName != semantics[index]
        || element.SemanticIndex != 0 || element.InputSlot != 0 || element.AlignedByteOffset != offsets[index]
        || element.InputSlotClass != D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA || element.Format != formats[index]) {
      return false;
    }
  }
  return true;
}

using CreateGraphicsPipeline = HRESULT(STDMETHODCALLTYPE*)(
    ID3D12Device*, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);
static std::shared_mutex pipeline_hook_mutex;
static void* create_graphics_pipeline = nullptr;
static void* create_graphics_pipeline_target = nullptr;
static HMODULE pipeline_host = nullptr;
static detour_guard::Record pipeline_hook_record;

// The ReShade 6.8.0.2155 imgui_ps_4_0 asset has one final color write.
// Preserve its program and duplicate that write to SV_Target1. This keeps
// per-fragment UNORM blending on B and accumulates full coverage separately.
// The replacement checksum is for this exact transformation of this asset.
inline bool AddStockGuiCoverage(D3D12_SHADER_BYTECODE shader, std::array<uint32_t, 611>* result) noexcept {
  std::array<uint32_t, 595> source;
  if (shader.pShaderBytecode == nullptr || shader.BytecodeLength != sizeof(source)) return false;
  const auto bytes = std::span(static_cast<const uint8_t*>(shader.pShaderBytecode), shader.BytecodeLength);
  uint64_t digest = 14695981039346656037ull;
  for (const auto byte : bytes) {
    digest = (digest ^ byte) * 1099511628211ull;
  }
  if (digest != 0x7ee45ae7cd7c7dd6ull) return false;
  std::memcpy(source.data(), bytes.data(), bytes.size());

  constexpr size_t output_semantic = 129, signature_names = 135;
  constexpr size_t output_declaration = 159, after_declaration = 162;
  constexpr size_t color_write = 556, return_instruction = 563;
  constexpr size_t signature_delta = 6, declaration_delta = 3, program_delta = 10;
  const auto input = std::span(source);
  auto next = result->begin();
  const auto append = [&](std::span<const uint32_t> values) { next = std::ranges::copy(values, next).out; };
  append(input.first(signature_names));
  append(input.subspan(output_semantic, signature_delta));
  append(input.subspan(signature_names, after_declaration - signature_names));
  append(input.subspan(output_declaration, declaration_delta));
  append(input.subspan(after_declaration, return_instruction - after_declaration));
  append(input.subspan(color_write, return_instruction - color_write));
  append(input.subspan(return_instruction));

  auto& shader_words = *result;
  constexpr std::array checksum{0x2098b77fu, 0x2a57b6dbu, 0x8b66a069u, 0x353c0601u};
  std::ranges::copy(checksum, shader_words.begin() + 1);
  shader_words[6] = sizeof(shader_words);
  shader_words[11] += signature_delta * sizeof(uint32_t);  // SHDR chunk offset.
  shader_words[12] += (signature_delta + program_delta) * sizeof(uint32_t);  // STAT chunk offset.
  shader_words[126] += signature_delta * sizeof(uint32_t);  // OSGN size.
  shader_words[127] = 2;
  shader_words[output_semantic] += signature_delta * sizeof(uint32_t);
  shader_words[signature_names] = shader_words[output_semantic];
  shader_words[signature_names + 1] = 1;  // Semantic index.
  shader_words[signature_names + 4] = 1;  // Output register.
  shader_words[139 + signature_delta] += program_delta * sizeof(uint32_t);  // SHDR size.
  shader_words[141 + signature_delta] += program_delta;  // Declared token count.
  shader_words[after_declaration + signature_delta + 2] = 1;
  shader_words[return_instruction + signature_delta + declaration_delta + 2] = 1;
  return true;
}

static HRESULT STDMETHODCALLTYPE OnCreateGraphicsPipeline(
    ID3D12Device* device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* description, REFIID iid, void** output) noexcept {
  const auto caller_address = _ReturnAddress();
  const auto create = reinterpret_cast<CreateGraphicsPipeline>(create_graphics_pipeline);
  const auto result = create(device, description, iid, output);
  if (FAILED(result) || output == nullptr || *output == nullptr || description == nullptr
      || iid != __uuidof(ID3D12PipelineState) || !IsStockGui(*description)) return result;
  HMODULE caller = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(caller_address), &caller)
      || caller != pipeline_host) return result;
  auto precision = *description;
  std::array<uint32_t, 611> sdr_shader;
  if (precision.RTVFormats[0] == DXGI_FORMAT_R10G10B10A2_UNORM) {
    precision.RTVFormats[0] = HDR_LAYER_FORMAT;
  } else {
    if (!AddStockGuiCoverage(precision.PS, &sdr_shader)) return result;
    precision.PS = {sdr_shader.data(), sizeof(sdr_shader)};
    precision.NumRenderTargets = 2;
    precision.RTVFormats[1] = HDR_LAYER_FORMAT;
    precision.BlendState.IndependentBlendEnable = TRUE;
    precision.BlendState.RenderTarget[1] = precision.BlendState.RenderTarget[0];
  }
  // A cached blob is tied to the original descriptor, including RTV format.
  precision.CachedPSO = {};
  ComPtr<ID3D12PipelineState> clone;
  if (SUCCEEDED(create(device, &precision, IID_PPV_ARGS(&clone)))) {
    static_cast<ID3D12PipelineState*>(*output)->SetPrivateDataInterface(PRECISION_GUI_PSO, clone.Get());
  }
  return result;
}

inline DXGI_FORMAT GuiFormat(const D3D12_RESOURCE_DESC& image) noexcept {
  if (image.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || image.DepthOrArraySize != 1
      || image.MipLevels != 1 || image.SampleDesc.Count != 1 || image.SampleDesc.Quality != 0
      || (image.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) return DXGI_FORMAT_UNKNOWN;
  switch (image.Format) {
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM: return image.Format;
    default:                       return DXGI_FORMAT_UNKNOWN;
  }
}

inline void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* image,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
  const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                      .Transition = {image, 0, before, after}};
  commands->ResourceBarrier(1, &barrier);
}

inline void BindTargets(ID3D12GraphicsCommandList* commands, ID3D12GraphicsCommandList4* render_pass,
                        std::span<const D3D12_CPU_DESCRIPTOR_HANDLE> targets) noexcept {
  if (render_pass == nullptr) {
    commands->OMSetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), FALSE, nullptr);
    return;
  }
  std::array<D3D12_RENDER_PASS_RENDER_TARGET_DESC, 2> pass{};
  for (size_t index = 0; index < targets.size(); ++index) {
    pass[index] = {.cpuDescriptor = targets[index],
                   .BeginningAccess = {.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE},
                   .EndingAccess = {.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE}};
  }
  render_pass->BeginRenderPass(static_cast<UINT>(targets.size()), pass.data(), nullptr, D3D12_RENDER_PASS_FLAG_NONE);
}

inline void BeginPass(ID3D12GraphicsCommandList4* commands, D3D12_CPU_DESCRIPTOR_HANDLE target) noexcept {
  BindTargets(commands, commands, std::span(&target, 1));
}

struct Slot {
  ComPtr<ID3D12Resource> clean_fx, layer, working_layer;
  ComPtr<ID3D12DescriptorHeap> targets, views;
  ComPtr<ID3D12PipelineState> gui_precision_pipeline;
  ComPtr<ID3D12Fence> producer, reader;
  uint64_t value = 0;
  uint64_t readers_through = 0;
  bool unmarked_submission = false;

  bool Reusable() const noexcept {
    return !unmarked_submission && (value == 0 || producer->GetCompletedValue() >= value)
           && (readers_through == 0 || reader->GetCompletedValue() >= readers_through);
  }

  bool SignalProducer(ID3D12CommandQueue* queue) noexcept {
    unmarked_submission = FAILED(queue->Signal(producer.Get(), value + 1));
    if (unmarked_submission) return false;
    ++value;
    return true;
  }
};

struct Storage {
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pipeline, export_pipeline;
  std::array<Slot, 3> slots;
  D3D12_RESOURCE_DESC description{};

  bool Drain() noexcept {
    for (auto& slot : slots) {
      if (slot.unmarked_submission && !slot.SignalProducer(queue.Get())) {
        return FAILED(device->GetDeviceRemovedReason());
      }
      if (slot.value != 0 && slot.producer->GetCompletedValue() < slot.value
          && FAILED(slot.producer->SetEventOnCompletion(slot.value, nullptr))) {
        return FAILED(device->GetDeviceRemovedReason());
      }
    }
    return true;
  }

  bool Initialize(ID3D12CommandQueue* native_queue, ID3D12Device* native_device,
                  const D3D12_RESOURCE_DESC& image) noexcept {
    ComPtr<ID3DBlob> signature;
    const D3D12_DESCRIPTOR_RANGE range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1};
    const D3D12_ROOT_PARAMETER parameter{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                        .DescriptorTable = {1, &range},
                                        .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL};
    const D3D12_ROOT_SIGNATURE_DESC layout{.NumParameters = 1, .pParameters = &parameter};
    if (FAILED(D3D12SerializeRootSignature(&layout, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr))
        || FAILED(native_device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                                     IID_PPV_ARGS(&root)))) return false;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
    state.pRootSignature = root.Get();
    state.VS = {__fg_host_gui_vertex.data(), __fg_host_gui_vertex.size()};
    state.PS = {__fg_host_gui_pixel.data(), __fg_host_gui_pixel.size()};
    state.BlendState.RenderTarget[0] = {
        .BlendEnable = TRUE,
        .SrcBlend = D3D12_BLEND_ONE,
        .DestBlend = D3D12_BLEND_INV_SRC_ALPHA,
        .BlendOp = D3D12_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D12_BLEND_ONE,
        .DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA,
        .BlendOpAlpha = D3D12_BLEND_OP_ADD,
        .LogicOp = D3D12_LOGIC_OP_NOOP,
        .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL};
    state.SampleMask = UINT_MAX;
    state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    state.RasterizerState.DepthClipEnable = TRUE;
    state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    state.NumRenderTargets = 1;
    state.RTVFormats[0] = image.Format;
    state.SampleDesc.Count = 1;
    if (image.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
      if (FAILED(native_device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&pipeline)))) return false;
    }
    // Export the UI in the physical swapchain format. The application draw
    // and its clean FX snapshot keep the original format.
    state.RTVFormats[0] = temporal_dxgi::PresentationFormat(image.Format);
    state.BlendState.RenderTarget[0].BlendEnable = FALSE;
    if (FAILED(native_device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&export_pipeline)))) return false;
    queue = native_queue;
    device = native_device;
    description = image;
    return true;
  }

  Slot* Acquire() noexcept {
    for (auto& slot : slots) {
      if (slot.unmarked_submission) {
        slot.SignalProducer(queue.Get());
      }
    }
    const auto entry = std::ranges::find_if(slots, [](const Slot& slot) { return slot.Reusable(); });
    if (entry == slots.end()) return nullptr;
    if (entry->layer != nullptr) return &*entry;
    Slot slot;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    auto texture = description;
    texture.Alignment = 0;
    texture.Flags = D3D12_RESOURCE_FLAG_NONE;
    const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 3};
    const D3D12_DESCRIPTOR_HEAP_DESC srv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                         .NumDescriptors = 1, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
                                               D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.clean_fx)))) return nullptr;
    texture.Format = temporal_dxgi::PresentationFormat(description.Format);
    texture.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
                                               D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.layer)))
        || FAILED(device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&slot.targets)))
        || FAILED(device->CreateDescriptorHeap(&srv, IID_PPV_ARGS(&slot.views)))
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&slot.producer)))
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&slot.reader)))) return nullptr;
    texture.Format = HDR_LAYER_FORMAT;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
                                               D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.working_layer)))) {
      return nullptr;
    }
    auto export_target = slot.targets->GetCPUDescriptorHandleForHeapStart();
    export_target.ptr += 2u * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    device->CreateRenderTargetView(slot.layer.Get(), nullptr, export_target);
    device->CreateRenderTargetView(slot.working_layer.Get(), nullptr, slot.targets->GetCPUDescriptorHandleForHeapStart());
    device->CreateShaderResourceView(slot.working_layer.Get(), nullptr, slot.views->GetCPUDescriptorHandleForHeapStart());
    *entry = std::move(slot);
    return &*entry;
  }

  void Compose(ID3D12GraphicsCommandList* commands, const Slot& slot) const noexcept {
    auto* working = slot.working_layer.Get();
    Transition(commands, working, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ID3D12DescriptorHeap* views = slot.views.Get();
    commands->SetDescriptorHeaps(1, &views);
    commands->SetGraphicsRootSignature(root.Get());
    commands->SetGraphicsRootDescriptorTable(0, views->GetGPUDescriptorHandleForHeapStart());
    const D3D12_VIEWPORT viewport{0.f, 0.f, static_cast<float>(description.Width), static_cast<float>(description.Height), 0.f, 1.f};
    const D3D12_RECT scissors{0, 0, static_cast<LONG>(description.Width), static_cast<LONG>(description.Height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissors);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    auto target = slot.targets->GetCPUDescriptorHandleForHeapStart();
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    target.ptr += stride;
    if (pipeline != nullptr) {
      commands->SetPipelineState(pipeline.Get());
      commands->OMSetRenderTargets(1, &target, FALSE, nullptr);
      commands->DrawInstanced(3, 1, 0, 0);
    }
    if (export_pipeline != nullptr && working != slot.layer.Get()) {
      // Only the SDK layer takes the A2 quantization. B has already used
      // the same HDR code values with the full working-layer coverage.
      Transition(commands, slot.layer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
      target.ptr += stride;
      commands->SetPipelineState(export_pipeline.Get());
      commands->OMSetRenderTargets(1, &target, FALSE, nullptr);
      commands->DrawInstanced(3, 1, 0, 0);
      Transition(commands, slot.layer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
      target.ptr -= stride;
      commands->OMSetRenderTargets(1, &target, FALSE, nullptr);
    }
    Transition(commands, working, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  }
};

struct Attempt {
  reshade::api::effect_runtime* runtime = nullptr;
  ImDrawList* background = nullptr;
  ImDrawList* foreground = nullptr;
  Draw draw;
  Callbacks callbacks;
  ComPtr<ID3D12Resource> base;
  reshade::api::command_list* host_commands = nullptr;
  ComPtr<ID3D12GraphicsCommandList> commands;
  ComPtr<ID3D12GraphicsCommandList4> pass_commands;
  ID3D12GraphicsCommandList* pipeline_list = nullptr;
  ComPtr<ID3D12PipelineState> bound_pipeline;
  std::shared_ptr<Storage> storage;
  Slot* slot = nullptr;
  uint64_t ticket = 0;
  bool admission = false;
  bool recording_complete = false;
  bool begin_armed = false;
  bool draw_started = false;

  ComPtr<ID3D12PipelineState> PrecisionPipeline(ID3D12GraphicsCommandList* list) const noexcept {
    ComPtr<ID3D12PipelineState> precision;
    UINT bytes = sizeof(ID3D12PipelineState*);
    if ((pipeline_list != list && !SameNativeObject(pipeline_list, list)) || bound_pipeline == nullptr
        || FAILED(bound_pipeline->GetPrivateData(PRECISION_GUI_PSO, &bytes, precision.GetAddressOf()))
        || bytes != sizeof(ID3D12PipelineState*)) return {};
    return precision;
  }
};

static std::shared_mutex storage_mutex;
static std::map<reshade::api::effect_runtime*, std::shared_ptr<Storage>> storage_by_runtime;
// Stock on_present, ImGui callbacks and native immediate-list submission run
// synchronously on the same thread. The registry keeps GPU storage across turns.
static thread_local Attempt attempt;

static void End(const ImDrawList* list, const ImDrawCmd* command) noexcept {
  if (attempt.slot == nullptr || attempt.recording_complete || list != attempt.foreground
      || command->UserCallbackData != attempt.runtime) return;
  if (attempt.pass_commands != nullptr) {
    attempt.pass_commands->EndRenderPass();
  }
  attempt.storage->Compose(attempt.commands.Get(), *attempt.slot);
  // ReShade caches the heaps/root that were bound by its GUI. A zero-table
  // bind restores those heaps and clears its cached graphics root alongside
  // the native one, so any later stock command binds normally.
  attempt.host_commands->bind_descriptor_tables(reshade::api::shader_stage::all_graphics, {}, 0, 0, nullptr);
  if (attempt.pass_commands != nullptr) {
    auto target = attempt.slot->targets->GetCPUDescriptorHandleForHeapStart();
    target.ptr += attempt.storage->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    // The stock renderer still owns the matching EndRenderPass and
    // RENDER_TARGET -> PRESENT barrier after its callback loop.
    BeginPass(attempt.pass_commands.Get(), target);
  }
  attempt.recording_complete = true;
  // The host still owns this buffer during this Present. Do not add a
  // back-buffer reference that can survive into a subsequent ResizeBuffers.
  attempt.base.Reset();
}

static void Begin(const ImDrawList* list, const ImDrawCmd* command) noexcept try {
  if (attempt.runtime == nullptr || attempt.slot != nullptr || list != attempt.background
      || command->UserCallbackData != attempt.runtime) return;
  attempt.draw_started = true;
  auto* runtime = attempt.runtime;
  auto* api_queue = runtime->get_command_queue();
  if (api_queue == nullptr) return;
  auto* queue = reinterpret_cast<ID3D12CommandQueue*>(api_queue->get_native());
  NativeFromReShadeProxy(&queue);
  const auto buffer_index = attempt.draw.frontend->GetCurrentBackBufferIndex();
  const auto buffer_result = attempt.draw.frontend->GetBuffer(buffer_index, IID_PPV_ARGS(&attempt.base));
  attempt.draw.queue = queue;
  attempt.draw.buffer_index = buffer_index;
  attempt.draw.complete_base = attempt.base.Get();
  attempt.ticket = attempt.callbacks.observe(attempt.draw, attempt.callbacks.context);
  if (attempt.ticket == 0) return;
  if (!attempt.admission) return;
  if (FAILED(buffer_result) || queue == nullptr || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
    return;

  // ReShade resolves to an intermediate for MSAA and X8 formats. The accepted
  // formats all use the actual DXGI buffer and a non-sRGB GUI RTV in 6.8.
  auto* api_commands = api_queue->get_immediate_command_list();
  const auto runtime_buffer = reinterpret_cast<ID3D12Resource*>(runtime->get_current_back_buffer().handle);
  if (api_commands == nullptr || (runtime_buffer != attempt.base.Get()
                                  && !SameNativeObject(runtime_buffer, attempt.base.Get())))
    return;
  auto* commands = reinterpret_cast<ID3D12GraphicsCommandList*>(api_commands->get_native());
  NativeFromReShadeProxy(&commands);
  if (commands == nullptr || commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
  const auto description = attempt.base->GetDesc();
  if (GuiFormat(description) == DXGI_FORMAT_UNKNOWN) return;
  auto precision_pipeline = attempt.PrecisionPipeline(commands);
  if (precision_pipeline == nullptr) {
    if (attempt.bound_pipeline == nullptr) return;
    return;
  }
  ComPtr<ID3D12Device> device, list_device, image_device;
  if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))
      || FAILED(commands->GetDevice(IID_PPV_ARGS(&list_device)))
      || FAILED(attempt.base->GetDevice(IID_PPV_ARGS(&image_device)))
      || (device != list_device && !SameNativeObject(device.Get(), list_device.Get()))
      || (device != image_device && !SameNativeObject(device.Get(), image_device.Get()))
      || FAILED(device->GetDeviceRemovedReason())) return;

  // ImGui::Render has now added the software cursor. Moving the empty tail
  // marker within the as-yet unvisited foreground list keeps it after every
  // real draw, including cursor draws added after reshade_overlay.
  auto& tail = attempt.foreground->CmdBuffer;
  const auto close = std::ranges::find_if(tail, [runtime](const ImDrawCmd& entry) {
    return entry.UserCallback == &End && entry.UserCallbackData == runtime;
  });
  if (close == tail.end()) return;
  std::rotate(close, close + 1, tail.end());

  auto storage = attempt.storage;
  if (storage == nullptr || storage->queue.Get() != queue || storage->description.Width != description.Width
      || storage->description.Height != description.Height || storage->description.Format != description.Format) {
    if (storage != nullptr && !storage->Drain()) return;
    storage = std::make_shared<Storage>();
    if (!storage->Initialize(queue, device.Get(), description)) return;
    {
      std::unique_lock lock(storage_mutex);
      storage_by_runtime.insert_or_assign(runtime, storage);
    }
    attempt.storage = storage;
  }
  auto* slot = storage->Acquire();
  if (slot == nullptr) return;
  slot->gui_precision_pipeline = std::move(precision_pipeline);

  // This is the native branch selected by stock ReShade 6.8. VKD3D exposes
  // command-list 4 but ReShade uses OMSetRenderTargets there.
  constexpr GUID vkd3d_command_list_ext{0x77a86b09, 0x2bea, 0x4801, {0xb8, 0x9a, 0x37, 0x64, 0x8e, 0x10, 0x4a, 0xf1}};
  ComPtr<IUnknown> vkd3d;
  if (SUCCEEDED(commands->QueryInterface(IID_PPV_ARGS(&attempt.pass_commands)))
      && commands->QueryInterface(vkd3d_command_list_ext, reinterpret_cast<void**>(vkd3d.GetAddressOf())) == S_OK) {
    attempt.pass_commands.Reset();
  }

  attempt.host_commands = api_commands;
  attempt.commands = commands;
  attempt.slot = slot;
  if (attempt.pass_commands != nullptr) {
    attempt.pass_commands->EndRenderPass();
  } else {
    commands->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
  }
  Transition(commands, attempt.base.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
  Transition(commands, slot->clean_fx.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  commands->CopyResource(slot->clean_fx.Get(), attempt.base.Get());
  Transition(commands, slot->clean_fx.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  Transition(commands, attempt.base.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
  Transition(commands, slot->working_layer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
  const auto target = slot->targets->GetCPUDescriptorHandleForHeapStart();
  constexpr float transparent[4]{};
  commands->ClearRenderTargetView(target, transparent, 0, nullptr);
  auto base_target = target;
  base_target.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  device->CreateRenderTargetView(attempt.base.Get(), nullptr, base_target);
  const std::array targets{base_target, target};
  const auto views = std::span(targets);
  BindTargets(commands, attempt.pass_commands.Get(),
              description.Format == DXGI_FORMAT_R10G10B10A2_UNORM ? views.subspan(1) : views.subspan(0));
  // The clone uses the state of the stock PSO actually bound for this draw.
  commands->SetPipelineState(slot->gui_precision_pipeline.Get());
} catch (const std::bad_alloc&) {
  // All allocations finish before changing the stock targets.
}
}  // namespace internal

// Call on the native D3D12 device before ReShade creates its GUI PSO.
inline bool InstallPipelineCapture(ID3D12Device* device, HMODULE reshade_host) noexcept {
  using namespace internal;
  if (device == nullptr || reshade_host == nullptr) return false;
  std::unique_lock lock(pipeline_hook_mutex);
  constexpr size_t create_graphics_pipeline_slot = 10;  // ID3D12Device::CreateGraphicsPipelineState
  auto* target = (*reinterpret_cast<void***>(device))[create_graphics_pipeline_slot];
  if (create_graphics_pipeline != nullptr) {
    return target == create_graphics_pipeline_target && reshade_host == pipeline_host;
  }
  create_graphics_pipeline = target;
  pipeline_host = reshade_host;
  const std::array hooks{
      detour_guard::Hook{"ReShade GUI pipeline creation", &create_graphics_pipeline,
                         reinterpret_cast<void*>(&OnCreateGraphicsPipeline), &pipeline_hook_record}};
  try {
    size_t failed = 0;
    if (detour_guard::AttachAll(hooks, &failed) == hooks.size()) {
      create_graphics_pipeline_target = target;
      return true;
    }
  } catch (const std::bad_alloc&) {
    // AttachAll allocates its candidate list before opening a transaction.
  }
  create_graphics_pipeline = nullptr;
  pipeline_host = nullptr;
  return false;
}

// Call once after graphics callbacks and device creation have quiesced.
inline bool UninstallPipelineCapture() noexcept {
  using namespace internal;
  std::unique_lock lock(pipeline_hook_mutex);
  const auto live_trampoline = create_graphics_pipeline;
  const auto report = detour_guard::Detach({"ReShade GUI pipeline creation", &create_graphics_pipeline,
                                           reinterpret_cast<void*>(&OnCreateGraphicsPipeline), &pipeline_hook_record});
  if (report == detour_guard::Removal::kStranded) {
    // Keep forwarding if a foreign hook still reaches us. The caller must
    // retain this module in that case.
    create_graphics_pipeline = live_trampoline;
    pipeline_host = nullptr;
    return false;
  }
  create_graphics_pipeline_target = nullptr;
  pipeline_host = nullptr;
  return true;
}

// Forward the actual native bind through the existing SetPipelineState hook.
inline void ObservePipelineBound(ID3D12GraphicsCommandList* commands, ID3D12PipelineState* pipeline) noexcept {
  using namespace internal;
  auto& attempt = internal::attempt;
  if (commands != nullptr && attempt.pipeline_list != nullptr && attempt.slot == nullptr
      && (commands == attempt.pipeline_list || SameNativeObject(commands, attempt.pipeline_list))) {
    attempt.bound_pipeline = pipeline;
  }
}

// Called from reshade_overlay in the active host ImGui context. Enable
// redirection only when the exact native queue's post-Execute hook is live.
inline void Overlay(reshade::api::effect_runtime* runtime, const Callbacks& callbacks,
                    bool submission_observed) noexcept {
  using namespace internal;
  if (runtime == nullptr || runtime->get_device() == nullptr
      || runtime->get_device()->get_api() != reshade::api::device_api::d3d12
      || callbacks.observe == nullptr || attempt.runtime != nullptr) return;
  auto* swapchain = reinterpret_cast<IUnknown*>(runtime->get_native());
  ComPtr<IDXGISwapChain4> front;
  if (swapchain == nullptr || FAILED(swapchain->QueryInterface(IID_PPV_ARGS(&front)))) return;
  auto* background = ImGui::GetBackgroundDrawList();
  auto* foreground = ImGui::GetForegroundDrawList();
  if (background == nullptr || foreground == nullptr) return;
  std::shared_ptr<Storage> storage;
  {
    std::shared_lock lock(storage_mutex);
    if (const auto entry = storage_by_runtime.find(runtime); entry != storage_by_runtime.end()) {
      storage = entry->second;
    }
  }
  attempt = {.runtime = runtime,
             .background = background,
             .foreground = foreground,
             .draw = {.frontend = front.Get()},
             .callbacks = callbacks,
             .storage = std::move(storage),
             .admission = submission_observed && callbacks.publish != nullptr && background != foreground
                          && (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) == 0};
  background->AddCallback(&Begin, runtime);
  auto& commands = background->CmdBuffer;
  const auto opening = std::ranges::find_if(commands, [runtime](const ImDrawCmd& entry) {
    return entry.UserCallback == &Begin && entry.UserCallbackData == runtime;
  });
  if (opening == commands.end()) return;
  std::rotate(commands.begin(), opening, opening + 1);
  attempt.begin_armed = true;
  if (attempt.admission) {
    DXGI_SWAP_CHAIN_DESC1 description{};
    if (SUCCEEDED(front->GetDesc1(&description)) && SupportsFormat(description.Format)) {
      auto* queue = runtime->get_command_queue();
      auto* list = (queue != nullptr ? queue->get_immediate_command_list() : nullptr);
      if (list != nullptr) {
        attempt.pipeline_list = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
        NativeFromReShadeProxy(&attempt.pipeline_list);
      }
    }
    foreground->AddCallback(&End, runtime);
  }
}

// Called by reshade_present, after stock restores the buffer to PRESENT.
// An Overlay screenshot may already have submitted the same recording.
inline void AfterPresent(reshade::api::effect_runtime* runtime) noexcept {
  auto& attempt = internal::attempt;
  if (attempt.runtime != runtime) return;
  if (attempt.admission && attempt.begin_armed && !attempt.draw_started && attempt.callbacks.no_draw != nullptr) {
    attempt.callbacks.no_draw(attempt.draw.frontend, attempt.callbacks.context);
  }
  if (attempt.slot != nullptr) {
    // The SDK flush itself does not report Close success. Only the native
    // submission callback can publish, and it consumes this attempt.
    runtime->get_command_queue()->flush_immediate_command_list();
  }
  attempt = {};
}

// Call only after actually forwarding these lists to the native DIRECT
// queue, on the submitting thread and before handing the frame to DXGI.
// A submitted recording still owns its GPU resources when its frame is rejected.
inline void OnSubmitted(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists,
                        bool publish_allowed = true) noexcept {
  using namespace internal;
  auto& attempt = internal::attempt;
  if (attempt.slot == nullptr || count == 0 || lists == nullptr
      || (attempt.draw.queue != queue && !SameNativeObject(attempt.draw.queue, queue))) return;
  const auto active_list = static_cast<ID3D12CommandList*>(attempt.commands.Get());
  if (std::none_of(lists, lists + count, [active_list](auto* submitted) {
        return submitted == active_list || SameNativeObject(submitted, active_list);
      })) return;
  const auto frame = std::exchange(attempt, {});
  auto* slot = frame.slot;
  if (!slot->SignalProducer(queue)) return;
  if (!publish_allowed || !frame.recording_complete) {
    return;
  }
  if (publish_allowed && frame.recording_complete && frame.ticket != 0
      && frame.callbacks.publish(frame.ticket, {.draw = frame.draw,
                                                .clean_fx = slot->clean_fx.Get(),
                                                .layer = slot->layer.Get(),
                                                 .working_layer = slot->working_layer.Get(),
                                                .producer_fence = slot->producer.Get(),
                                                .reader_fence = slot->reader.Get(),
                                                .value = slot->value}, frame.callbacks.context)) {
    slot->readers_through = slot->value;
  }
}

// Call after the runtime's last Present/GUI callbacks quiesce, including
// destroy_effect_runtime before Resize. The frontend owns accepted reads.
inline bool Forget(reshade::api::effect_runtime* runtime) noexcept {
  using namespace internal;
  if (attempt.runtime == runtime) {
    attempt = {};
  }
  std::shared_ptr<Storage> storage;
  {
    std::shared_lock lock(storage_mutex);
    const auto entry = storage_by_runtime.find(runtime);
    if (entry == storage_by_runtime.end()) return true;
    storage = entry->second;
  }
  if (!storage->Drain()) return false;
  std::unique_lock lock(storage_mutex);
  storage_by_runtime.erase(runtime);
  return true;
}
}  // namespace renodx::addons::dlss5::host_gui_dx12
