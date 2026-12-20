/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "../sr/video_runtime.hpp"
#include "d3d12_test_gpu.hpp"

namespace video_runtime_cases {

inline int Run() {
  namespace addon = renodx::addons::dlss5;
  namespace backend = addon::temporal_backend;
  namespace dlss = addon::native_dlaa;
  namespace sr = addon::sr;
  using d3d12_test::Check;
  using Microsoft::WRL::ComPtr;
  using Clock = std::chrono::steady_clock;
  using Session = dlss::SessionDx12;
  using Feature = sr::video::FeatureDx12;
  using Result = dlss::Result;
  constexpr backend::VideoExtent SOURCE{1920, 1080}, UPSCALED{3840, 2160};
  constexpr auto FORMAT = DXGI_FORMAT_R8G8B8A8_UNORM;
  constexpr auto COMMON = D3D12_RESOURCE_STATE_COMMON;
  constexpr auto MEDIUM = sr::video::QualityLevel(true, 2);
  constexpr auto DEBLUR = sr::video::QualityLevel(false, 2);

  try {
    const auto directory = std::filesystem::current_path();
    d3d12_test::Gpu gpu(true);
    const auto* device = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    Check(device != nullptr, "missing D3D12 device identity");
    auto session = Session::ForDevice(device);
    Check(session && session->Start({.device = gpu.device.Get(), .owns_device_startup = true,
                                     .application_data = directory, .owned_log = &sr::ReceiveNgxLog}),
          "start the shared NGX device session");
    const auto check_status = [](const dlss::Status& status) {
      if (status.result == Result::READY) return;
      std::cerr << "VSR status=" << static_cast<unsigned>(status.result) << " sdk=0x" << std::hex
                << static_cast<uint32_t>(status.sdk) << " hresult=0x" << status.hresult << std::dec << '\n';
      throw std::runtime_error(status.reason ? status.reason : "VSR operation failed");
    };
    const auto deadline = Clock::now() + std::chrono::seconds(60);
    dlss::Status status{.result = Result::BUSY};
    auto* runtime = session->ReadVideo(&status);
    while (!runtime && status.result == Result::BUSY && Clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      runtime = session->ReadVideo(&status);
    }
    check_status(status);
    Check(runtime && runtime->video_available && runtime->initialized_here, "owned VSR capability");
    std::shared_ptr<Feature> feature;
    {
      const addon::ngx_serial::PresentTurn other(true);
      Check(other.owns(), "reserve NGX before the VSR preparation worker starts");
      const auto busy = addon::ngx_serial::present_busy.load();
      feature = Feature::Start(session, runtime, SOURCE, UPSCALED, FORMAT, MEDIUM);
      while (addon::ngx_serial::present_busy.load() == busy && Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      Check(addon::ngx_serial::present_busy.load() != busy && feature->Read().result == Result::BUSY,
            "VSR waits for a contended preparation turn");
    }
    while (feature->Read().result == Result::BUSY && Clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check_status(feature->Read());
    const auto module = GetModuleHandleW((directory / L"NR-Nexus" / L"nvngx_vsr.dll").c_str());
    const auto identity = sr::ResolveVideoRuntime(feature->Identity(), module);
    Check(module && identity.evidence == sr::RuntimeEvidence::FEATURE_IMAGE,
          "the staged VSR image must be loaded and agree with any Core version report");
    std::cout << "VSR runtime=" << identity.major << '.' << identity.minor << '.' << identity.patch << '.'
              << identity.revision << " core_log=" << static_cast<bool>(feature->Identity()) << '\n';

    auto source = gpu.Texture(SOURCE.width, SOURCE.height, FORMAT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto upload = gpu.CreateTextureTransfer(source.Get());
    std::vector<uint32_t> pixels(SOURCE.width * SOURCE.height);
    for (uint32_t y = 0; y < SOURCE.height; ++y) {
      for (uint32_t x = 0; x < SOURCE.width; ++x) {
        const auto base = (x < SOURCE.width / 2 ? 0xff3030a0u : 0xffa03030u);
        const auto detail = (x ^ y) % 37 + ((x + y / 2) % 29 < 2 ? 32u : 0u);
        pixels[y * SOURCE.width + x] = base + detail * 0x010101u;
      }
    }
    gpu.UploadTexture(source.Get(), upload, reinterpret_cast<const uint8_t*>(pixels.data()),
                      pixels.size() * sizeof(uint32_t), upload.row_bytes);
    gpu.Transition(source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, COMMON);
    const auto submit = [&] {
      gpu.Submit();
      Check(gpu.fence->GetCompletedValue() == gpu.serial && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
            "VSR queue completion on a healthy device");
    };
    submit();
    Check(feature->Record(gpu.list.Get(), source.Get(), source.Get(), DEBLUR, 1.f).result == Result::INVALID_INPUT,
          "reject an in-place VSR operation");

    const auto readback = [&](ID3D12Resource* texture, const d3d12_test::TextureTransfer& transfer) {
      gpu.Transition(texture, COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(texture, transfer);
      gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, COMMON);
      submit();
      return gpu.ReadTexture(transfer);
    };
    auto timestamps = d3d12_test::CreateTimestampQueries(gpu, 1);
    const auto record = [&](backend::VideoExtent size, uint32_t level, float strength) {
      ComPtr<ID3D12Resource> target;
      Check(SUCCEEDED(backend::AllocateVideoColor(gpu.device.Get(), size, FORMAT, &target)), "VSR output allocation");
      const auto transfer = gpu.CreateTextureTransfer(target.Get());
      timestamps.Begin(gpu.list.Get(), 0);
      check_status(feature->Record(gpu.list.Get(), source.Get(), target.Get(), level, strength));
      timestamps.EndAndResolve(gpu.list.Get(), 0);
      auto bytes = readback(target.Get(), transfer);
      Check(bytes.size() == size.width * size.height * 4u, "VSR readback dimensions");
      for (const auto row : {size.height / 4, size.height * 3 / 4}) {
        const auto left = (row * size.width + size.width / 4) * 4;
        const auto right = (row * size.width + size.width * 3 / 4) * 4;
        Check(bytes[left] > bytes[left + 2] && bytes[right] < bytes[right + 2],
              "VSR wrote both halves of the destination in RGB order");
      }
      std::cout << "VSR input=" << SOURCE.width << 'x' << SOURCE.height << " output=" << size.width << 'x'
                << size.height << " level=" << level << " strength=" << strength << " fence=" << gpu.serial
                << " gpu_ms=" << timestamps.Read(0).gpu_ms << '\n';
      return bytes;
    };
    const auto changed = [](const std::vector<uint8_t>& reference, const std::vector<uint8_t>& image) {
      Check(image.size() == reference.size(), "VSR comparison dimensions");
      size_t count = 0;
      for (size_t offset = 0; offset < image.size(); offset += 4) {
        if (std::memcmp(reference.data() + offset, image.data() + offset, 3) != 0) ++count;
      }
      return count;
    };
    const auto full = record(UPSCALED, MEDIUM, 1.f);
    const auto bicubic_delta = changed(full, record(UPSCALED, 0, 1.f));
    const auto quality_delta = changed(full, record(UPSCALED, sr::video::QualityLevel(true, 3), 1.f));
    const auto strength_delta = changed(full, record(UPSCALED, MEDIUM, .25f));
    const auto enhanced = record(SOURCE, DEBLUR, 1.f);
    const auto original = readback(source.Get(), upload);
    Check(original.size() == pixels.size() * 4 && std::memcmp(original.data(), pixels.data(), original.size()) == 0,
          "the input surface survived all VSR evaluations unchanged");
    const auto deblur_delta = changed(original, enhanced);
    std::cout << "VSR changed_pixels bicubic=" << bicubic_delta << " quality=" << quality_delta
              << " strength=" << strength_delta << " deblur=" << deblur_delta << '\n';
    Check(bicubic_delta && quality_delta && strength_delta && deblur_delta,
          "VSR quality, strength and deblur must affect delivered RGB");

    const std::weak_ptr<Feature> retired = feature;
    const std::weak_ptr<Session> closing = session;
    {
      // An in-flight game call prevents both feature release and device
      // shutdown. The caller may drop its last references in that interval.
      const addon::ngx_serial::Call game;
      Check(addon::ngx_serial::unlocked_in_flight.load() != 0, "reserve an ordinary NGX game call");
      session.reset();
      feature.reset();
      Check(retired.expired() && !closing.expired(), "busy VSR retirement retains the device session");
    }
    // A new lease on this device is available only after the previous
    // session's worker has finished shutdown.
    const auto shutdown = Clock::now() + std::chrono::seconds(10);
    while (Clock::now() < shutdown) {
      if (auto replacement = Session::ForDevice(device); replacement && !replacement->Started()) {
        session = std::move(replacement);
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    Check(closing.expired() && session, "VSR feature and NGX device lease retirement");
    std::cout << "PASS case=video-runtime-dx12 evidence=NATIVE_NGX+NATIVE_GPU\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "VSR DX12 failed: " << error.what() << '\n';
    return 1;
  }
}

}  // namespace video_runtime_cases
