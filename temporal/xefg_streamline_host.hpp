/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <sl.h>
#include <sl_dlss_g.h>
#include <sl_matrix_helpers.h>
#include <sl_pcl.h>
#include <sl_reflex.h>
#include <wrl/client.h>
#include <xess_fg/xefg_swapchain.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <utility>
#include <vector>

#include "../version.h"
#include "reflex_input.hpp"
#include "standalone_camera_geometry.hpp"
#include "standalone_xefg_virtual_camera.hpp"
#include "streamline_game.hpp"
#include "standalone_xefg_compatibility.hpp"
#include "xefg_streamline_color_tags.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

using Microsoft::WRL::ComPtr;

struct Texture {
  ID3D12Resource* texture = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  xefg_swapchain_2d_t offset{};
  xefg_swapchain_2d_t extent{};
};

// The presenting queue has already waited for the source writes. The caller keeps
// the tagged images immutable through the input fence returned by Present.
struct Frame {
  Texture base, motion, depth, hudless, ui;
  xefg_swapchain_frame_constant_data_t constants{};
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0;
  uint32_t present_id = 0, interpolations = 0;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  bool camera_valid = false;
  bool inverted_depth = true;
  bool motion_jittered = false;
  bool motion_dilated = false;
  bool enabled = false;
  // Only an external provider with a complete set of generated images can opt in.
  bool color_only = false;
};

struct Receipt {
  uint32_t token = 0, interpolations = 0, presented = 0, status = 0;
  bool tagged = false, enabled = false, reset = false, state_valid = false, early_reflex = false;
  ComPtr<ID3D12Fence> input_fence;
  uint64_t input_value = 0;
  sl::Result result = sl::Result::eOk;
  sl::Result activation_result = sl::Result::eOk;
  const char* stage = "inactive";
  int64_t present_begin_qpc = 0, present_end_qpc = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  int64_t sleep_begin_qpc = 0, sleep_end_qpc = 0, submit_start_qpc = 0;
#endif
};

// Reserve a single Nexus-owned Streamline instance. The window owner
// serializes Present, resize and teardown, and releases the proxy before Close.
class Host {
 public:
  Host() = default;
  Host(const Host&) = delete;
  Host& operator=(const Host&) = delete;
  ~Host() { Close(); }

  static bool Owned() noexcept { return owned_.load(std::memory_order_acquire); }
  static bool PrivateOnly() noexcept {
    return Owned() && !game_interposer_.load(std::memory_order_acquire);
  }
  // slSetD3DDevice initializes NGX on this exact D3D12 interface. Only
  // compare pointers here: the session, not a caller, owns this reference.
  static bool UsesNgxDevice(ID3D12Device* device) noexcept {
    return device != nullptr && ngx_device_.load(std::memory_order_acquire) == device;
  }
  bool Initialized() const noexcept { return initialized_; }
  const char* LastStage() const noexcept { return stage_; }
  sl::Result LastResult() const noexcept { return result_; }
  uint32_t MaximumInterpolations() const noexcept { return maximum_; }

  InputMotion::Request InputMotionRequest(uint64_t epoch, uint64_t sequence) const noexcept {
    return ping_message_ && !game_reflex_ ? input_.MotionRequest(epoch, sequence) : InputMotion::Request{};
  }

  void ObserveInputMotion(uint64_t epoch, uint64_t pair, uint64_t sequence, uint16_t magnitude,
                          InputMotion::Metric metric = InputMotion::Metric::UV, std::optional<uint16_t> guide = {}) noexcept {
    input_.ObserveMotion(epoch, pair, sequence, magnitude, metric, guide);
  }

  // The menu can choose a supported multiplier even when the initial
  // request was too high and the output has already been torn down.
  static std::optional<uint32_t> KnownMaximum(LUID adapter) noexcept {
    const auto limit = queried_limit_.load(std::memory_order_acquire);
    if (!limit.known || limit.adapter.LowPart != adapter.LowPart || limit.adapter.HighPart != adapter.HighPart) {
      return std::nullopt;
    }
    return limit.interpolations;
  }

  bool Supports(const DXGI_SWAP_CHAIN_DESC1& description, DXGI_COLOR_SPACE_TYPE color_space,
                uint32_t interpolations) const noexcept {
    if (!initialized_ || interpolations == 0 || interpolations > maximum_
        || description.Width < minimum_size_ || description.Height < minimum_size_
        || description.SampleDesc.Count != 1) return false;
    // The DLSS-G programming guide specifies RGB10/BT.2100 for HDR output.
    if (color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) return false;
    return description.Format == DXGI_FORMAT_R8G8B8A8_UNORM || description.Format == DXGI_FORMAT_B8G8R8A8_UNORM
        || description.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
  }

  HRESULT Create(const std::filesystem::path& directory, IDXGIFactory2* factory, IUnknown* queue, HWND window,
                 const DXGI_SWAP_CHAIN_DESC1* description, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                 IDXGIOutput* restrict_output, IDXGISwapChain1** output,
                 sl::PFun_LogMessageCallback* logger = nullptr, bool allow_game = false,
                 ID3D12Device* game_recording_device = nullptr,
                 bool (*prepare_game_reflex)() = nullptr,
                 const std::filesystem::path& ngx_directory = {}) noexcept {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (!directory.is_absolute() || factory == nullptr || queue == nullptr || window == nullptr || description == nullptr
        || module_ != nullptr) return E_INVALIDARG;
    stage_ = "existing_streamline";
    bool available = false;
    if (!owned_.compare_exchange_strong(available, true, std::memory_order_acq_rel)) return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
    const auto fail = [this](HRESULT error) {
      Close();
      return error;
    };
    reserved_ = true;
    try {
      const auto game = std::make_shared<sl_game::Bindings>(directory);
      const auto interposer = game->images[sl_game::INTERPOSER];
      // A game can load just its interposer (or an unrelated SL plugin)
      // after the first swapchain. Resolve the active feature images by
      // their entry points below; a named sl.common DLL is not mandatory.
      if (std::ranges::any_of(game->images, [](HMODULE module) { return module != nullptr; })
          && (!allow_game || interposer == nullptr
              || !GetProcAddress(interposer, "slGetFeatureFunction"))) return fail(DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
      sl_game::game.store(game, std::memory_order_release);
      stage_ = "game_reflex";
      if (prepare_game_reflex && !prepare_game_reflex()) return fail(DXGI_ERROR_UNSUPPORTED);
      game_reflex_ = game->images[sl_game::REFLEX] != nullptr;
      game_interposer_.store(interposer != nullptr, std::memory_order_release);
      stage_ = "queue_device";
      ComPtr<ID3D12CommandQueue> present_queue;
      if (FAILED(queue->QueryInterface(IID_PPV_ARGS(&present_queue)))
          || present_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
          || FAILED(present_queue->GetDevice(IID_PPV_ARGS(&device_)))) return fail(E_INVALIDARG);
      // NGX retains the first device's descriptor-heap ABI. A game that
      // initialized its core on a wrapped D3D12 device needs SL to create
      // its internal lists on that same face, including the async worker.
      if (interposer != nullptr && game_recording_device != nullptr) device_ = game_recording_device;
      stage_ = "streamline_runtime";
      // Pin the entry DLL to the signed build in host/xefg-streamline-lock.json.
      // The interposer verifies its own feature plugins, including driver updates.
      const auto path = directory / L"sl.interposer.dll";
      std::ifstream file(path, std::ios::binary | std::ios::ate);
      if (!file) return fail(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND));
      if (file.tellg() != std::streamoff{652928}) return fail(TRUST_E_BAD_DIGEST);
      std::vector<uint8_t> image(652928);
      file.seekg(0);
      if (!file.read(reinterpret_cast<char*>(image.data()), image.size())
          || !compatibility::MatchesHash(image, "B1D7395AEBD7B9722841D64DCF7433680020B6A8E421F851C16D5BA0C2182EDF")) {
        return fail(TRUST_E_BAD_DIGEST);
      }
      module_ = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
      if (module_ == nullptr) return fail(HRESULT_FROM_WIN32(GetLastError()));
      if (module_ == interposer) return fail(DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
      PFun_slInit* init = nullptr;
      PFun_slSetD3DDevice* set_device = nullptr;
      PFun_slGetFeatureFunction* lookup = nullptr;
      PFun_slIsFeatureLoaded* loaded = nullptr;
      const auto bind = [this]<class T>(T** function, const char* name) {
        stage_ = name;
        *function = reinterpret_cast<T*>(GetProcAddress(module_, name));
        return *function != nullptr;
      };
      if (!bind(&init, "slInit") || !bind(&shutdown_, "slShutdown") || !bind(&set_device, "slSetD3DDevice")
          || !bind(&upgrade_, "slUpgradeInterface") || !bind(&lookup, "slGetFeatureFunction")
          || !bind(&loaded, "slIsFeatureLoaded") || !bind(&new_token_, "slGetNewFrameToken")
          || !bind(&set_tags_, "slSetTagForFrame") || !bind(&set_constants_, "slSetConstants")
          || !bind(&free_resources_, "slFreeResources")) {
        return fail(HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND));
      }
      // sl.common initializes the shared NGX device with its plugin search
      // paths. A subsequent borrower cannot add a feature directory to it.
      const wchar_t* paths[]{directory.c_str(), ngx_directory.c_str()};
      constexpr sl::Feature features[]{sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
      sl::Preferences preferences{};
      preferences.pathsToPlugins = paths;
      preferences.numPathsToPlugins = ngx_directory.is_absolute() && ngx_directory != directory ? 2u : 1u;
      preferences.featuresToLoad = features;
      preferences.numFeaturesToLoad = static_cast<uint32_t>(std::size(features));
      preferences.engineVersion = NR_NEXUS_VERSION;
      preferences.projectId = "95f9bf23-1056-4aac-b5a7-da6e2644abf1";
      preferences.logMessageCallback = logger;
      preferences.flags = sl::PreferenceFlags::eUseManualHooking | sl::PreferenceFlags::eUseFrameBasedResourceTagging
          | sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseDXGIFactoryProxy;
      if (!Check("slInit", init(preferences, sl::kSDKVersion))) return fail(E_FAIL);
      initialized_ = true;
      if (!Check("slSetD3DDevice", set_device(device_.Get()))) return fail(E_FAIL);
      ngx_device_.store(device_.Get(), std::memory_order_release);
      for (const auto feature : features) {
        bool active = false;
        if (!Check("slIsFeatureLoaded", loaded(feature, active)) || !active) return fail(DXGI_ERROR_UNSUPPORTED);
      }
      const auto feature = [this, lookup, &game]<class T>(sl::Feature id, T** function, const char* name) {
        void* entry = nullptr;
        if (!Check(name, lookup(id, name, entry)) || entry == nullptr) return false;
        HMODULE image = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(entry), &image) || std::ranges::find(game->images, image) != game->images.end()) {
          stage_ = "shared_feature_plugin";
          return false;
        }
        *function = reinterpret_cast<T*>(entry);
        return true;
      };
      if (!feature(sl::kFeatureDLSS_G, &get_state_, "slDLSSGGetState")
          || !feature(sl::kFeatureDLSS_G, &set_options_, "slDLSSGSetOptions")
          || !feature(sl::kFeatureReflex, &reflex_options_, "slReflexSetOptions")
          || !feature(sl::kFeatureReflex, &sleep_, "slReflexSleep")
          || !feature(sl::kFeaturePCL, &marker_, "slPCLSetMarker")) return fail(DXGI_ERROR_UNSUPPORTED);
      sl::DLSSGState state{};
      if (!Check("slDLSSGGetState", get_state_(viewport_, state, nullptr))) return fail(DXGI_ERROR_UNSUPPORTED);
      maximum_ = state.numFramesToGenerateMax;
      queried_limit_.store({device_->GetAdapterLuid(), maximum_, true}, std::memory_order_release);
      minimum_size_ = state.minWidthOrHeight;
      if (!Check("slReflexSetOptions", SetReflex(true))) return fail(DXGI_ERROR_UNSUPPORTED);

      ping_message_ = 0;
      PFun_slPCLGetState* pcl_state = nullptr;
      sl::PCLState status{};
      if (feature(sl::kFeaturePCL, &pcl_state, "slPCLGetState") && pcl_state(status) == sl::Result::eOk) {
        if (!game_reflex_ && !game->images[sl_game::PCL]) {
          ping_message_ = status.statsWindowMessage;
        } else if (feature(sl::kFeaturePCL, &pcl_options_, "slPCLSetOptions")) {
          // A second copy of PCL cannot share a window message with the
          // game's copy. Keep the original message and marker path intact.
          if (!input_.StartReceiver(status.statsWindowMessage)) pcl_options_ = nullptr;
        }
      }

      const auto hr = CreateOutput(factory, queue, window, description, fullscreen, restrict_output, output);
      return FAILED(hr) ? fail(hr) : hr;
    } catch (...) {
      return fail(E_OUTOFMEMORY);
    }
  }

  // DLSS-G still requires both tags when an external model supplies every
  // interpolated image. The provider never samples these resources. Retain
  // them until SL shutdown, including across output recreation.
  HRESULT PrepareColorOnly() noexcept {
    if (!initialized_ || !device_) return E_UNEXPECTED;
    if (color_tags_.Rejected()) return E_FAIL;
    if (tag_motion_ && tag_depth_) return S_OK;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const auto create = [&](DXGI_FORMAT format, ComPtr<ID3D12Resource>& image) {
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                     .Width = 1, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
                                     .Format = format, .SampleDesc = {1, 0}};
      return device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&image));
    };
    ComPtr<ID3D12Resource> motion, depth;
    if (const auto hr = create(DXGI_FORMAT_R16G16_FLOAT, motion); FAILED(hr)) return hr;
    if (const auto hr = create(DXGI_FORMAT_R32_FLOAT, depth); FAILED(hr)) return hr;
    try {
      color_tags_.Publish(motion.Get(), depth.Get());
    } catch (const std::bad_alloc&) {
      return E_OUTOFMEMORY;
    }
    tag_motion_ = std::move(motion);
    tag_depth_ = std::move(depth);
    return S_OK;
  }

  bool ColorOnlyRejected() const noexcept { return color_tags_.Rejected(); }

  // An SL instance belongs to a device, not to a resolution. Drop the old
  // output references while keeping its token counter and loaded plugins.
  void DetachOutput() noexcept {
    input_.Detach();
    factory_.Reset();
    presented_epoch_ = presented_sequence_ = previous_sequence_ = 0;
  }

  HRESULT Recreate(IDXGIFactory2* factory, IUnknown* queue, HWND window,
                   const DXGI_SWAP_CHAIN_DESC1* description, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                   IDXGIOutput* restrict_output, IDXGISwapChain1** output) noexcept {
    if (!initialized_ || factory_ || !factory || !queue || !window || !description || !output) return E_INVALIDARG;
    if (!Check("slReflexSetOptions", SetReflex(true))) return DXGI_ERROR_UNSUPPORTED;
    return CreateOutput(factory, queue, window, description, fullscreen, restrict_output, output);
  }

  // Pre-open at the previous source Present. On a split engine this only
  // bounds the render thread. Never hold the writer's queue lock across Sleep.
  HRESULT BeginFrame(uint64_t epoch, uint64_t sequence, bool before_input = true) noexcept {
    if (epoch == 0 || sequence == 0) return E_INVALIDARG;
    std::shared_lock lifetime(lifetime_, std::try_to_lock);
    if (!lifetime || !initialized_) return S_FALSE;
    Interval* interval = nullptr;
    {
      std::lock_guard lock(intervals_mutex_);
      // A speculative start left over from the previous writer cannot
      // reclaim Reflex. A confirmed source can start its own interval.
      if (before_input && !reflex_enabled_) return S_FALSE;
      if (presented_epoch_ == epoch && presented_sequence_ == sequence) return S_FALSE;
      for (const auto& pending : intervals_) {
        if (pending.epoch != epoch || pending.sequence != sequence) continue;
        if (!pending.busy && pending.simulation_start != sl::Result::eOk) return E_FAIL;
        return S_FALSE;
      }
      if (intervals_[next_slot_].busy) return S_FALSE;
      if (SetReflex(true) != sl::Result::eOk) return E_FAIL;
      if (ReserveInterval(epoch, sequence, &interval) != sl::Result::eOk) return E_FAIL;
      interval->before_input = before_input;
    }
    const auto result = StartInterval(interval);
    std::lock_guard lock(intervals_mutex_);
    interval->busy = false;
    // Only a failed Sleep can be retried. Once paced, keep even a rejected
    // SimulationStart for the confirmed source and its physical writer.
    if (!interval->simulation_start.has_value()) *interval = {};
    return (result == sl::Result::eOk ? S_OK : E_FAIL);
  }

  // Only a previously started source owns an interval here. Publish both
  // markers together so the writer cannot claim a half-started submission.
  HRESULT BeginSubmit(uint64_t epoch, uint64_t sequence) noexcept {
    if (epoch == 0 || sequence == 0) return E_INVALIDARG;
    std::shared_lock lifetime(lifetime_, std::try_to_lock);
    if (!lifetime || !initialized_) return S_FALSE;
    std::lock_guard lock(intervals_mutex_);
    for (auto& pending : intervals_) {
      if (pending.epoch != epoch || pending.sequence != sequence) continue;
      if (pending.busy) return S_FALSE;
      if (pending.simulation_start != sl::Result::eOk) return E_FAIL;
      return StartSubmit(&pending);
    }
    return S_FALSE;
  }

  HRESULT Disable(bool nonblocking = false) noexcept {
    // BeginFrame keeps its shared lease through Sleep and publication. Once
    // this returns, no start from the old owner can republish an interval.
    std::unique_lock lifetime(lifetime_, std::defer_lock);
    if (nonblocking) {
      if (!lifetime.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      lifetime.lock();
    }
    return ReleasePacing();
  }

  HRESULT Present(IDXGISwapChain4* chain, UINT sync, UINT flags, const Frame& frame, Receipt* receipt) noexcept {
    if (receipt == nullptr) return E_INVALIDARG;
    *receipt = {};
    if (chain == nullptr || !initialized_) return E_INVALIDARG;
    if ((flags & DXGI_PRESENT_TEST) != 0) return chain->Present(sync, flags);
    // Bound just the proxy call. Reflex, tagging and state queries belong to
    // the surrounding submission, not to the physical Present interval.
    const auto present = [&]() noexcept {
      LARGE_INTEGER begin{}, end{};
      QueryPerformanceCounter(&begin);
      const auto result = chain->Present(sync, flags);
      QueryPerformanceCounter(&end);
      receipt->present_begin_qpc = begin.QuadPart;
      receipt->present_end_qpc = end.QuadPart;
      return result;
    };
    if (!frame.enabled && !frame.color_only && frame.source_epoch == 0 && frame.source_sequence == 0) {
      const auto result = Disable();
      if (FAILED(result)) {
        receipt->result = result_;
        receipt->stage = stage_;
        return result;
      }
      receipt->stage = "base_passthrough";
      return present();
    }
    if (frame.source_sequence != 0 && frame.source_epoch == presented_epoch_
        && frame.source_sequence == presented_sequence_) {
      receipt->stage = "duplicate_source";
      return S_FALSE;
    }
    const auto check = [&](const char* stage, sl::Result result) {
      if (result == sl::Result::eOk) return true;
      if (receipt->result == sl::Result::eOk) {
        receipt->stage = stage;
        receipt->result = result;
      }
      return false;
    };
    Interval* interval = nullptr;
    {
      std::lock_guard lock(intervals_mutex_);
      for (auto& pending : intervals_) {
        if (pending.sequence == 0 || pending.epoch != frame.source_epoch || pending.sequence != frame.source_sequence) continue;
        if (!pending.busy) {
          // A replacement can reuse an unaccepted source number, but it did
          // not own the rejected color's Sleep or any of its markers.
          if (pending.rejected_color && *pending.rejected_color != frame.color_version) {
            pending = {};
            break;
          }
          pending.busy = true;
          interval = &pending;
          receipt->early_reflex = pending.before_input;
        } else {
          check("frame_pending", sl::Result::eErrorInvalidState);
        }
        break;
      }
      if (!interval && receipt->result == sl::Result::eOk) {
        if (check("slReflexSetOptions", SetReflex(true))) {
          check("slGetNewFrameToken", ReserveInterval(frame.source_epoch, frame.source_sequence, &interval));
        }
      }
    }
    HRESULT hr = E_FAIL;
    const auto release = [this, &hr, &frame](Interval* used) {
      std::lock_guard lock(intervals_mutex_);
      // Publish acceptance and retire the reservation together. A repeated
      // BeginFrame must see one or the other, including after a base fallback.
      if (hr == S_OK && used->sequence != 0) {
        presented_epoch_ = used->epoch;
        presented_sequence_ = used->sequence;
      } else if (hr == DXGI_ERROR_WAS_STILL_DRAWING && used->simulation_start.has_value()) {
        used->rejected_color = frame.color_version;
        used->busy = false;
        return;
      } else if (used->simulation_start.has_value() && used->simulation_start != sl::Result::eOk) {
        used->busy = false;
        return;
      }
      *used = {};
    };
    const std::unique_ptr<Interval, decltype(release)> lease(interval, release);
    if (interval) {
      const auto result = StartInterval(interval);
      check((interval->simulation_start.has_value() ? "SimulationStart" : "reflex_start"), result);
      receipt->token = static_cast<uint32_t>(*interval->token);
#if defined(NR_NEXUS_DEV_CONTROL)
      receipt->sleep_begin_qpc = interval->sleep_begin_qpc;
      receipt->sleep_end_qpc = interval->sleep_end_qpc;
#endif
    }
    if (receipt->result != sl::Result::eOk || !interval) {
      // A marker failure is local to this token. Keep the next source's
      // independent early Sleep intact while sending only this base.
      const bool paced = interval && interval->simulation_start.has_value();
      if (FAILED((paced || frame.color_only) ? DisableInterpolation() : Disable())) return E_FAIL;
      hr = present();
      return hr;
    }
    const auto& token = *interval->token;
    const auto mark = [&](sl::PCLMarker which, const char* stage) {
      return check(stage, marker_(which, token));
    };
    StartSubmit(interval);
    const bool markers = check((interval->simulation_ended ? "RenderSubmitStart" : "SimulationEnd"), interval->submit_result);
#if defined(NR_NEXUS_DEV_CONTROL)
    receipt->submit_start_qpc = interval->submit_start_qpc;
#endif
    const auto current = chain->GetCurrentBackBufferIndex();
    sl::float4x4 camera_world{};
    sl::Constants constants{};
    const auto tag = [&] {
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      const auto motion_input = frame.color_only ? Texture{tag_motion_.Get(), read} : frame.motion;
      const auto depth_input = frame.color_only ? Texture{tag_depth_.Get(), read} : frame.depth;
      if (frame.present_id == 0 || frame.source_sequence == 0 || frame.source_epoch == 0
          || (!frame.color_only && !frame.camera_valid) || !motion_input.texture || !depth_input.texture
          || (frame.color_only && (frame.motion.texture || frame.depth.texture || frame.hudless.texture || frame.ui.texture))
          || !std::isfinite(frame.constants.jitterOffsetX) || !std::isfinite(frame.constants.jitterOffsetY)
          || !std::isfinite(frame.constants.motionVectorScaleX) || !std::isfinite(frame.constants.motionVectorScaleY)) {
        return check("frame_inputs", sl::Result::eErrorInvalidParameter);
      }
      ComPtr<ID3D12Resource> buffer;
      if (FAILED(chain->GetBuffer(current, IID_PPV_ARGS(&buffer)))) {
        return check("GetBuffer", sl::Result::eErrorDXGIAPI);
      }
      const auto color = buffer->GetDesc();
      if (!Supports({.Width = static_cast<UINT>(color.Width), .Height = color.Height, .Format = color.Format,
                     .SampleDesc = color.SampleDesc}, frame.color_space, frame.interpolations)) {
        return check("output_format", sl::Result::eErrorFeatureNotSupported);
      }
      const auto extent = [](const Texture& image, const D3D12_RESOURCE_DESC& size) -> sl::Extent {
        if (size.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || size.DepthOrArraySize != 1
            || size.SampleDesc.Count != 1 || image.offset.x >= size.Width || image.offset.y >= size.Height) return {};
        const auto width = static_cast<uint32_t>(size.Width - image.offset.x);
        const auto height = size.Height - image.offset.y;
        if (image.extent.x > width || image.extent.y > height || (image.extent.x == 0) != (image.extent.y == 0)) return {};
        return {.top = image.offset.y, .left = image.offset.x, .width = (image.extent.x ? image.extent.x : width),
                .height = (image.extent.y ? image.extent.y : height)};
      };
      const auto motion_grid = motion_input.texture->GetDesc();
      auto base = extent(frame.base, color);
      auto motion = extent(motion_input, motion_grid);
      auto depth = extent(depth_input, depth_input.texture->GetDesc());
      if (!base || !motion || !depth || !motion.isSameRes(depth)) {
        return check("input_extent", sl::Result::eErrorInvalidParameter);
      }
      namespace geometry = standalone_camera_source::internal;
      standalone_camera_source::Matrix view{}, projection{};
      if (frame.color_only) {
        view = standalone_xefg_camera::VirtualCamera::VIEW;
        projection = standalone_xefg_camera::VirtualCamera::Projection(static_cast<uint32_t>(color.Width), color.Height);
      } else {
        std::ranges::copy(frame.constants.viewMatrix, view.begin());
        std::ranges::copy(frame.constants.projectionMatrix, projection.begin());
      }
      const auto perspective = geometry::ReadPerspectiveProjection(projection);
      if (!perspective || !geometry::IsRigidView(view, geometry::ViewHandedness::ALLOW_CHANGE)
          || !std::ranges::all_of(projection, [](float value) { return std::isfinite(value); })
          || frame.inverted_depth != (perspective->direction == standalone_camera_source::DepthDirection::REVERSED)) {
        return check("camera", sl::Result::eErrorInvalidParameter);
      }
      sl::float4x4 world_view{};
      std::memcpy(&world_view, view.data(), sizeof(world_view));
      std::memcpy(&constants.cameraViewToClip, projection.data(), sizeof(constants.cameraViewToClip));
      sl::matrixOrthoNormalInvert(camera_world, world_view);
      sl::matrixFullInvert(constants.clipToCameraView, constants.cameraViewToClip);
      const auto& position = camera_world[3];
      constants.cameraPos = {position.x, position.y, position.z};
      constants.cameraRight = {view[0], view[4], view[8]};
      constants.cameraUp = {view[1], view[5], view[9]};
      const float sign = perspective->forward_sign;
      constants.cameraFwd = {view[2] * sign, view[6] * sign, view[10] * sign};
      constants.cameraNear = perspective->near_plane;
      constants.cameraFar = perspective->far_plane;
      constants.cameraFOV = 2.f * std::atan(1.f / projection[5]);
      constants.cameraAspectRatio = projection[5] / projection[0];
      constants.cameraPinholeOffset = {0.f, 0.f};
      constants.jitterOffset = {frame.constants.jitterOffsetX, frame.constants.jitterOffsetY};
      // Convert the XeFG scale back to UV for Streamline. Offsets and the
      // visible crop do not change the units of the source motion texture.
      constants.mvecScale = frame.color_only ? sl::float2{1.f, 1.f}
          : sl::float2{frame.constants.motionVectorScaleX / static_cast<float>(motion_grid.Width),
                       frame.constants.motionVectorScaleY / static_cast<float>(motion_grid.Height)};
      constants.depthInverted = (frame.inverted_depth ? sl::eTrue : sl::eFalse);
      constants.cameraMotionIncluded = sl::eTrue;
      constants.motionVectors3D = sl::eFalse;
      constants.motionVectorsJittered = (frame.motion_jittered ? sl::eTrue : sl::eFalse);
      constants.motionVectorsDilated = (frame.motion_dilated ? sl::eTrue : sl::eFalse);
      receipt->reset = frame.constants.resetHistory != 0 || previous_sequence_ == 0
          || presented_epoch_ != frame.source_epoch || frame.source_sequence != previous_sequence_ + 1
          || frame.color_space != previous_color_space_;
      constants.reset = (receipt->reset ? sl::eTrue : sl::eFalse);
      constexpr auto& identity = standalone_xefg_camera::VirtualCamera::VIEW;
      std::memcpy(&constants.clipToLensClip, identity.data(), sizeof(constants.clipToLensClip));
      if (receipt->reset) {
        constants.clipToPrevClip = constants.prevClipToClip = constants.clipToLensClip;
      } else {
        sl::float4x4 camera_to_previous{}, clip_to_previous{};
        sl::calcCameraToPrevCamera(camera_to_previous, camera_world, previous_world_);
        sl::matrixMul(clip_to_previous, constants.clipToCameraView, camera_to_previous);
        sl::matrixMul(constants.clipToPrevClip, clip_to_previous, previous_projection_);
        sl::matrixFullInvert(constants.prevClipToClip, constants.clipToPrevClip);
      }
      sl::Resource depth_resource{sl::ResourceType::eTex2d, depth_input.texture, static_cast<uint32_t>(depth_input.state)};
      sl::Resource motion_resource{sl::ResourceType::eTex2d, motion_input.texture, static_cast<uint32_t>(motion_input.state)};
      sl::Resource hudless{sl::ResourceType::eTex2d, frame.hudless.texture, static_cast<uint32_t>(frame.hudless.state)};
      sl::Resource ui{sl::ResourceType::eTex2d, frame.ui.texture, static_cast<uint32_t>(frame.ui.state)};
      constexpr auto lifetime = sl::ResourceLifecycle::eValidUntilPresent;
      sl::ResourceTag tags[]{
          {&depth_resource, sl::kBufferTypeDepth, lifetime, &depth},
          {&motion_resource, sl::kBufferTypeMotionVectors, lifetime, &motion},
          {nullptr, sl::kBufferTypeBackbuffer, lifetime, &base},
          {nullptr, sl::kBufferTypeHUDLessColor, lifetime},
          {nullptr, sl::kBufferTypeUIColorAndAlpha, lifetime}};
      if (frame.hudless.texture != nullptr) {
        tags[3].resource = &hudless;
        tags[3].extent = extent(frame.hudless, frame.hudless.texture->GetDesc());
        if (!tags[3].extent.isSameRes(base)) return check("hudless_extent", sl::Result::eErrorInvalidParameter);
      }
      if (frame.ui.texture != nullptr) {
        tags[4].resource = &ui;
        tags[4].extent = extent(frame.ui, frame.ui.texture->GetDesc());
        if (!tags[4].extent.isSameRes(base)) return check("ui_extent", sl::Result::eErrorInvalidParameter);
      }
      return check("slSetConstants", set_constants_(constants, token, viewport_))
          && check("slSetTagForFrame", set_tags_(token, viewport_, tags, static_cast<uint32_t>(std::size(tags)), nullptr));
    };
    receipt->tagged = markers && frame.enabled && tag();
    if (!receipt->tagged) {
      // The transition to base-only can still consume this token. Clear all
      // optional guides and retain an explicit raster extent for that present.
      DXGI_SWAP_CHAIN_DESC1 desc{};
      if (SUCCEEDED(chain->GetDesc1(&desc))) {
        const sl::Extent raster{0, 0, desc.Width, desc.Height};
        constexpr auto lifetime = sl::ResourceLifecycle::eValidUntilPresent;
        const sl::ResourceTag cleared[]{
            {nullptr, sl::kBufferTypeDepth, lifetime}, {nullptr, sl::kBufferTypeMotionVectors, lifetime},
            {nullptr, sl::kBufferTypeBackbuffer, lifetime, &raster}, {nullptr, sl::kBufferTypeHUDLessColor, lifetime},
            {nullptr, sl::kBufferTypeUIColorAndAlpha, lifetime}};
        check("slSetTagForFrame(clear)", set_tags_(token, viewport_, cleared, static_cast<uint32_t>(std::size(cleared)), nullptr));
      }
    }
    if (receipt->tagged && receipt->result == sl::Result::eOk && active_ != frame.interpolations) {
      // This is a delta since the last successful query, not the result of
      // one specific token. Discard counts accrued by another base writer
      // while disabled or left over from a failed query before rebinding.
      sl::DLSSGState prior{};
      receipt->activation_result = get_state_(viewport_, prior, nullptr);
      check("slDLSSGGetState(drain)", receipt->activation_result);
    }
    if (receipt->tagged && receipt->result == sl::Result::eOk && active_ != frame.interpolations) {
      // The private viewport has no other options writer. Apply a settings
      // transition, not a new SDK request for every identical source frame.
      sl::DLSSGOptions options{};
      options.mode = sl::DLSSGMode::eOn;
      options.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
      options.numFramesToGenerate = frame.interpolations;
      receipt->activation_result = set_options_(viewport_, options);
      if (check("slDLSSGSetOptions", receipt->activation_result)) {
        active_ = frame.interpolations;
        resources_in_use_ = true;
      }
    }
    if (markers) {
      if (!interval->submit_end) {
        interval->submit_end = marker_(sl::PCLMarker::eRenderSubmitEnd, token);
      }
      check("RenderSubmitEnd", *interval->submit_end);
    }
    mark(sl::PCLMarker::ePresentStart, "PresentStart");
    // Warmup and reset can submit only B while the source still owns the
    // next Reflex interval. Stop interpolation without yielding its clock.
    if ((!receipt->tagged || receipt->result != sl::Result::eOk) && FAILED(DisableInterpolation())) {
      check(stage_, result_);
      return E_FAIL;
    }
    receipt->enabled = active_ != 0;
    receipt->interpolations = active_;
    hr = present();
    mark(sl::PCLMarker::ePresentEnd, "PresentEnd");
    sl::DLSSGState state{};
    if (check("slDLSSGGetState", get_state_(viewport_, state, nullptr))) {
      receipt->state_valid = true;
      receipt->presented = state.numFramesActuallyPresented;
      receipt->status = static_cast<uint32_t>(state.status);
      if (state.inputsProcessingCompletionFence != nullptr && state.lastPresentInputsProcessingCompletionFenceValue != 0) {
        receipt->input_fence = static_cast<ID3D12Fence*>(state.inputsProcessingCompletionFence);
        receipt->input_value = state.lastPresentInputsProcessingCompletionFenceValue;
      }
    }
    if (hr == S_OK && receipt->enabled && receipt->status == 0 && receipt->result == sl::Result::eOk) {
      previous_world_ = camera_world;
      previous_projection_ = constants.cameraViewToClip;
      previous_color_space_ = frame.color_space;
      previous_sequence_ = frame.source_sequence;
    } else {
      previous_sequence_ = 0;
      if (receipt->enabled && (!receipt->state_valid || receipt->status != 0)) {
        if (FAILED(frame.color_only ? DisableInterpolation() : Disable())) check(stage_, result_);
        if (receipt->result == sl::Result::eOk) receipt->stage = "dlssg_status";
      }
    }
    if (receipt->result == sl::Result::eOk && receipt->status == 0) receipt->stage = (receipt->enabled ? "present" : "base");
    return hr;
  }

  HRESULT Close() noexcept {
    std::unique_lock lifetime(lifetime_);
    if (!reserved_) return S_OK;
    input_.Detach();
    auto hr = ReleasePacing();
    if (game_reflex_) sl_game::output_reflex.store(false, std::memory_order_release);
    factory_.Reset();
    if (initialized_) {
      const auto result = shutdown_();
      if (result != sl::Result::eOk) {
        Check("slShutdown", result);
        return E_FAIL;
      }
      initialized_ = false;
    }
    input_.StopReceiver();
    pcl_options_ = nullptr;
    attempted_receiver_ = 0;
    ngx_device_.store(nullptr, std::memory_order_release);
    color_tags_.Reset();
    tag_motion_.Reset();
    tag_depth_.Reset();
    device_.Reset();
    if (module_ != nullptr) FreeLibrary(std::exchange(module_, nullptr));
    active_ = maximum_ = minimum_size_ = 0;
    reflex_enabled_ = resources_in_use_ = false;
    index_ = next_slot_ = 0;
    intervals_ = {};
    presented_epoch_ = presented_sequence_ = 0;
    reserved_ = false;
    game_interposer_.store(false, std::memory_order_release);
    sl_game::game.store(nullptr, std::memory_order_release);
    owned_.store(false, std::memory_order_release);
    return hr;
  }

 private:
  HRESULT CreateOutput(IDXGIFactory2* factory, IUnknown* queue, HWND window,
                       const DXGI_SWAP_CHAIN_DESC1* description, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                       IDXGIOutput* restrict_output, IDXGISwapChain1** output) noexcept {
    // DLSS-G must participate in creation to get the presenting queue and
    // allocate its own flip buffers. Upgrade just this factory reference.
    factory_ = factory;
    void* upgraded = factory_.Get();
    if (!Check("slUpgradeInterface", upgrade_(&upgraded)) || upgraded == nullptr || upgraded == factory) {
      return DXGI_ERROR_UNSUPPORTED;
    }
    factory_.Detach();
    factory_.Attach(static_cast<IDXGIFactory2*>(upgraded));
    stage_ = "CreateSwapChainForHwnd";
    const auto hr = factory_->CreateSwapChainForHwnd(queue, window, description, fullscreen, restrict_output, output);
    if (FAILED(hr) || *output == nullptr) return FAILED(hr) ? hr : E_UNEXPECTED;
    // The writer owns Sleep even when the game still owns its PCL markers.
    input_.Attach(window, ping_message_, game_reflex_ ? WindowInput::Schedule::NATIVE_HANDOFF : WindowInput::Schedule::REFLEX);
    stage_ = "ready";
    return S_OK;
  }

  sl::Result SetReflex(bool enabled) noexcept {
    const auto limit = enabled && game_reflex_ ? sl_game::game_limit_us.load(std::memory_order_acquire) : 0u;
    const auto boost = enabled && game_reflex_ && sl_game::game_boost.load(std::memory_order_acquire);
    if (reflex_enabled_ == enabled && limit == limit_us_ && boost == boost_) {
      if (pcl_options_) {
        const auto target = input_.AttachedReceiver();
        if (target != attempted_receiver_) RoutePings(target);
      }
      return sl::Result::eOk;
    }
    sl::ReflexOptions options{};
    options.mode = enabled ? (boost ? sl::ReflexMode::eLowLatencyWithBoost : sl::ReflexMode::eLowLatency) : sl::ReflexMode::eOff;
    options.frameLimitUs = limit;
    const auto result = reflex_options_(options);
    if (result == sl::Result::eOk) {
      reflex_enabled_ = enabled;
      boost_ = boost;
      limit_us_ = limit;
      if (game_reflex_) sl_game::output_reflex.store(enabled, std::memory_order_release);
      // Setting Reflex options also resets the private PCL options.
      if (pcl_options_) RoutePings(input_.AttachedReceiver());
    }
    return result;
  }

  void RoutePings(DWORD target) noexcept {
    sl::PCLOptions options{};
    options.idThread = target;
    // Retry a rejected option on a real receiver or Reflex configuration
    // change. Statistics must not prevent generation or retry every frame.
    attempted_receiver_ = options.idThread;
    if (pcl_options_(options) == sl::Result::eOk && options.idThread != 0) {
      // Queue creation may finish after the first frame. Leave issued
      // tokens intact and move only future samples above the game counter.
      index_ = (std::max)(index_, 1u << 30);
    }
  }

  HRESULT DisableInterpolation() noexcept {
    previous_sequence_ = 0;
    if (!initialized_ || active_ == 0) return S_OK;
    // Intel can return only B during a cut. Reallocating DLSS-G for the
    // following I…B can itself trigger another low-rate B-only interval.
    sl::DLSSGOptions off{};
    off.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
    if (!Check("slDLSSGSetOptions(off)", set_options_(viewport_, off))) return E_FAIL;
    active_ = 0;
    return S_OK;
  }

  // Called with exclusive lifetime ownership, including during shutdown.
  HRESULT ReleasePacing() noexcept {
    input_.Cancel();
    if (FAILED(DisableInterpolation())) return E_FAIL;
    // An explicit writer handoff (or shutdown) ends the suspension. The
    // last Present has submitted its work and no new interval can start.
    if (resources_in_use_) {
      if (!Check("slFreeResources", free_resources_(sl::kFeatureDLSS_G, viewport_))) return E_FAIL;
      resources_in_use_ = false;
    }
    if (!reflex_enabled_) return S_OK;
    std::lock_guard lock(intervals_mutex_);
    for (auto& interval : intervals_) {
      if (!interval.busy) interval = {};
    }
    const auto result = SetReflex(false);
    if (result == sl::Result::eOk) return S_OK;
    Check("slReflexSetOptions(off)", result);
    return E_FAIL;
  }

  struct Interval {
    uint64_t epoch = 0, sequence = 0;
    sl::FrameToken* token = nullptr;
    bool busy = false;
    bool before_input = false;
    std::optional<sl::Result> simulation_start;
    bool simulation_ended = false;
    sl::Result submit_result = sl::Result::eOk;
    std::optional<sl::Result> submit_end;
    std::optional<uint64_t> rejected_color;
#if defined(NR_NEXUS_DEV_CONTROL)
    int64_t sleep_begin_qpc = 0, sleep_end_qpc = 0, submit_start_qpc = 0;
#endif
  };

  // SL owns a finite ring of FrameToken objects. Each successful request
  // advances exactly one slot. A skipped game frame may be superseded but
  // we must never recycle a token still used by Sleep, tags or Present.
  sl::Result ReserveInterval(uint64_t epoch, uint64_t sequence, Interval** out) noexcept {
    auto& slot = intervals_[next_slot_];
    if (slot.busy) return sl::Result::eErrorInvalidState;
    ++index_;
    if (index_ == 0) ++index_;
    sl::FrameToken* token = nullptr;
    const auto result = new_token_(token, &index_);
    if (result != sl::Result::eOk) return result;
    if (token == nullptr) return sl::Result::eErrorInvalidState;
    slot = {epoch, sequence, token, true};
    next_slot_ = (next_slot_ + 1) % sl::MAX_FRAMES_IN_FLIGHT;
    *out = &slot;
    return sl::Result::eOk;
  }

  sl::Result StartInterval(Interval* interval) noexcept {
    if (interval->simulation_start.has_value()) return *interval->simulation_start;
    input_.Advance(WindowInput::Stage::SLEEP, interval->epoch, interval->sequence, interval->before_input);
    const auto before = WindowInput::Clock::now();
#if defined(NR_NEXUS_DEV_CONTROL)
    interval->sleep_begin_qpc = static_cast<int64_t>(xefg_stage_timing::Qpc());
#endif
    const auto result = sleep_(*interval->token);
#if defined(NR_NEXUS_DEV_CONTROL)
    interval->sleep_end_qpc = static_cast<int64_t>(xefg_stage_timing::Qpc());
#endif
    if (result != sl::Result::eOk) return result;
    const auto after = WindowInput::Clock::now();
    interval->simulation_start = marker_(sl::PCLMarker::eSimulationStart, *interval->token);
    if (interval->before_input && interval->simulation_start == sl::Result::eOk) {
      if (input_.OnWake(interval->epoch, interval->sequence, static_cast<uint32_t>(*interval->token), before, after)) {
        EchoPing(*interval);
      }
    }
    return *interval->simulation_start;
  }

  void EchoPing(const Interval& interval) noexcept {
    // A missing statistic cannot invalidate the submitted color.
    const auto& token = *interval.token;
    [[maybe_unused]] const auto result = marker_(sl::PCLMarker::ePCLatencyPing, token);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StreamlineLatencyPing", TraceLoggingLevel(5),
          TraceLoggingUInt64(interval.epoch, "Epoch"), TraceLoggingUInt64(interval.sequence, "Sequence"),
          TraceLoggingUInt32(static_cast<uint32_t>(token), "Token"),
          TraceLoggingUInt32(static_cast<uint32_t>(result), "Result"));
    }
#endif
  }

  // Cache failures as well as success. A source retry or the late Present
  // fallback must not send SimulationEnd twice if RenderSubmitStart failed.
  HRESULT StartSubmit(Interval* interval) noexcept {
    if (interval->submit_result != sl::Result::eOk) return E_FAIL;
    if (interval->simulation_ended) return S_FALSE;
    const auto& token = *interval->token;
    if (input_.Advance(WindowInput::Stage::SUBMIT, interval->epoch, interval->sequence, interval->before_input)) {
      EchoPing(*interval);
    }
    interval->submit_result = marker_(sl::PCLMarker::eSimulationEnd, token);
    if (interval->submit_result != sl::Result::eOk) return E_FAIL;
    interval->simulation_ended = true;
#if defined(NR_NEXUS_DEV_CONTROL)
    interval->submit_start_qpc = static_cast<int64_t>(xefg_stage_timing::Qpc());
#endif
    interval->submit_result = marker_(sl::PCLMarker::eRenderSubmitStart, token);
    return (interval->submit_result == sl::Result::eOk ? S_OK : E_FAIL);
  }

  bool Check(const char* stage, sl::Result result) noexcept {
    stage_ = stage;
    result_ = result;
    return result == sl::Result::eOk;
  }

  struct AdapterLimit {
    LUID adapter;
    uint32_t interpolations;
    bool known;
  };
  static inline std::atomic<AdapterLimit> queried_limit_{};
  static inline std::atomic_bool owned_{false};
  static inline std::atomic_bool game_interposer_{false};
  bool game_reflex_ = false, boost_ = false;
  WindowInput input_;
  UINT ping_message_ = 0;
  DWORD attempted_receiver_ = 0;
  PFun_slPCLSetOptions* pcl_options_ = nullptr;
  uint32_t limit_us_ = 0;
  static inline std::atomic<ID3D12Device*> ngx_device_{nullptr};
  HMODULE module_ = nullptr;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12Resource> tag_motion_, tag_depth_;
  ColorOnlyTags color_tags_;
  ComPtr<IDXGIFactory2> factory_;
  bool reserved_ = false, initialized_ = false, reflex_enabled_ = false;
  bool resources_in_use_ = false;
  const char* stage_ = "idle";
  sl::Result result_ = sl::Result::eOk;
  const sl::ViewportHandle viewport_{0};
  uint32_t maximum_ = 0, minimum_size_ = 0, active_ = 0, index_ = 0;
  uint64_t presented_epoch_ = 0, presented_sequence_ = 0, previous_sequence_ = 0;
  DXGI_COLOR_SPACE_TYPE previous_color_space_ = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  std::shared_mutex lifetime_;
  std::mutex intervals_mutex_;
  std::array<Interval, sl::MAX_FRAMES_IN_FLIGHT> intervals_{};
  uint32_t next_slot_ = 0;
  sl::float4x4 previous_world_{}, previous_projection_{};
  PFun_slUpgradeInterface* upgrade_ = nullptr;
  PFun_slShutdown* shutdown_ = nullptr;
  PFun_slFreeResources* free_resources_ = nullptr;
  PFun_slGetNewFrameToken* new_token_ = nullptr;
  PFun_slSetTagForFrame* set_tags_ = nullptr;
  PFun_slSetConstants* set_constants_ = nullptr;
  PFun_slDLSSGSetOptions* set_options_ = nullptr;
  PFun_slDLSSGGetState* get_state_ = nullptr;
  PFun_slReflexSetOptions* reflex_options_ = nullptr;
  PFun_slReflexSleep* sleep_ = nullptr;
  PFun_slPCLSetMarker* marker_ = nullptr;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline
