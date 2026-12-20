/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in the Vulkan owner namespace after the core's loader contracts.
struct DlaaLoaderContext {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  PFN_vkGetInstanceProcAddr get_instance_proc = nullptr;
};

struct NativeWsiDevice {
  temporal::vulkan::DeviceDispatch dispatch;
  PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR native_capabilities = nullptr;
  bool wsi_covered = false;
  std::mutex acquire_queue_mutex;
  std::unordered_map<std::string_view, PFN_vkVoidFunction> other;
  temporal::vulkan::BorrowedPrimaryQueues borrowed_primary;  // native_wsi_mutex
  DlaaLoaderContext sr_loader;
  std::atomic_bool sr_loader_ready{false};
  HMODULE sr_observed_since_creation = nullptr;
  bool sr_worker_available = false;
  bool maintenance5_enabled = false;
  bool native_depth_layout_observed = false;
  std::once_flag core_timeline_validation;
  bool core_timeline_proven = false;
  std::atomic_bool sr_retiring{false};
  std::atomic_bool sr_handoff{false};

  bool SrBlocked() const noexcept {
    return sr_retiring.load(std::memory_order_acquire) || sr_handoff.load(std::memory_order_acquire);
  }

  bool SupportsDxgi() const noexcept {
    if (!dispatch.acquire || !dispatch.get_images || !dispatch.destroy_swapchain || !dispatch.present
        || !dispatch.submit || !dispatch.acquire_queue || !dispatch.game_queue
        || !(dispatch.game_queue_flags & VK_QUEUE_GRAPHICS_BIT)) return false;
    // Operations such as waiting for a presentation ID require an ICD display queue.
    for (const auto& ext : dispatch.enabled_extensions) {
      if (ext == "VK_KHR_present_wait" || ext == "VK_KHR_present_wait2" || ext == "VK_GOOGLE_display_timing"
          || ext == "VK_KHR_shared_presentable_image" || ext == "VK_EXT_swapchain_maintenance1"
          || ext == "VK_KHR_swapchain_maintenance1" || ext == "VK_EXT_full_screen_exclusive") return false;
    }
    return true;
  }
};

struct NativeWsiHook {
  std::string name;
  void* original = nullptr;
  void* callback = nullptr;
  size_t slot = 0;
  detour_guard::Record record;
};

inline std::shared_mutex native_wsi_mutex;
inline std::unordered_map<VkDevice, std::shared_ptr<NativeWsiDevice>> native_wsi_devices;
inline std::unordered_map<VkQueue, std::shared_ptr<NativeWsiDevice>> native_wsi_queues;
inline std::vector<std::unique_ptr<NativeWsiHook>> native_wsi_hooks;
inline constexpr size_t MAX_NATIVE_WSI_IMPLEMENTATIONS = 8;

template <typename Function>
inline Function UnownedNativeEntry(const char* name, size_t slot) {
  std::shared_lock lock(native_wsi_mutex);
  const auto found = std::ranges::find_if(native_wsi_hooks, [&](const auto& hook) {
    return hook->slot == slot && hook->name == name;
  });
  return (found != native_wsi_hooks.end() ? reinterpret_cast<Function>((*found)->original) : nullptr);
}

inline size_t native_wsi_leases = 0;  // native_wsi_mutex
inline void RemoveIdleNativeWsiHooksLocked() {
  if (native_wsi_leases || !native_wsi_devices.empty()) return;
  // ReShade unloads its add-ons before calling the last native DestroyDevice.
  // Don't leave a cached driver entry jumping to an unloaded NR-only addon.
  for (auto it = native_wsi_hooks.rbegin(); it != native_wsi_hooks.rend(); ++it) {
    auto& entry = **it;
    const detour_guard::Hook hook{entry.name.c_str(), &entry.original, entry.callback, &entry.record};
    NoteDetourRemoval(detour_guard::Detach(hook));
  }
  native_wsi_hooks.clear();
}

// Queries and native device creation/destruction can outlive the last owner
// and can nest. Keep their trampolines alive without holding
// the dispatch lock across the driver or blocking teardown on a driver call.
struct NativeWsiLease {
  NativeWsiLease() {
    std::unique_lock lock(native_wsi_mutex);
    ++native_wsi_leases;
  }
  NativeWsiLease(const NativeWsiLease&) = delete;
  NativeWsiLease& operator=(const NativeWsiLease&) = delete;
  ~NativeWsiLease() {
    std::unique_lock lock(native_wsi_mutex);
    --native_wsi_leases;
    RemoveIdleNativeWsiHooksLocked();
  }
};

struct PendingDeviceCreation {
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  std::span<const std::string> required;
  std::span<const VkExtensionProperties> available;
  std::span<const VkQueueFamilyProperties> families;
  std::span<const std::string> dlaa_extensions;
  temporal::vulkan::DlaaDeviceAvailability dlaa = temporal::vulkan::DlaaDeviceAvailability::NOT_REQUESTED;
  temporal::vulkan::PresentationQueues reserve = temporal::vulkan::PresentationQueues::NONE;
  bool timeline_available = false;
  bool maintenance5_enabled = false;
  std::unique_ptr<temporal::vulkan::DeviceCreation> native;
  VkDevice native_device = VK_NULL_HANDLE;
};
inline thread_local PendingDeviceCreation* pending_device_creation = nullptr;

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNextCreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkDevice* output) {
  NativeWsiLease lease;
  const auto create = UnownedNativeEntry<PFN_vkCreateDevice>("vkCreateDevice", Slot);
  if (create == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  auto* pending = pending_device_creation;
  if (pending == nullptr || pending->physical != physical || info == nullptr || pending->native != nullptr) {
    return create(physical, info, allocator, output);
  }
  try {
    pending->native = std::make_unique<temporal::vulkan::DeviceCreation>(*info);
    auto& creation = *pending->native;
    const bool can_enable_timeline = creation.ExposesExtension(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
        pending->available);
    // ReShade can load us during instance creation, so the application's
    // requested version isn't always known. With maintenance5, the public
    // loader later proves core command availability for this device.
    pending->maintenance5_enabled = creation.UsesMaintenance5();
    using Queues = temporal::vulkan::PresentationQueues;
    const bool reserve = pending->reserve != Queues::NONE && (can_enable_timeline || pending->maintenance5_enabled)
        && creation.UsePresentationTimeline(pending->timeline_available);
    std::vector<std::string> required(pending->required.begin(), pending->required.end());
    if (reserve && can_enable_timeline) {
      required.emplace_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
    }
    creation.AddExtensions(required, pending->available);
    creation.ReservePresentationQueues(pending->families, reserve ? pending->reserve : Queues::NONE);
    using Dlaa = temporal::vulkan::DlaaDeviceAvailability;
    if (pending->dlaa == Dlaa::READY) {
      // These are independent Feature1 requirements, not part of Feature18's
      // extension list. An incomplete SR contract must not change app creation.
      if (creation.game_family != UINT32_MAX && creation.StorageWritesWithoutFormat()
          && std::ranges::all_of(pending->dlaa_extensions, [&](const auto& name) {
               return creation.ExposesExtension(name, pending->available);
             })) {
        creation.AddExtensions(pending->dlaa_extensions, pending->available);
      } else {
        pending->dlaa = Dlaa::UNAVAILABLE;
      }
    }
  } catch (...) {
    pending->native.reset();
    return create(physical, info, allocator, output);
  }
  const auto result = create(physical, &pending->native->info, allocator, output);
  if (result == VK_SUCCESS && output != nullptr) {
    pending->native_device = *output;
  }
  return result;
}

struct TemporalVulkanServices {
  std::shared_mutex mutex;
  temporal_backend::vulkan::Services callbacks;
};
inline TemporalVulkanServices temporal_vulkan_services;

inline void SetTemporalVulkanServices(const temporal_backend::vulkan::Services* services) {
  std::unique_lock lock(temporal_vulkan_services.mutex);
  temporal_vulkan_services.callbacks = (services != nullptr ? *services : temporal_backend::vulkan::Services{});
}

// Held only while invoking the registered WSI owner. Callbacks may call
// native trampolines, but never replace the registration or re-enter WSI.
inline bool InvokeTemporalVulkanService(const auto& invoke) {
  std::shared_lock lock(temporal_vulkan_services.mutex);
  return invoke(temporal_vulkan_services.callbacks);
}

struct ReplacementImages {
  std::shared_mutex mutex;
  std::unordered_set<VkImage> images;
  std::atomic_bool active{false};
};
inline ReplacementImages replacement_images;

template <typename Barrier>
inline std::vector<Barrier> TranslatePresentLayouts(uint32_t count, const Barrier* barriers) {
  std::vector<Barrier> translated;
  if (!replacement_images.active.load(std::memory_order_relaxed)) return translated;
  std::shared_lock lock(replacement_images.mutex);
  for (uint32_t i = 0; i < count; ++i) {
    if ((barriers[i].oldLayout != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR && barriers[i].newLayout != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
        || !replacement_images.images.contains(barriers[i].image)) continue;
    if (translated.empty()) {
      translated.assign(barriers, barriers + count);
    }
    auto& item = translated[i];
    if (item.oldLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
      item.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    if (item.newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
      item.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
  }
  return translated;
}

struct PresentSubmitProof {
  VkCommandBuffer commands = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  bool accepted = false;
};
inline thread_local PresentSubmitProof* present_submit_proof = nullptr;

using HostPresentSource = VkResult (*)(PFN_vkQueuePresentKHR, VkQueue, const VkPresentInfoKHR*);
inline std::atomic<HostPresentSource> host_present_source{nullptr};
inline PFN_vkQueuePresentKHR real_host_present = nullptr;
inline HMODULE active_vulkan_host = nullptr;
inline std::mutex host_present_hook_mutex;
inline detour_guard::Record host_present_hook_record;

inline VkResult VKAPI_CALL HookedHostPresent(VkQueue queue, const VkPresentInfoKHR* info) {
  const auto prepare = host_present_source.load(std::memory_order_acquire);
  return (prepare != nullptr ? prepare(real_host_present, queue, info) : real_host_present(queue, info));
}

inline const detour_guard::Hook kHostPresentHook{"ReShade Vulkan QueuePresent",
    reinterpret_cast<void**>(&real_host_present), reinterpret_cast<void*>(&HookedHostPresent), &host_present_hook_record};

inline void InstallHostPresentHook(VkDevice device) {
  std::lock_guard lock(host_present_hook_mutex);
  if (active_vulkan_host == nullptr || host_present_hook_record.target != nullptr) return;
  const auto get = reinterpret_cast<PFN_vkGetDeviceProcAddr>(GetProcAddress(active_vulkan_host, "vkGetDeviceProcAddr"));
  if (get == nullptr) return;
  const auto actual = reinterpret_cast<PFN_vkQueuePresentKHR>(get(device, "vkQueuePresentKHR"));
  HMODULE image = nullptr;
  if (actual == nullptr || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(actual), &image) || image != active_vulkan_host) return;
  real_host_present = actual;
  const std::span hooks(&kHostPresentHook, 1);
  size_t failure_count = 0;
  if (detour_guard::AttachAll(hooks, &failure_count) == hooks.size()) {
    Log(reshade::log::level::info, "Vulkan ReShade upper present and pre-effects source hook ready");
  }
}

// An NGX recording by itself is not a source. Admit its snapshot only when
// the matching native graphics queue actually accepts this exact recording.
struct GuideSubmitProof {
  VkQueue expected = VK_NULL_HANDLE;
  std::atomic_uint64_t latest{0};
  std::atomic_bool recording_ended{false};
};
struct GuideSubmissions {
  std::shared_mutex mutex;
  std::unordered_map<VkCommandBuffer, std::vector<std::weak_ptr<GuideSubmitProof>>> commands;
  std::atomic_size_t pending{0};
  std::atomic_uint64_t sequence{0};

  void Register(VkCommandBuffer command, const std::shared_ptr<GuideSubmitProof>& proof) {
    std::unique_lock lock(mutex);
    auto& list = commands[command];
    std::erase_if(list, [](const auto& ref) { return ref.expired(); });
    list.emplace_back(proof);
    pending.store(commands.size(), std::memory_order_release);
  }
  void Retire(VkCommandBuffer command) {
    if (pending.load(std::memory_order_acquire) == 0) return;
    std::unique_lock lock(mutex);
    if (const auto entry = commands.find(command); entry != commands.end()) {
      for (const auto& candidate : entry->second) {
        if (const auto proof = candidate.lock()) {
          proof->recording_ended.store(true, std::memory_order_release);
        }
      }
      commands.erase(entry);
      pending.store(commands.size(), std::memory_order_release);
    }
  }
  void Submitted(VkQueue queue, VkCommandBuffer command) {
    if (present_submit_proof != nullptr && present_submit_proof->commands == command && (present_submit_proof->queue == VK_NULL_HANDLE || present_submit_proof->queue == queue)) {
      present_submit_proof->accepted = true;
    }
    if (pending.load(std::memory_order_acquire) == 0) return;
    std::shared_lock lock(mutex);
    if (const auto entry = commands.find(command); entry != commands.end()) {
      for (const auto& candidate : entry->second) {
        if (const auto proof = candidate.lock(); proof != nullptr && queue == proof->expected) {
          proof->latest.store(sequence.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_release);
        }
      }
    }
  }
};
inline GuideSubmissions guide_submissions;

inline std::shared_ptr<NativeWsiDevice> NativeWsiDeviceFor(VkDevice device) {
  std::shared_lock lock(native_wsi_mutex);
  const auto found = native_wsi_devices.find(device);
  return (found != native_wsi_devices.end() ? found->second : nullptr);
}

inline std::shared_ptr<NativeWsiDevice> NativeWsiDeviceFor(VkQueue queue) {
  std::shared_lock lock(native_wsi_mutex);
  const auto found = native_wsi_queues.find(queue);
  return (found != native_wsi_queues.end() ? found->second : nullptr);
}

// This identifies the only legal queue of a borrowed primary buffer's pool
// family. It is not a submission receipt and does not replace a GPU barrier.
inline VkQueue BorrowedPrimaryQueue(VkDevice device, VkCommandBuffer commands, bool* secondary = nullptr) {
  std::shared_lock lock(native_wsi_mutex);
  const auto owner = native_wsi_devices.find(device);
  if (owner == native_wsi_devices.end()) {
    if (secondary) *secondary = false;
    return VK_NULL_HANDLE;
  }
  return owner->second->borrowed_primary.Queue(commands, secondary);
}

template <typename Function>
inline Function CommandPoolEntry(const std::shared_ptr<NativeWsiDevice>& owner, const char* name, size_t slot) {
  if (owner != nullptr) {
    const auto entry = owner->other.find(name);
    if (entry != owner->other.end()) return reinterpret_cast<Function>(entry->second);
  }
  return UnownedNativeEntry<Function>(name, slot);
}

inline void EndBorrowedPrimaryRecording(VkCommandBuffer commands) {
  guide_submissions.Retire(commands);
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeCreateCommandPool(VkDevice device,
    const VkCommandPoolCreateInfo* info, const VkAllocationCallbacks* allocator, VkCommandPool* pool) {
  const auto owner = NativeWsiDeviceFor(device);
  const auto create = CommandPoolEntry<PFN_vkCreateCommandPool>(owner, "vkCreateCommandPool", Slot);
  if (create == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = create(device, info, allocator, pool);
  if (result == VK_SUCCESS && owner != nullptr && info != nullptr && pool != nullptr) {
    GuardHook([&] {
      std::unique_lock lock(native_wsi_mutex);
      owner->borrowed_primary.ObservePool(*pool, *info);
    });
  }
  return result;
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeAllocateCommandBuffers(VkDevice device,
    const VkCommandBufferAllocateInfo* info, VkCommandBuffer* commands) {
  const auto owner = NativeWsiDeviceFor(device);
  const auto allocate = CommandPoolEntry<PFN_vkAllocateCommandBuffers>(owner, "vkAllocateCommandBuffers", Slot);
  if (allocate == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = allocate(device, info, commands);
  if (result == VK_SUCCESS && owner != nullptr && info != nullptr && commands != nullptr) {
    GuardHook([&] {
      std::unique_lock lock(native_wsi_mutex);
      owner->borrowed_primary.ObserveAllocation(*info, {commands, info->commandBufferCount});
    });
  }
  return result;
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeResetCommandPool(VkDevice device, VkCommandPool pool,
    VkCommandPoolResetFlags flags) {
  const auto owner = NativeWsiDeviceFor(device);
  const auto reset = CommandPoolEntry<PFN_vkResetCommandPool>(owner, "vkResetCommandPool", Slot);
  if (reset == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = reset(device, pool, flags);
  if (result == VK_SUCCESS && owner != nullptr) {
    std::shared_lock lock(native_wsi_mutex);
    owner->borrowed_primary.ResetPool(pool, EndBorrowedPrimaryRecording);
  }
  return result;
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeFreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count,
    const VkCommandBuffer* commands) {
  const auto owner = NativeWsiDeviceFor(device);
  const auto free = CommandPoolEntry<PFN_vkFreeCommandBuffers>(owner, "vkFreeCommandBuffers", Slot);
  if (free == nullptr) return;
  // Legal frees already require non-pending buffers. Remove the old
  // recording before the driver can recycle its handle on another thread.
  if (owner != nullptr && commands != nullptr) {
    std::unique_lock lock(native_wsi_mutex);
    owner->borrowed_primary.Free(pool, {commands, count}, EndBorrowedPrimaryRecording);
  }
  free(device, pool, count, commands);
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeDestroyCommandPool(VkDevice device, VkCommandPool pool,
    const VkAllocationCallbacks* allocator) {
  const auto owner = NativeWsiDeviceFor(device);
  const auto destroy = CommandPoolEntry<PFN_vkDestroyCommandPool>(owner, "vkDestroyCommandPool", Slot);
  if (destroy == nullptr) return;
  // Destroy implicitly frees the pool's non-pending buffers.
  if (owner != nullptr && pool != VK_NULL_HANDLE) {
    std::unique_lock lock(native_wsi_mutex);
    owner->borrowed_primary.DestroyPool(pool, EndBorrowedPrimaryRecording);
  }
  destroy(device, pool, allocator);
}

inline void ForgetNativeDepthDevice(VkDevice device);
inline void ReleaseNativeWsiDevice(VkDevice device, const std::shared_ptr<NativeWsiDevice>& owner) {
  std::unique_lock lock(native_wsi_mutex);
  std::erase_if(native_wsi_queues, [&](const auto& entry) { return entry.second == owner; });
  native_wsi_devices.erase(device);
  ForgetNativeDepthDevice(device);
  RemoveIdleNativeWsiHooksLocked();
}

inline PFN_vkVoidFunction VKAPI_CALL NativeDeviceProc(VkDevice device, const char* name) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr || name == nullptr) return nullptr;
  const auto& dispatch = owner->dispatch;
  if (std::string_view(name).starts_with("vkWaitSemaphores")
      || std::string_view(name).starts_with("vkGetSemaphoreCounterValue")) {
    const bool timeline_enabled = std::ranges::find(dispatch.enabled_extensions, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME)
        != dispatch.enabled_extensions.end();
    // Keep the established KHR route. For a core-only device, require the
    // public loader's true API-version check, not the raw lower GDPA result.
    bool core_proven = false;
    if (!timeline_enabled && owner->maintenance5_enabled
        && !std::string_view(name).ends_with("KHR")) {
      std::call_once(owner->core_timeline_validation, [&] {
        const auto loader = GetModuleHandleW(L"vulkan-1.dll");
        const auto gdpa = (loader != nullptr ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(
            GetProcAddress(loader, "vkGetDeviceProcAddr")) : nullptr);
        owner->core_timeline_proven = gdpa != nullptr && gdpa(device, "vkWaitSemaphores") != nullptr
            && gdpa(device, "vkGetSemaphoreCounterValue") != nullptr;
      });
      core_proven = owner->core_timeline_proven;
    }
    if (!temporal::vulkan::AllowsHostTimelineEntry(name, timeline_enabled, core_proven)) return nullptr;
  }
  if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&NativeDeviceProc);
  if (std::strcmp(name, "vkCreateSwapchainKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.create_swapchain);
  if (std::strcmp(name, "vkDestroySwapchainKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.destroy_swapchain);
  if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.get_images);
  if (std::strcmp(name, "vkAcquireNextImageKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.acquire);
  if (std::strcmp(name, "vkAcquireNextImage2KHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.acquire2);
  if (std::strcmp(name, "vkQueueSubmit") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.submit);
  if (std::strcmp(name, "vkQueuePresentKHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.present);
  if (std::strcmp(name, "vkSetHdrMetadataEXT") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.set_hdr);
  if (std::strcmp(name, "vkGetDeviceQueue") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.get_queue);
  if (std::strcmp(name, "vkGetDeviceQueue2") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.get_queue2);
  if (std::strcmp(name, "vkDestroyDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(dispatch.destroy_device);
  if (const auto found = owner->other.find(name); found != owner->other.end()) return found->second;
  return dispatch.device_proc(device, name);
}

#include "vk_video_extent.hpp"

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeCreateSwapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
    const VkAllocationCallbacks* allocator, VkSwapchainKHR* output) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    const auto original = UnownedNativeEntry<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR", Slot);
    return (original != nullptr ? original(device, info, allocator, output) : VK_ERROR_INITIALIZATION_FAILED);
  }
  if (owner->dispatch.create_swapchain == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  VkResult result = VK_SUCCESS;
  const temporal_backend::vulkan::Device input{.instance = owner->dispatch.instance,
      .physical = owner->dispatch.physical, .device = device, .instance_proc = owner->dispatch.instance_proc,
      .device_proc = NativeDeviceProc, .game_queue = owner->dispatch.game_queue, .present_queue = owner->dispatch.present_queue,
      .acquire_queue = owner->dispatch.acquire_queue, .queue_family = owner->dispatch.queue_family};
  if (InvokeTemporalVulkanService([&](const auto& services) {
        return services.create != nullptr && services.create(services.context, &input, info, allocator, output, &result);
      })) return result;
  // Never forward a size offered by the video frontend to the physical Win32 surface.
  if (info && VideoExtentFor(input, *info, owner) != VideoExtentOffer::NONE) {
    VkSurfaceCapabilitiesKHR caps{};
    const auto queried = NativeSurfaceCapabilities(input, owner, info->surface, &caps);
    if (queried != VK_SUCCESS) return queried;
    if (NeedsVideoExtent(caps, info->imageExtent)) return VK_ERROR_INITIALIZATION_FAILED;
  }
  return owner->dispatch.create_swapchain(device, info, allocator, output);
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeDestroySwapchain(VkDevice device, VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* allocator) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    if (const auto original = UnownedNativeEntry<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR", Slot)) {
      original(device, swapchain, allocator);
    }
    return;
  }
  if (owner->dispatch.destroy_swapchain == nullptr) return;
  if (InvokeTemporalVulkanService([&](const auto& services) {
        return services.destroy != nullptr && services.destroy(services.context, device, swapchain, allocator);
      })) return;
  owner->dispatch.destroy_swapchain(device, swapchain, allocator);
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeGetSwapchainImages(VkDevice device, VkSwapchainKHR swapchain,
    uint32_t* count, VkImage* images) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    const auto original = UnownedNativeEntry<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR", Slot);
    return (original != nullptr ? original(device, swapchain, count, images) : VK_ERROR_INITIALIZATION_FAILED);
  }
  if (owner->dispatch.get_images == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  VkResult result = VK_SUCCESS;
  if (InvokeTemporalVulkanService([&](const auto& services) {
        return services.images != nullptr && services.images(services.context, device, swapchain, count, images, &result);
      })) return result;
  return owner->dispatch.get_images(device, swapchain, count, images);
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeAcquire(VkDevice device, VkSwapchainKHR swapchain,
    uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    const auto original = UnownedNativeEntry<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR", Slot);
    return (original != nullptr ? original(device, swapchain, timeout, semaphore, fence, index) : VK_ERROR_INITIALIZATION_FAILED);
  }
  if (owner->dispatch.acquire == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  VkResult result = VK_SUCCESS;
  if (InvokeTemporalVulkanService([&](const auto& services) {
        return services.acquire != nullptr && services.acquire(services.context, device, swapchain, timeout,
            semaphore, fence, index, &result);
      })) return result;
  return owner->dispatch.acquire(device, swapchain, timeout, semaphore, fence, index);
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeAcquire2(VkDevice device, const VkAcquireNextImageInfoKHR* info, uint32_t* index) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    const auto original = UnownedNativeEntry<PFN_vkAcquireNextImage2KHR>("vkAcquireNextImage2KHR", Slot);
    return (original != nullptr ? original(device, info, index) : VK_ERROR_EXTENSION_NOT_PRESENT);
  }
  if (owner->dispatch.acquire2 == nullptr) return VK_ERROR_EXTENSION_NOT_PRESENT;
  if (owner == nullptr || owner->dispatch.acquire2 == nullptr) return VK_ERROR_EXTENSION_NOT_PRESENT;
  VkResult result = VK_SUCCESS;
  if (InvokeTemporalVulkanService([&](const auto& services) {
        return services.acquire2 != nullptr && services.acquire2(services.context, device, info, index, &result);
      })) return result;
  return owner->dispatch.acquire2(device, info, index);
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativePresent(VkQueue queue, const VkPresentInfoKHR* info) {
  const auto owner = NativeWsiDeviceFor(queue);
  if (owner == nullptr) {
    const auto original = UnownedNativeEntry<PFN_vkQueuePresentKHR>("vkQueuePresentKHR", Slot);
    return (original != nullptr ? original(queue, info) : VK_ERROR_INITIALIZATION_FAILED);
  }
  if (owner->dispatch.present == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  VkResult result = VK_SUCCESS;
  // The service owns the whole batch or none of it. In particular, a common
  // binary wait is never handed independently to multiple swapchains here.
  if (InvokeTemporalVulkanService([&](const auto& services) {
        return services.present != nullptr && services.present(services.context, queue, info, &result);
      })) return result;
  return owner->dispatch.present(queue, info);
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedNativeSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submit, VkFence fence) {
  const auto owner = NativeWsiDeviceFor(queue);
  if (owner == nullptr) {
    const auto original = UnownedNativeEntry<PFN_vkQueueSubmit>("vkQueueSubmit", Slot);
    return (original != nullptr ? original(queue, count, submit, fence) : VK_ERROR_INITIALIZATION_FAILED);
  }
  if (owner->dispatch.submit == nullptr) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = owner->dispatch.submit(queue, count, submit, fence);
  if (result == VK_SUCCESS && (present_submit_proof != nullptr || guide_submissions.pending.load(std::memory_order_relaxed) != 0)) {
    for (uint32_t index = 0; index < count; ++index) {
      const auto& batch = submit[index];
      for (uint32_t cmd = 0; cmd < batch.commandBufferCount; ++cmd) {
        guide_submissions.Submitted(queue, batch.pCommandBuffers[cmd]);
      }
    }
  }
  return result;
}

template <size_t Slot, bool Khr>
inline VkResult VKAPI_CALL HookedNativeSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits,
    VkFence fence) {
  constexpr const char* name = (Khr ? "vkQueueSubmit2KHR" : "vkQueueSubmit2");
  const auto owner = NativeWsiDeviceFor(queue);
  auto original = UnownedNativeEntry<PFN_vkQueueSubmit2>(name, Slot);
  if (owner != nullptr) {
    if (const auto found = owner->other.find(name); found != owner->other.end()) {
      original = reinterpret_cast<PFN_vkQueueSubmit2>(found->second);
    }
  }
  if (original == nullptr) return VK_ERROR_EXTENSION_NOT_PRESENT;
  const auto result = original(queue, count, submits, fence);
  if (result == VK_SUCCESS && (present_submit_proof != nullptr || guide_submissions.pending.load(std::memory_order_relaxed) != 0)) {
    for (uint32_t i = 0; i < count; ++i) {
      const auto& batch = submits[i];
      for (uint32_t n = 0; n < batch.commandBufferInfoCount; ++n) {
        guide_submissions.Submitted(queue, batch.pCommandBufferInfos[n].commandBuffer);
      }
    }
  }
  return result;
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeHdr(VkDevice device, uint32_t count,
    const VkSwapchainKHR* swapchains, const VkHdrMetadataEXT* metadata) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    if (const auto original = UnownedNativeEntry<PFN_vkSetHdrMetadataEXT>("vkSetHdrMetadataEXT", Slot)) {
      original(device, count, swapchains, metadata);
    }
    return;
  }
  if (owner->dispatch.set_hdr == nullptr) return;
  if (InvokeTemporalVulkanService([&](const auto& services) {
        return services.hdr != nullptr && services.hdr(services.context, device, count, swapchains, metadata);
      })) return;
  owner->dispatch.set_hdr(device, count, swapchains, metadata);
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeGetQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue* queue) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    if (const auto original = UnownedNativeEntry<PFN_vkGetDeviceQueue>("vkGetDeviceQueue", Slot)) {
      original(device, family, index, queue);
    }
    return;
  }
  if (owner->dispatch.get_queue == nullptr) return;
  owner->dispatch.get_queue(device, family, index, queue);
  if (queue != nullptr && *queue != VK_NULL_HANDLE) {
    std::unique_lock lock(native_wsi_mutex);
    native_wsi_queues[*queue] = owner;
    owner->borrowed_primary.ObserveQueue(family, index, 0, *queue);
  }
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeGetQueue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* queue) {
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    if (const auto original = UnownedNativeEntry<PFN_vkGetDeviceQueue2>("vkGetDeviceQueue2", Slot)) {
      original(device, info, queue);
    }
    return;
  }
  if (owner->dispatch.get_queue2 == nullptr) return;
  if (owner == nullptr || owner->dispatch.get_queue2 == nullptr) return;
  owner->dispatch.get_queue2(device, info, queue);
  if (queue != nullptr && *queue != VK_NULL_HANDLE) {
    std::unique_lock lock(native_wsi_mutex);
    native_wsi_queues[*queue] = owner;
    owner->borrowed_primary.ObserveQueue(info->queueFamilyIndex, info->queueIndex, info->flags, *queue);
  }
}

template <size_t Slot>
inline void VKAPI_CALL HookedNativeDestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator) {
  // ReShade can already have retired the owner before forwarding this call.
  NativeWsiLease lease;
  const auto owner = NativeWsiDeviceFor(device);
  if (owner == nullptr) {
    if (const auto original = UnownedNativeEntry<PFN_vkDestroyDevice>("vkDestroyDevice", Slot)) {
      original(device, allocator);
    }
    return;
  }
  if (owner->dispatch.destroy_device == nullptr) return;
  InvokeTemporalVulkanService([&](const auto& services) {
    if (services.device_destroyed != nullptr) services.device_destroyed(services.context, device);
    return true;
  });
  owner->dispatch.destroy_device(device, allocator);
  ReleaseNativeWsiDevice(device, owner);
}

#include "vk_render_pass.hpp"

// Function-body slots preserve cached application/host pointers and give
// unowned calls the correct driver trampoline even with multiple ICDs.
template <size_t... Slots>
inline void* NativeWsiCallback(const char* name, size_t slot, std::index_sequence<Slots...>) {
  if (slot >= MAX_NATIVE_WSI_IMPLEMENTATIONS) return nullptr;
  if (std::strcmp(name, "vkCreateDevice") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNextCreateDevice<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedSurfaceCapabilities<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedSurfaceCapabilities2<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCreateSwapchainKHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCreateSwapchain<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkDestroySwapchainKHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDestroySwapchain<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkGetSwapchainImagesKHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeGetSwapchainImages<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkAcquireNextImageKHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeAcquire<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkAcquireNextImage2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeAcquire2<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkQueuePresentKHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativePresent<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkQueueSubmit") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeSubmit<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkQueueSubmit2") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeSubmit2<Slots, false>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkQueueSubmit2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeSubmit2<Slots, true>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkSetHdrMetadataEXT") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeHdr<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkGetDeviceQueue") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeGetQueue<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkGetDeviceQueue2") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeGetQueue2<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkDestroyDevice") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDestroyDevice<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCreateCommandPool") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCreateCommandPool<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkAllocateCommandBuffers") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeAllocateCommandBuffers<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkResetCommandPool") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeResetCommandPool<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkFreeCommandBuffers") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeFreeCommandBuffers<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkDestroyCommandPool") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDestroyCommandPool<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCreateRenderPass") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCreateRenderPass<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCreateRenderPass2") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCreateRenderPass2<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCreateRenderPass2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCreateRenderPass2KHR<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkDestroyRenderPass") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDestroyRenderPass<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCreateFramebuffer") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCreateFramebuffer<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkDestroyFramebuffer") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDestroyFramebuffer<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCreateImageView") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCreateImageView<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkDestroyImageView") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDestroyImageView<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdEndRenderPass") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeEndDepthPass<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdEndRenderPass2") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeEndDepthPass2<Slots,false>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdEndRenderPass2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeEndDepthPass2<Slots,true>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdBeginRenderPass") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCmdBeginRenderPass<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdBeginRenderPass2") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCmdBeginRenderPass2<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdBeginRenderPass2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCmdBeginRenderPass2KHR<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdSetEvent2") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDepthSetEvent2<Slots, false>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdSetEvent2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDepthSetEvent2<Slots, true>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdWaitEvents") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDepthWaitEvents<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdWaitEvents2") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDepthWaitEvents2<Slots,false>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdWaitEvents2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeDepthWaitEvents2<Slots,true>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdPipelineBarrier") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCmdPipelineBarrier<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdPipelineBarrier2") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCmdPipelineBarrier2<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  if (std::strcmp(name, "vkCmdPipelineBarrier2KHR") == 0) {
    const void* entries[]{reinterpret_cast<const void*>(&HookedNativeCmdPipelineBarrier2KHR<Slots>)...};
    return const_cast<void*>(entries[slot]);
  }
  return nullptr;
}
