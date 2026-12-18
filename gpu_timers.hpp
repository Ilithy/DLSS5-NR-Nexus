/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Per-stage GPU timestamps around the injected NR chain: every chain under
// [RenoDX.DLSS5] NRGpuTimers (diagnostics), one chain every 250 ms under
// NRCostMeter (on by default since rc11: the panel's NR cost line).  A timed
// chain pays a handful of EndQuery calls plus one ResolveQueryData per run of
// written slots. Completion-only samples freeze CPU markers and reuse the
// recording tracker without timestamp queries or readback resources.
//
// Mechanism: every injected evaluate writes up to kSlotCount TIMESTAMP
// EndQuery markers into one segment of a ringed query heap and resolves its
// segment into a persistently-mapped READBACK buffer on the game's own command
// list (ResolveQueryData executes on the GPU with the list - no CPU wait).
// Completion is polled from the per-present lifecycle tick: the exact proof -
// the recording that carried the resolve was submitted and that submission
// completed exactly once and closed against replay (submission_tracker.hpp).
// A fence lease alone cannot prove single execution, so it never publishes a
// readback. End stamps the segment's frame-start
// texel with kUnwritten, so a segment the resolve never reached is counted
// as unexecuted instead of publishing a lap-old timing.  A segment whose
// proof never lands expires unread after a bounded tick window. Its slots
// remain reserved until the recording cannot execute them again.
// Everything below is guarded by runtime_mutex: Begin/Mark/End run inside the
// evaluate hook's lock, Poll runs in RunLifecycleTick's lock.

#pragma once

#include "brand.h"
#include "adaptive_resolution.hpp"
#include "look_accumulation_delivery.hpp"
#include "output_framerate.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include "temporal/dev_xefg_stage_timing.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

#include <d3d12.h>

#include <include/reshade.hpp>

#include "../../utils/directx.hpp"
#include "gpu_lease.hpp"
#include "gpu_comparison.hpp"
#include "submission_tracker.hpp"

namespace renodx::addons::dlss5::gpu_timers {

// Marker slots within one evaluated chain.  Stages that do not run on a given
// workset (copy-in is after-path only, linearize/commit are HDR-only) simply
// stay absent: `written` has a bit per slot the chain wrote, and every delta
// below re-checks presence against it.  (Presence by "below the highest slot
// written" read unwritten slots - another evaluate's timestamps - and the
// pre-SR chain published linearize+scale 2052279 ms.)
constexpr uint32_t kSlotFrameStart = 0;
constexpr uint32_t kSlotCopyInEnd = 1;
constexpr uint32_t kSlotLinearizeEnd = 2;
constexpr uint32_t kSlotPassBase = 3;
// Per stack pass: encode start/end, NGX evaluate start/end, resolve end, and
// the end of the NR look stage, which runs between the evaluate and the
// resolve and marks only when it recorded work.
constexpr uint32_t kSlotPerPass = 6;
constexpr uint32_t kTimerMaxPasses = 4;
constexpr uint32_t kSlotCommitStart =
    kSlotPassBase + kSlotPerPass * kTimerMaxPasses;
constexpr uint32_t kSlotCommitEnd = kSlotCommitStart + 1;
constexpr uint32_t kSlotCopyBackEnd = kSlotCommitEnd + 1;
constexpr uint32_t kSlotServiceStart = kSlotCopyBackEnd + 1;
constexpr uint32_t kSlotServiceEnd = kSlotServiceStart + 1;
constexpr uint32_t kSlotChainLookStart = kSlotServiceEnd + 1;
constexpr uint32_t kSlotChainLookEnd = kSlotChainLookStart + 1;
constexpr uint32_t kSlotChainReferenceStart = kSlotChainLookEnd + 1;
constexpr uint32_t kSlotChainReferenceEnd = kSlotChainReferenceStart + 1;
constexpr uint32_t kSlotCount = kSlotChainReferenceEnd + 1;

// 64 slots per segment keeps the readback stride at 512 bytes, the alignment
// ResolveQueryData requires for its buffer offset.
constexpr uint32_t kSlotsPerEval = 64;
// Evaluations that may be awaiting their completion proof at once.  At one
// (or two, DLSS+RR) evaluates per frame this is several frames of slack even
// with the present thread stalled.
constexpr uint32_t kSegmentDepth = 32;
constexpr uint32_t kHeapSlots = kSlotsPerEval * kSegmentDepth;
// Lifecycle ticks a segment may stay pending before it is dropped unread
// (~1 s of presents; the starvation fallback keeps ticks flowing when
// presents themselves stop).
constexpr uint64_t kStaleTicks = 64;
// Written by the CPU over a segment's frame-start texel at End; the resolve
// replaces it with a timestamp.
constexpr uint64_t kUnwritten = UINT64_MAX;
constexpr char kLogPrefix[] = NR_NEXUS_NAME;

constexpr uint32_t PassEncodeStart(uint32_t pass) {
  return kSlotPassBase + pass * kSlotPerPass;
}
constexpr uint32_t PassEncodeEnd(uint32_t pass) { return PassEncodeStart(pass) + 1; }
constexpr uint32_t PassEvalStart(uint32_t pass) { return PassEncodeStart(pass) + 2; }
constexpr uint32_t PassEvalEnd(uint32_t pass) { return PassEncodeStart(pass) + 3; }
constexpr uint32_t PassResolveEnd(uint32_t pass) { return PassEncodeStart(pass) + 4; }
constexpr uint32_t PassLookEnd(uint32_t pass) { return PassEncodeStart(pass) + 5; }
static_assert(kSlotCount <= kSlotsPerEval);

inline void SafeLog(reshade::log::level level, const std::string& message) {
  reshade::log::message(
      level, (std::string(kLogPrefix) + ": " + message).c_str());
}

enum class SampleState : uint8_t {
  NOT_MEASURED, PENDING, VALID, NOT_EXECUTED, BYPASSED, DISCARDED,
  REPLAYED, EXPIRED, DEVICE_REMOVED, PROOF_UNAVAILABLE, INVALID_TIMESTAMPS,
};

inline const char* StateText(SampleState state) {
  switch (state) {
    case SampleState::NOT_MEASURED: return "Not measured";
    case SampleState::PENDING: return "Awaiting closed recording and GPU completion";
    case SampleState::VALID: return "GPU complete: single submission";
    case SampleState::NOT_EXECUTED: return "Not executed";
    case SampleState::BYPASSED: return "Skipped: zero strength";
    case SampleState::DISCARDED: return "Discarded: recording not submitted";
    case SampleState::REPLAYED: return "Rejected: command list replayed";
    case SampleState::EXPIRED: return "Expired: no recent proven sample";
    case SampleState::DEVICE_REMOVED: return "Unavailable: device removed";
    case SampleState::PROOF_UNAVAILABLE: return "Unavailable: exact submission or queue frequency missing";
    case SampleState::INVALID_TIMESTAMPS: return "Rejected: incomplete or invalid timestamps";
  }
  return "Not measured";
}

enum class SpatialLayout : uint8_t { NOT_REQUESTED, CENTER, PATH, GUIDES, RESOURCE, SIZE, RETRY };

struct SpatialWork {
  SpatialLayout layout = SpatialLayout::NOT_REQUESTED;
  uint32_t global_width = 0;
  uint32_t global_height = 0;

  bool operator==(const SpatialWork&) const = default;
};

struct PassStats {
  uint32_t id = UINT32_MAX;  // Global pass id; timestamp slots are group-local.
  uint32_t model = 0;  // Resolved NGX creation request, not internal network proof.
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  uint32_t encode_us = 0;
  uint32_t eval_us = 0;
  uint32_t resolve_us = 0;
  uint32_t look_us = 0;  // Included in resolve_us.
  uint32_t total_us = 0;
  bool look_measured = false;
  SampleState state = SampleState::NOT_EXECUTED;
  bool edit_reused = false;
  SpatialWork spatial;
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct BridgeSource {
  uint64_t generation = 0;
  uint64_t sequence = 0;
  uintptr_t fence = 0;
  uint64_t value = 0;

  explicit operator bool() const noexcept {
    return generation != 0 && sequence != 0 && fence != 0 && value != 0;
  }
};

struct BridgeClock {
  uint64_t gpu = 0;
  uint64_t cpu = 0;
};

struct AccumulationWork {
  std::shared_ptr<const look::ColorReceipt> receipt;
  uint32_t observation_count = 0;
  uint32_t transport_count = 0;
  uint32_t pass_mask = 0;
  bool chain_exit = false;
};
#endif

struct Segment {
  uint32_t base = 0;   // first heap slot (== index * kSlotsPerEval)
  uint32_t count = 0;  // highest slot written + 1 (the resolve range)
  uint64_t written = 0;  // bit per slot written (kSlotsPerEval == 64)
  bool recorded = false;
  bool bypass = false;  // zero-strength passthrough frame: no stats
  bool group_edit_reused = false;
  bool measure = true;
  uint32_t pass_begin = 0;
  uint32_t pass_count = 0;
  GpuLease lease;
  uint64_t tick = 0;
  char path[8] = {};
  uint32_t width = 0;
  uint32_t height = 0;
  std::array<PassStats, kTimerMaxPasses> passes{};
  uint64_t sequence = 0;
  SampleState proof = SampleState::PENDING;
  FenceRef proof_fence;
  int64_t completed_ns = 0;
  bool expired = false;
  uint64_t guide_serial = 0;
  uint32_t color_role = 0;  // 0: ordinary chain, 1: FG backbuffer, 2: FG HUDLess.
  uint64_t ordinary_present_reset_epoch = 0;
  gpu_comparison::Sample comparison;
  uint64_t diagnostic_token = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t benchmark_token = 0;
  BridgeSource bridge_source;
  BridgeClock bridge_clock;
  uint64_t dx12_present_generation = 0, dx12_present_source = 0;
  std::pair<uint64_t, uint64_t> native_prefg_recording;
  uint64_t native_xefg_source = 0;
  uint32_t native_xefg_phase = 0;
  bool native_xefg_wrote_real = false;
  AccumulationWork look_work;
#endif
  adaptive_resolution::Frame adaptive;
  std::shared_ptr<look::ColorReceipt> color_delivery;
  bool adaptive_stable = true;
  bool service_scope = false;
  ID3D12GraphicsCommandList* service_list = nullptr;  // Borrowed only while current.active.
};

// Latest published per-evaluate timing, in microseconds.  Guarded by
// runtime_mutex; the overlay copies it under that lock.
struct Stats {
  uint32_t total_us = 0;
  uint32_t own_us = 0;  // total minus the model evaluates
  uint32_t eval_us = 0;
  uint32_t encode_us = 0;
  uint32_t resolve_us = 0;
  uint32_t look_us = 0;  // part of resolve_us: the look stage's own span
  uint32_t chain_look_us = 0;  // Separate output dispatch; included in total_us.
  bool chain_look_measured = false;
  uint32_t chain_reference_us = 0;
  bool chain_reference_measured = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  AccumulationWork look_work;
#endif
  uint32_t linearize_us = 0;
  uint32_t commit_us = 0;
  uint32_t copies_us = 0;
  char path[8] = {};
  uint32_t width = 0;
  uint32_t height = 0;
  bool valid = false;
  bool group_edit_reused = false;
  std::array<PassStats, kTimerMaxPasses> passes{};
  SampleState state = SampleState::NOT_MEASURED;
  uint64_t sequence = 0;
  int64_t measured_ns = 0;
  const void* queue = nullptr;  // Compared only; never dereferenced.
  uint32_t samples = 0;
  // Frozen at recording; UI consumers must not match a newer configuration to
  // an old completed sample merely because stage/model/dimensions are equal.
  gpu_comparison::Identity identity;
  int64_t recorded_ns = 0;
  uint64_t ordinary_present_reset_epoch = 0;
  uint32_t service_total_us = 0;
  uint32_t staging_us = 0;
  uint32_t writeback_us = 0;
};
inline Stats stats;
inline Stats stage_stats[3];
// Completion proofs have no measured durations and are consumed only by status collectors.
inline Stats execution_stats[3];
// Preserve a proven complete group before a later result in the same Poll can
// replace the latest measurement. Consumers still validate its identity/age.
inline Stats completed_stats[3];
inline uint64_t stage_published[3] = {};
inline uint64_t measured_total_us = 0;
inline uint64_t dropped_segments = 0;
inline uint64_t published_segments = 0;
inline uint64_t unexecuted_segments = 0;
inline uint64_t lease_starved_segments = 0;
// Owned by runtime_mutex, like the timer ring. No persistent game/device ID.
inline gpu_comparison::Engine comparison;
inline gpu_comparison::Comparison comparison_result;
inline uint64_t device_session = 0;
// Optional experiment consumer; observes the original, unaveraged completion
// result. A token belongs to the recording, never to the current configuration.
inline void (*raw_observer)(const Stats&, uint64_t) = nullptr;
// Receives complete, delivered groups under runtime_mutex, before display averaging.
inline void (*completed_observer)(const Stats&, uint32_t, uint32_t) = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
inline void (*benchmark_observer)(const Stats&, uint64_t) = nullptr;
#endif
// Dedicated HUD history is dormant until the visible trend view requests it.
// Producers and the UI drain hold runtime_mutex; only the enable flag crosses
// callbacks without that lock. Overflow is reported as a history gap.
struct MonitorEvents {
  static constexpr size_t CAPACITY = 256;
  std::atomic_bool enabled{false};
  std::array<Stats, CAPACITY> samples{};
  uint64_t published = 0;
};
inline MonitorEvents monitor_events;
inline void (*comparison_settings)(gpu_comparison::Identity*) = nullptr;
inline gpu_comparison::Identity comparison_capture_settings;

inline bool ComparisonActive() {
  for (const auto* windows : {&comparison.baseline, &comparison.control}) {
    for (const auto& window : *windows) {
      if (window.status == gpu_comparison::Status::COLLECTING) return true;
    }
  }
  return false;
}

inline int64_t NowNs() {
  return output_framerate::NowNs();
}

inline uint32_t StageIndex(const char* path) {
  return (std::strcmp(path, "preSR") == 0 ? 0u : (std::strcmp(path, "present") == 0 ? 2u : 1u));
}

inline void QueueMonitorSample(const Stats& sample) {
  if (!monitor_events.enabled.load(std::memory_order_relaxed)) return;
  monitor_events.samples[monitor_events.published % MonitorEvents::CAPACITY] = sample;
  ++monitor_events.published;
}

namespace internal {

inline Segment segments[kSegmentDepth];
inline uint32_t head = 0;  // next segment Begin will claim
// The device's native identity (utils::directx::NativeIdentity), compared
// only.  The raw pointer is whichever face the evaluate's list reports -
// ReShade's device proxy or the native device - and a change of face is not a
// change of device: releasing the query heap there would free it under a
// resolve the GPU may still be executing.  Query heaps and readback buffers
// are never proxied, so the ones created through either face serve both.
inline IUnknown* context_device = nullptr;
inline ID3D12QueryHeap* heap = nullptr;
inline ID3D12Resource* readback = nullptr;
inline uint64_t* mapped = nullptr;
inline double frequency = 0.0;
inline std::atomic_uint64_t poll_ticks{0};
inline std::array<std::atomic<int64_t>, 3> last_log_ns{};

struct EvalState {
  bool active = false;
  uint32_t idx = 0;
};
// No nesting: ProcessInline is serialized by runtime_mutex and the internal
// stack-pass evaluates never re-enter the injection path.
inline EvalState current;
inline uint64_t next_sequence = 0;
constexpr int64_t kDisplayIntervalNs = 500'000'000;
constexpr int64_t kSampleAgeNs = 2'000'000'000;
constexpr uint32_t kDisplaySamples = 4;
struct DisplayWindow {
  std::array<Stats, kDisplaySamples> samples{};
  uint32_t count = 0;
  uint32_t next = 0;
  int64_t updated_ns = 0;
};
inline std::array<DisplayWindow, 3> display_windows;
// PENDING is a recording, not a result. Keep result ordering even when a
// later pending recording temporarily replaces the displayed state.
inline std::array<uint64_t, 3> result_sequences{};
inline std::array<uint64_t, 3> execution_result_sequences{};
inline uint64_t result_sequence = 0;

inline void Release() {
  if (mapped != nullptr) {
    readback->Unmap(0, nullptr);
    mapped = nullptr;
  }
  if (readback != nullptr) {
    readback->Release();
    readback = nullptr;
  }
  if (heap != nullptr) {
    heap->Release();
    heap = nullptr;
  }
  context_device = nullptr;
  frequency = 0.0;
  head = 0;
  current.active = false;
  for (Segment& s : segments) s = Segment{};
  stats.valid = false;
  stats.state = SampleState::NOT_MEASURED;
  for (auto& stage : stage_stats) stage = Stats{};
  for (auto& stage : execution_stats) stage = Stats{};
  for (auto& stage : completed_stats) stage = Stats{};
  display_windows = {};
  result_sequences = {};
  execution_result_sequences = {};
  result_sequence = 0;
  monitor_events.published = 0;
}

inline bool Ensure(ID3D12Device* device) {
  IUnknown* const identity = renodx::utils::directx::NativeIdentity(device);
  if (context_device != identity) {
    Release();
    context_device = identity;
    ++device_session;
  }
  // A same-device retry must preserve completion-only recordings in the ring.
  if (heap != nullptr) return true;
  D3D12_QUERY_HEAP_DESC heap_desc{};
  heap_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
  heap_desc.Count = kHeapSlots;
  if (FAILED(device->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(&heap)))) {
    heap = nullptr;
    return false;
  }
  D3D12_HEAP_PROPERTIES rb_heap{};
  rb_heap.Type = D3D12_HEAP_TYPE_READBACK;
  D3D12_RESOURCE_DESC rb_desc{};
  rb_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  rb_desc.Width = static_cast<UINT64>(kHeapSlots) * sizeof(uint64_t);
  rb_desc.Height = 1;
  rb_desc.DepthOrArraySize = 1;
  rb_desc.MipLevels = 1;
  rb_desc.SampleDesc.Count = 1;
  rb_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  if (FAILED(device->CreateCommittedResource(
          &rb_heap, D3D12_HEAP_FLAG_NONE, &rb_desc,
          D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) {
    readback = nullptr;
    heap->Release();
    heap = nullptr;
    return false;
  }
  if (FAILED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) {
    mapped = nullptr;
    readback->Release();
    readback = nullptr;
    heap->Release();
    heap = nullptr;
    return false;
  }
  return true;
}

inline bool DeliveryReady(const Segment& s) {
  return (s.adaptive.delivery == nullptr || *s.adaptive.delivery == adaptive_resolution::DeliveryReceipt::DELIVERED)
      && (s.color_delivery == nullptr
          || s.color_delivery->verdict.load(std::memory_order_acquire) == look::ColorAcceptance::ACCEPTED);
}

inline void PublishCompleted(const Stats& sample, uint32_t pass_begin, uint32_t pass_count) {
  auto& completed = completed_stats[StageIndex(sample.path)];
  if (sample.sequence > completed.sequence) {
    completed = sample;
  }
  // A newer completion from another output can already occupy the Stage slot.
  if (completed_observer != nullptr) {
    completed_observer(sample, pass_begin, pass_count);
  }
}

inline void Reject(const Segment& s, SampleState state) {
#if defined(NR_NEXUS_DEV_CONTROL)
  if (s.native_xefg_phase != 0) return;
#endif
  if (s.measure && s.adaptive.session != nullptr && state != SampleState::PENDING && DeliveryReady(s)) {
    s.adaptive.session->ObserveGpu({.generation = s.adaptive.generation,
        .frame = s.adaptive.application_frame, .sequence = s.sequence,
        .recorded_ns = static_cast<int64_t>(s.comparison.recorded_ns), .completed_ns = NowNs(),
        .role = s.adaptive.role, .required_roles = s.adaptive.required_roles,
        .paired = s.adaptive.paired, .pair_first_frame = s.adaptive.pair_first_frame,
        .sampling_generation = s.adaptive.sampling_generation}, NowNs());
  }
  if (s.measure && state != SampleState::PENDING && ((s.diagnostic_token != 0 && raw_observer != nullptr)
#if defined(NR_NEXUS_DEV_CONTROL)
      || (s.benchmark_token != 0 && benchmark_observer != nullptr)
#endif
      )) {
    Stats rejected{.width = s.width, .height = s.height, .passes = s.passes,
                   .state = state, .sequence = s.sequence, .measured_ns = NowNs(),
                   .identity = s.comparison.identity,
                   .recorded_ns = static_cast<int64_t>(s.comparison.recorded_ns)};
    std::memcpy(rejected.path, s.path, sizeof(rejected.path));
    if (s.diagnostic_token != 0 && raw_observer != nullptr) raw_observer(rejected, s.diagnostic_token);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (s.benchmark_token != 0 && benchmark_observer != nullptr) benchmark_observer(rejected, s.benchmark_token);
#endif
  }
  if (state != SampleState::PENDING && !DeliveryReady(s)) return;
  if (!s.measure) {
    if (state != SampleState::PENDING) {
      auto& sequence = execution_result_sequences[StageIndex(s.path)];
      sequence = std::max(sequence, s.sequence);
    }
    auto& target = execution_stats[StageIndex(s.path)];
    if (s.sequence >= target.sequence) {
      target = Stats{.width = s.width, .height = s.height, .passes = s.passes,
                     .state = state, .sequence = s.sequence, .identity = s.comparison.identity};
      std::memcpy(target.path, s.path, sizeof(target.path));
    }
    return;
  }
  if (state != SampleState::PENDING) {
    auto& sequence = result_sequences[StageIndex(s.path)];
    sequence = std::max(sequence, s.sequence);
    result_sequence = std::max(result_sequence, s.sequence);
  }
  auto& target = stage_stats[StageIndex(s.path)];
  if (s.sequence < target.sequence) return;
  target = Stats{.passes = s.passes, .state = state, .sequence = s.sequence, .measured_ns = NowNs(),
                 .identity = s.comparison.identity, .recorded_ns = static_cast<int64_t>(s.comparison.recorded_ns)};
  std::memcpy(target.path, s.path, sizeof(target.path));
  QueueMonitorSample(target);
  display_windows[StageIndex(s.path)] = {};
  if (s.sequence >= stats.sequence) stats = target;
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void TraceBridgeStages(const Segment& s, const Stats& stats, const uint64_t* timestamps,
                              const void* queue) noexcept {
  namespace trace = temporal_backend::xefg_stage_timing;
  std::array<uint64_t, kTimerMaxPasses> begin{}, end{};
  uint32_t evaluation_mask = 0;
  for (uint32_t pass = 0; pass < s.pass_count; ++pass) {
    const auto& work = stats.passes[pass];
    if (work.state != SampleState::VALID || work.edit_reused) continue;
    begin[pass] = timestamps[PassEvalStart(pass)];
    end[pass] = timestamps[PassEvalEnd(pass)];
    evaluation_mask |= 1u << work.id;
  }
  TraceLoggingWrite(
      trace::Provider(), "Dx11NrBridgeGpuStages", TraceLoggingLevel(5),
      TraceLoggingUInt64(s.bridge_source.generation, "SourceGeneration"),
      TraceLoggingUInt64(s.bridge_source.sequence, "SourceSequence"),
      TraceLoggingUInt64(s.bridge_source.fence, "BridgeFence"),
      TraceLoggingUInt64(s.bridge_source.value, "BridgeFenceValue"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "Queue"),
      TraceLoggingUInt64(static_cast<uint64_t>(frequency), "GpuFrequency"),
      TraceLoggingUInt64(s.bridge_clock.cpu, "CpuCalibration"),
      TraceLoggingUInt64(s.bridge_clock.gpu, "GpuCalibration"),
      TraceLoggingUInt64(timestamps[kSlotFrameStart], "GpuBegin"),
      TraceLoggingUInt64(timestamps[kSlotCopyBackEnd], "GpuEnd"),
      TraceLoggingUInt32(s.pass_begin, "PassBegin"),
      TraceLoggingUInt32(s.pass_count, "PassCount"),
      TraceLoggingUInt32(evaluation_mask, "EvaluationMask"),
      TraceLoggingUInt64Array(begin.data(), s.pass_count, "EvaluateBegin"),
      TraceLoggingUInt64Array(end.data(), s.pass_count, "EvaluateEnd"));
}
#endif

// `log` enables NRGpuTimers' rate-limited lines. Raw diagnostics still see
// successful GPU execution when the output consumer rejects the result.
inline bool Publish(const Segment& s, bool log, const void* queue) {
  const auto& previous_stage = stage_stats[StageIndex(s.path)];
  // Recording a newer pending sample does not supersede a completed result.
  // Present-owned lists can be reused before the next lifecycle poll.
  const bool superseded = s.sequence < result_sequences[StageIndex(s.path)]
      || (s.sequence < previous_stage.sequence && previous_stage.state != SampleState::PENDING);
  if (frequency <= 0.0 || mapped == nullptr) return false;
  const uint64_t* q = mapped + s.base;
  if (q[kSlotFrameStart] == kUnwritten) {
    ++unexecuted_segments;
    Reject(s, SampleState::DISCARDED);
    return false;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (s.native_xefg_phase != 0) {
    namespace trace = temporal_backend::xefg_stage_timing;
    if ((s.written & 0x1f) != 0x1f || !std::is_sorted(q,q+5) || !trace::Enabled()) return false;
    TraceLoggingWrite(trace::Provider(),"GameNativeXeFgPhaseGpu",TraceLoggingLevel(5),
        TraceLoggingUInt64(s.native_xefg_source,"Frame"),TraceLoggingUInt32(s.native_xefg_phase,"Phase"),
        TraceLoggingBool(s.native_xefg_wrote_real,"CopiedReal"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue),"Queue"),
        TraceLoggingUInt64(static_cast<uint64_t>(frequency),"Frequency"),
        TraceLoggingUInt64(s.bridge_clock.cpu,"CpuCalibration"),
        TraceLoggingUInt64(s.bridge_clock.gpu,"GpuCalibration"),
        TraceLoggingUInt64(q[0],"Begin"),TraceLoggingUInt64(q[1],"Snapshots"),
        TraceLoggingUInt64(q[2],"Model"),TraceLoggingUInt64(q[3],"Hud"),TraceLoggingUInt64(q[4],"Tail"));
    return true;
  }
#endif
  const double inv = 1000000.0 / frequency;  // ticks -> microseconds
  const auto delta_us = [&](uint32_t a, uint32_t b) -> uint32_t {
    if ((s.written >> a & 1) == 0 || (s.written >> b & 1) == 0 || q[b] <= q[a]) {
      return 0;
    }
    return static_cast<uint32_t>((q[b] - q[a]) * inv + 0.5);
  };

  Stats next;
  const auto has_span = [&](uint32_t a, uint32_t b) {
    return (s.written >> a & 1) != 0 && (s.written >> b & 1) != 0 && q[b] >= q[a];
  };
  if (!has_span(kSlotFrameStart, kSlotCopyBackEnd)
      || (q[kSlotCopyBackEnd] - q[kSlotFrameStart]) * inv > UINT32_MAX) {
    Reject(s, SampleState::INVALID_TIMESTAMPS);
    return false;
  }
  next.total_us = delta_us(kSlotFrameStart, kSlotCopyBackEnd);
  if (s.service_scope) {
    if (!has_span(kSlotServiceStart, kSlotFrameStart)
        || !has_span(kSlotCopyBackEnd, kSlotServiceEnd)
        || (q[kSlotServiceEnd] - q[kSlotServiceStart]) * inv > UINT32_MAX) {
      Reject(s, SampleState::INVALID_TIMESTAMPS);
      return false;
    }
    next.service_total_us = delta_us(kSlotServiceStart, kSlotServiceEnd);
    next.staging_us = delta_us(kSlotServiceStart, kSlotFrameStart);
    next.writeback_us = delta_us(kSlotCopyBackEnd, kSlotServiceEnd);
  }
  next.copies_us = delta_us(kSlotFrameStart, kSlotCopyInEnd)
                   + delta_us(kSlotCommitEnd, kSlotCopyBackEnd);
  next.linearize_us = delta_us(kSlotCopyInEnd, kSlotLinearizeEnd);
  if ((s.written >> kSlotCopyInEnd & 1) == 0) {
    // Pre-SR has no copy-in: the linearize span starts at the frame mark.
    next.linearize_us = delta_us(kSlotFrameStart, kSlotLinearizeEnd);
  }
  for (uint32_t pass = 0; pass < kTimerMaxPasses; ++pass) {
    auto& layer = next.passes[pass];
    layer = s.passes[pass];
    if ((s.written >> PassEncodeStart(pass) & 1) == 0) continue;
    const bool valid_evaluate = (layer.edit_reused
        ? (s.written >> PassEvalStart(pass) & 1) == 0 && has_span(PassEncodeEnd(pass), PassEvalEnd(pass))
        : has_span(PassEncodeEnd(pass), PassEvalStart(pass)) && has_span(PassEvalStart(pass), PassEvalEnd(pass)));
    if (layer.width == 0 || layer.height == 0
        || !has_span(PassEncodeStart(pass), PassEncodeEnd(pass))
        || !valid_evaluate
        || !has_span(PassEvalEnd(pass), PassResolveEnd(pass))
        || q[PassEncodeStart(pass)] < q[kSlotFrameStart]
        || q[PassResolveEnd(pass)] > q[kSlotCopyBackEnd]
        || ((s.written >> PassLookEnd(pass) & 1) != 0
            && (!has_span(PassEvalEnd(pass), PassLookEnd(pass))
                || !has_span(PassLookEnd(pass), PassResolveEnd(pass))))) {
      Reject(s, SampleState::INVALID_TIMESTAMPS);
      return false;
    }
    layer.encode_us = delta_us(PassEncodeStart(pass), PassEncodeEnd(pass));
    layer.eval_us = (layer.edit_reused ? 0u : delta_us(PassEvalStart(pass), PassEvalEnd(pass)));
    layer.resolve_us = delta_us(PassEvalEnd(pass), PassResolveEnd(pass));
    layer.look_us = delta_us(PassEvalEnd(pass), PassLookEnd(pass));
    layer.look_measured = (s.written >> PassLookEnd(pass) & 1) != 0;
    layer.total_us = delta_us(PassEncodeStart(pass), PassResolveEnd(pass));
    layer.state = SampleState::VALID;
    next.encode_us += layer.encode_us;
    next.eval_us += layer.eval_us;
    next.resolve_us += layer.resolve_us;
    next.look_us += layer.look_us;
  }
  if (!s.group_edit_reused && std::none_of(next.passes.begin(), next.passes.end(), [](const auto& pass) {
        return pass.state == SampleState::VALID;
      })) {
    Reject(s, SampleState::NOT_EXECUTED);
    return false;
  }
  if (next.eval_us > next.total_us) {
    Reject(s, SampleState::INVALID_TIMESTAMPS);
    return false;
  }
  const uint64_t chain_slots = (uint64_t{1} << kSlotChainLookStart) | (uint64_t{1} << kSlotChainLookEnd);
  if ((s.written & chain_slots) != 0) {
    if (!has_span(kSlotChainLookStart, kSlotChainLookEnd)
        || q[kSlotChainLookStart] < q[kSlotFrameStart] || q[kSlotChainLookEnd] > q[kSlotCopyBackEnd]) {
      Reject(s, SampleState::INVALID_TIMESTAMPS);
      return false;
    }
    next.chain_look_us = delta_us(kSlotChainLookStart, kSlotChainLookEnd);
    next.chain_look_measured = true;
    if ((s.written >> kSlotCommitEnd & 1) != 0 && q[kSlotChainLookStart] >= q[kSlotCommitEnd]) {
      next.copies_us -= std::min(next.copies_us, next.chain_look_us);
    }
  }
  const uint64_t reference_slots = (uint64_t{1} << kSlotChainReferenceStart) | (uint64_t{1} << kSlotChainReferenceEnd);
  if ((s.written & reference_slots) != 0) {
    if (!has_span(kSlotChainReferenceStart, kSlotChainReferenceEnd)
        || q[kSlotChainReferenceStart] < q[kSlotFrameStart] || q[kSlotChainReferenceEnd] > q[kSlotCopyBackEnd]) {
      Reject(s, SampleState::INVALID_TIMESTAMPS);
      return false;
    }
    next.chain_reference_us = delta_us(kSlotChainReferenceStart, kSlotChainReferenceEnd);
    next.chain_reference_measured = true;
    const auto linearize_begin = ((s.written >> kSlotCopyInEnd & 1) != 0 ? kSlotCopyInEnd : kSlotFrameStart);
    if (has_span(linearize_begin, kSlotLinearizeEnd) && q[kSlotChainReferenceStart] >= q[linearize_begin]
        && q[kSlotChainReferenceEnd] <= q[kSlotLinearizeEnd]) {
      next.linearize_us -= std::min(next.linearize_us, next.chain_reference_us);
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  next.look_work = s.look_work;
#endif
  next.commit_us = delta_us(kSlotCommitStart, kSlotCommitEnd);
  next.own_us = next.total_us - next.eval_us;
  next.width = s.width;
  next.height = s.height;
  std::memcpy(next.path, s.path, sizeof(next.path));
  next.valid = true;
  next.group_edit_reused = s.group_edit_reused;
  next.state = SampleState::VALID;
  next.sequence = s.sequence;
  next.measured_ns = (s.completed_ns != 0 ? s.completed_ns : NowNs());
  next.identity = s.comparison.identity;
  next.recorded_ns = static_cast<int64_t>(s.comparison.recorded_ns);
  next.ordinary_present_reset_epoch = s.ordinary_present_reset_epoch;
  next.queue = queue;
  next.samples = 1;
  const bool complete = s.group_edit_reused || (s.pass_count != 0 && s.pass_count <= kTimerMaxPasses
      && std::all_of(next.passes.begin(), next.passes.begin() + std::min(s.pass_count, kTimerMaxPasses),
          [](const auto& pass) { return pass.state == SampleState::VALID; }));
  if (s.diagnostic_token != 0 && raw_observer != nullptr) {
    raw_observer(next, s.diagnostic_token);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (s.benchmark_token != 0 && benchmark_observer != nullptr) benchmark_observer(next, s.benchmark_token);
  if (complete && s.pass_count <= kTimerMaxPasses && s.bridge_clock.cpu != 0) {
    if (s.bridge_source) {
      TraceBridgeStages(s, next, q, queue);
    } else if (s.dx12_present_source != 0 || s.native_prefg_recording.first != 0) {
      namespace trace = temporal_backend::xefg_stage_timing;
      std::array<uint32_t, kTimerMaxPasses> eval_us{};
      uint32_t evaluation_mask = 0;
      for (uint32_t pass = 0; pass < s.pass_count; ++pass) {
        const auto& measured = next.passes[pass];
        if (measured.state != SampleState::VALID || measured.edit_reused) continue;
        eval_us[pass] = measured.eval_us;
        evaluation_mask |= 1u << measured.id;
      }
      if (s.native_prefg_recording.first != 0) {
        TraceLoggingWrite(trace::Provider(), "NativePreFgNrGpuStages", TraceLoggingLevel(5),
            TraceLoggingUInt64(s.native_prefg_recording.first, "List"),
            TraceLoggingUInt64(s.native_prefg_recording.second, "Recording"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "Queue"),
            TraceLoggingUInt64(static_cast<uint64_t>(frequency), "GpuFrequency"),
            TraceLoggingUInt64(s.bridge_clock.cpu, "CpuCalibration"),
            TraceLoggingUInt64(s.bridge_clock.gpu, "GpuCalibration"),
            TraceLoggingUInt64(q[kSlotFrameStart], "GpuBegin"),
            TraceLoggingUInt64(q[kSlotCopyBackEnd], "GpuEnd"),
            TraceLoggingUInt32(s.pass_begin, "PassBegin"), TraceLoggingUInt32(s.pass_count, "PassCount"),
            TraceLoggingUInt32(evaluation_mask, "EvaluationMask"),
            TraceLoggingUInt32Array(eval_us.data(), s.pass_count, "EvaluateUs"));
      } else {
        TraceLoggingWrite(trace::Provider(), "Dx12NrPresentGpuStages", TraceLoggingLevel(5),
            TraceLoggingUInt64(s.dx12_present_generation, "SourceGeneration"),
            TraceLoggingUInt64(s.dx12_present_source, "SourceSequence"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "Queue"),
            TraceLoggingUInt64(static_cast<uint64_t>(frequency), "GpuFrequency"),
            TraceLoggingUInt64(s.bridge_clock.cpu, "CpuCalibration"),
            TraceLoggingUInt64(s.bridge_clock.gpu, "GpuCalibration"),
            TraceLoggingUInt64(q[kSlotFrameStart], "GpuBegin"),
            TraceLoggingUInt64(q[kSlotCopyBackEnd], "GpuEnd"),
            TraceLoggingUInt32(s.pass_begin, "PassBegin"), TraceLoggingUInt32(s.pass_count, "PassCount"),
            TraceLoggingUInt32(evaluation_mask, "EvaluationMask"),
            TraceLoggingUInt32(next.total_us, "TotalUs"),
            TraceLoggingUInt32Array(eval_us.data(), s.pass_count, "EvaluateUs"));
      }
    }
  }
#endif
  if (!DeliveryReady(s)) return false;
  if (complete) {
    PublishCompleted(next, s.pass_begin, s.pass_count);
  }
  if (s.adaptive.session != nullptr) {
    const bool reused = s.group_edit_reused || (s.pass_count != 0 && s.pass_count <= kTimerMaxPasses
        && std::ranges::all_of(std::span{s.passes}.first(s.pass_count), [](const auto& pass) { return pass.edit_reused; }));
    const bool matching_phase = !s.adaptive.paired
        || (reused == (s.adaptive.application_frame != s.adaptive.pair_first_frame));
    s.adaptive.session->ObserveGpu({.generation = s.adaptive.generation,
        .frame = s.adaptive.application_frame, .sequence = s.sequence,
        .context = reinterpret_cast<uintptr_t>(queue) ^ s.comparison.identity.device_session,
        .recorded_ns = next.recorded_ns, .completed_ns = next.measured_ns,
        .total_us = static_cast<double>(next.total_us), .role = s.adaptive.role,
        .required_roles = s.adaptive.required_roles, .valid = complete && matching_phase,
        .stable = s.adaptive_stable, .paired = s.adaptive.paired,
        .pair_first_frame = s.adaptive.pair_first_frame, .sampling_generation = s.adaptive.sampling_generation}, NowNs());
  }
  if (superseded) return false;
  QueueMonitorSample(next);
  if (s.comparison.sequence != 0 && ComparisonActive()) {
    auto sample = s.comparison;
    sample.completed_ns = next.measured_ns;
    sample.valid = true;
    sample.identity.queue = reinterpret_cast<uint64_t>(queue);
    sample.total_us = next.total_us;
    for (uint32_t pass = 0; pass < sample.pass_count; ++pass) {
      const auto& layer = next.passes[pass];
      sample.passes[pass] = {
          .id = layer.id, .model = layer.model, .width = layer.width, .height = layer.height,
          .output_width = layer.output_width, .output_height = layer.output_height,
          .eval_us = static_cast<double>(layer.eval_us),
          .state = (layer.state == SampleState::VALID ? gpu_comparison::PassState::VALID
                                                     : gpu_comparison::PassState::NOT_EXECUTED),
          .look_executed = layer.look_measured};
    }
    comparison.Observe(sample, next.measured_ns);
    if (!ComparisonActive()) comparison_result = comparison.Results();
  }
  result_sequences[StageIndex(s.path)] = s.sequence;
  if (s.sequence >= result_sequence
      && (s.sequence >= stats.sequence || stats.state == SampleState::PENDING)) {
    stats = next;
  }
  result_sequence = std::max(result_sequence, s.sequence);
  const uint32_t stage = StageIndex(s.path);
  auto& window = display_windows[stage];
  // Never mix queues, pass identities, models or working sizes in one average.
  const auto& previous = window.samples[(window.next + kDisplaySamples - 1) % kDisplaySamples];
  bool same_contract = window.count != 0 && previous.queue == next.queue
      && previous.identity == next.identity
      && previous.group_edit_reused == next.group_edit_reused
      && previous.width == next.width && previous.height == next.height
      && next.measured_ns - previous.measured_ns <= kSampleAgeNs;
  for (uint32_t pass = 0; pass < kTimerMaxPasses && same_contract; ++pass) {
    const auto& a = previous.passes[pass];
    const auto& b = next.passes[pass];
    same_contract = a.id == b.id && a.model == b.model && a.width == b.width && a.height == b.height
        && a.output_width == b.output_width && a.output_height == b.output_height
        && a.state == b.state && a.look_measured == b.look_measured && a.spatial == b.spatial;
  }
  for (uint32_t i = 0; i < window.count && same_contract; ++i) {
    same_contract = next.measured_ns >= window.samples[i].measured_ns
        && next.measured_ns - window.samples[i].measured_ns <= kSampleAgeNs;
  }
  if (!same_contract) window = {};
  window.samples[window.next] = next;
  window.next = (window.next + 1) % kDisplaySamples;
  window.count = std::min(window.count + 1, kDisplaySamples);
  if (!same_contract || next.measured_ns - window.updated_ns >= kDisplayIntervalNs) {
    Stats display = next;
    const auto average = [&](auto member) {
      uint64_t sum = 0;
      for (uint32_t i = 0; i < window.count; ++i) sum += window.samples[i].*member;
      return static_cast<uint32_t>(sum / window.count);
    };
    display.total_us = average(&Stats::total_us);
    display.eval_us = average(&Stats::eval_us);
    display.own_us = display.total_us - display.eval_us;
    display.encode_us = average(&Stats::encode_us);
    display.resolve_us = average(&Stats::resolve_us);
    display.look_us = average(&Stats::look_us);
    display.linearize_us = average(&Stats::linearize_us);
    display.commit_us = average(&Stats::commit_us);
    display.copies_us = average(&Stats::copies_us);
    for (uint32_t pass = 0; pass < kTimerMaxPasses; ++pass) {
      const auto pass_average = [&](auto member) {
        uint64_t sum = 0;
        for (uint32_t i = 0; i < window.count; ++i) sum += window.samples[i].passes[pass].*member;
        return static_cast<uint32_t>(sum / window.count);
      };
      auto& layer = display.passes[pass];
      layer.total_us = pass_average(&PassStats::total_us);
      layer.eval_us = pass_average(&PassStats::eval_us);
      layer.encode_us = pass_average(&PassStats::encode_us);
      layer.resolve_us = pass_average(&PassStats::resolve_us);
      layer.look_us = pass_average(&PassStats::look_us);
    }
    display.samples = window.count;
    for (uint32_t i = 0; i < window.count; ++i) {
      display.measured_ns = std::min(display.measured_ns, window.samples[i].measured_ns);
      display.recorded_ns = std::min(display.recorded_ns, window.samples[i].recorded_ns);
    }
    stage_stats[stage] = display;
    window.updated_ns = next.measured_ns;
  }
  // A newer completion does not refresh the identity or age of an older
  // displayed average. Only replacing the displayed values can do that.
  ++published_segments;
  ++stage_published[stage];
  measured_total_us += next.total_us;

  const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
  auto& log_time = last_log_ns[std::min(s.color_role, 2u)];
  int64_t last = log_time.load(std::memory_order_relaxed);
  if (!log || now_ns - last < 5000000000LL
      || !log_time.compare_exchange_strong(last, now_ns, std::memory_order_relaxed)) {
    return true;
  }
  SafeLog(
      reshade::log::level::info,
      "NR gpu timers [" + std::string(s.path) + " " + std::to_string(s.width)
          + "x" + std::to_string(s.height)
          + "]: total " + std::to_string(next.total_us / 1000.0)
          + "ms, model " + std::to_string(next.eval_us / 1000.0)
          + "ms, own overhead " + std::to_string(next.own_us / 1000.0)
          + "ms (encode " + std::to_string(next.encode_us / 1000.0)
          + ", resolve " + std::to_string(next.resolve_us / 1000.0)
          + ", linearize+scale " + std::to_string(next.linearize_us / 1000.0)
          + ", commit " + std::to_string(next.commit_us / 1000.0)
          + ", copies+park " + std::to_string(next.copies_us / 1000.0) + ")");
  if (s.color_role != 0) {
    std::string detail = "NR gpu FG frame: role=";
    detail += (s.color_role == 2 ? "hudless" : "backbuffer");
    detail += " guide_serial=" + std::to_string(s.guide_serial)
        + " sequence=" + std::to_string(s.sequence)
        + " total_us=" + std::to_string(next.total_us)
        + " model_us=" + std::to_string(next.eval_us);
    for (uint32_t pass = 0; pass < std::min(s.pass_count, kTimerMaxPasses); ++pass) {
      detail += " pass" + std::to_string(s.passes[pass].id + 1)
          + "_model_us=" + std::to_string(next.passes[pass].eval_us);
    }
    SafeLog(reshade::log::level::info, detail + " scope=one_color_chain_single_submission");
  }
  // The look stage on its own line, so the line above keeps its shape for
  // every reader (analyze_longrun.py, the e2e lanes); its span is inside
  // "resolve" there.
  if (next.look_us != 0) {
    SafeLog(
        reshade::log::level::info,
        "NR gpu timers look [" + std::string(s.path) + " " + std::to_string(s.width) + "x"
            + std::to_string(s.height) + "]: look stage "
            + std::to_string(next.look_us / 1000.0) + "ms, inside resolve "
            + std::to_string(next.resolve_us / 1000.0) + "ms");
  }
  return true;
}

}  // namespace internal

// Completion-only samples use the same recording ownership without GPU queries.
// Instrumentation failure never blocks the image path.
inline bool Begin(
    ID3D12GraphicsCommandList* command_list,
    ID3D12Device* device,
    const char* path,
    uint32_t width,
    uint32_t height, uint32_t pass_begin = 0, uint32_t pass_count = 0, bool measure = true,
    bool service_scope = false) {
  if (internal::current.active) {
    auto& outer = internal::segments[internal::current.idx];
    // The diagnostic XeFG wrapper owns one segment through its final private
    // writeback; its sole ProcessInline chain keeps the ordinary core markers.
    if (service_scope || !outer.service_scope || outer.service_list != command_list
        || std::strcmp(path, "present") != 0 || pass_begin != 0 || pass_count != 1
        || outer.width != width || outer.height != height
        || (outer.written & (uint64_t{1} << kSlotFrameStart)) != 0) return false;
    command_list->EndQuery(internal::heap, D3D12_QUERY_TYPE_TIMESTAMP, outer.base + kSlotFrameStart);
    outer.written |= uint64_t{1} << kSlotFrameStart;
    return true;
  }
  if (measure) {
    if (!internal::Ensure(device)) return false;
  } else {
    IUnknown* const identity = renodx::utils::directx::NativeIdentity(device);
    if (internal::context_device != identity) {
      internal::Release();
      internal::context_device = identity;
      ++device_session;
    }
  }
  uint32_t available = 0;
  while (available < kSegmentDepth) {
    const auto& candidate = internal::segments[internal::head];
    if (!candidate.recorded && submission::ResourceReleasable(&candidate)) break;
    internal::head = (internal::head + 1) % kSegmentDepth;
    ++available;
  }
  if (available == kSegmentDepth) {
    // A stale or replayable recording still owns these query/readback slots.
    // Skip instrumentation rather than overwrite memory its GPU work can touch.
    ++dropped_segments;
    return false;
  }
  Segment& s = internal::segments[internal::head];
  s.base = internal::head * kSlotsPerEval;
  s.count = 0;
  s.bypass = false;
  s.group_edit_reused = false;
  s.measure = measure;
  s.pass_begin = pass_begin;
  s.pass_count = pass_count;
  s.lease = GpuLease{};
  s.tick = internal::poll_ticks.load(std::memory_order_relaxed);
  std::strncpy(s.path, path, sizeof(s.path) - 1);
  s.path[sizeof(s.path) - 1] = '\0';
  s.width = width;
  s.height = height;
  s.sequence = ++internal::next_sequence;
  s.proof = SampleState::PENDING;
  s.proof_fence = {};
  s.completed_ns = 0;
  s.expired = false;
  s.guide_serial = 0;
  s.color_role = 0;
  s.ordinary_present_reset_epoch = 0;
  s.passes = {};
  s.comparison = {};
  s.diagnostic_token = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  s.benchmark_token = 0;
  s.bridge_source = {};
  s.bridge_clock = {};
  s.dx12_present_generation = s.dx12_present_source = 0;
  s.native_prefg_recording = {};
  s.native_xefg_source = 0;
  s.native_xefg_phase = 0;
  s.native_xefg_wrote_real = false;
  // The reused query slots must not carry the previous recording's Look receipt.
  s.look_work = {};
#endif
  s.adaptive = {};
  s.adaptive_stable = true;
  s.service_scope = service_scope;
  s.service_list = (service_scope ? command_list : nullptr);
  s.comparison.stage = StageIndex(path);
  s.comparison.recorded_ns = NowNs();
  s.comparison.identity.device_session = device_session;
  if (comparison_settings != nullptr) {
    comparison_settings(&s.comparison.identity);
  }
  if (measure && ComparisonActive()) {
    s.comparison.sequence = s.sequence;
    s.comparison.pass_count = pass_count;
  }
  for (uint32_t pass = 0; pass < std::min(pass_count, kTimerMaxPasses); ++pass) {
    s.passes[pass].id = pass_begin + pass;
  }
  internal::current.active = true;
  internal::current.idx = internal::head;
  const uint32_t first_slot = (service_scope ? kSlotServiceStart : kSlotFrameStart);
  if (s.measure) {
    command_list->EndQuery(
        internal::heap, D3D12_QUERY_TYPE_TIMESTAMP, s.base + first_slot);
  }
  s.count = first_slot + 1;
  s.written = uint64_t{1} << first_slot;
  return true;
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline bool BeginNativeXeFgPhase(ID3D12GraphicsCommandList* list, ID3D12Device* device,
                                 uint32_t width, uint32_t height, uint64_t frame, uint32_t phase) {
  if (internal::current.active || !Begin(list,device,"xefg",width,height)) return false;
  auto& sample = internal::segments[internal::current.idx];
  sample.native_xefg_source = frame;
  sample.native_xefg_phase = phase;
  return true;
}
#endif

inline void SetPass(uint32_t pass, uint32_t id, uint32_t model, uint32_t width,
                    uint32_t height, uint32_t output_width, uint32_t output_height, SpatialWork spatial = {}) {
  if (!internal::current.active || pass >= kTimerMaxPasses) return;
  internal::segments[internal::current.idx].passes[pass] = PassStats{
      .id = id, .model = model, .width = width, .height = height,
      .output_width = output_width, .output_height = output_height, .spatial = spatial};
}

inline void Mark(ID3D12GraphicsCommandList* command_list, uint32_t slot) {
  if (!internal::current.active || slot >= kSlotsPerEval) return;
  Segment& s = internal::segments[internal::current.idx];
  if (s.measure) {
    command_list->EndQuery(
        internal::heap, D3D12_QUERY_TYPE_TIMESTAMP, s.base + slot);
  }
  if (slot >= s.count) s.count = slot + 1;
  s.written |= uint64_t{1} << slot;
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void MarkNativeXeFgTail(ID3D12GraphicsCommandList* list, bool copied_real) {
  if (!internal::current.active) return;
  auto& sample = internal::segments[internal::current.idx];
  if (sample.native_xefg_phase == 0) return;
  sample.native_xefg_wrote_real = copied_real;
  Mark(list,4);
}
#endif

inline void MarkEditReuse(ID3D12GraphicsCommandList* command_list, uint32_t pass) {
  if (!internal::current.active || pass >= kTimerMaxPasses) return;
  // This boundary ends Apply/Snapshot and starts resolve. The full pass
  // includes that GPU work; there is no NGX Evaluate interval to publish.
  internal::segments[internal::current.idx].passes[pass].edit_reused = true;
  Mark(command_list, PassEvalEnd(pass));
}

// The finished-color anchor bypasses every layer. Only the frame-level
// timestamps apply to this recording.
#if defined(NR_NEXUS_DEV_CONTROL)
inline void MarkAccumulation(const look::AccumulationCandidate& candidate, uint32_t first, uint32_t count,
                             bool chain_exit, const std::shared_ptr<const look::ColorReceipt>& receipt) {
  if (!internal::current.active || count == 0 || first >= kTimerMaxPasses || count > kTimerMaxPasses - first) return;
  auto& work = internal::segments[internal::current.idx].look_work;
  work.receipt = receipt;
  work.chain_exit |= chain_exit;
  work.pass_mask |= ((1u << count) - 1u) << first;
  if (candidate.operation == look::AccumulationOperation::OBSERVE) {
    ++work.observation_count;
  } else if (candidate.read_prior) {
    ++work.transport_count;
  }
}
#endif

inline void MarkGroupEditReuse(ID3D12GraphicsCommandList* command_list) {
  if (internal::current.active) {
    internal::segments[internal::current.idx].group_edit_reused = true;
    Mark(command_list, kSlotCommitEnd);
  }
}

// Flags the current segment as a zero-strength passthrough frame: it resolves
// and frees the ring slot, but never publishes stats (the chain recorded no
// work worth timing).
inline void MarkBypassed() {
  if (!internal::current.active) return;
  internal::segments[internal::current.idx].bypass = true;
}

// Resolve on the original list and retain its slots through the existing
// recording tracker. The lease is delivery telemetry only, never readback proof.
inline void End(ID3D12GraphicsCommandList* command_list, bool finish_service = false) {
  if (!internal::current.active) return;
  Segment& s = internal::segments[internal::current.idx];
  if (s.service_scope && !finish_service) return;
  if (s.service_scope) {
    Mark(command_list, kSlotServiceEnd);
  }
  internal::current.active = false;
  s.service_list = nullptr;
  if (s.comparison.sequence != 0 && comparison_settings != nullptr) {
    auto identity = s.comparison.identity;
    comparison_settings(&identity);
    if (identity != s.comparison.identity) s.comparison.stable = false;
  }
  // Even a start-only recording owns its query slot until Reset and GPU
  // completion. It will reject as incomplete, but cannot be reused yet.
  // Only the slots this chain wrote.  A chain writes a sparse set - one stack
  // pass leaves the other passes' slots unwritten, a pass without look work
  // its look slot - and resolving a query that was never performed is invalid
  // D3D12 ("Cannot Resolve query that has never been performed"): through
  // alpha47 every timed evaluate with fewer than four passes raised it once
  // per unwritten slot under the debug layer.  Each run of written slots
  // resolves on its own; the readers skip unwritten slots by `written`.
  for (uint32_t first = 0; s.measure && first < s.count;) {
    if ((s.written >> first & 1) == 0) {
      ++first;
      continue;
    }
    uint32_t end = first + 1;
    while (end < s.count && (s.written >> end & 1) != 0) ++end;
    command_list->ResolveQueryData(
        internal::heap, D3D12_QUERY_TYPE_TIMESTAMP, s.base + first, end - first,
        internal::readback, static_cast<UINT64>(s.base + first) * sizeof(uint64_t));
    first = end;
  }
  // The segment is its own tracked object, as in norm_trace::Record; the CPU
  // stamp lands before this list can be submitted.
  if (s.measure) {
    internal::mapped[s.base + kSlotFrameStart] = kUnwritten;
  }
  submission::TrackUse(command_list, &s);
  s.lease = AcquireGpuLease();
  s.tick = internal::poll_ticks.load(std::memory_order_relaxed);
  s.recorded = true;
  internal::head = (internal::head + 1) % kSegmentDepth;
  const auto& previous = (s.measure ? stage_stats[StageIndex(s.path)] : execution_stats[StageIndex(s.path)]);
  if (!previous.valid) internal::Reject(s, SampleState::PENDING);
}

// Called by the existing tracker before it forgets a closed recording.
// No tracker re-entry or queue-map lock here: Poll resolves the frequency later.
inline void PreserveSubmissionProof(
    const void* marker, const std::vector<submission::GenerationSubmission>& submissions) {
  const auto address = reinterpret_cast<uintptr_t>(marker);
  const auto first = reinterpret_cast<uintptr_t>(internal::segments);
  if (address < first || address - first >= sizeof(internal::segments)
      || (address - first) % sizeof(Segment) != 0) return;
  auto& s = internal::segments[(address - first) / sizeof(Segment)];
  if (!s.recorded) return;
  if (submissions.empty()) {
    s.proof = SampleState::DISCARDED;
    return;
  }
  if (submissions.size() != 1 || s.proof != SampleState::PENDING) {
    s.proof = SampleState::REPLAYED;
    return;
  }
  const auto& receipt = submissions.front();
  if (receipt.pending || receipt.fence.empty()) {
    s.proof = SampleState::PROOF_UNAVAILABLE;
    return;
  }
  const auto completed = receipt.fence->GetCompletedValue();
  if (completed == UINT64_MAX) {
    s.proof = SampleState::DEVICE_REMOVED;
  } else if (!receipt.CanSupplyContents()) {
    s.proof = SampleState::PROOF_UNAVAILABLE;
  } else if (completed >= receipt.value) {
    s.proof = SampleState::VALID;
    s.proof_fence = receipt.fence;
  }
}

// Lifecycle-tick side (runtime_mutex held), after DrainRetiredResources
// preserved closed-recording receipts. Expiry rejects a measurement without
// releasing slots a parked recording can still reference. `log`: as Publish's.
inline void Poll(bool exact_proofs, bool log) {
  if (ComparisonActive()) {
    comparison.Tick(NowNs());
    if (!ComparisonActive()) comparison_result = comparison.Results();
  }
  internal::poll_ticks.fetch_add(1, std::memory_order_relaxed);
  for (auto& timing : stage_stats) {
    if (timing.valid && NowNs() - timing.measured_ns > internal::kSampleAgeNs) {
      timing.valid = false;
      timing.state = SampleState::EXPIRED;
    }
  }
  for (auto& proof : execution_stats) {
    if (proof.valid && NowNs() - proof.measured_ns > internal::kSampleAgeNs) {
      proof.valid = false;
      proof.state = SampleState::EXPIRED;
    }
  }
  for (auto& proof : completed_stats) {
    if (proof.valid && NowNs() - proof.measured_ns > internal::kSampleAgeNs) {
      proof.valid = false;
      proof.state = SampleState::EXPIRED;
    }
  }
  if (stats.valid && NowNs() - stats.measured_ns > internal::kSampleAgeNs) {
    stats.valid = false;
    stats.state = SampleState::EXPIRED;
  }
  // Oldest-first, but one parked recording must not suppress other stages.
  for (uint32_t offset = 0; offset < kSegmentDepth; ++offset) {
    Segment& s = internal::segments[(internal::head + offset) % kSegmentDepth];
    if (!s.recorded) continue;
    if (internal::poll_ticks.load(std::memory_order_relaxed) - s.tick >= kStaleTicks && !s.expired) {
      s.expired = true;
      ++dropped_segments;
      internal::Reject(s, SampleState::EXPIRED);
    }
    // Even a completed fence does not exclude future replay. Keep slots until
    // the recording closes; expired slots are retained too, but never read.
    if (!submission::ResourceReleasable(&s)) continue;
    if (!s.expired) {
      if (!exact_proofs || s.proof == SampleState::PENDING) s.proof = SampleState::PROOF_UNAVAILABLE;
      if (s.bypass) s.proof = SampleState::BYPASSED;
      if (s.proof == SampleState::VALID) {
        if (s.completed_ns == 0) s.completed_ns = NowNs();
        // Keep the existing segment and exact proof until the consumer
        // answers. Other segments continue through this poll independently.
        if ((s.adaptive.delivery != nullptr && *s.adaptive.delivery == adaptive_resolution::DeliveryReceipt::PENDING)
            || (s.color_delivery != nullptr
                && s.color_delivery->verdict.load(std::memory_order_acquire) == look::ColorAcceptance::PENDING)) {
          continue;
        }
      }
      if (s.proof == SampleState::VALID && !s.measure) {
        bool complete = s.pass_count != 0 && s.pass_count <= kTimerMaxPasses
            && (s.written & (uint64_t{1} << kSlotFrameStart)) != 0;
        for (uint32_t pass = 0; pass < std::min(s.pass_count, kTimerMaxPasses); ++pass) {
          const auto& layer = s.passes[pass];
          const uint64_t eval_start = uint64_t{1} << PassEvalStart(pass);
          const uint64_t required = (uint64_t{1} << PassEncodeStart(pass))
              | (uint64_t{1} << PassEncodeEnd(pass)) | (layer.edit_reused ? 0 : eval_start)
              | (uint64_t{1} << PassEvalEnd(pass)) | (uint64_t{1} << PassResolveEnd(pass));
          if (layer.id != s.pass_begin + pass || layer.width == 0 || layer.height == 0
              || (s.written & required) != required || (layer.edit_reused && (s.written & eval_start) != 0)) {
            complete = false;
          }
        }
        if (internal::DeliveryReady(s)
            && (complete || (s.group_edit_reused && (s.written & (uint64_t{1} << kSlotCopyBackEnd)) != 0))) {
          Stats next{.width = s.width, .height = s.height, .valid = true, .group_edit_reused = s.group_edit_reused, .passes = s.passes,
                     .state = SampleState::VALID, .sequence = s.sequence, .measured_ns = s.completed_ns,
                     .identity = s.comparison.identity,
                     .recorded_ns = static_cast<int64_t>(s.comparison.recorded_ns),
                     .ordinary_present_reset_epoch = s.ordinary_present_reset_epoch};
#if defined(NR_NEXUS_DEV_CONTROL)
          next.look_work = s.look_work;
#endif
          std::memcpy(next.path, s.path, sizeof(next.path));
          for (uint32_t pass = 0; pass < s.pass_count; ++pass) {
            next.passes[pass].state = SampleState::VALID;
            next.passes[pass].look_measured = (s.written & (uint64_t{1} << PassLookEnd(pass))) != 0;
          }
          internal::PublishCompleted(next, s.pass_begin, s.pass_count);
          auto& target = execution_stats[StageIndex(s.path)];
          if (s.sequence >= internal::execution_result_sequences[StageIndex(s.path)]
              && (s.sequence >= target.sequence || target.state == SampleState::PENDING)) {
            internal::execution_result_sequences[StageIndex(s.path)] = s.sequence;
            target = next;
          }
        } else if (internal::DeliveryReady(s)) {
          internal::Reject(s, SampleState::NOT_EXECUTED);
        }
      } else if (s.proof == SampleState::VALID) {
        internal::frequency = 0;
        const void* measured_queue = nullptr;
        {
          std::shared_lock lock(queue_completion_mutex);
          for (const auto& [queue, tracker] : queue_completions) {
            if (tracker.fence != s.proof_fence.fence) continue;
            UINT64 rate = 0;
            if (SUCCEEDED(queue->GetTimestampFrequency(&rate)) && rate != 0) {
              internal::frequency = static_cast<double>(rate);
              measured_queue = queue;
#if defined(NR_NEXUS_DEV_CONTROL)
              if ((s.native_xefg_phase != 0 || (log && (s.bridge_source || s.dx12_present_source != 0 || s.native_prefg_recording.first != 0)))
                  && temporal_backend::xefg_stage_timing::Enabled()
                  && FAILED(queue->GetClockCalibration(&s.bridge_clock.gpu, &s.bridge_clock.cpu))) {
                s.bridge_clock = {};
              }
#endif
            }
            break;
          }
        }
        if (internal::frequency > 0) {
          if (internal::Publish(s, log, measured_queue) && QueryGpuLease(s.lease) == GpuLeaseState::kPending) {
            ++lease_starved_segments;
          }
        } else {
          internal::Reject(s, SampleState::PROOF_UNAVAILABLE);
        }
      } else {
        if (s.proof == SampleState::DISCARDED) ++unexecuted_segments;
        internal::Reject(s, s.proof);
      }
    }
    s.proof_fence = {};
    s.lease = {};
    s.adaptive = {};
    s.recorded = false;
  }
}

// Device teardown / shutdown.
inline void ReleaseAll() { internal::Release(); }

}  // namespace renodx::addons::dlss5::gpu_timers
