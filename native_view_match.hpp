/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included by present_path.hpp. All changes to a window and its capture
// slots are serialized by runtime_mutex. The readbacks never own game images.
namespace native_view {

using Grid = std::array<float, 64>;

// Compare the spatial ordering of tones. Exposure and display transfer can
// differ between SR and the backbuffer. Large smooth gradients and borders
// alone do not suffice: neighboring tiles also have to describe the scene.
struct Agreement {
  unsigned global = 0, local = 0;

  bool Matches() const { return global >= 80 && local >= 70; }
};

inline Agreement Compare(const Grid& sr, const Grid& application) {
  const auto contrast = [](Grid values) {
    if (!std::ranges::all_of(values, [](float x) { return std::isfinite(x); })) return 0.f;
    std::ranges::sort(values);
    return values[55] - values[8];
  };
  const auto a = contrast(sr);
  const auto b = contrast(application);
  if (!(a > 0.f && b > 1.f / 255.f)) return {};
  // A shared sky/ground gradient can dominate one axis even for entirely
  // different scenes. Require rising and falling details on both axes.
  struct Edges {
    unsigned tested = 0, rising = 0, falling = 0;
    void Count(float x, bool same) {
      ++tested;
      if (same && x > 0.f) ++rising;
      if (same && x < 0.f) ++falling;
    }
    unsigned Score() const {
      return tested >= 8 && rising >= 2 && falling >= 2 ? (rising + falling) * 100 / tested : 0;
    }
  } horizontal, vertical;
  unsigned tested = 0, matched = 0;
  for (size_t i = 0; i < sr.size(); ++i) {
    for (size_t j = i + 1; j < sr.size(); ++j) {
      const auto x = sr[j] - sr[i];
      const auto y = application[j] - application[i];
      if (std::abs(x) < a * 0.1f || std::abs(y) < b * 0.1f) continue;
      const bool same = (x < 0.f) == (y < 0.f);
      ++tested;
      matched += same;
      if (j == i + 8) vertical.Count(x, same);
      if (j == i + 1 && j / 8 == i / 8) horizontal.Count(x, same);
    }
  }
  return {tested >= 400 ? matched * 100 / tested : 0, std::min(vertical.Score(), horizontal.Score())};
}

inline UINT PixelSize(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return 8;
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM: return 4;
    default: return 0;
  }
}

inline float Luminance(const uint8_t* pixel, DXGI_FORMAT format) {
  using DirectX::PackedVector::XMConvertHalfToFloat;
  float rgb[3]{};
  if (format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
    std::memcpy(rgb, pixel, sizeof(rgb));
  } else if (PixelSize(format) == 8) {
    uint16_t half[3];
    std::memcpy(half, pixel, sizeof(half));
    for (size_t i = 0; i < 3; ++i) rgb[i] = XMConvertHalfToFloat(half[i]);
  } else if (format == DXGI_FORMAT_R11G11B10_FLOAT || format == DXGI_FORMAT_R10G10B10A2_UNORM) {
    uint32_t packed;
    std::memcpy(&packed, pixel, sizeof(packed));
    if (format == DXGI_FORMAT_R11G11B10_FLOAT) {
      // Five exponent bits, no sign. Align the mantissa to binary16.
      rgb[0] = XMConvertHalfToFloat(static_cast<uint16_t>((packed & 2047) << 4));
      rgb[1] = XMConvertHalfToFloat(static_cast<uint16_t>(((packed >> 11) & 2047) << 4));
      rgb[2] = XMConvertHalfToFloat(static_cast<uint16_t>((packed >> 22) << 5));
    } else {
      for (size_t i = 0; i < 3; ++i) rgb[i] = static_cast<float>((packed >> (10 * i)) & 1023);
    }
  } else {
    const bool bgra = format == DXGI_FORMAT_B8G8R8A8_UNORM;
    rgb[0] = pixel[bgra ? 2 : 0];
    rgb[1] = pixel[1];
    rgb[2] = pixel[bgra ? 0 : 2];
  }
  return std::sqrt(std::max(rgb[0] * 0.2126f + rgb[1] * 0.7152f + rgb[2] * 0.0722f, 0.f));
}

// The game owns the descriptor tables. Sparse copies leave all bindings
// untouched. Match the 4 taps of each tile in temporal_guides mode 10.
struct Rows {
  static constexpr UINT kSide = 16;
  ID3D12Resource* buffer = nullptr;
  const void* device = nullptr;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  UINT pitch = 0, width = 0;
  uint64_t serial = 0;

  bool Record(ID3D12GraphicsCommandList* list, ID3D12Resource* output, const D3D12_RESOURCE_DESC& desc,
              const void* identity, uint64_t capture) {
    serial = 0;
    const auto bytes = PixelSize(desc.Format);
    if (!bytes || !desc.Width || !desc.Height || !identity) return false;
    const InjectedCommandScope injected;
    format = desc.Format;
    width = static_cast<UINT>(desc.Width);
    constexpr auto align = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    const UINT stride = (width * bytes + align - 1) & ~(align - 1);
    if (buffer && (device != identity || pitch < stride)) RetirePresentResource(&buffer);
    if (!buffer) {
      Microsoft::WRL::ComPtr<ID3D12Device> owner;
      if (FAILED(list->GetDevice(IID_PPV_ARGS(&owner)))) return false;
      auto* native = owner.Get();
      renodx::utils::directx::NativeFromReShadeProxy(&native);
      if (renodx::utils::directx::NativeIdentity(native) != identity) return false;
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC size{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = stride * kSide,
          .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      if (FAILED(native->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &size,
              D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer)))) return false;
      device = identity;
      pitch = stride;
    }
    submission::TrackUse(list, buffer, submission::UseKind::kIndependentCpuObservation);
    const D3D12_TEXTURE_COPY_LOCATION from{.pResource = output, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = buffer, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = {.Footprint = {format, width, kSide, 1, pitch}}};
    // This callback is inside the successful NGX evaluation, before the
    // provider restores any FFX/XeSS-specific return state.
    Transition(list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE, 0);
    for (UINT row = 0; row < kSide; ++row) {
      const UINT y = (2 * row + 1) * desc.Height / (2 * kSide);
      const D3D12_BOX box{0, y, 0, width, y + 1, 1};
      list->CopyTextureRegion(&to, 0, row, 0, &from, &box);
    }
    Transition(list, output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, 0);
    serial = capture;
    return true;
  }

  bool Read(Grid& result) const {
    const D3D12_RANGE range{0, pitch * kSide}, unchanged{0, 0};
    void* base = nullptr;
    if (!buffer || FAILED(buffer->Map(0, &range, &base))) return false;
    result = {};
    const UINT bytes = PixelSize(format);
    for (UINT row = 0; row < kSide; ++row) {
      const auto* line = static_cast<const uint8_t*>(base) + row * pitch;
      for (UINT col = 0; col < kSide; ++col) {
        const UINT x = (2 * col + 1) * width / (2 * kSide);
        result[(row / 2) * 8 + col / 2] += Luminance(line + x * bytes, format) * 0.25f;
      }
    }
    buffer->Unmap(0, &unchanged);
    return true;
  }
};

struct Route {
  output_framerate::OutputIdentity output;
  uintptr_t frontend = 0, handle = 0;
  uint64_t buffers = 0, epoch = 0, configuration = 0, generation = 0;
  ID3D12CommandQueue* producer = nullptr;
  DXGI_FORMAT sr_format = DXGI_FORMAT_UNKNOWN, display_format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE encoding{};
  uint32_t width = 0, height = 0;

  bool operator==(const Route&) const = default;
};

struct Observation {
  output_framerate::SourceIdentity source;
  uint64_t capture = 0, sequence = 0, sr_sequence = 0, attempt = 0;
  uintptr_t buffer = 0;
};

struct History {
  static constexpr uint64_t kMaxAge = 12;
  Route route;
  Observation current;
  std::array<Observation, 4> matches{};
  std::array<output_framerate::SourceIdentity, 4> established_sources{};
  Agreement agreement;
  uint64_t compared = 0;

  bool Continues(const Route& next, const Observation& frame) const {
    return route == next && current.capture && current.capture != frame.capture
        && frame.sequence == current.sequence + 1 && frame.sr_sequence == current.sr_sequence + 1
        && frame.attempt == current.attempt + 1;
  }
  void Complete(const Observation& frame, Agreement result) {
    agreement = result;
    compared = frame.capture;
    if (!result.Matches()) {
      matches = {};
      return;
    }
    if (frame.sequence <= matches.front().sequence) return;
    std::move_backward(matches.begin(), matches.end() - 1, matches.end());
    matches.front() = frame;
    if (!matches[1].capture || frame.sequence - matches[1].sequence > kMaxAge) return;
    // Scene pixels establish the association for each SR target. Once
    // established, the same-queue scene path can maintain it from the
    // continuous route and the current frame's game resource access.
    for (const auto& match : matches) {
      if (!match.capture || !match.source.resource_generation || frame.sequence - match.sequence > kMaxAge
          || std::ranges::find(established_sources, match.source) != established_sources.end()) continue;
      const auto slot = std::ranges::find(established_sources, output_framerate::SourceIdentity{});
      if (slot != established_sources.end()) {
        *slot = match.source;
      }
    }
  }
  bool Verified() const {
    // A ping-pong or rotating SR target must earn its own correspondence.
    // Never carry one successful slot across a switch to an unrelated view.
    if (!matches[1].capture || current.sequence - matches[1].sequence > kMaxAge) return false;
    return std::ranges::any_of(matches, [&](const Observation& match) {
      return match.capture && match.source == current.source && current.sequence - match.sequence <= kMaxAge;
    });
  }
};

struct Window {
  History history;
  struct Pending {
    Observation frame;
    const Rows* rows = nullptr;  // Fixed capture slot. Compare its serial again before CPU access.
    std::shared_ptr<submission::RecordingStatus> recording;
    const void* marker = nullptr;
  } pending;
  temporal_backend::client::Delivery display;
  const char* reason = "view_unobserved";

  void Reset() {
    history = {};
    pending = {};
    display.guides = {};
    reason = "view_unobserved";
  }
  bool Ready() const {
    return pending.recording && pending.recording->closed.load() && display.fence && display.value
        && display.fence->GetCompletedValue() >= display.value;
  }
  bool Matches(uint64_t capture, const output_framerate::SourceIdentity& sr,
               const temporal_backend::StandaloneSourceFrame& source, bool carry_same_queue_scene = false) const {
    const auto& frame = history.current;
    const bool established = carry_same_queue_scene && sr.resource_generation
        && std::ranges::find(history.established_sources, sr) != history.established_sources.end();
    return capture && capture == frame.capture && sr == frame.source && (history.Verified() || established)
        && source.Matches(history.route.frontend, frame.buffer, history.route.buffers, frame.attempt,
                          history.route.epoch, frame.sequence);
  }
  void Poll() {
    if (!pending.rows) return;
    auto* back = display.guides.body_readback;
    const auto& frame = pending.frame;
    const auto& body = display.guides.media_body;
    if (pending.rows->serial != frame.capture || !back || !display.fence || !display.value
        || display.fence->GetCompletedValue() == UINT64_MAX || body.sample != frame.capture || body.resource != frame.buffer
        || history.current.sequence - frame.sequence > History::kMaxAge) {
      Reset();
      reason = "view_expired";
      return;
    }
    if (!Ready()) return;
    // Closing the recording generation (Reset/destroy) makes the readback
    // immutable. A replay or an unhealthy forward invalidates the pair.
    std::vector<std::pair<FenceRef, uint64_t>> tickets;
    const auto proof = submission::UseSubmissionTokens(pending.marker, &tickets, pending.recording.get(), true);
    const auto completed = tickets.size() == 1 && !tickets[0].first.empty()
        ? tickets[0].first->GetCompletedValue() : UINT64_MAX;
    if (proof == submission::UseSubmission::kTokens && completed != UINT64_MAX && tickets[0].second) {
      if (completed < tickets[0].second) return;
    } else if (proof != submission::UseSubmission::kRetiredOnce) {
      Reset();
      reason = "view_unproven_submission";
      return;
    }
    Grid sr{}, app{};
    const D3D12_RANGE range{0, sizeof(app)}, unchanged{0, 0};
    void* data = nullptr;
    if (!pending.rows->Read(sr) || FAILED(back->Map(0, &range, &data))) {
      Reset();
      reason = "view_unreadable";
      return;
    }
    std::memcpy(app.data(), data, sizeof(app));
    back->Unmap(0, &unchanged);
    history.Complete(frame, Compare(sr, app));
    pending = {};
    display.guides = {};
    reason = history.agreement.Matches() ? "view_warming" : "view_mismatch";
  }
  bool WantsRows(const output_framerate::SourceIdentity& source) const {
    if (!history.current.capture || (pending.rows && !Ready())) return false;
    const auto& last = pending.rows ? pending.frame : history.matches.front();
    if (!last.capture) return true;
    if (source == last.source && history.current.source != source) return false;
    // A fixed stride of three samples just one buffer on a triple-buffered
    // swapchain. Break that cycle without aligning with a ping-pong SR pair.
    const auto& recent = history.matches;
    const auto stride = recent[0].buffer && recent[0].buffer == recent[1].buffer ? 5u : 3u;
    return !history.Verified() || history.current.sequence + 1 >= last.sequence + stride;
  }
};

}  // namespace native_view
