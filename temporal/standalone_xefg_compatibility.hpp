/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include "../temporal_xefg_pacing_api.hpp"

#pragma comment(lib, "bcrypt.lib")

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::compatibility {

enum class State { STOCK, PRELOADED, IMAGE_MISMATCH, EDIT_REJECTED, ENABLED, UNRESTORED };

inline constexpr std::string_view StateName(State state) noexcept {
  switch (state) {
    case State::STOCK: return "stock";
    case State::PRELOADED: return "stock_preloaded";
    case State::IMAGE_MISMATCH: return "stock_image_mismatch";
    case State::EDIT_REJECTED: return "stock_edit_rejected";
    case State::ENABLED: return "nexus_compatibility";
    case State::UNRESTORED: return "image_unrestored";
  }
  return "unknown";
}

struct ImageIdentity {
  std::string_view sha256;
  uint32_t timestamp;
  size_t mapped_size;
  size_t file_size;
};

// Intel XeFG 1.3.1.78 and XeLL 1.3.2.10, as recorded in the runtime lock.
inline constexpr ImageIdentity XEFG_IMAGE{
    "EC5E0C65E075570C6EDE72618BB666D0BE0C2E10B2EA9762C0FE8CB8E375AB27", 0x69CB0F4D, 0x015ED000, 22957432};
inline constexpr ImageIdentity XELL_IMAGE{
    "D2030DCD694FDA8F2EC7E044B13E6DB8F0B56D4BA9113A5EFAD334E3F3DED8C7", 0x6A561284, 0x0006A000, 415368};
inline constexpr uint32_t MAX_INTERPOLATIONS = MAX_OUTPUT_INTERPOLATIONS;

constexpr uint32_t CapacityFor(uint32_t requested) noexcept {
  // Keep the existing image profile for 3x and 4x. The two higher modes
  // allocate the matching capacity before creating their first context.
  return (requested > 1 && requested <= MAX_INTERPOLATIONS ? std::max(requested, 3u) : 0u);
}

enum class InstructionKind { LONG_CONDITION, MODEL_SELECTION, CAPACITY };

struct Site {
  size_t rva;
  size_t length;
  InstructionKind kind;
  std::string_view original_sha256;
  size_t model_target = 0;
};

// Build-specific locations cross-checked against Magpie 9a76d262, XeSSFGCompatibility.h.
// The two selections enable the model and its per-frame path. All three capacity
// operands must agree so the model allocates every required slot before it runs.
inline constexpr std::array<Site, 5> GENERATION_SITES{{
    {0x20DA4F, 6, InstructionKind::LONG_CONDITION, "3DF4495F080AB580A48921F8B980BF1B3D9A08C81E16CF105DA448F7611B2372"},
    {0x1A5DE4, 2, InstructionKind::MODEL_SELECTION, "E6332F7E34686E19D5AD393559009F37D77126D1221407BFDEE68BEC60234A29", 0x1A5DEC},
    {0x1A517D, 5, InstructionKind::CAPACITY, "F0488A92C0AEF0019CD2119ABD7AF2A767A8F8C515F7153D515E0561BBDAFADB"},
    {0x1A45C2, 10, InstructionKind::CAPACITY, "49DFA22AD4DB68DCBA919ABCA8150E9E7F25E37FBC7F74BD90AF4D95BBBAD4F2"},
    {0x20973B, 5, InstructionKind::CAPACITY, "173C093D57DA014E0A94224D45AFE0C3ACD2D81942E5370FCA1559CBEEECE74C"},
}};

inline bool MatchesHash(std::span<const uint8_t> bytes, std::string_view expected) noexcept {
  constexpr char digits[] = "0123456789ABCDEF";
  std::array<uint8_t, 32> digest{};
  if (expected.size() != 2 * digest.size()
      || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<uint8_t*>(bytes.data()),
                    static_cast<ULONG>(bytes.size()), digest.data(), static_cast<ULONG>(digest.size())) != 0) return false;
  for (size_t index = 0; index < digest.size(); ++index) {
    if (digits[digest[index] >> 4] != expected[2 * index] || digits[digest[index] & 15] != expected[2 * index + 1]) {
      return false;
    }
  }
  return true;
}

inline bool MatchesImage(HMODULE module, const std::filesystem::path& path, const ImageIdentity& identity) {
  std::vector<wchar_t> mapped_path(32768);
  const auto length = GetModuleFileNameW(module, mapped_path.data(), static_cast<DWORD>(mapped_path.size()));
  if (length == 0 || length >= mapped_path.size() || _wcsicmp(mapped_path.data(), path.c_str()) != 0) return false;
  const auto* base = reinterpret_cast<const uint8_t*>(module);
  MEMORY_BASIC_INFORMATION header{};
  if (VirtualQuery(base, &header, sizeof(header)) == 0 || header.AllocationBase != module
      || header.State != MEM_COMMIT || header.Type != MEM_IMAGE || header.RegionSize < sizeof(IMAGE_DOS_HEADER)) return false;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || header.RegionSize < sizeof(IMAGE_NT_HEADERS64)
      || static_cast<size_t>(dos->e_lfanew) > header.RegionSize - sizeof(IMAGE_NT_HEADERS64)) return false;
  const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64
      || pe->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || pe->FileHeader.TimeDateStamp != identity.timestamp
      || pe->OptionalHeader.SizeOfImage != identity.mapped_size) return false;
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file || file.tellg() != static_cast<std::streamoff>(identity.file_size)) return false;
  std::vector<uint8_t> bytes(identity.file_size);
  file.seekg(0);
  return file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) && MatchesHash(bytes, identity.sha256);
}

struct Edit {
  std::span<uint8_t> address;
  std::array<uint8_t, 10> original{};
  std::array<uint8_t, 10> replacement{};
};
using Edits = std::array<Edit, GENERATION_SITES.size()>;

inline std::optional<Edits> PrepareEdits(HMODULE module, uint32_t capacity) noexcept {
  if (capacity < 3 || capacity > MAX_INTERPOLATIONS) return std::nullopt;
  Edits edits{};
  auto* base = reinterpret_cast<uint8_t*>(module);
  for (size_t index = 0; index < edits.size(); ++index) {
    const auto& site = GENERATION_SITES[index];
    auto* address = base + site.rva;
    MEMORY_BASIC_INFORMATION page{};
    if (VirtualQuery(address, &page, sizeof(page)) == 0 || page.AllocationBase != module || page.State != MEM_COMMIT
        || page.Type != MEM_IMAGE || page.Protect != PAGE_EXECUTE_READ) return std::nullopt;
    const auto offset = static_cast<size_t>(address - static_cast<uint8_t*>(page.BaseAddress));
    if (offset >= page.RegionSize || site.length > page.RegionSize - offset) return std::nullopt;
    auto& edit = edits[index];
    edit.address = {address, site.length};
    if (!MatchesHash(edit.address, site.original_sha256)) return std::nullopt;
    std::ranges::copy(edit.address, edit.original.begin());
    edit.replacement = edit.original;
    switch (site.kind) {
      case InstructionKind::LONG_CONDITION: {
        int32_t distance = 0;
        std::memcpy(&distance, address + 2, sizeof(distance));
        // The relative jump starts at the same address and is one byte shorter.
        ++distance;
        edit.replacement[0] = 0xE9;
        std::memcpy(edit.replacement.data() + 1, &distance, sizeof(distance));
        edit.replacement[5] = 0x90;
        break;
      }
      case InstructionKind::MODEL_SELECTION:
        edit.replacement[0] = 0xEB;
        edit.replacement[1] = static_cast<uint8_t>(site.model_target - site.rva - 2);
        break;
      case InstructionKind::CAPACITY:
        std::memcpy(edit.replacement.data() + site.length - sizeof(capacity), &capacity, sizeof(capacity));
        break;
    }
  }
  return edits;
}

enum class WriteResult { COMPLETE, UNCHANGED, UNVERIFIED };

inline WriteResult Write(const Edit& edit, std::span<const uint8_t> value) noexcept {
  auto* address = edit.address.data();
  const auto bytes = value.first(edit.address.size());
  DWORD prior = 0;
  if (!VirtualProtect(address, bytes.size(), PAGE_EXECUTE_READWRITE, &prior)) return WriteResult::UNCHANGED;
  std::ranges::copy(bytes, address);
  const bool published = FlushInstructionCache(GetCurrentProcess(), address, bytes.size()) != FALSE;
  DWORD ignored = 0;
  const bool protected_again = VirtualProtect(address, bytes.size(), prior, &ignored) != FALSE;
  return published && protected_again && prior == PAGE_EXECUTE_READ && std::ranges::equal(edit.address, bytes)
             ? WriteResult::COMPLETE : WriteResult::UNVERIFIED;
}

inline bool Restore(std::span<const Edit> written) noexcept {
  bool restored = true;
  for (const auto& edit : written | std::views::reverse) {
    const auto match = std::ranges::equal(edit.address, std::span(edit.replacement).first(edit.address.size()));
    if (!match || Write(edit, edit.original) != WriteResult::COMPLETE) restored = false;
  }
  return restored;
}

// A failed restore keeps the DLL references and the existing Nexus reservation.
inline std::atomic_bool image_unrestored{false};

inline bool HasUnrestoredImage() noexcept { return image_unrestored.load(std::memory_order_acquire); }

class Activation {
 public:
  State Install(HMODULE fg, HMODULE ll, const std::filesystem::path& fg_path, const std::filesystem::path& ll_path,
                uint32_t capacity) {
    try {
      if (!MatchesImage(fg, fg_path, XEFG_IMAGE) || !MatchesImage(ll, ll_path, XELL_IMAGE)) return State::IMAGE_MISMATCH;
    } catch (...) {
      return State::IMAGE_MISMATCH;
    }
    auto edits = PrepareEdits(fg, capacity);
    if (!edits) return State::IMAGE_MISMATCH;
    for (size_t index = 0; index < edits->size(); ++index) {
      const auto& edit = (*edits)[index];
      const auto result = Write(edit, edit.replacement);
      if (result == WriteResult::COMPLETE) continue;
      const size_t written = index + (result == WriteResult::UNVERIFIED ? 1 : 0);
      if (Restore(std::span(*edits).first(written))) return State::EDIT_REJECTED;
      MarkUnrestored();
      return State::UNRESTORED;
    }
    edits_ = *edits;
    return State::ENABLED;
  }

  void Retire() noexcept {
    if (edits_ && !Restore(*edits_)) MarkUnrestored();
    edits_.reset();
  }

 private:
  static void MarkUnrestored() noexcept {
    image_unrestored.store(true, std::memory_order_release);
    OutputDebugStringW(L"NR Nexus retained Intel XeFG because its image could not be restored.\n");
  }

  std::optional<Edits> edits_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::compatibility
