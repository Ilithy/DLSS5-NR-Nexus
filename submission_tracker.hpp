/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Exact submission-use tracking for GPU object lifetime (v6 audit issue 01).
//
// A GpuLease (gpu_lease.hpp) snapshots `last_assigned + 1` for EVERY known
// queue: any queue's next submission proves the lease, whether or not that
// submission touched the guarded resources, and an idle queue starves every
// lease forever. This module replaces that guess for resource retention with
// the actual dependency graph:
//
//   - Recording a command that can reference an addon-owned GPU object
//     registers a USE on the list's current RECORDING GENERATION (everything
//     recorded between Reset calls; D3D12 requires recording to finish before
//     the first submit, so uses always precede the generation's submissions).
//   - ExecuteCommandLists attaches an exact (fence, value) completion token to
//     the submitted generations via a two-phase protocol (see
//     BeginSubmission/CompleteSubmission) that cannot be orphaned by a
//     concurrent Reset.
//   - A generation releases its uses only when it is closed (Reset/destroy:
//     replay impossible) AND every submission completed - or the device was
//     removed (UINT64_MAX fence), which is the existing retirement semantic.
//     A submission without a proof (faulted queue Signal) retains until
//     teardown, exactly like an unproven lease.
//
// D3D12 lifetime facts this depends on (Microsoft, "Recording command lists
// and bundles"): command lists do not retain referenced objects; a recorded
// list may be executed repeatedly until it is Reset; Reset discards the
// recording but not in-flight executions of earlier submissions.
//
// Pointer identity is safe for USES because every consumer holds its own COM
// reference for the object's lifetime (retirement releases last), so a
// tracked address cannot be recycled by a new allocation while tracked.

#pragma once

#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../utils/directx.hpp"
#include "gpu_lease.hpp"
#include "module_guid.hpp"
#include "native_guide_read.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "temporal/dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::submission {

// CPU ordering of real Execute forwards on one observed Present queue.
// An owned Execute in the exclusive gate follows game entry E and precedes E+1.
struct QueueOrderProof {
  uint64_t domain = 0;
  uint64_t entry = 0;
  bool owned_after = false;

  constexpr bool Precedes(const QueueOrderProof& next) const noexcept {
    return domain != 0 && domain == next.domain
        && (entry < next.entry || (entry == next.entry && !owned_after && next.owned_after));
  }
};

// One completion token attached to a generation by one ExecuteCommandLists
// call. `pending` marks the two-phase window: reserved before the real
// forward, filled with the fence proof after the post-submit Signal. A
// completed token with a null fence is an UNPROVABLE submission - nothing may
// ever prove it, so its generation retains until teardown.
struct GenerationSubmission {
  bool pending = true;
  bool healthy_native_forward = false;
  bool retirement_only = false;
  FenceRef fence;
  // Zero with a fence means that only observed device removal can retire it.
  uint64_t value = 0;
  uint64_t list_identity = 0;
  uint64_t recording_generation = 0;
  QueueOrderProof queue_order;

  bool CanSupplyContents() const noexcept {
    return !pending && !retirement_only && !fence.empty() && value != 0;
  }

  bool CompletedForRetirement(uint64_t completed) const noexcept {
    return completed == UINT64_MAX || (value != 0 && completed >= value);
  }
};

enum class RecordingOwner : uint8_t {
  kUnknown,
  kOrdinaryPresent,
  kXeFg,
  kBridge,
  kBorrowedGame,
  kConflicting,
};

enum class UseKind : uint8_t {
  kUnknown,
  kIndependentGuide,
  kProvider,
  kOutputColor,
  // A CPU completion receipt with separately tracked GPU and Provider dependencies.
  kIndependentCpuObservation,
};
enum class CloseReason : uint8_t { kOpen, kReset, kDestroyed, kOwnerDiscarded };

struct OutputUse {
  const void* resource = nullptr;
  uint32_t subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  uint64_t version = 0;
  bool operator==(const OutputUse&) const = default;
};

struct ResourceUse {
  const void* object = nullptr;
  UseKind kind = UseKind::kUnknown;
  OutputUse output;
};

struct IssuedGpuDependency {
  FenceRef fence;
  uint64_t value = 0;
};
inline std::atomic_bool issued_gpu_dependencies{false};

// Optional observation survives pruning, so a CPU state ledger can distinguish
// a discarded recording from one whose submitted work completed.
struct RecordingStatus {
  uint64_t list = 0;
  uint64_t generation = 0;
  std::atomic_bool submitted{false};
  std::atomic_bool closed{false};
  std::atomic_bool commands_closed{false};
  std::atomic<CloseReason> close_reason{CloseReason::kOpen};
  // Nonzero only for a single healthy execution after this private SR
  // reader was ordered on the application's presentation queue.
  std::atomic_uint64_t ordered_guide_capture{0};
  // Protected by tracker_mutex. Survives pruning as positive evidence for
  // objects whose last recording is no longer in live_uses.
  native_guide_queue::SubmissionOrder guide_order;
  uint64_t last_execute = 0;
  bool completed_healthy = false;
  size_t completed_submission_count = 0;
  bool completed_native_forward = false;
  std::vector<const void*> completed_uses;
};

// One recording generation of one command list.
struct Generation {
  // False once the recording was discarded (Reset) or the list destroyed:
  // the app can no longer replay it.
  bool open = true;
  RecordingOwner owner = RecordingOwner::kUnknown;
  CloseReason close_reason = CloseReason::kOpen;
  // Addon-owned GPU objects this recording can reference (deduplicated).
  std::vector<const void*> uses;
  std::vector<ResourceUse> classified_uses;
  std::vector<IssuedGpuDependency> dependencies;
  std::vector<GenerationSubmission> submissions;
  std::shared_ptr<RecordingStatus> status;
  // The first observed Execute has its own reservation. A later Execute may
  // complete its reservation first and cannot supply this one's proof.
  uint64_t first_execute = 0;
  size_t first_submission_index = SIZE_MAX;
  // Marked before any reservation allocation. If bookkeeping throws, the
  // real Execute still runs and Reset must not turn this into a discarded use.
  uint64_t unreserved_submissions = 0;
  std::shared_ptr<native_guide_queue::GuideReadPacket> guide_read;
  bool guide_read_conflict = false;
  // Only explicit writes to potential SR outputs. The resource generation
  // and first operation are enough to recognize a pre-recorded overwrite.
  struct SceneWrite {
    uint64_t resource_generation;
    uint64_t operation;
  };
  std::vector<SceneWrite> scene_writes;
};

struct ListState {
  // Generation id currently being recorded; entries are created lazily by the
  // first use or submission, so untouched game lists cost nothing.
  uint64_t current = 1;
  bool current_observed = false;
  bool destroyed = false;
  std::unordered_map<uint64_t, Generation> generations;
  // Every pointer seen to carry this identity - under ReShade two, the
  // wrapper the record side is handed and the native the submit side is.
  // They exist for the destroy path (see identity_by_pointer) and are
  // dropped with the entry that names them.
  std::vector<const void*> aliases;
};

// {B0E3C1A4-7D25-4E86-9F0B-2C6A8D41E573}, per loaded copy (module_guid.hpp):
// another copy's identities are keys into ITS tracker, not this one's.
inline const GUID kListIdentityGuid = ModuleScopedGuid(
    {0xb0e3c1a4, 0x7d25, 0x4e86, {0x9f, 0x0b, 0x2c, 0x6a, 0x8d, 0x41, 0xe5, 0x73}});
inline std::atomic_uint64_t next_list_identity{1};
// Lists whose private data refused the identity (telemetry; expected 0).
// They fall back to a pointer key, which is exactly the broken state below,
// so a non-zero value here is the one thing that makes it visible.
inline std::atomic_uint64_t list_identity_fallbacks{0};

// The tracker key of `list`.
//
// It cannot be the pointer.  The record side (TrackUse, OnCommandListReset)
// runs from the command-list detours, which are installed on the object the
// host holds and hands to NGX - under ReShade, its WRAPPER.  The submit side
// (BeginSubmission) runs from the queue detour, which is installed on
// `queue->get_native()` and is therefore handed NATIVE list pointers.  Keyed
// by pointer, the two halves name two different lists and no submission can
// ever be matched to the work it carried: measured on every T2 profile,
// `submitted=0` on runs that injected 238 of 240 evaluates.
//
// That is not a lost counter.  A generation that closes with an empty
// submissions vector reads as COMPLETE in PruneCompletedGenerations, so its
// uses are dropped - and when a retirement carries `tracker_proof` the
// tracker is the ONLY authority deciding that a workset or an NR feature may
// be freed, the GPU lease having been bypassed.
//
// Private data is the join, and it is the same one the state shadow already
// relies on: D3D12 proxies forward private data to the native object, so an
// identity written through the wrapper IS the identity the native read
// returns.  Verbatim forwarding, verified in the pinned source
// (external/reshade/source/d3d12/d3d12_command_list.cpp:129-136:
// `return _orig->GetPrivateData(guid, pDataSize, pData);` and the same for
// SetPrivateData), and measured end to end on the T2 host: `submitted=239
// fallbacks=0` on the profile that read `submitted=0` the build before.  With `create`, a list without one gets one (TrackUse); without,
// an untracked list returns its pointer key, which matches only lists whose
// identity could not be stored.  Pointer keys carry the top bit; identities
// count up from 1 and never reach it.
inline uint64_t ListIdentity(ID3D12CommandList* list, bool create) {
  uint64_t identity = 0;
  UINT size = sizeof(identity);
  if (SUCCEEDED(list->GetPrivateData(kListIdentityGuid, &size, &identity))
      && size == sizeof(identity) && identity != 0) {
    return identity;
  }
  if (create) {
    identity = next_list_identity.fetch_add(1, std::memory_order_relaxed);
    if (SUCCEEDED(list->SetPrivateData(
            kListIdentityGuid, sizeof(identity), &identity))) {
      return identity;
    }
    list_identity_fallbacks.fetch_add(1, std::memory_order_relaxed);
  }
  return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(list))
      | (uint64_t{1} << 63);
}

inline std::mutex tracker_mutex;
inline std::unordered_map<uint64_t, ListState> tracked_lists;
// Pointer -> identity, for the one caller that must NOT touch the object.
// The destroy notification arrives while the list is being destroyed -
// ReShade invokes it from ~D3D12GraphicsCommandList, and the GPU harness
// delivers it deliberately for pointers that are already dead - so that key
// has to come from a table.  Filled by the live paths, which see the object
// alive, and emptied with the entry it names.
inline std::unordered_map<const void*, uint64_t> identity_by_pointer;
// Live-use refcount per tracked pointer: how many generations can still
// execute or replay it. Absent/zero means nothing retains the object.
inline std::unordered_map<const void*, uint64_t> live_uses;
inline uint64_t next_execute = 1;  // tracker_mutex
// What PruneCompletedGenerations may still act on, so the per-present prune
// skips tracker_mutex and the walk of every tracked list while there is none
// (NR off or idle).  Exact after each prune (the generations it left; it
// erases every emptied destroyed list), raised by each change that can add
// work (a use, a Reset, a destroy), every write under tracker_mutex, so the
// newest write always covers the newest state.  Read without the lock: a
// stale 0 defers one prune to the next present, which reads the raised value
// - a prune is delayed, never lost.
inline std::atomic_uint64_t generations_outstanding{0};

// Sticky arming for the queue-detour gate (v6.5.3, 007 First Light field
// log).  The ExecuteCommandLists detour must stay GPU-inert - no per-queue
// fence, no appended post-submit signal - until the addon recorded its first
// tracked use, because in a passive session (NR declined by the restore-
// target gate, the game initializing frame generation) those appended
// signals were the mod's only GPU-visible mutation.  Every consumer of the
// proof machinery - generations with uses, and every lease (retirements,
// probes, captures) - appears strictly after some TrackUse, so arming here
// can never strand a proof: a use is always recorded before the submission
// that must prove it, and arming is sticky, so leases held across idle
// stretches still see their queues advance exactly as before.  Cleared only
// by ResetAll (teardown / device-generation boundary).
inline std::atomic_bool ever_tracked_uses{false};

inline bool HasEverTrackedUses() noexcept {
  return ever_tracked_uses.load(std::memory_order_acquire);
}

// Record the pointer that resolved to `key`, so the destroy notification
// can find the entry without dereferencing a dying object. Lock held.
inline void RememberAliasLocked(
    const void* list, uint64_t key, ListState& state) {
  const auto existing = identity_by_pointer.find(list);
  if (existing != identity_by_pointer.end()) {
    if (existing->second == key) return;
    // A recycled address: the pointer now names a different list. The live
    // path is authoritative - it just read the identity off the object.
    existing->second = key;
  } else {
    identity_by_pointer.emplace(list, key);
  }
  for (const void* alias : state.aliases) {
    if (alias == list) return;
  }
  state.aliases.push_back(list);
}

// The pointer the destroy event will name for `list`: ReShade raises it with
// `get_native()`, the list behind its proxy.  The record side holds the proxy,
// and until v7.0.0-alpha47 the native alias was learned only at
// BeginSubmission - so a recording destroyed without ever being submitted was
// destroyed under a key nothing had stored, and its open generation retained
// every use for the rest of the session (dlss5_gpu case
// wrapped_list_destroyed_unsubmitted).  Resolved before the tracker lock.
inline ID3D12CommandList* DestroyAlias(ID3D12CommandList* list) {
  renodx::utils::directx::NativeFromReShadeProxy(&list);
  return list;
}

// Record-time (evaluate thread): the list's current recording can reference
// `resource`. Idempotent within a generation.
inline void SetRecordingOwner(ID3D12CommandList* list, RecordingOwner owner, bool only_if_unknown = false) {
  if (list == nullptr || owner == RecordingOwner::kUnknown) return;
  ID3D12CommandList* const native = DestroyAlias(list);
  std::lock_guard lock(tracker_mutex);
  const uint64_t key = ListIdentity(list, true);
  ListState& state = tracked_lists[key];
  state.current_observed = true;
  RememberAliasLocked(list, key, state);
  if (native != list) RememberAliasLocked(native, key, state);
  auto& recorded_owner = state.generations[state.current].owner;
  if (recorded_owner == RecordingOwner::kUnknown) {
    recorded_owner = owner;
  } else if (!only_if_unknown && recorded_owner != owner) {
    recorded_owner = RecordingOwner::kConflicting;
  }
}

inline void TrackUse(ID3D12CommandList* list, const void* resource,
                     UseKind kind = UseKind::kUnknown, const OutputUse& output = {}) {
  if (list == nullptr || resource == nullptr) return;
  ever_tracked_uses.store(true, std::memory_order_release);
  ID3D12CommandList* const native = DestroyAlias(list);
  std::lock_guard<std::mutex> lock(tracker_mutex);
  const uint64_t key = ListIdentity(list, true);
  ListState& state = tracked_lists[key];
  state.current_observed = true;
  RememberAliasLocked(list, key, state);
  if (native != list) RememberAliasLocked(native, key, state);
  Generation& generation = state.generations[state.current];
  if (std::ranges::none_of(generation.classified_uses, [&](const ResourceUse& use) {
        return use.object == resource && use.kind == kind && use.output == output;
      })) {
    generation.classified_uses.push_back({.object = resource, .kind = kind, .output = output});
  }
  if (std::ranges::find(generation.uses, resource) != generation.uses.end()) return;
  generation.uses.push_back(resource);
  ++live_uses[resource];
  generations_outstanding.fetch_add(1, std::memory_order_relaxed);
}


// The producer Signal has already been enqueued on an independent queue.
// Bind the Wait to the SDK's actual consuming recording, not to a guessed
// presentation queue or to the thread on which Evaluate recorded the copy.
inline bool RegisterIssuedGpuDependency(ID3D12CommandList* list, ID3D12Fence* fence, uint64_t value) {
  if (list == nullptr || fence == nullptr || value == 0) return false;
  const auto native = DestroyAlias(list);
  std::lock_guard lock(tracker_mutex);
  const auto identity = ListIdentity(list, true);
  if ((identity >> 63) != 0) return false;
  auto& state = tracked_lists[identity];
  state.current_observed = true;
  RememberAliasLocked(list, identity, state);
  if (native != list) RememberAliasLocked(native, identity, state);
  auto& generation = state.generations[state.current];
  if (!generation.open || generation.first_execute != 0) return false;
  auto& dependencies = generation.dependencies;
  if (const auto found = std::ranges::find_if(dependencies, [fence](const auto& point) {
        return point.fence.fence == fence;
      }); found != dependencies.end()) {
    found->value = (std::max)(found->value, value);
  } else {
    dependencies.push_back({FenceRef(fence), value});
  }
  issued_gpu_dependencies.store(true, std::memory_order_release);
  return true;
}

inline void OrderIssuedGpuDependencies(ID3D12CommandQueue* queue, UINT count,
                                       ID3D12CommandList* const* lists) {
  if (queue == nullptr || count == 0 || lists == nullptr
      || !issued_gpu_dependencies.load(std::memory_order_acquire)) return;
  std::vector<IssuedGpuDependency> dependencies;
  {
    const std::lock_guard lock(tracker_mutex);
    for (UINT i = 0; i < count; ++i) {
      const auto list = tracked_lists.find(ListIdentity(lists[i], false));
      if (list == tracked_lists.end()) continue;
      const auto recording = list->second.generations.find(list->second.current);
      if (recording == list->second.generations.end()) continue;
      for (const auto& point : recording->second.dependencies) {
        if (const auto found = std::ranges::find_if(dependencies, [&](const auto& previous) {
              return previous.fence.fence == point.fence.fence;
            }); found != dependencies.end()) {
          found->value = (std::max)(found->value, point.value);
        } else {
          dependencies.push_back(point);
        }
      }
    }
  }
  for (const auto& point : dependencies) {
    const auto completed = point.fence->GetCompletedValue();
    [[maybe_unused]] const HRESULT result = completed < point.value ? queue->Wait(point.fence.fence, point.value) : S_FALSE;
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      TraceLoggingWrite(trace::Provider(), "BorrowedGameMfgExecuteDependency", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "ConsumingQueue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(point.fence.fence), "ProducerFence"),
          TraceLoggingUInt64(point.value, "RequestedValue"), TraceLoggingUInt64(completed, "CompletedValue"),
          TraceLoggingUInt32(count, "ListCount"), TraceLoggingHResult(result, "WaitResult"));
    }
#endif
  }
}

inline void CloseRecordingLocked(Generation* generation, CloseReason reason) {
  if (!generation->open) return;
  generation->open = false;
  generation->close_reason = reason;
  if (generation->status != nullptr) {
    generation->status->close_reason.store(reason);
    generation->status->closed.store(true);
  }
}

// Reset hook: the recorded generation can never be replayed or submitted
// again; earlier submissions of it may still be executing, so it releases
// only once they completed. A new generation begins implicitly. Return the
// borrowed native alias so raw command observers can end the same recording.
inline ID3D12CommandList* OnCommandListReset(ID3D12CommandList* list) {
  if (list == nullptr) return nullptr;
  ID3D12CommandList* const native = DestroyAlias(list);
  std::lock_guard<std::mutex> lock(tracker_mutex);
  const uint64_t key = ListIdentity(list, false);
  const auto it = tracked_lists.find(key);
  if (it == tracked_lists.end()) return native;
  ListState& state = it->second;
  RememberAliasLocked(list, key, state);
  if (native != list) RememberAliasLocked(native, key, state);
  // Only a generation that exists (it has uses: BeginSubmission drops empty
  // ones) has anything to close.  Through rc4 this created an empty closed
  // one on every Reset of every list NR ever touched, and the next prune
  // erased it again: with NR off that was one entry per list per frame, so
  // generations_outstanding could never read 0. Advance only an observed
  // recording, so the native Reset hook and a private pool reporting the
  // same successful Reset do not invent a second recording generation.
  if (const auto current = state.generations.find(state.current);
      current != state.generations.end()) {
    CloseRecordingLocked(&current->second, CloseReason::kReset);
    generations_outstanding.fetch_add(1, std::memory_order_relaxed);
  }
  if (state.current_observed) {
    ++state.current;
    state.current_observed = false;
  }
  return native;
}

// The owner has irrevocably canceled submission of its own recording.
// Closing a D3D12 list alone does not provide this guarantee.
inline bool DiscardOwnedRecording(ID3D12CommandList* list, RecordingOwner owner) {
  if (list == nullptr || (owner != RecordingOwner::kOrdinaryPresent
      && owner != RecordingOwner::kXeFg && owner != RecordingOwner::kBridge)) return false;
  std::lock_guard lock(tracker_mutex);
  const auto found = tracked_lists.find(ListIdentity(list, false));
  if (found == tracked_lists.end()) return false;
  auto& state = found->second;
  const auto recording = state.generations.find(state.current);
  if (recording == state.generations.end() || recording->second.owner != owner) return false;
  CloseRecordingLocked(&recording->second, CloseReason::kOwnerDiscarded);
  // Keep this generation current until the real Reset. The owner may still
  // destroy the list, and a stale Execute must stay attributed to this record.
  generations_outstanding.fetch_add(1, std::memory_order_relaxed);
  return true;
}

// Destruction (final Release observed): replay is impossible, so open
// generations close; already-submitted generations still wait for their
// completion proofs. The list entry is forgotten once everything pruned.
inline void OnCommandListDestroyed(ID3D12CommandList* list) {
  if (list == nullptr) return;
  std::lock_guard<std::mutex> lock(tracker_mutex);
  // NOT ListIdentity: `list` may already be dead here, and a GetPrivateData
  // on it is an access violation (measured - the GPU harness untracks its
  // case lists after they were dropped).
  const auto alias = identity_by_pointer.find(list);
  if (alias == identity_by_pointer.end()) return;
  const auto it = tracked_lists.find(alias->second);
  if (it == tracked_lists.end()) return;
  it->second.destroyed = true;
  for (auto& [id, generation] : it->second.generations) {
    CloseRecordingLocked(&generation, CloseReason::kDestroyed);
  }
  generations_outstanding.fetch_add(1, std::memory_order_relaxed);
}

// Phase 1 of the submit protocol, called BEFORE forwarding the real
// ExecuteCommandLists: reserve a pending submission slot on every submitted
// list's current generation. The reservation exists before the call returns,
// so a Reset issued right after the submit can never close the generation
// ahead of its proof. Generations with no tracked uses are skipped - the
// addon did not record into them and retains nothing.
struct PendingSubmission {
  // The list's stable identity, not its pointer: the reservation is made on
  // the submit side and redeemed there too, but the generation it names was
  // opened by the record side through a different object (see ListIdentity).
  uint64_t list = 0;
  uint64_t generation = 0;
  size_t submission_index = 0;
  std::shared_ptr<native_guide_queue::GuideReadPacket> guide_read;
};

#ifdef NR_NEXUS_TEST_SUBMISSION_FAILURE
inline void (*reservation_fault)(unsigned) = nullptr;
#endif

inline std::vector<PendingSubmission> BeginSubmission(
    UINT count, ID3D12CommandList* const* lists) {
  std::vector<PendingSubmission> pending;
  if (lists == nullptr) return pending;
  std::lock_guard<std::mutex> lock(tracker_mutex);
  const uint64_t execute = next_execute++;
  // Cover the whole batch before any operation that can allocate. A throw
  // on the first list must also retain every later list that Execute forwards.
  for (UINT i = 0; i < count; ++i) {
    if (lists[i] == nullptr) continue;
    const auto list = tracked_lists.find(ListIdentity(lists[i], false));
    if (list == tracked_lists.end()) continue;
    const auto generation = list->second.generations.find(list->second.current);
    if (generation == list->second.generations.end()) continue;
    auto& recording = generation->second;
    // A speculative scene write can disqualify an SR version. It owns no
    // GPU resources and cannot justify a receipt on every replay.
    if (recording.status && (!recording.uses.empty() || !recording.scene_writes.empty())) {
      recording.status->last_execute = execute;
      recording.status->submitted.store(true);
    }
    if (recording.uses.empty()) continue;
    ++recording.unreserved_submissions;
    if (recording.first_execute == 0) {
      recording.first_execute = execute;
    }
    if (recording.status != nullptr) {
      recording.status->guide_order = {};
      recording.status->ordered_guide_capture.store(0, std::memory_order_relaxed);
    }
  }
  for (UINT i = 0; i < count; ++i) {
    ID3D12CommandList* list = lists[i];
    if (list == nullptr) continue;
    const uint64_t key = ListIdentity(list, false);
    const auto it = tracked_lists.find(key);
    if (it == tracked_lists.end()) continue;
    ListState& state = it->second;
    RememberAliasLocked(list, key, state);
    Generation& generation = state.generations[state.current];
    if (generation.uses.empty()) {
      // A scene-only list remains replayable until Reset or destruction.
      if (generation.submissions.empty() && generation.scene_writes.empty()) {
        state.generations.erase(state.current);
      }
      continue;
    }
#ifdef NR_NEXUS_TEST_SUBMISSION_FAILURE
    if (reservation_fault != nullptr) reservation_fault(0);
#endif
    const size_t submission_index = generation.submissions.size();
    generation.submissions.push_back({
        .list_identity = key, .recording_generation = state.current});
#ifdef NR_NEXUS_TEST_SUBMISSION_FAILURE
    if (reservation_fault != nullptr) reservation_fault(1);
#endif
    pending.push_back({.list = key, .generation = state.current, .submission_index = submission_index,
                       .guide_read = generation.guide_read});
    if (generation.first_execute == execute && generation.first_submission_index == SIZE_MAX) {
      generation.first_submission_index = submission_index;
    }
    --generation.unreserved_submissions;
  }
  return pending;
}

// The source owner calls this after recording its tracked clone writes. Two
// capture owners on one recording make the one-reader seam ambiguous.
inline bool RegisterGuideRead(const RecordingStatus& status, const std::shared_ptr<native_guide_queue::GuideReadPacket>& read) {
  const std::lock_guard lock(tracker_mutex);
  if (read == nullptr || read->recording != std::pair{status.list, status.generation}
      || status.list == 0 || (status.list >> 63) != 0 || status.commands_closed.load()) return false;
  const auto list = tracked_lists.find(status.list);
  if (list == tracked_lists.end() || list->second.current != status.generation) return false;
  const auto found = list->second.generations.find(status.generation);
  if (found == list->second.generations.end() || found->second.status.get() != &status) return false;
  auto& generation = found->second;
  if (!generation.open || generation.owner != RecordingOwner::kBorrowedGame || generation.first_execute != 0
      || generation.guide_read_conflict) return false;
  if (generation.guide_read != nullptr) {
    generation.guide_read.reset();
    generation.guide_read_conflict = true;
    return false;
  }
  generation.guide_read = read;
  return true;
}

// The reader is appended to the real ordinary batch on this producer queue.
inline bool CanForwardGuideRead(const PendingSubmission& pending, ID3D12CommandQueue* queue, ID3D12CommandList* list,
                                uint64_t configuration) {
  const auto& read = pending.guide_read;
  if (read == nullptr || read->producer != list || read->reader == nullptr || read->reader.Get() == list
      || read->present_queue == nullptr || read->device == nullptr || !read->HasCurrentFrontend()
      || read->configuration != configuration || queue == nullptr) return false;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
      || FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr
      || renodx::utils::directx::NativeIdentity(device.Get()) != read->device.Get()) return false;
  if (!renodx::utils::directx::SameNativeObject(queue, read->present_queue.Get()) && device->GetNodeCount() != 1) return false;
  const std::lock_guard lock(tracker_mutex);
  const auto tracked = tracked_lists.find(pending.list);
  if (tracked == tracked_lists.end() || tracked->second.current != pending.generation) return false;
  const auto found = tracked->second.generations.find(pending.generation);
  if (found == tracked->second.generations.end()) return false;
  const auto& generation = found->second;
  return generation.open && generation.owner == RecordingOwner::kBorrowedGame && generation.guide_read == read
      && generation.status != nullptr && generation.status->commands_closed.load() && generation.unreserved_submissions == 0
      && pending.submission_index == 0 && generation.submissions.size() == 1 && generation.submissions.front().pending;
}

// Phase 2, called after the post-submit Signal: fill the reserved slots with
// the exact completion proof. A null fence leaves them unprovable (faulted
// queue) - retained until teardown, never guessed.
inline void CompleteSubmission(
    const std::vector<PendingSubmission>& pending,
    ID3D12Fence* fence,
    uint64_t value,
    QueueOrderProof queue_order = {},
    bool healthy_native_forward = false,
    bool retirement_only = false,
    uint64_t ordered_guide_capture = 0, native_guide_queue::SubmissionOrder guide_order = {}) {
  if (pending.empty()) return;
  std::lock_guard<std::mutex> lock(tracker_mutex);
  for (const PendingSubmission& reservation : pending) {
    const auto list_it = tracked_lists.find(reservation.list);
    if (list_it == tracked_lists.end()) continue;
    const auto gen_it = list_it->second.generations.find(reservation.generation);
    if (gen_it == list_it->second.generations.end()) continue;
    auto& submissions = gen_it->second.submissions;
    if (reservation.submission_index >= submissions.size()) continue;
    auto& submission = submissions[reservation.submission_index];
    if (!submission.pending) continue;
    submission.pending = false;
    submission.healthy_native_forward = healthy_native_forward;
    submission.retirement_only = retirement_only;
    submission.fence = FenceRef(fence);
    submission.value = value;
    submission.queue_order = queue_order;
    if (gen_it->second.status != nullptr && submissions.size() == 1
        && gen_it->second.unreserved_submissions == 0 && healthy_native_forward && submission.CanSupplyContents()) {
      guide_order.position = static_cast<size_t>(&reservation - pending.data());
      gen_it->second.status->guide_order = guide_order;
      gen_it->second.status->ordered_guide_capture.store(ordered_guide_capture, std::memory_order_release);
    }
  }
}

// Present-thread poll: drop closed generations whose submissions all
// completed. Device removal (fence reports UINT64_MAX) counts as completed -
// a dead device cannot touch the resources again. Before a completed use is
// forgotten, an optional consumer can preserve its exact submission provenance
// (F5 needs the producing queue even after the guide copy finished). This runs
// under tracker_mutex and must not re-enter the tracker. Returns generations
// pruned (diagnostic).
inline size_t PruneCompletedGenerations(
    void (*on_pruned_use)(const void*, const std::vector<GenerationSubmission>&) = nullptr) {
  if (generations_outstanding.load(std::memory_order_relaxed) == 0) return 0;
  std::lock_guard<std::mutex> lock(tracker_mutex);
  size_t pruned = 0;
  uint64_t left = 0;
  for (auto list_it = tracked_lists.begin(); list_it != tracked_lists.end();) {
    auto& generations = list_it->second.generations;
    left += generations.size();
    for (auto gen_it = generations.begin(); gen_it != generations.end();) {
      const Generation& generation = gen_it->second;
      bool done = generation.unreserved_submissions == 0;
      bool device_removed = !generation.submissions.empty();
      if (done) {
        for (const GenerationSubmission& submission :
             generation.submissions) {
          if (submission.pending || submission.fence.empty()) {
            done = false;
            break;
          }
          const uint64_t completed = submission.fence->GetCompletedValue();
          device_removed &= completed == UINT64_MAX;
          if (!submission.CompletedForRetirement(completed)) {
            done = false;
            break;
          }
        }
      }
      // A terminal device cannot execute or replay its lists, and may reject
      // Reset. This retires lifetimes only; readback must still reject removal.
      done &= !generation.open || device_removed;
      if (!done) {
        ++gen_it;
        continue;
      }
      if (generation.status != nullptr) {
        // Copy before publishing either proof. Allocation failure leaves the
        // generation live and cannot turn a partial snapshot into evidence.
        generation.status->completed_uses = generation.uses;
        bool healthy = !generation.submissions.empty() && !device_removed;
        for (const auto& receipt : generation.submissions) {
          healthy &= receipt.CanSupplyContents() && receipt.fence->GetCompletedValue() != UINT64_MAX;
        }
        if (healthy) {
          generation.status->completed_healthy = true;
          generation.status->completed_submission_count = generation.submissions.size();
          generation.status->completed_native_forward = std::ranges::all_of(
              generation.submissions, &GenerationSubmission::healthy_native_forward);
        }
      }
      for (const void* use : generation.uses) {
        if (on_pruned_use != nullptr) on_pruned_use(use, generation.submissions);
        const auto use_it = live_uses.find(use);
        if (use_it != live_uses.end() && --use_it->second == 0) {
          live_uses.erase(use_it);
        }
      }
      gen_it = generations.erase(gen_it);
      ++pruned;
      --left;
    }
    if (list_it->second.destroyed && generations.empty()) {
      for (const void* alias : list_it->second.aliases) {
        const auto a = identity_by_pointer.find(alias);
        // Guarded: a recycled address may already name a newer list.
        if (a != identity_by_pointer.end() && a->second == list_it->first) {
          identity_by_pointer.erase(a);
        }
      }
      list_it = tracked_lists.erase(list_it);
    } else {
      ++list_it;
    }
  }
  generations_outstanding.store(left, std::memory_order_relaxed);
  return pruned;
}

// True when no tracked generation can still execute or replay `resource`.
// Untracked pointers are releasable by definition (nothing was recorded
// against them).  Replay-safe: a use leaves live_uses only when its
// generation is pruned, and PruneCompletedGenerations prunes closed ones.
inline bool ResourceReleasable(const void* resource) {
  if (resource == nullptr) return true;
  std::lock_guard<std::mutex> lock(tracker_mutex);
  return live_uses.find(resource) == live_uses.end();
}

// Identifies one recording, rather than a list that can be Reset/replayed.
// The B1 source and its final copy must be recorded in this exact order on
// the same recording; equal queue fence values alone cannot prove that.
inline std::pair<uint64_t, uint64_t> RecordingIdentity(ID3D12CommandList* list) {
  if (list == nullptr) return {};
  ID3D12CommandList* const native = DestroyAlias(list);
  std::lock_guard lock(tracker_mutex);
  const auto identity = ListIdentity(list, true);
  auto& state = tracked_lists[identity];
  state.current_observed = true;
  RememberAliasLocked(list, identity, state);
  if (native != list) RememberAliasLocked(native, identity, state);
  return {identity, state.current};
}

inline std::shared_ptr<RecordingStatus> ObserveRecordingLocked(uint64_t identity, ListState& state) {
  auto& generation = state.generations[state.current];
  if (generation.status == nullptr) {
    generation.status = std::make_shared<RecordingStatus>();
    generation.status->list = identity;
    generation.status->generation = state.current;
    generation.status->submitted.store(generation.first_execute != 0);
    generation.status->close_reason.store(generation.close_reason);
    generation.status->closed.store(!generation.open);
  }
  return generation.status;
}

inline std::shared_ptr<RecordingStatus> ObserveRecording(ID3D12CommandList* list, RecordingOwner* owner = nullptr) {
  if (list == nullptr) return {};
  std::lock_guard lock(tracker_mutex);
  const auto identity = ListIdentity(list, true);
  auto& state = tracked_lists[identity];
  state.current_observed = true;
  if (owner != nullptr) *owner = state.generations[state.current].owner;
  return ObserveRecordingLocked(identity, state);
}

inline std::shared_ptr<RecordingStatus> TrackSceneWrite(ID3D12CommandList* list, uint64_t resource_generation,
                                                       uint64_t operation) {
  if (!list || !resource_generation) return {};
  auto* native = DestroyAlias(list);
  const std::lock_guard lock(tracker_mutex);
  const auto identity = ListIdentity(list, true);
  auto& state = tracked_lists[identity];
  state.current_observed = true;
  RememberAliasLocked(list, identity, state);
  if (native != list) RememberAliasLocked(native, identity, state);
  const auto status = ObserveRecordingLocked(identity, state);
  auto& writes = state.generations[state.current].scene_writes;
  if (std::ranges::find(writes, resource_generation, &Generation::SceneWrite::resource_generation) == writes.end()) {
    writes.push_back({resource_generation, operation});
  }
  return status;
}

struct SceneOverwrite {
  std::shared_ptr<RecordingStatus> recording;
  uint64_t operation;
  uint64_t previous_execute = 0;

  bool SubmittedSinceObservationLocked() const {
    return recording->submitted.load() && (!previous_execute || previous_execute != recording->last_execute);
  }
};

// A worker may have recorded a write before the producer chose this target.
// An older Execute on a still-replayable list does not itself overwrite it.
inline std::vector<SceneOverwrite> PendingSceneOverwrites(uint64_t resource_generation,
                                                         const RecordingStatus* producer) {
  std::vector<SceneOverwrite> result;
  const std::lock_guard lock(tracker_mutex);
  for (const auto& [_, list] : tracked_lists) {
    const auto current = list.generations.find(list.current);
    if (current == list.generations.end()) continue;
    const auto& recording = current->second;
    if (!recording.open || !recording.status || recording.status.get() == producer) continue;
    const auto& writes = recording.scene_writes;
    const auto it = std::ranges::find(writes, resource_generation, &Generation::SceneWrite::resource_generation);
    if (it != writes.end()) result.push_back({recording.status, it->operation, recording.status->last_execute});
  }
  return result;
}

// D3D12 Close forbids appending to this recording while leaving it replayable.
inline void ObserveCommandListClose(ID3D12CommandList* list) {
  std::lock_guard lock(tracker_mutex);
  const auto state = tracked_lists.find(ListIdentity(list, false));
  if (state == tracked_lists.end()) return;
  const auto recording = state->second.generations.find(state->second.current);
  if (recording != state->second.generations.end() && recording->second.status != nullptr) {
    recording->second.status->commands_closed.store(true);
  }
}

inline bool OnlyRecordingUses(const void* use, std::pair<uint64_t, uint64_t> recording) {
  std::lock_guard lock(tracker_mutex);
  for (const auto& [identity, state] : tracked_lists) {
    for (const auto& [generation, data] : state.generations) {
      if ((identity != recording.first || generation != recording.second)
          && std::ranges::find(data.uses, use) != data.uses.end()) return false;
    }
  }
  return true;
}

// Conservative record-time reuse: every object must have positive provenance.
// Other recordings must be non-replayable AND all their submissions complete.
// This establishes serialization, not a resource-state or SDK contract.
inline bool CanReuseRecordingObjects(
    const std::vector<const void*>& objects,
    std::pair<uint64_t, uint64_t> recording,
    const std::shared_ptr<RecordingStatus>& previous) {
  std::lock_guard lock(tracker_mutex);
  if (previous == nullptr || (recording.first >> 63) != 0
      || list_identity_fallbacks.load(std::memory_order_relaxed) != 0) return false;
  for (const void* object : objects) {
    if (object == nullptr) continue;
    const bool discarded = previous->closed.load() && !previous->submitted.load();
    bool known = (previous->completed_healthy || discarded)
        && std::ranges::find(previous->completed_uses, object) != previous->completed_uses.end();
    for (const auto& [identity, state] : tracked_lists) {
      for (const auto& [generation, data] : state.generations) {
        if (std::ranges::find(data.uses, object) == data.uses.end()) continue;
        known = true;
        if (data.unreserved_submissions != 0) return false;
        if (identity == recording.first && generation == recording.second) continue;
        if (data.open) return false;
        if (data.submissions.empty()) {
          // The caller reconstructs this exact discarded recording's state.
          // Other recordings of these objects must still satisfy the contract.
          if (discarded && identity == previous->list && generation == previous->generation) continue;
          return false;
        }
        for (const auto& receipt : data.submissions) {
          if (!receipt.CanSupplyContents()) return false;
          const auto completed = receipt.fence->GetCompletedValue();
          if (completed == UINT64_MAX || completed < receipt.value) return false;
        }
      }
    }
    if (!known) return false;
  }
  return true;
}

// What a whole-session release (Shutdown) may assume about the recordings
// that carry addon work (RecordedWorkState).  One rule decides it, the same
// one PruneCompletedGenerations applies per object: a recording is done with
// the addon's objects only when it is CLOSED (Reset or destroyed) AND every
// submission of it completed.  Completion alone is not the end of a list's
// use - D3D12 executes a closed list again, as often as the app likes, until
// it is Reset (LIFE-08, rc11: the hostile harness parked a list that carried
// NR work, paused, rebuilt the swapchain, then executed the list again; the
// teardown had released NR state on "every submission completed" and the
// replay hung the device, DXGI_ERROR_DEVICE_HUNG, on rc10).
enum class RecordedWork {
  // Recordings are closed and completed, or their submitted device is removed.
  // This is a lifetime verdict, never evidence of successful GPU execution.
  kComplete,
  // Every submission completed, but a recording was never Reset: the app can
  // still execute it again, and that execution reaches the addon's objects.
  kReplayable,
  // A recording is still unsubmitted (the app's to submit - a game's
  // submission thread can hold a recorded list across the moment its
  // swapchain is destroyed, see OnDestroySwapchain), or a submission is in
  // flight or has no proof.
  kPending,
};

// A valid completion token may still be in flight. Only missing submission
// proofs require admission to stop; an unsubmitted recording has no such fault.
inline bool HasUnprovenSubmissions() {
  std::lock_guard<std::mutex> lock(tracker_mutex);
  for (const auto& [key, state] : tracked_lists) {
    for (const auto& [id, generation] : state.generations) {
      if (generation.uses.empty()) continue;
      if (generation.unreserved_submissions != 0) return true;
      for (const GenerationSubmission& submission : generation.submissions) {
        if (submission.pending || submission.fence.empty()
            || (submission.value == 0 && submission.fence->GetCompletedValue() != UINT64_MAX)) return true;
      }
    }
  }
  return false;
}

enum class SubmissionProofState : uint8_t {
  kUnsubmitted,
  kUnreserved,
  kReserved,
  kSignalFailed,
  kInFlight,
  kComplete,
  kDeviceRemoved,
};

struct SubmissionFact {
  SubmissionProofState state = SubmissionProofState::kUnsubmitted;
  FenceRef fence;
  uint64_t value = 0;
  uint64_t completed_value = 0;
};

struct RecordingBlocker {
  uint64_t list = 0;
  uint64_t generation = 0;
  RecordingOwner owner = RecordingOwner::kUnknown;
  CloseReason close_reason = CloseReason::kOpen;
  RecordedWork work = RecordedWork::kPending;
  std::vector<ResourceUse> uses;
  uint64_t first_execute = 0;
  SubmissionFact first_submission;
  uint64_t unreserved_submissions = 0;
  std::vector<SubmissionFact> submissions;
};

inline SubmissionFact ReadSubmission(const GenerationSubmission& submission) {
  if (submission.pending) return {.state = SubmissionProofState::kReserved};
  if (submission.fence.empty()) return {.state = SubmissionProofState::kSignalFailed};
  const uint64_t completed = submission.fence->GetCompletedValue();
  if (!submission.CanSupplyContents()) {
    return {.state = (completed == UINT64_MAX ? SubmissionProofState::kDeviceRemoved : SubmissionProofState::kSignalFailed),
            .completed_value = completed};
  }
  const auto state = (completed == UINT64_MAX ? SubmissionProofState::kDeviceRemoved
                      : completed >= submission.value ? SubmissionProofState::kComplete
                                                      : SubmissionProofState::kInFlight);
  return {.state = state, .fence = submission.fence, .value = submission.value, .completed_value = completed};
}

// The exact observed generation, not a later replay or another frame, is
// sufficient evidence of submission. Do not wait for its fence here.
inline bool FirstHealthyUse(const RecordingStatus& status, const void* use) {
  std::lock_guard lock(tracker_mutex);
  if (!status.submitted.load() || !status.commands_closed.load()) return false;
  if (status.completed_healthy && status.completed_submission_count == 1
      && std::ranges::find(status.completed_uses, use) != status.completed_uses.end()) return true;
  const auto list = tracked_lists.find(status.list);
  if (list == tracked_lists.end()) return false;
  const auto recording = list->second.generations.find(status.generation);
  if (recording == list->second.generations.end()) return false;
  const auto& data = recording->second;
  if (data.first_execute == 0 || data.unreserved_submissions != 0
      || data.first_submission_index >= data.submissions.size()
      || std::ranges::find(data.uses, use) == data.uses.end()) return false;
  const auto first = ReadSubmission(data.submissions[data.first_submission_index]);
  return first.state == SubmissionProofState::kInFlight || first.state == SubmissionProofState::kComplete;
}

// This proves the historical recording alone. New work using the same objects
// has its own ordering requirement and may still be in flight.
inline bool ExactOwnedRecordingCompleted(const RecordingStatus& recording, std::span<const void* const> objects) {
  const std::lock_guard lock(tracker_mutex);
  if (recording.list == 0 || (recording.list >> 63) != 0 || !recording.closed.load()
      || !recording.submitted.load() || recording.close_reason.load() != CloseReason::kOwnerDiscarded) return false;
  const auto has_objects = [&](const std::vector<const void*>& uses) {
    return std::ranges::all_of(objects, [&](const void* object) {
      return object != nullptr && std::ranges::find(uses, object) != uses.end();
    });
  };
  if (recording.completed_healthy) {
    return recording.completed_submission_count == 1 && has_objects(recording.completed_uses);
  }
  const auto list = tracked_lists.find(recording.list);
  if (list == tracked_lists.end()) return false;
  const auto found = list->second.generations.find(recording.generation);
  if (found == list->second.generations.end()) return false;
  const auto& generation = found->second;
  if (generation.status.get() != &recording || generation.open || generation.first_execute == 0
      || generation.unreserved_submissions != 0 || generation.submissions.size() != 1
      || !has_objects(generation.uses)) return false;
  const auto proof = ReadSubmission(generation.submissions.front());
  return proof.state == SubmissionProofState::kComplete && proof.value != 0;
}

// Pending takes precedence over replayable. When requested, keep every
// blocker, including closed generations with outstanding executions.
template <typename Includes>
inline RecordedWork InspectRecordedWork(Includes includes, std::vector<RecordingBlocker>* blockers,
                                        ID3D12Fence* ordered_queue_fence = nullptr) {
  if (blockers != nullptr) {
    blockers->clear();
  }
  std::lock_guard lock(tracker_mutex);
  RecordedWork overall = RecordedWork::kComplete;
  for (const auto& [identity, state] : tracked_lists) {
    for (const auto& [id, generation] : state.generations) {
      if (generation.uses.empty() || !includes(identity, id, generation)) continue;
      bool pending = (generation.unreserved_submissions != 0
                      || (generation.open && generation.submissions.empty()));
      bool device_removed = !generation.submissions.empty();
      for (const GenerationSubmission& submission : generation.submissions) {
        if (submission.pending || submission.fence.empty()) {
          pending = true;
          device_removed = false;
          continue;
        }
        const uint64_t completed = submission.fence->GetCompletedValue();
        device_removed &= completed == UINT64_MAX;
        const bool already_ordered = !generation.open && ordered_queue_fence != nullptr
            && submission.fence.fence == ordered_queue_fence && submission.value != 0;
        pending |= !submission.CompletedForRetirement(completed) && !already_ordered;
      }
      const auto work = (pending ? RecordedWork::kPending
                         : generation.open && !device_removed ? RecordedWork::kReplayable
                                                              : RecordedWork::kComplete);
      if (work == RecordedWork::kComplete) continue;
      if (work == RecordedWork::kPending || overall == RecordedWork::kComplete) {
        overall = work;
      }
      if (blockers == nullptr) {
        if (overall == RecordedWork::kPending) return overall;
        continue;
      }
      RecordingBlocker blocker{
          .list = identity, .generation = id, .owner = generation.owner,
          .close_reason = generation.close_reason, .work = work,
          .uses = generation.classified_uses, .first_execute = generation.first_execute,
          .unreserved_submissions = generation.unreserved_submissions};
      if (generation.first_submission_index < generation.submissions.size()) {
        blocker.first_submission = ReadSubmission(generation.submissions[generation.first_submission_index]);
      } else if (generation.first_execute != 0) {
        blocker.first_submission.state = SubmissionProofState::kUnreserved;
      }
      for (const auto& submission : generation.submissions) {
        blocker.submissions.push_back(ReadSubmission(submission));
      }
      blockers->push_back(std::move(blocker));
    }
  }
  return overall;
}

inline RecordedWork RecordedWorkState(std::vector<RecordingBlocker>* blockers = nullptr) {
  return InspectRecordedWork([](uint64_t, uint64_t, const Generation&) { return true; }, blockers);
}

// The caller inventories everything its Provider replacement will release.
// Independent guides and CPU observations keep their own recording lifetimes.
inline RecordedWork ProviderTeardownWorkState(std::span<const void* const> objects,
                                              std::vector<RecordingBlocker>* blockers = nullptr) {
  return InspectRecordedWork([&](uint64_t identity, uint64_t, const Generation& generation) {
    if ((identity >> 63) != 0 || list_identity_fallbacks.load(std::memory_order_relaxed) != 0
        || generation.owner != RecordingOwner::kBorrowedGame || generation.classified_uses.empty()) return true;
    return std::ranges::any_of(generation.classified_uses, [&](const ResourceUse& use) {
      return (use.kind != UseKind::kIndependentGuide && use.kind != UseKind::kIndependentCpuObservation)
          || use.output.resource != nullptr
          || std::ranges::find(objects, use.object) != objects.end();
    });
  }, blockers);
}

inline bool OutputUseConflicts(const ResourceUse& use, const OutputUse& output) {
  if (use.kind == UseKind::kUnknown) return output.resource == nullptr || use.object == output.resource;
  if (use.kind != UseKind::kOutputColor) return false;
  return output.resource == nullptr || use.output.resource == nullptr
      || (use.output.resource == output.resource
          && (use.output.subresource == output.subresource
              || use.output.subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES
              || output.subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES));
}

inline RecordedWork OutputWorkState(std::span<const OutputUse> outputs,
                                    const std::pair<uint64_t, uint64_t>& current_recording = {},
                                    std::vector<RecordingBlocker>* blockers = nullptr,
                                    ID3D12Fence* ordered_queue_fence = nullptr) {
  return InspectRecordedWork([&](uint64_t identity, uint64_t id, const Generation& generation) {
    if (std::pair{identity, id} == current_recording) return false;
    return std::ranges::any_of(generation.classified_uses, [&](const ResourceUse& use) {
      return std::ranges::any_of(outputs, [&](const OutputUse& output) { return OutputUseConflicts(use, output); });
    });
  }, blockers, ordered_queue_fence);
}

inline RecordedWork OutputWorkState(const OutputUse& output,
                                    const std::pair<uint64_t, uint64_t>& current_recording = {},
                                    std::vector<RecordingBlocker>* blockers = nullptr) {
  return OutputWorkState(std::span{&output, 1}, current_recording, blockers);
}

// The caller supplies the completion tracker fence of the actual queue that
// will submit the new write. CompleteSubmission published its Signal only
// after enqueuing it, so closed same-queue work needs no GPU wait.
inline bool OutputWriteOrdered(std::span<const OutputUse> outputs,
                               const std::pair<uint64_t, uint64_t>& current_recording,
                               ID3D12Fence* ordered_queue_fence,
                               std::vector<RecordingBlocker>* blockers = nullptr) {
  return OutputWorkState(outputs, current_recording, blockers, ordered_queue_fence) == RecordedWork::kComplete;
}

inline bool OutputWriteOrdered(const OutputUse& output,
                               const std::pair<uint64_t, uint64_t>& current_recording,
                               ID3D12Fence* ordered_queue_fence,
                               std::vector<RecordingBlocker>* blockers = nullptr) {
  return OutputWriteOrdered(std::span{&output, 1}, current_recording, ordered_queue_fence, blockers);
}

// The completion proofs of the submissions that carried `use`, for a consumer
// that must order its OWN GPU work after them on another queue (rc11: the
// Present hook point reads guides a game list copied - present_path.hpp - and
// the game may evaluate DLSS on a queue other than the one it presents on).
//   kComplete    - no live generation carries `use`: it was never tracked,
//                  or its generation closed with every submission complete
//                  (pruned);
//   kTokens      - `tokens` holds every submission's (fence, value), each
//                  with its Signal already enqueued behind the submission
//                  (CompleteSubmission runs after it), so a queue Wait on
//                  them never waits for a Signal nobody will enqueue;
//   kUnsubmitted - a recording that carries it has no completed submission
//                  reservation (still recording, parked inside a submit, or
//                  submitted without a proof): nothing can be ordered after
//                  it yet.
//   kRetiredOnce - the specified recording carried this use and its single
//                  submission completed healthily before being pruned.
enum class UseSubmission : uint8_t { kComplete, kTokens, kUnsubmitted, kRetiredOnce };
inline UseSubmission UseSubmissionTokens(
    const void* use, std::vector<std::pair<FenceRef, uint64_t>>* tokens,
    const RecordingStatus* recording = nullptr, bool require_native_forward = false) {
  tokens->clear();
  std::lock_guard<std::mutex> lock(tracker_mutex);
  const auto no_live_use = [recording, use, require_native_forward] {
    if (recording != nullptr && recording->completed_healthy && recording->completed_submission_count == 1
        && (!require_native_forward || recording->completed_native_forward)
        && std::ranges::find(recording->completed_uses, use) != recording->completed_uses.end()) {
      return UseSubmission::kRetiredOnce;
    }
    return UseSubmission::kComplete;
  };
  if (live_uses.find(use) == live_uses.end()) return no_live_use();
  for (const auto& [key, state] : tracked_lists) {
    for (const auto& [id, generation] : state.generations) {
      bool carries = false;
      for (const void* tracked : generation.uses) carries |= tracked == use;
      if (!carries) continue;
      if (require_native_forward && (recording == nullptr || key != recording->list || id != recording->generation)) {
        return UseSubmission::kUnsubmitted;
      }
      if (generation.unreserved_submissions != 0) return UseSubmission::kUnsubmitted;
      if (generation.submissions.empty()) return UseSubmission::kUnsubmitted;
      for (const GenerationSubmission& submission : generation.submissions) {
        if (!submission.CanSupplyContents() || (require_native_forward && !submission.healthy_native_forward)) {
          return UseSubmission::kUnsubmitted;
        }
        tokens->emplace_back(submission.fence, submission.value);
      }
    }
  }
  return (tokens->empty() ? no_live_use() : UseSubmission::kTokens);
}

// Telemetry snapshot of the bookkeeping itself (never a lifetime decision):
// a generation count that only grows means some list's recordings are never
// closed (no Reset observed) and everything they used is retained.
struct TrackerStats {
  size_t lists = 0;
  size_t generations = 0;
  size_t open_generations = 0;
  size_t unprovable_submissions = 0;
  size_t live_uses = 0;
  // Lists that could not store an identity (see ListIdentity).  Above zero
  // means some list is keyed by pointer again and its submissions may go
  // unmatched, so the number is reported next to the counts it explains.
  uint64_t identity_fallbacks = 0;
};

inline TrackerStats Snapshot() {
  std::lock_guard<std::mutex> lock(tracker_mutex);
  TrackerStats stats;
  stats.lists = tracked_lists.size();
  stats.live_uses = live_uses.size();
  stats.identity_fallbacks =
      list_identity_fallbacks.load(std::memory_order_relaxed);
  for (const auto& [list, state] : tracked_lists) {
    stats.generations += state.generations.size();
    for (const auto& [id, generation] : state.generations) {
      if (generation.open) ++stats.open_generations;
      stats.unprovable_submissions += generation.unreserved_submissions;
      for (const GenerationSubmission& submission : generation.submissions) {
        if (!submission.pending && (submission.fence.empty() || submission.value == 0)) {
          ++stats.unprovable_submissions;
        }
      }
    }
  }
  return stats;
}

// Teardown / device-generation boundary: forget all bookkeeping. Call only
// when the corresponding resources are being released anyway. Clears the
// sticky arming too: the rebuilt device generation starts GPU-inert again.
inline void ResetAll() {
  std::lock_guard<std::mutex> lock(tracker_mutex);
  tracked_lists.clear();
  identity_by_pointer.clear();
  live_uses.clear();
  generations_outstanding.store(0, std::memory_order_relaxed);
  ever_tracked_uses.store(false, std::memory_order_release);
  issued_gpu_dependencies.store(false, std::memory_order_release);
}

}  // namespace renodx::addons::dlss5::submission
