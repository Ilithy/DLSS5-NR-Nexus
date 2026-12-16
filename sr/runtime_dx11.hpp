/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <Windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <nvsdk_ngx.h>

#include "../brand.h"
#include "../direct_call.hpp"
#include "../fg_frame.hpp"
#include "../ngx_serial.hpp"
#include "../runtime_lock.hpp"
#include "frame_dx11.hpp"
#include "ngx_report.hpp"
#include "policy.hpp"

namespace renodx::addons::dlss5::sr {

namespace internal {

namespace nexus11 = renodx::addons::dlss5::internal;

// A borrowed Core provides the public non-init exports only. Its Init
// exports do not have the caller SDK's Init_with_ProjectID signature.
struct ApiDx11 {
  decltype(&NVSDK_NGX_D3D11_GetCapabilityParameters) capabilities = &NVSDK_NGX_D3D11_GetCapabilityParameters;
  decltype(&NVSDK_NGX_D3D11_AllocateParameters) allocate = &NVSDK_NGX_D3D11_AllocateParameters;
  decltype(&NVSDK_NGX_D3D11_DestroyParameters) destroy = &NVSDK_NGX_D3D11_DestroyParameters;
  decltype(&NVSDK_NGX_D3D11_GetScratchBufferSize) scratch = &NVSDK_NGX_D3D11_GetScratchBufferSize;
  decltype(&NVSDK_NGX_D3D11_CreateFeature) create = &NVSDK_NGX_D3D11_CreateFeature;
  decltype(&NVSDK_NGX_D3D11_EvaluateFeature) evaluate = &NVSDK_NGX_D3D11_EvaluateFeature;
  decltype(&NVSDK_NGX_D3D11_ReleaseFeature) release = &NVSDK_NGX_D3D11_ReleaseFeature;
};

struct KeyDx11 {
  uint32_t width, height, output_width, output_height;
  int quality;
  bool hdr, auto_exposure, motion_low_res, motion_jittered, depth_inverted;
  Settings settings;
  bool operator==(const KeyDx11&) const = default;
};

struct StreamDx11 {
  Source source;
  uintptr_t context;
  KeyDx11 key;
  NVSDK_NGX_Parameter* parameters = nullptr;
  NVSDK_NGX_Handle* handle = nullptr;
  Microsoft::WRL::ComPtr<ID3D11Buffer> scratch;
  uint64_t token = 0;
  uint64_t completion = 0;
  int64_t retry_after_ns = 0;
  int64_t prepare_delay_ns = 0;
  bool recording = false;
  bool retired = false;
  bool failed = false;
  bool reset = true;

  uint64_t RegisteredTokenLocked() const {
    const auto found = nexus11::create_contracts.find(handle);
    if (found == nexus11::create_contracts.end() || !nexus11::CreatedSrHandle(handle)) return 0;
    const auto& binding = found->second.sr_binding;
    return binding.api == Api::DX11 && binding.source == source ? binding.token : 0;
  }

  // Called under the device section and NGX turn after the completion
  // point for this stream. Neither SDK object is reusable after handoff.
  void Release(const ApiDx11& api) {
    if (handle != nullptr) {
      RuntimeLock lock(nexus11::runtime_mutex);
      if (token != 0 && RegisteredTokenLocked() == token) {
        nexus11::ForgetSourceHandleLocked(handle);
        nexus11::RetireBridgeSetLocked(handle);
      } else if (token != 0 || nexus11::created_feature_ids.contains(handle)) {
        handle = nullptr;
      }
    }
    const DirectCallScope direct;
    if (handle && NVSDK_NGX_FAILED(api.release(std::exchange(handle, nullptr)))) {
      nexus11::Log(reshade::log::level::warning, "DLSS SR D3D11 feature release failed");
    }
    if (parameters && NVSDK_NGX_FAILED(api.destroy(std::exchange(parameters, nullptr)))) {
      nexus11::Log(reshade::log::level::warning, "DLSS SR D3D11 parameter release failed");
    }
  }
};

struct DeviceDx11 {
  enum class Phase { COLD, STARTING, READY, UNAVAILABLE, EXPIRED };
  const void* identity = nullptr;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> immediate;
  Microsoft::WRL::ComPtr<ID3DDeviceContextState> private_state;
  Microsoft::WRL::ComPtr<ID3D11Fence> fence;
  uint64_t serial = 0;
  bool unproven = false;
  std::list<StreamDx11> streams;
  std::atomic<Phase> phase{Phase::COLD};
  ApiDx11 api;
  decltype(&NVSDK_NGX_D3D11_Shutdown1) shutdown = nullptr;
  HMODULE retained_core = nullptr;
  bool owned = false;
  RuntimeIdentity runtime_identity{};

  // The registry retains a starting device. The render thread only polls
  // its result and the lifetime drain refuses to release a starting owner.
  void Open() noexcept {
    struct PublishPhase {
      DeviceDx11* owner;
      Phase result = Phase::UNAVAILABLE;
      ~PublishPhase() { owner->phase.store(result, std::memory_order_release); }
    } publish{.owner = this};
    try {
      if (retained_core != nullptr) {
        FreeLibrary(std::exchange(retained_core, nullptr));
      }
      api = {};
      const auto& directory = nexus11::AddonDirectory();
      const nexus11::BridgeDeviceLock section(immediate.Get());
      if (!section.OwnsSection()) return;
      const ngx_serial::PresentTurn turn(true);
      if (!turn.owns()) {
        publish.result = Phase::COLD;
        return;
      }
      const DirectCallScope direct;
      NgxLoadReport load;
      NVSDK_NGX_Parameter* capability = nullptr;
      auto result = NVSDK_NGX_Result_FAIL_NotInitialized;
      if (GetModuleHandleExW(0, L"_nvngx.dll", &retained_core)
          || GetModuleHandleExW(0, L"nvngx.dll", &retained_core)) {
        const auto resolve = [&](auto* target, const char* name) {
          *target = reinterpret_cast<std::remove_reference_t<decltype(*target)>>(GetProcAddress(retained_core, name));
          return *target != nullptr;
        };
        if (!resolve(&api.capabilities, "NVSDK_NGX_D3D11_GetCapabilityParameters")
            || !resolve(&api.allocate, "NVSDK_NGX_D3D11_AllocateParameters")
            || !resolve(&api.destroy, "NVSDK_NGX_D3D11_DestroyParameters")
            || !resolve(&api.scratch, "NVSDK_NGX_D3D11_GetScratchBufferSize")
            || !resolve(&api.create, "NVSDK_NGX_D3D11_CreateFeature")
            || !resolve(&api.evaluate, "NVSDK_NGX_D3D11_EvaluateFeature")
            || !resolve(&api.release, "NVSDK_NGX_D3D11_ReleaseFeature")) return;
        result = api.capabilities(&capability);
      }
      if (result == NVSDK_NGX_Result_FAIL_NotInitialized && capability == nullptr) {
        api = {};
        const RuntimePaths paths(directory);
        const NVSDK_NGX_FeatureCommonInfo info{
            .PathListInfo = paths.Info(),
            .LoggingInfo = {&ReceiveNgxLog, NVSDK_NGX_LOGGING_LEVEL_ON, true}};
        result = NVSDK_NGX_D3D11_Init_with_ProjectID("95f9bf23-1056-4aac-b5a7-da6e2644abf1", NVSDK_NGX_ENGINE_TYPE_CUSTOM,
                                                    NR_NEXUS_NAME, directory.c_str(), device.Get(), &info);
        owned = NVSDK_NGX_SUCCEED(result);
        if (owned) {
          shutdown = &NVSDK_NGX_D3D11_Shutdown1;
          result = api.capabilities(&capability);
        }
      }
      int available = 0;
      if (capability != nullptr) {
        if (NVSDK_NGX_SUCCEED(result)) {
          result = capability->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
          if (NVSDK_NGX_SUCCEED(result) && available) runtime_identity = ResolveRuntime(capability, load.runtime);
        }
        api.destroy(capability);
      }
      if (NVSDK_NGX_FAILED(result) || !available) {
        nexus11::Log(reshade::log::level::warning,
                     "DLSS SR D3D11 unavailable SDK=" + std::to_string(static_cast<uint32_t>(result)));
        return;
      }
      nexus11::Log(reshade::log::level::info, owned ? "DLSS SR D3D11 session=owned" : "DLSS SR D3D11 session=borrowed");
      publish.result = Phase::READY;
    } catch (...) {
      // Never let an SDK startup failure terminate the game.
    }
  }
};

// Stable addresses while a host callback is active. A process detach under
// loader lock never runs SDK shutdown or COM teardown.
struct RegistryDx11 {
  std::shared_mutex mutex;
  std::list<DeviceDx11>* devices = nullptr;
  bool pending = false;
};
inline RegistryDx11 registry11;

}  // namespace internal

inline bool HasDeviceDx11(const void* identity) noexcept {
  auto& registry = internal::registry11;
  std::shared_lock lock(registry.mutex);
  return registry.devices && std::ranges::any_of(*registry.devices, [identity](const auto& device) {
    return device.identity == identity;
  });
}

inline void RetireDx11(Source source, uintptr_t context) noexcept {
  auto& registry = internal::registry11;
  std::unique_lock lock(registry.mutex);
  if (!registry.devices) return;
  for (auto& device : *registry.devices) {
    for (auto& stream : device.streams) {
      if (stream.source == source && stream.context == context) {
        stream.retired = true;
        registry.pending = true;
      }
    }
  }
}

inline void CollectDx11() noexcept {
  namespace nexus = renodx::addons::dlss5::internal;
  using Phase = internal::DeviceDx11::Phase;
  const nexus::CallbackScope callback;
  if (!callback) return;
  auto& registry = internal::registry11;
  try {
    std::vector<internal::DeviceDx11*> owners;
    {
      std::unique_lock lock(registry.mutex);
      if (!registry.devices || (!registry.pending && enabled.load(std::memory_order_relaxed))) return;
      registry.pending = false;
      for (auto& device : *registry.devices) {
        const bool expired = device.phase.load(std::memory_order_acquire) == Phase::EXPIRED;
        if (expired || !enabled.load(std::memory_order_relaxed)) {
          for (auto& stream : device.streams) {
            stream.retired = true;
          }
        }
        if (expired || std::ranges::any_of(device.streams, &internal::StreamDx11::retired)) {
          owners.push_back(&device);
        }
      }
    }
    for (auto* device : owners) {
      const nexus::BridgeDeviceLock section(device->immediate.Get());
      const ngx_serial::PresentTurn turn(true);
      std::list<internal::StreamDx11> ready;
      if (!section.OwnsSection() || !turn.owns() || device->unproven) {
        std::unique_lock lock(registry.mutex);
        registry.pending = true;
        continue;
      }
      const auto completed = device->fence->GetCompletedValue();
      {
        std::unique_lock lock(registry.mutex);
        for (auto it = device->streams.begin(); it != device->streams.end();) {
          auto current = it++;
          if (!current->retired) continue;
          if (current->recording || completed == UINT64_MAX || completed < current->completion) {
            registry.pending = true;
            continue;
          }
          ready.splice(ready.end(), device->streams, current);
        }
      }
      for (auto& stream : ready) {
        stream.Release(device->api);
      }
      if (device->phase.load(std::memory_order_acquire) == Phase::EXPIRED && device->streams.empty()) {
        device->phase.store(Phase::COLD, std::memory_order_release);
      }
    }
  } catch (...) {
    std::unique_lock lock(registry.mutex);
    registry.pending = true;
  }
}

// Both operations run only after the add-on drained its callbacks. The
// private NR bridge's D3D12 fence cannot prove the game's D3D11 work done.
inline bool DrainDx11() noexcept {
  auto* devices = internal::registry11.devices;
  if (devices == nullptr) return true;
  for (auto& owner : *devices) {
    if (owner.phase.load(std::memory_order_acquire) == internal::DeviceDx11::Phase::STARTING) return false;
    if (owner.unproven) return false;
    if (owner.serial == 0) continue;
    if (owner.fence->GetCompletedValue() < owner.serial) {
      const internal::nexus11::BridgeDeviceLock section(owner.immediate.Get());
      if (!section.OwnsSection()) return false;
      owner.immediate->Flush();
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (event == nullptr) return false;
      const auto result = owner.fence->SetEventOnCompletion(owner.serial, event);
      const auto wait = (SUCCEEDED(result) ? WaitForSingleObject(event, 5000) : WAIT_FAILED);
      CloseHandle(event);
      if (wait != WAIT_OBJECT_0) return false;
    }
    const auto completed = owner.fence->GetCompletedValue();
    if (completed < owner.serial || completed == UINT64_MAX) return false;
  }
  return true;
}

inline void ShutdownDx11() noexcept {
  auto& registry = internal::registry11;
  std::unique_ptr<std::list<internal::DeviceDx11>> closed;
  {
    std::unique_lock lock(registry.mutex);
    closed.reset(std::exchange(registry.devices, nullptr));
    registry.pending = false;
  }
  if (!closed) return;
  for (auto& owner : *closed) {
    {
      const internal::nexus11::BridgeDeviceLock section(owner.immediate.Get());
      const ngx_serial::PresentTurn turn(true, ngx_serial::kGameWait);
      if (!section.OwnsSection() || !turn.owns()) {
        std::unique_lock lock(registry.mutex);
        registry.devices = closed.release();
        registry.pending = true;
        return;
      }
      for (auto& stream : owner.streams) {
        stream.Release(owner.api);
      }
      owner.streams.clear();
      const DirectCallScope direct;
      if (std::exchange(owner.owned, false) && NVSDK_NGX_FAILED(owner.shutdown(owner.device.Get()))) {
        internal::nexus11::Log(reshade::log::level::warning, "DLSS SR D3D11 shutdown failed");
      }
    }
    if (owner.retained_core) {
      FreeLibrary(std::exchange(owner.retained_core, nullptr));
    }
    owner.phase.store(internal::DeviceDx11::Phase::COLD, std::memory_order_release);
  }
}

inline DispatchResult DispatchDx11(const FrameDx11& input) noexcept {
  namespace nexus = renodx::addons::dlss5::internal;
  using Microsoft::WRL::ComPtr;
  using renodx::utils::directx::NativeFromReShadeProxy;
  using renodx::utils::directx::NativeIdentity;
  using Phase = internal::DeviceDx11::Phase;
  const auto settings = ReadSettings();
  if (!settings.enabled || input.source == Source::NATIVE || !input.context || !input.immediate
      || SourceScope::current != nullptr || InsideDirectCall() || !nexus::hooks_enabled.load()
      || !nexus::Dx11NativeRoute() || !nexus::D3D11OnlySession()) return DispatchResult::BYPASS;
  const nexus::CallbackScope callback;
  if (!callback) return DispatchResult::BYPASS;
  bool evaluating = false;
  try {
    auto frame = input;
    const auto inferred = QualityFromDimensions(frame.render_width, frame.render_height, frame.output_width, frame.output_height);
    if (inferred < 0 || !std::isfinite(frame.jitter_x) || !std::isfinite(frame.jitter_y)
        || !std::isfinite(frame.mv_scale_x) || frame.mv_scale_x == 0.f
        || !std::isfinite(frame.mv_scale_y) || frame.mv_scale_y == 0.f
        || !std::isfinite(frame.pre_exposure) || frame.pre_exposure <= 0.f
        || !std::isfinite(frame.exposure_scale) || frame.exposure_scale <= 0.f
        || !std::isfinite(frame.frame_time_ms) || frame.frame_time_ms < 0.f
        || frame.quality < -1 || frame.quality > NVSDK_NGX_PerfQuality_Value_DLAA) return DispatchResult::BYPASS;

    auto* context = frame.immediate;
    NativeFromReShadeProxy(&context);
    if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return DispatchResult::BYPASS;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    const auto* identity = NativeIdentity(device.Get());
    if (!identity || (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)) return DispatchResult::BYPASS;
    const nexus::BridgeDeviceLock section(context);
    if (!section.OwnsSection()) return DispatchResult::BYPASS;
    std::array<ID3D11Resource*, 6> resources{};
    size_t count = 0;
    const auto bind = [&](ResourceDx11* region, uint32_t width, uint32_t height, bool output = false) {
      if (!region->resource) return false;
      NativeFromReShadeProxy(&region->resource);
      if (std::ranges::find(resources, region->resource) != resources.end()) return false;
      resources[count++] = region->resource;
      ComPtr<ID3D11Texture2D> texture;
      if (FAILED(region->resource->QueryInterface(IID_PPV_ARGS(&texture)))) return false;
      ComPtr<ID3D11Device> origin;
      texture->GetDevice(&origin);
      if (NativeIdentity(origin.Get()) != identity) return false;
      D3D11_TEXTURE2D_DESC desc{};
      texture->GetDesc(&desc);
      return desc.ArraySize == 1 && desc.SampleDesc.Count == 1
          && desc.Width >= uint64_t(region->x) + width && desc.Height >= uint64_t(region->y) + height
          && (desc.BindFlags & (output ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_SHADER_RESOURCE)) != 0;
    };
    if (!bind(&frame.color, frame.render_width, frame.render_height)
        || !bind(&frame.depth, frame.render_width, frame.render_height)
        || !bind(&frame.motion, frame.motion_low_res ? frame.render_width : frame.output_width,
                 frame.motion_low_res ? frame.render_height : frame.output_height)
        || !bind(&frame.output, frame.output_width, frame.output_height, true)
        || (frame.exposure.resource && (frame.exposure.x || frame.exposure.y || !bind(&frame.exposure, 1, 1)))
        || (frame.bias.resource && !bind(&frame.bias, frame.render_width, frame.render_height))) return DispatchResult::BYPASS;

    auto& registry = internal::registry11;
    internal::DeviceDx11* owner = nullptr;
    {
      std::shared_lock lock(registry.mutex);
      if (registry.devices) {
        for (auto& candidate : *registry.devices) {
          if (candidate.identity == identity) {
            owner = &candidate;
            break;
          }
        }
      }
    }
    if (!owner) {
      // The immediate device section serializes creation for this device.
      // Keep driver calls outside the cross-device registry lock.
      ComPtr<ID3D11Device5> device5;
      ComPtr<ID3D11DeviceContext4> immediate;
      ComPtr<ID3DDeviceContextState> state;
      ComPtr<ID3D11Fence> fence;
      const auto level = device->GetFeatureLevel();
      if (FAILED(device.As(&device5)) || FAILED(context->QueryInterface(IID_PPV_ARGS(&immediate)))
          || FAILED(device5->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION,
                                                      __uuidof(ID3D11Device), nullptr, &state))
          || FAILED(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return DispatchResult::BYPASS;
      std::unique_lock lock(registry.mutex);
      if (!registry.devices) {
        registry.devices = new std::list<internal::DeviceDx11>;
      }
      owner = &registry.devices->emplace_back();
      owner->identity = identity;
      owner->device = std::move(device);
      owner->immediate = std::move(immediate);
      owner->private_state = std::move(state);
      owner->fence = std::move(fence);
    }
    const auto phase = owner->phase.load(std::memory_order_acquire);
    if (phase == Phase::COLD && fg::PinRuntimeCallback()) {
      owner->phase.store(Phase::STARTING, std::memory_order_release);
      try {
        std::thread worker(&internal::DeviceDx11::Open, owner);
        worker.detach();
      } catch (...) {
        owner->phase.store(Phase::COLD, std::memory_order_release);
      }
    }
    if (phase != Phase::READY || owner->unproven) return DispatchResult::BYPASS;
    int quality = (settings.quality >= 0 ? settings.quality : frame.quality);
    if (quality < 0 && !frame.dynamic_resolution) {
      quality = inferred;
    }
    const internal::KeyDx11 key{
        .width = (frame.dynamic_resolution ? 0 : frame.render_width),
        .height = (frame.dynamic_resolution ? 0 : frame.render_height),
        .output_width = frame.output_width, .output_height = frame.output_height, .quality = quality,
        .hdr = frame.hdr, .auto_exposure = frame.auto_exposure, .motion_low_res = frame.motion_low_res,
        .motion_jittered = frame.motion_jittered, .depth_inverted = frame.depth_inverted, .settings = settings};
    internal::StreamDx11* stream = nullptr;
    {
      std::unique_lock lock(registry.mutex);
      for (auto& candidate : owner->streams) {
        if (candidate.retired || candidate.source != frame.source || candidate.context != frame.context) continue;
        if (candidate.recording) return DispatchResult::BYPASS;
        if (candidate.key != key) {
          candidate.retired = true;
          registry.pending = true;
          continue;
        }
        if (candidate.failed || (candidate.retry_after_ns && nexus::SteadyNowNs() < candidate.retry_after_ns)) {
          return DispatchResult::BYPASS;
        }
        stream = &candidate;
        break;
      }
      if (!stream) {
        stream = &owner->streams.emplace_back(internal::StreamDx11{
            .source = frame.source, .context = frame.context, .key = key});
      }
      stream->recording = true;
    }
    struct Recording {
      internal::StreamDx11* stream;
      bool success = false;
      ~Recording() {
        std::unique_lock lock(internal::registry11.mutex);
        stream->recording = false;
        stream->reset = !success;
      }
    } recording{.stream = stream};
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return DispatchResult::BYPASS;
    {
      RuntimeLock lock(nexus::runtime_mutex);
      if (stream->handle) {
        if (!stream->token || stream->RegisteredTokenLocked() != stream->token) {
          // A replacement game handle at this address belongs to the game.
          stream->handle = nullptr;
          stream->token = 0;
          RetireDx11(frame.source, frame.context);
          return DispatchResult::BYPASS;
        }
      } else {
        bool hooked = false;
        for (int slot = 0; slot < nexus::kMaxNgxSlots; ++slot) {
          const auto& real = nexus::ngx11_slot_real[slot];
          if (nexus::ngx11_slot_used[slot] && !nexus::ngx11_slot_noncore[slot].load()
              && real.create && real.evaluate && real.release) {
            hooked = true;
            break;
          }
        }
        if (!hooked) return DispatchResult::BYPASS;
      }
    }
    auto& api = owner->api;
    const auto failure = [&](const char* stage, NVSDK_NGX_Result result) {
      nexus::Log(reshade::log::level::warning, std::string("DLSS SR D3D11 ") + stage
                                                   + " SDK=" + std::to_string(static_cast<uint32_t>(result)));
      if (owner->owned) return;
      if (result == NVSDK_NGX_Result_FAIL_UnableToInitializeFeature) {
        const DirectCallScope direct;
        NVSDK_NGX_Parameter* capability = nullptr;
        result = api.capabilities(&capability);
        if (capability) {
          api.destroy(capability);
          return;
        }
      }
      if (result != NVSDK_NGX_Result_FAIL_NotInitialized) return;
      std::unique_lock lock(registry.mutex);
      owner->phase.store(Phase::EXPIRED, std::memory_order_release);
      registry.pending = true;
    };
    const SourceScope source(frame.source, settings, UINT32_MAX, owner->runtime_identity);
    if (!stream->handle) {
      size_t bytes = 0;
      auto result = api.allocate(&stream->parameters);
      if (NVSDK_NGX_SUCCEED(result) && stream->parameters) {
        auto* params = stream->parameters;
        params->Set(NVSDK_NGX_Parameter_Width, frame.render_width);
        params->Set(NVSDK_NGX_Parameter_Height, frame.render_height);
        params->Set(NVSDK_NGX_Parameter_OutWidth, frame.output_width);
        params->Set(NVSDK_NGX_Parameter_OutHeight, frame.output_height);
        params->Set(NVSDK_NGX_Parameter_PerfQualityValue, quality >= 0 ? quality : inferred);
        params->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
        params->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
        params->Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 1);
        int flags = 0;
        if (frame.hdr) {
          flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
        }
        if (frame.auto_exposure) {
          flags |= NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
        }
        if (frame.motion_low_res) {
          flags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
        }
        if (frame.motion_jittered) {
          flags |= NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
        }
        if (frame.depth_inverted) {
          flags |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
        }
        params->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, flags);
        ApplySettings(params, settings);
        result = api.scratch(NVSDK_NGX_Feature_SuperSampling, params, &bytes);
        if (NVSDK_NGX_SUCCEED(result) && bytes && bytes <= UINT_MAX - 3u) {
          const D3D11_BUFFER_DESC desc{
              .ByteWidth = (static_cast<UINT>(bytes) + 3u) & ~3u,
              .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
              .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS};
          if (SUCCEEDED(owner->device->CreateBuffer(&desc, nullptr, &stream->scratch))) {
            params->Set(NVSDK_NGX_Parameter_Scratch, static_cast<ID3D11Resource*>(stream->scratch.Get()));
            params->Set(NVSDK_NGX_Parameter_Scratch_SizeInBytes, static_cast<unsigned long long>(bytes));
          }
        }
      }
      if (NVSDK_NGX_FAILED(result) || !stream->parameters || (bytes && !stream->scratch)) {
        stream->Release(api);
        stream->prepare_delay_ns = std::clamp(2 * stream->prepare_delay_ns, nexus::kFeatureRetryFirstNs, nexus::kFeatureRetryMaxNs);
        stream->retry_after_ns = nexus::SteadyNowNs() + stream->prepare_delay_ns;
        failure("parameters or scratch unavailable", result);
        return DispatchResult::BYPASS;
      }
      stream->retry_after_ns = 0;
    }

    // Protect every binding, including the game's graphics pipeline, from
    // both NGX calls and any NR work the existing D3D11 detour accepts.
    struct Restore {
      internal::DeviceDx11* owner;
      internal::StreamDx11* stream;
      ComPtr<ID3DDeviceContextState> previous;
      ~Restore() {
        owner->immediate->ClearState();
        owner->immediate->SwapDeviceContextState(previous.Get(), nullptr);
        stream->completion = ++owner->serial;
        if (FAILED(owner->immediate->Signal(owner->fence.Get(), stream->completion))) {
          owner->unproven = true;
          nexus::Log(reshade::log::level::warning, "DLSS SR D3D11 could not signal GPU completion");
        }
      }
    } restore{.owner = owner, .stream = stream};
    owner->immediate->SwapDeviceContextState(owner->private_state.Get(), &restore.previous);
    auto* params = stream->parameters;
    if (!stream->handle) {
      const auto created = api.create(context, NVSDK_NGX_Feature_SuperSampling, params, &stream->handle);
      if (NVSDK_NGX_FAILED(created) || !stream->handle) {
        stream->failed = true;
        failure("create failed", created);
        return DispatchResult::BYPASS;
      }
      RuntimeLock lock(nexus::runtime_mutex);
      stream->token = stream->RegisteredTokenLocked();
      if (!stream->token) {
        stream->failed = true;
        nexus::Log(reshade::log::level::warning, "DLSS SR D3D11 creation did not reach the NGX observer");
        return DispatchResult::BYPASS;
      }
    }
    params->Set(NVSDK_NGX_Parameter_Color, frame.color.resource);
    params->Set(NVSDK_NGX_Parameter_Output, frame.output.resource);
    params->Set(NVSDK_NGX_Parameter_MotionVectors, frame.motion.resource);
    params->Set(NVSDK_NGX_Parameter_Depth, frame.depth.resource);
    params->Set(NVSDK_NGX_Parameter_ExposureTexture, frame.exposure.resource);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask, frame.bias.resource);
    params->Set(NVSDK_NGX_Parameter_MV_Scale_X, frame.mv_scale_x);
    params->Set(NVSDK_NGX_Parameter_MV_Scale_Y, frame.mv_scale_y);
    params->Set(NVSDK_NGX_Parameter_Jitter_Offset_X, frame.jitter_x);
    params->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, frame.jitter_y);
    params->Set(NVSDK_NGX_Parameter_Sharpness, 0.f);
    params->Set(NVSDK_NGX_Parameter_Reset, int(frame.reset || stream->reset));
    params->Set(NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, frame.frame_time_ms);
    params->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, frame.pre_exposure);
    params->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, frame.exposure_scale);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, frame.color.x);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, frame.color.y);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, frame.motion.x);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, frame.motion.y);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, frame.depth.x);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, frame.depth.y);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_SubrectBase_X, frame.bias.x);
    params->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_SubrectBase_Y, frame.bias.y);
    params->Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, frame.output.x);
    params->Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y, frame.output.y);
    params->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, frame.render_width);
    params->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, frame.render_height);
    evaluating = true;
    const auto result = api.evaluate(context, stream->handle, params, nullptr);
    if (NVSDK_NGX_FAILED(result)) {
      stream->failed = true;
      failure("evaluate failed", result);
      return DispatchResult::FAILED;
    }
    recording.success = true;
    return DispatchResult::SUCCESS;
  } catch (...) {
    return evaluating ? DispatchResult::FAILED : DispatchResult::BYPASS;
  }
}

}  // namespace renodx::addons::dlss5::sr
