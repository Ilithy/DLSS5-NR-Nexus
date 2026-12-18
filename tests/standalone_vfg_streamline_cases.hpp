/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <exception>
#include <span>
#include <vector>

#include "../temporal/standalone_vfg_window.hpp"
#include "../temporal/xefg_streamline_output.hpp"
#include "../temporal_fg_api.hpp"
#include "d3d12_test_gpu.hpp"

namespace standalone_vfg_window_cases {
namespace sl_fg = renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline;

inline std::vector<uint8_t> ReadTexture(d3d12_test::Gpu* gpu, ID3D12Resource* resource) {
  auto transfer = gpu->CreateTextureTransfer(resource);
  gpu->Transition(resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu->RecordTextureReadback(resource, transfer);
  gpu->Transition(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  gpu->Submit();
  return gpu->ReadTexture(transfer);
}

// Inspect both the packed model output and composited texture contracts before
// returning the input fence, and let the existing DXGI observer capture B.
struct StreamlineSession final : sl_fg::Session {
  explicit StreamlineSession(d3d12_test::Gpu* device) : gpu(device) {}

  HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept override {
    return E_NOTIMPL;
  }

  bool Supports(const DXGI_SWAP_CHAIN_DESC1& description, DXGI_COLOR_SPACE_TYPE color_space,
                uint32_t interpolations) const noexcept override {
    return supported && description.Width == surface.Width && description.Height == surface.Height
        && description.Format == surface.Format && color_space == space && interpolations != 0 && interpolations <= 2;
  }

  HRESULT Close() noexcept override {
    ++closes;
    return sl_fg::Session::Close();
  }

  HRESULT Present(IDXGISwapChain4* chain, UINT interval, UINT flags, const sl_fg::Inputs* inputs,
                  std::span<ID3D12Resource* const> images, sl_fg::Submission* submission) noexcept override {
    *submission = {};
    ++calls;
    try {
      using d3d12_test::Check;
      phases.clear();
      if (!supported || disabled_retry) {
        Check(inputs == nullptr && images.empty() && (held_input == nullptr || held_input->GetCompletedValue() == 1),
              "VFG Streamline retires any previous input before submitting an untagged B");
        return chain->Present(interval, flags);
      }
      Check(inputs != nullptr, "VFG Streamline carries the source identity even on a base-only submission");
      const auto& frame = inputs->frame;
      Check(frame.present_id != 0 && frame.present_id != last_present_id
                && frame.source_epoch == source.buffer_generation && frame.source_sequence == source.application_attempt
                && frame.color_version == source.application_attempt && frame.color_space == space,
            "VFG Streamline delivers the current application's epoch, attempt, color and output space");
      last_present_id = frame.present_id;
      Check(frame.color_only && frame.motion.texture == nullptr && frame.depth.texture == nullptr
                && frame.hudless.texture == nullptr && frame.ui.texture == nullptr
                && inputs->guides[0] == nullptr && inputs->guides[1] == nullptr,
            "VFG Streamline receives color without auxiliary guides");
      Check(frame.enabled == !images.empty() && frame.interpolations == images.size()
                && frame.base.texture != nullptr && frame.base.state == D3D12_RESOURCE_STATE_COMMON,
            "VFG Streamline has exactly the requested phase count and a readable base");
      base = ReadTexture(gpu, frame.base.texture);
      Check(buffers.empty() ? inputs->footprints.empty()
                            : inputs->footprints.size() == images.size() && images.size() <= buffers.size(),
            "VFG Streamline identifies packed inputs only for complete direct groups");
      for (size_t i = 0; i < images.size(); ++i) {
        auto* image = images[i];
        Check(image != nullptr && image != frame.base.texture, "VFG Streamline separates generated images from B");
        if (buffers.empty()) {
          phases.push_back(ReadTexture(gpu, image));
          continue;
        }
        const auto& location = inputs->footprints[i];
        const auto& layout = location.Footprint;
        auto transfer = gpu->CreateTextureTransfer(frame.base.texture);
        Check(image == buffers[i].buffer.Get() && image->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_BUFFER
                  && location.Offset == buffers[i].footprint.Offset && layout.Format == surface.Format
                  && layout.Width == surface.Width && layout.Height == surface.Height && layout.Depth == 1
                  && layout.RowPitch == transfer.footprint.Footprint.RowPitch && layout.RowPitch > transfer.row_bytes
                  && location.Offset + transfer.allocation_bytes <= image->GetDesc().Width,
              "VFG Streamline passes each original model buffer with its padded layout in phase order");
        gpu->Retain(transfer.readback.Get());
        gpu->Transition(image, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu->list->CopyBufferRegion(transfer.readback.Get(), 0, image, location.Offset, transfer.allocation_bytes);
        gpu->Transition(image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        gpu->Submit();
        phases.push_back(gpu->ReadTexture(transfer));
      }
      const auto result = chain->Present(interval, flags);
      auto& receipt = submission->host;
      receipt.enabled = frame.enabled;
      receipt.state_valid = result == S_OK;
      receipt.presented = result == S_OK ? frame.interpolations + 1 : 0;
      receipt.input_fence = held_input != nullptr ? held_input : gpu->fence;
      receipt.input_value = held_input != nullptr ? 1 : gpu->serial;
      if (refuse_rate && frame.enabled && result == S_OK) {
        receipt = {.presented = 1, .tagged = true, .state_valid = true, .result = sl::Result::eErrorInvalidParameter,
                   .activation_result = sl::Result::eErrorInvalidParameter, .stage = "slDLSSGSetOptions"};
        CompleteProvider(true, true, {}, receipt, result, frame.interpolations);
        return result;
      }
      // Host success without provider confirmation must not count as delivered I.
      submission->interpolated = result == S_OK && frame.enabled && confirm;
      return result;
    } catch (...) {
      error = std::current_exception();
      return E_FAIL;
    }
  }

  d3d12_test::Gpu* gpu;
  renodx::addons::dlss5::temporal_backend::ApplicationFrameIdentityDxgi source;
  std::span<const renodx::addons::dlss5::temporal_backend::standalone_vfg::SharedImage> buffers;
  D3D12_RESOURCE_DESC surface{};
  DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  uint32_t calls = 0, last_present_id = 0, closes = 0;
  bool confirm = true, refuse_rate = false, supported = true, disabled_retry = false;
  Microsoft::WRL::ComPtr<ID3D12Fence> held_input;
  std::vector<uint8_t> base;
  std::vector<std::vector<uint8_t>> phases;
  std::exception_ptr error;
};
}  // namespace standalone_vfg_window_cases
