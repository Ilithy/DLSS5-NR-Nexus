/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included by d3d11_bridge.hpp inside internal, after the bridge atomics.
namespace dx11_lifetime {

inline void Record(const char* event, const void* object = nullptr, const void* device = nullptr,
                   uint64_t value = 0, const void* caller = nullptr) noexcept {
  lastgasp::dx11_history::Record([&](auto& line, uint64_t ticket) {
    // Resolve only the immediate caller of a live NGX entry, never at detach.
    char name[MAX_PATH + 4] = "-";
    if (caller != nullptr) {
      lastgasp::FaultImage image;
      lastgasp::ResolveFaultImage(reinterpret_cast<DWORD64>(caller), &image);
      if (lastgasp::ImageLineName(image, name) == 0) strcpy_s(name, "?");
    }
    uint64_t creates = 0, releases = 0;
    for (int slot = 0; slot < kMaxNgxSlots; ++slot) {
      creates += ngx11_entry_create[slot].load(std::memory_order_relaxed);
      releases += ngx11_entry_release[slot].load(std::memory_order_relaxed);
    }
    const int length = snprintf(line, sizeof(line),
        "[dx11] pid=%lu tid=%lu up_ms=%llu seq=%llu event=%s object=%p device=%p value=0x%llx "
        "bridge=%p live=%u submitted=%llu creates=%llu releases=%llu caller=%.64s\n",
        GetCurrentProcessId(), GetCurrentThreadId(), GetTickCount64() - lastgasp::install_tick64,
        ticket + 1, event, object, device, value,
        static_cast<void*>(bridge_device11_identity.load(std::memory_order_acquire)),
        static_cast<unsigned>(bridge_device_live.load(std::memory_order_acquire)),
        bridge_submitted_value.load(std::memory_order_acquire), creates, releases, name);
    if (length < 0) line[0] = '\0';
    if (length >= static_cast<int>(sizeof(line))) line[sizeof(line) - 2] = '\n';
  });
}

inline void Swapchain(const char* event, reshade::api::swapchain* chain) noexcept {
  auto* device = chain != nullptr ? chain->get_device() : nullptr;
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  Record(event, chain, reinterpret_cast<void*>(device->get_native()), chain->get_native());
}

inline bool OnFullscreen(reshade::api::swapchain* chain, bool fullscreen, void*) noexcept {
  Swapchain(fullscreen ? "request-exclusive" : "request-windowed", chain);
  return false;
}

inline void DestroyDevice(reshade::api::device* device) noexcept {
  if (device->get_api() == reshade::api::device_api::d3d11) {
    Record("device-destroy", device, reinterpret_cast<void*>(device->get_native()));
  }
}

inline void HostUnload() noexcept {
  if (lastgasp::dx11_history::next.load(std::memory_order_relaxed) != 0) Record("host-unload");
}

inline void Detach(bool terminating) noexcept {
  if (lastgasp::dx11_history::next.load(std::memory_order_relaxed) != 0) {
    Record(terminating ? "process-detach" : "library-detach");
  }
}

}  // namespace dx11_lifetime
