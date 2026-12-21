/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// The Direct3D 11 bridge: Path B, hybrid form (PLAN_DX11_V68.md 4.2, decided
// 2026-09-22; ledger PLAN_REHAB_V7.md 12 item 5).
//
// Included by dlssnr.hpp INSIDE namespace internal, just before InstallHooks,
// so it sees the whole D3D12 pipeline it feeds.  It is not a standalone
// header and must never be included anywhere else.
//
// Why a bridge at all.  The signed NR runtime has no D3D11 path: its D3D11
// init returns 0xBAD00001 (FeatureNotSupported, probe K5) and the NGX core's
// D3D11 create of feature 18 returns 0xBAD00012 (NotImplemented, K4).  So NR
// in a D3D11 game means a D3D12 device in the same process, and the frame
// crossing the API boundary through shared textures and shared fences.  That
// is forced by the runtime; the choices below are the ones that were open.
//
// What runs, per frame, inside the game's own D3D11 DLSS evaluate (after
// upscaling, the default):
//
//   1. the game's DLSS runs first, untouched (real());
//   2. its Output, MotionVectors and Depth are copied into shared twins on
//      the game's immediate context (depth with stencil goes through a
//      cs_5_0 pass, because R24G8/R32G8X24 cannot be shared - probe X1);
//   3. the context signals a shared fence and flushes;
//   4. an addon-owned D3D12 queue waits on it and executes one command list
//      that ProcessInline recorded - the SAME after-upscale pipeline D3D12
//      games get, reading the game's NGX block through bridge::ParameterView,
//      which answers the resource keys with the D3D12 twins;
//   5. the queue signals the shared, GPU-only completion fence. With
//      completion proved, the D3D11 context orders its copy-back through
//      that fence.
//
// Before upscaling (NRPreUpscale=1) the same handshake runs BEFORE real():
// the game's Color is copied into a twin instead of its Output, the list is
// ProcessInlinePreSR's (the D3D12 games' pre-SR pipeline) and ends by
// copying NR's result back into that twin, and after the GPU wait the game's
// Color key points at the twin for the duration of real() only
// (bridge::ScopedD3D11Redirect).  The game's DLSS then upscales NR's image.
// A mixed Render/Upscaled chain uses both transactions and proves each
// delivery with `done` before exposing the twin. Its bounded CPU event wait
// prevents a watchdog rescue from feeding unfinished data into native SR.
//
// Both modes copy.  Redirecting the game's Output to a twin instead (probe
// X3, "direct mode") would save one copy each way, and is not built: on an
// idle GPU the whole bridge costs 0.2-0.25 ms per frame over NR itself (the
// 8-9 ms first quoted for alpha45 was measured under a GPU miner's load,
// which doubled NR's own time too), so the saving does not pay for a second
// way of writing into the game's DLSS block.  NR runs before the game's
// HUD, once per DLSS evaluate.  The game's DLSS is never replaced (the
// community bridge's route) - if anything here fails, the frame keeps the
// image the game's own DLSS produced.
//
// Ownership and lifetime:
//
//   - the private device is created on the D3D11 device's adapter.  D3D12
//     devices are per-adapter singletons, so a third-party tool's device on
//     the same adapter is the same object; ReShade wraps it and fires
//     init_device, which bridge_creating_device keeps this addon from
//     treating as a D3D12 game.  Every bridge object lives on the NATIVE
//     device, so ReShade never sees the bridge's queue, lists or resources;
//     the proxy is kept only so ReShade's own reference stays balanced, and
//     is released last;
//   - a ring of kBridgeRing allocator/list pairs, reused only once the
//     private done fence proves the GPU finished with them (else
//     bridge_busy - the frame keeps the game's image, nothing waits);
//   - after kBridgeWatchdogNs of D3D12-side time, the watchdog advances
//     its rescue fence and wakes ordinary delivery to keep the original
//     image. Only the GPU advances completion;
//   - lock order: the game device's critical section before runtime_mutex
//     (BridgeDeviceLock);
//   - teardown drains the queue before NR state is released and releases the
//     device after it (Shutdown).
//
// Every way a bridged evaluate can end without NR is a named decline
// (declines.hpp: bridge_down, bridge_format, bridge_busy, bridge_timeout,
// bridge_lost, d3d11_deferred), so T-SILENT holds on D3D11 as on D3D12.
//
// The Present hook point (NRHookPoint=2) drives the same run path from the
// present (present_path.hpp RunPresentPath) with a parameter block of its
// own whose Color and Output are the back buffer; the game's evaluates then
// only copy their guides (CapturePresentGuides11).

#pragma once

// ---------------------------------------------------------------------------
// Storage: the D3D11 NGX detours
// ---------------------------------------------------------------------------

// One slot per detoured module copy, like the D3D12 family (each copy calls
// its own original - see ngx_slot_real), and separate from it: a module that
// exports both APIs is patched by two independent transactions.
inline NgxModuleReal ngx11_slot_real[kMaxNgxSlots];
inline bool ngx11_slot_used[kMaxNgxSlots] = {};
inline HMODULE ngx11_slot_module[kMaxNgxSlots] = {};
inline std::unordered_map<HMODULE, NgxHookRetry> ngx11_failed_modules;
// Candidate copies that export no D3D11 evaluate at all (the DLSS plugin
// copies of some SDK versions): checked once per image, then skipped.  The
// value is the image's detour_guard::ImageIdentity, so a different module
// loaded at the same base later is checked again.
inline std::unordered_map<HMODULE, uint64_t> ngx11_absent_modules;
inline NgxSlotGuard ngx11_slot_guard[kMaxNgxSlots];
inline std::unordered_set<HMODULE> ngx11_refused_modules;
inline std::atomic_bool ngx11_any_hooked{false};
// Latched like ngx_ever_hooked, for the funnel and the telemetry gate.
inline std::atomic_bool ngx11_ever_hooked{false};
// Entry tallies, incremented as the first statement of every wrapper (the
// "installed is not entered" rule, see ngx_entry_create).
inline std::atomic_uint64_t ngx11_entry_create[kMaxNgxSlots];
inline std::atomic_uint64_t ngx11_entry_evaluate[kMaxNgxSlots];
inline std::atomic_uint64_t ngx11_entry_evaluate_c[kMaxNgxSlots];
inline std::atomic_uint64_t ngx11_entry_release[kMaxNgxSlots];
inline std::atomic_uint32_t logged_create11_ids{0};
inline std::atomic_uint32_t logged_create11_result_ids{0};
// A registered DLSS evaluate reached the bridge: the user hint's "DLSS was
// seen" for a session whose create slipped past the hooks.
inline std::atomic_bool ngx11_dlss_evaluate_seen{false};

// A plugin copy forwarding into the core copy re-enters the detour.  Only
// the outermost entry on a thread does any work; every inner one forwards.
// (NgxNesting, evaluate_chain.hpp).
inline thread_local uint32_t ngx11_call_depth = 0;

// The span of an ID3D11DeviceContext vtable this addon may read through the
// game's pointer (A-1): IUnknown 3 + ID3D11DeviceChild 4 + 108 methods.
inline constexpr std::size_t kD3D11ContextVtableBytes = 115 * sizeof(void*);

// ---------------------------------------------------------------------------
// Storage: the bridge
// ---------------------------------------------------------------------------

inline constexpr uint32_t kBridgeRing = 6;
inline constexpr int64_t kBridgeWatchdogNs = 500'000'000;
// The bridge is lost when the watchdog released kBridgeMaxTimeouts stalled
// submissions within kBridgeLostWindowNs: a stall rate, not a session total,
// so three unrelated hitches far apart do not switch NR off for the session.
inline constexpr uint32_t kBridgeMaxTimeouts = 3;
inline constexpr int64_t kBridgeLostWindowNs = 60'000'000'000;

enum class BridgeState : uint8_t { kDown = 0, kStarting, kUp, kLost };
inline const char* BridgeStateName(BridgeState state) {
  switch (state) {
    case BridgeState::kDown: return "down";
    case BridgeState::kStarting: return "starting";
    case BridgeState::kUp: return "up";
    case BridgeState::kLost: return "lost";
  }
  return "down";
}

struct BridgeSlot {
  std::shared_ptr<temporal_backend::client::Dx12Context> temporal;
  temporal_backend::OutputDx12 temporal_output;

  ID3D12CommandAllocator* allocator = nullptr;
  ID3D12GraphicsCommandList* list = nullptr;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> guide_allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> guide_list;
  // The final bridge completion owns both recordings.
  uint64_t value = 0;
};

struct Bridge {
  // The game's immediate context with ReShade's wrapper peeled off, for
  // identity only (every evaluate compares against it).
  ID3D11DeviceContext* context_native = nullptr;
  ID3D11DeviceContext4* context11 = nullptr;
  // The game device's critical section (BridgeDeviceLock).  Null when the
  // context does not expose it, which keeps the pre-rc11 behaviour.
  ID3D11Multithread* multithread = nullptr;
  ID3D11Device* device11_base = nullptr;
  ID3D11Device5* device11 = nullptr;
  // Feature 1 and Feature 18 use this same live D12 device. A DLAA toggle
  // retires its output, not the SDK initialization of the bridge device.
  std::shared_ptr<native_dlaa::SessionDx12> dlaa_session;
  ID3D12Device* proxy12 = nullptr;
  ID3D12Device* device12 = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  temporal_backend::standalone_xefg_output::BridgeCopyOrder xefg_copy_order;
  BridgeSlot ring[kBridgeRing];
  // `in` orders the D3D11 inputs. `done` orders D3D11 consumption, reuse
  // and retirement. Only the D3D12 queue signals `done`. `out` is the CPU
  // rescue fence and never orders access to the twins.
  ID3D12Fence* fence_in12 = nullptr;
  ID3D12Fence* fence_out12 = nullptr;
  ID3D12Fence* fence_done12 = nullptr;
  // Only the same direct queue can publish the earlier guide readback.
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_guide;
  ID3D11Fence* fence_in11 = nullptr;
  ID3D11Fence* fence_done11 = nullptr;
  ID3D11ComputeShader* depth_cs = nullptr;
  ID3D11ComputeShader* motion_cs = nullptr;
  HANDLE completion_event = nullptr;
  HANDLE watchdog = nullptr;
};
inline Bridge bridge;

inline std::atomic<BridgeState> bridge_state{BridgeState::kDown};
// The bridge objects exist (state up or lost) - the swapchain teardown's
// "is there anything to release" question.
inline std::atomic_bool bridge_device_live{false};
// The native COM identity (utils::directx::NativeIdentity) of the game's
// D3D11 device while the bridge serves it: what the destroy_swapchain and
// destroy_device handlers match against, on whatever thread they run.  A
// value to compare, never dereferenced, so a teardown racing ReleaseBridge
// reads nothing that is being released.
inline std::atomic<IUnknown*> bridge_device11_identity{nullptr};
// Latched: the bridge came up at least once (the funnel's list_hooks_live
// rung on D3D11 - the bridge's own list is what NR is recorded on).
inline std::atomic_bool bridge_ever_live{false};
// Set around the bridge's D3D12CreateDevice / final proxy release, so
// init_device / destroy_device for the private device are not taken for a
// D3D12 game's.
inline thread_local bool bridge_creating_device = false;
inline thread_local bool bridge_releasing_device = false;
inline uint32_t bridge_attempts = 0;
inline uint64_t bridge_next_attempt_present = 0;

// The last fence value handed to the queue, published after the submit.
inline std::atomic_uint64_t bridge_submitted_value{0};
// Session total of watchdog releases (telemetry `timeouts=`); the lost
// decision reads bridge_trip_burst, the windowed rate.
inline std::atomic_uint32_t bridge_timeouts{0};
inline std::atomic_bool bridge_trip_burst{false};
inline std::atomic_bool bridge_tripped{false};
inline std::atomic_bool bridge_device_removed{false};
inline std::atomic_bool bridge_watchdog_stop{false};

// T-BRIDGE-SYNC's counters: signal = D3D11 fence signals, wait = D3D12 queue
// waits, submit = D3D12 submissions, wait11 = D3D11 GPU waits on the return
// fence.  skew = a step of the handshake failed after the frame's terminal
// was already named (the frame keeps the game's image).
inline std::atomic_uint64_t bridge_signals{0};
inline std::atomic_uint64_t bridge_waits{0};
inline std::atomic_uint64_t bridge_submits{0};
inline std::atomic_uint64_t bridge_waits11{0};
inline std::atomic_uint64_t bridge_skew{0};
// CPU waits for delivery when GPU completion has not already been proved,
// or when the strict stage contract requires its bounded completion wait.
inline uint64_t bridge_completion_waits = 0;
inline uint64_t bridge_completion_wait_ns = 0;
inline uint64_t bridge_completion_failures = 0;
// Cumulative CPU API spans, not GPU copy durations. runtime_mutex guards
// these alongside completion waits; telemetry deltas separate submission
// overhead from time blocked on the already-flushed GPU dependency chain.
struct BridgeCpuTiming {
  uint64_t samples = 0;
  uint64_t input_ns = 0;
  uint64_t submit_ns = 0;
  uint64_t completion_ns = 0;
  uint64_t return_ns = 0;
};
inline std::array<BridgeCpuTiming, 2> bridge_cpu_timing;
// A submission that withheld the D3D11 return Wait must finish before any
// later input copy can overwrite its twins, even after a mode switch.
inline uint64_t bridge_pending_delivery_value = 0;

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_dx11_lifetime.hpp"
#endif

// Two independently resident sets per source DLSS feature (Upscaled, Render),
// rebuilt only when that stage's surfaces change shape. runtime_mutex guards
// the map, completion counters and retired list.
struct BridgeSurfaceSet {
  std::shared_ptr<temporal_backend::client::Dx12Context> temporal;
  temporal_backend::client::Delivery temporal_nr_guides;
  temporal_backend::client::GuideSubmission temporal_nr_submission;
  uint8_t temporal_guide_sources = 0;

  D3D11_TEXTURE2D_DESC descs[bridge::kResourceKeyCount] = {};
  bool has_exposure = false;
  // The insertion point the set was built for (NRPreUpscale): it decides
  // which of Color and Output is a shared twin and which a stand-in.
  bool pre = false;
  // false = the build failed for these descs; the set is kept so the next
  // evaluate with the same shapes declines at once instead of rebuilding.
  bool usable = false;
  // A refusal that is not a property of the shape (LIFE-11: an allocation
  // or sharing failure, not an unsupported format): the build is retried
  // at present `retry_present` on the shared install-failure schedule, and
  // `attempts` carries across the retries.  0 = latched for the shape.
  uint64_t retry_present = 0;
  uint32_t attempts = 0;
  bool depth_convert = false;
  bool motion_convert = false;
  bool neutral_guides_seeded = false;
  // The surface NR runs on is a shared twin; the other one is a desc-only
  // D3D12 stand-in (a null D3D11 side), because both pipelines read the
  // descs of Color and Output but only their own surface's contents
  // (dlssnr.hpp DeriveFeatureState / IsDlssEvaluation).  After upscaling:
  // the Output twin, a Color stand-in.  Before: the Color twin, which also
  // carries NR's result back to the game's DLSS, and an Output stand-in.
  // The exposure texture's contents are read (feed v2, v6_exposure_scale),
  // so its shared twin is copied every evaluate - or
  // absent when it cannot be shared, which feed v2 reads as "no texture".
  ID3D11Texture2D* color11 = nullptr;
  ID3D12Resource* color12 = nullptr;
  ID3D11Texture2D* output11 = nullptr;
  ID3D12Resource* output12 = nullptr;
  ID3D11Texture2D* motion11 = nullptr;
  ID3D12Resource* motion12 = nullptr;
  ID3D11Texture2D* motion_stage = nullptr;
  ID3D11ShaderResourceView* motion_srv = nullptr;
  ID3D11UnorderedAccessView* motion_uav = nullptr;
  ID3D11Texture2D* depth11 = nullptr;
  ID3D12Resource* depth12 = nullptr;
  ID3D11Texture2D* depth_stage = nullptr;
  ID3D11ShaderResourceView* depth_srv = nullptr;
  ID3D11UnorderedAccessView* depth_uav = nullptr;
  ID3D11Texture2D* exposure11 = nullptr;
  ID3D12Resource* exposure12 = nullptr;
  uint64_t bytes = 0;
  uint64_t last_value = 0;
  uint64_t layout_generation = 0;
  output_framerate::SourceIdentity present_source;
  uint64_t present_source_sequence = 0;
};
inline std::unordered_map<const NVSDK_NGX_Handle*, std::array<BridgeSurfaceSet, 2>> bridge_sets;

struct BridgeRetired {
  std::shared_ptr<temporal_backend::client::Dx12Context> temporal;

  std::vector<ID3D12Resource*> resources;
  uint64_t value = 0;
};
inline std::vector<BridgeRetired> bridge_retired;
inline uint64_t bridge_sets_built = 0;

// ---------------------------------------------------------------------------
// Route decision (DX11Source)
// ---------------------------------------------------------------------------

// A DX11 bridge add-on of another project is loaded (the P4 foreign shape).
// Written by InstallHooks' full module scan.
inline std::atomic_bool foreign_dx11_tool_seen{false};

// Latches the D3D11 route once the process is known to present through
// D3D11 (its swapchain or first present).  auto = native unless a DX11
// bridge add-on of another project is loaded, which keeps every foreign
// session exactly what alpha44 made it; auto waits for one full module scan
// so that answer is not a guess.  PLAN_REHAB_V7.md D1 named foreign as the
// default; this build defaults to auto because foreign gives a D3D11 DLSS
// game no NR without an ini edit, which is the silent-nothing failure the
// compatibility policy ranks worst.
inline void DecideDx11Route() {
  if (dx11_route.load(std::memory_order_acquire) != kDx11RouteUndecided
      || !D3D11OnlySession()) {
    return;
  }
  const uint32_t source = dx11_source.load(std::memory_order_relaxed);
  if (source == kDx11SourceOff) return;
  if (source == kDx11SourceAuto
      && module_scans.load(std::memory_order_relaxed) == 0) {
    return;
  }
  const bool tool = foreign_dx11_tool_seen.load(std::memory_order_relaxed);
  const uint8_t route =
      source == kDx11SourceNative    ? kDx11RouteNative
      : source == kDx11SourceForeign ? kDx11RouteForeign
      : tool                         ? kDx11RouteForeign
                                     : kDx11RouteNative;
  uint8_t expected = kDx11RouteUndecided;
  if (!dx11_route.compare_exchange_strong(expected, route,
                                          std::memory_order_acq_rel)) {
    return;
  }
  const char* const source_name = source == kDx11SourceNative  ? "native"
                                  : source == kDx11SourceForeign ? "foreign"
                                                                 : "auto";
  Log(reshade::log::level::info,
      std::string("DX11Source=") + source_name
          + (route == kDx11RouteNative
                 ? " resolved to the native route: this process presents"
                   " through Direct3D 11, so the game's own Direct3D 11 DLSS"
                   " is served through the Direct3D 11 bridge"
                 : std::string(" resolved to the foreign route: a third-party"
                               " tool's Direct3D 12 evaluates are served and"
                               " the game's own Direct3D 11 DLSS is not"
                               " detoured")
                       + (source == kDx11SourceAuto
                              ? " (a Direct3D 11 bridge add-on of another"
                                " project is loaded)"
                              : "")));
}

// ---------------------------------------------------------------------------
// Declines and loss
// ---------------------------------------------------------------------------

inline std::atomic_uint32_t logged_bridge_declines{0};

// Counts a bridged evaluate's terminal and states the first of each kind.
// The line carries the tag in brackets so T-EXPLAIN (RENODX_E2E_EXPECT=
// decline:<tag>) can match it.
inline void DeclineBridgedEvaluate(NrDeclineReason reason, const char* why) {
  CountNrDecline(reason);
  const uint32_t bit = 1u << (static_cast<uint32_t>(reason) & 31u);
  if ((logged_bridge_declines.fetch_or(bit) & bit) != 0) return;
  Log(reshade::log::level::warning,
      std::string("NR declined an evaluate [")
          + kNrDeclineTags[static_cast<size_t>(reason)] + "]: " + why
          + "; the frame keeps the game's own image");
}

inline void MarkBridgeLost(const char* why) {
  if (bridge_state.exchange(BridgeState::kLost, std::memory_order_acq_rel)
      == BridgeState::kLost) {
    return;
  }
  Log(reshade::log::level::error,
      std::string("D3D11 bridge lost: ") + why
          + "; Neural Rendering stays off for the rest of this Direct3D 11 session");
}

// ---------------------------------------------------------------------------
// Surface sets
// ---------------------------------------------------------------------------

// Caller holds runtime_mutex.  D3D11 objects go at once (the D3D11 runtime
// defers destruction until its GPU work is done); D3D12 resources wait for
// the done fence to pass the last value that used them.
inline void RetireBridgeSet(BridgeSurfaceSet&& set) {
  if (set.present_source.handle != 0) {
    output_framerate::ForgetSourceOutput(set.present_source.handle, &set.present_source);
  }
  ReleaseCom(set.color11);
  ReleaseCom(set.output11);
  ReleaseCom(set.motion11);
  ReleaseCom(set.motion_stage);
  ReleaseCom(set.motion_srv);
  ReleaseCom(set.motion_uav);
  ReleaseCom(set.depth11);
  ReleaseCom(set.depth_stage);
  ReleaseCom(set.depth_srv);
  ReleaseCom(set.depth_uav);
  ReleaseCom(set.exposure11);
  BridgeRetired retired;
  retired.temporal = std::move(set.temporal);
  retired.value = set.last_value;
  for (ID3D12Resource* resource :
       {set.color12, set.output12, set.motion12, set.depth12, set.exposure12}) {
    if (resource != nullptr) retired.resources.push_back(resource);
  }
  if (!retired.resources.empty() || retired.temporal != nullptr) bridge_retired.push_back(std::move(retired));
}

inline void RetireBridgeSetLocked(const NVSDK_NGX_Handle* handle) {
  const auto found = bridge_sets.find(handle);
  if (found == bridge_sets.end()) return;
  for (auto& set : found->second) RetireBridgeSet(std::move(set));
  bridge_sets.erase(found);
}

inline void DrainBridgeRetired(uint64_t done) {
  for (auto it = bridge_retired.begin(); it != bridge_retired.end();) {
    if (it->value <= done) {
      for (ID3D12Resource* resource : it->resources) resource->Release();
      it = bridge_retired.erase(it);
    } else {
      ++it;
    }
  }
}

// A D3D11 texture shared with the private D3D12 device and opened there
// (the X1 11-to-12 share: SHARED_NTHANDLE | SHARED, GENERIC_ALL, opened with
// UAV | SIMULTANEOUS_ACCESS flags on the D3D12 side).  Returns the failing
// step's HRESULT, which tells an unsupported format from an allocation
// failure (LIFE-11).
inline HRESULT CreateSharedTwin(const D3D11_TEXTURE2D_DESC& source,
                                DXGI_FORMAT format, UINT bind,
                                ID3D11Texture2D** twin11,
                                ID3D12Resource** twin12) {
  D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support{.InFormat = format};
  if (SUCCEEDED(bridge.device11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support)))
      && (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_SHAREABLE) == 0) return DXGI_ERROR_UNSUPPORTED;
  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = source.Width;
  desc.Height = source.Height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = bind;
  desc.MiscFlags =
      D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
  HRESULT hr = bridge.device11->CreateTexture2D(&desc, nullptr, twin11);
  if (FAILED(hr) || *twin11 == nullptr) return FAILED(hr) ? hr : E_FAIL;
  IDXGIResource1* dxgi = nullptr;
  HANDLE shared = nullptr;
  hr = (*twin11)->QueryInterface(IID_PPV_ARGS(&dxgi));
  if (SUCCEEDED(hr)) {
    hr = dxgi->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &shared);
  }
  ReleaseCom(dxgi);
  if (SUCCEEDED(hr)) hr = bridge.device12->OpenSharedHandle(shared, IID_PPV_ARGS(twin12));
  if (shared != nullptr) CloseHandle(shared);
  if (SUCCEEDED(hr) && *twin12 != nullptr) return S_OK;
  ReleaseCom(*twin11);
  ReleaseCom(*twin12);
  return FAILED(hr) ? hr : E_FAIL;
}

// A desc-only D3D12 stand-in for a D3D11 surface the pipeline reads the
// shape of but never the contents of: a reserved resource (no memory), or a
// committed one where tiled resources are unavailable for the format.
// Returns the committed attempt's HRESULT on failure.
inline HRESULT CreateStandIn12(const D3D11_TEXTURE2D_DESC& source,
                               ID3D12Resource** resource) {
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = source.Width;
  desc.Height = source.Height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = source.Format;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE;
  if (SUCCEEDED(bridge.device12->CreateReservedResource(
          &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
          IID_PPV_ARGS(resource)))) {
    return S_OK;
  }
  desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  return bridge.device12->CreateCommittedResource(
      &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
      nullptr, IID_PPV_ARGS(resource));
}

inline bool SameSurface(const D3D11_TEXTURE2D_DESC& a,
                        const D3D11_TEXTURE2D_DESC& b) {
  return a.Width == b.Width && a.Height == b.Height && a.Format == b.Format
         && a.SampleDesc.Count == b.SampleDesc.Count
         && a.BindFlags == b.BindFlags;
}

inline std::string DescribeSurface(const D3D11_TEXTURE2D_DESC& desc) {
  char text[96];
  std::snprintf(text, sizeof(text), "%ux%u fmt=%u samples=%u bind=0x%X",
                desc.Width, desc.Height, static_cast<unsigned>(desc.Format),
                desc.SampleDesc.Count, desc.BindFlags);
  return text;
}

// Fault injection for LIFE-11's retry, read once like
// RENODX_NR_TEST_FAIL_NGX_HOOK: the first <n> surface-set builds fail the way
// an E_OUTOFMEMORY does.  Caller holds runtime_mutex.
inline bool ConsumeTestBridgeSetFailure() {
  static uint32_t left = [] {
    char buffer[16] = {};
    size_t length = 0;
    return getenv_s(&length, buffer, sizeof(buffer),
                    "RENODX_NR_TEST_FAIL_BRIDGE_SET") == 0
                   && length != 0
               ? static_cast<uint32_t>(strtoul(buffer, nullptr, 10))
               : 0u;
  }();
  if (left == 0) return false;
  --left;
  return true;
}

// The watchdog's positive control (TIME-02), read once the same way:
// RENODX_NR_TEST_BRIDGE_STALL=<n> makes the n-th bridge submission's D3D12
// side wait for its own `out` value before its list runs.  Only the
// watchdog's CPU signal of `out` releases that wait, and `in` has arrived by
// then, so it is a D3D12-side stall of exactly the kind the watchdog exists
// for, whatever the host's CPU does meanwhile.  0 = off.
inline uint64_t TestBridgeStallValue() {
  static const uint64_t value = [] {
    char buffer[24] = {};
    size_t length = 0;
    return getenv_s(&length, buffer, sizeof(buffer),
                    "RENODX_NR_TEST_BRIDGE_STALL") == 0
                   && length != 0
               ? strtoull(buffer, nullptr, 10)
               : 0ull;
  }();
  return value;
}

// Caller holds runtime_mutex.  Returns the handle's usable set for these
// surfaces and insertion point, building (or rebuilding) it on a change;
// nullptr when the surfaces cannot cross, with `refusal` naming the decline:
// bridge_format for a refusal latched on the shape, bridge_down while an
// allocation failure waits out its retry (LIFE-11).  `at_present` (the
// Present hook point's stream, whose Output is the back buffer) only names
// the mode in the build line.
inline BridgeSurfaceSet* EnsureBridgeSet(const NVSDK_NGX_Handle* handle,
                                         ID3D11Texture2D* const* textures,
                                         bool pre,
                                         bool at_present,
                                         NrDeclineReason* refusal) {
  using bridge::ResourceKey;
  const auto key = [](ResourceKey k) { return static_cast<size_t>(k); };
  D3D11_TEXTURE2D_DESC descs[bridge::kResourceKeyCount] = {};
  for (size_t i = 0; i < bridge::kResourceKeyCount; ++i) {
    if (textures[i] != nullptr) textures[i]->GetDesc(&descs[i]);
  }
  const bool has_exposure = textures[key(ResourceKey::kExposureTexture)] != nullptr;
  uint32_t attempts = 0;
  auto& resident = bridge_sets[handle][pre ? 1 : 0];
  if (resident.descs[key(ResourceKey::kColor)].Width != 0) {
    const BridgeSurfaceSet& set = resident;
    bool same = set.has_exposure == has_exposure && set.pre == pre;
    for (size_t i = 0; same && i < bridge::kResourceKeyCount; ++i) {
      if (i == key(ResourceKey::kExposureTexture) && !has_exposure) continue;
      same = SameSurface(set.descs[i], descs[i]);
    }
    if (same && set.usable) return &resident;
    if (same && (set.retry_present == 0 || present_generation < set.retry_present)) {
      *refusal = set.retry_present == 0 ? NrDeclineReason::kBridgeFormat
                                        : NrDeclineReason::kBridgeDown;
      return nullptr;
    }
    // Same shape here is a transient refusal whose retry is due.
    if (same) attempts = set.attempts;
    // A retired twin's address can be reused by the next one; the workset
    // keyed by it (the surface NR runs on) must go with it, or the new twin
    // inherits scratch dimensioned for the old shape.
    RetireWorkset(WorksetKey{handle, set.pre ? set.color12 : set.output12, set.pre});
    RetireBridgeSet(std::move(resident));
    resident = {};
  }

  BridgeSurfaceSet set;
  std::copy(std::begin(descs), std::end(descs), std::begin(set.descs));
  set.has_exposure = has_exposure;
  set.pre = pre;
  const D3D11_TEXTURE2D_DESC& color = descs[key(ResourceKey::kColor)];
  const D3D11_TEXTURE2D_DESC& output = descs[key(ResourceKey::kOutput)];
  const D3D11_TEXTURE2D_DESC& motion = descs[key(ResourceKey::kMotionVectors)];
  const D3D11_TEXTURE2D_DESC& depth = descs[key(ResourceKey::kDepth)];
  const char* failure = nullptr;
  std::string identities;
  // LIFE-11: E_INVALIDARG and DXGI_ERROR_UNSUPPORTED are the runtime saying
  // the format or binding cannot be created or shared - a property of the
  // shape, latched as before.  Any other failed create (E_OUTOFMEMORY under
  // VRAM pressure at a load or an alt-tab, a shared-handle failure) is not,
  // and makes the refusal a retry.
  HRESULT transient = S_OK;
  const auto created = [&transient](HRESULT hr) {
    if (FAILED(hr) && hr != E_INVALIDARG && hr != DXGI_ERROR_UNSUPPORTED) {
      transient = hr;
    }
    return SUCCEEDED(hr);
  };
  // Every surface the bridge copies must live on the device of the context
  // that copies it.  Compared by native identity: ReShade detours
  // ID3D11Resource::GetDevice to answer with its device PROXY (unless the
  // device has VIDEO_SUPPORT), while device11_base is the native device the
  // unwrapped context reports.  alpha45 compared the raw pointers and
  // declined every evaluate of God of War (Flags = 0) as bridge_format.
  for (const ResourceKey copied :
       {pre ? ResourceKey::kColor : ResourceKey::kOutput,
        ResourceKey::kMotionVectors, ResourceKey::kDepth}) {
    ID3D11Device* owner = nullptr;
    textures[key(copied)]->GetDevice(&owner);
    if (failure == nullptr
        && !renodx::utils::directx::SameNativeObject(owner, bridge.device11_base)) {
      failure = copied == ResourceKey::kOutput
                    ? "the DLSS output lives on a different D3D11 device than the"
                      " context that evaluated it"
                : copied == ResourceKey::kColor
                    ? "the DLSS input color lives on a different D3D11 device"
                      " than the context that evaluated it"
                    : "the motion vectors or the depth live on a different D3D11"
                      " device than the context that evaluated them";
      char text[160];
      std::snprintf(text, sizeof(text),
                    "; native identities: surface=%p reported=%p context=%p",
                    static_cast<void*>(renodx::utils::directx::NativeIdentity(owner)),
                    static_cast<void*>(owner),
                    static_cast<void*>(
                        renodx::utils::directx::NativeIdentity(bridge.device11_base)));
      identities = text;
    }
    ReleaseCom(owner);
  }
  if (failure == nullptr && (motion.SampleDesc.Count != 1 || depth.SampleDesc.Count != 1)) {
    failure = "multisampled motion vectors or depth cannot be copied into a"
              " single-sample twin";
  }
  if (failure == nullptr && pre && color.SampleDesc.Count != 1) {
    failure = "a multisampled input color cannot be copied into a single-sample"
              " twin";
  }
  if (failure == nullptr && ConsumeTestBridgeSetFailure()) {
    transient = E_OUTOFMEMORY;
    failure = "RENODX_NR_TEST_FAIL_BRIDGE_SET: injected allocation failure";
  }
  if (failure == nullptr && !pre
      && !created(CreateSharedTwin(
          output, output.Format,
          D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
          &set.output11, &set.output12))) {
    failure = "the output format cannot be shared as a UAV twin";
  }
  // The guides (and the pre-upscale color twin) are only read as shader
  // resources - and copied into - on either side; try the binds a format is
  // most likely to support first.
  constexpr UINT kGuideBinds[] = {
      D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
      D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
      D3D11_BIND_SHADER_RESOURCE,
  };
  if (failure == nullptr && pre) {
    bool made = false;
    for (UINT bind : kGuideBinds) {
      if ((made = created(CreateSharedTwin(color, color.Format, bind,
                                           &set.color11, &set.color12)))) {
        break;
      }
    }
    if (!made) failure = "the input color format cannot be shared";
  }
  if (failure == nullptr) {
    bool made = false;
    for (UINT bind : kGuideBinds) {
      if ((made = created(CreateSharedTwin(motion, motion.Format, bind,
                                           &set.motion11, &set.motion12)))) {
        break;
      }
    }
    if (!made && motion.Format == DXGI_FORMAT_R32G32_FLOAT && SUCCEEDED(transient)) {
      // Some D3D11 drivers cannot share RG32_FLOAT with D3D12. Expand only
      // its channel count: both motion components remain full float32.
      set.motion_convert = true;
      if (bridge.motion_cs == nullptr) {
        made = created(bridge.device11->CreateComputeShader(
            __bridge_motion.data(), __bridge_motion.size(), nullptr, &bridge.motion_cs));
      } else {
        made = true;
      }
      D3D11_TEXTURE2D_DESC stage = motion;
      stage.MipLevels = 1;
      stage.ArraySize = 1;
      stage.Usage = D3D11_USAGE_DEFAULT;
      stage.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      stage.CPUAccessFlags = 0;
      stage.MiscFlags = 0;
      if (made) {
        made = created(bridge.device11->CreateTexture2D(&stage, nullptr, &set.motion_stage))
               && created(bridge.device11->CreateShaderResourceView(set.motion_stage, nullptr, &set.motion_srv))
               && created(CreateSharedTwin(motion, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                            D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
                                            &set.motion11, &set.motion12))
               && created(bridge.device11->CreateUnorderedAccessView(set.motion11, nullptr, &set.motion_uav));
      }
    }
    if (!made) {
      failure = set.motion_convert ? "the float32 motion conversion surfaces could not be created"
                                   : "the motion-vector format cannot be shared";
    }
  }
  if (failure == nullptr && (depth.BindFlags & D3D11_BIND_DEPTH_STENCIL) != 0) {
    // A depth-stencil surface: copy into a private stage of the same
    // format, read its depth plane through an SRV, write an R32_FLOAT twin
    // (probe X1's XD route).
    set.depth_convert = true;
    DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;
    switch (depth.Format) {
      case DXGI_FORMAT_R24G8_TYPELESS: view = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; break;
      case DXGI_FORMAT_R32G8X24_TYPELESS: view = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; break;
      case DXGI_FORMAT_R32_TYPELESS: view = DXGI_FORMAT_R32_FLOAT; break;
      case DXGI_FORMAT_R16_TYPELESS: view = DXGI_FORMAT_R16_UNORM; break;
      default: break;
    }
    D3D11_TEXTURE2D_DESC stage = depth;
    stage.MipLevels = 1;
    stage.ArraySize = 1;
    stage.Usage = D3D11_USAGE_DEFAULT;
    stage.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    stage.CPUAccessFlags = 0;
    stage.MiscFlags = 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = view;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav = {};
    uav.Format = DXGI_FORMAT_R32_FLOAT;
    uav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    if (view == DXGI_FORMAT_UNKNOWN) {
      failure = "the depth-stencil format is typed, so its depth plane has no"
                " shader view";
    } else if (bridge.depth_cs == nullptr) {
      failure = "the depth conversion shader could not be created";
    } else if (!created(bridge.device11->CreateTexture2D(&stage, nullptr,
                                                         &set.depth_stage))
               || !created(bridge.device11->CreateShaderResourceView(
                   set.depth_stage, &srv, &set.depth_srv))
               || !created(CreateSharedTwin(depth, DXGI_FORMAT_R32_FLOAT,
                                            D3D11_BIND_UNORDERED_ACCESS
                                                | D3D11_BIND_SHADER_RESOURCE,
                                            &set.depth11, &set.depth12))
               || !created(bridge.device11->CreateUnorderedAccessView(
                   set.depth11, &uav, &set.depth_uav))) {
      failure = "the depth conversion surfaces could not be created";
    }
  } else if (failure == nullptr) {
    bool made = false;
    for (UINT bind : kGuideBinds) {
      if ((made = created(CreateSharedTwin(depth, depth.Format, bind,
                                           &set.depth11, &set.depth12)))) {
        break;
      }
    }
    if (!made) failure = "the depth format cannot be shared";
  }
  if (failure == nullptr
      && !created(CreateStandIn12(pre ? output : color,
                                  pre ? &set.output12 : &set.color12))) {
    failure = "the color/output stand-in could not be created";
  }
  // The exposure twin is optional: every exposure outcome keeps the set, and
  // the build line names it.
  std::string exposure_note = has_exposure ? ", exposure shared" : "";
  if (failure == nullptr && has_exposure) {
    const D3D11_TEXTURE2D_DESC& exposure = descs[key(ResourceKey::kExposureTexture)];
    ID3D11Device* owner = nullptr;
    textures[key(ResourceKey::kExposureTexture)]->GetDevice(&owner);
    const bool same_device =
        renodx::utils::directx::SameNativeObject(owner, bridge.device11_base);
    ReleaseCom(owner);
    bool made = false;
    if (same_device && exposure.SampleDesc.Count == 1) {
      for (UINT bind : kGuideBinds) {
        if ((made = SUCCEEDED(CreateSharedTwin(exposure, exposure.Format, bind,
                                               &set.exposure11,
                                               &set.exposure12)))) {
          break;
        }
      }
    }
    if (!made) {
      exposure_note = std::string(", exposure not shared (")
          + (!same_device                       ? "another D3D11 device"
             : exposure.SampleDesc.Count != 1 ? "multisampled"
                                              : "format cannot be shared")
          + ": feed v2 reads no exposure texture on this shape)";
    }
  }
  if (failure != nullptr) {
    // Never submitted: last_value is 0, so the next drain releases it.
    RetireBridgeSet(std::move(set));
    BridgeSurfaceSet refused;
    std::copy(std::begin(descs), std::end(descs), std::begin(refused.descs));
    refused.has_exposure = has_exposure;
    // Before rc11 this stayed false, so no pre-upscale evaluate matched the
    // refused shape: each one rebuilt the set and logged this line again.
    refused.pre = pre;
    const std::string shape =
        std::string("D3D11 bridge: the surfaces cannot cross (") + failure
        + "): "
        + (pre ? "color " + DescribeSurface(color)
               : "output " + DescribeSurface(output))
        + ", motion " + DescribeSurface(motion) + ", depth "
        + DescribeSurface(depth) + identities;
    *refusal = FAILED(transient) ? NrDeclineReason::kBridgeDown
                                 : NrDeclineReason::kBridgeFormat;
    if (FAILED(transient)) {
      refused.attempts = attempts;
      bool announce = false;
      const uint64_t delay = NoteHookInstallFailure(
          refused.attempts, refused.retry_present, announce);
      if (announce) {
        char tail[160];
        std::snprintf(tail, sizeof(tail),
                      "; hr=0x%08X is not a format refusal, so the shape"
                      " declines as bridge_down and is built again in %llu"
                      " presents (attempt %u)",
                      static_cast<uint32_t>(transient),
                      static_cast<unsigned long long>(delay), refused.attempts);
        Log(reshade::log::level::warning, shape + tail);
      }
    } else {
      Log(reshade::log::level::warning,
          shape + "; this shape declines as bridge_format until it changes");
    }
    resident = std::move(refused);
    return nullptr;
  }
  for (ID3D12Resource* shared :
       {pre ? set.color12 : set.output12, set.motion12, set.depth12, set.exposure12}) {
    if (shared == nullptr) continue;
    const D3D12_RESOURCE_DESC desc = shared->GetDesc();
    set.bytes += bridge.device12->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
  }
  set.usable = true;
  ++bridge_sets_built;
  set.layout_generation = bridge_sets_built;
  Log(reshade::log::level::info,
      "D3D11 bridge: surface set built: "
          + (pre ? "color " + DescribeSurface(color)
                 : "output " + DescribeSurface(output))
          + ", motion " + DescribeSurface(motion)
          + (set.motion_convert ? " (expanded to RGBA32_FLOAT)" : " (copied)") + ", depth "
          + DescribeSurface(depth)
          + (set.depth_convert ? " (converted to R32_FLOAT)" : " (copied)")
          + exposure_note
          + ", " + std::to_string((set.bytes + (1u << 20) - 1) >> 20)
          + " MiB shared, mode="
          + (pre ? "pre" : at_present ? "present" : "after")
          + (attempts != 0 ? ", after " + std::to_string(attempts)
                                 + " failed allocation attempt(s)"
                           : ""));
  resident = std::move(set);
  return &resident;
}

// ---------------------------------------------------------------------------
// Bring-up, watchdog, teardown
// ---------------------------------------------------------------------------

inline void PreloadNrRuntime(ID3D12Device* device, bool for_vulkan);

struct BridgeWatchdogParams {
  ID3D12Fence* in = nullptr;
  ID3D12Fence* done = nullptr;
  ID3D12Fence* out = nullptr;
  HMODULE module = nullptr;
  HANDLE completion_event = nullptr;
};

// The watchdog holds its own references to the fences, event and module,
// so neither a teardown that gives up waiting for it nor an add-on unload can
// pull anything out from under it; it leaves through FreeLibraryAndExitThread.
//
// It times the D3D12 side only (TIME-02).  The oldest pending submission,
// done + 1, is timed from the first poll that sees its `in` value arrived -
// the moment the D3D12 queue could start it - not from the CPU submit: the
// D3D11 context signals `in` only after all the game's GPU work queued ahead
// of it, up to the swapchain's frame latency in frames, so a GPU-bound game,
// a loading-screen upload burst or a GPU shared with another process put
// 500 ms between the CPU submit and `in` with nothing stalled at all.  Each
// such trip released the D3D11 wait early (a torn copy-back, or a stale
// color into the game's DLSS history) and three per session lost the bridge.
// The clock starts up to one 50 ms poll late, so a trip means at least
// kBridgeWatchdogNs of D3D12-side time.
inline DWORD WINAPI BridgeWatchdogMain(void* raw) {
  auto* params = static_cast<BridgeWatchdogParams*>(raw);
  uint64_t timed_value = 0;
  int64_t timed_since_ns = 0;
  int64_t trip_ns[kBridgeMaxTimeouts] = {};
  uint32_t trips = 0;
  while (!bridge_watchdog_stop.load(std::memory_order_acquire)) {
    Sleep(50);
    const uint64_t done = params->done->GetCompletedValue();
    if (done == UINT64_MAX) {
      // No log from this thread (it can outlive ReShade's log export); the
      // mark reaches a crash line even when no evaluate follows to log it.
      bridge_device_removed.store(true, std::memory_order_release);
      lastgasp::Mark("bridge:device-removed");
      break;
    }
    const uint64_t submitted =
        bridge_submitted_value.load(std::memory_order_acquire);
    if (done >= submitted) {
      bridge_tripped.store(false, std::memory_order_release);
      continue;
    }
    if (bridge_tripped.load(std::memory_order_relaxed)
        || params->in->GetCompletedValue() <= done) {
      continue;
    }
    const int64_t now_ns = SteadyNowNs();
    if (timed_value != done + 1) {
      timed_value = done + 1;
      timed_since_ns = now_ns;
      continue;
    }
    if (now_ns - timed_since_ns <= kBridgeWatchdogNs) continue;
    // Wake delivery up to `submitted`. The D3D12 work itself is left to
    // finish, or the device to be removed. `done` tells which.
    bridge_tripped.store(true, std::memory_order_release);
    bridge_timeouts.fetch_add(1, std::memory_order_release);
    params->out->Signal(submitted);
    SetEvent(params->completion_event);
    // trip_ns[trips % kBridgeMaxTimeouts] is now the oldest of the last
    // kBridgeMaxTimeouts trips.
    trip_ns[trips++ % kBridgeMaxTimeouts] = now_ns;
    if (trips >= kBridgeMaxTimeouts
        && now_ns - trip_ns[trips % kBridgeMaxTimeouts] <= kBridgeLostWindowNs) {
      bridge_trip_burst.store(true, std::memory_order_release);
    }
  }
  params->in->Release();
  params->done->Release();
  params->out->Release();
  CloseHandle(params->completion_event);
  const HMODULE module = params->module;
  delete params;
  FreeLibraryAndExitThread(module, 0);
}

// The lock order on the Direct3D 11 route (TIME-04):
//
//   ReShade's swapchain lock -> the game device's critical section
//   (ID3D11Multithread) -> runtime_mutex
//
// ReShade takes the first two around every D3D11 present, init and reset
// (dxgi_swapchain.cpp unique_direct3d_device_lock: SetMultithreadProtected
// (TRUE), then Enter), and the handlers it calls there - OnPresent's
// lifecycle tick, the destroy_swapchain teardown - take runtime_mutex.  So no
// thread may wait for the critical section while it holds runtime_mutex: a
// context call under runtime_mutex waits for it whenever protection is on,
// and ReShade turns it on for every present.  Before rc11 the bridge copied,
// signalled, flushed and waited on the immediate context under runtime_mutex,
// and a present or swapchain release on another thread deadlocked against
// it.  Every bridge path that calls into the game's D3D11 device under
// runtime_mutex (including guide capture and neutral Present guides) enters
// the critical section FIRST, before the NGX turn, through this scope.
//
// Enter takes the section whether or not protection is on - measured on the
// RTX 5090 / Windows 11 26100 host: with protection off, a second thread's
// Enter, plain or ReShade's SetMultithreadProtected(TRUE) + Enter, waited
// the full 300 ms a first thread held it - so the order holds for games that
// never turn protection on.  The section is recursive, so a present or
// teardown thread that already holds it re-enters. Holds its own reference:
// a context supplied by the caller is queried directly, and paths without a
// context snapshot the bridge's reference under runtime_mutex before Enter.
// ReleaseBridgeObjects may then drop the bridge's while a waiter is inside
// Enter without racing the acquisition of that reference.
class BridgeDeviceLock {
 public:
  BridgeDeviceLock() noexcept {
    if (!bridge_device_live.load(std::memory_order_acquire)) return;
    {
      RuntimeLock lock(runtime_mutex);
      multithread_ = bridge.multithread;
      if (multithread_ != nullptr) multithread_->AddRef();
    }
    if (multithread_ != nullptr) multithread_->Enter();
  }
  explicit BridgeDeviceLock(ID3D11DeviceContext* context) noexcept {
    if (context == nullptr) return;
    renodx::utils::directx::NativeFromReShadeProxy(&context);
    context->QueryInterface(IID_PPV_ARGS(&multithread_));
    if (multithread_ == nullptr) return;
    multithread_->Enter();
  }
  ~BridgeDeviceLock() noexcept {
    if (multithread_ == nullptr) return;
    multithread_->Leave();
    multithread_->Release();
  }
  BridgeDeviceLock(const BridgeDeviceLock&) = delete;
  BridgeDeviceLock& operator=(const BridgeDeviceLock&) = delete;

  bool OwnsSection() const noexcept { return multithread_ != nullptr; }

 private:
  ID3D11Multithread* multithread_ = nullptr;
};

// Destroys whatever the bring-up or the session created.  The caller made
// sure the GPU is done with it (DrainBridgeQueue) or never used it.  The
// ReShade proxy goes last, flagged, so its destroy_device is not taken for
// a D3D12 game's.
inline void ReleaseBridgeObjects() {
#if defined(NR_NEXUS_DEV_CONTROL)
  dx11_lifetime::Record("bridge-drop-begin", bridge.context11, bridge.device11_base);
#endif
  if (bridge.completion_event != nullptr) {
    CloseHandle(bridge.completion_event);
    bridge.completion_event = nullptr;
  }
  for (BridgeSlot& slot : bridge.ring) {
    slot.temporal.reset();
    slot.temporal_output = {};
    ReleaseCom(slot.list);
    ReleaseCom(slot.allocator);
    slot.guide_list.Reset();
    slot.guide_allocator.Reset();
    slot.value = 0;
  }
  bridge.fence_guide.Reset();
  bridge.xefg_copy_order.SetQueue(nullptr);
  ReleaseCom(bridge.queue);
  ReleaseCom(bridge.fence_in11);
  ReleaseCom(bridge.fence_done11);
  ReleaseCom(bridge.fence_in12);
  ReleaseCom(bridge.fence_out12);
  ReleaseCom(bridge.fence_done12);
  ReleaseCom(bridge.depth_cs);
  ReleaseCom(bridge.motion_cs);
  ID3D11Multithread* multithread = nullptr;
  {
    RuntimeLock lock(runtime_mutex);
    multithread = std::exchange(bridge.multithread, nullptr);
    independent_bridge_device = nullptr;
    bridge.dlaa_session.reset();
  }
  ReleaseCom(multithread);
  ReleaseCom(bridge.context11);
  ReleaseCom(bridge.device11);
  ReleaseCom(bridge.device11_base);
  bridge.context_native = nullptr;
  ReleaseCom(bridge.device12);
  bridge_releasing_device = true;
  ReleaseCom(bridge.proxy12);
  bridge_releasing_device = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  dx11_lifetime::Record("bridge-drop-end", bridge.context11, bridge.device11_base);
#endif
}

// Returned by EnsureBridgeUp when the bridge is ready.
inline constexpr NrDeclineReason kBridgeReady = NrDeclineReason::kCount;

using BridgeCopyResourceFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
using BridgeCopyRegionFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, UINT, UINT, UINT,
    ID3D11Resource*, UINT, const D3D11_BOX*);
inline void* bridge_copy_resource = nullptr;
inline void* bridge_copy_region = nullptr;
inline std::atomic<ID3D11DeviceContext*> bridge_copy_context{nullptr};

inline void ObserveBridgeOutputCopy(ID3D11DeviceContext* context, ID3D11Resource* destination,
    ID3D11Resource* source, const D3D11_BOX* source_box) noexcept {
  if (context != bridge_copy_context.load(std::memory_order_acquire) || !nr_adaptive_enabled.load()
      || source == nullptr || destination == nullptr || destination == source) return;
  GuardHook([&] {
    RuntimeTryLock lock(runtime_mutex);
    if (!lock.owns_lock() || context != bridge_copy_context.load(std::memory_order_acquire)
        || shutting_down.load()) return;
    const auto source_resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(source));
    const output_framerate::SourceIdentity* matched = nullptr;
    for (const auto& [handle, sets] : bridge_sets) {
      const auto& set = sets[0];
      if (set.present_source.resource != source_resource || set.present_source.resource_generation == 0) continue;
      const auto feature = features.find(handle);
      if (feature == features.end() || feature->second.source_generation != set.present_source.generation
          || feature->second.sr_sequence != set.present_source_sequence) continue;
      if (matched != nullptr) return;
      matched = &set.present_source;
    }
    if (matched == nullptr) return;
    UINT generation_size = sizeof(uint64_t);
    uint64_t generation = 0;
    if (FAILED(source->GetPrivateData(kAdaptiveOutputIdentityGuid, &generation_size, &generation))
        || generation_size != sizeof(generation) || generation != matched->resource_generation) return;

    const auto destination_resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(destination));
    const auto output = output_framerate::FindPresentOutput(matched->device, destination_resource);
    if (!output || output.view != 0) return;
    D3D11_RESOURCE_DIMENSION source_kind = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    D3D11_RESOURCE_DIMENSION destination_kind = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    source->GetType(&source_kind);
    destination->GetType(&destination_kind);
    if (source_kind != D3D11_RESOURCE_DIMENSION_TEXTURE2D || destination_kind != source_kind) return;
    D3D11_TEXTURE2D_DESC src, dst;
    static_cast<ID3D11Texture2D*>(source)->GetDesc(&src);
    static_cast<ID3D11Texture2D*>(destination)->GetDesc(&dst);
    if (src.Width != dst.Width || src.Height != dst.Height || src.Format != dst.Format
        || src.ArraySize != 1 || dst.ArraySize != 1 || src.MipLevels != 1 || dst.MipLevels != 1
        || src.SampleDesc.Count != 1 || dst.SampleDesc.Count != 1) return;
    if (source_box != nullptr && (source_box->left != 0 || source_box->top != 0 || source_box->front != 0
        || source_box->right != src.Width || source_box->bottom != src.Height || source_box->back != 1)) return;
    output_framerate::BindSourceOutput(*matched, output);
  });
}

inline void STDMETHODCALLTYPE HookedBridgeCopyResource(ID3D11DeviceContext* context,
    ID3D11Resource* destination, ID3D11Resource* source) {
  reinterpret_cast<BridgeCopyResourceFn>(bridge_copy_resource)(context, destination, source);
  ObserveBridgeOutputCopy(context, destination, source, nullptr);
}

inline void STDMETHODCALLTYPE HookedBridgeCopyRegion(ID3D11DeviceContext* context, ID3D11Resource* destination,
    UINT destination_subresource, UINT x, UINT y, UINT z, ID3D11Resource* source, UINT source_subresource,
    const D3D11_BOX* source_box) {
  reinterpret_cast<BridgeCopyRegionFn>(bridge_copy_region)(
      context, destination, destination_subresource, x, y, z, source, source_subresource, source_box);
  if (destination_subresource == 0 && x == 0 && y == 0 && z == 0 && source_subresource == 0) {
    ObserveBridgeOutputCopy(context, destination, source, source_box);
  }
}

inline HRESULT CreatePrivateBridgeDevice(IDXGIAdapter* adapter, ID3D12Device** device,
                                         bool* independent) {
  using namespace renodx::utils::directx;
  *independent = false;

  if (pD3D12GetInterface != nullptr) {
    // Public CLSID_D3D12DeviceFactory from d3d12.h; no separate D3D12Core.
    constexpr GUID kDeviceFactory{0x114863bf, 0xc386, 0x4aee, {0xb3, 0x9d, 0x8f, 0x0b, 0xbb, 0x06, 0x29, 0x55}};
    ID3D12DeviceFactory* factory = nullptr;
    HRESULT hr = pD3D12GetInterface(kDeviceFactory, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) {
      if (factory == nullptr) return E_UNEXPECTED;
      hr = factory->SetFlags(D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON);
      if (SUCCEEDED(hr)) {
        hr = factory->CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(device));
        if (hr == DXGI_ERROR_UNSUPPORTED || hr == E_INVALIDARG) {
          hr = factory->CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device));
        }
        factory->Release();
        if (SUCCEEDED(hr)) {
          *independent = true;
          return hr;
        }
        // With these flags this means the driver cannot create independent devices.
        if (hr != DXGI_ERROR_UNSUPPORTED && hr != DXGI_ERROR_ALREADY_EXISTS) return hr;
      } else {
        factory->Release();
        if (hr != E_NOTIMPL && hr != DXGI_ERROR_UNSUPPORTED) return hr;
      }
    } else if (hr != E_NOINTERFACE && hr != CLASS_E_CLASSNOTAVAILABLE
               && hr != E_NOTIMPL && hr != DXGI_ERROR_UNSUPPORTED) {
      return hr;
    }
  }

  // Older runtimes or drivers keep the previous bridge path.
  bridge_creating_device = true;
  HRESULT hr = pD3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(device));
  if (FAILED(hr)) {
    hr = pD3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device));
  }
  bridge_creating_device = false;
  return hr;
}

// Called from the game's D3D11 evaluate, outside every lock: the bring-up
// loads DLLs (d3d12.dll, the NR runtime) and takes the Detours transaction.
// One thread brings the bridge up; any other evaluate meanwhile declines.
inline NrDeclineReason EnsureBridgeUp(ID3D11DeviceContext* context, bool need_nr_runtime = true) {
  BridgeState state = bridge_state.load(std::memory_order_acquire);
  if (state == BridgeState::kUp) return kBridgeReady;
  if (state == BridgeState::kLost) return NrDeclineReason::kBridgeLost;
  if (state == BridgeState::kStarting) return NrDeclineReason::kBridgeDown;
  {
    RuntimeLock lock(runtime_mutex);
    if (present_generation < bridge_next_attempt_present) {
      return NrDeclineReason::kBridgeDown;
    }
  }
  if (!bridge_state.compare_exchange_strong(state, BridgeState::kStarting,
                                            std::memory_order_acq_rel)) {
    return state == BridgeState::kUp     ? kBridgeReady
           : state == BridgeState::kLost ? NrDeclineReason::kBridgeLost
                                         : NrDeclineReason::kBridgeDown;
  }
  // Independent FG uses the same device and submission queue without
  // loading or requiring the neural rendering runtime.
  if (need_nr_runtime) {
    PreloadNrRuntime(nullptr, /*for_vulkan=*/false);
    RuntimeLock lock(runtime_mutex);
    if (direct_load_state == DirectLoadState::Failed) {
      bridge_state.store(BridgeState::kDown, std::memory_order_release);
      return NrDeclineReason::kNrRuntimeUnavailable;
    }
  }
  HRESULT hr = S_OK;
  IDXGIAdapter* adapter = nullptr;
  bool independent_device = false;
  const char* step = [&]() -> const char* {
    ID3D11DeviceContext* native = context;
    renodx::utils::directx::NativeFromReShadeProxy(&native);
    if (FAILED(hr = native->QueryInterface(IID_PPV_ARGS(&bridge.context11)))) {
      return "ID3D11DeviceContext4 (Windows 10 1703 or later)";
    }
    bridge.context_native = native;
    native->GetDevice(&bridge.device11_base);
    if (bridge.device11_base == nullptr) return "ID3D11DeviceContext::GetDevice";
    if (FAILED(hr = bridge.device11_base->QueryInterface(
                   IID_PPV_ARGS(&bridge.device11)))) {
      return "ID3D11Device5";
    }
    IDXGIDevice* dxgi = nullptr;
    if (FAILED(hr = bridge.device11_base->QueryInterface(IID_PPV_ARGS(&dxgi)))) {
      return "IDXGIDevice";
    }
    hr = dxgi->GetAdapter(&adapter);
    dxgi->Release();
    if (FAILED(hr)) return "IDXGIDevice::GetAdapter";
    NoteFirstDirectxInitialize();
    if (!renodx::utils::directx::Initialize()
        || renodx::utils::directx::pD3D12CreateDevice == nullptr) {
      return "d3d12.dll";
    }
    ID3D12Device* created = nullptr;
    hr = CreatePrivateBridgeDevice(adapter, &created, &independent_device);
    if (FAILED(hr) || created == nullptr) return "private D3D12 device creation";
    bridge.proxy12 = created;
    bridge.device12 = created;
    renodx::utils::directx::NativeFromReShadeProxy(&bridge.device12);
    bridge.device12->AddRef();
    const D3D12_COMMAND_QUEUE_DESC queue_desc = {D3D12_COMMAND_LIST_TYPE_DIRECT};
    if (FAILED(hr = bridge.device12->CreateCommandQueue(
                   &queue_desc, IID_PPV_ARGS(&bridge.queue)))) {
      return "CreateCommandQueue";
    }
    for (BridgeSlot& slot : bridge.ring) {
      if (FAILED(hr = bridge.device12->CreateCommandAllocator(
                     D3D12_COMMAND_LIST_TYPE_DIRECT,
                     IID_PPV_ARGS(&slot.allocator)))) {
        return "CreateCommandAllocator";
      }
      if (FAILED(hr = bridge.device12->CreateCommandList(
                     0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator, nullptr,
                     IID_PPV_ARGS(&slot.list)))) {
        return "CreateCommandList";
      }
      if (FAILED(hr = slot.list->Close())) return "ID3D12GraphicsCommandList::Close";
    }
    // The pair crosses the APIs: created on D3D12, opened on D3D11.
    for (auto [fence12, fence11] :
         {std::pair{&bridge.fence_in12, &bridge.fence_in11},
          std::pair{&bridge.fence_done12, &bridge.fence_done11}}) {
      if (FAILED(hr = bridge.device12->CreateFence(
                     0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence12)))) {
        return "CreateFence (shared)";
      }
      HANDLE shared = nullptr;
      if (FAILED(hr = bridge.device12->CreateSharedHandle(
                     *fence12, nullptr, GENERIC_ALL, nullptr, &shared))) {
        return "CreateSharedHandle (fence)";
      }
      hr = bridge.device11->OpenSharedFence(shared, IID_PPV_ARGS(fence11));
      CloseHandle(shared);
      if (FAILED(hr)) return "ID3D11Device5::OpenSharedFence";
    }
    if (FAILED(hr = bridge.device12->CreateFence(
                   0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&bridge.fence_out12)))) {
      return "CreateFence";
    }
    bridge.completion_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (bridge.completion_event == nullptr) {
      hr = HRESULT_FROM_WIN32(GetLastError());
      return "CreateEventW (bridge completion)";
    }
    auto* params = new (std::nothrow) BridgeWatchdogParams{
        .in = bridge.fence_in12, .done = bridge.fence_done12, .out = bridge.fence_out12};
    if (params == nullptr
        || GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                              reinterpret_cast<LPCWSTR>(&BridgeWatchdogMain),
                              &params->module)
               == FALSE) {
      delete params;
      return "GetModuleHandleExW (watchdog)";
    }
    if (!DuplicateHandle(GetCurrentProcess(), bridge.completion_event, GetCurrentProcess(),
                         &params->completion_event, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
      hr = HRESULT_FROM_WIN32(GetLastError());
      FreeLibrary(params->module);
      delete params;
      return "DuplicateHandle (watchdog completion event)";
    }
    params->in->AddRef();
    params->done->AddRef();
    params->out->AddRef();
    bridge_watchdog_stop.store(false, std::memory_order_release);
    bridge.watchdog =
        CreateThread(nullptr, 0, BridgeWatchdogMain, params, 0, nullptr);
    if (bridge.watchdog == nullptr) {
      params->in->Release();
      params->done->Release();
      params->out->Release();
      CloseHandle(params->completion_event);
      FreeLibrary(params->module);
      delete params;
      return "CreateThread (watchdog)";
    }
    return nullptr;
  }();
  if (step != nullptr) {
    if (bridge.watchdog != nullptr) {
      bridge_watchdog_stop.store(true, std::memory_order_release);
      WaitForSingleObject(bridge.watchdog, 2000);
      CloseHandle(bridge.watchdog);
      bridge.watchdog = nullptr;
    }
    ReleaseBridgeObjects();
    ReleaseCom(adapter);
    bool announce = false;
    uint64_t delay = 0;
    {
      RuntimeLock lock(runtime_mutex);
      delay = NoteHookInstallFailure(bridge_attempts,
                                     bridge_next_attempt_present, announce);
    }
    bridge_state.store(BridgeState::kDown, std::memory_order_release);
    if (announce) {
      std::ostringstream failure;
      failure << "D3D11 bridge could not start: " << step << " failed (hr=0x"
              << std::hex << static_cast<uint32_t>(hr) << std::dec
              << "); the game's DLSS image is untouched. Attempt "
              << bridge_attempts << ", retrying in " << delay << " presents"
              << (delay == kNgxRetryCeilingPresents ? " and hourly after that"
                                                    : "");
      Log(reshade::log::level::warning, failure.str());
    }
    return NrDeclineReason::kBridgeDown;
  }
  // Retirement proofs for the bridge's own submissions; outside every lock
  // (queue_hook_mutex, then the Detours transaction).
  InstallQueueCompletionHooks(bridge.queue);
  // Observe after the real immediate-context call. Deferred recording and
  // a ReShade add-on that consumes a pre-copy callback cannot create a link.
  {
    auto** context_vtable = *reinterpret_cast<void***>(bridge.context_native);
    constexpr size_t COPY_RESOURCE = 47;
    constexpr size_t COPY_SUBRESOURCE_REGION = 46;
    const std::array targets{context_vtable[COPY_RESOURCE], context_vtable[COPY_SUBRESOURCE_REGION]};
    static std::array<void*, 2> hooked_targets{};
    static std::array<detour_guard::Record, 2> records{};
    if (fg::PinRuntimeCallback()) {
      const auto attach = [&](size_t index, void** real, void* replacement, const char* name) {
        if (*real != nullptr || targets[index] == nullptr) return;
        *real = targets[index];
        const detour_guard::Hook hook{.name = name, .real = real, .detour = replacement, .record = &records[index]};
        size_t failed = 0;
        if (detour_guard::AttachAll(std::span{&hook, 1}, &failed) == 1) {
          hooked_targets[index] = targets[index];
        }
      };
      attach(0, &bridge_copy_resource, reinterpret_cast<void*>(&HookedBridgeCopyResource), "Bridge CopyResource");
      attach(1, &bridge_copy_region, reinterpret_cast<void*>(&HookedBridgeCopyRegion), "Bridge CopySubresourceRegion");
      if ((hooked_targets[0] != nullptr && hooked_targets[0] == targets[0])
          || (hooked_targets[1] != nullptr && hooked_targets[1] == targets[1])) {
        bridge_copy_context.store(bridge.context_native, std::memory_order_release);
      }
    }
  }
  const bool depth_conversion = SUCCEEDED(bridge.device11->CreateComputeShader(
      __bridge_depth.data(), __bridge_depth.size(), nullptr, &bridge.depth_cs));
  // BridgeDeviceLock's critical section.  Every D3D11.4 runtime exposes it;
  // without it the bridge keeps the pre-rc11 lock order, and says so.
  ID3D11Multithread* multithread = nullptr;
  if (FAILED(bridge.context11->QueryInterface(IID_PPV_ARGS(&multithread)))) {
    Log(reshade::log::level::warning,
        "D3D11 bridge: the device exposes no ID3D11Multithread, so a present"
        " or swapchain release on another thread can deadlock against a"
        " bridged evaluate");
  }
  // The NR feature is created through the signed runtime on this device: the
  // NGX core in this process was initialized for the game's D3D11 device.
  bridge_force_snippet.store(true, std::memory_order_release);
  DXGI_ADAPTER_DESC adapter_desc = {};
  adapter->GetDesc(&adapter_desc);
  ReleaseCom(adapter);
  {
    RuntimeLock lock(runtime_mutex);
    bridge.multithread = multithread;
    independent_bridge_device = independent_device ? bridge.device12 : nullptr;
    bridge_attempts = 0;
    bridge_next_attempt_present = 0;
  }
  bridge_device11_identity.store(
      renodx::utils::directx::NativeIdentity(bridge.device11_base),
      std::memory_order_release);
  bridge.xefg_copy_order.SetQueue(bridge.queue);
  bridge_device_live.store(true, std::memory_order_release);
  bridge_ever_live.store(true, std::memory_order_relaxed);
  bridge_adaptive_device_generation.fetch_add(1, std::memory_order_relaxed);
  bridge_state.store(BridgeState::kUp, std::memory_order_release);
#if defined(NR_NEXUS_DEV_CONTROL)
  dx11_lifetime::Record("bridge-up", bridge.context11, bridge.device11_base);
#endif
  Log(reshade::log::level::info,
      "D3D11 bridge up: a private Direct3D 12 device on "
          + NarrowPath(adapter_desc.Description)
          + (independent_device ? " (independent factory)" : " (legacy device creation)")
          + ", a " + std::to_string(kBridgeRing)
          + "-deep submission ring, a 500 ms watchdog, depth conversion "
          + (depth_conversion ? "available" : "UNAVAILABLE (depth-stencil"
                                              " surfaces decline as"
                                              " bridge_format)")
          + "; Neural Rendering runs "
          + (hook_point.load() == kHookPresent
                 ? "on the back buffer at the present (NRHookPoint=2)"
                 : std::string(nr_before_upscale.load() ? "before" : "after")
                       + " the game's own DLSS upscale (NRHookPoint)"));
  return kBridgeReady;
}

// The caller holds the Bridge device section, NGX turn and runtime_mutex.
// Only call this after finite GPU completion of this slot.
inline bool ResetCompletedBridgeRecording(BridgeSlot* slot) {
  if (slot->allocator == nullptr || slot->list == nullptr
      || FAILED(slot->allocator->Reset()) || FAILED(slot->list->Reset(slot->allocator, nullptr))) {
    return false;
  }
  submission::OnCommandListReset(slot->list);
  if (FAILED(slot->list->Close())) return false;
  slot->value = 0;
  return true;
}

// A reused Provider need not retire its other users. The old ordinary tail
// can finish asynchronously while the SDK records its own color.
inline void ReclaimCompletedBridgeRecordings() {
  if (!bridge_device_live.load(std::memory_order_acquire)
      || bridge_state.load(std::memory_order_acquire) != BridgeState::kUp || bridge.fence_done12 == nullptr
      || std::ranges::none_of(bridge.ring, [](const BridgeSlot& slot) { return slot.value != 0; })) return;
  const uint64_t done = bridge.fence_done12->GetCompletedValue();
  if (done == UINT64_MAX) return;
  for (BridgeSlot& slot : bridge.ring) {
    if (slot.value == 0 || slot.value > done) continue;
    submission::DiscardOwnedRecording(slot.list, submission::RecordingOwner::kBridge);
    ResetCompletedBridgeRecording(&slot);
  }
}

// The watchdog can advance out before the GPU is done with these allocators.
inline bool RetireBridgeRecordings() {
  if (!bridge_device_live.load(std::memory_order_acquire)) return true;
  for (BridgeSlot& slot : bridge.ring) {
    submission::DiscardOwnedRecording(slot.list, submission::RecordingOwner::kBridge);
  }
  if (std::ranges::none_of(bridge.ring, [](const BridgeSlot& slot) { return slot.value != 0; })) return true;
  if (bridge_state.load(std::memory_order_acquire) != BridgeState::kUp || bridge.fence_done12 == nullptr) return false;

  const uint64_t done = bridge.fence_done12->GetCompletedValue();
  if (done == UINT64_MAX || done < bridge_submitted_value.load(std::memory_order_acquire)) return false;
  for (BridgeSlot& slot : bridge.ring) {
    if (slot.value == 0) continue;
    if (!ResetCompletedBridgeRecording(&slot)) return false;
  }
  return true;
}

// Wait once only for ordinary work already ordered on the D11 immediate
// context. At this point the old input Signal/Flush and private Execute/Signal
// were posted; the old tail has no dependency on the new SDK recording.
template <typename Claim>
inline void WaitForAcceptedOrdinaryBridgeTail(ID3D12Device* device, Claim&& claim) {
  if (!bridge_device_live.load(std::memory_order_acquire) || bridge.device12 != device
      || bridge_state.load(std::memory_order_acquire) != BridgeState::kUp
      || bridge.fence_done12 == nullptr || bridge.completion_event == nullptr
      || bridge_pending_delivery_value != 0 || bridge_tripped.load(std::memory_order_acquire)
      || bridge_device_removed.load(std::memory_order_acquire)) return;
  const uint64_t target = bridge_submitted_value.load(std::memory_order_acquire);
  const uint64_t completed = bridge.fence_done12->GetCompletedValue();
  if (completed == UINT64_MAX || completed >= target || !std::forward<Claim>(claim)()) return;

  constexpr DWORD kHandoffWaitMs = 50;
  const int64_t start = SteadyNowNs();
  const uint64_t deadline = GetTickCount64() + kHandoffWaitMs;
  ++bridge_completion_waits;
  DWORD status = WAIT_FAILED;
  if (ResetEvent(bridge.completion_event)
      && SUCCEEDED(bridge.fence_done12->SetEventOnCompletion(target, bridge.completion_event))) {
    status = WAIT_OBJECT_0;
    while (bridge.fence_done12->GetCompletedValue() < target && !bridge_tripped.load(std::memory_order_acquire)
           && !bridge_device_removed.load(std::memory_order_acquire)) {
      const uint64_t now = GetTickCount64();
      if (now >= deadline) {
        status = WAIT_TIMEOUT;
        break;
      }
      status = WaitForSingleObject(bridge.completion_event, static_cast<DWORD>(deadline - now));
      if (status != WAIT_OBJECT_0) break;
    }
  }
  const int64_t elapsed = SteadyNowNs() - start;
  bridge_completion_wait_ns += elapsed;
  const uint64_t after = bridge.fence_done12->GetCompletedValue();
  // The event may instead come from the watchdog or a prior request. This is
  // observational only: retirement independently checks the true fence.
  char message[192];
  std::snprintf(message, sizeof(message),
      "XeFG Provider Bridge tail: target=%llu done=%llu wait_ms=%.3f wait_status=0x%08lx complete=%u",
      static_cast<unsigned long long>(target), static_cast<unsigned long long>(after), elapsed / 1e6,
      static_cast<unsigned long>(status), static_cast<unsigned>(after != UINT64_MAX && after >= target));
  Log(reshade::log::level::info, message);
}

// Shutdown, before NR state is released: every submission must be off the
// GPU before its worksets and features go. This bounded wait can nudge the
// input and legacy return fences, but only the private GPU queue proves done.
// Without finite completion, Shutdown keeps the in-flight NR state.
inline bool DrainBridgeQueue() {
  if (!bridge_device_live.load(std::memory_order_acquire)
      || bridge.fence_done12 == nullptr) {
    return true;
  }
  const uint64_t target = bridge_submitted_value.load(std::memory_order_acquire);
  const uint64_t completed = bridge.fence_done12->GetCompletedValue();
  if (completed == UINT64_MAX) return false;
  if (completed >= target) return true;
  if (HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    if (SUCCEEDED(bridge.fence_done12->SetEventOnCompletion(target, event))
        && WaitForSingleObject(event, 5000) == WAIT_TIMEOUT) {
      bridge.fence_in12->Signal(target);
      bridge.fence_out12->Signal(target);
      WaitForSingleObject(event, 1000);
      const uint64_t retry_completed = bridge.fence_done12->GetCompletedValue();
      const bool drained = retry_completed != UINT64_MAX && retry_completed >= target;
      Log(reshade::log::level::warning,
          std::string("D3D11 bridge: the Direct3D 12 queue had not drained 5 s"
                      " into teardown; its input and legacy return fences were CPU-signalled")
              + (drained ? " and it drained"
                         : " and it still has not drained; its objects and NR"
                           " state are kept"));
    }
    CloseHandle(event);
  }
  const uint64_t final_completed = bridge.fence_done12->GetCompletedValue();
  return final_completed != UINT64_MAX && final_completed >= target;
}

// Shutdown, after NR state and the runtime are gone.  Re-armable: the next
// D3D11 evaluate brings a new device up, unless the bridge was lost.
inline void ReleaseBridge() {
  if (!bridge_device_live.load(std::memory_order_acquire)) return;
  bridge_copy_context.store(nullptr, std::memory_order_release);
  if (bridge.watchdog != nullptr) {
    bridge_watchdog_stop.store(true, std::memory_order_release);
    WaitForSingleObject(bridge.watchdog, 2000);
    CloseHandle(bridge.watchdog);
    bridge.watchdog = nullptr;
  }
  // Also what makes RunBridge's re-check after its own BridgeDeviceLock
  // exact: the objects go while the section is held.
  const BridgeDeviceLock device_lock;
  {
    RuntimeLock lock(runtime_mutex);
    for (auto& [handle, sets] : bridge_sets) {
      for (auto& set : sets) RetireBridgeSet(std::move(set));
    }
    bridge_sets.clear();
    bridge_pending_delivery_value = 0;
    // DrainBridgeQueue proved completion of every submission (Shutdown
    // releases nothing when it did not).
    DrainBridgeRetired(UINT64_MAX);
  }
  if (bridge.fence_out12 != nullptr) {
    bridge.fence_out12->Signal(bridge_submitted_value.load(std::memory_order_acquire));
  }
  bridge_device11_identity.store(nullptr, std::memory_order_release);
  ReleaseBridgeObjects();
  bridge_force_snippet.store(false, std::memory_order_release);
  bridge_device_live.store(false, std::memory_order_release);
  BridgeState up = BridgeState::kUp;
  if (bridge_state.compare_exchange_strong(up, BridgeState::kDown,
                                           std::memory_order_acq_rel)) {
    // The next device's fences start at 0 again.
    bridge_submitted_value.store(0, std::memory_order_release);
    bridge_timeouts.store(0, std::memory_order_relaxed);
    bridge_trip_burst.store(false, std::memory_order_relaxed);
    bridge_tripped.store(false, std::memory_order_relaxed);
  }
  Log(reshade::log::level::info,
      "D3D11 bridge: private D3D12 device released ("
          + std::to_string(bridge_submits.load(std::memory_order_relaxed))
          + " frames bridged this session)");
}

// ---------------------------------------------------------------------------
// The per-frame path
// ---------------------------------------------------------------------------

// One bridged evaluate.  `redirect` null: after upscaling, called once the
// game's own D3D11 DLSS evaluate returned successfully.  Non-null: before
// upscaling, called before the game's evaluate runs; on success the game's
// Color key is left pointed at NR's result in `redirect`, which puts it back
// after the game's evaluate.  Names exactly one terminal for the evaluate: a
// decline here, or the pipeline's own (success included).  A handshake step
// that fails after the pipeline has named it is counted in bridge[skew=]
// instead - one terminal per evaluate is what keeps the funnel a partition.
//
// `present` non-null: the Present hook point's frame (present_path.hpp
// RunPresentPath), after upscaling, with the path's own block standing in
// for the game's (Color = Output = the back buffer) and the path's own
// stream handle.  True when NR's result was queued back into the game's
// surface (the Output copy, or the Color redirect before upscaling).
inline ID3D12GraphicsCommandList* BeginBridgeGuidePrefix(BridgeSlot* slot) {
  if (bridge.fence_guide == nullptr
      && FAILED(bridge.device12->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&bridge.fence_guide)))) {
    return nullptr;
  }
  if (slot->guide_list == nullptr) {
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(bridge.device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
        || FAILED(bridge.device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                                    IID_PPV_ARGS(&list)))) {
      return nullptr;
    }
    slot->guide_allocator = std::move(allocator);
    slot->guide_list = std::move(list);
  } else if (FAILED(slot->guide_allocator->Reset())
             || FAILED(slot->guide_list->Reset(slot->guide_allocator.Get(), nullptr))) {
    return nullptr;
  }
  return slot->guide_list.Get();
}

struct BridgeSrAttempt {
  uint64_t generation = 0;
  uint64_t sequence = 0;
  ID3D11Resource* output = nullptr;
  ID3D11Resource* motion = nullptr;
  ID3D11Resource* depth = nullptr;
  ID3D11Resource* exposure = nullptr;
  std::shared_ptr<const StreamlineCameraFrame> camera;
};

// The guide pool is defined after the bridge's NGX hooks.
inline bool CapturePresentGuides11(ID3D11DeviceContext* context, const NVSDK_NGX_Handle* handle,
                                  const NVSDK_NGX_Parameter* parameters, const BridgeSrAttempt& sr_attempt,
                                  bool require_camera = false, bool independent_only = false);

inline bool RunBridge(ID3D11DeviceContext* context,
                      const NVSDK_NGX_Handle* handle,
                      const NVSDK_NGX_Parameter* parameters,
                      bridge::ScopedD3D11Redirect* redirect,
                      const PresentTarget* present = nullptr,
                      const BridgeSrAttempt* ordered_sr = nullptr,
                      const fg::xefg::OrdinaryPresentAccess* ordinary_access = nullptr,
                      temporal_backend::AmdAnalysisUse* nr_amd_analysis = nullptr,
                      const BridgeSrAttempt* pre_look_source = nullptr,
                      std::shared_ptr<look::ColorDelivery>* pre_look_delivery = nullptr) {
  using bridge::ResourceKey;
  stage_plan::Plan plan;
  {
    RuntimeLock lock(runtime_mutex);
    plan = EvaluationStagePlan(handle);
  }
  if (!StagePlanAdmitted(plan)) return false;
  const bool pre = redirect != nullptr;
  const bool late_composed = present != nullptr && present->late_composed_bridge;
  bool named = false;
  bool delivered = false;
  bool completed = false;
  std::shared_ptr<look::ColorDelivery> render_look_delivery;
  bool touched = false;
  bool issued = false;
  bool independent_present_pair = false;
  bool adaptive_bridge = false;
  bool ordinary_delivery_failed = false;
  NrRecording bridge_recording;
  EditReuseMonitorFrame monitor_frame;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint64_t inline_restore_submission = 0;
  bool inline_restore_submitted = false;
#endif
  const auto name = [&named](NrDeclineReason reason) {
    CountNrDecline(reason);
    named = true;
  };
  const auto decline = [&named, &plan](NrDeclineReason reason, const char* why) {
    if (plan.mixed) mixed_stage_terminal.decline = reason;
    DeclineBridgedEvaluate(reason, why);
    named = true;
  };
  const auto at = [](ResourceKey k) { return static_cast<size_t>(k); };
  GuardHook([&] {
    if (context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED) {
      decline(NrDeclineReason::kD3D11Deferred,
              "the game evaluated DLSS on a deferred D3D11 context, which the"
              " bridge cannot order against its fences");
      return;
    }
    {
      RuntimeLock lock(runtime_mutex);
      if (!RegisteredDlssEvaluate(handle)) {
        name(NrDeclineReason::kNgxNotDlssEvaluation);
        return;
      }
      if (direct_load_state == DirectLoadState::Failed) {
        name(NrDeclineReason::kNrRuntimeUnavailable);
        return;
      }
    }
    // The DLSS hint's evidence: a game's DLSS, not the present's own block.
    if (present == nullptr) ngx11_dlss_evaluate_seen.store(true, std::memory_order_relaxed);
    ID3D11Resource* resources[bridge::kResourceKeyCount] = {};
    ID3D11Texture2D* textures[bridge::kResourceKeyCount] = {};
    for (size_t i = 0; i < bridge::kResourceKeyCount; ++i) {
      resources[i] =
          bridge::GetD3D11Resource(parameters, bridge::kResourceKeyNames[i]);
      D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      if (resources[i] != nullptr) resources[i]->GetType(&dimension);
      if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        textures[i] = static_cast<ID3D11Texture2D*>(resources[i]);
      }
    }
    if (textures[at(ResourceKey::kColor)] == nullptr) {
      name(NrDeclineReason::kNgxNotDlssEvaluation);
      return;
    }
    // Present MVs are counted by the ProcessInline(PreSR) call below.
    if (resources[at(ResourceKey::kMotionVectors)] == nullptr) {
      CountMotionPresence(false);
    }
    if (resources[at(ResourceKey::kOutput)] == nullptr
        || resources[at(ResourceKey::kMotionVectors)] == nullptr
        || resources[at(ResourceKey::kDepth)] == nullptr) {
      decline(NrDeclineReason::kNgxMissingGuides,
              "the D3D11 DLSS parameter block lacks Output/Motion/Depth"
              " pointers");
      return;
    }
    ID3D11Texture2D* const output = textures[at(ResourceKey::kOutput)];
    D3D11_TEXTURE2D_DESC output_desc = {};
    if (output != nullptr) output->GetDesc(&output_desc);
    if (output == nullptr || output_desc.ArraySize != 1
        || output_desc.SampleDesc.Count != 1) {
      decline(NrDeclineReason::kNgxOutputGeometry,
              "the D3D11 DLSS output is not a single-sample, single-slice 2D"
              " texture");
      return;
    }
    if (textures[at(ResourceKey::kMotionVectors)] == nullptr
        || textures[at(ResourceKey::kDepth)] == nullptr) {
      decline(NrDeclineReason::kBridgeFormat,
              "the motion vectors or the depth are not 2D textures");
      return;
    }

    // The ordered SR caller already owns the immediate-context section.
    // Only the ordinary path can start the bridge or load its runtime.
    NrDeclineReason up = kBridgeReady;
    if (ordered_sr == nullptr) {
      up = EnsureBridgeUp(context);
    } else if (const auto state = bridge_state.load(std::memory_order_acquire); state != BridgeState::kUp) {
      up = (state == BridgeState::kLost ? NrDeclineReason::kBridgeLost : NrDeclineReason::kBridgeDown);
    }
    if (up == NrDeclineReason::kNrRuntimeUnavailable) {
      name(up);
      return;
    }
    if (up != kBridgeReady) {
      decline(up, up == NrDeclineReason::kBridgeLost
                      ? "the Direct3D 11 bridge was lost earlier in this"
                        " session"
                      : "the Direct3D 11 bridge is not up (starting, or"
                        " backing off after a failed start - the start line"
                        " names the step)");
      return;
    }
    ID3D11DeviceContext* native = context;
    renodx::utils::directx::NativeFromReShadeProxy(&native);
    // The device section, NGX turn, then runtime_mutex, held to the end:
    // the copies, Signal, Flush, Wait and copy-back below all run on the
    // game's immediate context.  A present or teardown that held the section
    // first ran to completion meanwhile, so everything is checked under both.
    const BridgeDeviceLock device_lock(context);
    const ngx_serial::Call ngx_turn;
    RuntimeLock lock(runtime_mutex);
    if (ordinary_access != nullptr && (!ordinary_access->allowed
        || fg::xefg::QueryOrdinaryPresent(ordinary_access->swapchain, ordinary_access->backbuffer,
               ordinary_access->output) != *ordinary_access)) {
      name(NrDeclineReason::kPresentPreFg);
      return;
    }
    if (ordered_sr != nullptr && !pre && present == nullptr && !plan.mixed
        && edit_reuse_enabled.load() && monitor_requested.load()) {
      if (const auto source = features.find(handle);
          source != features.end() && source->second.source_generation == ordered_sr->generation
          && source->second.sr_sequence == ordered_sr->sequence) {
        monitor_frame = ObserveEditReuseMonitorFrame(source->second, source->second.source_device11_identity.Get(),
            stage_plan::Stage::UPSCALED, output_desc.Width, output_desc.Height);
      }
    }
    if (native != bridge.context_native) {
      decline(NrDeclineReason::kBridgeDown,
              bridge.context_native == nullptr
                  ? "the Direct3D 11 bridge was released while this evaluate"
                    " waited for the device"
                  : "DLSS was evaluated on a second D3D11 immediate context;"
                    " the bridge serves the first one");
      return;
    }
    independent_present_pair = present != nullptr && present->d3d11_bridge && !pre
        && !plan.mixed && plan.pass_count == 2 && plan.At(stage_plan::Stage::PRESENT).count == 2
        && textures[at(ResourceKey::kColor)] == output && PresentResolutionPairAllowed(*present);
    bool strict_delivery = plan.mixed || independent_present_pair;
    const uint64_t done = bridge.fence_done12->GetCompletedValue();
    if (done == UINT64_MAX
        || bridge_device_removed.load(std::memory_order_acquire)) {
      char why[96];
      snprintf(why, sizeof(why), "the private Direct3D 12 device was removed (reason 0x%08lx)",
               static_cast<unsigned long>(bridge.device12->GetDeviceRemovedReason()));
      MarkBridgeLost(why);
    } else if (bridge_trip_burst.load(std::memory_order_acquire)) {
      MarkBridgeLost("the watchdog released three stalled Direct3D 12"
                     " submissions within 60 s");
    }
    if (bridge_state.load(std::memory_order_acquire) == BridgeState::kLost) {
      decline(NrDeclineReason::kBridgeLost, "the Direct3D 11 bridge is lost");
      return;
    }
    // A trip holds NR off until the D3D12 queue has caught up with every
    // submission the watchdog released.  The watchdog clears the flag at its
    // next poll; `done` is read here anyway, so a caught-up queue serves
    // this evaluate instead of up to one poll later (the e2e11 native_field
    // lane counted 107 declines after one trip, frames without NR being
    // cheap).
    if (bridge_tripped.load(std::memory_order_acquire)) {
      if (done < bridge_submitted_value.load(std::memory_order_relaxed)) {
        decline(NrDeclineReason::kBridgeTimeout,
                "a Direct3D 12 submission did not finish within 500 ms, so the"
                " watchdog released the Direct3D 11 wait");
        return;
      }
      bridge_tripped.store(false, std::memory_order_release);
    }
    if (done < bridge_pending_delivery_value) {
      decline(NrDeclineReason::kBridgeTimeout,
              "the previous undelivered Bridge submission is still on the GPU; its twins cannot be reused");
      return;
    }
    bridge_pending_delivery_value = 0;
    DrainBridgeRetired(done);
    const uint64_t value =
        bridge_submitted_value.load(std::memory_order_relaxed) + 1;
    BridgeSlot& slot = bridge.ring[value % kBridgeRing];
    if (done < slot.value) {
      decline(NrDeclineReason::kBridgeBusy,
              "every bridge submission in the ring is still on the GPU");
      return;
    }
    slot.temporal.reset();
    slot.temporal_output = {};
    NrDeclineReason refusal = NrDeclineReason::kBridgeFormat;
    BridgeSurfaceSet* const set =
        EnsureBridgeSet(handle, textures, pre, present != nullptr, &refusal);
    if (set == nullptr) {
      decline(refusal,
              refusal == NrDeclineReason::kBridgeFormat
                  ? "the DLSS surfaces cannot cross to Direct3D 12 (the bridge"
                    " line above names the shape)"
                  : "the bridge surfaces could not be allocated; they are"
                    " built again on a backoff (the bridge line above names"
                    " the step)");
      return;
    }
    const auto created = create_contracts.find(handle);
    IUnknown* const device11_identity = bridge_device11_identity.load(std::memory_order_acquire);
    bool trusted_sr = false;
    if (ordered_sr != nullptr && !pre && present == nullptr && !plan.mixed) {
      if (const auto source = features.find(handle);
          source != features.end() && created != create_contracts.end() && device11_identity != nullptr
          && created->second.source_device11_identity.Get() == device11_identity
          && created->second.source_generation == ordered_sr->generation
          && source->second.source_generation == ordered_sr->generation
          && source->second.sr_sequence == ordered_sr->sequence
          && resources[at(ResourceKey::kOutput)] == ordered_sr->output
          && resources[at(ResourceKey::kMotionVectors)] == ordered_sr->motion
          && resources[at(ResourceKey::kDepth)] == ordered_sr->depth
          && resources[at(ResourceKey::kExposureTexture)] == ordered_sr->exposure) {
        // A cached layout can be reused by different texture objects. Prove
        // that the actual copies in this evaluate belong to the immediate device.
        for (const auto key : {ResourceKey::kOutput, ResourceKey::kMotionVectors, ResourceKey::kDepth,
                               ResourceKey::kExposureTexture}) {
          if (key == ResourceKey::kExposureTexture && set->exposure11 == nullptr) continue;
          Microsoft::WRL::ComPtr<ID3D11Device> owner;
          textures[at(key)]->GetDevice(&owner);
          if (renodx::utils::directx::NativeIdentity(owner.Get()) != device11_identity) {
            decline(NrDeclineReason::kBridgeFormat, "an SR surface changed to a different D3D11 device");
            return;
          }
        }
        trusted_sr = output_desc.Usage != D3D11_USAGE_IMMUTABLE;
      }
      if (!trusted_sr) {
        decline(NrDeclineReason::kBridgeFormat, "the successful SR no longer has the ordered Bridge output contract");
        return;
      }
      // The ring owns every one of these recordings. Discard completed lists
      // so the core can adopt the old workset or recover after a timed-out frame.
      if (!RetireBridgeRecordings()) {
        decline(NrDeclineReason::kBridgeDown, "the previous Bridge recording could not be discarded");
        return;
      }
      PruneCompletedSubmissionUses();
    }
    const auto game_output = (trusted_sr ? reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output)) : 0);
    if (game_output != 0 && nr_adaptive_enabled.load()) {
      uint64_t generation = 0;
      UINT size = sizeof(generation);
      if (FAILED(output->GetPrivateData(kAdaptiveOutputIdentityGuid, &size, &generation))
          || size != sizeof(generation) || generation == 0) {
        generation = next_adaptive_output_identity++;
        if (FAILED(output->SetPrivateData(kAdaptiveOutputIdentityGuid, sizeof(generation), &generation))) {
          generation = 0;
        }
      }
      const output_framerate::SourceIdentity present_source{
          .handle = reinterpret_cast<uintptr_t>(handle), .generation = ordered_sr->generation,
          .device = reinterpret_cast<uintptr_t>(device11_identity), .resource = game_output, .resource_generation = generation};
      if (set->present_source != present_source) {
        if (set->present_source.handle != 0) {
          output_framerate::ForgetSourceOutput(set->present_source.handle, &set->present_source);
        }
        set->present_source = present_source;
      }
      set->present_source_sequence = ordered_sr->sequence;
    }
    const BridgeAdaptiveSource bridge_source{
        .api = capability::Api::DX11, .backend = capability::Backend::DX11_BRIDGE,
        .handle = handle, .device = bridge.device12, .list = slot.list,
        .device11_identity = device11_identity,
        .device_generation = bridge_adaptive_device_generation.load(std::memory_order_relaxed),
        .source_generation = (created != create_contracts.end() ? created->second.source_generation : 0),
        .shared_layout = set->layout_generation, .stage = stage_plan::Stage::UPSCALED,
        .sr_sequence = (trusted_sr ? ordered_sr->sequence : 0),
        .output_twin = (trusted_sr ? set->output12 : nullptr),
        .game_output = game_output,
        .game_output_generation = (set->present_source.resource == game_output ? set->present_source.resource_generation : 0),
        .look_bridge_expanded_motion = (set->motion_convert ? set->motion12 : nullptr),
#if defined(NR_NEXUS_DEV_CONTROL)
        .sr_marker_current = sr_output_marker.window.enabled && !pre && present == nullptr
            && sr_output_marker.api == sr::Api::DX11 && !sr_output_marker.at_present
            && sr_output_marker.output == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output))
            && sr_output_marker.sr_motion == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
                resources[at(ResourceKey::kMotionVectors)]))
            && sr_output_marker.sr_depth == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
                resources[at(ResourceKey::kDepth)])),
#endif
    };
    output_framerate::OutputIdentity selected_output;
    fg::xefg::BridgeOffEvidence selected_off;
    adaptive_bridge = trusted_sr && nr_adaptive_enabled.load()
        && BridgeAdaptiveEligible(bridge_source, slot.list, bridge.device12, handle, plan, &selected_output, &selected_off);
    bool poll_adaptive_timers = false;
    const auto settle_adaptive = [&](NrRecording* recording) {
      const auto& receipt = recording->adaptive_delivery;
      if (receipt.frame.session != nullptr) {
        ResolveAdaptiveDelivery(receipt, delivered && (receipt.frame.enabled || !receipt.frame.session->settings.enabled));
      }
      if (poll_adaptive_timers) {
        gpu_timers::Poll(true, false);
      }
    };
    const std::unique_ptr<NrRecording, decltype(settle_adaptive)> adaptive_delivery(&bridge_recording, settle_adaptive);
    strict_delivery |= adaptive_bridge;
    if (!strict_delivery && !pre && present == nullptr) {
      // Let the original SR run while the CPU records NR. The input fence
      // below still orders the shared copies after SR on this context.
      bridge.context11->Flush();
    }
    if (FAILED(slot.allocator->Reset())
        || FAILED(slot.list->Reset(slot.allocator, nullptr))) {
      bridge_skew.fetch_add(1, std::memory_order_relaxed);
      decline(NrDeclineReason::kBridgeDown,
              "the bridge command list could not be reset");
      return;
    }
    submission::OnCommandListReset(slot.list);
    submission::SetRecordingOwner(slot.list, submission::RecordingOwner::kBridge);
    // Discard recording proofs and tracked scratch before releasing the
    // device/runtime locks. A teardown can destroy the list after that point.
    struct RecordingScope {
      ID3D12GraphicsCommandList* list;
      WorksetKey key;
      const bool* touched;
      const bool* issued;
      bool strict_delivery;
      bool trusted_sr;
      ~RecordingScope() {
        if ((!strict_delivery && !trusted_sr) || !*touched || *issued) return;
        submission::OnCommandListReset(list);
        if (!strict_delivery) return;
        RetireWorkset(key);
        if (auto state = features.find(key.handle); state != features.end()) {
          FeatureState* session = (key.pre_sr && state->second.render_session
              ? state->second.render_session.get() : &state->second);
          ReleaseAllNrSlots(*session, true);
        }
      }
    };
    // Before upscaling: the pipeline left NR's result in the game's Color
    // (only on a true return; a decline leaves the game's image alone).
    bool swapped = false;
    // The twin NR runs on, and the state the pipeline reads it in: NR writes
    // the Output twin after upscaling and reads the Color twin before it.
    ID3D11DeviceContext4* const ctx = bridge.context11;
    auto& cpu = bridge_cpu_timing[pre ? 1 : 0];
    const bool measure_cpu = telemetry_seconds.load(std::memory_order_relaxed) != 0;
    int64_t cpu_start = (measure_cpu ? SteadyNowNs() : 0);
    if (measure_cpu) {
      ++cpu.samples;
    }
    bool input_submitted = false;
    const auto submit_input = [&] {
      if (input_submitted) return true;
      // The ordinary caller's neutral textures are cleared once and never
      // written again. Keep their private twins after an ordered copy, but
      // revoke that fact before any native guides can overwrite the twins.
      const bool neutral_guides = present != nullptr && present->reusable_dx11_neutral_guides;
      const bool copy_guides = !neutral_guides || !set->neutral_guides_seeded;
      if (copy_guides) {
        set->neutral_guides_seeded = false;
        ctx->CopySubresourceRegion(set->motion_convert ? set->motion_stage : set->motion11, 0, 0, 0, 0,
                                   textures[at(ResourceKey::kMotionVectors)], 0, nullptr);
      }
      if (set->exposure11 != nullptr) {
        ctx->CopySubresourceRegion(set->exposure11, 0, 0, 0, 0,
                                   textures[at(ResourceKey::kExposureTexture)], 0,
                                   nullptr);
      }
      if (copy_guides) {
        ctx->CopySubresourceRegion(set->depth_convert ? set->depth_stage : set->depth11, 0, 0, 0, 0,
                                   textures[at(ResourceKey::kDepth)], 0, nullptr);
      }
      if (copy_guides && (set->depth_convert || set->motion_convert)) {
        // The only compute state the pass touches is the shader, SRV 0 and
        // UAV 0; all three go back exactly (the shader with its class
        // instances, the UAV with its counter untouched).
        ID3D11ComputeShader* saved_shader = nullptr;
        ID3D11ClassInstance* saved_instances[256] = {};
        UINT saved_instance_count = 256;
        ID3D11ShaderResourceView* saved_srv = nullptr;
        ID3D11UnorderedAccessView* saved_uav = nullptr;
        ctx->CSGetShader(&saved_shader, saved_instances, &saved_instance_count);
        ctx->CSGetShaderResources(0, 1, &saved_srv);
        ctx->CSGetUnorderedAccessViews(0, 1, &saved_uav);
        const auto convert = [&](ID3D11ComputeShader* shader, ID3D11ShaderResourceView* srv,
                                 ID3D11UnorderedAccessView* uav, const D3D11_TEXTURE2D_DESC& desc) {
          ctx->CSSetShader(shader, nullptr, 0);
          ctx->CSSetShaderResources(0, 1, &srv);
          ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
          ctx->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);
        };
        if (set->motion_convert) {
          convert(bridge.motion_cs, set->motion_srv, set->motion_uav, set->descs[at(ResourceKey::kMotionVectors)]);
        }
        if (set->depth_convert) {
          convert(bridge.depth_cs, set->depth_srv, set->depth_uav, set->descs[at(ResourceKey::kDepth)]);
        }
        const UINT keep_counter = static_cast<UINT>(-1);
        ctx->CSSetUnorderedAccessViews(0, 1, &saved_uav, &keep_counter);
        ctx->CSSetShaderResources(0, 1, &saved_srv);
        ctx->CSSetShader(saved_shader, saved_instances, saved_instance_count);
        ReleaseCom(saved_uav);
        ReleaseCom(saved_srv);
        ReleaseCom(saved_shader);
        for (UINT i = 0; i < saved_instance_count && i < 256; ++i) {
          ReleaseCom(saved_instances[i]);
        }
      }
      if (pre) {
        ctx->CopySubresourceRegion(set->color11, 0, 0, 0, 0,
                                   textures[at(ResourceKey::kColor)], 0, nullptr);
      } else {
        ctx->CopySubresourceRegion(set->output11, 0, 0, 0, 0, output, 0, nullptr);
      }
      if (measure_cpu) {
        cpu.input_ns += SteadyNowNs() - cpu_start;
        cpu_start = SteadyNowNs();
      }
      if (FAILED(ctx->Signal(bridge.fence_in11, value))) {
        bridge_skew.fetch_add(1, std::memory_order_relaxed);
        if (plan.mixed) decline(NrDeclineReason::kBridgeDown, "the D3D11 input fence signal failed");
        return false;
      }
      bridge_signals.fetch_add(1, std::memory_order_relaxed);
      ctx->Flush();
      // The following frame still waits on this same immediate context.
      set->neutral_guides_seeded = neutral_guides;
      input_submitted = true;
      return true;
    };
    std::optional<temporal_backend::FrameDx12> staged_nvof_source;
    temporal_backend::NvofOutcomeDx12 nvof_outcome;
    temporal_backend::NvofSettingsReceiptDx12 nvof_settings;
    auto used_motion_source = temporal_backend::MotionSourceDx12::UNAVAILABLE;
    temporal_backend::AmdAnalysisUse amd_analysis;
    bool stage_owned = false;
    bool guide_issued = false;
    bool independent_guides = false;
    ID3D12Fence* guide_completion = nullptr;
    const temporal_backend::client::Delivery* early_guides = nullptr;
    std::optional<temporal_backend::DepthPolicy> recorded_depth_policy;
    const auto commit_guides = [&](ID3D12Fence* completion) {
      const temporal_backend::SubmittedDx12 receipt{.fence = completion, .value = value,
          .source_generation = slot.temporal_output.source_generation,
          .source_sequence = slot.temporal_output.source_sequence,
          .slot = static_cast<uint32_t>(value % kBridgeRing)};
      slot.temporal->module->commit(slot.temporal->native, &receipt);
      guide_completion = completion;
    };
    const auto retire_staging = [&](int*) {
      if (!stage_owned) return;
      if (!guide_issued && staged_nvof_source && slot.temporal != nullptr) {
        slot.temporal->DiscardNvof(*staged_nvof_source);
      }
      // The input copy, and possibly the guide list, are already in flight.
      // Do not reuse their slot when later NR recording fails.
      const bool done_queued = (guide_issued || SUCCEEDED(bridge.queue->Wait(bridge.fence_in12, value)))
          && SUCCEEDED(bridge.queue->Signal(bridge.fence_done12, value));
      if (done_queued && guide_issued && !independent_guides && guide_completion == nullptr) {
        commit_guides(bridge.fence_done12);
      }
      const bool queued = done_queued && SUCCEEDED(bridge.queue->Signal(bridge.fence_out12, value));
      slot.value = value;
      set->last_value = value;
      bridge_submitted_value.store(value, std::memory_order_release);
      bridge_pending_delivery_value = value;
      if (!queued) {
        MarkBridgeLost("the submitted bridge input could not retire");
      }
    };
    int staging_owner = 0;
    const std::unique_ptr<int, decltype(retire_staging)> staged_source_owner(&staging_owner, retire_staging);
    ID3D12Resource* const nr_twin = pre ? set->color12 : set->output12;
    const RecordingScope recording_scope{
        .list = slot.list,
        .key = {handle, (independent_present_pair ? present->workset_key : nr_twin), pre},
        .touched = &touched, .issued = &issued, .strict_delivery = strict_delivery, .trusted_sr = trusted_sr};
    const D3D12_RESOURCE_STATES nr_twin_state =
        pre ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
            : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    {
      const InjectedCommandScope injected;
      // Shared resources arrive in COMMON and must leave in it: the D3D11
      // side reads and writes them between submissions.
      Transition(slot.list, nr_twin, D3D12_RESOURCE_STATE_COMMON, nr_twin_state);
      Transition(slot.list, set->motion12, D3D12_RESOURCE_STATE_COMMON,
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      Transition(slot.list, set->depth12, D3D12_RESOURCE_STATE_COMMON,
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      if (set->exposure12 != nullptr) {
        Transition(slot.list, set->exposure12, D3D12_RESOURCE_STATE_COMMON,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      }
      ID3D12Resource* twins[bridge::kResourceKeyCount] = {
          set->color12, set->output12, set->motion12, set->depth12, set->exposure12};
      using temporal_backend::DepthPolicy;
      const bool estimation = TemporalGuideEstimationEnabled();
      const bool estimate_nr = estimation && present != nullptr && present->guide_mode == 0;
      const bool shared_policy_source = present != nullptr && present->temporal_source_generation != 0
          && present->temporal_source_sequence != 0 && present->temporal_media_ticket.sample == 0;
      const std::optional<DepthPolicy> depth_policy = (shared_policy_source
          ? std::optional{RequestedTemporalDepthPolicy()} : std::nullopt);
      const bool native_current = present != nullptr && (!shared_policy_source || present->temporal_native_current);
      const bool native_motion = native_current && present->temporal_native_motion;
      const bool native_depth = native_current && present->temporal_native_depth;
      const bool native_only = !estimation && shared_policy_source && present->temporal_fg_consumer
          && native_motion && native_depth && present->temporal_native_jitter_uv.has_value();
      const bool needs_motion = estimate_nr && !native_motion;
      const bool needs_depth = !native_depth && (estimate_nr
          || (estimation && present != nullptr && present->guide_mode == 1 && native_motion
              && present->temporal_native_current));
      const auto color_space = (present != nullptr && present->hdr_color_space == reshade::api::color_space::hdr10_pq
          ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
          : present != nullptr && present->hdr_color_space == reshade::api::color_space::scrgb
              ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
      bool guides_recorded = false;
      if (const auto* candidate = (present != nullptr ? present->early_dx11_guides : nullptr);
          (estimation || native_only) && candidate != nullptr && (present->reusable_dx11_neutral_guides || candidate->depth_policy.has_value())
          && (!native_only || (candidate->native_pair_capture != 0 && candidate->native_pair_capture == present->guide_serial))
          && present->early_dx11_guide_queue == bridge.queue && present->early_dx11_guide_color_space == color_space
          && candidate->context != nullptr
          && candidate->context->device == bridge.device12 && candidate->context->native != nullptr
          && candidate->HasGuides(present->temporal_source_generation, present->temporal_source_sequence)
          && (!native_motion || candidate->motion_source == temporal_backend::MotionSourceDx12::NATIVE)
          && (!native_depth || (candidate->native_depth && candidate->native_depth_source != 0
                                && candidate->native_depth_source == present->temporal_native_depth_source))) {
        const auto color_desc = nr_twin->GetDesc();
        const bridge::ParameterView contract_view(parameters, twins);
        const auto contract = DeriveFeatureState(&contract_view);
        if (candidate->context->format == color_desc.Format && candidate->context->width == color_desc.Width
            && candidate->context->height == color_desc.Height
            && (candidate->depth_policy.has_value()
                || (candidate->guides.width == (contract.input_width != 0 ? contract.input_width : color_desc.Width)
                    && candidate->guides.height == (contract.input_height != 0 ? contract.input_height : color_desc.Height)))) {
          // The earlier producer has already submitted these reads/writes
          // and owns its slot number. Use this queue's order and retain its
          // context on the real NR recording, without another Record/Commit.
          early_guides = candidate;
          guides_recorded = true;
          slot.temporal = candidate->context;
          slot.temporal_output = candidate->guides;
          nvof_outcome = candidate->nvof;
          nvof_settings = candidate->nvof_settings;
          used_motion_source = candidate->motion_source;
          amd_analysis = candidate->amd_analysis;
          recorded_depth_policy = candidate->depth_policy;
        }
      }
      // An FG-only estimate must use the frontend's pre-effects scene. The
      // composed twin may still supply NR or normalize current game guides.
      const bool analyze_for_fg = present != nullptr && present->temporal_fg_consumer
          && (!late_composed || native_motion || native_depth);
      if ((estimation || native_only) && early_guides == nullptr && present != nullptr && present->temporal_source_generation != 0
          && present->temporal_source_sequence != 0
          && (analyze_for_fg || needs_motion || needs_depth)) {
        const auto color = nr_twin->GetDesc();
        const auto amd_settings = RequestedAmdAnalysisSettings();
        const auto analysis_source = temporal_backend::AnalysisSourceExtent(
            static_cast<uint32_t>(color.Width), color.Height, present->temporal_visible.x, present->temporal_visible.y,
            present->temporal_visible.width, present->temporal_visible.height);
        const bridge::ParameterView contract_view(parameters, twins);
        const auto contract = DeriveFeatureState(&contract_view);
        temporal_backend::FrameDx12 source_frame{.commands = slot.list, .color = nr_twin,
            .color_state = nr_twin_state, .color_space = color_space,
            .source_generation = present->temporal_source_generation, .source_sequence = present->temporal_source_sequence,
            .slot = static_cast<uint32_t>(value % kBridgeRing), .reset = present->temporal_reset,
            .visible_x = present->temporal_visible.x, .visible_y = present->temporal_visible.y,
            .visible_width = present->temporal_visible.width, .visible_height = present->temporal_visible.height};
        if (native_motion) {
          const auto extent = set->motion12->GetDesc();
          const bool low_resolution = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
          const float view_width = static_cast<float>(low_resolution ? contract.input_width : color.Width);
          const float view_height = static_cast<float>(low_resolution ? contract.input_height : color.Height);
          source_frame.native_motion = set->motion12;
          source_frame.motion_view_scale_x = view_width / static_cast<float>(extent.Width);
          source_frame.motion_view_scale_y = view_height / static_cast<float>(extent.Height);
          source_frame.motion_view_offset_x = static_cast<float>(contract.motion_x) / extent.Width;
          source_frame.motion_view_offset_y = static_cast<float>(contract.motion_y) / extent.Height;
          source_frame.motion_to_uv_x = contract.motion_scale_x / view_width;
          source_frame.motion_to_uv_y = contract.motion_scale_y / view_height;
          source_frame.motion_includes_jitter =
              (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
          if (!present->temporal_xefg_camera && contract.has_jitter
              && contract.input_width != 0 && contract.input_height != 0) {
            source_frame.native_jitter_known = true;
            source_frame.native_jitter_u = contract.jitter_x / contract.input_width;
            source_frame.native_jitter_v = contract.jitter_y / contract.input_height;
          }
        }
        if (const auto& jitter = present->temporal_native_jitter_uv; jitter) {
          source_frame.native_jitter_known = true;
          source_frame.native_jitter_u = (*jitter)[0];
          source_frame.native_jitter_v = (*jitter)[1];
        }
        if (native_depth) {
          const auto extent = set->depth12->GetDesc();
          source_frame.native_depth = set->depth12;
          source_frame.native_depth_inverted = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
          source_frame.depth_view_scale_x = static_cast<float>(contract.input_width) / extent.Width;
          source_frame.depth_view_scale_y = static_cast<float>(contract.input_height) / extent.Height;
          source_frame.depth_view_offset_x = static_cast<float>(contract.depth_x) / extent.Width;
          source_frame.depth_view_offset_y = static_cast<float>(contract.depth_y) / extent.Height;
        }
        source_frame.want_estimated_depth = needs_depth || present->temporal_fg_consumer;
        const auto nvof = RequestedTemporalNvof();
        if (depth_policy.has_value()) {
          if (!submit_input()) return;
          stage_owned = true;
          independent_guides = true;
          source_frame.color_state = D3D12_RESOURCE_STATE_COMMON;
          temporal_backend::client::GuideSubmission::ReadPoint read_point;
          // The submitted input twin is in COMMON. Native guides promote
          // for shader reads and decay before the bridge's NR transitions.
          if (set->temporal_nr_submission.Submit(bridge.queue, source_frame,
                  {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &set->temporal_nr_guides,
                  bridge.fence_in12, value, nullptr, nvof,
                  present->temporal_xefg_camera ? &kStandaloneCameraShader : nullptr,
                  nullptr, amd_settings, &kStandaloneSdkDepthShader, &read_point, false, true, depth_policy,
                  false, false, native_only)) {
            if (native_depth && source_frame.native_depth == set->depth12
                && present->temporal_native_depth_source != 0
                && set->temporal_nr_guides.native_depth && set->temporal_nr_guides.guides.depth_ready) {
              // The recorded input is a converted DX12 twin of this verified
              // SR capture. Keep the original depth identity for comparison.
              set->temporal_nr_guides.native_depth_source = present->temporal_native_depth_source;
            }
            early_guides = &set->temporal_nr_guides;
            if (present->temporal_delivery != nullptr) *present->temporal_delivery = *early_guides;
            slot.temporal = early_guides->context;
            slot.temporal_output = early_guides->guides;
            nvof_outcome = early_guides->nvof;
            nvof_settings = early_guides->nvof_settings;
            used_motion_source = early_guides->motion_source;
            amd_analysis = early_guides->amd_analysis;
            recorded_depth_policy = early_guides->depth_policy;
            guides_recorded = true;
          }
          guide_issued = static_cast<bool>(read_point);
        } else {
          if (set->temporal == nullptr || set->temporal->device != bridge.device12
              || set->temporal->width != color.Width || set->temporal->height != color.Height
              || set->temporal->format != color.Format
              || set->temporal->requested_analysis != temporal_backend::AmdAnalysisExtent(
                  static_cast<uint32_t>(color.Width), color.Height, amd_settings, analysis_source)
              || !set->temporal->estimates_depth) {
            set->temporal = std::make_shared<temporal_backend::client::Dx12Context>(bridge.device12,
                static_cast<uint32_t>(color.Width), color.Height, color.Format,
                temporal_backend::Shader{.data = __temporal_guides.data(), .size = __temporal_guides.size()},
                contract.input_width, contract.input_height, true, true, false, amd_settings, analysis_source);
          }
          slot.temporal = set->temporal;
          if (slot.temporal->native != nullptr) {
            if (nvof) {
              if (source_frame.native_motion != nullptr
                  && (!source_frame.motion_includes_jitter || source_frame.native_jitter_known)) {
                nvof_outcome = {.result = temporal_backend::Result::UNSUPPORTED, .reason = "native_motion_preferred"};
              } else {
                // The bridge input copy was already required. Move that same
                // copy before the asynchronous optical-flow reader; the still
                // unsubmitted NR recording has not changed the actual twin state.
                if (!submit_input()) return;
                stage_owned = true;
                staged_nvof_source = source_frame;
                staged_nvof_source->color_state = D3D12_RESOURCE_STATE_COMMON;
                nvof_outcome = slot.temporal->StageNvof(*staged_nvof_source, bridge.queue, nvof,
                                                       bridge.fence_in12, value, &nvof_settings);
              }
            }
            if (present->temporal_xefg_camera) {
              slot.temporal->EnableCamera(kStandaloneCameraShader, &kStandaloneSdkDepthShader);
            }
            auto* const guide_list = (present->temporal_xefg_camera && !pre ? BeginBridgeGuidePrefix(&slot) : nullptr);
            const auto transition_guides = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
              if (source_frame.native_motion != nullptr) Transition(guide_list, source_frame.native_motion, before, after);
              if (source_frame.native_depth != nullptr) Transition(guide_list, source_frame.native_depth, before, after);
            };
            if (guide_list != nullptr) {
              // Let the existing D3D11 input copy run while recording the
              // guides. The private queue still waits for that exact copy.
              if (!submit_input()) {
                guide_list->Close();
                return;
              }
              stage_owned = true;
              source_frame.commands = guide_list;
              source_frame.color_state = D3D12_RESOURCE_STATE_COMMON;
              transition_guides(D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            temporal_backend::AmdFlowReceiptDx12 amd_flow;
            const auto estimated = slot.temporal->Record(source_frame, &slot.temporal_output, &present->temporal_media_ticket,
                &used_motion_source, amd_settings.refinement, &amd_flow, nullptr, depth_policy);
            const bool estimated_guides = estimated == temporal_backend::Result::READY
                || estimated == temporal_backend::Result::WARMING;
            if (guide_list != nullptr) {
              transition_guides(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
              if (FAILED(guide_list->Close())) {
                set->temporal.reset();
                decline(NrDeclineReason::kBridgeDown, "the XeFG guide recording could not be closed");
                return;
              }
              if (estimated_guides) {
                // The same queue orders NR behind these guides. This fence
                // never authorizes a color copy or resource retirement.
                if (FAILED(bridge.queue->Wait(bridge.fence_in12, value))) {
                  set->temporal.reset();
                  decline(NrDeclineReason::kBridgeDown, "the XeFG guide input wait could not be queued");
                  return;
                }
                ID3D12CommandList* const guide_lists[] = {guide_list};
                bridge.queue->ExecuteCommandLists(1, guide_lists);
                guide_issued = true;
                if (SUCCEEDED(bridge.queue->Signal(bridge.fence_guide.Get(), value))) {
                  commit_guides(bridge.fence_guide.Get());
                }
              }
            }
            amd_analysis = temporal_backend::ObserveAmdAnalysis(
                slot.temporal->analysis, {.width = slot.temporal->width, .height = slot.temporal->height},
                source_frame, used_motion_source, slot.temporal_output, amd_flow);
            guides_recorded = estimated_guides;
            if (estimated_guides && slot.temporal->module->record_shared_guides != nullptr) {
              recorded_depth_policy = depth_policy;
            } else if (!estimated_guides) {
              set->temporal.reset();
            }
          }
        }
      }
      const bool bound_motion = guides_recorded && needs_motion && slot.temporal_output.motion_ready
          && slot.temporal_output.motion != nullptr;
      const bool bound_depth = guides_recorded && needs_depth && slot.temporal_output.depth_ready
          && slot.temporal_output.depth != nullptr && !(early_guides != nullptr ? early_guides->native_depth : native_depth)
          && (early_guides == nullptr || WaitForTemporalPresentDepth(bridge.queue, *early_guides));
      if (present != nullptr) {
        if (bound_motion) {
          twins[at(ResourceKey::kMotionVectors)] = slot.temporal_output.motion;
        }
        if (bound_depth) {
          twins[at(ResourceKey::kDepth)] = slot.temporal_output.depth;
        }
        const std::array temporal_models{handle};
        ObserveTemporalGuideSources(temporal_models, &set->temporal_guide_sources,
            static_cast<uint8_t>((!bound_motion && present->temporal_native_motion ? 1u : 0u)
                | (!bound_depth && present->temporal_native_depth ? 2u : 0u)
                | (bound_motion ? 4u : 0u) | (bound_depth ? 8u : 0u)
                | (bound_depth && recorded_depth_policy ? (static_cast<uint8_t>(*recorded_depth_policy) + 1u) << 4 : 0u)));
      }
      const bridge::ParameterView view(parameters, twins);
      // There is no host state on the bridge's own list to restore, so the
      // restore-target gate has nothing to wait for.
      gate_ever_opened.store(true, std::memory_order_relaxed);
      // From here the pipeline names the terminal (success or a decline).
      named = true;
      const int64_t started_ns = SteadyNowNs();
      if (pre) {
        PreSrSwap swap;
        auto look_source = bridge_source;
        if (pre_look_source != nullptr && pre_look_source->generation == look_source.source_generation) {
          look_source.sr_sequence = pre_look_source->sequence;
          swap.look_bridge_source = &look_source;
        }
        swapped = ProcessInlinePreSR(slot.list, handle, &view, swap, &touched);
        completed = evaluate_chain.render_complete;
        if (plan.mixed && !completed) swapped = false;
        if (swapped) {
          render_look_delivery = std::move(swap.look_delivery);
          // NR's result into the Color twin, which the game's DLSS reads.
          Transition(slot.list, set->color12, nr_twin_state,
                     D3D12_RESOURCE_STATE_COPY_DEST);
          Transition(slot.list, swap.result, kPreSrReadable,
                     D3D12_RESOURCE_STATE_COPY_SOURCE);
          CopyMip0(slot.list, set->color12, swap.result);
          Transition(slot.list, swap.result, D3D12_RESOURCE_STATE_COPY_SOURCE,
                     kPreSrReadable);
          Transition(slot.list, set->color12, D3D12_RESOURCE_STATE_COPY_DEST,
                     nr_twin_state);
        }
      } else {
        // At the present the back buffer's twin rests where a DLSS output's
        // does, not in PRESENT.
        PresentTarget at_present = present != nullptr ? *present : PresentTarget{};
#if defined(NR_NEXUS_DEV_CONTROL)
        at_present.bridge_timing_source = {
            .generation = at_present.temporal_source_generation,
            .sequence = at_present.temporal_source_sequence,
            .fence = reinterpret_cast<uintptr_t>(bridge.fence_done12),
            .value = value};
#endif
        at_present.output_state = nr_twin_state;
        at_present.d3d11_bridge = true;
        at_present.bridge_hdr_twin = (late_composed && ordinary_access != nullptr && !strict_delivery
            ? set->output12 : nullptr);
        if (present != nullptr) {
          const bool bound_plane = recorded_depth_policy == DepthPolicy::FIXED_PLANE
              || (early_guides != nullptr
                  ? early_guides->depth_binding == temporal_backend::client::DepthBindingDx12::FALLBACK_PLANE
                  : recorded_depth_policy == DepthPolicy::EVERY_FRAME);
          BindTemporalPresentGuides(&at_present, slot.temporal_output, bound_motion, bound_depth, bound_plane);
          using MotionSource = temporal_backend::MotionSourceDx12;
          const auto* bound_motion = twins[at(ResourceKey::kMotionVectors)];
          at_present.nr_motion_source = MotionSource::UNAVAILABLE;
          if (!at_present.temporal_motion_bound && present->temporal_native_motion && bound_motion != nullptr) {
            at_present.nr_motion_source = MotionSource::NATIVE;
            at_present.look_bridge_expanded_motion = bridge_source.look_bridge_expanded_motion;
            at_present.look_native_motion = present->temporal_native_current || !shared_policy_source;
          } else if (estimate_nr && bound_motion != nullptr && bound_motion == slot.temporal_output.motion) {
            at_present.nr_motion_source = (used_motion_source != MotionSource::UNAVAILABLE
                ? std::optional{used_motion_source} : std::nullopt);
          }
        }
        // The Bridge uses the ordinary signed runtime on its own legal native
        // lists. The XeFG service does not replace this provider.
        at_present.independent_resolution_pair = independent_present_pair;
#if defined(NR_NEXUS_DEV_CONTROL)
        const bool capture_inline_restore = present == nullptr && !plan.mixed
            && screenshot::internal::inline_restore_active.load(std::memory_order_acquire);
        completed = ProcessInline(slot.list, handle, &view, &touched,
                                  present != nullptr ? &at_present : nullptr,
                                  &bridge_recording,
                                  false, capture_inline_restore,
                                  present == nullptr ? &bridge_source : nullptr);
#else
        completed = ProcessInline(slot.list, handle, &view, &touched,
                                  present != nullptr ? &at_present : nullptr,
                                  &bridge_recording, false,
                                  present == nullptr ? &bridge_source : nullptr);
#endif
      }
      touched |= slot.temporal_output.source_sequence != 0;
      RecordInjectionCpu(started_ns);
      Transition(slot.list, nr_twin, nr_twin_state, D3D12_RESOURCE_STATE_COMMON);
      Transition(slot.list, set->motion12,
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                 D3D12_RESOURCE_STATE_COMMON);
      Transition(slot.list, set->depth12,
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                 D3D12_RESOURCE_STATE_COMMON);
      if (set->exposure12 != nullptr) {
        Transition(slot.list, set->exposure12,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                   D3D12_RESOURCE_STATE_COMMON);
      }
    }
    const bool closed = SUCCEEDED(slot.list->Close());
    if (!touched) return;
    if (!closed) {
      bridge_skew.fetch_add(1, std::memory_order_relaxed);
      if (plan.mixed) decline(NrDeclineReason::kBridgeDown, "the bridge command list could not be closed");
      return;
    }

    if (!submit_input()) return;
    stage_owned = false;
    // The value is consumed from here: whatever happens, the return fence
    // must reach it, or the next D3D11 wait never returns.
    const uint32_t timeouts_before = bridge_timeouts.load(std::memory_order_acquire);
    bool submitted = guide_issued || SUCCEEDED(bridge.queue->Wait(bridge.fence_in12, value));
    if (submitted && value == TestBridgeStallValue()) {
      Log(reshade::log::level::warning,
          "RENODX_NR_TEST_BRIDGE_STALL: submission " + std::to_string(value)
              + " waits for its own return fence, which only the watchdog"
                " can signal");
      submitted = SUCCEEDED(bridge.queue->Wait(bridge.fence_out12, value));
    }
    if (submitted) {
      bridge_waits.fetch_add(1, std::memory_order_relaxed);
      const auto submitted_recording = submission::ObserveRecording(slot.list);
      ID3D12CommandList* const lists[] = {slot.list};
      bridge.queue->ExecuteCommandLists(1, lists);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (bridge_recording.inline_restore_serial != 0) {
        screenshot::PreserveStageSubmissionProofs();
      }
#endif
      // The private list cannot replay; an observed Execute still owns its GPU uses.
      if (submitted_recording->submitted.load(std::memory_order_acquire)) {
        submission::DiscardOwnedRecording(slot.list, submission::RecordingOwner::kBridge);
      }
      issued = true;
      bridge_submits.fetch_add(1, std::memory_order_relaxed);
      submitted = SUCCEEDED(bridge.queue->Signal(bridge.fence_done12, value));
      if (submitted && slot.temporal != nullptr && slot.temporal->native != nullptr
          && slot.temporal_output.source_sequence != 0) {
        if (early_guides == nullptr && !independent_guides && guide_completion == nullptr) {
          commit_guides(bridge.fence_done12);
        }
        if (nr_amd_analysis != nullptr && present != nullptr && present->nr_color_write != nullptr
            && present->nr_color_write->motion_source == temporal_backend::MotionSourceDx12::AMD_ESTIMATED) {
          *nr_amd_analysis = amd_analysis;
        }
        if (present != nullptr && present->temporal_delivery != nullptr && slot.temporal_output.source_sequence != 0) {
          auto& published = *present->temporal_delivery;
          if (early_guides != nullptr) {
            published = *early_guides;
          } else {
            published = {};
            published.context = slot.temporal;
            published.guides = slot.temporal_output;
            published.native_depth = present->temporal_native_depth
                && (!recorded_depth_policy.has_value() || present->temporal_native_current);
            published.native_depth_inverted = present->temporal_native_depth_inverted;
            published.native_depth_convention_known = published.native_depth;
            published.native_depth_source = (published.native_depth ? present->temporal_native_depth_source : 0);
            published.reset = present->temporal_reset;
            published.nvof = nvof_outcome;
            published.nvof_settings = nvof_settings;
            published.motion_source = used_motion_source;
            published.amd_analysis = amd_analysis;
            published.fence = guide_completion;
            published.value = value;
            published.depth_policy = recorded_depth_policy;
          }
          published.nr_used_estimated_guides = (set->temporal_guide_sources & 12u) != 0;
        }
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (bridge_recording.inline_restore_serial != 0) {
      inline_restore_submission = value;
      inline_restore_submitted = submitted;
    }
#endif
    slot.value = value;
    set->last_value = value;
    bridge_submitted_value.store(value, std::memory_order_release);
    bridge_pending_delivery_value = value;
    if (measure_cpu) {
      cpu.submit_ns += SteadyNowNs() - cpu_start;
    }
    if (!submitted) {
      bridge.fence_out12->Signal(value);
      // ExecuteCommandLists may already have issued the work before a queue
      // Signal failed. Only the GPU may advance `done`: inventing completion
      // here lets retirement free surfaces that the failed submission reaches.
      bridge_skew.fetch_add(1, std::memory_order_relaxed);
      MarkBridgeLost("a Direct3D 12 queue operation failed");
      if (plan.mixed) decline(NrDeclineReason::kBridgeLost, "the D3D12 stage submission failed");
      return;
    }
    if (late_composed && (!completed || !PresentGroupResult(std::span{&bridge_recording, 1}, 1, true).complete)) {
      // Submit preparation normally, but it has no complete current image to
      // copy back. Its real done fence still owns all recorded resources.
      return;
    }
    const auto copy_to_output = [&] {
      if (present != nullptr && !pre) {
        if (auto* fallback = present->dx11_pre_effects;
            fallback != nullptr && fallback->Needed(present->temporal_delivery)) {
          // A real NR write would replace the only unedited scene color.
          const InjectedCommandScope injected;
          fallback->Capture();
        }
        // Present NR edits this base frame; it does not replace its media source.
        temporal_media::mf::CopyEditedColor(ctx, output, set->output11);
#if defined(NR_NEXUS_DEV_CONTROL)
        if ((present->temporal_fg_consumer || late_composed) && temporal_backend::xefg_stage_timing::Enabled()) {
          TraceLoggingWrite(temporal_backend::xefg_stage_timing::Provider(), "StandaloneXeFGNrCopy11", TraceLoggingLevel(5),
              TraceLoggingUInt64(present->temporal_source_generation, "Epoch"),
              TraceLoggingUInt64(present->temporal_source_sequence, "Sequence"),
              TraceLoggingUInt64(present->guide_serial, "SrCapture"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(bridge.fence_done12), "BridgeFence"),
              TraceLoggingUInt64(value, "BridgeValue"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(set->motion12), "TwinMotion"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(set->depth12), "TwinDepth"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output)), "ApplicationColor"),
              TraceLoggingBool(completed, "Completed"), TraceLoggingBool(bridge_recording.output_ready, "OutputReady"),
              TraceLoggingBool(bridge_recording.direct_hdr_commit, "DirectHdrCommit"),
              TraceLoggingUInt32(bridge_recording.model_pass_mask, "PassMask"));
        }
#endif
      } else {
        ctx->CopySubresourceRegion(output, 0, 0, 0, 0, set->output11, 0, nullptr);
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (bridge_recording.sr_marker_request != 0 && completed && bridge_recording.output_ready
          && bridge_recording.sr_marker_request == sr_output_marker.window.request_generation
          && sr_output_marker.application_color == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output))) {
        ++sr_output_marker.bridge_copies;
      }
#endif
    };
    if (present != nullptr && ordinary_access != nullptr && !pre && !strict_delivery) {
      if (measure_cpu) {
        cpu_start = SteadyNowNs();
      }
      bool removed = false;
      bool timed_out = false;
      using fg::xefg::OrdinaryPresentRecordResult;
      const auto record_result = fg::xefg::TryRecordOrdinaryPresentDelivery(*ordinary_access, [&] {
        removed = bridge_device_removed.load(std::memory_order_acquire)
            || bridge.fence_done12->GetCompletedValue() == UINT64_MAX;
        timed_out = bridge_timeouts.load(std::memory_order_acquire) != timeouts_before;
        if (removed || timed_out || FAILED(ctx->Wait(bridge.fence_done11, value))) return false;
        copy_to_output();
        return true;
      }, late_composed);
      if (record_result != OrdinaryPresentRecordResult::kRecorded) {
        ordinary_delivery_failed = true;
        if (record_result == OrdinaryPresentRecordResult::kOwnerRejected) {
          name(NrDeclineReason::kPresentPreFg);
        } else if (removed || timed_out) {
          ++bridge_completion_failures;
          if (removed) {
            MarkBridgeLost("the private device was removed before ordinary delivery");
          }
        } else {
          bridge_skew.fetch_add(1, std::memory_order_relaxed);
        }
        return;
      }
      bridge_waits11.fetch_add(1, std::memory_order_relaxed);
      // Only the unrecorded handoff is settled. The next immediate-context
      // input follows this Wait/Copy; ring and surface retirement still use done.
      bridge_pending_delivery_value = 0;
      screenshot::RecordNativeHdrReceiverCopy(ctx, output);
      delivered = true;
      if (measure_cpu) {
        cpu.return_ns += SteadyNowNs() - cpu_start;
      }
      return;
    }
    // Other stages retain CPU confirmation of GPU-only done before handoff.
    uint64_t completed_value = bridge.fence_done12->GetCompletedValue();
    DWORD wait_result = WAIT_OBJECT_0;
    if (strict_delivery || completed_value < value) {
      // The event wakes on completion or rescue. Strict delivery retains
      // its existing done deadline. The inputs are already flushed.
      const int64_t wait_start = SteadyNowNs();
      ++bridge_completion_waits;
      ResetEvent(bridge.completion_event);
      wait_result = WAIT_FAILED;
      if (SUCCEEDED(bridge.fence_done12->SetEventOnCompletion(value, bridge.completion_event))) {
        wait_result = WAIT_OBJECT_0;
        const uint64_t deadline = GetTickCount64() + 1000;
        // Recheck the value after every wake, including a late notification
        // for a preceding request that used this event.
        while (bridge.fence_done12->GetCompletedValue() < value
               && (strict_delivery || bridge_timeouts.load(std::memory_order_acquire) == timeouts_before)) {
          const uint64_t now = GetTickCount64();
          if (now >= deadline) {
            wait_result = WAIT_TIMEOUT;
            break;
          }
          wait_result = WaitForSingleObject(bridge.completion_event, static_cast<DWORD>(deadline - now));
          if (wait_result != WAIT_OBJECT_0) break;
        }
      }
      const int64_t waited_ns = SteadyNowNs() - wait_start;
      bridge_completion_wait_ns += waited_ns;
      if (measure_cpu) {
        cpu.completion_ns += waited_ns;
      }
      completed_value = bridge.fence_done12->GetCompletedValue();
    }
    if (completed_value == UINT64_MAX || completed_value < value || wait_result != WAIT_OBJECT_0
        || bridge_timeouts.load(std::memory_order_acquire) != timeouts_before) {
      ++bridge_completion_failures;
      ordinary_delivery_failed = !strict_delivery;
      if (completed_value == UINT64_MAX) {
        MarkBridgeLost("the private device was removed during stage delivery");
        if (strict_delivery) {
          decline(NrDeclineReason::kBridgeLost, "device removed before stage delivery");
        }
      } else if (strict_delivery) {
        decline(wait_result != WAIT_FAILED ? NrDeclineReason::kBridgeTimeout : NrDeclineReason::kBridgeDown,
                "the stage has no timely GPU completion proof; no result was handed to D3D11");
      }
      return;
    }
    bridge_pending_delivery_value = 0;
    if (trusted_sr) {
      const auto source = features.find(handle);
      const bool edits_recorded = bridge_recording.edit_refreshed || bridge_recording.edit_reused
          || (source != features.end() && std::ranges::any_of(source->second.slots, [&](const NrFeatureSlot& feature_slot) {
                return feature_slot.edit_reuse != nullptr
                    && feature_slot.edit_reuse->source_sequence == bridge_source.sr_sequence;
              }));
      if (edits_recorded) {
        if (!completed || !PresentGroupResult(std::span{&bridge_recording, 1}, 1, true).complete
            || evaluate_chain.configuration_generation != configuration_generation.load()) return;
      } else if (!bridge_recording.model_recorded) {
        // Preparation or a failed first model has no color to deliver. A
        // legacy stack that recorded a mature prefix keeps its normal handoff.
        return;
      }
    }
    if (strict_delivery) {
      if (adaptive_bridge) {
        // Close the recording lifetime only by actually discarding this owned
        // list after GPU-only done, including preparation-only recordings.
        if (FAILED(slot.allocator->Reset()) || FAILED(slot.list->Reset(slot.allocator, nullptr))) {
          MarkBridgeLost("the completed adaptive Bridge recording could not be discarded");
          return;
        }
        submission::OnCommandListReset(slot.list);
        if (FAILED(slot.list->Close())) {
          MarkBridgeLost("the discarded adaptive Bridge recording could not be closed");
          return;
        }
        slot.value = 0;
        PruneCompletedSubmissionUses();
        // The GPU has completed the private list. The timer can enter
        // adaptive history only after this call settles the D3D11 handoff.
        poll_adaptive_timers = true;
        if (const auto state = features.find(handle); state != features.end() && state->second.adaptive_cache != nullptr) {
          PollAdaptiveCache(state->second.adaptive_cache.get());
        }
      }
      if (!completed) return;
      if (evaluate_chain.configuration_generation != configuration_generation.load()) {
        CountNrDecline(NrDeclineReason::kStagePredecessorIncomplete);
        return;
      }
      if (independent_present_pair && !PresentResolutionPairAllowed(*present)) return;
      if (adaptive_bridge) {
        // Options and swapchain callbacks can revoke the selected route while
        // the private queue is executing. Reacquiring a different receipt
        // does not grant this recording permission to write the game's Output.
        output_framerate::OutputIdentity current_output;
        fg::xefg::BridgeOffEvidence current_off;
        const auto& receipt = bridge_recording.adaptive_delivery;
        if (!nr_adaptive_enabled.load()
            || !BridgeAdaptiveEligible(bridge_source, slot.list, bridge.device12, handle, plan, &current_output, &current_off)
            || current_output != selected_output || receipt.output != selected_output
            || receipt.source != handle || receipt.source_sequence != bridge_source.sr_sequence
            || receipt.source_generation != bridge_source.source_generation
            || receipt.configuration != evaluate_chain.configuration_generation
            || current_off.available != selected_off.available
            || current_off.context_identity != selected_off.context_identity || current_off.proxy != selected_off.proxy
            || current_off.epoch != selected_off.epoch || current_off.declaration != selected_off.declaration
            || current_off.source_link_generation != selected_off.source_link_generation
            || set->layout_generation != bridge_source.shared_layout || set->output12 != bridge_source.output_twin
            || !PresentGroupResult(std::span{&bridge_recording, 1}, 1, true).complete
            || (receipt.frame.enabled && (!receipt.complete || receipt.actual != receipt.frame.sizes))) return;
        if (current_off.available) {
          const auto sample = output_framerate::Read(current_output, SteadyNowNs());
          if (sample.available && !current_off.MatchesOutput(sample)) return;
        }
      }
    }
    if (measure_cpu) {
      cpu_start = SteadyNowNs();
    }
    if (FAILED(ctx->Wait(bridge.fence_done11, value))) {
      bridge_skew.fetch_add(1, std::memory_order_relaxed);
      if (plan.mixed) decline(NrDeclineReason::kBridgeDown, "the D3D11 return fence wait failed");
      return;
    }
    bridge_waits11.fetch_add(1, std::memory_order_relaxed);
    if (!pre) {
      // The private twin is complete; only its copy to the consumer's actual
      // color commits the ordinary write. An intervening revocation wins.
      if (ordinary_access != nullptr) {
        if (!fg::xefg::WithOrdinaryPresentCommit(*ordinary_access, copy_to_output, late_composed)) {
          ordinary_delivery_failed = true;
          name(NrDeclineReason::kPresentPreFg);
          return;
        }
      } else {
        copy_to_output();
      }
      screenshot::RecordNativeHdrReceiverCopy(ctx, output);
      delivered = true;
    } else if (swapped) {
      // The wait above orders the game's DLSS read of the twin after NR's
      // write; the game's own Color is never written.
      redirect->Point(parameters, NVSDK_NGX_Parameter_Color, set->color11);
      delivered = bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Color) == set->color11;
      if (!delivered) decline(NrDeclineReason::kBridgeDown, "the game's Color binding rejected the bridge twin");
    }
    if (measure_cpu) {
      cpu.return_ns += SteadyNowNs() - cpu_start;
    }
  });
  if (bridge_recording.look_delivery != nullptr) {
    bridge_recording.look_delivery->Resolve(delivered && completed
        && bridge_recording.output_ready && bridge_recording.group_complete);
  }
  if (delivered && completed && pre_look_delivery != nullptr) {
    *pre_look_delivery = std::move(render_look_delivery);
  }
  if (monitor_frame.device != nullptr) {
    const BridgeDeviceLock device_lock(context);
    RuntimeLock lock(runtime_mutex);
    if (auto source = features.find(handle); source != features.end()) {
      // Only the adapter knows whether done was followed by the D3D11 handoff.
      monitor_frame.delivery = (delivered ? bridge_recording.edit_monitor_delivery : EditReuseDelivery::NONE);
      monitor_frame.reason = bridge_recording.edit_monitor_reason;
      if (bridge_recording.edit_monitor_reset_epoch != 0) {
        monitor_frame.reset_epoch = bridge_recording.edit_monitor_reset_epoch;
      }
      if (!delivered && monitor_frame.reason == EditReuseBlock::NONE) {
        monitor_frame.reason = EditReuseBlock::ORDER;
      }
      monitor_frame.handed_off = delivered;
      PublishEditReuseMonitorFrame(&source->second, nullptr, std::move(monitor_frame));
    }
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  screenshot::SealInlineRestoreBridge(bridge_recording.inline_restore_serial,
      completed && bridge_recording.output_ready && bridge_recording.group_complete
          && bridge_recording.model_evaluate_mask == 1 && bridge_recording.model_pass_mask == 1
          && bridge_recording.model_reset_mask == 0,
      inline_restore_submission, inline_restore_submitted, delivered);
#endif
  if (!delivered && (ordinary_delivery_failed || independent_present_pair || adaptive_bridge || (!pre && present == nullptr))) {
    const BridgeDeviceLock device_lock(context);
    RuntimeLock lock(runtime_mutex);
    if (auto state = features.find(handle); state != features.end()) {
      for (auto& slot : state->second.slots) {
        if (ordered_sr != nullptr && state->second.source_generation == ordered_sr->generation
            && slot.edit_reuse != nullptr && slot.edit_reuse->source_sequence == ordered_sr->sequence) {
          slot.edit_reuse->valid = false;
        }
        slot.pending_reset = true;
        slot.pending_reset_reasons |= kResetRecovery;
        slot.look_history.state.Invalidate();
      }
    }
  }
  if (!named) CountNrDecline(NrDeclineReason::kBridgeDown);
  if (plan.mixed) {
    // Zero-strength Render is a valid no-op. Any recorded stage instead
    // requires successful submission and handoff, including partial chains.
    const bool valid_delivery = completed && (!touched || delivered);
    if (pre) evaluate_chain.render_complete = valid_delivery;
    if (!valid_delivery) {
      const BridgeDeviceLock device_lock(context);
      RuntimeLock lock(runtime_mutex);
      mixed_stage_terminal.injected = false;
      if (auto state = features.find(handle); state != features.end()) {
        for (auto* session : {&state->second, state->second.render_session.get()}) {
          if (session == nullptr) continue;
          for (auto& slot : session->slots) {
            slot.pending_reset = true;
            slot.look_history.state.Invalidate();
          }
        }
      }
    }
  }
  return delivered;
}

// ---------------------------------------------------------------------------
// The D3D11 NGX detours
// ---------------------------------------------------------------------------

inline std::atomic_bool ngx11_slot_noncore[kMaxNgxSlots] = {};

// The body both evaluate exports share.  `real` forwards the call with its
// own callback type.
template <typename Real>
inline NVSDK_NGX_Result Ngx11Evaluate(int slot, const char* entry,
                                      ID3D11DeviceContext* context,
                                      const NVSDK_NGX_Handle* handle,
                                      const NVSDK_NGX_Parameter* parameters,
                                      Real&& real) {
  CallbackScope callback_scope;
  const NgxNesting nesting(&ngx11_call_depth);
  if (!callback_scope || !nesting.outermost || InsideDirectCall()) return real();
  // A-1: the bridge calls GetType on the context and unwraps it.
  if (!NgxFirstArgumentUsable(context, entry, slot, kD3D11ContextVtableBytes,
                              ngx11_slot_noncore)) {
    const EvaluateInFlightScope in_flight(true);
    ++intercepted_evaluations;
    CountNrDecline(NrDeclineReason::kImplausibleArgument);
    return real();
  }
  BridgeSrAttempt sr_attempt;
  bool captured_guides = false;
  std::optional<BridgeDeviceLock> sr_section;
  // Preserve device section -> NGX turn. In the ready Upscaled route the
  // same section also prevents a later SR from overwriting our inputs.
  const auto call_real = [&](bool keep_section = false) {
    if (!sr_section.has_value()) sr_section.emplace(context);
    bool ordered_sr = false;
    bool observe_camera = false;
    if (handle != nullptr && parameters != nullptr && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      IUnknown* const identity = renodx::utils::directx::NativeIdentity(device.Get());
      RuntimeLock lock(runtime_mutex);
      if (const auto source = features.find(handle);
          identity != nullptr && source != features.end() && EditReuseSourceConfirmed(handle, source->second)
          && source->second.source_device11_identity.Get() == identity) {
        // Match the D3D12 source clock: count outer SR attempts, but lend
        // the sequence to NR only after success. A failure leaves a gap.
        if (sr_attempt.sequence == 0 || sr_attempt.generation != source->second.source_generation
            || sr_attempt.sequence != source->second.sr_sequence) {
          sr_attempt = {.generation = source->second.source_generation, .sequence = ++source->second.sr_sequence};
        }
        ordered_sr = keep_section && source->second.source_feature == kFeatureDlss;
        observe_camera = source->second.source_feature == kFeatureDlss
            && sr_section->OwnsSection() && streamline_output_context.camera != nullptr;
      }
    }
    auto sr_observation = BeginStandaloneSrObservation(sr_attempt.sequence != 0);
    const NVSDK_NGX_Result result = real();
    sr_observation.Finish(result);
    ObserveGameSrEvaluation(handle, parameters, result);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (NVSDK_NGX_SUCCEED(result) && sr_attempt.sequence != 0 && sr_section->OwnsSection()) {
      RuntimeLock lock(runtime_mutex);
      if (sr_output_marker.window.enabled) {
        const auto source = features.find(handle);
        if (source != features.end() && source->second.source_generation == sr_attempt.generation
            && source->second.sr_sequence == sr_attempt.sequence) {
          GuardHook([&] { sr_output_marker.Observe11(context, handle, parameters, source->second); });
        }
      }
    }
#endif
    if (sr_observation.returned_ns != 0) {
      RuntimeLock lock(runtime_mutex);
      const auto source = features.find(handle);
      if (source != features.end() && source->second.source_generation == sr_attempt.generation
          && source->second.sr_sequence == sr_attempt.sequence) {
        const auto* device = source->second.source_device11_identity.Get();
        const auto* color = renodx::utils::directx::NativeIdentity(
            bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Output));
        bool ambiguous = false;
        const auto owner = output_framerate::FindPresentOwner(reinterpret_cast<uintptr_t>(device),
                                                             reinterpret_cast<uintptr_t>(color), &ambiguous);
        if (!ambiguous) ObserveStandaloneSrActivity(sr_observation, device, owner, true);
      }
    }
    if (NVSDK_NGX_SUCCEED(result) && (ordered_sr || observe_camera)) {
      sr_attempt.output = bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Output);
      sr_attempt.motion = bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_MotionVectors);
      sr_attempt.depth = bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Depth);
      sr_attempt.exposure = bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_ExposureTexture);
    }
    const bool independent_only = NVSDK_NGX_SUCCEED(result) && sr_attempt.sequence != 0
        && sr_section->OwnsSection() && EffectiveIndependentFgEnabled() && !PresentHookServes(false);
    if (NVSDK_NGX_SUCCEED(result) && observe_camera) {
      auto& source = streamline_output_context;
      if (std::exchange(source.camera_source_observed, true)) {
        source.camera.reset();
      } else if (sr_attempt.output != nullptr && sr_attempt.motion != nullptr) {
        sr_attempt.camera = source.camera;
        RuntimeLock lock(runtime_mutex);
        GuardHook([&] { captured_guides = CapturePresentGuides11(context, handle, parameters, sr_attempt, true, independent_only); });
        source.camera_source_dx11 = captured_guides;
      }
    }
    if (independent_only && !captured_guides) {
      // Render and Upscaled do not lend guides to Present NR. Freeze the
      // successful SR inputs while this immediate-context turn still owns them.
      RuntimeLock lock(runtime_mutex);
      GuardHook([&] { captured_guides = CapturePresentGuides11(context, handle, parameters, sr_attempt, false, true); });
    }
    if (NVSDK_NGX_FAILED(result) && ordered_sr && sr_attempt.sequence != 0
        && edit_reuse_enabled.load() && monitor_requested.load()) {
      RuntimeLock lock(runtime_mutex);
      if (auto source = features.find(handle); source != features.end()
          && source->second.source_generation == sr_attempt.generation
          && source->second.sr_sequence == sr_attempt.sequence) {
        auto observed = ObserveEditReuseMonitorFrame(source->second, source->second.source_device11_identity.Get(),
            stage_plan::Stage::UPSCALED, source->second.declared_output_width, source->second.declared_output_height);
        observed.reason = EditReuseBlock::SR_FAILED;
        PublishEditReuseMonitorFrame(&source->second, nullptr, std::move(observed));
      }
    }
    if (!ordered_sr || !sr_section->OwnsSection() || sr_attempt.sequence == 0 || NVSDK_NGX_FAILED(result)) {
      sr_section.reset();
    }
    return result;
  };
  const EvaluateChainScope chain_scope;
  const SourceStageScope source_scope(handle, true);
  const screenshot::EvaluationScope capture_scope;
  // Counted in `seen` from here until this evaluate names its terminal.
  const EvaluateInFlightScope in_flight(true);
  ++intercepted_evaluations;
  NgxLifecycleTick();
  if (!logged_first_evaluate.exchange(true)) {
    Log(reshade::log::level::info,
        "first NGX evaluate intercepted (D3D11 export, slot="
            + std::to_string(slot) + ")");
  }
  // The loader prime maps the signed runtime, so it waits until NR has a
  // frame to run: an NR-off D3D11 session maps nothing (row 23; the
  // e2e11_native control asserts it).  Outside the runtime lock, as the
  // prime requires.
  stage_plan::Plan plan;
  bool has_adaptive_session = false;
  {
    RuntimeLock lock(runtime_mutex);
    plan = EvaluationStagePlan(handle);
    if (const auto source = features.find(handle); source != features.end()) {
      has_adaptive_session = source->second.adaptive_session != nullptr;
    }
  }
  if (plan.valid && plan.At(stage_plan::Stage::RENDER).count != 0
      && enabled.load() && !NrYieldsToForeign()
      && handle != nullptr && parameters != nullptr) {
    // Before upscaling: the bridge names this evaluate's terminal, and the
    // game's evaluate reads NR's result through the redirected Color key
    // until `redirect` goes out of scope - after real() returned.  A game
    // evaluate that fails after it is not counted a second time.
    PrimeNgxLoaderSymbols(nullptr);  // D3D11 route: no D3D12 device to derive identity from
    bridge::ScopedD3D11Redirect redirect;
    const auto group = plan.At(stage_plan::Stage::RENDER);
    bool look_wanted = false;
    for (uint32_t pass = group.begin; pass < group.begin + group.count; ++pass) {
      look_wanted |= LookSettingsSnapshot(false, false, pass).accumulation != look::AccumulationMode::OFF;
    }
    if (look_wanted && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      sr_section.emplace(context);
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      context->GetDevice(&device);
      RuntimeLock lock(runtime_mutex);
      if (const auto source = features.find(handle);
          sr_section->OwnsSection() && source != features.end() && EditReuseSourceConfirmed(handle, source->second)
          && source->second.source_device11_identity.Get() == renodx::utils::directx::NativeIdentity(device.Get())) {
        sr_attempt = {.generation = source->second.source_generation, .sequence = ++source->second.sr_sequence};
      }
    }
    const auto recorded_source = sr_attempt;
    const auto* original = bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Color);
    std::shared_ptr<look::ColorDelivery> look_delivery;
    RunBridge(context, handle, parameters, &redirect, nullptr, nullptr, nullptr, nullptr, &recorded_source, &look_delivery);
    const NVSDK_NGX_Result result = call_real();
    redirect.Restore();
    if (look_delivery != nullptr) {
      look_delivery->Resolve(NVSDK_NGX_SUCCEED(result) && recorded_source.sequence == sr_attempt.sequence
          && recorded_source.generation == sr_attempt.generation
          && bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Color) == original);
    }
    if (!plan.mixed) return result;
    if (NVSDK_NGX_FAILED(result) || !evaluate_chain.render_complete
        || evaluate_chain.configuration_generation != configuration_generation.load()) {
      RuntimeLock lock(runtime_mutex);
      mixed_stage_terminal.injected = false;
      CountNrDecline(NVSDK_NGX_FAILED(result) ? NrDeclineReason::kGameEvaluateFailed
                                            : NrDeclineReason::kStagePredecessorIncomplete);
      if (auto state = features.find(handle); state != features.end()) {
        for (auto* session : {&state->second, state->second.render_session.get()}) {
          if (session == nullptr) continue;
          for (auto& slot : session->slots) {
            slot.pending_reset = true;
            slot.look_history.state.Invalidate();
          }
        }
      }
      return result;
    }
    PrimeNgxLoaderSymbols(nullptr);
    RunBridge(context, handle, parameters, nullptr);
    return result;
  }
  bool look_wanted = false;
  for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
    look_wanted |= LookSettingsSnapshot(true, false, pass).accumulation != look::AccumulationMode::OFF;
  }
  // Spatial sampling also needs the current SR color and guides to stay owned through the Bridge copies.
  const bool ordered_upscaled = plan.valid && !plan.mixed && plan.At(stage_plan::Stage::UPSCALED).count == plan.pass_count
      && enabled.load()
      && (edit_reuse_enabled.load() || nr_adaptive_enabled.load() || has_adaptive_session || look_wanted
          || nr_foveated_enabled.load(std::memory_order_relaxed))
      && bridge_state.load(std::memory_order_acquire) == BridgeState::kUp && NgxLoaderView().nr_ready;
  const NVSDK_NGX_Result result = call_real(ordered_upscaled);
  if (NVSDK_NGX_FAILED(result)) {
    CountNrDecline(NrDeclineReason::kGameEvaluateFailed);
    return result;
  }
  if (!enabled.load()) {
    if (!captured_guides && (EffectiveNativeDlaaEnabled()
        || EffectiveIndependentFgEnabled())
        && sr_attempt.sequence != 0) {
      const BridgeDeviceLock device_lock(context);
      if (device_lock.OwnsSection()) {
        RuntimeLock lock(runtime_mutex);
        GuardHook([&] { CapturePresentGuides11(context, handle, parameters, sr_attempt); });
      }
    }
    CountNrDecline(NrDeclineReason::kNrDisabledEvaluation);
    return result;
  }
  if (handle == nullptr || parameters == nullptr) {
    CountNrDecline(NrDeclineReason::kMalformedEvaluate);
    return result;
  }
  // Both insertion modes: the pre-upscale branch above did not run.
  if (NrYieldsToForeign()) {
    CountNrDecline(NrDeclineReason::kForeignNr);
    return result;
  }
  if (!StagePlanAdmitted(plan)) return result;
  // The Present hook point: this evaluate lends NR its guides and NR runs at
  // the present (present_path.hpp).  When the present path cannot serve
  // (starved presents, an unusable swapchain) the bridge below runs the
  // Upscaled hook point.
  if (PresentHookServes()) {
    const BridgeDeviceLock device_lock(context);
    RuntimeLock lock(runtime_mutex);
    if (!RegisteredDlssEvaluate(handle)) {
      CountNrDecline(NrDeclineReason::kNgxNotDlssEvaluation);
      return result;
    }
    if (PresentTakesEvaluate()) {
      ngx11_dlss_evaluate_seen.store(true, std::memory_order_relaxed);
      if (!captured_guides) {
        GuardHook([&] {
          if (device_lock.OwnsSection() && sr_attempt.sequence != 0) {
            CapturePresentGuides11(context, handle, parameters, sr_attempt);
          } else {
            CapturePresentGuides11(context, handle, parameters);
          }
        });
      }
      CountNrDecline(NrDeclineReason::kPresentHook);
      return result;
    }
  }
  if (sr_section.has_value()) {
    RunBridge(context, handle, parameters, nullptr, nullptr, &sr_attempt);
  } else {
    PrimeNgxLoaderSymbols(nullptr);  // D3D11 route has no D3D12 device identity
    RunBridge(context, handle, parameters, nullptr);
  }
  return result;
}

using Ngx11CreateFn = decltype(&NVSDK_NGX_D3D11_CreateFeature);
using Ngx11EvaluateFn = decltype(&NVSDK_NGX_D3D11_EvaluateFeature);
using Ngx11EvaluateCFn = decltype(&NVSDK_NGX_D3D11_EvaluateFeature_C);
using Ngx11ReleaseFn = decltype(&NVSDK_NGX_D3D11_ReleaseFeature);

template <int Slot>
inline NVSDK_NGX_Result NVSDK_CONV HookedCreateFeature11Slot(
    ID3D11DeviceContext* context,
    NVSDK_NGX_Feature feature,
    NVSDK_NGX_Parameter* parameters,
    NVSDK_NGX_Handle** output_handle) {
  ngx11_entry_create[Slot].fetch_add(1, std::memory_order_relaxed);
  // Every pass-through takes its NGX turn (ngx_serial.hpp).
  const auto real =
      ngx_serial::Serialized(reinterpret_cast<Ngx11CreateFn>(ngx11_slot_real[Slot].create));
  CallbackScope callback_scope;
  const NgxNesting nesting(&ngx11_call_depth);
  if (!callback_scope || !nesting.outermost || InsideDirectCall()) {
    return real(context, feature, parameters, output_handle);
  }
  if (!NgxFirstArgumentUsable(context, "create (D3D11)", Slot,
                             kD3D11ContextVtableBytes, ngx11_slot_noncore)) {
    return real(context, feature, parameters, output_handle);
  }
  ++intercepted_creates;
  const uint32_t id_bit = static_cast<uint32_t>(feature) < 32
      ? (1u << static_cast<uint32_t>(feature))
      : 0;
  if (id_bit != 0 && (logged_create11_ids.fetch_or(id_bit) & id_bit) == 0) {
    Log(reshade::log::level::info,
        "NGX feature create intercepted (D3D11 export): feature="
            + std::to_string(static_cast<int>(feature)) + " ("
            + SourceFeatureName(feature) + "), slot=" + std::to_string(Slot));
  }
  sr::Binding sr_binding;
  const NVSDK_NGX_Result result = [&] {
    const BridgeDeviceLock device_lock(context);
    const ngx_serial::Call ngx_turn;
    const auto result = sr::CallCreate(sr::Api::DX11, feature, parameters, output_handle, &sr_binding,
                                      [&] { return real(context, feature, parameters, output_handle); }, ngx11_slot_module[Slot]);
    ConfirmNativeSrRuntime(sr_binding, ngx11_slot_module[Slot], !ngx11_slot_noncore[Slot].load(std::memory_order_relaxed));
    return result;
  }();
  if (id_bit != 0
      && (logged_create11_result_ids.fetch_or(id_bit) & id_bit) == 0) {
    std::ostringstream result_text;
    result_text << "NGX feature create returned (D3D11 export): feature="
                << static_cast<int>(feature) << " ("
                << SourceFeatureName(feature) << "), result="
                << static_cast<int>(result)
                << (NVSDK_NGX_FAILED(result) ? " (failed)" : " (success)");
    if (NVSDK_NGX_FAILED(result)) result_text << GameCreateFailureNote(result);
    Log(NVSDK_NGX_FAILED(result) ? reshade::log::level::warning
                                 : reshade::log::level::info,
        result_text.str());
  }
  if (NVSDK_NGX_FAILED(result) || output_handle == nullptr
      || *output_handle == nullptr || parameters == nullptr) {
    return result;
  }
  // The create block holds D3D11 pointers; the pipeline reads it through a
  // view with no resources at all.
  const bridge::ParameterView view(parameters, nullptr);
  Microsoft::WRL::ComPtr<ID3D11Device> device11;
  context->GetDevice(&device11);
  Microsoft::WRL::ComPtr<IUnknown> device11_identity = renodx::utils::directx::NativeIdentity(device11.Get());
#if defined(NR_NEXUS_DEV_CONTROL)
  dx11_lifetime::Record("create-ok", *output_handle, device11_identity.Get(), static_cast<uint64_t>(feature), _ReturnAddress());
#endif
  RuntimeLock lock(runtime_mutex);
  RegisterCreatedFeatureLocked(*output_handle, feature, &view, device11_identity.Get(), sr_binding);
  if (feature == kFeatureDlss || feature == kFeatureDlssd) {
    temporal_backend::standalone_camera_source::observer.BeginDx11MatrixObservation(
        reinterpret_cast<uintptr_t>(device11_identity.Get()));
  }
  return result;
}

template <int Slot>
inline NVSDK_NGX_Result NVSDK_CONV HookedEvaluateFeature11Slot(
    ID3D11DeviceContext* context,
    const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters,
    PFN_NVSDK_NGX_ProgressCallback callback) {
  ngx11_entry_evaluate[Slot].fetch_add(1, std::memory_order_relaxed);
  const auto real = ngx_serial::Serialized(
      reinterpret_cast<Ngx11EvaluateFn>(ngx11_slot_real[Slot].evaluate));
  return Ngx11Evaluate(Slot, "evaluate (D3D11)", context, handle, parameters,
                       [&] { return real(context, handle, parameters, callback); });
}

template <int Slot>
inline NVSDK_NGX_Result NVSDK_CONV HookedEvaluateFeature11CSlot(
    ID3D11DeviceContext* context,
    const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters,
    PFN_NVSDK_NGX_ProgressCallback_C callback) {
  ngx11_entry_evaluate_c[Slot].fetch_add(1, std::memory_order_relaxed);
  const auto real = ngx_serial::Serialized(
      reinterpret_cast<Ngx11EvaluateCFn>(ngx11_slot_real[Slot].evaluate_c));
  return Ngx11Evaluate(Slot, "evaluate_c (D3D11)", context, handle, parameters,
                       [&] { return real(context, handle, parameters, callback); });
}

template <int Slot>
inline NVSDK_NGX_Result NVSDK_CONV HookedReleaseFeature11Slot(
    NVSDK_NGX_Handle* handle) {
  ngx11_entry_release[Slot].fetch_add(1, std::memory_order_relaxed);
#if defined(NR_NEXUS_DEV_CONTROL)
  dx11_lifetime::Record("release-enter", handle, nullptr, Slot, _ReturnAddress());
#endif
  const auto real = ngx_serial::Serialized(
      reinterpret_cast<Ngx11ReleaseFn>(ngx11_slot_real[Slot].release));
  CallbackScope callback_scope;
  const NgxNesting nesting(&ngx11_call_depth);
  std::optional<BridgeDeviceLock> device_lock;
  if (callback_scope && nesting.outermost && !InsideDirectCall()) {
    // Retire, never free: the stream's last bridged submission may still be
    // on the GPU (the done fence decides).  The set's D3D11 twins are
    // released here, so the device section comes first (BridgeDeviceLock).
    device_lock.emplace();
    RuntimeLock lock(runtime_mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (const auto found = create_contracts.find(handle); found != create_contracts.end()) {
      dx11_lifetime::Record("forget-source", handle, found->second.source_device11_identity.Get(), found->second.source_generation);
    }
#endif
    ForgetSourceHandleLocked(handle);
    RetireBridgeSetLocked(handle);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto result = real(handle);
  dx11_lifetime::Record("release-return", handle, nullptr, static_cast<uint32_t>(result));
  return result;
#else
  return real(handle);
#endif
}

inline Ngx11CreateFn const kNgx11CreateWrappers[kMaxNgxSlots] = {
    HookedCreateFeature11Slot<0>, HookedCreateFeature11Slot<1>,
    HookedCreateFeature11Slot<2>, HookedCreateFeature11Slot<3>,
    HookedCreateFeature11Slot<4>, HookedCreateFeature11Slot<5>,
    HookedCreateFeature11Slot<6>, HookedCreateFeature11Slot<7>,
};
inline Ngx11EvaluateFn const kNgx11EvaluateWrappers[kMaxNgxSlots] = {
    HookedEvaluateFeature11Slot<0>, HookedEvaluateFeature11Slot<1>,
    HookedEvaluateFeature11Slot<2>, HookedEvaluateFeature11Slot<3>,
    HookedEvaluateFeature11Slot<4>, HookedEvaluateFeature11Slot<5>,
    HookedEvaluateFeature11Slot<6>, HookedEvaluateFeature11Slot<7>,
};
inline Ngx11EvaluateCFn const kNgx11EvalCWrappers[kMaxNgxSlots] = {
    HookedEvaluateFeature11CSlot<0>, HookedEvaluateFeature11CSlot<1>,
    HookedEvaluateFeature11CSlot<2>, HookedEvaluateFeature11CSlot<3>,
    HookedEvaluateFeature11CSlot<4>, HookedEvaluateFeature11CSlot<5>,
    HookedEvaluateFeature11CSlot<6>, HookedEvaluateFeature11CSlot<7>,
};
inline Ngx11ReleaseFn const kNgx11ReleaseWrappers[kMaxNgxSlots] = {
    HookedReleaseFeature11Slot<0>, HookedReleaseFeature11Slot<1>,
    HookedReleaseFeature11Slot<2>, HookedReleaseFeature11Slot<3>,
    HookedReleaseFeature11Slot<4>, HookedReleaseFeature11Slot<5>,
    HookedReleaseFeature11Slot<6>, HookedReleaseFeature11Slot<7>,
};

inline NgxSlotHooks MakeNgx11HookItems(int slot) {
  return {{
      {"NVSDK_NGX_D3D11_CreateFeature",
       reinterpret_cast<void**>(&ngx11_slot_real[slot].create),
       reinterpret_cast<void*>(kNgx11CreateWrappers[slot]),
       &ngx11_slot_guard[slot].records[0]},
      {"NVSDK_NGX_D3D11_EvaluateFeature",
       reinterpret_cast<void**>(&ngx11_slot_real[slot].evaluate),
       reinterpret_cast<void*>(kNgx11EvaluateWrappers[slot]),
       &ngx11_slot_guard[slot].records[1]},
      {"NVSDK_NGX_D3D11_EvaluateFeature_C",
       reinterpret_cast<void**>(&ngx11_slot_real[slot].evaluate_c),
       reinterpret_cast<void*>(kNgx11EvalCWrappers[slot]),
       &ngx11_slot_guard[slot].records[2]},
      {"NVSDK_NGX_D3D11_ReleaseFeature",
       reinterpret_cast<void**>(&ngx11_slot_real[slot].release),
       reinterpret_cast<void*>(kNgx11ReleaseWrappers[slot]),
       &ngx11_slot_guard[slot].records[3]},
  }};
}

inline const NgxSlotFamily kNgx11Slots = {
    "D3D11",          ngx11_slot_used,        ngx11_slot_module, ngx11_slot_noncore,
    ngx11_slot_guard, &ngx11_refused_modules, MakeNgx11HookItems};

// Caller holds runtime_mutex (InstallHooks' phase 2).  Same retry schedule
// and log budget as TryHookNgxModule, same slot logic (NgxSlotFamily).
inline bool TryHookNgx11Module(HMODULE module, const std::wstring& module_path) {
  if (module == nullptr) return false;
  const auto absent = ngx11_absent_modules.find(module);
  if (absent != ngx11_absent_modules.end()
      && absent->second == detour_guard::ImageIdentity(module)) {
    return false;
  }
  int slot = -1;
  if (!FindNgxSlot(kNgx11Slots, module, &slot)) return false;
  if (slot < 0) {
    NoteNgxSlotsFull(kNgx11Slots, module, module_path);
    return false;
  }
  if (GetProcAddress(module, "NVSDK_NGX_D3D11_EvaluateFeature") == nullptr
      && GetProcAddress(module, "NVSDK_NGX_D3D11_EvaluateFeature_C") == nullptr) {
    ngx11_absent_modules[module] = detour_guard::ImageIdentity(module);
    return false;
  }
  const auto backing_off = ngx11_failed_modules.find(module);
  const bool retrying = backing_off != ngx11_failed_modules.end();
  if (retrying && present_generation < backing_off->second.next_attempt_present) {
    return false;
  }
  if (AttachNgxSlot(kNgx11Slots, slot, module, module_path) == 0) {
    NgxHookRetry& retry = ngx11_failed_modules[module];
    bool announce = false;
    const uint64_t delay = NoteHookInstallFailure(
        retry.attempts, retry.next_attempt_present, announce);
    if (announce) {
      std::ostringstream failure;
      failure << "detouring the NGX D3D11 exports FAILED for "
              << NarrowPath(module_path.c_str())
              << "; its D3D11 evaluates pass through without NR. Attempt "
              << retry.attempts << ", retrying in " << delay << " presents"
              << (delay == kNgxRetryCeilingPresents ? " and hourly after that"
                                                    : "");
      Log(reshade::log::level::warning, failure.str());
    }
    return false;
  }
  if (retrying) {
    Log(reshade::log::level::warning,
        "detouring the NGX D3D11 exports RECOVERED for "
            + NarrowPath(module_path.c_str()) + " after "
            + std::to_string(backing_off->second.attempts)
            + " failed attempt(s)");
    ngx11_failed_modules.erase(module);
  }
  ngx11_slot_used[slot] = true;
  ngx11_slot_module[slot] = module;
  std::wstring lower = module_path;
  for (wchar_t& c : lower) c = static_cast<wchar_t>(towlower(c));
  ngx11_slot_noncore[slot].store(!IsCoreNgxModulePath(lower),
                                 std::memory_order_relaxed);
  ngx11_ever_hooked.store(true, std::memory_order_relaxed);
  Log(reshade::log::level::info,
      "detoured NGX D3D11 module copy [" + std::to_string(slot) + "] "
          + NarrowPath(module_path.c_str()));
  return true;
}

// UnhookInstalledDetours' D3D11 half.  Fully re-armable.
inline void UnhookNgx11Detours() {
#if defined(NR_NEXUS_DEV_CONTROL)
  if (ngx11_any_hooked.load(std::memory_order_relaxed)) dx11_lifetime::Record("unhook-ngx11");
#endif
  for (int s = 0; s < kMaxNgxSlots; ++s) {
    if (ngx11_slot_used[s]) ReleaseNgxSlot(kNgx11Slots, s);
  }
  ngx11_failed_modules.clear();
  ngx11_absent_modules.clear();
  ngx11_refused_modules.clear();
  ngx11_any_hooked.store(false, std::memory_order_relaxed);
}

// The telemetry groups, stated only in a session whose D3D11 NGX exports
// were ever detoured or whose bridge ever came up (the Present hook point
// brings it up in a game without DLSS), so every other session's line stays
// byte-identical.  Caller holds runtime_mutex (EmitTelemetry).
inline std::string BridgeTelemetry() {
  if (!ngx11_ever_hooked.load(std::memory_order_relaxed)
      && !bridge_ever_live.load(std::memory_order_relaxed)) {
    return {};
  }
  int copies = 0;
  uint64_t create = 0;
  uint64_t evaluate = 0;
  uint64_t evaluate_c = 0;
  uint64_t release = 0;
  for (int s = 0; s < kMaxNgxSlots; ++s) {
    if (ngx11_slot_used[s]) ++copies;
    create += ngx11_entry_create[s].load(std::memory_order_relaxed);
    evaluate += ngx11_entry_evaluate[s].load(std::memory_order_relaxed);
    evaluate_c += ngx11_entry_evaluate_c[s].load(std::memory_order_relaxed);
    release += ngx11_entry_release[s].load(std::memory_order_relaxed);
  }
  uint64_t bytes = 0;
  size_t live_sets = 0;
  for (const auto& [handle, sets] : bridge_sets) {
    for (const auto& set : sets) {
      bytes += set.bytes;
      if (set.descs[0].Width != 0) ++live_sets;
    }
  }
  size_t retired = 0;
  for (const BridgeRetired& entry : bridge_retired) retired += entry.resources.size();
  const auto declines = [](NrDeclineReason reason) {
    return nr_decline_counts[static_cast<size_t>(reason)].load(
        std::memory_order_relaxed);
  };
  std::ostringstream out;
  out << " ngx11[copies=" << copies
      << " entered=" << (create + evaluate + evaluate_c + release)
      << " create=" << create << " eval=" << evaluate << " evalc=" << evaluate_c
      << " release=" << release
      << " deferred=" << declines(NrDeclineReason::kD3D11Deferred)
      << " absent=" << ngx11_absent_modules.size() << "]"
      << " bridge[wait=" << bridge_waits.load(std::memory_order_relaxed)
      << " signal=" << bridge_signals.load(std::memory_order_relaxed)
      << " submit=" << bridge_submits.load(std::memory_order_relaxed)
      << " timeouts=" << bridge_timeouts.load(std::memory_order_relaxed)
      << " skew=" << bridge_skew.load(std::memory_order_relaxed)
      << " wait11=" << bridge_waits11.load(std::memory_order_relaxed)
      << " state=" << BridgeStateName(bridge_state.load(std::memory_order_relaxed))
      << " busy=" << declines(NrDeclineReason::kBridgeBusy)
      << " sets=" << bridge_sets_built
      << " completion_waits=" << bridge_completion_waits
      << " completion_wait_ms=" << bridge_completion_wait_ns / 1'000'000.0
      << " completion_failures=" << bridge_completion_failures
      << " shared_mib=" << ((bytes + (1u << 20) - 1) >> 20) << " mode=copy]"
      << " surfaces[live=" << live_sets << " retired=" << retired << "]";
  for (size_t stage = 0; stage < bridge_cpu_timing.size(); ++stage) {
    const auto& cpu = bridge_cpu_timing[stage];
    if (cpu.samples == 0) continue;
    out << " bridge_cpu[" << (stage == 0 ? "Upscaled" : "Render")
        << " samples=" << cpu.samples << " input_ms=" << cpu.input_ns / 1'000'000.0
        << " submit_ms=" << cpu.submit_ns / 1'000'000.0
        << " completion_ms=" << cpu.completion_ns / 1'000'000.0
        << " return_ms=" << cpu.return_ns / 1'000'000.0 << ']';
  }
  return out.str();
}
