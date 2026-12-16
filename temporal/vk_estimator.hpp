/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "../temporal_backend_api.hpp"
#include "vk_native_guides.hpp"

namespace renodx::addons::dlss5::temporal_backend::vulkan {

struct EstimatorApi {
  CreateDx12Fn create = nullptr;
  RecordDx12Fn record = nullptr;
  CommitDx12Fn commit = nullptr;
  DestroyDx12Fn destroy = nullptr;
  StageNvofDx12Fn stage_nvof = nullptr;
  DiscardNvofDx12Fn discard_nvof = nullptr;
  RecordWithMotionSourceDx12Fn record_motion_source = nullptr;
  StageNvofTunedDx12Fn stage_nvof_tuned = nullptr;
  StageNvofWithAnalysisDx12Fn stage_nvof_analysis = nullptr;
  RecordAmdFlowDx12Fn record_amd_flow = nullptr;
  RecordSharedGuidesDx12Fn record_shared_guides = nullptr;  // Resolved depth export.
  EnqueueStandaloneEstimateDx12Fn enqueue_standalone_estimate = nullptr;
  CreateDx12Fn create_native_guides = nullptr;
  RecordWithMotionSourceDx12Fn record_native_guides = nullptr;
};

// For resolved depth, the model entries describe the candidate given to the GPU selector.
enum class DepthSource : uint8_t { UNAVAILABLE, NATIVE, FIXED_PLANE, FALLBACK_PLANE, CURRENT_MODEL, INTERMITTENT };

struct DepthUse {
  DepthPolicy policy = DepthPolicy::INTERMITTENT;
  DepthSource source = DepthSource::UNAVAILABLE;
  const char* unavailable_reason = nullptr;
};

struct EstimatedMotionReceipt {
  Guides guides;
  MotionSourceDx12 source = MotionSourceDx12::UNAVAILABLE;
  AmdAnalysisUse amd_analysis;
};

struct EstimateReceipt {
  Guides guides;
  OutputDx12 dx12;
  NvofOutcomeDx12 nvof;
  NvofSettingsReceiptDx12 nvof_settings;
  AmdAnalysisUse amd_analysis;
  MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
  uint64_t completion_value = 0;
  bool source_submitted = false;
  bool guides_submitted = false;
  bool native_motion = false, native_depth = false;
  EstimatedMotionReceipt dlaa;
  DepthUse depth;
};

struct EstimatorSlot {
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands, capture_commands, depth_copy_commands;
  VkCommandBuffer source_commands = VK_NULL_HANDLE, guide_commands = VK_NULL_HANDLE;
  VkFence source_complete = VK_NULL_HANDLE, guides_complete = VK_NULL_HANDLE;
  NativeGuideTransfer native_motion, native_depth;
  uint64_t dx12_value = 0;
  bool source_submitted = false, guides_submitted = false;
  bool dlaa_motion_imported = false;
};

struct Estimator {
  InteropDevice device;
  EstimatorApi api;
  void* context = nullptr;
  CreateDx12 create_info;
  AnalysisExtent requested_analysis;
  std::optional<AnalysisExtent> attempted_analysis;
  bool context_can_estimate = false;
  struct RetiredContext {
    void* native = nullptr;
    uint64_t value = 0;
  };
  RetiredContext retired;
  RetiredContext retired_dlaa;
  void* dlaa_context = nullptr;
  uint64_t dlaa_generation = 0, dlaa_sequence = 0;
  std::unique_ptr<SharedBuffer> dlaa_motion_buffer;
  VkExtent2D extent{};
  VkFormat source_format = VK_FORMAT_UNDEFINED;
  DXGI_FORMAT dx12_format = DXGI_FORMAT_UNKNOWN;
  VkQueue graphics_queue = VK_NULL_HANDLE;
  uint32_t queue_family = UINT32_MAX;
  VkCommandPool pool = VK_NULL_HANDLE;
  std::array<EstimatorSlot, RING_SIZE> slots;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12Resource> color;
  struct SourceTransfer {
    std::unique_ptr<SharedBuffer> buffer;
    uint64_t read_complete = 0;
  };
  std::vector<SourceTransfer> source_transfers;
  uint64_t source_bytes = 0;
  std::unique_ptr<SharedBuffer> motion_buffer, depth_buffer, confidence_buffer;
  VkImage submitted_confidence = VK_NULL_HANDLE;
  std::unique_ptr<SharedFence> source_ready, guides_ready;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT source_footprint{}, motion_footprint{}, depth_footprint{};
  PFN_vkCreateCommandPool create_pool = nullptr;
  PFN_vkDestroyCommandPool destroy_pool = nullptr;
  PFN_vkAllocateCommandBuffers allocate_commands = nullptr;
  PFN_vkBeginCommandBuffer begin = nullptr;
  PFN_vkEndCommandBuffer end = nullptr;
  PFN_vkResetCommandBuffer reset = nullptr;
  PFN_vkCreateFence create_fence = nullptr;
  PFN_vkDestroyFence destroy_fence = nullptr;
  PFN_vkResetFences reset_fences = nullptr;
  PFN_vkWaitForFences wait_fences = nullptr;
  PFN_vkGetFenceStatus fence_status = nullptr;
  PFN_vkQueueSubmit submit = nullptr;
  PFN_vkCmdPipelineBarrier barrier = nullptr;
  PFN_vkCmdCopyImageToBuffer image_to_buffer = nullptr;
  PFN_vkCmdCopyBuffer copy_buffer = nullptr;
  PFN_vkCmdCopyBufferToImage buffer_to_image = nullptr;
  PFN_vkCmdClearColorImage clear_image = nullptr;
  uint64_t next_value = 0, unsignaled_value = 0;
  bool failed = false;
  HANDLE event = nullptr;

  Estimator(const Device& native, const EstimatorApi& functions, VkQueue game_queue,
      VkExtent2D size, VkFormat format, Shader shader, const wchar_t* assets,
      std::unique_ptr<InteropDevice> prepared_device = nullptr, InteropDevice::UnwrapDevice unwrap = nullptr,
      AmdAnalysisSettings settings = {}, AnalysisExtent active = {}, bool allow_estimation = true)
      : device(prepared_device != nullptr ? std::move(*prepared_device) : InteropDevice(native, unwrap)),
        api(functions), extent(size), source_format(format), graphics_queue(game_queue), queue_family(native.queue_family) {
    const auto create = (allow_estimation ? api.create : api.create_native_guides);
    if (extent.width == 0 || extent.height == 0 || api.create == nullptr || api.record == nullptr
        || api.commit == nullptr || api.destroy == nullptr || create == nullptr
        || (!allow_estimation && api.record_native_guides == nullptr)
        || graphics_queue == VK_NULL_HANDLE || queue_family == UINT32_MAX) {
      throw std::runtime_error("Invalid Vulkan estimator producer or backend contract");
    }
    switch (source_format) {
      case VK_FORMAT_R8G8B8A8_UNORM:
      case VK_FORMAT_R8G8B8A8_SRGB: dx12_format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
      case VK_FORMAT_B8G8R8A8_UNORM:
      case VK_FORMAT_B8G8R8A8_SRGB: dx12_format = DXGI_FORMAT_B8G8R8A8_UNORM; break;
      case VK_FORMAT_A2B10G10R10_UNORM_PACK32: dx12_format = DXGI_FORMAT_R10G10B10A2_UNORM; break;
      case VK_FORMAT_R16G16B16A16_SFLOAT: dx12_format = DXGI_FORMAT_R16G16B16A16_FLOAT; break;
      default: throw std::runtime_error("Vulkan source wire format has no matching D3D12 analysis format");
    }
    const auto get = [&](const char* name) { return native.device_proc(native.device, name); };
    create_pool = reinterpret_cast<PFN_vkCreateCommandPool>(get("vkCreateCommandPool"));
    destroy_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(get("vkDestroyCommandPool"));
    allocate_commands = reinterpret_cast<PFN_vkAllocateCommandBuffers>(get("vkAllocateCommandBuffers"));
    begin = reinterpret_cast<PFN_vkBeginCommandBuffer>(get("vkBeginCommandBuffer"));
    end = reinterpret_cast<PFN_vkEndCommandBuffer>(get("vkEndCommandBuffer"));
    reset = reinterpret_cast<PFN_vkResetCommandBuffer>(get("vkResetCommandBuffer"));
    create_fence = reinterpret_cast<PFN_vkCreateFence>(get("vkCreateFence"));
    destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(get("vkDestroyFence"));
    reset_fences = reinterpret_cast<PFN_vkResetFences>(get("vkResetFences"));
    wait_fences = reinterpret_cast<PFN_vkWaitForFences>(get("vkWaitForFences"));
    fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(get("vkGetFenceStatus"));
    submit = reinterpret_cast<PFN_vkQueueSubmit>(get("vkQueueSubmit"));
    barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(get("vkCmdPipelineBarrier"));
    image_to_buffer = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(get("vkCmdCopyImageToBuffer"));
    copy_buffer = reinterpret_cast<PFN_vkCmdCopyBuffer>(get("vkCmdCopyBuffer"));
    buffer_to_image = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(get("vkCmdCopyBufferToImage"));
    clear_image = reinterpret_cast<PFN_vkCmdClearColorImage>(get("vkCmdClearColorImage"));
    if (!create_pool || !destroy_pool || !allocate_commands || !begin || !end || !reset || !create_fence || !destroy_fence
        || !reset_fences || !wait_fences || !fence_status || !submit || !barrier || !image_to_buffer || !buffer_to_image || !clear_image) {
      throw std::runtime_error("Vulkan estimator command dispatch incomplete");
    }
    const D3D12_COMMAND_QUEUE_DESC queue_description{};
    if (FAILED(device.dx12->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&queue)))) throw std::runtime_error("Vulkan estimator D3D12 queue failed");
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = extent.width, .Height = extent.height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = dx12_format, .SampleDesc = {1, 0}};
    if (FAILED(device.dx12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&color)))) throw std::runtime_error("Vulkan estimator source texture failed");
    uint64_t bytes = 0;
    device.dx12->GetCopyableFootprints(&description, 0, 1, 0, &source_footprint, nullptr, nullptr, &bytes);
    source_bytes = bytes;
    description.Format = DXGI_FORMAT_R16G16_FLOAT;
    device.dx12->GetCopyableFootprints(&description, 0, 1, 0, &motion_footprint, nullptr, nullptr, &bytes);
    motion_buffer = std::make_unique<SharedBuffer>(&device, bytes);
    description.Format = DXGI_FORMAT_R16_FLOAT;
    device.dx12->GetCopyableFootprints(&description, 0, 1, 0, &depth_footprint, nullptr, nullptr, &bytes);
    depth_buffer = std::make_unique<SharedBuffer>(&device, bytes);
    source_ready = std::make_unique<SharedFence>(&device);
    guides_ready = std::make_unique<SharedFence>(&device);
    try {
    const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = queue_family};
    if (create_pool(native.device, &pool_info, nullptr, &pool) != VK_SUCCESS) throw std::runtime_error("Vulkan estimator pool failed");
    for (auto& slot : slots) {
      const VkCommandBufferAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
          .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
      const VkFenceCreateInfo fence_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
      if (allocate_commands(native.device, &allocation, &slot.source_commands) != VK_SUCCESS
          || allocate_commands(native.device, &allocation, &slot.guide_commands) != VK_SUCCESS
          || create_fence(native.device, &fence_info, nullptr, &slot.source_complete) != VK_SUCCESS
          || create_fence(native.device, &fence_info, nullptr, &slot.guides_complete) != VK_SUCCESS
          || FAILED(device.dx12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device.dx12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close())) throw std::runtime_error("Vulkan estimator submission ring failed");
    }
    event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (event == nullptr) throw std::runtime_error("Vulkan estimator completion event failed");
    requested_analysis = AmdAnalysisExtent(extent.width, extent.height, settings, active);
    if (allow_estimation) {
      attempted_analysis = requested_analysis;
    }
    create_info = {.device = device.dx12.Get(), .width = extent.width, .height = extent.height,
        .analysis_width = requested_analysis.width, .analysis_height = requested_analysis.height,
        .format = dx12_format, .guides_shader = shader, .asset_directory = assets, .normalize_native_depth = true};
    if (create(&create_info, &context) != Result::READY && allow_estimation) {
      const auto standard = AmdAnalysisExtent(extent.width, extent.height);
      if (standard != requested_analysis) {
        create_info.analysis_width = standard.width;
        create_info.analysis_height = standard.height;
        api.create(&create_info, &context);
      }
    }
    if (context == nullptr) throw std::runtime_error("Vulkan shared AMD estimator unavailable");
    context_can_estimate = allow_estimation;
    } catch (...) { Retire(); throw; }
  }
  Estimator(const Estimator&) = delete;
  Estimator& operator=(const Estimator&) = delete;

  ~Estimator() { Retire(); }

  void Retire() {
    for (auto& slot : slots) {
      if (slot.source_submitted) wait_fences(device.native.device, 1, &slot.source_complete, VK_TRUE, UINT64_MAX);
      if (slot.guides_submitted) wait_fences(device.native.device, 1, &slot.guides_complete, VK_TRUE, UINT64_MAX);
      if (slot.source_complete != VK_NULL_HANDLE) destroy_fence(device.native.device, slot.source_complete, nullptr);
      if (slot.guides_complete != VK_NULL_HANDLE) destroy_fence(device.native.device, slot.guides_complete, nullptr);
      slot.source_complete = slot.guides_complete = VK_NULL_HANDLE;
      slot.source_submitted = slot.guides_submitted = false;
    }
    // ExecuteCommandLists has no return status. If its following signal failed,
    // try to place a real retirement point on this private D3D12 queue.
    if (unsignaled_value != 0 && SUCCEEDED(device.dx12->GetDeviceRemovedReason())
        && SUCCEEDED(queue->Signal(guides_ready->dx12.Get(), unsignaled_value))) {
      next_value = unsignaled_value;
    }
    if (guides_ready != nullptr && next_value != 0 && guides_ready->dx12->GetCompletedValue() < next_value && event != nullptr) {
      if (SUCCEEDED(guides_ready->dx12->SetEventOnCompletion(next_value, event))) WaitForSingleObject(event, INFINITE);
    }
    if (retired.native != nullptr) {
      api.destroy(retired.native);
      retired = {};
    }
    if (context != nullptr) api.destroy(context);
    if (dlaa_context != nullptr) api.destroy(dlaa_context);
    if (retired_dlaa.native != nullptr) api.destroy(retired_dlaa.native);
    if (pool != VK_NULL_HANDLE) destroy_pool(device.native.device, pool, nullptr);
    if (event != nullptr) CloseHandle(event);
    context = nullptr; pool = VK_NULL_HANDLE; event = nullptr;
  }

  bool SetAnalysisSettings(const AmdAnalysisSettings& settings, AnalysisExtent active = {}) {
    if (failed) return false;
    const auto completed = guides_ready->dx12->GetCompletedValue();
    if (completed == UINT64_MAX) return false;
    if (retired.native != nullptr && completed >= retired.value) {
      api.destroy(retired.native);
      retired = {};
    }
    const auto next = AmdAnalysisExtent(extent.width, extent.height, settings, active);
    requested_analysis = next;
    if (next == attempted_analysis || retired.native != nullptr) return false;
    attempted_analysis = next;
    const AnalysisExtent in_use{.width = create_info.analysis_width, .height = create_info.analysis_height};
    // A warm context adapts native fields during OFF and resumes here in place.
    // Only a cold native-only context or a different grid needs a replacement.
    if (context_can_estimate && next == in_use) return false;

    auto requested = create_info;
    requested.analysis_width = next.width;
    requested.analysis_height = next.height;
    void* replacement = nullptr;
    if (api.create(&requested, &replacement) != Result::READY || replacement == nullptr) {
      const auto standard = AmdAnalysisExtent(extent.width, extent.height);
      if ((context_can_estimate && in_use == standard) || next == standard) return false;
      requested.analysis_width = standard.width;
      requested.analysis_height = standard.height;
      if (api.create(&requested, &replacement) != Result::READY || replacement == nullptr) return false;
    }
    const auto retirement = next_value + 1;
    // The private queue also runs FI's guide read. Retire only after all
    // earlier consumers, without replacing the Vulkan images or WSI owner.
    if (FAILED(queue->Signal(guides_ready->dx12.Get(), retirement))) {
      api.destroy(replacement);
      return false;
    }
    next_value = retirement;
    retired = {.native = context, .value = retirement};
    context = replacement;
    context_can_estimate = true;
    RetireDlaaMotion();
    create_info = requested;
    return true;
  }

  // The optional target belongs to the presentation window. Request it only
  // after this exact submission proves that NR is importing estimated motion.
  using EnsureConfidenceTarget = void (*)(void*, Guides*) noexcept;

  void RetireDlaaMotion() {
    if (dlaa_context == nullptr) return;
    retired_dlaa = {.native = std::exchange(dlaa_context, nullptr), .value = next_value};
    dlaa_generation = dlaa_sequence = 0;
  }

  // Called from the owning Vulkan queue even when no consumer needs Record.
  // The caller separately retires NGX reads before releasing its target image.
  bool CollectDlaaMotionOff() {
    RetireDlaaMotion();
    if (unsignaled_value != 0) return false;
    if (retired_dlaa.native != nullptr) {
      const auto completed = guides_ready->dx12->GetCompletedValue();
      if (completed == UINT64_MAX || completed < retired_dlaa.value) return false;
      api.destroy(retired_dlaa.native);
      retired_dlaa = {};
    }
    for (auto& slot : slots) {
      if (!slot.dlaa_motion_imported) continue;
      if (fence_status(device.native.device, slot.guides_complete) != VK_SUCCESS) return false;
      slot.dlaa_motion_imported = false;
    }
    dlaa_motion_buffer.reset();
    return true;
  }

  // Owning Vulkan queue only. No client may still read the imported targets.
  bool TransfersComplete() const {
    if (unsignaled_value != 0) return false;
    const auto complete = guides_ready->dx12->GetCompletedValue();
    if (complete == UINT64_MAX || complete < next_value) return false;
    for (const auto& slot : slots) {
      if ((slot.source_submitted && fence_status(device.native.device, slot.source_complete) != VK_SUCCESS)
          || (slot.guides_submitted && fence_status(device.native.device, slot.guides_complete) != VK_SUCCESS)) {
        return false;
      }
    }
    return true;
  }

  EstimateReceipt Record(const Source& source, const Guides& targets, const VkPresentInfoKHR& pending,
      bool import_guides = true, const NativeGuides* native = nullptr,
      EnsureConfidenceTarget ensure_confidence = nullptr, void* confidence_owner = nullptr,
      const NvofOptionDx12& nvof = {}, EnsureConfidenceTarget ensure_dlaa_motion = nullptr,
      AmdFlowRefinement refinement = AmdFlowRefinement::STANDARD,
      std::optional<DepthPolicy> shared_depth_policy = std::nullopt, bool want_depth = true, bool estimation_requested = true) {
    const bool allow_estimation = estimation_requested && context_can_estimate;
    const auto depth_policy = shared_depth_policy.value_or(DepthPolicy::INTERMITTENT);
    EstimateReceipt receipt{.depth = {.policy = depth_policy,
        .unavailable_reason = (want_depth ? "vulkan_guide_submission_unavailable" : nullptr)}};
    const auto cancel = [&](int*) { if (receipt.source_submitted && receipt.completion_value == 0) { failed = true; } };
    int cancellation_key = 0;
    const std::unique_ptr<int, decltype(cancel)> cancellation(&cancellation_key, cancel);
    if (failed || source.color == VK_NULL_HANDLE || source.extent.width != extent.width || source.extent.height != extent.height
        || (import_guides && (targets.motion == VK_NULL_HANDLE || targets.depth == VK_NULL_HANDLE)) || source.source_sequence == 0
        || source.source_epoch == 0) return receipt;
    if (!allow_estimation && api.record_native_guides == nullptr) {
      receipt.depth.unavailable_reason = (want_depth ? "vulkan_native_guide_export_unavailable" : nullptr);
      return receipt;
    }
    const uint32_t slot_index = static_cast<uint32_t>(source.source_sequence % RING_SIZE);
    auto& slot = slots[slot_index];
    // Saturation makes this estimate unavailable, not the base presentation.
    if ((slot.source_submitted && fence_status(device.native.device, slot.source_complete) != VK_SUCCESS)
        || (slot.guides_submitted && fence_status(device.native.device, slot.guides_complete) != VK_SUCCESS)
        || (slot.dx12_value != 0 && guides_ready->dx12->GetCompletedValue() < slot.dx12_value)) return receipt;
    const auto complete = guides_ready->dx12->GetCompletedValue();
    if (complete == UINT64_MAX) return receipt;
    slot.dlaa_motion_imported = false;  // Above checked the previous use's own Vulkan fence.
    if (retired_dlaa.native != nullptr && complete >= retired_dlaa.value) {
      api.destroy(retired_dlaa.native);
      retired_dlaa = {};
    }
    auto transfer = std::ranges::find_if(source_transfers, [complete](const auto& candidate) {
      return candidate.read_complete <= complete;
    });
    if (transfer == source_transfers.end()) {
      if (source_transfers.size() == slots.size()) return receipt;
      try {
        transfer = source_transfers.emplace(source_transfers.end(),
            SourceTransfer{.buffer = std::make_unique<SharedBuffer>(&device, source_bytes)});
      } catch (const std::exception&) {
        return receipt;
      }
    }
    // FG-only omits the guide-import wait on the graphics queue. A source
    // buffer cannot be overwritten before the corresponding D3D12 read.
    auto* source_buffer = transfer->buffer.get();
    const bool native_motion = native != nullptr && copy_buffer != nullptr
        && (!native->motion_jittered || native->jitter_known) && slot.native_motion.Ensure(&device, native->motion);
    const bool native_depth = native != nullptr && copy_buffer != nullptr && slot.native_depth.Ensure(&device, native->depth);
    if (!allow_estimation && !native_motion && !native_depth) return receipt;
    Guides dlaa_target;
    if (allow_estimation && native_motion && import_guides && ensure_dlaa_motion != nullptr
        && (api.record_amd_flow != nullptr || api.record_motion_source != nullptr)
        && retired_dlaa.native == nullptr) {
      ensure_dlaa_motion(confidence_owner, &dlaa_target);
      if (dlaa_target.motion != VK_NULL_HANDLE && dlaa_target.motion != targets.motion
          && dlaa_target.motion_view != VK_NULL_HANDLE) {
        try {
          if (dlaa_motion_buffer == nullptr) {
            dlaa_motion_buffer = std::make_unique<SharedBuffer>(&device, motion_buffer->bytes);
          }
          if (dlaa_context == nullptr) {
            api.create(&create_info, &dlaa_context);
          }
        } catch (const std::exception&) {
          dlaa_target = {};
        }
      } else {
        dlaa_target = {};
      }
    }
    const bool split_motion = dlaa_target.motion != VK_NULL_HANDLE && dlaa_motion_buffer != nullptr
        && dlaa_context != nullptr;
    bool stage_nvof = allow_estimation && nvof && (!native_motion || split_motion);
    if (allow_estimation && nvof && native_motion && !split_motion) {
      receipt.nvof = {.result = Result::UNSUPPORTED, .reason = "native_motion_preferred"};
    }
    if (stage_nvof && ((api.stage_nvof == nullptr && api.stage_nvof_tuned == nullptr) || api.discard_nvof == nullptr)) {
      stage_nvof = false;
      receipt.nvof = {.result = Result::UNSUPPORTED, .reason = "nvof_companion_unavailable"};
    }
    const auto ensure_list = [&](Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>* list) {
      if (*list != nullptr) return true;
      Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> candidate;
      if (SUCCEEDED(device.dx12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                                  IID_PPV_ARGS(&candidate)))
          && SUCCEEDED(candidate->Close())) {
        *list = std::move(candidate);
        return true;
      }
      return false;
    };
    if (stage_nvof && !ensure_list(std::addressof(slot.capture_commands))) {
      stage_nvof = false;
      receipt.nvof = {.result = Result::FAILED, .reason = "nvof_source_commands_unavailable"};
    }
    const bool missing_depth = want_depth && !native_depth;
    const bool shared_depth = shared_depth_policy.has_value() && api.record_shared_guides != nullptr;
    const bool record_depth = allow_estimation && missing_depth && (shared_depth || !shared_depth_policy.has_value());
    const char* depth_unavailable = (want_depth ? "vulkan_depth_unavailable" : nullptr);
    if (!allow_estimation && missing_depth) {
      depth_unavailable = (estimation_requested ? "vulkan_depth_estimator_unavailable" : "vulkan_depth_estimation_disabled");
    } else if (missing_depth && !record_depth) {
      depth_unavailable = "vulkan_shared_depth_export_unavailable";
    }
    const bool current_depth = record_depth && depth_policy == DepthPolicy::EVERY_FRAME;
    bool enqueue_depth = current_depth;
    if (current_depth) {
      depth_unavailable = "vulkan_current_depth_unavailable";
      if (api.enqueue_standalone_estimate == nullptr) {
        enqueue_depth = false;
        depth_unavailable = "vulkan_current_depth_enqueue_unavailable";
      } else if (import_guides && !ensure_list(std::addressof(slot.depth_copy_commands))) {
        enqueue_depth = false;
        depth_unavailable = "vulkan_depth_copy_commands_unavailable";
      }
    }
    const VkCommandBufferBeginInfo begin_info{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (reset(slot.source_commands, 0) != VK_SUCCESS || begin(slot.source_commands, &begin_info) != VK_SUCCESS) return receipt;
    const VkImageSubresourceRange range{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
    const VkImageMemoryBarrier source_barrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = source.layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = source.color, .subresourceRange = range};
    VkBufferMemoryBarrier buffer_barrier{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL, .dstQueueFamilyIndex = queue_family,
        .buffer = source_buffer->buffer, .size = source_buffer->bytes};
    barrier(slot.source_commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        0, nullptr, 1, &buffer_barrier, 1, &source_barrier);
    const uint32_t source_pixel_bytes = (dx12_format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u);
    const VkBufferImageCopy source_copy{.bufferOffset = 0,
        .bufferRowLength = source_footprint.Footprint.RowPitch / source_pixel_bytes,
        .bufferImageHeight = extent.height, .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .imageExtent = {extent.width, extent.height, 1}};
    image_to_buffer(slot.source_commands, source.color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, source_buffer->buffer, 1, &source_copy);
    auto restored = source_barrier;
    restored.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; restored.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    restored.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; restored.newLayout = source.layout;
    buffer_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; buffer_barrier.dstAccessMask = 0;
    buffer_barrier.srcQueueFamilyIndex = queue_family; buffer_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    barrier(slot.source_commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
        0, nullptr, 1, &buffer_barrier, 1, &restored);
    const auto export_native = [&](const NativeGuidePlane& plane, const NativeGuideTransfer& transfer) {
      VkBufferMemoryBarrier memory[] = {
          {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
           .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
           .buffer = plane.buffer, .size = transfer.staging->bytes},
          {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
           .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
           .dstQueueFamilyIndex = queue_family, .buffer = transfer.staging->buffer, .size = transfer.staging->bytes}};
      // Present waits cover the game's writes. Restore its exact layout after
      // the copy; the external queue gets only the per-slot staging buffer.
      VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
          .oldLayout = plane.layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = plane.image, .subresourceRange = plane.range};
      if (plane.image != VK_NULL_HANDLE) {
        barrier(slot.source_commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            0, nullptr, 1, &memory[1], 1, &image);
        image_to_buffer(slot.source_commands, plane.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            transfer.staging->buffer, 1, &plane.region);
        std::swap(image.oldLayout, image.newLayout);
        image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        image.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      } else {
        barrier(slot.source_commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            0, nullptr, 2, memory, 0, nullptr);
        const VkBufferCopy region{.size = transfer.staging->bytes};
        copy_buffer(slot.source_commands, plane.buffer, transfer.staging->buffer, 1, &region);
      }
      auto release = memory[1];
      release.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      release.dstAccessMask = 0;
      std::swap(release.srcQueueFamilyIndex, release.dstQueueFamilyIndex);
      barrier(slot.source_commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
          0, nullptr, 1, &release, plane.image ? 1u : 0u, plane.image ? &image : nullptr);
    };
    if (native_motion) {
      export_native(native->motion, slot.native_motion);
    }
    if (native_depth) {
      export_native(native->depth, slot.native_depth);
    }
    if (end(slot.source_commands) != VK_SUCCESS) return receipt;
    uint64_t value = next_value + 1;
    const VkD3D12FenceSubmitInfoKHR source_values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
        .signalSemaphoreValuesCount = 1, .pSignalSemaphoreValues = &value};
    const std::vector<VkPipelineStageFlags> stages(pending.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    const VkSubmitInfo source_submission{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &source_values,
        .waitSemaphoreCount = pending.waitSemaphoreCount, .pWaitSemaphores = pending.pWaitSemaphores,
        .pWaitDstStageMask = stages.data(), .commandBufferCount = 1, .pCommandBuffers = &slot.source_commands,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &source_ready->semaphore};
    if (reset_fences(device.native.device, 1, &slot.source_complete) != VK_SUCCESS) return receipt;
    slot.source_submitted = false;
    if (submit(graphics_queue, 1, &source_submission, slot.source_complete) != VK_SUCCESS) return receipt;
    slot.source_submitted = true;
    receipt.source_submitted = true;
    auto* capture = (stage_nvof ? slot.capture_commands.Get() : slot.commands.Get());
    if (FAILED(slot.allocator->Reset()) || FAILED(capture->Reset(slot.allocator.Get(), nullptr))
        || FAILED(queue->Wait(source_ready->dx12.Get(), value))) return receipt;
    source_buffer->Transition(capture, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_TEXTURE_COPY_LOCATION source_location{.pResource = source_buffer->dx12.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = source_footprint};
    const D3D12_TEXTURE_COPY_LOCATION color_location{.pResource = color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    capture->CopyTextureRegion(&color_location, 0, 0, 0, &source_location, nullptr);
    source_buffer->Transition(capture, D3D12_RESOURCE_STATE_COMMON);
    const auto color_space = (source.color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT
        ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : source.color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT
        ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    if (native_motion) {
      slot.native_motion.Import(capture);
    }
    if (native_depth) {
      slot.native_depth.Import(capture);
    }
    const FrameDx12 input{.commands = slot.commands.Get(), .color = color.Get(),
        .color_state = D3D12_RESOURCE_STATE_COPY_DEST, .color_space = color_space,
        .source_generation = source.source_epoch, .source_sequence = source.source_sequence,
        .slot = slot_index, .minimum_luminance = source.minimum_luminance,
        .maximum_luminance = source.maximum_luminance, .reset = source.reset,
        .native_motion = (native_motion ? slot.native_motion.texture.Get() : nullptr),
        .native_depth = (native_depth ? slot.native_depth.texture.Get() : nullptr),
        .motion_to_uv_x = (native_motion ? native->motion_to_uv_x : 1.f),
        .motion_to_uv_y = (native_motion ? native->motion_to_uv_y : 1.f),
        .native_depth_inverted = (native_depth && native->depth_inverted),
        .want_estimated_depth = record_depth,
        .visible_x = static_cast<uint32_t>(std::max(0, source.visible.offset.x)),
        .visible_y = static_cast<uint32_t>(std::max(0, source.visible.offset.y)),
        .visible_width = source.visible.extent.width, .visible_height = source.visible.extent.height,
        .motion_includes_jitter = (native_motion && native->motion_jittered),
        .native_jitter_known = (native != nullptr && native->jitter_known),
        .native_jitter_u = (native != nullptr ? native->jitter_u : 0.f),
        .native_jitter_v = (native != nullptr ? native->jitter_v : 0.f)};
    auto estimate_input = input;
    estimate_input.native_motion = nullptr;
    estimate_input.native_depth = nullptr;
    estimate_input.motion_to_uv_x = estimate_input.motion_to_uv_y = 1.f;
    estimate_input.motion_includes_jitter = false;
    estimate_input.want_estimated_depth = false;  // Reuse main's matching depth plane.
    estimate_input.reset |= (dlaa_generation != source.source_epoch || dlaa_sequence + 1 != source.source_sequence);
    auto* nvof_context = (split_motion ? dlaa_context : context);
    const auto& nvof_input = (split_motion ? estimate_input : input);
    bool final_commands_submitted = false;
    const auto discard = [&](const FrameDx12* frame) {
      if (!final_commands_submitted) {
        api.discard_nvof(nvof_context, frame);
      }
    };
    std::unique_ptr<const FrameDx12, decltype(discard)> staged(nullptr, discard);
    const auto execute_dx12 = [&](ID3D12GraphicsCommandList* commands, bool final) {
      if (FAILED(commands->Close())) return false;
      ID3D12CommandList* lists[]{commands};
      queue->ExecuteCommandLists(1, lists);
      final_commands_submitted = final;
      unsignaled_value = value;
      return true;
    };
    const auto signal_dx12 = [&] {
      if (FAILED(queue->Signal(guides_ready->dx12.Get(), value))) return false;
      unsignaled_value = 0;
      next_value = slot.dx12_value = transfer->read_complete = value;
      return true;
    };
    if (stage_nvof) {
      if (!execute_dx12(capture, false) || !signal_dx12() || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) {
        receipt.nvof = {.result = Result::FAILED, .reason = "nvof_source_copy_unavailable"};
        return receipt;
      }
      // The original Vulkan submission already consumed the app's waits.
      // Downstream can use only the D3D12 fence for the actual captured S.
      const StageNvofDx12 request{.source = &nvof_input, .queue = queue.Get(),
          .source_fence = guides_ready->dx12.Get(), .source_value = value,
          .shader = nvof.shader, .quality = nvof.quality};
      staged.reset(&nvof_input);
      receipt.nvof = DispatchNvofStage(nvof_context, api.stage_nvof, api.stage_nvof_tuned, api.stage_nvof_analysis,
          request, nvof, {.width = extent.width, .height = extent.height}, &receipt.nvof_settings);
      value = next_value + 1;
    }
    const AnalysisExtent grid{.width = create_info.analysis_width, .height = create_info.analysis_height};
    const auto record_guides = [&](void* producer, const FrameDx12& frame, OutputDx12* output,
                                   MotionSourceDx12* origin, AmdFlowReceiptDx12* amd) {
      const bool shared = producer == context && shared_depth;
      if (shared || api.record_amd_flow != nullptr) {
        Result result;
        if (shared) {
          StandaloneDepthPrefixDx12 prefix{.owner = queue.Get()};
          result = api.record_shared_guides(producer, &frame, refinement, output, origin, amd,
                                          enqueue_depth ? &prefix : nullptr, depth_policy);
        } else {
          result = api.record_amd_flow(producer, &frame, nullptr, refinement, output, origin, amd);
        }
        if (grid != requested_analysis && *origin == MotionSourceDx12::AMD_ESTIMATED
            && amd->fallback == AmdFlowFallback::NONE) {
          amd->fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
        }
        return result;
      }
      if (api.record_motion_source == nullptr) return api.record(producer, &frame, output);
      const auto result = api.record_motion_source(producer, &frame, output, origin);
      if (*origin == MotionSourceDx12::AMD_ESTIMATED) {
        auto fallback = (refinement == AmdFlowRefinement::HIGH ? AmdFlowFallback::COMPANION_UNAVAILABLE : AmdFlowFallback::NONE);
        if (grid != requested_analysis) {
          fallback = AmdFlowFallback::ANALYSIS_UNAVAILABLE;
        }
        *amd = {.requested = refinement, .fallback = fallback,
                .source_generation = output->source_generation, .source_sequence = output->source_sequence, .grid = grid};
      }
      return result;
    };
    AmdFlowReceiptDx12 main_amd_flow;
    // Native-only recording retains the companion's format adaptation. Its
    // estimating exports can otherwise start AMD OF when only depth is present.
    const auto result = (allow_estimation
        ? record_guides(context, input, &receipt.dx12, &receipt.motion_source, &main_amd_flow)
        : api.record_native_guides(context, &input, &receipt.dx12, &receipt.motion_source));
    if (result != Result::READY && result != Result::WARMING) { slot.commands->Close(); return receipt; }
    const bool current_guides = receipt.dx12.source_generation == source.source_epoch
        && receipt.dx12.source_sequence == source.source_sequence
        && receipt.dx12.width == extent.width && receipt.dx12.height == extent.height;
    receipt.dx12.motion_ready = current_guides && receipt.dx12.motion_ready && receipt.dx12.motion != nullptr;
    receipt.dx12.depth_ready = current_guides && receipt.dx12.depth_ready && receipt.dx12.depth != nullptr
        && (native_depth || record_depth);
    auto depth_source = (receipt.dx12.depth_ready
        ? (native_depth ? DepthSource::NATIVE
           : depth_policy == DepthPolicy::FIXED_PLANE ? DepthSource::FIXED_PLANE
           : current_depth ? DepthSource::FALLBACK_PLANE : DepthSource::INTERMITTENT)
        : DepthSource::UNAVAILABLE);
    OutputDx12 estimated;
    MotionSourceDx12 estimate_source = MotionSourceDx12::UNAVAILABLE;
    AmdFlowReceiptDx12 dlaa_amd_flow;
    bool recorded_estimate = false;
    if (split_motion) {
      const auto outcome = record_guides(dlaa_context, estimate_input, &estimated, &estimate_source, &dlaa_amd_flow);
      recorded_estimate = outcome == Result::READY || outcome == Result::WARMING;
      if (!recorded_estimate && staged.get() == &estimate_input) {
        staged.reset();
      }
    }
    const auto copy_guide = [](ID3D12GraphicsCommandList* commands, ID3D12Resource* texture, SharedBuffer* buffer,
                               const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint) {
      D3D12_RESOURCE_BARRIER transition{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = texture, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
              .StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
      commands->ResourceBarrier(1, &transition);
      buffer->Transition(commands, D3D12_RESOURCE_STATE_COPY_DEST);
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = buffer->dx12.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      const D3D12_TEXTURE_COPY_LOCATION origin{.pResource = texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      commands->CopyTextureRegion(&destination, 0, 0, 0, &origin, nullptr);
      std::swap(transition.Transition.StateBefore, transition.Transition.StateAfter);
      commands->ResourceBarrier(1, &transition);
      buffer->Transition(commands, D3D12_RESOURCE_STATE_COMMON);
    };
    if (import_guides && receipt.dx12.motion_ready) {
      copy_guide(slot.commands.Get(), receipt.dx12.motion, motion_buffer.get(), motion_footprint);
    }
    bool copied_depth = import_guides && receipt.dx12.depth_ready && !enqueue_depth;
    if (copied_depth) {
      copy_guide(slot.commands.Get(), receipt.dx12.depth, depth_buffer.get(), depth_footprint);
    }
    const auto is_current_estimate = [&](const OutputDx12& output, MotionSourceDx12 provider) {
      return (provider == MotionSourceDx12::AMD_ESTIMATED || provider == MotionSourceDx12::NV_ESTIMATED)
          && output.motion_ready && output.source_generation == source.source_epoch
          && output.source_sequence == source.source_sequence && output.width == extent.width && output.height == extent.height;
    };
    const bool split_ready = recorded_estimate && is_current_estimate(estimated, estimate_source);
    if (split_ready) {
      copy_guide(slot.commands.Get(), estimated.motion, dlaa_motion_buffer.get(), motion_footprint);
    }
    const auto& estimate_output = (split_ready ? estimated : receipt.dx12);
    const auto estimate_provider = (split_ready ? estimate_source : receipt.motion_source);
    Guides confidence_target;
    if (import_guides && ensure_confidence != nullptr && is_current_estimate(estimate_output, estimate_provider)
        && estimate_output.confidence != nullptr) {
      ensure_confidence(confidence_owner, &confidence_target);
      if (confidence_target.confidence != VK_NULL_HANDLE && confidence_target.confidence_view != VK_NULL_HANDLE) {
        try {
          if (confidence_buffer == nullptr) {
            confidence_buffer = std::make_unique<SharedBuffer>(&device, depth_buffer->bytes);
          }
          copy_guide(slot.commands.Get(), estimate_output.confidence, confidence_buffer.get(), depth_footprint);
        } catch (const std::exception&) {
          confidence_target = {};
        }
      } else {
        confidence_target = {};
      }
    }
    if (!execute_dx12(slot.commands.Get(), true)) return receipt;
    if (enqueue_depth) {
      // The DIRECT queue already owns the packed input and fallback plane.
      // Copy the final choice once, after any queued inference and selection.
      StandaloneEstimatedGuidesDx12 current;
      if (current_guides && api.enqueue_standalone_estimate(context, &input, &current) && current.depth != nullptr) {
        receipt.dx12.depth = current.depth;
        receipt.dx12.depth_ready = true;
        depth_source = DepthSource::CURRENT_MODEL;
      }
      if (import_guides && receipt.dx12.depth_ready
          && SUCCEEDED(slot.depth_copy_commands->Reset(slot.allocator.Get(), nullptr))) {
        copy_guide(slot.depth_copy_commands.Get(), receipt.dx12.depth, depth_buffer.get(), depth_footprint);
        copied_depth = execute_dx12(slot.depth_copy_commands.Get(), true);
      }
    }
    // Fence the model even if Enqueue reports failure after submitting work.
    if (!signal_dx12()) return receipt;
    const SubmittedDx12 submitted{.fence = guides_ready->dx12.Get(), .value = value,
        .source_generation = source.source_epoch, .source_sequence = source.source_sequence, .slot = slot_index};
    api.commit(context, &submitted);
    if (recorded_estimate) {
      api.commit(dlaa_context, &submitted);
      dlaa_generation = source.source_epoch;
      dlaa_sequence = source.source_sequence;
    } else if (split_motion) {
      // A failed Record can still have emitted commands on the shared list.
      // Its context belongs to the just-submitted fence and cannot be reused.
      RetireDlaaMotion();
    }
    receipt.completion_value = value;
    receipt.depth.source = depth_source;
    receipt.depth.unavailable_reason = (!receipt.dx12.depth_ready || depth_source == DepthSource::FALLBACK_PLANE
                                            ? depth_unavailable : nullptr);
    const AnalysisExtent full{.width = extent.width, .height = extent.height};
    receipt.amd_analysis = ObserveAmdAnalysis(grid, full, input, receipt.motion_source, receipt.dx12, main_amd_flow);
    if (recorded_estimate) {
      receipt.dlaa.amd_analysis = ObserveAmdAnalysis(grid, full, estimate_input, estimate_source, estimated, dlaa_amd_flow);
    }
    receipt.native_motion = native_motion && receipt.dx12.motion_ready && receipt.motion_source == MotionSourceDx12::NATIVE;
    receipt.native_depth = depth_source == DepthSource::NATIVE;
    // Independent FG consumes these textures on the same D3D12 queue. It must
    // not insert an estimator read-back/wait into Vulkan's base present lane.
    if (!import_guides) return receipt;
    if (reset(slot.guide_commands, 0) != VK_SUCCESS || begin(slot.guide_commands, &begin_info) != VK_SUCCESS) return receipt;
    const auto import_guide = [&](VkImage destination, VkImageLayout layout, SharedBuffer* buffer,
                                  const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, uint32_t pixel_bytes) {
      VkBufferMemoryBarrier acquired{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
          .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL, .dstQueueFamilyIndex = queue_family,
          .buffer = buffer->buffer, .size = buffer->bytes};
      const VkImageMemoryBarrier writable{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
          .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
          .oldLayout = layout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = destination, .subresourceRange = range};
      barrier(slot.guide_commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
          0, nullptr, 1, &acquired, 1, &writable);
      const VkBufferImageCopy copy{.bufferOffset = 0,
          .bufferRowLength = footprint.Footprint.RowPitch / pixel_bytes, .bufferImageHeight = extent.height,
          .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1}, .imageExtent = {extent.width, extent.height, 1}};
      buffer_to_image(slot.guide_commands, buffer->buffer, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
      auto readable = writable;
      readable.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; readable.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      readable.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; readable.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      acquired.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; acquired.dstAccessMask = 0;
      acquired.srcQueueFamilyIndex = queue_family; acquired.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      barrier(slot.guide_commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
          0, nullptr, 1, &acquired, 1, &readable);
    };
    if (receipt.dx12.motion_ready) {
      import_guide(targets.motion, targets.motion_layout, motion_buffer.get(), motion_footprint, 4);
    }
    if (copied_depth) {
      import_guide(targets.depth, targets.depth_layout, depth_buffer.get(), depth_footprint, 2);
    }
    if (split_ready) {
      import_guide(dlaa_target.motion, dlaa_target.motion_layout, dlaa_motion_buffer.get(), motion_footprint, 4);
    }
    if (confidence_target.confidence != VK_NULL_HANDLE) {
      const auto layout = (submitted_confidence == confidence_target.confidence
                               ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED);
      import_guide(confidence_target.confidence, layout, confidence_buffer.get(), depth_footprint, 2);
    }
    if (end(slot.guide_commands) != VK_SUCCESS) return receipt;
    const VkD3D12FenceSubmitInfoKHR guide_values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
        .waitSemaphoreValuesCount = 1, .pWaitSemaphoreValues = &value};
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkSubmitInfo guide_submission{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &guide_values,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &guides_ready->semaphore, .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1, .pCommandBuffers = &slot.guide_commands};
    if (reset_fences(device.native.device, 1, &slot.guides_complete) != VK_SUCCESS) return receipt;
    slot.guides_submitted = false;
    if (submit(graphics_queue, 1, &guide_submission, slot.guides_complete) != VK_SUCCESS) return receipt;
    slot.guides_submitted = true;
    slot.dlaa_motion_imported = split_ready;
    receipt.guides_submitted = true;
    receipt.guides = targets;
    // This receipt owns the provenance: a previous window target is never an input here.
    receipt.guides.confidence = (split_ready ? VK_NULL_HANDLE : confidence_target.confidence);
    receipt.guides.confidence_view = (split_ready ? VK_NULL_HANDLE : confidence_target.confidence_view);
    if (confidence_target.confidence != VK_NULL_HANDLE) {
      submitted_confidence = confidence_target.confidence;
    }
    if (receipt.dx12.motion_ready) {
      receipt.guides.motion_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    if (copied_depth) {
      receipt.guides.depth_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    receipt.guides.source_epoch = source.source_epoch;
    receipt.guides.source_sequence = source.source_sequence;
    receipt.guides.motion_ready = receipt.dx12.motion_ready;
    receipt.guides.depth_ready = copied_depth;
    if (split_ready) {
      auto guides = receipt.guides;
      guides.motion = dlaa_target.motion;
      guides.motion_view = dlaa_target.motion_view;
      guides.motion_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      guides.motion_ready = true;
      guides.confidence = confidence_target.confidence;
      guides.confidence_view = confidence_target.confidence_view;
      receipt.dlaa.guides = guides;
      receipt.dlaa.source = estimate_source;
    } else if (ensure_dlaa_motion != nullptr && is_current_estimate(receipt.dx12, receipt.motion_source)) {
      receipt.dlaa = {.guides = receipt.guides, .source = receipt.motion_source, .amd_analysis = receipt.amd_analysis};
    }
    return receipt;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::vulkan
