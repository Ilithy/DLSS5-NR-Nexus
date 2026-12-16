/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "../../utils/directx.hpp"
#include "frame_dx12.hpp"
#include "fsr2_abi.hpp"
#include "module_hooks.hpp"

namespace renodx::addons::dlss5::sr::fsr2::dx12 {

inline ModuleHooks<0, 1> backends;
struct Backend {
  std::array<uintptr_t, 12> callbacks;
  ID3D12Device* device;
};
inline utils::data::ParallelFlatHashMap<uint64_t, Backend, std::shared_mutex> interfaces;
using InterfaceFn = int32_t (*)(abi::Interface*, ID3D12Device*, void*, size_t);

template <size_t Index>
int32_t GetInterfaceDx12(abi::Interface* output, ID3D12Device* device, void* scratch, size_t bytes) {
  const auto call = backends.slots[Index].Enter();
  const auto original = reinterpret_cast<InterfaceFn>(call.slot.real[0]);
  if (original == nullptr) return abi::BACKEND_ERROR;
  const auto result = original(output, device, scratch, bytes);
  if (!call.ready || result != 0 || output == nullptr || device == nullptr) return result;
  backends.Count(&ProviderCounters::created);
  Backend backend{.device = device};
  std::memcpy(backend.callbacks.data(), output, sizeof(backend.callbacks));
  if (std::ranges::find(backend.callbacks, 0u) != backend.callbacks.end()) return result;
  try {
    interfaces.insert_or_assign(call.slot.generation, backend);
  } catch (...) {
    // Leave the game's interface untouched on allocation failure.
  }
  return result;
}

inline uintptr_t Lookup(const abi::Creation& request, uint64_t* generation = nullptr) noexcept {
  ID3D12Device* device = nullptr;
  interfaces.for_each([&](const auto& pair) {
    const auto& backend = pair.second;
    if (backend.device != request.device || backend.callbacks != request.backend.callbacks) return;
    device = backend.device;
    if (generation) *generation = pair.first;
  });
  return device == nullptr ? 0 : reinterpret_cast<uintptr_t>(utils::directx::NativeIdentity(device));
}

inline bool MapFrame(const abi::Request& request, const abi::Parameters& values,
                     uintptr_t identity, FrameDx12* frame) noexcept {
  // Standalone FSR2 leaves its inputs in compute-read and its output in
  // UAV. Accept the matching DX12 contract so restoring the caller's
  // states in the common SR runtime also gives the expected final states.
  const auto bind = [&](size_t index, abi::Extent size, ResourceDx12* target) {
    const bool output = index == 6;
    const auto image = request.Read(index);
    if (image.resource == nullptr || image.type != 2 || image.width < size.width || image.height < size.height
        || image.depth != 1 || image.mips == 0 || image.state != (output ? 1u : 2u)
        || (!output && image.mapping != 0 && image.mapping != D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING)) {
      return false;
    }
    *target = {.resource = static_cast<ID3D12Resource*>(image.resource),
               .state = output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    return true;
  };
  const abi::Extent display{frame->output_width, frame->output_height};
  std::memcpy(&frame->command_list, request.bytes, sizeof(void*));
  if (frame->command_list == nullptr || !bind(0, values.render, &frame->color)
      || !bind(1, values.render, &frame->depth) || !bind(2, frame->motion_low_res ? values.render : display, &frame->motion)
      || !bind(6, display, &frame->output)
      || (!frame->auto_exposure && request.Read(3).resource != nullptr && !bind(3, {1, 1}, &frame->exposure))) {
    return false;
  }
  Microsoft::WRL::ComPtr<IUnknown> device;
  if (FAILED(frame->command_list->GetDevice(IID_PPV_ARGS(&device)))
      || reinterpret_cast<uintptr_t>(utils::directx::NativeIdentity(device.Get())) != identity) return false;
  bind(4, values.render, &frame->bias);
  return true;
}

inline bool Install(HMODULE module, DispatchFn dispatch, RetireFn retire, EnabledFn requested) noexcept {
  return backends.Install(module, dispatch, retire, requested,
      {GetProcAddress(module, "ffxFsr2GetInterfaceDX12") != nullptr ? "ffxFsr2GetInterfaceDX12"
          : "?ffxFsr2GetInterfaceDX12@@YAHPEAUFfxFsr2Interface@@PEAUID3D12Device@@PEAX_K@Z"}, {},
      []<size_t Index>() { return std::array{reinterpret_cast<void*>(&GetInterfaceDx12<Index>)}; });
}

inline void Sweep() noexcept {
  backends.Sweep(&interfaces, Source::FFX, [](const auto& entry) { return std::pair{entry.first, uintptr_t{0}}; });
}

inline void Uninstall() noexcept {
  backends.Uninstall();
  interfaces.clear();
}

}  // namespace renodx::addons::dlss5::sr::fsr2::dx12
