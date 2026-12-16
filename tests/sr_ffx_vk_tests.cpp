/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <include/reshade.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "sr/ffx_dx12.hpp"

#include <ffx_api/ffx_framegeneration.h>
#include <ffx_api/ffx_upscale.h>
#include <ffx_api/vk/ffx_api_vk.h>

namespace {
namespace sr = renodx::addons::dlss5::sr;
namespace abi = sr::ffx::internal;

static_assert(abi::BACKEND_VK == FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK);
static_assert(sizeof(abi::Header) == offsetof(ffxCreateBackendVKDesc, vkDevice));
static_assert(sizeof(abi::Header) + sizeof(abi::DevicesVk) == sizeof(ffxCreateBackendVKDesc));
static_assert(sizeof(abi::Header) + offsetof(abi::DevicesVk, physical_device) == offsetof(ffxCreateBackendVKDesc, vkPhysicalDevice));
static_assert(sizeof(abi::Header) + offsetof(abi::DevicesVk, get_device_proc_addr) == offsetof(ffxCreateBackendVKDesc, vkDeviceProcAddr));
static_assert(sizeof(abi::Resource) == sizeof(FfxApiResource));
static_assert(offsetof(abi::Resource, usage) == offsetof(FfxApiResource, description) + offsetof(FfxApiResourceDescription, usage));
static_assert(sizeof(abi::DispatchInfo) == sizeof(ffxDispatchDescUpscale));
static_assert(offsetof(abi::DispatchInfo, commands) == offsetof(ffxDispatchDescUpscale, commandList));
static_assert(offsetof(abi::DispatchInfo, output) == offsetof(ffxDispatchDescUpscale, output));
static_assert(abi::USAGE_UAV == FFX_API_RESOURCE_USAGE_UAV && abi::USAGE_DEPTH == FFX_API_RESOURCE_USAGE_DEPTHTARGET
              && abi::USAGE_STENCIL == FFX_API_RESOURCE_USAGE_STENCILTARGET);

bool enabled = true, game_reset = false, destroy_failed = false;
uint32_t created = 0, forwarded = 0, external = 0, unexpected_dx12 = 0;
uint32_t replaced = 0, failed_count = 0, bypassed = 0, retired_count = 0;
uintptr_t last_retired = 0;
sr::FrameVk received;
sr::DispatchResult outcome = sr::DispatchResult::SUCCESS;

bool Enabled() noexcept { return enabled; }
sr::DispatchResult EvaluateDx12(const sr::FrameDx12&) noexcept {
  ++unexpected_dx12;
  return sr::DispatchResult::FAILED;
}
void RetireDx12(sr::Source, uintptr_t) noexcept { ++unexpected_dx12; }
sr::DispatchResult Evaluate(const sr::FrameVk& frame) noexcept {
  received = frame;
  switch (outcome) {
    case sr::DispatchResult::SUCCESS: ++replaced; break;
    case sr::DispatchResult::FAILED: ++failed_count; break;
    case sr::DispatchResult::BYPASS: ++bypassed; break;
  }
  return outcome;
}
void Retire(sr::Source source, uintptr_t lifetime) noexcept {
  if (source == sr::Source::FFX) {
    last_retired = lifetime;
    ++retired_count;
  }
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Resolve(VkDevice, const char*) { return nullptr; }

// No loader or GPU. Use the SDK import helpers to build the actual FFX wire
// descriptors, with distinct opaque tokens for the borrowed Vulkan handles.
FfxApiResource Image(uintptr_t identity, VkFormat format, uint32_t width, uint32_t height, uint32_t state,
                     VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT) {
  const auto image = reinterpret_cast<VkImage>(identity);
  const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D, .format = format,
                               .extent = {width, height, 1}, .mipLevels = 1, .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT, .usage = usage};
  return ffxApiGetResourceVK(image, ffxApiGetImageResourceDescriptionVK(image, info, 0), state);
}
}  // namespace

extern "C" {
__declspec(noinline) ffxReturnCode_t ffxCreateContext(
    ffxContext* context, ffxCreateContextDescHeader*, const ffxAllocationCallbacks*) {
  ++created;
  *context = &created;
  return 0;
}
__declspec(noinline) ffxReturnCode_t ffxDestroyContext(ffxContext* context, const ffxAllocationCallbacks*) {
  if (destroy_failed) return FFX_API_RETURN_ERROR;
  *context = nullptr;
  return 0;
}
__declspec(noinline) ffxReturnCode_t ffxDispatch(ffxContext*, const ffxDispatchDescHeader* header) {
  if (header->type == FFX_API_DISPATCH_DESC_TYPE_UPSCALE) {
    game_reset = reinterpret_cast<const ffxDispatchDescUpscale*>(header)->reset;
    ++forwarded;
  } else if (header->type == FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE) {
    ++external;
  }
  return 0;
}
}

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FFX Vulkan test failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main() {
  const auto module = GetModuleHandleW(nullptr);
  const auto create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(module, "ffxCreateContext"));
  const auto dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(module, "ffxDispatch"));
  const auto destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(module, "ffxDestroyContext"));
  CHECK(create && dispatch && destroy);
  ffxCreateBackendVKDesc backend{{FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK},
                                 reinterpret_cast<VkDevice>(&created), reinterpret_cast<VkPhysicalDevice>(&retired_count), Resolve};
  ffxOverrideVersion version{{FFX_API_DESC_TYPE_OVERRIDE_VERSION, &backend.header}};
  ffxCreateContextDescUpscale init{
      .header = {FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE, &version.header},
      .flags = FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE | FFX_UPSCALE_ENABLE_DEPTH_INVERTED
          | FFX_UPSCALE_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION | FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION,
      .maxRenderSize = {640, 360}, .maxUpscaleSize = {960, 540}};
  ffxDispatchDescUpscale frame{
      .header = {FFX_API_DISPATCH_DESC_TYPE_UPSCALE}, .commandList = &forwarded,
      .color = Image(1, VK_FORMAT_R16G16B16A16_SFLOAT, 640, 360, FFX_API_RESOURCE_STATE_RENDER_TARGET),
      .depth = Image(2, VK_FORMAT_D32_SFLOAT_S8_UINT, 640, 360, FFX_API_RESOURCE_STATE_COMPUTE_READ),
      .motionVectors = Image(3, VK_FORMAT_R16G16_SFLOAT, 640, 360, FFX_API_RESOURCE_STATE_COPY_SRC),
      .exposure = Image(4, VK_FORMAT_R32_SFLOAT, 1, 1, FFX_API_RESOURCE_STATE_GENERIC_READ),
      .reactive = Image(5, VK_FORMAT_R8_UNORM, 640, 360, FFX_API_RESOURCE_STATE_COMMON),
      .output = Image(6, VK_FORMAT_R16G16B16A16_SFLOAT, 960, 540, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS,
                      VK_IMAGE_USAGE_STORAGE_BIT),
      .jitterOffset = {-0.25f, 0.125f}, .motionVectorScale = {-480.f, 270.f},
      .renderSize = {480, 270}, .frameTimeDelta = 12.5f, .preExposure = 0.75f};
  frame.color.description.mipCount = 0;  // FFX full mip chain, base level is valid.
  ffxContext context = nullptr;
  CHECK(sr::ffx::Install(module, EvaluateDx12, RetireDx12, Enabled));
  CHECK(create(&context, &init.header, nullptr) == 0 && abi::contexts.empty());
  CHECK(dispatch(&context, &frame.header) == 0 && forwarded == 1);
  CHECK(destroy(&context, nullptr) == 0);
  sr::ffx::Uninstall();

  enabled = false;
  CHECK(sr::ffx::Install(module, EvaluateDx12, RetireDx12, Enabled, Evaluate, Retire));
  CHECK(create(&context, &init.header, nullptr) == 0);
  CHECK(dispatch(&context, &frame.header) == 0 && forwarded == 2);
  enabled = true;
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 1 && forwarded == 2);
  const auto lifetime = received.context;
  CHECK(received.source == sr::Source::FFX && lifetime != 0 && received.reset);
  CHECK(received.device == backend.vkDevice && received.physical_device == backend.vkPhysicalDevice
        && received.get_device_proc_addr == Resolve && !received.instance && received.command_buffer == frame.commandList);
  CHECK(received.hdr && received.depth_inverted && received.motion_low_res && received.motion_jittered
        && received.dynamic_resolution && !received.auto_exposure);
  CHECK(received.render_width == 480 && received.render_height == 270
        && received.output_width == 960 && received.output_height == 540);
  CHECK(received.mv_scale_x == -480.f && received.mv_scale_y == 270.f
        && received.jitter_x == -0.25f && received.jitter_y == 0.125f);
  CHECK(received.frame_time_ms == 12.5f && received.pre_exposure == 0.75f);
  CHECK(received.color.image == frame.color.resource && received.color.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
        && received.color.width == 640 && received.color.height == 360 && !received.color.view);
  CHECK(received.depth.image == frame.depth.resource && received.depth.format == VK_FORMAT_D32_SFLOAT_S8_UINT
        && received.depth.range.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && received.depth.range.levelCount == 1
        && received.depth.range.layerCount == 1 && received.depth.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  CHECK(received.motion.image == frame.motionVectors.resource && received.motion.format == VK_FORMAT_R16G16_SFLOAT
        && received.motion.layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  CHECK(received.exposure.image == frame.exposure.resource && received.exposure.layout == VK_IMAGE_LAYOUT_GENERAL
        && received.exposure.format == VK_FORMAT_R32_SFLOAT && received.exposure.range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
  CHECK(received.bias.image == frame.reactive.resource && received.bias.format == VK_FORMAT_R8_UNORM);
  CHECK(received.output.image == frame.output.resource && received.output.layout == VK_IMAGE_LAYOUT_GENERAL
        && received.output.format == VK_FORMAT_R16G16B16A16_SFLOAT && !received.output.view);
  ffxApiHeader prepare{FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE};
  CHECK(dispatch(&context, &prepare) == 0 && external == 1);
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 2 && !received.reset && forwarded == 2);

  const auto fallback = [&](const auto& mutate) {
    auto invalid = frame;
    mutate(invalid);
    const auto before = forwarded;
    return dispatch(&context, &invalid.header) == 0 && forwarded == before + 1 && !invalid.reset
        && replaced == 2 && retired_count == 1;
  };
  CHECK(fallback([](auto& f) { f.depth.state = FFX_API_RESOURCE_STATE_INDIRECT_ARGUMENT; }) && game_reset);
  CHECK(fallback([](auto& f) { f.depth.description.depth = 0; }) && !game_reset);
  CHECK(fallback([](auto& f) { f.color.description.depth = 2; }));
  CHECK(fallback([](auto& f) { f.motionVectors.description.usage |= FFX_API_RESOURCE_USAGE_ARRAYVIEW; }));
  CHECK(fallback([](auto& f) { f.color.description.flags = FFX_API_RESOURCE_FLAGS_UNDEFINED; }));
  CHECK(fallback([](auto& f) { f.output.description.usage = FFX_API_RESOURCE_USAGE_READ_ONLY; }));
  CHECK(fallback([](auto& f) { f.motionVectors.description.format = FFX_API_SURFACE_FORMAT_UNKNOWN; }));
  CHECK(fallback([](auto& f) { f.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_PQ; }));
  CHECK(fallback([](auto& f) { f.commandList = nullptr; }));
  CHECK(fallback([](auto& f) { f.exposure.description.format = FFX_API_SURFACE_FORMAT_UNKNOWN; }));
  CHECK(forwarded == 12 && last_retired == lifetime);

  outcome = sr::DispatchResult::FAILED;
  CHECK(dispatch(&context, &frame.header) == FFX_API_RETURN_ERROR_RUNTIME_ERROR && failed_count == 1 && forwarded == 12);
  outcome = sr::DispatchResult::BYPASS;
  CHECK(dispatch(&context, &frame.header) == 0 && bypassed == 1 && forwarded == 13 && game_reset && retired_count == 1);
  outcome = sr::DispatchResult::SUCCESS;
  CHECK(dispatch(&context, &frame.header) == 0 && received.reset && replaced == 3);

  // Reuse an address across a successful context replacement. No flags,
  // motion grid or retirement callback can leak across lifetimes.
  backend.vkDeviceProcAddr = nullptr;
  init.flags = FFX_UPSCALE_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
  CHECK(create(&context, &init.header, nullptr) == 0 && retired_count == 2 && last_retired == lifetime);
  frame.upscaleSize = {800, 450};
  CHECK(dispatch(&context, &frame.header) == 0 && forwarded == 14 && !game_reset);
  frame.motionVectors = Image(7, VK_FORMAT_R32G32_SFLOAT, 800, 450, FFX_API_RESOURCE_STATE_COMPUTE_READ);
  frame.motionVectorScale = {800.f, -450.f};
  frame.reactive = frame.exposure;
  frame.depth = Image(8, VK_FORMAT_R32_SFLOAT, 640, 360, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 4 && received.context != lifetime && received.reset);
  CHECK(!received.get_device_proc_addr && !received.motion_low_res && !received.depth_inverted
        && !received.motion_jittered && received.mv_scale_y == -450.f && received.output_width == 800);
  CHECK(received.auto_exposure && !received.exposure.image && !received.bias.image
        && received.depth.format == VK_FORMAT_R32_SFLOAT && received.depth.range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
  destroy_failed = true;
  CHECK(destroy(&context, nullptr) == FFX_API_RETURN_ERROR && retired_count == 2);
  destroy_failed = false;
  CHECK(destroy(&context, nullptr) == 0 && retired_count == 3 && last_retired == received.context);
  backend.vkPhysicalDevice = VK_NULL_HANDLE;
  CHECK(create(&context, &init.header, nullptr) == 0 && abi::contexts.empty());
  CHECK(dispatch(&context, &frame.header) == 0 && forwarded == 15);
  backend.vkPhysicalDevice = reinterpret_cast<VkPhysicalDevice>(&retired_count);
  backend.header.type = 0x02000003;
  CHECK(create(&context, &init.header, nullptr) == 0 && abi::contexts.empty());
  backend.header.type = 0x01000003;
  init.flags |= 1u << 9;
  CHECK(create(&context, &init.header, nullptr) == 0 && abi::contexts.empty());
  init.flags &= ~(1u << 9);
  CHECK(create(&context, &init.header, nullptr) == 0);
  CHECK(dispatch(&context, &frame.header) == 0 && replaced == 5);
  namespace guard = renodx::addons::dlss5::detour_guard;
  CHECK(guard::Detach(abi::hooks.slots[0].hooks[0]) == guard::Removal::kDetached);
  sr::ffx::Sweep();
  CHECK(abi::contexts.empty() && retired_count == 4 && last_retired == received.context);
  CHECK(destroy(&context, nullptr) == 0 && !context && !unexpected_dx12);
  sr::ffx::Uninstall();

  for (const auto format : {VK_FORMAT_D16_UNORM, VK_FORMAT_D16_UNORM_S8_UINT, VK_FORMAT_X8_D24_UNORM_PACK32,
                            VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT,
                            VK_FORMAT_R16_UNORM, VK_FORMAT_R32_SFLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32,
                            VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_R8G8B8A8_UNORM}) {
    const auto description = Image(9, format, 2, 2, FFX_API_RESOURCE_STATE_COMMON).description;
    CHECK(abi::ImageFormat(description.format, description.usage) == format);
  }
  std::printf("SR FFX Vulkan PASS replaced=%u fallback=%u failed=%u retired=%u external=%u\n",
              replaced, forwarded, failed_count, retired_count, external);
  return 0;
}
