/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included inside sr_test_vk. Only a synthetic callback may read or write
// the reference-count argument. For a live Core, compare addresses only.
namespace core_test {
namespace guard = renodx::addons::dlss5::detour_guard;

void CheckForwarding() {
  Check(!vk::real_core_shutdown1 && vk::game_sr_sessions.empty(), "unused synthetic Core observation slot");
  unsigned int first = 0, other = 0, global = 0;
  const auto device = reinterpret_cast<VkDevice>(&first);
  const auto second = reinterpret_cast<VkDevice>(&other);
  vk::game_sr_sessions.try_emplace(device);
  vk::game_sr_sessions.try_emplace(second);
  vk::real_core_shutdown1 = [](VkDevice target, unsigned int* remaining) -> NVSDK_NGX_Result {
    if (remaining && vk::game_sr_initializing && !vk::game_sr_shutting_down) {
      *remaining = 29;
      return NVSDK_NGX_Result_Fail;
    }
    if (!vk::game_sr_shutting_down || !remaining) return NVSDK_NGX_Result_Fail;
    *remaining = target ? 17u : 23u;
    return NVSDK_NGX_Result_Success;
  };
  const auto per_device = vk::HookedCoreShutdown1(device, &first);
  const bool isolated = !vk::game_sr_sessions.contains(device) && vk::game_sr_sessions.contains(second);
  // A nested shutdown is forwarded within the outer Init turn. It cannot
  // retire an unrelated device or recursively acquire the same turn.
  const auto nested = vk::CallGameSrInit(nullptr, nullptr, device, [&] {
    return vk::HookedCoreShutdown1(second, &other);
  });
  const bool retained = vk::game_sr_sessions.contains(second);
  const auto all = vk::HookedCoreShutdown1(nullptr, &global);
  vk::real_core_shutdown1 = nullptr;
  Check(NVSDK_NGX_SUCCEED(per_device) && first == 17 && isolated
            && nested == NVSDK_NGX_Result_Fail && other == 29 && retained
            && NVSDK_NGX_SUCCEED(all) && global == 23 && vk::game_sr_sessions.empty(),
        "Core Shutdown1 device/global, reference output, cross-reentry and device isolation");
  std::puts("PASS MOCK Vulkan Core Shutdown1 forwarding, reentry and device isolation");
}

// Keep only the Core already loaded by this process's public SDK Init.
// The test taps the two sides of the production observer so the SDK alone
// supplies both real arguments. The SDK call is the only owner of Shutdown1.
struct Observer {
  inline static Observer* active = nullptr;
  HMODULE core = nullptr;
  vk::CoreShutdownDeviceFn next = nullptr;
  guard::Record record{};
  guard::Hook hook{vk::kInitHooks[7].name, reinterpret_cast<void**>(&next),
                   reinterpret_cast<void*>(&Incoming), &record};
  VkDevice input_device = nullptr;
  unsigned int* input_remaining = nullptr;
  uint32_t incoming = 0, outgoing = 0, nr_returns = 0;
  bool forwarded = false, returned = false;
  NVSDK_NGX_Result actual = NVSDK_NGX_Result_Fail, observed = NVSDK_NGX_Result_Fail;
  NVSDK_NGX_Result sdk = NVSDK_NGX_Result_Fail;

  static NVSDK_NGX_Result NVSDK_CONV Incoming(VkDevice device, unsigned int* remaining) {
    auto& test = *active;
    ++test.incoming;
    test.input_device = device;
    test.input_remaining = remaining;
    const auto observer = reinterpret_cast<vk::CoreShutdownDeviceFn>(vk::kInitHooks[7].detour);
    return test.observed = observer(device, remaining);
  }

  static NVSDK_NGX_Result NVSDK_CONV Outgoing(VkDevice device, unsigned int* remaining) {
    auto& test = *active;
    ++test.outgoing;
    test.forwarded = vk::game_sr_shutting_down && device == test.input_device
        && remaining == test.input_remaining && test.nr_returns == 1;
    return test.actual = test.next(device, remaining);
  }

  // NR shares the application's one SDK Init in this fixture. It only
  // releases its features and returns its lease, never shuts the device.
  static NVSDK_NGX_Result NVSDK_CONV ReturnNrLease(VkDevice device) {
    if (active && device == active->input_device && vk::game_sr_shutting_down) ++active->nr_returns;
    return NVSDK_NGX_Result_Success;
  }

  dlaa::ApiVk Attach() {
    const auto primary = GetModuleHandleW(L"_nvngx.dll");
    const auto alternate = GetModuleHandleW(L"nvngx.dll");
    const auto module = primary ? primary : alternate;
    Check(module && (!primary || !alternate || primary == alternate)
              && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                    reinterpret_cast<LPCWSTR>(module), &core) && core == module,
          "unavailable or ambiguous SDK-loaded Vulkan Core");
    const auto api = dlaa::ApiVk::BorrowedCore(core);
    Check(api && !api.initialize && !api.shutdown_device, "borrow Core with no session ownership");
    Check(!active && !vk::real_core_shutdown1
              && vk::kInitHooks[7].detour == reinterpret_cast<void*>(&vk::HookedCoreShutdown1)
              && vk::kInitHooks[7].real == reinterpret_cast<void**>(&vk::real_core_shutdown1),
          "available production Core Shutdown1 observer");
    next = reinterpret_cast<vk::CoreShutdownDeviceFn>(GetProcAddress(core, hook.name));
    Check(next != nullptr, "unavailable Vulkan Core Shutdown1 export");
    size_t failed = 0;
    Check(guard::AttachAll({&hook, 1}, &failed) == 1, "attach Vulkan Core Shutdown1 observer");
    active = this;
    vk::real_core_shutdown1 = &Outgoing;
    return api;
  }

  bool Close() {
    bool restored = true;
    if (active == this) {
      restored = guard::Detach(hook) == guard::Removal::kDetached;
      vk::real_core_shutdown1 = nullptr;
      active = nullptr;
    }
    if (core) restored = FreeLibrary(std::exchange(core, nullptr)) && restored;
    return restored;
  }

  ~Observer() { Close(); }
};
}  // namespace core_test
