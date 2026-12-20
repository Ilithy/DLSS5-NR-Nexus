/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>
#include <winver.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <span>
#include <string_view>
#include <system_error>

#include <nvsdk_ngx_params.h>

namespace renodx::addons::dlss5::sr {

inline std::filesystem::path PreferredRuntimePath(const std::filesystem::path& addon_directory) {
  return addon_directory / L"NR-Nexus" / L"nvngx_dlss.dll";
}

// Only construct on the SDK startup worker. This is a search preference for
// owned Init, never evidence that NGX selected a particular library.
class RuntimePaths {
 public:
  explicit RuntimePaths(const std::filesystem::path& directory)
      : RuntimePaths(directory, [](const auto& file) {
          std::error_code error;
          return std::filesystem::is_regular_file(file, error);
        }) {}

  template <typename Exists>
  RuntimePaths(const std::filesystem::path& directory, Exists exists) : directory_(directory) {
    if (directory_.empty()) return;
    const auto candidate = PreferredRuntimePath(directory_);
    if (exists(candidate) || exists(candidate.parent_path() / L"nvngx_vsr.dll")) {
      preferred_ = candidate.parent_path();
      paths_[count_++] = preferred_.c_str();
    }
    paths_[count_++] = directory_.c_str();
  }

  RuntimePaths(const RuntimePaths&) = delete;
  RuntimePaths& operator=(const RuntimePaths&) = delete;
  NVSDK_NGX_PathListInfo Info() const & noexcept {
    return {.Path = count_ == 0 ? nullptr : paths_.data(), .Length = count_};
  }
  NVSDK_NGX_PathListInfo Info() const && = delete;

 private:
  std::filesystem::path directory_;
  std::filesystem::path preferred_;
  std::array<const wchar_t*, 2> paths_{};
  unsigned int count_ = 0;
};

enum class RuntimeEvidence : uint8_t { UNKNOWN, NGX_LOG, CALLBACK_IMAGE, FEATURE_IMAGE, AMBIGUOUS };

struct RuntimeIdentity {
  uint16_t major = 0;
  uint16_t minor = 0;
  uint16_t patch = 0;
  uint16_t revision = 0;
  RuntimeEvidence evidence = RuntimeEvidence::UNKNOWN;

  constexpr explicit operator bool() const noexcept {
    return major != 0 && evidence != RuntimeEvidence::UNKNOWN && evidence != RuntimeEvidence::AMBIGUOUS;
  }
  bool operator==(const RuntimeIdentity&) const = default;
};

inline constexpr RuntimeIdentity MergeRuntime(RuntimeIdentity left, RuntimeIdentity right) noexcept {
  using enum RuntimeEvidence;
  if (left.evidence == AMBIGUOUS || right.evidence == AMBIGUOUS) return {.evidence = AMBIGUOUS};
  if (!left) return right;
  if (!right) return left;
  // The Core's secure-load message contains only the first three components.
  if (left.major != right.major || left.minor != right.minor || left.patch != right.patch
      || (left.evidence != NGX_LOG && right.evidence != NGX_LOG && left.revision != right.revision)) {
    return {.evidence = AMBIGUOUS};
  }
  return left.evidence >= right.evidence ? left : right;
}

namespace internal {

using VersionBytes = std::span<const uint8_t>;
inline constexpr std::wstring_view SR_PRODUCT = L"NVIDIA Deep Learning SuperSampling";
inline constexpr std::wstring_view VIDEO_PRODUCT = L"NVIDIA VSR";

// Read the already mapped RT_VERSION tree. VerQueryValue expects a buffer
// prepared by GetFileVersionInfo, which could describe a replacement on disk.
struct VersionBlock {
  VersionBytes key;
  VersionBytes value;
  VersionBytes children;

  static bool Equals(VersionBytes bytes, std::wstring_view text) noexcept {
    return bytes.size() == (text.size() + 1) * sizeof(wchar_t)
        && bytes[bytes.size() - 1] == 0 && bytes[bytes.size() - 2] == 0
        && std::memcmp(bytes.data(), text.data(), text.size() * sizeof(wchar_t)) == 0;
  }

  static bool Take(VersionBytes& bytes, VersionBlock& block) noexcept {
    struct Header {
      uint16_t length, value_length, type;
    } header{};
    if (bytes.size() < sizeof(header)) return false;
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.length > bytes.size() || header.type > 1) return false;
    const auto align = [](size_t size) { return (size + 3) & ~size_t{3}; };
    size_t end = sizeof(header);
    while (end + 2 <= header.length && (bytes[end] != 0 || bytes[end + 1] != 0)) end += 2;
    if (end + 2 > header.length) return false;
    const size_t start = align(end + 2);
    const size_t length = header.value_length * (header.type == 1 ? 2u : 1u);
    if (start + length > header.length) return false;
    block.key = bytes.subspan(sizeof(header), end + 2 - sizeof(header));
    block.value = bytes.subspan(start, length);
    const size_t nested = align(start + length);
    block.children = nested < header.length ? bytes.subspan(nested, header.length - nested) : VersionBytes{};
    bytes = bytes.subspan((std::min)(bytes.size(), align(header.length)));
    return true;
  }
};

inline RuntimeIdentity ReadRuntimeVersion(VersionBytes bytes, RuntimeEvidence evidence,
                                         std::wstring_view product = SR_PRODUCT) noexcept {
  VersionBlock root;
  if (!VersionBlock::Take(bytes, root) || !VersionBlock::Equals(root.key, L"VS_VERSION_INFO")
      || root.value.size() != sizeof(VS_FIXEDFILEINFO)) return {};
  VS_FIXEDFILEINFO fixed{};
  std::memcpy(&fixed, root.value.data(), sizeof(fixed));
  if (fixed.dwSignature != VS_FFI_SIGNATURE || HIWORD(fixed.dwFileVersionMS) == 0) return {};

  // OTA can map SR and RR under identical .bin basenames. Both report
  // InternalName=DLSS and OriginalFilename can be a changelist number.
  bool matched_product = false;
  VersionBlock group, table, entry;
  while (!root.children.empty()) {
    if (!VersionBlock::Take(root.children, group)) return {};
    if (!VersionBlock::Equals(group.key, L"StringFileInfo")) continue;
    while (!group.children.empty()) {
      if (!VersionBlock::Take(group.children, table)) return {};
      while (!table.children.empty()) {
        if (!VersionBlock::Take(table.children, entry)) return {};
        if (!VersionBlock::Equals(entry.key, L"ProductName")) continue;
        if (!VersionBlock::Equals(entry.value, product)) return {};
        matched_product = true;
      }
    }
  }
  if (!matched_product) return {};
  return {HIWORD(fixed.dwFileVersionMS), LOWORD(fixed.dwFileVersionMS),
          HIWORD(fixed.dwFileVersionLS), LOWORD(fixed.dwFileVersionLS), evidence};
}

inline RuntimeIdentity RuntimeFromAddress(const void* address, RuntimeEvidence evidence,
                                         std::wstring_view product = SR_PRODUCT) noexcept {
  if (address == nullptr) return {};
  MEMORY_BASIC_INFORMATION region{};
  if (VirtualQuery(address, &region, sizeof(region)) == 0 || region.Type != MEM_IMAGE || region.State != MEM_COMMIT
      || (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return {};
  if (evidence == RuntimeEvidence::CALLBACK_IMAGE
      && (region.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0) return {};
  if (evidence == RuntimeEvidence::FEATURE_IMAGE && region.AllocationBase != address) return {};
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, static_cast<LPCWSTR>(address), &module)) return {};
  RuntimeIdentity result;
  const auto resource = FindResourceW(module, MAKEINTRESOURCEW(VS_VERSION_INFO), reinterpret_cast<LPCWSTR>(RT_VERSION));
  if (resource != nullptr && module == region.AllocationBase) {
    const DWORD length = SizeofResource(module, resource);
    const auto* data = static_cast<const uint8_t*>(LockResource(LoadResource(module, resource)));
    if (data != nullptr && length != 0) result = ReadRuntimeVersion({data, length}, evidence, product);
  }
  FreeLibrary(module);
  return result;
}

template <typename Resolve>
inline RuntimeIdentity RuntimeFromParameters(const NVSDK_NGX_Parameter* parameters, RuntimeIdentity identity,
                                             Resolve resolve) noexcept {
  if (parameters == nullptr) return identity;
  // Query public SR callback addresses without invoking foreign code pointers.
  for (const auto* key : {NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, NVSDK_NGX_EParameter_DLSSOptimalSettingsCallback,
                          NVSDK_NGX_Parameter_DLSSGetStatsCallback}) {
    void* callback = nullptr;
    if (NVSDK_NGX_SUCCEED(parameters->Get(key, &callback)) && callback != nullptr) {
      identity = MergeRuntime(identity, resolve(callback, RuntimeEvidence::CALLBACK_IMAGE));
    }
  }
  return identity;
}

}  // namespace internal

// 'feature' must be the specific image servicing this Create. Never infer it
// from a list of loaded modules, the application's filename or a package path.
inline RuntimeIdentity ResolveRuntime(const NVSDK_NGX_Parameter* parameters, RuntimeIdentity report = {},
                                      HMODULE feature = nullptr) noexcept {
  const auto image = internal::RuntimeFromAddress(feature, RuntimeEvidence::FEATURE_IMAGE);
  return internal::RuntimeFromParameters(parameters, MergeRuntime(report, image), [](const void* address, RuntimeEvidence source) {
    return internal::RuntimeFromAddress(address, source);
  });
}

// VSR has no public SR callbacks. Only accept its own documented load
// record or the image that serviced this particular video feature.
inline RuntimeIdentity ResolveVideoRuntime(RuntimeIdentity report, HMODULE feature) noexcept {
  if (feature == nullptr) return report;
  return MergeRuntime(report, internal::RuntimeFromAddress(feature, RuntimeEvidence::FEATURE_IMAGE, internal::VIDEO_PRODUCT));
}

// AllocateParameters maps can be empty even after a successful native
// Create. A capability map is owned by its caller and never by the game.
template <typename Get, typename Destroy>
inline RuntimeIdentity ReadSessionRuntime(Get get, Destroy destroy) {
  NVSDK_NGX_Parameter* capabilities = nullptr;
  const auto result = get(&capabilities);
  if (!capabilities) return {};
  int available = 0;
  RuntimeIdentity identity;
  if (NVSDK_NGX_SUCCEED(result)
      && NVSDK_NGX_SUCCEED(capabilities->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available)) && available) {
    identity = ResolveRuntime(capabilities);
  }
  return NVSDK_NGX_SUCCEED(destroy(capabilities)) ? identity : RuntimeIdentity{};
}

}  // namespace renodx::addons::dlss5::sr
