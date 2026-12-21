/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <utility>
#include <vector>

#include "../temporal_dxgi_native.hpp"
#include "../temporal_fg_api.hpp"
#include "display_cadence_dxgi.hpp"
#include "fg_dx12.hpp"
#include "standalone_xefg_output_factory.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::dx11_frontend {
using Microsoft::WRL::ComPtr;
struct CallbackRegistration {
  std::shared_mutex mutex;
  Dx11Callbacks callbacks;
  PrepareDx11FrameWithReceipt prepare_with_receipt = nullptr;
  uint64_t revision = 0;

  bool Replace(const Dx11Callbacks& value, const void* expected_context = nullptr,
               PrepareDx11FrameWithReceipt prepare = nullptr) {
    std::unique_lock lock(mutex);
    if (expected_context != nullptr && callbacks.context != expected_context) return false;
    callbacks = value;
    prepare_with_receipt = prepare;
    ++revision;
    return true;
  }
};

struct CallbackLease {
  Dx11Callbacks callbacks;
  PrepareDx11FrameWithReceipt prepare_with_receipt = nullptr;
  HMODULE prepare_module = nullptr, submitted_module = nullptr;

  ~CallbackLease() {
    if (submitted_module != nullptr) FreeLibrary(submitted_module);
    if (prepare_module != nullptr) FreeLibrary(prepare_module);
  }
};

static std::shared_mutex frontends_mutex;
static std::map<const IDXGISwapChain4*, CallbackRegistration*> frontends;

struct ApplicationBuffer {
  ComPtr<ID3D11Texture2D> texture;
};
struct SharedScene {
  ComPtr<ID3D11Texture2D> image11;
  ComPtr<ID3D12Resource> image12;
  // Only the two closed application scenes need a filtered presentation image.
  // Their last-reader fences protect both images across retries and reuse.
  ComPtr<ID3D12Resource> video_color;
  ComPtr<ID3D11Texture2D> video_color11;
  ComPtr<ID3D11ShaderResourceView> video_view;
  ComPtr<ID3D11RenderTargetView> target;
  uint64_t read_completed = 0;
  ComPtr<ID3D12Fence> reader;
  uint64_t reader_value = 0;

  HRESULT RetireReader(bool do_not_wait) {
    if (reader == nullptr) return S_OK;
    const auto completed = reader->GetCompletedValue();
    if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    if (completed < reader_value) {
      if (do_not_wait) return DXGI_ERROR_WAS_STILL_DRAWING;
      const auto result = reader->SetEventOnCompletion(reader_value, nullptr);
      if (FAILED(result)) return result;
    }
    reader.Reset();
    reader_value = 0;
    return S_OK;
  }
};
class CleanSceneLease final : public IUnknown {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) noexcept override {
    if (result == nullptr) return E_POINTER;
    *result = nullptr;
    if (iid != __uuidof(IUnknown)) return E_NOINTERFACE;
    *result = static_cast<IUnknown*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    const auto refs = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (refs == 0) delete this;
    return refs;
  }
  bool Idle() const noexcept {
    // Only the frontend and the texture's private data own this token.
    return refs_.load(std::memory_order_acquire) == 2;
  }

 private:
  std::atomic<ULONG> refs_{1};
};
struct BorrowableCleanScene {
  SharedScene scene;
  ComPtr<CleanSceneLease> lease;
};
struct BufferAllocation {
  ComPtr<IDXGISwapChain1> sdr_storage;
  std::vector<ApplicationBuffer> application_buffers;
  ComPtr<ID3D11Texture2D> raw_color;
  ComPtr<ID3D11Texture2D> sequence_color;
  ComPtr<ID3D11ShaderResourceView> raw_view;
  std::array<SharedScene, 2> scenes;
  bool expand_bgra = false;
};
struct UnpredicatedCopies {
  ID3D11DeviceContext* context;
  ComPtr<ID3D11Predicate> predicate;
  BOOL value = FALSE;

  explicit UnpredicatedCopies(ID3D11DeviceContext* context) : context(context) {
    context->GetPredication(&predicate, &value);
    if (predicate != nullptr) context->SetPredication(nullptr, FALSE);
  }
  ~UnpredicatedCopies() {
    if (predicate != nullptr) context->SetPredication(predicate.Get(), value);
  }
};
struct CopySlot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  uint64_t completed = 0;
};

#if defined(NR_NEXUS_DEV_CONTROL)
class BaseGpuTiming {
 public:
  enum Point : size_t { SceneBegin, SceneEnd, PackBegin, PackEnd, CompositeBegin, CompositeEnd, BaseBegin, BaseEnd, Count };

  bool Begin(ID3D11Device* device, ID3D11DeviceContext* context, uint64_t frontend,
             uint64_t generation, uint64_t attempt) noexcept {
    if (!xefg_stage_timing::Enabled()) return false;
    Cancel(context);
    if (pending_ && !Retire(context, attempt)) return false;
    if (attempt % 16 != 0) return false;
    if (disjoint_ == nullptr && !Allocate(device)) return false;
    frontend_ = frontend;
    generation_ = generation;
    attempt_ = attempt;
    scene_ready_ = 0;
    ready_ = 0;
    points_ = 0;
    recording_ = true;
    context->Begin(disjoint_.Get());
    Mark(context, SceneBegin);
    return true;
  }

  bool Matches(uint64_t generation, uint64_t attempt) const noexcept {
    return recording_ && generation_ == generation && attempt_ == attempt;
  }

  void Mark(ID3D11DeviceContext* context, Point point) noexcept {
    context->End(ticks_[point].Get());
    points_ |= 1u << point;
  }

  void SceneSubmitted(uint64_t ready) noexcept { scene_ready_ = ready; }

  void Close(ID3D11DeviceContext* context, uint64_t ready = 0) noexcept {
    context->End(disjoint_.Get());
    ready_ = (scene_ready_ != 0 && points_ == (1u << Count) - 1 ? ready : 0);
    recording_ = false;
    pending_ = true;
  }

  void Cancel(ID3D11DeviceContext* context) noexcept {
    if (recording_) Close(context);
  }

 private:
  bool Allocate(ID3D11Device* device) noexcept {
    const D3D11_QUERY_DESC timestamp{.Query = D3D11_QUERY_TIMESTAMP};
    for (auto& query : ticks_) {
      if (query == nullptr && FAILED(device->CreateQuery(&timestamp, &query))) return false;
    }
    const D3D11_QUERY_DESC disjoint{.Query = D3D11_QUERY_TIMESTAMP_DISJOINT};
    return SUCCEEDED(device->CreateQuery(&disjoint, &disjoint_));
  }

  bool Retire(ID3D11DeviceContext* context, uint64_t attempt) noexcept {
    if (attempt <= attempt_ || attempt - attempt_ < 4) return false;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT calibration{};
    constexpr auto flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
    auto status = context->GetData(disjoint_.Get(), &calibration, sizeof(calibration), flags);
    if (status == S_FALSE) return false;
    if (status == S_OK && !calibration.Disjoint && calibration.Frequency != 0 && ready_ != 0) {
      std::array<uint64_t, Count> values{};
      for (size_t i = 0; i < values.size(); ++i) {
        status = context->GetData(ticks_[i].Get(), &values[i], sizeof(values[i]), flags);
        if (status == S_FALSE) return false;
        if (status != S_OK) break;
      }
      if (status == S_OK && std::is_sorted(values.begin(), values.end())) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "Dx11BaseGpuStages", TraceLoggingLevel(5),
            TraceLoggingUInt64(frontend_, "Frontend"), TraceLoggingUInt64(generation_, "Generation"),
            TraceLoggingUInt64(attempt_, "Attempt"), TraceLoggingUInt64(ready_, "BaseReadyValue"),
            TraceLoggingUInt64(scene_ready_, "SceneReadyValue"),
            TraceLoggingUInt64(calibration.Frequency, "Frequency"),
            TraceLoggingUInt64(values[SceneBegin], "SceneBegin"), TraceLoggingUInt64(values[SceneEnd], "SceneEnd"),
            TraceLoggingUInt64(values[PackBegin], "PackBegin"), TraceLoggingUInt64(values[PackEnd], "PackEnd"),
            TraceLoggingUInt64(values[CompositeBegin], "CompositeBegin"), TraceLoggingUInt64(values[CompositeEnd], "CompositeEnd"),
            TraceLoggingUInt64(values[BaseBegin], "BaseBegin"), TraceLoggingUInt64(values[BaseEnd], "BaseEnd"));
      }
    }
    pending_ = false;
    return true;
  }

  ComPtr<ID3D11Query> disjoint_;
  std::array<ComPtr<ID3D11Query>, Count> ticks_;
  uint64_t frontend_ = 0, generation_ = 0, attempt_ = 0, scene_ready_ = 0, ready_ = 0;
  uint32_t points_ = 0;
  bool recording_ = false, pending_ = false;
};
#endif

class FrameLatencyBridge {
  std::shared_mutex mutex;
  std::shared_mutex source_mutex;
  HANDLE app_ready = nullptr;
  HANDLE sdk_ready = nullptr;
  PTP_WAIT wait = nullptr;
  LONG extra_capacity = 0, extra_consumed = 0, extra_published = 0;
  bool watching = false, presenting = false, accepted_base = false;
  bool resizing = false, resize_signal = false;
  bool sdk_signaled = false, deferred_sdk_signal = false;
  std::atomic_bool reacquire_source{false};

  void PublishReady() {
    // Coalesce pending readiness on the application semaphore. The SDK event
    // is touched only by the thread pool's ordinary wait and by CloseHandle.
    WaitForSingleObject(app_ready, 0);
    ReleaseSemaphore(app_ready, 1, nullptr);
  }

  void PublishBootstrap() {
    if (accepted_base || presenting || resizing || reacquire_source.load(std::memory_order_relaxed)
        || !sdk_signaled || extra_published != 0) return;
    // Stock DXGI's empty generation admits the accepted latency. XeFG supplies the first admission.
    const LONG count = extra_capacity - extra_consumed;
    if (count > 0 && ReleaseSemaphore(app_ready, count, nullptr)) {
      extra_published = count;
    }
  }

  void WithdrawBootstrap() {
    // The first admission comes from the SDK. While the extra admissions are
    // published, separate later signals so we can withdraw only the unused count.
    LONG withdrawn = 0;
    while (withdrawn < extra_published && WaitForSingleObject(app_ready, 0) == WAIT_OBJECT_0) {
      ++withdrawn;
    }
    extra_consumed += extra_published - withdrawn;
    extra_published = 0;
    if (std::exchange(deferred_sdk_signal, false)) {
      PublishReady();
    }
  }

  void ObserveSdkReady() {
    if (resizing) {
      resize_signal = true;
    } else if (extra_published != 0) {
      deferred_sdk_signal = true;
    } else {
      PublishReady();
      sdk_signaled = true;
      PublishBootstrap();
    }
  }

  static void CALLBACK OnReady(PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
    auto& bridge = *static_cast<FrameLatencyBridge*>(context);
    std::unique_lock lock(bridge.mutex);
    if (!bridge.watching) return;
    bridge.ObserveSdkReady();
    SetThreadpoolWait(bridge.wait, bridge.sdk_ready, nullptr);
  }

  // The caller holds source_mutex across the wait drain. The callback only takes mutex.
  void RefreshSource(IDXGISwapChain4* physical, std::unique_lock<std::shared_mutex>& lock) {
    const auto next = physical->GetFrameLatencyWaitableObject();
    if (next == nullptr) {
      // A committed resize can keep its previous live source until the SDK returns a handle again.
      reacquire_source.store(sdk_ready != nullptr, std::memory_order_relaxed);
      return;
    }
    if (sdk_ready != nullptr) {
      // Keep the live wait when the SDK returns a new handle to the same event.
      const auto compare = reinterpret_cast<decltype(&CompareObjectHandles)>(
          GetProcAddress(GetModuleHandleW(L"KernelBase.dll"), "CompareObjectHandles"));
      if (next == sdk_ready || (compare != nullptr && compare(sdk_ready, next))) {
        if (next != sdk_ready) {
          CloseHandle(next);
        }
        reacquire_source.store(false, std::memory_order_relaxed);
        return;
      }
      watching = false;
      SetThreadpoolWait(wait, nullptr, nullptr);
      lock.unlock();
      WaitForThreadpoolWaitCallbacks(wait, TRUE);
      lock.lock();
      CloseHandle(sdk_ready);
      // Discard only readiness from the retired SDK event.
      WaitForSingleObject(app_ready, 0);
      sdk_signaled = false;
      resize_signal = false;
    }
    sdk_ready = next;
    reacquire_source.store(false, std::memory_order_relaxed);
    watching = true;
    SetThreadpoolWait(wait, sdk_ready, nullptr);
  }

 public:
  ~FrameLatencyBridge() {
    if (wait != nullptr) {
      {
        std::unique_lock lock(mutex);
        watching = false;
        SetThreadpoolWait(wait, nullptr, nullptr);
      }
      WaitForThreadpoolWaitCallbacks(wait, TRUE);
      CloseThreadpoolWait(wait);
    }
    if (sdk_ready != nullptr) {
      CloseHandle(sdk_ready);
    }
    if (app_ready != nullptr) {
      CloseHandle(app_ready);
    }
  }

  HRESULT Initialize() {
    app_ready = CreateSemaphoreW(nullptr, 0, std::numeric_limits<LONG>::max(), nullptr);
    if (app_ready == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    wait = CreateThreadpoolWait(&OnReady, this, nullptr);
    if (wait == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
  }

  HANDLE Get(IDXGISwapChain4* physical) {
    std::unique_lock source_lock(source_mutex);
    std::unique_lock lock(mutex);
    HANDLE application_handle = nullptr;
    const auto process = GetCurrentProcess();
    if (!DuplicateHandle(process, app_ready, process, &application_handle, SYNCHRONIZE, FALSE, 0)) return nullptr;
    if (sdk_ready == nullptr || (!resizing && reacquire_source.load(std::memory_order_relaxed))) {
      RefreshSource(physical, lock);
      PublishBootstrap();
    }
    if (sdk_ready == nullptr) {
      CloseHandle(application_handle);
      return nullptr;
    }
    return application_handle;
  }

  void ReacquireIfNeeded(IDXGISwapChain4* physical) {
    if (!reacquire_source.load(std::memory_order_relaxed)) return;
    std::unique_lock source_lock(source_mutex);
    std::unique_lock lock(mutex);
    if (!resizing && reacquire_source.load(std::memory_order_relaxed)) {
      RefreshSource(physical, lock);
      PublishBootstrap();
    }
  }

  HRESULT SetMaximumLatency(IDXGISwapChain4* physical, UINT value) {
    std::unique_lock lock(mutex);
    const auto result = physical->SetMaximumFrameLatency(value);
    if (result != S_OK) return result;
    const LONG capacity = (value > 1 && value <= static_cast<UINT>(std::numeric_limits<LONG>::max())
                               ? static_cast<LONG>(value - 1) : 0);
    if (capacity != extra_capacity) {
      if (!accepted_base) {
        WithdrawBootstrap();
      }
      extra_capacity = capacity;
      PublishBootstrap();
    }
    return result;
  }

  void BeginResize() {
    std::unique_lock source_lock(source_mutex);
    std::unique_lock lock(mutex);
    resizing = true;
    WithdrawBootstrap();
  }

  void EndResize(IDXGISwapChain4* physical, bool committed) {
    std::unique_lock source_lock(source_mutex);
    std::unique_lock lock(mutex);
    if (!committed) {
      resizing = false;
      if (std::exchange(resize_signal, false)) {
        ObserveSdkReady();
      }
      PublishBootstrap();
      return;
    }
    extra_consumed = 0;
    accepted_base = false;
    UINT latency = 0;
    if (extra_capacity > 0 && (FAILED(physical->GetMaximumFrameLatency(&latency))
                              || latency != static_cast<UINT>(extra_capacity) + 1)) {
      extra_capacity = 0;
    }
    if (sdk_ready != nullptr) {
      RefreshSource(physical, lock);
    }
    const bool pending = WaitForSingleObject(app_ready, 0) == WAIT_OBJECT_0;
    sdk_signaled = std::exchange(resize_signal, false) || pending;
    if (sdk_signaled) {
      ReleaseSemaphore(app_ready, 1, nullptr);
    }
    resizing = false;
    PublishBootstrap();
  }

  void BeforePresent() {
    std::unique_lock lock(mutex);
    presenting = true;
    if (!accepted_base) {
      WithdrawBootstrap();
    }
  }

  void AfterPresent(HRESULT result) {
    std::unique_lock lock(mutex);
    presenting = false;
    if (result == S_OK) {
      accepted_base = true;
    } else {
      // Only the withdrawn, unspent portion remains available after rejection.
      PublishBootstrap();
    }
  }
};

class Frontend final : public IDXGISwapChain4 {
  std::shared_mutex frame_mutex;
  std::condition_variable_any frame_condition;
  friend struct AcceptedOutputContentionTest;
  bool frame_active = false, resizing = false;
  CallbackRegistration registration;
  std::atomic_ulong references{1};
  bool registered = false;
  ComPtr<ID3D11Device5> device11;
  ComPtr<ID3D11DeviceContext4> context11;
  ComPtr<ID3D12Device> device12;
  ComPtr<ID3D12CommandQueue> queue12;
  ComPtr<VideoOutputDx12> video;
  ComPtr<ID3D11Fence> ready11, completed11;
  ComPtr<ID3D12Fence> ready12, completed12;
  ComPtr<ID3DDeviceContextState> own_context;
  ComPtr<ID3D11VertexShader> vertex_shader;
  ComPtr<ID3D11PixelShader> pixel_shader;
  ComPtr<ID3D11SamplerState> sampler;
  ComPtr<ID3D11RasterizerState> rasterizer;
  ComPtr<ID3D11Texture2D> raw_color;
  ComPtr<ID3D11Texture2D> sequence_color;
  ComPtr<ID3D11ShaderResourceView> raw_view;
  ComPtr<IDXGISwapChain1> sdr_storage;
  std::vector<ApplicationBuffer> application_buffers;
  std::array<SharedScene, 2> scenes;
  SharedScene pre_effects;
  SharedScene video_bgra, video_return;
  VideoHostRecording host_video;
  SharedScene host_gui_scene, host_gui_layer;
  std::array<BorrowableCleanScene, 3> host_clean_pool;
  SharedScene* host_clean_capture = nullptr;
  SharedScene* unfenced_host_clean = nullptr;
  bool vfg_clean_borrow = false, host_clean_allocation_failed = false;
  ComPtr<ID3D11Texture2D> host_gui_input;
  ComPtr<ID3D11ShaderResourceView> host_gui_input_view;
  bool host_gui_needs_clean_scene = true;
  bool host_gui_reads_end_in_prepare = false;
  uint64_t host_gui_draw_attempt = 0;
  uint64_t host_gui_attempt = 0;
  uint64_t host_gui_ready_value = 0;
  uint64_t pre_effects_attempt = 0, pre_effects_value = 0;
  bool pre_effects_reader_unfenced = false;
  DXGI_COLOR_SPACE_TYPE pre_effects_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  std::array<CopySlot, 8> copy_slots;
  uint32_t previous_scene = 0;
  uint64_t generation = 1, application_sequence = 0, application_attempt = 1;
  uint64_t ready_value = 0, completed_value = 0;
  bool pending = false, expand_bgra = false;
  bool nvidia_vfg_output = false, nvidia_vfg_retry = false;
  const PrepareDx11FrameWithReceipt vfg_prepare_metadata;
  bool begin_resize_failed = false, end_resize_pending = false;
  bool preserve_native_output_pending = false;
  bool superseded = false, pending_gui_read = false, pending_scene_read = false;
  UINT pending_buffer_index = 0;
  UINT pending_sync = 0, pending_flags = 0;
  DXGI_PRESENT_PARAMETERS pending_parameters{};
  std::vector<RECT> pending_dirty;
  RECT pending_scroll{};
  POINT pending_scroll_offset{};
  Dx11SourceFrame pending_source;
  WindowReceiptDx12 pending_receipt;
  uint64_t pending_callback_revision = 0;
  CopySlot* unfenced_copy = nullptr;
  SharedScene* unfenced_scene = nullptr;
  SharedScene* unfenced_reader_scene = nullptr;
  ComPtr<ID3D12Resource> unfenced_destination;
  bool unfenced_gui = false, unfenced_pre_effects = false;
  DXGI_SWAP_CHAIN_DESC1 description{};
  DXGI_SWAP_CHAIN_DESC1 physical_description{};
  DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen{};
  std::optional<bool> changing_to_fullscreen;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  bool default_video_color_space = false;
  HWND window_handle = nullptr;
  WindowFunctionsDx12 window_functions;
  void* window_owner = nullptr;
  ComPtr<IDXGISwapChain4> physical;
  ComPtr<IDXGISwapChain2> application_latency_chain;
  XeFGHandoffDx12 xefg_handoff;
  XeFGSelectBaseWithFlagsDx12 select_base_with_flags = nullptr;
  XeFGPrepareWithIdentityDx11 prepare_with_identity = nullptr;
  standalone_xefg_output::ResizeBuffersRouteDx12 resize_route;
  standalone_xefg_output::BeginWindowChangeDx11 begin_window_change_dx11 = nullptr;
  standalone_xefg_output::BeginWindowChangeDx11 begin_explicit_resize_dx11 = nullptr;
  standalone_xefg_output::OutputChangeRouteDx12 output_change;
  XeFGDx11CopyOrderControl copy_order;
  std::optional<FrameLatencyBridge> frame_latency_bridge;
  VisibleDisplayCadence display_cadence;
#if defined(NR_NEXUS_DEV_CONTROL)
  BaseGpuTiming base_gpu_timing;
#endif

 public:
  HRESULT initialization = E_FAIL;
  WindowResult creation_failure = WindowResult::FAILED;
  Frontend(const CreateFrontendDx11& information, const WindowFunctionsDx12& functions,
           PrepareDx11FrameWithReceipt prepare_with_receipt, bool require_nvidia_vfg, bool metadata_prepare = false)
      : window_functions(functions), vfg_prepare_metadata(metadata_prepare ? prepare_with_receipt : nullptr) {
    registration.Replace(information.callbacks, nullptr, prepare_with_receipt);
    description = *information.window.description;
    fullscreen = (information.window.fullscreen != nullptr ? *information.window.fullscreen : DXGI_SWAP_CHAIN_FULLSCREEN_DESC{.Windowed = TRUE});
    if (information.abi_version == VIDEO_FRONTEND_ABI_VERSION) video = information.video;
    color_space = information.window.color_space;
    default_video_color_space = video != nullptr && color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    if ((require_nvidia_vfg || video != nullptr) && description.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
        && color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) {
      color_space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    }
    window_handle = information.window.window;
    device12 = information.bridge_device;
    queue12 = information.window.queue;
    if (FAILED(initialization = information.application_device->QueryInterface(IID_PPV_ARGS(&device11)))) return;
    ComPtr<ID3D11DeviceContext> immediate;
    if (information.application_context != nullptr) {
      immediate = information.application_context;
    } else {
      information.application_device->GetImmediateContext(&immediate);
    }
    if (immediate == nullptr || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      initialization = E_INVALIDARG;
      return;
    }
    if (FAILED(initialization = immediate.As(&context11))) return;
    ComPtr<ID3D11Device> context_device;
    immediate->GetDevice(&context_device);
    ComPtr<ID3D12Device> queue_device;
    ComPtr<IUnknown> context_identity, device11_identity, queue_identity, device12_identity;
    if (context_device == nullptr || FAILED(context_device.As(&context_identity)) || FAILED(device11.As(&device11_identity))
        || queue12 == nullptr || queue12->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || FAILED(queue12->GetDevice(IID_PPV_ARGS(&queue_device))) || FAILED(queue_device.As(&queue_identity))
        || FAILED(device12.As(&device12_identity)) || context_identity != device11_identity || queue_identity != device12_identity) {
      initialization = E_INVALIDARG;
      return;
    }
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapter_description{};
    if (FAILED(initialization = device11.As(&dxgi)) || FAILED(initialization = dxgi->GetAdapter(&adapter))
        || FAILED(initialization = adapter->GetDesc(&adapter_description))) return;
    const auto bridge_adapter = device12->GetAdapterLuid();
    if (adapter_description.AdapterLuid.HighPart != bridge_adapter.HighPart
        || adapter_description.AdapterLuid.LowPart != bridge_adapter.LowPart) {
      initialization = E_INVALIDARG;
      return;
    }
    for (auto [fence12, fence11] : {std::pair{std::addressof(ready12), std::addressof(ready11)}, std::pair{std::addressof(completed12), std::addressof(completed11)}}) {
      if (FAILED(initialization = device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence12->GetAddressOf())))) return;
      HANDLE handle = nullptr;
      if (FAILED(initialization = device12->CreateSharedHandle(fence12->Get(), nullptr, GENERIC_ALL, nullptr, &handle))) return;
      initialization = device11->OpenSharedFence(handle, IID_PPV_ARGS(fence11->GetAddressOf()));
      CloseHandle(handle);
      if (FAILED(initialization)) return;
    }
    for (auto& slot : copy_slots) {
      if (FAILED(initialization = device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(initialization = device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                                                                 IID_PPV_ARGS(&slot.commands)))
          || FAILED(initialization = slot.commands->Close())) return;
    }
    const auto feature_level = device11->GetFeatureLevel();
    D3D_FEATURE_LEVEL selected_level{};
    if (FAILED(initialization = device11->CreateDeviceContextState(0, &feature_level, 1, D3D11_SDK_VERSION,
                                                                   __uuidof(ID3D11Device), &selected_level, &own_context))) return;
    constexpr char shader[] =
        "Texture2D<float4> Color:register(t0);SamplerState ClampSampler:register(s0);"
        "struct Vertex{float4 position:SV_Position;float2 uv:TEXCOORD0;};"
        "Vertex vs_main(uint id:SV_VertexID){Vertex value;value.uv=float2((id<<1)&2,id&2);"
        "value.position=float4(value.uv*float2(2,-2)+float2(-1,1),0,1);return value;}"
        "float4 ps_main(Vertex value):SV_Target{return Color.SampleLevel(ClampSampler,value.uv,0);}";
    ComPtr<ID3DBlob> vertex, pixel, errors;
    if (FAILED(initialization = D3DCompile(shader, sizeof(shader), nullptr, nullptr, nullptr, "vs_main", "vs_5_0",
                                           D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vertex, &errors))
        || FAILED(initialization = D3DCompile(shader, sizeof(shader), nullptr, nullptr, nullptr, "ps_main", "ps_5_0",
                                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pixel, &errors))
        || FAILED(initialization = device11->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vertex_shader))
        || FAILED(initialization = device11->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &pixel_shader))) return;
    const D3D11_SAMPLER_DESC sampling{.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
                                      .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                                      .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
                                      .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                                      .MaxLOD = D3D11_FLOAT32_MAX};
    const D3D11_RASTERIZER_DESC rasterization{.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE, .ScissorEnable = TRUE};
    if (FAILED(initialization = device11->CreateSamplerState(&sampling, &sampler))
        || FAILED(initialization = device11->CreateRasterizerState(&rasterization, &rasterizer))) return;
    if (!ResolveExtent(&description)) {
      initialization = DXGI_ERROR_INVALID_CALL;
      return;
    }
    physical_description = description;
    if (!ResolveOutputExtent(&physical_description)) {
      initialization = DXGI_ERROR_INVALID_CALL;
      return;
    }
    // The application writes its own D3D11 textures; the DX12 chain only presents the finished color.
    physical_description.BufferUsage &= ~DXGI_USAGE_UNORDERED_ACCESS;
    physical_description.SampleDesc = {1, 0};
    physical_description.BufferCount = std::max(2u, description.BufferCount);
    physical_description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    physical_description.Flags &= ~DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE;
    switch (description.Format) {
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: physical_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM; break;
      default:                              break;
    }
    BufferAllocation initial_buffers;
    initialization = AllocateBuffers(description, physical_description, false, &initial_buffers);
    if (FAILED(initialization)) return;
    AdoptBuffers(std::move(initial_buffers), false);
    auto creation = information.window;
    creation.description = &physical_description;
    creation.color_space = color_space;
    const auto created = window_functions.create(&creation, &window_owner, &physical);
    if (created != WindowResult::READY) {
      if (require_nvidia_vfg || created == WindowResult::EXTERNAL_PENDING) {
        creation_failure = created;
      }
      initialization = E_FAIL;
      return;
    }
    if (require_nvidia_vfg) {
      uint32_t version = 0;
      UINT size = sizeof(version);
      HWND physical_window = nullptr;
      if (window_owner == nullptr || physical == nullptr || FAILED(physical->GetHwnd(&physical_window))
          || physical_window != window_handle
          || FAILED(physical->GetPrivateData(NVIDIA_VFG_PHYSICAL_OUTPUT, &size, &version))
          || size != sizeof(version) || version != NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION) {
        initialization = E_NOINTERFACE;
        return;
      }
      nvidia_vfg_output = true;
      size = sizeof(version);
      vfg_clean_borrow = metadata_prepare
          && SUCCEEDED(physical->GetPrivateData(NVIDIA_VFG_DX11_CLEAN_BORROW, &size, &version))
          && size == sizeof(version) && version == NVIDIA_VFG_DX11_CLEAN_BORROW_VERSION;
      BOOL exclusive = FALSE;
      if (physical->GetFullscreenState(&exclusive, nullptr) == S_OK) {
        fullscreen.Windowed = !exclusive;
      }
    } else if (window_functions.prepare != &NexusTemporalPrepareWindowDx12) {
      uint32_t version = 0;
      UINT size = sizeof(version);
      host_gui_needs_clean_scene = FAILED(physical->GetPrivateData(HOST_GUI_COMPLETE_BASE_DXGI, &size, &version))
                                  || size != sizeof(version) || version != HOST_GUI_COMPLETE_BASE_DXGI_VERSION;
      size = sizeof(version);
      host_gui_reads_end_in_prepare = SUCCEEDED(physical->GetPrivateData(HOST_GUI_READS_END_IN_PREPARE_DXGI, &size, &version))
                                     && size == sizeof(version) && version == HOST_GUI_READS_END_IN_PREPARE_DXGI_VERSION;
    }
    if (!require_nvidia_vfg) {
      application_latency_chain = TakeXeFGApplicationLatencyChain(physical.Get());
      const auto read_route = [&](REFGUID name, auto* route) {
        UINT size = sizeof(*route);
        if (FAILED(physical->GetPrivateData(name, &size, route)) || size != sizeof(*route)) {
          *route = {};
        }
      };
      read_route(XEFG_SELECT_BASE_DXGI, &xefg_handoff);
      if (xefg_handoff.select_base != nullptr) {
        read_route(XEFG_SELECT_BASE_WITH_FLAGS_DXGI, &select_base_with_flags);
        read_route(XEFG_PREPARE_WITH_IDENTITY_DX11, &prepare_with_identity);
        read_route(standalone_xefg_output::RESIZE_BUFFERS_ROUTE_DXGI, &resize_route);
        read_route(standalone_xefg_output::OUTPUT_CHANGE_ROUTE_DXGI, &output_change);
        read_route(standalone_xefg_output::BEGIN_WINDOW_CHANGE_DX11_DXGI, &begin_window_change_dx11);
        read_route(standalone_xefg_output::BEGIN_EXPLICIT_RESIZE_DX11_DXGI, &begin_explicit_resize_dx11);
        if ((resize_route.begin == nullptr) != (resize_route.resize == nullptr)) {
          resize_route = {};
        }
        if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0
            && application_latency_chain == nullptr) {
          initialization = DXGI_ERROR_UNSUPPORTED;
          return;
        }
      }
      copy_order = TakeXeFGDx11CopyOrderControl(physical.Get());
      if (application_latency_chain == nullptr && (description.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0) {
        // Standalone XeFG records its fixed proxy buffer count when it creates the physical owner.
        UINT fixed_count = 0, size = sizeof(fixed_count);
        if (SUCCEEDED(physical->GetPrivateData(FIXED_BUFFER_COUNT_DXGI, &size, &fixed_count))
            && size == sizeof(fixed_count) && fixed_count != 0) {
          frame_latency_bridge.emplace();
          if (FAILED(initialization = frame_latency_bridge->Initialize())) return;
        }
      }
    }
    initialization = S_OK;
    try {
      std::unique_lock lock(frontends_mutex);
      frontends.emplace(this, &registration);
      registered = true;
    } catch (const std::bad_alloc&) {
      initialization = E_OUTOFMEMORY;
    }
  }

  bool AcceptedOutput(HWND window, uint64_t application_generation, bool attached, double* fps) {
    // The publication itself owns the exact window/generation and freshness.
    // Polling and resize invalidate it; reading it never takes the frame lock.
    if (fps != nullptr) {
      const auto rate = display_cadence.ReadAccepted(window, application_generation);
      if (!rate) return false;
      *fps = *rate;
      return true;
    }
    std::shared_lock lock(frame_mutex);
    if (physical == nullptr || window != window_handle || application_generation == 0
        || resizing || application_generation != generation) return false;
    display_cadence.BindAccepted(physical.Get(), window, application_generation, attached);
    return true;
  }

  double ReadDisplayedRate(HWND window, uint64_t application_generation, int64_t* sample_age_ns = nullptr) {
    std::shared_lock lock(frame_mutex);
    if (window != window_handle || physical == nullptr || resizing || application_generation != generation) return 0.;
    return display_cadence.Renew(physical.Get(), window, application_generation, sample_age_ns);
  }

  output_framerate::DisplayIntervals ReadDisplayIntervals(HWND window, uint64_t application_generation) {
    return display_cadence.RenewIntervals(window, application_generation).value_or(output_framerate::DisplayIntervals{});
  }

  void ClearAcceptedOutput() { display_cadence.ClearAccepted(); }

  void ConfigureCallbacks(const Dx11Callbacks& information) {
    registration.Replace(information);
  }

  ffx_pacing::Result ApplyFfxPacing(uint64_t application_generation, const ffx_pacing::Settings& settings,
                                    ffx_pacing::Receipt* receipt) {
    std::shared_lock lock(frame_mutex);
    if (resizing || application_generation != generation) return ffx_pacing::Result::UNAVAILABLE;
    return fg_dx12::ApplyOwnedPacing(window_functions, window_owner, application_generation, settings, receipt);
  }

  HRESULT SealReads() {
    if (!pre_effects_reader_unfenced && !unfenced_pre_effects && unfenced_copy == nullptr
        && unfenced_reader_scene == nullptr && !unfenced_gui) return S_OK;
    if (completed12->GetCompletedValue() == UINT64_MAX) return device12->GetDeviceRemovedReason();
    const auto next = completed_value + 1;
    const auto result = queue12->Signal(completed12.Get(), next);
    if (FAILED(result)) return result;
    completed_value = next;
    if (pre_effects_reader_unfenced || unfenced_pre_effects) {
      pre_effects_reader_unfenced = false;
      unfenced_pre_effects = false;
      pre_effects.read_completed = next;
    }
    if (unfenced_copy != nullptr) {
      unfenced_copy->completed = next;
      unfenced_scene->read_completed = next;
      unfenced_copy = nullptr;
      unfenced_scene = nullptr;
    }
    if (unfenced_reader_scene != nullptr) {
      unfenced_reader_scene->read_completed = next;
      unfenced_reader_scene = nullptr;
    }
    if (unfenced_gui) {
      if (unfenced_host_clean != nullptr) {
        unfenced_host_clean->read_completed = next;
        unfenced_host_clean = nullptr;
      } else if (host_gui_needs_clean_scene) {
        host_gui_scene.read_completed = next;
      }
      host_gui_layer.read_completed = next;
      unfenced_gui = false;
    }
    return S_OK;
  }

  void RememberManagedReader() {
    const auto& receipt = pending_receipt;
    if (receipt.first_read_fence == nullptr || receipt.first_read_value == 0) return;
    if (pending_scene_read) {
      auto& scene = scenes[1u - previous_scene];
      scene.reader = receipt.first_read_fence;
      scene.reader_value = receipt.first_read_value;
    }
    if (pending_gui_read) {
      if (host_gui_needs_clean_scene) {
        host_gui_scene.reader = receipt.first_read_fence;
        host_gui_scene.reader_value = receipt.first_read_value;
      }
      host_gui_layer.reader = receipt.first_read_fence;
      host_gui_layer.reader_value = receipt.first_read_value;
    }
  }

  HRESULT WaitForCopies() {
    if (copy_order.before_drain != nullptr) copy_order.before_drain(copy_order.context);
    if (context11 != nullptr) context11->Flush();
    if (completed12 == nullptr || completed12->GetCompletedValue() == UINT64_MAX) return S_OK;
    if (const auto result = SealReads(); FAILED(result)) return result;
    if (completed12->GetCompletedValue() < completed_value) {
      if (const auto result = completed12->SetEventOnCompletion(completed_value, nullptr); FAILED(result)) return result;
    }
    for (auto* scene : {&scenes[0], &scenes[1], &host_gui_scene, &host_gui_layer}) {
      if (const auto result = scene->RetireReader(false); FAILED(result)) return result;
    }
    return S_OK;
  }

  void AdoptBuffers(BufferAllocation&& next, bool retain_shared_scenes) {
    application_buffers = std::move(next.application_buffers);
    sdr_storage = std::move(next.sdr_storage);
    raw_color = std::move(next.raw_color);
    video_bgra = {};
    video_return = {};
    sequence_color = std::move(next.sequence_color);
    raw_view = std::move(next.raw_view);
    expand_bgra = next.expand_bgra;
    if (!retain_shared_scenes) {
      scenes = std::move(next.scenes);
      pre_effects = {};
      host_gui_scene = {};
      host_gui_layer = {};
      host_clean_pool = {};
      host_clean_allocation_failed = false;
      host_gui_input_view.Reset();
      host_gui_input.Reset();
    }
    previous_scene = 0;
    ClearApplicationAttempt();
  }

  void ClearApplicationAttempt() {
#if defined(NR_NEXUS_DEV_CONTROL)
    base_gpu_timing.Cancel(context11.Get());
#endif
    if (pending) ++application_attempt;
    host_video = {};
    host_gui_draw_attempt = 0;
    host_gui_attempt = 0;
    host_gui_ready_value = 0;
    host_clean_capture = nullptr;
    pre_effects_attempt = 0;
    pre_effects_value = 0;
    pending_source = {};
    pending_receipt = {};
    pending_callback_revision = 0;
    pending = false;
    nvidia_vfg_retry = false;
    pending_gui_read = false;
    pending_scene_read = false;
    superseded = false;
  }

  HRESULT BeginWindowChange(bool preserve_native_output = false,
                            standalone_xefg_output::BeginWindowChangeDx11 begin = nullptr) {
    const auto result = WaitForCopies();
    if (FAILED(result)) return result;
    if (const auto removed = device12->GetDeviceRemovedReason(); FAILED(removed)) return removed;
    if (video != nullptr) video->RetireBuffers();
    unfenced_destination.Reset();
    // An inline WM_SIZE can resize buffers inside SetFullscreenState.
    // That outer call already suspended the owner and will resume it once.
    if (changing_to_fullscreen.has_value()) return S_OK;
    HRESULT backend_begin = S_OK;
    if (begin == nullptr) {
      begin = (preserve_native_output && resize_route.begin != nullptr ? resize_route.begin : begin_window_change_dx11);
    }
    if (begin != nullptr) {
      backend_begin = begin(window_owner);
    } else {
      window_functions.begin_resize(window_owner);
    }
    if (backend_begin == DXGI_ERROR_WAS_STILL_DRAWING) return backend_begin;
    preserve_native_output_pending = preserve_native_output;
    WindowStatusDx12 status{};
    window_functions.query(window_owner, &status);
    begin_resize_failed = FAILED(backend_begin) || FAILED(static_cast<HRESULT>(status.sdk_return_code));
    end_resize_pending = true;
    if (FAILED(backend_begin)) return backend_begin;
    return begin_resize_failed ? E_FAIL : backend_begin;
  }

  HRESULT RecoverWindow() {
    if (changing_to_fullscreen.has_value()) return S_OK;
    if (begin_resize_failed) {
      const auto result = BeginWindowChange(preserve_native_output_pending);
      if (FAILED(result)) return result;
    }
    if (end_resize_pending) {
      const auto result = window_functions.end_resize(window_owner, color_space);
      if (result == WindowResult::WARMING) return S_OK;
      if (result != WindowResult::READY) {
        const auto removed = device12->GetDeviceRemovedReason();
        return FAILED(removed) ? removed : E_FAIL;
      }
      end_resize_pending = false;
    }
    return S_OK;
  }

  HRESULT CreateSharedColor(const DXGI_SWAP_CHAIN_DESC1& source, DXGI_FORMAT format, UINT extra_bind,
                            ComPtr<ID3D11Texture2D>& color11, ComPtr<ID3D12Resource>& color12) {
    const D3D11_TEXTURE2D_DESC scene_description{
        .Width = source.Width, .Height = source.Height, .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | extra_bind,
        .MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED};
    ComPtr<ID3D11Texture2D> texture;
    auto result = device11->CreateTexture2D(&scene_description, nullptr, &texture);
    if (FAILED(result)) return result;
    ComPtr<IDXGIResource1> resource;
    result = texture.As(&resource);
    if (FAILED(result)) return result;
    HANDLE handle = nullptr;
    result = resource->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle);
    if (FAILED(result)) return result;
    ComPtr<ID3D12Resource> image;
    result = device12->OpenSharedHandle(handle, IID_PPV_ARGS(&image));
    CloseHandle(handle);
    if (FAILED(result)) return result;
    if (extra_bind & D3D11_BIND_UNORDERED_ACCESS) {
      constexpr auto required = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      if ((image->GetDesc().Flags & required) != required) return DXGI_ERROR_UNSUPPORTED;
    }
    color11 = std::move(texture);
    color12 = std::move(image);
    return S_OK;
  }

  HRESULT InitializeSharedScene(const DXGI_SWAP_CHAIN_DESC1& source, DXGI_FORMAT format, SharedScene* scene) {
    SharedScene initialized;
    auto result = CreateSharedColor(source, format, 0, initialized.image11, initialized.image12);
    if (FAILED(result)) return result;
    result = device11->CreateRenderTargetView(initialized.image11.Get(), nullptr, &initialized.target);
    if (SUCCEEDED(result)) {
      *scene = std::move(initialized);
    }
    return result;
  }

  void CopyApplicationColor(ID3D11Texture2D* output, ID3D11Texture2D* application_color) {
    if (description.SampleDesc.Count > 1) {
      context11->ResolveSubresource(output, 0, application_color, 0, description.Format);
    } else {
      context11->CopyResource(output, application_color);
    }
  }

  void CopyUnpredicated(ID3D11Texture2D* destination, ID3D11Texture2D* source) {
    const UnpredicatedCopies copies(context11.Get());
    context11->CopyResource(destination, source);
  }

  void DrawColor(const SharedScene& scene, ID3D11ShaderResourceView* input, uint32_t count, const RECT* dirty_rects) {
    // Sample code values directly. The destination RTV determines the
    // channel layout and quantization.
    const UnpredicatedCopies copies(context11.Get());
    ComPtr<ID3DDeviceContextState> application_state;
    context11->SwapDeviceContextState(own_context.Get(), &application_state);
    ID3D11RenderTargetView* target[]{scene.target.Get()};
    ID3D11ShaderResourceView* source[]{input};
    ID3D11SamplerState* samplers[]{sampler.Get()};
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(description.Width), static_cast<float>(description.Height), 0, 1};
    context11->OMSetRenderTargets(1, target, nullptr);
    context11->OMSetBlendState(nullptr, nullptr, ~0u);
    context11->SetPredication(nullptr, FALSE);
    context11->IASetInputLayout(nullptr);
    context11->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context11->VSSetShader(vertex_shader.Get(), nullptr, 0);
    context11->PSSetShader(pixel_shader.Get(), nullptr, 0);
    context11->PSSetShaderResources(0, 1, source);
    context11->PSSetSamplers(0, 1, samplers);
    context11->RSSetState(rasterizer.Get());
    context11->RSSetViewports(1, &viewport);
    if (count != 0) {
      for (uint32_t index = 0; index < count; ++index) {
        context11->RSSetScissorRects(1, &dirty_rects[index]);
        context11->Draw(3, 0);
      }
    } else {
      const D3D11_RECT rectangle{0, 0, static_cast<LONG>(description.Width), static_cast<LONG>(description.Height)};
      context11->RSSetScissorRects(1, &rectangle);
      context11->Draw(3, 0);
    }
    ID3D11ShaderResourceView* no_source = nullptr;
    context11->PSSetShaderResources(0, 1, &no_source);
    context11->OMSetRenderTargets(0, nullptr, nullptr);
    context11->SwapDeviceContextState(application_state.Get(), nullptr);
  }

  HRESULT CreateSdrBuffer(const D3D11_TEXTURE2D_DESC& buffer_description, BufferAllocation* next, ApplicationBuffer* buffer) {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> composition_factory;
    HRESULT result = S_OK;
    if (FAILED(result = device11.As(&dxgi)) || FAILED(result = dxgi->GetAdapter(&adapter))
        || FAILED(result = adapter->GetParent(IID_PPV_ARGS(&composition_factory)))) return result;
    // ReShade wraps the live Composition slot as well. Use the system
    // implementation so this private allocation has no host runtime.
    using CreateComposition = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*, IDXGISwapChain1**);
    const auto create = reinterpret_cast<CreateComposition>(temporal_dxgi::NativeFactoryMethod(composition_factory.Get(), 24, true));
    if (create == nullptr) return E_NOINTERFACE;
    const DXGI_SWAP_CHAIN_DESC1 storage_description{
        .Width = buffer_description.Width,
        .Height = buffer_description.Height,
        .Format = buffer_description.Format,
        .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT
                       | ((buffer_description.BindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0 ? DXGI_USAGE_UNORDERED_ACCESS : 0u),
        .BufferCount = 2,
        .Scaling = DXGI_SCALING_STRETCH,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
        .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
    // A true DXGI backbuffer supports both the app's default UNORM RTV and
    // ReShade's explicit sRGB view. Never attach or present this chain.
    result = create(composition_factory.Get(), device11.Get(), &storage_description, nullptr, &next->sdr_storage);
    if (FAILED(result)) return result;
    result = next->sdr_storage->GetBuffer(0, IID_PPV_ARGS(&buffer->texture));
    if (FAILED(result)) return result;
    D3D11_TEXTURE2D_DESC actual{};
    buffer->texture->GetDesc(&actual);
    return ((actual.BindFlags & buffer_description.BindFlags) == buffer_description.BindFlags ? S_OK : E_FAIL);
  }

  bool ResolveExtent(DXGI_SWAP_CHAIN_DESC1* requested) const {
    if (requested->Width == 0 || requested->Height == 0) {
      RECT area{};
      if (!GetClientRect(window_handle, &area)) return false;
      if (requested->Width == 0) requested->Width = area.right;
      if (requested->Height == 0) requested->Height = area.bottom;
    }
    return requested->Width != 0 && requested->Height != 0;
  }

  bool ResolveOutputExtent(DXGI_SWAP_CHAIN_DESC1* output) const {
    if (video == nullptr) return true;
    const auto size = video->Destination(window_handle, {output->Width, output->Height},
                                         !changing_to_fullscreen.value_or(!fullscreen.Windowed));
    if (size.width == 0 || size.height == 0) return false;
    output->Width = size.width;
    output->Height = size.height;
    return true;
  }

  HRESULT AllocateBuffers(const DXGI_SWAP_CHAIN_DESC1& requested, const DXGI_SWAP_CHAIN_DESC1& output,
                          bool retain_shared_scenes, BufferAllocation* next) {
    const bool preserve_sequence = requested.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
                                  || requested.SwapEffect == DXGI_SWAP_EFFECT_SEQUENTIAL;
    next->expand_bgra = requested.Format == DXGI_FORMAT_B8G8R8A8_UNORM
                       || requested.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const D3D11_TEXTURE2D_DESC application_description{
        .Width = requested.Width,
        .Height = requested.Height,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = requested.Format,
        .SampleDesc = requested.SampleDesc,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE
                     | ((requested.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS) != 0 ? D3D11_BIND_UNORDERED_ACCESS : 0u),
        .MiscFlags = ((requested.Flags & DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE) != 0 ? D3D11_RESOURCE_MISC_GDI_COMPATIBLE : 0u)};
    try {
      next->application_buffers.resize(preserve_sequence ? std::max(1u, requested.BufferCount) : 1u);
    } catch (const std::bad_alloc&) {
      return E_OUTOFMEMORY;
    }
    for (size_t index = 0; index < next->application_buffers.size(); ++index) {
      auto buffer_description = application_description;
      auto& buffer = next->application_buffers[index];
      if (index != 0) {
        buffer_description.BindFlags &= ~(D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS);
        buffer_description.MiscFlags = 0;
      }
      const bool native_sdr_buffer = index == 0 && !requested.Stereo && buffer_description.MiscFlags == 0
                                     && buffer_description.SampleDesc.Count == 1 && buffer_description.SampleDesc.Quality == 0
                                     && (buffer_description.Format == DXGI_FORMAT_R8G8B8A8_UNORM
                                         || buffer_description.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
      const auto result = (native_sdr_buffer ? CreateSdrBuffer(buffer_description, next, &buffer)
                                            : device11->CreateTexture2D(&buffer_description, nullptr, &buffer.texture));
      if (FAILED(result)) return result;
    }
    // A typed sRGB MSAA source must resolve into its own format before the
    // encoded values can be copied into the UNORM bridge texture.
    const bool resolve_srgb = requested.SampleDesc.Count > 1 && requested.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    if (next->expand_bgra || next->application_buffers.size() > 1 || resolve_srgb) {
      auto raw_description = application_description;
      raw_description.SampleDesc = {1, 0};
      raw_description.MiscFlags = 0;
      raw_description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (next->expand_bgra) {
        raw_description.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
        if (video != nullptr) raw_description.BindFlags |= D3D11_BIND_RENDER_TARGET;
      }
      auto result = device11->CreateTexture2D(&raw_description, nullptr, &next->raw_color);
      if (FAILED(result)) return result;
      if (next->expand_bgra) {
        const D3D11_SHADER_RESOURCE_VIEW_DESC view{
            .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1}};
        result = device11->CreateShaderResourceView(next->raw_color.Get(), &view, &next->raw_view);
        if (FAILED(result)) return result;
      }
    }
    if (next->application_buffers.size() > 1 && requested.SampleDesc.Count > 1) {
      auto snapshot = application_description;
      snapshot.BindFlags = 0;
      snapshot.MiscFlags = 0;
      const auto result = device11->CreateTexture2D(&snapshot, nullptr, &next->sequence_color);
      if (FAILED(result)) return result;
    }
    if (!retain_shared_scenes) {
      for (auto& scene : next->scenes) {
        auto result = InitializeSharedScene(requested, output.Format, &scene);
        if (FAILED(result)) return result;
        if (video != nullptr) {
          // A slot can carry the D3D12 edit and, after ReShade, the closed
          // D3D11 image. Keep the raw scene untouched for later dirty updates.
          const bool same_size = requested.Width == output.Width && requested.Height == output.Height;
          if (!same_size || next->expand_bgra || requested.SampleDesc.Count != 1
              || FAILED(CreateSharedColor(output, output.Format, D3D11_BIND_UNORDERED_ACCESS,
                                          scene.video_color11, scene.video_color))) {
            result = AllocateVideoColor(device12.Get(), {output.Width, output.Height}, output.Format, &scene.video_color);
            if (FAILED(result)) return result;
          }
        }
        const float black[]{0.f, 0.f, 0.f, 1.f};
        context11->ClearRenderTargetView(scene.target.Get(), black);
      }
    }
    return S_OK;
  }

  ~Frontend() {
    if (registered) {
      std::unique_lock lock(frontends_mutex);
      frontends.erase(this);
    }
    frame_latency_bridge.reset();
    display_cadence.Stop();
    ConfigureCallbacks({});
#if defined(NR_NEXUS_DEV_CONTROL)
    base_gpu_timing.Cancel(context11.Get());
#endif
    const auto drained = WaitForCopies();
    if (FAILED(drained) && SUCCEEDED(device12->GetDeviceRemovedReason())) {
      // Keep live GPU operands owned if even teardown cannot establish a queue tail.
      for (auto* scene : {&scenes[0], &scenes[1], &pre_effects, &host_gui_scene, &host_gui_layer, &video_return}) {
        scene->image11.Detach();
        scene->image12.Detach();
        scene->video_color.Detach();
        scene->video_color11.Detach();
      }
      video.Detach();
      for (auto& slot : host_clean_pool) {
        slot.scene.image11.Detach();
        slot.scene.image12.Detach();
      }
      for (auto& copy : copy_slots) {
        copy.allocator.Detach();
        copy.commands.Detach();
      }
      unfenced_destination.Detach();
    }
    // The SDK's extra context reference keeps its object/code alive after
    // this primary reference is dropped, until the matching owner is drained.
    application_latency_chain.Reset();
    physical.Reset();
    if (window_owner != nullptr) window_functions.destroy(window_owner);
    application_buffers.clear();
    sdr_storage.Reset();
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IDXGIObject) || iid == __uuidof(IDXGIDeviceSubObject)
        || iid == __uuidof(IDXGISwapChain) || iid == __uuidof(IDXGISwapChain1) || iid == __uuidof(IDXGISwapChain2)
        || iid == __uuidof(IDXGISwapChain3) || iid == __uuidof(IDXGISwapChain4)) {
      *value = static_cast<IDXGISwapChain4*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references;
    if (remaining == 0) delete this;
    return remaining;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override { return device11->QueryInterface(iid, value); }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    std::shared_lock lock(frame_mutex);
    if (resizing || index >= application_buffers.size() || application_buffers[index].texture == nullptr) return DXGI_ERROR_INVALID_CALL;
    return application_buffers[index].texture->QueryInterface(iid, value);
  }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override {
    // D3D11 keeps a persistent logical buffer zero across native flips.
    return 0;
  }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* value) override {
    if (value == nullptr) return E_POINTER;
    std::shared_lock lock(frame_mutex);
    *value = description;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* value) override {
    if (value == nullptr) return E_POINTER;
    std::shared_lock lock(frame_mutex);
    *value = {.BufferDesc = {.Width = description.Width, .Height = description.Height, .RefreshRate = fullscreen.RefreshRate, .Format = description.Format, .ScanlineOrdering = fullscreen.ScanlineOrdering, .Scaling = fullscreen.Scaling},
              .SampleDesc = description.SampleDesc,
              .BufferUsage = description.BufferUsage,
              .BufferCount = description.BufferCount,
              .OutputWindow = window_handle,
              .Windowed = fullscreen.Windowed,
              .SwapEffect = description.SwapEffect,
              .Flags = description.Flags};
    return S_OK;
  }

  HRESULT RunHostVideo(ApplicationFrameIdentityDxgi source, IUnknown* application) noexcept {
    std::unique_lock lock(frame_mutex, std::try_to_lock);
    if (!lock.owns_lock() || frame_active || resizing || pending || changing_to_fullscreen
        || begin_resize_failed || end_resize_pending || !video || application_buffers.empty()
        || source != ApplicationFrameIdentityDxgi{generation, application_attempt}
        || application != application_buffers[0].texture.Get() || host_video.source == source
        || description.Width != physical_description.Width || description.Height != physical_description.Height
        || description.SampleDesc.Count != 1 || host_gui_draw_attempt == application_attempt) return S_FALSE;
    // Once the host selects this turn, a busy slot leaves the image alone.
    // Running the models at physical Present would also edit later FX and GUI.
    host_video.source = source;
    frame_active = true;
    lock.unlock();
    const auto finish = [&](Frontend*) {
      lock.lock();
      frame_active = false;
      lock.unlock();
      frame_condition.notify_all();
    };
    const std::unique_ptr<Frontend, decltype(finish)> scope(this, finish);
    if (const auto result = SealReads(); FAILED(result)) return result;
    auto& scene = scenes[1u - previous_scene];
    if (const auto result = scene.RetireReader(true); FAILED(result)) return result;
    const auto slot = static_cast<uint32_t>(application_attempt % copy_slots.size());
    auto& copy = copy_slots[slot];
    const auto completed = completed12->GetCompletedValue();
    if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
    if (completed < copy.completed) return DXGI_ERROR_WAS_STILL_DRAWING;
    // Keep scene as the unedited base for a future dirty or scrolled Present1.
    auto* shared_output = !expand_bgra ? scene.video_color11.Get() : nullptr;
    if (!shared_output && !video_return.image12) {
      const auto result = InitializeSharedScene(description, physical_description.Format, &video_return);
      if (FAILED(result)) return result;
    }
    if (expand_bgra) {
      if (!video_return.video_view) {
        const auto result = device11->CreateShaderResourceView(video_return.image11.Get(), nullptr, &video_return.video_view);
        if (FAILED(result)) return result;
      }
      if (!video_bgra.target) {
        const D3D11_RENDER_TARGET_VIEW_DESC view{
            .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D};
        const auto result = device11->CreateRenderTargetView(raw_color.Get(), &view, &video_bgra.target);
        if (FAILED(result)) return result;
      }
    }
    if (scene.read_completed != 0) {
      if (const auto result = context11->Wait(completed11.Get(), scene.read_completed); FAILED(result)) return result;
    }
    auto* color = application_buffers[0].texture.Get();
    if (expand_bgra) {
      CopyUnpredicated(raw_color.Get(), color);
      DrawColor(scene, raw_view.Get(), 0, nullptr);
    } else {
      CopyUnpredicated(scene.image11.Get(), color);
    }
    if (const auto result = context11->Signal(ready11.Get(), ready_value + 1); FAILED(result)) return result;
    ++ready_value;
    context11->Flush();
    if (const auto result = queue12->Wait(ready12.Get(), ready_value); FAILED(result)) return result;
    if (const auto result = copy.allocator->Reset(); FAILED(result)) return result;
    const auto open = (copy.commands ? copy.commands->Reset(copy.allocator.Get(), nullptr)
        : device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, copy.allocator.Get(), nullptr,
                                      IID_PPV_ARGS(&copy.commands)));
    if (FAILED(open)) return open;
    VideoPrefixDx12 prefix{.allocator = copy.allocator.Get()};
    bool executed = false;
    const auto result = host_video.Execute(video.Get(), {
        .application = this, .application_color = color, .queue = queue12.Get(), .commands = copy.commands.Get(),
        .input = scene.image12.Get(), .output = scene.video_color.Get(), .color_space = color_space,
        .buffer_generation = generation, .application_attempt = application_attempt, .slot = slot, .prefix = &prefix},
        &executed, [&](const VideoFrameDx12& frame) {
          if (!shared_output) CopyVideoColor(frame.commands, frame.output, video_return.image12.Get());
        });
    if (executed) {
      unfenced_copy = &copy;
      unfenced_scene = &scene;
    }
    if (FAILED(result)) {
      copy.commands.Reset();
      return result;
    }
    if (const auto sealed = SealReads(); FAILED(sealed)) {
      video->Submitted(nullptr, UINT64_MAX);
      return sealed;
    }
    video->Submitted(completed12.Get(), copy.completed);
    if (const auto waited = context11->Wait(completed11.Get(), copy.completed); FAILED(waited)) {
      video->Presented(waited);
      return waited;
    }
    if (expand_bgra) {
      DrawColor(video_bgra, video_return.video_view.Get(), 0, nullptr);
      CopyUnpredicated(color, raw_color.Get());
    } else {
      CopyUnpredicated(color, shared_output ? shared_output : video_return.image11.Get());
    }
    host_video.signal = copy.completed;
    return S_OK;
  }

  bool CapturePreEffects(Dx11PreEffectsReader reader = nullptr, void* reader_context = nullptr) {
    // ReShade holds the native immediate-context lock around this event.
    // Do not wait for Present/Resize while holding that host lock.
    std::unique_lock lock(frame_mutex, std::try_to_lock);
    if (!lock.owns_lock() || frame_active || resizing || application_buffers.empty()
        || application_buffers[0].texture == nullptr) return false;
    if (pending) {
      // Legacy owners use this event to supersede a pending submission.
      if (!nvidia_vfg_output && !host_video.source.application_attempt) {
        superseded = true;
      }
      return false;
    }
    const auto attempt = application_attempt;
    if (pre_effects_attempt == attempt) return true;
    if (FAILED(SealReads())) return false;
    if (pre_effects.image12 == nullptr && FAILED(InitializeSharedScene(description, physical_description.Format, &pre_effects))) return false;
    if (pre_effects.read_completed != 0 && FAILED(context11->Wait(completed11.Get(), pre_effects.read_completed))) return false;
    auto* application_color = application_buffers[0].texture.Get();
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool sample_scene = reader != nullptr && host_gui_reads_end_in_prepare && !host_gui_needs_clean_scene
                              && base_gpu_timing.Begin(device11.Get(), context11.Get(), reinterpret_cast<uintptr_t>(this),
                                                      generation, attempt);
#endif
    {
      const UnpredicatedCopies copies(context11.Get());
      if (expand_bgra) {
        CopyApplicationColor(raw_color.Get(), application_color);
        DrawColor(pre_effects, raw_view.Get(), 0, nullptr);
      } else if (description.SampleDesc.Count > 1 && description.Format != physical_description.Format) {
        CopyApplicationColor(raw_color.Get(), application_color);
        context11->CopyResource(pre_effects.image11.Get(), raw_color.Get());
      } else {
        CopyApplicationColor(pre_effects.image11.Get(), application_color);
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (sample_scene) base_gpu_timing.Mark(context11.Get(), BaseGpuTiming::SceneEnd);
#endif
    const auto next = ready_value + 1;
    if (FAILED(context11->Signal(ready11.Get(), next))) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (sample_scene) base_gpu_timing.Cancel(context11.Get());
#endif
      return false;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (sample_scene) base_gpu_timing.SceneSubmitted(next);
#endif
    ready_value = next;
    pre_effects_attempt = attempt;
    pre_effects_value = ready_value;
    pre_effects_color_space = color_space;
    if (reader == nullptr) return true;  // The regular final submission will flush this snapshot.
    context11->Flush();
    const Dx11PreEffectsSource source{.frontend = this, .application_color = application_color,
        .queue = queue12.Get(), .color = pre_effects.image12.Get(),
        .producer_fence = ready12.Get(), .producer_value = ready_value,
        .buffer_generation = generation, .application_attempt = attempt, .color_space = pre_effects_color_space};
    // Reserve the source across the callback without carrying frame_mutex
    // into Nexus's runtime lock. Present/Resize may not replace it meanwhile.
    frame_active = true;
    lock.unlock();
    reader(source, reader_context);
    lock.lock();
    // StageNvof can have read the capture even if the main guide pass failed.
    pre_effects_reader_unfenced = true;
    const bool sealed = SUCCEEDED(SealReads());
    frame_active = false;
    lock.unlock();
    frame_condition.notify_all();
    return sealed;
  }

  bool ObserveHostGui(DXGI_COLOR_SPACE_TYPE* domain) {
    std::unique_lock lock(frame_mutex);
    if (frame_active || resizing) return false;
    if (pending) {
      if (!nvidia_vfg_output && !host_video.source.application_attempt) {
        superseded = true;
      }
      return false;
    }
    host_gui_draw_attempt = application_attempt;
    // Draw directly into the application base. The separate scene and layer
    // would bypass the filter and may be on a different pixel grid.
    if (video != nullptr) return false;
    if (domain != nullptr) *domain = color_space;
    return true;
  }

  bool CaptureHostGui(ID3D11Texture2D* scene, ID3D11Texture2D* layer, HostGuiDeviceIdentityDx11 identify_device) {
    std::unique_lock lock(frame_mutex, std::try_to_lock);
    if (!lock.owns_lock() || frame_active || resizing || pending
        || scene == nullptr || layer == nullptr || layer == scene
        || application_buffers.empty() || application_buffers[0].texture.Get() != scene
        || description.SampleDesc.Count != 1
        || (expand_bgra && (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM
                            || physical_description.Format != DXGI_FORMAT_R8G8B8A8_UNORM
                            || color_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709))
        || !((physical_description.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
              && color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)
             || (physical_description.Format == DXGI_FORMAT_R10G10B10A2_UNORM
                 && color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
             || ((physical_description.Format == DXGI_FORMAT_R8G8B8A8_UNORM
                  || physical_description.Format == DXGI_FORMAT_R10G10B10A2_UNORM)
                 && color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709))) return false;
    if (video != nullptr) {
      host_gui_draw_attempt = application_attempt;
      return false;
    }
    host_gui_attempt = 0;
    host_gui_ready_value = 0;
    host_clean_capture = nullptr;
    D3D11_TEXTURE2D_DESC info{};
    layer->GetDesc(&info);
    if (info.Width != description.Width || info.Height != description.Height
        || info.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || info.SampleDesc.Count != 1
        || info.ArraySize != 1 || info.MipLevels != 1) return false;
    ComPtr<ID3D11Device> layer_device;
    layer->GetDevice(&layer_device);
    ComPtr<IUnknown> layer_identity, frontend_identity;
    if (layer_device == nullptr || FAILED(layer_device.As(&layer_identity))
        || FAILED(device11.As(&frontend_identity))) return false;
    if (layer_identity != frontend_identity) {
      if (identify_device == nullptr) return false;
      const auto* identity = identify_device(layer_device.Get());
      if (identity == nullptr || identity != identify_device(device11.Get())) return false;
    }
    const bool use_fp16_layer = nvidia_vfg_output || window_functions.prepare == &NexusTemporalPrepareWindowDx12;
    if (!use_fp16_layer && physical_description.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) return false;
    const auto layer_format = (use_fp16_layer ? DXGI_FORMAT_R16G16B16A16_FLOAT : physical_description.Format);
    if (!use_fp16_layer && host_gui_input.Get() != layer) {
      ComPtr<ID3D11ShaderResourceView> input_view;
      if (FAILED(device11->CreateShaderResourceView(layer, nullptr, &input_view))) return false;
      host_gui_input = layer;
      host_gui_input_view = std::move(input_view);
    }
    auto* capture = &host_gui_scene;
    if (vfg_clean_borrow && physical_description.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
      const auto free = std::ranges::find_if(host_clean_pool, [](const BorrowableCleanScene& slot) {
        return slot.lease != nullptr && slot.lease->Idle();
      });
      if (free != host_clean_pool.end()) {
        capture = &free->scene;
      } else if (!host_clean_allocation_failed) {
        // Intake bounds the overlap to one staging and two accepted sources.
        // A retained older model input can still use up the pool; keep fallback.
        const auto empty = std::ranges::find_if(host_clean_pool, [](const BorrowableCleanScene& slot) {
          return slot.lease == nullptr;
        });
        if (empty != host_clean_pool.end()) {
          BorrowableCleanScene clean;
          clean.lease.Attach(new (std::nothrow) CleanSceneLease);
          if (clean.lease == nullptr || FAILED(InitializeSharedScene(description, physical_description.Format, &clean.scene))
              || FAILED(clean.scene.image12->SetPrivateDataInterface(NVIDIA_VFG_DX11_CLEAN_BORROW, clean.lease.Get()))) {
            host_clean_allocation_failed = true;
          } else {
            *empty = std::move(clean);
            capture = &empty->scene;
          }
        }
      }
    }
    if ((host_gui_needs_clean_scene && capture->image12 == nullptr
         && FAILED(InitializeSharedScene(description, physical_description.Format, capture)))
        || (host_gui_layer.image12 == nullptr && FAILED(InitializeSharedScene(description, layer_format, &host_gui_layer)))) return false;
    if (FAILED(SealReads()) || FAILED(capture->RetireReader(true))
        || FAILED(host_gui_layer.RetireReader(true))) return false;
    const auto prior_reader = std::max(capture->read_completed, host_gui_layer.read_completed);
    if (prior_reader != 0 && FAILED(context11->Wait(completed11.Get(), prior_reader))) return false;
    // Only the SDK layer is packed. ReShade still composites its original
    // FP16 layer into the application buffer before the final B copy.
    if (host_gui_needs_clean_scene) {
      if (expand_bgra) {
        // Use the same UNORM channel conversion as B, before the host's blend.
        CopyUnpredicated(raw_color.Get(), scene);
        DrawColor(*capture, raw_view.Get(), 0, nullptr);
      } else {
        CopyUnpredicated(capture->image11.Get(), scene);
      }
    }
    if (use_fp16_layer) {
      CopyUnpredicated(host_gui_layer.image11.Get(), layer);
    } else {
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool sample_pack = base_gpu_timing.Matches(generation, application_attempt);
      if (sample_pack) base_gpu_timing.Mark(context11.Get(), BaseGpuTiming::PackBegin);
#endif
      DrawColor(host_gui_layer, host_gui_input_view.Get(), 0, nullptr);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (sample_pack) base_gpu_timing.Mark(context11.Get(), BaseGpuTiming::PackEnd);
#endif
    }
    if (vfg_prepare_metadata != nullptr) {
      const auto next = ready_value + 1;
      // Submit with the normal final flush. The copies above can become
      // readable independently of composing and copying the complete B.
      if (SUCCEEDED(context11->Signal(ready11.Get(), next))) {
        host_gui_ready_value = next;
        ready_value = next;
      }
    }
    host_clean_capture = capture;
    host_gui_attempt = application_attempt;
    return true;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  void MarkHostGuiComposite(ID3D11DeviceContext* context, bool begin) {
    std::unique_lock lock(frame_mutex, std::try_to_lock);
    if (!lock.owns_lock() || frame_active || resizing || context11.Get() != context
        || host_gui_attempt != application_attempt || !base_gpu_timing.Matches(generation, application_attempt)) return;
    base_gpu_timing.Mark(context, begin ? BaseGpuTiming::CompositeBegin : BaseGpuTiming::CompositeEnd);
  }

  struct AppPresentTiming {
    xefg_stage_timing::ThreadPoint owner_enter;
    xefg_stage_timing::ThreadPoint owner_return;
    uint64_t generation = 0;
    uint64_t attempt = 0;
    uint64_t source_epoch = 0;
    uint64_t source_sequence = 0;
    uint64_t gate_qpc = 0;
    uint64_t copy_wait_begin_qpc = 0;
    uint64_t copy_wait_end_qpc = 0;
    uint64_t late_flush_begin_qpc = 0;
    uint64_t late_flush_end_qpc = 0;
    uint64_t ready_wait_enqueued_qpc = 0;
    bool shared_video_output = false;
    bool shared_video_handoff = false;
    uint64_t prepare_begin_qpc = 0;
    uint64_t prepare_end_qpc = 0;
  };

  HRESULT PresentFrame(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, AppPresentTiming* timing) {
#else
  HRESULT PresentFrame(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) {
#endif
    std::unique_lock frame_lock(frame_mutex, std::defer_lock);
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
      if (!frame_lock.try_lock() || frame_active || resizing) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      frame_lock.lock();
      frame_condition.wait(frame_lock, [&] { return !frame_active && !resizing; });
    }
    if (changing_to_fullscreen.has_value()) {
      return (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0 ? DXGI_ERROR_WAS_STILL_DRAWING : DXGI_STATUS_MODE_CHANGE_IN_PROGRESS;
    }
    frame_active = true;
    const auto current_color_space = color_space;
    const auto current_windowed = fullscreen.Windowed;
    frame_lock.unlock();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (timing != nullptr) {
      timing->gate_qpc = xefg_stage_timing::Qpc();
      timing->generation = generation;
      timing->attempt = application_attempt;
    }
#endif
    bool retain_source = pending || (flags & DXGI_PRESENT_TEST) != 0;
    const auto settle_frame = [&](int*) {
      std::unique_lock lock(frame_mutex);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (base_gpu_timing.Matches(generation, application_attempt)) base_gpu_timing.Close(context11.Get());
#endif
      if (!retain_source) {
        ++application_attempt;
        host_video = {};
        pre_effects_attempt = 0;
        pre_effects_value = 0;
        host_gui_draw_attempt = 0;
        host_gui_attempt = 0;
        host_gui_ready_value = 0;
      }
      if (nvidia_vfg_output) {
        nvidia_vfg_retry = pending;
      }
      frame_active = false;
      lock.unlock();
      frame_condition.notify_all();
    };
    int frame_key = 0;
    const std::unique_ptr<int, decltype(settle_frame)> frame_scope(&frame_key, settle_frame);
    if ((flags & DXGI_PRESENT_ALLOW_TEARING) != 0) {
      if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) == 0 || sync != 0) {
        retain_source = retain_source || nvidia_vfg_output;
        return DXGI_ERROR_INVALID_CALL;
      }
      if (nvidia_vfg_output) {
        BOOL exclusive = FALSE;
        const auto result = physical->GetFullscreenState(&exclusive, nullptr);
        if (FAILED(result) || exclusive) {
          retain_source = true;
          return (FAILED(result) ? result : DXGI_ERROR_INVALID_CALL);
        }
      } else if (!current_windowed) {
        return DXGI_ERROR_INVALID_CALL;
      }
    }
    if (parameters != nullptr) {
      if (parameters->DirtyRectsCount != 0 && parameters->pDirtyRects == nullptr) return E_INVALIDARG;
      if ((parameters->pScrollRect == nullptr) != (parameters->pScrollOffset == nullptr)) return E_INVALIDARG;
      if ((description.SampleDesc.Count > 1 && (parameters->DirtyRectsCount != 0 || parameters->pScrollRect != nullptr))
          || (parameters->pScrollRect != nullptr && description.SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
              && description.SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD)) return DXGI_ERROR_INVALID_CALL;
      for (uint32_t index = 0; index < parameters->DirtyRectsCount; ++index) {
        const auto& rectangle = parameters->pDirtyRects[index];
        if (rectangle.left < 0 || rectangle.top < 0 || rectangle.right <= rectangle.left || rectangle.bottom <= rectangle.top
            || rectangle.right > static_cast<LONG>(description.Width) || rectangle.bottom > static_cast<LONG>(description.Height)) return E_INVALIDARG;
      }
    }
    if ((flags & DXGI_PRESENT_TEST) != 0) return window_functions.present(window_owner, sync, flags, nullptr);
    if (const auto removed = device11->GetDeviceRemovedReason(); FAILED(removed)) return removed;
    if (const auto removed = device12->GetDeviceRemovedReason(); FAILED(removed)) return removed;
    if (frame_latency_bridge) {
      frame_latency_bridge->ReacquireIfNeeded(physical.Get());
    }
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0 && begin_resize_failed) return DXGI_ERROR_WAS_STILL_DRAWING;
    if (const auto result = RecoverWindow(); FAILED(result)) return result;
    if (application_buffers.empty() || application_buffers[0].texture == nullptr || scenes[0].image11 == nullptr
        || scenes[1].image11 == nullptr) return E_FAIL;
    CallbackLease callback_lease;
    uint64_t callback_revision = 0;
    {
      std::shared_lock lock(registration.mutex);
      callback_lease.callbacks = registration.callbacks;
      callback_lease.prepare_with_receipt = registration.prepare_with_receipt;
      callback_revision = registration.revision;
    }
    // Do not hold a callback lock when the loader supplies the short module
    // reference. Unregister only publishes a new revision, even at unload.
    auto& callbacks_for_frame = callback_lease.callbacks;
    auto& prepare_with_receipt = callback_lease.prepare_with_receipt;
    const auto prepare_address = (prepare_with_receipt != nullptr ? reinterpret_cast<LPCWSTR>(prepare_with_receipt)
                                                                  : reinterpret_cast<LPCWSTR>(callbacks_for_frame.prepare));
    if (prepare_address != nullptr && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, prepare_address,
                                                          &callback_lease.prepare_module)) {
      callbacks_for_frame.prepare = nullptr;
      prepare_with_receipt = nullptr;
    }
    if (callbacks_for_frame.submitted != nullptr
        && !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                               reinterpret_cast<LPCWSTR>(callbacks_for_frame.submitted), &callback_lease.submitted_module)) {
      callbacks_for_frame.submitted = nullptr;
    }
    {
      std::shared_lock lock(registration.mutex);
      if (callback_revision != registration.revision) {
        callbacks_for_frame = {};
        prepare_with_receipt = nullptr;
      }
    }
    const bool managed = xefg_handoff.select_base != nullptr;
    if (pending) {
      const auto* original = pending_source.presentation_parameters;
      const bool same_regions = parameters == nullptr ? original == nullptr
          : original != nullptr && parameters->DirtyRectsCount == original->DirtyRectsCount
            && std::equal(pending_dirty.begin(), pending_dirty.end(), parameters->pDirtyRects,
                          [](const RECT& left, const RECT& right) { return EqualRect(&left, &right) != FALSE; })
            && ((parameters->pScrollRect == nullptr && original->pScrollRect == nullptr)
                || (parameters->pScrollRect != nullptr && original->pScrollRect != nullptr
                    && EqualRect(parameters->pScrollRect, &pending_scroll)
                    && parameters->pScrollOffset->x == pending_scroll_offset.x
                    && parameters->pScrollOffset->y == pending_scroll_offset.y));
      const auto changed_flags = flags ^ pending_flags;
      const bool closed_retry = nvidia_vfg_output || host_video.source.application_attempt != 0;
      const bool same_present = (closed_retry ? (changed_flags & ~NVIDIA_VFG_RETRY_PACING_FLAGS) == 0
          : !superseded && callback_revision == pending_callback_revision && changed_flags == 0);
      const bool same_source = same_present && same_regions && (closed_retry || sync == pending_sync)
                               && (nvidia_vfg_output || managed || physical->GetCurrentBackBufferIndex() == pending_buffer_index);
      if (!same_source) {
        window_functions.disable(window_owner);
        std::unique_lock lock(frame_mutex);
        ClearApplicationAttempt();
        retain_source = false;
      } else {
        if (closed_retry) {
          pending_sync = sync;
          pending_flags = flags;
        }
        // The owner may move this exact ticket to the host after a setting
        // change. It retains the closed image and the original Present call.
        if (!nvidia_vfg_output && select_base_with_flags) select_base_with_flags(window_owner, pending_flags);
      }
    }
    if (!pending) {
      if (const auto result = SealReads(); FAILED(result)) return result;
      bool host_base = false;
      if (select_base_with_flags != nullptr) {
        host_base = select_base_with_flags(window_owner, flags);
      } else if (managed) {
        host_base = xefg_handoff.select_base(window_owner);
      }
      const bool copy_to_window = !nvidia_vfg_output && (!managed || host_base);
      const auto buffer_index = (copy_to_window ? physical->GetCurrentBackBufferIndex() : 0u);
      const auto slot = static_cast<uint32_t>(application_attempt % copy_slots.size());
      auto& copy = copy_slots[slot];
      const bool host_recorded = host_video.source == ApplicationFrameIdentityDxgi{generation, application_attempt};
      const bool reopen = host_recorded && host_video.signal != 0 && host_video.signal == copy.completed;
      // A recovered tail can belong to an earlier attempt's slot.
      const auto previous_copy = (unfenced_destination != nullptr ? completed_value : (reopen ? 0 : copy.completed));
      if ((copy_to_window || video != nullptr || unfenced_destination != nullptr) && completed12->GetCompletedValue() < previous_copy) {
        if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
          retain_source = true;
          return DXGI_ERROR_WAS_STILL_DRAWING;
        }
#if defined(NR_NEXUS_DEV_CONTROL)
        if (timing != nullptr) {
          timing->copy_wait_begin_qpc = xefg_stage_timing::Qpc();
        }
#endif
        if (copy_order.before_drain != nullptr) copy_order.before_drain(copy_order.context);
        const auto result = completed12->SetEventOnCompletion(previous_copy, nullptr);
#if defined(NR_NEXUS_DEV_CONTROL)
        if (timing != nullptr) {
          timing->copy_wait_end_qpc = xefg_stage_timing::Qpc();
        }
#endif
        if (FAILED(result)) return result;
      }
      unfenced_destination.Reset();
      pending_parameters = {};
      pending_dirty.clear();
      if (parameters != nullptr) {
        try {
          if (parameters->DirtyRectsCount != 0) {
            pending_dirty.assign(parameters->pDirtyRects, parameters->pDirtyRects + parameters->DirtyRectsCount);
          }
        } catch (const std::bad_alloc&) {
          return E_OUTOFMEMORY;
        }
        pending_parameters.DirtyRectsCount = static_cast<UINT>(pending_dirty.size());
        pending_parameters.pDirtyRects = pending_dirty.data();
        if (parameters->pScrollRect != nullptr) {
          pending_scroll = *parameters->pScrollRect;
          pending_scroll_offset = *parameters->pScrollOffset;
          pending_parameters.pScrollRect = &pending_scroll;
          pending_parameters.pScrollOffset = &pending_scroll_offset;
        }
        parameters = &pending_parameters;
      }
      ComPtr<ID3D12Resource> destination;
      if (copy_to_window) {
        const auto buffer_result = physical->GetBuffer(buffer_index, IID_PPV_ARGS(&destination));
        if (FAILED(buffer_result)) return buffer_result;
      }
      const uint32_t current_scene = 1u - previous_scene;
      auto& scene = scenes[current_scene];
      const bool returned = host_recorded && host_video.signal != 0;
      const bool shared_output = returned && !expand_bgra && scene.video_color11;
      auto& closed = returned ? video_return : scene;
      auto* closed_color = shared_output ? scene.video_color11.Get() : closed.image11.Get();
      const bool full_source = parameters == nullptr
          || (parameters->pScrollRect == nullptr && (parameters->DirtyRectsCount == 0
              || (parameters->DirtyRectsCount == 1 && parameters->pDirtyRects[0].left == 0
                  && parameters->pDirtyRects[0].top == 0
                  && parameters->pDirtyRects[0].right == static_cast<LONG>(description.Width)
                  && parameters->pDirtyRects[0].bottom == static_cast<LONG>(description.Height))));
      const bool partial = application_sequence != 0 && !full_source;
      // A deferred SDK prepare can take ownership of this read on a retry.
      // Require the exact returned fence before reusing either shared scene.
      const bool do_not_wait = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
      auto result = scene.RetireReader(do_not_wait);
      if (SUCCEEDED(result) && partial) {
        result = scenes[previous_scene].RetireReader(do_not_wait);
      }
      if (FAILED(result)) {
        retain_source = result == DXGI_ERROR_WAS_STILL_DRAWING;
        return result;
      }
      // Only partial reconstruction reads the previous accepted scene. A full
      // copy can proceed as soon as its destination scene is reusable.
      const auto last_reader = (partial ? std::max(scene.read_completed, scenes[previous_scene].read_completed)
                                       : scene.read_completed);
      // RunHostVideo already queued this scene's wait before the later FX.
      if (last_reader > (returned ? host_video.signal : 0)) {
        const auto result = context11->Wait(completed11.Get(), last_reader);
        if (FAILED(result)) return result;
      }
      auto* application_color = application_buffers[0].texture.Get();
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool sample_base = !partial && host_gui_attempt == application_attempt
                               && base_gpu_timing.Matches(generation, application_attempt);
      if (sample_base) base_gpu_timing.Mark(context11.Get(), BaseGpuTiming::BaseBegin);
#endif
      {
        const UnpredicatedCopies copies(context11.Get());
        if (sequence_color != nullptr) {
          context11->CopyResource(sequence_color.Get(), application_color);
        }
        if (raw_color != nullptr) {
          CopyApplicationColor(raw_color.Get(), application_color);
        }
        if (partial) {
          context11->CopyResource(closed_color, scenes[previous_scene].image11.Get());
        }
        if (partial && parameters->pScrollRect != nullptr) {
          // Scroll reads the previous accepted application base, not an interpolated output.
          const auto& rectangle = *parameters->pScrollRect;
          const auto& offset = *parameters->pScrollOffset;
          const auto left = std::max<int64_t>({0, rectangle.left, offset.x});
          const auto top = std::max<int64_t>({0, rectangle.top, offset.y});
          const auto right = std::min<int64_t>({description.Width, rectangle.right, int64_t(description.Width) + offset.x});
          const auto bottom = std::min<int64_t>({description.Height, rectangle.bottom, int64_t(description.Height) + offset.y});
          if (right > left && bottom > top) {
            const D3D11_BOX box{static_cast<UINT>(left - offset.x), static_cast<UINT>(top - offset.y), 0,
                                static_cast<UINT>(right - offset.x), static_cast<UINT>(bottom - offset.y), 1};
            context11->CopySubresourceRegion(closed_color, 0, static_cast<UINT>(left), static_cast<UINT>(top), 0,
                                             scenes[previous_scene].image11.Get(), 0, &box);
          }
        }

        if (expand_bgra) {
          if (!partial || parameters->DirtyRectsCount != 0) {
            DrawColor(closed, raw_view.Get(), partial ? parameters->DirtyRectsCount : 0, partial ? parameters->pDirtyRects : nullptr);
          }
        } else if (partial) {
          for (uint32_t index = 0; index < parameters->DirtyRectsCount; ++index) {
            const auto& rectangle = parameters->pDirtyRects[index];
            const D3D11_BOX box{static_cast<UINT>(rectangle.left), static_cast<UINT>(rectangle.top), 0,
                                static_cast<UINT>(rectangle.right), static_cast<UINT>(rectangle.bottom), 1};
            context11->CopySubresourceRegion(closed_color, 0, box.left, box.top, 0, application_color, 0, &box);
          }
        } else if (description.SampleDesc.Count > 1 && description.Format != physical_description.Format) {
          context11->CopyResource(closed_color, raw_color.Get());
        } else {
          CopyApplicationColor(closed_color, application_color);
        }
      }
      const auto next_ready = ready_value + 1;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (sample_base) base_gpu_timing.Mark(context11.Get(), BaseGpuTiming::BaseEnd);
#endif
      if (const auto result = context11->Signal(ready11.Get(), next_ready); FAILED(result)) return result;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (sample_base) base_gpu_timing.Close(context11.Get(), next_ready);
#endif
      ready_value = next_ready;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (timing != nullptr) {
        timing->late_flush_begin_qpc = xefg_stage_timing::Qpc();
      }
#endif
      context11->Flush();
#if defined(NR_NEXUS_DEV_CONTROL)
      if (timing != nullptr) {
        timing->late_flush_end_qpc = xefg_stage_timing::Qpc();
      }
#endif
      const auto wait_for_base_color = [&] {
        const auto waited = queue12->Wait(ready12.Get(), ready_value);
#if defined(NR_NEXUS_DEV_CONTROL)
        if (SUCCEEDED(waited) && timing != nullptr) {
          timing->ready_wait_enqueued_qpc = xefg_stage_timing::Qpc();
        }
#endif
        return waited;
      };
      const bool can_prepare_before_base = video == nullptr && vfg_prepare_metadata != nullptr && prepare_with_receipt == vfg_prepare_metadata
                                           && full_source
                                           && host_gui_attempt == application_attempt && host_gui_ready_value != 0;
      if (!can_prepare_before_base) {
        if (const auto result = wait_for_base_color(); FAILED(result)) return result;
      }
      VideoEdit video_edit;
      if (returned) video_edit = host_video.edit;
      auto* display_color = (video != nullptr ? scene.video_color.Get() : scene.image12.Get());
      const bool shared_handoff = shared_output && destination == nullptr;
      if (destination != nullptr || (video != nullptr && !shared_handoff)) {
        // The same queue consumes the earlier recording. Reset only the list
        // until the final copy's fence retires both uses of this allocator.
        if (!reopen) {
          if (const auto result = copy.allocator->Reset(); FAILED(result)) return result;
        }
        const auto open = (copy.commands == nullptr
                               ? device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, copy.allocator.Get(), nullptr,
                                                             IID_PPV_ARGS(&copy.commands))
                               : copy.commands->Reset(copy.allocator.Get(), nullptr));
        if (FAILED(open)) return open;
        if (host_recorded) {
          if (!shared_output) CopyVideoColor(copy.commands.Get(), closed.image12.Get(), display_color);
        } else if (video != nullptr) {
          VideoPrefixDx12 prefix{.allocator = copy.allocator.Get()};
          const auto recorded = video->Record({
              .application = this, .application_color = application_color,
              .queue = queue12.Get(), .commands = copy.commands.Get(),
              .input = scene.image12.Get(), .output = display_color, .color_space = current_color_space,
              .buffer_generation = generation, .application_attempt = application_attempt, .slot = slot,
              .edit = &video_edit, .prefix = &prefix});
          if (prefix.submitted) {
            unfenced_copy = &copy;
            unfenced_scene = &scene;
          }
          if (FAILED(recorded)) {
            if (FAILED(prefix.result) || FAILED(copy.commands->Close())) copy.commands.Reset();
            return recorded;
          }
        }
        if (destination != nullptr) {
          D3D12_RESOURCE_BARRIER barriers[2]{
              {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, .Transition = {.pResource = display_color, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_COMMON, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}},
              {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION, .Transition = {.pResource = destination.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_PRESENT, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}}};
          copy.commands->ResourceBarrier(2, barriers);
          copy.commands->CopyResource(destination.Get(), display_color);
          for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
          copy.commands->ResourceBarrier(2, barriers);
        }
        if (const auto result = copy.commands->Close(); FAILED(result)) {
          copy.commands.Reset();
          if (video != nullptr && !host_recorded) video->Submitted(nullptr, 0);
          return result;
        }
        ID3D12CommandList* lists[]{copy.commands.Get()};
        queue12->ExecuteCommandLists(1, lists);
        unfenced_copy = &copy;
        unfenced_scene = &scene;
        if (video != nullptr) {
          // Consumers on another queue must wait for the filtered image,
          // not just the earlier D3D11 signal for its input.
          if (const auto sealed = SealReads(); FAILED(sealed)) {
            unfenced_destination = destination;
            if (!host_recorded) video->Submitted(nullptr, UINT64_MAX);
            return sealed;
          }
          if (!host_recorded) video->Submitted(completed12.Get(), copy.completed);
        }
      }
      pending_source = {.application = this, .application_color = application_color, .shared_color = scene.image12.Get(), .producer_fence = ready12.Get(), .producer_value = ready_value, .buffer_generation = generation, .application_attempt = application_attempt, .color_space = current_color_space, .presentation_parameters = parameters};
      // A dirty/scrolled Present1 closes B from the last accepted B.
      // The current pre-effects buffer alone cannot prove the unchanged part of S.
      pending_source.video_edit = video_edit;
      if (pre_effects_attempt == pending_source.application_attempt && full_source) {
        pending_source.pre_effects_color = pre_effects.image12.Get();
        pending_source.pre_effects_fence = ready12.Get();
        pending_source.pre_effects_value = pre_effects_value;
        pending_source.pre_effects_color_space = pre_effects_color_space;
      }
      // Only the fixed owner or the host B lane receives a prefilled buffer.
      // A managed FG receiver imports the closed B into its own current slot.
      auto* complete_base = (destination != nullptr ? destination.Get() : display_color);
      // When D3D11 closed this slot, its signal covers all later FX. The
      // earlier video signal protects only the pre-FX version of the image.
      const bool video_submitted = video != nullptr && !shared_handoff;
      auto* producer_fence = video_submitted ? completed12.Get() : ready12.Get();
      const auto producer_value = video_submitted ? copy.completed : ready_value;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (timing != nullptr) {
        timing->shared_video_output = shared_output;
        timing->shared_video_handoff = shared_handoff;
      }
#endif
      WindowFrameDx12 input{.final_color = complete_base,
          .color_state = (destination != nullptr ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COMMON),
          .producer_fence = producer_fence,
          .producer_value = producer_value,
          .source_epoch = generation, .source_sequence = application_attempt, .color_version = application_attempt,
          .color_space = current_color_space, .enabled = false, .do_not_wait = do_not_wait, .complete_base = complete_base};
      pending_receipt = {.result = WindowResult::DISABLED};
      bool queued_gui_read = false;
      bool early_color = false;
#if defined(NR_NEXUS_DEV_CONTROL)
      if (timing != nullptr) {
        timing->prepare_begin_qpc = xefg_stage_timing::Qpc();
      }
#endif
      Dx11PrepareReceipt prepare_receipt;
      bool prepared = false;
      if (current_windowed || nvidia_vfg_output) {
        if (prepare_with_receipt != nullptr) {
          prepared = prepare_with_receipt(&pending_source, &input, &prepare_receipt, callbacks_for_frame.context);
        } else if (callbacks_for_frame.prepare != nullptr) {
          prepared = callbacks_for_frame.prepare(&pending_source, &input, callbacks_for_frame.context);
        }
      }
      if (video != nullptr) {
        // The full image already includes the host GUI. A partial redraw or a
        // separate application layer cannot describe the filtered output.
        if ((!full_source && host_gui_draw_attempt == application_attempt)
            || input.ui != nullptr || input.media.interpolation_ui != nullptr) {
          prepared = false;
          input.enabled = false;
          input.ui = nullptr;
          input.media = {};
        }
        input.complete_base = complete_base;
        input.final_color = complete_base;
        input.color_state = (destination != nullptr ? D3D12_RESOURCE_STATE_PRESENT : D3D12_RESOURCE_STATE_COMMON);
        input.producer_fence = producer_fence;
        input.producer_value = producer_value;
      }
      const auto prepare_window = [&] {
        if (prepare_with_identity != nullptr) {
          prepare_with_identity(window_owner, &input, &pending_receipt,
              {pending_source.buffer_generation, pending_source.application_attempt});
        } else {
          window_functions.prepare(window_owner, &input, &pending_receipt);
        }
      };
      if (nvidia_vfg_output) {
        input.complete_base = complete_base;
        input.enabled = prepared && input.enabled;
        if ((flags & DXGI_PRESENT_RESTART) != 0) {
          input.discontinuity = true;
        }
        if (!input.enabled) {
          input.ui = nullptr;
        } else if (video == nullptr && !input.media.identified) {
          // Source-matched media timing and midpoint layers are independent of the host GUI on B.
          if (full_source && host_gui_attempt == pending_source.application_attempt && input.ui == nullptr) {
            input.final_color = host_clean_capture->image12.Get();
            input.color_state = D3D12_RESOURCE_STATE_COMMON;
            input.ui = host_gui_layer.image12.Get();
            input.premultiplied_ui = true;
            queued_gui_read = true;
          } else if (host_gui_draw_attempt == pending_source.application_attempt) {
            // The closed B still provides the final NR/FX color with GUI baked in.
            input.final_color = input.complete_base;
            input.color_state = D3D12_RESOURCE_STATE_COMMON;
            input.ui = nullptr;
          }
        }
        if (can_prepare_before_base) {
          // The metadata callback has no GPU reads. The VFG owner imports
          // the confirmed clean scene and layer before the wait for B.
          early_color = queued_gui_read && SUCCEEDED(queue12->Wait(ready12.Get(), host_gui_ready_value));
          if (early_color) {
            input.producer_value = host_gui_ready_value;
          } else if (const auto result = wait_for_base_color(); FAILED(result)) {
            return result;
          }
        }
        prepare_window();
      } else if (managed && (host_base || !prepared || !input.enabled || !full_source)) {
        input.enabled = false;
        prepare_window();
      } else if (prepared) {
        if ((flags & DXGI_PRESENT_RESTART) != 0) {
          input.discontinuity = true;
        }
        if (video != nullptr) {
          prepare_window();
        } else if (host_gui_attempt == pending_source.application_attempt && full_source) {
          if (window_functions.prepare == &NexusTemporalPrepareWindowDx12) {
            PrepareWindowWithHostGuiDx12(window_owner, &input, &pending_receipt,
                                          host_gui_scene.image12.Get(), host_gui_layer.image12.Get());
          } else {
            if (host_gui_needs_clean_scene) {
              input.final_color = host_gui_scene.image12.Get();
              input.color_state = D3D12_RESOURCE_STATE_COMMON;
            }
            input.ui = host_gui_layer.image12.Get();
            prepare_window();
          }
          queued_gui_read = true;
        } else if (input.enabled && host_gui_draw_attempt == pending_source.application_attempt) {
          // Stock GUI drew, but the matching GUI inputs are missing.
          // Its closed B is still valid; it must not become an FI color input.
          if (managed) {
            input.enabled = false;
            prepare_window();
          } else {
            window_functions.disable(window_owner);
          }
          pending_receipt.result = WindowResult::HOST_GUI_FAILED;
        } else {
          prepare_window();
        }
      } else {
        window_functions.disable(window_owner);
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (timing != nullptr) {
        timing->prepare_end_qpc = xefg_stage_timing::Qpc();
      }
      if (window_functions.prepare == &NexusTemporalPrepareWindowDx12 && xefg_stage_timing::Enabled()) {
        // For this owner, the first-read receipt follows SDK Prepare, Execute and Signal.
        const bool same_source = pending_receipt.source_epoch == input.source_epoch
                                 && pending_receipt.source_sequence == input.source_sequence
                                 && pending_receipt.color_version == input.color_version;
        TraceLoggingWrite(xefg_stage_timing::Provider(), "AmdFlowDx11FsrPrepare", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(pending_source.application), "Frontend"),
            TraceLoggingUInt64(pending_source.buffer_generation, "Generation"),
            TraceLoggingUInt64(pending_source.application_attempt, "Attempt"),
            TraceLoggingUInt64(input.source_epoch, "SourceEpoch"),
            TraceLoggingUInt64(input.source_sequence, "SourceSequence"),
            TraceLoggingUInt64(input.color_version, "ColorVersion"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(input.motion), "Motion"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(input.depth), "Depth"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue12.Get()), "Queue"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(pending_receipt.first_read_fence), "ReadFence"),
            TraceLoggingUInt64(pending_receipt.first_read_value, "ReadValue"),
            TraceLoggingUInt64(pending_receipt.backend_sequence, "BackendSequence"),
            TraceLoggingUInt32(static_cast<uint32_t>(pending_receipt.result), "PrepareResult"),
            TraceLoggingBool(same_source && pending_receipt.first_color_read_submitted, "FirstReadSubmitted"),
            TraceLoggingBool(same_source && pending_receipt.generation_scheduled, "GenerationScheduled"));
      }
#endif
      pending_callback_revision = callback_revision;
      const bool gui_reads_sealed = host_gui_reads_end_in_prepare && pending_receipt.first_read_fence != nullptr
                                   && pending_receipt.first_read_value != 0;
      if (managed) {
        pending_scene_read = destination == nullptr;
        pending_gui_read = queued_gui_read && !gui_reads_sealed;
        if (queued_gui_read && gui_reads_sealed) {
          // Prepare queued the last GUI read on queue12. Signal the shared
          // bridge fence so the next D3D11 write can wait on the GPU.
          unfenced_gui = true;
        }
        RememberManagedReader();
      } else {
        unfenced_gui = queued_gui_read;
        // Keep the normal DIRECT tail as well, including the fallback in
        // which Prepare snapshots this texture instead of holding a lease.
        unfenced_host_clean = (queued_gui_read ? host_clean_capture : nullptr);
      }
      unfenced_pre_effects = pending_source.pre_effects_color != nullptr
                            && (!prepared || !prepare_receipt.pre_effects_not_read);
      if (nvidia_vfg_output || (video != nullptr && current_windowed
                                && (prepare_with_receipt != nullptr || callbacks_for_frame.prepare != nullptr))) {
        // After the video signal, Prepare may still read the application scene.
        unfenced_reader_scene = &scene;
      }
      const auto signal_result = (early_color ? wait_for_base_color() : (nvidia_vfg_output ? S_OK : SealReads()));
      if (FAILED(signal_result)) {
        unfenced_destination = destination;
        window_functions.disable(window_owner);
        if (early_color) SealReads();
      }
      const auto pre_present_result = FAILED(signal_result) ? signal_result : device12->GetDeviceRemovedReason();
      if (FAILED(pre_present_result)) {
        // A configured owner can defer publishing a successful Prepare until the
        // attempt returns. This attempt ends before calling its presentation API.
        if (pending_receipt.result == WindowResult::READY && window_functions.prepare != &NexusTemporalPrepareWindowDx12) {
          window_functions.observe_present(window_owner, pre_present_result);
        }
        return pre_present_result;
      }
      pending_sync = sync;
      pending_flags = flags;
      pending_buffer_index = buffer_index;
      if (!managed && !nvidia_vfg_output) {
        pending_gui_read = queued_gui_read && window_functions.prepare != &NexusTemporalPrepareWindowDx12 && !gui_reads_sealed;
      }
      pending = true;
    }
    auto* startup_latency = (frame_latency_bridge && application_sequence == 0 ? &*frame_latency_bridge : nullptr);
    if (startup_latency != nullptr) {
      startup_latency->BeforePresent();
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (timing != nullptr) {
      timing->generation = pending_source.buffer_generation;
      timing->attempt = pending_source.application_attempt;
      timing->owner_enter = xefg_stage_timing::ReadThreadPoint();
    }
#endif
    const bool host_gui_failed = pending_receipt.result == WindowResult::HOST_GUI_FAILED;
    const auto result = window_functions.present(window_owner, pending_sync, pending_flags, &pending_receipt);
    if (nvidia_vfg_output) {
      // The VFG owner reads the Bridge textures on queue12 during Prepare
      // and B copy. This tail also covers an executed copy whose own Signal
      // failed. An unsealed read stays recorded for the next write or drain.
      unfenced_reader_scene = &scenes[1u - previous_scene];
      SealReads();
    } else if (managed) {
      RememberManagedReader();
    }
    if (host_gui_failed) {
      pending_receipt.result = WindowResult::HOST_GUI_FAILED;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (timing != nullptr) {
      timing->owner_return = xefg_stage_timing::ReadThreadPoint();
      timing->source_epoch = pending_receipt.source_epoch;
      timing->source_sequence = pending_receipt.source_sequence;
    }
#endif
    if (startup_latency != nullptr) {
      startup_latency->AfterPresent(result);
    }
    if (!managed && pending_gui_read) {
      // XeFG can acquire a deferred Tag slot in Present. End this borrow
      // after the actual call, even if its Present result requests a retry.
      unfenced_gui = true;
      SealReads();
    }
    window_functions.observe_present(window_owner, result);
    if (video != nullptr && (host_video.source.application_attempt == 0 || host_video.signal != 0)) video->Presented(result);
    if (callbacks_for_frame.submitted != nullptr && callback_revision == pending_callback_revision) {
      callbacks_for_frame.submitted(&pending_source, &pending_receipt, result, callbacks_for_frame.context);
    }
    retain_source = (result == DXGI_ERROR_WAS_STILL_DRAWING);
    if (!retain_source) {
      if (result == S_OK) {
        previous_scene = 1u - previous_scene;
        ++application_sequence;
        if ((pending_flags & DXGI_PRESENT_DO_NOT_SEQUENCE) == 0) {
          const bool flip = description.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD
                            || description.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
          if (flip) {
            ID3D11RenderTargetView* bound[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
            ComPtr<ID3D11DepthStencilView> depth;
            context11->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, bound, &depth);
            bool changed = false;
            uint32_t count = 0;
            for (uint32_t index = 0; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
              if (bound[index] == nullptr) continue;
              ComPtr<ID3D11Resource> resource;
              bound[index]->GetResource(&resource);
              if (resource.Get() == application_buffers[0].texture.Get()) {
                bound[index]->Release();
                bound[index] = nullptr;
                changed = true;
              } else {
                count = index + 1;
              }
            }
            if (changed) {
              context11->OMSetRenderTargetsAndUnorderedAccessViews(count, bound, depth.Get(),
                                                                   0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
            }
            for (auto* view : bound) {
              if (view != nullptr) view->Release();
            }
          }
          if (application_buffers.size() > 1) {
            // The physical ring advances independently. Move preserved content
            // through the D3D11 ring without changing its visible COM identities.
            const UnpredicatedCopies copies(context11.Get());
            for (size_t index = 0; index + 1 < application_buffers.size(); ++index) {
              context11->CopyResource(application_buffers[index].texture.Get(), application_buffers[index + 1].texture.Get());
            }
            context11->CopyResource(application_buffers.back().texture.Get(),
                                    sequence_color != nullptr ? sequence_color.Get() : raw_color.Get());
          }
        }
      } else if (!nvidia_vfg_output) {
        window_functions.disable(window_owner);
      }
      pending = false;
      pending_gui_read = false;
      pending_scene_read = false;
      pending_source = {};
    }
    return result;
  }

#if defined(NR_NEXUS_DEV_CONTROL)
  HRESULT PresentFrame(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) {
    if (!xefg_stage_timing::Enabled()) return PresentFrame(sync, flags, parameters, nullptr);

    AppPresentTiming timing{};
    const auto entry = xefg_stage_timing::ReadThreadPoint();
    const auto result = PresentFrame(sync, flags, parameters, &timing);
    const auto returned = xefg_stage_timing::ReadThreadPoint();
    TraceLoggingWrite(
        xefg_stage_timing::Provider(), "Dx11ApplicationPresent", TraceLoggingLevel(5),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Frontend"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(window_handle), "Window"),
        TraceLoggingUInt64(timing.generation, "Generation"),
        TraceLoggingUInt64(timing.attempt, "Attempt"),
        TraceLoggingUInt64(timing.source_epoch, "SourceEpoch"),
        TraceLoggingUInt64(timing.source_sequence, "SourceSequence"),
        TraceLoggingUInt64(entry.qpc, "EntryQpc"),
        TraceLoggingUInt64(timing.gate_qpc, "GateAcquiredQpc"),
        TraceLoggingUInt64(timing.copy_wait_begin_qpc, "CopySlotWaitBeginQpc"),
        TraceLoggingUInt64(timing.copy_wait_end_qpc, "CopySlotWaitEndQpc"),
        TraceLoggingUInt64(timing.late_flush_begin_qpc, "LateFlushBeginQpc"),
        TraceLoggingUInt64(timing.late_flush_end_qpc, "LateFlushEndQpc"),
        TraceLoggingUInt64(timing.ready_wait_enqueued_qpc, "ReadyWaitEnqueuedQpc"),
        TraceLoggingBool(timing.shared_video_output, "SharedVideoOutput"),
        TraceLoggingBool(timing.shared_video_handoff, "SharedVideoHandoff"),
        TraceLoggingUInt64(timing.prepare_begin_qpc, "PrepareBeginQpc"),
        TraceLoggingUInt64(timing.prepare_end_qpc, "PrepareEndQpc"),
        TraceLoggingUInt64(timing.owner_enter.qpc, "OwnerEnterQpc"),
        TraceLoggingUInt64(timing.owner_return.qpc, "OwnerReturnQpc"),
        TraceLoggingUInt64(returned.qpc, "ReturnQpc"),
        TraceLoggingUInt64(entry.cycles, "EntryCycles"),
        TraceLoggingUInt64(timing.owner_enter.cycles, "OwnerEnterCycles"),
        TraceLoggingUInt64(timing.owner_return.cycles, "OwnerReturnCycles"),
        TraceLoggingUInt64(returned.cycles, "ReturnCycles"),
        TraceLoggingUInt32(sync, "Sync"),
        TraceLoggingUInt32(flags, "Flags"),
        TraceLoggingInt32(result, "Result"),
        TraceLoggingBool(window_functions.prepare == &NexusTemporalPrepareWindowDx12, "BuiltinFfxOwner"));
    return result;
  }
#endif

  HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override {
    return PresentFrame(sync, flags, nullptr);
  }
  HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) override {
    if (parameters == nullptr) return E_INVALIDARG;
    return PresentFrame(sync, flags, parameters);
  }

  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override {
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    if (((description.Flags ^ flags) & (DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)) != 0) {
      return DXGI_ERROR_INVALID_CALL;
    }
    for (size_t index = (sdr_storage != nullptr ? 1 : 0); index < application_buffers.size(); ++index) {
      const auto& texture = application_buffers[index].texture;
      if (texture == nullptr) continue;
      texture->AddRef();
      if (texture->Release() != 1) return DXGI_ERROR_INVALID_CALL;
    }
    auto requested = description;
    if (count != 0) requested.BufferCount = count;
    requested.Width = width;
    requested.Height = height;
    if (format != DXGI_FORMAT_UNKNOWN) requested.Format = format;
    requested.Flags = flags;
    if (!ResolveExtent(&requested)) return DXGI_ERROR_INVALID_CALL;
    auto output = physical_description;
    output.Width = requested.Width;
    output.Height = requested.Height;
    if (!ResolveOutputExtent(&output)) return DXGI_ERROR_INVALID_CALL;
    output.BufferCount = std::max(2u, requested.BufferCount);
    if (resize_route.begin != nullptr && requested.BufferCount == description.BufferCount) {
      // ReShade can forward a zero buffer count as the current application
      // count. The managed presenter may have a different physical count.
      DXGI_SWAP_CHAIN_DESC1 live_output{};
      if (const auto observed = physical->GetDesc1(&live_output); FAILED(observed)) return observed;
      output.BufferCount = live_output.BufferCount;
    }
    // A managed resize that keeps the live ring is validated by its current
    // writer. The private count can describe a retired SDK proxy's ring.
    const bool preserves_managed_ring = begin_explicit_resize_dx11 != nullptr && resize_route.begin != nullptr
                                        && requested.BufferCount == description.BufferCount;
    if (!preserves_managed_ring && !SupportsResizeBufferCount(physical.Get(), output.BufferCount)) {
      return DXGI_ERROR_INVALID_CALL;
    }
    output.Flags = requested.Flags & ~DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE;
    output.Format = requested.Format;
    if (output.Format == DXGI_FORMAT_B8G8R8A8_UNORM || output.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
        || output.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
      output.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    const bool retain_shared_scenes = requested.Width == description.Width && requested.Height == description.Height
                                      && output.Width == physical_description.Width
                                      && output.Height == physical_description.Height && output.Format == physical_description.Format;
    resizing = true;
    display_cadence.ClearAccepted();
    lock.unlock();
    bool managed_resize_started = false;
    bool resize_preserves_retry = false;
    const auto finish = [&](int*) {
      if (managed_resize_started) {
        RecoverWindow();
      }
      {
        std::unique_lock finish_lock(frame_mutex);
        resizing = false;
      }
      frame_condition.notify_all();
    };
    int resize_token = 0;
    const auto resize_scope = std::unique_ptr<int, decltype(finish)>(&resize_token, finish);

    // The physical owner cannot be rolled back reliably after it accepts a
    // resize. First make all app-side allocations for the same final extent.
    BufferAllocation next;
    auto result = AllocateBuffers(requested, output, retain_shared_scenes, &next);
    if (FAILED(result)) return result;

    if (resize_route.begin != nullptr) {
      // A busy owner has not entered Resize. Keep its original pending
      // request and application texture intact if it declines this call.
      const auto begin = BeginWindowChange(true, begin_explicit_resize_dx11);
      if (FAILED(begin)) return begin;
      managed_resize_started = true;
      resize_preserves_retry = begin == standalone_xefg_output::RESIZE_PRESERVES_RETRY;
    } else if (const auto drained = WaitForCopies(); FAILED(drained)) {
      return drained;
    }
    ComPtr<ID3D11Texture2D> old_color;
    if (sdr_storage != nullptr) {
      // Native DXGI is the authority for indirect view references. If it
      // accepts this probe, the old pixels can outlive the old COM allocation.
      // One temporary snapshot, only during Resize, keeps a real driver's
      // later refusal from replacing the current drawable image with zeros.
      auto& texture = application_buffers[0].texture;
      D3D11_TEXTURE2D_DESC snapshot{};
      texture->GetDesc(&snapshot);
      snapshot.BindFlags = 0;
      snapshot.MiscFlags = 0;
      result = device11->CreateTexture2D(&snapshot, nullptr, &old_color);
      if (FAILED(result)) return result;
      CopyUnpredicated(old_color.Get(), texture.Get());
      texture.Reset();
      result = sdr_storage->ResizeBuffers(0, description.Width, description.Height, DXGI_FORMAT_UNKNOWN, 0);
      const auto reacquire = sdr_storage->GetBuffer(0, IID_PPV_ARGS(&texture));
      if (resize_preserves_retry && pending) {
        pending_source.application_color = texture.Get();
      }
      if (FAILED(result)) return result;
      if (FAILED(reacquire)) return reacquire;
    }

    const auto begin = (managed_resize_started ? S_OK : BeginWindowChange());
    if (SUCCEEDED(begin) && frame_latency_bridge) {
      frame_latency_bridge->BeginResize();
    }
    if (FAILED(begin)) {
      result = begin;
    } else if (resize_route.resize != nullptr) {
      result = resize_route.resize(window_owner, output.BufferCount, output.Width, output.Height, output.Format, output.Flags);
    } else {
      result = physical->ResizeBuffers(output.BufferCount, output.Width, output.Height, output.Format, output.Flags);
    }
    lock.lock();
    if (SUCCEEDED(result) || !resize_preserves_retry) ClearApplicationAttempt();
    if (SUCCEEDED(result)) {
      if (default_video_color_space && requested.Format != description.Format) {
        color_space = requested.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                                                                       : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
      }
      description = requested;
      physical_description = output;
      AdoptBuffers(std::move(next), retain_shared_scenes);
      ++generation;
      display_cadence.ClearAccepted();
      application_sequence = 0;
      application_attempt = 1;
    } else if (old_color != nullptr) {
      // No application references survived the native probe, but its extent
      // and content still belong to the original physical window on failure.
      CopyUnpredicated(application_buffers[0].texture.Get(), old_color.Get());
      if (!resize_preserves_retry) {
        ++generation;
        display_cadence.ClearAccepted();
      }
    }
    if (SUCCEEDED(begin) && frame_latency_bridge) {
      frame_latency_bridge->EndResize(physical.Get(), result == S_OK);
    }
    lock.unlock();
    if (FAILED(begin)) return begin;
    // The physical Resize result is final. Present retries any pending window recovery.
    managed_resize_started = false;
    RecoverWindow();
    return result;
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                           const UINT* nodes, IUnknown* const* queues) override {
    if (nodes != nullptr || queues != nullptr) return DXGI_ERROR_UNSUPPORTED;
    return ResizeBuffers(count, width, height, format, flags);
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE value) override {
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    const auto apply_color_space = [&] {
      const auto result = output_change.set_color_space != nullptr ? output_change.set_color_space(window_owner, value)
                                                                   : physical->SetColorSpace1(value);
      if (SUCCEEDED(result)) default_video_color_space = false;
      return result;
    };
    if (value == color_space) {
      if (const auto recovery = RecoverWindow(); FAILED(recovery)) return recovery;
      return apply_color_space();
    }
    const auto begin = BeginWindowChange(output_change.set_color_space != nullptr);
    if (FAILED(begin)) {
      if (begin_resize_failed) ClearApplicationAttempt();
      return begin;
    }
    ClearApplicationAttempt();
    const auto result = apply_color_space();
    if (SUCCEEDED(result)) {
      color_space = value;
      ++generation;
      display_cadence.ClearAccepted();
      application_sequence = 0;
      application_attempt = 1;
    }
    const auto recovery = RecoverWindow();
    return FAILED(result) ? result : FAILED(recovery) ? recovery : result;
  }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* output) override {
    const ComPtr<IDXGISwapChain4> lifetime(this);
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    if (changing_to_fullscreen.has_value()) return DXGI_STATUS_MODE_CHANGE_IN_PROGRESS;
    if (resize_route.begin != nullptr && !end_resize_pending && !enabled && output == nullptr) {
      auto* control = OutputControl();
      BOOL current_fullscreen = TRUE;
      if (control->GetFullscreenState(&current_fullscreen, nullptr) == S_OK && !current_fullscreen) {
        // A repeated windowed request does not change the layout. Keep the
        // receiver, pending application attempt and frame history together.
        const auto result = control->SetFullscreenState(FALSE, nullptr);
        if (result == S_OK) fullscreen.Windowed = TRUE;
        return result;
      }
    }
    const auto begin = BeginWindowChange();
    if (FAILED(begin)) {
      if (begin_resize_failed) ClearApplicationAttempt();
      return begin;
    }
    ClearApplicationAttempt();
    const auto chain = physical;
    if (xefg_handoff.select_base == nullptr) {
      changing_to_fullscreen = enabled != FALSE;
      lock.unlock();
    }
    const auto result = chain->SetFullscreenState(enabled, output);
    if (!lock.owns_lock()) {
      lock.lock();
      frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
      changing_to_fullscreen.reset();
    }
    if (SUCCEEDED(result)) {
      if (result == S_OK) fullscreen.Windowed = !enabled;
      if (nvidia_vfg_output || video != nullptr) {
        BOOL exclusive = FALSE;
        if (chain->GetFullscreenState(&exclusive, nullptr) == S_OK) {
          fullscreen.Windowed = !exclusive;
        }
      }
      ++generation;
      display_cadence.ClearAccepted();
    }
    const auto recovery = RecoverWindow();
    return FAILED(result) ? result : FAILED(recovery) ? recovery : result;
  }
  // The active control can be borrowed only while Present and resize are excluded.
  IDXGISwapChain4* OutputControl() noexcept {
    auto* control = (xefg_handoff.output_control != nullptr ? xefg_handoff.output_control(window_owner) : nullptr);
    return (control != nullptr ? control : physical.Get());
  }

  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* value) override {
    if (value == nullptr) return E_INVALIDARG;
    const ComPtr<IDXGISwapChain4> lifetime(this);
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    auto target = *value;
    if (video != nullptr && changing_to_fullscreen.value_or(!fullscreen.Windowed) && target.Width != 0 && target.Height != 0) {
      const auto size = video->Destination(window_handle, {target.Width, target.Height}, false);
      if (size.width == 0 || size.height == 0) return DXGI_ERROR_INVALID_CALL;
      target.Width = size.width;
      target.Height = size.height;
    }
    if (target.Format != DXGI_FORMAT_UNKNOWN) {
      target.Format = physical_description.Format;
    }
    // Direct DXGI can synchronously send WM_SIZE to the application, which
    // can re-enter GetDesc or ResizeBuffers. A borrowed XeFG control stays locked.
    const auto chain = physical;
    const bool direct = xefg_handoff.output_control == nullptr;
    if (direct) lock.unlock();
    const auto result = (direct ? chain.Get() : OutputControl())->ResizeTarget(&target);
    if (SUCCEEDED(result)) {
      if (direct) lock.lock();
      fullscreen.RefreshRate = target.RefreshRate;
      fullscreen.ScanlineOrdering = target.ScanlineOrdering;
      fullscreen.Scaling = target.Scaling;
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override { return physical->SetPrivateData(name, size, data); }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* value) override { return physical->SetPrivateDataInterface(name, value); }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
    if (video != nullptr && name == VIDEO_OUTPUT_DXGI) return ReadVideoProperty(size, data, 1u);
    if (video != nullptr && name == VIDEO_HOST_COLOR_DXGI) {
      return ReadVideoProperty(size, data, VideoHostColorDxgi{.queue = context11.Get(),
          .run = +[](IDXGISwapChain4* owner, ApplicationFrameIdentityDxgi frame, IUnknown* color) noexcept {
            return static_cast<Frontend*>(owner)->RunHostVideo(frame, color);
          }});
    }
    const bool retry_identity = nvidia_vfg_output && name == NVIDIA_VFG_RETRY_DXGI;
    if (!retry_identity && name != APPLICATION_FRAME_IDENTITY_DXGI) return physical->GetPrivateData(name, size, data);
    std::shared_lock lock(frame_mutex);
    if (retry_identity && !nvidia_vfg_retry) return DXGI_ERROR_NOT_FOUND;
    if (size == nullptr) return E_INVALIDARG;
    const auto capacity = *size;
    *size = sizeof(ApplicationFrameIdentityDxgi);
    if (data == nullptr) return S_OK;
    if (capacity < *size) return DXGI_ERROR_MORE_DATA;
    const ApplicationFrameIdentityDxgi identity{.buffer_generation = generation, .application_attempt = application_attempt};
    std::memcpy(data, &identity, sizeof(identity));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return physical->GetParent(iid, value); }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** output) override { return physical->GetFullscreenState(enabled, output); }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** value) override { return physical->GetContainingOutput(value); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* value) override { return physical->GetFrameStatistics(value); }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override { return physical->GetLastPresentCount(value); }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* value) override { return physical->GetFullscreenDesc(value); }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* value) override { return physical->GetHwnd(value); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return physical->GetCoreWindow(iid, value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return physical->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** value) override { return physical->GetRestrictToOutput(value); }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* value) override {
    if (xefg_handoff.output_control == nullptr) return physical->SetBackgroundColor(value);
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    return OutputControl()->SetBackgroundColor(value);
  }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* value) override { return physical->GetBackgroundColor(value); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION value) override {
    if (xefg_handoff.output_control == nullptr) return physical->SetRotation(value);
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    return OutputControl()->SetRotation(value);
  }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* value) override { return physical->GetRotation(value); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override {
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    if (video != nullptr) {
      if (width == 0 || height == 0 || width > description.Width || height > description.Height) return DXGI_ERROR_INVALID_CALL;
      width = VideoSourceDimension(width, description.Width, physical_description.Width);
      height = VideoSourceDimension(height, description.Height, physical_description.Height);
    }
    UINT old_width = 0, old_height = 0;
    physical->GetSourceSize(&old_width, &old_height);
    const auto result = OutputControl()->SetSourceSize(width, height);
    if (SUCCEEDED(result) && (width != old_width || height != old_height)) {
      window_functions.disable(window_owner);
      if (!pending) ++application_attempt;
      ClearApplicationAttempt();
      if (video != nullptr) {
        ++generation;
        display_cadence.ClearAccepted();
      }
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override {
    if (video == nullptr) return physical->GetSourceSize(width, height);
    std::shared_lock lock(frame_mutex);
    const auto result = physical->GetSourceSize(width, height);
    if (SUCCEEDED(result)) {
      if (width != nullptr) *width = VideoSourceDimension(*width, physical_description.Width, description.Width);
      if (height != nullptr) *height = VideoSourceDimension(*height, physical_description.Height, description.Height);
    }
    return result;
  }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override {
    std::shared_lock lock(frame_mutex);
    if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0) return DXGI_ERROR_INVALID_CALL;
    if (application_latency_chain != nullptr) return application_latency_chain->SetMaximumFrameLatency(value);
    if (frame_latency_bridge) return frame_latency_bridge->SetMaximumLatency(physical.Get(), value);
    return physical->SetMaximumFrameLatency(value);
  }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override {
    std::shared_lock lock(frame_mutex);
    if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0) return DXGI_ERROR_INVALID_CALL;
    if (application_latency_chain != nullptr) return application_latency_chain->GetMaximumFrameLatency(value);
    return physical->GetMaximumFrameLatency(value);
  }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
    std::shared_lock lock(frame_mutex);
    if ((description.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0) return nullptr;
    if (application_latency_chain != nullptr) return application_latency_chain->GetFrameLatencyWaitableObject();
    if (frame_latency_bridge) return frame_latency_bridge->Get(physical.Get());
    return physical->GetFrameLatencyWaitableObject();
  }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* value) override {
    if (xefg_handoff.output_control == nullptr) return physical->SetMatrixTransform(value);
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    return OutputControl()->SetMatrixTransform(value);
  }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* value) override { return physical->GetMatrixTransform(value); }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override { return physical->CheckColorSpaceSupport(space, flags); }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* value) override {
    if (!nvidia_vfg_output && xefg_handoff.output_control == nullptr) return physical->SetHDRMetaData(type, size, value);
    std::unique_lock lock(frame_mutex);
    frame_condition.wait(lock, [&] { return !frame_active && !resizing; });
    return OutputControl()->SetHDRMetaData(type, size, value);
  }
};

inline WindowResult CreateConfiguredFrontend(const CreateFrontendDx11* information, const WindowFunctionsDx12* functions,
                                             PrepareDx11FrameWithReceipt prepare_with_receipt, void** owner,
                                             IDXGISwapChain4** output, bool require_nvidia_vfg, bool metadata_prepare = false) noexcept {
  if (functions == nullptr || functions->create == nullptr || functions->prepare == nullptr
      || functions->disable == nullptr || functions->observe_present == nullptr
      || functions->begin_resize == nullptr || functions->end_resize == nullptr
      || functions->destroy == nullptr || functions->present == nullptr
      || (require_nvidia_vfg && functions->query == nullptr)) return WindowResult::INVALID_INPUT;
  if (information == nullptr || owner == nullptr || output == nullptr
      || (information->abi_version != WINDOW_ABI_VERSION
          && (information->abi_version != VIDEO_FRONTEND_ABI_VERSION || information->video == nullptr || functions->query == nullptr))
      || information->application_device == nullptr || information->bridge_device == nullptr
      || information->window.queue == nullptr || information->window.description == nullptr
      || information->window.window == nullptr || information->window.factory == nullptr
      || information->window.library_path == nullptr) return WindowResult::INVALID_INPUT;
  *owner = nullptr;
  *output = nullptr;
  try {
    auto frontend = std::make_unique<Frontend>(*information, *functions, prepare_with_receipt, require_nvidia_vfg, metadata_prepare);
    if (FAILED(frontend->initialization)) return frontend->creation_failure;
    *output = frontend.release();
    *owner = *output;
    return WindowResult::READY;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

}  // namespace renodx::addons::dlss5::temporal_backend::dx11_frontend

extern "C" __declspec(dllexport) void NexusTemporalSupportsXeFGHandoffDx11() noexcept {}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateNvidiaVfgFrontendDx11(
    const renodx::addons::dlss5::temporal_backend::CreateFrontendDx11* information,
    const renodx::addons::dlss5::temporal_backend::WindowFunctionsDx12* functions,
    renodx::addons::dlss5::temporal_backend::PrepareDx11FrameWithReceipt prepare_with_receipt,
    void** owner, IDXGISwapChain4** output) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  return dx11_frontend::CreateConfiguredFrontend(information, functions, prepare_with_receipt, owner, output, true);
}

// The metadata callback must not submit GPU work or wait for the closed base.
// The VFG owner may read final_color and its layer during Prepare. It reads
// complete_base during Present, after that resource's own producer wait.
extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateNvidiaVfgMetadataFrontendDx11(
    const renodx::addons::dlss5::temporal_backend::CreateFrontendDx11* information,
    const renodx::addons::dlss5::temporal_backend::WindowFunctionsDx12* functions,
    renodx::addons::dlss5::temporal_backend::PrepareDx11FrameWithReceipt prepare_metadata,
    void** owner, IDXGISwapChain4** output) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (prepare_metadata == nullptr) return WindowResult::INVALID_INPUT;
  return dx11_frontend::CreateConfiguredFrontend(information, functions, prepare_metadata, owner, output, true, true);
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateConfiguredFrontendWithReceiptDx11(
    const renodx::addons::dlss5::temporal_backend::CreateFrontendDx11* information,
    const renodx::addons::dlss5::temporal_backend::WindowFunctionsDx12* functions,
    renodx::addons::dlss5::temporal_backend::PrepareDx11FrameWithReceipt prepare_with_receipt,
    void** owner, IDXGISwapChain4** output) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  return dx11_frontend::CreateConfiguredFrontend(information, functions, prepare_with_receipt, owner, output, false);
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateConfiguredFrontendDx11(
    const renodx::addons::dlss5::temporal_backend::CreateFrontendDx11* information,
    const renodx::addons::dlss5::temporal_backend::WindowFunctionsDx12* functions,
    void** owner, IDXGISwapChain4** output) noexcept {
  return NexusTemporalCreateConfiguredFrontendWithReceiptDx11(information, functions, nullptr, owner, output);
}

extern "C" __declspec(dllexport) renodx::addons::dlss5::temporal_backend::WindowResult NexusTemporalCreateFrontendDx11(
    const renodx::addons::dlss5::temporal_backend::CreateFrontendDx11* information,
    void** owner, IDXGISwapChain4** output) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  const WindowFunctionsDx12 functions{.create = &NexusTemporalCreateWindowDx12,
                                     .prepare = &NexusTemporalPrepareWindowDx12,
                                     .disable = &NexusTemporalDisableWindowDx12,
                                     .observe_present = &NexusTemporalObserveWindowPresentDx12,
                                     .begin_resize = &NexusTemporalBeginWindowResizeDx12,
                                     .end_resize = &NexusTemporalEndWindowResizeDx12,
                                     .query = &NexusTemporalQueryWindowDx12,
                                     .destroy = &NexusTemporalDestroyWindowDx12,
                                     .present = &NexusTemporalPresentWindowDx12};
  return NexusTemporalCreateConfiguredFrontendDx11(information, &functions, owner, output);
}
extern "C" __declspec(dllexport) void NexusTemporalConfigureFrontendDx11(void* owner,
                                                                         const renodx::addons::dlss5::temporal_backend::Dx11Callbacks* callbacks) noexcept {
  if (owner == nullptr || callbacks == nullptr) return;
  static_cast<renodx::addons::dlss5::temporal_backend::dx11_frontend::Frontend*>(owner)->ConfigureCallbacks(*callbacks);
}

extern "C" __declspec(dllexport) void NexusTemporalClearFrontendDx11Callbacks(void* owner) noexcept {
  if (owner == nullptr) return;
  static_cast<renodx::addons::dlss5::temporal_backend::dx11_frontend::Frontend*>(owner)->ConfigureCallbacks({});
}

extern "C" __declspec(dllexport) void NexusTemporalClearAllFrontendsDx11(const void* expected_context) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  std::shared_lock lock(frontends_mutex);
  for (const auto& [frontend, registration] : frontends) {
    if (registration->Replace({}, expected_context)) {
      static_cast<Frontend*>(const_cast<IDXGISwapChain4*>(frontend))->ClearAcceptedOutput();
    }
  }
}

extern "C" __declspec(dllexport) uint32_t NexusTemporalActiveFrontendsDx11() noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  std::shared_lock lock(frontends_mutex);
  return static_cast<uint32_t>(frontends.size());
}

extern "C" __declspec(dllexport) bool NexusTemporalOwnsFrontendDx11(const IDXGISwapChain4* frontend) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  std::shared_lock lock(frontends_mutex);
  return frontends.contains(frontend);
}

extern "C" __declspec(dllexport) bool NexusTemporalCapturePreEffectsFrontendDx11(IDXGISwapChain4* frontend) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  try {
    if (!NexusTemporalOwnsFrontendDx11(frontend)) return false;
    return static_cast<Frontend*>(frontend)->CapturePreEffects();
  } catch (...) {
    return false;
  }
}

extern "C" __declspec(dllexport) bool NexusTemporalCapturePreEffectsWithReaderDx11(
    IDXGISwapChain4* frontend, renodx::addons::dlss5::temporal_backend::Dx11PreEffectsReader reader,
    void* context) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  if (frontend == nullptr || reader == nullptr) return false;
  try {
    Microsoft::WRL::ComPtr<Frontend> owner;
    {
      std::shared_lock lock(frontends_mutex);
      if (!frontends.contains(frontend)) return false;
      owner = static_cast<Frontend*>(frontend);
    }
    return owner->CapturePreEffects(reader, context);
  } catch (...) {
    return false;
  }
}

extern "C" __declspec(dllexport) bool NexusTemporalObserveHostGuiFrontendDx11(
    IDXGISwapChain4* frontend, DXGI_COLOR_SPACE_TYPE* domain) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  if (frontend == nullptr) return false;
  try {
    Microsoft::WRL::ComPtr<Frontend> owner;
    {
      std::shared_lock lock(frontends_mutex);
      if (!frontends.contains(frontend)) return false;
      owner = static_cast<Frontend*>(frontend);
    }
    return owner->ObserveHostGui(domain);
  } catch (...) {
    return false;
  }
}

extern "C" __declspec(dllexport) bool NexusTemporalCaptureHostGuiWithDeviceIdentityFrontendDx11(
    IDXGISwapChain4* frontend, ID3D11Texture2D* scene, ID3D11Texture2D* layer,
    renodx::addons::dlss5::temporal_backend::HostGuiDeviceIdentityDx11 identify_device) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend::dx11_frontend;
  if (frontend == nullptr) return false;
  try {
    Microsoft::WRL::ComPtr<Frontend> owner;
    {
      std::shared_lock lock(frontends_mutex);
      if (!frontends.contains(frontend)) return false;
      owner = static_cast<Frontend*>(frontend);
    }
    return owner->CaptureHostGui(scene, layer, identify_device);
  } catch (...) {
    return false;
  }
}
extern "C" __declspec(dllexport) bool NexusTemporalCaptureHostGuiFrontendDx11(
    IDXGISwapChain4* frontend, ID3D11Texture2D* scene, ID3D11Texture2D* layer) noexcept {
  return NexusTemporalCaptureHostGuiWithDeviceIdentityFrontendDx11(frontend, scene, layer, nullptr);
}

#if defined(NR_NEXUS_DEV_CONTROL)
extern "C" __declspec(dllexport) void NexusTemporalMarkDx11GuiComposite(
    IDXGISwapChain4* frontend, ID3D11DeviceContext* context, bool begin) noexcept {
  using namespace renodx::addons::dlss5::temporal_backend;
  if (!xefg_stage_timing::Enabled()) return;
  try {
    Microsoft::WRL::ComPtr<dx11_frontend::Frontend> owner;
    {
      std::shared_lock lock(dx11_frontend::frontends_mutex);
      if (!dx11_frontend::frontends.contains(frontend)) return;
      owner = static_cast<dx11_frontend::Frontend*>(frontend);
    }
    owner->MarkHostGuiComposite(context, begin);
  } catch (...) {
  }
}
#endif
