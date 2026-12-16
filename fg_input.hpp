/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>

namespace renodx::addons::dlss5::fg::input {

// Stored values are independent of the engine IDs in existing profiles.
enum class Source : uint32_t { NEXUS = 0, DLSS_G = 1, FSR_FG = 2, FSR_30_FG = 3, XESS_FG = 4 };
inline constexpr char kKey[] = "NRFrameGenerationInput";
inline constexpr auto kLastSource = static_cast<uint32_t>(Source::XESS_FG);

}  // namespace renodx::addons::dlss5::fg::input
