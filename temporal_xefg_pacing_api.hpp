/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg {

// One source can supply a base plus up to five XeSS-FG interpolation phases.
inline constexpr uint32_t MAX_OUTPUT_INTERPOLATIONS = 5;

// STREAMLINE describes a proxy created with the window. The saved fallback
// preference is one of the first four modes and can change independently.
enum class PacingMode : uint8_t { DRIVER_PREFERRED = 0, INTEL_SDK = 1, NVIDIA_DRIVER = 2, NEXUS_SOFTWARE = 3, STREAMLINE };

enum class PacingAdmission : uint8_t { NEXUS, INTEL_SDK, TRY_DRIVER, REQUIRE_DRIVER, UNSUPPORTED, STREAMLINE };

enum class PacingAttempt : uint8_t {
  NOT_ATTEMPTED,
  WARMUP,
  DRIVER_UNAVAILABLE,
  DRIVER_REJECTED,
  DRIVER_NOT_CONFIRMED,
  DRIVER_CONFIRMED,
};

constexpr bool SupportsSoftwarePacedOutputCount(uint32_t outputs) noexcept {
  return outputs >= 3 && outputs <= MAX_OUTPUT_INTERPOLATIONS + 1;
}

constexpr bool RequestsNexusSoftwarePacing(PacingMode mode, uint32_t interpolations) noexcept {
  return mode == PacingMode::NEXUS_SOFTWARE && SupportsSoftwarePacedOutputCount(interpolations + 1);
}

constexpr PacingAdmission ResolvePacingAdmission(PacingMode mode, uint32_t interpolations) noexcept {
  if (interpolations <= 1 && mode != PacingMode::STREAMLINE) return PacingAdmission::NEXUS;
  switch (mode) {
    case PacingMode::STREAMLINE: return PacingAdmission::STREAMLINE;
    case PacingMode::DRIVER_PREFERRED: return PacingAdmission::TRY_DRIVER;
    case PacingMode::INTEL_SDK: return PacingAdmission::INTEL_SDK;
    case PacingMode::NVIDIA_DRIVER: return PacingAdmission::REQUIRE_DRIVER;
    case PacingMode::NEXUS_SOFTWARE:
      return RequestsNexusSoftwarePacing(mode, interpolations) ? PacingAdmission::NEXUS : PacingAdmission::UNSUPPORTED;
  }
  return PacingAdmission::INTEL_SDK;
}

constexpr std::optional<PacingAttempt> StrictPacingSourceBlock(
    PacingMode mode, uint32_t interpolations, bool driver_path_available,
    std::optional<PacingAttempt> driver_block = {}) noexcept {
  if (ResolvePacingAdmission(mode, interpolations) != PacingAdmission::REQUIRE_DRIVER) return std::nullopt;
  if (!driver_path_available) return PacingAttempt::DRIVER_UNAVAILABLE;
  return driver_block;
}

class PacingSelection {
 public:
  using Clock = std::chrono::steady_clock;

  bool Select(PacingMode mode, uint32_t interpolations, Clock::time_point now = Clock::now()) noexcept {
    if (mode_ == mode && interpolations_ == interpolations) {
      // The application selects at the next source boundary. Rearming a
      // probe must leave the SDK's already-started batch intact.
      if (strict_block_ && now >= retry_at_) {
        strict_block_.reset();
      }
      return false;
    }
    mode_ = mode;
    interpolations_ = interpolations;
    strict_block_.reset();
    return true;
  }

  PacingAdmission Admission(uint32_t interpolations) const noexcept {
    return ResolvePacingAdmission(mode_, interpolations);
  }

  void RecordAttempt(PacingAttempt attempt, Clock::time_point now = Clock::now()) noexcept {
    if (Admission(interpolations_) != PacingAdmission::REQUIRE_DRIVER || strict_block_) return;
    if (attempt == PacingAttempt::DRIVER_REJECTED || attempt == PacingAttempt::DRIVER_UNAVAILABLE) {
      // The active SDK batch still owns every native submission, including B.
      // This refusal is consumed when admitting a subsequent source.
      strict_block_ = attempt;
      retry_at_ = now + std::chrono::seconds(2);
    }
  }

  std::optional<PacingAttempt> StrictBlock() const noexcept { return strict_block_; }

 private:
  PacingMode mode_ = PacingMode::DRIVER_PREFERRED;
  uint32_t interpolations_ = 1;
  std::optional<PacingAttempt> strict_block_;
  Clock::time_point retry_at_{};
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg
