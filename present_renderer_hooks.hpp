/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once
// Included inside dlss5::internal, alongside the Present source hooks.
namespace native_renderer_hook {

using namespace native_renderer;

template <class T>
struct alignas(void*) Subobject {
  D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
  T value;
};

inline void OnStreamPipeline(ID3D12PipelineState* state, const D3D12_PIPELINE_STATE_STREAM_DESC* desc) {
  if (state == nullptr || desc == nullptr || desc->pPipelineStateSubobjectStream == nullptr) return;
  auto remaining = std::span(static_cast<const std::byte*>(desc->pPipelineStateSubobjectStream), desc->SizeInBytes);
  D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics{};
  graphics.SampleMask = UINT_MAX;
  graphics.SampleDesc.Count = 1;
  bool saw_blend = false, saw_depth = false;
  const auto read = [&]<class T>(T* value) {
    if (remaining.size() < sizeof(Subobject<T>)) return false;
    std::memcpy(value, remaining.data() + offsetof(Subobject<T>, value), sizeof(T));
    remaining = remaining.subspan(sizeof(Subobject<T>));
    return true;
  };
  const auto skip = [&]<class T>() { T value{}; return read(&value); };
  while (!remaining.empty()) {
    if (remaining.size() < sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE)) return;
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE field;
    std::memcpy(&field, remaining.data(), sizeof(field));
    bool ok = false;
    switch (field) {
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE: ok = skip.operator()<ID3D12RootSignature*>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:             ok = skip.operator()<D3D12_SHADER_BYTECODE>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:             ok = read(&graphics.PS); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:             {
        D3D12_SHADER_BYTECODE code{};
        ok = read(&code) && code.BytecodeLength == 0;
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:  ok = skip.operator()<D3D12_STREAM_OUTPUT_DESC>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:          ok = saw_blend = read(&graphics.BlendState); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:    ok = read(&graphics.SampleMask); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:     ok = skip.operator()<D3D12_RASTERIZER_DESC>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1:    ok = skip.operator()<D3D12_RASTERIZER_DESC1>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2:    ok = skip.operator()<D3D12_RASTERIZER_DESC2>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:  ok = saw_depth = read(&graphics.DepthStencilState); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: {
        D3D12_DEPTH_STENCIL_DESC1 depth{};
        ok = saw_depth = read(&depth);
        graphics.DepthStencilState.DepthEnable = depth.DepthEnable;
        graphics.DepthStencilState.StencilEnable = depth.StencilEnable;
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2: {
        D3D12_DEPTH_STENCIL_DESC2 depth{};
        ok = saw_depth = read(&depth);
        graphics.DepthStencilState.DepthEnable = depth.DepthEnable;
        graphics.DepthStencilState.StencilEnable = depth.StencilEnable;
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:          ok = skip.operator()<D3D12_INPUT_LAYOUT_DESC>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:    ok = skip.operator()<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:    ok = read(&graphics.PrimitiveTopologyType); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: {
        D3D12_RT_FORMAT_ARRAY targets{};
        ok = read(&targets);
        graphics.NumRenderTargets = targets.NumRenderTargets;
        graphics.RTVFormats[0] = targets.RTFormats[0];
        break;
      }
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT: ok = skip.operator()<DXGI_FORMAT>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:          ok = read(&graphics.SampleDesc); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:            ok = skip.operator()<UINT>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:           ok = skip.operator()<D3D12_CACHED_PIPELINE_STATE>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:                ok = skip.operator()<D3D12_PIPELINE_STATE_FLAGS>(); break;
      case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:      {
        D3D12_VIEW_INSTANCING_DESC view{};
        ok = read(&view) && view.ViewInstanceCount == 0;
        break;
      }
      default: return;
    }
    if (!ok) return;
  }
  if (saw_blend && saw_depth && !graphics.BlendState.AlphaToCoverageEnable) {
    OnGraphicsPipeline(state, graphics.PS, graphics.BlendState.RenderTarget[0], graphics.NumRenderTargets,
                       graphics.RTVFormats[0], graphics.DepthStencilState, graphics.SampleMask,
                       graphics.SampleDesc.Count, graphics.PrimitiveTopologyType);
  }
}

template <size_t Slot, typename Return, typename... Args>
struct DeviceMethod {
  inline static void* original = nullptr;
  inline static detour_guard::Record record;
  inline static const size_t slot = Slot;

  static Return STDMETHODCALLTYPE Call(ID3D12Device* device, Args... args) {
    const CallbackScope callback;
    auto forward = reinterpret_cast<Return(STDMETHODCALLTYPE*)(ID3D12Device*, Args...)>(original);
    const auto data = std::tie(args...);
    if constexpr (std::is_same_v<Return, HRESULT>) {
      const auto result = forward(device, args...);
      if (callback && SUCCEEDED(result)) GuardHook([&] {
        if constexpr (Slot == native_renderer_slots::DEVICE_GRAPHICS_PSO) {
          const auto* desc = std::get<0>(data);
          void** returned = std::get<2>(data);
          if (desc && !desc->BlendState.AlphaToCoverageEnable && desc->GS.BytecodeLength == 0
              && desc->HS.BytecodeLength == 0 && desc->DS.BytecodeLength == 0
              && returned && *returned && std::get<1>(data) == __uuidof(ID3D12PipelineState)) {
            OnGraphicsPipeline(static_cast<ID3D12PipelineState*>(*returned), desc->PS, desc->BlendState.RenderTarget[0],
                               desc->NumRenderTargets, desc->RTVFormats[0], desc->DepthStencilState, desc->SampleMask,
                               desc->SampleDesc.Count, desc->PrimitiveTopologyType);
          }
        } else if constexpr (Slot == native_renderer_slots::DEVICE_ROOT) {
          void** returned = std::get<4>(data);
          if (returned && *returned && std::get<3>(data) == __uuidof(ID3D12RootSignature)) {
            native_renderer_root::OnCreate(static_cast<ID3D12RootSignature*>(*returned), std::get<1>(data), std::get<2>(data));
          }
        }
      });
      return result;
    } else {
      forward(device, args...);
      if (!callback || !has_output_pipeline.load(std::memory_order_relaxed)) return;
      GuardHook([&] {
        const auto owner = FindDevice(device);
        if (!owner) return;
        if constexpr (Slot == native_renderer_slots::DEVICE_CBV) {
          OnView(owner.get(), std::get<1>(data).ptr, {});
        } else if constexpr (Slot == native_renderer_slots::DEVICE_SRV) {
          auto* resource = std::get<0>(data);
          const auto* desc = std::get<1>(data);
          const bool accept = desc == nullptr
                              || (desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE2D
                                  && desc->Texture2D.MostDetailedMip == 0 && desc->Texture2D.PlaneSlice == 0
                                  && (desc->Texture2D.MipLevels == 1 || desc->Texture2D.MipLevels == UINT32_MAX)
                                  && desc->Shader4ComponentMapping == D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
                                  && desc->Texture2D.ResourceMinLODClamp == 0.f);
          const auto format = desc != nullptr ? desc->Format : DXGI_FORMAT_UNKNOWN;
          OnView(owner.get(), std::get<2>(data).ptr, accept ? Texture(resource, format) : Plane{});
        } else if constexpr (Slot == native_renderer_slots::DEVICE_UAV) {
          OnView(owner.get(), std::get<3>(data).ptr, {});
        } else if constexpr (Slot == native_renderer_slots::DEVICE_RTV) {
          auto* resource = std::get<0>(data);
          const auto* desc = std::get<1>(data);
          const bool accept = desc == nullptr
                              || (desc->ViewDimension == D3D12_RTV_DIMENSION_TEXTURE2D
                                  && desc->Texture2D.MipSlice == 0 && desc->Texture2D.PlaneSlice == 0);
          const auto format = desc != nullptr ? desc->Format : DXGI_FORMAT_UNKNOWN;
          OnView(owner.get(), std::get<2>(data).ptr, accept ? Texture(resource, format) : Plane{});
        } else if constexpr (Slot == native_renderer_slots::DEVICE_COPY_BATCH) {
          OnCopies(owner.get(), device, std::get<6>(data), {std::get<1>(data), std::get<0>(data)}, std::get<2>(data),
                   {std::get<4>(data), std::get<3>(data)}, std::get<5>(data));
        } else if constexpr (Slot == native_renderer_slots::DEVICE_COPY) {
          OnCopies(owner.get(), device, std::get<3>(data), {&std::get<1>(data), 1}, &std::get<0>(data),
                   {&std::get<2>(data), 1}, &std::get<0>(data));
        }
      });
    }
  }
};

template <size_t Slot, typename... Args>
struct ListMethod {
  inline static void* original = nullptr;
  inline static detour_guard::Record record;
  inline static const size_t slot = Slot;

  static void STDMETHODCALLTYPE Call(ID3D12GraphicsCommandList* list, Args... args) {
    const CallbackScope callback;
    auto forward = reinterpret_cast<void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, Args...)>(original);
    forward(list, args...);
    if (!callback || !has_renderer.load(std::memory_order_relaxed) || SuppressCommandStateObservation()) return;
    const auto data = std::tie(args...);
    GuardHook([&] {
      if constexpr (Slot == kCmdSlotClearState) {
        Boundary(list);
      } else if constexpr (Slot == kCmdSlotSetPipelineState) {
        OnPipeline(list, std::get<0>(data));
      } else if constexpr (Slot == kCmdSlotSetDescriptorHeaps) {
        OnHeaps(list, args...);
      } else if constexpr (Slot == native_renderer_slots::LIST_TOPOLOGY) {
        OnList(list, [&](List* state) { state->topology = std::get<0>(data); });
      } else if constexpr (Slot == native_renderer_slots::LIST_VIEWPORT) {
        OnList(list, [&](List* state) { state->single_viewport = (std::get<0>(data) == 1 && std::get<1>(data) != nullptr);
          if (state->single_viewport) state->viewport = std::get<1>(data)[0]; });
      } else if constexpr (Slot == native_renderer_slots::LIST_SCISSOR) {
        OnList(list, [&](List* state) { state->single_scissor = (std::get<0>(data) == 1 && std::get<1>(data) != nullptr);
          if (state->single_scissor) state->scissor = std::get<1>(data)[0]; });
      } else if constexpr (Slot == native_renderer_slots::LIST_ROOT) {
        OnRoot(list, std::get<0>(data));
      } else if constexpr (Slot == native_renderer_slots::LIST_TABLE) {
        OnList(list, [&](List* state) {
          const auto slot = std::get<0>(data);
          if (slot >= state->tables.size()) return;
          state->tables[slot] = std::get<1>(data);
        });
      } else if constexpr (Slot == native_renderer_slots::LIST_DWORD) {
        OnList(list, [&](List* state) {
          state->Constants(std::get<0>(data), std::get<2>(data),
                           {&std::get<1>(data), 1});
        });
      } else if constexpr (Slot == native_renderer_slots::LIST_DWORDS) {
        if (std::get<2>(data) != nullptr) OnList(list, [&](List* state) {
          state->Constants(std::get<0>(data), std::get<3>(data),
                           {static_cast<const uint32_t*>(std::get<2>(data)), std::get<1>(data)});
        });
      } else if constexpr (Slot == native_renderer_slots::LIST_TARGETS) {
        BindColors(list, std::get<0>(data), std::get<1>(data), std::get<2>(data));
      }
    });
  }
};

using Pso = DeviceMethod<native_renderer_slots::DEVICE_GRAPHICS_PSO, HRESULT, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**>;
struct StreamPso {
  static constexpr std::size_t slot = native_renderer_slots::DEVICE2_STREAM_PSO;
  inline static void* original = nullptr;
  inline static detour_guard::Record record;
  using Create = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**);
  static HRESULT STDMETHODCALLTYPE Call(ID3D12Device2* device, const D3D12_PIPELINE_STATE_STREAM_DESC* desc,
                                        REFIID iid, void** output) {
    const CallbackScope callback;
    const auto result = reinterpret_cast<Create>(original)(device, desc, iid, output);
    if (callback && SUCCEEDED(result) && output != nullptr && *output != nullptr
        && iid == __uuidof(ID3D12PipelineState)) {
      GuardHook([&] { OnStreamPipeline(static_cast<ID3D12PipelineState*>(*output), desc); });
    }
    return result;
  }
};
static_assert(std::is_same_v<decltype(&StreamPso::Call), StreamPso::Create>);

using Root = DeviceMethod<native_renderer_slots::DEVICE_ROOT, HRESULT, UINT, const void*, SIZE_T, REFIID, void**>;
using Cbv = DeviceMethod<native_renderer_slots::DEVICE_CBV, void, const D3D12_CONSTANT_BUFFER_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE>;
using Srv = DeviceMethod<native_renderer_slots::DEVICE_SRV, void, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE>;
using Uav = DeviceMethod<native_renderer_slots::DEVICE_UAV, void, ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE>;
using Rtv = DeviceMethod<native_renderer_slots::DEVICE_RTV, void, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE>;
using Batch = DeviceMethod<native_renderer_slots::DEVICE_COPY_BATCH, void, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT,
                           const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE>;
using Copy = DeviceMethod<native_renderer_slots::DEVICE_COPY, void, UINT, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE>;

using Clear = ListMethod<kCmdSlotClearState, ID3D12PipelineState*>;
using Pipeline = ListMethod<kCmdSlotSetPipelineState, ID3D12PipelineState*>;
using Heaps = ListMethod<kCmdSlotSetDescriptorHeaps, UINT, ID3D12DescriptorHeap* const*>;
using Topology = ListMethod<native_renderer_slots::LIST_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY>;
using Viewport = ListMethod<native_renderer_slots::LIST_VIEWPORT, UINT, const D3D12_VIEWPORT*>;
using Scissor = ListMethod<native_renderer_slots::LIST_SCISSOR, UINT, const D3D12_RECT*>;
using SetRoot = ListMethod<native_renderer_slots::LIST_ROOT, ID3D12RootSignature*>;
using Table = ListMethod<native_renderer_slots::LIST_TABLE, UINT, D3D12_GPU_DESCRIPTOR_HANDLE>;
using Dword = ListMethod<native_renderer_slots::LIST_DWORD, UINT, UINT, UINT>;
using Dwords = ListMethod<native_renderer_slots::LIST_DWORDS, UINT, UINT, const void*, UINT>;
using Targets = ListMethod<native_renderer_slots::LIST_TARGETS, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*>;

inline std::shared_mutex mutex;
inline bool devices_hooked = false, stream_hooked = false;
inline void** graphics_table = nullptr;
// Set by the original compute-state installer before the first SDK request.
// Its proxy and native targets may differ independently for each method.
inline std::array<void*, 3> observed_methods{};

template <class... Method>
inline std::array<detour_guard::Hook, sizeof...(Method)> Describe(void** table) {
  (void)((Method::original = table[Method::slot]), ...);
  return {detour_guard::Hook{.name = "D3D12 native HDR composition source",
                             .real = &Method::original,
                             .detour = reinterpret_cast<void*>(&Method::Call),
                             .record = &Method::record}...};
}

inline void InstallDevice(reshade::api::device* host) {
  if (!hooks_enabled.load(std::memory_order_acquire) || !fg::PinRuntimeCallback()) return;
  auto* device = reinterpret_cast<ID3D12Device*>(host->get_native());
  if (!device) return;
  renodx::utils::directx::NativeFromReShadeProxy(&device);
  std::unique_lock installed(mutex);
  auto** table = *reinterpret_cast<void***>(device);
  if (!devices_hooked) {
    const auto hooks = Describe<Pso, Root, Cbv, Srv, Uav, Rtv, Batch, Copy>(table);
    size_t failed = 0;
    const auto attached = detour_guard::AttachAll(hooks, &failed);
    devices_hooked = attached == hooks.size();
    if (!devices_hooked)
      for (const auto& hook : hooks) detour_guard::Detach(hook);
  }
  // The runtime may interpose on PSO/root creation between a bootstrap
  // device and the rendering device. Require the descriptor callbacks on
  // this device, and accept PSOs and layouts only from observed creations.
  if (!devices_hooked || Srv::record.target != table[Srv::slot] || Rtv::record.target != table[Rtv::slot]
      || Uav::record.target != table[Uav::slot] || Cbv::record.target != table[Cbv::slot]
      || Batch::record.target != table[Batch::slot] || Copy::record.target != table[Copy::slot]) return;
  if (!stream_hooked) {
    Microsoft::WRL::ComPtr<ID3D12Device2> modern;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&modern))) && modern.Get() == device) {
      const auto hooks = Describe<StreamPso>(*reinterpret_cast<void***>(modern.Get()));
      size_t failed = 0;
      stream_hooked = detour_guard::AttachAll(hooks, &failed) == hooks.size();
    }
  }
  std::unique_lock lock(device_mutex);
  if (!devices.contains(device)) {
    auto owner = std::make_shared<Device>();
    owner->host = host;
    devices.emplace(device, std::move(owner));
  }
}

inline bool InstallList(ID3D12GraphicsCommandList* list) {
  std::unique_lock installed(mutex);
  auto** table = *reinterpret_cast<void***>(list);
  if (!devices_hooked || graphics_table) return graphics_table == table;
  auto all = Describe<Topology, Viewport, Scissor, SetRoot, Table, Dword, Dwords, Targets, Clear, Pipeline, Heaps>(table);
  // Only the final native PSO proves which shader ran. The proxy can
  // forward a replacement and return with its original argument intact.
  const auto end = std::remove_if(all.begin(), all.end(), [](const auto& hook) {
    if (std::ranges::find(observed_methods, *hook.real) == observed_methods.end()) return false;
    *hook.real = nullptr;
    return true;
  });
  const std::span hooks(all.begin(), end);
  size_t failed = 0;
  const auto attached = detour_guard::AttachAll(hooks, &failed);
  if (attached != hooks.size()) {
    for (const auto& hook : hooks) detour_guard::Detach(hook);
    return false;
  }
  graphics_table = table;
  return true;
}

template <class... Method>
inline void Detach() {
  const std::array hooks{detour_guard::Hook{.name = "D3D12 native HDR composition source",
                                            .real = &Method::original,
                                            .detour = reinterpret_cast<void*>(&Method::Call),
                                            .record = &Method::record}...};
  for (const auto& hook : hooks) detour_guard::Detach(hook);
}

inline void Uninstall() {
  std::unique_lock installed(mutex);
  has_renderer.store(false, std::memory_order_release);
  has_output_pipeline.store(false, std::memory_order_release);
  if (graphics_table) {
    Detach<Topology, Viewport, Scissor, SetRoot, Table, Dword, Dwords, Targets, Clear, Pipeline, Heaps>();
    graphics_table = nullptr;
  }
  if (stream_hooked) {
    Detach<StreamPso>();
    stream_hooked = false;
  }
  if (devices_hooked) {
    Detach<Pso, Root, Cbv, Srv, Uav, Rtv, Batch, Copy>();
    devices_hooked = false;
  }
  {
    std::unique_lock lock(list_mutex);
    lists.clear();
  }
  std::unique_lock lock(device_mutex);
  devices.clear();
}
}  // namespace native_renderer_hook
