/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included by dlssnr.hpp inside internal. These records belong to the
// application's frame, not to the SR feature or to the generated presents.
// All frame and snapshot access is serialized by runtime_mutex.
namespace native_fg_input {

using fg::input::Lease;
using fg::input::Source;
using temporal_backend::client::GuideSubmission;
using Microsoft::WRL::ComPtr;

struct Copy {
  ComPtr<ID3D12Resource> image;
  ComPtr<ID3D12DescriptorHeap> heap;
  std::shared_ptr<submission::RecordingStatus> recording;
  GuideSubmission::ReadPoint read;

  bool Reusable() const {
    return (!read || read.fence->GetCompletedValue() >= read.value)
        && submission::ResourceReleasable(image.Get());
  }

  bool Order(ID3D12CommandQueue* queue) const {
    if (!recording || !recording->submitted.load() || !recording->commands_closed.load()) return false;
    std::vector<std::pair<FenceRef, uint64_t>> tokens;
    const auto use = submission::UseSubmissionTokens(image.Get(), &tokens, recording.get(), true);
    if (use == submission::UseSubmission::kRetiredOnce) return true;
    if (use != submission::UseSubmission::kTokens || tokens.size() != 1) return false;
    const auto& [fence, value] = tokens.front();
    if (!value || fence.empty()) return false;
    const auto completed = fence->GetCompletedValue();
    return completed != UINT64_MAX && (completed >= value || SUCCEEDED(queue->Wait(fence.fence, value)));
  }
};

enum class Role : uint8_t { MOTION, DEPTH, HUDLESS, UI, UI_ALPHA, EDITED_HUDLESS, EDITED_UI, COUNT };
struct Image {
  ComPtr<ID3D12Resource> texture;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  uintptr_t identity = 0;
  uint32_t x = 0, y = 0, width = 0, height = 0;
  std::shared_ptr<Copy> snapshot;

  bool Ready(ID3D12CommandQueue* queue, ID3D12Device* device) const {
    ComPtr<ID3D12Device> owner;
    return texture && SUCCEEDED(texture->GetDevice(IID_PPV_ARGS(&owner)))
        && renodx::utils::directx::SameNativeObject(owner.Get(), device)
        && (!snapshot || snapshot->Order(queue));
  }

  // The optional XeFG inputs share the base's color and texel domain.
  // A scene-linear auxiliary buffer cannot be tagged as an HDR10 backbuffer.
  bool FitsLayer(const D3D12_RESOURCE_DESC& base) const {
    if (!texture || x || y || width != base.Width || height != base.Height) return false;
    const auto layer = texture->GetDesc();
    return layer.Format == base.Format && layer.Width == base.Width && layer.Height == base.Height;
  }

  void MarkRead(const GuideSubmission::ReadPoint& point) const {
    if (snapshot) snapshot->read = point;
  }
};

// Only short-lived views require a copy. Never retain a swap-chain buffer;
// the recorded identity is compared against the actual application color.
inline std::array<std::vector<std::shared_ptr<Copy>>, static_cast<size_t>(Role::COUNT)> pools;
inline std::shared_ptr<Copy> Acquire(Role role, ID3D12Device* device, D3D12_RESOURCE_DESC shape) {
  auto& pool = pools[static_cast<size_t>(role)];
  auto entry = std::ranges::find_if(pool, [](const auto& item) { return item.use_count() == 1 && item->Reusable(); });
  if (entry == pool.end()) {
    if (pool.size() >= StreamlineViewportState::kFrames) return {};
    pool.push_back(std::make_shared<Copy>());
    entry = pool.end() - 1;
  }
  auto& copy = **entry;
  if (copy.image) {
    const auto existing = copy.image->GetDesc();
    ComPtr<ID3D12Device> owner;
    if (existing.Width != shape.Width || existing.Height != shape.Height || existing.Format != shape.Format
        || FAILED(copy.image->GetDevice(IID_PPV_ARGS(&owner))) || device != owner.Get()) {
      copy.image.Reset();
      copy.heap.Reset();
    }
  }
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  if (!copy.image) {
    const bool edited = role == Role::EDITED_HUDLESS || role == Role::EDITED_UI;
    if (edited && !SupportsCodecFormat(device, shape.Format)) return {};
    D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    shape.Flags = edited ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    shape.Alignment = 0;
    shape.MipLevels = 1;
    shape.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &shape,
            read, nullptr, IID_PPV_ARGS(&copy.image)))) return {};
  }
  copy.read = {};
  return *entry;
}

inline Image Capture(Role role, ID3D12Resource* resource, D3D12_RESOURCE_STATES state,
                     uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                     bool through_present, ID3D12GraphicsCommandList* commands) {
  if (!resource || state == UINT32_MAX) return {};
  renodx::utils::directx::NativeFromReShadeProxy(&resource);
  auto shape = resource->GetDesc();
  if (shape.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || shape.DepthOrArraySize != 1
      || shape.SampleDesc.Count != 1 || shape.Width > UINT32_MAX || x >= shape.Width || y >= shape.Height) return {};
  if (!width) width = static_cast<uint32_t>(shape.Width) - x;
  if (!height) height = shape.Height - y;
  if (width > shape.Width - x || height > shape.Height - y) return {};
  Image image{.texture = resource, .state = state,
              .identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(resource)),
              .x = x, .y = y, .width = width, .height = height};
  if (through_present && !(shape.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) return image;
  if (!commands || (commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT
                    && commands->GetType() != D3D12_COMMAND_LIST_TYPE_COMPUTE)) return {};
  ComPtr<ID3D12Device> device;
  if (FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return {};
  const auto snapshot = Acquire(role, device.Get(), shape);
  if (!snapshot) return {};
  auto& copy = *snapshot;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  copy.recording = submission::ObserveRecording(commands);
  if (!copy.recording) return {};
  submission::TrackUse(commands, copy.image.Get(), submission::UseKind::kIndependentGuide);
  const InjectedCommandScope injected;
  Transition(commands, resource, state, D3D12_RESOURCE_STATE_COPY_SOURCE, 0);
  Transition(commands, copy.image.Get(), read, D3D12_RESOURCE_STATE_COPY_DEST);
  CopyMip0(commands, copy.image.Get(), resource);
  Transition(commands, copy.image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, read);
  Transition(commands, resource, D3D12_RESOURCE_STATE_COPY_SOURCE, state, 0);
  image.texture = copy.image;
  image.state = read;
  image.snapshot = snapshot;
  return image;
}

struct Parameters {
  float scale_x = 0.f, scale_y = 0.f;
  bool pixel_units = false;
  float jitter_x = 0.f, jitter_y = 0.f;
  bool inverted = false, jittered = false, reset = false;
  std::optional<StreamlineCameraConstants> camera;
};

struct Frame {
  std::optional<uint64_t> token;
  uintptr_t backbuffer = 0;
  Image motion, depth, hudless, ui, ui_alpha;
  std::optional<Parameters> parameters;
  bool prepared = false;

  bool Complete() const { return prepared && motion.texture && depth.texture && parameters; }
};

struct Receipt {
  Lease lease;
  uint64_t epoch = 0, sequence = 0, token = 0;
  bool ready = false;
  Image hudless, ui, edited_hudless, edited_ui;

  bool Matches(uintptr_t frontend, uint64_t generation, uint64_t frame) const {
    return ready && lease.frontend == frontend && epoch == generation && frame == sequence
        && lease && lease == fg::input::route.Current();
  }
};

// One viewport owns this lane. The application's Present consumes the
// batch even on a miss. Token-less tags belong only to this interval and
// only supplement a single frame; they never bridge two SDK tokens.
struct Batch {
  Lease lease;
  std::vector<Frame> frames;
  std::optional<uint64_t> present_id;
  std::optional<uint64_t> last;

  Frame& For(const Lease& owner, std::optional<uint64_t> token) {
    if (lease != owner) {
      lease = owner;
      frames.clear();
      present_id.reset();
      last.reset();
    }
    for (auto& frame : frames) {
      if (frame.token == token) return frame;
    }
    if (frames.size() == StreamlineViewportState::kFrames) frames.erase(frames.begin());
    return frames.emplace_back(Frame{.token = token});
  }

  std::optional<Frame> Take(const Lease& owner, uintptr_t color) {
    if (owner != lease) return std::nullopt;
    auto recorded = std::exchange(frames, {});
    const auto target = std::exchange(present_id, {});
    Frame* match = nullptr;
    Frame* legacy = nullptr;
    for (auto& frame : recorded) {
      if (!frame.token) {
        legacy = &frame;
        continue;
      }
      if ((target && frame.token != target) || (frame.backbuffer && frame.backbuffer != color)) continue;
      if (match) return std::nullopt;
      match = &frame;
    }
    if (!match || match->token == last || (owner.source == Source::XESS_FG && !target)) return std::nullopt;
    if (legacy && recorded.size() == 2 && (!legacy->backbuffer || legacy->backbuffer == color)) {
      if (!match->motion.texture) match->motion = std::move(legacy->motion);
      if (!match->depth.texture) match->depth = std::move(legacy->depth);
      if (!match->hudless.texture) match->hudless = std::move(legacy->hudless);
      if (!match->ui.texture) match->ui = std::move(legacy->ui);
      if (!match->ui_alpha.texture) match->ui_alpha = std::move(legacy->ui_alpha);
    }
    if (!match->Complete()) return std::nullopt;
    last = match->token;
    return std::move(*match);
  }
};
inline Batch batch;
// An adopted game-owned Streamline Present never surrenders its input;
// keep its observed M/D separate from the private conversion router.
inline Batch observed_game_batch;

inline std::optional<Frame> TakeGameGuides(const Lease& owner, uintptr_t backbuffer, uint32_t token) {
  std::optional<RuntimeLock> lock;
  if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
  observed_game_batch.present_id = token;
  return observed_game_batch.Take(owner, backbuffer);
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void TraceGameGuides(const Lease& owner, uintptr_t backbuffer, uint32_t token) noexcept {
  GuardHook([&] {
    const auto frame = TakeGameGuides(owner, backbuffer, token);
    namespace trace = temporal_backend::xefg_stage_timing;
    TraceLoggingWrite(trace::Provider(), "NativeFgGameProducerGuides", TraceLoggingLevel(5),
        TraceLoggingUInt64(owner.frontend, "SwapChain"), TraceLoggingUInt64(owner.generation, "OutputGeneration"),
        TraceLoggingUInt32(static_cast<uint32_t>(owner.context), "Viewport"), TraceLoggingUInt64(backbuffer, "Backbuffer"),
        TraceLoggingUInt32(token, "FrameToken"), TraceLoggingBool(frame.has_value(), "Complete"),
        TraceLoggingUInt64(frame ? frame->motion.identity : 0, "Motion"),
        TraceLoggingUInt64(frame ? frame->depth.identity : 0, "Depth"),
        TraceLoggingBool(frame && frame->motion.snapshot, "MotionSnapshot"),
        TraceLoggingBool(frame && frame->depth.snapshot, "DepthSnapshot"));
  });
}
#endif

#if defined(NR_NEXUS_DEV_CONTROL)
struct Fsr30Diagnostics {
  std::atomic_uint32_t dx12{}, creations{}, flags{}, tracked{}, configurations{}, requested{}, enabled{};
  std::atomic_uint32_t dispatches{}, accepted{};
  std::atomic_uintptr_t context{}, window{}, motion{}, depth{};
  std::atomic_int32_t result{};
};
inline Fsr30Diagnostics legacy_trace;

// The SL call can precede ETW start by many frames. Record the last observed
// handoff alongside each still-live input set, before Present consumes it.
inline void TracePending(uintptr_t frontend, uint64_t epoch, uint64_t sequence, uintptr_t color) {
  namespace trace = temporal_backend::xefg_stage_timing;
  if (!trace::Enabled()) return;
  const auto& options = fg::native_options::internal::sl_options;
  const auto current = fg::input::route.Current();
  if (fg::input::route.Selected() == Source::FSR_30_FG) {
    const auto& legacy = legacy_trace;
    TraceLoggingWrite(trace::Provider(), "NativeFgFsr30State", TraceLoggingLevel(5),
        TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
        TraceLoggingUInt32(legacy.dx12.load(), "Dx12Backend"),
        TraceLoggingUInt32(legacy.creations.load(), "Creations"), TraceLoggingUInt32(legacy.flags.load(), "Flags"),
        TraceLoggingUInt32(legacy.tracked.load(), "Tracked"), TraceLoggingUInt64(legacy.context.load(), "Context"),
        TraceLoggingUInt32(legacy.configurations.load(), "Configurations"), TraceLoggingUInt64(legacy.window.load(), "Window"),
        TraceLoggingUInt32(legacy.requested.load(), "Requested"), TraceLoggingUInt32(legacy.enabled.load(), "Forwarded"),
        TraceLoggingInt32(legacy.result.load(), "ConfigureResult"), TraceLoggingUInt32(legacy.dispatches.load(), "Calls"),
        TraceLoggingUInt32(legacy.accepted.load(), "Accepted"), TraceLoggingUInt64(legacy.motion.load(), "Motion"),
        TraceLoggingUInt64(legacy.depth.load(), "Depth"));
  }
  if (fg::input::route.Selected() == Source::XESS_FG) {
    const auto& xe = fg::xefg::input_trace;
    TraceLoggingWrite(trace::Provider(), "NativeFgXeState", TraceLoggingLevel(5),
        TraceLoggingUInt64(sequence, "Sequence"), TraceLoggingUInt64(xe.enables.load(), "Enables"),
        TraceLoggingUInt64(xe.context.load(), "Context"), TraceLoggingUInt64(xe.frontend.load(), "Frontend"),
        TraceLoggingUInt64(xe.generation.load(), "Generation"), TraceLoggingUInt32(xe.requested.load(), "Requested"),
        TraceLoggingUInt32(xe.forwarded.load(), "Forwarded"), TraceLoggingUInt32(xe.ordered.load(), "Ordered"),
        TraceLoggingInt32(xe.enable_result.load(), "Result"), TraceLoggingUInt64(xe.tags.load(), "Tags"),
        TraceLoggingInt32(xe.resource_result.load(), "ResourceResult"), TraceLoggingUInt64(xe.constants.load(), "Constants"),
        TraceLoggingInt32(xe.constants_result.load(), "ConstantResult"), TraceLoggingUInt64(xe.presents.load(), "Presents"),
        TraceLoggingInt32(xe.present_result.load(), "PresentResult"), TraceLoggingUInt32(xe.present_id.load(), "PresentId"));
  }
  TraceLoggingWrite(trace::Provider(), "NativeFgGuideInput", TraceLoggingLevel(5),
      TraceLoggingUInt32(static_cast<uint32_t>(fg::input::route.Selected()), "Selected"),
      TraceLoggingUInt64(frontend, "Frontend"), TraceLoggingUInt64(epoch, "Epoch"),
      TraceLoggingUInt64(sequence, "Sequence"), TraceLoggingUInt64(color, "ApplicationColor"),
      TraceLoggingUInt32(options.calls.load(), "SlCalls"), TraceLoggingUInt32(options.viewport.load(), "SlView"),
      TraceLoggingUInt32(options.version.load(), "SlVersion"), TraceLoggingUInt32(options.requested.load(), "SlMode"),
      TraceLoggingUInt32(options.forwarded.load(), "SlForwarded"), TraceLoggingUInt32(options.result.load(), "SlResult"),
      TraceLoggingUInt64(options.frontend.load(), "SlFrontend"), TraceLoggingUInt64(current.frontend, "ActiveFrontend"),
      TraceLoggingUInt64(current.context, "Context"), TraceLoggingUInt64(current.generation, "Generation"),
      TraceLoggingUInt32(static_cast<uint32_t>(batch.frames.size()), "Packets"),
      TraceLoggingUInt64(batch.present_id.value_or(UINT64_MAX), "PresentId"));
  for (const auto& frame : batch.frames) {
    TraceLoggingWrite(trace::Provider(), "NativeFgGuidePacket", TraceLoggingLevel(5),
        TraceLoggingUInt64(frontend, "Frontend"), TraceLoggingUInt64(epoch, "Epoch"),
        TraceLoggingUInt64(sequence, "Sequence"), TraceLoggingUInt64(frame.token.value_or(UINT64_MAX), "FrameToken"),
        TraceLoggingUInt64(batch.lease.generation, "Generation"), TraceLoggingUInt64(frame.backbuffer, "Backbuffer"),
        TraceLoggingUInt64(frame.motion.identity, "Motion"), TraceLoggingUInt64(frame.depth.identity, "Depth"),
        TraceLoggingUInt64(frame.hudless.identity, "Hudless"), TraceLoggingUInt64(frame.ui.identity, "UI"),
        TraceLoggingUInt32(frame.motion.snapshot != nullptr, "MotionCopy"),
        TraceLoggingUInt32(frame.depth.snapshot != nullptr, "DepthCopy"),
        TraceLoggingUInt32(frame.prepared, "Prepared"), TraceLoggingUInt32(frame.Complete(), "Complete"),
        TraceLoggingFloat32(frame.parameters ? frame.parameters->scale_x : 0.f, "ScaleX"),
        TraceLoggingFloat32(frame.parameters ? frame.parameters->scale_y : 0.f, "ScaleY"),
        TraceLoggingFloat32(frame.parameters ? frame.parameters->jitter_x : 0.f, "JitterX"),
        TraceLoggingFloat32(frame.parameters ? frame.parameters->jitter_y : 0.f, "JitterY"));
  }
}
#endif

inline void ObserveConstants(uint32_t view, uint32_t index, const sl::Constants& values,
                             const std::optional<StreamlineCameraConstants>& camera, bool success) {
  auto owner = fg::input::route.Current();
  auto* input_batch = &batch;
  if (!owner) {
    owner = fg::native_options::internal::GameGuidesLease(view);
    input_batch = &observed_game_batch;
  }
  if (!owner || owner.source != Source::DLSS_G || owner.context != view) return;
  auto& frame = input_batch->For(owner, index);
  frame.parameters.reset();
  frame.prepared = false;
  if (!success || values.structType != sl::Constants::s_structType || values.structVersion < sl::kStructVersion1
      || values.motionVectors3D == sl::eTrue || values.cameraMotionIncluded == sl::eFalse
      || values.depthInverted == sl::eInvalid || values.motionVectorsJittered == sl::eInvalid) return;
  frame.parameters = Parameters{.scale_x = values.mvecScale.x, .scale_y = values.mvecScale.y,
      .jitter_x = values.jitterOffset.x, .jitter_y = values.jitterOffset.y,
      .inverted = values.depthInverted == sl::eTrue, .jittered = values.motionVectorsJittered == sl::eTrue,
      .reset = values.reset == sl::eTrue, .camera = camera};
  frame.prepared = true;
}

inline void ObserveTags(uint32_t view, std::optional<uint32_t> index, const sl::ResourceTag* tags,
                        uint32_t count, sl::CommandBuffer* commands) {
  auto owner = fg::input::route.Current();
  auto* input_batch = &batch;
  if (!owner) {
    owner = fg::native_options::internal::GameGuidesLease(view);
    input_batch = &observed_game_batch;
  }
  if (!owner || owner.source != Source::DLSS_G || owner.context != view || tags == nullptr) return;
  ComPtr<ID3D12GraphicsCommandList> list;
  list.Attach(NativeStreamlineCommandList(commands));
  RuntimeLock lock(runtime_mutex);
  auto& frame = input_batch->For(owner, index);
  for (uint32_t i = 0; i < count; ++i) {
    const auto& tag = tags[i];
    Role role;
    Image* dst = nullptr;
    switch (tag.type) {
      case sl::kBufferTypeMotionVectors: role = Role::MOTION; dst = &frame.motion; break;
      case sl::kBufferTypeDepth: role = Role::DEPTH; dst = &frame.depth; break;
      case sl::kBufferTypeHUDLessColor: role = Role::HUDLESS; dst = &frame.hudless; break;
      case sl::kBufferTypeUIColorAndAlpha: role = Role::UI; dst = &frame.ui; break;
      case sl::kBufferTypeUIAlpha:
        if (input_batch != &observed_game_batch || !enabled.load(std::memory_order_relaxed)) continue;
        role = Role::UI_ALPHA;
        dst = &frame.ui_alpha;
        break;
      case sl::kBufferTypeBackbuffer: {
        const auto image = ToStreamlineResourceRef(tag);
        frame.backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(image.resource));
        continue;
      }
      default: continue;
    }
    const auto image = ToStreamlineResourceRef(tag);
    *dst = Capture(role, image.resource, static_cast<D3D12_RESOURCE_STATES>(image.state),
                   image.extent.left, image.extent.top, image.extent.width, image.extent.height,
                   tag.lifecycle == sl::ResourceLifecycle::eValidUntilPresent, list.Get());
  }
}

// Intel carries its own integer frame ID; only the ID selected by
// SetPresentId can be consumed by the frontend. A tag can precede constants.
namespace xe {
namespace abi = fg::xefg::abi;

inline void Tag(void* context, ID3D12CommandList* commands, uint32_t id, const abi::Resource& data, uint32_t flags) {
  const auto lease = fg::input::route.Current();
  if (lease.source != Source::XESS_FG || lease.context != reinterpret_cast<uintptr_t>(context)) return;
  ComPtr<ID3D12GraphicsCommandList> list;
  if (commands) {
    list.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(commands)));
  }
  RuntimeLock lock(runtime_mutex);
  auto& frame = batch.For(lease, id);
  Role role;
  Image* dst = nullptr;
  switch (data.type) {
    case 0: role = Role::HUDLESS; dst = &frame.hudless; break;
    case 1: role = Role::DEPTH; dst = &frame.depth; break;
    case 2: role = Role::MOTION; dst = &frame.motion; break;
    case 3:
      if (flags & (1u << 5)) return;  // Standalone input is premultiplied.
      role = Role::UI;
      dst = &frame.ui;
      break;
    case 4:
      frame.backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(data.resource));
      return;
    default: return;
  }
  *dst = Capture(role, data.resource, data.state, data.base.x, data.base.y, data.size.x, data.size.y,
                 data.validity == 0, list.Get());
}

inline void Constants(void* context, uint32_t id, const abi::Constants& data, uint32_t flags) {
  const auto lease = fg::input::route.Current();
  if (lease.source != Source::XESS_FG || lease.context != reinterpret_cast<uintptr_t>(context)) return;
  RuntimeLock lock(runtime_mutex);
  auto& frame = batch.For(lease, id);
  const bool ndc = (flags & (1u << 3)) != 0;
  StreamlineCameraConstants camera{.jitter_x = data.jitter_x, .jitter_y = data.jitter_y,
      .depth_inverted = (flags & 1) != 0, .motion_jittered = (flags & (1u << 4)) != 0, .reset = data.reset != 0};
  std::copy_n(data.view, 16, camera.view.begin());
  std::copy_n(data.projection, 16, camera.projection.begin());
  frame.parameters = Parameters{
      .scale_x = data.motion_scale_x * (ndc ? .5f : 1.f), .scale_y = data.motion_scale_y * (ndc ? -.5f : 1.f),
      .pixel_units = !ndc, .jitter_x = data.jitter_x, .jitter_y = data.jitter_y, .inverted = camera.depth_inverted,
      .jittered = camera.motion_jittered, .reset = camera.reset, .camera = camera};
  frame.prepared = true;
}

inline void PresentId(void* context, uint32_t id) {
  const auto lease = fg::input::route.Current();
  if (lease.source != Source::XESS_FG || lease.context != reinterpret_cast<uintptr_t>(context)) return;
  RuntimeLock lock(runtime_mutex);
  batch.For(lease, id);
  batch.present_id = id;
}

inline constexpr fg::xefg::GameInput kCallbacks{Tag, Constants, PresentId};

}  // namespace xe
}  // namespace native_fg_input
