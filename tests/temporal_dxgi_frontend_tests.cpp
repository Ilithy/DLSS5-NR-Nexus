/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d12sdklayers.h>
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
#include "../temporal/fg_dx12.hpp"
#define NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT 1
#include "../temporal_dxgi.hpp"
#include "d3d12_test_gpu.hpp"
#include "temporal_vfg_frontend_fixture.hpp"

namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
namespace backend = renodx::addons::dlss5::temporal_backend;
namespace detours = renodx::addons::dlss5::detour_guard;
using Microsoft::WRL::ComPtr;

using SdkPresent = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, UINT, UINT);
inline SdkPresent sdk_present = nullptr;
inline IDXGISwapChain4* sdk_chain = nullptr;  // Owned by the active test frontend.
inline detours::Record sdk_present_record;
inline std::atomic<HRESULT> inject_result{S_OK};
inline std::atomic_uint32_t physical_tests{0};
inline std::atomic_bool mock_overlapping_test{false};
inline UINT last_physical_sync = 0, last_physical_flags = 0;
inline bool sdk_discontinuity = false;
inline bool fail_next_end_resize = false;
inline uint32_t end_resize_calls = 0;
struct PresentOverlap {
  std::promise<void> formal_entered;
  std::future<void> test_finished;
  bool completed_in_present = false;
};
inline PresentOverlap* present_overlap = nullptr;

HRESULT STDMETHODCALLTYPE OverridePresent(IDXGISwapChain4* chain, UINT sync, UINT flags) {
  if (chain != sdk_chain) return sdk_present(chain, sync, flags);
  if ((flags & DXGI_PRESENT_TEST) != 0) {
    ++physical_tests;
    if (mock_overlapping_test) return S_OK;
    return sdk_present(chain, sync, flags);
  }
  last_physical_sync = sync;
  last_physical_flags = flags;
  if (const auto result = inject_result.exchange(S_OK); result != S_OK) {
    if (present_overlap != nullptr) {
      present_overlap->formal_entered.set_value();
      present_overlap->completed_in_present =
          present_overlap->test_finished.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    }
    return result;
  }
  return sdk_present(chain, sync, flags);
}
backend::WindowResult EndResize(void* owner, DXGI_COLOR_SPACE_TYPE color_space) noexcept {
  ++end_resize_calls;
  if (std::exchange(fail_next_end_resize, false)) return backend::WindowResult::FAILED;
  return NexusTemporalEndWindowResizeDx12(owner, color_space);
}

using QueueSignal = HRESULT(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, ID3D12Fence*, UINT64);
inline QueueSignal queue_signal = nullptr;
inline detours::Record queue_signal_record;
struct SignalFailure {
  ID3D12CommandQueue* queue = nullptr;
  DWORD thread = 0;
  ComPtr<ID3D12Fence> missed_fence;
  UINT64 missed_value = 0;
  HRESULT repair_result = E_PENDING;
};
inline std::atomic<SignalFailure*> signal_failure{nullptr};

HRESULT STDMETHODCALLTYPE OverrideSignal(ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value) {
  auto* fault = signal_failure.load();
  if (fault == nullptr || queue != fault->queue || GetCurrentThreadId() != fault->thread) {
    return queue_signal(queue, fence, value);
  }
  if (fault->missed_fence == nullptr) {
    fault->missed_fence = fence;
    fault->missed_value = value;
    return E_ACCESSDENIED;
  }
  const auto result = queue_signal(queue, fence, value);
  if (fence == fault->missed_fence.Get() && value == fault->missed_value) {
    fault->repair_result = result;
  }
  return result;
}
backend::WindowResult CreateSdkWindow(const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
  const auto result = NexusTemporalCreateWindowDx12(info, owner, output);
  if (result == backend::WindowResult::READY) {
    sdk_chain = *output;
    sdk_present = reinterpret_cast<SdkPresent>((*reinterpret_cast<void***>(*output))[8]);
    const std::array hooks{renodx::addons::dlss5::detour_guard::Hook{"test SDK Present retry", reinterpret_cast<void**>(&sdk_present), reinterpret_cast<void*>(&OverridePresent), &sdk_present_record}};
    size_t failed = 0;
    if (renodx::addons::dlss5::detour_guard::AttachAll(hooks, &failed) != 1) return backend::WindowResult::FAILED;
  }
  return result;
}
void DestroyWindowOwner(void* owner) noexcept {
  renodx::addons::dlss5::detour_guard::Detach({"test SDK Present retry", reinterpret_cast<void**>(&sdk_present), reinterpret_cast<void*>(&OverridePresent), &sdk_present_record});
  sdk_chain = nullptr;
  NexusTemporalDestroyWindowDx12(owner);
}
inline dxgi::FactoryCreateHwnd host_native_create = nullptr;
inline uint32_t host_creations = 0;
HRESULT STDMETHODCALLTYPE HostCreate(IDXGIFactory2* factory, IUnknown* device, HWND window,
                                     const DXGI_SWAP_CHAIN_DESC1* description, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                     IDXGIOutput* restrict_output, IDXGISwapChain1** output) {
  ++host_creations;
  auto modified = *description;
  modified.Width = 256;
  return host_native_create(factory, device, window, &modified, fullscreen, restrict_output, output);
}
struct HostVtableSlot {
  void** slot = nullptr;
  void* original = nullptr;
  explicit HostVtableSlot(IDXGIFactory2* factory) {
    slot = *reinterpret_cast<void***>(factory) + 15;
    original = *slot;
    host_native_create = reinterpret_cast<dxgi::FactoryCreateHwnd>(original);
    DWORD protection = 0;
    d3d12_test::Check(VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection) != FALSE, "test host vtable write protection");
    *slot = reinterpret_cast<void*>(&HostCreate);
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), protection, &ignored);
  }
  ~HostVtableSlot() {
    if (*slot != reinterpret_cast<void*>(&HostCreate)) return;
    DWORD protection = 0;
    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection)) {
      *slot = original;
      DWORD ignored = 0;
      VirtualProtect(slot, sizeof(void*), protection, &ignored);
    }
  }
};

struct TestState {
  d3d12_test::Gpu* gpu = nullptr;
  std::wstring library;
  uint32_t factory_calls = 0, preparations = 0, submissions = 0, generated = 0;
  bool intercept = false, fg = false, last_present_identity = false;
  void* frontend_owner = nullptr;
  ComPtr<ID3D12Resource> motion, depth;
  std::vector<uint8_t> last_closed, last_presentation;
  uint64_t last_generation = 0, last_attempt = 0, submitted_attempt = 0;
  bool last_do_not_wait = false, submitted_regions = false;
  RECT submitted_dirty{}, submitted_scroll{};
  POINT submitted_offset{};
  DXGI_COLOR_SPACE_TYPE last_color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
};

bool Prepare(const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void* context) noexcept {
  auto* state = static_cast<TestState*>(context);
  try {
    ++state->preparations;
    state->last_generation = source->buffer_generation;
    state->last_attempt = source->application_attempt;
    state->last_do_not_wait = frame->do_not_wait;
    state->last_color_space = source->color_space;
    ComPtr<ID3D12Resource> placed;
    state->last_present_identity = sdk_chain != nullptr
        && SUCCEEDED(sdk_chain->GetBuffer(sdk_chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&placed)))
        && placed.Get() == frame->final_color && placed.Get() == frame->complete_base
        && frame->color_state == D3D12_RESOURCE_STATE_PRESENT
        && frame->producer_fence == source->producer_fence && frame->producer_value == source->producer_value
        && source->producer_fence != nullptr && source->producer_value != 0;
    auto transfer = state->gpu->CreateTextureTransfer(source->closed_color);
    state->gpu->Transition(source->closed_color, source->color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    state->gpu->RecordTextureReadback(source->closed_color, transfer);
    state->gpu->Transition(source->closed_color, D3D12_RESOURCE_STATE_COPY_SOURCE, source->color_state);
    auto presentation = state->gpu->CreateTextureTransfer(frame->final_color);
    state->gpu->Transition(frame->final_color, frame->color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    state->gpu->RecordTextureReadback(frame->final_color, presentation);
    state->gpu->Transition(frame->final_color, D3D12_RESOURCE_STATE_COPY_SOURCE, frame->color_state);
    state->gpu->Submit();
    state->last_closed = state->gpu->ReadTexture(transfer);
    state->last_presentation = state->gpu->ReadTexture(presentation);
    frame->source_epoch = source->buffer_generation;
    frame->source_sequence = source->application_attempt;
    frame->color_version = source->application_attempt;
    frame->motion = state->motion.Get();
    frame->depth = state->depth.Get();
    frame->motion_scale_x = 256.f;
    frame->motion_scale_y = 128.f;
    frame->frame_time_ms = 16.666667f;
    frame->source_time_ns = static_cast<int64_t>(source->application_attempt) * 16666667;
    frame->enabled = state->fg;
    return state->fg;
  } catch (...) {
    return false;
  }
}
void Submitted(const dxgi::Dx12SourceFrame* source, const backend::WindowReceiptDx12* receipt, HRESULT, void* context) noexcept {
  auto* state = static_cast<TestState*>(context);
  ++state->submissions;
  if (receipt->generation_scheduled) ++state->generated;
  state->submitted_attempt = source->application_attempt;
  const auto* regions = source->presentation_parameters;
  state->submitted_regions = regions != nullptr && regions->DirtyRectsCount == 1
                             && regions->pScrollRect != nullptr && regions->pScrollOffset != nullptr;
  if (state->submitted_regions) {
    state->submitted_dirty = regions->pDirtyRects[0];
    state->submitted_scroll = *regions->pScrollRect;
    state->submitted_offset = *regions->pScrollOffset;
  }
}
HRESULT Create(const dxgi::FactoryRequest* request, IDXGISwapChain4** output, void* context) noexcept {
  auto* state = static_cast<TestState*>(context);
  ++state->factory_calls;
  if (!state->intercept) return S_FALSE;
  ComPtr<ID3D12CommandQueue> queue;
  if (FAILED(request->device_or_queue->QueryInterface(IID_PPV_ARGS(&queue)))) return S_FALSE;
  const dxgi::CreateFrontendDx12 create{
      .window = {.queue = queue.Get(), .factory = request->factory, .window = request->window, .description = request->description, .fullscreen = request->fullscreen, .library_path = state->library.c_str()},
      .functions = {.create = &CreateSdkWindow,
                    .prepare = +[](void* owner, const backend::WindowFrameDx12* frame,
                                   backend::WindowReceiptDx12* receipt) noexcept {
                      sdk_discontinuity = frame->discontinuity;
                      return NexusTemporalPrepareWindowDx12(owner, frame, receipt);
                    }, .disable = &NexusTemporalDisableWindowDx12, .observe_present = &NexusTemporalObserveWindowPresentDx12, .begin_resize = &NexusTemporalBeginWindowResizeDx12, .end_resize = &EndResize, .query = &NexusTemporalQueryWindowDx12, .destroy = &DestroyWindowOwner, .present = &NexusTemporalPresentWindowDx12},
      .callbacks = {.prepare = &Prepare, .submitted = &Submitted, .context = state}};
  const auto result = NexusTemporalCreateFrontendDx12(&create, &state->frontend_owner, output);
  return (result == backend::WindowResult::READY ? S_OK : E_FAIL);
}

void RunNvidiaVfgFrontend() {
  d3d12_test::Gpu gpu(false, 64, 64);
  const auto window = CreateWindowExW(0, L"STATIC", L"Nexus VFG frontend fixture", WS_OVERLAPPEDWINDOW,
                                     CW_USEDEFAULT, CW_USEDEFAULT, 96, 104, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  d3d12_test::Check(window != nullptr, "VFG fixture window");
  const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window_owner(window, &DestroyWindow);
  ShowWindow(window, SW_SHOWNOACTIVATE);
  using d3d12_test::Check;
  const DXGI_SWAP_CHAIN_DESC1 desc{.Width = 64, .Height = 64, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
      .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  temporal_vfg_frontend_test::FrontendFixture fixture(gpu, window, desc);
  auto& app = fixture.application;
  auto& physical = fixture.physical;
  const std::unique_ptr<void, decltype(&CloseHandle)> cached_waitable(app->GetFrameLatencyWaitableObject(), &CloseHandle);
  UINT latency = 0;
  Check(cached_waitable != nullptr && app->SetMaximumFrameLatency(3) == S_OK
          && physical->GetMaximumFrameLatency(&latency) == S_OK && latency == 3
          && WaitForSingleObject(cached_waitable.get(), 3000) == WAIT_OBJECT_0,
        "VFG proxies the physical waitable and latency controls");
  const auto pixels = [](std::array<uint8_t, 4> rgba) {
    std::vector<uint8_t> image(64 * 64 * rgba.size());
    for (size_t offset = 0; offset < image.size(); offset += rgba.size()) {
      std::copy(rgba.begin(), rgba.end(), image.begin() + offset);
    }
    return image;
  };
  const auto first = pixels({0x17, 0x31, 0xd2, 0xff});
  const auto second = pixels({0xce, 0x34, 0x25, 0xff});
  const auto generated = pixels({0x91, 0xb8, 0x27, 0xff});
  const auto clean = pixels({0x51, 0x84, 0x19, 0xff});
  auto original = fixture.ApplicationBuffer(0);
  Check(original->GetDesc().Format == desc.Format, "VFG app preserves true BGRA");
  fixture.Upload(original.Get(), first);
  const auto initial = fixture.Identity();
  Check(app->Present(0, DXGI_PRESENT_ALLOW_TEARING) == DXGI_ERROR_INVALID_CALL && fixture.prepares == 0
            && fixture.Identity() == initial && app->GetCurrentBackBufferIndex() == 0,
        "VFG rejects tearing without swap-chain support before accepting B");
  Check(app->Present(0, DXGI_PRESENT_TEST) == S_OK && fixture.tests == 1 && fixture.prepares == 0
            && fixture.Identity() == initial && app->GetCurrentBackBufferIndex() == 0,
        "VFG TEST does not allocate a source or turn the app ring");
  Check(app->Present(0, 0) == S_OK && fixture.prepares == 1 && fixture.closure_is_private
            && !fixture.prepared_frame.enabled && fixture.submitted_base == first && fixture.accepted_bases == 1,
        "VFG disabled still prepares and presents exact BGRA B");
  const auto app_index = app->GetCurrentBackBufferIndex();
  const auto physical_index = physical->GetCurrentBackBufferIndex();
  auto source = fixture.ApplicationBuffer(app_index);
  fixture.Upload(source.Get(), second);
  fixture.interpolations[0] = gpu.Texture(desc.Width, desc.Height, desc.Format);
  fixture.interpolations[1] = gpu.Texture(desc.Width, desc.Height, desc.Format);
  fixture.Upload(fixture.interpolations[0].Get(), generated);
  fixture.Upload(fixture.interpolations[1].Get(), clean);
  Check(fixture.held_generation->Signal(1) == S_OK, "VFG only the first generated phase is ready");
  fixture.admit_interpolation = true;
  fixture.busy_base_once = true;
  const auto turn = fixture.Identity();
  RECT dirty{0, 0, 32, 64};
  RECT scroll{0, 0, 64, 64};
  POINT offset{1, 0};
  const DXGI_PRESENT_PARAMETERS partial{1, &dirty, &scroll, &offset};
  Check(app->Present1(0, DXGI_PRESENT_DO_NOT_WAIT, &partial) == DXGI_ERROR_WAS_STILL_DRAWING,
        "VFG physical B reported busy after I");
  const auto* stable_b = fixture.pending_base.Get();
  Check(fixture.generated == 1 && fixture.withheld_phases == 1 && fixture.accepted_bases == 1 && fixture.submitted_image == generated
            && fixture.Identity() == turn && fixture.last_submitted_identity == turn
            && fixture.last_flags == DXGI_PRESENT_DO_NOT_WAIT && fixture.last_sync == 0
            && app->GetCurrentBackBufferIndex() == app_index && app->GetCurrentBackBufferIndex() != physical->GetCurrentBackBufferIndex()
            && physical->GetCurrentBackBufferIndex() == (physical_index + 1u) % desc.BufferCount
            && fixture.ApplicationBuffer(app_index).Get() == source.Get() && fixture.Read(source.Get()) == second
            && stable_b != nullptr && stable_b != source.Get(),
        "I turns only the real ring and B retains its app texture and attempt");
  Check(app->Present(0, DXGI_PRESENT_TEST) == S_OK && fixture.tests == 2 && fixture.Identity() == turn
            && fixture.pending_base.Get() == stable_b,
        "VFG TEST preserves a busy base");
  Check(app->Present1(0, 0, &partial) == S_OK && fixture.last_submitted_base == stable_b
            && fixture.last_submitted_identity == turn && fixture.prepares == 2 && fixture.generated == 1
            && fixture.accepted_bases == 2 && fixture.held_generation->GetCompletedValue() == 1
            && app->GetCurrentBackBufferIndex() == (app_index + 1u) % desc.BufferCount
            && fixture.Identity().application_attempt == turn.application_attempt + 1u,
        "VFG retries one stable B and advances the app once with later generation still held");
  auto expected = first;
  for (size_t row = 0; row < desc.Height; ++row) {
    const auto start = row * desc.Width * 4u;
    std::copy_n(second.begin() + start, 32u * 4u, expected.begin() + start);
  }
  Check(fixture.submitted_base == expected, "VFG Present1 reconstructs B against the prior accepted B");

  auto gui_buffer = fixture.ApplicationBuffer(app->GetCurrentBackBufferIndex());
  fixture.Upload(gui_buffer.Get(), second);
  const backend::HostGuiDrawDx12 draw{.frontend = app.Get(), .queue = gpu.queue.Get(),
      .complete_base = gui_buffer.Get(), .buffer_index = app->GetCurrentBackBufferIndex()};
  Check(dxgi::ObserveHostGuiDx12(&draw) != 0 && app->Present(0, 0) == S_OK
          && fixture.prepared_frame.enabled && fixture.submitted_result == backend::WindowResult::READY
          && fixture.prepared_frame.ui == nullptr && fixture.prepared_frame.final_color == fixture.prepared_frame.complete_base
          && fixture.prepared_frame.producer_value == fixture.last_closed_color_value
          && fixture.submitted_base == second,
        "VFG missing GUI layer uses the exact closed B as its final color");
  gui_buffer = fixture.ApplicationBuffer(app->GetCurrentBackBufferIndex());
  fixture.Upload(gui_buffer.Get(), first);
  auto scene = gpu.Texture(desc.Width, desc.Height, desc.Format);
  auto layer = gpu.Texture(desc.Width, desc.Height, desc.Format);
  fixture.Upload(scene.Get(), clean);
  ComPtr<ID3D12Fence> gui_producer, gui_reader;
  Check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gui_producer)) == S_OK
          && gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gui_reader)) == S_OK
          && gpu.queue->Signal(gui_producer.Get(), 1) == S_OK,
        "VFG GUI capture fences");
  const backend::HostGuiFrameDx12 gui{
      .draw = {.frontend = app.Get(), .queue = gpu.queue.Get(), .complete_base = gui_buffer.Get(),
               .buffer_index = app->GetCurrentBackBufferIndex()},
      .clean_fx = scene.Get(), .layer = layer.Get(), .producer_fence = gui_producer.Get(),
      .reader_fence = gui_reader.Get(), .value = 1};
  const auto ticket = dxgi::ObserveHostGuiDx12(&gui.draw);
  fixture.busy_base_once = true;
  Check(dxgi::PublishHostGuiDx12(ticket, &gui) && app->Present(0, 0) == DXGI_ERROR_WAS_STILL_DRAWING
          && fixture.prepared_frame.enabled && fixture.prepared_frame.ui == layer.Get()
          && fixture.prepared_frame.premultiplied_ui && fixture.prepared_clean == clean
          && fixture.prepared_frame.producer_value > fixture.last_closed_color_value,
        "VFG GUI Prepare gets independent clean color and premultiplied UI even while B is busy");
  gpu.Submit();
  Check(gui_reader->GetCompletedValue() >= 1 && fixture.held_generation->GetCompletedValue() == 1
          && app->Present(0, 0) == S_OK && fixture.submitted_base == first,
        "VFG short GPU read retires GUI and preserves the complete B across retry");

  original.Reset();
  source.Reset();
  gui_buffer.Reset();
  const auto previous_layout = fixture.Identity();
  Check(app->ResizeBuffers(3, 64, 64, DXGI_FORMAT_UNKNOWN, desc.Flags) == S_OK
          && fixture.Identity().buffer_generation == previous_layout.buffer_generation + 1u
          && app->GetCurrentBackBufferIndex() == 0
          && WaitForSingleObject(cached_waitable.get(), 3000) == WAIT_OBJECT_0,
        "VFG Resize rebuilds the application ring and retains the physical waitable");
  DXGI_SWAP_CHAIN_DESC1 resized{};
  Check(physical->GetDesc1(&resized) == S_OK && resized.Format == desc.Format
          && fixture.ApplicationBuffer(0)->GetDesc().Format == desc.Format,
        "VFG physical and app buffers preserve BGRA after Resize");

  ComPtr<ID3D12Fence> short_read;
  Check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&short_read)) == S_OK,
        "VFG short-read receipt fence");
  fixture.next_base_read_fence = short_read;
  fixture.admit_interpolation = false;
  // The frontend colors use one more slot than the application backbuffers.
  for (UINT slot = 0; slot < resized.BufferCount + 1u; ++slot) {
    const auto buffer = fixture.ApplicationBuffer(app->GetCurrentBackBufferIndex());
    fixture.Upload(buffer.Get(), first);
    Check(app->Present(0, 0) == S_OK, "VFG other slots remain usable while a short-read receipt is pending");
  }
  const auto before_slot_reuse = fixture.Identity();
  const auto preparations_before_slot_reuse = fixture.prepares;
  Check(app->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
          && fixture.Identity() == before_slot_reuse && fixture.prepares == preparations_before_slot_reuse,
        "VFG cannot reuse a frontend color slot until the owner's read receipt retires");
  Check(short_read->Signal(1) == S_OK && app->Present(0, 0) == S_OK
          && fixture.last_submitted_identity == before_slot_reuse && fixture.held_generation->GetCompletedValue() == 1,
        "VFG retires the frontend slot independently of the later generated phase");
  std::cout << "PASS WARP NVIDIA VFG frontend BGRA, B-only, TEST, I/B retry, Present1, GUI, Resize and short-read retirement\n";
}

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc == 2 && std::wstring_view{argv[1]} == L"--nvidia-vfg") {
      RunNvidiaVfgFrontend();
      return 0;
    }
    const bool resize_buffers1_only = argc == 3 && std::wstring_view{argv[2]} == L"--resize-buffers1";
    if (argc != 2 && !resize_buffers1_only) throw std::runtime_error("pass --nvidia-vfg or signed AMD library path [--resize-buffers1]");
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    d3d12_test::Gpu gpu(true, 256, 128);
    ComPtr<ID3D12InfoQueue> info_queue;
    gpu.device.As(&info_queue);
    ComPtr<IDXGIFactory2> factory;
    gpu.factory.As(&factory);
    const auto cached_create = reinterpret_cast<dxgi::FactoryCreateHwnd>((*reinterpret_cast<void***>(factory.Get()))[15]);
    HostVtableSlot host_slot(factory.Get());
    TestState state{.gpu = &gpu, .library = argv[1]};
    state.motion = gpu.Texture(256, 128, DXGI_FORMAT_R16G16_FLOAT);
    state.depth = gpu.Texture(256, 128, DXGI_FORMAT_R32_FLOAT);
    auto motion_transfer = gpu.CreateTextureTransfer(state.motion.Get());
    auto depth_transfer = gpu.CreateTextureTransfer(state.depth.Get());
    std::vector<uint8_t> zeros(256 * 128 * 4, 0), depth_bytes(zeros.size());
    for (size_t i = 0; i < depth_bytes.size(); i += 4) {
      depth_bytes[i + 2] = 128;
      depth_bytes[i + 3] = 63;
    }
    gpu.Transition(state.motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.Transition(state.depth.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(state.motion.Get(), motion_transfer, zeros.data(), zeros.size(), 256 * 4);
    gpu.UploadTexture(state.depth.Get(), depth_transfer, depth_bytes.data(), depth_bytes.size(), 256 * 4);
    gpu.Transition(state.motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Transition(state.depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Submit();
    d3d12_test::Check(dxgi::InstallFactoryCallbacks({.create = &Create, .context = &state}, factory.Get()), "native factory body hooks");
    const auto window = CreateWindowExW(0, L"STATIC", L"Nexus temporal DXGI contract", WS_OVERLAPPEDWINDOW,
                                        CW_USEDEFAULT, CW_USEDEFAULT, 272, 168, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    d3d12_test::Check(window != nullptr, "window");
    ShowWindow(window, SW_SHOWNOACTIVATE);
    DXGI_SWAP_CHAIN_DESC1 description{.Width = 256, .Height = 128, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    ComPtr<IDXGISwapChain1> chain;
    d3d12_test::Check(SUCCEEDED(cached_create(factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "cached factory passthrough");
    d3d12_test::Check(state.factory_calls == 1, "cached native method entered hook");
    const UINT nodes[]{1, 1, 1};
    ComPtr<IUnknown> creation_queue;
    IUnknown* queues[]{gpu.queue.Get(), gpu.queue.Get(), gpu.queue.Get()};
    if (resize_buffers1_only) {
      d3d12_test::Check(gpu.device->GetNodeCount() == 1 && SUCCEEDED(gpu.queue.As(&creation_queue)),
                        "single-node DXGI contract fixture");
      queues[1] = creation_queue.Get();
      ComPtr<IDXGISwapChain3> native;
      d3d12_test::Check(SUCCEEDED(chain.As(&native)), "native ResizeBuffers1 interface");
      const UINT default_nodes[]{0, 0, 0};
      d3d12_test::Check(native->ResizeBuffers1(3, 256, 128, description.Format, description.Flags,
                                             default_nodes, queues) == S_OK,
                        "native single-node DXGI accepts the default node mask");
      const auto result = native->ResizeBuffers1(3, 256, 128, description.Format, description.Flags, nodes, queues);
      std::cout << "native ResizeBuffers1 HRESULT 0x" << std::hex << static_cast<uint32_t>(result) << std::dec << '\n';
      DXGI_SWAP_CHAIN_DESC1 resized{};
      d3d12_test::Check(result == S_OK && native->GetDesc1(&resized) == S_OK && resized.BufferCount == 3,
                        "native DXGI accepts explicit creation queue and node for all buffers");
    }
    chain.Reset();
    state.intercept = true;
    description.Width = 252;
    d3d12_test::Check(SUCCEEDED(factory->CreateSwapChainForHwnd(gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "host-vtable to native body frontend");
    d3d12_test::Check(host_creations >= 1 && state.factory_calls == 2, "host parameters applied before native frontend; no recursive re-ownership");
    description.Width = 256;
    ComPtr<IDXGISwapChain4> frontend;
    chain.As(&frontend);
    chain.Reset();
    d3d12_test::Check(NexusTemporalActiveFrontendsDx12() == 1 && NexusTemporalOwnsFrontendDx12(frontend.Get()), "one exact frontend");
    ComPtr<ID3D12Device> observed_device;
    d3d12_test::Check(SUCCEEDED(frontend->GetDevice(IID_PPV_ARGS(&observed_device))) && observed_device == gpu.device, "true app device");
    ComPtr<IUnknown> unknown;
    d3d12_test::Check(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&unknown))), "GetBuffer generic IID normalized through real resource");
    unknown.Reset();
    d3d12_test::Check(frontend->GetFrameLatencyWaitableObject() != nullptr, "waitable object preserved");
    const auto application_identity = [&] {
      backend::ApplicationFrameIdentityDxgi identity;
      UINT size = sizeof(identity);
      d3d12_test::Check(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &identity) == S_OK
                            && size == sizeof(identity),
                        "DX12 current application identity");
      return identity;
    };
    UINT size = 0;
    d3d12_test::Check(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, nullptr) == S_OK
                          && size == sizeof(backend::ApplicationFrameIdentityDxgi),
                      "DX12 application identity size-only query");
    uint32_t short_identity = 0x12345678;
    size = sizeof(short_identity);
    d3d12_test::Check(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &short_identity)
                              == DXGI_ERROR_MORE_DATA
                          && size == sizeof(backend::ApplicationFrameIdentityDxgi) && short_identity == 0x12345678,
                      "DX12 short application identity query leaves destination intact");
    const auto first_identity = application_identity();
    d3d12_test::Check(first_identity.buffer_generation == 1 && first_identity.application_attempt == 1,
                      "DX12 first window generation and attempt");
    auto upload = [&](const std::vector<uint8_t>& pixels) {
      ComPtr<ID3D12Resource> texture;
      d3d12_test::Check(SUCCEEDED(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&texture))), "app buffer");
      auto transfer = gpu.CreateTextureTransfer(texture.Get());
      gpu.Transition(texture.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.UploadTexture(texture.Get(), transfer, pixels.data(), pixels.size(), transfer.row_bytes);
      gpu.Transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
      gpu.Submit();
    };
    std::vector<uint8_t> base(256 * 128 * 4, 0);
    for (uint32_t y = 0; y < 128; ++y)
      for (uint32_t x = 0; x < 256; ++x) {
        const auto index = (y * 256 + x) * 4;
        base[index] = static_cast<uint8_t>(x);
        base[index + 1] = static_cast<uint8_t>(y);
        base[index + 3] = 255;
      }
    if (resize_buffers1_only) {
      const auto before_end_resize = end_resize_calls;
      DXGI_SWAP_CHAIN_DESC1 resized{};
      d3d12_test::Check(sdk_chain->GetDesc1(&resized) == S_OK && resized.BufferCount == 2 && resized.Height == 128,
                        "original SDK buffer count and height");
      constexpr UINT RESIZED_HEIGHT = 120;
      const UINT other_node[]{0, 2, 0};
      d3d12_test::Check(frontend->ResizeBuffers1(3, 256, RESIZED_HEIGHT, DXGI_FORMAT_UNKNOWN, description.Flags,
                                               other_node, queues) == DXGI_ERROR_UNSUPPORTED
                            && end_resize_calls == before_end_resize,
                        "a different node fails before resize");
      const UINT shared_node[]{0, 1, 0};
      const auto result = frontend->ResizeBuffers1(3, 256, RESIZED_HEIGHT, DXGI_FORMAT_UNKNOWN,
                                                   description.Flags, shared_node, queues);
      std::cout << "frontend ResizeBuffers1 HRESULT 0x" << std::hex << static_cast<uint32_t>(result) << std::dec << '\n';
      d3d12_test::Check(result == S_OK && end_resize_calls == before_end_resize + 1
                            && sdk_chain->GetDesc1(&resized) == S_OK && resized.BufferCount == 3
                            && resized.Format == description.Format && resized.Width == 256 && resized.Height == RESIZED_HEIGHT,
                        "same-queue ResizeBuffers1 changes the SDK buffer count and native height, then completes EndResize");
      const auto resized_identity = application_identity();
      d3d12_test::Check(resized_identity.buffer_generation == first_identity.buffer_generation + 1,
                        "same-queue ResizeBuffers1 publishes one new generation");
      base.resize(256 * RESIZED_HEIGHT * 4);
      upload(base);
      d3d12_test::Check(frontend->Present(1, 0) == S_OK && state.last_generation == resized_identity.buffer_generation
                            && state.submitted_attempt == resized_identity.application_attempt
                            && state.last_present_identity && state.last_closed == base && state.last_presentation == base,
                        "the next real Present delivers the resized generation and exact pixels");
      frontend.Reset();
      dxgi::ClearFactoryCallbacks();
      dxgi::UninstallFactoryCallbacks();
      DestroyWindow(window);
      std::cout << "PASS DX12 same-queue ResizeBuffers1 and post-resize Present\n";
      return 0;
    }
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "full app present");
    d3d12_test::Check(state.last_closed == base && state.last_presentation == base && state.preparations == 1,
                      "complete B copied after effects boundary");
    d3d12_test::Check(state.last_present_identity, "complete B already on the actual current SDK buffer and producer fence");
    d3d12_test::Check(state.last_generation == first_identity.buffer_generation && state.last_attempt == first_identity.application_attempt
                          && state.submitted_attempt == first_identity.application_attempt
                          && application_identity().application_attempt == first_identity.application_attempt + 1,
                      "DX12 early identity follows the same prepared and submitted B");
    d3d12_test::Check(SUCCEEDED(frontend->Present(0, DXGI_PRESENT_TEST)) && state.preparations == 1
                          && application_identity().application_attempt == first_identity.application_attempt + 1,
                      "TEST leaves source history unchanged");
    upload(std::vector<uint8_t>(base.size(), 0x21));
    inject_result.store(DXGI_STATUS_OCCLUDED);
    d3d12_test::Check(frontend->Present(1, 0) == DXGI_STATUS_OCCLUDED && state.last_attempt == 2,
                      "occluded SDK Present does not accept its base");
    std::vector<uint8_t> partial(base.size(), 0xCD);
    for (uint32_t y = 0; y < 128; ++y)
      for (uint32_t x = 0; x < 4; ++x) {
        const auto index = (y * 256 + x) * 4;
        partial[index] = 7;
        partial[index + 1] = 13;
        partial[index + 2] = 19;
        partial[index + 3] = 255;
      }
    upload(partial);
    RECT dirty{0, 0, 4, 128}, scroll{4, 0, 256, 128};
    POINT offset{4, 0};
    DXGI_PRESENT_PARAMETERS parameters{.DirtyRectsCount = 1, .pDirtyRects = &dirty, .pScrollRect = &scroll, .pScrollOffset = &offset};
    d3d12_test::Check(SUCCEEDED(frontend->Present1(1, 0, &parameters)), "dirty plus scroll accepted");
    for (uint32_t y = 0; y < 128; ++y)
      for (uint32_t x = 0; x < 256; ++x)
        for (uint32_t channel = 0; channel < 4; ++channel) {
          const auto index = (y * 256 + x) * 4 + channel;
          const auto expected = (x < 4 ? partial[index] : base[(y * 256 + x - 4) * 4 + channel]);
          d3d12_test::Check(state.last_closed[index] == expected, "scroll reads prior application B; dirty wins");
        }
    d3d12_test::Check(state.last_attempt == 3 && state.submissions == 3,
                      "occlusion kept the previous accepted base and consumed its own attempt");
    state.fg = true;
    upload(base);
    constexpr UINT nonblocking = DXGI_PRESENT_DO_NOT_WAIT;
    constexpr UINT restart = nonblocking | DXGI_PRESENT_RESTART;
    const auto before_retry = state.preparations;
    const auto retry_identity = application_identity();
    RECT retry_dirty = dirty, retry_scroll = scroll;
    POINT retry_offset = offset;
    const DXGI_PRESENT_PARAMETERS retry_parameters{.DirtyRectsCount = 1, .pDirtyRects = &retry_dirty,
                                                    .pScrollRect = &retry_scroll, .pScrollOffset = &retry_offset};
    const auto tests_before_overlap = physical_tests.load();
    std::promise<void> test_finished;
    PresentOverlap overlap{.test_finished = test_finished.get_future()};
    auto competing_test = std::async(std::launch::async, [&, entered = overlap.formal_entered.get_future()] {
      if (entered.wait_for(std::chrono::seconds(5)) != std::future_status::ready) return E_PENDING;
      const auto result = frontend->Present(0, DXGI_PRESENT_TEST | DXGI_PRESENT_DO_NOT_WAIT);
      test_finished.set_value();
      return result;
    });
    mock_overlapping_test = true;
    present_overlap = &overlap;
    inject_result.store(DXGI_ERROR_WAS_STILL_DRAWING);
    const auto pending_result = frontend->Present1(0, nonblocking, &parameters);
    present_overlap = nullptr;
    const auto overlap_result = competing_test.get();
    mock_overlapping_test = false;
    d3d12_test::Check(pending_result == DXGI_ERROR_WAS_STILL_DRAWING, "fault-injected SDK nonblocking retry");
    d3d12_test::Check(overlap.completed_in_present && overlap_result == DXGI_ERROR_WAS_STILL_DRAWING
                          && physical_tests == tests_before_overlap,
                      "concurrent nonblocking TEST cannot enter the owner during a formal Present");
    d3d12_test::Check(last_physical_sync == 0 && last_physical_flags == nonblocking && state.preparations == before_retry + 1
                          && state.last_do_not_wait && application_identity().application_attempt == retry_identity.application_attempt,
                      "original flags, nonblocking Prepare and one pending attempt retained");
    const auto before_pending_test = state.submissions;
    d3d12_test::Check(SUCCEEDED(frontend->Present(0, DXGI_PRESENT_TEST)) && state.submissions == before_pending_test
                          && physical_tests == tests_before_overlap + 1
                          && application_identity().application_attempt == retry_identity.application_attempt,
                      "serialized TEST reaches the owner and preserves the pending B");
    ++dirty.left;
    ++scroll.left;
    ++offset.x;
    HRESULT retry_result = DXGI_ERROR_WAS_STILL_DRAWING;
    for (uint32_t try_count = 0; try_count < 100 && retry_result == DXGI_ERROR_WAS_STILL_DRAWING; ++try_count) {
      retry_result = frontend->Present1(0, nonblocking, &retry_parameters);
      if (retry_result == DXGI_ERROR_WAS_STILL_DRAWING) Sleep(2);
    }
    d3d12_test::Check(retry_result == S_OK && state.preparations == before_retry + 1 && last_physical_flags == nonblocking
                          && state.submitted_attempt == retry_identity.application_attempt && state.submitted_regions
                          && EqualRect(&state.submitted_dirty, &retry_dirty) && EqualRect(&state.submitted_scroll, &retry_scroll)
                          && state.submitted_offset.x == retry_offset.x && state.submitted_offset.y == retry_offset.y
                          && application_identity().application_attempt == retry_identity.application_attempt + 1,
                      "same B retry uses the saved rectangles, scroll, flags and identity");

    upload(base);
    const auto replacement_identity = application_identity();
    const auto before_replacement = state.preparations;
    inject_result.store(DXGI_ERROR_WAS_STILL_DRAWING);
    d3d12_test::Check(frontend->Present1(0, restart, &retry_parameters) == DXGI_ERROR_WAS_STILL_DRAWING,
                      "dirty replacement starts from a pending B");
    d3d12_test::Check(sdk_discontinuity, "restart reaches the presentation backend before its next Present");
    upload(std::vector<uint8_t>(base.size(), 0x79));
    inject_result.store(DXGI_STATUS_OCCLUDED);
    d3d12_test::Check(frontend->Present1(0, restart, &parameters) == DXGI_STATUS_OCCLUDED
                          && state.preparations == before_replacement + 2
                          && state.submitted_attempt == replacement_identity.application_attempt + 1
                          && EqualRect(&state.submitted_dirty, &dirty) && EqualRect(&state.submitted_scroll, &scroll)
                          && state.submitted_offset.x == offset.x && state.last_closed[dirty.left * 4] == 0x79
                          && application_identity().application_attempt == replacement_identity.application_attempt + 2,
                      "changed dirty and scroll submit fresh pixels under a new attempt");
    for (uint32_t sequence = 0; sequence < 14; ++sequence) {
      upload(base);
      d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "FG-enabled app frame accepted");
      d3d12_test::Check(!sdk_discontinuity, "normal subsequent frames do not inherit restart");
    }
    d3d12_test::Check(state.generated >= 7, "frontend really prepares independent FG after warmup");
    state.fg = false;
    {
      const std::vector<uint8_t> after_signal(base.size(), 0x47);
      upload(after_signal);
      ComPtr<ID3D12Fence> gate;
      d3d12_test::Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))),
                        "D3D12 signal test queue gate");
      queue_signal = reinterpret_cast<QueueSignal>((*reinterpret_cast<void***>(gpu.queue.Get()))[14]);
      const detours::Hook signal_hook{"test D3D12 frontend copy Signal", reinterpret_cast<void**>(&queue_signal),
                                      reinterpret_cast<void*>(&OverrideSignal), &queue_signal_record};
      size_t failed_hooks = 0;
      d3d12_test::Check(detours::AttachAll(std::array{signal_hook}, &failed_hooks) == 1, "D3D12 Signal test hook install");
      const auto detach = [&](int*) {
        signal_failure = nullptr;
        detours::Detach(signal_hook);
      };
      int hook_key = 0;
      const std::unique_ptr<int, decltype(detach)> signal_hook_scope(&hook_key, detach);
      const auto before_signal = application_identity();
      const auto before_signal_prepare = state.preparations;
      const auto before_signal_submit = state.submissions;
      const auto before_signal_index = frontend->GetCurrentBackBufferIndex();
      std::promise<void> finish_probe;
      auto release_gate = std::async(std::launch::async, [gate, finished = finish_probe.get_future()] {
        const bool finished_before_timeout = finished.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        return std::pair{gate->Signal(1), finished_before_timeout};
      });
      d3d12_test::Check(SUCCEEDED(gpu.queue->Wait(gate.Get(), 1)), "hold actual queue behind the signal fault");
      SignalFailure fault{.queue = gpu.queue.Get(), .thread = GetCurrentThreadId()};
      signal_failure = &fault;
      const auto signal_result = frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
      const auto failed_attempt = application_identity();
      const auto repair_result = frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
      const bool repair_is_pending = fault.missed_fence != nullptr
                                     && fault.missed_fence->GetCompletedValue() < fault.missed_value;
      signal_failure = nullptr;
      finish_probe.set_value();
      const auto [gate_result, did_not_block] = release_gate.get();
      d3d12_test::Check(SUCCEEDED(gate_result) && did_not_block, "nonblocking Present returns with its queue gate still closed");
      d3d12_test::Check(signal_result == E_ACCESSDENIED && fault.missed_value != 0
                            && failed_attempt.application_attempt == before_signal.application_attempt + 1
                            && repair_result == DXGI_ERROR_WAS_STILL_DRAWING && fault.repair_result == S_OK
                            && repair_is_pending && state.preparations == before_signal_prepare
                            && state.submissions == before_signal_submit
                            && frontend->GetCurrentBackBufferIndex() == before_signal_index
                            && application_identity().application_attempt == failed_attempt.application_attempt,
                        "failed Signal leaves no accepted B and repair queues a real completion without blocking");
      gpu.Submit();
      d3d12_test::Check(fault.missed_fence->GetCompletedValue() >= fault.missed_value,
                        "same-queue repair point actually completed");
      d3d12_test::Check(frontend->Present(1, 0) == S_OK && state.last_closed == after_signal
                            && state.submitted_attempt == failed_attempt.application_attempt,
                        "frontend recovered after an Execute followed by a failed Signal");
    }
    {
      ComPtr<ID3D12CommandQueue> migrated_queue;
      const D3D12_COMMAND_QUEUE_DESC queue_description{};
      d3d12_test::Check(SUCCEEDED(gpu.device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&migrated_queue))),
                        "D3D12 alternate valid direct queue");
      const UINT nodes[]{1, 1};
      IUnknown* queues[]{migrated_queue.Get(), migrated_queue.Get()};
      const auto before_resize = application_identity();
      const auto before_end_resize = end_resize_calls;
      d3d12_test::Check(frontend->ResizeBuffers1(2, 256, 128, description.Format, description.Flags, nodes, queues)
                                == DXGI_ERROR_UNSUPPORTED
                            && end_resize_calls == before_end_resize
                            && application_identity().buffer_generation == before_resize.buffer_generation,
                        "explicit queue migration is rejected before the physical lifecycle changes");
      fail_next_end_resize = true;
      d3d12_test::Check(frontend->ResizeBuffers(3, 256, 128, description.Format, description.Flags) == E_FAIL
                            && !fail_next_end_resize && end_resize_calls == before_end_resize + 1,
                        "physical success does not hide an EndResize failure");
      DXGI_SWAP_CHAIN_DESC1 resized{};
      d3d12_test::Check(sdk_chain->GetDesc1(&resized) == S_OK && resized.BufferCount == 3
                            && application_identity().buffer_generation == before_resize.buffer_generation + 1
                            && frontend->GetFrameLatencyWaitableObject() != nullptr,
                        "the actual physical generation changed and still exposes a waitable handle");
      const auto new_identity = application_identity();
      upload(base);
      d3d12_test::Check(frontend->Present(1, 0) == S_OK && end_resize_calls == before_end_resize + 2
                            && state.last_generation == new_identity.buffer_generation
                            && state.submitted_attempt == new_identity.application_attempt
                            && state.last_closed == base && state.last_presentation == base,
                        "first legal B after EndResize recovery uses only the new generation");
    }
    const auto prepared = state.preparations;
    NexusTemporalClearAllFrontendsDx12(reinterpret_cast<const void*>(uintptr_t{1}));
    upload(base);
    frontend->Present(1, 0);
    d3d12_test::Check(state.preparations == prepared + 1, "different context is not cancelled");
    NexusTemporalClearAllFrontendsDx12(&state);
    const auto cleared_prepared = state.preparations;
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)) && state.preparations == cleared_prepared, "cleared callback continues normal base");
    d3d12_test::Check(SUCCEEDED(frontend->ResizeBuffers(2, 256, 128, DXGI_FORMAT_R8G8B8A8_UNORM,
                                                        description.Flags)),
                      "frontend resize");
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "base display after resize");
    frontend.Reset();
    d3d12_test::Check(NexusTemporalActiveFrontendsDx12() == 0, "COM release destroys exact owner");
    state.fg = false;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d3d12_test::Check(SUCCEEDED(cached_create(factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "BGRA true frontend");
    chain.As(&frontend);
    chain.Reset();
    DXGI_SWAP_CHAIN_DESC1 app_description{};
    frontend->GetDesc1(&app_description);
    d3d12_test::Check(app_description.Format == DXGI_FORMAT_B8G8R8A8_UNORM, "BGRA application format preserved");
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "BGRA source to actual RGBA presentation");
    d3d12_test::Check(state.last_closed == base, "BGRA source bytes preserved");
    for (size_t index = 0; index < base.size(); index += 4) {
      d3d12_test::Check(state.last_presentation[index] == base[index + 2]
                            && state.last_presentation[index + 1] == base[index + 1]
                            && state.last_presentation[index + 2] == base[index]
                            && state.last_presentation[index + 3] == base[index + 3],
                        "BGRA to RGBA real GPU swizzle without transfer conversion");
    }
    frontend.Reset();
    description.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d3d12_test::Check(SUCCEEDED(cached_create(factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "scRGB native frontend");
    chain.As(&frontend);
    chain.Reset();
    d3d12_test::Check(SUCCEEDED(frontend->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)), "scRGB actual color space");
    std::vector<uint8_t> hdr(256 * 128 * 8, 0);
    for (size_t i = 0; i < hdr.size(); i += 8) {
      hdr[i + 1] = 0x40;
      hdr[i + 3] = 0x38;
      hdr[i + 5] = 0x34;
      hdr[i + 7] = 0x3C;
    }
    upload(hdr);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "scRGB actual base present");
    d3d12_test::Check(state.last_closed == hdr && state.last_presentation == hdr
                          && state.last_color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,
                      "HDR float >1 and color space preserved");
    frontend.Reset();
    description.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
    d3d12_test::Check(SUCCEEDED(cached_create(factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &chain)), "PQ native frontend");
    chain.As(&frontend);
    chain.Reset();
    d3d12_test::Check(SUCCEEDED(frontend->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)), "PQ actual color space");
    DXGI_HDR_METADATA_HDR10 metadata{.RedPrimary = {34000, 16000}, .GreenPrimary = {13250, 34500}, .BluePrimary = {7500, 3000}, .WhitePoint = {15635, 16450}, .MaxMasteringLuminance = 10000000, .MinMasteringLuminance = 1, .MaxContentLightLevel = 1000, .MaxFrameAverageLightLevel = 400};
    d3d12_test::Check(SUCCEEDED(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata)), "HDR metadata passthrough");
    upload(base);
    d3d12_test::Check(SUCCEEDED(frontend->Present(1, 0)), "PQ actual base present");
    d3d12_test::Check(state.last_closed == base && state.last_presentation == base
                          && state.last_color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
                      "PQ packed bytes and color space preserved");
    d3d12_test::Check(state.last_present_identity, "recreated HDR10 frontend hands off its own physical reader and fence");
    frontend.Reset();
    d3d12_test::Check(NexusTemporalActiveFrontendsDx12() == 0, "all format owners released");
    dxgi::ClearFactoryCallbacks();
    dxgi::UninstallFactoryCallbacks();
    DestroyWindow(window);
    if (info_queue != nullptr) {
      const auto count = info_queue->GetNumStoredMessagesAllowedByRetrievalFilter();
      for (uint64_t index = 0; index < count; ++index) {
        SIZE_T bytes = 0;
        info_queue->GetMessage(index, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        info_queue->GetMessage(index, message, &bytes);
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
          std::cerr << message->pDescription << '\n';
          throw std::runtime_error("D3D12 debug error");
        }
      }
    }
    std::cout << "PASS DX12 frontend identity, closed pixels, TEST serialization, retry and replacement, Signal recovery, "
                 "ResizeBuffers1 rejection, EndResize recovery, waitable object, FG warmup, context clear, color formats and teardown\n";
    return 0;
  } catch (const std::exception& error) {
    dxgi::ClearFactoryCallbacks();
    dxgi::UninstallFactoryCallbacks();
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
