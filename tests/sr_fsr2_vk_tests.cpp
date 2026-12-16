/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <include/reshade.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "sr/fsr2.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;

// Independent x64 fixtures for the public standalone Vulkan ABI. Handles
// are tokens. This exercises Detours and dispatch selection without a GPU.
struct Backend {
  uintptr_t callbacks[12];
  void* scratch;
  size_t bytes;
};
struct Creation {
  uint32_t flags, width, height, output_width, output_height;
  Backend backend;
  VkDevice device;
};
struct Description {
  uint32_t type, format, width, height, depth, mips, flags, state;
  bool is_depth;
  VkImageView view;
};
struct Compact {
  VkImage image;
  Description description;
};
struct Named {
  VkImage image;
  wchar_t name[64];
  Description description;
};
template <class Image>
struct Frame {
  VkCommandBuffer commands;
  Image color, depth, motion, exposure, reactive, transparency, output;
  float jitter_x, jitter_y, scale_x, scale_y;
  uint32_t width, height;
  bool sharpen;
  float sharpness, milliseconds, pre_exposure;
  bool reset;
  float near_z, far_z, fov;
};
static_assert(sizeof(Creation) == 144 && sizeof(Compact) == 56 && sizeof(Named) == 184);
static_assert(offsetof(Frame<Compact>, reset) == 440 && offsetof(Frame<Named>, reset) == 1336);

template <typename Handle>
Handle Token(uintptr_t value) {
  return reinterpret_cast<Handle>(value);
}

template <typename Image>
Frame<Image> Input() {
  const auto resource = [](uintptr_t id, uint32_t width, uint32_t height, uint32_t format) {
    Image image{};
    image.image = Token<VkImage>(id);
    image.description = {2, format, width, height, 1, 1, 0, 2, false, Token<VkImageView>(id + 100)};
    return image;
  };
  constexpr bool compact = sizeof(Image) == 56;
  Frame<Image> input{.commands = Token<VkCommandBuffer>(3),
                     .color = resource(10, 96, 54, 3), .depth = resource(11, 96, 54, compact ? 16 : 19),
                     .motion = resource(12, 96, 54, compact ? 9 : 10), .exposure = resource(13, 1, 1, compact ? 16 : 19),
                     .reactive = resource(14, 96, 54, compact ? 15 : 16), .output = resource(15, 144, 81, 3),
                     .jitter_x = -0.25f, .jitter_y = 0.125f, .scale_x = 96.f, .scale_y = -54.f,
                     .width = 96, .height = 54, .milliseconds = 16.f, .pre_exposure = 2.f};
  input.depth.description.is_depth = true;
  input.output.description.state = 1;
  return input;
}

bool enabled = true, fail = false, original_reset = false;
int factory_result = 0, original_result = 0, originals = 0, attempts = 0, retired_count = 0, wrong_api = 0;
const void* forwarded = nullptr;
size_t reset_offset = offsetof(Frame<Named>, reset);
sr::FrameVk accepted;
bool Enabled() noexcept { return enabled; }
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Proc(VkDevice, const char*) { return nullptr; }
sr::DispatchResult Evaluate12(const sr::FrameDx12&) noexcept {
  ++wrong_api;
  return sr::DispatchResult::BYPASS;
}
void Retire12(sr::Source, uintptr_t) noexcept { ++wrong_api; }
void RetireVk(sr::Source source, uintptr_t id) noexcept {
  if (source == sr::Source::FFX && id != 0) ++retired_count;
}
sr::DispatchResult EvaluateVk(const sr::FrameVk& frame) noexcept {
  ++attempts;
  // Model the common runtime's device, command buffer and view validation.
  if (frame.device != Token<VkDevice>(1) || frame.physical_device != Token<VkPhysicalDevice>(2)
      || frame.command_buffer != Token<VkCommandBuffer>(3) || frame.output.image != Token<VkImage>(15)
      || frame.output.view != Token<VkImageView>(115)) return sr::DispatchResult::BYPASS;
  accepted = frame;
  return fail ? sr::DispatchResult::FAILED : sr::DispatchResult::SUCCESS;
}
}  // namespace

extern "C" {
__declspec(dllexport) __declspec(noinline) int ffxFsr2GetInterfaceVK(
    Backend* backend, void* scratch, size_t bytes, VkPhysicalDevice, PFN_vkGetDeviceProcAddr) {
  for (uintptr_t i = 0; i < 12; ++i) backend->callbacks[i] = 1000 + i;
  backend->scratch = scratch;
  backend->bytes = bytes;
  return factory_result;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextCreate(int* context, const Creation*) {
  ++*context;
  return 0;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextDispatch(int*, const void* input) {
  ++originals;
  forwarded = input;
  original_reset = static_cast<const std::byte*>(input)[reset_offset] == std::byte{1};
  return original_result;
}
__declspec(dllexport) __declspec(noinline) int ffxFsr2ContextDestroy(int* context) {
  --*context;
  return 0;
}
}

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FSR2 VK failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main() {
  const auto module = GetModuleHandleW(nullptr);
  const auto factory = reinterpret_cast<decltype(&ffxFsr2GetInterfaceVK)>(GetProcAddress(module, "ffxFsr2GetInterfaceVK"));
  const auto create = reinterpret_cast<decltype(&ffxFsr2ContextCreate)>(GetProcAddress(module, "ffxFsr2ContextCreate"));
  const auto dispatch = reinterpret_cast<decltype(&ffxFsr2ContextDispatch)>(GetProcAddress(module, "ffxFsr2ContextDispatch"));
  const auto destroy = reinterpret_cast<decltype(&ffxFsr2ContextDestroy)>(GetProcAddress(module, "ffxFsr2ContextDestroy"));
  CHECK(factory && create && dispatch && destroy);
  bool core = true;
  CHECK(sr::fsr2::Install(module, nullptr, nullptr, Enabled, nullptr, nullptr, EvaluateVk, RetireVk, &core) && !core);
  CHECK(sr::fsr2::Install(module, Evaluate12, Retire12, Enabled, nullptr, nullptr, EvaluateVk, RetireVk, &core) && core);
  int context = 0;
  int scratch = 0, other = 0;
  Creation config{1 | 4 | 8 | 64, 96, 54, 144, 81, {}, Token<VkDevice>(1)};
  auto input = Input<Named>();
  factory_result = -3;
  CHECK(factory(&config.backend, &scratch, sizeof(scratch), Token<VkPhysicalDevice>(2), Proc) == -3);
  CHECK(create(&context, &config) == 0 && dispatch(&context, &input) == 0 && forwarded == &input);
  CHECK(destroy(&context) == 0 && attempts == 0 && retired_count == 0);
  factory_result = 0;
  CHECK(factory(&config.backend, &scratch, sizeof(scratch), Token<VkPhysicalDevice>(2), Proc) == 0);
  auto unknown = config;
  unknown.backend.scratch = &other;
  CHECK(create(&context, &unknown) == 0 && dispatch(&context, &input) == 0 && destroy(&context) == 0);
  unknown = config;
  ++unknown.backend.callbacks[5];
  CHECK(create(&context, &unknown) == 0 && dispatch(&context, &input) == 0 && destroy(&context) == 0);
  CHECK(attempts == 0 && originals == 3 && retired_count == 0);

  // Identical callbacks can belong to a different adapter. The most
  // recent factory call must not redirect the first scratch allocation.
  CHECK(factory(&unknown.backend, &other, sizeof(other), Token<VkPhysicalDevice>(4), Proc) == 0);
  CHECK(create(&context, &config) == 0);
  auto invalid = input;
  invalid.output.description.view = VK_NULL_HANDLE;
  CHECK(dispatch(&context, &invalid) == 0 && forwarded == &invalid);
  invalid = input;
  invalid.depth.description.state = 1;
  CHECK(dispatch(&context, &invalid) == 0);
  invalid = input;
  --invalid.motion.description.width;
  CHECK(dispatch(&context, &invalid) == 0 && attempts == 0 && originals == 6);
  invalid = input;
  invalid.output.description.view = input.color.description.view;
  CHECK(dispatch(&context, &invalid) == 0 && attempts == 1 && originals == 7);
  CHECK(dispatch(&context, &input) == 0 && attempts == 2 && originals == 7);
  CHECK(accepted.source == sr::Source::FFX && accepted.context != 0 && accepted.get_device_proc_addr == Proc);
  CHECK(accepted.reset && accepted.depth_inverted && accepted.motion_low_res && accepted.motion_jittered
        && accepted.hdr && accepted.dynamic_resolution && accepted.pre_exposure == 2.f);
  CHECK(accepted.jitter_x == -0.25f && accepted.jitter_y == 0.125f && accepted.mv_scale_y == -54.f);
  CHECK(accepted.color.image == input.color.image && accepted.depth.view == input.depth.description.view
        && accepted.motion.view == input.motion.description.view && accepted.exposure.image == input.exposure.image
        && accepted.bias.image == input.reactive.image && accepted.output.width == 144 && accepted.output.height == 81);
  CHECK(accepted.depth.range.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT
        && accepted.depth.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        && accepted.output.layout == VK_IMAGE_LAYOUT_GENERAL);
  const auto first = accepted.context;
  CHECK(dispatch(&context, &input) == 0 && !accepted.reset && originals == 7);
  enabled = false;
  original_result = -5;
  CHECK(dispatch(&context, &input) == -5 && original_reset && !input.reset && retired_count == 0);
  original_result = 0;
  CHECK(dispatch(&context, &input) == 0 && original_reset && !input.reset && retired_count == 1);
  CHECK(dispatch(&context, &input) == 0 && !original_reset && forwarded == &input && originals == 10);
  CHECK(destroy(&context) == 0);

  enabled = true;
  auto compact = Input<Compact>();
  reset_offset = offsetof(Frame<Compact>, reset);
  CHECK(create(&context, &config) == 0 && dispatch(&context, &compact) == 0 && originals == 10);
  CHECK(accepted.context != first && accepted.reset && accepted.output.view == compact.output.description.view);
  fail = true;
  CHECK(dispatch(&context, &compact) == sr::fsr2::abi::BACKEND_ERROR && originals == 10);
  CHECK(destroy(&context) == 0 && context == 0 && retired_count == 3 && wrong_api == 0);
  sr::fsr2::Sweep();
  sr::fsr2::Uninstall();
  CHECK(dispatch(&context, &compact) == 0 && originals == 11);
  std::puts("SR FSR2 VK PASS evidence=MOCK named=1 compact=1 fallback=1 reset=1 failed=1");
  return 0;
}
