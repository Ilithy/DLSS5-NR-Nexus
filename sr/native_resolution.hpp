/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs_dlssd.h>

#include "render_size.hpp"

namespace renodx::addons::dlss5::sr::native_resolution {

// The SR and Ray Reconstruction callbacks have the same signature. Do
// not intercept an entry point shared by both on this parameter map.
inline void* Callback(const NVSDK_NGX_Parameter* parameters) {
  if (!parameters) return nullptr;
  void* sr = nullptr;
  if (NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &sr)) || !sr) {
    if (NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_EParameter_DLSSOptimalSettingsCallback, &sr)) || !sr) {
      return nullptr;
    }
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
  const int requested = RequestedQuality();
  if (!parameters || requested < 0 || requested > NVSDK_NGX_PerfQuality_Value_DLAA) return real(parameters);

  RenderExtent output{};
  int mode = -1;
  const bool legacy = NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_Parameter_Width, &output.width));
  const auto* quality = legacy ? NVSDK_NGX_EParameter_PerfQualityValue : NVSDK_NGX_Parameter_PerfQualityValue;
  if ((legacy && NVSDK_NGX_FAILED(parameters->Get(NVSDK_NGX_EParameter_Width, &output.width)))
      || NVSDK_NGX_FAILED(parameters->Get(legacy ? NVSDK_NGX_EParameter_Height : NVSDK_NGX_Parameter_Height,
                                         &output.height))
      || !output.width || !output.height || NVSDK_NGX_FAILED(parameters->Get(quality, &mode))
      || mode < 0 || mode > NVSDK_NGX_PerfQuality_Value_DLAA) {
    return real(parameters);
  }
  const auto* width = legacy ? NVSDK_NGX_EParameter_OutWidth : NVSDK_NGX_Parameter_OutWidth;
  const auto* height = legacy ? NVSDK_NGX_EParameter_OutHeight : NVSDK_NGX_Parameter_OutHeight;
  const auto read = [&](RenderExtent* size) {
    return NVSDK_NGX_SUCCEED(parameters->Get(width, &size->width))
        && NVSDK_NGX_SUCCEED(parameters->Get(height, &size->height))
        && size->width && size->height && size->width <= output.width && size->height <= output.height;
  };

  const auto original_result = real(parameters);
  RenderExtent original{};
  if (NVSDK_NGX_FAILED(original_result) || !read(&original)) return original_result;
  if (mode == requested) {
    RecordSizeQuery(Source::NATIVE, requested, output, original, original);
    return original_result;
  }

  // A successful callback may omit output fields on unsupported modes.
  // Never let a stale pair from the original query pass validation.
  const auto result = [&] {
    struct Restore {
      NVSDK_NGX_Parameter* parameters;
      const char* key;
      int value;
      ~Restore() { parameters->Set(key, value); }
    } restore{parameters, quality, mode};
    parameters->Set(quality, requested);
    parameters->Set(width, 0u);
    parameters->Set(height, 0u);
    return real(parameters);
  }();
  RenderExtent returned{};
  if (NVSDK_NGX_SUCCEED(result) && read(&returned)) {
    RecordSizeQuery(Source::NATIVE, requested, output, original, returned);
    return result;
  }
  // Re-run the caller's query to restore every SDK-specific output, including
  // optional DRS bounds. A failed second mode can have written a partial map.
  parameters->Set(width, original.width);
  parameters->Set(height, original.height);
  const auto restored = real(parameters);
  if (NVSDK_NGX_SUCCEED(restored) && read(&returned)) {
    RecordSizeQuery(Source::NATIVE, requested, output, original, returned);
  }
  return restored;
}

}  // namespace renodx::addons::dlss5::sr::native_resolution
