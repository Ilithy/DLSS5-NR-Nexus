/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <exception>
#include <iostream>
#include <optional>
#include <thread>
#include <vector>

#include <bridge_params.hpp>
#include <temporal/xefg_borrowed_output.hpp>
#include <temporal/xefg_streamline_provider.hpp>

#include "d3d12_test_gpu.hpp"

namespace xefg_streamline_provider_cases {

template <typename Check>
void Run(const Check& check, bool hardware, bool debug_layer) {
  namespace sl_provider = renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline;
  using Microsoft::WRL::ComPtr;
  using sl_provider::Provider;
  using sl_provider::ProviderBatch;
  using sl_provider::ProviderReceipt;
  try {
    ComPtr<ID3D12Debug> debug;
    if (debug_layer && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
    }
    d3d12_test::Gpu gpu(hardware);
    ComPtr<ID3D12InfoQueue> info;
    if (debug) {
      d3d12_test::Check(SUCCEEDED(gpu.device.As(&info)), "D3D12 debug queue");
      info->ClearStoredMessages();
    }
    Provider provider;
    d3d12_test::Check(provider.Initialize(gpu.device.Get()), "create DLSS-G disable values");
    auto* const list = gpu.list.Get();
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xB001});
    const auto* other = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xB002});
    constexpr auto fg = NVSDK_NGX_Feature_FrameGeneration;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto input = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto source = D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr auto destination = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto format = DXGI_FORMAT_R10G10B10A2_UNORM;
    const auto make_output = [&](bool buffer = false) {
      constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{
          .Dimension = (buffer ? D3D12_RESOURCE_DIMENSION_BUFFER : D3D12_RESOURCE_DIMENSION_TEXTURE2D),
          .Width = 8,
          .Height = (buffer ? 1u : 8u),
          .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = (buffer ? DXGI_FORMAT_UNKNOWN : format),
          .SampleDesc = {1, 0},
          .Layout = (buffer ? D3D12_TEXTURE_LAYOUT_ROW_MAJOR : D3D12_TEXTURE_LAYOUT_UNKNOWN),
          .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
      ComPtr<ID3D12Resource> output;
      d3d12_test::Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            (buffer ? D3D12_RESOURCE_STATE_COMMON : uav), nullptr, IID_PPV_ARGS(&output))), "DLSS-G output");
      return output;
    };
    auto base = gpu.Texture(8, 8, format);
    gpu.Write(base.Get(), 220);
    gpu.Transition(base.Get(), D3D12_RESOURCE_STATE_COMMON, input);
    std::array<ComPtr<ID3D12Resource>, 3> generated;
    ProviderBatch batch{.sequence = 1, .interpolations = 3, .state = D3D12_RESOURCE_STATE_COMMON};
    for (uint32_t i = 0; i < generated.size(); ++i) {
      generated[i] = gpu.Texture(8, 8, format);
      gpu.Write(generated[i].Get(), static_cast<uint8_t>(40 + i * 60));
      batch.images[i] = generated[i].Get();
    }
    {
      namespace borrowed = renodx::addons::dlss5::temporal_backend::standalone_xefg::borrowed;
      borrowed::PhaseSink sink;
      constexpr DXGI_SWAP_CHAIN_DESC1 scratch{.Width = 8, .Height = 8, .Format = format,
          .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2};
      ComPtr<IDXGISwapChain1> backing;
      d3d12_test::Check(SUCCEEDED(sink.Create(gpu.factory.Get(), gpu.queue.Get(), nullptr, &scratch, nullptr, nullptr,
                                   backing.GetAddressOf())), "offscreen only producer");
      ComPtr<ID3D12Fence> issued;
      d3d12_test::Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&issued))),
                        "create per-phase producer fence");
      for (const auto count : {1u, 3u}) {
        const borrowed::Source source_id{11, 2, count, 82};
        const sl_provider::Inputs inputs{.frame = {.source_epoch = 2, .source_sequence = count,
            .interpolations = count, .enabled = true}};
        const std::array<sl_provider::IssuedPhase, 3> outputs{{{generated[0].Get(), 41},
            {generated[1].Get(), 42}, {generated[2].Get(), 43}}};
        sl_provider::Submission receipt;
        check(sink.Expect(source_id) && sink.AcceptPhases(&inputs, {outputs.data(), count}, issued.Get(), &receipt) == S_OK
                  && receipt.host.input_fence != nullptr && receipt.host.input_value == 1,
              "the borrowed game acquires an exact Intel phase group and one reader lease");
        auto phase = sink.Take(source_id, std::chrono::steady_clock::now());
        d3d12_test::Check(phase != nullptr, "receive the Intel phase group");
        bool preserved = phase->count == count && phase->issued == issued;
        for (uint32_t i = 0; i < count; ++i) {
          preserved &= phase->images[i].texture == generated[i] && phase->images[i].ready_value == 41 + i;
        }
        check(preserved, "each image carries its own producer point, not the final image's fence value");
        sink.Finish(source_id);
        check(receipt.host.input_fence->GetCompletedValue() == 0 && phase->ReleaseRead()
                  && receipt.host.input_fence->GetCompletedValue() == 1,
              "finishing CPU Present does not release any image until the owning consumer retires");
      }
    }
    auto output = make_output();
    auto real = make_output();
    auto disable = make_output(true);
    auto flags = gpu.Buffer(4, D3D12_HEAP_TYPE_READBACK);
    const auto output_readback = gpu.CreateTextureTransfer(output.Get());
    const auto real_readback = gpu.CreateTextureTransfer(real.Get());

    renodx::addons::dlss5::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, base.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputInterpolated, output.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputDisableInterpolation, disable.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 71ull);
    const auto inspect = [&](uint32_t phase, uint8_t expected, uint32_t expected_disable,
                             ProviderReceipt* async = nullptr, int slot = -1) {
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, phase);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputReal, (phase == 1 ? real.Get() : nullptr));
      // Buffers decay to COMMON at the end of each ExecuteCommandLists.
      gpu.Transition(disable.Get(), D3D12_RESOURCE_STATE_COMMON, destination);
      std::optional<NVSDK_NGX_Result> result;
      if (async != nullptr) {
        std::thread worker([&] { result = Provider::TryEvaluate(list, handle, &parameters, slot); });
        *async = provider.End(2);
        worker.join();
      } else {
        result = Provider::TryEvaluate(list, handle, &parameters, slot);
      }
      d3d12_test::Check(result == NVSDK_NGX_Result_Success, "owned NGX output recorded");
      gpu.Transition(output.Get(), uav, source);
      gpu.RecordTextureReadback(output.Get(), output_readback);
      gpu.Transition(output.Get(), source, uav);
      if (phase == 1) {
        gpu.Transition(real.Get(), uav, source);
        gpu.RecordTextureReadback(real.Get(), real_readback);
        gpu.Transition(real.Get(), source, uav);
      }
      gpu.Transition(disable.Get(), destination, source);
      list->CopyBufferRegion(flags.Get(), 0, disable.Get(), 0, 4);
      gpu.Transition(disable.Get(), source, destination);
      gpu.Submit();
      check(gpu.ReadTexture(output_readback) == std::vector<uint8_t>(8 * 8 * 4, expected),
            "the requested 1-based phase supplies every output pixel");
      if (phase == 1) {
        check(gpu.ReadTexture(real_readback) == std::vector<uint8_t>(8 * 8 * 4, 220),
              "the first evaluation supplies the real backbuffer");
      }
      uint32_t* mapped = nullptr;
      d3d12_test::Check(SUCCEEDED(flags->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "read disable value");
      const auto observed = *mapped;
      constexpr D3D12_RANGE no_writes{};
      flags->Unmap(0, &no_writes);
      check(observed == expected_disable, "the interpolation advisory reflects actual source availability");
    };

    check(!Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, other)
              && !Provider::TryEvaluate(list, other, &parameters), "game-owned FG is unaffected");
    d3d12_test::Check(provider.Begin(batch), "bind a complete group");
    check(!provider.Begin(batch) && !Provider::OnCreate(list, fg, NVSDK_NGX_Result_Fail, handle)
              && !Provider::OnCreate(list, NVSDK_NGX_Feature_SuperSampling, NVSDK_NGX_Result_Success, other),
          "nested ownership, failed creates and non-FG features cannot claim a group");
    d3d12_test::Check(Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle), "bind validated feature 11");
    check(!Provider::TryEvaluate(list, other, &parameters) && !Provider::OnRelease(other),
          "a foreign handle stays foreign during a live presentation");
    inspect(1, 40, 0);
    inspect(2, 100, 0);
    inspect(3, 160, 0);
    const auto group = provider.End(4);
    check(group.feature_bound && group.recorded_mask == 7 && group.evaluations == 3
              && !group.incomplete && group.rejected == 0 && group.disabled == 0 && group.base_copies == 1
              && group.sequence == 1 && group.backbuffer_frame_id == 71,
          "the receipt identifies the three generated frames and one real output");
    check(Provider::TryEvaluate(list, handle, &parameters) == NVSDK_NGX_Result_FAIL_InvalidParameter,
          "a late evaluation cannot fall through to NVIDIA generation");
    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch), "begin a skipped frame");
    const auto skipped = provider.End(1);
    check(skipped.feature_bound && !skipped.incomplete && skipped.evaluations == 0,
          "a base-only SL receipt requires no asynchronous evaluations");
    ++batch.sequence;
    d3d12_test::Check(provider.Begin({.sequence = batch.sequence, .interpolations = 3, .reset = true}),
                     "begin a reset without generated images");
    inspect(1, 220, 1);
    inspect(2, 220, 1);
    inspect(3, 220, 1);
    const auto reset = provider.End(4);
    check(!reset.incomplete && reset.recorded_mask == 0 && reset.disabled == 3,
          "a reset consumes every scheduled callback without reporting generated pixels");

    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch), "resume after reset");
    parameters.Set("DLSSG.EnableInterp", 0);
    inspect(1, 220, 1);
    parameters.Set("DLSSG.EnableInterp", 1);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 4u);
    const auto refused = [&] {
      return Provider::TryEvaluate(list, handle, &parameters) == NVSDK_NGX_Result_FAIL_InvalidParameter;
    };
    check(refused(), "reject out-of-range phase");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 2u);
    check(refused(), "do not reuse a 4x phase for a 3x request");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth, 5u);
    check(refused(), "do not overwrite pixels outside a cropped extent");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth, 0u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 72ull);
    check(refused(), "do not mix two SDK frame identities");
    const auto refused_group = provider.End(4);
    check(refused_group.incomplete && refused_group.rejected == 4 && refused_group.recorded_mask == 0
              && refused_group.disabled == 1,
          "rejected and paused evaluations are accounted separately");
    check(!provider.Begin(batch) && refused(), "an inconsistent group cannot consume the next source");
    std::thread release([&] { Provider::OnRelease(handle); });
    release.join();
    check(!Provider::TryEvaluate(list, handle, &parameters), "release outside Present retires the feature");

    ++batch.sequence;
    batch.interpolations = 1;
    d3d12_test::Check(provider.Begin(batch) && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle),
                     "new feature during 2x switch");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1u);
    ProviderReceipt asynchronous;
    inspect(1, 40, 0, &asynchronous);
    check(asynchronous.recorded_mask == 1 && !asynchronous.incomplete && asynchronous.evaluations == 1,
          "a rebuilt 2x feature resumes generation on the SL worker");
    if (debug_layer) {
      ++batch.sequence;
      d3d12_test::Check(provider.Begin(batch), "begin a frame with a missing callback");
      check(provider.End(2).incomplete && !provider.Begin(batch) && refused(),
            "a timed-out feature rejects all later sources until release");
    }
    check(Provider::OnRelease(handle), "shutdown releases the owned feature");
    provider.Close();

    constexpr int CORE_SLOT = 4;
    constexpr int OTHER_SLOT = 5;
    d3d12_test::Check(provider.Initialize(gpu.device.Get()), "recreate a provider for an explicit NGX core slot");
    provider.BindCoreSlot(CORE_SLOT);
    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch), "stage a group for the selected core");
    check(Provider::Recording(CORE_SLOT, list) && !Provider::Recording(OTHER_SLOT, list)
              && !Provider::Recording(-1, list) && !Provider::Recording(CORE_SLOT, nullptr),
          "only the selected entry point and a command list from the host device can create a feature");
    if (debug_layer && !hardware) {
      // D3D12CreateDevice normally returns a singleton for a given WARP
      // adapter. A private device factory lets us test a second identity.
      const auto get_interface = std::bit_cast<decltype(&D3D12GetInterface)>(
          GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "D3D12GetInterface"));
      ComPtr<ID3D12DeviceFactory> factory;
      if (get_interface && SUCCEEDED(get_interface(CLSID_D3D12DeviceFactory, IID_PPV_ARGS(&factory)))) {
        ComPtr<IDXGIAdapter> warp;
        ComPtr<ID3D12Device4> distinct;
        ComPtr<ID3D12GraphicsCommandList> foreign;
        d3d12_test::Check(SUCCEEDED(gpu.factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
                              && SUCCEEDED(factory->SetFlags(D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON))
                              && SUCCEEDED(factory->CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&distinct)))
                              && SUCCEEDED(distinct->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                               D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(&foreign))),
                         "create a second WARP command list on an independent device");
        check(!Provider::Recording(CORE_SLOT, foreign.Get())
                  && !Provider::OnCreate(foreign.Get(), fg, NVSDK_NGX_Result_Success, handle, CORE_SLOT),
              "the same NGX entry point cannot claim another device on the Present thread");
      } else {
        std::cout << "SKIP independent WARP device identity: D3D12DeviceFactory unavailable\n";
      }
    }
    check(!Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle, OTHER_SLOT)
              && !Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle)
              && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle, CORE_SLOT),
          "a nested create from a different NGX module cannot claim the host feature");
    check(!Provider::TryEvaluate(list, handle, &parameters, OTHER_SLOT)
              && !Provider::TryEvaluate(list, handle, &parameters)
              && !Provider::OnRelease(handle, OTHER_SLOT) && !Provider::OnRelease(handle),
          "identical handle addresses in other modules cannot record or release the host feature");
    inspect(1, 40, 0, &asynchronous, CORE_SLOT);
    check(!Provider::Recording(CORE_SLOT, list) && asynchronous.feature_bound && !asynchronous.incomplete
              && asynchronous.recorded_mask == 1 && asynchronous.evaluations == 1
              && Provider::OnRelease(handle, CORE_SLOT),
          "the selected module can evaluate asynchronously and release after Present");
    provider.Close();
    d3d12_test::Check(provider.Initialize(gpu.device.Get(), nullptr, true), "create native DLSS-G provider");
    ++batch.sequence;
    d3d12_test::Check(provider.Begin(batch) && Provider::OnCreate(list, fg, NVSDK_NGX_Result_Success, handle),
                      "bind the private native inference list");
    bool called = false;
    const auto mismatched = Provider::TryEvaluate(nullptr, handle, &parameters, -1, [&] {
      called = true;
      return NVSDK_NGX_Result_Success;
    });
    check(!called && mismatched == NVSDK_NGX_Result_FAIL_InvalidParameter,
          "do not call NGX on an unverified recording device");
    const auto failed = Provider::TryEvaluate(list, handle, &parameters, -1, [&] {
      called = true;
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    });
    check(called && failed == NVSDK_NGX_Result_FAIL_InvalidParameter,
          "propagate NGX result for matching device");
    provider.End(0);
    check(Provider::OnRelease(handle), "release native DLSS-G after a rejected evaluation");
    provider.Close();
    if (info) {
      const auto messages = info->GetNumStoredMessages();
      for (UINT64 i = 0; i < messages; ++i) {
        SIZE_T bytes = 0;
        d3d12_test::Check(SUCCEEDED(info->GetMessage(i, nullptr, &bytes)), "debug message size");
        std::vector<uint8_t> buffer(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
        d3d12_test::Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "debug message");
        std::cerr << message->pDescription << '\n';
      }
      check(messages == 0, "D3D12 reports no unexpected state, copy or lifetime messages");
      std::cout << "XeFG provider D3D12 messages=" << messages << '\n';
    }
  } catch (const std::exception& error) {
    check(false, error.what());
  }
}

}  // namespace xefg_streamline_provider_cases
