/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <winver.h>

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "vfg_configuration.hpp"
#include "vfg_generator_dx12_abi.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::vfg {

// Two neighbouring pairs normally share B. A transition between clean and
// complete color can require both encodings of that shared source.
inline constexpr uint32_t INPUT_SLOT_COUNT = 4;
inline constexpr uint32_t OUTPUT_BANK_COUNT = 2;
inline constexpr uint32_t OUTPUT_SLOT_COUNT = OUTPUT_BANK_COUNT * MAX_OUTPUT_SLOTS;

enum class Status : uint8_t {
  OK,
  INVALID_ARGUMENT,
  SDK_NOT_INSTALLED,
  SDK_LOAD_FAILED,
  SDK_VERSION_MISMATCH,
  ABI_UNAVAILABLE,
  DEVICE_UNSUPPORTED,
  DEVICE_REMOVED,
  D3D12_FAILED,
  CUDA_FAILED,
  MODEL_LOAD_FAILED,
  EVALUATION_FAILED,
  OUTPUT_ALLOCATION_FAILED,
  OUTPUT_NOT_READY,
  INVALID_STATE,
};

struct Error {
  Status status = Status::OK;
  const char* operation = nullptr;
  int64_t native_code = 0;

  [[nodiscard]] bool Ok() const noexcept { return status == Status::OK; }
};

struct CreateInfo {
  ID3D12Device* device = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t model = 1;
  // Absolute root of a trusted NVIDIA SDK or official nvidia-vfx installation.
  std::filesystem::path sdk_root;
  // The native single-node device behind the DX12 producer. Null keeps CUDA separate.
  ID3D12Device* graphics_context_device = nullptr;
};

struct SlotView {
  ID3D12Resource* resource = nullptr;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
};

struct RunTraceContext {
  uintptr_t physical_swapchain = 0;
  uint64_t model_generation = 0, source_epoch = 0;
  uint64_t reference_sequence = 0, reference_color_version = 0;
  uint64_t source_sequence = 0, color_version = 0;
};

struct PhaseSubmission {
  Error error;
  uint32_t phase = 0;
  uint32_t output_slot = 0;
  // The CUDA stream has accepted this signal. The phase is still in flight.
  uint64_t submitted_value = 0;

  explicit operator bool() const noexcept { return error.Ok() && submitted_value != 0; }
};

struct PhaseResult {
  Error error;
  uint32_t output_slot = 0;
  uint64_t ready_value = 0;

  explicit operator bool() const noexcept { return error.Ok() && ready_value != 0; }
};

namespace internal {

using Microsoft::WRL::ComPtr;

inline constexpr uint64_t REMOVED_FENCE_VALUE = UINT64_MAX;
inline constexpr DWORD SDK_LOAD_FLAGS = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
inline constexpr int NVCV_ERR_GENERAL = -1;

struct Module {
  HMODULE handle = nullptr;

  Module() = default;
  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;
  ~Module() {
    if (handle != nullptr) {
      FreeLibrary(handle);
    }
  }
};

struct SharedHandle {
  HANDLE handle = nullptr;

  SharedHandle() = default;
  SharedHandle(const SharedHandle&) = delete;
  SharedHandle& operator=(const SharedHandle&) = delete;
  ~SharedHandle() {
    if (handle != nullptr) {
      CloseHandle(handle);
    }
  }
};

// Maxine and its dependencies can resolve each other by basename. Reject a
// competing installation before letting a game process bind this SDK.
inline DWORD LoadExactModule(const std::filesystem::path& path, Module* module) {
  const auto same_file = [&](HMODULE image) {
    std::wstring loaded_path(32768, L'\0');
    const auto length = GetModuleFileNameW(image, loaded_path.data(), static_cast<DWORD>(loaded_path.size()));
    if (length == 0 || length == loaded_path.size()) return false;
    loaded_path.resize(length);
    std::error_code error;
    return std::filesystem::equivalent(path, loaded_path, error);
  };
  Module existing;
  if (GetModuleHandleExW(0, path.filename().c_str(), &existing.handle) && !same_file(existing.handle)) {
    return ERROR_ALREADY_EXISTS;
  }
  module->handle = LoadLibraryExW(path.c_str(), nullptr, SDK_LOAD_FLAGS);
  if (module->handle == nullptr) return GetLastError();
  if (!same_file(module->handle)) return ERROR_ALREADY_EXISTS;
  return ERROR_SUCCESS;
}

struct CurrentContext {
  const CudaApi& api;
  int status;
  bool pushed;

  CurrentContext(const CudaApi& api, CudaContext context)
      : api(api), status(api.push_context(context)), pushed(status == 0) {}
  CurrentContext(const CurrentContext&) = delete;
  CurrentContext& operator=(const CurrentContext&) = delete;
  ~CurrentContext() { (void)Pop(); }

  [[nodiscard]] int Pop() noexcept {
    if (!pushed) return status;
    pushed = false;
    CudaContext popped = nullptr;
    return api.pop_context(&popped);
  }
};

struct Slot {
  ComPtr<ID3D12Resource> buffer;
  CudaMemory memory = nullptr;
  CudaPointer pixels = 0;
  Image image{};
  CudaEvent completion = nullptr;
};

struct Resources {
  Module driver_module;
  Module cudart_module;
  Module ngx_module;
  Module image_module;
  Module core_module;
  Module feature_module;
  CudaApi cuda{};
  VfxApi vfx{};
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12Fence> input_fence;
  ComPtr<ID3D12Fence> output_fence;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  D3D12_RESOURCE_DESC buffer_desc{};
  uint64_t allocation_bytes = 0;
  int pixel_format = 0;
  int component_type = 0;
  unsigned char image_layout = 0;
  // The dedicated compute queue must outlive the CUDA context using it.
  ComPtr<ID3D12CommandQueue> graphics_context_queue;
  std::array<Slot, INPUT_SLOT_COUNT> inputs{};
  std::array<Slot, OUTPUT_SLOT_COUNT> outputs{};
  CudaContext context = nullptr;
  CudaStream stream = nullptr;
  CudaSemaphore input_semaphore = nullptr;
  CudaSemaphore output_semaphore = nullptr;
  Effect effect = nullptr;
  bool stream_pending = false;

  [[nodiscard]] Error AllocateSlot(Slot& slot) noexcept {
    const D3D12_HEAP_PROPERTIES heap{
        .Type = D3D12_HEAP_TYPE_DEFAULT,
        .CreationNodeMask = 1,
        .VisibleNodeMask = 1,
    };
    const HRESULT allocated = device->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_SHARED, &buffer_desc, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(slot.buffer.GetAddressOf()));
    if (FAILED(allocated)) return {Status::D3D12_FAILED, "CreateCommittedResource", allocated};
    SharedHandle shared;
    const HRESULT exported = device->CreateSharedHandle(slot.buffer.Get(), nullptr, GENERIC_ALL, nullptr, &shared.handle);
    if (FAILED(exported)) return {Status::D3D12_FAILED, "CreateSharedHandle(buffer)", exported};
    const MemoryImport memory{
        .type = D3D12_RESOURCE_HANDLE,
        .win32 = {.handle = shared.handle},
        .size = allocation_bytes,
        .flags = DEDICATED_MEMORY,
    };
    if (const int result = cuda.import_memory(&slot.memory, &memory); result != 0) {
      return {Status::CUDA_FAILED, "cuImportExternalMemory", result};
    }
    const BufferMapping mapping{.size = buffer_desc.Width};
    if (const int result = cuda.map_buffer(&slot.pixels, slot.memory, &mapping); result != 0) {
      return {Status::CUDA_FAILED, "cuExternalMemoryGetMappedBuffer", result};
    }
    const auto& image = footprint.Footprint;
    if (const int result = vfx.init_image(
            &slot.image, image.Width, image.Height, static_cast<int>(image.RowPitch), reinterpret_cast<void*>(slot.pixels),
            pixel_format, component_type, image_layout, IMAGE_CUDA_MEMORY);
        result != 0) {
      return {Status::ABI_UNAVAILABLE, "NvCVImage_Init", result};
    }
    return {};
  }

  [[nodiscard]] Error FreeSlot(Slot& slot) noexcept {
    if (slot.completion != nullptr) {
      if (const int result = cuda.destroy_event(slot.completion); result != 0) {
        return {Status::CUDA_FAILED, "cuEventDestroy_v2", result};
      }
      slot.completion = nullptr;
    }
    if (slot.pixels != 0) {
      if (const int result = cuda.free_buffer(slot.pixels); result != 0) {
        return {Status::CUDA_FAILED, "cuMemFree_v2", result};
      }
      slot.pixels = 0;
    }
    if (slot.memory != nullptr) {
      if (const int result = cuda.destroy_memory(slot.memory); result != 0) {
        return {Status::CUDA_FAILED, "cuDestroyExternalMemory", result};
      }
      slot.memory = nullptr;
    }
    slot.buffer.Reset();
    slot.image = {};
    return {};
  }

  [[nodiscard]] Error Drain() noexcept {
    if (!stream_pending) return {};
    const int result = cuda.synchronize(stream);
    if (result != 0) return {Status::CUDA_FAILED, "cuStreamSynchronize", result};
    stream_pending = false;
    return {};
  }
};

}  // namespace internal

// Bind and submit on the SDK worker. A separate reader publishes completed
// exports in submission order while the pair still owns its input and output slots.
class Generator {
 public:
  Generator(const Generator&) = delete;
  Generator& operator=(const Generator&) = delete;
  ~Generator() {
    if (const auto error = Close(); !error.Ok()) {
      // Failed context teardown leaves its imports and code live through process exit.
      (void)resources_.release();
    }
  }

  [[nodiscard]] static std::unique_ptr<Generator> Create(const CreateInfo& info, Error* error = nullptr,
                                                         bool* attached_graphics = nullptr) {
    auto generator = std::unique_ptr<Generator>(new Generator());
    auto status = generator->Initialize(info);
    if (!status.Ok() && generator->resources_->graphics_context_queue != nullptr) {
      // No caller owns these images yet. Retry only after the first
      // context, its queue, and all SDK mappings have released ownership.
      if (const auto closed = generator->Close(); !closed.Ok()) {
        (void)generator->resources_.release();
        status = closed;
      } else {
        auto independent = info;
        independent.graphics_context_device = nullptr;
        generator.reset(new Generator());
        status = generator->Initialize(independent);
      }
    }
    if (error != nullptr) {
      *error = status;
    }
    if (attached_graphics != nullptr) {
      *attached_graphics = status.Ok() && generator->resources_->graphics_context_queue != nullptr;
    }
    if (!status.Ok()) return nullptr;
    return generator;
  }

 private:
  [[nodiscard]] Error Initialize(const CreateInfo& info) {
    using namespace internal;
    const auto fail = [](Error failure) { return failure; };
    if (info.device == nullptr || info.width == 0 || info.height == 0
        || info.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || info.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || info.model > 2 || (info.format != DXGI_FORMAT_R8G8B8A8_UNORM && info.format != DXGI_FORMAT_B8G8R8A8_UNORM
                              && info.format != DXGI_FORMAT_R10G10B10A2_UNORM)) {
      return fail({Status::INVALID_ARGUMENT, "CreateInfo"});
    }
    if (!info.sdk_root.is_absolute()) return fail({Status::SDK_NOT_INSTALLED, "SDK root"});
    if (info.device->GetNodeCount() != 1) return fail({Status::DEVICE_UNSUPPORTED, "D3D12 node count"});
    if (const HRESULT hr = info.device->GetDeviceRemovedReason(); FAILED(hr)) {
      return fail({Status::DEVICE_REMOVED, "GetDeviceRemovedReason", hr});
    }

    auto& resources = *resources_;
    resources.device = info.device;
    const auto root = info.sdk_root.lexically_normal();
    auto core_bin = root / L"bin";
    auto feature_bin = root / L"features" / L"nvvfxvideoframegeneration" / L"bin";
    std::error_code layout_error;
    if (!std::filesystem::is_regular_file(core_bin / L"NVVideoEffects.dll", layout_error)) {
      // NVIDIA's official nvidia-vfx wheel installs both parts in this directory.
      core_bin = root / L"nvvfx" / L"libs";
      feature_bin = core_bin;
    }
    const auto feature_path = feature_bin / L"nvVFXVideoFrameGeneration.dll";
    for (const auto& path : {core_bin / L"NVVideoEffects.dll", core_bin / L"NVCVImage.dll", feature_path}) {
      std::error_code file_error;
      if (!std::filesystem::is_regular_file(path, file_error)) {
        return fail({Status::SDK_NOT_INSTALLED, "Maxine Core or VFG feature", file_error.value()});
      }
    }

    Error bind_error{};
    const auto bind = [&]<typename Function>(HMODULE module, const char* symbol, Function* function) {
      const auto address = GetProcAddress(module, symbol);
      if (address == nullptr) {
        bind_error = {Status::ABI_UNAVAILABLE, symbol, GetLastError()};
        return false;
      }
      static_assert(sizeof(Function) == sizeof(address));
      *function = std::bit_cast<Function>(address);
      return true;
    };

    {
      Module version_module;
      version_module.handle = LoadLibraryExW(L"version.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (version_module.handle == nullptr) return fail({Status::SDK_LOAD_FAILED, "version.dll", GetLastError()});
      decltype(&GetFileVersionInfoSizeW) version_size = nullptr;
      decltype(&GetFileVersionInfoW) read_version = nullptr;
      decltype(&VerQueryValueW) query_version = nullptr;
      if (!bind(version_module.handle, "GetFileVersionInfoSizeW", &version_size)
          || !bind(version_module.handle, "GetFileVersionInfoW", &read_version)
          || !bind(version_module.handle, "VerQueryValueW", &query_version)) {
        return fail(bind_error);
      }
      DWORD ignored_handle = 0;
      const DWORD size = version_size(feature_path.c_str(), &ignored_handle);
      // The signed feature in the official 1.3.0.0 wheel has no PE version
      // resource. Core reports its exact ABI version through NvVFX_GetVersion.
      if (size != 0) {
        std::vector<std::byte> version(size);
        if (!read_version(feature_path.c_str(), 0, size, version.data())) {
          return fail({Status::SDK_VERSION_MISMATCH, "VFG feature FileVersion", GetLastError()});
        }
        void* fixed_info = nullptr;
        UINT fixed_size = 0;
        if (!query_version(version.data(), L"\\", &fixed_info, &fixed_size)
            || fixed_info == nullptr || fixed_size < sizeof(VS_FIXEDFILEINFO)) {
          return fail({Status::SDK_VERSION_MISMATCH, "VFG feature FileVersion"});
        }
        const auto& fixed = *static_cast<const VS_FIXEDFILEINFO*>(fixed_info);
        if (fixed.dwSignature != 0xFEEF04BD || fixed.dwFileVersionMS != MAKELONG(3, 1) || fixed.dwFileVersionLS != 0) {
          return fail({Status::SDK_VERSION_MISMATCH, "VFG feature FileVersion"});
        }
      }
    }
    std::wstring system_directory(32768, L'\0');
    const auto system_path_length = GetSystemDirectoryW(system_directory.data(), static_cast<UINT>(system_directory.size()));
    if (system_path_length == 0 || system_path_length >= system_directory.size()) {
      return fail({Status::DEVICE_UNSUPPORTED, "GetSystemDirectoryW", GetLastError()});
    }
    system_directory.resize(system_path_length);
    const auto driver_path = std::filesystem::path(system_directory) / L"nvcuda.dll";
    if (const DWORD status = LoadExactModule(driver_path, &resources.driver_module); status != ERROR_SUCCESS) {
      return fail({Status::DEVICE_UNSUPPORTED, "nvcuda.dll", status});
    }
    const auto driver = resources.driver_module.handle;
    auto& cuda = resources.cuda;
    if (!bind(driver, "cuInit", &cuda.init)
        || !bind(driver, "cuDeviceGetCount", &cuda.device_count)
        || !bind(driver, "cuDeviceGet", &cuda.device_get)
        || !bind(driver, "cuDeviceGetLuid", &cuda.device_luid)
        || !bind(driver, "cuDeviceGetAttribute", &cuda.device_attribute)
        || !bind(driver, "cuCtxCreate_v2", &cuda.create_context)
        || !bind(driver, "cuCtxDestroy_v2", &cuda.destroy_context)
        || !bind(driver, "cuCtxPushCurrent_v2", &cuda.push_context)
        || !bind(driver, "cuCtxPopCurrent_v2", &cuda.pop_context)
        || !bind(driver, "cuStreamCreate", &cuda.create_stream)
        || !bind(driver, "cuStreamDestroy_v2", &cuda.destroy_stream)
        || !bind(driver, "cuStreamSynchronize", &cuda.synchronize)
        || !bind(driver, "cuEventCreate", &cuda.create_event)
        || !bind(driver, "cuEventRecord", &cuda.record_event)
        || !bind(driver, "cuEventSynchronize", &cuda.synchronize_event)
        || !bind(driver, "cuEventDestroy_v2", &cuda.destroy_event)
        || !bind(driver, "cuImportExternalMemory", &cuda.import_memory)
        || !bind(driver, "cuExternalMemoryGetMappedBuffer", &cuda.map_buffer)
        || !bind(driver, "cuMemFree_v2", &cuda.free_buffer)
        || !bind(driver, "cuDestroyExternalMemory", &cuda.destroy_memory)
        || !bind(driver, "cuImportExternalSemaphore", &cuda.import_fence)
        || !bind(driver, "cuDestroyExternalSemaphore", &cuda.destroy_fence)
        || !bind(driver, "cuWaitExternalSemaphoresAsync", &cuda.wait)
        || !bind(driver, "cuSignalExternalSemaphoresAsync", &cuda.signal)) {
      return fail(bind_error);
    }
    // The direct-output path also works without this optional export.
    (void)bind(driver, "cuMemcpyDtoDAsync_v2", &cuda.copy_device_to_device);
    if (const int result = cuda.init(0); result != 0) return fail({Status::CUDA_FAILED, "cuInit", result});
    int device_count = 0;
    if (const int result = cuda.device_count(&device_count); result != 0) {
      return fail({Status::CUDA_FAILED, "cuDeviceGetCount", result});
    }
    const LUID luid = info.device->GetAdapterLuid();
    int cuda_device = -1;
    for (int ordinal = 0; ordinal < device_count; ++ordinal) {
      int device = 0;
      if (const int result = cuda.device_get(&device, ordinal); result != 0) {
        return fail({Status::CUDA_FAILED, "cuDeviceGet", result});
      }
      std::array<char, sizeof(LUID)> cuda_luid{};
      unsigned int nodes = 0;
      const int result = cuda.device_luid(cuda_luid.data(), &nodes, device);
      if (result == 0 && nodes == 1 && std::memcmp(cuda_luid.data(), &luid, sizeof(luid)) == 0) {
        cuda_device = device;
        break;
      }
    }
    if (cuda_device == -1) return fail({Status::DEVICE_UNSUPPORTED, "CUDA/D3D12 adapter LUID or node"});
    int major = 0;
    int minor = 0;
    if (const int result = cuda.device_attribute(&major, COMPUTE_CAPABILITY_MAJOR, cuda_device); result != 0) {
      return fail({Status::CUDA_FAILED, "cuDeviceGetAttribute(compute major)", result});
    }
    if (const int result = cuda.device_attribute(&minor, COMPUTE_CAPABILITY_MINOR, cuda_device); result != 0) {
      return fail({Status::CUDA_FAILED, "cuDeviceGetAttribute(compute minor)", result});
    }
    if (!((major == 8 && minor == 9) || major == 10 || major == 12)) {
      return fail({Status::DEVICE_UNSUPPORTED, "CUDA compute capability", major * 10 + minor});
    }

    // Preload the SDK's cross-directory dependencies by absolute path. The
    // pinned packages resolve any remaining local dependencies beside their DLLs.
    const auto load_dependency = [&](const wchar_t* filename, const char* operation, Module* module) -> Error {
      for (const auto* directory : {&core_bin, &feature_bin}) {
        const auto path = *directory / filename;
        std::error_code file_error;
        if (!std::filesystem::is_regular_file(path, file_error)) continue;
        const DWORD status = LoadExactModule(path, module);
        if (status != ERROR_SUCCESS) return {Status::SDK_LOAD_FAILED, operation, status};
        return {};
      }
      if (GetModuleHandleW(filename) != nullptr) return {Status::SDK_LOAD_FAILED, operation, ERROR_ALREADY_EXISTS};
      return {};
    };
    if (auto result = load_dependency(L"cudart64_12.dll", "cudart64_12.dll", &resources.cudart_module); !result.Ok()) {
      return fail(result);
    }
    if (auto result = load_dependency(L"nvngxruntime.dll", "nvngxruntime.dll", &resources.ngx_module); !result.Ok()) {
      return fail(result);
    }
    if (const DWORD status = LoadExactModule(core_bin / L"NVCVImage.dll", &resources.image_module); status != ERROR_SUCCESS) {
      return fail({Status::SDK_LOAD_FAILED, "NVCVImage.dll", status});
    }
    if (const DWORD status = LoadExactModule(core_bin / L"NVVideoEffects.dll", &resources.core_module); status != ERROR_SUCCESS) {
      return fail({Status::SDK_LOAD_FAILED, "NVVideoEffects.dll", status});
    }
    if (const DWORD status = LoadExactModule(feature_path, &resources.feature_module); status != ERROR_SUCCESS) {
      return fail({Status::SDK_LOAD_FAILED, "nvVFXVideoFrameGeneration.dll", status});
    }
    auto& vfx = resources.vfx;
    const auto core_module = resources.core_module.handle;
    const auto image_module = resources.image_module.handle;
    if (!bind(core_module, "NvVFX_GetVersion", &vfx.get_version)
        || !bind(core_module, "NvVFX_CreateEffect", &vfx.create)
        || !bind(core_module, "NvVFX_DestroyEffect", &vfx.destroy)
        || !bind(core_module, "NvVFX_SetCudaStream", &vfx.set_stream)
        || !bind(core_module, "NvVFX_SetU32", &vfx.set_u32)
        || !bind(core_module, "NvVFX_SetImage", &vfx.set_image)
        || !bind(core_module, "NvVFX_Load", &vfx.load)
        || !bind(core_module, "NvVFX_Run", &vfx.run)
        || !bind(image_module, "NvCVImage_FromD3DFormat", &vfx.from_dxgi_format)
        || !bind(image_module, "NvCVImage_Init", &vfx.init_image)) {
      return fail(bind_error);
    }
    unsigned int sdk_version = 0;
    if (const int result = vfx.get_version(&sdk_version); result != 0) {
      return fail({Status::SDK_LOAD_FAILED, "NvVFX_GetVersion", result});
    }
    if (sdk_version != VFX_VERSION) return fail({Status::SDK_VERSION_MISMATCH, "NvVFX_GetVersion", sdk_version});

    if (info.graphics_context_device != nullptr && info.graphics_context_device->GetNodeCount() == 1) {
      const auto graphics_luid = info.graphics_context_device->GetAdapterLuid();
      int supported = 0;
      if (std::memcmp(&luid, &graphics_luid, sizeof(luid)) == 0
          && cuda.device_attribute(&supported, D3D12_CIG_SUPPORTED, cuda_device) == 0 && supported != 0
          && bind(driver, "cuCtxCreate_v4", &cuda.create_graphics_context)
          && bind(driver, "cuCtxGetLimit", &cuda.context_limit)) {
        // Share the D3D12 hardware scheduler, not the game's graphics command
        // order. CUDA retains its own private context and imported fences.
        const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                           .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL};
        ComPtr<ID3D12CommandQueue> queue;
        if (SUCCEEDED(info.graphics_context_device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)))) {
          GraphicsContextShare share{.type = CIG_D3D12_COMMAND_QUEUE, .queue = queue.Get()};
          GraphicsContextParams params{.affinity = nullptr, .affinity_count = 0, .graphics = &share};
          CudaContext context = nullptr;
          if (cuda.create_graphics_context(&context, &params, BLOCKING_CONTEXT_SYNC, cuda_device) == 0 && context != nullptr) {
            resources.context = context;
            resources.graphics_context_queue = std::move(queue);
          }
        }
      }
    }
    if (resources.context == nullptr) {
      // Keep cleanup and launch faults away from users of the primary context.
      if (const int result = cuda.create_context(&resources.context, BLOCKING_CONTEXT_SYNC, cuda_device); result != 0) {
        return fail({Status::CUDA_FAILED, "cuCtxCreate_v2", result});
      }
    }
    CudaContext created = nullptr;
    if (const int result = cuda.pop_context(&created); result != 0) {
      return fail({Status::CUDA_FAILED, "cuCtxPopCurrent_v2", result});
    }
    CurrentContext current(cuda, resources.context);
    if (current.status != 0) return fail({Status::CUDA_FAILED, "cuCtxPushCurrent_v2", current.status});
    if (resources.graphics_context_queue != nullptr) {
      std::size_t enabled = 0;
      const auto result = cuda.context_limit(&enabled, CIG_ENABLED);
      if (result != 0 || enabled == 0) {
        return fail({Status::CUDA_FAILED, "cuCtxGetLimit(CIG_ENABLED)", result != 0 ? result : CUDA_NOT_SUPPORTED});
      }
    }
    if (const int result = cuda.create_stream(&resources.stream, NON_BLOCKING_STREAM); result != 0) {
      return fail({Status::CUDA_FAILED, "cuStreamCreate", result});
    }

    const auto import_fence = [&](ComPtr<ID3D12Fence>* fence, CudaSemaphore* semaphore) -> Error {
      if (const HRESULT hr = info.device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence->GetAddressOf())); FAILED(hr)) {
        return {Status::D3D12_FAILED, "CreateFence", hr};
      }
      SharedHandle shared;
      if (const HRESULT hr = info.device->CreateSharedHandle(fence->Get(), nullptr, GENERIC_ALL, nullptr, &shared.handle); FAILED(hr)) {
        return {Status::D3D12_FAILED, "CreateSharedHandle(fence)", hr};
      }
      const FenceImport desc{.type = D3D12_FENCE_HANDLE, .win32 = {.handle = shared.handle}};
      if (const int result = cuda.import_fence(semaphore, &desc); result != 0) {
        return {Status::CUDA_FAILED, "cuImportExternalSemaphore", result};
      }
      return {};
    };
    if (auto result = import_fence(&resources.input_fence, &resources.input_semaphore); !result.Ok()) return fail(result);
    if (auto result = import_fence(&resources.output_fence, &resources.output_semaphore); !result.Ok()) return fail(result);

    if (info.format == DXGI_FORMAT_R10G10B10A2_UNORM) {
      // The 1.3.0.0 DXGI helper omits the packed format accepted by NvCVImage_Init.
      resources.pixel_format = IMAGE_RGB10A2;
      resources.component_type = IMAGE_PACKED_32;
      resources.image_layout = IMAGE_INTERLEAVED;
    } else if (const int result = vfx.from_dxgi_format(
            info.format, &resources.pixel_format, &resources.component_type, &resources.image_layout); result != 0) {
      return fail({Status::ABI_UNAVAILABLE, "NvCVImage_FromD3DFormat", result});
    }
    const D3D12_RESOURCE_DESC texture_desc{
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = info.width,
        .Height = info.height,
        .DepthOrArraySize = 1,
        .MipLevels = 1,
        .Format = info.format,
        .SampleDesc = {.Count = 1},
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
    };
    uint64_t copy_bytes = 0;
    info.device->GetCopyableFootprints(&texture_desc, 0, 1, 0, &resources.footprint, nullptr, nullptr, &copy_bytes);
    const auto pitch = resources.footprint.Footprint.RowPitch;
    if (copy_bytes == UINT64_MAX || copy_bytes == 0 || resources.footprint.Offset != 0 || pitch == 0) {
      return fail({Status::D3D12_FAILED, "GetCopyableFootprints"});
    }
    // NVIDIA receives full pitch even for the final row, which may be only
    // partially covered by the D3D12 copy footprint's total byte count.
    const uint64_t buffer_bytes = static_cast<uint64_t>(pitch) * info.height;
    resources.buffer_desc = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = buffer_bytes,
        .Height = 1,
        .DepthOrArraySize = 1,
        .MipLevels = 1,
        .SampleDesc = {.Count = 1},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    };
    const auto allocation = info.device->GetResourceAllocationInfo(0, 1, &resources.buffer_desc);
    if (allocation.SizeInBytes == UINT64_MAX || allocation.SizeInBytes < buffer_bytes) {
      return fail({Status::D3D12_FAILED, "GetResourceAllocationInfo"});
    }
    resources.allocation_bytes = allocation.SizeInBytes;
    for (auto& slot : resources.inputs) {
      if (const auto allocated = resources.AllocateSlot(slot); !allocated.Ok()) return fail(allocated);
    }

    if (const int result = vfx.create("VideoFrameGeneration", &resources.effect); result != 0) {
      return fail({Status::MODEL_LOAD_FAILED, "NvVFX_CreateEffect", result});
    }
    if (const int result = vfx.set_stream(resources.effect, "CudaStream", resources.stream); result != 0) {
      return fail({Status::MODEL_LOAD_FAILED, "NvVFX_SetCudaStream", result});
    }
    for (const auto& [selector, value] : std::array{
             std::pair{"InputWidth", info.width}, std::pair{"InputHeight", info.height}, std::pair{"Mode", info.model}}) {
      if (const int result = vfx.set_u32(resources.effect, selector, value); result != 0) {
        return fail({Status::MODEL_LOAD_FAILED, selector, result});
      }
    }
    resources.stream_pending = true;
    if (const int result = vfx.load(resources.effect); result != 0) {
      return fail({Status::MODEL_LOAD_FAILED, "NvVFX_Load", result});
    }
    if (auto result = resources.Drain(); !result.Ok()) return fail(result);
    return {};
  }

 public:
  [[nodiscard]] SlotView InputSlot(uint32_t slot) const noexcept {
    if (!resources_ || slot >= INPUT_SLOT_COUNT) return {};
    return {resources_->inputs[slot].buffer.Get(), resources_->footprint};
  }

  [[nodiscard]] SlotView OutputSlot(uint32_t slot) const noexcept {
    if (!resources_ || slot >= OUTPUT_SLOT_COUNT || resources_->outputs[slot].pixels == 0) return {};
    return {resources_->outputs[slot].buffer.Get(), resources_->footprint};
  }

  [[nodiscard]] ID3D12Fence* InputFence() const noexcept {
    return (resources_ ? resources_->input_fence.Get() : nullptr);
  }

  [[nodiscard]] ID3D12Fence* OutputFence() const noexcept {
    return (resources_ ? resources_->output_fence.Get() : nullptr);
  }

  // The caller has queued an ordered D3D signal covering both input copies
  // in COMMON. The CUDA stream waits on that signal before running the effect.
  // The caller holds both inputs through EndPair and reserves each output
  // through the actual D3D display read. For multiple phases, the caller
  // reserves last_output_slot for this pair from BindPair through EndPair
  // and uses it as the destination of the final phase.
  [[nodiscard]] Error BindPair(
      uint32_t previous, uint32_t current, uint64_t input_fence_value, uint32_t multiplier,
      std::optional<uint32_t> last_output_slot = std::nullopt) noexcept {
    using namespace internal;
    if (!resources_ || GetCurrentThreadId() != worker_ || multiplier_ != 0) {
      return {Status::INVALID_STATE, "BindPair"};
    }
    if (!failure_.Ok()) return failure_;
    if (previous >= INPUT_SLOT_COUNT || current >= INPUT_SLOT_COUNT || previous == current
        || multiplier < MIN_MULTIPLIER || multiplier > MAX_MULTIPLIER
        || input_fence_value == 0 || input_fence_value == REMOVED_FENCE_VALUE
        || (last_output_slot && *last_output_slot >= OUTPUT_SLOT_COUNT)) {
      return {Status::INVALID_ARGUMENT, "BindPair"};
    }
    auto& resources = *resources_;
    const auto completed = resources.input_fence->GetCompletedValue();
    if (completed == REMOVED_FENCE_VALUE) {
      failure_ = {Status::DEVICE_REMOVED, "InputFence", resources.device->GetDeviceRemovedReason()};
      return failure_;
    }
    CurrentContext context(resources.cuda, resources.context);
    if (context.status != 0) {
      failure_ = {Status::CUDA_FAILED, "cuCtxPushCurrent_v2", context.status};
      return failure_;
    }
    const auto prepare = [&]() -> Error {
      resources.stream_pending = true;
      const FenceWait wait{.value = input_fence_value};
      if (const int result = resources.cuda.wait(&resources.input_semaphore, &wait, 1, resources.stream); result != 0) {
        return {Status::CUDA_FAILED, "cuWaitExternalSemaphoresAsync", result};
      }
      auto& api = resources.vfx;
      const auto effect = resources.effect;
      if (const int result = api.set_u32(effect, "FrameMultiplier", multiplier); result != 0) {
        return {Status::EVALUATION_FAILED, "FrameMultiplier", result};
      }
      if (const int result = api.set_image(effect, "SrcImage0", &resources.inputs[previous].image); result != 0) {
        return {Status::EVALUATION_FAILED, "SrcImage0", result};
      }
      if (const int result = api.set_image(effect, "SrcImage1", &resources.inputs[current].image); result != 0) {
        return {Status::EVALUATION_FAILED, "SrcImage1", result};
      }
      return {};
    };
    // The pair retains its lease even when setup fails after the CUDA wait.
    multiplier_ = multiplier;
    failure_ = prepare();
    if (failure_.Ok()) {
      last_output_slot_ = (multiplier > MIN_MULTIPLIER ? last_output_slot : std::nullopt);
    } else if (resources.Drain().Ok()) {
      multiplier_ = 0;
    }
    return failure_;
  }

  [[nodiscard]] PhaseSubmission SubmitPhase(uint32_t phase) noexcept {
    return SubmitPhase(phase, phase - 1);
  }

  // Calls are ordered on one effect and stream. Each submitted phase keeps
  // its own output and completion event, even when the SDK reuses a destination.
  [[nodiscard]] PhaseSubmission SubmitPhase(
      uint32_t phase, uint32_t output_slot, [[maybe_unused]] const RunTraceContext* trace = nullptr) noexcept {
    using namespace internal;
    if (!resources_ || GetCurrentThreadId() != worker_ || multiplier_ == 0) {
      return {.error = {Status::INVALID_STATE, "SubmitPhase"}};
    }
    if (!failure_.Ok()) return {.error = failure_};
    if (phase <= last_phase_ || phase >= multiplier_ || output_slot >= OUTPUT_SLOT_COUNT
        || (used_outputs_ & (1u << output_slot)) != 0) {
      return {.error = {Status::INVALID_ARGUMENT, "SubmitPhase"}};
    }
    if (last_output_slot_ && ((*last_output_slot_ == output_slot) != (phase == multiplier_ - 1))) {
      return {.error = {Status::INVALID_ARGUMENT, "SubmitPhase last output slot"}};
    }
    if (next_output_value_ == REMOVED_FENCE_VALUE) return {.error = {Status::INVALID_STATE, "OutputFence value"}};

    auto& resources = *resources_;
    CurrentContext context(resources.cuda, resources.context);
    if (context.status != 0) {
      failure_ = {Status::CUDA_FAILED, "cuCtxPushCurrent_v2", context.status};
      return {.error = failure_};
    }
    // Allocate phases on first use so a low multiplier keeps its smaller GPU working set.
    const auto ensure_allocated = [&](Slot* slot) -> Error {
      if (slot->buffer != nullptr) return {};
      if (const auto allocated = resources.AllocateSlot(*slot); !allocated.Ok()) {
        if (const auto released = resources.FreeSlot(*slot); !released.Ok()) {
          failure_ = released;
          return released;
        }
        return {Status::OUTPUT_ALLOCATION_FAILED, allocated.operation, allocated.native_code};
      }
      return {};
    };
    auto& output = resources.outputs[output_slot];
    if (const auto error = ensure_allocated(&output); !error.Ok()) return {.error = error};
    if (last_phase_ == 0 && last_output_slot_ && resources.cuda.copy_device_to_device != nullptr) {
      // Give the current phase first claim on memory. If the reserved slot
      // cannot be allocated, keep direct outputs for the rest of this pair.
      auto& work = resources.outputs[*last_output_slot_];
      if (const auto error = ensure_allocated(&work); error.Ok()) {
        work_output_ = &work;
      } else if (!failure_.Ok()) {
        return {.error = error};
      }
    }
    if (output.completion == nullptr) {
      const int result = resources.cuda.create_event(&output.completion, BLOCKING_EVENT_SYNC | DISABLE_EVENT_TIMING);
      if (result != 0) {
        failure_ = {Status::CUDA_FAILED, "cuEventCreate", result};
        return {.error = failure_};
      }
    }
    const auto output_value = next_output_value_++;
    const auto submit = [&]() -> Error {
      resources.stream_pending = true;
      // The pipelined caller may submit before the verifier reaches this event.
      // The direct fallback must retire the preceding Run before rebinding Dst.
      if (last_direct_output_completion_ != nullptr) {
        if (const int result = resources.cuda.synchronize_event(last_direct_output_completion_); result != 0) {
          return {Status::CUDA_FAILED, "cuEventSynchronize(previous VFG output)", result};
        }
      }
      const auto effect = resources.effect;
      auto& api = resources.vfx;
      if (const int result = api.set_u32(effect, "FrameIndex", phase); result != 0) {
        return {Status::EVALUATION_FAILED, "FrameIndex", result};
      }
      auto& sdk_output = (work_output_ != nullptr ? *work_output_ : output);
      if (work_output_ == nullptr || last_phase_ == 0) {
        if (const int result = api.set_image(effect, "DstImage0", &sdk_output.image); result != 0) {
          return {Status::EVALUATION_FAILED, "DstImage0", result};
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto run_begin = (trace != nullptr ? xefg_stage_timing::Qpc() : 0);
#endif
      const int run_result = api.run(effect, 1);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace != nullptr) {
        const auto run_end = xefg_stage_timing::Qpc();
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgSdkRun", TraceLoggingLevel(5),
            TraceLoggingUInt64(trace->physical_swapchain, "PhysicalSwapChain"),
            TraceLoggingUInt64(trace->model_generation, "ModelGeneration"),
            TraceLoggingUInt64(trace->source_epoch, "SourceEpoch"),
            TraceLoggingUInt64(trace->reference_sequence, "ReferenceSequence"),
            TraceLoggingUInt64(trace->reference_color_version, "ReferenceColorVersion"),
            TraceLoggingUInt64(trace->source_sequence, "SourceSequence"),
            TraceLoggingUInt64(trace->color_version, "ColorVersion"),
            TraceLoggingBool(resources.graphics_context_queue != nullptr, "CudaGraphicsContext"),
            TraceLoggingUInt32(phase, "Phase"), TraceLoggingUInt64(run_begin, "RunBeginQpc"),
            TraceLoggingUInt64(run_end, "RunEndQpc"), TraceLoggingInt32(run_result, "SdkResult"));
      }
#endif
      if (run_result != 0) {
        // A generic SDK error may be local to this pair. Explicit SDK/CUDA
        // failures retain their status until the instance is retired.
        retryable_run_failure_ = (run_result == NVCV_ERR_GENERAL);
        return {Status::EVALUATION_FAILED, "NvVFX_Run", run_result};
      }
      // Preserve this phase before the next Run can overwrite the work slot.
      if (&sdk_output != &output) {
        if (const int result = resources.cuda.copy_device_to_device(
                output.pixels, sdk_output.pixels, static_cast<std::size_t>(resources.buffer_desc.Width), resources.stream);
            result != 0) {
          return {Status::CUDA_FAILED, "cuMemcpyDtoDAsync_v2", result};
        }
      }
      const FenceSignal signal{.value = output_value};
      if (const int result = resources.cuda.signal(&resources.output_semaphore, &signal, 1, resources.stream); result != 0) {
        return {Status::CUDA_FAILED, "cuSignalExternalSemaphoresAsync", result};
      }
      if (const int result = resources.cuda.record_event(output.completion, resources.stream); result != 0) {
        return {Status::CUDA_FAILED, "cuEventRecord", result};
      }
      return {};
    };
    failure_ = submit();
    if (retryable_run_failure_) {
      // CUDA can report an asynchronous failure when popping the context.
      if (const int result = context.Pop(); result != 0) {
        retryable_run_failure_ = false;
        failure_ = {Status::CUDA_FAILED, "cuCtxPopCurrent_v2", result};
      }
    }
    if (!failure_.Ok()) return {.error = failure_};

    last_phase_ = phase;
    used_outputs_ |= 1u << output_slot;
    if (last_output_slot_ && work_output_ == nullptr) {
      last_direct_output_completion_ = output.completion;
    }
    return {.phase = phase, .output_slot = output_slot, .submitted_value = output_value};
  }

  // The slot event follows the final CUDA write and the exported fence signal.
  // Only the publication worker waits here. The SDK can submit the next phase.
  [[nodiscard]] Error WaitForPhaseExport(const PhaseSubmission& submission,
                                       std::chrono::steady_clock::time_point* cuda_complete = nullptr,
                                       [[maybe_unused]] uint64_t* observed_qpc = nullptr) noexcept {
    using namespace internal;
    if (!resources_ || !submission || submission.output_slot >= OUTPUT_SLOT_COUNT) {
      return {Status::INVALID_STATE, "WaitForPhaseExport"};
    }
    auto& resources = *resources_;
    {
      CurrentContext context(resources.cuda, resources.context);
      if (context.status != 0) {
        return {Status::CUDA_FAILED, "cuCtxPushCurrent_v2", context.status};
      }
      if (const int result = resources.cuda.synchronize_event(resources.outputs[submission.output_slot].completion);
          result != 0) {
        return {Status::CUDA_FAILED, "cuEventSynchronize", result};
      }
      if (cuda_complete != nullptr) {
        *cuda_complete = std::chrono::steady_clock::now();
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (observed_qpc != nullptr) *observed_qpc = xefg_stage_timing::Qpc();
#endif
      if (const int result = context.Pop(); result != 0) {
        return {Status::CUDA_FAILED, "cuCtxPopCurrent_v2", result};
      }
    }
    auto completed = resources.output_fence->GetCompletedValue();
    if (completed < submission.submitted_value) {
      // CUDA completion makes this signal safe to wait for. D3D12 can
      // observe it slightly later than the CUDA event on the same stream.
      const auto hr = resources.output_fence->SetEventOnCompletion(submission.submitted_value, nullptr);
      completed = resources.output_fence->GetCompletedValue();
      if (FAILED(hr)) {
        const auto removed = resources.device->GetDeviceRemovedReason();
        if (FAILED(removed)) return {Status::DEVICE_REMOVED, "OutputFence", removed};
        // Registration can fail independently of CUDA and the shared fence.
        // A reached value still certifies this slot. Otherwise skip only it.
        if (completed < submission.submitted_value) {
          return {Status::OUTPUT_NOT_READY, "OutputFence::SetEventOnCompletion", hr};
        }
      }
    }
    if (completed == REMOVED_FENCE_VALUE) {
      const auto removed = resources.device->GetDeviceRemovedReason();
      return {Status::DEVICE_REMOVED, "OutputFence", FAILED(removed) ? removed : DXGI_ERROR_DEVICE_REMOVED};
    }
    if (completed < submission.submitted_value) return {Status::OUTPUT_NOT_READY, "OutputFence"};
    return {};
  }

  [[nodiscard]] PhaseResult GeneratePhase(uint32_t phase) noexcept {
    return GeneratePhase(phase, phase - 1);
  }

  [[nodiscard]] PhaseResult GeneratePhase(uint32_t phase, uint32_t output_slot) noexcept {
    const auto submission = SubmitPhase(phase, output_slot);
    if (!submission) return {.error = submission.error};
    if (const auto error = WaitForPhaseExport(submission); !error.Ok()) return {.error = error};
    return {.output_slot = submission.output_slot, .ready_value = submission.submitted_value};
  }

  // A successful return retires the GPU reads for this pair. The window
  // owns any outstanding display reads. The optional flag reports when a
  // failed Run has been cleared and the caller may attempt a fresh BindPair.
  [[nodiscard]] Error EndPair(bool* can_retry_evaluation = nullptr, Error export_error = {}) noexcept {
    if (can_retry_evaluation != nullptr) {
      *can_retry_evaluation = false;
    }
    if (!resources_ || GetCurrentThreadId() != worker_) return {Status::INVALID_STATE, "EndPair"};
    auto& resources = *resources_;
    if (failure_.status == Status::DEVICE_REMOVED) return failure_;
    if (!failure_.Ok() || !export_error.Ok()) {
      const auto removed = resources.device->GetDeviceRemovedReason();
      if (FAILED(removed)) {
        failure_ = {Status::DEVICE_REMOVED, "GetDeviceRemovedReason", removed};
        return failure_;
      }
    }
    Error cuda_retired;
    if (resources.stream_pending) {
      internal::CurrentContext context(resources.cuda, resources.context);
      if (context.status == 0) {
        cuda_retired = resources.Drain();
        if (const int result = context.Pop(); result != 0 && cuda_retired.Ok()) {
          cuda_retired = {Status::CUDA_FAILED, "cuCtxPopCurrent_v2", result};
        }
      } else {
        cuda_retired = {Status::CUDA_FAILED, "cuCtxPushCurrent_v2", context.status};
      }
    }
    if (!failure_.Ok() || !cuda_retired.Ok()) {
      if (const auto removed = resources.device->GetDeviceRemovedReason(); FAILED(removed)) {
        failure_ = {Status::DEVICE_REMOVED, "GetDeviceRemovedReason", removed};
        return failure_;
      }
    }
    if (!cuda_retired.Ok()) {
      failure_ = cuda_retired;
      return failure_;
    }
    multiplier_ = 0;
    last_phase_ = 0;
    used_outputs_ = 0;
    last_output_slot_.reset();
    work_output_ = nullptr;
    last_direct_output_completion_ = nullptr;
    if (retryable_run_failure_ && failure_.status == Status::EVALUATION_FAILED) {
      failure_ = {};
      if (can_retry_evaluation != nullptr) {
        *can_retry_evaluation = true;
      }
    }
    retryable_run_failure_ = false;
    return {};
  }

  // Call after the window has retired all D3D reads and writes for these slots.
  [[nodiscard]] Error Close() noexcept {
    using namespace internal;
    if (!resources_) return {};
    if (GetCurrentThreadId() != worker_) return {Status::INVALID_STATE, "Close"};
    auto& resources = *resources_;
    if (resources.context != nullptr) {
      const bool device_removed = FAILED(resources.device->GetDeviceRemovedReason());
      {
        CurrentContext context(resources.cuda, resources.context);
        if (context.status != 0 && !device_removed) {
          return {Status::CUDA_FAILED, "cuCtxPushCurrent_v2", context.status};
        }
        if (context.status == 0) {
          if (!device_removed) {
            if (auto result = resources.Drain(); !result.Ok()) return result;
          }
          if (resources.effect != nullptr) {
            resources.vfx.destroy(resources.effect);
            resources.effect = nullptr;
          }
          // Device loss can invalidate CUDA mappings before explicit cleanup.
          if (!device_removed) {
            for (auto& slot : resources.outputs) (void)resources.FreeSlot(slot);
            for (auto& slot : resources.inputs) (void)resources.FreeSlot(slot);
            for (auto* semaphore : {&resources.output_semaphore, &resources.input_semaphore}) {
              if (*semaphore != nullptr && resources.cuda.destroy_fence(*semaphore) == 0) {
                *semaphore = nullptr;
              }
            }
            if (resources.stream != nullptr && resources.cuda.destroy_stream(resources.stream) == 0) {
              resources.stream = nullptr;
            }
          }
        }
      }
      const int result = resources.cuda.destroy_context(resources.context);
      if (result != 0 && result != CUDA_CONTEXT_IS_DESTROYED && !device_removed) {
        failure_ = {Status::CUDA_FAILED, "cuCtxDestroy_v2", result};
        return failure_;
      }
    }
    resources_.reset();
    return {};
  }

 private:
  Generator() : resources_(std::make_unique<internal::Resources>()) {}

  std::unique_ptr<internal::Resources> resources_;
  DWORD worker_ = GetCurrentThreadId();
  Error failure_{};
  bool retryable_run_failure_ = false;
  uint64_t next_output_value_ = 1;
  uint32_t multiplier_ = 0;
  uint32_t last_phase_ = 0;
  uint32_t used_outputs_ = 0;
  std::optional<uint32_t> last_output_slot_;
  internal::Slot* work_output_ = nullptr;
  internal::CudaEvent last_direct_output_completion_ = nullptr;
};

}  // namespace renodx::addons::dlss5::temporal_backend::vfg
