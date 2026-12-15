/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

// Included inside the Present implementation namespace. The legacy source
// watch tracks the SR recording. Explicit destinations also let the standalone
// path detect a write from a different recording. Copies have their own hooks.
namespace present_source_hooks {

struct Hook {
  void** original;
  void* callback;
  void* target = nullptr;
};

inline const GUID kUnpredicated = ModuleScopedGuid(
    {0x8bae006f, 0x319d, 0x4d7a, {0xa0, 0x51, 0xb2, 0xb8, 0x36, 0x3e, 0x45, 0x86}});
inline std::atomic_uint64_t predicate_epoch{0};
inline uint64_t next_predicate_epoch = 0;

inline void ObservePredication(ID3D12GraphicsCommandList* list, ID3D12Resource* predicate) {
  auto epoch = predicate_epoch.load(std::memory_order_acquire);
  if (epoch == 0) return;
  const auto disabled = (predicate == nullptr ? epoch : 0);
  if (FAILED(list->SetPrivateData(kUnpredicated, sizeof(disabled), &disabled))) {
    predicate_epoch.compare_exchange_strong(epoch, 0, std::memory_order_acq_rel);
  }
}

template <typename List, size_t Slot, bool UnknownLayout, typename... Args>
struct Command {
  inline static constexpr size_t slot = Slot;
  inline static void* original = nullptr;
  static void STDMETHODCALLTYPE Call(List* list, Args... args) {
    const CallbackScope callback;
    const PresentCommandScope scope;
    auto forward = reinterpret_cast<void(STDMETHODCALLTYPE*)(List*, Args...)>(original);
    if constexpr (Slot == 55) {
      forward(list, args...);
      // NGX and addon-injected calls can also change inherited predication.
      ObservePredication(list, std::get<0>(std::tie(args...)));
      return;
    }
    if constexpr (Slot == 19 || Slot == 49 || Slot == 50 || Slot == 51 || Slot == 64) {
      forward(list, args...);
      if (callback && scope.outermost) {
        GuardHook([&] {
          if constexpr (Slot == 49 || Slot == 50) {
            ObserveStandaloneSceneWrite(list, std::get<2>(std::tie(args...)));
          } else {
            ObserveStandaloneSceneWrite(list, std::get<0>(std::tie(args...)));
          }
          ObservePresentSourceWork(list, UnknownLayout);
          if (!SuppressCommandStateObservation()) {
            if constexpr (Slot == 49 || Slot == 50) native_renderer::OnWrite(list,std::get<2>(std::tie(args...)));
            else native_renderer::OnWrite(list,std::get<0>(std::tie(args...)));
          }
        });
      }
      return;
    }
    if (callback && scope.outermost) {
      GuardHook([&] {
        if constexpr (Slot == 26) {
          ObservePresentSourceBarriers(list, args...);
        } else {
          if constexpr (Slot == 80) ObserveStandaloneSrEnhanced(list, args...);
          ObservePresentSourceWork(list, UnknownLayout);
        }
      });
    }
    forward(list, args...);
    if (callback && scope.outermost && !SuppressCommandStateObservation()
        && native_renderer::has_renderer.load(std::memory_order_relaxed)) {
      GuardHook([&] {
        if constexpr (Slot == 12 || Slot == 13) {
          const auto values = std::tie(args...);
          native_renderer::OnDraw(list, std::get<0>(values), std::get<1>(values), PresentSourceUnpredicated(list));
        } else if constexpr (Slot == 26) {
          native_renderer::Barrier(list,args...);
        } else if constexpr (UnknownLayout || Slot == 79) {
          using Effect = native_renderer::BoundaryEffect;
          constexpr bool may_draw = Slot == 27 || Slot == 59 || Slot == 79;
          native_renderer::Boundary(list, may_draw ? Effect::POSSIBLE_DRAW : Effect::UNKNOWN_LAYOUT);
        }
      });
    }
  }
  inline static Hook hook{&original, reinterpret_cast<void*>(&Call)};
};

using Draw = Command<ID3D12GraphicsCommandList, 12, false, UINT, UINT, UINT, UINT>;
using DrawIndexed = Command<ID3D12GraphicsCommandList, 13, false, UINT, UINT, UINT, INT, UINT>;
using Dispatch = Command<ID3D12GraphicsCommandList, 14, false, UINT, UINT, UINT>;
using CopyTiles = Command<ID3D12GraphicsCommandList, 18, true, ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
    const D3D12_TILE_REGION_SIZE*, ID3D12Resource*, UINT64, D3D12_TILE_COPY_FLAGS>;
using Resolve = Command<ID3D12GraphicsCommandList, 19, false, ID3D12Resource*, UINT, ID3D12Resource*, UINT, DXGI_FORMAT>;
using Barriers = Command<ID3D12GraphicsCommandList, 26, false, UINT, const D3D12_RESOURCE_BARRIER*>;
using Bundle = Command<ID3D12GraphicsCommandList, 27, true, ID3D12GraphicsCommandList*>;
using ClearUInt = Command<ID3D12GraphicsCommandList, 49, false, D3D12_GPU_DESCRIPTOR_HANDLE,
    D3D12_CPU_DESCRIPTOR_HANDLE, ID3D12Resource*, const UINT*, UINT, const D3D12_RECT*>;
using ClearFloat = Command<ID3D12GraphicsCommandList, 50, false, D3D12_GPU_DESCRIPTOR_HANDLE,
    D3D12_CPU_DESCRIPTOR_HANDLE, ID3D12Resource*, const FLOAT*, UINT, const D3D12_RECT*>;
using Discard = Command<ID3D12GraphicsCommandList, 51, true, ID3D12Resource*, const D3D12_DISCARD_REGION*>;
using Predication = Command<ID3D12GraphicsCommandList, 55, false, ID3D12Resource*, UINT64, D3D12_PREDICATION_OP>;
using Indirect = Command<ID3D12GraphicsCommandList, 59, true, ID3D12CommandSignature*, UINT,
    ID3D12Resource*, UINT64, ID3D12Resource*, UINT64>;
using ResolveRegion = Command<ID3D12GraphicsCommandList1, 64, false, ID3D12Resource*, UINT, UINT, UINT,
    ID3D12Resource*, UINT, D3D12_RECT*, DXGI_FORMAT, D3D12_RESOLVE_MODE>;
using InitMeta = Command<ID3D12GraphicsCommandList4, 70, true, ID3D12MetaCommand*, const void*, SIZE_T>;
using ExecuteMeta = Command<ID3D12GraphicsCommandList4, 71, true, ID3D12MetaCommand*, const void*, SIZE_T>;
using Rays = Command<ID3D12GraphicsCommandList4, 76, false, const D3D12_DISPATCH_RAYS_DESC*>;
using Mesh = Command<ID3D12GraphicsCommandList6, 79, false, UINT, UINT, UINT>;
using EnhancedBarriers = Command<ID3D12GraphicsCommandList7, 80, true, UINT32, const D3D12_BARRIER_GROUP*>;
using Graph = Command<ID3D12GraphicsCommandList10, 85, true, const D3D12_DISPATCH_GRAPH_DESC*>;

inline std::array hooks{&Draw::hook, &DrawIndexed::hook, &Dispatch::hook, &CopyTiles::hook, &Resolve::hook,
    &Barriers::hook, &Bundle::hook, &ClearUInt::hook, &ClearFloat::hook, &Discard::hook, &Indirect::hook,
    &Predication::hook, &ResolveRegion::hook, &InitMeta::hook, &ExecuteMeta::hook, &Rays::hook, &Mesh::hook, &EnhancedBarriers::hook, &Graph::hook};
inline std::shared_mutex mutex;

}  // namespace present_source_hooks

inline void ObservePresentSourceNativeReset(ID3D12GraphicsCommandList* list) {
  present_source_hooks::ObservePredication(list, nullptr);
}

inline bool PresentSourceUnpredicated(ID3D12GraphicsCommandList* list) {
  const auto epoch = present_source_hooks::predicate_epoch.load(std::memory_order_acquire);
  uint64_t disabled = 0;
  UINT size = sizeof(disabled);
  return epoch != 0 && SUCCEEDED(list->GetPrivateData(present_source_hooks::kUnpredicated, &size, &disabled))
      && size == sizeof(disabled) && disabled == epoch
      && present_source_hooks::predicate_epoch.load(std::memory_order_acquire) == epoch;
}

inline bool InstallPresentSourceHooks(ID3D12GraphicsCommandList* list) {
  using namespace present_source_hooks;
  if (list == nullptr) return false;
  renodx::utils::directx::NativeFromReShadeProxy(&list);
  const auto entries = [](IUnknown* object) { return *reinterpret_cast<void***>(object); };
  const auto base = entries(list);
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList1> list1;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> list4;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList6> list6;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7> list7;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList10> list10;
  list->QueryInterface(IID_PPV_ARGS(&list1));
  list->QueryInterface(IID_PPV_ARGS(&list4));
  list->QueryInterface(IID_PPV_ARGS(&list6));
  list->QueryInterface(IID_PPV_ARGS(&list7));
  list->QueryInterface(IID_PPV_ARGS(&list10));
  // The source watch compares the native list pointer before entering any
  // shared state. Distinct extended-interface faces cannot use that proof.
  if ((list1 != nullptr && static_cast<ID3D12GraphicsCommandList*>(list1.Get()) != list)
      || (list4 != nullptr && static_cast<ID3D12GraphicsCommandList*>(list4.Get()) != list)
      || (list6 != nullptr && static_cast<ID3D12GraphicsCommandList*>(list6.Get()) != list)
      || (list7 != nullptr && static_cast<ID3D12GraphicsCommandList*>(list7.Get()) != list)
      || (list10 != nullptr && static_cast<ID3D12GraphicsCommandList*>(list10.Get()) != list)) return false;
  const auto ray_tracing = (list4 != nullptr ? entries(list4.Get()) : nullptr);
  const std::array targets{base[Draw::slot], base[DrawIndexed::slot], base[Dispatch::slot], base[CopyTiles::slot], base[Resolve::slot],
      base[Barriers::slot], base[Bundle::slot], base[ClearUInt::slot], base[ClearFloat::slot], base[Discard::slot],
      base[Indirect::slot], base[Predication::slot], (list1 != nullptr ? entries(list1.Get())[ResolveRegion::slot] : nullptr),
      (ray_tracing != nullptr ? ray_tracing[InitMeta::slot] : nullptr),
      (ray_tracing != nullptr ? ray_tracing[ExecuteMeta::slot] : nullptr), (ray_tracing != nullptr ? ray_tracing[Rays::slot] : nullptr),
      (list6 != nullptr ? entries(list6.Get())[Mesh::slot] : nullptr),
      (list7 != nullptr ? entries(list7.Get())[EnhancedBarriers::slot] : nullptr),
      (list10 != nullptr ? entries(list10.Get())[Graph::slot] : nullptr)};
  std::lock_guard lock(mutex);
  if (Barriers::hook.target != nullptr) {
    for (size_t i = 0; i < hooks.size(); ++i) {
      if (targets[i] != hooks[i]->target) return false;
    }
    return true;
  }
  if (base[Predication::slot] == nullptr || !fg::PinRuntimeCallback()) return false;
  std::lock_guard transaction(renodx::utils::vtable::TransactionMutex());
  if (!renodx::utils::vtable::BeginTransaction()) return false;
  DetourUpdateThread(GetCurrentThread());
  for (size_t i = 0; i < hooks.size(); ++i) {
    if (targets[i] == nullptr) continue;
    auto* hook = hooks[i];
    *hook->original = targets[i];
    if (DetourAttach(hook->original, hook->callback) != NO_ERROR) {
      DetourTransactionAbort();
      return false;
    }
  }
  if (DetourTransactionCommit() != NO_ERROR) return false;
  for (size_t i = 0; i < hooks.size(); ++i) {
    hooks[i]->target = targets[i];
  }
  predicate_epoch.store(++next_predicate_epoch, std::memory_order_release);
  return true;
}

inline void UnhookPresentSourceHooks() {
  using namespace present_source_hooks;
  std::lock_guard lock(mutex);
  if (Barriers::hook.target == nullptr) return;
  std::lock_guard transaction(renodx::utils::vtable::TransactionMutex());
  if (!renodx::utils::vtable::BeginTransaction()) return;
  DetourUpdateThread(GetCurrentThread());
  for (auto* hook : hooks) {
    if (hook->target != nullptr && DetourDetach(hook->original, hook->callback) != NO_ERROR) {
      DetourTransactionAbort();
      return;
    }
  }
  if (DetourTransactionCommit() == NO_ERROR) {
    predicate_epoch.store(0, std::memory_order_release);
    for (auto* hook : hooks) {
      hook->target = nullptr;
    }
  }
}
