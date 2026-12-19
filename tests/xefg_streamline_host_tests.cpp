/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <semaphore>
#include <string_view>
#include <thread>
#include <vector>

#include "../temporal/xefg_streamline_host.hpp"
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
#include "xefg_streamline_provider_hooks.hpp"
#endif

namespace {
using Microsoft::WRL::ComPtr;
using namespace renodx::addons::dlss5::temporal_backend;
namespace host = standalone_xefg::streamline;

constexpr UINT WIDTH = 1280;
constexpr UINT HEIGHT = 720;
constexpr UINT BUF_COUNT = 3;
std::atomic_uint32_t sdk_errors{0};

int Run(const std::filesystem::path& directory, bool visible, bool debug_layer, bool color_only) {
  const auto check = [](HRESULT hr, const char* name) {
    if (FAILED(hr)) {
      std::fprintf(stderr, "%s HRESULT=%08X\n", name, static_cast<unsigned>(hr));
      throw hr;
    }
  };
  const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window(
      CreateWindowExW(visible ? 0 : WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"NR Nexus Streamline fixture",
          WS_POPUP, 0, 0, WIDTH, HEIGHT, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
      DestroyWindow);
  if (window == nullptr) return 2;
  if (visible) {
    ShowWindow(window.get(), SW_SHOWNORMAL);
    ShowWindow(window.get(), SW_SHOW);
    // Background test runners need to activate their own fixture before
    // Streamline will enable interpolation. Always detach before sampling.
    const auto foreground = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const auto current = GetCurrentThreadId();
    const bool attached = foreground && foreground != current && AttachThreadInput(current, foreground, TRUE);
    SetForegroundWindow(window.get());
    if (attached) AttachThreadInput(current, foreground, FALSE);
    if (GetForegroundWindow() != window.get()) return 10;
  }
  if (debug_layer) {
    ComPtr<ID3D12Debug> debug;
    check(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)), "D3D12GetDebugInterface");
    debug->EnableDebugLayer();
  }
  ComPtr<IDXGIFactory4> factory;
  check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
  ComPtr<ID3D12Device> device;
  check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice");
  ComPtr<ID3D12InfoQueue> info;
  if (debug_layer) check(device.As(&info), "ID3D12InfoQueue");
  ComPtr<IDXGIAdapter1> adapter;
  check(factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&adapter)), "EnumAdapterByLuid");
  DXGI_ADAPTER_DESC1 adapter_desc{};
  check(adapter->GetDesc1(&adapter_desc), "adapter GetDesc1");
  LARGE_INTEGER driver{};
  const auto driver_result = adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver);
  std::printf("adapter vendor=%04X device=%04X name=%ls driver_result=%08X driver=%lld debug=%d\n",
      adapter_desc.VendorId, adapter_desc.DeviceId, adapter_desc.Description,
      static_cast<unsigned>(driver_result), driver.QuadPart, debug_layer);
  constexpr D3D12_COMMAND_QUEUE_DESC queue_desc{};
  ComPtr<ID3D12CommandQueue> queue;
  check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
  constexpr DXGI_SWAP_CHAIN_DESC1 desc{.Width = WIDTH, .Height = HEIGHT, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = BUF_COUNT,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING};
  host::Host source;
  ComPtr<IDXGISwapChain1> swapchain;
  const bool ngx_loaded = GetModuleHandleW(L"_nvngx.dll") != nullptr;
  const auto created = source.Create(directory, factory.Get(), queue.Get(), window.get(), &desc, nullptr, nullptr,
      &swapchain, +[](sl::LogType type, const char* message) {
        if (type == sl::LogType::eError) ++sdk_errors;
        if (type != sl::LogType::eInfo || std::string_view(message).find("shouldInterpolate") != std::string_view::npos) {
          std::fprintf(stderr, "SL %s\n", message);
        }
      });
  std::printf("host hr=%08X stage=%s sl=%d max=%u thread=%lu\n", static_cast<unsigned>(created),
      source.LastStage(), static_cast<int>(source.LastResult()), source.MaximumInterpolations(), GetCurrentThreadId());
  std::printf("ngx_loaded before_create=%d after_create=%d\n", ngx_loaded, GetModuleHandleW(L"_nvngx.dll") != nullptr);
  if (FAILED(created) || !host::Host::Owned() || source.MaximumInterpolations() < 3) return 3;
  if (color_only) check(source.PrepareColorOnly(), "PrepareColorOnly");
  const auto luid = device->GetAdapterLuid();
  if (host::Host::KnownMaximum(luid) != source.MaximumInterpolations()
      || host::Host::KnownMaximum({luid.LowPart ^ 1u, luid.HighPart})) return 24;
  constexpr auto sdr = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  auto unsupported = desc;
  unsupported.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  if (!source.Supports(desc, sdr, 3) || source.Supports(desc, sdr, 0)
      || source.Supports(desc, sdr, source.MaximumInterpolations() + 1)
      || source.Supports(unsupported, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, 1)) return 12;
  ComPtr<IDXGISwapChain4> chain;
  check(swapchain.As(&chain), "IDXGISwapChain4");
  swapchain.Reset();
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
  host::ProviderHooks hooks;
  host::Provider provider;
#if defined(NEXUS_STREAMLINE_TEST_NATIVE_INFERENCE)
  constexpr bool native_inference = true;
#else
  constexpr bool native_inference = false;
#endif
  if (!hooks.Attach() || !provider.Initialize(device.Get(), nullptr, native_inference)) return 4;
#endif

  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> finished;
  check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "CreateCommandAllocator");
  check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
        "CreateCommandList");
  check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&finished)), "CreateFence");
  const std::unique_ptr<void, decltype(&CloseHandle)> done(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
  if (!done) return 5;
  const auto wait = [&](ID3D12Fence* fence, uint64_t value) {
    if (fence == nullptr || value == 0) return;
    if (fence->GetCompletedValue() < value) {
      check(fence->SetEventOnCompletion(value, done.get()), "SetEventOnCompletion");
      if (WaitForSingleObject(done.get(), 5000) != WAIT_OBJECT_0) throw DXGI_ERROR_WAIT_TIMEOUT;
    }
    check(device->GetDeviceRemovedReason(), "GetDeviceRemovedReason");
  };
  ComPtr<ID3D12DescriptorHeap> heap;
  constexpr D3D12_DESCRIPTOR_HEAP_DESC views{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 6};
  check(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&heap)), "CreateDescriptorHeap");
  const auto clear = [&](ID3D12Resource* image, UINT slot, const std::array<float, 4>& color,
                         D3D12_RESOURCE_STATES after) {
    auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += slot * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    device->CreateRenderTargetView(image, nullptr, rtv);
    D3D12_RESOURCE_BARRIER transition{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {image, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET}};
    list->ResourceBarrier(1, &transition);
    list->ClearRenderTargetView(rtv, color.data(), 0, nullptr);
    transition.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    transition.Transition.StateAfter = after;
    list->ResourceBarrier(1, &transition);
  };
  const auto texture = [&](DXGI_FORMAT format, UINT slot, const std::array<float, 4>& color, D3D12_RESOURCE_STATES state) {
    constexpr D3D12_HEAP_PROPERTIES properties{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC image{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = WIDTH, .Height = HEIGHT, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
        .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    ComPtr<ID3D12Resource> resource;
    check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &image, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(&resource)), "CreateCommittedResource");
    clear(resource.Get(), slot, color, state);
    return resource;
  };
  host::Frame frame{.source_epoch = 1, .enabled = true, .color_only = color_only};
  ComPtr<ID3D12Resource> motion, depth;
  if (!color_only) {
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    motion = texture(DXGI_FORMAT_R16G16_FLOAT, 1, {}, read);
    depth = texture(DXGI_FORMAT_R32_FLOAT, 2, {.5f, 0.f, 0.f, 0.f}, read);
    frame.motion = {.texture = motion.Get(), .state = read};
    frame.depth = {.texture = depth.Get(), .state = read};
    frame.camera_valid = true;
    std::ranges::copy(standalone_xefg_camera::VirtualCamera::VIEW, frame.constants.viewMatrix);
    std::ranges::copy(standalone_xefg_camera::VirtualCamera::Projection(WIDTH, HEIGHT), frame.constants.projectionMatrix);
    frame.constants.motionVectorScaleX = static_cast<float>(WIDTH);
    frame.constants.motionVectorScaleY = static_cast<float>(HEIGHT);
  }
  std::printf("host color_only=%d caller_camera=%d caller_motion=%d caller_depth=%d\n", frame.color_only,
      frame.camera_valid, frame.motion.texture != nullptr, frame.depth.texture != nullptr);
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
  const std::array phases{
      texture(desc.Format, 3, {1.f, 0.f, 0.f, 1.f}, D3D12_RESOURCE_STATE_COPY_SOURCE),
      texture(desc.Format, 4, {0.f, 1.f, 0.f, 1.f}, D3D12_RESOURCE_STATE_COPY_SOURCE),
      texture(desc.Format, 5, {0.f, 0.f, 1.f, 1.f}, D3D12_RESOURCE_STATE_COPY_SOURCE)};
#endif
  frame.constants.frameRenderTime = 16.f;
  host::Receipt receipt;
  uint32_t generated = 0, observed_phases = 0;
  std::array<uint32_t, 3> complete_groups{};
  uint32_t expected_token = 1;
  bool valid = true;
  valid &= source.BeginSubmit(0, 1) == E_INVALIDARG && source.BeginSubmit(1, 0) == E_INVALIDARG;
  valid &= source.BeginSubmit(1, 1) == S_FALSE;
  // First present uses the local fallback. Subsequent source starts overlap
  // the previous frame's physical Present, using independent frame tokens.
  std::binary_semaphore advance{0}, ready{0};
  HRESULT started = E_FAIL;
  std::jthread game([&](std::stop_token stop) {
    for (uint64_t sequence = 2; sequence <= 90; ++sequence) {
      while (!advance.try_acquire_for(std::chrono::milliseconds(10))) {
        if (stop.stop_requested()) return;
      }
      started = source.BeginFrame(1, sequence);
      ready.release();
    }
  });
  for (UINT i = 1; i <= 90; ++i) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (visible && GetForegroundWindow() != window.get()) return 10;
    if (i != 1) {
      if (!ready.try_acquire_for(std::chrono::seconds(5))) return 11;
      if (i == 62 || i == 63) {
        valid &= started == S_FALSE;
      } else if (i == 65) {
        // The speculative start races the base writer's Disable at 64.
        // Either order is valid, but the old token must not survive.
        valid &= started == S_OK || started == S_FALSE;
      } else {
        valid &= started == S_OK;
      }
      if (started == S_OK) ++expected_token;
      if (i == 10) valid &= source.BeginFrame(1, i) == S_FALSE;
      check(allocator->Reset(), "allocator Reset");
      check(list->Reset(allocator.Get(), nullptr), "list Reset");
    }
    const auto index = chain->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> base;
    check(chain->GetBuffer(index, IID_PPV_ARGS(&base)), "GetBuffer");
    clear(base.Get(), 0, {.1f + .001f * i, .25f, .5f, 1.f}, D3D12_RESOURCE_STATE_PRESENT);
    check(list->Close(), "Close");
    const bool passthrough = i == 61 || i == 62;
    // Reopen with the exact identity that was reserved but never consumed.
    frame.source_sequence = (i == 63 ? 61u : i);
    frame.present_id = i;
    // Replay short B-only intervals without dropping the Reflex clock. A
    // renderer can otherwise get stuck repeatedly rebuilding DLSS-G.
    const bool suspension = i >= 73 && i < 89 && (i - 73) % 4 < 2;
    frame.enabled = (i < 60 || i >= 65) && !suspension;
    const bool triple = color_only && i >= 15 && i < 30;
    frame.interpolations = (triple ? 2u : (i >= 30 && i < 60 ? 3u : 1u));
    frame.constants.resetHistory = (i == 1 || i == 65 ? 1u : 0u);
    if (i == 63 || i == 65) {
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence, false) == S_OK;
      ++expected_token;
    }
    // The first source and a prepared interval at 7 both fall back to
    // Present. At 61 the writer gives up ownership after submit has started.
    const bool early_submit = i != 1 && i != 7 && i != 62 && i != 64;
    if (early_submit) {
      valid &= source.BeginSubmit(2, frame.source_sequence) == S_FALSE;
      valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_OK;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto before_work_qpc = static_cast<int64_t>(xefg_stage_timing::Qpc());
#endif
    if (early_submit) {
      valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_FALSE;
      // Confirmation follows the early game-thread start. It must reuse
      // that source's Sleep even after its submit markers were issued.
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence, false) == S_FALSE;
    }
    ID3D12CommandList* work[]{list.Get()};
    queue->ExecuteCommandLists(1, work);
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    if (frame.enabled && !provider.Begin({.sequence = i, .interpolations = frame.interpolations,
            .images = {phases[0].Get(), phases[1].Get(), phases[2].Get()}, .reset = frame.constants.resetHistory != 0})) {
      return 6;
    }
#endif
    const bool retry = i == 73 || i == 74;
    const bool replace = i == 74;
    frame.color_version = retry ? i : 0;
    host::Receipt busy;
    if (retry) {
      // The base-only path uses just these three Windows x64 COM slots. Keep
      // the real SL session and reject just the nonblocking DXGI call.
      using Entry = void (*)();
      struct Output {
        const Entry* vtable;
        IDXGISwapChain4* chain;
      };
      std::array<Entry, 37> methods{};
      methods[8] = reinterpret_cast<Entry>(+[](Output*, UINT, UINT) -> HRESULT { return DXGI_ERROR_WAS_STILL_DRAWING; });
      methods[18] = reinterpret_cast<Entry>(+[](Output* output, DXGI_SWAP_CHAIN_DESC1* desc) {
        return output->chain->GetDesc1(desc);
      });
      methods[36] = reinterpret_cast<Entry>(+[](Output* output) { return output->chain->GetCurrentBackBufferIndex(); });
      Output output{methods.data(), chain.Get()};
      constexpr UINT flags = DXGI_PRESENT_ALLOW_TEARING | DXGI_PRESENT_DO_NOT_WAIT;
      valid &= !frame.enabled
          && source.Present(reinterpret_cast<IDXGISwapChain4*>(&output), 0, flags, frame, &busy) == DXGI_ERROR_WAS_STILL_DRAWING
          && busy.token == expected_token && busy.early_reflex && busy.result == sl::Result::eOk
          && busy.present_begin_qpc > 0 && busy.present_end_qpc >= busy.present_begin_qpc;
      host::Receipt probe;
      valid &= SUCCEEDED(source.Present(chain.Get(), 0, DXGI_PRESENT_TEST, frame, &probe))
          && probe.token == 0 && probe.present_begin_qpc == 0;
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence, false) == S_FALSE;
      valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_FALSE;
      if (replace) {
        ++frame.color_version;
        ++expected_token;
      }
    }
    // The replacement reserves a fresh token in Present, before the next source starts.
    const bool start_after_present = i == 1 || passthrough || replace;
    if (!start_after_present && i < 90) {
      advance.release();
    }
    if (i == 64) {
      // A different base-only owner can present directly while the Host is
      // disabled. Its count must not become part of the next Provider batch.
      check(source.Disable(), "release pacing");
      valid &= source.BeginSubmit(1, i) == S_FALSE;
      check(chain->Present(0, DXGI_PRESENT_ALLOW_TEARING), "base writer");
      check(queue->Signal(finished.Get(), i), "Signal");
      wait(finished.Get(), i);
      continue;
    }
    LARGE_INTEGER before_present{}, after_present{};
    QueryPerformanceCounter(&before_present);
    const auto present_begin = std::chrono::steady_clock::now();
    const auto hr = source.Present(chain.Get(), 0, DXGI_PRESENT_ALLOW_TEARING,
        (passthrough ? host::Frame{} : frame), &receipt);
    const auto present_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - present_begin);
    QueryPerformanceCounter(&after_present);
    valid &= receipt.present_begin_qpc >= before_present.QuadPart && receipt.present_begin_qpc > 0
        && receipt.present_end_qpc >= receipt.present_begin_qpc && receipt.present_end_qpc <= after_present.QuadPart;
    if (start_after_present) {
      advance.release();
    }
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    const auto start = std::chrono::steady_clock::now();
    const auto dispatch = (frame.enabled ? provider.End(receipt.state_valid ? receipt.presented : 0) : host::ProviderReceipt{});
    const auto end_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
#endif
    check(hr, "Present");
    check(queue->Signal(finished.Get(), i), "Signal");
    wait(finished.Get(), i);
    wait(receipt.input_fence.Get(), receipt.input_value);
    // SL can count repeated base frames as extra presents on reset or disable.
    bool complete = hr == S_OK && frame.enabled && receipt.enabled && receipt.tagged && !receipt.reset
        && receipt.state_valid && receipt.result == sl::Result::eOk && receipt.status == 0
        && receipt.interpolations == frame.interpolations && receipt.presented == frame.interpolations + 1
        && receipt.input_fence != nullptr && receipt.input_value != 0;
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
    std::printf("provider=%u frame=%llu calls=%u mask=%u disabled=%u rejected=%u incomplete=%d end_us=%lld bind=%d ",
        i, dispatch.backbuffer_frame_id, dispatch.evaluations, dispatch.recorded_mask,
        dispatch.disabled, dispatch.rejected, dispatch.incomplete, end_us.count(), dispatch.feature_bound);
    valid &= dispatch.rejected == 0 && !dispatch.incomplete && (!frame.enabled || dispatch.feature_bound);
    complete &= dispatch.sequence == i && dispatch.feature_bound && !dispatch.incomplete && dispatch.rejected == 0
        && dispatch.evaluations == frame.interpolations && dispatch.disabled == 0
        && dispatch.recorded_mask == (1u << frame.interpolations) - 1u;
#endif
    std::printf("frame=%u hr=%08X token=%u stage=%s result=%d enabled=%d reset=%d n=%u presented=%u status=%u fence=%llu early=%d present_us=%lld complete=%d\n",
        i, static_cast<unsigned>(hr), receipt.token, receipt.stage, static_cast<int>(receipt.result), receipt.enabled,
        receipt.reset, receipt.interpolations, receipt.presented, receipt.status, receipt.input_value, receipt.early_reflex,
        present_us.count(), complete);
    if (suspension) valid &= receipt.presented == 1;
    if (i >= 75 && i < 89 && (i - 75) % 4 == 0) valid &= receipt.reset;
    valid &= hr == S_OK && receipt.result == sl::Result::eOk && receipt.status == 0
        && receipt.enabled == frame.enabled && receipt.tagged == frame.enabled;
    valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_FALSE;
    if (passthrough) {
      valid &= receipt.token == 0 && !receipt.early_reflex && !receipt.state_valid && receipt.presented == 0
          && receipt.input_fence == nullptr && std::string_view(receipt.stage) == "base_passthrough";
#if defined(NR_NEXUS_DEV_CONTROL)
      valid &= receipt.sleep_begin_qpc == 0 && receipt.sleep_end_qpc == 0 && receipt.submit_start_qpc == 0;
#endif
    } else {
      valid &= receipt.state_valid && receipt.token == expected_token && receipt.presented <= receipt.interpolations + 1
          && receipt.early_reflex == (i != 1 && i != 63 && i != 65 && !replace);
#if defined(NR_NEXUS_DEV_CONTROL)
      valid &= receipt.sleep_begin_qpc > 0 && receipt.sleep_end_qpc >= receipt.sleep_begin_qpc
          && receipt.submit_start_qpc >= receipt.sleep_end_qpc;
      valid &= (early_submit && !replace ? receipt.submit_start_qpc <= before_work_qpc
                                         : receipt.submit_start_qpc >= before_work_qpc);
      if (retry && !replace) {
        valid &= receipt.sleep_begin_qpc == busy.sleep_begin_qpc && receipt.sleep_end_qpc == busy.sleep_end_qpc
            && receipt.submit_start_qpc == busy.submit_start_qpc;
      }
#endif
    }
    if (complete) {
      ++complete_groups[frame.interpolations - 1];
      observed_phases |= (triple ? 8u : (i < 30 ? 1u : (i < 60 ? 2u : 4u)));
    }
    if (receipt.presented > 1) generated += receipt.presented - 1;
    if (i == 10 || i == 60 || retry) {
      // An accepted generated group or base remains consumed after the
      // writer releases its token. Neither caller can pace it a second time.
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence) == S_FALSE;
      valid &= source.BeginFrame(frame.source_epoch, frame.source_sequence, false) == S_FALSE;
      auto duplicate = receipt;
      valid &= source.Present(chain.Get(), 0, 0, frame, &duplicate) == S_FALSE && duplicate.token == 0
          && duplicate.present_begin_qpc == 0 && duplicate.present_end_qpc == 0;
      valid &= source.BeginSubmit(frame.source_epoch, frame.source_sequence) == S_FALSE;
    }
    Sleep(9);
  }
  game.join();
  receipt = {};
  check(source.Disable(), "Disable");
  chain.Reset();
  source.DetachOutput();
  {
    // The device can retain NGX after the next presenter takes the HWND.
    WindowInput next;
    const auto ping = RegisterWindowMessageW(L"NRNexusTest.RetainedHost.Ping");
    next.Attach(window.get(), ping);
    next.Advance(WindowInput::Stage::SLEEP, 1, 1, true);
    MSG message{};
    valid &= host::Host::Owned() && ping && PostMessageW(window.get(), ping, 0, 0)
          && PeekMessageW(&message, window.get(), ping, ping, PM_REMOVE)
          && next.Advance(WindowInput::Stage::SUBMIT, 1, 1, true);
  }
  check(source.Close(), "Host shutdown");
  valid &= source.BeginSubmit(1, 90) == S_FALSE;
#if defined(XEFG_STREAMLINE_TEST_PROVIDER)
  provider.Close();
  if (!hooks.Detach()) return 7;
#endif
  if (info) {
    uint32_t errors = 0;
    const auto count = info->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < count; ++i) {
      SIZE_T size = 0;
      check(info->GetMessage(i, nullptr, &size), "message size");
      std::vector<uint8_t> bytes(size);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
      check(info->GetMessage(i, message, &size), "debug message");
      if (message->Severity > D3D12_MESSAGE_SEVERITY_WARNING) continue;
      if (message->Severity < D3D12_MESSAGE_SEVERITY_WARNING) ++errors;
      std::fprintf(stderr, "D3D12 severity=%u id=%u %s\n", static_cast<uint32_t>(message->Severity),
          static_cast<uint32_t>(message->ID), message->pDescription);
    }
    std::printf("D3D12 messages=%llu errors=%u\n", count, errors);
    valid &= errors == 0;
  }
  valid &= (visible ? observed_phases == (color_only ? 15u : 7u) : generated == 0)
      && sdk_errors == 0 && !host::Host::Owned();
  std::printf("mode=%s reported_extra=%u verified_phases=%u sdk_errors=%u valid=%d owned=%d "
              "complete_2x=%u complete_3x=%u complete_4x=%u\n",
      (visible ? "foreground" : "hidden"), generated, observed_phases, sdk_errors.load(), valid, host::Host::Owned(),
      complete_groups[0], complete_groups[1], complete_groups[2]);
  return valid ? 0 : 8;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) return 1;
  bool visible = false, debug = false, color_only = false;
  for (int i = 2; i < argc; ++i) {
    const std::wstring_view option(argv[i]);
    if (option == L"--foreground") {
      visible = true;
    } else if (option == L"--debug") {
      debug = true;
#if defined(XEFG_STREAMLINE_TEST_PROVIDER) && !defined(NEXUS_STREAMLINE_TEST_NATIVE_INFERENCE)
    } else if (option == L"--color-only") {
      color_only = true;
#endif
    } else {
      return 1;
    }
  }
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  try {
    return Run(std::filesystem::absolute(argv[1]), visible, debug, color_only);
  } catch (HRESULT) {
    return 9;
  }
}
