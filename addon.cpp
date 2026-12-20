/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#if defined(RENODX_DLSS5_DEBUG)
// Debug variant: enable ReShade-side utils debug logging alongside the
// addon's own trace log + crash dumps (see debug.hpp).
#define DEBUG_LEVEL_2
#else
#define DEBUG_LEVEL_0
#endif

#include <windows.h>

#include <cstdint>
#include <vector>

#include "brand.h"
#include "dlssnr.hpp"

#include "lastgasp.hpp"
#include "output_framerate.hpp"

namespace {
namespace nr = renodx::addons::dlss5;

bool addon_registered = false;
// Resolve while loading. A late AddonUninit can run inside another DLL's
// process detach, before our DllMain receives its own termination flag.
const auto process_shutdown_in_progress = reinterpret_cast<BOOLEAN(NTAPI*)()>(
    GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress"));

void ObserveOutputInit(reshade::api::swapchain* swapchain, bool) {
  if (swapchain == nullptr) return;
  auto* device = swapchain->get_device();
  if (device == nullptr || (device->get_api() != reshade::api::device_api::d3d12
      && device->get_api() != reshade::api::device_api::d3d11)) return;
  nr::internal::GuardHook([&] {
    std::vector<uintptr_t> back_buffers;
    const auto count = swapchain->get_back_buffer_count();
    back_buffers.reserve(count);
    for (uint32_t index = 0; index < count; ++index) {
      const auto buffer = static_cast<uintptr_t>(swapchain->get_back_buffer(index).handle);
      back_buffers.push_back(buffer);
      const auto canonical = reinterpret_cast<uintptr_t>(
          renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(buffer)));
      if (canonical != 0 && canonical != buffer) {
        back_buffers.push_back(canonical);
      }
    }
    const auto native_swapchain = renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(swapchain->get_native()));
    const auto native_device = renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(device->get_native()));
    nr::output_framerate::RegisterPresentOutput(reinterpret_cast<uintptr_t>(swapchain),
        reinterpret_cast<uintptr_t>(native_device), reinterpret_cast<uintptr_t>(native_swapchain), back_buffers);
  });
}

void ObserveOutputPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
    const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  if (queue == nullptr || swapchain == nullptr || queue->get_device() != swapchain->get_device()
      || swapchain->get_back_buffer_count() == 0 || nr::fg::xefg::InProxyPresent()) return;
  const auto identity = nr::output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain),
      static_cast<uintptr_t>(swapchain->get_current_back_buffer().handle));
  // A Native SDK can forward ordinary Presents while Off. The observer
  // rejects this output only once its actual Native route owns the cadence.
  nr::output_framerate::ObservePresent(identity, nr::output_framerate::NowNs());
}

void ObserveOutputDestroy(reshade::api::swapchain* swapchain, bool) {
  nr::output_framerate::DestroyPresentOutput(reinterpret_cast<uintptr_t>(swapchain));
}

bool RegisterAddon(HMODULE module, HMODULE reshade_module = nullptr) {
  if (!reshade::register_addon(module, reshade_module)) {
    // The SDK can fail ImGui setup after ReShade has accepted the registration.
    reshade::unregister_addon(module, reshade_module);
    return false;
  }
  reshade::register_event<reshade::addon_event::init_swapchain>(ObserveOutputInit);
  reshade::register_event<reshade::addon_event::present>(ObserveOutputPresent);
  reshade::register_event<reshade::addon_event::destroy_swapchain>(ObserveOutputDestroy);
  addon_registered = true;
  return true;
}
}  // namespace

#if defined(NR_NEXUS_IME_DIAGNOSTICS)
#include "tests/ime_trace.hpp"
#endif

extern "C" __declspec(dllexport) constexpr const char* NAME = NR_NEXUS_ADDON_NAME;
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = NR_NEXUS_DESCRIPTION;

extern "C" __declspec(dllexport) bool AddonInit(HMODULE module, HMODULE reshade_module) {
  if (!addon_registered) {  // DllMain may already have registered this load.
    if (!RegisterAddon(module, reshade_module)) return false;
    nr::RegisterReShadeCallbacks();
    // Device teardown can remove these hooks before the next Vulkan device is created.
    nr::internal::vk::InstallContextHooks(reshade_module);
#if defined(NR_NEXUS_IME_DIAGNOSTICS)
    reshade::register_overlay(NR_NEXUS_NAME " IME diagnostics", nr_ime_trace::Draw);
#endif
  }
  // This optional lane cannot make the add-on fail to initialize.
  nr::internal::frame_contract_writer.Start(reshade_module);
  return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE module, HMODULE reshade_module) {
#if defined(NR_NEXUS_DEV_CONTROL)
  nr::internal::dx11_lifetime::HostUnload();
#endif
  nr::internal::frame_contract_writer.Stop();
  if (!addon_registered) return;
  // ReShade still owns its callbacks during termination, but the dynamically
  // loaded companion may already have destroyed both frontend registries.
  const bool terminating = process_shutdown_in_progress != nullptr && process_shutdown_in_progress();
  if (terminating) {
    nr::temporal_backend::client::BeginProcessTermination();
    nr::temporal_backend::standalone_camera_source::UnregisterEvents();
  } else {
    nr::internal::OnTemporalHostUnload();
    nr::internal::vk::StopPresentWindowAcceptedOutputSampling();
    nr::update::OnHostUnload();
  }
  nr::internal::vk::UnregisterDeviceEvents();
  if (!terminating) nr::internal::vk::UninstallContextHooks();
  // Removing the entry makes the next device load acquire its own DLL reference.
  reshade::unregister_addon(module, reshade_module);
  addon_registered = false;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
  if (reason == DLL_PROCESS_ATTACH) {
    // Before register_addon: the last-gasp reporter covers even a death in
    // the registration path.  The CRT and static initializers are already up.
    nr::lastgasp::Install(module, nr::internal::kAddonVersion);
    if (!RegisterAddon(module)) {
      // No ReShade to register with: the loader unmaps this image next, and
      // the reporter's handlers must not outlive it.
      nr::lastgasp::Exit(false);
      nr::lastgasp::Uninstall();
      return FALSE;
    }
  }

  nr::Use(reason, module, reserved);

#if defined(NR_NEXUS_IME_DIAGNOSTICS)
  if (reason == DLL_PROCESS_ATTACH) {
    reshade::register_overlay(NR_NEXUS_NAME " IME diagnostics", nr_ime_trace::Draw);
  } else if (reason == DLL_PROCESS_DETACH) {
    nr_ime_trace::Stop();
  }
#endif

  if (reason == DLL_PROCESS_DETACH) {
    if (addon_registered) {
      reshade::unregister_addon(module);
      addon_registered = false;
    }
    // `reserved` is null for FreeLibrary and non-null at process exit.
    // [exit] (lastgasp.hpp): the session ended here, not in a silent death.
    nr::lastgasp::Exit(reserved != nullptr);
    if (reserved == nullptr) nr::lastgasp::Uninstall();
  }
  return TRUE;
}
