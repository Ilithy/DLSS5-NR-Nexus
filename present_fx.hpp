/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in dlssnr.hpp's internal namespace. A technique handle is only a
// hint for this Present. ReShade can replace all handles on an effects reload.
namespace present_fx {

// Register once after the initial add-ons. An earlier producer may invoke
// manual effects and then replace the very same backbuffer before returning.
inline std::mutex tail_registration_mutex;
inline std::atomic_bool tail_registered{false};

inline reshade::api::effect_technique EnabledMarker(reshade::api::effect_runtime* runtime) {
  if (runtime == nullptr || !runtime->get_effects_state()) return {};
  const auto marker = runtime->find_technique(NR_NEXUS_NAME ".fx", "NRNexus_Present");
  if (marker.handle == 0 || !runtime->get_technique_state(marker)) return {};
  return marker;
}

struct RuntimeMatch {
  reshade::api::effect_runtime* runtime = nullptr;
  uint64_t generation = 0;
};

// Do not route through a different output just because it shares the window,
// device or command queue. Two matching runtimes cannot both own the write.
inline RuntimeMatch FindRuntime(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
  if (queue == nullptr || swapchain == nullptr || swapchain->get_back_buffer_count() == 0) return {};
  auto* const device = swapchain->get_device();
  if (device == nullptr || queue->get_device() != device) return {};
  const auto native = swapchain->get_native();
  const auto index = swapchain->get_current_back_buffer_index();
  const auto color = swapchain->get_current_back_buffer();
  if (native == 0 || color.handle == 0) return {};
  RuntimeMatch result;
  std::scoped_lock lock(overlay_listener_mutex);
  for (auto* runtime : live_effect_runtimes) {
    if (runtime->get_device() != device || runtime->get_command_queue() != queue
        || runtime->get_native() != native || runtime->get_back_buffer_count() == 0
        || runtime->get_current_back_buffer_index() != index || runtime->get_current_back_buffer() != color) continue;
    if (result.runtime != nullptr) return {};
    const auto generation = effect_runtime_generations.find(runtime);
    if (generation == effect_runtime_generations.end()) return {};
    result = {runtime, generation->second};
  }
  return result;
}

inline bool IsCurrent(reshade::api::effect_runtime* runtime, uint64_t generation) {
  std::scoped_lock lock(overlay_listener_mutex);
  const auto found = effect_runtime_generations.find(runtime);
  return found != effect_runtime_generations.end() && found->second == generation;
}

// Both render_effects and render_technique can be called with an unrelated
// target. Only the immediate list for this exact backbuffer can transfer it.
struct Event {
  reshade::api::command_list* commands = nullptr;
  reshade::api::resource_view rtv = {};
  reshade::api::effect_technique technique = {};

  bool Selected(reshade::api::effect_runtime* runtime, reshade::api::command_queue* queue,
                reshade::api::resource color, reshade::api::effect_technique& marker) const {
    if (technique.handle != 0 && technique.handle != marker.handle) return false;
    if (commands == nullptr || rtv.handle == 0 || runtime->get_command_queue() != queue
        || commands != queue->get_immediate_command_list()
        || runtime->get_device()->get_resource_from_view(rtv) != color) return false;
    if (technique.handle != 0) return EnabledMarker(runtime).handle == technique.handle;
    marker = EnabledMarker(runtime);
    return marker.handle == 0;
  }
};

}  // namespace present_fx
