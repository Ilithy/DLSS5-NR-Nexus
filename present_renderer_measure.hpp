/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included in dlss5::internal next to the native SDK service. The service
// owns this state under runtime_mutex and retires it with its recordings.
namespace native_renderer {

struct Measurement {
  Graph graph;
  native_hdr_pair::Profile profile;
  ID3D12Resource* rows = nullptr;
  std::shared_ptr<submission::RecordingStatus> recording;
  static constexpr UINT ROWS = 8;

  void Reset() {
    RetirePresentResource(&rows);
    recording.reset();
    graph = {};
    profile = {};
  }

  // One narrow strip from each band, with identical coordinates on all
  // four images. The scratch buffer is mapped only after GPU completion.
  [[nodiscard]] UINT Pitch() const {
    constexpr auto alignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    return (graph.width * 4 + alignment - 1) / alignment * alignment;
  }

  [[nodiscard]] UINT Bytes() const { return Pitch() * ROWS * 5; }

  void Begin(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* h, ID3D12Resource* b,
             const Snapshot& snapshot) {
    if (graph.height < ROWS || graph.width == 0) return;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = Bytes(), .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, IID_PPV_ARGS(&rows)))) return;
    const InjectedCommandScope scope;
    recording = submission::ObserveRecording(list);
    submission::TrackUse(list, rows);
    UINT offset = 0;
    for (auto* texture : {h, b, snapshot.ui.Get(), snapshot.scene.Get()}) {
      submission::TrackUse(list, texture);
      const UINT pitch = texture == snapshot.scene.Get() ? Pitch() * 2 : Pitch();
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
      D3D12_TEXTURE_COPY_LOCATION target{.pResource = rows, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Offset = offset, .Footprint = {texture->GetDesc().Format, graph.width, ROWS, 1, pitch}}};
      Transition(list, texture, kSnapshotState, D3D12_RESOURCE_STATE_COPY_SOURCE);
      for (UINT row = 0; row < ROWS; ++row) {
        const UINT y = (2 * row + 1) * graph.height / (2 * ROWS);
        const D3D12_BOX box{0, y, 0, graph.width, y + 1, 1};
        list->CopyTextureRegion(&target, 0, row, 0, &source, &box);
      }
      Transition(list, texture, D3D12_RESOURCE_STATE_COPY_SOURCE, kSnapshotState);
      offset += pitch * ROWS;
    }
  }

  [[nodiscard]] native_hdr_pair::Profile Measure() const {
    std::vector<native_hdr_pair::ColorSample> samples;
    samples.reserve(ROWS * ((graph.width + 7) / 8));
    const D3D12_RANGE read{0, Bytes()};
    void* data = nullptr;
    if (FAILED(rows->Map(0, &read, &data))) return {};
    const auto* base = static_cast<const uint32_t*>(data);
    const size_t stride = Pitch() / 4;
    const size_t plane = stride * ROWS;
    const auto rgb = [](uint32_t code) -> std::array<uint32_t, 3> {
      return {code & 1023, (code >> 10) & 1023, (code >> 20) & 1023};
    };
    for (UINT row = 0; row < ROWS; ++row) {
      for (UINT x = 0; x < graph.width; x += 8) {
        const auto index = row * stride + x;
        const auto color = base[index + 2 * plane];
        const auto channel = [color](uint32_t shift) { return ((color >> shift) & 255) / 255.f; };
        const bool bgra = graph.layer == DXGI_FORMAT_B8G8R8A8_UNORM;
        std::array<uint16_t, 4> scene;
        std::memcpy(scene.data(), base + 3 * plane + 2 * index, sizeof(scene));
        using DirectX::PackedVector::XMConvertHalfToFloat;
        samples.push_back({.scene = {XMConvertHalfToFloat(scene[0]), XMConvertHalfToFloat(scene[1]), XMConvertHalfToFloat(scene[2])},
                           .ui = {channel(bgra ? 16 : 0), channel(8), channel(bgra ? 0 : 16), channel(24)},
                           .hudless = rgb(base[index]),
                           .backbuffer = rgb(base[index + plane])});
      }
    }
    const D3D12_RANGE no_write{0, 0};
    rows->Unmap(0, &no_write);
    return native_hdr_pair::Calibrate(samples);
  }

  bool Qualify(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* h, ID3D12Resource* b,
               Snapshot* snapshot) {
    if (graph != snapshot->graph) {
      Reset();
      graph = snapshot->graph;
    }
    if (rows) {
      std::vector<std::pair<FenceRef, uint64_t>> tokens;
      const auto proof = submission::UseSubmissionTokens(rows, &tokens, recording.get(), true);
      const bool issued = proof == submission::UseSubmission::kTokens && tokens.size() == 1;
      const auto completed = issued ? tokens.front().first.fence->GetCompletedValue() : 0;
      if (proof == submission::UseSubmission::kRetiredOnce
          || (issued && completed != UINT64_MAX && completed >= tokens.front().second)) {
        profile = Measure();
      } else if (!submission::ResourceReleasable(rows)) {
        return false;
      }
      RetirePresentResource(&rows);
      recording.reset();
    }
    if (profile.gamma <= 0.f) {
      Begin(device, list, h, b, *snapshot);
      return false;
    }
    snapshot->profile = profile;
    return true;
  }
};

}  // namespace native_renderer
