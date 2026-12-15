// Copyright (C) 2026
// SPDX-License-Identifier: MIT
#pragma once

#include <d3d11_4.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>

#include "ordered_compute_events_dx11.hpp"
#include "rhi_passes_dx11.hpp"

namespace renodx::addons::dlss5::sr::rhi11 {

// FSR dispatch builds a render graph. Its execution may run on another
// thread several submissions later. Hold only scalar data with a lifetime
// and serial, never a borrowed command list or engine resource pointer.
struct GraphFrames {
  std::shared_mutex mutex;
  std::array<fsr2::Snapshot, 16> entries{};
  std::atomic_uint64_t latest{0};
  uint64_t pending = 0;
  bool ambiguous = false;

  void Publish(const fsr2::Snapshot& frame) {
    std::unique_lock lock(mutex);
    // A matching shader permutation and dimensions cannot distinguish
    // interleaved views. Do not attach the newer view's jitter to the
    // older view's commands. Resume at the next presentation boundary.
    if (pending || frame.sequence <= latest.load(std::memory_order_relaxed)) ambiguous = true;
    pending = frame.sequence;
    auto& entry = entries[frame.sequence % entries.size()];
    if (entry.sequence < frame.sequence) {
      entry = frame;
      if (latest.load(std::memory_order_relaxed) < frame.sequence) {
        latest.store(frame.sequence, std::memory_order_release);
      }
    }
  }

  fsr2::Snapshot Read(uint64_t sequence) {
    std::shared_lock lock(mutex);
    const auto& entry = entries[sequence % entries.size()];
    return entry.sequence == sequence ? entry : fsr2::Snapshot{};
  }

  bool Claim(uint64_t sequence) {
    std::unique_lock lock(mutex);
    if (!sequence || ambiguous || pending != sequence) return false;
    pending = 0;
    return true;
  }

  void Boundary() {
    std::unique_lock lock(mutex);
    pending = 0;
    ambiguous = false;
  }
};

inline GraphFrames frames;
inline uint64_t LatestSequence() noexcept {
  return frames.latest.load(std::memory_order_acquire);
}

inline void Observe(const fsr2::Snapshot& frame) noexcept {
  frames.Publish(frame);
}

namespace events = ordered_compute_events_dx11;

#if defined(NR_NEXUS_DEV_CONTROL)
struct Counters {
  std::atomic_uint64_t starts{0}, queued{0}, replays{0}, replaced{0}, failed{0}, bypass{0}, rejected{0};
  std::atomic_uint32_t last_step{0};
  std::atomic<const char*> reason{"unused"};
};
inline Counters stats;
#endif

// Only the native immediate context can own a pending prefix. The original
// graph construction and the corresponding GPU dispatches run on different
// threads. Do not hold the graph mutex while calling D3D or NGX.
struct Execution {
  std::mutex mutex;
  ComputeBatchDx11 batch;
  DispatchFnDx11 dispatch = nullptr;
  RetireFn retire = nullptr;
  EnabledFn enabled = nullptr;
  fsr2::Snapshot graph{};
  std::atomic<ID3D11DeviceContext*> pending{nullptr};
  uint64_t consumed = 0;
  uint64_t translated = 0;
  uintptr_t stream = 0;
  std::weak_ptr<fsr2::GraphHistory> active_history;
  uintptr_t failed = 0;
  IUnknown* device_identity = nullptr;

  void Retire() noexcept {
    translated = 0;
    active_history.reset();
    if (stream && retire) {
      retire(Source::FFX, std::exchange(stream, 0));
    }
  }

  void EndPrefix() noexcept {
    events::Disarm(batch.Context());
    pending.store(nullptr, std::memory_order_release);
  }

  bool Decline([[maybe_unused]] const char* reason) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    stats.reason.store(reason);
    stats.last_step.store(static_cast<uint32_t>(batch.Size()));
    if (batch.Size()) ++stats.replays;
    else ++stats.rejected;
#endif
    EndPrefix();
    batch.Replay();
    Retire();
    return false;
  }

  bool Begin(ID3D11DeviceContext* context, api::command_list* commands, UINT x, UINT y, UINT z) noexcept {
    const auto sequence = LatestSequence();
    if (!sequence || sequence <= consumed || !enabled || !enabled() || !dispatch) return false;
    graph = frames.Read(sequence);
    const auto& v = graph.values;
    if (!Grid(graph, 0, x, y, z) || !graph.context || !frames.Claim(sequence)) return false;
    if (graph.context == failed || graph.history.expired()) return false;
    const bool skipped = consumed && sequence != consumed + 1;
    consumed = sequence;
    namespace abi = fsr2::abi;
    if (graph.stride != abi::COMPACT || !v.sharpen || !abi::Valid(v, graph.maximum, graph.display)
        || (graph.flags & (abi::HDR | abi::AUTO_EXPOSURE | abi::DISPLAY_MOTION)) != (abi::HDR | abi::AUTO_EXPOSURE)) {
      return Decline("graph-parameters");
    }
    if (stream && (stream != graph.context || skipped)) Retire();
    if (commands && !events::Arm(commands, context)) return false;
    pending.store(context, std::memory_order_release);
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    device_identity = utils::directx::NativeIdentity(device.Get());
#if defined(NR_NEXUS_DEV_CONTROL)
    ++stats.starts;
#endif
    return true;
  }

  bool Commit(ID3D11DeviceContext* context) noexcept {
    Planes planes;
    if (!PlanesReady(context, &planes)) return Decline("graph-resources");
    // All seven commands and the final UAV have been identified. Keep both
    // the original views and the replay option until NGX takes ownership.
    EndPrefix();
    const bool continuing = translated && translated + 1 == graph.sequence && stream == graph.context;
    const fsr2::internal::Context description{
        .lifetime = graph.context, .flags = graph.flags, .maximum = graph.maximum, .display = graph.display,
        .previous = continuing ? DispatchResult::SUCCESS : DispatchResult::BYPASS};
    auto frame = fsr2::internal::Describe<FrameDx11>(description, graph.values);
    frame.immediate = context;
    frame.color.resource = planes.color.Get();
    frame.motion.resource = planes.motion.Get();
    frame.depth.resource = planes.depth.Get();
    frame.output.resource = planes.output.Get();
    // This permutation computes exposure in the skipped luminance pass.
    // Feed the original scene color with the graph's pre-exposure and let
    // DLSS compute its own exposure, never read the unwritten 1x1 texture.
    const auto history = graph.history.lock();
    if (!history || !history->Replace(graph.sequence)) return Decline("graph-expired");
    const auto result = dispatch(frame);
    if (result == DispatchResult::BYPASS) {
      history->CancelReplacement();
#if defined(NR_NEXUS_DEV_CONTROL)
      ++stats.bypass;
#endif
      return Decline("runtime-bypass");
    }
    batch.Discard();
    stream = graph.context;
    active_history = history;
    if (result == DispatchResult::SUCCESS) {
      translated = graph.sequence;
#if defined(NR_NEXUS_DEV_CONTROL)
      ++stats.replaced;
#endif
    } else {
      // An NGX call may have written to the output even on failure. Never
      // dispatch the competing writer. Cold-start FSR on the next graph.
      failed = graph.context;
      Retire();
#if defined(NR_NEXUS_DEV_CONTROL)
      ++stats.failed;
#endif
    }
    return true;
  }

  bool PlanesReady(ID3D11DeviceContext* context, Planes* planes) const noexcept {
    return enabled() && LatestSequence() == graph.sequence && planes->Resolve(context, batch, graph);
  }
};

inline Execution execution;

// ReShade enters this recursive device section before Present and swapchain
// teardown. The same lock must precede execution.mutex on the dispatch path,
// including when the game leaves multithread protection disabled.
class ImmediateSection {
 public:
  explicit ImmediateSection(ID3D11DeviceContext* context) noexcept {
    if (context && SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&section_)))) section_->Enter();
  }
  ~ImmediateSection() {
    if (section_) section_->Leave();
  }
  ImmediateSection(const ImmediateSection&) = delete;
  ImmediateSection& operator=(const ImmediateSection&) = delete;
  explicit operator bool() const noexcept { return section_ != nullptr; }

 private:
  ComPtr<ID3D11Multithread> section_;
};

inline void PresentBoundary() noexcept {
  if (!LatestSequence()) return;
  frames.Boundary();
  std::unique_lock lock(execution.mutex, std::try_to_lock);
  if (lock && execution.stream && (execution.active_history.expired() || !execution.enabled())) execution.Retire();
}

inline bool Process(ID3D11DeviceContext* context, uint32_t step, UINT x, UINT y, UINT z,
                    api::command_list* commands = nullptr) noexcept {
  if (!context || events::Bypassed()) return false;
  auto& state = execution;
  if (step != 0 && state.pending.load(std::memory_order_acquire) != context) return false;
  const ImmediateSection section(context);
  if (!section) return false;
  std::lock_guard lock(state.mutex);
  if (state.batch.Size()) {
    if (state.batch.Context() != context) return false;
  } else if (step != 0 || !state.Begin(context, commands, x, y, z)) {
    return false;
  }
  const events::ScopedBypass ignore_own_commands;
  if (step != state.batch.Size() || !Grid(state.graph, step, x, y, z)) return state.Decline("kernel-order");
  if (step == ComputeBatchDx11::CAPACITY) return state.Commit(context);
  if (!state.batch.Capture(context, x, y, z)) {
    events::Disarm(context);
    return state.Decline("snapshot");
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  ++stats.queued;
#endif
  return true;
}

// Device events may only supply a borrowed pointer. Pin the immediate
// context while the batch owns it, then leave the mutex before Enter.
template <typename Action>
inline void WithBatch(ID3D11DeviceContext* expected, IUnknown* identity, Action action) noexcept {
  const events::ScopedBypass ignore_own_commands;
  ComPtr<ID3D11DeviceContext> context;
  uint64_t sequence = 0;
  {
    std::lock_guard lock(execution.mutex);
    if ((identity && identity != execution.device_identity) || (expected && execution.batch.Context() != expected)) return;
    if (!execution.batch.Size()) {
      action();
      return;
    }
    context = execution.batch.Context();
    sequence = execution.graph.sequence;
  }
  const ImmediateSection section(context.Get());
  if (!section) return;
  std::lock_guard lock(execution.mutex);
  if (identity && identity != execution.device_identity) return;
  if (execution.batch.Size() && (context.Get() != execution.batch.Context() || sequence != execution.graph.sequence)) return;
  action();
}

inline void Barrier(ID3D11DeviceContext* context, events::Reason reason) noexcept {
  if (!context || execution.pending.load(std::memory_order_acquire) != context) return;
  WithBatch(context, nullptr, [&] {
    if (execution.batch.Context() == context) execution.Decline(events::ReasonName(reason));
  });
}

inline void Finish(IUnknown* identity = nullptr) noexcept {
  WithBatch(nullptr, identity, [] {
    execution.EndPrefix();
    execution.batch.Reset();
    execution.Retire();
    execution.device_identity = nullptr;
    execution.consumed = LatestSequence();
    frames.Boundary();
    execution.failed = 0;
  });
}

inline bool OnDispatch(api::command_list* commands, uint32_t x, uint32_t y, uint32_t z) noexcept {
  if (!LatestSequence() || events::Bypassed() || !commands
      || commands->get_device()->get_api() != api::device_api::d3d11) return false;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(commands->get_native());
  if (!context) return false;
  const auto pending = execution.pending.load(std::memory_order_acquire);
  if (!pending) {
    if (!execution.enabled || !execution.enabled() || z != 1) return false;
    const auto graph = frames.Read(LatestSequence());
    if (!Grid(graph, 0, x, y, z) || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
  } else if (pending != context) {
    return false;
  }
  ComPtr<ID3D11ComputeShader> shader;
  context->CSGetShader(&shader, nullptr, nullptr);
  uint32_t step = UNKNOWN;
  known_shaders.if_contains(reinterpret_cast<uintptr_t>(shader.Get()), [&](const auto& entry) { step = entry.second; });
  return Process(context, step, x, y, z, commands);
}

inline void Configure(DispatchFnDx11 dispatch, RetireFn retire, EnabledFn enabled) {
  execution.dispatch = dispatch;
  execution.retire = retire;
  execution.enabled = enabled;
}

inline void Install(DispatchFnDx11 dispatch, RetireFn retire, EnabledFn enabled) {
  Configure(dispatch, retire, enabled);
  events::Register(Barrier);
  reshade::register_event<reshade::addon_event::init_pipeline>(OnPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
}

inline void Uninstall() {
  fsr2::SetObserver(nullptr);
  reshade::unregister_event<reshade::addon_event::dispatch>(OnDispatch);
  events::Unregister();
  reshade::unregister_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::unregister_event<reshade::addon_event::init_pipeline>(OnPipeline);
  Finish();
  known_shaders.clear();
}

inline void AbandonAtProcessExit() noexcept {
  execution.batch.AbandonAtProcessExit();
}

}  // namespace renodx::addons::dlss5::sr::rhi11
