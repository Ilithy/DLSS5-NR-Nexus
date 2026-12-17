/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <nvsdk_ngx_defs_dlssg.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>

#include "fg_ui_composition_dx12.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline {

// The producer orders these textures before SL's work and keeps them alive
// through the GPU read, independently of the CPU return from Present.
struct ProviderBatch {
  uint64_t sequence = 0;
  uint32_t interpolations = 0;
  std::array<ID3D12Resource*, 5> images{};
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_SOURCE;
  bool reset = false;
  bool preserve_game_inference = false;
  bool preedited_game_color = false;
  ID3D12Resource* (*get_image)(ID3D12GraphicsCommandList*, uint32_t, void*) noexcept = nullptr;
  void* read_context = nullptr;
};

struct ProviderReceipt {
  uint64_t sequence = 0;
  uint64_t backbuffer_frame_id = 0;
  uint32_t evaluations = 0;
  uint32_t recorded_mask = 0;
  uint32_t base_copies = 0;
  uint32_t disabled = 0;
  uint32_t rejected = 0;
  bool feature_bound = false;
  bool incomplete = false;
};

class Provider {
 public:
  Provider() = default;
  Provider(const Provider&) = delete;
  Provider& operator=(const Provider&) = delete;
  ~Provider() { Close(); }

  // Set once before publishing the host. An isolated executable with a
  // single NGX entry point uses the default slot throughout its lifetime.
  void BindCoreSlot(int slot) noexcept {
    if (slot >= 0 && core_slot_ < 0) core_slot_ = slot;
  }

  static bool Recording(int slot, ID3D12GraphicsCommandList* list) noexcept {
    return recording_ != nullptr && recording_->core_slot_ == slot && recording_->SameDevice(list);
  }

  bool Initialize(ID3D12Device* device, const void* (*identify)(IUnknown*) noexcept = nullptr,
                  bool native_inference = false, bool borrowed_feature = false) {
    if (device == nullptr || device_ != nullptr) return false;
    native_inference_ = native_inference;
    borrowed_feature_ = borrowed_feature;
    if (native_inference_) {
      device_ = device;
      identify_ = identify;
      return true;
    }
    // A default-heap OutputDisableInterpolation is written on the supplied
    // list. Keep both possible values immutable even with several frames in flight.
    constexpr std::array<uint32_t, 2> flags{0, 1};
    constexpr D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_UPLOAD};
    constexpr D3D12_RESOURCE_DESC description{
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Width = sizeof(flags),
        .Height = 1,
        .DepthOrArraySize = 1,
        .MipLevels = 1,
        .SampleDesc = {1, 0},
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    Microsoft::WRL::ComPtr<ID3D12Resource> upload;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)))) return false;
    void* bytes = nullptr;
    constexpr D3D12_RANGE no_read{};
    if (FAILED(upload->Map(0, &no_read, &bytes))) return false;
    std::memcpy(bytes, flags.data(), sizeof(flags));
    upload->Unmap(0, nullptr);
    disable_flags_ = std::move(upload);
    device_ = device;
    identify_ = identify;
    return true;
  }

  bool NativeInference() const noexcept { return native_inference_; }

  bool AdoptExisting(const NVSDK_NGX_Handle* handle, int slot) noexcept {
    if (!borrowed_feature_ || device_ == nullptr || handle == nullptr || slot < 0) return false;
    std::lock_guard lock(binding_.mutex);
    if (binding_.owner != nullptr) {
      return binding_.owner == this && binding_.handle == handle && core_slot_ == slot && !binding_.incomplete;
    }
    core_slot_ = slot;
    binding_.incomplete = false;
    binding_.owner = this;
    binding_.handle = handle;
    return true;
  }

  // Only the Nexus host's Present thread can acquire a feature. Streamline
  // can record the corresponding Evaluate on its own DLSS-G worker thread.
  bool Begin(const ProviderBatch& batch) noexcept {
    if (device_ == nullptr || recording_ != nullptr || batch.sequence == 0
        || batch.interpolations > batch.images.size()) return false;
    if (!batch.reset && !native_inference_ && !batch.preserve_game_inference && batch.get_image == nullptr) {
      for (uint32_t i = 0; i < batch.interpolations; ++i) {
        if (!SameDevice(batch.images[i])) return false;
      }
    }
    std::lock_guard lock(binding_.mutex);
    if (batch_.sequence != 0 || (binding_.owner == this && binding_.incomplete)) return false;
    batch_ = batch;
    receipt_ = {.sequence = batch.sequence};
    received_mask_ = 0;
    frame_id_.reset();
    recording_ = this;
    return true;
  }

  // SL can return from Present before *any* Evaluate. Its reported frame
  // count includes B even when it has suspended interpolation. Wait only
  // for recording the requested phases, never for their GPU execution.
  ProviderReceipt End(uint32_t presented) noexcept {
    if (recording_ != this) return {};
    std::unique_lock lock(binding_.mutex);
    if (presented == 0 || presented > batch_.images.size() + 1) {
      receipt_.incomplete = true;
    } else {
      const uint32_t expected = presented - 1;
      binding_.changed.wait_for(lock, std::chrono::milliseconds(100), [&] {
        return receipt_.evaluations >= expected || binding_.owner != this;
      });
      receipt_.incomplete = receipt_.evaluations != expected || received_mask_ != ((1u << expected) - 1u)
                            || (expected != 0 && batch_.interpolations != 0 && expected != batch_.interpolations);
    }
    // BackbufferFrameID is optional and absent on some SL versions. On
    // timeout only a real Release can rule out a stale callback arriving
    // in the middle of the next Present for this handle.
    if (binding_.owner == this) {
      binding_.incomplete = !native_inference_ && !batch_.preserve_game_inference && receipt_.incomplete;
    }
    recording_ = nullptr;
    batch_ = {};
    receipt_.feature_bound = (binding_.owner == this);
    return receipt_;
  }

  // The owner drains GPU use of the immutable upload before Close.
  void Close() noexcept {
    if (recording_ == this) {
      End(0);
    }
    {
      std::unique_lock lock(binding_.mutex);
      if (binding_.owner == this) {
        binding_.owner = nullptr;
        binding_.handle = nullptr;
      }
    }
    disable_flags_.Reset();
    device_.Reset();
    identify_ = nullptr;
    core_slot_ = -1;
  }

  static bool OnCreate(ID3D12GraphicsCommandList* list, NVSDK_NGX_Feature feature,
                       NVSDK_NGX_Result result, const NVSDK_NGX_Handle* handle, int slot = -1) noexcept {
    if (feature != NVSDK_NGX_Feature_FrameGeneration || NVSDK_NGX_FAILED(result)
        || handle == nullptr || !Recording(slot, list)) return false;
    std::unique_lock lock(binding_.mutex);
    if (binding_.owner != nullptr) return binding_.owner == recording_ && binding_.handle == handle;
    binding_.owner = recording_;
    binding_.incomplete = false;
    binding_.handle = handle;
    return true;
  }

  static bool OnRelease(const NVSDK_NGX_Handle* handle, int slot = -1) noexcept {
    if (handle == nullptr || handle != binding_.handle.load(std::memory_order_acquire)) return false;
    std::unique_lock lock(binding_.mutex);
    if (binding_.handle != handle || binding_.owner->core_slot_ != slot) return false;
    const bool owned = !binding_.owner->borrowed_feature_;
    binding_.owner = nullptr;
    binding_.handle = nullptr;
    binding_.changed.notify_all();
    return owned;
  }

  template <typename Evaluate>
  static std::optional<NVSDK_NGX_Result> TryEvaluate(ID3D12GraphicsCommandList* list,
      const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters, int slot, Evaluate evaluate) noexcept {
    if (handle == nullptr || handle != binding_.handle.load(std::memory_order_acquire)) return std::nullopt;
    std::unique_lock lock(binding_.mutex);
    if (binding_.handle != handle || binding_.owner->core_slot_ != slot) return std::nullopt;
    auto& provider = *binding_.owner;
    // A native model never substitutes images or edits the game's parameters.
    // Do not hold the binding lock while entering NGX: Release and Present can
    // execute on other threads. A late result belongs only to its original batch.
    std::optional<NVSDK_NGX_Result> native;
    if (provider.native_inference_ || (provider.borrowed_feature_ && provider.batch_.preserve_game_inference)) {
      Microsoft::WRL::ComPtr<ID3D12Device> face;
      if (list == nullptr || FAILED(list->GetDevice(IID_PPV_ARGS(&face))) || face.Get() != provider.device_.Get()) {
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
      }
      const auto sequence = provider.batch_.sequence;
      lock.unlock();
      native = evaluate();
      lock.lock();
      if (binding_.handle != handle || binding_.owner != &provider || sequence == 0
          || provider.batch_.sequence != sequence) return native;
    }
    if (provider.batch_.sequence == 0) {
      return provider.borrowed_feature_ ? std::nullopt : std::optional(NVSDK_NGX_Result_FAIL_InvalidParameter);
    }
    const auto result = provider.Record(list, parameters, native);
    const bool borrowing = provider.borrowed_feature_;
    const bool already_edited = borrowing && provider.batch_.preedited_game_color;
    lock.unlock();
    binding_.changed.notify_one();
    if (borrowing && NVSDK_NGX_FAILED(result)) {
      // The real game still owns inference on a source whose Intel group
      // failed admission. Do not send its already written B through NR twice.
      if (already_edited) return native ? *native : evaluate();
      return std::nullopt;
    }
    return native.value_or(result);
  }

  static std::optional<NVSDK_NGX_Result> TryEvaluate(ID3D12GraphicsCommandList* list,
      const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters, int slot = -1) noexcept {
    return TryEvaluate(list, handle, parameters, slot, [] { return NVSDK_NGX_Result_FAIL_InvalidParameter; });
  }

 private:
  NVSDK_NGX_Result Record(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Parameter* parameters,
                          std::optional<NVSDK_NGX_Result> native) noexcept {
    auto& receipt = receipt_;
    ++receipt.evaluations;
    const auto reject = [&] {
      ++receipt.rejected;
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    };
    if (parameters == nullptr || !SameDevice(list)) return reject();
    const auto number = [parameters](const char* key, uint32_t missing = 0) {
      uint32_t value = 0;
      if (NVSDK_NGX_SUCCEED(parameters->Get(key, &value))) return value;
      int signed_value = 0;
      if (NVSDK_NGX_SUCCEED(parameters->Get(key, &signed_value))) return static_cast<uint32_t>(signed_value);
      return missing;
    };
    const auto resource = [parameters](const char* key) -> ID3D12Resource* {
      ID3D12Resource* texture = nullptr;
      if (NVSDK_NGX_SUCCEED(parameters->Get(key, &texture)) && texture != nullptr) return texture;
      void* pointer = nullptr;
      return NVSDK_NGX_SUCCEED(parameters->Get(key, &pointer)) ? static_cast<ID3D12Resource*>(pointer) : nullptr;
    };

    const auto& batch = batch_;
    const uint32_t count = number(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1);
    const uint32_t index = number(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, (count == 1 ? 1 : 0));
    if (count > batch.images.size() || index == 0 || index > count) return reject();
    received_mask_ |= 1u << (index - 1);
    unsigned long long frame_id = 0;
    if (NVSDK_NGX_SUCCEED(parameters->Get(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &frame_id))) {
      if (frame_id_ && *frame_id_ != frame_id) return reject();
      frame_id_ = frame_id;
      receipt.backbuffer_frame_id = frame_id;
    }
    const bool disabled = batch.reset || batch.interpolations == 0
                          || number(NVSDK_NGX_DLSSG_Parameter_Reset) != 0
                          || number(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames) != 0
                          || number("DLSSG.EnableInterp", 1) == 0;
    if (!disabled && count != batch.interpolations) return reject();
    if (native) {
      if (NVSDK_NGX_FAILED(*native)) return reject();
      if (disabled) {
        ++receipt.disabled;
      } else {
        receipt.recorded_mask |= 1u << (index - 1);
      }
      return *native;
    }
    auto* const base = resource(NVSDK_NGX_DLSSG_Parameter_Backbuffer);
    auto* const output = resource(NVSDK_NGX_DLSSG_Parameter_OutputInterpolated);
    auto* const real = resource(NVSDK_NGX_DLSSG_Parameter_OutputReal);
    auto* const disable = resource(NVSDK_NGX_DLSSG_Parameter_OutputDisableInterpolation);
    auto* const image = (disabled ? base : batch.get_image != nullptr
        ? batch.get_image(list, index, batch.read_context) : batch.images[index - 1]);
    if (!disabled && (image == nullptr || !SameDevice(image))) return reject();
    if (base == nullptr || output == nullptr || output == image || output == base || output == real
        || (!disabled && (image == real || image == base))) return reject();

    // Nexus owns a full-window swap chain. An unexpected cropped request
    // cannot use full-frame XeFG output without modifying the other pixels.
    const auto desc = base->GetDesc();
    const auto family = fg_ui_composition::FormatFamily(desc.Format);
    const auto full_image = [&](ID3D12Resource* texture) {
      const auto other = texture->GetDesc();
      return other.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && other.Width == desc.Width
             && other.Height == desc.Height && other.MipLevels == 1 && other.DepthOrArraySize == 1
             && other.SampleDesc.Count == 1 && fg_ui_composition::FormatFamily(other.Format) == family;
    };
    const auto full_rect = [&](const char* x, const char* y, const char* w, const char* h) {
      const auto width = number(w);
      const auto height = number(h);
      return number(x) == 0 && number(y) == 0
             && ((width == 0 && height == 0) || (width == desc.Width && height == desc.Height));
    };
    const bool copy_real = real != nullptr && real != base;
    if (family == DXGI_FORMAT_UNKNOWN || !full_image(base) || !full_image(output)
        || (!disabled && !full_image(image)) || (copy_real && !full_image(real))
        || !full_rect(NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseX,
                     NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseY,
                     NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth,
                     NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight)
        || !full_rect(NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseX,
                     NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectBaseY,
                     NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectWidth,
                     NVSDK_NGX_DLSSG_Parameter_OutputInterpolatedSubrectHeight)
        || (copy_real && !full_rect(NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseX,
                          NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectBaseY,
                          NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectWidth,
                          NVSDK_NGX_DLSSG_Parameter_OutputRealSubrectHeight))) return reject();
    if (disable != nullptr) {
      const auto buffer = disable->GetDesc();
      if (buffer.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || buffer.Width < sizeof(uint32_t)) return reject();
    }

    if (disabled && borrowed_feature_) {
      // The original game owns base-only, reset and menu submission.
      ++receipt.disabled;
      return NVSDK_NGX_Result_FAIL_InvalidParameter;
    }
    std::array<D3D12_RESOURCE_BARRIER, 4> barriers{};
    UINT used = 0;
    const auto transition = [&](ID3D12Resource* texture, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
      if (before != after) {
        auto& barrier = barriers[used++];
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
      }
    };
    // SL supplies a non-pixel SRV backbuffer and UAV output textures. Its
    // disable-interpolation buffer is already in COPY_DEST across Evaluate.
    if (copy_real || disabled) {
      transition(base, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    if (!disabled) {
      transition(image, batch.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
    transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    if (copy_real) {
      transition(real, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    list->ResourceBarrier(used, barriers.data());
    list->CopyResource(output, image);
    if (copy_real) {
      list->CopyResource(real, base);
      ++receipt.base_copies;
    }
    if (disable != nullptr) {
      list->CopyBufferRegion(disable, 0, disable_flags_.Get(),
                             (disabled ? sizeof(uint32_t) : 0), sizeof(uint32_t));
    }
    for (UINT i = 0; i < used; ++i) {
      std::swap(barriers[i].Transition.StateBefore, barriers[i].Transition.StateAfter);
    }
    list->ResourceBarrier(used, barriers.data());
    if (disabled) {
      ++receipt.disabled;
    } else {
      receipt.recorded_mask |= 1u << (index - 1);
    }
    return NVSDK_NGX_Result_Success;
  }

  bool SameDevice(ID3D12DeviceChild* child) const noexcept {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (child == nullptr || FAILED(child->GetDevice(IID_PPV_ARGS(&device))) || !device) return false;
    if (device.Get() == device_.Get()) return true;
    if (identify_ != nullptr) {
      const auto* identity = identify_(device.Get());
      return identity != nullptr && identity == identify_(device_.Get());
    }
    Microsoft::WRL::ComPtr<IUnknown> actual, expected;
    return SUCCEEDED(device.As(&actual)) && SUCCEEDED(device_.As(&expected)) && actual.Get() == expected.Get();
  }

  // One standalone Streamline session owns the feature. Release can occur
  // outside a Present (e.g. on resize), so its identity outlives the CPU scope.
  struct Binding {
    std::mutex mutex;
    std::condition_variable changed;
    Provider* owner = nullptr;
    bool incomplete = false;
    // An unrelated NGX evaluation need not acquire the ownership lock.
    std::atomic<const NVSDK_NGX_Handle*> handle{nullptr};
  };
  static inline Binding binding_{};
  static inline thread_local Provider* recording_ = nullptr;

  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  Microsoft::WRL::ComPtr<ID3D12Resource> disable_flags_;
  const void* (*identify_)(IUnknown*) noexcept = nullptr;
  bool native_inference_ = false;
  bool borrowed_feature_ = false;
  int core_slot_ = -1;
  ProviderBatch batch_;
  ProviderReceipt receipt_;
  uint32_t received_mask_ = 0;
  std::optional<uint64_t> frame_id_;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline
