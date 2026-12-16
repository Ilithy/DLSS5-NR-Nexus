/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included inside the native NGX section of vulkan_control_mask_tests.cpp.
// The game side owns the initialized device and the command buffer. Both
// adapters use their production mappers and the bound-session recording path.
namespace sr_test_vk {
namespace api = reshade::api;
namespace sr = renodx::addons::dlss5::sr;
namespace dlaa = renodx::addons::dlss5::native_dlaa;
namespace vk = addon::vk;
using Usage = api::resource_usage;

constexpr uint32_t INPUT_W = 640, INPUT_H = 360, OUTPUT_W = 960, OUTPUT_H = 540;
constexpr size_t OUTPUT_BYTES = OUTPUT_W * OUTPUT_H * 8;
constexpr int QUALITY = NVSDK_NGX_PerfQuality_Value_MaxQuality;
constexpr VkImageSubresourceRange PLANE{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

struct Image {
  api::resource resource{};
  api::resource_view view{};
  NVSDK_NGX_Resource_VK ngx{};

  VkImage Native() const { return ngx.Resource.ImageViewInfo.Image; }
};

struct Probe {
  vk_test::VulkanContext& gpu;
  vk_test::CommandList& list;
  Image color, motion, depth, output;
  Buffer readback{};
  uint32_t creates = 0, evaluations = 0, releases = 0, nr = 0, shutdowns = 0;
  bool sr_bound = false, nr_bound = false, closed = false;
  dlaa::ApiVk sr_calls = dlaa::ApiVk::Sdk();
  uint32_t core_evaluations = 0;

  void Copy(VkDeviceSize offset) {
    constexpr auto storage = Usage::unordered_access;
    constexpr auto copy = Usage::copy_source;
    list.barrier(1, &output.resource, &storage, &copy);
    const VkBufferImageCopy region{offset, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                   {0, 0, 0}, {OUTPUT_W, OUTPUT_H, 1}};
    gpu.DeviceProc<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(
        gpu.command_buffer, output.Native(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
    list.barrier(1, &output.resource, &copy, &storage);
  }

  void Submit() {
    Copy(OUTPUT_BYTES);
    const VkBufferMemoryBarrier host{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = readback.buffer, .size = VK_WHOLE_SIZE};
    gpu.DeviceProc<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(
        gpu.command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, nullptr, 1, &host, 0, nullptr);
    vk_test::Require(gpu.DeviceProc<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(gpu.command_buffer),
                     "end SR commands");
    SubmitRecordedAndWait(gpu, true);
  }

  size_t Verify(std::vector<uint16_t>* baseline = nullptr, const char* algorithm = nullptr) const {
    const bool save = baseline && baseline->empty();
    if (save) baseline->resize(OUTPUT_BYTES / sizeof(uint16_t));
    void* mapped = nullptr;
    vk_test::Require(gpu.DeviceProc<PFN_vkMapMemory>("vkMapMemory")(
                         gpu.device, readback.memory, 0, readback.size, 0, &mapped), "map SR readback");
    const auto* before = static_cast<const uint16_t*>(mapped);
    const auto* after = before + OUTPUT_BYTES / sizeof(uint16_t);
    if (save) std::memcpy(baseline->data(), before, OUTPUT_BYTES);
    size_t changed = 0;
    size_t different = 0;
    bool valid = true;
    for (size_t i = 0; i < OUTPUT_W * OUTPUT_H; ++i) {
      changed += std::memcmp(before + i * 4, after + i * 4, 6) != 0;
      if (baseline && !save) different += std::memcmp(before + i * 4, baseline->data() + i * 4, 6) != 0;
      for (const auto* pixels : {before, after}) {
        for (size_t c = 0; c < 3; ++c) valid &= (pixels[i * 4 + c] & 0x7c00) != 0x7c00;
      }
    }
    // Check the two differently colored halves at upscaled coordinates,
    // including columns beyond the input width, against the cleared target.
    for (const auto* pixels : {before, after}) {
      const auto channel = [&](uint32_t x, size_t c) {
        return DirectX::PackedVector::XMConvertHalfToFloat(pixels[4 * (OUTPUT_W * (OUTPUT_H / 2) + x) + c]);
      };
      valid &= channel(OUTPUT_W / 4, 0) > channel(OUTPUT_W / 4, 1) + .05f;
      valid &= channel(3 * OUTPUT_W / 4, 1) > channel(3 * OUTPUT_W / 4, 0) + .05f;
    }
    gpu.DeviceProc<PFN_vkUnmapMemory>("vkUnmapMemory")(gpu.device, readback.memory);
    Check(valid, "Feature 1 and downstream GPU copies preserve both colored halves at output size");
    if (baseline && !save) {
      std::cout << "VK_PROVIDER " << algorithm << "_vs_DLSS_changed_rgb_pixels=" << different << std::endl;
      Check(different > 0, "the same output image contains different provider and DLSS reconstructions");
    }
    return changed;
  }
};
thread_local Probe* probe = nullptr;

VkImage Bound(const NVSDK_NGX_Parameter* params, const char* key) {
  void* value = nullptr;
  if (NVSDK_NGX_FAILED(const_cast<NVSDK_NGX_Parameter*>(params)->Get(key, &value)) || !value) return VK_NULL_HANDLE;
  return static_cast<NVSDK_NGX_Resource_VK*>(value)->Resource.ImageViewInfo.Image;
}

NVSDK_NGX_Result NVSDK_CONV Create(VkDevice device, VkCommandBuffer commands, NVSDK_NGX_Feature feature,
                                   NVSDK_NGX_Parameter* params, NVSDK_NGX_Handle** handle) {
  ++probe->creates;
  const auto result = probe->sr_calls.create(device, commands, feature, params, handle);
  std::cout << "VK_SR create=" << static_cast<int>(feature) << " result=0x" << std::hex
            << static_cast<uint32_t>(result) << std::dec << std::endl;
  return result;
}

NVSDK_NGX_Result NVSDK_CONV Evaluate(VkCommandBuffer commands, const NVSDK_NGX_Handle* handle,
                                     const NVSDK_NGX_Parameter* params, PFN_NVSDK_NGX_ProgressCallback callback) {
  ++probe->evaluations;
  probe->sr_bound = commands == probe->gpu.command_buffer
      && Bound(params, NVSDK_NGX_Parameter_Color) == probe->color.Native()
      && Bound(params, NVSDK_NGX_Parameter_MotionVectors) == probe->motion.Native()
      && Bound(params, NVSDK_NGX_Parameter_Depth) == probe->depth.Native()
      && Bound(params, NVSDK_NGX_Parameter_Output) == probe->output.Native();
  const auto result = probe->sr_calls.evaluate(commands, handle, params, callback);
  if (!probe->sr_calls.initialize && NVSDK_NGX_SUCCEED(result)) ++probe->core_evaluations;
  // Capture the actual SR output in order, before the hook can inject NR.
  if (probe->sr_bound && NVSDK_NGX_SUCCEED(result)) probe->Copy(0);
  return result;
}

NVSDK_NGX_Result NVSDK_CONV EvaluateNr(VkCommandBuffer commands, const NVSDK_NGX_Handle* handle,
                                       const NVSDK_NGX_Parameter* params, PFN_NVSDK_NGX_ProgressCallback callback) {
  ++probe->nr;
  probe->nr_bound = commands == probe->gpu.command_buffer
      && Bound(params, "DLSSNR.MVec") == probe->motion.Native()
      && Bound(params, "DLSSNR.Depth") == probe->depth.Native();
  const auto result = NVSDK_NGX_VULKAN_EvaluateFeature(commands, handle, params, callback);
  probe->nr_bound &= NVSDK_NGX_SUCCEED(result);
  return result;
}

NVSDK_NGX_Result NVSDK_CONV Release(NVSDK_NGX_Handle* handle) {
  const auto result = probe->sr_calls.release(handle);
  if (NVSDK_NGX_SUCCEED(result)) ++probe->releases;
  return result;
}

NVSDK_NGX_Result NVSDK_CONV Shutdown(VkDevice device) {
  ++probe->shutdowns;
  const auto result = NVSDK_NGX_VULKAN_Shutdown1(device);
  probe->closed = NVSDK_NGX_SUCCEED(result);
  return result;
}

sr::ffx::internal::DispatchInfo FfxFrame() {
  namespace ffx = sr::ffx::internal;
  const auto bind = [](Image& image, uint32_t format, bool output = false) -> ffx::Resource {
    return {.image = image.Native(), .type = 2, .format = format,
            .width = output ? OUTPUT_W : INPUT_W, .height = output ? OUTPUT_H : INPUT_H,
            .depth = 1, .mips = 1, .usage = output ? ffx::USAGE_UAV : 0u, .state = output ? 2u : 4u};
  };
  return {.header = {ffx::DISPATCH_UPSCALE}, .commands = probe->gpu.command_buffer,
          .color = bind(probe->color, 4), .depth = bind(probe->depth, 28),
          .motion = bind(probe->motion, 18), .output = bind(probe->output, 4, true),
          .jitter = {-.25f, .125f}, .motion_scale = {-640.f, 360.f}, .render = {INPUT_W, INPUT_H},
          .time_ms = 16.f, .pre_exposure = 1.f,
          .near_plane = .1f, .far_plane = 1000.f, .vertical_fov = 1.f, .meters = 1.f};
}

#include "sr_vk_provider_cases.hpp"

sr::xess::vk::internal::Execution XessFrame() {
  namespace xess = sr::xess::vk::internal;
  const auto bind = [](Image& image) -> xess::Image {
    const auto& desc = image.ngx.Resource.ImageViewInfo;
    return {desc.ImageView, desc.Image, PLANE, desc.Format, desc.Width, desc.Height};
  };
  return {.color = bind(probe->color), .motion = bind(probe->motion),
          .depth = bind(probe->depth), .output = bind(probe->output),
          .jitter_x = -.25f, .jitter_y = .125f, .exposure_scale = 1.f,
          .render = {INPUT_W, INPUT_H}};
}

#include "sr_vk_xess_provider_cases.hpp"

sr::FrameVk Map(sr::Source source, PFN_vkGetDeviceProcAddr proc, bool first) {
  auto& gpu = probe->gpu;
  namespace ffx = sr::ffx::internal;
  namespace xess = sr::xess::vk::internal;
  namespace sdk = sr::xess::internal;
  const auto previous = first ? sr::DispatchResult::BYPASS : sr::DispatchResult::SUCCESS;
  sr::FrameVk frame{.source = source, .context = 2, .command_buffer = gpu.command_buffer,
                    .device = gpu.device, .physical_device = gpu.physical, .instance = gpu.instance,
                    .get_device_proc_addr = proc};
  if (source == sr::Source::FFX) {
    const ffx::Context context{.lifetime = 1, .vk = {gpu.device, gpu.physical, proc},
                               .flags = ffx::HDR | ffx::AUTO_EXPOSURE | ffx::INVERTED_DEPTH,
                               .max_render = {INPUT_W, INPUT_H}, .max_output = {OUTPUT_W, OUTPUT_H},
                               .previous = previous};
    Check(ffx::MapFrame(context, FfxFrame(), &frame) && !frame.output.view, "map FFX VkImage inputs");
  } else {
    const auto dispatch = XessFrame();
    const sdk::History history{.last = previous, .output = {OUTPUT_W, OUTPUT_H},
                               .flags = sdk::AUTO_EXPOSURE | sdk::INVERTED_DEPTH,
                               .game_mode = sr::GameMode::QUALITY, .dynamic_resolution = false};
    Check(xess::Map(dispatch, {.motion_x = -640.f, .motion_y = 360.f}, history, &frame)
              && frame.output.view == dispatch.output.view, "map XeSS VkImageView inputs");
  }
  return frame;
}

void CheckDeviceRetirement() {
  struct Counts {
    bool fail_feature = false, fail_parameters = false;
    uint32_t releases = 0, parameters = 0, buffers = 0, memory = 0, views = 0;
  };
  for (bool destroying : {false, true}) {
    for (bool fail_feature : {false, true}) {
      Counts counts{.fail_feature = fail_feature, .fail_parameters = !fail_feature};
      auto runtime = std::make_shared<dlaa::RuntimeVk>();
      const auto device = reinterpret_cast<VkDevice>(&counts);
      runtime->device.device = device;
      runtime->api.release = +[](NVSDK_NGX_Handle* handle) {
        auto& calls = *reinterpret_cast<Counts*>(handle);
        ++calls.releases;
        return calls.fail_feature ? NVSDK_NGX_Result_Fail : NVSDK_NGX_Result_Success;
      };
      runtime->api.destroy_parameters = +[](NVSDK_NGX_Parameter* params) {
        auto& calls = *reinterpret_cast<Counts*>(params);
        ++calls.parameters;
        return calls.fail_parameters ? NVSDK_NGX_Result_Fail : NVSDK_NGX_Result_Success;
      };
      auto* stream = sr::vk_runtime::Select({.source = sr::Source::XESS, .context = 2}, {}, runtime);
      stream->dlss = new dlaa::ContextVk{.runtime = runtime.get(),
                                        .parameters = reinterpret_cast<NVSDK_NGX_Parameter*>(&counts),
                                        .feature = reinterpret_cast<NVSDK_NGX_Handle*>(&counts)};
      ++runtime->outputs;
      auto& scratch = stream->dlss->scratch;
      scratch.runtime = runtime.get();
      scratch.buffer = reinterpret_cast<VkBuffer>(&counts);
      scratch.memory = reinterpret_cast<VkDeviceMemory>(&counts);
      scratch.destroy_buffer = +[](VkDevice d, VkBuffer, const VkAllocationCallbacks*) {
        ++reinterpret_cast<Counts*>(d)->buffers;
      };
      scratch.free_memory = +[](VkDevice d, VkDeviceMemory, const VkAllocationCallbacks*) {
        ++reinterpret_cast<Counts*>(d)->memory;
      };
      auto& recording = *stream->recordings.emplace_back(std::make_unique<sr::vk_runtime::Recording>());
      recording.device = device;
      recording.owned[0] = reinterpret_cast<VkImageView>(&counts);
      recording.destroy = +[](VkDevice d, VkImageView, const VkAllocationCallbacks*) {
        ++reinterpret_cast<Counts*>(d)->views;
      };
      const auto failures = vk::native_sr_retirement_failures.load();
      if (destroying) {
        sr::ShutdownVk(device, true);
      } else {
        recording.proof->recording_ended.store(true);
        sr::RetireVk(sr::Source::XESS, 2);
        Check(runtime->outputs == 1 && !counts.buffers && !counts.memory, "retryable Vulkan SR release");
        counts.fail_feature = counts.fail_parameters = false;
        sr::ServiceVk();
      }
      sr::ServiceVk();
      Check(!sr::vk_runtime::active.load() && !runtime->outputs && runtime.use_count() == 1
                && counts.releases == 1u + (!destroying && fail_feature)
                && counts.parameters == 1u + (!destroying && !fail_feature)
                && counts.views == 1 && counts.buffers == 1 && counts.memory == 1
                && vk::native_sr_retirement_failures.load() == failures + destroying,
            "only live Vulkan devices permit release retries, scratch and views are freed once");
    }
  }
}

void CheckDeviceIsolation() {
  auto first = std::make_shared<vk::NativeWsiDevice>();
  auto other = std::make_shared<vk::NativeWsiDevice>();
  const auto a = reinterpret_cast<VkDevice>(first.get());
  const auto b = reinterpret_cast<VkDevice>(other.get());
  const sr::FrameVk frame_a{.source = sr::Source::XESS, .context = 3, .device = a};
  const sr::FrameVk frame_b{.source = sr::Source::XESS, .context = 3, .device = b};
  bool visible_during_release = false;
  auto runtime_a = std::shared_ptr<dlaa::RuntimeVk>(new dlaa::RuntimeVk{}, [&](auto* runtime) {
    visible_during_release = sr::vk_runtime::HasDeviceWork(a);
    delete runtime;
  });
  auto runtime_b = std::make_shared<dlaa::RuntimeVk>();
  runtime_a->device.device = a;
  runtime_b->device.device = b;
  auto* stream_b = sr::vk_runtime::Select(frame_b, {}, runtime_b, other.get());
  auto& recording = *stream_b->recordings.emplace_back(std::make_unique<sr::vk_runtime::Recording>());
  std::weak_ptr<sr::vk_runtime::Proof> proof_b = recording.proof;
  recording.proof->recording_ended.store(true);
  Check(sr::vk_runtime::Select(frame_a, {}, runtime_a, first.get()) && !stream_b->retired.load(),
        "a matching source context on another device is independent");
  runtime_a.reset();
  stream_b->retired = true;
  first->sr_retiring = true;
  sr::ShutdownVk(a, true);
  Check(visible_during_release && !sr::vk_runtime::HasDeviceWork(a) && sr::vk_runtime::HasDeviceWork(b)
            && !proof_b.expired(), "closing A leaves B's eligible recording untouched");
  // Simulate a dispatch that checked the owner before A began retiring,
  // then attempted its first registration after shutdown found no streams.
  sr::ShutdownVk(a, false);
  auto delayed = std::make_shared<dlaa::RuntimeVk>();
  delayed->device.device = a;
  Check(!sr::vk_runtime::Select(frame_a, {}, delayed, first.get()) && !proof_b.expired(),
        "blocked first publication cannot revive A or collect B");
  sr::ShutdownVk(b, true);
  Check(proof_b.expired() && !sr::vk_runtime::active.load(), "B cleans up on its own shutdown");
}

void CheckGlobalShutdown() {
  auto live = std::make_shared<vk::NativeWsiDevice>();
  auto dying = std::make_shared<vk::NativeWsiDevice>();
  const auto device = reinterpret_cast<VkDevice>(live.get());
  const auto other = reinterpret_cast<VkDevice>(dying.get());
  live->dispatch.device = device;
  live->dispatch.game_queue = reinterpret_cast<VkQueue>(live.get());
  live->dispatch.dlaa = decltype(live->dispatch.dlaa)::READY;
  live->sr_worker_available = true;
  live->sr_loader_ready.store(true);
  vk::native_wsi_devices.emplace(device, live);
  vk::native_wsi_devices.emplace(other, dying);
  vk::MarkNativeDlaaRetiring(other);
  for (auto result : {NVSDK_NGX_Result_Fail, NVSDK_NGX_Result_Success}) {
    const auto actual = vk::CallGameSrShutdown(VK_NULL_HANDLE, [&] {
      Check(live->SrBlocked() && dying->SrBlocked(), "stop Vulkan SR during game shutdown");
      return result;
    });
    Check(result == actual && !vk::native_dlaa_global_shutdown.load() && dying->SrBlocked()
              && live->SrBlocked() == bool(NVSDK_NGX_FAILED(result)),
          "resume only a live Vulkan device after successful game shutdown");
  }
  auto next = std::make_shared<vk::NativeDlaaSession>();
  next->runtime = std::make_shared<dlaa::RuntimeVk>();
  next->runtime->session_current = next->current;
  next->status.result = dlaa::ResultVk::READY;
  next->startup_finished.count_down();
  vk::native_dlaa_sessions.emplace(device, next);
  vk::DlaaStatus status;
  auto acquired = vk::AcquireSuperSampling(device, live->dispatch.game_queue, &status);
  Check(acquired && acquired == next->runtime && acquired->Current(), "resume SR on the same Vulkan device");
  vk::MarkNativeDlaaRetiring(device);
  vk::RetireNativeDlaaSession(device);
  Check(!acquired->Current(), "a previously acquired lease cannot issue NGX calls after device retirement");
  vk::native_wsi_devices.erase(device);
  vk::native_wsi_devices.erase(other);
}

void CheckDeferredHandoff() {
  CheckDeviceRetirement();
  CheckDeviceIsolation();
  CheckGlobalShutdown();
  std::printf("PASS MOCK Vulkan SR terminal cleanup, hot release retry and global Shutdown recovery\n");
  for (int attempt : {0, 1, 2}) {
    uint32_t shutdowns = 0, releases = 0, parameters = 0;
    bool closed = false;
    const auto device = reinterpret_cast<VkDevice>(&shutdowns);
    auto session = std::make_shared<vk::NativeDlaaSession>();
    session->runtime.reset(new dlaa::RuntimeVk{}, [&](auto* runtime) {
      closed = dlaa::RuntimeVk::Destroy(&runtime).result == dlaa::ResultVk::READY;
    });
    auto& runtime = *session->runtime;
    runtime.initialized_here = true;
    runtime.device.device = device;
    runtime.session_current = session->current;
    runtime.api.shutdown_device = +[](VkDevice value) {
      ++*reinterpret_cast<uint32_t*>(value);
      return NVSDK_NGX_Result_Success;
    };
    runtime.api.release = +[](NVSDK_NGX_Handle* value) {
      ++*reinterpret_cast<uint32_t*>(value);
      return NVSDK_NGX_Result_Success;
    };
    runtime.api.destroy_parameters = +[](NVSDK_NGX_Parameter* value) {
      ++*reinterpret_cast<uint32_t*>(value);
      return NVSDK_NGX_Result_Success;
    };
    auto* stream = sr::vk_runtime::Select({.source = sr::Source::FFX, .context = 1}, {}, session->runtime);
    stream->dlss = new dlaa::ContextVk{.runtime = &runtime,
                                      .parameters = reinterpret_cast<NVSDK_NGX_Parameter*>(&parameters),
                                      .feature = reinterpret_cast<NVSDK_NGX_Handle*>(&releases)};
    ++runtime.outputs;
    auto proof = stream->recordings.emplace_back(std::make_unique<sr::vk_runtime::Recording>())->proof;
    session->startup_finished.count_down();
    vk::native_dlaa_sessions.emplace(device, session);
    vk::RetireNativeDlaaSession(device, false);
    vk::FinishGameSrHandoff(device, attempt == 1 ? NVSDK_NGX_Result_Success : NVSDK_NGX_Result_Fail);
    if (attempt == 2) {
      vk::RetireNativeDlaaSession(device, false);
      vk::FinishGameSrHandoff(device, NVSDK_NGX_Result_Success);
    }
    Check(!closed && parameters == 1 && !releases && !shutdowns, "retain old recording during game handoff");
    proof->recording_ended.store(true);
    sr::ServiceVk();
    const uint32_t expected = attempt == 0 ? 1u : 0u;
    Check(closed && parameters == 1 && releases == expected && shutdowns == expected,
          "deferred Vulkan release and Shutdown1 never target a replacement session");
    vk::RetireNativeDlaaSession(device);
  }
  std::printf("PASS MOCK Vulkan SR handoff with replayable recording, failed handoff and successful retry\n");
}

void Native(dlaa::RuntimeVk* runtime, dlaa::ScratchVk& scratch,
            NVSDK_NGX_Parameter*& params, NVSDK_NGX_Handle*& handle) {
  auto& gpu = probe->gpu;
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_VULKAN_AllocateParameters(&params)) && params, "allocate game SR params");
  params->Set(NVSDK_NGX_Parameter_Width, INPUT_W);
  params->Set(NVSDK_NGX_Parameter_Height, INPUT_H);
  params->Set(NVSDK_NGX_Parameter_OutWidth, OUTPUT_W);
  params->Set(NVSDK_NGX_Parameter_OutHeight, OUTPUT_H);
  params->Set(NVSDK_NGX_Parameter_PerfQualityValue, QUALITY);
  params->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
  params->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
  params->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, int(
      NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted
      | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure));
  size_t bytes = 0;
  Check(NVSDK_NGX_SUCCEED(NVSDK_NGX_VULKAN_GetScratchBufferSize(
            NVSDK_NGX_Feature_SuperSampling, params, &bytes))
            && scratch.Initialize(runtime, bytes).result == dlaa::ResultVk::READY, "native SR scratch");
  params->Set(NVSDK_NGX_Parameter_Scratch, bytes ? static_cast<void*>(&scratch.resource) : nullptr);
  params->Set(NVSDK_NGX_Parameter_Scratch_SizeInBytes, static_cast<unsigned long long>(bytes));
  Check(NVSDK_NGX_SUCCEED(vk::HookedCreate1<0>(
            gpu.device, gpu.command_buffer, NVSDK_NGX_Feature_SuperSampling, params, &handle))
            && handle, "hooked native SR create");
  params->Set(NVSDK_NGX_Parameter_Color, static_cast<void*>(&probe->color.ngx));
  params->Set(NVSDK_NGX_Parameter_MotionVectors, static_cast<void*>(&probe->motion.ngx));
  params->Set(NVSDK_NGX_Parameter_Depth, static_cast<void*>(&probe->depth.ngx));
  params->Set(NVSDK_NGX_Parameter_Output, static_cast<void*>(&probe->output.ngx));
  params->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, INPUT_W);
  params->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, INPUT_H);
  params->Set(NVSDK_NGX_Parameter_Jitter_Offset_X, -.25f);
  params->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, .125f);
  params->Set(NVSDK_NGX_Parameter_MV_Scale_X, -640.f);
  params->Set(NVSDK_NGX_Parameter_MV_Scale_Y, 360.f);
  params->Set(NVSDK_NGX_Parameter_Reset, 1);
  params->Set(NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, 16.f);
  params->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.f);
  params->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.f);
  Check(NVSDK_NGX_SUCCEED(vk::HookedEvaluate<0>(gpu.command_buffer, handle, params, nullptr)),
        "hooked native SR evaluate");
}

#include "sr_vk_borrowed_core_cases.hpp"

enum class Case { RUNTIME, AMD, INTEL };

void Run(const wchar_t* project_id_path, Case test) {
  CheckDeferredHandoff();
  const bool real_provider = test != Case::RUNTIME;
  const bool use_core = test == Case::RUNTIME;
  if (use_core) core_test::CheckForwarding();
  const bool use_xess = test == Case::INTEL;
  std::string project;
  std::ifstream input(project_id_path);
  Check(std::getline(input, project) && project.size() == 36, "read isolated NGX ProjectID");
  const auto directory = addon::AddonDirectory();
  sr::RuntimePaths paths(directory);
  const NVSDK_NGX_FeatureCommonInfo common{
      .PathListInfo = paths.Info(), .LoggingInfo = {&sr::ReceiveNgxLog, NVSDK_NGX_LOGGING_LEVEL_ON, true}};
  auto api_vk = dlaa::ApiVk::Sdk();
  intel::Provider xess_provider;
  const auto requirements = use_xess ? xess_provider.Load() :
      vk_test::ProviderRequirements{.amd_upscaler = test == Case::AMD};
  const auto gpu = std::make_shared<vk_test::VulkanContext>(true, [&](VkInstance instance, VkPhysicalDevice physical) {
    std::vector<std::string> names;
    const auto status = dlaa::QueryExtensionsVk(api_vk, directory.c_str(), instance, physical, &names, &common);
    Check(status.result == dlaa::ResultVk::READY, "query required Vulkan Feature 1 extensions");
    if (use_xess) xess_provider.Extensions(instance, physical, names);
    return names;
  }, requirements);
  const auto loader = GetModuleHandleW(L"vulkan-1.dll");
  const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
  const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(GetProcAddress(loader, "vkGetDeviceProcAddr"));
  Check(gipa && gdpa, "Vulkan loader functions");
  VkPhysicalDeviceProperties props{};
  gpu->InstanceProc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(gpu->physical, &props);
  std::cout << "VK_SR NATIVE_NGX GPU=" << props.deviceName << " driver=0x" << std::hex << props.driverVersion
            << std::dec << " RGBA16F 640x360->960x540 motion=RG16F depth=R32F" << std::endl;

  vk_test::Device device(gpu.get());
  vk_test::CommandList list(gpu.get(), &device);
  Probe state{*gpu, list};
  probe = &state;
  std::vector<Buffer> uploads;
  std::shared_ptr<dlaa::RuntimeVk> runtime;
  core_test::Observer observer;
  dlaa::ApiVk core_api{};
  amd::Provider provider;
  auto scratch = std::make_unique<dlaa::ScratchVk>();
  NVSDK_NGX_Parameter* params = nullptr;
  NVSDK_NGX_Handle* handle = nullptr;
  const auto destroyed = std::make_shared<bool>(false);
  const auto release_native = [&] {
    if (handle) vk::HookedRelease<0>(std::exchange(handle, nullptr));
    if (params) NVSDK_NGX_VULKAN_DestroyParameters(std::exchange(params, nullptr));
    scratch.reset();
  };
  const auto cleanup = [&] {
    gpu->DeviceProc<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(gpu->device);
    if (vk::real_reset_command_buffer) vk::HookedResetCommandBuffer(gpu->command_buffer, 0);
    release_native();
    if (test == Case::AMD) provider.Close();
    if (use_xess) xess_provider.Close();
    sr::RetireVk(sr::Source::FFX, 1);
    sr::RetireVk(sr::Source::XESS, 2);
    sr::ServiceVk();
    vk::ForgetCommandList(&list);
    runtime.reset();
    if (use_core && vk::runtime.device == gpu->device) {
      observer.returned = *destroyed && !observer.incoming && !state.shutdowns;
      observer.sdk = Shutdown(gpu->device);
    }
    {
      std::lock_guard lock(addon::runtime_mutex);
      if (vk::runtime.device == gpu->device) vk::ShutdownNr(gpu->device);
      if (vk::game_api_device.load() == &device) vk::OnDestroyGameDevice();
    }
    vk::OnDestroyDeviceContext(&device);
    for (auto& upload : uploads) DestroyBuffer(*gpu, &upload);
    DestroyBuffer(*gpu, &state.readback);
    vk::slot_real[0] = {};
    probe = nullptr;
  };

  try {
    addon::PrimeNgxLoaderSymbols(nullptr);
    const auto& loader_view = addon::NgxLoaderView();
    Check(loader_view.nr_ready && !loader_view.nr_failed, "isolated NR Runtime metadata");
    const auto init = NVSDK_NGX_VULKAN_Init_with_ProjectID(project.c_str(), NVSDK_NGX_ENGINE_TYPE_CUSTOM,
        "NR-Nexus-SR-Vulkan-offline", directory.c_str(), gpu->instance, gpu->physical, gpu->device, gipa, gdpa, &common);
    Check(NVSDK_NGX_SUCCEED(init), "public SDK Vulkan ProjectID Init");
    vk::runtime = {.create = &NVSDK_NGX_VULKAN_CreateFeature1, .evaluate = &EvaluateNr,
                   .release = &NVSDK_NGX_VULKAN_ReleaseFeature,
                   .shutdown = use_core ? &core_test::Observer::ReturnNrLease : &Shutdown, .device = gpu->device};
    if (use_core) api_vk = core_api = observer.Attach();
    addon::direct_runtime_requirements = loader_view.nr_requirements;
    addon::direct_runtime_sha256 = loader_view.nr_sha256;
    vk::game_instance = gpu->instance;
    vk::game_physical_device = gpu->physical;
    vk::game_init_device = gpu->device;
    {
      std::lock_guard lock(vk::context_mutex);
      vk::device_contexts[gpu->device] = {gpu->instance, gpu->physical};
      vk::api_devices[gpu->device] = &device;
    }
    vk::slot_real[0] = {.create1 = reinterpret_cast<void*>(&Create), .evaluate = reinterpret_cast<void*>(&Evaluate),
                        .release = reinterpret_cast<void*>(&Release)};
    api_vk.create = &Create;
    api_vk.evaluate = &Evaluate;
    api_vk.release = &Release;
    dlaa::RuntimeVk* borrowed = nullptr;
    const auto status = dlaa::RuntimeVk::Create(api_vk, {
        .instance = gpu->instance, .physical = gpu->physical, .device = gpu->device, .queue = gpu->queue,
        .instance_proc = gipa, .device_proc = gdpa,
        .ownership = dlaa::OwnershipVk::BORROW_INITIALIZED_DEVICE, .lifetime = gpu}, &borrowed);
    Check(status.result == dlaa::ResultVk::READY && borrowed, "borrow live SDK session with Feature 1");
    runtime.reset(borrowed, [destroyed](dlaa::RuntimeVk* ptr) {
      *destroyed = dlaa::RuntimeVk::Destroy(&ptr).result == dlaa::ResultVk::READY && !ptr;
    });
    const auto identity = runtime->identity;
    std::cout << "VK_SR SDK capability SR=" << identity.major << '.' << identity.minor << '.' << identity.patch
              << '.' << identity.revision << " evidence=" << static_cast<unsigned>(identity.evidence)
              << " NR metadata=" << loader_view.nr_requirements.file_version << std::endl;
    sr::enabled = true;
    sr::preset = 11;
    addon::hook_point = addon::kHookUpscaled;
    addon::control_mask_enabled = false;
    addon::stack_passes = 1;
    addon::preset = 1;
    addon::intensity = 1.f;
    addon::transfer_strength = 1.f;
    addon::color_strength = 1.f;
    addon::look_mode = false;
    addon::look_accumulation_mode = 0;
    const auto image = [&](api::format format, VkFormat native, bool output = false) {
      const auto width = output ? OUTPUT_W : INPUT_W;
      const auto height = output ? OUTPUT_H : INPUT_H;
      Image result{};
      Check(device.create_resource({width, height, 1, 1, format, 1, api::memory_heap::gpu_only,
              Usage::unordered_access | Usage::shader_resource | Usage::copy_dest | Usage::copy_source},
              nullptr, Usage::undefined, &result.resource)
          && device.create_resource_view(result.resource, Usage::undefined,
                 api::resource_view_desc(format), &result.view), "allocate Vulkan SR image and view");
      result.ngx = vk::ImageResource(result.view, result.resource, width, height, output, native);
      return result;
    };
    state.color = image(api::format::r16g16b16a16_float, VK_FORMAT_R16G16B16A16_SFLOAT);
    state.output = image(api::format::r16g16b16a16_float, VK_FORMAT_R16G16B16A16_SFLOAT, true);
    state.motion = image(api::format::r16g16_float, VK_FORMAT_R16G16_SFLOAT);
    state.depth = image(api::format::r32_float, VK_FORMAT_R32_SFLOAT);
    state.readback = CreateHostBuffer(*gpu, 2 * OUTPUT_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    std::vector<uint16_t> colors(INPUT_W * INPUT_H * 4);
    std::vector<uint16_t> motion(INPUT_W * INPUT_H * 2);
    std::vector<float> depth(INPUT_W * INPUT_H);
    for (uint32_t i = 0; i < depth.size(); ++i) {
      const auto x = i % INPUT_W, y = i / INPUT_W;
      colors[i * 4] = x < INPUT_W / 2 ? 0x3a00 : 0x3000;
      colors[i * 4 + 1] = x < INPUT_W / 2 ? 0x3000 : 0x3a00;
      colors[i * 4 + 2] = ((x / 16 + y / 16) % 2) ? 0x3600 : 0x3000;
      colors[i * 4 + 3] = 0x3c00;
      motion[i * 2] = 0x1400;
      depth[i] = .1f + .8f * y / INPUT_H;
    }
    const auto begin = [&] {
      Begin(*gpu);
      addon::hooks_enabled = false;
      vk::OnResetCommandList(&list);
      addon::hooks_enabled = true;
      Check(vk::Shadow(&list) != nullptr, "track game command buffer");
    };
    begin();
    const auto upload = [&](Image& target, const auto& input_data) {
      uploads.push_back(UploadImage(*gpu, list, target.resource, target.Native(), input_data.data(),
                                    input_data.size() * sizeof(input_data[0]), INPUT_W, INPUT_H));
    };
    upload(state.color, colors);
    upload(state.motion, motion);
    upload(state.depth, depth);
    SubmitAndWait(*gpu);

    auto previous = Usage::undefined;
    const auto start_frame = [&] {
      ++addon::present_generation;
      begin();
      constexpr auto destination = Usage::copy_dest;
      constexpr auto storage = Usage::unordered_access;
      list.barrier(1, &state.output.resource, &previous, &destination);
      const VkClearColorValue clear{};
      gpu->DeviceProc<PFN_vkCmdClearColorImage>("vkCmdClearColorImage")(
          gpu->command_buffer, state.output.Native(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &PLANE);
      list.barrier(1, &state.output.resource, &destination, &storage);
      previous = storage;
    };
    std::vector<uint16_t> baseline;
    if (real_provider) {
      addon::enabled = false;
      if (use_xess) xess_provider.Open(runtime);
      else provider.Open(gdpa, runtime);
      start_frame();
      if (use_xess) xess_provider.Dispatch(true);
      else provider.Dispatch(true);
      Check(!state.creates && !state.evaluations && !state.nr, "original upscaler runs without NGX inference");
      state.Copy(0);
      state.Submit();
      if (use_xess) xess_provider.VerifyCompute(true);
      Check(state.Verify(&baseline) == 0, "real provider baseline reaches the application output");
      if (use_xess) xess_provider.Enable();
      else provider.Enable();
    }
    for (auto source : {sr::Source::NATIVE, sr::Source::XESS, sr::Source::FFX}) {
      const bool native = source == sr::Source::NATIVE;
      const bool ffx = source == sr::Source::FFX;
      if (use_core && !native) state.sr_calls = core_api;
      if (real_provider && source != (use_xess ? sr::Source::XESS : sr::Source::FFX)) continue;
      const bool verify_nr = ffx || use_xess;
      const char* name = native ? "native" : (ffx ? "FFX" : "XeSS");
      const auto created = state.creates;
      const auto released = state.releases;
      const auto initial = sr::Snapshot();
      for (uint32_t frame = 0; frame < 8; ++frame) {
        const bool nr = frame != 0;
        addon::enabled = nr;
        start_frame();
        state.sr_bound = state.nr_bound = false;
        const auto evaluations = state.evaluations;
        const auto nr_before = state.nr;
        const auto nr_successes = addon::successful_evaluations.load();
        if (native) {
          Native(runtime.get(), *scratch, params, handle);
        } else if (use_xess) {
          xess_provider.Dispatch(false);
        } else if (real_provider) {
          provider.Dispatch(false);
        } else {
          const auto mapped = Map(source, gdpa, frame == 0);
          Check(sr::RecordVk(mapped, runtime, &list) == sr::DispatchResult::SUCCESS,
                "production Vulkan adapter recording succeeds");
        }
        const auto observed = sr::Snapshot();
        const bool nr_ran = state.nr != nr_before;
        const auto game_mode = (use_xess ? sr::GameMode::BALANCED : sr::GameMode::QUALITY);
        std::cout << "VK_SR source=" << name << " frame=" << frame << " token=" << observed.token
                  << " preset=" << observed.create_preset << " quality=" << observed.create_quality
                  << " game_mode=" << static_cast<unsigned>(observed.game_mode)
                  << " ngx_report=" << observed.ngx_preset << " sr_calls=" << state.evaluations - evaluations
                  << " sr_native_inputs=" << state.sr_bound << " nr_calls=" << state.nr - nr_before
                  << " nr_native_md=" << state.nr_bound << std::endl;
        Check(state.evaluations == evaluations + 1 && state.sr_bound && state.creates == created + 1
                  && observed.active && observed.source == source && observed.api == sr::Api::VULKAN
                  && observed.creates == initial.creates + 1 && observed.token == observed.creates
                  && observed.evaluations == initial.evaluations + frame + 1
                  && observed.successes == initial.successes + frame + 1
                  && observed.create_preset == 11 && observed.create_quality == QUALITY
                  && observed.render_confirmed && observed.game_mode == (ffx ? sr::GameMode::UNKNOWN : game_mode)
                  && observed.render_width == INPUT_W && observed.render_height == INPUT_H
                  && observed.output_width == OUTPUT_W && observed.output_height == OUTPUT_H,
              "one real SDK SR evaluation per request, unified settings and original images");
        Check(!nr_ran || (nr && state.nr == nr_before + 1 && state.nr_bound
                          && addon::successful_evaluations.load() == nr_successes + 1),
              "one successful NR evaluation uses the original motion and depth");
        state.Submit();
        if (use_xess) xess_provider.VerifyCompute(false);
        const size_t changed = state.Verify(real_provider && frame == 0 ? &baseline : nullptr, name);
        std::cout << "VK_SR fence=complete copied=SR+downstream changed_rgb_pixels=" << changed << std::endl;
        Check(nr_ran ? changed > 0 : changed == 0, "application output equals SR until an actual NR writeback");
        const bool done = !verify_nr || nr_ran;
        if (!native && done) {
          // A fence alone does not end a replayable recording's lifetime.
          if (use_xess) xess_provider.Destroy();
          else if (real_provider) provider.Destroy();
          else sr::RetireVk(source, ffx ? 1 : 2);
          Check(state.releases == released, "keep replayable SR commands alive until reset");
        }
        vk_test::Require(vk::HookedResetCommandBuffer(gpu->command_buffer, 0), "retire SR recording");
        if (native) release_native();
        sr::ServiceVk();
        if (done) break;
      }
      Check(!verify_nr || state.nr_bound, "Vulkan SR and NR write back with native M+D");
      Check(state.releases == released + 1 && runtime.use_count() == 1 && !sr::Snapshot().active,
            "release one SR feature and its recording leases after confirmed reset");
    }
    Check(!addon::get_module_filename_iat && !state.shutdowns, "SDK session remains live until final shutdown");
  } catch (...) {
    cleanup();
    throw;
  }
  cleanup();
  if (use_core) {
    const bool restored = observer.Close();
    std::cout << "VK_SR NATIVE_NGX borrowed_core_evaluations=" << state.core_evaluations
              << " before_sdk_shutdown=" << observer.returned << " sdk_to_core=" << observer.incoming
              << " core_forwarded=" << observer.outgoing << " same_args=" << observer.forwarded
              << " nr_lease_returns=" << observer.nr_returns << " restored=" << restored << std::endl;
    Check(state.core_evaluations && state.core_evaluations + 1 == state.evaluations && observer.returned
              && observer.incoming == 1 && observer.outgoing == 1 && observer.input_device == gpu->device
              && observer.forwarded && observer.sdk == observer.observed && observer.observed == observer.actual
              && NVSDK_NGX_SUCCEED(observer.actual) && restored,
          "borrowed Core releases before one public SDK Shutdown1 through production observer and detaches");
  }
  Check(*destroyed && state.shutdowns == 1 && state.closed, "close borrowed wrapper and exactly one SDK device session");
  std::cout << (use_xess ? "VK_XESS PASS creates=" : real_provider ? "VK_PROVIDER PASS creates=" : "VK_SR PASS creates=")
            << state.creates << " evaluations=" << state.evaluations
            << " releases=" << state.releases << " nr=" << state.nr << " shutdowns=" << state.shutdowns << std::endl;
}
}  // namespace sr_test_vk
