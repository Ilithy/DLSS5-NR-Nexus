/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <utility>

namespace renodx::addons::dlss5::sr {

// The matcher owns the native immediate context's turn. It admits only
// shaders with the slot ranges below and replays before any other consumer
// of a deferred write. Higher slots can still hold unrelated engine views.
class ComputeBatchDx11 {
 public:
  static constexpr size_t CAPACITY = 6;

  ComputeBatchDx11() = default;
  ComputeBatchDx11(const ComputeBatchDx11&) = delete;
  ComputeBatchDx11& operator=(const ComputeBatchDx11&) = delete;

  size_t Size() const noexcept { return size_; }
  bool Busy() const noexcept { return busy_; }
  ID3D11DeviceContext* Context() const noexcept { return immediate_.Get(); }

  // Borrowed through Replay or Discard. Keeping the original view retains
  // its exact typed format, mip range, array slices and underlying texture.
  ID3D11ShaderResourceView* Srv(size_t step, size_t slot) const noexcept {
    return step < size_ && slot < SRVS ? commands_[step].inputs.slots[slot] : nullptr;
  }
  ID3D11UnorderedAccessView* Uav(size_t step, size_t slot) const noexcept {
    return step < size_ && slot < UAVS ? commands_[step].outputs.slots[slot] : nullptr;
  }
  // Offsets and lengths use D3D11.1's 16-byte constant units.
  ID3D11Buffer* Constants(size_t step, size_t slot, UINT* first = nullptr, UINT* count = nullptr) const noexcept {
    if (step >= size_ || slot >= BUFFERS || !commands_[step].buffers[slot]) return nullptr;
    const auto& command = commands_[step];
    if (first) {
      *first = command.first[slot];
    }
    if (count) {
      *count = command.count[slot];
    }
    return command.buffers[slot];
  }

  // False leaves the existing prefix replayable. Its owner flushes it
  // before passing the rejected dispatch through to the game.
  bool Capture(ID3D11DeviceContext* native, UINT x, UINT y, UINT z) noexcept {
    if (busy_ || size_ == CAPACITY || !native || !x || !y || !z
        || (size_ && native != immediate_.Get())) return false;
    const Operation operation(&busy_);
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    if (native->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE
        || FAILED(native->QueryInterface(IID_PPV_ARGS(&context)))) return false;
    context->GetDevice(&device);
    if (!device || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return false;
    if (device.Get() != cached_device_) {
      if (size_) return false;
      ReleaseCache();
      Microsoft::WRL::ComPtr<ID3D11Device1> device1;
      const auto level = device->GetFeatureLevel();
      const UINT flags = ((device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)
          ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0u);
      if (FAILED(device.As(&device1)) || FAILED(device1->CreateDeviceContextState(
              flags, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &private_state_))) return false;
      D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
      offsets_ = SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options)))
          && options.ConstantBufferOffsetting;
      cached_device_ = device.Get();
    }

    // Predication and append/counter UAVs carry mutable state outside the
    // resource views. No accepted shader needs dynamic linkage either.
    Microsoft::WRL::ComPtr<ID3D11Predicate> predicate;
    BOOL condition = FALSE;
    context->GetPredication(&predicate, &condition);
    if (predicate) return false;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES> classes{};
    UINT instances = static_cast<UINT>(classes.size());
    context->CSGetShader(&shader, classes.data(), &instances);
    if (instances) {
      for (auto* instance : classes) {
        if (instance) {
          instance->Release();
        }
      }
      return false;
    }
    if (!shader) return false;

    auto& command = commands_[size_];
    Bindings<ID3D11Buffer, BUFFERS> sources;
    if (offsets_) {
      context->CSGetConstantBuffers1(0, BUFFERS, sources.slots.data(), command.first.data(), command.count.data());
    } else {
      context->CSGetConstantBuffers(0, BUFFERS, sources.slots.data());
      command.first.fill(0);
      command.count.fill(D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT);
    }
    // Allocate all storage before accepting the command. CB aliases in a
    // single dispatch need one copy, but the same buffer in a later pass
    // may have been mapped with WRITE_DISCARD or updated in place.
    for (size_t i = 0; i < BUFFERS; ++i) {
      auto* source = sources.slots[i];
      command.buffers[i] = nullptr;
      if (!source) continue;
      if (i && source == sources.slots[0]) {
        command.buffers[i] = command.buffers[0];
        continue;
      }
      D3D11_BUFFER_DESC desc{};
      source->GetDesc(&desc);
      auto& snapshot = command.snapshots[i];
      if (!snapshot.buffer || snapshot.bytes != desc.ByteWidth) {
        const D3D11_BUFFER_DESC copy{.ByteWidth = desc.ByteWidth, .Usage = D3D11_USAGE_DEFAULT,
                                     .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
        if (FAILED(device->CreateBuffer(&copy, nullptr, snapshot.buffer.ReleaseAndGetAddressOf()))) return false;
        snapshot.bytes = desc.ByteWidth;
      }
      command.buffers[i] = snapshot.buffer.Get();
    }
    context->CSGetUnorderedAccessViews(0, UAVS, command.outputs.slots.data());
    for (auto* output : command.outputs.slots) {
      if (!output) continue;
      D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
      output->GetDesc(&desc);
      if (desc.ViewDimension == D3D11_UAV_DIMENSION_BUFFER
          && (desc.Buffer.Flags & (D3D11_BUFFER_UAV_FLAG_APPEND | D3D11_BUFFER_UAV_FLAG_COUNTER))) {
        command.outputs.Clear();
        return false;
      }
    }
    context->CSGetShaderResources(0, SRVS, command.inputs.slots.data());
    context->CSGetSamplers(0, SAMPLERS, command.samplers.slots.data());
    for (size_t i = 0; i < BUFFERS; ++i) {
      if (sources.slots[i] && (!i || sources.slots[i] != sources.slots[0])) {
        context->CopyResource(command.buffers[i], sources.slots[i]);
      }
    }
    command.shader = std::move(shader);
    command.x = x;
    command.y = y;
    command.z = z;
    if (!size_) {
      immediate_ = std::move(context);
    }
    ++size_;
    return true;
  }

  bool Replay() noexcept {
    if (busy_ || !size_) return false;
    const Operation operation(&busy_);
    auto* context = immediate_.Get();
    Microsoft::WRL::ComPtr<ID3DDeviceContextState> previous;
    context->SwapDeviceContextState(private_state_.Get(), &previous);
    constexpr std::array<ID3D11UnorderedAccessView*, UAVS> empty{};
    for (size_t index = 0; index < size_; ++index) {
      const auto& command = commands_[index];
      // A prior UAV can be this pass's SRV. Replace the complete SRV
      // window before binding new UAVs to avoid conflicts both ways.
      if (index) {
        context->CSSetUnorderedAccessViews(0, UAVS, empty.data(), nullptr);
      }
      context->CSSetShaderResources(0, SRVS, command.inputs.slots.data());
      context->CSSetUnorderedAccessViews(0, UAVS, command.outputs.slots.data(), nullptr);
      context->CSSetSamplers(0, SAMPLERS, command.samplers.slots.data());
      if (offsets_) {
        context->CSSetConstantBuffers1(0, BUFFERS, command.buffers.data(), command.first.data(), command.count.data());
      } else {
        context->CSSetConstantBuffers(0, BUFFERS, command.buffers.data());
      }
      context->CSSetShader(command.shader.Get(), nullptr, 0);
      context->Dispatch(command.x, command.y, command.z);
    }
    context->ClearState();
    context->SwapDeviceContextState(previous.Get(), nullptr);
    ReleaseCommands();
    return true;
  }

  void Discard() noexcept {
    if (busy_ || !size_) return;
    const Operation operation(&busy_);
    ReleaseCommands();
  }

  // Called on the immediate owner's turn before device teardown, never
  // from a loader-lock destructor.
  void Reset() noexcept {
    if (busy_) return;
    Replay();
    const Operation operation(&busy_);
    ReleaseCache();
  }

  // Process termination only. The device may have lost its worker threads
  // and the CRT will destruct this cache under the loader lock.
  void AbandonAtProcessExit() noexcept {
    for (auto& command : commands_) {
      command.inputs.slots.fill(nullptr);
      command.outputs.slots.fill(nullptr);
      command.samplers.slots.fill(nullptr);
      command.shader.Detach();
      for (auto& snapshot : command.snapshots) snapshot.buffer.Detach();
    }
    private_state_.Detach();
    immediate_.Detach();
  }

 private:
  static constexpr UINT SRVS = 12;
  static constexpr UINT UAVS = 4;
  static constexpr UINT BUFFERS = 2;
  static constexpr UINT SAMPLERS = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;

  // Device callbacks can re-enter on the same thread even during Release.
  struct Operation {
    bool* busy;
    explicit Operation(bool* flag) noexcept : busy(flag) { *busy = true; }
    ~Operation() { *busy = false; }
  };

  // The D3D11 getters return owned references in a contiguous raw array.
  template <typename View, UINT Count>
  struct Bindings {
    std::array<View*, Count> slots{};
    ~Bindings() { Clear(); }
    void Clear() noexcept {
      for (auto*& object : slots) {
        if (object) {
          std::exchange(object, nullptr)->Release();
        }
      }
    }
  };

  struct Command {
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    Bindings<ID3D11ShaderResourceView, SRVS> inputs;
    Bindings<ID3D11UnorderedAccessView, UAVS> outputs;
    Bindings<ID3D11SamplerState, SAMPLERS> samplers;
    struct Snapshot {
      Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
      UINT bytes = 0;
    };
    std::array<Snapshot, BUFFERS> snapshots;
    std::array<ID3D11Buffer*, BUFFERS> buffers{};
    std::array<UINT, BUFFERS> first{}, count{};
    UINT x = 0, y = 0, z = 0;
  };

  void ReleaseCommands() noexcept {
    const size_t length = std::exchange(size_, 0);
    for (size_t i = 0; i < length; ++i) {
      auto& command = commands_[i];
      command.inputs.Clear();
      command.outputs.Clear();
      command.samplers.Clear();
      command.shader.Reset();
    }
    immediate_.Reset();
  }

  void ReleaseCache() noexcept {
    for (auto& command : commands_) {
      for (auto& snapshot : command.snapshots) {
        snapshot.buffer.Reset();
      }
    }
    cached_device_ = nullptr;
    private_state_.Reset();
  }

  bool busy_ = false;
  bool offsets_ = false;
  size_t size_ = 0;
  ID3D11Device* cached_device_ = nullptr;  // Identity only, held by private_state_.
  Microsoft::WRL::ComPtr<ID3DDeviceContextState> private_state_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext1> immediate_;
  std::array<Command, CAPACITY> commands_{};
};

}  // namespace renodx::addons::dlss5::sr
