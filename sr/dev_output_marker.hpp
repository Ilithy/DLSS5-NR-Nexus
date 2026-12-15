/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Composed inside dlss5::internal, after the D3D12 copy and marker contracts.
// Like the FG marker, this window is serialized by runtime_mutex.
struct SrOutputMarker {
  FgOutputMarkerWindow window;
  bool after_nr = false;
  sr::Source source = sr::Source::NATIVE;
  uint64_t token = 0;
  uint64_t configuration = 0;
  uint64_t sequence = 0;
  uintptr_t output = 0;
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

  void Arm(const sr::Binding& binding, bool nr, int64_t now,
           std::optional<fg_output_marker::Region> origin = std::nullopt) {
    const auto generation = window.request_generation;
    *this = {.after_nr = nr, .source = binding.source, .token = binding.token,
             .configuration = configuration_generation.load(),
             .width = binding.output_width, .height = binding.output_height, .requested_region = origin};
    window.request_generation = generation;
    window.Arm(now);
  }

  fg_output_marker::Region Region() const {
    return requested_region.value_or(fg_output_marker::RegionFor(width, height));
  }

  void Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, FinalResources* workset,
              ID3D12Resource* surface, ID3D12Resource* game_output) {
    const auto region = Region();
    // The effective dimensions can change between the command and the actual copy.
    if (!region.Fits(width, height)) {
      window.Stop("marker_out_of_bounds");
      return;
    }
    if (workset->hdr_mode != 1 && workset->hdr_mode != 2) {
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
        (after_nr ? ~fg_output_marker::kPatternBits : fg_output_marker::kPatternBits), &region);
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
