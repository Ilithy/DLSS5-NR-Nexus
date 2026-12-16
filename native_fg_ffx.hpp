// SPDX-License-Identifier: MIT
#pragma once

// Included inside dlss5::internal, next to the input batch. The FFX loader
// shares Create, Dispatch and Destroy with SR; it must only be hooked once.
namespace native_fg_input::ffx {

namespace api = sr::ffx::internal;
namespace sdk = temporal_backend::opti_ffx::internal;
using api::Dimensions;
using api::Header;
using api::Resource;

struct Creation {
  Header header;
  uint32_t flags;
  Dimensions display, max_render;
  uint32_t format;
};
struct Chain {
  Header header;
  IDXGISwapChain4** swapchain;
};
struct Layer {
  Header header;
  Resource resource;
  uint32_t flags;
};
// The v1 and v2 prefixes through motion are identical; v1 has no defined reset.
struct Prepare {
  Header header;
  uint64_t id;
  uint32_t flags;
  void* commands;
  Dimensions render;
  api::Coordinates jitter, scale;
  float time;
  bool reset;
  float near_plane, far_plane, vertical_fov, meters;
  Resource depth, motion;
};
static_assert(offsetof(Prepare, depth) == 88 && offsetof(Prepare, motion) == 136);
static_assert(sizeof(Resource) == sizeof(sdk::ConfigureEffect::Resource));
inline constexpr uint64_t WRAP_CHAIN = 0x30001, NEW_CHAIN = 0x30005, HWND_CHAIN = 0x30006, REGISTER_UI = 0x30002;

struct Context {
  HMODULE module = nullptr;
  uint64_t generation = 0;
  uint32_t flags = 0;
  Dimensions display{}, max_render{};
  uintptr_t chain = 0;
};
inline std::unordered_map<uintptr_t, Context> contexts;
inline sr::ModuleHooks<0, 1, std::nullptr_t> configuration;

inline uintptr_t Window(void* chain) {
  DXGI_SWAP_CHAIN_DESC desc{};
  return chain && SUCCEEDED(static_cast<IDXGISwapChain*>(chain)->GetDesc(&desc))
      ? reinterpret_cast<uintptr_t>(desc.OutputWindow) : 0;
}

inline void Created(HMODULE module, uint64_t generation, void* context, const Header* description) {
  Context entry{.module = module, .generation = generation};
  if (description->type == sdk::CREATE_EFFECT) {
    // Never interpret a Vulkan device/command buffer as COM.
    const auto* backend = description->next;
    for (size_t i = 0; backend && backend->type != api::BACKEND_DX12 && i < 32; ++i) backend = backend->next;
    if (!backend || backend->type != api::BACKEND_DX12) return;
    Creation request;
    std::memcpy(&request, description, sizeof(request));
    entry.flags = request.flags;
    entry.display = request.display;
    entry.max_render = request.max_render;
    if (!entry.display.width || !entry.display.height || !GetProcAddress(module, "ffxConfigure")) return;
    fg::input::Expose(Source::FSR_FG);
  } else if (description->type == WRAP_CHAIN || description->type == NEW_CHAIN || description->type == HWND_CHAIN) {
    Chain request;
    std::memcpy(&request, description, sizeof(request));
    if (!request.swapchain || !*request.swapchain) return;
    entry.chain = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(*request.swapchain));
  } else {
    return;
  }
  if (fg::input::route.Selected() != Source::FSR_FG) return;
  RuntimeLock lock(runtime_mutex);
  contexts.insert_or_assign(reinterpret_cast<uintptr_t>(context), entry);
}

inline void Destroyed(uint64_t generation, void* context) {
  if (fg::input::route.Selected() != Source::FSR_FG) return;
  const auto key = reinterpret_cast<uintptr_t>(context);
  RuntimeLock lock(runtime_mutex);
  auto it = contexts.find(key);
  if (it == contexts.end() || it->second.generation != generation) return;
  fg::input::route.Forget(Source::FSR_FG, key);
  contexts.erase(it);
}

inline Image CaptureResource(Role role, const Resource& resource, Dimensions region, ID3D12GraphicsCommandList* list) {
  // Game backends can start with FFX COMMON and OR in their read bits.
  // COMMON contributes zero in D3D12, unlike the API's explicit bit 0.
  auto binding = resource;
  if (binding.state == 5 || binding.state == 9 || binding.state == 13) binding.state &= ~1u;
  sr::ResourceDx12 bound;
  if (!api::Bind(binding, region, &bound)) return {};
  return Capture(role, bound.resource, bound.state, 0, 0, region.width, region.height, !list, list);
}

// Prepare is the last use guaranteed by the game for motion and depth. Take
// a snapshot on that list, ordered to the presentation queue at submission.
inline bool Consume(uint64_t generation, void* context, const Header* description) {
  if (description->type != sdk::DISPATCH_PREPARE && description->type != sdk::DISPATCH_PREPARE_V2) return false;
  const auto owner = fg::input::route.Current();
  if (fg::input::route.Selected() != Source::FSR_FG) return false;
  Prepare request;
  std::memcpy(&request, description, sizeof(request));
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgFfxPrepare", TraceLoggingLevel(5),
        TraceLoggingUInt64(generation, "ApiGeneration"), TraceLoggingPointer(context, "Context"),
        TraceLoggingUInt64(owner.context, "ActiveContext"), TraceLoggingUInt64(owner.generation, "Generation"),
        TraceLoggingUInt64(description->type, "Type"), TraceLoggingUInt64(request.id, "FrameToken"),
        TraceLoggingPointer(request.commands, "Commands"), TraceLoggingUInt32(request.render.width, "RenderWidth"),
        TraceLoggingUInt32(request.render.height, "RenderHeight"),
        TraceLoggingPointer(request.motion.image, "Motion"), TraceLoggingUInt32(request.motion.state, "MotionState"),
        TraceLoggingUInt32(request.motion.type, "MotionType"), TraceLoggingUInt32(request.motion.width, "MotionWidth"),
        TraceLoggingPointer(request.depth.image, "Depth"), TraceLoggingUInt32(request.depth.state, "DepthState"),
        TraceLoggingUInt32(request.depth.type, "DepthType"), TraceLoggingUInt32(request.depth.width, "DepthWidth"));
  }
#endif
  if (owner.source != Source::FSR_FG || owner.context != reinterpret_cast<uintptr_t>(context)) return false;
  ComPtr<ID3D12GraphicsCommandList> list;
  list.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(request.commands)));
  // These snapshots track the recording and its queue fence directly.
  // They don't need the Present color write watch (which requires a single
  // vtable across every command list in the process).
  const bool tracked = list && (list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT
                                || list->GetType() == D3D12_COMMAND_LIST_TYPE_COMPUTE);
  RuntimeLock lock(runtime_mutex);
  auto it = contexts.find(owner.context);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgFfxState", TraceLoggingLevel(5),
        TraceLoggingUInt64(request.id, "FrameToken"), TraceLoggingPointer(list.Get(), "List"),
        TraceLoggingUInt32(tracked, "Tracked"),
        TraceLoggingUInt64(it != contexts.end() ? it->second.generation : 0, "ApiGeneration"),
        TraceLoggingUInt32(it != contexts.end() ? it->second.max_render.width : 0, "MaxWidth"),
        TraceLoggingUInt32(it != contexts.end() ? it->second.max_render.height : 0, "MaxHeight"));
  }
#endif
  if (!tracked) return false;
  if (it == contexts.end() || it->second.generation != generation || owner != fg::input::route.Current()) return false;
  const auto& entry = it->second;
  const auto render = request.render;
  if (!render.width || !render.height || render.width > entry.max_render.width || render.height > entry.max_render.height) {
    return false;
  }
  const auto grid = entry.flags & api::DISPLAY_MOTION ? entry.display : render;
  auto& frame = batch.For(owner, request.id);
  frame.motion = CaptureResource(Role::MOTION, request.motion, grid, list.Get());
  frame.depth = CaptureResource(Role::DEPTH, request.depth, render, list.Get());
  frame.parameters = Parameters{.scale_x = request.scale.x / grid.width, .scale_y = request.scale.y / grid.height,
      .jitter_x = request.jitter.x, .jitter_y = request.jitter.y, .inverted = (entry.flags & api::INVERTED_DEPTH) != 0,
      .jittered = (entry.flags & api::JITTERED_MOTION) != 0,
      .reset = description->type == sdk::DISPATCH_PREPARE_V2 && request.reset};
  frame.prepared = true;
  return frame.Complete();
}

inline uint32_t Configure(HMODULE module, api::DispatchApiFn original, void** context, const Header* description) {
  const auto key = reinterpret_cast<uintptr_t>(*context);
  if (description->type == REGISTER_UI) {
    const auto result = original(context, description);
    const auto owner = fg::input::route.Current();
    if (result != 0 || owner.source != Source::FSR_FG) return result;
    RuntimeLock lock(runtime_mutex);
    auto chain = contexts.find(key);
    auto effect = contexts.find(owner.context);
    if (chain != contexts.end() && effect != contexts.end() && chain->second.module == module
        && chain->second.chain && chain->second.chain == effect->second.chain) {
      Layer layer;
      std::memcpy(&layer, description, sizeof(layer));
      batch.For(owner, std::nullopt).ui = CaptureResource(Role::UI, layer.resource, effect->second.display, nullptr);
    }
    return result;
  }
  if (description->type != sdk::CONFIGURE_EFFECT) return original(context, description);
  Context entry;
  {
    RuntimeLock lock(runtime_mutex);
    auto it = contexts.find(key);
    if (it != contexts.end()) entry = it->second;
  }
  if (entry.module != module || !entry.display.width) return original(context, description);
  sdk::ConfigureEffect request;
  std::memcpy(&request, description, sizeof(request));
  const auto window = Window(request.swapchain);
  // A manual generator owns its output textures; disabling a swapchain
  // callback would not revoke the caller's own DispatchGenerate.
  if (!window || (request.flags & sdk::NO_SWAPCHAIN_CONTEXT_NOTIFY) != 0) {
    fg::input::route.Forget(Source::FSR_FG, key);
    return original(context, description);
  }
  const auto ticket = fg::input::route.Begin(Source::FSR_FG, key, window);
  if (!ticket) return original(context, description);
  const bool enabled = request.enabled;
  request.enabled = false;
  request.only_generated = false;
  const auto result = original(context, reinterpret_cast<const Header*>(&request));
  fg::input::route.Complete(ticket, enabled, result == 0 && key == reinterpret_cast<uintptr_t>(*context));
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "NativeFgFfxConfigure", TraceLoggingLevel(5),
        TraceLoggingUInt64(entry.generation, "ApiGeneration"), TraceLoggingUInt64(key, "Context"),
        TraceLoggingUInt64(ticket.generation, "Generation"), TraceLoggingUInt64(request.frame_id, "FrameToken"),
        TraceLoggingUInt32(enabled, "Requested"), TraceLoggingUInt32(request.enabled, "Forwarded"),
        TraceLoggingUInt32(result, "Result"), TraceLoggingUInt32(entry.flags, "Flags"),
        TraceLoggingUInt32(entry.display.width, "Width"), TraceLoggingUInt32(entry.display.height, "Height"),
        TraceLoggingPointer(request.hudless.resource, "Hudless"),
        TraceLoggingUInt32(request.hudless.description[0], "HudlessType"),
        TraceLoggingUInt32(request.hudless.description[2], "HudlessWidth"),
        TraceLoggingUInt32(request.hudless.state, "HudlessState"));
  }
#endif
  if (ticket != fg::input::route.Current()) return result;
  const auto chain = reinterpret_cast<uintptr_t>(
      renodx::utils::directx::NativeIdentity(static_cast<IUnknown*>(request.swapchain)));
  RuntimeLock lock(runtime_mutex);
  auto it = contexts.find(key);
  if (it == contexts.end() || it->second.generation != entry.generation) return result;
  it->second.chain = chain;
  Resource hudless;
  std::memcpy(&hudless, &request.hudless, sizeof(hudless));
  if (hudless.image) batch.For(ticket, request.frame_id).hudless =
      CaptureResource(Role::HUDLESS, hudless, entry.display, nullptr);
  return result;
}

template <size_t Index>
uint32_t ConfigureEntry(void** context, const Header* description) {
  const auto call = configuration.slots[Index].Enter();
  const auto original = reinterpret_cast<api::DispatchApiFn>(call.slot.real[0]);
  if (!original) return api::RUNTIME_ERROR;
  const sr::ProviderCallScope scope;
  if (scope.nested || !call.ready || !context || !*context || !description) return original(context, description);
  return Configure(call.slot.module, original, context, description);
}

inline void Install(HMODULE module) {
  if (fg::input::route.Selected() != Source::FSR_FG) return;
  configuration.Install(module, nullptr, nullptr, +[]() noexcept { return true; }, {"ffxConfigure"}, {},
      []<size_t Index>() { return std::array{reinterpret_cast<void*>(&ConfigureEntry<Index>)}; });
}

inline void Sweep() {
  configuration.Sweep();
  RuntimeLock lock(runtime_mutex);
  std::erase_if(contexts, [](const auto& pair) {
    if (api::hooks.Find(pair.second.module, pair.second.generation).module) return false;
    fg::input::route.Forget(Source::FSR_FG, pair.first);
    return true;
  });
}

inline constexpr api::FrameCallbacks kCallbacks{Created, Consume, Destroyed};

}  // namespace native_fg_input::ffx
