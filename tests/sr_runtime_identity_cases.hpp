/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <thread>
#include <vector>

#include <bridge_params.hpp>
#include <sr/ngx_report.hpp>

namespace sr_runtime_identity_cases {

namespace sr = renodx::addons::dlss5::sr;

// A single-language VS_VERSION_INFO resource with one ProductName string.
inline std::vector<uint8_t> VersionResource(std::wstring_view product, uint16_t patch,
                                           DWORD version_ms = MAKELONG(9, 310), uint16_t revision = 2) {
  std::vector<uint8_t> bytes;
  const auto append = [&](const void* data, size_t length) {
    const auto* first = static_cast<const uint8_t*>(data);
    bytes.insert(bytes.end(), first, first + length);
  };
  const auto text = [&](std::wstring_view value) {
    append(value.data(), value.size() * sizeof(wchar_t));
    bytes.resize(bytes.size() + sizeof(wchar_t));
  };
  const auto begin = [&](std::wstring_view key, uint16_t value_length, uint16_t type) {
    const auto offset = bytes.size();
    const uint16_t header[]{0, value_length, type};
    append(header, sizeof(header));
    text(key);
    bytes.resize((bytes.size() + 3) & ~size_t{3});
    return offset;
  };
  const auto finish = [&](size_t offset) {
    const auto size = static_cast<uint16_t>(bytes.size() - offset);
    std::memcpy(bytes.data() + offset, &size, sizeof(size));
  };
  const auto root = begin(L"VS_VERSION_INFO", sizeof(VS_FIXEDFILEINFO), 0);
  VS_FIXEDFILEINFO info{};
  info.dwSignature = VS_FFI_SIGNATURE;
  info.dwFileVersionMS = version_ms;
  info.dwFileVersionLS = MAKELONG(revision, patch);
  append(&info, sizeof(info));
  const auto strings = begin(L"StringFileInfo", 0, 1);
  const auto language = begin(L"040904b0", 0, 1);
  const auto name = begin(L"ProductName", static_cast<uint16_t>(product.size() + 1), 1);
  text(product);
  for (const auto offset : {name, language, strings, root}) finish(offset);
  return bytes;
}

inline void Run(void (*check)(bool, std::string_view)) {
  using enum sr::RuntimeEvidence;
  const std::filesystem::path root = L"X:\\Game";
  const sr::RuntimePaths paths(root, [&](const auto& candidate) {
    return candidate == root / L"NR-Nexus" / L"nvngx_dlss.dll";
  });
  const auto preferred = paths.Info();
  check(preferred.Length == 2 && preferred.Path[0] == root / L"NR-Nexus" && preferred.Path[1] == root,
        "owned Init prefers the private SR folder and retains the original search path");
  const sr::RuntimePaths video_paths(root, [&](const auto& candidate) {
    return candidate == root / L"NR-Nexus" / L"nvngx_vsr.dll";
  });
  check(video_paths.Info().Length == 2 && video_paths.Info().Path[0] == root / L"NR-Nexus"
            && video_paths.Info().Path[1] == root, "a VSR-only install retains the same NGX search order");
  const sr::RuntimePaths missing(root.wstring(), [](const auto&) { return false; });
  check(missing.Info().Length == 1 && missing.Info().Path[0] == root,
        "missing package leaves the original directory first");
  const sr::RuntimePaths empty(std::filesystem::path{});
  check(empty.Info().Length == 0 && empty.Info().Path == nullptr,
        "missing addon root never adds a relative search path");

  constexpr std::wstring_view SR = L"NVIDIA Deep Learning SuperSampling";
  auto resource = VersionResource(SR, 16);
  const auto image = sr::internal::ReadRuntimeVersion(resource, FEATURE_IMAGE);
  check(image == sr::RuntimeIdentity{310, 9, 16, 2, FEATURE_IMAGE},
        "the mapped SR product and fixed PE version identify the feature even under an OTA alias");
  const auto video_resource = VersionResource(L"NVIDIA VSR", 3, MAKELONG(8, 1), 0);
  const auto video_image = sr::internal::ReadRuntimeVersion(video_resource, FEATURE_IMAGE, sr::internal::VIDEO_PRODUCT);
  check(video_image == sr::RuntimeIdentity{1, 8, 3, 0, FEATURE_IMAGE}
            && !sr::internal::ReadRuntimeVersion(video_resource, FEATURE_IMAGE)
            && !sr::internal::ReadRuntimeVersion(resource, FEATURE_IMAGE, sr::internal::VIDEO_PRODUCT),
        "SR and VSR cannot authenticate one another's mapped image");
  for (const auto* product : {L"NVIDIA DLSS Ray Reconstruction", L"NVIDIA DLSSNR", L"NVIDIA Deep Learning SuperSampling Beta"}) {
    check(!sr::internal::ReadRuntimeVersion(VersionResource(product, 16), FEATURE_IMAGE),
          "RR, NR and partial product-name matches cannot identify an SR image");
  }
  resource.pop_back();
  check(!sr::internal::ReadRuntimeVersion(resource, FEATURE_IMAGE), "truncated image metadata is unavailable");

  constexpr auto CORE = NVSDK_NGX_Feature_Reserved_Core;
  constexpr auto LOG = NVSDK_NGX_LOGGING_LEVEL_ON;
  constexpr auto OTA = "[2026-11-05 23:35:25] [NGXSecureLoadFeature:1621] app 12AB feature dlss snippet: "
                       "cache/dlss/versions/20318480/files/number.bin version: 310.9.16\r\n";
  constexpr auto OTHER = "[NGXSecureLoadFeature:1621] app A feature dlss snippet: nvngx_dlss.dll version: 310.9.1";
  constexpr auto RR = "[NGXSecureLoadFeature:1621] app A feature dlssd snippet: cache/number.bin version: 310.9.16";
  constexpr auto VIDEO = "[NGXSecureLoadFeature:1621] app 876232C feature vsr snippet: libs/nvngx_vsr.dll version: 1.8.3\r\n";
  constexpr sr::RuntimeIdentity VIDEO_VERSION{1, 8, 3, 0, NGX_LOG};
  constexpr sr::RuntimeIdentity LOG_VERSION{310, 9, 16, 0, NGX_LOG};
  sr::NgxLoadReport load;
  sr::ReceiveNgxLog(OTA, LOG, NVSDK_NGX_Feature_SuperSampling);
  sr::ReceiveNgxLog(RR, LOG, CORE);
  sr::ReceiveNgxLog("[NGXSecureLoadFeature:1621] app A feature dlss snippet: cache/a version: 310.9.65536", LOG, CORE);
  sr::ReceiveNgxLog("[NGXSecureLoadFeature:1621] app A feature dlss snippet: cache/a version: 310.9.1x", LOG, CORE);
  sr::ReceiveNgxLog("[NGXSecureLoadFeature:bad] app A feature dlss snippet: a version: 310.9.16", LOG, CORE);
  sr::ReceiveNgxLog("[NGXSecureLoadFeature:1621] app XX feature dlss snippet: a version: 310.9.16", LOG, CORE);
  sr::ReceiveNgxLog("[NGXSecureLoadFeature:1621] app A feature dlss snippet: cache/first.bin\r\n"
                    "[NGXSecureLoadFeature:1621] app A feature dlssd snippet: cache/second.bin version: 310.9.16",
                    LOG, CORE);
  sr::ReceiveNgxLog("[NGXSecureLoadFeature:1621] app A feature dlssd snippet: first.bin "
                    "feature dlss snippet: second.bin version: 310.9.16", LOG, CORE);
  sr::ReceiveNgxLog("[NGXSecureLoadFeature:1621] app A feature dlss snippet: first.bin "
                    "feature dlssd snippet: second.bin version: 310.9.16", LOG, CORE);
  check(!load.runtime, "non-Core, RR and malformed version messages are ignored");
  sr::ReceiveNgxLog(VIDEO, LOG, NVSDK_NGX_Feature_Reserved16);
  sr::ReceiveNgxLog("[NGXSecureLoadFeature:1621] app A feature dlvsr snippet: old.bin version: 1.6.0", LOG, CORE);
  check(!load.video, "a non-Core message and the legacy DLVSR feature do not identify VSR");
  sr::ReceiveNgxLog(VIDEO, LOG, CORE);
  check(!load.runtime && load.video == VIDEO_VERSION && sr::ResolveVideoRuntime(load.video, nullptr) == VIDEO_VERSION,
        "the VSR secure-load line identifies only VSR without an image handle");
  sr::ReceiveNgxLog(OTA, LOG, CORE);
  {
    sr::NgxLoadReport create;
    sr::ReceiveNgxLog(VIDEO, LOG, CORE);
    sr::ReceiveNgxLog("[NGXSecureLoadFeature:1621] app A feature vsr snippet: other.bin version: 1.6.0", LOG, CORE);
    check(create.video.evidence == AMBIGUOUS && !create.runtime,
          "conflicting VSR reports stay local to the feature creation");
  }
  check(load.video == VIDEO_VERSION && load.runtime == LOG_VERSION, "the Core can load both features in one Init");
  {
    sr::internal::NgxCreateReport create(true);
    sr::ReceiveNgxLog(OTA, LOG, CORE);
    std::thread([=] { sr::ReceiveNgxLog(OTHER, LOG, CORE); }).join();
    {
      sr::internal::NgxCreateReport masked(false);
      sr::ReceiveNgxLog(OTHER, LOG, CORE);
    }
    check(create.runtime == LOG_VERSION, "nested non-SR and asynchronous reports remain isolated");
    sr::ReceiveNgxLog("Feature [RayReconstruction] Override Reported: ModelPreset, Value: 12\r\n"
                      "Feature [SuperSampling] Override Reported: ModelPreset, Value: 13, Requested: Yes, Applied: Yes",
                      LOG, CORE);
    check(create.ambiguous && create.preset == -1, "mixed RR and SR reports cannot identify a model");
    sr::ReceiveNgxLog(OTHER, LOG, CORE);
    check(!create.runtime && create.runtime.evidence == AMBIGUOUS, "conflicting secure loads cannot select a version");
  }
  check(load.runtime == LOG_VERSION && sr::MergeRuntime(load.runtime, image) == image,
        "owned Init retains its scoped log and a matching image adds the fourth component");

  renodx::addons::dlss5::bridge::OwnedParameters parameters;
  int first = 0;
  int second = 0;
  parameters.Set(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, static_cast<void*>(&first));
  check(!sr::ResolveRuntime(&parameters), "non-image callback data cannot be used as a runtime address");
  const auto resolve = [&](const void* callback, sr::RuntimeEvidence source) {
    return sr::internal::ReadRuntimeVersion(VersionResource(SR, callback == &first ? 16 : 1), source);
  };
  const auto from_params = [&] { return sr::internal::RuntimeFromParameters(&parameters, load.runtime, resolve); };
  check(from_params() == sr::RuntimeIdentity{310, 9, 16, 2, CALLBACK_IMAGE},
        "capability callback identifies the session's actual SR image without invoking it");
  parameters.Set(NVSDK_NGX_Parameter_DLSSGetStatsCallback, static_cast<void*>(&second));
  check(from_params().evidence == AMBIGUOUS, "conflicting SR callback images suppress the version");
  parameters.Reset();
  parameters.Set(NVSDK_NGX_EParameter_DLSSOptimalSettingsCallback, static_cast<void*>(&first));
  check(from_params() == sr::RuntimeIdentity{310, 9, 16, 2, CALLBACK_IMAGE},
        "a capability map using the legacy optimal settings key identifies the same image");
  unsigned destroyed = 0;
  const auto release = [&](NVSDK_NGX_Parameter* block) {
    check(block == &parameters, "only the capability map from this query may be released");
    ++destroyed;
    return NVSDK_NGX_Result_Success;
  };
  check(!sr::ReadSessionRuntime([](NVSDK_NGX_Parameter**) { return NVSDK_NGX_Result_FAIL_NotInitialized; }, release)
            && destroyed == 0, "a missing capability map leaves the version unknown");
  check(!sr::ReadSessionRuntime([&](NVSDK_NGX_Parameter** out) {
          *out = &parameters;
          return NVSDK_NGX_Result_Success;
        }, release) && destroyed == 1, "an unavailable SR runtime still releases its capability map");
  check(!sr::ReadSessionRuntime([&](NVSDK_NGX_Parameter** out) {
          *out = &parameters;
          return NVSDK_NGX_Result_FAIL_NotInitialized;
        }, release) && destroyed == 2, "a failed query cannot publish a version or retain the allocated map");
  check(!sr::ResolveRuntime(nullptr), "no image or log leaves the runtime unknown regardless of package discovery");
}

}  // namespace sr_runtime_identity_cases
