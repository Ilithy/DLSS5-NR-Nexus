/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <psapi.h>
#include <wrl/client.h>

#include <intrin.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../detour_guard.hpp"
#include "../fg_xefg.hpp"
#include "../temporal_backend_api.hpp"
#include "../temporal_fg_api.hpp"

namespace renodx::addons::dlss5::temporal_backend::opti_ffx {
using fg::xefg::SourceTemporalAccess;
using Microsoft::WRL::ComPtr;

inline bool UsesPublicFfxInput() noexcept;

struct Dx11ClosedColorIdentity {
  uintptr_t application = 0;
  uint64_t buffer_generation = 0;
  uint64_t application_attempt = 0;
  uint64_t sdk_frame_id = 0;
  uint64_t color_version = 0;
};
struct Dx11ClosedColorPrepareReceipt {
  uint64_t sdk_frame_id = 0;
  uint64_t color_version = 0;
  uint32_t sdk_result = 0;
  bool color_queued = false;
};
// This queues (or acknowledges an already queued copy of) the closed color
// on the matched physical owner's queue before its first reader. The source
// owner must keep the shared slot until that copy's GPU completion.
using QueueDx11ClosedColor = bool (*)(const SourceTemporalAccess&, const Dx11SourceFrame&,
                                      ID3D12Resource*, void*) noexcept;

struct ScopedDx11ClosedColorPrepare {
  // identity comes from the live output owner's D11 source association, not
  // from the candidate source texture. Arm this only around that owner's
  // original first-read turn; the SDK frame ID is not a Nexus counter.
  ScopedDx11ClosedColorPrepare(const SourceTemporalAccess& access, const Dx11SourceFrame& source,
                               const Dx11ClosedColorIdentity& identity,
                               QueueDx11ClosedColor queue_color, void* user) noexcept
      : access(access), source(source), identity(identity), queue_color(queue_color),
        user(user), previous(std::exchange(current, this)) {}
  ~ScopedDx11ClosedColorPrepare() { current = previous; }
  ScopedDx11ClosedColorPrepare(const ScopedDx11ClosedColorPrepare&) = delete;
  ScopedDx11ClosedColorPrepare& operator=(const ScopedDx11ClosedColorPrepare&) = delete;

  inline static thread_local ScopedDx11ClosedColorPrepare* current = nullptr;
  const SourceTemporalAccess& access;
  const Dx11SourceFrame& source;
  Dx11ClosedColorIdentity identity;
  QueueDx11ClosedColor queue_color;
  void* user;
  ScopedDx11ClosedColorPrepare* previous;
  bool claimed = false;
  std::optional<Dx11ClosedColorPrepareReceipt> receipt;
};

namespace internal {
// Public FidelityFX 1.1.4 ABI. The native contract test checks these layouts
// against the pinned headers; no OptiScaler-private object is accessed.
struct Header {
  uint64_t type = 0;
  Header* next = nullptr;
};
struct MemoryUsage {
  uint64_t total = 0, aliasable = 0;
};
struct QueryMemory {
  Header header{.type = 0x20007};
  MemoryUsage* memory = nullptr;
};
using Create = uint32_t (*)(void**, Header*, const void*);
using Destroy = uint32_t (*)(void**, const void*);
using Configure = uint32_t (*)(void**, const Header*);
using Dispatch = uint32_t (*)(void**, const Header*);
using Query = uint32_t (*)(void**, Header*);

inline constexpr uint64_t CREATE_DX12_BACKEND = 0x2;
inline constexpr uint64_t CREATE_EFFECT = 0x20001;
inline constexpr uint64_t CONFIGURE_EFFECT = 0x20002;
inline constexpr uint64_t DISPATCH_GENERATE = 0x20003;
inline constexpr uint64_t DISPATCH_PREPARE = 0x20004;
inline constexpr uint64_t DISPATCH_PREPARE_V2 = 0x2000c;
inline constexpr uint32_t NO_SWAPCHAIN_CONTEXT_NOTIFY = 1u << 3;

struct BackendDx12 {
  Header header;
  ID3D12Device* device = nullptr;
};
struct ConfigureEffect {
  Header header;
  void* swapchain = nullptr;
  std::array<void*, 4> callbacks{};
  bool enabled = false;
  bool async_workloads = false;
  struct Resource {
    void* resource = nullptr;
    std::array<uint32_t, 8> description{};
    uint32_t state = 0;
  } hudless;
  uint32_t flags = 0;
  bool only_generated = false;
  std::array<int32_t, 4> rectangle{};
  uint64_t frame_id = 0;
};
// The pinned provider's Prepare V2 retains this public v1.1.4 prefix.
struct PreparePrefix {
  Header header;
  uint64_t frame_id = 0;
  uint32_t flags = 0;
  void* command_list = nullptr;
};
struct EffectBinding {
  uint64_t lifetime = 0;
  uintptr_t device = 0;
  uintptr_t swapchain = 0;
  std::optional<uint64_t> configured_frame;
  std::optional<uint64_t> last_prepare;

  uintptr_t BeginPrepare(uint64_t frame_id) noexcept {
    // A delayed Prepare for an older slot must not consume the next Configure.
    // Stock uses zero to reset its frame IDs rather than select an older slot.
    if (configured_frame && frame_id != 0 && frame_id < *configured_frame) return 0;
    const auto configured = std::exchange(configured_frame, std::nullopt);
    const bool repeated = (last_prepare == frame_id);
    last_prepare = frame_id;
    return (!repeated && configured == frame_id ? swapchain : 0);
  }
};

struct Owner;
inline thread_local Owner* own_effect = nullptr;
struct OwnCall {
  Owner* previous;
  explicit OwnCall(Owner* owner) : previous(std::exchange(own_effect, owner)) {}
  ~OwnCall() { own_effect = previous; }
};

struct Slot {
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> commands;
  std::array<ComPtr<ID3D12Resource>, 3> inputs;
  ComPtr<ID3D12Resource> scratch;
  uint64_t consumed = 0;
};
struct Owner {
  std::shared_mutex mutex;
  SourceTemporalAccess access;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12Fence> fence;
  std::array<Slot, RING_SIZE> slots;
  void* generator = nullptr;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE color_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  bool inverted_depth = true;
  uint64_t sequence = 0, signaled = 0;
  uint32_t next_slot = 0, pending_slot = UINT32_MAX;
  uint64_t pending_attempt = 0;
  uint64_t unfenced_tail = 0;
  DestroyGeneratorDx12Fn destroy = nullptr;
  DestroyGeneratorDx12Fn release_revoked = nullptr;
  std::atomic_bool effect_revoked{false};
  bool retired = false;

  void CompleteTail(HRESULT result, uint64_t value) {
    if (SUCCEEDED(result)) {
      signaled = value;
      slots[pending_slot].consumed = value;
    } else {
      unfenced_tail = value;
      retired = true;
    }
  }

  bool RecoverTail() {
    if (unfenced_tail == 0) return true;
    if (device != nullptr && FAILED(device->GetDeviceRemovedReason())) {
      unfenced_tail = 0;
      return true;
    }
    if (queue == nullptr || fence == nullptr || FAILED(queue->Signal(fence.Get(), unfenced_tail))) return false;
    signaled = std::exchange(unfenced_tail, 0);
    return true;
  }

  bool TailComplete() const {
    if (device != nullptr && FAILED(device->GetDeviceRemovedReason())) return true;
    if (pending_slot != UINT32_MAX || unfenced_tail != 0) return false;
    return signaled == 0 || (fence != nullptr && fence->GetCompletedValue() >= signaled);
  }

  // Only called under the public operation lock, before unregistering this owner.
  void CloseEffect() {
    auto* context = std::exchange(generator, nullptr);
    if (context == nullptr) return;
    if (effect_revoked.load(std::memory_order_acquire)) {
      if (release_revoked != nullptr) {
        release_revoked(context);
      }
    } else if (destroy != nullptr) {
      const fg::xefg::ScopedSourceTemporalSdkCall sdk_call(access);
      const OwnCall scope(this);
      destroy(context);
    }
  }

  ~Owner() {
    if (!TailComplete()) {
      // Shutdown without completion proof cannot safely release these GPU operands.
      for (auto& slot : slots) {
        slot.allocator.Detach();
        slot.commands.Detach();
        for (auto& input : slot.inputs) input.Detach();
        slot.scratch.Detach();
      }
      fence.Detach();
      queue.Detach();
      device.Detach();
      return;
    }
    // Reference release is never authority to call the stock singleton.
    if (generator != nullptr && release_revoked != nullptr) {
      release_revoked(generator);
    }
  }
};
struct State {
  std::shared_mutex mutex;
  HMODULE backend = nullptr, library = nullptr;
  std::wstring path;
  WindowResult (*create)(const CreateGeneratorDx12*, HMODULE, void**) noexcept = nullptr;
  RecordGeneratorDx12Fn record = nullptr;
  DestroyGeneratorDx12Fn destroy = nullptr;
  DestroyGeneratorDx12Fn release_revoked = nullptr;
  bool stock_native_seen = false;
  Query query = nullptr;
  std::array<void*, 4> real{};
  std::array<detour_guard::Record, 4> hooks{};
  std::shared_ptr<Owner> owner;
  std::unordered_map<void*, output_framerate::OutputIdentity> configured_native_outputs;
  void* estimated_context = nullptr;
  bool installed = false, stopped = false;
};
inline State state;
// Public FFX calls can synchronously call another public entry point. Keep
// native takeover and our create/record/destroy in that same reentrant order.
inline std::recursive_mutex calls;
// Caller-owned effect handles are observed only, serialized by calls. The
// DXGI/XeFG context in SourceTemporalAccess is a different SDK object.
inline std::unordered_map<void*, EffectBinding> observed_effects;
inline uint64_t effect_lifetime = 0;

inline bool RetireOwner(uintptr_t source_owner) noexcept {
  try {
    const std::lock_guard operation(calls);
    std::shared_ptr<Owner> removed;
    {
      std::shared_lock lock(state.mutex);
      if (state.owner == nullptr || (source_owner != 0 && state.owner->access.source_owner != source_owner))
        return true;
      removed = state.owner;
    }
    std::unique_lock lock(removed->mutex);
    removed->retired = true;
    if (removed->pending_slot != UINT32_MAX || !removed->RecoverTail() || !removed->TailComplete()) return false;
    lock.unlock();
    removed->CloseEffect();
    {
      std::unique_lock state_lock(state.mutex);
      if (state.owner == removed) {
        state.owner.reset();
      }
    }
    removed.reset();
    return true;
  } catch (...) {
    return false;
  }
}

inline output_framerate::OutputIdentity ReadNativeTarget(uintptr_t chain) {
  if (chain == 0) return {};
  output_framerate::OutputIdentity result;
  auto& sdk = fg::xefg::internal::state;
  std::shared_lock lock(sdk.mutex);
  for (const auto& [handle, context] : sdk.contexts) {
    if (context->proxy_identity != chain || !context->output_identity) continue;
    if (result) return {};
    result = context->output_identity;
  }
  return result;
}
inline bool NativeOwnsOutputLocked(const output_framerate::OutputIdentity& output) {
  return output && std::ranges::any_of(state.configured_native_outputs,
      [&output](const auto& entry) { return entry.second == output; });
}

inline Owner* OwnedEffectCaller(const void* address) noexcept {
  if (own_effect == nullptr || state.backend == nullptr || address == nullptr) return nullptr;
  HMODULE module = nullptr;
  return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(address), &module) && module == state.backend ? own_effect : nullptr;
}

inline bool NativeCallCanReplaceEffect() noexcept {
  {
    std::shared_lock lock(state.mutex);
    // Stop disables new Nexus submissions, not an already owned stock effect.
    if (state.owner != nullptr || own_effect != nullptr) return true;
  }
  return UsesPublicFfxInput();
}

inline void RevokeBeforeNativeStockEffect() {
  // A callback can reenter here while the source holds its Owner mutex and
  // has not yet been able to return to Finish. Revoke vendor access only.
  std::unique_lock lock(state.mutex);
  state.stock_native_seen = true;
  if (own_effect != nullptr) own_effect->effect_revoked.store(true, std::memory_order_release);
  if (state.owner != nullptr) state.owner->effect_revoked.store(true, std::memory_order_release);
}

inline uint32_t ObserveCreate(void** context, Header* description,
                              const void* allocation) {
  const std::lock_guard operation(calls);
  auto* self = OwnedEffectCaller(_ReturnAddress());
  if (self != nullptr && self->effect_revoked.load(std::memory_order_acquire)) return 1u;
  const bool native = self == nullptr && description != nullptr && description->type == CREATE_EFFECT;
  uintptr_t device = 0;
  if (native) {
    for (const auto* option = description->next; option != nullptr; option = option->next) {
      if (option->type == CREATE_DX12_BACKEND) {
        BackendDx12 backend;
        std::memcpy(&backend, option, sizeof(backend));
        device = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backend.device));
        break;
      }
    }
  }
  if (native && context != nullptr && device != 0 && NativeCallCanReplaceEffect()) RevokeBeforeNativeStockEffect();
  const auto result =
      reinterpret_cast<Create>(state.real[0])(context, description, allocation);
  if (native && result == 0 && context != nullptr) {

    if (*context != nullptr) {
      observed_effects.erase(*context);
      if (device != 0) {
        try {
          observed_effects.try_emplace(*context, EffectBinding{.lifetime = ++effect_lifetime, .device = device});
        } catch (...) {
          // Observing the optional handoff must not change the application's result.
        }
      }
    }
  } else if (self != nullptr && description != nullptr && description->type == CREATE_EFFECT && result == 0 && context != nullptr) {
    std::unique_lock lock(state.mutex);
    state.estimated_context = *context;
  }
  return result;
}
inline uint32_t ObserveDestroy(void** context, const void* allocation) {
  const std::lock_guard operation(calls);
  auto* self = OwnedEffectCaller(_ReturnAddress());
  if (self != nullptr && self->effect_revoked.load(std::memory_order_acquire)) return 1u;
  const auto handle = (context != nullptr ? *context : nullptr);
  uint64_t retiring = 0;
  if (auto effect = observed_effects.find(handle); effect != observed_effects.end()) {
    effect->second.configured_frame.reset();
    retiring = effect->second.lifetime;
  }
  const auto result =
      reinterpret_cast<Destroy>(state.real[1])(context, allocation);
  if (result == 0) {
    if (auto effect = observed_effects.find(handle);
        effect != observed_effects.end() && effect->second.lifetime == retiring) {
      observed_effects.erase(effect);
    }
    std::unique_lock lock(state.mutex);
    if (self == nullptr) state.configured_native_outputs.erase(handle);
    if (state.estimated_context == handle) {
      state.estimated_context = nullptr;
    }
  }
  return result;
}
inline uint32_t ObserveConfigure(void** context, const Header* description) {
  const std::lock_guard operation(calls);
  auto* self = OwnedEffectCaller(_ReturnAddress());
  if (self != nullptr && self->effect_revoked.load(std::memory_order_acquire)) return 1u;
  const auto handle = (context != nullptr ? *context : nullptr);
  const bool native = self == nullptr && description != nullptr && description->type == CONFIGURE_EFFECT;
  uint64_t frame_id = 0, configuring = 0;
  uintptr_t swapchain = 0;
  uintptr_t native_target = 0;
  if (native) {
    ConfigureEffect configuration;
    std::memcpy(&configuration, description, sizeof(configuration));
    if (configuration.enabled && (configuration.flags & NO_SWAPCHAIN_CONTEXT_NOTIFY) == 0) {
      native_target = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(
          static_cast<IUnknown*>(configuration.swapchain)));
    }
    if (auto observed = observed_effects.find(handle); observed != observed_effects.end()) {
      observed->second.configured_frame.reset();
      configuring = observed->second.lifetime;
      ConfigureEffect configure;
      std::memcpy(&configure, description, sizeof(configure));
      // A provided scene texture can be read as early as Configure. Do not
      // rebase independent HUD-less input onto the closed base in Prepare.
      if (configure.enabled && configure.hudless.resource == nullptr
          && (configure.flags & NO_SWAPCHAIN_CONTEXT_NOTIFY) == 0) {
        swapchain = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(static_cast<IUnknown*>(configure.swapchain)));
        frame_id = configure.frame_id;
      }
    }
  }
  if (native && handle != nullptr && NativeCallCanReplaceEffect()) RevokeBeforeNativeStockEffect();
  const auto result = reinterpret_cast<Configure>(state.real[2])(context, description);
  if (native && result == 0 && handle != nullptr && context != nullptr && *context == handle) {
    const auto native_output = ReadNativeTarget(native_target);

    {
      std::unique_lock lock(state.mutex);
      state.configured_native_outputs.erase(handle);
      if (native_output) {
        try {
          state.configured_native_outputs.emplace(handle, native_output);
        } catch (...) {
          // Preserve the public call result; only known ownership can retire a source.
        }

      }
    }

  }
  if (result == 0 && swapchain != 0 && context != nullptr && *context == handle) {
    if (auto observed = observed_effects.find(handle);
        observed != observed_effects.end() && observed->second.lifetime == configuring) {
      observed->second.swapchain = swapchain;
      observed->second.configured_frame = frame_id;
    }
  }
  return result;
}
inline uint32_t ObserveDispatch(void** context, const Header* description) {
  const std::lock_guard operation(calls);
  auto* self = OwnedEffectCaller(_ReturnAddress());
  if (self != nullptr && self->effect_revoked.load(std::memory_order_acquire)) return 1u;
  const auto handle = (context != nullptr ? *context : nullptr);
  const auto type = (description != nullptr ? description->type : 0);
  ScopedDx11ClosedColorPrepare* matched = nullptr;
  bool color_queued = false;
  if (self == nullptr && (type == DISPATCH_PREPARE || type == DISPATCH_PREPARE_V2)) {
    if (handle != nullptr && NativeCallCanReplaceEffect()) RevokeBeforeNativeStockEffect();
    bool running = false;
    {
      std::shared_lock lock(state.mutex);
      running = state.installed && !state.stopped;
    }
    if (auto effect = observed_effects.find(handle); effect != observed_effects.end()) {
      PreparePrefix prepare;
      std::memcpy(&prepare, description, sizeof(prepare));
      const auto swapchain = effect->second.BeginPrepare(prepare.frame_id);
      const auto device = effect->second.device;
      auto* turn = ScopedDx11ClosedColorPrepare::current;
      if (running && swapchain != 0 && turn != nullptr && !turn->claimed
          && turn->identity.sdk_frame_id == prepare.frame_id && turn->identity.color_version != 0
          && turn->queue_color != nullptr && prepare.command_list != nullptr
          && (prepare.flags & NO_SWAPCHAIN_CONTEXT_NOTIFY) == 0) {
        const auto& access = turn->access;
        const auto& source = turn->source;
        // The registration, exact Configure chain, and D12 Prepare device
        // independently agree before any caller-owned color is touched.
        if (access.swapchain != nullptr && access.queue != nullptr && access.output.view != 0
            && access.output.swapchain == swapchain && access.output.device == device
            && access.backbuffer != 0 && access.source_owner != 0 && access.source_generation != 0
            && source.application != nullptr && source.application_color != nullptr && source.shared_color != nullptr
            && source.producer_fence != nullptr && source.producer_value != 0
            && source.buffer_generation != 0 && source.buffer_generation == turn->identity.buffer_generation
            && source.application_attempt != 0 && source.application_attempt == turn->identity.application_attempt
            && turn->identity.application != 0
            && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(source.application)) == turn->identity.application) {
          try {
            const auto live = fg::xefg::internal::FindSourceTemporal(access.source_owner, access.output);
            auto* native_chain = access.swapchain;
            renodx::utils::directx::NativeFromReShadeProxy(&native_chain);
            ComPtr<IUnknown> prepare_device, color_device, fence_device, target_device;
            ComPtr<IDXGISwapChain3> chain;
            ComPtr<ID3D12Resource> target;
            if (live.context != nullptr && live.access.context == access.context && live.access.epoch == access.epoch
                && live.access.source_generation == access.source_generation && live.access.queue == access.queue
                && output_framerate::IsCurrentOutput(access.output)
                && fg::xefg::internal::Identity(native_chain) == swapchain
                && SUCCEEDED(static_cast<ID3D12GraphicsCommandList*>(prepare.command_list)->GetDevice(IID_PPV_ARGS(&prepare_device)))
                && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(prepare_device.Get())) == device
                && SUCCEEDED(source.shared_color->GetDevice(IID_PPV_ARGS(&color_device)))
                && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color_device.Get())) == device
                && SUCCEEDED(source.producer_fence->GetDevice(IID_PPV_ARGS(&fence_device)))
                && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(fence_device.Get())) == device
                && SUCCEEDED(native_chain->QueryInterface(IID_PPV_ARGS(&chain))) && chain != nullptr
                && SUCCEEDED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target))) && target != nullptr
                && access.backbuffer == reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(target.Get()))
                && SUCCEEDED(target->GetDevice(IID_PPV_ARGS(&target_device)))
                && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(target_device.Get())) == device) {
              const auto closed = source.shared_color->GetDesc();
              const auto backbuffer = target->GetDesc();
              if (closed.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && closed.Dimension == backbuffer.Dimension
                  && closed.Width == backbuffer.Width && closed.Height == backbuffer.Height
                  && closed.Format == backbuffer.Format && closed.MipLevels == backbuffer.MipLevels
                  && closed.DepthOrArraySize == backbuffer.DepthOrArraySize
                  && closed.SampleDesc.Count == backbuffer.SampleDesc.Count && closed.SampleDesc.Quality == backbuffer.SampleDesc.Quality) {
                matched = turn;
                // Reserve the one Prepare while forwarding. The callback
                // must not reenter FFX or Present from the copy point.
                turn->claimed = true;
                color_queued = turn->queue_color(access, source, target.Get(), turn->user);
              }
            }
          } catch (...) {
          }
        }
      }
    }
  } else if (self == nullptr && type == DISPATCH_GENERATE) {
    if (auto effect = observed_effects.find(handle); effect != observed_effects.end()) {
      effect->second.configured_frame.reset();
    }
  }
  const auto result = reinterpret_cast<Dispatch>(state.real[3])(context, description);
  if (matched != nullptr) {
    matched->receipt = Dx11ClosedColorPrepareReceipt{.sdk_frame_id = matched->identity.sdk_frame_id,
        .color_version = matched->identity.color_version, .sdk_result = result, .color_queued = color_queued};
  }
  return result;
}

inline HMODULE OptiTarget(void* address, void** entry = nullptr) noexcept {
  for (uint32_t hop = 0; address != nullptr && hop < 12; ++hop) {
    HMODULE image = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(address), &image);
    const auto resource =
        (image != nullptr
             ? FindResourceW(image, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16))
             : nullptr);
    if (resource != nullptr) {
      const auto loaded = LoadResource(image, resource);
      const auto* text = static_cast<const wchar_t*>(LockResource(loaded));
      const auto size = SizeofResource(image, resource) / sizeof(wchar_t);
      constexpr wchar_t name[] = L"OptiScaler";
      for (uint32_t index = 0;
           text != nullptr && index + std::size(name) <= size; ++index) {
        if (std::memcmp(text + index, name, sizeof(name) - sizeof(wchar_t)) == 0) {
          if (entry != nullptr) *entry = address;
          return image;
        }
      }
    }
    std::array<uint8_t, 6> bytes{};
    if (!detour_guard::ReadCode(address, bytes.data(), bytes.size()))
      return nullptr;
    int32_t displacement = 0;
    std::memcpy(&displacement, bytes.data() + (bytes[0] == 0xe9 ? 1 : 2),
                sizeof(displacement));
    if (bytes[0] == 0xe9) {
      address = static_cast<uint8_t*>(address) + 5 + displacement;
    } else if (bytes[0] == 0xff && bytes[1] == 0x25) {
      void* target = nullptr;
      if (!detour_guard::ReadCode(static_cast<uint8_t*>(address) + 6 + displacement,
                                  &target, sizeof(target)))
        return nullptr;
      address = target;
    } else if (bytes[0] == 0xeb) {
      address =
          static_cast<uint8_t*>(address) + 2 + static_cast<int8_t>(bytes[1]);
    } else {
      return nullptr;
    }
  }
  return nullptr;
}
struct PublicFfxTable {
  HMODULE library = nullptr;
  HMODULE opti = nullptr;
  std::wstring path;
  std::array<void*, 5> exports{};
  std::array<void*, 5> opti_entries{};
};

inline bool SameOptiPublicEntries(const PublicFfxTable& left, const PublicFfxTable& right) noexcept {
  return left.opti != nullptr && left.opti == right.opti && left.opti_entries == right.opti_entries;
}
inline std::optional<PublicFfxTable> ReadPublicFfxTable(HMODULE library, std::wstring path) {
  PublicFfxTable table{.library = library, .path = std::move(path)};
  constexpr std::array names{"ffxCreateContext", "ffxDestroyContext",
                             "ffxConfigure", "ffxDispatch", "ffxQuery"};
  for (size_t index = 0; index < names.size(); ++index) {
    table.exports[index] = reinterpret_cast<void*>(GetProcAddress(library, names[index]));
    const auto owner = OptiTarget(table.exports[index], &table.opti_entries[index]);
    if (owner == nullptr || (table.opti != nullptr && table.opti != owner)) return std::nullopt;
    table.opti = owner;
  }
  return table;
}

inline std::optional<PublicFfxTable> FindLoadedPublicFfx() {
  std::vector<HMODULE> loaded(128);
  DWORD bytes = 0;
  for (size_t attempt = 0;; ++attempt) {
    const auto capacity = static_cast<DWORD>(loaded.size() * sizeof(HMODULE));
    if (!K32EnumProcessModules(GetCurrentProcess(), loaded.data(), capacity, &bytes)) return std::nullopt;
    if (bytes <= capacity) break;
    if (attempt >= 2) return std::nullopt;
    loaded.resize(bytes / sizeof(HMODULE));
  }
  std::optional<PublicFfxTable> selected;
  for (size_t index = 0; index < bytes / sizeof(HMODULE); ++index) {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(loaded[index]), &module)) continue;
    const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> reference(module, FreeLibrary);
    std::array<wchar_t, 32768> path{};
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length == path.size()) continue;
    const auto name = std::filesystem::path(path.data()).filename();
    if (_wcsicmp(name.c_str(), L"amd_fidelityfx_loader_dx12.dll") != 0
        && _wcsicmp(name.c_str(), L"amd_fidelityfx_framegeneration_dx12.dll") != 0
        && _wcsicmp(name.c_str(), L"amd_fidelityfx_dx12.dll") != 0) continue;
    auto candidate = ReadPublicFfxTable(module, std::wstring(path.data(), length));
    if (!candidate) continue;
    if (selected && !SameOptiPublicEntries(*selected, *candidate)) {
      return std::nullopt;
    }
    if (!selected || _wcsicmp(name.c_str(), L"amd_fidelityfx_loader_dx12.dll") == 0) {
      selected = std::move(candidate);
    }
  }
  return selected;
}
}  // namespace internal

// Keep the existing public input visible to Configure even if the player
// enables guide delivery only after the game has created its upscaler.
inline bool OwnsPublicUpscaleEntry(HMODULE library) noexcept {
  return library != nullptr
      && internal::OptiTarget(reinterpret_cast<void*>(GetProcAddress(library, "ffxDispatch"))) != nullptr;
}

// Device-time setup, outside the rendering path. A changed player INI is never
// used to manufacture readiness: the loaded public FFX input must answer it.
inline bool Configure(HMODULE backend) noexcept {
  using namespace internal;
  try {
    const std::lock_guard operation(calls);
    std::unique_lock lock(state.mutex);
    if (state.installed) {
      state.stopped = false;
      return true;
    }
    if (backend == nullptr) return false;
    const auto public_table = FindLoadedPublicFfx();
    if (!public_table) return false;
    HMODULE library = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(public_table->library), &library)) return false;
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> reference(library, FreeLibrary);
    const auto confirmed = ReadPublicFfxTable(library, public_table->path);
    if (!confirmed || library != public_table->library || confirmed->opti != public_table->opti
        || confirmed->exports != public_table->exports || confirmed->opti_entries != public_table->opti_entries) {
      return false;
    }
    // The verified split public aliases converge at these same Opti entries.
    std::copy_n(confirmed->opti_entries.begin(), state.real.size(), state.real.begin());
    state.query = reinterpret_cast<Query>(confirmed->exports.back());
    // Pinned stock's public generator Create calls SaveXeFG before creating
    // the effect. No independently proved no-write path currently qualifies.
    state.create = nullptr;
    state.record = reinterpret_cast<RecordGeneratorDx12Fn>(
        GetProcAddress(backend, "NexusTemporalRecordGeneratorDx12"));
    state.destroy = reinterpret_cast<DestroyGeneratorDx12Fn>(
        GetProcAddress(backend, "NexusTemporalDestroyGeneratorDx12"));
    state.release_revoked = reinterpret_cast<DestroyGeneratorDx12Fn>(
        GetProcAddress(backend, "NexusTemporalReleaseRevokedGeneratorDx12"));
    if (state.record == nullptr || state.destroy == nullptr || state.release_revoked == nullptr) {
      return false;
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&ObserveCreate),
                            &pinned)
        || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                               reinterpret_cast<LPCWSTR>(state.release_revoked), &pinned)) {
      return false;
    }
    const std::array<void*, 4> detours{
        reinterpret_cast<void*>(&ObserveCreate),
        reinterpret_cast<void*>(&ObserveDestroy),
        reinterpret_cast<void*>(&ObserveConfigure),
        reinterpret_cast<void*>(&ObserveDispatch)};
    std::array<detour_guard::Hook, 4> hooks;
    for (size_t index = 0; index < hooks.size(); ++index) {
      hooks[index] = {.name = "Temporal public FFX owner",
                      .real = &state.real[index],
                      .detour = detours[index],
                      .record = &state.hooks[index]};
    }
    size_t failed = 0;
    const auto count = detour_guard::AttachAll(hooks, &failed);
    if (count != hooks.size()) {
      for (const auto& hook : hooks) {
        if (*hook.real != nullptr) (void)detour_guard::Detach(hook);
      }
      state.stopped = true;
      return false;
    }
    state.installed = true;
    state.stopped = false;
    state.library = reference.release();
    state.path = confirmed->path;
    state.backend = backend;
    return state.installed;
  } catch (...) {
    return false;
  }
}

inline bool UsesPublicFfxInput() noexcept {
  using namespace internal;
  Query query = nullptr;
  {
    std::shared_lock lock(state.mutex);
    if (!state.installed || state.stopped)
      return false;
    query = state.query;
  }
  MemoryUsage memory;
  QueryMemory description{.memory = &memory};
  // This public null-context reply is provided by the supported OptiScaler
  // FFX input, independently of whether it has created a frame generator.
  return query(nullptr, &description.header) == 0 && memory.total == 32768 && memory.aliasable == 32768;
}

inline bool Ready(const SourceTemporalAccess& access) noexcept {
  {
    std::shared_lock lock(internal::state.mutex);
    if (internal::state.create == nullptr || internal::state.stock_native_seen
        || internal::NativeOwnsOutputLocked(access.output) || access.native_guides || access.queue == nullptr
        || !access.output || access.context == 0 || access.source_owner == 0)
      return false;
  }
  return UsesPublicFfxInput();
}

inline void Retire(uintptr_t source_owner) noexcept {
  internal::RetireOwner(source_owner);
}

inline void Retire(const SourceTemporalAccess& access) noexcept {
  using namespace internal;
  const std::lock_guard operation(calls);
  {
    std::shared_lock lock(state.mutex);
    if (state.owner == nullptr || state.owner->access.Identity() != access.Identity()
        || state.owner->access.output != access.output || state.owner->queue.Get() != access.queue) return;
  }
  RetireOwner(access.source_owner);
}

inline WindowResult Submit(const SourceTemporalAccess& access,
                           const WindowFrameDx12& frame) noexcept {
  using namespace internal;
  const std::lock_guard operation(calls);
  const fg::xefg::ScopedSourceTemporalSdkCall sdk_call(access);
  if (!frame.enabled) {
    Retire(access);
    return WindowResult::DISABLED;
  }
  if (access.attempt == 0 || !Ready(access) || frame.final_color == nullptr || frame.motion == nullptr || frame.depth == nullptr)
    return WindowResult::INVALID_INPUT;
  try {
    const auto color = frame.final_color->GetDesc();
    std::shared_ptr<Owner> owner;
    {
      std::shared_lock lock(state.mutex);
      owner = state.owner;
    }
    bool retired = false;
    if (owner != nullptr) {
      std::unique_lock lock(owner->mutex);
      retired = owner->retired;
      if (owner->pending_slot != UINT32_MAX) return WindowResult::DISABLED;
    }
    if (owner != nullptr && owner->access.source_owner != access.source_owner && !retired) return WindowResult::DISABLED;
    if (owner != nullptr && (retired || owner->access.Identity() != access.Identity() || owner->access.output != access.output || owner->queue.Get() != access.queue || owner->width != color.Width || owner->height != color.Height || owner->format != color.Format || owner->color_space != frame.color_space || owner->inverted_depth != frame.inverted_depth)) {
      if (!RetireOwner(0)) return WindowResult::DISABLED;
      owner.reset();
    }
    if (owner == nullptr) {
      owner = std::make_shared<Owner>();
      owner->access = access;
      owner->access.swapchain = nullptr;
      owner->queue = access.queue;
      owner->destroy = state.destroy;
      owner->release_revoked = state.release_revoked;
      owner->width = static_cast<uint32_t>(color.Width);
      owner->height = color.Height;
      owner->format = color.Format;
      owner->color_space = frame.color_space;
      owner->inverted_depth = frame.inverted_depth;
      if (FAILED(owner->queue->GetDevice(IID_PPV_ARGS(&owner->device))) || FAILED(owner->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&owner->fence))))
        return WindowResult::FAILED;
      const OwnCall scope(owner.get());
      const CreateGeneratorDx12 information{
          .device = owner->device.Get(),
          .width = static_cast<uint32_t>(color.Width),
          .height = color.Height,
          .format = color.Format,
          .color_space = frame.color_space,
          .inverted_depth = frame.inverted_depth,
          .library_path = state.path.c_str()};
      const auto result = state.create(&information, state.library, &owner->generator);
      if (result != WindowResult::READY) {
        owner->CloseEffect();
        return WindowResult::FAILED;
      }
      std::unique_lock lock(state.mutex);
      if (owner->effect_revoked.load(std::memory_order_acquire) || NativeOwnsOutputLocked(access.output)
          || state.owner != nullptr) {
        lock.unlock();
        owner->CloseEffect();
        return WindowResult::INVALID_INPUT;
      }
      state.owner = owner;
    }
    std::unique_lock lock(owner->mutex);
    if (owner->retired || owner->pending_slot != UINT32_MAX)
      return WindowResult::INVALID_INPUT;
    auto& slot = owner->slots[owner->next_slot];
    if (slot.consumed != 0 && owner->fence->GetCompletedValue() < slot.consumed)
      return WindowResult::DISABLED;
    bool submitted = false;
    const auto abandon = [&](Owner*) {
      if (!submitted) {
        lock.unlock();
        RetireOwner(access.source_owner);
      }
    };
    const std::unique_ptr<Owner, decltype(abandon)> settle(owner.get(), abandon);
    const std::array<ID3D12Resource*, 3> sources{frame.final_color,
                                                 frame.motion, frame.depth};
    const std::array<D3D12_RESOURCE_STATES, 3> states{
        frame.color_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    if (slot.allocator == nullptr) {
      if (FAILED(owner->device->CreateCommandAllocator(
              D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(owner->device->CreateCommandList(
              0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
              IID_PPV_ARGS(&slot.commands)))
          || FAILED(slot.commands->Close()))
        return WindowResult::FAILED;
    }
    if (FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr)))
      return WindowResult::FAILED;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    for (size_t index = 0; index < sources.size(); ++index) {
      auto description = sources[index]->GetDesc();
      description.Flags = D3D12_RESOURCE_FLAG_NONE;
      const auto previous =
          (slot.inputs[index] != nullptr ? slot.inputs[index]->GetDesc()
                                         : D3D12_RESOURCE_DESC{});
      if (slot.inputs[index] == nullptr || description.Width != previous.Width || description.Height != previous.Height || description.Format != previous.Format) {
        slot.inputs[index].Reset();
        if (FAILED(owner->device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &description,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                IID_PPV_ARGS(&slot.inputs[index]))))
          return WindowResult::FAILED;
      }
      std::array<D3D12_RESOURCE_BARRIER, 2> barriers{};
      barriers[0] = {
          .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = sources[index],
                         .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         .StateBefore = states[index],
                         .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
      barriers[1] = {
          .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = slot.inputs[index].Get(),
                         .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         .StateBefore =
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                         .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
      slot.commands->ResourceBarrier(2, barriers.data());
      slot.commands->CopyResource(slot.inputs[index].Get(), sources[index]);
      for (auto& barrier : barriers)
        std::swap(barrier.Transition.StateBefore,
                  barrier.Transition.StateAfter);
      slot.commands->ResourceBarrier(2, barriers.data());
    }
    if (slot.scratch == nullptr) {
      auto description = frame.final_color->GetDesc();
      description.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      if (FAILED(owner->device->CreateCommittedResource(
              &heap, D3D12_HEAP_FLAG_NONE, &description,
              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
              IID_PPV_ARGS(&slot.scratch))))
        return WindowResult::FAILED;
    }
    auto input = frame;
    input.final_color = slot.inputs[0].Get();
    input.color_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.motion = slot.inputs[1].Get();
    input.depth = slot.inputs[2].Get();
    const OwnCall scope(owner.get());
    const GeneratorFrameDx12 generation{.commands = slot.commands.Get(),
                                        .input = &input,
                                        .output = slot.scratch.Get(),
                                        .backend_sequence = owner->sequence + 1,
                                        .reset = frame.discontinuity};
    const auto result = state.record(owner->generator, &generation);
    if (owner->effect_revoked.load(std::memory_order_acquire)) return WindowResult::DISABLED;
    if (result != WindowResult::READY && result != WindowResult::WARMING)
      return result;
    if (FAILED(slot.commands->Close()) || (frame.producer_fence != nullptr && FAILED(owner->queue->Wait(frame.producer_fence, frame.producer_value))))
      return WindowResult::FAILED;
    ID3D12CommandList* commands[]{slot.commands.Get()};
    owner->queue->ExecuteCommandLists(1, commands);
    ++owner->sequence;
    owner->pending_slot = owner->next_slot;
    owner->pending_attempt = access.attempt;
    owner->next_slot = (owner->next_slot + 1) % RING_SIZE;
    submitted = true;
    return result;
  } catch (...) {
    return WindowResult::FAILED;
  }
}

inline void Finish(const SourceTemporalAccess& access,
                   HRESULT status) noexcept {
  using namespace internal;
  std::shared_ptr<Owner> owner;
  {
    std::shared_lock lock(state.mutex);
    owner = state.owner;
  }
  if (owner == nullptr || owner->access.Identity() != access.Identity()
      || owner->access.output != access.output || owner->queue.Get() != access.queue)
    return;
  std::unique_lock lock(owner->mutex);
  if (owner->pending_slot == UINT32_MAX || owner->pending_attempt != access.attempt) return;
  const uint64_t value = owner->signaled + 1;
  const auto tail_status = owner->queue->Signal(owner->fence.Get(), value);
  owner->CompleteTail(tail_status, value);
  owner->pending_slot = UINT32_MAX;
  owner->pending_attempt = 0;
  if (FAILED(status)) {
    owner->retired = true;
  }
  lock.unlock();
  if (status != S_OK || FAILED(tail_status)) return;
  // Release the old reservation before consulting the current effect owner.
  std::unique_lock operation(calls, std::try_to_lock);
  if (!operation.owns_lock()) return;
  {
    std::shared_lock lock(state.mutex);
    if (state.owner != owner || owner->effect_revoked.load(std::memory_order_acquire)) return;
  }
  {
    std::shared_lock owner_lock(owner->mutex);
    if (owner->retired) return;
  }
  fg::xefg::ObserveSourceTemporalStatus(access);
}

inline void Stop() noexcept {
  using namespace internal;
  const std::lock_guard operation(calls);
  RetireOwner(0);
  std::unique_lock lock(state.mutex);
  state.stopped = true;
  for (auto& [handle, effect] : observed_effects) {
    effect.configured_frame.reset();
  }
  // The pinned public observers keep forwarding and tracking native ownership.
  // ReShade may register again after rebuilding; no duplicate detours are
  // added.
}
}  // namespace renodx::addons::dlss5::temporal_backend::opti_ffx
