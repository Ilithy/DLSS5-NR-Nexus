/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>

#include <atomic>
#include <memory>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

// The one reserved SL host owns the textures until shutdown. A callback
// without an NGX feature binding can identify these tags by address only,
// including on another thread and after a Present has returned.
class ColorOnlyTags {
 public:
  ColorOnlyTags() = default;
  ColorOnlyTags(const ColorOnlyTags&) = delete;
  ColorOnlyTags& operator=(const ColorOnlyTags&) = delete;
  ~ColorOnlyTags() { Reset(); }

  void Publish(ID3D12Resource* motion, ID3D12Resource* depth) {
    active_.store(std::make_shared<Lease>(this, motion, depth), std::memory_order_release);
  }

  void Reset() noexcept {
    auto lease = active_.load(std::memory_order_acquire);
    if (lease && lease->owner == this) active_.compare_exchange_strong(lease, nullptr);
  }

  bool Rejected() const noexcept {
    const auto lease = active_.load(std::memory_order_acquire);
    return lease && lease->owner == this && lease->rejected.load(std::memory_order_acquire);
  }

  template <typename Matches>
  static bool RejectUnbound(Matches matches) noexcept {
    // Parameter access may outlive shutdown. Only the lease observed before
    // entering the SDK can be rejected, never a subsequent host.
    const auto lease = active_.load(std::memory_order_acquire);
    if (!lease || !matches(lease->motion, lease->depth)) return false;
    lease->rejected.store(true, std::memory_order_release);
    return true;
  }

 private:
  struct Lease {
    const ColorOnlyTags* owner;
    ID3D12Resource* motion;
    ID3D12Resource* depth;
    std::atomic_bool rejected{false};
  };
  static inline std::atomic<std::shared_ptr<Lease>> active_{};
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline
