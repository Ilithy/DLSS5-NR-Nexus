/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace native_renderer_shader {

struct Register {
  uint32_t space = 0;
  uint32_t reg = 0;

  bool operator==(const Register&) const = default;
};

struct Bindings {
  std::array<Register, 2> textures{};
  uint32_t count = 0;
};

// Read the resource declarations of a pixel shader accepted by the device.
// PSV gives an upper bound on access, not the branch taken or the color math.
// The container can have unaligned part headers even on a valid shader.
[[nodiscard]] inline Bindings Read(std::span<const std::byte> shader) {
  const auto word = [](std::span<const std::byte> bytes, size_t offset) {
    uint32_t value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
  };
  if (shader.size() < 32 || word(shader, 0) != 0x43425844u  // DXBC
      || word(shader, 20) != 1 || word(shader, 24) != shader.size()) return {};
  const auto parts = word(shader, 28);
  if (parts > (shader.size() - 32) / 4) return {};
  size_t end = 32 + 4 * static_cast<size_t>(parts);
  std::span<const std::byte> psv;
  bool pixel = false;
  bool features = false;
  for (size_t i = 0; i < parts; ++i) {
    const size_t start = word(shader, 32 + 4 * i);
    if (start < end || start > shader.size() - 8) return {};
    const auto size = word(shader, start + 4);
    if (size > shader.size() - start - 8) return {};
    end = start + 8 + size;
    const auto part = shader.subspan(start + 8, size);
    switch (word(shader, start)) {
      case 0x4C495844u: {  // DXIL program header, pixel shader model 6.x
        if (pixel || size < 28 || (size % 4) != 0 || (word(part, 0) >> 4) != 6
            || word(part, 4) != size / 4 || word(part, 8) != 0x4C495844u || (word(part, 12) >> 8) != 1) return {};
        const auto offset = word(part, 16);
        if (offset < 16 || offset > size - 12 || word(part, 20) < 4 || word(part, 20) > size - 8 - offset
            || word(part, 8 + offset) != 0xDEC04342u) return {};
        pixel = true;
        break;
      }
      case 0x30494653u:  // SFI0. Directly indexed resource/sampler heaps bypass the tables.
        if (features || size != 8 || (word(part, 0) & 0x06000000u) != 0 || word(part, 4) != 0) return {};
        features = true;
        break;
      case 0x30565350u:  // PSV0
        if (!psv.empty() || size < 4) return {};
        psv = part;
        break;
    }
  }
  if (!features || !pixel || psv.empty()) return {};

  // DXC's PSVRuntimeInfo1..3 share a prefix. Require pixel stage, no depth
  // or per-sample output, no view-dependent rendering and one output.
  const auto runtime = word(psv, 0);
  if ((runtime != 36 && runtime != 48 && runtime != 52) || psv.size() < runtime + 12
      || psv[4] != std::byte{0} || psv[5] != std::byte{0}
      || psv[28] != std::byte{0} || psv[29] != std::byte{0} || psv[33] != std::byte{1}) return {};
  const auto count = word(psv, runtime + 4);
  // The older 16-byte binding records lack the texture dimension.
  constexpr size_t BINDING_BYTES = 24;
  if (count == 0 || word(psv, runtime + 8) != BINDING_BYTES || count > (psv.size() - runtime - 12) / BINDING_BYTES) {
    return {};
  }
  Bindings result;
  auto rows = psv.subspan(runtime + 12);
  for (uint32_t i = 0; i < count; ++i, rows = rows.subspan(BINDING_BYTES)) {
    const auto type = word(rows, 0);
    const Register slot{.space = word(rows, 4), .reg = word(rows, 8)};
    const auto kind = word(rows, 16);
    if (slot.reg == UINT32_MAX || word(rows, 12) != slot.reg || word(rows, 20) != 0) return {};
    if ((type == 1 && kind == 14) || (type == 2 && kind == 13)) continue;  // Sampler or CBV
    if (type != 3 || kind != 2 || result.count == result.textures.size()
        || (result.count != 0 && slot == result.textures[0])) return {};
    result.textures[result.count++] = slot;  // Typed Texture2D SRV
  }
  return result;
}

}  // namespace native_renderer_shader
