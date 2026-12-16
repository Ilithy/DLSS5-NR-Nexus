/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>
#include <initializer_list>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs_dlssd.h>

#include "render_size.hpp"

namespace renodx::addons::dlss5::sr::native_resolution {

// The SR and Ray Reconstruction callbacks have the same signature. Do
// not intercept an entry point shared by both on this parameter map.
inline void* Callback(const NVSDK_NGX_Parameter* parameters) {
  if (!parameters) return nullptr;
  void* sr = nullptr;
  for (const char* key : {NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback,
                          NVSDK_NGX_EParameter_DLSSOptimalSettingsCallback}) {
    void* address = nullptr;
    if (NVSDK_NGX_FAILED(parameters->Get(key, &address)) || !address) continue;
    if (sr && sr != address) return nullptr;
    sr = address;
  }
  void* rr = nullptr;
  if (NVSDK_NGX_SUCCEED(parameters->Get(NVSDK_NGX_Parameter_DLSSDOptimalSettingsCallback, &rr)) && sr == rr) {
    return nullptr;
  }
  return sr;
}

// During GetOptimalSettings, Width/Height name the display and OutWidth/
// OutHeight name the recommended input. Their roles reverse at Create.
// Keep the original capability map, including the vendor's dynamic range,
// sharpness and any driver override. The application owns its lifetime.
template <typename Query>
inline NVSDK_NGX_Result GetOptimalSettings(NVSDK_NGX_Parameter* parameters, Query real) {
  if (!parameters || !enabled.load()) return real(parameters);

  RenderExtent output{};
  int mode = -1;
  const bool legacy = NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_Parameter_Width, &output.width));
  const auto* quality = (legacy ? NVSDK_NGX_EParameter_PerfQualityValue : NVSDK_NGX_Parameter_PerfQualityValue);
  if ((legacy && NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_EParameter_Width, &output.width)))
      || NVSDK_NGX_FAILED(parameters->Get(legacy ? NVSDK_NGX_EParameter_Height : NVSDK_NGX_Parameter_Height,
                                         &output.height))
      || !output.width || !output.height || NVSDK_NGX_FAILED(parameters->Get(quality, &mode))
      || mode < 0 || mode > NVSDK_NGX_PerfQuality_Value_DLAA) {
    return real(parameters);
  }
  const auto raw_mode = static_cast<uint32_t>(mode);
  const auto selection = ResolveRatio(Source::NATIVE, raw_mode);
  const auto result = real(parameters);
  if (NVSDK_NGX_FAILED(result)) return result;
  const auto* width = (legacy ? NVSDK_NGX_EParameter_OutWidth : NVSDK_NGX_Parameter_OutWidth);
  const auto* height = (legacy ? NVSDK_NGX_EParameter_OutHeight : NVSDK_NGX_Parameter_OutHeight);
  RenderExtent original{};
  if (NVSDK_NGX_FAILED(parameters->Get(width, &original.width))
      || NVSDK_NGX_FAILED(parameters->Get(height, &original.height))
      || !original.width || !original.height || original.width > output.width || original.height > output.height) {
    return result;
  }

  // NGX_DLSS_GET_OPTIMAL_SETTINGS initializes every missing bound from
  // the recommendation. Changing it would also change the game's DRS range.
  const auto read_axis = [&](const char* key) {
    uint32_t value = 0;
    return NVSDK_NGX_SUCCEED(parameters->Get(key, &value)) ? value : 0u;
  };
  const RenderExtent minimum{read_axis(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Width),
                             read_axis(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Min_Render_Height)};
  const RenderExtent maximum{read_axis(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Width),
                             read_axis(NVSDK_NGX_Parameter_DLSS_Get_Dynamic_Max_Render_Height)};
  const auto within_bounds = [&](RenderExtent size) {
    return size.width >= minimum.width && size.height >= minimum.height
        && size.width <= maximum.width && size.height <= maximum.height;
  };
  auto returned = original;
  const auto target = TargetRenderSize(selection.basis_points, output);
  if (target != original && minimum.width && minimum.height && maximum.width && maximum.height
      && maximum.width <= output.width && maximum.height <= output.height
      && within_bounds(original) && within_bounds(target)) {
    parameters->Set(width, target.width);
    parameters->Set(height, target.height);
    returned = target;
  }
  RecordSizeQuery(Source::NATIVE, raw_mode, selection, output, original, returned, minimum, maximum);
  return result;
}

}  // namespace renodx::addons::dlss5::sr::native_resolution
