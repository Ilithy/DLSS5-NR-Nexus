/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <shared_mutex>

#include "fg_input.hpp"

namespace renodx::addons::dlss5::fg::native_reflex {

inline std::atomic_bool active{false};  // Saved experimental request, applied at game startup.

// One observer for the live DLSS-G frontend, kept alive until its window owner
// unregisters. Stats and the native SDK's callable entry points stay with SL.
enum class WaitResult { ORIGINAL, TRANSFERRED, FAILED_AFTER_TRANSFER };
using Yield = bool (*)() noexcept;
using Wait = WaitResult (*)(void*, const input::Lease&, uint32_t, Yield) noexcept;
using Marker = void (*)(void*, const input::Lease&, uint32_t, uint8_t) noexcept;

class Target {
 public:
  void Bind(void* owner, Wait wait, Marker marker) {
    std::unique_lock lock(mutex_);
    owner_ = owner;
    wait_ = wait;
    marker_ = marker;
  }

  void Unbind(const void* owner) {
    std::unique_lock lock(mutex_);
    if (owner_ == owner) owner_ = nullptr;
  }

  WaitResult Sleep(uint32_t token, Yield yield) const noexcept {
    std::shared_lock lock(mutex_);
    const auto lease = input::route.Current();
    if (owner_ == nullptr || !lease || lease.source != input::Source::DLSS_G) return WaitResult::ORIGINAL;
    return wait_(owner_, lease, token, yield);
  }

  void Mark(uint32_t token, uint8_t phase) const noexcept {
    std::shared_lock lock(mutex_);
    const auto lease = input::route.Current();
    if (owner_ != nullptr && lease && lease.source == input::Source::DLSS_G) marker_(owner_, lease, token, phase);
  }

 private:
  mutable std::shared_mutex mutex_;
  void* owner_ = nullptr;
  Wait wait_ = nullptr;
  Marker marker_ = nullptr;
};

inline Target target;

// XeLL and XeFG must use the same increasing SDK ID. A real Streamline token
// decides which reservation is presented; skipped game frames never donate
// their Sleep/marker IDs to the next frame.
class FrameIds {
 public:
  struct Slot {
    uint32_t token = 0;
    uint32_t id = 0;
    uint8_t marks = 0;
    bool attempted = false, slept = false;
  };

  Slot* Find(uint32_t token) noexcept {
    auto& slot = slots_[token % slots_.size()];
    return slot.id != 0 && slot.token == token ? &slot : nullptr;
  }

  void Confirm(uint32_t token, uint32_t id) noexcept {
    anchor_ = {.token = token, .id = id};
  }

  Slot* Reserve(uint32_t token, uint32_t next) noexcept {
    if (auto* slot = Find(token)) return slot->id >= next ? slot : nullptr;
    const auto advance = static_cast<int32_t>(token - anchor_.token);
    if (anchor_.id == 0 || next == 0 || advance <= 0 || static_cast<size_t>(advance) > slots_.size()
        || static_cast<uint64_t>(anchor_.id) + advance > std::numeric_limits<uint32_t>::max()) return nullptr;
    const auto id = anchor_.id + static_cast<uint32_t>(advance);
    if (id < next || id <= last_reservation_) return nullptr;
    last_reservation_ = id;
    auto& slot = slots_[token % slots_.size()];
    slot = {.token = token, .id = id};
    return &slot;
  }

  uint32_t Present(std::optional<uint32_t> token, uint32_t next) noexcept {
    if (auto* slot = (token ? Find(*token) : nullptr); slot != nullptr && slot->id >= next && slot->slept) {
      return slot->id;
    }
    // Beside the game thread, the render thread can still be presenting an
    // older token. A reservation for a later token cannot change its ID.
    return next;
  }

 private:
  std::array<Slot, 8> slots_{};
  Slot anchor_;
  uint32_t last_reservation_ = 0;
};

}  // namespace renodx::addons::dlss5::fg::native_reflex

