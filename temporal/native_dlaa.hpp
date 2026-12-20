/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <windows.h>
#include <wrl/client.h>

#include <nvsdk_ngx.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "../brand.h"
#include "../direct_call.hpp"
#include "../sr/ngx_report.hpp"

namespace renodx::addons::dlss5::native_dlaa {

// SDK-facing types only. In particular, Core's Init_ProjectID export does not
// have the ABI of the SDK's Init_with_ProjectID entry point.
struct ApiDx12 {
  decltype(&NVSDK_NGX_D3D12_Init_with_ProjectID) initialize = nullptr;
  decltype(&NVSDK_NGX_D3D12_GetCapabilityParameters) capabilities = nullptr;
  decltype(&NVSDK_NGX_D3D12_AllocateParameters) allocate = nullptr;
  decltype(&NVSDK_NGX_D3D12_DestroyParameters) destroy_parameters = nullptr;
  decltype(&NVSDK_NGX_D3D12_GetScratchBufferSize) scratch_size = nullptr;
  decltype(&NVSDK_NGX_D3D12_CreateFeature) create = nullptr;
  decltype(&NVSDK_NGX_D3D12_EvaluateFeature) evaluate = nullptr;
  decltype(&NVSDK_NGX_D3D12_ReleaseFeature) release = nullptr;
  decltype(&NVSDK_NGX_D3D12_Shutdown1) shutdown_device = nullptr;

  static ApiDx12 Sdk() noexcept {
    return {.initialize = &NVSDK_NGX_D3D12_Init_with_ProjectID,
            .capabilities = &NVSDK_NGX_D3D12_GetCapabilityParameters,
            .allocate = &NVSDK_NGX_D3D12_AllocateParameters,
            .destroy_parameters = &NVSDK_NGX_D3D12_DestroyParameters,
            .scratch_size = &NVSDK_NGX_D3D12_GetScratchBufferSize,
            .create = &NVSDK_NGX_D3D12_CreateFeature,
            .evaluate = &NVSDK_NGX_D3D12_EvaluateFeature,
            .release = &NVSDK_NGX_D3D12_ReleaseFeature,
            .shutdown_device = &NVSDK_NGX_D3D12_Shutdown1};
  }

  // The session owner supplies a live, initialized official Core and retains
  // its image/device generation. No Core initializer ABI is inferred here.
  static ApiDx12 BorrowedCore(HMODULE module) noexcept {
    if (module == nullptr) return {};
    const auto symbol = [&](const char* name) { return GetProcAddress(module, name); };
    return {.capabilities = reinterpret_cast<decltype(capabilities)>(symbol("NVSDK_NGX_D3D12_GetCapabilityParameters")),
            .allocate = reinterpret_cast<decltype(allocate)>(symbol("NVSDK_NGX_D3D12_AllocateParameters")),
            .destroy_parameters = reinterpret_cast<decltype(destroy_parameters)>(symbol("NVSDK_NGX_D3D12_DestroyParameters")),
            .scratch_size = reinterpret_cast<decltype(scratch_size)>(symbol("NVSDK_NGX_D3D12_GetScratchBufferSize")),
            .create = reinterpret_cast<decltype(create)>(symbol("NVSDK_NGX_D3D12_CreateFeature")),
            .evaluate = reinterpret_cast<decltype(evaluate)>(symbol("NVSDK_NGX_D3D12_EvaluateFeature")),
            .release = reinterpret_cast<decltype(release)>(symbol("NVSDK_NGX_D3D12_ReleaseFeature"))};
  }
  explicit operator bool() const noexcept {
    return capabilities != nullptr && allocate != nullptr
           && destroy_parameters != nullptr && scratch_size != nullptr && create != nullptr
           && evaluate != nullptr && release != nullptr;
  }
};

enum class Result : uint8_t { READY,
                              REPEATED,
                              BUSY,
                              UNSUPPORTED,
                              INVALID_INPUT,
                              FAILED,
                              RELEASE_FAILED };
enum class SessionOwnership : uint8_t { BORROW_INITIALIZED_DEVICE,
                                        INITIALIZE_OWNED_DEVICE };

struct Status {
  Result result = Result::FAILED;
  NVSDK_NGX_Result sdk = NVSDK_NGX_Result_Fail;
  HRESULT hresult = S_OK;
  const char* reason = nullptr;

  // NGX consumes both handles and parameter maps even on a release
  // error. Other failures (e.g. no submission proof) still retain work.
  bool RetirementComplete() const noexcept {
    return result == Result::READY || result == Result::RELEASE_FAILED;
  }
};

using DeviceIdentityDx12 = const void* (*)(IUnknown*) noexcept;

struct InitializeDx12 {
  ID3D12Device* device = nullptr;
  const wchar_t* application_data = nullptr;
  const NVSDK_NGX_FeatureCommonInfo* feature_info = nullptr;
  SessionOwnership ownership = SessionOwnership::BORROW_INITIALIZED_DEVICE;
  DeviceIdentityDx12 identify_device = nullptr;
  bool (*may_initialize)() = nullptr;
  std::atomic<const char*>* startup_progress = nullptr;
  bool keep_initialized_device = false;
  const ApiDx12* initialize_if_missing = nullptr;
  std::optional<Status>* video_status = nullptr;
};

// This object's lifetime is owned by the NGX session coordinator, not an
// individual output. Borrowed sessions are never initialized or shut down here.
// Create may load SDK files: call before taking render/queue locks, not inline
// in the output callback. The source owner retains the device/session generation.
struct RuntimeDx12 {
  ApiDx12 api;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  uint32_t outputs = 0;
  bool initialized_here = false;
  DeviceIdentityDx12 identify_device = nullptr;
  const void* device_identity = nullptr;
  sr::RuntimeIdentity runtime_identity;
  sr::RuntimeIdentity video_identity;
  bool video_available = false;

  const void* Identity(IUnknown* object) const {
    if (object == nullptr) return nullptr;
    if (identify_device != nullptr) return identify_device(object);
    Microsoft::WRL::ComPtr<IUnknown> canonical;
    if (FAILED(object->QueryInterface(IID_PPV_ARGS(&canonical)))) return nullptr;
    return canonical.Get();
  }

  bool Owns(ID3D12DeviceChild* child) const {
    Microsoft::WRL::ComPtr<ID3D12Device> actual;
    return device_identity != nullptr && child != nullptr
           && SUCCEEDED(child->GetDevice(IID_PPV_ARGS(&actual))) && Identity(actual.Get()) == device_identity;
  }

  // Textures and queue points can cross the ReShade boundary. Descriptor
  // heaps cannot: NGX must record through the device face that created them.
  bool CanRecord(ID3D12GraphicsCommandList* commands) const {
    Microsoft::WRL::ComPtr<ID3D12Device> actual;
    return commands != nullptr && SUCCEEDED(commands->GetDevice(IID_PPV_ARGS(&actual))) && actual.Get() == device.Get();
  }

  static Status Create(const ApiDx12& api, const InitializeDx12& input, RuntimeDx12** output) {
    if (output == nullptr || *output != nullptr || !api || input.device == nullptr
        || (input.ownership == SessionOwnership::INITIALIZE_OWNED_DEVICE
            && (input.application_data == nullptr || api.initialize == nullptr || api.shutdown_device == nullptr))) {
      return {.result = Result::INVALID_INPUT, .reason = "invalid_runtime_request"};
    }
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    const auto progress = [&input](const char* stage) {
      if (input.startup_progress != nullptr) input.startup_progress->store(stage, std::memory_order_release);
    };
    if (input.ownership == SessionOwnership::INITIALIZE_OWNED_DEVICE && input.may_initialize != nullptr) {
      progress("checking_existing_sr_session");
      if (!input.may_initialize()) {
        // A translated source can resolve the newly loaded Core again
        // next frame. A DLAA-only borrower still needs a verified source.
        return {.result = input.initialize_if_missing != nullptr ? Result::BUSY : Result::UNSUPPORTED,
                .reason = "game_sr_session_unconfirmed"};
      }
    }
    auto* runtime = new (std::nothrow) RuntimeDx12{.api = api, .device = input.device, .identify_device = input.identify_device};
    if (runtime == nullptr) return {.reason = "runtime_allocation_failed"};
    runtime->device_identity = runtime->Identity(input.device);
    if (runtime->device_identity == nullptr) {
      delete runtime;
      return {.result = Result::INVALID_INPUT, .reason = "unknown_device_identity"};
    }
    NVSDK_NGX_Result result = NVSDK_NGX_Result_Success;
    sr::NgxLoadReport load(input.ownership == SessionOwnership::INITIALIZE_OWNED_DEVICE);
    if (input.ownership == SessionOwnership::INITIALIZE_OWNED_DEVICE) {
      progress("official_sr_initializing");
      // A self-assigned project GUID, not a title's numeric NVIDIA application ID.
      result = api.initialize("95f9bf23-1056-4aac-b5a7-da6e2644abf1", NVSDK_NGX_ENGINE_TYPE_CUSTOM,
                              NR_NEXUS_NAME, input.application_data, input.device,
                              input.feature_info, NVSDK_NGX_Version_API);
      runtime->initialized_here = NVSDK_NGX_SUCCEED(result);
    }
    NVSDK_NGX_Parameter* capability = nullptr;
    int available = 0;
    if (NVSDK_NGX_SUCCEED(result)) {
      progress("official_sr_querying_capabilities");
      result = api.capabilities(&capability);
    }
    // Shutdown1 can leave the Core image mapped. Only NotInitialized from
    // the public capability query permits an owner to start a new session.
    // Keep the serial NGX turn through the check and the public SDK Init.
    if (input.ownership == SessionOwnership::BORROW_INITIALIZED_DEVICE && input.initialize_if_missing != nullptr
        && result == NVSDK_NGX_Result_FAIL_NotInitialized && capability == nullptr) {
      delete runtime;
      auto request = input;
      request.ownership = SessionOwnership::INITIALIZE_OWNED_DEVICE;
      request.may_initialize = nullptr;
      request.initialize_if_missing = nullptr;
      return Create(*input.initialize_if_missing, request, output);
    }
    if (NVSDK_NGX_SUCCEED(result) && capability != nullptr) {
      // Availability and the optional per-feature failure code belong to
      // VSR, independent of the game's DLSS support on the same Core.
      int video = 0, init = 0;
      auto video_result = capability->Get("VSR.Available", &video);
      if (NVSDK_NGX_SUCCEED(capability->Get("VSR.FeatureInitResult", &init)) && NVSDK_NGX_FAILED(init)) {
        video_result = static_cast<NVSDK_NGX_Result>(init);
      }
      runtime->video_available = NVSDK_NGX_SUCCEED(video_result) && video != 0;
      if (runtime->video_available) runtime->video_identity = load.video;
      if (input.video_status != nullptr) {
        *input.video_status = Status{.result = (runtime->video_available ? Result::READY : Result::UNSUPPORTED),
                                     .sdk = video_result,
                                     .reason = (runtime->video_available ? nullptr : "official_vsr_unavailable")};
      }
      result = capability->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
      if (NVSDK_NGX_SUCCEED(result) && available != 0) {
        runtime->runtime_identity = sr::ResolveRuntime(capability, load.runtime);
      }
    }
    if (capability != nullptr) {
      api.destroy_parameters(capability);
    }
    if (NVSDK_NGX_FAILED(result) || available == 0) {
      if (runtime->video_available || (runtime->initialized_here && input.keep_initialized_device)) {
        // A VSR-only session and private bridge NR both need the device
        // to stay alive even though ordinary SR readers see UNSUPPORTED.
        *output = runtime;
      } else {
        if (runtime->initialized_here) {
          progress("official_sr_releasing_failed_startup");
          api.shutdown_device(input.device);
        }
        delete runtime;
      }
      return {.result = Result::UNSUPPORTED, .sdk = result, .reason = "official_sr_unavailable"};
    }
    *output = runtime;
    return {.result = Result::READY, .sdk = result};
  }

  static Status Destroy(RuntimeDx12** value) {
    if (value == nullptr || *value == nullptr) return {.result = Result::READY, .sdk = NVSDK_NGX_Result_Success};
    auto* runtime = *value;
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    if (runtime->outputs != 0) return {.result = Result::BUSY, .reason = "outputs_still_owned"};
    const auto result = (runtime->initialized_here ? runtime->api.shutdown_device(runtime->device.Get())
                                                   : NVSDK_NGX_Result_Success);
    if (NVSDK_NGX_FAILED(result)) return {.sdk = result, .reason = "device_shutdown_failed"};
    delete runtime;
    *value = nullptr;
    return {.result = Result::READY, .sdk = result};
  }
};

struct ConfigurationDx12 {
  uint32_t width = 0, height = 0;
  bool hdr = true;
  bool depth_inverted = true;
  bool motion_low_resolution = false;
  bool motion_includes_jitter = false;
  bool auto_exposure = true;
  bool operator==(const ConfigurationDx12&) const = default;
};

struct PrepareFeatureDx12 {
  ID3D12GraphicsCommandList* commands = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12CommandAllocator* allocator = nullptr;
  uint64_t recording = 0;
};

struct PrepareRecordDx12 {
  Status status;
  bool needs_resolution = false;
};

// The source owner supplies SDK-readable input states and a UAV output; it
// restores its command state and preserves original alpha when delivering RGB.
struct FrameDx12 {
  ID3D12GraphicsCommandList* commands = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Resource* color = nullptr;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* output = nullptr;
  ID3D12Resource* exposure = nullptr;
  ID3D12Resource* bias_current_color = nullptr;
  uint64_t generation = 0, sequence = 0, recording = 0;
  uint32_t color_x = 0, color_y = 0, motion_x = 0, motion_y = 0;
  uint32_t depth_x = 0, depth_y = 0, output_x = 0, output_y = 0;
  uint32_t bias_x = 0, bias_y = 0;
  // Nexus normalized UV motion uses the original source texture dimensions,
  // not the analysis-grid or cropped-view dimensions, as these two scales.
  float motion_scale_x = 1.f, motion_scale_y = 1.f;
  float jitter_x = 0.f, jitter_y = 0.f;
  float pre_exposure = 1.f, exposure_scale = 1.f;
  float delta_ms = 0.f;
  bool reset = false;
};

// The output owner serializes this context. It calls Commit for the real submission and retires each
// recording only when it can no longer be executed. No CPU GPU wait is used.
struct ContextDx12 {
  RuntimeDx12* runtime = nullptr;
  ConfigurationDx12 configuration;
  NVSDK_NGX_Parameter* parameters = nullptr;
  NVSDK_NGX_Handle* feature = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> scratch;
  size_t scratch_bytes = 0;
  bool scratch_ready = false;
  struct Completion {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t value = 0;
  };
  struct Use {
    uint64_t recording = 0, generation = 0, sequence = 0;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> resources;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    std::vector<Completion> completions;
    bool replayable = true, evaluated = false;
  };
  std::vector<Use> uses;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> last_queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> last_fence;
  uint64_t last_value = 0, generation = 0, sequence = 0, pending = 0;
  bool reset_pending = true, pending_created = false;
  struct Preparation {
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Completion completion;
    bool succeeded = false;
  } preparation;
  bool prepared_feature_committed = false;

  enum class ScratchAllocation { INLINE, DEFER_TO_OWNER };

  template <typename Configure = std::nullptr_t>
  static Status Create(RuntimeDx12* runtime, const ConfigurationDx12& configuration, ContextDx12** output,
                       ScratchAllocation allocation = ScratchAllocation::INLINE, Configure configure = nullptr) {
    if (runtime == nullptr || output == nullptr || *output != nullptr
        || configuration.width == 0 || configuration.height == 0) {
      return {.result = Result::INVALID_INPUT, .reason = "invalid_output_request"};
    }
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    auto* context = new (std::nothrow) ContextDx12{.runtime = runtime, .configuration = configuration};
    if (context == nullptr) return {.reason = "context_allocation_failed"};
    auto result = runtime->api.allocate(&context->parameters);
    if (NVSDK_NGX_FAILED(result) || context->parameters == nullptr) {
      if (context->parameters != nullptr) {
        runtime->api.destroy_parameters(context->parameters);
      }
      delete context;
      return {.sdk = result, .reason = "parameter_allocation_failed"};
    }
    auto* parameters = context->parameters;
    parameters->Set(NVSDK_NGX_Parameter_Width, configuration.width);
    parameters->Set(NVSDK_NGX_Parameter_Height, configuration.height);
    parameters->Set(NVSDK_NGX_Parameter_OutWidth, configuration.width);
    parameters->Set(NVSDK_NGX_Parameter_OutHeight, configuration.height);
    parameters->Set(NVSDK_NGX_Parameter_PerfQualityValue, int(NVSDK_NGX_PerfQuality_Value_DLAA));
    parameters->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
    parameters->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 1);
    int flags = 0;
    if (configuration.hdr) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
    }
    if (configuration.depth_inverted) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    }
    if (configuration.motion_low_resolution) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
    }
    if (configuration.motion_includes_jitter) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
    }
    if (configuration.auto_exposure) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    }
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, flags);
    // A replacement SR source supplies its target extent and quality before
    // the SDK sizes scratch. Estimated-motion DLAA retains the 1:1 defaults.
    if constexpr (!std::is_same_v<Configure, std::nullptr_t>) {
      configure(parameters);
    }
    result = runtime->api.scratch_size(NVSDK_NGX_Feature_SuperSampling, parameters, &context->scratch_bytes);
    if (NVSDK_NGX_FAILED(result)) {
      runtime->api.destroy_parameters(parameters);
      delete context;
      return {.sdk = result, .reason = "scratch_allocation_failed"};
    }
    if (allocation == ScratchAllocation::INLINE) {
      const auto prepared = context->AllocateScratch();
      if (prepared.result != Result::READY) {
        runtime->api.destroy_parameters(parameters);
        delete context;
        return prepared;
      }
    }
    ++runtime->outputs;
    *output = context;
    return {.result = Result::READY, .sdk = result};
  }

  // This touches only the owner's D3D12 device, not the SDK parameter object.
  // A prepared worker can run this after leaving the process-wide NGX turn.
  Status AllocateScratch() {
    if (scratch_ready) return {.result = Result::READY, .sdk = NVSDK_NGX_Result_Success};
    if (scratch_bytes != 0) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC description{
          .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = scratch_bytes, .Height = 1, .DepthOrArraySize = 1,
          .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
          .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      const auto hr = runtime->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&scratch));
      if (FAILED(hr)) return {.sdk = NVSDK_NGX_Result_Success, .hresult = hr, .reason = "scratch_allocation_failed"};
    }
    scratch_ready = true;
    return {.result = Result::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  // The owner opens a one-shot DIRECT list using this allocator, exclusively
  // records creation, and resolves it after real submission or actual discard.
  // Feature creation neither binds scene resources nor consumes history.
  PrepareRecordDx12 PrepareFeature(const PrepareFeatureDx12& input) {
    if (pending != 0) {
      return {.status = {.result = Result::BUSY, .reason = "previous_recording_not_resolved"}};
    }
    if (input.recording == 0 || !runtime->CanRecord(input.commands) || !runtime->Owns(input.queue)
        || !runtime->Owns(input.allocator) || input.commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT
        || input.queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || std::any_of(uses.begin(), uses.end(), [&](const Use& use) { return use.recording == input.recording; })) {
      return {.status = {.result = Result::INVALID_INPUT, .reason = "invalid_feature_preparation"}};
    }
    if (feature != nullptr) {
      return {.status = {.result = Result::REPEATED, .sdk = NVSDK_NGX_Result_Success, .reason = "feature_already_created"}};
    }
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.status = {.result = Result::BUSY, .reason = "ngx_busy"}};
    const DirectCallScope direct;
    preparation = {.commands = input.commands, .allocator = input.allocator, .queue = input.queue};
    pending = input.recording;
    pending_created = true;
    const auto status = RecordFeatureCreate(input.commands);
    preparation.succeeded = status.result == Result::READY;
    return {.status = status, .needs_resolution = true};
  }

  // The owner calls this only after ExecuteCommandLists of this exact list
  // and a successful Signal on that same queue. It must not replay or reset
  // the allocator until completion. Before Execute, a canceled or rejected
  // preparation must instead be discarded after the actual list reset.
  bool CommitPreparation(uint64_t recording, ID3D12GraphicsCommandList* commands, ID3D12CommandQueue* queue,
                         ID3D12Fence* fence, uint64_t value) {
    if (recording == 0 || recording != pending || commands == nullptr || queue == nullptr
        || value == 0 || !runtime->Owns(fence)) return false;
    if (!preparation.succeeded || preparation.completion.fence != nullptr
        || preparation.commands.Get() != commands || preparation.queue.Get() != queue) return false;
    preparation.completion = {.fence = fence, .value = value};
    last_queue = queue;
    last_fence = fence;
    last_value = value;
    pending = 0;
    pending_created = false;
    prepared_feature_committed = true;
    Collect();
    return true;
  }

  bool PreparedFor(RuntimeDx12* owner, const ConfigurationDx12& expected, ID3D12CommandQueue* queue) const {
    return prepared_feature_committed && feature != nullptr && pending == 0 && generation == 0 && sequence == 0
           && runtime == owner && configuration == expected && last_queue.Get() == queue;
  }

  Status Record(const FrameDx12& frame) {
    if (pending != 0) return {.result = Result::BUSY, .reason = "previous_recording_not_resolved"};
    if (frame.commands == nullptr || frame.queue == nullptr || frame.color == nullptr || frame.motion == nullptr
        || frame.depth == nullptr || frame.output == nullptr || frame.generation == 0 || frame.sequence == 0
        || frame.recording == 0 || frame.color == frame.output
        || !std::isfinite(frame.motion_scale_x) || !std::isfinite(frame.motion_scale_y)
        || frame.motion_scale_x == 0.f || frame.motion_scale_y == 0.f
        || !std::isfinite(frame.jitter_x) || !std::isfinite(frame.jitter_y)
        || !std::isfinite(frame.pre_exposure) || frame.pre_exposure <= 0.f
        || !std::isfinite(frame.exposure_scale) || frame.exposure_scale <= 0.f
        || !std::isfinite(frame.delta_ms) || frame.delta_ms < 0.f) {
      return {.result = Result::INVALID_INPUT, .reason = "invalid_frame"};
    }
    if (generation == 0 && prepared_feature_committed && frame.queue != last_queue.Get()) {
      return {.result = Result::INVALID_INPUT, .reason = "feature_preparation_queue_mismatch"};
    }
    if (frame.generation == generation && frame.sequence == sequence) {
      return {.result = Result::REPEATED, .sdk = NVSDK_NGX_Result_Success, .reason = "same_source_frame"};
    }
    if (std::any_of(uses.begin(), uses.end(), [&](const Use& use) { return use.recording == frame.recording; })) {
      return {.result = Result::INVALID_INPUT, .reason = "recording_identity_reused"};
    }
    const auto fits = [&](ID3D12Resource* resource, uint32_t x, uint32_t y, bool low_resolution) {
      if (!runtime->Owns(resource)) return false;
      const auto desc = resource->GetDesc();
      return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1
             && desc.DepthOrArraySize == 1 && desc.MipLevels >= 1
             && (low_resolution ? desc.Width > x && desc.Height > y
                                : desc.Width >= uint64_t(x) + configuration.width
                                      && uint64_t(desc.Height) >= uint64_t(y) + configuration.height);
    };
    if (!fits(frame.color, frame.color_x, frame.color_y, false)
        || !fits(frame.depth, frame.depth_x, frame.depth_y, false)
        || !fits(frame.motion, frame.motion_x, frame.motion_y, configuration.motion_low_resolution)
        || !fits(frame.output, frame.output_x, frame.output_y, false)
        || (frame.output->GetDesc().Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) {
      return {.result = Result::INVALID_INPUT, .reason = "resource_device_or_region_mismatch"};
    }
    if (!runtime->CanRecord(frame.commands) || !runtime->Owns(frame.queue)) {
      return {.result = Result::INVALID_INPUT, .reason = "recording_device_mismatch"};
    }
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    if (last_queue != nullptr && last_queue.Get() != frame.queue && last_fence != nullptr) {
      const auto hr = frame.queue->Wait(last_fence.Get(), last_value);
      if (FAILED(hr)) return {.hresult = hr, .reason = "history_queue_order_failed"};
    }
    uses.push_back({.recording = frame.recording, .generation = frame.generation, .sequence = frame.sequence, .resources = {frame.color, frame.motion, frame.depth, frame.output}, .queue = frame.queue});
    if (frame.exposure != nullptr) {
      uses.back().resources.emplace_back(frame.exposure);
    }
    if (frame.bias_current_color != nullptr) {
      uses.back().resources.emplace_back(frame.bias_current_color);
    }
    pending = frame.recording;
    last_queue = frame.queue;
    pending_created = feature == nullptr;
    if (feature == nullptr) {
      const auto created = RecordFeatureCreate(frame.commands);
      if (created.result != Result::READY) {
        reset_pending = true;
        return created;
      }
    }
    const auto result = EvaluateFeature(frame, configuration.width, configuration.height,
        reset_pending || frame.reset || frame.generation != generation || frame.sequence != sequence + 1);
    uses.back().evaluated = NVSDK_NGX_SUCCEED(result);
    reset_pending = NVSDK_NGX_FAILED(result);
    return {.result = (NVSDK_NGX_SUCCEED(result) ? Result::READY : Result::FAILED),
            .sdk = result,
            .reason = (NVSDK_NGX_SUCCEED(result) ? nullptr : "evaluate_feature_failed")};
  }

  // The caller owns synchronization and recording lifetime. Game-supplied
  // SR lists use the submission tracker and go through the normal NGX hooks.
  NVSDK_NGX_Result EvaluateFeature(const FrameDx12& frame, uint32_t width, uint32_t height, bool reset) {
    parameters->Set(NVSDK_NGX_Parameter_Color, frame.color);
    parameters->Set(NVSDK_NGX_Parameter_Output, frame.output);
    parameters->Set(NVSDK_NGX_Parameter_MotionVectors, frame.motion);
    parameters->Set(NVSDK_NGX_Parameter_Depth, frame.depth);
    parameters->Set(NVSDK_NGX_Parameter_ExposureTexture, frame.exposure);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask, frame.bias_current_color);
    parameters->Set(NVSDK_NGX_Parameter_MV_Scale_X, frame.motion_scale_x);
    parameters->Set(NVSDK_NGX_Parameter_MV_Scale_Y, frame.motion_scale_y);
    parameters->Set(NVSDK_NGX_Parameter_Jitter_Offset_X, frame.jitter_x);
    parameters->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, frame.jitter_y);
    parameters->Set(NVSDK_NGX_Parameter_Sharpness, 0.f);
    parameters->Set(NVSDK_NGX_Parameter_Reset, int(reset));
    parameters->Set(NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, frame.delta_ms);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, frame.pre_exposure);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, frame.exposure_scale);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, frame.color_x);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, frame.color_y);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, frame.motion_x);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, frame.motion_y);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, frame.depth_x);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, frame.depth_y);
    if (frame.bias_current_color != nullptr) {
      parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_SubrectBase_X, frame.bias_x);
      parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_SubrectBase_Y, frame.bias_y);
    }
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, frame.output_x);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y, frame.output_y);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, width);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, height);
    return runtime->api.evaluate(frame.commands, feature, parameters, nullptr);
  }

  // Every real submission, including a replay, supplies its own completion.
  // A failed Record may already have recorded SDK creation commands.
  bool Commit(uint64_t recording, ID3D12Fence* fence, uint64_t value, bool replayable = true) {
    if (recording == 0 || fence == nullptr || value == 0) return false;
    if (!runtime->Owns(fence)) return false;
    const auto use = std::find_if(uses.begin(), uses.end(), [&](const Use& entry) { return entry.recording == recording; });
    // Closing a recording is final even while its submitted GPU work is in flight.
    if (use == uses.end() || !use->replayable || (recording != pending && use->completions.empty())) return false;
    use->completions.push_back({.fence = fence, .value = value});
    use->replayable = replayable;
    last_queue = use->queue;
    last_fence = fence;
    last_value = value;
    if (recording == pending) {
      if (use->evaluated) {
        generation = use->generation;
        sequence = use->sequence;
      } else {
        reset_pending = true;
      }
      pending = 0;
      pending_created = false;
    } else {
      // Re-executing old SDK commands can advance GPU history without a new
      // application source. The next real evaluation must start fresh.
      reset_pending = true;
    }
    Collect();
    return true;
  }
  // Call only after the owner has discarded/reset this unsubmitted list.
  Status Discard(uint64_t recording) {
    if (pending == 0 || recording != pending) return {.result = Result::INVALID_INPUT, .reason = "no_pending_recording"};
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    const auto released = (pending_created && feature != nullptr
                               ? runtime->api.release(std::exchange(feature, nullptr))
                               : NVSDK_NGX_Result_Success);
    if (preparation.commands != nullptr && preparation.completion.fence == nullptr) {
      preparation = {};
    } else {
      std::erase_if(uses, [&](const Use& use) { return use.recording == recording; });
      reset_pending = true;
    }
    pending = 0;
    pending_created = false;
    if (NVSDK_NGX_FAILED(released)) {
      return {.result = Result::RELEASE_FAILED, .sdk = released, .reason = "unsubmitted_feature_release_failed"};
    }
    return {.result = Result::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  bool RetireRecording(uint64_t recording) {
    const auto use = std::find_if(uses.begin(), uses.end(), [&](const Use& entry) { return entry.recording == recording; });
    if (use == uses.end() || use->completions.empty()) return false;
    use->replayable = false;
    Collect();
    return true;
  }

  void Collect() {
    if (preparation.completion.fence != nullptr
        && preparation.completion.fence->GetCompletedValue() >= preparation.completion.value) {
      preparation = {};
    }
    std::erase_if(uses, [](const Use& use) {
      return !use.replayable && !use.completions.empty()
             && std::all_of(use.completions.begin(), use.completions.end(), [](const Completion& completion) {
                  return completion.fence->GetCompletedValue() >= completion.value;
                });
    });
  }

  void Reset() noexcept { reset_pending = true; }

  static Status Destroy(ContextDx12** value) {
    if (value == nullptr || *value == nullptr) return {.result = Result::READY, .sdk = NVSDK_NGX_Result_Success};
    auto* context = *value;
    context->Collect();
    if (context->pending != 0 || context->preparation.commands != nullptr || !context->uses.empty()) {
      return {.result = Result::BUSY, .reason = "recording_or_gpu_still_owned"};
    }
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = Result::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    // Handoff is final at the call, not at a successful return. Always
    // hand back the parameter map even if releasing the feature failed.
    *value = nullptr;
    const auto released = (context->feature != nullptr
                               ? context->runtime->api.release(std::exchange(context->feature, nullptr))
                               : NVSDK_NGX_Result_Success);
    const auto result = context->runtime->api.destroy_parameters(std::exchange(context->parameters, nullptr));
    --context->runtime->outputs;
    delete context;
    if (NVSDK_NGX_FAILED(released)) {
      return {.result = Result::RELEASE_FAILED, .sdk = released,
              .reason = NVSDK_NGX_FAILED(result) ? "feature_and_parameter_release_failed" : "feature_release_failed"};
    }
    if (NVSDK_NGX_FAILED(result)) {
      return {.result = Result::RELEASE_FAILED, .sdk = result, .reason = "parameter_release_failed"};
    }
    return {.result = Result::READY, .sdk = result};
  }

  Status RecordFeatureCreate(ID3D12GraphicsCommandList* commands) {
    if (!scratch_ready) return {.result = Result::INVALID_INPUT, .reason = "feature_scratch_not_ready"};
    parameters->Set(NVSDK_NGX_Parameter_Scratch, scratch.Get());
    parameters->Set(NVSDK_NGX_Parameter_Scratch_SizeInBytes, static_cast<unsigned long long>(scratch_bytes));
    const auto result = runtime->api.create(commands, NVSDK_NGX_Feature_SuperSampling, parameters, &feature);
    if (NVSDK_NGX_FAILED(result) || feature == nullptr) return {.sdk = result, .reason = "create_feature_failed"};
    return {.result = Result::READY, .sdk = result};
  }
};

}  // namespace renodx::addons::dlss5::native_dlaa
