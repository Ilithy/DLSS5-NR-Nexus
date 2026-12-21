/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#define NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT 1
#include "../host_gui_dx12.hpp"
#include "../temporal_dxgi.hpp"
#include "d3d12_test_gpu.hpp"

namespace {
using namespace renodx::addons::dlss5::host_gui_dx12;
using internal::ComPtr;
namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
namespace backend = renodx::addons::dlss5::temporal_backend;

struct TestVideoOutput final : backend::VideoOutputDx12 {
  ULONG references = 1;
  UINT scale = 2, records = 0, submissions = 0, presentations = 0, retirements = 0;
  HRESULT record_result = S_OK, last_present = E_FAIL;
  bool submit_prefix = false;
  ID3D12Resource* host_edit = nullptr;
  backend::VideoFrameDx12 last;
  ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;

  ULONG AddRef() noexcept override { return ++references; }
  ULONG Release() noexcept override { return --references; }
  void RetireBuffers() noexcept override {
    if (fence && fence->GetCompletedValue() >= value) ++retirements;
  }
  backend::VideoExtent Destination(HWND, backend::VideoExtent source, bool) const noexcept override {
    return {source.width * scale, source.height * scale};
  }
  HRESULT Record(const backend::VideoFrameDx12& frame) noexcept override {
    ++records;
    last = frame;
    if (frame.input == nullptr || frame.output == nullptr || frame.input == frame.output
        || frame.commands == nullptr || frame.queue == nullptr) return E_INVALIDARG;
    const auto input = frame.input->GetDesc();
    const auto output = frame.output->GetDesc();
    const auto flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (input.Format != DXGI_FORMAT_R8G8B8A8_UNORM || output.Format != input.Format
        || output.Width != input.Width * scale || output.Height != input.Height * scale
        || (output.Flags & flags) != flags) return E_INVALIDARG;
    // Tile the input so readback can prove that every output quadrant came
    // from the reconstructed and channel-converted image.
    D3D12_RESOURCE_BARRIER barriers[]{
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {frame.input, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
         .Transition = {frame.output, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST}}};
    frame.commands->ResourceBarrier(2, barriers);
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = frame.input, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    const D3D12_TEXTURE_COPY_LOCATION target{.pResource = frame.output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    for (UINT y = 0; y < scale; ++y) {
      for (UINT x = 0; x < scale; ++x) {
        frame.commands->CopyTextureRegion(&target, x * static_cast<UINT>(input.Width), y * input.Height, 0, &source, nullptr);
      }
    }
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    frame.commands->ResourceBarrier(2, barriers);
    if (host_edit) {
      backend::CopyVideoColor(frame.commands, host_edit, frame.output);
      *frame.edit = {.nr_edited = true, .nr_workload = 72};
    }
    if (submit_prefix && (!frame.prefix || FAILED(frame.prefix->Submit(frame.queue, frame.commands)))) return E_FAIL;
    return record_result;
  }
  void Submitted(ID3D12Fence* producer, uint64_t signal) noexcept override {
    ++submissions;
    fence = producer;
    value = signal;
  }
  void Presented(HRESULT result) noexcept override {
    ++presentations;
    last_present = result;
  }
};

struct Delivery {
  ComPtr<IDXGISwapChain4> physical;
  ID3D12Resource* clean = nullptr;
  ID3D12Resource* layer = nullptr;
  backend::WindowResult result = backend::WindowResult::FAILED;
  uint64_t attempt = 0;
  HRESULT present_result = S_OK;
  TestVideoOutput* video = nullptr;
  backend::VideoEdit edit;
  bool vfg = false, enabled = false, offer_midpoint = false;
};

void CheckVideoFrontendDelivery(d3d12_test::Gpu& gpu, dxgi::CreateFrontendDx12 create, Delivery* delivery) {
  using d3d12_test::Check;
  TestVideoOutput video;
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  create.abi_version = backend::VIDEO_FRONTEND_ABI_VERSION;
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::INVALID_INPUT,
        "the video ABI requires a filter");
  create.video = delivery->video = &video;
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::READY
            && video.references == 2, "the video frontend retains its filter");
  DXGI_SWAP_CHAIN_DESC1 logical{}, output{};
  DXGI_SWAP_CHAIN_DESC legacy{};
  UINT active = 0, size = sizeof(active);
  Check(SUCCEEDED(frontend->GetPrivateData(backend::VIDEO_OUTPUT_DXGI, &size, &active)) && active == 1
            && SUCCEEDED(frontend->GetDesc1(&logical)) && logical.Width == 8 && logical.Height == 8
            && logical.Format == DXGI_FORMAT_B8G8R8A8_UNORM && SUCCEEDED(frontend->GetDesc(&legacy))
            && legacy.BufferDesc.Width == 8 && legacy.BufferDesc.Height == 8
            && SUCCEEDED(delivery->physical->GetDesc1(&output)) && output.Width == 16 && output.Height == 16
            && output.Format == DXGI_FORMAT_R8G8B8A8_UNORM, "logical BGRA and physical RGBA extents");
  constexpr UINT WAITABLE = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
  Check(!((output.Flags | logical.Flags | legacy.Flags) & WAITABLE) && !frontend->GetFrameLatencyWaitableObject(),
        "video preserves the application's frame latency policy");
  UINT width = 0, height = 0;
  Check(FAILED(frontend->SetSourceSize(9, 4)) && FAILED(frontend->SetSourceSize(0, 4))
            && SUCCEEDED(frontend->SetSourceSize(6, 5)) && SUCCEEDED(frontend->GetSourceSize(&width, &height))
            && width == 6 && height == 5 && SUCCEEDED(delivery->physical->GetSourceSize(&width, &height))
            && width == 12 && height == 10 && SUCCEEDED(frontend->SetSourceSize(8, 8)), "logical source crop");
  ComPtr<ID3D12Resource> application, physical;
  const auto index = frontend->GetCurrentBackBufferIndex();
  Check(SUCCEEDED(frontend->GetBuffer(index, IID_PPV_ARGS(&application))) && application->GetDesc().Width == 8
            && SUCCEEDED(delivery->physical->GetBuffer(index, IID_PPV_ARGS(&physical))) && physical->GetDesc().Width == 16,
        "distinct video input and presentation buffers");
  auto upload = gpu.CreateTextureTransfer(application.Get());
  backend::VideoHostColorDxgi route;
  size = sizeof(route);
  Check(frontend->GetPrivateData(backend::VIDEO_HOST_COLOR_DXGI, &size, &route) == S_OK && size == sizeof(route)
            && route.queue == gpu.queue.Get() && route.run, "DX12 video host route uses the application queue");
  const auto identity = [&] {
    backend::ApplicationFrameIdentityDxgi frame;
    UINT bytes = sizeof(frame);
    Check(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &bytes, &frame) == S_OK, "DX12 frame identity");
    return frame;
  };
  const auto scaled = identity();
  Check(route.run(frontend.Get(), scaled, application.Get()) == S_FALSE && video.records == 0,
        "DX12 upscaling retains the final-resolution video pass");
  std::array<uint32_t, 64> pixels;
  pixels.fill(0xff112233u);
  gpu.Transition(application.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(application.Get(), upload, reinterpret_cast<const uint8_t*>(pixels.data()), sizeof(pixels), 8 * 4);
  gpu.Transition(application.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
  gpu.Submit();
  Check(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && video.records == 0 && video.presentations == 0,
        "a TEST present does not process video");
  const backend::HostGuiDrawDx12 draw{.frontend = frontend.Get(), .queue = gpu.queue.Get(),
      .complete_base = application.Get(), .buffer_index = index};
  Check(dxgi::ObserveHostGuiDx12(&draw) == 0, "a video frame cannot publish low-resolution GUI layers");
  delivery->present_result = DXGI_ERROR_WAS_STILL_DRAWING;
  Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
            && video.last_present == DXGI_ERROR_WAS_STILL_DRAWING && video.presentations == 1
            && video.records == 1 && video.submissions == 1 && video.fence != nullptr && video.value != 0
            && video.last.application == frontend.Get() && video.last.queue == gpu.queue.Get()
            && video.last.application_attempt == delivery->attempt && delivery->result == backend::WindowResult::READY
            && delivery->enabled, "the FG owner interpolates the composited video frame with its producer fence");
  delivery->present_result = S_OK;
  Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == S_OK && video.records == 1 && video.submissions == 1
            && video.presentations == 2 && video.last_present == S_OK, "a retry only repeats presentation");
  const auto first = video.last;
  gpu.Write(application.Get(), 0x42);
  gpu.Submit();
  Check(dxgi::ObserveHostGuiDx12(&draw) == 0, "a second GUI draw stays on the application image");
  RECT dirty{0, 0, 4, 8};
  const DXGI_PRESENT_PARAMETERS parameters{.DirtyRectsCount = 1, .pDirtyRects = &dirty};
  Check(frontend->Present1(0, 0, &parameters) == S_OK && delivery->result == backend::WindowResult::DISABLED
            && video.last.slot != first.slot && video.last.output != first.output && video.records == 2,
        "a partial GUI redraw delivers the complete B from a separate video slot without interpolation");
  const auto readback = gpu.CreateTextureTransfer(physical.Get());
  gpu.Transition(physical.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(physical.Get(), readback);
  gpu.Transition(physical.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
  gpu.Submit();
  const auto data = gpu.ReadTexture(readback);
  for (size_t pixel = 0; pixel < 16 * 16; ++pixel) {
    uint32_t actual = 0;
    std::memcpy(&actual, data.data() + pixel * 4, sizeof(actual));
    Check(actual == (pixel % 8 < 4 ? 0x42424242u : 0xff332211u), "video sees the complete dirty update after BGRA conversion");
  }
  const auto retired = video.retirements;
  Check(FAILED(frontend->ResizeBuffers(2, 12, 6, DXGI_FORMAT_UNKNOWN, 0)) && video.retirements == retired,
        "a live application buffer blocks resize before video buffer retirement");
  application.Reset();
  physical.Reset();
  const UINT nodes[]{0, 0};
  IUnknown* queues[]{gpu.queue.Get(), gpu.queue.Get()};
  video.scale = 1;
  Check(SUCCEEDED(frontend->ResizeBuffers1(2, 12, 6, DXGI_FORMAT_R8G8B8A8_UNORM, 0, nodes, queues))
            && video.retirements == retired + 1
            && SUCCEEDED(frontend->GetDesc1(&logical)) && logical.Width == 12 && logical.Height == 6
            && SUCCEEDED(delivery->physical->GetDesc1(&output)) && output.Width == 12 && output.Height == 6,
        "ResizeBuffers1 recomputes the video destination at native scale");
  NexusTemporalConfigureFrontendDx12(owner, nullptr);
  Check(SUCCEEDED(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&application)))
            && SUCCEEDED(delivery->physical->GetBuffer(delivery->physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&physical)))
            && application != physical, "direct video keeps the application buffer private at native scale");
  gpu.Write(application.Get(), 0x64);
  gpu.Submit();
  video.submit_prefix = true;
  video.record_result = E_ABORT;
  Check(frontend->Present(0, 0) == E_ABORT && video.submissions == 2 && video.presentations == 3,
        "an executed prefix with an abandoned tail does not publish a frame");
  video.record_result = S_FALSE;
  Check(frontend->Present(0, 0) == S_OK && video.submissions == 3 && video.presentations == 4
            && video.last.buffer_generation > first.buffer_generation, "native fallback is presented without FG");
  gpu.ExpectPixels(physical.Get(), 0x64);
  const auto edited = gpu.Texture(12, 6);
  gpu.Write(edited.Get(), 0x57);
  gpu.Submit();
  video.host_edit = edited.Get();
  const auto source = identity();
  const auto prior = video.records;
  Check(route.run(frontend.Get(), scaled, application.Get()) == S_FALSE
            && route.run(frontend.Get(), source, physical.Get()) == S_FALSE
            && route.run(frontend.Get(), source, application.Get()) == S_OK
            && route.run(frontend.Get(), source, application.Get()) == S_FALSE
            && video.records == prior + 1 && video.submissions == 4 && video.presentations == 4,
        "DX12 same-size video reaches the host once before presentation");
  gpu.ExpectPixels(application.Get(), 0x57);
  gpu.Write(application.Get(), 0x43);
  gpu.Submit();
  delivery->present_result = DXGI_ERROR_WAS_STILL_DRAWING;
  Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
            && video.last_present == DXGI_ERROR_WAS_STILL_DRAWING && video.presentations == 5
            && route.run(frontend.Get(), source, application.Get()) == S_FALSE, "DX12 retains the composited video retry");
  delivery->present_result = S_OK;
  const backend::HostGuiDrawDx12 retry_draw{.frontend = frontend.Get(), .queue = gpu.queue.Get(),
      .complete_base = application.Get(), .buffer_index = frontend->GetCurrentBackBufferIndex()};
  Check(dxgi::ObserveHostGuiDx12(&retry_draw) == 0 && frontend->Present(1, 0) == S_OK && video.records == prior + 1
            && video.submissions == 4 && video.presentations == 6 && video.last_present == S_OK,
        "DX12 video retry only repeats the final presentation");
  gpu.ExpectPixels(physical.Get(), 0x43);
  video.record_result = E_ABORT;
  Check(route.run(frontend.Get(), identity(), application.Get()) == E_ABORT
            && frontend->Present(0, 0) == S_OK && video.records == prior + 2
            && video.submissions == 4 && video.presentations == 6,
        "DX12 abandons a failed video prefix without a second evaluation or publication");
  gpu.ExpectPixels(physical.Get(), 0x43);
  video.host_edit = nullptr;
  application.Reset();
  physical.Reset();
  frontend.Reset();
  Check(video.references == 1 && video.fence->GetCompletedValue() >= video.value, "video output drained and released");

  delivery->physical.Reset();
  delivery->vfg = true;
  video.submit_prefix = false;
  video.scale = 2;
  video.record_result = S_OK;
  Check(NexusTemporalCreateNvidiaVfgFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::READY
            && SUCCEEDED(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&application))),
        "VFG can present converted video output");
  gpu.Write(application.Get(), 0x99);
  gpu.Submit();
  Check(frontend->Present(0, 0) == S_OK && delivery->result == backend::WindowResult::READY && delivery->enabled,
        "VFG receives the slot-owned filtered image");
  gpu.ExpectPixels(video.last.output, 0x99);
  application.Reset();
  Check(SUCCEEDED(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&application))),
        "next VFG input buffer");
  gpu.Write(application.Get(), 0x78);
  gpu.Submit();
  const backend::HostGuiDrawDx12 vfg_draw{.frontend = frontend.Get(), .queue = gpu.queue.Get(),
      .complete_base = application.Get(), .buffer_index = frontend->GetCurrentBackBufferIndex()};
  Check(dxgi::ObserveHostGuiDx12(&vfg_draw) == 0 && frontend->Present(0, 0) == S_OK
            && delivery->result == backend::WindowResult::READY && delivery->enabled,
        "VFG interpolates the filtered base when the GUI is already composited");
  gpu.ExpectPixels(video.last.output, 0x78);
  delivery->offer_midpoint = true;
  Check(frontend->Present(0, 0) == S_OK && delivery->result == backend::WindowResult::READY && !delivery->enabled,
        "video still refuses an unfiltered midpoint layer from the source");
  delivery->offer_midpoint = false;
  application.Reset();
  video.scale = 1;
  video.submit_prefix = true;
  size = sizeof(route);
  Check(SUCCEEDED(frontend->ResizeBuffers(2, 8, 8, DXGI_FORMAT_UNKNOWN, 0))
            && SUCCEEDED(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&application)))
            && application->GetDesc().Format == DXGI_FORMAT_B8G8R8A8_UNORM
            && frontend->GetPrivateData(backend::VIDEO_HOST_COLOR_DXGI, &size, &route) == S_OK,
        "native-scale VFG retains the BGRA application buffer");
  const auto rgba_edit = gpu.Texture(8, 8);
  auto rgba_upload = gpu.CreateTextureTransfer(rgba_edit.Get());
  gpu.Write(application.Get(), 0x51);
  gpu.Transition(rgba_edit.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu.UploadTexture(rgba_edit.Get(), rgba_upload, reinterpret_cast<const uint8_t*>(pixels.data()), sizeof(pixels), 8 * 4);
  gpu.Transition(rgba_edit.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  gpu.Submit();
  const auto previous = video.records;
  video.host_edit = rgba_edit.Get();
  Check(route.run(frontend.Get(), identity(), application.Get()) == S_OK, "BGRA video reaches the host before FX");
  const auto bgra_readback = gpu.CreateTextureTransfer(application.Get());
  gpu.Transition(application.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(application.Get(), bgra_readback);
  gpu.Transition(application.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
  gpu.Submit();
  const auto bgra_pixels = gpu.ReadTexture(bgra_readback);
  for (size_t pixel = 0; pixel < 8 * 8; ++pixel) {
    uint32_t actual = 0;
    std::memcpy(&actual, bgra_pixels.data() + pixel * 4, sizeof(actual));
    Check(actual == 0xff332211u, "the host sees the edited image with red and blue in BGRA order");
  }
  gpu.Write(application.Get(), 0x39);
  gpu.Submit();
  const backend::HostGuiDrawDx12 gui_after_fx{.frontend = frontend.Get(), .queue = gpu.queue.Get(),
      .complete_base = application.Get(), .buffer_index = frontend->GetCurrentBackBufferIndex()};
  Check(dxgi::ObserveHostGuiDx12(&gui_after_fx) == 0 && frontend->Present(0, 0) == S_OK
            && delivery->result == backend::WindowResult::READY && delivery->enabled
            && delivery->edit.nr_edited && delivery->edit.nr_workload == 72 && video.records == previous + 1,
        "VFG receives the video edit with the later FX and composited GUI fence");
  gpu.ExpectPixels(video.last.output, 0x39);
  video.host_edit = nullptr;
  application.Reset();
  Check(SUCCEEDED(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&application))),
        "next native VFG input");
  gpu.Write(application.Get(), 0x67);
  gpu.Submit();
  RECT scroll{0, 0, 4, 8};
  POINT offset{4, 0};
  const DXGI_PRESENT_PARAMETERS update{.DirtyRectsCount = 1, .pDirtyRects = &dirty,
                                       .pScrollRect = &scroll, .pScrollOffset = &offset};
  Check(frontend->Present1(0, 0, &update) == S_OK && video.records == previous + 2,
        "the next partial update closes the unedited image");
  const auto restored = gpu.CreateTextureTransfer(video.last.output);
  gpu.Transition(video.last.output, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu.RecordTextureReadback(video.last.output, restored);
  gpu.Transition(video.last.output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  gpu.Submit();
  const auto partial = gpu.ReadTexture(restored);
  for (size_t byte = 0; byte < partial.size(); ++byte) {
    Check(partial[byte] == (byte % 32 < 16 ? 0x67 : 0x51), "unchanged BGRA pixels come from the pre-video image");
  }
  frontend.Reset();
  delivery->video = nullptr;
}

void CheckBgraFrontendDelivery() {
  using d3d12_test::Check;
  d3d12_test::Gpu gpu;
  constexpr DXGI_FORMAT bgra = DXGI_FORMAT_B8G8R8A8_UNORM;
  constexpr DXGI_FORMAT rgba = DXGI_FORMAT_R8G8B8A8_UNORM;
  const auto clean = gpu.Texture(8, 8, bgra);
  const auto layer = gpu.Texture(8, 8, rgba);
  Delivery delivery{.clean = clean.Get(), .layer = layer.Get()};
  const DXGI_SWAP_CHAIN_DESC1 description{.Width = 8, .Height = 8, .Format = bgra, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .Scaling = DXGI_SCALING_STRETCH,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
  const dxgi::CreateFrontendDx12 create{
      .window = {.queue = gpu.queue.Get(), .factory = gpu.factory.Get(), .description = &description, .observer_context = &delivery},
      .functions = {
          .create = +[](const backend::CreateWindowDx12* window, void** owner, IDXGISwapChain4** output) noexcept {
            auto* state = static_cast<Delivery*>(window->observer_context);
            ComPtr<IDXGIFactory2> factory;
            ComPtr<IDXGISwapChain1> swapchain;
            if (FAILED(window->factory->QueryInterface(IID_PPV_ARGS(&factory)))
                || FAILED(factory->CreateSwapChainForComposition(window->queue, window->description, nullptr, &swapchain))
                || FAILED(swapchain.As(&state->physical))) return backend::WindowResult::FAILED;
            if (state->vfg && FAILED(state->physical->SetPrivateData(backend::NVIDIA_VFG_PHYSICAL_OUTPUT,
                    sizeof(backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION), &backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION))) {
              return backend::WindowResult::FAILED;
            }
            *owner = state;
            return SUCCEEDED(state->physical.CopyTo(output)) ? backend::WindowResult::READY : backend::WindowResult::FAILED;
          },
          .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
            auto& state = *static_cast<Delivery*>(owner);
            ComPtr<ID3D12Resource> back;
            state.enabled = frame->enabled;
            bool valid = SUCCEEDED(state.physical->GetBuffer(state.physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&back)))
                         && back->GetDesc().Format == rgba && frame->producer_fence != nullptr && frame->producer_value != 0;
            if (state.video != nullptr) {
              auto* base = state.vfg ? state.video->last.output : back.Get();
              valid = valid && frame->complete_base == base && frame->final_color == base && frame->ui == nullptr
                      && frame->media.interpolation_ui == nullptr
                      && frame->producer_fence == state.video->fence.Get()
                      && (state.video->host_edit ? frame->producer_value > state.video->value
                                                 : frame->producer_value == state.video->value);
            } else {
              valid = valid && frame->complete_base == back.Get() && frame->final_color == state.clean
                      && frame->ui == state.layer && frame->premultiplied_ui;
            }
            receipt->result = valid ? backend::WindowResult::READY : backend::WindowResult::INVALID_INPUT;
            return receipt->result;
          },
          .disable = +[](void*) noexcept {},
          .observe_present = +[](void*, HRESULT) noexcept {},
          .begin_resize = +[](void*) noexcept {},
          .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return backend::WindowResult::READY; },
          .query = +[](void*, backend::WindowStatusDx12*) noexcept {},
          .destroy = +[](void*) noexcept {},
          .present = +[](void* owner, UINT, UINT, backend::WindowReceiptDx12*) noexcept {
            return static_cast<Delivery*>(owner)->present_result;
          }},
      .callbacks = {
          .prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void* context) noexcept {
            auto& state = *static_cast<Delivery*>(context);
            if (state.video != nullptr) {
              state.edit = source->video_edit;
              // Even a source callback that offers its unfiltered color must
              // not replace the high-resolution image consumed by the owner.
              frame->final_color = source->closed_color;
              frame->producer_fence = nullptr;
              frame->producer_value = 0;
              if (state.offer_midpoint) {
                frame->media = {.identified = true, .interpolation_ui_known = true, .interpolation_ui = state.layer};
              }
            }
            frame->enabled = true;
            return true;
          },
          .submitted = +[](const dxgi::Dx12SourceFrame* source, const backend::WindowReceiptDx12* receipt,
                           HRESULT, void* context) noexcept {
            auto& state = *static_cast<Delivery*>(context);
            state.result = receipt->result;
            state.attempt = source->application_attempt;
          },
          .context = &delivery}};
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  Check(NexusTemporalCreateFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::READY, "BGRA GUI frontend");
  ComPtr<ID3D12Resource> application;
  const auto index = frontend->GetCurrentBackBufferIndex();
  Check(SUCCEEDED(frontend->GetBuffer(index, IID_PPV_ARGS(&application))) && application->GetDesc().Format == bgra,
        "GUI draw keeps the BGRA application buffer");
  const backend::HostGuiDrawDx12 draw{.frontend = frontend.Get(), .queue = gpu.queue.Get(),
      .complete_base = application.Get(), .buffer_index = index};
  const auto ticket = dxgi::ObserveHostGuiDx12(&draw);
  Check(ticket != 0, "BGRA GUI draw gets a ticket");
  ComPtr<ID3D12Fence> producer, reader;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&producer)))
            && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&reader)))
            && SUCCEEDED(gpu.queue->Signal(producer.Get(), 1)), "GUI publication fences");
  const auto wrong_layer = gpu.Texture(8, 8, bgra);
  backend::HostGuiFrameDx12 capture{.draw = draw, .clean_fx = clean.Get(), .layer = wrong_layer.Get(),
      .producer_fence = producer.Get(), .reader_fence = reader.Get(), .value = 1};
  Check(!dxgi::PublishHostGuiDx12(ticket, &capture), "GUI rejects the layer in application format");
  capture.layer = layer.Get();
  Check(dxgi::PublishHostGuiDx12(ticket, &capture), "GUI publishes the layer in physical format");
  Check(frontend->Present(0, 0) == S_OK && delivery.result == backend::WindowResult::READY && delivery.attempt == 1,
        "same-attempt BGRA GUI and full RGBA B reach the owner");
  gpu.Submit();
  Check(reader->GetCompletedValue() == 1, "the frontend retires the published GUI read");
  application.Reset();
  frontend.Reset();
  delivery.physical.Reset();
  CheckVideoFrontendDelivery(gpu, create, &delivery);
}

bool CreateGuiDraw(ID3D12Device* device, DXGI_FORMAT format, const std::filesystem::path& source,
                   uint32_t color, ID3D12RootSignature** root, ID3D12PipelineState** pipeline,
                   ID3D12Resource** vertices) {
  constexpr char fixture[] = R"(
cbuffer Transform : register(b0) { float4x4 projection; };
Texture2D<float4> image : register(t0);
SamplerState linear_clamp : register(s0);
struct Vertex { float2 pos : POSITION; float2 uv : TEXCOORD; float4 color : COLOR; };
struct Pixel { float4 pos : SV_Position; float4 color : COLOR; float2 uv : TEXCOORD; };
Pixel VS(Vertex vertex) {
  Pixel result;
  result.pos = mul(projection, float4(vertex.pos, 0, 1));
  result.uv = vertex.uv;
  result.color = vertex.color;
  return result;
}
float4 PS(Pixel pixel) : SV_Target0 { return image.Sample(linear_clamp, pixel.uv) * pixel.color; }
void PSWithCoverage(Pixel pixel, out float4 base : SV_Target0, out float4 layer : SV_Target1) {
  base = image.Sample(linear_clamp, pixel.uv) * pixel.color;
  layer = base;
}
)";
  ComPtr<ID3DBlob> vertex, pixel, signature;
  if (source.empty()) {
    if (FAILED(D3DCompile(fixture, sizeof(fixture) - 1, nullptr, nullptr, nullptr, "VS", "vs_5_0", 0, 0, &vertex, nullptr))
        || FAILED(D3DCompile(fixture, sizeof(fixture) - 1, nullptr, nullptr, nullptr, "PS", "ps_5_0", 0, 0, &pixel, nullptr))) {
      return false;
    }
  } else if (FAILED(D3DReadFileToBlob((source / "imgui_vs_4_0.cso").c_str(), &vertex))
             || FAILED(D3DReadFileToBlob((source / "imgui_ps_4_0.cso").c_str(), &pixel))) {
    return false;
  }
  const D3D12_DESCRIPTOR_RANGE range{.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1};
  const std::array parameters{
      D3D12_ROOT_PARAMETER{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                           .Constants = {.Num32BitValues = 18}},
      D3D12_ROOT_PARAMETER{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                           .DescriptorTable = {1, &range}, .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL}};
  const D3D12_STATIC_SAMPLER_DESC sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                         .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                         .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                         .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                         .ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS,
                                         .MaxLOD = D3D12_FLOAT32_MAX,
                                         .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL};
  const D3D12_ROOT_SIGNATURE_DESC layout{.NumParameters = static_cast<UINT>(parameters.size()),
                                         .pParameters = parameters.data(),
                                         .NumStaticSamplers = 1, .pStaticSamplers = &sampler,
                                         .Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
  if (FAILED(D3D12SerializeRootSignature(&layout, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr))
      || FAILED(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                            __uuidof(ID3D12RootSignature), reinterpret_cast<void**>(root)))) return false;
  const std::array inputs{
      D3D12_INPUT_ELEMENT_DESC{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(ImDrawVert, pos)},
      D3D12_INPUT_ELEMENT_DESC{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(ImDrawVert, uv)},
      D3D12_INPUT_ELEMENT_DESC{"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(ImDrawVert, col)}};
  D3D12_GRAPHICS_PIPELINE_STATE_DESC stock{};
  stock.pRootSignature = *root;
  stock.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
  stock.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
  stock.BlendState.RenderTarget[0] = {
      .BlendEnable = TRUE,
      .SrcBlend = D3D12_BLEND_SRC_ALPHA,
      .DestBlend = D3D12_BLEND_INV_SRC_ALPHA,
      .BlendOp = D3D12_BLEND_OP_ADD,
      .SrcBlendAlpha = D3D12_BLEND_ONE,
      .DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA,
      .BlendOpAlpha = D3D12_BLEND_OP_ADD,
      .RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL};
  stock.SampleMask = UINT_MAX;
  stock.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  stock.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  stock.RasterizerState.DepthClipEnable = TRUE;
  stock.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
  stock.InputLayout = {inputs.data(), static_cast<UINT>(inputs.size())};
  stock.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  stock.NumRenderTargets = 1;
  stock.RTVFormats[0] = format;
  stock.SampleDesc.Count = 1;
  if (FAILED(device->CreateGraphicsPipelineState(
          &stock, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(pipeline)))) return false;
  if (source.empty() && format != DXGI_FORMAT_R10G10B10A2_UNORM) {
    // The production SDR capture recognizes only the stock shader. Supply
    // the fixture's own MRT variant to exercise the same draw and packing.
    UINT existing_bytes = 0;
    if (SUCCEEDED((*pipeline)->GetPrivateData(internal::PRECISION_GUI_PSO, &existing_bytes, nullptr))) return false;
    ComPtr<ID3DBlob> paired;
    if (FAILED(D3DCompile(fixture, sizeof(fixture) - 1, nullptr, nullptr, nullptr, "PSWithCoverage", "ps_5_0",
                          0, 0, &paired, nullptr))) return false;
    auto capture = stock;
    capture.PS = {paired->GetBufferPointer(), paired->GetBufferSize()};
    capture.NumRenderTargets = 2;
    capture.RTVFormats[1] = internal::HDR_LAYER_FORMAT;
    capture.BlendState.IndependentBlendEnable = TRUE;
    capture.BlendState.RenderTarget[1] = capture.BlendState.RenderTarget[0];
    ComPtr<ID3D12PipelineState> clone;
    if (FAILED(device->CreateGraphicsPipelineState(&capture, IID_PPV_ARGS(&clone)))
        || FAILED((*pipeline)->SetPrivateDataInterface(internal::PRECISION_GUI_PSO, clone.Get()))) return false;
  }

  const ImDrawVert data[] = {{{-1.f, 1.f}, {}, color}, {{3.f, 1.f}, {}, color}, {{-1.f, -3.f}, {}, color}};
  const D3D12_HEAP_PROPERTIES upload{.Type = D3D12_HEAP_TYPE_UPLOAD};
  const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = sizeof(data),
                                   .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
                                   .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  if (FAILED(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ,
                                             nullptr, __uuidof(ID3D12Resource), reinterpret_cast<void**>(vertices)))) return false;
  const D3D12_RANGE no_read{};
  void* mapped = nullptr;
  if (FAILED((*vertices)->Map(0, &no_read, &mapped))) return false;
  std::memcpy(mapped, data, sizeof(data));
  (*vertices)->Unmap(0, nullptr);
  return true;
}

bool CheckFormat(ID3D12Device* device, ID3D12CommandQueue* queue, DXGI_FORMAT format, bool native_pass,
                 bool overlap, const std::filesystem::path& shader_directory) {
  internal::Storage storage;
  const D3D12_RESOURCE_DESC image{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                  .Width = 1, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
                                  .Format = format, .SampleDesc = {1, 0},
                                  .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
  const bool hdr10 = format == DXGI_FORMAT_R10G10B10A2_UNORM;
  const bool bgra = format == DXGI_FORMAT_B8G8R8A8_UNORM;
  const auto layer_format = bgra ? DXGI_FORMAT_R8G8B8A8_UNORM : format;
  if (internal::GuiFormat(image) != format || !storage.Initialize(queue, device, image)) return false;
  auto* slot = storage.Acquire();
  if (slot == nullptr || slot->clean_fx->GetDesc().Format != format || slot->layer->GetDesc().Format != layer_format
      || slot->working_layer->GetDesc().Format != internal::HDR_LAYER_FORMAT) return false;

  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  ComPtr<ID3D12GraphicsCommandList4> pass;
  ComPtr<ID3D12Resource> base, reference_base, readback, vertices, white;
  ComPtr<ID3D12RootSignature> gui_root;
  ComPtr<ID3D12PipelineState> original, redirected;
  const uint32_t color = (hdr10 ? 0x40000000u : overlap ? 0x40000100u : bgra ? 0x800001ffu : 0x80000100u);
  if (!CreateGuiDraw(device, format, shader_directory, color, gui_root.GetAddressOf(), original.GetAddressOf(),
                     vertices.GetAddressOf())) return false;
  internal::Slot reference;
  const D3D12_HEAP_PROPERTIES local_heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_HEAP_PROPERTIES readback_heap{.Type = D3D12_HEAP_TYPE_READBACK};
  const D3D12_RESOURCE_DESC readback_desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                         .Width = 2048, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
                                         .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  const D3D12_DESCRIPTOR_HEAP_DESC targets{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 2};
  const D3D12_DESCRIPTOR_HEAP_DESC views{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                         .NumDescriptors = 1, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
      || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&commands)))
      || (native_pass && FAILED(commands.As(&pass)))
      || FAILED(device->CreateCommittedResource(&local_heap, D3D12_HEAP_FLAG_NONE, &image,
                                               D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&base)))
      || FAILED(device->CreateCommittedResource(&local_heap, D3D12_HEAP_FLAG_NONE, &image,
                                               D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&reference_base)))
      || FAILED(device->CreateCommittedResource(&local_heap, D3D12_HEAP_FLAG_NONE, &image,
                                               D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&white)))
      || FAILED(device->CreateDescriptorHeap(&targets, IID_PPV_ARGS(&reference.targets)))
      || FAILED(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&reference.views)))
      || FAILED(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return false;

  internal::attempt.pipeline_list = commands.Get();
  ObservePipelineBound(nullptr, original.Get());
  if (internal::attempt.PrecisionPipeline(commands.Get()) != nullptr) return false;
  ObservePipelineBound(commands.Get(), original.Get());
  redirected = internal::attempt.PrecisionPipeline(commands.Get());
  internal::attempt = {};
  if (redirected == nullptr || redirected == original) return false;

  const auto layer_target = slot->targets->GetCPUDescriptorHandleForHeapStart();
  auto base_target = layer_target;
  base_target.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  device->CreateRenderTargetView(base.Get(), nullptr, base_target);
  const float green[] = {0.f, (hdr10 ? 1.f : overlap ? 0.f : 2.f / 255.f), 0.f, 1.f};
  const float transparent[] = {0.f, 0.f, 0.f, 0.f};
  const auto white_target = reference.targets->GetCPUDescriptorHandleForHeapStart();
  device->CreateRenderTargetView(white.Get(), nullptr, white_target);
  device->CreateShaderResourceView(white.Get(), nullptr, reference.views->GetCPUDescriptorHandleForHeapStart());
  const float solid_white[] = {1.f, 1.f, 1.f, 1.f};
  commands->ClearRenderTargetView(white_target, solid_white, 0, nullptr);
  internal::Transition(commands.Get(), white.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  const auto stock_draw = [&](ID3D12PipelineState* pipeline, std::span<const D3D12_CPU_DESCRIPTOR_HANDLE> views) {
    internal::BindTargets(commands.Get(), pass.Get(), views);
    commands->SetPipelineState(pipeline);
    commands->SetGraphicsRootSignature(gui_root.Get());
    const float projection[18]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1, 0,0};
    ID3D12DescriptorHeap* heap = reference.views.Get();
    commands->SetDescriptorHeaps(1, &heap);
    commands->SetGraphicsRoot32BitConstants(0, 18, projection, 0);
    commands->SetGraphicsRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
    const D3D12_VIEWPORT viewport{0.f, 0.f, 1.f, 1.f, 0.f, 1.f};
    const D3D12_RECT scissor{0, 0, 1, 1};
    const D3D12_VERTEX_BUFFER_VIEW vertex{vertices->GetGPUVirtualAddress(), 3 * sizeof(ImDrawVert), sizeof(ImDrawVert)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
    commands->IASetVertexBuffers(0, 1, &vertex);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->DrawInstanced(3, (overlap ? 3 : 1), 0, 0);
    if (native_pass) {
      pass->EndRenderPass();
    }
  };
  commands->ClearRenderTargetView(base_target, green, 0, nullptr);
  if (native_pass) {
    internal::BeginPass(pass.Get(), base_target);
    pass->EndRenderPass();
  }
  internal::Transition(commands.Get(), base.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
  internal::Transition(commands.Get(), slot->clean_fx.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  commands->CopyResource(slot->clean_fx.Get(), base.Get());
  internal::Transition(commands.Get(), slot->clean_fx.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  internal::Transition(commands.Get(), base.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
  internal::Transition(commands.Get(), slot->working_layer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET);
  commands->ClearRenderTargetView(layer_target, transparent, 0, nullptr);
  const std::array capture_targets{base_target, layer_target};
  const auto capture_views = std::span(capture_targets);
  stock_draw(redirected.Get(), hdr10 ? capture_views.subspan(1) : capture_views.subspan(0));
  storage.Compose(commands.Get(), *slot);
  if (native_pass) {
    internal::BeginPass(pass.Get(), base_target);
    pass->EndRenderPass();
  }

  auto reference_base_target = reference.targets->GetCPUDescriptorHandleForHeapStart();
  reference_base_target.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  device->CreateRenderTargetView(reference_base.Get(), nullptr, reference_base_target);
  commands->ClearRenderTargetView(reference_base_target, green, 0, nullptr);
  stock_draw(original.Get(), std::span(&reference_base_target, 1));
  const std::array images{base.Get(), slot->clean_fx.Get(), slot->layer.Get(), reference_base.Get()};
  for (size_t index = 0; index < images.size(); ++index) {
    const auto before = (index == 0 || index >= 3 ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COMMON);
    internal::Transition(commands.Get(), images[index], before, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = images[index], .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                                              .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION destination{
        .pResource = readback.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = {.Offset = index * 512, .Footprint = {images[index]->GetDesc().Format, 1, 1, 1, 256}}};
    commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    internal::Transition(commands.Get(), images[index], D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  }

  if (FAILED(commands->Close())) return false;
  ID3D12CommandList* lists[] = {commands.Get()};
  struct Publication {
    uint64_t ticket = 0;
    unsigned observations = 0, publications = 0;
    std::weak_ptr<int> module;
    bool module_live_in_callback = false;
  };
  auto module = std::make_shared<int>(0);
  Publication publication{.module = module};
  constexpr uint64_t observed_ticket = 0x123400000042ull;
  internal::attempt = {.draw = {.queue = queue, .complete_base = base.Get()},
                       .callbacks = {
                           .observe = +[](const Draw&, void* context) noexcept -> uint64_t {
                             ++static_cast<Publication*>(context)->observations;
                             return 0;
                           },
                           .publish = +[](uint64_t ticket, const Frame& frame, void* context) noexcept {
                             auto* receipt = static_cast<Publication*>(context);
                             ++receipt->publications;
                             receipt->ticket = ticket;
                             receipt->module_live_in_callback = !receipt->module.expired();
                             return frame.producer_fence != nullptr && frame.reader_fence != nullptr && frame.value == 1
                                    && frame.clean_fx != nullptr && frame.layer != nullptr;
                           },
                           .context = &publication,
                           .lifetime = module},
                       .commands = commands, .slot = slot, .ticket = observed_ticket, .recording_complete = true};
  module.reset();
  OnSubmitted(queue, 0, nullptr);
  if (publication.publications != 0 || publication.module.expired()) return false;
  queue->ExecuteCommandLists(1, lists);
  OnSubmitted(queue, 1, lists);
  OnSubmitted(queue, 1, lists);
  if (publication.ticket != observed_ticket || publication.observations != 0 || publication.publications != 1
      || !publication.module_live_in_callback || !publication.module.expired()
      || !storage.Drain() || slot->Reusable()) return false;
  if (FAILED(slot->reader->Signal(slot->value)) || !slot->Reusable()) return false;

  if (format == DXGI_FORMAT_R8G8B8A8_UNORM && !native_pass && !overlap) {
    ComPtr<ID3D12Fence> gate;
    if (FAILED(allocator->Reset()) || FAILED(commands->Reset(allocator.Get(), nullptr))
        || FAILED(commands->Close()) || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))
        || FAILED(queue->Wait(gate.Get(), 1))) return false;
    internal::attempt = {.draw = {.queue = queue},
                         .callbacks = {.publish = +[](uint64_t, const Frame&, void* context) noexcept {
                           ++*static_cast<unsigned*>(context);
                           return true;
                         }, .context = &publication.publications},
                         .commands = commands, .slot = slot, .ticket = observed_ticket, .recording_complete = true};
    queue->ExecuteCommandLists(1, lists);
    OnSubmitted(queue, 1, lists, false);
    const bool retained = publication.publications == 1 && slot->value == 2 && slot->readers_through == 1 && !slot->Reusable();
    if (FAILED(gate->Signal(1)) || !storage.Drain() || !retained || !slot->Reusable()) return false;
  }

  void* mapped = nullptr;
  const D3D12_RANGE range{0, 1540};
  if (FAILED(readback->Map(0, &range, &mapped))) return false;
  std::array<uint32_t, 4> pixels{};
  for (size_t index = 0; index < pixels.size(); ++index) {
    std::memcpy(&pixels[index], static_cast<const char*>(mapped) + 512 * index, sizeof(pixels[index]));
  }
  const D3D12_RANGE no_write{0, 0};
  readback->Unmap(0, &no_write);
  const auto green_channel = [hdr10](uint32_t pixel) {
    return (hdr10 ? (pixel >> 10) & 1023 : (pixel >> 8) & 255);
  };
  const uint32_t composed_green = green_channel(pixels[0]);
  const uint32_t scene_green = green_channel(pixels[1]);
  const uint32_t reference_green = green_channel(pixels[3]);
  const auto layer_alpha = pixels[2] >> (hdr10 ? 30 : 24);
  std::printf("format=%u render_pass=%u overlap=%u scene_green=%u layer_alpha=%u B=%u direct_B=%u\n",
              static_cast<unsigned>(format), static_cast<unsigned>(native_pass), static_cast<unsigned>(overlap),
              scene_green, layer_alpha, composed_green, reference_green);
  return pixels[0] == pixels[3]
         && (!bgra || overlap || (pixels[2] & 0x00ff00ffu) == 128u)
         && (hdr10 ? scene_green == 1023 && layer_alpha == 1
                   : overlap ? scene_green == 0 && layer_alpha == 148 && reference_green == 0
                             : scene_green == 2 && layer_alpha == 128 && reference_green == 1);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc > 2) return 1;
  const std::filesystem::path shader_directory = (argc == 2 ? argv[1] : L"");
  std::printf("shader_source=%s\n", shader_directory.empty() ? "synthetic fixture" : "explicit stock CSO directory");
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
    debug->EnableDebugLayer();
  }
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> warp;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))
      || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
      || FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))
      || FAILED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)))
      || !InstallPipelineCapture(device.Get(), GetModuleHandleW(nullptr))) return 1;
  bool passed = true;
  for (const auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM}) {
    for (const bool native_pass : {false, true}) {
      if (!CheckFormat(device.Get(), queue.Get(), format, native_pass, false, shader_directory)
          || (format != DXGI_FORMAT_R10G10B10A2_UNORM
              && !CheckFormat(device.Get(), queue.Get(), format, native_pass, true, shader_directory))) {
        std::fprintf(stderr, "failed format=%u render_pass=%u\n", static_cast<unsigned>(format),
                     static_cast<unsigned>(native_pass));
        passed = false;
      }
    }
  }
  ComPtr<ID3D12InfoQueue> messages;
  if (SUCCEEDED(device.As(&messages))) {
    for (UINT64 index = 0; index < messages->GetNumStoredMessages(); ++index) {
      SIZE_T size = 0;
      if (FAILED(messages->GetMessage(index, nullptr, &size))) continue;
      std::vector<unsigned char> storage(size);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
      if (SUCCEEDED(messages->GetMessage(index, message, &size))
          && (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR || message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION)) {
        std::fprintf(stderr, "D3D12 error %u: %s\n", static_cast<unsigned>(message->ID), message->pDescription);
        passed = false;
      }
    }
  }
  std::printf("d3d12_debug_layer=%u\n", static_cast<unsigned>(messages != nullptr));
  try {
    CheckBgraFrontendDelivery();
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    passed = false;
  }
  return (UninstallPipelineCapture() && passed ? 0 : 2);
}
