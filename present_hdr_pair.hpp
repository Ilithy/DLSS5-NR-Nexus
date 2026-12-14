/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace native_hdr_pair {

// Identifiers belong to actual allocations and accepted pipelines, never
// to a reusable descriptor address or to a particular shader binary.
using Image = uint64_t;
struct Display {
  uint64_t pipeline = 0;
  uintptr_t root = 0;
  std::vector<uint64_t> constants;

  bool operator==(const Display&) const = default;
};

struct Sample {
  Image scene = 0;
  Image intermediate = 0;
  uint64_t pipeline = 0;

  void Write(Image image) {
    if (image == scene || image == intermediate) *this = {};
  }
};

struct Frame {
  Image intermediate = 0;
  Image hudless_target = 0;
  Image scene = 0;
  Image ui = 0;
  Image composite = 0;
  Image backbuffer = 0;
  Image hudless_copy = 0;
  Display display;

  bool Begin(Image source, Image target, const Display& transform) {
    if (!source || !target || source == target || !transform.pipeline || !transform.root) return false;
    *this = {.intermediate = source, .hudless_target = target, .display = transform};
    return true;
  }

  bool Composite(Image source, Image layer, Image target, std::span<const Image> writes_since_h) {
    if (!intermediate || scene || !source || !layer || !target || layer == intermediate
        || source == layer || source == target || source == hudless_target
        || layer == target || layer == hudless_target || target == hudless_target
        || target == hudless_copy || source == hudless_copy || layer == hudless_copy
        || std::ranges::find(writes_since_h, source) != writes_since_h.end()) return false;
    scene = source;
    ui = layer;
    composite = target;
    return true;
  }

  bool Output(Image source, Image target, const Display& transform) {
    if (!scene || source != composite || !target || target == hudless_target || target == hudless_copy
        || target == scene || target == ui || target == composite || backbuffer || display != transform) return false;
    backbuffer = target;
    return true;
  }

  bool Copy(Image source, Image target) {
    if (!hudless_target || source != hudless_target || hudless_copy || !target || target == source
        || target == backbuffer || target == scene || target == ui || target == intermediate || target == composite) return false;
    hudless_copy = target;
    return true;
  }

  // Changing a layout to RTV grants access. Only a write overwrites pixels.
  void Write(Image image) {
    if (image && (image == intermediate || image == hudless_target || image == scene || image == ui || image == composite || image == backbuffer || image == hudless_copy)) *this = {};
  }

  [[nodiscard]] bool Matches(const Sample& preceding) const {
    return backbuffer && (scene == intermediate || (scene == preceding.scene && intermediate == preceding.intermediate));
  }
};

}  // namespace native_hdr_pair
