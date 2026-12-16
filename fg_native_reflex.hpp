/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <shared_mutex>

#include "fg_input.hpp"

namespace renodx::addons::dlss5::fg::native_reflex {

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

  Slot* Reserve(uint32_t token, uint32_t next) noexcept {
    if (auto* slot = Find(token)) return slot;
    if (next == 0 || highest_ == std::numeric_limits<uint32_t>::max()
        || (last_token_ && static_cast<int32_t>(token - *last_token_) <= 0)) return nullptr;
    highest_ = std::max(next, highest_ + 1);
    last_token_ = token;
    auto& slot = slots_[token % slots_.size()];
    slot = {.token = token, .id = highest_};
    return &slot;
  }

  uint32_t Present(std::optional<uint32_t> token, uint32_t next) noexcept {
    if (next == 0) return 0;
    if (auto* slot = (token ? Find(*token) : nullptr); slot != nullptr && slot->id >= next && slot->slept) {
      return slot->id;
    }
    if (next > highest_) return next;
    return highest_ + 1;
  }

 private:
  std::array<Slot, 8> slots_{};
  std::optional<uint32_t> last_token_;
  uint32_t highest_ = 0;
};

}  // namespace renodx::addons::dlss5::fg::native_reflex

