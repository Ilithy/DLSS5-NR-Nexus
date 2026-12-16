/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <utility>

#include "../direct_call.hpp"
#include "../fg_frame.hpp"
#include "../submission_tracker.hpp"
#include "../temporal/native_dlaa_session.hpp"
#include "frame_dx12.hpp"
#include "ngx_report.hpp"
#include "policy.hpp"

namespace renodx::addons::dlss5::sr {

namespace internal {

namespace nexus = renodx::addons::dlss5::internal;

static_assert(QualityFromDimensions(1920, 1080, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_DLAA);
static_assert(QualityFromDimensions(1280, 720, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_MaxQuality);
static_assert(QualityFromDimensions(1114, 626, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_Balanced);
static_assert(QualityFromDimensions(960, 540, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_MaxPerf);
static_assert(QualityFromDimensions(640, 360, 1920, 1080) == NVSDK_NGX_PerfQuality_Value_UltraPerformance);

struct FeatureKeyDx12 {
  const void* device = nullptr;
  uint32_t fixed_width = 0, fixed_height = 0;
  uint32_t output_width = 0, output_height = 0;
  GameMode game_mode = GameMode::UNKNOWN;
  bool hdr = false, auto_exposure = false, motion_low_res = false, motion_jittered = false, depth_inverted = false;
  Settings settings;
  bool operator==(const FeatureKeyDx12&) const = default;
};

struct StreamDx12 {
  Source source = Source::NATIVE;
  uintptr_t context = 0;
  FeatureKeyDx12 key;
  std::shared_ptr<native_dlaa::SessionDx12> session;
  native_dlaa::ContextDx12* dlss = nullptr;
  uint64_t binding = 0;
  std::shared_ptr<submission::RecordingStatus> creation;
  std::shared_ptr<submission::RecordingStatus> last_recording;
  bool recording = false;
  bool retired = false;
  bool reset = true;
  bool failed = false;
  int64_t prepare_delay_ns = 0;
  int64_t retry_after_ns = 0;
  const char* reason = nullptr;

  // Caller holds runtime_mutex. A game Shutdown can skip ReleaseFeature
  // and leave a later, unrelated feature at exactly the same address.
  uint64_t RegisteredTokenLocked() const {
    const auto* handle = dlss->feature;
    const auto found = nexus::create_contracts.find(handle);
    if (found == nexus::create_contracts.end() || found->second.sr_binding.source != source
        || !nexus::CreatedSrHandle(handle)) return 0;
    return found->second.sr_binding.token;
  }

  DispatchResult Report(const char* message, std::optional<NVSDK_NGX_Result> result = {},
                        DispatchResult action = DispatchResult::BYPASS, HRESULT hresult = S_OK) {
    if (reason != message) {
      reason = message;
      const bool error = FAILED(hresult) || (result && NVSDK_NGX_FAILED(*result));
      nexus::Log(error ? reshade::log::level::warning : reshade::log::level::info,
          std::string("DLSS SR ") + (source == Source::FFX ? "FFX" : "XeSS") + ": " + message
              + (FAILED(hresult) ? " HRESULT=" + std::to_string(static_cast<uint32_t>(hresult))
                                 : result ? " SDK=" + std::to_string(static_cast<uint32_t>(*result)) : ""));
    }
    return action;
  }
};

// Keep the SDK owner until the device's NR features have also retired. A
// game may destroy its upscaler while a previous list can still be replayed.
struct DevicesDx12 {
  struct Device {
    const void* identity;
    std::shared_ptr<native_dlaa::SessionDx12> session;
    std::weak_ptr<native_dlaa::SessionDx12> draining;
  };
  std::list<Device> sessions;
  std::list<StreamDx12> streams;
};
struct RegistryDx12 {
  std::shared_mutex mutex;
  // Destruction is explicit, after the host drain. A process detach under
  // loader lock must never run SessionDx12's asynchronous shutdown.
  DevicesDx12* devices = nullptr;

  void Collect(bool shutdown) {
    // MSVC allocates a sentinel for even an empty std::list. The ordinary
    // Present path should not pay for one when no stream is being retired.
    std::optional<std::list<StreamDx12>> pending;
    {
      std::unique_lock lock(mutex);
      if (devices == nullptr) return;
      auto& streams = devices->streams;
      for (auto it = streams.begin(); it != streams.end();) {
        auto current = it++;
        if (shutdown || !enabled.load(std::memory_order_relaxed)) current->retired = true;
        if (current->retired && !current->recording
            && (shutdown || submission::ResourceReleasable(current->dlss))) {
          if (!pending) pending.emplace();
          pending->splice(pending->end(), streams, current);
        }
      }
    }
    if (pending) {
      const ngx_serial::PresentTurn turn(true);
      if (turn.owns()) {
        for (auto it = pending->begin(); it != pending->end();) {
          auto current = it++;
          auto& stream = *current;
          if (stream.binding != 0) {
            // During Shutdown, source hooks may already be disarmed. Drop
            // only this translated generation before DirectCallScope frees
            // its own SDK handle, even if the same address was later reused.
            RuntimeLock lock(nexus::runtime_mutex);
            if (stream.RegisteredTokenLocked() == stream.binding) {
              nexus::ForgetSourceHandleLocked(stream.dlss->feature);
            } else {
              stream.dlss->feature = nullptr;
            }
            stream.binding = 0;
          }
          const auto status = native_dlaa::ContextDx12::Destroy(&stream.dlss);
          if (status.result != native_dlaa::Result::READY && status.result != native_dlaa::Result::BUSY) {
            stream.Report(status.reason, status.sdk);
          }
          if (status.RetirementComplete()) pending->erase(current);
        }
      }
    }
    std::unique_ptr<DevicesDx12> closed;
    if (shutdown || (pending && !pending->empty())) {
      std::unique_lock lock(mutex);
      if (pending) devices->streams.splice(devices->streams.end(), *pending);
      if (shutdown && devices->streams.empty()) closed.reset(std::exchange(devices, nullptr));
    }
  }
};

static RegistryDx12 registry;

}  // namespace internal

inline void CollectDx12() noexcept {
  const internal::nexus::CallbackScope callback;
  if (callback) internal::registry.Collect(false);
}

inline bool HasDeviceDx12(const void* identity) noexcept {
  auto& registry = internal::registry;
  std::shared_lock lock(registry.mutex);
  return registry.devices != nullptr && std::ranges::any_of(registry.devices->sessions, [identity](const auto& device) {
    return device.identity == identity;
  });
}

inline void RetireDx12(Source source, uintptr_t context) noexcept {
  const internal::nexus::CallbackScope callback;
  if (!callback) return;
  auto& registry = internal::registry;
  {
    std::unique_lock lock(registry.mutex);
    if (registry.devices == nullptr) return;
    for (auto& stream : registry.devices->streams) {
      if (stream.source == source && stream.context == context) stream.retired = true;
    }
  }
  registry.Collect(false);
}

// Called only after the add-on's callback drain, TeardownProof and NR release.
inline void ShutdownDx12() noexcept {
  internal::registry.Collect(true);
}

inline DispatchResult DispatchDx12(const FrameDx12& input) noexcept {
  namespace nexus = renodx::addons::dlss5::internal;
  using renodx::utils::directx::NativeFromReShadeProxy;
  using renodx::utils::directx::NativeIdentity;
  const auto settings = ReadSettings();
  if (!settings.enabled || input.source == Source::NATIVE || input.context == 0
      || SourceScope::current != nullptr || InsideDirectCall()) return DispatchResult::BYPASS;
  const nexus::CallbackScope callback;
  if (!callback) return DispatchResult::BYPASS;
  bool evaluating = false;
  try {
    auto frame = input;
    auto* commands = frame.command_list;
    if (!nexus::IsSupportedInjectionCommandList(commands) || !nexus::queue_tracking_active.load()) {
      return DispatchResult::BYPASS;
    }
    // Keep the game's exact interface. In particular, an NGX Core started
    // on ReShade's device binds proxy descriptor heaps, which only the
    // corresponding proxy list can translate for D3D12.
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return DispatchResult::BYPASS;
    const auto* identity = NativeIdentity(device.Get());
    if (identity == nullptr) return DispatchResult::BYPASS;
    if (nexus::teardown_pending.load(std::memory_order_acquire)) {
      RuntimeLock lock(nexus::runtime_mutex);
      if (nexus::NrWaitsForTeardown(commands)) return DispatchResult::BYPASS;
    }

    // Dynamic subrect changes reuse the feature. Only the game's actual
    // mode belongs in this key, never a queried or configured render ratio.
    const internal::FeatureKeyDx12 key{
        .device = device.Get(), .fixed_width = (frame.dynamic_resolution ? 0 : frame.render_width),
        .fixed_height = (frame.dynamic_resolution ? 0 : frame.render_height),
        .output_width = frame.output_width, .output_height = frame.output_height,
        .game_mode = frame.game_mode, .hdr = frame.hdr, .auto_exposure = frame.auto_exposure,
        .motion_low_res = frame.motion_low_res, .motion_jittered = frame.motion_jittered,
        .depth_inverted = frame.depth_inverted, .settings = settings};
    auto& registry = internal::registry;
    internal::StreamDx12* stream = nullptr;
    {
      std::unique_lock lock(registry.mutex);
      if (registry.devices == nullptr) registry.devices = new internal::DevicesDx12;
      auto& devices = *registry.devices;
      for (auto& candidate : devices.streams) {
        if (candidate.retired || candidate.source != frame.source || candidate.context != frame.context) continue;
        if (candidate.recording) {
          candidate.retired = true;
          return DispatchResult::BYPASS;
        }
        if (candidate.key != key || (candidate.creation != nullptr && candidate.creation->closed.load()
                                     && !candidate.creation->submitted.load())) {
          candidate.retired = true;
          continue;
        }
        // Reject this generation after a real SDK failure. Calling the
        // original on later frames is safe; retry on a new feature key.
        if (candidate.failed) return DispatchResult::BYPASS;
        if (candidate.retry_after_ns != 0 && nexus::SteadyNowNs() < candidate.retry_after_ns) return DispatchResult::BYPASS;
        stream = &candidate;
        break;
      }
      if (stream == nullptr) {
        auto session = std::ranges::find_if(devices.sessions, [identity](const auto& entry) {
          return entry.identity == identity;
        });
        if (session != devices.sessions.end() && !session->session) {
          // The game's old Core was lost. Wait for retained recordings
          // and any independent DLAA owner before resolving it again.
          if (!session->draining.expired()) return DispatchResult::BYPASS;
          devices.sessions.erase(session);
          session = devices.sessions.end();
        }
        if (session == devices.sessions.end()) {
          auto owner = native_dlaa::SessionDx12::ForDevice(identity);
          if (!owner) return DispatchResult::BYPASS;
          session = devices.sessions.emplace(devices.sessions.end(), identity, std::move(owner));
        }
        stream = &devices.streams.emplace_back(internal::StreamDx12{
            .source = frame.source, .context = frame.context, .key = key, .session = session->session});
      }
      stream->recording = true;
    }
    struct Recording {
      internal::StreamDx12* stream;
      bool success = false;
      bool retire = false;
      ~Recording() {
        std::unique_lock lock(internal::registry.mutex);
        stream->reset = !success;
        if (retire) stream->retired = true;
        stream->recording = false;
      }
    } recording{stream};

    if (frame.render_width == 0 || frame.render_height == 0
        || frame.render_width > frame.output_width || frame.render_height > frame.output_height
        || !std::isfinite(frame.jitter_x) || !std::isfinite(frame.jitter_y)
        || !std::isfinite(frame.mv_scale_x) || frame.mv_scale_x == 0.f
        || !std::isfinite(frame.mv_scale_y) || frame.mv_scale_y == 0.f
        || !std::isfinite(frame.pre_exposure) || frame.pre_exposure <= 0.f
        || !std::isfinite(frame.exposure_scale) || frame.exposure_scale <= 0.f
        || !std::isfinite(frame.frame_time_ms) || frame.frame_time_ms < 0.f) {
      return stream->Report("invalid_input");
    }
    native_dlaa::Status status{.result = native_dlaa::Result::BUSY, .reason = "initializing"};
    auto* runtime = stream->session->Read(&status);
    if (runtime == nullptr) {
      if (!stream->session->Started() && fg::PinRuntimeCallback()) {
        HMODULE core = GetModuleHandleW(L"_nvngx.dll");
        if (core == nullptr) core = GetModuleHandleW(L"nvngx.dll");
        // A loaded Core can be used only if its real SR capability query
        // succeeds. CreateFeature must still accept this exact device/list.
        // A Nexus Streamline output opens the Core on the physical queue's
        // device. ReShade lists expect translated heaps, whereas that Core
        // binds native GPU handles. Use its matching list and resources below.
        auto* recording_device = device.Get();
        auto* underlying = recording_device;
        if (core != nullptr && NativeFromReShadeProxy(&underlying)
            && temporal_backend::standalone_xefg::streamline::Host::UsesNgxDevice(underlying)) {
          recording_device = underlying;
        }
        stream->session->Start({
            .device = recording_device, .game_core = core, .owns_device_startup = core == nullptr,
            .application_data = nexus::AddonDirectory(),
            .identify_device = +[](IUnknown* object) noexcept -> const void* { return NativeIdentity(object); },
            .may_initialize = +[] {
              return GetModuleHandleW(L"_nvngx.dll") == nullptr && GetModuleHandleW(L"nvngx.dll") == nullptr;
            }, .initialize_if_missing = true, .owned_log = &ReceiveNgxLog});
      }
      if (status.result == native_dlaa::Result::BUSY) {
        // Observe any Reset during asynchronous Core startup. Admission
        // still requires a complete restore target on the actual list.
        nexus::InstallCommandListStateHooks(commands);
        return stream->Report(status.reason);
      }
      return stream->Report(status.reason, status.sdk);
    }
    if (runtime->device_identity != identity) return stream->Report("wrong_device");
    // Estimated DLAA or Streamline can start NGX on the underlying
    // device first. In that case use the same list's native interface,
    // after checking it against the SDK's actual recording device.
    const bool native_recording = runtime->device.Get() != device.Get();
    if (native_recording && (!NativeFromReShadeProxy(&commands) || !runtime->CanRecord(commands))) {
      return stream->Report("different_command_device_interface");
    }

    const bool compute = commands->GetType() == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    std::array<D3D12_RESOURCE_BARRIER, 6> barriers{};
    UINT count = 0;
    std::array<ID3D12Resource*, 6> resources{};
    size_t resource_count = 0;
    const auto bind = [&](ResourceDx12* input, uint32_t width, uint32_t height, bool output = false) {
      auto* resource = input->resource;
      if (resource == nullptr) return false;
      auto* native_resource = resource;
      NativeFromReShadeProxy(&native_resource);
      if (!runtime->Owns(resource) || std::ranges::find(resources, native_resource) != resources.end()) return false;
      if (native_recording) input->resource = resource = native_resource;
      resources[resource_count++] = native_resource;
      const auto description = resource->GetDesc();
      if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
          || description.SampleDesc.Count != 1 || description.DepthOrArraySize != 1
          || description.Width < uint64_t(input->x) + width || description.Height < uint64_t(input->y) + height
          || (output ? (description.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0
                     : (description.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0)) return false;
      const auto target = (output ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      constexpr auto COMPUTE_STATES = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                                    | D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_COPY_DEST;
      if (input->state == UINT_MAX || (compute && (input->state & ~COMPUTE_STATES) != 0)) return false;
      if (input->state != target) {
        barriers[count++] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                             .Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, input->state, target}};
      }
      return true;
    };
    if (!bind(&frame.color, frame.render_width, frame.render_height)
        || !bind(&frame.motion, (frame.motion_low_res ? frame.render_width : frame.output_width),
                 (frame.motion_low_res ? frame.render_height : frame.output_height))
        || !bind(&frame.depth, frame.render_width, frame.render_height)
        || !bind(&frame.output, frame.output_width, frame.output_height, true)
        || (frame.exposure.resource != nullptr
            && (frame.exposure.x != 0 || frame.exposure.y != 0 || !bind(&frame.exposure, 1, 1)))
        || (frame.bias.resource != nullptr && !bind(&frame.bias, frame.render_width, frame.render_height))) {
      return stream->Report("resource_or_region_mismatch");
    }

    const SourceScope scope(frame.source, settings, frame.output.state, runtime->runtime_identity, frame.game_mode);
    nexus::ComputeStateEnvelope state(frame.command_list);
    state.StopCapture();
    if (!state.CanInject()) return stream->Report("awaiting_command_list_reset");
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return stream->Report("ngx_busy");
    const auto check_borrow = [&](NVSDK_NGX_Result result) {
      if (runtime->initialized_here) return;
      if (result == NVSDK_NGX_Result_FAIL_UnableToInitializeFeature) {
        // After a game's Shutdown1 even parameter allocation and scratch
        // sizing can still succeed. A feature failure alone says nothing
        // about ownership, so ask the same Core under the same NGX turn.
        const DirectCallScope direct;
        NVSDK_NGX_Parameter* capability = nullptr;
        result = runtime->api.capabilities(&capability);
        if (capability != nullptr) {
          runtime->api.destroy_parameters(capability);
          return;
        }
        if (result == NVSDK_NGX_Result_FAIL_NotInitialized) stream->Report("borrowed_core_not_initialized", result);
      }
      if (result != NVSDK_NGX_Result_FAIL_NotInitialized) return;
      // Invalidate only this borrowed generation. Streams still own the
      // session until Collect proves GPU completion. The next generation
      // must pass the usual public capability query before any SDK Init.
      std::unique_lock lock(registry.mutex);
      for (auto& owner : registry.devices->sessions) {
        if (owner.session != stream->session) continue;
        owner.draining = owner.session;
        owner.session.reset();
        for (auto& candidate : registry.devices->streams) {
          if (candidate.session == stream->session) candidate.retired = true;
        }
        break;
      }
    };
    if (stream->dlss == nullptr) {
      bool hooked = false;
      {
        RuntimeLock lock(nexus::runtime_mutex);
        for (int slot = 0; slot < nexus::kMaxNgxSlots; ++slot) {
          const auto& real = nexus::ngx_slot_real[slot];
          if (nexus::ngx_slot_used[slot] && !nexus::ngx_slot_noncore[slot].load()
              && real.create != nullptr && real.evaluate != nullptr && real.release != nullptr) {
            hooked = true;
            break;
          }
        }
      }
      if (!hooked) return stream->Report("awaiting_ngx_hooks");
#if defined(NR_NEXUS_DEV_CONTROL)
      auto* native_commands = frame.command_list;
      auto* native_device = device.Get();
      const bool proxy_commands = NativeFromReShadeProxy(&native_commands);
      const bool proxy_device = NativeFromReShadeProxy(&native_device);
      std::ostringstream diagnostics;
      diagnostics << "DLSS SR Create source=" << (frame.source == Source::FFX ? "FFX" : "XeSS")
                  << " session=" << (runtime->initialized_here ? "owned" : "borrowed")
                  << " input_list=" << frame.command_list << " list_proxy=" << proxy_commands
                  << " recording_list=" << commands
                  << " input_device=" << device.Get() << " device_proxy=" << proxy_device
                  << " create_device=" << runtime->device.Get()
                  << " native_list=" << native_commands << " native_device=" << native_device
                  << " restore_list=" << state.command_list
                  << " shadow_proxy=" << nexus::cmd_hooks_on_reshade_proxy.load(std::memory_order_relaxed);
      nexus::Log(reshade::log::level::info, diagnostics.str());
#endif
      status = native_dlaa::ContextDx12::Create(runtime, {
          .width = frame.render_width, .height = frame.render_height, .hdr = frame.hdr,
          .depth_inverted = frame.depth_inverted, .motion_low_resolution = frame.motion_low_res,
          .motion_includes_jitter = frame.motion_jittered, .auto_exposure = frame.auto_exposure},
          &stream->dlss, native_dlaa::ContextDx12::ScratchAllocation::INLINE, [&](NVSDK_NGX_Parameter* params) {
            params->Set(NVSDK_NGX_Parameter_OutWidth, frame.output_width);
            params->Set(NVSDK_NGX_Parameter_OutHeight, frame.output_height);
            params->Set(NVSDK_NGX_Parameter_PerfQualityValue,
                        QualityFromDimensions(frame.render_width, frame.render_height, frame.output_width, frame.output_height));
            ApplySettings(params, settings);
          });
      if (status.result != native_dlaa::Result::READY) {
        check_borrow(status.sdk);
        // No commands were recorded. Retry recoverable allocation or
        // scratch failures on the existing NR feature retry schedule.
        if (status.result != native_dlaa::Result::BUSY) {
          stream->prepare_delay_ns = std::clamp(2 * stream->prepare_delay_ns,
                                                nexus::kFeatureRetryFirstNs, nexus::kFeatureRetryMaxNs);
          stream->retry_after_ns = nexus::SteadyNowNs() + stream->prepare_delay_ns;
        }
        return stream->Report(status.reason, status.sdk, DispatchResult::BYPASS, status.hresult);
      }
      stream->retry_after_ns = 0;
    }
    auto* dlss = stream->dlss;
    if (dlss->feature != nullptr) {
      RuntimeLock lock(nexus::runtime_mutex);
      if (stream->binding == 0 || stream->RegisteredTokenLocked() != stream->binding) {
        // The new owner may release its handle before our next Collect.
        // Disown the address now, before tracking a use or writing output.
        dlss->feature = nullptr;
        stream->binding = 0;
        recording.retire = true;
        return stream->Report("stale_feature_generation");
      }
    }
    submission::TrackUse(frame.command_list, dlss, submission::UseKind::kProvider);
    const auto current = submission::ObserveRecording(frame.command_list);
    if (dlss->feature == nullptr) {
      // The runtime may record commands even on a failed create. Retain the
      // scratch/parameters and restore the game's compute bindings either way.
      state.MarkInjectionCommandsRecorded();
      stream->creation = current;
      const nexus::NgxRuntimeCommandScope runtime_commands;
      status = dlss->RecordFeatureCreate(commands);
      if (status.result != native_dlaa::Result::READY) {
        check_borrow(status.sdk);
        stream->failed = true;
        return stream->Report(status.reason, status.sdk);
      }
      RuntimeLock lock(nexus::runtime_mutex);
      stream->binding = stream->RegisteredTokenLocked();
      if (stream->binding == 0) {
        stream->failed = true;
        return stream->Report("unobserved_ngx_create");
      }
    }
    const bool reset = frame.reset || stream->reset || (stream->last_recording != nullptr
        && stream->last_recording->closed.load() && !stream->last_recording->submitted.load());
    stream->last_recording = current;
    state.MarkInjectionCommandsRecorded();
    if (count != 0) commands->ResourceBarrier(count, barriers.data());
    if (frame.output.state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
      // There was no transition to order an earlier UAV clear or write.
      nexus::UavBarrier(commands, frame.output.resource);
    }
    struct Restore {
      ID3D12GraphicsCommandList* commands;
      ID3D12Resource* output;
      D3D12_RESOURCE_BARRIER* barriers;
      UINT count;
      ~Restore() {
        nexus::UavBarrier(commands, output);
        for (UINT i = 0; i < count; ++i) {
          auto& transition = barriers[i].Transition;
          std::swap(transition.StateBefore, transition.StateAfter);
        }
        if (count != 0) commands->ResourceBarrier(count, barriers);
      }
    } restore{commands, frame.output.resource, barriers.data(), count};
    evaluating = true;
    const auto result = dlss->EvaluateFeature({
        .commands = commands, .color = frame.color.resource, .motion = frame.motion.resource,
        .depth = frame.depth.resource, .output = frame.output.resource, .exposure = frame.exposure.resource,
        .bias_current_color = frame.bias.resource, .color_x = frame.color.x, .color_y = frame.color.y,
        .motion_x = frame.motion.x, .motion_y = frame.motion.y, .depth_x = frame.depth.x, .depth_y = frame.depth.y,
        .output_x = frame.output.x, .output_y = frame.output.y, .bias_x = frame.bias.x, .bias_y = frame.bias.y,
        .motion_scale_x = frame.mv_scale_x, .motion_scale_y = frame.mv_scale_y,
        .jitter_x = frame.jitter_x, .jitter_y = frame.jitter_y,
        .pre_exposure = frame.pre_exposure, .exposure_scale = frame.exposure_scale, .delta_ms = frame.frame_time_ms},
        frame.render_width, frame.render_height, reset);
    if (NVSDK_NGX_FAILED(result)) {
      check_borrow(result);
      stream->failed = true;
      return stream->Report("evaluate_failed", result, DispatchResult::FAILED);
    }
    recording.success = true;
    return stream->Report("evaluate_accepted", result, DispatchResult::SUCCESS);
  } catch (...) {
    return (evaluating ? DispatchResult::FAILED : DispatchResult::BYPASS);
  }
}

}  // namespace renodx::addons::dlss5::sr
