/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "standalone_xefg_owner_cases.hpp"

#define NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT
#include "../temporal_dxgi.hpp"
#undef NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT

namespace standalone_xefg_handoff_cases {
namespace cases = standalone_xefg_owner_cases;
namespace backend = cases::backend;
namespace adapter = cases::adapter;
namespace sdk = cases::sdk;
namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
using Microsoft::WRL::ComPtr;

enum class Output { BASE, OLD_INTERPOLATION, OLD_SDK_BASE, NEW_INTERPOLATION, NEW_SDK_BASE, UNEXPECTED };

enum class PresentStatus { NORMAL, MISSING, ZERO };
enum class OldCallbacks {
  BASE, INTERPOLATION_THEN_ASYNC_BASE, SYNCHRONOUS_FOUR, SATURATE_PACED_RING, STAGED_RETRY, CONFIGURED_GROUP,
  BASE_ACKNOWLEDGEMENT, CONFIRMED_ASYNC_TAIL,
};
enum class TailDelivery {
  SHORT, DX11_LATE, SOFTWARE_LATE, SOFTWARE_MISSING, SOFTWARE_PACING_SWITCH, MISSING, NONBLOCKING, ACTIVE_SWITCH,
};
enum class PendingInterpolation { PRODUCER_FENCE, PHYSICAL_BACKPRESSURE };
enum class ColdCapacity {
  EXACT, DEVICE_LIMIT, FORMAT_LIMIT, READBACK_LIMIT, SHARED_PROFILE, HOT_PROFILE_RETURN, LEGACY_PROFILE_FIRST,
};
constexpr UINT BASE_ACKNOWLEDGEMENT_INTERPOLATIONS = 2;

static_assert(adapter::InitialCompatibilityCapacity(1, true, true) == 3);
static_assert(adapter::InitialCompatibilityCapacity(1, true, false) == 0);
static_assert(adapter::InitialCompatibilityCapacity(1, false, true) == 0);
static_assert(adapter::InitialCompatibilityCapacity(2, true, false) == 3);
static_assert(adapter::InitialCompatibilityCapacity(5, true, true) == 5);

template <typename Predicate>
bool Await(Predicate test, std::chrono::milliseconds timeout = std::chrono::seconds(4)) {
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (!test()) {
    if (std::chrono::steady_clock::now() >= end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

struct MarkerCommands {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;

  HRESULT Begin(ID3D12Device* device) {
    if (list != nullptr) return list->Reset(allocator.Get(), nullptr);
    const auto result = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    if (FAILED(result)) return result;
    return device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
  }

  HRESULT Submit(ID3D12CommandQueue* queue) {
    const auto result = list->Close();
    if (FAILED(result)) return result;
    ID3D12CommandList* work[]{list.Get()};
    queue->ExecuteCommandLists(1, work);
    return S_OK;
  }

  void Paint(ID3D12Device* device, ID3D12Resource* image, D3D12_CPU_DESCRIPTOR_HANDLE rtv, UINT marker) {
    device->CreateRenderTargetView(image, nullptr, rtv);
    const float pixel[]{static_cast<float>(marker) / 255.f, 0.f, 0.f, 1.f};
    sdk::Transition(list.Get(), image, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->ClearRenderTargetView(rtv, pixel, 0, nullptr);
    sdk::Transition(list.Get(), image, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
  }
};

struct Fixture : cases::Mock {
  static inline Fixture* active = nullptr;
  static constexpr UINT MARKER_STRIDE = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
  static constexpr UINT INTERPOLATION_MARKER = 240;
  Com sdk_proxy{this};
  ComPtr<IDXGIFactory4> factory;
  ComPtr<ID3D12Device> graphics_device;
  ComPtr<ID3D12CommandQueue> application_queue, generation_queue, display_queue;
  ComPtr<IDXGISwapChain4> sdk_chain;
  ComPtr<ID3D12Fence> block_old, old_progress, application_progress, display_progress;
  ComPtr<ID3D12Resource> motion_texture, depth_texture;
  ComPtr<ID3D12Resource> readback_markers;
  ComPtr<ID3D12DescriptorHeap> marker_rtv;
  MarkerCommands app_marker, display_marker, sdk_base_copy;
  std::vector<ComPtr<ID3D12Resource>> backbuffers;
  std::mutex output_mutex;
  std::array<Output, 48> physical_outputs{};
  std::array<std::pair<UINT, UINT>, 48> physical_arguments{};
  struct {
    UINT attempts = 0;
    UINT flags = 0;
  } blocked_interpolation;
  DXGI_SWAP_CHAIN_DESC1 physical_desc{};
  backend::XeFGHandoffDx12 route;
  backend::standalone_xefg_output::ResizeBuffersRouteDx12 resize_route;
  backend::standalone_xefg_output::OutputChangeRouteDx12 output_change_route;
  backend::XeFGSelectBaseWithFlagsDx12 select_with_flags = nullptr;
  std::optional<backend::XeFGDx11CopyOrderControl> copy_order_control;
  std::atomic_bool inject_old_wait{true};
  std::atomic_bool old_wait_enqueued{false};
  std::atomic_uint32_t presented{0}, creations{0}, initializations{0}, requested{1};
  UINT first_held_display_read = UINT_MAX;
  sdk::PacingMode requested_pacing = sdk::PacingMode::DRIVER_PREFERRED;
  backend::dynamic_fg::Options requested_dynamic;
  bool dynamic_guides_available = true;
  bool managed_dx11_bridge = false;
  std::optional<UINT> readback_max_interpolations;
  std::atomic_uint32_t context_creations{0};
  unsigned native_queue_requests = 0;
  UINT app_sources = 0, app_submissions = 0, accepted_app_submissions = 0;
  struct ResizeCall {
    UINT count = 0, width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    UINT flags = 0;
  } physical_resize, sdk_resize;
  unsigned physical_resizes = 0, sdk_resizes = 0;
  HRESULT next_sdk_resize = S_OK;
  unsigned physical_color_space_calls = 0, sdk_color_space_calls = 0;
  DXGI_COLOR_SPACE_TYPE physical_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  HRESULT next_color_space_result = S_OK;
  bool unpaced_staged_receiver = false;
  bool use_default_initial_capacity = false;
  bool simulate_interpolation = false;
  bool warmed_from_base = false;
  bool scheduled_interpolation = false;
  bool delayed_sdk_base = false;
  bool defer_next_borrowed_base = false;
  bool hold_borrowed_retirement = false;
  UINT borrowed_base_source = 0;
  HRESULT interpolation_admission = E_PENDING;
  PresentStatus injected_status = PresentStatus::NORMAL;
  OldCallbacks old_callbacks = OldCallbacks::BASE;
  bool backpressure_old_base = false;
  bool backpressure_old_interpolation = false;
  bool old_base_occluded = false;  // Protected by output_mutex.
  std::atomic_bool release_old_base_result{false};
  std::atomic_bool recovered_base_occluded{false};
  std::atomic_bool host_base_occluded{false};
  bool fault_injected = false;
  bool producer_ready_before_status = false;
  bool observed_enabled_status = false;
  HRESULT old_proxy_result = E_PENDING;
  HRESULT async_base_result = E_PENDING;
  unsigned attempts_before_status = 0;
  UINT synchronous_callbacks = 0;
  UINT retry_sdk_presents = 0;
  std::atomic_bool watch_tail_boundary{false};
  std::atomic_bool tail_boundary_entered{false};
  std::chrono::steady_clock::duration tail_boundary_time{};
  UINT tail_boundary_flags = 0;
  std::atomic_uint32_t physical_buffer_lookups{0};
  std::vector<std::pair<UINT, UINT>> retained_present_arguments;
  std::atomic_uint32_t old_physical_attempts{0};
  std::atomic_bool teardown{false};
  void* owner = nullptr;

  static Fixture& Get(Com* object) { return *static_cast<Fixture*>(object->mock); }

  UINT InterpolationMarker(UINT source, UINT position) const {
    return (unpaced_staged_receiver ? 128 + 4 * source + position : INTERPOLATION_MARKER + position);
  }

  bool UsesConfiguredCallbacks() const {
    return old_callbacks == OldCallbacks::CONFIGURED_GROUP || old_callbacks == OldCallbacks::BASE_ACKNOWLEDGEMENT
        || old_callbacks == OldCallbacks::CONFIRMED_ASYNC_TAIL;
  }

  bool ReadSdkPixels() const {
    return injected_status != PresentStatus::NORMAL || backpressure_old_interpolation
        || old_callbacks == OldCallbacks::SYNCHRONOUS_FOUR || old_callbacks == OldCallbacks::SATURATE_PACED_RING
        || UsesConfiguredCallbacks();
  }

  ~Fixture() {
    if (display_marker.list == nullptr) return;
    constexpr uint64_t marker_retired = 32;
    if (SUCCEEDED(display_queue->Signal(display_progress.Get(), marker_retired))) {
      display_progress->SetEventOnCompletion(marker_retired, nullptr);
    }
  }

  HRESULT RecordPhysical(UINT interval, UINT flags, Output output) {
    if ((flags & DXGI_PRESENT_TEST) != 0) return S_OK;
    std::lock_guard lock(output_mutex);
    const bool old_callback = (output == Output::OLD_INTERPOLATION || output == Output::OLD_SDK_BASE);
    if (backpressure_old_interpolation && output == Output::OLD_INTERPOLATION && !teardown.load()) {
      ++blocked_interpolation.attempts;
      blocked_interpolation.flags = flags;
      return ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0 ? DXGI_ERROR_WAS_STILL_DRAWING : E_UNEXPECTED);
    }
    if (injected_status != PresentStatus::NORMAL && old_callback && !teardown.load()) {
      if (output == Output::OLD_INTERPOLATION || backpressure_old_base) {
        ++old_physical_attempts;
        return DXGI_ERROR_WAS_STILL_DRAWING;
      }
    }
    if (old_callbacks == OldCallbacks::BASE_ACKNOWLEDGEMENT && output == Output::OLD_SDK_BASE && !old_base_occluded) {
      old_base_occluded = true;
      ++old_physical_attempts;
      // Hold this mock receipt until the next old-generation group is queued.
      if (!Await([&] { return release_old_base_result.load() || teardown.load(); })) return E_UNEXPECTED;
      return DXGI_STATUS_OCCLUDED;
    }
    if (old_callbacks == OldCallbacks::BASE_ACKNOWLEDGEMENT && output == Output::BASE && old_base_occluded
        && !recovered_base_occluded.exchange(true)) return DXGI_STATUS_OCCLUDED;
    const auto index = presented.load();
    if (old_callbacks == OldCallbacks::BASE_ACKNOWLEDGEMENT && output == Output::BASE
        && index == BASE_ACKNOWLEDGEMENT_INTERPOLATIONS + 3
        && !host_base_occluded.exchange(true)) return DXGI_STATUS_OCCLUDED;
    if (old_callbacks == OldCallbacks::STAGED_RETRY && output == Output::BASE && index == 1) {
      retained_present_arguments.emplace_back(interval, flags);
      if (retained_present_arguments.size() == 1) return DXGI_ERROR_WAS_STILL_DRAWING;
    }
    if (index >= physical_outputs.size()) return E_UNEXPECTED;
    if (index >= first_held_display_read && index - first_held_display_read < 2) {
      if (const auto result = display_queue->Wait(block_old.Get(), 2 + index - first_held_display_read);
          FAILED(result)) return result;
    }
    if (simulate_interpolation && (output == Output::BASE || ReadSdkPixels())) {
      if (const auto result = display_marker.Begin(graphics_device.Get()); FAILED(result)) return result;
      auto* buffer = backbuffers[index % backbuffers.size()].Get();
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = buffer, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = readback_markers.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = {UINT64{index} * MARKER_STRIDE, {physical_desc.Format, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}}};
      const D3D12_BOX pixel{0, 0, 0, 1, 1, 1};
      sdk::Transition(display_marker.list.Get(), buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
      display_marker.list->CopyTextureRegion(&destination, 0, 0, 0, &source, &pixel);
      sdk::Transition(display_marker.list.Get(), buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
      if (const auto result = display_marker.Submit(display_queue.Get()); FAILED(result)) return result;
    }
    physical_outputs[index] = output;
    physical_arguments[index] = {interval, flags};
    ++presented;
    if (old_callback) {
      ++old_physical_attempts;
    }
    return S_OK;
  }

  HRESULT AdmitTagged(Output output, UINT interval, UINT flags, IDXGISwapChain1* chain = nullptr) const {
    RECT tag{.left = static_cast<LONG>(output), .top = 0, .right = static_cast<LONG>(Output::UNEXPECTED), .bottom = 1};
    const DXGI_PRESENT_PARAMETERS parameters{.DirtyRectsCount = 1, .pDirtyRects = &tag};
    auto* receiver = (chain == nullptr ? sdk_chain.Get() : chain);
    return receiver->Present1(interval, flags, &parameters);
  }

  HRESULT AllocateBackbuffers() {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC texture{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = physical_desc.Width, .Height = physical_desc.Height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = physical_desc.Format, .SampleDesc = physical_desc.SampleDesc, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    for (auto& buffer : backbuffers) {
      const auto result = graphics_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
          D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS(&buffer));
      if (FAILED(result)) return result;
    }
    return S_OK;
  }

  HRESULT InitializeFixture(const DXGI_SWAP_CHAIN_DESC1& description, bool full_size_guides = false) {
    physical_desc = description;
    backbuffers.resize(description.BufferCount);
    runtime->fg_version = {1, 3, 1, 0};
    max_supported_interpolations = (old_callbacks == OldCallbacks::CONFIGURED_GROUP ? 5 : 3);
    ComPtr<IDXGIAdapter> warp;
    const D3D12_COMMAND_QUEUE_DESC queue_description{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    HRESULT result = S_OK;
    if (FAILED(result = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))
        || FAILED(result = factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
        || FAILED(result = D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&graphics_device)))
        || FAILED(result = graphics_device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&application_queue)))
        || FAILED(result = graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&block_old)))
        || FAILED(result = graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&old_progress)))
        || FAILED(result = graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&application_progress)))
        || FAILED(result = graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&display_progress)))
        || FAILED(result = AllocateBackbuffers())) return result;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC guide{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = full_size_guides ? description.Width : description.Width / 2,
        .Height = full_size_guides ? description.Height : description.Height / 2, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = DXGI_FORMAT_R16G16_FLOAT, .SampleDesc = description.SampleDesc};
    if (FAILED(result = graphics_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &guide,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&motion_texture)))) return result;
    guide.Format = DXGI_FORMAT_R32_FLOAT;
    if (FAILED(result = graphics_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &guide,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&depth_texture)))) return result;
    if (simulate_interpolation) {
      const D3D12_HEAP_PROPERTIES readback_heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC markers{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
          .Width = MARKER_STRIDE * physical_outputs.size(), .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
          .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
      if (FAILED(result = graphics_device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &markers,
              D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_markers)))
          || FAILED(result = graphics_device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&marker_rtv)))) return result;
    }
    proxy.Set(3, +[](Com* object, REFGUID key, UINT size, const void* data) -> HRESULT {
      auto& fixture = Get(object);
      if (key == backend::XEFG_SELECT_BASE_DXGI && size == sizeof(fixture.route) && data != nullptr) {
        std::memcpy(&fixture.route, data, size);
      } else if (key == backend::standalone_xefg_output::RESIZE_BUFFERS_ROUTE_DXGI
                 && size == sizeof(fixture.resize_route) && data != nullptr) {
        std::memcpy(&fixture.resize_route, data, size);
      } else if (key == backend::standalone_xefg_output::OUTPUT_CHANGE_ROUTE_DXGI
                 && size == sizeof(fixture.output_change_route) && data != nullptr) {
        std::memcpy(&fixture.output_change_route, data, size);
      } else if (key == backend::XEFG_SELECT_BASE_WITH_FLAGS_DXGI && size == sizeof(fixture.select_with_flags) && data != nullptr) {
        std::memcpy(&fixture.select_with_flags, data, size);
      } else if (key == backend::XEFG_DX11_COPY_ORDER_CONTROL) {
        if (size == 0 && data == nullptr) {
          fixture.copy_order_control.reset();
        } else {
          if (size != sizeof(backend::XeFGDx11CopyOrderControl) || data == nullptr) return E_INVALIDARG;
          std::memcpy(&fixture.copy_order_control.emplace(), data, size);
        }
      }
      return S_OK;
    });
    proxy.Set(5, +[](Com* object, REFGUID key, UINT* size, void* data) -> HRESULT {
      const auto& fixture = Get(object);
      if (key == backend::standalone_xefg_output::RESIZE_BUFFERS_ROUTE_DXGI && fixture.resize_route.resize != nullptr) {
        if (size == nullptr || data == nullptr || *size < sizeof(fixture.resize_route)) return E_INVALIDARG;
        *size = sizeof(fixture.resize_route);
        std::memcpy(data, &fixture.resize_route, *size);
        return S_OK;
      }
      if (key == backend::standalone_xefg_output::OUTPUT_CHANGE_ROUTE_DXGI && fixture.output_change_route.set_color_space != nullptr) {
        if (size == nullptr || data == nullptr || *size < sizeof(fixture.output_change_route)) return E_INVALIDARG;
        *size = sizeof(fixture.output_change_route);
        std::memcpy(data, &fixture.output_change_route, *size);
        return S_OK;
      }
      if (key == backend::XEFG_SELECT_BASE_WITH_FLAGS_DXGI && fixture.select_with_flags != nullptr) {
        if (size == nullptr || data == nullptr || *size < sizeof(fixture.select_with_flags)) return E_INVALIDARG;
        *size = sizeof(fixture.select_with_flags);
        std::memcpy(data, &fixture.select_with_flags, *size);
        return S_OK;
      }
      if (key == backend::XEFG_DX11_COPY_ORDER_CONTROL && fixture.copy_order_control.has_value()) {
        if (size == nullptr || data == nullptr || *size < sizeof(*fixture.copy_order_control)) return E_INVALIDARG;
        *size = sizeof(*fixture.copy_order_control);
        std::memcpy(data, &*fixture.copy_order_control, *size);
        return S_OK;
      }
      if (key != backend::XEFG_SELECT_BASE_DXGI || fixture.route.select_base == nullptr) return DXGI_ERROR_NOT_FOUND;
      if (size == nullptr || data == nullptr || *size < sizeof(fixture.route)) return E_INVALIDARG;
      *size = sizeof(fixture.route);
      std::memcpy(data, &fixture.route, *size);
      return S_OK;
    });
    proxy.Set(8, +[](Com* object, UINT interval, UINT flags) -> HRESULT {
      return Get(object).RecordPhysical(interval, flags, Output::BASE);
    });
    proxy.Set(9, +[](Com* object, UINT index, REFIID iid, void** out) -> HRESULT {
      auto& fixture = Get(object);
      auto& buffers = fixture.backbuffers;
      if (index >= buffers.size()) return DXGI_ERROR_INVALID_CALL;
      if (fixture.old_callbacks == OldCallbacks::STAGED_RETRY) ++fixture.physical_buffer_lookups;
      return buffers[index]->QueryInterface(iid, out);
    });
    proxy.Set(11, +[](Com*, BOOL* fullscreen, IDXGIOutput**) -> HRESULT {
      *fullscreen = FALSE;
      return S_OK;
    });
    proxy.Set(13, +[](Com* object, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) -> HRESULT {
      auto& fixture = Get(object);
      ++fixture.physical_resizes;
      fixture.physical_resize = {.count = count, .width = width, .height = height, .format = format, .flags = flags};
      if (count != 0 && count != fixture.backbuffers.size()) return DXGI_ERROR_INVALID_CALL;
      fixture.physical_desc.Width = width;
      fixture.physical_desc.Height = height;
      if (format != DXGI_FORMAT_UNKNOWN) fixture.physical_desc.Format = format;
      fixture.physical_desc.Flags = flags;
      return fixture.AllocateBackbuffers();
    });
    proxy.Set(16, +[](Com*, DXGI_FRAME_STATISTICS*) -> HRESULT {
      return DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
    });
    proxy.Set(18, +[](Com* object, DXGI_SWAP_CHAIN_DESC1* desc) -> HRESULT {
      *desc = Get(object).physical_desc;
      return S_OK;
    });
    proxy.Set(22, +[](Com* object, UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) -> HRESULT {
      Output output = Output::UNEXPECTED;
      if (parameters != nullptr && parameters->DirtyRectsCount == 1) {
        const auto tag = parameters->pDirtyRects->left;
        if (tag > static_cast<LONG>(Output::BASE) && tag < static_cast<LONG>(Output::UNEXPECTED)) {
          output = static_cast<Output>(tag);
        }
      }
      return Get(object).RecordPhysical(interval, flags, output);
    });
    proxy.Set(32, +[](Com* object, UINT* latency) -> HRESULT {
      *latency = Get(object).physical_desc.BufferCount - 1;
      return S_OK;
    });
    proxy.Set(36, +[](Com* object) -> UINT {
      const auto& fixture = Get(object);
      return fixture.presented.load() % static_cast<UINT>(fixture.backbuffers.size());
    });
    // Model the Intel proxy separately from the staging chain. One accepted
    // application call can admit I now and report B before admitting it later.
    for (const size_t slot : {3, 4, 5, 18, 37, 38}) {
      sdk_proxy.entries[slot] = proxy.entries[slot];
    }
    sdk_proxy.Set(8, +[](Com* object, UINT interval, UINT flags) -> HRESULT {
      auto& fixture = Get(object);
      if (fixture.old_callbacks == OldCallbacks::STAGED_RETRY && fixture.initializations == 1 && fixture.app_sources == 2) {
        if (++fixture.retry_sdk_presents != 1 || !fixture.enabled || fixture.wants_reset) return E_UNEXPECTED;
        fixture.interpolation_admission = fixture.AdmitTagged(Output::OLD_INTERPOLATION, interval, 0);
        fixture.old_proxy_result = (fixture.interpolation_admission == S_OK ? DXGI_ERROR_WAS_STILL_DRAWING
                                                                            : fixture.interpolation_admission);
        return fixture.old_proxy_result;
      }
      if ((flags & DXGI_PRESENT_TEST) != 0 || !fixture.enabled || fixture.wants_reset) {
        return fixture.sdk_chain->Present(interval, flags);
      }
      const bool old_context = fixture.initializations == 1;
      const bool configured_callbacks = fixture.UsesConfiguredCallbacks();
      if (configured_callbacks || (old_context && (fixture.old_callbacks == OldCallbacks::SYNCHRONOUS_FOUR
                                                  || fixture.old_callbacks == OldCallbacks::SATURATE_PACED_RING))) {
        const UINT interpolations = (configured_callbacks ? fixture.sdk_interpolations : 3);
        const bool tag_old = (old_context && fixture.old_callbacks != OldCallbacks::CONFIGURED_GROUP);
        const auto interpolation = (tag_old ? Output::OLD_INTERPOLATION : Output::NEW_INTERPOLATION);
        const auto base = (tag_old ? Output::OLD_SDK_BASE : Output::NEW_SDK_BASE);
        const auto paint = [&](UINT slot, UINT marker) -> HRESULT {
          ComPtr<ID3D12Resource> target;
          if (const auto result = fixture.sdk_chain->GetBuffer(slot, IID_PPV_ARGS(&target)); FAILED(result)) return result;
          if (const auto result = fixture.sdk_base_copy.Begin(fixture.graphics_device.Get()); FAILED(result)) return result;
          fixture.sdk_base_copy.Paint(fixture.graphics_device.Get(), target.Get(),
                                      fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), marker);
          return fixture.sdk_base_copy.Submit(fixture.generation_queue.Get());
        };
        if (fixture.borrowed_base_source != 0) {
          const auto source = std::exchange(fixture.borrowed_base_source, 0);
          if (const auto result = paint(fixture.sdk_chain->GetCurrentBackBufferIndex(), source); FAILED(result)) return result;
          // The preceding pair's B can arrive on the SDK worker during this Present.
          std::jthread late_base([&] { fixture.async_base_result = fixture.AdmitTagged(base, interval, flags); });
          late_base.join();
          if (fixture.async_base_result != S_OK) return fixture.async_base_result;
        }
        const bool defer_tail = old_context && fixture.old_callbacks == OldCallbacks::CONFIRMED_ASYNC_TAIL
            && fixture.app_sources == 2;
        if (defer_tail) {
          const auto result = fixture.generation_queue->Wait(fixture.block_old.Get(), 1);
          if (FAILED(result)) return result;
        }
        const auto first_slot = fixture.sdk_chain->GetCurrentBackBufferIndex();
        for (UINT position = 0; position <= interpolations; ++position) {
          const bool is_base = position == interpolations;
          if (is_base && interpolations == 1 && std::exchange(fixture.defer_next_borrowed_base, false)) {
            fixture.borrowed_base_source = fixture.app_sources;
            if (fixture.hold_borrowed_retirement) {
              const auto result = fixture.generation_queue->Wait(fixture.block_old.Get(), 2);
              if (FAILED(result)) return result;
            }
            continue;
          }
          const auto slot = (defer_tail ? (first_slot + position) % static_cast<UINT>(fixture.backbuffers.size())
                                       : fixture.sdk_chain->GetCurrentBackBufferIndex());
          const auto phase = (configured_callbacks ? position : 0);
          const auto marker = (is_base ? fixture.app_sources : fixture.InterpolationMarker(fixture.app_sources, phase));
          if (const auto result = paint(slot, marker); FAILED(result)) return result;
          if (defer_tail && position != 0) continue;
          if (const auto result = fixture.AdmitTagged(is_base ? base : interpolation, interval, flags); result != S_OK) {
            return result;
          }
          ++fixture.synchronous_callbacks;
        }
        if (old_context && fixture.old_callbacks == OldCallbacks::BASE_ACKNOWLEDGEMENT && fixture.app_sources == 3) {
          // Hold retirement after all snapshots were submitted, before Window signals its completion fence.
          if (const auto result = fixture.generation_queue->Wait(fixture.block_old.Get(), 1); FAILED(result)) return result;
          if (const auto result = fixture.generation_queue->Signal(fixture.old_progress.Get(), 1); FAILED(result)) return result;
        }
        fixture.old_proxy_result = S_OK;
        return S_OK;
      }
      const bool inject_status = (old_context && fixture.injected_status != PresentStatus::NORMAL && !fixture.fault_injected);
      if (inject_status && fixture.old_callbacks == OldCallbacks::BASE) {
        fixture.fault_injected = true;
        fixture.old_proxy_result = fixture.AdmitTagged(Output::OLD_SDK_BASE, interval, flags);
        return fixture.old_proxy_result;
      }
      if (fixture.ReadSdkPixels()) {
        // The prepared B occupies the first slot. Preserve its real marker in
        // the following slot so the mock can emit I then B on distinct slots.
        const auto current = fixture.sdk_chain->GetCurrentBackBufferIndex();
        const auto next = (current + 1) % static_cast<UINT>(fixture.backbuffers.size());
        ComPtr<ID3D12Resource> base, following;
        if (const auto result = fixture.sdk_chain->GetBuffer(current, IID_PPV_ARGS(&base)); FAILED(result)) return result;
        if (const auto result = fixture.sdk_chain->GetBuffer(next, IID_PPV_ARGS(&following)); FAILED(result)) return result;
        if (const auto result = fixture.sdk_base_copy.Begin(fixture.graphics_device.Get()); FAILED(result)) return result;
        auto* list = fixture.sdk_base_copy.list.Get();
        sdk::Transition(list, base.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        sdk::Transition(list, following.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(following.Get(), base.Get());
        sdk::Transition(list, following.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        sdk::Transition(list, base.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        fixture.sdk_base_copy.Paint(fixture.graphics_device.Get(), base.Get(),
                                    fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), INTERPOLATION_MARKER);
        if (const auto result = fixture.sdk_base_copy.Submit(fixture.generation_queue.Get()); FAILED(result)) return result;
      }
      if (old_context && !fixture.ReadSdkPixels()) {
        const auto result = fixture.generation_queue->Wait(fixture.block_old.Get(), 1);
        if (FAILED(result)) return result;
        fixture.old_wait_enqueued.store(true);
      }
      fixture.interpolation_admission = fixture.AdmitTagged(
          old_context ? Output::OLD_INTERPOLATION : Output::NEW_INTERPOLATION, interval, flags);
      if (fixture.interpolation_admission != S_OK) return fixture.interpolation_admission;
      if (old_context) {
        fixture.delayed_sdk_base = true;
        if (inject_status) {
          fixture.fault_injected = true;
          fixture.old_proxy_result = S_OK;
        }
        return S_OK;
      }
      return fixture.AdmitTagged(Output::NEW_SDK_BASE, interval, flags);
    });
    sdk_proxy.Set(9, +[](Com* object, UINT index, REFIID iid, void** out) -> HRESULT {
      return Get(object).sdk_chain->GetBuffer(index, iid, out);
    });
    sdk_proxy.Set(13, +[](Com* object, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) -> HRESULT {
      auto& fixture = Get(object);
      ++fixture.sdk_resizes;
      fixture.sdk_resize = {.count = count, .width = width, .height = height, .format = format, .flags = flags};
      const auto result = std::exchange(fixture.next_sdk_resize, S_OK);
      if (result != S_OK) return result;
      return fixture.sdk_chain->ResizeBuffers(count, width, height, format, flags);
    });
    sdk_proxy.Set(36, +[](Com* object) -> UINT { return Get(object).sdk_chain->GetCurrentBackBufferIndex(); });
    runtime->xefgSwapChainD3D12CreateContext = +[](ID3D12Device*, xefg_swapchain_handle_t* out) {
      ++active->context_creations;
      active->initialization = {};
      *out = reinterpret_cast<xefg_swapchain_handle_t>(static_cast<Mock*>(active));
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainGetProperties = +[](xefg_swapchain_handle_t handle, xefg_swapchain_properties_t* out) {
      const auto& fixture = *static_cast<Fixture*>(reinterpret_cast<Mock*>(handle));
      const auto initialized = fixture.initialization.maxInterpolatedFrames;
      out->maxSupportedInterpolations = (fixture.old_callbacks == OldCallbacks::CONFIGURED_GROUP && initialized != 0
          ? initialized : fixture.max_supported_interpolations);
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xellD3D12CreateContext = +[](ID3D12Device*, xell_context_handle_t* out) {
      *out = reinterpret_cast<xell_context_handle_t>(static_cast<Mock*>(active));
      return XELL_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainD3D12InitFromSwapChainDesc =
        +[](xefg_swapchain_handle_t, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, ID3D12CommandQueue* input_queue,
            IDXGIFactory2* factory, const xefg_swapchain_d3d12_init_params_t* init) {
          auto& fixture = *active;
          fixture.generation_queue = input_queue;
          fixture.initialization = *init;
          fixture.initialized_interpolations.push_back(init->maxInterpolatedFrames);
          const auto readback = fixture.readback_max_interpolations.value_or(init->maxInterpolatedFrames);
          // The shared profile can make SDK readback exceed the submitted frame count.
          fixture.initialization.maxInterpolatedFrames = (fixture.unpaced_staged_receiver
              ? readback : std::min(init->maxInterpolatedFrames, readback));
          fixture.sdk_interpolations = fixture.initialization.maxInterpolatedFrames;
          ++fixture.initializations;
          ComPtr<IDXGISwapChain1> chain;
          if (FAILED(factory->CreateSwapChainForHwnd(input_queue, hwnd, desc, fullscreen, nullptr, &chain))
              || FAILED(chain.As(&fixture.sdk_chain))) return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
          return XEFG_SWAPCHAIN_RESULT_SUCCESS;
        };
    runtime->xefgSwapChainD3D12GetSwapChainPtr = +[](xefg_swapchain_handle_t, REFIID iid, void** out) {
      const auto result = (active->simulate_interpolation ? active->sdk_proxy.Give(out)
                                                         : active->sdk_chain->QueryInterface(iid, out));
      return SUCCEEDED(result)
          ? XEFG_SWAPCHAIN_RESULT_SUCCESS : XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    };
    runtime->xefgSwapChainGetLastPresentStatus = +[](xefg_swapchain_handle_t, xefg_swapchain_present_status_t* out) {
      auto& fixture = *active;
      if (fixture.fault_injected && !fixture.observed_enabled_status) {
        fixture.observed_enabled_status = fixture.enabled;
        if (fixture.delayed_sdk_base) {
          std::jthread callback([&] { fixture.async_base_result = fixture.AdmitTagged(Output::OLD_SDK_BASE, 0, 0); });
        }
        fixture.producer_ready_before_status = SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
            && Await([&] { return fixture.old_progress->GetCompletedValue() == 1; });
        // Give the worker a chance to call the mock receiver while the SDK
        // status is unresolved. A worker gated on status may stay idle here.
        Await([&] { return fixture.old_physical_attempts.load() != 0; }, std::chrono::milliseconds(150));
        fixture.attempts_before_status = fixture.old_physical_attempts.load();
        if (fixture.injected_status == PresentStatus::MISSING) {
          return XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS;
        }
        fixture.status = {.framesPresented = 0, .frameGenResult = XEFG_SWAPCHAIN_RESULT_SUCCESS,
                          .isFrameGenEnabled = fixture.enabled};
        *out = fixture.status;
        return XEFG_SWAPCHAIN_RESULT_SUCCESS;
      }
      if (!fixture.simulate_interpolation && fixture.inject_old_wait.exchange(false)) {
        const auto result = fixture.generation_queue->Wait(fixture.block_old.Get(), 1);
        fixture.old_wait_enqueued.store(SUCCEEDED(result));
        if (FAILED(result)) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
      }
      const bool interpolate = fixture.simulate_interpolation && fixture.enabled && !fixture.wants_reset;
      auto frames = (interpolate ? 2u : 1u);
      if (fixture.UsesConfiguredCallbacks()) {
        frames = (interpolate ? fixture.sdk_interpolations + 1 : 1);
      } else if (fixture.initializations == 1 && fixture.synchronous_callbacks != 0) {
        frames = (fixture.old_callbacks == OldCallbacks::SATURATE_PACED_RING ? 4u : fixture.synchronous_callbacks);
      }
      fixture.status = {.framesPresented = frames,
                        .frameGenResult = XEFG_SWAPCHAIN_RESULT_SUCCESS, .isFrameGenEnabled = fixture.enabled};
      *out = fixture.status;
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainDestroy = +[](xefg_swapchain_handle_t) {
      active->proxy_lifetime.Reset();
      active->sdk_chain.Reset();
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    return S_OK;
  }

  static HRESULT CreatePhysical(IDXGIFactory2*, IUnknown* queue, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                               const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1** out) noexcept {
    auto& fixture = *active;
    ++fixture.creations;
    if (FAILED(queue->QueryInterface(IID_PPV_ARGS(&fixture.display_queue)))) return E_INVALIDARG;
    return fixture.proxy.Give(reinterpret_cast<void**>(out));
  }
  static bool Select(void* context) noexcept {
    return adapter::SelectBase(context, {.interpolations = active->requested.load(), .pacing_mode = active->requested_pacing,
                                         .dynamic = active->requested_dynamic});
  }
  static bool SelectWithFlags(void* context, UINT flags) noexcept {
    auto& fixture = *active;
    const sdk::Settings requested{.interpolations = fixture.requested.load(), .pacing_mode = fixture.requested_pacing,
                                  .dynamic = fixture.requested_dynamic};
    if (!fixture.watch_tail_boundary.exchange(false)) return adapter::SelectBase(context, requested, flags);
    const auto entry = std::chrono::steady_clock::now();
    fixture.tail_boundary_flags = flags;
    fixture.tail_boundary_entered.store(true);
    const bool host = adapter::SelectBase(context, requested, flags);
    fixture.tail_boundary_time = std::chrono::steady_clock::now() - entry;
    return host;
  }
  static backend::WindowResult Create(const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** chain) noexcept {
    const auto requested = active->requested.load();
    const adapter::Options options{.maximum_interpolations = (active->use_default_initial_capacity ? 0u : requested),
        .resolve = +[](const backend::WindowFrameDx12*, IDXGISwapChain4*, adapter::FrameInputs* inputs, void*) noexcept {
          inputs->camera.available = true;
          inputs->motion.state = D3D12_RESOURCE_STATE_COMMON;
          inputs->depth.state = D3D12_RESOURCE_STATE_COMMON;
         }, .settings = {.interpolations = requested, .pacing_mode = active->requested_pacing, .dynamic = active->requested_dynamic},
         .native_application_queue = +[](ID3D12CommandQueue* queue) noexcept {
           ++active->native_queue_requests;
           return queue;
          }, .create_paced_output = &CreatePhysical,
          .pace_output = !active->unpaced_staged_receiver, .select_base = &Select, .select_base_with_flags = &SelectWithFlags,
          .resize_buffers = {
              .begin = +[](void* owner) noexcept { return adapter::BeginResizeChecked(owner, true); },
              .resize = &adapter::ResizeBuffers,
          }, .managed_dx11_bridge = active->managed_dx11_bridge};
    if (active->unpaced_staged_receiver) {
      // Injecting a mock runtime bypasses NVIDIA detection in adapter::Create.
      // Start at the resulting managed configuration and keep its real frontend routes.
      namespace staged = renodx::addons::dlss5::temporal_backend::standalone_xefg_output;
      auto managed = std::make_unique<adapter::Owner>();
      managed->options = options;
      managed->handoff = std::make_unique<adapter::Handoff>();
      auto& handoff = *managed->handoff;
      handoff.factory = active->factory;
      handoff.reload_compatibility = true;
      constexpr D3D12_COMMAND_QUEUE_DESC fg_queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
      if (FAILED(active->graphics_device->CreateCommandQueue(&fg_queue_desc, IID_PPV_ARGS(&handoff.fg_queue)))) {
        return backend::WindowResult::FAILED;
      }
      handoff.setup = {.runtime = active->runtime, .queue = handoff.fg_queue.Get(),
                       .factory = handoff.factory.Get(), .window = info->window, .description = *info->description,
                       .color_space = info->color_space, .maximum_interpolations = requested,
                       .inverted_depth = options.inverted_depth, .ui_mode = options.ui_mode,
                       .observe_base = &adapter::ObserveBase, .observer_context = managed.get(),
                       .settings = options.settings, .create_paced_output = &CreatePhysical,
                       .pace_output = options.pace_output, .managed_handoff = true, .application_queue = info->queue};
      if (adapter::InitializeWindow(managed->window.get(), handoff.setup, nullptr, nullptr) < 0) {
        return backend::WindowResult::FAILED;
      }
      handoff.setup.retained_output = managed->window->RetainPhysicalOutput();
      const auto& physical = handoff.setup.retained_output;
      if (physical == nullptr) return backend::WindowResult::FAILED;

      const auto timing = std::make_shared<staged::Timing>(info->queue, physical, false);
      ComPtr<IDXGISwapChain1> base;
      if (staged::SwapChain::Wrap(physical->Chain(), handoff.factory.Get(), info->queue,
                                physical->DisplayQueue(), timing.get(), &base) != S_OK) {
        return backend::WindowResult::FAILED;
      }
      handoff.base = static_cast<staged::SwapChain*>(base.Get());
      const backend::XeFGHandoffDx12 routes{.select_base = options.select_base, .output_control = &adapter::OutputControl};
      if (FAILED(base->SetPrivateData(backend::XEFG_SELECT_BASE_DXGI, sizeof(routes), &routes))
          || FAILED(base->SetPrivateData(backend::XEFG_SELECT_BASE_WITH_FLAGS_DXGI,
                                        sizeof(options.select_base_with_flags), &options.select_base_with_flags))) {
        return backend::WindowResult::FAILED;
      }
      *chain = handoff.base.Get();
      (*chain)->AddRef();
      *owner = active->owner = managed.release();
      return backend::WindowResult::READY;
    }

    const auto result = adapter::Create(info, options, owner, chain, nullptr, nullptr, active->runtime);
    active->owner = *owner;
    return result;
  }
};

inline int RunCase(bool simulate_interpolation, PresentStatus present_status = PresentStatus::NORMAL,
                   OldCallbacks old_callbacks = OldCallbacks::BASE, bool backpressure_old_base = false,
                   PendingInterpolation pending = PendingInterpolation::PRODUCER_FENCE,
                   ColdCapacity cold_capacity = ColdCapacity::EXACT, bool verify_in_place_switch = false,
                   TailDelivery tail = TailDelivery::SHORT, bool managed_dx11_retry = false) {
  unsigned failures = 0;
  const auto check = [&](bool passed, const char* name) {
    std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
    std::fflush(stdout);
    if (!passed) ++failures;
    return passed;
  };
  Fixture fixture;
  fixture.simulate_interpolation = simulate_interpolation;
  fixture.injected_status = present_status;
  fixture.old_callbacks = old_callbacks;
  fixture.managed_dx11_bridge = managed_dx11_retry;
  const bool software_tail = tail == TailDelivery::SOFTWARE_LATE || tail == TailDelivery::SOFTWARE_MISSING
      || tail == TailDelivery::SOFTWARE_PACING_SWITCH;
  if (managed_dx11_retry || software_tail) {
    fixture.requested_pacing = sdk::PacingMode::NEXUS_SOFTWARE;
  }
  fixture.backpressure_old_base = backpressure_old_base;
  fixture.backpressure_old_interpolation = (pending == PendingInterpolation::PHYSICAL_BACKPRESSURE);
  const bool staged_retry = (old_callbacks == OldCallbacks::STAGED_RETRY);
  const bool staged_4x = (staged_retry || old_callbacks == OldCallbacks::SATURATE_PACED_RING);
  const bool configured_group = (old_callbacks == OldCallbacks::CONFIGURED_GROUP);
  const bool legacy_profile_first = (cold_capacity == ColdCapacity::LEGACY_PROFILE_FIRST);
  const bool base_acknowledgement = (old_callbacks == OldCallbacks::BASE_ACKNOWLEDGEMENT);
  const bool confirmed_tail = (old_callbacks == OldCallbacks::CONFIRMED_ASYNC_TAIL);
  if (staged_4x || fixture.UsesConfiguredCallbacks()) {
    fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
    fixture.runtime->compatibility_capacity = 5;
  }
  if (staged_4x) {
    fixture.requested = 3;
  } else if (base_acknowledgement || confirmed_tail) {
    fixture.requested = BASE_ACKNOWLEDGEMENT_INTERPOLATIONS;
  }
  if (cold_capacity == ColdCapacity::SHARED_PROFILE) {
    fixture.unpaced_staged_receiver = true;
    fixture.requested = 2;
    fixture.runtime->compatibility_capacity = 3;
    fixture.format_max_interpolations = 3;
    fixture.readback_max_interpolations = 3;
  } else if (cold_capacity == ColdCapacity::HOT_PROFILE_RETURN) {
    fixture.requested = 3;
    fixture.runtime->compatibility_capacity = 3;
  } else if (legacy_profile_first) {
    fixture.use_default_initial_capacity = true;
    fixture.runtime->compatibility_capacity = adapter::InitialCompatibilityCapacity(1, true, true);
  } else if (cold_capacity == ColdCapacity::DEVICE_LIMIT) {
    fixture.requested = 5;
  } else if (cold_capacity == ColdCapacity::FORMAT_LIMIT) {
    fixture.requested = 5;
    fixture.format_max_interpolations = 4;
  } else if (cold_capacity == ColdCapacity::READBACK_LIMIT) {
    fixture.requested = 4;
    fixture.readback_max_interpolations = 3;
  }
  Fixture::active = &fixture;
  const DXGI_SWAP_CHAIN_DESC1 description{.Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
       .BufferCount = (confirmed_tail ? 4u : fixture.backpressure_old_interpolation ? 2u : 3u),
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  if (!check(SUCCEEDED(fixture.InitializeFixture(description)), "WARP queues and physical receiver initialize")) return 1;
  if (cold_capacity == ColdCapacity::SHARED_PROFILE || legacy_profile_first) {
    fixture.max_supported_interpolations = 3;
  } else if (cold_capacity == ColdCapacity::DEVICE_LIMIT) {
    fixture.max_supported_interpolations = 4;
  }
  constexpr backend::WindowFunctionsDx12 functions{.create = &Fixture::Create,
      .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
        return adapter::Prepare(owner, frame, receipt);
      }, .disable = &adapter::Disable, .observe_present = &adapter::ObservePresent,
      .begin_resize = &adapter::BeginResize, .end_resize = &adapter::EndResize, .query = &adapter::Query,
      .destroy = &adapter::Destroy, .present = &adapter::Present};
  const dxgi::CreateFrontendDx12 info{
      .window = {.queue = fixture.application_queue.Get(), .factory = fixture.factory.Get(),
                 .window = reinterpret_cast<HWND>(&fixture), .description = &description},
      .functions = functions,
      .callbacks = {.prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void*) noexcept {
        auto& state = *Fixture::active;
        frame->source_epoch = source->buffer_generation;
        frame->source_sequence = ++state.app_sources;
        frame->color_version = source->application_attempt;
        frame->motion = state.motion_texture.Get();
        frame->depth = state.depth_texture.Get();
        frame->enabled = true;
        frame->nr_edited = true;
        return SUCCEEDED(state.application_queue->Signal(state.application_progress.Get(), state.app_sources));
      }, .submitted = +[](const dxgi::Dx12SourceFrame*, const backend::WindowReceiptDx12* receipt, HRESULT result, void*) noexcept {
        auto& state = *Fixture::active;
        ++state.app_submissions;
        if (result == S_OK && receipt->source_sequence == state.app_sources) {
          ++state.accepted_app_submissions;
        }
        state.warmed_from_base = (result == S_OK && receipt->reset_to_scratch && !receipt->generation_scheduled);
        state.scheduled_interpolation = (result == S_OK && receipt->generation_scheduled);
      }}};
  ComPtr<IDXGISwapChain4> frontend;
  auto* create = new dxgi::FrontendDx12(info);
  frontend.Attach(create);
  // Release the injected queue gate even on a failing assertion.
  const auto release_gate = [&](int*) {
    fixture.teardown.store(true);
    fixture.block_old->Signal(2);
  };
  int gate_key = 0;
  std::unique_ptr<int, decltype(release_gate)> gate_scope(&gate_key, release_gate);
  const auto present = [&](UINT interval = 0, UINT flags = 0) -> HRESULT {
    if (simulate_interpolation) {
      // A pixel survives the actual copies from the front end into the host
      // snapshot and back to the physical buffer, identifying the recovered B.
      ComPtr<ID3D12Resource> color;
      if (const auto result = frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color));
          FAILED(result)) return result;
      if (const auto result = fixture.app_marker.Begin(fixture.graphics_device.Get()); FAILED(result)) return result;
      fixture.app_marker.Paint(fixture.graphics_device.Get(), color.Get(),
                               fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), fixture.app_sources + 1);
      if (const auto result = fixture.app_marker.Submit(fixture.application_queue.Get()); FAILED(result)) return result;
    }
    return frontend->Present(interval, flags);
  };
  if (!check(create->initialized && fixture.creations == 1
            && fixture.generation_queue.Get() != fixture.application_queue.Get(), "production staged frontend owns separate queues")) return 1;
  auto* owner = static_cast<adapter::Owner*>(fixture.owner);
  if (cold_capacity == ColdCapacity::HOT_PROFILE_RETURN || legacy_profile_first) {
    // The injected runtime bypasses NVIDIA detection during Create. Run the
    // real replacement policy with the admitted shared profile.
    owner->handoff->reload_compatibility = true;
  }
  if (simulate_interpolation) {
    const auto drain_display = [&](uint64_t value) {
      return SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), value))
          && Await([&] { return fixture.display_progress->GetCompletedValue() == value; });
    };
    const auto verify_markers = [&](UINT first, UINT interpolations, UINT base_marker, Output base, Output interpolation) {
      std::lock_guard lock(fixture.output_mutex);
      const D3D12_RANGE read_range{first * Fixture::MARKER_STRIDE,
                                  (first + interpolations + 1) * Fixture::MARKER_STRIDE};
      void* mapped = nullptr;
      if (FAILED(fixture.readback_markers->Map(0, &read_range, &mapped))) return false;
      const auto* markers = static_cast<const uint8_t*>(mapped);
      bool ordered = true;
      for (UINT position = 0; position <= interpolations; ++position) {
        const UINT index = first + position;
        const auto expected_output = (position == interpolations ? base : interpolation);
        const auto expected_marker = (position == interpolations
            ? base_marker : fixture.InterpolationMarker(base_marker, position));
        const auto actual_output = fixture.physical_outputs[index];
        const auto actual_marker = markers[index * Fixture::MARKER_STRIDE];
        if (actual_output != expected_output || actual_marker != expected_marker) {
          std::printf("output %u: expected kind=%u pixel=%u, got kind=%u pixel=%u\n", index,
                      static_cast<unsigned>(expected_output), expected_marker, static_cast<unsigned>(actual_output),
                      static_cast<unsigned>(actual_marker));
          ordered = false;
        }
      }
      const D3D12_RANGE no_writes{0, 0};
      fixture.readback_markers->Unmap(0, &no_writes);
      return ordered;
    };
    if (confirmed_tail) {
      constexpr UINT interval = 1;
      constexpr UINT outputs = 3;
      const UINT source_flags = (software_tail ? 0u : DXGI_PRESENT_RESTRICT_TO_OUTPUT);
      const auto physical = owner->window->RetainPhysicalOutput();
      const auto received = [&](UINT count) { return Await([&] { return fixture.presented.load() >= count; }); };
      if (!check(physical != nullptr && present(interval) == S_OK && fixture.warmed_from_base && received(1)
                     && drain_display(1) && verify_markers(0, 0, 1, Output::BASE, Output::UNEXPECTED),
                 "confirmed tail: B1 warms on the physical chain")) return 1;
      auto* receiver = owner->window->StagedPresenter();
      if (!check(present(interval, source_flags) == S_OK && fixture.scheduled_interpolation
                     && fixture.synchronous_callbacks == 1 && receiver->HasUnsettledOutputRange()
                     && receiver->HasWholeGroupCapacity(outputs),
                 "confirmed tail: source 2 returns SDK S_OK and 3 outputs with only I1 admitted")) return 1;

      auto* old_chain = fixture.sdk_chain.Get();
      std::array<HRESULT, 2> callbacks{E_PENDING, E_PENDING};
      std::atomic_bool ready{false};
      std::jthread deliver;
      const bool settles = tail == TailDelivery::SHORT || tail == TailDelivery::DX11_LATE
          || tail == TailDelivery::SOFTWARE_LATE;
      if (settles) {
        deliver = std::jthread([&](std::stop_token stop) {
          ready.store(true);
          while (!fixture.tail_boundary_entered.load()) {
            if (stop.stop_requested()) return;
          }
          const auto delay = std::chrono::microseconds(tail == TailDelivery::SOFTWARE_LATE ? 8'000
              : tail == TailDelivery::DX11_LATE ? 2'200 : 180);
          const auto due = std::chrono::steady_clock::now() + delay;
          while (std::chrono::steady_clock::now() < due) {}
          callbacks[0] = fixture.AdmitTagged(Output::OLD_INTERPOLATION, interval, source_flags, old_chain);
          callbacks[1] = fixture.AdmitTagged(Output::OLD_SDK_BASE, interval, source_flags, old_chain);
        });
        if (!Await([&] { return ready.load(); })) return 1;
      }
      if (tail == TailDelivery::ACTIVE_SWITCH) fixture.requested = 3;
      if (tail == TailDelivery::SOFTWARE_PACING_SWITCH) fixture.requested_pacing = sdk::PacingMode::INTEL_SDK;
      fixture.watch_tail_boundary = true;
      const UINT flags = source_flags | (tail == TailDelivery::NONBLOCKING ? DXGI_PRESENT_DO_NOT_WAIT : 0);
      std::atomic<HRESULT> attempted{E_PENDING};
      std::jthread attempt([&] { attempted.store(present(interval, flags)); });
      const bool returned_while_held = Await([&] { return attempted.load() != E_PENDING; });
      if (!returned_while_held) fixture.block_old->Signal(1);
      attempt.join();
      if (deliver.joinable()) {
        deliver.request_stop();
        deliver.join();
      }
      auto result = attempted.load();
      const auto boundary_us = std::chrono::duration_cast<std::chrono::microseconds>(fixture.tail_boundary_time).count();
      std::printf("confirmed tail: mode=%d boundary_us=%lld host=%d callbacks=%08lX/%08lX result=%08lX\n",
                  static_cast<int>(tail), static_cast<long long>(boundary_us), owner->handoff->base_active,
                  static_cast<unsigned long>(callbacks[0]), static_cast<unsigned long>(callbacks[1]),
                  static_cast<unsigned long>(result));
      if (!check(returned_while_held && fixture.tail_boundary_flags == flags,
                 "confirmed tail: the application passes its exact flags and returns while the old producer is held")) return 1;
      const auto preserves_present_arguments = [&](UINT first, UINT count) {
        const UINT physical_flags = (!owner->handoff->base_active && fixture.requested_pacing == sdk::PacingMode::NEXUS_SOFTWARE
                                        ? source_flags
                                        : source_flags | DXGI_PRESENT_DO_NOT_WAIT);
        for (UINT index = first; index < first + count; ++index) {
          if (fixture.physical_arguments[index] != std::pair{interval, physical_flags}) return false;
        }
        return true;
      };
      if (settles) {
        if (!check(result == S_OK && !owner->handoff->base_active && fixture.initializations == 1
                       && callbacks == std::array<HRESULT, 2>{S_OK, S_OK} && !receiver->HasUnsettledOutputRange()
                       && fixture.synchronous_callbacks == 4 && fixture.presented.load() == 1,
                   "confirmed tail settles before source 3 enters the same SDK context, without waiting for GPU")) return 1;
        check(SUCCEEDED(fixture.block_old->Signal(1)) && received(1 + 2 * outputs) && drain_display(2)
                  && fixture.accepted_app_submissions == 3 && fixture.presented.load() == 1 + 2 * outputs
                  && verify_markers(1, 2, 2, Output::OLD_SDK_BASE, Output::OLD_INTERPOLATION)
                  && verify_markers(4, 2, 3, Output::OLD_SDK_BASE, Output::OLD_INTERPOLATION)
                  && preserves_present_arguments(1, 2 * outputs),
              "confirmed tail: both complete groups preserve I order and B2/B3 reach the chain exactly once");
        return failures == 0 ? 0 : 1;
      }

      if (tail == TailDelivery::SOFTWARE_MISSING) {
        check(boundary_us < 150'000, "missing software callback gives up before the receiver stall watchdog");
      } else if (tail == TailDelivery::SOFTWARE_PACING_SWITCH) {
        check(boundary_us < 30'000, "a same-multiplier pacing change skips the old software receiver's tail wait");
      }
      const auto old_callback = fixture.AdmitTagged(Output::OLD_INTERPOLATION, interval, source_flags, old_chain);
      if (!check(owner->handoff->base_active && owner->handoff->setup.retained_output == physical
                     && fixture.synchronous_callbacks == 1 && old_callback == DXGI_ERROR_INVALID_CALL
                     && (tail != TailDelivery::MISSING || boundary_us >= 1000),
                 tail == TailDelivery::MISSING || tail == TailDelivery::SOFTWARE_MISSING
                     ? "missing confirmed tail: bounded wait gives up, preserves the same physical writer and rejects late old I"
                     : tail == TailDelivery::NONBLOCKING ? "DO_NOT_WAIT skips the confirmed tail wait"
                                                        : "an explicit FG route change skips the confirmed tail wait")) return 1;
      if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
        if (!Await([&] {
              result = frontend->Present(interval, flags);
              return result != DXGI_ERROR_WAS_STILL_DRAWING;
            })) return 1;
      }
      if (!check(result == S_OK && received(3) && drain_display(2) && fixture.accepted_app_submissions == 3
                     && fixture.presented.load() == 3
                     && verify_markers(1, 0, 2, Output::BASE, Output::UNEXPECTED)
                     && verify_markers(2, 0, 3, Output::BASE, Output::UNEXPECTED)
                     && preserves_present_arguments(1, 2),
                 "host receives B2 and B3 exactly once and in order while the old producer fence is held")) return 1;
      check(SUCCEEDED(fixture.block_old->Signal(1)), "confirmed tail: old producer can retire");
      return failures == 0 ? 0 : 1;
    }
    if (base_acknowledgement) {
      // A nonzero interval isolates physical acceptance from the software deadlines.
      constexpr UINT interval = 1;
      constexpr UINT interpolations = BASE_ACKNOWLEDGEMENT_INTERPOLATIONS;
      constexpr UINT accepted_before_rollover = 1 + interpolations;  // B1, I2s.
      constexpr UINT accepted_through_host = accepted_before_rollover + 3;  // B2, B3, B4.
      const auto physical = owner->window->RetainPhysicalOutput();
      const auto received = [&](UINT count) { return Await([&] { return fixture.presented.load() >= count; }); };
      if (!check(physical != nullptr && present(interval) == S_OK && fixture.warmed_from_base && received(1)
                     && drain_display(1) && verify_markers(0, 0, 1, Output::BASE, Output::UNEXPECTED),
                 "per-base acknowledgement: B1 warms on the physical chain")) return 1;
      if (!check(present(interval) == S_OK && fixture.scheduled_interpolation
                     && fixture.synchronous_callbacks == interpolations + 1
                     && Await([&] { return fixture.old_physical_attempts.load() == interpolations + 1; })
                     && fixture.presented.load() == accepted_before_rollover,
                 "per-base acknowledgement: the old SDK accepts B2 while its scripted physical result is held")) return 1;

      // Confirm a later SDK range while B2 is still being submitted. B3 and its
      // interpolations must not overtake B2 after the injected nonacceptance.
      if (!check(present(interval) == S_OK && owner->next_present_id == 4 && fixture.scheduled_interpolation
                     && fixture.synchronous_callbacks == 2 * (interpolations + 1),
                 "per-base acknowledgement: the second old range is confirmed before the B2 result arrives")) return 1;
      fixture.release_old_base_result.store(true);
      auto* old_stage = owner->window->StagedPresenter();
      if (!check(Await([&] { return old_stage->HasWholeGroupCapacity(3 * (interpolations + 1)); })
                     && fixture.presented.load() == accepted_before_rollover,
                 "per-base acknowledgement: the scripted nonacceptance of B2 prevents I3 and B3 from passing it")) {
        std::printf("physical acceptances after the first two groups: expected=%u actual=%u\n",
                    accepted_before_rollover, fixture.presented.load());
        return 1;
      }

      auto* old_receiver = fixture.sdk_chain.Get();
      if (!check(present(interval) == S_OK && owner->handoff->base_active && fixture.old_progress->GetCompletedValue() == 0
                     && fixture.AdmitTagged(Output::OLD_INTERPOLATION, interval, 0, old_receiver) == DXGI_ERROR_INVALID_CALL
                     && received(accepted_through_host),
                 "per-base acknowledgement: ownership moves to host B while old retirement is held and late I is rejected")) return 1;
      if (!check(SUCCEEDED(fixture.block_old->Signal(1)) && Await([&] {
                     return owner->handoff->ready.load(std::memory_order_acquire)
                         && !adapter::SelectBase(owner, {.interpolations = interpolations});
                   }) && !owner->handoff->base_active && fixture.initializations == 2 && fixture.creations == 1
                     && owner->window->RetainPhysicalOutput() == physical,
                 "per-base acknowledgement: the replacement takes back the same physical chain")) return 1;

      const auto before_warmup = fixture.presented.load();
      if (!check(before_warmup == accepted_through_host && drain_display(4) && fixture.recovered_base_occluded.load()
                     && fixture.host_base_occluded.load()
                     && verify_markers(accepted_before_rollover, 0, 2, Output::BASE, Output::UNEXPECTED)
                     && verify_markers(accepted_before_rollover + 1, 0, 3, Output::BASE, Output::UNEXPECTED)
                     && verify_markers(accepted_before_rollover + 2, 0, 4, Output::BASE, Output::UNEXPECTED),
                 "per-base acknowledgement: host retries both B2 and B4 and submits B2, B3 and B4 once in source order")) return 1;
      if (!check(present(interval) == S_OK && fixture.warmed_from_base && received(before_warmup + 1)
                     && drain_display(5) && verify_markers(before_warmup, 0, 5, Output::BASE, Output::UNEXPECTED),
                 "per-base acknowledgement: the replacement warms with B5")) return 1;
      const auto after_new_group = before_warmup + 2 + interpolations;
      check(present(interval) == S_OK && fixture.scheduled_interpolation && received(after_new_group)
                && drain_display(6) && fixture.presented.load() == after_new_group && fixture.accepted_app_submissions == 6
                && verify_markers(before_warmup + 1, interpolations, 6, Output::NEW_SDK_BASE, Output::NEW_INTERPOLATION),
            "per-base acknowledgement: the replacement delivers its own I and B");
      return failures == 0 ? 0 : 1;
    }
    if (configured_group) {
      const auto physical = owner->handoff->setup.retained_output;
      if (!check(physical != nullptr && physical->Chain() == fixture.proxy.As<IDXGISwapChain4>(),
                 "multiplier: the initial presenter uses the fixture's physical chain")) return 1;
      UINT output_count = 0;
      const auto verify_group = [&](UINT interpolations, Output base) {
        const auto first = output_count;
        output_count += interpolations + 1;
        if (!Await([&] { return fixture.presented.load() == output_count; }) || !drain_display(output_count)) return false;
        return fixture.presented.load() == output_count
            && verify_markers(first, interpolations, fixture.app_sources, base, Output::NEW_INTERPOLATION);
      };
      const auto verify_stage = [&](UINT interpolations, UINT receiver_capacity = 0) {
        auto* receiver = owner->window->StagedPresenter();
        DXGI_SWAP_CHAIN_DESC1 actual{};
        const UINT capacity = (receiver_capacity != 0 ? receiver_capacity : interpolations);
        const UINT snapshots = (capacity > 1 ? 3 * (capacity + 1) : 0);
        return receiver != nullptr && owner->window->RetainPhysicalOutput() == physical
            && SUCCEEDED(physical->Chain()->GetDesc1(&actual)) && actual.BufferCount == description.BufferCount
            && fixture.creations == 1 && adapter::QueryDiagnostics(owner).settings.applied_interpolations == interpolations
            && (snapshots == 0 || Await([&] { return receiver->HasWholeGroupCapacity(snapshots); }))
            && !receiver->HasWholeGroupCapacity(snapshots + 1);
      };
      if (cold_capacity == ColdCapacity::HOT_PROFILE_RETURN || legacy_profile_first) {
        const auto initial = (legacy_profile_first ? 1u : 3u);
        if (!check(fixture.initialized_interpolations == std::vector{initial}
                       && fixture.initialization.maxInterpolatedFrames == initial
                       && present(1) == S_OK && fixture.warmed_from_base && verify_group(0, Output::BASE)
                       && verify_stage(initial) && present(1) == S_OK && verify_group(initial, Output::NEW_SDK_BASE),
                   legacy_profile_first ? "cold legacy 2x: the original chain starts with one SDK interpolation"
                                        : "hot profile: the original chain starts with a complete 4x group")) return 1;
        const auto switches = (legacy_profile_first ? std::array{2u, 1u} : std::array{1u, 3u});
        for (const auto interpolations : switches) {
          fixture.requested = interpolations;
          if (!check(present(1) == S_OK && owner->handoff->base_active && physical->CanPresent(owner->handoff->base.Get())
                         && verify_group(0, Output::BASE) && Await([&] { return owner->handoff->ready.load(); }),
                     "hot profile: the host owns the transition B while the replacement initializes")) return 1;
          if (!check(present(1) == S_OK && !owner->handoff->base_active && fixture.warmed_from_base
                         && owner->handoff->setup.runtime == fixture.runtime
                         && fixture.initialization.maxInterpolatedFrames == interpolations
                         && verify_stage(interpolations, legacy_profile_first && interpolations == 2 ? 3u : 0u)
                         && verify_group(0, Output::BASE) && present(1) == S_OK
                         && verify_group(interpolations, Output::NEW_SDK_BASE),
                     "hot profile: the admitted runtime returns the writer at the exact count, with all I and B")) return 1;
        }
        return check(fixture.creations == 1 && fixture.initializations == 3 && fixture.accepted_app_submissions == 8,
                     legacy_profile_first ? "cold legacy 2x: the 2x to 3x to 2x round trip accepts every application source once"
                                          : "hot profile: the 4x to legacy 2x to 4x round trip accepts every application source once") ? 0 : 1;
      }
      if (cold_capacity == ColdCapacity::SHARED_PROFILE) {
        constexpr UINT receiver_capacity = 3;
        constexpr UINT snapshots = 3 * (receiver_capacity + 1);
        auto* receiver = owner->window->StagedPresenter();
        auto* sdk_chain = fixture.sdk_chain.Get();
        const auto same_writer = [&] {
          return !owner->handoff->base_active && owner->window != nullptr
              && owner->window->StagedPresenter() == receiver && owner->window->RetainPhysicalOutput() == physical
              && fixture.sdk_chain.Get() == sdk_chain && fixture.context_creations == 1
              && fixture.initializations == 1 && fixture.creations == 1;
        };
        const auto cold = owner->window->ReadSettings();
        if (!check(fixture.initialized_interpolations == std::vector{2u}
                       && fixture.initialization.maxInterpolatedFrames == receiver_capacity
                       && cold.initialized_max_interpolations == receiver_capacity && cold.requested.interpolations == 2
                       && cold.applied_interpolations == 2 && fixture.sdk_interpolations == 2
                       && fixture.interpolation_requests == std::vector{2u},
                   "shared capacity: init submits two I, SDK reports three, and the cold setter selects two")) return 1;
        if (!check(receiver != nullptr && same_writer() && cold.managed_receiver_interpolations == receiver_capacity,
                   "shared capacity: cold 3x reserves receiver space for three I")) {
          std::printf("shared capacity: cold receiver=%u, expected=%u\n",
                      cold.managed_receiver_interpolations, receiver_capacity);
          return 1;
        }
        if (!check(cold.device_max_interpolations == receiver_capacity
                       && receiver->HasWholeGroupCapacity(snapshots) && !receiver->HasWholeGroupCapacity(snapshots + 1),
                   "shared capacity: the SDK and receiver both hold a complete 4x group")) return 1;

        for (const UINT interpolations : std::array{2u, 3u, 2u}) {
          if (!check(Await([&] { return receiver->HasWholeGroupCapacity(snapshots); }),
                     "shared capacity: the prior source groups release their snapshots before the next setting")) return 1;
          fixture.requested = interpolations;
          if (!check(present(1) == S_OK && same_writer() && fixture.warmed_from_base
                         && !fixture.scheduled_interpolation && fixture.status.framesPresented == 1
                         && verify_group(0, Output::BASE),
                     "shared capacity: each setting warms with exactly one source B on the original chain")) return 1;
          const auto settings = adapter::QueryDiagnostics(owner).settings;
          if (!check(settings.interpolation_state == sdk::SettingState::APPLIED
                         && settings.requested.interpolations == interpolations
                         && settings.applied_interpolations == interpolations && fixture.sdk_interpolations == interpolations
                         && settings.managed_receiver_interpolations == receiver_capacity,
                     "shared capacity: the requested count applies on the existing SDK context")) return 1;
          for (UINT group = 0; group < 2; ++group) {
            if (!check(present(1) == S_OK && same_writer() && fixture.scheduled_interpolation
                           && fixture.status.framesPresented == interpolations + 1
                           && verify_group(interpolations, Output::NEW_SDK_BASE),
                       "shared capacity: each source delivers its own marked I and B in order")) return 1;
          }
        }
        return check(fixture.interpolation_requests == std::vector{2u, 3u, 2u}
                         && fixture.app_sources == 9 && fixture.app_submissions == 9
                         && fixture.accepted_app_submissions == 9 && output_count == 23 && fixture.presented.load() == output_count,
                     "shared capacity: one context receives the three selections and every source B once") ? 0 : 1;
      }
      // A nonzero sync interval keeps deadline decisions out of this capacity
      // test while still taking the real SDK confirmation and staged copy path.
      const auto reject_capacity = [&](UINT interpolations, UINT initialization_count) {
        fixture.requested = interpolations;
        if (present(1) != S_OK || !verify_group(0, Output::BASE)
            || !Await([&] { return owner->handoff->ready.load(); })) return false;
        if (present(1) != S_OK || !verify_group(0, Output::BASE)
            || !adapter::SelectBase(owner, {.interpolations = interpolations})) return false;
        const auto diagnostics = adapter::QueryDiagnostics(owner);
        return owner->handoff->base_active && owner->window == nullptr && !owner->handoff->worker.joinable()
            && fixture.initializations == initialization_count
            && diagnostics.settings.requested.interpolations == interpolations
            && diagnostics.settings.interpolation_state == sdk::SettingState::SDK_REJECTED
            && diagnostics.settings.applied_interpolations == 0 && !diagnostics.settings.last_sdk_count_valid
            && !diagnostics.submission.present_status_valid;
      };
      const auto initializations_before_refusal = fixture.initializations.load();
      if (cold_capacity == ColdCapacity::READBACK_LIMIT) {
        if (!check(reject_capacity(4, initializations_before_refusal),
                   "cold capacity: a low readback starts in host B on the original chain")) return 1;
      } else {
        if (!check(present(1) == S_OK && fixture.warmed_from_base && verify_group(0, Output::BASE) && verify_stage(1),
                   "multiplier: initial 2x warms on the original chain without snapshots")) return 1;
        const auto sources_before_test = fixture.app_sources;
        const auto submissions_before_test = fixture.app_submissions;
        if (!check(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && fixture.app_sources == sources_before_test
                       && fixture.app_submissions == submissions_before_test && fixture.presented.load() == output_count,
                   "legacy 2x: Present TEST leaves the source and physical output counters unchanged")) return 1;
        if (!check(present(1) == S_OK && verify_group(1, Output::NEW_SDK_BASE) && verify_stage(1)
                       && adapter::QueryDiagnostics(owner).settings.last_sdk_interpolations == 1
                       && fixture.context_creations == 1 && fixture.accepted_app_submissions == sources_before_test + 1
                       && fixture.native_queue_requests == 0 && !owner->window->UsesNativeOutput(),
                   "legacy 2x: one application Present sends one I and one B without a rebuild")) return 1;
        if (cold_capacity == ColdCapacity::DEVICE_LIMIT) {
          const auto fallback = adapter::QueryDiagnostics(owner).settings;
          if (!check(fallback.requested.interpolations == 5 && fallback.device_max_interpolations == 4
                         && fallback.initialized_max_interpolations == 1 && fixture.initializations == 1
                         && fallback.interpolation_state == sdk::SettingState::UNSUPPORTED,
                     "cold capacity: a 6x request over the device limit preserves managed 2x on the original chain")) return 1;
          fixture.max_supported_interpolations = 3;
          if (!check(reject_capacity(4, initializations_before_refusal)
                         && adapter::QueryDiagnostics(owner).settings.interpolation_result
                                == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED,
                     "hot capacity: 5x over the device limit is refused with no same-request rebuild while host B continues")) return 1;
          fixture.max_supported_interpolations = 5;
        } else if (cold_capacity == ColdCapacity::FORMAT_LIMIT) {
          const auto fallback = adapter::QueryDiagnostics(owner).settings;
          if (!check(fallback.requested.interpolations == 5 && fallback.initialized_max_interpolations == 1
                         && fallback.interpolation_state == sdk::SettingState::UNSUPPORTED && fixture.initializations == 1,
                     "cold capacity: an exact 6x request above the format limit starts a managed 2x fallback")) return 1;
        } else if (!verify_in_place_switch) {
          fixture.format_max_interpolations = 4;
          if (!check(reject_capacity(5, initializations_before_refusal),
                     "hot capacity: 6x above the format limit keeps host B without building a mismatched receiver")) return 1;
          fixture.format_max_interpolations.reset();
          fixture.readback_max_interpolations = 3;
          if (!check(reject_capacity(4, initializations_before_refusal + 1),
                     "hot capacity: a lower successful 5x readback leaves host B active without a same-request rebuild")) return 1;
        }
      }
      if (owner->handoff->base_active && cold_capacity != ColdCapacity::DEVICE_LIMIT) {
        const auto rejected_selection = owner->handoff->replacement->ReadSettings();
        if (!check(rejected_selection.initialized_max_interpolations == 3 && rejected_selection.applied_interpolations == 3
                       && rejected_selection.managed_receiver_interpolations == 4,
                   "capacity refusal: the replacement retains its SDK selection separately from host B")) return 1;
      }
      fixture.format_max_interpolations.reset();
      fixture.readback_max_interpolations.reset();
      for (const UINT interpolations : std::array{2u, 3u, 4u, 5u, 1u}) {
        if (cold_capacity != ColdCapacity::EXACT && interpolations > 3) break;
        std::printf("hot multiplier: requesting %ux\n", interpolations + 1);
        const auto initializations = fixture.initializations.load();
        fixture.requested = interpolations;
        if (interpolations == 2) {
          if (!check(SUCCEEDED(fixture.display_queue->Wait(fixture.block_old.Get(), 1)) && present(1) == S_OK
                         && Await([&] { return fixture.presented.load() == output_count + 1; }),
                     "hot multiplier: the physical chain accepts the transition B before its display copy retires")) return 1;
          if (!check(Await([&] {
                        return owner->handoff->ready.load()
                            && !adapter::SelectBase(owner, {.interpolations = interpolations});
                      }) && !owner->handoff->base_active && fixture.block_old->GetCompletedValue() == 0,
                     "hot multiplier: handback uses an accepted B boundary with the previous display fence still held")) return 1;
          if (!check(SUCCEEDED(fixture.block_old->Signal(1)) && verify_group(0, Output::BASE),
                     "hot multiplier: the original queue keeps that B in order after handback")) return 1;
        } else {
          if (!check(present(1) == S_OK && owner->handoff->base_active && verify_group(0, Output::BASE),
                     "hot multiplier: the host delivers the transition base once on the original chain")) return 1;
          if (!check(Await([&] { return owner->handoff->ready.load(); }),
                     "hot multiplier: replacement becomes ready off the application queue")) return 1;
        }
        if (!check(present(1) == S_OK
                       && !owner->handoff->base_active && fixture.warmed_from_base && verify_group(0, Output::BASE)
                       && fixture.initializations == initializations + 1 && verify_stage(interpolations),
                   "hot multiplier: the replacement warms with a new base and the exact snapshot capacity")) return 1;
        if (interpolations > 1) {
          const auto callbacks = fixture.synchronous_callbacks;
          const auto result = present(1);
          if (!check(result == S_OK && fixture.scheduled_interpolation
                         && fixture.synchronous_callbacks == callbacks + interpolations + 1
                         && fixture.status.framesPresented == interpolations + 1
                         && verify_group(interpolations, Output::NEW_SDK_BASE),
                     "hot multiplier: physical receiver records each distinct mock Intel I followed by its B")) {
            std::printf("hot %ux receipt: Present=0x%08lx scheduled=%u mock_count=%u callbacks=%u/%u "
                        "sdk_frames=%u physical=%u\n", interpolations + 1, static_cast<unsigned long>(result),
                        fixture.scheduled_interpolation ? 1u : 0u, fixture.sdk_interpolations,
                        fixture.synchronous_callbacks - callbacks, interpolations + 1, fixture.status.framesPresented,
                        fixture.presented.load());
            return 1;
          }
        }
        if (verify_in_place_switch && interpolations == 3) break;
      }
      if (cold_capacity == ColdCapacity::EXACT && !verify_in_place_switch) {
        auto borrowed_receiver = fixture.sdk_chain;
        const auto initializations = fixture.initializations.load();
        fixture.defer_next_borrowed_base = true;
        if (!check(present(1) == S_OK && fixture.scheduled_interpolation && fixture.borrowed_base_source == fixture.app_sources
                       && adapter::QueryDiagnostics(owner).settings.last_sdk_interpolations == 1
                       && Await([&] { return fixture.presented.load() == output_count + 1; }),
                   "return to 2x: the first borrowed I reaches the chain with its B callback still pending")) return 1;
        const auto late_source = fixture.app_sources;
        fixture.defer_next_borrowed_base = true;
        fixture.hold_borrowed_retirement = true;
        if (!check(present(1) == S_OK && fixture.async_base_result == S_OK && fixture.scheduled_interpolation
                       && fixture.borrowed_base_source == fixture.app_sources && !owner->handoff->base_active
                       && fixture.initializations == initializations && fixture.sdk_chain.Get() == borrowed_receiver.Get()
                       && Await([&] { return fixture.presented.load() == output_count + 3; }) && drain_display(output_count + 3)
                       && verify_markers(output_count, 1, late_source, Output::NEW_SDK_BASE, Output::NEW_INTERPOLATION)
                       && verify_markers(output_count + 2, 0, Fixture::INTERPOLATION_MARKER,
                                         Output::NEW_INTERPOLATION, Output::UNEXPECTED),
                   "return to 2x: an async borrowed B can arrive in the next source before its I without a rebuild")) return 1;
        output_count += 3;
        const auto retiring_source = fixture.app_sources;
        fixture.requested = 2;
        if (!check(present(1) == S_OK && owner->handoff->base_active
                       && fixture.block_old->GetCompletedValue() == 1
                       && fixture.AdmitTagged(Output::NEW_SDK_BASE, 1, 0, borrowed_receiver.Get()) == DXGI_ERROR_INVALID_CALL
                       && Await([&] { return fixture.presented.load() == output_count + 2; }) && drain_display(output_count + 2)
                       && verify_markers(output_count, 0, retiring_source, Output::BASE, Output::UNEXPECTED)
                       && verify_markers(output_count + 1, 0, fixture.app_sources, Output::BASE, Output::UNEXPECTED),
                   "exit 2x: host sends pending B, then the next source, on the original chain while FG retirement is held")) return 1;
        output_count += 2;
        fixture.borrowed_base_source = 0;
        borrowed_receiver.Reset();
        if (!check(SUCCEEDED(fixture.block_old->Signal(2)), "exit 2x: release the old producer for retirement")) return 1;
        if (!check(Await([&] {
                       return owner->handoff->ready.load() && !adapter::SelectBase(owner, {.interpolations = 2});
                     }) && !owner->handoff->base_active && present(1) == S_OK && verify_stage(2)
                       && fixture.warmed_from_base && verify_group(0, Output::BASE) && present(1) == S_OK
                       && fixture.scheduled_interpolation && verify_group(2, Output::NEW_SDK_BASE),
                   "exit 2x: the same physical chain warms and resumes a complete 3x group")) return 1;
      }
      if (verify_in_place_switch) {
        auto* receiver = owner->window->StagedPresenter();
        auto* sdk_chain = fixture.sdk_chain.Get();
        const auto initializations = fixture.initializations.load();
        const auto same_writer = [&] {
          return !owner->handoff->base_active && owner->window != nullptr
              && owner->window->StagedPresenter() == receiver && owner->window->RetainPhysicalOutput() == physical
              && fixture.sdk_chain.Get() == sdk_chain && fixture.initializations == initializations && fixture.creations == 1;
        };
        auto setter_calls = fixture.interpolation_requests.size();
        for (const UINT interpolations : std::array{2u, 3u}) {
          std::printf("in-place multiplier: requesting %ux\n", interpolations + 1);
          if (!check(receiver != nullptr && same_writer() && !receiver->HasUnsettledOutputRange()
                         && !receiver->HasUnacceptedBase() && receiver->AdmittedSequence() == receiver->SubmittedSequence()
                         && Await([&] { return receiver->HasWholeGroupCapacity(3 * 4); }),
                     "in-place multiplier: the old group is confirmed and submitted on the 4x receiver")) return 1;

          fixture.requested = interpolations;
          ++setter_calls;
          if (!check(present(1) == S_OK && same_writer() && fixture.interpolation_requests.size() == setter_calls
                         && fixture.interpolation_requests.back() == interpolations && fixture.sdk_interpolations == interpolations,
                     "in-place multiplier: the production settings path calls the SDK setter on the existing context")) return 1;
          const auto selection = adapter::QueryDiagnostics(owner).settings;
          if (!check(selection.interpolation_state == sdk::SettingState::APPLIED
                         && selection.applied_interpolations == interpolations && selection.initialized_max_interpolations == 3
                         && selection.managed_receiver_interpolations == 3 && fixture.warmed_from_base
                         && !fixture.scheduled_interpolation && fixture.status.framesPresented == 1
                         && verify_group(0, Output::BASE),
                     "in-place multiplier: the new rate warms with one B and retains 4x capacity")) return 1;

          for (UINT group = 0; group < 2; ++group) {
            if (!check(present(1) == S_OK && same_writer() && fixture.interpolation_requests.size() == setter_calls
                           && fixture.scheduled_interpolation && fixture.status.framesPresented == interpolations + 1
                           && verify_group(interpolations, Output::NEW_SDK_BASE),
                       "in-place multiplier: the same writer sends distinct I followed by its source B")) return 1;
          }
        }
      }
      return check(fixture.accepted_app_submissions == fixture.app_sources,
                   "hot multiplier: all application sources are accepted once") ? 0 : 1;
    }
    if (staged_4x) {
      constexpr UINT group_size = 4;
      constexpr UINT held_groups = 3;
      constexpr UINT sources = held_groups + 2;  // Warmup, held groups, and the next source.
      auto* receiver = owner->window->StagedPresenter();
      if (!check(receiver != nullptr && owner->window->ReadSettings().applied_interpolations == group_size - 1,
                 "staged 4x: the production owner selects independently paced output")) return 1;
      if (!check(present() == S_OK && fixture.warmed_from_base
                     && Await([&] { return fixture.presented.load() == 1; }) && drain_display(1)
                     && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
                     && Await([&] {
                          return fixture.old_progress->GetCompletedValue() == 1
                              && receiver->HasWholeGroupCapacity(held_groups * group_size);
                        })
                     && SUCCEEDED(fixture.generation_queue->Wait(fixture.block_old.Get(), 1)),
                 "staged 4x: B1 is retired before the old producer gate closes")) return 1;

      // A regression can block either API. Open the gate on timeout so the
      // original thread and the fixture still retire their queued writes.
      const auto returns_while_held = [&](auto call, HRESULT expected) {
        std::atomic<HRESULT> result{E_PENDING};
        std::jthread attempt([&] { result.store(call()); });
        if (!Await([&] { return result.load() != E_PENDING; })) {
          fixture.block_old->Signal(1);
          return false;
        }
        return result.load() == expected && fixture.block_old->GetCompletedValue() == 0
            && fixture.old_progress->GetCompletedValue() == 1;
      };
      const auto only_base_pixels = [&](UINT count) {
        std::lock_guard lock(fixture.output_mutex);
        if (fixture.presented.load() != count) return false;
        const D3D12_RANGE read_range{0, count * Fixture::MARKER_STRIDE};
        void* mapped = nullptr;
        if (FAILED(fixture.readback_markers->Map(0, &read_range, &mapped))) return false;
        const auto* markers = static_cast<const uint8_t*>(mapped);
        bool ordered = true;
        for (UINT index = 0; index < count; ++index) {
          ordered &= fixture.physical_outputs[index] == Output::BASE && markers[index * Fixture::MARKER_STRIDE] == index + 1;
        }
        const D3D12_RANGE no_writes{0, 0};
        fixture.readback_markers->Unmap(0, &no_writes);
        return ordered;
      };
      const auto retire_old_producer = [&](UINT count) {
        return SUCCEEDED(fixture.block_old->Signal(1))
            && Await([&] { return owner->handoff->ready.load(std::memory_order_acquire); })
            && fixture.old_progress->GetCompletedValue() == 2 && fixture.initializations == 2
            && fixture.presented.load() == count && fixture.old_physical_attempts.load() == 0;
      };
      if (staged_retry) {
        constexpr UINT interval = 1;
        constexpr UINT flags = DXGI_PRESENT_DO_NOT_WAIT;
        const auto application_index = frontend->GetCurrentBackBufferIndex();
        const auto retry = [&] { return frontend->Present(interval, flags); };
        const auto retained_is_pending = [&] {
          const auto& base = owner->handoff->retry_base;
          return owner->handoff->base_active && base.image != nullptr && base.source_sequence == 2
              && base.interval == interval && base.flags == flags && owner->pending && owner->retry_flags == flags
              && fixture.app_sources == 2 && fixture.accepted_app_submissions == 1 && fixture.presented.load() == 1
              && frontend->GetCurrentBackBufferIndex() == application_index;
        };
        if (!check(returns_while_held([&] { return present(interval, flags); }, DXGI_ERROR_WAS_STILL_DRAWING)
                       && fixture.old_proxy_result == DXGI_ERROR_WAS_STILL_DRAWING && fixture.interpolation_admission == S_OK
                       && fixture.retry_sdk_presents == 1 && fixture.app_sources == 2 && fixture.accepted_app_submissions == 1
                       && owner->pending && owner->retry_flags == flags && fixture.presented.load() == 1
                       && frontend->GetCurrentBackBufferIndex() == application_index,
                   "staged retry: the SDK returns WAS after accepting I, leaving the original application source pending")) return 1;
        if (managed_dx11_retry) {
          fixture.requested = 2;
          if (!check(!Fixture::SelectWithFlags(owner, 0) && !owner->handoff->base_active
                         && owner->handoff->retry_base.image == nullptr,
                     "managed DX11 retry: mismatched flags leave the pending request with the original writer")) return 1;
          if (!check(Fixture::SelectWithFlags(owner, flags) && retained_is_pending(),
                     "managed DX11 retry: SelectBase preserves the original interval, flags and B on writer transfer")) return 1;
        }
        const auto lookups_before_retry = fixture.physical_buffer_lookups.load();
        if (!check(owner->receipt.first_read_fence != nullptr && Await([&] {
                     return owner->receipt.first_read_fence->GetCompletedValue() >= owner->receipt.first_read_value;
                   }) && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 2))
                       && returns_while_held(retry, DXGI_ERROR_WAS_STILL_DRAWING) && retained_is_pending()
                       && drain_display(2),
                   "staged retry: the first host attempt keeps B pending while the display copy retires")) return 1;
        // The copy may have finished during the first host attempt. Stop at
        // the first actual physical WAS in either case.
        if (!check((!fixture.retained_present_arguments.empty() || returns_while_held(retry, DXGI_ERROR_WAS_STILL_DRAWING))
                       && retained_is_pending() && fixture.physical_buffer_lookups.load() == lookups_before_retry + 1
                       && fixture.retained_present_arguments == std::vector{std::pair{interval, flags}},
                   "staged retry: physical WAS retains the same base, flags, and application buffer for another attempt")) return 1;
        HRESULT late_i = E_PENDING, late_b = E_PENDING;
        {
          // The held producer keeps the old receiver alive after it loses the writer.
          std::jthread callback([&] {
            late_i = fixture.AdmitTagged(Output::OLD_INTERPOLATION, interval, 0, receiver);
            late_b = fixture.AdmitTagged(Output::OLD_SDK_BASE, interval, 0, receiver);
          });
        }
        if (!check(late_i == DXGI_ERROR_INVALID_CALL && late_b == DXGI_ERROR_INVALID_CALL
                       && fixture.old_physical_attempts.load() == 0
                       && returns_while_held(retry, S_OK) && fixture.retry_sdk_presents == 1
                       && fixture.app_sources == 2 && fixture.accepted_app_submissions == 2
                       && owner->status.accepted_app_presents == 2 && owner->status.last_source_sequence == 2
                       && !owner->pending && !owner->retry_flags.has_value() && owner->handoff->retry_base.image == nullptr
                       && frontend->GetCurrentBackBufferIndex() == (application_index + 1) % description.BufferCount
                       && fixture.retained_present_arguments == std::vector{std::pair{interval, flags}, std::pair{interval, flags}}
                       && fixture.physical_buffer_lookups.load() == lookups_before_retry + 1
                       && drain_display(3) && only_base_pixels(2) && fixture.creations == 1,
                   "staged retry: delayed I and B are rejected and the original chain accepts B2 once on physical S_OK")) return 1;
        return check(retire_old_producer(2), "staged retry: old retirement adds no physical output") ? 0 : 1;
      }
      for (UINT group = 1; group <= held_groups; ++group) {
        if (!check(receiver->HasWholeGroupCapacity(group_size) && returns_while_held(present, S_OK)
                       && fixture.synchronous_callbacks == group * group_size && !receiver->HasUnsettledOutputRange()
                       && fixture.presented.load() == 1,
                   "snapshot saturation: a full SDK group fits and confirms while the producer fence is held")) return 1;
      }
      if (!check(!receiver->HasWholeGroupCapacity(group_size) && !receiver->HasWholeGroupCapacity(1)
                     && receiver->Failure() == S_OK
                     && !receiver->HasUnsettledOutputRange() && owner->window->NeedsBaseHandoff(true),
                 "snapshot saturation: three settled SDK groups fill the pool and the Window selects B")) return 1;
      const auto saturated_slot = receiver->GetCurrentBackBufferIndex();
      if (!check(SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 2))
                     && returns_while_held([&] { return receiver->Present(0, 0); }, DXGI_ERROR_WAS_STILL_DRAWING)
                     && receiver->Failure() == S_OK && receiver->GetCurrentBackBufferIndex() == saturated_slot,
                 "snapshot saturation: the thirteenth callback with blocking flags returns WAS_STILL_DRAWING without accepting output")) return 1;
      if (!check(returns_while_held(present, S_OK) && owner->handoff->base_active
                     && fixture.synchronous_callbacks == held_groups * group_size
                     && fixture.accepted_app_submissions == sources
                     && Await([&] { return fixture.presented.load() >= sources; }) && drain_display(sources)
                     && fixture.old_progress->GetCompletedValue() == 1 && fixture.creations == 1,
                 "snapshot saturation: the next source bypasses the full FG lane and completes all B on the original chain")) return 1;
      if (!check(only_base_pixels(sources), "snapshot saturation: exactly B1 through B5, once each and in order")) return 1;
      return check(retire_old_producer(sources),
                   "snapshot saturation: the old writer retires after fence release without presenting old I") ? 0 : 1;
    }
    const bool confirmation_capacity = (old_callbacks == OldCallbacks::SYNCHRONOUS_FOUR);
    if (present_status != PresentStatus::NORMAL || confirmation_capacity) {
      if (confirmation_capacity) {
        std::printf("confirmation capacity: %u slots, entering one SDK Present with synchronous I -> I -> I -> B\n",
                    description.BufferCount);
      } else {
        std::printf("unresolved status: %s, old callbacks=%s, old B receiver=%s\n",
                    present_status == PresentStatus::MISSING ? "missing" : "zero",
                    old_callbacks == OldCallbacks::BASE ? "B" : "I -> async B",
                    backpressure_old_base ? "backpressure" : "accept");
      }
      if (!check(present() == S_OK && fixture.warmed_from_base
                && Await([&] { return fixture.presented.load() == 1; }) && drain_display(1),
            "host B recovery: old context warms with B1")) return 1;
      if (!confirmation_capacity) {
        owner->next_present_id = std::numeric_limits<uint32_t>::max();
      }
      const auto enter = std::chrono::steady_clock::now();
      const auto fault = present();
      if (confirmation_capacity) {
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - enter).count();
        std::printf("confirmation capacity receipt: proxy=0x%08lx app=0x%08lx callbacks=%u status_count=%u elapsed_ms=%lld\n",
                    static_cast<unsigned long>(fixture.old_proxy_result), static_cast<unsigned long>(fault),
                    fixture.synchronous_callbacks, fixture.status.framesPresented, static_cast<long long>(elapsed_ms));
        if (!check(fault == S_OK && fixture.old_proxy_result == S_OK && fixture.synchronous_callbacks == 4
                  && fixture.status.framesPresented == 4 && fixture.status.isFrameGenEnabled != 0 && elapsed_ms < 4000,
              "confirmation capacity: all four synchronous callbacks return and production Present completes within 4s")) {
          return 1;
        }
      } else {
        std::printf("unresolved status receipt: proxy=0x%08lx app=0x%08lx async_B=0x%08lx old_fence=%llu"
                    " attempts_before_status=%u physical_at_return=%u\n",
                    static_cast<unsigned long>(fixture.old_proxy_result), static_cast<unsigned long>(fault),
                    static_cast<unsigned long>(fixture.async_base_result),
                    static_cast<unsigned long long>(fixture.old_progress->GetCompletedValue()),
                    fixture.attempts_before_status, fixture.presented.load());
        if (!check(fault == S_OK && fixture.old_proxy_result == S_OK && fixture.observed_enabled_status
                  && fixture.producer_ready_before_status
                  && (old_callbacks == OldCallbacks::BASE
                      || (fixture.interpolation_admission == S_OK && fixture.async_base_result == S_OK)),
              "unresolved status: proxy S_OK, enabled FG and real staged callbacks precede the bad status")) return 1;
      }

      // Leave the application idle after S_OK so a subsequent application
      // source cannot accidentally make the lost B appear to be recovered.
      const bool delivered_b2 = Await([&] { return fixture.presented.load() >= 2; }, std::chrono::milliseconds(500));
      check(delivered_b2 && fixture.presented.load() == 2 && fixture.app_sources == 2 && drain_display(2),
            "host B recovery: B2 reaches the original receiver before any next application source");
      bool replacement_warmed = false;
      bool following_sources_accepted = true;
      for (UINT source = 3; source <= 8 && !replacement_warmed; ++source) {
        if (present() != S_OK) {
          following_sources_accepted = false;
          break;
        }
        replacement_warmed = (fixture.initializations == 2 && fixture.warmed_from_base);
        // Drain a fence behind the accepted application work. If a B was
        // lost, keep waiting for subsequent work and report the pixel gap.
        const auto minimum_outputs = (delivered_b2 ? source : source - 1);
        if (!Await([&] { return fixture.presented.load() >= minimum_outputs; }) || !drain_display(source)) {
          following_sources_accepted = false;
          break;
        }
      }
      const UINT warmup_source = fixture.app_sources;
      check(following_sources_accepted && replacement_warmed && fixture.initializations == 2 && fixture.creations == 1,
            "host B recovery: the replacement warms and accepts a new source on the same receiver");
      if (replacement_warmed) {
        const auto group = present();
        const bool new_base_reached_receiver = Await([&] {
          std::lock_guard lock(fixture.output_mutex);
          const auto count = fixture.presented.load();
          return count != 0 && fixture.physical_outputs[count - 1] == Output::NEW_SDK_BASE;
        });
        check(group == S_OK && fixture.scheduled_interpolation && fixture.interpolation_admission == S_OK
                  && new_base_reached_receiver && drain_display(10),
              "host B recovery: the new generation registers another source and emits I then B");
      }
      {
        std::lock_guard lock(fixture.output_mutex);
        void* mapped = nullptr;
        const UINT count = fixture.presented.load();
        const D3D12_RANGE read_range{0, count * Fixture::MARKER_STRIDE};
        if (!check(SUCCEEDED(fixture.readback_markers->Map(0, &read_range, &mapped)),
              "host B recovery: physical backbuffer markers are readable")) return 1;
        const auto* markers = static_cast<const uint8_t*>(mapped);
        UINT next_base = 1;
        UINT new_interpolations = 0;
        bool ordered = true;
        std::printf("host B recovery physical (output:pixel):");
        for (UINT index = 0; index < count; ++index) {
          const auto output = fixture.physical_outputs[index];
          const auto marker = markers[index * Fixture::MARKER_STRIDE];
          std::printf(" %u:%u", static_cast<unsigned>(output), static_cast<unsigned>(marker));
          if (output == Output::NEW_INTERPOLATION) {
            ++new_interpolations;
            ordered &= next_base == warmup_source + 1 && marker == Fixture::INTERPOLATION_MARKER;
          } else {
            ordered &= (output == Output::BASE || output == Output::OLD_SDK_BASE || output == Output::NEW_SDK_BASE)
                && marker == next_base++;
          }
        }
        std::printf("; accepted_app=%u\n", fixture.accepted_app_submissions);
        const D3D12_RANGE no_writes{0, 0};
        fixture.readback_markers->Unmap(0, &no_writes);
        if (confirmation_capacity) {
          ordered &= fixture.old_physical_attempts.load() == 0 && fixture.physical_outputs[1] == Output::BASE;
        }
        check(ordered && next_base == fixture.app_sources + 1 && new_interpolations == 1
                  && fixture.accepted_app_submissions == fixture.app_sources && fixture.creations == 1,
              "host B recovery: every physical B source appears exactly once in order, with only the new I");
      }
      return failures == 0 ? 0 : 1;
    }
    if (!check(present() == S_OK && fixture.warmed_from_base
              && Await([&] { return fixture.presented.load() == 1; }) && drain_display(1),
          "pending-I case: old context warms with one B")) return 1;
    // Fast-forward the counter and let production accept and advance its final ID.
    owner->next_present_id = std::numeric_limits<uint32_t>::max();
    if (!check(present() == S_OK && owner->next_present_id == 0 && fixture.scheduled_interpolation
              && (fixture.backpressure_old_interpolation || fixture.old_wait_enqueued.load())
              && fixture.interpolation_admission == S_OK && fixture.status.isFrameGenEnabled != 0
              && fixture.status.framesPresented == 2 && fixture.delayed_sdk_base && fixture.presented.load() == 1,
          "pending-I case: final old ID reports I and B before B is admitted and neither has reached DXGI")) return 1;
    if (fixture.backpressure_old_interpolation) {
      const bool retried_old_i = Await([&] {
        std::lock_guard lock(fixture.output_mutex);
        return fixture.blocked_interpolation.attempts >= 2
            && (fixture.blocked_interpolation.flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
      });
      if (!check(retried_old_i && drain_display(2),
            "physical backpressure: confirmed old I retries the same receiver with DO_NOT_WAIT")) return 1;
    }
    if (!check(fixture.AdmitTagged(Output::OLD_SDK_BASE, 0, 0) == S_OK
              // In the physical case the GPU has already produced I and B.
              // Hold only subsequent retirement, leaving DXGI as the I blocker.
              && (!fixture.backpressure_old_interpolation
                  || SUCCEEDED(fixture.generation_queue->Wait(fixture.block_old.Get(), 1)))
              && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
              && drain_display(3) && fixture.presented.load() == 1 && fixture.old_progress->GetCompletedValue() == 0,
          "pending-I case: delayed old SDK B is admitted behind old I; neither is physically accepted")) return 1;
    const auto handoff_result = present();
    std::printf("pending-I handoff: Present=0x%08lx, app_sources=%u, app_accepted=%u, physical=%u, old_fence=%llu\n",
                static_cast<unsigned long>(handoff_result), fixture.app_sources, fixture.accepted_app_submissions,
                fixture.presented.load(), static_cast<unsigned long long>(fixture.old_progress->GetCompletedValue()));
    if (!check(handoff_result == S_OK && owner->handoff->base_active,
          "pending-I case: the next application Present switches to host B")) return 1;

    // Wrap the frontend's independent B slots while the old FG reader is held.
    constexpr UINT last_base = 7;
    for (UINT source = 3; source <= last_base; ++source) {
      if (source > 3 && !check(present() == S_OK, "pending-I case: host B Present succeeds")) return 1;
      const bool advanced = Await([&] { return fixture.presented.load() >= source
                                              && fixture.application_progress->GetCompletedValue() == source; });
      if (!check(advanced && fixture.presented.load() == source && fixture.app_sources == source
                && fixture.app_submissions == source && fixture.accepted_app_submissions == source && fixture.initializations == 1
                && fixture.old_progress->GetCompletedValue() == 0,
            "pending-I case: app callback, app fence and physical B advance with old FG held")) {
        std::printf("pending-I gated B: expected=%u, physical=%u, app_accepted=%u, app_fence=%llu, old_fence=%llu\n",
                    source, fixture.presented.load(), fixture.accepted_app_submissions,
                    static_cast<unsigned long long>(fixture.application_progress->GetCompletedValue()),
                    static_cast<unsigned long long>(fixture.old_progress->GetCompletedValue()));
        return 1;
      }
    }
    if (!check(drain_display(4) && fixture.old_progress->GetCompletedValue() == 0,
          "pending-I case: display queue completes host B copies with old FG held")) return 1;
    if (!check(SUCCEEDED(fixture.block_old->Signal(1)) && Await([&] { return owner->handoff->ready.load(); })
              && fixture.old_progress->GetCompletedValue() == 1 && fixture.presented.load() == last_base,
          "pending-I case: old SDK I and B never reach the receiver after their gate is released")) return 1;
    UINT old_i_attempts_at_retirement = 0;
    {
      std::lock_guard lock(fixture.output_mutex);
      old_i_attempts_at_retirement = fixture.blocked_interpolation.attempts;
    }
    UINT warmup_source = last_base;
    for (UINT step = 0; step < 4 && owner->handoff->base_active; ++step) {
      ++warmup_source;
      if (present() != S_OK || !Await([&] { return fixture.presented.load() == warmup_source; })) break;
    }
    if (!check(!owner->handoff->base_active && fixture.warmed_from_base && fixture.presented.load() == warmup_source
              && fixture.initializations == 2 && fixture.creations == 1,
          "pending-I case: replacement warms with one B on the original receiver")) return 1;
    if (!check(present() == S_OK && fixture.scheduled_interpolation && fixture.interpolation_admission == S_OK
              && Await([&] { return fixture.presented.load() == warmup_source + 2; }) && drain_display(5),
          "pending-I case: next legal source delivers tagged new I before its matching SDK B")) return 1;
    {
      std::lock_guard lock(fixture.output_mutex);
      void* mapped = nullptr;
      const D3D12_RANGE read_range{0, fixture.presented.load() * Fixture::MARKER_STRIDE};
      if (!check(SUCCEEDED(fixture.readback_markers->Map(0, &read_range, &mapped)),
            "pending-I case: physical B marker readback is available")) return 1;
      const auto* markers = static_cast<const uint8_t*>(mapped);
      bool ordered = fixture.presented.load() == warmup_source + 2;
      std::printf("pending-I physical B source markers:");
      for (UINT index = 0; index < warmup_source; ++index) {
        const auto marker = markers[index * Fixture::MARKER_STRIDE];
        std::printf(" %u", static_cast<unsigned>(marker));
        ordered &= fixture.physical_outputs[index] == Output::BASE && marker == index + 1;
      }
      std::printf("; followed by new SDK I -> B\n");
      if (fixture.backpressure_old_interpolation) {
        std::printf("physical backpressure: buffers=%u old_I_busy=%u last_flags=0x%x new_I_pixel=%u new_B_pixel=%u\n",
                    description.BufferCount, fixture.blocked_interpolation.attempts, fixture.blocked_interpolation.flags,
                    static_cast<unsigned>(markers[warmup_source * Fixture::MARKER_STRIDE]),
                    static_cast<unsigned>(markers[(warmup_source + 1) * Fixture::MARKER_STRIDE]));
        ordered &= fixture.blocked_interpolation.attempts == old_i_attempts_at_retirement
            && markers[warmup_source * Fixture::MARKER_STRIDE] == Fixture::INTERPOLATION_MARKER
            && markers[(warmup_source + 1) * Fixture::MARKER_STRIDE] == warmup_source + 1;
      }
      const D3D12_RANGE no_writes{0, 0};
      fixture.readback_markers->Unmap(0, &no_writes);
      check(ordered && fixture.physical_outputs[warmup_source] == Output::NEW_INTERPOLATION
                && fixture.physical_outputs[warmup_source + 1] == Output::NEW_SDK_BASE
                && fixture.accepted_app_submissions == warmup_source + 1 && fixture.creations == 1,
            fixture.backpressure_old_interpolation
                ? "physical backpressure: the original receiver sees each B once and only the new I"
                : "pending-I case: one physical receiver sees each B once, then only new I");
    }
    return failures == 0 ? 0 : 1;
  }
  if (!check(present() == S_OK && fixture.old_wait_enqueued.load()
            && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
            && fixture.tags.size() == 3 && fixture.warmed_from_base,
        "first B and its copied guides seed FG before the old completion point is held")) return 1;
  if (!check(Await([&] { return fixture.presented.load() == 1; })
            && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 1))
            && Await([&] { return fixture.display_progress->GetCompletedValue() == 1; }),
        "the original stage presents its accepted B before handoff")) return 1;
  auto* old_presenter = fixture.sdk_chain.Get();
  fixture.requested = 2;
  if (!check(present() == S_OK && owner->handoff->base_active,
             "the frontend's next Present switches the original chain to host B on the capacity request")) return 1;
  check(old_presenter->Present(0, 0) == DXGI_ERROR_INVALID_CALL, "the old writer cannot admit another output after handoff");
  check(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && present() == S_OK && present() == S_OK
            && Await([&] { return fixture.application_progress->GetCompletedValue() == 4 && fixture.presented.load() == 4; })
            && fixture.old_progress->GetCompletedValue() == 0 && fixture.initializations == 1,
        "the app callback and three physical B submissions complete while old FG is blocked");

  gate_scope.reset();
  check(Await([&] { return owner->handoff->ready.load(); })
            && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 2))
            && Await([&] { return fixture.display_progress->GetCompletedValue() == 2; })
            && present() == S_OK && !owner->handoff->base_active && fixture.old_progress->GetCompletedValue() == 1
            && fixture.initializations == 2 && fixture.creations == 1,
        "the frontend reattaches the new FG context on its next source after old retirement");
  check(Await([&] { return fixture.presented.load() == 5; }) && fixture.app_sources == 5
            && fixture.tags.size() == 6 && fixture.warmed_from_base,
        "the new FG generation warms from a new B without replaying application history");
  const auto physical = owner->window->RetainPhysicalOutput();
  check(frontend->ResizeBuffers(0, 40, 40, DXGI_FORMAT_UNKNOWN, description.Flags) == S_OK
            && fixture.physical_resizes == 1 && fixture.sdk_resizes == 0
            && fixture.physical_resize.width == 40 && fixture.physical_resize.height == 40
            && owner->handoff->base_active && present() == S_OK
            && Await([&] { return fixture.presented.load() == 6 && owner->handoff->ready.load(); })
            && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 3))
            && Await([&] { return fixture.display_progress->GetCompletedValue() == 3; })
            && present() == S_OK && !owner->handoff->base_active && fixture.initializations == 3
            && fixture.creations == 1 && owner->window->RetainPhysicalOutput() == physical,
        "an actual ResizeBuffers updates the staged target and restores FG on the same physical object");

  const auto drain = [&](uint32_t outputs, uint64_t fence_value) {
    return Await([&] { return fixture.presented.load() == outputs; })
        && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), fence_value))
        && Await([&] { return fixture.display_progress->GetCompletedValue() == fence_value; });
  };
  fixture.requested = 3;
  if (!check(drain(7, 4) && present() == S_OK && drain(8, 5) && !owner->handoff->base_active
                && adapter::QueryDiagnostics(owner).settings.applied_interpolations == 3,
             "the active context reaches 4x before asking for a smaller fixed-capacity mode")) return 1;
  fixture.fixed_interpolation_capacity = true;
  fixture.requested = 2;
  if (!check(present() == S_OK && owner->handoff->base_active && drain(9, 6),
             "an in-range 3x setter refusal leaves the next B on the original physical chain")) return 1;
  if (!check(Await([&] { return owner->handoff->ready.load(); }) && present() == S_OK && drain(10, 7)
                && !owner->handoff->base_active && fixture.initializations == 4 && fixture.creations == 1
                && fixture.warmed_from_base && owner->handoff->setup.runtime == fixture.runtime
                && fixture.initialization.maxInterpolatedFrames == 2
                && adapter::QueryDiagnostics(owner).settings.applied_interpolations == 2,
             "the same loaded runtime and physical chain resume with a fresh B at exact 3x capacity")) return 1;

  fixture.requested = 3;
  if (!check(present() == S_OK && owner->handoff->base_active && drain(11, 8)
                && Await([&] { return owner->handoff->ready.load(); })
                && fixture.initialization.maxInterpolatedFrames == 3,
             "a 4x replacement is ready while the host still owns the physical writer")) return 1;
  fixture.requested = 2;
  if (!check(present() == S_OK && owner->handoff->base_active && drain(12, 9),
             "a superseded 4x replacement cannot take the writer after the request returns to 3x")) return 1;
  check(Await([&] { return owner->handoff->ready.load(); }) && present() == S_OK && drain(13, 10)
            && !owner->handoff->base_active && fixture.creations == 1 && fixture.warmed_from_base
            && adapter::QueryDiagnostics(owner).settings.applied_interpolations == 2,
        "the latest 3x request is rebound to the original physical chain");
  return failures == 0 ? 0 : 1;
}

inline int RunFirstGateRetirementCase() {
  namespace direct = sdk::sdk_direct;
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD};
  Fixture fixture;
  Fixture::active = &fixture;
  if (FAILED(fixture.InitializeFixture(description))) {
    std::puts("FAIL SDK direct gate retirement: initialize WARP");
    return 1;
  }
  direct::internal::Gate gate;
  if (!gate.Initialize(fixture.graphics_device.Get(), fixture.application_queue.Get())
      || FAILED(fixture.application_queue->Wait(fixture.block_old.Get(), 1))) {
    std::puts("FAIL SDK direct gate retirement: establish the held queue dependency");
    return 1;
  }
  const auto unblock = [](ID3D12Fence* fence) { fence->Signal(1); };
  const std::unique_ptr<ID3D12Fence, decltype(unblock)> unblock_on_failure(fixture.block_old.Get(), unblock);
  const auto ticket = gate.Arm(1, direct::Qpc(), 0, 3, 4, {});
  if (ticket == 0 || !gate.HasOutstandingPass(ticket)) {
    std::puts("FAIL SDK direct gate retirement: materialize a gate on the held physical queue");
    return 1;
  }
  gate.Flush();
  if (gate.Retire() || gate.CanAdmit() || !gate.HasOutstandingPass(ticket)) {
    std::puts("FAIL SDK direct gate retirement: cancellation cannot return the writer before the GPU pass retires");
    return 1;
  }
  if (FAILED(fixture.block_old->Signal(1)) || !Await([&] { return gate.Retire(); }) || gate.HasOutstandingPass(ticket)) {
    std::puts("FAIL SDK direct gate retirement: release the source and retire the last gate reference");
    return 1;
  }
  if (gate.Arm(2, direct::Qpc(), 0, 3, 3, {}) != 0) {
    std::puts("FAIL SDK direct gate retirement: the retired gate accepted a new generation");
    return 1;
  }
  return 0;
}

inline int RunNativeInitializationAdmissionCase() {
  // Exercise a real WARP pipeline and full-resolution guide tags on retry.
  // Pixel accuracy of the production dilation shader has its own fixture.
  constexpr char shader_source[] =
      "RWTexture2D<float2> outputMotion : register(u2);"
      "[numthreads(8,8,1)] void main(uint3 p : SV_DispatchThreadID) { outputMotion[p.xy] = 0; }";
  ComPtr<ID3DBlob> depth_shader;
  if (FAILED(D3DCompile(shader_source, sizeof(shader_source) - 1, nullptr, nullptr, nullptr,
                        "main", "cs_5_0", 0, 0, &depth_shader, nullptr))) {
    std::puts("FAIL SDK direct initialization admission: compile the source guide shader");
    return 1;
  }
  struct Case {
    UINT interpolations;
    bool native_attempt;
  };
  constexpr std::array cases{
      Case{.interpolations = 1, .native_attempt = false},
      Case{.interpolations = 2, .native_attempt = true},
      Case{.interpolations = 3, .native_attempt = true},
  };
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC direct_queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  for (const auto& arm : cases) {
    Fixture fixture;
    fixture.simulate_interpolation = arm.native_attempt;
    fixture.old_callbacks = OldCallbacks::CONFIGURED_GROUP;
    Fixture::active = &fixture;
    if (FAILED(fixture.InitializeFixture(description, true))
        || FAILED(fixture.graphics_device->CreateCommandQueue(&direct_queue, IID_PPV_ARGS(&fixture.generation_queue)))) {
      std::puts("FAIL SDK direct initialization admission: initialize WARP");
      return 1;
    }
    fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
    fixture.runtime->compatibility_capacity = 3;
    struct Attempts {
      std::array<xefg_swapchain_result_t, 2> results{};
      size_t count = 0;
    } attempts;
    const sdk::CreateInfo setup{
        .runtime = fixture.runtime, .queue = fixture.generation_queue.Get(), .factory = fixture.factory.Get(),
        .window = reinterpret_cast<HWND>(&fixture), .description = description,
        .maximum_interpolations = arm.interpolations, .settings = {.interpolations = arm.interpolations},
        .device_depth_shader = {static_cast<const std::byte*>(depth_shader->GetBufferPointer()), depth_shader->GetBufferSize()},
        .create_paced_output = &Fixture::CreatePhysical, .managed_handoff = true,
        .application_queue = fixture.application_queue.Get()};
    sdk::Window window;
    const auto result = adapter::InitializeWindow(&window, setup,
        +[](const sdk::InitializationCapacity&, xefg_swapchain_result_t outcome, bool, void* context) noexcept {
          auto* observed = static_cast<Attempts*>(context);
          if (observed->count < observed->results.size()) {
            observed->results[observed->count] = outcome;
          }
          ++observed->count;
        }, &attempts, fixture.application_queue.Get());
    const bool accepted = result == XEFG_SWAPCHAIN_RESULT_SUCCESS && !window.UsesNativeOutput()
        && fixture.creations == 1 && fixture.context_creations == 1 && fixture.initializations == 1
        && !fixture.runtime->direct_attached && window.ReadSettings().applied_interpolations == arm.interpolations;
    sdk::Receipt receipt;
    sdk::Frame frame{.base = {.texture = fixture.backbuffers.back().Get()},
        .motion = {.texture = fixture.motion_texture.Get()}, .depth = {.texture = fixture.depth_texture.Get()},
        .source_epoch = 1, .source_sequence = 1, .color_version = 1, .present_id = 1, .camera_valid = true};
    const bool full_size_tagged = accepted && window.Prepare(frame, &receipt) >= 0
        && receipt.interpolation_enabled && receipt.resources_tagged;
    bool group_submitted = full_size_tagged;
    if (full_size_tagged && arm.native_attempt) {
      const bool seeded = window.Present(0, 0, nullptr, &receipt) == S_OK
          && Await([&] { return fixture.presented.load() == 1; });
      frame.source_sequence = frame.color_version = frame.present_id = 2;
      fixture.app_sources = 2;
      group_submitted = seeded && window.Prepare(frame, &receipt) >= 0 && window.Present(0, 0, nullptr, &receipt) == S_OK
          && receipt.GeneratedOutputWasQueued() && receipt.sdk_present.framesPresented == arm.interpolations + 1
          && Await([&] { return fixture.presented.load() == arm.interpolations + 2; })
          && std::all_of(fixture.physical_outputs.begin() + 1, fixture.physical_outputs.begin() + 1 + arm.interpolations,
                         [](Output output) { return output == Output::NEW_INTERPOLATION; })
          && fixture.physical_outputs[1 + arm.interpolations] == Output::NEW_SDK_BASE;
    }
    const auto closed = window.Close();
    const bool expected_attempts = (arm.native_attempt
        ? attempts.count == 2 && attempts.results[0] == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED
            && attempts.results[1] == XEFG_SWAPCHAIN_RESULT_SUCCESS
        : attempts.count == 1 && attempts.results[0] == XEFG_SWAPCHAIN_RESULT_SUCCESS);
    if (!group_submitted || !expected_attempts || closed != XEFG_SWAPCHAIN_RESULT_SUCCESS) {
      std::printf("FAIL SDK direct initialization admission: %ux attempts=%zu result=%d tagged=%d outputs=%u close=%d\n",
                  arm.interpolations + 1, attempts.count, result, full_size_tagged, fixture.presented.load(), closed);
      return 1;
    }
  }
  return 0;
}

inline int RunNativeFactoryOwnershipCase() {
  namespace staged = backend::standalone_xefg_output;
  const auto check = [](bool passed, const char* message) {
    if (!passed) {
      std::printf("FAIL SDK direct physical factory: %s\n", message);
    }
    return passed;
  };
  Fixture fixture;
  Fixture::active = &fixture;
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R10G10B10A2_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  if (!check(SUCCEEDED(fixture.InitializeFixture(description)), "initialize WARP and the mock physical receiver")) return 1;
  fixture.proxy.Set(12, +[](cases::Mock::Com* object, DXGI_SWAP_CHAIN_DESC* result) -> HRESULT {
    *result = {};
    result->BufferCount = Fixture::Get(object).physical_desc.BufferCount;
    return S_OK;
  });
  fixture.proxy.Set(20, +[](cases::Mock::Com* object, HWND* result) -> HRESULT {
    *result = reinterpret_cast<HWND>(&Fixture::Get(object));
    return S_OK;
  });
  fixture.proxy.Set(38, +[](cases::Mock::Com* object, DXGI_COLOR_SPACE_TYPE space) -> HRESULT {
    auto& state = Fixture::Get(object);
    ++state.physical_color_space_calls;
    if (const auto result = std::exchange(state.next_color_space_result, S_OK); FAILED(result)) return result;
    state.physical_color_space = space;
    return S_OK;
  });
  fixture.sdk_proxy.Set(38, +[](cases::Mock::Com* object, DXGI_COLOR_SPACE_TYPE space) -> HRESULT {
    auto& state = Fixture::Get(object);
    ++state.sdk_color_space_calls;
    return state.sdk_chain->SetColorSpace1(space);
  });
  constexpr D3D12_COMMAND_QUEUE_DESC direct_queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  if (!check(SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&direct_queue, IID_PPV_ARGS(&fixture.generation_queue))),
             "initialize an alternate queue on the same device")) return 1;
  const auto physical = std::make_shared<staged::PhysicalOutput>(true);
  const auto window = reinterpret_cast<HWND>(&fixture);
  const auto wraps = std::make_shared<unsigned>(0);
  const auto open_factory = [&](bool sdk_native) {
    ComPtr<staged::Factory> factory;
    factory.Attach(new staged::Factory(window, fixture.factory.Get(), nullptr, fixture.graphics_device.Get(),
        &Fixture::CreatePhysical,
        +[](IDXGISwapChain4*, IDXGIFactory2*, ID3D12CommandQueue*, ID3D12CommandQueue*, void* context,
            IDXGISwapChain1**) noexcept -> HRESULT {
          ++*static_cast<unsigned*>(context);
          return E_UNEXPECTED;
        }, wraps, nullptr, false, physical, sdk_native));
    return factory;
  };
  const auto open_chain = [&](staged::Factory* factory, ID3D12CommandQueue* queue,
                              const DXGI_SWAP_CHAIN_DESC1& desc, IDXGISwapChain1** out) {
    return factory->CreateSwapChainForHwnd(queue, window, &desc, nullptr, nullptr, out);
  };

  auto old_factory = open_factory(true);
  ComPtr<IDXGISwapChain1> sdk_chain;
  if (!check(open_chain(old_factory.Get(), fixture.generation_queue.Get(), description, &sdk_chain) == S_OK
                 && old_factory->Attached() && sdk_chain.Get() == fixture.proxy.As<IDXGISwapChain1>()
                 && physical->DisplayQueue() == fixture.generation_queue.Get() && fixture.creations == 1 && *wraps == 0,
             "publish one physical chain on a queue separate from application ingress")) return 1;
  auto competing_stage = open_factory(false);
  ComPtr<IDXGISwapChain1> competing_chain;
  if (!check(open_chain(competing_stage.Get(), fixture.application_queue.Get(), description, &competing_chain)
                     == DXGI_ERROR_INVALID_CALL
                 && competing_chain == nullptr && fixture.creations == 1 && *wraps == 0,
             "reject a second physical claimant while the SDK factory owns the chain")) return 1;
  competing_stage.Reset();

  const int old_sdk_writer = 0;
  if (!check(physical->ChangeWriter(nullptr, &old_sdk_writer)
                 && fixture.AdmitTagged(Output::OLD_INTERPOLATION, 0, 0, sdk_chain.Get()) == S_OK
                 && fixture.AdmitTagged(Output::OLD_INTERPOLATION, 0, 0, sdk_chain.Get()) == S_OK
                 && fixture.AdmitTagged(Output::OLD_INTERPOLATION, 0, 0, sdk_chain.Get()) == S_OK
                 && fixture.AdmitTagged(Output::OLD_SDK_BASE, 0, 0, sdk_chain.Get()) == S_OK && fixture.presented == 4,
              "one 4x mock SDK group reaches the physical receiver once")) return 1;

  auto* original_chain = physical->Chain();
  const auto timing = std::make_shared<staged::Timing>(fixture.application_queue.Get(), physical, false);
  ComPtr<IDXGISwapChain1> base;
  if (!check(staged::SwapChain::Wrap(original_chain, fixture.factory.Get(), fixture.application_queue.Get(),
                                    physical->DisplayQueue(), timing.get(), &base) == S_OK,
             "bind the host base receiver to the retained physical chain")) return 1;
  auto* const base_writer = static_cast<staged::SwapChain*>(base.Get());
  fixture.sdk_chain = original_chain;
  struct BoundSdk {
    Fixture& fixture;
    staged::PhysicalOutput& physical;
    staged::SwapChain* host;
    const void* writer;
    unsigned begins = 0, ends = 0, legacy_begins = 0;
    uint64_t source = 0;
    bool seeded = false;
    bool route_color_to_sdk = true;
    HRESULT next_begin_result = S_OK, next_present_result = S_OK;
    backend::ApplicationFrameIdentityDxgi submitted_source{};
    DXGI_COLOR_SPACE_TYPE prepared_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    std::array<backend::WindowReceiptDx12, 5> accepted{};
    size_t accepted_count = 0;
    ID3D12Fence* publish_color = nullptr;
    bool color_fence_only = false, host_base = false;
    bool withdraw_edit = false, fresh_after_withdrawal = false;
    ComPtr<ID3D12Resource> withdrawn_color;
  } bound{fixture, *physical, base_writer, &old_sdk_writer};

  // The test supplies the bound SDK without running Controller::Bind or
  // sdk_direct::Unpublish. Resize and ownership use the production frontend and wrapper.
  const dxgi::CreateFrontendDx12 settings{
      .window = {.queue = fixture.application_queue.Get(), .factory = fixture.factory.Get(), .window = window,
                 .description = &description, .observer_context = &bound},
      .functions = {
          .create = +[](const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
            auto* state = static_cast<BoundSdk*>(info->observer_context);
            const backend::XeFGHandoffDx12 handoff{
                .select_base = +[](void* owner) noexcept { return static_cast<BoundSdk*>(owner)->host_base; }};
            const staged::ResizeBuffersRouteDx12 route{
                .begin = +[](void* context) noexcept {
                  auto& sdk = *static_cast<BoundSdk*>(context);
                  ++sdk.begins;
                  if (const auto result = std::exchange(sdk.next_begin_result, S_OK); FAILED(result)) return result;
                  sdk.seeded = false;
                  return sdk.physical.CanPresent(sdk.writer) ? S_OK : DXGI_ERROR_INVALID_CALL;
                },
                .resize = +[](void* context, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) noexcept {
                  auto& sdk = *static_cast<BoundSdk*>(context);
                  if (sdk.writer == sdk.host) return sdk.host->ResizeBuffers(count, width, height, format, flags);
                  return sdk.host->ResizeForSdk(sdk.fixture.sdk_proxy.As<IDXGISwapChain4>(), sdk.writer,
                                                count, width, height, format, flags);
                }};
            const staged::OutputChangeRouteDx12 output_change{
                .set_color_space = state->route_color_to_sdk ? +[](void* context, DXGI_COLOR_SPACE_TYPE space) noexcept {
                  auto& sdk = *static_cast<BoundSdk*>(context);
                  return sdk.physical.SetColorSpaceForWriter(sdk.fixture.sdk_proxy.As<IDXGISwapChain4>(), sdk.writer, space);
                } : nullptr};
            if (FAILED(state->host->SetPrivateData(backend::XEFG_SELECT_BASE_DXGI, sizeof(handoff), &handoff))
                || FAILED(state->host->SetPrivateData(staged::RESIZE_BUFFERS_ROUTE_DXGI, sizeof(route), &route))
                || FAILED(state->host->SetPrivateData(staged::OUTPUT_CHANGE_ROUTE_DXGI, sizeof(output_change), &output_change))) {
              return backend::WindowResult::FAILED;
            }
            *owner = state;
            *output = state->host;
            (*output)->AddRef();
            return backend::WindowResult::READY;
          },
          .prepare = +[](void* context, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
            auto& sdk = *static_cast<BoundSdk*>(context);
            sdk.prepared_color_space = frame->color_space;
            *receipt = {.result = backend::WindowResult::READY,
                        .source_epoch = frame->source_epoch, .source_sequence = frame->source_sequence,
                        .reset_to_scratch = !sdk.seeded};
            return receipt->result;
          },
          .disable = +[](void*) noexcept {},
          .observe_present = +[](void*, HRESULT) noexcept {},
          .begin_resize = +[](void* context) noexcept {
            auto& sdk = *static_cast<BoundSdk*>(context);
            ++sdk.legacy_begins;
            if (!sdk.route_color_to_sdk) {
              auto submission = sdk.physical.LockSubmission();
              sdk.physical.ChangeWriter(sdk.writer, sdk.host);
            }
          },
          .end_resize = +[](void* context, DXGI_COLOR_SPACE_TYPE space) noexcept {
            auto& sdk = *static_cast<BoundSdk*>(context);
            ++sdk.ends;
            DXGI_SWAP_CHAIN_DESC1 actual{};
            const auto* writer = sdk.route_color_to_sdk ? sdk.writer : static_cast<const void*>(sdk.host);
            return sdk.fixture.physical_color_space == space && SUCCEEDED(sdk.physical.RefreshDescription(&actual, writer))
                && SUCCEEDED(sdk.host->RefreshSdkStorage(writer, actual))
                ? backend::WindowResult::READY : backend::WindowResult::FAILED;
          },
          .query = +[](void*, backend::WindowStatusDx12* status) noexcept { *status = {}; },
          .destroy = +[](void*) noexcept {},
          .present = +[](void* context, UINT interval, UINT flags, backend::WindowReceiptDx12* receipt) noexcept {
            auto& sdk = *static_cast<BoundSdk*>(context);
            if (!sdk.physical.CanPresent(sdk.writer)) return DXGI_ERROR_INVALID_CALL;
            if (sdk.color_fence_only) return S_OK;
            if (const auto result = std::exchange(sdk.next_present_result, S_OK); FAILED(result)) return result;
            if (sdk.seeded) {
              for (unsigned index = 0; index < 3; ++index) {
                const auto result = sdk.fixture.AdmitTagged(Output::OLD_INTERPOLATION, interval, flags);
                if (result != S_OK) return result;
              }
            }
            const auto result = sdk.fixture.AdmitTagged(Output::OLD_SDK_BASE, interval, flags);
            if (result == S_OK) {
              receipt->generation_scheduled = sdk.seeded;
              sdk.seeded = true;
            }
            return result;
          }},
      .callbacks = {
          .prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void* context) noexcept {
            auto& sdk = *static_cast<BoundSdk*>(context);
            frame->enabled = true;
            frame->source_epoch = source->buffer_generation;
            frame->source_sequence = ++sdk.source;
            if (std::exchange(sdk.withdraw_edit, false)) {
              sdk.withdrawn_color = source->closed_color;
              frame->producer_fence = nullptr;
              frame->producer_value = dxgi::UNPUBLISHED_EDIT_DX12;
              return false;
            }
            if (sdk.withdrawn_color != nullptr) {
              sdk.fresh_after_withdrawal = source->closed_color != sdk.withdrawn_color.Get();
            }
            if (sdk.publish_color != nullptr) {
              frame->producer_fence = std::exchange(sdk.publish_color, nullptr);
              frame->producer_value = 1;
            }
            return true;
          },
          .submitted = +[](const dxgi::Dx12SourceFrame* source, const backend::WindowReceiptDx12* receipt,
                           HRESULT result, void* context) noexcept {
            auto& sdk = *static_cast<BoundSdk*>(context);
            sdk.submitted_source = {source->buffer_generation, source->application_attempt};
            if (result == S_OK) {
              if (sdk.accepted_count < sdk.accepted.size()) sdk.accepted[sdk.accepted_count] = *receipt;
              ++sdk.accepted_count;
            }
          },
          .context = &bound}};
  {
    dxgi::FrontendDx12 frontend(settings);
    if (!check(frontend.initialized, "initialize the application frontend on the bound SDK chain")) return 1;
    const auto buffer_width = [&] {
      ComPtr<ID3D12Resource> image;
      return SUCCEEDED(frontend.GetBuffer(0, IID_PPV_ARGS(&image))) ? image->GetDesc().Width : 0;
    };
    const auto source_identity = [&] {
      backend::ApplicationFrameIdentityDxgi identity{};
      UINT size = sizeof(identity);
      return frontend.GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &identity) == S_OK
          ? identity : backend::ApplicationFrameIdentityDxgi{};
    };
    const auto sdk_owns_original_chain = [&] {
      return old_factory->Attached() && physical->CanPresent(&old_sdk_writer)
          && physical->Chain() == original_chain && physical->DisplayQueue() == fixture.generation_queue.Get()
          && fixture.creations == 1;
    };
    const auto resize = [&](UINT extent, DXGI_FORMAT format, const char* message) {
      const auto previous_generation = source_identity().buffer_generation;
      const auto previous_sdk_resizes = fixture.sdk_resizes;
      const auto previous_physical_resizes = fixture.physical_resizes;
      const auto previous_begins = bound.begins;
      const auto previous_ends = bound.ends;
      const auto matches = [&](const Fixture::ResizeCall& call) {
        return call.count == description.BufferCount && call.width == extent && call.height == extent
            && call.format == description.Format && call.flags == description.Flags;
      };
      return check(frontend.ResizeBuffers(description.BufferCount, extent, extent, format, description.Flags) == S_OK
                       && bound.begins == previous_begins + 1 && bound.ends == previous_ends + 1 && bound.legacy_begins == 0
                       && fixture.sdk_resizes == previous_sdk_resizes + 1 && fixture.physical_resizes == previous_physical_resizes + 1
                       && matches(fixture.sdk_resize) && matches(fixture.physical_resize)
                       && sdk_owns_original_chain() && buffer_width() == extent
                       && previous_generation != 0 && source_identity().buffer_generation == previous_generation + 1,
                   message);
    };
    constexpr std::array sdk_group{
        Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION, Output::OLD_SDK_BASE};
    const auto retry_present_after_declined_resize = [&] {
      const auto identity = source_identity();
      const auto accepted = bound.accepted_count;
      const auto outputs = fixture.presented.load();
      constexpr UINT flags = DXGI_PRESENT_DO_NOT_WAIT;
      bound.next_present_result = DXGI_ERROR_WAS_STILL_DRAWING;
      if (!check(frontend.Present(0, flags) == DXGI_ERROR_WAS_STILL_DRAWING
                     && bound.next_present_result == S_OK && bound.submitted_source == identity && source_identity() == identity
                     && bound.accepted_count == accepted && fixture.presented == outputs,
                 "a nonblocking Present leaves one prepared source pending")) return false;
      const auto pending_source = bound.source;
      const auto begins = bound.begins;
      const auto ends = bound.ends;
      const auto sdk_resizes = fixture.sdk_resizes;
      const auto physical_resizes = fixture.physical_resizes;
      bound.next_begin_result = DXGI_ERROR_WAS_STILL_DRAWING;
      if (!check(frontend.ResizeBuffers(description.BufferCount, 40, 40, description.Format, description.Flags)
                     == DXGI_ERROR_WAS_STILL_DRAWING
                     && bound.begins == begins + 1 && bound.ends == ends && bound.legacy_begins == 0
                     && fixture.sdk_resizes == sdk_resizes && fixture.physical_resizes == physical_resizes
                     && source_identity() == identity && bound.source == pending_source,
                 "a busy begin leaves the pending source intact and skips both resize calls")) return false;
      const backend::ApplicationFrameIdentityDxgi next_identity{identity.buffer_generation, identity.application_attempt + 1};
      return check(frontend.Present(0, flags) == S_OK
                       && bound.begins == begins + 1 && bound.ends == ends && bound.legacy_begins == 0
                       && fixture.sdk_resizes == sdk_resizes && fixture.physical_resizes == physical_resizes
                       && bound.source == pending_source && bound.submitted_source == identity && source_identity() == next_identity
                       && bound.accepted_count == accepted + 1 && bound.accepted[accepted].source_sequence == pending_source
                       && fixture.presented == outputs + sdk_group.size()
                       && fixture.physical_arguments[outputs] == std::pair{0u, flags}
                       && fixture.physical_arguments[outputs + sdk_group.size() - 1] == std::pair{0u, flags},
                   "the next nonblocking Present advances the same pending source without retrying resize");
    };
    const auto present_resized_group = [&](bool decline_resize_with_source_pending) {
      const auto receipt_index = bound.accepted_count;
      const auto output_index = fixture.presented.load();
      const auto epoch = source_identity().buffer_generation;
      const auto& seed = bound.accepted[receipt_index];
      const auto& group = bound.accepted[receipt_index + 1];
      if (!check(frontend.Present(0, 0) == S_OK && bound.accepted_count == receipt_index + 1
                     && seed.reset_to_scratch && !seed.generation_scheduled && seed.source_epoch == epoch
                     && fixture.presented == output_index + 1 && fixture.physical_outputs[output_index] == Output::OLD_SDK_BASE,
                 "the resized source seeds with one B and one receipt")) return false;
      const bool submitted = decline_resize_with_source_pending
          ? retry_present_after_declined_resize() : frontend.Present(0, 0) == S_OK;
      return check(submitted && bound.accepted_count == receipt_index + 2
                       && !group.reset_to_scratch && group.generation_scheduled && group.source_epoch == epoch
                       && group.source_sequence == seed.source_sequence + 1
                       && fixture.presented == output_index + 1 + sdk_group.size()
                       && std::equal(sdk_group.begin(), sdk_group.end(), fixture.physical_outputs.begin() + output_index + 1),
                   "the next source reports one receipt and submits exactly 3I+B through the retained SDK");
    };
    const UINT nodes[]{1, 1, 1};
    IUnknown* const queues[]{fixture.application_queue.Get(), fixture.generation_queue.Get(), fixture.application_queue.Get()};
    if (!check(frontend.ResizeBuffers1(3, 40, 40, DXGI_FORMAT_UNKNOWN, description.Flags, nodes, queues)
                   == DXGI_ERROR_UNSUPPORTED && bound.begins == 0 && bound.legacy_begins == 0,
               "explicit queue migration does not enter the SDK resize route")) return 1;
    if (!check(base_writer->ResizeBuffers(3, 40, 40, DXGI_FORMAT_UNKNOWN, description.Flags) == DXGI_ERROR_INVALID_CALL
                   && base_writer->ResizeForSdk(fixture.sdk_proxy.As<IDXGISwapChain4>(), &fixture, 3, 40, 40,
                                                 DXGI_FORMAT_UNKNOWN, description.Flags) == DXGI_ERROR_INVALID_CALL
                   && base->Present(0, 0) == DXGI_ERROR_INVALID_CALL
                   && fixture.sdk_resizes == 0 && fixture.physical_resizes == 0,
               "the inactive host writer cannot resize or present the SDK's physical chain")) return 1;

    constexpr auto sdr = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    const auto sdr_identity = source_identity();
    const auto sdr_outputs = fixture.presented.load();
    if (!check(settings.window.color_space == sdr && fixture.physical_color_space == sdr
                   && physical->color_space.load() == sdr && sdr_identity.buffer_generation != 0,
               "the 10-bit application starts on the SDK chain with default SDR")) return 1;
    if (!check(frontend.SetColorSpace1(pq) == S_OK && fixture.sdk_color_space_calls == 1
                   && fixture.physical_color_space_calls == 1 && fixture.physical_color_space == pq
                   && physical->color_space.load() == pq && sdk_owns_original_chain()
                   && source_identity().buffer_generation == sdr_identity.buffer_generation + 1
                   && bound.begins == 1 && bound.ends == 1 && bound.legacy_begins == 0
                   && fixture.sdk_resizes == 0 && fixture.physical_resizes == 0 && fixture.presented == sdr_outputs,
               "SDR to PQ commits one SDK and physical color change while retaining the SDK writer")) return 1;
    const auto pq_identity = source_identity();
    const auto pq_begins = bound.begins;
    const auto pq_ends = bound.ends;
    if (!check(frontend.SetColorSpace1(pq) == S_OK && fixture.sdk_color_space_calls == 2
                   && fixture.physical_color_space_calls == 2 && fixture.physical_color_space == pq
                   && physical->color_space.load() == pq && sdk_owns_original_chain()
                   && source_identity() == pq_identity && bound.begins == pq_begins && bound.ends == pq_ends
                   && fixture.sdk_resizes == 0 && fixture.physical_resizes == 0 && fixture.presented == sdr_outputs
                   && bound.legacy_begins == 0,
               "repeating PQ reaches the SDK and physical chain once without advancing the source generation")) return 1;

    constexpr GUID previous_buffer_tag{0x5db54afe, 0x1487, 0x4f60, {0xa9, 0x76, 0x75, 0x9a, 0xe1, 0x5c, 0x08, 0x31}};
    constexpr UINT marker = 1;
    if (!check(fixture.backbuffers.front()->SetPrivateData(previous_buffer_tag, sizeof(marker), &marker) == S_OK,
               "mark the cold physical buffer before the same-description resize")) return 1;
    if (!resize(description.Width, description.Format,
                "same-description application resize reaches the SDK proxy and original chain exactly once")) return 1;
    UINT marker_size = sizeof(marker), previous_marker = 0;
    const auto& new_buffer = fixture.backbuffers.front();
    const auto actual = new_buffer->GetDesc();
    if (!check(actual.Width == description.Width && actual.Height == description.Height && actual.Format == description.Format
                   && new_buffer->GetPrivateData(previous_buffer_tag, &marker_size, &previous_marker) == DXGI_ERROR_NOT_FOUND,
               "same-description resize replaces the physical buffer at the original size and format")) return 1;
    if (!present_resized_group(true)) return 1;
    if (!check(bound.prepared_color_space == pq && fixture.physical_color_space == pq
                   && physical->color_space.load() == pq && sdk_owns_original_chain(),
               "after same-description resize the source keeps PQ and the SDK still owns both B and I")) return 1;

    const auto hdr_identity = source_identity();
    const auto hdr_outputs = fixture.presented.load();
    fixture.next_color_space_result = DXGI_ERROR_INVALID_CALL;
    if (!check(frontend.SetColorSpace1(sdr) == DXGI_ERROR_INVALID_CALL && fixture.sdk_color_space_calls == 3
                   && fixture.physical_color_space_calls == 3 && fixture.physical_color_space == pq
                   && physical->color_space.load() == pq && sdk_owns_original_chain()
                   && source_identity() == hdr_identity && fixture.presented == hdr_outputs && bound.legacy_begins == 0,
               "a rejected color change retains PQ, the SDK writer and the source generation")) return 1;

    const auto previous_generation = source_identity().buffer_generation;
    const auto previous_begins = bound.begins;
    const auto previous_ends = bound.ends;
    fixture.next_sdk_resize = DXGI_ERROR_INVALID_CALL;
    if (!check(frontend.ResizeBuffers(3, 40, 40, DXGI_FORMAT_UNKNOWN, description.Flags) == DXGI_ERROR_INVALID_CALL
                   && bound.begins == previous_begins + 1 && bound.ends == previous_ends + 1 && bound.legacy_begins == 0
                   && fixture.sdk_resizes == 2 && fixture.physical_resizes == 1 && fixture.physical_desc.Width == 32
                   && buffer_width() == 32 && source_identity().buffer_generation == previous_generation
                   && physical->CanPresent(&old_sdk_writer) && old_factory->Attached(),
               "propagate a failed SDK resize and recover the old storage without a bypass")) return 1;
    if (!check(frontend.Present(0, 0) == S_OK && bound.accepted_count == 3
                   && bound.accepted[2].reset_to_scratch && !bound.accepted[2].generation_scheduled
                   && bound.accepted[2].source_epoch == previous_generation && bound.prepared_color_space == pq
                   && fixture.presented == 10 && fixture.physical_outputs[9] == Output::OLD_SDK_BASE,
               "after a failed resize only the recovered SDK writer submits the seed B")) return 1;
    if (!resize(40, DXGI_FORMAT_UNKNOWN, "changed-size resize also reaches the SDK proxy and original chain once")) return 1;
    if (!present_resized_group(false)) return 1;

    ComPtr<ID3D12Fence> edited_color, graphics_end;
    if (!check(SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&edited_color)))
                   && SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&graphics_end))),
               "use separate ownership fences for edited color and frontend copy")) return 1;
    if (!check(frontend.Drain() == S_OK, "retire unrelated full-frame fixture work before holding the edit")) return 1;
    bound.publish_color = edited_color.Get();
    bound.color_fence_only = true;
    if (!check(frontend.Present(0, 0) == S_OK && bound.publish_color == nullptr,
               "a full application present adopts one edited color producer")) return 1;
    RECT region{1, 1, 2, 2};
    const DXGI_PRESENT_PARAMETERS dirty{.DirtyRectsCount = 1, .pDirtyRects = &region};
    const bool submitted = frontend.Present1(0, 0, &dirty) == S_OK
        && SUCCEEDED(fixture.application_queue->Signal(graphics_end.Get(), 1));
    const std::unique_ptr<std::remove_pointer_t<HANDLE>, decltype(&CloseHandle)>
        graphics_event(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
    const bool watching = submitted && graphics_event != nullptr
        && SUCCEEDED(graphics_end->SetEventOnCompletion(1, graphics_event.get()));
    const auto before_edit = (watching ? WaitForSingleObject(graphics_event.get(), 25) : WAIT_FAILED);
    const auto release_edit = edited_color->Signal(1);
    const auto after_edit = (watching ? WaitForSingleObject(graphics_event.get(), 10000) : WAIT_FAILED);
    bound.color_fence_only = false;
    if (!check(before_edit == WAIT_TIMEOUT && SUCCEEDED(release_edit) && after_edit == WAIT_OBJECT_0,
               "a partial Present1 queues behind the previous accepted edited color, without blocking the application CPU")) return 1;
    std::cout << "PASS Present1 reads the previously edited color only after its producer fence evidence=WARP+MOCK\n";

    RECT scroll{1, 1, 4, 4};
    POINT offset{2, 3};
    const DXGI_PRESENT_PARAMETERS scroll_only{.pScrollRect = &scroll, .pScrollOffset = &offset};
    RECT full_rect{0, 0, 40, 40};
    const DXGI_PRESENT_PARAMETERS full_dirty{.DirtyRectsCount = 1, .pDirtyRects = &full_rect};
    if (!check(!dxgi::IsFullPresentUpdate(&scroll_only, 40, 40)
                   && !dxgi::IsFullPresentUpdate(&dirty, 40, 40)
                   && dxgi::IsFullPresentUpdate(&full_dirty, 40, 40),
               "scroll-only with zero dirty regions and partial dirty do not admit whole-image edits")) return 1;
    bound.color_fence_only = true;
    bound.withdraw_edit = true;
    const auto accepted_before_failure = bound.accepted_count;
    if (!check(frontend.Present(0, 0) == E_FAIL && bound.withdrawn_color != nullptr
                   && bound.accepted_count == accepted_before_failure,
               "an unfenced edit stops before the display owner can see that color slot")) return 1;
    if (!check(frontend.Present(0, 0) == S_OK && bound.fresh_after_withdrawal
                   && bound.accepted_count == accepted_before_failure + 1,
               "retry uses fresh color storage even while the failed editor could still hold the old slot")) return 1;
    std::cout << "PASS edited Present1 scroll and unpublished color isolation evidence=WARP+MOCK\n";

    bound.host_base = true;
    ComPtr<ID3D12Fence> fallback_edit;
    if (!check(SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fallback_edit))),
               "use a distinct editor point for the host physical B")) return 1;
    bound.publish_color = fallback_edit.Get();
    const bool fallback_submitted = frontend.Present(0, 0) == S_OK && bound.publish_color == nullptr
        && SUCCEEDED(fixture.application_queue->Signal(graphics_end.Get(), 2));
    const bool fallback_observed = fallback_submitted
        && SUCCEEDED(graphics_end->SetEventOnCompletion(2, graphics_event.get()));
    const auto before_fallback = (fallback_observed ? WaitForSingleObject(graphics_event.get(), 25) : WAIT_FAILED);
    const auto release_fallback = fallback_edit->Signal(1);
    const auto after_fallback = (fallback_observed ? WaitForSingleObject(graphics_event.get(), 10000) : WAIT_FAILED);
    if (!check(before_fallback == WAIT_TIMEOUT && release_fallback == S_OK && after_fallback == WAIT_OBJECT_0
                   && SUCCEEDED(fixture.graphics_device->GetDeviceRemovedReason()),
               "host fallback queues the same edited B onto its physical producer before the base present")) return 1;
    bound.color_fence_only = bound.host_base = false;

    static unsigned adopted_reads = 0;
    static ID3D12Resource* adopted_surface = nullptr;
    adopted_reads = 0;
    adopted_surface = nullptr;
    const dxgi::MaterializeBufferDx12 materialize =
        +[](IDXGISwapChain4*, ID3D12CommandQueue*, ID3D12Resource* source, UINT) noexcept {
          ++adopted_reads;
          adopted_surface = source;
        };
    UINT mode_size = sizeof(uint32_t);
    uint32_t mode = UINT32_MAX;
    const UINT current_index = frontend.GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> other, current;
    if (!check(frontend.GetPrivateData(dxgi::MATERIALIZE_EXPOSED_DX12_BUFFER, &mode_size, &mode) == S_OK && mode == 0
                   && frontend.SetPrivateData(dxgi::MATERIALIZE_EXPOSED_DX12_BUFFER, sizeof(materialize), &materialize) == S_OK
                   && frontend.GetPrivateData(dxgi::MATERIALIZE_EXPOSED_DX12_BUFFER, &mode_size, &mode) == S_OK && mode == 1
                   && frontend.GetBuffer((current_index + 1) % description.BufferCount, IID_PPV_ARGS(&other)) == S_OK
                   && adopted_reads == 0 && frontend.GetBuffer(current_index, IID_PPV_ARGS(&current)) == S_OK
                   && adopted_reads == 1 && adopted_surface == current.Get(),
               "only an already bound current application buffer is offered to materialization before GetBuffer returns")) return 1;
    std::cout << "PASS edited host B and late GetBuffer ownership evidence=WARP+MOCK\n";
  }
  if (!check(physical->ChangeWriter(&old_sdk_writer, nullptr), "release the retired SDK writer")) return 1;
  sdk_chain.Reset();
  old_factory.Reset();
  DXGI_SWAP_CHAIN_DESC1 resized{};
  if (!check(physical->RefreshDescription(&resized) == S_OK && resized.Width == 40 && resized.Height == 40,
              "refresh the original chain description after retirement and resize")) return 1;
  if (!check(physical->ChangeWriter(nullptr, base_writer), "activate the host after SDK retirement")) return 1;
  auto game = resized;
  game.BufferCount = 6;
  auto split = settings;
  split.window.description = &game;
  split.window.color_space = fixture.physical_color_space;
  bound.writer = base_writer;
  const auto has_game_buffers = [&](dxgi::FrontendDx12& frontend) {
    DXGI_SWAP_CHAIN_DESC legacy{};
    DXGI_SWAP_CHAIN_DESC1 current{};
    if (frontend.GetDesc(&legacy) != S_OK || frontend.GetDesc1(&current) != S_OK
        || legacy.BufferCount != game.BufferCount || current.BufferCount != game.BufferCount) return false;
    std::array<ComPtr<ID3D12Resource>, 6> buffers{};
    for (UINT index = 0; index < game.BufferCount; ++index) {
      if (frontend.GetBuffer(index, IID_PPV_ARGS(&buffers[index])) != S_OK
          || buffers[index]->GetDesc().Width != game.Width) return false;
      for (UINT previous = 0; previous < index; ++previous) {
        if (buffers[index] == buffers[previous]) return false;
      }
    }
    ComPtr<ID3D12Resource> extra;
    return frontend.GetBuffer(game.BufferCount, IID_PPV_ARGS(&extra)) == DXGI_ERROR_INVALID_CALL && extra == nullptr;
  };
  {
    dxgi::FrontendDx12 frontend(split);
    const auto begins = bound.begins;
    if (!check(frontend.initialized && has_game_buffers(frontend)
                   && frontend.ResizeBuffers(resized.BufferCount, 40, 40, game.Format, game.Flags) == DXGI_ERROR_INVALID_CALL
                   && bound.begins == begins
                   && frontend.ResizeBuffers(game.BufferCount, 40, 40, game.Format, game.Flags) == S_OK
                   && fixture.physical_resize.count == 0 && fixture.physical_desc.BufferCount == resized.BufferCount
                   && frontend.ResizeBuffers(0, 40, 40, game.Format, game.Flags) == S_OK && has_game_buffers(frontend),
               "host resize preserves six application buffers and the three-buffer physical chain")) return 1;
    adapter::Handoff handoff;
    handoff.setup.retained_output = physical;
    handoff.setup.description = game;
    if (!check(handoff.RefreshOutput() && handoff.setup.description.BufferCount == game.BufferCount,
               "reinitialization still supplies the application count to the SDK")) return 1;
  }
  const int sdk_replacement_writer = 0;
  ComPtr<ID3D12Fence> hold_host_base;
  if (!check(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&hold_host_base)) == S_OK
                 && physical->DisplayQueue()->Wait(hold_host_base.Get(), 1) == S_OK,
             "hold the display queue for the next host transition B")) return 1;
  const bool host_queued = base->Present(1, 0) == S_OK;
  const bool held = !base_writer->TryHandoffToWriter(&sdk_replacement_writer, *physical, 1)
      && physical->CanPresent(base_writer) && base_writer->SubmittedSequence() == 0;
  std::atomic_bool waiting_for_host{false};
  bool host_drained = false;
  std::thread wait_for_host([&] {
    waiting_for_host.store(true, std::memory_order_release);
    host_drained = base_writer->WaitForHostBaseHandoff(1);
  });
  const bool waiter_started = Await([&] { return waiting_for_host.load(std::memory_order_acquire); });
  const auto released = hold_host_base->Signal(1);
  wait_for_host.join();
  if (!check(host_queued && held && waiter_started && released == S_OK && host_drained
                 && fixture.presented.load() == 16 && base_writer->SubmittedSequence() == 1,
             "handoff finishes the previously admitted host B while the host still owns the original chain")) return 1;

  auto wrong_queue_factory = open_factory(true);
  if (!check(open_chain(wrong_queue_factory.Get(), fixture.application_queue.Get(), resized, &competing_chain)
                     == DXGI_ERROR_UNSUPPORTED
                 && competing_chain == nullptr && !wrong_queue_factory->Attached() && physical->CanPresent(base_writer)
                 && fixture.creations == 1 && *wraps == 0,
             "the application ingress queue cannot replace the retained chain's physical queue")) return 1;
  wrong_queue_factory.Reset();
  auto stale_description_factory = open_factory(true);
  if (!check(open_chain(stale_description_factory.Get(), physical->DisplayQueue(), description, &competing_chain)
                     == DXGI_ERROR_INVALID_CALL
                 && competing_chain == nullptr && !stale_description_factory->Attached()
                 && physical->CanPresent(base_writer) && fixture.creations == 1 && *wraps == 0,
             "a replacement cannot reuse the pre-resize description")) return 1;
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto stale = stale_description_factory->ReadRetainedResult();
  if (!check(stale.rejection != nullptr && std::string_view(stale.rejection) == "sdk-request"
                 && stale.field != nullptr && std::string_view(stale.field) == "Width"
                 && stale.expected == resized.Width && stale.observed == description.Width,
             "report the exact retained contract that stopped the replacement")) return 1;
#endif
  stale_description_factory.Reset();
  auto wrong_count_factory = open_factory(true);
  if (!check(open_chain(wrong_count_factory.Get(), physical->DisplayQueue(), game, &competing_chain)
                     == DXGI_ERROR_INVALID_CALL && competing_chain == nullptr && physical->CanPresent(base_writer),
             "a replacement cannot use the application count as a physical count")) return 1;
  wrong_count_factory.Reset();
  auto replacement_factory = open_factory(true);
  if (!check(open_chain(replacement_factory.Get(), physical->DisplayQueue(), resized, &sdk_chain) == S_OK
                 && replacement_factory->Attached() && sdk_chain.Get() == static_cast<IDXGISwapChain1*>(original_chain)
                 && physical->CanPresent(base_writer) && fixture.creations == 1 && *wraps == 0,
             "the replacement SDK receives the original chain on its bound queue without taking the host writer")) return 1;
  if (!check(Await([&] { return base_writer->TryHandoffToWriter(&sdk_replacement_writer, *physical, 1); })
                 && base->Present(1, 0) == DXGI_ERROR_INVALID_CALL && physical->CanPresent(&sdk_replacement_writer)
                 && physical->Chain() == original_chain && physical->DisplayQueue() == fixture.generation_queue.Get()
                 && fixture.creations == 1 && *wraps == 0,
             "ownership returns to the mock SDK only at the accepted B boundary")) return 1;
  for (unsigned index = 0; index < 3; ++index) {
    if (!check(fixture.AdmitTagged(Output::NEW_INTERPOLATION, 1, 0, sdk_chain.Get()) == S_OK,
               "the replacement SDK submits each generated output once")) return 1;
  }
  constexpr std::array expected{
      Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION, Output::OLD_SDK_BASE,
      Output::OLD_SDK_BASE, Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION, Output::OLD_SDK_BASE,
      Output::OLD_SDK_BASE,
      Output::OLD_SDK_BASE, Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION, Output::OLD_INTERPOLATION, Output::OLD_SDK_BASE,
      Output::BASE,
      Output::NEW_INTERPOLATION, Output::NEW_INTERPOLATION, Output::NEW_INTERPOLATION, Output::NEW_SDK_BASE};
  if (!check(fixture.AdmitTagged(Output::NEW_SDK_BASE, 1, 0, sdk_chain.Get()) == S_OK
                 && fixture.presented == expected.size() && fixture.creations == 1
                 && std::equal(expected.begin(), expected.end(), fixture.physical_outputs.begin()),
             "the physical receiver sees each old, transition and new base once")) return 1;

  bound.writer = &sdk_replacement_writer;
  {
    dxgi::FrontendDx12 frontend(split);
    fixture.next_sdk_resize = DXGI_ERROR_INVALID_CALL;
    if (!check(frontend.initialized && has_game_buffers(frontend)
                   && frontend.ResizeBuffers(game.BufferCount, 48, 48, game.Format, game.Flags) == DXGI_ERROR_INVALID_CALL
                   && fixture.sdk_resize.count == 0 && fixture.next_sdk_resize == S_OK && has_game_buffers(frontend)
                   && fixture.physical_desc.Width == game.Width && physical->CanPresent(bound.writer),
               "failed SDK resize keeps all six game buffers on the previous physical layout")) return 1;
    for (UINT index = 0; index < game.BufferCount; ++index) {
      bound.seeded = false;
      if (!check(frontend.GetCurrentBackBufferIndex() == index && frontend.Present(0, 0) == S_OK,
                 "advance the game ring through every index after replacement")) return 1;
    }
    if (!check(frontend.GetCurrentBackBufferIndex() == 0 && fixture.physical_desc.BufferCount == resized.BufferCount,
               "wrap the game index independently of the physical count")) return 1;
  }
  bound.route_color_to_sdk = false;
  constexpr auto sdr = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  constexpr auto pq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
  if (!check(physical->SetColorSpaceForWriter(fixture.sdk_proxy.As<IDXGISwapChain4>(), bound.writer, sdr) == S_OK,
             "reset the retained chain to SDR for the legacy color route comparison")) return 1;
  const auto sdk_color_calls = fixture.sdk_color_space_calls;
  const auto physical_color_calls = fixture.physical_color_space_calls;
  const auto legacy_begins = bound.legacy_begins;
  dxgi::FrontendDx12 legacy_frontend(settings);
  if (!check(legacy_frontend.initialized && legacy_frontend.SetColorSpace1(pq) == S_OK
                   && bound.legacy_begins == legacy_begins + 1 && fixture.sdk_color_space_calls == sdk_color_calls
                   && fixture.physical_color_space_calls == physical_color_calls + 1 && fixture.physical_color_space == pq
                   && physical->CanPresent(base_writer) && !physical->CanPresent(&sdk_replacement_writer)
                   && physical->Chain() == original_chain && fixture.creations == 1,
               "without the native color route, SDR to PQ succeeds only after relinquishing the SDK writer")) return 1;

  bound.writer = base_writer;
  fixture.proxy.Set(10, +[](cases::Mock::Com*, BOOL, IDXGIOutput*) -> HRESULT { return S_OK; });
  const auto check_replacement = [&](bool expected) {
    adapter::Owner owner;
    owner.handoff = std::make_unique<adapter::Handoff>();
    auto& handoff = *owner.handoff;
    handoff.base = base_writer;
    handoff.base_active = true;
    handoff.replacement = std::move(owner.window);
    // A null test runtime stops the worker before SDK initialization.
    const bool host = adapter::SelectBase(&owner, {});
    const bool started = handoff.worker.joinable();
    if (started) handoff.worker.join();
    return host && started == expected;
  };
  const auto check_fullscreen = [&](bool prepared, const char* message) {
    const auto source = bound.source;
    bound.seeded = false;
    if (!check(legacy_frontend.SetFullscreenState(TRUE, nullptr) == S_OK, "switch the managed receiver")) return false;
    const auto mode = base_writer->OutputMode();
    constexpr UINT chain_flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    constexpr UINT present_flags = DXGI_PRESENT_ALLOW_TEARING;
    return check(check_replacement(prepared) && mode.DisplayPaced(0, chain_flags, present_flags) == !prepared
                     && mode.DisplayPaced(1, chain_flags, present_flags) && mode.DisplayPaced(0, chain_flags, 0)
                     && mode.DisplayPaced(0, 0, present_flags) && legacy_frontend.Present(0, 0) == S_OK
                     && bound.source == source + (prepared ? 1 : 0), message);
  };
  if (!check_fullscreen(true, "a windowed physical receiver keeps preparing after a fullscreen request")) return 1;
  fixture.proxy.Set(11, +[](cases::Mock::Com*, BOOL* actual, IDXGIOutput**) -> HRESULT {
    *actual = TRUE;
    return S_OK;
  });
  if (!check_fullscreen(false, "a physical exclusive transition disables the prepare callback")) return 1;
  fixture.proxy.Set(11, +[](cases::Mock::Com*, BOOL*, IDXGIOutput**) -> HRESULT { return E_FAIL; });
  if (!check_fullscreen(false, "unreadable exclusive state keeps the host writer without starting replacement")) return 1;
  if (!check(legacy_frontend.SetFullscreenState(FALSE, nullptr) == S_OK && check_replacement(false),
             "an unconfirmed windowed request cannot start replacement")) return 1;
  fixture.proxy.Set(11, +[](cases::Mock::Com*, BOOL* actual, IDXGIOutput**) -> HRESULT {
    *actual = FALSE;
    return S_OK;
  });
  const auto previous_source = bound.source;
  if (!check(legacy_frontend.ResizeBuffers(0, 40, 40, game.Format, game.Flags) == S_OK
                 && check_replacement(true) && legacy_frontend.Present(0, 0) == S_OK && bound.source == previous_source + 1,
             "resize confirms the windowed receiver and restores both replacement and prepare")) return 1;
  fixture.proxy.Set(11, +[](cases::Mock::Com* object, BOOL*, IDXGIOutput**) -> HRESULT {
    object->Set(11, +[](cases::Mock::Com*, BOOL* actual, IDXGIOutput**) -> HRESULT {
      *actual = FALSE;
      return S_OK;
    });
    return E_FAIL;
  });
  return check_fullscreen(true, "recover a transient first fullscreen query at the same application transition") ? 0 : 1;
}

enum class SoftwarePressure { NONE, PRODUCER, DISPLAY_FENCE };

inline int RunPacedReceptionCase(UINT outputs, UINT physical_buffers, bool pace_output = true,
                                 SoftwarePressure pressure = SoftwarePressure::NONE) {
  namespace staged = backend::standalone_xefg_output;
  const auto check = [=](bool passed, const char* message) {
    std::printf("%s paced %ux/%u buffers: %s\n", passed ? "PASS" : "FAIL", outputs, physical_buffers, message);
    std::fflush(stdout);
    return passed;
  };
  Fixture fixture;
  fixture.simulate_interpolation = true;
  const bool software = pressure != SoftwarePressure::NONE;
  if (pressure == SoftwarePressure::DISPLAY_FENCE) {
    fixture.first_held_display_read = outputs - 3;
  }
  const bool legacy_pair = outputs == 2;
  fixture.backpressure_old_interpolation = !legacy_pair;
  if (legacy_pair) {
    fixture.old_callbacks = OldCallbacks::CONFIGURED_GROUP;
  }
  Fixture::active = &fixture;
  const DXGI_SWAP_CHAIN_DESC1 description{.Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = physical_buffers,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  if (!check(SUCCEEDED(fixture.InitializeFixture(description)), "WARP and the mock physical receiver initialize")) return 1;
  constexpr D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  if (!check(SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&fixture.generation_queue))),
             "the SDK writer owns a separate producer queue")) return 1;
  const auto physical = std::make_shared<staged::PhysicalOutput>(true);
  const auto timing = std::make_shared<staged::Timing>(fixture.application_queue.Get(), physical, true,
                                                       outputs - 1, nullptr, pace_output, nullptr, software);
  const auto window = reinterpret_cast<HWND>(&fixture);
  ComPtr<staged::Factory> factory;
  factory.Attach(new staged::Factory(window, fixture.factory.Get(), nullptr, fixture.graphics_device.Get(),
                                    &Fixture::CreatePhysical, &staged::SwapChain::Wrap, timing, nullptr, false, physical));
  ComPtr<IDXGISwapChain1> sdk_chain;
  if (!check(factory->CreateSwapChainForHwnd(fixture.generation_queue.Get(), window, &description, nullptr, nullptr,
                                           &sdk_chain) == S_OK
                 && timing->presenter != nullptr && physical->Chain() == fixture.proxy.As<IDXGISwapChain4>(),
             "the production stage wraps exactly one mock physical chain")) return 1;
  auto* receiver = timing->presenter;
  const auto stage = [&](staged::SwapChain* chain, ID3D12CommandQueue* producer, MarkerCommands* paint,
                         Output output, UINT marker, UINT interval = 0) -> HRESULT {
    ComPtr<ID3D12Resource> target;
    if (const auto result = chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target));
        FAILED(result)) return result;
    if (const auto result = paint->Begin(fixture.graphics_device.Get()); FAILED(result)) return result;
    paint->Paint(fixture.graphics_device.Get(), target.Get(), fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), marker);
    if (const auto result = paint->Submit(producer); FAILED(result)) return result;
    return fixture.AdmitTagged(output, interval, 0, chain);
  };
  const auto drain_display = [&](UINT count) {
    return Await([&] { return fixture.presented.load() >= count; })
        && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), count))
        && Await([&] { return fixture.display_progress->GetCompletedValue() >= count; })
        && fixture.presented.load() == count;
  };
  const auto output_is = [&](UINT index, Output output, UINT marker) {
    std::lock_guard lock(fixture.output_mutex);
    if (fixture.physical_outputs[index] != output) return false;
    const SIZE_T offset = index * Fixture::MARKER_STRIDE;
    const D3D12_RANGE read_range{offset, offset + 1};
    void* mapped = nullptr;
    if (FAILED(fixture.readback_markers->Map(0, &read_range, &mapped))) return false;
    const auto actual = static_cast<const uint8_t*>(mapped)[offset];
    const D3D12_RANGE no_writes{0, 0};
    fixture.readback_markers->Unmap(0, &no_writes);
    return actual == marker;
  };

  const auto first = receiver->BeginConfirmingOutputs();
  if (legacy_pair) {
    timing->BeginApplication(true, 7);
    timing->EndApplicationCall();
    timing->EndApplication(true);
    const auto source = timing->ConfirmedBatch(first + 1, outputs, 7);
    const auto receipt = timing->ConfirmedBatch(first + 1, outputs, 0, true);
    if (!check(source.batch.source_id == 7 && receipt.batch.outputs == 2 && receipt.batch.source_id == 0
                   && receipt.batch.period == 0 && receipt.batch.source_entry == 0
                   && receipt.nexus_legacy_pair,
               "the legacy count records the pair without substituting a source clock")) return 1;
    if (!check(stage(receiver, fixture.generation_queue.Get(), &fixture.sdk_base_copy,
                            Output::NEW_INTERPOLATION, 17, 1) == S_OK
                   && receiver->HasUnsettledOutputRange() && fixture.presented.load() == 0
                   && receiver->ReadPacingOwner() == backend::PacingOwner::UNCONFIRMED,
               "the borrowed I is admitted without physically presenting an unconfirmed pair")) return 1;
    staged::BaseFrame base;
    if (!check(receiver->ConfirmOutputs(first + 2, 2, 0, &base)
                   && Await([&] { return fixture.presented.load() == 1
                         && receiver->ReadPacingOwner() == backend::PacingOwner::NEXUS; })
                   && !base.PhysicallyAccepted(),
               "the confirmed I publishes Nexus on physical acceptance before B arrives")) return 1;
    if (!check(stage(receiver, fixture.generation_queue.Get(), &fixture.sdk_base_copy,
                            Output::NEW_SDK_BASE, 29, 1) == S_OK && drain_display(2)
                     && Await([&] { return base.PhysicallyAccepted()
                         && receiver->ReadPacingOwner() == backend::PacingOwner::NEXUS; })
                     && output_is(0, Output::NEW_INTERPOLATION, 17) && output_is(1, Output::NEW_SDK_BASE, 29)
                     && fixture.physical_arguments[0].first == 1 && fixture.physical_arguments[1].first == 1,
                 "managed physical I/B acceptance reports Nexus even with no timer hold")) return 1;
    timing->Suspend();
    timing->RecordPacingOwner(receipt.pacing_epoch, backend::PacingOwner::NEXUS);
    return check(receiver->ReadPacingOwner() == backend::PacingOwner::UNCONFIRMED,
                 "an invalidated confirmation cannot republish the retired pair's owner") ? 0 : 1;
  }
  if (outputs == 6 || pressure == SoftwarePressure::DISPLAY_FENCE) {
    const UINT queued = 3 * outputs;
    const auto release_producer = [pressure](ID3D12Fence* fence) {
      fence->Signal(pressure == SoftwarePressure::DISPLAY_FENCE ? 3 : 1);
    };
    std::unique_ptr<ID3D12Fence, decltype(release_producer)> producer_gate(fixture.block_old.Get(), release_producer);
    if (!check(receiver->HasWholeGroupCapacity(queued)
                   && SUCCEEDED(fixture.generation_queue->Wait(producer_gate.get(), 1)),
               "the full snapshot pool is available before holding the producer")) return 1;
    std::atomic<HRESULT> admission{E_PENDING};
    {
      std::jthread write([&] {
        for (UINT index = 0; index < queued; ++index) {
          const bool base = (index + 1) % outputs == 0;
          const auto output = (base ? Output::NEW_SDK_BASE : Output::NEW_INTERPOLATION);
          if (const auto result = stage(receiver, fixture.generation_queue.Get(), &fixture.sdk_base_copy,
                                        output, index + 1);
              result != S_OK) {
            admission.store(result);
            return;
          }
          // A source ID of zero keeps the oldest snapshot waiting on its
          // producer fence, leaving at least 17 jobs queued behind it.
          if (base && !receiver->ConfirmOutputs(first + index + 1, outputs)) {
            admission.store(E_UNEXPECTED);
            return;
          }
        }
        admission.store(software ? S_OK : receiver->Present(0, 0));
      });
      if (!check(Await([&] { return admission.load() != E_PENDING; }),
                 "all admissions return while the producer is held")) {
        release_producer(producer_gate.get());
        return 1;
      }
    }
    if (!check(admission.load() == (software ? S_OK : DXGI_ERROR_WAS_STILL_DRAWING) && producer_gate->GetCompletedValue() == 0
                   && receiver->AdmittedSequence() == first + queued && receiver->SubmittedSequence() == first
                   && fixture.presented.load() == 0 && !receiver->HasWholeGroupCapacity(1),
               "the entire snapshot ring is queued while the held producer has not signalled")) {
      std::printf("%ux admission receipt: result=0x%08lx admitted=%llu/%u physical=%u\n",
                  outputs, static_cast<unsigned long>(admission.load()),
                  static_cast<unsigned long long>(receiver->AdmittedSequence() - first), queued, fixture.presented.load());
      return 1;
    }

    if (pressure == SoftwarePressure::DISPLAY_FENCE) {
      if (!check(SUCCEEDED(producer_gate->Signal(1))
                     && Await([&] { return receiver->SubmittedSequence() == first + queued
                         && receiver->CanResizeHostBaseNow() && receiver->HasWholeGroupCapacity(outputs - 2); })
                     && !receiver->HasWholeGroupCapacity(outputs - 1),
                 "the output worker is idle with partial snapshot room and two GPU read gates held")) return 1;
      auto waiting = std::async(std::launch::async, [&] {
        return receiver->ReadyForNextStagedSource(outputs, std::chrono::milliseconds(1));
      });
      const bool awaiting_group = waiting.wait_for(std::chrono::milliseconds(15)) == std::future_status::timeout;
      const bool partial = SUCCEEDED(producer_gate->Signal(2))
          && Await([&] { return receiver->HasWholeGroupCapacity(outputs - 1); }, std::chrono::milliseconds(80))
          && !receiver->HasWholeGroupCapacity(outputs)
          && waiting.wait_for(std::chrono::milliseconds(15)) == std::future_status::timeout;
      const bool gpu_woke = SUCCEEDED(producer_gate->Signal(3))
          && waiting.wait_for(std::chrono::milliseconds(95)) == std::future_status::ready;
      if (!check(awaiting_group && partial && gpu_woke && waiting.get() && fixture.creations == 1,
                 "the last GPU read wakes whole-group admission without another worker notification or a stall timeout")) return 1;
    } else if (software) {
      constexpr auto blocking = std::chrono::milliseconds(1);
      if (!check(!receiver->ReadyForNextStagedSource(outputs, std::chrono::milliseconds(0)),
                 "a nonblocking source does not wait for a saturated snapshot ring")) return 1;
      auto waiting = std::async(std::launch::async, [&] { return receiver->ReadyForNextStagedSource(outputs, blocking); });
      const bool pending = waiting.wait_for(std::chrono::milliseconds(10)) == std::future_status::timeout;
      const auto release = producer_gate->Signal(1);
      if (!check(pending && SUCCEEDED(release) && waiting.get() && fixture.creations == 1,
                 "a blocking source waits for room and reuses the same software receiver")) return 1;
    }
    producer_gate.reset();
    if (!check(drain_display(queued)
                   && Await([&] { return receiver->SubmittedSequence() == first + queued; })
                   && receiver->Failure() == S_OK && fixture.creations == 1,
               "all queued outputs drain to the original physical chain")) {
      std::printf("%ux drain receipt: physical=%u/%u submitted=%llu failure=0x%08lx\n", outputs, fixture.presented.load(), queued,
                  static_cast<unsigned long long>(receiver->SubmittedSequence() - first),
                  static_cast<unsigned long>(receiver->Failure()));
      return 1;
    }
    bool ordered = true;
    for (UINT index = 0; index < queued; ++index) {
      const auto output = ((index + 1) % outputs == 0 ? Output::NEW_SDK_BASE : Output::NEW_INTERPOLATION);
      if (!output_is(index, output, index + 1)) {
        std::printf("%ux FIFO mismatch at physical output %u of %u\n", outputs, index + 1, queued);
        ordered = false;
      }
    }
    return check(ordered, "queued I and B retain their pixels and FIFO order") ? 0 : 1;
  }
  timing->BeginApplication(true, 1);
  for (UINT position = 0; position < outputs; ++position) {
    const auto output = (position + 1 == outputs ? Output::NEW_SDK_BASE : Output::NEW_INTERPOLATION);
    if (!check(stage(receiver, fixture.generation_queue.Get(), &fixture.sdk_base_copy, output, position + 1) == S_OK,
               "SDK-style staged Present admits the next output before confirmation")) return 1;
  }
  timing->EndApplicationCall();
  DXGI_SWAP_CHAIN_DESC1 actual{};
  if (!check(SUCCEEDED(receiver->GetDesc1(&actual)) && actual.BufferCount == physical_buffers && fixture.creations == 1
                 && receiver->GetCurrentBackBufferIndex() == outputs % physical_buffers
                 && receiver->HasUnsettledOutputRange(),
             "the full unsettled batch wraps the virtual buffers without expanding the physical chain")) return 1;
  if (!check(SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1))
                 && Await([&] { return fixture.old_progress->GetCompletedValue() == 1; })
                 && !Await([&] { return fixture.presented.load() != 0 || receiver->SubmittedSequence() != first; },
                           std::chrono::milliseconds(50)),
             "completed producer writes cannot advance the physical chain before confirmation")) return 1;
  if (!check(receiver->ConfirmOutputs(first + outputs, outputs, 1) && !receiver->HasUnsettledOutputRange()
                 && drain_display(outputs),
             "confirmation releases the whole batch to the original receiver")) return 1;
  for (UINT position = 0; position < outputs; ++position) {
    const auto output = (position + 1 == outputs ? Output::NEW_SDK_BASE : Output::NEW_INTERPOLATION);
    if (!check(output_is(position, output, position + 1), "I ordinals and B retain their pixels and submission order")) return 1;
  }
  if (outputs != 4) return 0;

  ComPtr<IDXGISwapChain1> replacement;
  std::atomic_bool retiring{false}, retired{false};
  std::jthread retirement;
  const auto release_gate = [&](int*) {
    fixture.teardown.store(true);
    fixture.block_old->Signal(1);
  };
  int gate_key = 0;
  const std::unique_ptr<int, decltype(release_gate)> gate_scope(&gate_key, release_gate);
  timing->BeginApplication(true, 2);
  if (!check(stage(receiver, fixture.generation_queue.Get(), &fixture.sdk_base_copy, Output::OLD_INTERPOLATION, 10) == S_OK,
             "the next group admits I while the simulated SDK still owes its tail")) return 1;
  timing->EndApplicationCall();
  if (!check(receiver->ConfirmOutputs(first + 2 * outputs, outputs, 2) && receiver->HasUnsettledOutputRange()
                 && Await([&] {
                      std::lock_guard lock(fixture.output_mutex);
                      return fixture.blocked_interpolation.attempts != 0
                          && (fixture.blocked_interpolation.flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
                    }),
             "confirmation records the missing tail and the physical receiver backpressures I")) return 1;
  for (UINT position = 1; position < outputs; ++position) {
    const auto output = (position + 1 == outputs ? Output::NEW_SDK_BASE : Output::OLD_INTERPOLATION);
    if (!check(stage(receiver, fixture.generation_queue.Get(), &fixture.sdk_base_copy, output, 10 + position) == S_OK,
               "the confirmed tail can arrive while the physical receiver backpressures I")) return 1;
  }
  timing->Suspend();
  if (!check(!receiver->HasUnsettledOutputRange() && drain_display(outputs + 1)
                 && output_is(outputs, Output::NEW_SDK_BASE, 10 + outputs - 1),
             "invalidating cadence cancels the stale I retries and lets the same group's B through")) return 1;
  const auto old_interpolation_attempts = [&] {
    std::lock_guard lock(fixture.output_mutex);
    return fixture.blocked_interpolation.attempts;
  };
  const auto attempts_before_handoff = old_interpolation_attempts();

  const auto next_timing = std::make_shared<staged::Timing>(fixture.application_queue.Get(), physical, false);
  if (!check(staged::SwapChain::Wrap(physical->Chain(), factory.Get(), fixture.application_queue.Get(),
                                   physical->DisplayQueue(), next_timing.get(), &replacement) == S_OK,
             "the successor attaches to the same physical output")) return 1;
  if (!check(SUCCEEDED(fixture.generation_queue->Wait(fixture.block_old.Get(), 1))
                 && stage(receiver, fixture.generation_queue.Get(), &fixture.sdk_base_copy, Output::OLD_INTERPOLATION, 20) == S_OK
                 && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 2)),
             "an old unconfirmed snapshot owns a write behind the held producer fence")) return 1;
  std::deque<staged::BaseFrame> pending_bases;
  if (!check(receiver->RetireTo(next_timing->presenter, &pending_bases)
                 && receiver->Present(0, 0) == DXGI_ERROR_INVALID_CALL,
             "ownership moves and rejects further old submissions")) return 1;
  retirement = std::jthread([chain = std::move(sdk_chain), &retiring, &retired]() mutable {
    retiring.store(true);
    chain.Reset();
    retired.store(true);
  });
  if (!check(Await([&] { return retiring.load(); })
                 && stage(next_timing->presenter, fixture.application_queue.Get(), &fixture.app_marker, Output::NEW_SDK_BASE, 21) == S_OK
                 && drain_display(outputs + 2) && output_is(outputs + 1, Output::NEW_SDK_BASE, 21)
                 && fixture.old_progress->GetCompletedValue() == 1 && fixture.creations == 1
                 && !Await([&] { return retired.load(); }, std::chrono::milliseconds(50)),
             "the next B reaches the original receiver before the old snapshot can retire")) return 1;
  return check(SUCCEEDED(fixture.block_old->Signal(1)) && Await([&] { return retired.load(); })
                   && fixture.old_progress->GetCompletedValue() == 2 && fixture.presented.load() == outputs + 2
                   && old_interpolation_attempts() == attempts_before_handoff,
               "old snapshot retirement completes after the producer fence without a late I") ? 0 : 1;
}

inline int RunSnapshotDeadlineCase() {
  namespace staged = backend::standalone_xefg_output;
  const auto check = [](bool passed, const char* message) {
    std::printf("%s snapshot deadline: %s\n", passed ? "PASS" : "FAIL", message);
    std::fflush(stdout);
    return passed;
  };

  Fixture fixture;
  constexpr DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC queue_description{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  constexpr UINT snapshot_count = 4;
  staged::StagedOutput output;
  if (!check(SUCCEEDED(fixture.InitializeFixture(description))
                 && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&fixture.display_queue)))
                 && SUCCEEDED(output.Initialize(fixture.application_queue.Get(), fixture.display_queue.Get(),
                                                fixture.proxy.As<IDXGISwapChain4>(), description.BufferCount, snapshot_count)),
             "WARP queues, mock receiver, and production snapshot pool initialize")) return 1;
  const std::unique_ptr<void, decltype(&CloseHandle)> deadline(CreateEventW(nullptr, TRUE, TRUE, nullptr), &CloseHandle);
  const auto release_gates = [&](int*) { fixture.block_old->Signal(2); };
  int gate_key = 0;
  const std::unique_ptr<int, decltype(release_gates)> gate_scope(&gate_key, release_gates);
  const auto wait_with_deadline = [&](UINT snapshot, HRESULT expected) {
    std::atomic<HRESULT> result{E_PENDING};
    std::jthread wait([&] { result.store(output.WaitForSnapshot(snapshot, deadline.get())); });
    if (!Await([&] { return result.load() != E_PENDING; })) {
      fixture.block_old->Signal(2);
      return false;
    }
    return result.load() == expected;
  };

  UINT virtual_slot = 0, old_snapshot = 0;
  uint64_t old_ready = 0;
  if (!check(deadline != nullptr && SUCCEEDED(fixture.application_queue->Wait(fixture.block_old.Get(), 1))
                 && output.AdmitSnapshot(false, &virtual_slot, &old_ready, &old_snapshot) == S_OK
                 && SUCCEEDED(fixture.application_queue->Wait(fixture.block_old.Get(), 2))
                 && wait_with_deadline(old_snapshot, S_FALSE)
                 && output.HandoffFence()->GetCompletedValue() < old_ready,
             "a preset deadline returns S_FALSE while the actual old producer fence is held")) return 1;

  output.ReleaseSnapshot(old_snapshot, 0);
  std::array<UINT, snapshot_count - 1> newer_snapshots{};
  uint64_t newer_ready = 0;
  for (auto& snapshot : newer_snapshots) {
    if (!check(output.AdmitSnapshot(false, &virtual_slot, &newer_ready, &snapshot) == S_OK && snapshot != old_snapshot,
               "a new admission uses another slot while the released old snapshot is still being written")) return 1;
  }
  UINT reused_snapshot = 0;
  uint64_t reused_ready = 0;
  if (!check(!output.SnapshotWritable()
                 && output.AdmitSnapshot(false, &virtual_slot, &reused_ready, &reused_snapshot) == DXGI_ERROR_WAS_STILL_DRAWING
                 && output.HandoffFence()->GetCompletedValue() < old_ready,
             "pressure cannot reclaim the released slot before its producer fence")) return 1;

  if (!check(SUCCEEDED(fixture.block_old->Signal(1))
                 && Await([&] { return output.HandoffFence()->GetCompletedValue() == old_ready; })
                 && output.AdmitSnapshot(false, &virtual_slot, &reused_ready, &reused_snapshot) == S_OK
                 && reused_snapshot == old_snapshot && reused_ready > newer_ready
                 && wait_with_deadline(reused_snapshot, S_FALSE)
                 && output.HandoffFence()->GetCompletedValue() == old_ready,
             "the retired slot is reusable and its old fence cannot make the new write ready")) return 1;

  if (!check(ResetEvent(deadline.get()) != FALSE && SUCCEEDED(fixture.block_old->Signal(2))
                 && Await([&] { return output.HandoffFence()->GetCompletedValue() == reused_ready; })
                 && wait_with_deadline(newer_snapshots.front(), S_OK)
                 && output.WaitForSnapshot(reused_snapshot) == S_OK,
             "the producer can complete before the deadline and the default wait still reports readiness")) return 1;
  for (const auto snapshot : newer_snapshots) {
    output.ReleaseSnapshot(snapshot, 0);
  }
  output.ReleaseSnapshot(reused_snapshot, 0);
  return 0;
}

inline int RunEarlyGuideOwnershipCase() {
  struct GuideFixture : Fixture {
    std::array<ID3D12Resource*, 2> tagged_guides{};
  } fixture;
  const auto check = [](bool passed, const char* message) {
    if (!passed) std::printf("FAIL staged DX12 early guide ownership: %s\n", message);
    return passed;
  };

  Fixture::active = &fixture;
  constexpr DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC queue_description{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  if (!check(SUCCEEDED(fixture.InitializeFixture(description))
                 && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&queue_description,
                                                                          IID_PPV_ARGS(&fixture.generation_queue))),
             "WARP application and SDK queues initialize")) return 1;
  fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
  fixture.runtime->compatibility_capacity = 5;
  fixture.runtime->xefgSwapChainD3D12TagFrameResource = +[](xefg_swapchain_handle_t handle, ID3D12CommandList* commands,
                                                          uint32_t, const xefg_swapchain_d3d12_resource_data_t* tag) {
    auto& capture = static_cast<GuideFixture&>(*reinterpret_cast<cases::Mock*>(handle));
    if (tag->type == XEFG_SWAPCHAIN_RES_MOTION_VECTOR || tag->type == XEFG_SWAPCHAIN_RES_DEPTH) {
      if (commands == nullptr || tag->validity != XEFG_SWAPCHAIN_RV_ONLY_NOW) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
      }
      capture.tagged_guides[tag->type == XEFG_SWAPCHAIN_RES_MOTION_VECTOR ? 0 : 1] = tag->pResource;
    }
    return XEFG_SWAPCHAIN_RESULT_SUCCESS;
  };

  sdk::EarlyGuides guides{.originals = {fixture.motion_texture, fixture.depth_texture},
                          .fence = fixture.application_progress, .value = 1, .source_epoch = 1};
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  // Half-resolution guides reach the SDK without dilation masking their texture identity.
  for (size_t index = 0; index < guides.images.size(); ++index) {
    auto shape = guides.originals[index]->GetDesc();
    if (!check(SUCCEEDED(fixture.graphics_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape,
                   D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&guides.images[index]))),
               "the early pack supplies distinct private M/D textures")) return 1;
  }
  // Both values are available so a mismatched value tests identity without stalling the queue.
  if (!check(SUCCEEDED(fixture.application_queue->Signal(guides.fence.Get(), guides.value + 1)),
             "the application queue signals the guide input fence")) return 1;

  sdk::Window window;
  if (!check(window.Initialize({.runtime = fixture.runtime, .queue = fixture.generation_queue.Get(),
                 .factory = fixture.factory.Get(), .window = reinterpret_cast<HWND>(&fixture), .description = description,
                 .maximum_interpolations = 3, .settings = {.interpolations = 3}, .create_paced_output = &Fixture::CreatePhysical,
                 .managed_handoff = true, .application_queue = fixture.application_queue.Get()}) == XEFG_SWAPCHAIN_RESULT_SUCCESS
                 && window.StagedPresenter() != nullptr,
             "the real Window uses the staged high-multiplier path")) return 1;

  enum class GuideCase { MATCH, WRONG_SEQUENCE, WRONG_ORIGINAL, WRONG_VALUE };
  constexpr std::array guide_cases{
      std::pair{GuideCase::MATCH, "matching source and fence tag the two early images"},
      std::pair{GuideCase::WRONG_SEQUENCE, "a different source tags the normal ingress copies"},
      std::pair{GuideCase::WRONG_ORIGINAL, "a different original texture tags the normal ingress copies"},
      std::pair{GuideCase::WRONG_VALUE, "a different guide fence value tags the normal ingress copies"}};
  const auto release_gate = [&](ID3D12Fence* fence) { fence->Signal(static_cast<uint64_t>(guide_cases.size())); };
  const std::unique_ptr<ID3D12Fence, decltype(release_gate)> gate_scope(fixture.block_old.Get(), release_gate);
  ID3D12Fence* base_read_fence = nullptr;
  uint64_t base_read_value = 0;
  uint32_t sequence = 0;
  for (const auto& [test_case, expected] : guide_cases) {
    ++sequence;
    auto early = std::make_shared<sdk::EarlyGuides>(guides);
    early->source_sequence = sequence;
    if (test_case == GuideCase::WRONG_SEQUENCE) ++early->source_sequence;
    if (test_case == GuideCase::WRONG_ORIGINAL) early->originals[1] = guides.images[1];
    if (test_case == GuideCase::WRONG_VALUE) ++early->value;
    const sdk::Frame frame{.base = {.texture = fixture.backbuffers.back().Get(), .state = D3D12_RESOURCE_STATE_PRESENT},
        .motion = {.texture = fixture.motion_texture.Get()}, .depth = {.texture = fixture.depth_texture.Get()},
        .source_epoch = guides.source_epoch, .source_sequence = sequence, .color_version = sequence, .present_id = sequence,
        .camera_valid = true, .do_not_wait = true, .guides_fence = guides.fence.Get(), .guides_value = guides.value,
        .early_guides = early};

    fixture.tagged_guides = {};
    sdk::Receipt receipt;
    if (!check(SUCCEEDED(fixture.generation_queue->Wait(fixture.block_old.Get(), sequence))
                   && window.Prepare(frame, &receipt) == XEFG_SWAPCHAIN_RESULT_SUCCESS
                   && receipt.prepare_result == S_OK && receipt.resources_tagged && receipt.interpolation_enabled,
               "production Prepare reaches SDK resource tagging")) return 1;
    for (size_t index = 0; index < fixture.tagged_guides.size(); ++index) {
      auto* tagged = fixture.tagged_guides[index];
      auto* original = guides.originals[index].Get();
      if (!check(tagged != nullptr && tagged != original && tagged->GetDesc().Format == original->GetDesc().Format
                     && (tagged == guides.images[index].Get()) == (test_case == GuideCase::MATCH), expected)) return 1;
    }

    if (!check(receipt.color_read_submitted && receipt.first_read_fence != nullptr
                   && receipt.first_read_fence != guides.fence.Get()
                   && (base_read_fence == nullptr || receipt.first_read_fence == base_read_fence)
                   && receipt.first_read_value > base_read_value
                   && Await([&] { return receipt.first_read_fence->GetCompletedValue() == receipt.first_read_value; }),
               "B first-read stays on the ingress fence while the SDK queue is held")) return 1;
    base_read_fence = receipt.first_read_fence;
    base_read_value = receipt.first_read_value;
    if (!check(SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), sequence))
                   && SUCCEEDED(fixture.block_old->Signal(sequence))
                   && Await([&] { return fixture.old_progress->GetCompletedValue() == sequence; })
                   && window.CancelPending() == XEFG_SWAPCHAIN_RESULT_SUCCESS,
               "the tested slot retires before reuse")) return 1;
  }
  return 0;
}

enum class CopyOrderPreference { OFF, UNCLAIMED, ON };

inline int RunDx11CopyOrderCase(CopyOrderPreference preference) {
  namespace staged = backend::standalone_xefg_output;
  constexpr UINT present_flags = DXGI_PRESENT_ALLOW_TEARING;
  const auto check = [=](bool passed, const char* message) {
    if (!passed) std::printf("FAIL DX11 copy ordering mode %u: %s\n", static_cast<unsigned>(preference), message);
    return passed;
  };
  Fixture fixture;
  fixture.simulate_interpolation = true;
  Fixture::active = &fixture;
  constexpr DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING};
  constexpr D3D12_COMMAND_QUEUE_DESC direct{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  if (!check(SUCCEEDED(fixture.InitializeFixture(description))
                 && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&direct, IID_PPV_ARGS(&fixture.generation_queue))),
             "the Bridge and mock Intel writer own distinct WARP queues")) return 1;
  fixture.runtime->xefgSwapChainD3D12InitFromSwapChainDesc =
      +[](xefg_swapchain_handle_t, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
          const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, ID3D12CommandQueue* queue,
          IDXGIFactory2* factory, const xefg_swapchain_d3d12_init_params_t* initialization) {
        auto& mock = *Fixture::active;
        if (queue != mock.application_queue.Get()) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
        mock.initialization = *initialization;
        ++mock.initializations;
        ComPtr<IDXGISwapChain1> chain;
        return (SUCCEEDED(factory->CreateSwapChainForHwnd(mock.generation_queue.Get(), hwnd, desc, fullscreen, nullptr, &chain))
                && SUCCEEDED(chain.As(&mock.sdk_chain)))
            ? XEFG_SWAPCHAIN_RESULT_SUCCESS : XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
      };

  auto* const source = fixture.application_queue.Get();
  ComPtr<ID3D12Fence> hold_display;
  if (!check(SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&hold_display))),
             "the physical display queue can be held independently of the producer")) return 1;
  staged::BridgeCopyOrder order;
  order.SetQueue(source);
  sdk::Window window;
  const auto release_gate = [&](ID3D12Fence* fence) {
    fence->Signal(1);
    hold_display->Signal(1);
  };
  const std::unique_ptr<ID3D12Fence, decltype(release_gate)> gate_scope(fixture.block_old.Get(), release_gate);
  const auto initialized = window.Initialize({.runtime = fixture.runtime, .queue = source, .factory = fixture.factory.Get(),
      .window = reinterpret_cast<HWND>(&fixture), .description = description, .maximum_interpolations = 1,
      .settings = {.interpolations = 1}, .create_paced_output = &Fixture::CreatePhysical,
      .bridge_copy_order = (preference == CopyOrderPreference::OFF ? nullptr : &order)});
  if (!check(initialized == XEFG_SWAPCHAIN_RESULT_SUCCESS && window.StagedPresenter() != nullptr,
             "the production unmanaged 2x Window uses the staged physical output in all modes")) return 1;
  if (!check(fixture.copy_order_control.has_value() == (preference != CopyOrderPreference::OFF),
             "only the requested path publishes a Bridge drain callback")) return 1;
  if (preference == CopyOrderPreference::ON) {
    const auto control = backend::TakeXeFGDx11CopyOrderControl(window.SwapChain());
    if (!check(control.context != nullptr && control.before_drain != nullptr
                   && backend::TakeXeFGDx11CopyOrderControl(window.SwapChain()).context == nullptr,
               "the DX11 frontend claim enables ordering and consumes the callback once")) return 1;
  }

  const auto present = [&](uint32_t id, sdk::Receipt* receipt) {
    const sdk::Frame frame{.base = {.texture = fixture.backbuffers.back().Get(), .state = D3D12_RESOURCE_STATE_PRESENT},
        .motion = {.texture = fixture.motion_texture.Get()}, .depth = {.texture = fixture.depth_texture.Get()},
        .source_epoch = 1, .source_sequence = id, .color_version = id, .present_id = id, .camera_valid = true};
    return window.Prepare(frame, receipt) == XEFG_SWAPCHAIN_RESULT_SUCCESS && receipt->prepare_result == S_OK
        && SUCCEEDED(source->Signal(fixture.old_progress.Get(), id))
        && SUCCEEDED(fixture.generation_queue->Wait(fixture.old_progress.Get(), id))
        && window.Present(0, present_flags, nullptr, receipt) == S_OK;
  };
  sdk::Receipt receipt;
  if (!check(present(1, &receipt) && receipt.reset_history && Await([&] { return fixture.presented.load() == 1; })
                 && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 1))
                 && Await([&] { return fixture.display_progress->GetCompletedValue() == 1; })
                 && SUCCEEDED(fixture.display_queue->Wait(hold_display.Get(), 1))
                 && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 2)),
             "the warmup retires before the physical queue is held")) return 1;
  if (!check(present(2, &receipt) && receipt.GeneratedOutputWasQueued() && fixture.old_wait_enqueued
                 && SUCCEEDED(source->Signal(fixture.application_progress.Get(), 1)),
             "an eligible I is admitted while its writer is still held")) return 1;
  const auto source_finished = [&] { return fixture.application_progress->GetCompletedValue() == 1; };
  const bool expect_order = preference == CopyOrderPreference::ON;
  if (!check(window.StagedPresenter()->HasCopyOrderWait() == expect_order
                 && Await(source_finished, expect_order ? std::chrono::milliseconds(100) : std::chrono::seconds(4)) != expect_order,
             "only a claimed On window prevents the next Bridge work from passing the held I")) return 1;
  if (!check(fixture.AdmitTagged(Output::OLD_SDK_BASE, 0, present_flags) == S_OK, "the matching B has been accepted")) return 1;
  if (preference == CopyOrderPreference::UNCLAIMED) {
    // Old companions cannot claim the control. Stop must still drain queued I and B.
    window.StagedPresenter()->StopReceivingOutputs();
  }
  if (!check(SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 3))
                 && SUCCEEDED(fixture.block_old->Signal(1))
                 && Await([&] { return fixture.old_progress->GetCompletedValue() == 3 && fixture.presented.load() >= 2; })
                 && fixture.display_progress->GetCompletedValue() == 1
                 && (!expect_order || !Await(source_finished, std::chrono::milliseconds(100))),
             "producer retirement and submission to the mock physical chain do not release a held display copy")) return 1;
  if (!check(SUCCEEDED(hold_display->Signal(1))
                 && Await(source_finished) && Await([&] { return fixture.presented.load() == 3; })
                 && fixture.physical_outputs[1] == Output::OLD_INTERPOLATION && fixture.physical_outputs[2] == Output::OLD_SDK_BASE,
             "after the display queue is released, the Bridge advances and both accepted frames reach the physical chain")) return 1;
  return check(window.Close() == XEFG_SWAPCHAIN_RESULT_SUCCESS && fixture.graphics_device->GetDeviceRemovedReason() == S_OK,
               "both queues and the owner retire cleanly") ? 0 : 1;
}

inline bool RunManagedDx11ColdCase(sdk::PacingMode mode) {
  namespace staged = backend::standalone_xefg_output;
  Fixture fixture;
  Fixture::active = &fixture;
  constexpr DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr uint32_t requested_interpolations = 2;
  if (FAILED(fixture.InitializeFixture(description))) return false;
  fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
  fixture.runtime->compatibility_capacity = 3;

  const backend::CreateWindowDx12 create{
      .queue = fixture.application_queue.Get(), .factory = fixture.factory.Get(),
      .window = reinterpret_cast<HWND>(&fixture), .description = &description};
  struct Initialization {
    bool attempted_sdk = false;
    bool sdk_refused = false;
  } initialization;
  const adapter::Options options{
      .context = &initialization,
      .settings = {.interpolations = requested_interpolations, .pacing_mode = mode},
      .create_paced_output = &Fixture::CreatePhysical, .pace_output = false,
      .select_base = &Fixture::Select, .select_base_with_flags = &Fixture::SelectWithFlags,
      .observe_initialization = +[](const sdk::InitializationCapacity& capacity, xefg_swapchain_result_t result,
                                   bool, void* context) noexcept {
        auto& state = *static_cast<Initialization*>(context);
        if (capacity.sdk_direct) {
          state.attempted_sdk = true;
          state.sdk_refused = result == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
        }
      },
      .managed_dx11_bridge = true};
  ComPtr<IDXGISwapChain4> frontend;
  void* context = nullptr;
  if (adapter::Create(&create, options, &context, &frontend, nullptr, nullptr, fixture.runtime)
      != backend::WindowResult::READY) return false;
  ComPtr<ID3D12Fence> base_ready, guides_ready;
  const auto release = [&](void* value) {
    // Release the input gates before owner destruction drains ingress.
    if (base_ready != nullptr) {
      base_ready->Signal(1);
    }
    if (guides_ready != nullptr) {
      guides_ready->Signal(1);
    }
    fixture.block_old->Signal(1);
    frontend.Reset();
    // SelectBase can still be initializing the replacement against this
    // fixture. TryDestroy defers managed DX11 retirement while it does.
    if (!Await([value] { return adapter::TryDestroy(value); })) {
      std::fputs("FAIL managed DX11 cold owner retirement timed out\n", stderr);
      std::fflush(stderr);
      std::_Exit(EXIT_FAILURE);
    }
  };
  const std::unique_ptr<void, decltype(release)> owner_scope(context, release);
  auto& owner = *static_cast<adapter::Owner*>(context);
  if (owner.handoff == nullptr) return false;
  const auto& output = owner.handoff->setup.retained_output;
  if (fixture.creations != 1 || output == nullptr || !owner.handoff->setup.managed_dx11_bridge
      || fixture.application_queue == fixture.generation_queue || fixture.application_queue == fixture.display_queue
      || fixture.generation_queue == fixture.display_queue || output->DisplayQueue() != fixture.display_queue.Get()
      || owner.handoff->setup.bridge_copy_order != nullptr) return false;

  const auto settings = adapter::QueryDiagnostics(context).settings;
  if (mode == sdk::PacingMode::INTEL_SDK) {
    // A mock without the verified SDK image cannot attach the Intel relay.
    // Its refusal must leave the request intact and a real legacy receiver eligible.
    if (!initialization.attempted_sdk || !initialization.sdk_refused
        || fixture.initialized_interpolations != std::vector{1u}
        || settings.requested.interpolations != requested_interpolations || settings.applied_interpolations != 1
        || settings.interpolation_state != sdk::SettingState::SDK_REJECTED) return false;
    if (!adapter::SelectBase(context, {.interpolations = requested_interpolations,
                                      .pacing_mode = sdk::PacingMode::NEXUS_SOFTWARE})) return false;
    // Inject the relay's transferred receipt for a B which reached DXGI
    // before the application got WAS_STILL_DRAWING.
    auto& retry = owner.handoff->retry_base;
    retry = {.image = fixture.backbuffers.back(), .source_sequence = 7,
             .physical_acceptance = std::make_shared<std::atomic_bool>(true),
             .interval = 1, .flags = DXGI_PRESENT_DO_NOT_WAIT};
    owner.pending = true;
    owner.retry_flags = retry.flags;
    owner.retry_interval = retry.interval;
    owner.receipt.source_epoch = 1;
    owner.receipt.source_sequence = retry.source_sequence;
    backend::WindowReceiptDx12 receipt;
    return adapter::Present(context, 1, DXGI_PRESENT_DO_NOT_WAIT, &receipt) == S_OK
        && owner.status.accepted_app_presents == 1 && owner.status.last_source_sequence == 7
        && receipt.source_sequence == 7 && fixture.presented == 0 && retry.image == nullptr;
  }
  if (initialization.attempted_sdk || settings.applied_interpolations != requested_interpolations
      || !owner.window->UsesNexusSoftwareOutput() || FAILED(fixture.generation_queue->Wait(fixture.block_old.Get(), 1))) {
    return false;
  }
  if (FAILED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&base_ready)))
      || FAILED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&guides_ready)))) return false;

  const sdk::Frame frame{
      .base = {.texture = fixture.backbuffers.back().Get(), .state = D3D12_RESOURCE_STATE_PRESENT},
      .motion = {.texture = fixture.motion_texture.Get()},
      .depth = {.texture = fixture.depth_texture.Get()},
      .producer_fence = base_ready.Get(), .producer_value = 1,
      .source_epoch = 1, .source_sequence = 1, .color_version = 1, .present_id = 1,
      .camera_valid = false, .enabled = true, .do_not_wait = true,
      .guides_fence = guides_ready.Get(), .guides_value = 1};
  sdk::Receipt receipt;
  if (owner.window->Prepare(frame, &receipt) != XEFG_SWAPCHAIN_RESULT_SUCCESS
      || !receipt.color_read_submitted || receipt.first_read_fence == nullptr || receipt.first_read_value == 0
      || receipt.first_read_fence == base_ready.Get() || receipt.first_read_fence == guides_ready.Get()
      || receipt.interpolation_enabled || receipt.resources_tagged) {
    std::puts("FAIL managed DX11 camera-invalid source must submit a B-only ingress read");
    return false;
  }
  const auto base_read_retired = [&] {
    const auto completed = receipt.first_read_fence->GetCompletedValue();
    return completed != UINT64_MAX && completed >= receipt.first_read_value;
  };
  if (Await(base_read_retired, std::chrono::milliseconds(75))) {
    std::puts("FAIL managed DX11 camera-invalid B read retired before its producer");
    return false;
  }
  if (FAILED(base_ready->Signal(1))) return false;
  if (!Await(base_read_retired)) {
    std::puts("FAIL managed DX11 camera-invalid B first read did not retire with M/D held");
    return false;
  }
  return guides_ready->GetCompletedValue() == 0 && fixture.block_old->GetCompletedValue() == 0;
}

inline int Run() {
  const int gate_retirement = RunFirstGateRetirementCase();
  const int native_admission = RunNativeInitializationAdmissionCase();
  const int native_factory = RunNativeFactoryOwnershipCase();
  const int capacity = RunCase(false);
  const int pending_interpolation = RunCase(true);
  const int physical_backpressure =
      RunCase(true, PresentStatus::NORMAL, OldCallbacks::INTERPOLATION_THEN_ASYNC_BASE, false,
              PendingInterpolation::PHYSICAL_BACKPRESSURE);
  const int missing_base = RunCase(true, PresentStatus::MISSING, OldCallbacks::BASE);
  const int zero_base = RunCase(true, PresentStatus::ZERO, OldCallbacks::BASE, true);
  const int missing_pair = RunCase(true, PresentStatus::MISSING, OldCallbacks::INTERPOLATION_THEN_ASYNC_BASE);
  const int zero_pair = RunCase(true, PresentStatus::ZERO, OldCallbacks::INTERPOLATION_THEN_ASYNC_BASE);
  const int confirmation_capacity = RunCase(true, PresentStatus::NORMAL, OldCallbacks::SYNCHRONOUS_FOUR);
  const int snapshot_saturation = RunCase(true, PresentStatus::NORMAL, OldCallbacks::SATURATE_PACED_RING);
  const int staged_retry = RunCase(true, PresentStatus::NORMAL, OldCallbacks::STAGED_RETRY);
  const int managed_dx11_retry = RunCase(true, PresentStatus::NORMAL, OldCallbacks::STAGED_RETRY, false,
                                        PendingInterpolation::PRODUCER_FENCE, ColdCapacity::EXACT, false,
                                        TailDelivery::SHORT, true);
  const int base_acknowledgement = RunCase(true, PresentStatus::NORMAL, OldCallbacks::BASE_ACKNOWLEDGEMENT);
  const int hot_multiplier = RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIGURED_GROUP);
  const int in_place_multiplier = RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIGURED_GROUP, false,
                                         PendingInterpolation::PRODUCER_FENCE, ColdCapacity::EXACT, true);
  const int shared_cold_capacity = RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIGURED_GROUP, false,
                                          PendingInterpolation::PRODUCER_FENCE, ColdCapacity::SHARED_PROFILE);
  const int hot_profile_return = RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIGURED_GROUP, false,
                                        PendingInterpolation::PRODUCER_FENCE, ColdCapacity::HOT_PROFILE_RETURN);
  const int legacy_profile_first = RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIGURED_GROUP, false,
                                           PendingInterpolation::PRODUCER_FENCE, ColdCapacity::LEGACY_PROFILE_FIRST);
  const auto confirmed_tail = [](TailDelivery tail) {
    return RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIRMED_ASYNC_TAIL, false,
                   PendingInterpolation::PRODUCER_FENCE, ColdCapacity::EXACT, false, tail,
                   tail == TailDelivery::DX11_LATE) == 0;
  };
  const bool short_tail = confirmed_tail(TailDelivery::SHORT);
  const bool dx11_late_tail = confirmed_tail(TailDelivery::DX11_LATE);
  const bool software_late_tail = confirmed_tail(TailDelivery::SOFTWARE_LATE);
  const bool software_missing_tail = confirmed_tail(TailDelivery::SOFTWARE_MISSING);
  const bool software_pacing_switch = confirmed_tail(TailDelivery::SOFTWARE_PACING_SWITCH);
  const bool missing_tail = confirmed_tail(TailDelivery::MISSING);
  const bool nonblocking_tail = confirmed_tail(TailDelivery::NONBLOCKING);
  const bool active_switch_with_tail = confirmed_tail(TailDelivery::ACTIVE_SWITCH);
  const bool cold_capacity = RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIGURED_GROUP, false,
                                    PendingInterpolation::PRODUCER_FENCE, ColdCapacity::DEVICE_LIMIT) == 0
      && RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIGURED_GROUP, false,
                                    PendingInterpolation::PRODUCER_FENCE, ColdCapacity::FORMAT_LIMIT) == 0
      && RunCase(true, PresentStatus::NORMAL, OldCallbacks::CONFIGURED_GROUP, false,
                 PendingInterpolation::PRODUCER_FENCE, ColdCapacity::READBACK_LIMIT) == 0;
  const int legacy_with_timer = RunPacedReceptionCase(2, 3);
  const int legacy_without_timer = RunPacedReceptionCase(2, 3, false);
  const int legacy_pair = legacy_with_timer | legacy_without_timer;
  const int paced_3x = RunPacedReceptionCase(3, 2);
  const int paced_4x = RunPacedReceptionCase(4, 3);
  const int snapshot_saturation_6x = RunPacedReceptionCase(6, 3);
  const int software_backpressure_6x = RunPacedReceptionCase(6, 3, true, SoftwarePressure::PRODUCER);
  const int software_display_fence = RunPacedReceptionCase(4, 10, true, SoftwarePressure::DISPLAY_FENCE);
  const int snapshot_deadline = RunSnapshotDeadlineCase();
  const int early_guides = RunEarlyGuideOwnershipCase();
  const bool dx11_copy_order = RunDx11CopyOrderCase(CopyOrderPreference::OFF) == 0
      && RunDx11CopyOrderCase(CopyOrderPreference::UNCLAIMED) == 0
      && RunDx11CopyOrderCase(CopyOrderPreference::ON) == 0;
  const bool managed_dx11 = RunManagedDx11ColdCase(sdk::PacingMode::INTEL_SDK)
      && RunManagedDx11ColdCase(sdk::PacingMode::NEXUS_SOFTWARE);
  std::printf("%s managed DX11 cold refusal, Bridge ingress and already accepted B retry evidence=WARP+MOCK\n",
              managed_dx11 ? "PASS" : "FAIL");
  if (dx11_copy_order) {
    std::puts("PASS DX11 XeFG copy ordering Off, unclaimed, and On evidence=WARP+MOCK");
  }
  if (native_factory == 0) {
    std::puts("PASS SDK direct single physical chain across host handoff evidence=WARP+MOCK");
    std::puts("PASS SDK direct frontend resize retains one writer and separates B-only from 3I+B receipts evidence=WARP+MOCK");
    std::puts("PASS SDK direct same-description resize replaces buffers and submits each B and I once evidence=WARP+MOCK");
    std::puts("PASS SDK direct busy resize begin preserves the pending DO_NOT_WAIT source evidence=WARP+MOCK");
    std::puts("PASS SDK direct SDR to HDR10 and repeated PQ preserve the SDK writer through same-description resize evidence=WARP+MOCK");
  }
  if (native_admission == 0) {
    std::puts("PASS SDK direct production initialization admission and staged fallback evidence=WARP+MOCK");
    std::puts("PASS SDK direct retry tags full-resolution guides and submits 3x and 4x staged groups evidence=WARP+MOCK");
  }
  if (gate_retirement == 0) {
    std::puts("PASS SDK direct gate retirement waits for physical queue fence evidence=WARP");
  }
  if (early_guides == 0) {
    std::puts("PASS staged DX12 early guide ownership evidence=WARP+MOCK");
  }
  if (snapshot_deadline == 0) {
    std::puts("PASS staged DX12 snapshot deadline evidence=WARP+MOCK");
  }
  const bool unresolved_status = (missing_base == 0 && zero_base == 0 && missing_pair == 0 && zero_pair == 0);
  if (unresolved_status) {
    std::puts("PASS staged DX12 unresolved status evidence=WARP+MOCK");
  }
  if (physical_backpressure == 0) {
    std::puts("PASS staged DX12 physical backpressure evidence=WARP+MOCK");
  }
  if (legacy_pair == 0) {
    std::puts("PASS legacy XeFG 2x confirmed pair preserves copied outputs and clears stale pacing evidence=WARP+MOCK");
    std::puts("PASS legacy XeFG 2x managed physical I/B attribution with timer on and off evidence=WARP+MOCK");
  }
  if (confirmation_capacity == 0) {
    std::puts("PASS staged DX12 confirmation capacity evidence=WARP+MOCK");
  }
  if (paced_3x == 0 && paced_4x == 0) {
    std::puts("PASS staged DX12 3x and 4x paced reception evidence=WARP+MOCK");
  }
  if (hot_multiplier == 0) {
    std::puts("PASS staged DX12 2x through 6x hot multiplier evidence=WARP+MOCK");
    std::puts("PASS legacy XeFG 2x retains one physical writer across hot selection evidence=WARP+MOCK");
  }
  if (in_place_multiplier == 0) {
    std::puts("PASS staged DX12 in-place 4x to 3x and back evidence=WARP+MOCK");
  }
  if (shared_cold_capacity == 0) {
    std::puts("PASS staged DX12 unpaced shared capacity 3x to 4x and back evidence=WARP+MOCK");
  }
  if (legacy_profile_first == 0) {
    std::puts("PASS cold legacy 2x uses one SDK interpolation and hot switches on one shared runtime and chain evidence=WARP+MOCK");
  }
  if (base_acknowledgement == 0) {
    std::puts("PASS staged DX12 per-base physical acknowledgement evidence=WARP+MOCK");
  }
  if (snapshot_saturation_6x == 0) {
    std::puts("PASS staged DX12 6x snapshot FIFO saturation evidence=WARP+MOCK");
  }
  return (gate_retirement == 0 && native_admission == 0 && native_factory == 0
          && capacity == 0 && pending_interpolation == 0 && physical_backpressure == 0
          && unresolved_status && confirmation_capacity == 0 && snapshot_saturation == 0 && staged_retry == 0
          && managed_dx11_retry == 0 && legacy_pair == 0
          && snapshot_saturation_6x == 0 && software_backpressure_6x == 0 && software_display_fence == 0 && hot_multiplier == 0
          && base_acknowledgement == 0 && paced_3x == 0 && paced_4x == 0
          && in_place_multiplier == 0 && shared_cold_capacity == 0 && hot_profile_return == 0 && legacy_profile_first == 0
          && snapshot_deadline == 0
          && early_guides == 0 && dx11_copy_order && managed_dx11 && cold_capacity
          && short_tail && dx11_late_tail && software_late_tail && software_missing_tail && software_pacing_switch && missing_tail && nonblocking_tail && active_switch_with_tail ? 0 : 1);
}
}  // namespace standalone_xefg_handoff_cases
