/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <vulkan/vulkan.h>

namespace renodx::addons::dlss5::temporal::vulkan {

// The downstream create call declares every queue, including any the host or
// Nexus added. A primary buffer may execute on any queue of its pool family;
// knowing which queue executed a previous buffer does not restrict this one.
class BorrowedPrimaryQueues {
 public:
  void Capture(std::span<const VkQueueFamilyProperties> families,
               std::span<const VkDeviceQueueCreateInfo> queues) {
    families_.assign(families.size(), Family{});
    pools_.clear();
    commands_.clear();
    for (const auto& queue : queues) {
      if (queue.queueFamilyIndex >= families_.size() || queue.queueCount == 0) continue;
      auto& family = families_[queue.queueFamilyIndex];
      if (family.declared) {
        // Even a separately declared protected queue is part of this family.
        family.eligible = false;
        continue;
      }
      family = {
          .flags = queue.flags,
          .eligible = queue.queueCount == 1
              && (queue.flags & VK_DEVICE_QUEUE_CREATE_PROTECTED_BIT) == 0
              && (families[queue.queueFamilyIndex].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0,
          .declared = true};
    }
  }

  void ObserveQueue(uint32_t family, uint32_t index, VkDeviceQueueCreateFlags flags, VkQueue queue) {
    if (!IsEligible(family) || index != 0 || flags != families_[family].flags || queue == VK_NULL_HANDLE) return;
    auto& slot = families_[family];
    if (slot.queue != VK_NULL_HANDLE && slot.queue != queue) {
      slot.eligible = false;
      slot.queue = VK_NULL_HANDLE;
      return;
    }
    slot.queue = queue;
  }

  void ObservePool(VkCommandPool pool, const VkCommandPoolCreateInfo& info) {
    // Capture runs only after all allocation and destruction hooks attach.
    if (pool == VK_NULL_HANDLE || info.queueFamilyIndex >= families_.size()) return;
    // A multi-queue family cannot identify the submitting queue, but its
    // command buffer level is still definitive until free or pool destruction.
    pools_.try_emplace(pool, Pool{.family = info.queueFamilyIndex,
                                 .protected_pool = (info.flags & VK_COMMAND_POOL_CREATE_PROTECTED_BIT) != 0});
  }

  void ObserveAllocation(const VkCommandBufferAllocateInfo& info, std::span<const VkCommandBuffer> buffers) {
    const auto pool = pools_.find(info.commandPool);
    if (pool == pools_.end()) return;
    const bool secondary = info.level == VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    if (!secondary && (pool->second.protected_pool || !IsEligible(pool->second.family))) return;
    for (const auto buffer : buffers) {
      if (buffer != VK_NULL_HANDLE) {
        pool->second.commands.insert(buffer);
        commands_.insert_or_assign(buffer, Allocation{pool->second.family, secondary});
      }
    }
  }

  VkQueue Queue(VkCommandBuffer buffer, bool* secondary = nullptr) const {
    const auto found = commands_.find(buffer);
    if (secondary) *secondary = found != commands_.end() && found->second.secondary;
    if (found == commands_.end() || found->second.secondary || !IsEligible(found->second.family)) return VK_NULL_HANDLE;
    return families_[found->second.family].queue;
  }

  template <typename Retire>
  void Free(VkCommandPool pool, std::span<const VkCommandBuffer> buffers, Retire&& retire) {
    const auto found = pools_.find(pool);
    if (found == pools_.end()) return;
    for (const auto buffer : buffers) {
      if (found->second.commands.erase(buffer) == 0) continue;
      retire(buffer);
      commands_.erase(buffer);
    }
  }

  template <typename Retire>
  void ResetPool(VkCommandPool pool, Retire&& retire) const {
    const auto found = pools_.find(pool);
    if (found == pools_.end()) return;
    for (const auto buffer : found->second.commands) {
      retire(buffer);
    }
  }

  template <typename Retire>
  void DestroyPool(VkCommandPool pool, Retire&& retire) {
    const auto found = pools_.find(pool);
    if (found == pools_.end()) return;
    for (const auto buffer : found->second.commands) {
      retire(buffer);
      commands_.erase(buffer);
    }
    pools_.erase(found);
  }

 private:
  bool IsEligible(uint32_t family) const {
    return family < families_.size() && families_[family].eligible;
  }

  struct Family {
    VkQueue queue = VK_NULL_HANDLE;
    VkDeviceQueueCreateFlags flags = 0;
    bool eligible = false;
    bool declared = false;
  };

  struct Pool {
    uint32_t family;
    bool protected_pool;
    std::unordered_set<VkCommandBuffer> commands;
  };

  struct Allocation {
    uint32_t family;
    bool secondary;
  };

  std::vector<Family> families_;
  std::unordered_map<VkCommandPool, Pool> pools_;
  std::unordered_map<VkCommandBuffer, Allocation> commands_;
};

}  // namespace renodx::addons::dlss5::temporal::vulkan
