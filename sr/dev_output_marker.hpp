/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Composed inside dlss5::internal, after the D3D12 copy and marker contracts.
// Like the FG marker, this window is serialized by runtime_mutex.
struct SrOutputMarker {
  FgOutputMarkerWindow window;
  bool after_nr = false;
  bool at_present = false;
  sr::Api api = sr::Api::DX12;
  sr::Source source = sr::Source::NATIVE;
  uint64_t token = 0;
  uint64_t configuration = 0;
  uint64_t sequence = 0;
  uintptr_t output = 0;
  uintptr_t application_color = 0;
  uint64_t capture = 0;
  uint64_t epoch = 0;
  uint64_t temporal_sequence = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint8_t encoding = 0;
  float linear_white_scale = 1.f;
  uintptr_t sr_motion = 0;
  uintptr_t sr_depth = 0;
  uintptr_t nr_motion = 0;
  uintptr_t nr_depth = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  std::optional<fg_output_marker::Region> requested_region;
  uint32_t evaluations = 0;
  uint32_t accepted = 0;
  uint32_t native_pairs = 0;
  uint32_t copies = 0;
  uint32_t bridge_copies = 0;

  void Arm(const sr::Binding& binding, bool nr, int64_t now,
           std::optional<fg_output_marker::Region> origin = std::nullopt, float white_scale = 1.f) {
    const auto generation = window.request_generation;
    *this = {.after_nr = nr, .at_present = nr && hook_point.load() == kHookPresent,
             .api = binding.api, .source = binding.source, .token = binding.token,
             .configuration = configuration_generation.load(),
             .linear_white_scale = white_scale,
             .width = binding.output_width, .height = binding.output_height, .requested_region = origin};
    window.request_generation = generation;
    window.Arm(now);
  }

  fg_output_marker::Region Region() const {
    return requested_region.value_or(fg_output_marker::RegionFor(width, height));
  }

  float LinearWhite(float pre_exposure) const {
    // Keep the same representable range across DX11, DX12 and Vulkan.
    return fg_output_marker::SrLinearWhite(fg_output_marker::SrLinearWhite(pre_exposure) * linear_white_scale);
  }

  bool Admit(const NVSDK_NGX_Handle* handle, uint64_t generation, uint64_t current_token, uint64_t current_sequence) {
    if (current_token == 0 || current_sequence == 0 || generation == 0) return false;
    if (current_token != token || configuration != configuration_generation.load()) {
      window.Stop("source_or_configuration_changed");
      return false;
    }
    if (!window.Admit({.source = reinterpret_cast<uintptr_t>(handle), .source_generation = generation},
                      true, SteadyNowNs())) return false;
    sequence = current_sequence;
    nr_motion = nr_depth = 0;
    return true;
  }

  // Present uses a synthetic feature. Its selected current guide capture
  // identifies the source SR. Only DX12 also has an ordinary owner attempt.
  bool AdmitPresent(const PresentTarget& target) {
    if (!at_present || target.marker_source == nullptr || !target.temporal_native_current
        || !target.temporal_fg_consumer || target.guide_serial == 0
        || target.domain != present_restore_scope::Domain::FINAL_PRESENT
        || (target.d3d11_bridge ? api != sr::Api::DX11 : api != sr::Api::DX12 || !target.ordinary_attempt)
        || target.temporal_source_generation == 0 || target.temporal_source_sequence == 0
        || target.marker_application_color == 0 || target.marker_output == 0) return false;
    const auto created = create_contracts.find(target.marker_source);
    if (created == create_contracts.end() || created->second.source_generation != target.diagnostic_source_generation
        || !Admit(target.marker_source, created->second.source_generation, created->second.sr_binding.token,
                  target.marker_sequence)) return false;
    output = target.marker_output;
    sr_motion = target.marker_motion;
    sr_depth = target.marker_depth;
    application_color = target.marker_application_color;
    capture = target.guide_serial;
    epoch = target.temporal_source_generation;
    temporal_sequence = target.temporal_source_sequence;
    return true;
  }

  // Called with the immediate-context section and runtime_mutex still held
  // after a successful game Evaluate. No D3D11 resource survives the call.
  void Observe11(ID3D11DeviceContext* context, const NVSDK_NGX_Handle* handle,
                 const NVSDK_NGX_Parameter* parameters, const FeatureState& feature) {
    if (!window.enabled || at_present || api != sr::Api::DX11 || feature.sr_binding.api != api
        || !Admit(handle, feature.source_generation, feature.sr_binding.token, feature.sr_sequence)) return;
    using Microsoft::WRL::ComPtr;
    auto* const target = bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Output);
    ComPtr<ID3D11Texture2D> texture;
    if (target == nullptr || FAILED(target->QueryInterface(IID_PPV_ARGS(&texture)))) {
      window.Stop("unsupported_surface");
      return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    width = desc.Width;
    height = desc.Height;
    format = ConcreteResourceFormat(desc.Format);
    encoding = FrameHdrMode(format, feature.create_flags);
    output = application_color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(target));
    sr_motion = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
        bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_MotionVectors)));
    sr_depth = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
        bridge::GetD3D11Resource(parameters, NVSDK_NGX_Parameter_Depth)));
    if (width != feature.sr_binding.output_width || height != feature.sr_binding.output_height
        || GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X) != 0
        || GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y) != 0) {
      window.Stop("unsupported_output_rect");
      return;
    }
    if (after_nr) return;
    const auto region = Region();
    if (!region.Fits(width, height)) {
      window.Stop("marker_out_of_bounds");
      return;
    }
    ComPtr<ID3D11Device> owner;
    texture->GetDevice(&owner);
    if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || desc.Usage != D3D11_USAGE_DEFAULT
        || !fg_output_marker::SupportedSurface(format, encoding, fg_output_marker::Surface::SR)
        || renodx::utils::directx::NativeIdentity(owner.Get()) != feature.source_device11_identity.Get()) {
      window.Stop("unsupported_surface");
      return;
    }

    // Reuse the full-screen blit at ROI size with RGB writes only. This
    // avoids binding a borrowed game UAV, and preserves arbitrary alpha.
    renodx::utils::directx::NativeFromReShadeProxy(&context);
    ComPtr<ID3D11DeviceContext1> immediate;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
    const D3D11_TEXTURE2D_DESC scratch_desc{.Width = region.width, .Height = region.height,
        .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = {1, 0},
        .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET};
    host_gui_dx11::Objects draw;
    ComPtr<ID3D11Texture2D> scratch;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || renodx::utils::directx::NativeIdentity(device.Get()) != feature.source_device11_identity.Get()
        || FAILED(context->QueryInterface(IID_PPV_ARGS(&immediate)))
        || FAILED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))) || !options.ClearView
        || !draw.Initialize(device.Get(), scratch_desc, {__fg_host_gui_vertex.data(), __fg_host_gui_vertex.size()},
                            {__fg_host_gui_pixel.data(), __fg_host_gui_pixel.size()})
        || FAILED(device->CreateTexture2D(&scratch_desc, nullptr, &scratch))
        || FAILED(device->CreateRenderTargetView(scratch.Get(), nullptr, &rtv))) {
      window.Stop("marker_setup_failed");
      return;
    }
    D3D11_BLEND_DESC rgb{};
    draw.blend->GetDesc(&rgb);
    rgb.RenderTarget[0].BlendEnable = FALSE;
    rgb.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN
        | D3D11_COLOR_WRITE_ENABLE_BLUE;
    if (FAILED(device->CreateBlendState(&rgb, draw.blend.ReleaseAndGetAddressOf()))) {
      window.Stop("marker_setup_failed");
      return;
    }
    const float pre_exposure = GetFloat(parameters, NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.f);
    const float white = encoding == 1 ? LinearWhite(pre_exposure)
                                     : (encoding == 2 ? .6287278400f : 4.f);
    const float black = encoding == 1 ? 0.f : (encoding == 2 ? .2996990924f : .125f);
    const float high[]{white, white, white, 1.f};
    const float low[]{black, black, black, 1.f};
    std::array<D3D11_RECT, 32> cells{};
    UINT count = 0;
    constexpr auto bits = fg_output_marker::kPatternBits | (1u << 31);
    constexpr LONG side = fg_output_marker::kCellSize;
    for (unsigned i = 0; i < cells.size(); ++i) {
      if ((bits & (1u << i)) == 0) continue;
      const LONG x = static_cast<LONG>(i % 8) * side, y = static_cast<LONG>(i / 8) * side;
      cells[count++] = {x, y, x + side, y + side};
    }
    const D3D11_BOX roi{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(region.width), static_cast<float>(region.height), 0, 1};
    const InjectedCommandScope injected;
    ComPtr<ID3DDeviceContextState> saved;
    immediate->SwapDeviceContextState(draw.context_state.Get(), &saved);
    immediate->SetPredication(nullptr, FALSE);
    immediate->CopySubresourceRegion(scratch.Get(), 0, 0, 0, 0, texture.Get(), 0, &roi);
    immediate->ClearRenderTargetView(draw.target.Get(), low);
    immediate->ClearView(draw.target.Get(), high, cells.data(), count);
    immediate->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    immediate->RSSetViewports(1, &viewport);
    immediate->RSSetState(draw.raster.Get());
    immediate->OMSetBlendState(draw.blend.Get(), nullptr, ~0u);
    immediate->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    immediate->VSSetShader(draw.vertex.Get(), nullptr, 0);
    immediate->PSSetShader(draw.pixel.Get(), nullptr, 0);
    immediate->PSSetShaderResources(0, 1, draw.view.GetAddressOf());
    immediate->Draw(3, 0);
    immediate->OMSetRenderTargets(0, nullptr, nullptr);
    immediate->CopySubresourceRegion(texture.Get(), 0, region.x, region.y, 0, scratch.Get(), 0, nullptr);
    immediate->SwapDeviceContextState(saved.Get(), nullptr);
    window.Recorded(false, sequence, SteadyNowNs());
  }

  void Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, FinalResources* workset,
              ID3D12Resource* surface, ID3D12Resource* game_output, float pre_exposure = 1.f) {
    const auto region = Region();
    // The effective dimensions can change between the command and the actual copy.
    if (!region.Fits(width, height)) {
      window.Stop("marker_out_of_bounds");
      return;
    }
    format = surface->GetDesc().Format;
    encoding = workset->hdr_mode;
    if (!fg_output_marker::SupportedSurface(format, encoding, fg_output_marker::Surface::SR)) {
      window.Stop("unsupported_surface");
      return;
    }
    auto& state = workset->sr_output_markers[after_nr ? 1 : 0];
    if (state == nullptr) {
      try {
        state = std::make_shared<fg_output_marker::State>();
      } catch (...) {
        window.Stop("marker_allocation_failed");
        return;
      }
    }
    const D3D12_BOX roi{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};
    // Never retain a borrowed game texture in the marker's descriptor heap.
    // Before NR, preserve the game's alpha in scratch and stamp the ROI back
    // into the actual SR output. The ordinary copy-in then reads it afresh.
    if (!after_nr) {
      CopyMip0(list, surface, game_output, &roi, region.x, region.y);
    }
    const auto before = (after_nr ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_COPY_DEST);
    Transition(list, surface, before, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const auto result = fg_output_marker::Record(device, list, state.get(), surface,
        width, height, workset->hdr_mode, after_nr,
        (after_nr ? ~fg_output_marker::kPatternBits : fg_output_marker::kPatternBits), &region,
        fg_output_marker::Surface::SR, encoding == 1 ? LinearWhite(pre_exposure) : pre_exposure);
    Transition(list, surface, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (result != fg_output_marker::Result::RECORDED) {
      window.Stop(result == fg_output_marker::Result::NOT_SUPPORTED ? "unsupported_surface" : "marker_recording_failed");
    } else {
      if (!after_nr) {
        Transition(list, game_output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST, 0u);
        CopyMip0(list, game_output, surface, &roi, region.x, region.y);
        Transition(list, game_output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE, 0u);
      }
      window.Recorded(false, sequence, SteadyNowNs());
    }
    if (!after_nr) {
      Transition(list, surface, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    }
  }
};

inline SrOutputMarker sr_output_marker;
