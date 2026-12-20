/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include <atomic>
#include <optional>

#include "dx12.hpp"
#include "fg_dx12.hpp"
#include "dx11_frontend.hpp"
#define NR_NEXUS_TEMPORAL_DXGI_EXPORTS
#include "../temporal_dxgi.hpp"
#undef NR_NEXUS_TEMPORAL_DXGI_EXPORTS

namespace backend = renodx::addons::dlss5::temporal_backend;

namespace {
constinit std::atomic<backend::DepthModelInput> depth_model_input{backend::DepthModelInput::ORIGINAL};
}

extern "C" __declspec(dllexport) void NexusTemporalSetDepthModelInput(uint32_t input) noexcept {
  if (backend::ValidDepthModelInput(input)) {
    depth_model_input.store(static_cast<backend::DepthModelInput>(input), std::memory_order_relaxed);
  }
}

extern "C" __declspec(dllexport) uint64_t NexusTemporalObserveHostGuiFrontendDx12(
    const backend::HostGuiDrawDx12* draw) noexcept {
  return renodx::addons::dlss5::temporal_dxgi::ObserveHostGuiDx12(draw);
}

extern "C" __declspec(dllexport) bool NexusTemporalPublishHostGuiFrontendDx12(
    uint64_t observation, const backend::HostGuiFrameDx12* frame) noexcept {
  return renodx::addons::dlss5::temporal_dxgi::PublishHostGuiDx12(observation, frame);
}

static backend::Result CreateGuidesDx12(const backend::CreateDx12* info, void** context, bool native_only) noexcept {
  if (info == nullptr || context == nullptr || info->abi_version != backend::ABI_VERSION
      || info->device == nullptr || info->width == 0 || info->height == 0
      || info->analysis_width == 0 || info->analysis_height == 0
      || info->guides_shader.data == nullptr || info->guides_shader.size == 0) return backend::Result::INVALID_INPUT;
  *context = nullptr;
  try {
    auto result = std::make_unique<backend::dx12::Context>();
    result->depth_model_input = depth_model_input.load(std::memory_order_relaxed);
    if (!result->Initialize(*info, native_only)) return backend::Result::FAILED;
    *context = result.release();
    return backend::Result::READY;
  } catch (...) { return backend::Result::FAILED; }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalCreateDx12(
    const backend::CreateDx12* info, void** context) noexcept {
  return CreateGuidesDx12(info, context, false);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalCreateNativeGuidesDx12(
    const backend::CreateDx12* info, void** context) noexcept {
  return CreateGuidesDx12(info, context, true);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordDx12(
    void* context, const backend::FrameDx12* input, backend::OutputDx12* output) noexcept {
  if (context == nullptr || input == nullptr || output == nullptr) return backend::Result::INVALID_INPUT;
  *output = {};
  try { return static_cast<backend::dx12::Context*>(context)->Record(*input, output); }
  catch (...) { return backend::Result::FAILED; }
}

static backend::Result RecordGuidesWithMotionSourceDx12(
    void* context, const backend::FrameDx12* input, backend::OutputDx12* output,
    backend::MotionSourceDx12* origin, backend::dx12::Context::GuideWork guide_work) noexcept {
  if (output != nullptr) *output = {};
  if (origin != nullptr) *origin = backend::MotionSourceDx12::UNAVAILABLE;
  if (context == nullptr || input == nullptr || output == nullptr || origin == nullptr) {
    return backend::Result::INVALID_INPUT;
  }
  try {
    return static_cast<backend::dx12::Context*>(context)->Record(
        *input, output, nullptr, origin, backend::AmdFlowRefinement::STANDARD, nullptr,
        false, nullptr, std::nullopt, false, guide_work);
  } catch (...) {
    return backend::Result::FAILED;
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordWithMotionSourceDx12(
    void* context, const backend::FrameDx12* input, backend::OutputDx12* output,
    backend::MotionSourceDx12* origin) noexcept {
  return RecordGuidesWithMotionSourceDx12(context, input, output, origin, backend::dx12::Context::GuideWork::ESTIMATION_ALLOWED);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordNativeGuidesDx12(
    void* context, const backend::FrameDx12* input, backend::OutputDx12* output,
    backend::MotionSourceDx12* origin) noexcept {
  return RecordGuidesWithMotionSourceDx12(context, input, output, origin, backend::dx12::Context::GuideWork::NATIVE_ONLY);
}

extern "C" __declspec(dllexport) void NexusTemporalEnableStandaloneEstimateDx12(
    void* context, ID3D12CommandQueue* queue) noexcept {
  if (context == nullptr) return;
  try {
    static_cast<backend::dx12::Context*>(context)->EnableStandaloneEstimate(queue);
  } catch (...) {
    return;
  }
}

extern "C" __declspec(dllexport) bool NexusTemporalEnqueueStandaloneEstimateDx12(
    void* context, const backend::FrameDx12* frame, backend::StandaloneEstimatedGuidesDx12* guides) noexcept {
  if (guides == nullptr) return false;
  *guides = {};
  if (context == nullptr || frame == nullptr) return false;
  try {
    return static_cast<backend::dx12::Context*>(context)->EnqueueStandaloneEstimate(*frame, guides);
  } catch (...) {
    return false;
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofDx12(
    void* context, const backend::StageNvofDx12* stage, backend::NvofOutcomeDx12* outcome) noexcept {
  if (context == nullptr || stage == nullptr || stage->source == nullptr || outcome == nullptr) {
    return backend::Result::INVALID_INPUT;
  }
  *outcome = {};
  try { return static_cast<backend::dx12::Context*>(context)->StageNvof(*stage, outcome); }
  catch (...) {
    *outcome = {.result = backend::Result::FAILED, .reason = "nvof_setup_failed"};
    return outcome->result;
  }
}

static backend::Result StageNvofWithDeviceIdentity(
    void* context, const backend::StageNvofDx12* stage, const backend::NvofTuningDx12* tuning,
    const backend::AnalysisExtent* analysis, backend::NvofOutcomeDx12* outcome,
    backend::NvofSettingsReceiptDx12* settings, backend::DeviceIdentityDx12 identify_device, bool defer_wait) noexcept {
  if (outcome == nullptr || settings == nullptr) return backend::Result::INVALID_INPUT;
  *outcome = {};
  *settings = {};
  if (context == nullptr || stage == nullptr || stage->source == nullptr || tuning == nullptr) {
    return outcome->result = backend::Result::INVALID_INPUT;
  }
  try {
    return static_cast<backend::dx12::Context*>(context)->StageNvof(
        *stage, outcome, *tuning, settings, analysis, identify_device, defer_wait);
  } catch (...) {
    *outcome = {.result = backend::Result::FAILED, .reason = "nvof_setup_failed"};
    return outcome->result;
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofWithDeviceIdentityDx12(
    void* context, const backend::StageNvofDx12* stage, const backend::NvofTuningDx12* tuning,
    const backend::AnalysisExtent* analysis, backend::NvofOutcomeDx12* outcome,
    backend::NvofSettingsReceiptDx12* settings, backend::DeviceIdentityDx12 identify_device) noexcept {
  return StageNvofWithDeviceIdentity(context, stage, tuning, analysis, outcome, settings, identify_device, false);
}

// The caller must Record this source on the staging queue or Discard it
// before advancing the context. Existing exports order the queue immediately.
extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofDeferredDx12(
    void* context, const backend::StageNvofDx12* stage, const backend::NvofTuningDx12* tuning,
    const backend::AnalysisExtent* analysis, backend::NvofOutcomeDx12* outcome,
    backend::NvofSettingsReceiptDx12* settings, backend::DeviceIdentityDx12 identify_device) noexcept {
  return StageNvofWithDeviceIdentity(context, stage, tuning, analysis, outcome, settings, identify_device, true);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofWithAnalysisDx12(
    void* context, const backend::StageNvofDx12* stage, const backend::NvofTuningDx12* tuning,
    const backend::AnalysisExtent* analysis, backend::NvofOutcomeDx12* outcome,
    backend::NvofSettingsReceiptDx12* settings) noexcept {
  return NexusTemporalStageNvofWithDeviceIdentityDx12(context, stage, tuning, analysis, outcome, settings, nullptr);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageNvofTunedDx12(
    void* context, const backend::StageNvofDx12* stage, const backend::NvofTuningDx12* tuning,
    backend::NvofOutcomeDx12* outcome, backend::NvofSettingsReceiptDx12* settings) noexcept {
  return NexusTemporalStageNvofWithAnalysisDx12(context, stage, tuning, nullptr, outcome, settings);
}

extern "C" __declspec(dllexport) void NexusTemporalReleaseCompletedNvofSourcesDx12(void* context) noexcept {
  if (context == nullptr) return;
  auto* owner = static_cast<backend::dx12::Context*>(context);
  if (owner->nvof_motion != nullptr) {
    owner->nvof_motion->ReleaseCompletedSources();
  }
}

extern "C" __declspec(dllexport) void NexusTemporalDiscardNvofDx12(
    void* context, const backend::FrameDx12* frame) noexcept {
  if (context == nullptr || frame == nullptr || frame->slot >= backend::RING_SIZE) return;
  auto* owner = static_cast<backend::dx12::Context*>(context);
  if (owner->nvof_motion != nullptr) {
    owner->nvof_motion->Discard(*frame);
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalStageMediaDx12(
    void* context, const backend::StageMediaDx12* frame, backend::StagedMediaDx12* staged) noexcept {
  if (context == nullptr || frame == nullptr || staged == nullptr) return backend::Result::INVALID_INPUT;
  *staged = {};
  try { return static_cast<backend::dx12::Context*>(context)->StageMedia(*frame, staged); }
  catch (...) { return backend::Result::FAILED; }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordMediaDx12(
    void* context, const backend::FrameDx12* input, const backend::MediaTicketDx12* ticket,
    backend::OutputDx12* output) noexcept {
  if (context == nullptr || input == nullptr || ticket == nullptr || output == nullptr) {
    return backend::Result::INVALID_INPUT;
  }
  *output = {};
  try { return static_cast<backend::dx12::Context*>(context)->Record(*input, output, ticket); }
  catch (...) { return backend::Result::FAILED; }
}

static backend::Result RecordAmdFlowDx12(
    void* context, const backend::FrameDx12* input, const backend::MediaTicketDx12* ticket,
    backend::AmdFlowRefinement refinement, backend::OutputDx12* output,
    backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12* receipt, bool asynchronous_receipt,
    backend::StandaloneDepthPrefixDx12* depth_prefix = nullptr,
    std::optional<backend::DepthPolicy> depth_policy = std::nullopt, bool resolve_depth = false) noexcept {
  if (output != nullptr) *output = {};
  if (origin != nullptr) *origin = backend::MotionSourceDx12::UNAVAILABLE;
  if (receipt != nullptr) *receipt = {};
  if (context == nullptr || input == nullptr || output == nullptr || origin == nullptr || receipt == nullptr) {
    return backend::Result::INVALID_INPUT;
  }
  if (refinement != backend::AmdFlowRefinement::HIGH) {
    refinement = backend::AmdFlowRefinement::STANDARD;
  }
  try {
    auto* source = static_cast<backend::dx12::Context*>(context);
    if (depth_prefix != nullptr && (!depth_policy.has_value()
        || (*depth_policy == backend::DepthPolicy::EVERY_FRAME && input->want_estimated_depth && input->native_depth == nullptr))) {
      source->EnableStandaloneEstimate(depth_prefix->owner, depth_prefix->compute);
    }
    const auto result = source->Record(*input, output, ticket, origin, refinement, receipt,
                                       asynchronous_receipt, depth_prefix, depth_policy, resolve_depth);
    if (!asynchronous_receipt && (receipt->actual == backend::AmdFlowRefinement::PENDING
        || receipt->actual == backend::AmdFlowRefinement::UNCONFIRMED)) {
      // A v1 caller may reread a product recorded through v2 on this context.
      // Only offer that product through v1 once its tier is known.
      *output = {.result = backend::Result::UNSUPPORTED};
      *origin = backend::MotionSourceDx12::UNAVAILABLE;
      *receipt = {};
      return output->result;
    }
    if (!asynchronous_receipt && receipt->fallback == backend::AmdFlowFallback::SHADERS_PREPARING) {
      receipt->fallback = backend::AmdFlowFallback::RESOURCES_UNAVAILABLE;
    }
    return result;
  } catch (...) {
    return backend::Result::FAILED;
  }
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordAmdFlowDx12(
    void* context, const backend::FrameDx12* input, const backend::MediaTicketDx12* ticket,
    backend::AmdFlowRefinement refinement, backend::OutputDx12* output,
    backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12* receipt) noexcept {
  return RecordAmdFlowDx12(context, input, ticket, refinement, output, origin, receipt, false);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordAmdFlowV2Dx12(
    void* context, const backend::FrameDx12* input, const backend::MediaTicketDx12* ticket,
    backend::AmdFlowRefinement refinement, backend::OutputDx12* output,
    backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12* receipt) noexcept {
  return RecordAmdFlowDx12(context, input, ticket, refinement, output, origin, receipt, true);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordAmdFlowWithDepthPrefixDx12(
    void* context, const backend::FrameDx12* input, backend::AmdFlowRefinement refinement,
    backend::OutputDx12* output, backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12* receipt,
    backend::StandaloneDepthPrefixDx12* prefix) noexcept {
  if (prefix == nullptr) return backend::Result::INVALID_INPUT;
  prefix->recorded = prefix->packed = false;
  if (prefix->commands == nullptr || prefix->owner == nullptr || prefix->compute == nullptr
      || prefix->owner->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
      || prefix->compute->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_COMPUTE) return backend::Result::INVALID_INPUT;
  return RecordAmdFlowDx12(context, input, nullptr, refinement, output, origin, receipt, true, prefix);
}

static backend::Result RecordSharedGuidesDx12(
    void* context, const backend::FrameDx12* input, backend::AmdFlowRefinement refinement,
    backend::OutputDx12* output, backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12* receipt,
    backend::StandaloneDepthPrefixDx12* prefix, backend::DepthPolicy depth_policy, bool resolve_depth) noexcept {
  if (depth_policy > backend::DepthPolicy::INTERMITTENT) return backend::Result::INVALID_INPUT;
  if (prefix != nullptr) {
    prefix->recorded = prefix->packed = false;
    if (prefix->owner == nullptr || prefix->owner->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || (prefix->compute != nullptr && (prefix->commands == nullptr
            || prefix->compute->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_COMPUTE))) return backend::Result::INVALID_INPUT;
  }
  return RecordAmdFlowDx12(context, input, nullptr, refinement, output, origin, receipt, true, prefix, depth_policy, resolve_depth);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordSharedGuidesDx12(
    void* context, const backend::FrameDx12* input, backend::AmdFlowRefinement refinement,
    backend::OutputDx12* output, backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12* receipt,
    backend::StandaloneDepthPrefixDx12* prefix, backend::DepthPolicy depth_policy) noexcept {
  return RecordSharedGuidesDx12(context, input, refinement, output, origin, receipt, prefix, depth_policy, false);
}

extern "C" __declspec(dllexport) backend::Result NexusTemporalRecordResolvedGuidesDx12(
    void* context, const backend::FrameDx12* input, backend::AmdFlowRefinement refinement,
    backend::OutputDx12* output, backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12* receipt,
    backend::StandaloneDepthPrefixDx12* prefix, backend::DepthPolicy depth_policy) noexcept {
  return RecordSharedGuidesDx12(context, input, refinement, output, origin, receipt, prefix, depth_policy, true);
}

extern "C" __declspec(dllexport) backend::DepthCoverage NexusTemporalReadDepthCoverageDx12(
    void* context, const backend::OutputDx12* output, ID3D12Fence* fence, uint64_t value) noexcept {
  if (context == nullptr || output == nullptr) return backend::DepthCoverage::UNAVAILABLE;
  return static_cast<backend::dx12::Context*>(context)->ReadDepthCoverage(*output, fence, value);
}

extern "C" __declspec(dllexport) backend::AmdFlowWriteStatus NexusTemporalReadAmdFlowStatusDx12(uint64_t product_id) noexcept {
  return backend::dx12::ReadAmdFlowWriteStatus(product_id);
}

extern "C" __declspec(dllexport) bool NexusTemporalReadAmdFlowCompletionDx12(
    uint64_t product_id, backend::AmdFlowCompletionDx12* completion) noexcept {
  return backend::dx12::ReadAmdFlowCompletion(product_id, completion);
}

extern "C" __declspec(dllexport) backend::AmdFlowCompletionState NexusTemporalQueryAmdFlowCompletionDx12(
    uint64_t product_id, backend::AmdFlowCompletionDx12* completion) noexcept {
  return backend::dx12::QueryAmdFlowCompletion(product_id, completion);
}

extern "C" __declspec(dllexport) backend::AmdFlowCompletionState NexusTemporalQueryAmdFlowLocalCompletionV1Dx12(
    uint64_t product_id, backend::AmdFlowLocalCompletionV1Dx12* completion) noexcept {
  if (completion == nullptr) return backend::AmdFlowCompletionState::UNAVAILABLE;
  return backend::dx12::QueryAmdFlowCompletion(product_id, &completion->completion, &completion->work);
}

extern "C" __declspec(dllexport) void NexusTemporalRetireMediaDx12(void* context, uint64_t owner) noexcept {
  if (context == nullptr || owner == 0) return;
  try { static_cast<backend::dx12::Context*>(context)->RetireMedia(owner); }
  catch (...) {}
}

extern "C" __declspec(dllexport) void NexusTemporalDestroyDx12(void* context) noexcept {
  delete static_cast<backend::dx12::Context*>(context);
}
extern "C" __declspec(dllexport) bool NexusTemporalEnableCameraDx12(void* context, const backend::Shader* shader) noexcept {
  if (context == nullptr || shader == nullptr) return false;
  try { return static_cast<backend::dx12::Context*>(context)->EnableCamera(*shader); }
  catch (...) { return false; }
}

extern "C" __declspec(dllexport) bool NexusTemporalEnableCameraWithDeviceIdentityDx12(
    void* context, const backend::Shader* shader, backend::CameraDeviceIdentityDx12 identity) noexcept {
  if (context == nullptr || shader == nullptr || identity == nullptr) return false;
  try { return static_cast<backend::dx12::Context*>(context)->EnableCamera(*shader, identity); }
  catch (...) { return false; }
}

extern "C" __declspec(dllexport) bool NexusTemporalEnableCameraWithDepthDomainDx12(
    void* context, const backend::Shader* tracking, const backend::Shader* depth_domain,
    backend::CameraDeviceIdentityDx12 identity) noexcept {
  if (context == nullptr || tracking == nullptr || depth_domain == nullptr || identity == nullptr) return false;
  try { return static_cast<backend::dx12::Context*>(context)->EnableCamera(*tracking, identity); }
  catch (...) { return false; }
}

extern "C" __declspec(dllexport) bool NexusTemporalReadCameraDx12(
    void* context, uint64_t epoch, uint64_t sequence, backend::CameraEstimateDx12* output) noexcept {
  if (context == nullptr || output == nullptr) return false;
  try { return static_cast<backend::dx12::Context*>(context)->ReadCamera(epoch, sequence, output); }
  catch (...) { return false; }
}

extern "C" __declspec(dllexport) bool NexusTemporalReadCameraSamplesDx12(
    void* context, uint64_t epoch, uint64_t before_sequence, backend::CameraSamplesDx12* output) noexcept {
  if (context == nullptr || output == nullptr) return false;
  try { return static_cast<backend::dx12::Context*>(context)->ReadCameraSamples(epoch, before_sequence, output); }
  catch (...) { return false; }
}

extern "C" __declspec(dllexport) bool NexusTemporalReadCameraWithStatusDx12(
    void* context, uint64_t epoch, uint64_t sequence, backend::CameraEstimateDx12* output,
    backend::CameraReadStatusDx12* status) noexcept {
  if (status != nullptr) *status = {};
  if (context == nullptr || output == nullptr) return false;
  try { return static_cast<backend::dx12::Context*>(context)->ReadCamera(epoch, sequence, output, status); }
  catch (...) { return false; }
}

extern "C" __declspec(dllexport) bool NexusTemporalReadCameraWithDeviceDepthDx12(
    void* context, uint64_t epoch, uint64_t sequence, backend::CameraEstimateDx12* output,
    backend::CameraReadStatusDx12* status, backend::CameraDepthMapDx12* depth_map) noexcept {
  if (status != nullptr) *status = {};
  if (depth_map != nullptr) *depth_map = {};
  if (context == nullptr || output == nullptr || depth_map == nullptr) return false;
  try { return static_cast<backend::dx12::Context*>(context)->ReadCamera(epoch, sequence, output, status, depth_map); }
  catch (...) { return false; }
}

extern "C" __declspec(dllexport) void NexusTemporalDiscardCameraDx12(void* context, const backend::FrameDx12* frame) noexcept {
  if (context == nullptr || frame == nullptr) return;
  static_cast<backend::dx12::Context*>(context)->DiscardCamera(*frame);
}
extern "C" __declspec(dllexport) void NexusTemporalCommitCameraDx12(
    void* context, const backend::SubmittedDx12* submitted) noexcept {
  if (context == nullptr || submitted == nullptr || submitted->fence == nullptr || submitted->value == 0) return;
  try { static_cast<backend::dx12::Context*>(context)->CommitCamera(*submitted, true); }
  catch (...) {}
}

extern "C" __declspec(dllexport) void NexusTemporalCommitDx12(
    void* context, const renodx::addons::dlss5::temporal_backend::SubmittedDx12* submitted) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (context == nullptr || submitted == nullptr || submitted->fence == nullptr || submitted->value == 0
      || submitted->slot >= RING_SIZE) return;
  static_cast<dx12::Context*>(context)->Commit(*submitted);
}

extern "C" __declspec(dllexport) backend::ffx_pacing::Result NexusTemporalApplyFfxPacingDxgi(
    IDXGISwapChain4* frontend, uint64_t application_generation, const backend::ffx_pacing::Settings* settings,
    backend::ffx_pacing::Receipt* receipt) noexcept {
  namespace pacing = backend::ffx_pacing;
  namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
  if (receipt == nullptr) return pacing::Result::INVALID_SETTINGS;
  const auto request = pacing::UnavailableReceipt(application_generation, settings);
  *receipt = request;
  if (settings == nullptr || frontend == nullptr || application_generation == 0) return receipt->result;
  try {
    {
      namespace dx11 = backend::dx11_frontend;
      std::shared_lock lock(dx11::frontends_mutex);
      if (dx11::frontends.contains(frontend)) {
        return static_cast<dx11::Frontend*>(frontend)->ApplyFfxPacing(application_generation, request.requested, receipt);
      }
    }
    auto& registry = dxgi::frontend_registry;
    std::shared_lock lock(registry.mutex);
    if (std::find(registry.objects.begin(), registry.objects.end(), frontend) != registry.objects.end()) {
      return static_cast<dxgi::FrontendDx12*>(frontend)->ApplyFfxPacing(application_generation, request.requested, receipt);
    }
  } catch (...) {
  }
  return receipt->result;
}

extern "C" __declspec(dllexport) bool NexusTemporalAcceptedOutputDxgi(
    IDXGISwapChain4* frontend, HWND window, uint64_t generation, bool attached, double* fps) noexcept {
  namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
  namespace dx11 = backend::dx11_frontend;
  if (frontend == nullptr || generation == 0 || (fps == nullptr && window == nullptr)) return false;
  try {
    {
      std::shared_lock lock(dx11::frontends_mutex);
      if (dx11::frontends.contains(frontend)) {
        return static_cast<dx11::Frontend*>(frontend)->AcceptedOutput(window, generation, attached, fps);
      }
    }
    auto& registry = dxgi::frontend_registry;
    std::shared_lock lock(registry.mutex);
    if (std::find(registry.objects.begin(), registry.objects.end(), frontend) != registry.objects.end()) {
      return static_cast<dxgi::FrontendDx12*>(frontend)->AcceptedOutput(window, generation, attached, fps);
    }
  } catch (...) {
  }
  return false;
}

extern "C" __declspec(dllexport) double NexusTemporalReadDisplayedSampleDxgi(
    IDXGISwapChain4* frontend, HWND window, uint64_t generation, int64_t* sample_age_ns) noexcept {
  if (sample_age_ns != nullptr) *sample_age_ns = -1;
  namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
  namespace dx11 = backend::dx11_frontend;
  if (frontend == nullptr || window == nullptr || generation == 0) return 0.;
  try {
    {
      std::shared_lock lock(dx11::frontends_mutex);
      if (dx11::frontends.contains(frontend)) {
        return static_cast<dx11::Frontend*>(frontend)->ReadDisplayedRate(window, generation, sample_age_ns);
      }
    }
    auto& registry = dxgi::frontend_registry;
    std::shared_lock lock(registry.mutex);
    if (std::find(registry.objects.begin(), registry.objects.end(), frontend) != registry.objects.end()) {
      return static_cast<dxgi::FrontendDx12*>(frontend)->ReadDisplayedRate(window, generation, sample_age_ns);
    }
  } catch (...) {
  }
  return 0.;
}

extern "C" __declspec(dllexport) double NexusTemporalReadDisplayedRateDxgi(
    IDXGISwapChain4* frontend, HWND window, uint64_t generation) noexcept {
  return NexusTemporalReadDisplayedSampleDxgi(frontend, window, generation, nullptr);
}

extern "C" __declspec(dllexport) void NexusTemporalReadDisplayIntervalsDxgi(
    IDXGISwapChain4* frontend, HWND window, uint64_t generation,
    renodx::addons::dlss5::output_framerate::DisplayIntervals* intervals) noexcept {
  namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
  namespace dx11 = backend::dx11_frontend;
  if (intervals == nullptr) return;
  *intervals = {};
  if (frontend == nullptr || window == nullptr || generation == 0) return;
  try {
    {
      std::shared_lock lock(dx11::frontends_mutex);
      if (dx11::frontends.contains(frontend)) {
        *intervals = static_cast<dx11::Frontend*>(frontend)->ReadDisplayIntervals(window, generation);
        return;
      }
    }
    auto& registry = dxgi::frontend_registry;
    std::shared_lock lock(registry.mutex);
    if (std::find(registry.objects.begin(), registry.objects.end(), frontend) != registry.objects.end()) {
      *intervals = static_cast<dxgi::FrontendDx12*>(frontend)->ReadDisplayIntervals(window, generation);
    }
  } catch (...) {
  }
}

extern "C" __declspec(dllexport) void NexusTemporalRetainFrontendModule() noexcept {
  // Virtual COM calls can outlive a ReShade add-on registration. Keep one
  // reference to the module that implements them; individual windows still
  // release every device, buffer, and SDK context in their final Release.
  static const HMODULE frontend_code = [] {
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
        reinterpret_cast<LPCWSTR>(&NexusTemporalRetainFrontendModule), &module);
    return module;
  }();
  (void)frontend_code;
}
