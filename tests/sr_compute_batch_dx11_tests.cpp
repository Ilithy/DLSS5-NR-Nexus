/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3d11_1.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "sr/compute_batch_dx11.hpp"

int main() {
  using Microsoft::WRL::ComPtr;
  using renodx::addons::dlss5::sr::ComputeBatchDx11;
  try {
    const auto check = [](bool passed, const char* message) {
      if (!passed) throw std::runtime_error(message);
    };
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> base, deferred;
    ComPtr<ID3D11DeviceContext1> context;
    ComPtr<ID3D11InfoQueue> debug;
    check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                  nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &base))
              && SUCCEEDED(base.As(&context)) && SUCCEEDED(device.As(&debug))
              && SUCCEEDED(device->CreateDeferredContext(0, &deferred)), "debug D3D11.1 WARP device");
    constexpr char PROGRAM[] = R"(
      Texture2D<float> image : register(t11);
      RWTexture2D<float> target : register(u3);
      SamplerState nearest : register(s15);
      cbuffer Scale : register(b0) { float gain; }
      cbuffer Add : register(b1) { float bias; }
      [numthreads(1, 1, 1)] void Main(uint3 id : SV_DispatchThreadID) {
        float value = image.SampleLevel(nearest, (float2(id.xy) + 0.5) / float2(4, 2), 0);
        target[id.xy] = value * gain + bias;
      }
    )";
    ComPtr<ID3DBlob> bytecode, diagnostics;
    const auto compiled = D3DCompile(PROGRAM, sizeof(PROGRAM) - 1, nullptr, nullptr, nullptr, "Main", "cs_5_0",
                                     D3DCOMPILE_ENABLE_STRICTNESS, 0, &bytecode, &diagnostics);
    check(SUCCEEDED(compiled), diagnostics ? static_cast<const char*>(diagnostics->GetBufferPointer()) : "compile compute");
    ComPtr<ID3D11ComputeShader> shader;
    check(SUCCEEDED(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader)),
          "compute shader");
    const D3D11_SAMPLER_DESC sampler_desc{
        .Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MaxLOD = D3D11_FLOAT32_MAX};
    ComPtr<ID3D11SamplerState> sampler;
    check(SUCCEEDED(device->CreateSamplerState(&sampler_desc, &sampler)), "point sampler");

    struct Image {
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav;
    };
    constexpr auto FORMAT = DXGI_FORMAT_R32_FLOAT;
    constexpr D3D11_TEXTURE2D_DESC TEXTURE{.Width = 8, .Height = 4, .MipLevels = 2, .ArraySize = 1, .Format = FORMAT,
        .SampleDesc = {.Count = 1}, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
    constexpr D3D11_SHADER_RESOURCE_VIEW_DESC INPUT{.Format = FORMAT, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MostDetailedMip = 1, .MipLevels = 1}};
    constexpr D3D11_UNORDERED_ACCESS_VIEW_DESC OUTPUT{.Format = FORMAT, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MipSlice = 1}};
    std::array<Image, 2> images;
    using Pixels = std::array<float, 8>;
    constexpr Pixels ORIGINAL{1, 2, 3, 4, 5, 6, 7, 8};
    constexpr Pixels BLANK{};
    for (auto& image : images) {
      check(SUCCEEDED(device->CreateTexture2D(&TEXTURE, nullptr, &image.texture))
                && SUCCEEDED(device->CreateShaderResourceView(image.texture.Get(), &INPUT, &image.srv))
                && SUCCEEDED(device->CreateUnorderedAccessView(image.texture.Get(), &OUTPUT, &image.uav)), "mip-one views");
      context->UpdateSubresource(image.texture.Get(), 1, nullptr, BLANK.data(), 4 * sizeof(float), 0);
    }
    context->UpdateSubresource(images[0].texture.Get(), 1, nullptr, ORIGINAL.data(), 4 * sizeof(float), 0);
    auto staging_desc = TEXTURE;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.BindFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    check(SUCCEEDED(device->CreateTexture2D(&staging_desc, nullptr, &staging)), "readback storage");
    const auto read = [&](size_t index) {
      context->CopySubresourceRegion(staging.Get(), 1, 0, 0, 0, images[index].texture.Get(), 1, nullptr);
      D3D11_MAPPED_SUBRESOURCE mapped{};
      check(SUCCEEDED(context->Map(staging.Get(), 1, D3D11_MAP_READ, 0, &mapped)), "downstream readback");
      Pixels result{};
      for (size_t y = 0; y < 2; ++y) {
        std::memcpy(result.data() + y * 4, static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch, 4 * sizeof(float));
      }
      context->Unmap(staging.Get(), 1);
      return result;
    };
    constexpr D3D11_BUFFER_DESC DYNAMIC{.ByteWidth = 1024, .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
    ComPtr<ID3D11Buffer> dynamic;
    check(SUCCEEDED(device->CreateBuffer(&DYNAMIC, nullptr, &dynamic)), "dynamic constant buffer");
    const auto bind = [&](size_t source) {
      context->ClearState();
      context->CSSetShader(shader.Get(), nullptr, 0);
      context->CSSetShaderResources(11, 1, images[source].srv.GetAddressOf());
      context->CSSetUnorderedAccessViews(3, 1, images[1 - source].uav.GetAddressOf(), nullptr);
      context->CSSetSamplers(15, 1, sampler.GetAddressOf());
    };
    ComputeBatchDx11 batch;
    check(!batch.Capture(deferred.Get(), 4, 2, 1) && !batch.Replay(), "no commands accepted from deferred contexts");
    std::array<Pixels, 2> expected{ORIGINAL, BLANK};
    static_assert(ComputeBatchDx11::CAPACITY == 6);
    for (UINT step = 0; step < ComputeBatchDx11::CAPACITY; ++step) {
      const auto source = step % 2;
      bind(source);
      const UINT first[]{source * 16, 32 + source * 16};
      const UINT count[]{16, 16};
      const float bias = static_cast<float>(step + 1);
      D3D11_MAPPED_SUBRESOURCE mapped{};
      check(SUCCEEDED(context->Map(dynamic.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)), "rename source constants");
      std::memset(mapped.pData, 0, DYNAMIC.ByteWidth);
      static_cast<float*>(mapped.pData)[first[0] * 4] = 2.f;
      static_cast<float*>(mapped.pData)[first[1] * 4] = bias;
      context->Unmap(dynamic.Get(), 0);
      ID3D11Buffer* constants[]{dynamic.Get(), dynamic.Get()};
      context->CSSetConstantBuffers1(0, 2, constants, first, count);
      check(batch.Capture(base.Get(), 4, 2, 1) && !batch.Busy() && batch.Size() == step + 1 && batch.Context() == base.Get(),
            "retain the complete immediate dispatch");
      UINT offset = 0, length = 0;
      auto* saved = batch.Constants(step, 1, &offset, &length);
      check(saved && saved == batch.Constants(step, 0) && saved != dynamic.Get() && offset == first[1] && length == count[1]
                && (!step || batch.Constants(step - 1, 0) != saved)
                && batch.Srv(step, 11) == images[source].srv.Get() && batch.Uav(step, 3) == images[1 - source].uav.Get(),
            "the exact views and two ranges share one immutable per-dispatch copy");
      for (size_t pixel = 0; pixel < ORIGINAL.size(); ++pixel) {
        expected[1 - source][pixel] = 2 * expected[source][pixel] + bias;
      }
    }
    check(!batch.Capture(base.Get(), 4, 2, 1) && !batch.Srv(6, 0) && !batch.Uav(0, 4), "bounded prefix");
    context->ClearState();
    check(read(0) == ORIGINAL && read(1) == BLANK, "capture itself executed no game dispatch");
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);
    context->CSSetShaderResources(11, 1, images[1].srv.GetAddressOf());
    context->CSSetUnorderedAccessViews(3, 1, images[0].uav.GetAddressOf(), nullptr);
    check(batch.Replay() && !batch.Replay() && !batch.Size() && !batch.Context() && !batch.Srv(0, 11)
              && !batch.Constants(0, 0), "replay consumes the prefix exactly once");
    ComPtr<ID3D11ShaderResourceView> restored_srv;
    ComPtr<ID3D11UnorderedAccessView> restored_uav;
    ComPtr<ID3D11ComputeShader> restored_cs;
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    context->CSGetShaderResources(11, 1, &restored_srv);
    context->CSGetUnorderedAccessViews(3, 1, &restored_uav);
    context->CSGetShader(&restored_cs, nullptr, nullptr);
    context->IAGetPrimitiveTopology(&topology);
    check(restored_srv.Get() == images[1].srv.Get() && restored_uav.Get() == images[0].uav.Get() && !restored_cs
              && topology == D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP, "preserve the interrupted application state");
    context->ClearState();
    check(read(0) == expected[0] && read(1) == expected[1], "all six dependent dispatches read their own constants and mip");

    constexpr D3D11_BUFFER_DESC SMALL{.ByteWidth = 32, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    std::array<float, 8> data{3.f};
    const D3D11_SUBRESOURCE_DATA initial{.pSysMem = data.data()};
    ComPtr<ID3D11Buffer> compact_buffer;
    check(SUCCEEDED(device->CreateBuffer(&SMALL, &initial, &compact_buffer)), "engine-sized non-ranged constants");
    ID3D11Buffer* buffers[]{compact_buffer.Get(), compact_buffer.Get()};
    for (bool replace : {true, false}) {
      bind(0);
      context->CSSetConstantBuffers(0, 2, buffers);
      check(batch.Capture(base.Get(), 4, 2, 1), "reuse after replay with a different buffer size");
      context->ClearState();
      if (replace) {
        batch.Discard();
        check(!batch.Replay() && read(1) == expected[1], "accepted replacement discards all original work");
      } else {
        check(!batch.Capture(base.Get(), 4, 2, 1) && batch.Size() == 1, "missing next shader preserves the prefix");
        data[0] = 94.f;
        context->UpdateSubresource(compact_buffer.Get(), 0, nullptr, data.data(), 0, 0);
        batch.Reset();
        for (size_t i = 0; i < ORIGINAL.size(); ++i) {
          expected[1][i] = 3 * expected[0][i] + 3;
        }
        check(!batch.Size() && !batch.Context() && read(1) == expected[1], "reset replays pre-update constants before teardown");
      }
    }
    for (UINT64 index = 0; index < debug->GetNumStoredMessages(); ++index) {
      SIZE_T bytes = 0;
      check(SUCCEEDED(debug->GetMessage(index, nullptr, &bytes)), "debug message size");
      std::vector<std::byte> storage(bytes);
      auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
      check(SUCCEEDED(debug->GetMessage(index, message, &bytes)), "read debug message");
      check(message->Severity > D3D11_MESSAGE_SEVERITY_WARNING, message->pDescription);
    }
    std::cout << "PASS case=sr-compute-batch-dx11 evidence=WARP\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "D3D11 compute replay failed: " << error.what() << '\n';
    return 1;
  }
}
