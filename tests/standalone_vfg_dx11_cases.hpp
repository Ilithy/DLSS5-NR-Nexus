/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <thread>
#include <type_traits>

#include "../temporal/dx11_frontend.hpp"
#include "d3d12_test_gpu.hpp"
#include "standalone_vfg_window_cases.hpp"

namespace standalone_vfg_dx11_cases {
namespace backend = renodx::addons::dlss5::temporal_backend;
namespace fixture = standalone_vfg_window_cases;
namespace vfg = backend::standalone_vfg;
namespace detours = fixture::detours;
using Microsoft::WRL::ComPtr;
using d3d12_test::Check;

inline constexpr auto FORMAT = DXGI_FORMAT_R10G10B10A2_UNORM;
inline constexpr backend::VfgStatusDxgi STATUS{.availability = backend::VfgAvailability::READY,
                                               .multiplier = 3, .generation = 17};

struct CleanPackGate {
  using QueueFenceCall = HRESULT(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, ID3D12Fence*, UINT64);
  static inline QueueFenceCall native_wait = nullptr, native_signal = nullptr;
  static inline detours::Record wait_record, signal_record;
  static inline CleanPackGate* active = nullptr;

  ID3D12Fence* producer = nullptr;
  std::atomic<uint64_t> ready_value{0}, retired_value{0};
  ID3D12Fence* retirement = nullptr;
  ComPtr<ID3D12Fence> gate, copied;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  ID3D12CommandQueue* pack = nullptr;  // Accessed only on the model submission thread.

  static HRESULT STDMETHODCALLTYPE Wait(ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value) {
    const auto result = native_wait(queue, fence, value);
    auto& test = *active;
    if (SUCCEEDED(result) && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_COPY
        && value != 0 && test.ready_value.load(std::memory_order_acquire) == value && test.producer == fence) {
      test.pack = queue;
      test.ready_value.store(0, std::memory_order_relaxed);
      return native_wait(queue, test.gate.Get(), 1);
    }
    return result;
  }

  static HRESULT STDMETHODCALLTYPE Signal(ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value) {
    const auto result = native_signal(queue, fence, value);
    auto& test = *active;
    if (SUCCEEDED(result) && fence == test.retirement && queue == test.pack) {
      test.pack = nullptr;
      // This reads the actual first pack destination before a later source can reuse it.
      ID3D12CommandList* lists[]{test.commands.Get()};
      queue->ExecuteCommandLists(1, lists);
      const auto copied = native_signal(queue, test.copied.Get(), 1);
      if (FAILED(copied)) return copied;
      test.retired_value.store(value, std::memory_order_release);
    }
    return result;
  }
};

enum class VideoOwner { NONE, DIRECT, MANAGED, VFG };

struct Case {
  d3d12_test::Gpu* gpu = nullptr;
  VideoOwner video_owner = VideoOwner::NONE;
  bool supply_ui = false, retry_host = false;
  ComPtr<IDXGISwapChain4> physical;
  HRESULT physical_creation = E_PENDING;
  backend::Dx11SourceFrame source;
  backend::WindowFrameDx12 prepared;
  uint64_t submitted_attempt = 0;
  HRESULT submitted_result = E_PENDING;
  ComPtr<ID3D12Fence> input_read, base_read;
  std::unique_ptr<vfg::AsyncWindow> async;
  CleanPackGate* clean_gate = nullptr;
  ComPtr<ID3D12CommandQueue> output;
  UINT present_sync = 0, present_flags = 0;
  uint32_t creations = 0, source_prepares = 0, owner_prepares = 0, submissions = 0, presents = 0, tests = 0;
};

// Tile the actual closed application image into the output on the frontend's
// list. This exposes wrong grids, stale dirty regions and BGRA channel swaps.
struct VideoPass final : backend::VideoOutputDx12 {
  ULONG references = 1;
  uint32_t recordings = 0, submissions = 0, presents = 0, retirements = 0;
  bool submit_prefix = false;
  ID3D12Resource* host_edit = nullptr;
  backend::VideoFrameDx12 last;
  ID3D12Fence* submitted_fence = nullptr;
  uint64_t submitted_value = 0;
  HRESULT presented = E_PENDING;

  ULONG AddRef() noexcept override { return ++references; }
  ULONG Release() noexcept override { return --references; }
  void RetireBuffers() noexcept override {
    if (submitted_fence && submitted_fence->GetCompletedValue() >= submitted_value) ++retirements;
  }
  backend::VideoExtent Destination(HWND window, backend::VideoExtent source, bool windowed) const noexcept override {
    return window != nullptr && windowed && source.width == 8 ? backend::VideoExtent{16, 16} : source;
  }
  HRESULT Record(const backend::VideoFrameDx12& frame) noexcept override {
    ++recordings;
    last = frame;
    if (frame.application == nullptr || frame.queue == nullptr || frame.commands == nullptr || frame.input == nullptr
        || frame.output == nullptr || frame.output == frame.input) return E_INVALIDARG;
    const auto source = frame.input->GetDesc();
    const auto target = frame.output->GetDesc();
    const auto flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (target.Width != 16 || target.Height != 16 || source.Width != source.Height
        || (source.Width != 8 && source.Width != 16)
        || (source.Format != DXGI_FORMAT_R8G8B8A8_UNORM && source.Format != DXGI_FORMAT_R16G16B16A16_FLOAT
            && source.Format != FORMAT)
        || target.Format != source.Format || (target.Flags & flags) != flags) return E_INVALIDARG;
    D3D12_RESOURCE_BARRIER barriers[]{
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {frame.input, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {frame.output, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST}}};
    frame.commands->ResourceBarrier(2, barriers);
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = frame.input, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = frame.output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    for (UINT y = 0; y < target.Height; y += source.Height) {
      for (UINT x = 0; x < target.Width; x += static_cast<UINT>(source.Width)) {
        frame.commands->CopyTextureRegion(&to, x, y, 0, &from, nullptr);
      }
    }
    for (auto& barrier : barriers) std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    frame.commands->ResourceBarrier(2, barriers);
    if (host_edit) {
      backend::CopyVideoColor(frame.commands, host_edit, frame.output);
      *frame.edit = {.nr_edited = true, .reset = true, .nr_workload = 51};
    }
    if (submit_prefix && (!frame.prefix || FAILED(frame.prefix->Submit(frame.queue, frame.commands)))) return E_FAIL;
    return recordings == 1 ? E_ABORT : S_FALSE;
  }
  void Submitted(ID3D12Fence* fence, uint64_t value) noexcept override {
    ++submissions;
    submitted_fence = fence;
    submitted_value = value;
  }
  void Presented(HRESULT result) noexcept override {
    ++presents;
    presented = result;
  }
};

inline void RunVideoCase(Case* test, backend::CreateFrontendDx11 create, const backend::WindowFunctionsDx12& functions,
                         backend::PrepareDx11FrameWithReceipt prepare) {
  VideoPass video;
  auto description = *create.window.description;
  description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  create.window.description = &description;
  create.abi_version = backend::VIDEO_FRONTEND_ABI_VERSION;
  const bool direct = test->video_owner == VideoOwner::DIRECT;
  video.submit_prefix = direct;
  if (direct) create.callbacks = {};
  const auto factory = test->video_owner == VideoOwner::VFG ? &NexusTemporalCreateNvidiaVfgMetadataFrontendDx11
                                                            : &NexusTemporalCreateConfiguredFrontendWithReceiptDx11;
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  Check(factory(&create, &functions, prepare, &owner, &frontend) == backend::WindowResult::INVALID_INPUT
            && test->creations == 0, "DX11 video ABI rejects an absent stage");
  create.video = &video;
  Check(factory(&create, &functions, direct ? nullptr : prepare, &owner, &frontend) == backend::WindowResult::READY
            && video.references == 2, "DX11 video frontend retains its stage");
  UINT marker = 0, bytes = sizeof(marker);
  DXGI_SWAP_CHAIN_DESC1 logical{}, physical{};
  Check(frontend->GetPrivateData(backend::VIDEO_OUTPUT_DXGI, &bytes, &marker) == S_OK && marker == 1
            && frontend->GetDesc1(&logical) == S_OK && logical.Width == 8 && logical.Height == 8 && logical.Format == description.Format
            && test->physical->GetDesc1(&physical) == S_OK && physical.Width == 16 && physical.Height == 16
            && physical.Format == DXGI_FORMAT_R8G8B8A8_UNORM, "DX11 video keeps BGRA application and RGBA output extents distinct");
  if (direct) {
    constexpr UINT WAITABLE = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    Check(!((physical.Flags | logical.Flags) & WAITABLE) && !frontend->GetFrameLatencyWaitableObject(),
          "DX11 video preserves the application's frame latency policy");
  }
  UINT width = 0, height = 0;
  Check(frontend->SetSourceSize(9, 8) == DXGI_ERROR_INVALID_CALL && frontend->SetSourceSize(7, 5) == S_OK
            && test->physical->GetSourceSize(&width, &height) == S_OK && width == 14 && height == 10
            && frontend->GetSourceSize(&width, &height) == S_OK && width == 7 && height == 5
            && frontend->SetSourceSize(8, 8) == S_OK, "DX11 video maps source rectangles in both directions");
  ComPtr<ID3D11Texture2D> application;
  ComPtr<ID3D11RenderTargetView> view;
  Check(frontend->GetBuffer(0, IID_PPV_ARGS(&application)) == S_OK
            && create.application_device->CreateRenderTargetView(application.Get(), nullptr, &view) == S_OK,
        "DX11 video application drawable");
  backend::VideoHostColorDxgi route;
  bytes = sizeof(route);
  Check(frontend->GetPrivateData(backend::VIDEO_HOST_COLOR_DXGI, &bytes, &route) == S_OK && bytes == sizeof(route)
            && route.queue == create.application_context && route.run, "DX11 video host route names the application context");
  const auto identity = [&] {
    backend::ApplicationFrameIdentityDxgi frame;
    UINT size = sizeof(frame);
    Check(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &frame) == S_OK, "DX11 frame identity");
    return frame;
  };
  const auto scaled = identity();
  Check(route.run(frontend.Get(), scaled, application.Get()) == S_FALSE && video.recordings == 0,
        "DX11 upscaling retains the final-resolution video pass");
  constexpr std::array red{1.f, 0.f, 0.f, 1.f}, blue{0.f, 0.f, 1.f, 1.f};
  create.application_context->ClearRenderTargetView(view.Get(), blue.data());
  Check(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && video.recordings == 0 && video.presents == 0
            && frontend->Present(0, 0) == E_ABORT && video.recordings == 1 && video.submissions == 0
            && test->presents == 0 && video.presents == 0, "DX11 video TEST and discarded list never publish old color");
  Check(NexusTemporalCapturePreEffectsFrontendDx11(frontend.Get()), "DX11 video captures the original guide grid");
  create.application_context->ClearRenderTargetView(view.Get(), red.data());
  Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
            && video.recordings == 2 && video.submissions == 1 && video.presents == 1
            && video.presented == DXGI_ERROR_WAS_STILL_DRAWING && video.submitted_fence != nullptr
            && video.submitted_value != 0 && video.last.application == frontend.Get() && video.last.queue == test->gpu->queue.Get(),
        "DX11 video accepts S_FALSE output and resolves the actual submission");
  create.application_context->ClearRenderTargetView(view.Get(), blue.data());
  Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == S_OK && video.recordings == 2 && video.submissions == 1
            && video.presents == 2 && video.presented == S_OK, "DX11 video retry retains the same closed output");
  if (!direct) {
    Check(test->source.shared_color == video.last.input && test->source.pre_effects_color != nullptr
              && test->source.pre_effects_color->GetDesc().Width == 8 && test->prepared.enabled
              && test->prepared.final_color == video.last.output && test->prepared.complete_base == video.last.output
              && test->prepared.producer_fence == video.submitted_fence && test->prepared.producer_value == video.submitted_value
              && test->prepared.producer_fence != test->source.producer_fence,
          "DX11 FG receives the filtered base with its own producer and original guide identity");
  }
  const auto check_output = [&](bool partial, bool after_host = false) {
    ComPtr<ID3D12Resource> color;
    if (direct) {
      Check(test->physical->GetBuffer(test->physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color)) == S_OK,
            "DX11 direct video output buffer");
    } else {
      color = test->prepared.complete_base;
    }
    auto* gpu = test->gpu;
    auto transfer = gpu->CreateTextureTransfer(color.Get());
    gpu->Transition(color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu->RecordTextureReadback(color.Get(), transfer);
    gpu->Transition(color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu->Submit();
    const auto pixels = gpu->ReadTexture(transfer);
    Check(pixels.size() == 16 * 16 * 4 && video.submitted_fence->GetCompletedValue() >= video.submitted_value,
          "DX11 video readback covers the complete physical grid");
    for (size_t pixel = 0; pixel < 16 * 16; ++pixel) {
      const bool expect_blue = after_host ? pixel != 0 : partial && pixel % 8 == 0 && (pixel / 16) % 8 == 0;
      Check(pixels[4 * pixel] == (expect_blue ? 0 : 255) && pixels[4 * pixel + 2] == (expect_blue ? 255 : 0),
            "DX11 video filters the reconstructed application color with correct BGRA channels");
    }
  };
  check_output(false);
  RECT dirty{0, 0, 1, 1};
  const DXGI_PRESENT_PARAMETERS parameters{.DirtyRectsCount = 1, .pDirtyRects = &dirty};
  Check(frontend->Present1(0, 0, &parameters) == S_OK && video.recordings == 3, "DX11 video partial frame");
  check_output(true);
  const auto check_composited_gui = [&] {
    const auto prepares = test->owner_prepares;
    Check(!NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), nullptr) && frontend->Present(0, 0) == S_OK
              && test->owner_prepares == prepares + 1 && test->prepared.enabled
              && test->prepared.ui == nullptr && test->prepared.complete_base == video.last.output
              && test->prepared.final_color == video.last.output && test->prepared.producer_fence == video.submitted_fence
              && test->prepared.producer_value == video.submitted_value,
          "DX11 FG interpolates the composited video output with its own fence and no unfiltered layer");
  };
  if (!direct) {
    Check(!NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), nullptr) && frontend->Present1(0, 0, &parameters) == S_OK
              && !test->prepared.enabled && test->prepared.complete_base == video.last.output,
          "DX11 partial GUI redraws still bypass interpolation");
    check_composited_gui();
  }
  const auto generation = video.last.buffer_generation;
  const auto retired = video.retirements;
  view.Reset();
  application.Reset();
  Check(frontend->ResizeBuffers(0, 16, 16, DXGI_FORMAT_UNKNOWN, description.Flags) == S_OK
            && video.retirements == retired + 1
            && frontend->Present(0, 0) == S_OK && video.last.buffer_generation != generation
            && video.last.input->GetDesc().Width == 16 && video.last.output->GetDesc().Width == 16,
        "DX11 video reallocates the input for same-resolution enhancement at unchanged physical size");
  {
    Check(SUCCEEDED(frontend->GetBuffer(0, IID_PPV_ARGS(&application)))
              && SUCCEEDED(create.application_device->CreateRenderTargetView(application.Get(), nullptr, &view)),
          "DX11 same-size video application image");
    auto edit = test->gpu->Texture(16, 16);
    test->gpu->Write(edit.Get(), 0x75);
    test->gpu->Submit();
    video.host_edit = edit.Get();
    const auto source = identity();
    const auto before = video.recordings;
    create.application_context->ClearRenderTargetView(view.Get(), blue.data());
    Check(NexusTemporalCapturePreEffectsFrontendDx11(frontend.Get())
              && route.run(frontend.Get(), scaled, application.Get()) == S_FALSE
              && route.run(frontend.Get(), source, nullptr) == S_FALSE
              && route.run(frontend.Get(), source, application.Get()) == S_OK
              && route.run(frontend.Get(), source, application.Get()) == S_FALSE && video.recordings == before + 1,
          "DX11 video at the host position rejects stale and duplicate dispatch");
    D3D11_TEXTURE2D_DESC desc{};
    application->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> readback;
    Check(SUCCEEDED(create.application_device->CreateTexture2D(&desc, nullptr, &readback)), "DX11 video readback");
    create.application_context->CopyResource(readback.Get(), application.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(create.application_context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)),
          "DX11 later FX can read the returned image");
    const auto pixel = *static_cast<const uint32_t*>(mapped.pData);
    create.application_context->Unmap(readback.Get(), 0);
    Check(pixel == 0x75757575u, "DX11 video reaches the next FX before GUI composition");
    create.application_context->ClearRenderTargetView(view.Get(), red.data());
    const auto submitted = video.submissions;
    test->retry_host = true;
    Check(!NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), nullptr)
              && frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
              && !NexusTemporalCapturePreEffectsFrontendDx11(frontend.Get())
              && route.run(frontend.Get(), source, application.Get()) == S_FALSE
              && !NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), nullptr)
              && frontend->Present(1, 0) == S_OK
              && video.recordings == before + 1 && video.submissions == submitted && video.presented == S_OK
              && route.run(frontend.Get(), source, application.Get()) == S_FALSE,
          "DX11 video preserves later FX and GUI with a single submission");
    if (!direct) {
      Check(test->source.video_edit.nr_edited && test->source.video_edit.reset && test->source.video_edit.nr_workload == 51
                && test->source.pre_effects_color && test->prepared.enabled && !test->prepared.ui
                && test->prepared.producer_fence == video.submitted_fence && test->prepared.producer_value > video.submitted_value,
            "DX11 FG consumes the final host image with its own later fence and the same NR edit");
    }
    check_output(false);
    video.host_edit = nullptr;
    create.application_context->ClearRenderTargetView(view.Get(), red.data());
    RECT scroll{0, 0, 15, 16};
    POINT offset{1, 0};
    const DXGI_PRESENT_PARAMETERS update{.DirtyRectsCount = 1, .pDirtyRects = &dirty,
                                         .pScrollRect = &scroll, .pScrollOffset = &offset};
    Check(frontend->Present1(0, 0, &update) == S_OK && video.recordings == before + 2,
          "DX11 a later partial update runs once against the unedited base");
    check_output(true, true);
    view.Reset();
    application.Reset();
  }
  if (!direct) {
    check_composited_gui();
    test->supply_ui = true;
    Check(frontend->Present(0, 0) == S_OK && !test->prepared.enabled && test->prepared.ui == nullptr
              && test->prepared.final_color == video.last.output && test->prepared.complete_base == video.last.output,
          "DX11 video still rejects a separate unfiltered source layer");
    test->supply_ui = false;
  }
  if (test->video_owner == VideoOwner::VFG) {
    Check(frontend->ResizeBuffers(0, 16, 16, FORMAT, description.Flags) == S_OK
              && frontend->GetBuffer(0, IID_PPV_ARGS(&application)) == S_OK
              && create.application_device->CreateRenderTargetView(application.Get(), nullptr, &view) == S_OK,
          "DX11 same-size R10 application image");
    D3D11_TEXTURE2D_DESC desc{};
    application->GetDesc(&desc);
    Check(desc.Format == FORMAT, "DX11 R10 application format");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> readback;
    Check(create.application_device->CreateTexture2D(&desc, nullptr, &readback) == S_OK, "DX11 R10 staging texture");
    auto edit = test->gpu->Texture(16, 16, FORMAT);
    video.host_edit = edit.Get();
    const auto first = identity();
    constexpr std::array white{1.f, 1.f, 1.f, 1.f};
    RECT full{0, 0, 16, 16};
    const DXGI_PRESENT_PARAMETERS full_update{.DirtyRectsCount = 1, .pDirtyRects = &full};
    create.application_context->ClearRenderTargetView(view.Get(), blue.data());
    ID3D12Resource* first_slot = nullptr;
    for (uint8_t value : {uint8_t{0x24}, uint8_t{0x75}, uint8_t{0x51}}) {
      test->gpu->Write(edit.Get(), value);
      test->gpu->Submit();
      const auto before = video.recordings;
      if (value == 0x51) create.application_context->ClearRenderTargetView(view.Get(), white.data());
      Check(route.run(frontend.Get(), identity(), application.Get()) == S_OK, "DX11 R10 host video edit");
      create.application_context->CopyResource(readback.Get(), application.Get());
      const float level = (value == 0x24 ? 1.f : 0.f);
      const std::array fx{level, level, level, level};
      create.application_context->ClearRenderTargetView(view.Get(), fx.data());
      if (!first_slot) first_slot = video.last.output;
      if (value == 0x51) {
        test->retry_host = true;
        Check(video.last.output == first_slot
                  && frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
                  && !test->retry_host && route.run(frontend.Get(), identity(), application.Get()) == S_FALSE,
              "DX11 R10 retry retains the reused slot without a second host edit");
      }
      const HRESULT delivered = value == 0x75 ? frontend->Present1(0, 0, &full_update) : frontend->Present(0, 0);
      Check(delivered == S_OK && video.recordings == before + 1 && test->prepared.enabled
                && test->prepared.complete_base == video.last.output && test->prepared.final_color == video.last.output
                && test->prepared.producer_fence == test->source.producer_fence
                && test->prepared.producer_fence != video.submitted_fence
                && test->prepared.producer_value == test->source.producer_value,
            "DX11 R10 FG receives the later FX submission exactly once");

      // The game can start its next frame before any CPU readback drains the queues.
      create.application_context->ClearRenderTargetView(view.Get(), blue.data());
      create.application_context->Flush();
      D3D11_MAPPED_SUBRESOURCE mapped{};
      Check(create.application_context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped) == S_OK, "DX11 R10 FX input");
      const auto pixel = *static_cast<const uint32_t*>(mapped.pData);
      create.application_context->Unmap(readback.Get(), 0);
      Check(pixel == value * 0x01010101u, "DX11 R10 FX reads this frame's NR output");
      test->gpu->ExpectPixels(test->prepared.complete_base, value == 0x24 ? 0xff : 0);
    }
    video.host_edit = nullptr;
    create.application_context->ClearRenderTargetView(view.Get(), white.data());
    Check(frontend->Present1(0, 0, &parameters) == S_OK && test->prepared.producer_fence == video.submitted_fence
              && test->prepared.producer_value == video.submitted_value,
          "DX11 R10 partial redraw reconstructs the original image through the normal video pass");
    test->gpu->ExpectPixels(test->prepared.complete_base, 0xff);
    view.Reset();
    application.Reset();
    const auto prior_retirements = video.retirements;
    Check(frontend->ResizeBuffers(0, 16, 16, description.Format, description.Flags) == S_OK
              && video.retirements == prior_retirements + 1 && identity().buffer_generation != first.buffer_generation,
          "DX11 R10 resize retires the shared video output after delivery");
  }
  if (direct) {
    // Reproduce a synchronous WM_SIZE handler without changing the desktop mode.
    using Target = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, const DXGI_MODE_DESC*);
    using Fullscreen = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, BOOL, IDXGIOutput*);
    static Target native_target;
    static Fullscreen native_fullscreen;
    static detours::Record target_record, fullscreen_record;
    static thread_local IDXGISwapChain4* application_chain;
    static thread_local IDXGISwapChain4* expected_chain;
    auto** methods = *reinterpret_cast<void***>(test->physical.Get());
    native_target = reinterpret_cast<Target>(methods[14]);
    native_fullscreen = reinterpret_cast<Fullscreen>(methods[10]);
    const Target resize = +[](IDXGISwapChain4* chain, const DXGI_MODE_DESC* mode) -> HRESULT {
      if (chain != expected_chain) return native_target(chain, mode);
      expected_chain = nullptr;
      DXGI_SWAP_CHAIN_DESC desc{};
      if (FAILED(application_chain->GetDesc(&desc))) return E_FAIL;
      return application_chain->ResizeBuffers(0, mode->Width, mode->Height, DXGI_FORMAT_R16G16B16A16_FLOAT, desc.Flags);
    };
    const Fullscreen fullscreen = +[](IDXGISwapChain4* chain, BOOL enabled, IDXGIOutput* output) -> HRESULT {
      if (chain != expected_chain) return native_fullscreen(chain, enabled, output);
      expected_chain = nullptr;
      DXGI_SWAP_CHAIN_DESC1 desc{};
      if (FAILED(application_chain->GetDesc1(&desc))
          || FAILED(application_chain->ResizeBuffers(0, 16, 16, DXGI_FORMAT_B8G8R8A8_UNORM, desc.Flags))) return E_FAIL;
      return E_ABORT;
    };
    const detours::Hook target_hook{"test DX11 ResizeTarget", reinterpret_cast<void**>(&native_target),
        reinterpret_cast<void*>(resize), &target_record};
    const detours::Hook fullscreen_hook{"test DX11 SetFullscreenState", reinterpret_cast<void**>(&native_fullscreen),
        reinterpret_cast<void*>(fullscreen), &fullscreen_record};
    const auto detach = [&](Case*) {
      expected_chain = application_chain = nullptr;
      detours::Detach(fullscreen_hook);
      detours::Detach(target_hook);
    };
    const std::unique_ptr<Case, decltype(detach)> registration(test, detach);
    size_t failed = 0;
    Check(detours::AttachAll(std::array{target_hook, fullscreen_hook}, &failed) == 2, "DX11 video mode transition hooks");
    application_chain = frontend.Get();
    expected_chain = test->physical.Get();
    const DXGI_MODE_DESC mode{.Width = 8, .Height = 8, .RefreshRate = {75, 1}};
    DXGI_SWAP_CHAIN_DESC changed{};
    Check(frontend->ResizeTarget(&mode) == S_OK && expected_chain == nullptr && frontend->GetDesc(&changed) == S_OK
              && changed.BufferDesc.RefreshRate.Numerator == 75 && changed.BufferDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
              && frontend->Present(0, 0) == S_OK && video.last.color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709,
          "DX11 direct ResizeTarget allows synchronous buffer changes and defaults FP16 to scRGB");
    expected_chain = test->physical.Get();
    Check(frontend->SetFullscreenState(FALSE, nullptr) == E_ABORT && expected_chain == nullptr
              && frontend->Present(0, 0) == S_OK && video.last.color_space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
          "DX11 direct fullscreen failure recovers with the nested resize's SDR buffers");
  }
  frontend.Reset();
  Check(video.references == 1, "DX11 video stage is released after drain");
}

inline void RunCase(d3d12_test::Gpu* gpu, bool metadata_prepare, bool borrow_clean, VideoOwner video_owner = VideoOwner::NONE) {
  const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window(
      CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"NVIDIA VFG DX11 Bridge fixture", WS_POPUP,
                      0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
      &DestroyWindow);
  Check(window != nullptr && !IsWindowVisible(window.get()), "DX11 VFG original hidden HWND");

  ComPtr<IDXGIAdapter> adapter;
  Check(SUCCEEDED(gpu->factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))), "DX11 VFG WARP adapter");
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  const auto device_result = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                               nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
  if (FAILED(device_result)) {
    std::cerr << "DX11 VFG WARP D3D11CreateDevice HRESULT=0x" << std::hex << device_result << '\n';
  }
  Check(SUCCEEDED(device_result), "DX11 VFG D3D11 device on the D3D12 WARP adapter");
  CleanPackGate clean_gate;
  Case test{.gpu = gpu, .video_owner = video_owner, .clean_gate = borrow_clean ? &clean_gate : nullptr};
  fixture::Case physical_harness{.gpu = gpu, .mock_physical_present = true};
  auto script = std::make_shared<fixture::WorkerScript>();
  auto worker_ready = script->ready.get_future();
  auto worker_exited = script->exited.get_future();
  if (borrow_clean) {
    script->continuous = true;
    fixture::worker_script.store(script);
  }
  const auto reset_script = [&](fixture::WorkerScript*) {
    if (borrow_clean) fixture::worker_script.store(nullptr);
  };
  const std::unique_ptr<fixture::WorkerScript, decltype(reset_script)> script_registration(script.get(), reset_script);
  const backend::WindowFunctionsDx12 functions{
      .create = +[](const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
        auto& state = *static_cast<Case*>(info->observer_context);
        ++state.creations;
        if (info->queue != state.gpu->queue.Get()) return backend::WindowResult::INVALID_INPUT;
        if (state.clean_gate != nullptr) {
          const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
          if (FAILED(state.gpu->device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&state.output)))) {
            return backend::WindowResult::FAILED;
          }
        }
        ComPtr<IDXGISwapChain1> physical;
        state.physical_creation = state.gpu->factory->CreateSwapChainForHwnd(
            state.output != nullptr ? state.output.Get() : info->queue,
            info->window, info->description, info->fullscreen, nullptr, &physical);
        if (FAILED(state.physical_creation) || FAILED(physical.As(&state.physical))
            || FAILED(state.physical->SetPrivateData(backend::NVIDIA_VFG_PHYSICAL_OUTPUT,
                          sizeof(backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION), &backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION))
            || FAILED(state.physical->SetPrivateData(backend::NVIDIA_VFG_STATUS_DXGI, sizeof(STATUS), &STATUS))) {
          return backend::WindowResult::FAILED;
        }
        if (state.video_owner == VideoOwner::MANAGED) {
          const backend::XeFGHandoffDx12 handoff{.select_base = +[](void*) noexcept { return false; }};
          if (FAILED(state.physical->SetPrivateData(backend::XEFG_SELECT_BASE_DXGI, sizeof(handoff), &handoff))) {
            return backend::WindowResult::FAILED;
          }
        }
        if (state.clean_gate != nullptr) {
          state.async = std::make_unique<vfg::AsyncWindow>(+[]() noexcept {
            return vfg::Settings{.enabled = true, .multiplier = 2};
          });
          if (FAILED(state.async->Initialize(info->queue, state.output.Get(), state.physical.Get(),
                                            fixture::SDR_SPACE, nullptr, &fixture::RunWorker))) {
            state.async.reset();
            return backend::WindowResult::FAILED;
          }
        }
        state.physical.CopyTo(output);
        *owner = &state;
        return backend::WindowResult::READY;
      },
      .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
        auto& state = *static_cast<Case*>(owner);
        ++state.owner_prepares;
        state.prepared = *frame;
        if (state.async != nullptr) {
          if (state.owner_prepares == 1) {
            state.clean_gate->producer = frame->producer_fence;
            state.clean_gate->ready_value.store(frame->producer_value, std::memory_order_release);
          }
          return state.async->Prepare(*frame, receipt);
        }
        *receipt = {.result = backend::WindowResult::WARMING, .source_epoch = frame->source_epoch,
                    .source_sequence = frame->source_sequence, .color_version = frame->color_version};
        if (state.input_read != nullptr && FAILED(state.gpu->queue->Signal(state.input_read.Get(), 1))) {
          return receipt->result = backend::WindowResult::FAILED;
        }
        return receipt->result;
      },
      .disable = +[](void* owner) noexcept {
        if (auto& async = static_cast<Case*>(owner)->async) async->Disable();
      },
      .observe_present = +[](void*, HRESULT) noexcept {},
      .begin_resize = +[](void*) noexcept {},
      .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return backend::WindowResult::READY; },
      .query = +[](void*, backend::WindowStatusDx12* status) noexcept { *status = {}; },
      .destroy = +[](void* owner) noexcept {
        auto& state = *static_cast<Case*>(owner);
        state.async.reset();
        state.physical.Reset();
      },
      .present = +[](void* owner, UINT sync, UINT flags, backend::WindowReceiptDx12* receipt) noexcept -> HRESULT {
        auto& state = *static_cast<Case*>(owner);
        if (state.async != nullptr) return state.async->Present(sync, flags, receipt);
        if ((flags & DXGI_PRESENT_TEST) != 0) {
          ++state.tests;
          return (receipt == nullptr ? S_OK : E_INVALIDARG);
        }
        ++state.presents;
        state.present_sync = sync;
        state.present_flags = flags;
        if (receipt == nullptr || receipt->source_sequence != state.prepared.source_sequence) return E_INVALIDARG;
        if (state.base_read != nullptr) {
          const auto result = state.gpu->queue->Signal(state.base_read.Get(), 1);
          if (FAILED(result)) return result;
        }
        return (state.presents == 1 || std::exchange(state.retry_host, false) ? DXGI_ERROR_WAS_STILL_DRAWING : S_OK);
      }};
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 8, .Height = 8, .Format = FORMAT, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
      .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE,
      .Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING};
  const backend::CreateFrontendDx11 create{
      .application_device = device.Get(), .application_context = context.Get(), .bridge_device = gpu->device.Get(),
      .window = {.queue = gpu->queue.Get(), .factory = gpu->factory.Get(), .window = window.get(),
                 .description = &description, .library_path = L"", .observer_context = &test},
      .callbacks = {.submitted = +[](const backend::Dx11SourceFrame* source, const backend::WindowReceiptDx12* receipt,
                                    HRESULT result, void* raw) noexcept {
         auto& state = *static_cast<Case*>(raw);
         ++state.submissions;
         state.submitted_attempt = (source->application_attempt == receipt->source_sequence ? receipt->source_sequence : 0);
         state.submitted_result = result;
       }, .context = &test}};
  const backend::PrepareDx11FrameWithReceipt prepare = +[](const backend::Dx11SourceFrame* source,
      backend::WindowFrameDx12* frame, backend::Dx11PrepareReceipt* receipt, void* raw) noexcept {
    auto& state = *static_cast<Case*>(raw);
    ++state.source_prepares;
    state.source = *source;
    frame->enabled = true;
    if (state.supply_ui) frame->ui = source->shared_color;
    receipt->pre_effects_not_read = true;
    return true;
  };
  if (video_owner != VideoOwner::NONE) return RunVideoCase(&test, create, functions, prepare);
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  const auto create_frontend = metadata_prepare ? &NexusTemporalCreateNvidiaVfgMetadataFrontendDx11
                                                : &NexusTemporalCreateNvidiaVfgFrontendDx11;
  const auto created = create_frontend(&create, &functions, prepare, &owner, &frontend);
  if (created != backend::WindowResult::READY) {
    std::cerr << "DX11 VFG WARP frontend result=" << static_cast<unsigned>(created)
              << " physical_factory_calls=" << test.creations
              << " HWND_create_hresult=0x" << std::hex << test.physical_creation << '\n';
  }
  Check(created == backend::WindowResult::READY && owner == frontend.Get(), "DX11 VFG Bridge frontend creation");

  HWND frontend_window = nullptr, physical_window = nullptr;
  uint32_t marker = 0;
  UINT size = sizeof(marker);
  Check(test.creations == 1 && frontend.Get() != test.physical.Get()
            && frontend->GetHwnd(&frontend_window) == S_OK && test.physical->GetHwnd(&physical_window) == S_OK
            && frontend_window == window.get() && physical_window == window.get()
            && frontend->GetPrivateData(backend::NVIDIA_VFG_PHYSICAL_OUTPUT, &size, &marker) == S_OK
            && size == sizeof(marker) && marker == backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION,
        "DX11 VFG binds one marked physical chain to the original HWND");
  if (borrow_clean) {
    using namespace std::chrono_literals;
    uint32_t borrow_version = 0;
    size = sizeof(borrow_version);
    Check(test.physical->GetPrivateData(backend::NVIDIA_VFG_DX11_CLEAN_BORROW, &size, &borrow_version) == S_OK
              && size == sizeof(borrow_version) && borrow_version == backend::NVIDIA_VFG_DX11_CLEAN_BORROW_VERSION,
          "actual AsyncWindow advertises the DX11 clean borrow");
    Check(worker_ready.wait_for(2s) == std::future_status::ready && script->images->packed_on_copy_queue,
          "DX11 VFG clean borrow uses the real COPY pack queue");
    clean_gate.retirement = script->images->model_read_done.Get();
    Check(clean_gate.retirement != nullptr, "DX11 VFG real pack retirement fence");

    ComPtr<ID3D11Texture2D> application, layer;
    ComPtr<ID3D11RenderTargetView> view;
    const D3D11_TEXTURE2D_DESC layer_desc{.Width = 8, .Height = 8, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET};
    Check(frontend->GetBuffer(0, IID_PPV_ARGS(&application)) == S_OK
              && device->CreateRenderTargetView(application.Get(), nullptr, &view) == S_OK
              && device->CreateTexture2D(&layer_desc, nullptr, &layer) == S_OK,
          "DX11 VFG borrow has independent application and GUI textures");

    ComPtr<ID3D12Resource> backbuffer;
    Check(test.physical->GetBuffer(0, IID_PPV_ARGS(&backbuffer)) == S_OK, "DX11 VFG borrow physical B buffer");
    const auto transfer = gpu->CreateTextureTransfer(backbuffer.Get());
    const D3D12_RESOURCE_DESC packed_desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = transfer.allocation_bytes, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
        .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    for (auto& input : script->images->inputs) {
      Check(gpu->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &packed_desc,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&input.buffer)) == S_OK,
            "DX11 VFG real packed input buffer");
      input.footprint = transfer.footprint;
    }
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&script->images->input_ready)) == S_OK
              && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&script->images->image_ready)) == S_OK
              && script->images->compositor.Initialize(gpu->device.Get(), FORMAT).result
                  == backend::fg_ui_composition::Result::READY,
          "DX11 VFG borrow fixtures supply actual pack inputs and compositor");
    script->images->compositor_ready = true;

    ComPtr<ID3D12Fence> physical_finished;
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&physical_finished)) == S_OK
              && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&clean_gate.gate)) == S_OK
              && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&clean_gate.copied)) == S_OK
              && gpu->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&clean_gate.allocator)) == S_OK
              && gpu->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, clean_gate.allocator.Get(), nullptr,
                                                IID_PPV_ARGS(&clean_gate.commands)) == S_OK,
          "DX11 VFG borrow has independent physical, pack and readback fences");
    const auto clean_pixels = gpu->CreateTextureTransfer(backbuffer.Get());
    clean_gate.commands->CopyBufferRegion(clean_pixels.readback.Get(), 0, script->images->inputs[0].buffer.Get(), 0,
                                          clean_pixels.allocation_bytes);
    Check(clean_gate.commands->Close() == S_OK, "DX11 VFG packs into the readback witness before the next pack");

    auto** queue_vtable = *reinterpret_cast<void***>(test.output.Get());
    CleanPackGate::native_signal = reinterpret_cast<CleanPackGate::QueueFenceCall>(queue_vtable[14]);
    CleanPackGate::native_wait = reinterpret_cast<CleanPackGate::QueueFenceCall>(queue_vtable[15]);
    const detours::Hook wait_hook{"test DX11 clean pack producer Wait", reinterpret_cast<void**>(&CleanPackGate::native_wait),
        reinterpret_cast<void*>(&CleanPackGate::Wait), &CleanPackGate::wait_record};
    const detours::Hook signal_hook{"test DX11 clean pack retirement", reinterpret_cast<void**>(&CleanPackGate::native_signal),
        reinterpret_cast<void*>(&CleanPackGate::Signal), &CleanPackGate::signal_record};
    CleanPackGate::active = &clean_gate;
    physical_harness.physical = test.physical;
    fixture::active = &physical_harness;
    fixture::native_present = reinterpret_cast<fixture::NativePresent>((*reinterpret_cast<void***>(test.physical.Get()))[8]);
    const auto teardown = [&](CleanPackGate*) {
      clean_gate.gate->Signal(1);
      frontend.Reset();
      detours::Detach(wait_hook);
      detours::Detach(signal_hook);
      detours::Detach(fixture::PresentHook());
      CleanPackGate::active = nullptr;
      fixture::active = nullptr;
    };
    const std::unique_ptr<CleanPackGate, decltype(teardown)> registration(&clean_gate, teardown);
    size_t failed = 0;
    Check(detours::AttachAll(std::array{wait_hook, signal_hook, fixture::PresentHook()}, &failed) == 3,
          "DX11 VFG clean borrow hooks");

    const auto wait_until = [](const auto& predicate) {
      const auto deadline = std::chrono::steady_clock::now() + 2s;
      do {
        if (predicate()) return true;
        std::this_thread::sleep_for(1ms);
      } while (std::chrono::steady_clock::now() < deadline);
      return false;
    };
    const auto expect_pixels = [&](const d3d12_test::TextureTransfer& readback, uint32_t expected) {
      const auto pixels = gpu->ReadTexture(readback);
      std::array<uint32_t, 64> packed{};
      Check(pixels.size() == sizeof(packed), "DX11 VFG clean witness byte count");
      std::memcpy(packed.data(), pixels.data(), pixels.size());
      Check(std::ranges::all_of(packed, [expected](uint32_t pixel) { return pixel == expected; }),
            "DX11 VFG original packed clean or complete B pixels");
    };
    constexpr std::array green{0.f, 1.f, 0.f, 1.f}, blue{0.f, 0.f, 1.f, 1.f}, red{1.f, 0.f, 0.f, 1.f};
    constexpr uint32_t PACKED_GREEN = 0xc00ffc00u, PACKED_BLUE = 0xfff00000u, PACKED_RED = 0xc00003ffu;
    uint32_t expected_bases = 0;
    const auto send = [&](const std::array<float, 4>& clean, const std::array<float, 4>& base, uint32_t packed_base) {
      context->ClearRenderTargetView(view.Get(), clean.data());
      Check(NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), nullptr)
                && NexusTemporalCaptureHostGuiFrontendDx11(frontend.Get(), application.Get(), layer.Get()),
            "DX11 VFG captures each distinct FX-after clean");
      context->ClearRenderTargetView(view.Get(), base.data());
      Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == S_OK, "DX11 VFG accepts each complete B once");
      ++expected_bases;
      Check(wait_until([&] {
        backend::WindowStatusDx12 status;
        test.async->Query(&status);
        return status.base_callbacks == expected_bases && status.generated_callbacks == 0;
      }), "DX11 VFG physical B progresses with old pack held");
      Check(physical_harness.present_count == expected_bases && test.submissions == expected_bases
                && test.prepared.final_color != test.prepared.complete_base && test.prepared.ui != nullptr,
            "DX11 VFG keeps each complete B and independent clean input");
      Check(test.output->Signal(physical_finished.Get(), expected_bases) == S_OK && wait_until([&] {
        return physical_finished->GetCompletedValue() == expected_bases;
      }), "DX11 VFG B backbuffer retires independently of model pack");
      gpu->Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu->RecordTextureReadback(backbuffer.Get(), transfer);
      gpu->Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
      gpu->Submit();
      expect_pixels(transfer, packed_base);
      return ComPtr<ID3D12Resource>(test.prepared.final_color);
    };
    const auto token = [](ID3D12Resource* clean) {
      ComPtr<IUnknown> lease;
      UINT bytes = sizeof(IUnknown*);
      if (FAILED(clean->GetPrivateData(backend::NVIDIA_VFG_DX11_CLEAN_BORROW, &bytes, lease.GetAddressOf()))) {
        return ComPtr<IUnknown>{};
      }
      Check(bytes == sizeof(IUnknown*) && lease != nullptr, "DX11 VFG clean borrowing token shape");
      return lease;
    };

    const auto old = send(green, red, PACKED_RED);
    Check(token(old.Get()) != nullptr && wait_until([&] {
      return clean_gate.retired_value.load(std::memory_order_acquire) != 0;
    }), "actual model pack waits on the original Bridge ready fence/value");
    const auto retirement_value = clean_gate.retired_value.load(std::memory_order_acquire);
    const auto produced = test.prepared.producer_fence->GetCompletedValue();
    Check(produced != UINT64_MAX && produced >= test.prepared.producer_value
              && clean_gate.retirement->GetCompletedValue() < retirement_value
              && clean_gate.copied->GetCompletedValue() == 0,
          "the old clean has been produced but its real pack has not retired");
    const auto second = send(blue, green, PACKED_GREEN);
    const auto second_lease = token(second.Get());
    Check(second != old && second_lease != nullptr, "DX11 VFG selects a different borrow slot for a new clean");
    const auto third = send(red, blue, PACKED_BLUE);
    const auto third_lease = token(third.Get());
    Check(third != old && third != second && third_lease != nullptr, "DX11 VFG can occupy the last independent slot");
    const auto fallback = send(blue, red, PACKED_RED);
    Check(fallback != old && fallback != second && fallback != third && token(fallback.Get()) == nullptr
              && clean_gate.retirement->GetCompletedValue() < retirement_value,
          "DX11 VFG exhausted pool uses the snapshot source while the old pack still owns its clean");
    Check(clean_gate.gate->Signal(1) == S_OK && wait_until([&] {
      return clean_gate.copied->GetCompletedValue() == 1;
    }) && clean_gate.retirement->GetCompletedValue() >= retirement_value,
          "DX11 VFG old pack and its readback retire after opening only the model queue");
    expect_pixels(clean_pixels, PACKED_GREEN);
    frontend.Reset();
    Check(worker_exited.wait_for(2s) == std::future_status::ready, "DX11 VFG borrow worker exits");
    return;
  }
  backend::VfgStatusDxgi status;
  size = sizeof(status);
  Check(frontend->GetPrivateData(backend::NVIDIA_VFG_STATUS_DXGI, &size, &status) == S_OK
            && size == sizeof(status) && status == STATUS,
        "DX11 frontend exposes its physical owner's VFG status");
  ComPtr<ID3D11Texture2D> application;
  ComPtr<ID3D11RenderTargetView> view;
  ComPtr<ID3D12Resource> physical_buffer;
  Check(frontend->GetBuffer(0, IID_PPV_ARGS(&application)) == S_OK
            && device->CreateRenderTargetView(application.Get(), nullptr, &view) == S_OK
            && test.physical->GetBuffer(0, IID_PPV_ARGS(&physical_buffer)) == S_OK,
        "DX11 drawable and separate physical D3D12 buffer");
  Check(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && test.tests == 1 && test.source_prepares == 0
            && test.owner_prepares == 0 && test.submissions == 0,
        "DX11 VFG TEST reaches the owner without closing a source");
  constexpr std::array pre_effects{1.f, 0.f, 0.f, 1.f};
  constexpr std::array final_color{0.f, 1.f, 0.f, 1.f};
  constexpr std::array repaint{0.f, 0.f, 1.f, 1.f};
  context->ClearRenderTargetView(view.Get(), pre_effects.data());
  Check(NexusTemporalCapturePreEffectsFrontendDx11(frontend.Get()), "DX11 VFG distinct pre-effects capture");
  context->ClearRenderTargetView(view.Get(), final_color.data());
  constexpr UINT nonblocking_flags = DXGI_PRESENT_ALLOW_TEARING | DXGI_PRESENT_DO_NOT_WAIT;
  Check(frontend->Present(1, nonblocking_flags) == DXGI_ERROR_INVALID_CALL && test.source_prepares == 0
            && test.owner_prepares == 0 && test.presents == 0 && test.submissions == 0,
        "DX11 VFG rejects tearing with synchronized Present without consuming the source");
  Check(frontend->Present(0, nonblocking_flags) == DXGI_ERROR_WAS_STILL_DRAWING
            && test.source_prepares == 1 && test.owner_prepares == 1 && test.presents == 1 && test.submissions == 1
            && test.present_sync == 0 && test.present_flags == nonblocking_flags
            && test.submitted_result == DXGI_ERROR_WAS_STILL_DRAWING,
        "DX11 VFG keeps B pending when physical owner returns busy");
  const auto initial_source = test.source;
  Check(initial_source.application == frontend.Get() && initial_source.application_color == application.Get()
            && initial_source.shared_color != nullptr && initial_source.shared_color != physical_buffer.Get()
            && initial_source.pre_effects_color != nullptr && initial_source.pre_effects_color != initial_source.shared_color
            && initial_source.producer_fence != nullptr && initial_source.pre_effects_fence == initial_source.producer_fence
            && initial_source.pre_effects_value != 0 && initial_source.producer_value > initial_source.pre_effects_value
            && initial_source.buffer_generation != 0 && initial_source.application_attempt == test.submitted_attempt
            && test.prepared.final_color == initial_source.shared_color && test.prepared.complete_base == initial_source.shared_color
            && test.prepared.color_state == D3D12_RESOURCE_STATE_COMMON
            && test.prepared.producer_fence == initial_source.producer_fence && test.prepared.producer_value == initial_source.producer_value,
        "DX11 VFG receives the final shared color and its exact producer point");
  const auto expect_closed_color = [&](uint32_t expected) {
    auto* image = test.prepared.complete_base;
    auto transfer = gpu->CreateTextureTransfer(image);
    // The Bridge has already queued its wait on this same queue.
    gpu->Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu->RecordTextureReadback(image, transfer);
    gpu->Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu->Submit();
    const auto completed = test.source.producer_fence->GetCompletedValue();
    const auto pixels = gpu->ReadTexture(transfer);
    std::array<uint32_t, 64> packed{};
    Check(pixels.size() == sizeof(packed), "DX11 VFG R10 readback extent");
    std::memcpy(packed.data(), pixels.data(), pixels.size());
    Check(completed != UINT64_MAX && completed >= test.source.producer_value
              && std::ranges::all_of(packed, [expected](uint32_t pixel) { return pixel == expected; }),
          "DX11 VFG closed B pixels after the real shared producer fence");
  };
  constexpr uint32_t PACKED_GREEN = 0xc00ffc00u, PACKED_BLUE = 0xfff00000u;
  expect_closed_color(PACKED_GREEN);

  backend::ApplicationFrameIdentityDxgi identity;
  size = sizeof(identity);
  Check(frontend->GetPrivateData(backend::NVIDIA_VFG_RETRY_DXGI, &size, &identity) == S_OK
            && size == sizeof(identity) && identity.buffer_generation == initial_source.buffer_generation
            && identity.application_attempt == initial_source.application_attempt,
        "DX11 VFG publishes the pending attempt identity");
  context->ClearRenderTargetView(view.Get(), repaint.data());
  context->Flush();
  Check(!NexusTemporalCapturePreEffectsFrontendDx11(frontend.Get())
            && frontend->Present(1, 0) == S_OK && test.presents == 2 && test.present_sync == 1 && test.present_flags == 0
            && test.submissions == 2 && test.submitted_result == S_OK
            && test.source_prepares == 1 && test.owner_prepares == 1
            && test.submitted_attempt == initial_source.application_attempt,
        "DX11 VFG retry without tearing keeps the same B when switching to blocking sync");
  expect_closed_color(PACKED_GREEN);
  ComPtr<ID3D11Texture2D> current;
  size = sizeof(identity);
  Check(frontend->GetPrivateData(backend::NVIDIA_VFG_RETRY_DXGI, &size, &identity) == DXGI_ERROR_NOT_FOUND
            && frontend->GetBuffer(0, IID_PPV_ARGS(&current)) == S_OK && current == application
            && frontend->GetCurrentBackBufferIndex() == 0,
        "DX11 VFG accepted B clears retry while the application buffer stays stable");

  Check(NexusTemporalObserveHostGuiFrontendDx11(frontend.Get(), nullptr)
            && frontend->Present(0, 0) == S_OK && test.source_prepares == 2 && test.owner_prepares == 2
            && test.source.application_attempt == initial_source.application_attempt + 1
            && test.source.producer_value > initial_source.producer_value
            && test.prepared.enabled && test.prepared.ui == nullptr
            && test.prepared.final_color == test.prepared.complete_base
            && test.prepared.producer_value == test.source.producer_value,
        "DX11 VFG missing GUI layer uses the next exact closed B as its final color");
  expect_closed_color(PACKED_BLUE);

  ComPtr<ID3D11Device5> fence_device;
  ComPtr<ID3D11DeviceContext4> fence_context;
  ComPtr<ID3D11Fence> gate11;
  Check(device.As(&fence_device) == S_OK && context.As(&fence_context) == S_OK
            && fence_device->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&gate11)) == S_OK,
        "DX11 VFG creates a shared final-B gate");
  HANDLE fence_handle = nullptr;
  Check(gate11->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &fence_handle) == S_OK,
        "DX11 VFG exports the test gate");
  const std::unique_ptr<void, decltype(&CloseHandle)> shared_handle(fence_handle, CloseHandle);
  ComPtr<ID3D12Fence> gate12;
  Check(gpu->device->OpenSharedHandle(shared_handle.get(), IID_PPV_ARGS(&gate12)) == S_OK
            && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&test.input_read)) == S_OK
            && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&test.base_read)) == S_OK,
        "DX11 VFG opens the final-B gate and observes both queue positions");
  const auto signal_gate = [](ID3D12Fence* fence) { fence->Signal(1); };
  const std::unique_ptr<ID3D12Fence, decltype(signal_gate)> release_gate(gate12.Get(), signal_gate);
  const D3D11_TEXTURE2D_DESC layer_desc{.Width = 8, .Height = 8, .MipLevels = 1, .ArraySize = 1,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0},
      .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET};
  ComPtr<ID3D11Texture2D> layer;
  Check(device->CreateTexture2D(&layer_desc, nullptr, &layer) == S_OK, "DX11 VFG prepares a separate GUI texture");
  context->ClearRenderTargetView(view.Get(), final_color.data());
  Check(NexusTemporalCaptureHostGuiFrontendDx11(frontend.Get(), application.Get(), layer.Get())
            && fence_context->Wait(gate11.Get(), 1) == S_OK,
        "DX11 VFG captures the complete clean color before the gated B");
  context->ClearRenderTargetView(view.Get(), repaint.data());
  Check(frontend->Present(0, nonblocking_flags) == S_OK && test.prepared.ui != nullptr
            && test.prepared.final_color != test.prepared.complete_base
            && test.prepared.complete_base == test.source.shared_color,
        "DX11 VFG passes separate input layers and the actual closed B");
  const std::unique_ptr<void, decltype(&CloseHandle)> input_ready(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
  const std::unique_ptr<void, decltype(&CloseHandle)> base_ready(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
  Check(input_ready != nullptr && base_ready != nullptr
            && test.input_read->SetEventOnCompletion(1, input_ready.get()) == S_OK
            && test.base_read->SetEventOnCompletion(1, base_ready.get()) == S_OK,
        "DX11 VFG registers both test events");
  if (metadata_prepare) {
    Check(test.prepared.producer_value < test.source.producer_value
              && WaitForSingleObject(input_ready.get(), 1000) == WAIT_OBJECT_0,
          "DX11 VFG early input reaches the owner while final B is outstanding");
  } else {
    Check(test.prepared.producer_value == test.source.producer_value
              && WaitForSingleObject(input_ready.get(), 25) == WAIT_TIMEOUT,
          "DX11 VFG original callback retains the queued closed-B dependency");
  }
  Check(test.source.producer_fence->GetCompletedValue() < test.source.producer_value
            && test.base_read->GetCompletedValue() == 0,
        "DX11 VFG physical B reader still waits for the real producer");
  Check(gate12->Signal(1) == S_OK && WaitForSingleObject(base_ready.get(), 1000) == WAIT_OBJECT_0
            && test.input_read->GetCompletedValue() == 1,
        "DX11 VFG finishes the real B after releasing its gate");
  expect_closed_color(PACKED_BLUE);

  UINT physical_presents = 0;
  Check(test.physical->GetLastPresentCount(&physical_presents) == S_OK && physical_presents == 0,
        "DX11 VFG fixture never flips the physical chain");
}

inline void Run(d3d12_test::Gpu* gpu, bool metadata_prepare = false) {
  RunCase(gpu, metadata_prepare, false);
  if (metadata_prepare) {
    RunCase(gpu, true, true);
    for (auto owner : {VideoOwner::DIRECT, VideoOwner::MANAGED, VideoOwner::VFG}) RunCase(gpu, true, false, owner);
    std::cout << "PASS VIDEO_HOST_FX paths=direct,managed,vfg once=1 dirty=1 retry=1 evidence=WARP+MOCK\n";
  }
}
}  // namespace standalone_vfg_dx11_cases
