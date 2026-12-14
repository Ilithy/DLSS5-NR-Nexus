/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {

// The physical writer records accepted phases for one frozen source. An SDK
// count can identify a retained range but is never a physical acceptance.
class PhysicalGroup {
 public:
  static constexpr uint32_t MAX_PICTURES = 8;
  static constexpr uint32_t INVALID_SYNC = UINT32_MAX;
  struct Time {
    int64_t returned = 0, entered = 0;
    PacingOwner owner = PacingOwner::UNCONFIRMED;
    uint32_t sync = INVALID_SYNC, flags = 0;
  };
  struct Snapshot {
    std::array<Time, MAX_PICTURES> phases;
    uint32_t mask = 0;
    bool complete_range = false, gate_installed = false, pending_gate = false, paced_gate = false, software_waited = false;
    uint32_t streamline_presented = 0;

    PacingOwner FirstOwner() const noexcept {
      return (streamline_presented != 0 ? phases[0].owner : phases[1].owner);
    }
  };

  PhysicalGroup(uint64_t epoch, uint64_t sequence, uint64_t color, uint32_t present_id,
                uint32_t multiplier) noexcept
      : epoch(epoch), sequence(sequence), color(color), present_id(present_id), multiplier(multiplier) {}

  // All calls belong to the single physical writer, possibly transferred to
  // the host for the final B. Index zero is B; it closes the accepted range.
  void Accepted(uint32_t phase, int64_t returned, PacingOwner owner = PacingOwner::UNCONFIRMED,
                int64_t entered = 0, bool complete_range = false, uint32_t sync = INVALID_SYNC, uint32_t flags = 0,
                uint32_t streamline_presented = 0) noexcept {
    if (phase >= multiplier || phase >= MAX_PICTURES || returned <= 0) return;
    const auto previous = mask_.load(std::memory_order_relaxed);
    const auto bit = 1u << phase;
    if ((previous & (1u | bit)) != 0) return;
    phases_[phase] = {.returned = returned, .entered = entered, .owner = owner, .sync = sync, .flags = flags};
    // The caller pairs SL's count with this source's completed provider batch.
    // B publishes it without adding any per-phase DXGI calls or timestamps.
    if (phase == 0 && previous == 0 && complete_range && owner == PacingOwner::STREAMLINE
        && multiplier > 1 && multiplier <= MAX_PICTURES && streamline_presented == multiplier) {
      streamline_presented_ = streamline_presented;
    }
    mask_.store(previous | bit | ((phase == 0 && complete_range) ? COMPLETE_RANGE : 0u), std::memory_order_release);
  }

  void ExpectGate(uint32_t phase) noexcept {
    if (phase < MAX_PICTURES) gates_expected_.fetch_or(1u << phase, std::memory_order_release);
  }

  void ResolveGate(uint32_t phase, bool paced) noexcept {
    if (phase >= MAX_PICTURES) return;
    const auto bit = 1u << phase;
    if (paced) {
      gates_paced_.fetch_or(bit, std::memory_order_relaxed);
      if (phase == 1) first_owner_.store(PacingOwner::NEXUS, std::memory_order_release);
    }
    gates_resolved_.fetch_or(bit, std::memory_order_release);
  }

  void RecordSoftwareWait() noexcept { software_waited_.store(true, std::memory_order_release); }

  Snapshot Read() const noexcept {
    const auto accepted = mask_.load(std::memory_order_acquire);
    Snapshot result{.mask = accepted & (COMPLETE_RANGE - 1u), .complete_range = (accepted & COMPLETE_RANGE) != 0};
    if ((result.mask & 1u) != 0) {
      result.streamline_presented = streamline_presented_;
    }
    for (uint32_t phase = 0; phase < MAX_PICTURES; ++phase) {
      if ((result.mask & (1u << phase)) != 0) result.phases[phase] = phases_[phase];
    }
    const auto resolved = gates_resolved_.load(std::memory_order_acquire);
    const auto expected = gates_expected_.load(std::memory_order_acquire);
    result.gate_installed = expected != 0;
    // The B gate can influence the external-clock observation, but only I gates attribute the pacing owner.
    result.pending_gate = (expected & ~resolved & ~1u) != 0;
    result.paced_gate = gates_paced_.load(std::memory_order_acquire) != 0;
    result.software_waited = software_waited_.load(std::memory_order_acquire);
    if ((result.mask & 2u) != 0) {
      const auto asynchronous = first_owner_.load(std::memory_order_acquire);
      if (asynchronous != PacingOwner::UNCONFIRMED) result.phases[1].owner = asynchronous;
    }
    return result;
  }

  const uint64_t epoch, sequence, color;
  const uint32_t present_id, multiplier;
  std::atomic_bool base_accepted{false};  // Existing retained-B writer receipt.

 private:
  static constexpr uint32_t COMPLETE_RANGE = 1u << MAX_PICTURES;
  std::array<Time, MAX_PICTURES> phases_{};
  uint32_t streamline_presented_ = 0;
  std::atomic_uint32_t mask_{0};
  std::atomic<PacingOwner> first_owner_{PacingOwner::UNCONFIRMED};
  std::atomic_uint32_t gates_expected_{0}, gates_resolved_{0}, gates_paced_{0};
  std::atomic_bool software_waited_{false};
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
