/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <include/reshade.hpp>

#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <future>
#include <iterator>
#include <stdexcept>
#include <string>

#include "sr/ordered_compute_events_dx11.hpp"
#include "sr/rhi_dx11.hpp"

namespace {
namespace sr = renodx::addons::dlss5::sr;
namespace rhi = sr::rhi11;
using Reason = sr::ordered_compute_events_dx11::Reason;
using Microsoft::WRL::ComPtr;

void Require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}

// Original test kernels. Both branches of the graph must run in order to
// produce 3.0 in the final texture. The first UAV counts native executions.
constexpr const char* KERNELS[]{
    R"(RWTexture2D<uint> counter : register(u0);
       RWTexture2D<float2> exposure : register(u3);
       void Test(uint2 p) { InterlockedAdd(counter[p], 1); exposure[p] = float2(1, 0); })",
    R"(Texture2D<float2> exposure : register(t1);
       RWTexture2D<float4> prepared : register(u1);
       void Test(uint2 p) { prepared[p] = exposure[p].x + 1; })",
    R"(RWTexture2D<float2> velocity : register(u1);
       void Test(uint2 p) { velocity[p] = float2(4, 0); })",
    R"(Texture2D<float2> velocity : register(t1);
       RWTexture2D<unorm float> mask : register(u0);
       void Test(uint2 p) { mask[p] = velocity[p].x == 4 ? 1 : 0; })",
    R"(Texture2D<float4> prepared : register(t2);
       RWTexture2D<unorm float> locks : register(u1);
       void Test(uint2 p) { locks[p] = prepared[p].x == 2 ? 1 : 0; })",
    R"(Texture2D<float> mask : register(t5);
       Texture2D<float> locks : register(t10);
       RWTexture2D<float4> accumulated : register(u0);
       void Test(uint2 p) { accumulated[p] = mask[p] + locks[p]; })",
    R"(Texture2D<float4> accumulated : register(t1);
       RWTexture2D<float4> target : register(u0);
       void Test(uint2 p) { target[p] = accumulated[p] + 1; })",
};

struct Image {
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11ShaderResourceView> srv;
  ComPtr<ID3D11UnorderedAccessView> uav;
};

struct Graph {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> immediate;
  ComPtr<ID3D11ComputeShader> shaders[7];
  ComPtr<ID3D11Buffer> constants, spd, rcas;
  Image color, motion, depth, counter, exposure, pyramid, reconstructed, prepared, luma;
  Image velocity, dilated, mask, history, next_history, locks, previous, accumulated, output, black;
  ComPtr<ID3D11UnorderedAccessView> mip5;

  ComPtr<ID3D11UnorderedAccessView> View(const Image& image, UINT mip) {
    D3D11_TEXTURE2D_DESC resource;
    image.texture->GetDesc(&resource);
    const D3D11_UNORDERED_ACCESS_VIEW_DESC desc{.Format = resource.Format, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
                                               .Texture2D = {.MipSlice = mip}};
    ComPtr<ID3D11UnorderedAccessView> result;
    Require(SUCCEEDED(device->CreateUnorderedAccessView(image.texture.Get(), &desc, &result)), "create UAV");
    return result;
  }

  Image Make(DXGI_FORMAT format, UINT width = 128, UINT height = 72, UINT levels = 1) {
    const bool is_depth = format == DXGI_FORMAT_R32G8X24_TYPELESS;
    const D3D11_TEXTURE2D_DESC desc{
        .Width = width, .Height = height, .MipLevels = levels, .ArraySize = 1, .Format = format,
        .SampleDesc = {.Count = 1}, .BindFlags = UINT(D3D11_BIND_SHADER_RESOURCE
            | (is_depth ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_UNORDERED_ACCESS))};
    Image image;
    Require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &image.texture)), "create texture");
    const D3D11_SHADER_RESOURCE_VIEW_DESC srv{
        .Format = is_depth ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : format,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MipLevels = levels}};
    Require(SUCCEEDED(device->CreateShaderResourceView(image.texture.Get(), &srv, &image.srv)), "create SRV");
    if (!is_depth) image.uav = View(image, levels == 1 ? 0 : 4);
    return image;
  }

  Graph() {
    Require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                       D3D11_SDK_VERSION, &device, nullptr, &immediate)), "WARP");
    for (size_t i = 0; i < std::size(KERNELS); ++i) {
      const std::string code = std::string(KERNELS[i]) + R"(
        [numthreads(1,1,1)] void Main(uint3 id : SV_DispatchThreadID) { if (!any(id)) Test(id.xy); })";
      ComPtr<ID3DBlob> bytes, errors;
      const auto result = D3DCompile(code.data(), code.size(), nullptr, nullptr, nullptr, "Main", "cs_5_0",
                                     0, 0, &bytes, &errors);
      if (FAILED(result) && errors) std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
      Require(SUCCEEDED(result), "compile test kernel");
      Require(SUCCEEDED(device->CreateComputeShader(bytes->GetBufferPointer(), bytes->GetBufferSize(), nullptr,
                                                   &shaders[i])), "create kernel");
    }
    const auto buffer = [&](UINT size, ID3D11Buffer** value) {
      const D3D11_BUFFER_DESC desc{.ByteWidth = size, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
      Require(SUCCEEDED(device->CreateBuffer(&desc, nullptr, value)), "create constants");
    };
    buffer(256, &constants);
    buffer(32, &spd);
    buffer(16, &rcas);
    color = Make(DXGI_FORMAT_R16G16B16A16_FLOAT);
    motion = Make(DXGI_FORMAT_R16G16_FLOAT);
    depth = Make(DXGI_FORMAT_R32G8X24_TYPELESS);
    counter = Make(DXGI_FORMAT_R32_UINT, 1, 1);
    exposure = Make(DXGI_FORMAT_R32G32_FLOAT, 1, 1);
    pyramid = Make(DXGI_FORMAT_R16_FLOAT, 64, 36, 6);
    mip5 = View(pyramid, 5);
    reconstructed = Make(DXGI_FORMAT_R32_UINT);
    prepared = Make(DXGI_FORMAT_R16G16B16A16_FLOAT);
    luma = Make(DXGI_FORMAT_R8G8B8A8_UNORM);
    velocity = Make(DXGI_FORMAT_R16G16_FLOAT);
    dilated = Make(DXGI_FORMAT_R16_FLOAT);
    mask = Make(DXGI_FORMAT_R8_UNORM);
    history = Make(DXGI_FORMAT_R11G11B10_FLOAT, 192, 108);
    next_history = Make(DXGI_FORMAT_R11G11B10_FLOAT, 192, 108);
    locks = Make(DXGI_FORMAT_R8_UNORM);
    previous = Make(DXGI_FORMAT_R16G16B16A16_FLOAT, 192, 108);
    accumulated = Make(DXGI_FORMAT_R16G16B16A16_FLOAT, 192, 108);
    output = Make(DXGI_FORMAT_R16G16B16A16_FLOAT, 192, 108);
    black = Make(DXGI_FORMAT_R8_UNORM, 1, 1);
  }

  std::shared_ptr<sr::fsr2::GraphHistory> recording = std::make_shared<sr::fsr2::GraphHistory>();
  bool cold = false;

  void Begin(uint64_t sequence, bool reset = false) {
    cold = recording->BeginRecording();
    immediate->ClearState();
    constexpr UINT empty[4]{};
    constexpr float blank[4]{};
    immediate->ClearUnorderedAccessViewUint(counter.uav.Get(), empty);
    for (auto* target : {&exposure, &prepared, &velocity, &mask, &locks, &accumulated, &output}) {
      immediate->ClearUnorderedAccessViewFloat(target->uav.Get(), blank);
    }
    const sr::fsr2::abi::Extent render{128, 72}, display{192, 108};
    const sr::fsr2::Snapshot frame{
        .context = 17, .sequence = sequence, .flags = 41, .stride = 56, .maximum = render, .display = display,
        .values = {.jitter_x = 0.25f, .jitter_y = -0.125f, .scale_x = 128.f, .scale_y = 72.f,
                   .render = render, .sharpen = 1, .milliseconds = 0.008f, .pre_exposure = 1.f,
                   .reset = uint8_t(reset), .near_z = 1000.f, .far_z = 0.1f, .vertical_fov = 1.1f},
        .color = render, .depth = render, .motion = render, .output = display, .history = recording};
    std::array<uint32_t, 64> words{128, 72, 192, 108, 4, 2, 4, uint32_t(sequence)};
    words[10] = std::bit_cast<uint32_t>(frame.values.jitter_x);
    words[11] = std::bit_cast<uint32_t>(frame.values.jitter_y);
    words[16] = words[17] = words[26] = words[27] = std::bit_cast<uint32_t>(1.f);
    immediate->UpdateSubresource(constants.Get(), 0, nullptr, words.data(), 0, 0);
    recording->Publish(sequence);
    rhi::Observe(frame);
  }

  bool Step(UINT step, bool unknown = false, bool broken = false) {
    constexpr UINT groups[][2]{{2, 2}, {16, 9}, {16, 9}, {16, 9}, {16, 9}, {24, 14}, {12, 7}};
    ID3D11ShaderResourceView* inputs[12]{};
    ID3D11UnorderedAccessView* outputs[4]{};
    switch (step) {
      case 0:
        inputs[0] = color.srv.Get();
        outputs[0] = counter.uav.Get();
        outputs[1] = pyramid.uav.Get();
        outputs[2] = mip5.Get();
        outputs[3] = exposure.uav.Get();
        break;
      case 1:
        inputs[0] = color.srv.Get();
        inputs[1] = exposure.srv.Get();
        outputs[0] = reconstructed.uav.Get();
        outputs[1] = prepared.uav.Get();
        outputs[2] = luma.uav.Get();
        break;
      case 2:
        inputs[0] = motion.srv.Get();
        inputs[1] = depth.srv.Get();
        outputs[0] = reconstructed.uav.Get();
        outputs[1] = velocity.uav.Get();
        outputs[2] = dilated.uav.Get();
        break;
      case 3:
        inputs[0] = reconstructed.srv.Get();
        inputs[1] = velocity.srv.Get();
        inputs[2] = dilated.srv.Get();
        outputs[0] = mask.uav.Get();
        break;
      case 4:
        inputs[0] = black.srv.Get();
        inputs[1] = history.srv.Get();
        inputs[2] = prepared.srv.Get();
        outputs[0] = next_history.uav.Get();
        outputs[1] = locks.uav.Get();
        break;
      case 5:
        inputs[0] = exposure.srv.Get();
        inputs[1] = black.srv.Get();
        inputs[2] = velocity.srv.Get();
        inputs[3] = previous.srv.Get();
        inputs[4] = history.srv.Get();
        inputs[5] = mask.srv.Get();
        inputs[6] = prepared.srv.Get();
        inputs[7] = luma.srv.Get();
        inputs[10] = locks.srv.Get();
        inputs[11] = pyramid.srv.Get();
        outputs[0] = accumulated.uav.Get();
        outputs[1] = next_history.uav.Get();
        break;
      case 6:
        inputs[0] = broken ? black.srv.Get() : exposure.srv.Get();
        inputs[1] = accumulated.srv.Get();
        outputs[0] = output.uav.Get();
        break;
    }
    immediate->ClearState();
    ID3D11Buffer* buffers[]{constants.Get(), step == 6 ? rcas.Get() : spd.Get()};
    immediate->CSSetConstantBuffers(0, 2, buffers);
    immediate->CSSetShaderResources(0, 12, inputs);
    immediate->CSSetUnorderedAccessViews(0, 4, outputs, nullptr);
    immediate->CSSetShader(shaders[step].Get(), nullptr, 0);
    const auto [x, y] = groups[step];
    const bool owned = rhi::Process(immediate.Get(), unknown ? 7 : step, x, y, 1);
    if (!owned) immediate->Dispatch(x, y, 1);
    return owned;
  }

  void Prefix() {
    for (UINT step = 0; step < 6; ++step) Require(Step(step), "hold six native passes");
  }

  template <typename T>
  T Read(const Image& image) {
    D3D11_TEXTURE2D_DESC desc;
    image.texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    Require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)), "readback texture");
    immediate->CopyResource(staging.Get(), image.texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Require(SUCCEEDED(immediate->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "readback map");
    T value;
    std::memcpy(&value, mapped.pData, sizeof(value));
    immediate->Unmap(staging.Get(), 0);
    return value;
  }

  void Check(UINT native, uint16_t red) {
    immediate->ClearState();
    Require(Read<UINT>(counter) == native, "original execution count");
    Require(Read<uint16_t>(output) == red, "exact downstream FP16 pixel");
  }
};

sr::FrameDx11 accepted;
sr::DispatchResult outcome = sr::DispatchResult::SUCCESS;
unsigned evaluations = 0, retirements = 0;
bool enabled = true;
bool Enabled() noexcept { return enabled; }
void Retire(sr::Source source, uintptr_t id) noexcept {
  if (source == sr::Source::FFX && id && id == accepted.context) ++retirements;
}
sr::DispatchResult Evaluate(const sr::FrameDx11& frame) noexcept {
  ++evaluations;
  accepted = frame;
  if (outcome != sr::DispatchResult::SUCCESS) return outcome;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11UnorderedAccessView> view;
  frame.immediate->GetDevice(&device);
  if (FAILED(device->CreateUnorderedAccessView(frame.output.resource, nullptr, &view))) return sr::DispatchResult::FAILED;
  constexpr float marker[]{0.5f, 0.25f, 0.125f, 1.f};
  frame.immediate->ClearUnorderedAccessViewFloat(view.Get(), marker);
  return sr::DispatchResult::SUCCESS;
}
}  // namespace

int main() {
  try {
    Graph graph;
    rhi::Configure(Evaluate, Retire, Enabled);
    graph.Begin(1);
    graph.Prefix();
    Require(graph.Step(6) && evaluations == 1 && accepted.reset, "first replacement resets history");
    Require(!graph.cold, "empty native history");
    Require(accepted.context && accepted.source == sr::Source::FFX && accepted.immediate == graph.immediate.Get()
                && accepted.color.resource == graph.color.texture.Get() && accepted.motion.resource == graph.motion.texture.Get()
                && accepted.depth.resource == graph.depth.texture.Get() && accepted.output.resource == graph.output.texture.Get(),
            "native inputs and exclusive final output");
    Require(accepted.auto_exposure && !accepted.exposure.resource && accepted.motion_low_res && accepted.depth_inverted
                && accepted.hdr && accepted.pre_exposure == 1.f && accepted.render_width == 128 && accepted.render_height == 72
                && accepted.output_width == 192 && accepted.output_height == 108 && accepted.jitter_x == 0.25f
                && accepted.jitter_y == -0.125f && accepted.mv_scale_x == 128.f && accepted.mv_scale_y == 72.f,
            "graph values and conventions");
    graph.Check(0, 0x3800);
    graph.Begin(2);
    Require(graph.cold, "reset only the displaced FSR2 history");
    graph.Prefix();
    Require(graph.Step(6) && evaluations == 2 && !accepted.reset, "continuous replacement");
    graph.Check(0, 0x3800);

    outcome = sr::DispatchResult::BYPASS;
    graph.Begin(3);
    graph.Prefix();
    Require(!graph.Step(6) && evaluations == 3, "BYPASS replays the prefix and releases RCAS");
    graph.Check(1, 0x4200);
    outcome = sr::DispatchResult::SUCCESS;
    graph.Begin(4);
    Require(!graph.cold, "BYPASS replay produced valid history");
    graph.Prefix();
    Require(graph.Step(6) && evaluations == 4 && accepted.reset, "reset after native fallback");
    graph.Check(0, 0x3800);

    graph.Begin(5);
    graph.Prefix();
    Require(!graph.Step(6, false, true) && evaluations == 4, "reject a changed exposure edge");
    graph.Check(1, 0x4200);
    graph.Begin(6);
    Require(graph.Step(0) && graph.Step(1), "hold interrupted prefix");
    // ReShade owns this same recursive section during Present / reset.
    // A waiting submitter must not block a teardown taking the batch lock.
    const auto check_lock_order = [&](auto operation) {
      std::promise<void> ready;
      std::future<void> worker;
      bool blocked = false, available = false;
      {
        const rhi::ImmediateSection section(graph.immediate.Get());
        Require(bool(section), "immediate context device section");
        worker = std::async(std::launch::async, [&] {
          ready.set_value();
          operation();
        });
        ready.get_future().wait();
        blocked = worker.wait_for(std::chrono::milliseconds(35)) == std::future_status::timeout;
        std::unique_lock lock(rhi::execution.mutex, std::try_to_lock);
        available = lock.owns_lock();
      }
      worker.get();
      Require(blocked && available, "device section precedes the batch mutex");
    };
    check_lock_order([&] { rhi::Barrier(graph.immediate.Get(), Reason::COPY); });
    Require(graph.Read<UINT>(graph.counter) == 1, "synchronous barrier replay");
    for (UINT i = 2; i < 7; ++i) Require(!graph.Step(i), "remaining native passes");
    graph.Check(1, 0x4200);
    graph.Begin(7);
    Require(graph.Step(0) && graph.Step(1), "hold prefix before unrecognized kernel");
    check_lock_order([&] {
      Require(!rhi::Process(graph.immediate.Get(), rhi::UNKNOWN, 16, 9, 1), "unknown dispatch releases prefix");
    });
    Require(!graph.Step(2), "released command stays native");
    for (UINT i = 3; i < 7; ++i) Require(!graph.Step(i), "unknown suffix stays native");
    graph.Check(1, 0x4200);

    outcome = sr::DispatchResult::FAILED;
    graph.Begin(8);
    graph.Prefix();
    Require(graph.Step(6) && evaluations == 5 && accepted.reset, "failed writer retains dispatch ownership");
    graph.Check(0, 0);
    outcome = sr::DispatchResult::SUCCESS;
    graph.Begin(9);
    Require(graph.cold, "failure requires a cold native restart");
    for (UINT i = 0; i < 7; ++i) graph.Step(i);
    Require(evaluations == 5, "failed history stays native");
    graph.Check(1, 0x4200);
    graph.Begin(10);
    Require(!graph.cold, "a failed replacement cannot repeatedly cold-start FSR");
    rhi::Finish();
    graph.Begin(11);
    graph.Prefix();
    Require(graph.Step(6) && evaluations == 6, "replacement after a new session");
    enabled = false;
    graph.Begin(12);
    Require(graph.cold && !graph.Step(0), "disable restores native history once");
    rhi::PresentBoundary();
    graph.Begin(13);
    Require(!graph.cold && !graph.Step(0), "continued native history after disable");
    rhi::PresentBoundary();
    enabled = true;
    graph.Begin(14);
    const auto old_history = graph.recording;
    graph.recording = std::make_shared<sr::fsr2::GraphHistory>();
    graph.Begin(15);
    Require(!graph.Step(0) && evaluations == 6, "interleaved same-size graphs stay native");
    rhi::PresentBoundary();
    graph.Begin(16);
    graph.Prefix();
    graph.recording.reset();
    Require(!graph.Step(6) && evaluations == 6, "destroy before RCAS invalidates the graph");
    graph.Check(1, 0x4200);
    graph.recording = old_history;
    graph.Begin(17);
    graph.Prefix();
    graph.recording->BeginRecording();
    Require(!graph.Step(6) && evaluations == 6, "new recording invalidates the previous graph");
    graph.Check(1, 0x4200);
    rhi::Finish();
    Require(retirements != 0, "retire replacement history");
    std::printf("SR FSR2 RHI DX11 PASS evaluations=%u replay=6 failed=1 readback=1\n", evaluations);
  } catch (const std::exception& error) {
    rhi::Finish();
    std::fprintf(stderr, "SR FSR2 RHI DX11 failed: %s\n", error.what());
    return 1;
  }
}
