/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <windows.h>
#include <d3d12.h>
#include <TraceLoggingProvider.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::xefg_stage_timing {

inline constexpr uint32_t OUTPUT_COPY_GROUP = 3;
inline constexpr uint32_t VFG_OUTPUT_COPY_GROUP = 4;

inline TraceLoggingHProvider Provider() noexcept {
  TRACELOGGING_DEFINE_PROVIDER_STORAGE(
      provider, "NRNexusXeFGGpu",
      (0xc00e8f13, 0xa380, 0x4f1c, 0xb7, 0x63, 0x76, 0x5f, 0x85, 0x2b, 0x4e, 0x1f));
  struct Registration {
    Registration() noexcept { TraceLoggingRegister(&provider); }
    ~Registration() { TraceLoggingUnregister(&provider); }
  };
  static const Registration registration;
  return &provider;
}

inline bool Enabled() noexcept {
  return TraceLoggingProviderEnabled(Provider(), 5, 0);
}

// Only this explicit second provider opts into per-frame readback. Keep the
// records on the normal timing provider so the same reader can join both.
inline bool FixedGuideSamplesEnabled() noexcept {
  TRACELOGGING_DEFINE_PROVIDER_STORAGE(
      provider, "NRNexusXeFGGuideSampleControl",
      (0x01a278d6, 0x0a16, 0x7368, 0xac, 0x90, 0x39, 0x5e, 0x0c, 0x45, 0x01, 0x05));
  struct Registration {
    Registration() noexcept { TraceLoggingRegister(&provider); }
    ~Registration() { TraceLoggingUnregister(&provider); }
  };
  static const Registration registration;
  return TraceLoggingProviderEnabled(&provider, 5, 0);
}

// Sampling SDK calls serializes Sleep and SetOptions. Keep it off in GPU timing captures.
inline bool GameReflexObservationEnabled() noexcept {
  TRACELOGGING_DEFINE_PROVIDER_STORAGE(
      provider, "NRNexusGameReflexObservationControl",
      (0x170ec09d, 0xde31, 0x4f42, 0x85, 0xf1, 0x8b, 0x85, 0x79, 0x38, 0x17, 0x06));
  struct Registration {
    Registration() noexcept { TraceLoggingRegister(&provider); }
    ~Registration() { TraceLoggingUnregister(&provider); }
  };
  static const Registration registration;
  return TraceLoggingProviderEnabled(&provider, 5, 0);
}

inline void CurrentDepthGraphSelected(ID3D12CommandQueue* queue, bool packed_attention) noexcept {
  if (!Enabled()) return;
  TraceLoggingWrite(
      Provider(), "CurrentDepthGraphSelected", TraceLoggingLevel(5),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "Queue"),
      TraceLoggingBool(packed_attention, "PackedAttention"));
}

inline uint64_t Qpc() noexcept {
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  return static_cast<uint64_t>(now.QuadPart);
}

struct ThreadPoint {
  uint64_t qpc = 0;
  uint64_t cycles = 0;
};

inline ThreadPoint ReadThreadPoint() noexcept {
  const auto qpc = Qpc();
  ULONG64 cycles = 0;
  // Keep the raw scheduling counter. CPU cycles do not share QPC units.
  if (!QueryThreadCycleTime(GetCurrentThread(), &cycles)) {
    cycles = 0;
  }
  return {.qpc = qpc, .cycles = cycles};
}

struct Identity {
  uint32_t group = 0;
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  uint64_t reference_sequence = 0;
  uint64_t color_version = 0;
  uint64_t guide_fence = 0;
  uint64_t guide_fence_value = 0;
  uint64_t slot_wait_begin_cpu_qpc = 0;
  uint64_t slot_wait_end_cpu_qpc = 0;
  uint64_t xell_sleep_count = 0;
  uint32_t present_id = 0;
  uint32_t xell_mode_valid = 0;
  uint32_t xell_min_us = 0;
};

class Sample {
 public:
  Sample() = default;
  Sample(const Sample&) = delete;
  Sample& operator=(const Sample&) = delete;
  Sample(Sample&&) noexcept = default;
  Sample& operator=(Sample&&) noexcept = default;

  void Start(ID3D12Device* device, ID3D12CommandQueue* queue, Identity identity, uint32_t count) noexcept {
    active_ = false;
    const bool enabled = Enabled();
    if (fence_ != nullptr) {
      const auto completed = fence_->GetCompletedValue();
      if (completed < fence_value_) return;
      if (completed != UINT64_MAX && enabled && emit_pending_) {
        const D3D12_RANGE read_range{0, count_ * sizeof(uint64_t)};
        void* data = nullptr;
        if (SUCCEEDED(readback_->Map(0, &read_range, &data))) {
          std::array<uint64_t, 4> gpu{};
          std::memcpy(gpu.data(), data, read_range.End);
          const D3D12_RANGE no_writes{0, 0};
          readback_->Unmap(0, &no_writes);
          TraceLoggingWrite(
              Provider(), "FrameGpuStages", TraceLoggingLevel(5),
              TraceLoggingUInt64(identity_.epoch, "Epoch"),
              TraceLoggingUInt64(identity_.sequence, "Sequence"),
              TraceLoggingUInt64(identity_.reference_sequence, "ReferenceSequence"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue_.Get()), "Queue"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(fence_.Get()), "Fence"),
              TraceLoggingUInt64(fence_value_, "FenceValue"),
              TraceLoggingUInt64(frequency_, "Frequency"),
              TraceLoggingUInt64(cpu_calibration_, "CpuCalibration"),
              TraceLoggingUInt64(gpu_calibration_, "GpuCalibration"),
              TraceLoggingUInt64(submit_cpu_qpc_, "SubmitCpuQpc"),
              TraceLoggingUInt64(return_cpu_qpc_, "ReturnCpuQpc"),
              TraceLoggingUInt64(gpu[0], "Gpu0"),
              TraceLoggingUInt64(gpu[1], "Gpu1"),
              TraceLoggingUInt64(gpu[2], "Gpu2"),
              TraceLoggingUInt64(gpu[3], "Gpu3"),
              TraceLoggingUInt64(identity_.color_version, "ColorVersion"),
              TraceLoggingUInt64(identity_.guide_fence, "GuideFence"),
              TraceLoggingUInt64(identity_.guide_fence_value, "GuideFenceValue"),
              TraceLoggingUInt64(identity_.slot_wait_begin_cpu_qpc, "SlotWaitBeginCpuQpc"),
              TraceLoggingUInt64(identity_.slot_wait_end_cpu_qpc, "SlotWaitEndCpuQpc"),
              TraceLoggingUInt64(identity_.xell_sleep_count, "XeLLSleepCount"),
              TraceLoggingUInt32(identity_.group, "StageGroup"),
              TraceLoggingUInt32(identity_.present_id, "PresentId"),
              TraceLoggingUInt32(identity_.xell_mode_valid, "XeLLModeValid"),
              TraceLoggingUInt32(identity_.xell_min_us, "XeLLMinUs"));
        }
      }
      fence_.Reset();
      if (completed == UINT64_MAX) return;
    }

    if (queue_ != nullptr && (!enabled || queue_.Get() != queue)) {
      queue_.Reset();
      queries_.Reset();
      readback_.Reset();
      calibration_qpc_ = 0;
    }
    if (!enabled || device == nullptr || queue == nullptr || count < 3 || count > 4) return;

    static const uint64_t calibration_period = []() noexcept {
      LARGE_INTEGER frequency{};
      QueryPerformanceFrequency(&frequency);
      return static_cast<uint64_t>(frequency.QuadPart);
    }();
    const auto now = Qpc();
    if (queue_ == nullptr) {
      queue_ = queue;
    }
    if (calibration_qpc_ == 0 || now - calibration_qpc_ >= calibration_period) {
      calibration_qpc_ = now;
      if (FAILED(queue->GetTimestampFrequency(&frequency_))
          || FAILED(queue->GetClockCalibration(&gpu_calibration_, &cpu_calibration_))) {
        frequency_ = 0;
      }
    }
    if (frequency_ == 0) return;

    if (queries_ == nullptr || count_ != count) {
      Microsoft::WRL::ComPtr<ID3D12QueryHeap> queries;
      const D3D12_QUERY_HEAP_DESC query_desc{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = count};
      if (FAILED(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&queries)))) return;

      Microsoft::WRL::ComPtr<ID3D12Resource> readback;
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC readback_desc{
          .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
          .Width = count * sizeof(uint64_t),
          .Height = 1,
          .DepthOrArraySize = 1,
          .MipLevels = 1,
          .SampleDesc = {.Count = 1},
          .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
      };
      if (FAILED(device->CreateCommittedResource(
              &heap, D3D12_HEAP_FLAG_NONE, &readback_desc, D3D12_RESOURCE_STATE_COPY_DEST,
              nullptr, IID_PPV_ARGS(&readback)))) return;
      queries_.Swap(queries);
      readback_.Swap(readback);
      count_ = count;
    }

    identity_ = identity;
    marked_ = 0;
    resolved_ = false;
    submit_cpu_qpc_ = 0;
    return_cpu_qpc_ = 0;
    active_ = true;
  }

  bool Active() const noexcept { return active_; }

  void AbandonInFlight() noexcept {
    if (!active_ && (fence_ == nullptr || fence_->GetCompletedValue() >= fence_value_)) return;
    // A submitted list without a proven retirement can still write both objects.
    queries_.Detach();
    readback_.Detach();
  }

  void Mark(ID3D12GraphicsCommandList* commands, uint32_t index) noexcept {
    if (!active_ || commands == nullptr || index >= count_) return;
    const uint32_t bit = 1u << index;
    if ((marked_ & bit) != 0) return;
    commands->EndQuery(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index);
    marked_ |= bit;
  }

  void Resolve(ID3D12GraphicsCommandList* commands) noexcept {
    if (!active_ || resolved_ || commands == nullptr) return;
    // The model's Gpu0 is recorded later on the guide list, which executes first.
    const uint32_t required = (count_ == 3 ? 0b110u : 0b1111u);
    if ((marked_ & required) != required) return;
    commands->ResolveQueryData(queries_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, count_, readback_.Get(), 0);
    resolved_ = true;
  }

  void RecordCpu(uint64_t before, uint64_t after) noexcept {
    if (!active_) return;
    submit_cpu_qpc_ = before;
    return_cpu_qpc_ = after;
  }

  void Submitted(ID3D12Fence* fence, uint64_t value, uint64_t epoch, uint64_t sequence) noexcept {
    if (!active_ || identity_.epoch != epoch || identity_.sequence != sequence) return;
    active_ = false;
    if (marked_ == 0 || fence == nullptr || value == 0) return;
    // Partial recordings also used the query heap and must retire on the slot fence.
    fence_ = fence;
    fence_value_ = value;
    emit_pending_ = resolved_ && (marked_ == (1u << count_) - 1u)
                    && submit_cpu_qpc_ != 0 && return_cpu_qpc_ >= submit_cpu_qpc_;
  }

 private:
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> queries_;
  Microsoft::WRL::ComPtr<ID3D12Resource> readback_;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
  Identity identity_;
  uint64_t fence_value_ = 0;
  uint64_t calibration_qpc_ = 0;
  uint64_t frequency_ = 0;
  uint64_t cpu_calibration_ = 0;
  uint64_t gpu_calibration_ = 0;
  uint64_t submit_cpu_qpc_ = 0;
  uint64_t return_cpu_qpc_ = 0;
  uint32_t count_ = 0;
  uint32_t marked_ = 0;
  bool active_ = false;
  bool resolved_ = false;
  bool emit_pending_ = false;
};

struct GuideSampleIdentity {
  uint64_t context = 0;
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  uint64_t reference_sequence = 0;
  uint64_t color_version = 0;
  uint64_t guide_fence = 0;
  uint64_t guide_fence_value = 0;
  uint32_t present_id = 0;
  uint32_t depth_policy = UINT32_MAX;
  bool fixed_view = false;
  uint64_t input_motion = 0;
  uint64_t input_depth = 0;
};

struct GuideSampleResource {
  ID3D12Resource* texture;
  D3D12_RESOURCE_STATES state;
};

class GuideSample {
 public:
  bool Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, const GuideSampleIdentity& identity,
              uint32_t left, uint32_t top, uint32_t width, uint32_t height,
              const std::array<GuideSampleResource, 3>& guides) noexcept {
    static const bool requested = [] {
      wchar_t value[2]{};
      return GetEnvironmentVariableW(L"NR_NEXUS_DEV_XEFG_GUIDE_SAMPLES", value, 2) == 1 && value[0] == L'1';
    }();
    if (identity.fixed_view) {
      if (left || top || width != 3840 || height != 2160 || !FixedGuideSamplesEnabled()
          || device == nullptr || FAILED(device->GetDeviceRemovedReason())) return false;
    } else if (!requested || identity.reference_sequence == 0 || identity.present_id % 32 != 0) {
      return false;
    }
    if (!Enabled() || width < SAMPLE_WIDTH || height < SAMPLE_HEIGHT || fence_value_ != 0) return false;
    for (size_t plane = 0; plane < guides.size(); ++plane) {
      if (guides[plane].texture == nullptr) return false;
      const auto desc = guides[plane].texture->GetDesc();
      if (desc.Format != FORMATS[plane] || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D
          || desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1
          || uint64_t{left} + width > desc.Width || uint64_t{top} + height > desc.Height) return false;
    }
    if (identity.fixed_view && !fixed_pixels_) {
      fixed_pixels_.reset(new (std::nothrow) FixedPixels);
      if (!fixed_pixels_) return false;
    }
    const auto stride = identity.fixed_view ? FIXED_STRIDE : PLANE_STRIDE;
    if (readback_ == nullptr || readback_->GetDesc().Width != stride * guides.size()) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
      const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
          .Width = stride * guides.size(), .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
          .SampleDesc = {.Count = 1}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
      if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                                nullptr, IID_PPV_ARGS(&readback_)))) return false;
    }
    const uint32_t band = (identity.present_id / 32) % 3;
    const uint32_t x = left + (width - SAMPLE_WIDTH) / 2;
    const uint32_t y = top + (height - SAMPLE_HEIGHT) * band / 2;
    region_ = identity.fixed_view ? FIXED_REGION : D3D12_BOX{x, y, 0, x + SAMPLE_WIDTH, y + SAMPLE_HEIGHT, 1};
    identity_ = identity;
    list_ = reinterpret_cast<uintptr_t>(list);
    for (size_t plane = 0; plane < guides.size(); ++plane) {
      const auto& guide = guides[plane];
      resources_[plane] = reinterpret_cast<uintptr_t>(guide.texture);
      states_[plane] = guide.state;
      D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {guide.texture, 0, guide.state, D3D12_RESOURCE_STATE_COPY_SOURCE}};
      if (guide.state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        list->ResourceBarrier(1, &barrier);
      }
      const D3D12_TEXTURE_COPY_LOCATION src{.pResource = guide.texture, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION dst{.pResource = readback_.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = {.Offset = stride * plane, .Footprint = {.Format = FORMATS[plane],
              .Width = region_.right - region_.left, .Height = region_.bottom - region_.top,
              .Depth = 1, .RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}}};
      list->CopyTextureRegion(&dst, 0, 0, 0, &src, &region_);
      if (guide.state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list->ResourceBarrier(1, &barrier);
      }
    }
    return true;
  }

  void Submitted(uint64_t completion_value) noexcept {
    fence_value_ = completion_value;
  }

  void Collect(ID3D12CommandQueue* queue, ID3D12Fence* fence) noexcept {
    if (fence_value_ == 0 || fence == nullptr) return;
    const auto completed = fence->GetCompletedValue();
    if (completed < fence_value_) return;
    const auto submitted = std::exchange(fence_value_, 0);
    if (completed == UINT64_MAX || !Enabled() || (identity_.fixed_view && !FixedGuideSamplesEnabled())) return;
    const auto stride = identity_.fixed_view ? FIXED_STRIDE : PLANE_STRIDE;
    const D3D12_RANGE range{0, stride * FORMATS.size()};
    void* data = nullptr;
    if (FAILED(readback_->Map(0, &range, &data)) || data == nullptr) return;
    // Row-major fp16 values: original motion XY, actual tagged motion XY, actual tagged depth.
    const uint32_t width = region_.right - region_.left;
    const uint32_t height = region_.bottom - region_.top;
    std::array<uint16_t, 5 * SAMPLE_WIDTH * SAMPLE_HEIGHT> pixels;
    auto* write = identity_.fixed_view ? fixed_pixels_->data() : pixels.data();
    for (size_t plane = 0; plane < FORMATS.size(); ++plane) {
      const size_t values_per_row = (plane == 2 ? width : 2 * width);
      for (size_t row = 0; row < height; ++row) {
        std::memcpy(write, static_cast<const std::byte*>(data) + plane * stride
                               + row * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, values_per_row * sizeof(*write));
        write += values_per_row;
      }
    }
    const D3D12_RANGE no_writes{0, 0};
    readback_->Unmap(0, &no_writes);
    if (identity_.fixed_view) {
      TraceLoggingWrite(Provider(), "StandaloneXeFGGuidePixels", TraceLoggingLevel(5),
          TraceLoggingUInt64(identity_.context, "Context"), TraceLoggingUInt32(identity_.present_id, "PresentId"),
          TraceLoggingUInt64(identity_.epoch, "Epoch"), TraceLoggingUInt64(identity_.sequence, "Sequence"),
          TraceLoggingUInt64(identity_.color_version, "ColorVersion"), TraceLoggingUInt64(list_, "TagList"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "Queue"),
          TraceLoggingUInt64(identity_.guide_fence, "GuideFence"), TraceLoggingUInt64(identity_.guide_fence_value, "GuideFenceValue"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(fence), "TagFence"),
          TraceLoggingUInt64(submitted, "TagFenceValue"), TraceLoggingUInt64(completed, "Completed"),
          TraceLoggingUInt64(identity_.input_motion, "InputMotion"), TraceLoggingUInt64(identity_.input_depth, "InputDepth"),
          TraceLoggingUInt64(resources_[0], "OriginalMotion"), TraceLoggingUInt64(resources_[1], "TaggedMotion"),
          TraceLoggingUInt64(resources_[2], "TaggedDepth"), TraceLoggingUInt32(region_.left, "Left"),
          TraceLoggingUInt32(region_.top, "Top"), TraceLoggingUInt32(width, "Width"), TraceLoggingUInt32(height, "Height"),
          TraceLoggingBinary(fixed_pixels_->data(), sizeof(FixedPixels), "Pixels"));
      return;
    }
    TraceLoggingWrite(Provider(), "OnlyNowGuidePixels", TraceLoggingLevel(5),
        TraceLoggingUInt64(identity_.context, "Context"), TraceLoggingUInt32(identity_.present_id, "PresentId"),
        TraceLoggingUInt32(identity_.depth_policy, "DepthPolicy"),
        TraceLoggingUInt64(identity_.epoch, "Epoch"), TraceLoggingUInt64(identity_.sequence, "Sequence"),
        TraceLoggingUInt64(identity_.reference_sequence, "ReferenceSequence"),
        TraceLoggingUInt64(identity_.color_version, "ColorVersion"), TraceLoggingUInt64(list_, "TagList"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "Queue"),
        TraceLoggingUInt64(identity_.guide_fence, "GuideFence"), TraceLoggingUInt64(identity_.guide_fence_value, "GuideFenceValue"),
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(fence), "TagFence"),
        TraceLoggingUInt64(submitted, "TagFenceValue"), TraceLoggingUInt64(completed, "Completed"),
        TraceLoggingUInt64(resources_[0], "OriginalMotion"), TraceLoggingUInt64(resources_[1], "TaggedMotion"),
        TraceLoggingUInt64(resources_[2], "TaggedDepth"), TraceLoggingUInt32(states_[1], "MotionState"),
        TraceLoggingUInt32(states_[2], "DepthState"), TraceLoggingUInt32(region_.left, "Left"),
        TraceLoggingUInt32(region_.top, "Top"), TraceLoggingUInt32(SAMPLE_WIDTH, "Width"),
        TraceLoggingUInt32(SAMPLE_HEIGHT, "Height"), TraceLoggingBinary(pixels.data(), sizeof(pixels), "Pixels"));
  }

 private:
  static constexpr uint32_t SAMPLE_WIDTH = 32;
  static constexpr uint32_t SAMPLE_HEIGHT = 3;
  static constexpr D3D12_BOX FIXED_REGION{1376, 1096, 0, 1440, 1112, 1};
  static constexpr uint32_t FIXED_WIDTH = FIXED_REGION.right - FIXED_REGION.left;
  static constexpr uint32_t FIXED_HEIGHT = FIXED_REGION.bottom - FIXED_REGION.top;
  static constexpr size_t PLANE_STRIDE = 2 * D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
  static constexpr size_t FIXED_STRIDE = FIXED_HEIGHT * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
  using FixedPixels = std::array<uint16_t, 5 * FIXED_WIDTH * FIXED_HEIGHT>;
  static_assert(FIXED_WIDTH >= SAMPLE_WIDTH && FIXED_HEIGHT >= SAMPLE_HEIGHT);
  static_assert(FIXED_WIDTH * 2 * sizeof(uint16_t) <= D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
  static_assert(FIXED_STRIDE % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT == 0);
  static constexpr std::array FORMATS{DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16_FLOAT};

  Microsoft::WRL::ComPtr<ID3D12Resource> readback_;
  std::unique_ptr<FixedPixels> fixed_pixels_;
  GuideSampleIdentity identity_;
  std::array<uint64_t, 3> resources_{};
  std::array<D3D12_RESOURCE_STATES, 3> states_{};
  D3D12_BOX region_{};
  uint64_t list_ = 0;
  uint64_t fence_value_ = 0;
};

}  // namespace renodx::addons::dlss5::temporal_backend::xefg_stage_timing

#endif  // defined(NR_NEXUS_DEV_CONTROL)
