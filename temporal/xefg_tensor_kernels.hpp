// SPDX-FileCopyrightText: Copyright (c) 2026 Michael Robles
// SPDX-FileCopyrightText: Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "../shaders/xefg_tensor/xefg_cuda_params.h"
#include "standalone_xefg_compatibility.hpp"
#include "vfg_generator_dx12_abi.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::tensor {

namespace internal {

// Full DXIL identities, bindings and launch dimensions adapted from MFG Unlocker
// 753953773d4925bece82f92f191d0747b9973105, source/native/xess/cuda/cuda_layers.h.
// Only programs emitted by XeSS 3.0.2 are eligible. Hashes identify whole
// containers and say nothing about other shaders with the same dispatch shape.
enum class Family : uint8_t { POOL, DECODER, FLOW };

struct Layer {
  uint32_t bytes;
  std::string_view sha256;
  const char* kernel;
  Family family;
  uint8_t group_width, group_height, groups_z;
  uint8_t tile_width, tile_height, grid_z;
  uint32_t required_constants;
  uint8_t sm120_tile_height = 0, sm120_grid_z = 0;
};

inline constexpr uint32_t FLOW_CONSTANTS = (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 9) | (1u << 10);
inline constexpr Layer LAYERS[] = {
    {47728, "8C2EFB9E955F39379A91887ED3D90412C4B7AE2C142A874E3DA5F699DE197F7C",
     "L_aa016078", Family::POOL, 16, 16, 1, 8, 16, 1, 0},
    {53304, "AAC1354A8004FE0AAE02947A372F622A84B8D61C1691FC77D7FDDEDAF74AD36B",
     "L_198d6bf8", Family::POOL, 4, 16, 1, 8, 8, 1, 0},
    {54196, "BA5C8B9EA1AA3AA3CE12ACB4C2FF4C7C32D2BCCAB304C539246AD83F737523A0",
     "L_dcd8becf", Family::POOL, 4, 8, 1, 8, 16, 2, 0},
    {54224, "40E159414D5B839BA7E0E07CBF8FF4EF425EE026C216B2928EF3BB6DD0E20D40",
     "L_efbe3788", Family::POOL, 8, 4, 1, 8, 8, 4, 0},
    {56256, "FEA66EF764B267613725FD37BE22DC279B23280FFA132E53C285A798AC27DF5E",
     "L_50f0c205", Family::POOL, 16, 16, 1, 16, 4, 4, 0},
    {56280, "51F5754A8F4DD34791351F2156F121C4CF119A5FAE63BCE76266A66B7A097D9A",
     "L_a3c3caa1", Family::POOL, 16, 8, 1, 16, 8, 1, 0},
    {28764, "8CFFEA0F51779E7DDEA756043802E9635D6B853D6AEE2176FFB1F25A605750C0",
     "L_9481d452", Family::POOL, 8, 8, 1, 16, 16, 1, 0},
    {35316, "3CDF1A4746FC91BF161F320E0256DBBCCC954E774ADD6AC53CAF50B7D1BE69F7",
     "L_06e97933", Family::POOL, 8, 8, 1, 16, 16, 1, 0},
    {35852, "01C8BEAC27D3F3F82ECBA8F3DC2D9D8B60D4C175A41DF3C24A24E8643F5578F5",
     "L_3ed03daf", Family::DECODER, 16, 32, 1, 16, 16, 1, 3},
    {57376, "8291BBC36B1100B07D0788F35A3A9FADFBFCC2267FF0CCB7AFB114D76F5D69FE",
     "L_748b0baf", Family::DECODER, 8, 16, 1, 16, 8, 1, 3},
    {57372, "A60F7488872A675D66AFD2BEC02B0B89E3CC38C1C4ED1D25D745A7B2FE677412",
     "L_cb391582", Family::DECODER, 32, 8, 1, 16, 16, 1, 3},
    {13704, "8C1D7667722C8692B376ED7511723B5E58EFD61D4A4B8C4B61A1233F75DF76EE",
     "L_fc1b8a04", Family::FLOW, 8, 8, 28, 16, 8, 7, FLOW_CONSTANTS, 4, 14},
    {23912, "09887269759EF4D7588315F29E71126C899FDE79F9EDB336EEDD598C662D4AEA",
     "L_flow16_acc17", Family::FLOW, 8, 8, 4, 16, 8, 2, FLOW_CONSTANTS},
};

// The cubin and descriptor entry points use NVIDIA's experimental NVAPI ABI
// at 51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e. See THIRD_PARTY_NOTICES.md.
enum class ObjectType : int32_t { SURFACE = 0, TEXTURE = 1 };
struct Descriptor {
  size_t size_in = sizeof(Descriptor);
  size_t size_out = 0;
  ID3D12Device* device;
  ObjectType type;
  D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
  uint64_t handle = 0;
};
static_assert(sizeof(Descriptor) == 48 && offsetof(Descriptor, descriptor) == 32);

// Cubin creation on unsupported drivers has raised access violations instead
// of returning an NVAPI error. Keep SEH confined to the actual ABI call.
template <typename Function, typename... Args>
inline int Call(Function function, Args... args) noexcept {
  __try {
    return function(args...);
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
    return static_cast<int>(EXCEPTION_ACCESS_VIOLATION);
  }
}

using Module = std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)>;

struct Resources {
  Module cuda{nullptr, &FreeLibrary};
  Module nvapi{nullptr, &FreeLibrary};
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  int(__cdecl* unload)() = nullptr;
  int(__cdecl* destroy)(ID3D12Device*, void*) = nullptr;
  int(__cdecl* object)(Descriptor*) = nullptr;
  int(__cdecl* launch)(ID3D12GraphicsCommandList*, void*, uint32_t, uint32_t, uint32_t, const void*, uint32_t) = nullptr;
  UINT stride = 0;
  bool sm120 = false;
  std::array<void*, std::size(LAYERS)> handles{};

  ~Resources() {
    for (void* handle : handles) {
      if (handle != nullptr) {
        if (Call(destroy, device.Get(), handle) == static_cast<int>(EXCEPTION_ACCESS_VIOLATION)) break;
      }
    }
    if (unload != nullptr) {
      Call(unload);
    }
  }
};

}  // namespace internal

// Per-device kernel handles. The owner publishes a fully initialized instance
// and retains it through retirement of every list recorded with its handles.
class Kernels {
 public:
  static uint8_t Match(const D3D12_SHADER_BYTECODE& shader) noexcept {
    if (shader.pShaderBytecode == nullptr) return 0;
    for (size_t i = 0; i < std::size(internal::LAYERS); ++i) {
      const auto& layer = internal::LAYERS[i];
      if (shader.BytecodeLength == layer.bytes
          && compatibility::MatchesHash({static_cast<const uint8_t*>(shader.pShaderBytecode), layer.bytes}, layer.sha256)) {
        return static_cast<uint8_t>(i + 1);
      }
    }
    return 0;
  }

  int DriverResult() const noexcept { return driver_result_.load(std::memory_order_relaxed); }
  const char* Status() const noexcept {
    if (DriverResult() == static_cast<int>(EXCEPTION_ACCESS_VIOLATION)) return "nvapi_fault";
    return status_;
  }

  bool Initialize(ID3D12Device* device, const std::filesystem::path& fatbin_file) noexcept {
    if (resources_ != nullptr) return resources_->device.Get() == device && DriverResult() == 0;
    driver_result_.store(0, std::memory_order_relaxed);
    try {
      status_ = "unsupported_device";
      if (device == nullptr || device->GetNodeCount() != 1) return false;
      status_ = "fatbin_missing";
      std::ifstream file(fatbin_file, std::ios::binary | std::ios::ate);
      if (!file) return false;
      status_ = "fatbin_mismatch";
      constexpr uint32_t SIZE = 1112920;
      if (file.tellg() != SIZE) return false;
      std::vector<uint8_t> fatbin(SIZE);
      file.seekg(0);
      if (!file.read(reinterpret_cast<char*>(fatbin.data()), SIZE)
          || !compatibility::MatchesHash(fatbin, "F62B452413629C2C813E2107FA094A4540E900633B36D4BE083CADA691DFD351")) {
        return false;
      }

      // Match the actual adapter and node without creating a CUDA context.
      status_ = "cuda_missing";
      wchar_t directory[MAX_PATH]{};
      const auto length = GetSystemDirectoryW(directory, MAX_PATH);
      if (length == 0 || length >= MAX_PATH) return false;
      const std::filesystem::path system(directory);
      auto resources = std::make_unique<internal::Resources>();
      resources->cuda.reset(LoadLibraryExW((system / L"nvcuda.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
      if (!resources->cuda) return false;
      vfg::internal::CudaApi cuda{};
      const auto bind = [&](const char* name, auto* target) {
        *target = std::bit_cast<std::remove_reference_t<decltype(*target)>>(GetProcAddress(resources->cuda.get(), name));
        return *target != nullptr;
      };
      int count = 0;
      if (!bind("cuInit", &cuda.init) || !bind("cuDeviceGetCount", &cuda.device_count)
          || !bind("cuDeviceGet", &cuda.device_get) || !bind("cuDeviceGetLuid", &cuda.device_luid)
          || !bind("cuDeviceGetAttribute", &cuda.device_attribute) || cuda.init(0) != 0
          || cuda.device_count(&count) != 0) {
        return false;
      }
      status_ = "unsupported_device";
      const LUID luid = device->GetAdapterLuid();
      bool supported = false;
      for (int i = 0; i < count; ++i) {
        int ordinal = 0;
        std::array<char, sizeof(LUID)> candidate{};
        unsigned int nodes = 0;
        if (cuda.device_get(&ordinal, i) != 0 || cuda.device_luid(candidate.data(), &nodes, ordinal) != 0
            || nodes != 1 || std::memcmp(&luid, candidate.data(), sizeof(luid)) != 0) continue;
        int major = 0;
        int minor = 0;
        if (cuda.device_attribute(&major, vfg::internal::COMPUTE_CAPABILITY_MAJOR, ordinal) != 0
            || cuda.device_attribute(&minor, vfg::internal::COMPUTE_CAPABILITY_MINOR, ordinal) != 0) return false;
        resources->sm120 = (major == 12 && minor == 0);
        supported = (major == 8 && (minor == 6 || minor == 9)) || resources->sm120;
        if (major == 7 && minor == 5) {
          // SM 7.5 includes GTX 16 and other Turing parts without tensor cores.
          int(WINAPI* name)(char*, int, int) = nullptr;
          char model[256]{};
          if (!bind("cuDeviceGetName", &name) || name(model, sizeof(model) - 1, ordinal) != 0) return false;
          const std::string_view gpu(model);
          supported = gpu.find("RTX") != std::string_view::npos || gpu.ends_with(" T4");
        }
        break;
      }
      if (!supported) return false;
      resources->stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      if (resources->stride == 0) return false;
      resources->device = device;
      status_ = "nvapi_missing";
      resources->nvapi.reset(LoadLibraryExW((system / L"nvapi64.dll").c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
      if (!resources->nvapi) return false;
      using Query = void*(__cdecl*)(uint32_t);
      using Create = int(__cdecl*)(ID3D12Device*, const void*, uint32_t, uint32_t, uint32_t, uint32_t, const char*, void**);
      const auto query = std::bit_cast<Query>(GetProcAddress(resources->nvapi.get(), "nvapi_QueryInterface"));
      if (query == nullptr) return false;
      const auto init = std::bit_cast<decltype(resources->unload)>(query(0x0150e828));
      const auto unload = std::bit_cast<decltype(resources->unload)>(query(0xd22bdd7e));
      const auto create = std::bit_cast<Create>(query(0x1dc7261f));
      resources->launch = std::bit_cast<decltype(resources->launch)>(query(0x5c52bb86));
      resources->destroy = std::bit_cast<decltype(resources->destroy)>(query(0x7fb785ba));
      resources->object = std::bit_cast<decltype(resources->object)>(query(0x0ddac234));
      if (!init || !unload || !create || !resources->launch || !resources->destroy || !resources->object) return false;
      status_ = "nvapi_init_failed";
      if (!Accept(internal::Call(init))) return false;
      resources->unload = unload;
      status_ = "nvapi_create_failed";
      for (size_t i = 0; i < resources->handles.size(); ++i) {
        void* handle = nullptr;
        if (!Accept(internal::Call(create, device, fatbin.data(), SIZE, 128u, 1u, 1u,
                                   internal::LAYERS[i].kernel, &handle)) || !handle) return false;
        resources->handles[i] = handle;
      }
      resources_ = std::move(resources);
      status_ = "ready";
      return true;
    } catch (...) {
      status_ = "initialization_failed";
      return false;
    }
  }

  bool Launch(ID3D12GraphicsCommandList* list, uint8_t layer_id, ID3D12DescriptorHeap* heap,
              const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 2>& tables, const std::array<uint32_t, 12>& constants,
              uint32_t constants_mask, UINT x, UINT y, UINT z) noexcept {
    if (!resources_ || !list || !heap || layer_id == 0 || layer_id > std::size(internal::LAYERS)
        || DriverResult() == static_cast<int>(EXCEPTION_ACCESS_VIOLATION)) return false;
    const auto& layer = internal::LAYERS[layer_id - 1];
    if (x == 0 || y == 0 || x > 65535 || y > 65535 || z != layer.groups_z
        || (constants_mask & layer.required_constants) != layer.required_constants) return false;
    const auto desc = heap->GetDesc();
    if (desc.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !(desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)) {
      return false;
    }
    const auto& api = *resources_;
    const auto gpu_start = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    const auto cpu_start = heap->GetCPUDescriptorHandleForHeapStart().ptr;
    const auto object = [&](size_t table, uint32_t offset, internal::ObjectType type, uint64_t* handle) {
      if (tables[table].ptr < gpu_start) return false;
      const auto delta = tables[table].ptr - gpu_start;
      const auto index = delta / api.stride;
      if (delta % api.stride != 0 || index >= desc.NumDescriptors || index + offset >= desc.NumDescriptors) return false;
      internal::Descriptor request{.device = api.device.Get(),
                                   .type = type,
                                   .descriptor = {cpu_start + (index + offset) * api.stride}};
      if (!Accept(internal::Call(api.object, &request)) || !request.handle) return false;
      *handle = request.handle;
      return true;
    };
    using enum internal::ObjectType;
    XefgCudaParams params{};
    if (!object(0, 0, TEXTURE, &params.input)
        || (layer.family == internal::Family::DECODER && !object(0, 1, TEXTURE, &params.skip))
        || !object(0, (layer.family == internal::Family::FLOW ? 1u : 2u), SURFACE, &params.output)
        || !object(1, 0, TEXTURE, &params.weights) || !object(1, 1, TEXTURE, &params.scale)
        || !object(1, 2, TEXTURE, &params.bias)) return false;
    params.limitW = x * layer.group_width;
    params.limitH = y * layer.group_height;
    std::ranges::copy(constants, params.constants);
    const auto grid_x = (params.limitW + layer.tile_width - 1) / layer.tile_width;
    const bool tuned = api.sm120 && layer.sm120_tile_height != 0;
    const auto tile_height = (tuned ? layer.sm120_tile_height : layer.tile_height);
    const auto grid_y = (params.limitH + tile_height - 1) / tile_height;
    const auto grid_z = (tuned ? layer.sm120_grid_z : layer.grid_z);
    return Accept(internal::Call(api.launch, list, api.handles[layer_id - 1], grid_x, grid_y, grid_z,
                                 &params, static_cast<uint32_t>(sizeof(params))));
  }

 private:
  bool Accept(int result) noexcept {
    if (result == 0) return true;
    // Concurrent recording must never re-enable a driver that already faulted.
    if (result == static_cast<int>(EXCEPTION_ACCESS_VIOLATION)) {
      driver_result_.store(result, std::memory_order_relaxed);
    } else {
      int no_error = 0;
      driver_result_.compare_exchange_strong(no_error, result, std::memory_order_relaxed);
    }
    return false;
  }

  std::unique_ptr<internal::Resources> resources_;
  const char* status_ = "not_initialized";
  std::atomic<int> driver_result_{0};
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::tensor
