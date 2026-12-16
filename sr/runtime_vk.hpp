/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <memory>

#include "dev_dispatch_vk.hpp"
#include "frame_vk.hpp"
#include "policy.hpp"
#include "../temporal/native_dlaa_vulkan.hpp"

namespace renodx::addons::dlss5::sr {
namespace vk_runtime {

namespace nexus = renodx::addons::dlss5::internal;
namespace owner = renodx::addons::dlss5::internal::vk;
using Runtime = native_dlaa::RuntimeVk;
using Context = native_dlaa::ContextVk;
using Proof = owner::GuideSubmitProof;

inline DispatchResult Bypass([[maybe_unused]] const FrameVk& frame, [[maybe_unused]] const char* reason,
                             [[maybe_unused]] uint32_t sdk = 0) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  dev::Rejected(frame, {.reason = reason, .sdk = sdk});
#endif
  return DispatchResult::BYPASS;
}

// FFX describes a Vulkan image without its view. In particular, a depth
// plane and a float color image may have the same FFX surface format.
inline VkFormat NativeFormat(reshade::api::format value) {
  using Format = reshade::api::format;
  switch (value) {
    case Format::r8_unorm: return VK_FORMAT_R8_UNORM;
    case Format::r16_unorm: return VK_FORMAT_R16_UNORM;
    case Format::r16_float: return VK_FORMAT_R16_SFLOAT;
    case Format::r32_float: return VK_FORMAT_R32_SFLOAT;
    case Format::r16g16_snorm: return VK_FORMAT_R16G16_SNORM;
    case Format::r16g16_float: return VK_FORMAT_R16G16_SFLOAT;
    case Format::r32g32_float: return VK_FORMAT_R32G32_SFLOAT;
    case Format::r8g8b8a8_unorm: return VK_FORMAT_R8G8B8A8_UNORM;
    case Format::b8g8r8a8_unorm: return VK_FORMAT_B8G8R8A8_UNORM;
    case Format::r10g10b10a2_unorm: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case Format::b10g10r10a2_unorm: return VK_FORMAT_A2R10G10B10_UNORM_PACK32;
    case Format::r11g11b10_float: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case Format::r16g16b16a16_float: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case Format::r32g32b32a32_float: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case Format::d16_unorm: return VK_FORMAT_D16_UNORM;
    case Format::d24_unorm_x8_uint: return VK_FORMAT_X8_D24_UNORM_PACK32;
    case Format::d24_unorm_s8_uint: return VK_FORMAT_D24_UNORM_S8_UINT;
    case Format::d32_float: return VK_FORMAT_D32_SFLOAT;
    case Format::d32_float_s8_uint: return VK_FORMAT_D32_SFLOAT_S8_UINT;
    default: return VK_FORMAT_UNDEFINED;
  }
}

enum class Input { COLOR, MOTION, DEPTH, EXPOSURE, BIAS, OUTPUT };

inline bool Accepts(Input kind, VkFormat format) {
  switch (format) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return kind == Input::DEPTH;
    case VK_FORMAT_R8_UNORM: return kind == Input::BIAS;
    case VK_FORMAT_R16_UNORM: return kind == Input::BIAS || kind == Input::DEPTH;
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT: return kind == Input::BIAS || kind == Input::DEPTH || kind == Input::EXPOSURE;
    case VK_FORMAT_R16G16_SNORM: return kind == Input::MOTION;
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R32G32_SFLOAT: return kind == Input::MOTION || kind == Input::EXPOSURE;
    case VK_FORMAT_UNDEFINED: return false;
    default: return kind == Input::COLOR || kind == Input::OUTPUT;
  }
}

inline bool KnownLayout(VkImageLayout layout, bool depth) {
  switch (layout) {
    case VK_IMAGE_LAYOUT_GENERAL:
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
    case VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL: return true;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: return depth;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return !depth;
    default: return false;
  }
}

// The game owns images and supplied views. The recording owns any missing
// views and the parameter resources until it can no longer be submitted.
struct Recording {
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkDestroyImageView destroy = nullptr;
  std::array<VkImageView, 6> owned{};
  std::shared_ptr<Proof> proof = std::make_shared<Proof>();
  Context::Use use;

  ~Recording() {
    for (auto view : owned) {
      if (view != VK_NULL_HANDLE) destroy(device, view, nullptr);
    }
  }
};

struct Images {
  Recording& recording;
  reshade::api::command_list* list;
  owner::ComputeShadow* shadow;
  PFN_vkCreateImageView create;
  PFN_vkCmdPipelineBarrier barrier;
  native_dlaa::FrameVk frame;
  std::array<VkImageMemoryBarrier, 6> transitions{};
  uint32_t count = 0;
  VkImage read_only_depth = VK_NULL_HANDLE;
  VkMemoryBarrier depth_access{};
#if defined(NR_NEXUS_DEV_CONTROL)
  dev::Rejection rejection{.reason = "image_functions"};
#endif

  bool PrepareBarrier(const ResourceVk& input, VkFormat format, VkImageSubresourceRange range,
                      VkImageLayout layout, bool output) {
    const auto image = reinterpret_cast<uint64_t>(input.image);
    const bool stencil = format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    const auto& ended = shadow->native_depth_pass.ended;
    VkImageAspectFlags proven = 0;
    if (const auto found = shadow->image_states.find(image); found != shadow->image_states.end()) {
      const auto& state = found->second;
#if defined(NR_NEXUS_DEV_CONTROL)
      rejection.tracked_layout = static_cast<int>(state.layout);
#endif
      if (state.ownership_transfer || state.layout != input.layout
          || (state.aspects && (state.aspects & range.aspectMask) != range.aspectMask)) return false;
      proven = state.aspects;
    } else if (stencil && ended.image == input.image) {
#if defined(NR_NEXUS_DEV_CONTROL)
      rejection.tracked_layout = static_cast<int>(ended.state.layout);
#endif
      if (ended.state.layout != input.layout) return false;
      proven = ended.state.aspects;
    }
    if (stencil) {
      // A sampled depth view says nothing about a separately used stencil
      // plane. No image barrier is needed if depth is already readable.
      if (input.layout == layout) {
        read_only_depth = input.image;
        depth_access = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                        .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT};
        return true;
      }
      range.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
      if ((proven & range.aspectMask) != range.aspectMask) return false;
    }
    // Reserve the shadow entry before any commands. A failed allocation must
    // not prevent restoration after the first recorded transition.
    shadow->image_states.try_emplace(image, owner::ComputeShadow::ImageState{input.layout, proven});
    transitions[count++] = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                            .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                            .dstAccessMask = static_cast<VkAccessFlags>(output ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT),
                            .oldLayout = input.layout, .newLayout = layout,
                            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                            .image = input.image, .subresourceRange = range};
    return true;
  }

  // The SDK's range can describe the image rather than the bound view.
  // A known packed view takes precedence even over a depth-only declaration.
  bool SelectDepthView(const ResourceVk& input, VkFormat format, VkImageView& view) {
    constexpr VkImageAspectFlags depth = VK_IMAGE_ASPECT_DEPTH_BIT;
    constexpr VkImageAspectFlags both = depth | VK_IMAGE_ASPECT_STENCIL_BIT;
    auto aspects = input.range.aspectMask;
    const bool depth_only = aspects == 0 || aspects == depth;
    if (format != VK_FORMAT_D24_UNORM_S8_UINT && format != VK_FORMAT_D32_SFLOAT_S8_UINT) return depth_only;
    if (!depth_only && aspects != both && aspects != VK_IMAGE_ASPECT_COLOR_BIT) return false;
    if (view) {
      auto& metadata = owner::native_depth_pass;
      std::shared_lock lock(metadata.mutex);
      const auto found = metadata.views.find({recording.device, view});
      if (found != metadata.views.end()) {
        const auto& actual = found->second;
        const auto& range = actual.range;
        if (actual.image != input.image || actual.format != format || range.baseMipLevel || range.baseArrayLayer) return false;
        aspects = range.aspectMask;
#if defined(NR_NEXUS_DEV_CONTROL)
        rejection.view_aspects = aspects;
#endif
        if (aspects != both) return aspects == depth;
      }
    }
    if (aspects != both) return depth_only;
    view = VK_NULL_HANDLE;
    return true;
  }

  bool Add(const ResourceVk& input, Input kind, uint32_t width, uint32_t height, native_dlaa::ImageVk* target) {
    using namespace reshade::api;
#if defined(NR_NEXUS_DEV_CONTROL)
    rejection = {.reason = "image_extent_or_usage", .aspects = input.range.aspectMask, .input = static_cast<int>(kind),
                 .format = static_cast<int>(input.format), .layout = static_cast<int>(input.layout)};
#endif
    if (input.image == VK_NULL_HANDLE) {
      return input.view == VK_NULL_HANDLE && (kind == Input::EXPOSURE || kind == Input::BIAS);
    }
    if (input.image == read_only_depth) return false;
    for (uint32_t index = 0; index < count; ++index) {
      if (transitions[index].image == input.image) return false;
    }
    const auto image = resource{reinterpret_cast<uint64_t>(input.image)};
    auto* device = list->get_device();
    const auto desc = device->get_resource_desc(image);
    const bool output = kind == Input::OUTPUT;
    const auto usage = output ? resource_usage::unordered_access : resource_usage::shader_resource;
    if (desc.type != resource_type::texture_2d || desc.texture.samples != 1 || (desc.usage & usage) == 0
        || desc.texture.depth_or_layers != 1 || desc.texture.levels == 0
        || input.range.baseMipLevel != 0 || input.range.baseArrayLayer != 0
        || (input.range.levelCount > 1 && !(input.range.levelCount == VK_REMAINING_MIP_LEVELS && desc.texture.levels == 1))
        || (input.range.layerCount > 1 && input.range.layerCount != VK_REMAINING_ARRAY_LAYERS)
        || (input.width != 0 && input.width != desc.texture.width)
        || (input.height != 0 && input.height != desc.texture.height)
        || uint64_t(input.x) + width > desc.texture.width || uint64_t(input.y) + height > desc.texture.height
        || (kind == Input::EXPOSURE && (input.x != 0 || input.y != 0))) return false;
    auto format = NativeFormat(desc.texture.format);
#if defined(NR_NEXUS_DEV_CONTROL)
    rejection.reason = "image_view";
    rejection.actual_format = static_cast<int>(format);
#endif
    if (input.view != VK_NULL_HANDLE) {
      const auto view = resource_view{reinterpret_cast<uint64_t>(input.view)};
      if (device->get_resource_from_view(view).handle != image.handle) return false;
      const auto actual = device->get_resource_view_desc(view);
      if (actual.type != resource_view_type::texture_2d || actual.texture.first_level != 0 || actual.texture.first_layer != 0
          || (actual.texture.level_count != 1 && !(actual.texture.level_count == UINT32_MAX && desc.texture.levels == 1))
          || (actual.texture.layer_count != 1 && actual.texture.layer_count != UINT32_MAX)) return false;
      format = NativeFormat(actual.format);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    rejection.reason = "image_format";
    rejection.actual_format = static_cast<int>(format);
#endif
    if (!Accepts(kind, format) || (input.format != VK_FORMAT_UNDEFINED && input.format != format)) return false;
    const bool stencil = format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    const bool depth = stencil || format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT
                       || format == VK_FORMAT_X8_D24_UNORM_PACK32;
    const VkImageAspectFlags aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    auto view = input.view;
#if defined(NR_NEXUS_DEV_CONTROL)
    rejection.reason = "image_aspect";
#endif
    if (depth) {
      if (!SelectDepthView(input, format, view)) return false;
    } else if (input.range.aspectMask != 0 && input.range.aspectMask != aspect) {
      return false;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    rejection.reason = "image_layout";
#endif
    if (!KnownLayout(input.layout, depth)) return false;
    const VkImageSubresourceRange range{aspect, 0, 1, 0, 1};
    const auto layout = output ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (!PrepareBarrier(input, format, range, layout, output)) return false;
    if (view == VK_NULL_HANDLE) {
#if defined(NR_NEXUS_DEV_CONTROL)
      rejection.reason = "image_view_create";
#endif
      const VkImageViewCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = input.image,
                                       .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format, .subresourceRange = range};
      if (create(recording.device, &info, nullptr, &view) != VK_SUCCESS || view == VK_NULL_HANDLE) return false;
      recording.owned[static_cast<size_t>(kind)] = view;
    }
    *target = {.device = recording.device, .image = input.image, .view = view, .format = format,
               .extent = {desc.texture.width, desc.texture.height}, .range = range, .layout = layout,
               .usage = static_cast<VkImageUsageFlags>(output ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT)};
    return true;
  }

  bool Prepare(const FrameVk& input, const Runtime& runtime) {
    recording.device = input.device;
    const auto get = [&](const char* name) { return runtime.device.device_proc(input.device, name); };
    create = reinterpret_cast<PFN_vkCreateImageView>(get("vkCreateImageView"));
    recording.destroy = reinterpret_cast<PFN_vkDestroyImageView>(get("vkDestroyImageView"));
    barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(get("vkCmdPipelineBarrier"));
    if (!create || !recording.destroy || !barrier || !shadow) return false;
    frame = {.device = input.device, .queue = runtime.device.queue, .commands = input.command_buffer,
             .color_x = input.color.x, .color_y = input.color.y,
             .motion_x = input.motion.x, .motion_y = input.motion.y,
             .depth_x = input.depth.x, .depth_y = input.depth.y,
             .output_x = input.output.x, .output_y = input.output.y,
             .motion_scale_x = input.mv_scale_x, .motion_scale_y = input.mv_scale_y,
             .jitter_x = input.jitter_x, .jitter_y = input.jitter_y,
             .pre_exposure = input.pre_exposure, .exposure_scale = input.exposure_scale,
             .delta_ms = input.frame_time_ms, .reset = input.reset};
    return Add(input.color, Input::COLOR, input.render_width, input.render_height, &frame.color)
        && Add(input.motion, Input::MOTION, input.motion_low_res ? input.render_width : input.output_width,
               input.motion_low_res ? input.render_height : input.output_height, &frame.motion)
        && Add(input.depth, Input::DEPTH, input.render_width, input.render_height, &frame.depth)
        && Add(input.exposure, Input::EXPOSURE, 1, 1, &frame.exposure)
        && Add(input.bias, Input::BIAS, input.render_width, input.render_height, &frame.bias_current_color)
        && Add(input.output, Input::OUTPUT, input.output_width, input.output_height, &frame.output);
  }

  // NGX uses the downstream dispatch. Explicitly expose its temporary states
  // to the inline NR and Present guide readers, then restore the caller contract.
  void Transition() {
    barrier(frame.commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
            read_only_depth ? 1u : 0u, read_only_depth ? &depth_access : nullptr, 0, nullptr, count, transitions.data());
    if (read_only_depth) std::swap(depth_access.srcAccessMask, depth_access.dstAccessMask);
    for (uint32_t index = 0; index < count; ++index) {
      auto& change = transitions[index];
      const auto found = shadow->image_states.find(reinterpret_cast<uint64_t>(change.image));
      if (found != shadow->image_states.end()) found->second = {change.newLayout, change.subresourceRange.aspectMask};
      std::swap(change.oldLayout, change.newLayout);
      std::swap(change.srcAccessMask, change.dstAccessMask);
    }
  }
};

struct FeatureKey {
  uint32_t fixed_width, fixed_height, output_width, output_height;
  int quality;
  bool hdr, automatic, low_res, jittered, inverted;
  Settings settings;
  bool operator==(const FeatureKey&) const = default;
};

struct Stream {
  Source source;
  uintptr_t context;
  FeatureKey key;
  std::shared_ptr<Runtime> runtime;
  Context* dlss = nullptr;
  uint64_t binding = 0;
  std::list<std::unique_ptr<Recording>> recordings;
  std::shared_ptr<Proof> creation;
  std::shared_ptr<Proof> last;
  std::atomic_bool retired = false;
  bool failed = false;
  bool reset = true;

  uint64_t Token() const {
    RuntimeLock lock(nexus::runtime_mutex);
    const auto found = owner::features.find(dlss->feature);
    if (found == owner::features.end() || found->second.ngx.sr_binding.source != source) return 0;
    return found->second.ngx.sr_binding.token;
  }

  bool Close(bool destroying_device) {
    if (dlss == nullptr) return true;
    // A game may have released the old generation and reused the address.
    if (dlss->feature != nullptr && binding != 0 && binding != Token()) dlss->feature = nullptr;
    auto* handle = dlss->feature;
    const auto status = destroying_device ? Context::Release(&dlss, true) : Context::Destroy(&dlss);
    if (handle != nullptr && (dlss == nullptr || dlss->feature == nullptr)) {
      owner::RetireSuperSamplingSource(handle);
    }
    if (destroying_device && status.result != native_dlaa::ResultVk::READY) {
      owner::NoteSuperSamplingRetirementFailure(status);
    }
    return dlss == nullptr;
  }
};

// Only the NGX turn records, releases or removes streams. Context destruction
// can arrive while a call is in flight and only marks the matching lifetime.
// Avoid invoking Vulkan or NGX from a static destructor at process detach.
inline std::mutex streams_mutex;
inline std::list<Stream>* streams = nullptr;
inline std::atomic_bool active{false};
// The NGX turn serializes removals. Keep the device visible until dropping
// the last runtime/loader lease has finished, without holding streams_mutex.
inline VkDevice releasing_device = VK_NULL_HANDLE;

inline bool HasDeviceWork(VkDevice device) {
  std::lock_guard lock(streams_mutex);
  if (releasing_device && (!device || releasing_device == device)) return true;
  return streams && std::ranges::any_of(*streams, [&](const auto& stream) {
    return !device || stream.runtime->device.device == device;
  });
}

inline void Collect(bool shutting_down = false, VkDevice device = VK_NULL_HANDLE, bool destroying = false) {
  if (streams == nullptr) return;
  for (auto it = streams->begin(); it != streams->end();) {
    auto& stream = *it;
    if (device != VK_NULL_HANDLE && stream.runtime->device.device != device) {
      ++it;
      continue;
    }
    if (shutting_down) stream.retired = true;
    if (shutting_down && destroying) {
      stream.recordings.clear();
    } else {
      std::erase_if(stream.recordings, [](const auto& use) {
        return use->proof->recording_ended.load(std::memory_order_acquire);
      });
    }
    // The CPU parameter map is no longer needed once the last Evaluate
    // returned. Views, scratch and recorded resources stay until reset.
    if (shutting_down && !destroying && !stream.recordings.empty() && stream.dlss) {
      stream.dlss->ReleaseParameters();
    }
    if (!stream.retired.load(std::memory_order_acquire) || !stream.recordings.empty()
        || !stream.Close(shutting_down && destroying)) {
      ++it;
      continue;
    }
    // Dropping the last session or loader lease may enter the SDK or loader.
    std::shared_ptr<Runtime> lease;
    {
      std::lock_guard lock(streams_mutex);
      lease = std::move(stream.runtime);
      releasing_device = lease->device.device;
      it = streams->erase(it);
    }
    lease.reset();
    std::lock_guard lock(streams_mutex);
    releasing_device = VK_NULL_HANDLE;
  }
  if (streams->empty()) {
    std::lock_guard lock(streams_mutex);
    delete std::exchange(streams, nullptr);
    active.store(false, std::memory_order_release);
  }
}

inline Stream* Select(const FrameVk& frame, const FeatureKey& key, const std::shared_ptr<Runtime>& runtime,
                      const owner::NativeWsiDevice* device = nullptr) {
  if (streams != nullptr) {
    for (auto& stream : *streams) {
      if (stream.retired.load() || stream.source != frame.source || stream.context != frame.context
          || stream.runtime->device.device != runtime->device.device) continue;
      if (stream.runtime != runtime || stream.key != key
          || (stream.creation && stream.creation->recording_ended.load() && stream.creation->latest.load() == 0)) {
        stream.retired = true;
        continue;
      }
      if (stream.failed) return nullptr;
      if (stream.last && stream.last->latest.load(std::memory_order_acquire) == 0) {
        stream.reset = true;
        // A previous recording still awaiting queue submission may never
        // execute. Do not consume its history on an unrelated command buffer.
        if (!stream.last->recording_ended.load(std::memory_order_acquire)) return nullptr;
      }
      return &stream;
    }
  }
  std::lock_guard lock(streams_mutex);
  // Shutdown marks the device before checking this same registry. Either
  // it sees the first stream and waits for our NGX turn, or this check sees
  // the blocked owner before we record anything on the borrowed list.
  if (!runtime->Current() || (device && device->SrBlocked())) return nullptr;
  if (streams == nullptr) streams = new std::list<Stream>;
  auto& stream = streams->emplace_back();
  stream.source = frame.source;
  stream.context = frame.context;
  stream.key = key;
  stream.runtime = runtime;
  active.store(true, std::memory_order_release);
  return &stream;
}

inline bool Valid(const FrameVk& frame) {
  return frame.source != Source::NATIVE && frame.context != 0 && frame.device && frame.command_buffer
      && frame.render_width && frame.render_height && frame.output_width >= frame.render_width
      && frame.output_height >= frame.render_height && frame.quality >= -1 && frame.quality <= 5
      && std::isfinite(frame.jitter_x) && std::isfinite(frame.jitter_y)
      && std::isfinite(frame.mv_scale_x) && std::isfinite(frame.mv_scale_y)
      && frame.mv_scale_x != 0.f && frame.mv_scale_y != 0.f
      && std::isfinite(frame.pre_exposure) && frame.pre_exposure > 0.f
      && std::isfinite(frame.exposure_scale) && frame.exposure_scale > 0.f
      && std::isfinite(frame.frame_time_ms) && frame.frame_time_ms >= 0.f;
}

}  // namespace vk_runtime

inline void ServiceVk() noexcept {
  if (!vk_runtime::active.load(std::memory_order_acquire) || HoldingRuntimeLock() || InsideDirectCall()
      || SourceScope::current != nullptr || ngx_serial::inside.load(std::memory_order_relaxed) != 0) return;
  const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds(0));
  if (turn.owns()) vk_runtime::Collect();
}

inline void RetireVk(Source source, uintptr_t context) noexcept {
  {
    std::lock_guard lock(vk_runtime::streams_mutex);
    if (vk_runtime::streams == nullptr) return;
    for (auto& stream : *vk_runtime::streams) {
      if (stream.source == source && stream.context == context) stream.retired = true;
    }
  }
  ServiceVk();
}

inline void ShutdownVk(VkDevice device, bool destroying) noexcept {
  while (vk_runtime::HasDeviceWork(device)) {
    const ngx_serial::PresentTurn turn(true, std::chrono::milliseconds(25));
    if (!turn.owns()) continue;
    vk_runtime::Collect(true, device, destroying);
    return;
  }
}

// Shared by the application adapter and the native GPU fixture. The caller
// supplies a live SuperSampling device session and the actual borrowed list.
inline DispatchResult RecordVk(const FrameVk& input, const std::shared_ptr<native_dlaa::RuntimeVk>& runtime,
                               reshade::api::command_list* list) noexcept {
  using namespace vk_runtime;
  const auto settings = ReadSettings();
  if (!settings.enabled || !Valid(input) || SourceScope::current || InsideDirectCall()
      || !runtime || !list || list->get_native() != reinterpret_cast<uint64_t>(input.command_buffer)
      || list->get_device()->get_api() != reshade::api::device_api::vulkan
      || list->get_device()->get_native() != reinterpret_cast<uint64_t>(input.device)
      || runtime->device.device != input.device || !runtime->device.queue
      || (input.physical_device && input.physical_device != runtime->device.physical)
      || (input.instance && input.instance != runtime->device.instance)) return Bypass(input, "record_identity");
  const nexus::CallbackScope callback;
  if (!callback) return Bypass(input, "record_disabled");
  bool evaluated = false;
  try {
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return Bypass(input, "ngx_busy");
    // The application can initiate shutdown while a dispatch is obtaining
    // the shared session. Recheck after acquiring the same turn as retirement.
    if (!runtime->Current()) return Bypass(input, "runtime_retired");
    const auto device = owner::NativeWsiDeviceFor(input.device);
    if ((device && device->SrBlocked()) || (!device && runtime->session_current)) return Bypass(input, "device_retiring");
    SourceScope source(input.source, settings, static_cast<uint32_t>(input.output.layout), runtime->identity);
    Collect(false, input.device);
    const int inferred = QualityFromDimensions(input.render_width, input.render_height, input.output_width, input.output_height);
    int quality = settings.quality >= 0 ? settings.quality : input.quality;
    if (quality < 0 && !input.dynamic_resolution) quality = inferred;
    const FeatureKey key{input.dynamic_resolution ? 0 : input.render_width,
                         input.dynamic_resolution ? 0 : input.render_height, input.output_width, input.output_height,
                         quality, input.hdr, input.auto_exposure, input.motion_low_res, input.motion_jittered,
                         input.depth_inverted, settings};
    auto* stream = Select(input, key, runtime, device.get());
    if (!stream) return Bypass(input, "stream_unavailable");
    const bool reset = std::exchange(stream->reset, true);
    auto recording = std::make_unique<Recording>();
    Images images{.recording = *recording, .list = list, .shadow = owner::Shadow(list)};
    if (!images.Prepare(input, *runtime)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      dev::Rejected(input, images.rejection);
#endif
      return DispatchResult::BYPASS;
    }
    if (!stream->dlss) {
      const auto created = Context::CreateConfigured(runtime.get(), {
          .width = input.render_width, .height = input.render_height, .hdr = input.hdr,
          .depth_inverted = input.depth_inverted, .motion_low_resolution = input.motion_low_res,
          .motion_includes_jitter = input.motion_jittered, .auto_exposure = input.auto_exposure},
          &stream->dlss, [&](NVSDK_NGX_Parameter* parameters) {
            parameters->Set(NVSDK_NGX_Parameter_OutWidth, input.output_width);
            parameters->Set(NVSDK_NGX_Parameter_OutHeight, input.output_height);
            parameters->Set(NVSDK_NGX_Parameter_PerfQualityValue, quality >= 0 ? quality : inferred);
            ApplySettings(parameters, settings);
          });
      if (created.result != native_dlaa::ResultVk::READY) {
        stream->failed = created.result != native_dlaa::ResultVk::BUSY;
        return Bypass(input, created.reason ? created.reason : "context_create", static_cast<uint32_t>(created.sdk));
      }
    }
    auto* dlss = stream->dlss;
    if (dlss->feature != nullptr && (!stream->binding || stream->binding != stream->Token())) {
      dlss->feature = nullptr;
      stream->retired = true;
      return Bypass(input, "binding_expired");
    }

    recording->proof->expected = runtime->device.queue;
    owner::guide_submissions.Register(input.command_buffer, recording->proof);
    auto& current = *stream->recordings.emplace_back(std::move(recording));
    struct Restore {
      Images& images;
      bool transitioned = false;
      ~Restore() {
        if (transitioned) images.Transition();
        owner::RestoreComputeState(images.list);
      }
    } restore{images};

    if (dlss->feature == nullptr) {
      stream->creation = current.proof;
      stream->failed = true;
      const auto result = owner::CreateBody(owner::kCreate1, input.device, input.command_buffer,
          NVSDK_NGX_Feature_SuperSampling, dlss->parameters, &dlss->feature, [&] {
            const DirectCallScope direct;
            return runtime->api.create(input.device, input.command_buffer, NVSDK_NGX_Feature_SuperSampling,
                                       dlss->parameters, &dlss->feature);
          });
      if (NVSDK_NGX_FAILED(result) || dlss->feature == nullptr) return Bypass(input, "ngx_create", static_cast<uint32_t>(result));
      stream->binding = stream->Token();
      if (!stream->binding) return Bypass(input, "binding_missing");
      stream->failed = false;
    }
    dlss->BindEvaluation(images.frame, current.use, input.render_width, input.render_height, reset || input.reset);
    if (input.bias.image) {
      dlss->parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_SubrectBase_X, input.bias.x);
      dlss->parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_SubrectBase_Y, input.bias.y);
    }
    images.Transition();
    restore.transitioned = true;
    stream->last = current.proof;
    stream->failed = true;
    const auto result = owner::EvaluateBody(input.command_buffer, dlss->feature, dlss->parameters, -1, [&] {
      // The common observer sees this call exactly once, even if the Core
      // beneath the public SDK also has its native exports hooked.
      const DirectCallScope direct;
      evaluated = true;
      return runtime->api.evaluate(input.command_buffer, dlss->feature, dlss->parameters, nullptr);
    });
    if (NVSDK_NGX_FAILED(result)) return DispatchResult::FAILED;
    stream->failed = false;
    stream->reset = false;
    return DispatchResult::SUCCESS;
  } catch (...) {
    return evaluated ? DispatchResult::FAILED : Bypass(input, "exception");
  }
}

inline DispatchResult DispatchVk(const FrameVk& frame) noexcept {
  using namespace vk_runtime;
  if (!enabled.load(std::memory_order_relaxed) || !Valid(frame) || InsideDirectCall() || SourceScope::current != nullptr) {
    return Bypass(frame, "dispatch_input");
  }
  const nexus::CallbackScope callback;
  if (!callback) return Bypass(frame, "dispatch_disabled");
  const auto device = owner::NativeWsiDeviceFor(frame.device);
  if (!device) return Bypass(frame, "device_not_tracked");
  if (!device->sr_loader_ready.load(std::memory_order_acquire)) return Bypass(frame, "loader_unavailable");
  if (!device->dispatch.game_queue || (device->dispatch.game_queue_flags & VK_QUEUE_COMPUTE_BIT) == 0) {
    return Bypass(frame, "compute_queue");
  }
  if ((frame.physical_device && frame.physical_device != device->sr_loader.physical)
      || (frame.instance && frame.instance != device->sr_loader.instance)) return Bypass(frame, "loader_identity");
  reshade::api::command_list* list = nullptr;
  {
    std::shared_lock lock(owner::command_lists_mutex);
    const auto found = owner::command_lists.find(frame.command_buffer);
    if (found == owner::command_lists.end() || found->second.device->get_native() != reinterpret_cast<uint64_t>(frame.device)) {
      return Bypass(frame, "command_buffer");
    }
    list = found->second.list;
  }
  // Submission receipts name only directly submitted command buffers.
  // A known secondary cannot advance this feature's temporal history.
  bool secondary = false;
  const auto queue = owner::BorrowedPrimaryQueue(frame.device, frame.command_buffer, &secondary);
  if (secondary) return Bypass(frame, "secondary");
  if (queue && queue != device->dispatch.game_queue) return Bypass(frame, "queue_mismatch");
  native_dlaa::StatusVk status;
  const auto runtime = owner::AcquireSuperSampling(frame.device, device->dispatch.game_queue, &status);
  if (!runtime) return Bypass(frame, status.reason ? status.reason : "runtime", static_cast<uint32_t>(status.sdk));
  return RecordVk(frame, runtime, list);
}

}  // namespace renodx::addons::dlss5::sr
