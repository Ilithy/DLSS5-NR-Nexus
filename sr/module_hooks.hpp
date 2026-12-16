/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <type_traits>
#include <utility>

#include "../detour_guard.hpp"
#include "frame_dx12.hpp"

namespace renodx::addons::dlss5::sr {

// A public loader can invoke another public entry point. Only the outer
// call chooses the writer, even if a proxy forwards to a different SDK.
struct ProviderCallScope {
  inline static thread_local bool inside = false;
  const bool nested = std::exchange(inside, true);
  ~ProviderCallScope() { inside = nested; }
};

struct ProviderCounters {
  std::atomic_uint64_t installed{0}, seen_create{0}, seen_dispatch{0};
  std::atomic_uint64_t last_create_type{0}, last_dispatch_type{0};
  std::atomic_uint64_t created{0}, calls{0}, forwarded{0}, attempted{0}, replaced{0}, failed{0};
  std::atomic_uint64_t unknown_context{0}, invalid_input{0};
};

// Each loaded copy needs its own dispatch and context lifetime. Backends
// that also identify resources via a factory must attach that export in
// the same transaction.
template <size_t OptionalCount = 0, size_t PrimaryCount = 3, typename Dispatch = DispatchFn, typename Enabled = EnabledFn>
struct ModuleHooks {
  static constexpr size_t MAX_MODULES = 8;

  struct Table {
    HMODULE module = nullptr;
    uint64_t generation = 0;
    std::array<void*, PrimaryCount> real{};
    std::array<FARPROC, OptionalCount> optional{};
    Dispatch dispatch = nullptr;
    RetireFn retire = nullptr;
    Enabled enabled{};
  };

  struct Call {
    Table slot;
    bool ready;
    std::atomic_uint32_t* active;

    Call(const Table& table, std::atomic_uint32_t* count) noexcept
        : slot(table), ready(table.module != nullptr), active(count) {
      active->fetch_add(1, std::memory_order_relaxed);
    }
    Call(const Call&) = delete;
    Call& operator=(const Call&) = delete;
    ~Call() { active->fetch_sub(1, std::memory_order_release); }
  };

  struct Slot {
    std::shared_mutex mutex;
    Table table;
    std::atomic_uint32_t active{0};
    uint64_t image = 0;
    std::array<void*, PrimaryCount> exports{};
    std::array<detour_guard::Record, PrimaryCount> records{};
    std::array<detour_guard::Hook, PrimaryCount> hooks{};

    // Snapshot the complete table before releasing the lock. Never hold a
    // lock across an SDK call, which can reenter through another module.
    [[nodiscard]] Call Enter() noexcept {
      const std::shared_lock lock(mutex);
      return Call(table, &active);
    }

    bool Intact() const noexcept {
      if (!table.module || detour_guard::ImageIdentity(table.module) != image) return false;
      for (const auto& record : records) {
        const auto head = detour_guard::Classify(record);
        if (head != detour_guard::Head::kOurs && head != detour_guard::Head::kForeign) return false;
      }
      return true;
    }

    // The caller holds the installation lock and this slot's write lock.
    void Detach() noexcept {
      const bool same_image = detour_guard::ImageIdentity(table.module) == image;
      const bool in_use = active.load(std::memory_order_acquire) != 0;
      for (const auto& hook : hooks) {
        if (*hook.real == nullptr) continue;
        if (!same_image) {
          detour_guard::Forget(hook);
        } else if (in_use) {
          // Process detach must not wait for application threads or free a
          // trampoline a callback already borrowed.
          detour_guard::Neutralize(hook.real, hook.detour, *hook.record);
          detour_guard::Forget(hook);
        } else {
          detour_guard::Detach(hook);
        }
      }
      // A wrapper reached just before detach can still enter after the
      // write lock is released. Forward it without touching SR state.
      table = {.real = (same_image ? exports : std::array<void*, PrimaryCount>{})};
    }
  };

  std::shared_mutex mutex;
  std::array<Slot, MAX_MODULES> slots;
  uint64_t generation = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  ProviderCounters counters;
#endif

  void Count(std::atomic_uint64_t ProviderCounters::* event) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    (counters.*event).fetch_add(1, std::memory_order_relaxed);
#else
    (void)event;
#endif
  }

  // Query exports have no context argument. Check the owning installation
  // rather than treating the mere presence of a factory symbol as a binding.
  Table Find(HMODULE module, uint64_t owner = 0) noexcept {
    const std::shared_lock installation(mutex);
    for (const auto& slot : slots) {
      if (module && slot.table.module != module) continue;
      if (owner && slot.table.generation != owner) continue;
      if (slot.Intact()) return slot.table;
    }
    return {};
  }

  // Called from the periodic module scan, including scans on which no SR
  // library remains. An unloaded provider has no Destroy callback to wait for.
  auto Sweep() noexcept {
    std::array<std::pair<uint64_t, RetireFn>, MAX_MODULES> dropped{};
    size_t count = 0;
    {
      const std::unique_lock installation(mutex);
      for (auto& slot : slots) {
        if (slot.table.module == nullptr) continue;
        if (slot.Intact()) continue;
        const std::unique_lock lock(slot.mutex);
        if (slot.active.load(std::memory_order_acquire) != 0) continue;
        dropped[count++] = {slot.table.generation, slot.table.retire};
        slot.Detach();
      }
    }
    return dropped;
  }

  template <typename ContextMap, typename Identify, typename SelectRetire = std::nullptr_t>
  void Sweep(ContextMap* contexts, Source source, Identify identify, SelectRetire select_retire = nullptr) noexcept {
    // The SDK release can reenter hooks. Do not call it under the module
    // lock or a parallel-map callback, or allocate memory during cleanup.
    for (const auto& [unloaded, retire] : Sweep()) {
      if (unloaded == 0) break;
      for (;;) {
        std::optional<typename ContextMap::key_type> stale;
        contexts->for_each([&](const auto& entry) {
          if (!stale && identify(entry).first == unloaded) stale = entry.first;
        });
        if (!stale) break;
        uintptr_t retired = 0;
        RetireFn release = retire;
        contexts->erase_if(*stale, [&](const auto& entry) {
          const auto [owner, context] = identify(entry);
          if (owner != unloaded) return false;
          retired = context;
          // A shared core DLL may own both D3D11 and D3D12 contexts.
          if constexpr (!std::is_same_v<SelectRetire, std::nullptr_t>) release = select_retire(entry);
          return true;
        });
        if (retired != 0) release(source, retired);
      }
    }
  }

  template <typename FindDetours>
  bool Install(HMODULE module, Dispatch dispatch, RetireFn retire, Enabled enabled,
               const std::array<const char*, PrimaryCount>& names, const std::array<const char*, OptionalCount>& optional_names,
               FindDetours find_detours) noexcept {
    if (module == nullptr || enabled == nullptr) return false;
    // Stateless SDK queries do not own a context or a dispatch callback.
    if constexpr (!std::is_same_v<Dispatch, std::nullptr_t>) {
      if (dispatch == nullptr || retire == nullptr) return false;
    }
    const uint64_t image = detour_guard::ImageIdentity(module);
    if (image == 0) return false;
    Table candidate{.module = module, .dispatch = dispatch, .retire = retire, .enabled = enabled};
    for (size_t i = 0; i < names.size(); ++i) {
      candidate.real[i] = reinterpret_cast<void*>(GetProcAddress(module, names[i]));
      if (candidate.real[i] == nullptr) return false;
      // PE forwarders point into another image. Only install on the owner,
      // otherwise unloading the forwarding DLL would orphan live detours.
      const auto offset = reinterpret_cast<uintptr_t>(candidate.real[i]) - reinterpret_cast<uintptr_t>(module);
      if (offset >= static_cast<uint32_t>(image)) return false;
    }
    for (size_t i = 0; i < optional_names.size(); ++i) {
      candidate.optional[i] = GetProcAddress(module, optional_names[i]);
    }
    const std::unique_lock installation(mutex);
    size_t selected = slots.size();
    for (size_t i = 0; i < slots.size(); ++i) {
      auto& slot = slots[i];
      if (slot.table.module != nullptr) {
        if (slot.exports == candidate.real) return true;
        // Do not attach a second wrapper over an alias of one of the
        // original exports. A partial set cannot own an SR context.
        for (size_t j = 0; j < names.size(); ++j) {
          if (slot.exports[j] == candidate.real[j]) return false;
        }
        continue;
      }
      if (selected == slots.size() && slot.active.load(std::memory_order_acquire) == 0) selected = i;
    }
    if (selected == slots.size() || detour_guard::ImageIdentity(module) != image) return false;
    static const auto wrappers = [&]<size_t... Index>(std::index_sequence<Index...>) {
      return std::array{find_detours.template operator()<Index>()...};
    }(std::make_index_sequence<MAX_MODULES>{});
    auto& slot = slots[selected];
    const std::unique_lock lock(slot.mutex);
    slot.image = image;
    slot.exports = candidate.real;
    slot.table = candidate;
    slot.table.generation = ++generation;
    for (size_t i = 0; i < names.size(); ++i) {
      slot.hooks[i] = {.name = names[i], .real = &slot.table.real[i], .detour = wrappers[selected][i],
                       .record = &slot.records[i]};
    }
    try {
      size_t failed = 0;
      if (detour_guard::AttachAll(slot.hooks, &failed) == slot.hooks.size()) {
        Count(&ProviderCounters::installed);
        return true;
      }
    } catch (...) {
      // Resolving the public API must not turn an allocation failure into a
      // failure of the game's own upscaler.
    }
    slot.Detach();
    return false;
  }

  void Uninstall() noexcept {
    const std::unique_lock installation(mutex);
    for (auto& slot : slots) {
      if (slot.table.module == nullptr) continue;
      const std::unique_lock lock(slot.mutex);
      slot.Detach();
    }
  }
};

}  // namespace renodx::addons::dlss5::sr
