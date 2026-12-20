/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in the Vulkan WSI owner. A physical-device query precedes
// swapchain creation, so its offer belongs to the instance/surface, not
// to any one VkSwapchainKHR or to whichever window currently has focus.
struct SurfaceWindow {
  HWND window = nullptr;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  std::weak_ptr<NativeWsiDevice> owner;
  VkExtent2D offered{};
  bool withdrawn = false;

  bool CanOffer(const std::shared_ptr<NativeWsiDevice>& device) const noexcept {
    if (physical && physical != device->dispatch.physical) return false;
    const auto current = owner.lock();
    return !current || (current == device && !withdrawn);
  }
};
inline std::unordered_map<VkInstance, std::unordered_map<VkSurfaceKHR, SurfaceWindow>> surface_windows;

inline SurfaceWindow* FindSurfaceLocked(VkInstance instance, VkSurfaceKHR surface) noexcept {
  const auto found = surface_windows.find(instance);
  if (found == surface_windows.end()) return nullptr;
  const auto entry = found->second.find(surface);
  return (entry != found->second.end() ? &entry->second : nullptr);
}

enum class VideoExtentOffer { NONE, CURRENT, PREVIOUS };

inline VideoExtentOffer VideoExtentFor(const temporal_backend::vulkan::Device& device,
    const VkSwapchainCreateInfoKHR& info, const std::shared_ptr<NativeWsiDevice>& owner) {
  std::lock_guard lock(context_mutex);
  const auto* surface = FindSurfaceLocked(device.instance, info.surface);
  if (!surface || !surface->physical || surface->physical != device.physical) return VideoExtentOffer::NONE;
  // Another logical device on this adapter can use its own legal WSI scaling.
  for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node; node = node->pNext) {
    if (node->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_SCALING_CREATE_INFO_KHR
        && reinterpret_cast<const VkSwapchainPresentScalingCreateInfoKHR*>(node)->scalingBehavior) {
      return VideoExtentOffer::NONE;
    }
  }
  return owner && surface->owner.lock() == owner && !surface->withdrawn
      ? VideoExtentOffer::CURRENT : VideoExtentOffer::PREVIOUS;
}

inline VkResult NativeSurfaceCapabilities(const temporal_backend::vulkan::Device& device,
    const std::shared_ptr<NativeWsiDevice>& owner, VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR* caps) {
  // A physical-device offer survives logical-device destruction. Never use a
  // trampoline cached by the old device to validate its successor's request.
  auto query = owner ? owner->native_capabilities : nullptr;
  if (!query && device.instance_proc) {
    query = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
        device.instance_proc(device.instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
  }
  return query ? query(device.physical, surface, caps) : VK_ERROR_INITIALIZATION_FAILED;
}

inline bool FixedSurfaceExtent(const VkSurfaceCapabilitiesKHR& caps) noexcept {
  const auto current = caps.currentExtent;
  return current.width != UINT32_MAX && current.height != UINT32_MAX
      && current.width == caps.minImageExtent.width && current.width == caps.maxImageExtent.width
      && current.height == caps.minImageExtent.height && current.height == caps.maxImageExtent.height;
}

// A second query can replace the last offer before the application creates
// its first chain. Only the live fixed Win32 extent can prove a native match.
inline bool NeedsVideoExtent(const VkSurfaceCapabilitiesKHR& caps, VkExtent2D requested) noexcept {
  return FixedSurfaceExtent(caps) && (caps.currentExtent.width != requested.width || caps.currentExtent.height != requested.height);
}

inline VkExtent2D VideoInputExtent(VkExtent2D native, uint32_t percent) noexcept {
  // Prefer an exact aspect ratio at the requested whole percent. For example,
  // 67% of 3840x2160 can be 2560x1440, filling all 3840 output columns.
  const auto units = std::gcd(native.width, native.height);
  if ((units * percent) % 100u == 0) return {native.width * percent / 100u, native.height * percent / 100u};
  for (const uint32_t step : {2u, 1u}) {
    const auto scaled = ((units * percent + 50u * step) / (100u * step)) * step;
    if (scaled && scaled < units && (scaled * 100u + units / 2u) / units == percent) {
      return {native.width / units * scaled, native.height / units * scaled};
    }
  }
  return {(native.width * percent + 50u) / 100u, (native.height * percent + 50u) / 100u};
}

inline void OfferVideoExtent(VkPhysicalDevice physical, VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR* caps) {
  const auto percent = sr::video::RequestedVulkanInputPercent();
  if (!caps || percent >= 100 || !temporal_callbacks_active.load() || !RequestedVulkanOutput().video || NrYieldsToForeign()
      || !(caps->supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return;
  const auto native = caps->currentExtent;
  if (!native.width || !native.height || !FixedSurfaceExtent(*caps)) return;
  std::shared_ptr<NativeWsiDevice> owner;
  {
    std::shared_lock lock(native_wsi_mutex);
    for (const auto& [_, candidate] : native_wsi_devices) {
      if (candidate->dispatch.physical != physical) continue;
      if (owner || !candidate->native_capabilities || !candidate->SupportsDxgi()) return;
      owner = candidate;
    }
  }
  if (!owner) return;
  const auto& dispatch = owner->dispatch;
  HWND hwnd = nullptr;
  {
    std::lock_guard lock(context_mutex);
    const auto* entry = FindSurfaceLocked(dispatch.instance, surface);
    if (!entry || !entry->CanOffer(owner)) return;
    hwnd = entry->window;
  }
  DWORD pid = 0;
  RECT client{};
  if (!hwnd || !GetWindowThreadProcessId(hwnd, &pid) || pid != GetCurrentProcessId()
      || GetAncestor(hwnd, GA_ROOTOWNER) != hwnd || (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
      || IsIconic(hwnd) || !GetClientRect(hwnd, &client)
      || client.right != static_cast<LONG>(native.width) || client.bottom != static_cast<LONG>(native.height)) return;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    const auto& module = temporal_backend::client::modules.current;
    if (!module || !module->create_frontend12) return;
  }
  const auto scaled = VideoInputExtent(native, percent);
  if (!scaled.width || !scaled.height || scaled.width >= native.width || scaled.height >= native.height) return;
  bool changed = false;
  {
    std::lock_guard lock(context_mutex);
    auto* entry = FindSurfaceLocked(dispatch.instance, surface);
    if (!entry || entry->window != hwnd || !entry->CanOffer(owner)) return;
    changed = entry->owner.expired() || entry->offered.width != scaled.width || entry->offered.height != scaled.height;
    entry->physical = physical;
    entry->owner = owner;
    entry->withdrawn = false;
    entry->offered = scaled;
    caps->currentExtent = caps->minImageExtent = caps->maxImageExtent = scaled;
  }
  if (changed) {
    Log(reshade::log::level::info, std::format("Vulkan VSR offered {}x{} on {}x{} client ({}%)",
        scaled.width, scaled.height, native.width, native.height, percent));
  }
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedSurfaceCapabilities(VkPhysicalDevice physical, VkSurfaceKHR surface,
                                                    VkSurfaceCapabilitiesKHR* caps) {
  NativeWsiLease lease;
  const auto call = UnownedNativeEntry<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
      "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", Slot);
  if (!call) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = call(physical, surface, caps);
  if (result == VK_SUCCESS) {
    GuardHook([&] { OfferVideoExtent(physical, surface, caps); });
  }
  return result;
}

template <size_t Slot>
inline VkResult VKAPI_CALL HookedSurfaceCapabilities2(VkPhysicalDevice physical,
    const VkPhysicalDeviceSurfaceInfo2KHR* info, VkSurfaceCapabilities2KHR* caps) {
  NativeWsiLease lease;
  const auto call = UnownedNativeEntry<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
      "vkGetPhysicalDeviceSurfaceCapabilities2KHR", Slot);
  if (!call) return VK_ERROR_INITIALIZATION_FAILED;
  const auto result = call(physical, info, caps);
  if (result == VK_SUCCESS && info && caps) {
    GuardHook([&] { OfferVideoExtent(physical, info->surface, &caps->surfaceCapabilities); });
  }
  return result;
}
