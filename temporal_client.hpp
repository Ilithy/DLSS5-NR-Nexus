/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <wrl/client.h>
#include <array>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>

#include "../../utils/directx.hpp"

#include "output_framerate.hpp"
#include "temporal/dev_xefg_stage_timing.hpp"
#include "temporal/ffx_pacing_types.hpp"
#include "temporal/standalone_xefg_guides.hpp"
#include "temporal_backend_api.hpp"
#include "temporal_depth_policy.hpp"
#include "temporal_dxgi.hpp"

namespace renodx::addons::dlss5::temporal_backend::client {

inline constexpr DeviceIdentityDx12 NATIVE_DEVICE_IDENTITY = +[](IUnknown* object) noexcept -> const void* {
  return renodx::utils::directx::NativeIdentity(object);
};

// CRT teardown can drop the last reference from a bridge or Present slot.
// During process termination the OS owns the remaining companion resources.
inline constinit std::atomic_bool process_termination_started{false};

inline void BeginProcessTermination() noexcept {
  process_termination_started.store(true, std::memory_order_relaxed);
}

struct Module {
  HMODULE image = nullptr;
  CreateDx12Fn create = nullptr;
  RecordDx12Fn record = nullptr;
  RecordWithMotionSourceDx12Fn record_motion_source = nullptr;
  EnableStandaloneEstimateDx12Fn enable_standalone_estimate = nullptr;
  EnqueueStandaloneEstimateDx12Fn enqueue_standalone_estimate = nullptr;
  StageNvofDx12Fn stage_nvof = nullptr;
  StageNvofTunedDx12Fn stage_nvof_tuned = nullptr;
  StageNvofWithAnalysisDx12Fn stage_nvof_analysis = nullptr;
  StageNvofWithDeviceIdentityDx12Fn stage_nvof_with_identity = nullptr;
  StageNvofWithDeviceIdentityDx12Fn stage_nvof_deferred = nullptr;
  DiscardNvofDx12Fn discard_nvof = nullptr;
  void (*release_completed_nvof_sources)(void*) noexcept = nullptr;
  StageMediaDx12Fn stage_media = nullptr;
  RecordMediaDx12Fn record_media = nullptr;
  RetireMediaDx12Fn retire_media = nullptr;
  RecordAmdFlowDx12Fn record_amd_flow = nullptr;
  RecordAmdFlowWithDepthPrefixDx12Fn record_amd_flow_with_depth_prefix = nullptr;
  RecordSharedGuidesDx12Fn record_shared_guides = nullptr;
  ReadDepthCoverageDx12Fn read_depth_coverage = nullptr;
  ReadAmdFlowStatusDx12Fn read_amd_flow_status = nullptr;
  QueryAmdFlowCompletionDx12Fn query_amd_flow_completion = nullptr;
  QueryAmdFlowLocalCompletionV1Dx12Fn query_amd_flow_local_completion = nullptr;
  CommitDx12Fn commit = nullptr;
  CommitDx12Fn commit_camera = nullptr;
  EnableCameraDx12Fn enable_camera = nullptr;
  EnableCameraWithDeviceIdentityDx12Fn enable_camera_with_device_identity = nullptr;
  EnableCameraWithDepthDomainDx12Fn enable_camera_with_depth_domain = nullptr;
  ReadCameraDx12Fn read_camera = nullptr;
  ReadCameraWithStatusDx12Fn read_camera_with_status = nullptr;
  ReadCameraWithDeviceDepthDx12Fn read_camera_with_device_depth = nullptr;
  ReadCameraSamplesDx12Fn read_camera_samples = nullptr;
  DiscardCameraDx12Fn discard_camera = nullptr;
  DestroyDx12Fn destroy = nullptr;
  CreateDx12Fn create_native_guides = nullptr;
  RecordWithMotionSourceDx12Fn record_native_guides = nullptr;
  temporal_dxgi::WindowFunctions window;
  bool (*accepted_output_dxgi)(IDXGISwapChain4*, HWND, uint64_t, bool, double*) noexcept = nullptr;
  double (*read_displayed_sample_dxgi)(IDXGISwapChain4*, HWND, uint64_t, int64_t*) noexcept = nullptr;
  void (*read_display_intervals_dxgi)(IDXGISwapChain4*, HWND, uint64_t, output_framerate::DisplayIntervals*) noexcept = nullptr;
  ffx_pacing::Result (*apply_ffx_pacing_dxgi)(IDXGISwapChain4*, uint64_t, const ffx_pacing::Settings*, ffx_pacing::Receipt*) noexcept = nullptr;
  ffx_pacing::Result (*apply_ffx_pacing_vk)(void*, uint64_t, const ffx_pacing::Settings*, ffx_pacing::Receipt*) noexcept = nullptr;
  temporal_dxgi::CreateFrontendDx12Fn create_frontend12 = nullptr;
  CreateFrontendDx11Fn create_frontend11 = nullptr;
  CreateConfiguredFrontendDx11Fn create_configured_frontend11 = nullptr;
  CreateConfiguredFrontendWithReceiptDx11Fn create_configured_frontend_with_receipt11 = nullptr;
  CapturePreEffectsFrontendDx11Fn capture_pre_effects11 = nullptr;
  CapturePreEffectsWithReaderDx11Fn capture_pre_effects_with_reader11 = nullptr;
  CaptureHostGuiFrontendDx11Fn capture_host_gui11 = nullptr;
  CaptureHostGuiWithDeviceIdentityFrontendDx11Fn capture_host_gui_with_device_identity11 = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
  void (*mark_host_gui_composite11)(IDXGISwapChain4*, ID3D11DeviceContext*, bool) noexcept = nullptr;
#endif
  ObserveHostGuiFrontendDx11Fn observe_host_gui11 = nullptr;
  temporal_dxgi::ObserveHostGuiDx12Fn observe_host_gui12 = nullptr;
  temporal_dxgi::PublishHostGuiDx12Fn publish_host_gui12 = nullptr;
  using OwnsFrontend = bool (*)(const IDXGISwapChain4*) noexcept;
  OwnsFrontend owns_frontend11 = nullptr;
  OwnsFrontend owns_frontend12 = nullptr;
  using ClearFrontends = void (*)(const void*) noexcept;
  ClearFrontends clear_frontends11 = nullptr;
  ClearFrontends clear_frontends12 = nullptr;
  void (*retain_frontend_module)() noexcept = nullptr;
  std::filesystem::path assets;

  ~Module() {
    if (image != nullptr && !process_termination_started.load(std::memory_order_relaxed)) FreeLibrary(image);
  }
};

enum class CompanionStatus : uint8_t { NOT_CHECKED, MISSING_OR_INCOMPATIBLE, LOAD_FAILED, READY };
struct Modules {
  std::shared_mutex mutex;
  std::shared_ptr<Module> current;
  CompanionStatus status = CompanionStatus::NOT_CHECKED;
};
inline Modules modules;

inline output_framerate::DisplayIntervals ReadDisplayIntervalsDxgi(uintptr_t frontend, HWND window, uint64_t generation) {
  if (frontend == 0 || window == nullptr || generation == 0) return {};
  std::shared_ptr<Module> module;
  {
    std::shared_lock lock(modules.mutex);
    module = modules.current;
  }
  output_framerate::DisplayIntervals intervals{};
  if (module != nullptr && module->read_display_intervals_dxgi != nullptr) {
    module->read_display_intervals_dxgi(reinterpret_cast<IDXGISwapChain4*>(frontend), window, generation, &intervals);
  }
  return intervals;
}

// Called at device creation, outside the frame-recording path. The worker
// loads its model; Record never searches files or starts a download.
inline void Load() {
  std::unique_lock lock(modules.mutex);
  if (modules.current != nullptr) return;
  modules.status = CompanionStatus::LOAD_FAILED;
  auto candidate = std::make_shared<Module>();
  HMODULE self = nullptr;
  std::wstring file(32768, L'\0');
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&modules), &self)) return;
  const auto length = GetModuleFileNameW(self, file.data(), static_cast<DWORD>(file.size()));
  if (length == 0 || length >= file.size()) return;
  file.resize(length);
  const auto directory = std::filesystem::path(file).parent_path();
  candidate->assets = directory / L"NR-Nexus";
  candidate->image = LoadLibraryExW((candidate->assets / L"nexus-temporal.dll").c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (candidate->image == nullptr) {
    const auto error = GetLastError();
    if (error == ERROR_MOD_NOT_FOUND || error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
        || error == ERROR_BAD_EXE_FORMAT || error == ERROR_DLL_NOT_FOUND || error == ERROR_PROC_NOT_FOUND) {
      modules.status = CompanionStatus::MISSING_OR_INCOMPATIBLE;
    }
    return;
  }
  candidate->create = reinterpret_cast<CreateDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalCreateDx12"));
  candidate->record = reinterpret_cast<RecordDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalRecordDx12"));
  candidate->record_motion_source = reinterpret_cast<RecordWithMotionSourceDx12Fn>(
      GetProcAddress(candidate->image, "NexusTemporalRecordWithMotionSourceDx12"));
  candidate->commit = reinterpret_cast<CommitDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalCommitDx12"));
  candidate->enable_camera = reinterpret_cast<EnableCameraDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalEnableCameraDx12"));
  candidate->read_camera = reinterpret_cast<ReadCameraDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalReadCameraDx12"));
  candidate->discard_camera = reinterpret_cast<DiscardCameraDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalDiscardCameraDx12"));
  candidate->destroy = reinterpret_cast<DestroyDx12Fn>(GetProcAddress(candidate->image, "NexusTemporalDestroyDx12"));
  const auto symbol = [&](const char* name) { return GetProcAddress(candidate->image, name); };
  candidate->create_native_guides = reinterpret_cast<CreateDx12Fn>(symbol("NexusTemporalCreateNativeGuidesDx12"));
  candidate->record_native_guides = reinterpret_cast<RecordWithMotionSourceDx12Fn>(symbol("NexusTemporalRecordNativeGuidesDx12"));
  candidate->enable_standalone_estimate = reinterpret_cast<EnableStandaloneEstimateDx12Fn>(
      symbol("NexusTemporalEnableStandaloneEstimateDx12"));
  candidate->enqueue_standalone_estimate = reinterpret_cast<EnqueueStandaloneEstimateDx12Fn>(
      symbol("NexusTemporalEnqueueStandaloneEstimateDx12"));
  candidate->enable_camera_with_device_identity = reinterpret_cast<EnableCameraWithDeviceIdentityDx12Fn>(
      symbol("NexusTemporalEnableCameraWithDeviceIdentityDx12"));
  candidate->enable_camera_with_depth_domain = reinterpret_cast<EnableCameraWithDepthDomainDx12Fn>(
      symbol("NexusTemporalEnableCameraWithDepthDomainDx12"));
  candidate->read_camera_with_status = reinterpret_cast<ReadCameraWithStatusDx12Fn>(symbol("NexusTemporalReadCameraWithStatusDx12"));
  candidate->read_camera_with_device_depth = reinterpret_cast<ReadCameraWithDeviceDepthDx12Fn>(
      symbol("NexusTemporalReadCameraWithDeviceDepthDx12"));
  candidate->read_camera_samples = reinterpret_cast<ReadCameraSamplesDx12Fn>(symbol("NexusTemporalReadCameraSamplesDx12"));
  candidate->commit_camera = reinterpret_cast<CommitDx12Fn>(symbol("NexusTemporalCommitCameraDx12"));
  candidate->stage_nvof = reinterpret_cast<StageNvofDx12Fn>(symbol("NexusTemporalStageNvofDx12"));
  candidate->stage_nvof_tuned = reinterpret_cast<StageNvofTunedDx12Fn>(symbol("NexusTemporalStageNvofTunedDx12"));
  candidate->stage_nvof_analysis = reinterpret_cast<StageNvofWithAnalysisDx12Fn>(symbol("NexusTemporalStageNvofWithAnalysisDx12"));
  candidate->stage_nvof_with_identity = reinterpret_cast<StageNvofWithDeviceIdentityDx12Fn>(
      symbol("NexusTemporalStageNvofWithDeviceIdentityDx12"));
  candidate->stage_nvof_deferred = reinterpret_cast<StageNvofWithDeviceIdentityDx12Fn>(
      symbol("NexusTemporalStageNvofDeferredDx12"));
  candidate->discard_nvof = reinterpret_cast<DiscardNvofDx12Fn>(symbol("NexusTemporalDiscardNvofDx12"));
  candidate->release_completed_nvof_sources = reinterpret_cast<decltype(candidate->release_completed_nvof_sources)>(
      symbol("NexusTemporalReleaseCompletedNvofSourcesDx12"));
  candidate->stage_media = reinterpret_cast<StageMediaDx12Fn>(symbol("NexusTemporalStageMediaDx12"));
  candidate->record_media = reinterpret_cast<RecordMediaDx12Fn>(symbol("NexusTemporalRecordMediaDx12"));
  candidate->retire_media = reinterpret_cast<RetireMediaDx12Fn>(symbol("NexusTemporalRetireMediaDx12"));
  candidate->read_amd_flow_status = reinterpret_cast<ReadAmdFlowStatusDx12Fn>(symbol("NexusTemporalReadAmdFlowStatusDx12"));
  candidate->query_amd_flow_completion = reinterpret_cast<QueryAmdFlowCompletionDx12Fn>(
      symbol("NexusTemporalQueryAmdFlowCompletionDx12"));
  candidate->query_amd_flow_local_completion = reinterpret_cast<QueryAmdFlowLocalCompletionV1Dx12Fn>(
      symbol("NexusTemporalQueryAmdFlowLocalCompletionV1Dx12"));
  if (candidate->query_amd_flow_completion != nullptr) {
    candidate->record_amd_flow = reinterpret_cast<RecordAmdFlowDx12Fn>(symbol("NexusTemporalRecordAmdFlowV2Dx12"));
    candidate->record_amd_flow_with_depth_prefix = reinterpret_cast<RecordAmdFlowWithDepthPrefixDx12Fn>(
        symbol("NexusTemporalRecordAmdFlowWithDepthPrefixDx12"));
    candidate->record_shared_guides = reinterpret_cast<RecordSharedGuidesDx12Fn>(
        symbol("NexusTemporalRecordResolvedGuidesDx12"));
    candidate->read_depth_coverage = reinterpret_cast<ReadDepthCoverageDx12Fn>(symbol("NexusTemporalReadDepthCoverageDx12"));
  }
  candidate->window = {
      .create = reinterpret_cast<CreateWindowDx12Fn>(symbol("NexusTemporalCreateWindowDx12")),
      .prepare = reinterpret_cast<PrepareWindowDx12Fn>(symbol("NexusTemporalPrepareWindowDx12")),
      .disable = reinterpret_cast<DisableWindowDx12Fn>(symbol("NexusTemporalDisableWindowDx12")),
      .observe_present = reinterpret_cast<ObserveWindowPresentDx12Fn>(symbol("NexusTemporalObserveWindowPresentDx12")),
      .begin_resize = reinterpret_cast<BeginWindowResizeDx12Fn>(symbol("NexusTemporalBeginWindowResizeDx12")),
      .end_resize = reinterpret_cast<EndWindowResizeDx12Fn>(symbol("NexusTemporalEndWindowResizeDx12")),
      .query = reinterpret_cast<QueryWindowDx12Fn>(symbol("NexusTemporalQueryWindowDx12")),
      .destroy = reinterpret_cast<DestroyWindowDx12Fn>(symbol("NexusTemporalDestroyWindowDx12")),
      .present = reinterpret_cast<PresentWindowDx12Fn>(symbol("NexusTemporalPresentWindowDx12"))};
  candidate->accepted_output_dxgi = reinterpret_cast<decltype(Module::accepted_output_dxgi)>(symbol("NexusTemporalAcceptedOutputDxgi"));
  candidate->read_displayed_sample_dxgi = reinterpret_cast<decltype(Module::read_displayed_sample_dxgi)>(
      symbol("NexusTemporalReadDisplayedSampleDxgi"));
  candidate->read_display_intervals_dxgi = reinterpret_cast<decltype(Module::read_display_intervals_dxgi)>(
      symbol("NexusTemporalReadDisplayIntervalsDxgi"));
  candidate->apply_ffx_pacing_dxgi = reinterpret_cast<decltype(Module::apply_ffx_pacing_dxgi)>(symbol("NexusTemporalApplyFfxPacingDxgi"));
  candidate->apply_ffx_pacing_vk = reinterpret_cast<decltype(Module::apply_ffx_pacing_vk)>(symbol("NexusTemporalApplyFfxPacingVulkan"));
  candidate->create_frontend11 = reinterpret_cast<CreateFrontendDx11Fn>(symbol("NexusTemporalCreateFrontendDx11"));
  candidate->create_configured_frontend11 = reinterpret_cast<CreateConfiguredFrontendDx11Fn>(symbol("NexusTemporalCreateConfiguredFrontendDx11"));
  candidate->create_configured_frontend_with_receipt11 = reinterpret_cast<CreateConfiguredFrontendWithReceiptDx11Fn>(
      symbol("NexusTemporalCreateConfiguredFrontendWithReceiptDx11"));
  candidate->capture_pre_effects11 = reinterpret_cast<CapturePreEffectsFrontendDx11Fn>(
      symbol("NexusTemporalCapturePreEffectsFrontendDx11"));
  candidate->capture_pre_effects_with_reader11 = reinterpret_cast<CapturePreEffectsWithReaderDx11Fn>(
      symbol("NexusTemporalCapturePreEffectsWithReaderDx11"));
  candidate->capture_host_gui11 = reinterpret_cast<CaptureHostGuiFrontendDx11Fn>(
      symbol("NexusTemporalCaptureHostGuiFrontendDx11"));
  candidate->capture_host_gui_with_device_identity11 = reinterpret_cast<CaptureHostGuiWithDeviceIdentityFrontendDx11Fn>(
      symbol("NexusTemporalCaptureHostGuiWithDeviceIdentityFrontendDx11"));
#if defined(NR_NEXUS_DEV_CONTROL)
  candidate->mark_host_gui_composite11 = reinterpret_cast<decltype(Module::mark_host_gui_composite11)>(
      symbol("NexusTemporalMarkDx11GuiComposite"));
#endif
  candidate->observe_host_gui11 = reinterpret_cast<ObserveHostGuiFrontendDx11Fn>(
      symbol("NexusTemporalObserveHostGuiFrontendDx11"));
  candidate->observe_host_gui12 = reinterpret_cast<temporal_dxgi::ObserveHostGuiDx12Fn>(
      symbol("NexusTemporalObserveHostGuiFrontendDx12"));
  candidate->publish_host_gui12 = reinterpret_cast<temporal_dxgi::PublishHostGuiDx12Fn>(
      symbol("NexusTemporalPublishHostGuiFrontendDx12"));
  candidate->create_frontend12 = reinterpret_cast<temporal_dxgi::CreateFrontendDx12Fn>(symbol("NexusTemporalCreateFrontendDx12"));
  candidate->owns_frontend11 = reinterpret_cast<Module::OwnsFrontend>(symbol("NexusTemporalOwnsFrontendDx11"));
  candidate->owns_frontend12 = reinterpret_cast<Module::OwnsFrontend>(symbol("NexusTemporalOwnsFrontendDx12"));
  candidate->clear_frontends11 = reinterpret_cast<Module::ClearFrontends>(symbol("NexusTemporalClearAllFrontendsDx11"));
  candidate->clear_frontends12 = reinterpret_cast<Module::ClearFrontends>(symbol("NexusTemporalClearAllFrontendsDx12"));
  candidate->retain_frontend_module = reinterpret_cast<decltype(Module::retain_frontend_module)>(
      symbol("NexusTemporalRetainFrontendModule"));
  if (candidate->create && candidate->record && candidate->commit && candidate->destroy) {
    modules.current = std::move(candidate);
    modules.status = CompanionStatus::READY;
  } else {
    modules.status = CompanionStatus::MISSING_OR_INCOMPATIBLE;
  }
}

enum class AmdFlowLocalObservation { NOT_APPLICABLE, PENDING, CONFIRMED, UNCONFIRMED, DOWNLEVEL };

inline AmdFlowLocalObservation RefreshAmdFlowReceipt(
    AmdFlowReceiptDx12* receipt, AmdFlowLocalWorkDx12* work = nullptr) noexcept {
  if (work != nullptr) {
    *work = {};
  }
  const bool observe_local = work != nullptr && receipt->requested == AmdFlowRefinement::HIGH;
  const bool pending = receipt->actual == AmdFlowRefinement::PENDING;
  if (receipt->product_id == 0) {
    ApplyAmdFlowObservation(receipt, AmdFlowCompletionState::UNAVAILABLE, {});
    return (observe_local && pending ? AmdFlowLocalObservation::UNCONFIRMED : AmdFlowLocalObservation::NOT_APPLICABLE);
  }
  const bool refresh_completion = pending || receipt->write_status == AmdFlowWriteStatus::UNKNOWN;
  if (!observe_local && !refresh_completion) return AmdFlowLocalObservation::NOT_APPLICABLE;
  std::shared_ptr<Module> module;
  {
    const std::shared_lock lock(modules.mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
      return (observe_local ? AmdFlowLocalObservation::PENDING : AmdFlowLocalObservation::NOT_APPLICABLE);
    }
    module = modules.current;
  }
  if (observe_local && module != nullptr && module->query_amd_flow_local_completion != nullptr) {
    AmdFlowLocalCompletionV1Dx12 local;
    const auto state = module->query_amd_flow_local_completion(receipt->product_id, &local);
    ApplyAmdFlowObservation(receipt, state, local.completion);
    switch (state) {
      case AmdFlowCompletionState::PENDING: return AmdFlowLocalObservation::PENDING;
      case AmdFlowCompletionState::UNAVAILABLE: return AmdFlowLocalObservation::UNCONFIRMED;
      case AmdFlowCompletionState::COMPLETE:
        *work = local.work;
        return (work->available ? AmdFlowLocalObservation::CONFIRMED : AmdFlowLocalObservation::NOT_APPLICABLE);
    }
  }
  if (module != nullptr && module->query_amd_flow_completion != nullptr) {
    if (refresh_completion) {
      AmdFlowCompletionDx12 completion;
      const auto state = module->query_amd_flow_completion(receipt->product_id, &completion);
      ApplyAmdFlowObservation(receipt, state, completion);
    }
    return (observe_local ? AmdFlowLocalObservation::DOWNLEVEL : AmdFlowLocalObservation::NOT_APPLICABLE);
  } else if (pending) {
    ApplyAmdFlowObservation(receipt, AmdFlowCompletionState::UNAVAILABLE, {});
  } else if (refresh_completion && module != nullptr && module->read_amd_flow_status != nullptr) {
    receipt->write_status = module->read_amd_flow_status(receipt->product_id);
  }
  return (observe_local ? AmdFlowLocalObservation::UNCONFIRMED : AmdFlowLocalObservation::NOT_APPLICABLE);
}

struct Dx12Context {
  std::shared_ptr<Module> module;
  void* native = nullptr;
  ID3D12Device* device = nullptr;
  uint32_t width = 0, height = 0, depth_width = 0, depth_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool estimates_depth = true;
  bool normalizes_depth = false;
  bool splits_current_depth = false;
  bool native_only = false;
  AnalysisExtent analysis, requested_analysis;

  Dx12Context(ID3D12Device* face, uint32_t source_width, uint32_t source_height, DXGI_FORMAT source_format, Shader shader, uint32_t guide_width = 0, uint32_t guide_height = 0,
              bool can_estimate_depth = true, bool exports_native_depth = false, bool body_only = false,
              AmdAnalysisSettings settings = {}, AnalysisExtent active = {}, bool only_native = false)
      : device(face), width(source_width), height(source_height), depth_width(guide_width != 0 ? guide_width : source_width), depth_height(guide_height != 0 ? guide_height : source_height), format(source_format), estimates_depth(can_estimate_depth && !only_native), normalizes_depth(exports_native_depth), native_only(only_native), analysis(AmdAnalysisExtent(width, height, settings, active)), requested_analysis(analysis) {
    {
      std::shared_lock lock(modules.mutex);
      module = modules.current;
    }
    if (module == nullptr) return;
    // Analysis has the same aspect ratio. The full source grid is preserved
    // independently for guides and for the player's untouched HDR color.
    CreateDx12 info{.device = face, .width = width, .height = height,
        .analysis_width = analysis.width, .analysis_height = analysis.height, .format = format, .depth_width = depth_width, .depth_height = depth_height, .guides_shader = shader, .asset_directory = module->assets.c_str(), .estimate_depth = estimates_depth, .normalize_native_depth = normalizes_depth, .body_only = body_only};
    if (native_only) {
      // The older general entry can silently run optical flow on invalid
      // motion. An older companion must leave this source on its base frame.
      if (module->create_native_guides != nullptr && module->record_native_guides != nullptr) {
        module->create_native_guides(&info, &native);
      }
    } else if (module->create(&info, &native) != Result::READY) {
      const auto standard = AmdAnalysisExtent(width, height);
      if (analysis != standard) {
        analysis = standard;
        info.analysis_width = standard.width;
        info.analysis_height = standard.height;
        module->create(&info, &native);
      }
    }
  }

  NvofOutcomeDx12 StageNvof(const FrameDx12& frame, ID3D12CommandQueue* queue,
                            const NvofOptionDx12& option, ID3D12Fence* available = nullptr, uint64_t value = 0,
                            NvofSettingsReceiptDx12* settings = nullptr) {
    NvofOutcomeDx12 outcome;
    if (!option) return outcome;
    if (native == nullptr || module->discard_nvof == nullptr
        || (module->stage_nvof == nullptr && module->stage_nvof_tuned == nullptr)) {
      return {.result = Result::UNSUPPORTED, .reason = "nvof_companion_unavailable"};
    }
    const StageNvofDx12 stage{.source = &frame, .queue = queue, .source_fence = available, .source_value = value,
                            .shader = option.shader, .quality = option.quality};
    return DispatchNvofStage(native, module->stage_nvof, module->stage_nvof_tuned, module->stage_nvof_analysis,
        stage, option, {.width = width, .height = height}, settings,
        module->stage_nvof_with_identity, NATIVE_DEVICE_IDENTITY);
  }

  void DiscardNvof(const FrameDx12& frame) {
    if (native != nullptr && module->discard_nvof != nullptr) {
      module->discard_nvof(native, &frame);
    }
  }

  void EnableCamera(const Shader& tracking, const Shader* depth_domain = nullptr) const {
    if (native == nullptr) return;
    if (depth_domain != nullptr && module->enable_camera_with_depth_domain != nullptr) {
      module->enable_camera_with_depth_domain(native, &tracking, depth_domain, NATIVE_DEVICE_IDENTITY);
    } else if (module->enable_camera_with_device_identity != nullptr) {
      module->enable_camera_with_device_identity(native, &tracking, NATIVE_DEVICE_IDENTITY);
    } else if (module->enable_camera != nullptr) {
      module->enable_camera(native, &tracking);
    }
  }

  Result Record(FrameDx12 frame, OutputDx12* output, const MediaTicketDx12* media = nullptr,
                MotionSourceDx12* motion_source = nullptr, AmdFlowRefinement refinement = AmdFlowRefinement::STANDARD,
                AmdFlowReceiptDx12* receipt = nullptr, StandaloneDepthPrefixDx12* depth_prefix = nullptr,
                std::optional<DepthPolicy> depth_policy = std::nullopt) {
    if (motion_source != nullptr) {
      *motion_source = MotionSourceDx12::UNAVAILABLE;
    }
    if (receipt != nullptr) {
      *receipt = {};
    }
    if (native == nullptr) return Result::UNSUPPORTED;
    if (native_only) {
      MotionSourceDx12 local_source;
      return module->record_native_guides(native, &frame, output,
          motion_source != nullptr ? motion_source : &local_source);
    }
    const bool body_only = frame.media_body.sample != 0;
    const auto* ticket = (media != nullptr && media->sample != 0 ? media : nullptr);
    if (depth_policy && *depth_policy != DepthPolicy::INTERMITTENT && module->record_shared_guides == nullptr) {
      frame.want_estimated_depth = false;
    }
    const bool shared_guides = depth_policy.has_value() && module->record_shared_guides != nullptr && ticket == nullptr;
    if (!body_only && (shared_guides || module->record_amd_flow != nullptr)) {
      MotionSourceDx12 local_source;
      AmdFlowReceiptDx12 local_receipt;
      auto* recorded_source = (motion_source != nullptr ? motion_source : &local_source);
      auto* recorded_receipt = (receipt != nullptr ? receipt : &local_receipt);
      Result result;
      if (shared_guides) {
        result = module->record_shared_guides(native, &frame, refinement, output,
                                               recorded_source, recorded_receipt, depth_prefix, *depth_policy);
      } else if (depth_prefix != nullptr && ticket == nullptr && module->record_amd_flow_with_depth_prefix != nullptr) {
        result = module->record_amd_flow_with_depth_prefix(native, &frame, refinement, output,
                                                          recorded_source, recorded_receipt, depth_prefix);
      } else {
        result = module->record_amd_flow(native, &frame, ticket, refinement, output, recorded_source, recorded_receipt);
      }
      if (analysis != requested_analysis && *recorded_source == MotionSourceDx12::AMD_ESTIMATED
          && recorded_receipt->fallback == AmdFlowFallback::NONE) {
        recorded_receipt->fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
      }
      return result;
    }
    if (ticket != nullptr && module->record_media != nullptr) {
      return module->record_media(native, &frame, ticket, output);
    }
    if (motion_source != nullptr && module->record_motion_source != nullptr) {
      const auto result = module->record_motion_source(native, &frame, output, motion_source);
      if (!body_only && receipt != nullptr && *motion_source == MotionSourceDx12::AMD_ESTIMATED) {
        auto fallback = (refinement == AmdFlowRefinement::HIGH ? AmdFlowFallback::COMPANION_UNAVAILABLE : AmdFlowFallback::NONE);
        if (analysis != requested_analysis) {
          fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
        }
        *receipt = {.requested = refinement, .fallback = fallback,
                    .source_generation = output->source_generation, .source_sequence = output->source_sequence,
                    .grid = analysis};
      }
      return result;
    }
    return module->record(native, &frame, output);
  }

  ~Dx12Context() {
    if (native != nullptr && !process_termination_started.load(std::memory_order_relaxed)) module->destroy(native);
  }
};

// The producer's guide delivery is not an observation that a later stage
// took its vectors. Keep this separately on the consumer's output owner.
struct MotionUseReceipt {
  std::optional<MotionSourceDx12> source;
  int64_t observed_ns = 0;
  uint64_t configuration = 0;
  AmdAnalysisUse amd_analysis;

  std::optional<MotionSourceDx12> Read(int64_t now, uint64_t current_configuration) const {
    if (configuration != current_configuration || observed_ns <= 0 || now < observed_ns
        || now - observed_ns > 750'000'000) return std::nullopt;
    return source;
  }
};

enum class DepthBindingDx12 : uint8_t {
  UNAVAILABLE,
  NATIVE,
  FIXED_PLANE,
  FALLBACK_PLANE,
  // The scheduled surface is safe by its first GPU read. Raw coverage
  // identifies the selected branch after the writer retires.
  CURRENT_OR_PLANE,
  REPROJECTED_OR_PLANE,
};

struct Delivery {
  std::shared_ptr<Dx12Context> context;
  OutputDx12 guides;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;
  // True after actual NR color was submitted, including a partial group.
  bool edited = false;
  uint64_t nr_workload = 0;
  bool nr_used_estimated_guides = false;
  bool native_depth = false;
  bool native_depth_inverted = true;
  bool native_depth_convention_known = false;
  uint64_t native_pair_capture = 0;
  std::array<float, 2> native_jitter_pixels{};
  uintptr_t native_motion_source = 0;
  uintptr_t native_depth_source = 0;
  bool reset = false;
  NvofOutcomeDx12 nvof;
  NvofSettingsReceiptDx12 nvof_settings;
  MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
  bool standalone_estimate_requested = false;
  StandaloneEstimatedGuidesDx12 standalone_estimate;
  Microsoft::WRL::ComPtr<ID3D12Fence> standalone_depth_fence;
  uint64_t standalone_depth_value = 0;
  std::optional<DepthPolicy> depth_policy;
  DepthBindingDx12 depth_binding = DepthBindingDx12::UNAVAILABLE;
  AmdAnalysisUse amd_analysis;
  AmdAnalysisUse scene_edit_amd_analysis;
  std::shared_ptr<const standalone_xefg::EarlyGuides> xefg_snapshot;

  bool HasGuides(uint64_t generation, uint64_t sequence) const {
    return fence != nullptr && value != 0 && guides.source_generation == generation
           && guides.source_sequence == sequence;
  }

  bool HasNativePair(uint64_t generation, uint64_t sequence) const {
    return native_pair_capture != 0 && native_motion_source != 0 && native_depth_source != 0
        && native_depth && native_depth_convention_known && motion_source == MotionSourceDx12::NATIVE
        && guides.motion_ready && guides.depth_ready && guides.motion != nullptr && guides.depth != nullptr
        && HasGuides(generation, sequence);
  }

  bool StampNativePair(uint64_t capture, uintptr_t motion, uintptr_t depth, uint64_t generation,
                       uint64_t sequence, std::array<float, 2> jitter_pixels) {
    if (capture == 0 || motion == 0 || depth == 0 || !HasGuides(generation, sequence)
        || (native_motion_source != 0 && native_motion_source != motion)
        || motion_source != MotionSourceDx12::NATIVE || !native_depth || !native_depth_convention_known
        || native_depth_source != depth || !guides.motion_ready || !guides.depth_ready
        || guides.motion == nullptr || guides.depth == nullptr
        || std::ranges::any_of(jitter_pixels, [](float value) { return !std::isfinite(value) || std::abs(value) > .5f; })) return false;
    native_pair_capture = capture;
    native_jitter_pixels = jitter_pixels;
    native_motion_source = motion;
    return true;
  }

  DepthCoverage ReadDepthCoverage() const {
    if (!guides.depth_ready) return DepthCoverage::UNAVAILABLE;
    if (native_depth || depth_policy == DepthPolicy::FIXED_PLANE || !depth_policy.has_value()) return DepthCoverage::FULL;
    if (context == nullptr || context->native == nullptr || context->module->read_depth_coverage == nullptr) {
      return DepthCoverage::UNAVAILABLE;
    }
    return context->module->read_depth_coverage(context->native, &guides,
        standalone_depth_fence != nullptr ? standalone_depth_fence.Get() : fence.Get(),
        standalone_depth_fence != nullptr ? standalone_depth_value : value);
  }
};

// An optional consumer on the producer's DIRECT queue. The output is
// published only after the queue has signaled past the actual edit.
struct SceneEditDx12 {
  void* context = nullptr;
  // An SDK initialized through a proxy needs a matching private list for
  // its own heaps. Guide production and actual submission stay native.
  ID3D12Device* recording_device = nullptr;
  bool (*record)(void*, ID3D12CommandQueue*, const FrameDx12&,
                 const OutputDx12&, MotionSourceDx12, DepthBindingDx12) noexcept = nullptr;
  void (*settle)(void*, bool submitted, ID3D12Fence*, uint64_t) noexcept = nullptr;
};

// The same DIRECT queue orders setup, color editing and its fence. Only
// unwrap after closing the list so a proxy SDK can bind its own heaps.
inline void ExecuteSceneEditDx12(ID3D12CommandQueue* queue, ID3D12GraphicsCommandList* commands) {
  renodx::utils::directx::NativeFromReShadeProxy(&commands);
  renodx::utils::directx::NativeFromReShadeProxy(&queue);
  ID3D12CommandList* lists[]{commands};
  queue->ExecuteCommandLists(1, lists);
}

struct GuideSubmission {
  struct NativeStates {
    D3D12_RESOURCE_STATES motion = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES depth = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  };

  struct ReadPoint {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;

    explicit operator bool() const { return fence != nullptr && value != 0; }
  };

  // A second list can sample this slot after the guide producer has
  // finished. Its consumer may still be recording when the producer retires.
  struct Reader {
    ReadPoint completion;
    std::atomic_bool recording{false};

    bool Retired() const noexcept {
      if (recording.load(std::memory_order_acquire)) return false;
      return completion.value == 0 || (completion.fence && completion.fence->GetCompletedValue() >= completion.value);
    }

    void Submitted(ID3D12Fence* fence, uint64_t value) noexcept {
      completion = {.fence = fence, .value = value};
      recording.store(false, std::memory_order_release);
    }
  };

  struct SourceVersion {
    uint64_t generation = 0, sequence = 0;
    uintptr_t color = 0, writer = 0;
    uint64_t write_value = 0;
    DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_CUSTOM;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    bool operator==(const SourceVersion&) const = default;
  };

  SourceVersion claimed_source;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> depth_queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> packed_depth_fence;
  Microsoft::WRL::ComPtr<ID3D12Fence> camera_fence;
  bool tried_depth_queue = false;
  struct Slot {
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    std::shared_ptr<Dx12Context> source;
    std::shared_ptr<Reader> reader;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> inputs;
    Microsoft::WRL::ComPtr<ID3D12Fence> input_fence;
    Microsoft::WRL::ComPtr<ID3D12Fence> submitted_camera_fence;
    SubmittedDx12 pending_commit;
    uint64_t fence_value = 0, guide_value = 0, edit_value = 0;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> edit_allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> edit_commands;
    ID3D12Device* edit_device = nullptr;  // Compared only, retained by edit_commands.
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> xefg_snapshot_commands;
    std::shared_ptr<standalone_xefg::EarlyGuides> xefg_snapshot;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> scene_motion_commands;
    std::shared_ptr<Dx12Context> scene_motion_source;
    OutputDx12 scene_motion;
    MotionSourceDx12 scene_motion_provenance = MotionSourceDx12::UNAVAILABLE;
    AmdAnalysisUse scene_motion_amd_analysis;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> pack_allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> pack_commands;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> in_flight_depth_queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> depth_input_fence;
    ReadPoint depth_done;
    bool depth_unfenced = false;
    Microsoft::WRL::ComPtr<ID3D12Device> retirement_device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> retirement_queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> retirement_fence;
    bool retirement_needs_signal = false;
    std::unique_ptr<Slot> next_retired;

    void ReleaseEdit() noexcept {
      edit_commands.Reset();
      edit_allocator.Reset();
      edit_device = nullptr;
    }

    bool SignalTail(ID3D12CommandQueue* queue, ID3D12Fence* fence) noexcept {
      if (FAILED(queue->Signal(fence, fence_value))) return false;
      if (pending_commit.value != 0) {
        source->module->commit(source->native, &pending_commit);
        if (scene_motion_source != nullptr) {
          scene_motion_source->module->commit(scene_motion_source->native, &pending_commit);
        }
        pending_commit = {};
      }
      return true;
    }

    bool SealDepth() noexcept {
      if (!depth_unfenced) return true;
      if (FAILED(in_flight_depth_queue->Signal(depth_done.fence.Get(), depth_done.value))) return false;
      depth_unfenced = false;
      return true;
    }

    bool DepthRetired() const noexcept {
      return !depth_done || (!depth_unfenced && depth_done.fence->GetCompletedValue() >= depth_done.value);
    }

    bool ReaderRetired() const noexcept { return !reader || reader->Retired(); }

    void ClearDepth() noexcept {
      depth_done.value = 0;
      depth_unfenced = false;
      depth_input_fence.Reset();
      in_flight_depth_queue.Reset();
    }
  };
  std::array<std::unique_ptr<Slot>, RING_SIZE> slots;
  std::shared_ptr<Dx12Context> scene_motion_context;
  uint32_t next_guide_slot = 0, tail_slot = 0;
  uint64_t submitted = 0, signaled = 0;

 private:
  struct StagedNvof {
    std::shared_ptr<Dx12Context> context;
    Microsoft::WRL::ComPtr<ID3D12Resource> color;
    Microsoft::WRL::ComPtr<ID3D12Fence> input_fence;
    uint64_t input_value = 0;
    FrameDx12 frame;
    Shader shader;
    NvofOptionDx12 nvof;
    AmdAnalysisSettings amd;
    std::optional<DepthPolicy> depth;
    NvofOutcomeDx12 outcome;
    NvofSettingsReceiptDx12 settings;
  } staged_;
  // The first guide tail after the snapshot covers its source read, even
  // if a skipped Present cancelled the consumer before it could submit.
  uint64_t video_source_tail_ = 0;

 public:
  bool Staged(ID3D12CommandQueue* owner, const IUnknown* color, uint64_t generation, uint64_t sequence,
              const ID3D12Fence* input_fence = nullptr, uint64_t input_value = 0) const noexcept {
    using renodx::utils::directx::SameNativeObject;
    return staged_.context && staged_.frame.source_generation == generation && staged_.frame.source_sequence == sequence
        && staged_.frame.slot == next_guide_slot && staged_.input_value == input_value
        && staged_.input_fence.Get() == input_fence && SameNativeObject(queue.Get(), owner)
        && SameNativeObject(staged_.color.Get(), const_cast<IUnknown*>(color));
  }

  void CancelStaged() noexcept {
    if (!staged_.context) return;
    if (!process_termination_started.load(std::memory_order_relaxed)) {
      staged_.context->DiscardNvof(staged_.frame);
    }
    staged_ = {};
  }

  bool RetireVideoSourceForResize() noexcept {
    if (!video_source_tail_) return true;
    CancelStaged();
    ReadPoint point{fence, video_source_tail_};
    if (point.value > submitted) {
      // No guide list followed the snapshot. Fence just this queue once,
      // without inventing a guide submission or advancing its history.
      point = {.value = 1};
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&point.fence)))
          || FAILED(queue->Signal(point.fence.Get(), point.value))) return false;
    } else if (point.value > signaled && !SealTail()) {
      return false;
    }
    if (point.fence->GetCompletedValue() < point.value) {
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (event == nullptr) return false;
      const auto hr = point.fence->SetEventOnCompletion(point.value, event);
      const auto wait = SUCCEEDED(hr) ? WaitForSingleObject(event, 5000) : WAIT_FAILED;
      CloseHandle(event);
      if (wait != WAIT_OBJECT_0) return false;
    }
    const auto completed = point.fence->GetCompletedValue();
    if (completed == UINT64_MAX || completed < point.value) return false;
    video_source_tail_ = 0;
    return true;
  }

  // Only the already established producer may snapshot the source early.
  // A cold or changed stream still has its ordinary pre-effects Submit turn.
  bool TryStage(ID3D12CommandQueue* owner, FrameDx12 frame, Shader shader, Delivery* delivery,
                ID3D12Fence* input_fence, uint64_t input_value, NvofOptionDx12 nvof,
                AmdAnalysisSettings amd_settings, std::optional<DepthPolicy> depth_policy) {
    if (staged_.context) {
      if (Staged(owner, frame.color, frame.source_generation, frame.source_sequence, input_fence, input_value)) return true;
      CancelStaged();
    }
    if (!nvof || !owner || queue.Get() != owner || !frame.color || !delivery || !delivery->context
        || frame.native_motion || frame.native_depth || frame.media_body.sample || frame.reset
        || !frame.source_sequence || !delivery->HasGuides(frame.source_generation, frame.source_sequence - 1)
        || delivery->fence != fence || delivery->value != submitted || submitted != signaled) return false;
    const auto& context = delivery->context;
    if (!context->native || !context->module->stage_nvof_deferred || !context->module->discard_nvof
        || context->device != device.Get() || context->native_only || context->splits_current_depth) return false;
    const auto completed = fence->GetCompletedValue();
    const auto& slot = slots[next_guide_slot];
    if (completed == UINT64_MAX || (slot && (slot->fence_value > completed
        || !slot->ReaderRetired() || !slot->DepthRetired()))) return false;
    const auto desc = frame.color->GetDesc();
    const auto active = AnalysisSourceExtent(context->width, context->height,
        frame.visible_x, frame.visible_y, frame.visible_width, frame.visible_height);
    if (context->width != desc.Width || context->height != desc.Height || context->format != desc.Format
        || context->requested_analysis != AmdAnalysisExtent(context->width, context->height, amd_settings, active)) return false;
    frame.slot = next_guide_slot;
    frame.commands = nullptr;
    const StageNvofDx12 request{.source = &frame, .queue = owner, .source_fence = input_fence, .source_value = input_value,
                               .shader = nvof.shader, .quality = nvof.quality};
    NvofSettingsReceiptDx12 settings;
    const auto outcome = DispatchNvofStage(context->native, nullptr, nullptr, nullptr, request, nvof,
        {context->width, context->height}, &settings, context->module->stage_nvof_deferred, NATIVE_DEVICE_IDENTITY);
    if (outcome.result == Result::READY || outcome.result == Result::WARMING) video_source_tail_ = submitted + 1;
    if (outcome.result != Result::READY) return false;
    staged_ = {.context = context, .color = frame.color, .input_fence = input_fence, .input_value = input_value,
               .frame = frame, .shader = shader, .nvof = nvof, .amd = amd_settings, .depth = depth_policy,
               .outcome = outcome, .settings = settings};
    return true;
  }

  bool SubmitStaged(Delivery* delivery) {
    if (!staged_.context) return false;
    struct Cleanup {
      GuideSubmission* owner;
      ~Cleanup() { owner->CancelStaged(); }
    } cleanup{this};
    if (!delivery || delivery->context != staged_.context || next_guide_slot != staged_.frame.slot
        || delivery->fence != fence || delivery->value != submitted) return false;
    return Submit(queue.Get(), staged_.frame, staged_.shader, delivery, staged_.input_fence.Get(), staged_.input_value,
                  nullptr, staged_.nvof, nullptr, nullptr, staged_.amd, nullptr, nullptr, false, false,
                  staged_.depth, false, false, false, nullptr, &staged_);
  }

  std::shared_ptr<Reader> ReserveReader(const Delivery& delivery) {
    if (!delivery.context || !delivery.value || delivery.fence.Get() != fence.Get()) return {};
    for (auto& slot : slots) {
      if (!slot || slot->guide_value != delivery.value || slot->source != delivery.context) continue;
      if (!slot->ReaderRetired()) return {};
      if (!slot->reader) slot->reader = std::make_shared<Reader>();
      slot->reader->recording.store(true, std::memory_order_release);
      return slot->reader;
    }
    return {};
  }

  GuideSubmission() = default;
  GuideSubmission(const GuideSubmission&) = delete;
  GuideSubmission& operator=(const GuideSubmission&) = delete;

  GuideSubmission(GuideSubmission&& other) noexcept { Swap(other); }

  GuideSubmission& operator=(GuideSubmission&& other) noexcept {
    if (this == &other) return *this;
    GuideSubmission retired;
    retired.Swap(*this);
    Swap(other);
    return *this;
  }

  ~GuideSubmission() {
    WaitForRetirement();
    if (fence == nullptr) return;
    const auto completed = fence->GetCompletedValue();
    if (completed == UINT64_MAX || FAILED(device->GetDeviceRemovedReason())) return;
    // Move the existing slot ownership. The destructor need not allocate
    // to keep an unfenced Execute and its producer alive.
    std::unique_ptr<Slot> pending;
    for (auto& slot : slots) {
      if (slot != nullptr && (slot->fence_value > std::min(completed, signaled)
          || !slot->DepthRetired() || !slot->ReaderRetired())) {
        slot->retirement_device = device;
        slot->retirement_queue = queue;
        slot->retirement_fence = fence;
        slot->retirement_needs_signal = slot->fence_value > signaled;
        slot->next_retired = std::move(pending);
        pending = std::move(slot);
      }
    }
    KeepRetired(std::move(pending));
  }

  static void CollectRetired() noexcept {
    std::unique_ptr<Slot> retired;
    {
      std::unique_lock lock(retired_mutex_);
      retired = std::move(retired_slots_);
    }
    std::unique_ptr<Slot> pending;
    // Drivers and producer destruction can call back into the host.
    while (retired != nullptr) {
      auto slot = std::move(retired);
      retired = std::move(slot->next_retired);
      auto completed = slot->retirement_fence->GetCompletedValue();
      if (completed == UINT64_MAX || FAILED(slot->retirement_device->GetDeviceRemovedReason())) continue;
      if (slot->retirement_needs_signal && slot->SignalTail(slot->retirement_queue.Get(), slot->retirement_fence.Get())) {
        slot->retirement_needs_signal = false;
        completed = slot->retirement_fence->GetCompletedValue();
      }
      slot->SealDepth();
      if (!slot->retirement_needs_signal && completed >= slot->fence_value && slot->DepthRetired()
          && slot->ReaderRetired()) continue;
      slot->next_retired = std::move(pending);
      pending = std::move(slot);
    }
    KeepRetired(std::move(pending));
  }

  static void AbandonRetirementsAtProcessExit() noexcept {
    // The process owns the remaining queue and SDK references after its worker
    // threads have stopped. Releasing them from CRT detach would call the driver.
    (void)retired_slots_.release();
  }

  void WaitForRetirement() {
    CancelStaged();
    if (fence == nullptr) return;
    SealTail();
    // A reserved read point may still lack a real queue Signal.
    if (const auto completed = fence->GetCompletedValue(); completed != UINT64_MAX && completed < signaled) {
      fence->SetEventOnCompletion(signaled, nullptr);
    }
    for (const auto& slot : slots) {
      if (slot != nullptr && slot->SealDepth() && !slot->DepthRetired()) {
        slot->depth_done.fence->SetEventOnCompletion(slot->depth_done.value, nullptr);
      }
    }
  }

  void ReleaseCompletedSourceColors(const Delivery& delivery) noexcept {
    CancelStaged();
    const auto completed = (fence != nullptr ? fence->GetCompletedValue() : UINT64_MAX);
    const auto release_uploads = [](const std::shared_ptr<Dx12Context>& source) noexcept {
      if (source != nullptr && source->native != nullptr && source->module != nullptr
          && source->module->release_completed_nvof_sources != nullptr) {
        source->module->release_completed_nvof_sources(source->native);
      }
    };
    release_uploads(delivery.context);
    release_uploads(scene_motion_context);
    for (auto& slot : slots) {
      if (slot == nullptr) continue;
      release_uploads(slot->source);
      release_uploads(slot->scene_motion_source);
      if (completed != UINT64_MAX && slot->fence_value != 0 && slot->fence_value <= std::min(completed, signaled)
          && (!slot->depth_done || (!slot->depth_unfenced && [&]() noexcept {
                const auto depth_completed = slot->depth_done.fence->GetCompletedValue();
                return depth_completed != UINT64_MAX && depth_completed >= slot->depth_done.value;
              }()))) {
        slot->inputs[0].Reset();
      }
    }
  }

  void RetireCompleted(Delivery* delivery) {
    CancelStaged();
    if (fence == nullptr) return;
    SealTail();
    const auto completed = fence->GetCompletedValue();
    for (auto& slot : slots) {
      if (slot != nullptr && (completed == UINT64_MAX
          || (slot->fence_value <= std::min(completed, signaled) && slot->SealDepth()
              && slot->DepthRetired() && slot->ReaderRetired()))) {
        slot->source.reset();
        slot->scene_motion_source.reset();
        slot->submitted_camera_fence.Reset();
        slot->xefg_snapshot_commands.Reset();
        slot->xefg_snapshot.reset();
        slot->inputs = {};
        slot->input_fence.Reset();
        slot->pending_commit = {};
        slot->fence_value = slot->guide_value = slot->edit_value = 0;
        slot->ReleaseEdit();
        slot->ClearDepth();
      }
    }
    if (delivery != nullptr && delivery->fence.Get() == fence.Get() && completed >= delivery->value
        && (delivery->standalone_depth_fence == nullptr
            || delivery->standalone_depth_fence->GetCompletedValue() >= delivery->standalone_depth_value)) {
      *delivery = {};
    }
  }

  bool Submit(ID3D12CommandQueue* owner, FrameDx12 frame, Shader shader, Delivery* delivery,
              ID3D12Fence* input_fence = nullptr, uint64_t input_value = 0,
              const MediaTicketDx12* media = nullptr, NvofOptionDx12 nvof = {},
              const Shader* camera = nullptr, const SceneEditDx12* edit = nullptr,
              AmdAnalysisSettings amd_settings = {}, const Shader* camera_depth_domain = nullptr,
              ReadPoint* read_point = nullptr, bool standalone_estimate = false, bool split_estimated_depth = false,
              std::optional<DepthPolicy> depth_policy = std::nullopt, bool snapshot_for_xefg = false,
              bool early_camera_completion = false, bool native_only = false,
              const NativeStates* native_states = nullptr, const StagedNvof* staged = nullptr) {
    if (read_point != nullptr) *read_point = {};
    if (owner == nullptr || frame.color == nullptr || delivery == nullptr) return false;
    if (staged_.context && !staged) {
      if (frame.source_generation == staged_.frame.source_generation
          && frame.source_sequence == staged_.frame.source_sequence) return false;
      CancelStaged();
    }
    if (native_only) {
      if (frame.native_motion == nullptr || frame.native_depth == nullptr || edit != nullptr
          || frame.media_body.sample != 0 || (media != nullptr && media->sample != 0)
          || (frame.motion_includes_jitter && (!frame.native_jitter_known
              || !std::isfinite(frame.native_jitter_u) || !std::isfinite(frame.native_jitter_v)))) return false;
      frame.want_estimated_depth = false;
      standalone_estimate = split_estimated_depth = false;
      nvof = {};
      camera = nullptr;
    }
    CollectRetired();
    if (queue != nullptr && queue.Get() != owner) {
      RetireCompleted(delivery);
      const auto completed = fence->GetCompletedValue();
      if (completed != UINT64_MAX && (signaled != submitted || completed < submitted
          || std::ranges::any_of(slots, [](const auto& slot) {
               return slot != nullptr && (!slot->DepthRetired() || !slot->ReaderRetired());
             }))) {
        return false;
      }
      slots = {};
      scene_motion_context.reset();
      fence.Reset();
      depth_queue.Reset();
      packed_depth_fence.Reset();
      camera_fence.Reset();
      tried_depth_queue = false;
      queue.Reset();
      device.Reset();
      submitted = signaled = 0;
      video_source_tail_ = 0;
      next_guide_slot = tail_slot = 0;
      claimed_source = {};
    }
    if (queue == nullptr) {
      if (FAILED(owner->GetDevice(IID_PPV_ARGS(&device)))) return false;
      auto* native_device = device.Get();
      if (renodx::utils::directx::NativeFromReShadeProxy(&native_device)) {
        device = native_device;
      }
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
      queue = owner;
    }
    if (!SealTail()) return false;
    const auto completed = fence->GetCompletedValue();
    const bool body_only = frame.media_body.sample != 0;
    const bool confirmed_media = media != nullptr && media->sample != 0;
    if (confirmed_media) {
      depth_policy.reset();
    }
    if (depth_policy.has_value() && !body_only) {
      const SourceVersion source{.generation = frame.source_generation, .sequence = frame.source_sequence,
          .color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(frame.color)),
          .writer = reinterpret_cast<uintptr_t>(input_fence), .write_value = input_value, .color_space = frame.color_space,
          .x = frame.visible_x, .y = frame.visible_y, .width = frame.visible_width, .height = frame.visible_height};
      if (source == claimed_source) {
        if (!delivery->HasGuides(source.generation, source.sequence) || delivery->fence.Get() != fence.Get()
            || delivery->context == nullptr || delivery->context->native_only != native_only) return false;
        if (edit == nullptr || delivery->depth_binding == DepthBindingDx12::UNAVAILABLE) return true;
        for (uint32_t index = 0; index < slots.size(); ++index) {
          auto* slot = slots[index].get();
          if (slot == nullptr || slot->guide_value != delivery->value || slot->source != delivery->context) continue;
          frame.slot = index;
          const ReadPoint depth_ready{.fence = delivery->standalone_depth_fence, .value = delivery->standalone_depth_value};
          if (!QueueSceneEdit(slot, frame, delivery->guides, delivery->motion_source, delivery->depth_binding,
                              depth_ready, *edit, completed)) return true;
          tail_slot = index;
          slot->fence_value = slot->edit_value = ++submitted;
          if (read_point != nullptr) *read_point = {.fence = fence, .value = submitted};
          const bool sealed = SealTail() || (SUCCEEDED(device->GetDeviceRemovedReason()) && SealTail());
          edit->settle(edit->context, true, sealed ? fence.Get() : nullptr, sealed ? submitted : 0);
          return sealed;
        }
        return true;
      }
      if (source.generation == claimed_source.generation && source.sequence < claimed_source.sequence) return false;
      if (source.generation == claimed_source.generation && source.sequence == claimed_source.sequence) {
        // A newly written S with the same source clock cannot reuse the
        // previous product or its history on the companion.
        *delivery = {};
        frame.reset = true;
      }
      claimed_source = source;
    }
    const bool shared_current = depth_policy == DepthPolicy::EVERY_FRAME
        && frame.want_estimated_depth && frame.native_depth == nullptr;
    const bool request_split = split_estimated_depth && !body_only && !nvof && !confirmed_media
        && (edit == nullptr || shared_current) && input_fence != nullptr && input_value != 0;
    bool prefer_split = false;
    if (request_split) {
      std::shared_ptr<Module> module;
      if (delivery->context != nullptr) {
        module = delivery->context->module;
      } else {
        std::shared_lock lock(modules.mutex);
        module = modules.current;
      }
      prefer_split = module != nullptr && module->record_amd_flow_with_depth_prefix != nullptr && OpenDepthQueue();
    }
    const auto index = next_guide_slot;
    auto& ring_slot = slots[index];
    if (completed == UINT64_MAX || (ring_slot != nullptr
        && (completed < ring_slot->fence_value || !ring_slot->ReaderRetired()))) return false;
    if (ring_slot != nullptr && (!ring_slot->SealDepth() || !ring_slot->DepthRetired())) {
      if (prefer_split || ring_slot->source == nullptr || !ring_slot->source->splits_current_depth) return false;
      // The DIRECT lane can resume with a fresh slot while the former
      // compute lane retains the resources of its unfinished estimate.
      ring_slot->retirement_device = device;
      ring_slot->retirement_queue = queue;
      ring_slot->retirement_fence = fence;
      KeepRetired(std::move(ring_slot));
    }
    if (ring_slot == nullptr) {
      auto created = std::make_unique<Slot>();
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&created->allocator)))) return false;
      ring_slot = std::move(created);
    }
    auto& slot = *ring_slot;
    slot.ClearDepth();
    slot.guide_value = slot.edit_value = 0;
    if (edit == nullptr && slot.edit_device != nullptr) slot.ReleaseEdit();
    slot.scene_motion_source.reset();
    if (!snapshot_for_xefg) {
      slot.xefg_snapshot_commands.Reset();
      slot.xefg_snapshot.reset();
    }
    bool snapshot_available = snapshot_for_xefg && edit == nullptr && !confirmed_media && !body_only
        && depth_policy.has_value() && frame.native_motion == nullptr && frame.native_depth == nullptr
        && (slot.xefg_snapshot == nullptr || slot.xefg_snapshot.use_count() == 1);
    if (snapshot_available && slot.xefg_snapshot == nullptr) {
      try {
        slot.xefg_snapshot = std::make_shared<standalone_xefg::EarlyGuides>();
      } catch (const std::bad_alloc&) {
        snapshot_available = false;
      }
    }
    if (FAILED(slot.allocator->Reset())) return false;
    const auto guide_open = slot.commands != nullptr
        ? slot.commands->Reset(slot.allocator.Get(), nullptr)
        : device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                    IID_PPV_ARGS(&slot.commands));
    if (FAILED(guide_open)) return false;
    const auto desc = frame.color->GetDesc();
    const auto& current = delivery->context;
    const auto settings = (body_only ? AmdAnalysisSettings{} : amd_settings);
    const auto active = AnalysisSourceExtent(static_cast<uint32_t>(desc.Width), desc.Height,
        frame.visible_x, frame.visible_y, frame.visible_width, frame.visible_height);
    const auto analysis = AmdAnalysisExtent(static_cast<uint32_t>(desc.Width), desc.Height, settings, active);
    if (current == nullptr || current->width != desc.Width || current->height != desc.Height
        || current->format != desc.Format || current->device != device.Get() || current->requested_analysis != analysis
        || current->splits_current_depth != prefer_split || current->native_only != native_only) {
      if (staged) {
        if (FAILED(slot.commands->Close())) slot.commands.Reset();
        return false;
      }
      delivery->context = std::make_shared<Dx12Context>(device.Get(), static_cast<uint32_t>(desc.Width),
                                                        desc.Height, desc.Format, shader, 0, 0, !body_only, !body_only, body_only, settings, active, native_only);
      delivery->context->splits_current_depth = prefer_split;
    }
    auto producer = delivery->context;
    if (camera != nullptr && !body_only) producer->EnableCamera(*camera, camera_depth_domain);
    const bool estimate_available = producer->native != nullptr
        && (depth_policy.has_value() ? shared_current && producer->module->record_shared_guides != nullptr : standalone_estimate)
        && producer->module->enable_standalone_estimate != nullptr && producer->module->enqueue_standalone_estimate != nullptr;
    const auto value = submitted + 1;
    StandaloneDepthPrefixDx12 prefix;
    if (estimate_available && prefer_split && producer->module->record_amd_flow != nullptr
        && producer->module->record_amd_flow_with_depth_prefix != nullptr && OpenDepthPrefix(slot)) {
      prefix = {.commands = slot.pack_commands.Get(), .owner = queue.Get(), .compute = depth_queue.Get(),
                .depth_fence = slot.depth_done.fence.Get(), .depth_value = value};
    } else if (estimate_available && shared_current) {
      prefix.owner = queue.Get();
    } else if (estimate_available) {
      producer->module->enable_standalone_estimate(producer->native, queue.Get());
    }
    frame.commands = slot.commands.Get();
    frame.slot = index;
    NvofSettingsReceiptDx12 nvof_settings;
    NvofOutcomeDx12 nvof_outcome;
    if (staged) {
      nvof_settings = staged->settings;
      nvof_outcome = staged->outcome;
    } else if (nvof && !body_only) {
      nvof_outcome = producer->StageNvof(frame, queue.Get(), nvof, input_fence, input_value, &nvof_settings);
    }
    const auto discard_pending = [&] {
      if (camera != nullptr && !body_only && producer->module->discard_camera != nullptr) {
        producer->module->discard_camera(producer->native, &frame);
      }
      if (nvof && !body_only && !staged) {
        // Staging can have submitted its own snapshot even when the main
        // list was rejected. Leave its owner to drain the actual GPU use.
        producer->DiscardNvof(frame);
      }
      delivery->context.reset();
    };
    OutputDx12 output;
    MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
    AmdFlowReceiptDx12 amd_flow;
    // Tags valid through Present can be read in-place on the game's queue.
    // Preserve their declared states; shorter-lived tags arrive as private copies.
    std::array<D3D12_RESOURCE_BARRIER, 2> transitions;
    UINT count = 0;
    if (native_only && native_states != nullptr) {
      constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      for (const auto& [resource, state] : {std::pair{frame.native_motion, native_states->motion},
                                           std::pair{frame.native_depth, native_states->depth}}) {
        if ((state & read) != 0) continue;
        transitions[count++] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                .Transition = {resource, 0, state, read}};
      }
      if (count != 0) frame.commands->ResourceBarrier(count, transitions.data());
    }
    const auto result = producer->Record(frame, &output, media, &motion_source, settings.refinement, &amd_flow,
                                        prefix.owner != nullptr ? &prefix : nullptr, depth_policy);
    if (count != 0) {
      for (UINT i = 0; i < count; ++i) {
        std::swap(transitions[i].Transition.StateBefore, transitions[i].Transition.StateAfter);
      }
      frame.commands->ResourceBarrier(count, transitions.data());
    }
    // A late fallback would copy the application's post-effects colour.
    // Only submit a recording that consumed the exact staged NVOF product.
    const bool valid_record = staged
        ? result == Result::READY && motion_source == MotionSourceDx12::NV_ESTIMATED
            && output.motion_ready && output.source_generation == frame.source_generation
            && output.source_sequence == frame.source_sequence
        : (result == Result::READY || result == Result::WARMING);
    const auto prefix_close = prefix.commands != nullptr ? prefix.commands->Close() : S_OK;
    const auto guide_close = slot.commands->Close();
    if (FAILED(guide_close) || FAILED(prefix_close) || !valid_record) {
      discard_pending();
      if (FAILED(guide_close)) slot.commands.Reset();
      return false;
    }
    bool ordered_by_nvof = (nvof_outcome.result == Result::READY || nvof_outcome.result == Result::WARMING);
    const bool use_native_motion = frame.native_motion != nullptr
        && (!frame.motion_includes_jitter || (frame.native_jitter_known && std::isfinite(frame.native_jitter_u)
                                              && std::isfinite(frame.native_jitter_v)));
    if (edit != nullptr && use_native_motion) {
      // The shared Record keeps native M for propagation and for readers
      // that accept it. DLAA needs its own optical flow on the same S.
      if (scene_motion_context == nullptr || scene_motion_context->width != producer->width
          || scene_motion_context->height != producer->height || scene_motion_context->format != producer->format
          || scene_motion_context->requested_analysis != analysis) {
        scene_motion_context = std::make_shared<Dx12Context>(device.Get(), producer->width, producer->height,
            producer->format, shader, 0, 0, false, false, false, settings, active);
      }
      const auto opened = (slot.scene_motion_commands != nullptr
          ? slot.scene_motion_commands->Reset(slot.allocator.Get(), nullptr)
          : device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
                                      nullptr, IID_PPV_ARGS(&slot.scene_motion_commands)));
      if (FAILED(opened)) {
        slot.scene_motion_commands.Reset();
      } else {
        auto scene_frame = frame;
        scene_frame.commands = slot.scene_motion_commands.Get();
        scene_frame.native_motion = nullptr;
        scene_frame.want_estimated_depth = false;
        if (nvof) {
          const auto outcome = scene_motion_context->StageNvof(scene_frame, queue.Get(), nvof, input_fence, input_value);
          ordered_by_nvof |= (outcome.result == Result::READY || outcome.result == Result::WARMING);
        }
        AmdFlowReceiptDx12 flow;
        const auto result = scene_motion_context->Record(scene_frame, &slot.scene_motion, nullptr,
            &slot.scene_motion_provenance, settings.refinement, &flow);
        const auto closed = slot.scene_motion_commands->Close();
        if (SUCCEEDED(closed) && (result == Result::READY || result == Result::WARMING)) {
          slot.scene_motion_source = scene_motion_context;
          slot.scene_motion_amd_analysis = ObserveAmdAnalysis(scene_motion_context->analysis,
              {.width = producer->width, .height = producer->height}, frame, slot.scene_motion_provenance,
              slot.scene_motion, flow);
        } else {
          scene_motion_context->DiscardNvof(scene_frame);
          scene_motion_context.reset();
        }
      }
    }
    if (input_fence != nullptr && !ordered_by_nvof && FAILED(queue->Wait(input_fence, input_value))) {
      if (slot.scene_motion_source != nullptr) {
        slot.scene_motion_source->DiscardNvof(frame);
        slot.scene_motion_source.reset();
        scene_motion_context.reset();
      }
      discard_pending();
      return false;
    }
    slot.source = std::move(producer);
    slot.inputs = {frame.color, frame.native_motion, frame.native_depth};
    slot.input_fence = input_fence;
    StandaloneEstimatedGuidesDx12 estimated_guides;
    ReadPoint depth_ready;
    bool packed_signaled = false;
    if (prefix.recorded) {
      ID3D12CommandList* pack[]{prefix.commands};
      queue->ExecuteCommandLists(1, pack);
      if (prefix.packed) {
        slot.depth_input_fence = packed_depth_fence;
        packed_signaled = SUCCEEDED(queue->Signal(slot.depth_input_fence.Get(), value));
      }
    }
    ID3D12CommandList* lists[]{slot.commands.Get()};
    const auto commit_camera = slot.source->module->commit_camera;
    if (early_camera_completion && !body_only && camera != nullptr && commit_camera != nullptr
        && frame.native_motion != nullptr && frame.native_depth != nullptr && camera_fence == nullptr) {
      device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&camera_fence));
    }
    queue->ExecuteCommandLists(1, lists);
    // From Execute onward only the actual queue tail may release this read.
    if (staged) staged_ = {};
    if (early_camera_completion && !body_only && camera != nullptr && commit_camera != nullptr
        && frame.native_motion != nullptr && frame.native_depth != nullptr && camera_fence != nullptr
        && SUCCEEDED(queue->Signal(camera_fence.Get(), value))) {
      // The gather/readback is in the guide list. This earlier point does not
      // release any guide, edit, or input resources; those use the full tail.
      slot.submitted_camera_fence = camera_fence;
      const SubmittedDx12 receipt{.fence = slot.submitted_camera_fence.Get(), .value = value,
          .source_generation = frame.source_generation, .source_sequence = frame.source_sequence, .slot = frame.slot};
      commit_camera(slot.source->native, &receipt);
    }
    if (slot.scene_motion_source != nullptr) {
      ID3D12CommandList* motion_lists[]{slot.scene_motion_commands.Get()};
      queue->ExecuteCommandLists(1, motion_lists);
    }
    if (packed_signaled && SUCCEEDED(depth_queue->Wait(slot.depth_input_fence.Get(), value))) {
      // A failing RunQueued can still enqueue work before reporting the
      // error. Retire the slot on the compute queue in either case.
      slot.in_flight_depth_queue = depth_queue;
      slot.depth_done.value = value;
      slot.depth_unfenced = true;
      const bool produced = slot.source->module->enqueue_standalone_estimate(slot.source->native, &frame, &estimated_guides);
      if (slot.SealDepth() && produced) {
        depth_ready = slot.depth_done;
      } else {
        estimated_guides = {};
      }
    } else if (estimate_available && !prefix.packed && (shared_current || (output.motion_ready
               && (motion_source == MotionSourceDx12::AMD_ESTIMATED || motion_source == MotionSourceDx12::NV_ESTIMATED)))) {
      slot.source->module->enqueue_standalone_estimate(slot.source->native, &frame, &estimated_guides);
    }
    const auto adopted_policy = (slot.source->module->record_shared_guides != nullptr ? depth_policy : std::nullopt);
    auto depth_binding = DepthBindingDx12::UNAVAILABLE;
    if (shared_current && estimated_guides.depth != nullptr) {
      output.depth = estimated_guides.depth;
      output.depth_ready = true;
      depth_binding = DepthBindingDx12::CURRENT_OR_PLANE;
    } else if (output.depth_ready && frame.native_depth != nullptr) {
      depth_binding = DepthBindingDx12::NATIVE;
    } else if (output.depth_ready && adopted_policy.has_value()) {
      switch (*adopted_policy) {
        case DepthPolicy::FIXED_PLANE: depth_binding = DepthBindingDx12::FIXED_PLANE; break;
        case DepthPolicy::EVERY_FRAME: depth_binding = DepthBindingDx12::FALLBACK_PLANE; break;
        case DepthPolicy::INTERMITTENT: depth_binding = DepthBindingDx12::REPROJECTED_OR_PLANE; break;
      }
    }
    std::shared_ptr<const standalone_xefg::EarlyGuides> xefg_snapshot;
#if defined(NR_NEXUS_DEV_CONTROL)
    uint64_t xefg_snapshot_submit_qpc = 0;
#endif
    // The early turn precedes the color edit. Only seal a pair written on
    // this queue, without extending its dependency to the depth lane or FG.
    if (snapshot_available && adopted_policy.has_value() && !depth_ready && !slot.depth_done
        && (motion_source == MotionSourceDx12::AMD_ESTIMATED || motion_source == MotionSourceDx12::NV_ESTIMATED)
        && output.motion_ready && output.depth_ready && output.motion != nullptr && output.depth != nullptr
        && frame.source_generation != 0 && frame.source_sequence != 0
        && output.source_generation == frame.source_generation && output.source_sequence == frame.source_sequence
        && output.width == desc.Width && output.height == desc.Height) {
      const std::array originals{output.motion, output.depth};
      const std::array formats{DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16_FLOAT};
      std::array descriptions{output.motion->GetDesc(), output.depth->GetDesc()};
      const bool compatible = std::ranges::all_of(descriptions, [&](const auto& image) {
        return image.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && image.Width == output.width
            && image.Height == output.height && image.DepthOrArraySize == 1 && image.MipLevels == 1
            && image.SampleDesc.Count == 1 && image.SampleDesc.Quality == 0;
      });
      if (compatible && descriptions[0].Format == formats[0] && descriptions[1].Format == formats[1]) {
        auto& snapshot = *slot.xefg_snapshot;
        constexpr auto read_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
        bool images_ready = true;
        for (size_t i = 0; i < descriptions.size(); ++i) {
          auto& image = snapshot.images[i];
          auto& shape = descriptions[i];
          if (image != nullptr) {
            const auto existing = image->GetDesc();
            if (existing.Width == shape.Width && existing.Height == shape.Height && existing.Format == shape.Format) {
              continue;
            }
          }
          shape.Alignment = 0;
          shape.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
          shape.Flags = D3D12_RESOURCE_FLAG_NONE;
          if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape, D3D12_RESOURCE_STATE_COMMON,
                                                     nullptr, IID_PPV_ARGS(image.ReleaseAndGetAddressOf())))) {
            images_ready = false;
            break;
          }
        }
        if (images_ready) {
          auto& commands = slot.xefg_snapshot_commands;
          const auto opened = (commands != nullptr ? commands->Reset(slot.allocator.Get(), nullptr)
              : device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
                                          nullptr, IID_PPV_ARGS(&commands)));
          if (SUCCEEDED(opened)) {
            std::array<D3D12_RESOURCE_BARRIER, 4> barriers;
            for (size_t i = 0; i < originals.size(); ++i) {
              barriers[2 * i] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                  .Transition = {originals[i], 0, read_state, D3D12_RESOURCE_STATE_COPY_SOURCE}};
              barriers[2 * i + 1] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                  .Transition = {snapshot.images[i].Get(), 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST}};
            }
            commands->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
            for (size_t i = 0; i < originals.size(); ++i) {
              commands->CopyResource(snapshot.images[i].Get(), originals[i]);
            }
            for (auto& barrier : barriers) {
              std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            }
            commands->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
            if (SUCCEEDED(commands->Close())) {
              snapshot.originals = {originals[0], originals[1]};
              snapshot.fence = fence;
              snapshot.value = value;
              snapshot.source_epoch = frame.source_generation;
              snapshot.source_sequence = frame.source_sequence;
#if defined(NR_NEXUS_DEV_CONTROL)
              if (xefg_stage_timing::Enabled()) {
                xefg_snapshot_submit_qpc = xefg_stage_timing::Qpc();
              }
#endif
              ID3D12CommandList* copies[]{commands.Get()};
              queue->ExecuteCommandLists(1, copies);
              xefg_snapshot = slot.xefg_snapshot;
            } else {
              commands.Reset();
            }
          } else {
            commands.Reset();
          }
        }
      }
    }
    // The model can enqueue after the guide list. Seal the actual SDK read
    // only now, using the ordered selection or the already recorded plane.
    const bool claimed_edit = edit != nullptr && (!depth_policy.has_value() || depth_binding != DepthBindingDx12::UNAVAILABLE)
        && QueueSceneEdit(&slot, frame, output, motion_source, depth_binding, depth_ready, *edit, completed);
    tail_slot = index;
    next_guide_slot = (index + 1) % RING_SIZE;
    slot.fence_value = slot.guide_value = ++submitted;
    if (claimed_edit) slot.edit_value = submitted;
    if (read_point != nullptr) {
      // This receipt covers the exact Execute even if its first Signal fails.
      *read_point = {.fence = fence, .value = submitted};
    }
    const SubmittedDx12 commit{.fence = fence.Get(), .value = submitted, .source_generation = frame.source_generation,
                              .source_sequence = frame.source_sequence, .slot = frame.slot};
    if (!body_only) {
      slot.pending_commit = commit;
    }
    if (!SealTail()) {
      const auto removed = device->GetDeviceRemovedReason();
      const bool recovered = claimed_edit && SUCCEEDED(removed) && SealTail();
      if (claimed_edit && !recovered) {
        // Execute happened. Never describe the recorded write as discarded
        // or recycle the consumer's references without its completion proof.
        edit->settle(edit->context, true, nullptr, 0);
      }
      if (!recovered) {
        delivery->context.reset();
        return false;
      }
    }
    if (claimed_edit) edit->settle(edit->context, true, fence.Get(), submitted);
    delivery->guides = output;
    // The delivery (including its context) may be reused. Only the owner
    // of this SR capture can associate native identity and phase with it.
    delivery->native_pair_capture = 0;
    delivery->native_motion_source = 0;
    delivery->native_depth = frame.native_depth != nullptr;
    delivery->native_depth_inverted = frame.native_depth_inverted;
    delivery->native_depth_convention_known = frame.native_depth != nullptr;
    delivery->native_depth_source = reinterpret_cast<uintptr_t>(frame.native_depth);
    delivery->reset = frame.reset;
    delivery->nvof = nvof_outcome;
    delivery->nvof_settings = nvof_settings;
    delivery->motion_source = motion_source;
    delivery->standalone_estimate_requested = !depth_policy.has_value() && standalone_estimate;
    delivery->standalone_estimate = estimated_guides;
    delivery->standalone_depth_fence = std::move(depth_ready.fence);
    delivery->standalone_depth_value = depth_ready.value;
    delivery->depth_policy = adopted_policy;
    delivery->depth_binding = depth_binding;
    delivery->amd_analysis = ObserveAmdAnalysis(slot.source->analysis, {.width = slot.source->width, .height = slot.source->height},
                                                frame, motion_source, output, amd_flow);
    delivery->scene_edit_amd_analysis = (slot.scene_motion_source != nullptr ? slot.scene_motion_amd_analysis : delivery->amd_analysis);
    delivery->fence = fence;
    delivery->value = submitted;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_snapshot_submit_qpc != 0 && xefg_snapshot != nullptr) {
      TraceLoggingWrite(
          xefg_stage_timing::Provider(), "StandaloneXeFGEarlyGuides", TraceLoggingLevel(5),
          TraceLoggingUInt64(xefg_snapshot->source_epoch, "SourceEpoch"),
          TraceLoggingUInt64(xefg_snapshot->source_sequence, "SourceSequence"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->originals[0].Get()), "SourceMotion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->originals[1].Get()), "SourceDepth"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->images[0].Get()), "Motion"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->images[1].Get()), "Depth"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(xefg_snapshot->fence.Get()), "Fence"),
          TraceLoggingUInt64(xefg_snapshot->value, "FenceValue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue.Get()), "Queue"),
          TraceLoggingUInt64(xefg_snapshot_submit_qpc, "SubmitQpc"));
    }
#endif
    delivery->xefg_snapshot = std::move(xefg_snapshot);
    return true;
  }

 private:
  bool QueueSceneEdit(Slot* slot, FrameDx12 frame, const OutputDx12& guides, MotionSourceDx12 motion_source,
                      DepthBindingDx12 depth_binding, const ReadPoint& depth_ready, const SceneEditDx12& edit,
                      uint64_t completed) {
    if (edit.record == nullptr || edit.settle == nullptr || completed == UINT64_MAX || completed < slot->edit_value) return false;
    auto* recording_device = (edit.recording_device != nullptr ? edit.recording_device : device.Get());
    if (slot->edit_commands == nullptr || slot->edit_device != recording_device) {
      if (!renodx::utils::directx::SameNativeObject(device.Get(), recording_device)) return false;
      constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
      Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
      Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
      if (FAILED(recording_device->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator)))
          || FAILED(recording_device->CreateCommandList(0, type, allocator.Get(), nullptr, IID_PPV_ARGS(&commands)))
          || FAILED(commands->Close())) return false;
      slot->edit_allocator = std::move(allocator);
      slot->edit_commands = std::move(commands);
      slot->edit_device = recording_device;
    }
    if (FAILED(slot->edit_allocator->Reset()) || FAILED(slot->edit_commands->Reset(slot->edit_allocator.Get(), nullptr))) return false;
    frame.commands = slot->edit_commands.Get();
    auto scene_guides = guides;
    if (slot->scene_motion_source != nullptr) {
      scene_guides.result = slot->scene_motion.result;
      scene_guides.motion = slot->scene_motion.motion;
      scene_guides.confidence = slot->scene_motion.confidence;
      scene_guides.motion_ready = slot->scene_motion.motion_ready;
      motion_source = slot->scene_motion_provenance;
    }
    const bool recorded = edit.record(edit.context, queue.Get(), frame, scene_guides, motion_source, depth_binding);
    const auto closed = frame.commands->Close();
    if (!recorded) return false;
    if (FAILED(closed) || (depth_ready && FAILED(queue->Wait(depth_ready.fence.Get(), depth_ready.value)))) {
      edit.settle(edit.context, false, nullptr, 0);
      return false;
    }
    ExecuteSceneEditDx12(queue.Get(), frame.commands);
    return true;
  }

  bool OpenDepthQueue() {
    if (!tried_depth_queue) {
      tried_depth_queue = true;
      const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE, .NodeMask = queue->GetDesc().NodeMask};
      if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&packed_depth_fence)))
          || FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&depth_queue)))) return false;
    }
    return depth_queue != nullptr;
  }

  bool OpenDepthPrefix(Slot& slot) {
    if (slot.depth_done.fence == nullptr
        && FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&slot.depth_done.fence)))) return false;
    if (slot.pack_commands == nullptr) {
      constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
      Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
      Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
      if (FAILED(device->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator)))
          || FAILED(device->CreateCommandList(0, type, allocator.Get(), nullptr, IID_PPV_ARGS(&commands)))
          || FAILED(commands->Close())) return false;
      slot.pack_allocator = std::move(allocator);
      slot.pack_commands = std::move(commands);
    }
    return SUCCEEDED(slot.pack_allocator->Reset())
           && SUCCEEDED(slot.pack_commands->Reset(slot.pack_allocator.Get(), nullptr));
  }

  void Swap(GuideSubmission& other) noexcept {
    std::swap(staged_, other.staged_);
    std::swap(video_source_tail_, other.video_source_tail_);
    std::swap(claimed_source, other.claimed_source);
    device.Swap(other.device);
    queue.Swap(other.queue);
    fence.Swap(other.fence);
    depth_queue.Swap(other.depth_queue);
    packed_depth_fence.Swap(other.packed_depth_fence);
    camera_fence.Swap(other.camera_fence);
    std::swap(tried_depth_queue, other.tried_depth_queue);
    slots.swap(other.slots);
    scene_motion_context.swap(other.scene_motion_context);
    std::swap(next_guide_slot, other.next_guide_slot);
    std::swap(tail_slot, other.tail_slot);
    std::swap(submitted, other.submitted);
    std::swap(signaled, other.signaled);
  }

  bool SealTail() {
    if (signaled == submitted) return true;
    if (!slots[tail_slot]->SignalTail(queue.Get(), fence.Get())) return false;
    signaled = submitted;
    return true;
  }

  static void KeepRetired(std::unique_ptr<Slot> pending) noexcept {
    if (pending == nullptr) return;
    auto* tail = pending.get();
    while (tail->next_retired != nullptr) {
      tail = tail->next_retired.get();
    }
    std::unique_lock lock(retired_mutex_);
    tail->next_retired = std::move(retired_slots_);
    retired_slots_ = std::move(pending);
  }

  inline static std::shared_mutex retired_mutex_;
  inline static std::unique_ptr<Slot> retired_slots_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::client
