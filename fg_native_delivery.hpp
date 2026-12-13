/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <winver.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>

#include "detour_guard.hpp"

namespace renodx::addons::dlss5::fg::native_options::chi {

using Request = void (*)(void*, uint32_t, uint32_t, uint32_t, const void*);
using Boundary = void (*)(void*, uint32_t, int32_t, bool, uint32_t, uint32_t, const void*);
using Present = int (*)(void*, void*, uint32_t, uint32_t, void*);

struct Entrypoints {
  void* const* table = nullptr;
  Request request = nullptr;
  Boundary boundary = nullptr;
  Present present = nullptr;
};

// Only inspect the loaded Common implementation selected by Streamline.
// Private C++ vtable slots are not an exported ABI: admit the verified
// 2.14.16 layout, not every image with a matching name or RTTI string.
inline Entrypoints ResolveEntryPoints(HMODULE module) noexcept {
  constexpr char CONTEXT_NAME[] = ".?AVCommandListContext@chi@sl@@";
  constexpr char INTERFACE_NAME[] = ".?AUICommandListContext@chi@sl@@";
  constexpr size_t PRESENT_SLOT = 24;
  constexpr size_t REQUEST_SLOT = 30;
  constexpr size_t BOUNDARY_SLOT = 31;
  struct Locator {
    uint32_t signature, base_offset, constructor_offset, type, hierarchy, self;
  };

  if (module == nullptr) return {};
  const HRSRC version_resource = FindResourceW(module, MAKEINTRESOURCEW(VS_VERSION_INFO),
      reinterpret_cast<LPCWSTR>(RT_VERSION));
  if (version_resource == nullptr) return {};
  const DWORD version_bytes = SizeofResource(module, version_resource);
  const auto* version = static_cast<const uint8_t*>(LockResource(LoadResource(module, version_resource)));
  constexpr wchar_t VERSION_KEY[] = L"VS_VERSION_INFO";
  constexpr size_t VERSION_OFFSET = (3 * sizeof(WORD) + sizeof(VERSION_KEY) + 3) & ~size_t{3};
  if (version == nullptr || version_bytes < VERSION_OFFSET + sizeof(VS_FIXEDFILEINFO)
      || std::memcmp(version + 3 * sizeof(WORD), VERSION_KEY, sizeof(VERSION_KEY)) != 0) return {};
  VS_FIXEDFILEINFO fixed{};
  std::memcpy(&fixed, version + VERSION_OFFSET, sizeof(fixed));
  if (fixed.dwSignature != VS_FFI_SIGNATURE || fixed.dwFileVersionMS != MAKELONG(14, 2)
      || HIWORD(fixed.dwFileVersionLS) != 16) return {};

  const auto size = detour_guard::ImageIdentity(module) & 0xFFFFFFFFu;
  const auto* base = reinterpret_cast<const uint8_t*>(module);
  const auto inside = [size](uintptr_t offset, size_t bytes) {
    return offset < size && bytes <= size - offset;
  };
  const auto rva = [base](const void* address) {
    return reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(base);
  };
  if (size < sizeof(IMAGE_DOS_HEADER)) return {};
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (!inside(dos->e_lfanew, sizeof(IMAGE_NT_HEADERS64))) return {};
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return {};
  const auto* sections = IMAGE_FIRST_SECTION(nt);
  const auto count = nt->FileHeader.NumberOfSections;
  if (!inside(rva(sections), static_cast<size_t>(count) * sizeof(*sections))) return {};
  const std::span image_sections(sections, count);
  const auto scan_data = [&](size_t element, size_t alignment, const auto& observe) {
    for (const auto& section : image_sections) {
      constexpr DWORD MASK = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_DISCARDABLE;
      const size_t bytes = section.Misc.VirtualSize;
      const auto offset = section.VirtualAddress;
      if ((section.Characteristics & MASK) != IMAGE_SCN_MEM_READ || bytes < element
          || !inside(offset, bytes)) continue;
      for (size_t position = offset; position <= offset + bytes - element; position += alignment) {
        observe(base + position);
      }
    }
  };
  const auto executable = [&](const void* entry) {
    const auto offset = rva(entry);
    return std::ranges::any_of(image_sections, [offset](const auto& section) {
      return (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0
          && offset >= section.VirtualAddress && offset - section.VirtualAddress < section.Misc.VirtualSize;
    });
  };

  uint32_t context_type = 0, interface_type = 0;
  scan_data((std::max)(sizeof(CONTEXT_NAME), sizeof(INTERFACE_NAME)), 1, [&](const uint8_t* at) {
    if (*at != '.' || rva(at) < 2 * sizeof(void*)) return;
    const auto type = static_cast<uint32_t>(rva(at) - 2 * sizeof(void*));
    if (std::memcmp(at, CONTEXT_NAME, sizeof(CONTEXT_NAME)) == 0) context_type = type;
    if (std::memcmp(at, INTERFACE_NAME, sizeof(INTERFACE_NAME)) == 0) interface_type = type;
  });
  if (context_type == 0 || interface_type == 0) return {};

  const Locator* locator = nullptr;
  size_t matches = 0;
  scan_data(sizeof(Locator), alignof(Locator), [&](const uint8_t* at) {
    const auto* candidate = reinterpret_cast<const Locator*>(at);
    if (candidate->signature != 1 || candidate->base_offset != 0 || candidate->constructor_offset != 0
        || candidate->type != context_type || candidate->self != rva(at)
        || !inside(candidate->hierarchy, 4 * sizeof(uint32_t))) return;
    const auto* hierarchy = reinterpret_cast<const uint32_t*>(base + candidate->hierarchy);
    if (hierarchy[2] < 2 || !inside(hierarchy[3], 2 * sizeof(uint32_t))) return;
    const auto* parents = reinterpret_cast<const uint32_t*>(base + hierarchy[3]);
    if (!inside(parents[0], sizeof(uint32_t)) || !inside(parents[1], sizeof(uint32_t))
        || *reinterpret_cast<const uint32_t*>(base + parents[0]) != context_type
        || *reinterpret_cast<const uint32_t*>(base + parents[1]) != interface_type) return;
    locator = candidate;
    ++matches;
  });
  if (matches != 1) return {};

  Entrypoints result;
  matches = 0;
  scan_data((BOUNDARY_SLOT + 2) * sizeof(void*), alignof(void*), [&](const uint8_t* at) {
    const auto* entries = reinterpret_cast<void* const*>(at);
    if (entries[0] != locator || !std::all_of(entries + 1, entries + BOUNDARY_SLOT + 2, executable)) return;
    const auto* vtable = entries + 1;
    result = {.table = vtable,
        .request = reinterpret_cast<Request>(vtable[REQUEST_SLOT]),
        .boundary = reinterpret_cast<Boundary>(vtable[BOUNDARY_SLOT]),
        .present = reinterpret_cast<Present>(vtable[PRESENT_SLOT])};
    ++matches;
  });
  return matches == 1 ? result : Entrypoints{};
}

}  // namespace renodx::addons::dlss5::fg::native_options::chi
