/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// The Present hook point (NRHookPoint=2, rc11).
//
// Included by dlssnr.hpp INSIDE namespace internal, just after
// d3d11_bridge.hpp, so it sees the whole D3D12 pipeline it drives.  It is not
// a standalone header and must never be included anywhere else.
//
// Why.  The Upscaled hook point enhances the game's DLSS output before the
// game's own post-processing, tone map and UI; field users compared it with
// a mod that runs NR on the swapchain and asked for that look.  Here NR runs
// on the back buffer at ReShade's present event: after the game has drawn
// everything, before ReShade's effects and overlay (dxgi_swapchain.cpp
// on_present invokes the `present` add-on event, then present_effect_runtime,
// then flushes the immediate command list; the queue's lock is held
// throughout).
//
// What runs, per present:
//
//   1. the back buffer's encoding comes from the swapchain's colour space
//      (NRPresentEncoding overrides it): sRGB is SDR (the legacy codec, as a
//      DLSS output in an 8/10-bit format), scRGB is linear with 80 nits = 1.0,
//      HDR10 is PQ with BT.2020 primaries (the v6 linearize converts to
//      BT.709 and the commit converts back, shader Encoding 4).  HLG or an
//      unknown space is not served: the present declines present_format and
//      the DLSS evaluates run the Upscaled hook point instead;
//   2. the guides are the game's DLSS motion vectors and depth, COPIED at its
//      evaluate (CapturePresentGuides, on the game's list, into addon-owned
//      clones) because by the present the game may have reused them.  A
//      capture carries a generation stamp (serial), its present clock, its
//      contract, and a tracker marker; the present takes the newest capture
//      whose recording was submitted and whose copies it can order itself
//      after without deadlocking (the tracker's exact (fence, value) proofs,
//      submission::UseSubmissionTokens): a proof on the present queue's own
//      fence becomes a queue Wait, a proof on another queue's fence must
//      already be complete (see "Cross-queue captures" below).
//      NRPresentGuides=Never, or Optional
//      when no capture matches (no DLSS, a stale or differently shaped one),
//      uses neutral guides instead: zero motion and depth 0 with
//      DepthInverted - the whole frame static and at infinity;
//   3. the after path itself - ProcessInline, the codec, the look stage, the
//      working resolution - records into the addon's own list from a ring of
//      eight (kPresentRing), reading a parameter block the addon fills (Color = Output = the
//      back buffer, the guides above), with PresentTarget saying what differs:
//      the back buffer rests in PRESENT, its workset is keyed by the
//      swapchain (the buffers rotate), its units are the colour space's;
//   4. the list executes on the present queue (unwrapped: ReShade's queue
//      proxy is not reachable from the event, and the queue detour tracks the
//      native submit the same way), after ReShade's immediate list is
//      flushed so earlier add-on work keeps its order, and a ring fence
//      proves each slot's completion before the slot is reused (a present
//      that finds its slot busy waits for it, bounded: kPresentSlotWaitMs).
//
// Frame generation.  DLSS-G can present several frames per game frame
// (Silent Hill 2 field log: 10987 presents against 2533 evaluates), and at
// ReShade's present a generated frame and a real one carry no marker.  What
// the path can use is DLSS-G's declared MultiFrameCount + 1, when observed
// for this stream, with the capture cadence as a fallback. A present that
// finds a capture it has not used yet follows a new game frame; others repeat it.
// NRPresentFrames=0 (default) runs NR on every present - motion scaled by
// 1/multiplier once the cadence says frame generation - and 1 runs it on the
// first present after each new capture only (present_repeat), so the
// generated frames are shown without NR.  The cadence counts every present
// while a fresh capture exists, over windows of at least one second and
// 16 game frames. Two consistent windows establish a new multiplier;
// a hitch discards the partial window. NRPresentFgSource=2 keeps the old
// timing rule. Which policy runs, the multiplier and the measured
// cadence are logged when frame generation starts, stops or changes.
//
// Stability under frame generation (v8.0.3, FH6 2026-09-25: "frame
// generation now causes massive flickering with present mode").  Under
// NRPresentFrames=0 the player must never see NR switch on and off between
// presents, and NR's history must not restart on a transient gap.  Four
// v8.0.2 causes, ranked by FH6's log: the ring of three declined 17 % of
// all presents (25-45 % while DLSS-G ran) and sent them out raw between NR
// presents (kPresentRing); those declines were left out of the cadence,
// which flipped the frame generation verdict and the motion scale every
// second or two (the old timing rule); a capture could overwrite the only
// complete one while newer ones were in flight, and the present fell to
// neutral guides and back with a history reset each way
// (NextPresentCaptureSet); and a fixed 8-present age made the last complete
// capture stale under high multipliers (kPresentGuideMaxAge).
// present[gaps=] counts what is left.
//
// Cross-queue captures (v8.0.2, FH6 dump 2026-09-25).  Streamline DLSS-G
// presents on its own thread and on an extra high-priority direct queue it
// creates, while the game evaluates DLSS - where the capture copies are
// recorded - on its own queue, one frame ahead of the present.  The game's
// queue already waits on the GPU for DLSS-G's queue to consume the previous
// frame's inputs, and DLSS-G signals that only after the present.  A queue
// Wait on the present queue for the newest capture's token therefore closes
// a cycle: the present queue waits for the game's queue, which waits for the
// present queue.  Both stop at the first Present frame, the GPU idles, and
// the game freezes or its hang watchdog kills it (FH6: hang55, 22 s; every
// field "Present mode crash" was a frame-generation title). A general
// cross-queue token cannot be waited for on the GPU: its capture is taken
// only once the fence reports it complete on the CPU, else the newest older
// complete capture is (neutral guides, or present_no_guides under Required,
// when none is), counted in present[in_flight=] and logged once.  Under
// DLSS-G that pairs the present of game frame N-1 with frame N-1's guides,
// which is also the right pairing.  A token on the present queue's own
// tracker fence keeps the queue Wait: the queue's order already puts the
// capture's Signal ahead of it, so it can never wait for work behind itself
// (a single-queue game, KCD2). Independent FG can also use a private
// reader when an existing game dependency precedes the exact app buffer
// copy. Only its actual consumer can order the private batch receipt.
//
// Starvation.  When ReShade stops delivering presents while NGX keeps
// evaluating (synthetic_tick_active: 250 ms without a present), nothing would
// run NR at all; once kPresentStarvedEvaluates evaluates in a row have seen
// no present, the evaluate hooks run the Upscaled hook point instead,
// counted in present[starved=] and logged once per episode.  The present
// event restamps the present clock when this path returns (dlssnr.hpp
// OnPresent), so the path's own NR feature create is never a gap.
//
// Direct3D 11 (the native route, DX11Source).  The same path runs through
// the Direct3D 11 bridge (d3d11_bridge.hpp RunBridge): the parameter block
// above stands in for the game's DLSS block, the back buffer crosses to the
// bridge's private D3D12 device through a shared twin as a DLSS output does
// (its twin rests in UAV, which the bridge tells the PresentTarget), and NR's
// result is copied back into the back buffer before ReShade's effects.  The
// guides are copied at the game's D3D11 evaluate (CapturePresentGuides11) on
// its immediate context, the context that also runs the present's bridge
// copies, so the context orders every capture before the presents that read
// it: no marker and no queue wait.  The foreign route (a third-party tool's
// D3D12 evaluates) and DX11Source=off are not served here: the first keeps
// the Upscaled hook point for the tool's evaluates, the second keeps the
// addon inert, and either is logged once.

inline constexpr uint32_t kPresentGuidesOptional = 0;
inline constexpr uint32_t kPresentGuidesRequired = 1;
inline constexpr uint32_t kPresentGuidesNever = 2;
// Present command lists in flight at once (v8.0.3; 3 through v8.0.2).  A
// present whose slot the GPU has not finished cannot run NR, and under frame
// generation the present thread runs ahead of a GPU busy with NR on every
// present: FH6 (DLSS-G 2x, 4K, NR ~6 ms per present) sent 1789 of 10264
// presents to the screen raw, 25-45 % in the windows DLSS-G ran, interleaved
// with NR presents - the "massive flicker".  The harness shape (4 presents per
// game frame on DLSS-G's queue shape, 4K) declined every 4th present with a
// ring of 3.  Eight slots cover DXGI's frame latency plus 4x frame
// generation's burst; past that the present waits for its slot (below).
inline constexpr uint32_t kPresentRing = 8;
static_assert(kPresentRing <= kControlMaskDepthProofRingSize);
// The bounded CPU wait for the next slot, on the present thread under
// ReShade's queue lock.  The slot was submitted kPresentRing presents earlier
// on this queue, which executes in order, so it completes as soon as the GPU
// is within kPresentRing - 1 presents of the CPU; DXGI's own frame-latency
// throttle blocks the same thread in the real Present for the same reason, so
// the wait moves that throttle rather than adding one.  100 ms (six 60 Hz
// frames) means the queue is not progressing (a wait on a CPU signal this
// thread owes): that present skips NR as before (present_busy,
// present[slot_timeouts=]), and presents stop waiting until a slot is free
// on its own, so a stuck queue costs one timeout, not one per present.
inline constexpr DWORD kPresentSlotWaitMs = 100;
inline constexpr uintptr_t kPresentGuideMarkerPrefix = 0xFFFF'0000'0000'0000ull;

inline bool IsPresentGuideMarker(const void* marker) {
  return (reinterpret_cast<uintptr_t>(marker) & kPresentGuideMarkerPrefix) == kPresentGuideMarkerPrefix;
}
// A capture older than this many game frames (presents times the stream's
// frame generation multiplier) AND older than kPresentGuideMaxAgeNs no longer
// describes the image (a menu or a loading screen without DLSS).  Through
// v8.0.2 it was 8 presents whatever the cadence: under 4x frame generation,
// with the newest capture in flight on the game's queue, the last complete
// one is 8-12 presents old, and before the cadence says frame generation
// (its first full second) the multiplier is still 1.  The harness at 12
// presents per game frame ran 573 of 1448 presents without guides that way.
inline constexpr uint64_t kPresentGuideMaxAge = 8;
inline constexpr int64_t kPresentGuideMaxAgeNs = 250'000'000;
inline constexpr uint32_t kPresentLogCap = 16;

inline std::atomic_uint64_t present_frames_seen{0};
// Pre-FG NR passes from fg_service::Record, each a unit of the
// verdict's `seen` like an evaluate, ending in exactly one terminal
// (ProcessInline's success or decline).  Every other unit of a pre-FG
// session is ineligible - the presents (kPresentPreFg), the DLSS-G
// evaluates (kNgxNotDlssEvaluation), the game's DLSS (kPresentHook) - so
// until rc4 its verdict read eligible=0 and its card "Starting..." while NR
// ran (Resonance v8.5.0-rc1: 3773 evaluates, eligible 0).
inline std::atomic_uint64_t present_prefg_attempts{0};
inline std::atomic_uint64_t present_guides_real{0};
inline std::atomic_uint64_t present_guides_neutral{0};
inline std::atomic_uint64_t present_guides_estimated{0};
inline std::atomic_uint64_t present_captures{0};
inline std::atomic_uint64_t present_capture_busy{0};
inline std::atomic_uint64_t present_guide_waits{0};
// Presents that passed over a newer capture another queue had not finished
// (Cross-queue captures above).
inline std::atomic_uint64_t present_guides_in_flight{0};
inline std::atomic_uint64_t present_starved_fallbacks{0};
inline std::atomic_uint64_t present_format_fallbacks{0};
inline std::atomic<float> present_cadence{1.f};
// The flicker a player sees (v8.0.3): presents of a stream that already ran
// NR which reached the screen without it, whatever the reason.
inline std::atomic_uint64_t present_gaps{0};
// Presents that waited on the CPU for their ring slot, and waits that timed
// out (kPresentSlotWaitMs).
inline std::atomic_uint64_t present_slot_waits{0};
inline std::atomic_uint64_t present_slot_timeouts{0};
// Temporal history restarts the path asked for (a guide source switch), and
// frame generation verdict changes.
inline std::atomic_uint64_t present_history_resets{0};
inline std::atomic_uint64_t present_fg_flips{0};
// Presents per game frame the motion scale divides by (1 = no frame
// generation).
inline std::atomic_uint32_t present_fg_multiplier{1};
// The latest DLSS-G declaration, observed even when NRPresentPreFg=0 or
// pre-FG processing falls back. Identity pointers are compared only and are
// never dereferenced. Shape/device matching is used only for an unambiguous
// presenting stream; another matching swapchain keeps timing as fallback.
struct PresentFgDeclaration {
  const void* device = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t multiplier = 0;
  int64_t observed_ns = 0;
  uint64_t observed_present = 0;
};
inline PresentFgDeclaration present_fg_declaration;
// Set by a slot wait that timed out, cleared by a present that found its
// slot free: a queue that stopped costs one timeout.  Under runtime_mutex.
inline bool present_slot_wait_off = false;

// Before frame generation.  NRPresentPreFg:
// 1 (default) Auto - NR runs on DLSS-G's input whenever a DLSS-G evaluate is
// seen and can be served, once per game frame with the HUD composite - 2 the
// same with two NR passes whenever a HUD-less frame is tagged (no composite).
// 0 keeps ordinary Present for a single pass; when native FG consumes a
// double-Present source, both passes belong on that input.
inline constexpr uint32_t kPresentPreFgOff = 0;

inline bool PresentRequestsNativePreFg() {
  if (present_pre_fg.load(std::memory_order_relaxed) != kPresentPreFgOff) return true;
  if (stack_passes.load(std::memory_order_relaxed) != 2) return false;
  const auto plan = RequestedStagePlan(stage_source_rr.load(std::memory_order_relaxed), capability::Api::DX12);
  return plan.valid && !plan.mixed && plan.At(stage_plan::Stage::PRESENT).count == 2;
}
// How long a served pre-FG frame keeps the presents from running NR: 0.1 s
// or two game frames' presents at the SERVED frame's multiplier, whichever
// lasts longer. A host hitch over 0.1 s must not enhance a frame twice.
// Latch the multiplier at the successful evaluate: timing-only overrides
// may still say 1x on the first served 4x frame, and later timing changes
// must not shrink that frame's hold. At 4x, a stopped DLSS-G hands NR back
// after max(0.1 s, 8 presents), counted at its new presentation cadence.
inline constexpr int64_t kPresentPreFgHoldNs = 100'000'000;
inline constexpr uint64_t kPresentPreFgHoldFrames = 2;
// The original direct-list contract. On a compute list NGX's shader inputs
// use NON_PIXEL_SHADER_RESOURCE alone: PIXEL_SHADER_RESOURCE is illegal on
// that queue. This still relies on the integration handing NGX shader-read
// inputs; the harness checks both contracts, not a real DLSS-G implementation.
inline constexpr D3D12_RESOURCE_STATES kPresentPreFgInputState =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
// Game frames NR ran on before DLSS-G, its NR passes there (back buffer and
// HUD-less stand-in), DLSS-G evaluates seen, and the ones it could not serve.
inline std::atomic_uint64_t present_prefg_frames{0};
inline std::atomic_uint64_t present_prefg_passes{0};
inline std::atomic_uint64_t present_prefg_evaluates{0};
inline std::atomic_uint64_t present_prefg_fallbacks{0};
// v8.5.0-rc2, observe-only: served game frames whose HUD-less had another
// storage format than the frame, that were recorded on a compute list, and
// that were served while other D3D12 swapchains presented. Each is a shape
// v8.5 serves without a field log behind it.
inline std::atomic_uint64_t present_prefg_mixed_format{0};
inline std::atomic_uint64_t present_prefg_compute{0};
inline std::atomic_uint64_t present_prefg_multi_stream{0};
// v8.5.0-rc5: served game frames whose swapchain had another device face than
// the NGX FG input, and the DLSS evaluates that ran
// the Upscaled hook point because pre-FG could not serve frame generation.
inline std::atomic_uint64_t present_prefg_foreign_face{0};
inline std::atomic_uint64_t present_prefg_upscaled{0};
// v8.5.0-rc5.  While DLSS-G interpolates, the presents cannot stand in for
// pre-FG: a game whose generated frames never pass ReShade's swapchain showed
// NR on one displayed frame in three (Wuthering Waves v8.5.0-rc1: 398 presents
// seen, all real, at 3x; pre-FG fell back on every game frame).  After this
// many game frames in a row pre-FG could not serve for a reason of the frame's
// shape (kPresentPreFgMisses; not NR's own declines, which the Upscaled path
// meets too), the DLSS evaluates run the Upscaled hook point - v7's path, which
// DLSS-G interpolates from on every frame it makes - and the presents run none,
// until pre-FG could serve this many in a row again.  Under runtime_mutex,
// except the flag.
inline constexpr uint32_t kPresentPreFgMissFrames = 30;
inline constexpr uint32_t kPresentPreFgMisses = 2 | 8 | 16 | 32 | 128 | 1024;
inline uint32_t present_prefg_miss_streak = 0;
inline uint32_t present_prefg_clear_streak = 0;
inline uint32_t present_prefg_episodes_logged = 0;
// Under runtime_mutex: the last successful pre-FG frame's clocks and
// multiplier, plus the swapchain's target and size from its last present.
inline int64_t present_prefg_served_ns = 0;
inline uint64_t present_prefg_served_presents = 0;
inline uint32_t present_prefg_served_multiplier = 1;
inline PresentTarget present_prefg_target;
inline uint32_t present_prefg_target_multiplier = 1;
inline uint32_t present_prefg_width = 0;
inline uint32_t present_prefg_height = 0;
// The two pre-FG NR streams' keys in present_streams (never dereferenced).
inline const uint8_t present_prefg_keys[2] = {};
// Under runtime_mutex: NR's copy of DLSS-G's HUDLess (at rest in the selected
// input state), and the game's HUDLess it stands in for this
// game frame, so the frame's later evaluates (MultiFrameIndex 2..n) get it
// too.
inline ID3D12Resource* present_prefg_hudless = nullptr;
inline D3D12_RESOURCE_STATES present_prefg_hudless_state = kPresentPreFgInputState;
inline ID3D12Resource* present_prefg_hudless_source = nullptr;
inline const void* present_prefg_hudless_device = nullptr;
// v8.1.0, the one-pass HUD composite (shaders/prefg_compose.cs_5_1.hlsl):
// with a HUD-less frame NR runs once, on the stand-in, and the real frame is
// recomposed from it with the game's HUD kept.  NRPresentPreFg=2 forces the
// two-pass path (NR on the stand-in and on the back buffer).  3 (v8.5.0-rc4)
// is Auto as it was through rc3: a frame whose mask is not a HUD (above
// kPresentPreFgHudShare) runs the two passes.  Auto (1) gives such a frame
// the residual composite instead, one pass, when it differs from its HUD-less
// frame by grain everywhere but a HUD-sized share; a frame that differs by
// more over a larger share (a menu over most of the screen, a tone map after
// the UI) is ambiguous and runs the two passes, as through rc3
// (shaders/prefg_compose.cs_5_1.hlsl).
inline constexpr uint32_t kPresentPreFgHudTwoPass = 3;
// Served frames the GPU measured as grain above the HUD share under Auto,
// which took the residual (read late, like prefg_hud_permille).
inline std::atomic_uint64_t present_prefg_residual{0};
// The difference mask's tolerance in the encoded domain: half an 8-bit step
// (1 / 510), so a HUD pixel one 8-bit step off the scene is HUD while 10-bit
// and FP16 rounding (under 1 / 1023, relative above 1) is not.
inline constexpr float kPresentPreFgEpsilon = 1.f / 510.f;
// Above this share of HUD pixels the mask is not a HUD: a HUD covers a few
// percent of the screen (the harness rectangle is 4 %), while grain or a tone
// map after the UI makes nearly every pixel differ (the harness grain arm:
// all of them).  25 % sits far from both; a frame above it runs two passes.
inline constexpr float kPresentPreFgHudShare = 0.25f;
// Measurements at or below the share, in a row, before the mask path is
// trusted again after one above it (which leaves at once).  Before the first
// measurement arrives (a few game frames) the path is two-pass, the
// conservative one; the first clean measurement trusts it.
inline constexpr uint32_t kPresentPreFgCleanFrames = 30;
// Descriptor sets and stats slots in rotation. Reuse requires the tracked
// recording to be discarded and its submissions complete; queue depth or
// elapsed frames are not lifetime proof. Every use writes fresh views, so
// recycled game-resource addresses never retain a stale descriptor.
inline constexpr uint32_t kPresentPreFgComposeSets = 16;
inline constexpr uint32_t kPresentPreFgComposeDescriptors = 6;
inline constexpr uint32_t kPresentPreFgComposeDepthNullSrv = kPresentPreFgComposeSets * kPresentPreFgComposeDescriptors;
inline constexpr uint32_t kPresentPreFgComposeMotionNullSrv = kPresentPreFgComposeDepthNullSrv + 1;
inline constexpr uint32_t kPresentPreFgComposeDepthProofNullCbv = kPresentPreFgComposeMotionNullSrv + 1;
// Per slot: [HUD pixels, serial, grain-sized pixels] (the shader's Stats).
inline constexpr uint32_t kPresentPreFgStatsWords = 3;
// Under runtime_mutex.  The composite's objects, made in the world (device
// face) of the list that first ran it; a list of another world makes a new
// heap and keeps the old one until shutdown (it may still be in flight).
struct PreFgCompose {
  const ID3D12Device* device = nullptr;  // compared only
  ID3D12DescriptorHeap* heap = nullptr;
  uint32_t descriptor_size = 0;
  ID3D12Resource* output = nullptr;    // the recomposed frame, UAV at rest
  ID3D12Resource* stats = nullptr;     // kPresentPreFgStatsWords per slot, COMMON at rest
  ID3D12Resource* zero = nullptr;      // upload: one slot's zero words
  ID3D12Resource* readback = nullptr;  // persistently mapped
  const uint32_t* readback_data = nullptr;
  uint32_t serial = 0;       // game frames composed
  uint32_t read_serial = 0;  // the newest measurement read
  uint32_t clean_frames = 0;
  uint8_t slot_mode[kPresentPreFgComposeSets] = {};  // the shader mode each slot measured
  bool one_pass = false;     // the mask path is trusted
  bool exceeded = false;     // a mask measurement was ever above the share
  bool unavailable = false;  // the PSO could not be made: two passes for the session
};
inline PreFgCompose present_prefg_compose;
// Without submission proofs, old heaps stay alive until present-path teardown.
inline std::vector<ID3D12DescriptorHeap*> present_prefg_old_heaps;
inline ID3D12PipelineState* present_prefg_compose_pso = nullptr;
// Game frames served on the two-pass path (a HUD-less frame whose composite
// could not run or whose mask read as more than HUD), and the latest HUD
// share the composite measured (mask or UI alpha), in 1/1000.
inline std::atomic_uint64_t present_prefg_two_pass{0};
inline std::atomic_uint32_t present_prefg_hud_permille{0};
// The last present ran no NR because a pre-FG frame served it (the status
// card's "NR once per game frame, before frame generation").
// Evaluates since the last present (PresentTakesEvaluate).
inline std::atomic_uint32_t present_unpresented_evaluates{0};
inline constexpr uint32_t kPresentStarvedEvaluates = 3;
// Raised by a present whose swapchain cannot be served, lowered by one that
// can; while it is up the evaluates run the Upscaled hook point.
inline std::atomic_bool present_unusable{false};
// The steady clock of the last present the path was selected for, 0 once
// RetireIdlePresentPath released what it held.
inline std::atomic<int64_t> present_served_ns{0};
// The presenting display's Windows SDR white level in nits (0 = unknown),
// polled about once a second outside runtime_mutex.
inline std::atomic<float> present_sdr_white{0.f};
inline std::atomic<int64_t> present_sdr_white_polled_ns{0};
// v8.5.0-rc8 (PLAN_SETUP_MATRIX.md F4): an upstream RenoDX mod's Game
// Brightness in nits (0 = none), polled with the Windows level.  A RenoDX
// HDR mod puts the game's diffuse white at its ToneMapGameNits; the Windows
// SDR level is the white of SDR content under HDR, which such a frame never
// uses.  Onimusha rc5 at Present: 223 nits from the Windows slider against
// the mod's 100, NR's input a stop and more too dark (the black-level
// report).  Every RenoDX mod stores it in ReShade.ini [renodx-preset1]: the
// mod starts each session on preset 1 and does not store a switch
// (utils/settings.hpp preset_index).  Taken only while a RenoDX module
// other than this add-on is loaded (renodx_mod_loaded, the module scan in
// InstallHooks: an uninstalled mod leaves its ini section behind), with its
// tone mapper on (ToneMapType 0 is the game's own) and the value in
// 48-10000; any signal absent, the Windows level stays the source.
// NRPresentWhiteSource=1 keeps the Windows level; NRPresentWhiteNits > 0
// outranks both.
inline std::atomic<float> present_mod_white{0.f};
inline std::atomic_bool renodx_mod_loaded{false};
// The white source the last HDR present logged, and its nits.
inline std::atomic<const char*> present_white_logged{nullptr};
inline std::atomic<float> present_white_logged_nits{0.f};

struct PresentBaseFrame {
  const void* source = nullptr;  // The game owns its SR output; identity only.
  std::pair<uint64_t, uint64_t> recording;
  ID3D12GraphicsCommandList* native_list = nullptr;  // Identity only.
  uint64_t swapchain_epoch = 0;
  const void* backbuffer = nullptr;
  uint64_t sequence = 0;
  uint64_t source_generation = 0;
  uint64_t source_resource_generation = 0;
  uint64_t configuration = 0;
  uint64_t queue_entry = 0;
  bool source_ready = false;
  bool sealed = false;
  bool attempted = false;
};

struct StandaloneSceneWrite {
  output_framerate::OutputIdentity output;
  uintptr_t resource = 0;
  uint64_t resource_generation = 0;
  std::shared_ptr<submission::RecordingStatus> recording;
  submission::QueueOrderProof retired_order;
  bool full_copy = false;
  uintptr_t copy_source = 0;
  uint64_t copy_source_generation = 0;
  bool conflicting_copies = false;
  uint64_t operation = 0;

  void ObserveNextWrite(const StandaloneSceneWrite& next) {
    operation = next.operation;
    full_copy = next.full_copy;
    if (!full_copy) return;
    conflicting_copies |= copy_source != 0
        && (copy_source != next.copy_source || copy_source_generation != next.copy_source_generation);
    copy_source = next.copy_source;
    copy_source_generation = next.copy_source_generation;
  }
};

struct StandaloneSrRead {
  enum class Use : uint8_t { NONE, TRANSITION, ENHANCED, COPY };
  uint32_t returned_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  std::shared_ptr<submission::RecordingStatus> recording;
  uint64_t operation = 0;
  Use use = Use::NONE;
#if defined(NR_NEXUS_DEV_CONTROL)
  uint32_t before = UINT_MAX, after = UINT_MAX, flags = UINT_MAX;
  uintptr_t game_resource = 0;
  bool early = false;
#endif
};

template <typename T>
inline void RetirePresentResource(T** resource);
#include "native_view_match.hpp"

struct PresentGuideSet {
  bool mixed_predecessor = false;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* depth = nullptr;
  const void* device_identity = nullptr;
  const NVSDK_NGX_Handle* source_handle = nullptr;  // compared only
  output_framerate::OutputIdentity output;
  // 0 = never captured.
  uint64_t serial = 0;
  uint64_t comparison_request = 0;  // F5 request whose inline pass was bypassed
  // present_generation and the steady clock at the capture.
  uint64_t captured_at = 0;
  int64_t captured_ns = 0;
  // The ring fence value of the last present that read it.
  uint64_t read_value = 0;
  // A tracker use no other object has: its submissions are this capture's.
  const void* marker = nullptr;
  // F5 still needs queue identity after a completed recording is pruned.
  // Keep one exact fence/value; multiple producing fences are ambiguous.
  // This remains fixed size even if the game replays a recording repeatedly.
  FenceRef completed_fence;
  uint64_t completed_value = 0;
  bool completed_multiple_queues = false;
  PresentBaseFrame base_frame;
  // The capture's guide contract (dims, subrects, motion scale, flags, the
  // game's Reset) and the DLSS output it describes.
  FeatureState contract;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  // The ordinary route may withdraw the guide images when XeFG takes over.
  // A completed SR recording can still prove their shape for this owner.
  struct ColdLayout {
    output_framerate::OutputIdentity owner;
    uint64_t configuration = 0;
    uint64_t serial = 0;
    std::shared_ptr<submission::RecordingStatus> recording;
  } cold_layout;
  // A Direct3D 11 capture (CapturePresentGuides11) fills these instead of
  // the D3D12 clones, and only a present of its own API reads it.
  ID3D11Texture2D* motion11 = nullptr;
  ID3D11Texture2D* depth11 = nullptr;
  bool d3d11 = false;
  bool standalone_only = false;
  bool dx11_full_sr_output = false;
  output_framerate::OutputIdentity dx11_ordered_sr_output;
  bool dx11_ordered_motion = false;
  bool dx11_ordered_depth = false;
  bool dx12_full_sr_output = false;
  output_framerate::OutputIdentity dx12_ordered_sr_output;
  DXGI_FORMAT dx12_sr_format = DXGI_FORMAT_UNKNOWN;
  native_view::Rows dx12_view_rows;
  StandaloneSrRead dx12_sr_read;
  std::vector<submission::SceneOverwrite> dx12_sr_overwrites;
  std::vector<StandaloneSceneWrite> dx12_ordered_writes;
  struct PriorBufferWrite {
    std::shared_ptr<submission::RecordingStatus> recording;
    uintptr_t resource;
    uint64_t generation;
    uint64_t execute;
  };
  std::vector<PriorBufferWrite> dx12_prior_buffer_writes;

  void ObservePendingBufferWrites(std::span<const StandaloneSceneWrite> writes) {
    const std::lock_guard lock(submission::tracker_mutex);
    for (const auto& write : writes) {
      if (write.output != dx12_ordered_sr_output || write.recording == sr_recording || write.recording->closed.load()) continue;
      if (write.recording->submitted.load()) {
        // A replay does not call the Copy hook again. Its old execution
        // cannot qualify as a new write or disqualify this SR by itself.
        dx12_prior_buffer_writes.push_back({write.recording, write.resource, write.resource_generation,
                                            write.recording->last_execute});
      } else {
        dx12_ordered_writes.push_back(write);
      }
    }
  }
  bool ReplayedBufferWriteLocked(uintptr_t resource = 0, uint64_t generation = 0) const {
    return std::ranges::any_of(dx12_prior_buffer_writes, [&](const PriorBufferWrite& write) {
      return (!resource || (write.resource == resource && write.generation == generation))
          && write.recording->last_execute != write.execute;
    });
  }
  bool SrVersionOverwritten(const StandaloneSceneWrite& copy) const {
    if (dx12_sr_overwrites.empty() || !sr_recording || !copy.recording) return false;
    const bool intermediate = copy.copy_source != sr_source.resource && dx12_sr_read.recording;
    const auto& use = intermediate ? dx12_sr_read.recording : copy.recording;
    const auto operation = intermediate ? dx12_sr_read.operation : copy.operation;
    const std::lock_guard lock(submission::tracker_mutex);
    for (const auto& write : dx12_sr_overwrites) {
      if (!write.SubmittedSinceObservationLocked()) continue;
      const auto& order = write.recording->guide_order;
      if (order.Precedes(sr_recording->guide_order) || use->guide_order.Precedes(order)
          || (write.recording == use && write.operation > operation)) continue;
      return true;
    }
    return false;
  }
  bool OrderedFinalCopy(const StandaloneSceneWrite& write) const {
    if (write.recording->ordered_guide_capture.load(std::memory_order_acquire) == serial) return true;
    // The private reader is appended after a single batch. A later copy on
    // that batch cannot have seen its receipt at Execute entry.
    if (!sr_recording || !dx12_guide_read || dx12_guide_read->capture_serial != serial
        || !dx12_guide_read->forwarded_with_receipt.load(std::memory_order_acquire)
        || dx12_guide_read->producer_queue != dx12_guide_read->present_queue) return false;
    const std::lock_guard lock(submission::tracker_mutex);
    const auto& producer = sr_recording->guide_order;
    const auto& copy = write.recording->guide_order;
    return producer.queue == dx12_guide_read->producer_queue.Get()
        && producer.begin == copy.begin && producer.Precedes(copy);
  }
  bool HasOrderedSrRead(const StandaloneSceneWrite& write) const {
    const auto& read = dx12_sr_read.recording;
    if (!read || !sr_recording || !write.recording || !dx12_guide_read || !read->commands_closed.load()
        || !dx12_guide_read->forwarded_with_receipt.load(std::memory_order_acquire)) return false;
    const auto& packet = *dx12_guide_read;
    const std::lock_guard lock(submission::tracker_mutex);
    const auto& producer = sr_recording->guide_order;
    const auto& transition = read->guide_order;
    const auto& copy = write.recording->guide_order;
    if (!transition.end || producer.queue != packet.producer_queue.Get() || copy.queue != packet.present_queue.Get()) return false;
    // A barrier on the presentation queue must follow the game's dependency.
    // A barrier on the SR queue must precede the matching game Signal.
    if (producer.queue != copy.queue) {
      if (transition.queue == producer.queue) {
        return (read == sr_recording || producer.Precedes(transition))
            && transition.end < packet.matched_signal_begin.load(std::memory_order_acquire);
      }
      if (read->ordered_guide_capture.load(std::memory_order_acquire) != serial) return false;
    } else if (read != sr_recording && !producer.Precedes(transition)) {
      return false;
    }
    return read == write.recording ? dx12_sr_read.operation < write.operation : transition.Precedes(copy);
  }
  bool SingleViewPacket() const {
    if (!serial || !dx12_ordered_sr_output
        || !dx12_full_sr_output || comparison_request || !sr_sequence || !source_handle
        || sr_source.handle != reinterpret_cast<uintptr_t>(source_handle) || !sr_source.generation
        || !sr_source.resource || !sr_source.resource_generation || sr_source.device != reinterpret_cast<uintptr_t>(device_identity)
        || sr_source.device != dx12_ordered_sr_output.device || !sr_recording || !dx12_guide_read) return false;
    const auto& read = *dx12_guide_read;
    return read.forwarded_with_receipt.load(std::memory_order_acquire) && read.HasCurrentFrontend()
        && read.capture_serial == serial && !read.application_buffer && read.device.Get() == device_identity
        && read.recording == std::pair{sr_recording->list, sr_recording->generation} && read.configuration == sr_configuration
        && read.motion && read.depth && read.motion_clone.Get() == motion && read.depth_clone.Get() == depth
        && native_motion_source && native_depth_source && contract.has_jitter;
  }
  // A renderer can shade the swapchain directly without issuing a final copy.
  // This candidate has no read boundary at which to stop checking
  // overwrites. The caller still verifies the application window and buffer.
  bool SingleViewSameQueueScene(uintptr_t application_buffer) const {
    if (!SingleViewPacket() || !application_buffer || application_buffer == sr_source.resource
        || application_buffer == native_motion_source || application_buffer == native_depth_source
        || native_copy_tail.sealed || native_copy_tail.copied || native_copy_tail.destination
        || !sr_recording->commands_closed.load() || !sr_recording->submitted.load()
        || !dx12_guide_read->producer_queue || dx12_guide_read->producer_queue != dx12_guide_read->present_queue
        || native_guide_queue::intermediate.load(std::memory_order_acquire).lock() != dx12_guide_read) return false;
    const std::lock_guard lock(submission::tracker_mutex);
    const auto& producer = sr_recording->guide_order;
    if (producer.queue != dx12_guide_read->producer_queue.Get() || !producer.begin || producer.end <= producer.begin
        || ReplayedBufferWriteLocked()) return false;
    for (const auto& write : dx12_ordered_writes) {
      if (!write.recording || write.recording->submitted.load()) return false;
    }
    for (const auto& write : dx12_sr_overwrites) {
      if (write.SubmittedSinceObservationLocked() && !write.recording->guide_order.Precedes(producer)) return false;
    }
    if (const auto& read = dx12_sr_read.recording; read && read != sr_recording) {
      if (!read->commands_closed.load() || !read->submitted.load() || !producer.Precedes(read->guide_order)) return false;
    }
    return true;
  }
  bool CrossQueueScene(const StandaloneSceneWrite& write) const {
    // No observed SR read: a game's own dependency can associate its unique
    // application scene across queues. Never override conflicting evidence.
    if (dx12_sr_read.recording || !write.recording || !SingleViewPacket()
        || !dx12_guide_read->game_waited.load(std::memory_order_acquire)) return false;
    const auto& packet = *dx12_guide_read;
    const auto signal = packet.matched_signal_begin.load(std::memory_order_acquire);
    const std::lock_guard lock(submission::tracker_mutex);
    const auto& producer = sr_recording->guide_order;
    const auto& copy = write.recording->guide_order;
    return producer.queue != copy.queue && producer.queue == packet.producer_queue.Get()
        && copy.queue == packet.present_queue.Get() && producer.end && producer.end < signal
        && signal < copy.begin && copy.end && write.recording->ordered_guide_capture.load(std::memory_order_acquire) == serial;
  }
  bool HasOrderedScene(uintptr_t resource, uint64_t generation, bool image_association = false) const {
    if (!dx12_ordered_sr_output || serial == 0 || generation == 0) return false;
    if (!dx12_prior_buffer_writes.empty()) {
      const std::lock_guard lock(submission::tracker_mutex);
      if (ReplayedBufferWriteLocked(resource, generation)) return false;
    }
    bool found = false;
    for (const auto& write : dx12_ordered_writes) {
      if (write.resource != resource || write.resource_generation != generation
          || write.output != dx12_ordered_sr_output || !write.recording->submitted.load()) continue;
      if (found || !write.full_copy || !write.recording->commands_closed.load() || SrVersionOverwritten(write)
          || !write.copy_source || !write.copy_source_generation || write.copy_source == native_motion_source
          || write.copy_source == native_depth_source) return false;
      if (write.copy_source == sr_source.resource) {
        if (write.copy_source_generation != sr_source.resource_generation) return false;
      } else if (write.conflicting_copies || !image_association
                 || !(dx12_sr_read.recording ? HasOrderedSrRead(write) : CrossQueueScene(write))) {
        // A transition makes SR readable. It does not identify the scene
        // written to a different texture by a subsequent draw.
        return false;
      }
      if (write.recording == sr_recording) {
        // This copy was recorded after SR on that very list. Both the game
        // copy and its appended private reader precede the same queue's NR.
        if (!dx12_guide_read || dx12_guide_read->capture_serial != serial
            || !dx12_guide_read->forwarded_with_receipt.load(std::memory_order_acquire)
            || dx12_guide_read->producer_queue != dx12_guide_read->present_queue) return false;
      } else if (!OrderedFinalCopy(write)) {
        return false;
      }
      found = true;
    }
    return found;
  }
  // Canonical IUnknown identities of the original SR resources. Use the
  // camera's original resource interface for any texture access.
  uintptr_t native_motion_source = 0;
  uintptr_t native_depth_source = 0;
  output_framerate::SourceIdentity sr_source;
  uint64_t sr_sequence = 0;
  uint64_t sr_configuration = 0;
  std::shared_ptr<submission::RecordingStatus> sr_recording;
  std::shared_ptr<native_guide_queue::GuideReadPacket> dx12_guide_read;
  bool dx12_guide_read_required = false;
  struct NativeCopyTail {
    ID3D12GraphicsCommandList* list = nullptr;
    output_framerate::OutputIdentity owner;
    uintptr_t frontend = 0;
    uint64_t buffer_generation = 0;
    uintptr_t destination = 0;
    uint64_t destination_generation = 0;
    bool source_copy = false;
    bool copied = false;
    bool source_restored = false;
    bool destination_restored = false;
    bool sealed = false;
  } native_copy_tail;
  const void* sr_context = nullptr;
  std::shared_ptr<const StreamlineCameraFrame> streamline_camera;
  bool observes_scene_writes = false;
  submission::QueueOrderProof retired_scene_order;
  std::vector<StandaloneSceneWrite> scene_writes;
  std::vector<std::pair<Microsoft::WRL::ComPtr<ID3D12Fence>, uint64_t>> standalone_readers;
};

struct PrivatePresentEdit {
  Microsoft::WRL::ComPtr<ID3D12Resource> color;
  Microsoft::WRL::ComPtr<ID3D12Resource> motion;
  Microsoft::WRL::ComPtr<ID3D12Resource> depth;
  Microsoft::WRL::ComPtr<ID3D12Resource> confidence;
  Microsoft::WRL::ComPtr<ID3D12Resource> unpublished_destination;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> materialize;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> export_color;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commands;
  FenceRef consumer_fence;
  uint64_t consumer_value = 0;
  uint64_t producer_value = 0;
  temporal_backend::StandaloneSourceFrame source;
  bool host_ui_absent = false;

  bool Reusable(ID3D12Fence* completed_edits) const {
    return (producer_value == 0 || (completed_edits != nullptr && completed_edits->GetCompletedValue() >= producer_value))
        && (consumer_value == 0 || (!consumer_fence.empty() && consumer_fence->GetCompletedValue() >= consumer_value));
  }

  bool ReserveImages(ID3D12Device* device, ID3D12Resource* output, ID3D12Resource* mv, ID3D12Resource* z,
                     ID3D12Resource* guide_confidence) {
    const auto reserve = [device](Microsoft::WRL::ComPtr<ID3D12Resource>* image, ID3D12Resource* input) {
      if (input == nullptr) return true;
      auto desc = input->GetDesc();
      if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
          || desc.MipLevels != 1 || desc.SampleDesc.Count != 1
          || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) return false;
      if (*image != nullptr) {
        const auto existing = (*image)->GetDesc();
        if (existing.Width == desc.Width && existing.Height == desc.Height && existing.Format == desc.Format) return true;
        image->Reset();
      }
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      desc.Flags = D3D12_RESOURCE_FLAG_NONE;
      return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(image->ReleaseAndGetAddressOf())));
    };
    return reserve(&color, output) && reserve(&motion, mv) && reserve(&depth, z)
        && reserve(&confidence, guide_confidence);
  }
};

struct PresentSlot {
  PrivatePresentEdit private_edit;
  std::shared_ptr<temporal_backend::client::Dx12Context> temporal;
  temporal_backend::OutputDx12 temporal_output;

  ID3D12CommandAllocator* allocator = nullptr;
  ID3D12GraphicsCommandList* list = nullptr;
  std::shared_ptr<const native_guide_queue::GuideReadPacket> temporal_guide_read;
  uint64_t value = 0;
  ID3D12Resource* control_mask_depth_proof = nullptr;
  uint32_t* control_mask_depth_proof_value = nullptr;
};

// One ring per device face (NGX records in the world of its list, so the
// lists are made on the face NR's runtime was initialized on).
struct PresentRing {
  ID3D12Device* device = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Fence* fence = nullptr;
  uint64_t submitted = 0;
  bool handoff_wait_timed_out = false;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> editor;
  Microsoft::WRL::ComPtr<ID3D12Fence> editor_fence;
  uint64_t editor_submitted = 0;
  uint64_t unfenced_editor = 0;
  uint64_t recovered_editor = 0;
  PresentSlot slots[kPresentRing];
};

// Model lifetime is tied to the registered application output, not a
// transient XeFG delivery epoch. The routes keep independent recording worksets.
struct WarmPresentColor {
  output_framerate::OutputIdentity owner;
  HMODULE image = nullptr;
  ID3D12Device* face = nullptr;  // Compared only under runtime_mutex.
  uint64_t context_generation = 0;
  std::weak_ptr<const void> xefg_context;
  uint64_t configuration = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  codec::SourceUnits units;
  uint8_t hdr_mode = 0;
  uint32_t width = 0, height = 0;
  uint32_t guide_width = 0, guide_height = 0;
  uint32_t motion_x = 0, motion_y = 0;
  uint32_t depth_x = 0, depth_y = 0;
  uint32_t flags = 0;
  uint32_t depth_setting = 0;
  bool signed_group = false;
  bool xefg = false;
  bool real_guides = false;
  bool has_real_layout = false;
  bool complete = false;
  uint64_t delivery_frame = 0;
  uint64_t delivery_epoch = 0;
  uintptr_t delivery_context = 0;
  uint8_t service_workset_key = 0;
};

struct WarmPresentNeutralGuides {
  ID3D12Device* face = nullptr;  // Compared only.
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* upload = nullptr;
  std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, 2> footprints{};
  bool inverted = false;
  bool initialized = false;
};

struct OrdinaryRecordingFace {
  output_framerate::OutputIdentity owner;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  uintptr_t queue = 0;
  HMODULE image = nullptr;
  HMODULE core = nullptr;
  uint32_t core_pass_mask = 0;
  uint64_t image_generation = 0;
  uint64_t init_generation = 0;
  FenceRef fence;
  uint64_t fence_value = 0;

  bool BindingCurrent(const output_framerate::OutputIdentity& output,
                      uintptr_t recording_queue, ID3D12Fence* ring_fence) const {
    return owner == output && queue != 0 && queue == recording_queue
        && fence.fence != nullptr && fence.fence == ring_fence && fence_value != 0
        && device != nullptr && device.Get() == direct_device && parameter_runtime_ready
        && !direct_runtime_failed && direct_load_state == DirectLoadState::Ready && CurrentOriginalNrApi()
        && image == direct_api.module && image_generation == direct_api.original_image_generation
        && (core == nullptr || core == ngx_core_module)
        && init_generation != 0 && init_generation == original_nr_init_generation;
  }
};

// One NR stream per swapchain: its temporal history is the NR feature
// registered under Handle(), an address no NGX handle can have (the
// Streamline path keys its synthetic streams the same way; never
// dereferenced).
struct PresentStream {
  output_framerate::OutputIdentity application_output;
  native_fg_input::Receipt native_input;
  uint64_t application_sequence = 0;
  uint8_t temporal_guide_sources = 0;
  int64_t application_time_ns = 0;
  float application_interval_ms = 0.f;
  temporal_guides::Sequence temporal_source;
  temporal_media::Resolution temporal_media_source;
  std::shared_ptr<temporal_media::early_dx11::Route> temporal_media_route;
  temporal_backend::MediaTicketDx12 temporal_media_ticket;
  temporal_media::PresentationTiming temporal_media_timing;
  temporal_media::PresentationMoment temporal_media_due;
  uint64_t temporal_epoch = 0;
  bool temporal_source_new = false;
  bool temporal_source_pending = false;
  temporal_backend::StandaloneSourceFrame standalone_source;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> standalone_dx12_queue;
  uint64_t standalone_dx12_buffer_generation = 0;
  std::shared_ptr<native_guide_queue::GuideFrontend> standalone_dx12_guide_frontend;
  PrivatePresentEdit* private_edit = nullptr;
  uint64_t last_private_edit_value = 0;
  bool private_edit_logged = false;
  bool private_export_logged = false;
  bool private_materialize_logged = false;
  bool private_edit_armed = false;
  native_view::Window dx12_view;
  void RetireDx12GuideFrontend() {
    dx12_view.Reset();
    dx12_view.display = {};
    if (standalone_dx12_guide_frontend != nullptr) {
      standalone_dx12_guide_frontend->current.store(false, std::memory_order_release);
      standalone_dx12_guide_frontend.reset();
      std::erase_if(standalone_sr_activity, [](const auto& activity) { return !activity.d3d11; });
    }
    // The producer recording and the two consumers' slots retain their own
    // GPU references. This delivery only names the live frontend's source.
    standalone_dx12_guides = {};
  }
  struct Dx12GuideDelivery {
    temporal_backend::standalone_xefg_camera::FrameId frame;
    std::shared_ptr<const native_guide_queue::GuideReadPacket> read;
  } standalone_dx12_guides;
#if defined(NR_NEXUS_DEV_CONTROL)
  std::pair<uint64_t, uint64_t> dx12_guide_decision{};
#endif
  bool temporal_game_reset = false;
  temporal_backend::standalone_camera_source::DeviceQueue standalone_camera_source;
  uint64_t standalone_camera_token = 0;
  std::array<std::optional<temporal_backend::standalone_camera_source::FrameView>, temporal_backend::RING_SIZE> standalone_camera_frames;
  struct StandaloneDepthSource {
    temporal_backend::standalone_xefg_camera::FrameId frame;
    const void* producer = nullptr;
    uintptr_t resource = 0;
  };
  std::array<StandaloneDepthSource, temporal_backend::RING_SIZE> standalone_depth_sources{};
  uint64_t standalone_camera_samples_sequence = 0;
  uint64_t standalone_camera_samples_epoch = 0;
  struct StandaloneSrActivity {
    StandaloneSrObservation observation;
    bool d3d11 = false;
  };
  std::deque<StandaloneSrActivity> standalone_sr_activity;
  int64_t standalone_source_begin_ns = 0;
  output_framerate::SourceIdentity dx11_ordered_sr_primary;
  std::optional<temporal_backend::standalone_camera_source::Snapshot> standalone_camera;
  struct ExplicitCameraDelivery {
    std::shared_ptr<const StreamlineCameraFrame> camera;
    temporal_backend::standalone_xefg_camera::FrameId frame;
    ID3D12Fence* fence = nullptr;  // Compared to the delivery's owned fence.
    uint64_t value = 0;
    uintptr_t native_motion = 0;
    uintptr_t native_depth = 0;
    uint64_t dx12_capture_serial = 0;
  } standalone_explicit_camera;
  std::unique_ptr<temporal_backend::StandaloneDepthDx11> standalone_depth11;
  temporal_backend::client::Delivery temporal_body_delivery;
  temporal_backend::client::GuideSubmission temporal_body_submission;
  ui::independent_fg_panel::Runtime temporal_fg_ui;
  output_framerate::PresenterCadence temporal_fg_cadence;
  temporal_backend::client::MotionUseReceipt temporal_fg_motion;
  struct PreparedFgMotion {
    uint64_t epoch = 0, sequence = 0;
    std::optional<temporal_backend::MotionSourceDx12> source;
    temporal_backend::AmdAnalysisUse amd_analysis;
  } prepared_fg_motion;
  int64_t temporal_external_input_ns = 0;
  fg::xefg::SourceTemporalIdentity temporal_external_input_owner;
  temporal_backend::client::MotionUseReceipt temporal_external_fg_motion;
  fg::xefg::ExternalSourceFrame external_source_frame;
  std::optional<temporal_backend::standalone_xefg_present::Diagnostics> temporal_xefg_ui;
  bool temporal_xefg_tensor_logged = false;
  bool temporal_xefg_streamline_logged = false;
  std::optional<temporal_backend::VfgStatusDxgi> temporal_vfg_status;
  bool temporal_fg_variable = false;
  temporal_backend::VfgPacingDxgi temporal_vfg_pacing;
  temporal_backend::StandaloneSourceFrame temporal_vfg_source;
  std::optional<temporal_backend::ffx_pacing::Receipt> temporal_ffx_pacing;
  std::optional<temporal_backend::OutputLimitStatusDxgi> temporal_fsr_output_limit;
  uintptr_t temporal_registered_frontend = 0;
  HWND temporal_registered_window = nullptr;
  bool temporal_fg_owner = false;
  bool temporal_provider_consumer = false;
  uintptr_t temporal_frontend = 0;
  std::optional<temporal_backend::WindowResult> temporal_fg_status;
  int64_t temporal_fg_status_ns = 0;
  uint64_t temporal_fg_pacing_reset = 0;
  MonitorDelivery ordinary_monitor_delivery;
  temporal_backend::AmdAnalysisUse ordinary_nr_amd_analysis;
  temporal_backend::AmdAnalysisUse prepared_dlaa_amd_analysis;
  temporal_backend::AmdAnalysisUse dlaa_amd_analysis;
  uint64_t temporal_color_version = 0;
  temporal_backend::client::Delivery temporal_delivery;
  native_dlaa::StreamDx12 dlaa;
  temporal_backend::client::Delivery standalone_guides;
  struct EarlyDx11Guides {
    output_framerate::OutputIdentity output;
    bool shared_with_nr = false;
    uint64_t reset_capture = 0;
    DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    uint64_t source_epoch = 0, source_sequence = 0;
    uint64_t buffer_generation = 0, application_attempt = 0;
    uintptr_t application_color = 0;
    const ID3D12Resource* color = nullptr;
    const ID3D12Fence* producer_fence = nullptr;
    uint64_t producer_value = 0;
  } standalone_dx11_early;
  temporal_backend::client::GuideSubmission standalone_submission;
  std::shared_ptr<temporal_backend::client::Dx12Context> temporal;
  temporal_backend::client::Delivery temporal_nr_guides;
  temporal_backend::client::GuideSubmission temporal_nr_submission;

  output_framerate::OutputIdentity output;
  WarmPresentColor warm_color;
  WarmPresentNeutralGuides warm_neutral_guides;
  output_framerate::OutputIdentity ordinary_observed_face_owner;
  Microsoft::WRL::ComPtr<ID3D12Device> ordinary_observed_face;
  present_frame_policy::Clock base_frame_clock;
  bool base_history_unbound = false;
  PresentEditReuseMonitor edit_reuse_monitor;
  uint64_t base_frame_attempt = 0;
  // Only this swapchain's current, submitted, final full-surface copy can
  // supply the ordinary x2 route. The identity expires with its buffers.
  uint64_t base_frame_epoch = 0;
  // Identity-only target inventory. Do not retain DXGI buffers across resize.
  std::vector<const void*> mixed_buffers;
  const void* mixed_queue = nullptr;
  ID3D12CommandQueue* mixed_submission_queue = nullptr;  // compared only
  const void* mixed_source = nullptr;
  const void* mixed_output = nullptr;
  std::shared_ptr<ID3D12Resource> mixed_source_resource;
  std::pair<uint64_t, uint64_t> mixed_recording;
  const void* mixed_copy_target = nullptr;
  const void* mixed_copy_marker = nullptr;
  FenceRef mixed_copy_fence;
  uint64_t mixed_copy_value = 0;
  bool mixed_copy_ambiguous = false;
  const void* mixed_write_marker = nullptr;
  FenceRef mixed_write_fence;
  uint64_t mixed_write_value = 0;
  std::pair<uint64_t, uint64_t> mixed_write_recording;
  bool mixed_write_ambiguous = false;
  bool mixed_write_unordered = false;
  uint32_t mixed_width = 0;
  uint32_t mixed_height = 0;
  DXGI_FORMAT mixed_format = DXGI_FORMAT_UNKNOWN;
  const void* mixed_device = nullptr;
  const void* mixed_consumed_source = nullptr;
  uint64_t mixed_consumed_generation = 0;
  uint64_t mixed_source_generation = 0;
  uint64_t mixed_configuration = 0;
  uint64_t mixed_history_epoch = 0;
  uint64_t mixed_capture = 0;
  uint64_t mixed_source_tick = 0;
  uint32_t mixed_sources = 0;
  stage_plan::Plan mixed_plan;
  uint8_t handle_key = 0;
  uint8_t neutral_handle_key = 0;
  const NVSDK_NGX_Handle* Handle(bool neutral_model = false) const {
    return reinterpret_cast<const NVSDK_NGX_Handle*>(neutral_model ? &neutral_handle_key : &handle_key);
  }
  bridge::OwnedParameters parameters;
  ID3D12Resource* neutral_motion = nullptr;
  ID3D12Resource* neutral_depth = nullptr;
  ID3D11Texture2D* neutral_motion11 = nullptr;
  ID3D11Texture2D* neutral_depth11 = nullptr;
  uint64_t consumed_serial = 0;
  bool real_guides = false;
  const NVSDK_NGX_Handle* history_guide_source = nullptr;  // compared only
  uint64_t history_guide_generation = 0;
  ::renodx::dlss5::PresentCadence fg_cadence;
  const void* device_identity = nullptr;
  // The device behind a Streamline proxy that ReShade took for the native
  // device (StreamlineBaseIdentity), or null.  Compared only.
  const void* streamline_identity = nullptr;
  uint32_t backbuffer_width = 0;
  uint32_t backbuffer_height = 0;
  DXGI_FORMAT backbuffer_format = DXGI_FORMAT_UNKNOWN;
  PresentTarget prefg_target;
  bool prefg_target_valid = false;
  bool d3d11 = false;
  uint64_t cadence_captures = 0;
  const NVSDK_NGX_Handle* cadence_source = nullptr;  // compared only
  int64_t cadence_source_ns = 0;
  int64_t cadence_ambiguous_until_ns = 0;
  // Whole-number presentation multiplier, not a noisy instantaneous ratio.
  uint32_t fg_multiplier = 1;
  // Presents this stream ran NR on (present[gaps=] counts the ones after
  // the first that did not).
  uint64_t nr_presents = 0;
  uint64_t native_route_id = 0;
  const void* native_output_identity = nullptr;
  const NVSDK_NGX_Handle* native_fg_handle = nullptr;
  uint64_t native_options_revision = 0;
  std::optional<bool> native_options_enabled;
  fg::xefg::OrdinaryPresentReceipt ordinary_color;
  OrdinaryRecordingFace ordinary_recording_face;
  uint64_t ordinary_color_guide_serial = 0;
  submission::QueueOrderProof ordinary_color_order;
  struct NativeColour {
    struct Write {
      std::shared_ptr<submission::RecordingStatus> recording;
      submission::QueueOrderProof retired_order;
      uint64_t serial = 0;
      bool comparable = false;
      bool rollback_recorded = false;
      std::shared_ptr<submission::RecordingStatus> replacement;
      uint64_t replacement_serial = 0;
    };
    output_framerate::OutputIdentity output;
    const void* backbuffer = nullptr;
    uint64_t guide_serial = 0;
    std::pair<uint64_t, uint64_t> recording;
    const void* marker = nullptr;
    uint64_t serial = 0;
    bool accepted = false;
    FenceRef retired_fence;
    uint64_t retired_value = 0;
    std::shared_ptr<submission::RecordingStatus> recording_status;
    bool rollback_recorded = false;
    std::vector<Write> writes;
  } native_color;
  struct ColourOverwrite {
    uint64_t guide_serial = 0;
    const void* backbuffer = nullptr;
    std::shared_ptr<submission::RecordingStatus> recording;
    submission::QueueOrderProof retired_order;
  };
  std::vector<ColourOverwrite> colour_overwrites;
};

enum class GuideSelection { CONSUME, OBSERVE_VIEW };
inline bool MatchesStandaloneDx12GuideRead(const PresentGuideSet& capture, const PresentStream& stream,
                                           IUnknown* queue, IUnknown* application_color,
                                           GuideSelection selection = GuideSelection::CONSUME);
inline PresentGuideSet* SelectStandaloneNativeGuides(const PresentStream& stream, IUnknown* color,
                                                   IUnknown* queue, bool d3d11, bool dlaa_source = false,
                                                   GuideSelection selection = GuideSelection::CONSUME);
inline bool OrderStandaloneDx12GuideRead(const PresentGuideSet& capture, ID3D12CommandQueue* queue);
#if defined(NR_NEXUS_DEV_CONTROL)
inline void TraceDx12GuideDecision(PresentStream& stream, ID3D12Resource* color, ID3D12CommandQueue* queue,
                                   const PresentGuideSet* selected, const char* consumer);
#endif

struct PresentRetired {
  IUnknown* object = nullptr;
  const void* key = nullptr;
  GpuLease lease;
  bool tracker_proof = false;
};

inline PresentRing present_ring;
inline PresentGuideSet present_guide_sets[kPresentGuideSets];
inline std::array<std::atomic<ID3D12GraphicsCommandList*>, kPresentGuideSets> standalone_copy_lists;
// The raw barrier hook first compares native pointers. Only a hit takes the
// runtime lock and checks the resource generation and the current SR version.
struct StandaloneSrWatch {
  std::atomic<ID3D12Resource*> native{nullptr};
  std::atomic<ID3D12Resource*> alias{nullptr};
  std::atomic<uintptr_t> identity{0};
  std::atomic_uint64_t extent{0};
  PresentGuideSet* target = nullptr;  // Stable slot, only under runtime_mutex.
  uint64_t serial = 0, generation = 0;
  StandaloneSrRead pending;
  bool Matches(ID3D12Resource* resource) const {
    return resource && (resource == native.load(std::memory_order_acquire)
        || resource == alias.load(std::memory_order_acquire)
        || reinterpret_cast<uintptr_t>(resource) == identity.load(std::memory_order_acquire));
  }
  void Reset() {
    extent.store(0, std::memory_order_release);
    native.store(nullptr, std::memory_order_release);
    alias.store(nullptr, std::memory_order_release);
    identity.store(0, std::memory_order_release);
    target = nullptr;
    pending = {};
  }
  bool MayWriteScene(ID3D12Resource* destination) const {
    const auto size = extent.load(std::memory_order_acquire);
    if (!size) return false;
    const auto desc = destination->GetDesc();
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.Width == (size >> 32)
        && desc.Height == static_cast<uint32_t>(size) && desc.SampleDesc.Count == 1;
  }
  void RecordWrite(ID3D12GraphicsCommandList* list, uint64_t resource_generation, int64_t window_begin_ns) {
    const auto operation = native_guide_queue::NextOperation();
    auto recording = submission::TrackSceneWrite(list, resource_generation, operation);
    if (!recording || resource_generation != generation || !target || target->serial != serial) return;
    auto& writes = target->dx12_sr_overwrites;
    if (target->captured_ns <= window_begin_ns || target->native_copy_tail.sealed) {
      writes.clear();
      return;
    }
    // Only the first overwrite on this recording can precede the final read.
    if (std::ranges::find(writes, recording, &submission::SceneOverwrite::recording) == writes.end()) {
      writes.push_back({std::move(recording), operation});
    }
  }
  void Watch(PresentGuideSet& capture, ID3D12Resource* output) {
    auto* resource = output;
    renodx::utils::directx::NativeFromReShadeProxy(&resource);
    // Worker lists may be closed before the SR callback. Adopt only an
    // unsubmitted read on another recording of the exact same resource.
    // HasOrderedSrRead still verifies the actual execution positions.
    const bool same = capture.sr_source.resource == identity.load(std::memory_order_relaxed)
        && generation == capture.sr_source.resource_generation;
    if (same && pending.returned_state == capture.dx12_sr_read.returned_state
        && pending.recording && pending.recording != capture.sr_recording
        && !pending.recording->submitted.load() && !pending.recording->closed.load()) {
      capture.dx12_sr_read = pending;
#if defined(NR_NEXUS_DEV_CONTROL)
      capture.dx12_sr_read.early = true;
#endif
    }
    pending = {};
    generation = capture.sr_source.resource_generation;
    capture.dx12_sr_overwrites = submission::PendingSceneOverwrites(generation, capture.sr_recording.get());
    target = &capture;
    serial = capture.serial;
    identity.store(capture.sr_source.resource, std::memory_order_release);
    alias.store(output, std::memory_order_release);
    native.store(resource, std::memory_order_release);
    extent.store((uint64_t{capture.output_width} << 32) | capture.output_height, std::memory_order_release);
  }
};
inline StandaloneSrWatch standalone_sr_watch;
// Writes can be recorded before the SR command and submitted after it.
// Preserve replayable recordings until the submission tracker retires them.
inline std::vector<StandaloneSceneWrite> standalone_scene_writes;
inline uint64_t present_capture_serial = 0;
// Live swapchain and device callbacks retire these streams. Process termination
// can hand the remaining streams to the OS before the CRT runs destructors.
inline auto present_streams_owner = std::make_unique<std::unordered_map<const void*, PresentStream>>();
inline auto& present_streams = *present_streams_owner;
inline uint64_t present_base_epoch_serial = 0;

struct OrdinaryPresentOwnerState {
  fg::xefg::OrdinaryPresentAttempt attempt;
  fg::xefg::OrdinaryPresentReceipt receipt;
  MonitorDelivery monitor_color;
  temporal_backend::AmdAnalysisUse monitor_amd_analysis;
  uint64_t monitor_configuration = 0;
  output_framerate::OutputIdentity output;
  uintptr_t swapchain = 0;
  uintptr_t backbuffer = 0;
  uintptr_t queue = 0;
  fg::xefg::OrdinaryPresentAccess event_access;
  uintptr_t sdk_owner = 0;
  uint64_t sdk_call = 0;
  uint64_t stock_host_turn = 0;
  bool pre_effects_full_color = false;
  bool off_recording = false;
  bool producer_conflict = false;

  bool AdmitsNativeDlaa() const noexcept {
    return pre_effects_full_color && output && queue != 0 && backbuffer != 0
           && event_access.allowed && event_access.context == 0 && !event_access.requires_off_turn
           && sdk_owner == 0 && sdk_call == 0 && !off_recording && !producer_conflict;
  }
};

inline std::unordered_map<const void*, OrdinaryPresentOwnerState> ordinary_present_attempts;
inline uint64_t ordinary_present_attempt_serial = 0;

inline present_frame_policy::Frame IndependentFgSpatialFrame(
    const PresentStream& stream, const PresentTarget& target, const OrdinaryPresentOwnerState* owner,
    uintptr_t backbuffer, uintptr_t queue, const D3D12_RESOURCE_DESC& color) {
  const auto& current = stream.temporal_source.pair.current;
  if (!stream.temporal_fg_owner || !target.temporal_fg_consumer || !stream.temporal_source_new
      || stream.temporal_source_pending || !target.temporal_native_current || !target.look_native_jitter_uv
      || target.warm_neutral_guides || !target.ordinary_attempt || owner == nullptr
      || target.domain != present_restore_scope::Domain::FINAL_PRESENT
      || owner->attempt != target.ordinary_attempt || !owner->AdmitsNativeDlaa()
      || owner->output != target.adaptive_output || owner->output != stream.application_output
      || !temporal_guides::Known(current) || current.output != owner->output
      || current.source.kind != present_frame_policy::SourceKind::APPLICATION
      || current.content != temporal_guides::Content::APPLICATION
      || target.temporal_source_generation != stream.temporal_epoch
      || target.temporal_source_sequence != current.source.sequence
      || owner->backbuffer != backbuffer || owner->queue != queue
      || target.temporal_visible.x != 0 || target.temporal_visible.y != 0
      || target.temporal_visible.width != color.Width || target.temporal_visible.height != color.Height) {
    return {};
  }
  return {.kind = present_frame_policy::SourceKind::APPLICATION, .source = current.source.source,
          .generation = stream.temporal_epoch, .sequence = current.source.sequence,
          .output_epoch = owner->output.generation};
}
inline thread_local std::vector<fg::xefg::OrdinaryPresentAttempt> ordinary_present_event_attempts;

inline std::unordered_map<reshade::api::effect_runtime*, uintptr_t> ordinary_present_effects_started;
inline void ConfigureOrdinaryPresentOwner();
inline void ResetPresentStreamHistory(PresentStream* stream, uint32_t reason);

// Caller holds runtime_mutex. Ending a color receipt has no GPU lifetime effect.
inline void InvalidateOrdinaryPresentAttemptsLocked(uintptr_t swapchain = 0, bool keep_native_dlaa = false) {
  if (swapchain == 0 && !keep_native_dlaa) ordinary_present_effects_started.clear();
  for (auto it = ordinary_present_attempts.begin(); it != ordinary_present_attempts.end();) {
    auto& [owner, state] = *it;
    if (swapchain != 0 && reinterpret_cast<uintptr_t>(owner) != swapchain
        && state.swapchain != swapchain && state.output.swapchain != swapchain) {
      ++it;
    } else if (keep_native_dlaa && state.AdmitsNativeDlaa()) {
      // NR has ended its own service. The current application color turn
      // still belongs to this window until the ordinary Present settles.
      state.receipt = {};
      state.monitor_color = {};
      state.monitor_amd_analysis = {};
      ++it;
    } else {
      it = ordinary_present_attempts.erase(it);
    }
  }
  std::erase_if(ordinary_present_event_attempts, [&](const auto& attempt) {
    const auto found = ordinary_present_attempts.find(reinterpret_cast<const void*>(attempt.owner));
    return found == ordinary_present_attempts.end() || found->second.attempt != attempt;
  });
}

inline bool OrdinaryOffSettlementPending(const OrdinaryPresentOwnerState& state) {
  if (state.sdk_call == 0 || !state.receipt.executed || state.off_recording
      || (state.receipt.call != state.sdk_call && state.stock_host_turn == 0)) {
    return false;
  }
  const auto current = fg::xefg::QueryOrdinaryPresent(state.swapchain, state.backbuffer, state.output);
  return current.owner == state.sdk_owner && current.call == state.sdk_call;
}

inline fg::xefg::OrdinaryPresentAttempt BeginOrdinaryPresentAttempt(
    reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
    const reshade::api::rect* source = nullptr, const reshade::api::rect* destination = nullptr,
    uint32_t dirty_rect_count = 0, const reshade::api::rect* dirty_rects = nullptr) {
  ConfigureOrdinaryPresentOwner();
  if (queue == nullptr || swapchain == nullptr || queue->get_device() != swapchain->get_device()
      || swapchain->get_device() == nullptr || swapchain->get_back_buffer_count() == 0) return {};
  const auto api = swapchain->get_device()->get_api();
  const bool d3d12 = api == reshade::api::device_api::d3d12;
  const bool dlaa_dx11 = api == reshade::api::device_api::d3d11
      && EffectiveNativeDlaaEnabled();
  if (!d3d12 && !dlaa_dx11 && (api != reshade::api::device_api::d3d11
      || !enabled.load(std::memory_order_relaxed) || !PresentHookServes())) return {};
  const auto backbuffer = swapchain->get_current_back_buffer();
  const auto native_backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
      reinterpret_cast<IUnknown*>(backbuffer.handle)));
  const auto native_swapchain = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
      reinterpret_cast<IUnknown*>(swapchain->get_native())));
  const auto output = output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain), backbuffer.handle);
  if (native_backbuffer == 0 || (!d3d12 && !output)) return {};
  bool full_region = source == nullptr && destination == nullptr && dirty_rect_count == 0;
  uintptr_t native_queue = 0;
  fg::xefg::OrdinaryPresentAccess access;
  if (d3d12) {
    const auto desc = reinterpret_cast<ID3D12Resource*>(backbuffer.handle)->GetDesc();
    const auto full_rect = [&](const reshade::api::rect* rect) {
      return rect != nullptr && rect->left == 0 && rect->top == 0 && rect->right > 0 && rect->bottom > 0
          && static_cast<uint64_t>(rect->right) == desc.Width && static_cast<uint32_t>(rect->bottom) == desc.Height;
    };
    full_region = (source == nullptr || full_rect(source)) && (destination == nullptr || full_rect(destination))
        && (dirty_rect_count == 0 || (dirty_rect_count == 1 && full_rect(dirty_rects)));
  }
  if (d3d12 || dlaa_dx11) {
    native_queue = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(queue->get_native())));
    access = fg::xefg::QueryOrdinaryPresent(native_swapchain, native_backbuffer, output);
  }
  RuntimeLock lock(runtime_mutex);
  if (const auto previous = ordinary_present_attempts.find(swapchain);
      previous != ordinary_present_attempts.end() && OrdinaryOffSettlementPending(previous->second)) {
    return {};
  }
  if (access.requires_off_turn && native_queue != 0) {
    const auto physical = output_framerate::MatchPresentColorOwner(output, native_backbuffer);
    if (physical && physical.swapchain == reinterpret_cast<uintptr_t>(swapchain)) {
      auto& stream = present_streams[swapchain];
      if (stream.ordinary_observed_face_owner != physical) {
        Microsoft::WRL::ComPtr<ID3D12Device> face;
        if (SUCCEEDED(reinterpret_cast<ID3D12Resource*>(backbuffer.handle)->GetDevice(IID_PPV_ARGS(&face)))
            && renodx::utils::directx::SameNativeObject(face.Get(), reinterpret_cast<IUnknown*>(queue->get_device()->get_native()))) {
          // This says which interface the ordinary color object exposes. A
          // completed recording is published separately after lawful NR work.
          stream.ordinary_observed_face_owner = physical;
          stream.ordinary_observed_face = std::move(face);
        }
      }
    }
  }
  const fg::xefg::OrdinaryPresentAttempt attempt{reinterpret_cast<uintptr_t>(swapchain), ++ordinary_present_attempt_serial};
  const bool full_pre_effects = full_region && std::ranges::none_of(ordinary_present_effects_started,
      [&](const auto& effect) { return effect.second == native_backbuffer; });
  const auto* turn = (d3d12 ? fg::xefg::CurrentOrdinaryOffPresent() : nullptr);
  const bool scoped_off = turn != nullptr && (native_backbuffer == turn->access.backbuffer
      || (turn->access.context == access.context && turn->access.owner == access.owner));
  if (scoped_off && (!fg::xefg::MatchesOrdinaryOffAccess(*turn, access)
      || native_queue != reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(turn->queue))
      || !fg::xefg::BindOrdinaryOffPresentAttempt(*turn, attempt,
          full_pre_effects ? "off_ordinary_attempt_without_color" : "off_pre_fx_full_color_unavailable"))) return {};
  ordinary_present_attempts[swapchain] = {.attempt = attempt, .monitor_configuration = configuration_generation.load(),
      .output = output, .swapchain = native_swapchain, .backbuffer = native_backbuffer, .queue = native_queue,
      .event_access = access,
      .sdk_owner = (scoped_off ? turn->access.owner : 0), .sdk_call = (scoped_off ? turn->access.call : 0),
      .stock_host_turn = (full_pre_effects && !scoped_off ? fg::xefg::StockOffSourceTurn(access, native_queue) : 0),
      .pre_effects_full_color = full_pre_effects, .off_recording = scoped_off && full_pre_effects};
  std::erase_if(ordinary_present_event_attempts, [&](const auto& previous) {
    const auto found = ordinary_present_attempts.find(reinterpret_cast<const void*>(previous.owner));
    return found == ordinary_present_attempts.end() || found->second.attempt != previous;
  });
  ordinary_present_event_attempts.push_back(attempt);
  return attempt;
}

// Called after the final NR write was submitted to this application's buffer.
inline void RememberOrdinaryMonitorColor(fg::xefg::OrdinaryPresentAttempt attempt,
                                        const output_framerate::OutputIdentity& output,
                                        const PresentNrColorWrite& written,
                                        const temporal_backend::AmdAnalysisUse& amd_analysis = {}) {
  if (!attempt || !output || output.view != 0 || written.pass_count == 0) return;
  const auto owner = ordinary_present_attempts.find(reinterpret_cast<const void*>(attempt.owner));
  if (owner == ordinary_present_attempts.end() || owner->second.attempt != attempt
      || owner->second.output != output || !owner->second.pre_effects_full_color) return;
  const auto configuration = configuration_generation.load();
  if (owner->second.monitor_configuration != configuration) return;
  const auto group = RequestedStagePlan().At(stage_plan::Stage::PRESENT);
  if (written.pass_begin != group.begin || written.pass_count != group.count) return;
  owner->second.monitor_color = {.output = output, .configuration = configuration,
      .reset_epoch = history_reset_epoch.load(),
      .frame = {.kind = present_frame_policy::SourceKind::APPLICATION, .source = output.swapchain,
          .generation = output.generation, .sequence = attempt.serial, .output_epoch = output.generation,
          .pass_begin = written.pass_begin, .pass_count = written.pass_count},
      .consumer = MonitorConsumer::DXGI, .motion_source = written.motion_source};
  owner->second.monitor_amd_analysis = (written.motion_source == temporal_backend::MotionSourceDx12::AMD_ESTIMATED
      ? amd_analysis : temporal_backend::AmdAnalysisUse{});
}

inline void ObserveOrdinaryPresentEffects(reshade::api::effect_runtime* runtime, bool started) {
  if (runtime == nullptr || runtime->get_device() == nullptr
      || runtime->get_device()->get_api() != reshade::api::device_api::d3d12) return;
  RuntimeLock lock(runtime_mutex);
  if (!started) {
    ordinary_present_effects_started.erase(runtime);
    return;
  }
  if (runtime->get_back_buffer_count() == 0) return;
  const auto backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
      reinterpret_cast<IUnknown*>(runtime->get_current_back_buffer().handle)));
  if (backbuffer != 0) ordinary_present_effects_started[runtime] = backbuffer;
}

inline void EndOrdinaryPresentAttempt(fg::xefg::OrdinaryPresentAttempt attempt, HRESULT status = S_OK) noexcept {
  if (!attempt) return;
  RuntimeLock lock(runtime_mutex);
  const auto found = ordinary_present_attempts.find(reinterpret_cast<const void*>(attempt.owner));
  if (found != ordinary_present_attempts.end() && found->second.attempt == attempt) {
    const auto* turn = fg::xefg::CurrentOrdinaryOffPresent();
    if ((turn != nullptr && found->second.sdk_call != 0
         && found->second.sdk_owner == turn->access.owner && found->second.sdk_call == turn->access.call)
        || OrdinaryOffSettlementPending(found->second)) return;
    if (status != S_OK) {
      if (const auto stream = present_streams.find(reinterpret_cast<const void*>(attempt.owner));
          stream != present_streams.end() && stream->second.dlaa.owner_attempt == attempt.serial) {
        auto& dlaa = stream->second.dlaa;
        dlaa.accepted = dlaa.written = false;
        stream->second.dlaa_amd_analysis = {};
        if (dlaa.output != nullptr) dlaa.output->edit.Reset();
      }
    }
    if (status != S_OK && found->second.receipt.executed) {
      if (const auto stream = present_streams.find(reinterpret_cast<const void*>(attempt.owner)); stream != present_streams.end()
          && (!stream->second.ordinary_color.attempt || stream->second.ordinary_color.attempt == attempt)) {
        ResetPresentStreamHistory(&stream->second, kResetRecovery);
        if (stream->second.ordinary_color.attempt == attempt) {
          stream->second.ordinary_color.group_complete = false;
        }
      }
    }
    ordinary_present_attempts.erase(found);
  }
  std::erase(ordinary_present_event_attempts, attempt);
}

inline fg::xefg::OrdinaryPresentAttempt CurrentOrdinaryPresentAttempt(const void* swapchain) {
  const auto found = std::find_if(ordinary_present_event_attempts.rbegin(), ordinary_present_event_attempts.rend(),
      [&](const auto& attempt) { return attempt.owner == reinterpret_cast<uintptr_t>(swapchain); });
  return found != ordinary_present_event_attempts.rend() ? *found : fg::xefg::OrdinaryPresentAttempt{};
}

// ReShade finish_present does not expose HRESULT. This callback is the known
// application chain's real Present return, not the internal generated Present.
inline void ResolveOrdinaryMonitorColor(fg::xefg::OrdinaryPresentAttempt attempt, HRESULT result) noexcept {
  if (result != S_OK || CurrentOrdinaryPresentAttempt(reinterpret_cast<const void*>(attempt.owner)) != attempt) return;
  RuntimeLock lock(runtime_mutex);
  const auto* key = reinterpret_cast<const void*>(attempt.owner);
  const auto owner = ordinary_present_attempts.find(key);
  if (owner == ordinary_present_attempts.end() || owner->second.attempt != attempt) return;
  const auto stream = present_streams.find(key);
  if (stream != present_streams.end() && stream->second.dlaa.owner_attempt == attempt.serial
      && output_framerate::IsCurrentOutput(owner->second.output)) {
    stream->second.dlaa.accepted = stream->second.dlaa.written;
    stream->second.dlaa_amd_analysis = (stream->second.dlaa.accepted
        ? stream->second.prepared_dlaa_amd_analysis : temporal_backend::AmdAnalysisUse{});
    if (stream->second.dlaa.accepted) {
      stream->second.dlaa.accepted_ns = SteadyNowNs();
    }
  }
  auto receipt = std::exchange(owner->second.monitor_color, {});
  const auto amd_analysis = std::exchange(owner->second.monitor_amd_analysis, {});
  if (receipt.consumer == MonitorConsumer::NONE || !output_framerate::IsCurrentOutput(receipt.output)
      || receipt.configuration != configuration_generation.load() || receipt.reset_epoch != history_reset_epoch.load()
      || output_framerate::NativeMode(receipt.output).value_or(0) != 0) return;
  if (stream != present_streams.end()) {
    AcceptMonitorDelivery(&stream->second.ordinary_monitor_delivery, receipt, SteadyNowNs());
    stream->second.ordinary_nr_amd_analysis = amd_analysis;
  }
}

inline fg::xefg::OrdinaryPresentAttempt FindOrdinaryPresentAttempt(uintptr_t swapchain, uintptr_t backbuffer) noexcept {
  RuntimeLock lock(runtime_mutex);
  fg::xefg::OrdinaryPresentAttempt attempt;
  for (const auto& [owner, state] : ordinary_present_attempts) {
    if ((backbuffer != 0 && state.backbuffer != backbuffer)
        || (backbuffer == 0 && state.swapchain != swapchain && state.output.swapchain != swapchain)) continue;
    if (attempt) return {};
    attempt = state.attempt;
  }
  return attempt;
}

// Snapshot while this private generation is still open. The tracker exposes
// its first reservation separately; a later ring Signal cannot repair it.
inline void SnapshotOrdinaryPresentProof(fg::xefg::OrdinaryPresentReceipt* receipt) {
  std::vector<submission::RecordingBlocker> recordings;
  submission::InspectRecordedWork([&](uint64_t list, uint64_t generation, const submission::Generation&) {
    return receipt->submission.recording == std::pair{list, generation};
  }, &recordings);
  if (recordings.size() != 1) return;
  const auto& recording = recordings.front();
  const auto& first = recording.first_submission;
  receipt->first_execute = recording.first_execute;
  receipt->first_state = first.state;
  receipt->first_fence = reinterpret_cast<uintptr_t>(first.fence.fence);
  receipt->first_value = first.value;
  receipt->first_completed_value = first.completed_value;
  const auto healthy = [](const submission::SubmissionFact& fact) {
    return fact.value != 0 && (fact.state == submission::SubmissionProofState::kInFlight
        || fact.state == submission::SubmissionProofState::kComplete);
  };
  receipt->proofs_healthy = recording.first_execute != 0 && recording.unreserved_submissions == 0
      && healthy(first) && !recording.submissions.empty()
      && std::ranges::all_of(recording.submissions, healthy);
  receipt->proofs_complete = receipt->proofs_healthy && std::ranges::all_of(recording.submissions, [](const auto& fact) {
    return fact.state == submission::SubmissionProofState::kComplete;
  });
}

// The ring still owns this fence. Copy completion facts before it is released;
// no receipt retains the fence or extends allocator/resource residency.
inline void RefreshOrdinaryPresentCompletionLocked() {
  if (present_ring.fence == nullptr) return;
  const auto completed = present_ring.fence->GetCompletedValue();
  for (auto& [_, state] : ordinary_present_attempts) {
    auto& receipt = state.receipt;
    if (receipt.submission.fence != reinterpret_cast<uintptr_t>(present_ring.fence)) continue;
    receipt.submission.completed_value = completed;
    if (completed == UINT64_MAX) {
      receipt.proofs_healthy = false;
    } else if (receipt.proofs_healthy && receipt.submission.signaled && completed >= receipt.submission.fence_value) {
      receipt.proofs_complete = true;
    }
  }
}

// Recording order cannot prove which BB write executes last. Retain each
// generation so its actual queue receipt can order it against the owned color.
inline void ObserveOrdinaryPresentProducerLocked(const void* output, ID3D12GraphicsCommandList* list) {
  for (auto& [_, state] : ordinary_present_attempts) {
    if (state.receipt.executed && state.backbuffer == reinterpret_cast<uintptr_t>(output)) {
      state.producer_conflict = true;
    }
  }
  for (auto& [_, stream] : present_streams) {
    const uint64_t ordinary_version = (stream.ordinary_color.backbuffer == reinterpret_cast<uintptr_t>(output)
        ? stream.ordinary_color_guide_serial : 0);
    const bool native_write = stream.native_color.backbuffer == output && !stream.native_color.writes.empty();
    const uint64_t native_version = (native_write ? stream.native_color.guide_serial : 0);
    std::erase_if(stream.colour_overwrites, [&](const auto& write) {
      return (!(write.guide_serial == stream.ordinary_color_guide_serial
                    && write.backbuffer == reinterpret_cast<const void*>(stream.ordinary_color.backbuffer))
                 && !(write.guide_serial == stream.native_color.guide_serial && write.backbuffer == stream.native_color.backbuffer))
          || (write.recording->closed.load() && !write.recording->submitted.load());
    });
    std::shared_ptr<submission::RecordingStatus> recording;
    for (const auto [version, owned] : {std::pair{ordinary_version, ordinary_version != 0}, std::pair{native_version, native_write}}) {
      if (!owned) continue;
      if (recording == nullptr) {
        recording = submission::ObserveRecording(list);
      }
      if (std::ranges::none_of(stream.colour_overwrites, [&](const auto& write) {
            return write.guide_serial == version && write.backbuffer == output && write.recording == recording;
          })) {
        stream.colour_overwrites.push_back({.guide_serial = version, .backbuffer = output, .recording = recording});
        submission::TrackUse(list, output, submission::UseKind::kOutputColor, {.resource = output, .subresource = 0});
        submission::TrackUse(list, recording.get());
      }
    }
  }
}

// The raw detours only inspect the specific native lists that carry an
// open SR-to-backbuffer proof. Unrelated draws never enter runtime_mutex.
inline bool IsPresentSourceList(ID3D12GraphicsCommandList* list) {
  return list != nullptr && !SuppressCommandStateObservation()
      && std::ranges::any_of(present_source_lists, [list](const auto& watched) {
           return watched.load(std::memory_order_acquire) == list;
         });
}

inline bool IsStandaloneCopyList(ID3D12GraphicsCommandList* list) {
  return list != nullptr && !SuppressCommandStateObservation()
      && std::ranges::any_of(standalone_copy_lists, [list](const auto& watched) {
           return watched.load(std::memory_order_acquire) == list;
         });
}

inline void ClearStandaloneCopy(PresentGuideSet* capture) {
  standalone_copy_lists[capture - present_guide_sets].store(nullptr, std::memory_order_release);
  capture->native_copy_tail = {};
}

inline void ClearPresentSource(PresentGuideSet* set, bool forget_output = false) {
  if (forget_output && set->serial == 0) {
    const output_framerate::SourceIdentity source{.handle = reinterpret_cast<uintptr_t>(set->source_handle),
        .generation = set->base_frame.source_generation,
        .device = reinterpret_cast<uintptr_t>(set->device_identity),
        .resource = reinterpret_cast<uintptr_t>(set->base_frame.source),
        .resource_generation = set->base_frame.source_resource_generation};
    output_framerate::ForgetSourceOutput(source.handle, &source);
  }
  present_source_lists[set - present_guide_sets].store(nullptr, std::memory_order_release);
  set->base_frame = {};
}

inline void ReleasePresentQueueOrder() {
  observed_present_queue.store(nullptr, std::memory_order_release);
  present_queue_order.store({}, std::memory_order_release);
}

inline bool WantsPresentBaseFrames() {
  return enabled.load(std::memory_order_relaxed)
      && hook_point.load(std::memory_order_relaxed) == kHookPresent
      && edit_reuse_enabled.load(std::memory_order_relaxed)
      && present_frames.load(std::memory_order_relaxed) == 1
      && stack_passes.load(std::memory_order_relaxed) == 1;
}

inline bool ObservesPresentBaseFrames() {
  return enabled.load(std::memory_order_relaxed)
      && hook_point.load(std::memory_order_relaxed) == kHookPresent;
}

inline bool ObservesAdaptiveSourceDelivery() {
  const auto hook = hook_point.load(std::memory_order_relaxed);
  if (!enabled.load(std::memory_order_relaxed) || !nr_adaptive_enabled.load(std::memory_order_relaxed)
      || (hook != kHookRender && hook != kHookUpscaled)) return false;
  const auto plan = RequestedStagePlan();
  return plan.valid && !plan.mixed && plan.group_count == 1;
}
// One observed FG-only stream. Interleaved identities restart admission;
// equal-size views remain ambiguous until exactly one swapchain matches.
// Only identity comparisons use these pointers, under runtime_mutex.
struct AutoFgObservation {
  const void* device = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  // Concrete, as the pre-FG owner matcher compares it: a same-size window
  // in another format (HDR10 beside SDR) is not this frame's stream.
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint64_t evaluates = 0;
  int64_t last_ns = 0;
  const void* swapchain = nullptr;
};
inline AutoFgObservation auto_fg_observation;
// Last admitted owner for a nonblocking Present observation. It is compared
// only; RunPresentPath revalidates the locked state before recording work.
inline std::vector<PresentRetired> present_retired;
// Under runtime_mutex: an evaluate fallback episode is logged once.
inline bool present_fallback_episode = false;
// Inline fallback may already be recorded for a future presented image.
// Resuming presents or clearing the starvation counter does not prove that
// image is untouched. F5 must establish a new bypassed frame first.
inline bool present_inline_fallback_pending = false;
inline uint32_t present_logged_lines = 0;

// runtime_mutex; one bounded handoff per target, never a frame scheduler.
inline const char* mixed_present_status = "disabled";
inline uint64_t mixed_present_submitted = 0;
inline uint64_t mixed_present_rejected = 0;
inline uint64_t mixed_present_copy_serial = 0;
inline uint64_t mixed_present_write_serial = 0;
inline FenceRef mixed_present_last_fence;
inline uint64_t mixed_present_last_value = 0;

inline void LogPresent(reshade::log::level level, const std::string& message) {
  if (present_logged_lines >= kPresentLogCap) return;
  ++present_logged_lines;
  Log(level, "Present hook point: " + message
                 + (present_logged_lines == kPresentLogCap
                        ? " (further Present hook point lines are not logged)"
                        : ""));
}

// Caller holds runtime_mutex.  Retirement, like every other addon object:
// released once the tracker proves no recording can reach it.
template <typename T>
inline void RetirePresentResource(T** resource) {
  if (*resource == nullptr) return;
  present_retired.push_back(
      {*resource, *resource, AcquireGpuLease(),
       queue_tracking_active.load(std::memory_order_relaxed)});
  *resource = nullptr;
}

namespace native_renderer {
// A recording may outlive both the SDK consumer and the active Present
// path. Retire the private images with that recording's other resources.
inline void ReleaseSnapshots() {
  std::unique_lock recordings(list_mutex);
  has_renderer.store(false, std::memory_order_release);
  {
    std::shared_lock lock(device_mutex);
    for (const auto& [_, owner] : devices) owner->requested.store(0, std::memory_order_release);
  }
  lists.clear();
  std::lock_guard lock(pool_mutex);
  published.reset();
  watched_h = watched_b = 0;
  for (auto& slot : pool) {
    if (!slot) continue;
    slot->current = false;
    auto* scene = slot->scene.Detach();
    auto* ui = slot->ui.Detach();
    RetirePresentResource(&scene);
    RetirePresentResource(&ui);
    slot.reset();
  }
}
}  // namespace native_renderer

inline void DrainPresentRetired() {
  for (auto it = present_retired.begin(); it != present_retired.end();) {
    if (it->tracker_proof ? submission::ResourceReleasable(it->key)
                          : !it->lease.empty()
                                && QueryGpuLease(it->lease) != GpuLeaseState::kPending) {
      it->object->Release();
      it = present_retired.erase(it);
    } else {
      ++it;
    }
  }
}

// Our own queue signal follows every submission, including any guide waits.
// A removed device cannot execute the recording again. Caller holds
// runtime_mutex, which keeps the ring and its submitted value together.
inline bool SealPresentEditor() {
  if (present_ring.editor_fence == nullptr) return present_ring.unfenced_editor == 0;
  const auto completed = present_ring.editor_fence->GetCompletedValue();
  if (completed >= present_ring.recovered_editor) {
    present_ring.recovered_editor = 0;
  }
  if (present_ring.unfenced_editor == 0) return true;
  if (completed < present_ring.unfenced_editor) {
    if (FAILED(present_ring.editor->Signal(present_ring.editor_fence.Get(), present_ring.unfenced_editor))) return false;
    // A real queued signal can be consumed now, but does not retire the
    // old ownership or the shared workset until it actually completes.
    present_ring.recovered_editor = present_ring.unfenced_editor;
  }
  present_ring.unfenced_editor = 0;
  return true;
}

inline bool PresentRingComplete() {
  if (!SealPresentEditor()) return false;
  if (present_ring.fence == nullptr ? present_ring.submitted != 0
                                   : present_ring.fence->GetCompletedValue() < present_ring.submitted) return false;
  if (present_ring.editor_fence == nullptr) return true;
  return std::ranges::all_of(present_ring.slots, [](const PresentSlot& slot) {
    return slot.private_edit.Reusable(present_ring.editor_fence.Get());
  });
}

// Default retirement polls. An explicit Provider handoff may wait once for
// this owner's submitted work. A timeout keeps the entire ring and guide
// read values intact, and later attempts poll until GPU completion.
// Caller holds runtime_mutex.
inline bool ReleasePresentRing(bool wait_for_handoff = false) {
  RefreshOrdinaryPresentCompletionLocked();
  // This pool always resets a slot before recording its next submission.
  // Retiring it ends future replay now; the fence still owns every in-flight
  // reference and must complete before any list or allocator is released.
  for (PresentSlot& slot : present_ring.slots) {
    submission::DiscardOwnedRecording(slot.list, submission::RecordingOwner::kOrdinaryPresent);
  }
  if (!PresentRingComplete() && wait_for_handoff && !present_ring.handoff_wait_timed_out) {
    const auto started_ns = SteadyNowNs();
    const auto before = present_ring.fence != nullptr ? present_ring.fence->GetCompletedValue() : 0;
    std::vector<submission::RecordingBlocker> blockers;
    submission::InspectRecordedWork([](uint64_t, uint64_t, const auto& generation) {
      return generation.owner == submission::RecordingOwner::kOrdinaryPresent;
    }, &blockers);
    LogRecordedWorkBlockers("ordinary Present handoff before wait", blockers);
    if (present_ring.fence != nullptr) {
      if (HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (SUCCEEDED(present_ring.fence->SetEventOnCompletion(present_ring.submitted, event))) {
          WaitForSingleObject(event, kPresentSlotWaitMs);
        }
        CloseHandle(event);
      }
    }
    present_ring.handoff_wait_timed_out = !PresentRingComplete();
    std::ostringstream message;
    message << "ordinary Present handoff wait: queue=" << present_ring.queue << ", fence=" << present_ring.fence
            << ", required=" << present_ring.submitted << ", completed_before=" << before
            << ", completed_after=" << (present_ring.fence != nullptr ? present_ring.fence->GetCompletedValue() : 0)
            << ", duration_ms=" << (SteadyNowNs() - started_ns) / 1e6
            << ", timed_out=" << present_ring.handoff_wait_timed_out;
    Log(reshade::log::level::info, message.str());
  }
  RefreshOrdinaryPresentCompletionLocked();
  if (!PresentRingComplete()) return false;
  for (PresentSlot& slot : present_ring.slots) {
    if (slot.list != nullptr) submission::OnCommandListDestroyed(slot.list);
    ReleaseCom(slot.list);
    ReleaseCom(slot.allocator);
    if (slot.control_mask_depth_proof_value != nullptr) {
      slot.control_mask_depth_proof->Unmap(0, nullptr);
    }
    ReleaseCom(slot.control_mask_depth_proof);
    slot.temporal.reset();
    slot.temporal_guide_read.reset();
    slot.temporal_output = {};
  }
  for (auto& [_, stream] : present_streams) {
    stream.private_edit = nullptr;
    stream.last_private_edit_value = 0;
  }
  ReleaseCom(present_ring.fence);
  ReleaseCom(present_ring.queue);
  ReleaseCom(present_ring.device);
  present_ring = {};
  // The fence the sets' read values name is gone with it.
  for (PresentGuideSet& set : present_guide_sets) set.read_value = 0;
  return true;
}

// Caller holds runtime_mutex.
inline bool EnsurePresentRing(ID3D12Device* face) {
  if (present_ring.device == face && present_ring.fence != nullptr) return true;
  if (!ReleasePresentRing()) return false;
  // RENODX_NR_TEST_FAIL_PRESENT_RING=<n>: the first n builds fail, so the
  // lane that covers the fallback (present_switch) can produce it.
  static uint32_t test_failures_left = [] {
    char buffer[16] = {};
    size_t length = 0;
    if (getenv_s(&length, buffer, sizeof(buffer), "RENODX_NR_TEST_FAIL_PRESENT_RING") != 0
        || length == 0) {
      return 0u;
    }
    return static_cast<uint32_t>(strtoul(buffer, nullptr, 10));
  }();
  bool built = test_failures_left == 0;
  if (!built) --test_failures_left;
  built = built
      && SUCCEEDED(face->CreateFence(
          0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&present_ring.fence)));
  for (PresentSlot& slot : present_ring.slots) {
    built = built
        && SUCCEEDED(face->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
        && SUCCEEDED(face->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator, nullptr,
            IID_PPV_ARGS(&slot.list)))
        && SUCCEEDED(slot.list->Close());
  }
  if (!built) {
    ReleasePresentRing();
    LogPresent(reshade::log::level::error,
               "the present command list ring could not be created");
    return false;
  }
  face->AddRef();
  present_ring.device = face;
  // A rebuild waits for the old ring, so more than one per device is a cost
  // worth seeing in a field log.
  static uint32_t builds = 0;
  LogPresent(reshade::log::level::info,
             "present command list ring built (" + std::to_string(++builds) + ")");
  return true;
}

// The stream's history restarts: its guides changed source (captured <->
// neutral), so the model's previous frame is not the one they describe.
inline void ResetPresentStreamHistory(PresentStream* stream, uint32_t reason = kResetRecovery) {
  present_history_resets.fetch_add(1, std::memory_order_relaxed);
  for (const bool neutral : {false, true}) {
    if (const auto feature = features.find(stream->Handle(neutral)); feature != features.end()) {
      for (NrFeatureSlot& slot : feature->second.slots) {
        slot.pending_reset = true;
        slot.pending_reset_reasons |= reason;
      }
    }
  }
}

inline bool WarmPresentBindingLive(ID3D12Device* face) {
  return face != nullptr && face == direct_device && original_nr_init_generation != 0
      && direct_load_state == DirectLoadState::Ready && parameter_runtime_ready
      && !direct_runtime_failed && !control_mask_use_core_context.load() && CurrentOriginalNrApi();
}

inline bool WarmPresentModelOnBinding(const NrFeatureSlot& slot) {
  const bool runtime_allocator = direct_api.allocate != nullptr && direct_api.destroy != nullptr;
  const auto destroy = (runtime_allocator ? direct_api.destroy : bridge::DestroyOwnedParameters);
  return !slot.via_core && slot.original_nr_init_generation == original_nr_init_generation
      && slot.evaluate_feature == direct_api.evaluate && slot.release_feature == direct_api.release
      && slot.destroy_parameters == destroy;
}

inline bool WarmPresentColorConfigured() {
  return hook_point.load() == kHookPresent
      && RequestedStagePlan().At(stage_plan::Stage::PRESENT).count == 2
      && !nr_adaptive_enabled.load() && !control_mask_enabled.load() && !edit_reuse_enabled.load();
}

inline bool WarmPresentColorEligible(const PresentTarget& target) {
  return WarmPresentColorConfigured() && !target.d3d11_bridge
      && target.stage_execution_plan == nullptr && !target.native_fg_inputs && !target.native_prefg_resolution_pair
      && WarmPresentBindingLive(direct_device);
}

inline bool WarmPresentColorCurrent(const WarmPresentColor& warm, const output_framerate::OutputIdentity& owner,
                                    const PresentTarget& target, uint32_t width, uint32_t height) {
  return warm.owner == owner && warm.image == direct_api.module && warm.face == direct_device
      && warm.context_generation == original_nr_init_generation
      && warm.configuration == configuration_generation.load()
      && warm.format == target.swapchain_format && warm.hdr_mode == target.hdr_mode
      && warm.units.encoding == target.units.encoding && warm.units.absolute == target.units.absolute
      && warm.units.unit_nits == target.units.unit_nits && warm.units.bt2020 == target.units.bt2020
      && warm.width == width && warm.height == height && warm.depth_setting == depth_mode.load();
}

inline bool SharesWarmPresentRuntime(const PresentTarget& target, uintptr_t backbuffer, uint32_t width, uint32_t height) {
  if (backbuffer == 0 || !WarmPresentColorEligible(target)) return false;
  const auto owner = output_framerate::MatchPresentColorOwner(target.adaptive_output, backbuffer);
  if (!owner || owner.swapchain != target.swapchain_identity) return false;
  const auto entry = present_streams.find(reinterpret_cast<const void*>(owner.swapchain));
  if (entry == present_streams.end()) return false;
  const auto& warm = entry->second.warm_color;
  if (!warm.signed_group) return false;
  if (target.adaptive_output.view != 0) {
    const auto live_context = warm.xefg_context.lock();
    if (reinterpret_cast<uintptr_t>(live_context.get()) != target.adaptive_output.view) return false;
  }
  return WarmPresentColorCurrent(warm, owner, target, width, height);
}

inline bool EnsureOrdinaryPresentRing(ID3D12Resource* backbuffer, IUnknown* game_device) {
  if (backbuffer == nullptr) return false;
  if (direct_device != nullptr && !direct_api.private_instance
      && (direct_device == game_device || renodx::utils::directx::SameNativeObject(direct_device, game_device))) {
    // runtime_mutex keeps the signed binding alive. The ring takes its own
    // reference only when it builds; a frame need not lock the host's device map.
    return EnsurePresentRing(direct_device);
  }
  Microsoft::WRL::ComPtr<ID3D12Device> face;
  return SUCCEEDED(backbuffer->GetDevice(IID_PPV_ARGS(&face))) && EnsurePresentRing(face.Get());
}

inline bool WarmPresentSlotContractMatches(const NrFeatureSlot& slot, uint32_t pass,
    const FeatureState& guide, const PresentTarget& target, uint32_t width, uint32_t height) {
  const auto group = RequestedStagePlan().At(stage_plan::Stage::PRESENT);
  const auto flags = NrCreateFlags(guide.create_flags, target.hdr_mode != 0);
  const uint32_t logical_pass = group.begin + pass;
  const auto override_preset = (logical_pass == 0 ? 0u : pass_preset[logical_pass - 1].load());
  const auto chosen = nr_model::ResolvePreset(override_preset == 0 ? preset.load() : override_preset, 0,
                                              direct_runtime_requirements.dual_models);
  uint32_t work_width = 0, work_height = 0;
  ComputeNrWorkingResolution(width, height, guide.input_width, guide.input_height, work_width, work_height,
      PresentResolutionPairAllowed(target) ? logical_pass : group.begin);
  return slot.handle != nullptr && slot.parameters != nullptr && !slot.failed && WarmPresentModelOnBinding(slot)
      && slot.configuration_generation == configuration_generation.load() && slot.nr_hdr_mode == target.hdr_mode
      && slot.nr_preset == chosen && slot.nr_create_flags == flags
      && slot.create_input_width == work_width && slot.create_input_height == work_height
      && slot.create_output_width == work_width && slot.create_output_height == work_height;
}

inline bool WarmPresentCreationReady(NrFeatureSlot* slot, ID3D12GraphicsCommandList* list) {
  if (slot->creation_completed) return true;
  const auto& creation = slot->creation_recording;
  if (creation != nullptr && (slot->preparation_recording == nullptr || slot->preparation_recording == creation)
      && submission::ExactOwnedRecordingCompleted(*creation, std::array<const void*, 2>{slot->handle, slot->parameters})) {
    slot->preparation_recording.reset();
    slot->creation_completed = true;
    return true;
  }
  if (slot->preparation_recording == nullptr) {
    slot->preparation_recording = creation;
  }
  return slot->preparation_recording != nullptr && NrModelPreparationReady(slot, list);
}

inline bool WarmPresentSlotsMatch(const PresentStream& owner, ID3D12GraphicsCommandList* list,
                                  const FeatureState& guide, const PresentTarget& target,
                                  uint32_t width, uint32_t height) {
  const auto feature = features.find(owner.Handle());
  if (feature == features.end()) return false;
  for (uint32_t pass = 0; pass < 2; ++pass) {
    auto& slot = feature->second.slots[pass];
    if (!WarmPresentSlotContractMatches(slot, pass, guide, target, width, height)
        || !WarmPresentCreationReady(&slot, list)) return false;
  }
  return true;
}

using WarmPresentQueueWaits = std::vector<std::pair<FenceRef, uint64_t>>;

// Only our own non-replayable recordings that touched this exact group may
// opt into a dependency. In-flight, unrelated output writers remain conflicts.
inline bool ProveWarmPresentQueueOrder(const PresentStream& owner, std::span<const submission::OutputUse> outputs,
    const std::pair<uint64_t, uint64_t>& recording, ID3D12Fence* queue_fence, WarmPresentQueueWaits* waits) {
  waits->clear();
  const auto found = features.find(owner.Handle());
  if (found == features.end()) return submission::OutputWriteOrdered(outputs, recording, queue_fence);
  const auto& feature = found->second;
  const auto& first = feature.slots[0];
  const auto& second = feature.slots[1];
  const auto belongs_to_group = [&](const submission::ResourceUse& use) {
    return use.kind == submission::UseKind::kProvider && use.object != nullptr
        && (use.object == first.handle || use.object == second.handle
            || use.object == first.parameters || use.object == second.parameters);
  };
  const auto shared_gpu_objects = std::array<const void*, 7>{feature.norm.commit,
      first.look_history.buffers[0], first.look_history.buffers[1],
      second.look_history.buffers[0], second.look_history.buffers[1],
      owner.warm_neutral_guides.motion, owner.warm_neutral_guides.depth};
  std::vector<submission::RecordingBlocker> blockers;
  const auto work = submission::InspectRecordedWork([&](uint64_t identity, uint64_t generation,
      const submission::Generation& live) {
    if (std::pair{identity, generation} == recording) return false;
    return std::ranges::any_of(live.classified_uses, [&](const submission::ResourceUse& use) {
      return belongs_to_group(use)
          || (use.object != nullptr && std::ranges::find(shared_gpu_objects, use.object) != shared_gpu_objects.end())
          || std::ranges::any_of(outputs, [&](const auto& output) { return submission::OutputUseConflicts(use, output); });
    });
  }, &blockers, queue_fence);
  if (work == submission::RecordedWork::kComplete) return true;
  if (queue_fence == nullptr || submission::list_identity_fallbacks.load(std::memory_order_relaxed) != 0) return false;
  for (const auto& prior : blockers) {
    if ((prior.owner != submission::RecordingOwner::kOrdinaryPresent && prior.owner != submission::RecordingOwner::kXeFg)
        || prior.close_reason != submission::CloseReason::kOwnerDiscarded || prior.first_execute == 0
        || prior.unreserved_submissions != 0 || prior.submissions.size() != 1
        || !std::ranges::any_of(prior.uses, belongs_to_group)) return false;
    const auto& proof = prior.submissions.front();
    if (proof.state == submission::SubmissionProofState::kComplete) continue;
    if (proof.state != submission::SubmissionProofState::kInFlight || proof.fence.empty() || proof.value == 0) return false;
    if (proof.fence.fence == queue_fence) continue;
    const auto existing = std::ranges::find_if(*waits, [&](const auto& wait) { return wait.first.fence == proof.fence.fence; });
    if (existing == waits->end()) waits->emplace_back(proof.fence, proof.value);
    else existing->second = std::max(existing->second, proof.value);
  }
  return true;
}

inline bool EnqueueWarmPresentQueueWaits(ID3D12CommandQueue* queue, const WarmPresentQueueWaits& waits) {
  return std::ranges::all_of(waits, [&](const auto& wait) {
    return SUCCEEDED(queue->Wait(wait.first.fence, wait.second));
  });
}

inline WarmPresentColor DescribeWarmPresentColor(const PresentStream& stream, const output_framerate::OutputIdentity& owner,
    const PresentTarget& target, const FeatureState& guide, uint32_t width, uint32_t height,
    bool xefg, bool real_guides, bool complete, const fg::FrameInput* delivery = nullptr,
    const std::shared_ptr<const void>& context = {}) {
  const auto& previous = stream.warm_color;
  const bool current = WarmPresentColorCurrent(previous, owner, target, width, height);
  const bool new_layout = real_guides && complete;
  const bool keep_layout = current && previous.has_real_layout && !new_layout;
  auto xefg_context = (current ? previous.xefg_context : std::weak_ptr<const void>{});
  if (delivery != nullptr) {
    xefg_context = context;
  }
  return {
      .owner = owner, .image = direct_api.module, .face = direct_device,
      .context_generation = original_nr_init_generation, .xefg_context = std::move(xefg_context),
      .configuration = configuration_generation.load(),
      .format = target.swapchain_format, .units = target.units, .hdr_mode = target.hdr_mode,
      .width = width, .height = height,
      .guide_width = (keep_layout ? previous.guide_width : guide.input_width),
      .guide_height = (keep_layout ? previous.guide_height : guide.input_height),
      .motion_x = (keep_layout ? previous.motion_x : guide.motion_x), .motion_y = (keep_layout ? previous.motion_y : guide.motion_y),
      .depth_x = (keep_layout ? previous.depth_x : guide.depth_x), .depth_y = (keep_layout ? previous.depth_y : guide.depth_y),
      .flags = (keep_layout ? previous.flags : guide.create_flags), .depth_setting = depth_mode.load(),
      .signed_group = xefg || (current && previous.signed_group && target.original_signed_runtime),
      .xefg = xefg, .real_guides = real_guides, .has_real_layout = new_layout || keep_layout,
      .complete = complete, .delivery_frame = delivery != nullptr ? delivery->application_frame : 0,
      .delivery_epoch = delivery != nullptr ? delivery->epoch : 0,
      .delivery_context = delivery != nullptr ? delivery->context : 0};
}

inline std::optional<FeatureState> WarmNeutralGuideContract(const WarmPresentColor& warm, uint32_t width, uint32_t height) {
  constexpr uint32_t preserved_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted
      | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
  if (!warm.has_real_layout || warm.guide_width == 0 || warm.guide_height == 0
      || (warm.flags & ~preserved_flags) != 0 || warm.guide_width > width || warm.guide_height > height
      || warm.guide_width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
      || warm.guide_height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
      || ((warm.flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0) != (warm.guide_width < width)
      || (warm.guide_width == width) != (warm.guide_height == height)
      || warm.motion_x > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION - warm.guide_width
      || warm.depth_x > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION - warm.guide_width
      || warm.motion_y > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION - warm.guide_height
      || warm.depth_y > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION - warm.guide_height) return {};
  // We have no authoritative jitter while Optional guides are missing. Only
  // a layout that does not require it can use this neutral contract.
  FeatureState contract;
  contract.input_width = warm.guide_width;
  contract.input_height = warm.guide_height;
  contract.motion_x = warm.motion_x;
  contract.motion_y = warm.motion_y;
  contract.depth_x = warm.depth_x;
  contract.depth_y = warm.depth_y;
  contract.create_flags = warm.flags;
  contract.has_motion_scale_x = contract.has_motion_scale_y = true;
  contract.motion_scale_x = static_cast<float>(warm.guide_width);
  contract.motion_scale_y = static_cast<float>(warm.guide_height);
  return contract;
}

inline bool EnsureWarmPresentNeutralGuides(PresentStream* stream, ID3D12Device* face, const FeatureState& contract) {
  auto& neutral = stream->warm_neutral_guides;
  const std::array<uint32_t, 2> widths{contract.motion_x + contract.input_width, contract.depth_x + contract.input_width};
  const std::array<uint32_t, 2> heights{contract.motion_y + contract.input_height, contract.depth_y + contract.input_height};
  const bool inverted = ResolveDepthInverted(contract.create_flags);
  if (neutral.face == face && neutral.inverted == inverted && (neutral.initialized || neutral.upload != nullptr)
      && neutral.motion->GetDesc().Width == widths[0] && neutral.motion->GetDesc().Height == heights[0]
      && neutral.depth->GetDesc().Width == widths[1] && neutral.depth->GetDesc().Height == heights[1]) return true;
  RetirePresentResource(&neutral.motion);
  RetirePresentResource(&neutral.depth);
  RetirePresentResource(&neutral.upload);
  neutral = {};
  if (!CreateScratchTexture(face, widths[0], heights[0], DXGI_FORMAT_R16G16_FLOAT,
          D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
          &neutral.motion, L"NR Present neutral motion")
      || !CreateScratchTexture(face, widths[1], heights[1], DXGI_FORMAT_R32_FLOAT,
          D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
          &neutral.depth, L"NR Present neutral depth")) return false;
  const auto motion_desc = neutral.motion->GetDesc();
  const auto depth_desc = neutral.depth->GetDesc();
  face->GetCopyableFootprints(&motion_desc, 0, 1, 0, &neutral.footprints[0], nullptr, nullptr, nullptr);
  const uint64_t motion_bytes = uint64_t{neutral.footprints[0].Footprint.RowPitch} * heights[0];
  const uint64_t depth_offset = (motion_bytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1)
      & ~(uint64_t{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT} - 1);
  face->GetCopyableFootprints(&depth_desc, 0, 1, depth_offset, &neutral.footprints[1], nullptr, nullptr, nullptr);
  const uint64_t bytes = depth_offset + uint64_t{neutral.footprints[1].Footprint.RowPitch} * heights[1];
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
  const D3D12_RESOURCE_DESC upload{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1,
      .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_UNKNOWN, .SampleDesc = {1, 0},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  if (FAILED(face->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &upload,
          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&neutral.upload)))) return false;
  void* mapped = nullptr;
  const D3D12_RANGE no_read{};
  if (FAILED(neutral.upload->Map(0, &no_read, &mapped)) || mapped == nullptr) {
    RetirePresentResource(&neutral.upload);
    return false;
  }
  auto* const data = static_cast<uint8_t*>(mapped);
  std::memset(data, 0, static_cast<size_t>(bytes));
  if (!inverted) {
    for (uint32_t row = 0; row < heights[1]; ++row) {
      std::fill_n(reinterpret_cast<float*>(data + depth_offset + uint64_t{row} * neutral.footprints[1].Footprint.RowPitch),
                  widths[1], 1.f);
    }
  }
  neutral.upload->Unmap(0, nullptr);
  neutral.face = face;
  neutral.inverted = inverted;
  return true;
}

inline std::optional<FeatureState> SelectWarmPresentNeutralGuides(PresentStream* stream,
    const PresentTarget& target, uintptr_t backbuffer, uintptr_t swapchain, uint32_t width, uint32_t height) {
  if (target.guide_mode != kPresentGuidesOptional || target.swapchain_identity != swapchain
      || !SharesWarmPresentRuntime(target, backbuffer, width, height)) return {};
  const auto neutral = WarmNeutralGuideContract(stream->warm_color, width, height);
  if (!neutral || !EnsureWarmPresentNeutralGuides(stream, direct_device, *neutral)) return {};
  return neutral;
}

inline void WarmPresentNeutralGuidesSubmitted(WarmPresentNeutralGuides* neutral) {
  neutral->initialized = true;
  // The exact tracked list retains temporary upload storage until completion.
  RetirePresentResource(&neutral->upload);
}

inline void RecordWarmPresentNeutralGuides(WarmPresentNeutralGuides* neutral, ID3D12GraphicsCommandList* list) {
  if (neutral->initialized) return;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  submission::TrackUse(list, neutral->upload);
  const std::array guides{neutral->motion, neutral->depth};
  for (size_t i = 0; i < guides.size(); ++i) {
    auto* const guide = guides[i];
    submission::TrackUse(list, guide);
    Transition(list, guide, read, D3D12_RESOURCE_STATE_COPY_DEST, 0);
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = neutral->upload,
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = neutral->footprints[i]};
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = guide,
        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    Transition(list, guide, D3D12_RESOURCE_STATE_COPY_DEST, read, 0);
  }
}

inline void InvalidateWarmPresentColor(PresentStream* stream) {
  if (auto feature = features.find(stream->Handle()); feature != features.end()) {
    ReleaseAllNrSlots(feature->second, true);
  }
  RetireWorkset({stream->Handle(), reinterpret_cast<const ID3D12Resource*>(&stream->warm_color.service_workset_key)});
  stream->warm_color.complete = false;
  stream->warm_color.delivery_frame = 0;
  stream->warm_color.delivery_epoch = 0;
  stream->warm_color.delivery_context = 0;
}

inline void PublishPresentBaseRejection(PresentStream* stream, const void* backbuffer,
                                        reshade::api::color_space color_space) {
  const auto reason = (color_space == reshade::api::color_space::hdr10_pq
      ? PresentEditReuseRejection::HDR10_SOURCE_UNCONFIRMED : PresentEditReuseRejection::SOURCE_UNCONFIRMED);
  stream->edit_reuse_monitor.Reject(stream->device_identity, backbuffer, stream->base_frame_epoch,
      stream->base_frame_attempt, reason, SteadyNowNs(), configuration_generation.load(), history_reset_epoch.load());
}

inline void InvalidatePresentBaseFrames(PresentStream* stream, bool preserve_observation = false) {
  stream->edit_reuse_monitor.Reset(stream->base_frame_epoch);
  stream->base_frame_clock.frame = {};
  stream->base_frame_clock.complete = false;
  stream->base_history_unbound = false;
  if (stream->base_frame_epoch == 0) return;
  for (auto& set : present_guide_sets) {
    if (set.base_frame.swapchain_epoch == stream->base_frame_epoch) {
      ClearPresentSource(&set);
    }
  }
  if (!preserve_observation) stream->base_frame_epoch = 0;
  ResetPresentStreamHistory(stream, kResetSourceChange);
}

// Native storage follows the ordinary owner; retiring either route needs this callback.
inline void OnNativePresentStreamRetired(PresentStream* owner);

// Caller holds runtime_mutex.
inline void RetirePresentStream(const void* swapchain, bool keep_source_observation = false) {
  InvalidateOrdinaryPresentAttemptsLocked(reinterpret_cast<uintptr_t>(swapchain));
  const auto it = present_streams.find(swapchain);
  if (it == present_streams.end()) return;
  PresentStream& stream = it->second;
  stream.RetireDx12GuideFrontend();
  stream.temporal.reset();
  OnNativePresentStreamRetired(&stream);
  for (const bool neutral : {false, true}) {
    owner_resident_nr_handles.erase(stream.Handle(neutral));
    if (const auto feature = features.find(stream.Handle(neutral)); feature != features.end()) {
      ReleaseAdaptiveCache(&feature->second, true);
      ReleaseAllNrSlots(feature->second, true);
      ReleaseCom(feature->second.norm.commit);
      features.erase(feature);
    }
    RetireWorkset({stream.Handle(neutral), reinterpret_cast<const ID3D12Resource*>(&stream)});
  }
  RetireWorkset({stream.Handle(), reinterpret_cast<const ID3D12Resource*>(&stream.warm_color.service_workset_key)});
  stream.warm_color = {};
  stream.ordinary_recording_face = {};
  stream.ordinary_observed_face_owner = {};
  stream.ordinary_observed_face.Reset();
  RetirePresentResource(&stream.warm_neutral_guides.motion);
  RetirePresentResource(&stream.warm_neutral_guides.depth);
  RetirePresentResource(&stream.warm_neutral_guides.upload);
  stream.warm_neutral_guides = {};
  RetirePresentResource(&stream.neutral_motion);
  RetirePresentResource(&stream.neutral_depth);
  // Direct3D 11: the stream's bridge twins, and its neutral guides (the
  // D3D11 runtime defers their destruction until its GPU work is done).
  RetireBridgeSetLocked(stream.Handle());
  ReleaseCom(stream.neutral_motion11);
  ReleaseCom(stream.neutral_depth11);
  if (!keep_source_observation) {
    ForgetStandaloneCameraSource(stream.standalone_camera_source);
    present_streams.erase(it);
  } else {
    stream.mixed_source_resource.reset();
    stream.mixed_copy_fence = {};
    stream.mixed_write_fence = {};
    stream.mixed_source = nullptr;
    stream.mixed_output = nullptr;
    stream.mixed_recording = {};
    stream.mixed_copy_marker = nullptr;
    stream.mixed_write_marker = nullptr;
    stream.mixed_capture = 0;
    stream.mixed_sources = 0;
  }
  if (present_prefg_served_swapchain == swapchain) {
    present_prefg_served_swapchain = nullptr;
    present_prefg_served_ns = 0;
    present_prefg_hudless_source = nullptr;
    present_prefg_active.store(false, std::memory_order_relaxed);
  }
  if (present_prefg_upscaled_output.swapchain == reinterpret_cast<uintptr_t>(swapchain)) {
    present_prefg_upscaled_output = {};
    present_prefg_upscaled_active.store(false, std::memory_order_relaxed);
  }
  if (auto_fg_observation.swapchain == swapchain) {
    auto_fg_observation = {};
    auto_fg_fallback_active.store(false, std::memory_order_relaxed);
  }
}

// A fresh session's routing state (ReleasePresentPath, RetireIdlePresentPath).
// Caller holds runtime_mutex.
inline void ResetPresentPathState() {
  mixed_present_last_fence = {};
  mixed_present_last_value = 0;
  present_unusable.store(false, std::memory_order_relaxed);
  present_fallback_episode = false;
  present_inline_fallback_pending = false;
  present_slot_wait_off = false;
  present_prefg_served_ns = 0;
  present_prefg_served_presents = 0;
  present_prefg_served_multiplier = 1;
  present_prefg_target_multiplier = 1;
  present_prefg_served_swapchain = nullptr;
  workset_idle_exempt_handle = nullptr;
  present_prefg_active.store(false, std::memory_order_relaxed);
  present_prefg_width = 0;
  present_prefg_height = 0;
  present_prefg_hudless_source = nullptr;
  present_prefg_hudless_device = nullptr;
  present_prefg_miss_streak = 0;
  present_prefg_clear_streak = 0;
  present_prefg_upscaled_active.store(false, std::memory_order_relaxed);
  present_prefg_upscaled_output = {};
}

// The composite's objects retire like the path's others; without submission
// proofs its heap waits for the path's teardown.  Caller holds runtime_mutex.
inline void RetirePreFgCompose() {
  PreFgCompose& compose = present_prefg_compose;
  if (queue_tracking_active.load(std::memory_order_relaxed)) {
    RetirePresentResource(&compose.heap);
  } else if (compose.heap != nullptr) {
    present_prefg_old_heaps.push_back(compose.heap);
    compose.heap = nullptr;
  }
  if (compose.readback_data != nullptr) compose.readback->Unmap(0, nullptr);
  for (ID3D12Resource** resource :
       {&compose.output, &compose.stats, &compose.zero, &compose.readback}) {
    RetirePresentResource(resource);
  }
  compose = PreFgCompose{};
}

// v8.5.0-rc5: the path's memory, once it has served nothing for
// kWorksetIdleRetireNs - after an F5 comparison at an inline hook point, or a
// switch away from Present.  Through rc4 its guide captures (four motion and
// depth pairs at render size: 112-253 MiB at 4K), pre-FG surfaces and ring
// stayed to the game's exit unless NRDisableRelease=1 released them at F6
// OFF, and rc4 made 0 the default; v7 never allocated them.  Its streams'
// features and worksets go too.  Everything retires on the tracker's proof
// like the path's other objects, the ring once its fence passed.  Caller holds
// runtime_mutex; true once all of it is released.
inline bool RetireIdlePresentPath(bool keep_source_observation = false) {
  InvalidateOrdinaryPresentAttemptsLocked();
  if (!ReleasePresentRing()) return false;
  native_renderer::ReleaseSnapshots();
  present_base_capture_active.store(false, std::memory_order_relaxed);
  standalone_sr_watch.Reset();
  if (keep_source_observation) {
    for (const auto& [swapchain, stream] : present_streams) {
      RetirePresentStream(swapchain, true);
    }
  } else {
    ReleasePresentQueueOrder();
    while (!present_streams.empty()) RetirePresentStream(present_streams.begin()->first);
  }
  for (PresentGuideSet& set : present_guide_sets) {
    const bool source_only = keep_source_observation && set.serial == 0 && set.base_frame.source != nullptr;
    ClearStandaloneCopy(&set);
    if (!source_only) {
      ClearPresentSource(&set);
    }
    RetirePresentResource(&set.motion);
    RetirePresentResource(&set.depth);
    RetirePresentResource(&set.dx12_view_rows.buffer);
    set.dx12_view_rows.serial = 0;
    ReleaseCom(set.motion11);
    ReleaseCom(set.depth11);
    if (source_only) {
      set.read_value = 0;
    } else {
      set = {};
    }
  }
  RetirePresentResource(&present_prefg_hudless);
  RetirePreFgCompose();
  ResetPresentPathState();
  DrainPresentRetired();
  return present_retired.empty();
}

// Shutdown, after the tracked queues were waited for and the feature states
// released.  Caller holds runtime_mutex.
inline bool ReleasePresentPath() {
  InvalidateOrdinaryPresentAttemptsLocked();
  if (!ReleasePresentRing()) return false;
  native_renderer::ReleaseSnapshots();
  ReleasePresentQueueOrder();
  present_base_capture_active.store(false, std::memory_order_relaxed);
  for (auto& [_, stream] : present_streams) {
    OnNativePresentStreamRetired(&stream);
    owner_resident_nr_handles.erase(stream.Handle());
    owner_resident_nr_handles.erase(stream.Handle(true));
    ReleaseCom(stream.warm_neutral_guides.motion);
    ReleaseCom(stream.warm_neutral_guides.depth);
    ReleaseCom(stream.warm_neutral_guides.upload);
    ReleaseCom(stream.neutral_motion);
    ReleaseCom(stream.neutral_depth);
    ReleaseCom(stream.neutral_motion11);
    ReleaseCom(stream.neutral_depth11);
  }
  for (const auto& [key, stream] : present_streams) {
    ForgetStandaloneCameraSource(stream.standalone_camera_source);
  }
  present_streams.clear();
  present_fg_declaration = {};
  auto_fg_observation = {};
  auto_fg_fallback_active.store(false, std::memory_order_relaxed);
  standalone_sr_watch.Reset();
  for (PresentGuideSet& set : present_guide_sets) {
    ClearPresentSource(&set);
    ClearStandaloneCopy(&set);
    ReleaseCom(set.motion);
    ReleaseCom(set.depth);
    ReleaseCom(set.dx12_view_rows.buffer);
    ReleaseCom(set.motion11);
    ReleaseCom(set.depth11);
    set = {};
  }
  for (const PresentRetired& retired : present_retired) retired.object->Release();
  present_retired.clear();
  ResetPresentPathState();
  ReleaseCom(present_prefg_hudless);
  PreFgCompose& compose = present_prefg_compose;
  if (compose.readback != nullptr && compose.readback_data != nullptr) {
    compose.readback->Unmap(0, nullptr);
  }
  ReleaseCom(compose.heap);
  ReleaseCom(compose.output);
  ReleaseCom(compose.stats);
  ReleaseCom(compose.zero);
  ReleaseCom(compose.readback);
  compose = {};
  for (ID3D12DescriptorHeap* heap : present_prefg_old_heaps) heap->Release();
  present_prefg_old_heaps.clear();
  ReleaseCom(present_prefg_compose_pso);
  return true;
}

inline output_framerate::OutputIdentity ResolvePresentSourceOutput(
    const NVSDK_NGX_Handle* handle, ID3D12Resource* resource) {
  if (resource == nullptr) return {};
  const auto identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(resource));
  if (const auto output = output_framerate::FindPresentOutput(0, identity)) return output;
  const auto source = features.find(handle);
  if (source == features.end()) return {};
  return output_framerate::FindSourceOutput({.handle = reinterpret_cast<uintptr_t>(handle),
      .generation = source->second.source_generation,
      .device = reinterpret_cast<uintptr_t>(source->second.source_device12_identity.Get()),
      .resource = identity, .resource_generation = AdaptiveResourceGeneration(resource)});
}

// Called under the runtime lock. Resolve the same physical owner for the
// successful SR observation and, when possible, its later guide capture.
inline std::pair<output_framerate::OutputIdentity, PresentStream*> FindStandaloneGuideOwner(
    uintptr_t device, output_framerate::OutputIdentity route, bool d3d11) {
  std::pair<output_framerate::OutputIdentity, PresentStream*> result{};
  for (auto& [_, stream] : present_streams) {
    if (!stream.temporal_fg_owner || stream.application_output.device != device
        || (route && route != stream.application_output)) continue;
    if (!d3d11 && (stream.temporal_frontend == 0 || stream.standalone_dx12_queue == nullptr
                   || stream.standalone_dx12_buffer_generation == 0)) continue;
    const auto owner = output_framerate::FindPresentColorOwnerForRoute(stream.application_output);
    if (!owner) continue;
    if (result.second != nullptr) return {};
    result = {owner, &stream};
  }
  return result;
}

// A successful evaluate can keep the source unknown even when no guide was captured.
// It cannot grant ownership of the application color or deliver guides.
inline void ObserveStandaloneSrActivity(StandaloneSrObservation observation, const void* device,
                                         output_framerate::OutputIdentity source_owner, bool d3d11) {
  if (observation.returned_ns == 0 || device == nullptr || !EffectiveIndependentFgEnabled()
      || observation.configuration != configuration_generation.load(std::memory_order_relaxed)) return;
  const auto [owner, target] = FindStandaloneGuideOwner(reinterpret_cast<uintptr_t>(device), {}, d3d11);
  if (!target || (source_owner && source_owner != owner)) return;
  observation.owner = owner;
  auto& stream = *target;
  // A game-thread stall can leave the same source window open.
  const auto retired_before = stream.standalone_source_begin_ns;
  std::erase_if(stream.standalone_sr_activity, [&](const PresentStream::StandaloneSrActivity& activity) {
    return activity.observation.owner != owner || activity.observation.configuration != observation.configuration
        || activity.observation.returned_ns <= retired_before;
  });
  if (observation.returned_ns > retired_before) stream.standalone_sr_activity.push_back({observation, d3d11});
}

inline void ObserveSuccessfulD3D12SrOutput(const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters,
                                           bool source_owner, const StandaloneSrObservation& observation) {
  ObserveAdaptiveSourceOutput(handle, parameters, source_owner);
  if (observation.returned_ns == 0 || successful_sr_device == nullptr) return;
  auto* device = successful_sr_device;
  renodx::utils::directx::NativeFromReShadeProxy(&device);
  const auto* identity = renodx::utils::directx::NativeIdentity(device);
  auto* resource = GetD3D12Resource(parameters, NVSDK_NGX_Parameter_Output);
  const auto color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(resource));
  bool ambiguous = false;
  auto owner = output_framerate::FindPresentOwner(reinterpret_cast<uintptr_t>(identity), color, &ambiguous);
  if (ambiguous) return;
  const auto& sl = streamline_output_context;
  if (!owner && sl.local_output && sl.source && !sl.source_ambiguous
      && sl.source->handle == reinterpret_cast<uintptr_t>(handle) && sl.source->resource == color
      && sl.local_output->resource == color && sl.source->resource_generation != 0
      && sl.source->resource_generation == sl.local_output->resource_generation) owner = sl.local_output->owner;
  if (!owner) {
    if (const auto route = ResolvePresentSourceOutput(handle, resource); route) {
      owner = output_framerate::FindPresentColorOwnerForRoute(route);
      if (!owner) return;
    }
  }
  ObserveStandaloneSrActivity(observation, identity, owner, false);
}

inline bool NativeOwnsPresentOutput(const output_framerate::OutputIdentity& output,
                                    const NVSDK_NGX_Handle* scoped_handle) {
  if (scoped_handle != nullptr) return true;
  return output && native_fg_owns.load(std::memory_order_acquire)
      && output == output_framerate::NativeFeatureOutput(native_fg_owner_identity.load(std::memory_order_acquire));
}

inline bool NativeOwnsExecutionOutput(const output_framerate::OutputIdentity& output) {
  if (!output) {
    return native_fg_owns.load(std::memory_order_acquire)
        || std::ranges::any_of(present_streams, [](const auto& entry) { return entry.second.native_fg_handle != nullptr; });
  }
  const auto stream = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
  const auto* scoped_handle = (stream != present_streams.end() && stream->second.output == output
      ? stream->second.native_fg_handle : nullptr);
  return NativeOwnsPresentOutput(output, scoped_handle);
}

// Called by every evaluate hook, under runtime_mutex, after the game's real
// evaluate.  False at another hook point, in a session the path does not
// serve (PresentHookServes: a Direct3D 11 session off the native route, where
// the D3D12 evaluates are a third-party tool's and no present would run NR
// for them), and while the present path cannot serve (presents starved, the
// swapchain unusable): the evaluate then runs the Upscaled hook point, the
// last two counted and logged once per episode.
//
// Starved takes the lifecycle's flag (250 ms without a present) AND
// kPresentStarvedEvaluates evaluates in a row with no present between them.
// The flag alone rises on the first evaluate after any 250 ms gap, and a
// game's first DLSS frame after a load that presented nothing is exactly
// that: measured, the first Required frame-generation run fell back on its
// very first evaluate and built an Upscaled NR feature and workset (1.5 s of
// CPU) for four frames the present path then served anyway.
inline bool PresentTakesEvaluate(const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters) {
  // Auto-FG serves a stream with no DLSS evaluates. A real DLSS evaluate
  // (including an independent view) keeps its selected inline insertion.
  if (!PresentHookServes(false)) return false;
  if (screenshot::WantsFinalPresent()) {
    // F5 temporarily reserves this unenhanced game frame for a final-display
    // comparison. Inline fallback must not enhance it first.
    return true;
  }
  const bool starved =
      present_unpresented_evaluates.fetch_add(1, std::memory_order_relaxed) + 1
          >= kPresentStarvedEvaluates
      && synthetic_tick_active.load(std::memory_order_relaxed);
  const bool unusable = present_unusable.load(std::memory_order_relaxed);
  if (!starved && !unusable && !present_prefg_upscaled_active.load(std::memory_order_relaxed)) {
    present_fallback_episode = false;
    return true;
  }
  // Only the SR source feeding the Native owner inherits its pre-FG fallback
  // protection. An unresolved source still cannot rule out a second write.
  const auto output = ResolvePresentSourceOutput(handle, GetD3D12Resource(parameters, NVSDK_NGX_Parameter_Output));
  if (NativeOwnsExecutionOutput(output)) return true;
  (starved ? present_starved_fallbacks : unusable ? present_format_fallbacks : present_prefg_upscaled)
      .fetch_add(1, std::memory_order_relaxed);
  present_inline_fallback_pending = true;
  if (!present_fallback_episode && (starved || unusable)) {
    present_fallback_episode = true;
    LogPresent(reshade::log::level::warning,
               starved ? "present events are starved; the DLSS evaluates run the"
                         " Upscaled hook point until presents resume"
                       : "the swapchain cannot be served; the DLSS evaluates run"
                         " the Upscaled hook point until it can");
  }
  return false;
}

// The guide contract a capture carries, by ProcessInline's rules: the
// evaluate's values (`contract`, DeriveFeatureState of its block), the create
// contract where the evaluate sends none, the Color's geometry last.  False
// when no input size can be found.
inline bool CompletePresentContract(const NVSDK_NGX_Handle* handle,
                                    uint32_t color_width,
                                    uint32_t color_height,
                                    FeatureState* contract) {
  if (const auto known = features.find(handle); known != features.end()) {
    const FeatureState& feature = known->second;
    contract->source_generation = feature.source_generation;
    const auto source = created_feature_ids.find(handle);
    contract->source_feature = (source != created_feature_ids.end() ? source->second : NVSDK_NGX_Feature_Reserved_Unknown);
    if (contract->input_width == 0) {
      contract->input_width = feature.create_input_width != 0
          ? feature.create_input_width : feature.input_width;
    }
    if (contract->input_height == 0) {
      contract->input_height = feature.create_input_height != 0
          ? feature.create_input_height : feature.input_height;
    }
    if (contract->motion_x == 0 && contract->motion_y == 0) {
      contract->motion_x = feature.motion_x;
      contract->motion_y = feature.motion_y;
    }
    if (contract->depth_x == 0 && contract->depth_y == 0) {
      contract->depth_x = feature.depth_x;
      contract->depth_y = feature.depth_y;
    }
    if (contract->create_flags == 0) contract->create_flags = feature.create_flags;
  }
  if (contract->input_width == 0) contract->input_width = color_width;
  if (contract->input_height == 0) contract->input_height = color_height;
  if (contract->input_width == 0 || contract->input_height == 0) return false;
  // An absent MV scale is 1, as DLSS reads it (ResolveMotionScale); the flag
  // stays unset so FillPresentBlock passes the absence on.  Through
  // v8.5.0-rc6 the Present path made it the render size - every vector
  // render-width times too long, the rc10 defect ProcessInline had already
  // shed - so NR's history and Detail stability reprojected off-screen
  // whenever the camera moved, in any game that sends no MV_Scale.
  if (!contract->has_motion_scale_x) contract->motion_scale_x = 1.f;
  if (!contract->has_motion_scale_y) contract->motion_scale_y = 1.f;
  return true;
}

// The set a capture overwrites: the oldest one no present on the GPU still
// reads (a Direct3D 11 set has no read value; the immediate context orders
// it), and never the one a present read last.  That one was proven complete
// (or ordered on the present queue) when it was read, so while every newer
// capture is still in flight on the game's queue (DLSS-G, a GPU-bound frame)
// the next present still has it; through v8.0.2 a game two captures ahead
// could overwrite it, and the present fell to neutral guides and back, a
// history reset each way (FH6: 62 neutral presents).  Null, counted in
// present_capture_busy, while every eligible set is read.
inline PresentGuideSet* NextPresentCaptureSet(bool ordinary_dx12_nr = false) {
  const PresentGuideSet* last_read = nullptr;
  for (const PresentGuideSet& set : present_guide_sets) {
    if (set.read_value != 0 && (last_read == nullptr || set.read_value > last_read->read_value)) {
      last_read = &set;
    }
  }
  const auto available = [&](std::span<PresentGuideSet> sets) {
    const auto completed = (present_ring.fence != nullptr ? present_ring.fence->GetCompletedValue() : UINT64_MAX);
    PresentGuideSet* oldest = nullptr;
    for (PresentGuideSet& set : sets) {
      std::erase_if(set.standalone_readers, [](const auto& read) {
        return read.first->GetCompletedValue() >= read.second;
      });
      if (!set.standalone_readers.empty() || &set == last_read || set.read_value > completed
          || (!set.d3d11 && !submission::ResourceReleasable(set.marker))) continue;
      if (oldest == nullptr || set.serial < oldest->serial) {
        oldest = &set;
      }
    }
    return oldest;
  };
  const auto regular = std::span{present_guide_sets}.first<kRegularPresentGuideSets>();
  auto* target = available(regular);
  if (target == nullptr && ordinary_dx12_nr) {
    // Reset may have sealed a borrowed recording since the last Present
    // retirement pass. Publish its proof before considering more storage.
    PruneCompletedSubmissionUses();
    target = available(regular);
    if (target == nullptr) {
      target = available(std::span{present_guide_sets}.subspan<kRegularPresentGuideSets>());
    }
  }
  if (target == nullptr) {
    present_capture_busy.fetch_add(1, std::memory_order_relaxed);
  }
  return target;
}

inline std::shared_ptr<const StreamlineCameraFrame> StandaloneStreamlineCamera(
    const PresentStream& stream, const PresentGuideSet* native_guides, ID3D12Resource* application_color) {
  if (native_guides == nullptr || application_color == nullptr || !stream.standalone_source.complete_scene) return {};
  const auto& camera = native_guides->streamline_camera;
  const auto& current = stream.temporal_source.pair.current;
  if (!camera || !camera->confirmed || !camera->constants || camera->pending_write
      || camera->captured_ns <= stream.standalone_source_begin_ns || camera->captured_ns > native_guides->captured_ns
      || camera->configuration != configuration_generation.load(std::memory_order_relaxed)
      || native_guides->motion == nullptr || native_guides->native_motion_source == 0
      || stream.standalone_source.source_epoch != stream.temporal_epoch
      || stream.standalone_source.source_sequence != current.source.sequence
      || current.region.x != 0 || current.region.y != 0
      || current.region.width != native_guides->output_width || current.region.height != native_guides->output_height) return {};
  if (!native_guides->native_copy_tail.sealed && native_guides->dx12_ordered_sr_output) {
    // A render-only swapchain may have no copy or private texture ID.
    // Recheck the exact consumer receipt, including this application buffer.
    if (native_guides->dx12_ordered_sr_output != stream.application_output ||
        !MatchesStandaloneDx12GuideRead(*native_guides, stream, stream.standalone_dx12_queue.Get(), application_color)) return {};
  } else {
    const auto expected = native_guides->native_copy_tail.sealed ? native_guides->native_copy_tail.destination_generation
                                                                : native_guides->sr_source.resource_generation;
    uint64_t color_generation = 0;
    UINT identity_size = sizeof(color_generation);
    if (!expected || FAILED(application_color->GetPrivateData(kAdaptiveOutputIdentityGuid, &identity_size, &color_generation))
        || identity_size != sizeof(color_generation) || expected != color_generation) return {};
  }
  return camera;
}

inline bool PresentAspectMatches(uint32_t source_width, uint32_t source_height,
                                 uint32_t target_width, uint32_t target_height) {
  return source_width != 0 && source_height != 0 && target_width != 0 && target_height != 0
         && std::abs(static_cast<double>(source_width) * target_height
                     - static_cast<double>(target_width) * source_height)
                <= 0.01 * static_cast<double>(target_width) * source_height;
}

inline void StampPresentCapture(PresentGuideSet* set, const FeatureState& contract,
                                uint32_t output_width, uint32_t output_height,
                                bool d3d11, bool standalone_only = false) {
  set->serial = ++present_capture_serial;
  set->mixed_predecessor = false;
  set->output = {};
  set->captured_at = present_generation;
  set->captured_ns = SteadyNowNs();
  set->contract = contract;
  set->output_width = output_width;
  set->output_height = output_height;
  set->d3d11 = d3d11;
  set->standalone_only = standalone_only;
  set->dx11_full_sr_output = false;
  set->dx11_ordered_sr_output = {};
  set->dx11_ordered_motion = false;
  set->dx11_ordered_depth = false;
  set->dx12_full_sr_output = false;
  set->dx12_ordered_sr_output = {};
  set->dx12_sr_format = DXGI_FORMAT_UNKNOWN;
  set->dx12_sr_read = {};
  set->dx12_sr_overwrites.clear();
  set->dx12_ordered_writes.clear();
  set->dx12_prior_buffer_writes.clear();
  set->native_motion_source = 0;
  set->native_depth_source = 0;
  set->sr_source = {};
  set->sr_sequence = 0;
  set->sr_configuration = 0;
  set->sr_recording.reset();
  set->dx12_guide_read.reset();
  set->dx12_guide_read_required = false;
  ClearStandaloneCopy(set);
  set->sr_context = nullptr;
  set->streamline_camera.reset();
  set->observes_scene_writes = false;
  set->retired_scene_order = {};
  set->scene_writes.clear();
  set->comparison_request = screenshot::evaluation_request;
  set->completed_fence = {};
  set->completed_value = 0;
  set->completed_multiple_queues = false;
  set->cold_layout = {};
  ClearPresentSource(set);
  if (standalone_only) return;
  present_captures.fetch_add(1, std::memory_order_relaxed);
  // Global capture totals include other devices and viewports. Only this
  // stream's API/device/output shape can be its cadence denominator. Two
  // feature handles actively feeding the same shape are ambiguous: retain
  // its current multiplier rather than reading two renders as half the FG.
  for (auto& [_, stream] : present_streams) {
    if (stream.d3d11 != d3d11 || stream.device_identity != set->device_identity
        || !PresentAspectMatches(output_width, output_height,
                                 stream.backbuffer_width, stream.backbuffer_height)) {
      continue;
    }
    if (stream.cadence_source != nullptr && stream.cadence_source != set->source_handle
        && set->captured_ns - stream.cadence_source_ns <= kPresentGuideMaxAgeNs) {
      stream.cadence_ambiguous_until_ns = set->captured_ns + 1'000'000'000;
    }
    stream.cadence_source = set->source_handle;
    stream.cadence_source_ns = set->captured_ns;
    ++stream.cadence_captures;
  }
}

// Called by retirement with runtime_mutex held, inside the tracker's prune
// lock. Copy before erasure so a concurrently completed submission cannot
// fall between a separate token snapshot and pruning. A discarded unsubmitted
// recording has no tokens and must never become a same-queue proof.
inline void PreservePresentCaptureProof(
    const void* marker, const std::vector<submission::GenerationSubmission>& submissions) {
  if (marker == native_fg_marker.load(std::memory_order_acquire)) {
    bool submitted = false;
    for (const auto& proof : submissions) submitted |= proof.CanSupplyContents();
    native_fg_result.store(submitted ? fg::Result::SUBMITTED : fg::Result::FAILED, std::memory_order_release);
    if (submitted) CountNativeFgSubmission(native_fg_recording_serial.load(std::memory_order_acquire));
  }
  if (submissions.empty()) {
    for (const auto& set : present_guide_sets) {
      if (!set.mixed_predecessor || set.marker != marker) continue;
      if (auto source = features.find(set.source_handle); source != features.end()) {
        source->second.mixed_recording_discarded = true;
      }
    }
    return;
  }
  if (std::ranges::any_of(submissions, &submission::GenerationSubmission::retirement_only)) {
    for (auto& [_, stream] : present_streams) {
      // Retirement does not order this write against the current output copy.
      if (stream.mixed_write_marker == marker) stream.mixed_write_unordered = true;
      if (stream.mixed_copy_marker == marker) stream.mixed_copy_ambiguous = true;
    }
    for (auto& set : present_guide_sets) {
      if (set.marker != marker) continue;
      set.completed_fence = {};
      set.completed_value = 0;
      set.completed_multiple_queues = true;
    }
    return;
  }
  for (auto& [_, stream] : present_streams) {
    if (stream.mixed_write_marker == marker) {
      for (const auto& proof : submissions) {
        if (proof.pending || proof.fence.empty()) continue;
        if (stream.mixed_write_fence.empty()) stream.mixed_write_fence = proof.fence;
        if (stream.mixed_write_fence.fence != proof.fence.fence) stream.mixed_write_unordered = true;
        const std::pair recording{proof.list_identity, proof.recording_generation};
        if (proof.value > stream.mixed_write_value) {
          stream.mixed_write_value = proof.value;
          stream.mixed_write_recording = recording;
          stream.mixed_write_ambiguous = false;
        } else if (proof.value == stream.mixed_write_value && stream.mixed_write_recording != recording) {
          stream.mixed_write_ambiguous = true;
        }
      }
    }
    if (stream.mixed_copy_marker != marker) continue;
    if (submissions.size() != 1) stream.mixed_copy_ambiguous = true;
    for (const auto& proof : submissions) {
      if (proof.pending || proof.fence.empty()) {
        stream.mixed_copy_ambiguous = true;
        continue;
      }
      if (stream.mixed_copy_fence.empty()) stream.mixed_copy_fence = proof.fence;
      if (stream.mixed_copy_fence.fence != proof.fence.fence) stream.mixed_copy_ambiguous = true;
      else stream.mixed_copy_value = std::max(stream.mixed_copy_value, proof.value);
    }
  }
  for (PresentGuideSet& set : present_guide_sets) {
    if ((set.serial == 0 && set.base_frame.source == nullptr) || set.marker != marker) continue;
    if ((set.mixed_predecessor || set.base_frame.source != nullptr) && submissions.size() != 1) {
      set.completed_multiple_queues = true;
    }
    for (const submission::GenerationSubmission& proof : submissions) {
      if (set.completed_fence.empty()) set.completed_fence = proof.fence;
      if (set.completed_fence.fence != proof.fence.fence) {
        set.completed_multiple_queues = true;
      } else {
        set.completed_value = std::max(set.completed_value, proof.value);
      }
    }
    break;
  }
}

// The legacy barrier and full-copy observers are defined with the existing
// copy Detours, after the guide and stream storage they update.
inline bool InstallPresentSourceHooks(ID3D12GraphicsCommandList* list);
inline bool PresentSourceUnpredicated(ID3D12GraphicsCommandList* list);
inline bool InstallMixedPresentCopyHooks(ID3D12GraphicsCommandList* list, bool ui_alpha_only = false);

inline void ObserveStandaloneSceneWrite(ID3D12GraphicsCommandList* list, ID3D12Resource* destination,
                                         const PresentGuideSet* exact_producer = nullptr,
                                         ID3D12Resource* full_copy_source = nullptr) {
  if (destination == nullptr || SuppressCommandStateObservation()
      || !EffectiveIndependentFgEnabled()
      || temporal_backend::IsCameraNeutralCommandsDx12(list)) return;
  const auto resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(destination));
  if (resource == 0) return;
  const auto output = output_framerate::FindPresentOutput(0, resource);
  auto& watch = standalone_sr_watch;
  // The next SR may rotate to a different texture. Only inspect explicit
  // writes to scene-sized intermediates, never a draw or a global barrier.
  if (!output && !sr::SourceScope::current && watch.MayWriteScene(destination)) {
    std::optional<RuntimeLock> lock;
    if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
    const auto* capture = watch.target;
    if (capture && capture->serial == watch.serial && capture->dx12_guide_read
        && capture->dx12_guide_read->HasCurrentFrontend()) {
      const auto frontend = capture->dx12_guide_read->frontend_owner.lock();
      const auto stream = std::ranges::find_if(present_streams, [&](const auto& entry) {
        return entry.second.standalone_dx12_guide_frontend == frontend;
      });
      if (stream != present_streams.end()) {
        watch.RecordWrite(list, AdaptiveResourceGeneration(destination), stream->second.standalone_source_begin_ns);
      }
    }
  }
  if (!output) return;
  std::optional<RuntimeLock> lock;
  if (!HoldingRuntimeLock()) {
    lock.emplace(runtime_mutex);
  }
  const auto owner = output_framerate::MatchPresentColorOwner(output, resource);
  if (!owner) return;
  const auto stream = present_streams.find(reinterpret_cast<const void*>(owner.swapchain));
  if (stream == present_streams.end() || !stream->second.temporal_fg_owner
      || stream->second.application_output != output || stream->second.standalone_dx12_queue == nullptr) return;
  const auto generation = AdaptiveResourceGeneration(destination);
  auto recording = submission::ObserveRecording(list);
  if (generation == 0 || recording == nullptr) return;
  bool full_copy = false;
  if (full_copy_source != nullptr && PresentSourceUnpredicated(list)) {
    const auto from = full_copy_source->GetDesc();
    const auto to = destination->GetDesc();
    full_copy = from.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && to.Dimension == from.Dimension
        && from.Width == to.Width && from.Height == to.Height && from.DepthOrArraySize == 1 && to.DepthOrArraySize == 1
        && from.SampleDesc.Count == 1 && to.SampleDesc.Count == 1;
  }
  const StandaloneSceneWrite observed{
      .output = output, .resource = resource, .resource_generation = generation, .recording = std::move(recording),
      .full_copy = full_copy,
      .copy_source = full_copy ? reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(full_copy_source)) : 0,
      .copy_source_generation = full_copy ? AdaptiveResourceGeneration(full_copy_source) : 0,
      .operation = native_guide_queue::NextOperation()};
  const auto enroll = [&](auto* writes) {
    const auto existing = std::ranges::find_if(*writes, [&](const auto& write) {
      return write.recording == observed.recording && write.resource == resource
          && write.resource_generation == generation;
    });
    if (existing == writes->end()) {
      writes->push_back(observed);
    } else {
      existing->ObserveNextWrite(observed);
    }
  };
  submission::TrackUse(list, observed.recording.get());
  enroll(&standalone_scene_writes);
  for (auto& capture : present_guide_sets) {
    const auto& copy = capture.native_copy_tail;
    // Retain the first exact copy too. A later overwrite can invalidate its
    // direct proof, but may never claim the earlier SR read for another image.
    if (capture.dx12_ordered_sr_output == output
        && capture.captured_ns > stream->second.standalone_source_begin_ns && !copy.sealed) {
      enroll(&capture.dx12_ordered_writes);
    }
    const auto scene_resource = (copy.copied ? copy.destination : capture.sr_source.resource);
    const auto scene_generation = (copy.copied ? copy.destination_generation : capture.sr_source.resource_generation);
    if (!capture.observes_scene_writes || capture.d3d11 || capture.sr_recording == nullptr
        || &capture == exact_producer || capture.output != output || scene_resource != resource
        || scene_generation != generation
        || capture.captured_ns <= stream->second.standalone_source_begin_ns) continue;
    std::erase_if(capture.scene_writes, [](const auto& write) {
      return write.recording->closed.load() && !write.recording->submitted.load();
    });
    enroll(&capture.scene_writes);
  }
}

// The producer must have retired exactly once. A completed Present slot can
// retain its packet until the ring wraps, even after its last GPU read.
inline std::shared_ptr<native_guide_queue::GuideReadPacket> TakeRetiredGuideRead(PresentGuideSet& capture) {
  auto& previous = capture.dx12_guide_read;
  if (!previous || !capture.sr_recording || !capture.standalone_readers.empty()
      || previous->capture_serial != capture.serial || !previous->HasCurrentFrontend()
      || !previous->forwarded_with_receipt.load(std::memory_order_acquire)
      || previous->motion_clone.Get() != capture.motion || previous->depth_clone.Get() != capture.depth) return {};
  std::vector<std::pair<FenceRef, uint64_t>> tokens;
  if (submission::UseSubmissionTokens(capture.marker, &tokens, capture.sr_recording.get(), true)
      != submission::UseSubmission::kRetiredOnce) return {};
  if (capture.read_value) {
    if (!present_ring.fence) return {};
    const auto completed = present_ring.fence->GetCompletedValue();
    if (completed == UINT64_MAX || completed < capture.read_value) return {};
    for (auto& slot : present_ring.slots) {
      if (slot.temporal_guide_read == previous && slot.value != 0 && slot.value <= completed) {
        slot.temporal_guide_read.reset();
      }
    }
  }
  if (previous.use_count() != 1) return {};
  return std::move(previous);
}

inline void RegisterPresentGuideRead(PresentGuideSet* capture, ID3D12GraphicsCommandList* native_list,
                                     const PresentStream& stream, uintptr_t application_buffer,
                                     const native_guide_queue::GuideReadPacket* previous = nullptr) {
  auto* queue = stream.standalone_dx12_queue.Get();
  const auto buffer_generation = stream.standalone_dx12_buffer_generation;
  Microsoft::WRL::ComPtr<ID3D12Device> reader_device;
  if (stream.standalone_dx12_guide_frontend == nullptr || queue == nullptr || buffer_generation == 0
      || FAILED(queue->GetDevice(IID_PPV_ARGS(&reader_device)))
      || renodx::utils::directx::NativeIdentity(reader_device.Get()) != capture->device_identity) return;
  auto* native_device = reader_device.Get();
  renodx::utils::directx::NativeFromReShadeProxy(&native_device);
  auto read = std::make_shared<native_guide_queue::GuideReadPacket>();
  read->present_queue = queue;
  read->device = renodx::utils::directx::NativeIdentity(native_device);
  read->producer = native_list;
  read->motion_clone = capture->motion;
  read->depth_clone = capture->depth;
  read->recording = {capture->sr_recording->list, capture->sr_recording->generation};
  read->frontend = stream.temporal_frontend;
  read->frontend_owner = stream.standalone_dx12_guide_frontend;
  read->application_buffer = application_buffer;
  read->buffer_generation = buffer_generation;
  read->capture_serial = capture->serial;
  read->configuration = capture->sr_configuration;
  if (previous && previous->device == read->device && previous->present_queue == read->present_queue
      && previous->frontend_owner.lock() == stream.standalone_dx12_guide_frontend
      && previous->motion_clone == read->motion_clone && previous->depth_clone == read->depth_clone
      && previous->motion && previous->depth) {
    // The closed list only copies these two stable clone objects. Each new
    // packet gets its own submission, fence handoff and source identity.
    read->allocator = previous->allocator;
    read->reader = previous->reader;
    read->motion = previous->motion;
    read->depth = previous->depth;
#if defined(NR_NEXUS_DEV_CONTROL)
    read->reused_resources = true;
#endif
    if (submission::RegisterGuideRead(*capture->sr_recording, read)) capture->dx12_guide_read = std::move(read);
    return;
  }
  const InjectedCommandScope injected;
  const auto copy_guide = [&](ID3D12Resource* clone, ID3D12Resource** snapshot) {
    const auto desc = clone->GetDesc();
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    constexpr auto kGuideReadState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    if (FAILED(native_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        kGuideReadState, nullptr, IID_PPV_ARGS(snapshot)))) return false;
    Transition(read->reader.Get(), *snapshot, kGuideReadState, D3D12_RESOURCE_STATE_COPY_DEST, 0);
    Transition(read->reader.Get(), clone, kGuideReadState, D3D12_RESOURCE_STATE_COPY_SOURCE, 0);
    CopyMip0(read->reader.Get(), *snapshot, clone);
    Transition(read->reader.Get(), clone, D3D12_RESOURCE_STATE_COPY_SOURCE, kGuideReadState, 0);
    Transition(read->reader.Get(), *snapshot, D3D12_RESOURCE_STATE_COPY_DEST, kGuideReadState, 0);
    return true;
  };
  if (FAILED(native_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&read->allocator)))
      || FAILED(native_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, read->allocator.Get(),
          nullptr, IID_PPV_ARGS(&read->reader)))) return;
  if (read->motion_clone != nullptr && !copy_guide(read->motion_clone.Get(), read->motion.GetAddressOf())) {
    read->motion.Reset();
    read->motion_clone.Reset();
  }
  if (read->depth_clone != nullptr && !copy_guide(read->depth_clone.Get(), read->depth.GetAddressOf())) {
    read->depth.Reset();
    read->depth_clone.Reset();
  }
  if ((read->motion == nullptr && read->depth == nullptr) || FAILED(read->reader->Close())) return;
  if (submission::RegisterGuideRead(*capture->sr_recording, read)) {
    capture->dx12_guide_read = std::move(read);
  }
}

inline void CapturePresentGuides(
    ID3D12GraphicsCommandList* command_list,
    const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters,
    D3D12_RESOURCE_STATES motion_state,
    D3D12_RESOURCE_STATES depth_state, bool mixed_predecessor, bool successful_dlss_sr, bool standalone_camera_only) {
  ID3D12Resource* const output = GetD3D12Resource(parameters, NVSDK_NGX_Parameter_Output);
  const bool nr_enabled = enabled.load(std::memory_order_relaxed) && !standalone_camera_only;
  const bool nr_wants_guides = nr_enabled && (mixed_predecessor || screenshot::WantsFinalPresent()
      || diagnostics::GuideMode(debug_guide_mode.load(std::memory_order_relaxed),
                                present_guides.load(std::memory_order_relaxed)) != kPresentGuidesNever);
  const bool standalone_only = !nr_wants_guides;
  const auto source = features.find(handle);
  const auto output_resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output));
  const bool identified_sr = successful_dlss_sr && !mixed_predecessor && source != features.end()
      && EditReuseSourceConfirmed(handle, source->second) && source->second.sr_sequence != 0;
  auto capture_output = ResolvePresentSourceOutput(handle, output);
  const bool dlaa_admitted = identified_sr && EffectiveNativeDlaaEnabled()
      && capture_output && output_framerate::FindPresentColorOwnerForRoute(capture_output)
      && queue_tracking_active.load(std::memory_order_relaxed) && command_list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT;
  const bool observe_standalone = identified_sr && EffectiveIndependentFgEnabled()
      && queue_tracking_active.load(std::memory_order_relaxed)
      && command_list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT;
  output_framerate::OutputIdentity owner;
  const PresentStream* owner_stream = nullptr;
  if (observe_standalone) {
    const auto device = reinterpret_cast<uintptr_t>(source->second.source_device12_identity.Get());
    std::tie(owner, owner_stream) = FindStandaloneGuideOwner(device, capture_output, false);
  }
  const auto frontend = (owner_stream != nullptr ? owner_stream->temporal_frontend : 0);
  const PresentStream* copy_owner = nullptr;
  if (owner_stream != nullptr && output_resource != 0 && source->second.source_feature == kFeatureDlss
      && (!nr_enabled || hook_point.load(std::memory_order_relaxed) == kHookPresent)) {
    bool ambiguous = false;
    const auto direct_output = output_framerate::FindPresentOwner(0, output_resource, &ambiguous);
    // This is only a candidate. The game must still submit the actual
    // backbuffer copy on an ordered queue before the reader can be consumed.
    if (!direct_output && !ambiguous) {
      copy_owner = owner_stream;
    }
  }
  bool standalone_admitted = false;
  if (standalone_only && owner
      && submission::list_identity_fallbacks.load(std::memory_order_relaxed) == 0) {
    const auto& sl_source = streamline_output_context;
    if (!capture_output && sl_source.source && !sl_source.source_ambiguous && sl_source.local_output
        && sl_source.source->handle == reinterpret_cast<uintptr_t>(handle)
        && sl_source.source->generation == source->second.source_generation
        && sl_source.source->resource == output_resource && sl_source.local_output->resource == output_resource
        && sl_source.source->resource_generation != 0
        && sl_source.source->resource_generation == sl_source.local_output->resource_generation
        && sl_source.local_output->owner == owner) {
      capture_output = output_framerate::ResolveRegisteredPresentOutput(owner);
    }
    standalone_admitted = copy_owner != nullptr || owner == output_framerate::FindPresentColorOwnerForRoute(capture_output);
  }
  if (!nr_enabled && !standalone_admitted && !dlaa_admitted) return;
  if (successful_dlss_sr && output != nullptr) {
    const auto resource = reinterpret_cast<const void*>(output_resource);
    if (!SuppressCommandStateObservation()) {
      ObserveOrdinaryPresentProducerLocked(resource, command_list);
    }
    if (standalone_admitted || output_framerate::FindPresentOutput(0, output_resource)) {
      submission::SetRecordingOwner(command_list, submission::RecordingOwner::kBorrowedGame, true);
      submission::TrackUse(command_list, output, submission::UseKind::kOutputColor,
          {.resource = resource, .subresource = 0,
           .version = source != features.end() ? source->second.sr_sequence : 0});
    }
  }
  // One capture per evaluate chain, admitted like an after-path pass: a real
  // NGX entry owns the stream, so the same slEvaluateFeature's Streamline
  // fallback stays out, and the outer entry of a plugin->core chain is the
  // inner one's mirror.  Through v8.0.1 neither held here: every Streamline
  // title's evaluate also ran the fallback (a second capture, or a "capture
  // lacks" warning), and every nested chain captured twice per frame, which
  // halved the frame generation cadence.  The evaluate's terminal is counted
  // here, so the mirror is not also counted as lending its guides.
  const bool nr_output_pass = nr_enabled && output != nullptr && !mixed_predecessor;
  const bool nr_admitted = !nr_output_pass || AdmitOutputPass(output, handle);
  if (!nr_admitted && !standalone_admitted && !dlaa_admitted) return;
  if (nr_output_pass && nr_admitted) {
    RecordOutputPass(output, handle);
    if (successful_dlss_sr && ObservesPresentBaseFrames() && present_base_capture_active.load(std::memory_order_relaxed)) {
      const auto identity = reinterpret_cast<const void*>(output_resource);
      for (auto& set : present_guide_sets) {
        if (set.base_frame.source == identity || set.base_frame.backbuffer == identity) {
          ClearPresentSource(&set);
        }
      }
    }
  }
  if (nr_enabled && !mixed_predecessor && nr_admitted) CountNrDecline(NrDeclineReason::kPresentHook);
  // SDK tags supply this output's guides while it is owned by XeFG. Copies
  // for an independent output have their own lifetime and remain useful.
  if (!mixed_predecessor && capture_output && !fg::xefg::QueryOrdinaryPresent(0, output_resource, capture_output).allowed) return;
  if (standalone_only && !standalone_admitted) return;
  ID3D12Resource* motion =
      GetD3D12Resource(parameters, NVSDK_NGX_Parameter_MotionVectors);
  ID3D12Resource* depth = GetD3D12Resource(parameters, NVSDK_NGX_Parameter_Depth);
  if ((!standalone_only && motion == nullptr && depth == nullptr) || output == nullptr
      || (mixed_predecessor && (motion == nullptr || depth == nullptr))) return;
  const D3D12_RESOURCE_DESC motion_desc = (motion != nullptr ? motion->GetDesc() : D3D12_RESOURCE_DESC{});
  const D3D12_RESOURCE_DESC depth_desc = (depth != nullptr ? depth->GetDesc() : D3D12_RESOURCE_DESC{});
  const D3D12_RESOURCE_DESC output_desc = output->GetDesc();
  const bool independent_inputs = (standalone_only || owner_stream != nullptr) && !mixed_predecessor;
  const bool allow_partial_guides = independent_inputs || (!mixed_predecessor && !TemporalGuideEstimationEnabled());
  for (const auto& [resource, desc] : {std::pair{&motion, &motion_desc}, std::pair{&depth, &depth_desc}}) {
    if (*resource != nullptr && (desc->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
                                || desc->DepthOrArraySize != 1 || desc->SampleDesc.Count != 1)) {
      if (!allow_partial_guides) return;
      *resource = nullptr;
    }
  }
  FeatureState contract = DeriveFeatureState(parameters);
  D3D12_RESOURCE_DESC color_desc = {};
  if (ID3D12Resource* const color = GetD3D12Resource(parameters, NVSDK_NGX_Parameter_Color);
      color != nullptr) {
    color_desc = color->GetDesc();
  }
  if (!CompletePresentContract(handle, static_cast<uint32_t>(color_desc.Width),
                               color_desc.Height, &contract)) {
    return;
  }
  bool full_sr_output = false;
  if (identified_sr) {
    const auto created = create_contracts.find(handle);
    if (created != create_contracts.end() && created->second.source_generation == source->second.source_generation) {
      const auto& creation = created->second;
      const bool output_subrect = (contract.has_output_subrects_switch ? contract.output_subrects_enabled
                                                                     : creation.output_subrects_enabled);
      full_sr_output = creation.declared_output_width == output_desc.Width
          && creation.declared_output_height == output_desc.Height
          && (!output_subrect || (contract.output_x == 0 && contract.output_y == 0));
    }
  }
  if (owner_stream != nullptr && full_sr_output) {
    const bool low_res_motion = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
    const auto motion_width = (low_res_motion ? contract.input_width : static_cast<uint32_t>(output_desc.Width));
    const auto motion_height = (low_res_motion ? contract.input_height : output_desc.Height);
    if (motion != nullptr && !SubrectFits(contract.motion_x, contract.motion_y, motion_width, motion_height, motion_desc)) {
      motion = nullptr;
    }
    if (depth != nullptr && !SubrectFits(contract.depth_x, contract.depth_y, contract.input_width, contract.input_height, depth_desc)) {
      depth = nullptr;
    }
  }
  if (copy_owner != nullptr && (!full_sr_output || (motion == nullptr && depth == nullptr)
      || output == motion || output == depth || output_desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
      || output_desc.MipLevels != 1 || output_desc.DepthOrArraySize != 1 || output_desc.SampleDesc.Count != 1
      || (output_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0)) {
    copy_owner = nullptr;
  }
  const auto direct_owner = (full_sr_output && owner && output != motion && output != depth
      && output_framerate::MatchPresentColorOwner(capture_output, output_resource) == owner
      ? owner : output_framerate::OutputIdentity{});
  if (standalone_only && !direct_owner && copy_owner == nullptr && !dlaa_admitted) return;
  bool exact_guide_states = true;
  if (const auto* states = streamline_output_context.guide_states;
      states != nullptr && (direct_owner || copy_owner != nullptr)) {
    // The NGX contract alone does not describe Streamline's outer transitions.
    std::optional<D3D12_RESOURCE_STATES> motion_read;
    std::optional<D3D12_RESOURCE_STATES> depth_read;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> native;
    if (states->list != nullptr) {
      native.Attach(NativeStreamlineCommandList(reinterpret_cast<sl::CommandBuffer*>(command_list)));
      if (native.Get() == states->list) {
        motion_read = states->Read(renodx::utils::directx::NativeIdentity(motion));
        depth_read = states->Read(renodx::utils::directx::NativeIdentity(depth));
      }
    }
    constexpr auto shader_read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
        | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const bool motion_ordered = motion == nullptr || (motion_read && (*motion_read & shader_read) != 0);
    const bool depth_ordered = depth == nullptr || (depth_read && (*depth_read & shader_read) != 0);
    if (independent_inputs) {
      if (!motion_ordered) motion = nullptr;
      if (!depth_ordered) depth = nullptr;
    }
    exact_guide_states = independent_inputs || (motion_ordered && depth_ordered);
    if (!exact_guide_states && standalone_only) return;
    if (exact_guide_states) {
      motion_state = motion_read.value_or(motion_state);
      depth_state = depth_read.value_or(depth_state);
    }
  }
  PresentBaseFrame base_frame;
  if (!standalone_only && successful_dlss_sr && !mixed_predecessor && motion != nullptr && depth != nullptr
      && ObservesPresentBaseFrames()
      && std::ranges::any_of(present_streams, [](const auto& entry) { return entry.second.base_frame_epoch != 0; })
      && submission::list_identity_fallbacks.load(std::memory_order_relaxed) == 0) {
    const auto source = features.find(handle);
    if (source != features.end() && source->second.source_feature == kFeatureDlss
        && EditReuseSourceConfirmed(handle, source->second) && source->second.sr_sequence != 0
        && output_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && output_desc.MipLevels == 1
        && output_desc.DepthOrArraySize == 1 && output_desc.SampleDesc.Count == 1
        && output_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
        && (output_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0
        && !contract.output_subrects_enabled && contract.output_x == 0 && contract.output_y == 0
        && contract.declared_output_width == output_desc.Width && contract.declared_output_height == output_desc.Height
        && output != motion && output != depth
        && std::isfinite(contract.motion_scale_x) && std::isfinite(contract.motion_scale_y)
        && contract.motion_scale_x != 0.f && contract.motion_scale_y != 0.f
        && ((contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0
            || (motion_desc.Width == output_desc.Width && motion_desc.Height == output_desc.Height))
        && command_list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT
        && queue_tracking_active.load(std::memory_order_relaxed)
        && InstallMixedPresentCopyHooks(command_list) && InstallPresentSourceHooks(command_list)) {
      auto* native_list = command_list;
      renodx::utils::directx::NativeFromReShadeProxy(&native_list);
      base_frame = {.source = renodx::utils::directx::NativeIdentity(output),
          .recording = submission::RecordingIdentity(command_list),
          .native_list = native_list,
          .sequence = source->second.sr_sequence, .source_generation = source->second.source_generation,
          .source_resource_generation = AdaptiveResourceGeneration(output),
          .configuration = configuration_generation.load(std::memory_order_relaxed)};
    }
  }
  const bool ordinary_dx12_nr = identified_sr && nr_output_pass && nr_admitted && !observe_standalone
      && !dlaa_admitted && !screenshot::WantsFinalPresent() && hook_point.load(std::memory_order_relaxed) == kHookPresent;
  PresentGuideSet* const target = NextPresentCaptureSet(ordinary_dx12_nr || owner_stream != nullptr);
  if (target == nullptr) return;
  ID3D12Device* device = nullptr;
  if (FAILED(command_list->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr) return;
  const void* const device_identity = renodx::utils::directx::NativeIdentity(device);
  const uint64_t output_generation = (identified_sr ? AdaptiveResourceGeneration(output) : 0);
  if (standalone_only && (output_resource == 0 || output_generation == 0
                          || (copy_owner != nullptr ? owner.device : capture_output.device) != reinterpret_cast<uintptr_t>(device_identity)
                          || source->second.source_device12_identity.Get() != device_identity)) {
    device->Release();
    return;
  }
  // Reallocation may succeed for only one guide. Until both copies are
  // recorded and StampPresentCapture publishes them, this slot is not a
  // readable capture, even if it previously held a completed older frame.
  const auto retired_read = TakeRetiredGuideRead(*target);
  target->serial = 0;
  ClearStandaloneCopy(target);
  target->cold_layout = {};
  // Same shape as the game's guide, mip 0 only, resting in the evaluate's
  // read state. A shape or native-device change retires the old clone;
  // matching descriptions do not make resources cross-device copyable.
  const auto ensure_clone = [&](ID3D12Resource** clone, const D3D12_RESOURCE_DESC& source,
                                const wchar_t* name) {
    if (*clone != nullptr) {
      const D3D12_RESOURCE_DESC have = (*clone)->GetDesc();
      if (target->device_identity == device_identity
          && have.Width == source.Width && have.Height == source.Height
          && have.Format == source.Format && have.Flags == source.Flags) {
        return true;
      }
      RetirePresentResource(clone);
    }
    D3D12_RESOURCE_DESC desc = source;
    desc.MipLevels = 1;
    desc.Alignment = 0;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
            IID_PPV_ARGS(clone)))
        || *clone == nullptr) {
      *clone = nullptr;
      LogPresent(reshade::log::level::error,
                 "a DLSS guide capture surface could not be created (format "
                     + std::to_string(static_cast<uint32_t>(source.Format)) + ' '
                     + std::to_string(source.Width) + 'x'
                     + std::to_string(source.Height) + ')');
      return false;
    }
    (*clone)->SetName(name);
    return true;
  };
  if (motion == nullptr) RetirePresentResource(&target->motion);
  if (depth == nullptr) RetirePresentResource(&target->depth);
  const bool motion_cloned = motion == nullptr
      || ensure_clone(&target->motion, motion_desc, L"" NR_NEXUS_NAME " present motion capture");
  const bool depth_cloned = (motion_cloned || allow_partial_guides)
      && (depth == nullptr || ensure_clone(&target->depth, depth_desc, L"" NR_NEXUS_NAME " present depth capture"));
  if (!allow_partial_guides && (!motion_cloned || !depth_cloned)) {
    device->Release();
    return;
  }
  if (!motion_cloned) motion = nullptr;
  if (!depth_cloned) depth = nullptr;
  if (allow_partial_guides && motion == nullptr && depth == nullptr) {
    device->Release();
    return;
  }
  target->device_identity = device_identity;
  target->source_handle = handle;
  device->Release();
  auto* native_list = command_list;
  const bool unpredicated_clones = [&] {
    if (!exact_guide_states || (!direct_owner && copy_owner == nullptr)
        || (motion == nullptr && depth == nullptr)) return false;
    renodx::utils::directx::NativeFromReShadeProxy(&native_list);
    return InstallCommandListStateHooks(native_list) && InstallNativeCmdReset(native_list)
        && InstallPresentSourceHooks(native_list) && PresentSourceUnpredicated(native_list);
  }();
  if (copy_owner != nullptr && !unpredicated_clones && !nr_enabled && !capture_output) return;
  {
    // DLSS guide 3.4: the inputs are in NON_PIXEL_SHADER_RESOURCE at the
    // evaluate and DLSS leaves them there; Streamline tags declare theirs.
    // Subresource 0 only, as the after path treats the output.
    const InjectedCommandScope injected;
    const std::pair<ID3D12Resource*, D3D12_RESOURCE_STATES> sources[] = {
        {motion, motion_state}, {depth, depth_state}};
    ID3D12Resource* const clones[] = {target->motion, target->depth};
    for (size_t i = 0; i < 2; ++i) {
      if (sources[i].first == nullptr) continue;
      Transition(command_list, sources[i].first, sources[i].second,
                 D3D12_RESOURCE_STATE_COPY_SOURCE, 0u);
      Transition(command_list, clones[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                 D3D12_RESOURCE_STATE_COPY_DEST);
      CopyMip0(command_list, clones[i], sources[i].first);
      Transition(command_list, clones[i], D3D12_RESOURCE_STATE_COPY_DEST,
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      Transition(command_list, sources[i].first, D3D12_RESOURCE_STATE_COPY_SOURCE,
                 sources[i].second, 0u);
    }
  }
  StampPresentCapture(target, contract, static_cast<uint32_t>(output_desc.Width),
                      output_desc.Height, false, standalone_only);
  target->dx12_full_sr_output = full_sr_output;
  target->dx12_guide_read_required = direct_owner || copy_owner != nullptr;
  target->mixed_predecessor = mixed_predecessor;
  target->output = capture_output;
  target->native_motion_source = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(motion));
  target->native_depth_source = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(depth));
  if (identified_sr && output_resource != 0 && output_generation != 0
      && source->second.source_device12_identity.Get() == device_identity) {
    target->sr_source = {.handle = reinterpret_cast<uintptr_t>(handle), .generation = source->second.source_generation,
        .device = reinterpret_cast<uintptr_t>(device_identity), .resource = output_resource,
        .resource_generation = output_generation};
    target->sr_sequence = source->second.sr_sequence;
    target->sr_configuration = configuration_generation.load(std::memory_order_relaxed);
    target->sr_recording = submission::ObserveRecording(command_list);
    if (target->sr_recording != nullptr && !target->mixed_predecessor
        && (dlaa_admitted || owner_stream != nullptr)) {
      target->observes_scene_writes = InstallMixedPresentCopyHooks(command_list) && InstallPresentSourceHooks(command_list);
      if (target->observes_scene_writes) {
        submission::TrackUse(command_list, target->sr_recording.get());
        for (const auto& write : standalone_scene_writes) {
          if (write.output == target->output && write.resource == output_resource
              && write.resource_generation == output_generation && write.recording != target->sr_recording) {
            target->scene_writes.push_back(write);
          }
        }
      }
    }
    const auto& sl_source = streamline_output_context;
    const auto& receipt = sl_source.camera;
    if (exact_guide_states && target->sr_recording && target->native_motion_source != 0
        && source->second.source_feature == kFeatureDlss && sl_source.source == target->sr_source
        && receipt && receipt->constants && receipt->configuration == target->sr_configuration) {
      const auto& camera = *receipt->constants;
      if (contract.has_jitter && camera.jitter_x == contract.jitter_x && camera.jitter_y == contract.jitter_y
          && GetInt(parameters, NVSDK_NGX_Parameter_Reset, -1) == static_cast<int32_t>(camera.reset)
          && (depth == nullptr || camera.depth_inverted
              == ((contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0))
          && camera.motion_jittered == ((contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0)
          && !contract.output_subrects_enabled && contract.output_x == 0 && contract.output_y == 0
          && contract.declared_output_width == output_desc.Width && contract.declared_output_height == output_desc.Height) {
        target->streamline_camera = receipt;
      }
    }
  }
  target->base_frame = base_frame;
  target->marker = reinterpret_cast<const void*>(kPresentGuideMarkerPrefix | target->serial);
  submission::SetRecordingOwner(command_list, submission::RecordingOwner::kBorrowedGame);
  if (target->motion != nullptr) submission::TrackUse(command_list, target->motion, submission::UseKind::kIndependentGuide);
  if (target->depth != nullptr) submission::TrackUse(command_list, target->depth, submission::UseKind::kIndependentGuide);
  submission::TrackUse(command_list, target->marker, submission::UseKind::kIndependentGuide);
  if (unpredicated_clones && target->observes_scene_writes && copy_owner != nullptr) {
    target->native_copy_tail = {.list = native_list, .owner = owner, .frontend = frontend,
        .buffer_generation = copy_owner->standalone_dx12_buffer_generation};
    standalone_copy_lists[target - present_guide_sets].store(native_list, std::memory_order_release);
    const bool native_pair = target->motion != nullptr && target->depth != nullptr
        && target->contract.has_jitter && !screenshot::WantsFinalPresent();
    if (target->streamline_camera != nullptr || native_pair) {
      // Color ownership may only become known in a later recording. Capture
      // the guides while this exact SR recording still owns their versions.
      RegisterPresentGuideRead(target, native_list, *copy_owner, 0, retired_read.get());
      if (native_pair && target->dx12_guide_read && target->dx12_guide_read->motion && target->dx12_guide_read->depth) {
        target->dx12_ordered_sr_output = copy_owner->application_output;
        auto& rows = target->dx12_view_rows;
        target->dx12_sr_format = output_desc.Format;
        // A finished capture can be recycled before the CPU has inspected
        // its image. Preserve that strip until the next application window.
        if (copy_owner->dx12_view.pending.rows != &rows && copy_owner->dx12_view.WantsRows(target->sr_source)) {
          rows.Record(command_list, output, output_desc, device_identity, target->serial);
        }
        if (const auto* provider = sr::SourceScope::current) target->dx12_sr_read.returned_state = provider->output_state;
        standalone_sr_watch.Watch(*target, output);
        // A worker may have recorded the final copy before the SR list was
        // closed. Its forward must still follow the private reader.
        target->ObservePendingBufferWrites(standalone_scene_writes);
      }
    }
  } else if (unpredicated_clones && target->observes_scene_writes && direct_owner) {
    const auto stream = present_streams.find(reinterpret_cast<const void*>(direct_owner.swapchain));
    if (stream != present_streams.end() && stream->second.application_output == capture_output
        && stream->second.temporal_frontend == frontend) {
      RegisterPresentGuideRead(target, native_list, stream->second, output_resource, retired_read.get());
    }
  }
  if (!standalone_only && successful_dlss_sr && !mixed_predecessor && motion != nullptr && depth != nullptr
      && capture_output && WarmPresentColorConfigured()) {
    const auto owner = output_framerate::FindPresentColorOwnerForRoute(capture_output);
    if (owner && owner.device == reinterpret_cast<uintptr_t>(device_identity)
        && SubrectFits(contract.motion_x, contract.motion_y, contract.input_width, contract.input_height, motion_desc)
        && SubrectFits(contract.depth_x, contract.depth_y, contract.input_width, contract.input_height, depth_desc)) {
      target->cold_layout = {.owner = owner, .configuration = configuration_generation.load(),
          .serial = target->serial, .recording = submission::ObserveRecording(command_list)};
    }
  }
  if (target->base_frame.source != nullptr) {
    present_source_lists[target - present_guide_sets].store(base_frame.native_list, std::memory_order_release);
    present_base_capture_active.store(true, std::memory_order_relaxed);
  }
}

inline void CaptureAdaptivePresentSource(ID3D12GraphicsCommandList* list,
    const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters) {
  if (!ObservesAdaptiveSourceDelivery() || successful_sr_device == nullptr || !CreatedSrHandle(handle)
      || !submission::HasEverTrackedUses()
      || submission::list_identity_fallbacks.load(std::memory_order_relaxed) != 0
      || !queue_tracking_active.load(std::memory_order_relaxed)
      || !std::ranges::any_of(present_streams, [](const auto& entry) { return entry.second.base_frame_epoch != 0; })) return;
  const auto source = features.find(handle);
  auto* output = GetD3D12Resource(parameters, NVSDK_NGX_Parameter_Output);
  if (source == features.end() || source->second.source_generation == 0 || source->second.sr_sequence == 0
      || output == nullptr || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
  const auto desc = output->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.MipLevels != 1
      || desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1
      || !InstallMixedPresentCopyHooks(list) || !InstallPresentSourceHooks(list)) return;
  const auto resource = renodx::utils::directx::NativeIdentity(output);
  const auto generation = AdaptiveResourceGeneration(output);
  if (resource == nullptr || generation == 0) return;
  for (auto& set : present_guide_sets) {
    if (set.base_frame.source == resource) {
      ClearPresentSource(&set);
    }
  }
  auto* capture = NextPresentCaptureSet();
  if (capture == nullptr) return;
  auto* native_list = list;
  renodx::utils::directx::NativeFromReShadeProxy(&native_list);
  // A zero guide serial keeps this metadata out of every guide consumer.
  // Its marker uses the existing submission tracker; no guide copies are needed.
  capture->serial = 0;
  capture->mixed_predecessor = false;
  capture->source_handle = handle;
  capture->device_identity = renodx::utils::directx::NativeIdentity(successful_sr_device);
  capture->d3d11 = false;
  capture->completed_fence = {};
  capture->completed_value = 0;
  capture->completed_multiple_queues = false;
  capture->base_frame = {.source = resource, .recording = submission::RecordingIdentity(list),
      .native_list = native_list, .sequence = source->second.sr_sequence,
      .source_generation = source->second.source_generation, .source_resource_generation = generation,
      .configuration = configuration_generation.load(std::memory_order_relaxed)};
  capture->marker = reinterpret_cast<const void*>(kPresentGuideMarkerPrefix | ++present_capture_serial);
  submission::SetRecordingOwner(list, submission::RecordingOwner::kBorrowedGame);
  submission::TrackUse(list, capture->marker, submission::UseKind::kIndependentGuide);
  present_source_lists[capture - present_guide_sets].store(native_list, std::memory_order_release);
}

// The Direct3D 11 capture: the bridge's evaluate hook (Ngx11Evaluate) calls
// it under runtime_mutex after the game's real evaluate.  Same contract and
// sets as CapturePresentGuides.  The clones live on the game's native device
// and keep the source's format and binds, so a depth-stencil capture still
// takes the bridge's depth conversion at the present.  The copies run on the
// game's immediate context, which also runs the present's bridge copies, so
// the context orders each capture before every present that reads it.  A
// deferred context would order nothing and captures nothing (Optional then
// runs the present on neutral guides, Required declines it).
inline bool CapturePresentGuides11(
    ID3D11DeviceContext* context,
    const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters,
    const BridgeSrAttempt& sr_attempt, bool require_camera, bool independent_only) {
  const bool nr_wants_guides = !independent_only && enabled.load(std::memory_order_relaxed) && (screenshot::WantsFinalPresent()
      || diagnostics::GuideMode(debug_guide_mode.load(std::memory_order_relaxed),
                                present_guides.load(std::memory_order_relaxed)) != kPresentGuidesNever);
  const bool standalone_only = !nr_wants_guides;
  const bool require_owner = standalone_only || require_camera;
  const auto frontend = (require_owner ? standalone_xefg_frontend.load(std::memory_order_acquire) : 0);
  const bool standalone = frontend != 0 && EffectiveIndependentFgEnabled();
  const bool dlaa = !require_camera && EffectiveNativeDlaaEnabled();
  if (require_owner && ((!EffectiveIndependentFgEnabled() && !dlaa)
                        || sr_attempt.sequence == 0)) return false;
  if (context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED) {
    static bool said = false;  // runtime_mutex
    if (!std::exchange(said, true)) {
      LogPresent(reshade::log::level::warning,
                 "a Direct3D 11 DLSS evaluate on a deferred context lends the"
                 " present no guides");
    }
    return false;
  }
  const auto texture = [parameters](const char* key) -> ID3D11Texture2D* {
    ID3D11Resource* const resource = bridge::GetD3D11Resource(parameters, key);
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    if (resource != nullptr) resource->GetType(&dimension);
    return dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D
               ? static_cast<ID3D11Texture2D*>(resource)
               : nullptr;
  };
  ID3D11Texture2D* motion = texture(NVSDK_NGX_Parameter_MotionVectors);
  ID3D11Texture2D* depth = texture(NVSDK_NGX_Parameter_Depth);
  ID3D11Texture2D* const output = texture(NVSDK_NGX_Parameter_Output);
  if ((!standalone_only && motion == nullptr && depth == nullptr) || output == nullptr) return false;
  const auto output_resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(output));
  auto capture_output = output_framerate::FindPresentOutput(0, output_resource);
  const auto source = features.find(handle);
  const bool identified_sr = sr_attempt.sequence != 0 && source != features.end()
      && EditReuseSourceConfirmed(handle, source->second)
      && source->second.source_generation == sr_attempt.generation && source->second.sr_sequence == sr_attempt.sequence;
  bool ordered_output = false;
  if (!capture_output && identified_sr && !require_camera && EffectiveIndependentFgEnabled()) {
    const auto device = reinterpret_cast<uintptr_t>(source->second.source_device11_identity.Get());
    bool ambiguous = false;
    const auto direct_owner = output_framerate::FindPresentOwner(0, output_resource, &ambiguous);
    if (device != 0 && !direct_owner && !ambiguous) {
      // Candidate only: no direct color identity is granted to this SR texture.
      if (const auto match = FindStandaloneGuideOwner(device, {}, true); match.second != nullptr) {
        capture_output = match.second->application_output;
        ordered_output = true;
      }
    }
  }
  const auto owner = output_framerate::FindPresentColorOwnerForRoute(capture_output);
  const auto stream = (owner ? present_streams.find(reinterpret_cast<const void*>(owner.swapchain))
                             : present_streams.end());
  const bool fg_owner = identified_sr && stream != present_streams.end() && stream->second.temporal_fg_owner
      && stream->second.application_output == capture_output;
  if (require_owner) {
    if (!owner || !identified_sr) return false;
    // A pending engine change does not change the installed window. VFG
    // consumes only color; DLAA can still read an exact backbuffer capture.
    if (fg_owner && stream->second.temporal_fg_ui.installed_engine == ui::independent_fg_panel::Engine::NVIDIA_VFG
        && (!dlaa || ordered_output)) return false;
    if (require_camera) {
      if (!standalone || owner != output_framerate::MatchNativeSwapchain(frontend)) return false;
    } else if (!dlaa && !fg_owner) {
      return false;
    }
  }
  const bool allow_partial_guides = standalone_only || fg_owner || require_camera || !TemporalGuideEstimationEnabled();
  D3D11_TEXTURE2D_DESC motion_desc = {};
  D3D11_TEXTURE2D_DESC depth_desc = {};
  D3D11_TEXTURE2D_DESC output_desc = {};
  D3D11_TEXTURE2D_DESC color_desc = {};
  if (motion != nullptr) motion->GetDesc(&motion_desc);
  if (depth != nullptr) depth->GetDesc(&depth_desc);
  output->GetDesc(&output_desc);
  if (ID3D11Texture2D* const color = texture(NVSDK_NGX_Parameter_Color); color != nullptr) {
    color->GetDesc(&color_desc);
  }
  for (const auto& [resource, desc] : {std::pair{&motion, &motion_desc}, std::pair{&depth, &depth_desc}}) {
    if (*resource != nullptr && (desc->ArraySize != 1 || desc->SampleDesc.Count != 1)) {
      if (!allow_partial_guides) return false;
      *resource = nullptr;
    }
  }
  // The block holds D3D11 pointers, so its contract is read through a view
  // that answers no resource at all.
  const bridge::ParameterView view(parameters, nullptr);
  FeatureState contract = DeriveFeatureState(&view);
  if (!CompletePresentContract(handle, color_desc.Width, color_desc.Height, &contract)) {
    return false;
  }
  bool full_sr_output = false;
  if (identified_sr) {
    const auto created = create_contracts.find(handle);
    if (created != create_contracts.end() && created->second.source_generation == sr_attempt.generation) {
      const auto& creation = created->second;
      const bool output_subrect = (contract.has_output_subrects_switch ? contract.output_subrects_enabled
                                                                     : creation.output_subrects_enabled);
      full_sr_output = creation.declared_output_width == output_desc.Width
          && creation.declared_output_height == output_desc.Height
          && (!output_subrect || (contract.output_x == 0 && contract.output_y == 0));
    }
  }
  if (ordered_output && !full_sr_output) {
    if (require_owner) return false;
    ordered_output = false;
    capture_output = {};
  }
  bool ordered_motion = false;
  bool ordered_depth = false;
  if (fg_owner && full_sr_output) {
    const bool low_res_motion = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
    const auto motion_width = (low_res_motion ? contract.input_width : output_desc.Width);
    const auto motion_height = (low_res_motion ? contract.input_height : output_desc.Height);
    ordered_motion = motion != nullptr && SubrectFits(contract.motion_x, contract.motion_y, motion_width, motion_height,
                                                       motion_desc.Width, motion_desc.Height);
    ordered_depth = depth != nullptr && SubrectFits(contract.depth_x, contract.depth_y, contract.input_width, contract.input_height,
                                                    depth_desc.Width, depth_desc.Height);
    if (!ordered_output || standalone_only) {
      if (!ordered_motion) motion = nullptr;
      if (!ordered_depth) depth = nullptr;
    }
  }
  const auto& receipt = sr_attempt.camera;
  const bool camera_matches = require_camera && receipt && receipt->constants && !receipt->pending_write
      && receipt->configuration == configuration_generation.load(std::memory_order_relaxed)
      && output == sr_attempt.output && motion != nullptr && motion == sr_attempt.motion
      && (depth == nullptr || depth == sr_attempt.depth)
      && contract.has_jitter && receipt->constants->jitter_x == contract.jitter_x
      && receipt->constants->jitter_y == contract.jitter_y
      && GetInt(&view, NVSDK_NGX_Parameter_Reset, -1) == static_cast<int32_t>(receipt->constants->reset)
      && (depth == nullptr || receipt->constants->depth_inverted
          == ((contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0))
      && receipt->constants->motion_jittered == ((contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0)
      && !contract.output_subrects_enabled && contract.output_x == 0 && contract.output_y == 0
      && contract.declared_output_width == output_desc.Width && contract.declared_output_height == output_desc.Height;
  if (require_camera && !camera_matches) return false;
  PresentGuideSet* const target = NextPresentCaptureSet();
  if (target == nullptr) return false;
  ID3D11DeviceContext* native = context;
  renodx::utils::directx::NativeFromReShadeProxy(&native);
  ID3D11Device* device = nullptr;
  native->GetDevice(&device);
  if (device == nullptr) return false;
  const void* const device_identity = renodx::utils::directx::NativeIdentity(device);
  if (require_owner && (capture_output.device != reinterpret_cast<uintptr_t>(device_identity)
                          || source->second.source_device11_identity.Get() != device_identity)) {
    device->Release();
    return false;
  }
  target->serial = 0;
  const auto ensure_clone = [&](ID3D11Texture2D** clone, const D3D11_TEXTURE2D_DESC& source) {
    if (*clone != nullptr) {
      D3D11_TEXTURE2D_DESC have = {};
      (*clone)->GetDesc(&have);
      if (target->device_identity == device_identity
          && have.Width == source.Width && have.Height == source.Height
          && have.Format == source.Format && have.BindFlags == source.BindFlags) {
        return true;
      }
      ReleaseCom(*clone);
    }
    D3D11_TEXTURE2D_DESC desc = source;
    desc.MipLevels = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = 0;
    desc.MiscFlags = 0;
    if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, clone)) && *clone != nullptr) {
      return true;
    }
    *clone = nullptr;
    LogPresent(reshade::log::level::error,
               "a Direct3D 11 DLSS guide capture surface could not be created (format "
                   + std::to_string(static_cast<uint32_t>(source.Format)) + ' '
                   + std::to_string(source.Width) + 'x' + std::to_string(source.Height)
                   + ')');
    return false;
  };
  if (motion == nullptr) ReleaseCom(target->motion11);
  if (depth == nullptr) ReleaseCom(target->depth11);
  const bool motion_cloned = motion == nullptr || ensure_clone(&target->motion11, motion_desc);
  const bool depth_cloned = (motion_cloned || allow_partial_guides)
      && (depth == nullptr || ensure_clone(&target->depth11, depth_desc));
  if ((require_camera && !motion_cloned) || (!allow_partial_guides && (!motion_cloned || !depth_cloned))) {
    device->Release();
    return false;
  }
  if (!motion_cloned) motion = nullptr;
  if (!depth_cloned) depth = nullptr;
  if (motion == nullptr && depth == nullptr && !require_camera && (fg_owner || nr_wants_guides)) {
    device->Release();
    return false;
  }
  target->device_identity = device_identity;
  target->source_handle = handle;
  device->Release();
  Microsoft::WRL::ComPtr<ID3D11Predicate> predicate;
  BOOL predicate_value = FALSE;
  if (motion != nullptr || depth != nullptr) {
    native->GetPredication(&predicate, &predicate_value);
  }
  const bool suspend_predication = standalone_only && predicate != nullptr;
  if (require_camera && predicate != nullptr && !suspend_predication) return false;
  if (ordered_output && predicate != nullptr) {
    if (require_owner) return false;
    ordered_output = false;
    capture_output = {};
  }
  if (suspend_predication) {
    native->SetPredication(nullptr, FALSE);
  }
  if (motion != nullptr) {
    native->CopySubresourceRegion(target->motion11, 0, 0, 0, 0, motion, 0, nullptr);
  }
  if (depth != nullptr) {
    native->CopySubresourceRegion(target->depth11, 0, 0, 0, 0, depth, 0, nullptr);
  }
  if (suspend_predication) {
    native->SetPredication(predicate.Get(), predicate_value);
  }
  StampPresentCapture(target, contract, output_desc.Width, output_desc.Height, true, standalone_only);
  target->dx11_full_sr_output = full_sr_output;
  if (ordered_output && full_sr_output) {
    target->dx11_ordered_sr_output = capture_output;
    target->dx11_ordered_motion = ordered_motion && motion != nullptr;
    target->dx11_ordered_depth = ordered_depth && depth != nullptr;
  }
  const bool unpredicated = predicate == nullptr || suspend_predication;
  if (identified_sr && unpredicated) {
    target->native_motion_source = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(motion));
    target->native_depth_source = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(depth));
  }
  if (capture_output && identified_sr && unpredicated && source->second.source_device11_identity.Get() == device_identity) {
    if (!ordered_output) target->output = capture_output;
    target->sr_source = {.handle = reinterpret_cast<uintptr_t>(handle), .generation = sr_attempt.generation,
        .device = reinterpret_cast<uintptr_t>(device_identity), .resource = output_resource,
        .resource_generation = (ordered_output ? 0 : capture_output.generation)};
    target->sr_sequence = sr_attempt.sequence;
    target->sr_configuration = configuration_generation.load(std::memory_order_relaxed);
    target->sr_context = renodx::utils::directx::NativeIdentity(native);
    if (camera_matches && target->native_motion_source != 0) {
      target->streamline_camera = receipt;
    }
  }
  return !require_camera || target->streamline_camera != nullptr;
}

inline void CapturePresentGuides11(ID3D11DeviceContext* context, const NVSDK_NGX_Handle* handle,
                                  const NVSDK_NGX_Parameter* parameters) {
  CapturePresentGuides11(context, handle, parameters, BridgeSrAttempt{});
}

// The caller has selected the actual SR capture for this application S.
inline std::shared_ptr<const StreamlineCameraFrame> StandaloneStreamlineCamera11(
    const PresentStream& stream, const PresentGuideSet* native_guides) {
  if (native_guides == nullptr || native_guides->motion11 == nullptr || native_guides->native_motion_source == 0
      || !stream.standalone_source.complete_scene) return {};
  const auto& camera = native_guides->streamline_camera;
  const auto& current = stream.temporal_source.pair.current;
  if (!camera || !camera->confirmed || !camera->constants || camera->pending_write
      || camera->captured_ns <= stream.standalone_source_begin_ns || camera->captured_ns > native_guides->captured_ns
      || camera->configuration != configuration_generation.load(std::memory_order_relaxed)
      || native_guides->sr_source.resource_generation != stream.application_output.generation
      || stream.standalone_source.source_epoch != stream.temporal_epoch
      || stream.standalone_source.source_sequence != current.source.sequence
      || current.region.x != 0 || current.region.y != 0
      || current.region.width != native_guides->output_width || current.region.height != native_guides->output_height) return {};
  return camera;
}

inline void PublishStandaloneStreamlineCamera(PresentStream& stream,
    const std::shared_ptr<const StreamlineCameraFrame>& camera, temporal_backend::client::Delivery& delivery,
    const PresentGuideSet* capture, uint64_t epoch, uint64_t sequence) {
  if (!camera || capture == nullptr || capture->streamline_camera != camera || capture->native_motion_source == 0
      || !delivery.HasGuides(epoch, sequence)
      || !delivery.guides.motion_ready || delivery.motion_source != temporal_backend::MotionSourceDx12::NATIVE
      || (delivery.native_depth && (!delivery.native_depth_convention_known || delivery.native_depth_source == 0
          || delivery.native_depth_source != capture->native_depth_source))) return;
  delivery.native_motion_source = capture->native_motion_source;
  stream.standalone_explicit_camera = {.camera = camera, .frame = {epoch, sequence},
      .fence = delivery.fence.Get(), .value = delivery.value, .native_motion = delivery.native_motion_source,
      .native_depth = (delivery.native_depth ? delivery.native_depth_source : 0),
      .dx12_capture_serial = (capture->d3d11 ? 0 : capture->serial)};
}

// The Windows SDR white level of the display the swapchain presents to, in
// nits (DISPLAYCONFIG_SDR_WHITE_LEVEL: 1000 = 80 nits; 200 reads as the
// BT.2408 203, as the RenoDX swapchain utilities do), or 0.  Only while the
// display runs in HDR: with HDR off Windows reports 1000 (80 nits) whatever
// the player chose, which says nothing about where an HDR game put its
// white, so the fallback (NRDiffuseWhiteNits) decides instead.
inline float QueryPresentSdrWhite(reshade::api::swapchain* swapchain) {
  auto* const native = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native());
  IDXGIOutput* output = nullptr;
  if (native == nullptr || FAILED(native->GetContainingOutput(&output))
      || output == nullptr) {
    return 0.f;
  }
  DXGI_OUTPUT_DESC1 output_desc{};
  IDXGIOutput6* output6 = nullptr;
  const bool described = SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output6)))
                         && SUCCEEDED(output6->GetDesc1(&output_desc));
  ReleaseCom(output6);
  output->Release();
  if (!described || output_desc.ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
    return 0.f;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  LONG result = ERROR_INSUFFICIENT_BUFFER;
  UINT32 path_count = 0;
  while (result == ERROR_INSUFFICIENT_BUFFER) {
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count)
        != ERROR_SUCCESS) {
      return 0.f;
    }
    paths.resize(path_count);
    modes.resize(mode_count);
    result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                                &mode_count, modes.data(), nullptr);
  }
  if (result != ERROR_SUCCESS) return 0.f;
  for (UINT32 i = 0; i < path_count; ++i) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = paths[i].sourceInfo.adapterId;
    source.header.id = paths[i].sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS
        || wcscmp(source.viewGdiDeviceName, output_desc.DeviceName) != 0) {
      continue;
    }
    DISPLAYCONFIG_SDR_WHITE_LEVEL white{};
    white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
    white.header.size = sizeof(white);
    white.header.adapterId = paths[i].targetInfo.adapterId;
    white.header.id = paths[i].targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&white.header) != ERROR_SUCCESS) return 0.f;
    const float nits = static_cast<float>(white.SDRWhiteLevel) / 1000.f * 80.f;
    return nits == 200.f ? 203.f : nits;
  }
  return 0.f;
}

// The parameter block ProcessInline reads for a stream (on Direct3D 11 the
// bridge reads it first, as it reads a game's D3D11 DLSS block): Color =
// Output = the frame, the guides and their contract, the motion share of a
// game frame this frame moves, and the Reset.  Caller holds runtime_mutex.
inline bridge::OwnedParameters& FillPresentBlock(
    PresentStream* stream, void* frame, void* motion, void* depth,
    const FeatureState& contract, uint32_t width, uint32_t height,
    float motion_share, int reset, bool neutral_model = false,
    const NVSDK_NGX_Handle* guide_source = nullptr, const NVSDK_NGX_Handle* shared_model = nullptr,
    bool ordinary_optional_guides = false) {
  const uint64_t source_generation = (guide_source != nullptr ? contract.source_generation : 0);
  if (stream->history_guide_source != guide_source
      || stream->history_guide_generation != source_generation) {
    // Present shares a model across captures. Equal dimensions and flags do
    // not make two source features (or a recreated handle) share History.
    const bool availability_changed = (stream->history_guide_source == nullptr) != (guide_source == nullptr);
    stream->history_guide_source = guide_source;
    stream->history_guide_generation = source_generation;
    ResetPresentStreamHistory(stream, kResetSourceChange);
    ObserveLocalHistoryReset(stage_plan::Stage::PRESENT, source_generation, kResetSourceChange,
        ordinary_optional_guides && availability_changed);
  }
  bridge::OwnedParameters& block = stream->parameters;
  block.Reset();
  block.Set(NVSDK_NGX_Parameter_Color, frame);
  block.Set(NVSDK_NGX_Parameter_Output, frame);
  block.Set(NVSDK_NGX_Parameter_MotionVectors, motion);
  block.Set(NVSDK_NGX_Parameter_Depth, depth);
  block.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, contract.input_width);
  block.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, contract.input_height);
  block.Set(NVSDK_NGX_Parameter_Width, contract.input_width);
  block.Set(NVSDK_NGX_Parameter_Height, contract.input_height);
  block.Set(NVSDK_NGX_Parameter_OutWidth, width);
  block.Set(NVSDK_NGX_Parameter_OutHeight, height);
  block.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, contract.motion_x);
  block.Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, contract.motion_y);
  block.Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, contract.depth_x);
  block.Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, contract.depth_y);
  // A game's absent scale stays absent unless the motion share rides on it:
  // NR's evaluate then reads it as DLSS does (ResolveMotionScale), counts
  // it, and the guide contract line says absent->1.  Contracts the add-on
  // builds itself (neutral guides, pre-FG) always carry theirs.
  if (contract.has_motion_scale_x || motion_share != 1.f) {
    block.Set(NVSDK_NGX_Parameter_MV_Scale_X, contract.motion_scale_x * motion_share);
  }
  if (contract.has_motion_scale_y || motion_share != 1.f) {
    block.Set(NVSDK_NGX_Parameter_MV_Scale_Y, contract.motion_scale_y * motion_share);
  }
  block.Set(NVSDK_NGX_Parameter_Reset, reset);
  // The guides' flags travel with them: MVLowRes and MVJittered describe the
  // captured vectors (ResolveMotionWindow takes the render window from
  // MVLowRes), DepthInverted the captured depth.  Through v8.0.1 only
  // DepthInverted crossed, so every MVLowRes game's render-size vectors
  // "contradicted" the display window (motion_window_contradiction blamed
  // the game on every present: KCD2 0x4b, Alan Wake 2, Control) and vectors
  // in a texture larger than the render window were read at the display
  // window.  IsHDR and AutoExposure describe the game's DLSS input, not the
  // back buffer, whose encoding the swapchain's colour space decides.
  block.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
            static_cast<int>(contract.create_flags
                             & (NVSDK_NGX_DLSS_Feature_Flags_DepthInverted
                                | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes
                                | NVSDK_NGX_DLSS_Feature_Flags_MVJittered)));
  // Registered up front, so ProcessInline never takes the sentinel for a
  // game feature created before the hooks (FindOrRegisterFeature's warning).
  // Read through a view with no resources: on Direct3D 11 the block holds
  // D3D11 pointers, which DeriveFeatureState would call as D3D12 ones.
  const auto* handle = (shared_model != nullptr ? shared_model : stream->Handle(neutral_model));
  if (features.find(handle) == features.end()) {
    const bridge::ParameterView view(&block, nullptr);
    FeatureState state = DeriveFeatureState(&view);
    state.source_feature = kFeatureDlss;
    features.emplace(handle, state);
  }
  return block;
}

// Pre-FG HUD composition (NRPresentPreFg). The service recorder supplies
// the enhanced HUD-less image and retains the SDK borrow/restore boundary.
// A nonzero result leaves the backbuffer untouched for the separate-colour fallback.
inline constexpr uint32_t kPreFgTwoPassForced = 1;
inline constexpr uint32_t kPreFgTwoPassUnavailable = 2;
inline constexpr uint32_t kPreFgTwoPassHudShare = 4;
inline constexpr uint32_t kPreFgUnmeasured = 8;
inline constexpr uint32_t kPreFgComposeBusy = 32;

inline std::optional<temporal_guides::Rect> NativeFgColourWindow(const NVSDK_NGX_Parameter* parameters,
    const D3D12_RESOURCE_DESC& resource, const D3D12_RESOURCE_DESC& backbuffer,
    const temporal_guides::Rect& backbuffer_window, const std::array<const char*, 4>& fields) {
  if (resource.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
      || resource.DepthOrArraySize != 1 || resource.SampleDesc.Count != 1) return std::nullopt;
  temporal_guides::Rect window{GetUInt(parameters, fields[0]), GetUInt(parameters, fields[1]),
      GetUInt(parameters, fields[2]), GetUInt(parameters, fields[3])};
  if (window == temporal_guides::Rect{}) {
    if (resource.Width == backbuffer_window.width && resource.Height == backbuffer_window.height) {
      window = {0, 0, backbuffer_window.width, backbuffer_window.height};
    } else if (resource.Width == backbuffer.Width && resource.Height == backbuffer.Height) {
      // An untagged full-size colour plane uses the same viewport as the backbuffer.
      window = backbuffer_window;
    }
  }
  if (window.width != backbuffer_window.width || window.height != backbuffer_window.height
      || !SubrectFits(window.x, window.y, window.width, window.height, resource)) return std::nullopt;
  return window;
}

struct NativeFgUiWindow {
  ID3D12Resource* resource = nullptr;
  temporal_guides::Rect region;
  bool alpha = false;
};

// Under runtime_mutex, after NR's pass on the HUD-less stand-in (at rest in
// the selected input state, NR(HUDLess)): the one-pass HUD composite
// (shaders/prefg_compose.cs_5_1.hlsl).  Records the composite and its HUD
// pixel count, reads the newest count the GPU finished (no wait), and when
// the composite is trusted copies it over DLSSG.Backbuffer.  Returns 0 then,
// else the two-pass reason; the back buffer is untouched in that case.
inline uint32_t ComposePresentPreFg(ID3D12GraphicsCommandList* command_list,
                                    const NVSDK_NGX_Parameter* parameters,
                                    ID3D12Resource* backbuffer, ID3D12Resource* hudless,
                                    const D3D12_RESOURCE_DESC& back_desc,
                                    D3D12_RESOURCE_STATES input_state,
                                    ID3D12Resource* enhanced_hudless = nullptr,
                                    const NativeFgUiWindow* native_ui_window = nullptr) {
  const bool exact_only = enhanced_hudless != nullptr;
  if (enhanced_hudless == nullptr) enhanced_hudless = present_prefg_hudless;
  const uint32_t pre_fg_mode = present_pre_fg.load(std::memory_order_relaxed);
  if (pre_fg_mode == kPresentPreFgTwoPass) return kPreFgTwoPassForced;
  const bool residual = pre_fg_mode != kPresentPreFgHudTwoPass;
  PreFgCompose& compose = present_prefg_compose;
  // The composite reads the back buffer and HUD-less frame as textures.
  if (compose.unavailable
      || ((back_desc.Flags | hudless->GetDesc().Flags)
          & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
             != 0) {
    return kPreFgTwoPassUnavailable;
  }
  // The list's own world (ReShade proxies descriptor heaps): the heap and
  // views are made on the device the list reports.
  ID3D12Device* device = nullptr;
  if (FAILED(command_list->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr) {
    return kPreFgTwoPassUnavailable;
  }
  device->Release();  // the list keeps it alive
  if (!EnsureCodecRootSignature(device)
      || !CreateCodecPipelineState(device, __prefg_compose, &present_prefg_compose_pso,
                                   L"" NR_NEXUS_NAME " pre-FG compose", "pre-FG compose")) {
    compose.unavailable = true;
    return kPreFgTwoPassUnavailable;
  }
  if (compose.device != device) {
    RetirePreFgCompose();
    compose.device = device;
  }
  const DXGI_FORMAT format = ConcreteResourceFormat(back_desc.Format);
  if (compose.output != nullptr) {
    const D3D12_RESOURCE_DESC have = compose.output->GetDesc();
    if (have.Width != back_desc.Width || have.Height != back_desc.Height || have.Format != format) {
      RetirePresentResource(&compose.output);
    }
  }
  // The upload and readback buffers (the stats buffer is a UAV scratch).
  const auto host_buffer = [&](D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state,
                               ID3D12Resource** resource, const wchar_t* name) {
    if (*resource != nullptr) return true;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = sizeof(uint32_t) * kPresentPreFgStatsWords * kPresentPreFgComposeSets;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                               IID_PPV_ARGS(resource)))) {
      *resource = nullptr;
      return false;
    }
    (*resource)->SetName(name);
    return true;
  };
  if (compose.heap == nullptr) {
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = kPresentPreFgComposeDepthProofNullCbv + 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&compose.heap)))) {
      compose.heap = nullptr;
    } else {
      compose.heap->SetName(L"" NR_NEXUS_NAME " pre-FG compose descriptors");
      compose.descriptor_size =
          device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      D3D12_SHADER_RESOURCE_VIEW_DESC null_guide{};
      null_guide.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      null_guide.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      null_guide.Texture2D.MipLevels = 1;
      null_guide.Format = DXGI_FORMAT_R32_FLOAT;
      device->CreateShaderResourceView(nullptr, &null_guide,
          DescriptorHeapSlot(compose.heap->GetCPUDescriptorHandleForHeapStart(),
              kPresentPreFgComposeDepthNullSrv, compose.descriptor_size));
      null_guide.Format = DXGI_FORMAT_R16G16_FLOAT;
      device->CreateShaderResourceView(nullptr, &null_guide,
          DescriptorHeapSlot(compose.heap->GetCPUDescriptorHandleForHeapStart(),
              kPresentPreFgComposeMotionNullSrv, compose.descriptor_size));
      device->CreateConstantBufferView(nullptr,
          DescriptorHeapSlot(compose.heap->GetCPUDescriptorHandleForHeapStart(),
              kPresentPreFgComposeDepthProofNullCbv, compose.descriptor_size));
    }
  }
  if (compose.heap == nullptr || !SupportsCodecFormat(device, format)
      || (compose.output == nullptr
          && !CreateScratchTexture(device, static_cast<uint32_t>(back_desc.Width),
                                   back_desc.Height, format,
                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &compose.output,
                                   L"" NR_NEXUS_NAME " pre-FG composite"))
      || (compose.stats == nullptr
          && !CreateScratchBuffer(device,
                                  sizeof(uint32_t) * kPresentPreFgStatsWords
                                      * kPresentPreFgComposeSets,
                                  &compose.stats, L"" NR_NEXUS_NAME " pre-FG HUD counts"))
      || !host_buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, &compose.zero,
                      L"" NR_NEXUS_NAME " pre-FG zero")
      || !host_buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                      &compose.readback, L"" NR_NEXUS_NAME " pre-FG HUD readback")) {
    return kPreFgTwoPassUnavailable;
  }
  if (compose.readback_data == nullptr) {
    void* data = nullptr;
    void* zero = nullptr;
    const D3D12_RANGE nothing{0, 0};
    if (FAILED(compose.readback->Map(0, nullptr, &data)) || data == nullptr
        || FAILED(compose.zero->Map(0, &nothing, &zero)) || zero == nullptr) {
      if (data != nullptr) compose.readback->Unmap(0, nullptr);
      return kPreFgTwoPassUnavailable;
    }
    std::memset(zero, 0, sizeof(uint32_t) * kPresentPreFgStatsWords);
    compose.zero->Unmap(0, nullptr);
    compose.readback_data = static_cast<const uint32_t*>(data);
  }

  // The blend: DLSSG.UIAlpha before DLSSG.UI (the guide: with both tagged
  // DLSS-G reads only UI alpha), each only at the frame's size and in a
  // format a shader can load; neither usable is the difference mask.  A
  // single-channel UIAlpha holds alpha in .r, any other in .a (UNPROVEN: no
  // DLSS-G title's UI buffers have been logged; the probe line names them).
  ID3D12Resource* ui = nullptr;
  DXGI_FORMAT ui_format = DXGI_FORMAT_UNKNOWN;
  uint32_t ui_x = 0, ui_y = 0;
  uint32_t mode = 2;
  for (const bool alpha : {true, false}) {
    ID3D12Resource* const resource = PreFgResource(
        parameters, alpha ? NVSDK_NGX_DLSSG_Parameter_UIAlpha : NVSDK_NGX_DLSSG_Parameter_UI);
    if (resource == nullptr
        || (native_ui_window != nullptr
            && (resource != native_ui_window->resource || alpha != native_ui_window->alpha))) continue;
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{CodecViewFormat(ConcreteResourceFormat(desc.Format))};
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
        || desc.SampleDesc.Count != 1 || (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0
        || FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
        || (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD) == 0) {
      continue;
    }
    if (native_ui_window != nullptr) {
      ui_x = native_ui_window->region.x;
      ui_y = native_ui_window->region.y;
    } else if (desc.Width != back_desc.Width || desc.Height != back_desc.Height) {
      continue;
    }
    ui = resource;
    ui_format = support.Format;
    const bool red = ui_format == DXGI_FORMAT_R8_UNORM || ui_format == DXGI_FORMAT_R16_UNORM
                     || ui_format == DXGI_FORMAT_R16_FLOAT || ui_format == DXGI_FORMAT_R32_FLOAT;
    mode = alpha && red ? 0u : 1u;
    break;
  }
  if (exact_only && mode == 2) return kPreFgTwoPassUnavailable;
  static uint32_t said_modes = 0;
  if ((std::exchange(said_modes, said_modes | (1u << mode)) & (1u << mode)) == 0) {
    LogPresent(reshade::log::level::info,
               std::string("frame generation: the real frame is recomposed from NR's HUD-less"
                           " frame with the game's HUD kept, by ")
                   + (mode == 2 ? "a back buffer / HUD-less difference mask (no usable DLSSG.UI"
                                  " or DLSSG.UIAlpha)"
                      : mode == 0 ? "DLSS-G's UI blend with DLSSG.UIAlpha (.r)"
                                  : "DLSS-G's UI blend with the UI alpha (.a)")
                   + "; one NR pass per game frame while the composite can be trusted"
                     " (present[prefg_two_pass=] counts the frames that ran two)");
  }

  // The newest measurement the GPU finished, if any: the serial is read on
  // both sides of the count so a torn read is not taken.
  uint32_t newest = compose.read_serial;
  uint32_t newest_slot = kPresentPreFgComposeSets;
  for (uint32_t slot = 0; slot < kPresentPreFgComposeSets; ++slot) {
    const uint32_t serial = compose.readback_data[slot * kPresentPreFgStatsWords + 1];
    if (serial > newest && serial <= compose.serial) {
      newest = serial;
      newest_slot = slot;
    }
  }
  if (newest_slot != kPresentPreFgComposeSets) {
    const uint32_t* const words = compose.readback_data + newest_slot * kPresentPreFgStatsWords;
    const uint32_t count = words[0];
    const uint32_t coarse = words[2];
    if (words[1] == newest) {
      compose.read_serial = newest;
      const float area = static_cast<float>(back_desc.Width * back_desc.Height);
      const float share = static_cast<float>(count) / area;
      present_prefg_hud_permille.store(static_cast<uint32_t>(std::min(share, 1.f) * 1000.f),
                                       std::memory_order_relaxed);
      if (compose.slot_mode[newest_slot] == 2) {
        // Under Auto, a frame above the share whose grain-sized count is
        // within it took the residual in the shader: one pass, as a HUD frame.
        const bool took_residual = residual && share > kPresentPreFgHudShare
                                   && static_cast<float>(coarse) / area <= kPresentPreFgHudShare;
        if (took_residual && present_prefg_residual.fetch_add(1, std::memory_order_relaxed) == 0) {
          LogPresent(reshade::log::level::info,
                     "frame generation: the back buffer differs from the HUD-less frame by"
                     " grain in more than 25 % of its pixels (grain after the UI): the real"
                     " frame takes NR's change to the HUD-less frame on top of the back"
                     " buffer, except the pixels that differ by more (the UI), one NR pass"
                     " (present[prefg_residual=]; NRPresentPreFg=3 runs two passes instead)");
        }
        if (share > kPresentPreFgHudShare && !took_residual) {
          compose.one_pass = false;
          compose.exceeded = true;
          compose.clean_frames = 0;
        } else if (!compose.one_pass
                   && ++compose.clean_frames >= (compose.exceeded ? kPresentPreFgCleanFrames : 1u)) {
          compose.one_pass = true;
        }
      }
    }
  }

  // A recorded command list can be submitted again until Reset. Rewriting
  // descriptors while such a list still names this set is illegal even when
  // the GPU finished its last submission.
  uint32_t set = kPresentPreFgComposeSets;
  for (uint32_t offset = 1; offset <= kPresentPreFgComposeSets; ++offset) {
    const uint32_t candidate = (compose.serial + offset) % kPresentPreFgComposeSets;
    if (submission::ResourceReleasable(&compose.slot_mode[candidate])) {
      set = candidate;
      break;
    }
  }
  // A retained recording can pin one set indefinitely. It must not keep
  // every later frame on the fallback while other sets are free.
  if (set == kPresentPreFgComposeSets) return kPreFgComposeBusy;
  const uint32_t serial = ++compose.serial;
  if (screenshot::PreFgCaptureMatches(present_prefg_target.service_serial)) {
    screenshot::AppendPreFgMeta(present_prefg_target.service_serial,
        "compose.original_bb_alias=original_bb\ncompose.original_hl_alias=original_hl\n"
        "compose.enhanced_hl_alias=hudless_hdr_receiver_roi\n"
        "compose.alias_proof=same_resource_no_intervening_write_before_dispatch\n");
    screenshot::RecordPreFgPlane(device, command_list, "compose_ui", ui, input_state,
                                present_prefg_target.service_serial);
    screenshot::AppendPreFgMeta(present_prefg_target.service_serial,
        "compose.actual_mode=" + std::to_string(mode) + "\ncompose.recorded_serial=" + std::to_string(serial)
        + "\ncompose.ui_native_format=" + std::to_string(ui != nullptr ? ui->GetDesc().Format : DXGI_FORMAT_UNKNOWN)
        + "\ncompose.ui_srv_format=" + std::to_string(ui_format)
        + "\ncompose.ui_channel=" + std::string(mode == 0 ? "r_native_alpha" : (mode == 1 ? "a_ui_alpha" : "difference_mask"))
        + "\ncompose.observed_statistics_serial=" + std::to_string(compose.read_serial)
        + "\ncompose.statistics_source=current_dispatch_private_readback\n");
  }
  compose.slot_mode[set] = static_cast<uint8_t>(mode);
  submission::TrackUse(command_list, &compose.slot_mode[set]);
  for (const void* object :
       {static_cast<const void*>(compose.heap),
        static_cast<const void*>(compose.output),
        static_cast<const void*>(compose.stats),
        static_cast<const void*>(compose.zero),
        static_cast<const void*>(compose.readback)}) {
    submission::TrackUse(command_list, object);
  }
  const D3D12_CPU_DESCRIPTOR_HANDLE cpu_start = compose.heap->GetCPUDescriptorHandleForHeapStart();
  const uint32_t base = set * kPresentPreFgComposeDescriptors;
  D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
  srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Texture2D.MipLevels = 1;
  srv.Format = CodecViewFormat(format);
  const DXGI_FORMAT hudless_format = CodecViewFormat(ConcreteResourceFormat(hudless->GetDesc().Format));
  const std::pair<ID3D12Resource*, DXGI_FORMAT> views[4] = {
      {backbuffer, srv.Format},
      {hudless, hudless_format},
      {enhanced_hudless, hudless_format},
      {ui != nullptr ? ui : backbuffer, ui != nullptr ? ui_format : srv.Format}};
  for (uint32_t i = 0; i < 4; ++i) {
    srv.Format = views[i].second;
    device->CreateShaderResourceView(views[i].first, &srv,
                                     DescriptorHeapSlot(cpu_start, base + i, compose.descriptor_size));
  }
  D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
  uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
  uav.Format = CodecViewFormat(format);
  device->CreateUnorderedAccessView(compose.output, nullptr, &uav,
                                    DescriptorHeapSlot(cpu_start, base + 4, compose.descriptor_size));
  uav = {};
  uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  uav.Format = DXGI_FORMAT_R32_TYPELESS;
  uav.Buffer.NumElements = kPresentPreFgStatsWords * kPresentPreFgComposeSets;
  uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
  device->CreateUnorderedAccessView(compose.stats, nullptr, &uav,
                                    DescriptorHeapSlot(cpu_start, base + 5, compose.descriptor_size));

  const uint64_t stats_offset = sizeof(uint32_t) * kPresentPreFgStatsWords * set;
  if (mode == 2) {
    Transition(command_list, compose.stats, D3D12_RESOURCE_STATE_COMMON,
               D3D12_RESOURCE_STATE_COPY_DEST);
    command_list->CopyBufferRegion(compose.stats, stats_offset, compose.zero, 0,
                                   sizeof(uint32_t) * kPresentPreFgStatsWords);
    Transition(command_list, compose.stats, D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  } else {
    // Keep the unused UAV descriptor in a valid state even though the shader's
    // runtime mode skips all statistics accesses.
    Transition(command_list, compose.stats, D3D12_RESOURCE_STATE_COMMON,
               D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  ID3D12DescriptorHeap* heaps[] = {compose.heap};
  command_list->SetDescriptorHeaps(1, heaps);
  command_list->SetComputeRootSignature(codec_pipeline.root_signature);
  command_list->SetPipelineState(present_prefg_compose_pso);
  const D3D12_GPU_DESCRIPTOR_HANDLE gpu_start = compose.heap->GetGPUDescriptorHandleForHeapStart();
  command_list->SetComputeRootDescriptorTable(
      0, DescriptorHeapSlot(gpu_start, base, compose.descriptor_size));
  command_list->SetComputeRootDescriptorTable(
      1, DescriptorHeapSlot(gpu_start, base + 4, compose.descriptor_size));
  command_list->SetComputeRootDescriptorTable(
      3, DescriptorHeapSlot(gpu_start, kPresentPreFgComposeDepthNullSrv, compose.descriptor_size));
  command_list->SetComputeRootDescriptorTable(
      4, DescriptorHeapSlot(gpu_start, kPresentPreFgComposeMotionNullSrv, compose.descriptor_size));
  command_list->SetComputeRootDescriptorTable(
      5, DescriptorHeapSlot(gpu_start, kPresentPreFgComposeDepthProofNullCbv, compose.descriptor_size));
  // The shader's ComposeConstants (11 of the codec signature's 28 dwords).
  // Difference-mask mode needs stage 0's current-frame count before stage 1;
  // exact UI-alpha modes have no statistics dependency and run stage 1 once.
  struct {
    uint32_t width, height, mode, stats_offset, serial;
    float epsilon;
    uint32_t pass, hud_limit, residual, ui_x, ui_y;
  } constants{static_cast<uint32_t>(back_desc.Width), back_desc.Height, mode,
              static_cast<uint32_t>(stats_offset), serial, kPresentPreFgEpsilon, 0u,
              static_cast<uint32_t>(kPresentPreFgHudShare * static_cast<float>(back_desc.Width)
                                    * static_cast<float>(back_desc.Height)),
              residual ? 1u : 0u, ui_x, ui_y};
  static_assert(sizeof(constants) == 11 * sizeof(uint32_t));
  const uint32_t pass_count = (mode == 2 ? 2u : 1u);
  for (uint32_t pass_index = 0; pass_index < pass_count; ++pass_index) {
    const uint32_t pass = (mode == 2 ? pass_index : 1u);
    constants.pass = pass;
    command_list->SetComputeRoot32BitConstants(2, 11, &constants, 0);
    command_list->Dispatch((static_cast<uint32_t>(back_desc.Width) + 15) / 16,
                           (back_desc.Height + 15) / 16, 1);
    if (mode == 2 && pass == 0) UavBarrier(command_list, compose.stats);
  }
  if (mode == 2) {
    Transition(command_list, compose.stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_COPY_SOURCE);
    command_list->CopyBufferRegion(compose.readback, stats_offset, compose.stats, stats_offset,
                                   sizeof(uint32_t) * kPresentPreFgStatsWords);
    if (screenshot::PreFgCaptureMatches(present_prefg_target.service_serial)) {
      screenshot::RecordPreFgComposeStatistics(device, command_list, compose.stats, stats_offset,
          present_prefg_target.service_serial, serial, mode, back_desc.Width * back_desc.Height,
          constants.hud_limit, constants.residual != 0);
      screenshot::AppendPreFgMeta(present_prefg_target.service_serial,
          "compose.hud_limit=" + std::to_string(constants.hud_limit)
          + "\ncompose.residual=" + std::to_string(constants.residual)
          + "\ncompose.epsilon=" + std::to_string(constants.epsilon) + "\n");
    }
    Transition(command_list, compose.stats, D3D12_RESOURCE_STATE_COPY_SOURCE,
               D3D12_RESOURCE_STATE_COMMON);
  } else {
    Transition(command_list, compose.stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_COMMON);
  }

  if (mode == 2 && !compose.one_pass) {
    return compose.exceeded ? kPreFgTwoPassHudShare : kPreFgUnmeasured;
  }
  Transition(command_list, compose.output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
             D3D12_RESOURCE_STATE_COPY_SOURCE);
  Transition(command_list, backbuffer, input_state, D3D12_RESOURCE_STATE_COPY_DEST, 0u);
  CopyMip0(command_list, backbuffer, compose.output);
  Transition(command_list, backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, input_state, 0u);
  Transition(command_list, compose.output, D3D12_RESOURCE_STATE_COPY_SOURCE,
             D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  return 0;
}

// The device behind a Streamline proxy, or null.  A Streamline proxy that
// ReShade wraps is ReShade's "native" device, and it answers IID_IUnknown with
// itself (sl.interposer d3d12Device.cpp, checkAndUpgradeInterface), so
// NativeIdentity stops there, while DLSS-G's resources report the device
// beneath it.  Only its private IID reaches the base (sl.api internal.h,
// StreamlineRetrieveBaseInterface).  Kept apart from NativeIdentity: NR
// records in the face its lists report, so faces must stay distinct there.
inline const void* StreamlineBaseIdentity(IUnknown* device) {
  static constexpr GUID kStreamlineRetrieveBaseInterface = {
      0xADEC44E2, 0x61F0, 0x45C3, {0xAD, 0x9F, 0x1B, 0x37, 0x37, 0x92, 0x84, 0xFF}};
  IUnknown* base = nullptr;
  if (device == nullptr
      || FAILED(device->QueryInterface(kStreamlineRetrieveBaseInterface,
                                       reinterpret_cast<void**>(&base)))
      || base == nullptr) {
    return nullptr;
  }
  const void* const identity = renodx::utils::directx::NativeIdentity(base);
  base->Release();
  return identity;
}

struct NativeDeferredPresent {
  reshade::api::command_queue* queue = nullptr;
  reshade::api::swapchain* swapchain = nullptr;
  const void* identity = nullptr;
  uint64_t route_id = 0;
  bool auto_fallback = false;
};
struct NativePresentInput {
  const void* identity = nullptr;
  uint64_t decision_id = 0;
  const PresentStream* owner = nullptr;
  uint64_t route_id = 0;
  ID3D12Resource* backbuffer = nullptr;  // identities only
  const void* marker = nullptr;
  uint64_t serial = 0;
  bool guides_unavailable = false;
  fg::native_options::PresentPhase phase = fg::native_options::PresentPhase::SDK_FORWARD;
};
inline uint64_t native_route_serial = 0;  // runtime_mutex
inline thread_local NativeDeferredPresent native_deferred_present;
inline thread_local const void* native_passthrough_identity = nullptr;
inline thread_local NativePresentInput native_sdk_present_input;
inline thread_local NativePresentInput native_passthrough_input;
inline std::atomic_uint64_t native_sdk_present_serial{0};

inline bool TakeNativePassthrough(const void* identity, const void* base_identity,
                                  bool sdk_decision = false, NativePresentInput* input = nullptr) noexcept {
  // An outer proxy callback precedes the SDK decision. A ticket left by
  // the previous disabled frame must never authorize that new image.
  if (base_identity != nullptr && !sdk_decision) return false;
  if (native_passthrough_identity == nullptr
      || (native_passthrough_identity != identity && native_passthrough_identity != base_identity)) return false;
  if (input != nullptr) {
    *input = native_passthrough_input;
  }
  const bool forwarded = native_passthrough_input.phase == fg::native_options::PresentPhase::SDK_FORWARD;
  native_passthrough_identity = nullptr;
  native_passthrough_input = {};
  return forwarded;
}

// fg_native.hpp follows this path and owns the handle-to-output bindings.
inline void OnNativePresentPassthrough(PresentStream* owner);

// Record every D3D12 presenting stream, including ones not yet served, so
// auto-FG never selects a different device or guesses between equal views.
inline bool UpdateAutoFgFallback(
    reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) {
  if (!enabled.load(std::memory_order_relaxed)
      || (auto_fg_fallback.load(std::memory_order_relaxed) == 0
          && hook_point.load(std::memory_order_relaxed) != kHookPresent)) {
    auto_fg_fallback_active.store(false, std::memory_order_relaxed);
    return false;
  }
  if (queue == nullptr || swapchain == nullptr || queue->get_device() == nullptr
      || queue->get_device()->get_api() != reshade::api::device_api::d3d12) {
    return false;
  }
  auto* const backbuffer = reinterpret_cast<ID3D12Resource*>(
      static_cast<uintptr_t>(swapchain->get_current_back_buffer().handle));
  if (backbuffer == nullptr) return false;
  const D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
  // ReShade owns its presenting queue lock here. Never wait behind an NGX
  // create/evaluate that may need that same queue; retry the observation.
  RuntimeTryLock lock(runtime_mutex);
  if (!lock.owns_lock()) {
    return auto_fg_fallback_active.load(std::memory_order_relaxed)
        && auto_fg_fallback_swapchain.load(std::memory_order_relaxed) == swapchain;
  }
  PresentStream& stream = present_streams[swapchain];
  auto* const native_device = reinterpret_cast<IUnknown*>(queue->get_device()->get_native());
  if (const void* const identity = renodx::utils::directx::NativeIdentity(native_device);
      stream.device_identity != identity) {
    stream.device_identity = identity;
    stream.streamline_identity = StreamlineBaseIdentity(native_device);
  }
  stream.backbuffer_width = static_cast<uint32_t>(desc.Width);
  stream.backbuffer_height = desc.Height;
  stream.backbuffer_format = desc.Format;
  stream.d3d11 = false;
  const void* owner = nullptr;
  uint32_t matching = 0;
  for (const auto& [key, candidate] : present_streams) {
    if (!candidate.d3d11 && candidate.device_identity == auto_fg_observation.device
        && candidate.backbuffer_width == auto_fg_observation.width
        && candidate.backbuffer_height == auto_fg_observation.height
        && ConcreteResourceFormat(candidate.backbuffer_format) == auto_fg_observation.format) {
      owner = key;
      ++matching;
    }
  }
  const bool active = auto_fg_fallback.load(std::memory_order_relaxed) != 0
      && hook_point.load(std::memory_order_relaxed) != kHookPresent
      && enabled.load(std::memory_order_relaxed)
      && matching == 1 && auto_fg_observation.last_ns > 0
      && SteadyNowNs() - auto_fg_observation.last_ns < 1'000'000'000LL
      && auto_fg_observation.evaluates >= 60;
  auto_fg_observation.swapchain = active ? owner : nullptr;
  auto_fg_fallback_swapchain.store(auto_fg_observation.swapchain, std::memory_order_relaxed);
  if (auto_fg_fallback_active.exchange(active, std::memory_order_relaxed) != active) {
    Log(reshade::log::level::info,
        active ? "DLSS/RR evaluations stopped while frame generation continues;"
                 " NR is using its matching Present path until DLSS/RR resumes"
               : "DLSS/RR or frame-generation stream changed; NR returned to the"
                 " selected inline hook point");
  }
  return active && owner == swapchain;
}

// A different device's DLSS must not disable a proven FG-only owner.
// On the same device, output size alone cannot distinguish a separate view
// from this frame's atlas/subrect or final scaling. Keep the existing inline
// path for that ambiguity. Called after a successful registered DLSS evaluate,
// under runtime_mutex.
inline void ObservePresentDlssEvaluate(const NVSDK_NGX_Parameter* parameters) {
  ID3D12Resource* const output = GetD3D12Resource(parameters, NVSDK_NGX_Parameter_Output);
  if (output == nullptr || auto_fg_observation.device == nullptr) return;
  ID3D12Device* device = nullptr;
  if (FAILED(output->GetDevice(IID_PPV_ARGS(&device)))) return;
  if (renodx::utils::directx::NativeIdentity(device) == auto_fg_observation.device) {
    auto_fg_observation.evaluates = 0;
    auto_fg_observation.swapchain = nullptr;
    // Every return is logged, like every switch: rc1 logs showed back-to-back
    // "stopped" lines with no return between them.
    if (auto_fg_fallback_active.exchange(false, std::memory_order_relaxed)) {
      Log(reshade::log::level::info,
          "DLSS/RR evaluations resumed on the frame-generation device; NR"
          " returned to the selected inline hook point");
    }
  }
  ReleaseCom(device);
}

// Read-only observation before injection admission: an unsupported command
// list or an explicit pre-FG opt-out still declares its rate. Both outermost
// NGX evaluate wrappers call this under runtime_mutex.
inline void ObservePresentFrameGeneration(const NVSDK_NGX_Parameter* parameters) {
  ID3D12Resource* const backbuffer =
      PreFgResource(parameters, NVSDK_NGX_DLSSG_Parameter_Backbuffer);
  if (backbuffer == nullptr) return;
  ID3D12Device* device = nullptr;
  if (FAILED(backbuffer->GetDevice(IID_PPV_ARGS(&device)))) return;
  const void* const identity = renodx::utils::directx::NativeIdentity(device);
  ReleaseCom(device);
  const D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
  const DXGI_FORMAT format = ConcreteResourceFormat(desc.Format);
  if (auto_fg_observation.device != identity || auto_fg_observation.width != desc.Width
      || auto_fg_observation.height != desc.Height || auto_fg_observation.format != format) {
    auto_fg_observation = {identity, static_cast<uint32_t>(desc.Width), desc.Height, format};
    auto_fg_fallback_active.store(false, std::memory_order_relaxed);
  }
  auto_fg_observation.last_ns = SteadyNowNs();
  // Only evaluates NR could serve count toward the 60: the DLSS/RR evaluate
  // that resets the count (ObservePresentDlssEvaluate) is observed only while
  // NR is on, so counting through an NR-off stretch fired a false fallback at
  // the first present after every re-enable (KCD2, GoW, MSFS 2024 and
  // Resonance v8.5.0-rc1 logs).
  if (enabled.load(std::memory_order_relaxed)) {
    ++auto_fg_observation.evaluates;
  } else {
    auto_fg_observation.evaluates = 0;
  }
  // NVIDIA's NGX contract counts GENERATED frames: 3 means 4x, 1 means
  // 2x. An absent optional key is not a declaration. Paused rendering says
  // nothing about a new rate: leave the last observation to expire.
  unsigned int generated = 0;
  if (NVSDK_NGX_SUCCEED(parameters->Get(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount,
                                       &generated))
      && generated >= 1 && generated < 8
      && GetUInt(parameters, NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames) == 0) {
    present_fg_declaration = {
        identity, static_cast<uint32_t>(desc.Width), desc.Height, generated + 1,
        auto_fg_observation.last_ns, present_frames_seen.load(std::memory_order_relaxed)};
  }
}

// kPresentPreFg combines SDK-owned output, base already edited, and lost
// ordinary-colour ownership. Preserve the actual branch in DEV captures.
inline void TracePresentColourBypass(const char* reason) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (trace::Enabled()) {
    TraceLoggingWrite(trace::Provider(), "PresentColourBypass", TraceLoggingLevel(5), TraceLoggingString(reason, "Reason"));
  }
#else
  (void)reason;
#endif
}

// The final-Present observation is not another NR opportunity when native
// FG already owns the application image. It still needs a funnel terminal.
inline bool YieldPresentToNativeFg(const PresentStream& stream, bool sdk_worker_owns_output = false) {
  if (hook_point.load(std::memory_order_relaxed) != kHookPresent) return false;
  if (!sdk_worker_owns_output && (!PresentRequestsNativePreFg()
          || !NativeOwnsPresentOutput(stream.output, stream.native_fg_handle))) return false;
  TracePresentColourBypass(sdk_worker_owns_output ? "sdk_worker" : "native_owner");
  CountNrDecline(NrDeclineReason::kPresentPreFg);
  return true;
}

inline bool CurrentPresentSource(const PresentGuideSet& capture, const PresentStream& stream,
    ID3D12CommandQueue* queue) {
  const auto& frame = capture.base_frame;
  const auto source = features.find(capture.source_handle);
  return frame.sealed && !capture.completed_multiple_queues
      && frame.configuration == configuration_generation.load(std::memory_order_relaxed)
      && source != features.end() && source->second.source_generation == frame.source_generation
      && source->second.sr_sequence == frame.sequence
      && stream.mixed_queue == renodx::utils::directx::NativeIdentity(queue);
}

inline bool MatchPresentSourceSubmission(ID3D12CommandQueue* queue, PresentGuideSet* capture,
    const std::shared_ptr<PresentQueueOrder>& order) {
  // Caller holds order->submit_mutex. The isolated one-list tail orders the full copy.
  // A Signal failure, replay ambiguity or later submission cannot prove it.
  if (order->producer_entry == 0 || order->producer_entry != order->entered.load()) return false;
  std::vector<std::pair<FenceRef, uint64_t>> receipts;
  if (submission::UseSubmissionTokens(capture->marker, &receipts) == submission::UseSubmission::kUnsubmitted) return false;
  if (!capture->completed_fence.empty()) receipts.emplace_back(capture->completed_fence, capture->completed_value);
  if (receipts.size() != 1 || receipts.front().second != order->producer_value
      || !submission::OnlyRecordingUses(capture->marker, capture->base_frame.recording)) return false;
  std::shared_lock lock(queue_completion_mutex);
  const auto own = queue_completions.find(queue);
  if (own == queue_completions.end() || own->second.fence != receipts.front().first.fence
      || receipts.front().first->GetCompletedValue() == UINT64_MAX) return false;
  capture->base_frame.queue_entry = order->producer_entry;
  return true;
}

// Fence values prove completion, not the relative order of concurrent Execute
// calls. This helper is used only for the completion observation below.
inline std::pair<FenceRef, uint64_t> LatestColourSubmission(
    const std::vector<std::pair<FenceRef, uint64_t>>& receipts) {
  std::pair<FenceRef, uint64_t> last;
  for (const auto& [fence, value] : receipts) {
    if (fence.empty() || value == 0 || fence->GetCompletedValue() == UINT64_MAX
        || (!last.first.empty() && last.first.fence != fence.fence)) return {};
    last.first = fence;
    last.second = (std::max)(last.second, value);
  }
  return last;
}

inline submission::QueueOrderProof LatestColourOrder(
    const std::vector<submission::GenerationSubmission>& submissions, std::pair<uint64_t, uint64_t> recording) {
  submission::QueueOrderProof last;
  for (const auto& proof : submissions) {
    if (!proof.CanSupplyContents() || proof.fence->GetCompletedValue() == UINT64_MAX
        || std::pair{proof.list_identity, proof.recording_generation} != recording || proof.queue_order.domain == 0
        || (last.domain != 0 && last.domain != proof.queue_order.domain)) return {};
    if (last.domain == 0 || last.Precedes(proof.queue_order)) last = proof.queue_order;
  }
  return last;
}

// tracker_mutex protects the completed-use snapshot, including generations
// whose fences have already been pruned from the live tracker.
inline bool ColourRecordingCompletedLocked(const std::shared_ptr<submission::RecordingStatus>& recording) {
  return recording != nullptr && recording->closed.load() && recording->submitted.load() && recording->completed_healthy
      && std::ranges::find(recording->completed_uses, recording.get()) != recording->completed_uses.end();
}

inline void CompactPresentNativeColourWritesLocked(PresentStream::NativeColour& color) {
  std::vector<std::pair<std::shared_ptr<submission::RecordingStatus>, uint64_t>> completed;
  for (const auto& write : color.writes) {
    const bool rollback = write.rollback_recorded
        || (write.recording == color.recording_status && write.serial == color.serial && color.rollback_recorded);
    if (!rollback && ColourRecordingCompletedLocked(write.recording)) completed.emplace_back(write.recording, write.serial);
  }
  std::erase_if(color.writes, [&](const auto& write) {
    if (write.recording->closed.load() && !write.recording->submitted.load()) return true;
    const bool rollback = write.rollback_recorded
        || (write.recording == color.recording_status && write.serial == color.serial && color.rollback_recorded);
    if (rollback && ColourRecordingCompletedLocked(write.recording)) return true;
    // This replacement was nominated only after this exact older writer had
    // completed, before any commands for the replacement were recorded.
    return write.replacement != nullptr && std::ranges::any_of(completed, [&](const auto& next) {
      return next.first == write.replacement && next.second == write.replacement_serial;
    });
  });
}

// Called by the tracker prune callback with runtime_mutex and tracker_mutex
// held. Preserve ordering before the exact generation's receipts are removed.
inline void PreservePresentColourProof(
    const void* marker, const std::vector<submission::GenerationSubmission>& submissions) {
  std::erase_if(standalone_scene_writes, [&](const auto& write) { return marker == write.recording.get(); });
  for (auto& capture : present_guide_sets) {
    if (!capture.observes_scene_writes || capture.sr_recording == nullptr) continue;
    if (marker == capture.marker) {
      capture.retired_scene_order = LatestColourOrder(submissions,
          {capture.sr_recording->list, capture.sr_recording->generation});
    }
    for (auto& write : capture.scene_writes) {
      if (marker == write.recording.get()) {
        write.retired_order = LatestColourOrder(submissions, {write.recording->list, write.recording->generation});
      }
    }
  }
  const auto last_submission = [&](std::pair<uint64_t, uint64_t> recording) {
    std::vector<std::pair<FenceRef, uint64_t>> receipts;
    for (const auto& proof : submissions) {
      if (!proof.CanSupplyContents() || std::pair{proof.list_identity, proof.recording_generation} != recording) {
        return std::pair<FenceRef, uint64_t>{};
      }
      receipts.emplace_back(proof.fence, proof.value);
    }
    return LatestColourSubmission(receipts);
  };
  for (auto& [_, stream] : present_streams) {
    auto& color = stream.native_color;
    if (marker == color.marker) {
      auto [fence, value] = last_submission(color.recording);
      color.retired_fence = std::move(fence);
      color.retired_value = value;
    }
    for (auto& write : color.writes) {
      if (marker == write.recording.get()) {
        write.retired_order = LatestColourOrder(submissions, {write.recording->list, write.recording->generation});
      }
    }
    for (auto& write : stream.colour_overwrites) {
      if (marker != write.recording.get()) continue;
      write.retired_order = LatestColourOrder(submissions, {write.recording->list, write.recording->generation});
    }
    CompactPresentNativeColourWritesLocked(color);
  }
}

inline submission::QueueOrderProof ColourRecordingOrder(
    const std::shared_ptr<submission::RecordingStatus>& recording, const submission::QueueOrderProof& retired_order) {
  if (recording == nullptr || !recording->submitted.load()) return {};
  submission::QueueOrderProof order;
  bool live = false;
  submission::InspectRecordedWork([&](uint64_t list, uint64_t generation, const submission::Generation& data) {
    if (list == recording->list && generation == recording->generation) {
      live = true;
      if (data.first_execute != 0 && data.first_submission_index < data.submissions.size() && data.unreserved_submissions == 0) {
        order = LatestColourOrder(data.submissions, {list, generation});
      }
    }
    return false;
  }, nullptr);
  if (live) return order;
  std::lock_guard lock(submission::tracker_mutex);
  return (recording->completed_healthy
      && std::ranges::find(recording->completed_uses, recording.get()) != recording->completed_uses.end() ? retired_order
                                                                                                      : submission::QueueOrderProof{});
}

inline bool StandaloneSceneSuperseded(const PresentGuideSet& capture) {
  if (capture.scene_writes.empty()) return false;
  const auto source_order = ColourRecordingOrder(capture.sr_recording, capture.retired_scene_order);
  return std::ranges::any_of(capture.scene_writes, [&](const auto& write) {
    if (!write.recording->submitted.load()) return false;
    // A same-list write is enrolled only after the captured SR command.
    if (write.recording == capture.sr_recording || !write.recording->commands_closed.load()) return true;
    const auto write_order = ColourRecordingOrder(write.recording, write.retired_order);
    return !write_order.Precedes(source_order);
  });
}

inline std::pair<FenceRef, uint64_t> NativeColourSubmission(const PresentStream::NativeColour& color) {
  if (color.marker == nullptr) return {};
  std::vector<std::pair<FenceRef, uint64_t>> receipts;
  switch (submission::UseSubmissionTokens(color.marker, &receipts)) {
    case submission::UseSubmission::kComplete: return {color.retired_fence, color.retired_value};
    case submission::UseSubmission::kTokens: return LatestColourSubmission(receipts);
    case submission::UseSubmission::kUnsubmitted: return {};
  }
  return {};
}

inline bool NativeColourWriterOutstanding(const PresentStream::NativeColour& color, const PresentStream::NativeColour::Write& write) {
  const auto& recording = write.recording;
  if (recording == nullptr || !recording->closed.load()) return true;
  if (!recording->submitted.load()) return false;
  if (!write.rollback_recorded
      && !(recording == color.recording_status && write.serial == color.serial && color.rollback_recorded)) return true;
  std::lock_guard lock(submission::tracker_mutex);
  return !recording->completed_healthy
      || std::ranges::find(recording->completed_uses, recording.get()) == recording->completed_uses.end();
}

inline bool NativeColourWriteOutstanding(const PresentStream::NativeColour& color) {
  return std::ranges::any_of(color.writes, [&](const auto& write) { return NativeColourWriterOutstanding(color, write); });
}

inline submission::QueueOrderProof NativeColourOrder(const PresentStream::NativeColour& color) {
  submission::QueueOrderProof last;
  for (const auto& write : color.writes) {
    if (!NativeColourWriterOutstanding(color, write)) continue;
    if (!write.comparable || !write.recording->closed.load()) return {};
    const auto order = ColourRecordingOrder(write.recording, write.retired_order);
    if (order.domain == 0 || (last.domain != 0 && last.domain != order.domain)) return {};
    if (last.domain == 0 || last.Precedes(order)) last = order;
  }
  return last;
}

inline bool PresentColourSuperseded(const PresentStream& stream, uint64_t version,
    const submission::QueueOrderProof& delivered, const void* backbuffer) {
  if (delivered.domain == 0) return false;
  return std::ranges::any_of(stream.colour_overwrites, [&](const auto& write) {
    return write.guide_serial == version && write.backbuffer == backbuffer
        && delivered.Precedes(ColourRecordingOrder(write.recording, write.retired_order));
  });
}

// Every real cached-color copy has a writer, including a redelivery on another
// recording. Discarding that recording must not discard the accepted producer.
inline void RegisterPresentNativeColourWrite(PresentStream* owner, ID3D12GraphicsCommandList* list,
    const output_framerate::OutputIdentity& output, const void* canonical_backbuffer,
    uint64_t color_version, uint64_t serial, bool redelivery) {
  if (owner == nullptr || list == nullptr || canonical_backbuffer == nullptr) return;
  auto& color = owner->native_color;
  const bool same_buffer = color.backbuffer == canonical_backbuffer;
  const bool cached_color = redelivery && same_buffer && color.serial == serial && color.output
      && (!output || output == color.output);
  if (!output && !cached_color && (!same_buffer || color.writes.empty())) return;
  const auto recording = submission::ObserveRecording(list);
  if (redelivery && !cached_color && output && (!same_buffer || color.output != output)) {
    // The physical write is known, but its source version is not. It cannot
    // grant a later ordinary write merely because the old cache was retired.
    color = {.output = output, .backbuffer = canonical_backbuffer, .serial = serial};
  }
  if (!redelivery && output) {
    for (auto& write : color.writes) {
      if (write.recording == color.recording_status && write.serial == color.serial) write.rollback_recorded |= color.rollback_recorded;
    }
    auto writes = (same_buffer && color.output == output
            && !PresentColourSuperseded(*owner, color.guide_serial, NativeColourOrder(color), canonical_backbuffer)
        ? std::move(color.writes) : std::vector<PresentStream::NativeColour::Write>{});
    color = {.output = output, .backbuffer = canonical_backbuffer, .guide_serial = color_version,
        .recording = {recording->list, recording->generation}, .marker = recording.get(), .serial = serial,
        .recording_status = recording, .writes = std::move(writes)};
  }
  if (std::ranges::none_of(color.writes, [&](const auto& write) { return write.recording == recording && write.serial == serial; })) {
    color.writes.push_back({.recording = recording, .serial = serial, .comparable = cached_color || (!redelivery && output)});
  }
  submission::TrackUse(list, recording.get());
  {
    std::lock_guard lock(submission::tracker_mutex);
    CompactPresentNativeColourWritesLocked(color);
    for (auto& write : color.writes) {
      if (write.recording == recording || !ColourRecordingCompletedLocked(write.recording)) continue;
      const auto replacement = std::ranges::find_if(color.writes, [&](const auto& candidate) {
        return candidate.recording == write.replacement && candidate.serial == write.replacement_serial;
      });
      if (replacement != color.writes.end() && !replacement->rollback_recorded
          && !(replacement->recording->closed.load() && !replacement->recording->submitted.load())) continue;
      write.replacement = recording;
      write.replacement_serial = serial;
    }
  }
}

inline void SettlePresentNativeColourWrite(PresentStream* owner,
    const std::shared_ptr<submission::RecordingStatus>& recording, uint64_t serial, bool accepted, bool rollback_recorded) {
  if (owner == nullptr || recording == nullptr) return;
  auto& color = owner->native_color;
  if (color.recording_status == recording && color.serial == serial) {
    color.accepted = accepted;
    color.rollback_recorded = rollback_recorded;
  }
  const auto write = std::ranges::find_if(color.writes, [&](const auto& candidate) {
    return candidate.recording == recording && candidate.serial == serial;
  });
  if (write == color.writes.end()) return;
  if (recording->closed.load() && !recording->submitted.load()) {
    color.writes.erase(write);
    if (color.writes.empty()) color = {};
    return;
  }
  write->rollback_recorded = rollback_recorded;
}

inline uint64_t PresentColourVersion(PresentStream& stream, const void* backbuffer) {
  if (backbuffer == nullptr) return 0;
  if (stream.native_color.backbuffer == backbuffer && !NativeColourWriteOutstanding(stream.native_color)) {
    stream.native_color = {};
  }
  const auto order = present_queue_order.load(std::memory_order_acquire);
  if (order != nullptr) {
    std::unique_lock gate(order->submit_mutex, std::try_to_lock);
    if (gate) {
      PresentGuideSet* match = nullptr;
      for (auto& capture : present_guide_sets) {
        const auto& frame = capture.base_frame;
        if (capture.serial == 0 || frame.backbuffer != backbuffer || frame.swapchain_epoch != stream.base_frame_epoch
            || !CurrentPresentSource(capture, stream, order->queue)) continue;
        if (match != nullptr) {
          match = nullptr;
          break;
        }
        match = &capture;
      }
      if (match != nullptr && MatchPresentSourceSubmission(order->queue, match, order)) {
        const auto& color = stream.native_color;
        if (color.output == stream.output && color.backbuffer == backbuffer && NativeColourWriteOutstanding(color)
            && !PresentColourSuperseded(stream, color.guide_serial, NativeColourOrder(color), backbuffer)) return color.guide_serial;
        return match->serial;
      }
    }
  }
  // Queue progress orders consumers, but a readback or another output's
  // Execute cannot change this BB version after its SR guides were cleared.
  const auto& color = stream.native_color;
  if (color.output == stream.output && color.backbuffer == backbuffer && color.guide_serial != 0
      && !PresentColourSuperseded(stream, color.guide_serial, NativeColourOrder(color), backbuffer)) return color.guide_serial;
  const auto& ordinary = stream.ordinary_color;
  if (ordinary.executed && ordinary.output == stream.output && ordinary.backbuffer == reinterpret_cast<uintptr_t>(backbuffer)
      && stream.ordinary_color_guide_serial != 0
      && !(ordinary.proofs_healthy && ordinary.submission.signaled
          && PresentColourSuperseded(stream, stream.ordinary_color_guide_serial, stream.ordinary_color_order, backbuffer))) {
    return stream.ordinary_color_guide_serial;
  }
  return 0;
}

#include "native_fg_tag_source.hpp"
#include "fg_native.hpp"

// Transfer the final base edit while the unmodified B is still available.
// Reusing the game's original H with the enhanced B would classify the NR
// delta as HUD. Never evaluate NR again, or combine different color spaces.
inline void native_fg_input::TransferEdit(Receipt* receipt, ID3D12Device* device, ID3D12GraphicsCommandList* commands,
                                          ID3D12Resource* source, ID3D12Resource* base, D3D12_RESOURCE_STATES base_state) {
  const auto shape = base->GetDesc();
  const auto result = source->GetDesc();
  if (!receipt->hudless.FitsLayer(shape) || source == base || result.Width != shape.Width || result.Height != shape.Height
      || CodecViewFormat(ConcreteResourceFormat(result.Format)) != shape.Format
      || ((shape.Flags | result.Flags) & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) return;
  const auto& h = receipt->hudless;
  const auto& ui = receipt->ui;
  if (h.texture.Get() == source || h.texture.Get() == base
      || (h.texture->GetDesc().Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) return;
  const auto surface = Acquire(Role::EDITED_HUDLESS, device, shape);
  if (!surface || !fg_service::EnsureNativeLayerHeap(device, surface->heap.GetAddressOf())
      || !EnsureCodecRootSignature(device)
      || !CreateCodecPipelineState(device, __native_fg_color, &codec_pipeline.native_hudless,
          L"DLSS5 native FG HUD-less layer", "native FG HUD-less layer", codec_pipeline.root_signature, true)) return;
  surface->recording = submission::ObserveRecording(commands);
  if (!surface->recording) return;

  // Editing H alone with an unchanged U loses alpha * (B' - B) on composition.
  const auto paired = ui.FitsLayer(shape) && ui.texture.Get() != h.texture.Get() && ui.texture.Get() != source && ui.texture.Get() != base
          && !(ui.texture->GetDesc().Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)
      ? Acquire(Role::EDITED_UI, device, shape) : nullptr;
  if (paired) paired->recording = surface->recording;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  Transition(commands, source, D3D12_RESOURCE_STATE_COPY_SOURCE, read);
  Transition(commands, base, base_state, read, 0u);
  Transition(commands, h.texture.Get(), h.state, read, 0u);
  if (paired) Transition(commands, ui.texture.Get(), ui.state, read, 0u);
  fg_service::DispatchNativeLayers(device, commands, codec_pipeline.native_hudless, surface->heap.Get(),
      {source, base, h.texture.Get(), paired ? ui.texture.Get() : nullptr, nullptr},
      {surface->image.Get(), paired ? paired->image.Get() : nullptr}, shape.Format, h.width, h.height);
  if (paired) {
    Transition(commands, ui.texture.Get(), read, ui.state, 0u);
    receipt->edited_ui = {.texture = paired->image, .state = read, .identity = ui.identity,
                          .width = ui.width, .height = ui.height, .snapshot = paired};
  }
  Transition(commands, h.texture.Get(), read, h.state, 0u);
  Transition(commands, base, read, base_state, 0u);
  Transition(commands, source, read, D3D12_RESOURCE_STATE_COPY_SOURCE);
  receipt->edited_hudless = {.texture = surface->image, .state = read, .identity = h.identity,
                              .width = h.width, .height = h.height, .snapshot = surface};
}

// Recording order cannot establish the consumer's color. Inspect actual
// submissions, including later completed writes that no longer block a queue.
inline const char* OrdinaryPresentReceiptRejection(OrdinaryPresentOwnerState* state, ID3D12CommandQueue* consumer_queue,
    const output_framerate::OutputIdentity& output, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  const auto& receipt = state->receipt;
  const auto queue = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(consumer_queue));
  renodx::utils::directx::NativeFromReShadeProxy(&consumer_queue);
  FenceRef ordered_fence;
  {
    std::shared_lock completion_lock(queue_completion_mutex);
    if (const auto completion = queue_completions.find(consumer_queue); completion != queue_completions.end()) {
      ordered_fence = FenceRef(completion->second.fence);
    }
  }
  const submission::OutputUse color{.resource = reinterpret_cast<const void*>(state->backbuffer), .subresource = receipt.subresource};
  const bool output_ordered = submission::OutputWriteOrdered(color, receipt.submission.recording, ordered_fence.fence);
  submission::InspectRecordedWork([&](uint64_t list, uint64_t generation, const submission::Generation& recorded) {
    if (std::pair{list, generation} == receipt.submission.recording || recorded.first_execute <= receipt.first_execute) return false;
    if (std::ranges::any_of(recorded.classified_uses, [&](const auto& use) {
          return use.kind == submission::UseKind::kOutputColor && use.output.resource == color.resource
              && (use.output.subresource == color.subresource
                  || use.output.subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
        })) state->producer_conflict = true;
    return false;
  }, nullptr);
  // SDK views and enable epochs can change while this physical color stays.
  const bool same_output = output && receipt.output && output.device == receipt.output.device
      && output_framerate::MatchPresentOutput(receipt.attempt.owner, state->backbuffer) == output;
  const bool same_region = receipt.subresource == 0 && receipt.x == x && receipt.y == y
      && receipt.width == width && receipt.height == height;
  const bool ordered = receipt.proofs_complete || (queue != 0 && queue == receipt.submission.queue);
  if (!output_ordered) return "ordinary_output_conflict";
  if (state->producer_conflict) return "ordinary_new_producer_uncovered";
  if (!same_output) return "ordinary_output_unconfirmed";
  if (!same_region) return "ordinary_region_uncovered";
  if (!receipt.proofs_healthy) return "ordinary_first_submission_unproven";
  if (!receipt.submission.signaled) return "ordinary_signal_failed";
  if (!ordered) return "ordinary_queue_unordered";
  if (!receipt.output_ready || !receipt.group_complete) return "ordinary_group_incomplete";
  return nullptr;
}

inline fg::xefg::OrdinaryPresentClaim ClaimOrdinaryPresentColour(const fg::FrameInput& input) noexcept {
  using Claim = fg::xefg::OrdinaryPresentClaim;
  try {
    const auto backbuffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(input.backbuffer));
    const auto hudless = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(input.hudless));
    if (backbuffer == 0) return Claim::NO_MATCH;
    RuntimeLock lock(runtime_mutex);
    RefreshOrdinaryPresentCompletionLocked();
    OrdinaryPresentOwnerState* match = nullptr;
    for (auto& [_, state] : ordinary_present_attempts) {
      if (state.backbuffer != backbuffer || !state.receipt.executed) continue;
      if (match != nullptr) return Claim::CONFLICT;
      match = &state;
    }
    if (match == nullptr) return Claim::NO_MATCH;
    const auto& receipt = match->receipt;
    const bool hudless_complete = (hudless == 0 || hudless == backbuffer)
        && !(input.ui_composition && (input.ui_mode == 0 || input.ui_mode >= 3) && hudless == 0);
    const char* rejection = OrdinaryPresentReceiptRejection(match, input.queue, input.output,
        input.color_x, input.color_y, input.color_width, input.color_height);
    if (rejection == nullptr && !hudless_complete) rejection = "ordinary_hudless_uncovered";
    if (rejection == nullptr && match->sdk_call != 0) rejection = "ordinary_attempt_already_claimed";
    const Claim claim = (rejection == nullptr ? Claim::COVERED : Claim::CONFLICT);
    if (!fg::xefg::AcceptOrdinaryPresentReceipt(input, receipt, claim,
            rejection != nullptr ? rejection : "ordinary_owner_receipt")) return Claim::CONFLICT;
    if (match->sdk_call == 0) {
      match->sdk_owner = input.diagnostic_context;
      match->sdk_call = fg::xefg::ServiceCall(input);
    }
    fg_service::ObserveOrdinaryHandoffInput(input, receipt.game_reset_observed);
    return claim;
  } catch (...) {
    return Claim::CONFLICT;
  }
}

inline void ClaimOrdinaryOffPresentColour(const fg::xefg::OrdinaryOffPresent& turn,
    fg::xefg::OrdinaryPresentAttempt attempt) noexcept {
  using Claim = fg::xefg::OrdinaryPresentClaim;
  try {
    RuntimeLock lock(runtime_mutex);
    auto* const owner = reinterpret_cast<const void*>(attempt.owner);
    const auto found = ordinary_present_attempts.find(owner);
    if (found == ordinary_present_attempts.end() || found->second.attempt != attempt
        || CurrentOrdinaryPresentAttempt(owner) != attempt || attempt.owner != turn.physical_output.swapchain
        || found->second.backbuffer != turn.access.backbuffer) return;
    auto& state = found->second;
    if (turn.input_rejection != nullptr) return;
    const bool stock_source = state.stock_host_turn != 0 && state.sdk_call == 0
        && state.stock_host_turn == fg::xefg::StockHostPresentTurn(attempt.owner);
    if (stock_source) {
      if (!fg::xefg::BindOrdinaryOffPresentAttempt(turn, attempt, "off_stock_host_attempt")) return;
    } else if (state.sdk_call != turn.access.call || state.sdk_owner != turn.access.owner) {
      return;
    }
    state.off_recording = false;
    if (!state.receipt.executed) return;
    RefreshOrdinaryPresentCompletionLocked();
    const auto& receipt = state.receipt;
    const auto& entry = state.event_access;
    const char* rejection = nullptr;
    if (!state.pre_effects_full_color) {
      rejection = "off_pre_fx_full_color_unavailable";
    } else if (entry.context != turn.access.context || entry.owner != turn.access.owner || entry.epoch != turn.access.epoch
        || entry.declaration != turn.access.declaration || entry.output != turn.access.output
        || receipt.context != entry.context || receipt.epoch != entry.epoch || receipt.call != entry.call) {
      rejection = "off_ordinary_attempt_version_unconfirmed";
    }
    if (rejection == nullptr) {
      rejection = (state.queue == 0 || receipt.submission.queue != state.queue ? "off_ordinary_producer_queue_unconfirmed"
          : OrdinaryPresentReceiptRejection(&state, turn.queue, turn.access.output, 0, 0, turn.width, turn.height));
    }
    if (stock_source) {
      state.sdk_call = turn.access.call;
      state.sdk_owner = turn.access.owner;
    }
    fg::xefg::AcceptOrdinaryOffPresentReceipt(turn, receipt, rejection == nullptr ? Claim::COVERED : Claim::CONFLICT,
        rejection != nullptr ? rejection : "off_ordinary_owner_receipt");
  } catch (...) {
    // The bound attempt still prevents replay if a proof cannot be collected.
  }
}

inline void FinishOrdinaryPresentColour(const fg::xefg::OrdinaryPresentReceipt& receipt,
    const fg::FrameInput& input, uint64_t call, HRESULT status) noexcept {
  RuntimeLock lock(runtime_mutex);
  const auto* owner = reinterpret_cast<const void*>(receipt.attempt.owner);
  const auto found = ordinary_present_attempts.find(owner);
  const bool current_attempt = found != ordinary_present_attempts.end() && found->second.attempt == receipt.attempt
      && (found->second.sdk_call == 0
          || (found->second.sdk_owner == input.diagnostic_context && found->second.sdk_call == call));
  const bool accepted_off = call != 0 && !input.fg_enabled && receipt.call == call
      && receipt.context == input.context && receipt.epoch == input.epoch && receipt.output == input.output;
  const bool executed = (current_attempt ? found->second.receipt.executed : accepted_off && receipt.executed);
  if (status != S_OK && executed) {
    if (const auto stream = present_streams.find(owner); stream != present_streams.end()
        && (stream->second.ordinary_color.attempt == receipt.attempt
            || (current_attempt && !stream->second.ordinary_color.attempt))) {
      // A nested callback can replace the event entry while this outer
      // receipt still names the last ordinary write to the model's history.
      if (stream->second.ordinary_color.attempt == receipt.attempt) {
        stream->second.ordinary_color.group_complete = false;
      }
      ResetPresentStreamHistory(&stream->second, kResetRecovery);
    }
  }
  if (current_attempt) {
    ordinary_present_attempts.erase(found);
  }
  std::erase(ordinary_present_event_attempts, receipt.attempt);
}

inline void InvalidateOrdinaryPresentAttempts(uintptr_t swapchain) noexcept {
  RuntimeLock lock(runtime_mutex);
  InvalidateOrdinaryPresentAttemptsLocked(swapchain);
}

inline void ConfigureOrdinaryPresentOwner() {
  fg::xefg::ConfigureOrdinaryPresentOwner(ClaimOrdinaryPresentColour, FinishOrdinaryPresentColour,
      InvalidateOrdinaryPresentAttempts, FindOrdinaryPresentAttempt, EndOrdinaryPresentAttempt,
      ClaimOrdinaryOffPresentColour, ResolveOrdinaryMonitorColor);
}

// Caller holds runtime_mutex. The independent preparation Execute never
// reaches this entry; only the ordinary color recording publishes a receipt.
inline void PublishOrdinaryPresentColour(const fg::xefg::OrdinaryPresentAccess& access,
    PresentStream* stream, bool frame_ordered,
    ID3D12Resource* backbuffer, const PresentTarget& target, const NrRecording& recording,
    const fg::xefg::OrdinarySubmissionFact& submission_fact, bool reset_observed,
    const submission::QueueOrderProof& queue_order, ID3D12GraphicsCommandList* list,
    const NVSDK_NGX_Handle* handle) {
  const auto found = ordinary_present_attempts.find(reinterpret_cast<const void*>(target.ordinary_attempt.owner));
  if (found == ordinary_present_attempts.end()) return;
  auto* owner = &found->second;
  if (owner->attempt != target.ordinary_attempt
      || owner->backbuffer != access.backbuffer || owner->receipt.executed) return;
  const auto desc = backbuffer->GetDesc();
  owner->receipt = {.attempt = owner->attempt, .output = owner->output, .swapchain = owner->swapchain,
      .backbuffer = access.backbuffer, .width = static_cast<uint32_t>(desc.Width), .height = desc.Height,
      .context = access.context, .epoch = access.epoch, .call = access.call,
      .executed = true, .output_ready = recording.output_ready, .group_complete = recording.group_complete,
      .game_reset_observed = reset_observed, .submission = submission_fact};
  SnapshotOrdinaryPresentProof(&owner->receipt);
  stream->ordinary_color = owner->receipt;
  stream->ordinary_color_guide_serial = (frame_ordered ? target.guide_serial : 0);
  stream->ordinary_color_order = queue_order;

  if (target.domain != present_restore_scope::Domain::FINAL_PRESENT || target.d3d11_bridge
      || target.stage_execution_plan != nullptr || target.native_fg_inputs || target.native_prefg_resolution_pair
      || !recording.output_ready || !recording.group_complete || !owner->receipt.proofs_healthy
      || !submission_fact.signaled || submission_fact.queue == 0 || submission_fact.fence_value == 0
      || recording.model_pass_mask == 0
      || recording.model_pass_mask != recording.model_evaluate_mask
      || !CurrentOriginalNrApi() || original_nr_init_generation == 0) return;
  const auto output = output_framerate::MatchPresentColorOwner(owner->output, access.backbuffer);
  const auto feature = features.find(handle);
  if (output.swapchain != owner->attempt.owner || feature == features.end()) return;
  uint32_t core_pass_mask = 0;
  for (uint32_t pass = 0; pass < kMaxNrPasses; ++pass) {
    if ((recording.model_pass_mask & (1u << pass)) == 0) continue;
    const auto& model = feature->second.slots[pass];
    const bool core_family = model.via_core && ngx_core_module != nullptr
        && model.evaluate_feature == core_evaluate_feature && model.release_feature == core_release_feature
        && model.destroy_parameters == core_destroy_parameters;
    if (model.handle == nullptr || model.parameters == nullptr
        || (!core_family && !WarmPresentModelOnBinding(model))) return;
    if (core_family) {
      core_pass_mask |= 1u << pass;
    }
  }
  Microsoft::WRL::ComPtr<ID3D12Device> face;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&face))) || face.Get() != direct_device
      || face.Get() != present_ring.device || present_ring.fence == nullptr) return;
  // One completed recording proves this face for the same binding. Preserve
  // its earliest exact signal even when a newer recording is already queued.
  auto& proof = stream->ordinary_recording_face;
  if (proof.BindingCurrent(output, submission_fact.queue, present_ring.fence)
      && proof.core_pass_mask == core_pass_mask) return;
  proof = {.owner = output, .device = std::move(face), .queue = submission_fact.queue, .image = direct_api.module,
      .core = (core_pass_mask != 0 ? ngx_core_module : nullptr), .core_pass_mask = core_pass_mask,
      .image_generation = direct_api.original_image_generation, .init_generation = original_nr_init_generation,
      .fence = FenceRef(present_ring.fence), .fence_value = submission_fact.fence_value};
}

inline bool ResumeOrdinaryPresentLocked(ID3D12GraphicsCommandList* command_list = nullptr,
    PresentTarget* target = nullptr, ID3D12Resource* backbuffer = nullptr) {
  if (target != nullptr) {
    target->original_signed_runtime = false;
  }
  if (target != nullptr && backbuffer != nullptr && !fg::xefg::QueryOrdinaryPresent(0,
          reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffer)), target->adaptive_output).allowed) {
    return false;
  }
  if (direct_api.private_instance && command_list != nullptr) {
    auto decline = NrDeclineReason::kNrRuntimeUnavailable;
    if (!EnsureDirectRuntime(command_list, &decline, false)) {
      CountNrDecline(decline);
      return false;
    }
  }
  if (target == nullptr || backbuffer == nullptr) return true;
  const auto extent = backbuffer->GetDesc();
  const auto identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffer));
  if (SharesWarmPresentRuntime(*target, identity, static_cast<uint32_t>(extent.Width), extent.Height)) {
    ID3D12Device* face = nullptr;
    const HRESULT got_face = (command_list != nullptr ? command_list->GetDevice(IID_PPV_ARGS(&face)) : E_INVALIDARG);
    const bool same_face = SUCCEEDED(got_face) && face == direct_device;
    ReleaseCom(face);
    if (!same_face) return false;
    // Only an already matched output can keep the original parameter family
    // on the ordinary path; unrelated Present and Core admission are unchanged.
    target->original_signed_runtime = true;
  }
  return true;
}

// The ordinary route and B1 share the same private Present recording and ring.
// Caller owns the NGX turn and runtime_mutex. A null API queue is used by the
// native GPU fixture, which has no earlier ReShade add-on work to flush.
inline bool SubmitPresentGroup(ID3D12CommandQueue* native_queue,
    reshade::api::command_queue* queue, PresentSlot* slot, PresentStream& stream,
    bridge::OwnedParameters& block, PresentGuideSet* guides, PresentTarget& target,
    bool neutral_model, const std::vector<std::pair<FenceRef, uint64_t>>& waits,
    PresentQueueOrder* base_order = nullptr, bool host_color_turn = false) {
  bool terminal_named = false;
  auto* const backbuffer = GetD3D12Resource(&block, NVSDK_NGX_Parameter_Output);
  const auto backbuffer_identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffer));
  const auto write_access = fg::xefg::QueryOrdinaryPresent(target.swapchain_identity, backbuffer_identity, target.adaptive_output);
  if (!write_access.allowed) {
    fg::xefg::ObserveOrdinaryPresentSubmission(write_access, {.reason = "output_write_permission_unavailable"});
    return false;
  }
  if (stream.private_edit != nullptr && stream.private_edit->source.application_color == backbuffer_identity
      && stream.private_edit->source.application_attempt == stream.standalone_source.application_attempt
      && stream.private_edit->source.buffer_generation == stream.standalone_source.buffer_generation) {
    return true;
  }
  const bool mixed = target.stage_execution_plan != nullptr;
  fg::xefg::OrdinaryPresentAttempt off_attempt;
  uint64_t stock_host_turn = 0;
  if (target.ordinary_attempt) {
    const auto owner = ordinary_present_attempts.find(reinterpret_cast<const void*>(target.ordinary_attempt.owner));
    if (owner == ordinary_present_attempts.end() || owner->second.attempt != target.ordinary_attempt
        || owner->second.backbuffer != write_access.backbuffer || owner->second.receipt.executed) return false;
    if (owner->second.off_recording) {
      off_attempt = target.ordinary_attempt;
    }
    stock_host_turn = owner->second.stock_host_turn;
  }
  const bool stock_off = stock_host_turn != 0 && stock_host_turn == fg::xefg::StockOffSourceTurn(
      write_access, reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(native_queue)));
  if (!stock_off && !mixed && target.domain == present_restore_scope::Domain::FINAL_PRESENT && write_access.requires_off_turn) {
    const auto* turn = fg::xefg::CurrentOrdinaryOffPresent();
    if (!off_attempt || turn == nullptr || turn->input_rejection != nullptr
        || !fg::xefg::MatchesOrdinaryOffAccess(*turn, write_access) || !fg::xefg::OrdinarySdkInactive(write_access)) {
      fg::xefg::ObserveOrdinaryPresentSubmission(write_access, {.reason = "ordinary_sdk_consumer_parameters_unavailable"});
      return false;
    }
    if (renodx::utils::directx::NativeIdentity(native_queue) != renodx::utils::directx::NativeIdentity(turn->queue)) {
      fg::xefg::ObserveOrdinaryPresentSubmission(write_access, {.reason = "off_ordinary_producer_queue_unconfirmed"});
      return false;
    }
  }
  const auto warm_owner = (!neutral_model && !mixed && target.domain == present_restore_scope::Domain::FINAL_PRESENT
      ? output_framerate::MatchPresentColorOwner(target.adaptive_output, write_access.backbuffer)
      : output_framerate::OutputIdentity{});
  const auto warm_entry = present_streams.find(reinterpret_cast<const void*>(warm_owner.swapchain));
  const bool track_warm_color = warm_owner && warm_entry != present_streams.end() && &stream == &warm_entry->second;
  const auto extent = backbuffer != nullptr ? backbuffer->GetDesc() : D3D12_RESOURCE_DESC{};
  const bool order_shared_group = track_warm_color && WarmPresentColorEligible(target)
      && WarmPresentColorCurrent(stream.warm_color, warm_owner, target, static_cast<uint32_t>(extent.Width), extent.Height);
  WarmPresentQueueWaits handoff_waits;
  const auto output_write_ordered = [&](const std::pair<uint64_t, uint64_t>& recording) {
    FenceRef ordered_fence;
    {
      std::shared_lock completion_lock(queue_completion_mutex);
      if (const auto completion = queue_completions.find(native_queue); completion != queue_completions.end()) {
        ordered_fence = FenceRef(completion->second.fence);
      }
    }
    const submission::OutputUse color{.resource = renodx::utils::directx::NativeIdentity(backbuffer),
        .subresource = 0, .version = target.base_frame.sequence};
    if (order_shared_group
        ? ProveWarmPresentQueueOrder(stream, std::span{&color, 1}, recording, ordered_fence.fence, &handoff_waits)
        : submission::OutputWriteOrdered(color, recording, ordered_fence.fence)) return true;
    std::vector<submission::RecordingBlocker> blockers;
    submission::OutputWriteOrdered(color, recording, ordered_fence.fence, &blockers);
    LogRecordedWorkBlockers("ordinary Present output conflict", blockers);
    fg::xefg::ObserveOrdinaryPresentSubmission(write_access,
        {.reason = "conflicting_output_recording", .recording = recording});
    CountNrDecline(NrDeclineReason::kPresentBusy);
    terminal_named = true;
    return false;
  };
  if (!output_write_ordered(submission::RecordingIdentity(slot->list))) return false;
  if (!ResumeOrdinaryPresentLocked(slot->list, &target, backbuffer)) {
    fg::xefg::ObserveOrdinaryPresentSubmission(write_access, {.reason = "runtime_unavailable"});
    return false;
  }
  if (present_ring.queue != native_queue) {
    if (!PresentRingComplete()) return false;
    native_queue->AddRef();
    ReleaseCom(present_ring.queue);
    present_ring.queue = native_queue;
  }
  auto* motion = GetD3D12Resource(&block, NVSDK_NGX_Parameter_MotionVectors);
  auto* depth = GetD3D12Resource(&block, NVSDK_NGX_Parameter_Depth);
  const auto* ordered_read = (target.temporal_native_current && guides != nullptr
      && guides->dx12_ordered_sr_output && !guides->native_copy_tail.sealed ? guides->dx12_guide_read.get() : nullptr);
  if (ordered_read && !OrderStandaloneDx12GuideRead(*guides, native_queue)) return false;
  const bool base_frame = target.base_frame_epoch != 0;
  const bool identified_frame = present_frame_policy::Known(target.base_frame);
  target.spatial_frame = {};
  if (nr_foveated_enabled.load(std::memory_order_relaxed) && !base_frame && !mixed
      && target.temporal_fg_consumer && stream.temporal_fg_owner && target.temporal_native_current
      && guides != nullptr && motion != nullptr && motion == (ordered_read ? ordered_read->motion.Get() : guides->motion)
      && depth != nullptr && depth == (ordered_read ? ordered_read->depth.Get() : guides->depth) && backbuffer != nullptr) {
    // Use the exact application proof during both model preparation and the
    // later color recording. Native current M/D remain the NR bindings here.
    target.look_native_jitter_uv = LookJitter(guides->contract);
    const auto owner = ordinary_present_attempts.find(reinterpret_cast<const void*>(target.ordinary_attempt.owner));
    target.spatial_frame = IndependentFgSpatialFrame(
        stream, target, (owner != ordinary_present_attempts.end() ? &owner->second : nullptr),
        backbuffer_identity, reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(native_queue)), extent);
  }
  target.independent_resolution_pair = target.independent_resolution_pair
      && stream.fg_multiplier == 1;
  const bool independent_pair = PresentResolutionPairAllowed(target);
  const auto* const handle = stream.Handle(neutral_model);
  if (order_shared_group && stream.warm_color.xefg) {
    ResetPresentStreamHistory(&stream, kResetSourceChange);
  }
  if (target.warm_neutral_guides) {
    if (!track_warm_color || !target.original_signed_runtime) return false;
  }
  bool recording_started = false;
  bool recording_closed = false;
  bool submitted = false;
  bool adaptive_delivered = false;
  bool source_flushed = false;
  std::optional<temporal_backend::FrameDx12> staged_motion_source;
  temporal_backend::NvofOutcomeDx12 nvof_outcome;
  temporal_backend::NvofSettingsReceiptDx12 nvof_settings;
  NrRecording recording;
  NrModelPreparationResult preparation;
  const auto execute_owned = [&](ID3D12CommandList* list) {
    struct CommitScope {
      PresentQueueOrder* previous;
      ~CommitScope() { committing_present_queue = previous; }
    };
    const CommitScope commit{std::exchange(committing_present_queue, base_order)};
    native_queue->ExecuteCommandLists(1, &list);
  };
  const auto order_previous_editor = [&] {
    if (!SealPresentEditor()) return false;
    const auto previous = std::max(stream.last_private_edit_value, present_ring.recovered_editor);
    if (previous == 0) return true;
    if (!present_ring.editor_fence
        || (present_ring.editor_fence->GetCompletedValue() < previous
            && FAILED(native_queue->Wait(present_ring.editor_fence.Get(), previous)))) return false;
    stream.last_private_edit_value = 0;
    return true;
  };
  const auto cancel = [&](int*) {
    if (!terminal_named) {
      CountNrDecline(preparation.decline != NrDeclineReason::kCount ? preparation.decline
          : preparation.state == NrModelPreparationState::PENDING || preparation.state == NrModelPreparationState::RECORDED
              ? NrDeclineReason::kSlotWarmupMaturation : NrDeclineReason::kPresentBusy);
    }
    if (target.adaptive_output && !adaptive_delivered && recording.adaptive_delivery.frame.session != nullptr) {
      ResolveAdaptiveDelivery(recording.adaptive_delivery, false);
    }
    if (identified_frame && !base_frame && !submitted) {
      stream.base_frame_clock.complete = false;
      stream.base_history_unbound = true;
    }
    if (!recording_started || submitted) return;
    if (staged_motion_source && slot->temporal != nullptr) {
      slot->temporal->DiscardNvof(*staged_motion_source);
    }
    // CPU-side NGX/state ledgers may have advanced even if Close failed.
    // Discard the recording and retire its private state before another try.
    if (!recording_closed) slot->list->Close();
    submission::DiscardOwnedRecording(slot->list, submission::RecordingOwner::kOrdinaryPresent);
    if (auto feature = features.find(handle); feature != features.end()) {
      ReleaseAllNrSlots(feature->second, true);
      if (base_frame || identified_frame) {
        ReleaseCom(feature->second.norm.commit);
        feature->second.norm = {};
      }
    }
    RetireWorkset({handle, reinterpret_cast<const ID3D12Resource*>(&stream)});
    if (slot->temporal != nullptr && slot->temporal == stream.temporal) stream.temporal.reset();
    ResetPresentStreamHistory(&stream);
  };
  int cancellation_key = 0;
  const std::unique_ptr<int, decltype(cancel)> cancellation(&cancellation_key, cancel);
  if (FAILED(slot->allocator->Reset())
      || FAILED(slot->list->Reset(slot->allocator, nullptr))) {
    CountNrDecline(NrDeclineReason::kPresentBusy);
    terminal_named = true;
    LogPresent(reshade::log::level::error, "a present command list could not be reset");
    return false;
  }
  recording_started = true;
  submission::OnCommandListReset(slot->list);
  submission::SetRecordingOwner(slot->list, submission::RecordingOwner::kOrdinaryPresent);
  const auto pending_preparation = [&] {
    // This attempt has no new creation or color work. The earlier preparation
    // owns its own submission proofs; a later output's ring value is unrelated.
    const bool closed = SUCCEEDED(slot->list->Close());
    submission::DiscardOwnedRecording(slot->list, submission::RecordingOwner::kOrdinaryPresent);
    recording_started = false;
    fg::xefg::ObserveOrdinaryPresentSubmission(write_access,
        {.reason = closed ? "model_preparation_pending" : "model_preparation_close_failed",
         .recording = preparation.recording != nullptr
             ? std::pair{preparation.recording->list, preparation.recording->generation} : std::pair<uint64_t, uint64_t>{}});
    return false;
  };
  if (!PrepareNrModels(slot->list, handle, &block, target, &preparation)) return false;
  if (preparation.state == NrModelPreparationState::PENDING) return pending_preparation();
  if (preparation.state == NrModelPreparationState::RECORDED) {
    if (FAILED(slot->list->Close())) return false;
    recording_closed = true;
    if (!order_previous_editor()) return false;
    ID3D12CommandList* prepared_list = slot->list;
    renodx::utils::directx::NativeFromReShadeProxy(&prepared_list);
    execute_owned(prepared_list);
    slot->value = ++present_ring.submitted;
    const bool signaled = SUCCEEDED(native_queue->Signal(present_ring.fence, slot->value));
    submission::DiscardOwnedRecording(slot->list, submission::RecordingOwner::kOrdinaryPresent);
    // This is initialization, with no color publication to cancel. Its
    // model and allocator stay owned until the actual preparation completes.
    recording_started = false;
    if (!signaled) return false;
  }
  if (preparation.state != NrModelPreparationState::READY) {
    if (preparation.state == NrModelPreparationState::FAILED || preparation.recording == nullptr) return false;
    const auto waiting_started_ns = SteadyNowNs();
    const uint64_t value = present_ring.submitted;
    if (present_ring.fence->GetCompletedValue() < value) {
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (event == nullptr) return false;
      const bool completed = SUCCEEDED(present_ring.fence->SetEventOnCompletion(value, event))
          && WaitForSingleObject(event, kPresentSlotWaitMs) == WAIT_OBJECT_0;
      CloseHandle(event);
      if (!completed) return false;
    }
    if (present_ring.fence->GetCompletedValue() == UINT64_MAX) return false;
    if (!recording_started) {
      if (FAILED(slot->allocator->Reset()) || FAILED(slot->list->Reset(slot->allocator, nullptr))) return false;
      submission::OnCommandListReset(slot->list);
      submission::SetRecordingOwner(slot->list, submission::RecordingOwner::kOrdinaryPresent);
      recording_started = true;
      recording_closed = false;
    }
    const bool prepared = PrepareNrModels(slot->list, handle, &block, target, &preparation);
    if (preparation.state == NrModelPreparationState::PENDING) return pending_preparation();
    if (!prepared || preparation.state != NrModelPreparationState::READY) return false;
    std::ostringstream message;
    message << "ordinary Present preparation completed before color: output=" << target.adaptive_output.swapchain
            << ", generation=" << target.adaptive_output.generation << ", fence=" << present_ring.fence
            << ", value=" << value << ", wait_ms=" << (SteadyNowNs() - waiting_started_ns) / 1e6;
    Log(reshade::log::level::info, message.str());
  }
  target.control_mask_depth_proof = nullptr;
  bool depth_rule_requested = false;
  if (!base_frame && identified_frame && target.depth_matches_color.value_or(false)
      && control_mask_enabled.load(std::memory_order_relaxed)) {
    const auto group = RequestedStagePlan().At(stage_plan::Stage::PRESENT);
    for (uint32_t pass = group.begin; pass < group.begin + group.count; ++pass) {
      depth_rule_requested |= ResolveControlMaskParameters(pass).mode == kControlMaskDepthFar;
    }
  }
  if (depth_rule_requested) {
    // The caller has already waited for this slot's previous submission. Its
    // upload data is immutable from Execute until that same fence completes.
    if (slot->control_mask_depth_proof == nullptr) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
          .Width = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT, .Height = 1, .DepthOrArraySize = 1,
          .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      const D3D12_RANGE no_read{0, 0};
      void* value = nullptr;
      if (SUCCEEDED(present_ring.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
              D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&slot->control_mask_depth_proof)))
          && SUCCEEDED(slot->control_mask_depth_proof->Map(0, &no_read, &value))) {
        slot->control_mask_depth_proof_value = static_cast<uint32_t*>(value);
      } else {
        ReleaseCom(slot->control_mask_depth_proof);
      }
    }
    if (slot->control_mask_depth_proof_value != nullptr) {
      const uint32_t unproven = 0;
      std::memcpy(slot->control_mask_depth_proof_value, &unproven, sizeof(unproven));
      target.control_mask_depth_proof = slot->control_mask_depth_proof;
    }
  }
  slot->temporal.reset();
  slot->temporal_guide_read.reset();
  if (ordered_read != nullptr) slot->temporal_guide_read = guides->dx12_guide_read;
  slot->temporal_output = {};
  using temporal_backend::DepthPolicy;
  target.temporal_native_motion = guides != nullptr && guides->motion != nullptr;
  target.temporal_native_depth = guides != nullptr && guides->depth != nullptr;
  const bool estimation = TemporalGuideEstimationEnabled();
  const bool estimate_nr = estimation && target.guide_mode == kPresentGuidesOptional;
  const bool shared_policy_source = target.temporal_source_generation != 0
      && target.temporal_source_sequence != 0 && target.temporal_media_ticket.sample == 0;
  const std::optional<DepthPolicy> depth_policy = (shared_policy_source
      ? std::optional{RequestedTemporalDepthPolicy()} : std::nullopt);
  const bool needs_motion = estimate_nr && (!target.temporal_native_motion
      || (shared_policy_source && !target.temporal_native_current));
  const bool needs_depth = (estimate_nr && (!target.temporal_native_depth
      || (shared_policy_source && !target.temporal_native_current)))
      || (estimation && target.guide_mode == kPresentGuidesRequired && target.temporal_native_motion
          && target.temporal_native_current && !target.temporal_native_depth);
  const uint64_t source_generation = (target.temporal_source_generation != 0
      ? target.temporal_source_generation : stream.application_output.generation);
  const uint64_t source_sequence = (target.temporal_source_sequence != 0
      ? target.temporal_source_sequence : stream.application_sequence);
  const auto amd_settings = RequestedAmdAnalysisSettings();
  const auto& shared_source = stream.standalone_guides;
  const auto guide_configuration = DeriveFeatureState(&block);
  const auto& early_source = stream.standalone_source;
  const bool dlaa_source_matches = target.ordinary_attempt && stream.dlaa.owner_attempt == target.ordinary_attempt.serial;
  const bool early_source_matches = early_source.complete_scene && early_source.application_color == backbuffer_identity
      && early_source.source_epoch == source_generation && early_source.source_sequence == source_sequence
      && stream.application_output == target.adaptive_output;
  const bool legacy_shared = !shared_source.depth_policy.has_value()
      && EffectiveNativeDlaaEnabled()
      && shared_source.guides.width == guide_configuration.input_width
      && shared_source.guides.height == guide_configuration.input_height
      && (guides == nullptr || (guides->motion == nullptr && guides->depth == nullptr));
  const bool native_only = !estimation && shared_policy_source && target.temporal_fg_consumer
      && target.temporal_native_current && target.temporal_native_motion && target.temporal_native_depth;
  const bool converted = target.temporal_fg_consumer && target.guide_mode != kPresentGuidesNever
      && early_source_matches && stream.native_input.Matches(stream.temporal_frontend, source_generation, source_sequence)
      && shared_source.HasNativePair(source_generation, source_sequence);
  const bool produce_guides = converted || native_only
      || (estimation && (needs_motion || needs_depth || target.temporal_fg_consumer));
  const bool shared_guides = produce_guides && (converted || legacy_shared || (shared_source.depth_policy.has_value()
          && (early_source_matches || dlaa_source_matches)))
      && (converted || !native_only || (guides != nullptr && shared_source.native_pair_capture != 0
          && shared_source.native_pair_capture == guides->serial))
      && !mixed
      && target.domain == present_restore_scope::Domain::FINAL_PRESENT
      && stream.standalone_submission.queue.Get() == native_queue
      && shared_source.context != nullptr && shared_source.HasGuides(source_generation, source_sequence);
  std::shared_ptr<const StreamlineCameraFrame> explicit_camera;
  bool temporal_native_depth = target.temporal_native_depth;
  auto used_motion_source = temporal_backend::MotionSourceDx12::UNAVAILABLE;
  temporal_backend::AmdAnalysisUse amd_analysis;
  const temporal_backend::client::Delivery* guide_delivery = (shared_guides ? &shared_source : nullptr);
  bool captured_sr_pair = false;
  std::optional<DepthPolicy> recorded_depth_policy;
  if (converted && !shared_guides) return false;
  if (!shared_guides && produce_guides
      && !mixed && target.domain == present_restore_scope::Domain::FINAL_PRESENT
      && stream.fg_multiplier == 1 && stream.application_output == target.adaptive_output
      && source_sequence != 0 && backbuffer != nullptr
      && !stream.temporal_source_pending
      && (stream.temporal_source_new || !temporal_guides::Known(stream.temporal_source.pair.current))) {
    const auto source = backbuffer->GetDesc();
    const auto color_space = (target.hdr_color_space == reshade::api::color_space::hdr10_pq
        ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : target.hdr_color_space == reshade::api::color_space::scrgb
        ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    auto* estimator_commands = slot->list;
    renodx::utils::directx::NativeFromReShadeProxy(&estimator_commands);
    temporal_backend::FrameDx12 source_frame{.commands = estimator_commands, .color = backbuffer,
        .color_state = target.output_state, .color_space = color_space,
        .source_generation = source_generation, .source_sequence = source_sequence,
        .slot = static_cast<uint32_t>(slot - present_ring.slots),
        .reset = target.temporal_reset,
        .visible_x = target.temporal_visible.x, .visible_y = target.temporal_visible.y,
        .visible_width = target.temporal_visible.width, .visible_height = target.temporal_visible.height};
    const bool native_guides_match = guides != nullptr && (shared_policy_source ? target.temporal_native_current
        : (!target.temporal_xefg_camera || guides == SelectStandaloneNativeGuides(stream, backbuffer, native_queue, false)))
        && (!guides->dx12_guide_read_required
            || guides == SelectStandaloneNativeGuides(stream, backbuffer, native_queue, false));
    temporal_native_depth = native_guides_match && target.temporal_native_depth;
    if (native_guides_match) {
      slot->temporal_guide_read = guides->dx12_guide_read;
    }
    if (native_guides_match) {
      const auto& native_contract = guides->contract;
      auto* motion_guide = (slot->temporal_guide_read ? slot->temporal_guide_read->motion.Get() : guides->motion);
      auto* depth_guide = (slot->temporal_guide_read ? slot->temporal_guide_read->depth.Get() : guides->depth);
      temporal_native_depth = depth_guide != nullptr && target.temporal_native_depth;
      captured_sr_pair = target.temporal_fg_consumer && guides->dx12_full_sr_output
          && motion_guide != nullptr && temporal_native_depth && native_contract.has_jitter
          && native_contract.input_width != 0 && native_contract.input_height != 0;
      if (motion_guide != nullptr) {
        const auto extent = motion_guide->GetDesc();
        const bool low_resolution = (native_contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) != 0;
        const float view_width = static_cast<float>(low_resolution ? native_contract.input_width : source.Width);
        const float view_height = static_cast<float>(low_resolution ? native_contract.input_height : source.Height);
        source_frame.native_motion = motion_guide;
        source_frame.motion_view_scale_x = view_width / static_cast<float>(extent.Width);
        source_frame.motion_view_scale_y = view_height / static_cast<float>(extent.Height);
        source_frame.motion_view_offset_x = static_cast<float>(native_contract.motion_x) / extent.Width;
        source_frame.motion_view_offset_y = static_cast<float>(native_contract.motion_y) / extent.Height;
        source_frame.motion_to_uv_x = native_contract.motion_scale_x / view_width;
        source_frame.motion_to_uv_y = native_contract.motion_scale_y / view_height;
        source_frame.motion_includes_jitter =
            (native_contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0;
        source_frame.native_jitter_known = native_contract.has_jitter
            && native_contract.input_width != 0 && native_contract.input_height != 0;
        if (source_frame.native_jitter_known) {
          source_frame.native_jitter_u = native_contract.jitter_x / native_contract.input_width;
          source_frame.native_jitter_v = native_contract.jitter_y / native_contract.input_height;
        }
      }
      if (depth_guide != nullptr) {
        const auto extent = depth_guide->GetDesc();
        source_frame.native_depth = depth_guide;
        source_frame.native_depth_inverted =
            (native_contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
        source_frame.depth_view_scale_x = static_cast<float>(native_contract.input_width) / extent.Width;
        source_frame.depth_view_scale_y = static_cast<float>(native_contract.input_height) / extent.Height;
        source_frame.depth_view_offset_x = static_cast<float>(native_contract.depth_x) / extent.Width;
        source_frame.depth_view_offset_y = static_cast<float>(native_contract.depth_y) / extent.Height;
      }
      if (target.temporal_xefg_camera && guides->streamline_camera) {
        explicit_camera = StandaloneStreamlineCamera(stream, guides, backbuffer);
        if (explicit_camera) {
          source_frame.native_jitter_u = explicit_camera->constants->jitter_x / native_contract.input_width;
          source_frame.native_jitter_v = explicit_camera->constants->jitter_y / native_contract.input_height;
          source_frame.reset |= explicit_camera->constants->reset;
        }
      }
    }
    source_frame.want_estimated_depth = needs_depth || target.temporal_fg_consumer;
    const auto nvof = RequestedTemporalNvof();
    const auto owner = ordinary_present_attempts.find(reinterpret_cast<const void*>(target.ordinary_attempt.owner));
    const bool ordered_source = !base_frame && queue != nullptr && target.ordinary_attempt
        && owner != ordinary_present_attempts.end() && owner->second.attempt == target.ordinary_attempt
        && owner->second.pre_effects_full_color && owner->second.backbuffer == backbuffer_identity
        && owner->second.queue == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(native_queue));
    if (depth_policy.has_value() && ordered_source) {
      // Finish the source writer's turn before queuing model work. The
      // NR list is still private and contains no Evaluate at this point.
      queue->flush_immediate_command_list();
      source_flushed = true;
      temporal_backend::client::GuideSubmission::ReadPoint read_point;
      const InjectedCommandScope injected;
      if (EnqueueWarmPresentQueueWaits(native_queue, handoff_waits) && EnqueueWarmPresentQueueWaits(native_queue, waits)
          && stream.temporal_nr_submission.Submit(native_queue, source_frame,
              {.data = __temporal_guides.data(), .size = __temporal_guides.size()}, &stream.temporal_nr_guides,
              nullptr, 0, nullptr, nvof, target.temporal_xefg_camera ? &kStandaloneCameraShader : nullptr,
              nullptr, amd_settings, &kStandaloneSdkDepthShader, &read_point, false, false, depth_policy,
              false, false, native_only)) {
        guide_delivery = &stream.temporal_nr_guides;
        if (target.temporal_delivery != nullptr) *target.temporal_delivery = *guide_delivery;
      }
      if (native_guides_match && read_point) {
        guides->standalone_readers.emplace_back(std::move(read_point.fence), read_point.value);
      }
    } else if (estimation) {
      // The SDK and its asynchronous worker use the native device. ReShade's
      // application face remains the authority for the existing NR runtime.
      const auto analysis_source = temporal_backend::AnalysisSourceExtent(
          static_cast<uint32_t>(source.Width), source.Height, target.temporal_visible.x, target.temporal_visible.y,
          target.temporal_visible.width, target.temporal_visible.height);
      auto* estimator_device = present_ring.device;
      renodx::utils::directx::NativeFromReShadeProxy(&estimator_device);
      if (stream.temporal == nullptr || stream.temporal->device != estimator_device
          || stream.temporal->width != source.Width || stream.temporal->height != source.Height
          || stream.temporal->format != source.Format
          || stream.temporal->requested_analysis != temporal_backend::AmdAnalysisExtent(
              static_cast<uint32_t>(source.Width), source.Height, amd_settings, analysis_source)
          || stream.temporal->depth_width != guide_configuration.input_width
          || stream.temporal->depth_height != guide_configuration.input_height
          || !stream.temporal->estimates_depth) {
        stream.temporal = std::make_shared<temporal_backend::client::Dx12Context>(estimator_device,
            static_cast<uint32_t>(source.Width), source.Height, source.Format,
            temporal_backend::Shader{.data = __temporal_guides.data(), .size = __temporal_guides.size()},
            guide_configuration.input_width, guide_configuration.input_height, true, true, false, amd_settings, analysis_source);
      }
      slot->temporal = stream.temporal;
      if (slot->temporal->native != nullptr) {
        if (nvof) {
          using temporal_backend::Result;
          if (source_frame.native_motion != nullptr
              && (!source_frame.motion_includes_jitter || source_frame.native_jitter_known)) {
            nvof_outcome = {.result = Result::UNSUPPORTED, .reason = "native_motion_preferred"};
          } else if (ordered_source) {
            // The ordinary application source has already been observed at the
            // pre-effects cut. Submit the host's preceding source commands once
            // before the independent OF engine can read this same color.
            queue->flush_immediate_command_list();
            source_flushed = true;
            staged_motion_source = source_frame;
            nvof_outcome = slot->temporal->StageNvof(source_frame, native_queue, nvof, nullptr, 0, &nvof_settings);
          } else {
            nvof_outcome = {.result = Result::UNSUPPORTED, .reason = "nvof_unverified_source"};
          }
        }
        if (target.temporal_xefg_camera) {
          slot->temporal->EnableCamera(kStandaloneCameraShader, &kStandaloneSdkDepthShader);
        }
        temporal_backend::AmdFlowReceiptDx12 amd_flow;
        const auto estimated = slot->temporal->Record(
            source_frame, &slot->temporal_output, nullptr, &used_motion_source, amd_settings.refinement, &amd_flow,
            nullptr, depth_policy);
        amd_analysis = temporal_backend::ObserveAmdAnalysis(
            slot->temporal->analysis, {.width = slot->temporal->width, .height = slot->temporal->height},
            source_frame, used_motion_source, slot->temporal_output, amd_flow);
        if (estimated == temporal_backend::Result::READY || estimated == temporal_backend::Result::WARMING) {
          if (slot->temporal->module->record_shared_guides != nullptr) recorded_depth_policy = depth_policy;
        } else {
          stream.temporal.reset();
        }
      }
    }
  }
  if (guide_delivery != nullptr) {
    slot->temporal = guide_delivery->context;
    slot->temporal_output = guide_delivery->guides;
    nvof_outcome = guide_delivery->nvof;
    nvof_settings = guide_delivery->nvof_settings;
    used_motion_source = guide_delivery->motion_source;
    amd_analysis = guide_delivery->amd_analysis;
    recorded_depth_policy = guide_delivery->depth_policy;
  }
  const bool bound_motion = (converted || needs_motion) && slot->temporal_output.motion_ready
      && slot->temporal_output.motion != nullptr;
  const bool bound_depth = (converted || needs_depth) && slot->temporal_output.depth_ready
      && slot->temporal_output.depth != nullptr
      && (converted || !(guide_delivery != nullptr ? guide_delivery->native_depth : temporal_native_depth))
      && (guide_delivery == nullptr || WaitForTemporalPresentDepth(native_queue, *guide_delivery));
  if (bound_motion) {
    motion = slot->temporal_output.motion;
    block.Set(NVSDK_NGX_Parameter_MotionVectors, motion);
  }
  if (bound_depth) {
    depth = slot->temporal_output.depth;
    block.Set(NVSDK_NGX_Parameter_Depth, depth);
  }
  const bool bound_plane = recorded_depth_policy == DepthPolicy::FIXED_PLANE
      || (guide_delivery != nullptr
          ? guide_delivery->depth_binding == temporal_backend::client::DepthBindingDx12::FALLBACK_PLANE
          : recorded_depth_policy == DepthPolicy::EVERY_FRAME);
  BindTemporalPresentGuides(&target, slot->temporal_output, bound_motion, bound_depth, bound_plane);
  const std::array temporal_models{stream.Handle(), stream.Handle(true)};
  ObserveTemporalGuideSources(temporal_models, &stream.temporal_guide_sources,
      static_cast<uint8_t>((!bound_motion && guides != nullptr && guides->motion != nullptr ? 1u : 0u)
          | (!bound_depth && guides != nullptr && guides->depth != nullptr ? 2u : 0u)
          | (bound_motion ? 4u : 0u) | (bound_depth ? 8u : 0u)
          | (bound_depth && recorded_depth_policy ? (static_cast<uint8_t>(*recorded_depth_policy) + 1u) << 4 : 0u)));
  const auto& source_frame = stream.standalone_source;
  const auto& installed = stream.temporal_fg_ui;
  const auto order = ordinary_present_attempts.find(reinterpret_cast<const void*>(target.ordinary_attempt.owner));
  auto* edit = &slot->private_edit;
  const bool native_layers = converted && shared_guides && stream.native_input.hudless.texture
      && !target.source_color;
  const bool private_color = stream.private_edit_armed && host_color_turn && !mixed && !base_frame && shared_guides && bound_motion && bound_depth
      && installed.dlss && installed.dlss->model == 1
      && target.domain == present_restore_scope::Domain::FINAL_PRESENT && target.temporal_xefg_camera
      && target.ordinary_attempt && order != ordinary_present_attempts.end()
      && order->second.attempt == target.ordinary_attempt && order->second.pre_effects_full_color
      && order->second.queue == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(native_queue))
      && early_source_matches && !native_layers && !target.source_color && !target.adaptive_frame
      && !target.control_mask_depth_proof && !screenshot::HasPending()
      && target.swapchain_format == temporal_dxgi::PresentationFormat(target.swapchain_format)
      && target.output_state == D3D12_RESOURCE_STATE_PRESENT && source_frame.application_attempt != 0
      && source_frame.buffer_generation != 0 && stream.private_edit == nullptr
      && present_ring.unfenced_editor == 0 && edit->Reusable(present_ring.editor_fence.Get());
  if (private_color && !present_ring.editor) {
    const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE};
    if (FAILED(present_ring.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&present_ring.editor)))
        || FAILED(present_ring.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&present_ring.editor_fence)))) {
      present_ring.editor.Reset();
      present_ring.editor_fence.Reset();
    }
  }
  if (!private_color || !present_ring.editor || !edit->ReserveImages(present_ring.device, backbuffer, motion, depth,
                                                                    target.temporal_confidence)) {
    edit = nullptr;
  }
  if (edit != nullptr && edit->allocator == nullptr
      && FAILED(present_ring.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&edit->allocator)))) {
    edit = nullptr;
  }
  if (edit != nullptr) {
    edit->unpublished_destination.Reset();
    bool open = SUCCEEDED(edit->allocator->Reset());
    if (open) {
      if (edit->commands != nullptr) {
        open = SUCCEEDED(edit->commands->Reset(edit->allocator.Get(), nullptr));
      } else {
        open = SUCCEEDED(present_ring.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE,
            edit->allocator.Get(), nullptr, IID_PPV_ARGS(&edit->commands)));
        if (open) {
          temporal_backend::MarkCameraNeutralCommandsDx12(edit->commands.Get());
        }
      }
    }
    if (!open) edit = nullptr;
  }
  // Direct reuses the same NGX history only after the last private editor.
  if (edit == nullptr && !order_previous_editor()) return false;
  auto* const edit_list = (edit != nullptr ? edit->commands.Get() : slot->list);
  bool edited_list_closed = false;
  const auto close_edit = [&](int*) {
    if (edit != nullptr) {
      if (!edited_list_closed) {
        edit_list->Close();
      }
      submission::DiscardOwnedRecording(edit_list, submission::RecordingOwner::kOrdinaryPresent);
    }
  };
  int edit_key = 0;
  const std::unique_ptr<int, decltype(close_edit)> edit_cleanup(&edit_key, close_edit);
  if (edit != nullptr) {
    submission::OnCommandListReset(edit_list);
    submission::SetRecordingOwner(edit_list, submission::RecordingOwner::kOrdinaryPresent);
    const auto seal = [&](ID3D12Resource* original, ID3D12Resource* owned, D3D12_RESOURCE_STATES source_state,
                          D3D12_RESOURCE_STATES read_state) {
      Transition(slot->list, original, source_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      Transition(slot->list, owned, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      slot->list->CopyResource(owned, original);
      Transition(slot->list, owned, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      Transition(slot->list, original, D3D12_RESOURCE_STATE_COPY_SOURCE, source_state);
      Transition(edit_list, owned, D3D12_RESOURCE_STATE_COMMON, read_state);
    };
    const auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    seal(backbuffer, edit->color.Get(), target.output_state, D3D12_RESOURCE_STATE_COMMON);
    submission::TrackUse(slot->list, backbuffer);
    seal(motion, edit->motion.Get(), read, read);
    seal(depth, edit->depth.Get(), read, read);
    if (target.temporal_confidence != nullptr) {
      seal(target.temporal_confidence, edit->confidence.Get(), read, read);
    }
  }
  // Our own list has no host state for the restore-target gate to wait on.
  gate_ever_opened.store(true, std::memory_order_relaxed);
  bool touched = false;
  PresentNrColorWrite written_color;
  const auto game_resets_before = history_reset_counts[static_cast<size_t>(HistoryResetSource::kGameReset)].load();
#if defined(NR_NEXUS_DEV_CONTROL)
  present_handoff_capture::Capture handoff_capture;
  const auto& handoff_stats = stage_telemetry[static_cast<size_t>(stage_plan::Stage::PRESENT)];
  const uint64_t handoff_evaluates = handoff_stats.evaluates;
  const uint64_t handoff_resets = handoff_stats.resets;
  handoff_capture.Begin(slot->list, backbuffer, 0, target.output_state,
      {.producer = present_handoff_capture::Producer::ORDINARY, .output = target.adaptive_output.swapchain,
       .context = write_access.context, .epoch = write_access.epoch,
       .real_guides = guides != nullptr, .source_confirmed = identified_frame,
       .output_generation = target.adaptive_output.generation,
       .call = write_access.call, .source_sequence = target.base_frame.sequence});
#endif
  {
    const EvaluateChainScope chain_scope;
    const int64_t started_ns = SteadyNowNs();
    const auto previous_capture_serial = screenshot::PendingModelCaptureSerial(slot->list);
    // From here ProcessInline names the terminal.
    terminal_named = true;
    if (target.warm_neutral_guides) {
      RecordWarmPresentNeutralGuides(&stream.warm_neutral_guides, slot->list);
    }
    auto recording_target = target;
    using MotionSource = temporal_backend::MotionSourceDx12;
    recording_target.nr_motion_source = MotionSource::UNAVAILABLE;  // The default is the neutral guide.
    if (motion != nullptr && guides != nullptr && motion == (ordered_read ? ordered_read->motion.Get() : guides->motion)) {
      recording_target.nr_motion_source = MotionSource::NATIVE;
      recording_target.look_native_motion = identified_frame && !target.warm_neutral_guides;
      if (recording_target.look_native_motion || target.temporal_native_current) {
        recording_target.look_native_jitter_uv = LookJitter(guides->contract);
        recording_target.look_native_jitter_unknown = !recording_target.look_native_jitter_uv;
      }
    } else if (motion != nullptr && slot->temporal_output.motion_ready && motion == slot->temporal_output.motion) {
      recording_target.nr_motion_source = (used_motion_source != MotionSource::UNAVAILABLE
          ? std::optional{used_motion_source} : std::nullopt);
    }
    if (target.temporal_delivery != nullptr || (target.ordinary_attempt && !mixed
        && target.domain == present_restore_scope::Domain::FINAL_PRESENT)) {
      recording_target.nr_color_write = &written_color;
    }
    if (converted && shared_guides && stream.temporal_frontend == standalone_xefg_frontend.load(std::memory_order_acquire)
        && stream.native_input.hudless.texture && !recording_target.source_color) {
      recording_target.native_layers = &stream.native_input;
    }
    if (bound_motion || bound_depth) recording_target.spatial_frame = {};
    if (edit != nullptr) {
      recording_target.output_state = D3D12_RESOURCE_STATE_COMMON;
      recording_target.capture_display = false;
      if (recording_target.look_bound_motion == motion) {
        recording_target.look_bound_motion = edit->motion.Get();
      }
      if (recording_target.control_mask_present_estimated_depth == depth) {
        recording_target.control_mask_present_estimated_depth = edit->depth.Get();
      }
      if (recording_target.temporal_confidence != nullptr) {
        recording_target.temporal_confidence = edit->confidence.Get();
      }
      block.Set(NVSDK_NGX_Parameter_Color, edit->color.Get());
      block.Set(NVSDK_NGX_Parameter_Output, edit->color.Get());
      block.Set(NVSDK_NGX_Parameter_MotionVectors, edit->motion.Get());
      block.Set(NVSDK_NGX_Parameter_Depth, edit->depth.Get());
    }
    const bool accepted = ProcessInline(edit_list, handle, &block, &touched, &recording_target, &recording);
    if (edit != nullptr) {
      block.Set(NVSDK_NGX_Parameter_Color, backbuffer);
      block.Set(NVSDK_NGX_Parameter_Output, backbuffer);
      block.Set(NVSDK_NGX_Parameter_MotionVectors, motion);
      block.Set(NVSDK_NGX_Parameter_Depth, depth);
      const auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      Transition(edit_list, edit->motion.Get(), read, D3D12_RESOURCE_STATE_COMMON);
      Transition(edit_list, edit->depth.Get(), read, D3D12_RESOURCE_STATE_COMMON);
      if (target.temporal_confidence != nullptr) {
        Transition(edit_list, edit->confidence.Get(), read, D3D12_RESOURCE_STATE_COMMON);
      }
      submission::TrackUse(edit_list, edit->color.Get());
      submission::TrackUse(edit_list, edit->motion.Get());
      submission::TrackUse(edit_list, edit->depth.Get());
      edited_list_closed = SUCCEEDED(edit_list->Close());
      if (!edited_list_closed) return false;
    }
    if (!mixed && !base_frame && !identified_frame && recording.output_ready) {
      PublishPresentRestoreOwner(target.domain, target.restore_decision.reason, target.restore_contract_compatible,
          target.service_serial, target.restore_config_epoch, "nr_recorded");
    }
    if (base_frame && !accepted) {
      recording_closed = SUCCEEDED(slot->list->Close());
      return false;
    }
    const auto capture_serial = screenshot::PendingModelCaptureSerial(slot->list);
    if (capture_serial != 0 && capture_serial != previous_capture_serial) {
      // This is addon-owned recording under runtime_mutex, like the model
      // recording above. The native observers must not reenter that lock.
      const InjectedCommandScope injected;
      const auto capture_guide = [&](const char* name, ID3D12Resource* resource) {
        const auto desc = resource->GetDesc();
        if (!screenshot::PrepareDiagnosticPlane(present_ring.device, name, resource,
                static_cast<uint32_t>(desc.Width), desc.Height, std::nullopt, true, capture_serial)) return;
        Transition(slot->list, resource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                   D3D12_RESOURCE_STATE_COPY_SOURCE, 0u);
        screenshot::RecordDiagnosticPlaneCopy(slot->list, name, resource, capture_serial);
        Transition(slot->list, resource, D3D12_RESOURCE_STATE_COPY_SOURCE,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0u);
      };
      capture_guide("guide_depth", depth);
      capture_guide("guide_motion", motion);
      std::scoped_lock capture_lock(screenshot::internal::state_mutex);
      if (screenshot::internal::pending && screenshot::internal::pending->serial == capture_serial) {
        screenshot::internal::pending->meta += "guide_source=final_capture\nguide_real="
            + std::to_string(guides != nullptr) + "\nguide_serial=" + std::to_string(target.guide_serial) + "\n";
      }
    }
    RecordInjectionCpu(started_ns);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  handoff_capture.RecordFinal(target.output_state,
      {.source = target.base_frame.source, .reset = handoff_stats.resets != handoff_resets,
       .model_calls = static_cast<uint32_t>(handoff_stats.evaluates - handoff_evaluates),
       .reset_epoch = history_reset_epoch.load(std::memory_order_relaxed),
       .source_generation = target.diagnostic_source_generation,
       .output_ready = recording.output_ready, .group_complete = recording.group_complete,
       .delivery_recorded = recording.output_ready});
#endif
  submission::TrackUse(slot->list, motion);
  submission::TrackUse(slot->list, depth);
  if (recording.output_ready && edit == nullptr) {
    submission::TrackUse(slot->list, backbuffer, submission::UseKind::kOutputColor,
        {.resource = renodx::utils::directx::NativeIdentity(backbuffer), .subresource = 0,
         .version = target.base_frame.sequence});
  }
  const bool closed = SUCCEEDED(slot->list->Close());
  recording_closed = closed;
  if (!touched) return false;
  if (!closed) {
    LogPresent(reshade::log::level::error,
               "a present command list could not be closed; this frame keeps"
               " the game's image");
    return false;
  }
  if (base_frame && recording.model_invoked && !recording.output_ready) return false;
  std::unique_lock<std::shared_mutex> present_order;
  bool frame_ordered = false;
  const bool observed_application_source = !base_frame && target.temporal_source_generation != 0
      && target.temporal_source_sequence != 0 && static_cast<bool>(target.ordinary_attempt)
      && stream.application_output == target.adaptive_output;
  if (observed_application_source) {
    const auto owner = ordinary_present_attempts.find(reinterpret_cast<const void*>(target.ordinary_attempt.owner));
    frame_ordered = owner != ordinary_present_attempts.end() && owner->second.attempt == target.ordinary_attempt
        && owner->second.pre_effects_full_color && owner->second.queue ==
            reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(native_queue));
  }
  if (base_frame || (identified_frame && !observed_application_source)) {
    if (base_order != nullptr && guides != nullptr) {
      present_order = std::unique_lock(base_order->submit_mutex, std::try_to_lock);
      frame_ordered = present_order && base_order->entered.load() == guides->base_frame.queue_entry;
    }
    if (base_frame && !frame_ordered) {
      stream.base_frame_clock.complete = false;
      stream.base_history_unbound = true;
      ++edit_reuse_fallbacks;
      CountNrDecline(NrDeclineReason::kPresentBaseUnproven);
      PublishPresentBaseRejection(&stream, guides->base_frame.backbuffer, target.hdr_color_space);
      return false;
    }
  }
  // After the capture's copies: only this queue's own tokens are left here,
  // the others were proven complete above.
  for (const auto& [fence, value] : waits) {
    native_queue->Wait(fence.fence, value);
    present_guide_waits.fetch_add(1, std::memory_order_relaxed);
  }
  // Add-on work recorded earlier through ReShade's immediate list keeps its
  // place ahead of NR.
  if (!source_flushed && queue != nullptr && !base_frame && (!identified_frame || observed_application_source)) {
    queue->flush_immediate_command_list();
  }
  ID3D12CommandList* list = slot->list;
  renodx::utils::directx::NativeFromReShadeProxy(&list);
  const uint32_t depth_current = (frame_ordered ? 1u : 0u);
  if (target.control_mask_depth_proof != nullptr) {
    std::memcpy(slot->control_mask_depth_proof_value, &depth_current, sizeof(depth_current));
  }
  if (!output_write_ordered(submission::RecordingIdentity(slot->list))) return false;
  // One normal color publication per actual owner attempt, also before an
  // SDK proxy has supplied its own call ID.
  if (target.ordinary_attempt) {
    const auto owner = ordinary_present_attempts.find(reinterpret_cast<const void*>(target.ordinary_attempt.owner));
    if (owner == ordinary_present_attempts.end() || owner->second.attempt != target.ordinary_attempt
        || owner->second.backbuffer != write_access.backbuffer
        || owner->second.receipt.executed || (off_attempt && !owner->second.off_recording)) return false;
  }
  submission::QueueOrderProof color_order;
  bool handoff_wait_failed = false;
  const auto execute_color = [&] {
    if (!EnqueueWarmPresentQueueWaits(native_queue, handoff_waits)) {
      handoff_wait_failed = true;
      return false;
    }
    // Our own Execute joins the existing tracker without reopening the
    // application's handoff or being counted as a later game submission.
    if (present_order.owns_lock() && base_order != nullptr && base_order->queue == native_queue) {
      color_order = {.domain = base_order->domain_id, .entry = base_order->entered.load(), .owned_after = true};
    }
    execute_owned(list);
    return true;
  };
  const bool write_permitted = (!stock_off || stock_host_turn == fg::xefg::StockOffSourceTurn(
      write_access, reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(native_queue))))
      && fg::xefg::WithOrdinaryPresentCommit(
          write_access, execute_color, stock_off || static_cast<bool>(off_attempt), off_attempt,
          (stock_off ? stock_host_turn : 0));
  if (!write_permitted) {
    fg::xefg::ObserveOrdinaryPresentSubmission(write_access,
        {.reason = (handoff_wait_failed ? "handoff_queue_wait_failed" : "write_permission_revoked"),
         .recording = submission::RecordingIdentity(slot->list)});
    TracePresentColourBypass(handoff_wait_failed ? "handoff_wait" : "permission_revoked");
    CountNrDecline(NrDeclineReason::kPresentPreFg);
    return false;
  }
  if (present_order.owns_lock()) present_order.unlock();
  submitted = true;
  slot->value = ++present_ring.submitted;
  const bool signaled = SUCCEEDED(native_queue->Signal(present_ring.fence, slot->value));
  bool edit_signaled = false;
  if (edit != nullptr && signaled && SUCCEEDED(present_ring.editor->Wait(present_ring.fence, slot->value))) {
    const InjectedCommandScope injected;
    ID3D12CommandList* commands[]{edit_list};
    present_ring.editor->ExecuteCommandLists(1, commands);
    edit->producer_value = ++present_ring.editor_submitted;
    edit_signaled = SUCCEEDED(present_ring.editor->Signal(present_ring.editor_fence.Get(), edit->producer_value));
    if (edit_signaled) {
      stream.last_private_edit_value = edit->producer_value;
    } else {
      present_ring.unfenced_editor = edit->producer_value;
    }
    if (edit_signaled && frame_ordered && recording.output_ready && recording.group_complete) {
      edit->source = source_frame;
      edit->host_ui_absent = false;
      edit->consumer_fence = {};
      edit->consumer_value = 0;
      stream.private_edit = edit;
      if (!std::exchange(stream.private_edit_logged, true)) {
        LogPresent(reshade::log::level::info,
                   "Present NR: sealed the same application color and guides for the independent DX12 compute editor");
      }
    }
  }
  if (signaled && guide_delivery == nullptr && slot->temporal != nullptr && slot->temporal->native != nullptr
      && slot->temporal_output.source_sequence != 0) {
    const temporal_backend::SubmittedDx12 temporal_submission{.fence = present_ring.fence, .value = slot->value,
        .source_generation = slot->temporal_output.source_generation,
        .source_sequence = slot->temporal_output.source_sequence,
        .slot = static_cast<uint32_t>(slot - present_ring.slots)};
    slot->temporal->module->commit(slot->temporal->native, &temporal_submission);
  }
  if (signaled && target.temporal_delivery != nullptr) {
    auto& published = *target.temporal_delivery;
    if (guide_delivery != nullptr) published = *guide_delivery;
    if (guide_delivery == nullptr && slot->temporal != nullptr && slot->temporal_output.source_sequence != 0) {
      published = {};
      published.context = slot->temporal;
      published.guides = slot->temporal_output;
      published.native_depth = temporal_native_depth;
      published.native_depth_inverted = target.temporal_native_depth_inverted;
      published.native_depth_convention_known = temporal_native_depth;
      published.native_depth_source = (temporal_native_depth ? target.temporal_native_depth_source : 0);
      published.reset = target.temporal_reset;
      published.nvof = nvof_outcome;
      published.nvof_settings = nvof_settings;
      published.motion_source = used_motion_source;
      published.amd_analysis = amd_analysis;
      published.fence = present_ring.fence;
      published.value = slot->value;
      published.depth_policy = recorded_depth_policy;
    }
    published.edited = frame_ordered && written_color.pass_count != 0
        && (edit == nullptr || stream.private_edit == edit);
    published.nr_workload = published.edited ? written_color.workload : 0;
    if (slot->temporal != nullptr && slot->temporal_output.source_sequence != 0) {
      published.nr_used_estimated_guides = !converted && (bound_motion || bound_depth);
      if (captured_sr_pair && published.native_depth && published.HasGuides(source_generation, source_sequence)) {
        // A private readback uses a clone. Associate its actual SR input
        // only after this native pair was submitted for the current S.
        published.native_depth_source = guides->native_depth_source;
        published.StampNativePair(guides->serial, guides->native_motion_source, guides->native_depth_source,
            source_generation, source_sequence, {guides->contract.jitter_x, guides->contract.jitter_y});
      }
      if (slot->temporal_guide_read) {
        stream.standalone_dx12_guides = {.frame = {source_generation, source_sequence}, .read = slot->temporal_guide_read};
      }
      PublishStandaloneStreamlineCamera(stream, explicit_camera, published, guides, source_generation, source_sequence);
    }
  }
  const fg::xefg::OrdinarySubmissionFact submission_fact{
      .reason = (signaled ? "submitted" : "signal_failed"), .recording = submission::RecordingIdentity(slot->list),
      .queue = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(native_queue)),
      .fence = reinterpret_cast<uintptr_t>(present_ring.fence), .fence_value = slot->value,
      .completed_value = present_ring.fence->GetCompletedValue(), .signaled = signaled};
  const bool reset_observed = DeriveFeatureState(&block).frame_reset != 0 && (target.game_frame_observed
      || history_reset_counts[static_cast<size_t>(HistoryResetSource::kGameReset)].load() != game_resets_before);
  if (edit == nullptr) {
    PublishOrdinaryPresentColour(write_access, &stream, frame_ordered, backbuffer, target, recording,
                                  submission_fact, reset_observed, color_order, slot->list, handle);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  namespace trace = temporal_backend::xefg_stage_timing;
  if (target.temporal_xefg_camera && observed_application_source && trace::Enabled()) {
    const auto nr_queue = (edit != nullptr ? reinterpret_cast<uintptr_t>(present_ring.editor.Get()) : submission_fact.queue);
    auto* const nr_fence = (edit != nullptr ? present_ring.editor_fence.Get() : present_ring.fence);
    const auto nr_value = (edit != nullptr ? edit->producer_value : submission_fact.fence_value);
    TraceLoggingWrite(trace::Provider(), "StandaloneXeFGDx12NrWrite", TraceLoggingLevel(5),
        TraceLoggingUInt64(stream.temporal_frontend, "Frontend"),
        TraceLoggingUInt64(target.temporal_source_generation, "Epoch"),
        TraceLoggingUInt64(target.temporal_source_sequence, "Sequence"),
        TraceLoggingUInt64(backbuffer_identity, "ApplicationColor"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(motion), "NrMotion"),
        TraceLoggingUInt32(static_cast<uint32_t>(written_color.motion_source.value_or(
            temporal_backend::MotionSourceDx12::UNAVAILABLE)), "NrMotionSource"),
        TraceLoggingUInt64(nr_queue, "Queue"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(nr_fence), "Fence"),
        TraceLoggingUInt64(nr_value, "FenceValue"),
        TraceLoggingUInt64(nr_fence->GetCompletedValue(), "CompletedValue"),
        TraceLoggingUInt32(written_color.pass_begin, "PassBegin"),
        TraceLoggingUInt32(written_color.pass_count, "PassCount"),
        TraceLoggingUInt32(recording.model_pass_mask, "ModelPassMask"),
        TraceLoggingUInt32(recording.model_evaluate_mask, "ModelEvaluateMask"),
        TraceLoggingBool(frame_ordered, "FrameOrdered"),
        TraceLoggingBool(edit != nullptr ? edit_signaled : signaled, "Signaled"),
        TraceLoggingBool(recording.output_ready, "FinalColorRecorded"),
        TraceLoggingBool(recording.group_complete, "GroupComplete"));
  }
#endif
  if (edit == nullptr && track_warm_color && WarmPresentColorEligible(target) && signaled && recording.output_ready
      && recording.group_complete && recording.model_pass_mask == 3u && recording.model_evaluate_mask == 3u) {
    const auto footprint = backbuffer->GetDesc();
    const auto guide = DeriveFeatureState(&block);
    if (target.warm_neutral_guides) {
      WarmPresentNeutralGuidesSubmitted(&stream.warm_neutral_guides);
    }
    stream.warm_color = DescribeWarmPresentColor(stream, warm_owner, target, guide, static_cast<uint32_t>(footprint.Width),
        footprint.Height, false, guides != nullptr, true);
  }
  submission::DiscardOwnedRecording(slot->list, submission::RecordingOwner::kOrdinaryPresent);
#if defined(NR_NEXUS_DEV_CONTROL)
  handoff_capture.Submitted(native_queue, present_ring.fence, slot->value, signaled);
#endif
  if (edit == nullptr) {
    fg::xefg::ObserveOrdinaryPresentSubmission(write_access, submission_fact);
  }
  if (recording.look_delivery != nullptr) {
    recording.look_delivery->Resolve(signaled && frame_ordered && (edit == nullptr || edit_signaled)
        && recording.output_ready && recording.group_complete);
  }
  if (target.adaptive_output && signaled && (!identified_frame || frame_ordered)
      && recording.adaptive_delivery.complete && recording.output_ready && recording.group_complete) {
    ResolveAdaptiveDelivery(recording.adaptive_delivery, true);
    adaptive_delivered = true;
  }
  if (!signaled && target.adaptive_output && recording.adaptive_delivery.frame.session != nullptr) {
    ResetPresentStreamHistory(&stream, kResetRecovery);
  }
  if (target.control_mask_depth_proof != nullptr) {
    const auto capture_serial = screenshot::PendingModelCaptureSerial(slot->list);
    if (capture_serial != 0) {
      std::scoped_lock capture_lock(screenshot::internal::state_mutex);
      if (screenshot::internal::pending && screenshot::internal::pending->serial == capture_serial) {
        screenshot::internal::pending->meta += "control_mask_depth_proof_source=present_queue_entry\n"
            "control_mask_depth_proof_at_submit=" + std::to_string(depth_current) + "\n";
      }
    }
  }
  if (base_frame && !signaled) {
    stream.base_frame_clock.complete = false;
    stream.base_history_unbound = true;
  }
  if (mixed) {
    mixed_present_last_fence = FenceRef(present_ring.fence);
    mixed_present_last_value = slot->value;
  }
  if (guides != nullptr) {
    guides->read_value = slot->value;
  }
  if (base_frame) {
    const bool delivered = signaled && PresentGroupResult(std::span{&recording, 1}, 1, target.base_frame.reuse_edits).complete;
    present_frame_policy::Publish(&stream.base_frame_clock, target.base_frame, signaled && frame_ordered, delivered);
    if ((delivered || (signaled && recording.edit_monitor_delivery == EditReuseDelivery::ORIGINAL))
        && recording.edit_monitor_delivery != EditReuseDelivery::NONE && guides != nullptr) {
      const auto source = features.find(guides->source_handle);
      auto* const backbuffer = GetD3D12Resource(&block, NVSDK_NGX_Parameter_Output);
      if (source != features.end() && source->second.source_generation == target.diagnostic_source_generation
          && backbuffer != nullptr) {
        const auto desc = backbuffer->GetDesc();
        auto observed = ObserveEditReuseMonitorFrame(source->second, direct_device, stage_plan::Stage::PRESENT,
            static_cast<uint32_t>(desc.Width), desc.Height);
        observed.delivery_epoch = target.base_frame_epoch;
        observed.surface = renodx::utils::directx::NativeIdentity(backbuffer);
        observed.delivery = recording.edit_monitor_delivery;
        observed.reason = recording.edit_monitor_reason;
        observed.handed_off = observed.surface != nullptr;
        if (observed.handed_off) {
          PublishEditReuseMonitorFrame(&source->second, nullptr, std::move(observed));
        }
      }
    }
    if (!delivered) {
      ResetPresentStreamHistory(&stream);
      return false;
    }
    stream.edit_reuse_monitor.Deliver(target.base_frame_epoch, stream.base_frame_attempt);
    if (recording.edit_refreshed) ++edit_reuse_refreshes;
    if (recording.reused_edit != nullptr) {
      ObserveEditReuse(recording.reused_edit, target.swapchain_format, target.hdr_mode, recording.edit_reuse_encoding);
    }
  }
  if (edit == nullptr && signaled && recording.output_ready && recording.group_complete && !mixed
      && target.domain == present_restore_scope::Domain::FINAL_PRESENT) {
    RememberOrdinaryMonitorColor(target.ordinary_attempt, target.adaptive_output, written_color, amd_analysis);
  }
  ++stream.nr_presents;
  if (identified_frame && !base_frame) {
    const auto group_result = PresentGroupResult(std::span{&recording, 1}, 1, false);
    if (signaled && frame_ordered && group_result.complete) {
      present_frame_policy::Observe(&stream.base_frame_clock, target.base_frame);
      present_frame_policy::Publish(&stream.base_frame_clock, target.base_frame, true, true);
      stream.base_history_unbound = false;
    } else {
      stream.base_frame_clock.complete = false;
      stream.base_history_unbound = true;
    }
  } else if (!identified_frame && stream.base_frame_epoch != 0) {
    stream.base_history_unbound = true;
  }
  if (guides != nullptr) stream.consumed_serial = guides->serial;
  if ((stream.temporal_guide_sources & 12u) != 0) {
    present_guides_estimated.fetch_add(1, std::memory_order_relaxed);
  } else if (guides != nullptr) {
    present_guides_real.fetch_add(1, std::memory_order_relaxed);
  } else {
    present_guides_neutral.fetch_add(1, std::memory_order_relaxed);
  }
  if (independent_pair && !signaled) {
    // Guide read occupancy must be published even when Signal fails: the
    // list is already on the GPU. Keep its ring value/resources until a
    // later same-queue signal proves completion; never discard it here.
    ResetPresentStreamHistory(&stream, kResetRecovery);
    CountNrDecline(NrDeclineReason::kPresentBusy);
    return false;
  }
  if (mixed) {
    if (!recording.group_complete || !recording.output_ready || !signaled) {
      ResetPresentStreamHistory(&stream);
      mixed_present_status = !signaled ? "present_signal_failed" : "present_warming_or_failed";
      return false;
    }
    ++mixed_present_submitted;
    mixed_present_status = "tail_submitted_gpu_completion_pending";
  }
  return true;
}

// The observer is declared here because the native copy detours must be
// installed before the first candidate SR output is handed back to the game.
inline void ObserveMixedPresentCopy(ID3D12GraphicsCommandList* list,
    ID3D12Resource* source, ID3D12Resource* destination, bool full = true);

// The runtime and debug layer may forward through another hooked entry
// point on an internal list. Observe the application's outer command.
inline thread_local uint32_t present_command_depth = 0;
struct PresentCommandScope {
  const bool outermost = (present_command_depth++ == 0);
  ~PresentCommandScope() { --present_command_depth; }
};

inline void ObserveStandaloneSrAccess(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                                      StandaloneSrRead::Use use, uint32_t before, uint32_t after, uint32_t flags,
                                      bool completed) {
  auto& watch = standalone_sr_watch;
  if (!watch.Matches(resource) || SuppressCommandStateObservation() || sr::SourceScope::current != nullptr
      || temporal_backend::IsCameraNeutralCommandsDx12(list)) return;
  std::optional<RuntimeLock> lock;
  if (!HoldingRuntimeLock()) lock.emplace(runtime_mutex);
  if (!watch.target || watch.target->serial != watch.serial) return;
  auto& capture = *watch.target;
  if (!capture.dx12_ordered_sr_output || !capture.dx12_guide_read || !capture.dx12_guide_read->HasCurrentFrontend()
      || capture.sr_source.resource != reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(resource))
      || capture.sr_source.resource_generation != AdaptiveResourceGeneration(resource)) return;
  StandaloneSrRead read{.returned_state = capture.dx12_sr_read.returned_state, .use = use};
#if defined(NR_NEXUS_DEV_CONTROL)
  read.before = before;
  read.after = after;
  read.flags = flags;
  read.game_resource = reinterpret_cast<uintptr_t>(resource);
  if (!capture.dx12_sr_read.recording) capture.dx12_sr_read = read;
#endif
  // The adapter's own restoration of an incoming SRV state cannot qualify.
  // An unpredicated full copy is itself a game read of the observed input.
  if (!completed || (use == StandaloneSrRead::Use::COPY
      ? !PresentSourceUnpredicated(list) : before != read.returned_state)) return;
  auto recording = submission::ObserveRecording(list);
  if (!recording) return;
  submission::TrackUse(list, recording.get());
  read.recording = std::move(recording);
  read.operation = native_guide_queue::NextOperation();
  watch.pending = read;
  if (!capture.dx12_sr_read.recording || (capture.dx12_sr_read.recording->closed.load()
      && !capture.dx12_sr_read.recording->submitted.load())) capture.dx12_sr_read = std::move(read);
}

inline void ObserveStandaloneSrTransition(ID3D12GraphicsCommandList* list, const D3D12_RESOURCE_BARRIER& barrier) {
  if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) return;
  const auto& t = barrier.Transition;
  if (t.Subresource != 0 && t.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) return;
  constexpr auto kReadStates = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE;
  ObserveStandaloneSrAccess(list, t.pResource, StandaloneSrRead::Use::TRANSITION,
      t.StateBefore, t.StateAfter, barrier.Flags,
      barrier.Flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY && (t.StateAfter & kReadStates) != 0);
}

inline void ObserveStandaloneSrEnhanced(ID3D12GraphicsCommandList7* list, UINT32 count, const D3D12_BARRIER_GROUP* groups) {
  if (!groups || !standalone_sr_watch.native.load(std::memory_order_acquire)) return;
  for (UINT32 i = 0; i < count; ++i) {
    if (groups[i].Type != D3D12_BARRIER_TYPE_TEXTURE || !groups[i].pTextureBarriers) continue;
    for (UINT32 j = 0; j < groups[i].NumBarriers; ++j) {
      const auto& t = groups[i].pTextureBarriers[j];
      const auto& r = t.Subresources;
      if (r.IndexOrFirstMipLevel != 0 && r.IndexOrFirstMipLevel != UINT_MAX) continue;
      if (r.NumMipLevels && (r.FirstArraySlice || r.FirstPlane)) continue;
      const bool readable = (t.AccessAfter & (D3D12_BARRIER_ACCESS_SHADER_RESOURCE | D3D12_BARRIER_ACCESS_COPY_SOURCE)) != 0;
      ObserveStandaloneSrAccess(list, t.pResource, StandaloneSrRead::Use::ENHANCED,
          (t.AccessBefore == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : UINT_MAX),
          t.AccessAfter, t.Flags, t.SyncAfter != D3D12_BARRIER_SYNC_SPLIT && readable
              && t.Flags != D3D12_TEXTURE_BARRIER_FLAG_DISCARD);
    }
  }
}

inline void ObservePresentSourceBarriers(ID3D12GraphicsCommandList* list, UINT count,
                                         const D3D12_RESOURCE_BARRIER* barriers) {
  if (barriers == nullptr) return;
  auto* guide_states = streamline_output_context.guide_states;
  if (guide_states != nullptr && guide_states->list == list && !SuppressCommandStateObservation()) {
    for (UINT i = 0; i < count; ++i) {
      const auto& barrier = barriers[i];
      if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
        const auto& alias = barrier.Aliasing;
        if (alias.pResourceBefore == nullptr || alias.pResourceAfter == nullptr) {
          guide_states->resources = {};
        } else {
          guide_states->Record(renodx::utils::directx::NativeIdentity(alias.pResourceBefore), {});
          guide_states->Record(renodx::utils::directx::NativeIdentity(alias.pResourceAfter), {});
        }
      } else if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
        const auto& transition = barrier.Transition;
        if (transition.Subresource != 0 && transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) continue;
        const auto identity = renodx::utils::directx::NativeIdentity(transition.pResource);
        if (barrier.Flags == D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) {
          guide_states->Record(identity, {});
        } else {
          guide_states->Record(identity, transition.StateAfter);
        }
      }
    }
  }
  if (standalone_sr_watch.native.load(std::memory_order_acquire)) {
    for (UINT i = 0; i < count; ++i) ObserveStandaloneSrTransition(list, barriers[i]);
  }
  const bool observe_base = IsPresentSourceList(list) && (ObservesPresentBaseFrames() || ObservesAdaptiveSourceDelivery());
  const bool observe_copy = IsStandaloneCopyList(list);
  if (!observe_base && !observe_copy) return;
  RuntimeLock lock(runtime_mutex);
  const auto recording = submission::RecordingIdentity(list);
  for (UINT i = 0; i < count; ++i) {
    const auto& barrier = barriers[i];
    if (observe_copy) {
      for (auto& capture : present_guide_sets) {
        auto& tail = capture.native_copy_tail;
        if (tail.list != list || capture.sr_recording == nullptr
            || recording != std::pair{capture.sr_recording->list, capture.sr_recording->generation}) continue;
        const auto identity = [](ID3D12Resource* resource) {
          return reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(resource));
        };
        if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
          const auto before = identity(barrier.Aliasing.pResourceBefore);
          const auto after = identity(barrier.Aliasing.pResourceAfter);
          if (before == 0 || after == 0 || before == capture.sr_source.resource || after == capture.sr_source.resource
              || before == tail.destination || after == tail.destination
              || (tail.destination == 0 && (output_framerate::FindPresentOwner(tail.owner.device, before) == tail.owner
                                          || output_framerate::FindPresentOwner(tail.owner.device, after) == tail.owner))) {
            ClearStandaloneCopy(&capture);
          }
          continue;
        }
        if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
        const auto& transition = barrier.Transition;
        const auto resource = identity(transition.pResource);
        const bool whole = barrier.Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE
            && (transition.Subresource == 0 || transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
        if (resource == capture.sr_source.resource) {
          if (whole && !tail.source_copy && transition.StateBefore == D3D12_RESOURCE_STATE_UNORDERED_ACCESS
              && transition.StateAfter == D3D12_RESOURCE_STATE_COPY_SOURCE) {
            tail.source_copy = true;
          } else if (whole && tail.copied && !tail.source_restored && transition.StateBefore == D3D12_RESOURCE_STATE_COPY_SOURCE
                     && transition.StateAfter == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            tail.source_restored = true;
          } else {
            ClearStandaloneCopy(&capture);
          }
        } else if (resource != 0 && resource == tail.destination) {
          if (whole && tail.copied && !tail.destination_restored && transition.StateBefore == D3D12_RESOURCE_STATE_COPY_DEST
              && transition.StateAfter == D3D12_RESOURCE_STATE_PRESENT) {
            tail.destination_restored = true;
          } else {
            ClearStandaloneCopy(&capture);
          }
        } else if (resource != 0 && whole && tail.destination == 0 && transition.StateBefore == D3D12_RESOURCE_STATE_PRESENT
                   && transition.StateAfter == D3D12_RESOURCE_STATE_COPY_DEST
                   && output_framerate::FindPresentOwner(tail.owner.device, resource) == tail.owner) {
          tail.destination = resource;
        }
      }
    }
    if (!observe_base) continue;
    if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
      const auto before = renodx::utils::directx::NativeIdentity(barrier.Aliasing.pResourceBefore);
      const auto after = renodx::utils::directx::NativeIdentity(barrier.Aliasing.pResourceAfter);
      for (auto& set : present_guide_sets) {
        auto& frame = set.base_frame;
        if (frame.recording == recording && frame.source != nullptr
            && (before == nullptr || after == nullptr || before == frame.source
            || after == frame.source || before == frame.backbuffer || after == frame.backbuffer)) {
          ClearPresentSource(&set);
        }
      }
      continue;
    }
    if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
    const auto& transition = barrier.Transition;
    const auto resource = renodx::utils::directx::NativeIdentity(transition.pResource);
    const bool full = barrier.Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE
        && (transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || transition.Subresource == 0);
    for (auto& set : present_guide_sets) {
      auto& frame = set.base_frame;
      if (frame.recording != recording || resource == nullptr
          || (frame.source != resource && frame.backbuffer != resource)) continue;
      if (frame.backbuffer == resource) {
        if (full && !frame.sealed && transition.StateBefore == D3D12_RESOURCE_STATE_COPY_DEST
            && transition.StateAfter == D3D12_RESOURCE_STATE_PRESENT) {
          frame.sealed = true;
        } else {
          ClearPresentSource(&set);
        }
      } else if (frame.backbuffer == nullptr) {
        if (full && !frame.source_ready && transition.StateBefore == D3D12_RESOURCE_STATE_UNORDERED_ACCESS
            && transition.StateAfter == D3D12_RESOURCE_STATE_COPY_SOURCE) {
          frame.source_ready = true;
        } else {
          ClearPresentSource(&set);
        }
      }
    }
  }
}

inline void ObservePresentSourceWork(ID3D12GraphicsCommandList* list, bool unknown_layout) {
  if (auto* states = streamline_output_context.guide_states;
      unknown_layout && states != nullptr && states->list == list && !SuppressCommandStateObservation()) {
    states->resources = {};
  }
  const bool observe_base = IsPresentSourceList(list) && (ObservesPresentBaseFrames() || ObservesAdaptiveSourceDelivery());
  const bool observe_copy = IsStandaloneCopyList(list);
  if (!observe_base && !observe_copy) return;
  RuntimeLock lock(runtime_mutex);
  const auto recording = submission::RecordingIdentity(list);
  for (auto& set : present_guide_sets) {
    if (observe_copy && set.native_copy_tail.list == list && set.sr_recording != nullptr
        && recording == std::pair{set.sr_recording->list, set.sr_recording->generation}) {
      ClearStandaloneCopy(&set);
    }
    auto& frame = set.base_frame;
    if (observe_base && frame.source != nullptr && frame.recording == recording && (unknown_layout || !frame.source_ready)) {
      // Before the SR output leaves UAV state, an unclassified draw or
      // dispatch can write it without a transition. Afterward the sealed
      // backbuffer can only be written via a new transition or a copy.
      ClearPresentSource(&set);
    }
  }
}

#include "present_source_hooks.hpp"

// Called after the real native Close succeeds, before publishing commands_closed
// to the submission tracker. No Reset or completion wait is needed.
inline void SealStandaloneCopyGuideRead(ID3D12GraphicsCommandList* list) {
  if (!IsStandaloneCopyList(list)) return;
  std::optional<RuntimeLock> lock;
  if (!HoldingRuntimeLock()) {
    lock.emplace(runtime_mutex);
  }
  const auto recording = submission::RecordingIdentity(list);
  for (auto& capture : present_guide_sets) {
    auto& tail = capture.native_copy_tail;
    if (tail.list != list || capture.sr_recording == nullptr
        || recording != std::pair{capture.sr_recording->list, capture.sr_recording->generation}) continue;
    const auto stream = present_streams.find(reinterpret_cast<const void*>(tail.owner.swapchain));
    if (!tail.copied || !tail.source_restored || !tail.destination_restored || stream == present_streams.end()
        || stream->second.temporal_frontend != tail.frontend
        || stream->second.standalone_dx12_buffer_generation != tail.buffer_generation
        || stream->second.application_output != capture.output
        || output_framerate::MatchPresentColorOwner(capture.output, tail.destination) != tail.owner
        || capture.sr_configuration != configuration_generation.load(std::memory_order_relaxed)) {
      ClearStandaloneCopy(&capture);
      continue;
    }
    if (capture.dx12_guide_read == nullptr) {
      RegisterPresentGuideRead(&capture, list, stream->second, tail.destination);
    }
    if (capture.dx12_guide_read == nullptr) {
      ClearStandaloneCopy(&capture);
      continue;
    }
    tail.sealed = true;
    tail.list = nullptr;
    standalone_copy_lists[&capture - present_guide_sets].store(nullptr, std::memory_order_release);
  }
}

inline void ObservePresentSourceCopy(ID3D12GraphicsCommandList* list, ID3D12Resource* source,
                                     ID3D12Resource* destination, bool full, bool native_whole = false) {
  if (source == nullptr || destination == nullptr || SuppressCommandStateObservation()) return;
  const bool observe_base = ObservesPresentBaseFrames() || ObservesAdaptiveSourceDelivery();
  if (!observe_base && !EffectiveIndependentFgEnabled()) return;
  const auto input = renodx::utils::directx::NativeIdentity(source);
  const auto output = renodx::utils::directx::NativeIdentity(destination);
  if (input == nullptr || output == nullptr || input == output) return;
  if (output == renodx::utils::directx::NativeIdentity(native_tag_source::NativeBackbufferWrite::destination)) return;
  if (full) ObserveStandaloneSrAccess(list, source, StandaloneSrRead::Use::COPY, UINT_MAX, UINT_MAX, UINT_MAX, true);
  std::optional<RuntimeLock> lock;
  PresentGuideSet* copy_producer = nullptr;
  if (IsStandaloneCopyList(list)) {
    if (!HoldingRuntimeLock()) {
      lock.emplace(runtime_mutex);
    }
    const auto recording = submission::RecordingIdentity(list);
    const auto source_identity = reinterpret_cast<uintptr_t>(input);
    const auto destination_identity = reinterpret_cast<uintptr_t>(output);
    for (auto& capture : present_guide_sets) {
      auto& tail = capture.native_copy_tail;
      if (tail.list != list || capture.sr_recording == nullptr
          || recording != std::pair{capture.sr_recording->list, capture.sr_recording->generation}) continue;
      if (source_identity != capture.sr_source.resource && destination_identity != capture.sr_source.resource
          && source_identity != tail.destination && destination_identity != tail.destination) continue;
      const auto route = output_framerate::ResolveRegisteredPresentOutput(tail.owner);
      if (!native_whole || !tail.source_copy || tail.copied || source_identity != capture.sr_source.resource
          || destination_identity != tail.destination || !PresentSourceUnpredicated(list)
          || !route || output_framerate::MatchPresentColorOwner(route, destination_identity) != tail.owner
          || AdaptiveResourceGeneration(source) != capture.sr_source.resource_generation) {
        ClearStandaloneCopy(&capture);
        continue;
      }
      const auto from = source->GetDesc();
      const auto to = destination->GetDesc();
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      D3D12_FEATURE_DATA_FORMAT_INFO format{.Format = from.Format};
      if (from.Width != to.Width || from.Height != to.Height || from.Format != to.Format
          || to.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || to.MipLevels != 1 || to.DepthOrArraySize != 1
          || to.SampleDesc.Count != 1 || to.SampleDesc.Quality != from.SampleDesc.Quality
          || FAILED(destination->GetDevice(IID_PPV_ARGS(&device)))
          || renodx::utils::directx::NativeIdentity(device.Get()) != capture.device_identity
          || FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_INFO, &format, sizeof(format))) || format.PlaneCount != 1) {
        ClearStandaloneCopy(&capture);
        continue;
      }
      const auto generation = AdaptiveResourceGeneration(destination);
      if (generation == 0) {
        ClearStandaloneCopy(&capture);
        continue;
      }
      tail.destination_generation = generation;
      tail.copied = true;
      capture.output = route;
      for (const auto& write : standalone_scene_writes) {
        if (write.output == route && write.resource == destination_identity && write.resource_generation == generation
            && write.recording != capture.sr_recording) {
          capture.scene_writes.push_back(write);
        }
      }
      submission::TrackUse(list, destination, submission::UseKind::kOutputColor,
          {.resource = output, .subresource = 0, .version = capture.sr_sequence});
      copy_producer = &capture;
    }
  }
  ObserveStandaloneSceneWrite(list, destination, copy_producer, full ? source : nullptr);
  if (!observe_base) return;
  const bool watched = IsPresentSourceList(list);
  const auto output_owner = output_framerate::FindPresentOutput(0, reinterpret_cast<uintptr_t>(output));
  if (!watched && !output_owner) return;
  if (!HoldingRuntimeLock()) {
    lock.emplace(runtime_mutex);
  }
  if (output_owner) {
    const bool frontend_transfer = temporal_backend::IsFrontendTransferDx12(list);
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = temporal_backend::xefg_stage_timing;
    if (trace::Enabled()) {
      const auto identity = submission::RecordingIdentity(list);
      TraceLoggingWrite(trace::Provider(), "PresentColorCopySource", TraceLoggingLevel(5),
          TraceLoggingUInt64(identity.first, "List"), TraceLoggingUInt64(identity.second, "Recording"),
          TraceLoggingPointer(input, "Source"), TraceLoggingPointer(output, "Backbuffer"),
          TraceLoggingPointer(list, "Commands"), TraceLoggingBool(full, "Whole"),
          TraceLoggingBool(frontend_transfer, "FrontendTransfer"));
    }
#endif
    if (frontend_transfer) return;
    ObserveOrdinaryPresentProducerLocked(output, list);
  }
  if (!watched) return;
  const auto recording = submission::RecordingIdentity(list);
  PresentStream* target = nullptr;
  for (auto& [_, stream] : present_streams) {
    if (stream.base_frame_epoch == 0
        || std::ranges::find(stream.mixed_buffers, output) == stream.mixed_buffers.end()) continue;
    if (target != nullptr) {
      for (auto& set : present_guide_sets) {
        if (set.serial == 0 && set.base_frame.recording == recording && set.base_frame.source == input) {
          ClearPresentSource(&set, true);
        }
      }
      return;
    }
    target = &stream;
  }
  for (auto& set : present_guide_sets) {
    auto& frame = set.base_frame;
    if (frame.recording != recording) continue;
    if (frame.source == output || frame.backbuffer == output) {
      ClearPresentSource(&set);
      continue;
    }
    if (set.serial == 0 && target != nullptr && full && frame.source == input && frame.backbuffer != nullptr
        && frame.swapchain_epoch != target->base_frame_epoch) {
      ClearPresentSource(&set, true);
      continue;
    }
    if (target == nullptr || !full || !frame.source_ready || frame.source != input
        || frame.backbuffer != nullptr) continue;
    if (frame.source_resource_generation != 0 && AdaptiveResourceGeneration(source) != frame.source_resource_generation) {
      ClearPresentSource(&set);
      continue;
    }
    const auto from = source->GetDesc();
    const auto to = destination->GetDesc();
    if (from.Width != to.Width || from.Height != to.Height || from.Format != to.Format
        || to.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || to.MipLevels != 1
        || to.DepthOrArraySize != 1 || to.SampleDesc.Count != 1
        || (to.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) != 0) continue;
    for (auto& other : present_guide_sets) {
      if (&other != &set && other.base_frame.backbuffer == output
          && other.base_frame.swapchain_epoch == target->base_frame_epoch) {
        ClearPresentSource(&other);
      }
    }
    frame.backbuffer = output;
    frame.swapchain_epoch = target->base_frame_epoch;
    set.output = target->output;
    submission::TrackUse(list, destination, submission::UseKind::kOutputColor,
        {.resource = output, .subresource = 0, .version = frame.sequence});
  }
}

using MixedCopyResourceFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*);
using MixedCopyRegionFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, const D3D12_TEXTURE_COPY_LOCATION*,
    UINT, UINT, UINT, const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*);
inline MixedCopyResourceFn real_mixed_copy_resource = nullptr;
inline MixedCopyRegionFn real_mixed_copy_region = nullptr;
inline std::shared_mutex mixed_copy_hook_mutex;
inline bool mixed_copy_hooks_installed = false;
inline std::array<void*, 2> mixed_copy_targets{};

#if defined(NR_NEXUS_DEV_CONTROL)
inline std::atomic_bool ui_alpha_only_copy_hooks = false;
using NativePremiseBarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
using NativePremiseEnhancedFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList7*, UINT32, const D3D12_BARRIER_GROUP*);
inline NativePremiseBarrierFn real_premise_barrier = nullptr;
inline NativePremiseEnhancedFn real_premise_enhanced = nullptr;
inline std::shared_mutex premise_hook_mutex;
inline bool premise_hooks_installed = false;
inline void* premise_barrier_target = nullptr;
inline void* premise_enhanced_target = nullptr;

inline void STDMETHODCALLTYPE HookedNativePremiseBarrier(ID3D12GraphicsCommandList* list,
    UINT count, const D3D12_RESOURCE_BARRIER* barriers) {
  CallbackScope callback;
  real_premise_barrier(list, count, barriers);
  if (!callback || !NativePremiseEnabled()) return;
  GuardHook([&] {
    const auto watched = native_tag_source::ObservePremiseBarrierCall(native_tag_source::PremiseKind::LEGACY);
    if (watched == 0 || barriers == nullptr) return;
    std::optional<native_tag_source::PremiseRecording> recording;
    for (UINT index = 0; index < count; ++index) {
      const auto& barrier = barriers[index];
      auto kind = native_tag_source::PremiseKind::LEGACY;
      native_tag_source::PremiseResourceMatch matched;
      if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
        matched = native_tag_source::MatchPremiseResource(barrier.Transition.pResource);
      } else if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_UAV) {
        kind = native_tag_source::PremiseKind::UAV;
        matched = (barrier.UAV.pResource == nullptr
            ? native_tag_source::PremiseResourceMatch{.source = native_tag_source::PremiseMatchSource::GLOBAL}
            : native_tag_source::MatchPremiseResource(barrier.UAV.pResource));
      } else if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
        kind = native_tag_source::PremiseKind::ALIAS;
        if (barrier.Aliasing.pResourceBefore == nullptr || barrier.Aliasing.pResourceAfter == nullptr) {
          matched.source = native_tag_source::PremiseMatchSource::GLOBAL;
        } else {
          matched = native_tag_source::MatchPremiseResource(barrier.Aliasing.pResourceBefore);
          if (!matched) {
            matched = native_tag_source::MatchPremiseResource(barrier.Aliasing.pResourceAfter);
          }
        }
      }
      if (!matched) continue;
      if (!recording) {
        recording = native_tag_source::ReadPremiseRecording(list);
      }
      native_tag_source::ObservePremiseEvent({.kind = kind,
          .list = reinterpret_cast<uintptr_t>(list), .recording = *recording, .source = matched.raw,
          .resource_identity = matched.identity, .match = matched.source, .legacy = barrier});
    }
  });
}
inline void STDMETHODCALLTYPE HookedNativePremiseEnhanced(ID3D12GraphicsCommandList7* list,
    UINT32 count, const D3D12_BARRIER_GROUP* groups) {
  CallbackScope callback;
  real_premise_enhanced(list, count, groups);
  if (!callback || !NativePremiseEnabled()) return;
  GuardHook([&] {
    const auto watched = native_tag_source::ObservePremiseBarrierCall(native_tag_source::PremiseKind::ENHANCED);
    if (watched == 0 || groups == nullptr) return;
    std::optional<native_tag_source::PremiseRecording> recording;
    for (UINT32 group = 0; group < count; ++group) {
      if (groups[group].Type != D3D12_BARRIER_TYPE_TEXTURE) continue;
      for (UINT32 index = 0; index < groups[group].NumBarriers; ++index) {
        const auto& barrier = groups[group].pTextureBarriers[index];
        const auto matched = native_tag_source::MatchPremiseResource(barrier.pResource);
        if (!matched) continue;
        if (!recording) {
          recording = native_tag_source::ReadPremiseRecording(list);
        }
        native_tag_source::ObservePremiseEvent({.kind = native_tag_source::PremiseKind::ENHANCED,
            .list = reinterpret_cast<uintptr_t>(list), .recording = *recording, .source = matched.raw,
            .resource_identity = matched.identity, .match = matched.source, .enhanced = barrier});
      }
    }
  });
}
inline native_tag_source::PremiseHooks InstallNativePremiseBarrierHooks(ID3D12GraphicsCommandList* list) {
  if (!NativePremiseEnabled() || list == nullptr) return {};
  // Independent from the compute-hook latch: a failed detach must never
  // leave a native entry point targeting an unmapped observer module.
  if (!fg::PinRuntimeCallback()) return {};
  auto* legacy = (*reinterpret_cast<void***>(list))[kCmdSlotResourceBarrier];
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> enhanced_list;
  list->QueryInterface(IID_PPV_ARGS(&enhanced_list));
  auto* enhanced = (enhanced_list != nullptr ? (*reinterpret_cast<void***>(enhanced_list.Get()))[kCmdSlot7Barrier] : nullptr);
  std::lock_guard lock(premise_hook_mutex);
  if (!premise_hooks_installed) {
    real_premise_barrier = reinterpret_cast<NativePremiseBarrierFn>(legacy);
    real_premise_enhanced = reinterpret_cast<NativePremiseEnhancedFn>(enhanced);
    std::lock_guard transaction(renodx::utils::vtable::TransactionMutex());
    if (!renodx::utils::vtable::BeginTransaction()) return {};
    DetourUpdateThread(GetCurrentThread());
    if (DetourAttach(reinterpret_cast<PVOID*>(&real_premise_barrier), HookedNativePremiseBarrier) != NO_ERROR
        || (enhanced != nullptr && DetourAttach(reinterpret_cast<PVOID*>(&real_premise_enhanced), HookedNativePremiseEnhanced) != NO_ERROR)
        || DetourTransactionCommit() != NO_ERROR) {
      DetourTransactionAbort();
      return {};
    }
    premise_barrier_target = legacy;
    premise_enhanced_target = enhanced;
    premise_hooks_installed = true;
    native_premise_reset.store(native_tag_source::ObservePremiseReset);
    native_premise_submit.store(native_tag_source::ObservePremiseSubmit);
  }
  return {.legacy = legacy == premise_barrier_target, .list7_acquired = enhanced != nullptr,
      .enhanced = enhanced != nullptr && enhanced == premise_enhanced_target};
}
inline void UnhookNativePremiseBarriers() {
  std::lock_guard lock(premise_hook_mutex);
  if (!premise_hooks_installed) return;
  std::lock_guard transaction(renodx::utils::vtable::TransactionMutex());
  if (!renodx::utils::vtable::BeginTransaction()) return;
  DetourUpdateThread(GetCurrentThread());
  if (DetourDetach(reinterpret_cast<PVOID*>(&real_premise_barrier), HookedNativePremiseBarrier) != NO_ERROR
      || (premise_enhanced_target != nullptr && DetourDetach(reinterpret_cast<PVOID*>(&real_premise_enhanced), HookedNativePremiseEnhanced) != NO_ERROR)
      || DetourTransactionCommit() != NO_ERROR) {
    DetourTransactionAbort();
    return;
  }
  premise_hooks_installed = false;
  native_premise_reset.store(nullptr);
  native_premise_submit.store(nullptr);
  native_tag_source::ResetPremise();
}
#endif

using NativeMediaClearFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, D3D12_CPU_DESCRIPTOR_HANDLE,
                                                     const FLOAT[4], UINT, const D3D12_RECT*);
using NativeMediaBeginPassFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList4*, UINT,
                                                       const D3D12_RENDER_PASS_RENDER_TARGET_DESC*,
                                                       const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC*, D3D12_RENDER_PASS_FLAGS);
inline void* real_native_media_color_clear = nullptr;
inline void* real_native_media_begin_pass = nullptr;
inline detour_guard::Record native_media_color_clear_hook;
inline detour_guard::Record native_media_begin_pass_hook;

inline bool HasNativeMediaRecordingReset(ID3D12GraphicsCommandList* list) {
  const auto* target = native_cmd_reset_target.load(std::memory_order_acquire);
  return target != nullptr && target == (*reinterpret_cast<void***>(list))[kCmdSlotReset];
}

inline bool RendererWritesCovered(ID3D12GraphicsCommandList* list) {
  auto** table = *reinterpret_cast<void***>(list);
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> pass_list;
  list->QueryInterface(IID_PPV_ARGS(&pass_list));
  std::shared_lock lock(mixed_copy_hook_mutex);
  return HasNativeMediaRecordingReset(list) && mixed_copy_hooks_installed
      && mixed_copy_targets[0] == table[kCmdSlotCopyResource] && mixed_copy_targets[1] == table[kCmdSlotCopyTextureRegion]
      && native_media_color_clear_hook.target == table[native_renderer_slots::LIST_CLEAR_TARGET]
      && (!pass_list || (pass_list.Get() == list
          && native_media_begin_pass_hook.target == table[native_renderer_slots::LIST4_BEGIN_PASS]));
}

struct MediaColorViews {
  ID3D12Device* native = nullptr;
  std::unordered_map<uint64_t, uint64_t> registered_targets;
};
inline std::shared_mutex media_color_device_mutex;
inline std::unordered_map<reshade::api::device*, MediaColorViews> media_color_devices;
inline std::unordered_map<const ID3D12CommandList*, reshade::api::device*> media_color_lists;

inline void RememberMediaColorDevice(reshade::api::device* device) {
  auto* native = reinterpret_cast<ID3D12Device*>(device->get_native());
  if (native == nullptr) return;
  renodx::utils::directx::NativeFromReShadeProxy(&native);
  std::unique_lock lock(media_color_device_mutex);
  media_color_devices.insert_or_assign(device, MediaColorViews{.native = native});
}

inline void ForgetMediaColorDevice(reshade::api::device* device) {
  std::unique_lock lock(media_color_device_mutex);
  std::erase_if(media_color_lists, [device](const auto& entry) { return entry.second == device; });
  media_color_devices.erase(device);
}

inline void RememberMediaColorList(reshade::api::command_list* commands) {
  if (commands == nullptr) return;
  auto* device = commands->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  const auto* native = reinterpret_cast<const ID3D12CommandList*>(commands->get_native());
  if (native == nullptr) return;
  std::unique_lock lock(media_color_device_mutex);
  if (media_color_devices.contains(device)) {
    media_color_lists.insert_or_assign(native, device);
  }
}

inline void ForgetMediaColorList(const ID3D12CommandList* list) {
  std::unique_lock lock(media_color_device_mutex);
  media_color_lists.erase(list);
}

inline void RememberMediaColorView(reshade::api::device* device, reshade::api::resource resource,
                                   reshade::api::resource_usage usage, const reshade::api::resource_view_desc&,
                                   reshade::api::resource_view view) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12
      || usage != reshade::api::resource_usage::render_target || view.handle == 0) return;
  std::unique_lock lock(media_color_device_mutex);
  if (auto found = media_color_devices.find(device); found != media_color_devices.end()) {
    found->second.registered_targets.insert_or_assign(view.handle, resource.handle);
  }
}

inline void ForgetMediaColorResource(reshade::api::device* device, reshade::api::resource resource) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12 || resource.handle == 0) return;
  std::unique_lock lock(media_color_device_mutex);
  if (auto found = media_color_devices.find(device); found != media_color_devices.end()) {
    // The host does not publish D3D12 descriptor destruction events.
    std::erase_if(found->second.registered_targets,
                  [resource](const auto& entry) { return entry.second == resource.handle; });
  }
}

inline void RecordNativeMediaColorClear(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE descriptor,
                                        std::span<const D3D12_RECT> rects) {
  if (descriptor.ptr == 0) return;
  std::shared_lock lock(media_color_device_mutex);
  const auto list_owner = media_color_lists.find(list);
  if (list_owner == media_color_lists.end()) return;
  auto* device = list_owner->second;
  const auto owner = media_color_devices.find(device);
  if (owner == media_color_devices.end() || !owner->second.registered_targets.contains(descriptor.ptr)) return;
  const reshade::api::resource_view view{descriptor.ptr};

  // Registration only proves the host knows this slot. Resolve the actual
  // current view through the host after native Clear; RTV copies can rebind it.
  const auto resource = device->get_resource_from_view(view);
  if (resource.handle == 0) return;
  const auto view_desc = device->get_resource_view_desc(view);
  using View = reshade::api::resource_view_type;
  if (view_desc.type != View::texture_2d && view_desc.type != View::texture_2d_array
      && view_desc.type != View::texture_2d_multisample && view_desc.type != View::texture_2d_multisample_array) return;
  auto* target = reinterpret_cast<ID3D12Resource*>(static_cast<uintptr_t>(resource.handle));
  const auto desc = target->GetDesc();
  const auto mip = view_desc.texture.first_level;
  const auto first = view_desc.texture.first_layer;
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || mip >= desc.MipLevels
      || first >= desc.DepthOrArraySize) return;
  // ReShade's portable view description does not retain a plane index.
  D3D12_FEATURE_DATA_FORMAT_INFO format{.Format = desc.Format};
  if (FAILED(owner->second.native->CheckFeatureSupport(D3D12_FEATURE_FORMAT_INFO, &format, sizeof(format)))
      || format.PlaneCount != 1) return;
  lock.unlock();
  const auto inferred_default = view_desc.texture.layer_count == UINT32_MAX;
  const auto array_view = view_desc.type == View::texture_2d_array || view_desc.type == View::texture_2d_multisample_array;
  const auto layers = ((inferred_default || array_view)
                           ? (std::min)(view_desc.texture.layer_count, static_cast<uint32_t>(desc.DepthOrArraySize) - first)
                           : 1u);
  for (uint32_t layer = 0; layer < layers; ++layer) {
    temporal_media::native_color_writes.Clear(list,
                                             {.handle = static_cast<uintptr_t>(resource.handle), .subresource = mip + ((first + layer) * desc.MipLevels)},
                                             rects);
  }
}

inline void STDMETHODCALLTYPE HookedNativeMediaColorClear(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE descriptor,
                                                          const FLOAT color[4], UINT rect_count, const D3D12_RECT* rects) {
  const PresentCommandScope clear_scope;
  reinterpret_cast<NativeMediaClearFn>(real_native_media_color_clear)(list, descriptor, color, rect_count, rects);
  if (!clear_scope.outermost || SuppressCommandStateObservation()) return;
  CallbackScope callback;
  if (!callback) return;
  GuardHook([&] { native_renderer::OnClear(list, descriptor.ptr); });
  if (!temporal_media::registry.HasBindings() || color == nullptr || (rect_count != 0 && rects == nullptr)
      || !HasNativeMediaRecordingReset(list)) return;
  GuardHook([&] { RecordNativeMediaColorClear(list, descriptor, {rects, rect_count}); });
}

inline void STDMETHODCALLTYPE HookedNativeMediaBeginPass(ID3D12GraphicsCommandList4* list, UINT count,
    const D3D12_RENDER_PASS_RENDER_TARGET_DESC* colors, const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* depth,
    D3D12_RENDER_PASS_FLAGS flags) {
  const PresentCommandScope clear_scope;
  reinterpret_cast<NativeMediaBeginPassFn>(real_native_media_begin_pass)(list, count, colors, depth, flags);
  if (!clear_scope.outermost || SuppressCommandStateObservation()) return;
  CallbackScope callback;
  if (!callback) return;
  // No snapshot copies inside a render pass. Its attachments can still
  // replace the contents of an SDK input recorded by an earlier list.
  GuardHook([&] {
    native_renderer::Boundary(list);
    for (UINT i = 0; colors && i < count; ++i) native_renderer::OnClear(list, colors[i].cpuDescriptor.ptr);
  });
  if (colors == nullptr || !temporal_media::registry.HasBindings() || !HasNativeMediaRecordingReset(list)) return;
  GuardHook([&] {
    for (UINT index = 0; index < count; ++index) {
      if (colors[index].BeginningAccess.Type == D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR) {
        RecordNativeMediaColorClear(list, colors[index].cpuDescriptor, {});
      }
    }
  });
}

inline void STDMETHODCALLTYPE HookedMixedCopyResource(ID3D12GraphicsCommandList* list,
                                                      ID3D12Resource* destination, ID3D12Resource* source) {
  const PresentCommandScope copy_scope;
  real_mixed_copy_resource(list, destination, source);
  if (!copy_scope.outermost) return;
  CallbackScope callback;
  if (callback) GuardHook([&] {
    if (!SuppressCommandStateObservation() && HasNativeMediaRecordingReset(list)) {
      temporal_media::native_color_writes.Copy(list, source, destination, UINT32_MAX, UINT32_MAX, nullptr);
    }
    if (native_renderer::has_renderer.load(std::memory_order_relaxed) && !SuppressCommandStateObservation()) {
      native_renderer::OnCopy(list,source,destination,PresentSourceUnpredicated(list));
    }
    ObservePresentSourceCopy(list, source, destination, true, true);
  });
#if defined(NR_NEXUS_DEV_CONTROL)
  if (auto* tag = native_ui_alpha_observation::TagCopy::active) {
    GuardHook([&] { tag->Record(list, source, destination, true); });
  }
  if (ui_alpha_only_copy_hooks.load(std::memory_order_relaxed)) return;
  GuardHook([&] { native_tag_source::ObservePremiseCopy(list, source, destination, true); });
#endif
  if (callback) GuardHook([&] {
    native_tag_source::ObserveCopy(list, source, destination, true);
    fg_service::ObserveNativeInputCopy(destination);
  });
  GuardHook([&] { ObserveMixedPresentCopy(list, source, destination); });
}
inline void STDMETHODCALLTYPE HookedMixedCopyRegion(ID3D12GraphicsCommandList* list,
    const D3D12_TEXTURE_COPY_LOCATION* destination, UINT x, UINT y, UINT z,
    const D3D12_TEXTURE_COPY_LOCATION* source, const D3D12_BOX* box) {
  const PresentCommandScope copy_scope;
  real_mixed_copy_region(list, destination, x, y, z, source, box);
  if (!copy_scope.outermost) return;
  if (source == nullptr || destination == nullptr) return;
  const bool full = x == 0 && y == 0 && z == 0 && box == nullptr
      && source->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX && source->SubresourceIndex == 0
      && destination->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX && destination->SubresourceIndex == 0;
  CallbackScope callback;
  if (callback) GuardHook([&] {
    if (x == 0 && y == 0 && z == 0 && source->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX
        && destination->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX && !SuppressCommandStateObservation()
        && HasNativeMediaRecordingReset(list)) {
      temporal_media::native_color_writes.Copy(list, source->pResource, destination->pResource,
          source->SubresourceIndex, destination->SubresourceIndex, box);
    }
    if (native_renderer::has_renderer.load(std::memory_order_relaxed) && !SuppressCommandStateObservation()) {
      bool whole_renderer_copy = full;
      if (!whole_renderer_copy && box != nullptr && x == 0 && y == 0 && z == 0
          && source->pResource != nullptr && source->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX
          && source->SubresourceIndex == 0 && destination->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX
          && destination->SubresourceIndex == 0 && box->left == 0 && box->top == 0 && box->front == 0
          && box->back == 1) {
        const auto desc = source->pResource->GetDesc();
        whole_renderer_copy = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
            && box->right == desc.Width && box->bottom == desc.Height;
      }
      native_renderer::OnCopy(list,source->pResource,destination->pResource,
          whole_renderer_copy && PresentSourceUnpredicated(list));
    }
    ObservePresentSourceCopy(list, source->pResource, destination->pResource, full);
  });
#if defined(NR_NEXUS_DEV_CONTROL)
  if (auto* tag = native_ui_alpha_observation::TagCopy::active) {
    GuardHook([&] { tag->Record(list, source->pResource, destination->pResource, full); });
  }
  if (ui_alpha_only_copy_hooks.load(std::memory_order_relaxed)) return;
  GuardHook([&] { native_tag_source::ObservePremiseCopy(list, source->pResource, destination->pResource, false); });
#endif
  if (callback) GuardHook([&] {
    native_tag_source::ObserveCopy(list, source->pResource, destination->pResource, full);
    fg_service::ObserveNativeInputCopy(destination->pResource);
  });
  GuardHook([&] { ObserveMixedPresentCopy(list, source->pResource, destination->pResource, full); });
}
inline bool InstallMixedPresentCopyHooks(ID3D12GraphicsCommandList* list, [[maybe_unused]] bool ui_alpha_only) {
  std::lock_guard lock(mixed_copy_hook_mutex);
  renodx::utils::directx::NativeFromReShadeProxy(&list);
  if (list == nullptr) return false;
  InstallNativeCmdReset(list);
  if (native_media_begin_pass_hook.target == nullptr) {
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> render_pass_list;
    if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&render_pass_list)))) {
      real_native_media_begin_pass = (*reinterpret_cast<void***>(render_pass_list.Get()))[native_renderer_slots::LIST4_BEGIN_PASS];
      const detour_guard::Hook hook{.name = "D3D12 native media render-pass load clear", .real = &real_native_media_begin_pass,
                                    .detour = reinterpret_cast<void*>(&HookedNativeMediaBeginPass), .record = &native_media_begin_pass_hook};
      size_t failed = 0;
      detour_guard::AttachAll(std::span(&hook, 1), &failed);
    }
  }
  if (native_media_color_clear_hook.target == nullptr) {
    real_native_media_color_clear = (*reinterpret_cast<void***>(list))[native_renderer_slots::LIST_CLEAR_TARGET];
    const detour_guard::Hook hook{
        .name = "D3D12 native media color clear", .real = &real_native_media_color_clear, .detour = reinterpret_cast<void*>(&HookedNativeMediaColorClear), .record = &native_media_color_clear_hook};
    size_t failed = 0;
    detour_guard::AttachAll(std::span(&hook, 1), &failed);
  }
  if (mixed_copy_hooks_installed) {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!ui_alpha_only) ui_alpha_only_copy_hooks.store(false, std::memory_order_relaxed);
#endif
    return true;
  }
  auto** table = *reinterpret_cast<void***>(list);
  real_mixed_copy_resource = reinterpret_cast<MixedCopyResourceFn>(table[kCmdSlotCopyResource]);
  real_mixed_copy_region = reinterpret_cast<MixedCopyRegionFn>(table[kCmdSlotCopyTextureRegion]);
  std::lock_guard transaction(renodx::utils::vtable::TransactionMutex());
  if (!renodx::utils::vtable::BeginTransaction()) return false;
  DetourUpdateThread(GetCurrentThread());
  if (DetourAttach(reinterpret_cast<PVOID*>(&real_mixed_copy_resource), HookedMixedCopyResource) != NO_ERROR
      || DetourAttach(reinterpret_cast<PVOID*>(&real_mixed_copy_region), HookedMixedCopyRegion) != NO_ERROR) {
    DetourTransactionAbort();
    return false;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  // Attaching for the bounded tag probe must not activate the old tag observer
  // on unrelated copies. Its normal callers can enable that observer later.
  ui_alpha_only_copy_hooks.store(ui_alpha_only, std::memory_order_relaxed);
#endif
  mixed_copy_hooks_installed = DetourTransactionCommit() == NO_ERROR;
  if (mixed_copy_hooks_installed) mixed_copy_targets = {table[kCmdSlotCopyResource], table[kCmdSlotCopyTextureRegion]};
  return mixed_copy_hooks_installed;
}
inline void UnhookMixedPresentCopyHooks() {
  UnhookPresentSourceHooks();
  native_renderer_hook::Uninstall();
#if defined(NR_NEXUS_DEV_CONTROL)
  UnhookNativePremiseBarriers();
#endif
  std::lock_guard lock(mixed_copy_hook_mutex);
  detour_guard::Detach({.name = "D3D12 native media render-pass load clear", .real = &real_native_media_begin_pass,
                       .detour = reinterpret_cast<void*>(&HookedNativeMediaBeginPass), .record = &native_media_begin_pass_hook});
  detour_guard::Detach({.name = "D3D12 native media color clear", .real = &real_native_media_color_clear, .detour = reinterpret_cast<void*>(&HookedNativeMediaColorClear), .record = &native_media_color_clear_hook});
  if (!mixed_copy_hooks_installed) return;
  std::lock_guard transaction(renodx::utils::vtable::TransactionMutex());
  if (!renodx::utils::vtable::BeginTransaction()) return;
  DetourUpdateThread(GetCurrentThread());
  if (DetourDetach(reinterpret_cast<PVOID*>(&real_mixed_copy_resource), HookedMixedCopyResource) != NO_ERROR
      || DetourDetach(reinterpret_cast<PVOID*>(&real_mixed_copy_region), HookedMixedCopyRegion) != NO_ERROR) {
    DetourTransactionAbort();
    return;
  }
  if (DetourTransactionCommit() == NO_ERROR) {
    mixed_copy_hooks_installed = false;
#if defined(NR_NEXUS_DEV_CONTROL)
    ui_alpha_only_copy_hooks.store(false, std::memory_order_relaxed);
#endif
  }
}

// Retain only the latest completed copy submission and reject any other
// live/replayable writer. CPU copy-observation order is not GPU submit order.
inline bool MixedCopyOrdered(const PresentStream& stream,
    const std::vector<std::pair<FenceRef, uint64_t>>& copies) {
  if (copies.size() != 1 || stream.mixed_write_marker == nullptr || stream.mixed_write_unordered
      || !submission::OnlyRecordingUses(stream.mixed_write_marker, stream.mixed_recording)) return false;
  const auto& [fence, value] = copies.front();
  if (!stream.mixed_write_fence.empty()) {
    if (stream.mixed_write_fence.fence != fence.fence || stream.mixed_write_value > value) return false;
    if (stream.mixed_write_value == value
        && (stream.mixed_write_ambiguous || stream.mixed_write_recording != stream.mixed_recording)) return false;
  }
  std::vector<std::pair<FenceRef, uint64_t>> writes;
  if (submission::UseSubmissionTokens(stream.mixed_write_marker, &writes) == submission::UseSubmission::kUnsubmitted) return false;
  for (const auto& [written_fence, written_value] : writes) {
    if (written_fence.fence != fence.fence || written_value > value) return false;
  }
  return !writes.empty() || stream.mixed_write_value != 0;
}

inline void InvalidateMixedSource(const NVSDK_NGX_Handle* handle, FeatureState* source) {
  ReleaseAllNrSlots(*source, true);
  ReleaseCom(source->norm.commit);
  source->norm = {};
  RetireWorkset({handle, source->last_workset_key});
  source->mixed_recording_discarded = false;
}

inline bool ProcessMixedPresentPredecessor(ID3D12GraphicsCommandList* list,
    const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters, bool* touched) {
  const auto plan = EvaluationStagePlan(handle);
  if (!plan.mixed || plan.At(stage_plan::Stage::PRESENT).count == 0) return false;
  if (evaluate_chain.present_predecessor_attempted) {
    CountNrDecline(NrDeclineReason::kNestedMirror);
    return true;
  }
  evaluate_chain.present_predecessor_attempted = true;
  mixed_present_status = "source_target_unproven";
  const auto decline = [&] {
    CountNrDecline(NrDeclineReason::kStagePredecessorIncomplete);
    return true;
  };
  auto* output = GetD3D12Resource(parameters, NVSDK_NGX_Parameter_Output);
  if (!plan.valid || output == nullptr || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return decline();
  const void* identity = renodx::utils::directx::NativeIdentity(output);
  const auto desc = output->GetDesc();
  ID3D12Device* device = nullptr;
  if (FAILED(output->GetDevice(IID_PPV_ARGS(&device)))) return decline();
  const void* device_identity = renodx::utils::directx::NativeIdentity(device);
  device->Release();
  PresentStream* target = nullptr;
  const void* target_key = nullptr;
  for (auto& [key, stream] : present_streams) {
    const bool alias = std::ranges::find(stream.mixed_buffers, identity) != stream.mixed_buffers.end();
    if (!alias && (stream.mixed_device != device_identity || stream.mixed_width != desc.Width
        || stream.mixed_height != desc.Height || stream.mixed_format != desc.Format)) continue;
    if (target != nullptr) return decline();
    target = &stream;
    target_key = key;
  }
  if (target == nullptr) return decline();
  // present_generation is a conservative lifecycle window, not an SDK frame ID.
  // Historical association admits A only for the immediately following
  // source window, after a real same-queue copy submission. The retained
  // non-DXGI source reference prevents a recycled address inheriting it.
  bool learned = false;
  if (target->mixed_source_tick + 1 == present_generation && target->mixed_source_resource.get() == output
      && target->mixed_copy_marker != nullptr && !target->mixed_copy_ambiguous) {
    std::vector<std::pair<FenceRef, uint64_t>> copies;
    const auto proof = submission::UseSubmissionTokens(target->mixed_copy_marker, &copies);
    if (!target->mixed_copy_fence.empty()) copies.emplace_back(target->mixed_copy_fence, target->mixed_copy_value);
    const ID3D12Fence* own = nullptr;
    {
      std::shared_lock map(queue_completion_mutex);
      if (const auto found = queue_completions.find(target->mixed_submission_queue); found != queue_completions.end()) {
        own = found->second.fence;
      }
    }
    learned = proof != submission::UseSubmission::kUnsubmitted && own != nullptr && MixedCopyOrdered(*target, copies);
    for (const auto& [fence, value] : copies) learned &= fence.fence == own && value != 0 && fence->GetCompletedValue() != UINT64_MAX;
  }
  if (target->mixed_source_tick != present_generation) {
    target->mixed_source_tick = present_generation;
    target->mixed_sources = 0;
  }
  ++target->mixed_sources;
  target->mixed_capture = 0;
  target->mixed_copy_marker = nullptr;
  target->mixed_copy_target = nullptr;
  target->mixed_copy_fence = {};
  target->mixed_copy_value = 0;
  target->mixed_copy_ambiguous = false;
  const auto source = features.find(handle);
  const auto created = created_feature_ids.find(handle);
  if (source == features.end() || created == created_feature_ids.end()
      || created->second != kFeatureDlss || source->second.source_generation == 0) return decline();
  if (source->second.mixed_recording_discarded) InvalidateMixedSource(handle, &source->second);
  const auto& contract = source->second;
  learned &= target->mixed_source == handle && target->mixed_source_generation == contract.source_generation;
  const auto current = DeriveFeatureState(parameters);
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
      || desc.SampleDesc.Count != 1 || desc.MipLevels != 1
      || (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0
      || contract.output_x != 0 || contract.output_y != 0 || current.output_x != 0 || current.output_y != 0
      || (contract.declared_output_width != 0 && contract.declared_output_width != desc.Width)
      || (contract.declared_output_height != 0 && contract.declared_output_height != desc.Height)
      || (current.declared_output_width != 0 && current.declared_output_width != desc.Width)
      || (current.declared_output_height != 0 && current.declared_output_height != desc.Height)) {
    mixed_present_status = "source_full_surface_required";
    return decline();
  }
  target->mixed_source = handle;
  target->mixed_output = identity;
  target->mixed_source_generation = contract.source_generation;
  target->mixed_configuration = configuration_generation.load();
  target->mixed_plan = plan;
  if (!InstallMixedPresentCopyHooks(list)) {
    mixed_present_status = "copy_observation_unavailable";
    CountNrDecline(NrDeclineReason::kStagePredecessorIncomplete);
    return true;
  }
  const bool alias = std::ranges::find(target->mixed_buffers, identity) != target->mixed_buffers.end();
  if (!alias) {
    output->AddRef();
    target->mixed_source_resource = {output, [](ID3D12Resource* resource) { resource->Release(); }};
  }
  target->mixed_recording = submission::RecordingIdentity(list);
  if (!alias && !learned) {
    for (auto& slot : source->second.slots) slot.pending_reset = true;
    mixed_present_status = "awaiting_observed_full_copy";
    CountNrDecline(NrDeclineReason::kStagePredecessorIncomplete);
    return true;
  }
  NrRecording recording;
  ProcessInline(list, handle, parameters, touched, nullptr, &recording);
  const auto refreshed = present_streams.find(target_key);
  if (refreshed == present_streams.end()) return true;
  target = &refreshed->second;
  if (!recording.output_ready || !recording.group_complete || !recording.model_recorded) {
    mixed_present_status = "predecessor_warming_or_failed";
    return true;
  }
  // Capture after A on its actual list. This marker proves submission of A
  // and its guides together; it does not claim the GPU has finished them.
  const auto before = present_capture_serial;
  CapturePresentGuides(list, handle, parameters, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, true);
  if (present_capture_serial != before) target->mixed_capture = present_capture_serial;
  target->mixed_history_epoch = history_reset_epoch.load();
  mixed_present_status = target->mixed_capture != 0 ? "predecessor_recorded_not_submission_proof" : "guides_unavailable";
  return true;
}

// Both copy events pass through unchanged. Only full, same-format copies
// from the observed SR output establish this limited image association.
inline void ObserveMixedPresentCopy(ID3D12GraphicsCommandList* list,
    ID3D12Resource* source, ID3D12Resource* destination, bool full) {
  if (!experimental_present_chain.load() || shutting_down.load() || SuppressCommandStateObservation() || list == nullptr
      || source == nullptr || destination == nullptr) return;
  RuntimeLock lock(runtime_mutex);
  const void* input = renodx::utils::directx::NativeIdentity(source);
  const void* output = renodx::utils::directx::NativeIdentity(destination);
  for (auto& [_, stream] : present_streams) {
    if (std::ranges::find(stream.mixed_buffers, output) == stream.mixed_buffers.end()) continue;
    if (stream.mixed_write_marker != nullptr) submission::TrackUse(list, stream.mixed_write_marker);
    stream.mixed_copy_target = nullptr;
    stream.mixed_copy_marker = nullptr;
    stream.mixed_copy_fence = {};
    stream.mixed_copy_value = 0;
    stream.mixed_copy_ambiguous = true;
    const auto from = source->GetDesc();
    const auto to = destination->GetDesc();
    if (!full || from.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || from.MipLevels != 1
        || from.DepthOrArraySize != 1 || from.SampleDesc.Count != 1
        || from.Width != to.Width || from.Height != to.Height || from.Format != to.Format) continue;
    if (stream.mixed_source_tick != present_generation || stream.mixed_sources != 1
        || stream.mixed_output != input || stream.mixed_configuration != configuration_generation.load()
        || stream.mixed_recording != submission::RecordingIdentity(list)) continue;
    stream.mixed_copy_ambiguous = false;
    stream.mixed_copy_target = output;
    stream.mixed_copy_marker = reinterpret_cast<const void*>(0xFFFE'0000'0000'0000ull | ++mixed_present_copy_serial);
    stream.mixed_copy_fence = {};
    stream.mixed_copy_value = 0;
    submission::TrackUse(list, stream.mixed_copy_marker);
  }
}

// One target and one exact source recording. No old-guide or neutral-guide
// fallback, cross-queue wait, or retry of the predecessor is allowed here.
inline bool RunMixedPresent(ID3D12CommandQueue* queue, reshade::api::command_queue* api_queue,
    PresentStream& stream, ID3D12Resource* back, PresentTarget target) {
  const uint64_t serial = std::exchange(stream.mixed_capture, 0);
  const uint32_t sources = std::exchange(stream.mixed_sources, 0);
  const auto reject = [&](const char* reason) {
    mixed_present_status = reason;
    ++mixed_present_rejected;
    ++stage_telemetry[static_cast<size_t>(stage_plan::Stage::PRESENT)].skipped;
    ResetPresentStreamHistory(&stream);
    CountNrDecline(NrDeclineReason::kStagePredecessorIncomplete);
    return false;
  };
  const auto plan = RequestedStagePlan();
  if (!plan.valid || !plan.mixed || plan.At(stage_plan::Stage::PRESENT).count != 1
      || fg::xefg::Enabled() || fg::xefg::OwnsStream() || auto_fg_fallback_active.load() || native_fg_owns.load()
      || mixed_present_fg_seen.load() || native_fg_declaration.load() == NativeFgDeclaration::kOn
      || present_fg_multiplier.load() > 1) return reject("route_or_fg_unavailable");
  if (serial == 0 || sources != 1 || stream.mixed_source_tick + 1 != present_generation) {
    return reject("source_sequence_or_view_unproven");
  }
  if (stream.mixed_configuration != configuration_generation.load()
      || stream.mixed_history_epoch != history_reset_epoch.load()
      || stream.mixed_plan.requested != plan.requested || stream.mixed_plan.pass_count != plan.pass_count) {
    return reject("configuration_changed");
  }
  const auto* handle = static_cast<const NVSDK_NGX_Handle*>(stream.mixed_source);
  const auto source = features.find(handle);
  if (source == features.end() || source->second.source_feature != kFeatureDlss
      || source->second.source_generation != stream.mixed_source_generation) return reject("source_feature_changed");
  if (queue == nullptr || back == nullptr || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
      || stream.mixed_queue != renodx::utils::directx::NativeIdentity(queue)
      || (stream.mixed_output != renodx::utils::directx::NativeIdentity(back)
          && stream.mixed_copy_target != renodx::utils::directx::NativeIdentity(back))) return reject("present_target_changed");
  PresentGuideSet* guides = nullptr;
  for (auto& set : present_guide_sets) {
    if (set.serial == serial && set.mixed_predecessor && set.source_handle == handle) guides = &set;
  }
  if (guides == nullptr || guides->motion == nullptr || guides->depth == nullptr
      || guides->captured_at != stream.mixed_source_tick || guides->completed_multiple_queues) {
    return reject("guide_contract_or_sequence_changed");
  }
  FenceRef own_fence;
  {
    std::shared_lock lock(queue_completion_mutex);
    if (const auto found = queue_completions.find(queue); found != queue_completions.end()) {
      own_fence = FenceRef(found->second.fence);
    }
  }
  std::vector<std::pair<FenceRef, uint64_t>> tokens;
  const auto proof = submission::UseSubmissionTokens(guides->marker, &tokens);
  if (proof == submission::UseSubmission::kUnsubmitted || own_fence.empty()) return reject("source_not_submitted");
  if (!guides->completed_fence.empty()) tokens.emplace_back(guides->completed_fence, guides->completed_value);
  if (tokens.empty()) {
    // A Reset can discard the recording after NGX advanced its CPU ledger.
    // No submission receipt means its old GPU state cannot be reused.
    InvalidateMixedSource(handle, &source->second);
    return reject("no_actual_submission_receipt");
  }
  if (tokens.size() > 1) return reject("source_recording_replayed");
  if (stream.mixed_output != renodx::utils::directx::NativeIdentity(back)) {
    std::vector<std::pair<FenceRef, uint64_t>> copies;
    if (stream.mixed_copy_marker == nullptr || stream.mixed_copy_ambiguous
        || submission::UseSubmissionTokens(stream.mixed_copy_marker, &copies) == submission::UseSubmission::kUnsubmitted) {
      return reject("copy_not_submitted");
    }
    if (!stream.mixed_copy_fence.empty()) copies.emplace_back(stream.mixed_copy_fence, stream.mixed_copy_value);
    if (copies.empty()) return reject("no_copy_submission_receipt");
    if (!MixedCopyOrdered(stream, copies)) return reject("competing_copy_recording_or_order_unproven");
    tokens.insert(tokens.end(), copies.begin(), copies.end());
  }
  for (const auto& [fence, value] : tokens) {
    if (fence.fence != own_fence.fence || value == 0) return reject("cross_queue_or_unknown_producer");
    if (fence->GetCompletedValue() == UINT64_MAX) return reject("device_removed");
  }
  if (present_ring.device == nullptr || present_ring.fence == nullptr) return reject("present_ring_unavailable");
  auto* slot = &present_ring.slots[(present_ring.submitted + 1) % kPresentRing];
  const auto done = present_ring.fence->GetCompletedValue();
  if (done == UINT64_MAX || done < slot->value) return reject("present_ring_busy_or_removed");
  if (stream.mixed_consumed_source != handle || stream.mixed_consumed_generation != stream.mixed_source_generation) {
    ResetPresentStreamHistory(&stream, kResetSourceChange);
    ObserveLocalHistoryReset(stage_plan::Stage::PRESENT, stream.mixed_source_generation, kResetSourceChange);
    stream.mixed_consumed_source = handle;
    stream.mixed_consumed_generation = stream.mixed_source_generation;
  }
  const auto desc = back->GetDesc();
  auto& block = FillPresentBlock(&stream, back, guides->motion, guides->depth, guides->contract,
      static_cast<uint32_t>(desc.Width), desc.Height, 1.f, guides->contract.frame_reset);
  target.stage_execution_plan = &stream.mixed_plan;
  target.workset_key = reinterpret_cast<const ID3D12Resource*>(&stream);
  target.guide_serial = serial;
  target.diagnostic_source_generation = guides->contract.source_generation;
  target.diagnostic_source_feature = guides->contract.source_feature;
  target.guide_mode = kPresentGuidesRequired;
  target.pass_transfer_strength[0] = target.pass_transfer_strength[1];
  target.pass_color_strength[0] = target.pass_color_strength[1];
  // Every source Signal has already been enqueued on this very queue.
  // Normal queue order establishes the dependency; no additional Wait.
  mixed_present_status = "tail_not_submitted";
  return SubmitPresentGroup(queue, api_queue, slot, stream, block, guides, target, false, {});
}

inline void BindAdaptivePresentSource(ID3D12CommandQueue* queue, PresentStream* stream,
    const void* backbuffer, const output_framerate::OutputIdentity& output) {
  const auto order = present_queue_order.load(std::memory_order_acquire);
  if (!output || backbuffer == nullptr || order == nullptr || order->queue != queue
      || stream->base_frame_epoch == 0) return;
  PresentGuideSet* capture = nullptr;
  for (auto& set : present_guide_sets) {
    if (set.serial != 0 || set.base_frame.swapchain_epoch != stream->base_frame_epoch
        || set.base_frame.backbuffer != backbuffer) continue;
    if (capture != nullptr) return;
    capture = &set;
  }
  if (capture == nullptr || std::exchange(capture->base_frame.attempted, true)) return;
  present_source_lists[capture - present_guide_sets].store(nullptr, std::memory_order_release);
  std::unique_lock gate(order->submit_mutex, std::try_to_lock);
  if (!gate || output.device != reinterpret_cast<uintptr_t>(capture->device_identity)
      || !CurrentPresentSource(*capture, *stream, queue)
      || !MatchPresentSourceSubmission(queue, capture, order)) return;
  const auto& frame = capture->base_frame;
  output_framerate::BindSourceOutput({.handle = reinterpret_cast<uintptr_t>(capture->source_handle),
      .generation = frame.source_generation, .device = reinterpret_cast<uintptr_t>(capture->device_identity),
      .resource = reinterpret_cast<uintptr_t>(frame.source),
      .resource_generation = frame.source_resource_generation}, output);
}

struct ClaimedPresentFrame {
  PresentGuideSet* guides = nullptr;
  std::shared_ptr<PresentQueueOrder> order;
  present_frame_policy::Frame frame;
  present_frame_policy::Claim claim = present_frame_policy::Claim::UNPROVEN;
};

inline ClaimedPresentFrame IdentifyPresentBaseFrame(ID3D12CommandQueue* native_queue,
    PresentStream* stream, ID3D12Resource* back, const PresentTarget& target) {
  const auto backbuffer = renodx::utils::directx::NativeIdentity(back);
  const auto order = present_queue_order.load(std::memory_order_acquire);
  ++stream->base_frame_attempt;
  if (target.hdr_mode != 1 || target.hdr_color_space != reshade::api::color_space::scrgb
      || diagnostics::GuideMode(target.diagnostic.guides, present_guides.load()) == kPresentGuidesNever
      || backbuffer == nullptr || order == nullptr || order->queue != native_queue
      || stream->base_frame_epoch == 0) return {};

  PresentGuideSet* guides = nullptr;
  for (auto& set : present_guide_sets) {
    if (set.serial == 0 || set.base_frame.swapchain_epoch != stream->base_frame_epoch
        || set.base_frame.backbuffer != backbuffer) continue;
    if (guides != nullptr) return {};
    guides = &set;
  }
  if (guides == nullptr) return {};
  auto& frame = guides->base_frame;
  // A late producer cannot reopen a frame that this Present already declined.
  const bool repeated = std::exchange(frame.attempted, true);
  present_source_lists[guides - present_guide_sets].store(nullptr, std::memory_order_release);
  if (!CurrentPresentSource(*guides, *stream, native_queue)) return {};
  const auto& contract = guides->contract;
  const present_frame_policy::Frame current{
      .source = reinterpret_cast<uintptr_t>(guides->source_handle), .generation = frame.source_generation,
      .sequence = frame.sequence, .output_epoch = frame.swapchain_epoch,
      .pass_count = RequestedStagePlan().At(stage_plan::Stage::PRESENT).count,
      // Missing temporal inputs do not erase the proven SR-to-BB identity.
      .reuse_edits = WantsPresentBaseFrames() && contract.has_jitter
          && std::isfinite(contract.jitter_x) && std::isfinite(contract.jitter_y)
          && std::abs(contract.jitter_x) <= 0.5f && std::abs(contract.jitter_y) <= 0.5f};
  if (repeated) {
    if (order->entered.load() == frame.queue_entry
        && present_frame_policy::Classify(stream->base_frame_clock, current) == present_frame_policy::Claim::REPEATED) {
      return {.guides = guides, .order = order, .frame = current, .claim = present_frame_policy::Claim::REPEATED};
    }
    return {};
  }
  std::unique_lock gate(order->submit_mutex, std::try_to_lock);
  if (!gate || !MatchPresentSourceSubmission(native_queue, guides, order)) return {};
  const auto claim = present_frame_policy::Classify(stream->base_frame_clock, current);
  if (claim != present_frame_policy::Claim::NEW_FRAME) return {};
  if (target.adaptive_output) {
    output_framerate::BindSourceOutput({.handle = current.source, .generation = frame.source_generation,
        .device = reinterpret_cast<uintptr_t>(guides->device_identity),
        .resource = reinterpret_cast<uintptr_t>(frame.source),
        .resource_generation = frame.source_resource_generation}, target.adaptive_output);
  }
  return {.guides = guides, .order = order, .frame = current, .claim = claim};
}

inline std::optional<bool> RunPresentBaseFrame(ID3D12CommandQueue* native_queue, reshade::api::command_queue* queue,
    PresentSlot* slot, PresentStream& stream, ID3D12Resource* back, PresentTarget target,
    const ClaimedPresentFrame& identified, bool optional_application_frame) {
  auto* guides = identified.guides;
  if (guides == nullptr || !identified.frame.reuse_edits) {
    ++edit_reuse_fallbacks;
    if (optional_application_frame) {
      // The clock's completion bit also represents a successful ordinary
      // delivery. Leaving x2 history is a route transition, not every B frame.
      if (std::exchange(stream.base_frame_clock.frame.reuse_edits, false)) {
        ResetPresentStreamHistory(&stream);
      }
      return std::nullopt;
    }
    stream.base_frame_clock.complete = false;
    ResetPresentStreamHistory(&stream);
    CountNrDecline(NrDeclineReason::kPresentBaseUnproven);
    PublishPresentBaseRejection(&stream, renodx::utils::directx::NativeIdentity(back), target.hdr_color_space);
    return false;
  }
  if (identified.claim == present_frame_policy::Claim::REPEATED) {
    CountNrDecline(NrDeclineReason::kPresentRepeat);
    return stream.base_frame_clock.complete && guides->serial == stream.consumed_serial;
  }
  const auto previous = stream.base_frame_clock.frame;
  present_frame_policy::Observe(&stream.base_frame_clock, identified.frame);
  if (present_frame_policy::NeedsReset(previous, identified.frame, previous.sequence, false,
                                      stream.base_history_unbound
                                          || (present_frame_policy::Known(previous) && !previous.reuse_edits))) {
    ResetPresentStreamHistory(&stream);
  }
  stream.base_history_unbound = false;
  const auto& contract = guides->contract;
  auto& block = FillPresentBlock(&stream, back, guides->motion, guides->depth, contract,
      guides->output_width, guides->output_height, 1.f, contract.frame_reset, false, guides->source_handle);
  block.Set(NVSDK_NGX_Parameter_Jitter_Offset_X, contract.jitter_x);
  block.Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, contract.jitter_y);
  target.workset_key = reinterpret_cast<const ID3D12Resource*>(&stream);
  target.guide_serial = guides->serial;
  target.base_frame = identified.frame;
  target.base_frame_epoch = identified.frame.output_epoch;
  target.diagnostic_source_generation = identified.frame.generation;
  target.diagnostic_source_feature = kFeatureDlss;
  target.guide_mode = kPresentGuidesRequired;
  return SubmitPresentGroup(native_queue, queue, slot, stream, block, guides, target, false, {}, identified.order.get());
}

// Borrowed only until this outer Present finishes; no retained backbuffer or
// command list. A runtime/output generation change revokes the delayed turn.
struct LateBridgePresent {
  reshade::api::command_queue* queue = nullptr;
  reshade::api::swapchain* swapchain = nullptr;
  reshade::api::effect_runtime* runtime = nullptr;
  uint64_t runtime_generation = 0;
  uint64_t configuration = 0;
  uint64_t native_swapchain = 0;
  reshade::api::resource backbuffer;
  uint32_t buffer_index = 0;
  uint64_t guide_serial = 0;
  reshade::api::color_space color_space = reshade::api::color_space::unknown;
  output_framerate::OutputIdentity output;
  fg::xefg::OrdinaryPresentAccess access;
  bool had_nr = false;
};
inline thread_local std::vector<LateBridgePresent> late_bridge_presents;

inline void CancelLateBridgePresent(reshade::api::swapchain* swapchain,
                                    reshade::api::effect_runtime* runtime = nullptr) {
  std::erase_if(late_bridge_presents, [&](const auto& pending) {
    if (pending.swapchain != swapchain && (runtime == nullptr || pending.runtime != runtime)) return false;
    if (pending.had_nr) present_gaps.fetch_add(1, std::memory_order_relaxed);
    return true;
  });
}

enum class OrdinaryPresentColorTurn : uint8_t {
  PRESENT,
  AFTER_PRODUCERS,
  PRE_OVERLAY,
  DX12_HOST_OVERLAY,
  SDK_FORWARD,
  SDK_OUTPUT,
};

inline void RejectNativeFgFinalComparison() {
  screenshot::FailRequest("unproven_baseline",
                          "exact comparison unavailable with this frame-generation route;"
                          " disable frame generation for F5");
}

inline void RunPresentPath(
    reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
    bool auto_fallback = false, OrdinaryPresentColorTurn color_turn = OrdinaryPresentColorTurn::PRESENT,
    bool* late_gap_named = nullptr, Dx11PreEffectsFallback* dx11_pre_effects = nullptr,
    uint64_t late_bridge_guide_serial = 0) {
  const bool late_bridge = (color_turn == OrdinaryPresentColorTurn::PRE_OVERLAY);
  const bool deferred = late_bridge || color_turn == OrdinaryPresentColorTurn::SDK_FORWARD;
  const auto monitor_attempt = CurrentOrdinaryPresentAttempt(swapchain);
  const auto backbuffer = (swapchain != nullptr ? swapchain->get_current_back_buffer() : reshade::api::resource{});
  const auto output = (swapchain != nullptr
      ? output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain), backbuffer.handle)
      : output_framerate::OutputIdentity{});
  const auto* off_turn = fg::xefg::CurrentOrdinaryOffPresent();
  auto* const api_device = (swapchain != nullptr ? swapchain->get_device() : nullptr);
  const bool d3d12_output = api_device != nullptr && api_device->get_api() == reshade::api::device_api::d3d12;
  const auto owner_attempt = (d3d12_output ? monitor_attempt : fg::xefg::OrdinaryPresentAttempt{});
  auto swapchain_identity = (swapchain != nullptr ? static_cast<uintptr_t>(swapchain->get_native()) : 0);
  auto backbuffer_identity = static_cast<uintptr_t>(backbuffer.handle);
  if (d3d12_output || (off_turn != nullptr && owner_attempt)) {
    swapchain_identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(swapchain_identity)));
    backbuffer_identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
        reinterpret_cast<IUnknown*>(backbuffer_identity)));
  }
  const auto ordinary_access = fg::xefg::QueryOrdinaryPresent(swapchain_identity, backbuffer_identity, output);
  const bool scoped_off = off_turn != nullptr && swapchain != nullptr && (ordinary_access.owner == off_turn->access.owner
      || (off_turn->access.backbuffer != 0 && off_turn->access.backbuffer == backbuffer_identity));
  const auto stock = (owner_attempt && !scoped_off && ordinary_access.requires_off_turn
      ? fg::xefg::StockHostPresentTurn(owner_attempt.owner) : 0);
  const bool stock_off = stock != 0 && [&] {
    RuntimeLock lock(runtime_mutex);
    const auto owner = ordinary_present_attempts.find(swapchain);
    return owner != ordinary_present_attempts.end() && owner->second.attempt == owner_attempt
        && owner->second.stock_host_turn == stock;
  }();
  if (d3d12_output && ordinary_access.allowed && !scoped_off && !stock_off && ordinary_access.requires_off_turn) {
    fg::xefg::ObserveOrdinaryPresentSubmission(ordinary_access, {.reason = "ordinary_sdk_consumer_parameters_unavailable"});
    TracePresentColourBypass("missing_sdk_turn");
    CountNrDecline(NrDeclineReason::kPresentPreFg);
    return;
  }
  struct SettleOffAttempt {
    const fg::xefg::OrdinaryOffPresent* turn = nullptr;
    fg::xefg::OrdinaryPresentAttempt attempt;
    ~SettleOffAttempt() {
      if (turn != nullptr) ClaimOrdinaryOffPresentColour(*turn, attempt);
    }
  };
  if (scoped_off || (owner_attempt && ordinary_access.context != 0 && fg::xefg::OrdinarySdkInactive(ordinary_access))) {
    RuntimeLock lock(runtime_mutex);
    const auto event = ordinary_present_attempts.find(swapchain);
    if (event == ordinary_present_attempts.end() || event->second.attempt != owner_attempt
        || !event->second.pre_effects_full_color || (scoped_off && (!event->second.off_recording
            || !fg::xefg::MatchesOrdinaryOffAccess(*off_turn, ordinary_access)))) return;
  }
  const SettleOffAttempt settle_off{.turn = (scoped_off ? off_turn : nullptr), .attempt = owner_attempt};
  // An armed request can reach Present without another source Evaluate.
  if (screenshot::WantsFinalPresent()) {
    RejectMixedFinalPresent(RequestedStagePlan());
  }
  const bool mixed = experimental_present_chain.load() && hook_point.load() == kHookUpscaled
      && stack_passes.load() == 2 && pass_stage[0].load() == 3
      && swapchain != nullptr && swapchain->get_device() != nullptr
      && swapchain->get_device()->get_api() == reshade::api::device_api::d3d12;
  const bool ordinary_base_frames = !auto_fallback && ObservesPresentBaseFrames()
      && !screenshot::WantsFinalPresent() && ordinary_access.allowed;
  const bool adaptive_source_delivery = !auto_fallback && ObservesAdaptiveSourceDelivery()
      && !screenshot::WantsFinalPresent() && ordinary_access.allowed;
  const bool observes_source_delivery = ordinary_base_frames || adaptive_source_delivery;
  // Resolve unsupported requests before the route's early return: Vulkan
  // and the D3D11 foreign/off routes never satisfy PresentHookServes().
  // A helper's small control-window swapchain is not its evaluated game
  // image. Model diagnostics keep the active evaluate route unchanged.
  if (screenshot::IsArmed() && swapchain != nullptr) {
    auto* const capture_device = swapchain->get_device();
    if (!enabled.load(std::memory_order_relaxed)) {
      screenshot::FailRequest("nr_disabled", "enable NR before requesting a comparison");
    } else if (NrYieldsToForeign()) {
      screenshot::FailRequest("foreign_nr", "another NR implementation owns this frame");
    } else if (capture_device != nullptr) {
      const auto capture_api = capture_device->get_api();
      // As for model buffers below: a mixed-API session's unrelated window
      // must not cancel a final-present request a D3D12 swapchain, or the
      // Direct3D 11 bridge's, can still satisfy. Unanswered requests expire
      // after kArmTimeoutPresents.
      const bool d3d12_stream = d3d12_swapchain_seen.load(std::memory_order_relaxed);
      if (screenshot::WantsFinalPresent()
          && capture_api != reshade::api::device_api::d3d11
          && capture_api != reshade::api::device_api::d3d12
          && !d3d12_stream && !bridge_device_live.load(std::memory_order_acquire)) {
        screenshot::FailRequest(
            "unsupported_present",
            "this API has no supported capture readback path yet");
      } else if (screenshot::WantsEvaluatedBuffer()
                 && capture_api == reshade::api::device_api::vulkan
                 && !d3d12_device_seen.load(std::memory_order_relaxed)
                 && !bridge_device_live.load(std::memory_order_acquire)
                 && !ngx_dlss_evaluate_seen.load(std::memory_order_relaxed)) {
        // Vulkan-only model readback is not implemented. A mixed-API
        // session may still supply a supported D3D12 model pair: an
        // unrelated Vulkan window must not cancel that request.
        screenshot::FailRequest(
            "unsupported_diagnostic", "Vulkan model-buffer readback is not implemented; "
            "use the game's screenshot function for the displayed image");
      } else if (screenshot::WantsFinalPresent()
                 && (screenshot::separate_presentation.load(std::memory_order_relaxed)
                     || (capture_api == reshade::api::device_api::d3d11 && !Dx11NativeRoute()
                         && !d3d12_stream))) {
        screenshot::FailRequest(
            "unsupported_present", "this presentation window does not carry the enhanced game image; "
            "select Evaluated model buffers (NRScreenshotSource=2) for a diagnostic pair");
      }
    }
  }
  if (!ordinary_access.allowed) {
    fg::xefg::ObserveOrdinaryPresentSubmission(ordinary_access, {.reason = "xefg_color_owned_or_pending"});
    RuntimeLock lock(runtime_mutex);
    const auto stream = present_streams.find(swapchain);
    for (auto& set : present_guide_sets) {
      const bool same_output = output && set.output.swapchain == output.swapchain && set.output.device == output.device;
      const bool unknown_output = !set.output && (output.device == 0
          || reinterpret_cast<uintptr_t>(set.device_identity) == output.device);
      const bool same_source_epoch = stream != present_streams.end() && stream->second.base_frame_epoch != 0
          && set.base_frame.swapchain_epoch == stream->second.base_frame_epoch;
      // A stream may have belonged to XeFG from its first Present. Unknown
      // captures cannot survive that ownership interval as this output's
      // fallback guides. Proven independent outputs keep their own captures.
      if (same_output || unknown_output || same_source_epoch) {
        set.serial = 0;
        ClearPresentSource(&set);
      }
    }
    if (stream != present_streams.end()) {
      InvalidatePresentBaseFrames(&stream->second);
    }
    if (observed_present_queue.load(std::memory_order_acquire) != nullptr) {
      if (std::ranges::none_of(present_streams, [](const auto& entry) {
            return entry.second.base_frame_epoch != 0;
          })) {
        ReleasePresentQueueOrder();
        present_base_capture_active.store(false, std::memory_order_relaxed);
      }
    }
    return;
  }
  if ((mixed || observes_source_delivery) && queue != nullptr && swapchain != nullptr && swapchain->get_device() != nullptr
      && swapchain->get_device()->get_api() == reshade::api::device_api::d3d12) {
    RuntimeLock lock(runtime_mutex);
    auto& stream = present_streams[swapchain];
    stream.output = output;
    std::vector<const void*> buffers;
    const uint32_t count = swapchain->get_back_buffer_count();
    if (count <= 16) {
      for (uint32_t index = 0; index < count; ++index) {
        auto* resource = reinterpret_cast<IUnknown*>(swapchain->get_back_buffer(index).handle);
        if (resource != nullptr) buffers.push_back(renodx::utils::directx::NativeIdentity(resource));
      }
    }
    if (buffers.size() != count || std::ranges::find(buffers, nullptr) != buffers.end()) buffers.clear();
    auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    const void* identity = renodx::utils::directx::NativeIdentity(native_queue);
    renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
    if (stream.mixed_buffers != buffers || stream.mixed_queue != identity) {
      InvalidatePresentBaseFrames(&stream);
      stream.mixed_capture = 0;
      stream.mixed_sources = 0;
      stream.mixed_buffers = std::move(buffers);
      stream.mixed_queue = identity;
      stream.mixed_submission_queue = native_queue;
      stream.mixed_source_resource.reset();
      stream.mixed_write_marker = reinterpret_cast<const void*>(0xFFFD'0000'0000'0000ull | ++mixed_present_write_serial);
      stream.mixed_write_fence = {};
      stream.mixed_write_value = 0;
      stream.mixed_write_recording = {};
      stream.mixed_write_ambiguous = false;
      stream.mixed_write_unordered = false;
    }
    if (observes_source_delivery && !deferred && native_queue != nullptr && !stream.mixed_buffers.empty()) {
      if (stream.base_frame_epoch == 0) {
        stream.edit_reuse_monitor.Reset();
        stream.base_frame_epoch = ++present_base_epoch_serial;
      }
      if (observed_present_queue.load(std::memory_order_relaxed) != native_queue) {
        auto order = std::make_shared<PresentQueueOrder>(native_queue);
        auto& pending = PendingQueueExecute::ForQueue(native_queue);
        const std::lock_guard pending_lock(pending.mutex);
        auto* execute = pending.first;
        while (execute != nullptr && execute->queue != native_queue) {
          execute = execute->next;
        }
        // An Execute that already entered may still enqueue a later write.
        // Start a fresh observer only after the associated queue's calls drain.
        if (execute == nullptr) {
          present_queue_order.store(std::move(order), std::memory_order_release);
          observed_present_queue.store(native_queue, std::memory_order_release);
        }
      }
    }
    if (!stream.mixed_buffers.empty()) {
      auto* resource = reinterpret_cast<ID3D12Resource*>(swapchain->get_back_buffer(0).handle);
      const auto desc = resource->GetDesc();
      stream.mixed_width = static_cast<uint32_t>(desc.Width);
      stream.mixed_height = desc.Height;
      stream.mixed_format = desc.Format;
      stream.mixed_device = renodx::utils::directx::NativeIdentity(
          reinterpret_cast<IUnknown*>(swapchain->get_device()->get_native()));
    }
  }
  if (!observes_source_delivery && observed_present_queue.load(std::memory_order_acquire) != nullptr) {
    RuntimeLock lock(runtime_mutex);
    if (!ObservesPresentBaseFrames() && !ObservesAdaptiveSourceDelivery()) {
      for (auto& [_, stream] : present_streams) InvalidatePresentBaseFrames(&stream);
      ReleasePresentQueueOrder();
      present_base_capture_active.store(false, std::memory_order_relaxed);
    } else if (const auto stream = present_streams.find(swapchain); stream != present_streams.end()) {
      InvalidatePresentBaseFrames(&stream->second);
    }
  }
  if (adaptive_source_delivery && queue != nullptr && swapchain != nullptr && swapchain->get_device() != nullptr
      && swapchain->get_device()->get_api() == reshade::api::device_api::d3d12) {
    RuntimeLock lock(runtime_mutex);
    auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
    if (const auto stream = present_streams.find(swapchain); stream != present_streams.end()) {
      const auto backbuffer = swapchain->get_current_back_buffer();
      BindAdaptivePresentSource(native_queue, &stream->second,
          renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(backbuffer.handle)),
          output_framerate::MatchPresentOutput(reinterpret_cast<uintptr_t>(swapchain), backbuffer.handle));
    }
  }
  if (!PresentHookServes(false) && !auto_fallback && !mixed) {
    PublishPresentRestoreOwner(present_prefg_upscaled_active.load(std::memory_order_relaxed)
            ? present_restore_scope::Domain::UPSCALED_FALLBACK : present_restore_scope::Domain::OTHER,
        present_restore_scope::Reason::INACTIVE_DOMAIN, true, 0, 0, "present_hook_not_serving");
    if (screenshot::HasPending()
        || screenshot::internal::retained_sets.load(std::memory_order_relaxed) != 0) {
      // The one-shot comparison restored the inline hook after recording
      // its pair. No future Present pass will recycle its private list, so
      // retire the completed ring explicitly: a fence alone cannot close
      // the tracker's replayable recording or release the PNG readbacks.
      // Never wait here while ReShade owns the presenting queue's lock.
      RuntimeTryLock lock(runtime_mutex);
      if (lock.owns_lock()) ReleasePresentRing();
    } else if (const int64_t served = present_served_ns.load(std::memory_order_relaxed);
               served != 0 && SteadyNowNs() - served >= kWorksetIdleRetireNs) {
      RuntimeTryLock lock(runtime_mutex);
      if (lock.owns_lock() && RetireIdlePresentPath(adaptive_source_delivery)) {
        present_served_ns.store(0, std::memory_order_relaxed);
        LogPresent(reshade::log::level::info,
                   "idle for " + std::to_string(kWorksetIdleRetireNs / 1'000'000'000)
                       + " s: its guide captures, pre-FG surfaces, NR streams and command"
                         " ring are released");
      }
    }
    return;
  }
  if (queue == nullptr || swapchain == nullptr) return;
  present_served_ns.store(SteadyNowNs(), std::memory_order_relaxed);
  present_unpresented_evaluates.store(0, std::memory_order_relaxed);
  if (api_device == nullptr) return;
  const bool d3d11 = api_device->get_api() == reshade::api::device_api::d3d11;
  if (!d3d11 && api_device->get_api() != reshade::api::device_api::d3d12) {
    screenshot::FailRequest("unsupported_present",
                            "this API has no final-presentation comparison path yet;"
                            " no pre-tonemap substitute was saved");
    return;
  }
  if (d3d11 && !Dx11NativeRoute()) {
    screenshot::FailRequest("unsupported_present",
                            "the Direct3D 11 foreign/off route has no final-presentation comparison");
    // Off the native route no Direct3D 11 back buffer is served
    // (PresentHookServes): the foreign route keeps a third-party tool's
    // D3D12 evaluates at the Upscaled hook point, DX11Source=off keeps the
    // addon inert.  Said once, so the setting is never silently inert; an
    // undecided route is waiting for its first module scan.
    static std::atomic_bool said{false};
    const bool off = dx11_source.load(std::memory_order_relaxed) == kDx11SourceOff;
    if ((off || dx11_route.load(std::memory_order_acquire) == kDx11RouteForeign)
        && !said.exchange(true, std::memory_order_relaxed)) {
      RuntimeLock lock(runtime_mutex);
      LogPresent(reshade::log::level::warning,
                 std::string("the Direct3D 11 back buffer is not served: ")
                     + (off ? "DX11Source=off keeps the addon inert"
                            : "the foreign route (DX11Source) serves a third-party"
                              " tool's Direct3D 12 evaluates, which keep the"
                              " Upscaled hook point"));
    }
    return;
  }
  // Outside runtime_mutex: DisplayConfig can block.
  if (const int64_t now_ns = SteadyNowNs();
      now_ns - present_sdr_white_polled_ns.load(std::memory_order_relaxed)
      >= 1'000'000'000) {
    present_sdr_white_polled_ns.store(now_ns, std::memory_order_relaxed);
    present_sdr_white.store(QueryPresentSdrWhite(swapchain), std::memory_order_relaxed);
    float tone_mapper = 0.f;
    float game_nits = 0.f;
    const bool mod_white =
        renodx_mod_loaded.load(std::memory_order_relaxed)
        && configuration::Get(nullptr, "renodx-preset1", "ToneMapType", tone_mapper)
        && tone_mapper != 0.f
        && configuration::Get(nullptr, "renodx-preset1", "ToneMapGameNits", game_nits)
        && game_nits >= 48.f && game_nits <= 10000.f;
    present_mod_white.store(mod_white ? game_nits : 0.f, std::memory_order_relaxed);
  }
  const CallbackScope callback_scope;
  if (!callback_scope) return;
  // From here every present names one terminal.
  if (!deferred) present_frames_seen.fetch_add(1, std::memory_order_relaxed);
  if (!enabled.load()) {
    screenshot::FailRequest("nr_disabled", "enable NR before requesting a comparison");
    CountNrDecline(NrDeclineReason::kNrDisabledEvaluation);
    return;
  }
  if (NrYieldsToForeign()) {
    screenshot::FailRequest("foreign_nr", "another NR implementation owns this frame");
    CountNrDecline(NrDeclineReason::kForeignNr);
    return;
  }
  if (teardown_pending.load(std::memory_order_acquire)) {
    CountNrDecline(NrDeclineReason::kTeardownPending);
    return;
  }
  const uintptr_t back_handle = static_cast<uintptr_t>(backbuffer.handle);
  ID3D12Resource* back = nullptr;
  ID3D11Texture2D* back11 = nullptr;
  uint32_t back_width = 0;
  uint32_t back_height = 0;
  DXGI_FORMAT back_format = DXGI_FORMAT_UNKNOWN;
  bool usable = false;
  if (d3d11) {
    // ReShade does not wrap D3D11 resources: this is the swapchain's buffer
    // 0, which is always the one being presented.
    auto* const resource = reinterpret_cast<ID3D11Resource*>(back_handle);
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    if (resource != nullptr) resource->GetType(&dimension);
    if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
      back11 = static_cast<ID3D11Texture2D*>(resource);
      D3D11_TEXTURE2D_DESC desc = {};
      back11->GetDesc(&desc);
      back_width = desc.Width;
      back_height = desc.Height;
      back_format = desc.Format;
      usable = desc.ArraySize == 1 && desc.SampleDesc.Count == 1;
    }
  } else {
    back = reinterpret_cast<ID3D12Resource*>(back_handle);
    if (back != nullptr) {
      const D3D12_RESOURCE_DESC desc = back->GetDesc();
      back_width = static_cast<uint32_t>(desc.Width);
      back_height = desc.Height;
      back_format = desc.Format;
      usable = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
               && desc.DepthOrArraySize == 1 && desc.SampleDesc.Count == 1;
    }
  }
  const DXGI_FORMAT format = ConcreteResourceFormat(back_format);
  const bool float_format = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  const reshade::api::color_space color_space = swapchain->get_color_space();
  const uint32_t automatic = color_space == reshade::api::color_space::srgb       ? 1u
                             : color_space == reshade::api::color_space::hdr10_pq ? 2u
                             : color_space == reshade::api::color_space::scrgb    ? 3u
                                                                                  : 0u;
  uint32_t encoding = present_encoding.load(std::memory_order_relaxed);
  // A forced encoding this back buffer cannot carry (scRGB needs FP16, HDR10
  // 10-bit or FP16) takes Auto's for this swapchain instead of switching the
  // Present hook point off: Code Vein II v8.5.0-rc1 set scRGB on an HDR10
  // R10G10B10A2 swapchain, and the evaluates fell back to Upscaled.
  if (encoding != 0 && automatic != 0
      && ((encoding == 2 && format != DXGI_FORMAT_R10G10B10A2_UNORM && !float_format)
          || (encoding == 3 && !float_format))) {
    static std::atomic_uint64_t said{0};
    if (const uint64_t shape = (uint64_t{encoding} << 32) | static_cast<uint32_t>(back_format);
        said.exchange(shape, std::memory_order_relaxed) != shape) {
      RuntimeLock lock(runtime_mutex);
      LogPresent(reshade::log::level::warning,
                 "NRPresentEncoding " + std::to_string(encoding)
                     + " cannot be carried by this back buffer (format "
                     + std::to_string(static_cast<uint32_t>(back_format))
                     + "); Auto's encoding " + std::to_string(automatic) + " (colour space "
                     + std::to_string(static_cast<uint32_t>(color_space)) + ") serves it");
    }
    encoding = automatic;
  }
  if (encoding == 0) encoding = automatic;
  PresentTarget target;
  target.ordinary_attempt = owner_attempt;
  target.capture_display = true;
  target.domain = present_restore_scope::Domain::FINAL_PRESENT;
  SnapshotPresentRestoreConfiguration(&target);
  target.swapchain_identity = reinterpret_cast<uintptr_t>(swapchain);
  target.adaptive_output = output;
  target.swapchain_format = back_format;
  target.hdr_color_space = color_space;
  target.d3d11_bridge = d3d11;
  target.dx11_pre_effects = (d3d11 ? dx11_pre_effects : nullptr);
  target.late_composed_bridge = late_bridge;
  if (encoding == 2) {
    target.hdr_mode = 2;
    target.units = {codec::Encoding::Pq, true, 10000.f, true};
    usable = usable && (format == DXGI_FORMAT_R10G10B10A2_UNORM || float_format);
  } else if (encoding == 3) {
    target.hdr_mode = 1;
    target.units = {codec::Encoding::Linear, true, 80.f, false};
    usable = usable && float_format;
  } else {
    usable = usable && encoding == 1;
  }
  if (!usable) {
    screenshot::FailRequest("unsupported_present", "the swapchain format or color space is unsupported");
    CountNrDecline(NrDeclineReason::kPresentFormat);
    if (!present_unusable.exchange(true, std::memory_order_relaxed)) {
      RuntimeLock lock(runtime_mutex);
      LogPresent(reshade::log::level::warning,
                 "the swapchain cannot be served (colour space "
                     + std::to_string(static_cast<uint32_t>(color_space)) + ", format "
                     + std::to_string(static_cast<uint32_t>(back_format))
                     + ", NRPresentEncoding "
                     + std::to_string(present_encoding.load()) + ")");
    }
    return;
  }
  present_sdr_restore_active.store(target.hdr_mode == 0, std::memory_order_relaxed);
  const float mod_white =
      present_white_source.load() == 0u ? present_mod_white.load(std::memory_order_relaxed) : 0.f;
  const char* const white_source = present_white_nits.load() > 0.f ? "NRPresentWhiteNits"
                                   : mod_white > 0.f
                                       ? "the RenoDX mod's Game Brightness ([renodx-preset1]"
                                         " ToneMapGameNits)"
                                   : present_sdr_white.load() > 0.f
                                       ? "the Windows SDR content brightness"
                                       : "NRDiffuseWhiteNits (no Windows SDR level was read)";
  const float white = present_white_nits.load() > 0.f ? present_white_nits.load()
                      : mod_white > 0.f                ? mod_white
                      : present_sdr_white.load() > 0.f ? present_sdr_white.load()
                                                        : diffuse_white_nits.load();
  if (target.hdr_mode != 0) {
    // Both latches move on every HDR present; a line per change of either.
    const bool source_changed =
        present_white_logged.exchange(white_source, std::memory_order_relaxed) != white_source;
    const bool nits_changed =
        present_white_logged_nits.exchange(white, std::memory_order_relaxed) != white;
    if (source_changed || nits_changed) {
      char line[160];
      snprintf(line, sizeof(line), "Present hook point: HDR diffuse white %.0f nits from %s",
               white, white_source);
      Log(reshade::log::level::info, line);
    }
  }
  const uint32_t mode = codec_mode.load();
  target.hdr_codec_mode = mode;
  target.hdr_curve = (FrameDisplayCodec(target, mode)
      ? 1u : (neural_floor_guard.load(std::memory_order_relaxed) ? 2u : 0u));
  target.hdr_white_nits = white;
  target.hdr_white_source = white_source;
  target.hdr_encoding = V6EncodingConstant(target.units);
  target.hdr_dark_gate = V6DarkGate(target.units);
  target.hdr_pedestal_cap = codec::BlackPedestalCap(target.units);
  {
    target.hdr_pedestal = present_hdr_pedestal::Decide(
        target.hdr_pedestal.configuration,
        {.actual_present = true, .hdr_mode = target.hdr_mode, .v6_available = mode != 0u,
         .encoding_valid = (target.hdr_mode == 2 && target.units.encoding == codec::Encoding::Pq)
             || (target.hdr_mode == 1 && target.units.encoding == codec::Encoding::Linear),
         .absolute_units = target.units.absolute, .unit_nits = target.units.unit_nits,
         .display_codec = target.hdr_curve == 1u,
         .legacy_mode = target.hdr_pedestal.legacy_mode,
         .debug_bypass = target.diagnostic.bypass_hdr_pedestal});
  }
  // ProcessInline publishes support after the actual v6 workset is available.
  // Anchored (1) and Display (3) keep their own anchors (FrameCodecDivisor).
  target.divisor = target.hdr_mode != 0 && mode != 1u && mode != 3u
      ? codec::PresentDivisor(target.units, white, paper_white_scale.load(),
                              pq_calibration.load())
      : 0.f;
  target.ui_correction = present_ui_correction.load();

  const auto update_output = [&](PresentStream& stream) {
    stream.output = target.adaptive_output;
    if (stream.device_identity == nullptr) {
      auto* const native_device = reinterpret_cast<IUnknown*>(api_device->get_native());
      stream.device_identity = renodx::utils::directx::NativeIdentity(native_device);
      stream.streamline_identity = StreamlineBaseIdentity(native_device);
    }
    stream.backbuffer_width = back_width;
    stream.backbuffer_height = back_height;
    stream.backbuffer_format = back_format;
    stream.d3d11 = d3d11;
    if (!d3d11) {
      stream.prefg_target = target;
      stream.prefg_target_valid = true;
    }
  };
  if (color_turn == OrdinaryPresentColorTurn::SDK_OUTPUT) {
    // Keep the current format and player settings visible to the next pre-FG
    // input. This callback needs no ordinary resources, NGX turn or GPU work.
    RuntimeLock lock(runtime_mutex);
    auto& stream = present_streams[swapchain];
    update_output(stream);
    stream.native_output_identity = reinterpret_cast<const void*>(swapchain_identity);
    if (stream.native_route_id == 0) {
      stream.native_route_id = ++native_route_serial;
    }
    InvalidatePresentBaseFrames(&stream);
    if (screenshot::WantsFinalPresent()) {
      screenshot::internal::requires_passthrough_frame.store(true, std::memory_order_release);
      RejectNativeFgFinalComparison();
    }
    TracePresentColourBypass("sdk_output");
    CountNrDecline(NrDeclineReason::kPresentPreFg);
    return;
  }

  // A D3D11 immediate context may be protected by the game's recursive
  // device section. The order on both the game and present paths is device
  // section -> NGX turn -> runtime_mutex, including neutral-guide clears.
  std::optional<BridgeDeviceLock> device_lock;
  if (d3d11) {
    PrimeNgxLoaderSymbols(nullptr);
    ID3D11DeviceContext* context = nullptr;
    reinterpret_cast<ID3D11Device*>(api_device->get_native())->GetImmediateContext(&context);
    const NrDeclineReason bridge_ready = EnsureBridgeUp(context);
    if (bridge_ready != kBridgeReady) {
      context->Release();
      CountNrDecline(bridge_ready);
      return;
    }
    device_lock.emplace(context);
    context->Release();
    // A teardown may have finished while Enter waited. Do not initialize
    // DLLs or a replacement device while holding the game's device section.
    if (bridge_state.load(std::memory_order_acquire) != BridgeState::kUp) {
      CountNrDecline(NrDeclineReason::kBridgeDown);
      return;
    }
  }
  // NGX detours take their serial turn before runtime_mutex. Keep that order
  // here too: holding runtime_mutex while waiting for a game's NGX call makes
  // that call wait for us, and the bounded timeout sends an unenhanced frame
  // between enhanced ones (GoWR v8.0.3: gaps=113, ngx_busy=113, slot_timeouts=0).
  std::optional<ngx_serial::PresentTurn> ngx_turn(std::in_place);
  // Optional because Direct3D 11 hands the frame to the bridge, which takes
  // runtime_mutex itself and may bring the bridge up outside it.
  std::optional<RuntimeLock> lock(std::in_place, runtime_mutex);
  // A DLSS evaluate can resume while this present waits for its NGX turn.
  // The selected inline path owns that frame again; do not enhance it twice.
  const auto auto_owner_current = [&] {
    return !auto_fallback || PresentHookServes(false)
        || (auto_fg_fallback_active.load(std::memory_order_relaxed)
            && auto_fg_observation.swapchain == swapchain);
  };
  if (!auto_owner_current()) {
    CountNrDecline(NrDeclineReason::kPresentHook);
    return;
  }
  if (screenshot::WantsFinalPresent()
      && (hook_point.load(std::memory_order_relaxed) != kHookPresent
          || present_prefg_active.load(std::memory_order_relaxed)
          || present_inline_fallback_pending)) {
    // Read fallback provenance under the evaluate's lock, before a resumed
    // present clears present_unusable. The queued image may still have been
    // enhanced by Upscaled fallback even though the selected hook is Present.
    screenshot::internal::requires_passthrough_frame.store(true, std::memory_order_release);
    if (present_fg_multiplier.load(std::memory_order_relaxed) > 1
        || present_prefg_active.load(std::memory_order_relaxed)) {
      // A completed game-frame guide copy does not identify DLSS-G's
      // currently presented frame. It may still contain earlier inline NR.
      // Never call that image NR_OFF or guess at a number of drain frames.
      RejectNativeFgFinalComparison();
      if (hook_point.load(std::memory_order_relaxed) != kHookPresent) {
        CountNrDecline(NrDeclineReason::kScreenshotWait);
        return;
      }
    }
  }
  DrainPresentRetired();
  if (!d3d11) {
    const bool ring_ready = EnsureOrdinaryPresentRing(back, reinterpret_cast<IUnknown*>(api_device->get_native()));
    if (!ring_ready) {
      // A present without its ring cannot run NR, like one whose swapchain
      // cannot be served, and falls back the same way: the evaluates run the
      // Upscaled hook point until a present builds it (PresentTakesEvaluate).
      // Through v8.0.1 it only counted present_format, so NR silently did
      // nothing while the decline text said the evaluates took over.
      CountNrDecline(NrDeclineReason::kPresentFormat);
      present_unusable.store(true, std::memory_order_relaxed);
      return;
    }
  }
  if (present_unusable.exchange(false, std::memory_order_relaxed)) {
    LogPresent(reshade::log::level::info, "the swapchain can be served again");
  }
  PresentStream& stream = present_streams[swapchain];
  update_output(stream);
  // A matching DLSS-G declaration is authoritative. When absent, timing
  // needs two complete, consistent windows; hitches do not change NR's
  // motion contract. Count before ring readiness so busy NR does not lower
  // the measured number of presents per game frame.
  const int64_t now_ns = SteadyNowNs();
  const auto fresh = [&](const PresentGuideSet& set) {
    return !set.standalone_only && set.serial != 0 && set.d3d11 == d3d11
           && (!set.output || set.output == target.adaptive_output)
           && set.device_identity == stream.device_identity
           && PresentAspectMatches(set.output_width, set.output_height, back_width, back_height)
           && (present_generation - set.captured_at <= kPresentGuideMaxAge * stream.fg_multiplier
               || now_ns - set.captured_ns <= kPresentGuideMaxAgeNs);
  };
  if (mixed) {
    if (!d3d11 && ngx_turn->owns()) {
      auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
      renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
      RunMixedPresent(native_queue, queue, stream, back, target);
    } else {
      stream.mixed_capture = 0;
      ResetPresentStreamHistory(&stream);
      mixed_present_status = "present_turn_or_api_unavailable";
    }
    return;
  }
  bool native_passthrough = false;
  bool sdk_worker_owns_output = false;
  if (!d3d11 && fg::native_options::ObservesPresentDecisions()) {
    auto* const object = reinterpret_cast<IUnknown*>(swapchain->get_native());
    const void* const identity = renodx::utils::directx::NativeIdentity(object);
    const void* const base_identity = StreamlineBaseIdentity(object);
    stream.native_output_identity = (base_identity != nullptr ? base_identity : identity);
    if (stream.native_route_id == 0) {
      stream.native_route_id = ++native_route_serial;
    }
    NativePresentInput input;
    if (fg::native_options::IsNativeBaseOnlySource(output)) {
      // The SDK arranged transport for this real source but never ran its
      // native colour producer. Keep the ordinary host writeback turn.
      native_passthrough = true;
    } else if (TakeNativePassthrough(identity, base_identity, deferred, &input)) {
      native_passthrough = true;
      // The current FG invocation can withdraw guides while a recent SR
      // capture still exists. That capture cannot override this decision.
      if (input.identity == stream.native_output_identity && input.owner == &stream
          && input.route_id == stream.native_route_id && input.guides_unavailable
          && diagnostics::GuideMode(target.diagnostic.guides,
                 present_guides.load(std::memory_order_relaxed)) == kPresentGuidesRequired) {
        CountNrDecline(NrDeclineReason::kPresentNoGuides);
        return;
      }
      // A successful FG call may leave its enhanced input for a later real-
      // frame copy. Only this SDK decision's exact, submitted image can avoid
      // a second NR pass; a persistent owner or last frame's buffer cannot.
      if (input.identity == stream.native_output_identity
          && input.owner == &stream && input.route_id == stream.native_route_id
          && input.backbuffer == back && input.marker != nullptr && input.serial != 0) {
        InvalidatePresentBaseFrames(&stream, ordinary_base_frames);
        std::vector<std::pair<FenceRef, uint64_t>> tokens;
        const auto proof = submission::UseSubmissionTokens(input.marker, &tokens);
        const ID3D12Fence* own_fence = nullptr;
        {
          std::shared_lock map(queue_completion_mutex);
          const auto found = queue_completions.find(reinterpret_cast<ID3D12CommandQueue*>(queue->get_native()));
          if (found != queue_completions.end()) {
            own_fence = found->second.fence;
          }
        }
        const bool submitted = proof == submission::UseSubmission::kTokens
            || (proof == submission::UseSubmission::kComplete
                && native_fg_marker.load(std::memory_order_acquire) == input.marker
                && native_fg_result.load(std::memory_order_acquire) == fg::Result::SUBMITTED
                && native_fg_counted_serial.load(std::memory_order_relaxed) == input.serial);
        const bool ordered = submitted
            && std::ranges::all_of(tokens, [own_fence](const auto& token) {
                 const auto completed = token.first->GetCompletedValue();
                 return completed != UINT64_MAX && (token.first.fence == own_fence || completed >= token.second);
               });
        if (ordered) {
          TracePresentColourBypass("native_submitted");
          CountNrDecline(NrDeclineReason::kPresentPreFg);
          return;
        }
        CountNrDecline(NrDeclineReason::kPresentBusy);
        return;
      }
      OnNativePresentPassthrough(&stream);
    } else if (input.decision_id != 0) {
      TracePresentColourBypass("native_decision");
      CountNrDecline(input.phase == fg::native_options::PresentPhase::SDK_HANDLED
          ? NrDeclineReason::kPresentPreFg : NrDeclineReason::kGameEvaluateFailed);
      return;
    } else if (base_identity != nullptr) {
      // ReShade wraps the SL proxy. The SDK has not decided whether this
      // application image will generate frames or go straight to Present.
      native_deferred_present = {.queue = queue, .swapchain = swapchain,
          .identity = base_identity, .route_id = stream.native_route_id, .auto_fallback = auto_fallback};
      // Waiting for a routing decision does not change the produced BB or
      // its source and submission receipts.
      return;
    } else {
      // The SDK owns the physical output even if the producer ran on a
      // different thread or a newer application call completed meanwhile.
      const auto endpoint = reinterpret_cast<uintptr_t>(identity);
      sdk_worker_owns_output = (PresentRequestsNativePreFg()
              && output_framerate::NativeSdkOwnsPhysicalPresent(output, endpoint, backbuffer_identity))
          || output_framerate::ConsumeNativeWorkerPresent(output, endpoint, backbuffer_identity,
              GetCurrentThreadId(), SteadyNowNs());
    }
  }
  if (!native_passthrough && YieldPresentToNativeFg(stream, sdk_worker_owns_output)) {
    InvalidatePresentBaseFrames(&stream);
    if (sdk_worker_owns_output && screenshot::WantsFinalPresent()) {
      screenshot::internal::requires_passthrough_frame.store(true, std::memory_order_release);
      RejectNativeFgFinalComparison();
    }
    return;
  }
  if (!d3d11 && !stream.native_color.writes.empty()
      && stream.native_color.output == output
      && stream.native_color.backbuffer == renodx::utils::directx::NativeIdentity(back)) {
    if (!NativeColourWriteOutstanding(stream.native_color)) {
      stream.native_color = {};
    } else {
      const auto written = NativeColourOrder(stream.native_color);
      if (!PresentColourSuperseded(stream, stream.native_color.guide_serial, written, stream.native_color.backbuffer)) {
        // An issued BB write remains owned after SDK rejection until its
        // original generation proves discard or completes the raw rollback.
        const auto [fence, value] = NativeColourSubmission(stream.native_color);
        const auto completed = (fence.empty() ? UINT64_MAX : fence->GetCompletedValue());
        TracePresentColourBypass("native_outstanding");
        CountNrDecline(stream.native_color.accepted && written.domain != 0 && completed != UINT64_MAX && completed >= value
            ? NrDeclineReason::kPresentPreFg : NrDeclineReason::kPresentBusy);
        return;
      }
    }
  }
  // Only this final-Present route can interpret its own skipped work as a
  // display gap. Native FG's normal bypass above is already served pre-FG.
  struct GapCount {
    bool had_nr = false;
    bool ran = false;
    ~GapCount() {
      if (!ran && had_nr) present_gaps.fetch_add(1, std::memory_order_relaxed);
    }
  } gap{stream.nr_presents != 0};
  if (late_gap_named != nullptr) *late_gap_named = true;
  uint32_t matching_streams = 0;
  uint32_t matching_cadence_streams = 0;
  for (const auto& entry : present_streams) {
    const PresentStream& other = entry.second;
    if (other.device_identity != stream.device_identity || other.d3d11 != d3d11) continue;
    matching_streams += other.backbuffer_width == back_width && other.backbuffer_height == back_height;
    matching_cadence_streams += PresentAspectMatches(
        other.backbuffer_width, other.backbuffer_height, back_width, back_height);
  }
  uint32_t declared_multiplier = 0;
  capability::Input output_environment;
  SetGroupFgEnvironment(&output_environment, target.adaptive_output);
  const bool public_fg_off = native_passthrough || output_environment.fg == capability::Fg::OFF;
  const auto options_changed_ns = native_fg_options_changed_ns.load(std::memory_order_acquire);
  if (!d3d11 && !public_fg_off && present_fg_declaration.multiplier != 0
      && present_fg_declaration.observed_ns > options_changed_ns
      && present_fg_declaration.device == stream.device_identity
      && present_fg_declaration.width == back_width
      && present_fg_declaration.height == back_height
      && (now_ns - present_fg_declaration.observed_ns <= 1'000'000'000
          || present_frames_seen.load(std::memory_order_relaxed)
                 - present_fg_declaration.observed_present
             <= 8 * present_fg_declaration.multiplier)) {
    if (matching_streams == 1) declared_multiplier = present_fg_declaration.multiplier;
  }
  bool changed = false;
  if (!d3d11 && (public_fg_off || (options_changed_ns != 0 && declared_multiplier == 0))) {
    // Public Off overrides old pacing observations. After On, a matching
    // declaration from this options interval must establish FG again.
    changed = stream.fg_multiplier != 1;
    stream.fg_cadence = {};
  } else {
    if (!late_bridge) {
      changed = stream.fg_cadence.Observe(
          now_ns, stream.cadence_captures,
          matching_cadence_streams == 1 && now_ns >= stream.cadence_ambiguous_until_ns
              && std::ranges::any_of(present_guide_sets, fresh),
          declared_multiplier,
          static_cast<::renodx::dlss5::PresentFgSource>(present_fg_source.load(std::memory_order_relaxed)));
    }
  }
  present_cadence.store(stream.fg_cadence.cadence, std::memory_order_relaxed);
  if (changed) {
    const uint32_t multiplier = stream.fg_cadence.multiplier;
    const bool flipped = (multiplier == 1) != (stream.fg_multiplier == 1);
    if (flipped) present_fg_flips.fetch_add(1, std::memory_order_relaxed);
    stream.fg_multiplier = multiplier;
    present_fg_multiplier.store(multiplier, std::memory_order_relaxed);
    std::ostringstream message;
    message.precision(3);
    message << stream.fg_cadence.cadence << " presents per game frame: frame generation "
            << (!flipped         ? "now " + std::to_string(multiplier) + "x"
                : multiplier > 1 ? "detected (" + std::to_string(multiplier) + "x)"
                                 : std::string("no longer detected"))
            << "; source=" << (stream.fg_cadence.declared ? "DLSSG.MultiFrameCount"
                : stream.fg_cadence.source == ::renodx::dlss5::PresentFgSource::kLegacyTiming
                    ? "legacy timing" : "stable timing")
            << "; "
            << (present_prefg_served_ns != 0
                    ? "NR runs once per game frame before frame generation, the"
                      " presents none (NRPresentPreFg)"
                : present_frames.load() == 1
                    ? "NR runs on the first present after each game frame"
                      " (NRPresentFrames=1)"
                : multiplier > 1
                    ? "NR runs on every present with motion scaled by 1/"
                          + std::to_string(multiplier) + " (NRPresentFrames=0)"
                    : "NR runs on every present (NRPresentFrames=0)");
    LogPresent(reshade::log::level::info, message.str());
  }

  // Before frame generation: the frame DLSS-G presents,
  // generated or real, was built from NR's output already, so no NR here and
  // no gap.  After the cadence, so the multiplier stays current for the
  // presents that take over when pre-FG falls back.
  const bool prefg = !native_passthrough && !d3d11 && present_prefg_served_swapchain == swapchain
      && present_prefg_served_ns != 0
      && (now_ns - present_prefg_served_ns <= kPresentPreFgHoldNs
          || present_frames_seen.load(std::memory_order_relaxed) - present_prefg_served_presents
                 <= kPresentPreFgHoldFrames * present_prefg_served_multiplier);
  present_prefg_active.store(prefg, std::memory_order_relaxed);
  if (prefg) {
    {
      std::unique_lock lock(present_restore_effective.mutex);
      present_restore_effective.status = "pre_fg_served_hold";
    }
    InvalidatePresentBaseFrames(&stream);
    gap.ran = !ordinary_base_frames;
    TracePresentColourBypass("native_hold");
    CountNrDecline(NrDeclineReason::kPresentPreFg);
    return;
  }
  // Pre-FG cannot serve frame generation (kPresentPreFgMissFrames): the
  // evaluates run the Upscaled hook point, which DLSS-G interpolates from, so
  // NR here would enhance the real frames twice and the generated ones never.
  if (!d3d11 && present_prefg_upscaled_active.load(std::memory_order_relaxed)
      && (!target.adaptive_output || !present_prefg_upscaled_output || target.adaptive_output == present_prefg_upscaled_output)) {
    PublishPresentRestoreOwner(present_restore_scope::Domain::UPSCALED_FALLBACK,
        present_restore_scope::Reason::INACTIVE_DOMAIN, true, 0, 0, "upscaled_fallback_serves_present_idle");
    InvalidatePresentBaseFrames(&stream);
    gap.ran = !ordinary_base_frames;
    CountNrDecline(NrDeclineReason::kPresentFormat);
    return;
  }

  if (!ngx_turn->owns()) {
    CountNrDecline(NrDeclineReason::kPresentBusy);
    return;
  }
  // Required guides resume on the next source evaluate after adoption.
  // Waiting for them first would leave the private provider selected forever.
  if (!d3d11 && !ResumeOrdinaryPresentLocked(present_ring.slots[0].list, &target, back)) {
    fg::xefg::ObserveOrdinaryPresentSubmission(ordinary_access, {.reason = "runtime_unavailable"});
    return;
  }

  // Direct3D 12 records on the path's own ring; Direct3D 11 on the bridge's.
  // A busy slot is waited for, bounded (kPresentSlotWaitMs), outside
  // runtime_mutex so the game's evaluates never wait behind the GPU.
  PresentSlot* slot = nullptr;
  if (!d3d11) {
    slot = &present_ring.slots[(present_ring.submitted + 1) % kPresentRing];
    uint64_t done = present_ring.fence->GetCompletedValue();
    if (done != UINT64_MAX && done >= slot->value) {
      present_slot_wait_off = false;
    } else if (done != UINT64_MAX && !present_slot_wait_off) {
      present_slot_waits.fetch_add(1, std::memory_order_relaxed);
      // Keep the waited ring's identity alive while other swapchains can
      // rebuild it. Their lists must never be submitted on this queue.
      const FenceRef waited_fence(present_ring.fence);
      bool completed = false;
      if (HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
        if (SUCCEEDED(present_ring.fence->SetEventOnCompletion(slot->value, event))) {
          lock.reset();
          ngx_turn.reset();
          completed = WaitForSingleObject(event, kPresentSlotWaitMs) == WAIT_OBJECT_0;
          ngx_turn.emplace();
          lock.emplace(runtime_mutex);
        }
        CloseHandle(event);
      }
      if (!completed) {
        present_slot_wait_off = true;
        if (present_slot_timeouts.fetch_add(1, std::memory_order_relaxed) == 0) {
          LogPresent(reshade::log::level::warning,
                     "a present command list slot was still on the GPU after "
                         + std::to_string(kPresentSlotWaitMs)
                         + " ms; that present keeps the game's image, and presents"
                           " stop waiting until a slot frees on its own"
                           " (present[slot_timeouts=])");
        }
      }
      // Another present (another swapchain's thread) or a teardown may have
      // moved the ring meanwhile.
      const auto current_stream = present_streams.find(swapchain);
      if (!ngx_turn->owns() || !auto_owner_current()
          || present_ring.fence != waited_fence.fence
          || current_stream == present_streams.end() || &current_stream->second != &stream
          || teardown_pending.load(std::memory_order_acquire) || !enabled.load()) {
        CountNrDecline(NrDeclineReason::kPresentBusy);
        return;
      }
      slot = &present_ring.slots[(present_ring.submitted + 1) % kPresentRing];
      done = present_ring.fence->GetCompletedValue();
    }
    if (done == UINT64_MAX || done < slot->value) {
      CountNrDecline(NrDeclineReason::kPresentBusy);
      return;
    }
  }

  // The newest capture that describes this present: of its API, submitted
  // (D3D12; the immediate context orders a D3D11 one), fresh, and of the
  // back buffer's aspect (an output drawn into a letterbox or composed
  // beside other views would misplace every guide), and orderable: its
  // tokens on the present queue's own tracker fence become queue Waits, its
  // tokens on any other queue's fence must already be complete (Cross-queue
  // captures above).  A queue the tracker has not seen submit yet has no
  // fence, so every token is another queue's.
  auto* native_queue = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
  ClaimedPresentFrame identified;
  // The proof is consumed once, including when Optional cannot use the x2
  // history but can still process this new source on its normal path.
  if (!d3d11 && ordinary_base_frames) {
    renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
    queue->flush_immediate_command_list();
    identified = IdentifyPresentBaseFrame(native_queue, &stream, back, target);
    if (WantsPresentBaseFrames() && !screenshot::WantsFinalPresent()) {
      const auto& source = stream.temporal_source.pair.current;
      const bool optional_application = identified.claim != present_frame_policy::Claim::REPEATED
          && !native_passthrough && !deferred && stream.fg_multiplier == 1
          && stream.temporal_source_new && !stream.temporal_source_pending
          && source.content == temporal_guides::Content::APPLICATION
          && temporal_guides::Known(source) && source.output == output
          && diagnostics::GuideMode(target.diagnostic.guides, present_guides.load()) == kPresentGuidesOptional;
      if (const auto processed = RunPresentBaseFrame(native_queue, queue, slot, stream, back, target,
                                                       identified, optional_application)) {
        gap.ran = *processed;
        return;
      }
    }
  } else {
    InvalidatePresentBaseFrames(&stream);
  }
  const bool comparing_clean_frame = screenshot::WantsFinalPresent()
      && screenshot::internal::requires_passthrough_frame.load(std::memory_order_acquire);
  const uint32_t guides_mode = diagnostics::GuideMode(
      target.diagnostic.guides,
      comparing_clean_frame ? kPresentGuidesRequired : present_guides.load());
  target.guide_mode = guides_mode;
  uint64_t comparison_serial = 0;
  if (comparing_clean_frame) {
    for (const PresentGuideSet& set : present_guide_sets) {
      if (fresh(set)
          && set.comparison_request
                 == screenshot::internal::request_id.load(std::memory_order_acquire)) {
        comparison_serial = std::max(comparison_serial, set.serial);
      }
    }
  }
  // An ordered SR-to-BB proof identifies both the color and its guides.
  // The latest compatible capture is only a fallback for the legacy path.
  auto* guides = identified.guides;
  if (guides_mode == kPresentGuidesNever || guides == nullptr || !fresh(*guides)
      || (comparing_clean_frame && guides->serial != comparison_serial)) {
    identified = {};
    guides = nullptr;
  }
  if (identified.claim != present_frame_policy::Claim::REPEATED) {
    stream.base_frame_clock.complete = false;
  }
  std::vector<std::pair<FenceRef, uint64_t>> waits;
  uint64_t in_flight_serial = 0;
  if (!d3d11 && guides == nullptr && guides_mode != kPresentGuidesNever && !comparing_clean_frame
      && stream.temporal_fg_owner && stream.temporal_source_new && stream.fg_multiplier == 1) {
    renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
    auto* current = SelectStandaloneNativeGuides(stream, back, native_queue, false);
#if defined(NR_NEXUS_DEV_CONTROL)
    GuardHook([&] { TraceDx12GuideDecision(stream, back, native_queue, current, "PresentNR"); });
#endif
    // The final copy was submitted after this private reader. The app has
    // already ordered the two queues; never wait for an unrelated producer.
    if (current != nullptr && current->dx12_ordered_sr_output && !current->native_copy_tail.sealed
        && fresh(*current)) guides = current;
  }
  if (guides == nullptr && guides_mode != kPresentGuidesNever) {
    const ID3D12Fence* own_fence = nullptr;
    if (!d3d11) {
      std::shared_lock map(queue_completion_mutex);
      if (const auto it = queue_completions.find(native_queue); it != queue_completions.end()) {
        own_fence = it->second.fence;
      }
    }
    std::vector<std::pair<FenceRef, uint64_t>> tokens;
    for (PresentGuideSet& set : present_guide_sets) {
      if (!fresh(set) || (guides != nullptr && set.serial < guides->serial)
          || (set.dx12_ordered_sr_output && !set.native_copy_tail.sealed && !comparing_clean_frame)
          || (comparing_clean_frame
              && (comparison_serial == 0 || set.serial != comparison_serial))) {
        continue;
      }
      if (!d3d11) {
        if (submission::UseSubmissionTokens(set.marker, &tokens)
            == submission::UseSubmission::kUnsubmitted) continue;
        if (!set.completed_fence.empty()) {
          tokens.emplace_back(set.completed_fence, set.completed_value);
        }
        if (tokens.empty()) continue;
      }
      bool in_flight = false;
      bool foreign_queue = comparing_clean_frame && set.completed_multiple_queues;
      std::erase_if(tokens, [&](const std::pair<FenceRef, uint64_t>& token) {
        if (token.first.fence == own_fence) return false;
        foreign_queue = true;
        in_flight |= token.first->GetCompletedValue() < token.second;
        return true;
      });
      if (comparing_clean_frame && !d3d11
          && (tokens.empty() || own_fence == nullptr) && !foreign_queue) {
        // Neither a live token nor a retained completion identifies a
        // producer queue. A recording reset without submitting is also
        // "complete" to the lifetime tracker, but cannot prove this image.
        // Keep F5 armed for a newer frame with actual submission evidence.
        continue;
      }
      if (comparing_clean_frame && !d3d11
          && foreign_queue) {
        screenshot::FailRequest("unproven_baseline",
                                "the game frame has no matching presentation-queue proof, so an untouched"
                                " final frame cannot be identified; disable frame generation for F5");
        gap.ran = true;
        CountNrDecline(NrDeclineReason::kScreenshotWait);
        return;
      }
      if (in_flight) {
        in_flight_serial = std::max(in_flight_serial, set.serial);
        continue;
      }
      guides = &set;
      waits = std::move(tokens);
    }
  }
  if (in_flight_serial > (guides != nullptr ? guides->serial : 0)
      && present_guides_in_flight.fetch_add(1, std::memory_order_relaxed) == 0) {
    LogPresent(reshade::log::level::info,
               "the newest guide capture is still in flight on another queue (frame"
               " generation presents on its own queue); presents take the newest"
               " complete capture instead of waiting for it on the GPU, which would"
               " deadlock both queues (present[in_flight=])");
  }
  const bool present_temporal_source = stream.temporal_source_new
      && temporal_guides::Known(stream.temporal_source.pair.current) && stream.fg_multiplier == 1;
  const bool game_pair = !d3d11 && present_temporal_source && stream.temporal_fg_owner && !comparing_clean_frame
      && guides_mode != kPresentGuidesNever && stream.standalone_source.application_color == backbuffer_identity
      && stream.native_input.Matches(stream.temporal_frontend, stream.temporal_epoch,
                                      stream.temporal_source.pair.current.source.sequence)
      && stream.standalone_guides.HasNativePair(stream.temporal_epoch, stream.temporal_source.pair.current.source.sequence);
  if (game_pair) {
    // The game's FG view has already been normalized on this Present queue.
    // An SR capture may have been produced earlier or for a different view.
    guides = nullptr;
    waits.clear();
    target.temporal_native_current = true;
  }
  const bool native_motion_present = guides != nullptr && (d3d11 ? guides->motion11 != nullptr : guides->motion != nullptr);
  const bool native_depth_present = guides != nullptr && (d3d11 ? guides->depth11 != nullptr : guides->depth != nullptr);
  if (guides != nullptr && present_temporal_source) {
    if (d3d11) {
      auto* context = reinterpret_cast<IUnknown*>(queue->get_native());
      const auto source = features.find(guides->source_handle);
      target.temporal_native_current = guides->output == output && guides->sr_sequence != 0
          && (!stream.temporal_fg_owner || guides->dx11_full_sr_output)
          && guides->sr_source.resource == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(back11))
          && guides->sr_context == renodx::utils::directx::NativeIdentity(context)
          && guides->sr_configuration == configuration_generation.load(std::memory_order_relaxed)
          && guides->captured_ns > stream.standalone_source_begin_ns && guides->captured_ns <= stream.application_time_ns
          && source != features.end() && source->second.source_generation == guides->sr_source.generation
          && source->second.sr_sequence == guides->sr_sequence;
      if (guides->dx11_ordered_sr_output && guides->dx11_ordered_motion && guides->dx11_ordered_depth
          && stream.temporal_fg_owner) {
        // The SR output may be an intermediate. Apply the same immediate-
        // context and unique-window selection as the independent FG reader.
        target.temporal_native_current = guides == SelectStandaloneNativeGuides(
            stream, back11, renodx::utils::directx::NativeIdentity(context), true);
      }
    } else {
      renodx::utils::directx::NativeFromReShadeProxy(&native_queue);
      target.temporal_native_current = (!stream.temporal_fg_owner || guides->dx12_full_sr_output)
          && (guides == identified.guides || guides == SelectStandaloneNativeGuides(stream, back, native_queue, false));
    }
  }
  const bool required_guides_ready = game_pair || (comparing_clean_frame ? native_motion_present && native_depth_present
      : native_motion_present && (present_temporal_source ? target.temporal_native_current : native_depth_present));
  if (guides_mode == kPresentGuidesRequired && !required_guides_ready) {
    if (comparing_clean_frame) {
      // In flight on a game's other queue is not proof of an untouched
      // presented source. Keep the request armed until that raw frame's
      // guide copy is ordered, without ever waiting on another queue here.
      gap.ran = true;
      CountNrDecline(NrDeclineReason::kScreenshotWait);
      return;
    }
    fg::xefg::ObserveOrdinaryPresentSubmission(ordinary_access, {.reason = "required_guides_unavailable"});
    CountNrDecline(NrDeclineReason::kPresentNoGuides);
    return;
  }
  if (comparing_clean_frame && guides != nullptr) {
    // Only the accepted request-stamped, presentation-ordered passthrough
    // frame retires the uncertainty from an earlier inline fallback.
    present_inline_fallback_pending = false;
  }
  if (guides_mode == kPresentGuidesOptional && guides != nullptr && stream.fg_multiplier == 1
      && stream.temporal_source_new && identified.guides != guides && guides->serial == stream.consumed_serial) {
    // A previous source's guides are not current merely because the game
    // has stopped updating SR while it presents a new scene or video.
    guides = nullptr;
    waits.clear();
    target.temporal_native_current = false;
  }
  const bool new_frame = guides != nullptr && guides->serial != stream.consumed_serial;
  if (present_frames.load() == 1 && guides != nullptr && !new_frame) {
    gap.ran = true;
    CountNrDecline(NrDeclineReason::kPresentRepeat);
    return;
  }
  if (identified.guides != nullptr) {
    target.base_frame = identified.frame;
    const auto& previous = stream.base_frame_clock.frame;
    if (identified.claim == present_frame_policy::Claim::NEW_FRAME
        && present_frame_policy::NeedsReset(previous, identified.frame, previous.sequence, false, stream.base_history_unbound)) {
      ResetPresentStreamHistory(&stream);
    }
  }

  const auto guide_serial = (guides != nullptr ? guides->serial : 0);
  if (late_bridge && (!d3d11 || guide_serial != late_bridge_guide_serial
      || guides_mode != kPresentGuidesOptional || !fg::xefg::OrdinarySdkInactive(ordinary_access) || auto_fallback)) {
    CountNrDecline(NrDeclineReason::kPresentBusy);
    return;
  }
  const bool direct_host_color = back_format != DXGI_FORMAT_B8G8R8X8_UNORM
      && back_format != DXGI_FORMAT_B8G8R8X8_UNORM_SRGB && back_format != DXGI_FORMAT_B8G8R8X8_TYPELESS;
  if (!stream.temporal_fg_owner && color_turn == OrdinaryPresentColorTurn::PRESENT && d3d11
      && (guide_serial == 0 || direct_host_color) && guides_mode == kPresentGuidesOptional && !auto_fallback
      && hook_point.load(std::memory_order_relaxed) == kHookPresent
      && fg::xefg::OrdinarySdkInactive(ordinary_access) && output && !screenshot::HasPending()) {
    std::scoped_lock phase_lock(overlay_listener_mutex);
    // Only the actual outer runtime can promise a pre-Overlay turn. A
    // control/hidden swapchain on the same device does not establish it.
    if (live_effect_runtimes.size() == 1) {
      auto* runtime = live_effect_runtimes.front();
      const auto generation = effect_runtime_generations.find(runtime);
      if (generation != effect_runtime_generations.end()
          && runtime->get_device() == api_device && runtime->get_command_queue() == queue
          && runtime->get_native() == swapchain->get_native()
          && runtime->get_current_back_buffer_index() == swapchain->get_current_back_buffer_index()
          && runtime->get_current_back_buffer() == backbuffer
          && output_framerate::IsCurrentOutput(output)) {
        late_bridge_presents.push_back({.queue = queue, .swapchain = swapchain, .runtime = runtime,
            .runtime_generation = generation->second, .configuration = configuration_generation.load(),
            .native_swapchain = swapchain->get_native(), .backbuffer = backbuffer,
            .buffer_index = swapchain->get_current_back_buffer_index(), .guide_serial = guide_serial,
            .color_space = color_space, .output = output, .access = ordinary_access, .had_nr = stream.nr_presents != 0});
        gap.ran = true;
        return;
      }
    }
  }
  if (d3d11 && (guides == nullptr || guides->motion11 == nullptr || guides->depth11 == nullptr)) {
    // The same neutral guides on the swapchain's native D3D11 device,
    // cleared to zero once (D3D11 leaves a texture created without data
    // undefined); the bridge copies them into its twins like a capture.
    auto* const device11 = reinterpret_cast<ID3D11Device*>(api_device->get_native());
    for (auto [surface, surface_format] :
         {std::pair{&stream.neutral_motion11, DXGI_FORMAT_R16G16_FLOAT},
          std::pair{&stream.neutral_depth11, DXGI_FORMAT_R32_FLOAT}}) {
      if (*surface != nullptr) {
        D3D11_TEXTURE2D_DESC have = {};
        (*surface)->GetDesc(&have);
        if (have.Width != back_width || have.Height != back_height) ReleaseCom(*surface);
      }
      if (*surface != nullptr) continue;
      D3D11_TEXTURE2D_DESC desc = {};
      desc.Width = back_width;
      desc.Height = back_height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = surface_format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
      ID3D11RenderTargetView* view = nullptr;
      if (FAILED(device11->CreateTexture2D(&desc, nullptr, surface)) || *surface == nullptr
          || FAILED(device11->CreateRenderTargetView(*surface, nullptr, &view))) {
        ReleaseCom(*surface);
        CountNrDecline(NrDeclineReason::kWorksetSetupFailed);
        return;
      }
      ID3D11DeviceContext* context = nullptr;
      device11->GetImmediateContext(&context);
      constexpr float kZero[4] = {};
      context->ClearRenderTargetView(view, kZero);
      context->Release();
      view->Release();
    }
  }
  const auto warm_neutral_contract = (!d3d11 && !game_pair && guides == nullptr
      ? SelectWarmPresentNeutralGuides(&stream, target, ordinary_access.backbuffer,
          reinterpret_cast<uintptr_t>(swapchain), back_width, back_height)
      : std::nullopt);
  target.warm_neutral_guides = warm_neutral_contract.has_value();
  if (!d3d11 && !game_pair && (guides == nullptr || guides->motion == nullptr || guides->depth == nullptr)
      && !target.warm_neutral_guides) {
    // Neutral guides at the back buffer's size: zero-initialized committed
    // textures (no render-target or depth flags), so zero motion and depth
    // 0, which DepthInverted below reads as the far plane.
    for (auto [surface, surface_format, name] :
         {std::tuple{&stream.neutral_motion, DXGI_FORMAT_R16G16_FLOAT,
                     L"" NR_NEXUS_NAME " present neutral motion"},
          std::tuple{&stream.neutral_depth, DXGI_FORMAT_R32_FLOAT,
                     L"" NR_NEXUS_NAME " present neutral depth"}}) {
      if (*surface != nullptr
          && ((*surface)->GetDesc().Width != back_width
              || (*surface)->GetDesc().Height != back_height)) {
        RetirePresentResource(surface);
      }
      if (*surface == nullptr
          && !CreateScratchTexture(present_ring.device, back_width, back_height,
                                   surface_format, D3D12_RESOURCE_FLAG_NONE,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                   surface, name)) {
        CountNrDecline(NrDeclineReason::kWorksetSetupFailed);
        return;
      }
    }
  }
  if ((game_pair || guides != nullptr) != stream.real_guides) {
    stream.real_guides = game_pair || guides != nullptr;
    ResetPresentStreamHistory(&stream, kResetSourceChange);
  }

  ID3D12Resource* motion = (guides != nullptr && guides->motion != nullptr ? guides->motion : stream.neutral_motion);
  ID3D12Resource* depth = (guides != nullptr && guides->depth != nullptr ? guides->depth : stream.neutral_depth);
  if (game_pair) {
    motion = stream.standalone_guides.guides.motion;
    depth = stream.standalone_guides.guides.depth;
  }
  if (target.temporal_native_current && guides != nullptr && guides->dx12_ordered_sr_output
      && !guides->native_copy_tail.sealed && guides->dx12_guide_read != nullptr) {
    motion = guides->dx12_guide_read->motion.Get();
    depth = guides->dx12_guide_read->depth.Get();
  }
  if (target.warm_neutral_guides) {
    motion = stream.warm_neutral_guides.motion;
    depth = stream.warm_neutral_guides.depth;
  }
  ID3D11Texture2D* const motion11 =
      guides != nullptr && guides->motion11 != nullptr ? guides->motion11 : stream.neutral_motion11;
  ID3D11Texture2D* const depth11 = guides != nullptr && guides->depth11 != nullptr ? guides->depth11 : stream.neutral_depth11;
  const FeatureState neutral_contract = [&] {
    FeatureState contract;
    contract.input_width = back_width;
    contract.input_height = back_height;
    contract.has_motion_scale_x = true;
    contract.has_motion_scale_y = true;
    contract.motion_scale_x = static_cast<float>(contract.input_width);
    contract.motion_scale_y = static_cast<float>(contract.input_height);
    contract.create_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    return contract;
  }();
  FeatureState contract = (guides != nullptr ? guides->contract
      : (warm_neutral_contract ? *warm_neutral_contract : neutral_contract));
  if (guides != nullptr && (d3d11 ? guides->motion11 == nullptr : guides->motion == nullptr)) {
    contract.motion_x = contract.motion_y = 0;
    contract.motion_scale_x = static_cast<float>(back_width);
    contract.motion_scale_y = static_cast<float>(back_height);
    contract.has_motion_scale_x = contract.has_motion_scale_y = true;
    contract.create_flags &= ~NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
    contract.create_flags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
  }
  if (guides != nullptr && (d3d11 ? guides->depth11 == nullptr : guides->depth == nullptr)) {
    contract.depth_x = contract.depth_y = 0;
    contract.create_flags |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
  }
  // Optional guides can alternate while a capture is in flight. Keep the two
  // incompatible model contracts resident instead of cold-creating on each
  // transition; their temporal histories still reset on source changes.
  const bool neutral_model = !d3d11 && !game_pair && guides == nullptr && !target.warm_neutral_guides;
  // Every present of a generated run moves 1/multiplier of a game frame.
  const float motion_share = guides != nullptr && present_frames.load() == 0
      ? 1.f / static_cast<float>(stream.fg_multiplier)
      : 1.f;
  target.ordinary_optional_guides = guides_mode == kPresentGuidesOptional && target.ordinary_attempt && output
      && target.domain == present_restore_scope::Domain::FINAL_PRESENT;
  // The game's Reset rides the first present of its frame only.
  bridge::OwnedParameters& block = FillPresentBlock(
      &stream, d3d11 ? static_cast<void*>(back11) : back,
      d3d11 ? static_cast<void*>(motion11) : motion,
      d3d11 ? static_cast<void*>(depth11) : depth, contract, back_width, back_height,
      motion_share, new_frame ? contract.frame_reset : 0, neutral_model,
      guides != nullptr ? guides->source_handle : nullptr, nullptr, target.ordinary_optional_guides);
  target.workset_key = reinterpret_cast<const ID3D12Resource*>(&stream);
  const auto& temporal_pair = stream.temporal_source.pair;
  if (present_temporal_source) {
    target.temporal_source_generation = stream.temporal_epoch;
    target.temporal_source_sequence = temporal_pair.current.source.sequence;
    target.temporal_source_time_ns = stream.application_time_ns;
    target.temporal_visible = temporal_pair.current.region;
    target.temporal_reset = !temporal_pair.continuous || (new_frame && contract.frame_reset != 0);
    stream.temporal_game_reset |= target.temporal_reset;
    target.temporal_fg_consumer = (stream.temporal_fg_owner || stream.temporal_provider_consumer)
        && EffectiveIndependentFgEnabled()
        && stream.temporal_fg_ui.installed_engine != ui::independent_fg_panel::Engine::NVIDIA_VFG;
    target.temporal_xefg_camera = target.temporal_fg_consumer && stream.temporal_frontend != 0
        && stream.temporal_frontend == standalone_xefg_frontend.load(std::memory_order_acquire)
        && !stream.temporal_media_source.associated;
    target.temporal_delivery = &stream.temporal_delivery;
    target.temporal_media_ticket = stream.temporal_media_ticket;
    if (!present_frame_policy::Known(target.base_frame)) {
      const auto group = RequestedStagePlan().At(stage_plan::Stage::PRESENT);
      target.base_frame = temporal_pair.current.source;
      target.base_frame.pass_begin = group.begin;
      target.base_frame.pass_count = group.count;
      target.base_frame.roles = static_cast<uint32_t>(((uint64_t{1} << group.count) - 1) << group.begin);
    }
  }
  target.temporal_native_motion = game_pair || (guides != nullptr && native_motion_present);
  target.temporal_native_depth = game_pair || (guides != nullptr && native_depth_present);
  target.temporal_native_depth_source = game_pair ? stream.standalone_guides.native_depth_source
                                                : (guides != nullptr ? guides->native_depth_source : 0);
  if (d3d11 && target.temporal_native_current && target.temporal_native_motion) {
    // The final color has already been de-jittered. Only the original guide's
    // raster still needs the captured phase; neither NR nor the FG camera changes.
    target.look_native_jitter_uv = LookJitter(guides->contract);
    target.look_native_jitter_unknown = !target.look_native_jitter_uv;
  }
  std::shared_ptr<const StreamlineCameraFrame> dx11_camera;
  uintptr_t dx11_camera_motion = 0, dx11_camera_depth = 0;
  if (d3d11 && target.temporal_fg_consumer && target.temporal_native_motion) {
    const auto* actual_guides = SelectStandaloneNativeGuides(stream, back11,
        renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(queue->get_native())), true);
    if (actual_guides != guides) {
      // A compatible NR capture can predate the actual frame.
      target.temporal_native_depth_source = 0;
    } else if (contract.has_jitter && contract.input_width != 0 && contract.input_height != 0
               && !contract.output_subrects_enabled && contract.output_x == 0 && contract.output_y == 0
               && std::isfinite(contract.jitter_x) && std::isfinite(contract.jitter_y)) {
      // The SR creation declares the output extent. The matching Evaluate
      // supplies the origin and the raster offset of its actual depth.
      const auto created = create_contracts.find(guides->source_handle);
      if (created != create_contracts.end() && created->second.source_generation == contract.source_generation
          && !created->second.output_subrects_enabled && created->second.declared_output_width == back_width
          && created->second.declared_output_height == back_height) {
        target.temporal_native_jitter_uv =
            std::array{contract.jitter_x / contract.input_width, contract.jitter_y / contract.input_height};
        dx11_camera_motion = actual_guides->native_motion_source;
        dx11_camera_depth = actual_guides->native_depth_source;
        if (target.temporal_xefg_camera) dx11_camera = StandaloneStreamlineCamera11(stream, actual_guides);
      }
    }
  }
  target.temporal_native_depth_inverted = (contract.create_flags & NVSDK_NGX_DLSS_Feature_Flags_DepthInverted) != 0;
  target.reusable_dx11_neutral_guides = d3d11 && target.temporal_xefg_camera
      && motion11 != nullptr && motion11 == stream.neutral_motion11
      && depth11 != nullptr && depth11 == stream.neutral_depth11;
  target.guide_serial = (guides != nullptr ? guides->serial : 0u);
  // This route observes SR-to-BB correspondence independently of x2 eligibility.
  if (!d3d11 && ordinary_base_frames && target.hdr_mode == 1
      && target.hdr_color_space == reshade::api::color_space::scrgb) {
    target.depth_matches_color = identified.guides != nullptr && guides == identified.guides;
  }
  target.diagnostic_source_generation = (guides != nullptr ? guides->contract.source_generation : 0);
  target.diagnostic_source_feature = (guides != nullptr ? guides->contract.source_feature : NVSDK_NGX_Feature_Reserved_Unknown);
#if defined(NR_NEXUS_DEV_CONTROL)
  if (sr_output_marker.window.enabled && sr_output_marker.at_present && target.temporal_native_current
      && target.temporal_fg_consumer && guides != nullptr && guides->serial != 0 && guides->sr_sequence != 0
      && guides->sr_source.generation == target.diagnostic_source_generation) {
    target.marker_source = guides->source_handle;
    target.marker_sequence = guides->sr_sequence;
    target.marker_output = guides->sr_source.resource;
    target.marker_motion = guides->native_motion_source;
    target.marker_depth = guides->native_depth_source;
    target.marker_application_color = reinterpret_cast<uintptr_t>(d3d11
        ? renodx::utils::directx::NativeIdentity(back11) : renodx::utils::directx::NativeIdentity(back));
  }
#endif

  // The serial turn was acquired before runtime_mutex, and is held through
  // recording and submission. A GPU slot wait releases both locks so the
  // game's NGX calls remain able to make progress.

  target.independent_resolution_pair = !native_passthrough && !auto_fallback
      && hook_point.load(std::memory_order_relaxed) == kHookPresent && stream.fg_multiplier == 1
      && stack_passes.load(std::memory_order_relaxed) == 2;
  if (d3d11) {
    if (!ResumeOrdinaryPresentLocked()) return;
    // The early producer and the bridge share one actual ordered queue. Pin
    // this receipt across the bridge's lock handoff; it may not be re-read
    // from the stream under a different output/queue generation.
    temporal_backend::client::Delivery early_guides;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> early_queue;
    const auto& early = stream.standalone_dx11_early;
    // A source change suppresses motion on the first early submission, so
    // even a separate Bridge recording of that capture must reset history.
    if (target.temporal_native_current && guides != nullptr && guides->serial != 0
        && early.reset_capture == guides->serial) target.temporal_reset = true;
    const bool captured_pair = target.temporal_native_current && guides != nullptr && guides->serial != 0
        && stream.standalone_guides.native_pair_capture == guides->serial;
    const bool native_color_turn = (early.shared_with_nr || captured_pair) && early.output == output
        && early.source_epoch == target.temporal_source_generation && early.source_sequence == target.temporal_source_sequence
        && early.application_color == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(back11));
    const bool dlaa_color_turn = monitor_attempt && stream.dlaa.owner_attempt == monitor_attempt.serial
        && stream.application_output == output;
    if ((target.reusable_dx11_neutral_guides || stream.standalone_guides.depth_policy.has_value())
        && (native_color_turn || dlaa_color_turn)
        && stream.standalone_guides.HasGuides(target.temporal_source_generation, target.temporal_source_sequence)) {
      early_guides = stream.standalone_guides;
      early_queue = stream.standalone_submission.queue;
      target.early_dx11_guides = &early_guides;
      target.early_dx11_guide_queue = early_queue.Get();
      target.early_dx11_guide_color_space = (native_color_turn ? early.color_space
          : (temporal_pair.current.encoding == temporal_guides::Encoding::PQ     ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
             : temporal_pair.current.encoding == temporal_guides::Encoding::SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                                 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709));
    }
    // The bridge's own run path, with this block for the game's: it takes
    // runtime_mutex itself and may bring the bridge up (DLLs, the Detours
    // transaction), so the lock goes first.  The stream and its block stay
    // put meanwhile: only this swapchain's destroy erases them, never during
    // its present.  The bridge names the terminal from here, and its
    // declines (bridge_down, bridge_busy, bridge_format, ...) are counted
    // and logged as for a game's evaluate.
    const uint64_t serial = guides != nullptr ? guides->serial : 0;
    const NVSDK_NGX_Handle* const handle = stream.Handle();
    lock.reset();
    ID3D11DeviceContext* context = nullptr;
    reinterpret_cast<ID3D11Device*>(api_device->get_native())->GetImmediateContext(&context);
    PresentNrColorWrite written_color;
    temporal_backend::AmdAnalysisUse amd_analysis;
    if (target.temporal_delivery != nullptr || (monitor_attempt && target.domain == present_restore_scope::Domain::FINAL_PRESENT)) {
      target.nr_color_write = &written_color;
    }
    bool delivered = false;
    {
      const EvaluateChainScope chain_scope;
      delivered = RunBridge(context, handle, &block, nullptr, &target, nullptr, &ordinary_access, &amd_analysis);
    }
    context->Release();
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto trace_nr_motion_use = [&] {
      namespace trace = temporal_backend::xefg_stage_timing;
      if (!trace::Enabled() || !target.adaptive_output || target.temporal_source_generation == 0
          || target.temporal_source_sequence == 0) return;
      // Only the delivered branch holds runtime_mutex and may read the publication.
      const auto* guides = (delivered ? target.temporal_delivery : nullptr);
      const auto& receipt = amd_analysis.refinement;
      const bool depth_delivery = guides != nullptr && guides->depth_policy.has_value()
          && guides->HasGuides(target.temporal_source_generation, target.temporal_source_sequence);
      const bool exact = guides != nullptr && guides->context != nullptr && guides->context->native != nullptr
                         && written_color.motion_source == temporal_backend::MotionSourceDx12::AMD_ESTIMATED
                         && guides->HasGuides(target.temporal_source_generation, target.temporal_source_sequence)
                         && receipt.source_generation == target.temporal_source_generation
                         && receipt.source_sequence == target.temporal_source_sequence
                         && receipt.product_id == guides->amd_analysis.refinement.product_id;
      TraceLoggingWrite(trace::Provider(), "AmdFlowDx11NrUse", TraceLoggingLevel(5),
          TraceLoggingUInt64(target.adaptive_output.swapchain, "Output"),
          TraceLoggingUInt64(target.adaptive_output.device, "OutputDevice"),
          TraceLoggingUInt64(target.adaptive_output.view, "OutputView"),
          TraceLoggingUInt64(target.adaptive_output.generation, "OutputGeneration"),
          TraceLoggingUInt64(target.temporal_source_generation, "SourceEpoch"),
          TraceLoggingUInt64(target.temporal_source_sequence, "SourceSequence"),
          TraceLoggingUInt64(exact ? reinterpret_cast<uintptr_t>(guides->context->native) : 0, "Producer"),
          TraceLoggingUInt64(exact ? receipt.product_id : 0, "Product"),
          TraceLoggingUInt64(exact ? reinterpret_cast<uintptr_t>(guides->fence.Get()) : 0, "GuideFence"),
          TraceLoggingUInt64(exact ? guides->value : 0, "GuideValue"),
          TraceLoggingUInt32(static_cast<uint32_t>(written_color.motion_source.value_or(
              temporal_backend::MotionSourceDx12::UNAVAILABLE)), "MotionSource"),
          TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.requested) : 0, "Requested"),
          TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.write_status) : 0, "WriteSeen"),
          TraceLoggingUInt32(exact ? static_cast<uint32_t>(receipt.fallback) : 0, "FallbackSeen"),
          TraceLoggingUInt32(exact ? receipt.grid.width : 0, "GridWidth"),
          TraceLoggingUInt32(exact ? receipt.grid.height : 0, "GridHeight"),
          TraceLoggingUInt32(depth_delivery ? static_cast<uint32_t>(*guides->depth_policy) : UINT32_MAX, "DepthPolicy"),
          TraceLoggingUInt32(depth_delivery ? static_cast<uint32_t>(guides->depth_binding) : 0u, "DepthBinding"),
          TraceLoggingBool(depth_delivery && guides->guides.depth_ready, "DepthReady"),
          TraceLoggingUInt32(written_color.pass_count, "PassCount"),
          TraceLoggingBool(delivered, "Delivered"));
    };
    if (!delivered) {
      trace_nr_motion_use();
    }
#endif
    if (!delivered) return;
    lock.emplace(runtime_mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
    trace_nr_motion_use();
#endif
    if (target.temporal_delivery != nullptr) {
      target.temporal_delivery->edited = written_color.pass_count != 0;
      target.temporal_delivery->nr_workload = written_color.workload;
      if (target.temporal_native_current && target.temporal_native_motion && target.temporal_native_depth
          && target.temporal_native_jitter_uv) {
        target.temporal_delivery->StampNativePair(serial, dx11_camera_motion, dx11_camera_depth,
            target.temporal_source_generation, target.temporal_source_sequence, {contract.jitter_x, contract.jitter_y});
      }
      PublishStandaloneStreamlineCamera(stream, dx11_camera, *target.temporal_delivery, guides,
                                       target.temporal_source_generation, target.temporal_source_sequence);
    }
    RememberOrdinaryMonitorColor(monitor_attempt, target.adaptive_output, written_color, amd_analysis);
    gap.ran = true;
    ++stream.nr_presents;
    if (serial != 0) stream.consumed_serial = serial;
    if (target.temporal_delivery != nullptr && target.temporal_delivery->nr_used_estimated_guides) {
      present_guides_estimated.fetch_add(1, std::memory_order_relaxed);
    } else if (serial != 0) {
      present_guides_real.fetch_add(1, std::memory_order_relaxed);
    } else {
      present_guides_neutral.fetch_add(1, std::memory_order_relaxed);
    }
    return;
  }

  gap.ran = SubmitPresentGroup(native_queue, queue, slot, stream, block, guides, target,
      neutral_model, waits, identified.order.get(), color_turn == OrdinaryPresentColorTurn::DX12_HOST_OVERLAY);
}

inline void OnLateBridgeOverlay(reshade::api::effect_runtime* runtime) {
  const auto found = std::find_if(late_bridge_presents.rbegin(), late_bridge_presents.rend(),
                                  [&](const auto& pending) { return pending.runtime == runtime; });
  if (found == late_bridge_presents.rend()) return;
  const auto pending = *found;
  late_bridge_presents.erase(std::next(found).base());
  bool valid = !shutting_down.load(std::memory_order_acquire)
               && configuration_generation.load() == pending.configuration
               && output_framerate::IsCurrentOutput(pending.output);
  {
    std::scoped_lock lock(overlay_listener_mutex);
    const auto generation = effect_runtime_generations.find(runtime);
    valid = valid && generation != effect_runtime_generations.end()
            && generation->second == pending.runtime_generation;
  }
  if (valid) {
    valid = runtime->get_native() == pending.native_swapchain
            && runtime->get_device() == pending.queue->get_device()
            && runtime->get_command_queue() == pending.queue
            && runtime->get_current_back_buffer_index() == pending.buffer_index
            && runtime->get_current_back_buffer() == pending.backbuffer
            && pending.swapchain->get_native() == pending.native_swapchain
            && pending.swapchain->get_current_back_buffer() == pending.backbuffer
            && pending.swapchain->get_color_space() == pending.color_space
            && fg::xefg::QueryOrdinaryPresent(pending.access.swapchain,
                                              pending.access.backbuffer, pending.output)
                   == pending.access
            && fg::xefg::OrdinarySdkInactive(pending.access);
  }
  bool gap_named = false;
  if (valid) {
    // ReShade's overlay is after public Present callbacks and effects, before UI drawing.
    GuardHook([&] {
      RunPresentPath(pending.queue, pending.swapchain, false, OrdinaryPresentColorTurn::PRE_OVERLAY,
                     &gap_named, nullptr, pending.guide_serial);
    });
  }
  if (!gap_named && pending.had_nr) present_gaps.fetch_add(1, std::memory_order_relaxed);
}

inline void OnOrdinaryBeginEffects(reshade::api::effect_runtime* runtime, reshade::api::command_list*,
                                   reshade::api::resource_view, reshade::api::resource_view) {
  // An add-on can render effects into the current backbuffer from its own
  // public Present callback. This notification does not grant the late color turn.
  GuardHook([&] { ObserveOrdinaryPresentEffects(runtime, true); });
}

inline void OnNativePresentObserved(IDXGISwapChain* swapchain, UINT flags,
                                    fg::native_options::PresentPhase phase) noexcept {
  if ((flags & DXGI_PRESENT_TEST) != 0) return;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (const auto generation = native_ui_alpha_observation::Active(); generation != 0 && !enabled.load()) {
    GuardHook([&] {
      const auto identity = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(swapchain));
      native_ui_alpha_observation::Emit(generation, {{"kind", "sdk_present"},
          {"phase", static_cast<uint32_t>(phase)}, {"sdk_scope_output", identity},
          {"evidence", "CPU_Present_only"}});
    });
  }
#endif
  if (phase == fg::native_options::PresentPhase::SDK_BEGIN) {
    native_passthrough_identity = nullptr;
    native_passthrough_input = {};
    native_sdk_present_input = {.identity = renodx::utils::directx::NativeIdentity(swapchain),
        .decision_id = native_sdk_present_serial.fetch_add(1, std::memory_order_relaxed) + 1};
    return;
  }
  try {
    if (const auto* present = fg::native_options::internal::PresentDecisionScope::publishing) {
      native_tag_source::ExpirePresent(*present);
    }
    const void* const identity = renodx::utils::directx::NativeIdentity(swapchain);
    const auto input = native_sdk_present_input;
    native_sdk_present_input = {};
    const auto pending = native_deferred_present;
    if (pending.identity != identity) {
      // If ReShade is inside SL, its callback has not run yet. Only the
      // upcoming Present of this exact output on this thread may use it.
      native_passthrough_identity = identity;
      native_passthrough_input = input;
      native_passthrough_input.phase = phase;
      return;
    }
    native_deferred_present = {};
    if (phase != fg::native_options::PresentPhase::SDK_FORWARD) {
      TracePresentColourBypass("native_deferred");
      CountNrDecline(phase == fg::native_options::PresentPhase::SDK_HANDLED
          ? NrDeclineReason::kPresentPreFg : NrDeclineReason::kGameEvaluateFailed);
      return;
    }
    {
      RuntimeLock lock(runtime_mutex);
      const auto found = present_streams.find(pending.swapchain);
      if (found == present_streams.end() || found->second.native_route_id != pending.route_id) {
        CountNrDecline(NrDeclineReason::kTeardownPending);
        return;
      }
    }
    // The SDK chose direct presentation. Final NR must distinguish its raw
    // output from an FG input already enhanced during this same decision.
    // This is neither a Present-completion nor a GPU-completion signal.
    native_passthrough_identity = identity;
    native_passthrough_input = input;
    if (!PresentHookServes(false) && !pending.auto_fallback) {
      CountNrDecline(NrDeclineReason::kPresentHook);
    } else {
      RunPresentPath(pending.queue, pending.swapchain, pending.auto_fallback, OrdinaryPresentColorTurn::SDK_FORWARD);
    }
    native_passthrough_identity = nullptr;
    native_passthrough_input = {};
  } catch (...) {
    native_passthrough_identity = nullptr;
    native_passthrough_input = {};
    native_sdk_present_input = {};
    native_deferred_present = {};
    native_fg_result.store(fg::Result::FAILED, std::memory_order_release);
  }
}
