/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

namespace private_streamline_retirement_cases {

inline int Run() {
  namespace addon = renodx::addons::dlss5;
  namespace runtime = addon::internal;
  static std::atomic_bool sdk_entered = false;
  static std::atomic_bool allow_sdk_return = false;
  static uintptr_t handle_storage = 0;
  auto* const handle = reinterpret_cast<NVSDK_NGX_Handle*>(&handle_storage);
  const auto sdk_create = +[](ID3D12GraphicsCommandList*, NVSDK_NGX_Feature,
                            NVSDK_NGX_Parameter*, NVSDK_NGX_Handle** output) -> NVSDK_NGX_Result {
    sdk_entered.store(true);
    allow_sdk_return.wait(false);
    *output = reinterpret_cast<NVSDK_NGX_Handle*>(&handle_storage);
    return NVSDK_NGX_Result_Success;
  };
  const auto wait_until = [](auto predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate()) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::yield();
    }
    return true;
  };

  reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
  auto& create = runtime::ngx_slot_real[0].create;
  const auto previous = std::exchange(create, reinterpret_cast<void*>(sdk_create));
  addon::bridge::OwnedParameters input;
  NVSDK_NGX_Handle* output = nullptr;
  auto result = NVSDK_NGX_Result_Fail;
  std::thread producer([&] {
    result = runtime::HookedCreateFeatureSlot<0>(nullptr, runtime::kFeatureDlss, &input, &output);
  });
  const bool entered = wait_until([] { return sdk_entered.load(); });
  bool sdk_returned_before_publication = false;
  bool denied_until_publication = false;
  if (entered) {
    addon::RuntimeLock runtime_lock(runtime::runtime_mutex);
    allow_sdk_return.store(true);
    allow_sdk_return.notify_one();
    sdk_returned_before_publication = wait_until([] { return addon::ngx_serial::inside.load() == 0; })
        && !runtime::create_contracts.contains(handle);
    // This is the actual early shutdown reservation, not the SDK call
    // counter. The producer needs runtime_mutex to publish the new owner.
    std::unique_lock finalizer(runtime::dx12_source_create_admission, std::try_to_lock);
    denied_until_publication = !finalizer.owns_lock();
  } else {
    allow_sdk_return.store(true);
    allow_sdk_return.notify_one();
  }
  producer.join();
  create = previous;

  std::unique_lock after_publication(runtime::dx12_source_create_admission, std::try_to_lock);
  const bool recorded = runtime::create_contracts.contains(handle);
  {
    addon::RuntimeLock runtime_lock(runtime::runtime_mutex);
    runtime::ForgetSourceHandleLocked(handle);
  }
  if (!entered || !sdk_returned_before_publication || !denied_until_publication
      || !after_publication.owns_lock() || !NVSDK_NGX_SUCCEED(result) || output != handle || !recorded) {
    std::cerr << "FAIL private Streamline close admission: entered=" << entered
              << " before_publication=" << sdk_returned_before_publication
              << " denied=" << denied_until_publication << " published=" << recorded << '\n';
    return 1;
  }
  return 0;
}

}  // namespace private_streamline_retirement_cases
