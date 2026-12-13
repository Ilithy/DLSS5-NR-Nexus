/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <dxgiformat.h>

#include <cstddef>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::vfg::internal {

// Windows x64 subset of the CUDA driver ABI. These are the versioned layouts
// used by the D3D12 resource and fence imports, including their reserved storage.
// https://docs.nvidia.com/cuda/cuda-driver-api/cuda_driver_api/cuda_8h_source.html
static_assert(sizeof(void*) == 8);
using CudaContext = struct CudaContextHandle*;
using CudaStream = struct CudaStreamHandle*;
using CudaEvent = struct CudaEventHandle*;
using CudaMemory = struct CudaMemoryHandle*;
using CudaSemaphore = struct CudaSemaphoreHandle*;
using CudaPointer = unsigned long long;

inline constexpr int D3D12_RESOURCE_HANDLE = 5;
inline constexpr int D3D12_FENCE_HANDLE = 4;
inline constexpr unsigned int DEDICATED_MEMORY = 1;
inline constexpr unsigned int BLOCKING_CONTEXT_SYNC = 4;
inline constexpr unsigned int NON_BLOCKING_STREAM = 1;
inline constexpr unsigned int BLOCKING_EVENT_SYNC = 1;
inline constexpr unsigned int DISABLE_EVENT_TIMING = 2;
inline constexpr int COMPUTE_CAPABILITY_MAJOR = 75;
inline constexpr int COMPUTE_CAPABILITY_MINOR = 76;
inline constexpr int D3D12_CIG_SUPPORTED = 135;
inline constexpr int CIG_D3D12_COMMAND_QUEUE = 1;
inline constexpr int CIG_ENABLED = 8;
inline constexpr int CUDA_CONTEXT_IS_DESTROYED = 709;
inline constexpr int CUDA_NOT_SUPPORTED = 801;

struct GraphicsContextShare {
  int type;
  void* queue;
};

struct GraphicsContextParams {
  void* affinity;
  int affinity_count;
  GraphicsContextShare* graphics;
};

static_assert(sizeof(GraphicsContextShare) == 16 && offsetof(GraphicsContextShare, queue) == 8);
static_assert(sizeof(GraphicsContextParams) == 24 && offsetof(GraphicsContextParams, graphics) == 16);

struct Win32Import {
  HANDLE handle;
  const void* name;
};

struct MemoryImport {
  int type;
  Win32Import win32;
  unsigned long long size;
  unsigned int flags;
  unsigned int reserved[16];
};

struct BufferMapping {
  unsigned long long offset;
  unsigned long long size;
  unsigned int flags;
  unsigned int reserved[16];
};

struct FenceImport {
  int type;
  Win32Import win32;
  unsigned int flags;
  unsigned int reserved[16];
};

struct FenceSignal {
  unsigned long long value;
  unsigned long long unused_sync;
  unsigned long long unused_key;
  unsigned int reserved_params[12];
  unsigned int flags;
  unsigned int reserved[16];
};

struct FenceWait {
  unsigned long long value;
  unsigned long long unused_sync;
  unsigned long long unused_key;
  unsigned int unused_timeout;
  unsigned int unused_key_padding;
  unsigned int reserved_params[10];
  unsigned int flags;
  unsigned int reserved[16];
};

static_assert(sizeof(MemoryImport) == 104 && offsetof(MemoryImport, size) == 24);
static_assert(sizeof(BufferMapping) == 88 && offsetof(BufferMapping, flags) == 16);
static_assert(sizeof(FenceImport) == 96 && offsetof(FenceImport, flags) == 24);
static_assert(sizeof(FenceSignal) == 144 && offsetof(FenceSignal, flags) == 72);
static_assert(sizeof(FenceWait) == 144 && offsetof(FenceWait, flags) == 72);

struct CudaApi {
  int (WINAPI* init)(unsigned int) = nullptr;
  int (WINAPI* device_count)(int*) = nullptr;
  int (WINAPI* device_get)(int*, int) = nullptr;
  int (WINAPI* device_luid)(char*, unsigned int*, int) = nullptr;
  int (WINAPI* device_attribute)(int*, int, int) = nullptr;
  int (WINAPI* create_context)(CudaContext*, unsigned int, int) = nullptr;
  int (WINAPI* create_graphics_context)(CudaContext*, GraphicsContextParams*, unsigned int, int) = nullptr;
  int (WINAPI* context_limit)(std::size_t*, int) = nullptr;
  int (WINAPI* destroy_context)(CudaContext) = nullptr;
  int (WINAPI* push_context)(CudaContext) = nullptr;
  int (WINAPI* pop_context)(CudaContext*) = nullptr;
  int (WINAPI* create_stream)(CudaStream*, unsigned int) = nullptr;
  int (WINAPI* destroy_stream)(CudaStream) = nullptr;
  int (WINAPI* synchronize)(CudaStream) = nullptr;
  int (WINAPI* create_event)(CudaEvent*, unsigned int) = nullptr;
  int (WINAPI* record_event)(CudaEvent, CudaStream) = nullptr;
  int (WINAPI* synchronize_event)(CudaEvent) = nullptr;
  int (WINAPI* destroy_event)(CudaEvent) = nullptr;
  int (WINAPI* import_memory)(CudaMemory*, const MemoryImport*) = nullptr;
  int (WINAPI* map_buffer)(CudaPointer*, CudaMemory, const BufferMapping*) = nullptr;
  int (WINAPI* copy_device_to_device)(CudaPointer, CudaPointer, std::size_t, CudaStream) = nullptr;
  int (WINAPI* free_buffer)(CudaPointer) = nullptr;
  int (WINAPI* destroy_memory)(CudaMemory) = nullptr;
  int (WINAPI* import_fence)(CudaSemaphore*, const FenceImport*) = nullptr;
  int (WINAPI* destroy_fence)(CudaSemaphore) = nullptr;
  int (WINAPI* wait)(const CudaSemaphore*, const FenceWait*, unsigned int, CudaStream) = nullptr;
  int (WINAPI* signal)(const CudaSemaphore*, const FenceSignal*, unsigned int, CudaStream) = nullptr;
};

// Maxine VFX 1.3.0.0. NvCVImage_Init wraps a caller-owned CUDA mapping.
// https://docs.nvidia.com/maxine/vfx/1.3.0/API/Reference/Structures.html#nvcvimage
using Effect = struct EffectHandle*;
inline constexpr unsigned int VFX_VERSION = 0x01030000;
inline constexpr unsigned int IMAGE_CUDA_MEMORY = 1;
inline constexpr int IMAGE_RGB10A2 = 13;
inline constexpr int IMAGE_PACKED_32 = 11;
inline constexpr unsigned char IMAGE_INTERLEAVED = 0;

struct Image {
  unsigned int width;
  unsigned int height;
  int pitch;
  int pixel_format;
  int component_type;
  unsigned char pixel_bytes;
  unsigned char component_bytes;
  unsigned char num_components;
  unsigned char planar;
  unsigned char gpu_memory;
  unsigned char color_space;
  unsigned char reserved[2];
  void* pixels;
  void* delete_pointer;
  void (__cdecl* delete_proc)(void*);
  unsigned long long buffer_bytes;
};

static_assert(sizeof(Image) == 64 && offsetof(Image, pixels) == 32 && offsetof(Image, buffer_bytes) == 56);

struct VfxApi {
  int (__cdecl* get_version)(unsigned int*) = nullptr;
  int (__cdecl* create)(const char*, Effect*) = nullptr;
  void (__cdecl* destroy)(Effect) = nullptr;
  int (__cdecl* set_stream)(Effect, const char*, CudaStream) = nullptr;
  int (__cdecl* set_u32)(Effect, const char*, unsigned int) = nullptr;
  int (__cdecl* set_image)(Effect, const char*, Image*) = nullptr;
  int (__cdecl* load)(Effect) = nullptr;
  int (__cdecl* run)(Effect, int) = nullptr;
  int (__cdecl* from_dxgi_format)(DXGI_FORMAT, int*, int*, unsigned char*) = nullptr;
  int (__cdecl* init_image)(Image*, unsigned int, unsigned int, int, void*, int, int, unsigned int, unsigned int) = nullptr;
};

}  // namespace renodx::addons::dlss5::temporal_backend::vfg::internal
