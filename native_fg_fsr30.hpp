// SPDX-License-Identifier: MIT
#pragma once

// FSR 3.0 is a coupled upscaler/generator. Its public SDK 1.0.1 dispatch
// has neither a separate Prepare nor the later FSR 3.1 frame id.
namespace native_fg_input::fsr30 {

namespace abi = sr::fsr3::abi;
using Creation = abi::Creation<abi::LegacyInterface>;
using SdkImage = abi::Image;
struct Dispatch {
  void* commands;
  SdkImage color, depth, motion, exposure, reactive, transparency, output;
  float jitter_x, jitter_y, scale_x, scale_y;
  abi::Extent render;
  bool sharpen;
  float sharpness, frame_ms, pre_exposure;
  bool reset;
  float near_z, far_z, fov, meters;
};
struct Configuration {
  void* swapchain;
  void* present;
  void* generate;
  bool enabled, async;
  SdkImage hudless;
  uint32_t flags;
  bool only_generated;
};
static_assert(sizeof(Dispatch) == 1304 && offsetof(Dispatch, reset) == 1280);
static_assert(sizeof(Configuration) == 216 && offsetof(Configuration, hudless) == 32);

struct Backend {
  HMODULE module;
  uint64_t generation;
  std::array<uintptr_t, 16> callbacks;
};
struct Context {
  HMODULE module;
  uint64_t generation;
  void* device;
  uint32_t flags;
  abi::Extent max_render, display;
  uintptr_t chain = 0;
  uint64_t dispatch = 0;
};

inline sr::ModuleHooks<0, 1, std::nullptr_t> factories, layers;
inline sr::ModuleHooks<0, 5, std::nullptr_t> effects;
inline std::unordered_map<void*, Backend> interfaces;
inline std::unordered_map<uintptr_t, Context> contexts;

template <size_t Index>
int32_t Factory(void* output, void* device, void* scratch, size_t bytes, uint32_t count) {
  const auto call = factories.slots[Index].Enter();
  auto original = reinterpret_cast<int32_t (*)(void*, void*, void*, size_t, uint32_t)>(call.slot.real[0]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(output, device, scratch, bytes, count);
  if (result || !call.ready || !output || !device) return result;
  uint32_t (*version)(void*);
  std::memcpy(&version, output, sizeof(version));
  // Only ask a real DX12 factory. SDK 1.1+ has a larger function table.
  const auto sdk = version ? version(output) : 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  ++legacy_trace.factories;
  legacy_trace.sdk = sdk;
#endif
  if (sdk != abi::SDK_1_0_1) return result;
  const auto& table = *static_cast<const abi::LegacyInterface*>(output);
  if (table.device == device) {
    try {
      RuntimeLock lock(runtime_mutex);
      interfaces[device] = Backend{call.slot.module, call.slot.generation, table.callbacks};
    } catch (...) {
      // An untracked factory leaves frame generation with the game.
    }
  }
  return result;
}

template <size_t Index>
int32_t Create(void* context, const Creation* descriptor) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*, const Creation*)>(call.slot.real[0]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(context, descriptor);
#if defined(NR_NEXUS_DEV_CONTROL)
  ++legacy_trace.creations;
  legacy_trace.flags = descriptor ? descriptor->flags : 0;
#endif
  if (!result && call.ready && context && descriptor && !(descriptor->flags & abi::UPSCALING_ONLY)) {
    try {
      RuntimeLock lock(runtime_mutex);
      if (interfaces.empty()) return result;
      const auto& table = descriptor->interpolation;
      const auto factory = interfaces.find(table.device);
      if (factory != interfaces.end() && factory->second.callbacks == table.callbacks
          && table.device == descriptor->upscaling.device) {
        fg::input::Expose(Source::FSR_30_FG);
        if (fg::input::route.Selected() != Source::FSR_30_FG) return result;
        const auto key = reinterpret_cast<uintptr_t>(context);
        fg::input::route.Forget(Source::FSR_30_FG, key);
#if defined(NR_NEXUS_DEV_CONTROL)
        ++legacy_trace.tracked;
#endif
        contexts[key] = Context{call.slot.module, call.slot.generation, table.device,
                                descriptor->flags, descriptor->max_render, descriptor->display};
      }
    } catch (...) {
      // Preserve a successful application context even if registration fails.
    }
  }
  return result;
}

inline Image Snapshot(Role role, const SdkImage& surface, abi::Extent extent, ID3D12GraphicsCommandList* list) {
  return ffx::CaptureResource(role, {surface.resource, surface.type, surface.format, surface.width, surface.height,
                                     surface.depth, surface.mips, surface.flags, surface.usage, surface.state},
                              {extent.width, extent.height}, list);
}

template <size_t Index>
int32_t Destroy(void* context) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*)>(call.slot.real[1]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(context);
  if (call.ready && result == 0 && fg::input::route.Selected() == Source::FSR_30_FG) {
    RuntimeLock lock(runtime_mutex);
    const auto key = reinterpret_cast<uintptr_t>(context);
    fg::input::route.Forget(Source::FSR_30_FG, key);
    contexts.erase(key);
  }
  return result;
}

template <size_t Index>
int32_t Configure(void* context, const Configuration* descriptor) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*, const Configuration*)>(call.slot.real[2]);
  if (!original) return abi::BACKEND_ERROR;
  if (!call.ready || !descriptor || fg::input::route.Selected() != Source::FSR_30_FG) {
    return original(context, descriptor);
  }
  const auto key = reinterpret_cast<uintptr_t>(context);
#if defined(NR_NEXUS_DEV_CONTROL)
  ++legacy_trace.configurations;
  legacy_trace.context = key;
  legacy_trace.requested = descriptor->enabled;
  legacy_trace.enabled = descriptor->enabled;
#endif
  bool registered = false;
  {
    RuntimeLock lock(runtime_mutex);
    const auto it = contexts.find(key);
    registered = it != contexts.end() && it->second.generation == call.slot.generation;
  }
  if (!registered) return original(context, descriptor);
  const auto window = ffx::Window(descriptor->swapchain);
#if defined(NR_NEXUS_DEV_CONTROL)
  legacy_trace.window = window;
#endif
  if (!window) {
    fg::input::route.Forget(Source::FSR_30_FG, key);
    return original(context, descriptor);
  }
  const auto ticket = fg::input::route.Begin(Source::FSR_30_FG, key, window);
  if (!ticket) return original(context, descriptor);
  auto request = *descriptor;
  request.enabled = false;
  request.only_generated = false;
  const auto result = original(context, &request);
#if defined(NR_NEXUS_DEV_CONTROL)
  legacy_trace.enabled = request.enabled;
  legacy_trace.result = result;
#endif
  fg::input::route.Complete(ticket, descriptor->enabled, result == 0);
  if (ticket != fg::input::route.Current()) return result;
  RuntimeLock lock(runtime_mutex);
  const auto it = contexts.find(key);
  if (it == contexts.end() || it->second.generation != call.slot.generation) return result;
  it->second.chain = reinterpret_cast<uintptr_t>(request.swapchain);
  if (request.hudless.resource) {
    batch.For(ticket, std::nullopt).hudless = Snapshot(Role::HUDLESS, request.hudless, it->second.display, nullptr);
  }
  return result;
}

// Unlike FSR 3.1, motion and depth are supplied to the upscaler even
// when presentation interpolation is disabled. Copy while still valid
// and publish the dispatch only if the game's upscaler actually ran.
template <size_t Index>
int32_t Upscale(void* context, const Dispatch* request) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*, const Dispatch*)>(call.slot.real[3]);
  if (!original) return abi::BACKEND_ERROR;
  const auto ticket = fg::input::route.Current();
#if defined(NR_NEXUS_DEV_CONTROL)
  ++legacy_trace.dispatches;
#endif
  if (!call.ready || !request || ticket.source != Source::FSR_30_FG
      || ticket.context != reinterpret_cast<uintptr_t>(context)) return original(context, request);
  ComPtr<ID3D12GraphicsCommandList> list;
  list.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(request->commands)));
  Frame frame;
  if (list) {
    RuntimeLock lock(runtime_mutex);
    auto it = contexts.find(ticket.context);
    const auto render = request->render;
    if (it != contexts.end() && it->second.generation == call.slot.generation && render.width && render.height
        && render.width <= it->second.max_render.width && render.height <= it->second.max_render.height) {
      auto& entry = it->second;
      const auto grid = entry.flags & abi::DISPLAY_MOTION ? entry.display : render;
      frame.token = ++entry.dispatch;
      frame.motion = Snapshot(Role::MOTION, request->motion, grid, list.Get());
      frame.depth = Snapshot(Role::DEPTH, request->depth, render, list.Get());
      frame.parameters = Parameters{.scale_x = request->scale_x / grid.width, .scale_y = request->scale_y / grid.height,
          .jitter_x = request->jitter_x, .jitter_y = request->jitter_y,
          .inverted = (entry.flags & abi::INVERTED_DEPTH) != 0,
          .jittered = (entry.flags & abi::JITTERED_MOTION) != 0, .reset = request->reset};
    }
  }
  const auto result = original(context, request);
  if (frame.token && !result) {
    RuntimeLock lock(runtime_mutex);
    if (ticket == fg::input::route.Current()) {
#if defined(NR_NEXUS_DEV_CONTROL)
      ++legacy_trace.accepted;
      legacy_trace.motion = frame.motion.identity;
      legacy_trace.depth = frame.depth.identity;
#endif
      frame.prepared = true;
      batch.For(ticket, frame.token) = std::move(frame);
    }
  }
  return result;
}

template <size_t Index>
int32_t RegisterUi(void* chain, SdkImage image) {
  const auto call = layers.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*, SdkImage)>(call.slot.real[0]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(chain, image);
  const auto ticket = fg::input::route.Current();
  if (!result && call.ready && ticket.source == Source::FSR_30_FG) {
    RuntimeLock lock(runtime_mutex);
    auto it = contexts.find(ticket.context);
    if (it != contexts.end() && chain && it->second.chain == reinterpret_cast<uintptr_t>(chain)) {
      batch.For(ticket, std::nullopt).ui = Snapshot(Role::UI, image, it->second.display, nullptr);
    }
  }
  return result;
}

template <size_t Index>
int32_t Skip(void* context) {
  const auto call = effects.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*)>(call.slot.real[4]);
  if (!original) return abi::BACKEND_ERROR;
  const auto result = original(context);
  if (!result && call.ready && fg::input::route.Selected() == Source::FSR_30_FG) {
    RuntimeLock lock(runtime_mutex);
    if (batch.lease.source == Source::FSR_30_FG && batch.lease.context == reinterpret_cast<uintptr_t>(context)) {
      batch.frames.clear();
    }
  }
  return result;
}

inline void Install(HMODULE module) {
  constexpr auto enabled = +[]() noexcept { return true; };
  if (GetProcAddress(module, "ffxGetInterfaceDX12")) {
    factories.Install(module, nullptr, nullptr, enabled, {"ffxGetInterfaceDX12"}, {},
        []<size_t I>() { return std::array{reinterpret_cast<void*>(&Factory<I>)}; });
    if (fg::input::route.Selected() == Source::FSR_30_FG) {
      layers.Install(module, nullptr, nullptr, enabled, {"ffxRegisterFrameinterpolationUiResourceDX12"}, {},
          []<size_t I>() { return std::array{reinterpret_cast<void*>(&RegisterUi<I>)}; });
    }
  }
  if (!GetProcAddress(module, "ffxFsr3DispatchFrameGeneration")
      || GetProcAddress(module, "ffxFsr3ContextDispatchFrameGenerationPrepare")
      || GetProcAddress(module, "ffxFsr3GetEffectVersion")) return;
  effects.Install(module, nullptr, nullptr, enabled,
      {"ffxFsr3ContextCreate", "ffxFsr3ContextDestroy", "ffxFsr3ConfigureFrameGeneration",
       "ffxFsr3ContextDispatchUpscale", "ffxFsr3SkipPresent"}, {},
      []<size_t I>() {
        return std::array{reinterpret_cast<void*>(&Create<I>), reinterpret_cast<void*>(&Destroy<I>),
            reinterpret_cast<void*>(&Configure<I>), reinterpret_cast<void*>(&Upscale<I>), reinterpret_cast<void*>(&Skip<I>)};
      });
}

inline void Sweep() {
  factories.Sweep();
  layers.Sweep();
  effects.Sweep();
  RuntimeLock lock(runtime_mutex);
  std::erase_if(interfaces, [](const auto& pair) {
    return !factories.Find(pair.second.module, pair.second.generation).module;
  });
  std::erase_if(contexts, [](const auto& pair) {
    if (effects.Find(pair.second.module, pair.second.generation).module && interfaces.contains(pair.second.device)) {
      return false;
    }
    fg::input::route.Forget(Source::FSR_30_FG, pair.first);
    return true;
  });
}

inline void Uninstall() {
  layers.Uninstall();
  effects.Uninstall();
  factories.Uninstall();
}

}  // namespace native_fg_input::fsr30
