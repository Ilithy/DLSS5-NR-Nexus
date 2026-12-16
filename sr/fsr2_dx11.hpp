/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "../../utils/directx.hpp"
#include "frame_dx11.hpp"
#include "fsr2_abi.hpp"
#include "module_hooks.hpp"

namespace renodx::addons::dlss5::sr::fsr2::dx11 {
namespace internal {

// AMD's FSR 2.2 DX11 backend patch for FidelityFX-FSR2-Unity-URP
// exports the factory separately from the API-independent context calls.
using InterfaceFn = int32_t (*)(abi::Interface*, ID3D11Device*, void*, size_t);
inline ModuleHooks<0, 1, DispatchFnDx11> backends;
struct Backend {
  std::array<uintptr_t, 12> callbacks;
  uintptr_t identity;
  DispatchFnDx11 dispatch;
  RetireFn retire;
};
using Key = std::pair<uint64_t, void*>;
inline utils::data::ParallelFlatHashMap<Key, Backend, std::shared_mutex> interfaces;

template <size_t Index>
int32_t GetInterface(abi::Interface* output, ID3D11Device* device, void* scratch, size_t bytes) {
  const auto call = backends.slots[Index].Enter();
  const auto original = reinterpret_cast<InterfaceFn>(call.slot.real[0]);
  if (original == nullptr) return abi::BACKEND_ERROR;
  const auto result = original(output, device, scratch, bytes);
  if (!call.ready || result != 0 || output == nullptr || device == nullptr) return result;
  backends.Count(&ProviderCounters::created);
  Backend backend{.identity = reinterpret_cast<uintptr_t>(utils::directx::NativeIdentity(device)),
                  .dispatch = call.slot.dispatch, .retire = call.slot.retire};
  std::memcpy(backend.callbacks.data(), output, sizeof(backend.callbacks));
  if (backend.identity == 0 || std::ranges::find(backend.callbacks, 0u) != backend.callbacks.end()) return result;
  try {
    interfaces.insert_or_assign(Key{call.slot.generation, device}, backend);
  } catch (...) {
    // The caller still owns a functioning FSR2 backend.
  }
  return result;
}

}  // namespace internal

inline bool Lookup(const abi::Creation& request, uintptr_t* device, DispatchFnDx11* dispatch, RetireFn* retire,
                   uint64_t* generation = nullptr) noexcept {
  // A custom engine can put non-COM pointers in this same wire layout.
  // Only an observed factory and an unchanged callback table prove DX11.
  bool matched = false;
  internal::interfaces.for_each([&](const auto& pair) {
    const auto& backend = pair.second;
    if (pair.first.second != request.device || backend.callbacks != request.backend.callbacks) return;
    *device = backend.identity;
    *dispatch = backend.dispatch;
    *retire = backend.retire;
    if (generation) *generation = pair.first.first;
    matched = true;
  });
  return matched;
}

inline bool MapFrame(const abi::Request& request, const abi::Parameters& values,
                     uintptr_t device, FrameDx11* frame) noexcept {
  if (request.stride != abi::NAMED || device == 0) return false;
  const auto bind = [&](size_t index, abi::Extent size, ResourceDx11* target) {
    const auto image = request.Read(index);
    // ffxGetResourceDX11 stores the resource itself, never an SRV/UAV.
    // The runtime checks the real texture, bind flags, aliases and device.
    if (image.resource == nullptr || image.type != 2 || image.width < size.width || image.height < size.height
        || image.depth != 1 || image.mips == 0 || image.mapping != 0) return false;
    *target = {.resource = static_cast<ID3D11Resource*>(image.resource)};
    return true;
  };
  const abi::Extent display{frame->output_width, frame->output_height};
  std::memcpy(&frame->immediate, request.bytes, sizeof(void*));
  if (frame->immediate == nullptr || !bind(0, values.render, &frame->color)
      || !bind(1, values.render, &frame->depth)
      || !bind(2, frame->motion_low_res ? values.render : display, &frame->motion)
      || !bind(6, display, &frame->output)
      || (!frame->auto_exposure && request.Read(3).resource != nullptr && !bind(3, {1, 1}, &frame->exposure))) {
    return false;
  }
  if (frame->immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
  Microsoft::WRL::ComPtr<ID3D11Device> owner;
  frame->immediate->GetDevice(&owner);
  if (reinterpret_cast<uintptr_t>(utils::directx::NativeIdentity(owner.Get())) != device) return false;
  bind(4, values.render, &frame->bias);
  return true;
}

inline bool Install(HMODULE module, DispatchFnDx11 dispatch, RetireFn retire, EnabledFn requested) noexcept {
  return internal::backends.Install(module, dispatch, retire, requested, {"ffxFsr2GetInterfaceDX11"}, {},
      []<size_t Index>() { return std::array{reinterpret_cast<void*>(&internal::GetInterface<Index>)}; });
}

inline void Sweep() noexcept {
  internal::backends.Sweep(&internal::interfaces, Source::FFX,
      [](const auto& entry) { return std::pair{entry.first.first, uintptr_t{0}}; });
}

inline void Uninstall() noexcept {
  internal::backends.Uninstall();
  internal::interfaces.clear();
}

}  // namespace renodx::addons::dlss5::sr::fsr2::dx11
