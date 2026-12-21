/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Vulkan (v8.1): the NGX Vulkan exports, observed on the same module copies
// the D3D12 family detours.  dlssnr.hpp includes this file twice: once at
// global scope for the declarations (the Vulkan types the NGX Vulkan header
// needs, then that header), and once inside renodx::addons::dlss5::internal,
// after the D3D11 and Present paths, for the body.
//
// Facts this file depends on (dumpbin /exports, 2026-09-25):
//   - the driver's NGX core (_nvngx.dll, 616.56) and the DLSS plugins
//     (nvngx_dlss.dll, nvngx_dlssd.dll 310.x) export
//     NVSDK_NGX_VULKAN_CreateFeature, _CreateFeature1, _EvaluateFeature and
//     _ReleaseFeature.  NONE exports NVSDK_NGX_VULKAN_EvaluateFeature_C: the
//     SDK's static library implements it on top of _EvaluateFeature, so the
//     four detours below see every Vulkan evaluate;
//   - the signed NR runtime (nvngx_dlssnr.dll 310.8) exports a real Vulkan
//     path: NVSDK_NGX_VULKAN_Init_Ext/_Init_Ext2, _CreateFeature/1,
//     _EvaluateFeature, _ReleaseFeature and the Vulkan requirement queries,
//     and launches its kernels through VK_NVX_binary_import.  Only
//     NVSDK_NGX_VULKAN_Init shares the stub every *_Init export has (RVA
//     0x13F50, FAIL_FeatureNotSupported);
//   - NR's Vulkan Init and extension query need the VkInstance and
//     VkPhysicalDevice, which ReShade's add-on API does not expose. Capture
//     them at Vulkan device creation as well as from NGX Init: NGX may Init
//     before its module is loaded and before the NGX detours can be attached.

#ifndef RENODX_DLSS5_VULKAN_DECLS
#define RENODX_DLSS5_VULKAN_DECLS

// Full locked Khronos definitions are shared with native WSI and interop.
// Keep the driver entry points explicit; the addon does not link the loader.
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include "../../utils/directx.hpp"
#include "temporal/vk_device.hpp"
#include "temporal/vk_borrowed_primary.hpp"
#include "temporal/vk_completion.hpp"
#include "temporal_vulkan_api.hpp"
#include "temporal/vk_generator.hpp"
#include "temporal/vk_present_extensions.hpp"
#include "temporal/vk_native_depth_layout.hpp"
#include "temporal/vk_native_render_pass_depth.hpp"

#include <chrono>
#include <condition_variable>
#include <latch>
#include <numeric>
#include <thread>
#include <nvsdk_ngx_vk.h>

namespace renodx::addons::dlss5::sr {
inline void ServiceVk() noexcept;
inline void ShutdownVk(VkDevice device, bool destroying) noexcept;
}  // namespace renodx::addons::dlss5::sr

#elif !defined(RENODX_DLSS5_VULKAN_BODY)
#define RENODX_DLSS5_VULKAN_BODY

namespace vk {

// ---------------------------------------------------------------------------
// Storage
// ---------------------------------------------------------------------------

// The device whose DLSS evaluate first arms NR. Auxiliary Vulkan device
// initialization must not replace the owner of live runtime/codec objects.
inline std::atomic<VkDevice> game_device{nullptr};
inline std::atomic<reshade::api::device*> game_api_device{nullptr};
// The game's NGX Vulkan Init or requirement query, where NR's own Init and
// the extension check get the instance and physical device from.
inline std::atomic<VkInstance> game_instance{nullptr};
inline std::atomic<VkPhysicalDevice> game_physical_device{nullptr};
inline std::atomic<VkDevice> game_init_device{nullptr};
inline std::mutex context_mutex;
inline std::unordered_map<void*, VkInstance> instances_by_dispatch;
inline std::unordered_map<VkDevice, std::pair<VkInstance, VkPhysicalDevice>> device_contexts;
struct GameSrSession {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  HMODULE core = nullptr;
  uint64_t generation = 0;
};
inline std::unordered_map<VkDevice, GameSrSession> game_sr_sessions;
inline uint64_t game_sr_generation = 0;
inline std::unordered_map<VkDevice, reshade::api::device*> api_devices;
struct CommandList {
  reshade::api::command_list* list;
  reshade::api::device* device;
};
inline std::shared_mutex command_lists_mutex;
inline std::unordered_map<VkCommandBuffer, CommandList> command_lists;
// A command buffer may be submitted again until it is begun anew or freed.
// vkBeginCommandBuffer and destruction are the only proofs available here
// that an old recording cannot use an add-on object again.
inline std::mutex recorded_uses_mutex;
inline std::unordered_map<reshade::api::command_list*, std::vector<uint64_t>> recorded_uses;
inline std::unordered_map<uint64_t, uint32_t> live_recorded_uses;
inline uint64_t next_use_id = 1;  // assigned under runtime_mutex

inline void TrackRecordedUse(reshade::api::command_list* list, uint64_t id) {
  if (id == 0) return;
  std::lock_guard lock(recorded_uses_mutex);
  auto& uses = recorded_uses[list];
  if (std::find(uses.begin(), uses.end(), id) != uses.end()) return;
  uses.push_back(id);
  ++live_recorded_uses[id];
}

inline void ForgetRecordedUses(reshade::api::command_list* list) {
  std::lock_guard lock(recorded_uses_mutex);
  const auto found = recorded_uses.find(list);
  if (found == recorded_uses.end()) return;
  for (const uint64_t id : found->second) {
    const auto use = live_recorded_uses.find(id);
    if (use != live_recorded_uses.end() && --use->second == 0) {
      live_recorded_uses.erase(use);
    }
  }
  recorded_uses.erase(found);
}

inline bool RecordedUseComplete(uint64_t id) {
  if (id == 0) return true;
  std::lock_guard lock(recorded_uses_mutex);
  return live_recorded_uses.find(id) == live_recorded_uses.end();
}

inline constexpr VkImageLayout kLayoutUndefined = static_cast<VkImageLayout>(0);
inline constexpr VkImageLayout kLayoutGeneral = static_cast<VkImageLayout>(1);
inline constexpr VkImageLayout kLayoutReadOnly = static_cast<VkImageLayout>(5);
inline constexpr VkImageLayout kLayoutReadOnlyOptimal = static_cast<VkImageLayout>(1000314000);
// Loader dispatch, never a first-device vkGetDeviceProcAddr function:
// injection must keep dispatching to the command buffer's current device.
inline std::atomic<PFN_vkCmdPipelineBarrier> native_barrier{nullptr};
inline PFN_vkCmdPipelineBarrier real_barrier = nullptr;
inline PFN_vkCmdPipelineBarrier2 real_barrier2 = nullptr;
inline PFN_vkCmdPipelineBarrier2 real_barrier2_khr = nullptr;
inline PFN_vkCmdWaitEvents real_wait_events = nullptr;
inline PFN_vkCmdWaitEvents2 real_wait_events2 = nullptr;
inline PFN_vkCmdWaitEvents2 real_wait_events2_khr = nullptr;
inline detour_guard::Record barrier_records[6];
inline std::mutex barrier_install_mutex;
inline std::atomic_bool barrier_install_attempted{false};
inline bool barrier_install_warned = false;  // barrier_install_mutex
inline std::atomic_uint32_t barrier_observers_resolved{0};
inline std::atomic_uint32_t barrier_observers_attached{0};
inline std::atomic_bool layout_observation_complete{false};

// One slot per detoured module copy, as the D3D12 and D3D11 families have.
// The four entries share NgxSlotGuard's four records in this order.
struct Real {
  void* create = nullptr;
  void* create1 = nullptr;
  void* evaluate = nullptr;
  void* release = nullptr;
};
inline Real slot_real[kMaxNgxSlots];
inline bool slot_used[kMaxNgxSlots] = {};
inline HMODULE slot_module[kMaxNgxSlots] = {};
inline std::atomic_bool slot_noncore[kMaxNgxSlots] = {};
inline NgxSlotGuard slot_guard[kMaxNgxSlots];
inline std::unordered_set<HMODULE> refused_modules;
inline std::unordered_map<HMODULE, NgxHookRetry> failed_modules;
// Copies without a Vulkan evaluate export, checked once per image.
inline std::unordered_map<HMODULE, uint64_t> absent_modules;
inline std::atomic_bool ngx_any_hooked{false};
// Latched for the funnel (ngx_hooked, list_hooks_live) and the telemetry gate.
inline std::atomic_bool ngx_ever_hooked{false};
inline thread_local uint32_t call_depth = 0;

// Entry tallies, the first statement of every wrapper: installed is not
// entered.  The one-shot "entered" lines are the log's witness of the same.
enum Entry : uint32_t { kCreate, kCreate1, kEvaluate, kRelease, kInit, kShutdown, kEntryCount };
inline constexpr const char* kEntryNames[kEntryCount] = {
    "CreateFeature", "CreateFeature1", "EvaluateFeature", "ReleaseFeature", "Init", "Shutdown"};
inline std::atomic_uint64_t entered[kEntryCount] = {};
inline std::atomic_uint32_t logged_entries{0};
inline void Enter(Entry entry) {
  entered[entry].fetch_add(1, std::memory_order_relaxed);
  if ((logged_entries.fetch_or(1u << entry, std::memory_order_relaxed) & (1u << entry)) == 0) {
    Log(reshade::log::level::info,
        std::string("Vulkan NGX hook entered: ") + kEntryNames[entry]);
  }
}

// NR's scratch images for one output of one game DLSS feature, at the
// output's size (NR runs 1:1 on Vulkan).  Created on first use
// (EnsureSurface) and tracked per surface (`state`, ReShade usages), so a
// surface a setting adds mid-stream starts from VK_IMAGE_LAYOUT_UNDEFINED
// while the others keep their layouts.  As D3D12's FinalResources:
//   - original / proxy / neural: the copied output, NR's input and output;
//   - work0 / work_a / work_b (v6 HDR): the linear source and the resolve
//     ping-pong of a pass stack; scale the 1x1 same-frame divisor texel,
//     block_mean the 32x32 pedestal means;
//   - stack0 / stack1 (legacy SDR): the display-encoded ping-pong of a pass
//     stack (the last pass writes the output itself);
//   - look_output and the four half-resolution bands: the look stage's N'
//     and its band surfaces (look_stage.hpp); look_scratch the 1x1 history
//     texel a compose without the temporal filter binds (never read).
enum Surface : uint32_t {
  kOriginal,
  kProxy,
  kNeural,
  kWork0,
  kWorkA,
  kWorkB,
  kScale,
  kBlockMean,
  kStack0,
  kStack1,
  kLookOutput,
  kBandA,
  kBandB,
  kBandMaxA,
  kBandMaxB,
  kLookScratch,
  kLookTagScratch,
  kControlMask,
  kControlMaskDepthRange,
  kSpatialDepth,
  kSpatialMotion,
  kChainRaw,  // Encoded, exact-format local result before the chain history.
  kSurfaceCount,
};
struct GuideSubmitProof;
struct Workset {
  VkImage output = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  reshade::api::format output_format = reshade::api::format::unknown;
  uint32_t model_width = 0, model_height = 0;
  VkQueue spatial_queue = VK_NULL_HANDLE;
  // An unsubmitted recording has not established the layouts it records.
  std::shared_ptr<GuideSubmitProof> spatial_use;
  reshade::api::resource images[kSurfaceCount] = {};
  reshade::api::resource_view views[kSurfaceCount] = {};
  reshade::api::resource_usage state[kSurfaceCount] = {};
  // What the shared v6 policy reads (FrameDisplayCodec, FrameCodecDivisor,
  // MakeV6Constants, ...): the same two fields D3D12's FinalResources has.
  uint8_t hdr_mode = 0;
  codec::SourceUnits units;
  uint64_t snaps = 0;
  // The feed guard's per-workset key (norm_trace::guard_probe).
  uint32_t id = 0;
  uint64_t use_id = 0;
  uint64_t last_used = 0;
  // Recording alone does not authorize reusing the profile on another frame.
  ControlMaskDepthFrame control_mask_depth_frame;
};
inline uint32_t next_workset_id = 0;
inline uint64_t next_workset_use = 1;

// One half of a pass's look history: an RGBA32_UINT storage image at the NR
// size, in GENERAL for its whole life (look_common.hlsli says why an image).
struct LookHistoryImage {
  reshade::api::resource image = {};
  reshade::api::resource_view view = {};
  reshade::api::resource tags = {};
  reshade::api::resource_view tag_view = {};
};
using LookUses = std::vector<std::shared_ptr<GuideSubmitProof>>;

struct RetiredLookHistory {
  LookHistoryImage buffers[2];
  LookUses uses;
};
struct RetiredNrHandle {
  NVSDK_NGX_Handle* handle = nullptr;
  NVSDK_NGX_Parameter* parameters = nullptr;
  uint64_t use_id = 0;
};
struct LookHistoryVk : BasicLookHistory<LookHistoryImage> {
  bool chain_exit = false;
  VkQueue queue = VK_NULL_HANDLE;
  std::shared_ptr<GuideSubmitProof> initializer;
  LookUses uses;
};

// The game's Vulkan NGX features: feature id and create flags per handle,
// and for a DLSS/DLSSD feature the NR state that rides its evaluates.
struct Feature {
  NVSDK_NGX_Feature id = NVSDK_NGX_Feature_Reserved_Unknown;
  uint32_t create_flags = 0;
  reshade::api::device* device = nullptr;
  std::vector<Workset> worksets;
  std::vector<Workset> retired_worksets;
  // NR feature 18 per stack pass (NRPasses), created at the output size
  // below; a size change retires the old handles into `retired_nr`.
  NrFeatureSlot slots[kMaxNrPasses];
  uint32_t nr_width = 0;
  uint32_t nr_height = 0;
  uint8_t nr_hdr_mode = 0;
  uint64_t configuration = 0;
  VkQueue spatial_queue = VK_NULL_HANDLE;
  std::shared_ptr<GuideSubmitProof> spatial_create;
  struct SpatialObservation {
    uint64_t sequence;
    temporal_guides::Rect region;
    std::array<float, 2> jitter;
    std::shared_ptr<GuideSubmitProof> submission;
    foveated_nr::LayoutSettings layout;
  };
  std::optional<SpatialObservation> spatial_previous;
  std::vector<RetiredNrHandle> retired_nr;
  uint64_t nr_use[kMaxNrPasses] = {};
  // Each pass's look history (the D3D12 slot's look_history). Replaced pairs
  // wait until every command buffer that recorded them is reset or freed.
  LookHistoryVk look_history[kMaxNrPasses];
  std::vector<RetiredLookHistory> retired_history;
  std::shared_ptr<GuideSubmitProof> look_submit;
  std::shared_ptr<look::ColorDelivery> look_delivery;
  // The stream's v6 state, as D3D12 keeps it per game feature: `ngx` carries
  // the feed decision (SelectFeed) and the governor's NormStream (ngx.norm);
  // `commit` is the stream's committed divisor texel, shared by all of its
  // worksets like D3D12's NormStream::commit, cleared once when created.
  FeatureState ngx;
  reshade::api::resource commit = {};
  reshade::api::resource_view commit_view = {};
  bool commit_cleared = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool sr_create_flags_known = false;
#endif
};
inline std::unordered_map<const NVSDK_NGX_Handle*, Feature> features;
inline std::vector<Feature> released_features;  // runtime_mutex
inline std::atomic_bool released_features_pending{false};
inline uint64_t source_generation = 0;  // runtime_mutex

// A Vulkan command buffer may be begun again or freed only when it is not
// pending. That lifecycle event is the completion/discard proof for its
// readback copies; elapsed frames and a changed sentinel are not GPU fences.
// Pending slots are never read or overwritten. The sentinel distinguishes
// a completed copy from an abandoned recording only AFTER that proof.
struct ScaleSample {
  bool recorded = false;
  bool guarded = false;
  uint32_t workset = 0;
  reshade::api::command_list* recording = nullptr;
  bool retired = false;
};
inline std::mutex scale_samples_mutex;
inline reshade::api::resource scale_readback = {};
inline float* scale_mapped = nullptr;
inline ScaleSample scale_samples[norm_trace::guard_probe::kSlots];
inline uint32_t scale_head = 0;
inline uint64_t scale_calls = 0;
inline std::atomic<float> divisor_last{0.f};
inline std::atomic_uint64_t divisor_reads{0};
inline std::atomic_uint64_t divisor_lost{0};

inline void RetireScaleSamples(reshade::api::command_list* cmd_list) {
  std::lock_guard lock(scale_samples_mutex);
  for (ScaleSample& sample : scale_samples) {
    if (sample.recorded && sample.recording == cmd_list) sample.retired = true;
  }
}

inline std::atomic_uint64_t dlss_evaluates{0};
inline std::atomic_uint64_t owner_mismatches{0};
// NRHookPoint=Present on Vulkan: evaluates served at the Upscaled hook point
// instead (PresentHookServes is false in a Vulkan session).
inline std::atomic_uint64_t present_fallback{0};
// The evaluates a DX11 bridge add-on re-issues on Direct3D 12 pass through
// (HookedEvaluate) while that path runs NR; the first 4 changes are logged.
// nr_off_seen_ns: SteadyNowNs of the last evaluate here with NR switched
// off, which restarts the grace window a re-enabled D3D12 path warms up in.
inline std::atomic_bool bridge_yielding{false};
inline std::atomic_uint32_t bridge_yield_changes{0};
inline std::atomic_int64_t nr_off_seen_ns{0};
// The NR runtime's device-extension requirement for feature 18 against the
// game's device: 0 unchecked, 1 satisfied or not checkable, 2 missing.
inline std::atomic_uint8_t extension_state{0};

// ---------------------------------------------------------------------------
// The game's NGX Vulkan Init and requirement queries (instance capture)
// ---------------------------------------------------------------------------

using InitFn = NVSDK_NGX_Result(NVSDK_CONV*)(
    unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice,
    NVSDK_NGX_Version);
using InitExtFn = NVSDK_NGX_Result(NVSDK_CONV*)(
    unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice,
    NVSDK_NGX_Version, const NVSDK_NGX_Parameter*);
using InitExt2Fn = NVSDK_NGX_Result(NVSDK_CONV*)(
    unsigned long long, const wchar_t*, VkInstance, VkPhysicalDevice, VkDevice,
    PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, NVSDK_NGX_Version,
    const NVSDK_NGX_Parameter*);
// The exported ABI is nvsdk_ngx_vk.h's NGX_SNIPPET_BUILD block (the C
// declarations, copied above): what NGX modules export, which differs from
// the application-side Init the SDK's static library implements.  That block
// is compiled out of an application build, hence the local types.
//
// The core's NVSDK_NGX_VULKAN_Init_ProjectID and _Init_ProjectID_Ext exports
// have no header declaration.  The SDK's static library
// (nvsdk_ngx_s.lib, NVSDK_NGX_VULKAN_Init_with_ProjectID, dumpbin /disasm
// 2026-09-25) calls _Init_ProjectID_Ext when the core exports it, else
// _Init_ProjectID when the application passed no vkGet*ProcAddr, with these
// arguments in this order (the header's Init_with_ProjectID arguments, with
// the SDK version moved before the feature info):
//   _Ext: ProjectId, EngineType, EngineVersion, DataPath, Instance, PD,
//         Device, GIPA, GDPA, SDKVersion, FeatureInfo
//   base: ProjectId, EngineType, EngineVersion, DataPath, Instance, PD,
//         Device, SDKVersion, FeatureInfo
// Every application that initializes NGX by project id (Streamline titles
// among them) reaches the core through one of the two.
using InitProjectFn = NVSDK_NGX_Result(NVSDK_CONV*)(
    const char*, NVSDK_NGX_EngineType, const char*, const wchar_t*, VkInstance,
    VkPhysicalDevice, VkDevice, NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo*);
using InitProjectExtFn = NVSDK_NGX_Result(NVSDK_CONV*)(
    const char*, NVSDK_NGX_EngineType, const char*, const wchar_t*, VkInstance,
    VkPhysicalDevice, VkDevice, PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr,
    NVSDK_NGX_Version, const NVSDK_NGX_FeatureCommonInfo*);
using RequirementsFn = decltype(&NVSDK_NGX_VULKAN_GetFeatureRequirements);

inline InitFn real_init = nullptr;
inline InitExtFn real_init_ext = nullptr;
inline InitExt2Fn real_init_ext2 = nullptr;
inline InitProjectFn real_init_project = nullptr;
inline InitProjectExtFn real_init_project_ext = nullptr;
inline RequirementsFn real_requirements = nullptr;
// nvsdk_ngx_vk.h declares _Shutdown(void) only under
// NGX_ENABLE_DEPRECATED_SHUTDOWN; the core still exports it.
using ShutdownVoidFn = NVSDK_NGX_Result(NVSDK_CONV*)();
using ShutdownDeviceFn = decltype(&NVSDK_NGX_VULKAN_Shutdown1);
// The SDK and a feature DLL accept just the device. On the SDK-to-Core
// boundary the wrapper also passes storage for the remaining instance
// count. Only forward that pointer, never manufacture it or read it here.
using CoreShutdownDeviceFn = NVSDK_NGX_Result(NVSDK_CONV*)(VkDevice, unsigned int*);
inline ShutdownVoidFn real_shutdown = nullptr;
inline CoreShutdownDeviceFn real_core_shutdown1 = nullptr;
inline detour_guard::Record init_records[8];
inline std::atomic<HMODULE> init_hooked_core{nullptr};
inline std::atomic<HMODULE> fully_observed_sr_init_core{nullptr};
inline std::atomic<HMODULE> fully_observed_sr_core{nullptr};
inline uint64_t init_hooked_image = 0;

inline void NoteInstance(VkInstance instance, VkPhysicalDevice physical, VkDevice device) {
  if (instance == nullptr || physical == nullptr) return;
  const bool first = game_instance.exchange(instance, std::memory_order_relaxed) == nullptr;
  game_physical_device.store(physical, std::memory_order_relaxed);
  if (device != nullptr) {
    game_init_device.store(device, std::memory_order_relaxed);
    std::lock_guard lock(context_mutex);
    device_contexts[device] = {instance, physical};
  }
  if (first) {
    Log(reshade::log::level::info,
        "Vulkan instance and physical device captured for NR's own Vulkan Init");
  }
}

// ReShade loads add-ons inside vkCreateInstance, before returning the first
// instance. Its public device API exposes VkDevice but not its instance or
// physical device. The layer's proc lookup sees the instance after creation;
// its vkCreateDevice sees the matching physical device. ReShade itself pairs
// them by the loader dispatch key, so the same association works even when a
// game creates more than one Vulkan instance/device (RDR2 does).
inline PFN_vkGetInstanceProcAddr real_layer_gipa = nullptr;
// The add-on intentionally declares only the Vulkan ABI it needs, to avoid
// pulling a second Vulkan header in beside the NGX SDK's declarations.
using LayerCreateDeviceFn = int32_t(VKAPI_PTR*)(
    VkPhysicalDevice, const void*, const void*, VkDevice*);
inline LayerCreateDeviceFn real_layer_create_device = nullptr;
inline detour_guard::Record context_records[2];
inline bool context_hooks_installed = false;
inline PFN_vkVoidFunction VKAPI_CALL HookedLayerGipa(VkInstance instance, const char* name) {
  if (instance != nullptr) {
    std::lock_guard lock(context_mutex);
    instances_by_dispatch[*reinterpret_cast<void**>(instance)] = instance;
  }
  return real_layer_gipa(instance, name);
}

inline bool VulkanFgRequested() noexcept {
  const auto engine = independent_fg_startup_engine.load(std::memory_order_acquire);
  if (engine == kNvidiaVfgEngine) return false;
  return engine == kDlssMfgEngine
      ? fg::input::route.Selected() == fg::input::Source::NEXUS && IndependentFgEnabledForEngine(engine)
      : EstimatedIndependentFgEnabled();
}

inline bool VulkanFgGuidesRequested() noexcept {
  return VulkanFgRequested() && !UsesVfgGenerator(independent_fg_startup_engine.load(std::memory_order_acquire));
}

struct VulkanOutput {
  bool dxgi = false;
  bool fg = false;
  bool video = false;

  temporal::vulkan::PresentationQueues Queues() const noexcept {
    using Queues = temporal::vulkan::PresentationQueues;
    if (dxgi) return Queues::ACQUIRE;
    return (fg ? Queues::PRESENT_AND_ACQUIRE : Queues::NONE);
  }
};

inline VulkanOutput RequestedVulkanOutput() noexcept {
  const bool fg = VulkanFgRequested();
  const bool video = sr::video::Requested();
  // The native FidelityFX presenter owns its own WSI images. Only the DXGI
  // bridge can hand the final application color to the video frontend.
  const bool dxgi = (fg ? independent_fg_startup_engine.load(std::memory_order_acquire) == kDlssMfgEngine
                        : video);
  return {.dxgi = dxgi, .fg = fg, .video = dxgi && video};
}

#include "temporal/vk_wsi.hpp"

struct DlaaApplicationCreation {
  DlaaLoaderContext loader;
  VkPhysicalDeviceIDProperties adapter{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
  std::vector<std::string> extensions;
  temporal::vulkan::DlaaDeviceAvailability availability = temporal::vulkan::DlaaDeviceAvailability::DISCOVERY_UNAVAILABLE;
  std::shared_ptr<NativeWsiDevice> matched_owner;
};

inline std::unordered_map<VkPhysicalDevice, VkInstance> dlaa_loader_instances;  // context_mutex
inline thread_local DlaaApplicationCreation* dlaa_application_creation = nullptr;
inline PFN_vkGetInstanceProcAddr dlaa_loader_gipa = nullptr;
inline PFN_vkEnumeratePhysicalDevices real_loader_enumerate_physical = nullptr;
inline PFN_vkEnumeratePhysicalDeviceGroups real_loader_enumerate_groups = nullptr;
inline PFN_vkCreateDevice real_loader_create_device = nullptr;
inline PFN_vkDestroyDevice real_loader_destroy_device = nullptr;
inline PFN_vkDestroyInstance real_loader_destroy_instance = nullptr;
inline detour_guard::Record dlaa_loader_records[5];
inline std::atomic_bool dlaa_loader_hooks_installed{false};

// The destroy hook is registered with device discovery; its implementation
// follows the window and SDK session owners that must retire before the loader.
inline void VKAPI_CALL HookedDlaaLoaderDestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator);

inline bool DlaaPhysicalProperties(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical,
                                   VkPhysicalDeviceIDProperties* identity, VkPhysicalDeviceProperties* properties) {
  auto find = gipa(instance, "vkGetPhysicalDeviceProperties2");
  if (find == nullptr && gipa(instance, "vkGetPhysicalDeviceExternalBufferPropertiesKHR") != nullptr) {
    find = gipa(instance, "vkGetPhysicalDeviceProperties2KHR");
  }
  if (find == nullptr) return false;
  VkPhysicalDeviceProperties2 result{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = identity};
  reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(find)(physical, &result);
  *properties = result.properties;
  const auto nonzero = [](uint8_t value) { return value != 0; };
  return std::ranges::any_of(identity->deviceUUID, nonzero) && std::ranges::any_of(identity->driverUUID, nonzero);
}

inline void NoteDlaaLoaderPhysicalDevices(VkInstance instance, std::span<const VkPhysicalDevice> devices) {
  std::lock_guard lock(context_mutex);
  for (const auto physical : devices) {
    if (physical == VK_NULL_HANDLE) continue;
    dlaa_loader_instances.insert_or_assign(physical, instance);
  }
}

inline VkResult VKAPI_CALL HookedDlaaLoaderEnumeratePhysical(
    VkInstance instance, uint32_t* count, VkPhysicalDevice* devices) {
  const auto result = real_loader_enumerate_physical(instance, count, devices);
  if (count != nullptr && devices != nullptr && (result == VK_SUCCESS || result == VK_INCOMPLETE)) {
    GuardHook([&] { NoteDlaaLoaderPhysicalDevices(instance, {devices, *count}); });
  }
  return result;
}

inline VkResult VKAPI_CALL HookedDlaaLoaderEnumerateGroups(
    VkInstance instance, uint32_t* count, VkPhysicalDeviceGroupProperties* groups) {
  const auto result = real_loader_enumerate_groups(instance, count, groups);
  if (count != nullptr && groups != nullptr && (result == VK_SUCCESS || result == VK_INCOMPLETE)) {
    GuardHook([&] {
      for (uint32_t index = 0; index < *count; ++index) {
        const auto& group = groups[index];
        if (group.physicalDeviceCount <= std::size(group.physicalDevices)) {
          NoteDlaaLoaderPhysicalDevices(instance, {group.physicalDevices, group.physicalDeviceCount});
        }
      }
    });
  }
  return result;
}

inline void VKAPI_CALL HookedDlaaLoaderDestroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator) {
  if (instance != VK_NULL_HANDLE) {
    std::lock_guard lock(context_mutex);
    std::erase_if(dlaa_loader_instances, [instance](const auto& entry) { return entry.second == instance; });
    surface_windows.erase(instance);
  }
  real_loader_destroy_instance(instance, allocator);
}

inline bool NeedsSuperSamplingDevice() {
  return EffectiveNativeDlaaEnabled() || sr::enabled.load(std::memory_order_relaxed);
}

inline VkResult VKAPI_CALL HookedDlaaLoaderCreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                                      const VkAllocationCallbacks* allocator, VkDevice* output) {
  if (!dlaa_loader_hooks_installed.load(std::memory_order_acquire) || !NeedsSuperSamplingDevice()
      || !hooks_enabled.load(std::memory_order_relaxed) || info == nullptr || physical == VK_NULL_HANDLE) {
    return real_loader_create_device(physical, info, allocator, output);
  }
  DlaaApplicationCreation creation;
  {
    std::lock_guard lock(context_mutex);
    if (const auto found = dlaa_loader_instances.find(physical); found != dlaa_loader_instances.end()) {
      creation.loader = {.instance = found->second, .physical = physical, .get_instance_proc = dlaa_loader_gipa};
    }
  }
  using Availability = temporal::vulkan::DlaaDeviceAvailability;
  if (creation.loader.instance != VK_NULL_HANDLE) {
    GuardHook([&] {
      VkPhysicalDeviceProperties properties{};
      if (!DlaaPhysicalProperties(dlaa_loader_gipa, creation.loader.instance, physical, &creation.adapter, &properties)) return;
      if (properties.vendorID != 0x10DE) {
        creation.availability = Availability::UNAVAILABLE;
        return;
      }
      // The app-facing handle is still valid here, and the public loader has
      // not entered its CreateDevice lock or unwrapped the physical device.
      const auto& directory = AddonDirectory();
      sr::RuntimePaths paths(directory);
      const NVSDK_NGX_FeatureCommonInfo common{.PathListInfo = paths.Info()};
      const auto status = native_dlaa::QueryExtensionsVk(native_dlaa::ApiVk::Sdk(), directory.c_str(),
          creation.loader.instance, physical, &creation.extensions, &common);
      if (status.result == native_dlaa::ResultVk::READY) {
        creation.availability = Availability::READY;
      }
    });
  }
  const auto previous = std::exchange(dlaa_application_creation, &creation);
  const auto restore = [previous](DlaaApplicationCreation*) { dlaa_application_creation = previous; };
  const std::unique_ptr<DlaaApplicationCreation, decltype(restore)> scope(&creation, restore);
  const auto result = real_loader_create_device(physical, info, allocator, output);
  if (result == VK_SUCCESS && creation.matched_owner != nullptr && output != nullptr
      && *output == creation.matched_owner->dispatch.device) {
    // An application that uses only FFX or XeSS will not supply an NGX Init
    // later. Inline NR needs the loader's physical handle, not the unwrapped
    // layer handle used by the private presentation dispatch.
    NoteInstance(creation.loader.instance, creation.loader.physical, *output);
    creation.matched_owner->sr_loader_ready.store(true, std::memory_order_release);
  }
  return result;
}

inline const detour_guard::Hook kDlaaLoaderHooks[] = {
    {"vkEnumeratePhysicalDevices", reinterpret_cast<void**>(&real_loader_enumerate_physical),
     reinterpret_cast<void*>(&HookedDlaaLoaderEnumeratePhysical), &dlaa_loader_records[0]},
    {"vkEnumeratePhysicalDeviceGroups", reinterpret_cast<void**>(&real_loader_enumerate_groups),
     reinterpret_cast<void*>(&HookedDlaaLoaderEnumerateGroups), &dlaa_loader_records[1]},
    {"vkCreateDevice", reinterpret_cast<void**>(&real_loader_create_device),
     reinterpret_cast<void*>(&HookedDlaaLoaderCreateDevice), &dlaa_loader_records[2]},
    {"vkDestroyDevice", reinterpret_cast<void**>(&real_loader_destroy_device),
     reinterpret_cast<void*>(&HookedDlaaLoaderDestroyDevice), &dlaa_loader_records[3]},
    {"vkDestroyInstance", reinterpret_cast<void**>(&real_loader_destroy_instance),
     reinterpret_cast<void*>(&HookedDlaaLoaderDestroyInstance), &dlaa_loader_records[4]},
};

inline void* InstallNativeWsiEntry(const char* name, void* entry, bool* observed = nullptr) {
  if (observed != nullptr) *observed = false;
  if (entry == nullptr) return nullptr;
  std::unique_lock lock(native_wsi_mutex);
  const auto found = std::ranges::find_if(native_wsi_hooks, [&](const auto& current) {
    return current->record.target == entry;
  });
  if (found != native_wsi_hooks.end()) {
    // Core/KHR aliases with identical function bodies share one trampoline.
    // The driver may also return a common implementation for both spellings.
    if (observed != nullptr) {
      const std::string_view requested(name);
      const std::string_view installed((*found)->name);
      const auto family = [](std::string_view symbol) {
        if (symbol.ends_with("KHR")) symbol.remove_suffix(3);
        return symbol;
      };
      *observed = family(requested) == family(installed);
    }
    return (*found)->original;
  }
  const size_t slot = static_cast<size_t>(std::ranges::count_if(native_wsi_hooks, [name](const auto& entry) {
    return entry->name == name;
  }));
  void* callback = NativeWsiCallback(name, slot, std::make_index_sequence<MAX_NATIVE_WSI_IMPLEMENTATIONS>{});
  if (callback == nullptr) return entry;
  auto current = std::make_unique<NativeWsiHook>();
  current->name = name;
  current->slot = slot;
  current->original = entry;
  current->callback = callback;
  const detour_guard::Hook request{name, &current->original, callback, &current->record};
  size_t failed = 0;
  if (detour_guard::AttachAll(std::span{&request, 1}, &failed) != 1) return entry;
  entry = current->original;
  native_wsi_hooks.push_back(std::move(current));
  if (observed != nullptr) *observed = true;
  return entry;
}

inline int32_t VKAPI_CALL HookedLayerCreateDevice(
    VkPhysicalDevice physical, const void* info, const void* allocator, VkDevice* out) {
  VkInstance instance = nullptr;
  if (physical != nullptr) {
    std::lock_guard lock(context_mutex);
    if (const auto found = instances_by_dispatch.find(*reinterpret_cast<void**>(physical));
        found != instances_by_dispatch.end()) instance = found->second;
  }
  if (info == nullptr) return real_layer_create_device(physical, info, allocator, out);
  const auto& original = *static_cast<const VkDeviceCreateInfo*>(info);
  // ReShade advances this link while forwarding CreateDevice. Capture both
  // next-layer functions before that mutation, not from a later loader query.
  const auto* link = temporal::vulkan::NextDeviceLink(original);
  const auto instance_proc = (link != nullptr ? link->pfnNextGetInstanceProcAddr : nullptr);
  const auto device_proc = (link != nullptr ? link->pfnNextGetDeviceProcAddr : nullptr);
  const auto set_loader_data = temporal::vulkan::DeviceLoaderDataCallback(original);
  const auto reserve = RequestedVulkanOutput().Queues();
  bool timeline_available = false;
  std::vector<std::string> required{"VK_KHR_external_memory_win32", "VK_KHR_external_semaphore_win32"};
  std::vector<VkExtensionProperties> available;
  std::vector<VkQueueFamilyProperties> families;
  std::span<const std::string> dlaa_extensions;
  auto* const application_creation = dlaa_application_creation;
  using Dlaa = temporal::vulkan::DlaaDeviceAvailability;
  auto dlaa = (hooks_enabled.load(std::memory_order_relaxed) && NeedsSuperSamplingDevice()
      ? Dlaa::DISCOVERY_UNAVAILABLE : Dlaa::NOT_REQUESTED);
  if (instance_proc != nullptr && instance != VK_NULL_HANDLE) {
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        instance_proc(instance, "vkEnumerateDeviceExtensionProperties"));
    uint32_t count = 0;
    if (enumerate != nullptr && enumerate(physical, nullptr, &count, nullptr) == VK_SUCCESS) {
      available.resize(count);
      if (enumerate(physical, nullptr, &count, available.data()) != VK_SUCCESS) available.clear();
    }
    if (dlaa == Dlaa::DISCOVERY_UNAVAILABLE && application_creation != nullptr
        && application_creation->availability != Dlaa::DISCOVERY_UNAVAILABLE) {
      // The synchronous public CreateDevice wrapper provides provenance.
      // Legal next-layer properties additionally confirm that the selected
      // adapter was not redirected inside the loader's layer chain.
      VkPhysicalDeviceIDProperties identity{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
      VkPhysicalDeviceProperties properties{};
      if (DlaaPhysicalProperties(instance_proc, instance, physical, &identity, &properties)
          && std::ranges::equal(identity.deviceUUID, application_creation->adapter.deviceUUID)
          && std::ranges::equal(identity.driverUUID, application_creation->adapter.driverUUID)) {
        dlaa = application_creation->availability;
        dlaa_extensions = application_creation->extensions;
      }
    }
    // Feature 18's extension request is made while the device can still enable
    // it. No-SR applications never have to reach a DLSS Evaluate to discover it.
    PreloadNrRuntime(nullptr, /*for_vulkan=*/true);
    const auto& symbols = NgxLoaderView();
    const auto query = (symbols.nr_ready
        ? reinterpret_cast<decltype(&NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements)>(
            GetProcAddress(symbols.nr_module, "NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements")) : nullptr);
    if (query != nullptr) {
      NVSDK_NGX_FeatureDiscoveryInfo feature{};
      feature.SDKVersion = NVSDK_NGX_Version_API;
      feature.FeatureID = kFeatureDlssNr;
      feature.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Application_Id;
      feature.Identifier.v.ApplicationId = kDirectApplicationId;
      const auto directory = AddonDirectory();
      feature.ApplicationDataPath = directory.c_str();
      uint32_t extension_count = 0;
      VkExtensionProperties* extensions = nullptr;
      DirectCallScope direct;
      if (NVSDK_NGX_SUCCEED(query(instance, physical, &feature, &extension_count, &extensions))
          && (extension_count == 0 || extensions != nullptr)) {
        for (uint32_t index = 0; index < extension_count; ++index) required.emplace_back(extensions[index].extensionName);
      }
    }
    if (reserve != temporal::vulkan::PresentationQueues::NONE && std::ranges::any_of(available, [](const auto& property) {
          return std::strcmp(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, property.extensionName) == 0;
        })) {
      const auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
          instance_proc(instance, "vkGetPhysicalDeviceFeatures2"));
      if (features != nullptr) {
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        VkPhysicalDeviceFeatures2 query_features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &timeline};
        features(physical, &query_features);
        timeline_available = timeline.timelineSemaphore != VK_FALSE;
      }
    }
    {
      const auto queue_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
          instance_proc(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
      uint32_t count = 0;
      if (queue_properties != nullptr) {
        queue_properties(physical, &count, nullptr);
        families.resize(count);
        queue_properties(physical, &count, families.data());
      }
    }
  }
  // ReShade must still wrap and select its original application queues. Add
  // the SDK's private queues only at the real downstream CreateDevice call,
  // after ReShade has prepared its own effective device parameters.
  NativeWsiLease registration;
  const auto next_create = (instance_proc != nullptr && instance != VK_NULL_HANDLE
      ? reinterpret_cast<void*>(instance_proc(instance, "vkCreateDevice")) : nullptr);
  if (next_create != nullptr && next_create != context_records[1].target) {
    InstallNativeWsiEntry("vkCreateDevice", next_create);
  }
  PendingDeviceCreation pending{
      .physical = physical, .required = required, .available = available, .families = families,
      .dlaa_extensions = dlaa_extensions, .dlaa = dlaa, .reserve = reserve, .timeline_available = timeline_available};
  const auto previous = std::exchange(pending_device_creation, &pending);
  const int32_t result = real_layer_create_device(physical, info, allocator, out);
  pending_device_creation = previous;
  if (result < 0 || out == nullptr || *out == VK_NULL_HANDLE || instance == VK_NULL_HANDLE) return result;
  NoteInstance(instance, physical, *out);
  InstallHostPresentHook(*out);
  if (device_proc == nullptr) return result;
  temporal::vulkan::DeviceCreation unadjusted(original);
  if (pending.native == nullptr) {
    unadjusted.ReservePresentationQueues(families, temporal::vulkan::PresentationQueues::NONE);
  }
  const auto& creation = (pending.native != nullptr ? *pending.native : unadjusted);
  auto owner = std::make_shared<NativeWsiDevice>();
  owner->dispatch.instance = instance;
  owner->dispatch.physical = physical;
  owner->dispatch.device = *out;
  owner->dispatch.instance_proc = instance_proc;
  owner->dispatch.device_proc = device_proc;
  owner->dispatch.queue_family = creation.game_family;
  owner->dispatch.present_index = creation.present_index;
  owner->dispatch.acquire_index = creation.acquire_index;
  owner->dispatch.enabled_extensions = creation.extensions;
  owner->maintenance5_enabled = pending.native != nullptr && pending.maintenance5_enabled;
  owner->dispatch.missing_nr_extensions = creation.unavailable;
  owner->dispatch.dlaa = (pending.native == nullptr && pending.dlaa == Dlaa::READY
      ? Dlaa::DISCOVERY_UNAVAILABLE : pending.dlaa);
  if (creation.game_family < families.size()) owner->dispatch.game_queue_flags = families[creation.game_family].queueFlags;
  if (owner->dispatch.dlaa == Dlaa::READY) {
    // ReShade's device-init callbacks have run, but the application has not
    // received this VkDevice. Record actual Core observation coverage now.
    owner->sr_loader = application_creation->loader;
    application_creation->matched_owner = owner;
    owner->sr_observed_since_creation = fully_observed_sr_init_core.load(std::memory_order_acquire);
    owner->sr_worker_available = fg::PinRuntimeCallback();
  }
  bool wsi_covered = true;
  const auto hook = [&](const char* name, bool for_video = false) {
    bool observed = false;
    const auto entry = InstallNativeWsiEntry(name, reinterpret_cast<void*>(device_proc(*out, name)), &observed);
    if (for_video && entry && !observed) {
      wsi_covered = false;
    }
    return entry;
  };
  auto& dispatch = owner->dispatch;
  dispatch.create_swapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(hook("vkCreateSwapchainKHR", true));
  dispatch.destroy_swapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(hook("vkDestroySwapchainKHR", true));
  dispatch.get_images = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(hook("vkGetSwapchainImagesKHR", true));
  dispatch.acquire = reinterpret_cast<PFN_vkAcquireNextImageKHR>(hook("vkAcquireNextImageKHR", true));
  dispatch.acquire2 = reinterpret_cast<PFN_vkAcquireNextImage2KHR>(hook("vkAcquireNextImage2KHR", true));
  dispatch.submit = reinterpret_cast<PFN_vkQueueSubmit>(hook("vkQueueSubmit"));
  for (const char* name : {"vkQueueSubmit2", "vkQueueSubmit2KHR"}) {
    owner->other.emplace(name, reinterpret_cast<PFN_vkVoidFunction>(hook(name)));
  }
  dispatch.present = reinterpret_cast<PFN_vkQueuePresentKHR>(hook("vkQueuePresentKHR", true));
  dispatch.set_hdr = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(hook("vkSetHdrMetadataEXT"));
  dispatch.get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(hook("vkGetDeviceQueue"));
  dispatch.get_queue2 = reinterpret_cast<PFN_vkGetDeviceQueue2>(hook("vkGetDeviceQueue2"));
  dispatch.destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(hook("vkDestroyDevice"));
  owner->wsi_covered = wsi_covered && dispatch.create_swapchain && dispatch.destroy_swapchain
      && dispatch.get_images && dispatch.acquire && dispatch.present;
  if (owner->wsi_covered && instance_proc && RequestedVulkanOutput().video
      && sr::video::RequestedVulkanInputPercent() < 100u) {
    VkPhysicalDeviceProperties properties{};
    const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        instance_proc(instance, "vkGetPhysicalDeviceProperties"));
    if (query) query(physical, &properties);
    if (properties.vendorID == 0x10DE && fg::PinRuntimeCallback()) {
      // ReShade forwards these two instance commands. Use the existing body
      // slots so pointers cached at instance creation keep their lifetime.
      bool observed = false;
      const auto capabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
          InstallNativeWsiEntry("vkGetPhysicalDeviceSurfaceCapabilitiesKHR",
              reinterpret_cast<void*>(instance_proc(instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")), &observed));
      if (observed) {
        const auto query2 = instance_proc(instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
        if (query2) {
          InstallNativeWsiEntry("vkGetPhysicalDeviceSurfaceCapabilities2KHR", reinterpret_cast<void*>(query2), &observed);
        }
        if (observed) owner->native_capabilities = capabilities;
      }
    }
  }
  if (pending.native_device == *out) {
    GuardHook([&] {
      for (auto* node = static_cast<const VkBaseInStructure*>(creation.info.pNext); node != nullptr; node = node->pNext) {
        if (node->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO
            && reinterpret_cast<const VkDeviceGroupDeviceCreateInfo*>(node)->physicalDeviceCount > 1) return;
      }
      bool complete = true;
      for (const char* name : {"vkCreateCommandPool", "vkAllocateCommandBuffers", "vkResetCommandPool",
                              "vkFreeCommandBuffers", "vkDestroyCommandPool"}) {
        bool observed = false;
        const auto entry = reinterpret_cast<void*>(device_proc(*out, name));
        owner->other.emplace(name, reinterpret_cast<PFN_vkVoidFunction>(InstallNativeWsiEntry(name, entry, &observed)));
        complete &= observed;
      }
      if (complete) {
        owner->borrowed_primary.Capture(families, creation.queues);
      }
    });
  }
  if (creation.acquire_index != UINT32_MAX) {
    for (const char* name : {
      "vkCreateRenderPass",
      "vkCreateRenderPass2",
      "vkCreateRenderPass2KHR",
      "vkDestroyRenderPass",
      "vkCreateFramebuffer",
      "vkDestroyFramebuffer",
      "vkCreateImageView",
      "vkDestroyImageView",
      "vkCmdBeginRenderPass",
      "vkCmdBeginRenderPass2",
      "vkCmdBeginRenderPass2KHR",
      "vkCmdEndRenderPass",
      "vkCmdEndRenderPass2",
      "vkCmdEndRenderPass2KHR"}) {
      owner->other.emplace(name, reinterpret_cast<PFN_vkVoidFunction>(hook(name)));
    }
    // RenderPass inference needs the lower layer that actually forwards
    // later layouts, even when the separate public observer was not installed.
    bool complete = true;
    for (const char* name : {"vkCmdPipelineBarrier", "vkCmdPipelineBarrier2", "vkCmdPipelineBarrier2KHR",
                             "vkCmdSetEvent2", "vkCmdSetEvent2KHR",
                             "vkCmdWaitEvents", "vkCmdWaitEvents2", "vkCmdWaitEvents2KHR"}) {
      const auto entry = reinterpret_cast<void*>(device_proc(*out, name));
      bool observed = false;
      owner->other.emplace(name, reinterpret_cast<PFN_vkVoidFunction>(InstallNativeWsiEntry(name, entry, &observed)));
      const bool required = std::string_view(name) == "vkCmdPipelineBarrier" || std::string_view(name) == "vkCmdWaitEvents";
      if ((!entry && required) || (entry && !observed)) complete = false;
    }
    owner->native_depth_layout_observed = complete;
  }
  {
    std::unique_lock lock(native_wsi_mutex);
    native_wsi_devices[*out] = owner;
  }
  // ReShade may have obtained the game's queues during its own CreateDevice.
  // Register those exact native objects as well as later GetDeviceQueue calls.
  for (const auto& queue : creation.queues) {
    for (uint32_t index = 0; index < queue.queueCount; ++index) {
      VkQueue native_queue = VK_NULL_HANDLE;
      if (queue.flags == 0 && dispatch.get_queue != nullptr) {
        dispatch.get_queue(*out, queue.queueFamilyIndex, index, &native_queue);
      } else if (dispatch.get_queue2 != nullptr) {
        const VkDeviceQueueInfo2 queue_info{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2,
            .flags = queue.flags, .queueFamilyIndex = queue.queueFamilyIndex, .queueIndex = index};
        dispatch.get_queue2(*out, &queue_info, &native_queue);
      }
      const bool present_queue = queue.queueFamilyIndex == creation.game_family && index == creation.present_index;
      const bool acquire_queue = queue.queueFamilyIndex == creation.game_family && index == creation.acquire_index;
      // These queues are obtained below vkGetDeviceQueue's public trampoline.
      // Bind them to the real device dispatch before handing them to other layers.
      if ((present_queue || acquire_queue) && native_queue != VK_NULL_HANDLE
          && (set_loader_data == nullptr || set_loader_data(*out, native_queue) != VK_SUCCESS)) {
        continue;
      }
      if (native_queue != VK_NULL_HANDLE) {
        std::unique_lock lock(native_wsi_mutex);
        native_wsi_queues[native_queue] = owner;
        owner->borrowed_primary.ObserveQueue(queue.queueFamilyIndex, index, queue.flags, native_queue);
        if (queue.queueFamilyIndex == creation.game_family && index == 0) dispatch.game_queue = native_queue;
        if (present_queue) dispatch.present_queue = native_queue;
        if (acquire_queue) dispatch.acquire_queue = native_queue;
      }
    }
  }
  const temporal_backend::vulkan::Device created{.instance = instance, .physical = physical, .device = *out,
      .instance_proc = instance_proc, .device_proc = NativeDeviceProc,
      .game_queue = dispatch.game_queue, .present_queue = dispatch.present_queue, .acquire_queue = dispatch.acquire_queue,
      .queue_family = dispatch.queue_family};
  InvokeTemporalVulkanService([&](const auto& services) {
    if (services.device_created != nullptr) services.device_created(services.context, &created);
    return true;
  });
  Log(reshade::log::level::info, std::string("Vulkan next-layer device/WSI captured before the application received the device")
      + (pending.native != nullptr ? "; downstream device preparation applied" : "; original device parameters retained"));
  return result;
}
inline PFN_vkCreateWin32SurfaceKHR real_create_surface = nullptr;
inline PFN_vkDestroySurfaceKHR real_destroy_surface = nullptr;
inline detour_guard::Record surface_records[2];

inline VkResult VKAPI_CALL CreateSurface(VkInstance instance, const VkWin32SurfaceCreateInfoKHR* info,
    const VkAllocationCallbacks* allocator, VkSurfaceKHR* surface) {
  const auto result = real_create_surface(instance, info, allocator, surface);
  if (result == VK_SUCCESS && info != nullptr && surface != nullptr) {
    GuardHook([&] {
      std::lock_guard lock(context_mutex);
      surface_windows[instance][*surface] = {.window = info->hwnd};
    });
  }
  return result;
}

inline void VKAPI_CALL DestroySurface(VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks* allocator) {
  {
    std::lock_guard lock(context_mutex);
    const auto found = surface_windows.find(instance);
    if (found != surface_windows.end()) {
      found->second.erase(surface);
      if (found->second.empty()) surface_windows.erase(found);
    }
  }
  real_destroy_surface(instance, surface, allocator);
}

inline HWND SurfaceHwnd(VkInstance instance, VkSurfaceKHR surface) {
  std::lock_guard lock(context_mutex);
  const auto* found = FindSurfaceLocked(instance, surface);
  return found ? found->window : nullptr;
}

inline const detour_guard::Hook kSurfaceHooks[] = {
    {"vkCreateWin32SurfaceKHR", reinterpret_cast<void**>(&real_create_surface),
     reinterpret_cast<void*>(&CreateSurface), &surface_records[0]},
    {"vkDestroySurfaceKHR", reinterpret_cast<void**>(&real_destroy_surface),
     reinterpret_cast<void*>(&DestroySurface), &surface_records[1]},
};

inline const detour_guard::Hook kContextHooks[] = {
    {"vkGetInstanceProcAddr", reinterpret_cast<void**>(&real_layer_gipa),
     reinterpret_cast<void*>(&HookedLayerGipa), &context_records[0]},
    {"vkCreateDevice", reinterpret_cast<void**>(&real_layer_create_device),
     reinterpret_cast<void*>(&HookedLayerCreateDevice), &context_records[1]},
};
inline void InstallContextHooks(HMODULE host = nullptr) {
  if (context_hooks_installed || !hooks_enabled.load(std::memory_order_relaxed)) return;
  const HMODULE layer = (host != nullptr ? host : reshade::internal::get_reshade_module_handle());
  const auto gipa = layer != nullptr
      ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            GetProcAddress(layer, "vkGetInstanceProcAddr"))
      : nullptr;
  if (gipa == nullptr) return;
  real_layer_gipa = gipa;
  real_layer_create_device = reinterpret_cast<LayerCreateDeviceFn>(
      gipa(nullptr, "vkCreateDevice"));
  if (real_layer_create_device == nullptr) return;
  size_t failed = 0;
  const size_t attached = detour_guard::AttachAll(kContextHooks, &failed);
  if (attached != std::size(kContextHooks)) {
    for (const detour_guard::Hook& hook : kContextHooks) {
      if (hook.record->target != nullptr) NoteDetourRemoval(detour_guard::Detach(hook));
    }
    Log(reshade::log::level::warning,
        "Vulkan device context hooks unavailable; NGX Init observation remains the fallback");
    return;
  }
  {
    std::lock_guard lock(host_present_hook_mutex);
    active_vulkan_host = layer;
  }
  context_hooks_installed = true;
  if (RequestedVulkanOutput().dxgi) {
    for (const auto& hook : kSurfaceHooks) *hook.real = reinterpret_cast<void*>(real_layer_gipa(nullptr, hook.name));
    if (real_create_surface && real_destroy_surface
        && detour_guard::AttachAll(kSurfaceHooks, &failed) != std::size(kSurfaceHooks)) {
      for (const auto& hook : kSurfaceHooks) {
        if (hook.record->target != nullptr) NoteDetourRemoval(detour_guard::Detach(hook));
      }
    }
  }
  // Resolve the application's already loaded public loader, never another
  // copy or a second Vulkan instance. This normally runs in stock
  // ReShade's instance creation, before the application enumerates.
  if (const HMODULE loader = GetModuleHandleW(L"vulkan-1.dll"); loader != nullptr) {
    dlaa_loader_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    for (const auto& hook : kDlaaLoaderHooks) {
      *hook.real = reinterpret_cast<void*>(GetProcAddress(loader, hook.name));
    }
    if (dlaa_loader_gipa != nullptr && std::ranges::all_of(kDlaaLoaderHooks, [](const auto& hook) {
          return *hook.real != nullptr;
        })) {
      if (detour_guard::AttachAll(kDlaaLoaderHooks, &failed) == std::size(kDlaaLoaderHooks)) {
        dlaa_loader_hooks_installed.store(true, std::memory_order_release);
      } else {
        for (const auto& hook : kDlaaLoaderHooks) {
          if (hook.record->target != nullptr) NoteDetourRemoval(detour_guard::Detach(hook));
        }
      }
    }
  }
}

inline void UninstallContextHooks() {
  {
    std::lock_guard lock(host_present_hook_mutex);
    if (host_present_hook_record.target != nullptr) {
      NoteDetourRemoval(detour_guard::Detach(kHostPresentHook));
    }
    active_vulkan_host = nullptr;
  }
  if (context_hooks_installed) {
    for (const auto& hook : kSurfaceHooks) {
      if (hook.record->target != nullptr) NoteDetourRemoval(detour_guard::Detach(hook));
    }
    for (const detour_guard::Hook& hook : kContextHooks) {
      NoteDetourRemoval(detour_guard::Detach(hook));
    }
    context_hooks_installed = false;
  }
  dlaa_loader_hooks_installed.store(false, std::memory_order_release);
  for (const auto& hook : kDlaaLoaderHooks) {
    if (hook.record->target != nullptr) NoteDetourRemoval(detour_guard::Detach(hook));
  }
  std::lock_guard lock(context_mutex);
  instances_by_dispatch.clear();
  surface_windows.clear();
  dlaa_loader_instances.clear();
  device_contexts.clear();
  game_sr_sessions.clear();
}

inline std::pair<VkInstance, VkPhysicalDevice> ContextFor(VkDevice device) {
  std::lock_guard lock(context_mutex);
  if (const auto found = device_contexts.find(device); found != device_contexts.end()) {
    return found->second;
  }
  // A legacy NGX Init observation is a fallback for that exact device only;
  // a recreated device must not inherit another device's instance contract.
  if (game_init_device.load(std::memory_order_relaxed) == device) {
    return {game_instance.load(std::memory_order_relaxed),
            game_physical_device.load(std::memory_order_relaxed)};
  }
  return {nullptr, nullptr};
}

// ---------------------------------------------------------------------------
// The NR runtime's device-extension requirement for feature 18
// ---------------------------------------------------------------------------

// Once per session, at the first DLSS evaluate: the NR runtime names the
// device extensions feature 18 needs, and one the game's device did not
// enable cannot be added after vkCreateDevice.  ReShade's add-on API has no
// enabled-extension query, so an extension is judged by one of its commands:
// vkGetDeviceProcAddr returns NULL for a command of a device extension that
// was not enabled (Vulkan spec, vkGetDeviceProcAddr behavior table).  Only
// extensions outside core Vulkan 1.3 are judged - a core-promoted one's
// functionality exists whether or not its name was enabled - and an unknown
// name is logged as not checkable, never declined.
inline constexpr std::pair<const char*, const char*> kExtensionCommands[] = {
    {"VK_NVX_binary_import", "vkCreateCuModuleNVX"},
    {"VK_NVX_image_view_handle", "vkGetImageViewHandleNVX"},
    {"VK_KHR_push_descriptor", "vkCmdPushDescriptorSetKHR"},
    {"VK_KHR_external_memory_win32", "vkGetMemoryWin32HandleKHR"},
    {"VK_KHR_external_semaphore_win32", "vkGetSemaphoreWin32HandleKHR"},
};
inline void CheckExtensions() {
  uint8_t expected = 0;
  if (!extension_state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
    return;
  }
  const VkDevice device = game_device.load(std::memory_order_relaxed);
  const auto [instance, physical] = ContextFor(device);
  const NgxLoaderSymbols& symbols = NgxLoaderView();
  if (!symbols.nr_ready || instance == nullptr || physical == nullptr) {
    // Retried at the next evaluate: the runtime loads on its own schedule.
    extension_state.store(0, std::memory_order_relaxed);
    static std::atomic_bool logged{false};
    if (!logged.exchange(true)) {
      Log(reshade::log::level::info,
          std::string("NR's Vulkan device-extension requirements are not queried yet: ")
              + (!symbols.nr_ready ? "the NR runtime is not loaded"
                                   : "the game's NGX Vulkan context was not observed"));
    }
    return;
  }
  NoteLoaderCall("vk::CheckExtensions/GetProcAddress");
  const auto query =
      reinterpret_cast<decltype(&NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements)>(
          GetProcAddress(symbols.nr_module,
                         "NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements"));
  const auto next = NativeWsiDeviceFor(device);
  const HMODULE loader = (next == nullptr ? GetModuleHandleW(L"vulkan-1.dll") : nullptr);
  const auto device_proc = (next != nullptr ? &NativeDeviceProc : loader == nullptr ? nullptr
      : reinterpret_cast<PFN_vkGetDeviceProcAddr>(GetProcAddress(loader, "vkGetDeviceProcAddr")));
  if (query == nullptr || device_proc == nullptr || device == nullptr) return;
  NVSDK_NGX_FeatureDiscoveryInfo info{};
  info.SDKVersion = NVSDK_NGX_Version_API;
  info.FeatureID = kFeatureDlssNr;
  info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Application_Id;
  info.Identifier.v.ApplicationId = kDirectApplicationId;
  const auto data_path = AddonDirectory();
  info.ApplicationDataPath = data_path.c_str();
  uint32_t count = 0;
  VkExtensionProperties* extensions = nullptr;
  NVSDK_NGX_Result result = NVSDK_NGX_Result_Fail;
  {
    DirectCallScope direct;
    result = query(instance, physical, &info, &count, &extensions);
  }
  if (NVSDK_NGX_FAILED(result) || (count != 0 && extensions == nullptr)) {
    char text[160];
    snprintf(text, sizeof(text),
             "NR's Vulkan device-extension query for feature 18 returned 0x%08x;"
             " NR proceeds without the check",
             static_cast<uint32_t>(result));
    Log(reshade::log::level::warning, text);
    return;
  }
  std::string names;
  std::string missing;
  std::string unchecked;
  for (uint32_t i = 0; i < count; ++i) {
    const std::string name(extensions[i].extensionName);
    names += (names.empty() ? "" : ", ") + name;
    const auto known = std::find_if(
        std::begin(kExtensionCommands), std::end(kExtensionCommands),
        [&](const auto& entry) { return name == entry.first; });
    if (known == std::end(kExtensionCommands)) {
      unchecked += (unchecked.empty() ? "" : ", ") + name;
    } else if (device_proc(device, known->second) == nullptr) {
      missing += (missing.empty() ? "" : ", ") + name;
    }
  }
  Log(reshade::log::level::info,
      "NR (feature 18) on Vulkan names " + std::to_string(count)
          + " device extension(s): " + (names.empty() ? "(none)" : names)
          + (unchecked.empty() ? "" : "; core or not checkable: " + unchecked));
  if (!missing.empty()) {
    extension_state.store(2, std::memory_order_relaxed);
    Log(reshade::log::level::warning,
        "NR on Vulkan needs device extension " + missing
            + ", which the game's device did not enable; the game's image is"
              " kept (vk_extension_missing)");
  }
}

// ---------------------------------------------------------------------------
// The NGX Vulkan feature detours
// ---------------------------------------------------------------------------

using CreateFn = decltype(&NVSDK_NGX_VULKAN_CreateFeature);
using Create1Fn = decltype(&NVSDK_NGX_VULKAN_CreateFeature1);
using EvaluateFn = decltype(&NVSDK_NGX_VULKAN_EvaluateFeature);
using ReleaseFn = decltype(&NVSDK_NGX_VULKAN_ReleaseFeature);

// ---------------------------------------------------------------------------
// NR on Vulkan: the Upscaled hook point
// ---------------------------------------------------------------------------
//
// After the game's DLSS/DLSSD evaluate returns, NR is recorded into the same
// command buffer, as the D3D12 after path records into the game's list:
//   1. copy the DLSS output to `original` (one copy, as D3D12 makes);
//   2. legacy encode: original -> proxy, the display-range sRGB proxy NR's
//      network expects (README "Normalization and transfer");
//   3. feature 18 through the signed runtime's Vulkan path (Runtime below):
//      proxy -> neural, with the game's depth and motion vectors passed as
//      the game handed them to DLSS (its NVSDK_NGX_Resource_VK pointers);
//   4. legacy decode: original, proxy, neural -> the DLSS output.
// SDR uses the legacy (Classic) family. HDR uses the same v6 shaders and
// normalization decisions as D3D12, including exposure, metering and the
// governor; explicit source-unit overrides are refreshed every evaluate.
//
// Layouts.  DLSS writes its output as a storage image, which Vulkan allows
// only in VK_IMAGE_LAYOUT_GENERAL, and DLSS returns every buffer to the
// layout it came in (DLSS guide 3.4); ReShade maps unordered_access to
// GENERAL, so every barrier below leaves the output in GENERAL again.  The
// codec's sampled descriptors are SHADER_READ_ONLY_OPTIMAL (ReShade's
// push_descriptors), so the scratch images rest there between frames.
//
// Closing the game's source stops new NR recording for that source. It does
// not close executable command buffers that still reference add-on resources.
// Retain those resources until successful native reset, begin, free or device
// destruction ends the corresponding recording lifetime.
// Runtime.  Feature 18 on Vulkan runs on the signed runtime directly, as on
// D3D12: its Vulkan Init_Ext on the game's instance, physical device and
// device, then CreateFeature1 / EvaluateFeature / ReleaseFeature.
//   - The game's NGX core does not serve feature 18: its
//     NVSDK_NGX_VULKAN_CreateFeature1(18) returns 0xbad0000b
//     (FAIL_UnableToInitializeFeature) on vk_basic, as core_create does on
//     D3D12 in every field log.
//   - The runtime's Vulkan Init_Ext/_Ext2 run the same caller check as its
//     D3D12_Init_Ext (310.8 disassembly: GetModuleFileNameW of the caller
//     must contain "nvngx.dll", else FAIL_PlatformError 0xbad00002, measured
//     on vk_basic before this used LoadDirectApi).  LoadDirectApi installs
//     the D3D12 path's caller identity (InstallCallerIdentity) for both.
using DirectInitVkFn = InitExtFn;
struct NrRuntime {
  DirectInitVkFn init = nullptr;
  Create1Fn create = nullptr;
  EvaluateFn evaluate = nullptr;
  ReleaseFn release = nullptr;
  ShutdownDeviceFn shutdown = nullptr;
  VkDevice device = nullptr;  // the device the runtime is initialized on
  bool present_owned = false;
  bool failed = false;
};
inline NrRuntime runtime;

struct ConfigurationFacts {
  capability::Runtime runtime = capability::Runtime::UNKNOWN;
  const NVSDK_NGX_Handle* source = nullptr;
  uint64_t source_generation = 0;
  bool ray_reconstruction = false;
  capability::Geometry geometry;
  stage_plan::Group group;
  uint32_t recorded_passes = 0;
};
inline ConfigurationFacts configuration_facts;  // runtime_mutex; recording is not GPU completion.

struct SpatialMonitor {
  VkDevice device = VK_NULL_HANDLE;
  VkQueryPool pool = VK_NULL_HANDLE;
  PFN_vkDestroyQueryPool destroy = nullptr;
  PFN_vkCmdResetQueryPool reset = nullptr;
  PFN_vkCmdWriteTimestamp stamp = nullptr;
  PFN_vkGetQueryPoolResults read = nullptr;
  float period_ns = 0.f;
  uint32_t bits = 0;
  bool attempted = false;
  int64_t next_sample_ns = 0;
  const NVSDK_NGX_Handle* source = nullptr;
  uint64_t source_generation = 0;
  std::shared_ptr<GuideSubmitProof> recording;
  gpu_timers::Stats pending;
  gpu_timers::Stats completed;

  void EndDevice() {
    if (pool != VK_NULL_HANDLE) destroy(device, pool, nullptr);
    *this = {};
  }

  void Setup(const NativeWsiDevice& owner, VkQueue queue) {
    if (attempted || owner.dispatch.device_proc == nullptr
        || owner.dispatch.instance_proc == nullptr || owner.dispatch.game_queue != queue
        || owner.dispatch.physical == VK_NULL_HANDLE) return;
    attempted = true;
    device = owner.dispatch.device;
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        owner.dispatch.instance_proc(owner.dispatch.instance, "vkGetPhysicalDeviceProperties"));
    const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        owner.dispatch.instance_proc(owner.dispatch.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    if (properties == nullptr || families == nullptr) return;
    uint32_t family_count = 0;
    families(owner.dispatch.physical, &family_count, nullptr);
    if (owner.dispatch.queue_family >= family_count) return;
    std::vector<VkQueueFamilyProperties> queues(family_count);
    families(owner.dispatch.physical, &family_count, queues.data());
    if (owner.dispatch.queue_family >= family_count) return;
    bits = queues[owner.dispatch.queue_family].timestampValidBits;
    if (bits == 0 || bits > 64) return;
    VkPhysicalDeviceProperties limit{};
    properties(owner.dispatch.physical, &limit);
    period_ns = limit.limits.timestampPeriod;
    if (!std::isfinite(period_ns) || period_ns <= 0.f) return;
    const auto proc = owner.dispatch.device_proc;
    const auto create = reinterpret_cast<PFN_vkCreateQueryPool>(proc(device, "vkCreateQueryPool"));
    destroy = reinterpret_cast<PFN_vkDestroyQueryPool>(proc(device, "vkDestroyQueryPool"));
    reset = reinterpret_cast<PFN_vkCmdResetQueryPool>(proc(device, "vkCmdResetQueryPool"));
    stamp = reinterpret_cast<PFN_vkCmdWriteTimestamp>(proc(device, "vkCmdWriteTimestamp"));
    read = reinterpret_cast<PFN_vkGetQueryPoolResults>(proc(device, "vkGetQueryPoolResults"));
    if (create == nullptr || destroy == nullptr || reset == nullptr || stamp == nullptr || read == nullptr) return;
    const VkQueryPoolCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 4};
    VkQueryPool made = VK_NULL_HANDLE;
    if (create(device, &info, nullptr, &made) == VK_SUCCESS) pool = made;
  }

  void Mark(VkCommandBuffer list, uint32_t index) const {
    if (pool != VK_NULL_HANDLE) stamp(list, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, index);
  }

  void Poll(int64_t now) {
    // Rebegin/reset succeeded on this exact recording. An accepted submission
    // then has really retired; a discarded recording still has no receipt.
    // Waiting for retirement also prevents reading the old available values
    // before the reset recorded into a new submission has executed.
    if (recording == nullptr || !recording->recording_ended.load(std::memory_order_acquire)) return;
    if (recording->latest.load(std::memory_order_acquire) != 0 && pending.valid
        && source == configuration_facts.source && source_generation == configuration_facts.source_generation) {
      pending.measured_ns = now;
      std::array<uint64_t, 4> ticks{};
      if (pending.samples != 0 && pool != VK_NULL_HANDLE
          && read(device, pool, 0, 4, sizeof(ticks), ticks.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        const uint64_t mask = (bits == 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1u);
        const double total = static_cast<double>((ticks[3] - ticks[0]) & mask) * period_ns / 1000.0;
        const double eval = static_cast<double>((ticks[2] - ticks[1]) & mask) * period_ns / 1000.0;
        if (total > 0.0 && eval <= total && total < UINT32_MAX) {
          pending.total_us = pending.passes[0].total_us = static_cast<uint32_t>(std::llround(total));
          pending.eval_us = pending.passes[0].eval_us = static_cast<uint32_t>(std::llround(eval));
          pending.own_us = pending.total_us - pending.eval_us;
        }
      }
      completed = pending;
    }
    pending = {};
    recording.reset();
  }
};
inline SpatialMonitor spatial_monitor;  // runtime_mutex, owned by the native Vulkan device.

inline ConfigurationFacts ReadConfigurationFactsLocked() {
  auto facts = configuration_facts;
  if (runtime.failed) {
    facts.runtime = capability::Runtime::UNAVAILABLE;
  } else if (runtime.device != nullptr) {
    facts.runtime = capability::Runtime::AVAILABLE;
  }
  return facts;
}

inline void ClearConfigurationFactsLocked() {
  if (configuration_facts.source != nullptr
      && stage_source_api.load(std::memory_order_relaxed) == capability::Api::VULKAN) {
    stage_source_api.store(capability::Api::UNKNOWN, std::memory_order_relaxed);
    stage_source_rr.store(false, std::memory_order_relaxed);
  }
  configuration_facts = {};
}
// The codec programs: the legacy pair and the v6 family, all from the D3D12
// shaders compiled to SPIR-V (vk_*.comp.slang), on one push-descriptor
// layout (t0..t3 = bindings 0..3, u0/u1 = 4/5) with the 28-dword v6
// constants range (the legacy cbuffer uses its first 20).
enum Program : uint32_t {
  kLegacyEncode,
  kLegacyDecode,
  kLinearize,
  kAutoscale,
  kExposureScale,
  kEncodeV6,
  kResolveV6,
  kPedestalReduce,
  kCommit,
  kCommitExposure,
  kSpatialEncode,
  kSpatialDecode,
  kSpatialGuides,
  kProgramCount,
};
inline reshade::api::pipeline_layout codec_layout = {};
inline reshade::api::pipeline codec_programs[kProgramCount] = {};
inline bool codec_failed = false;
inline bool spatial_codec_failed = false;
struct ControlMaskPipeline {
  reshade::api::pipeline_layout layout{};
  reshade::api::pipeline program{};
  bool failed = false;
};
inline ControlMaskPipeline native_control_mask_pipeline;
inline ControlMaskPipeline estimated_control_mask_pipeline;
inline std::atomic_bool control_mask_pipeline_logged{false};
inline std::atomic_bool control_mask_version_logged{false};
inline std::atomic_bool control_mask_resource_logged{false};
inline std::atomic_bool control_mask_estimated_resource_logged{false};
inline std::atomic_bool control_mask_depth_logged{false};
inline std::atomic_bool control_mask_motion_logged{false};
inline std::atomic_bool control_mask_active_logged{false};
inline bool ControlMaskDepthFormat(VkFormat format) {
  switch (format) {
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
      return true;
    default:
      return false;
  }
}
// The look stage's two programs (the D3D12 look_band and look_compose, as
// vk_look_*.comp.slang) on their own layout: t0..t4 = bindings 0..4, u0..u8
// = 5..13 (u7 a storage buffer), the history images = 14/15, 35 constants.
// Without them the look is off for the session and NR runs on.
inline reshade::api::pipeline_layout look_layout = {};
inline reshade::api::pipeline look_band = {};
inline reshade::api::pipeline look_compose = {};
inline reshade::api::pipeline look_chain_exit = {};
inline bool look_chain_exit_failed = false;
inline std::atomic_uint64_t nr_evaluates{0};
// Feature-18 evaluates on Vulkan: nr_evals times the passes that ran.
inline std::atomic_uint64_t nr_passes{0};
// Live feature 18 handles: the Vulkan share of active_features, which the
// funnel and the status card read.
inline std::atomic_uint32_t live_nr_features{0};

// Compute-state restore (NRVkStateRestore, v8.1; 1 Auto = default, 0 off).
// The codec binds a compute pipeline, pushes descriptors and pushes
// constants on the game's command buffer.  The DLSS guide (5.2.5) makes the
// game re-bind after any NGX evaluate, but DLSS SR on Vulkan launches through
// vkCmdCuLaunchKernelNVX and measurably leaves the compute bind point intact
// (vk_basic, RENODX_E2E_VK_CANARY_REBIND=0), so a game may lean on that - the
// D3D12 line learned the same in the field (ComputeStateEnvelope).  The
// compute bind point is shadowed per command buffer from ReShade's bind
// events and replayed after NR's passes.  Every other stage returns on the
// first compare.
//
// Inexact by construction, counted as vk[restore_partial=] and logged once:
//   - a set whose layout has dynamic descriptors: ReShade's
//     bind_descriptor_tables event drops pDynamicOffsets
//     (vulkan_hooks_command_list.cpp), and a replay without them is invalid
//     usage, so that set is left as NR's passes left it;
//   - a layout created before the addon saw it (no dynamic-set record);
//   - a bind the shadow does not hold (set index >= 8, push constants past
//     256 B, more than 32 pushed writes per set, a push of a type ReShade
//     does not convert).
// Pushed image descriptors replay in ReShade's layouts (sampled images
// SHADER_READ_ONLY_OPTIMAL, storage images GENERAL); the event carries no
// layout.
inline std::atomic_uint32_t state_restore{1};
inline std::atomic_uint64_t restores{0};
inline std::atomic_uint64_t restores_partial{0};
inline std::atomic_bool state_events_registered{false};
inline std::atomic_bool image_events_registered{false};
inline std::atomic_uint64_t sampled_layout_restores{0};

// Every Vulkan pipeline layout the game created, with the mask of its sets
// that hold dynamic descriptors (ReShade passes VK_DESCRIPTOR_TYPE_*_DYNAMIC
// through as the raw values 8 and 9).
inline std::mutex layouts_mutex;
inline std::unordered_map<reshade::api::device*, std::unordered_map<uint64_t, uint32_t>>
    layout_dynamic_sets;

struct __declspec(uuid("6a3f1e52-8c1d-4b7e-9f2a-5d0c3b4e7a91")) ComputeShadow {
  static constexpr uint32_t kSets = 8;
  static constexpr uint32_t kPushDwords = 64;
  static constexpr size_t kPushWrites = 32;
  struct Push {
    uint32_t binding;
    uint32_t array_offset;
    uint32_t count;
    reshade::api::descriptor_type type;
    std::vector<uint64_t> data;
  };
  struct Set {
    reshade::api::pipeline_layout layout = {};
    reshade::api::descriptor_table table = {};  // 0 = pushed
    uint32_t order = 0;                          // 0 = nothing bound
    std::vector<Push> pushes;
  };
  struct Constants {
    reshade::api::shader_stage stages;
    uint32_t first;
    uint32_t count;
  };
  reshade::api::pipeline pipeline = {};
  Set sets[kSets];
  uint32_t next_order = 0;
  reshade::api::pipeline_layout constants_layout = {};
  std::vector<Constants> constants;
  uint32_t constant_data[kPushDwords] = {};
  bool overflow = false;
  bool one_time_submit = false;
  struct ImageState {
    VkImageLayout layout;
    VkImageAspectFlags aspects;
    bool ownership_transfer = false;
  };
  std::unordered_map<uint64_t, ImageState> image_states;
  temporal_backend::vulkan::NativeDepthPassState native_depth_pass;
#if defined(NR_NEXUS_DEV_CONTROL)
  struct DepthPassDiagnostics {
    uint32_t native_begins = 0;
    uint32_t nested_public_begins = 0;
    uint32_t preserved_public_begins = 0;
    uint32_t native_ends = 0;
  } depth_pass_diagnostics;
#endif
};

// Observe every Vulkan device before the first evaluate selects NR's owner,
// including bindings the game made before it created its NGX feature.
inline ComputeShadow* Shadow(reshade::api::command_list* cmd_list) {
  if (cmd_list->get_device()->get_api() != reshade::api::device_api::vulkan) return nullptr;
  ComputeShadow* const shadow = cmd_list->get_private_data<ComputeShadow>();
  return shadow != nullptr ? shadow : cmd_list->create_private_data<ComputeShadow>();
}


inline void BeginNativeDepthPass(VkCommandBuffer commands, const VkRenderPassBeginInfo& info,
                                        VkRenderPass original) try {
  std::shared_lock lists(command_lists_mutex);
  const auto found=command_lists.find(commands);
  if(found==command_lists.end()) return;
  if(auto* sh=Shadow(found->second.list)) {
    sh->native_depth_pass.Reset();
    const auto dev=reinterpret_cast<VkDevice>(found->second.device->get_native());
    const auto owner = NativeWsiDeviceFor(dev);
    if (!owner || !owner->native_depth_layout_observed) return;
    std::shared_lock meta(native_depth_pass.mutex);
    const auto pass=native_depth_pass.passes.find({dev,original});
    if(pass==native_depth_pass.passes.end()) return;
    std::span<const VkImageView> attachments;
    if(auto fb=native_depth_pass.buffers.find({dev,info.framebuffer});fb!=native_depth_pass.buffers.end()) {
      attachments=fb->second;
    } else {
      for(auto* next=static_cast<const VkBaseInStructure*>(info.pNext);next;next=next->pNext) {
        if(next->sType!=VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) continue;
        const auto* images=reinterpret_cast<const VkRenderPassAttachmentBeginInfo*>(next);
        if (images->pAttachments) attachments={images->pAttachments,images->attachmentCount};
        break;
      }
    }
    for (const auto& a:pass->second) {
      if(a.index>=attachments.size()) continue;
      const auto view=native_depth_pass.views.find({dev,attachments[a.index]});
      if(view==native_depth_pass.views.end()) continue;
      const auto& v=view->second;
      const auto address=reinterpret_cast<uint64_t>(v.image);
      sh->image_states.erase(address);
      const auto desc=found->second.device->get_resource_desc({address});
      const auto final=temporal_backend::vulkan::NativeDepthAttachmentFinal(a.format,v.format,a.final_layout,v.range,
          a.separate_stencil,desc.type==reshade::api::resource_type::texture_2d &&
                             desc.texture.levels==1 && desc.texture.depth_or_layers==1);
      sh->native_depth_pass.Begin(v.image, final);
#if defined(NR_NEXUS_DEV_CONTROL)
      sh->depth_pass_diagnostics.native_begins += bool(final);
#endif
    }
  }
} catch (...) {
}
inline void EndNativeDepthPass(VkCommandBuffer commands) {
  std::shared_lock lock(command_lists_mutex);
  const auto found=command_lists.find(commands);
  if(found==command_lists.end()) return;
  if(auto* sh=found->second.list->get_private_data<ComputeShadow>()) {
#if defined(NR_NEXUS_DEV_CONTROL)
    sh->depth_pass_diagnostics.native_ends += sh->native_depth_pass.open.image != VK_NULL_HANDLE;
#endif
    sh->native_depth_pass.End();
  }
}
template <typename Barrier>
inline void ObserveNativeDepthImageBarriers(VkCommandBuffer commands, uint32_t count,
                                             const Barrier* barriers, bool publish_layout) {
  if (!count || !barriers) return;
  std::shared_lock lock(command_lists_mutex);
  const auto found = command_lists.find(commands);
  if (found == command_lists.end()) return;
  auto* shadow = Shadow(found->second.list);
  if (!shadow) return;
  const auto owner = NativeWsiDeviceFor(reinterpret_cast<VkDevice>(found->second.device->get_native()));
  const bool complete = owner && owner->native_depth_layout_observed;
  for (uint32_t i = 0; i < count; ++i) {
    const auto& barrier = barriers[i];
    if (barrier.oldLayout == barrier.newLayout &&
        barrier.srcQueueFamilyIndex == barrier.dstQueueFamilyIndex) continue;
    shadow->native_depth_pass.ObserveImageBarrier(barrier);
    constexpr auto joint = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if ((barrier.subresourceRange.aspectMask & joint) == 0) continue;
    const uint64_t image = reinterpret_cast<uint64_t>(barrier.image);
    const auto desc = found->second.device->get_resource_desc({image});
    if (desc.type != reshade::api::resource_type::texture_2d ||
        desc.texture.levels != 1 || desc.texture.depth_or_layers != 1 ||
        (desc.texture.format != reshade::api::format::d24_unorm_s8_uint &&
         desc.texture.format != reshade::api::format::r24_g8_typeless)) continue;
    const auto& range = barrier.subresourceRange;
    const bool whole = range.baseMipLevel == 0 && range.baseArrayLayer == 0 &&
        (range.levelCount == 1 || range.levelCount == VK_REMAINING_MIP_LEVELS) &&
        (range.layerCount == 1 || range.layerCount == VK_REMAINING_ARRAY_LAYERS);
    const auto proven = temporal_backend::vulkan::NativeLayoutProvenAspects(barrier);
    if (!publish_layout || !complete || !whole || proven != joint) {
      shadow->image_states.erase(image);
      continue;
    }
    // The actual lower call establishes this even if the host's public
    // barrier observer never saw the same command.
    shadow->image_states[image] = {barrier.newLayout, proven};
  }
}

// ReShade collapses unknown native layouts (including READ_ONLY_OPTIMAL)
// to `general`. Observe native barriers instead so GENERAL is evidence,
// not a lossy enum conversion. Single-subresource images keep exact state;
// broader subresource tracking is deliberately outside this adapter.
template <typename ImageBarrier>
inline void ObserveImageBarriers(VkCommandBuffer command_buffer, uint32_t count,
                                  const ImageBarrier* barriers) {
  std::shared_lock lock(command_lists_mutex);
  const auto found = command_lists.find(command_buffer);
  if (found == command_lists.end()) return;
  ComputeShadow* const shadow = Shadow(found->second.list);
  if (shadow == nullptr) return;
  for (uint32_t i = 0; i < count; ++i) {
    const auto& barrier = barriers[i];
    if (temporal_backend::vulkan::NativeLayoutEvidenceIgnored(barrier)) continue;
    const uint64_t image = reinterpret_cast<uint64_t>(barrier.image);
    const bool same_layout = barrier.oldLayout == barrier.newLayout &&
        barrier.srcQueueFamilyIndex == barrier.dstQueueFamilyIndex;
    if (same_layout && shadow->native_depth_pass.ended.image == barrier.image) continue;
    shadow->native_depth_pass.ObserveImageBarrier(barrier);
    const auto desc = found->second.device->get_resource_desc({image});
    if (desc.type == reshade::api::resource_type::texture_2d
        && desc.texture.levels == 1 && desc.texture.depth_or_layers == 1) {
      const auto proven_aspects = temporal_backend::vulkan::NativeLayoutProvenAspects(barrier);
      auto& state = shadow->image_states[image];
      if (proven_aspects || state.layout != barrier.newLayout
          || barrier.srcQueueFamilyIndex != barrier.dstQueueFamilyIndex) {
        state = {barrier.newLayout, proven_aspects, barrier.srcQueueFamilyIndex != barrier.dstQueueFamilyIndex};
      }
    }
  }
}

inline void VKAPI_CALL HookedBarrier(
    VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst,
    VkDependencyFlags flags, uint32_t memories, const VkMemoryBarrier* memory,
    uint32_t buffers, const VkBufferMemoryBarrier* buffer, uint32_t images,
    const VkImageMemoryBarrier* image) {
  CallbackScope callback_scope;
  const auto translated = TranslatePresentLayouts(images, image);
  const auto* effective = (translated.empty() ? image : translated.data());
  real_barrier(cmd, src, dst, flags, memories, memory, buffers, buffer, images, effective);
  if (callback_scope) ObserveImageBarriers(cmd, images, effective);
}
inline void VKAPI_CALL HookedBarrier2(VkCommandBuffer cmd, const VkDependencyInfo* info) {
  CallbackScope callback_scope;
  const auto translated = TranslatePresentLayouts(info->imageMemoryBarrierCount, info->pImageMemoryBarriers);
  auto effective = *info;
  if (!translated.empty()) {
    effective.pImageMemoryBarriers = translated.data();
  }
  real_barrier2(cmd, &effective);
  if (callback_scope) ObserveImageBarriers(cmd, effective.imageMemoryBarrierCount, effective.pImageMemoryBarriers);
}
inline void VKAPI_CALL HookedBarrier2KHR(VkCommandBuffer cmd, const VkDependencyInfo* info) {
  CallbackScope callback_scope;
  const auto translated = TranslatePresentLayouts(info->imageMemoryBarrierCount, info->pImageMemoryBarriers);
  auto effective = *info;
  if (!translated.empty()) {
    effective.pImageMemoryBarriers = translated.data();
  }
  real_barrier2_khr(cmd, &effective);
  if (callback_scope) ObserveImageBarriers(cmd, effective.imageMemoryBarrierCount, effective.pImageMemoryBarriers);
}
inline void VKAPI_CALL HookedWaitEvents(
    VkCommandBuffer cmd, uint32_t count, const VkEvent* events,
    VkPipelineStageFlags src, VkPipelineStageFlags dst,
    uint32_t memories, const VkMemoryBarrier* memory,
    uint32_t buffers, const VkBufferMemoryBarrier* buffer,
    uint32_t images, const VkImageMemoryBarrier* image) {
  CallbackScope callback_scope;
  real_wait_events(cmd, count, events, src, dst, memories, memory, buffers, buffer, images, image);
  if (callback_scope) ObserveImageBarriers(cmd, images, image);
}
inline void VKAPI_CALL HookedWaitEvents2(
    VkCommandBuffer cmd, uint32_t count, const VkEvent* events, const VkDependencyInfo* info) {
  CallbackScope callback_scope;
  real_wait_events2(cmd, count, events, info);
  if (callback_scope) {
    for (uint32_t i = 0; i < count; ++i) {
      ObserveImageBarriers(cmd, info[i].imageMemoryBarrierCount, info[i].pImageMemoryBarriers);
    }
  }
}
inline void VKAPI_CALL HookedWaitEvents2KHR(
    VkCommandBuffer cmd, uint32_t count, const VkEvent* events, const VkDependencyInfo* info) {
  CallbackScope callback_scope;
  real_wait_events2_khr(cmd, count, events, info);
  if (callback_scope) {
    for (uint32_t i = 0; i < count; ++i) {
      ObserveImageBarriers(cmd, info[i].imageMemoryBarrierCount, info[i].pImageMemoryBarriers);
    }
  }
}
inline const detour_guard::Hook kBarrierHooks[] = {
    {"vkCmdPipelineBarrier", reinterpret_cast<void**>(&real_barrier),
     reinterpret_cast<void*>(HookedBarrier), &barrier_records[0]},
    {"vkCmdPipelineBarrier2", reinterpret_cast<void**>(&real_barrier2),
     reinterpret_cast<void*>(HookedBarrier2), &barrier_records[1]},
    {"vkCmdPipelineBarrier2KHR", reinterpret_cast<void**>(&real_barrier2_khr),
     reinterpret_cast<void*>(HookedBarrier2KHR), &barrier_records[2]},
    {"vkCmdWaitEvents", reinterpret_cast<void**>(&real_wait_events),
     reinterpret_cast<void*>(HookedWaitEvents), &barrier_records[3]},
    {"vkCmdWaitEvents2", reinterpret_cast<void**>(&real_wait_events2),
     reinterpret_cast<void*>(HookedWaitEvents2), &barrier_records[4]},
    {"vkCmdWaitEvents2KHR", reinterpret_cast<void**>(&real_wait_events2_khr),
     reinterpret_cast<void*>(HookedWaitEvents2KHR), &barrier_records[5]},
};

// The stage mask must be valid on a compute-only queue. ReShade's generic
// shader/UAV usage expands to graphics stages even there. ALL_COMMANDS
// covers precisely the commands supported by this command buffer's queue;
// HOST is additionally needed for the coherent diagnostic readback.
inline void Barrier(reshade::api::command_list* cmd, uint32_t count,
                     const reshade::api::resource* resources,
                     const reshade::api::resource_usage* before,
                     const reshade::api::resource_usage* after,
                     const VkImageSubresourceRange* image_range = nullptr) {
  using namespace reshade::api;
  const auto dispatch_barrier = native_barrier.load(std::memory_order_acquire);
  if (dispatch_barrier == nullptr) {
    cmd->barrier(count, resources, before, after);
    return;
  }
  const auto access = [](resource_usage usage) -> VkAccessFlags {
    if (usage == resource_usage::undefined) return 0;
    if (usage == resource_usage::cpu_access) return 0x2000u | 0x4000u;
    if (usage == resource_usage::general) return 0x8000u | 0x10000u;
    VkAccessFlags flags = 0;
    if ((usage & resource_usage::shader_resource) != 0) flags |= 0x20u;
    if ((usage & resource_usage::unordered_access) != 0) flags |= 0x20u | 0x40u;
    if ((usage & resource_usage::copy_source) != 0) flags |= 0x800u;
    if ((usage & resource_usage::copy_dest) != 0) flags |= 0x1000u;
    return flags;
  };
  const auto layout = [](resource_usage usage) -> VkImageLayout {
    if (usage == resource_usage::undefined) return kLayoutUndefined;
    if (usage == resource_usage::shader_resource) return kLayoutReadOnly;
    if (usage == resource_usage::copy_source) return static_cast<VkImageLayout>(6);
    if (usage == resource_usage::copy_dest) return static_cast<VkImageLayout>(7);
    return kLayoutGeneral;
  };
  if (count > 4) {
    for (uint32_t first = 0; first < count; first += 4) {
      Barrier(cmd, std::min(4u, count - first), resources + first,
               before + first, after + first, image_range);
    }
    return;
  }
  VkMemoryBarrier memory[4] = {};
  VkBufferMemoryBarrier buffers[4] = {};
  VkImageMemoryBarrier images[4] = {};
  uint32_t memory_count = 0, buffer_count = 0, image_count = 0;
  VkPipelineStageFlags src = 0x10000u;
  VkPipelineStageFlags dst = 0x10000u;
  for (uint32_t i = 0; i < count; ++i) {
    if (before[i] == resource_usage::cpu_access) src |= 0x4000u;
    if (after[i] == resource_usage::cpu_access) dst |= 0x4000u;
    if (resources[i].handle == 0) {
      memory[memory_count++] = {static_cast<VkStructureType>(46), nullptr, access(before[i]), access(after[i])};
    } else if (cmd->get_device()->get_resource_desc(resources[i]).type == resource_type::buffer) {
      buffers[buffer_count++] = {static_cast<VkStructureType>(44), nullptr, access(before[i]), access(after[i]),
                         UINT32_MAX, UINT32_MAX, reinterpret_cast<VkBuffer>(resources[i].handle),
                         0, UINT64_MAX};
    } else {
      images[image_count++] = {static_cast<VkStructureType>(45), nullptr, access(before[i]), access(after[i]),
                        layout(before[i]), layout(after[i]), UINT32_MAX, UINT32_MAX,
                        reinterpret_cast<VkImage>(resources[i].handle),
                        image_range != nullptr ? *image_range
                                               : VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, UINT32_MAX, 0, UINT32_MAX}};
    }
  }
  dispatch_barrier(reinterpret_cast<VkCommandBuffer>(cmd->get_native()), src, dst, 0,
                 memory_count, memory, buffer_count, buffers, image_count, images);
}

inline void OnExecuteSecondaryImageStates(reshade::api::command_list* cmd_list,
                                           reshade::api::command_list* secondary) {
  ComputeShadow* const primary = Shadow(cmd_list);
  if (primary == nullptr) return;
  primary->native_depth_pass.ended = {};
  const ComputeShadow* const recorded = secondary->get_private_data<ComputeShadow>();
  if (recorded == nullptr) return;
  for (const auto& [image, state] : recorded->image_states) primary->image_states[image] = state;
}

inline void OnEndTrackedRenderPass(reshade::api::command_list* cmd_list) {
  ComputeShadow* const shadow = Shadow(cmd_list);
  if (shadow == nullptr) return;
  // ReShade exposes color/depth attachments, but omits input/resolve
  // attachments and their implicit transitions. Discard the recording's
  // earlier evidence; only a later explicit barrier proves a layout again.
  shadow->image_states.clear();
}
inline void OnBeginTrackedRenderPass(
    reshade::api::command_list* cmd_list, uint32_t,
    const reshade::api::render_pass_render_target_desc*,
    const reshade::api::render_pass_depth_stencil_desc*) {
  OnEndTrackedRenderPass(cmd_list);
  if (auto* shadow=cmd_list->get_private_data<ComputeShadow>()) {
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto open = shadow->native_depth_pass.open.image;
#endif
    shadow->native_depth_pass.ObservePublicBegin();
#if defined(NR_NEXUS_DEV_CONTROL)
    shadow->depth_pass_diagnostics.nested_public_begins += open != VK_NULL_HANDLE;
    shadow->depth_pass_diagnostics.preserved_public_begins +=
        open != VK_NULL_HANDLE && open == shadow->native_depth_pass.open.image;
#endif
  }
}

// ReShade's sampled descriptors declare SHADER_READ_ONLY_OPTIMAL. A
// GENERAL barrier in this recording is positive evidence to transition
// the game's image temporarily, then restore it exactly. Without evidence,
// preserve the original read-only assumption; never decline a frame for it.
// A submitted buffer's final layout is not such proof: another queue may
// change it before this buffer executes through a future semaphore wait.
struct SampledInputScope {
  reshade::api::command_list* cmd;
  reshade::api::resource image;
  VkImageSubresourceRange range;
  PFN_vkCmdPipelineBarrier dispatch_barrier;
  VkImageLayout original = kLayoutUndefined;
  SampledInputScope(reshade::api::command_list* command_list,
                    const NVSDK_NGX_Resource_VK* input)
      : cmd(command_list),
        image{reinterpret_cast<uint64_t>(input->Resource.ImageViewInfo.Image)},
        range(input->Resource.ImageViewInfo.SubresourceRange),
        dispatch_barrier(native_barrier.load(std::memory_order_acquire)) {
    VkImageLayout state = kLayoutUndefined;
    if (const ComputeShadow* const shadow = cmd->get_private_data<ComputeShadow>()) {
      const auto found = shadow->image_states.find(image.handle);
      if (found != shadow->image_states.end()) state = found->second.layout;
    }
    if (dispatch_barrier != nullptr && layout_observation_complete.load(std::memory_order_acquire)
        && (state == kLayoutGeneral || state == kLayoutReadOnlyOptimal)) {
      original = state;
      const VkImageMemoryBarrier barrier = {
          static_cast<VkStructureType>(45), nullptr, 0x8000u | 0x10000u, 0x20u,
          original, kLayoutReadOnly, UINT32_MAX, UINT32_MAX,
          reinterpret_cast<VkImage>(image.handle), range};
      dispatch_barrier(reinterpret_cast<VkCommandBuffer>(cmd->get_native()),
                     0x10000u, 0x10000u, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }
  }
  ~SampledInputScope() {
    if (original == kLayoutUndefined) return;
    const VkImageMemoryBarrier barrier = {
        static_cast<VkStructureType>(45), nullptr, 0x20u, 0x8000u | 0x10000u,
        kLayoutReadOnly, original, UINT32_MAX, UINT32_MAX,
        reinterpret_cast<VkImage>(image.handle), range};
    dispatch_barrier(reinterpret_cast<VkCommandBuffer>(cmd->get_native()),
                   0x10000u, 0x10000u, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    sampled_layout_restores.fetch_add(1, std::memory_order_relaxed);
  }
};

inline void OnBindPipeline(reshade::api::command_list* cmd_list,
                           reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (sr::SourceScope::current != nullptr) return;
  if (stages != reshade::api::pipeline_stage::all_compute) return;
  if (ComputeShadow* const shadow = Shadow(cmd_list)) shadow->pipeline = pipeline;
}

inline void OnBindDescriptorTables(reshade::api::command_list* cmd_list,
                                   reshade::api::shader_stage stages,
                                   reshade::api::pipeline_layout layout, uint32_t first,
                                   uint32_t count,
                                   const reshade::api::descriptor_table* tables) {
  if (sr::SourceScope::current != nullptr) return;
  if (stages != reshade::api::shader_stage::all_compute) return;
  ComputeShadow* const shadow = Shadow(cmd_list);
  if (shadow == nullptr) return;
  for (uint32_t i = 0; i < count; ++i) {
    if (first + i >= ComputeShadow::kSets) {
      shadow->overflow = true;
      continue;
    }
    ComputeShadow::Set& set = shadow->sets[first + i];
    set.layout = layout;
    set.table = tables[i];
    set.order = ++shadow->next_order;
    set.pushes.clear();
  }
}

inline void OnPushDescriptors(reshade::api::command_list* cmd_list,
                              reshade::api::shader_stage stages,
                              reshade::api::pipeline_layout layout, uint32_t layout_param,
                              const reshade::api::descriptor_table_update& update) {
  if (sr::SourceScope::current != nullptr) return;
  if (stages != reshade::api::shader_stage::all_compute) return;
  ComputeShadow* const shadow = Shadow(cmd_list);
  if (shadow == nullptr) return;
  if (layout_param >= ComputeShadow::kSets || update.count == 0
      || update.descriptors == nullptr) {
    shadow->overflow = true;
    return;
  }
  ComputeShadow::Set& set = shadow->sets[layout_param];
  if (set.table.handle != 0 || set.layout != layout) set.pushes.clear();
  set.layout = layout;
  set.table = {};
  set.order = ++shadow->next_order;
  // Handles per descriptor: a buffer_range is three, a combined image
  // sampler two, every other type one.
  const size_t words =
      update.count
      * (update.type == reshade::api::descriptor_type::constant_buffer
                 || update.type == reshade::api::descriptor_type::shader_storage_buffer
             ? 3
         : update.type == reshade::api::descriptor_type::sampler_with_resource_view ? 2
                                                                                     : 1);
  const auto* const data = static_cast<const uint64_t*>(update.descriptors);
  // Preserve write order for overlapping updates. Replacing an older write
  // in place replays it before a newer overlapping write, and a shorter
  // replacement also loses still-live descriptors from the original tail.
  std::erase_if(set.pushes, [&](const auto& p) {
    return p.binding == update.binding && p.array_offset >= update.array_offset
        && static_cast<uint64_t>(p.array_offset) + p.count
            <= static_cast<uint64_t>(update.array_offset) + update.count;
  });
  if (set.pushes.size() >= ComputeShadow::kPushWrites) {
    shadow->overflow = true;
    return;
  }
  auto push = set.pushes.insert(set.pushes.end(), {update.binding, update.array_offset});
  push->count = update.count;
  push->type = update.type;
  push->data.assign(data, data + words);
}

inline void OnPushConstants(reshade::api::command_list* cmd_list,
                            reshade::api::shader_stage stages,
                            reshade::api::pipeline_layout layout, uint32_t, uint32_t first,
                            uint32_t count, const void* values) {
  if (sr::SourceScope::current != nullptr) return;
  if ((stages & reshade::api::shader_stage::compute) == 0) return;
  ComputeShadow* const shadow = Shadow(cmd_list);
  if (shadow == nullptr) return;
  if (first + count > ComputeShadow::kPushDwords) {
    shadow->overflow = true;
    return;
  }
  if (shadow->constants_layout != layout) shadow->constants.clear();
  shadow->constants_layout = layout;
  std::memcpy(shadow->constant_data + first, values, count * sizeof(uint32_t));
  const bool known =
      std::any_of(shadow->constants.begin(), shadow->constants.end(), [&](const auto& c) {
        return c.stages == stages && c.first == first && c.count == count;
      });
  if (!known) shadow->constants.push_back({stages, first, count});
}

inline void OnInitPipelineLayout(reshade::api::device* device, uint32_t count,
                                 const reshade::api::pipeline_layout_param* params,
                                 reshade::api::pipeline_layout layout) {
  if (device->get_api() != reshade::api::device_api::vulkan) return;
  uint32_t dynamic_sets = 0;
  for (uint32_t i = 0; i < count && i < 32; ++i) {
    const auto& param = params[i];
    const bool with_samplers =
        param.type == reshade::api::pipeline_layout_param_type::descriptor_table_with_static_samplers;
    if (param.type != reshade::api::pipeline_layout_param_type::descriptor_table
        && !with_samplers) {
      continue;
    }
    const uint32_t ranges = with_samplers ? param.descriptor_table_with_static_samplers.count
                                          : param.descriptor_table.count;
    for (uint32_t r = 0; r < ranges; ++r) {
      const uint32_t type = static_cast<uint32_t>(
          with_samplers ? param.descriptor_table_with_static_samplers.ranges[r].type
                        : param.descriptor_table.ranges[r].type);
      if (type == 8 || type == 9) dynamic_sets |= 1u << i;
    }
  }
  std::lock_guard lock(layouts_mutex);
  layout_dynamic_sets[device][layout.handle] = dynamic_sets;
}

inline void OnDestroyPipelineLayout(reshade::api::device* device,
                                    reshade::api::pipeline_layout layout) {
  if (device->get_api() != reshade::api::device_api::vulkan) return;
  std::lock_guard lock(layouts_mutex);
  if (const auto found = layout_dynamic_sets.find(device); found != layout_dynamic_sets.end()) {
    found->second.erase(layout.handle);
  }
}

// After NR's passes on `cmd_list`: the game's compute bind point as it was
// before the evaluate, in the order the game bound it (a bind disturbs the
// sets an incompatible layout invalidates, so the replay disturbs the same).
inline void RestoreComputeState(reshade::api::command_list* cmd_list) {
  using namespace reshade::api;
  if (state_restore.load(std::memory_order_relaxed) == 0) return;
  const ComputeShadow* const shadow = cmd_list->get_private_data<ComputeShadow>();
  if (shadow == nullptr) return;
  bool partial = shadow->overflow;
  if (shadow->pipeline.handle != 0) cmd_list->bind_pipeline(pipeline_stage::all_compute, shadow->pipeline);
  uint32_t order[ComputeShadow::kSets];
  uint32_t bound = 0;
  for (uint32_t i = 0; i < ComputeShadow::kSets; ++i) {
    if (shadow->sets[i].order != 0) order[bound++] = i;
  }
  std::sort(order, order + bound, [&](uint32_t a, uint32_t b) {
    return shadow->sets[a].order < shadow->sets[b].order;
  });
  for (uint32_t k = 0; k < bound; ++k) {
    const uint32_t index = order[k];
    const ComputeShadow::Set& set = shadow->sets[index];
    if (set.table.handle == 0) {
      for (const auto& push : set.pushes) {
        cmd_list->push_descriptors(shader_stage::all_compute, set.layout, index,
                                   {{}, push.binding, push.array_offset, push.count,
                                    push.type, push.data.data()});
      }
      continue;
    }
    bool exact = false;
    {
      std::lock_guard lock(layouts_mutex);
      const auto device = layout_dynamic_sets.find(cmd_list->get_device());
      if (device != layout_dynamic_sets.end()) {
        const auto found = device->second.find(set.layout.handle);
        exact = found != device->second.end() && (found->second & (1u << index)) == 0;
      }
    }
    if (exact) {
      cmd_list->bind_descriptor_tables(shader_stage::all_compute, set.layout, index, 1, &set.table);
    } else {
      partial = true;
    }
  }
  for (const auto& constants : shadow->constants) {
    cmd_list->push_constants(constants.stages, shadow->constants_layout, 0, constants.first,
                             constants.count, shadow->constant_data + constants.first);
  }
  restores.fetch_add(1, std::memory_order_relaxed);
  if (partial && restores_partial.fetch_add(1, std::memory_order_relaxed) == 0) {
    Log(reshade::log::level::warning,
        "Vulkan compute-state restore was partial (vk_restore_partial): a set with"
        " dynamic descriptors, a layout created before the addon, or a bind the shadow"
        " does not hold stays as NR's passes left it; a game that re-binds after DLSS,"
        " as the DLSS guide asks, is unaffected");
  }
}

inline void DestroyWorkset(reshade::api::device* device,
                           const Workset& workset) {
  for (const auto view : workset.views) {
    if (view.handle != 0)
      device->destroy_resource_view(view);
  }
  for (const auto image : workset.images) {
    if (image.handle != 0)
      device->destroy_resource(image);
  }
}

inline void DestroyLookHistoryImage(reshade::api::device* device,
                                    const LookHistoryImage& image) {
  if (image.view.handle != 0)
    device->destroy_resource_view(image.view);
  if (image.image.handle != 0)
    device->destroy_resource(image.image);
  if (image.tag_view.handle != 0)
    device->destroy_resource_view(image.tag_view);
  if (image.tags.handle != 0)
    device->destroy_resource(image.tags);
}

inline bool HasRecordedLookUse(const LookUses& uses) {
  return std::ranges::any_of(uses, [](const auto& use) {
    return !use->recording_ended.load(std::memory_order_acquire);
  });
}

inline void RetireLookHistory(Feature* feature, uint32_t pass) {
  auto& history = feature->look_history[pass];
  if (history.buffers[0].image.handle != 0) {
    feature->retired_history.push_back({{history.buffers[0], history.buffers[1]}, std::move(history.uses)});
  }
  history = {};
}

// Keep the retired handle and its parameter block together until its last
// recording can no longer use it. A new Create starts with a clean block.
inline void RetireNrHandle(Feature* feature, uint32_t pass) {
  NrFeatureSlot& slot = feature->slots[pass];
  if (slot.handle != nullptr) {
    feature->retired_nr.push_back(
        {slot.handle, slot.parameters, feature->nr_use[pass]});
    slot.handle = nullptr;
    slot.parameters = nullptr;
    live_nr_features.fetch_sub(1, std::memory_order_relaxed);
  }
  feature->nr_use[pass] = 0;
}

// Caller holds runtime_mutex. A reset/freed command buffer cannot replay its
// old recording, regardless of whether it executed. Until then even a
// completed submission is still a live use.
inline void DrainRetiredLookHistory(Feature* feature) {
  if (workset_free_policy.load(std::memory_order_relaxed) != 0) return;
  auto* device = feature->device;

  for (auto it = feature->retired_history.begin();
       it != feature->retired_history.end();) {
    if (HasRecordedLookUse(it->uses)) {
      ++it;
      continue;
    }
    for (const LookHistoryImage& half : it->buffers) {
      DestroyLookHistoryImage(device, half);
    }
    it = feature->retired_history.erase(it);
  }
}

inline void DrainRetiredFeature(Feature* feature) {
  // Keep is the same retained-resource comparison on Vulkan as on D3D12:
  // completed recordings permit reuse, but frees wait for feature teardown.
  if (workset_free_policy.load(std::memory_order_relaxed) != 0)
    return;
  reshade::api::device* const device = feature->device;
  for (auto it = feature->retired_worksets.begin();
       it != feature->retired_worksets.end();) {
    if (!RecordedUseComplete(it->use_id)) {
      ++it;
      continue;
    }
    DestroyWorkset(device, *it);
    it = feature->retired_worksets.erase(it);
  }
  DrainRetiredLookHistory(feature);
  for (auto it = feature->retired_nr.begin();
       it != feature->retired_nr.end();) {
    if (!RecordedUseComplete(it->use_id)) {
      ++it;
      continue;
    }
    {
      DirectCallScope direct;
      runtime.release(it->handle);
    }
    bridge::DestroyOwnedParameters(it->parameters);
    it = feature->retired_nr.erase(it);
  }
}

// Caller holds runtime_mutex. Source admission has ended and every recording
// has retired, or device teardown has made replay impossible. `release_nr`
// false drops the NR handles unreleased: inside destroy_device the runtime's
// own Vulkan calls go through a ReShade layer that has already let go of the
// device (vk_basic, 2026-09-25: an access violation in ReShade64.dll on the
// runtime's Shutdown1 there), so they are released at the game's NGX
// Shutdown instead (HookedShutdown) and only a game that skips it leaves
// them to die with the device.
inline void FreeFeatureNr(Feature* feature, bool release_nr = true) {
  reshade::api::device* const device = feature->device;
  for (const Workset& workset : feature->worksets) {
    DestroyWorkset(device, workset);
  }
  feature->worksets.clear();
  for (const Workset& workset : feature->retired_worksets) {
    DestroyWorkset(device, workset);
  }
  feature->retired_worksets.clear();
  for (LookHistoryVk& history : feature->look_history) {
    for (const LookHistoryImage& half : history.buffers) {
      DestroyLookHistoryImage(device, half);
    }
    history = {};
  }
  for (const RetiredLookHistory& retired : feature->retired_history) {
    for (const LookHistoryImage& half : retired.buffers) {
      DestroyLookHistoryImage(device, half);
    }
  }
  feature->retired_history.clear();
  if (feature->commit_view.handle != 0)
    device->destroy_resource_view(feature->commit_view);
  if (feature->commit.handle != 0)
    device->destroy_resource(feature->commit);
  feature->commit = {};
  feature->commit_view = {};
  feature->commit_cleared = false;
  for (uint32_t pass = 0; pass < kMaxNrPasses; ++pass) {
    RetireNrHandle(feature, pass);
  }
  for (const RetiredNrHandle& retired : feature->retired_nr) {
    if (release_nr) {
      DirectCallScope direct;
      runtime.release(retired.handle);
    }
    bridge::DestroyOwnedParameters(retired.parameters);
  }
  feature->retired_nr.clear();
  for (NrFeatureSlot& slot : feature->slots) {
    if (slot.parameters != nullptr) {
      bridge::DestroyOwnedParameters(slot.parameters);
      slot.parameters = nullptr;
    }
  }
}

inline void DrainReleasedFeatures() {
  const auto has_live_use = [](const Feature& feature) {
    const auto live = [](const auto& retired) {
      return !RecordedUseComplete(retired.use_id);
    };
    const auto live_id = [](uint64_t use_id) {
      return !RecordedUseComplete(use_id);
    };
    return std::any_of(feature.worksets.begin(), feature.worksets.end(),
                       live)
           || std::any_of(feature.retired_worksets.begin(),
                          feature.retired_worksets.end(), live)
           || std::ranges::any_of(feature.retired_history, [](const auto& history) { return HasRecordedLookUse(history.uses); })
           || std::any_of(feature.retired_nr.begin(), feature.retired_nr.end(),
                          live)
           || std::ranges::any_of(feature.look_history, [](const auto& history) { return HasRecordedLookUse(history.uses); })
           || std::any_of(std::begin(feature.nr_use), std::end(feature.nr_use),
                          live_id);
  };
  for (auto it = released_features.begin(); it != released_features.end();) {
    if (has_live_use(*it)) {
      ++it;
      continue;
    }
    FreeFeatureNr(&*it);
    it = released_features.erase(it);
  }
  released_features_pending.store(!released_features.empty(),
                                  std::memory_order_release);
}

inline void ServiceReleasedFeatures() {
  sr::ServiceVk();
  if (!released_features_pending.load(std::memory_order_acquire) || HoldingRuntimeLock() || InsideDirectCall() || ngx_serial::inside.load(std::memory_order_relaxed) != 0) {
    return;
  }
  const ngx_serial::PresentTurn turn(true);
  if (!turn.owns())
    return;
  RuntimeTryLock lock(runtime_mutex);
  if (lock.owns_lock()) {
    GuardHook([] { DrainReleasedFeatures(); });
  }
}

inline void ConfirmRecordingReset(VkCommandBuffer buffer, bool one_time = false) {
  guide_submissions.Retire(buffer);
  reshade::api::command_list* recording = nullptr;
  {
    std::shared_lock lock(command_lists_mutex);
    if (const auto found = command_lists.find(buffer);
        found != command_lists.end()) {
      recording = found->second.list;
      if (auto* shadow = Shadow(recording)) {
        shadow->one_time_submit = one_time;
      }
    }
  }
  // SampleScale can reenter a barrier hook while holding the sample lock.
  // Retire by key only, outside the list registry, so an intervening list
  // writer cannot block both callbacks.
  if (recording) {
    RetireScaleSamples(recording);
    ForgetRecordedUses(recording);
  }
  ServiceReleasedFeatures();
}

inline PFN_vkBeginCommandBuffer real_begin_command_buffer = nullptr;
inline PFN_vkResetCommandBuffer real_reset_command_buffer = nullptr;
inline detour_guard::Record recording_hook_records[2];
inline bool recording_hooks_attempted = false;  // barrier_install_mutex

inline VkResult VKAPI_CALL HookedBeginCommandBuffer(
    VkCommandBuffer buffer, const VkCommandBufferBeginInfo* info) {
  CallbackScope callback_scope;
  const auto result = real_begin_command_buffer(buffer, info);
  if (callback_scope && result == VK_SUCCESS) {
    ConfirmRecordingReset(buffer, info != nullptr && (info->flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) != 0);
  }
  return result;
}

inline VkResult VKAPI_CALL HookedResetCommandBuffer(VkCommandBuffer buffer,
                                                    VkFlags flags) {
  CallbackScope callback_scope;
  const auto result = real_reset_command_buffer(buffer, flags);
  if (callback_scope && result == static_cast<VkResult>(0)) {
    ConfirmRecordingReset(buffer);
  }
  return result;
}

inline const detour_guard::Hook kRecordingHooks[] = {
    {"vkBeginCommandBuffer",
     reinterpret_cast<void**>(&real_begin_command_buffer),
     reinterpret_cast<void*>(&HookedBeginCommandBuffer),
     &recording_hook_records[0]},
    {"vkResetCommandBuffer",
     reinterpret_cast<void**>(&real_reset_command_buffer),
     reinterpret_cast<void*>(&HookedResetCommandBuffer),
     &recording_hook_records[1]},
};

// ReShade calls init_device from inside its vkCreateDevice. At that point
// the loader has installed a zeroed dispatch table on VkDevice, but fills
// its entries only after the layer chain returns. Resolving observers there
// returns null and must not latch installation complete. The game's first
// vkBeginCommandBuffer is past that boundary and precedes its first barrier.
inline void EnsureBarrierObservers(reshade::api::device* device) {
  if (barrier_install_attempted.load(std::memory_order_acquire)) return;
  std::lock_guard install(barrier_install_mutex);
  if (barrier_install_attempted.load(std::memory_order_relaxed)
      || !hooks_enabled.load(std::memory_order_relaxed)
      || shutting_down.load(std::memory_order_acquire)) {
    return;
  }
  const HMODULE loader = GetModuleHandleW(L"vulkan-1.dll");
  const auto device_proc = loader != nullptr
      ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(GetProcAddress(loader, "vkGetDeviceProcAddr"))
      : nullptr;
  if (device_proc != nullptr) {
    native_barrier.store(
        reinterpret_cast<PFN_vkCmdPipelineBarrier>(GetProcAddress(loader, "vkCmdPipelineBarrier")),
        std::memory_order_release);
    real_barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(
        device_proc(reinterpret_cast<VkDevice>(device->get_native()), "vkCmdPipelineBarrier"));
  }
  if (real_barrier == nullptr) {
    if (!barrier_install_warned) {
      barrier_install_warned = true;
      Log(reshade::log::level::warning,
          "Vulkan native barrier observers: resolved=0 attached=0; the loader's"
          " core barrier is not ready, retrying on the next command recording");
    }
    return;
  }
  const auto native_device = reinterpret_cast<VkDevice>(device->get_native());
  if (!recording_hooks_attempted) {
    real_begin_command_buffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(
        device_proc(native_device, "vkBeginCommandBuffer"));
    real_reset_command_buffer = reinterpret_cast<PFN_vkResetCommandBuffer>(
        device_proc(native_device, "vkResetCommandBuffer"));
    size_t failures = 0;
    const size_t attached = detour_guard::AttachAll(kRecordingHooks, &failures);
    recording_hooks_attempted = attached != 0 || failures != 0;
  }
  real_barrier2 = reinterpret_cast<PFN_vkCmdPipelineBarrier2>(device_proc(native_device, "vkCmdPipelineBarrier2"));
  real_barrier2_khr = reinterpret_cast<PFN_vkCmdPipelineBarrier2>(device_proc(native_device, "vkCmdPipelineBarrier2KHR"));
  if (real_barrier2_khr == real_barrier2) real_barrier2_khr = nullptr;
  real_wait_events = reinterpret_cast<PFN_vkCmdWaitEvents>(device_proc(native_device, "vkCmdWaitEvents"));
  real_wait_events2 = reinterpret_cast<PFN_vkCmdWaitEvents2>(device_proc(native_device, "vkCmdWaitEvents2"));
  real_wait_events2_khr = reinterpret_cast<PFN_vkCmdWaitEvents2>(device_proc(native_device, "vkCmdWaitEvents2KHR"));
  if (real_wait_events2_khr == real_wait_events2) real_wait_events2_khr = nullptr;
  const size_t resolved = std::count_if(std::begin(kBarrierHooks), std::end(kBarrierHooks),
      [](const detour_guard::Hook& hook) { return *hook.real != nullptr; });
  size_t failed = 0;
  const size_t attached = detour_guard::AttachAll(kBarrierHooks, &failed);
  barrier_observers_resolved.store(static_cast<uint32_t>(resolved), std::memory_order_relaxed);
  barrier_observers_attached.store(static_cast<uint32_t>(attached), std::memory_order_relaxed);
  // Partial coverage can leave stale evidence after an unobserved wait or
  // barrier. Keep the read-only fallback unless every resolved entry that
  // can transition an image is observed.
  const bool complete = attached == resolved && real_barrier != nullptr;
  layout_observation_complete.store(complete, std::memory_order_release);
  // AttachAll rewrites the real pointers. Never send an already attached
  // partial batch through it again. A transaction that attached nothing and
  // failed no entry is transient; it can retry without losing a trampoline.
  barrier_install_attempted.store(attached != 0 || failed != 0, std::memory_order_release);
  if (attached != 0 || failed != 0 || !barrier_install_warned) {
    Log(complete ? reshade::log::level::info : reshade::log::level::warning,
        "Vulkan native barrier observers: resolved=" + std::to_string(resolved)
            + " attached=" + std::to_string(attached)
            + " failed=" + std::to_string(failed)
            + (complete ? "; exact input layouts are observed"
                        : "; unobserved input layouts keep the read-only fallback"));
  }
  barrier_install_warned = !complete;
}

// ReShade's command list for a VkCommandBuffer, learned when the game begins
// recording it (reset_command_list fires in vkBeginCommandBuffer): the
// add-on API has no lookup from a native command buffer.  Registered only
// once a Vulkan device is seen.
inline std::atomic_bool command_lists_registered{false};
inline void OnResetCommandList(reshade::api::command_list* cmd_list) {
  CallbackScope callback_scope;
  if (!callback_scope || cmd_list == nullptr
      || cmd_list->get_device()->get_api() != reshade::api::device_api::vulkan) {
    return;
  }
  EnsureBarrierObservers(cmd_list->get_device());
  // ReShade notifies before vkBeginCommandBuffer. Clear binding state here,
  // but end the old use lifetime only after the native operation succeeds.
  if (ComputeShadow* const shadow = cmd_list->get_private_data<ComputeShadow>()) {
#if defined(NR_NEXUS_DEV_CONTROL)
    shadow->depth_pass_diagnostics = {};
#endif
    shadow->pipeline = {};
    for (auto& set : shadow->sets) {
      set.order = 0;
      set.pushes.clear();
    }
    shadow->next_order = 0;
    shadow->constants.clear();
    shadow->overflow = false;
    shadow->image_states.clear();
    shadow->native_depth_pass.Reset();
  }
  std::unique_lock lock(command_lists_mutex);
  command_lists[reinterpret_cast<VkCommandBuffer>(cmd_list->get_native())] = {
      cmd_list, cmd_list->get_device()};
}
inline void ForgetCommandList(reshade::api::command_list* cmd_list) {
  RetireScaleSamples(cmd_list);
  ForgetRecordedUses(cmd_list);
  const uint64_t native = cmd_list->get_native();
  guide_submissions.Retire(reinterpret_cast<VkCommandBuffer>(native));
  if (cmd_list->get_private_data<ComputeShadow>() != nullptr) {
    cmd_list->destroy_private_data<ComputeShadow>();
  }
  {
    std::unique_lock lock(command_lists_mutex);
    command_lists.erase(reinterpret_cast<VkCommandBuffer>(native));
  }
  ServiceReleasedFeatures();
}

// Caller holds runtime_mutex.  Returns kCount when NR's runtime is live on
// `device`, else the decline for this evaluate (a runtime not loaded yet or a
// context not observed yet retries on the next one; a failed Init is latched
// and logged once).
inline NrDeclineReason EnsureRuntime(VkDevice device, bool present_owned) {
  if (runtime.device == device) return NrDeclineReason::kCount;
  if (runtime.failed || !LoadDirectApi()) return NrDeclineReason::kNrRuntimeUnavailable;
  const auto next = (present_owned ? NativeWsiDeviceFor(device) : nullptr);
  const auto [instance, physical] = (next != nullptr
      ? std::pair{next->dispatch.instance, next->dispatch.physical} : ContextFor(device));
  if (instance == nullptr || physical == nullptr) return NrDeclineReason::kVkNrPending;
  const auto resolve = [](const char* name) { return GetProcAddress(direct_api.module, name); };
  const auto init_with_dispatch = reinterpret_cast<InitExt2Fn>(resolve("NVSDK_NGX_VULKAN_Init_Ext2"));
  runtime.init = reinterpret_cast<DirectInitVkFn>(resolve("NVSDK_NGX_VULKAN_Init_Ext"));
  runtime.create = reinterpret_cast<Create1Fn>(resolve("NVSDK_NGX_VULKAN_CreateFeature1"));
  runtime.evaluate = reinterpret_cast<EvaluateFn>(resolve("NVSDK_NGX_VULKAN_EvaluateFeature"));
  runtime.release = reinterpret_cast<ReleaseFn>(resolve("NVSDK_NGX_VULKAN_ReleaseFeature"));
  runtime.shutdown = reinterpret_cast<ShutdownDeviceFn>(resolve("NVSDK_NGX_VULKAN_Shutdown1"));
  NVSDK_NGX_Result result = NVSDK_NGX_Result_FAIL_FeatureNotSupported;
  if (runtime.create != nullptr && runtime.evaluate != nullptr && runtime.release != nullptr && runtime.shutdown != nullptr) {
    DirectCallScope direct;
    try {
      const auto path = AddonDirectory();
      if (next != nullptr) {
        if (init_with_dispatch != nullptr) {
          // A layer physical handle is not the application loader wrapper.
          // Default lookup can fast-fail on it before the first evaluation.
          result = init_with_dispatch(kDirectApplicationId, path.c_str(), instance, physical, device,
              next->dispatch.instance_proc, NativeDeviceProc, NVSDK_NGX_Version_API, nullptr);
        }
      } else if (runtime.init != nullptr) {
        result = runtime.init(kDirectApplicationId, path.c_str(), instance,
            physical, device, NVSDK_NGX_Version_API, nullptr);
      }
    } catch (...) {
      result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
    }
  }
  last_result = static_cast<uint32_t>(result);
  if (NVSDK_NGX_FAILED(result)) {
    runtime.failed = true;
    char text[200];
    snprintf(text, sizeof(text),
             "NR's Vulkan Init on the game's device failed with 0x%08x; Vulkan"
             " frames keep the game's image (nr_runtime_unavailable)",
             static_cast<uint32_t>(result));
    Log(reshade::log::level::error, text);
    return NrDeclineReason::kNrRuntimeUnavailable;
  }
  runtime.device = device;
  runtime.present_owned = present_owned;
  Log(reshade::log::level::info, next != nullptr
      ? "NR runtime initialized on the game's Vulkan device with matching next-layer handles and dispatch"
      : "NR runtime initialized on the game's Vulkan device with the observed NGX instance and physical device");
  return NrDeclineReason::kCount;
}

// Caller holds runtime_mutex. Set 0 uses sampled bindings 0..3 and storage
// 4..5. Bindings 6..7 serve the final visibility-aware codec shaders.
inline bool EnsureCodec(reshade::api::device* device) {
  if (codec_programs[kCommitExposure].handle != 0) return true;
  if (codec_failed) return false;
  using namespace reshade::api;
  const descriptor_range ranges[] = {
      {0, 0, 0, 4, shader_stage::all_compute, 1, descriptor_type::texture_shader_resource_view},
      {4, 0, 0, 2, shader_stage::all_compute, 1, descriptor_type::texture_unordered_access_view},
      {6, 0, 0, 2, shader_stage::all_compute, 1, descriptor_type::texture_shader_resource_view},
  };
  pipeline_layout_param params[2];
  params[0].type = pipeline_layout_param_type::push_descriptors_with_ranges;
  params[0].descriptor_table = {3, ranges};
  params[1] = constant_range{0, 0, 0, 28, shader_stage::all_compute};
  const std::span<const std::uint8_t> code[kSpatialEncode] = {
      __vk_legacy_encode, __vk_legacy_decode, __vk_v6_linearize, __vk_v6_autoscale,
      __vk_v6_exposure_scale, __vk_v6_encode, __vk_v6_resolve, __vk_v6_pedestal_reduce,
      __vk_v6_commit, __vk_v6_commit_exposure};
  bool made = device->create_pipeline_layout(2, params, &codec_layout);
  for (uint32_t i = 0; made && i < kSpatialEncode; ++i) {
    shader_desc shader = {code[i].data(), code[i].size(), "main"};
    const pipeline_subobject subobject = {pipeline_subobject_type::compute_shader, 1, &shader};
    made = device->create_pipeline(codec_layout, 1, &subobject, &codec_programs[i]);
  }
  if (!made) {
    codec_failed = true;
    Log(reshade::log::level::error,
        "the Vulkan codec pipelines could not be created; Vulkan frames keep"
        " the game's image (workset_setup_failed)");
    return false;
  }
  const descriptor_range look_ranges[] = {
      {0, 0, 0, 5, shader_stage::all_compute, 1, descriptor_type::texture_shader_resource_view},
      {5, 0, 0, 7, shader_stage::all_compute, 1, descriptor_type::texture_unordered_access_view},
      {12, 0, 0, 1, shader_stage::all_compute, 1, descriptor_type::shader_storage_buffer},
      {13, 0, 0, 1, shader_stage::all_compute, 1, descriptor_type::texture_unordered_access_view},
      {14, 0, 0, 2, shader_stage::all_compute, 1, descriptor_type::texture_unordered_access_view},
      {16, 0, 0, 2, shader_stage::all_compute, 1, descriptor_type::texture_shader_resource_view},
      {18, 0, 0, 2, shader_stage::all_compute, 1, descriptor_type::texture_unordered_access_view},
  };
  pipeline_layout_param look_params[2];
  look_params[0].type = pipeline_layout_param_type::push_descriptors_with_ranges;
  look_params[0].descriptor_table = {static_cast<uint32_t>(std::size(look_ranges)), look_ranges};
  look_params[1] = constant_range{0, 0, 0, sizeof(look::Constants) / 4, shader_stage::all_compute};
  shader_desc band_shader = {__vk_look_band.data(), __vk_look_band.size(), "main"};
  shader_desc compose_shader = {__vk_look_compose.data(), __vk_look_compose.size(), "main"};
  const pipeline_subobject band = {pipeline_subobject_type::compute_shader, 1, &band_shader};
  const pipeline_subobject compose = {pipeline_subobject_type::compute_shader, 1,
                                      &compose_shader};
  if (!device->create_pipeline_layout(2, look_params, &look_layout)
      || !device->create_pipeline(look_layout, 1, &band, &look_band)
      || !device->create_pipeline(look_layout, 1, &compose, &look_compose)) {
    look_compose = {};
    look_unavailable = true;
    Log(reshade::log::level::error,
        "NR look stage off for this session on Vulkan: its programs could not be"
        " created; Neural Rendering continues without it");
  }
  return true;
}

inline void DestroyControlMaskPipeline(reshade::api::device* device, ControlMaskPipeline* pipeline) {
  if (pipeline->program.handle != 0) {
    device->destroy_pipeline(pipeline->program);
  }
  if (pipeline->layout.handle != 0) {
    device->destroy_pipeline_layout(pipeline->layout);
  }
  *pipeline = {};
}

// The native pipeline is independent of the optional estimated-depth storage image.
inline bool EnsureControlMaskPipeline(reshade::api::device* device, bool estimated_depth = false) {
  auto& pipeline = (estimated_depth ? estimated_control_mask_pipeline : native_control_mask_pipeline);
  if (pipeline.program.handle != 0) return true;
  if (pipeline.failed) return false;
  using namespace reshade::api;
  const descriptor_range ranges[] = {
      {0, 0, 0, 1, shader_stage::all_compute, 1, descriptor_type::texture_shader_resource_view},
      {4, 0, 0, 1, shader_stage::all_compute, 1, descriptor_type::texture_unordered_access_view},
      {1, 0, 0, 1, shader_stage::all_compute, 1, descriptor_type::texture_shader_resource_view},
      {5, 0, 0, 1, shader_stage::all_compute, 1, descriptor_type::texture_unordered_access_view},
  };
  pipeline_layout_param params[2];
  params[0].type = pipeline_layout_param_type::push_descriptors_with_ranges;
  params[0].descriptor_table = {(estimated_depth ? 4u : 3u), ranges};
  params[1] = constant_range{0, 0, 0, 28, shader_stage::all_compute};
  bool made = device->create_pipeline_layout(2, params, &pipeline.layout);
  if (made) {
    shader_desc shader = (estimated_depth
        ? shader_desc{__vk_control_mask_estimated.data(), __vk_control_mask_estimated.size(), "main"}
        : shader_desc{__vk_control_mask.data(), __vk_control_mask.size(), "main"});
    const pipeline_subobject subobject = {pipeline_subobject_type::compute_shader, 1, &shader};
    made = device->create_pipeline(pipeline.layout, 1, &subobject, &pipeline.program);
  }
  if (made) return true;
  DestroyControlMaskPipeline(device, &pipeline);
  pipeline.failed = true;
  if (estimated_depth) {
    Log(reshade::log::level::warning,
        "ControlMask estimated-depth pipeline is unavailable on Vulkan; other mask rules continue");
  } else if (!control_mask_pipeline_logged.exchange(true, std::memory_order_relaxed)) {
    Log(reshade::log::level::warning,
        "ControlMask is unavailable on Vulkan because its pipeline could not be created; NR continues unmasked");
  }
  return false;
}

struct ControlMaskConstants {
  uint32_t width, height, mode, rect_width, rect_height;
  float red, green, blue;
  uint32_t depth_base_x, depth_base_y, depth_width, depth_height;
  uint32_t depth_encoding;
  float depth_near, depth_far;
  uint32_t motion_enabled;
  uint32_t motion_base_x, motion_base_y, motion_width, motion_height;
  float motion_scale_x, motion_scale_y, motion_start, motion_end;
  uint32_t depth_range_pass;
  uint32_t padding;
  std::array<uint32_t, 2> packed_depth_view;
};
static_assert(sizeof(ControlMaskConstants) == 28 * sizeof(uint32_t));

inline void RecordControlMaskDispatch(reshade::api::command_list* cmd,
                                     const NVSDK_NGX_Resource_VK* depth,
                                     const NVSDK_NGX_Resource_VK* motion,
                                     reshade::api::resource_view depth_view,
                                     reshade::api::resource_view motion_view,
                                     reshade::api::resource_view mask_view,
                                     ControlMaskConstants dispatch,
                                     reshade::api::resource depth_range_image = {},
                                     reshade::api::resource_view depth_range_view = {}) {
  using namespace reshade::api;
  const bool estimated_depth = dispatch.depth_encoding == 2u
      && depth_range_image.handle != 0 && depth_range_view.handle != 0
      && estimated_control_mask_pipeline.program.handle != 0;
  if (!estimated_depth && dispatch.depth_encoding == 2u) {
    // Never treat relative inverse depth as native depth in the fallback.
    depth = nullptr;
    dispatch.depth_width = 0;
    dispatch.depth_height = 0;
    dispatch.depth_encoding = 0;
  }
  const auto& pipeline = (estimated_depth ? estimated_control_mask_pipeline : native_control_mask_pipeline);
  const descriptor_table_update depth_update{
      {}, 0, 0, 1, descriptor_type::texture_shader_resource_view, &depth_view};
  const descriptor_table_update mask_update{
      {}, 4, 0, 1, descriptor_type::texture_unordered_access_view, &mask_view};
  const descriptor_table_update motion_update{
      {}, 1, 0, 1, descriptor_type::texture_shader_resource_view, &motion_view};
  std::optional<SampledInputScope> sampled_depth;
  std::optional<SampledInputScope> sampled_motion;
  if (depth != nullptr) {
    sampled_depth.emplace(cmd, depth);
  }
  if (motion != nullptr) {
    sampled_motion.emplace(cmd, motion);
  }
  cmd->bind_pipeline(pipeline_stage::all_compute, pipeline.program);
  cmd->push_descriptors(shader_stage::all_compute, pipeline.layout, 0, depth_update);
  cmd->push_descriptors(shader_stage::all_compute, pipeline.layout, 0, mask_update);
  cmd->push_descriptors(shader_stage::all_compute, pipeline.layout, 0, motion_update);
  if (estimated_depth) {
    cmd->push_descriptors(shader_stage::all_compute, pipeline.layout, 0,
                          {{}, 5, 0, 1, descriptor_type::texture_unordered_access_view, &depth_range_view});
    if (dispatch.depth_range_pass != 0) {
      const resource_usage storage = resource_usage::unordered_access;
      Barrier(cmd, 1, &depth_range_image, &storage, &storage);
      cmd->push_constants(shader_stage::all_compute, pipeline.layout, 1, 0, 28, &dispatch);
      cmd->dispatch(1, 1, 1);
      Barrier(cmd, 1, &depth_range_image, &storage, &storage);
      dispatch.depth_range_pass = 0;
    }
  }
  cmd->push_constants(shader_stage::all_compute, pipeline.layout, 1, 0, 28, &dispatch);
  cmd->dispatch((dispatch.width + 15) / 16, (dispatch.height + 15) / 16, 1);
}

inline void SetControlMaskParameters(NVSDK_NGX_Parameter* parameters,
                                     NVSDK_NGX_Resource_VK* mask,
                                     uint32_t width, uint32_t height, uint32_t blend) {
  parameters->Set("DLSSNR.ControlMask", mask);
  NVSDK_NGX_Parameter_SetUI(parameters, "DLSSNR.ControlMaskSubrectBaseX", 0);
  NVSDK_NGX_Parameter_SetUI(parameters, "DLSSNR.ControlMaskSubrectBaseY", 0);
  NVSDK_NGX_Parameter_SetUI(parameters, "DLSSNR.ControlMaskSubrectWidth", width);
  NVSDK_NGX_Parameter_SetUI(parameters, "DLSSNR.ControlMaskSubrectHeight", height);
  NVSDK_NGX_Parameter_SetUI(parameters, "DLSSNR.MaskBlendMode", blend);
}

inline reshade::api::format PresentViewFormat(VkFormat native_format) {
  using reshade::api::format;
  switch (native_format) {
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_R8G8B8A8_UNORM: return format::r8g8b8a8_unorm;
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM: return format::b8g8r8a8_unorm;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return format::r10g10b10a2_unorm;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return format::r16g16b16a16_float;
    default: return format::unknown;
  }
}

inline NVSDK_NGX_Resource_VK ImageResource(reshade::api::resource_view view,
                                           reshade::api::resource image, uint32_t width,
                                           uint32_t height, bool read_write,
                                           VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT) {
  NVSDK_NGX_Resource_VK resource = {};
  resource.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW;
  resource.ReadWrite = read_write;
  resource.Resource.ImageViewInfo = {
      reinterpret_cast<VkImageView>(view.handle), reinterpret_cast<VkImage>(image.handle),
      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, format, width, height};
  return resource;
}

// After the game's DLSS evaluate succeeded on `command_buffer`.  Returns the
// decline for this evaluate, kCount when NR ran.
// The divisor readout's record half (see ScaleSample): `scale` rests in
// SHADER_READ_ONLY and is written for this frame.
inline void SampleScale(reshade::api::command_list* cmd, reshade::api::device* api_device,
                        reshade::api::resource scale, uint32_t workset, bool guarded) {
  using namespace reshade::api;
  namespace probe = norm_trace::guard_probe;
  if (scale_calls++ % probe::kEvery != 0) return;
  std::lock_guard lock(scale_samples_mutex);
  if (scale_readback.handle == 0) {
    // ReShade does not invalidate noncoherent GPU-to-CPU allocations on
    // map. CPU-to-GPU requests HOST_COHERENT, and is equally legal as a
    // transfer destination; this tiny readout needs that visibility guarantee.
    if (!api_device->create_resource(
            resource_desc(probe::kSlots * 4 * sizeof(float), memory_heap::cpu_to_gpu,
                          resource_usage::copy_dest),
            nullptr, resource_usage::cpu_access, &scale_readback)) {
      divisor_lost.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    void* mapped = nullptr;
    if (!api_device->map_buffer_region(scale_readback, 0, UINT64_MAX, map_access::read_write,
                                       &mapped)) {
      api_device->destroy_resource(scale_readback);
      scale_readback = {};
      divisor_lost.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    scale_mapped = static_cast<float*>(mapped);
  }
  for (uint32_t i = 0; i < probe::kSlots; ++i) {
    ScaleSample& sample = scale_samples[i];
    if (!sample.recorded || !sample.retired) continue;
    const float* const texel = scale_mapped + i * 4;
    if (texel[0] == norm_trace::kUnwritten) {
      divisor_lost.fetch_add(1, std::memory_order_relaxed);
    } else {
      divisor_last.store(texel[0], std::memory_order_relaxed);
      divisor_reads.fetch_add(1, std::memory_order_relaxed);
    }
    if (sample.guarded) probe::Publish(texel, sample.workset);
    sample = {};
  }
  uint32_t scanned = 0;
  while (scanned < probe::kSlots && scale_samples[scale_head].recorded) {
    scale_head = (scale_head + 1) % probe::kSlots;
    ++scanned;
  }
  if (scanned == probe::kSlots) {
    divisor_lost.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  ScaleSample& sample = scale_samples[scale_head];
  float* const texel = scale_mapped + scale_head * 4;
  scale_head = (scale_head + 1) % probe::kSlots;
  texel[0] = norm_trace::kUnwritten;
  const resource list[] = {scale, scale_readback};
  const resource_usage before[] = {resource_usage::shader_resource, resource_usage::cpu_access};
  const resource_usage after[] = {resource_usage::copy_source, resource_usage::copy_dest};
  Barrier(cmd, 2, list, before, after);
  cmd->copy_texture_to_buffer(scale, 0, nullptr, scale_readback,
                              (&sample - scale_samples) * 4 * sizeof(float), 0, 0);
  Barrier(cmd, 2, list, after, before);
  sample = {true, guarded, workset, cmd, false};
}

inline capability::Input UpscaledExecutionInput(bool ray_reconstruction) {
  std::shared_lock lock(present_restore_configuration.mutex);
  capability::Input input{
      .api = capability::Api::VULKAN,
      .backend = capability::Backend::NATIVE,
      .plan = RequestedStagePlan(ray_reconstruction, capability::Api::VULKAN),
      .main_resolution = {.follow_input = nr_follow_input_res.load(), .scale = nr_resolution_scale.load()},
      .mode = capability::GeometryMode::EXECUTION};
  if (input.plan.valid && input.plan.group_count == 1) {
    // The Vulkan adapter only records after SR. Keep the original request so
    // preview can report the unsupported insertion point independently.
    input.plan.groups[0].stage = stage_plan::Stage::UPSCALED;
    std::fill_n(input.plan.effective.begin(), input.plan.pass_count, stage_plan::Stage::UPSCALED);
    for (uint32_t pass = 1; pass < input.plan.pass_count; ++pass) {
      input.resolutions[pass - 1].mode = pass_resolution_mode[pass - 1].load();
    }
  }
  return input;
}

struct PresentGuideEvidence {
  enum class Depth { UNAVAILABLE, NATIVE, ESTIMATED };
  VkColorSpaceKHR color_space = VK_COLOR_SPACE_MAX_ENUM_KHR;
  reshade::api::resource_view visibility{};
  uint32_t width = 0, height = 0;
  Depth depth = Depth::UNAVAILABLE;
  ControlMaskDepthFrame depth_frame;
  ControlMaskDepthFrame accepted_depth_frame;
  temporal_guides::Frame look_source;
  VkQueue look_queue = VK_NULL_HANDLE;
  VkImage look_motion = VK_NULL_HANDLE;
  look::AccumulationMotion look_origin = look::AccumulationMotion::NONE;
  std::shared_ptr<look::ColorDelivery>* look_delivery = nullptr;
};

// An intermediate FP16 image can be exposure-relative. A swapchain declared
// as scRGB has a known unit, and HDR10 uses BT.2020 primaries even in Auto.
inline codec::SourceUnits FrameSourceUnits(uint8_t hdr_mode, VkColorSpaceKHR color_space) {
  const uint32_t encoding = source_encoding.load(std::memory_order_relaxed);
  auto units = InterpretSourceUnits(hdr_mode, encoding);
  if (encoding == 0u) {
    if (color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
      units = {codec::Encoding::Pq, true, 10000.f, true};
    } else if (color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT && !units.absolute) {
      units = {codec::Encoding::Linear, true, 80.f, false};
    }
  }
  return units;
}

#if defined(NR_NEXUS_DEV_CONTROL)
#include "sr/dev_output_marker_vk.hpp"
#endif

inline NrDeclineReason ProcessNr(VkCommandBuffer command_buffer,
                                 const NVSDK_NGX_Handle* handle,
                                 const NVSDK_NGX_Parameter* parameters,
                                 capability::Input input,
                                 reshade::api::command_list* immediate = nullptr,
                                 PresentGuideEvidence present_guides = {},
                                 bool* evaluated_model = nullptr) {
  if (evaluated_model != nullptr) {
    *evaluated_model = false;
  }
  using namespace reshade::api;
  command_list* cmd = immediate;
  if (cmd == nullptr) {
    std::shared_lock lock(command_lists_mutex);
    const auto found = command_lists.find(command_buffer);
    if (found != command_lists.end()) cmd = found->second.list;
  }
  if (cmd == nullptr) return NrDeclineReason::kMalformedEvaluate;
  reshade::api::device* const api_device = cmd->get_device();
  const VkDevice device = reinterpret_cast<VkDevice>(api_device->get_native());
  const ngx_serial::Call ngx_turn;
  {
    RuntimeLock owner_lock(runtime_mutex);
    if (game_api_device.load(std::memory_order_relaxed) == nullptr) {
      game_device.store(device, std::memory_order_relaxed);
      game_api_device.store(api_device, std::memory_order_relaxed);
    }
    if (api_device != game_api_device.load(std::memory_order_relaxed)) {
      // This session has one runtime/codec owner. Serving a second device
      // would bind the owner's pipelines and readback in this device's
      // command buffer, so the frame keeps the game's image; the owner is
      // released when its device is destroyed (OnDestroyGameDevice).
      if (owner_mismatches.fetch_add(1, std::memory_order_relaxed) == 0) {
        Log(reshade::log::level::warning,
            "DLSS evaluates use a second Vulkan device; NR's runtime and codec"
            " belong to the first device, so those frames keep the game's image"
            " (vk_owner_mismatch)");
      }
      return NrDeclineReason::kVkOwnerMismatch;
    }
  }
  // Outside runtime_mutex: the query reaches the Windows loader
  // (runtime_lock.hpp). The owner it reads cannot change meanwhile; only
  // the owner's destruction clears it, and this evaluate records on it.
  if (input.plan.valid) {
    CheckExtensions();
  }
  RuntimeLock lock(runtime_mutex);
  const auto found = features.find(handle);
  if (found == features.end()) return NrDeclineReason::kNgxNotDlssEvaluation;
  Feature& feature = found->second;
  if (feature.device == nullptr) feature.device = api_device;
  if (feature.device == api_device && feature.ngx.source_generation != 0) {
    configuration_facts = {.source = handle, .source_generation = feature.ngx.source_generation,
                           .ray_reconstruction = feature.id == kFeatureDlssd};
    stage_source_rr.store(configuration_facts.ray_reconstruction, std::memory_order_relaxed);
    stage_source_api.store(capability::Api::VULKAN, std::memory_order_relaxed);
  }
  if (!input.plan.valid) return NrDeclineReason::kStagePlanUnavailable;
  if (extension_state.load(std::memory_order_relaxed) == 2) {
    return NrDeclineReason::kVkExtensionMissing;
  }
  auto* const parameter_block = const_cast<NVSDK_NGX_Parameter*>(parameters);
  const auto resource_vk = [&](const char* name) {
    void* pointer = nullptr;
    parameter_block->Get(name, &pointer);
    auto* const resource = static_cast<NVSDK_NGX_Resource_VK*>(pointer);
    return resource != nullptr && resource->Type == NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW
                   && resource->Resource.ImageViewInfo.Image != nullptr
                   && resource->Resource.ImageViewInfo.ImageView != nullptr
               ? resource
               : nullptr;
  };
  NVSDK_NGX_Resource_VK* const output = resource_vk(NVSDK_NGX_Parameter_Output);
  NVSDK_NGX_Resource_VK* const depth = resource_vk(NVSDK_NGX_Parameter_Depth);
  NVSDK_NGX_Resource_VK* const motion = resource_vk(NVSDK_NGX_Parameter_MotionVectors);
  if (depth == nullptr || motion == nullptr) return NrDeclineReason::kNgxMissingGuides;
  if (output == nullptr || !output->ReadWrite) return NrDeclineReason::kNgxOutputGeometry;
  const NVSDK_NGX_ImageViewInfo_VK& out = output->Resource.ImageViewInfo;
  const resource output_image = {reinterpret_cast<uint64_t>(out.Image)};
  resource_desc output_desc = api_device->get_resource_desc(output_image);
  // An FFX/XeSS output only needs storage for SR. The inline NR codec
  // additionally copies it before editing, which requires TRANSFER_SRC.
  if (feature.ngx.sr_binding.source != sr::Source::NATIVE
      && (output_desc.usage & resource_usage::copy_source) == 0) return NrDeclineReason::kNgxOutputGeometry;
  if (input.vulkan_present_route) {
    // The Present owner created this view from the actual swapchain format.
    // ReShade reports a mutable resource family as typeless, even though this
    // particular view has a concrete Vulkan representation.
    output_desc.texture.format = PresentViewFormat(out.Format);
  }
  if (out.SubresourceRange.baseMipLevel >= output_desc.texture.levels
      || out.SubresourceRange.baseArrayLayer >= output_desc.texture.depth_or_layers) {
    return NrDeclineReason::kNgxOutputGeometry;
  }
  const uint32_t resource_width = std::max(1u, output_desc.texture.width >> out.SubresourceRange.baseMipLevel);
  const uint32_t resource_height = std::max(1u, output_desc.texture.height >> out.SubresourceRange.baseMipLevel);
  const uint32_t output_subresource = out.SubresourceRange.baseMipLevel
      + out.SubresourceRange.baseArrayLayer * output_desc.texture.levels;
  const bool subrects = GetInt(parameters, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects,
                              feature.ngx.output_subrects_enabled ? 1 : 0) != 0;
  uint32_t output_x = subrects ? GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X) : 0;
  uint32_t output_y = subrects ? GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y) : 0;
  const uint32_t evaluate_width = GetUInt(parameters, NVSDK_NGX_Parameter_OutWidth);
  const uint32_t evaluate_height = GetUInt(parameters, NVSDK_NGX_Parameter_OutHeight);
  uint32_t width = resource_width;
  uint32_t height = resource_height;
  if (nr_output_rect.load() != 2u) {
    // As on D3D12, the create contract wins: NGX's evaluate helper does not
    // write OutWidth/OutHeight, so a shared parameter block can contain a
    // stale render size. The Declared override preserves the older reading.
    width = nr_output_rect.load() != 1u && feature.ngx.declared_output_width != 0
                ? feature.ngx.declared_output_width : evaluate_width != 0 ? evaluate_width : width;
    height = nr_output_rect.load() != 1u && feature.ngx.declared_output_height != 0
                 ? feature.ngx.declared_output_height : evaluate_height != 0 ? evaluate_height : height;
  }
  if (output_x >= resource_width || output_y >= resource_height) output_x = output_y = 0;
  width = std::min(width, resource_width - output_x);
  height = std::min(height, resource_height - output_y);
  // HdrMode 1 (scene-linear) for float outputs, 0 (display-encoded) for
  // UNORM; an sRGB or other format keeps the game's image, named once.
  uint32_t hdr_mode = 0;
  switch (output_desc.texture.format) {
    case format::r16g16b16a16_float:
    case format::r11g11b10_float:
    case format::r32g32b32a32_float:
      hdr_mode = 1;
      break;
    case format::r8g8b8a8_unorm:
    case format::b8g8r8a8_unorm:
    case format::r10g10b10a2_unorm:
    case format::b10g10r10a2_unorm:
      break;
    default: {
      static std::atomic_bool logged{false};
      if (!logged.exchange(true)) {
        Log(reshade::log::level::warning,
            "the game's Vulkan DLSS output has format "
                + std::to_string(static_cast<uint32_t>(output_desc.texture.format))
                + ", which the Vulkan codec does not read; those frames keep the"
                  " game's image (workset_setup_failed)");
      }
      return NrDeclineReason::kWorksetSetupFailed;
    }
  }
  if (width == 0 || height == 0) {
    return NrDeclineReason::kNgxOutputGeometry;
  }
  const auto& group = input.plan.groups[0];
  auto& geometry = input.geometry[static_cast<size_t>(group.stage)];
  geometry = {.reference_width = width, .reference_height = height};
  const auto evaluated = capability::EvaluateGroup(input, 0);
  if (!evaluated.decision.CanSubmit()) return NrDeclineReason::kStageResolutionBackend;
  width = evaluated.working_sizes[group.begin].width;
  height = evaluated.working_sizes[group.begin].height;
  const auto visibility = (input.vulkan_present_route && output_x == 0 && output_y == 0
      && width == present_guides.width && height == present_guides.height ? present_guides.visibility : resource_view{});

  // Share D3D12's content inference: 10-bit UNORM is PQ only when the
  // game's create contract says HDR; SDR 10-bit surfaces stay SDR.
  if (present_guides.color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
    hdr_mode = 2u;
  } else if ((feature.create_flags & NVSDK_NGX_DLSS_Feature_Flags_IsHDR) != 0) {
    hdr_mode = output_desc.texture.format == format::r10g10b10a2_unorm
                    || output_desc.texture.format == format::b10g10r10a2_unorm
                   ? 2u
                   : std::max(hdr_mode, 1u);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (edit_trace_enabled.load(std::memory_order_relaxed) && !input.vulkan_present_route
      && group.stage == stage_plan::Stage::UPSCALED
      && (feature.ngx.sr_sequence == 1 || feature.ngx.sr_sequence % 60 == 0)) {
    std::ostringstream text;
    text << "Vulkan SR source contract stage=after_sr sequence=" << feature.ngx.sr_sequence
         << " vk_view_format=" << static_cast<uint32_t>(out.Format)
         << " resource_format=" << static_cast<uint32_t>(output_desc.texture.format)
         << " flags_known=" << feature.sr_create_flags_known
         << " create_flags=" << feature.create_flags
         << " is_hdr=" << ((feature.create_flags & NVSDK_NGX_DLSS_Feature_Flags_IsHDR) != 0)
         << " hdr_mode=" << hdr_mode << " resource=" << resource_width << 'x' << resource_height;
    Log(reshade::log::level::info, text.str());
  }
#endif
  if (const NrDeclineReason decline = EnsureRuntime(
          game_device.load(std::memory_order_relaxed), input.vulkan_present_route);
      decline != NrDeclineReason::kCount) {
    return decline;
  }
  if (!EnsureCodec(api_device)) return NrDeclineReason::kWorksetSetupFailed;
  DrainRetiredFeature(&feature);

  const uint32_t render_width =
      GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width,
              depth->Resource.ImageViewInfo.Width);
  const uint32_t render_height =
      GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height,
              depth->Resource.ImageViewInfo.Height);
  const uint32_t depth_base_x =
      GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X);
  const uint32_t depth_base_y =
      GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y);
  const NVSDK_NGX_ImageViewInfo_VK& depth_info = depth->Resource.ImageViewInfo;
  const uint32_t motion_x = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X);
  const uint32_t motion_y = GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y);
  const NVSDK_NGX_ImageViewInfo_VK& motion_info = motion->Resource.ImageViewInfo;
  const MotionWindow motion_window = ResolveMotionWindow(
      feature.create_flags, motion_x, motion_y, render_width, render_height,
      width, height, motion_info.Width, motion_info.Height);
  const uint32_t motion_width = motion_window.width;
  const uint32_t motion_height = motion_window.height;
  FeatureState motion_contract;
  motion_contract.has_motion_scale_x = GetFloatIfPresent(
      parameters, NVSDK_NGX_Parameter_MV_Scale_X, motion_contract.motion_scale_x);
  motion_contract.has_motion_scale_y = GetFloatIfPresent(
      parameters, NVSDK_NGX_Parameter_MV_Scale_Y, motion_contract.motion_scale_y);
  ResolveMotionScale(&motion_contract);
  const float motion_scale_x = motion_contract.motion_scale_x;
  const float motion_scale_y = motion_contract.motion_scale_y;
  const auto read_jitter = [&] {
    EvaluationContract native_jitter;
    native_jitter.input_width = render_width;
    native_jitter.input_height = render_height;
    native_jitter.has_jitter = GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_Jitter_Offset_X, native_jitter.jitter_x)
        && GetFloatIfPresent(parameters, NVSDK_NGX_Parameter_Jitter_Offset_Y, native_jitter.jitter_y);
    return LookJitter(native_jitter);
  };
  const bool spatial_requested = nr_foveated_enabled.load(std::memory_order_relaxed) && !input.vulkan_present_route;
  const auto jitter = (spatial_requested ? read_jitter() : std::nullopt);
  const temporal_guides::Rect spatial_region{output_x, output_y, width, height};
  const auto spatial_settings = (spatial_requested ? ReadFoveatedLayout() : foveated_nr::kDefaultLayout);
  const auto spatial_work_axes = (spatial_requested ? foveated_nr::MakeCenterAxes(spatial_settings)
                                                    : std::array<foveated_nr::FoveatedAxis, 2>{});
  const auto compact = (spatial_requested ? FoveatedWorkSize({width, height}, spatial_work_axes)
                                          : adaptive_resolution::Sizes::value_type{});
  const auto* shadow = cmd->get_private_data<ComputeShadow>();
  VkQueue spatial_queue = VK_NULL_HANDLE;
  std::optional<look::AccumulationMotionMap> spatial_mapping;
  bool spatial_history_ready = false;
  // A replay can discard an initialized layout or overwrite a newer model history.
  if (spatial_requested && hdr_mode == 0
      && group.count == 1 && group.stage == stage_plan::Stage::UPSCALED && !control_mask_enabled.load()
      && !look_mode.load() && look_upsample.load() == look::kUpsampleClassic && !edit_reuse_enabled.load()
      && shadow != nullptr && shadow->one_time_submit && feature.ngx.sr_sequence != 0
      && jitter && !motion_window.outside && depth_base_x <= depth_info.Width && depth_base_y <= depth_info.Height
      && render_width <= depth_info.Width - depth_base_x && render_height <= depth_info.Height - depth_base_y
      && (compact.width < width || compact.height < height)
      && !SpatialRetryBlocked(feature.ngx, compact.width, compact.height)) {
    const auto can_sample = [&](const NVSDK_NGX_ImageViewInfo_VK& info) {
      const auto address = reinterpret_cast<uint64_t>(info.Image);
      const auto found = shadow->image_states.find(address);
      const auto& range = info.SubresourceRange;
      if (found == shadow->image_states.end() || range.baseMipLevel != 0 || range.baseArrayLayer != 0
          || range.levelCount != 1 || range.layerCount != 1 || range.aspectMask == 0
          || (found->second.aspects & range.aspectMask) != range.aspectMask) return false;
      if (found->second.layout != kLayoutReadOnly
          && ((found->second.layout != kLayoutGeneral && found->second.layout != kLayoutReadOnlyOptimal)
              || native_barrier.load(std::memory_order_acquire) == nullptr
              || !layout_observation_complete.load(std::memory_order_acquire))) return false;
      const auto desc = api_device->get_resource_desc({address});
      return desc.type == resource_type::texture_2d && desc.texture.samples == 1
          && (desc.usage & resource_usage::shader_resource) != resource_usage::undefined;
    };
    const auto mv = motion_info.Format;
    const bool float_motion = mv == VK_FORMAT_R16G16_SFLOAT || mv == VK_FORMAT_R32G32_SFLOAT
        || mv == VK_FORMAT_R16G16B16A16_SFLOAT || mv == VK_FORMAT_R32G32B32A32_SFLOAT;
    if (float_motion && ControlMaskDepthFormat(depth_info.Format) && motion_info.Image != depth_info.Image
        && motion_info.Image != out.Image && depth_info.Image != out.Image && can_sample(motion_info) && can_sample(depth_info)) {
      spatial_queue = BorrowedPrimaryQueue(device, command_buffer);
    }
    if (spatial_queue != VK_NULL_HANDLE) {
      const auto& previous = feature.spatial_previous;
      spatial_history_ready = previous && previous->region == spatial_region && previous->layout == spatial_settings
          && previous->sequence + 1 == feature.ngx.sr_sequence && previous->submission->expected == spatial_queue
          && previous->submission->latest.load(std::memory_order_acquire) != 0;
      spatial_mapping = look::MapAccumulationMotion({
          .origin = look::AccumulationMotion::NATIVE, .units = look::MotionDisplacement::GRID_PIXELS,
          .sample_raster = look::MotionRaster::JITTERED,
          .displacement_raster = ((feature.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0
              ? look::MotionRaster::JITTERED : look::MotionRaster::UNJITTERED),
          .color_raster = look::MotionRaster::UNJITTERED,
          .sampled_region = {motion_x, motion_y, motion_width, motion_height}, .visible_source = {0, 0, width, height},
          .texture_size = {motion_info.Width, motion_info.Height}, .full_source_size = {width, height}, .work_size = {1, 1},
          .velocity_scale = {motion_scale_x * motion_scale_x_multiplier.load(), motion_scale_y * motion_scale_y_multiplier.load()},
          .current_jitter = jitter, .previous_jitter = (spatial_history_ready ? previous->jitter : *jitter)});
    }
  }
  if (spatial_mapping && codec_programs[kSpatialGuides].handle == 0 && !spatial_codec_failed) {
    const std::span<const uint8_t> code[] = {
        __vk_foveated_nr_sdr_encode, __vk_foveated_nr_sdr_decode, __vk_foveated_nr_guides};
    static_assert(std::size(code) == kProgramCount - kSpatialEncode);
    for (uint32_t index = kSpatialEncode; index < kProgramCount; ++index) {
      const auto bytes = code[index - kSpatialEncode];
      shader_desc shader{bytes.data(), bytes.size(), "main"};
      const pipeline_subobject object{pipeline_subobject_type::compute_shader, 1, &shader};
      if (api_device->create_pipeline(codec_layout, 1, &object, &codec_programs[index])) continue;
      spatial_codec_failed = true;
      for (uint32_t made = kSpatialEncode; made <= index; ++made) {
        if (codec_programs[made].handle == 0) continue;
        api_device->destroy_pipeline(codec_programs[made]);
        codec_programs[made] = {};
      }
      break;
    }
  }
  bool spatial = spatial_mapping.has_value() && !spatial_codec_failed && codec_programs[kSpatialGuides].handle != 0;
  if (spatial) {
    const auto pending = std::ranges::find_if(feature.worksets, [&](const Workset& set) {
      return set.spatial_queue == spatial_queue && set.output == out.Image
          && set.width == width && set.height == height && set.spatial_use != nullptr;
    });
    if (pending != feature.worksets.end() && pending->spatial_use->latest.load(std::memory_order_acquire) == 0) {
      if (pending->spatial_use->recording_ended.load(std::memory_order_acquire) && RecordedUseComplete(pending->use_id)) {
        DestroyWorkset(api_device, *pending);
        feature.worksets.erase(pending);
      } else {
        spatial = false;
      }
    }
  }
  if (!spatial) {
    spatial_queue = VK_NULL_HANDLE;
  }
  const auto model_size = (spatial ? compact : adaptive_resolution::Sizes::value_type{width, height});
  const uint32_t model_flags = (spatial ? feature.create_flags
      & ~(NVSDK_NGX_DLSS_Feature_Flags_MVJittered | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes) : feature.create_flags);
  const auto current_units = FrameSourceUnits(static_cast<uint8_t>(hdr_mode), present_guides.color_space);
  auto workset = std::find_if(feature.worksets.begin(), feature.worksets.end(),
                              [&](const Workset& w) {
                                return w.output == out.Image && w.width == width
                                    && w.height == height && w.output_format == output_desc.texture.format
                                    && w.hdr_mode == hdr_mode && w.model_width == model_size.width
                                    && w.model_height == model_size.height && w.spatial_queue == spatial_queue;
                              });
  if (workset == feature.worksets.end()) {
    if (feature.worksets.size() >= std::max(1u, max_worksets.load())) {
      // All views in this set name its own scratch, never the game's output.
      // A completed recording therefore permits a same-contract re-key
      // without allocating another set of full-resolution images.
      workset = std::find_if(feature.worksets.begin(), feature.worksets.end(),
                             [&](const Workset& candidate) {
                               return candidate.width == width
                                   && candidate.height == height
                                   && candidate.output_format == output_desc.texture.format
                                   && candidate.hdr_mode == hdr_mode && candidate.model_width == model_size.width
                                   && candidate.model_height == model_size.height && candidate.spatial_queue == spatial_queue
                                   && RecordedUseComplete(candidate.use_id);
                             });
      if (workset != feature.worksets.end()) {
        workset->output = out.Image;
      } else {
        auto oldest = std::min_element(feature.worksets.begin(), feature.worksets.end(),
                                       [](const Workset& a, const Workset& b) {
                                         return a.last_used < b.last_used;
                                       });
        if (workset_free_policy.load(std::memory_order_relaxed) == 0
            && RecordedUseComplete(oldest->use_id)) {
          DestroyWorkset(api_device, *oldest);
        } else {
          feature.retired_worksets.push_back(std::move(*oldest));
        }
        feature.worksets.erase(oldest);
        workset = feature.worksets.end();
      }
    }
    if (workset == feature.worksets.end()) {
      Workset created{.output = out.Image, .width = width, .height = height, .output_format = output_desc.texture.format,
          .model_width = model_size.width, .model_height = model_size.height, .spatial_queue = spatial_queue};
      created.hdr_mode = static_cast<uint8_t>(hdr_mode);
      created.units = current_units;
      created.id = next_workset_id++;
      created.use_id = next_use_id++;
      feature.worksets.push_back(created);
      std::ostringstream text;
      text << "Vulkan NR workset " << width << 'x' << height << " (output format "
           << static_cast<uint32_t>(output_desc.texture.format) << ", codec ";
      if (hdr_mode == 0) {
        text << "legacy";
      } else {
        text << "v6: encoding " << V6EncodingConstant(created.units)
             << (created.units.absolute ? ", absolute units" : ", relative units");
      }
      text << ") on the game's DLSS feature";
      Log(reshade::log::level::info, text.str());
      workset = feature.worksets.end() - 1;
    }
  }
  if (workset->units.encoding != current_units.encoding
      || workset->units.absolute != current_units.absolute
      || workset->units.unit_nits != current_units.unit_nits
      || workset->units.bt2020 != current_units.bt2020) {
    // These are recorded constants, not an allocation contract. Reuse the
    // scratch images instead of retaining a full image set for every tick
    // of the source-units slider until the game's DLSS feature is released.
    workset->units = current_units;
    feature.ngx.norm.primed = false;
    for (NrFeatureSlot& slot : feature.slots) slot.pending_reset = true;
  }
  const uint32_t stack = group.count;
  // Explicit zero strength on an HDR frame: nothing is recorded and the
  // game's output passes through bit-identical (ChainActive).
  if (hdr_mode != 0 && !ChainActive(*workset, stack)) {
    return NrDeclineReason::kZeroStrengthPassthrough;
  }

  // Feature 18 per stack pass at the output size.  A pass is created on this
  // command buffer and first evaluated on the next frame's: same-frame create
  // and evaluate is the shape that produced garbage frames and hangs on D3D12
  // (EnsureNrFeature, frame-ahead maturation).  Pass 0 missing keeps the
  // game's image this frame; pass p missing runs the p matured passes.
  if (feature.nr_width != model_size.width || feature.nr_height != model_size.height
      || feature.nr_hdr_mode != hdr_mode || feature.spatial_queue != spatial_queue
      || feature.configuration != configuration_generation.load()) {
    for (uint32_t pass = 0; pass < kMaxNrPasses; ++pass) {
      RetireNrHandle(&feature, pass);
      NrFeatureSlot& slot = feature.slots[pass];
      slot.failed = false;
      slot.fail_count = 0;
    }
    feature.nr_width = model_size.width;
    feature.nr_height = model_size.height;
    feature.spatial_queue = spatial_queue;
    feature.spatial_create.reset();
    feature.spatial_previous.reset();
    spatial_history_ready = false;
    feature.nr_hdr_mode = static_cast<uint8_t>(hdr_mode);
    feature.configuration = configuration_generation.load();
  }
  for (NrFeatureSlot& slot : feature.slots) {
    if (slot.failed && FeatureFailureExpired(slot)) {
      slot.failed = false;
      ++slot.fail_count;
    }
  }
  const auto create_slot = [&](uint32_t pass) {
    NrFeatureSlot& slot = feature.slots[pass];
    // The runtime exports no Vulkan parameter allocator; the block is the
    // addon's own, as on the D3D12 path without a public core (OwnedParameters).
    if (slot.parameters == nullptr) {
      const auto allocated = bridge::AllocateOwnedParameters(&slot.parameters);
      if (NVSDK_NGX_FAILED(allocated)) {
        last_result = static_cast<uint32_t>(allocated);
        slot.failed = true;
        slot.failed_ns = SteadyNowNs();
        Log(reshade::log::level::error, "could not allocate Vulkan NR parameters (failure_backoff)");
        return false;
      }
    }
    const uint32_t requested = (pass == 0 || pass_preset[pass - 1].load() == 0
                                   ? preset.load() : pass_preset[pass - 1].load());
    slot.nr_preset = nr_model::ResolvePreset(requested, 0, direct_runtime_requirements.dual_models);
    if (requested != 0 && requested != slot.nr_preset) {
      Log(reshade::log::level::warning,
          "NR Vulkan pass " + std::to_string(pass + 1) + " unsupported preset "
              + std::to_string(requested) + "; using A (Legacy), saved selection preserved");
    }
    SetNrCreateParameters(slot.parameters, model_size.width, model_size.height, model_size.width, model_size.height,
                          model_flags, hdr_mode != 0, slot.nr_preset);
    NVSDK_NGX_Result result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
    {
      DirectCallScope direct;
      const lastgasp::InsideCall inside("nr-create-vk");
      try {
        result = runtime.create(device, command_buffer, kFeatureDlssNr, slot.parameters,
                                &slot.handle);
      } catch (...) {
        slot.handle = nullptr;
      }
    }
    last_result = static_cast<uint32_t>(result);
    char text[160];
    snprintf(text, sizeof(text), "NR feature 18 create on Vulkan (%ux%u, stack pass %u): 0x%08x",
             model_size.width, model_size.height, pass + 1, static_cast<uint32_t>(result));
    if (NVSDK_NGX_FAILED(result) || slot.handle == nullptr) {
      slot.handle = nullptr;
      slot.failed = true;
      slot.failed_ns = SteadyNowNs();
      if (spatial) {
        DelaySpatialRetry(feature.ngx, model_size.width, model_size.height);
      }
      Log(reshade::log::level::error,
          std::string(text)
              + (pass == 0 ? "; this stream keeps the game's image (failure_backoff)"
                           : "; the stack runs the passes before it"));
      return false;
    }
    Log(reshade::log::level::info, text);
    Log(reshade::log::level::info,
        "NR Vulkan pass " + std::to_string(pass + 1) + " requested network="
            + nr_model::PresetName(slot.nr_preset) + " (runtime confirmation unavailable)");
    nr_feature_ever_ready.store(true, std::memory_order_relaxed);
    live_nr_features.fetch_add(1, std::memory_order_relaxed);
    feature.nr_use[pass] = next_use_id++;
    TrackRecordedUse(cmd, feature.nr_use[pass]);
    if (spatial) {
      feature.spatial_create = std::make_shared<GuideSubmitProof>();
      feature.spatial_create->expected = spatial_queue;
      guide_submissions.Register(command_buffer, feature.spatial_create);
    }
    slot.pending_reset = true;
    slot.nr_hdr_mode = static_cast<uint8_t>(hdr_mode);
    slot.configuration_generation = feature.configuration;
    return true;
  };
  if (spatial && feature.spatial_create != nullptr
      && feature.spatial_create->latest.load(std::memory_order_acquire) == 0) {
    if (!feature.spatial_create->recording_ended.load(std::memory_order_acquire)) {
      return NrDeclineReason::kSlotWarmupMaturation;
    }
    RetireNrHandle(&feature, 0);
    feature.spatial_create.reset();
  }
  if (feature.slots[0].handle == nullptr) {
    if (feature.slots[0].failed || !create_slot(0)) return NrDeclineReason::kFailureBackoff;
    return NrDeclineReason::kSlotWarmupMaturation;
  }
  uint32_t passes = 1;
  while (passes < stack && feature.slots[passes].handle != nullptr) ++passes;
  if (passes < stack && !feature.slots[passes].failed) create_slot(passes);

  // The scratch images this frame needs, created on first use (Workset).
  // Views carry no usage restriction: ReShade turns shader_resource into
  // VkImageViewUsageCreateInfo(SAMPLED), and a storage binding of such a
  // view writes nothing.
  resource* const images = workset->images;
  const resource_view* const views = workset->views;
  // The v6 work surfaces keep FP32 for an FP32 output, else FP16 (as
  // D3D12's EnsureWorkset).
  const format work_format = output_desc.texture.format == format::r32g32b32a32_float
                                 ? format::r32g32b32a32_float
                                 : format::r16g16b16a16_float;
  const auto ensure = [&](Surface surface) {
    if (views[surface].handle != 0) return true;
    uint32_t image_width = width;
    uint32_t image_height = height;
    if (surface == kProxy || surface == kNeural || surface == kLookOutput
        || surface == kSpatialDepth || surface == kSpatialMotion) {
      image_width = model_size.width;
      image_height = model_size.height;
    }
    format image_format = format::r16g16b16a16_float;
    resource_usage usage = resource_usage::unordered_access;
    switch (surface) {
      case kOriginal:
        image_format = output_desc.texture.format;
        usage = resource_usage::copy_dest;
        break;
      case kWork0:
      case kWorkA:
      case kWorkB:
        // copy_*: an explicit zero-strength stack pass carries the running
        // image across with a copy (as D3D12's CopyMip0).
        image_format = work_format;
        usage |= resource_usage::copy_source | resource_usage::copy_dest;
        break;
      case kScale:
        // copy_source: the divisor readout (SampleScale) copies it out.
        image_width = image_height = 1;
        image_format = format::r32g32b32a32_float;
        usage |= resource_usage::copy_source;
        break;
      case kBlockMean:
        image_width = (width + 31) / 32;
        image_height = (height + 31) / 32;
        image_format = format::r32g32b32a32_float;
        break;
      case kStack0:
      case kStack1:
      case kChainRaw:
        image_format = output_desc.texture.format;
        break;
      case kLookScratch:
        image_width = image_height = 1;
        image_format = format::r32g32b32a32_uint;
        break;
      case kLookTagScratch:
        image_width = image_height = 1;
        image_format = format::r32_uint;
        break;
      case kControlMask:
        image_format = format::r8g8b8a8_unorm;
        break;
      case kSpatialDepth:
        image_format = format::r32_float;
        break;
      case kControlMaskDepthRange:
        image_width = 2;
        image_height = 1;
        image_format = format::r32_float;
        break;
      case kBandA:
      case kBandB:
      case kBandMaxA:
      case kBandMaxB:
        image_width = (model_size.width + 1) / 2;
        image_height = (model_size.height + 1) / 2;
        image_format = surface == kBandA || surface == kBandB ? format::r32g32b32a32_float
                                                              : format::r32g32_float;
        break;
      default:
        break;
    }
    if (!api_device->create_resource(
            resource_desc(image_width, image_height, 1, 1, image_format, 1,
                          memory_heap::gpu_only, usage | resource_usage::shader_resource),
            nullptr, resource_usage::undefined, &images[surface])) {
      images[surface] = {};
      return false;
    }
    if (!api_device->create_resource_view(images[surface], resource_usage::undefined,
                                          resource_view_desc(image_format),
                                          &workset->views[surface])) {
      api_device->destroy_resource(images[surface]);
      images[surface] = {};
      workset->views[surface] = {};
      return false;
    }
    workset->state[surface] = resource_usage::undefined;
    return true;
  };
  bool made = ensure(kOriginal) && ensure(kProxy) && ensure(kNeural);
  if (spatial) {
    made = made && ensure(kSpatialDepth) && ensure(kSpatialMotion);
  }
  if (hdr_mode != 0) {
    made = made && ensure(kWork0) && ensure(kWorkA) && (passes < 2 || ensure(kWorkB))
        && (workset->units.absolute || ensure(kScale)) && ensure(kBlockMean);
    // The stream's committed divisor (relative units only), one per game
    // DLSS stream like D3D12's NormStream::commit; cleared on first use,
    // which the autoscale reads as "snap" (copy_dest: the clear is a
    // vkCmdClearColorImage, which needs TRANSFER_DST).
    if (made && !workset->units.absolute && feature.commit.handle == 0) {
      made = api_device->create_resource(
                  resource_desc(1, 1, 1, 1, format::r32g32b32a32_float, 1, memory_heap::gpu_only,
                                resource_usage::unordered_access | resource_usage::copy_dest),
                  nullptr, resource_usage::undefined, &feature.commit);
    }
    // A view failure can be transient. Keep the valid resource and retry the
    // missing view on the next evaluate instead of wedging this stream.
    if (made && !workset->units.absolute && feature.commit_view.handle == 0) {
      made = api_device->create_resource_view(
          feature.commit, resource_usage::undefined,
          resource_view_desc(format::r32g32b32a32_float), &feature.commit_view);
    }
    made = made && (workset->units.absolute || feature.commit_view.handle != 0);
  } else {
    // Legacy: pass p < last writes stack[p & 1], the last pass the output.
    made = made && (passes < 2 || ensure(kStack0)) && (passes < 3 || ensure(kStack1));
  }
  const bool control_mask_requested = control_mask_enabled.load(std::memory_order_relaxed);
  const bool control_mask_version_supported = control_mask_requested
      && nr_model::SupportsControlMask(direct_runtime_requirements.file_version);
  bool control_mask_surface_ready = false;
  if (made && control_mask_version_supported && EnsureControlMaskPipeline(api_device)) {
    control_mask_surface_ready = ensure(kControlMask);
    if (!control_mask_surface_ready
        && !control_mask_resource_logged.exchange(true, std::memory_order_relaxed)) {
      Log(reshade::log::level::warning,
          "ControlMask is unavailable on Vulkan because its image or view could not be created; NR continues unmasked");
    }
  } else if (control_mask_requested && !control_mask_version_supported
             && !control_mask_version_logged.exchange(true, std::memory_order_relaxed)) {
    Log(reshade::log::level::warning,
        "ControlMask is unavailable on Vulkan because the active NR runtime is not the validated 310.9.16.0 build");
  }
  if (!made) {
    if (spatial) {
      DelaySpatialRetry(feature.ngx, model_size.width, model_size.height);
      return NrDeclineReason::kWorksetSetupFailed;
    }
    static std::atomic_bool logged{false};
    if (!logged.exchange(true)) {
      Log(reshade::log::level::error,
          "a Vulkan NR workset could not be created; its frames keep the game's"
          " image (workset_setup_failed)");
    }
    return NrDeclineReason::kWorksetSetupFailed;
  }
  workset->last_used = next_workset_use++;
  TrackRecordedUse(cmd, workset->use_id);
  if (spatial) {
    workset->spatial_use = std::make_shared<GuideSubmitProof>();
    workset->spatial_use->expected = spatial_queue;
    guide_submissions.Register(command_buffer, workset->spatial_use);
  }
  // Edit Compose runs in the same raster as the model, before full-frame resolve.
  const auto result_settings = LookSettingsSnapshots(true);
  if (edit_trace_enabled.load()) {
    static std::atomic_bool logged{false};
    if (!logged.exchange(true)) {
      Log(reshade::log::level::warning,
          "NREditTrace is on, but the edit trace is Direct3D 12 only: Vulkan frames"
          " record none (the look stage and the pass stack run)");
    }
  }
  std::array<bool, kMaxNrPasses> result_shapes{};
  std::array<bool, kMaxNrPasses> result_bands{};
  for (uint32_t pass = 0; pass < passes; ++pass) {
    result_bands[pass] = look::BandsWanted(result_settings[pass]);
    result_shapes[pass] = look_compose.handle != 0
        && look::Dispatched(result_settings[pass], false) && ensure(kLookOutput)
        && (!result_bands[pass]
            || (ensure(kBandA) && ensure(kBandB) && ensure(kBandMaxA) && ensure(kBandMaxB)))
        && ensure(kLookScratch) && ensure(kLookTagScratch);
  }

  using SpatialLayout = gpu_timers::SpatialLayout;
  const auto spatial_layout = [&] {
    if (spatial) return SpatialLayout::CENTER;
    if (!spatial_requested) return SpatialLayout::NOT_REQUESTED;
    if (hdr_mode != 0 || group.count != 1 || group.stage != stage_plan::Stage::UPSCALED
        || control_mask_enabled.load() || look_mode.load() || look_upsample.load() != look::kUpsampleClassic
        || edit_reuse_enabled.load()) return SpatialLayout::PATH;
    if (compact.width >= width && compact.height >= height) return SpatialLayout::SIZE;
    if (SpatialRetryBlocked(feature.ngx, compact.width, compact.height)) return SpatialLayout::RETRY;
    if (!spatial_mapping) return SpatialLayout::GUIDES;
    return SpatialLayout::RESOURCE;
  }();
  bool record_spatial_monitor = false;
  if (spatial_requested && monitor_requested.load(std::memory_order_relaxed) && group.count == 1
      && group.stage == stage_plan::Stage::UPSCALED && shadow != nullptr && shadow->one_time_submit) {
    const auto now = SteadyNowNs();
    if (auto queue = (spatial ? spatial_queue : BorrowedPrimaryQueue(device, command_buffer));
        queue != VK_NULL_HANDLE && spatial_monitor.recording == nullptr && now >= spatial_monitor.next_sample_ns) {
      // A pool created for a different family may not be able to timestamp this queue.
      const auto native_owner = NativeWsiDeviceFor(device);
      if (native_owner != nullptr) {
        spatial_monitor.Setup(*native_owner, queue);
      }
      spatial_monitor.recording = (spatial ? workset->spatial_use : std::make_shared<GuideSubmitProof>());
      if (!spatial) {
        spatial_monitor.recording->expected = queue;
        guide_submissions.Register(command_buffer, spatial_monitor.recording);
      }
      spatial_monitor.next_sample_ns = now + 125'000'000;
      spatial_monitor.pending.recorded_ns = now;
      spatial_monitor.pending.identity.configuration_generation = configuration_generation.load(std::memory_order_relaxed);
      spatial_monitor.pending.identity.device_session = gpu_timers::device_session;
      spatial_monitor.pending.identity.source_generation = feature.ngx.source_generation;
      if (gpu_timers::comparison_settings != nullptr) gpu_timers::comparison_settings(&spatial_monitor.pending.identity);
      spatial_monitor.source = handle;
      spatial_monitor.source_generation = feature.ngx.source_generation;
      record_spatial_monitor = true;
      if (spatial_monitor.pool != VK_NULL_HANDLE && native_owner != nullptr
          && native_owner->dispatch.game_queue == queue) {
        spatial_monitor.reset(command_buffer, spatial_monitor.pool, 0, 4);
        spatial_monitor.Mark(command_buffer, 0);
        spatial_monitor.pending.samples = 1;
      }
    }
  }
  if (spatial_requested && monitor_requested.load(std::memory_order_relaxed)) {
    if (spatial_monitor.completed.valid
        && (spatial_monitor.completed.identity.source_generation != feature.ngx.source_generation
            || spatial_monitor.completed.passes[0].spatial.layout != spatial_layout)) {
      spatial_monitor.completed = {};
    }
    if (spatial_monitor.pending.valid && spatial_monitor.pending.passes[0].spatial.layout != spatial_layout) {
      spatial_monitor.pending.valid = false;
    }
  }

  // 1. The DLSS output into `original`.  Every scratch image carries its
  // tracked layout (state) across frames; `transition` moves it to what the
  // next access needs (a storage-to-storage move is the write-to-read
  // barrier between two dispatches).
  const auto barrier = [&](resource image, resource_usage before, resource_usage after) {
    Barrier(cmd, 1, &image, &before, &after,
             image == output_image ? &out.SubresourceRange : nullptr);
  };
  const auto transition = [&](Surface surface, resource_usage usage) {
    resource_usage& state = workset->state[surface];
    if (state == usage && usage != resource_usage::unordered_access) return;
    Barrier(cmd, 1, &images[surface], &state, &usage);
    state = usage;
  };
  // A global memory barrier (ReShade's barrier on a null resource): the look
  // stage's dispatch-to-dispatch order on the bands and the history buffers,
  // as D3D12's UavBarrierAll.
  const auto global_barrier = [&] {
    const resource none = {};
    const resource_usage storage = resource_usage::unordered_access;
    Barrier(cmd, 1, &none, &storage, &storage);
  };
  barrier(output_image, resource_usage::unordered_access, resource_usage::copy_source);
  transition(kOriginal, resource_usage::copy_dest);
  if (hdr_mode != 0 && !workset->units.absolute && !feature.commit_cleared) {
    barrier(feature.commit, resource_usage::undefined, resource_usage::general);
    const float zero[4] = {};
    cmd->clear_unordered_access_view_float(feature.commit_view, zero, 0, nullptr);
    // ReShade implements this clear with vkCmdClearColorImage in GENERAL:
    // it is a transfer write, not a shader write. Make that visible before
    // the first meter/exposure dispatch reads the committed divisor.
    barrier(feature.commit, resource_usage::general, resource_usage::unordered_access);
    feature.commit_cleared = true;
  }
  const subresource_box output_box = {output_x, output_y, 0,
                                      output_x + width, output_y + height, 1};
  // ReShade selects vkCmdCopyImage only when both rectangles are explicit
  // and equal-sized (or both are absent). A source rectangle alone selects
  // vkCmdBlitImage, which is illegal on a compute-only queue. kOriginal has
  // the source format, so this crop is an exact copy with no resampling.
  const subresource_box original_box = {0, 0, 0, width, height, 1};
  cmd->copy_texture_region(output_image, output_subresource, &output_box,
                           images[kOriginal], 0, &original_box);
  barrier(output_image, resource_usage::copy_source, resource_usage::unordered_access);
  transition(kOriginal, resource_usage::shader_resource);
#if defined(NR_NEXUS_DEV_CONTROL)
  const bool witness_sr = sr_output_marker.window.enabled && !input.vulkan_present_route
      && group.stage == stage_plan::Stage::UPSCALED && stack == 1 && !input.plan.mixed
      && AdmitSrMarker(api_device, handle, feature.ngx, out, motion_info.Image, depth_info.Image,
                       output_x, output_y, width, height, hdr_mode);
  if (witness_sr && !sr_output_marker.after_nr) {
    RecordSrMarker(cmd, views[kOriginal], out.ImageView,
                   GetFloat(parameters, NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.f));
    // Read the marker back from the game's real SR image. The codec's copy
    // must contain exactly what the application would have consumed here.
    const auto roi = sr_output_marker.Region();
    const subresource_box box{roi.x, roi.y, 0, roi.x + roi.width, roi.y + roi.height, 1};
    barrier(output_image, resource_usage::unordered_access, resource_usage::copy_source);
    transition(kOriginal, resource_usage::copy_dest);
    cmd->copy_texture_region(output_image, output_subresource, &box, images[kOriginal], 0, &box);
    barrier(output_image, resource_usage::copy_source, resource_usage::unordered_access);
    transition(kOriginal, resource_usage::shader_resource);
  }
#endif
  const uint32_t groups_x = (width + 15) / 16;
  const uint32_t groups_y = (height + 15) / 16;
  // Push-descriptor bindings 0..3 sampled (t0..t3), 4.. storage (u0, u1),
  // the cbuffer as push constants (the SPIR-V route's layout, EnsureCodec).
  const auto dispatch = [&](Program program, const resource_view(&sampled)[4],
                            std::initializer_list<resource_view> storage, const void* constants,
                            uint32_t dwords, uint32_t x, uint32_t y, resource_view visibility_field = {}) {
    cmd->bind_pipeline(pipeline_stage::all_compute, codec_programs[program]);
    cmd->push_descriptors(shader_stage::all_compute, codec_layout, 0,
                          {{}, 0, 0, 4, descriptor_type::texture_shader_resource_view, sampled});
    cmd->push_descriptors(shader_stage::all_compute, codec_layout, 0,
                          {{}, 4, 0, static_cast<uint32_t>(storage.size()),
                           descriptor_type::texture_unordered_access_view, storage.begin()});
    if (program == kResolveV6) {
      cmd->push_descriptors(shader_stage::all_compute, codec_layout, 0,
                            {{}, 7, 0, 1, descriptor_type::texture_shader_resource_view, &views[kWork0]});
    }
    if (program == kLegacyDecode || program == kSpatialDecode || program == kCommit || program == kCommitExposure) {
      // A dynamically disabled branch still statically refers to binding 6.
      // Reuse a legal sampled view when there is no current visibility field.
      const resource_view visibility_views[] = {
          (visibility_field.handle != 0 ? visibility_field : sampled[0]), views[kOriginal]};
      const uint32_t view_count = (program == kLegacyDecode || program == kSpatialDecode ? 2u : 1u);
      cmd->push_descriptors(shader_stage::all_compute, codec_layout, 0,
                            {{}, 6, 0, view_count, descriptor_type::texture_shader_resource_view, visibility_views});
    }
    cmd->push_constants(shader_stage::all_compute, codec_layout, 1, 0, dwords, constants);
    cmd->dispatch(x, y, 1);
  };
  // The legacy cbuffer (BindCodec's Constants, dwords 0..19); the pass loop
  // sets each pass's strengths.
  struct Constants {
    uint32_t size[2];
    uint32_t source_size[2];
    uint32_t source_base[2];
    uint32_t proxy_size[2];
    uint32_t neural_size[2];
    float paper_white_scale;
    float transfer_strength;
    float color_strength;
    uint32_t hdr;
    float diffuse_white_nits;
    float unread;
    float padding[4];
  } constants = {{width, height},
                 {width, height},
                 {0, 0},
                 {width, height},
                 {width, height},
                 std::max(0.0001f, paper_white_scale.load()),
                 0.f,
                 0.f,
                 hdr_mode,
                 diffuse_white_nits.load()};
  static_assert(sizeof(Constants) == 80);
  const std::array spatial_axes{
      spatial_work_axes[0].focus, spatial_work_axes[0].core_half, spatial_work_axes[0].shoulder, spatial_work_axes[0].outer_density,
      spatial_work_axes[1].focus, spatial_work_axes[1].core_half, spatial_work_axes[1].shoulder, spatial_work_axes[1].outer_density};
  struct SpatialCodecConstants {
    Constants codec;
    std::array<float, 8> axes;
  };
  static_assert(sizeof(SpatialCodecConstants) == 112);
  const uint32_t model_groups_x = (model_size.width + 15) / 16;
  const uint32_t model_groups_y = (model_size.height + 15) / 16;
  if (spatial) {
    const auto& mapping = *spatial_mapping;
    const foveated_nr::GuideConstants guide{
        .work_size = {model_size.width, model_size.height}, .motion_to_source_uv = mapping.scale,
        .depth_view = {depth_base_x, depth_base_y, render_width, render_height},
        .motion_view = {mapping.base[0], mapping.base[1], mapping.grid[0], mapping.grid[1]},
        .depth_sample_bias_uv = *jitter,
        .motion_sample_bias_uv = {mapping.sample_bias[0] / static_cast<float>(mapping.grid[0]),
                                  mapping.sample_bias[1] / static_cast<float>(mapping.grid[1])},
        .history_displacement_bias_uv = mapping.displacement_bias};
    static_assert(offsetof(foveated_nr::GuideConstants, x) == 80);
    std::array<uint32_t, 28> words{};
    std::memcpy(words.data(), &guide, offsetof(foveated_nr::GuideConstants, x));
    std::memcpy(words.data() + 20, spatial_axes.data(), sizeof(spatial_axes));
    const resource_view guide_views[4] = {{reinterpret_cast<uint64_t>(depth_info.ImageView)},
        {reinterpret_cast<uint64_t>(motion_info.ImageView)}, views[kOriginal], views[kOriginal]};
    {
      const SampledInputScope sampled_depth(cmd, depth), sampled_motion(cmd, motion);
      transition(kSpatialDepth, resource_usage::unordered_access);
      transition(kSpatialMotion, resource_usage::unordered_access);
      dispatch(kSpatialGuides, guide_views, {views[kSpatialDepth], views[kSpatialMotion]},
               words.data(), static_cast<uint32_t>(words.size()), model_groups_x, model_groups_y);
    }
    transition(kSpatialDepth, resource_usage::shader_resource);
    transition(kSpatialMotion, resource_usage::shader_resource);
  }
  // v6 frame snapshots, as ProcessInline takes them: one divisor (0 = this
  // frame's GPU texel on relative units), encoding, gate and cap for every
  // dispatch of the frame.
  const float frame_divisor = hdr_mode != 0 ? FrameCodecDivisor(*workset) : 0.f;
  const uint32_t v6_encoding = V6EncodingConstant(workset->units);
  const bool sdr_present = present_guides.color_space == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  const auto brightness = (hdr_mode == 0 || sdr_present ? HdrBrightness{}
      : FrameHdrBrightness(workset->units, input.vulkan_present_route ? present_white_nits.load() : 0.f));
  const float v6_dark_gate = V6DarkGate(workset->units);
  const float v6_pedestal_cap = codec::BlackPedestalCap(workset->units);
  // t3 of the pass sets and t2 of the commit set: the divisor texel on
  // relative units (absolute units never read it; work0 fills the slot).
  const resource_view scale_view = workset->units.absolute ? views[kWork0] : views[kScale];
  FeedSource feed = FeedSource::kV1;
  if (hdr_mode != 0) {
    // 2a. v6 linearize: the copied output becomes work0, the linear source
    // the meter, the encode, the resolve and the pedestal read.
    const V6CodecConstants linearize = MakeV6Constants(
        *workset, width, height, width, height, 0, 0, width, height, width, height,
        frame_divisor, v6_pedestal_cap, 0.f, 0.f, v6_encoding, v6_dark_gate, 0.f);
    const resource_view original_only[4] = {views[kOriginal], views[kOriginal],
                                            views[kOriginal], views[kOriginal]};
    transition(kWork0, resource_usage::unordered_access);
    dispatch(kLinearize, original_only, {views[kWork0]}, &linearize, 28, groups_x, groups_y);
    transition(kWork0, resource_usage::shader_resource);
    if (!workset->units.absolute) {
      // 2b. This frame's scale texel, from the shared plan (PlanFrameScale,
      // SelectFeed): the v1 meter and governor, and under feed v2 the
      // game's exposure (range-guarded under Auto).  PrepareFrameScale's
      // dispatches, in its order.
      FeatureState current;
      ReadExposureScalars(parameters, &current);
      NVSDK_NGX_Resource_VK* const exposure = resource_vk(NVSDK_NGX_Parameter_ExposureTexture);
      const VkFormat exposure_format =
          exposure != nullptr ? exposure->Resource.ImageViewInfo.Format : VK_FORMAT_UNDEFINED;
      // The float formats v6_exposure_scale reads (.r). SampledInputScope
      // temporarily transitions an observed GENERAL image for ReShade's
      // sampled descriptor, then restores the game's original layout.
      bool readable = false;
      switch (exposure_format) {
        case VK_FORMAT_R16_SFLOAT:
        case VK_FORMAT_R16G16_SFLOAT:
        case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_R32_SFLOAT:
        case VK_FORMAT_R32G32_SFLOAT:
        case VK_FORMAT_R32G32B32A32_SFLOAT:
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
          readable = true;
          break;
        default:
          break;
      }
      feature.ngx.create_flags = feature.create_flags;
      EvaluationContract frame;
      frame.frame_reset = GetInt(parameters, NVSDK_NGX_Parameter_Reset, 0);
      frame.pre_exposure = current.pre_exposure > 0.f ? current.pre_exposure : 1.f;
      frame.exposure_scale = current.exposure.scale > 0.f ? current.exposure.scale : 1.f;
      frame.feed = SelectFeed(&feature.ngx, current, workset->hdr_mode, workset->units, true,
                              exposure != nullptr, readable,
                              static_cast<uint32_t>(exposure_format));
      feed = frame.feed;
      const FrameScalePlan plan = PlanFrameScale(&feature.ngx.norm, &workset->snaps, frame);
      const resource_view work0_only[4] = {views[kWork0], views[kWork0], views[kWork0],
                                           views[kWork0]};
      transition(kScale, resource_usage::unordered_access);
      if (frame.feed == FeedSource::kV1 || plan.guarded) {
        V6CodecConstants meter = MakeV6Constants(
            *workset, 1, 1, width, height, 0, 0, 1, 1, 1, 1, 0.f, 0.f, 0.f, 0.f, 1u, 0.f, 0.f);
        std::memcpy(&meter.slew_stops, plan.governor, sizeof(plan.governor));
        dispatch(kAutoscale, work0_only, {views[kScale], feature.commit_view}, &meter, 28, 1, 1);
        if (plan.guarded) {
          transition(kScale, resource_usage::unordered_access);
          barrier(feature.commit, resource_usage::unordered_access,
                  resource_usage::unordered_access);
        }
      }
      if (frame.feed != FeedSource::kV1) {
        const bool texture = frame.feed == FeedSource::kTexture && readable;
        const resource_view source =
            texture ? resource_view{reinterpret_cast<uint64_t>(
                          exposure->Resource.ImageViewInfo.ImageView)}
                    : views[kWork0];
        const resource_view feed_views[4] = {source, views[kWork0], source, source};
        (texture ? feed_texture_frames : feed_fixed_frames)
            .fetch_add(1, std::memory_order_relaxed);
        // v6_exposure_scale's own cbuffer view: dwords 0..6.
        const uint32_t feed_constants[7] = {
            static_cast<uint32_t>(texture ? FeedSource::kTexture : FeedSource::kFixed),
            std::bit_cast<uint32_t>(frame.pre_exposure),
            std::bit_cast<uint32_t>(frame.exposure_scale),
            std::bit_cast<uint32_t>(plan.v2_snap ? 1.f : 0.f),
            plan.guarded ? 1u : 0u,
            width,
            height};
        if (texture) {
          const SampledInputScope sampled_exposure(cmd, exposure);
          dispatch(kExposureScale, feed_views, {views[kScale], feature.commit_view},
                   feed_constants, 7, 1, 1);
        } else {
          dispatch(kExposureScale, feed_views, {views[kScale], feature.commit_view},
                   feed_constants, 7, 1, 1);
        }
      }
      // The next frame's read of the commit texel after this frame's write.
      barrier(feature.commit, resource_usage::unordered_access,
              resource_usage::unordered_access);
      transition(kScale, resource_usage::shader_resource);
      SampleScale(cmd, api_device, images[kScale], workset->id, plan.guarded);
    }
  }

  // 2. The pass stack (NRPasses, as ProcessInline): pass p encodes the
  // running image - the copied output (legacy) or work0 (v6) for pass 0,
  // the previous pass's result after - evaluates its own feature 18 with
  // its own history (NRChainedHistory, SetModelParameters), runs the look
  // stage and resolves.  v6 passes write work_a / work_b in turn and one
  // commit follows; legacy passes write stack0 / stack1 in turn and the
  // last one writes the output.
  NVSDK_NGX_Resource_VK proxy_vk =
      ImageResource(views[kProxy], images[kProxy], model_size.width, model_size.height, false);
  NVSDK_NGX_Resource_VK neural_vk =
      ImageResource(views[kNeural], images[kNeural], model_size.width, model_size.height, true);
  NVSDK_NGX_Resource_VK compact_depth{}, compact_motion{};
  if (spatial) {
    compact_depth = ImageResource(views[kSpatialDepth], images[kSpatialDepth],
        model_size.width, model_size.height, false, VK_FORMAT_R32_SFLOAT);
    compact_motion = ImageResource(views[kSpatialMotion], images[kSpatialMotion],
        model_size.width, model_size.height, false, VK_FORMAT_R16G16B16A16_SFLOAT);
  }
  const bool mask_uses_estimated_depth = input.vulkan_present_route
      && present_guides.depth == PresentGuideEvidence::Depth::ESTIMATED;
  const auto& depth_frame = present_guides.depth_frame;
  const bool estimated_view_valid = depth_frame.generation != 0 && depth_frame.sequence != 0
      && depth_frame.view.width != 0 && depth_frame.view.height != 0
      && depth_frame.view.x >= depth_base_x && depth_frame.view.y >= depth_base_y
      && depth_frame.view.x <= depth_info.Width && depth_frame.view.width <= depth_info.Width - depth_frame.view.x
      && depth_frame.view.y <= depth_info.Height && depth_frame.view.height <= depth_info.Height - depth_frame.view.y;
  const bool control_mask_depth_usable = (!mask_uses_estimated_depth || estimated_view_valid)
      && (!input.vulkan_present_route
      || present_guides.depth != PresentGuideEvidence::Depth::UNAVAILABLE)
      && ControlMaskDepthFormat(depth_info.Format) && depth_info.ImageView != 0 && depth_info.Image != 0
      && render_width != 0 && render_height != 0
      && depth_info.Width != 0 && depth_info.Height != 0
      && depth_base_x <= depth_info.Width && render_width <= depth_info.Width - depth_base_x
      && depth_base_y <= depth_info.Height && render_height <= depth_info.Height - depth_base_y;
  const bool control_mask_eligible = control_mask_requested && control_mask_version_supported
      && control_mask_surface_ready;
  const int32_t frame_reset = GetInt(parameters, NVSDK_NGX_Parameter_Reset, 0);
  // Every pass of this frame resets against the same epoch (ProcessInline).
  const uint64_t chain_reset_epoch = history_reset_epoch.load(std::memory_order_relaxed);
  const resource_view output_view = {reinterpret_cast<uint64_t>(out.ImageView)};
  const bool control_mask_motion_format = motion_info.Format == VK_FORMAT_R16G16_SFLOAT
      || motion_info.Format == VK_FORMAT_R32G32_SFLOAT
      || motion_info.Format == VK_FORMAT_R16G16_SNORM
      || motion_info.Format == VK_FORMAT_R16G16_UNORM
      || motion_info.Format == VK_FORMAT_R16G16B16A16_SFLOAT
      || motion_info.Format == VK_FORMAT_R32G32B32A32_SFLOAT;
  const float mask_motion_scale_x = motion_scale_x * motion_scale_x_multiplier.load()
      * static_cast<float>(width) / static_cast<float>(std::max(motion_width, 1u));
  const float mask_motion_scale_y = motion_scale_y * motion_scale_y_multiplier.load()
      * static_cast<float>(height) / static_cast<float>(std::max(motion_height, 1u));
  const bool control_mask_motion_usable = control_mask_motion_format
      && motion_info.ImageView != 0 && motion_info.Image != 0
      && motion_info.SubresourceRange.layerCount == 1
      && motion_width != 0 && motion_height != 0 && !motion_window.outside
      && std::isfinite(mask_motion_scale_x) && std::isfinite(mask_motion_scale_y);
  const bool temporal_look_requested = std::ranges::any_of(std::span{result_settings}.first(passes),
      [](const look::Settings& settings) { return settings.accumulation != look::AccumulationMode::OFF; });
  const VkQueue look_queue = (!temporal_look_requested ? VK_NULL_HANDLE : spatial ? spatial_queue
      : input.vulkan_present_route ? present_guides.look_queue : BorrowedPrimaryQueue(device, command_buffer));
  if (feature.look_submit != nullptr) {
    const bool submitted = feature.look_submit->latest.load(std::memory_order_acquire) != 0;
    if (submitted || feature.look_submit->recording_ended.load(std::memory_order_acquire)) {
      feature.look_delivery->Resolve(submitted);
      feature.look_delivery.reset();
      feature.look_submit.reset();
    }
  }
  temporal_guides::Frame look_source = present_guides.look_source;
  look::AccumulationMotion look_origin = look::AccumulationMotion::NONE;
  std::optional<std::array<float, 2>> look_jitter;
  if (temporal_look_requested) {
    if (input.vulkan_present_route) {
      if (motion_info.Image == present_guides.look_motion) look_origin = present_guides.look_origin;
      // vk_estimator has already converted imported native/ST optical flow to
      // unjittered full-source UV, including the per-source native jitter term.
      look_jitter = std::array{0.f, 0.f};
    } else {
      const auto id = reinterpret_cast<uintptr_t>(handle);
      const auto generation = feature.ngx.source_generation;
      look_source = {.output = {.swapchain = id, .device = reinterpret_cast<uintptr_t>(device), .generation = generation},
          .source = {.kind = present_frame_policy::SourceKind::SR, .source = id,
              .generation = generation, .sequence = feature.ngx.sr_sequence, .output_epoch = generation},
          .time = {.ticks = SteadyNowNs(), .clock = id},
          .region = {.x = output_x, .y = output_y, .width = width, .height = height}};
      look_origin = look::AccumulationMotion::NATIVE;
      look_jitter = (spatial ? std::optional{std::array{0.f, 0.f}} : spatial_requested ? jitter : read_jitter());
    }
  }
  look_source.encoding = (hdr_mode == 0 ? temporal_guides::Encoding::SDR
                        : hdr_mode == 2 ? temporal_guides::Encoding::PQ : temporal_guides::Encoding::SCRGB);
  look_source.discontinuity |= frame_reset != 0 || (spatial && !spatial_history_ready);
  const bool fresh_look_source = feature.ngx.look_source.Observe(look_source) == temporal_guides::Observation::NEW_FRAME;
  if (fresh_look_source) {
    feature.ngx.look_previous_jitter = feature.ngx.look_current_jitter;
    feature.ngx.look_current_jitter = look_jitter;
  }
  std::shared_ptr<look::ColorDelivery> look_delivery;
  std::shared_ptr<GuideSubmitProof> look_proof;
  if (fresh_look_source && look_queue != VK_NULL_HANDLE && feature.look_submit == nullptr) {
    look_delivery = std::make_shared<look::ColorDelivery>();
    look_delivery->frame = look_source;
    look_delivery->configuration = configuration_generation.load(std::memory_order_relaxed);
    look_delivery->recorded_ns = SteadyNowNs();
    if (spatial) {
      look_proof = workset->spatial_use;
    } else {
      look_proof = std::make_shared<GuideSubmitProof>();
      look_proof->expected = look_queue;
      guide_submissions.Register(command_buffer, look_proof);
    }
  }
  bool depth_range_recorded = false;
  const auto dispatch_control_mask = [&](const ControlMaskParameters& mask_parameters) {
    const bool depth_rule = mask_parameters.mode == kControlMaskDepthFar;
    const bool estimated_depth_requested = depth_rule && mask_uses_estimated_depth;
    const float fade_start = (estimated_depth_requested
        ? ControlMaskDepthRangePosition(mask_parameters.depth_near) : mask_parameters.depth_near);
    const float fade_end = (estimated_depth_requested
        ? ControlMaskDepthRangePosition(mask_parameters.depth_far) : mask_parameters.depth_far);
    bool estimated_depth_ready = false;
    if (estimated_depth_requested && control_mask_depth_usable && fade_end > fade_start
        && EnsureControlMaskPipeline(api_device, true)) {
      estimated_depth_ready = ensure(kControlMaskDepthRange);
      if (!estimated_depth_ready
          && !control_mask_estimated_resource_logged.exchange(true, std::memory_order_relaxed)) {
        Log(reshade::log::level::warning,
            "ControlMask estimated-depth range image is unavailable on Vulkan; other mask rules continue");
      }
    }
    const bool depth_usable = depth_rule && control_mask_depth_usable
        && (!mask_uses_estimated_depth || estimated_depth_ready);
    const bool motion_usable = mask_parameters.motion_enabled && control_mask_motion_usable
        && std::isfinite(mask_parameters.motion_start) && std::isfinite(mask_parameters.motion_end)
        && mask_parameters.motion_start >= 0.f && mask_parameters.motion_end <= 256.f
        && mask_parameters.motion_end > mask_parameters.motion_start;
    if (depth_rule && !control_mask_depth_usable
        && !control_mask_depth_logged.exchange(true, std::memory_order_relaxed)) {
      Log(reshade::log::level::warning,
          "ControlMask depth rule unavailable on Vulkan: no current depth, unsupported format or invalid window; depth keep=1");
    }
    if (mask_parameters.motion_enabled && !motion_usable
        && !control_mask_motion_logged.exchange(true, std::memory_order_relaxed)) {
      Log(reshade::log::level::warning,
          "ControlMask motion rule unavailable on Vulkan: unsupported format, invalid window, scale or range; motion keep=1");
    }
    if (motion_usable && (feature.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0
        && !control_mask_motion_jitter_logged.exchange(true, std::memory_order_relaxed)) {
      Log(reshade::log::level::info,
          "ControlMask motion uses the game's MVJittered vectors, including jitter and camera motion; no de-jitter or object separation");
    }
    transition(kControlMask, resource_usage::unordered_access);
    uint32_t range_pass = 0;
    if (estimated_depth_ready && !depth_range_recorded) {
      if (workset->state[kControlMaskDepthRange] != resource_usage::unordered_access) {
        transition(kControlMaskDepthRange, resource_usage::unordered_access);
      }
      const auto& prior = workset->control_mask_depth_frame;
      const auto& accepted = present_guides.accepted_depth_frame;
      const bool previous_submitted = prior.generation != 0 && prior.sequence != 0
          && prior.generation == accepted.generation && prior.sequence == accepted.sequence
          && prior.view == accepted.view;
      range_pass = (!depth_frame.reset && previous_submitted && depth_frame.Continues(prior) ? 1u : 2u);
      workset->control_mask_depth_frame = depth_frame;
      depth_range_recorded = true;
    }
    const ControlMaskConstants constants{
        width, height, mask_parameters.mode, width / 2, height / 2,
        mask_parameters.rgb[0], mask_parameters.rgb[1], mask_parameters.rgb[2],
        depth_base_x, depth_base_y, depth_usable ? render_width : 0u, depth_usable ? render_height : 0u,
        estimated_depth_requested ? 2u : (ResolveDepthInverted(feature.create_flags) ? 1u : 0u),
        fade_start, fade_end, motion_usable ? 1u : 0u,
        motion_x, motion_y, motion_width, motion_height,
        motion_usable ? mask_motion_scale_x : 0.f, motion_usable ? mask_motion_scale_y : 0.f,
        mask_parameters.motion_start, mask_parameters.motion_end, range_pass, 0u, depth_frame.PackedView()};
    // Disabled inputs bind an existing sampled image and are never loaded.
    const resource_view depth_view = (depth_usable
        ? resource_view{reinterpret_cast<uint64_t>(depth_info.ImageView)} : views[kOriginal]);
    const resource_view motion_view = (motion_usable
        ? resource_view{reinterpret_cast<uint64_t>(motion_info.ImageView)} : views[kOriginal]);
    RecordControlMaskDispatch(cmd, depth_usable ? depth : nullptr, motion_usable ? motion : nullptr,
                              depth_view, motion_view, views[kControlMask], constants,
                              estimated_depth_ready ? images[kControlMaskDepthRange] : resource{},
                              estimated_depth_ready ? views[kControlMaskDepthRange] : resource_view{});
    transition(kControlMask, resource_usage::shader_resource);
  };
  // kOriginal is the clean, cropped color for this actual stage. The
  // stock Vulkan path does not promise that a reused control-mask scratch
  // preserves the meaning of every layer's effective mask at the tail.
  bool chain_exit = look_chain_exit_experiment.load(std::memory_order_relaxed)
      && look_compose.handle != 0 && !look_chain_exit_failed && passes == stack && passes >= 2
      && look_queue != VK_NULL_HANDLE && !control_mask_eligible
      && result_settings[0].accumulation != look::AccumulationMode::OFF;
  for (uint32_t pass = 0; chain_exit && pass < passes; ++pass) {
    chain_exit = result_shapes[pass]
        && result_settings[pass].accumulation == result_settings[0].accumulation
        && result_settings[pass].accumulation_ms == result_settings[0].accumulation_ms
        && (hdr_mode == 0 || PassTransferStrength(pass) > 0.f || PassColorStrength(pass) > 0.f);
  }
  if (chain_exit && look_chain_exit.handle == 0) {
    shader_desc shader = {__vk_look_chain_exit.data(), __vk_look_chain_exit.size(), "main"};
    const pipeline_subobject program{pipeline_subobject_type::compute_shader, 1, &shader};
    if (!api_device->create_pipeline(look_layout, 1, &program, &look_chain_exit)) {
      look_chain_exit = {};
      look_chain_exit_failed = true;
      Log(reshade::log::level::warning, "Vulkan chain-end temporal shader unavailable; retaining per-pass Look");
    }
  }
  chain_exit = chain_exit && look_chain_exit.handle != 0 && ensure(kChainRaw);
  if (chain_exit) {
    for (uint32_t pass = 0; pass + 1 < passes; ++pass) RetireLookHistory(&feature, pass);
  }

  float final_transfer = 0.f;
  float final_color = 0.f;
  bool any_look_shaped = false;
  uint32_t recorded_passes = 0;
  uint64_t look_definition = 14695981039346656037ull;
  const auto dispatch_look = [&](uint32_t pass, Surface ref, const look::Settings& look_settings,
                                 bool look_shape, bool look_bands, bool mask_bound, bool endpoint, bool spatial_only) {
    const uint32_t look_width = endpoint ? width : model_size.width;
    const uint32_t look_height = endpoint ? height : model_size.height;
    const uint32_t look_groups_x = endpoint ? groups_x : model_groups_x;
    const uint32_t look_groups_y = endpoint ? groups_y : model_groups_y;
    LookHistoryVk& history = feature.look_history[pass];
    history.state.Poll();
    std::erase_if(history.uses, [](const auto& use) { return use->recording_ended.load(std::memory_order_acquire); });
    const bool accumulation_enabled = !spatial_only && look_settings.accumulation != look::AccumulationMode::OFF;
    if (!spatial_only) {
      const bool resized = history.width != look_width || history.height != look_height
          || history.mask != mask_bound || history.chain_exit != endpoint;
      const bool reowned = (look_queue != VK_NULL_HANDLE && history.queue != look_queue)
          || (look_source.output && history.physical_output != look_source.output);
      const bool initializer_ended = history.initializer != nullptr
          && history.initializer->recording_ended.load(std::memory_order_acquire);
      if (history.initializer != nullptr && initializer_ended) {
        if (history.initializer->latest.load(std::memory_order_acquire) == 0) RetireLookHistory(&feature, pass);
        else history.initializer.reset();
      }
      if (look_settings.accumulation == look::AccumulationMode::OFF
          || (history.buffers[0].image.handle != 0 && (resized || reowned || history.state.timeline.NeedsNewPhysicalHistory()))) {
        RetireLookHistory(&feature, pass);
      }
      if (fresh_look_source && look_source.discontinuity) history.state.Invalidate();
    }
    if (!look_shape) return views[kNeural];
    const look::Frame look_frame{.nr_width = look_width, .nr_height = look_height,
        .full_width = width, .full_height = height, .reference_linear = hdr_mode != 0,
        .estimated_confidence = visibility.handle != 0};
    std::optional<SampledInputScope> sampled_motion;
    std::optional<look::AccumulationMotionMap> mapping;
    if (accumulation_enabled && look_delivery != nullptr) {
      look_delivery->statuses[group.begin + pass] = (history.initializer == nullptr
          ? look::Status::MISSING : look::Status::BUILDING);
    }
    if (accumulation_enabled && look_delivery != nullptr && history.initializer == nullptr
        && look_origin != look::AccumulationMotion::NONE && (spatial || control_mask_motion_usable)) {
      if (spatial) {
        mapping = look::AccumulationMotionMap{.grid = {look_width, look_height}, .scale = {1.f, 1.f}};
      } else {
        const auto& rect = look_source.region;
        const bool imported = input.vulkan_present_route;
        const auto raster = (imported ? look::MotionRaster::UNJITTERED : look::MotionRaster::JITTERED);
        const auto displacement = (!imported && (feature.create_flags & NVSDK_NGX_DLSS_Feature_Flags_MVJittered) != 0
            ? look::MotionRaster::JITTERED : look::MotionRaster::UNJITTERED);
        mapping = look::MapAccumulationMotion({.origin = look_origin,
            .units = imported ? look::MotionDisplacement::FULL_SOURCE_UV : look::MotionDisplacement::GRID_PIXELS,
            .sample_raster = raster, .displacement_raster = displacement,
            .sampled_region = (imported ? rect : temporal_guides::Rect{motion_x, motion_y, motion_width, motion_height}),
            .visible_source = rect, .texture_size = {motion_info.Width, motion_info.Height},
            .full_source_size = {resource_width, resource_height}, .work_size = {width, height},
            .velocity_scale = (imported ? std::array{1.f, 1.f}
                : std::array{motion_scale_x * motion_scale_x_multiplier.load(), motion_scale_y * motion_scale_y_multiplier.load()}),
            .current_jitter = feature.ngx.look_current_jitter, .previous_jitter = feature.ngx.look_previous_jitter});
        // Known no previous jitter is allowed to seed, but cannot read history.
        if (!mapping && !imported && feature.ngx.look_current_jitter.has_value()
            && !feature.ngx.look_previous_jitter.has_value()) {
          const auto seed = feature.ngx.look_current_jitter;
          mapping = look::MapAccumulationMotion({.origin = look_origin, .sample_raster = raster,
              .displacement_raster = displacement, .sampled_region = {motion_x, motion_y, motion_width, motion_height},
              .visible_source = rect, .texture_size = {motion_info.Width, motion_info.Height},
              .full_source_size = {resource_width, resource_height}, .work_size = {width, height},
              .velocity_scale = {motion_scale_x * motion_scale_x_multiplier.load(),
                  motion_scale_y * motion_scale_y_multiplier.load()}, .current_jitter = seed, .previous_jitter = seed});
        }
        if (mapping && !imported) {
          sampled_motion.emplace(cmd, motion);
          if (sampled_motion->original == kLayoutUndefined) mapping.reset();
        }
      }
    }
    if (mapping && history.buffers[0].image.handle == 0) {
      const auto make = [&](uint32_t w, uint32_t h, format fmt, resource_usage usage,
                            resource* image, resource_view* view) {
        return api_device->create_resource(resource_desc(w, h, 1, 1, fmt, 1, memory_heap::gpu_only, usage),
                   nullptr, resource_usage::undefined, image)
            && api_device->create_resource_view(*image, resource_usage::unordered_access, resource_view_desc(fmt), view);
      };
      bool allocated = true;
      for (auto& half : history.buffers) {
        allocated = allocated
            && make(look_width, look_height, format::r32g32b32a32_uint, resource_usage::unordered_access, &half.image, &half.view)
            && make(look_groups_x, look_groups_y, format::r32_uint,
                       resource_usage::unordered_access | resource_usage::copy_dest, &half.tags, &half.tag_view);
      }
      if (allocated) {
        history.width = look_width;
        history.height = look_height;
        history.mask = mask_bound;
        history.chain_exit = endpoint;
        history.physical_output = look_source.output;
        history.queue = look_queue;
        history.uses.push_back(look_proof);
        // This command buffer owns the initial layout transition and zero.
        // No later recording can write these halves until that old buffer
        // is reset/freed. Its replay would otherwise discard newer pixels.
        history.initializer = look_proof;
        for (const auto& half : history.buffers) {
          barrier(half.image, resource_usage::undefined, resource_usage::unordered_access);
          barrier(half.tags, resource_usage::undefined, resource_usage::general);
          const uint32_t zero[4]{};
          cmd->clear_unordered_access_view_uint(half.tag_view, zero);
          barrier(half.tags, resource_usage::general, resource_usage::unordered_access);
        }
      } else {
        for (auto& half : history.buffers) {
          DestroyLookHistoryImage(api_device, half);
          half = {};
        }
        mapping.reset();
      }
    }
    const float white = (brightness.white > 0.f ? brightness.white : 1.f);
    std::optional<look::AccumulationCandidate> candidate;
    if (mapping) {
      uint64_t edit_definition = look_definition;
      if (endpoint) {
        for (uint32_t value : {output_x, output_y, static_cast<uint32_t>(output_desc.texture.format), v6_encoding}) {
          edit_definition = (edit_definition ^ value) * 1099511628211ull;
        }
      }
      const look::AccumulationLayout layout{.edit_definition = edit_definition, .width = look_width, .height = look_height,
          .pass = group.begin + pass, .stage = static_cast<uint32_t>(group.stage), .reference_white = white,
          .mode = look_settings.accumulation, .mask = mask_bound, .chain_passes = endpoint ? passes : 0u};
      candidate = history.state.timeline.Prepare(layout, feature.ngx.look_source.pair,
          look::AccumulationOperation::OBSERVE, look_origin, look_settings.accumulation_ms);
    }
    resource_view motion_view = views[kOriginal];
    resource_view history_views[]{views[kLookScratch], views[kLookScratch]};
    resource_view tags[]{views[kLookTagScratch], views[kLookTagScratch]};
    look::AccumulationDispatch accumulation;
    if (candidate) {
      look_delivery->statuses[group.begin + pass] = look::CandidateStatus(*candidate);
      if (history.initializer != look_proof) history.uses.push_back(look_proof);
      const auto& write_half = history.buffers[candidate->write_half];
      const auto& read_half = history.buffers[candidate->write_half ^ 1u];
      history_views[0] = write_half.view;
      history_views[1] = read_half.view;
      tags[0] = write_half.tag_view;
      tags[1] = read_half.tag_view;
      motion_view = (spatial ? views[kSpatialMotion] : resource_view{reinterpret_cast<uint64_t>(motion_info.ImageView)});
      accumulation = {.mode = look_settings.accumulation, .read_version = candidate->read_version,
          .write_version = candidate->write_version, .weight = candidate->history_weight,
          .reference_white = white, .sampled_mask = mask_bound,
          .motion_scale = {mapping->scale[0], mapping->scale[1]}, .motion_base = {mapping->base[0], mapping->base[1]},
          .motion_grid = {mapping->grid[0], mapping->grid[1]}, .motion_sample_bias = {mapping->sample_bias[0], mapping->sample_bias[1]},
          .motion_displacement_bias = {mapping->displacement_bias[0], mapping->displacement_bias[1]}};
      history.state.pending = look::PendingAccumulation{*candidate, look_delivery->receipt};
    }
    transition(kLookScratch, resource_usage::unordered_access);
    transition(kLookTagScratch, resource_usage::unordered_access);
    if (endpoint) transition(kChainRaw, resource_usage::shader_resource);
    else transition(kLookOutput, resource_usage::unordered_access);
    if (mask_bound && candidate) transition(kControlMask, resource_usage::shader_resource);
    if (look_bands) {
      for (const Surface band : {kBandA, kBandB, kBandMaxA, kBandMaxB}) transition(band, resource_usage::unordered_access);
    }
    const resource_view look_sampled[]{views[ref], endpoint && hdr_mode != 0 ? scale_view : views[kProxy],
        views[endpoint ? kChainRaw : kNeural], views[ref], motion_view};
    const resource_view extra_sampled[]{visibility.handle != 0 ? visibility : views[kOriginal],
        mask_bound && candidate ? views[kControlMask] : views[kOriginal]};
    const resource_view look_storage[]{endpoint ? output_view : views[kLookOutput], views[look_bands ? kBandA : kLookOutput],
        views[look_bands ? kBandB : kLookOutput], views[look_bands ? kBandMaxA : kLookOutput],
        views[look_bands ? kBandMaxB : kLookOutput]};
    const auto look_dispatch = [&](reshade::api::pipeline program, const look::Constants& values, uint32_t x, uint32_t y) {
      const auto sampled = descriptor_type::texture_shader_resource_view;
      const auto storage = descriptor_type::texture_unordered_access_view;
      cmd->bind_pipeline(pipeline_stage::all_compute, program);
      cmd->push_descriptors(shader_stage::all_compute, look_layout, 0, {{}, 0, 0, 5, sampled, look_sampled});
      cmd->push_descriptors(shader_stage::all_compute, look_layout, 0, {{}, 16, 0, 2, sampled, extra_sampled});
      cmd->push_descriptors(shader_stage::all_compute, look_layout, 0, {{}, 5, 0, endpoint ? 1u : 5u, storage, look_storage});
      cmd->push_descriptors(shader_stage::all_compute, look_layout, 0, {{}, 14, 0, 2, storage, history_views});
      cmd->push_descriptors(shader_stage::all_compute, look_layout, 0, {{}, 18, 0, 2, storage, tags});
      cmd->push_constants(shader_stage::all_compute, look_layout, 1, 0, sizeof(look::Constants) / 4, &values);
      cmd->dispatch(x, y, 1);
      global_barrier();
    };
    if (look_bands) {
      auto band = look::MakeConstants(look_settings, look_frame);
      band.size[0] = (look_width + 1u) / 2u;
      band.size[1] = (look_height + 1u) / 2u;
      for (uint32_t mode = 0; mode < 5u; ++mode) {
        band.mode = mode;
        look_dispatch(look_band, band, (band.size[0] + 7u) / 8u, (band.size[1] + 7u) / 8u);
      }
    }
    global_barrier();
    auto compose = look::MakeComposeConstants(look::MakeConstants(look_settings, look_frame), accumulation);
    if (endpoint) {
      // The cropped U and R are already in the exact target encoding. Use the
      // output offset only when writing the existing game image.
      compose.strength = compose.brighten = 0.f;
      compose.darken = std::bit_cast<float>(output_x);
      compose.max_brighten = std::bit_cast<float>(output_y);
      compose.mid_radius = (hdr_mode != 0 ? v6_encoding : 0u);
      look::SetChainHdrBrightness(compose, brightness.strength, brightness.white, frame_divisor);
      auto range = look::ChainOutputRange::UNORM;
      switch (output_desc.texture.format) {
        case format::r16g16b16a16_float: range = look::ChainOutputRange::FLOAT16; break;
        case format::r11g11b10_float: range = look::ChainOutputRange::UFLOAT; break;
        case format::r32g32b32a32_float: range = look::ChainOutputRange::FLOAT32; break;
        default: break;
      }
      compose.halo_bright = static_cast<float>(range);
      if (look_delivery != nullptr) {
        const auto status = look_delivery->statuses[group.begin + pass];
        for (uint32_t layer = 0; layer + 1 < passes; ++layer) {
          look_delivery->statuses[group.begin + layer] = status;
        }
      }
      look_dispatch(look_chain_exit, compose, look_groups_x, look_groups_y);
      return output_view;
    }
    look_dispatch(look_compose, compose, look_groups_x, look_groups_y);
    transition(kLookOutput, resource_usage::shader_resource);
    return views[kLookOutput];
  };
  for (uint32_t pass = 0; pass < passes; ++pass) {
    const look::Settings& look_settings = result_settings[pass];
    const bool look_shape = result_shapes[pass];
    const bool look_bands = result_bands[pass];
    const Surface ref = hdr_mode != 0
                            ? (pass == 0 ? kWork0 : ((pass & 1) != 0 ? kWorkA : kWorkB))
                            : (pass == 0 ? kOriginal : ((pass & 1) != 0 ? kStack0 : kStack1));
    const Surface write =
        hdr_mode != 0 ? ((pass & 1) != 0 ? kWorkB : kWorkA) : ((pass & 1) != 0 ? kStack1 : kStack0);
    const bool to_output = hdr_mode == 0 && pass + 1 == passes;
    final_transfer = PassTransferStrength(pass);
    final_color = PassColorStrength(pass);
    if (hdr_mode != 0 && final_transfer <= 0.f && final_color <= 0.f) {
      // Explicit zero-strength pass: the running image carried across
      // exactly, keeping the ping-pong parity of later passes.
      transition(ref, resource_usage::copy_source);
      transition(write, resource_usage::copy_dest);
      cmd->copy_texture_region(images[ref], 0, nullptr, images[write], 0, nullptr);
      // The HDR commit can still sample the original after a zero-strength pass.
      transition(ref, resource_usage::shader_resource);
      transition(write, resource_usage::shader_resource);
      continue;
    }
    // 2c. Encode the running image into the proxy (v6: the divisor texel at
    // t3; the encode reads neither the proxy it writes nor the neural image).
    transition(ref, resource_usage::shader_resource);
    transition(kProxy, resource_usage::unordered_access);
    const resource_view ref_only[4] = {views[ref], views[ref], views[ref], views[ref]};
    if (hdr_mode == 0) {
      constants.transfer_strength = final_transfer;
      constants.color_strength = final_color;
      if (spatial) {
        auto encode = SpatialCodecConstants{constants, spatial_axes};
        encode.codec.size[0] = model_size.width;
        encode.codec.size[1] = model_size.height;
        dispatch(kSpatialEncode, ref_only, {views[kProxy]}, &encode, 28, model_groups_x, model_groups_y);
      } else {
        dispatch(kLegacyEncode, ref_only, {views[kProxy]}, &constants, 20, groups_x, groups_y);
      }
    } else {
      const V6CodecConstants encode = MakeV6Constants(
          *workset, width, height, width, height, 0, 0, width, height, width, height,
          frame_divisor, v6_pedestal_cap, final_transfer, final_color, v6_encoding, v6_dark_gate,
          0.f);
      const resource_view encode_views[4] = {views[ref], views[ref], views[ref], scale_view};
      dispatch(kEncodeV6, encode_views, {views[kProxy]}, &encode, 28, groups_x, groups_y);
    }
    transition(kProxy, resource_usage::shader_resource);
    transition(kNeural, resource_usage::unordered_access);

    // 3. Feature 18: proxy -> neural, with the game's own guides.
    NrFeatureSlot& slot = feature.slots[pass];
    NVSDK_NGX_Parameter* const nr = slot.parameters;
    NVSDK_NGX_Resource_VK control_mask_vk{};
    const ControlMaskParameters mask_parameters =
        ResolveControlMaskParameters(pass);
    bool pass_control_mask_eligible = control_mask_eligible;
    if (pass_control_mask_eligible) {
      dispatch_control_mask(mask_parameters);
      control_mask_vk = ImageResource(views[kControlMask], images[kControlMask], width, height, false,
                                      VK_FORMAT_R8G8B8A8_UNORM);
      SetControlMaskParameters(nr, &control_mask_vk, width, height, mask_parameters.blend_mode);
      slot.control_mask_bound = true;
      if (!control_mask_active_logged.exchange(true, std::memory_order_relaxed)) {
        Log(reshade::log::level::info,
            "ControlMask active on Vulkan: Feature 18 receives the generated per-pass RGBA8 image");
      }
    } else {
      SetControlMaskParameters(nr, nullptr, 0, 0, 0);
      slot.control_mask_bound = false;
    }
    nr->Set("DLSSNR.Color", static_cast<void*>(&proxy_vk));
    nr->Set("DLSSNR.Output", static_cast<void*>(&neural_vk));
    nr->Set("DLSSNR.MVec", static_cast<void*>(spatial ? &compact_motion : motion));
    nr->Set("DLSSNR.Depth", static_cast<void*>(spatial ? &compact_depth : depth));
    for (const auto& [key, value] : std::initializer_list<std::pair<const char*, uint32_t>>{
             {NVSDK_NGX_Parameter_Width, model_size.width},
             {NVSDK_NGX_Parameter_Height, model_size.height},
             {NVSDK_NGX_Parameter_OutWidth, model_size.width},
             {NVSDK_NGX_Parameter_OutHeight, model_size.height},
             {"DLSSNR.ColorSubrectBaseX", 0},
             {"DLSSNR.ColorSubrectBaseY", 0},
             {"DLSSNR.ColorSubrectWidth", model_size.width},
             {"DLSSNR.ColorSubrectHeight", model_size.height},
             {"DLSSNR.DepthSubrectBaseX",
              spatial ? 0u : depth_base_x},
             {"DLSSNR.DepthSubrectBaseY",
              spatial ? 0u : depth_base_y},
             {"DLSSNR.DepthSubrectWidth", spatial ? model_size.width : render_width},
             {"DLSSNR.DepthSubrectHeight", spatial ? model_size.height : render_height},
             {"DLSSNR.MVecSubrectBaseX", spatial ? 0u : motion_x},
             {"DLSSNR.MVecSubrectBaseY", spatial ? 0u : motion_y},
             {"DLSSNR.MVecSubrectWidth", spatial ? model_size.width : motion_width},
             {"DLSSNR.MVecSubrectHeight", spatial ? model_size.height : motion_height},
             {"DLSSNR.OutputSubrectBaseX", 0},
             {"DLSSNR.OutputSubrectBaseY", 0},
             {"DLSSNR.OutputSubrectWidth", model_size.width},
             {"DLSSNR.OutputSubrectHeight", model_size.height},
             {"DLSSNR.InputWidth", model_size.width},
             {"DLSSNR.InputHeight", model_size.height},
             {"DLSSNR.OutputWidth", model_size.width},
             {"DLSSNR.OutputHeight", model_size.height},
         }) {
      NVSDK_NGX_Parameter_SetUI(nr, key, value);
    }
    NVSDK_NGX_Parameter_SetF(nr, "DLSSNR.ScalingRatio", 1.f);
    NVSDK_NGX_Parameter_SetF(nr, "DLSSNR.Scale", 1.f);
    NVSDK_NGX_Parameter_SetF(nr, "DLSSNR.MVecScaleX",
                             spatial ? 1.f : motion_scale_x * motion_scale_x_multiplier.load());
    NVSDK_NGX_Parameter_SetF(nr, "DLSSNR.MVecScaleY",
                             spatial ? 1.f : motion_scale_y * motion_scale_y_multiplier.load());
    if (spatial) {
      nr->Set("DLSSNR.JitterOffsetX", 0.f);
      nr->Set("DLSSNR.JitterOffsetY", 0.f);
    }
    SetModelParameters(slot, pass, chain_reset_epoch, model_flags,
        (spatial && !spatial_history_ready ? 1 : frame_reset), false);
    NVSDK_NGX_Result result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
    TrackRecordedUse(cmd, feature.nr_use[pass]);
    if (record_spatial_monitor && spatial_monitor.pending.samples != 0) spatial_monitor.Mark(command_buffer, 1);
    {
      DirectCallScope direct;
      try {
        result = runtime.evaluate(command_buffer, slot.handle, nr, nullptr);
      } catch (...) {
        result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
      }
    }
    if (record_spatial_monitor && spatial_monitor.pending.samples != 0) spatial_monitor.Mark(command_buffer, 2);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (witness_sr) ObserveSrMarkerInputs(nr, result);
#endif
    last_result = static_cast<uint32_t>(result);
    SetControlMaskParameters(nr, nullptr, 0, 0, 0);
    slot.control_mask_bound = false;
    if (pass_control_mask_eligible) {
      transition(kControlMask, resource_usage::unordered_access);
    }
    transition(kNeural, resource_usage::shader_resource);
    if (NVSDK_NGX_FAILED(result)) {
      // The output is untouched (the passes before this one wrote only
      // scratch images), so the frame keeps the game's image.
      RestoreComputeState(cmd);
      LatchNrStackFailure(feature.slots, pass);
      if (spatial) {
        DelaySpatialRetry(feature.ngx, model_size.width, model_size.height);
      }
      RetireNrHandle(&feature, pass);
      feature.look_history[chain_exit ? passes - 1u : pass].state.Invalidate();
      static std::atomic_bool logged{false};
      if (!logged.exchange(true)) {
        char text[160];
        snprintf(text, sizeof(text),
                 "NR feature 18 evaluate on Vulkan failed with 0x%08x (stack pass %u); the"
                 " frame keeps the game's image (failure_backoff)",
                 static_cast<uint32_t>(result), pass + 1);
        Log(reshade::log::level::error, text);
      }
      return NrDeclineReason::kFailureBackoff;
    }
    nr_passes.fetch_add(1, std::memory_order_relaxed);
    ++recorded_passes;
    slot.fail_count = 0;

    // Physical chain history is published only after the full color delivery.
    const bool mask_bound = pass_control_mask_eligible;
    look_definition = LookEditDefinition(look_definition, look_settings, slot,
        mask_bound ? ControlMaskIdentity(mask_parameters) : 0u, final_transfer, final_color,
        model_size.width, model_size.height, brightness);
    any_look_shaped |= look_shape;
    const resource_view neural_view = dispatch_look(pass, ref, look_settings, look_shape, look_bands, mask_bound, false, chain_exit);

    // 5. The pass's resolve: legacy into the next stack surface or, on the
    // last pass, straight into the DLSS output (GENERAL, bound as storage);
    // v6 into work_a / work_b.
    const resource_view resolve_views[4] = {views[ref], views[kProxy], neural_view,
                                            hdr_mode != 0 ? scale_view : views[ref]};
    if (!to_output) transition(write, resource_usage::unordered_access);
    if (hdr_mode == 0) {
      constants.source_base[0] = (to_output && !chain_exit ? output_x : 0);
      constants.source_base[1] = (to_output && !chain_exit ? output_y : 0);
      if (to_output && chain_exit) transition(kChainRaw, resource_usage::unordered_access);
      const auto final_visibility = (to_output ? visibility : resource_view{});
      constants.padding[2] = (final_visibility.handle != 0 ? 1.f : 0.f);
      if (spatial) {
        auto decode = SpatialCodecConstants{constants, spatial_axes};
        decode.codec.proxy_size[0] = decode.codec.neural_size[0] = model_size.width;
        decode.codec.proxy_size[1] = decode.codec.neural_size[1] = model_size.height;
        dispatch(kSpatialDecode, resolve_views, {output_view}, &decode, 28, groups_x, groups_y);
      } else {
        const auto resolve_target = (to_output ? (chain_exit ? views[kChainRaw] : output_view) : views[write]);
        dispatch(kLegacyDecode, resolve_views, {resolve_target},
                 &constants, 20, groups_x, groups_y, final_visibility);
      }
    } else {
      const V6CodecConstants resolve = MakeV6Constants(
          *workset, width, height, width, height, 0, 0, width, height, width, height,
          frame_divisor, v6_pedestal_cap, final_transfer, final_color, v6_encoding,
          v6_dark_gate, chroma_clamp_stops.load(std::memory_order_relaxed), brightness);
      dispatch(kResolveV6, resolve_views, {views[write]}, &resolve, 28, groups_x, groups_y);
    }
    if (!to_output) transition(write, resource_usage::shader_resource);
  }

  // Vulkan has no restore-target gate: NR records inside the game's own
  // evaluate and puts the compute bind point back (RestoreComputeState).
  gate_ever_opened.store(true, std::memory_order_relaxed);
  if (hdr_mode != 0) {
    // 6. v6: the pedestal block means, then the one commit (dark-gated
    // pedestal removal and the encode back into the output's own transfer)
    // from the last pass's work surface straight into the output: D3D12
    // commits into `decoded` and copies it over the output, here the output
    // is a storage image already.  The strengths are the last pass's.
    const Surface final_surface = ((passes - 1) & 1) != 0 ? kWorkB : kWorkA;
    transition(final_surface, resource_usage::shader_resource);
    if (chain_exit) transition(kChainRaw, resource_usage::unordered_access);
    V6CodecConstants commit = MakeV6Constants(
        *workset, width, height, width, height, chain_exit ? 0 : output_x, chain_exit ? 0 : output_y, width, height, width, height,
        frame_divisor, v6_pedestal_cap, final_transfer, final_color, v6_encoding, v6_dark_gate,
        0.f, brightness);
    commit.estimated_visibility = (visibility.handle != 0 ? 1u : 0u);
    const resource_view commit_views[4] = {views[final_surface], views[kWork0], scale_view,
                                           views[kWork0]};
    transition(kBlockMean, resource_usage::unordered_access);
    // A frame without the pedestal removal skips the reduce: the commit's
    // PedestalGate 0 multiplies the block means by zero.
    // The classic reduce on every frame: D3D12's MEASURE_UNSHAPED variant
    // for a single shaped pass is not ported (its own documented fallback).
    if (FramePedestalRemoval(*workset)) {
      const V6CodecConstants reduce = MakeV6Constants(
          *workset, width, height, width, height, 0, 0, width, height, width, height,
          frame_divisor, v6_pedestal_cap, final_transfer, final_color, v6_encoding,
          v6_dark_gate, chroma_clamp_stops.load(std::memory_order_relaxed));
      dispatch(kPedestalReduce, commit_views, {views[kBlockMean]}, &reduce, 28,
               (width + 31) / 32, (height + 31) / 32);
      transition(kBlockMean, resource_usage::unordered_access);
    }
    dispatch(feed != FeedSource::kV1 ? kCommitExposure : kCommit, commit_views,
             {chain_exit ? views[kChainRaw] : output_view, views[kBlockMean]}, &commit, 28, groups_x, groups_y, visibility);
  }
  if (chain_exit) {
    transition(kOriginal, resource_usage::shader_resource);
    dispatch_look(passes - 1u, kOriginal, result_settings[passes - 1u], true, false, false, true, false);
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (witness_sr && recorded_passes == 1) {
    if (sr_output_marker.after_nr) {
      barrier(output_image, resource_usage::unordered_access, resource_usage::unordered_access);
      transition(kOriginal, resource_usage::shader_resource);
      RecordSrMarker(cmd, views[kOriginal], out.ImageView,
                     GetFloat(parameters, NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.f));
    }
    ++sr_output_marker.copies;
  }
#endif
  // Make the output's writes visible to what the game records next.
  barrier(output_image, resource_usage::unordered_access, resource_usage::unordered_access);
  RestoreComputeState(cmd);
  if (record_spatial_monitor && recorded_passes == 1) {
    auto& sample = spatial_monitor.pending;
    if (sample.samples != 0) spatial_monitor.Mark(command_buffer, 3);
    sample.width = width;
    sample.height = height;
    sample.state = gpu_timers::SampleState::VALID;
    sample.valid = true;
    std::memcpy(sample.path, "postSR", sizeof("postSR"));
    sample.passes[0] = {.id = group.begin, .model = feature.slots[0].nr_preset,
        .width = model_size.width, .height = model_size.height, .output_width = model_size.width, .output_height = model_size.height,
        .state = gpu_timers::SampleState::VALID,
        .spatial = {.layout = spatial_layout, .global_width = width, .global_height = height}};
  }
  if (configuration_facts.source == handle && configuration_facts.source_generation == feature.ngx.source_generation) {
    configuration_facts.geometry = geometry;
    configuration_facts.group = group;
    configuration_facts.recorded_passes = recorded_passes;
  }
  if (recorded_passes == stack && look_delivery != nullptr) {
    if (present_guides.look_delivery != nullptr) {
      *present_guides.look_delivery = std::move(look_delivery);
    } else {
      feature.look_submit = std::move(look_proof);
      feature.look_delivery = std::move(look_delivery);
    }
  }
  if (spatial && recorded_passes == stack) {
    if (SpatialRetryMatches(feature.ngx, model_size.width, model_size.height)) {
      feature.ngx.spatial_retry.reset();
    }
    feature.spatial_previous = Feature::SpatialObservation{
        .sequence = feature.ngx.sr_sequence, .region = spatial_region, .jitter = *jitter, .submission = workset->spatial_use, .layout = spatial_settings};
  }
  if (evaluated_model != nullptr) {
    *evaluated_model = (recorded_passes != 0);
  }
  const uint64_t count = nr_evaluates.fetch_add(1, std::memory_order_relaxed) + 1;
  ++successful_evaluations;
  if (count == 1 || count == 60 || count == 600) {
    std::ostringstream text;
    text << "Vulkan feature 18 evaluation succeeded (count=" << count << ", " << width
         << 'x' << height << ", codec " << (hdr_mode != 0 ? "v6" : "legacy") << ", "
         << passes << (passes == 1 ? " pass" : " passes")
         << (any_look_shaped ? ", look shaped" : "") << ')';
    Log(reshade::log::level::info, text.str());
  }
  return NrDeclineReason::kCount;
}

// Caller holds runtime_mutex.  The game's NGX Vulkan Shutdown: NR's features
// and runtime go first, while the device and the layer are whole.  The game
// shuts NGX down after its last DLSS evaluate completed (its own DLSS
// features are released by then), which proves NR's work complete too.
inline void ShutdownNr(VkDevice device = VK_NULL_HANDLE) {
  // NGX Shutdown1(non-null) affects only that device. An auxiliary NGX
  // instance says nothing about pending work on the device serving NR.
  const auto owner = (runtime.device != nullptr ? runtime.device : game_device.load(std::memory_order_relaxed));
  if (device != nullptr && device != owner) return;
  ClearConfigurationFactsLocked();
  if (runtime.device == nullptr) return;
  for (auto& [handle, feature] : features) {
    if (feature.device == game_api_device.load(std::memory_order_relaxed)) {
      FreeFeatureNr(&feature);
    }
  }
  for (auto it = released_features.begin(); it != released_features.end();) {
    if (it->device != game_api_device.load(std::memory_order_relaxed)) {
      ++it;
      continue;
    }
    FreeFeatureNr(&*it);
    it = released_features.erase(it);
  }
  released_features_pending.store(!released_features.empty(),
                                  std::memory_order_release);
  {
    DirectCallScope direct;
    runtime.shutdown(runtime.device);
  }
  runtime.device = nullptr;
  Log(reshade::log::level::info, runtime.present_owned
      ? "Vulkan Present's NR runtime shut down while its real device was alive"
      : "NR runtime shut down with the game's NGX Vulkan Shutdown");
}

// Caller holds runtime_mutex.  The game's device is going away: every Vulkan
// NR object dies with it (vkDestroyDevice requires its work complete).
inline void OnDestroyGameDevice() {
  spatial_monitor.EndDevice();
  reshade::api::device* const device = game_api_device.load(std::memory_order_relaxed);
  if (runtime.device != nullptr && runtime.present_owned) {
    // No-SR games never initialize or shut down NGX. This add-on owns the
    // runtime initialized by Present, and the Vulkan device is still valid
    // in ReShade's destroy-device callback.
    ShutdownNr(runtime.device);
  } else if (runtime.device != nullptr) {
    Log(reshade::log::level::warning,
        "the game destroyed its Vulkan device without an NGX Vulkan Shutdown; NR's"
        " runtime state is left to die with the device");
  }
  for (auto it = features.begin(); it != features.end();) {
    if (it->second.device != device) {
      ++it;
      continue;
    }
    FreeFeatureNr(&it->second, false);
    sr::Forget(it->second.ngx.sr_binding);
    it = features.erase(it);
  }
  for (auto it = released_features.begin(); it != released_features.end();) {
    if (it->device != device) {
      ++it;
      continue;
    }
    FreeFeatureNr(&*it, false);
    it = released_features.erase(it);
  }
  released_features_pending.store(!released_features.empty(),
                                  std::memory_order_release);
  for (auto& program : codec_programs) {
    if (program.handle != 0) device->destroy_pipeline(program);
    program = {};
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (sr_marker_pipeline.handle != 0) device->destroy_pipeline(sr_marker_pipeline);
  sr_marker_pipeline = {};
#endif
  if (codec_layout.handle != 0) device->destroy_pipeline_layout(codec_layout);
  codec_layout = {};
  DestroyControlMaskPipeline(device, &native_control_mask_pipeline);
  DestroyControlMaskPipeline(device, &estimated_control_mask_pipeline);
  for (reshade::api::pipeline* program : {&look_band, &look_compose, &look_chain_exit}) {
    if (program->handle != 0) device->destroy_pipeline(*program);
    *program = {};
  }
  if (look_layout.handle != 0) device->destroy_pipeline_layout(look_layout);
  look_layout = {};
  look_chain_exit_failed = false;
  {
    std::lock_guard lock(scale_samples_mutex);
    if (scale_readback.handle != 0) {
      device->unmap_buffer_region(scale_readback);
      device->destroy_resource(scale_readback);
    }
    scale_readback = {};
    scale_mapped = nullptr;
    for (ScaleSample& sample : scale_samples) sample = {};
    scale_head = 0;
    scale_calls = 0;
  }
  runtime = {};
  ClearConfigurationFactsLocked();
  codec_failed = false;
  spatial_codec_failed = false;
  extension_state.store(0, std::memory_order_relaxed);
  game_api_device.store(nullptr, std::memory_order_relaxed);
  game_device.store(nullptr, std::memory_order_relaxed);
}

#include "temporal/native_dlaa_vulkan_session.hpp"
#include "temporal/vk_window.hpp"

inline void VKAPI_CALL HookedDlaaLoaderDestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator) {
  if (const auto owner = NativeWsiDeviceFor(device);
      owner != nullptr && owner->sr_loader_ready.load(std::memory_order_acquire)) {
    // A worker may be resolving public Vulkan properties. Retire before
    // entering the loader's device-destroy lock, not inside the layer.
    GuardHook([&] {
      MarkNativeDlaaRetiring(device);
      RetireNativeDlaaWindows(device);
      RetireNativeDlaaSession(device);
    });
  }
  real_loader_destroy_device(device, allocator);
}

inline thread_local bool game_sr_initializing = false;
inline thread_local bool game_sr_shutting_down = false;

template <typename Invoke>
inline NVSDK_NGX_Result CallGameSrInit(VkInstance instance, VkPhysicalDevice physical, VkDevice device, Invoke invoke) {
  if (InsideDirectCall() || game_sr_initializing || game_sr_shutting_down) return invoke();
  game_sr_initializing = true;
  const auto leave = [](bool* guard) { *guard = false; };
  const std::unique_ptr<bool, decltype(leave)> scope(&game_sr_initializing, leave);
  const auto owner = NativeWsiDeviceFor(device);
  GuardHook([&] {
    NoteInstance(instance, physical, device);
    if (owner != nullptr && owner->sr_worker_available) {
      // The game takes precedence if it initializes after our own session.
      // Finish its device's DLAA work before acquiring the NGX call turn.
      MarkNativeDlaaRetiring(device, false);
      RetireNativeDlaaWindows(device);
      RetireNativeDlaaSession(device, false);
    }
  });
  const ngx_serial::Call turn;
  const auto result = invoke();
  bool published = false;
  GuardHook([&] {
    const auto core = init_hooked_core.load(std::memory_order_acquire);
    if (NVSDK_NGX_SUCCEED(result) && core != nullptr && device != VK_NULL_HANDLE
        && instance != VK_NULL_HANDLE && physical != VK_NULL_HANDLE) {
      std::lock_guard lock(context_mutex);
      game_sr_sessions[device] = {.instance = instance, .physical = physical,
                                  .core = core, .generation = ++game_sr_generation};
      published = true;
    }
  });
  GuardHook([&] { FinishGameSrHandoff(device, result, published); });
  return result;
}

inline NVSDK_NGX_Result NVSDK_CONV HookedInit(
    unsigned long long id, const wchar_t* path, VkInstance instance,
    VkPhysicalDevice physical, VkDevice device, NVSDK_NGX_Version version) {
  Enter(kInit);
  return CallGameSrInit(instance, physical, device, [&] { return real_init(id, path, instance, physical, device, version); });
}
inline NVSDK_NGX_Result NVSDK_CONV HookedInitExt(
    unsigned long long id, const wchar_t* path, VkInstance instance,
    VkPhysicalDevice physical, VkDevice device, NVSDK_NGX_Version version,
    const NVSDK_NGX_Parameter* parameters) {
  Enter(kInit);
  return CallGameSrInit(instance, physical, device, [&] { return real_init_ext(id, path, instance, physical, device, version, parameters); });
}
inline NVSDK_NGX_Result NVSDK_CONV HookedInitExt2(
    unsigned long long id, const wchar_t* path, VkInstance instance,
    VkPhysicalDevice physical, VkDevice device, PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr gdpa, NVSDK_NGX_Version version,
    const NVSDK_NGX_Parameter* parameters) {
  Enter(kInit);
  return CallGameSrInit(instance, physical, device, [&] {
    return real_init_ext2(id, path, instance, physical, device, gipa, gdpa, version, parameters);
  });
}
inline NVSDK_NGX_Result NVSDK_CONV HookedInitProject(
    const char* project, NVSDK_NGX_EngineType engine, const char* engine_version,
    const wchar_t* path, VkInstance instance, VkPhysicalDevice physical, VkDevice device,
    NVSDK_NGX_Version version, const NVSDK_NGX_FeatureCommonInfo* info) {
  Enter(kInit);
  return CallGameSrInit(instance, physical, device, [&] {
    return real_init_project(project, engine, engine_version, path, instance, physical, device, version, info);
  });
}
inline NVSDK_NGX_Result NVSDK_CONV HookedInitProjectExt(
    const char* project, NVSDK_NGX_EngineType engine, const char* engine_version,
    const wchar_t* path, VkInstance instance, VkPhysicalDevice physical, VkDevice device,
    PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa, NVSDK_NGX_Version version,
    const NVSDK_NGX_FeatureCommonInfo* info) {
  Enter(kInit);
  return CallGameSrInit(instance, physical, device, [&] {
    return real_init_project_ext(project, engine, engine_version, path, instance, physical, device, gipa, gdpa, version, info);
  });
}
inline NVSDK_NGX_Result NVSDK_CONV HookedRequirements(
    const VkInstance instance, const VkPhysicalDevice physical,
    const NVSDK_NGX_FeatureDiscoveryInfo* info, NVSDK_NGX_FeatureRequirement* out) {
  Enter(kInit);
  if (!InsideDirectCall()) NoteInstance(instance, physical, nullptr);
  return real_requirements(instance, physical, info, out);
}

template <typename Invoke>
inline NVSDK_NGX_Result CallGameSrShutdown(VkDevice device, Invoke invoke) {
  if (InsideDirectCall() || game_sr_initializing || game_sr_shutting_down) return invoke();
  game_sr_shutting_down = true;
  const auto leave = [](bool* guard) { *guard = false; };
  const std::unique_ptr<bool, decltype(leave)> scope(&game_sr_shutting_down, leave);
  // A worker may be in official Init and must be able to finish before the
  // game invalidates the borrowed Core. Do not wait while holding an NGX turn.
  GuardHook([&] {
    MarkNativeDlaaRetiring(device, false);
    RetireNativeDlaaWindows(device);
    RetireNativeDlaaSession(device, false);
  });
  const ngx_serial::Call turn;
  {
    RuntimeLock lock(runtime_mutex);
    GuardHook([&] { ShutdownNr(device); });
  }
  const auto result = invoke();
  if (NVSDK_NGX_SUCCEED(result)) {
    RuntimeLock lock(runtime_mutex);
    for (auto& [handle, feature] : features) {
      if (device != VK_NULL_HANDLE && (feature.device == nullptr
          || reinterpret_cast<VkDevice>(feature.device->get_native()) != device)) continue;
      sr::Forget(feature.ngx.sr_binding);
      feature.ngx.sr_binding = {};
    }
  }
  GuardHook([&] { FinishGameSrHandoff(device, result); });
  if (device == VK_NULL_HANDLE) native_dlaa_global_shutdown.store(false, std::memory_order_release);
  return result;
}

inline NVSDK_NGX_Result NVSDK_CONV HookedShutdown() {
  Enter(kShutdown);
  return CallGameSrShutdown(VK_NULL_HANDLE, [] { return real_shutdown(); });
}

inline NVSDK_NGX_Result NVSDK_CONV HookedCoreShutdown1(VkDevice device, unsigned int* remaining) {
  Enter(kShutdown);
  return CallGameSrShutdown(device, [&] { return real_core_shutdown1(device, remaining); });
}

inline const detour_guard::Hook kInitHooks[] = {
    {"NVSDK_NGX_VULKAN_Init", reinterpret_cast<void**>(&real_init),
     reinterpret_cast<void*>(&HookedInit), &init_records[0]},
    {"NVSDK_NGX_VULKAN_Init_Ext", reinterpret_cast<void**>(&real_init_ext),
     reinterpret_cast<void*>(&HookedInitExt), &init_records[1]},
    {"NVSDK_NGX_VULKAN_Init_Ext2", reinterpret_cast<void**>(&real_init_ext2),
     reinterpret_cast<void*>(&HookedInitExt2), &init_records[2]},
    {"NVSDK_NGX_VULKAN_GetFeatureRequirements",
     reinterpret_cast<void**>(&real_requirements),
     reinterpret_cast<void*>(&HookedRequirements), &init_records[3]},
    {"NVSDK_NGX_VULKAN_Init_ProjectID", reinterpret_cast<void**>(&real_init_project),
     reinterpret_cast<void*>(&HookedInitProject), &init_records[4]},
    {"NVSDK_NGX_VULKAN_Init_ProjectID_Ext", reinterpret_cast<void**>(&real_init_project_ext),
     reinterpret_cast<void*>(&HookedInitProjectExt), &init_records[5]},
    {"NVSDK_NGX_VULKAN_Shutdown", reinterpret_cast<void**>(&real_shutdown),
     reinterpret_cast<void*>(&HookedShutdown), &init_records[6]},
    {"NVSDK_NGX_VULKAN_Shutdown1", reinterpret_cast<void**>(&real_core_shutdown1),
     reinterpret_cast<void*>(&HookedCoreShutdown1), &init_records[7]},
};

// Metadata exists before an evaluate selects the NR owner. Clean up every
// Vulkan device, including auxiliary devices that never owned NR objects.
inline void OnDestroyDeviceContext(reshade::api::device* device) {
  const VkDevice destroyed = reinterpret_cast<VkDevice>(device->get_native());
  if (const auto owner = NativeWsiDeviceFor(destroyed); owner != nullptr) {
    InvokeTemporalVulkanService([&](const auto& services) {
      if (services.device_destroyed != nullptr) {
        services.device_destroyed(services.context, destroyed);
      }
      return true;
    });
    ReleaseNativeWsiDevice(destroyed, owner);
  } else {
    RetirePresentWindows(destroyed);
  }
  RuntimeLock runtime_lock(runtime_mutex);
  for (auto it = features.begin(); it != features.end();) {
    if (it->second.device == device) {
      if (configuration_facts.source == it->first) {
        ClearConfigurationFactsLocked();
      }
      FreeFeatureNr(&it->second, false);
      sr::Forget(it->second.ngx.sr_binding);
      it = features.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = released_features.begin(); it != released_features.end();) {
    if (it->device != device) {
      ++it;
      continue;
    }
    FreeFeatureNr(&*it, false);
    it = released_features.erase(it);
  }
  released_features_pending.store(!released_features.empty(),
                                  std::memory_order_release);
  {
    std::lock_guard lock(context_mutex);
    device_contexts.erase(destroyed);
    game_sr_sessions.erase(destroyed);
    api_devices.erase(destroyed);
  }
  if (game_init_device.load(std::memory_order_relaxed) == destroyed) {
    game_init_device.store(nullptr, std::memory_order_relaxed);
    game_instance.store(nullptr, std::memory_order_relaxed);
    game_physical_device.store(nullptr, std::memory_order_relaxed);
  }
  {
    std::lock_guard lock(layouts_mutex);
    layout_dynamic_sets.erase(device);
  }
  std::vector<std::pair<VkCommandBuffer, reshade::api::command_list*>> destroyed_lists;
  {
    std::unique_lock lock(command_lists_mutex);
    for (auto it = command_lists.begin(); it != command_lists.end();) {
      if (it->second.device != device) {
        ++it;
        continue;
      }
      destroyed_lists.emplace_back(it->first, it->second.list);
      it = command_lists.erase(it);
    }
  }
  for (const auto& [native, list] : destroyed_lists) {
    guide_submissions.Retire(native);
    RetireScaleSamples(list);
    ForgetRecordedUses(list);
  }
}

// Creates share one body; `real` forwards with the export's own arguments.
template <typename Real>
inline NVSDK_NGX_Result CreateBody(Entry entry, VkDevice device,
                                   VkCommandBuffer command_buffer, NVSDK_NGX_Feature feature,
                                   NVSDK_NGX_Parameter* parameters,
                                   NVSDK_NGX_Handle** output_handle, Real&& real,
                                   HMODULE feature_module = nullptr, bool core = false) {
  Enter(entry);
  CallbackScope callback_scope;
  const NgxNesting nesting(&call_depth);
  if (!callback_scope || !nesting.outermost || InsideDirectCall()) return real();
  const ngx_serial::Call ngx_turn;
  ++intercepted_creates;
  sr::Binding sr_binding;
  const auto result = sr::CallCreate(sr::Api::VULKAN, feature, parameters, output_handle, &sr_binding, real,
                                     feature_module);
  ConfirmNativeSrRuntime(sr_binding, feature_module, core);
  {
    std::ostringstream text;
    text << "NGX feature create (Vulkan " << kEntryNames[entry]
         << "): feature=" << static_cast<int>(feature) << " ("
         << SourceFeatureName(feature) << "), result=0x" << std::hex
         << static_cast<uint32_t>(result);
    Log(NVSDK_NGX_FAILED(result) ? reshade::log::level::warning
                                 : reshade::log::level::info,
        text.str());
  }
  if (NVSDK_NGX_FAILED(result) || output_handle == nullptr || *output_handle == nullptr) {
    return result;
  }
  int32_t flags = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  bool flags_known = false;
#endif
  if (parameters != nullptr) {
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto flags_result =
#endif
        NVSDK_NGX_Parameter_GetI(parameters, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, &flags);
#if defined(NR_NEXUS_DEV_CONTROL)
    flags_known = NVSDK_NGX_SUCCEED(flags_result);
#endif
  }
  RuntimeLock lock(runtime_mutex);
  if (const auto previous = features.find(*output_handle); previous != features.end()) {
    sr::Forget(previous->second.ngx.sr_binding);
  }
  features[*output_handle] = {feature, static_cast<uint32_t>(flags)};
  features[*output_handle].ngx.sr_binding = sr_binding;
#if defined(NR_NEXUS_DEV_CONTROL)
  features[*output_handle].sr_create_flags_known = flags_known;
#endif
  {
    std::shared_lock lists_lock(command_lists_mutex);
    if (const auto found = command_lists.find(command_buffer); found != command_lists.end()) {
      features[*output_handle].device = found->second.device;
    } else if (device != nullptr) {
      std::lock_guard context_lock(context_mutex);
      if (const auto found = api_devices.find(device); found != api_devices.end()) {
        features[*output_handle].device = found->second;
      }
    }
  }
  if ((feature == kFeatureDlss || feature == kFeatureDlssd)
      && features[*output_handle].device != nullptr
      && game_api_device.load(std::memory_order_relaxed) == nullptr) {
    game_api_device.store(features[*output_handle].device, std::memory_order_relaxed);
    game_device.store(
        reinterpret_cast<VkDevice>(features[*output_handle].device->get_native()),
        std::memory_order_relaxed);
  }
  FeatureState& contract = features[*output_handle].ngx;
  if (feature == kFeatureDlss || feature == kFeatureDlssd) {
    if (configuration_facts.source == *output_handle) {
      ClearConfigurationFactsLocked();
    }
    contract.source_generation = ++source_generation;
  }
  contract.declared_output_width = GetUInt(parameters, NVSDK_NGX_Parameter_OutWidth);
  contract.declared_output_height = GetUInt(parameters, NVSDK_NGX_Parameter_OutHeight);
  contract.output_subrects_enabled =
      GetInt(parameters, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0) != 0;
  return result;
}

template <int Slot>
inline NVSDK_NGX_Result NVSDK_CONV HookedCreate(
    VkCommandBuffer command_buffer, NVSDK_NGX_Feature feature,
    NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** output_handle) {
  const auto real = ngx_serial::Serialized(reinterpret_cast<CreateFn>(slot_real[Slot].create));
  return CreateBody(kCreate, nullptr, command_buffer, feature, parameters, output_handle, [&] {
    return real(command_buffer, feature, parameters, output_handle);
  }, slot_module[Slot], !slot_noncore[Slot].load(std::memory_order_relaxed));
}

template <int Slot>
inline NVSDK_NGX_Result NVSDK_CONV HookedCreate1(
    VkDevice device, VkCommandBuffer command_buffer, NVSDK_NGX_Feature feature,
    NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** output_handle) {
  const auto real =
      ngx_serial::Serialized(reinterpret_cast<Create1Fn>(slot_real[Slot].create1));
  return CreateBody(kCreate1, device, command_buffer, feature, parameters, output_handle, [&] {
    return real(device, command_buffer, feature, parameters, output_handle);
  }, slot_module[Slot], !slot_noncore[Slot].load(std::memory_order_relaxed));
}

template <typename Evaluate>
inline NVSDK_NGX_Result EvaluateBody(
    VkCommandBuffer command_buffer, const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters, int slot, Evaluate&& real) {
  Enter(kEvaluate);
  CallbackScope callback_scope;
  const NgxNesting nesting(&call_depth);
  if (!callback_scope || !nesting.outermost || InsideDirectCall()) {
    return real();
  }
  const EvaluateChainScope chain_scope;
  // Counted in `seen` from here until this evaluate names its terminal.
  const EvaluateInFlightScope in_flight(true);
  ++intercepted_evaluations;
  NgxLifecycleTick();
  if (enabled.load(std::memory_order_relaxed)) {
    PrimeNgxLoaderSymbols(nullptr, /*prepare_native=*/false, /*wait_for_prime=*/true, /*for_vulkan=*/true);
  }
  // Hold the NGX reservation through NR injection, with the process-wide
  // NGX turn before runtime_mutex just as Present and retirement acquire it.
  const ngx_serial::Call ngx_turn;
  const NVSDK_NGX_Result result = real();
  {
    RuntimeLock lock(runtime_mutex);
    if (const auto feature = features.find(handle); feature != features.end()) {
      sr::ObserveEvaluation(feature->second.ngx.sr_binding, parameters, result);
    }
  }
  if (NVSDK_NGX_FAILED(result)) {
    CountNrDecline(NrDeclineReason::kGameEvaluateFailed);
    return result;
  }
  const bool nr_requested = enabled.load(std::memory_order_relaxed);
  if (!nr_requested && !VulkanFgGuidesRequested()) {
    nr_off_seen_ns.store(SteadyNowNs(), std::memory_order_relaxed);
    CountNrDecline(NrDeclineReason::kNrDisabledEvaluation);
    return result;
  }
  if (command_buffer == nullptr || handle == nullptr || parameters == nullptr) {
    CountNrDecline(NrDeclineReason::kMalformedEvaluate);
    return result;
  }
  if (NrYieldsToForeign()) {
    CountNrDecline(NrDeclineReason::kForeignNr);
    return result;
  }
  // v8.5.0-rc4: a DX11 bridge add-on of another project that re-issues this
  // evaluate as a Direct3D 12 DLSS evaluate on its own device, where the
  // D3D12 path serves NR once per frame.  BG3 v8.5.0-rc1: 10170 D3D12
  // evaluates served NR while the Vulkan create failed 26 times
  // (0xBAD00002), and every Vulkan evaluate read as an eligible decline
  // (ratio 0.4995); a Vulkan create that succeeded would run NR twice.
  // Only while the D3D12 path ran NR within the last 5 s, or NR came back
  // on less than 5 s ago after it once ran there: a bridge that stops, or
  // whose evaluates NR declines, hands the frames back here rather than
  // leave NR running nowhere.  The window outlasts a cold feature-18 create
  // (2.7 s measured, Resonance v8.5.0-rc1), so a re-enable never starts a
  // Vulkan create the bridge's frames would make redundant.  Without the
  // bridge, unchanged.
  const int64_t d3d12_success = d3d12_nr_success_ns.load(std::memory_order_relaxed);
  const bool bridge_serves =
      foreign_dx11_tool_seen.load(std::memory_order_relaxed)
      && !d3d12_present_seen.load(std::memory_order_relaxed) && d3d12_success != 0
      && SteadyNowNs() - std::max(d3d12_success, nr_off_seen_ns.load(std::memory_order_relaxed))
             < 5'000'000'000;
  if (bridge_yielding.exchange(bridge_serves) != bridge_serves
      && bridge_yield_changes.fetch_add(1, std::memory_order_relaxed) < 4) {
    Log(reshade::log::level::info,
        bridge_serves ? "Vulkan DLSS evaluates pass through: a DX11 bridge add-on of another"
                        " project re-issues them as Direct3D 12 DLSS evaluates, where NR runs"
                        " (source_other)"
                      : "Vulkan DLSS evaluates are served again: the DX11 bridge's Direct3D 12"
                        " path ran no NR for 5 s");
  }
  if (bridge_serves) {
    CountNrDecline(NrDeclineReason::kSourceOther);
    return result;
  }
  bool ray_reconstruction = false;
  uint32_t native_create_flags = 0;
  FeatureState native_contract;
  {
    RuntimeLock lock(runtime_mutex);
    const auto feature = features.find(handle);
    if (feature == features.end()
        || (feature->second.id != kFeatureDlss && feature->second.id != kFeatureDlssd)) {
      CountNrDecline(NrDeclineReason::kNgxNotDlssEvaluation);
      return result;
    }
    ray_reconstruction = feature->second.id == kFeatureDlssd;
    ++feature->second.ngx.sr_sequence;
    native_create_flags = feature->second.create_flags;
    native_contract.declared_output_width = feature->second.ngx.declared_output_width;
    native_contract.declared_output_height = feature->second.ngx.declared_output_height;
    native_contract.output_subrects_enabled = feature->second.ngx.output_subrects_enabled;
  }
  uint32_t captured = 0;
  GuardHook([&] { captured = RecordNativePresentGuides(command_buffer, parameters, native_contract, native_create_flags); });
  if (!nr_requested) {
    nr_off_seen_ns.store(SteadyNowNs(), std::memory_order_relaxed);
    CountNrDecline(NrDeclineReason::kNrDisabledEvaluation);
    return result;
  }
  if (dlss_evaluates.fetch_add(1, std::memory_order_relaxed) == 0) {
    Log(reshade::log::level::info,
        "first Vulkan DLSS evaluate intercepted (slot=" + std::to_string(slot) + ")");
  }
  GuardHook([&] {
    const auto input = UpscaledExecutionInput(ray_reconstruction);
    if (input.plan.valid && input.plan.requested[0] == stage_plan::Stage::PRESENT) {
      VkDevice evaluating_device = VK_NULL_HANDLE;
      {
        std::shared_lock lock(command_lists_mutex);
        const auto commands = command_lists.find(command_buffer);
        if (commands != command_lists.end() && commands->second.list != nullptr) {
          evaluating_device = reinterpret_cast<VkDevice>(commands->second.list->get_device()->get_native());
        }
      }
      bool present_owns_nr = false;
      const auto guide_policy = present_guides.load(std::memory_order_relaxed);
      if (evaluating_device != VK_NULL_HANDLE && (guide_policy == kPresentGuidesOptional || guide_policy == kPresentGuidesNever
          || (guide_policy == kPresentGuidesRequired && (captured & 1u) != 0))) {
        std::shared_lock lock(present_windows.mutex);
        present_owns_nr = std::ranges::any_of(present_windows.windows, [&](const auto& entry) {
          const auto& [identity, window] = entry;
          return window->device.device == evaluating_device && window->CanPresentNr();
        });
      }
      // The present route owns the one write. We must not feed its estimator
      // a scene already edited by this older Vulkan Upscaled fallback.
      if (present_owns_nr) {
        CountNrDecline(NrDeclineReason::kPresentHook);
        return;
      }
      if (present_fallback.fetch_add(1, std::memory_order_relaxed) == 0) {
        Log(reshade::log::level::warning,
            "No compatible Vulkan Present route for this device; NR uses the existing Upscaled hook point");
      }
    }
    const NrDeclineReason decline = ProcessNr(command_buffer, handle, parameters, input);
    if (decline == NrDeclineReason::kStagePlanUnavailable) {
      StagePlanAdmitted(input.plan);
    } else if (decline != NrDeclineReason::kCount) {
      CountNrDecline(decline);
    }
  });
  return result;
}

template <int Slot>
inline NVSDK_NGX_Result NVSDK_CONV HookedEvaluate(
    VkCommandBuffer command_buffer, const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback callback) {
  const auto real = ngx_serial::Serialized(reinterpret_cast<EvaluateFn>(slot_real[Slot].evaluate));
  return EvaluateBody(command_buffer, handle, parameters, Slot, [&] {
    return real(command_buffer, handle, parameters, callback);
  });
}

inline void RetireSuperSamplingSource(const NVSDK_NGX_Handle* handle) {
  RuntimeLock lock(runtime_mutex);
  GuardHook([&] {
    if (const auto feature = features.find(handle); feature != features.end()) {
      sr::Forget(feature->second.ngx.sr_binding);
      released_features.push_back(std::move(feature->second));
      released_features_pending.store(true, std::memory_order_release);
      features.erase(feature);
      if (configuration_facts.source == handle) ClearConfigurationFactsLocked();
    }
    DrainReleasedFeatures();
  });
}

template <int Slot>
inline NVSDK_NGX_Result NVSDK_CONV HookedRelease(NVSDK_NGX_Handle* handle) {
  Enter(kRelease);
  const auto real = ngx_serial::Serialized(reinterpret_cast<ReleaseFn>(slot_real[Slot].release));
  CallbackScope callback_scope;
  const NgxNesting nesting(&call_depth);
  const ngx_serial::Call ngx_turn;
  const auto result = real(handle);
  if (callback_scope && nesting.outermost && !InsideDirectCall() && NVSDK_NGX_SUCCEED(result)) {
    RetireSuperSamplingSource(handle);
  }
  return result;
}

inline CreateFn const kCreateWrappers[kMaxNgxSlots] = {
    HookedCreate<0>, HookedCreate<1>, HookedCreate<2>, HookedCreate<3>,
    HookedCreate<4>, HookedCreate<5>, HookedCreate<6>, HookedCreate<7>,
};
inline Create1Fn const kCreate1Wrappers[kMaxNgxSlots] = {
    HookedCreate1<0>, HookedCreate1<1>, HookedCreate1<2>, HookedCreate1<3>,
    HookedCreate1<4>, HookedCreate1<5>, HookedCreate1<6>, HookedCreate1<7>,
};
inline EvaluateFn const kEvaluateWrappers[kMaxNgxSlots] = {
    HookedEvaluate<0>, HookedEvaluate<1>, HookedEvaluate<2>, HookedEvaluate<3>,
    HookedEvaluate<4>, HookedEvaluate<5>, HookedEvaluate<6>, HookedEvaluate<7>,
};
inline ReleaseFn const kReleaseWrappers[kMaxNgxSlots] = {
    HookedRelease<0>, HookedRelease<1>, HookedRelease<2>, HookedRelease<3>,
    HookedRelease<4>, HookedRelease<5>, HookedRelease<6>, HookedRelease<7>,
};

inline NgxSlotHooks MakeHookItems(int slot) {
  return {{
      {"NVSDK_NGX_VULKAN_CreateFeature", &slot_real[slot].create,
       reinterpret_cast<void*>(kCreateWrappers[slot]), &slot_guard[slot].records[0]},
      {"NVSDK_NGX_VULKAN_CreateFeature1", &slot_real[slot].create1,
       reinterpret_cast<void*>(kCreate1Wrappers[slot]), &slot_guard[slot].records[1]},
      {"NVSDK_NGX_VULKAN_EvaluateFeature", &slot_real[slot].evaluate,
       reinterpret_cast<void*>(kEvaluateWrappers[slot]), &slot_guard[slot].records[2]},
      {"NVSDK_NGX_VULKAN_ReleaseFeature", &slot_real[slot].release,
       reinterpret_cast<void*>(kReleaseWrappers[slot]), &slot_guard[slot].records[3]},
  }};
}

inline const NgxSlotFamily kSlots = {
    "VULKAN",   slot_used,        slot_module, slot_noncore,
    slot_guard, &refused_modules, MakeHookItems};

// Caller holds runtime_mutex (InstallHooks' phase 2).  Same slot logic and
// retry schedule as the D3D11 family (TryHookNgx11Module).
inline bool TryHookModule(HMODULE module, const std::wstring& module_path, bool is_core) {
  if (module == nullptr) return false;
  const auto absent = absent_modules.find(module);
  if (absent != absent_modules.end()
      && absent->second == detour_guard::ImageIdentity(module)) {
    return false;
  }
  int slot = -1;
  if (!FindNgxSlot(kSlots, module, &slot)) return false;
  if (slot < 0) {
    NoteNgxSlotsFull(kSlots, module, module_path);
    return false;
  }
  if (GetProcAddress(module, "NVSDK_NGX_VULKAN_EvaluateFeature") == nullptr) {
    absent_modules[module] = detour_guard::ImageIdentity(module);
    return false;
  }
  const auto backing_off = failed_modules.find(module);
  if (backing_off != failed_modules.end()
      && present_generation < backing_off->second.next_attempt_present) {
    return false;
  }
  if (AttachNgxSlot(kSlots, slot, module, module_path) == 0) {
    NgxHookRetry& retry = failed_modules[module];
    bool announce = false;
    const uint64_t delay = NoteHookInstallFailure(
        retry.attempts, retry.next_attempt_present, announce);
    if (announce) {
      Log(reshade::log::level::warning,
          "detouring the NGX Vulkan exports FAILED for "
              + NarrowPath(module_path.c_str()) + "; its Vulkan evaluates pass"
              " through without NR. Attempt " + std::to_string(retry.attempts)
              + ", retrying in " + std::to_string(delay) + " presents");
    }
    return false;
  }
  failed_modules.erase(module);
  slot_used[slot] = true;
  slot_module[slot] = module;
  slot_noncore[slot].store(!is_core, std::memory_order_relaxed);
  ngx_ever_hooked.store(true, std::memory_order_relaxed);
  Log(reshade::log::level::info,
      "detoured NGX Vulkan module copy [" + std::to_string(slot) + "] "
          + NarrowPath(module_path.c_str()) + (is_core ? " (core)" : ""));
  // The Init capture sits on the core alone: that is where the game's NGX
  // Vulkan Init lands (plugins receive the core's forwarded calls).
  if (is_core && init_hooked_core.load(std::memory_order_acquire) == nullptr) {
    for (const detour_guard::Hook& hook : kInitHooks) {
      *hook.real = reinterpret_cast<void*>(GetProcAddress(module, hook.name));
    }
    size_t init_failed = 0;
    if (detour_guard::AttachAll(kInitHooks, &init_failed) != 0) {
      init_hooked_image = detour_guard::ImageIdentity(module);
      init_hooked_core.store(module, std::memory_order_release);
      // AttachAll also clears real on a failed attach. Check the exports
      // themselves so a partial install cannot impersonate full coverage.
      const auto covered = [module](std::initializer_list<size_t> indices) {
        bool present = false;
        for (const auto index : indices) {
          const auto& hook = kInitHooks[index];
          if (!GetProcAddress(module, hook.name)) continue;
          if (!*hook.real || !hook.record->target) return false;
          present = true;
        }
        return present;
      };
      if (covered({0, 1, 2, 4, 5})) {
        fully_observed_sr_init_core.store(module, std::memory_order_release);
        // Borrowing needs evidence that we can retire before the game's
        // last SDK owner shuts down, not only that its Init was observed.
        if (covered({6, 7})) {
          fully_observed_sr_core.store(module, std::memory_order_release);
        }
      }
    }
  }
  return true;
}

// Called from InstallHooks' phase 2 for every NGX candidate copy.
template <typename Candidates>
inline void HookModules(const Candidates& candidates) {
  SweepNgxSlots(kSlots);
  bool hooked = false;
  for (const auto& candidate : candidates) {
    if (TryHookModule(candidate.module, candidate.log_path, candidate.is_core)) hooked = true;
  }
  if (hooked && !ngx_any_hooked.exchange(true, std::memory_order_relaxed)) {
    int modules = 0;
    for (int s = 0; s < kMaxNgxSlots; ++s) if (slot_used[s]) ++modules;
    Log(reshade::log::level::info,
        "Vulkan NGX hooks installed across " + std::to_string(modules)
            + " module(s); the game's Vulkan DLSS evaluates are observed");
  }
}

// UnhookInstalledDetours' Vulkan half.  Fully re-armable.
inline void Unhook() {
  UninstallContextHooks();
  {
    std::lock_guard install(barrier_install_mutex);
    layout_observation_complete.store(false, std::memory_order_release);
    for (const detour_guard::Hook& hook : kBarrierHooks) {
      if (hook.record->target != nullptr) NoteDetourRemoval(detour_guard::Detach(hook));
    }
    for (const detour_guard::Hook& hook : kRecordingHooks) {
      if (hook.record->target != nullptr) {
        NoteDetourRemoval(detour_guard::Detach(hook));
      }
    }
    recording_hooks_attempted = false;
    native_barrier.store(nullptr, std::memory_order_release);
    barrier_observers_resolved.store(0, std::memory_order_relaxed);
    barrier_observers_attached.store(0, std::memory_order_relaxed);
    barrier_install_warned = false;
    barrier_install_attempted.store(false, std::memory_order_release);
  }
  for (int s = 0; s < kMaxNgxSlots; ++s) {
    if (slot_used[s]) ReleaseNgxSlot(kSlots, s);
  }
  fully_observed_sr_core.store(nullptr, std::memory_order_release);
  fully_observed_sr_init_core.store(nullptr, std::memory_order_release);
  if (const auto core = init_hooked_core.exchange(nullptr, std::memory_order_acq_rel); core != nullptr) {
    const bool same_image = detour_guard::ImageIdentity(core) == init_hooked_image;
    for (const detour_guard::Hook& hook : kInitHooks) {
      if (same_image) {
        NoteDetourRemoval(detour_guard::Detach(hook));
      } else {
        detour_guard::Forget(hook);
      }
    }
  }
  failed_modules.clear();
  absent_modules.clear();
  refused_modules.clear();
  ngx_any_hooked.store(false, std::memory_order_relaxed);
}

inline void OnInitDevice(reshade::api::device* device) {
  temporal_backend::client::Load();
  SetTemporalVulkanServices(&PRESENT_SERVICES);
  if (!present_queue_events.exchange(true)) {
    reshade::register_event<reshade::addon_event::present>(OnPresentBeforeEffects);
    reshade::register_event<reshade::addon_event::reshade_begin_effects>(OnPresentBeginEffects);
    reshade::register_event<reshade::addon_event::reshade_render_technique>(OnPresentTechnique);
    host_present_source.store(AroundHostPresent, std::memory_order_release);
    reshade::register_event<reshade::addon_event::init_command_queue>(OnInitPresentQueue);
    reshade::register_event<reshade::addon_event::destroy_command_queue>(OnDestroyPresentQueue);
  }
  // Prime outside the NGX evaluate detour: LoadLibrary can run the runtime's
  // DllMain, whose NGX callback would re-enter the prime and deadlock.
  PreloadNrRuntime(nullptr, /*for_vulkan=*/true);
  {
    std::lock_guard lock(context_mutex);
    api_devices[reinterpret_cast<VkDevice>(device->get_native())] = device;
  }
  if (!command_lists_registered.exchange(true)) {
    reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  }
  if (!image_events_registered.exchange(true)) {
    reshade::register_event<reshade::addon_event::begin_render_pass>(OnBeginTrackedRenderPass);
    reshade::register_event<reshade::addon_event::end_render_pass>(OnEndTrackedRenderPass);
    reshade::register_event<reshade::addon_event::execute_secondary_command_list>(
        OnExecuteSecondaryImageStates);
  }
  // The compute bind-point shadow (RestoreComputeState), only while the
  // restore is on and only once a Vulkan device exists: a D3D12 game's
  // binds never reach these callbacks.
  if (state_restore.load(std::memory_order_relaxed) != 0
      && !state_events_registered.exchange(true)) {
    reshade::register_event<reshade::addon_event::init_pipeline_layout>(OnInitPipelineLayout);
    reshade::register_event<reshade::addon_event::destroy_pipeline_layout>(
        OnDestroyPipelineLayout);
    reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::register_event<reshade::addon_event::bind_descriptor_tables>(
        OnBindDescriptorTables);
    reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
    reshade::register_event<reshade::addon_event::push_constants>(OnPushConstants);
  }
}

inline void UnregisterDeviceEvents() {
  if (present_queue_events.exchange(false)) {
    host_present_source.store(nullptr, std::memory_order_release);
    reshade::unregister_event<reshade::addon_event::present>(OnPresentBeforeEffects);
    reshade::unregister_event<reshade::addon_event::reshade_begin_effects>(OnPresentBeginEffects);
    reshade::unregister_event<reshade::addon_event::reshade_render_technique>(OnPresentTechnique);
    reshade::unregister_event<reshade::addon_event::init_command_queue>(OnInitPresentQueue);
    reshade::unregister_event<reshade::addon_event::destroy_command_queue>(OnDestroyPresentQueue);
  }
  if (command_lists_registered.exchange(false)) {
    reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  }
  if (image_events_registered.exchange(false)) {
    reshade::unregister_event<reshade::addon_event::begin_render_pass>(OnBeginTrackedRenderPass);
    reshade::unregister_event<reshade::addon_event::end_render_pass>(OnEndTrackedRenderPass);
    reshade::unregister_event<reshade::addon_event::execute_secondary_command_list>(
        OnExecuteSecondaryImageStates);
  }
  if (!state_events_registered.exchange(false)) return;
  reshade::unregister_event<reshade::addon_event::init_pipeline_layout>(OnInitPipelineLayout);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline_layout>(
      OnDestroyPipelineLayout);
  reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::unregister_event<reshade::addon_event::bind_descriptor_tables>(
      OnBindDescriptorTables);
  reshade::unregister_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
  reshade::unregister_event<reshade::addon_event::push_constants>(OnPushConstants);
}

// The telemetry group, stated only in a session whose Vulkan exports were
// ever detoured, so every other session's line stays byte-identical.
inline std::string Telemetry() {
  if (!ngx_ever_hooked.load(std::memory_order_relaxed)) return {};
  std::ostringstream out;
  out << " vk[creates="
      << entered[kCreate].load(std::memory_order_relaxed)
             + entered[kCreate1].load(std::memory_order_relaxed)
      << " evals=" << entered[kEvaluate].load(std::memory_order_relaxed)
      << " releases=" << entered[kRelease].load(std::memory_order_relaxed)
      << " inits=" << entered[kInit].load(std::memory_order_relaxed)
      << " dlss=" << dlss_evaluates.load(std::memory_order_relaxed)
      << " owner_mismatch=" << owner_mismatches.load(std::memory_order_relaxed)
      << " nr_evals=" << nr_evaluates.load(std::memory_order_relaxed)
      << " nr_passes=" << nr_passes.load(std::memory_order_relaxed)
      << " present_fallback=" << present_fallback.load(std::memory_order_relaxed)
      << " restores=" << restores.load(std::memory_order_relaxed)
      << " restore_partial=" << restores_partial.load(std::memory_order_relaxed)
      << " layout_hooks=" << barrier_observers_attached.load(std::memory_order_relaxed)
      << "/" << barrier_observers_resolved.load(std::memory_order_relaxed)
      << " sampled_layout_restores=" << sampled_layout_restores.load(std::memory_order_relaxed)
      << " divisor=" << divisor_last.load(std::memory_order_relaxed)
      << " divisor_reads=" << divisor_reads.load(std::memory_order_relaxed)
      << " divisor_lost=" << divisor_lost.load(std::memory_order_relaxed)
      << " context=" << (game_instance.load(std::memory_order_relaxed) != nullptr ? 1 : 0)
      << "]";
  return out.str();
}

}  // namespace vk

#endif
