/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <d3d12sdklayers.h>
#include <DirectXPackedVector.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <vector>

#include <nr_fg_output_marker.hpp>

#include "d3d12_test_gpu.hpp"

// Include beside nr_edit_reuse_gpu_cases.hpp in the existing native fixture.
// This Run uses that fixture's Gpu/transfer/submission helpers only.
namespace nr_fg_output_marker_gpu_cases {
namespace marker = renodx::addons::dlss5::fg_output_marker;
namespace submission = renodx::addons::dlss5::submission;
using d3d12_test::Check;
using d3d12_test::Gpu;
using Microsoft::WRL::ComPtr;

inline int Run() {
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    Check(renodx::utils::directx::Initialize(), "initialize marker DirectX entry points");
    namespace runtime = renodx::addons::dlss5::internal;
    namespace control = runtime::dev_control;
    runtime::enabled = true;
    runtime::hook_point = runtime::kHookUpscaled;
    runtime::native_fg_declaration = runtime::NativeFgDeclaration::kUnknown;
    runtime::native_fg_public_off = false;
    runtime::edit_reuse_enabled = false;
    constexpr auto marker_fixture_handle = uintptr_t{0xF60011};
    auto* const fg = reinterpret_cast<const NVSDK_NGX_Handle*>(marker_fixture_handle);
    runtime::created_feature_ids.emplace(fg, NVSDK_NGX_Feature_FrameGeneration);
    const auto arm = [](const char* id) {
      return control::Execute({{"id", id}, {"op", "fg_output_marker"}, {"action", "arm"}, {"mode", "foveated"}});
    };
    runtime::nr_foveated_enabled = false;
    const auto disabled = arm("foveated-marker-not-running");
    Check(disabled["ok"] == false && disabled["reason"] == "foveated_nr_not_running",
          "spatial intent must be active to arm the diagnostic");
    runtime::nr_foveated_enabled = true;
    runtime::stack_passes = 2;
    const auto wrong_stack = arm("foveated-marker-stack");
    Check(wrong_stack["ok"] == false && wrong_stack["reason"] == "marker_route_unavailable",
          "only the one-pass native route can arm the diagnostic");
    runtime::stack_passes = 1;
    runtime::created_feature_ids.erase(fg);
    const auto no_receiver = arm("foveated-marker-no-receiver");
    Check(!no_receiver["ok"] && no_receiver["reason"] == "marker_route_unavailable",
          "an unregistered native receiver cannot arm the marker");
    runtime::created_feature_ids.emplace(fg, NVSDK_NGX_Feature_FrameGeneration);
    constexpr auto other_fixture_handle = uintptr_t{0xF60012};
    auto* const other = reinterpret_cast<const NVSDK_NGX_Handle*>(other_fixture_handle);
    runtime::created_feature_ids.emplace(other, NVSDK_NGX_Feature_FrameGeneration);
    const auto ambiguous = arm("foveated-marker-ambiguous-receiver");
    Check(!ambiguous["ok"] && ambiguous["reason"] == "marker_route_unavailable",
          "a choice between two registered native receivers cannot arm the marker");
    runtime::created_feature_ids.erase(other);
    Check(!runtime::ReadEditReuseFgEnvironmentLocked().available,
          "a registered receiver does not invent the old global FG On declaration");
    const auto armed = arm("foveated-marker-arm");
    Check(armed["ok"] && armed["marker"]["mode"] == "foveated"
          && runtime::fg_output_marker_window.spatial_witness && !runtime::edit_reuse_enabled.load(),
          "a native spatial run arms without x2 or the unrelated global declaration");
    const auto capture = control::Execute({{"id", "foveated-native-consumer"}, {"op", "fg_consumer_capture"},
        {"action", "arm"}, {"output_directory", std::filesystem::current_path().generic_string()},
        {"capture_id", "foveated-native-consumer"}, {"roi", {{"x", 0}, {"y", 0}, {"width", 32}, {"height", 16}}}});
    Check(capture["ok"] && capture["native_receiver"]["feature_handle"] == marker_fixture_handle
              && capture["capture"]["status"] == "armed" && capture["capture"]["reason"] == "waiting_for_actual_fg_consumer",
          "native capture names the registered feature while it awaits a real SDK call");
    renodx::addons::dlss5::screenshot::AbortPending();
    const auto stopped = control::Execute({{"id", "foveated-marker-stop"}, {"op", "fg_output_marker"}, {"action", "stop"}});
    Check(stopped["ok"] && !runtime::fg_output_marker_window.enabled, "stop only the explicit witness");
    runtime::created_feature_ids.erase(fg);
    runtime::nr_foveated_enabled = false;
    std::cout << "PASS Foveated marker command scope CPU+MOCK\n";

    namespace sr = renodx::addons::dlss5::sr;
    constexpr uint32_t width = 256, height = 192;
    constexpr marker::Region shifted{.x = 0, .y = height - marker::kMarkerHeight};
    const control::Json arm_sr{{"id", "sr-arm"}, {"op", "sr_output_marker"}, {"action", "arm"}, {"stage", "sr"}};
    Check(control::Execute(arm_sr)["reason"] == "no_active_dx12_sr", "SR marker requires an actual SR observation");
    const sr::Binding binding{.token = 20, .source = sr::Source::XESS, .api = sr::Api::DX12,
        .requested = {.enabled = true, .preset = 11}, .create_preset = 11, .create_quality = 2,
        .output_width = width, .output_height = height};
    sr::ObserveEvaluation(binding, nullptr, NVSDK_NGX_Result_Success);
    auto arm_valid = arm_sr;
    arm_valid["id"] = "sr-valid";
    const auto sr_begin = control::Execute(arm_valid);
    const auto sr_status = control::Execute({{"id", "sr-query"}, {"op", "sr_output_marker"}, {"action", "status"}});
    Check(sr_begin["ok"] && sr_status["sr"]["source"] == "XeSS" && sr_status["sr"]["create_preset"] == 11
              && sr_status["marker"]["recorded"] == 0 && sr_status["marker"]["token"] == 20
              && sr_status["marker"]["roi"]["x"] == width / 4 && sr_status["marker"]["roi"]["y"] == height / 3
              && sr_status["driver"].contains("preset_overridden") && control::Execute(arm_valid) == sr_begin,
          "SR control identifies the selected invocation, distinguishes requests and driver evidence, and replays receipts");
    Check(control::Execute({{"id", "sr-invalid"}, {"op", "sr_output_marker"}, {"action", "arm"}, {"stage", "fg"}})["reason"]
              == "invalid_sr_marker_request", "SR marker refuses unknown stages");
    Check(control::Execute({{"id", "sr-stop"}, {"op", "sr_output_marker"}, {"action", "stop"}})["marker"]["stopped"],
          "SR marker stops independently of frame generation");
    unsigned serial = 0;
    const auto positioned = [&](control::Json coordinates) {
      auto request = arm_sr;
      request["id"] = "sr-origin-" + std::to_string(++serial);
      request.update(coordinates);
      return control::Execute(request);
    };
    Check(positioned({{"x", 0u}})["reason"] == "invalid_sr_marker_request"
              && positioned({{"x", -1}, {"y", 0u}})["reason"] == "invalid_sr_marker_request"
              && positioned({{"x", 1.5}, {"y", 0u}})["reason"] == "invalid_sr_marker_request"
              && positioned({{"x", 1ull << 32}, {"y", 0u}})["reason"] == "invalid_sr_marker_request",
          "marker coordinates require two unsigned pixel indices without truncation");
    Check(positioned({{"x", UINT32_MAX}, {"y", 0u}})["reason"] == "marker_out_of_bounds"
              && positioned({{"x", 0u}, {"y", shifted.y + 1}})["reason"] == "marker_out_of_bounds",
          "out-of-bounds markers cannot wrap into the target");
    const auto origin = positioned({{"x", shifted.x}, {"y", shifted.y}});
    Check(origin["ok"] && origin["marker"]["roi"] == control::Json{{"x", shifted.x}, {"y", shifted.y},
              {"width", shifted.width}, {"height", shifted.height}},
          "marker may touch the exact output edge and reports its rectangle");
    Check(control::Execute({{"id", "sr-origin-stop"}, {"op", "sr_output_marker"}, {"action", "stop"}})
              ["marker"]["roi"] == origin["marker"]["roi"], "stopping preserves the recorded origin");
    sr::Forget(binding);

    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu(false);
    ComPtr<ID3D12InfoQueue> info;
    gpu.device.As(&info);
    const auto texture = [&](DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = format, .SampleDesc = {1, 0}, .Flags = flags};
      ComPtr<ID3D12Resource> result;
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
          D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&result))), "marker test texture");
      return result;
    };
    auto target = texture(DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto transfer = gpu.CreateTextureTransfer(target.Get());
    std::vector<uint16_t> original(static_cast<size_t>(width) * height * 4);
    for (uint32_t pixel = 0; pixel < width * height; ++pixel) {
      const std::array<float, 4> values{
          .25f + .03125f * (pixel % 8), 5.5f, -.5f, .375f + .03125f * (pixel % 4)};
      for (size_t channel = 0; channel < values.size(); ++channel) {
        original[pixel * 4 + channel] = DirectX::PackedVector::XMConvertFloatToHalf(values[channel]);
      }
    }
    gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(target.Get(), transfer, reinterpret_cast<const uint8_t*>(original.data()),
        original.size() * sizeof(uint16_t), width * 8);
    gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    marker::State state;
    const auto region = marker::RegionFor(width, height);
    Check(region.x == 64 && region.y == 64 && region.width == 128 && region.height == 64,
        "marker ROI follows the documented full-target placement");
    std::array<IUnknown*, 4> objects{};
    std::vector<uint8_t> refresh;
    for (uint32_t phase = 0; phase < 3; ++phase) {
      const auto bits = (phase == 2 ? marker::SpatialPattern(0xAD) : marker::kPatternBits);
      Check(marker::Record(gpu.device.Get(), gpu.list.Get(), &state, target.Get(), width, height, 1, phase == 1, bits)
              == marker::Result::RECORDED,
          "record a linear FP16 marker phase");
      if (phase == 0) objects = state.Objects();
      Check(state.Objects() == objects && state.target.Get() == target.Get(),
          "both phases reuse immutable PSO/root/heap and retain the target");
      Check(!submission::ResourceReleasable(&state), "first marker recording tracks its stable owner");
      for (auto* object : objects) {
        Check(object != nullptr && !submission::ResourceReleasable(object),
            "first marker recording tracks every newly prepared GPU object");
      }
      gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(target.Get(), transfer);
      gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      gpu.Submit();
      const auto bytes = gpu.ReadTexture(transfer);
      Check(bytes.size() == original.size() * sizeof(uint16_t), "marker readback retains the full FP16 target");
      // Golden cell rows, LSB at the left. Last two cells are phase complements.
      const std::array<uint8_t, 4> rows{static_cast<uint8_t>(phase == 2 ? 0x1E : 0xB3), 0x4E, 0xD6,
                                        static_cast<uint8_t>(phase == 1 ? 0x59 : 0x99)};
      for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          const auto pixel = static_cast<size_t>(y) * width + x;
          const auto* actual = bytes.data() + pixel * 8;
          const auto* expected = original.data() + pixel * 4;
          const bool inside = x >= region.x && x < region.x + region.width
              && y >= region.y && y < region.y + region.height;
          if (!inside) {
            Check(std::memcmp(actual, expected, 8) == 0, "marker leaves ROI-exterior RGBA byte-identical");
            continue;
          }
          std::array<uint16_t, 4> value{};
          std::memcpy(value.data(), actual, 8);
          Check(value[3] == expected[3], "marker preserves each nonzero original FP16 alpha");
          const auto column = (x - region.x) / 16;
          const auto row = (y - region.y) / 16;
          const bool high = ((rows[row] >> column) & 1u) != 0;
          const auto expected_rgb = DirectX::PackedVector::XMConvertFloatToHalf(high ? 4.f : .125f);
          Check(value[0] == expected_rgb && value[1] == expected_rgb && value[2] == expected_rgb,
              "marker writes the fixed binary geometry and complementary phase cells");
        }
      }
      if (phase == 0) refresh = bytes;
      else Check(bytes != refresh, "reuse and numbered spatial markers differ from the fresh marker on the GPU");
      Check(submission::ResourceReleasable(&state), "completed and retired marker recording releases its owner");
      for (auto* object : objects) {
        Check(submission::ResourceReleasable(object), "completed and retired marker recording releases GPU objects");
      }
    }
    auto scratch = texture(DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto workset = std::make_unique<runtime::FinalResources>();
    workset->hdr_mode = 1;
    runtime::SrOutputMarker witness;
    witness.Arm(binding, false, runtime::SteadyNowNs(), shifted);
    witness.sequence = 1;
    gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(target.Get(), transfer, reinterpret_cast<const uint8_t*>(original.data()),
        original.size() * sizeof(uint16_t), width * 8);
    gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.Transition(scratch.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    witness.Record(gpu.device.Get(), gpu.list.Get(), workset.get(), scratch.Get(), target.Get());
    runtime::CopyMip0(gpu.list.Get(), scratch.Get(), target.Get());
    gpu.Transition(scratch.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(scratch.Get(), transfer);
    gpu.Submit();
    std::vector<uint8_t> translated(refresh.size());
    std::memcpy(translated.data(), original.data(), translated.size());
    for (uint32_t y = 0; y < shifted.height; ++y) {
      for (uint32_t x = 0; x < shifted.width; ++x) {
        const auto src = ((region.y + y) * width + region.x + x) * 8;
        const auto dst = ((shifted.y + y) * width + shifted.x + x) * 8;
        std::memcpy(translated.data() + dst, refresh.data() + src, 6);
      }
    }
    Check(gpu.ReadTexture(transfer) == translated && witness.window.recorded == 1,
          "NR copy-in reads the translated RGB marker from the actual SR output and keeps the original alpha");
    witness.window.Stop("explicit_stop");
    witness.Arm(binding, true, runtime::SteadyNowNs(), shifted);
    witness.sequence = 2;
    witness.Record(gpu.device.Get(), gpu.list.Get(), workset.get(), scratch.Get(), target.Get());
    gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    runtime::CopyMip0(gpu.list.Get(), target.Get(), scratch.Get());
    gpu.Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.RecordTextureReadback(target.Get(), transfer);
    gpu.Submit();
    const auto marked = gpu.ReadTexture(transfer);
    Check(marked.size() == refresh.size() && witness.window.request_generation == 2 && witness.window.recorded == 1,
          "the NR copy-back records an independent final marker");
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const auto offset = (static_cast<size_t>(y) * width + x) * 8;
        const bool inside = x >= shifted.x && x < shifted.x + shifted.width
            && y >= shifted.y && y < shifted.y + shifted.height;
        Check((std::memcmp(marked.data() + offset, translated.data() + offset, 6) != 0) == inside
                  && std::memcmp(marked.data() + offset + 6, translated.data() + offset + 6, 2) == 0,
              "the inverse post-NR code changes only ROI RGB while retaining every alpha");
      }
    }
    for (const auto& stamp : workset->sr_output_markers) {
      Check(stamp != nullptr && stamp->target.Get() == scratch.Get() && submission::ResourceReleasable(stamp.get()),
            "markers retire by recording and retain only workset scratch");
    }
    witness.height = height - 1;
    witness.Record(gpu.device.Get(), gpu.list.Get(), workset.get(), scratch.Get(), target.Get());
    Check(witness.window.stopped && witness.window.recorded == 1
              && std::string_view(witness.window.reason) == "marker_out_of_bounds",
          "revalidate the effective height before another GPU write");
    std::cout << "PASS SR and NR marker evidence=WARP translated pre-copy and post-copy pixels\n";
    auto pq_target = texture(DXGI_FORMAT_R10G10B10A2_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto pq_transfer = gpu.CreateTextureTransfer(pq_target.Get());
    std::vector<uint32_t> pq_original(static_cast<size_t>(width) * height);
    for (uint32_t pixel = 0; pixel < width * height; ++pixel) {
      pq_original[pixel] = (pixel & 1023u) | (((pixel * 3u) & 1023u) << 10)
          | (((pixel * 7u) & 1023u) << 20) | ((pixel & 3u) << 30);
    }
    gpu.Transition(pq_target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(pq_target.Get(), pq_transfer, reinterpret_cast<const uint8_t*>(pq_original.data()),
        pq_original.size() * sizeof(uint32_t), width * 4);
    gpu.Transition(pq_target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    marker::State pq_state;
    const auto pq_code = [](double nits) {
      const auto powered = std::pow(nits / 10000., 2610. / 16384.);
      const auto encoded = std::pow((3424. / 4096. + (2413. / 128.) * powered)
              / (1. + (2392. / 128.) * powered), 2523. / 32.);
      return static_cast<uint32_t>(std::lround(encoded * 1023.));
    };
    for (uint32_t phase = 0; phase < 2; ++phase) {
      Check(marker::Record(gpu.device.Get(), gpu.list.Get(), &pq_state, pq_target.Get(), width, height, 2, phase != 0)
              == marker::Result::RECORDED,
          "record an explicitly PQ-encoded RGB10A2 marker phase");
      Check(!submission::ResourceReleasable(&pq_state), "PQ marker owner remains tracked until its recording completes");
      gpu.Transition(pq_target.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(pq_target.Get(), pq_transfer);
      gpu.Transition(pq_target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      gpu.Submit();
      const auto bytes = gpu.ReadTexture(pq_transfer);
      Check(bytes.size() == pq_original.size() * sizeof(uint32_t), "PQ readback retains the full packed target");
      const std::array<uint8_t, 4> rows{0xB3, 0x4E, 0xD6, static_cast<uint8_t>(phase == 0 ? 0x99 : 0x59)};
      for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          const auto pixel = static_cast<size_t>(y) * width + x;
          uint32_t actual = 0;
          std::memcpy(&actual, bytes.data() + pixel * 4, 4);
          const bool inside = x >= region.x && x < region.x + region.width
              && y >= region.y && y < region.y + region.height;
          if (!inside) {
            Check(actual == pq_original[pixel], "PQ marker leaves every exterior packed RGBA word unchanged");
            continue;
          }
          const auto column = (x - region.x) / 16;
          const auto row = (y - region.y) / 16;
          const bool high = ((rows[row] >> column) & 1u) != 0;
          const auto code = pq_code(high ? 320. : 10.);
          const auto expected = code | (code << 10) | (code << 20) | (pq_original[pixel] & 0xC0000000u);
          Check(actual == expected, "PQ marker encodes neutral 320/10-nit cells while preserving every two-bit alpha value");
        }
      }
      Check(submission::ResourceReleasable(&pq_state), "completed PQ recording releases its stable marker owner");
      for (auto* object : pq_state.Objects()) {
        Check(object != nullptr && submission::ResourceReleasable(object), "completed PQ recording releases every marker object");
      }
    }
    marker::State rejected;
    auto other_format = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto no_uav = texture(DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE);
    Check(marker::Record(gpu.device.Get(), gpu.list.Get(), &rejected, other_format.Get(), width, height, 1, false)
            == marker::Result::NOT_SUPPORTED,
        "marker rejects an otherwise valid float32 UAV instead of expanding format support");
    Check(marker::Record(gpu.device.Get(), gpu.list.Get(), &rejected, no_uav.Get(), width, height, 1, false)
            == marker::Result::NOT_SUPPORTED,
        "marker rejects FP16 resources without UAV capability");
    Check(marker::Record(gpu.device.Get(), gpu.list.Get(), &rejected, target.Get(), width, height, 2, false)
            == marker::Result::NOT_SUPPORTED,
        "marker rejects the mismatched PQ/FP16 contract without changing the encoding proxy");
    Check(marker::Record(gpu.device.Get(), gpu.list.Get(), &rejected, target.Get(), width - 1, height, 1, false)
            == marker::Result::NOT_SUPPORTED && !rejected.attempted,
        "marker requires the complete target extent and rejects before creating GPU state");
    if (info != nullptr) {
      for (UINT64 index = 0; index < info->GetNumStoredMessages(); ++index) {
        SIZE_T size = 0;
        info->GetMessage(index, nullptr, &size);
        std::vector<uint8_t> storage(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(index, message, &size)), "marker debug message");
        Check(message->Severity > D3D12_MESSAGE_SEVERITY_ERROR, message->pDescription);
      }
    }
    std::cout << "PASS FG output marker evidence=WARP pixels; no FG runtime or game handoff exercised\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL FG output marker: " << error.what() << '\n';
    return 1;
  }
}

}  // namespace nr_fg_output_marker_gpu_cases

#endif
