/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside dlss5::internal alongside the NGX slot hooks. Several
// frontends can return the same callback in different parameter blocks.
// Observe its code once. Nothing is stored in, or borrowed from, a game
// block after the call returns, even for the SDK-managed GetParameters.
namespace native_resolution_hooks {

struct Entry {
  HMODULE module = nullptr;
  uint64_t image = 0;
  void* address = nullptr;
  void* real = nullptr;
  void* wrapper = nullptr;
  detour_guard::Record record;
  uint32_t owners = 0;

  void Remove() {
    const detour_guard::Hook hook{.real = &real, .detour = wrapper, .record = &record};
    if (detour_guard::ImageIdentity(module) == image) {
      NoteDetourRemoval(detour_guard::Detach(hook));
    } else {
      detour_guard::Forget(hook);
    }
    *this = {};
  }
};

// Two optional exports for each D3D11, D3D12 and Vulkan slot. A forwarded
// export can have several owners. Callback images can differ from the API
// module and follow the lifetime of the returned SDK function itself.
static_assert(kMaxNgxSlots * 3 <= 32);
inline std::array<Entry, kMaxNgxSlots * 3 * 2> getters;
inline std::array<Entry, kMaxNgxSlots> callbacks;
// The game may fetch just one capability map while unrelated NR work owns
// runtime_mutex. Serialize only callback registration, outside the SDK call.
// Full removal follows the same callback drain as the NGX export slots.
inline std::mutex callback_mutex;
inline thread_local uint32_t query_depth = 0;

template <typename Function, size_t Count>
inline void Attach(std::array<Entry, Count>& entries, const std::array<Function, Count>& wrappers,
                   void* address, const char* name, uint32_t owner) {
  MEMORY_BASIC_INFORMATION page{};
  if (!address || !VirtualQuery(address, &page, sizeof(page)) || page.Type != MEM_IMAGE
      || (page.Protect & (PAGE_GUARD | PAGE_NOACCESS))
      || !(page.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return;
  const auto module = static_cast<HMODULE>(page.AllocationBase);
  const auto image = detour_guard::ImageIdentity(module);
  if (!image) return;
  size_t available = Count;
  for (size_t i = 0; i < Count; ++i) {
    auto& entry = entries[i];
    if (entry.real) {
      const auto head = detour_guard::Classify(entry.record);
      if (detour_guard::ImageIdentity(entry.module) != entry.image
          || (head != detour_guard::Head::kOurs && head != detour_guard::Head::kForeign)) {
        entry.Remove();
      } else if (entry.address == address || entry.record.target == address) {
        entry.owners |= owner;
        return;
      }
    }
    if (!entry.real && available == Count) available = i;
  }
  if (available == Count) return;
  auto& entry = entries[available];
  entry = {.module = module, .image = image, .address = address, .real = address,
           .wrapper = reinterpret_cast<void*>(wrappers[available]), .owners = owner};
  const detour_guard::Hook hook{.name = name, .real = &entry.real, .detour = entry.wrapper, .record = &entry.record};
  size_t failed = 0;
  if (detour_guard::AttachAll(std::span{&hook, 1}, &failed) != 1) entry = {};
}

template <size_t Slot>
inline NVSDK_NGX_Result NVSDK_CONV Optimal(NVSDK_NGX_Parameter* parameters) {
  const auto& entry = callbacks[Slot];
  const auto real = reinterpret_cast<PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback>(entry.real);
  if (!real) return NVSDK_NGX_Result_FAIL_NotInitialized;
  const CallbackScope callback;
  const NgxNesting nesting(&query_depth);
  const ngx_serial::Call turn;
  if (!callback || !nesting.outermost || InsideDirectCall() || sr::SourceScope::current
      || !hooks_enabled.load() || sr::RequestedQuality() < 0
      || sr::native_resolution::Callback(parameters) != entry.address) return real(parameters);
  return sr::native_resolution::GetOptimalSettings(parameters, real);
}

inline constexpr auto OPTIMAL_WRAPPERS = []<size_t... Index>(std::index_sequence<Index...>) {
  return std::array{&Optimal<Index>...};
}(std::make_index_sequence<callbacks.size()>{});

template <size_t Slot>
inline NVSDK_NGX_Result NVSDK_CONV Parameters(NVSDK_NGX_Parameter** output) {
  const auto real = reinterpret_cast<decltype(&NVSDK_NGX_D3D12_GetCapabilityParameters)>(getters[Slot].real);
  if (!real) return NVSDK_NGX_Result_FAIL_NotInitialized;
  const CallbackScope callback;
  const ngx_serial::Call turn;
  const auto result = real(output);
  if (callback && NVSDK_NGX_SUCCEED(result) && output && *output && !InsideDirectCall()
      && !HoldingRuntimeLock() && hooks_enabled.load()) {
    GuardHook([&] {
      void* address = sr::native_resolution::Callback(*output);
      if (!address) return;
      std::lock_guard lock(callback_mutex);
      if (!shutting_down.load()) {
        Attach(callbacks, OPTIMAL_WRAPPERS, address, NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, 0);
      }
    });
  }
  return result;
}

inline constexpr auto PARAMETER_WRAPPERS = []<size_t... Index>(std::index_sequence<Index...>) {
  return std::array{&Parameters<Index>...};
}(std::make_index_sequence<getters.size()>{});

inline int Family(std::string_view api) {
  return api == "D3D12" ? 0 : api == "D3D11" ? 1 : 2;
}

inline void Install(std::string_view api, int slot, HMODULE module) {
  static constexpr const char* exports[][2] = {
      {"NVSDK_NGX_D3D12_GetCapabilityParameters", "NVSDK_NGX_D3D12_GetParameters"},
      {"NVSDK_NGX_D3D11_GetCapabilityParameters", "NVSDK_NGX_D3D11_GetParameters"},
      {"NVSDK_NGX_VULKAN_GetCapabilityParameters", "NVSDK_NGX_VULKAN_GetParameters"},
  };
  const auto family = Family(api);
  const auto owner = 1u << (family * kMaxNgxSlots + slot);
  for (const char* name : exports[family]) {
    Attach(getters, PARAMETER_WRAPPERS, reinterpret_cast<void*>(GetProcAddress(module, name)), name, owner);
  }
}

inline void Release(std::string_view api, int slot) {
  const auto owner = 1u << (Family(api) * kMaxNgxSlots + slot);
  for (auto& entry : getters) {
    if (!(entry.owners & owner)) continue;
    entry.owners &= ~owner;
    if (!entry.owners) entry.Remove();
  }
}

}  // namespace native_resolution_hooks
