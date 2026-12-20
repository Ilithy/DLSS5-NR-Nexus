/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <detours.h>
#include <xell/xell_d3d12.h>
#include <xess_fg/xefg_swapchain_d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "../temporal_depth_policy.hpp"
#include "../temporal_fg_api.hpp"
#include "../temporal_xefg_pacing_api.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif
#include "reflex_motion.hpp"
#include "standalone_xefg_camera.hpp"
#include "standalone_xefg_compatibility.hpp"
#include "standalone_xefg_direct.hpp"
#include "standalone_xefg_guides.hpp"
#include "standalone_xefg_dynamic.hpp"
#include "standalone_xefg_output.hpp"
#include "standalone_xefg_output_factory.hpp"
#include "xefg_tensor_adapter.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {
namespace camera = standalone_xefg_camera;
using Microsoft::WRL::ComPtr;

// Admission runs before loading (null modules), then again with the exact loaded
// images, before any vendor API. The coordinator excludes these images from its
// external SDK observers, or refuses admission if their ownership cannot be separated.
using AdmitModules = bool (*)(const wchar_t*, const wchar_t*, HMODULE, HMODULE, void*) noexcept;
using ReleaseModules = void (*)(HMODULE, HMODULE, void*) noexcept;

struct RuntimePaths {
  std::filesystem::path frame_generation;
  std::filesystem::path low_latency;
  AdmitModules admit = nullptr;
  ReleaseModules release = nullptr;
  void* context = nullptr;
  void (*report_failure)(const char* stage, int32_t status, HMODULE fg, HMODULE ll) noexcept = nullptr;
  std::filesystem::path tensor_fatbin;
};

struct Runtime {
  HMODULE frame_generation = nullptr;
  HMODULE low_latency = nullptr;
  ReleaseModules release = nullptr;
  void* owner_context = nullptr;
  xefg_swapchain_version_t fg_version{};
  xell_version_t ll_version{};
  compatibility::State image_state = compatibility::State::STOCK;
  uint32_t compatibility_capacity = 0;  // Requested image profile. image_state records admission.
  bool direct_attached = false;
  std::filesystem::path tensor_fatbin;
#define NR_XEFG_FUNCTION(name) decltype(&name) name = nullptr
  NR_XEFG_FUNCTION(xefgSwapChainD3D12CreateContext);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12GetProperties);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12InitFromSwapChainDesc);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12GetSwapChainPtr);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12GetInitializationParameters);
  NR_XEFG_FUNCTION(xefgSwapChainD3D12TagFrameResource);
  NR_XEFG_FUNCTION(xefgSwapChainTagFrameConstants);
  NR_XEFG_FUNCTION(xefgSwapChainGetVersion);
  NR_XEFG_FUNCTION(xefgSwapChainGetProperties);
  NR_XEFG_FUNCTION(xefgSwapChainGetLastPresentStatus);
  NR_XEFG_FUNCTION(xefgSwapChainSetLatencyReduction);
  NR_XEFG_FUNCTION(xefgSwapChainSetPresentId);
  NR_XEFG_FUNCTION(xefgSwapChainSetEnabled);
  NR_XEFG_FUNCTION(xefgSwapChainSetNumInterpolatedFrames);
  NR_XEFG_FUNCTION(xefgSwapChainSetUiCompositionState);
  NR_XEFG_FUNCTION(xefgSwapChainSetLoggingCallback);
  NR_XEFG_FUNCTION(xefgSwapChainDestroy);
  NR_XEFG_FUNCTION(xellD3D12CreateContext);
  NR_XEFG_FUNCTION(xellGetVersion);
  NR_XEFG_FUNCTION(xellGetSleepMode);
  NR_XEFG_FUNCTION(xellSetSleepMode);
  NR_XEFG_FUNCTION(xellSleep);
  NR_XEFG_FUNCTION(xellAddMarkerData);
  NR_XEFG_FUNCTION(xellDestroyContext);
#if defined(NR_NEXUS_DEV_CONTROL)
  NR_XEFG_FUNCTION(xellSetLoggingCallback);
#endif
#undef NR_XEFG_FUNCTION

  Runtime() = default;
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;
  bool SupportsStagedMultiframe(uint32_t count) const noexcept {
    return image_state == compatibility::State::ENABLED && count > 1 && count <= compatibility_capacity;
  }

  ~Runtime() {
    if (direct_attached && !sdk_direct::Detach(frame_generation)) {
      compatibility::image_unrestored.store(true, std::memory_order_release);
      HMODULE retained = nullptr;
      GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                         reinterpret_cast<LPCWSTR>(&sdk_direct::Detach), &retained);
      return;
    }
    activation_.Retire();
    if (compatibility::HasUnrestoredImage()) return;
    if (release != nullptr) release(frame_generation, low_latency, owner_context);
    if (frame_generation != nullptr) FreeLibrary(frame_generation);
    if (low_latency != nullptr) FreeLibrary(low_latency);
  }

  static std::shared_ptr<Runtime> Load(const RuntimePaths& paths, uint32_t compatibility_capacity = 0) {
    const auto fail = [&](const char* stage, int32_t status = 0, HMODULE fg = nullptr,
                          HMODULE ll = nullptr) -> std::shared_ptr<Runtime> {
      if (paths.report_failure != nullptr) paths.report_failure(stage, status, fg, ll);
      return {};
    };
    if (compatibility::HasUnrestoredImage()) return fail("unrestored-image");
    if (!paths.frame_generation.is_absolute() || !paths.low_latency.is_absolute()) return fail("relative-path");
    const auto fg_path = paths.frame_generation.lexically_normal().make_preferred();
    const auto ll_path = paths.low_latency.lexically_normal().make_preferred();
    if (paths.admit != nullptr
        && !paths.admit(fg_path.c_str(), ll_path.c_str(), nullptr, nullptr, paths.context)) return fail("path-reservation");
    auto runtime = std::make_shared<Runtime>();
    runtime->compatibility_capacity = compatibility_capacity;
    // The host reservation excludes Nexus's external SDK scanner. A module
    // at either reserved path can still have foreign users. A module with
    // the same basename in another directory is a different loaded image.
    const bool reserved = compatibility_capacity != 0 && paths.admit != nullptr;
    const bool fg_preloaded = reserved && GetModuleHandleW(fg_path.c_str()) != nullptr;
    const bool ll_preloaded = reserved && GetModuleHandleW(ll_path.c_str()) != nullptr;
    runtime->release = paths.release;
    runtime->owner_context = paths.context;
    runtime->low_latency = LoadLibraryExW(ll_path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (runtime->low_latency == nullptr) return fail("load-xell", HRESULT_FROM_WIN32(GetLastError()));
    runtime->frame_generation = LoadLibraryExW(fg_path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (runtime->frame_generation == nullptr) {
      return fail("load-xefg", HRESULT_FROM_WIN32(GetLastError()), nullptr, runtime->low_latency);
    }
    if (paths.admit != nullptr
        && !paths.admit(fg_path.c_str(), ll_path.c_str(),
                       runtime->frame_generation, runtime->low_latency, paths.context)) {
      return fail("loaded-image-ownership", 0, runtime->frame_generation, runtime->low_latency);
    }
    const auto resolve_export = [](HMODULE image, const char* name) -> FARPROC {
      // Resolve the admitted image's own export. A process-level loader hook
      // can substitute an external provider's entry even for this exact handle.
      struct Lookup {
        std::string_view name;
        PVOID address = nullptr;
      } lookup{name};
      if (!DetourEnumerateExports(image, &lookup, +[](PVOID context, ULONG, LPCSTR exported, PVOID address) -> BOOL {
            auto& found = *static_cast<Lookup*>(context);
            if (exported == nullptr || found.name != exported) return TRUE;
            found.address = address;
            return FALSE;
          }) || lookup.address == nullptr) return nullptr;

      MEMORY_BASIC_INFORMATION page{};
      if (VirtualQuery(lookup.address, &page, sizeof(page)) == 0 || page.AllocationBase != image
          || page.State != MEM_COMMIT || page.Type != MEM_IMAGE || (page.Protect & PAGE_GUARD) != 0) return nullptr;
      // A forwarder is an RVA in the export directory, including its first byte.
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
      const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const std::byte*>(image) + dos->e_lfanew);
      const auto& exports = pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
      const auto offset = reinterpret_cast<uintptr_t>(lookup.address) - reinterpret_cast<uintptr_t>(image);
      if (offset >= exports.VirtualAddress && offset - exports.VirtualAddress < exports.Size) return nullptr;
      const auto protection = page.Protect & 0xff;
      if (protection != PAGE_EXECUTE && protection != PAGE_EXECUTE_READ
          && protection != PAGE_EXECUTE_READWRITE && protection != PAGE_EXECUTE_WRITECOPY) return nullptr;
      return reinterpret_cast<FARPROC>(lookup.address);
    };
#define NR_XEFG_BIND(name, module) \
    runtime->name = reinterpret_cast<decltype(runtime->name)>(resolve_export(runtime->module, #name)); \
    if (runtime->name == nullptr) return fail(#name, 0, runtime->frame_generation, runtime->low_latency)
    NR_XEFG_BIND(xefgSwapChainD3D12CreateContext, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12GetProperties, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12InitFromSwapChainDesc, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12GetSwapChainPtr, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12GetInitializationParameters, frame_generation);
    NR_XEFG_BIND(xefgSwapChainD3D12TagFrameResource, frame_generation);
    NR_XEFG_BIND(xefgSwapChainTagFrameConstants, frame_generation);
    NR_XEFG_BIND(xefgSwapChainGetVersion, frame_generation);
    NR_XEFG_BIND(xefgSwapChainGetProperties, frame_generation);
    NR_XEFG_BIND(xefgSwapChainGetLastPresentStatus, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetLatencyReduction, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetPresentId, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetEnabled, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetNumInterpolatedFrames, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetUiCompositionState, frame_generation);
    NR_XEFG_BIND(xefgSwapChainSetLoggingCallback, frame_generation);
    NR_XEFG_BIND(xefgSwapChainDestroy, frame_generation);
    NR_XEFG_BIND(xellD3D12CreateContext, low_latency);
    NR_XEFG_BIND(xellGetVersion, low_latency);
    NR_XEFG_BIND(xellGetSleepMode, low_latency);
    NR_XEFG_BIND(xellSetSleepMode, low_latency);
    NR_XEFG_BIND(xellSleep, low_latency);
    NR_XEFG_BIND(xellAddMarkerData, low_latency);
    NR_XEFG_BIND(xellDestroyContext, low_latency);
#undef NR_XEFG_BIND
#if defined(NR_NEXUS_DEV_CONTROL)
    runtime->xellSetLoggingCallback = reinterpret_cast<decltype(runtime->xellSetLoggingCallback)>(
        resolve_export(runtime->low_latency, "xellSetLoggingCallback"));
#endif
    if (reserved) {
      if (fg_preloaded || ll_preloaded) {
        if (paths.report_failure != nullptr) {
          paths.report_failure("selected-image-preloaded", (fg_preloaded ? 1 : 0) | (ll_preloaded ? 2 : 0),
                               runtime->frame_generation, runtime->low_latency);
        }
        runtime->image_state = compatibility::State::PRELOADED;
      } else if (GetModuleHandleW(fg_path.c_str()) != runtime->frame_generation
                 || GetModuleHandleW(ll_path.c_str()) != runtime->low_latency) {
        runtime->image_state = compatibility::State::PRELOADED;
      } else {
        runtime->image_state = runtime->activation_.Install(runtime->frame_generation, runtime->low_latency, fg_path,
                                                           ll_path, compatibility_capacity);
        if (runtime->image_state == compatibility::State::UNRESTORED) {
          return fail("compatibility-image-unrestored", 0, runtime->frame_generation, runtime->low_latency);
        }
      }
    }
    const auto fg_version_result = runtime->xefgSwapChainGetVersion(&runtime->fg_version);
    if (fg_version_result < 0) return fail("xefg-version", fg_version_result, runtime->frame_generation, runtime->low_latency);
    const auto ll_version_result = runtime->xellGetVersion(&runtime->ll_version);
    if (ll_version_result != XELL_RESULT_SUCCESS) return fail("xell-version", ll_version_result, runtime->frame_generation, runtime->low_latency);
    if (!paths.tensor_fatbin.empty() && runtime->image_state != compatibility::State::IMAGE_MISMATCH) {
      // The SDK's interface queries and compute pipelines are version-specific.
      // Stock 2x need not have passed the multiframe identity check.
      try {
        if (runtime->image_state == compatibility::State::ENABLED
            || compatibility::MatchesImage(runtime->frame_generation, fg_path, compatibility::XEFG_IMAGE)) {
          runtime->tensor_fatbin = paths.tensor_fatbin;
        }
      } catch (...) {
        // Unavailable identity leaves the original D3D12 context intact.
      }
    }
    return runtime;
  }

 private:
  compatibility::Activation activation_;
};

struct Settings {
  uint32_t interpolations = 1;
  uint32_t xell_minimum_interval_us = 0;
  PacingMode pacing_mode = PacingMode::DRIVER_PREFERRED;
  uint32_t output_fps = 0;
  dynamic_fg::Options dynamic;
};

enum class SettingState : uint8_t {
  NOT_APPLIED,
  APPLIED,
  WAITING,
  UNSUPPORTED,
  SDK_REJECTED,
  RECREATE_REQUIRED,
};

struct SettingsStatus {
  Settings requested;
  uint32_t device_max_interpolations = 0;  // Effective device limit for this format.
  uint32_t initialized_max_interpolations = 0;  // Usable limit of the initialized context.
  uint32_t applied_interpolations = 0;  // Last accepted SDK selection.
  SettingState interpolation_state = SettingState::NOT_APPLIED;
  xefg_swapchain_result_t interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
  bool interpolation_requires_recreate = false;
  uint32_t managed_receiver_interpolations = 0;  // Snapshot group capacity minus B; zero for borrowed slots.
  bool last_sdk_count_valid = false;
  uint32_t last_sdk_interpolations = 0;  // Frames sent to DXGI, not display events.
  uint32_t last_sdk_present_id = 0;
  bool xell_mode_valid = false;
  bool xell_low_latency_configured = false;
  uint32_t xell_minimum_interval_us = 0;
  uint64_t xell_pre_input_sleeps = 0;
  bool xell_limiter_available = false;
  SettingState xell_state = SettingState::NOT_APPLIED;
  xell_result_t xell_result = XELL_RESULT_ERROR_UNINITIALIZED;
  bool pacing_unavailable = false;
  PacingAttempt pacing_attempt = PacingAttempt::NOT_ATTEMPTED;

  bool CanUseManagedReceiver() const noexcept {
    return applied_interpolations != 0 && applied_interpolations <= initialized_max_interpolations
           && (managed_receiver_interpolations == 0
               || (applied_interpolations > 1 && applied_interpolations <= managed_receiver_interpolations))
           && (interpolation_state == SettingState::APPLIED
               || (interpolation_state == SettingState::UNSUPPORTED && applied_interpolations == 1));
  }
};

// On success all participating queues must remain idle through ApplySettings.
// Called under the window lock; the callback must not reenter the owner.
using QuiesceXeLLGpu = bool (*)(void*) noexcept;
using DeviceIdentity = const void* (*)(IUnknown*) noexcept;

inline const void* CanonicalDeviceIdentity(IUnknown* device, DeviceIdentity identify = nullptr) noexcept {
  if (device == nullptr) return nullptr;
  if (identify != nullptr) return identify(device);
  ComPtr<IUnknown> identity;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&identity)))) return nullptr;
  // The caller keeps the owning device alive while comparing the identity.
  return identity.Get();
}

inline bool IndependentQueues(ID3D12CommandQueue* first, ID3D12CommandQueue* second,
                              DeviceIdentity identify) noexcept {
  const auto* first_identity = CanonicalDeviceIdentity(first, identify);
  const auto* second_identity = CanonicalDeviceIdentity(second, identify);
  return first_identity != nullptr && second_identity != nullptr && first_identity != second_identity;
}

// The observer may record readback on this private list. It must not modify
// application camera resources.
using ObserveBase = void (*)(ID3D12GraphicsCommandList*, ID3D12Resource*, D3D12_RESOURCE_STATES,
                             uint64_t, uint64_t, uint64_t, void*) noexcept;
struct CreateInfo {
  std::shared_ptr<Runtime> runtime;
  ID3D12CommandQueue* queue = nullptr;
  IDXGIFactory2* factory = nullptr;
  HWND window = nullptr;
  DXGI_SWAP_CHAIN_DESC1 description{};
  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen = nullptr;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint32_t maximum_interpolations = 1;
  bool inverted_depth = false;
  bool motion_in_ndc = false;
  bool motion_contains_jitter = false;
  bool premultiplied_ui = true;
  xefg_swapchain_ui_mode_t ui_mode = XEFG_SWAPCHAIN_UI_MODE_NONE;
  xefg_swapchain_app_log_callback_t logger = nullptr;
  void* logger_context = nullptr;
  ObserveBase observe_base = nullptr;
  void* observer_context = nullptr;
  Settings settings;
  QuiesceXeLLGpu quiesce_xell_gpu = nullptr;
  void* xell_context = nullptr;
  DeviceIdentity device_identity = nullptr;
  std::span<const std::byte> device_depth_shader;
  standalone_xefg_output::CreatePhysical create_paced_output = nullptr;
  IDXGIOutput* restrict_output = nullptr;
  bool high_priority_display_queue = false;
  bool pace_output = true;
  std::shared_ptr<standalone_xefg_output::PhysicalOutput> retained_output;
  bool managed_handoff = false;
  ID3D12CommandQueue* application_queue = nullptr;
  standalone_xefg_output::BridgeCopyOrder* bridge_copy_order = nullptr;
  bool sdk_native = false;
  bool managed_dx11_bridge = false;
  standalone_xefg_output::ExternalReceiver external_receiver = nullptr;
  bool tensor_acceleration = false;
  tensor::NativeInterface native_interface = nullptr;
  std::shared_ptr<streamline::Session> streamline_session;
};

struct InitializationCapacity {
  uint32_t requested_interpolations = 0;
  bool sdk_direct = false;
  bool sdk_queue_relay = false;
  bool foreign_physical_receiver = false;
  compatibility::State image_state = compatibility::State::STOCK;
  std::optional<uint32_t> device_max;
  std::optional<xefg_swapchain_result_t> format_query_result;
  std::optional<uint32_t> format_max;
  std::optional<uint32_t> submitted_max;
  std::optional<xefg_swapchain_result_t> swap_chain_result;
  std::optional<xefg_swapchain_result_t> readback_result;
  std::optional<uint32_t> initialized_max;
  std::optional<uint32_t> post_init_device_max;
  std::optional<uint32_t> applied_interpolations;
  standalone_xefg_output::RetainedFactoryResult retained_factory;
};

struct Resource {
  ID3D12Resource* texture = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  xefg_swapchain_2d_t offset{};
  xefg_swapchain_2d_t extent{};
  ID3D12Fence* producer_fence = nullptr;
  uint64_t producer_value = 0;
};

inline xefg_swapchain_2d_t Extent(const Resource& resource) {
  if (resource.texture == nullptr) return {};
  const auto desc = resource.texture->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
      || desc.SampleDesc.Count != 1 || desc.Width > UINT32_MAX
      || resource.offset.x >= desc.Width || resource.offset.y >= desc.Height) return {};
  const xefg_swapchain_2d_t available{static_cast<uint32_t>(desc.Width) - resource.offset.x,
                                    desc.Height - resource.offset.y};
  if (resource.extent.x == 0 && resource.extent.y == 0) return available;
  if (resource.extent.x == 0 || resource.extent.y == 0
      || resource.extent.x > available.x || resource.extent.y > available.y) return {};
  return resource.extent;
}

enum class CameraDomain : uint8_t { SCENE, SR_APPROXIMATION, ESTIMATED_GUIDES };

struct Frame {
  Resource base;
  Resource motion;
  Resource depth;
  Resource hudless;
  Resource ui;
  ID3D12Fence* producer_fence = nullptr;
  uint64_t producer_value = 0;
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0;
  ApplicationFrameIdentityDxgi application;
  uint32_t present_id = 0;
  xefg_swapchain_frame_constant_data_t constants{};
  // The source owner supplies matrices for this frame's device depth domain,
  // including the virtual camera paired with standalone estimated depth.
  bool camera_valid = false;
  CameraDomain camera_domain = CameraDomain::SCENE;
  bool enabled = true;
  camera::DeviceDepthMap device_depth;
  bool nr_edited = false;
  bool do_not_wait = false;
  ID3D12Fence* guides_fence = nullptr;
  uint64_t guides_value = 0;
  std::optional<DepthPolicy> shared_depth_policy;
  std::optional<float> relative_depth_device_scale;
  std::shared_ptr<const EarlyGuides> early_guides;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t estimate_reference_sequence = 0;
#endif
};

struct Receipt {
  uint32_t present_id = 0;
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0;
  ApplicationFrameIdentityDxgi application;
  ID3D12Fence* first_read_fence = nullptr;  // Borrowed from this live Window.
  uint64_t first_read_value = 0;
  bool color_read_submitted = false;
  bool resources_tagged = false;
  bool depth_pair_available = true;
  bool interpolation_enabled = false;
  bool present_status_valid = false;
  xefg_swapchain_present_status_t sdk_present{};  // SDK submissions, not physical display.
  xefg_swapchain_result_t sdk_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  HRESULT present_result = E_PENDING;
  HRESULT prepare_result = S_OK;
  HRESULT completion_result = S_OK;
  std::optional<xefg_swapchain_result_t> enable_result;
  std::optional<xefg_swapchain_result_t> disable_result;
  std::array<std::optional<xefg_swapchain_result_t>, XEFG_SWAPCHAIN_RES_COUNT> tag_results;
  std::optional<xefg_swapchain_result_t> constants_result;
  std::optional<xefg_swapchain_result_t> ui_state_result;
  std::optional<xefg_swapchain_result_t> present_id_result;
  std::optional<xefg_swapchain_result_t> present_status_result;
  std::optional<xell_result_t> present_start_marker;
  std::optional<xell_result_t> present_end_marker;
  bool reset_history = false;
  bool base_already_queued = false;
  bool recoverable_output_failure = false;
  std::shared_ptr<PhysicalGroup> physical;
  uint32_t planned_outputs = 1;
  bool seeded_history = false;

  xefg_swapchain_result_t Record(xefg_swapchain_result_t result) {
    if ((sdk_result >= 0 && result < 0) || sdk_result == XEFG_SWAPCHAIN_RESULT_SUCCESS) {
      sdk_result = result;
    }
    return result;
  }

  bool GeneratedOutputWasQueued() const {
    return present_result == S_OK && !reset_history && interpolation_enabled && resources_tagged
        && PresentIdBound() && present_status_valid && sdk_present.isFrameGenEnabled != 0
        && sdk_present.frameGenResult == XEFG_SWAPCHAIN_RESULT_SUCCESS && sdk_present.framesPresented > 1;
  }

  bool PresentIdBound() const {
    return present_id_result.has_value() && *present_id_result >= 0
        && *present_id_result != XEFG_SWAPCHAIN_RESULT_WARNING_FRAMES_ID_MISMATCH
        && *present_id_result != XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES;
  }
};

class RelayOutputProgress {
 public:
  void Observe(const Receipt& receipt, uint32_t interpolations) noexcept {
    if (receipt.present_result == DXGI_ERROR_WAS_STILL_DRAWING) return;
    const auto outputs = receipt.sdk_present.framesPresented;
    const auto full_group = interpolations + 1;
    if (receipt.present_result == S_OK && receipt.present_status_valid && outputs > 0 && outputs <= full_group) {
      if (first_interpolation_ == 0 && outputs == full_group && receipt.GeneratedOutputWasQueued()) {
        // Every earlier group fits below this ordinal, including any group
        // whose status was missing. The locked runtime submits I…B in order.
        first_interpolation_ = maximum_outputs_ + 1;
      }
      minimum_outputs_ += outputs;
      maximum_outputs_ += outputs;
      return;
    }
    ObserveUnconfirmed(receipt.present_result == S_OK,
                       receipt.present_status_valid ? std::max(full_group, outputs) : full_group);
  }

  void ObserveUnconfirmed(bool base_accepted, uint32_t full_group) noexcept {
    if (base_accepted) ++minimum_outputs_;
    maximum_outputs_ += full_group;
    ResetOwner();
  }

  bool HasPendingOutput(uint64_t submitted) const noexcept { return submitted < minimum_outputs_; }
  bool MatchesCompleteOutput(uint64_t submitted) const noexcept { return submitted == maximum_outputs_; }
  void ResetOwner() noexcept { first_interpolation_ = 0; }

  PacingOwner ReadOwner(uint64_t submitted) const noexcept {
    return (first_interpolation_ != 0 && submitted >= first_interpolation_ && submitted <= maximum_outputs_
            ? PacingOwner::INTEL_SDK : PacingOwner::UNCONFIRMED);
  }

 private:
  uint64_t minimum_outputs_ = 0;
  uint64_t maximum_outputs_ = 0;
  uint64_t first_interpolation_ = 0;
};

class SettingsControl {
 public:
  SettingsStatus status;

  void SetBounds(uint32_t device_format_max, uint32_t readback_max, uint32_t post_init_max,
                 std::optional<uint32_t> native_submitted_max = std::nullopt) {
    status.device_max_interpolations = device_format_max;
    // The native SDK setter is bounded by the max passed to this Init call.
    // The locked compatibility profile can read back a larger shared max.
    status.initialized_max_interpolations = std::min({device_format_max, readback_max, post_init_max,
                                                     native_submitted_max.value_or(readback_max)});
    // Preserve the initialization readback so a smaller first selection
    // still goes through the SDK setter.
    status.applied_interpolations = readback_max;
  }

  void ApplyInterpolation(const Runtime& runtime, xefg_swapchain_handle_t context, uint32_t count,
                          bool between_frames) {
    const bool same_request = status.requested.interpolations == count;
    status.requested.interpolations = count;
    if (status.interpolation_requires_recreate) return;
    if (count == 0 || count > status.device_max_interpolations
        || (status.managed_receiver_interpolations != 0
            && (count <= 1 || count > status.managed_receiver_interpolations))) {
      status.interpolation_state = SettingState::UNSUPPORTED;
      status.interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    } else if (count > status.initialized_max_interpolations) {
      status.interpolation_state = SettingState::RECREATE_REQUIRED;
      status.interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    } else if (count == status.applied_interpolations) {
      status.interpolation_state = SettingState::APPLIED;
      status.interpolation_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
    } else if (!same_request || status.interpolation_state != SettingState::SDK_REJECTED) {
      if (!between_frames) {
        status.interpolation_state = SettingState::WAITING;
        status.interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
        return;
      }
      const auto result = runtime.xefgSwapChainSetNumInterpolatedFrames(context, count);
      status.interpolation_result = result;
      if (result >= 0) {
        status.applied_interpolations = count;
        status.interpolation_state = SettingState::APPLIED;
        ClearPresent();
      } else if (result == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT) {
        status.interpolation_state = SettingState::SDK_REJECTED;
      } else {
        // The SDK disables interpolation on non-argument setter errors and
        // requires a new proxy. Do not re-enable that context from Prepare.
        status.interpolation_requires_recreate = true;
        status.interpolation_state = SettingState::RECREATE_REQUIRED;
        ClearPresent();
      }
    }
  }

  void ReadPresent(const Receipt& receipt) {
    ClearPresent();
    if (receipt.present_result != S_OK || !receipt.present_status_valid || receipt.sdk_present.framesPresented == 0) {
      return;
    }
    if (receipt.sdk_present.framesPresented > 1 && !receipt.GeneratedOutputWasQueued()) return;
    status.last_sdk_count_valid = true;
    status.last_sdk_interpolations = receipt.sdk_present.framesPresented - 1;
    status.last_sdk_present_id = receipt.present_id;
  }

  void ClearPresent() {
    status.last_sdk_count_valid = false;
    status.last_sdk_interpolations = 0;
    status.last_sdk_present_id = 0;
  }

  static xell_sleep_params_t XeLLModeRequest(uint32_t minimum_interval_us) {
    // XeFG requires latency reduction. The 1.3.2 header explicitly marks
    // Boost unsupported. Zero interval leaves frame limiting off.
    return {.minimumIntervalUs = minimum_interval_us, .bLowLatencyMode = 1};
  }

  bool SetXeLLMode(const Runtime& runtime, xell_context_handle_t context, uint32_t minimum_interval_us) {
    const auto request = XeLLModeRequest(minimum_interval_us);
    const auto result = runtime.xellSetSleepMode(context, &request);
    return ReadXeLLMode(runtime, context, minimum_interval_us, result);
  }

  bool ReadXeLLMode(const Runtime& runtime, xell_context_handle_t context, uint32_t expected_interval_us,
                    xell_result_t set_result) {
    xell_sleep_params_t actual{};
    const auto read_result = runtime.xellGetSleepMode(context, &actual);
    status.xell_result = (set_result == XELL_RESULT_SUCCESS ? read_result : set_result);
    status.xell_mode_valid = read_result == XELL_RESULT_SUCCESS;
    status.xell_low_latency_configured = status.xell_mode_valid && actual.bLowLatencyMode != 0;
    status.xell_minimum_interval_us = (status.xell_mode_valid ? actual.minimumIntervalUs : 0);
    const bool applied = status.xell_result == XELL_RESULT_SUCCESS && status.xell_low_latency_configured
                         && status.xell_minimum_interval_us == expected_interval_us;
    status.xell_state = (applied ? SettingState::APPLIED : SettingState::SDK_REJECTED);
    return applied;
  }

  void RecordInputSleep(QuiesceXeLLGpu quiesce, xell_result_t result) {
    if (result == XELL_RESULT_SUCCESS) {
      ++status.xell_pre_input_sleeps;
    }
    status.xell_limiter_available = quiesce != nullptr && status.xell_pre_input_sleeps != 0;
  }

  void ApplyXeLL(const Runtime& runtime, xell_context_handle_t context, uint32_t minimum_interval_us,
                 bool between_frames, QuiesceXeLLGpu quiesce, void* quiesce_context) {
    const bool same_request = status.requested.xell_minimum_interval_us == minimum_interval_us;
    status.requested.xell_minimum_interval_us = minimum_interval_us;
    if (same_request && (status.xell_state == SettingState::SDK_REJECTED || status.xell_state == SettingState::RECREATE_REQUIRED)) return;
    if (status.xell_mode_valid && status.xell_low_latency_configured
        && minimum_interval_us == status.xell_minimum_interval_us) {
      status.xell_state = SettingState::APPLIED;
      status.xell_result = XELL_RESULT_SUCCESS;
    } else if (quiesce == nullptr) {
      status.xell_state = SettingState::UNSUPPORTED;
    } else if (!between_frames || !status.xell_limiter_available) {
      status.xell_state = SettingState::WAITING;
    } else if (!quiesce(quiesce_context)) {
      // Avoid either setting the mode with work in flight or attempting a
      // GPU drain repeatedly from the render loop for the same selection.
      status.xell_state = SettingState::RECREATE_REQUIRED;
    } else {
      SetXeLLMode(runtime, context, minimum_interval_us);
    }
  }

  bool InterpolationUsable() const {
    // The current proxy can still carry B while the requested capacity needs
    // a new FG context. Keep new sources out of its interpolation history.
    return status.interpolation_state != SettingState::RECREATE_REQUIRED && status.xell_low_latency_configured;
  }
};

// A producer can fill new slots before the writer displays an earlier B.
// Keep each sample with its producer slot. Only use accepted game sources
// after their copy fence, independent of the writer's display receipts.
class GuideInputMotion {
 public:
  // The estimator's motion vectors may trail the submitted B by multiple
  // sources. Keep a small reference on the presenting queue until resolved.
  // Return true when the submitted list also needs a lease on B.
  bool RecordDirect(streamline::Host& host, ID3D12Device* device, ID3D12GraphicsCommandList* commands,
                    const Frame& frame, xefg_swapchain_2d_t extent) noexcept {
    const auto request = host.InputMotionRequest(frame.source_epoch, frame.source_sequence);
    if (!request.tracking) return false;
    const auto& base = frame.base;
    const auto& motion = frame.motion;
    const streamline::Texture guide{motion.texture, motion.state, motion.offset, extent};
    if (sample_.Record(device, commands, {base.texture, base.state, base.offset, Extent(base)},
                       InputMotion::Metric::COLOR, request.pair ? &guide : nullptr)) {
      Remember(frame, request.pair, InputMotion::Metric::COLOR);
      return true;
    }
    if (request.pair && sample_.Record(device, commands, guide)) {
      Remember(frame, request.pair, InputMotion::Metric::UV);
    }
    return false;
  }

  bool RecordColor(streamline::Host& host, ID3D12Device* device, ID3D12GraphicsCommandList* commands,
                   const Frame& frame, ID3D12Resource* previous) noexcept {
    const auto requested = host.InputMotionRequest(frame.source_epoch, frame.source_sequence).pair;
    if (!requested || !sample_.RecordColor(device, commands, previous, frame.base.texture)) return false;
    Remember(frame, requested, InputMotion::Metric::COLOR);
    return true;
  }

  void Accept() noexcept { accepted_ = true; }
  bool Accepted() const noexcept { return accepted_; }

  void Discard() noexcept {
    pair_ = sequence_ = 0;
    accepted_ = false;
  }

  void Retire(streamline::Host& host, GuideInputMotion* previous = nullptr) noexcept {
    const bool direct_color = previous && metric_ == InputMotion::Metric::COLOR;
    if (accepted_ && pair_ && (!direct_color || (previous->accepted_ && previous->epoch_ == epoch_
                                               && previous->sequence_ + 1 == sequence_))) {
      std::optional<uint16_t> guide;
      if (const auto magnitude = sample_.Read(direct_color ? &previous->sample_ : nullptr, &guide)) {
        host.ObserveInputMotion(epoch_, pair_, sequence_, *magnitude, metric_, guide);
      }
    }
    if (previous) {
      // Rotate retired readbacks, never swap-chain images. No CPU mapping
      // is needed between observations.
      if (direct_color && accepted_ && sequence_) {
        std::swap(*previous, *this);
      } else {
        previous->Discard();
      }
    }
    Discard();
  }

 private:
  void Remember(const Frame& frame, uint64_t pair, InputMotion::Metric metric) noexcept {
    pair_ = pair;
    epoch_ = frame.source_epoch;
    sequence_ = frame.source_sequence;
    metric_ = metric;
  }

  ReflexMotionSample sample_;
  uint64_t pair_ = 0, epoch_ = 0, sequence_ = 0;
  InputMotion::Metric metric_ = InputMotion::Metric::UV;
  bool accepted_ = false;
};

struct GuideSlot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  std::vector<ComPtr<ID3D12Resource>> inputs;
  ComPtr<ID3D12Resource> calibrated_depth;
  camera::D3D12DeviceDepth::Slot depth_descriptors;
  camera::D3D12DeviceDepth::Slot motion_descriptors;
  GuideInputMotion input_motion;
  D3D12_RESOURCE_STATES depth_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  uint64_t fence_value = 0;
};

struct Slot : GuideSlot {
  std::shared_ptr<streamline::Inputs> streamline_inputs;
  ComPtr<ID3D12GraphicsCommandList> base_commands;
  ComPtr<ID3D12CommandAllocator> ingress_allocator;
  ComPtr<ID3D12GraphicsCommandList> ingress_commands;
  std::array<ComPtr<ID3D12Resource>, 5> ingress_images;
  uint64_t ingress_value = 0;
  std::vector<std::pair<ComPtr<ID3D12Fence>, uint64_t>> producer_fences;
  std::shared_ptr<const EarlyGuides> early_guides;
#if defined(NR_NEXUS_DEV_CONTROL)
  xefg_stage_timing::Sample timing;
  xefg_stage_timing::GuideSample guide_sample;
#endif
};

struct FrameHistory {
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  bool nr_edited = false;
  CameraDomain camera_domain = CameraDomain::SCENE;
  std::optional<DepthPolicy> shared_depth_policy;
  std::array<std::array<uint32_t, 4>, 5> regions{};

  bool SameScene(const FrameHistory& previous) const {
    return sequence != 0 && epoch == previous.epoch && sequence == previous.sequence;
  }

  bool Follows(const FrameHistory& previous) const {
    return epoch == previous.epoch && nr_edited == previous.nr_edited && regions == previous.regions
        && camera_domain == previous.camera_domain && shared_depth_policy == previous.shared_depth_policy
        && (sequence == 0 || previous.sequence == 0 || sequence - 1 == previous.sequence);
  }
};

inline void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  if (before == after) return;
  D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
  barrier.Transition = {.pResource = resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                        .StateBefore = before, .StateAfter = after};
  commands->ResourceBarrier(1, &barrier);
}

// Both Intel and DLSS-G consume device-space depth paired with the same
// foreground motion. The caller publishes the new depth state only after
// submitting this slot's list.
inline bool RecordGuideDepth(ID3D12Device* device, camera::D3D12DeviceDepth* processor, GuideSlot* slot,
                             const Frame& frame, bool inverted_depth, D3D12_RESOURCE_STATES* state, Resource* depth) {
  const auto depth_extent = Extent(frame.depth);
  const bool relative_depth = frame.shared_depth_policy.has_value();
  const auto source_depth = frame.depth.texture->GetDesc();
  bool depth_adapted = false;
  if (source_depth.Format == DXGI_FORMAT_R16_FLOAT
      && (!relative_depth || inverted_depth)) {
    const auto allocation = (slot->calibrated_depth != nullptr ? slot->calibrated_depth->GetDesc() : D3D12_RESOURCE_DESC{});
    if (source_depth.Width != allocation.Width || source_depth.Height != allocation.Height) {
      slot->calibrated_depth.Reset();
      *state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      auto desc = source_depth;
      desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, *state,
                                       nullptr, IID_PPV_ARGS(&slot->calibrated_depth));
    }
    if (slot->calibrated_depth != nullptr) {
      slot->inputs.emplace_back(frame.depth.texture);
      auto* const commands = slot->commands.Get();
      Transition(commands, frame.depth.texture, frame.depth.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      Transition(commands, slot->calibrated_depth.Get(), *state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      depth_adapted = processor->RecordDeviceDepth(
          commands, {.resource = frame.depth.texture, .format = source_depth.Format},
          {.x = frame.depth.offset.x, .y = frame.depth.offset.y, .width = depth_extent.x, .height = depth_extent.y},
          frame.device_depth, relative_depth, frame.relative_depth_device_scale,
          slot->calibrated_depth.Get(), &slot->depth_descriptors);
      Transition(commands, frame.depth.texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, frame.depth.state);
      *state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      if (depth_adapted) {
        *state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        Transition(commands, slot->calibrated_depth.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, *state);
        depth->texture = slot->calibrated_depth.Get();
        depth->state = *state;
      }
    }
  }
  return depth_adapted;
}

inline ID3D12Resource* RecordGuideMotion(camera::D3D12DeviceDepth* processor, GuideSlot* slot, const Frame& frame,
                                       const Resource& depth, bool inverted_depth) {
  auto* const commands = slot->commands.Get();
  const auto motion_extent = Extent(frame.motion);
  Transition(commands, frame.motion.texture, frame.motion.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  Transition(commands, depth.texture, depth.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  auto* dilated = frame.motion.offset.x == depth.offset.x
      && frame.motion.offset.y == depth.offset.y ? processor->RecordDilate(commands,
      {.resource = frame.motion.texture, .format = frame.motion.texture->GetDesc().Format},
      {.resource = depth.texture, .format = depth.texture->GetDesc().Format},
      {.x = frame.motion.offset.x, .y = frame.motion.offset.y, .width = motion_extent.x, .height = motion_extent.y},
      &slot->motion_descriptors, inverted_depth) : nullptr;
  Transition(commands, frame.motion.texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, frame.motion.state);
  Transition(commands, depth.texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depth.state);
  return dilated;
}

class ProxyLifetime final : public IUnknown {
 public:
  static inline constexpr auto PRIVATE_DATA = standalone_xefg_output::PROXY_LIFETIME_DATA;

  explicit ProxyLifetime(std::shared_ptr<std::atomic_bool> released) noexcept : released_(std::move(released)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (iid != __uuidof(IUnknown)) return E_NOINTERFACE;
    *output = static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references_;
    if (remaining == 0) {
      released_->store(true, std::memory_order_release);
      delete this;
    }
    return remaining;
  }

 private:
  std::atomic_ulong references_{1};
  std::shared_ptr<std::atomic_bool> released_;
};

class Window {
 public:
  Window() = default;
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  ~Window() { Close(); }

  xefg_swapchain_result_t Initialize(const CreateInfo& info, InitializationCapacity* report = nullptr,
                                     ID3D12CommandQueue* native_application_queue = nullptr) {
    std::unique_lock lock(mutex_);
    InitializationCapacity unused;
    auto& capacity = (report != nullptr ? *report : unused);
    capacity = {.requested_interpolations = info.settings.interpolations, .sdk_direct = info.sdk_native};
    if (runtime_ != nullptr || info.runtime == nullptr || info.queue == nullptr
        || info.factory == nullptr || info.window == nullptr || info.description.BufferCount == 0
        || ResolvePacingAdmission(info.settings.pacing_mode, info.settings.interpolations) == PacingAdmission::UNSUPPORTED
        || (info.retained_output != nullptr && info.retained_output->Chain() == nullptr)) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    }
    retiring_ = false;
    dx11_copy_order_enabled_ = false;
    managed_dx11_bridge_ = info.managed_dx11_bridge;
    capacity.image_state = info.runtime->image_state;
    expected_staged_outputs_ = 0;
    relay_outputs_ = {};
    staged_outputs_indeterminate_ = false;
    output_retiring_ = false;
    max_paced_interpolations_ = 1;
    pending_bases_.clear();
    resizing_ = false;
    generation_available_ = true;
    reset_history_ = true;
    accepted_history_.reset();
    sdk_enabled_.reset();
    sdk_ui_state_.reset();
    submitted_ = 0;
    runtime_ = info.runtime;
    inverted_depth_ = info.inverted_depth;
    motion_jittered_ = info.motion_contains_jitter;
    if (info.streamline_session != nullptr
        && (!info.managed_handoff || info.sdk_native || info.create_paced_output == nullptr
            || info.settings.pacing_mode != PacingMode::STREAMLINE
            || (info.retained_output != nullptr && info.retained_output->Proxy() != info.streamline_session.get()))) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    }
    observe_base_ = info.observe_base;
    observer_context_ = info.observer_context;
    quiesce_xell_gpu_ = info.quiesce_xell_gpu;
    xell_context_ = info.xell_context;
    settings_ = {};
    direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
    queue_ = info.queue;
    if (FAILED(queue_->GetDevice(IID_PPV_ARGS(&device_)))) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    ingress_queue_ = info.application_queue;
    if (ingress_queue_ != nullptr &&
        FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&ingress_fence_)))) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    device_identity_ = info.device_identity;
    queue_device_identity_ = CanonicalDeviceIdentity(device_.Get(), device_identity_);
    if (queue_device_identity_ == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    if (info.managed_dx11_bridge) {
      ComPtr<ID3D12Device> ingress_device;
      if (!info.managed_handoff || !IndependentQueues(queue_.Get(), ingress_queue_.Get(), device_identity_)
          || ingress_queue_->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
          || FAILED(ingress_queue_->GetDevice(IID_PPV_ARGS(&ingress_device)))
          || CanonicalDeviceIdentity(ingress_device.Get(), device_identity_) != queue_device_identity_) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
      }
    }
    if (!info.device_depth_shader.empty()) {
      depth_rebase_available_ = depth_rebase_.Initialize(device_.Get(), info.device_depth_shader);
    }
    if (queue_->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
#if defined(NR_NEXUS_DEV_CONTROL)
    latency_log_registered_ = false;
#endif
    if (runtime_->xellD3D12CreateContext(device_.Get(), &latency_) != XELL_RESULT_SUCCESS) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED;
    }
    const auto sleep_mode = SettingsControl::XeLLModeRequest(0);
    const auto sleep_result = runtime_->xellSetSleepMode(latency_, &sleep_mode);
    if (sleep_result != XELL_RESULT_SUCCESS) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (info.streamline_session != nullptr && info.settings.interpolations > 1 && !runtime_->direct_attached) {
      // Attach the verified observer entirely before the SDK creates its
      // producer. The virtual receiver does not acquire a driver controller.
      runtime_->direct_attached = sdk_direct::Attach(runtime_->frame_generation);
    }
#endif
    if (info.sdk_native) {
      if (!info.managed_handoff || info.bridge_copy_order != nullptr || info.create_paced_output == nullptr
          || !runtime_->SupportsStagedMultiframe(info.settings.interpolations)) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      }
      if (!runtime_->direct_attached) {
        if (!sdk_direct::Attach(runtime_->frame_generation)) return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
        runtime_->direct_attached = true;
      }
    }
    // The driver translates matching compute dispatches only for this
    // SDK context. Neither game command lists nor the XeLL device change.
    bool accelerate = info.tensor_acceleration && !runtime_->tensor_fatbin.empty()
        && tensor_adapter_.Initialize(device_.Get(), queue_.Get(), runtime_->tensor_fatbin, info.native_interface);
    auto result = runtime_->xefgSwapChainD3D12CreateContext(
        accelerate ? tensor_adapter_.Device() : device_.Get(), &context_);
    if (accelerate && result < 0 && context_ == nullptr) {
      tensor_adapter_.Reset();
      accelerate = false;
      result = runtime_->xefgSwapChainD3D12CreateContext(device_.Get(), &context_);
    }
    if (result < 0) return result;
    if (info.logger != nullptr) {
      runtime_->xefgSwapChainSetLoggingCallback(context_, XEFG_SWAPCHAIN_LOGGING_LEVEL_DEBUG,
                                               info.logger, info.logger_context);
    }
    result = runtime_->xefgSwapChainSetLatencyReduction(context_, latency_);
    if (result < 0) return result;
    result = runtime_->xefgSwapChainGetProperties(context_, &properties_);
    if (result < 0) return result;
    const auto device_max_interpolations = properties_.maxSupportedInterpolations;
    capacity.device_max = device_max_interpolations;
    const bool software_pacing = RequestsNexusSoftwarePacing(info.settings.pacing_mode, info.settings.interpolations);
    const bool managed_multiframe = info.managed_handoff
        && (software_pacing || runtime_->SupportsStagedMultiframe(info.settings.interpolations));
    const bool cold_managed_multiframe = managed_multiframe && info.retained_output == nullptr && !info.sdk_native;
    const bool exceeds_device = info.maximum_interpolations > device_max_interpolations;
    if (device_max_interpolations == 0) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    if (exceeds_device && !cold_managed_multiframe) {
      return (managed_multiframe ? XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED : XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT);
    }
    uint32_t flags = 0;
    if (info.inverted_depth) flags |= XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;
    if (info.motion_in_ndc) flags |= XEFG_SWAPCHAIN_INIT_FLAG_USE_NDC_VELOCITY;
    if (info.motion_contains_jitter) flags |= XEFG_SWAPCHAIN_INIT_FLAG_JITTERED_MV;
    if (!info.premultiplied_ui) flags |= XEFG_SWAPCHAIN_INIT_FLAG_UITEXTURE_NOT_PREMUL_ALPHA;
    auto query_interpolations = info.maximum_interpolations;
    if (exceeds_device) {
      // Query the borrowed receiver's viable fallback when the exact mode is already refused.
      query_interpolations = 1;
    } else if (query_interpolations == 0) {
      query_interpolations = device_max_interpolations;
    }
    initialization_ = {.initFlags = flags,
                       .maxInterpolatedFrames = query_interpolations,
                       .uiMode = info.ui_mode};
    RECT client{};
    if ((info.description.Width == 0 || info.description.Height == 0) && !GetClientRect(info.window, &client)) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    }
    const auto width = info.description.Width != 0 ? info.description.Width : static_cast<UINT>(std::max<LONG>(0, client.right - client.left));
    const auto height = info.description.Height != 0 ? info.description.Height : static_cast<UINT>(std::max<LONG>(0, client.bottom - client.top));
    result = runtime_->xefgSwapChainD3D12GetProperties(context_, &initialization_, width,
        height, info.description.Format, &properties_);
    capacity.format_query_result = result;
    if (result < 0) return result;
    const auto format_max_interpolations = properties_.maxSupportedInterpolations;
    const auto device_format_max = std::min(device_max_interpolations, format_max_interpolations);
    capacity.format_max = format_max_interpolations;
    const bool exceeds_format = info.maximum_interpolations > format_max_interpolations;
    if (format_max_interpolations == 0 || (exceeds_format && !cold_managed_multiframe)) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    }
    const bool cold_capacity_fallback = cold_managed_multiframe && (exceeds_device || exceeds_format);
    initialization_.maxInterpolatedFrames = (cold_capacity_fallback ? 1u
        : std::min(initialization_.maxInterpolatedFrames, format_max_interpolations));
    ComPtr<standalone_xefg_output::Factory> output_factory;
    const bool staged_multiframe = managed_multiframe && !cold_capacity_fallback && !info.sdk_native;
    const bool software_receiver = staged_multiframe && software_pacing;
    if (info.sdk_native) {
      physical_output_ = info.retained_output;
      if (physical_output_ == nullptr) {
        physical_output_ = std::make_shared<standalone_xefg_output::PhysicalOutput>(true);
      }
      if (info.managed_dx11_bridge) {
        // The first SDK receiver also needs an independent display queue.
        // A later software receiver must keep that same physical chain.
        relay_timing_ = std::make_shared<standalone_xefg_output::Timing>(
            ingress_queue_.Get(), physical_output_, false, 1, nullptr, false, this, false, true, info.device_identity);
      } else if (info.retained_output != nullptr) {
        const auto* application = CanonicalDeviceIdentity(queue_.Get(), info.device_identity);
        const auto* display = CanonicalDeviceIdentity(physical_output_->DisplayQueue(), info.device_identity);
        // A future SDK output can block the application queue. A synchronous
        // relay needs an independent display queue to retire its source reads.
        if (application != nullptr && display != nullptr && application != display) {
          relay_timing_ = std::make_shared<standalone_xefg_output::Timing>(
              queue_.Get(), physical_output_, false, 1, nullptr, false, this);
        }
      }
      output_factory.Attach(new (std::nothrow) standalone_xefg_output::Factory(
          info.window, info.factory, info.restrict_output, device_.Get(), info.create_paced_output,
          (relay_timing_ != nullptr ? &standalone_xefg_output::SwapChain::Wrap : nullptr),
          relay_timing_, info.device_identity, info.managed_dx11_bridge && info.high_priority_display_queue,
           physical_output_, true, relay_timing_ != nullptr, info.managed_dx11_bridge, info.external_receiver));
      if (output_factory == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
      direct_factory_ = output_factory;
    } else if (info.create_paced_output != nullptr
        && (info.settings.interpolations == 1 || managed_multiframe || info.retained_output != nullptr)
        && (info.fullscreen == nullptr || info.fullscreen->Windowed)) {
      try {
        physical_output_ = (info.retained_output != nullptr ? info.retained_output
            : std::make_shared<standalone_xefg_output::PhysicalOutput>(
                  info.managed_handoff, info.streamline_session, info.description.Flags));
        max_paced_interpolations_ = (staged_multiframe ? info.settings.interpolations : 1);
        // A staged receiver can serve any supported count in the loaded profile.
        // The SDK's initialization readback still limits in-place settings.
        if (const auto profile_capacity = compatibility::CapacityFor(info.settings.interpolations);
            staged_multiframe && runtime_->compatibility_capacity == profile_capacity) {
          max_paced_interpolations_ = std::max(max_paced_interpolations_, std::min(device_format_max, profile_capacity));
        }
        auto* const application = (native_application_queue != nullptr ? native_application_queue : info.application_queue);
        output_timing_ = std::make_shared<standalone_xefg_output::Timing>(
            (software_receiver ? application : queue_.Get()), physical_output_,
            true, max_paced_interpolations_, info.bridge_copy_order,
            info.pace_output || software_receiver, nullptr, software_receiver, false, info.device_identity,
            info.streamline_session);
        if (output_timing_->Available()) {
          auto wrap = &standalone_xefg_output::SwapChain::Wrap;
          if (info.managed_dx11_bridge && software_receiver) {
            wrap = +[](IDXGISwapChain4* physical, IDXGIFactory2* factory, ID3D12CommandQueue* producer,
                       ID3D12CommandQueue* display, void* context, IDXGISwapChain1** output) noexcept -> HRESULT {
              const auto& timing = *static_cast<standalone_xefg_output::Timing*>(context);
              auto* const ingress = timing.ApplicationQueue();
              if (!IndependentQueues(producer, ingress, timing.relay_identity_)
                  || !IndependentQueues(display, ingress, timing.relay_identity_)
                  || !IndependentQueues(producer, display, timing.relay_identity_)) return DXGI_ERROR_UNSUPPORTED;
              return standalone_xefg_output::SwapChain::Wrap(physical, factory, producer, display, context, output);
            };
          }
          output_factory.Attach(new (std::nothrow) standalone_xefg_output::Factory(
              info.window, info.factory, info.restrict_output, device_.Get(), info.create_paced_output,
              wrap, output_timing_, info.device_identity,
              info.high_priority_display_queue, physical_output_, false, false, false, info.external_receiver));
        }
      } catch (const std::bad_alloc&) {
        output_timing_.reset();
      }
    }
    if ((info.retained_output != nullptr || info.managed_dx11_bridge || info.streamline_session != nullptr)
        && output_factory == nullptr) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    }
    auto* factory = (output_factory != nullptr ? static_cast<IDXGIFactory2*>(output_factory.Get()) : info.factory);
    capacity.submitted_max = initialization_.maxInterpolatedFrames;
    // The locked SDK's InitFromSwapChain also recreates the physical target.
    // Use the controlled factory so replacement can reuse only the original chain.
    result = runtime_->xefgSwapChainD3D12InitFromSwapChainDesc(context_, info.window, &info.description,
        info.fullscreen, accelerate ? tensor_adapter_.Queue() : queue_.Get(), factory, &initialization_);
    capacity.swap_chain_result = result;
    capacity.foreign_physical_receiver = output_factory != nullptr && output_factory->RefusedExternalReceiver();
    capacity.retained_factory = (output_factory != nullptr ? output_factory->ReadRetainedResult()
                                                           : standalone_xefg_output::RetainedFactoryResult{});
    if (relay_timing_ != nullptr) relay_presenter_ = relay_timing_->presenter;
    capacity.sdk_queue_relay = RelayPresenter() != nullptr;
    if (output_factory != nullptr) output_factory->FinishInitialization();
    if (capacity.foreign_physical_receiver) return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    if (info.streamline_session != nullptr && result >= 0) {
      auto description = info.description;
      description.Width = width;
      description.Height = height;
      if (!info.streamline_session->host.Supports(description, info.color_space, info.settings.interpolations)) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      }
    }
    if (output_factory == nullptr || !output_factory->Attached()) {
      output_timing_.reset();
      physical_output_.reset();
      if ((info.retained_output != nullptr || info.sdk_native || info.managed_dx11_bridge
              || info.streamline_session != nullptr) && result >= 0) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      }
    }
    if (result < 0) return result;
    if (info.managed_dx11_bridge) {
      auto* const display = physical_output_->DisplayQueue();
      if (!IndependentQueues(ingress_queue_.Get(), display, device_identity_)
          || !IndependentQueues(queue_.Get(), display, device_identity_)) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      }
      if (info.sdk_native) {
        auto* const producer = output_factory->NativeProducer();
        if (RelayPresenter() == nullptr || !IndependentQueues(producer, ingress_queue_.Get(), device_identity_)
            || !IndependentQueues(producer, display, device_identity_)) return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      }
    }
    result = runtime_->xefgSwapChainD3D12GetSwapChainPtr(context_, IID_PPV_ARGS(&swapchain_));
    if (result < 0) return result;
    {
      auto released = std::make_shared<std::atomic_bool>(false);
      ComPtr<IUnknown> lifetime;
      lifetime.Attach(new ProxyLifetime(released));
      if (FAILED(swapchain_->SetPrivateDataInterface(ProxyLifetime::PRIVATE_DATA, lifetime.Get()))) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
      }
      // The swap chain is the sole owner of the notification interface.
      proxy_released_ = std::move(released);
    }
    // The locked SDK accepts a changed proxy buffer count but can fault
    // during a subsequent generated Present. Keep this proxy's count fixed.
    DXGI_SWAP_CHAIN_DESC1 proxy_description{};
    if (FAILED(swapchain_->GetDesc1(&proxy_description)) || proxy_description.BufferCount == 0
        || FAILED(swapchain_->SetPrivateData(FIXED_BUFFER_COUNT_DXGI, sizeof(proxy_description.BufferCount),
                                             &proxy_description.BufferCount))) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    }
    result = runtime_->xefgSwapChainD3D12GetInitializationParameters(context_, &initialization_);
    capacity.readback_result = result;
    if (result < 0) return result;
    capacity.initialized_max = initialization_.maxInterpolatedFrames;
    result = runtime_->xefgSwapChainGetProperties(context_, &properties_);
    if (result < 0) return result;
    capacity.post_init_device_max = properties_.maxSupportedInterpolations;
    UINT color_support = 0;
    if (info.sdk_native && info.retained_output != nullptr
        && physical_output_->color_space.load(std::memory_order_acquire) != info.color_space) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    }
    if (info.sdk_native && info.managed_dx11_bridge && info.retained_output == nullptr) {
      // The cold relay does not own the writer until its setup is accepted.
      // Establish the physical color space before configuring the SDK proxy.
      if (FAILED(physical_output_->Chain()->SetColorSpace1(info.color_space))) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      }
      physical_output_->color_space.store(info.color_space, std::memory_order_release);
    }
    if (FAILED(swapchain_->CheckColorSpaceSupport(info.color_space, &color_support))
        || (color_support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0
        || FAILED(swapchain_->SetColorSpace1(info.color_space))) return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    if (info.sdk_native) physical_output_->color_space.store(info.color_space, std::memory_order_release);
    if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (event_ == nullptr) return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
    const auto slot_count = (info.sdk_native ? proxy_description.BufferCount : info.description.BufferCount);
    if (FAILED(CreateSlots(slot_count))) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    if (!settings_.ReadXeLLMode(*runtime_, latency_, 0, sleep_result)) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED;
    }
    result = SetEnabledLocked(false);
    if (result < 0) return result;
    const auto output_max = (info.streamline_session != nullptr
        ? std::min(device_format_max, info.streamline_session->host.MaximumInterpolations()) : device_format_max);
    settings_.SetBounds(output_max, initialization_.maxInterpolatedFrames, properties_.maxSupportedInterpolations,
                        (info.sdk_native || software_receiver || info.managed_dx11_bridge) ? capacity.submitted_max : std::nullopt);
    const auto usable_max = settings_.status.initialized_max_interpolations;
    if (usable_max == 0) return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
    const auto count = info.settings.interpolations;
    const auto receiver_interpolations = (staged_multiframe && StagedPresenter() != nullptr ? max_paced_interpolations_ : 0u);
    if (receiver_interpolations == 0 && (count == 0 || count > usable_max)) {
      // Only a direct or borrowed 2x receiver can use the safe SDK selection.
      settings_.ApplyInterpolation(*runtime_, context_, 1, true);
      if (settings_.status.interpolation_result < 0) return settings_.status.interpolation_result;
    }
    settings_.status.managed_receiver_interpolations = receiver_interpolations;
    ApplySettingsLocked(info.settings);
    capacity.applied_interpolations = settings_.status.applied_interpolations;
    if (settings_.status.interpolation_state == SettingState::SDK_REJECTED || settings_.status.interpolation_requires_recreate) {
      return settings_.status.interpolation_result;
    }
    if (info.sdk_native) {
      if (settings_.status.applied_interpolations != info.settings.interpolations) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      }
      if (!BindNativeController(info.window) && (RelayPresenter() == nullptr || info.managed_dx11_bridge)) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      }
      native_window_ = info.window;
    }
    if (auto* presenter = StagedPresenter(); presenter != nullptr) {
      if (ingress_queue_ != nullptr) {
        expected_staged_outputs_ = presenter->BeginConfirmingOutputs();
        dx11_copy_order_enabled_ = info.managed_dx11_bridge && info.bridge_copy_order != nullptr
            && info.settings.interpolations == 1 && !staged_multiframe;
      } else if (info.bridge_copy_order != nullptr) {
        PublishDx11CopyOrderControl();
      }
    }
    return result;
  }

  // Borrow only. The application/frontend must release its own acquired proxy
  // references and backbuffers before Close, as required by the Intel context.
  IDXGISwapChain4* SwapChain() const { return swapchain_.Get(); }
  tensor::Statistics TensorStatistics() const noexcept {
    std::shared_lock lock(mutex_);
    return tensor_adapter_.Stats();
  }
  std::shared_ptr<standalone_xefg_output::PhysicalOutput> RetainPhysicalOutput() const noexcept {
    std::shared_lock lock(mutex_);
    return physical_output_;
  }
  standalone_xefg_output::SwapChain* StagedPresenter() const noexcept {
    return (output_timing_ != nullptr ? output_timing_->presenter : nullptr);
  }
  bool UsesNativeOutput() const noexcept { return native_window_ != nullptr; }
  bool UsesNexusSoftwareOutput() const noexcept {
    return StagedPresenter() != nullptr && output_timing_->UsesNexusSoftwarePacing();
  }
  bool UsesStreamlineOutput() const noexcept {
    return output_timing_ != nullptr && output_timing_->streamline != nullptr;
  }
  bool CanResizeNativeInPlace() const noexcept { return UsesNativeOutput() && RelayPresenter() == nullptr; }
  bool HasPendingRelayOutput() const noexcept {
    std::shared_lock lock(mutex_);
    const auto* relay = RelayPresenter();
    if (relay == nullptr || retiring_) return false;
    return (relay->RequiresRelaySourceOwnership() ? relay->HasOwedRelayBase()
                                                  : relay_outputs_.HasPendingOutput(relay->SubmittedSequence()));
  }
  std::shared_ptr<std::atomic_bool> RetainAcceptedRelayRetry() const noexcept {
    std::shared_lock lock(mutex_);
    auto* const relay = RelayPresenter();
    if (relay == nullptr || !prepared_ || current_.present_result != DXGI_ERROR_WAS_STILL_DRAWING) return {};
    return relay->RetainAcceptedRelayRetry({
        .epoch = current_.source_epoch, .sequence = current_.source_sequence, .present_id = current_.present_id});
  }
  IDXGISwapChain4* OutputControl() const noexcept {
    if (managed_dx11_bridge_ && UsesNativeOutput()) return RelayPresenter();
    return (UsesNativeOutput() ? physical_output_->Chain() : StagedPresenter());
  }

  bool TakeOutputFrom(standalone_xefg_output::SwapChain* base, uint64_t accepted_bases) noexcept {
    if (auto* presenter = StagedPresenter(); presenter != nullptr) {
      return base != nullptr && base->TryHandoffTo(presenter, accepted_bases);
    }
    if (!UsesNativeOutput()) return false;
    return (base != nullptr ? base->TryHandoffToWriter(this, *physical_output_, accepted_bases)
                            : physical_output_->ChangeWriter(nullptr, this));
  }
  bool NeedsBaseHandoff(bool advancing_source = false, uint32_t wait_for_tail_at_interpolations = 0) const noexcept {
    std::shared_lock lock(mutex_);
    if (staged_outputs_indeterminate_ || output_retiring_) return true;
    if (const auto* relay = RelayPresenter(); relay != nullptr && relay->RequiresRelaySourceOwnership()) {
      return relay->RelayNeedsHandoff();
    }
    auto* presenter = StagedPresenter();
    if (presenter == nullptr) return false;
    const bool missed_base = presenter->HasUnacceptedBase();
    if (!missed_base && (!advancing_source || (max_paced_interpolations_ == 1 && !UsesStreamlineOutput()))) return false;
    const bool wait_for_confirmed_tail = wait_for_tail_at_interpolations != 0
        && wait_for_tail_at_interpolations == settings_.status.applied_interpolations;
    // DX11's SDK can still be handing back an already confirmed software
    // group when the next blocking source arrives. The same receiver can wait
    // for its confirmed callbacks or for enough retired snapshots for the next group.
    constexpr auto dx11_software_tail_wait = std::chrono::milliseconds(4);
    auto tail_wait = std::chrono::milliseconds(0);
    if (wait_for_confirmed_tail) {
      tail_wait = (managed_dx11_bridge_ && UsesNexusSoftwareOutput())
                      ? dx11_software_tail_wait
                      : std::chrono::milliseconds(1);
    }
    const bool separate_pair = separate_streamline_buffers_ && wait_for_confirmed_tail
        && wait_for_tail_at_interpolations == 1 && !reset_history_ && sdk_enabled_ == true
        && runtime_->image_state == compatibility::State::ENABLED;
    const bool requires_handoff = missed_base
        || !presenter->ReadyForNextStagedSource(settings_.status.applied_interpolations + 1, tail_wait, separate_pair);
    if (const auto failure = presenter->Failure(); FAILED(failure)) {
      return SUCCEEDED(PhysicalDeviceFailure(failure));
    }
    return requires_handoff;
  }
  bool TryHandoffTo(standalone_xefg_output::SwapChain* replacement,
                    standalone_xefg_output::BaseFrame* retry_base = nullptr,
                    bool request_changed = false, bool nonblocking = false) noexcept {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return false;
    } else {
      lock.lock();
    }
    if (auto* relay = RelayPresenter(); relay != nullptr && relay->RequiresRelaySourceOwnership()) {
      if (retry_base == nullptr) {
        if (prepared_) return false;
      } else if (!prepared_ || current_.present_result != DXGI_ERROR_WAS_STILL_DRAWING
                 || (!request_changed && !current_.recoverable_output_failure)) {
        return false;
      }
      if (!relay->RetireRelayTo(replacement, retry_base, direct_controller_.get(), nonblocking)) return false;
      output_retiring_ = true;
      direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
      prepared_ = false;
      return true;
    }
    if (UsesNativeOutput()) {
      if (prepared_ || retry_base != nullptr) return false;
      if (auto* relay = RelayPresenter(); relay != nullptr) {
        const auto submitted = relay->SubmittedSequence();
        if (!retiring_ && relay_outputs_.HasPendingOutput(submitted)) return false;
        const bool complete = !retiring_ && relay_outputs_.MatchesCompleteOutput(submitted);
        // Keep the old receiver admitting sources when its final ordinal is
        // unknown and a nonblocking Present cannot retire the SDK itself.
        if (nonblocking && !complete) return false;
        output_retiring_ = true;
        direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
        relay_outputs_.ResetOwner();
        if (direct_controller_ != nullptr && !direct_controller_->TryQuiesce()) return false;
        if (complete) {
          return relay->TryHandoffToWriter(replacement, *physical_output_, submitted);
        }
        // No exact output count. Keep accepting old callbacks until Intel
        // releases the proxy. Only that lifetime boundary can end this lease.
        const auto physical = physical_output_;
        return CloseLocked() >= 0 && physical->ChangeWriter(nullptr, replacement);
      }
      // The old SDK still owns B while its metering fences retire. Poll at
      // the next source boundary instead of waiting in the game Present.
      auto submission = physical_output_->LockSubmission(nonblocking);
      if (nonblocking && physical_output_->ManagedHandoff() && !submission.owns_lock()) return false;
      if (direct_controller_ != nullptr && !direct_controller_->TryQuiesce(&output_retiring_)) {
        if (output_retiring_) {
          direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
        }
        return false;
      }
      if (!physical_output_->ChangeWriter(this, replacement)) return false;
      output_retiring_ = true;
      direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
      relay_outputs_.ResetOwner();
      return true;
    }
    auto* presenter = StagedPresenter();
    if (presenter == nullptr) return false;
    using standalone_xefg_output::BaseDelivery;
    const bool has_preparing_base = !pending_bases_.empty() && pending_bases_.back().delivery == BaseDelivery::PREPARING;
    if (retry_base != nullptr) {
      // A preparing B belongs to an unconfirmed range and cannot have reached DXGI.
      const auto failure = presenter->Failure();
      if (!prepared_ || !has_preparing_base || (max_paced_interpolations_ == 1 && !managed_dx11_bridge_ && !UsesStreamlineOutput())
          || (current_.present_result != DXGI_ERROR_WAS_STILL_DRAWING && SUCCEEDED(failure))
          || FAILED(PhysicalDeviceFailure(failure))) return false;
    } else {
      if (prepared_) return false;
      if (has_preparing_base) {
        pending_bases_.pop_back();
      }
    }
    // Sealing the software gate cannot be undone. While its GPU retirement
    // is pending, keep the old writer for B and retry even after a reselect.
    if (UsesNexusSoftwareOutput()) {
      output_retiring_ = true;
    }
    if (!presenter->RetireTo(replacement, &pending_bases_, retry_base, nonblocking)) return false;
    prepared_ = false;
    return true;
  }
  bool ProxyRetired() const noexcept {
    std::shared_lock lock(mutex_);
    return proxy_retirement_pending_ && proxy_released_ != nullptr && proxy_released_->load(std::memory_order_acquire);
  }
  xefg_swapchain_handle_t Context() const { return context_; }
  xell_context_handle_t LatencyContext() const { return latency_; }
  const xefg_swapchain_properties_t& Properties() const { return properties_; }

  xell_result_t SleepBeforeInput(uint32_t present_id) {
    std::unique_lock lock(mutex_);
    if (latency_ == nullptr || retiring_) return XELL_RESULT_ERROR_UNINITIALIZED;
    if (UsesStreamlineOutput()) return XELL_RESULT_ERROR_UNSUPPORTED;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!latency_log_registered_ && runtime_->xellSetLoggingCallback != nullptr && xefg_stage_timing::Enabled()) {
      latency_log_registered_ = runtime_->xellSetLoggingCallback(latency_, XELL_LOGGING_LEVEL_DEBUG,
          +[](const char* message, xell_logging_level_t level) {
            TraceLoggingWrite(xefg_stage_timing::Provider(), "NativeFgReflexXeLLLog", TraceLoggingLevel(5),
                TraceLoggingString(message, "Message"), TraceLoggingInt32(level, "LogLevel"));
          }) == XELL_RESULT_SUCCESS;
    }
#endif
    const auto result = runtime_->xellSleep(latency_, present_id);
    settings_.RecordInputSleep(quiesce_xell_gpu_, result);
    return result;
  }

  xell_result_t Mark(uint32_t present_id, xell_latency_marker_type_t marker) {
    std::unique_lock lock(mutex_);
    if (latency_ == nullptr || retiring_) return XELL_RESULT_ERROR_INVALID_ARGUMENT;
    if (UsesStreamlineOutput()) return XELL_RESULT_ERROR_UNSUPPORTED;
    return runtime_->xellAddMarkerData(latency_, present_id, marker);
  }

  xefg_swapchain_result_t SetInterpolationCount(uint32_t count) {
    std::unique_lock lock(mutex_);
    if (context_ == nullptr || retiring_) return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    auto requested = settings_.status.requested;
    requested.interpolations = count;
    ApplySettingsLocked(requested);
    return settings_.status.interpolation_result;
  }

  SettingsStatus ApplySettings(const Settings& requested) {
    std::unique_lock lock(mutex_);
    if (context_ != nullptr && latency_ != nullptr && !retiring_) {
      ApplySettingsLocked(requested);
    }
    return settings_.status;
  }

  SettingsStatus ReadSettings() const {
    std::shared_lock lock(mutex_);
    return settings_.status;
  }

  PacingOwner ReadPacingOwner() const noexcept {
    std::shared_lock lock(mutex_);
    if (retiring_ || output_retiring_) return PacingOwner::UNCONFIRMED;
    if (const auto* relay = RelayPresenter(); relay != nullptr) {
      if (direct_controller_ != nullptr) return direct_controller_->ReadRelayOwner();
      return relay_outputs_.ReadOwner(relay->SubmittedSequence());
    }
    if (UsesNativeOutput()) return direct_pacing_owner_;
    if (auto* presenter = StagedPresenter(); presenter != nullptr) return presenter->ReadPacingOwner();
    return PacingOwner::UNCONFIRMED;
  }
  uint32_t ReadStreamlineMultiplier() const noexcept {
    std::shared_lock lock(mutex_);
    if (retiring_ || output_retiring_) return 0;
    if (const auto* presenter = StagedPresenter(); presenter != nullptr) return presenter->ReadStreamlineMultiplier();
    return 0;
  }

  xefg_swapchain_result_t Prepare(const Frame& source_frame, Receipt* receipt) {
    std::unique_lock lock(mutex_);
    Frame frame = source_frame;
    if (output_retiring_) frame.enabled = false;
    const auto& selection = settings_.status;
    const auto admission = ResolvePacingAdmission(selection.requested.pacing_mode, selection.requested.interpolations);
    // An already-started SDK batch keeps its writer through B. This
    // admission applies only to the next source before enabling generation.
    const auto driver_block = (admission == PacingAdmission::REQUIRE_DRIVER && direct_controller_ != nullptr
        ? direct_controller_->StrictPacingBlock() : std::nullopt);
    const auto refusal = StrictPacingSourceBlock(selection.requested.pacing_mode, selection.requested.interpolations,
        direct_controller_ != nullptr && selection.xell_minimum_interval_us == 0, driver_block);
    const bool was_unavailable = settings_.status.pacing_unavailable;
    settings_.status.pacing_unavailable = refusal.has_value() || admission == PacingAdmission::UNSUPPORTED
        || (UsesStreamlineOutput() && output_timing_->streamline->Unavailable())
        || (admission == PacingAdmission::INTEL_SDK && StagedPresenter() != nullptr)
        || (RequestsNexusSoftwarePacing(selection.requested.pacing_mode, selection.requested.interpolations)
            && !UsesNexusSoftwareOutput());
    if (settings_.status.pacing_unavailable) {
      settings_.status.pacing_attempt = refusal.value_or(PacingAttempt::NOT_ATTEMPTED);
      frame.enabled = false;
    } else if (was_unavailable) {
      settings_.status.pacing_attempt = PacingAttempt::NOT_ATTEMPTED;
    }
    Receipt prepared{.present_id = frame.present_id, .source_epoch = frame.source_epoch,
        .source_sequence = frame.source_sequence, .color_version = frame.color_version, .application = frame.application,
        .planned_outputs = selection.applied_interpolations + 1};
    const auto finish = [&](HRESULT hr, xefg_swapchain_result_t result) {
      prepared.prepare_result = hr;
      prepared.Record(result);
      if (receipt != nullptr) *receipt = prepared;
      return prepared.sdk_result;
    };
    if (context_ == nullptr || swapchain_ == nullptr || frame.base.texture == nullptr
        || frame.present_id == 0 || prepared_ || resizing_ || retiring_ || staged_outputs_indeterminate_) {
      return finish(DXGI_ERROR_INVALID_CALL, XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT);
    }
    auto* presenter = (ingress_queue_ != nullptr ? StagedPresenter() : nullptr);
    if (presenter != nullptr) {
      if (!pending_bases_.empty() && pending_bases_.back().delivery == standalone_xefg_output::BaseDelivery::PREPARING) {
        pending_bases_.pop_back();
      }
      std::erase_if(pending_bases_, [](const auto& base) { return base.PhysicallyAccepted(); });
    }
    const UINT index = swapchain_->GetCurrentBackBufferIndex();
    if (index >= slots_.size()) return finish(E_FAIL, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
    if (unfenced_slot_.has_value()) {
      const auto signal = SignalSlot(*unfenced_slot_);
      if (FAILED(signal)) return finish(signal, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
    }
    auto& slot = slots_[index];
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto slot_wait_start = xefg_stage_timing::Enabled() ? xefg_stage_timing::Qpc() : 0;
#endif
    const auto wait = Wait(slot.fence_value, frame.do_not_wait);
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto slot_wait_end = slot_wait_start != 0 ? xefg_stage_timing::Qpc() : 0;
    const bool trace_ingress = slot_wait_end != 0 && ingress_queue_ != nullptr;
    uint64_t ingress_requested = 0;
    uint64_t ingress_completed = 0;
    uint64_t ingress_ready_qpc = 0;
    uint64_t proxy_lookup_qpc = 0;
    uint64_t proxy_ready_qpc = 0;
    IngressSnapshotTiming ingress_snapshot{};
#endif
    if (FAILED(wait)) {
      return finish(wait, (wait == DXGI_ERROR_WAS_STILL_DRAWING ? XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS
                                                               : XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE));
    }
    if (ingress_queue_ != nullptr) {
      if (const auto signal = SealIngress(); FAILED(signal)) {
        return finish(signal, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
      }
      const auto completed = ingress_fence_->GetCompletedValue();
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace_ingress) {
        ingress_requested = slot.ingress_value;
        ingress_completed = completed;
      }
#endif
      if (completed == UINT64_MAX) return finish(DXGI_ERROR_DEVICE_REMOVED, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
      if (completed < slot.ingress_value) {
        if (frame.do_not_wait) {
          return finish(DXGI_ERROR_WAS_STILL_DRAWING, XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS);
        }
        const auto result = ingress_fence_->SetEventOnCompletion(slot.ingress_value, nullptr);
        if (FAILED(result)) return finish(result, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
      }
    }
    if (UsesStreamlineOutput()) slot.input_motion.Retire(output_timing_->streamline->host);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace_ingress) {
      ingress_ready_qpc = xefg_stage_timing::Qpc();
    }
    slot.guide_sample.Collect(queue_.Get(), fence_.Get());
    if (trace_ingress) {
      proxy_lookup_qpc = xefg_stage_timing::Qpc();
    }
#endif
    ComPtr<ID3D12Resource> target;
    if (const auto get = swapchain_->GetBuffer(index, IID_PPV_ARGS(&target)); FAILED(get)) {
      return finish(get, XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (trace_ingress) {
      proxy_ready_qpc = xefg_stage_timing::Qpc();
    }
#endif
    const auto source_desc = frame.base.texture->GetDesc();
    const auto target_desc = target->GetDesc();
    const auto base_extent = Extent(frame.base);
    if (base_extent.x == 0 || base_extent.y == 0 || !SameDevice(frame.base.texture)
        || source_desc.Width != target_desc.Width || source_desc.Height != target_desc.Height
        || source_desc.Format != target_desc.Format || source_desc.SampleDesc.Count != 1) {
      return finish(E_INVALIDARG, XEFG_SWAPCHAIN_RESULT_ERROR_INCORRECT_OUTPUT_RESOURCES);
    }
    slot.inputs.clear();
    slot.producer_fences.clear();
    if (UsesStreamlineOutput()) {
      // Reserve the base identity before Intel can accept B. A reset or
      // skipped source still consumes its own Reflex interval.
      auto& inputs = slot.streamline_inputs;
      if (inputs.use_count() != 1) {
        // The display queue can still be reading the ingress B after DXGI
        // has accepted it. Give the new source a different backing image.
        if (inputs && inputs->retained_base.image == slot.ingress_images.front()) {
          slot.ingress_images.front().Reset();
        }
        inputs = std::make_shared<streamline::Inputs>();
      }
      inputs->retained_base = {};
      inputs->frame = {.source_epoch = frame.source_epoch, .source_sequence = frame.source_sequence,
                       .color_version = frame.color_version, .present_id = frame.present_id};
      // The application has handed us its rendered source. Mark our submit
      // before queuing ingress and XeFG work, not after the last SDK callback.
      output_timing_->streamline->BeginSubmit(frame.source_epoch, frame.source_sequence);
      // XeFG submits its own latency markers inside its SDK Present, even
      // when SL owns the display. Match the Intel source ID, not the SL
      // token, and never run a second input wait.
      xell_submit_id_ = 0;
      if (std::exchange(xell_simulation_id_, 0u) == frame.present_id
          && runtime_->xellAddMarkerData(latency_, frame.present_id, XELL_SIMULATION_END) == XELL_RESULT_SUCCESS
          && runtime_->xellAddMarkerData(latency_, frame.present_id, XELL_RENDERSUBMIT_START) == XELL_RESULT_SUCCESS) {
        xell_submit_id_ = frame.present_id;
      }
    }
    const bool interpolation_eligible = frame.enabled && generation_available_
                                        && frame.camera_valid && settings_.InterpolationUsable();
    const auto& early = frame.early_guides;
    const auto applied = settings_.status.applied_interpolations;
    const bool staged_guides = presenter != nullptr && (max_paced_interpolations_ > 1 || UsesStreamlineOutput());
    const bool native_guides = UsesNativeOutput() && ingress_queue_ != nullptr
        && frame.motion.producer_fence == nullptr && frame.motion.producer_value == 0
        && frame.depth.producer_fence == nullptr && frame.depth.producer_value == 0;
    const bool retain_early = (staged_guides || native_guides) && applied >= 2
        && applied <= compatibility::MAX_INTERPOLATIONS
        && early != nullptr && interpolation_eligible
        && frame.hudless.texture == nullptr && frame.ui.texture == nullptr
        && early->source_epoch == frame.source_epoch && early->source_sequence == frame.source_sequence
        && early->fence != nullptr && early->value != 0
        && early->fence.Get() == frame.guides_fence && early->value == frame.guides_value
        && early->originals[0].Get() == frame.motion.texture && early->originals[1].Get() == frame.depth.texture
        && SameDevice(early->images[0].Get()) && SameDevice(early->images[1].Get());
    const bool split_guides = staged_guides && retain_early;
    if (!retain_early) frame.early_guides.reset();
    slot.early_guides = frame.early_guides;
    if (ingress_queue_ != nullptr) {
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto result = SnapshotInputs(slot, &frame, interpolation_eligible, trace_ingress ? &ingress_snapshot : nullptr);
      if (trace_ingress) {
        TraceLoggingWrite(
            xefg_stage_timing::Provider(), "StandaloneXeFGIngressPrepare", TraceLoggingLevel(5),
            TraceLoggingPointer(ingress_queue_.Get(), "Queue"), TraceLoggingPointer(ingress_fence_.Get(), "Fence"),
            TraceLoggingBool(!IndependentQueues(queue_.Get(), ingress_queue_.Get(), device_identity_), "ProducerOnIngress"),
            TraceLoggingUInt64(frame.source_epoch, "Epoch"), TraceLoggingUInt64(frame.source_sequence, "Sequence"),
            TraceLoggingUInt32(frame.present_id, "PresentId"), TraceLoggingUInt32(index, "Slot"),
            TraceLoggingUInt64(slot_wait_end, "SlotReadyCpuQpc"), TraceLoggingUInt64(ingress_requested, "PriorFenceValue"),
            TraceLoggingUInt64(ingress_completed, "CompletedBeforeWait"),
            TraceLoggingUInt64(ingress_ready_qpc, "IngressSlotReadyCpuQpc"),
            TraceLoggingUInt64(proxy_lookup_qpc, "ProxyLookupBeginCpuQpc"),
            TraceLoggingUInt64(proxy_ready_qpc, "ProxyReadyCpuQpc"),
            TraceLoggingUInt64(ingress_snapshot.begin_qpc, "SnapshotBeginCpuQpc"),
            TraceLoggingUInt64(ingress_snapshot.allocator_ready_qpc, "AllocatorReadyCpuQpc"),
            TraceLoggingUInt64(ingress_snapshot.resources_ready_qpc, "ResourcesReadyCpuQpc"),
            TraceLoggingUInt64(xefg_stage_timing::Qpc(), "SnapshotEndCpuQpc"),
            TraceLoggingUInt64(ingress_snapshot.allocation_ticks, "AllocationCpuTicks"),
            TraceLoggingUInt32(ingress_snapshot.allocated_mask, "AllocatedMask"),
            TraceLoggingBool(ingress_snapshot.retained_base, "RetainedBase"),
            TraceLoggingBool(interpolation_eligible, "InterpolationEligible"),
            TraceLoggingUInt32(source_frame.base.texture ? source_frame.base.texture->GetDesc().Format : 0, "BaseFormat"),
            TraceLoggingUInt32(source_frame.hudless.texture ? source_frame.hudless.texture->GetDesc().Format : 0, "HudlessFormat"),
            TraceLoggingUInt32(source_frame.ui.texture ? source_frame.ui.texture->GetDesc().Format : 0, "UiFormat"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame.hudless.texture), "HudlessSource"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame.ui.texture), "UiSource"),
            TraceLoggingInt32(result, "Result"));
      }
#else
      const auto result = SnapshotInputs(slot, &frame, interpolation_eligible);
#endif
      if (FAILED(result)) {
        return finish(result, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
      }
      if (managed_dx11_bridge_) {
        // A later SDK prepare error does not revoke the reads already queued
        // on the Bridge or the receipt the frontend needs to retire them.
        prepared.first_read_fence = ingress_fence_.Get();
        prepared.first_read_value = slot.ingress_value;
        prepared.color_read_submitted = true;
      }
    }
    if (const auto reset = slot.allocator->Reset(); FAILED(reset)) {
      return finish(reset, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
    }
    const bool create_list = slot.commands == nullptr;
    const auto open = (create_list
        ? device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                     IID_PPV_ARGS(&slot.commands))
        : slot.commands->Reset(slot.allocator.Get(), nullptr));
    if (FAILED(open)) {
      slot.commands.Reset();
      return finish(open, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
    }
    if (create_list) {
      MarkCameraNeutralCommandsDx12(slot.commands.Get());
    }
    const auto fg_waits_begin = slot.producer_fences.size();
    const auto wait_for_producer = [&](ID3D12Fence* fence, uint64_t value) {
      if (fence == nullptr || value == 0) return (fence == nullptr && value == 0 ? S_OK : E_INVALIDARG);
      if (std::any_of(slot.producer_fences.begin() + fg_waits_begin, slot.producer_fences.end(), [&](const auto& wait) {
            return wait.first.Get() == fence && wait.second >= value;
          })) return S_OK;
      const auto result = queue_->Wait(fence, value);
      if (SUCCEEDED(result)) {
        slot.producer_fences.emplace_back(ComPtr<ID3D12Fence>{fence}, value);
      }
      return result;
    };
    const auto wait_for_base = [&]() {
      const auto result = wait_for_producer(frame.producer_fence, frame.producer_value);
      if (FAILED(result)) return result;
      return wait_for_producer(frame.base.producer_fence, frame.base.producer_value);
    };
    const auto record_base = [&](ID3D12GraphicsCommandList* commands) {
      if (frame.base.texture != target.Get()) {
        // The ingress base is read-only on the FG and display queues. Let both
        // promote it from COMMON without publishing an exclusive transition.
        if (ingress_queue_ == nullptr) {
          Transition(commands, frame.base.texture, frame.base.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        }
        Transition(commands, target.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        commands->CopyResource(target.Get(), frame.base.texture);
        Transition(commands, target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        if (ingress_queue_ == nullptr) {
          Transition(commands, frame.base.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, frame.base.state);
        }
      } else {
        Transition(commands, target.Get(), frame.base.state, D3D12_RESOURCE_STATE_PRESENT);
      }
    };
    if (!split_guides) {
      if (const auto producer_wait = wait_for_base(); FAILED(producer_wait)) {
        if (FAILED(slot.commands->Close())) {
          slot.commands.Reset();
        }
        if (!slot.producer_fences.empty()) {
          prepared.completion_result = SignalSlot(index);
        }
        return finish(producer_wait, XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE);
      }
      record_base(slot.commands.Get());
    }
    slot.inputs.emplace_back(target);
    slot.inputs.emplace_back(frame.base.texture);
    bool finite_constants = true;
    for (float value : frame.constants.viewMatrix) finite_constants &= std::isfinite(value);
    for (float value : frame.constants.projectionMatrix) finite_constants &= std::isfinite(value);
    finite_constants &= std::isfinite(frame.constants.jitterOffsetX)
        && std::isfinite(frame.constants.jitterOffsetY) && std::isfinite(frame.constants.motionVectorScaleX)
        && std::isfinite(frame.constants.motionVectorScaleY) && std::isfinite(frame.constants.frameRenderTime)
        && frame.constants.frameRenderTime >= 0;
    const auto motion_extent = Extent(frame.motion);
    const auto depth_extent = Extent(frame.depth);
    const auto optional_valid = [&](const Resource& resource) {
      if (resource.texture == nullptr) return true;
      const auto extent = Extent(resource);
      return SameDevice(resource.texture) && extent.x == base_extent.x && extent.y == base_extent.y
          && resource.texture->GetDesc().Format == source_desc.Format;
    };
    FrameHistory history{.epoch = frame.source_epoch, .sequence = frame.source_sequence, .nr_edited = frame.nr_edited,
                         .camera_domain = frame.camera_domain, .shared_depth_policy = frame.shared_depth_policy};
    size_t region_index = 0;
    for (const auto& [resource, extent] : std::array{
             std::pair{&frame.base, base_extent}, std::pair{&frame.motion, motion_extent},
             std::pair{&frame.depth, depth_extent}, std::pair{&frame.hudless, Extent(frame.hudless)},
             std::pair{&frame.ui, Extent(frame.ui)}}) {
      history.regions[region_index++] = {resource->offset.x, resource->offset.y, extent.x, extent.y};
    }
    const bool same_scene = accepted_history_.has_value() && history.SameScene(*accepted_history_);
    bool interpolate = interpolation_eligible && !same_scene && finite_constants
        && motion_extent.x != 0 && motion_extent.y != 0
        && motion_extent.x == depth_extent.x && motion_extent.y == depth_extent.y
        && SameDevice(frame.motion.texture) && SameDevice(frame.depth.texture)
        && optional_valid(frame.hudless) && optional_valid(frame.ui);
    if (interpolate) {
      auto wait_result = wait_for_producer(frame.guides_fence, frame.guides_value);
      for (const auto* input : {&frame.motion, &frame.depth, &frame.hudless, &frame.ui}) {
        if (FAILED(wait_result)) break;
        if (input->texture == nullptr) continue;
        wait_result = wait_for_producer(input->producer_fence, input->producer_value);
      }
      if (FAILED(wait_result)) {
        prepared.Record(XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE);
        interpolate = false;
      }
    }
    Resource sdk_depth = frame.depth;
    Resource sdk_motion = frame.motion;
    auto depth_state = slot.depth_state;
#if defined(NR_NEXUS_DEV_CONTROL)
    bool timing_this_list = false;
    bool sample_this_list = false;
#endif
    const bool relative_depth = frame.shared_depth_policy.has_value();
    if (interpolate && (relative_depth || frame.device_depth.Needed())) {
      const bool depth_adapted = depth_rebase_available_ && RecordGuideDepth(device_.Get(), &depth_rebase_,
          &slot, frame, inverted_depth_, &depth_state, &sdk_depth);
      prepared.depth_pair_available = depth_adapted;
      interpolate = depth_adapted;
    }
    if (interpolate && motion_extent.x == base_extent.x && motion_extent.y == base_extent.y) {
      // Target-resolution motion needs foreground dilation. Keep the original
      // guides intact for camera fitting and the other consumers.
      auto* const commands = slot.commands.Get();
#if defined(NR_NEXUS_DEV_CONTROL)
      slot.timing.Start(device_.Get(), queue_.Get(),
          {.group = 2, .epoch = frame.source_epoch, .sequence = frame.source_sequence,
           .color_version = frame.color_version, .guide_fence = reinterpret_cast<uintptr_t>(frame.guides_fence),
           .guide_fence_value = frame.guides_value, .slot_wait_begin_cpu_qpc = slot_wait_start,
           .slot_wait_end_cpu_qpc = slot_wait_end, .xell_sleep_count = settings_.status.xell_pre_input_sleeps,
           .present_id = frame.present_id, .xell_mode_valid = settings_.status.xell_mode_valid,
           .xell_min_us = settings_.status.xell_minimum_interval_us}, 4);
      timing_this_list = slot.timing.Active();
      slot.timing.Mark(commands, 0);
#endif
      auto* dilated = depth_rebase_available_ ? RecordGuideMotion(&depth_rebase_, &slot, frame, sdk_depth, inverted_depth_) : nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
      slot.timing.Mark(commands, 1);
#endif
      if (dilated != nullptr) {
        slot.inputs.emplace_back(frame.motion.texture);
        slot.inputs.emplace_back(sdk_depth.texture);
        sdk_motion.texture = dilated;
        sdk_motion.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      } else {
        interpolate = false;
      }
    }
    auto result = prepared.Record(SetEnabledLocked(interpolate,
        (interpolate ? &prepared.enable_result : &prepared.disable_result)));
    if (result >= 0 && interpolate) {
#if defined(NR_NEXUS_DEV_CONTROL)
      // Ingress may replace the motion and depth textures and consume their
      // waits. Preserve the source identities for joining GuideAccepted.
      const bool fixed_view = frame.estimate_reference_sequence == 0 && !frame.shared_depth_policy
          && frame.camera_domain != CameraDomain::ESTIMATED_GUIDES
          && !frame.base.offset.x && !frame.base.offset.y && base_extent.x == 3840 && base_extent.y == 2160
          && motion_extent.x == base_extent.x && motion_extent.y == base_extent.y
          && !frame.motion.offset.x && !frame.motion.offset.y && xefg_stage_timing::FixedGuideSamplesEnabled();
      if ((frame.estimate_reference_sequence != 0 || fixed_view)
          && sdk_motion.offset.x == sdk_depth.offset.x && sdk_motion.offset.y == sdk_depth.offset.y) {
        const auto& producer = fixed_view ? source_frame : frame;
        sample_this_list = slot.guide_sample.Record(device_.Get(), slot.commands.Get(),
            {.context = reinterpret_cast<uintptr_t>(context_), .epoch = frame.source_epoch, .sequence = frame.source_sequence,
             .reference_sequence = frame.estimate_reference_sequence, .color_version = frame.color_version,
             .guide_fence = reinterpret_cast<uintptr_t>(producer.guides_fence), .guide_fence_value = producer.guides_value,
             .present_id = frame.present_id,
             .depth_policy = (frame.shared_depth_policy ? static_cast<uint32_t>(*frame.shared_depth_policy) : UINT32_MAX),
             .fixed_view = fixed_view, .input_motion = reinterpret_cast<uintptr_t>(source_frame.motion.texture),
             .input_depth = reinterpret_cast<uintptr_t>(source_frame.depth.texture)},
            sdk_motion.offset.x, sdk_motion.offset.y, motion_extent.x, motion_extent.y,
            {{{frame.motion.texture, frame.motion.state}, {sdk_motion.texture, sdk_motion.state},
              {sdk_depth.texture, sdk_depth.state}}});
      }
      if (timing_this_list) slot.timing.Mark(slot.commands.Get(), 2);
#endif
      const auto tag = [&](const xefg_swapchain_d3d12_resource_data_t& data) {
        // A failed call may follow earlier OnlyNow copies in this same list.
        if (data.pResource != nullptr) {
          slot.inputs.emplace_back(data.pResource);
        }
        const auto tag_result = runtime_->xefgSwapChainD3D12TagFrameResource(context_, slot.commands.Get(),
                                                                          frame.present_id, &data);
        prepared.tag_results[data.type] = tag_result;
        return prepared.Record(tag_result);
      };
      // BACKBUFFER tagging describes the interpolation rectangle; the SDK
      // ignores its other resource fields and reads the current proxy buffer.
      const xefg_swapchain_d3d12_resource_data_t backbuffer{
          .type = XEFG_SWAPCHAIN_RES_BACKBUFFER, .resourceBase = frame.base.offset, .resourceSize = base_extent};
      result = tag(backbuffer);
      for (const auto& [resource, type] : std::array{
               std::pair{static_cast<const Resource*>(&sdk_motion), XEFG_SWAPCHAIN_RES_MOTION_VECTOR},
               std::pair{static_cast<const Resource*>(&sdk_depth), XEFG_SWAPCHAIN_RES_DEPTH},
               std::pair{static_cast<const Resource*>(&frame.hudless), XEFG_SWAPCHAIN_RES_HUDLESS_COLOR},
               std::pair{static_cast<const Resource*>(&frame.ui), XEFG_SWAPCHAIN_RES_UI}}) {
        if (result < 0) break;
        if (resource->texture == nullptr) continue;
        result = tag({.type = type, .validity = XEFG_SWAPCHAIN_RV_ONLY_NOW, .resourceBase = resource->offset,
                      .resourceSize = Extent(*resource), .pResource = resource->texture, .incomingState = resource->state});
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (timing_this_list && result >= 0) {
        slot.timing.Mark(slot.commands.Get(), 3);
        slot.timing.Resolve(slot.commands.Get());
      }
#endif
      auto constants = frame.constants;
      prepared.reset_history = constants.resetHistory != 0 || reset_history_
          || !accepted_history_.has_value() || !history.Follows(*accepted_history_);
      constants.resetHistory = prepared.reset_history;
      prepared.seeded_history = prepared.reset_history;
      if (result >= 0) {
        prepared.constants_result = runtime_->xefgSwapChainTagFrameConstants(context_, frame.present_id, &constants);
        result = prepared.Record(*prepared.constants_result);
      }
      const auto ui_state = (frame.ui.texture != nullptr || frame.hudless.texture != nullptr
                                 ? XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED
                                 : XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_DISABLED);
      if (result >= 0 && sdk_ui_state_ != ui_state) {
        prepared.ui_state_result = runtime_->xefgSwapChainSetUiCompositionState(context_, ui_state);
        result = prepared.Record(*prepared.ui_state_result);
        if (result == XEFG_SWAPCHAIN_RESULT_SUCCESS) {
          sdk_ui_state_ = ui_state;
        } else {
          sdk_ui_state_.reset();
        }
      }
      prepared.resources_tagged = result >= 0;
      if (prepared.resources_tagged && UsesStreamlineOutput() && !prepared.reset_history) {
        auto& inputs = slot.streamline_inputs;
        const streamline::Frame submission{
            .motion = {sdk_motion.texture, sdk_motion.state, sdk_motion.offset, Extent(sdk_motion)},
            .depth = {sdk_depth.texture, sdk_depth.state, sdk_depth.offset, Extent(sdk_depth)},
            .constants = constants, .source_epoch = frame.source_epoch, .source_sequence = frame.source_sequence,
            .color_version = frame.color_version, .present_id = frame.present_id,
            .interpolations = settings_.status.applied_interpolations,
            .color_space = physical_output_->color_space.load(std::memory_order_acquire),
            .camera_valid = frame.camera_valid, .inverted_depth = inverted_depth_, .motion_jittered = motion_jittered_,
            .motion_dilated = motion_extent.x == base_extent.x && motion_extent.y == base_extent.y, .enabled = true};
        if (!inputs->Record(device_.Get(), slot.commands.Get(), submission)) {
          inputs->frame = {.source_epoch = frame.source_epoch, .source_sequence = frame.source_sequence,
                           .color_version = frame.color_version, .present_id = frame.present_id};
        }
      }
    }
    prepared.interpolation_enabled = interpolate && result >= 0;
    const auto observe = [&](ID3D12GraphicsCommandList* commands) {
      if (observe_base_ != nullptr) {
        observe_base_(commands, target.Get(), D3D12_RESOURCE_STATE_PRESENT,
                      frame.source_epoch, frame.source_sequence, frame.color_version, observer_context_);
      }
    };
    const auto failed_submission = [&](HRESULT error, xefg_swapchain_result_t status) {
      reset_history_ = true;
      prepared.Record(SetEnabledLocked(false, &prepared.disable_result));
      if (!slot.producer_fences.empty()) {
        prepared.completion_result = SignalSlot(index);
      }
      return finish(error, status);
    };
    if (!split_guides) observe(slot.commands.Get());
    if (const auto close = slot.commands->Close(); FAILED(close)) {
      slot.commands.Reset();
      return failed_submission(close, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
    }
    if (split_guides) {
      const bool new_base_list = slot.base_commands == nullptr;
      const auto open_base = (new_base_list
          ? device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                       IID_PPV_ARGS(&slot.base_commands))
          : slot.base_commands->Reset(slot.allocator.Get(), nullptr));
      if (FAILED(open_base)) {
        slot.base_commands.Reset();
        return failed_submission(open_base, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
      }
      if (new_base_list) MarkCameraNeutralCommandsDx12(slot.base_commands.Get());
      record_base(slot.base_commands.Get());
      observe(slot.base_commands.Get());
      if (const auto close_base = slot.base_commands->Close(); FAILED(close_base)) {
        slot.base_commands.Reset();
        return failed_submission(close_base, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
      }
    }
    ID3D12CommandList* lists[]{slot.commands.Get()};
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto submit_start = (timing_this_list || (split_guides && xefg_stage_timing::Enabled())
                                ? xefg_stage_timing::Qpc() : 0);
#endif
    queue_->ExecuteCommandLists(1, lists);
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto submit_end = (submit_start != 0 ? xefg_stage_timing::Qpc() : 0);
    if (prepared.resources_tagged && submit_start != 0) {
      slot.timing.RecordCpu(submit_start, submit_end);
    }
#endif
    slot.depth_state = depth_state;
    if (split_guides) {
      // OnlyNow has recorded guide reads. Proxy Present still follows the
      // final B copy on this queue, after all application color writes.
      if (const auto base_wait = wait_for_base(); FAILED(base_wait)) {
        return failed_submission(base_wait, XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE);
      }
      ID3D12CommandList* base_lists[]{slot.base_commands.Get()};
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto base_submit = (submit_start != 0 ? xefg_stage_timing::Qpc() : 0);
#endif
      queue_->ExecuteCommandLists(1, base_lists);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (base_submit != 0) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGGuidePreprocess", TraceLoggingLevel(5),
            TraceLoggingUInt64(frame.source_epoch, "SourceEpoch"),
            TraceLoggingUInt64(frame.source_sequence, "SourceSequence"),
            TraceLoggingUInt32(frame.present_id, "PresentId"), TraceLoggingBool(prepared.resources_tagged, "Tagged"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue_.Get()), "Queue"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame.guides_fence), "Fence"),
            TraceLoggingUInt64(frame.guides_value, "FenceValue"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(frame.producer_fence), "BaseFence"),
            TraceLoggingUInt64(frame.producer_value, "BaseFenceValue"),
            TraceLoggingUInt64(submit_start, "SubmitQpc"), TraceLoggingUInt64(submit_end, "ReturnQpc"),
            TraceLoggingUInt64(base_submit, "BaseSubmitQpc"), TraceLoggingUInt64(xefg_stage_timing::Qpc(), "BaseReturnQpc"));
      }
#endif
    }
    prepared.completion_result = SignalSlot(index);
    if (FAILED(prepared.completion_result)) {
      reset_history_ = true;
      prepared.Record(SetEnabledLocked(false, &prepared.disable_result));
      return finish(prepared.completion_result, XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (timing_this_list) {
      slot.timing.Submitted(fence_.Get(), slot.fence_value, frame.source_epoch, frame.source_sequence);
    }
    if (prepared.resources_tagged && xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGGuideAccepted", TraceLoggingLevel(5),
          TraceLoggingUInt64(frame.source_epoch, "Epoch"), TraceLoggingUInt64(frame.source_sequence, "Sequence"),
          TraceLoggingUInt64(frame.color_version, "ColorVersion"), TraceLoggingUInt32(frame.present_id, "PresentId"),
          TraceLoggingUInt32(static_cast<uint32_t>(frame.camera_domain), "CameraDomain"),
          TraceLoggingFloat32(frame.constants.jitterOffsetX, "JitterX"),
          TraceLoggingFloat32(frame.constants.jitterOffsetY, "JitterY"),
          TraceLoggingFloat32(frame.constants.motionVectorScaleX, "ScaleX"),
          TraceLoggingFloat32(frame.constants.motionVectorScaleY, "ScaleY"),
          TraceLoggingUInt32(motion_extent.x, "MotionWidth"), TraceLoggingUInt32(motion_extent.y, "MotionHeight"),
          TraceLoggingUInt32(depth_extent.x, "DepthWidth"), TraceLoggingUInt32(depth_extent.y, "DepthHeight"),
          TraceLoggingBool(inverted_depth_, "InvertedDepth"), TraceLoggingBool(prepared.reset_history, "Reset"),
          TraceLoggingBool(frame.nr_edited, "NrEdited"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(context_), "Context"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame.motion.texture), "InputMotion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame.depth.texture), "InputDepth"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(sdk_motion.texture), "TaggedMotion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(sdk_depth.texture), "TaggedDepth"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame.guides_fence), "GuideFence"),
          TraceLoggingUInt64(source_frame.guides_value, "GuideFenceValue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(fence_.Get()), "Fence"),
          TraceLoggingUInt64(slot.fence_value, "FenceValue"));
    }
    if (prepared.resources_tagged && frame.shared_depth_policy && xefg_stage_timing::Enabled()) {
      // Ingress can replace the textures and move their waits to its own fence.
      TraceLoggingWrite(xefg_stage_timing::Provider(), "SharedDepthXeFGTag", TraceLoggingLevel(5),
          TraceLoggingUInt64(frame.source_epoch, "Epoch"), TraceLoggingUInt64(frame.source_sequence, "Sequence"),
          TraceLoggingUInt64(frame.color_version, "ColorVersion"), TraceLoggingUInt32(frame.present_id, "PresentId"),
          TraceLoggingUInt32(static_cast<uint32_t>(*frame.shared_depth_policy), "DepthPolicy"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(context_), "Context"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame.motion.texture), "InputMotion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(sdk_motion.texture), "TaggedMotion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(sdk_depth.texture), "TaggedDepth"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame.guides_fence), "GuideFence"),
          TraceLoggingUInt64(source_frame.guides_value, "GuideFenceValue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source_frame.producer_fence), "BaseFence"),
          TraceLoggingUInt64(source_frame.producer_value, "BaseFenceValue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(fence_.Get()), "Fence"), TraceLoggingUInt64(slot.fence_value, "FenceValue"),
          TraceLoggingBool(prepared.reset_history, "Reset"));
    }
    if (sample_this_list && prepared.resources_tagged) {
      slot.guide_sample.Submitted(slot.fence_value);
    }
#endif
    prepared.first_read_fence = (ingress_queue_ != nullptr ? ingress_fence_.Get() : fence_.Get());
    prepared.first_read_value = (ingress_queue_ != nullptr ? slot.ingress_value : slot.fence_value);
    prepared.base_already_queued = frame.base.texture == target.Get();
    prepared.color_read_submitted = !prepared.base_already_queued;
    if (!prepared.interpolation_enabled) {
      reset_history_ = true;
      if (result < 0 && interpolate) {
        result = prepared.Record(SetEnabledLocked(false, &prepared.disable_result));
      }
    }
    if (result < 0) return finish(E_FAIL, result);
    const auto* const relay = RelayPresenter();
    if (frame.source_sequence != 0 && (presenter != nullptr || direct_controller_ != nullptr
        || (relay != nullptr && relay->RequiresRelaySourceOwnership()))) {
      try {
        prepared.physical = std::make_shared<PhysicalGroup>(frame.source_epoch, frame.source_sequence,
            frame.color_version, frame.present_id, prepared.planned_outputs);
      } catch (const std::bad_alloc&) {
        // A missing observation does not affect the existing writer or lease.
      }
    }
    if (presenter != nullptr) {
      pending_bases_.push_back({.image = slot.ingress_images.front(), .ready_fence = ingress_fence_,
          .ready_value = slot.ingress_value, .source_sequence = frame.source_sequence,
          .color_version = frame.color_version, .physical = prepared.physical});
      // With no composition or subrect, this is the exact B copied to
      // Intel. In 2x the SDK can return that B a full source period late.
      if (separate_streamline_buffers_ && runtime_->image_state == compatibility::State::ENABLED
          && applied == 1 && slot.streamline_inputs->frame.enabled
          && sdk_ui_state_ == XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_DISABLED
          && frame.hudless.texture == nullptr && frame.ui.texture == nullptr
          && frame.base.offset.x == 0 && frame.base.offset.y == 0
          && base_extent.x == source_desc.Width && base_extent.y == source_desc.Height) {
        slot.streamline_inputs->retained_base = pending_bases_.back();
      }
    }
    current_ = prepared;
    current_slot_ = index;
    current_history_ = history;
    prepared_ = true;
    return finish(S_OK, XEFG_SWAPCHAIN_RESULT_SUCCESS);
  }

  HRESULT Present(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, Receipt* receipt) {
    std::unique_lock lock(mutex_);
    if (swapchain_ == nullptr || retiring_) return DXGI_ERROR_INVALID_CALL;
    if (UsesNativeOutput() && !physical_output_->CanPresent(this)) return DXGI_ERROR_INVALID_CALL;
    if ((flags & DXGI_PRESENT_TEST) != 0) {
      return (parameters == nullptr ? swapchain_->Present(interval, flags)
                                    : swapchain_->Present1(interval, flags, parameters));
    }
    if (!prepared_ || resizing_) return DXGI_ERROR_INVALID_CALL;
    auto* relay = RelayPresenter();
    if (relay != nullptr && !relay->RequiresRelaySourceOwnership()) {
      relay = nullptr;
    }
    const sdk_direct::RelaySource relay_source{
        .epoch = current_.source_epoch, .sequence = current_.source_sequence, .present_id = current_.present_id};
    auto* const output_presenter = StagedPresenter();
    auto* presenter = (ingress_queue_ != nullptr ? output_presenter : nullptr);
    const bool staged_multiframe = presenter != nullptr && (max_paced_interpolations_ > 1 || UsesStreamlineOutput());
    const bool retrying = current_.present_result == DXGI_ERROR_WAS_STILL_DRAWING;
    if (retrying) {
      if (interval != retry_interval_ || flags != retry_flags_) return DXGI_ERROR_INVALID_CALL;
      // Nothing confirmed on this attempt can identify callbacks from a
      // second Present of the same source. Keep it pending for the host.
      if (staged_multiframe) {
        if (const auto removed = PhysicalDeviceFailure(presenter->Failure()); FAILED(removed)) {
          current_.present_result = removed;
          prepared_ = false;
        }
        if (receipt != nullptr) *receipt = current_;
        return current_.present_result;
      }
    }
    const bool unconfirmed_retry = retrying && presenter != nullptr && presenter->HasUnconfirmedOutputs();
    current_.present_status_valid = false;
    current_.sdk_present = {};
    current_.present_status_result.reset();
    current_.present_start_marker.reset();
    current_.present_end_marker.reset();
    current_.recoverable_output_failure = false;
    const auto retain_for_handoff = [&] {
      current_.recoverable_output_failure = true;
      current_.present_result = DXGI_ERROR_WAS_STILL_DRAWING;
      retry_interval_ = interval;
      retry_flags_ = flags;
      if (receipt != nullptr) *receipt = current_;
      return current_.present_result;
    };
    if (output_timing_ != nullptr) {
      if (const auto failure = output_timing_->Failure(); FAILED(failure)) {
        if (staged_multiframe && SUCCEEDED(PhysicalDeviceFailure(failure))) {
          return retain_for_handoff();
        }
        // This transaction has not entered the SDK. A prior accepted output
        // remains accepted even when the physical chain later fails.
        current_.present_result = failure;
        prepared_ = false;
        reset_history_ = true;
        if (receipt != nullptr) *receipt = current_;
        return failure;
      }
    }
    if (unfenced_slot_.has_value()) {
      current_.completion_result = SignalSlot(*unfenced_slot_);
      if (FAILED(current_.completion_result)) {
        current_.present_result = current_.completion_result;
        prepared_ = false;
        reset_history_ = true;
        if (receipt != nullptr) *receipt = current_;
        return current_.present_result;
      }
    }
    if (relay != nullptr) {
      const auto& slot = slots_[current_slot_];
      const auto admitted = relay->RegisterRelaySource(relay_source, {
          .image = slot.ingress_images.front(), .ready_fence = ingress_fence_, .ready_value = slot.ingress_value,
          .source_sequence = current_.source_sequence, .interval = interval, .flags = flags,
          .color_version = current_.color_version, .physical = current_.physical}, current_.application);
      if (admitted != S_OK) {
        // S_FALSE means that the original B already reached DXGI even
        // though its application Present has not yet been acknowledged.
        current_.present_result = (admitted == S_FALSE ? S_OK : admitted);
        current_.recoverable_output_failure = admitted == DXGI_ERROR_WAS_STILL_DRAWING;
        if (admitted == S_FALSE) {
          relay->FinishRelaySource(relay_source, S_OK);
        }
        reset_history_ = true;
        prepared_ = current_.recoverable_output_failure;
        retry_interval_ = interval;
        retry_flags_ = flags;
        settings_.ReadPresent(current_);
        if (receipt != nullptr) *receipt = current_;
        return current_.present_result;
      }
    }
    current_.present_id_result = runtime_->xefgSwapChainSetPresentId(context_, current_.present_id);
    current_.Record(*current_.present_id_result);
    if (!current_.PresentIdBound()) {
      const auto disabled = current_.Record(SetEnabledLocked(false, &current_.disable_result));
      current_.interpolation_enabled = false;
      reset_history_ = true;
      if (disabled < 0) {
        current_.recoverable_output_failure = relay != nullptr && SUCCEEDED(device_->GetDeviceRemovedReason());
        current_.present_result = (current_.recoverable_output_failure ? DXGI_ERROR_WAS_STILL_DRAWING : E_FAIL);
        if (relay != nullptr) {
          relay->FinishRelaySource(relay_source, current_.present_result);
        }
        prepared_ = current_.recoverable_output_failure;
        retry_interval_ = interval;
        retry_flags_ = flags;
        settings_.ReadPresent(current_);
        if (receipt != nullptr) *receipt = current_;
        return current_.present_result;
      }
    }
    // These markers bracket Intel's SDK call; the separate Reflex timeline
    // brackets the physical SL Present. A retry cannot replay the interval.
    const bool mark_present = current_.PresentIdBound()
        && (!UsesStreamlineOutput() || (std::exchange(xell_submit_id_, 0u) == current_.present_id
            && runtime_->xellAddMarkerData(latency_, current_.present_id, XELL_RENDERSUBMIT_END) == XELL_RESULT_SUCCESS));
    if (mark_present) {
      current_.present_start_marker = runtime_->xellAddMarkerData(latency_, current_.present_id, XELL_PRESENT_START);
    }
    const auto applied_interpolations = settings_.status.applied_interpolations;
    const bool eligible_count = (staged_multiframe
        ? (applied_interpolations > 1 || (UsesStreamlineOutput() && applied_interpolations == 1))
            && applied_interpolations <= max_paced_interpolations_
            && settings_.status.interpolation_state == SettingState::APPLIED
        : applied_interpolations == 1);
    const bool supported_present = UsesStreamlineOutput() || (UsesNexusSoftwareOutput()
        ? standalone_xefg_output::SoftwareFlipQueue::SupportsMode(interval, flags) : interval == 0);
    const bool can_pace = current_.interpolation_enabled && !current_.reset_history && eligible_count
        && supported_present && settings_.status.xell_minimum_interval_us == 0;
    // A reset or missing guide can become known after admitting a new 2x
    // source. Hand off both bases before an ambiguous B-only proxy call.
    if (!can_pace && applied_interpolations == 1 && staged_multiframe && UsesStreamlineOutput()
        && presenter->HasUnsettledOutputRange()) {
      return retain_for_handoff();
    }
    if (output_timing_ != nullptr) {
      output_timing_->BeginApplication(can_pace, current_.present_id);
    }
    const bool order_generated_copy = dx11_copy_order_enabled_ && can_pace && !retrying && output_presenter != nullptr;
    const auto admitted_before = (order_generated_copy ? output_presenter->AdmittedSequence() : 0);
    if (direct_controller_ != nullptr) {
      const bool bound_source = current_.PresentIdBound();
      direct_controller_->SetEligible(current_.interpolation_enabled && !current_.reset_history && current_.resources_tagged
          && bound_source && applied_interpolations > 1 && settings_.status.xell_minimum_interval_us == 0);
      if (bound_source) {
        direct_controller_->BeginApplicationSource(current_.source_epoch, current_.source_sequence, current_.present_id,
            !current_.interpolation_enabled || current_.reset_history, current_.physical);
      }
    }
    if (relay == nullptr || current_.PresentIdBound()) {
      current_.present_result = (parameters == nullptr ? swapchain_->Present(interval, flags)
                                                       : swapchain_->Present1(interval, flags, parameters));
    } else {
      current_.recoverable_output_failure = true;
      current_.present_result = DXGI_ERROR_WAS_STILL_DRAWING;
    }
    if (direct_controller_ != nullptr) {
      PacingAttempt attempt = PacingAttempt::NOT_ATTEMPTED;
      if (const auto owner = direct_controller_->EndApplicationSource(current_.present_result, &attempt); owner.has_value()) {
        direct_pacing_owner_ = *owner;
      }
      if (attempt != PacingAttempt::NOT_ATTEMPTED) {
        settings_.status.pacing_attempt = attempt;
        settings_.status.pacing_unavailable = direct_controller_->StrictPacingBlock().has_value();
      }
    }
    if (output_timing_ != nullptr) {
      output_timing_->EndApplicationCall();
    }
    if (mark_present) {
      current_.present_end_marker = runtime_->xellAddMarkerData(latency_, current_.present_id, XELL_PRESENT_END);
    }
    if (relay != nullptr) {
      if (FAILED(current_.present_result) && SUCCEEDED(PhysicalDeviceFailure(current_.present_result))
          && (relay->RelayNeedsHandoff()
              || (current_.present_result == DXGI_ERROR_WAS_STILL_DRAWING && (flags & DXGI_PRESENT_DO_NOT_WAIT) == 0))) {
        current_.recoverable_output_failure = true;
        current_.present_result = DXGI_ERROR_WAS_STILL_DRAWING;
      }
      relay->FinishRelaySource(relay_source, current_.present_result);
    }
    if (staged_multiframe && FAILED(current_.present_result) && current_.present_result != DXGI_ERROR_WAS_STILL_DRAWING) {
      const auto failure = presenter->Failure();
      if ((FAILED(failure) || presenter->HasRejectedOutput()) && SUCCEEDED(PhysicalDeviceFailure(failure))
          && SUCCEEDED(PhysicalDeviceFailure(current_.present_result))) {
        current_.recoverable_output_failure = true;
        current_.present_result = DXGI_ERROR_WAS_STILL_DRAWING;
      }
    }
    if (staged_multiframe && current_.present_result == DXGI_ERROR_WAS_STILL_DRAWING
        && (flags & DXGI_PRESENT_DO_NOT_WAIT) == 0) {
      current_.recoverable_output_failure = SUCCEEDED(PhysicalDeviceFailure(presenter->Failure()));
    }
    if (relay == nullptr || current_.PresentIdBound()) {
      current_.present_status_result = runtime_->xefgSwapChainGetLastPresentStatus(context_, &current_.sdk_present);
      current_.Record(*current_.present_status_result);
      current_.present_status_valid = *current_.present_status_result >= 0
          && *current_.present_status_result != XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS;
    }
    if (current_.present_status_valid) {
      current_.Record(current_.sdk_present.frameGenResult);
      if (current_.present_result == S_OK) {
        sdk_enabled_ = current_.sdk_present.isFrameGenEnabled != 0;
      }
    }
    const auto outputs = current_.sdk_present.framesPresented;
    const bool generated_output = current_.GeneratedOutputWasQueued();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      const auto tensor = tensor_adapter_.Stats();
      if (tensor.pipelines != 0) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGTensor", TraceLoggingLevel(5),
            TraceLoggingUInt64(current_.source_epoch, "Epoch"), TraceLoggingUInt64(current_.source_sequence, "Sequence"),
            TraceLoggingUInt32(current_.present_id, "PresentId"), TraceLoggingUInt64(tensor.pipelines, "Pipelines"),
            TraceLoggingUInt64(tensor.matched, "Matched"), TraceLoggingUInt64(tensor.dispatches, "Dispatches"),
            TraceLoggingUInt64(tensor.launches, "Launches"), TraceLoggingUInt64(tensor.fallbacks, "Fallbacks"),
            TraceLoggingUInt64(tensor.submitted_launches, "SubmittedLaunches"),
            TraceLoggingInt32(tensor.driver_result, "DriverResult"));
      }
    }
    if (relay != nullptr && xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGRelayStatus", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(relay), "Receiver"),
          TraceLoggingUInt64(current_.source_epoch, "Epoch"), TraceLoggingUInt64(current_.source_sequence, "Sequence"),
          TraceLoggingUInt64(current_.application.buffer_generation, "Generation"),
          TraceLoggingUInt64(current_.application.application_attempt, "Attempt"),
          TraceLoggingUInt32(current_.present_id, "PresentId"), TraceLoggingBool(current_.resources_tagged, "Tagged"),
          TraceLoggingBool(current_.present_status_valid, "StatusValid"),
          TraceLoggingInt32(current_.present_status_result.value_or(XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS), "StatusResult"),
          TraceLoggingBool(current_.sdk_present.isFrameGenEnabled != 0, "Enabled"),
          TraceLoggingInt32(current_.sdk_present.frameGenResult, "GenerationResult"),
          TraceLoggingUInt32(applied_interpolations, "Applied"), TraceLoggingUInt32(outputs, "Outputs"),
          TraceLoggingInt32(current_.present_result, "Result"));
    }
#endif
    if (RelayPresenter() != nullptr) {
      relay_outputs_.Observe(current_, applied_interpolations);
    }
    const bool full_staged_group = generated_output && outputs == applied_interpolations + 1;
    if (output_timing_ != nullptr) {
      output_timing_->EndApplication(
          staged_multiframe ? can_pace && full_staged_group : generated_output && outputs == 2);
    }
    if (current_.present_result != DXGI_ERROR_WAS_STILL_DRAWING
        && (current_.present_result != S_OK || !current_.present_status_valid || sdk_enabled_ != true)) {
      sdk_ui_state_.reset();
    }
    // Intel appends interpolation work inside Present. Keep the slot and
    // proxy buffer alive through a later point on its initialization queue.
    current_.completion_result = SignalSlot(current_slot_);
    if (FAILED(current_.completion_result)) {
      current_.Record(XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
    } else if (order_generated_copy && current_.present_result == S_OK && generated_output && outputs == 2) {
      // The Bridge queue has finished accepting the current source.
      auto* const bridge = (ingress_queue_ != nullptr ? ingress_queue_.Get() : queue_.Get());
      output_presenter->OrderCopyBeforeNextSource(bridge, current_.present_id, admitted_before);
    }
    if (current_.present_result == S_OK && current_.base_already_queued) {
      current_.color_read_submitted = true;
    }
    if (current_.present_result == S_OK) {
      if (!accepted_history_.has_value() || !current_history_.SameScene(*accepted_history_)) {
        accepted_history_ = current_history_;
      }
      const auto interpolation = current_.sdk_present.frameGenResult;
      reset_history_ = !(current_.interpolation_enabled && current_.resources_tagged && current_.PresentIdBound()
          && current_.present_status_valid && current_.sdk_present.isFrameGenEnabled != 0
          && (interpolation == XEFG_SWAPCHAIN_RESULT_SUCCESS || interpolation == XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES
              || (current_.reset_history && interpolation == XEFG_SWAPCHAIN_RESULT_WARNING_RESOURCE_SIZES_MISMATCH)));
    } else if (current_.present_result != DXGI_ERROR_WAS_STILL_DRAWING) {
      reset_history_ = true;
    }
    settings_.ReadPresent(current_);
    using standalone_xefg_output::BaseDelivery;
    if (!pending_bases_.empty() && pending_bases_.back().delivery == BaseDelivery::PREPARING) {
      if (current_.present_result == S_OK) {
        auto& base = pending_bases_.back();
        base.interval = interval;
        base.flags = flags;
        const auto final_sequence = expected_staged_outputs_ + outputs;
        const auto& version = runtime_->fg_version;
        const bool known_final_base = staged_multiframe || outputs == 1
            || (outputs == 2 && version.major == 1 && version.minor == 3 && version.patch == 1);
        bool confirmed = false;
        if (!unconfirmed_retry && current_.present_status_valid && outputs != 0) {
          if (staged_multiframe) {
            // For the locked runtime a full group is I…B, including when the
            // B callback arrives after the proxy Present. Keep its ingress B
            // until the physical writer has accepted that final sequence.
            if (outputs == 1 || full_staged_group) {
              std::shared_ptr<streamline::Inputs> inputs;
              if (UsesStreamlineOutput()) {
                inputs = slots_[current_slot_].streamline_inputs;
                inputs->frame.enabled &= can_pace && full_staged_group;
                if (!inputs->frame.enabled || (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
                  inputs->retained_base = {};
                } else if (inputs->retained_base.image) {
                  inputs->retained_base.interval = interval;
                  inputs->retained_base.flags = flags;
                }
                output_timing_->streamline->BeginFrame(current_.source_epoch, current_.source_sequence, false);
              }
              confirmed = presenter->ConfirmOutputs(final_sequence, outputs,
                  (can_pace && full_staged_group ? current_.present_id : 0), &base, std::move(inputs));
            }
          } else {
            const UINT legacy_pair = known_final_base && generated_output && outputs == 2 ? 2u : 0u;
            confirmed = presenter->ConfirmOutputs(final_sequence, legacy_pair, 0, known_final_base ? &base : nullptr);
          }
        }
        if (confirmed) {
          if (can_pace && full_staged_group && UsesStreamlineOutput() && SUCCEEDED(current_.completion_result)
              && slots_[current_slot_].streamline_inputs->frame.enabled) {
            slots_[current_slot_].input_motion.Accept();
          }
          expected_staged_outputs_ = final_sequence;
          if (known_final_base) {
            base.delivery = BaseDelivery::SDK;
          } else {
            pending_bases_.pop_back();
          }
        } else {
          // None of this source's staged outputs could have reached DXGI.
          // Its accepted B belongs to the host even if the SDK calls back later.
          base.delivery = BaseDelivery::HOST;
          staged_outputs_indeterminate_ = true;
          current_.reset_history = true;
        }
      } else if (current_.present_result != DXGI_ERROR_WAS_STILL_DRAWING) {
        pending_bases_.pop_back();
        staged_outputs_indeterminate_ = presenter->HasUnconfirmedOutputs();
      }
    }
    prepared_ = current_.present_result == DXGI_ERROR_WAS_STILL_DRAWING;
    retry_interval_ = interval;
    retry_flags_ = flags;
    if (UsesStreamlineOutput() && current_.present_result == S_OK && current_.source_epoch != 0
        && current_.source_sequence != 0 && current_.source_sequence != UINT64_MAX) {
      // The game's Present return is our last boundary before the next
      // input sample. The asynchronous display worker only claims matching tokens.
      output_timing_->streamline->BeginFrame(current_.source_epoch, current_.source_sequence + 1);
      const uint32_t next_id = current_.present_id + 1;
      if (next_id != 0 && runtime_->xellAddMarkerData(latency_, next_id, XELL_SIMULATION_START) == XELL_RESULT_SUCCESS) {
        xell_simulation_id_ = next_id;
      }
    }
    if (receipt != nullptr) *receipt = current_;
    return current_.present_result;
  }

  xefg_swapchain_result_t CancelPending() {
    std::unique_lock lock(mutex_);
    if (context_ == nullptr || retiring_) return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    if (!prepared_) return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    if (StagedPresenter() != nullptr && ingress_queue_ != nullptr && current_.present_result == DXGI_ERROR_WAS_STILL_DRAWING) {
      staged_outputs_indeterminate_ = true;
    }
    if (RelayPresenter() != nullptr && current_.present_result == DXGI_ERROR_WAS_STILL_DRAWING) {
      auto* relay = RelayPresenter();
      if (relay->RequiresRelaySourceOwnership()) {
        relay->FinishRelaySource({.epoch = current_.source_epoch, .sequence = current_.source_sequence,
                                  .present_id = current_.present_id}, DXGI_ERROR_INVALID_CALL);
      } else {
        relay_outputs_.ObserveUnconfirmed(false, settings_.status.applied_interpolations + 1);
      }
    }
    prepared_ = false;
    reset_history_ = true;
    settings_.ClearPresent();
    return SetEnabledLocked(false);
  }

  // Call before the frontend releases its backbuffers and invokes the SDK
  // proxy's ResizeBuffers/ResizeBuffers1; EndResize also handles a failed resize.
  xefg_swapchain_result_t BeginResize(HRESULT* failure = nullptr) {
    std::unique_lock lock(mutex_);
    if (failure != nullptr) *failure = DXGI_ERROR_INVALID_CALL;
    if (context_ == nullptr || retiring_) return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    if (direct_controller_ != nullptr) {
      direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
      if (!sdk_direct::Unpublish(direct_controller_)) {
        // Keep the unchanged SDK proxy, source and slots usable by Present.
        // The retiring controller forwards those calls to the original SDK.
        if (failure != nullptr) *failure = DXGI_ERROR_WAS_STILL_DRAWING;
        return XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
      }
      direct_controller_.reset();
    }
    prepared_ = false;
    reset_history_ = true;
    settings_.ClearPresent();
    sdk_ui_state_.reset();
    const auto result = SetEnabledLocked(false);
    if (result < 0) {
      if (failure != nullptr) *failure = E_FAIL;
      return result;
    }
    if (const auto drain = Drain(); FAILED(drain)) {
      if (failure != nullptr) *failure = drain;
      return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    slots_.clear();
    resizing_ = true;
    resize_color_requested_ = false;
    if (failure != nullptr) *failure = S_OK;
    return result;
  }

  HRESULT ResizeNativeBuffers(standalone_xefg_output::SwapChain* host, UINT count, UINT width, UINT height,
                              DXGI_FORMAT format, UINT flags) noexcept {
    std::unique_lock lock(mutex_);
    if (!resizing_ || !UsesNativeOutput() || retiring_ || host == nullptr
        || !SupportsResizeBufferCount(swapchain_.Get(), count)) return DXGI_ERROR_INVALID_CALL;
    return host->ResizeForSdk(swapchain_.Get(), this, count, width, height, format, flags);
  }

  HRESULT SetNativeColorSpace(DXGI_COLOR_SPACE_TYPE space) noexcept {
    std::unique_lock lock(mutex_);
    if (!UsesNativeOutput() || retiring_ || output_retiring_) return DXGI_ERROR_INVALID_CALL;
    resize_color_requested_ = resizing_;
    if (managed_dx11_bridge_) {
      // Writer transfer also owns this Window lock. Let the relay itself
      // serialize output control with callbacks in its normal lock order.
      if (!physical_output_->CanPresent(this)) return DXGI_ERROR_INVALID_CALL;
      return swapchain_->SetColorSpace1(space);
    }
    return physical_output_->SetColorSpaceForWriter(swapchain_.Get(), this, space);
  }

  xefg_swapchain_result_t EndResize(DXGI_COLOR_SPACE_TYPE color_space, bool& base_ready) {
    std::unique_lock lock(mutex_);
    base_ready = false;
    if (swapchain_ == nullptr || context_ == nullptr || retiring_ || (!resizing_ && generation_available_)) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    }
    if (resizing_) {
      DXGI_SWAP_CHAIN_DESC1 description{};
      UINT support = 0;
      if (FAILED(swapchain_->GetDesc1(&description))) return XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE;
      // ResizeBuffers may reset the DXGI color space. A color-only operation
      // already called the SDK proxy and retains the prior color on failure.
      if (!resize_color_requested_
          && (FAILED(swapchain_->CheckColorSpaceSupport(color_space, &support))
              || (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0
              || FAILED(swapchain_->SetColorSpace1(color_space)))) return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
      if (FAILED(CreateSlots(description.BufferCount))) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    const auto result = runtime_->xefgSwapChainD3D12GetProperties(context_, nullptr, 0, 0, DXGI_FORMAT_UNKNOWN, &properties_);
    // A valid buffer layout and color space still allow B if the SDK's
    // optional interpolation configuration cannot be queried after Resize.
    base_ready = SUCCEEDED(device_->GetDeviceRemovedReason());
    if (!base_ready) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    generation_available_ = result >= 0;
    if (resizing_ && UsesNativeOutput()) {
      physical_output_->color_space.store(color_space, std::memory_order_release);
      output_retiring_ = !generation_available_ || !BindNativeController(native_window_);
      generation_available_ = !output_retiring_;
    }
    resizing_ = false;
    if (output_retiring_) return XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED;
    return result;
  }

  xefg_swapchain_result_t Disable() {
    std::unique_lock lock(mutex_);
    if (context_ == nullptr || retiring_) return XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED;
    reset_history_ = true;
    settings_.ClearPresent();
    return SetEnabledLocked(false);
  }

  // Intel terminates the FG handle even when the proxy has outstanding
  // references. Keep XeLL and both modules alive until DXGI releases our
  // private interface from the proxy's lifetime.
  xefg_swapchain_result_t Close() {
    std::unique_lock lock(mutex_);
    return CloseLocked();
  }

 private:
  xefg_swapchain_result_t CloseLocked() {
    retiring_ = true;
    relay_outputs_.ResetOwner();
    if (auto* relay = RelayPresenter(); relay != nullptr && relay->RequiresRelaySourceOwnership()) {
      relay->StopReceivingOutputs();
    }
    if (output_timing_ != nullptr) output_timing_->Suspend();
    if (auto* presenter = StagedPresenter(); presenter != nullptr
        && (ingress_queue_ != nullptr || UsesNexusSoftwareOutput() || presenter->HasCopyOrderWait())) {
      presenter->StopReceivingOutputs();
      const auto retirement = presenter->PollSoftwareRetirement();
      if (retirement != S_OK && SUCCEEDED(device_->GetDeviceRemovedReason())) {
        return (retirement == DXGI_ERROR_WAS_STILL_DRAWING ? XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS
                                                          : XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE);
      }
    }
    prepared_ = false;
    if (UsesNativeOutput()) {
      direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
      if (direct_controller_ != nullptr && !direct_controller_->Quiesce()) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
      }
      if (RelayPresenter() == nullptr) {
        auto submission = physical_output_->LockSubmission();
        physical_output_->ChangeWriter(this, nullptr);
      }
    }
    const auto drain = Drain();
    if (FAILED(drain) && SUCCEEDED(device_->GetDeviceRemovedReason())) {
      return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
    }
    slots_.clear();
    pending_bases_.clear();
    unfenced_slot_.reset();
    // InitializeWindow can retry on this same Window after a direct-output
    // refusal. The depth/dilation pipeline belongs to the retired device.
    depth_rebase_ = {};
    depth_rebase_available_ = false;
    swapchain_.Reset();
    bool destroy_deferred = false;
    if (context_ != nullptr) {
      const auto result = runtime_->xefgSwapChainDestroy(context_);
      if (result == XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE) {
        destroy_deferred = true;
        proxy_retirement_pending_ = true;
      } else if (result < 0) {
        return result;
      }
      context_ = nullptr;
    }
    if (direct_controller_ != nullptr) {
      if (!sdk_direct::Unpublish(direct_controller_)) return XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS;
      direct_controller_.reset();
    }
    if (proxy_retirement_pending_) {
      // The controller was borrowing this receiver. Drop our last reference
      // after unpublishing so the SDK proxy can end the receiver's lifetime.
      relay_presenter_.Reset();
      if (destroy_deferred || proxy_released_ == nullptr || !proxy_released_->load(std::memory_order_acquire)) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE;
      }
      proxy_retirement_pending_ = false;
    }
    if (latency_ != nullptr) {
      const auto result = runtime_->xellDestroyContext(latency_);
      if (result != XELL_RESULT_SUCCESS) return XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
      latency_ = nullptr;
      xell_simulation_id_ = xell_submit_id_ = 0;
    }
    tensor_adapter_.Reset();
    fence_.Reset();
    ingress_fence_.Reset();
    ingress_queue_.Reset();
    ingress_submitted_ = 0;
    queue_.Reset();
    device_.Reset();
    queue_device_identity_ = nullptr;
    device_identity_ = nullptr;
    if (event_ != nullptr) CloseHandle(event_);
    event_ = nullptr;
    proxy_released_.reset();
    output_timing_.reset();
    native_window_ = nullptr;
    // The owned receiver keeps its writer and GPU storage alive until SDK
    // destruction and any deferred proxy release have both completed.
    if (auto* relay = RelayPresenter(); relay != nullptr) relay->StopReceivingOutputs();
    relay_presenter_.Reset();
    direct_factory_.Reset();
    relay_timing_.reset();
    physical_output_.reset();
    runtime_.reset();
    return XEFG_SWAPCHAIN_RESULT_SUCCESS;
  }

  standalone_xefg_output::SwapChain* RelayPresenter() const noexcept {
    return relay_presenter_.Get();
  }

  bool BindNativeController(HWND window) noexcept {
    try {
      auto controller = std::make_shared<sdk_direct::Controller>(reinterpret_cast<uintptr_t>(runtime_->frame_generation));
      auto* const relay = RelayPresenter();
      auto* const display = (relay == nullptr ? nullptr : physical_output_->DisplayQueue());
      if (!controller->Bind(context_, window, physical_output_->Chain(), direct_factory_->NativeProducer(), relay, display, managed_dx11_bridge_)
          || !sdk_direct::Publish(controller)) return false;
      controller->SetPacingMode(settings_.status.requested.pacing_mode, settings_.status.requested.interpolations);
      direct_controller_ = std::move(controller);
      settings_.status.pacing_unavailable = false;
      settings_.status.pacing_attempt = PacingAttempt::NOT_ATTEMPTED;
      return true;
    } catch (const std::bad_alloc&) {
      return false;
    } catch (const std::system_error&) {
      return false;
    }
  }

  HRESULT PhysicalDeviceFailure(HRESULT result) const noexcept {
    switch (result) {
      case DXGI_ERROR_DEVICE_HUNG:
      case DXGI_ERROR_DEVICE_REMOVED:
      case DXGI_ERROR_DEVICE_RESET:
      case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
        return result;
      default:
        return device_->GetDeviceRemovedReason();
    }
  }

  HRESULT SealIngress() noexcept {
    if (ingress_unfenced_ == nullptr) return S_OK;
    const auto next = ingress_submitted_ + 1;
    const auto result = ingress_queue_->Signal(ingress_fence_.Get(), next);
    if (SUCCEEDED(result)) {
      ingress_submitted_ = next;
      ingress_unfenced_->ingress_value = next;
      ingress_unfenced_ = nullptr;
    }
    return result;
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  struct IngressSnapshotTiming {
    uint64_t begin_qpc = 0;
    uint64_t allocator_ready_qpc = 0;
    uint64_t resources_ready_qpc = 0;
    uint64_t allocation_ticks = 0;
    uint32_t allocated_mask = 0;
    bool retained_base = false;
  };
#endif

  // Snapshot on the application's queue. The old FG queue owns only these
  // copies, so its retirement cannot extend the application's color/guide reads.
  HRESULT SnapshotInputs(Slot& slot, Frame* frame, bool interpolation_eligible
#if defined(NR_NEXUS_DEV_CONTROL)
                         , IngressSnapshotTiming* timing
#endif
  ) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (timing != nullptr) {
      timing->begin_qpc = xefg_stage_timing::Qpc();
    }
#endif
    if (const auto result = SealIngress(); FAILED(result)) return result;
    if (!interpolation_eligible) {
      // A base-only source still needs its own color fence, but does not read the guides.
      frame->motion = {};
      frame->depth = {};
      frame->hudless = {};
      frame->ui = {};
      frame->guides_fence = nullptr;
      frame->guides_value = 0;
    }
    if (slot.ingress_allocator == nullptr) {
      const auto result = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                           IID_PPV_ARGS(&slot.ingress_allocator));
      if (FAILED(result)) return result;
    }
    if (const auto result = slot.ingress_allocator->Reset(); FAILED(result)) return result;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (timing != nullptr) {
      timing->allocator_ready_qpc = xefg_stage_timing::Qpc();
    }
#endif
    const bool split_guides = frame->early_guides != nullptr;
    const std::array resources{&frame->base, split_guides ? nullptr : &frame->motion,
                               split_guides ? nullptr : &frame->depth, &frame->hudless, &frame->ui};
    for (size_t index = 0; index < resources.size(); ++index) {
      if (resources[index] == nullptr) continue;
      const auto& input = *resources[index];
      if (input.texture == nullptr) continue;
      if (!SameDevice(input.texture)) return E_INVALIDARG;
      auto desc = input.texture->GetDesc();
      auto& image = slot.ingress_images[index];
      if (index == 0) {
        desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        auto* const relay = RelayPresenter();
        if (image != nullptr && ((relay != nullptr && relay->RetainsRelayBase(image.Get()))
            || std::any_of(pending_bases_.begin(), pending_bases_.end(), [&](const auto& base) {
                 return base.image == image;
               }))) {
#if defined(NR_NEXUS_DEV_CONTROL)
          if (timing != nullptr) {
            timing->retained_base = true;
          }
#endif
          image.Reset();
        }
      }
      if (image != nullptr) {
        const auto old = image->GetDesc();
        if (old.Dimension != desc.Dimension || old.Width != desc.Width || old.Height != desc.Height
            || old.DepthOrArraySize != desc.DepthOrArraySize || old.MipLevels != desc.MipLevels
            || old.Format != desc.Format || old.SampleDesc.Count != desc.SampleDesc.Count
            || old.SampleDesc.Quality != desc.SampleDesc.Quality || old.Layout != desc.Layout || old.Flags != desc.Flags) {
          image.Reset();
        }
      }
      if (image == nullptr) {
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
#if defined(NR_NEXUS_DEV_CONTROL)
        const auto allocation_start = (timing != nullptr ? xefg_stage_timing::Qpc() : 0);
#endif
        const auto result = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&image));
#if defined(NR_NEXUS_DEV_CONTROL)
        if (timing != nullptr) {
          timing->allocation_ticks += xefg_stage_timing::Qpc() - allocation_start;
          if (SUCCEEDED(result)) {
            timing->allocated_mask |= 1u << index;
          }
        }
#endif
        if (FAILED(result)) return result;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (timing != nullptr) {
      timing->resources_ready_qpc = xefg_stage_timing::Qpc();
    }
#endif
    const auto wait_source = [&](ID3D12Fence* fence, uint64_t value) noexcept {
      if (fence == nullptr || value == 0) return (fence == nullptr && value == 0 ? S_OK : E_INVALIDARG);
      const auto result = ingress_queue_->Wait(fence, value);
      if (SUCCEEDED(result)) {
        slot.producer_fences.emplace_back(ComPtr<ID3D12Fence>{fence}, value);
        ingress_unfenced_ = &slot;
      }
      return result;
    };
    if (const auto result = wait_source(frame->producer_fence, frame->producer_value); FAILED(result)) return result;
    if (!split_guides) {
      if (const auto result = wait_source(frame->guides_fence, frame->guides_value); FAILED(result)) return result;
    }
    for (const auto* input : resources) {
      if (input == nullptr || input->texture == nullptr) continue;
      if (const auto result = wait_source(input->producer_fence, input->producer_value); FAILED(result)) return result;
    }
    const bool new_list = slot.ingress_commands == nullptr;
    const auto open = (new_list
        ? device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.ingress_allocator.Get(), nullptr,
                                     IID_PPV_ARGS(&slot.ingress_commands))
        : slot.ingress_commands->Reset(slot.ingress_allocator.Get(), nullptr));
    if (FAILED(open)) return open;
    if (new_list) MarkCameraNeutralCommandsDx12(slot.ingress_commands.Get());
    auto* commands = slot.ingress_commands.Get();
    for (size_t index = 0; index < resources.size(); ++index) {
      if (resources[index] == nullptr) continue;
      auto& input = *resources[index];
      if (input.texture == nullptr) continue;
      auto* image = slot.ingress_images[index].Get();
      slot.inputs.emplace_back(input.texture);
      Transition(commands, input.texture, input.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      Transition(commands, image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      commands->CopyResource(image, input.texture);
      Transition(commands, image, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      Transition(commands, input.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, input.state);
      input.texture = image;
      input.state = D3D12_RESOURCE_STATE_COMMON;
      input.producer_fence = nullptr;
      input.producer_value = 0;
    }
    // Early guides can already describe a different turn. Compare the B
    // snapshots on their writer queue, ordered before any slot reuse.
    if (interpolation_eligible && UsesStreamlineOutput() && current_slot_ < slots_.size()
        && current_.source_epoch == frame->source_epoch && current_.source_sequence + 1 == frame->source_sequence) {
      const auto& prior = slots_[current_slot_];
      const auto& color = prior.ingress_images.front();
      if (prior.input_motion.Accepted()
          && slot.input_motion.RecordColor(output_timing_->streamline->host, device_.Get(), commands, *frame, color.Get())) {
        slot.inputs.emplace_back(color);
      }
    }
    if (const auto result = commands->Close(); FAILED(result)) {
      slot.ingress_commands.Reset();
      return result;
    }
    ID3D12CommandList* work[]{commands};
    ingress_queue_->ExecuteCommandLists(1, work);
    ingress_unfenced_ = &slot;
    const auto signal = SealIngress();
    if (FAILED(signal)) return signal;
    frame->producer_fence = ingress_fence_.Get();
    frame->producer_value = ingress_submitted_;
    if (split_guides) {
      const auto& guides = *frame->early_guides;
      frame->motion.texture = guides.images[0].Get();
      frame->motion.state = D3D12_RESOURCE_STATE_COMMON;
      frame->motion.producer_fence = nullptr;
      frame->motion.producer_value = 0;
      frame->depth.texture = guides.images[1].Get();
      frame->depth.state = D3D12_RESOURCE_STATE_COMMON;
      frame->depth.producer_fence = nullptr;
      frame->depth.producer_value = 0;
    } else {
      frame->guides_fence = nullptr;
      frame->guides_value = 0;
    }
    return S_OK;
  }

  xefg_swapchain_result_t SetEnabledLocked(bool enable, std::optional<xefg_swapchain_result_t>* call = nullptr) {
    if (!enable && output_timing_ != nullptr) output_timing_->Suspend();
    if (!enable && UsesNativeOutput()) {
      direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
      relay_outputs_.ResetOwner();
      if (direct_controller_ != nullptr) direct_controller_->SetEligible(false);
    }
    if (sdk_enabled_ == enable) return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    // Keep UI-state proof within the current enabled cadence of this context.
    sdk_ui_state_.reset();
    const auto result = runtime_->xefgSwapChainSetEnabled(context_, enable ? 1u : 0u);
    if (call != nullptr) *call = result;
    if (result >= 0) {
      sdk_enabled_ = enable;
    } else {
      sdk_enabled_.reset();
    }
    return result;
  }

  void ApplySettingsLocked(const Settings& requested) {
    settings_.status.requested.output_fps = requested.output_fps;
    if (ResolvePacingAdmission(requested.pacing_mode, requested.interpolations) == PacingAdmission::UNSUPPORTED) {
      settings_.status.requested = requested;
      settings_.status.interpolation_state = SettingState::UNSUPPORTED;
      settings_.status.interpolation_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
      settings_.status.pacing_unavailable = true;
      settings_.ClearPresent();
      return;
    }
    const auto applied = settings_.status.applied_interpolations;
    const bool between_frames = !prepared_ && !resizing_ && !retiring_;
    if (between_frames && (settings_.status.requested.interpolations != requested.interpolations
        || settings_.status.requested.pacing_mode != requested.pacing_mode)) {
      relay_outputs_.ResetOwner();
    }
    const bool mode_changed = settings_.status.requested.pacing_mode != requested.pacing_mode;
    auto* const receiver = (settings_.status.managed_receiver_interpolations != 0 ? StagedPresenter() : nullptr);
    // Prior callbacks must already own snapshots before their SDK count can
    // change. Their copies and B acknowledgements remain ordered on this writer.
    const bool between_output_groups = applied == requested.interpolations || receiver == nullptr
        || !receiver->HasUnsettledOutputRange();
    settings_.ApplyInterpolation(*runtime_, context_, requested.interpolations, between_frames && between_output_groups);
    if (between_frames) {
      settings_.status.requested.pacing_mode = requested.pacing_mode;
      const bool controller_changed = direct_controller_ != nullptr
          && direct_controller_->SetPacingMode(requested.pacing_mode, settings_.status.applied_interpolations);
      if (mode_changed || controller_changed || settings_.status.applied_interpolations != applied) {
        settings_.status.pacing_unavailable = false;
        settings_.status.pacing_attempt = PacingAttempt::NOT_ATTEMPTED;
        direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
      }
    }
    const auto legacy_interval = (requested.output_fps == 0 ? requested.xell_minimum_interval_us : 0u);
    settings_.ApplyXeLL(*runtime_, latency_, legacy_interval, between_frames,
                        quiesce_xell_gpu_, xell_context_);
    if (settings_.status.applied_interpolations != applied) {
      reset_history_ = true;
      if (output_timing_ != nullptr) output_timing_->Suspend();
    }
    if (settings_.status.interpolation_requires_recreate) {
      sdk_enabled_.reset();
    }
  }

  bool SeparateProxyBuffers(standalone_xefg_output::SwapChain* presenter) const noexcept {
    DXGI_SWAP_CHAIN_DESC1 description{};
    std::array<const void*, DXGI_MAX_SWAP_CHAIN_BUFFERS> colors{};
    if (!presenter || FAILED(swapchain_->GetDesc1(&description)) || description.BufferCount != slots_.size()
        || slots_.empty() || slots_.size() > colors.size()) return false;
    for (UINT i = 0; i < slots_.size(); ++i) {
      ComPtr<ID3D12Resource> color;
      if (FAILED(swapchain_->GetBuffer(i, IID_PPV_ARGS(&color))) || !SameDevice(color.Get())) return false;
      colors[i] = CanonicalDeviceIdentity(color.Get(), device_identity_);
      if (!colors[i]) return false;
    }
    return presenter->SeparateBuffers(std::span(colors).first(slots_.size()), device_identity_);
  }

  bool SameDevice(ID3D12Resource* resource) const {
    if (resource == nullptr) return false;
    ComPtr<ID3D12Device> device;
    return SUCCEEDED(resource->GetDevice(IID_PPV_ARGS(&device))) && queue_device_identity_ != nullptr
           && CanonicalDeviceIdentity(device.Get(), device_identity_) == queue_device_identity_;
  }

  HRESULT CreateSlots(UINT count) {
    if (count == 0) return E_INVALIDARG;
    try {
      std::vector<Slot> slots(count);
      for (auto& slot : slots) {
        // Reserve all retained references before any command list can be open.
        slot.inputs.reserve(16);
        slot.producer_fences.reserve(10);
        const auto result = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator));
        if (FAILED(result)) return result;
      }
      slots_ = std::move(slots);
      // A resize rebuilds both the proxy's slots and this identity proof.
      // No per-frame GetBuffer calls or retained swap-chain references.
      separate_streamline_buffers_ = UsesStreamlineOutput() && SeparateProxyBuffers(StagedPresenter());
    } catch (const std::bad_alloc&) {
      return E_OUTOFMEMORY;
    }
    return S_OK;
  }

  HRESULT SignalSlot(UINT index) {
    unfenced_slot_ = index;
    const auto value = submitted_ + 1;
    const auto signal = queue_->Signal(fence_.Get(), value);
    if (SUCCEEDED(signal)) {
      submitted_ = value;
      slots_[index].fence_value = value;
      unfenced_slot_.reset();
    }
    return signal;
  }

  HRESULT Drain() {
    if (ingress_queue_ != nullptr) {
      if (const auto signal = SealIngress(); FAILED(signal)) return signal;
      if (ingress_submitted_ != 0 && ingress_fence_->GetCompletedValue() < ingress_submitted_) {
        const auto result = ingress_fence_->SetEventOnCompletion(ingress_submitted_, nullptr);
        if (FAILED(result)) return result;
      }
    }
    if (unfenced_slot_.has_value()) {
      const auto signal = SignalSlot(*unfenced_slot_);
      if (FAILED(signal)) return signal;
    }
    const auto wait = Wait(submitted_, false);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (SUCCEEDED(wait)) {
      for (auto& slot : slots_) {
        slot.guide_sample.Collect(queue_.Get(), fence_.Get());
      }
    }
#endif
    return wait;
  }

  HRESULT Wait(uint64_t value, bool do_not_wait) {
    if (fence_ == nullptr) return S_OK;
    auto completed = fence_->GetCompletedValue();
    if (completed != UINT64_MAX && completed < value) {
      if (do_not_wait) return DXGI_ERROR_WAS_STILL_DRAWING;
      if (auto* presenter = StagedPresenter(); dx11_copy_order_enabled_ && presenter != nullptr) {
        presenter->BypassCopyOrderForDrain();
      }
      const auto result = fence_->SetEventOnCompletion(value, event_);
      if (FAILED(result)) return result;
      const auto wait = WaitForSingleObject(event_, INFINITE);
      if (wait != WAIT_OBJECT_0) return (wait == WAIT_FAILED ? HRESULT_FROM_WIN32(GetLastError()) : E_FAIL);
      completed = fence_->GetCompletedValue();
    }
    if (completed == UINT64_MAX) {
      const auto removed = device_->GetDeviceRemovedReason();
      return (FAILED(removed) ? removed : DXGI_ERROR_DEVICE_REMOVED);
    }
    return (completed >= value ? S_OK : E_FAIL);
  }

  void PublishDx11CopyOrderControl() noexcept {
    const XeFGDx11CopyOrderControl control{
        .context = this,
        .enable = +[](void* context) noexcept {
          auto& self = *static_cast<Window*>(context);
          std::unique_lock lock(self.mutex_);
          self.dx11_copy_order_enabled_ = !self.retiring_;
        },
        .before_drain = +[](void* context) noexcept {
          auto& self = *static_cast<Window*>(context);
          std::unique_lock lock(self.mutex_);
          if (auto* presenter = self.StagedPresenter(); presenter != nullptr) {
            presenter->BypassCopyOrderForDrain();
          }
        },
    };
    static_cast<void>(swapchain_->SetPrivateData(XEFG_DX11_COPY_ORDER_CONTROL, sizeof(control), &control));
  }

  mutable std::shared_mutex mutex_;
  bool dx11_copy_order_enabled_ = false;
  bool managed_dx11_bridge_ = false;
  std::shared_ptr<Runtime> runtime_;
  tensor::Adapter tensor_adapter_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12CommandQueue> ingress_queue_;
  ComPtr<ID3D12Fence> ingress_fence_;
  uint64_t ingress_submitted_ = 0;
  Slot* ingress_unfenced_ = nullptr;
  uint64_t expected_staged_outputs_ = 0;
  std::deque<standalone_xefg_output::BaseFrame> pending_bases_;
  UINT max_paced_interpolations_ = 1;
  bool staged_outputs_indeterminate_ = false;
  bool output_retiring_ = false;
  ComPtr<IDXGISwapChain4> swapchain_;
  std::shared_ptr<standalone_xefg_output::Timing> output_timing_;
  std::shared_ptr<standalone_xefg_output::PhysicalOutput> physical_output_;
  std::shared_ptr<standalone_xefg_output::Timing> relay_timing_;
  ComPtr<standalone_xefg_output::SwapChain> relay_presenter_;
  RelayOutputProgress relay_outputs_;
  ComPtr<standalone_xefg_output::Factory> direct_factory_;
  std::shared_ptr<sdk_direct::Controller> direct_controller_;
  HWND native_window_ = nullptr;
  PacingOwner direct_pacing_owner_ = PacingOwner::UNCONFIRMED;
  std::shared_ptr<std::atomic_bool> proxy_released_;
  ComPtr<ID3D12Fence> fence_;
  HANDLE event_ = nullptr;
  xefg_swapchain_handle_t context_ = nullptr;
  xell_context_handle_t latency_ = nullptr;
  uint32_t xell_simulation_id_ = 0;
  uint32_t xell_submit_id_ = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool latency_log_registered_ = false;
#endif
  xefg_swapchain_properties_t properties_{};
  xefg_swapchain_d3d12_init_params_t initialization_{};
  std::vector<Slot> slots_;
  bool separate_streamline_buffers_ = false;
  uint64_t submitted_ = 0;
  std::optional<UINT> unfenced_slot_;
  std::optional<bool> sdk_enabled_;
  std::optional<xefg_swapchain_ui_composition_state_t> sdk_ui_state_;
  bool prepared_ = false;
  bool resizing_ = false;
  bool resize_color_requested_ = false;
  bool retiring_ = false;
  bool proxy_retirement_pending_ = false;
  bool generation_available_ = true;
  bool reset_history_ = true;
  UINT current_slot_ = 0;
  UINT retry_interval_ = 0;
  UINT retry_flags_ = 0;
  std::optional<FrameHistory> accepted_history_;
  FrameHistory current_history_;
  Receipt current_;
  SettingsControl settings_;
  camera::D3D12DeviceDepth depth_rebase_;
  bool depth_rebase_available_ = false;
  bool inverted_depth_ = false;
  bool motion_jittered_ = false;
  DeviceIdentity device_identity_ = nullptr;
  const void* queue_device_identity_ = nullptr;
  QuiesceXeLLGpu quiesce_xell_gpu_ = nullptr;
  void* xell_context_ = nullptr;
  ObserveBase observe_base_ = nullptr;
  void* observer_context_ = nullptr;
};
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
