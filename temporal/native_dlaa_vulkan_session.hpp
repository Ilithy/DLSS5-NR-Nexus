/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included in the Vulkan owner namespace after native device and NGX identity.
using DlaaRuntime = native_dlaa::RuntimeVk;
using DlaaStatus = native_dlaa::StatusVk;
using DlaaResult = native_dlaa::ResultVk;

struct NativeDlaaDeviceLease {
  std::shared_ptr<NativeWsiDevice> owner;
  HMODULE held_game_core = nullptr;

  ~NativeDlaaDeviceLease() {
    if (held_game_core != nullptr) FreeLibrary(held_game_core);
  }
};

struct NativeDlaaSession {
  std::shared_mutex mutex;
  std::latch startup_finished{1};
  DlaaStatus status{.result = DlaaResult::BUSY, .reason = "official_vulkan_sr_initializing"};
  std::shared_ptr<DlaaRuntime> runtime;
  std::shared_ptr<std::atomic_bool> current = std::make_shared<std::atomic_bool>(true);
  bool retiring = false;  // native_dlaa_sessions_mutex
};

inline std::shared_mutex native_dlaa_sessions_mutex;
inline std::unordered_map<VkDevice, std::shared_ptr<NativeDlaaSession>> native_dlaa_sessions;
inline std::atomic_bool native_dlaa_global_shutdown{false};
inline std::atomic_uint64_t native_sr_retirement_failures{0};

inline void NoteSuperSamplingRetirementFailure(const DlaaStatus& status) noexcept {
  native_sr_retirement_failures.fetch_add(1, std::memory_order_relaxed);
  GuardHook([&] {
    Log(reshade::log::level::warning, std::string("Vulkan SR retirement failed: ") + status.reason
        + " sdk=" + std::to_string(static_cast<uint32_t>(status.sdk)));
  });
}

inline std::shared_ptr<DlaaRuntime> AcquireSuperSampling(VkDevice device, VkQueue game_queue,
                                                       DlaaStatus* status) noexcept {
  if (status == nullptr) return nullptr;
  *status = {.result = DlaaResult::UNSUPPORTED, .reason = "vulkan_dlaa_not_requested"};
  if (!hooks_enabled.load(std::memory_order_relaxed)) return nullptr;
  try {
    const auto owner = NativeWsiDeviceFor(device);
    if (owner == nullptr || game_queue == VK_NULL_HANDLE || owner->dispatch.game_queue != game_queue) {
      status->reason = "vulkan_dlaa_queue_unconfirmed";
      return nullptr;
    }
    using Availability = temporal::vulkan::DlaaDeviceAvailability;
    switch (owner->dispatch.dlaa) {
      case Availability::NOT_REQUESTED: status->reason = "vulkan_dlaa_requires_device_restart"; return nullptr;
      case Availability::DISCOVERY_UNAVAILABLE: status->reason = "vulkan_dlaa_extensions_unconfirmed"; return nullptr;
      case Availability::UNAVAILABLE: status->reason = "vulkan_dlaa_device_unsupported"; return nullptr;
      case Availability::READY: break;
    }
    if (!owner->sr_loader_ready.load(std::memory_order_acquire)) {
      status->reason = "vulkan_dlaa_loader_context_unconfirmed";
      return nullptr;
    }
    if (!owner->sr_worker_available) {
      status->reason = "vulkan_dlaa_worker_unavailable";
      return nullptr;
    }
    std::unique_lock sessions(native_dlaa_sessions_mutex, std::try_to_lock);
    if (!sessions.owns_lock()) {
      *status = {.result = DlaaResult::BUSY, .reason = "vulkan_dlaa_session_busy"};
      return nullptr;
    }
    if (native_dlaa_global_shutdown.load(std::memory_order_acquire) || owner->SrBlocked()) {
      status->reason = "vulkan_dlaa_device_retiring";
      return nullptr;
    }
    auto& session = native_dlaa_sessions[device];
    if (session && session->retiring) {
      status->reason = "vulkan_dlaa_device_retiring";
      return nullptr;
    }
    if (session == nullptr) {
      session = std::make_shared<NativeDlaaSession>();
      try {
        std::thread worker([session = session, owner, game_queue] {
          DlaaStatus startup{.result = DlaaResult::BUSY, .reason = "vulkan_dlaa_device_retiring"};
          std::shared_ptr<DlaaRuntime> opened;
          try {
            // Same session lock as the game Init/Shutdown hooks. No render,
            // queue or runtime_mutex ownership is carried to this worker.
            const auto& directory = AddonDirectory();
            while (!native_dlaa_global_shutdown.load(std::memory_order_acquire)
                   && !owner->SrBlocked()
                   && !shutting_down.load(std::memory_order_acquire)) {
              const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds(25));
              if (!turn.owns()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
                continue;
              }
              const auto& native = owner->dispatch;
              const auto& loader = owner->sr_loader;
              GameSrSession game;
              {
                std::lock_guard lock(context_mutex);
                if (const auto it = game_sr_sessions.find(native.device); it != game_sr_sessions.end()) {
                  game = it->second;
                }
              }
              if (owner->SrBlocked()) break;
              auto lease = std::make_shared<NativeDlaaDeviceLease>();
              lease->owner = owner;
              auto ownership = native_dlaa::OwnershipVk::INITIALIZE_OWNED_DEVICE;
              auto api = native_dlaa::ApiVk::Sdk();
              if (game.core != nullptr) {
                if (game.instance != loader.instance || game.physical != loader.physical) {
                  startup = {.result = DlaaResult::UNSUPPORTED, .reason = "vulkan_game_sr_identity_unconfirmed"};
                  break;
                }
                if (game.core != fully_observed_sr_core.load(std::memory_order_acquire)) {
                  startup = {.result = DlaaResult::UNSUPPORTED, .reason = "vulkan_game_sr_shutdown_unconfirmed"};
                  break;
                }
                ownership = native_dlaa::OwnershipVk::BORROW_INITIALIZED_DEVICE;
                if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                        reinterpret_cast<LPCWSTR>(game.core), &lease->held_game_core)
                    || lease->held_game_core != game.core) {
                  startup = {.result = DlaaResult::UNSUPPORTED, .reason = "vulkan_game_sr_core_unavailable"};
                  break;
                }
                api = native_dlaa::ApiVk::BorrowedCore(lease->held_game_core);
              } else {
                HMODULE loaded_core = GetModuleHandleW(L"_nvngx.dll");
                if (loaded_core == nullptr) loaded_core = GetModuleHandleW(L"nvngx.dll");
                if (loaded_core != nullptr
                    && (loaded_core != owner->sr_observed_since_creation
                        || loaded_core != fully_observed_sr_init_core.load(std::memory_order_acquire))) {
                  // A loaded Core can serve another owner. Do not initialize
                  // over it when this device's original Init was unobservable.
                  startup = {.result = DlaaResult::UNSUPPORTED, .reason = "vulkan_game_sr_session_unconfirmed"};
                  break;
                }
              }
              sr::RuntimePaths paths(directory);
              const NVSDK_NGX_FeatureCommonInfo info{
                  .PathListInfo = paths.Info(),
                  .LoggingInfo = {.LoggingCallback = sr::ReceiveNgxLog,
                                  .MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON, .DisableOtherLoggingSinks = true}};
              DlaaRuntime* runtime = nullptr;
              // Physical queries use the public loader handle. Private
              // command buffers use the compatible native device dispatch,
              // not ReShade commands expecting host-registered buffers.
              startup = DlaaRuntime::Create(api, {.instance = loader.instance, .physical = loader.physical,
                                                  .device = native.device, .queue = game_queue,
                                                  .instance_proc = loader.get_instance_proc, .device_proc = NativeDeviceProc,
                                                  .application_data = directory.c_str(), .feature_info = &info,
                                                  .ownership = ownership, .lifetime = std::move(lease)}, &runtime);
              if (runtime != nullptr) {
                runtime->session_current = session->current;
                opened = std::shared_ptr<DlaaRuntime>(runtime, +[](DlaaRuntime* value) noexcept {
                  // Native device teardown explicitly drains readers before
                  // dropping its lease. Do not invoke the SDK from DllMain.
                  if (InsideDllMain()) return;
                  for (;;) {
                    const auto closed = DlaaRuntime::Destroy(&value);
                    if (closed.result != DlaaResult::BUSY) {
                      if (closed.result != DlaaResult::READY) {
                        NoteSuperSamplingRetirementFailure(closed);
                        delete value;
                      }
                      break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                  }
                });
              }
              break;
            }
          } catch (...) {
            startup = {.result = DlaaResult::FAILED, .reason = "official_vulkan_sr_worker_failed"};
          }
          {
            std::unique_lock publication(session->mutex);
            session->status = startup;
            session->runtime = std::move(opened);
          }
          session->startup_finished.count_down();
        });
        worker.detach();
      } catch (...) {
        session->status = {.result = DlaaResult::FAILED, .reason = "vulkan_dlaa_worker_unavailable"};
        session->startup_finished.count_down();
      }
    }
    std::shared_lock publication(session->mutex, std::try_to_lock);
    if (!publication.owns_lock()) {
      *status = {.result = DlaaResult::BUSY, .reason = "vulkan_dlaa_session_busy"};
      return nullptr;
    }
    *status = session->status;
    return session->runtime;
  } catch (...) {
    *status = {.result = DlaaResult::FAILED, .reason = "vulkan_dlaa_session_unavailable"};
    return nullptr;
  }
}

inline std::shared_ptr<DlaaRuntime> AcquireNativeDlaa(VkDevice device, VkQueue game_queue,
                                                     DlaaStatus* status) noexcept {
  if (native_dlaa_enabled.load(std::memory_order_relaxed) == 0) {
    if (status != nullptr) *status = {.result = DlaaResult::UNSUPPORTED, .reason = "vulkan_dlaa_not_requested"};
    return nullptr;
  }
  return AcquireSuperSampling(device, game_queue, status);
}

inline void MarkNativeDlaaRetiring(VkDevice device, bool destroying = true) {
  if (device == VK_NULL_HANDLE) native_dlaa_global_shutdown.store(true, std::memory_order_release);
  // Synchronize with the common Acquire/start boundary before teardown uses
  // the current window and GPU read lifetimes.
  std::unique_lock sessions(native_dlaa_sessions_mutex);
  std::shared_lock owners(native_wsi_mutex);
  for (const auto& [handle, owner] : native_wsi_devices) {
    if (device != VK_NULL_HANDLE && device != handle) continue;
    auto& flag = destroying && device != VK_NULL_HANDLE ? owner->sr_retiring : owner->sr_handoff;
    flag.store(true, std::memory_order_release);
  }
}

inline void RetireNativeDlaaSession(VkDevice device, bool destroying = true) {
  sr::ShutdownVk(device, destroying);
  for (;;) {
    std::shared_ptr<NativeDlaaSession> session;
    {
      std::unique_lock lock(native_dlaa_sessions_mutex);
      if (native_dlaa_sessions.empty()) break;
      const auto found = std::ranges::find_if(native_dlaa_sessions, [&](const auto& entry) {
        return (device == VK_NULL_HANDLE || device == entry.first)
            && (!entry.second || destroying || !entry.second->retiring);
      });
      if (found == native_dlaa_sessions.end()) break;
      session = found->second;
      if (!session) {
        native_dlaa_sessions.erase(found);
        continue;
      }
      session->retiring = true;
      if (destroying) native_dlaa_sessions.erase(found);
    }
    session->startup_finished.wait();
    // By this point all window recordings and actual submitted fences for
    // this device have been retired by the window owner.
    std::shared_ptr<DlaaRuntime> retired;
    {
      std::unique_lock publication(session->mutex);
      retired = std::move(session->runtime);
    }
    retired.reset();
    // A caller may have acquired a lease just before teardown. Neither
    // recording nor a deferred Shutdown1 may use the old VkDevice later.
    if (destroying) session->current->store(false, std::memory_order_release);
    if (device != VK_NULL_HANDLE) break;
  }
  std::lock_guard context(context_mutex);
  if (device == VK_NULL_HANDLE) {
    game_sr_sessions.clear();
  } else {
    game_sr_sessions.erase(device);
  }
}

// Shutdown1 is device-wide. Keep just the old token across a failed game
// handoff so a later successful retry still invalidates outstanding readers.
inline void FinishGameSrHandoff(VkDevice device, NVSDK_NGX_Result result, bool resume = true) {
  if (NVSDK_NGX_FAILED(result)) return;
  std::unique_lock lock(native_dlaa_sessions_mutex);
  std::erase_if(native_dlaa_sessions, [&](const auto& entry) {
    if ((device != VK_NULL_HANDLE && device != entry.first) || !entry.second || !entry.second->retiring) return false;
    entry.second->current->store(false, std::memory_order_release);
    return true;
  });
  if (!resume) return;
  std::shared_lock owners(native_wsi_mutex);
  for (const auto& [handle, owner] : native_wsi_devices) {
    if (device == VK_NULL_HANDLE || device == handle) owner->sr_handoff.store(false, std::memory_order_release);
  }
}
