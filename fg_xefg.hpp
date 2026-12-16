/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <windows.h>
#include <psapi.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <intrin.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <exception>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <optional>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "../../utils/directx.hpp"

#include "detour_guard.hpp"
#include "fg_frame.hpp"
#include "fg_input.hpp"
#include "output_framerate.hpp"
#include "submission_tracker.hpp"
#include "temporal_dxgi_native.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "nr_edit_fg_observation.hpp"
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
#include "nr_fg_output_probe.hpp"
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
#include "nr_xefg_present_probe.hpp"
#endif

namespace renodx::addons::dlss5::fg::xefg {

struct PresentSubmissionFact {
  const char* reason = "unobserved";
  std::pair<uint64_t, uint64_t> recording;
  uintptr_t queue = 0;
  uintptr_t fence = 0;
  uint64_t fence_value = 0;
  uint64_t completed_value = 0;
  bool signaled = false;
};
using OrdinarySubmissionFact = PresentSubmissionFact;
using PrepareRuntime = void (*)(ID3D12Device*) noexcept;

struct OrdinaryPresentAttempt {
  uintptr_t owner = 0;
  uint64_t serial = 0;
  explicit operator bool() const { return owner != 0 && serial != 0; }
  bool operator==(const OrdinaryPresentAttempt&) const = default;
};

enum class OrdinaryPresentClaim : uint8_t { NO_MATCH, COVERED, CONFLICT };

struct OrdinaryPresentAccess {
  uintptr_t swapchain = 0;
  uintptr_t backbuffer = 0;
  output_framerate::OutputIdentity output;
  uintptr_t context = 0;
  uintptr_t owner = 0;
  uint64_t epoch = 0;
  uint64_t declaration = 0;
  uint64_t call = 0;
  bool allowed = false;
  bool requires_off_turn = false;
  uint64_t game_input_generation = 0;
  bool operator==(const OrdinaryPresentAccess&) const = default;
};

struct OrdinaryOffPresent {
  OrdinaryPresentAccess access;
  output_framerate::OutputIdentity physical_output;
  ID3D12CommandQueue* queue = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  const char* input_rejection = "off_backbuffer_unavailable";
};

// Values only: the ordinary owner retains and retires its own GPU operands.
// SDK epochs describe the original recording, never a new color version.
struct OrdinaryPresentReceipt {
  OrdinaryPresentAttempt attempt;
  output_framerate::OutputIdentity output;
  uintptr_t swapchain = 0;
  uintptr_t backbuffer = 0;
  uint32_t subresource = 0;
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uintptr_t context = 0;
  uint64_t epoch = 0;
  uint64_t call = 0;
  uint64_t first_execute = 0;
  submission::SubmissionProofState first_state = submission::SubmissionProofState::kUnsubmitted;
  uintptr_t first_fence = 0;
  uint64_t first_value = 0;
  uint64_t first_completed_value = 0;
  bool executed = false;
  bool output_ready = false;
  bool group_complete = false;
  bool proofs_healthy = false;
  bool proofs_complete = false;
  bool game_reset_observed = false;
  OrdinarySubmissionFact submission;
};

using ClaimOrdinaryPresent = OrdinaryPresentClaim (*)(const FrameInput&) noexcept;
using ClaimOrdinaryOffPresent = void (*)(const OrdinaryOffPresent&, OrdinaryPresentAttempt) noexcept;
using FinishOrdinaryPresent = void (*)(const OrdinaryPresentReceipt&, const FrameInput&, uint64_t, HRESULT) noexcept;
using InvalidateOrdinaryPresent = void (*)(uintptr_t) noexcept;
using FindOrdinaryPresentAttempt = OrdinaryPresentAttempt (*)(uintptr_t, uintptr_t) noexcept;
using EndOrdinaryPresent = void (*)(OrdinaryPresentAttempt, HRESULT) noexcept;

struct SourceTemporalIdentity {
  uintptr_t owner = 0, context = 0;
  uint64_t source_generation = 0, context_epoch = 0;

  explicit operator bool() const { return owner != 0 && context != 0 && source_generation != 0; }
  bool operator==(const SourceTemporalIdentity&) const = default;
};

// Borrowed only for the outer application's Present. The SDK still owns the
// physical output; a feed cannot create a second presenter for this identity.
struct SourceTemporalAccess {
  IDXGISwapChain* swapchain = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  output_framerate::OutputIdentity output;
  uintptr_t source_owner = 0;
  uint64_t source_generation = 0;
  uintptr_t context = 0;
  uint64_t epoch = 0;
  uintptr_t backbuffer = 0;
  uint64_t attempt = 0;
  bool native_guides = false;

  bool SameSdkGeneration(const SourceTemporalAccess& current) const {
    return Identity() == current.Identity() && output == current.output && queue == current.queue;
  }

  SourceTemporalIdentity Identity() const {
    return {.owner = source_owner, .context = context, .source_generation = source_generation, .context_epoch = epoch};
  }
};
struct ExternalSourceFrame {
  output_framerate::OutputIdentity application_output;
  output_framerate::OutputIdentity application_registration;
  uintptr_t backbuffer = 0;
  uint64_t application_sequence = 0;
  SourceTemporalIdentity sdk;
  output_framerate::OutputIdentity sdk_output;
  ID3D12CommandQueue* queue = nullptr;
  bool consumed = false;

  bool Matches(const SourceTemporalAccess& access,
               const output_framerate::OutputIdentity& expected_output, uint64_t sequence) const {
    return sdk && application_registration && application_output == expected_output && application_sequence == sequence
        && backbuffer != 0 && backbuffer == access.backbuffer && sdk == access.Identity()
        && sdk_output == access.output && queue == access.queue;
  }
  bool Consume() noexcept {
    if (consumed) return false;
    consumed = true;
    return true;
  }

  bool operator==(const ExternalSourceFrame&) const = default;
};
using SourceTemporalFeed = bool (*)(const SourceTemporalAccess&, UINT,
                                    const DXGI_PRESENT_PARAMETERS*) noexcept;
using SourceTemporalReady = bool (*)(const SourceTemporalAccess&) noexcept;
using RetireSourceTemporalFeed = void (*)(uintptr_t) noexcept;
using FinishSourceTemporalFeed = void (*)(const SourceTemporalAccess&, HRESULT) noexcept;
struct SourceTemporalCallbacks {
  SourceTemporalFeed feed = nullptr;
  SourceTemporalReady ready = nullptr;
  RetireSourceTemporalFeed retire = nullptr;
  FinishSourceTemporalFeed finish = nullptr;
};

struct BridgeSourceIdentity {
  uintptr_t device11 = 0;
  uintptr_t handle = 0;
  uint64_t generation = 0;
  uintptr_t device12 = 0;
  bool operator==(const BridgeSourceIdentity&) const = default;
};
#if defined(NR_NEXUS_DEV_CONTROL)
enum class BridgeEventKind : uint8_t { ENABLE_BEGIN, ENABLE_END, LINK_REVOKED, LINK_OBSERVED };
enum class BridgePresentMethod : uint8_t { UNOBSERVED, PRESENT, PRESENT1 };
struct BridgeSourceEntry {
  BridgePresentMethod method = BridgePresentMethod::UNOBSERVED;
  uintptr_t return_address = 0;
  uint32_t thread_id = 0;
  uint32_t proxy_entry_depth = 0;
  uint32_t interval = 0;
  uint32_t flags = 0;
};
struct BridgeEvent {
  BridgeEventKind kind = BridgeEventKind::ENABLE_BEGIN;
  uint64_t sequence = 0;
  int64_t observed_ns = 0;
  // Next-statement sample after the real SDK call, not an exact function-body boundary.
  // ENABLE_END's observed_ns is the later receipt commit.
  int64_t sdk_return_ns = 0;
  uint32_t thread_id = 0;
  uintptr_t context_identity = 0;
  uint64_t declaration = 0;
  uint64_t epoch = 0;
  uint64_t link_generation = 0;
  // ENABLE_BEGIN keeps the initial attempt snapshot, captured before its source observer.
  // ENABLE_END keeps the link state after receipt commit.
  uintptr_t source_swapchain = 0;
  uint64_t source_swapchain_generation = 0;
  // SDK events keep the source sampled before the call; link events keep the affected link's source.
  BridgeSourceIdentity source;
  const char* reason = "unobserved";
  uint32_t enabled_request = 0;
  int32_t sdk_status = 0;
  bool off_observed = false;
  BridgeSourceEntry source_entry;
};
struct BridgeEventSnapshot {
  std::array<BridgeEvent, 32> events{};
  uint32_t count = 0;
  uint64_t last_sequence = 0;
  uint64_t overwritten = 0;
};
struct EnabledContextMetadata {
  bool available = false;
  const char* reason = "unobserved";
  uintptr_t context_identity = 0;
  uint64_t epoch = 0;
  uint64_t generation = 0;
};
#endif
enum class BridgeSnapshotState : uint8_t { UNOBSERVED, RUNTIME_BUSY, SHUTTING_DOWN, LOCKED };
struct BridgeSourceObservation {
  BridgeSourceIdentity identity;
  uintptr_t queried_device11 = 0;
  BridgeSnapshotState state = BridgeSnapshotState::UNOBSERVED;
  uint32_t candidates = 0;
  uint32_t matches = 0;
  uintptr_t queried_device12 = 0;
  bool operator==(const BridgeSourceObservation&) const = default;
};
using BridgeSourceObserver = BridgeSourceObservation (*)(uintptr_t device11) noexcept;
inline const char* BridgeSourceReason(const BridgeSourceObservation& observation) noexcept {
  switch (observation.state) {
    case BridgeSnapshotState::UNOBSERVED: return "unobserved";
    case BridgeSnapshotState::RUNTIME_BUSY: return "runtime_busy";
    case BridgeSnapshotState::SHUTTING_DOWN: return "shutting_down";
    case BridgeSnapshotState::LOCKED: break;
  }
  if (observation.candidates == 0) return "no_live_source";
  const bool device_matches = (observation.queried_device12 != 0
      ? observation.queried_device11 == 0 && observation.identity.device11 == 0
          && observation.identity.device12 == observation.queried_device12
      : observation.identity.device12 == 0 && observation.identity.device11 == observation.queried_device11);
  if (observation.matches == 0 || !device_matches) return "device_mismatch";
  if (observation.matches != 1 || observation.identity.handle == 0 || observation.identity.generation == 0) return "ambiguous";
  return "matched";
}
struct BridgeDeviceObservation {
  bool object_present = false;
  bool swapchain_unwrapped = false;
  HRESULT swapchain_result = E_PENDING;
  HRESULT device11_result = E_PENDING;
  HRESULT device12_result = E_PENDING;
  // Prefer GetDevice11's returned object; use GetDevice12 when it is absent.
  uintptr_t returned_device_identity = 0;
  HRESULT device11_interface_result = E_PENDING;
  HRESULT device12_interface_result = E_PENDING;
  uintptr_t device11_interface_identity = 0;
  uintptr_t device12_interface_identity = 0;
  uint32_t returned_device_request = 0;
  bool operator==(const BridgeDeviceObservation&) const = default;
};
struct BridgeOffEvidence {
  bool available = false;
  const char* reason = "unobserved";
  uintptr_t context = 0;
  uintptr_t proxy = 0;
  uintptr_t application_device11 = 0;
  uintptr_t proxy_device11 = 0;
  uint64_t declaration = 0;
  uint64_t epoch = 0;
  uint64_t write_epoch = 0;
  BridgeSourceIdentity source;
  BridgeSourceObservation before;
  BridgeSourceObservation after;
  const char* init_kind = "unobserved";
  BridgeDeviceObservation application;
  BridgeDeviceObservation proxy_device;
  const char* source_link_reason = "source_swapchain_unobserved";
  uintptr_t source_swapchain = 0;
  uint64_t source_swapchain_generation = 0;
  uint64_t source_link_generation = 0;
  bool uses_source_link = false;
  uintptr_t context_identity = 0;
  uint32_t source_present_thread_id = 0;
  uint32_t source_present_proxy_entry_depth = 0;
  output_framerate::OutputIdentity output_identity;
  bool MatchesOutput(const output_framerate::Snapshot& output) const {
    return available && context_identity != 0 && output.available && output.fg_off
        && output.source == output_framerate::Source::XEFG_STATUS && output.identity == context_identity
        && output_identity && output.output == output_identity;
  }
  bool operator==(const BridgeOffEvidence&) const = default;
};

// Public x64 XeSS-FG ABI, fixed Intel 8fe81bdb/de0fb9c1 headers. No SDK
// object layout is inspected. BACKBUFFER tags describe a region only.
namespace abi {
struct Extent { uint32_t x; uint32_t y; };
struct Resource {
  int32_t type;
  int32_t validity;
  Extent base;
  Extent size;
  ID3D12Resource* resource;
  D3D12_RESOURCE_STATES state;
};
struct Constants {
  float view[16];
  float projection[16];
  float jitter_x;
  float jitter_y;
  float motion_scale_x;
  float motion_scale_y;
  uint32_t reset;
  float frame_time_ms;
};
struct Init {
  IDXGISwapChain* application_swapchain;
  uint32_t flags;
  uint32_t max_interpolated;
  uint32_t creation_mask;
  uint32_t visible_mask;
  ID3D12Heap* buffer_heap;
  uint64_t buffer_offset;
  ID3D12Heap* texture_heap;
  uint64_t texture_offset;
  ID3D12PipelineLibrary* library;
  int32_t ui_mode;
};
struct PresentStatus {
  uint32_t frames_presented;
  int32_t frame_gen_result;
  uint32_t enabled;
};
static_assert(sizeof(Resource) == 40 && offsetof(Resource, resource) == 24);
static_assert(sizeof(Constants) == 152 && offsetof(Constants, reset) == 144);
static_assert(sizeof(Init) == 72 && offsetof(Init, ui_mode) == 64);
}  // namespace abi

// Game XeSS-FG and the output backend are separate SDK contexts. Hooked
// exports belong only to game images, never to reserved standalone images.
struct GameInput {
  void (*tag)(void*, ID3D12CommandList*, uint32_t, const abi::Resource&, uint32_t);
  void (*constants)(void*, uint32_t, const abi::Constants&, uint32_t);
  void (*present)(void*, uint32_t);
};
inline std::atomic<const GameInput*> game_input = nullptr;

#if defined(NR_NEXUS_DEV_CONTROL)
struct GameInputTrace {
  std::atomic_uint64_t enables{}, frontend{}, context{}, generation{}, tags{}, constants{}, presents{};
  std::atomic_uint32_t requested{}, forwarded{}, ordered{}, present_id{};
  std::atomic_int32_t enable_result{}, resource_result{}, constants_result{}, present_result{};
};
inline GameInputTrace input_trace;
#endif

namespace internal {
inline std::atomic<Retire> retire{nullptr};
inline std::atomic<PrepareRuntime> prepare_runtime{nullptr};
}  // namespace internal

// Call only after SDK/configuration locks are released. The owner may already
// hold runtime_mutex; maintenance neither enters NGX nor waits for its turn.
inline void ReconcileNrService(ID3D12Device* prepare_device = nullptr) noexcept {
  if (const auto callback = internal::retire.load(std::memory_order_acquire); callback != nullptr) {
    callback();
  }
  if (prepare_device != nullptr) {
    if (const auto prepare = internal::prepare_runtime.load(std::memory_order_acquire); prepare != nullptr) {
      prepare(prepare_device);
    }
  }
}

namespace internal {
using Microsoft::WRL::ComPtr;
inline constexpr int32_t kUiModeAuto = 0;
inline std::atomic<Service> service{nullptr};
inline std::atomic<ClaimOrdinaryPresent> claim_ordinary_present{nullptr};
inline std::atomic<ClaimOrdinaryOffPresent> claim_ordinary_off_present{nullptr};
inline std::atomic<FinishOrdinaryPresent> finish_ordinary_present{nullptr};
inline std::atomic<InvalidateOrdinaryPresent> invalidate_ordinary_present{nullptr};
inline std::atomic<FindOrdinaryPresentAttempt> find_ordinary_present_attempt{nullptr};
inline std::atomic<EndOrdinaryPresent> end_ordinary_present{nullptr};
inline std::atomic<EndOrdinaryPresent> observe_ordinary_result{nullptr};
inline std::atomic<PrepareCapture> prepare_capture{nullptr};
inline std::atomic<bool (*)() noexcept> requested{nullptr};
inline std::atomic_bool block_optional_hudless{false};
// Startup-only diagnostic switch. When false, XeFG SDK exports and its proxy
// Present hooks are left untouched so a host can isolate addon interception
// without detaching a live context.
inline std::atomic_bool sdk_detours_enabled{true};
inline std::atomic_bool stopped{false};
inline std::atomic_bool owns_stream{false};
inline std::atomic<BridgeSourceObserver> bridge_source_observer{nullptr};
inline std::atomic<BridgeSourceObserver> d3d12_source_observer{nullptr};
inline std::atomic<Result> result{Result::NOT_SERVED};
inline std::atomic<Result> display_result{Result::NOT_SERVED};
inline std::atomic_uint64_t submitted_frames{0};
inline void PublishResult(Result value) noexcept {
  display_result.store(value, std::memory_order_release);
  result.store(value, std::memory_order_release);
}
inline thread_local uint32_t proxy_depth = 0;
// SDK Present1 may call Present even when FG does not own the stream.
inline thread_local uint32_t proxy_entry_depth = 0;

struct Surface {
  ComPtr<ID3D12Resource> texture;
  ComPtr<ID3D12Fence> consumer_fence;
  uint64_t consumer_value = 0;
  bool reserved = true;
  bool unproven = false;
};
struct TaggedResource {
  abi::Resource data{};
  ComPtr<ID3D12Resource> resource;
  std::shared_ptr<Surface> copy;
  ComPtr<ID3D12Device> recording_device;
  ComPtr<ID3D12Device> native_recording_device;
};
struct Frame {
  std::array<TaggedResource, 4> resources;
  std::vector<std::shared_ptr<Surface>> captures;
  abi::Constants constants{};
  abi::Resource region{};
  bool has_constants = false;
  bool has_region = false;
  bool rejected = false;
  bool presenting = false;
};
// Resource identities rotate with the swapchain/capture pool. Log their values
// in samples, but only nullness changes consume the contract-change budget.
struct TraceResource {
  bool present = false;
  int32_t type = -1;
  int32_t validity = -1;
  abi::Extent base{};
  abi::Extent size{};
  uintptr_t resource = 0;
  uint32_t state = 0;
  bool operator==(const TraceResource& other) const {
    return present == other.present && type == other.type && validity == other.validity
        && base.x == other.base.x && base.y == other.base.y && size.x == other.size.x && size.y == other.size.y
        && (resource != 0) == (other.resource != 0) && state == other.state;
  }
};
struct TraceResourceCall {
  TraceResource original;
  TraceResource forwarded;
  bool replaced = false;
  bool sdk_called = false;
  int32_t status = 0;
  bool nr_requested = false;
  bool ui_composition = false;
  bool operator==(const TraceResourceCall&) const = default;
};
template <typename Sample>
struct ContractTrace {
  Sample last{};
  uint32_t last_id = 0;
  uint32_t frame_samples = 0;
  uint32_t change_samples = 0;
  bool seen = false;
  bool Observe(uint32_t id, const Sample& sample) {
    bool emit = false;
    if (frame_samples < 3 && (!seen || id != last_id)) {
      ++frame_samples;
      emit = true;
    } else if (seen && !(sample == last) && change_samples < 8) {
      ++change_samples;
      emit = true;
    }
    last = sample;
    last_id = id;
    seen = true;
    return emit;
  }
};
struct PresentHandoff {
  output_framerate::OutputIdentity output;
  uintptr_t context = 0;
  uintptr_t context_identity = 0;
  uint64_t epoch = 0;
  uint64_t application_frame = 0;
  uint64_t call = 0;
  uint64_t declaration = 0;
  uintptr_t backbuffer = 0;
  uintptr_t hudless = 0;
  int64_t sdk_return_ns = 0;
  uint32_t present_id = 0;
  const char* reason = "unobserved";
  Result service_result = Result::NOT_SERVED;
  HRESULT sdk_result = E_FAIL;
  int32_t status_result = 0;
  uint32_t status_enabled = 0;
  bool sdk_enabled_at_entry = false;
  bool has_present_id = false;
  bool has_guides = false;
  bool game_reset_edge = false;
  bool color_executed = false;
  bool ordinary_executed = false;
  bool owner_current_at_return = false;
  bool status_queried = false;
  bool status_current = false;
  bool sdk_result_available = false;
  PresentSubmissionFact service_submission;
  OrdinarySubmissionFact ordinary_submission;
  OrdinaryPresentClaim ordinary_claim = OrdinaryPresentClaim::NO_MATCH;
  OrdinaryPresentReceipt ordinary_receipt;
};

struct ReceiverLifetime {
  enum class Notice { ATTACHING, ATTACHED, UNAVAILABLE };

  // The notice state is guarded by state.mutex. COM release only sets the flag.
  Notice notice = Notice::ATTACHING;
  std::atomic_bool released{false};

  bool Released() const noexcept {
    return notice == Notice::ATTACHED && released.load(std::memory_order_acquire);
  }
};

class ReceiverLifetimeNotice final : public IUnknown {
 public:
  static inline constexpr GUID PRIVATE_DATA{0xa74cf85e, 0x7b34, 0x42eb, {0xa8, 0x99, 0xb8, 0xe1, 0x27, 0xb4, 0xe3, 0x8b}};

  explicit ReceiverLifetimeNotice(std::shared_ptr<ReceiverLifetime> lifetime) noexcept : lifetime_(std::move(lifetime)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (iid != __uuidof(IUnknown)) return E_NOINTERFACE;
    *output = static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references_;
    if (remaining == 0) {
      lifetime_->released.store(true, std::memory_order_release);
      delete this;
    }
    return remaining;
  }

 private:
  std::atomic_ulong references_{1};
  std::shared_ptr<ReceiverLifetime> lifetime_;
};

struct Context {
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Device> device;
  ComPtr<IUnknown> device_identity;
  ComPtr<ID3D12Device> proxy_recording_device;
  ComPtr<ID3D12Fence> fence;
  uintptr_t proxy_identity = 0;
  uintptr_t observed_receiver_identity = 0;
  HWND observed_receiver_window = nullptr;
  HWND game_input_window = nullptr;
  std::shared_ptr<ReceiverLifetime> observed_receiver_lifetime;
  bool receiver_waiting_release = false;
  // A lifecycle change invalidates entered reads. Within one lifecycle only
  // a verified receiver observation can supersede an older one.
  uint64_t receiver_lifecycle = 0;
  uint64_t completed_receiver_read = 0;
  bool receiver_changing = false;
  abi::Init init{};
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  std::map<uint32_t, std::shared_ptr<Frame>> frames;
  std::vector<std::shared_ptr<Surface>> surfaces;
  uint64_t epoch = 1;
  // One short wait for the same Provider transition on this SDK owner epoch.
  struct ProviderBridgeTailWait {
    uint64_t epoch = 0;
    HMODULE previous = nullptr;
    HMODULE next = nullptr;
    bool operator==(const ProviderBridgeTailWait&) const = default;
  } provider_bridge_tail_wait;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t fg_environment_generation = 0;
#endif
  uint64_t application_frame = 0;
  uint64_t last_submission_frame = 0;
  // State for this output and epoch, protected by the existing context lock.
  struct Status {
    std::optional<Result> outcome;
    uint64_t pending_call = 0;
    bool continuing_submission = false;
  } status;
  uint64_t next_fence = 0;
  uint32_t present_id = 0;
  uint32_t last_id = 0;
  bool fresh_id = false;
  bool last_id_known = false;
  uint32_t source_native_guide_id = 0;
  uint8_t source_native_guides = 0;
  bool enabled = false;
  ComPtr<IUnknown> bridge_application_device11;
  ComPtr<IUnknown> bridge_proxy_device11;
  const char* bridge_init_kind = "unobserved";
  BridgeDeviceObservation bridge_application_observation;
  BridgeDeviceObservation bridge_proxy_observation;
  bool bridge_context_ready = false;
  bool bridge_proxy_ready = false;
  bool bridge_off_observed = false;
  bool bridge_present_fg_on = false;
  bool bridge_enable_ambiguous = false;
  uint32_t bridge_enable_inflight = 0;
  uint64_t bridge_declaration = 0;
  uint64_t bridge_off_epoch = 0;
  uint64_t ordinary_off_epoch = 0;
  uint64_t ordinary_off_logged_epoch = 0;
  bool game_reset_high = false;
  uint64_t bridge_write_epoch = 0;
  output_framerate::OutputIdentity bridge_off_output;
  BridgeSourceIdentity bridge_off_source;
  BridgeSourceObservation bridge_before_observation;
  BridgeSourceObservation bridge_after_observation;
  const char* bridge_off_reason = "disable_unobserved";
  uintptr_t bridge_source_swapchain = 0;
  uint64_t bridge_source_generation = 0;
  BridgeSourceIdentity bridge_link_source;
  uint64_t bridge_link_generation = 0;
  const char* bridge_link_reason = "source_swapchain_unobserved";
  bool bridge_off_uses_source_link = false;
  uint64_t bridge_off_link_generation = 0;
  uint32_t requested_interpolated = 0;
  bool requested_interpolated_known = false;
  output_framerate::OutputIdentity output_identity;
  uintptr_t application_swapchain_identity = 0;
  bool opti_init_origin = false;
  uint64_t present_serial = 0;
  uint64_t color_serial = 0;
  uint64_t color_submitted_frame = 0;
  uint64_t color_submitted_epoch = 0;
  struct PresentColors {
    uintptr_t backbuffer = 0;
    uintptr_t hudless = 0;
    bool xefg_owned = false;
    bool ordinary_committed = false;
    OrdinarySubmissionFact ordinary_submission;
  };
  std::map<uint64_t, PresentColors> present_colors;
  std::array<uintptr_t, 16> backbuffers{};
  uint32_t handoff_frames_left = 0;
  PresentHandoff last_handoff_write;
  uint64_t status_ambiguous_through = 0;
  uint32_t presents_in_flight = 0;
  bool omit_optional_hudless = false;
  bool ui_composition = false;
  // Lifetime budgets: at most 3 tagged frame samples + 8 contract changes per
  // resource kind (slot 5 covers null/unknown tags), and 1 + 8 UI-state calls.
  std::array<ContractTrace<TraceResourceCall>, 6> resource_trace;
  ContractTrace<std::array<int64_t, 3>> ui_trace;
  int32_t (*get_status)(void*, abi::PresentStatus*) = nullptr;
  std::chrono::steady_clock::time_point interval_start = std::chrono::steady_clock::now();
  uint64_t interval_presents = 0;
  uint64_t interval_tagged_presents = 0;
  uint64_t interval_untagged_presents = 0;
  uint64_t interval_displayed = 0;
  uint64_t interval_submitted = 0;
  uint64_t interval_status_samples = 0;
  // Protected by state.mutex; bind role counts to a completed Present rather
  // than inferring executed work from its available input resources.
  uint64_t service_stats_serial = 0;
  uint32_t service_hudless_processes = 0;
  uint32_t service_backbuffer_processes = 0;
  bool service_composed = false;
  std::atomic_uint64_t interval_nr_frames{0};
  std::atomic_uint64_t interval_nr_processes{0};
  std::atomic_uint64_t interval_nr_evaluates{0};
  std::atomic_uint64_t interval_nr_hudless_processes{0};
  std::atomic_uint64_t interval_nr_backbuffer_processes{0};
  std::atomic_uint64_t interval_nr_two_color_frames{0};
  std::atomic_uint64_t interval_nr_composed_frames{0};
  std::atomic_uint64_t interval_hudless_blocked{0};
  std::atomic_uint64_t interval_hudless_sdk_calls{0};
  std::atomic_uint64_t interval_hudless_sdk_success{0};
  std::atomic_uint64_t interval_input_hudless{0};
  std::atomic_uint64_t interval_input_ui{0};
};
struct BridgeSourceSwapchain {
  uintptr_t owner = 0;
  uintptr_t identity = 0;
  ComPtr<IUnknown> device11;
  uint64_t generation = 0;
  bool hook_ready = false;
  IDXGISwapChain* stock_host = nullptr;  // Borrowed from this owner; never retained beyond its present.
  std::weak_ptr<Context> context;
  uintptr_t proxy = 0;
  const char* reason = "source_present_unobserved";
  ComPtr<IUnknown> device12;
  uint32_t source_present_thread_id = 0;
  uint32_t source_present_proxy_entry_depth = 0;
  std::weak_ptr<Context> temporal_context;
  uint64_t temporal_context_epoch = 0;
  uint64_t temporal_observed_attempt = 0;

  bool AcceptTemporalObservation(uint64_t attempt, bool still_current) {
    if (!still_current || attempt == 0 || attempt <= temporal_observed_attempt) return false;
    temporal_observed_attempt = attempt;
    return true;
  }
};
inline void LogDiagnostic(const char* message) noexcept;

// XeSS-FG retains a borrowed XeLL context until its own destruction. Some
// clients release the two in reverse order. Only defer a real, bound
// dependency, and call back into the SDK after dropping the state lock.
struct GameLatency {
  using Destroy = int32_t (*)(void*);
  void* handle = nullptr;
  Destroy destroy = nullptr;

  void Finish() const {
    if (destroy == nullptr) return;
    const auto result = destroy(handle);
    if (result != 0) {
      char reason[120];
      std::snprintf(reason, sizeof(reason), "XeFG: deferred XeLL destruction failed (%d)", result);
      LogDiagnostic(reason);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    else {
      LogDiagnostic("XeFG: released deferred XeLL context after its last frame generator");
    }
#endif
  }
};

struct LatencyBinding {
  void* generator = nullptr;
  GameLatency latency;
};

struct State {
  std::shared_mutex mutex;
  std::vector<LatencyBinding> latency_bindings;
  std::map<void*, std::shared_ptr<Context>> contexts;
  std::vector<std::shared_ptr<Context>> retired_contexts;
  std::map<uintptr_t, std::weak_ptr<ReceiverLifetime>> receiver_lifetimes;
  uint64_t bridge_declaration = 0;
  std::map<uintptr_t, std::shared_ptr<BridgeSourceSwapchain>> bridge_swapchains;
  uint64_t bridge_source_generation = 0;
  uint64_t bridge_link_generation = 0;
  SourceTemporalCallbacks temporal;
#if defined(NR_NEXUS_DEV_CONTROL)
  std::array<BridgeEvent, 32> bridge_events{};
  uint64_t bridge_event_sequence = 0;
  uint64_t fg_environment_generation = 0;
#endif
};
inline State state;
inline SourceTemporalCallbacks SourceCallbacks() {
  std::shared_lock lock(state.mutex);
  return state.temporal;
}
inline std::shared_mutex install_mutex;
struct StandaloneImages {
  std::wstring frame_generation, latency;
  HMODULE frame_generation_image = nullptr, latency_image = nullptr;
};
inline StandaloneImages standalone_images;
inline std::atomic<DWORD> module_bytes{0};

#if defined(NR_NEXUS_DEV_CONTROL)
// state.mutex is held by callers. No callbacks, allocation, or file I/O occur here.
inline void RecordBridgeEventLocked(BridgeEvent event) {
  event.sequence = ++state.bridge_event_sequence;
  event.observed_ns = output_framerate::NowNs();
  event.thread_id = GetCurrentThreadId();
  state.bridge_events[(event.sequence - 1) % state.bridge_events.size()] = event;
}
#endif

// state.mutex is held by callers. A host link never substitutes for a Disable
// receipt, and its failure must not invalidate the independent direct path.
inline void RevokeBridgeSourceLinkLocked(Context* context, const char* reason
#if defined(NR_NEXUS_DEV_CONTROL)
    , const BridgeSourceEntry& source_entry = {}
#endif
) {
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool had_link = context->bridge_source_swapchain != 0;
  // Revocation keeps the old identity, but its generation and Off state describe the committed revocation.
  BridgeEvent event{
      .kind = BridgeEventKind::LINK_REVOKED,
      .context_identity = reinterpret_cast<uintptr_t>(context),
      .declaration = context->bridge_declaration,
      .epoch = context->epoch,
      .source_swapchain = context->bridge_source_swapchain,
      .source_swapchain_generation = context->bridge_source_generation,
      .source = context->bridge_link_source,
      .reason = reason,
      .source_entry = source_entry};
#endif
  if (context->bridge_source_swapchain != 0) {
    context->bridge_link_generation = ++state.bridge_link_generation;
    output_framerate::ObserveXeFGOutputLink(context->output_identity, 0, 0);
  }
  context->bridge_source_swapchain = 0;
  context->bridge_source_generation = 0;
  context->bridge_link_source = {};
  context->bridge_link_reason = reason;
  if (context->bridge_off_uses_source_link) {
    context->bridge_off_observed = false;
    context->bridge_off_reason = reason;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (had_link) {
    event.link_generation = context->bridge_link_generation;
    event.off_observed = context->bridge_off_observed;
    RecordBridgeEventLocked(event);
  }
#endif
}

inline bool BridgeSourceLinkCurrentLocked(const Context& context) {
  const auto source = state.bridge_swapchains.find(context.bridge_source_swapchain);
  if (source == state.bridge_swapchains.end() || !source->second->hook_ready
      || source->second->generation != context.bridge_source_generation
      || source->second->context.lock().get() != &context || source->second->proxy != context.proxy_identity
      || context.bridge_link_source.handle == 0 || context.bridge_link_source.generation == 0) return false;
  if (context.bridge_link_source.device12 == 0) {
    return source->second->device12 == nullptr && source->second->device11 != nullptr
        && reinterpret_cast<uintptr_t>(source->second->device11.Get()) == context.bridge_link_source.device11;
  }
  if (context.bridge_link_source.device11 != 0 || source->second->device11 != nullptr
      || source->second->device12 == nullptr || source->second->device12.Get() != context.device_identity.Get()
      || reinterpret_cast<uintptr_t>(source->second->device12.Get()) != context.bridge_link_source.device12) return false;
  return std::count_if(state.bridge_swapchains.begin(), state.bridge_swapchains.end(), [&](const auto& entry) {
    const auto& [owner, registered] = entry;
    return registered->device12 == source->second->device12;
  }) == 1;
}

inline void ClearBridgeSourceObservationsLocked(Context* context, const char* reason) {
  RevokeBridgeSourceLinkLocked(context, reason);
  for (const auto& [owner, source] : state.bridge_swapchains) {
    if (source->context.lock().get() == context) {
      source->context.reset();
      source->proxy = 0;
      source->reason = reason;
    }
  }
}

inline bool Requested() noexcept {
  const auto policy = requested.load(std::memory_order_acquire);
  return !stopped.load(std::memory_order_acquire) && policy != nullptr && policy();
}

inline void LogDiagnostic(const char* message) noexcept {
#if defined(RESHADE_API_LIBRARY)
  ReShadeLogMessage(nullptr, static_cast<int>(reshade::log::level::info), message);
#else
  const auto module = reshade::internal::get_reshade_module_handle();
  if (module == nullptr) return;
  const auto function = reinterpret_cast<void (*)(void*, int, const char*)>(
      GetProcAddress(module, "ReShadeLogMessage"));
  if (function == nullptr) return;
  function(reshade::internal::get_current_module_handle(), static_cast<int>(reshade::log::level::info), message);
#endif
}

inline void LogHandoff(const char* event, const PresentHandoff& fact) noexcept {
  char message[2560];
  std::snprintf(message, sizeof(message),
      "DLSS5 XeFG present_handoff event=%s context=%llx context_identity=%llx output=%llx output_view=%llx output_generation=%llu "
      "epoch=%llu call=%llu declaration=%llu application_frame=%llu bb=%llx hudless=%llx subresource=0 "
      "sdk_enabled_at_entry=%u present_id=%u fresh_id=%u guides=%u game_reset_edge=%u reason=%s service_result=%u "
      "xefg_execute=%u ordinary_execute=%u fence_value=%llu sdk_return_ns=%lld sdk_hresult=0x%08x "
      "sdk_result_available=%u owner_current_at_return=%u status_queried=%u status_current=%u status_result=%d status_enabled=%u "
      "xefg[list=%llu generation=%llu queue=%llx fence=%llx completed=%llu signaled=%u] "
      "ordinary[reason=%s list=%llu generation=%llu queue=%llx fence=%llx value=%llu completed=%llu signaled=%u] "
      "ordinary_receipt[claim=%u owner=%llx attempt=%llu output=%llx output_view=%llx output_generation=%llu "
      "context=%llx epoch=%llu call=%llu subresource=%u region=%u,%u,%u,%u ready=%u group=%u "
      "first_execute=%llu first_state=%u first_fence=%llx first_value=%llu first_completed=%llu healthy=%u complete=%u]",
      event, static_cast<unsigned long long>(fact.context), static_cast<unsigned long long>(fact.context_identity),
      static_cast<unsigned long long>(fact.output.swapchain),
      static_cast<unsigned long long>(fact.output.view), static_cast<unsigned long long>(fact.output.generation),
      static_cast<unsigned long long>(fact.epoch), static_cast<unsigned long long>(fact.call),
      static_cast<unsigned long long>(fact.declaration), static_cast<unsigned long long>(fact.application_frame),
      static_cast<unsigned long long>(fact.backbuffer), static_cast<unsigned long long>(fact.hudless),
      static_cast<unsigned>(fact.sdk_enabled_at_entry), fact.present_id, static_cast<unsigned>(fact.has_present_id),
      static_cast<unsigned>(fact.has_guides), static_cast<unsigned>(fact.game_reset_edge), fact.reason,
      static_cast<unsigned>(fact.service_result),
      static_cast<unsigned>(fact.color_executed), static_cast<unsigned>(fact.ordinary_executed),
      static_cast<unsigned long long>(fact.service_submission.fence_value), static_cast<long long>(fact.sdk_return_ns),
      static_cast<unsigned>(fact.sdk_result), static_cast<unsigned>(fact.sdk_result_available),
      static_cast<unsigned>(fact.owner_current_at_return),
      static_cast<unsigned>(fact.status_queried), static_cast<unsigned>(fact.status_current),
      fact.status_result, fact.status_enabled,
      static_cast<unsigned long long>(fact.service_submission.recording.first),
      static_cast<unsigned long long>(fact.service_submission.recording.second),
      static_cast<unsigned long long>(fact.service_submission.queue), static_cast<unsigned long long>(fact.service_submission.fence),
      static_cast<unsigned long long>(fact.service_submission.completed_value),
      static_cast<unsigned>(fact.service_submission.signaled), fact.ordinary_submission.reason,
      static_cast<unsigned long long>(fact.ordinary_submission.recording.first),
      static_cast<unsigned long long>(fact.ordinary_submission.recording.second),
      static_cast<unsigned long long>(fact.ordinary_submission.queue), static_cast<unsigned long long>(fact.ordinary_submission.fence),
      static_cast<unsigned long long>(fact.ordinary_submission.fence_value),
      static_cast<unsigned long long>(fact.ordinary_submission.completed_value),
      static_cast<unsigned>(fact.ordinary_submission.signaled), static_cast<unsigned>(fact.ordinary_claim),
      static_cast<unsigned long long>(fact.ordinary_receipt.attempt.owner),
      static_cast<unsigned long long>(fact.ordinary_receipt.attempt.serial),
      static_cast<unsigned long long>(fact.ordinary_receipt.output.swapchain),
      static_cast<unsigned long long>(fact.ordinary_receipt.output.view),
      static_cast<unsigned long long>(fact.ordinary_receipt.output.generation),
      static_cast<unsigned long long>(fact.ordinary_receipt.context),
      static_cast<unsigned long long>(fact.ordinary_receipt.epoch),
      static_cast<unsigned long long>(fact.ordinary_receipt.call), fact.ordinary_receipt.subresource,
      fact.ordinary_receipt.x, fact.ordinary_receipt.y, fact.ordinary_receipt.width, fact.ordinary_receipt.height,
      static_cast<unsigned>(fact.ordinary_receipt.output_ready), static_cast<unsigned>(fact.ordinary_receipt.group_complete),
      static_cast<unsigned long long>(fact.ordinary_receipt.first_execute), static_cast<unsigned>(fact.ordinary_receipt.first_state),
      static_cast<unsigned long long>(fact.ordinary_receipt.first_fence),
      static_cast<unsigned long long>(fact.ordinary_receipt.first_value),
      static_cast<unsigned long long>(fact.ordinary_receipt.first_completed_value),
      static_cast<unsigned>(fact.ordinary_receipt.proofs_healthy), static_cast<unsigned>(fact.ordinary_receipt.proofs_complete));
  LogDiagnostic(message);
}

inline void TraceResourceContract(void* handle, ID3D12CommandList* list, uint32_t id,
                                  const abi::Resource* original, const abi::Resource* forwarded,
                                  bool sdk_called, int32_t status) {
  if (stopped.load(std::memory_order_acquire) || !sdk_detours_enabled.load(std::memory_order_acquire)) return;
  const auto snapshot = [](const abi::Resource* data) {
    if (data == nullptr) return TraceResource{};
    return TraceResource{.present = true, .type = data->type, .validity = data->validity,
        .base = data->base, .size = data->size, .resource = reinterpret_cast<uintptr_t>(data->resource),
        .state = static_cast<uint32_t>(data->state)};
  };
  TraceResourceCall sample{.original = snapshot(original), .forwarded = snapshot(forwarded),
      .replaced = sdk_called && original != forwarded, .sdk_called = sdk_called, .status = status,
      .nr_requested = Requested()};
  uint32_t frame_samples = 0;
  uint32_t change_samples = 0;
  int32_t ui_mode = 0;
  {
    std::unique_lock lock(state.mutex);
    const auto it = state.contexts.find(handle);
    if (it == state.contexts.end()) return;
    sample.ui_composition = it->second->ui_composition;
    ui_mode = it->second->init.ui_mode;
    const size_t slot = (original != nullptr && original->type >= 0 && original->type <= 4
        ? static_cast<size_t>(original->type) : 5);
    auto& trace = it->second->resource_trace[slot];
    if (!trace.Observe(id, sample)) return;
    frame_samples = trace.frame_samples;
    change_samples = trace.change_samples;
  }
  constexpr const char* names[]{"HUDLess", "Depth", "Motion", "UI", "BackbufferRegion", "NullOrUnknown"};
  const auto& raw = sample.original;
  const auto& actual = sample.forwarded;
  const auto* name = names[(raw.present && raw.type >= 0 && raw.type <= 4 ? raw.type : 5)];
  char sdk_status[24] = "not_called";
  if (sdk_called) std::snprintf(sdk_status, sizeof(sdk_status), "%d", status);
  char message[1024];
  std::snprintf(message, sizeof(message),
      "DLSS5 XeFG resource_contract context=%llx present_id=%u tag=%s list=%llx nr_requested=%u "
      "ui_mode=%d ui_composition=%u frame_sample=%u/3 change_sample=%u/8 "
      "original[present=%u type=%d validity=%d base=%u,%u size=%u,%u resource=%llx state=%u] "
      "forwarded[present=%u type=%d validity=%d base=%u,%u size=%u,%u resource=%llx state=%u] "
      "replaced=%u sdk_called=%u sdk_status=%s adapter_return=%d",
      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(handle)), id, name,
      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(list)), static_cast<unsigned>(sample.nr_requested),
      ui_mode, static_cast<unsigned>(sample.ui_composition), frame_samples, change_samples,
      static_cast<unsigned>(raw.present), raw.type, raw.validity, raw.base.x, raw.base.y, raw.size.x, raw.size.y,
      static_cast<unsigned long long>(raw.resource), raw.state,
      static_cast<unsigned>(actual.present), actual.type, actual.validity, actual.base.x, actual.base.y, actual.size.x, actual.size.y,
      static_cast<unsigned long long>(actual.resource), actual.state,
      static_cast<unsigned>(sample.replaced), static_cast<unsigned>(sdk_called), sdk_status, status);
  LogDiagnostic(message);
}

inline void RecordServiceStats(uintptr_t context_value, uint32_t process_calls,
                               uint32_t evaluates, uint32_t hudless_processes,
                               uint32_t backbuffer_processes, bool two_color,
                               bool composed) noexcept {
  auto* context = reinterpret_cast<Context*>(context_value);
  if (context == nullptr) return;
  std::unique_lock lock(state.mutex);
  ++context->service_stats_serial;
  context->service_hudless_processes = hudless_processes;
  context->service_backbuffer_processes = backbuffer_processes;
  context->service_composed = composed;
  context->interval_nr_frames.fetch_add(1, std::memory_order_relaxed);
  context->interval_nr_processes.fetch_add(process_calls, std::memory_order_relaxed);
  context->interval_nr_evaluates.fetch_add(evaluates, std::memory_order_relaxed);
  context->interval_nr_hudless_processes.fetch_add(hudless_processes, std::memory_order_relaxed);
  context->interval_nr_backbuffer_processes.fetch_add(backbuffer_processes, std::memory_order_relaxed);
  context->interval_nr_two_color_frames.fetch_add(two_color, std::memory_order_relaxed);
  context->interval_nr_composed_frames.fetch_add(composed, std::memory_order_relaxed);
}

inline void RefreshOwnership() {
  bool active = false;
  {
    std::shared_lock lock(state.mutex);
    for (const auto& [handle, context] : state.contexts) {
      active |= context->enabled && context->queue != nullptr && context->proxy_identity != 0;
    }
  }
  owns_stream.store(active, std::memory_order_release);
}

inline uintptr_t Identity(IUnknown* object) {
  ComPtr<IUnknown> identity;
  if (object == nullptr || FAILED(object->QueryInterface(IID_PPV_ARGS(&identity)))) return 0;
  return reinterpret_cast<uintptr_t>(identity.Get());
}

// Called only while the SDK callback still owns a valid swapchain argument.
inline ComPtr<IUnknown> BridgeDeviceIdentity(IUnknown* object, BridgeDeviceObservation* observation = nullptr) {
  if (observation != nullptr) {
    *observation = {.object_present = object != nullptr};
  }
  ComPtr<IDXGISwapChain> swapchain;
  ComPtr<IUnknown> device;
  if (object == nullptr) return {};
  const auto swapchain_result = object->QueryInterface(IID_PPV_ARGS(&swapchain));
  if (observation != nullptr) {
    observation->swapchain_result = swapchain_result;
  }
  if (FAILED(swapchain_result)) return {};
  auto* native_swapchain = swapchain.Get();
  if (renodx::utils::directx::NativeFromReShadeProxy(&native_swapchain)) {
    // Own the borrowed base before releasing the outer interface, then query
    // the known base's device rather than the wrapper's reported interface.
    swapchain = native_swapchain;
    if (observation != nullptr) {
      observation->swapchain_unwrapped = true;
    }
  }
  const auto device11_result = swapchain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(device.GetAddressOf()));
  if (observation == nullptr) {
    if (FAILED(device11_result) || device == nullptr) return {};
    ComPtr<ID3D11Device> device11_interface;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device11_interface))) || device11_interface == nullptr) return {};
    return ComPtr<IUnknown>(renodx::utils::directx::NativeIdentity(device11_interface.Get()));
  }
  observation->device11_result = device11_result;
  ComPtr<IUnknown> device12;
  observation->device12_result = swapchain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(device12.GetAddressOf()));
  if (SUCCEEDED(device11_result) && device != nullptr) {
    observation->returned_device_request = 11;
  } else if (SUCCEEDED(observation->device12_result) && device12 != nullptr) {
    observation->returned_device_request = 12;
    device = std::move(device12);
  } else {
    return {};
  }
  observation->returned_device_identity = Identity(device.Get());
  ComPtr<ID3D11Device> device11_interface;
  observation->device11_interface_result = device->QueryInterface(IID_PPV_ARGS(&device11_interface));
  if (SUCCEEDED(observation->device11_interface_result)) {
    observation->device11_interface_identity = Identity(device11_interface.Get());
  }
  ComPtr<ID3D12Device> device12_interface;
  observation->device12_interface_result = device->QueryInterface(IID_PPV_ARGS(&device12_interface));
  if (SUCCEEDED(observation->device12_interface_result)) {
    observation->device12_interface_identity = Identity(device12_interface.Get());
  }
  if (FAILED(observation->device11_interface_result) || device11_interface == nullptr
      || observation->returned_device_identity == 0
      || observation->device11_interface_identity != observation->returned_device_identity) return {};
  return ComPtr<IUnknown>(renodx::utils::directx::NativeIdentity(device11_interface.Get()));
}

inline bool BridgeDeviceCaptureReady(const BridgeDeviceObservation& observation, IUnknown* device11, bool allow_absent) {
  if (!observation.object_present) return allow_absent;
  if (FAILED(observation.swapchain_result) || observation.returned_device_identity == 0
      || (observation.returned_device_request != 11 && observation.returned_device_request != 12)) return false;
  if (SUCCEEDED(observation.device11_interface_result)) {
    return device11 != nullptr && observation.device11_interface_identity == observation.returned_device_identity;
  }
  return observation.device11_interface_result == E_NOINTERFACE && SUCCEEDED(observation.device12_interface_result)
      && observation.device12_interface_identity == observation.returned_device_identity;
}

inline ComPtr<IUnknown> D3D12SourceDeviceIdentity(IDXGISwapChain* swapchain) {
  if (swapchain == nullptr) return {};
  renodx::utils::directx::NativeFromReShadeProxy(&swapchain);
  ComPtr<ID3D12Device> device;
  if (FAILED(swapchain->GetDevice(IID_PPV_ARGS(&device)))) return {};
  return ComPtr<IUnknown>(renodx::utils::directx::NativeIdentity(device.Get()));
}

enum class ReceiverOperation { INITIALIZE, GET_SWAPCHAIN, DESTROY };

inline uint64_t InvalidateBridgeOff(void* handle, const char* reason, ReceiverOperation operation,
                                    std::optional<uint64_t>* receiver_read_lifecycle = nullptr) {
  std::unique_lock lock(state.mutex);
  if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
    auto& context = *it->second;
    context.bridge_off_observed = false;
    context.bridge_before_observation = {};
    context.bridge_after_observation = {};
    context.bridge_off_reason = reason;
    context.bridge_declaration = ++state.bridge_declaration;
    context.ordinary_off_epoch = 0;
    ClearBridgeSourceObservationsLocked(&context, reason);
    if (operation == ReceiverOperation::GET_SWAPCHAIN) {
      context.bridge_proxy_ready = false;
      if (receiver_read_lifecycle != nullptr && !context.receiver_changing) {
        *receiver_read_lifecycle = context.receiver_lifecycle;
      }
    } else {
      context.bridge_context_ready = false;
      context.receiver_lifecycle = context.bridge_declaration;
      context.completed_receiver_read = 0;
      context.receiver_changing = true;
      if (operation == ReceiverOperation::INITIALIZE) {
        context.observed_receiver_identity = 0;
        context.observed_receiver_window = nullptr;
        context.observed_receiver_lifetime.reset();
      }
    }
    return context.bridge_declaration;
  }
  return 0;
}

inline void FinishReceiverChange(void* handle, uint64_t declaration) {
  if (declaration == 0) return;
  std::unique_lock lock(state.mutex);
  if (const auto it = state.contexts.find(handle); it != state.contexts.end()
      && it->second->receiver_lifecycle == declaration) {
    it->second->receiver_changing = false;
  }
}

inline std::shared_ptr<Frame> GetFrame(Context* context, uint32_t id) {
  if (const auto it = context->frames.find(id); it != context->frames.end()) {
    return it->second->presenting ? nullptr : it->second;
  }
  // A caller may tag ahead. Keep the admission bounded without discarding a
  // frame whose SDK still holds one of our substituted resources.
  if (context->frames.size() >= 16) return nullptr;
  auto frame = std::make_shared<Frame>();
  context->frames.emplace(id, frame);
  return frame;
}

inline void ReleaseFrames(Context* context, std::map<uint32_t, std::shared_ptr<Frame>>* released_frames = nullptr) {
  output_framerate::ReleaseXeFGOutput(context->output_identity);
  context->output_identity = {};
  for (const auto& [id, frame] : context->frames) {
    for (const auto& resource : frame->resources) {
      if (resource.copy != nullptr) resource.copy->unproven = true;
    }
  }
  if (released_frames != nullptr) {
    released_frames->swap(context->frames);
  } else {
    context->frames.clear();
  }
  context->fresh_id = false;
  context->last_id_known = false;
  context->game_reset_high = false;
  context->last_submission_frame = 0;
  context->status = {};
  ++context->epoch;
  ++context->bridge_write_epoch;
#if defined(NR_NEXUS_DEV_CONTROL)
  edit_fg_observation::StopEnvironment(2, reinterpret_cast<uintptr_t>(context));
  context->fg_environment_generation = ++state.fg_environment_generation;
#if defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
  xefg_present_probe::Observe([&] {
    xefg_present_probe::UpdateContext(reinterpret_cast<uintptr_t>(context), context->epoch,
        context->fg_environment_generation);
  });
#endif
#if defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  fg_output_probe::UpdateXefg(reinterpret_cast<uintptr_t>(context), context->epoch,
      context->fg_environment_generation);
#endif
#endif
}

inline void RegisterOutput(Context* context) {
  if (output_framerate::IsCurrentOutput(context->output_identity)) return;
  const auto output = output_framerate::RegisterXeFGOutput(context->proxy_identity,
      reinterpret_cast<uintptr_t>(context->device_identity.Get()), reinterpret_cast<uintptr_t>(context),
      context->application_swapchain_identity);
  if (context->output_identity != output) {
    context->status = {};
    context->output_identity = output;
  }
  output_framerate::ObserveXeFGMetadata(context->output_identity, context->init.max_interpolated + 1,
      context->requested_interpolated_known ? context->requested_interpolated + 1 : 0);
  if (BridgeSourceLinkCurrentLocked(*context)) {
    const auto& source = *state.bridge_swapchains.at(context->bridge_source_swapchain);
    output_framerate::ObserveXeFGOutputLink(context->output_identity, source.owner, source.identity);
  }
}

inline std::shared_ptr<Surface> AcquireSurface(const std::shared_ptr<Context>& context,
                                              const D3D12_RESOURCE_DESC& description) {
  std::shared_ptr<Surface> surface;
  {
    std::unique_lock lock(state.mutex);
    for (const auto& candidate : context->surfaces) {
      if (candidate->reserved || candidate->unproven
          || !submission::ResourceReleasable(candidate->texture.Get())) continue;
      if (candidate->consumer_fence != nullptr
          && candidate->consumer_fence->GetCompletedValue() < candidate->consumer_value) continue;
      const auto have = candidate->texture->GetDesc();
      if (have.Width == description.Width && have.Height == description.Height
          && have.Format == description.Format) {
        surface = candidate;
        surface->reserved = true;
        break;
      }
    }
    if (surface == nullptr && context->surfaces.size() >= 64) return nullptr;
  }
  if (surface != nullptr) return surface;
  D3D12_RESOURCE_DESC copy = description;
  copy.Alignment = 0;
  copy.MipLevels = 1;
  copy.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  copy.Flags &= ~(D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
  D3D12_HEAP_PROPERTIES heap{};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  surface = std::make_shared<Surface>();
  if (FAILED(context->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &copy,
          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&surface->texture)))) return nullptr;
  surface->texture->SetName(L"DLSS5 FG tagged input");
  {
    std::unique_lock lock(state.mutex);
    context->surfaces.push_back(surface);
  }
  return surface;
}

// Several ONLY_NOW resources commonly come from one command-list generation.
// One queue wait on the highest value of a fence covers all lower values; an
// already completed value needs no queue mutation at all.
inline void CoalesceWaits(std::vector<std::pair<FenceRef, uint64_t>>* waits) {
  std::vector<std::pair<FenceRef, uint64_t>> unique;
  unique.reserve(waits->size());
  for (auto& [fence, value] : *waits) {
    if (fence.empty()) continue;
    auto found = std::find_if(unique.begin(), unique.end(),
        [&](const auto& candidate) { return candidate.first.fence == fence.fence; });
    if (found == unique.end()) {
      unique.emplace_back(std::move(fence), value);
    } else {
      found->second = std::max(found->second, value);
    }
  }
  waits->swap(unique);
}

inline bool OrderCopies(const std::shared_ptr<Frame>& frame, ID3D12CommandQueue* queue) {
  if (frame == nullptr) return true;
  std::vector<std::pair<FenceRef, uint64_t>> waits;
  std::vector<std::pair<FenceRef, uint64_t>> resource_waits;
  bool ordered = true;
  for (const auto& resource : frame->resources) {
    if (resource.copy == nullptr) continue;
    const auto resource_state = submission::UseSubmissionTokens(resource.resource.Get(), &resource_waits);
    if (resource_state == submission::UseSubmission::kUnsubmitted) {
      ordered = false;
    }
    waits.insert(waits.end(),
        std::make_move_iterator(resource_waits.begin()),
        std::make_move_iterator(resource_waits.end()));
  }
  CoalesceWaits(&waits);
  for (const auto& [fence, value] : waits) {
    const uint64_t completed = fence->GetCompletedValue();
    if (completed != UINT64_MAX && completed >= value) continue;
    if (FAILED(queue->Wait(fence.fence, value))) {
      ordered = false;
    }
  }
  return ordered;
}

inline bool InitCallerIsOpti(const void* address) noexcept {
  HMODULE image = nullptr;
  if (address == nullptr || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
          | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(address), &image)) return false;
  const auto version = FindResourceW(image, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16));
  if (version == nullptr) return false;
  const auto* text = static_cast<const wchar_t*>(LockResource(LoadResource(image, version)));
  const auto count = SizeofResource(image, version) / sizeof(wchar_t);
  constexpr wchar_t mark[] = L"OptiScaler";
  for (size_t i = 0; text != nullptr && i + std::size(mark) <= count; ++i) {
    if (std::memcmp(text + i, mark, sizeof(mark) - sizeof(wchar_t)) == 0) return true;
  }
  return false;
}

// InitFromSwapChain can release the application's swap chain and create
// another flip-model chain for the same HWND. Snapshot before the call:
// dereferencing the old pointer afterwards is invalid, and holding an
// extra chain reference prevents DXGI from creating its replacement.
struct ApplicationBinding {
  uintptr_t identity = 0;
  HWND window = nullptr;
  BridgeDeviceObservation observation;
  ComPtr<IUnknown> device11;
  ComPtr<ID3D12Device> device12;

  void Capture(IDXGISwapChain* chain) {
    if (!chain) return;
    identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(chain));
    device11 = BridgeDeviceIdentity(chain, &observation);
    DXGI_SWAP_CHAIN_DESC desc{};
    if (!device11 && SUCCEEDED(chain->GetDesc(&desc))) window = desc.OutputWindow;
    if (!device11) chain->GetDevice(IID_PPV_ARGS(&device12));
  }
};

inline void Initialize(void* handle, ID3D12CommandQueue* queue, const abi::Init* parameters,
                        HMODULE sdk_module = nullptr, const char* init_kind = "Init", bool opti_init_origin = false
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
                        , uint32_t probe_sdk_slot = UINT32_MAX
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
                        , uint64_t present_probe_serial = 0
#endif
                        , ApplicationBinding application = {}) {
  if (handle == nullptr || queue == nullptr || parameters == nullptr) return;
  auto context = std::make_shared<Context>();
  context->queue = queue;
  context->init = *parameters;
  context->init.application_swapchain = nullptr;
  context->game_input_window = application.window;
  context->application_swapchain_identity = application.identity;
  context->bridge_init_kind = init_kind;
  context->opti_init_origin = opti_init_origin;
  context->bridge_application_observation = application.observation;
  context->bridge_application_device11 = std::move(application.device11);
  context->omit_optional_hudless = block_optional_hudless.load(std::memory_order_acquire)
      && parameters->ui_mode == kUiModeAuto;
  if (sdk_module != nullptr) {
    context->get_status = reinterpret_cast<int32_t (*)(void*, abi::PresentStatus*)>(
        GetProcAddress(sdk_module, "xefgSwapChainGetLastPresentStatus"));
  }
  if (FAILED(queue->GetDevice(IID_PPV_ARGS(&context->device)))
      || FAILED(context->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&context->fence)))) return;
  auto* queue_device_native = context->device.Get();
  if (renodx::utils::directx::NativeFromReShadeProxy(&queue_device_native)) {
    context->proxy_recording_device = context->device;
  } else if (auto* native_device = application.device12.Get();
             native_device && renodx::utils::directx::NativeFromReShadeProxy(&native_device)
             && renodx::utils::directx::SameNativeObject(application.device12.Get(), context->device.Get())) {
    context->proxy_recording_device = std::move(application.device12);
  }
  context->device_identity = renodx::utils::directx::NativeIdentity(context->device.Get());
  std::unique_lock lock(state.mutex);
  context->bridge_context_ready = BridgeDeviceCaptureReady(
      context->bridge_application_observation, context->bridge_application_device11.Get(), true);
  context->bridge_declaration = ++state.bridge_declaration;
  context->receiver_lifecycle = context->bridge_declaration;
#if defined(NR_NEXUS_DEV_CONTROL)
  context->fg_environment_generation = ++state.fg_environment_generation;
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  const fg_output_probe::XefgReceipt probe_context{
      .sdk_slot = probe_sdk_slot, .module_base = reinterpret_cast<uintptr_t>(sdk_module),
      .sdk_context = reinterpret_cast<uintptr_t>(handle), .context_identity = reinterpret_cast<uintptr_t>(context.get()),
      .init_epoch = context->epoch, .init_generation = context->fg_environment_generation,
      .current_epoch = context->epoch, .current_generation = context->fg_environment_generation};
#endif
  if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
    output_framerate::ReleaseXeFGOutput(it->second->output_identity);
    state.retired_contexts.push_back(it->second);
  }
  state.contexts[handle] = context;
  if (sdk_module && !opti_init_origin && !context->bridge_application_device11) {
    input::route.Forget(input::Source::XESS_FG, reinterpret_cast<uintptr_t>(handle));
    input::Expose(input::Source::XESS_FG);
  }
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
  xefg_present_probe::Observe([&] {
    const auto& registered = state.contexts.at(handle);
    xefg_present_probe::ContextInitialized(present_probe_serial, reinterpret_cast<uintptr_t>(registered.get()),
        registered->epoch, registered->fg_environment_generation);
  });
#endif
  lock.unlock();
  ReconcileNrService(context->device.Get());
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  if (probe_sdk_slot < 2) {
    // The actual Init hook owns the opaque-handle lifecycle turn. This export
    // is resolved from that exact SDK slot, never from a library basename.
    fg_output_probe::ApplyXefg(probe_context, reinterpret_cast<fg_output_probe::EnableXefgDebug>(
        GetProcAddress(sdk_module, "xefgSwapChainEnableDebugFeature")));
  }
#endif
}

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using Resize1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT,
                                              const UINT*, IUnknown* const*);
using ColorFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE);
struct ProxySlot {
  std::array<void*, 5> real{};
  std::array<detour_guard::Record, 5> records;
  bool installed = false;
  bool complete = false;
};
inline std::array<ProxySlot, 4> proxies;

struct BridgeLinkVersion {
  uint64_t declaration = 0;
  uint64_t epoch = 0;
  uint64_t generation = 0;

  bool operator==(const BridgeLinkVersion&) const = default;
};

inline BridgeLinkVersion BridgeLinkVersionLocked(const Context& context) {
  return {.declaration = context.bridge_declaration, .epoch = context.epoch,
      .generation = context.bridge_link_generation};
}

inline bool UniqueProxyLocked(uintptr_t proxy) {
  return proxy != 0 && std::ranges::count_if(state.contexts, [&](const auto& entry) {
    const auto& [handle, context] = entry;
    return context->proxy_identity == proxy;
  }) == 1;
}

struct BridgeSourcePresentMapping {
  std::shared_ptr<BridgeSourceSwapchain> registration;
  BridgeSourceObservation before;
  std::shared_ptr<Context> context;
  void* context_handle = nullptr;
  uintptr_t proxy = 0;
  uint64_t declaration = 0;
  uint64_t epoch = 0;
  BridgeLinkVersion previous_link;
  const char* failure = nullptr;
  bool proxy_outer = false;
  bool unregistered_outer = false;
  uint32_t source_present_thread_id = 0;
  uint32_t source_present_proxy_entry_depth = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  BridgeSourceEntry source_entry;
#endif
};

// Both call directions commit only after their outer Present returns. All
// COM and source-observer calls finish before this state-only transaction.
inline void RecordSourcePresentMapping(const BridgeSourcePresentMapping& mapping, const BridgeSourceObservation& after) {
  const auto& registration = mapping.registration;
  if (registration == nullptr) return;
  const bool native12 = registration->device12 != nullptr;
  const auto expected = (native12 ? registration->device12.Get() : registration->device11.Get());
  const auto& before = mapping.before;
  const auto& context = mapping.context;
  const auto proxy = mapping.proxy;
  const char* reason = mapping.failure;
  if (reason == nullptr && (before.state == BridgeSnapshotState::RUNTIME_BUSY
      || after.state == BridgeSnapshotState::RUNTIME_BUSY)) {
    reason = "source_observer_busy";
  }
  if (reason == nullptr && (before.identity.handle == 0 || before.identity.generation == 0
      || (native12 ? before.identity.device11 != 0 || before.identity.device12 != reinterpret_cast<uintptr_t>(expected)
                   : before.identity.device12 != 0 || before.identity.device11 != reinterpret_cast<uintptr_t>(expected)))) {
    reason = "source_missing_before_present";
  }
  if (reason == nullptr && before.identity != after.identity) {
    reason = "source_changed_during_present";
  }
  if (reason == nullptr && native12 && registration->identity == proxy) {
    reason = "source_is_sdk_proxy";
  }
  std::unique_lock lock(state.mutex);
  const auto registered = state.bridge_swapchains.find(registration->owner);
  if (registered == state.bridge_swapchains.end() || registered->second != registration) return;
  if (mapping.source_present_thread_id != 0) {
    registration->source_present_thread_id = mapping.source_present_thread_id;
    registration->source_present_proxy_entry_depth = mapping.source_present_proxy_entry_depth;
  }
  if (reason == nullptr) {
    const auto active = state.contexts.find(mapping.context_handle);
    if (stopped.load() || !sdk_detours_enabled.load() || active == state.contexts.end() || active->second != context
        || !context->bridge_context_ready || !context->bridge_proxy_ready || context->proxy_identity != proxy) {
      reason = "context_changed_during_present";
    } else if (native12 && (context->device_identity.Get() != expected
        || context->bridge_application_device11 != nullptr || context->bridge_proxy_device11 != nullptr)) {
      reason = "source_device12_conflict";
    } else if (!native12 && context->bridge_application_device11 != nullptr
        && reinterpret_cast<uintptr_t>(context->bridge_application_device11.Get()) != before.identity.device11) {
      reason = "application_source_conflict";
    } else if (context->bridge_declaration != mapping.declaration || context->epoch != mapping.epoch) {
      // A concurrent Enable/Disable owns its new receipt. An old candidate
      // cannot refresh or revoke an independently proven, unchanged link.
      registration->reason = "present_declaration_changed";
      return;
    }
  }
  if (reason != nullptr) {
    const auto old = registration->context.lock();
    if (old != nullptr && BridgeLinkVersionLocked(*old) != mapping.previous_link) return;
    registration->reason = reason;
    if (std::strcmp(reason, "source_observer_busy") == 0) return;
    if (old != nullptr && old->bridge_source_swapchain == registration->owner
        && old->bridge_source_generation == registration->generation) {
      RevokeBridgeSourceLinkLocked(old.get(), reason
#if defined(NR_NEXUS_DEV_CONTROL)
          , mapping.source_entry
#endif
      );
    }
    registration->context.reset();
    registration->proxy = 0;
    return;
  }
  registration->context = context;
  registration->proxy = proxy;
  const char* observed_reason = "source_mapping_observed";
  if (mapping.proxy_outer) {
    observed_reason = (mapping.unregistered_outer ? "proxy_to_source_mapping_observed_unregistered_outer"
                                                : "proxy_to_source_mapping_observed");
  }
  registration->reason = observed_reason;
  uint32_t sources = 0;
  for (const auto& [owner, candidate] : state.bridge_swapchains) {
    if (native12 ? candidate->device12 == registration->device12
                 : candidate->context.lock() == context && candidate->proxy == proxy) {
      ++sources;
    }
  }
  if (sources != 1) {
    registration->reason = "multiple_source_swapchains";
    RevokeBridgeSourceLinkLocked(context.get(), "multiple_source_swapchains"
#if defined(NR_NEXUS_DEV_CONTROL)
        , mapping.source_entry
#endif
    );
    return;
  }
  if (context->bridge_source_swapchain != registration->owner
      || context->bridge_source_generation != registration->generation || context->bridge_link_source != before.identity) {
    RevokeBridgeSourceLinkLocked(context.get(), "source_mapping_changed"
#if defined(NR_NEXUS_DEV_CONTROL)
        , mapping.source_entry
#endif
    );
    context->bridge_source_swapchain = registration->owner;
    context->bridge_source_generation = registration->generation;
    context->bridge_link_source = before.identity;
    context->bridge_link_generation = ++state.bridge_link_generation;
#if defined(NR_NEXUS_DEV_CONTROL)
    RecordBridgeEventLocked({
        .kind = BridgeEventKind::LINK_OBSERVED,
        .context_identity = reinterpret_cast<uintptr_t>(context.get()),
        .declaration = context->bridge_declaration,
        .epoch = context->epoch,
        .link_generation = context->bridge_link_generation,
        .source_swapchain = context->bridge_source_swapchain,
        .source_swapchain_generation = context->bridge_source_generation,
        .source = context->bridge_link_source,
        .reason = observed_reason,
        .off_observed = context->bridge_off_observed,
        .source_entry = mapping.source_entry});
#endif
  }
  context->bridge_link_reason = observed_reason;
  output_framerate::ObserveXeFGOutputLink(context->output_identity, registration->owner, registration->identity);
}

struct D3D12ProxyPresentObservation {
  inline static thread_local D3D12ProxyPresentObservation* current = nullptr;
  D3D12ProxyPresentObservation* previous = current;
  BridgeSourcePresentMapping mapping;
  IUnknown* device = nullptr;  // The captured Context owns this device.
  uint32_t source_calls = 0;
  bool source_finished = false;
};

// The pointer is borrowed only while the original Present1 call is on the stack.
struct PresentUpdate {
  bool present1 = false;
  const DXGI_PRESENT_PARAMETERS* parameters = nullptr;

  bool Covers(UINT64 width, UINT height) const {
    if (!present1) return true;
    if (parameters == nullptr || parameters->pScrollRect != nullptr || parameters->pScrollOffset != nullptr) return false;
    if (parameters->DirtyRectsCount == 0) return true;
    if (parameters->DirtyRectsCount != 1 || parameters->pDirtyRects == nullptr) return false;
    const auto& rect = *parameters->pDirtyRects;
    return rect.left == 0 && rect.top == 0 && rect.right > 0 && rect.bottom > 0
        && static_cast<UINT>(rect.right) == width && static_cast<UINT>(rect.bottom) == height;
  }
};

inline bool FullSourceSize(IDXGISwapChain3* swapchain, UINT64 width, UINT height) {
  UINT source_width = 0;
  UINT source_height = 0;
  return swapchain != nullptr && SUCCEEDED(swapchain->GetSourceSize(&source_width, &source_height))
      && source_width == width && source_height == height;
}

inline ComPtr<ID3D12Resource> CurrentPresentColor(IDXGISwapChain3* swapchain) {
  ComPtr<ID3D12Resource> color;
  if (swapchain != nullptr) swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color));
  return color;
}

struct PresentFrame;
inline thread_local PresentFrame* ordinary_off_present = nullptr;

// A nested call can narrow an Off handoff to its own buffer and update.
struct OrdinaryOffTurnScope {
  PresentFrame* previous;
  explicit OrdinaryOffTurnScope(PresentFrame* frame) : previous(std::exchange(ordinary_off_present, frame)) {}
  OrdinaryOffTurnScope(IDXGISwapChain* swapchain, UINT flags, PresentUpdate update = {});
  ~OrdinaryOffTurnScope() { ordinary_off_present = previous; }
};

struct SourceTemporalSnapshot {
  SourceTemporalAccess access;
  ComPtr<ID3D12CommandQueue> queue;
  std::shared_ptr<Context> context;
};

inline SourceTemporalSnapshot FindSourceTemporal(uintptr_t owner,
    const output_framerate::OutputIdentity& output = {}, bool require_hook = true) {
  SourceTemporalSnapshot snapshot;
  std::shared_lock lock(state.mutex);
  for (const auto& [candidate_owner, source] : state.bridge_swapchains) {
    if ((owner != 0 && owner != candidate_owner) || (require_hook && !source->hook_ready)
        || source->device12 == nullptr) continue;

    for (const auto& [handle, candidate] : state.contexts) {
      const auto matches = [&candidate](const BridgeSourceSwapchain& registration) {
        return registration.device12 != nullptr && registration.device12.Get() == candidate->device_identity.Get()
            && (candidate->proxy_identity == registration.identity
                || candidate->application_swapchain_identity == registration.identity
                || (registration.temporal_context_epoch == candidate->epoch
                    && registration.temporal_context.lock() == candidate));
      };
      if (!matches(*source)
          || candidate->queue == nullptr || candidate->device_identity.Get() != source->device12.Get()
          || !candidate->output_identity || (output && candidate->output_identity != output)) continue;
      for (const auto& [other_owner, other] : state.bridge_swapchains) {
        if (other_owner != candidate_owner && matches(*other)) return {};
      }
      if (snapshot.context != nullptr) return {};
      snapshot.context = candidate;
      snapshot.queue = candidate->queue;
      snapshot.access = {.queue = snapshot.queue.Get(), .output = candidate->output_identity,
          .source_owner = candidate_owner, .source_generation = source->generation,
          .context = reinterpret_cast<uintptr_t>(handle), .epoch = candidate->epoch,
          .native_guides = candidate->source_native_guides == 3};
    }
  }
  return snapshot;
}


inline thread_local uintptr_t source_temporal_sdk_context = 0;
struct SourceTemporalSdkCall {
  uintptr_t previous = source_temporal_sdk_context;
  bool active = false;
  explicit SourceTemporalSdkCall(const SourceTemporalAccess& access) noexcept {
    try {
      const auto snapshot = FindSourceTemporal(access.source_owner);
      if (snapshot.context == nullptr || snapshot.access.context != access.context
          || snapshot.access.source_generation != access.source_generation
          || snapshot.access.output.swapchain != access.output.swapchain
          || snapshot.access.output.device != access.output.device || access.context == 0) return;
      source_temporal_sdk_context = access.context;
      active = true;
    } catch (...) {
    }
  }
  ~SourceTemporalSdkCall() {
    if (active) {
      source_temporal_sdk_context = previous;
    }
  }
  SourceTemporalSdkCall(const SourceTemporalSdkCall&) = delete;
  SourceTemporalSdkCall& operator=(const SourceTemporalSdkCall&) = delete;
};
inline bool PreserveSourceSdkCaller(void* handle, uint32_t enabled) noexcept {
  return enabled != 0 && source_temporal_sdk_context != 0
      && source_temporal_sdk_context == reinterpret_cast<uintptr_t>(handle);
}

// A registration owns its device, never the swapchain. The actual Present
// argument is borrowed only on this thread's call stack, including on unwind.
struct BridgeSourcePresent : BridgeSourcePresentMapping {
  inline static thread_local BridgeSourcePresent* current = nullptr;
  inline static std::atomic<uint64_t> next_temporal_attempt{1};
  BridgeSourcePresent* previous = current;
  BridgeSourcePresent* root = this;
  PresentUpdate update;
  uint64_t stock_host_turn = 0;
  IDXGISwapChain* borrowed_swapchain = nullptr;
  D3D12ProxyPresentObservation* outer_proxy = nullptr;
  uint32_t proxy_calls = 0;
  uint64_t temporal_attempt = 0;
  std::shared_ptr<Context> temporal_context;
  SourceTemporalAccess temporal_access;
  SourceTemporalCallbacks temporal_callbacks;
  bool temporal_feeding = false;
  bool proxy_completed = false;
  bool temporal_fed = false;
  bool test = false;
  bool finished = false;

  BridgeSourcePresent(IDXGISwapChain* swapchain, UINT flags
#if defined(NR_NEXUS_DEV_CONTROL)
      , const BridgeSourceEntry& entry = {}
#endif
  ) noexcept
      : borrowed_swapchain(swapchain), test((flags & DXGI_PRESENT_TEST) != 0) {
#if defined(NR_NEXUS_DEV_CONTROL)
    source_entry = entry;
#endif
    try {
      if (!stopped.load() && sdk_detours_enabled.load()) {
        const auto identity = Identity(swapchain);
        {
          std::shared_lock lock(state.mutex);
          for (const auto& [owner, candidate] : state.bridge_swapchains) {
            if (identity == 0 || candidate->identity != identity || !candidate->hook_ready) continue;
            if (registration != nullptr) {
              failure = "multiple_source_swapchains";
              break;
            }
            registration = candidate;
            if (const auto mapped = candidate->context.lock(); mapped != nullptr) {
              previous_link = BridgeLinkVersionLocked(*mapped);
            }
          }
        }
        if (registration != nullptr) {
          source_present_thread_id = GetCurrentThreadId();
          source_present_proxy_entry_depth = proxy_entry_depth;
        }
        if (previous != nullptr && !test && !previous->test) {
          if (registration != nullptr && previous->registration == registration) {
            root = previous->root;  // The same wrapper's Present1 can call Present.
          } else if (previous->registration != nullptr) {
            previous->root->failure = failure = "nested_source_swapchains";
          }
        }
        if (root == this && registration != nullptr && !test && failure == nullptr) {
          const bool native12 = registration->device12 != nullptr;
          if (native12) temporal_attempt = next_temporal_attempt.fetch_add(1, std::memory_order_relaxed);
          if (native12 && D3D12ProxyPresentObservation::current != nullptr) {
            outer_proxy = D3D12ProxyPresentObservation::current;
            if (++outer_proxy->source_calls != 1) {
              outer_proxy->mapping.failure = "multiple_source_presents";
            } else {
              outer_proxy->mapping.registration = registration;
              outer_proxy->mapping.source_present_thread_id = source_present_thread_id;
              outer_proxy->mapping.source_present_proxy_entry_depth = source_present_proxy_entry_depth;
#if defined(NR_NEXUS_DEV_CONTROL)
              outer_proxy->mapping.source_entry = source_entry;
#endif
            }
          }
          const auto device = (native12 ? D3D12SourceDeviceIdentity(swapchain) : BridgeDeviceIdentity(swapchain));
          const auto expected = (native12 ? registration->device12.Get() : registration->device11.Get());
          if (device.Get() != expected) {
            failure = "source_device_changed";
          }
          const auto observer = (native12 ? d3d12_source_observer.load(std::memory_order_acquire)
                                         : bridge_source_observer.load(std::memory_order_acquire));
          if (observer != nullptr) {
            before = observer(reinterpret_cast<uintptr_t>(expected));
          }
        }
      }
    } catch (...) {
      failure = "source_present_observation_failed";
    }
    current = this;
  }

  void FeedTemporal(UINT flags, const DXGI_PRESENT_PARAMETERS* parameters = nullptr) noexcept {
    const auto callbacks = SourceCallbacks();
    if (callbacks.feed == nullptr || callbacks.ready == nullptr || root != this || test || registration == nullptr
        || registration->device12 == nullptr || failure != nullptr) return;
    try {
      auto snapshot = FindSourceTemporal(registration->owner);
      snapshot.access.swapchain = borrowed_swapchain;
      if (snapshot.context == nullptr) return;
      if (snapshot.access.native_guides) {
        if (callbacks.retire != nullptr) {
          callbacks.retire(snapshot.access.source_owner);
        }
        return;
      }
      if (!callbacks.ready(snapshot.access)) return;
      ComPtr<IDXGISwapChain3> chain;
      ComPtr<ID3D12Resource> color;
      if (FAILED(borrowed_swapchain->QueryInterface(IID_PPV_ARGS(&chain)))
          || FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color)))) return;
      snapshot.access.backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get()));
      snapshot.access.attempt = temporal_attempt;
      temporal_access = snapshot.access;
      temporal_callbacks = callbacks;
      temporal_feeding = true;
      temporal_fed = callbacks.feed(temporal_access, flags, parameters);
      temporal_feeding = false;
    } catch (...) {
      temporal_feeding = false;
    }
  }

  void Finish(HRESULT status) noexcept {
    if (finished) return;
    finished = true;
    current = previous;
    if (root != this) {
      if (FAILED(status)) {
        root->failure = "source_present_failed";
      }
      return;
    }
    if (registration == nullptr || test) return;
    try {
      if (temporal_fed) {
        if (const auto finish = temporal_callbacks.finish; finish != nullptr) {
          finish(temporal_access, status);
        }
      }
      {
        std::unique_lock lock(state.mutex);
        if (registration->device12 != nullptr) {
          const auto current_source = state.bridge_swapchains.find(registration->owner);
          const auto current_context = state.contexts.find(context_handle);
          const bool source_current = current_source != state.bridge_swapchains.end() && current_source->second == registration;
          const bool context_current = context == nullptr || (current_context != state.contexts.end()
              && current_context->second == context && context->epoch == epoch);
          if (registration->AcceptTemporalObservation(temporal_attempt, source_current && context_current)) {
            registration->temporal_context.reset();
            registration->temporal_context_epoch = 0;
            if (status == S_OK && failure == nullptr && proxy_completed && proxy_calls == 1
                && context != nullptr && current_context != state.contexts.end() && current_context->second == context
                && context->epoch == epoch && context->proxy_identity == proxy
                && context->device_identity.Get() == registration->device12.Get() && context->output_identity) {
              registration->temporal_context = context;
              registration->temporal_context_epoch = epoch;
            }
            for (const auto& [handle, candidate] : state.contexts) {
              if (candidate->proxy_identity == registration->identity || candidate == temporal_context) {
                candidate->source_native_guides = 0;
              }
            }
          }
        }
      }
      BridgeSourceObservation after;
      const bool native12 = registration->device12 != nullptr;
      const auto expected = (native12 ? registration->device12.Get() : registration->device11.Get());
      const auto observer = (native12 ? d3d12_source_observer.load(std::memory_order_acquire)
                                     : bridge_source_observer.load(std::memory_order_acquire));
      if (observer != nullptr) {
        after = observer(reinterpret_cast<uintptr_t>(expected));
      }
      const char* reason = failure;
      if (FAILED(status)) {
        reason = (failure != nullptr ? failure : "source_present_failed");
      }
      const auto current_device = (native12 ? D3D12SourceDeviceIdentity(borrowed_swapchain)
                                            : BridgeDeviceIdentity(borrowed_swapchain));
      if (reason == nullptr && (Identity(borrowed_swapchain) != registration->identity
          || current_device.Get() != expected)) {
        reason = "source_device_changed";
      }
      if (outer_proxy != nullptr) {
        if (reason == nullptr && (before.state == BridgeSnapshotState::RUNTIME_BUSY
            || after.state == BridgeSnapshotState::RUNTIME_BUSY)) {
          reason = "source_observer_busy";
        }
        if (reason == nullptr && (before.identity != outer_proxy->mapping.before.identity
            || after.identity != before.identity)) {
          reason = "source_changed_during_present";
        }
        if (reason != nullptr && outer_proxy->mapping.failure == nullptr) {
          outer_proxy->mapping.failure = reason;
        }
        outer_proxy->source_finished = true;
        return;
      }
      if (reason == nullptr && (context == nullptr || proxy_calls != 1)) {
        reason = "nested_proxy_unobserved";
      }
      failure = reason;
      RecordSourcePresentMapping(*this, after);
    } catch (...) {
      // QueryBridgeOff must fail closed even if the observation bookkeeping
      // itself cannot finish; the caller's original Present result is preserved.
      stopped.store(true, std::memory_order_release);
    }
  }

  ~BridgeSourcePresent() {
    if (!finished) {
      failure = "source_present_exception";
      Finish(E_FAIL);
    }
  }
};

struct BridgeProxyPresent {
  BridgeSourcePresent* source = nullptr;
  std::shared_ptr<Context> context;
  void* handle = nullptr;
  uintptr_t proxy = 0;
  uint64_t declaration = 0;
  uint64_t epoch = 0;
  IDXGISwapChain* borrowed_swapchain = nullptr;
  D3D12ProxyPresentObservation reverse;
  bool reverse_active = false;
  bool finished = false;

  BridgeProxyPresent(IDXGISwapChain* swapchain, UINT flags) noexcept : borrowed_swapchain(swapchain) {
    auto* current = BridgeSourcePresent::current;
    if ((flags & DXGI_PRESENT_TEST) != 0 || (current != nullptr && current->test)) return;
    bool unregistered_outer = false;
    // Function detours also enter for other objects sharing the method. Only
    // a registered source can select the forward association path.
    while (current != nullptr && current->root->registration == nullptr) {
      unregistered_outer = true;
      current = current->previous;
    }
    if (current == nullptr && d3d12_source_observer.load(std::memory_order_acquire) == nullptr) return;
    if (current != nullptr) {
      source = current->root;
    }
    try {
      proxy = Identity(swapchain);
      if (source != nullptr) {
        ++source->proxy_calls;
      }
      {
        std::shared_lock lock(state.mutex);
        for (const auto& [candidate_handle, candidate] : state.contexts) {
          if (proxy == 0 || candidate->proxy_identity != proxy) continue;
          if (source != nullptr && source->registration != nullptr && source->registration->device12 != nullptr
              && candidate->device_identity.Get() == source->registration->device12.Get()) {
            source->temporal_context = candidate;
          }
          if (context != nullptr || !candidate->bridge_context_ready || !candidate->bridge_proxy_ready) {
            if (source != nullptr) {
              source->failure = "proxy_context_ambiguous_or_unready";
            }
            return;
          }
          context = candidate;
          handle = candidate_handle;
          declaration = context->bridge_declaration;
          epoch = context->epoch;
        }
        if (source == nullptr && context != nullptr && context->bridge_application_device11 == nullptr
            && context->bridge_proxy_device11 == nullptr) {
          reverse.device = context->device_identity.Get();
          if (const auto old = state.bridge_swapchains.find(context->bridge_source_swapchain);
              old != state.bridge_swapchains.end()) {
            reverse.mapping.registration = old->second;
            reverse.mapping.previous_link = BridgeLinkVersionLocked(*context);
          }
        }
      }
      if (source != nullptr) {
        if (context == nullptr) {
          source->failure = "proxy_context_unobserved";
        }
      } else if (reverse.device != nullptr) {
        if (reverse.previous != nullptr) {
          reverse.previous->mapping.failure = "multiple_proxy_presents";
          return;
        }
        reverse.mapping.context = context;
        reverse.mapping.context_handle = handle;
        reverse.mapping.proxy = proxy;
        reverse.mapping.declaration = declaration;
        reverse.mapping.epoch = epoch;
        reverse.mapping.proxy_outer = true;
        reverse.mapping.unregistered_outer = unregistered_outer;
        const auto observer = d3d12_source_observer.load(std::memory_order_acquire);
        if (observer != nullptr) {
          reverse.mapping.before = observer(reinterpret_cast<uintptr_t>(reverse.device));
        }
        D3D12ProxyPresentObservation::current = &reverse;
        reverse_active = true;
      }
    } catch (...) {
      if (source != nullptr) {
        source->failure = "proxy_present_observation_failed";
      }
    }
  }

  void Finish(HRESULT status) noexcept {
    finished = true;
    if (reverse_active) {
      D3D12ProxyPresentObservation::current = reverse.previous;
      reverse_active = false;
      try {
        if (FAILED(status) && reverse.mapping.failure == nullptr) {
          reverse.mapping.failure = "proxy_present_failed";
        }
        if (reverse.mapping.failure == nullptr && (reverse.source_calls != 1 || !reverse.source_finished)) {
          reverse.mapping.failure = "nested_source_unobserved";
        }
        if (reverse.mapping.failure == nullptr && Identity(borrowed_swapchain) != proxy) {
          reverse.mapping.failure = "proxy_changed_during_present";
        }
        BridgeSourceObservation after;
        const auto observer = d3d12_source_observer.load(std::memory_order_acquire);
        if (observer != nullptr) {
          after = observer(reinterpret_cast<uintptr_t>(reverse.device));
        }
        RecordSourcePresentMapping(reverse.mapping, after);
      } catch (...) {
        stopped.store(true, std::memory_order_release);
      }
      return;
    }
    if (source == nullptr) return;
    if (FAILED(status)) {
      source->failure = "proxy_present_failed";
    } else if (context != nullptr) {
      if (source->context != nullptr || source->proxy_calls != 1) {
        source->failure = "multiple_proxy_presents";
      } else {
        source->proxy_completed = status == S_OK;
        source->context = context;
        source->context_handle = handle;
        source->proxy = proxy;
        source->declaration = declaration;
        source->epoch = epoch;
      }
    }
  }

  ~BridgeProxyPresent() {
    if (reverse_active) {
      reverse.mapping.failure = "proxy_present_exception";
      Finish(E_FAIL);
    }
    if (!finished && source != nullptr) {
      source->failure = "proxy_present_exception";
    }
  }
};

struct SourcePresentSlot {
  std::array<void*, 2> targets{};
  std::array<void*, 2> real{};
  std::array<detour_guard::Record, 2> records;
  bool installed = false;
  bool complete = false;
  bool stock_host = false;
};
inline std::array<SourcePresentSlot, 4> source_present_slots;
inline std::atomic<uint64_t> next_stock_host_turn{1};

template <size_t Index>
struct SourcePresentHooks {
  static HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain* swapchain, UINT interval, UINT flags) {
    const OrdinaryOffTurnScope scoped_off(swapchain, flags);
    OrdinaryPresentAttempt attempt;
    if ((flags & DXGI_PRESENT_TEST) == 0) {
      if (const auto find = find_ordinary_present_attempt.load(std::memory_order_acquire); find != nullptr) {
        attempt = find(Identity(swapchain), 0);
      }
    }
    BridgeSourcePresent present(swapchain, flags
#if defined(NR_NEXUS_DEV_CONTROL)
        , {.method = BridgePresentMethod::PRESENT,
            .return_address = reinterpret_cast<uintptr_t>(_ReturnAddress()),
            .thread_id = GetCurrentThreadId(), .proxy_entry_depth = proxy_entry_depth, .interval = interval, .flags = flags}
#endif
    );
    if (source_present_slots[Index].stock_host && (flags & (DXGI_PRESENT_TEST | DXGI_PRESENT_DO_NOT_SEQUENCE)) == 0) {
      present.stock_host_turn = next_stock_host_turn.fetch_add(1, std::memory_order_relaxed);
    }
    present.FeedTemporal(flags);
    const auto status = reinterpret_cast<PresentFn>(source_present_slots[Index].real[0])(swapchain, interval, flags);
    present.Finish(status);
    if (attempt) {
      if (const auto observe = observe_ordinary_result.load(std::memory_order_acquire); observe != nullptr) {
        observe(attempt, status);
      }
    }
    if (status != S_OK && attempt) {
      if (const auto finish = end_ordinary_present.load(std::memory_order_acquire); finish != nullptr) finish(attempt, status);
    }
    return status;
  }
  static HRESULT STDMETHODCALLTYPE Present1(IDXGISwapChain1* swapchain, UINT interval, UINT flags,
                                            const DXGI_PRESENT_PARAMETERS* parameters) {
    const PresentUpdate update{.present1 = true, .parameters = parameters};
    const OrdinaryOffTurnScope scoped_off(swapchain, flags, update);
    OrdinaryPresentAttempt attempt;
    if ((flags & DXGI_PRESENT_TEST) == 0) {
      if (const auto find = find_ordinary_present_attempt.load(std::memory_order_acquire); find != nullptr) {
        attempt = find(Identity(swapchain), 0);
      }
    }
    BridgeSourcePresent present(swapchain, flags
#if defined(NR_NEXUS_DEV_CONTROL)
        , {.method = BridgePresentMethod::PRESENT1,
            .return_address = reinterpret_cast<uintptr_t>(_ReturnAddress()),
            .thread_id = GetCurrentThreadId(), .proxy_entry_depth = proxy_entry_depth, .interval = interval, .flags = flags}
#endif
    );
    present.update = update;
    if (source_present_slots[Index].stock_host && (flags & (DXGI_PRESENT_TEST | DXGI_PRESENT_DO_NOT_SEQUENCE)) == 0) {
      present.stock_host_turn = next_stock_host_turn.fetch_add(1, std::memory_order_relaxed);
    }
    present.FeedTemporal(flags, parameters);
    const auto status = reinterpret_cast<Present1Fn>(source_present_slots[Index].real[1])(swapchain, interval, flags, parameters);
    present.Finish(status);
    if (attempt) {
      if (const auto observe = observe_ordinary_result.load(std::memory_order_acquire); observe != nullptr) {
        observe(attempt, status);
      }
    }
    if (status != S_OK && attempt) {
      if (const auto finish = end_ordinary_present.load(std::memory_order_acquire); finish != nullptr) finish(attempt, status);
    }
    return status;
  }
};

template <size_t Index>
inline std::array<void*, 2> SourcePresentDetours() {
  return {reinterpret_cast<void*>(&SourcePresentHooks<Index>::Present), reinterpret_cast<void*>(&SourcePresentHooks<Index>::Present1)};
}

enum class SourcePresentTarget { BRIDGE, TEMPORAL_FORWARDER, SYSTEM_DXGI, STOCK_RESHADE };

inline bool InstallSourcePresent(IDXGISwapChain* swapchain, SourcePresentTarget target_kind) {
  const bool system_only = (target_kind == SourcePresentTarget::SYSTEM_DXGI);
  std::array<void*, 2> targets{};
  ComPtr<IDXGISwapChain1> swapchain1;
  swapchain->QueryInterface(IID_PPV_ARGS(&swapchain1));
  if (system_only) {
    targets[0] = temporal_dxgi::NativeFactoryMethod(swapchain, 8, true);
    if (swapchain1 != nullptr) {
      targets[1] = temporal_dxgi::NativeFactoryMethod(swapchain1.Get(), 22, true);
    }
    if (targets[0] == nullptr || (swapchain1 != nullptr && targets[1] == nullptr)) return false;
  } else {
    targets[0] = (*reinterpret_cast<void***>(swapchain))[8];
    if (swapchain1 != nullptr) {
      targets[1] = (*reinterpret_cast<void***>(swapchain1.Get()))[22];
    }
  }
  std::unique_lock install(install_mutex);
  for (const auto& slot : proxies) {
    if (slot.installed && slot.records[0].target == targets[0]
        && target_kind != SourcePresentTarget::TEMPORAL_FORWARDER) return false;
  }
  for (size_t index = 0; index < source_present_slots.size(); ++index) {
    auto& slot = source_present_slots[index];
    if (slot.installed) {
      if (slot.targets == targets) return slot.complete;
      continue;
    }
    if (!PinRuntimeCallback()) return false;
    // These method implementations and our callback must remain mapped while
    // a code detour can be reached. This does not retain the swapchain object.
    for (const auto target : targets) {
      HMODULE pinned = nullptr;
      if (target != nullptr && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
          reinterpret_cast<LPCWSTR>(target), &pinned)) return false;
    }
    slot.real = targets;
    slot.targets = targets;
    slot.stock_host = (target_kind == SourcePresentTarget::STOCK_RESHADE);
    const auto detours = (index == 0 ? SourcePresentDetours<0>() : index == 1 ? SourcePresentDetours<1>()
        : index == 2 ? SourcePresentDetours<2>() : SourcePresentDetours<3>());
    std::array<detour_guard::Hook, 2> hooks;
    for (size_t i = 0; i < hooks.size(); ++i) hooks[i] = {
        .name = "Bridge source Present", .real = &slot.real[i], .detour = detours[i], .record = &slot.records[i]};
    size_t failed = 0;
    const auto attached = detour_guard::AttachAll(hooks, &failed);
    slot.installed = attached != 0;
    slot.complete = attached == (targets[1] != nullptr ? 2u : 1u);
    return slot.complete;
  }
  return false;
}

struct SourceTemporalColor {
  inline static thread_local SourceTemporalColor* current = nullptr;
  SourceTemporalColor* previous = nullptr;
  SourceTemporalAccess access;
  bool active = false;

  SourceTemporalColor(IDXGISwapChain* swapchain, const output_framerate::OutputIdentity& output) noexcept {
    try {
      const auto callbacks = SourceCallbacks();
      if (swapchain == nullptr || callbacks.ready == nullptr || callbacks.feed == nullptr
          || stopped.load(std::memory_order_acquire)) return;
      renodx::utils::directx::NativeFromReShadeProxy(&swapchain);
      const auto identity = Identity(swapchain);
      auto snapshot = FindSourceTemporal(0, output, false);
      if (snapshot.context == nullptr || !callbacks.ready(snapshot.access)) return;
      {
        std::shared_lock lock(state.mutex);
        const auto registered = state.bridge_swapchains.find(snapshot.access.source_owner);
        if (registered == state.bridge_swapchains.end() || registered->second->identity != identity
            || registered->second->generation != snapshot.access.source_generation) return;
      }
      if (!InstallSourcePresent(swapchain, SourcePresentTarget::TEMPORAL_FORWARDER)) return;
      {
        std::unique_lock lock(state.mutex);
        const auto registered = state.bridge_swapchains.find(snapshot.access.source_owner);
        if (registered == state.bridge_swapchains.end()
            || registered->second->generation != snapshot.access.source_generation) return;
        registered->second->hook_ready = true;
      }
      ComPtr<IDXGISwapChain3> chain;
      ComPtr<ID3D12Resource> color;
      if (FAILED(swapchain->QueryInterface(IID_PPV_ARGS(&chain)))
          || FAILED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color)))) return;
      snapshot.access.swapchain = swapchain;
      snapshot.access.backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get()));
      access = snapshot.access;
      previous = current;
      current = this;
      active = true;
    } catch (...) {
    }
  }
  ~SourceTemporalColor() {
    if (active) {
      current = previous;
    }
  }
  SourceTemporalColor(const SourceTemporalColor&) = delete;
  SourceTemporalColor& operator=(const SourceTemporalColor&) = delete;
};

struct PresentFrame {
  std::shared_ptr<Context> context;
  std::shared_ptr<Frame> frame;
  std::shared_ptr<Frame> pending_frame;
  ComPtr<IDXGISwapChain3> swapchain;
  ComPtr<ID3D12Resource> backbuffer;
  FrameInput input;
  uintptr_t proxy_identity = 0;
  uint64_t serial = 0;
  uint64_t declaration = 0;
  bool color_executed = false;
  PresentSubmissionFact service_submission;
  OrdinaryPresentClaim ordinary_claim = OrdinaryPresentClaim::NO_MATCH;
  OrdinaryPresentReceipt ordinary_receipt;
  OrdinaryPresentAttempt ordinary_attempt;
  OrdinaryOffPresent ordinary_off;
  const char* handoff_reason = "fg_off";
  bool trace_handoff = false;
  bool game_reset_edge = false;
  BridgeLinkVersion bridge_link;
  bool test_present = false;
  bool completed = false;
  bool service_owned = false;
  bool service_eligible = false;
  bool continuing_submission = false;
  uint64_t service_stats_serial = 0;
  Result service_result = Result::NOT_SERVED;
  void (*on_service_failure)(const FrameInput&) noexcept = nullptr;
  void (*on_delivery)(const FrameInput&, bool) noexcept = nullptr;
  bool repeated = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  edit_fg_observation::Ticket edit_fg_ticket;
  int64_t edit_fg_return_ns = 0;
#endif
};

inline OrdinaryOffTurnScope::OrdinaryOffTurnScope(IDXGISwapChain* swapchain, UINT flags, PresentUpdate update)
    : OrdinaryOffTurnScope(nullptr) {
  if (previous == nullptr || swapchain == nullptr || (flags & DXGI_PRESENT_TEST) != 0) return;
  const auto& turn = previous->ordinary_off;
  if (turn.input_rejection != nullptr || !update.Covers(turn.width, turn.height)) return;
  ComPtr<IDXGISwapChain3> chain;
  if (FAILED(swapchain->QueryInterface(IID_PPV_ARGS(&chain))) || !FullSourceSize(chain.Get(), turn.width, turn.height)) return;
  const auto color = CurrentPresentColor(chain.Get());
  if (color != nullptr && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get())) == turn.access.backbuffer) {
    ordinary_off_present = previous;
  }
}

// A source Present1 above the SDK can be narrower than the SDK proxy call.
// Only a different live backbuffer proves the restriction belongs to another output.
inline bool EnclosingSourceCovers(uintptr_t backbuffer, UINT64 width, UINT height) {
  for (auto* source = BridgeSourcePresent::current; source != nullptr; source = source->previous) {
    if ((!source->test && !source->update.present1)
        || (source->registration != nullptr && source->registration->device12 == nullptr)) continue;
    ComPtr<IDXGISwapChain3> chain;
    if (source->borrowed_swapchain == nullptr || FAILED(source->borrowed_swapchain->QueryInterface(IID_PPV_ARGS(&chain)))) return false;
    if (!source->test && source->update.Covers(width, height) && FullSourceSize(chain.Get(), width, height)) continue;
    const auto color = CurrentPresentColor(chain.Get());
    const auto identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get()));
    if (identity == 0 || identity == backbuffer) return false;
  }
  return true;
}

inline thread_local PresentFrame* recording_service = nullptr;
inline bool PresentOwnerCurrentLocked(const PresentFrame& present) {
  const auto it = state.contexts.find(reinterpret_cast<void*>(present.input.context));
  return it != state.contexts.end() && it->second == present.context
      && present.context->epoch == present.input.epoch && present.context->proxy_identity == present.proxy_identity
      && present.context->output_identity == present.input.output && UniqueProxyLocked(present.proxy_identity)
      && (!present.input.output || output_framerate::IsCurrentOutput(present.input.output));
}

inline bool PresentWriteCurrentLocked(const PresentFrame& present) {
  const auto& context = *present.context;
  return present.service_eligible && PresentOwnerCurrentLocked(present)
      && context.enabled && context.bridge_enable_inflight == 0 && !context.bridge_enable_ambiguous
      && context.bridge_declaration == present.declaration && context.color_serial == present.serial
      && context.application_frame == present.input.application_frame
      && !stopped.load(std::memory_order_acquire) && sdk_detours_enabled.load(std::memory_order_acquire);
}

inline bool OrdinaryOffCurrentLocked(const PresentFrame& present) {
  const auto& turn = present.ordinary_off;
  const auto& context = *present.context;
  return turn.input_rejection == nullptr && turn.access.call != 0 && Requested() && PresentOwnerCurrentLocked(present)
      && context.ordinary_off_epoch == context.epoch && context.bridge_context_ready && context.bridge_proxy_ready
      && !context.enabled && !context.bridge_present_fg_on && context.bridge_enable_inflight == 0
      && !context.bridge_enable_ambiguous && context.bridge_declaration == present.declaration
      && context.presents_in_flight == 1 && present.serial > context.status_ambiguous_through
      && context.color_serial == present.serial && context.application_frame == present.input.application_frame
      && output_framerate::MatchPresentColorOwner(turn.access.output, turn.access.backbuffer) == turn.physical_output
      && !stopped.load(std::memory_order_acquire) && sdk_detours_enabled.load(std::memory_order_acquire);
}

#if defined(NR_NEXUS_DEV_CONTROL)
inline void ObserveEditPresent(PresentFrame* present, IDXGISwapChain* swapchain,
                               uint32_t method, UINT interval, UINT flags) {
  const auto generation = edit_fg_observation::CaptureGeneration();
  if (generation == 0 || present->context == nullptr || present->test_present) return;
  edit_fg_observation::XefgPresentObservation observation{
      .sdk_context = present->input.context, .context_identity = present->input.diagnostic_context,
      .epoch = present->input.epoch, .present_id = present->input.present_id,
      .has_present_id = present->input.has_present_id, .repeated = present->repeated,
      .proxy = edit_fg_observation::ObserveResource(swapchain),
      .method = method, .interval = interval, .flags = flags};
  {
    std::shared_lock lock(state.mutex);
    observation.generation = present->context->fg_environment_generation;
  }
  // BackbufferRegion carries coordinates. Use the resource selected by this call.
  if (present->backbuffer != nullptr) {
    observation.backbuffer = edit_fg_observation::ObserveResource(present->backbuffer.Get());
  }
  present->edit_fg_ticket = edit_fg_observation::Record(generation,
      {.kind = edit_fg_observation::Kind::XEFG_PRESENT_ENTRY, .xefg_present = observation});
}
#endif

inline PresentFrame BeginPresent(IDXGISwapChain* swapchain, UINT flags, PresentUpdate update = {}) {
  PresentFrame present;
  if (proxy_depth != 0 || stopped.load(std::memory_order_acquire)) return present;
  const auto exception_count = std::uncaught_exceptions();
  const auto abandon_call = [&](PresentFrame*) {
    if (std::uncaught_exceptions() == exception_count || present.context == nullptr) return;
    std::unique_lock lock(state.mutex);
    --present.context->presents_in_flight;
    present.context->present_colors.erase(present.serial);
    auto& status = present.context->status;
    if (status.pending_call == present.serial) {
      status.pending_call = 0;
      if (PresentOwnerCurrentLocked(present) && present.context->enabled
          && present.context->bridge_declaration == present.declaration) {
        status.outcome = Result::FAILED;
      }
    }
    if (present.pending_frame != nullptr) {
      present.pending_frame->presenting = false;
    }
  };
  const std::unique_ptr<PresentFrame, decltype(abandon_call)> entered_call(&present, abandon_call);
  const auto* source_present = BridgeSourcePresent::current;
  const bool temporal_delivered = source_present != nullptr && source_present->root->temporal_fed
      && source_present->root->temporal_access.output.swapchain == Identity(swapchain);
  const bool service_requested = Requested() && !temporal_delivered;
  const auto identity = Identity(swapchain);
  bool repeated = false;
  {
    std::unique_lock lock(state.mutex);
    if (!UniqueProxyLocked(identity)) return present;
    for (const auto& [handle, context] : state.contexts) {
      if (context->proxy_identity != identity) continue;
      present.context = context;
      present.proxy_identity = identity;
      present.serial = ++context->present_serial;
      present.test_present = (flags & DXGI_PRESENT_TEST) != 0;
      if (++context->presents_in_flight > 1) {
        context->status_ambiguous_through = present.serial;
        output_framerate::Invalidate(context->output_identity, output_framerate::Reason::kAMBIGUOUS);
      }
      if (present.test_present) return present;
      context->color_serial = present.serial;
      if (context->handoff_frames_left != 0) {
        --context->handoff_frames_left;
        present.trace_handoff = true;
      }
      RegisterOutput(context.get());
      if (context->bridge_enable_inflight == 0) {
        present.bridge_link = BridgeLinkVersionLocked(*context);
      }
      present.service_stats_serial = context->service_stats_serial;
      present.declaration = context->bridge_declaration;
      present.service_owned = service_requested && context->enabled && context->bridge_enable_inflight == 0
          && !context->bridge_enable_ambiguous;
      present.handoff_reason = (context->bridge_enable_inflight != 0 || context->bridge_enable_ambiguous
          ? "sdk_enable_unresolved" : context->enabled ? "nr_off" : "fg_off");
      const bool has_present_id = context->fresh_id;
      repeated = has_present_id && context->last_id_known && context->last_id == context->present_id;
      present.repeated = repeated;
      if (has_present_id) {
        ++context->interval_tagged_presents;
        if (!repeated) {
          ++context->application_frame;
          context->last_id = context->present_id;
          context->last_id_known = true;
        }
      } else {
        ++context->interval_untagged_presents;
        // The outer swapchain Present still identifies a new application frame
        // when XeFG does not provide guides (for example, menus and cutscenes).
        ++context->application_frame;
      }
      present.input = {.queue = context->queue.Get(), .context = reinterpret_cast<uintptr_t>(handle),
          .epoch = context->epoch, .application_frame = context->application_frame,
          .present_id = context->present_id, .init_flags = context->init.flags,
          .ui_mode = static_cast<uint32_t>(context->init.ui_mode), .color_space = context->color_space,
          .has_present_id = has_present_id, .fg_enabled = context->enabled,
          .ui_composition = context->ui_composition,
          .diagnostic_context = reinterpret_cast<uintptr_t>(context.get())};
      present.input.output = context->output_identity;
      present.input.recording_device = context->proxy_recording_device.Get();
      present.service_eligible = present.service_owned && !repeated;
      context->present_colors.emplace(present.serial, Context::PresentColors{.xefg_owned = present.service_owned});
      present.continuing_submission = context->last_submission_frame != 0
          && context->last_submission_frame + 1 == present.input.application_frame;
      if (present.service_eligible && present.input.output) {
        context->status.pending_call = present.serial;
        context->status.continuing_submission = present.continuing_submission;
      }
      if (const auto it = context->frames.find(context->present_id); has_present_id && it != context->frames.end()) {
        if (!it->second->presenting) {
          it->second->presenting = true;
          present.pending_frame = it->second;
          present.frame = std::make_shared<Frame>(*it->second);
          if (service_requested && !repeated && present.frame->has_constants) {
            const bool reset = present.frame->constants.reset != 0;
            present.game_reset_edge = reset && !context->game_reset_high;
            context->game_reset_high = reset;
          }
        }
      }
      context->fresh_id = false;
      break;
    }
  }
  if (present.context == nullptr) return present;
  // A previously substituted HUDLess remains an SDK input even if NR was
  // switched off or another input declined after its tag.
  const bool copies_ordered = OrderCopies(present.frame, present.context->queue.Get());
  // Only explicitly active NONE/BACKBUFFER_UITEXTURE modes exclude HUDLess.
  // Keep optional HUDLess consistent when composition itself is disabled.
  if (present.frame != nullptr && !present.frame->rejected
      && !(present.input.ui_composition && (present.input.ui_mode == 1 || present.input.ui_mode == 2))) {
    const auto& hudless = present.frame->resources[0];
    present.input.hudless = hudless.resource.Get();
    present.input.hudless_state = hudless.data.state;
  }
  uint32_t backbuffer_index = UINT32_MAX;
  if (SUCCEEDED(swapchain->QueryInterface(IID_PPV_ARGS(&present.swapchain)))) {
    backbuffer_index = present.swapchain->GetCurrentBackBufferIndex();
    present.swapchain->GetBuffer(backbuffer_index, IID_PPV_ARGS(&present.backbuffer));
  }
  present.input.swapchain = present.swapchain.Get();
  present.input.backbuffer = present.backbuffer.Get();
  const auto backbuffer_identity = reinterpret_cast<uintptr_t>(
      renodx::utils::directx::NativeIdentity(present.backbuffer.Get()));
  const auto hudless_identity = reinterpret_cast<uintptr_t>(
      renodx::utils::directx::NativeIdentity(present.input.hudless));
  if (const auto find = find_ordinary_present_attempt.load(std::memory_order_acquire); find != nullptr) {
    present.ordinary_attempt = find(present.input.output.swapchain, backbuffer_identity);
  }
  {
    std::unique_lock lock(state.mutex);
    auto& context = *present.context;
    auto& colors = context.present_colors.at(present.serial);
    colors.backbuffer = backbuffer_identity;
    colors.hudless = hudless_identity;
    if (context.epoch == present.input.epoch && backbuffer_index < context.backbuffers.size()) {
      context.backbuffers[backbuffer_index] = backbuffer_identity;
    }
  }
  const auto full_consumer_region = [&](const D3D12_RESOURCE_DESC& desc, bool check_source_size) {
    return update.Covers(desc.Width, desc.Height)
        && (!check_source_size || FullSourceSize(present.swapchain.Get(), desc.Width, desc.Height))
        && EnclosingSourceCovers(backbuffer_identity, desc.Width, desc.Height);
  };
  if (!present.service_owned) {
    if (present.input.fg_enabled) return present;
    auto& turn = present.ordinary_off;
    turn.access = {.swapchain = identity, .backbuffer = backbuffer_identity, .output = present.input.output,
        .context = present.input.context, .owner = present.input.diagnostic_context, .epoch = present.input.epoch,
        .declaration = present.declaration, .call = present.serial};
    turn.physical_output = output_framerate::MatchPresentColorOwner(present.input.output, backbuffer_identity);
    turn.queue = present.input.queue;
    if (present.backbuffer == nullptr) {
      present.handoff_reason = turn.input_rejection;
      return present;
    }
    const auto desc = present.backbuffer->GetDesc();
    turn.width = present.input.color_width = static_cast<uint32_t>(desc.Width);
    turn.height = present.input.color_height = desc.Height;
    const bool full_tag = present.frame == nullptr || (!present.frame->rejected && (!present.frame->has_region
        || (present.frame->region.base.x == 0 && present.frame->region.base.y == 0
            && present.frame->region.size.x == turn.width && present.frame->region.size.y == turn.height)));
    turn.input_rejection = nullptr;
    if (!service_requested) {
      turn.input_rejection = "off_nr_not_requested";
    } else if (repeated) {
      turn.input_rejection = "repeated_present_id";
    } else if (!turn.physical_output || turn.queue == nullptr) {
      turn.input_rejection = "off_physical_output_unconfirmed";
    } else if (!full_consumer_region(desc, true) || !full_tag || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
        || desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1) {
      turn.input_rejection = "off_full_color_region_unconfirmed";
    } else if (present.input.ui_composition || (hudless_identity != 0 && hudless_identity != backbuffer_identity)
        || !copies_ordered) {
      turn.input_rejection = "off_single_backbuffer_unconfirmed";
    }
    std::shared_lock lock(state.mutex);
    if (turn.input_rejection == nullptr && !OrdinaryOffCurrentLocked(present)) {
      turn.input_rejection = "off_disable_or_write_permission_unconfirmed";
    }
    present.handoff_reason = (turn.input_rejection != nullptr ? turn.input_rejection : "off_pre_fx_input_unavailable");
    return present;
  }
  // A repeated tagged ID is not a new application frame. Untagged outer
  // Presents still use the current backbuffer with empty guide fields; the
  // Present service can apply its Optional-guide fallback without borrowing
  // resources or constants from an earlier XeFG frame.
  if (!present.service_eligible) {
    present.handoff_reason = "repeated_present_id";
    return present;
  }
  // A frame phase is not a service outage. Keep an adjacent proven service
  // active only while its next frame records, never after a declined return.
  {
    std::shared_lock lock(state.mutex);
    if (!Requested() || !PresentWriteCurrentLocked(present)) {
      present.handoff_reason = "write_permission_revoked";
      return present;
    }
    display_result.store(present.continuing_submission ? Result::SUBMITTED : Result::PENDING,
                         std::memory_order_release);
    result.store(Result::PENDING, std::memory_order_release);
  }
  const auto finish_service = [&] {
    {
      std::unique_lock lock(state.mutex);
      if (PresentWriteCurrentLocked(present)) {
        PublishResult(present.service_result == Result::ORDINARY_SUBMITTED ? Result::PENDING : present.service_result);
        // A clean refusal is final before ReShade's in-SDK overlay executes.
        // A recorded color still needs this SDK Present's actual result.
        auto& status = present.context->status;
        if (status.pending_call == present.serial && !Submitted(present.service_result)) {
          status.pending_call = 0;
          status.outcome = present.service_result;
        }
      }
    }
    return std::move(present);
  };
  present.handoff_reason = "backbuffer_unavailable";
  if (present.backbuffer == nullptr) return finish_service();
  const auto description = present.backbuffer->GetDesc();
  if (!full_consumer_region(description, update.present1)) {
    present.handoff_reason = "present1_full_color_region_unconfirmed";
    return finish_service();
  }
  present.input.color_width = static_cast<uint32_t>(description.Width);
  present.input.color_height = description.Height;
  if (present.frame != nullptr) {
    const auto& frame = *present.frame;
    if (frame.rejected) {
      present.handoff_reason = "sdk_tag_rejected";
      return finish_service();
    }
    if (frame.has_region) {
      present.input.color_x = frame.region.base.x;
      present.input.color_y = frame.region.base.y;
      present.input.color_width = frame.region.size.x;
      present.input.color_height = frame.region.size.y;
    }
    const auto& depth = frame.resources[1];
    const auto& motion = frame.resources[2];
    const auto& ui = frame.resources[3];
    present.input.ui = ui.resource.Get();
    present.input.ui_state = ui.data.state;
    if (present.input.hudless != nullptr) {
      present.context->interval_input_hudless.fetch_add(1, std::memory_order_relaxed);
    }
    if (present.input.ui != nullptr) {
      present.context->interval_input_ui.fetch_add(1, std::memory_order_relaxed);
    }
    if (present.input.has_present_id && depth.resource && motion.resource && depth.data.size.x == motion.data.size.x
        && depth.data.size.y == motion.data.size.y && frame.has_constants) {
      present.input.depth = depth.resource.Get();
      present.input.depth_state = depth.data.state;
      present.input.motion = motion.resource.Get();
      present.input.motion_state = motion.data.state;
      present.input.depth_x = depth.data.base.x;
      present.input.depth_y = depth.data.base.y;
      present.input.motion_x = motion.data.base.x;
      present.input.motion_y = motion.data.base.y;
      present.input.guide_width = motion.data.size.x;
      present.input.guide_height = motion.data.size.y;
    }
    if (present.input.recording_device == nullptr) {
      for (const auto& tagged : frame.resources) {
        if (tagged.recording_device != nullptr) {
          present.input.recording_device = tagged.recording_device.Get();
          break;
        }
        if (tagged.native_recording_device != nullptr) {
          present.input.native_tag_recording_device = tagged.native_recording_device.Get();
        }
      }
    }
    present.input.has_constants = frame.has_constants;
    present.input.motion_scale_x = frame.constants.motion_scale_x;
    present.input.motion_scale_y = frame.constants.motion_scale_y;
    present.input.jitter_x = frame.constants.jitter_x;
    present.input.jitter_y = frame.constants.jitter_y;
    present.input.position_jitter_known = frame.has_constants && std::isfinite(frame.constants.jitter_x)
        && std::isfinite(frame.constants.jitter_y);
    present.input.frame_time_ms = frame.constants.frame_time_ms;
    present.input.reset = frame.constants.reset != 0;
  }
  struct ServiceScope {
    PresentFrame* previous;
    ~ServiceScope() { recording_service = previous; }
  };
  const ServiceScope entered{std::exchange(recording_service, &present)};
  // The ordinary owner enters runtime_mutex, then atomically accepts this
  // receipt against the still-current SDK call. No adapter lock spans it.
  if (const auto claim = claim_ordinary_present.load(std::memory_order_acquire); claim != nullptr) {
    const auto ordinary_claim = claim(present.input);
    if (ordinary_claim != OrdinaryPresentClaim::NO_MATCH) {
      if (present.ordinary_claim == OrdinaryPresentClaim::NO_MATCH) {
        present.ordinary_claim = OrdinaryPresentClaim::CONFLICT;
        present.handoff_reason = "ordinary_claim_unavailable_or_revoked";
      }
      return finish_service();
    }
  }
  const auto callback = service.load(std::memory_order_acquire);
  present.handoff_reason = (copies_ordered ? "service_unavailable" : "tag_copy_unordered");
  if (callback != nullptr && copies_ordered) {
    present.handoff_reason = "service_return";
    present.service_result = callback(present.input);
  }
  return finish_service();
}

inline void EndPresent(PresentFrame* present, HRESULT present_result = E_FAIL,
                       int64_t presented_ns = output_framerate::NowNs()) {
  if (present->context == nullptr || std::exchange(present->completed, true)) return;
  auto& context = *present->context;
  if (present->test_present) {
    std::unique_lock lock(state.mutex);
    --context.presents_in_flight;
    return;
  }
  uint64_t value = 0;
  bool needs_consumer_fence = false;
  bool status_queried = false;
  Context::PresentColors colors;
  {
    std::unique_lock lock(state.mutex);
    needs_consumer_fence = present->frame != nullptr && !present->frame->captures.empty();
    if (needs_consumer_fence) value = ++context.next_fence;
    colors = context.present_colors.at(present->serial);
    context.present_colors.erase(present->serial);
    status_queried = present_result == S_OK && PresentOwnerCurrentLocked(*present) && context.get_status != nullptr
        && present->serial == context.present_serial && present->serial > context.status_ambiguous_through;
  }
  // Intel permits tagged input reuse after matching proxy Present. This
  // marker orders our copies behind that public consumption boundary.
  const bool signaled = !needs_consumer_fence
      || SUCCEEDED(context.queue->Signal(context.fence.Get(), value));
  abi::PresentStatus status{};
  const int32_t status_result = (status_queried
      ? context.get_status(reinterpret_cast<void*>(present->input.context), &status) : 0);
  const bool has_status = status_queried && status_result == 0;
  std::unique_lock lock(state.mutex);
  --context.presents_in_flight;
  if (present->frame != nullptr) {
    for (const auto& copy : present->frame->captures) {
      copy->consumer_fence = present->context->fence;
      copy->consumer_value = value;
      copy->unproven = !signaled;
      copy->reserved = false;
    }
    if (const auto it = present->context->frames.find(present->input.present_id);
        it != present->context->frames.end() && it->second == present->pending_frame) {
      present->context->frames.erase(it);
    }
  }
  const bool same_output = PresentOwnerCurrentLocked(*present) && context.bridge_declaration == present->declaration;
  const bool submitted = present->service_result == Result::SUBMITTED;
  const bool ordinary_submitted = present->service_result == Result::ORDINARY_SUBMITTED;
  const bool ordinary_off_submitted = present->ordinary_off.access.call != 0 && present->ordinary_claim == OrdinaryPresentClaim::COVERED;
  const bool delivered = present_result == S_OK;
  const bool failed_delivery = (submitted || ordinary_submitted) && !delivered;
  if (context.status.pending_call == present->serial) {
    context.status.pending_call = 0;
    if (same_output && context.enabled) {
      context.status.outcome = (failed_delivery ? Result::FAILED : present->service_result);
    }
  }
  const bool status_current = has_status && same_output && present->input.output
      && present->serial == context.present_serial && present->serial > context.status_ambiguous_through;
  if (same_output && present->serial == context.present_serial) {
    const bool same_declaration = context.bridge_declaration == present->bridge_link.declaration
        && context.bridge_enable_inflight == 0;
    const bool fg_consumed = delivered && (submitted || ordinary_submitted) && present->serial > context.status_ambiguous_through;
    const bool receiver_current = same_declaration && present->bridge_link.declaration != 0
        && BridgeLinkVersionLocked(context) == present->bridge_link;
    if (((status_current && status.enabled != 0) || fg_consumed) && receiver_current) {
      // SDK enable state is independent of interpolation success or the FPS window.
      if (!context.bridge_present_fg_on) ++context.bridge_write_epoch;
      context.bridge_present_fg_on = true;
      context.bridge_off_observed = false;
      context.bridge_off_reason = (fg_consumed ? "sdk_present_consumed" : "sdk_present_enabled");
    } else if (status_current && receiver_current && context.bridge_context_ready && context.bridge_proxy_ready
        && context.bridge_proxy_observation.device11_interface_result == E_NOINTERFACE
        && SUCCEEDED(context.bridge_proxy_observation.device12_interface_result)
        && context.bridge_proxy_observation.returned_device_identity != 0
        && context.bridge_proxy_observation.device12_interface_identity == context.bridge_proxy_observation.returned_device_identity
        && context.bridge_application_device11 == nullptr && context.bridge_proxy_device11 == nullptr
        && !context.enabled && !context.bridge_present_fg_on && !context.bridge_enable_ambiguous
        && context.presents_in_flight == 0 && status.enabled == 0 && status.frames_presented == 1
        && status.frame_gen_result >= 0) {
      // A cold-start proxy need not receive SetEnabled(false). Its own successful
      // base-only Present can certify Off for subsequent calls in this epoch.
      // Same-call source/consumer geometry and pre-effects write authority still apply.
      context.ordinary_off_epoch = context.epoch;
    }
    // Intel updates LastPresentStatus on each proxy Present. A separate
    // successful call can therefore report output for a repeated Present ID.
    if (same_declaration) {
      output_framerate::ObserveXeFG(present->input.output, present->serial, presented_ns, present_result == S_OK,
          status_current && status.frame_gen_result >= 0, status.frames_presented, !present->repeated, status.enabled == 0);
    }
  }
  ++context.interval_presents;
  context.interval_submitted += submitted;
  if (submitted) {
    submitted_frames.fetch_add(1, std::memory_order_relaxed);
    if (same_output && present->serial == context.color_serial
        && context.application_frame == present->input.application_frame) {
      context.last_submission_frame = (delivered ? present->input.application_frame : 0);
      if (!delivered) {
        PublishResult(Result::FAILED);
      }
    }
  }
  if (ordinary_submitted && same_output && present->serial == context.color_serial) {
    PublishResult(delivered ? Result::ORDINARY_SUBMITTED : Result::FAILED);
  }
  if (has_status) {
    context.interval_displayed += status.frames_presented;
    ++context.interval_status_samples;
  }
  const PresentHandoff handoff{
      .output = present->input.output, .context = present->input.context,
      .context_identity = present->input.diagnostic_context, .epoch = present->input.epoch,
      .application_frame = present->input.application_frame, .call = present->serial,
      .declaration = present->declaration, .backbuffer = colors.backbuffer, .hudless = colors.hudless,
      .sdk_return_ns = presented_ns, .present_id = present->input.present_id,
      .reason = present->handoff_reason,
      .service_result = (ordinary_off_submitted ? Result::ORDINARY_SUBMITTED : present->service_result), .sdk_result = present_result,
      .status_result = status_result, .status_enabled = status.enabled, .sdk_enabled_at_entry = present->input.fg_enabled,
      .has_present_id = present->input.has_present_id, .has_guides = present->input.depth != nullptr && present->input.motion != nullptr,
      .game_reset_edge = present->game_reset_edge,
      .color_executed = present->color_executed, .ordinary_executed = colors.ordinary_committed,
      .owner_current_at_return = same_output, .status_queried = status_queried, .status_current = status_current,
      .sdk_result_available = true, .service_submission = present->service_submission,
      .ordinary_submission = colors.ordinary_submission,
      .ordinary_claim = present->ordinary_claim, .ordinary_receipt = present->ordinary_receipt};
  // Stock Off is now an ordinary steady-state route. Keep its first receipt
  // per epoch, the existing transition samples, and the periodic route summary.
  const bool first_ordinary_off = ordinary_off_submitted && delivered && same_output
      && context.ordinary_off_logged_epoch != handoff.epoch;
  if (first_ordinary_off) {
    context.ordinary_off_logged_epoch = handoff.epoch;
  }
  const bool failed_ordinary_off = ordinary_off_submitted && !delivered;
  if (same_output && present->serial >= context.last_handoff_write.call
      && (handoff.color_executed || handoff.ordinary_executed)) {
    context.last_handoff_write = handoff;
  }
  const auto now = std::chrono::steady_clock::now();
  const double seconds = std::chrono::duration<double>(now - context.interval_start).count();
  if (seconds >= 5.0) {
    const auto nr_frames = context.interval_nr_frames.exchange(0, std::memory_order_relaxed);
    const auto nr_processes = context.interval_nr_processes.exchange(0, std::memory_order_relaxed);
    const auto nr_evaluates = context.interval_nr_evaluates.exchange(0, std::memory_order_relaxed);
    const auto nr_hudless = context.interval_nr_hudless_processes.exchange(0, std::memory_order_relaxed);
    const auto nr_backbuffer = context.interval_nr_backbuffer_processes.exchange(0, std::memory_order_relaxed);
    const auto nr_two_color = context.interval_nr_two_color_frames.exchange(0, std::memory_order_relaxed);
    const auto nr_composed = context.interval_nr_composed_frames.exchange(0, std::memory_order_relaxed);
    const auto hudless_blocked = context.interval_hudless_blocked.exchange(0, std::memory_order_relaxed);
    const auto hudless_sdk_calls = context.interval_hudless_sdk_calls.exchange(0, std::memory_order_relaxed);
    const auto hudless_sdk_success = context.interval_hudless_sdk_success.exchange(0, std::memory_order_relaxed);
    const auto input_hudless = context.interval_input_hudless.exchange(0, std::memory_order_relaxed);
    const auto input_ui = context.interval_input_ui.exchange(0, std::memory_order_relaxed);
    const auto tagged_presents = context.interval_tagged_presents;
    const auto untagged_presents = context.interval_untagged_presents;
    // `last` describes this completed Present, while nr_service remains an
    // interval total. Declined or failed frames never inherit an earlier route.
    const char* last_nr_route = "not_processed";
    const char* last_nr_route_reason = "not_served";
    if (ordinary_off_submitted) {
      last_nr_route = (delivered ? "single_backbuffer" : "not_processed");
      last_nr_route_reason = (delivered ? "off_ordinary_owner_receipt" : "sdk_present_failed");
    } else if (!present->service_owned) {
      last_nr_route_reason = (present->input.fg_enabled ? "nr_off" : "fg_off");
    } else if (failed_delivery) {
      last_nr_route_reason = "sdk_present_failed";
    } else if (present->service_result == Result::FAILED) {
      last_nr_route_reason = "failed";
    } else if (ordinary_submitted) {
      last_nr_route = "single_backbuffer";
      last_nr_route_reason = "ordinary_owner_receipt";
    } else if (present->service_result == Result::SUBMITTED) {
      last_nr_route_reason = "service_stats_unavailable";
      // Multiple overlapping recordings cannot be attributed to this Present.
      if (context.service_stats_serial == present->service_stats_serial + 1) {
        if (context.service_hudless_processes != 0 && context.service_backbuffer_processes != 0) {
          last_nr_route = "dual_chain";
          last_nr_route_reason = (present->input.ui_composition ? "ui_composition"
              : (present->input.ui_mode != kUiModeAuto ? "ui_mode" : "manual_dual"));
        } else if (context.service_hudless_processes == 0 && context.service_backbuffer_processes != 0) {
          last_nr_route = "single_backbuffer";
          if (present->input.ui_composition && (present->input.ui_mode == 1 || present->input.ui_mode == 2)) {
            last_nr_route_reason = "ui_mode";
          } else if (context.omit_optional_hudless && !present->input.ui_composition) {
            last_nr_route_reason = "single_color_default";
          } else {
            last_nr_route_reason = "hudless_unavailable";
          }
        } else if (context.service_hudless_processes != 0 && context.service_composed) {
          last_nr_route = "single_hudless_composed";
          last_nr_route_reason = "ui_composition";
        }
      }
    }
    char message[1536];
    std::snprintf(message, sizeof(message),
        "DLSS5 FG interval context=%llx seconds=%.3f application_presents=%llu tagged_presents=%llu "
        "untagged_presents=%llu nr_submitted=%llu "
        "status_samples=%llu displayed_frames=%llu application_fps=%.2f displayed_fps=%.2f last_result=%u; "
        "ui_mode=%u ui_composition=%u nr_colors=%u sdk_fg_enabled=%u fresh_present_id=%u "
        "nr_service[frames=%llu process=%llu evals=%llu hudless=%llu backbuffer=%llu two_color=%llu composed=%llu]; "
        "hudless_contract[blocked=%llu sdk_calls=%llu sdk_success=%llu input=%llu ui=%llu]; "
        "last_nr_route=%s last_nr_route_reason=%s; "
        "public_SDK_status_not_visual_acceptance",
        static_cast<unsigned long long>(present->input.context), seconds,
        static_cast<unsigned long long>(context.interval_presents),
        static_cast<unsigned long long>(tagged_presents),
        static_cast<unsigned long long>(untagged_presents),
        static_cast<unsigned long long>(context.interval_submitted),
        static_cast<unsigned long long>(context.interval_status_samples),
        static_cast<unsigned long long>(context.interval_displayed), context.interval_presents / seconds,
        context.interval_displayed / seconds, static_cast<unsigned>(present->service_result), present->input.ui_mode,
        static_cast<unsigned>(present->input.ui_composition), present->input.hudless != nullptr ? 2u : 1u,
        has_status ? status.enabled : 0u, static_cast<unsigned>(present->input.has_present_id),
        static_cast<unsigned long long>(nr_frames), static_cast<unsigned long long>(nr_processes),
        static_cast<unsigned long long>(nr_evaluates), static_cast<unsigned long long>(nr_hudless),
        static_cast<unsigned long long>(nr_backbuffer), static_cast<unsigned long long>(nr_two_color),
        static_cast<unsigned long long>(nr_composed), static_cast<unsigned long long>(hudless_blocked),
        static_cast<unsigned long long>(hudless_sdk_calls), static_cast<unsigned long long>(hudless_sdk_success),
        static_cast<unsigned long long>(input_hudless), static_cast<unsigned long long>(input_ui),
        last_nr_route, last_nr_route_reason);
    context.interval_start = now;
    context.interval_presents = context.interval_tagged_presents = context.interval_untagged_presents = 0;
    context.interval_displayed = context.interval_submitted = context.interval_status_samples = 0;
    lock.unlock();
    reshade::log::message(reshade::log::level::info, message);
  }
  if (lock.owns_lock()) lock.unlock();
  if (present->trace_handoff || present->game_reset_edge || first_ordinary_off || failed_ordinary_off
      || present->ordinary_claim == OrdinaryPresentClaim::CONFLICT
      || ordinary_submitted
      || (!same_output && (present->service_owned || present->color_executed))) {
    LogHandoff("sdk_present_return", handoff);
  }
  if (present->ordinary_receipt.attempt) {
    if (const auto finish = finish_ordinary_present.load(std::memory_order_acquire); finish != nullptr) {
      finish(present->ordinary_receipt, present->input, present->serial, present_result);
    }
  } else if (present->ordinary_attempt) {
    if (const auto finish = finish_ordinary_present.load(std::memory_order_acquire); finish != nullptr) {
      finish({.attempt = present->ordinary_attempt}, present->input, present->serial, present_result);
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  edit_fg_observation::RecordResult(present->edit_fg_ticket, present_result, present->edit_fg_return_ns,
      {.queried = status_queried, .api_result = status_result, .frames_presented = status.frames_presented,
          .frame_gen_result = status.frame_gen_result, .enabled = status.enabled});
#endif
  if (submitted || present->color_executed) {
    if (failed_delivery && present->on_service_failure != nullptr) {
      present->on_service_failure(present->input);
    }
    if (present->on_delivery != nullptr) {
      present->on_delivery(present->input, delivered);
    }
  }
}

inline void BeforeResize(IDXGISwapChain* swapchain) {
  const auto identity = Identity(swapchain);
  std::vector<uintptr_t> affected{identity};
  std::unique_lock lock(state.mutex);
  for (const auto& [handle, context] : state.contexts) {
    if (context->proxy_identity == identity) {
      affected.push_back(context->application_swapchain_identity);
      context->backbuffers = {};
      ClearBridgeSourceObservationsLocked(context.get(), "proxy_resizing");
      ReleaseFrames(context.get());
    }
  }
  PublishResult(Result::NOT_SERVED);
  lock.unlock();
  if (const auto invalidate = invalidate_ordinary_present.load(std::memory_order_acquire); invalidate != nullptr) {
    for (const auto output : affected) {
      if (output != 0) invalidate(output);
    }
  }
  ReconcileNrService();
}

struct ProxyEntryScope {
  ProxyEntryScope() { ++proxy_entry_depth; }
  ~ProxyEntryScope() { --proxy_entry_depth; }
};

template <typename Present>
inline HRESULT PresentWithOrdinaryOffTurn(PresentFrame* frame, Present&& present) {
  if (frame->ordinary_off.access.call == 0) return std::forward<Present>(present)();
  const OrdinaryOffTurnScope scope{frame};
  // Find by address only supplies a candidate. The owner must match its live
  // pre-effects attempt and actual submission to this physical color.
  const auto candidate = std::exchange(frame->ordinary_attempt, {});
  if (candidate) {
    if (const auto claim = claim_ordinary_off_present.load(std::memory_order_acquire); claim != nullptr) {
      claim(frame->ordinary_off, candidate);
    }
  }
  return std::forward<Present>(present)();
}

template <size_t Index>
struct ProxyHooks {
  static HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain* swapchain, UINT interval, UINT flags) {
    if (proxy_entry_depth != 0) {
      const OrdinaryOffTurnScope nested(swapchain, flags);
      if (auto* reverse = D3D12ProxyPresentObservation::current; reverse != nullptr
          && (BridgeSourcePresent::current != nullptr || Identity(swapchain) != reverse->mapping.proxy)) {
        reverse->mapping.failure = "multiple_proxy_presents";
      }
      return reinterpret_cast<PresentFn>(proxies[Index].real[0])(swapchain, interval, flags);
    }
    const ProxyEntryScope entry;
    BridgeProxyPresent bridge_present(swapchain, flags);
    PresentFrame present;
    try { present = BeginPresent(swapchain, flags); } catch (...) { PublishResult(Result::FAILED); }
#if defined(NR_NEXUS_DEV_CONTROL)
    try { ObserveEditPresent(&present, swapchain, 1, interval, flags); }
    catch (...) { edit_fg_observation::Stop("observation_failed"); }
#endif
    if (present.service_owned) ++proxy_depth;
    const HRESULT status = PresentWithOrdinaryOffTurn(&present, [&] {
      return reinterpret_cast<PresentFn>(proxies[Index].real[0])(swapchain, interval, flags);
    });
    const int64_t presented_ns = output_framerate::NowNs();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (present.edit_fg_ticket.call_id != 0) {
      present.edit_fg_return_ns = edit_fg_observation::NowNs();
    }
#endif
    if (present.service_owned) --proxy_depth;
    try { EndPresent(&present, status, presented_ns); } catch (...) { PublishResult(Result::FAILED); }
    bridge_present.Finish(status);
    return status;
  }
  static HRESULT STDMETHODCALLTYPE Present1(IDXGISwapChain1* swapchain, UINT interval, UINT flags,
                                            const DXGI_PRESENT_PARAMETERS* parameters) {
    if (proxy_entry_depth != 0) {
      const OrdinaryOffTurnScope nested(swapchain, flags, {.present1 = true, .parameters = parameters});
      if (auto* reverse = D3D12ProxyPresentObservation::current; reverse != nullptr
          && (BridgeSourcePresent::current != nullptr || Identity(swapchain) != reverse->mapping.proxy)) {
        reverse->mapping.failure = "multiple_proxy_presents";
      }
      return reinterpret_cast<Present1Fn>(proxies[Index].real[1])(swapchain, interval, flags, parameters);
    }
    const ProxyEntryScope entry;
    BridgeProxyPresent bridge_present(swapchain, flags);
    PresentFrame present;
    try { present = BeginPresent(swapchain, flags, {.present1 = true, .parameters = parameters}); } catch (...) { PublishResult(Result::FAILED); }
#if defined(NR_NEXUS_DEV_CONTROL)
    try { ObserveEditPresent(&present, swapchain, 2, interval, flags); }
    catch (...) { edit_fg_observation::Stop("observation_failed"); }
#endif
    if (present.service_owned) ++proxy_depth;
    const HRESULT status = PresentWithOrdinaryOffTurn(&present, [&] {
      return reinterpret_cast<Present1Fn>(proxies[Index].real[1])(swapchain, interval, flags, parameters);
    });
    const int64_t presented_ns = output_framerate::NowNs();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (present.edit_fg_ticket.call_id != 0) {
      present.edit_fg_return_ns = edit_fg_observation::NowNs();
    }
#endif
    if (present.service_owned) --proxy_depth;
    try { EndPresent(&present, status, presented_ns); } catch (...) { PublishResult(Result::FAILED); }
    bridge_present.Finish(status);
    return status;
  }
  static HRESULT STDMETHODCALLTYPE Resize(IDXGISwapChain* swapchain, UINT count, UINT width, UINT height,
                                          DXGI_FORMAT format, UINT flags) {
    try { BeforeResize(swapchain); } catch (...) { PublishResult(Result::FAILED); }
    return reinterpret_cast<ResizeFn>(proxies[Index].real[2])(swapchain, count, width, height, format, flags);
  }
  static HRESULT STDMETHODCALLTYPE Resize1(IDXGISwapChain3* swapchain, UINT count, UINT width, UINT height,
                                           DXGI_FORMAT format, UINT flags, const UINT* masks, IUnknown* const* queues) {
    try { BeforeResize(swapchain); } catch (...) { PublishResult(Result::FAILED); }
    return reinterpret_cast<Resize1Fn>(proxies[Index].real[3])(swapchain, count, width, height, format, flags, masks, queues);
  }
  static HRESULT STDMETHODCALLTYPE Color(IDXGISwapChain3* swapchain, DXGI_COLOR_SPACE_TYPE color) {
    const auto status = reinterpret_cast<ColorFn>(proxies[Index].real[4])(swapchain, color);
    if (SUCCEEDED(status)) {
      const auto identity = Identity(swapchain);
      std::unique_lock lock(state.mutex);
      for (const auto& [handle, context] : state.contexts) {
        if (context->proxy_identity == identity) {
          if (context->color_space != color) ReleaseFrames(context.get());
          context->color_space = color;
        }
      }
      lock.unlock();
      ReconcileNrService();
    }
    return status;
  }
};

template <size_t Index>
inline std::array<void*, 5> ProxyDetours() {
  return {reinterpret_cast<void*>(&ProxyHooks<Index>::Present), reinterpret_cast<void*>(&ProxyHooks<Index>::Present1),
      reinterpret_cast<void*>(&ProxyHooks<Index>::Resize), reinterpret_cast<void*>(&ProxyHooks<Index>::Resize1),
      reinterpret_cast<void*>(&ProxyHooks<Index>::Color)};
}

inline bool InstallProxy(IUnknown* object, HMODULE sdk_module) {
  ComPtr<IDXGISwapChain3> proxy;
  if (object == nullptr || FAILED(object->QueryInterface(IID_PPV_ARGS(&proxy)))) return false;
  auto** table = *reinterpret_cast<void***>(proxy.Get());
  const std::array<void*, 5> targets{table[8], table[22], table[13], table[39], table[38]};
  std::unique_lock install(install_mutex);
  for (size_t index = 0; index < proxies.size(); ++index) {
    auto& slot = proxies[index];
    if (slot.installed) {
      if (slot.records[0].target == targets[0]) return slot.complete;
      continue;
    }
    // Install inside OptiScaler's later FGPresent detour. Attaching for the
    // first time over an existing detour would run before its final submits.
    // Public COM method code may have a linker thunk within the SDK image;
    // a jump outside that image cannot establish this boundary.
    for (size_t method : {size_t{0}, size_t{1}}) {
      auto* code = static_cast<uint8_t*>(targets[method]);
      for (size_t hop = 0; hop < 4; ++hop) {
        uint8_t bytes[6] = {};
        if (!detour_guard::ReadCode(code, bytes, sizeof(bytes))) return false;
        HMODULE owner = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(code), &owner) || owner != sdk_module) return false;
        if (bytes[0] == 0xe9) {
          int32_t displacement = 0;
          std::memcpy(&displacement, bytes + 1, sizeof(displacement));
          code += 5 + displacement;
        } else if (bytes[0] == 0xeb) {
          code += 2 + static_cast<int8_t>(bytes[1]);
        } else if (bytes[0] == 0xff && bytes[1] == 0x25) {
          return false;
        } else {
          break;
        }
        if (hop == 3) return false;
      }
    }
    slot.real = targets;
    const auto detours = (index == 0 ? ProxyDetours<0>() : index == 1 ? ProxyDetours<1>()
        : index == 2 ? ProxyDetours<2>() : ProxyDetours<3>());
    std::array<detour_guard::Hook, 5> hooks;
    for (size_t i = 0; i < hooks.size(); ++i) hooks[i] = {
        .name = "XeFG proxy", .real = &slot.real[i], .detour = detours[i], .record = &slot.records[i]};
    size_t failed = 0;
    const auto attached = detour_guard::AttachAll(hooks, &failed);
    slot.installed = attached != 0;
    slot.complete = attached == hooks.size();
    return slot.complete;
  }
  return false;
}

inline constexpr std::array EXPORTS{
    "xefgSwapChainD3D12InitFromSwapChain", "xefgSwapChainD3D12InitFromSwapChainDesc",
    "xefgSwapChainD3D12GetSwapChainPtr", "xefgSwapChainD3D12TagFrameResource", "xefgSwapChainTagFrameConstants",
    "xefgSwapChainSetPresentId", "xefgSwapChainSetEnabled", "xefgSwapChainSetUiCompositionState", "xefgSwapChainDestroy",
    "xefgSwapChainSetNumInterpolatedFrames"
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
    , "xefgSwapChainEnableDebugFeature"
#endif
    , "xefgSwapChainSetLatencyReduction"
};
inline constexpr size_t LATENCY_BIND = EXPORTS.size() - 1;
struct SdkSlot {
  HMODULE module = nullptr;
  std::array<void*, EXPORTS.size()> real{};
  std::array<detour_guard::Record, EXPORTS.size()> records;
  bool installed = false;
  bool complete = false;
};
inline std::array<SdkSlot, 2> modules;

// All accesses to the list are serialized by state.mutex. Multiple FG
// contexts can share one latency provider; only the last may release it.
inline GameLatency UnbindLatencyLocked(size_t index) {
  auto& bindings = state.latency_bindings;
  const auto old = bindings[index].latency;
  if (index + 1 < bindings.size()) bindings[index] = std::move(bindings.back());
  bindings.pop_back();
  if (old.destroy != nullptr) {
    for (auto& active : bindings) {
      if (active.latency.handle != old.handle) continue;
      active.latency.destroy = old.destroy;
      return {};
    }
  }
  return old;
}

inline GameLatency BindLatencyLocked(void* generator, void* latency) {
  auto& bindings = state.latency_bindings;
  GameLatency retired;
  for (size_t i = 0; i < bindings.size(); ++i) {
    const auto& current = bindings[i];
    if (current.generator != generator) continue;
    if (current.latency.handle == latency) return {};
    retired = UnbindLatencyLocked(i);
    break;
  }
  if (latency != nullptr) bindings.push_back({generator, {latency}});
  return retired;
}

struct LatencySlot {
  HMODULE module = nullptr;
  void* destroy = nullptr;
  detour_guard::Record record{};
};
inline std::array<LatencySlot, 2> latency_modules{};

template <size_t Index>
inline int32_t DestroyGameLatency(void* handle) {
  const auto destroy = reinterpret_cast<GameLatency::Destroy>(latency_modules[Index].destroy);
  if (handle != nullptr) {
    std::unique_lock lock(state.mutex);
    GameLatency* dependent = nullptr;
    for (auto& binding : state.latency_bindings) {
      if (binding.latency.handle != handle) continue;
      if (binding.latency.destroy != nullptr) return -8;  // XELL_RESULT_ERROR_INVALID_CONTEXT
      dependent = &binding.latency;
    }
    if (dependent != nullptr) {
      dependent->destroy = destroy;
      return 0;
    }
  }
  return destroy(handle);
}

inline void* LatencyDetour(size_t index) {
  return index == 0 ? reinterpret_cast<void*>(&DestroyGameLatency<0>) : reinterpret_cast<void*>(&DestroyGameLatency<1>);
}

// Install only against an already loaded public XeLL peer of the game SDK.
// The private XeMFG runtime has its own owner and teardown order.
inline void ObserveGameLatency(HMODULE sdk) {
  wchar_t path[32768]{};
  const auto length = GetModuleFileNameW(sdk, path, static_cast<DWORD>(std::size(path)));
  if (length == 0 || length >= std::size(path)) return;
  const auto* slash = std::wcsrchr(path, L'\\');
  if (slash == nullptr) return;
  const auto peer = std::wstring(path, slash - path + 1) + L"libxell.dll";
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(0, peer.c_str(), &module)) return;
  const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> reference(module, FreeLibrary);
  const auto destroy = GetProcAddress(module, "xellDestroyContext");
  if (destroy == nullptr || GetProcAddress(module, "xellGetVersion") == nullptr) return;
  std::unique_lock install(install_mutex);
  if (stopped.load() || module == standalone_images.latency_image
      || _wcsicmp(standalone_images.latency.c_str(), peer.c_str()) == 0) return;
  for (size_t i = 0; i < latency_modules.size(); ++i) {
    auto& slot = latency_modules[i];
    if (slot.module == module) return;
    if (slot.module != nullptr) continue;
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(module), &pinned)) return;
    slot.destroy = reinterpret_cast<void*>(destroy);
    const std::array hooks{detour_guard::Hook{.name = "xellDestroyContext", .real = &slot.destroy,
        .detour = LatencyDetour(i), .record = &slot.record}};
    size_t failed = 0;
    if (detour_guard::AttachAll(hooks, &failed) == 1) slot.module = module;
    return;
  }
}

template <size_t Index>
struct SdkHooks {
  static int32_t BindLatency(void* handle, void* latency) {
    auto& slot = modules[Index];
    const auto result = reinterpret_cast<int32_t (*)(void*, void*)>(slot.real[LATENCY_BIND])(handle, latency);
    if (result != 0 || handle == nullptr || slot.real[8] == nullptr || stopped.load() || !PinRuntimeCallback()) return result;
    if (latency != nullptr && slot.module != nullptr) ObserveGameLatency(slot.module);
    std::unique_lock lock(state.mutex);
    const auto retired = BindLatencyLocked(handle, latency);
    lock.unlock();
    retired.Finish();
    return result;
  }

  static int32_t Init(void* handle, ID3D12CommandQueue* queue, const abi::Init* parameters) {
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
    const std::lock_guard present_probe_lifecycle(xefg_present_probe::lifecycle_mutex);
    xefg_present_probe::InitScope present_probe_init(static_cast<uint32_t>(Index),
        modules[Index].module, handle, nullptr, nullptr,
        (parameters != nullptr ? parameters->application_swapchain : nullptr));
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
    const std::lock_guard probe_lifecycle(fg_output_probe::xefg_lifecycle_mutex);
    const fg_output_probe::XefgInitScope probe_init(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(handle));
    if (probe_init.owner && !stopped.load()) {
      fg_output_probe::BeginXefg(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(modules[Index].module),
          reinterpret_cast<uintptr_t>(handle));
    }
#endif
    if (!stopped.load()) PinRuntimeCallback();
    const auto declaration = InvalidateBridgeOff(handle, "context_initializing", ReceiverOperation::INITIALIZE);
    ApplicationBinding application;
    if (!stopped.load() && parameters && modules[Index].complete) application.Capture(parameters->application_swapchain);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (parameters && game_input.load()) {
      char message[224];
      std::snprintf(message, sizeof(message), "XeFG input bind: context=%p queue=%p app=%p native=%llx device=%p",
          handle, static_cast<void*>(queue), static_cast<void*>(parameters->application_swapchain),
          static_cast<unsigned long long>(application.identity), static_cast<void*>(application.device12.Get()));
      LogDiagnostic(message);
    }
#endif
    const auto status = reinterpret_cast<int32_t (*)(void*, ID3D12CommandQueue*, const abi::Init*)>(modules[Index].real[0])(
        handle, queue, parameters);
    if (status == 0 && modules[Index].complete && !stopped.load()) {
      try {
        Initialize(handle, queue, parameters, modules[Index].module, "Init", InitCallerIsOpti(_ReturnAddress())
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
                   , (probe_init.owner ? static_cast<uint32_t>(Index) : UINT32_MAX)
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
                   , present_probe_init.serial
#endif
                   , std::move(application));
      } catch (...) { PublishResult(Result::FAILED); }
    }
    FinishReceiverChange(handle, declaration);
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
    if (probe_init.owner) {
      fg_output_probe::FinishXefgInit(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(handle), status);
    }
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
    present_probe_init.Finish(status);
#endif
    return status;
  }
  static int32_t InitDesc(void* handle, HWND window, const DXGI_SWAP_CHAIN_DESC1* description,
                          const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, ID3D12CommandQueue* queue,
                          IDXGIFactory2* factory, const abi::Init* parameters) {
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
    const std::lock_guard present_probe_lifecycle(xefg_present_probe::lifecycle_mutex);
    xefg_present_probe::InitScope present_probe_init(static_cast<uint32_t>(Index),
        modules[Index].module, handle, factory, window,
        (parameters != nullptr ? parameters->application_swapchain : nullptr));
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
    const std::lock_guard probe_lifecycle(fg_output_probe::xefg_lifecycle_mutex);
    const fg_output_probe::XefgInitScope probe_init(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(handle));
    if (probe_init.owner && !stopped.load()) {
      fg_output_probe::BeginXefg(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(modules[Index].module),
          reinterpret_cast<uintptr_t>(handle));
    }
#endif
    if (!stopped.load()) PinRuntimeCallback();
    const auto declaration = InvalidateBridgeOff(handle, "context_initializing", ReceiverOperation::INITIALIZE);
    const auto status = reinterpret_cast<int32_t (*)(void*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, ID3D12CommandQueue*, IDXGIFactory2*, const abi::Init*)>(modules[Index].real[1])(
        handle, window, description, fullscreen, queue, factory, parameters);
    if (status == 0 && modules[Index].complete && !stopped.load()) {
      try {
        Initialize(handle, queue, parameters, modules[Index].module, "InitDesc", InitCallerIsOpti(_ReturnAddress())
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
                   , (probe_init.owner ? static_cast<uint32_t>(Index) : UINT32_MAX)
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
                   , present_probe_init.serial
#endif
                   , ApplicationBinding{.window = window});
      } catch (...) { PublishResult(Result::FAILED); }
    }
    FinishReceiverChange(handle, declaration);
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
    if (probe_init.owner) {
      fg_output_probe::FinishXefgInit(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(handle), status);
    }
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
    present_probe_init.Finish(status);
#endif
    return status;
  }
  static int32_t GetSwapchain(void* handle, REFIID iid, void** output) {
    const bool pinned = !stopped.load() && PinRuntimeCallback();
    std::optional<uint64_t> receiver_read_lifecycle;
    const auto declaration = InvalidateBridgeOff(handle, "proxy_observation_changed", ReceiverOperation::GET_SWAPCHAIN,
                                                  &receiver_read_lifecycle);
    const auto status = reinterpret_cast<int32_t (*)(void*, REFIID, void**)>(modules[Index].real[2])(handle, iid, output);
    if (status == 0 && output != nullptr && *output != nullptr && !stopped.load()) {
      try {
        auto* const returned = static_cast<IUnknown*>(*output);
        const auto identity = Identity(returned);
        auto* const native_receiver = renodx::utils::directx::NativeIdentity(returned);
        const auto receiver_identity = reinterpret_cast<uintptr_t>(native_receiver);
#if defined(NR_NEXUS_DEV_CONTROL)
        if (game_input.load()) {
          char message[192];
          std::snprintf(message, sizeof(message), "XeFG input receiver: context=%p proxy=%p native=%llx",
                        handle, *output, static_cast<unsigned long long>(receiver_identity));
          LogDiagnostic(message);
        }
#endif
        ComPtr<IDXGISwapChain1> receiver;
        HWND window = nullptr;
        if (receiver_identity != 0 && SUCCEEDED(returned->QueryInterface(IID_PPV_ARGS(&receiver))) && receiver != nullptr) {
          if (FAILED(receiver->GetHwnd(&window))) window = nullptr;
        }
        // A successful SDK query alone does not identify a new window receiver.
        if (window != nullptr) {
          std::shared_ptr<ReceiverLifetime> attach;
          {
            std::unique_lock lock(state.mutex);
            if (const auto it = state.contexts.find(handle); it != state.contexts.end()
                && receiver_read_lifecycle && it->second->receiver_lifecycle == *receiver_read_lifecycle
                && declaration > it->second->completed_receiver_read && !stopped.load()) {
              auto& context = *it->second;
              // The SDK receipt still establishes the receiver if its lifetime
              // notification or Present hook cannot be installed.
              context.completed_receiver_read = declaration;
              if (context.observed_receiver_identity != receiver_identity) context.observed_receiver_lifetime.reset();
              context.observed_receiver_identity = receiver_identity;
              context.observed_receiver_window = window;
              if (pinned) {
                try {
                  auto& known = state.receiver_lifetimes[receiver_identity];
                  auto lifetime = known.lock();
                  if (lifetime == nullptr || lifetime->notice == ReceiverLifetime::Notice::UNAVAILABLE || lifetime->Released()) {
                    lifetime = std::make_shared<ReceiverLifetime>();
                    known = lifetime;
                    attach = lifetime;
                  }
                  context.observed_receiver_lifetime = std::move(lifetime);
                } catch (...) {
                  // The receiver identity remains valid without a notification.
                }
              }
            }
          }
          if (attach != nullptr) {
            ComPtr<IDXGIObject> owner;
            ComPtr<IUnknown> notice;
            notice.Attach(new (std::nothrow) ReceiverLifetimeNotice(attach));
            const bool installed = notice != nullptr && SUCCEEDED(native_receiver->QueryInterface(IID_PPV_ARGS(&owner)))
                && owner != nullptr && owner->SetPrivateDataInterface(ReceiverLifetimeNotice::PRIVATE_DATA, notice.Get()) == S_OK;
            std::unique_lock lock(state.mutex);
            attach->notice = (installed ? ReceiverLifetime::Notice::ATTACHED : ReceiverLifetime::Notice::UNAVAILABLE);
          }
        }
        if (!InstallProxy(static_cast<IUnknown*>(*output), modules[Index].module)) {
          reshade::log::message(reshade::log::level::warning,
              "DLSS5 FG: SDK proxy boundary unavailable; frame remains unserved");
          return status;
        }
        ComPtr<IDXGISwapChain3> swapchain;
        ComPtr<ID3D12Resource> backbuffer;
        uint32_t backbuffer_index = UINT32_MAX;
        if (SUCCEEDED(static_cast<IUnknown*>(*output)->QueryInterface(IID_PPV_ARGS(&swapchain)))) {
          backbuffer_index = swapchain->GetCurrentBackBufferIndex();
          swapchain->GetBuffer(backbuffer_index, IID_PPV_ARGS(&backbuffer));
        }
        const auto backbuffer_identity = reinterpret_cast<uintptr_t>(
            renodx::utils::directx::NativeIdentity(backbuffer.Get()));
        BridgeDeviceObservation device_observation;
        auto device11 = BridgeDeviceIdentity(static_cast<IUnknown*>(*output), &device_observation);
        const bool proxy_ready = BridgeDeviceCaptureReady(device_observation, device11.Get(), false);
        ComPtr<IUnknown> retired_device11;
        {
          std::unique_lock lock(state.mutex);
          if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
            if (it->second->bridge_declaration == declaration) {
              if (it->second->proxy_identity != 0 && it->second->proxy_identity != identity) {
                it->second->backbuffers = {};
                ReleaseFrames(it->second.get());
              }
              it->second->proxy_identity = identity;
              if (backbuffer_identity != 0 && backbuffer_index < it->second->backbuffers.size()) {
                it->second->backbuffers[backbuffer_index] = backbuffer_identity;
              }
              RegisterOutput(it->second.get());
              retired_device11 = std::move(it->second->bridge_proxy_device11);
              it->second->bridge_proxy_device11 = std::move(device11);
              it->second->bridge_proxy_observation = device_observation;
              it->second->bridge_proxy_ready = proxy_ready;
            } else {
              it->second->bridge_off_observed = false;
              it->second->bridge_proxy_ready = false;
              it->second->bridge_off_reason = "proxy_changed_during_observation";
              it->second->bridge_declaration = ++state.bridge_declaration;
            }
          }
        }
        RefreshOwnership();
        ReconcileNrService();
      } catch (...) { PublishResult(Result::FAILED); }
    }
    return status;
  }
  static std::optional<uint32_t> InputFlags(void* handle) {
    const auto lease = input::route.Current();
    if (lease.source != input::Source::XESS_FG || lease.context != reinterpret_cast<uintptr_t>(handle)) return {};
    std::shared_lock lock(state.mutex);
    auto it = state.contexts.find(handle);
    if (it == state.contexts.end() || it->second->enabled) return {};
    return it->second->init.flags;
  }

  static int32_t Resource(void* handle, ID3D12CommandList* list, uint32_t id, const abi::Resource* data) {
    if (!stopped.load()) PinRuntimeCallback();
    if (const auto* input = game_input.load(); input && data) {
#if defined(NR_NEXUS_DEV_CONTROL)
      ++input_trace.tags;
#endif
      if (const auto flags = InputFlags(handle)) {
        // The game's SDK proxy remains responsible for application status.
        // Our native batch owns the only copies; skip the legacy NR service.
        const auto status = reinterpret_cast<int32_t (*)(void*, ID3D12CommandList*, uint32_t, const abi::Resource*)>(
            modules[Index].real[3])(handle, list, id, data);
#if defined(NR_NEXUS_DEV_CONTROL)
        input_trace.resource_result = status;
#endif
        if (status == 0) {
          try { input->tag(handle, list, id, *data, *flags); } catch (...) { PublishResult(Result::FAILED); }
        }
        return status;
      }
    }
    std::shared_ptr<Context> context;
    std::shared_ptr<Frame> frame;
    TaggedResource tagged;
    abi::Resource replacement{};
    const abi::Resource* forwarded = data;
    bool omitted = false;
    bool need_tag_device = false;
    try {
      // Only AUTO without UI composition may omit the optional color. NR Off
      // always forwards it; a frame tagged before NR resumes must remain
      // unprocessed because the SDK may already own an ONLY_NOW color copy.
      if (Requested()
          && !stopped.load(std::memory_order_acquire)
          && data != nullptr && data->type == 0 && data->resource != nullptr
          && (data->validity == 0 || (data->validity == 1 && list != nullptr))) {
        std::shared_lock lock(state.mutex);
        if (const auto it = state.contexts.find(handle); it != state.contexts.end()
            && it->second->omit_optional_hudless && it->second->enabled && !it->second->ui_composition) {
          const auto description = data->resource->GetDesc();
          const auto tagged_frame = it->second->frames.find(id);
          const bool already_forwarded = tagged_frame != it->second->frames.end()
              && (tagged_frame->second->resources[0].resource != nullptr || tagged_frame->second->rejected);
          if (!already_forwarded && description.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
              && description.DepthOrArraySize == 1 && description.SampleDesc.Count == 1
              && data->size.x != 0 && data->size.y != 0
              && uint64_t{data->base.x} + data->size.x <= description.Width
              && uint64_t{data->base.y} + data->size.y <= description.Height) {
            it->second->interval_hudless_blocked.fetch_add(1, std::memory_order_relaxed);
            omitted = true;
          }
        }
      }
      if (omitted) {
        TraceResourceContract(handle, list, id, data, nullptr, false, 0);
        return 0;
      }
      if (data != nullptr && (Requested() || data->type == 0)) {
        {
          std::unique_lock lock(state.mutex);
          if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
            context = it->second;
            need_tag_device = context->proxy_recording_device == nullptr;
            frame = GetFrame(context.get(), id);
            if (frame != nullptr && !Requested()) frame->rejected = true;
          }
        }
        if (Requested() && frame != nullptr && data->type >= 0 && data->type < 4 && data->resource != nullptr
            && (data->validity == 0 || data->validity == 1)) {
          tagged.data = *data;
          tagged.resource = data->resource;
          const auto description = data->resource->GetDesc();
          if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || description.DepthOrArraySize != 1
              || description.SampleDesc.Count != 1 || data->size.x == 0 || data->size.y == 0
              || uint64_t{data->base.x} + data->size.x > description.Width
              || uint64_t{data->base.y} + data->size.y > description.Height) {
            tagged.resource.Reset();
          } else if (data->validity == 1) {
            ComPtr<ID3D12GraphicsCommandList> graphics;
            const auto prepare = prepare_capture.load(std::memory_order_acquire);
            if (list != nullptr && SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&graphics)))
                && prepare != nullptr && prepare(graphics.Get())) {
              tagged.copy = AcquireSurface(context, description);
            }
            if (tagged.copy != nullptr) {
              {
                std::unique_lock lock(state.mutex);
                frame->captures.push_back(tagged.copy);
              }
              // Retention is registered before recording. If a later SDK tag
              // fails, these GPU operands still belong to the original list.
              // Guide snapshots belong to this SDK context, not the NR
              // Provider. Color/UI captures retain the conservative gate.
              submission::SetRecordingOwner(graphics.Get(), submission::RecordingOwner::kBorrowedGame, true);
              submission::TrackUse(graphics.Get(), tagged.copy->texture.Get(),
                  (data->type == 1 || data->type == 2
                      ? submission::UseKind::kIndependentGuide : submission::UseKind::kUnknown));
              std::array<D3D12_RESOURCE_BARRIER, 2> barriers{};
              for (auto& barrier : barriers) {
                barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                barrier.Transition.Subresource = 0;
              }
              barriers[0].Transition.pResource = data->resource;
              barriers[0].Transition.StateBefore = data->state;
              barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
              barriers[1].Transition.pResource = tagged.copy->texture.Get();
              barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
              barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
              if (data->state != D3D12_RESOURCE_STATE_COPY_SOURCE) graphics->ResourceBarrier(1, &barriers[0]);
              graphics->ResourceBarrier(1, &barriers[1]);
              D3D12_TEXTURE_COPY_LOCATION source{};
              source.pResource = data->resource;
              source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
              D3D12_TEXTURE_COPY_LOCATION destination{};
              destination.pResource = tagged.copy->texture.Get();
              destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
              graphics->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
              for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
              if (data->state != D3D12_RESOURCE_STATE_COPY_SOURCE) graphics->ResourceBarrier(1, &barriers[0]);
              graphics->ResourceBarrier(1, &barriers[1]);
              tagged.resource = tagged.copy->texture;
              tagged.data.resource = tagged.resource.Get();
              tagged.data.state = D3D12_RESOURCE_STATE_COMMON;
              tagged.data.validity = 0;
              if (data->type == 0) {
                // The SDK must consume the owned color after late NR, rather
                // than its earlier private ONLY_NOW copy of unprocessed color.
                replacement = tagged.data;
                forwarded = &replacement;
              }
            } else {
              tagged.resource.Reset();
            }
          }
        }
      }
      if (tagged.resource != nullptr && need_tag_device && list != nullptr) {
        ComPtr<ID3D12Device> face;
        if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&face)))
            && renodx::utils::directx::SameNativeObject(face.Get(), context->device.Get())) {
          auto* native_face = face.Get();
          if (renodx::utils::directx::NativeFromReShadeProxy(&native_face)) {
            tagged.recording_device = std::move(face);
          } else {
            tagged.native_recording_device = std::move(face);
          }
        }
      }
    } catch (...) { tagged.resource.Reset(); PublishResult(Result::FAILED); }
#if defined(NR_NEXUS_DEV_CONTROL)
    edit_fg_observation::Ticket edit_fg_ticket;
    try {
      if (const auto generation = edit_fg_observation::CaptureGeneration(); generation != 0) {
        edit_fg_observation::XefgTagObservation observation{
            .sdk_slot = static_cast<uint32_t>(Index), .sdk_context = reinterpret_cast<uintptr_t>(handle), .present_id = id,
            .recording = {.raw = reinterpret_cast<uintptr_t>(list)}};
        {
          std::shared_lock lock(state.mutex);
          if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
            observation.context_identity = reinterpret_cast<uintptr_t>(it->second.get());
            observation.epoch = it->second->epoch;
            observation.generation = it->second->fg_environment_generation;
            observation.ui_mode = static_cast<uint32_t>(it->second->init.ui_mode);
            observation.ui_composition = it->second->ui_composition;
          }
        }
        if (forwarded != nullptr) {
          observation.type = forwarded->type;
          observation.validity = forwarded->validity;
          observation.resource.raw = reinterpret_cast<uintptr_t>(forwarded->resource);
          observation.base_x = forwarded->base.x;
          observation.base_y = forwarded->base.y;
          observation.width = forwarded->size.x;
          observation.height = forwarded->size.y;
          observation.resource_state = static_cast<uint32_t>(forwarded->state);
          if ((forwarded->type == 0 || forwarded->type == 3) && forwarded->resource != nullptr
              && (forwarded->validity == 0 || forwarded->validity == 1)) {
            observation.resource = edit_fg_observation::ObserveResource(forwarded->resource);
            if (forwarded->validity == 1 && list != nullptr) {
              ComPtr<ID3D12GraphicsCommandList> graphics;
              if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&graphics)))) {
                observation.recording = edit_fg_observation::ObserveRecording(graphics.Get());
                observation.recording.raw = reinterpret_cast<uintptr_t>(list);
              }
            }
          }
        }
        edit_fg_ticket = edit_fg_observation::Record(generation,
            {.kind = edit_fg_observation::Kind::XEFG_TAG_ENTRY, .xefg_tag = observation});
      }
    } catch (...) {
      edit_fg_observation::Stop("observation_failed");
    }
#endif
    const auto status = reinterpret_cast<int32_t (*)(void*, ID3D12CommandList*, uint32_t, const abi::Resource*)>(
        modules[Index].real[3])(handle, list, id, forwarded);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (edit_fg_ticket.call_id != 0) {
      const auto edit_fg_return_ns = edit_fg_observation::NowNs();
      edit_fg_observation::RecordResult(edit_fg_ticket, status, edit_fg_return_ns);
    }
#endif
    TraceResourceContract(handle, list, id, data, forwarded, true, status);
    if (data != nullptr && data->type == 0) {
      std::shared_lock lock(state.mutex);
      if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
        it->second->interval_hudless_sdk_calls.fetch_add(1, std::memory_order_relaxed);
        if (status == 0) it->second->interval_hudless_sdk_success.fetch_add(1, std::memory_order_relaxed);
      }
    }
    try {
      const auto* source = BridgeSourcePresent::current;
      const bool temporal_tag = source != nullptr && (source->root->temporal_feeding || source->root->temporal_fed)
          && source->root->temporal_access.context == reinterpret_cast<uintptr_t>(handle);
      if (!temporal_tag && status == 0 && data != nullptr && data->resource != nullptr
          && (data->type == 1 || data->type == 2) && data->size.x != 0 && data->size.y != 0) {
        std::unique_lock lock(state.mutex);
        if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
          if (it->second->source_native_guide_id != id) {
            it->second->source_native_guide_id = id;
            it->second->source_native_guides = 0;
          }
          it->second->source_native_guides |= static_cast<uint8_t>(1u << (data->type - 1));
        }
      }
      if (frame != nullptr && data != nullptr) {
        std::unique_lock lock(state.mutex);
        if (data->type == 4 && status == 0) {
          frame->region = *data;
          frame->has_region = true;
        } else if (data->type >= 0 && data->type < 4) {
          if (status == 0 && tagged.resource != nullptr) {
            frame->resources[data->type] = std::move(tagged);
          } else {
            frame->rejected = true;
          }
        }
        if (tagged.copy != nullptr) tagged.copy->reserved = false;
      }
    } catch (...) { PublishResult(Result::FAILED); }
    return status;
  }
  static int32_t Constants(void* handle, uint32_t id, const abi::Constants* data) {
    if (!stopped.load()) PinRuntimeCallback();
#if defined(NR_NEXUS_DEV_CONTROL)
    uint64_t edit_fg_generation = 0;
    edit_fg_observation::XefgConstantsObservation observation;
    try {
      edit_fg_generation = edit_fg_observation::CaptureGeneration();
      if (edit_fg_generation != 0) {
        observation = {.sdk_slot = static_cast<uint32_t>(Index), .sdk_context = reinterpret_cast<uintptr_t>(handle),
            .present_id = id, .frame_time_ms = data != nullptr ? data->frame_time_ms : 0.f,
            .has_frame_time = data != nullptr};
        std::shared_lock lock(state.mutex);
        if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
          observation.context_identity = reinterpret_cast<uintptr_t>(it->second.get());
          observation.epoch = it->second->epoch;
        }
      }
    } catch (...) {
      edit_fg_generation = 0;
      edit_fg_observation::Stop("observation_failed");
    }
#endif
    const auto status = reinterpret_cast<int32_t (*)(void*, uint32_t, const abi::Constants*)>(modules[Index].real[4])(
        handle, id, data);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (game_input.load()) {
      ++input_trace.constants;
      input_trace.constants_result = status;
    }
#endif
    if (const auto* input = game_input.load(); input && data && status == 0) {
      if (const auto flags = InputFlags(handle)) {
        try { input->constants(handle, id, *data, *flags); } catch (...) { PublishResult(Result::FAILED); }
        return status;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (edit_fg_generation != 0) {
      const auto returned_ns = edit_fg_observation::NowNs();
      try {
        edit_fg_observation::Record(edit_fg_generation, {.kind = edit_fg_observation::Kind::XEFG_CONSTANTS,
            .api_return_ns = returned_ns, .api_result = status, .xefg_constants = observation});
      } catch (...) {
        edit_fg_observation::Stop("observation_failed");
      }
    }
#endif
    if (Requested() && data != nullptr) {
      try {
        std::unique_lock lock(state.mutex);
        if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
          if (const auto frame = GetFrame(it->second.get(), id)) {
            frame->has_constants = status == 0;
            if (status == 0) frame->constants = *data;
          }
        }
      } catch (...) { PublishResult(Result::FAILED); }
    }
    return status;
  }
  static int32_t PresentId(void* handle, uint32_t id) {
    if (!stopped.load()) PinRuntimeCallback();
    const auto status = reinterpret_cast<int32_t (*)(void*, uint32_t)>(modules[Index].real[5])(handle, id);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (game_input.load()) {
      ++input_trace.presents;
      input_trace.present_result = status;
      input_trace.present_id = id;
    }
#endif
    if (const auto* input = game_input.load(); input && status == 0) {
      try { input->present(handle, id); } catch (...) { PublishResult(Result::FAILED); }
    }
    if (status == 0) {
      std::unique_lock lock(state.mutex);
      if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
        it->second->present_id = id;
        it->second->fresh_id = true;
      }
    }
    return status;
  }
  static int32_t Enable(void* handle, uint32_t enabled) {
    if (!stopped.load()) PinRuntimeCallback();
    std::shared_ptr<Context> attempt;
    input::Lease ticket;
    const bool intended = enabled != 0;
    uint64_t declaration = 0;
    uint64_t epoch = 0;
    uintptr_t device11 = 0;
    uintptr_t device12 = 0;
    uintptr_t proxy = 0;
    bool uses_source_link = false;
    bool overlapping_enable = false;
    uint64_t link_generation = 0;
    BridgeSourceIdentity linked_source;
#if defined(NR_NEXUS_DEV_CONTROL)
    uintptr_t source_swapchain = 0;
    uint64_t source_swapchain_generation = 0;
    uint64_t initial_link_generation = 0;
#endif
    {
      std::unique_lock lock(state.mutex);
      if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
        attempt = it->second;
        attempt->bridge_off_observed = false;
        attempt->ordinary_off_epoch = 0;
        attempt->bridge_before_observation = {};
        attempt->bridge_after_observation = {};
        attempt->bridge_off_reason = "set_enabled_in_flight";
        declaration = attempt->bridge_declaration = ++state.bridge_declaration;
        epoch = attempt->epoch;
        proxy = attempt->proxy_identity;
#if defined(NR_NEXUS_DEV_CONTROL)
        source_swapchain = attempt->bridge_source_swapchain;
        source_swapchain_generation = attempt->bridge_source_generation;
        initial_link_generation = attempt->bridge_link_generation;
#endif
        overlapping_enable = ++attempt->bridge_enable_inflight > 1;
        const auto window = attempt->game_input_window ? attempt->game_input_window : attempt->observed_receiver_window;
        if (window && game_input.load() && !attempt->opti_init_origin && !attempt->bridge_application_device11
            && !attempt->bridge_proxy_device11 && !attempt->receiver_changing) {
          ticket = input::route.Begin(input::Source::XESS_FG, reinterpret_cast<uintptr_t>(handle),
                                      reinterpret_cast<uintptr_t>(window));
          if (ticket) enabled = 0;
        }
        if (overlapping_enable) {
          attempt->bridge_enable_ambiguous = true;
        }
        auto* application_device = attempt->bridge_application_device11.Get();
        auto* proxy_device = attempt->bridge_proxy_device11.Get();
        if (application_device == nullptr || proxy_device == nullptr || application_device == proxy_device) {
          device11 = reinterpret_cast<uintptr_t>(application_device != nullptr ? application_device : proxy_device);
        }
        if (BridgeSourceLinkCurrentLocked(*attempt) && attempt->bridge_link_source.device12 != 0
            && attempt->bridge_link_source.device11 == 0 && application_device == nullptr && proxy_device == nullptr) {
          uses_source_link = true;
          linked_source = attempt->bridge_link_source;
          link_generation = attempt->bridge_link_generation;
          device12 = linked_source.device12;
        } else if (BridgeSourceLinkCurrentLocked(*attempt) && device11 != attempt->bridge_link_source.device11
            && (application_device == nullptr
                || reinterpret_cast<uintptr_t>(application_device) == attempt->bridge_link_source.device11)) {
          uses_source_link = true;
          linked_source = attempt->bridge_link_source;
          link_generation = attempt->bridge_link_generation;
          device11 = linked_source.device11;
        }
      }
    }
    const auto observer = (device12 != 0 ? d3d12_source_observer.load(std::memory_order_acquire)
                                         : bridge_source_observer.load(std::memory_order_acquire));
    const auto observed_device = (device12 != 0 ? device12 : device11);
    // The observer may try runtime_mutex; no XeFG state lock crosses it or the SDK.
    const auto before_observation = (observer != nullptr && observed_device != 0 && !stopped.load()
        ? observer(observed_device) : BridgeSourceObservation{});
    const auto before = before_observation.identity;
#if defined(NR_NEXUS_DEV_CONTROL)
    {
      std::unique_lock lock(state.mutex);
      RecordBridgeEventLocked({
          .kind = BridgeEventKind::ENABLE_BEGIN,
          .context_identity = reinterpret_cast<uintptr_t>(attempt.get()),
          .declaration = declaration,
          .epoch = epoch,
          .link_generation = initial_link_generation,
          .source_swapchain = source_swapchain,
          .source_swapchain_generation = source_swapchain_generation,
          .source = before,
          .reason = "set_enabled_in_flight",
          .enabled_request = enabled});
    }
#endif
    const auto status = reinterpret_cast<int32_t (*)(void*, uint32_t)>(modules[Index].real[6])(handle, enabled);
    const auto sdk_return_ns = output_framerate::NowNs();
    const bool service_requested = Requested();
    PresentHandoff transition;
    PresentHandoff last_write;
    bool prepare_enabled = false;
    const auto after_observation = (status == 0 && enabled == 0 && observer != nullptr && observed_device != 0 && !stopped.load()
        ? observer(observed_device) : BridgeSourceObservation{});
    const auto after = after_observation.identity;
    {
      std::unique_lock lock(state.mutex);
      if (attempt != nullptr && attempt->bridge_enable_inflight != 0) {
        --attempt->bridge_enable_inflight;
      }
      const auto it = state.contexts.find(handle);
      const bool same_context = it != state.contexts.end() && it->second == attempt;
      const bool same_contract = same_context && attempt->epoch == epoch && attempt->proxy_identity == proxy;
      const bool ordered = same_contract && attempt->bridge_declaration == declaration
          && attempt->bridge_enable_inflight == 0 && !overlapping_enable;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (game_input.load()) {
        ++input_trace.enables;
        input_trace.requested = intended;
        input_trace.forwarded = enabled;
        input_trace.enable_result = status;
        input_trace.frontend = ticket.frontend;
        input_trace.generation = ticket.generation;
        input_trace.context = reinterpret_cast<uintptr_t>(handle);
        input_trace.ordered = ordered;
      }
#endif
      if (ticket) {
        input::route.Complete(ticket, intended, ordered && status == 0);
      } else if (status == 0 && enabled) {
        input::route.Forget(input::Source::XESS_FG, reinterpret_cast<uintptr_t>(handle));
      }
      const bool current = ordered && attempt->bridge_context_ready && attempt->bridge_proxy_ready
          && (!uses_source_link || (BridgeSourceLinkCurrentLocked(*attempt)
              && attempt->bridge_link_generation == link_generation && attempt->bridge_link_source == linked_source));
      if (status == 0 && same_contract) {
        const bool changed = attempt->enabled != (enabled != 0)
            || (ordered && attempt->bridge_present_fg_on && enabled == 0);
        if (attempt->enabled != (enabled != 0)) {
          ReleaseFrames(attempt.get());
        }
        attempt->enabled = enabled != 0;
        if (ordered) {
          attempt->bridge_enable_ambiguous = false;
          attempt->bridge_present_fg_on = false;
        }
        if (ordered && enabled == 0 && attempt->bridge_context_ready && attempt->bridge_proxy_ready && !stopped.load()) {
          // This output's successful SDK Disable is independent of any SR source.
          attempt->ordinary_off_epoch = attempt->epoch;
        }
        RegisterOutput(attempt.get());
        if (ordered && changed && service_requested) {
          attempt->handoff_frames_left = 32;
          last_write = std::exchange(attempt->last_handoff_write, {});
          transition = {.output = attempt->output_identity, .context = reinterpret_cast<uintptr_t>(handle),
              .context_identity = reinterpret_cast<uintptr_t>(attempt.get()),
              .epoch = attempt->epoch, .declaration = declaration, .sdk_return_ns = sdk_return_ns,
              .reason = (enabled != 0 ? "sdk_enabled" : "sdk_disabled"), .sdk_result = S_OK,
              .status_result = status, .sdk_enabled_at_entry = enabled != 0, .sdk_result_available = true};
        }
        prepare_enabled = ordered && enabled != 0;
      }
      if (same_context) {
        if (attempt->bridge_declaration == declaration) {
          attempt->bridge_before_observation = before_observation;
          attempt->bridge_after_observation = after_observation;
        }
        if (current) {
          const bool source_device_matches = (device12 != 0
              ? before.device11 == 0 && before.device12 == device12
              : before.device12 == 0 && before.device11 == device11);
          const bool unique_source_route = (state.contexts.size() == 1 || (uses_source_link && device12 != 0));
          attempt->bridge_off_reason = (status != 0 ? "set_enabled_failed"
              : enabled != 0 ? "enabled" : observed_device == 0 ? "device11_identity_missing_or_conflicting"
              : proxy == 0 ? "proxy_identity_missing"
              : !unique_source_route ? "multiple_contexts"
              : before.handle == 0 || before.generation == 0 || !source_device_matches ? "source_missing_before_disable"
              : uses_source_link && before != linked_source ? "source_changed_since_mapping"
              : before != after ? "source_changed_during_disable" : "observed_disable");
          attempt->bridge_off_observed = status == 0 && enabled == 0 && observed_device != 0 && proxy != 0
              && before.handle != 0 && before.generation != 0
              && source_device_matches && before == after && (!uses_source_link || before == linked_source)
              && unique_source_route && !stopped.load();
          attempt->bridge_off_uses_source_link = uses_source_link;
          attempt->bridge_off_link_generation = link_generation;
          if (attempt->bridge_off_observed) {
            attempt->bridge_off_source = before;
            attempt->bridge_off_epoch = attempt->epoch;
            attempt->bridge_off_output = attempt->output_identity;
          }
        } else if (attempt->bridge_declaration == declaration && attempt->bridge_enable_inflight == 0) {
          attempt->bridge_off_reason = (!attempt->bridge_context_ready ? "context_not_initialized"
              : !attempt->bridge_proxy_ready ? "proxy_contract_unavailable" : "context_changed_during_disable");
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      // The event reports this call's acceptance, independently of the context's latest declaration/reason.
      RecordBridgeEventLocked({
          .kind = BridgeEventKind::ENABLE_END,
          .sdk_return_ns = sdk_return_ns,
          .context_identity = reinterpret_cast<uintptr_t>(attempt.get()),
          .declaration = declaration,
          .epoch = (attempt != nullptr ? attempt->epoch : epoch),
          .link_generation = (attempt != nullptr ? attempt->bridge_link_generation : link_generation),
          .source_swapchain = (attempt != nullptr ? attempt->bridge_source_swapchain : source_swapchain),
          .source_swapchain_generation = (attempt != nullptr ? attempt->bridge_source_generation : source_swapchain_generation),
          .source = before,
          .reason = (current ? attempt->bridge_off_reason
                            : (attempt != nullptr ? "context_changed_during_disable" : "context_unobserved")),
          .enabled_request = enabled,
          .sdk_status = status,
          .off_observed = current && attempt->bridge_off_observed});
#endif
    }
    if (last_write.color_executed || last_write.ordinary_executed) {
      LogHandoff("last_old_write", last_write);
    }
    if (transition.context != 0) {
      LogHandoff("set_enabled_return", transition);
    }
    if (status == 0) {
      RefreshOwnership();
      ReconcileNrService(prepare_enabled ? attempt->device.Get() : nullptr);
    }
    return status;
  }
  static int32_t UiState(void* handle, int32_t composition) {
    if (!stopped.load()) PinRuntimeCallback();
    const auto status = reinterpret_cast<int32_t (*)(void*, int32_t)>(modules[Index].real[7])(handle, composition);
    bool trace_call = false;
    bool applied = false;
    {
      std::unique_lock lock(state.mutex);
      if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
        if (status == 0) {
          if (it->second->ui_composition != (composition != 0)) ReleaseFrames(it->second.get());
          it->second->ui_composition = composition != 0;
        }
        applied = it->second->ui_composition;
        if (!stopped.load(std::memory_order_acquire) && sdk_detours_enabled.load(std::memory_order_acquire)) {
          trace_call = it->second->ui_trace.Observe(0, {composition, status, applied});
        }
      }
    }
    if (trace_call) {
      char message[256];
      std::snprintf(message, sizeof(message),
          "DLSS5 XeFG ui_composition_contract context=%llx requested=%d sdk_called=1 sdk_status=%d applied=%u nr_requested=%u budget=1+8_changes",
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(handle)), composition, status,
          static_cast<unsigned>(applied), static_cast<unsigned>(Requested()));
      LogDiagnostic(message);
    }
    if (status == 0) {
      ReconcileNrService();
    }
    return status;
  }
  static int32_t Destroy(void* handle) {
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
    const std::lock_guard present_probe_lifecycle(xefg_present_probe::lifecycle_mutex);
    xefg_present_probe::Observe([&] {
      xefg_present_probe::RestoreForHandle(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(handle));
      xefg_present_probe::Invalidate(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(handle), "context_destroying");
    });
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
    const std::lock_guard probe_lifecycle(fg_output_probe::xefg_lifecycle_mutex);
#endif
    if (!stopped.load()) PinRuntimeCallback();
    const auto declaration = InvalidateBridgeOff(handle, "context_destroying", ReceiverOperation::DESTROY);
    const auto status = reinterpret_cast<int32_t (*)(void*)>(modules[Index].real[8])(handle);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (game_input.load()) {
      char message[128];
      std::snprintf(message, sizeof(message), "XeFG input destroy: context=%p status=%d", handle, status);
      LogDiagnostic(message);
    }
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
    xefg_present_probe::Observe([&] {
      xefg_present_probe::ContextDestroyed(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(handle), status);
    });
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
    fg_output_probe::DestroyXefg(static_cast<uint32_t>(Index), reinterpret_cast<uintptr_t>(handle), status);
#endif
    constexpr int32_t pointer_still_in_use = -19;
    const bool receiver_held = status == pointer_still_in_use;
    if (status == 0 || receiver_held) {
      input::route.Forget(input::Source::XESS_FG, reinterpret_cast<uintptr_t>(handle));
      std::array<uintptr_t, 2> affected{};
      std::map<uint32_t, std::shared_ptr<Frame>> released_frames;
      std::unique_lock lock(state.mutex);
      if (const auto it = state.contexts.find(handle); it != state.contexts.end()
          && declaration != 0 && it->second->receiver_changing && it->second->receiver_lifecycle == declaration) {
        auto& context = *it->second;
        const auto& lifetime = context.observed_receiver_lifetime;
        if (receiver_held && context.observed_receiver_identity != 0
            && (lifetime == nullptr || lifetime->notice == ReceiverLifetime::Notice::UNAVAILABLE)) {
          // Without a terminal notice, retain the last verified receiver.
          context.receiver_changing = false;
          return status;
        }
        context.receiver_waiting_release = receiver_held && lifetime != nullptr && !lifetime->Released();
        affected = {context.proxy_identity, context.application_swapchain_identity};
        ReleaseFrames(&context, &released_frames);
        // Keep recordings that can still replay alive; submission owns only
        // tokens, never COM references to their operands.
        for (auto& surface : context.surfaces) surface->unproven |= !submission::ResourceReleasable(surface->texture.Get());
        context.enabled = false;
        context.proxy_identity = 0;
        state.retired_contexts.push_back(it->second);
        state.contexts.erase(it);
      }
      // A COM release can retire the receiver after POINTER_STILL_IN_USE,
      // but only a successful SDK Destroy ends the generator's XeLL dependency.
      const auto retired = status == 0 ? BindLatencyLocked(handle, nullptr) : GameLatency{};
      lock.unlock();
      retired.Finish();
      released_frames.clear();
      if (const auto invalidate = invalidate_ordinary_present.load(std::memory_order_acquire); invalidate != nullptr) {
        for (const auto output : affected) {
          if (output != 0) invalidate(output);
        }
      }
      RefreshOwnership();
      ReconcileNrService();
    } else {
      // A failed SDK Destroy does not relinquish the verified receiver. Its
      // owner can continue presenting B with generation disabled.
      FinishReceiverChange(handle, declaration);
    }
    return status;
  }
  static int32_t NumInterpolated(void* handle, uint32_t count) {
    if (!stopped.load()) PinRuntimeCallback();
    std::shared_ptr<Context> entered_context;
    uint64_t epoch = 0;
    {
      std::shared_lock lock(state.mutex);
      if (const auto it = state.contexts.find(handle); it != state.contexts.end()) {
        entered_context = it->second;
        epoch = entered_context->epoch;
      }
    }
    const auto status = reinterpret_cast<int32_t (*)(void*, uint32_t)>(modules[Index].real[9])(handle, count);
    if (status == 0 && entered_context != nullptr) {
      std::unique_lock lock(state.mutex);
      if (const auto it = state.contexts.find(handle); it != state.contexts.end()
          && it->second == entered_context && entered_context->epoch == epoch) {
        auto& context = *it->second;
        context.requested_interpolated = count;
        context.requested_interpolated_known = true;
        output_framerate::ObserveXeFGMetadata(context.output_identity, context.init.max_interpolated + 1, count + 1);
      }
    }
    return status;
  }
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
  static int32_t Debug(void* handle, int32_t feature, uint32_t enabled, void* argument) {
    if (!stopped.load()) {
      PinRuntimeCallback();
    }
    const auto caller_address = reinterpret_cast<uintptr_t>(_ReturnAddress());
    xefg_present_probe::DebugCall ticket;
    xefg_present_probe::Observe([&] {
      HMODULE caller_module = nullptr;
      std::string caller_path;
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
              reinterpret_cast<LPCWSTR>(caller_address), &caller_module)) {
        wchar_t path[512]{};
        const auto length = GetModuleFileNameW(caller_module, path, static_cast<DWORD>(std::size(path)));
        if (length != 0 && length < std::size(path)) {
          const auto bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
          if (bytes > 0 && bytes <= 256) {
            caller_path.resize(bytes);
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, static_cast<int>(length), caller_path.data(), bytes, nullptr, nullptr);
          }
        }
      }
      ticket = xefg_present_probe::BeginDebug(static_cast<uint32_t>(Index),
          reinterpret_cast<uintptr_t>(modules[Index].module), reinterpret_cast<uintptr_t>(handle), feature, enabled, argument,
          caller_address, reinterpret_cast<uintptr_t>(caller_module), caller_path);
    });
    const auto result = reinterpret_cast<xefg_present_probe::DebugFn>(modules[Index].real[10])(handle, feature, enabled, argument);
    xefg_present_probe::Observe([&] { xefg_present_probe::FinishDebug(ticket, result); });
    return result;
  }
#endif
};

// The Opti public FFX owner already performs this caller-sensitive SDK call.
// A tail jump preserves its real return address; an ordinary C++ forwarding
// call would make Opti misclassify its own XeLL context as the game's context.
inline void* CreateSdkEnableDispatch(void** original, void* observed) noexcept {
  std::array<uint8_t, 71> code{
      0x48, 0x83, 0xec, 0x38,
      0x48, 0x89, 0x4c, 0x24, 0x20,
      0x48, 0x89, 0x54, 0x24, 0x28,
      0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,
      0xff, 0xd0,
      0x48, 0x8b, 0x4c, 0x24, 0x20,
      0x48, 0x8b, 0x54, 0x24, 0x28,
      0x48, 0x83, 0xc4, 0x38,
      0x84, 0xc0, 0x74, 0x0f,
      0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,
      0x48, 0x8b, 0x00, 0xff, 0xe0,
      0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0,
      0xff, 0xe0};
  const auto predicate = reinterpret_cast<uintptr_t>(&PreserveSourceSdkCaller);
  const auto address = reinterpret_cast<uintptr_t>(original);
  const auto observer = reinterpret_cast<uintptr_t>(observed);
  std::memcpy(code.data() + 16, &predicate, sizeof(predicate));
  std::memcpy(code.data() + 46, &address, sizeof(address));
  std::memcpy(code.data() + 61, &observer, sizeof(observer));
  void* memory = VirtualAlloc(nullptr, code.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (memory == nullptr) return nullptr;
  std::memcpy(memory, code.data(), code.size());
  DWORD prior = 0;
  if (!VirtualProtect(memory, code.size(), PAGE_EXECUTE_READ, &prior)
      || !FlushInstructionCache(GetCurrentProcess(), memory, code.size())) {
    VirtualFree(memory, 0, MEM_RELEASE);
    return nullptr;
  }
  // Like the Detours trampoline, the forwarding code can remain reachable
  // beneath another add-on after unregister. Its allocation is process-lived.
  return memory;
}
inline std::array<void*, 2> sdk_enable_dispatch{};

template <size_t Index>
inline std::array<void*, EXPORTS.size()> SdkDetours() {
  if (sdk_enable_dispatch[Index] == nullptr) {
    sdk_enable_dispatch[Index] = CreateSdkEnableDispatch(&modules[Index].real[6],
        reinterpret_cast<void*>(&SdkHooks<Index>::Enable));
  }
  return {reinterpret_cast<void*>(&SdkHooks<Index>::Init), reinterpret_cast<void*>(&SdkHooks<Index>::InitDesc),
      reinterpret_cast<void*>(&SdkHooks<Index>::GetSwapchain), reinterpret_cast<void*>(&SdkHooks<Index>::Resource),
      reinterpret_cast<void*>(&SdkHooks<Index>::Constants), reinterpret_cast<void*>(&SdkHooks<Index>::PresentId),
      sdk_enable_dispatch[Index], reinterpret_cast<void*>(&SdkHooks<Index>::UiState),
      reinterpret_cast<void*>(&SdkHooks<Index>::Destroy), reinterpret_cast<void*>(&SdkHooks<Index>::NumInterpolated)
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
      , reinterpret_cast<void*>(&SdkHooks<Index>::Debug)
#endif
      , reinterpret_cast<void*>(&SdkHooks<Index>::BindLatency)
  };
}
}  // namespace internal

inline bool ServiceContextCurrent(std::uintptr_t context, std::uint64_t epoch) noexcept {
  try {
    if (internal::stopped.load(std::memory_order_acquire)
        || !internal::sdk_detours_enabled.load(std::memory_order_acquire)) return false;
    std::shared_lock lock(internal::state.mutex);
    const auto it = internal::state.contexts.find(reinterpret_cast<void*>(context));
    return it != internal::state.contexts.end() && it->second->epoch == epoch && it->second->enabled
        && it->second->queue != nullptr && internal::UniqueProxyLocked(it->second->proxy_identity);
  } catch (...) {
    return false;
  }
}

// Called by the ordinary owner under runtime_mutex. The original SDK call
// runs later, after both locks have been released.
inline bool AcceptOrdinaryPresentReceipt(const FrameInput& input, const OrdinaryPresentReceipt& receipt,
                                         OrdinaryPresentClaim claim, const char* reason = "ordinary_owner_conflict") {
  auto* const present = internal::recording_service;
  if (present == nullptr || &present->input != &input || !receipt.attempt
      || !receipt.executed || claim == OrdinaryPresentClaim::NO_MATCH) return false;
  std::unique_lock lock(internal::state.mutex);
  if (!internal::Requested() || !internal::PresentWriteCurrentLocked(*present)) return false;
  auto& context = *present->context;
  auto& colors = context.present_colors.at(present->serial);
  if (colors.backbuffer != receipt.backbuffer || colors.ordinary_committed || present->color_executed
      || (context.color_submitted_epoch == input.epoch
          && context.color_submitted_frame == input.application_frame)) return false;
  colors.ordinary_committed = true;
  colors.ordinary_submission = receipt.submission;
  present->ordinary_claim = claim;
  present->ordinary_receipt = receipt;
  present->ordinary_attempt = receipt.attempt;
  present->handoff_reason = reason;
  present->service_result = (claim == OrdinaryPresentClaim::COVERED
      ? Result::ORDINARY_SUBMITTED : Result::NOT_SERVED);
  return true;
}

inline bool ServiceWriteCurrent(const FrameInput& input) {
  const auto* const present = internal::recording_service;
  if (present == nullptr || &present->input != &input) return false;
  std::shared_lock lock(internal::state.mutex);
  return internal::Requested() && internal::PresentWriteCurrentLocked(*present);
}

inline bool TryClaimProviderBridgeTailWait(const FrameInput& input, HMODULE previous, HMODULE next) {
  const auto* const present = internal::recording_service;
  if (present == nullptr || &present->input != &input) return false;
  std::unique_lock lock(internal::state.mutex);
  if (!internal::Requested() || !internal::PresentWriteCurrentLocked(*present)) return false;
  const internal::Context::ProviderBridgeTailWait key{input.epoch, previous, next};
  if (present->context->provider_bridge_tail_wait == key) return false;
  present->context->provider_bridge_tail_wait = key;
  return true;
}

// Runtime/NGX serialization precedes state.mutex. Publish only the already
// recorded private list here. The original Present and owner notification
// run after this lock is released.
template <typename Publish>
inline bool WithServiceWritePermission(const FrameInput& input, bool publishes_color, Publish&& publish) {
  auto* const present = internal::recording_service;
  if (present == nullptr || &present->input != &input) return false;
  std::unique_lock lock(internal::state.mutex);
  if (!internal::Requested() || !internal::PresentWriteCurrentLocked(*present)) return false;
  auto& context = *present->context;
  const auto& colors = context.present_colors.at(present->serial);
  if (colors.backbuffer == 0 || (input.hudless != nullptr && colors.hudless == 0)
      || colors.ordinary_committed || (context.color_submitted_epoch == input.epoch
          && context.color_submitted_frame == input.application_frame)) return false;
  if (publishes_color) {
    const auto intersects = [&](const internal::Context::PresentColors& other) {
      return other.backbuffer == colors.backbuffer
          || (other.hudless != 0 && (other.hudless == colors.backbuffer || other.hudless == colors.hudless))
          || (colors.hudless != 0 && colors.hudless == other.backbuffer);
    };
    for (const auto& [serial, older] : context.present_colors) {
      if (serial >= present->serial) break;
      if (older.backbuffer == 0 || intersects(older)) return false;
    }
    const auto conflicts = [&](const internal::Context& other) {
      return std::ranges::any_of(other.present_colors, [&](const auto& entry) {
        const auto& [serial, active_colors] = entry;
        return intersects(active_colors);
      });
    };
    if (std::ranges::any_of(internal::state.contexts, [&](const auto& entry) {
          const auto& [handle, other] = entry;
          return other.get() != &context && conflicts(*other);
        }) || std::ranges::any_of(internal::state.retired_contexts, [&](const auto& other) {
          return conflicts(*other);
        })) return false;
  }
  const auto mark_published = [&] {
    if (!publishes_color) return;
    context.color_submitted_epoch = input.epoch;
    context.color_submitted_frame = input.application_frame;
    present->color_executed = true;
  };
  if constexpr (std::is_void_v<std::invoke_result_t<Publish>>) {
    mark_published();
    std::forward<Publish>(publish)();
  } else {
    static_assert(std::is_same_v<std::invoke_result_t<Publish>, bool>);
    if (!std::forward<Publish>(publish)()) return false;
    mark_published();
  }
  return true;
}

inline bool ObservesServiceHandoff(const FrameInput& input) noexcept {
  const auto* present = internal::recording_service;
  return present != nullptr && &present->input == &input && present->trace_handoff;
}

inline uint64_t ServiceCall(const FrameInput& input) noexcept {
  const auto* present = internal::recording_service;
  return (present != nullptr && &present->input == &input ? present->serial : 0);
}

inline std::shared_ptr<const void> ServiceOutputOwner(const FrameInput& input) noexcept {
  const auto* present = internal::recording_service;
  if (present == nullptr || &present->input != &input) return {};
  return present->context;
}

inline void ObserveServiceHandoff(const FrameInput& input, const PresentSubmissionFact& fact) noexcept {
  if (auto* present = internal::recording_service; present != nullptr && &present->input == &input) {
    present->handoff_reason = fact.reason;
    present->service_submission = fact;
  }
}

inline void SetPresentFailureHandler(const FrameInput& input, void (*callback)(const FrameInput&) noexcept) {
  // Register on this borrow only, so direct service calls and other contexts
  // cannot attach their recovery to an unrelated SDK Present.
  if (auto* present = internal::recording_service; present != nullptr && &present->input == &input) {
    present->on_service_failure = callback;
  }
}

inline void RegisterDeliveryCallback(void (*callback)(const FrameInput&, bool) noexcept) {
  if (auto* present = internal::recording_service; present != nullptr) {
    present->on_delivery = callback;
  }
}

inline bool InProxyPresent() noexcept { return internal::proxy_entry_depth != 0; }

#if defined(NR_NEXUS_DEV_CONTROL)
// Snapshot only: reading events neither consumes them nor changes source/Off evidence.
inline BridgeEventSnapshot CopyBridgeEvents() {
  BridgeEventSnapshot snapshot;
  std::shared_lock lock(internal::state.mutex);
  snapshot.last_sequence = internal::state.bridge_event_sequence;
  snapshot.count = static_cast<uint32_t>(std::min<uint64_t>(snapshot.last_sequence, snapshot.events.size()));
  snapshot.overwritten = snapshot.last_sequence - snapshot.count;
  const auto first_sequence = snapshot.last_sequence - snapshot.count + 1;
  for (uint32_t index = 0; index < snapshot.count; ++index) {
    snapshot.events[index] = internal::state.bridge_events[(first_sequence + index - 1) % snapshot.events.size()];
  }
  return snapshot;
}

// Environment metadata only. It neither proves an SR-to-FG input link nor grants an Off receipt.
inline EnabledContextMetadata QueryEnabledContext() {
  EnabledContextMetadata metadata;
  if (internal::stopped.load(std::memory_order_acquire)
      || !internal::sdk_detours_enabled.load(std::memory_order_acquire)) {
    metadata.reason = "sdk_observation_unavailable";
    return metadata;
  }
  std::shared_lock lock(internal::state.mutex);
  if (internal::state.contexts.size() != 1) {
    metadata.reason = (internal::state.contexts.empty() ? "context_unobserved" : "multiple_contexts");
    return metadata;
  }
  const auto& [handle, context] = *internal::state.contexts.begin();
  metadata.context_identity = reinterpret_cast<uintptr_t>(context.get());
  metadata.epoch = context->epoch;
  metadata.generation = context->fg_environment_generation;
  if (!context->enabled) {
    metadata.reason = "fg_off";
  } else if (!context->bridge_context_ready || !context->bridge_proxy_ready || context->queue == nullptr
      || context->proxy_identity == 0 || context->bridge_enable_inflight != 0 || metadata.generation == 0) {
    metadata.reason = "context_not_ready";
  } else {
    metadata.available = true;
    metadata.reason = "enabled_context_environment";
  }
  return metadata;
}
#endif

inline bool SetSdkDetoursEnabled(bool enabled, bool wait) {
  if (internal::sdk_detours_enabled.load(std::memory_order_acquire) == enabled) return true;
  std::unique_lock lock(internal::state.mutex, std::defer_lock);
  if (wait) {
    lock.lock();
  } else if (!lock.try_lock()) {
    return false;
  }
  internal::sdk_detours_enabled.store(enabled, std::memory_order_release);
  return true;
}

inline bool Configure(Service service, PrepareCapture capture, Retire retire, bool (*requested)() noexcept,
                      bool block_optional_hudless = false, bool enable_sdk_detours = true,
                      PrepareRuntime prepare_runtime = nullptr, bool reconcile_now = true) {
  static std::atomic_bool disabled_logged{false};
  if (!enable_sdk_detours && !disabled_logged.exchange(true, std::memory_order_relaxed)) {
    internal::LogDiagnostic(
        "DLSS5 XeFG SDK detours disabled: no SDK/proxy interception; resource/UI contract trace unavailable");
  }
  internal::block_optional_hudless.store(block_optional_hudless, std::memory_order_release);
  const bool configured = SetSdkDetoursEnabled(enable_sdk_detours, /*wait=*/reconcile_now);
  internal::service.store(service, std::memory_order_release);
  internal::prepare_capture.store(capture, std::memory_order_release);
  internal::retire.store(retire, std::memory_order_release);
  internal::prepare_runtime.store(prepare_runtime, std::memory_order_release);
  internal::requested.store(requested, std::memory_order_release);
  if (reconcile_now) {
    ReconcileNrService();
  }
  return configured;
}

inline void ConfigureBridgeSource(BridgeSourceObserver observer) noexcept {
  internal::bridge_source_observer.store(observer, std::memory_order_release);
}

inline void ConfigureOrdinaryPresentOwner(ClaimOrdinaryPresent claim, FinishOrdinaryPresent finish,
    InvalidateOrdinaryPresent invalidate, FindOrdinaryPresentAttempt find, EndOrdinaryPresent end,
    ClaimOrdinaryOffPresent claim_off = nullptr, EndOrdinaryPresent observe_result = nullptr) noexcept {
  internal::observe_ordinary_result.store(observe_result, std::memory_order_release);
  internal::claim_ordinary_off_present.store(claim_off, std::memory_order_release);
  internal::claim_ordinary_present.store(claim, std::memory_order_release);
  internal::finish_ordinary_present.store(finish, std::memory_order_release);
  internal::invalidate_ordinary_present.store(invalidate, std::memory_order_release);
  internal::find_ordinary_present_attempt.store(find, std::memory_order_release);
  internal::end_ordinary_present.store(end, std::memory_order_release);
}

inline void ConfigureD3D12Source(BridgeSourceObserver observer) noexcept {
  internal::d3d12_source_observer.store(observer, std::memory_order_release);
}

inline void ConfigureSourceTemporalFeed(SourceTemporalFeed feed, RetireSourceTemporalFeed retire,
    SourceTemporalReady ready = nullptr, FinishSourceTemporalFeed finish = nullptr) noexcept {
  std::unique_lock lock(internal::state.mutex);
  internal::state.temporal = {.feed = feed, .ready = ready, .retire = retire, .finish = finish};
}

inline SourceTemporalAccess ReadSourceTemporalAssociation(uintptr_t owner, IDXGISwapChain* application) noexcept {
  if (owner == 0 || application == nullptr || internal::stopped.load(std::memory_order_acquire)) return {};
  try {
    renodx::utils::directx::NativeFromReShadeProxy(&application);
    const auto native_swapchain = internal::Identity(application);
    const auto native_device = internal::D3D12SourceDeviceIdentity(application);
    if (native_swapchain == 0 || native_device == nullptr) return {};
    auto snapshot = internal::FindSourceTemporal(owner);
    if (snapshot.context == nullptr) return {};
    {
      std::shared_lock lock(internal::state.mutex);
      const auto live = internal::state.bridge_swapchains.find(owner);
      if (live == internal::state.bridge_swapchains.end()
          || live->second->generation != snapshot.access.source_generation
          || live->second->identity != native_swapchain || live->second->device12.Get() != native_device.Get()
          || snapshot.context->epoch != snapshot.access.epoch
          || snapshot.context->output_identity != snapshot.access.output) return {};
    }
    return snapshot.access;
  } catch (...) {
  }
  return {};
}

inline bool SourceTemporalFeedReady(const SourceTemporalAccess& access) noexcept {
  const auto callbacks = internal::SourceCallbacks();
  return access.Identity() && callbacks.ready != nullptr && callbacks.feed != nullptr && callbacks.ready(access);
}

enum class ObservedOwner { NONE, UNATTRIBUTED, OPTI };

inline ObservedOwner ReadExternalOwner(const output_framerate::OutputIdentity& output,
                                       const SourceTemporalAccess& access = {}) {
  if (!output) return ObservedOwner::NONE;
  std::shared_lock lock(internal::state.mutex);
  if (access.Identity()) {
    const auto source = internal::state.bridge_swapchains.find(access.source_owner);
    if (source == internal::state.bridge_swapchains.end()
        || source->second->generation != access.source_generation || output != access.output) return ObservedOwner::NONE;
  }
  const internal::Context* match = nullptr;
  for (const auto& [handle, context] : internal::state.contexts) {
    if (!context->enabled || context->output_identity != output) continue;
    if (access.Identity() && (reinterpret_cast<uintptr_t>(handle) != access.context
        || context->epoch != access.epoch || context->queue.Get() != access.queue)) continue;
    if (match != nullptr) return ObservedOwner::UNATTRIBUTED;
    match = context.get();
  }
  if (match == nullptr) return ObservedOwner::NONE;
  return match->opti_init_origin ? ObservedOwner::OPTI : ObservedOwner::UNATTRIBUTED;
}

inline bool SourceTemporalOutputActive(const SourceTemporalAccess& access) {
  return access.Identity() && ReadExternalOwner(access.output, access) != ObservedOwner::NONE;
}

inline bool ObserveSourceTemporalStatus(const SourceTemporalAccess& access) noexcept {
  try {
    const auto snapshot = internal::FindSourceTemporal(access.source_owner, access.output);
    if (snapshot.context == nullptr || !access.SameSdkGeneration(snapshot.access)
        || snapshot.context->get_status == nullptr) return false;
    abi::PresentStatus actual{};
    if (snapshot.context->get_status(reinterpret_cast<void*>(access.context), &actual) != 0) return false;
    {
      std::unique_lock lock(internal::state.mutex);
      const auto current = internal::state.contexts.find(reinterpret_cast<void*>(access.context));
      const auto source = internal::state.bridge_swapchains.find(access.source_owner);
      if (source == internal::state.bridge_swapchains.end() || source->second->generation != access.source_generation
          || current == internal::state.contexts.end() || current->second != snapshot.context
          || current->second->output_identity != access.output || current->second->epoch != access.epoch) return false;
      current->second->enabled = actual.enabled != 0;
      if (actual.enabled == 0) {
        current->second->bridge_present_fg_on = false;
      }
      // A completed SDK status is an enable-state fact, not a successful
      // Disable call. It cannot create an old Bridge/off-turn receipt.
    }
    internal::RefreshOwnership();
    ReconcileNrService();
    return true;
  } catch (...) {
    return false;
  }
}

inline bool CanWriteSourceTemporalColor(const output_framerate::OutputIdentity& output) noexcept {
  if (const auto* color = internal::SourceTemporalColor::current; color != nullptr && color->active) {
    return color->access.output == output && !color->access.native_guides;
  }
  const auto* present = internal::BridgeSourcePresent::current;
  return present != nullptr && present->root->temporal_feeding && !present->root->temporal_access.native_guides
      && present->root->temporal_access.output == output;
}

using ScopedSourceTemporalColor = internal::SourceTemporalColor;
using ScopedSourceTemporalSdkCall = internal::SourceTemporalSdkCall;

inline void ForgetBridgeSourceSwapchain(uintptr_t owner) noexcept {
  try {
    std::shared_ptr<internal::BridgeSourceSwapchain> removed;
    std::shared_ptr<internal::Context> context;
    {
      std::unique_lock lock(internal::state.mutex);
      const auto found = internal::state.bridge_swapchains.find(owner);
      if (found == internal::state.bridge_swapchains.end()) return;
      context = found->second->context.lock();
      if (context != nullptr && context->bridge_source_swapchain == owner
          && context->bridge_source_generation == found->second->generation) {
        internal::RevokeBridgeSourceLinkLocked(context.get(), "source_swapchain_removed");
      }
      removed = std::move(found->second);
      internal::state.bridge_swapchains.erase(found);
    }
    if (const auto retire = internal::SourceCallbacks().retire; retire != nullptr) {
      retire(owner);
    }
  } catch (...) {
    internal::stopped.store(true, std::memory_order_release);
  }
}

namespace internal {
inline bool RegisterSourceSwapchain(uintptr_t owner, IDXGISwapChain* swapchain, bool native12) noexcept {
  ForgetBridgeSourceSwapchain(owner);
  if (owner == 0 || swapchain == nullptr || stopped.load()) return false;
  try {
    renodx::utils::directx::NativeFromReShadeProxy(&swapchain);
    if (!sdk_detours_enabled.load()) {
      // Ordinary NR still needs the native Present result when SDK observation is off.
      // Do not register an XeFG source or intercept a vendor proxy in this mode.
      if (observe_ordinary_result.load(std::memory_order_acquire) == nullptr) return false;
      return InstallSourcePresent(swapchain, SourcePresentTarget::SYSTEM_DXGI);
    }
    auto source = std::make_shared<BridgeSourceSwapchain>();
    source->owner = owner;
    source->identity = Identity(swapchain);
    if (native12) {
      source->device12 = D3D12SourceDeviceIdentity(swapchain);
    } else {
      source->device11 = BridgeDeviceIdentity(swapchain);
    }
    if (source->identity == 0 || (native12 ? source->device12 == nullptr : source->device11 == nullptr)) return false;
    bool temporal_owner = false;
    const auto callbacks = SourceCallbacks();
    if (native12 && callbacks.feed != nullptr && callbacks.ready != nullptr) {
      SourceTemporalAccess access;
      ComPtr<ID3D12CommandQueue> queue;
      {
        std::shared_lock lock(state.mutex);
        for (const auto& [handle, context] : state.contexts) {
          if (context->proxy_identity != source->identity || context->device_identity.Get() != source->device12.Get()) continue;
          if (access.context != 0) {
            access = {};
            break;
          }
          queue = context->queue;
          access = {.swapchain = swapchain, .queue = queue.Get(), .output = context->output_identity,
              .source_owner = owner, .context = reinterpret_cast<uintptr_t>(handle), .epoch = context->epoch,
              .native_guides = context->source_native_guides == 3};
        }
      }
      temporal_owner = access.context != 0 && callbacks.ready(access);
    }
    source->hook_ready = InstallSourcePresent(swapchain,
        temporal_owner ? SourcePresentTarget::TEMPORAL_FORWARDER : SourcePresentTarget::BRIDGE);
    source->reason = (source->hook_ready ? "source_present_unobserved" : "source_hook_unavailable");
    if (native12) {
      bool sdk_proxy = false;
      {
        std::shared_lock lock(state.mutex);
        sdk_proxy = UniqueProxyLocked(source->identity);
      }
      // Stock ReShade publishes its original DXGI wrapper on the downstream
      // chain. Observe its actual Present method before the public callback.
      if (sdk_proxy) {
        constexpr GUID wrapper_id{0x1f445f9f, 0x9887, 0x4c4c, {0x90, 0x55, 0x4e, 0x3b, 0xad, 0xaf, 0xcc, 0xa8}};
        const auto host = reshade::internal::get_reshade_module_handle();
        IDXGISwapChain* wrapper = nullptr;
        UINT size = sizeof(wrapper);
        void** table = nullptr;
        std::array<void*, 23> methods{};
        const auto belongs_to_host = [&](const void* call) {
          HMODULE image = nullptr;
          return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
              reinterpret_cast<LPCWSTR>(call), &image) && image == host;
        };
        if (host != nullptr && swapchain->GetPrivateData(wrapper_id, &size, &wrapper) == S_OK
            && size == sizeof(wrapper) && wrapper != nullptr && wrapper != swapchain
            && detour_guard::ReadCode(wrapper, &table, sizeof(table))
            && detour_guard::ReadCode(table, methods.data(), sizeof(methods))
            && belongs_to_host(methods[0]) && belongs_to_host(methods[8]) && belongs_to_host(methods[22])) {
          auto* downstream = wrapper;
          if (renodx::utils::directx::NativeFromReShadeProxy(&downstream) && Identity(downstream) == source->identity
              && InstallSourcePresent(wrapper, SourcePresentTarget::STOCK_RESHADE)) {
            source->stock_host = wrapper;
          }
        }
      }
    }
    const bool ready = (source->hook_ready || source->stock_host != nullptr);
    std::shared_ptr<BridgeSourceSwapchain> replaced;
    std::shared_ptr<Context> replaced_context;
    {
      std::unique_lock lock(state.mutex);
      source->generation = ++state.bridge_source_generation;
      auto [found, inserted] = state.bridge_swapchains.try_emplace(owner, source);
      if (!inserted) {
        replaced = std::exchange(found->second, source);
        replaced_context = replaced->context.lock();
        if (replaced_context != nullptr && replaced_context->bridge_source_swapchain == owner
            && replaced_context->bridge_source_generation == replaced->generation) {
          RevokeBridgeSourceLinkLocked(replaced_context.get(), "source_swapchain_replaced");
        }
      }
      if (native12) {
        for (const auto& [handle, context] : state.contexts) {
          if (context->bridge_link_source.device12 == reinterpret_cast<uintptr_t>(source->device12.Get())
              && !BridgeSourceLinkCurrentLocked(*context)) {
            RevokeBridgeSourceLinkLocked(context.get(), "multiple_source_swapchains");
          }
        }
      }
    }
    return ready;
  } catch (...) {
    return false;
  }
}
}  // namespace internal

// The swapchain owner token is revoked before every resize/destroy early return.
inline bool RegisterBridgeSourceSwapchain(uintptr_t owner, IDXGISwapChain* swapchain) noexcept {
  return internal::RegisterSourceSwapchain(owner, swapchain, false);
}

inline bool RegisterD3D12SourceSwapchain(uintptr_t owner, IDXGISwapChain* swapchain) noexcept {
  return internal::RegisterSourceSwapchain(owner, swapchain, true);
}

namespace internal {

inline BridgeOffEvidence QueryBridgeOffLocked(const BridgeSourceIdentity& source,
                                              const output_framerate::OutputIdentity& output) {
  BridgeOffEvidence evidence;
  if (stopped.load(std::memory_order_acquire) || !sdk_detours_enabled.load(std::memory_order_acquire)) {
    evidence.reason = "sdk_observation_unavailable";
    return evidence;
  }
  if (!output && state.contexts.size() != 1) {
    evidence.reason = (state.contexts.empty() ? "context_unobserved" : "multiple_contexts");
    return evidence;
  }
  const auto matched = (output ? std::ranges::find_if(state.contexts, [&](const auto& item) {
    const auto& [handle, context] = item;
    return context->output_identity == output;
  }) : state.contexts.begin());
  if (matched == state.contexts.end()) {
    evidence.reason = "output_unobserved";
    return evidence;
  }
  const auto& [handle, context] = *matched;
  evidence.context = reinterpret_cast<uintptr_t>(handle);
  evidence.context_identity = reinterpret_cast<uintptr_t>(context.get());
  evidence.output_identity = context->output_identity;
  evidence.proxy = context->proxy_identity;
  evidence.application_device11 = reinterpret_cast<uintptr_t>(context->bridge_application_device11.Get());
  evidence.proxy_device11 = reinterpret_cast<uintptr_t>(context->bridge_proxy_device11.Get());
  evidence.declaration = context->bridge_declaration;
  evidence.epoch = context->epoch;
  evidence.write_epoch = context->bridge_write_epoch;
  evidence.source = context->bridge_off_source;
  evidence.before = context->bridge_before_observation;
  evidence.after = context->bridge_after_observation;
  evidence.init_kind = context->bridge_init_kind;
  evidence.application = context->bridge_application_observation;
  evidence.proxy_device = context->bridge_proxy_observation;
  evidence.source_link_reason = context->bridge_link_reason;
  evidence.source_swapchain = context->bridge_source_swapchain;
  evidence.source_swapchain_generation = context->bridge_source_generation;
  evidence.source_link_generation = context->bridge_link_generation;
  evidence.uses_source_link = context->bridge_off_uses_source_link;
  if (evidence.source_swapchain == 0) {
    for (const auto& [owner, registered] : state.bridge_swapchains) {
      const bool same_device = (source.device12 != 0
          ? source.device11 == 0 && reinterpret_cast<uintptr_t>(registered->device12.Get()) == source.device12
          : source.device11 != 0 && reinterpret_cast<uintptr_t>(registered->device11.Get()) == source.device11);
      if (!same_device) continue;
      if (evidence.source_swapchain != 0) {
        evidence.source_link_reason = "multiple_source_swapchains";
        evidence.source_swapchain = 0;
        evidence.source_swapchain_generation = 0;
        break;
      }
      evidence.source_link_reason = registered->reason;
      evidence.source_swapchain = owner;
      evidence.source_swapchain_generation = registered->generation;
    }
  }
  if (const auto registered = state.bridge_swapchains.find(evidence.source_swapchain);
      registered != state.bridge_swapchains.end()
      && registered->second->generation == evidence.source_swapchain_generation) {
    evidence.source_present_thread_id = registered->second->source_present_thread_id;
    evidence.source_present_proxy_entry_depth = registered->second->source_present_proxy_entry_depth;
  }
  evidence.reason = context->bridge_off_reason;
  if (!context->bridge_context_ready || !context->bridge_proxy_ready || context->bridge_enable_inflight != 0
      || !context->bridge_off_observed) return evidence;
  if (context->bridge_off_epoch != context->epoch || context->enabled || context->bridge_present_fg_on) {
    evidence.reason = "context_changed_after_disable";
  } else if (!UniqueProxyLocked(evidence.proxy)) {
    evidence.reason = "proxy_identity_ambiguous";
  } else if (context->bridge_off_output != context->output_identity
      || (evidence.output_identity && !output_framerate::IsCurrentOutput(evidence.output_identity))) {
    evidence.reason = "output_changed_after_disable";
  } else if (context->bridge_off_uses_source_link && (!BridgeSourceLinkCurrentLocked(*context)
      || context->bridge_off_link_generation != context->bridge_link_generation)) {
    evidence.reason = "source_mapping_changed_after_disable";
  } else if ((source.device11 == 0 && source.device12 == 0) || (source.device11 != 0 && source.device12 != 0)
      || source.handle == 0 || source.generation == 0) {
    evidence.reason = "source_unobserved_or_ambiguous";
  } else if (source.device12 != 0 && (!context->bridge_off_uses_source_link
      || !BridgeSourceLinkCurrentLocked(*context)
      || source.device12 != reinterpret_cast<uintptr_t>(context->device_identity.Get()))) {
    evidence.reason = "source_device12_link_unproven";
  } else if (source != context->bridge_off_source) {
    evidence.reason = "source_does_not_match_disable";
  } else {
    evidence.available = true;
  }
  return evidence;
}

inline bool BlocksHostWriteLocked(const output_framerate::OutputIdentity& output) {
  if (!output_framerate::IsCurrentOutput(output)) return true;
  if (output.view != 0 && !UniqueProxyLocked(output.swapchain)) return true;
  return std::ranges::any_of(state.contexts, [&](const auto& entry) {
    const auto& [handle, context] = entry;
    return context->output_identity == output && (context->enabled || context->bridge_present_fg_on
        || context->bridge_enable_inflight != 0 || context->bridge_enable_ambiguous);
  });
}

}  // namespace internal

// The output may name the ordinary view or its associated XeFG context.
// Swapchain/backbuffer are the borrowed native identities of this callback.
namespace internal {

inline OrdinaryPresentAccess QueryOrdinaryPresentLocked(uintptr_t swapchain, uintptr_t backbuffer,
    const output_framerate::OutputIdentity& output) {
  OrdinaryPresentAccess access{.swapchain = swapchain, .backbuffer = backbuffer, .output = output};
  if (backbuffer == 0 || (output && !output_framerate::IsCurrentOutput(output))) return access;
  const bool service_requested = Requested();
  const auto conflicts = [&](const Context& context, const Context::PresentColors& colors) {
    return colors.backbuffer == backbuffer || colors.hudless == backbuffer
        || (colors.backbuffer == 0 && swapchain != 0 && (swapchain == context.proxy_identity
            || swapchain == context.application_swapchain_identity));
  };
  for (const auto& context : state.retired_contexts) {
    for (const auto& [serial, colors] : context->present_colors) {
      if (colors.xefg_owned && conflicts(*context, colors)) return access;
    }
  }
  bool blocked = false;
  for (const auto& [handle, context] : state.contexts) {
    const bool same_swapchain = swapchain != 0 && (context->proxy_identity == swapchain
        || context->application_swapchain_identity == swapchain || context->bridge_source_swapchain == swapchain);
    const bool same_backbuffer = std::ranges::find(context->backbuffers, backbuffer) != context->backbuffers.end();
    const bool same_output = output && (context->output_identity == output
        || output.view == reinterpret_cast<uintptr_t>(context.get()));
    uint64_t active_call = 0;
    bool blocked_call = false;
    for (const auto& [serial, colors] : context->present_colors) {
      if (!conflicts(*context, colors)
          && !(colors.backbuffer == 0 && (same_swapchain || same_output || same_backbuffer))) continue;
      blocked_call |= colors.xefg_owned
          || (service_requested && (colors.ordinary_committed || active_call != 0));
      active_call = serial;
    }
    if (!same_swapchain && !same_output && !same_backbuffer && active_call == 0) continue;
    if (access.context != 0) return access;
    const auto* source = BridgeSourcePresent::current;
    const auto* color = SourceTemporalColor::current;
    const auto* temporal = (color != nullptr && color->active ? &color->access
        : source != nullptr && source->root->temporal_feeding ? &source->root->temporal_access : nullptr);
    const bool temporal_owned = temporal != nullptr && !temporal->native_guides && active_call == 0
        && temporal->context == reinterpret_cast<uintptr_t>(handle) && temporal->epoch == context->epoch
        && temporal->output == output && temporal->backbuffer == backbuffer;
    blocked = blocked_call || (service_requested && (context->enabled || context->bridge_present_fg_on
        || context->bridge_enable_inflight != 0 || context->bridge_enable_ambiguous));
    if (temporal_owned && !blocked_call && context->bridge_enable_inflight == 0 && !context->bridge_enable_ambiguous) {
      blocked = false;
    }
    access.context = reinterpret_cast<uintptr_t>(handle);
    access.owner = reinterpret_cast<uintptr_t>(context.get());
    access.epoch = context->epoch;
    access.declaration = context->bridge_declaration;
    // Explicit post-FG compatibility can deliver several actual Presents
    // within one SDK call. The ordinary path tracks those versions itself.
    access.call = (service_requested ? active_call : 0);
    // When the game has yielded this receiver to the Nexus frontend it only
    // contributes guides. No SDK off-present can delimit our base colour turn.
    // Keep the lease in the access so a detach/rebind also revokes a pending write.
    if (service_requested && !blocked && !active_call && !temporal_owned) {
      const auto lease = input::route.Current();
      if (lease.source == input::Source::XESS_FG && lease.context == access.context) {
        access.game_input_generation = lease.generation;
      }
    }
    access.requires_off_turn = service_requested && !temporal_owned && access.game_input_generation == 0;
  }
  access.allowed = !blocked;
  return access;
}

// Extra ownership fact only for the late neutral path. It must not change
// the existing ordinary access equality or revoke unrelated outputs.
inline bool OrdinarySdkInactiveLocked(const OrdinaryPresentAccess& access) {
  if (!access.allowed || stopped.load(std::memory_order_acquire)) return false;
  if (state.contexts.empty() && state.retired_contexts.empty()) return true;
  const auto found = state.contexts.find(reinterpret_cast<void*>(access.context));
  if (found == state.contexts.end()) return false;
  const auto& context = *found->second;
  return reinterpret_cast<uintptr_t>(&context) == access.owner && context.epoch == access.epoch
         && context.ordinary_off_epoch == context.epoch && context.bridge_context_ready && context.bridge_proxy_ready
         && !context.enabled && !context.bridge_present_fg_on && context.bridge_enable_inflight == 0
         && !context.bridge_enable_ambiguous;
}

}  // namespace internal

inline bool OrdinarySdkInactive(const OrdinaryPresentAccess& access) {
  std::shared_lock lock(internal::state.mutex);
  return internal::QueryOrdinaryPresentLocked(access.swapchain, access.backbuffer, access.output) == access
         && internal::OrdinarySdkInactiveLocked(access);
}

// The callback exposes dirty rectangles but omits scroll and Present vs Present1.
inline uint64_t StockHostPresentTurn(uintptr_t owner) {
  const auto* source_turn = internal::BridgeSourcePresent::current;
  if (source_turn == nullptr || source_turn->stock_host_turn == 0) return 0;
  std::shared_lock lock(internal::state.mutex);
  const auto found = internal::state.bridge_swapchains.find(owner);
  return (found != internal::state.bridge_swapchains.end()
          && found->second->stock_host == source_turn->borrowed_swapchain ? source_turn->stock_host_turn : 0);
}

inline bool StockOffSourceCurrentLocked(const OrdinaryPresentAccess& access, uint64_t turn) {
  const auto* source = internal::BridgeSourcePresent::current;
  if (source == nullptr || turn == 0 || source->stock_host_turn != turn || access.call != 0
      || !internal::OrdinarySdkInactiveLocked(access)) return false;
  const auto physical = output_framerate::MatchPresentColorOwner(access.output, access.backbuffer);
  if (!physical) return false;
  const auto registered = internal::state.bridge_swapchains.find(physical.swapchain);
  const auto context = internal::state.contexts.find(reinterpret_cast<void*>(access.context));
  if (registered == internal::state.bridge_swapchains.end() || registered->second->stock_host != source->borrowed_swapchain
      || context == internal::state.contexts.end()) return false;
  const auto& current = *context->second;
  // The ordinary writer can name the ReShade API owner rather than the Intel
  // object. That alias is bound by the physical output's live source record.
  return registered->second->identity == current.proxy_identity
      && (access.swapchain == current.proxy_identity || access.swapchain == physical.swapchain)
      && !current.fresh_id && !current.ui_composition && current.presents_in_flight == 0
      && current.output_identity == access.output;
}

inline uint64_t StockOffSourceTurn(const OrdinaryPresentAccess& access, uintptr_t native_queue) {
  if (!access.requires_off_turn || !access.allowed || access.call != 0 || access.owner == 0
      || native_queue == 0 || !access.output || access.backbuffer == 0) return 0;
  const auto physical = output_framerate::MatchPresentColorOwner(access.output, access.backbuffer);
  if (!physical) return 0;
  const auto turn = StockHostPresentTurn(physical.swapchain);
  if (turn == 0) return 0;
  const auto* source = internal::BridgeSourcePresent::current;
  Microsoft::WRL::ComPtr<IDXGISwapChain3> chain;
  if (FAILED(source->borrowed_swapchain->QueryInterface(IID_PPV_ARGS(&chain)))) return 0;
  const auto color = internal::CurrentPresentColor(chain.Get());
  if (color == nullptr
      || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get())) != access.backbuffer) return 0;
  const auto desc = color->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
      || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 || !source->update.Covers(desc.Width, desc.Height)
      || !internal::FullSourceSize(chain.Get(), desc.Width, desc.Height)
      || !internal::EnclosingSourceCovers(access.backbuffer, desc.Width, desc.Height)) return 0;
  std::shared_lock lock(internal::state.mutex);
  if (internal::QueryOrdinaryPresentLocked(access.swapchain, access.backbuffer, access.output) != access
      || !StockOffSourceCurrentLocked(access, turn)
      || reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
          internal::state.contexts.at(reinterpret_cast<void*>(access.context))->queue.Get())) != native_queue) return 0;
  return turn;
}

inline OrdinaryPresentAccess QueryOrdinaryPresent(uintptr_t swapchain, uintptr_t backbuffer,
    const output_framerate::OutputIdentity& output) {
  std::shared_lock lock(internal::state.mutex);
  return internal::QueryOrdinaryPresentLocked(swapchain, backbuffer, output);
}

inline const OrdinaryOffPresent* CurrentOrdinaryOffPresent() {
  const auto* present = internal::ordinary_off_present;
  return (present != nullptr ? &present->ordinary_off : nullptr);
}

inline bool MatchesOrdinaryOffAccess(const OrdinaryOffPresent& turn, const OrdinaryPresentAccess& access) {
  const auto& expected = turn.access;
  return access.context == expected.context && access.owner == expected.owner && access.epoch == expected.epoch
      && access.declaration == expected.declaration && access.call == expected.call && access.call != 0
      && access.backbuffer == expected.backbuffer && access.output == expected.output;
}

// The owner binds the attempt while the real pre-effects callback is active,
// or when reconciling a callback that already ran for this same output.
inline bool BindOrdinaryOffPresentAttempt(const OrdinaryOffPresent& turn, OrdinaryPresentAttempt attempt,
    const char* reason) {
  auto* present = internal::ordinary_off_present;
  if (present == nullptr || &present->ordinary_off != &turn || !attempt
      || attempt.owner != turn.physical_output.swapchain) return false;
  std::shared_lock lock(internal::state.mutex);
  if (!internal::OrdinaryOffCurrentLocked(*present) || (present->ordinary_attempt && present->ordinary_attempt != attempt)) {
    return false;
  }
  present->ordinary_attempt = attempt;
  present->handoff_reason = reason;
  return true;
}

inline void AcceptOrdinaryOffPresentReceipt(const OrdinaryOffPresent& turn, const OrdinaryPresentReceipt& receipt,
                                            OrdinaryPresentClaim claim, const char* reason) {
  auto* present = internal::ordinary_off_present;
  if (present == nullptr || &present->ordinary_off != &turn || present->ordinary_attempt != receipt.attempt
      || !receipt.executed || claim == OrdinaryPresentClaim::NO_MATCH) return;
  std::unique_lock lock(internal::state.mutex);
  auto& colors = present->context->present_colors.at(present->serial);
  if (present->ordinary_claim != OrdinaryPresentClaim::NO_MATCH) return;
  // Preserve evidence of an actual Execute even when coverage or permission
  // was lost. This also prevents a second write through a nested callback.
  colors.ordinary_committed = true;
  colors.ordinary_submission = receipt.submission;
  present->ordinary_receipt = receipt;
  const bool current = internal::OrdinaryOffCurrentLocked(*present);
  present->ordinary_claim = (current ? claim : OrdinaryPresentClaim::CONFLICT);
  present->handoff_reason = (current ? reason : "off_write_permission_revoked");
}

enum class OrdinaryPresentRecordResult { kOwnerRejected, kRecordFailed, kRecorded };

// Same lock and order as XeFG's final commit. Record must only issue the
// native commands for this handoff, without reentering the adapter or SDK.
template <typename Record>
inline OrdinaryPresentRecordResult TryRecordOrdinaryPresentDelivery(const OrdinaryPresentAccess& access, Record&& record,
                                                                    bool require_sdk_inactive = false,
                                                                    OrdinaryPresentAttempt off_attempt = {},
                                                                    uint64_t stock_host_turn = 0) {
  if (!access.allowed) return OrdinaryPresentRecordResult::kOwnerRejected;
  std::unique_lock lock(internal::state.mutex);
  if (internal::QueryOrdinaryPresentLocked(access.swapchain, access.backbuffer, access.output) != access
      || (require_sdk_inactive && !internal::OrdinarySdkInactiveLocked(access))
      || (stock_host_turn != 0 && !StockOffSourceCurrentLocked(access, stock_host_turn))) {
    return OrdinaryPresentRecordResult::kOwnerRejected;
  }
  if (off_attempt && (!require_sdk_inactive || internal::ordinary_off_present == nullptr
      || internal::ordinary_off_present->ordinary_attempt != off_attempt
      || !MatchesOrdinaryOffAccess(internal::ordinary_off_present->ordinary_off, access)
      || !internal::OrdinaryOffCurrentLocked(*internal::ordinary_off_present))) {
    return OrdinaryPresentRecordResult::kOwnerRejected;
  }

  const auto mark_recorded = [&] {
    if (access.call != 0) {
      auto& context = *internal::state.contexts.at(reinterpret_cast<void*>(access.context));
      context.present_colors.at(access.call).ordinary_committed = true;
    }
  };
  if constexpr (std::is_void_v<std::invoke_result_t<Record>>) {
    // The existing infallible recorder retains its pre-callback commit order.
    mark_recorded();
    std::forward<Record>(record)();
  } else {
    static_assert(std::is_same_v<std::invoke_result_t<Record>, bool>);
    if (!std::forward<Record>(record)()) return OrdinaryPresentRecordResult::kRecordFailed;
    mark_recorded();
  }
  return OrdinaryPresentRecordResult::kRecorded;
}

template <typename Publish>
inline bool WithOrdinaryPresentCommit(const OrdinaryPresentAccess& access, Publish&& publish,
    bool require_sdk_inactive = false, OrdinaryPresentAttempt off_attempt = {}, uint64_t stock_host_turn = 0) {
  return TryRecordOrdinaryPresentDelivery(access, std::forward<Publish>(publish),
             require_sdk_inactive, off_attempt, stock_host_turn)
         == OrdinaryPresentRecordResult::kRecorded;
}

// Diagnostics only. The reason must have static lifetime, including when a
// different thread returns the matching SDK call.
inline void ObserveOrdinaryPresentSubmission(const OrdinaryPresentAccess& access, const OrdinarySubmissionFact& fact) {
  if (access.owner == 0) return;
  internal::PresentHandoff handoff;
  bool trace = false;
  {
    std::unique_lock lock(internal::state.mutex);
    const auto current = internal::state.contexts.find(reinterpret_cast<void*>(access.context));
    auto* context = (current != internal::state.contexts.end()
        && reinterpret_cast<uintptr_t>(current->second.get()) == access.owner ? current->second.get() : nullptr);
    if (context == nullptr) {
      for (const auto& retired : internal::state.retired_contexts) {
        if (reinterpret_cast<uintptr_t>(retired.get()) == access.owner) {
          context = retired.get();
          break;
        }
      }
    }
    if (context == nullptr) return;
    if (const auto call = context->present_colors.find(access.call); call != context->present_colors.end()) {
      if (!call->second.ordinary_committed || fact.recording.first != 0) {
        call->second.ordinary_submission = fact;
      }
      return;
    }
    const bool current_owner = context->epoch == access.epoch && context->bridge_declaration == access.declaration;
    handoff = {.output = access.output, .context = access.context, .context_identity = access.owner,
        .epoch = access.epoch, .call = access.call,
        .declaration = access.declaration, .backbuffer = access.backbuffer,
        .reason = fact.reason, .ordinary_executed = fact.recording.first != 0,
        .owner_current_at_return = current_owner, .ordinary_submission = fact};
    if (current_owner && handoff.ordinary_executed) {
      context->last_handoff_write = handoff;
    }
    trace = context->handoff_frames_left != 0;
  }
  if (trace) {
    internal::LogHandoff("ordinary_present_submission", handoff);
  }
}

// runtime_mutex may already be held. These snapshots never call COM, the source observer, or the SDK.
inline BridgeOffEvidence QueryBridgeOff(const BridgeSourceIdentity& source,
                                       const output_framerate::OutputIdentity& output = {}) {
  std::shared_lock lock(internal::state.mutex);
  return internal::QueryBridgeOffLocked(source, output);
}

inline bool BlocksHostWrite(const output_framerate::OutputIdentity& output) {
  std::shared_lock lock(internal::state.mutex);
  return internal::BlocksHostWriteLocked(output);
}

// The caller owns the current SR recording and proves consumer order. The callback only records
// the host output barriers and copy. It must not reenter this adapter or call the SDK.
template <typename RecordWrite>
inline bool WithHostWritePermission(const output_framerate::OutputIdentity& output,
                                    const BridgeOffEvidence* expected_off, RecordWrite&& record_write) {
  std::shared_lock lock(internal::state.mutex);
  if (internal::BlocksHostWriteLocked(output)) return false;
  if (expected_off != nullptr) {
    if (!expected_off->available || expected_off->output_identity != output) return false;
    const auto current = internal::QueryBridgeOffLocked(expected_off->source, output);
    if (!current.available || current.context != expected_off->context
        || current.context_identity != expected_off->context_identity || current.proxy != expected_off->proxy
        || current.write_epoch != expected_off->write_epoch || current.epoch != expected_off->epoch
        || (current.uses_source_link && current.source_link_generation != expected_off->source_link_generation)) {
      return false;
    }
  }
  std::forward<RecordWrite>(record_write)();
  return true;
}

// Public SDK enable state, independent of whether NR requested ownership.
inline bool Enabled() noexcept {
  return internal::owns_stream.load(std::memory_order_acquire);
}

inline bool Enabled(const output_framerate::OutputIdentity& output) {
  if (!output) return Enabled();
  std::shared_lock lock(internal::state.mutex);
  for (const auto& [handle, context] : internal::state.contexts) {
    if (context->output_identity == output) return context->enabled;
  }
  return false;
}

inline bool OwnsStream() noexcept {
  return internal::Requested() && (internal::proxy_depth != 0 || internal::owns_stream.load(std::memory_order_acquire));
}

inline bool OwnsStream(const output_framerate::OutputIdentity& output) {
  return (!output ? OwnsStream() : internal::Requested() && Enabled(output));
}

inline Result CurrentResult() noexcept {
  return OwnsStream() ? internal::result.load(std::memory_order_acquire) : Result::NOT_SERVED;
}

struct StatusSnapshot {
  output_framerate::OutputIdentity output;
  uint64_t epoch = 0;
  std::optional<Result> outcome;
  bool owned = false;
  bool recording = false;
  bool continuing_submission = false;
  std::optional<bool> single_color_preference;
  bool operator==(const StatusSnapshot&) const = default;

  Result DisplayOutcome() const {
    return recording ? Result::PENDING : outcome.value_or(Result::PENDING);
  }
};

// No value means this observation has no XeFG owner. A snapshot without an
// outcome is not a refused frame, and never borrows another owner's result.
inline std::optional<StatusSnapshot> ReadStatus(const output_framerate::OutputIdentity& output, bool ambiguous = false) {
  if (!internal::Requested()) return std::nullopt;
  // Vulkan and private DXGI presenters may have no ReShade output mapping.
  // That is only an unresolved external XeFG frame when a public SDK proxy
  // actually owns a stream; otherwise keep the source's own NR verdict.
  if (ambiguous) {
    if (!Enabled()) return std::nullopt;
    return StatusSnapshot{};
  }
  if (!output || output.view == 0) return std::nullopt;
  std::shared_lock lock(internal::state.mutex);
  for (const auto& [handle, context] : internal::state.contexts) {
    if (context->output_identity != output || !context->enabled
        || context->queue == nullptr || context->proxy_identity == 0) continue;
    if (!internal::UniqueProxyLocked(context->proxy_identity) || !output_framerate::IsCurrentOutput(output)) {
      return StatusSnapshot{};
    }
    const auto& status = context->status;
    const bool recording = status.pending_call != 0;
    return StatusSnapshot{
        .output = output,
        .epoch = context->epoch,
        .outcome = status.outcome,
        .owned = true,
        .recording = recording,
        .continuing_submission = (recording ? status.continuing_submission
                                           : status.outcome.has_value() && Submitted(*status.outcome)),
        .single_color_preference = (context->init.ui_mode == internal::kUiModeAuto
            ? std::optional(context->omit_optional_hudless) : std::nullopt),
    };
  }
  return std::nullopt;
}

// UI service state only: CurrentResult remains the exact current handoff.
inline Result DisplayResult() noexcept {
  return OwnsStream() ? internal::display_result.load(std::memory_order_acquire) : Result::NOT_SERVED;
}

inline uint64_t SubmittedFrames() noexcept {
  return internal::submitted_frames.load(std::memory_order_relaxed);
}

inline void Stop() noexcept {
  SourceTemporalCallbacks temporal_callbacks;
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
  xefg_present_probe::Observe([] { xefg_present_probe::Stop(); });
#endif
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_FG_OUTPUT_PROBE)
  fg_output_probe::StopXefg();
#endif
  std::map<uintptr_t, std::shared_ptr<internal::BridgeSourceSwapchain>> removed_sources;
  {
    std::unique_lock lock(internal::state.mutex);
    internal::stopped.store(true, std::memory_order_release);
    temporal_callbacks = std::exchange(internal::state.temporal, {});
    for (const auto& [handle, context] : internal::state.contexts) {
      internal::RevokeBridgeSourceLinkLocked(context.get(), "source_observation_stopped");
      context->observed_receiver_identity = 0;
      context->observed_receiver_window = nullptr;
      context->observed_receiver_lifetime.reset();
      context->completed_receiver_read = 0;
      output_framerate::ReleaseXeFGOutput(context->output_identity);
      context->output_identity = {};
    }
    for (const auto& context : internal::state.retired_contexts) context->receiver_waiting_release = false;
    internal::state.receiver_lifetimes.clear();
    removed_sources.swap(internal::state.bridge_swapchains);
  }
  if (temporal_callbacks.retire != nullptr) {
    for (const auto& [owner, source] : removed_sources) {
      temporal_callbacks.retire(owner);
    }
  }
  if (const auto invalidate = internal::invalidate_ordinary_present.load(std::memory_order_acquire); invalidate != nullptr) {
    invalidate(0);
  }
  ReconcileNrService();
  for (size_t index = 0; index < internal::modules.size(); ++index) {
    const auto& slot = internal::modules[index];
    if (!slot.installed) continue;
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
    // An entered synchronous SDK call cannot be cancelled. Keep its lifecycle
    // forwarding guards until process exit; the pinned worker retains code.
    if (xefg_present_probe::ControlBusy(xefg_present_probe::CopyControl())) continue;
#endif
    const auto detours = (index == 0 ? internal::SdkDetours<0>() : internal::SdkDetours<1>());
    for (size_t i = 0; i < detours.size(); ++i) {
      if (slot.real[i] != nullptr) detour_guard::Neutralize(&slot.real[i], detours[i], slot.records[i]);
    }
  }
  for (size_t index = 0; index < internal::latency_modules.size(); ++index) {
    const auto& slot = internal::latency_modules[index];
    if (slot.module != nullptr) detour_guard::Neutralize(&slot.destroy, internal::LatencyDetour(index), slot.record);
  }
  for (size_t index = 0; index < internal::source_present_slots.size(); ++index) {
    const auto& slot = internal::source_present_slots[index];
    if (!slot.installed) continue;
    const auto detours = (index == 0 ? internal::SourcePresentDetours<0>() : index == 1 ? internal::SourcePresentDetours<1>()
        : index == 2 ? internal::SourcePresentDetours<2>() : internal::SourcePresentDetours<3>());
    for (size_t i = 0; i < detours.size(); ++i) {
      if (slot.real[i] != nullptr) detour_guard::Neutralize(&slot.real[i], detours[i], slot.records[i]);
    }
  }
}

// While the Nexus SDK loads, the external scanner skips this one exact
// package path. After loading, the image must match and be unobserved.
inline bool ReserveStandaloneImages(const wchar_t* frame_generation, const wchar_t* latency) noexcept {
  try {
    internal::StandaloneImages images{.frame_generation = frame_generation, .latency = latency};
    std::unique_lock lock(internal::install_mutex);
    if (!internal::standalone_images.frame_generation.empty()) return false;
    internal::standalone_images = std::move(images);
    return true;
  } catch (...) {
    return false;
  }
}

inline bool AdmitStandaloneImages(const wchar_t* frame_generation, const wchar_t* latency,
                                   HMODULE frame_generation_image, HMODULE latency_image, void*) noexcept {
  try {
    const auto matches_image = [](HMODULE module, const wchar_t* expected) {
      std::vector<wchar_t> path(32768);
      const auto n = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
      return n && n < path.size() && _wcsicmp(path.data(), expected) == 0;
    };
    std::unique_lock lock(internal::install_mutex);
    auto& owned = internal::standalone_images;
    if (owned.frame_generation.empty() || _wcsicmp(owned.frame_generation.c_str(), frame_generation) != 0
        || _wcsicmp(owned.latency.c_str(), latency) != 0) return false;
    if (frame_generation_image == nullptr && latency_image == nullptr) return true;
    if (frame_generation_image == nullptr || latency_image == nullptr
        || !matches_image(frame_generation_image, frame_generation) || !matches_image(latency_image, latency)
        || std::ranges::any_of(internal::modules, [frame_generation_image](const auto& known) {
             return known.installed && known.module == frame_generation_image;
           })) return false;
    owned.frame_generation_image = frame_generation_image;
    owned.latency_image = latency_image;
    return true;
  } catch (...) {
    return false;
  }
}

inline void ReleaseStandaloneImages() noexcept {
  std::unique_lock lock(internal::install_mutex);
  internal::standalone_images = {};
}

inline bool HasGameHooks(HMODULE image) noexcept {
  std::shared_lock lock(internal::install_mutex, std::try_to_lock);
  if (!lock.owns_lock()) return false;
  for (const auto& slot : internal::modules) {
    if (slot.complete && slot.module == image) return true;
  }
  return false;
}

inline bool OwnsStandaloneImage(HMODULE image) noexcept {
  if (image == nullptr) return false;
  std::shared_lock lock(internal::install_mutex, std::try_to_lock);
  if (!lock.owns_lock()) return false;
  const auto& owned = internal::standalone_images;
  return image == owned.frame_generation_image || image == owned.latency_image;
}

// The SDK observation registry covers external images. Standalone XeFG's
// reserved image never registers its proxy here.
inline bool HasExternalReceiver(HWND window, IDXGISwapChain1* physical = nullptr) noexcept {
  if (window == nullptr || internal::stopped.load(std::memory_order_acquire)) return false;
  uintptr_t identity = 0;
  if (physical != nullptr) {
    HWND actual = nullptr;
    if (FAILED(physical->GetHwnd(&actual)) || actual != window) return false;
    identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(physical));
  }
  std::shared_lock lock(internal::state.mutex);
  if (internal::stopped.load(std::memory_order_acquire)) return false;
  const auto matches = [&](const internal::Context& context) {
    const auto receiver = context.observed_receiver_identity;
    return context.observed_receiver_window == window && receiver != 0
           && (physical == nullptr || receiver == identity)
           && (context.observed_receiver_lifetime == nullptr || !context.observed_receiver_lifetime->Released());
  };
  return std::ranges::any_of(internal::state.contexts, [&](const auto& entry) { return matches(*entry.second); })
      || std::ranges::any_of(internal::state.retired_contexts, [&](const auto& context) {
           return context->receiver_waiting_release && matches(*context);
         });
}

inline void Poll(bool force_discovery = true, bool reap_retired = true) {
  if (internal::stopped.load(std::memory_order_acquire)) return;
  if (!internal::sdk_detours_enabled.load(std::memory_order_acquire)) return;
  if (reap_retired) {
    // A Context may release ReShade device/queue wrappers. Never take the
    // host's adapter lock while holding the SDK state lock.
    std::vector<std::shared_ptr<internal::Context>> expired;
    {
      std::unique_lock lock(internal::state.mutex);
      std::erase_if(internal::state.retired_contexts, [&](const auto& context) {
        if (context->receiver_waiting_release && !context->observed_receiver_lifetime->Released()) return false;
        if (!context->present_colors.empty()) return false;
        for (const auto& surface : context->surfaces) {
          if (!submission::ResourceReleasable(surface->texture.Get())) return false;
          if (surface->consumer_fence != nullptr
              && surface->consumer_fence->GetCompletedValue() < surface->consumer_value) return false;
        }
        // Destroy succeeded: Intel requires the caller to finish tag recordings
        // before that boundary. Remaining plugin recordings still gate release.
        expired.push_back(context);
        return true;
      });
      std::erase_if(internal::state.receiver_lifetimes, [](const auto& entry) { return entry.second.expired(); });
    }
  }
  HMODULE first = nullptr;
  DWORD needed = 0;
  if (!EnumProcessModules(GetCurrentProcess(), &first, sizeof(first), &needed)) return;
  if (!force_discovery && internal::module_bytes.load(std::memory_order_acquire) == needed) return;
  std::vector<HMODULE> loaded(needed / sizeof(HMODULE) + 16);
  if (!EnumProcessModules(GetCurrentProcess(), loaded.data(), static_cast<DWORD>(loaded.size() * sizeof(HMODULE)), &needed)
      || needed > loaded.size() * sizeof(HMODULE)) return;
  loaded.resize(needed / sizeof(HMODULE));
  bool retry = false;
  const auto reserved = [](HMODULE image, const wchar_t* path) noexcept {
    const auto& standalone = internal::standalone_images;
    return standalone.frame_generation_image == image
        || (!standalone.frame_generation.empty() && _wcsicmp(standalone.frame_generation.c_str(), path) == 0);
  };
  for (HMODULE borrowed : loaded) {
    wchar_t path[32768] = {};
    if (GetModuleFileNameW(borrowed, path, static_cast<DWORD>(std::size(path))) == 0) continue;
    const wchar_t* name = std::wcsrchr(path, L'\\');
    name = name == nullptr ? path : name + 1;
    if (_wcsicmp(name, L"libxess_fg.dll") != 0 && _wcsicmp(name, L"libxess_fg_dx12.dll") != 0) continue;
    {
      std::shared_lock install(internal::install_mutex, std::try_to_lock);
      if (!install.owns_lock()) return;
      // A scanner reference must not pin a reserved stock image across an
      // independent XeFG mode change. Drop this lock before loader calls.
      if (reserved(borrowed, path)) continue;
    }
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(borrowed), &module)) continue;
    const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> module_reference(module, FreeLibrary);
    std::unique_lock install(internal::install_mutex, std::try_to_lock);
    if (!install.owns_lock()) return;
    if (reserved(module, path)) continue;
    for (size_t index = 0; index < internal::modules.size(); ++index) {
      auto& slot = internal::modules[index];
      if (slot.installed) {
        if (slot.module == module) break;
        continue;
      }
      std::array<void*, internal::EXPORTS.size()> exports{};
      bool complete = true;
      size_t available = 0;
      for (size_t i = 0; i < exports.size(); ++i) {
        exports[i] = reinterpret_cast<void*>(GetProcAddress(module, internal::EXPORTS[i]));
        available += exports[i] != nullptr;
        // Older public runtimes always interpolate UI and have no dynamic
        // composition setter. Absence keeps the documented disabled default.
        if (i != 7 && i != 9 && i != internal::LATENCY_BIND
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
            && i != 10
#endif
        ) {
          complete &= exports[i] != nullptr;
        }
      }
      if (!complete) break;
      HMODULE pinned = nullptr;
      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
              reinterpret_cast<LPCWSTR>(module), &pinned)) break;
      slot.module = module;
      slot.real = exports;
      const auto detours = (index == 0 ? internal::SdkDetours<0>() : internal::SdkDetours<1>());
      std::array<detour_guard::Hook, internal::EXPORTS.size()> hooks;
      for (size_t i = 0; i < hooks.size(); ++i) hooks[i] = {
          .name = internal::EXPORTS[i], .real = &slot.real[i], .detour = detours[i], .record = &slot.records[i]};
      size_t failed = 0;
      const auto attached = detour_guard::AttachAll(hooks, &failed);
      slot.installed = attached != 0;
      slot.complete = attached == available;
      retry |= attached == 0;
      break;
    }
  }
  if (!retry) internal::module_bytes.store(needed, std::memory_order_release);
}

}  // namespace renodx::addons::dlss5::fg::xefg
