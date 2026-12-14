/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included in the native renderer fixture. Only the container metadata is
// exercised here. The synthetic program is never submitted to a device.
inline void CheckShaderMetadata() {
  using native_renderer_shader::Read;
  using native_renderer_shader::Register;
  constexpr uint32_t FEATURES = 44;
  constexpr uint32_t PROGRAM = FEATURES + 16;
  constexpr uint32_t VALIDATION = PROGRAM + 36 + 1;  // Unaligned part
  constexpr uint32_t RUNTIME_SIZE = 48;
  constexpr uint32_t RESOURCES = VALIDATION + 8 + 4 + RUNTIME_SIZE;
  constexpr uint32_t FIRST = RESOURCES + 8;
  constexpr uint32_t SECOND = FIRST + 24;
  std::array<std::byte, FIRST + 4 * 24> shader{};
  const auto write = [&](size_t offset, uint32_t value) {
    std::memcpy(shader.data() + offset, &value, sizeof(value));
  };
  write(0, 0x43425844);
  write(20, 1);
  write(24, sizeof(shader));
  write(28, 3);
  write(32, FEATURES);
  write(36, PROGRAM);
  write(40, VALIDATION);
  write(FEATURES, 0x30494653);
  write(FEATURES + 4, 8);
  write(PROGRAM, 0x4C495844);
  write(PROGRAM + 4, 28);
  write(PROGRAM + 8, 0x66);
  write(PROGRAM + 12, 7);
  write(PROGRAM + 16, 0x4C495844);
  write(PROGRAM + 20, 0x106);
  write(PROGRAM + 24, 16);
  write(PROGRAM + 28, 4);
  write(PROGRAM + 32, 0xDEC04342);
  write(VALIDATION, 0x30565350);
  write(VALIDATION + 4, sizeof(shader) - VALIDATION - 8);
  write(VALIDATION + 8, RUNTIME_SIZE);
  shader[VALIDATION + 8 + 33] = std::byte{1};
  write(RESOURCES, 4);
  write(RESOURCES + 4, 24);
  const auto bind = [&](size_t offset, uint32_t type, uint32_t kind, uint32_t space, uint32_t reg) {
    write(offset, type);
    write(offset + 4, space);
    write(offset + 8, reg);
    write(offset + 12, reg);
    write(offset + 16, kind);
  };
  bind(FIRST, 3, 2, 4, 27);
  bind(SECOND, 2, 13, 12, 17);
  bind(SECOND + 24, 1, 14, 6, 15);
  bind(SECOND + 48, 2, 13, 7, 10);
  const auto single = Read(shader);
  Check(single.count == 1 && single.textures[0] == Register{.space = 4, .reg = 27}, "one texture with sampler and CBVs");
  bind(SECOND, 3, 2, 9, 27);
  const auto pair = Read(shader);
  Check(pair.count == 2 && pair.textures[0] == Register{.space = 4, .reg = 27}
            && pair.textures[1] == Register{.space = 9, .reg = 27},
        "distinct spaces may use the same texture register");

  const auto reject = [&](size_t offset, uint32_t value, const char* reason) {
    const auto saved = shader;
    write(offset, value);
    Check(Read(shader).count == 0, reason);
    shader = saved;
  };
  reject(28, UINT32_MAX, "invalid part count");
  reject(40, UINT32_MAX, "part outside the buffer");
  reject(PROGRAM + 8, 0x10066, "vertex bytecode");
  reject(PROGRAM + 24, UINT32_MAX, "bitcode outside its program");
  reject(FEATURES + 8, 0x02000000, "direct resource heap indexing");
  reject(FEATURES + 8, 0x04000000, "direct sampler heap indexing");
  reject(VALIDATION + 4, 12, "short runtime header");
  reject(VALIDATION + 8, 64, "unknown runtime header");
  reject(VALIDATION + 12, 1, "depth output");
  reject(RESOURCES, UINT32_MAX, "invalid resource count");
  reject(RESOURCES + 4, 16, "resource kind unavailable");
  reject(SECOND, 6, "UAV");
  reject(SECOND, 123, "unknown resource type");
  reject(SECOND + 4, 4, "duplicate binding");
  reject(SECOND + 12, UINT32_MAX, "unbounded register range");
  reject(SECOND + 16, 4, "array texture");
  reject(SECOND + 20, 1, "unsupported binding flags");
  bind(SECOND + 48, 3, 2, 0, 11);
  Check(Read(shader).count == 0, "third texture");
}
