/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <detours.h>
#include <nvsdk_ngx.h>

#include <atomic>
#include <bit>
#include <cstdio>
#include <type_traits>

#include "../temporal/xefg_streamline_provider.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

// The isolated Host executable has no add-on loader or production NGX hooks.
// Only wrap the already loaded core in this process. Its real create and
// release still run, with the same provider callbacks used by the add-on.
class ProviderHooks {
 public:
  ProviderHooks() = default;
  ProviderHooks(const ProviderHooks&) = delete;
  ProviderHooks& operator=(const ProviderHooks&) = delete;
  ~ProviderHooks() { Detach(); }

  bool Attach(HMODULE runtime = GetModuleHandleW(L"_nvngx.dll")) {
    if (!runtime || runtime_ != nullptr || create_ != nullptr) return false;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(runtime), &runtime_)) {
      return false;
    }
    create_ = std::bit_cast<decltype(create_)>(GetProcAddress(runtime, "NVSDK_NGX_D3D12_CreateFeature"));
    evaluate_ = std::bit_cast<decltype(evaluate_)>(GetProcAddress(runtime, "NVSDK_NGX_D3D12_EvaluateFeature"));
    evaluate_c_ = std::bit_cast<decltype(evaluate_c_)>(GetProcAddress(runtime, "NVSDK_NGX_D3D12_EvaluateFeature_C"));
    release_ = std::bit_cast<decltype(release_)>(GetProcAddress(runtime, "NVSDK_NGX_D3D12_ReleaseFeature"));
    if (std::bit_cast<decltype(evaluate_)>(evaluate_c_) == evaluate_) {
      evaluate_c_ = nullptr;
    }
    if (create_ && release_ && (evaluate_ || evaluate_c_) && Change(true)) {
      calls_ = 0;
      return true;
    }
    Clear();
    return false;
  }

  bool Detach() {
    if (runtime_ == nullptr) return true;
    if (!Change(false)) return false;
    Clear();
    return true;
  }

 private:
  void Clear() {
    create_ = nullptr;
    evaluate_ = nullptr;
    evaluate_c_ = nullptr;
    release_ = nullptr;
    FreeLibrary(runtime_);
    runtime_ = nullptr;
  }

  static NVSDK_NGX_Result NVSDK_CONV Create(ID3D12GraphicsCommandList* list, NVSDK_NGX_Feature feature,
                                           NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** out) {
    const auto result = create_(list, feature, parameters, out);
    const auto* handle = (NVSDK_NGX_SUCCEED(result) && out ? *out : nullptr);
    const bool bound = Provider::OnCreate(list, feature, result, handle);
    std::fprintf(stderr, "NGX create tid=%lu feature=%u result=%08X bound=%d\n", GetCurrentThreadId(),
                 static_cast<unsigned>(feature), static_cast<unsigned>(result), bound);
    return result;
  }

  template <typename Callback>
  static NVSDK_NGX_Result NVSDK_CONV Evaluate(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
                                            const NVSDK_NGX_Parameter* params, Callback callback) {
    const auto result = Provider::TryEvaluate(list, handle, params, -1, [&] {
      if constexpr (std::is_same_v<Callback, PFN_NVSDK_NGX_ProgressCallback>) {
        return evaluate_(list, handle, params, callback);
      } else {
        return evaluate_c_(list, handle, params, callback);
      }
    });
    const uint32_t call = calls_.fetch_add(1);
    if (params && call < 8) {
      const auto number = [params](const char* key) {
        unsigned value = 0;
        return NVSDK_NGX_SUCCEED(params->Get(key, &value)) ? static_cast<int>(value) : -1;
      };
      unsigned long long id = 0;
      const bool has_id = NVSDK_NGX_SUCCEED(params->Get(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &id));
      std::fprintf(stderr, "NGX eval tid=%lu id=%d/%llu index=%d count=%d enable=%d reset=%d menu=%d "
                           "provided=%d result=%08X\n", GetCurrentThreadId(), has_id, id,
                   number(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex), number(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount),
                   number("DLSSG.EnableInterp"), number(NVSDK_NGX_DLSSG_Parameter_Reset),
                   number(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames),
                   result.has_value(), static_cast<unsigned>(result.value_or(NVSDK_NGX_Result_Fail)));
      if (call == 0 || (result && NVSDK_NGX_FAILED(*result))) {
        for (const auto* key : {NVSDK_NGX_DLSSG_Parameter_Backbuffer, NVSDK_NGX_DLSSG_Parameter_OutputInterpolated,
                                NVSDK_NGX_DLSSG_Parameter_OutputReal, NVSDK_NGX_DLSSG_Parameter_OutputDisableInterpolation}) {
          ID3D12Resource* resource = nullptr;
          if (NVSDK_NGX_FAILED(params->Get(key, &resource)) || !resource) continue;
          const auto desc = resource->GetDesc();
          std::fprintf(stderr, "NGX %s type=%u format=%u size=%llux%u flags=%u\n", key,
                       static_cast<unsigned>(desc.Dimension), static_cast<unsigned>(desc.Format),
                       desc.Width, desc.Height, static_cast<unsigned>(desc.Flags));
        }
        std::fprintf(stderr, "NGX input=%dx%d output=%dx%d real=%dx%d\n",
                     number(NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth),
                     number(NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight),
                     number(NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth),
                     number(NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectHeight),
                     number(NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectWidth),
                     number(NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectHeight));
      }
    }
    if (result) return *result;
    if constexpr (std::is_same_v<Callback, PFN_NVSDK_NGX_ProgressCallback>) {
      return evaluate_(list, handle, params, callback);
    } else {
      return evaluate_c_(list, handle, params, callback);
    }
  }

  static NVSDK_NGX_Result NVSDK_CONV Release(NVSDK_NGX_Handle* handle) {
    const bool owned = Provider::OnRelease(handle);
    const auto result = release_(handle);
    std::fprintf(stderr, "NGX release tid=%lu result=%08X owned=%d\n", GetCurrentThreadId(),
                 static_cast<unsigned>(result), owned);
    return result;
  }

  static bool Change(bool attach) {
    if (DetourTransactionBegin() != NO_ERROR) return false;
    const auto update = [attach](auto* original, auto wrapper) {
      if (*original == nullptr) return true;
      return (attach ? DetourAttach(reinterpret_cast<PVOID*>(original), reinterpret_cast<PVOID>(wrapper))
                     : DetourDetach(reinterpret_cast<PVOID*>(original), reinterpret_cast<PVOID>(wrapper))) == NO_ERROR;
    };
    if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR || !update(&create_, &Create)
        || !update(&evaluate_, &Evaluate<PFN_NVSDK_NGX_ProgressCallback>)
        || !update(&evaluate_c_, &Evaluate<PFN_NVSDK_NGX_ProgressCallback_C>) || !update(&release_, &Release)) {
      DetourTransactionAbort();
      return false;
    }
    return DetourTransactionCommit() == NO_ERROR;
  }

  HMODULE runtime_ = nullptr;
  static inline decltype(&NVSDK_NGX_D3D12_CreateFeature) create_ = nullptr;
  static inline decltype(&NVSDK_NGX_D3D12_EvaluateFeature) evaluate_ = nullptr;
  static inline decltype(&NVSDK_NGX_D3D12_EvaluateFeature_C) evaluate_c_ = nullptr;
  static inline decltype(&NVSDK_NGX_D3D12_ReleaseFeature) release_ = nullptr;
  static inline std::atomic<uint32_t> calls_{0};
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline
