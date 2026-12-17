/* SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

#include "standalone_xefg_compatibility.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::game_recording {

// Pinned recorder ABI. The public integration references identify the ABI, not
// a dependency: no external add-on, model program, or shader is used here.
// https://github.com/mavismmg/MFGAdaUnlock-RenoDx/blob/1.12.2/src/addons/mfgunlock/xmx_generator.hpp
// https://github.com/FakeMichau/dlssg-to-xefg/blob/master/src/XeFG.cpp
struct Image {
  ID3D12Resource* resource = nullptr;
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t width = 0;
  uint32_t height = 0;
};

struct Source {
  Image color;
  Image depth;
  Image motion;
  Image ui;
  Image hudless;
  std::array<float, 16> view{};
  std::array<float, 16> projection{};
  std::array<float, 2> resolution{};
  std::array<float, 2> jitter{};
  std::array<float, 2> motion_scale{};
  uint32_t reset = 0;
  float render_ms = 0;
};

struct Configuration {
  uint32_t width = 0;
  uint32_t height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t flags = 0;
  uint32_t interpolations = 0;
  bool operator==(const Configuration&) const = default;
};

namespace internal {

struct Initialize {
  uint32_t width, height, format, flags, interpolations, creation_mask, visible_mask, reserved;
  ID3D12Heap* buffer_heap;
  uint64_t buffer_offset;
  ID3D12Heap* texture_heap;
  uint64_t texture_offset;
  ID3D12PipelineLibrary* pipeline_library;
  uint32_t ui_mode, padding;
};

struct Execute {
  Source previous, next;
  ID3D12Resource* const* outputs;
  const uint32_t* offsets;
  uint8_t output_count;
  uint8_t padding[3];
  uint32_t network_scales;
  ID3D12DescriptorHeap* descriptors;
  uint32_t descriptor_offset;
  uint32_t ui_mode;
  uint32_t first, count;
};

static_assert(sizeof(Initialize) == 80 && sizeof(Source) == 0x118 && sizeof(Execute) == 0x260);

inline constexpr uintptr_t FACTORY = 0x1853B0;
inline constexpr uintptr_t INITIALIZE = 0x1871C0;
inline constexpr uintptr_t EXECUTE = 0x185800;
inline constexpr uintptr_t DESTROY = 0x1874C0;
inline constexpr uintptr_t CONTEXT_VTABLE = 0xF45D48;

inline int Call(const void* function, void* context, void* first, void* second) noexcept {
  __try {
    return reinterpret_cast<int (*)(void*, void*, void*)>(const_cast<void*>(function))(context, first, second);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -100000;
  }
}

}  // namespace internal

class Recorder {
 public:
  Recorder() = default;
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  // The owner keeps the verified runtime and its compatibility activation
  // loaded until all recordings have retired and Destroy has succeeded.
  bool Setup(HMODULE verified_image, compatibility::State state, uint32_t prepared_capacity,
             ID3D12Device* device, const Configuration& format) noexcept {
    if (!verified_image || !device || context_ || format.width == 0 || format.height == 0
        || format.format == DXGI_FORMAT_UNKNOWN || format.interpolations == 0
        || format.interpolations > compatibility::MAX_INTERPOLATIONS
        || (format.interpolations > 1
            && (state != compatibility::State::ENABLED || format.interpolations > prepared_capacity))) {
      return false;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(verified_image);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 4096) {
      return false;
    }
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(bytes + dos->e_lfanew);
    if (pe->Signature != IMAGE_NT_SIGNATURE || pe->FileHeader.TimeDateStamp != compatibility::XEFG_IMAGE.timestamp
        || pe->OptionalHeader.SizeOfImage != compatibility::XEFG_IMAGE.mapped_size) {
      return false;
    }
    last_result_ = internal::Call(bytes + internal::FACTORY, device, &context_, nullptr);
    if (last_result_ != 0 || !context_ || !context_[1]
        || *static_cast<void**>(context_[1]) != bytes + internal::CONTEXT_VTABLE) {
      context_ = nullptr;
      return false;
    }
    image_ = bytes;
    internal::Initialize initialize{
        .width = format.width, .height = format.height, .format = static_cast<uint32_t>(format.format),
        .flags = format.flags, .interpolations = format.interpolations, .creation_mask = 1, .visible_mask = 1,
    };
    last_result_ = internal::Call(bytes + internal::INITIALIZE, context_, &initialize, nullptr);
    ready_ = last_result_ == 0;
    format_ = format;
    return ready_;
  }

  bool Record(ID3D12GraphicsCommandList* list, const Source& previous, const Source& next,
              std::span<ID3D12Resource* const> outputs, uint32_t index) noexcept {
    if (!ready_ || !list || !previous.color.resource || !next.color.resource || !previous.depth.resource
        || !next.depth.resource || !previous.motion.resource || !next.motion.resource || outputs.empty()
        || outputs.size() > format_.interpolations || index >= outputs.size()
        || std::ranges::any_of(outputs, [](ID3D12Resource* image) { return image == nullptr; })) {
      return false;
    }
    std::array<uint32_t, compatibility::MAX_INTERPOLATIONS * 2u> offsets{};
    internal::Execute execute{
        .previous = previous, .next = next, .outputs = outputs.data(), .offsets = offsets.data(),
        .output_count = static_cast<uint8_t>(outputs.size()), .first = index, .count = 1,
    };
    last_result_ = internal::Call(image_ + internal::EXECUTE, context_, list, &execute);
    return last_result_ == 0;
  }

  // The caller proves its last list cannot execute again. Kept separate from
  // the destructor so replacing a game feature cannot free live GPU state.
  bool Destroy() noexcept {
    if (!context_) return true;
    last_result_ = internal::Call(image_ + internal::DESTROY, context_, nullptr, nullptr);
    if (last_result_ != 0) return false;
    context_ = nullptr;
    image_ = nullptr;
    ready_ = false;
    format_ = {};
    return true;
  }

  bool Ready() const noexcept { return ready_; }
  const Configuration& Format() const noexcept { return format_; }
  int LastResult() const noexcept { return last_result_; }

 private:
  const uint8_t* image_ = nullptr;
  void** context_ = nullptr;
  Configuration format_{};
  int last_result_ = 0;
  bool ready_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::game_recording
