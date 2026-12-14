/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <cstddef>

namespace native_renderer_slots {

// The Windows COM declarations, including the alternate aggregate-return
// branches, are checked against WinSDK C-interface vtbl layout in the ABI test.
inline constexpr std::size_t DEVICE_GRAPHICS_PSO = 10;
inline constexpr std::size_t DEVICE_ROOT = 16;
inline constexpr std::size_t DEVICE_CBV = 17;
inline constexpr std::size_t DEVICE_SRV = 18;
inline constexpr std::size_t DEVICE_UAV = 19;
inline constexpr std::size_t DEVICE_RTV = 20;
inline constexpr std::size_t DEVICE_COPY_BATCH = 23;
inline constexpr std::size_t DEVICE_COPY = 24;
inline constexpr std::size_t DEVICE2_STREAM_PSO = 47;
inline constexpr std::size_t LIST_TOPOLOGY = 20;
inline constexpr std::size_t LIST_VIEWPORT = 21;
inline constexpr std::size_t LIST_SCISSOR = 22;
inline constexpr std::size_t LIST_ROOT = 30;
inline constexpr std::size_t LIST_TABLE = 32;
inline constexpr std::size_t LIST_DWORD = 34;
inline constexpr std::size_t LIST_DWORDS = 36;
inline constexpr std::size_t LIST_TARGETS = 46;
inline constexpr std::size_t LIST_CLEAR_TARGET = 48;
inline constexpr std::size_t LIST4_BEGIN_PASS = 68;

}  // namespace native_renderer_slots
