/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend {

inline constexpr uint32_t WINDOW_ABI_VERSION = 5;
// Only the two frontend creation records grow. A v5 companion rejects the
// extended request before it can mistake a low-resolution buffer for output.
inline constexpr uint32_t VIDEO_FRONTEND_ABI_VERSION = 6;
inline constexpr wchar_t INDEPENDENT_FFX_DX12_DLL[] = L"nexus-ffx-dx12.dll";
inline constexpr GUID VIDEO_OUTPUT_DXGI{0x674d7c35, 0x24b7, 0x4238, {0x8b, 0x41, 0x9d, 0x62, 0x7d, 0x2a, 0xb7, 0x78}};

template <typename T>
inline HRESULT ReadVideoProperty(UINT* size, void* data, const T& value) noexcept {
  if (size == nullptr) return E_INVALIDARG;
  const auto capacity = *size;
  *size = sizeof(value);
  if (data == nullptr) return S_OK;
  if (capacity < sizeof(value)) return DXGI_ERROR_MORE_DATA;
  std::memcpy(data, &value, sizeof(value));
  return S_OK;
}

inline UINT VideoSourceDimension(UINT area, UINT input, UINT output) noexcept {
  return (std::max)(1u, static_cast<UINT>((uint64_t{area} * output + input / 2u) / input));
}

struct VideoExtent {
  uint32_t width = 0, height = 0;
  bool operator==(const VideoExtent&) const = default;
};

struct VideoEdit {
  bool nr_edited = false;
  bool reset = false;
  uint64_t nr_workload = 0;
};

// A staged optical-flow estimate can run alongside the first part of the
// colour chain. Reopen the list without resetting its allocator. The frontend
// retains this entire slot until the final queue signal covers both parts.
struct VideoPrefixDx12 {
  ID3D12CommandAllocator* allocator = nullptr;
  bool submitted = false;
  HRESULT result = S_FALSE;

  HRESULT Submit(ID3D12CommandQueue* queue, ID3D12GraphicsCommandList* commands) noexcept {
    result = commands->Close();
    if (FAILED(result)) return result;
    ID3D12CommandList* lists[]{commands};
    queue->ExecuteCommandLists(1, lists);
    submitted = true;
    result = commands->Reset(allocator, nullptr);
    return result;
  }
};

struct VideoFrameDx12 {
  IDXGISwapChain4* application = nullptr;
  IUnknown* application_color = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12GraphicsCommandList* commands = nullptr;
  // The closed application image and a distinct, slot-owned UAV/RT at
  // presentation resolution. Both enter and leave Record in COMMON.
  ID3D12Resource* input = nullptr;
  ID3D12Resource* output = nullptr;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint64_t buffer_generation = 0, application_attempt = 0;
  uint32_t slot = 0;
  // Borrowed only during Record. Expose to FG after successful submission.
  VideoEdit* edit = nullptr;
  VideoPrefixDx12* prefix = nullptr;
};

// The pinned add-on owns the implementation and deletes it on final Release.
// The frontend serializes these calls with its Present/Resize path. The filter
// never presents and the downstream owner receives the resolved base only.
struct VideoOutputDx12 {
  virtual ULONG AddRef() noexcept = 0;
  virtual ULONG Release() noexcept = 0;
  virtual VideoExtent Destination(HWND window, VideoExtent source, bool windowed) const noexcept = 0;
  virtual HRESULT Record(const VideoFrameDx12& frame) noexcept = 0;
  // A successful Record gets exactly one resolution. A null fence with zero
  // means the list was discarded, a null fence with UINT64_MAX a failed signal.
  virtual void Submitted(ID3D12Fence* fence, uint64_t value) noexcept = 0;
  virtual void Presented(HRESULT result) noexcept = 0;
  // The presentation queue has completed every video recording. A source
  // region or generation change alone does not imply that completion.
  virtual void RetireBuffers() noexcept = 0;
};

inline HRESULT AllocateVideoColor(ID3D12Device* device, VideoExtent size, DXGI_FORMAT format,
                                  ID3D12Resource** output) noexcept {
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC texture{
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = size.width, .Height = size.height,
      .DepthOrArraySize = 1, .MipLevels = 1, .Format = format, .SampleDesc = {1, 0},
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
  return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture, D3D12_RESOURCE_STATE_COMMON,
                                          nullptr, IID_PPV_ARGS(output));
}

inline constexpr GUID APPLICATION_FRAME_IDENTITY_DXGI{0x59355a1d, 0x68d3, 0x438f, {0xb5, 0x49, 0x2c, 0xe8, 0xeb, 0x57, 0x9c, 0x71}};
inline constexpr GUID FIXED_BUFFER_COUNT_DXGI{0x2a5ab9a3, 0x74df, 0x4570, {0xaf, 0x5b, 0x57, 0xf0, 0x5e, 0xa2, 0x51, 0xb1}};
inline constexpr GUID XEFG_APPLICATION_LATENCY_CHAIN_DXGI{0x80c1e745, 0x94b7, 0x45d2, {0x9b, 0xb4, 0xea, 0xc3, 0x64, 0xb3, 0x63, 0x82}};
inline constexpr GUID XEFG_SELECT_BASE_DXGI{0x35e45ce2, 0xac42, 0x48ce, {0x95, 0xac, 0xf6, 0x2d, 0x01, 0x4a, 0x00, 0xa9}};
inline constexpr GUID XEFG_SELECT_BASE_WITH_FLAGS_DXGI{0x0d096171, 0xf35e, 0x4042, {0x80, 0x75, 0x03, 0xd2, 0x17, 0xe6, 0xa7, 0x7a}};
inline constexpr GUID XEFG_PREPARE_WITH_IDENTITY_DX11{0xa221728d, 0x45b2, 0x48e7, {0x9f, 0xb7, 0x77, 0x5f, 0xca, 0x5c, 0x2d, 0x7b}};
inline constexpr char SUPPORTS_XEFG_HANDOFF_DX11[] = "NexusTemporalSupportsXeFGHandoffDx11";
using XeFGSelectBaseDx12 = bool (*)(void*) noexcept;
using XeFGSelectBaseWithFlagsDx12 = bool (*)(void*, UINT) noexcept;
struct XeFGHandoffDx12 {
  XeFGSelectBaseDx12 select_base = nullptr;
  // Borrowed under the frontend's present lock until the control call returns.
  IDXGISwapChain4* (*output_control)(void*) noexcept = nullptr;
};

// The staged owner supplies a borrowed physical chain during construction.
// Keep a frontend reference so its latency control outlives the Intel proxy.
inline Microsoft::WRL::ComPtr<IDXGISwapChain2> TakeXeFGApplicationLatencyChain(IDXGISwapChain4* proxy) noexcept {
  if (proxy == nullptr) return {};
  IDXGISwapChain2* chain = nullptr;
  UINT size = sizeof(chain);
  if (FAILED(proxy->GetPrivateData(XEFG_APPLICATION_LATENCY_CHAIN_DXGI, &size, &chain)) || size != sizeof(chain)) {
    return {};
  }
  Microsoft::WRL::ComPtr<IDXGISwapChain2> retained = chain;
  proxy->SetPrivateData(XEFG_APPLICATION_LATENCY_CHAIN_DXGI, 0, nullptr);
  return retained;
}

inline constexpr GUID XEFG_DX11_COPY_ORDER_CONTROL{0xffce48b9, 0x64a5, 0x4be5, {0x8a, 0x39, 0x72, 0x47, 0xd6, 0x60, 0x66, 0xf0}};
struct XeFGDx11CopyOrderControl {
  // The frontend owns its Window until it has finished draining Bridge work.
  void* context = nullptr;
  void (*enable)(void*) noexcept = nullptr;
  void (*before_drain)(void*) noexcept = nullptr;
};

inline XeFGDx11CopyOrderControl TakeXeFGDx11CopyOrderControl(IDXGISwapChain4* proxy) noexcept {
  if (proxy == nullptr) return {};
  XeFGDx11CopyOrderControl control;
  UINT size = sizeof(control);
  if (FAILED(proxy->GetPrivateData(XEFG_DX11_COPY_ORDER_CONTROL, &size, &control)) || size != sizeof(control)
      || control.context == nullptr || control.enable == nullptr || control.before_drain == nullptr
      || FAILED(proxy->SetPrivateData(XEFG_DX11_COPY_ORDER_CONTROL, 0, nullptr))) return {};
  control.enable(control.context);
  return control;
}

// A presenting owner can consume the closed B and the host UI layer directly.
// Without this opt-in, the D3D11 frontend supplies a separate pre-GUI scene.
inline constexpr GUID HOST_GUI_COMPLETE_BASE_DXGI{0x622bf73a, 0x3c56, 0x4fa1, {0xa4, 0x05, 0x9b, 0x32, 0x22, 0x77, 0x35, 0xf0}};
inline constexpr uint32_t HOST_GUI_COMPLETE_BASE_DXGI_VERSION = 1;

// This owner submits all reads of the borrowed host GUI inputs on the frontend
// queue before returning a Prepare receipt with a first-read fence.
inline constexpr GUID HOST_GUI_READS_END_IN_PREPARE_DXGI{0x3b6a1496, 0x2145, 0x4754, {0xa2, 0x77, 0x69, 0x7f, 0xa9, 0xe8, 0x19, 0x1e}};
inline constexpr uint32_t HOST_GUI_READS_END_IN_PREPARE_DXGI_VERSION = 1;

// The presenting owner may require recreation for a different buffer count.
inline bool SupportsResizeBufferCount(IDXGISwapChain4* chain, UINT requested) noexcept {
  if (requested == 0) return true;
  UINT fixed = 0, size = sizeof(fixed);
  return FAILED(chain->GetPrivateData(FIXED_BUFFER_COUNT_DXGI, &size, &fixed)) || size != sizeof(fixed) || requested == fixed;
}
struct ApplicationFrameIdentityDxgi {
  uint64_t buffer_generation = 0, application_attempt = 0;
  bool operator==(const ApplicationFrameIdentityDxgi&) const = default;
};

// Optional on a v6 frontend. The host owns the current full application
// image in PRESENT state. The frontend owns all recording and retirement.
inline constexpr GUID VIDEO_HOST_COLOR_DXGI{0xa96eae00, 0xe97f, 0x4a81, {0x8a, 0x74, 0x0f, 0xcb, 0xfa, 0xb1, 0x58, 0x60}};
struct VideoHostColorDxgi {
  IUnknown* queue = nullptr;
  HRESULT (*run)(IDXGISwapChain4*, ApplicationFrameIdentityDxgi, IUnknown*) noexcept = nullptr;
};

inline void CopyVideoColor(ID3D12GraphicsCommandList* list, ID3D12Resource* from, ID3D12Resource* to) noexcept {
  D3D12_RESOURCE_BARRIER barriers[] {
      {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
       .Transition = {from, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE}},
      {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
       .Transition = {to, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST}}};
  list->ResourceBarrier(2, barriers);
  list->CopyResource(to, from);
  for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  list->ResourceBarrier(2, barriers);
}

// Once Record has run, even a discarded list must not run the models again
// on the host's later FX or GUI. Only the completed handoff carries an edit.
struct VideoHostRecording {
  ApplicationFrameIdentityDxgi source;
  VideoEdit edit;
  uint64_t signal = 0;
  uint32_t slot = 0;

  HRESULT Execute(VideoOutputDx12* video, VideoFrameDx12 frame, bool* executed, const auto& write_back) noexcept {
    source = {frame.buffer_generation, frame.application_attempt};
    slot = frame.slot;
    frame.edit = &edit;
    const auto recorded = video->Record(frame);
    *executed = frame.prefix->submitted;
    if (FAILED(recorded)) return recorded;
    write_back(frame);
    if (const auto result = frame.commands->Close(); FAILED(result)) {
      video->Submitted(nullptr, 0);
      return result;
    }
    ID3D12CommandList* lists[]{frame.commands};
    frame.queue->ExecuteCommandLists(1, lists);
    *executed = true;
    return S_OK;
  }
};

// Owners set this on private command lists whose recordings never change
// application camera constants. The contract covers every Reset of that list.
inline constexpr GUID CAMERA_NEUTRAL_COMMANDS_DX12{0xf591bc5c, 0x9525, 0x46a0, {0xa6, 0x9d, 0x34, 0xdd, 0x46, 0xb0, 0x8b, 0x42}};
inline constexpr uint32_t CAMERA_NEUTRAL_COMMANDS_DX12_VERSION = 1;

inline bool MarkCameraNeutralCommandsDx12(ID3D12CommandList* commands) noexcept {
  return commands != nullptr && SUCCEEDED(commands->SetPrivateData(
      CAMERA_NEUTRAL_COMMANDS_DX12, sizeof(CAMERA_NEUTRAL_COMMANDS_DX12_VERSION), &CAMERA_NEUTRAL_COMMANDS_DX12_VERSION));
}

inline bool IsCameraNeutralCommandsDx12(ID3D12CommandList* commands) noexcept {
  if (commands == nullptr) return false;
  uint32_t version = 0;
  UINT size = sizeof(version);
  return SUCCEEDED(commands->GetPrivateData(CAMERA_NEUTRAL_COMMANDS_DX12, &size, &version))
      && size == sizeof(version) && version == CAMERA_NEUTRAL_COMMANDS_DX12_VERSION;
}

// The DXGI frontend closes an application frame and transfers it to the
// physical output. That delivery is not a new game producer even when the
// application and physical swapchain share backbuffers. Its command list
// remains private across Reset. Camera neutrality alone is insufficient.
inline constexpr GUID FRONTEND_TRANSFER_DX12{0x4546cea1, 0x3709, 0x4085, {0x89, 0x0c, 0xfb, 0xad, 0xd6, 0x49, 0x41, 0xbe}};

inline void MarkFrontendTransferDx12(ID3D12CommandList* commands) noexcept {
  MarkCameraNeutralCommandsDx12(commands);
  constexpr uint32_t transfer = 1;
  if (commands != nullptr) commands->SetPrivateData(FRONTEND_TRANSFER_DX12, sizeof(transfer), &transfer);
}

inline bool IsFrontendTransferDx12(ID3D12CommandList* commands) noexcept {
  uint32_t transfer = 0;
  UINT size = sizeof(transfer);
  return commands != nullptr && SUCCEEDED(commands->GetPrivateData(FRONTEND_TRANSFER_DX12, &size, &transfer))
      && size == sizeof(transfer) && transfer == 1;
}

enum class WindowResult : uint32_t { READY,
                                     WARMING,
                                     DISABLED,
                                     REPEATED,
                                     INVALID_INPUT,
                                     FAILED,
                                     MEDIA_BASE_ONLY,
                                     HOST_GUI_FAILED,
                                     EXTERNAL_PENDING };

enum class PacingOwner : uint8_t { UNCONFIRMED, NVIDIA_DRIVER, INTEL_SDK, NEXUS, STREAMLINE };

// Private data on the native chain lets the separately built DXGI frontend
// select isolated application buffers without changing the window-function ABI.
inline constexpr GUID NVIDIA_VFG_PHYSICAL_OUTPUT{0x82d29896, 0x1ed2, 0x4d75, {0x96, 0x63, 0x66, 0xaf, 0x2d, 0xc0, 0x3a, 0x25}};
inline constexpr uint32_t NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION = 1;
// Optional clean-color handoff. The texture's IUnknown keeps that exact
// capture unwritable until the model history and its recorded reads release it.
inline constexpr GUID NVIDIA_VFG_DX11_CLEAN_BORROW{0x4f532b38, 0xe10e, 0x4e3e, {0x9c, 0x24, 0xfc, 0xdf, 0x3b, 0xbc, 0x72, 0xc0}};
inline constexpr uint32_t NVIDIA_VFG_DX11_CLEAN_BORROW_VERSION = 1;
inline constexpr GUID NVIDIA_VFG_RETRY_DXGI{0x96fe864f, 0xe21f, 0x451a, {0x89, 0x6f, 0x64, 0x26, 0x88, 0x9b, 0xee, 0x4c}};
// Switching from an unsynchronized retry to a synchronized one requires dropping ALLOW_TEARING.
inline constexpr UINT NVIDIA_VFG_RETRY_PACING_FLAGS = DXGI_PRESENT_DO_NOT_WAIT | DXGI_PRESENT_ALLOW_TEARING;
inline constexpr GUID NVIDIA_VFG_STATUS_DXGI{0x0006afac, 0x4c8d, 0x4ee7, {0xaa, 0x2f, 0xb3, 0x8d, 0xbd, 0xa5, 0xdd, 0xb5}};
inline constexpr GUID NVIDIA_VFG_OUTPUT_LIMIT_DXGI{0x3cf5e8af, 0x4efb, 0x46c5, {0x8a, 0xb6, 0x1a, 0xfa, 0xf8, 0x60, 0x9f, 0x81}};

inline constexpr GUID NVIDIA_VFG_DYNAMIC_STATUS_DXGI{0x413066ba, 0xcd8b, 0x4d5d, {0xb3, 0xe8, 0x9f, 0x17, 0x09, 0xcb, 0x97, 0x58}};
inline constexpr GUID NVIDIA_VFG_NR_WORKLOAD_DXGI{0x3c36747d, 0x3ffe, 0x4edc, {0x8f, 0x91, 0x9a, 0xc7, 0xac, 0x1f, 0xfc, 0xfb}};
struct VfgNrWorkloadDxgi {
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0, applied_size = 0;
};
enum class VfgDynamicDeliveryState : uint32_t { PREPARING, CONFIRMED, BASE_ONLY, UNAVAILABLE };

struct VfgDynamicStatusDxgi {
  uint64_t generation = 0, intent = 0, window_serial = 0;
  int64_t begin_ns = 0, end_ns = 0;
  uint32_t desired = 0, applied = 0, maximum = 0, target_fps = 0, nexus_limit = 0, driver_limit = 0;
  double goal = 0., target = 0., accepted_fps = 0., source_fps = 0., accepted_multiplier = 0., proxy_error = 0.;
  double split_fps[2]{};
  double full_refresh_capacity = 0.;
  uint32_t target_source = 0;  // dynamic_fg::GoalSource
  uint32_t last_confirmed = 0, group_accepted_mask = 0;
  VfgDynamicDeliveryState delivery = VfgDynamicDeliveryState::PREPARING;
  WindowResult preparation = WindowResult::DISABLED;
  bool rate_comparable = false, allocation_refused = false;
  bool driver_limit_configured = false;
  bool operator==(const VfgDynamicStatusDxgi&) const = default;
};

struct OutputLimitStatus {
  uint32_t target_fps = 0;
  PacingOwner owner = PacingOwner::UNCONFIRMED;
  uint64_t software_waits = 0;
  float accepted_fps = 0.f;
  bool operator==(const OutputLimitStatus&) const = default;
};
using VfgOutputLimitDxgi = OutputLimitStatus;

inline constexpr GUID NVIDIA_VFG_PACING_DXGI{0x3a45cd37, 0x71ba, 0x43ce, {0x93, 0x7d, 0xf6, 0xf0, 0x2a, 0xbe, 0xab, 0xf1}};
struct VfgPacingDxgi {
  uint64_t generation = 0;
  PacingOwner owner = PacingOwner::UNCONFIRMED;
  bool operator==(const VfgPacingDxgi&) const = default;
};

// The FSR frontend and its companion exchange only this window's request
// and the owner's actual result. Older companions ignore these private keys.
inline constexpr GUID INDEPENDENT_FG_OUTPUT_LIMIT_REQUEST_DXGI{0xc3adf90a, 0x957a, 0x4d42, {0xb6, 0x45, 0x32, 0xef, 0x71, 0xd9, 0x24, 0xe6}};
inline constexpr GUID INDEPENDENT_FG_OUTPUT_LIMIT_STATUS_DXGI{0xdbc4d4f7, 0x60e2, 0x48b2, {0xb3, 0x12, 0x98, 0x25, 0x93, 0xda, 0x21, 0x77}};

struct OutputLimitRequestDxgi {
  uint64_t buffer_generation = 0;
  uint32_t target_fps = 0;
  // A retained DO_NOT_WAIT retry skips Prepare. The registered frontend can
  // still release or change the limit on that same source.
  uint32_t (*read_current)(uintptr_t frontend) noexcept = nullptr;
  uintptr_t frontend = 0;
  bool operator==(const OutputLimitRequestDxgi&) const = default;
};

struct OutputLimitStatusDxgi {
  uint64_t buffer_generation = 0;
  OutputLimitStatus limit;
  bool operator==(const OutputLimitStatusDxgi&) const = default;
};

enum class VfgAvailability : uint32_t {
  DISABLED,
  WARMING,
  READY,
  MISSING_RUNTIME,
  UNSUPPORTED_DEVICE,
  UNSUPPORTED_COLOR,
  MODEL_LOAD_FAILED,
  EVALUATION_FAILED,
};
struct VfgStatusDxgi {
  VfgAvailability availability = VfgAvailability::DISABLED;
  uint32_t model = 0, multiplier = 0;
  uint64_t generation = 0, generated_presents = 0;
  int32_t runtime_result = 0;
  uint32_t present_flags = 0;
  WindowResult preparation = WindowResult::DISABLED;
  uint64_t prepared_sources = 0, scheduled_pairs = 0;
  bool operator==(const VfgStatusDxgi&) const = default;
};

struct WindowObservationDx12 {
  ID3D12GraphicsCommandList* commands = nullptr;
  ID3D12Resource* color = nullptr;
  D3D12_RESOURCE_STATES color_state = D3D12_RESOURCE_STATE_COMMON;
  uint64_t backend_sequence = 0;
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0;
  bool generated = false;
};
using WindowObserverDx12 = void (*)(const WindowObservationDx12*, void*) noexcept;

struct CreateWindowDx12 {
  uint32_t abi_version = WINDOW_ABI_VERSION;
  ID3D12CommandQueue* queue = nullptr;
  IDXGIFactory* factory = nullptr;
  HWND window = nullptr;
  const DXGI_SWAP_CHAIN_DESC1* description = nullptr;
  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen = nullptr;
  const wchar_t* library_path = nullptr;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  WindowObserverDx12 observer = nullptr;
  void* observer_context = nullptr;
};

struct WindowMediaTimingDx12 {
  bool identified = false;
  bool observed_timing = false;
  // Absolute QueryPerformanceCounter ticks in this process's clock domain.
  // A zero target is unknown; a zero clock does not rule out public PTS
  // mapped to a relative anchor. Actual source PTS remains in source_time_ns.
  int64_t base_due_qpc = 0;
  uintptr_t clock = 0;
  // Only when trusted for this midpoint. Known null is deliberately empty;
  // unknown cannot substitute the following base's timed subtitle layer.
  bool interpolation_ui_known = false;
  ID3D12Resource* interpolation_ui = nullptr;
};

struct WindowFrameDx12 {
  ID3D12Resource* final_color = nullptr;
  D3D12_RESOURCE_STATES color_state = D3D12_RESOURCE_STATE_PRESENT;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Fence* producer_fence = nullptr;
  uint64_t producer_value = 0;
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0;
  int64_t source_time_ns = 0;
  float frame_time_ms = 0.f;
  float motion_scale_x = 0.f, motion_scale_y = 0.f;
  float near_plane = 0.1f, far_plane = 1000.f;
  float vertical_fov = 1.0471975512f, world_units_to_meters = 1.f;
  float jitter_x = 0.f, jitter_y = 0.f;
  float minimum_luminance = 0.f, maximum_luminance = 1000.f;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  bool inverted_depth = true;
  bool enabled = true;
  bool discontinuity = false;
  bool nr_edited = false;
  // When supplied, this is a real independent UI layer. It selects SDK UI
  // composition. In this case final_color is the scene WITHOUT this UI.
  // With no ui, final_color is the complete already-composited base image.
  ID3D12Resource* ui = nullptr;
  bool premultiplied_ui = true;
  WindowMediaTimingDx12 media;
  bool do_not_wait = false;
  // With a separate host UI, final_color retains the existing scene role.
  // This is the complete B, including game HUD and the actual host GUI draw.
  ID3D12Resource* complete_base = nullptr;
};

struct WindowReceiptDx12 {
  WindowResult result = WindowResult::FAILED;
  uint64_t backend_sequence = 0;
  uint64_t source_epoch = 0, source_sequence = 0, color_version = 0;
  ID3D12Fence* first_read_fence = nullptr;
  uint64_t first_read_value = 0;
  bool first_color_read_submitted = false;
  bool generation_scheduled = false;
  bool reset_to_scratch = false;
};

struct WindowStatusDx12 {
  uint64_t backend_sequence = 0;
  uint64_t prepared_sources = 0, reset_dispatches = 0;
  uint64_t generated_dispatches = 0, base_callbacks = 0, generated_callbacks = 0;
  uint64_t accepted_app_presents = 0;
  uint64_t last_source_epoch = 0, last_source_sequence = 0;
  uint64_t gpu_memory_bytes = 0;
  uint32_t sdk_return_code = 0;
  bool enabled = false;
  bool display_statistics_valid = false;
  DXGI_FRAME_STATISTICS display_statistics{};
  HRESULT last_present_result = S_OK;
  uint64_t media_generation_misses = 0;
  uint64_t media_generated_presents = 0;
};

struct CreateGeneratorDx12 {
  uint32_t abi_version = WINDOW_ABI_VERSION;
  ID3D12Device* device = nullptr;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  bool inverted_depth = true;
  const wchar_t* library_path = nullptr;
};

struct GeneratorFrameDx12 {
  ID3D12GraphicsCommandList* commands = nullptr;
  const WindowFrameDx12* input = nullptr;
  ID3D12Resource* output = nullptr;
  D3D12_RESOURCE_STATES output_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  uint64_t backend_sequence = 0;
  bool reset = false;
};

using CreateGeneratorDx12Fn = WindowResult (*)(const CreateGeneratorDx12*, void**) noexcept;
using RecordGeneratorDx12Fn = WindowResult (*)(void*, const GeneratorFrameDx12*) noexcept;
// The bridge/presentation owner must finish its final GPU read before destroy.
using DestroyGeneratorDx12Fn = void (*)(void*) noexcept;

struct Dx11SourceFrame {
  IDXGISwapChain4* application = nullptr;
  ID3D11Texture2D* application_color = nullptr;
  // Prepare can read the closed color on the Bridge queue. The frontend has
  // already queued its producer wait there; readers on other queues wait
  // on the supplied fence and value themselves.
  ID3D12Resource* shared_color = nullptr;
  D3D12_RESOURCE_STATES shared_state = D3D12_RESOURCE_STATE_COMMON;
  ID3D12Fence* producer_fence = nullptr;
  uint64_t producer_value = 0;
  uint64_t buffer_generation = 0, application_attempt = 0;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  const DXGI_PRESENT_PARAMETERS* presentation_parameters = nullptr;

  // Closed application input before host effects, distinct from shared_color.
  // If provided, queue reads on the existing Bridge queue during Prepare;
  // the frontend signals completion only after those reads were enqueued.
  ID3D12Resource* pre_effects_color = nullptr;
  D3D12_RESOURCE_STATES pre_effects_state = D3D12_RESOURCE_STATE_COMMON;
  ID3D12Fence* pre_effects_fence = nullptr;
  uint64_t pre_effects_value = 0;
  DXGI_COLOR_SPACE_TYPE pre_effects_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  VideoEdit video_edit;  // Only supplied by VIDEO_FRONTEND_ABI_VERSION.
};
using PrepareDx11Frame = bool (*)(const Dx11SourceFrame*, WindowFrameDx12*, void*) noexcept;
using SubmittedDx11Frame = void (*)(const Dx11SourceFrame*, const WindowReceiptDx12*, HRESULT, void*) noexcept;

struct Dx11PrepareReceipt {
  // The early fence can cover the whole borrow only when late preparation
  // has no reader of pre_effects_color, including the window owner.
  bool pre_effects_not_read = false;
};
using PrepareDx11FrameWithReceipt = bool (*)(const Dx11SourceFrame*, WindowFrameDx12*, Dx11PrepareReceipt*, void*) noexcept;

struct Dx11Callbacks {
  PrepareDx11Frame prepare = nullptr;
  SubmittedDx11Frame submitted = nullptr;
  void* context = nullptr;
};

struct CreateFrontendDx11 {
  uint32_t abi_version = WINDOW_ABI_VERSION;
  ID3D11Device* application_device = nullptr;
  ID3D11DeviceContext* application_context = nullptr;
  ID3D12Device* bridge_device = nullptr;
  CreateWindowDx12 window;
  Dx11Callbacks callbacks;
  VideoOutputDx12* video = nullptr;
};

using CreateFrontendDx11Fn = WindowResult (*)(const CreateFrontendDx11*, void**, IDXGISwapChain4**) noexcept;
// The owner is borrowed from the returned COM frontend; hold that COM object
// while calling Configure/Clear. Clear detaches new calls. An admitted call
// retains its code module and needs a context that survives that callback.
using ConfigureFrontendDx11Fn = void (*)(void*, const Dx11Callbacks*) noexcept;
using ClearFrontendDx11Fn = void (*)(void*) noexcept;
// nullptr detaches all; a token detaches only registrations with that context.
using ClearAllFrontendsDx11Fn = void (*)(const void*) noexcept;
using ActiveFrontendsDx11Fn = uint32_t (*)() noexcept;
// Compare the exact native frontend COM identity without taking a reference.
using OwnsFrontendDx11Fn = bool (*)(const IDXGISwapChain4*) noexcept;
// Called before host effects on an owned, live frontend for this application
// attempt. TEST and nonblocking retries do not fire the host present event.
using CapturePreEffectsFrontendDx11Fn = bool (*)(IDXGISwapChain4*) noexcept;
// The callback may enqueue reads only on the supplied queue and after the
// supplied D11 producer point. The frontend retires this borrow on that queue.
struct Dx11PreEffectsSource {
  IDXGISwapChain4* frontend = nullptr;
  ID3D11Texture2D* application_color = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12Resource* color = nullptr;
  ID3D12Fence* producer_fence = nullptr;
  uint64_t producer_value = 0;
  uint64_t buffer_generation = 0, application_attempt = 0;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
};
using Dx11PreEffectsReader = void (*)(const Dx11PreEffectsSource&, void*) noexcept;
using CapturePreEffectsWithReaderDx11Fn = bool (*)(IDXGISwapChain4*, Dx11PreEffectsReader, void*) noexcept;
// Both inputs belong to the actual stock GUI draw on this exact frontend.
// The application buffer must still have its complete FX color without GUI.
using CaptureHostGuiFrontendDx11Fn = bool (*)(IDXGISwapChain4*, ID3D11Texture2D*, ID3D11Texture2D*) noexcept;
// Resolve the original native COM device when the host returns its public proxy.
using HostGuiDeviceIdentityDx11 = const void* (*)(IUnknown*) noexcept;
using CaptureHostGuiWithDeviceIdentityFrontendDx11Fn = bool (*)(
    IDXGISwapChain4*, ID3D11Texture2D*, ID3D11Texture2D*, HostGuiDeviceIdentityDx11) noexcept;
// Called by the first callback of the actual GUI draw, before capture is
// attempted. Rendered GUI and delivery of its separate layer are distinct.
using ObserveHostGuiFrontendDx11Fn = bool (*)(IDXGISwapChain4*, DXGI_COLOR_SPACE_TYPE*) noexcept;

using CreateWindowDx12Fn = WindowResult (*)(const CreateWindowDx12*, void**, IDXGISwapChain4**) noexcept;
using PrepareWindowDx12Fn = WindowResult (*)(void*, const WindowFrameDx12*, WindowReceiptDx12*) noexcept;
// Optional DX11 relay route. The application attempt orders closed buffers
// even when the temporal source is absent or has restarted its own clock.
using XeFGPrepareWithIdentityDx11 = WindowResult (*)(void*, const WindowFrameDx12*, WindowReceiptDx12*,
                                                    ApplicationFrameIdentityDxgi) noexcept;
// Accepts at most one application base. Synchronous owners return the actual
// base Present result. An asynchronous VFG owner returns its bounded intake
// result and records physical B and I independently on the same chain.
using PresentWindowDx12Fn = HRESULT (*)(void*, UINT, UINT, WindowReceiptDx12*) noexcept;
using DisableWindowDx12Fn = void (*)(void*) noexcept;
using ObserveWindowPresentDx12Fn = void (*)(void*, HRESULT) noexcept;
using BeginWindowResizeDx12Fn = void (*)(void*) noexcept;
// WARMING lets the frontend present B and retry optional generation setup on its next turn.
using EndWindowResizeDx12Fn = WindowResult (*)(void*, DXGI_COLOR_SPACE_TYPE) noexcept;
using QueryWindowDx12Fn = void (*)(void*, WindowStatusDx12*) noexcept;
// First release the returned DXGI primary reference; the SDK context's extra
// reference keeps it alive. Destroy then drains that context and releases its
// last reference before unloading its implementation DLL. A COM frontend owns
// both and performs this order in its destructor, not an early host event.
using DestroyWindowDx12Fn = void (*)(void*) noexcept;

struct WindowFunctionsDx12 {
  CreateWindowDx12Fn create = nullptr;
  PrepareWindowDx12Fn prepare = nullptr;
  DisableWindowDx12Fn disable = nullptr;
  ObserveWindowPresentDx12Fn observe_present = nullptr;
  BeginWindowResizeDx12Fn begin_resize = nullptr;
  EndWindowResizeDx12Fn end_resize = nullptr;
  QueryWindowDx12Fn query = nullptr;
  DestroyWindowDx12Fn destroy = nullptr;
  PresentWindowDx12Fn present = nullptr;
};

using CreateConfiguredFrontendDx11Fn = WindowResult (*)(const CreateFrontendDx11*, const WindowFunctionsDx12*,
                                                         void**, IDXGISwapChain4**) noexcept;
using CreateConfiguredFrontendWithReceiptDx11Fn = WindowResult (*)(const CreateFrontendDx11*, const WindowFunctionsDx12*,
                                                                    PrepareDx11FrameWithReceipt, void**,
                                                                    IDXGISwapChain4**) noexcept;
}  // namespace renodx::addons::dlss5::temporal_backend
