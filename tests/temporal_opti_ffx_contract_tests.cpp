/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RESHADE_ADDON 1
#include <intrin.h>
#include <windows.h>
#include <include/reshade.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>

#include <ffx_api/ffx_framegeneration.h>
#include "temporal/opti_ffx.hpp"
#include "ui/independent_fg_panel.hpp"

namespace {
namespace opti = renodx::addons::dlss5::temporal_backend::opti_ffx;
namespace xefg = renodx::addons::dlss5::fg::xefg;
namespace panel = renodx::addons::dlss5::ui::independent_fg_panel;
using Enable = int32_t (*)(void*, uint32_t);
using Invoke = int32_t (*)(Enable, void*, uint32_t);
uint32_t observed = 0, enabled_value = 0;
void* caller = nullptr;
opti::internal::MemoryUsage input_reply;
opti::internal::Owner* pending_stock = nullptr;
uint32_t native_stock_calls = 0, local_releases = 0, vendor_destroys = 0;
void ReleaseRevoked(void*) noexcept { ++local_releases; }
void DestroyVendor(void*) noexcept { ++vendor_destroys; }
uint32_t ConfigureStock(void**, const opti::internal::Header*) {
  ++native_stock_calls;
  return pending_stock != nullptr && pending_stock->effect_revoked.load() ? 0u : 23u;
}

struct PrepareForwarding {
  void** context = nullptr;
  const opti::internal::Header* description = nullptr;
  std::array<unsigned char, sizeof(ffxDispatchDescFrameGenerationPrepare)> bytes{};
  uint32_t calls = 0;
  uint32_t result = 0;
} prepare_forwarding;

uint32_t DispatchStock(void** context, const opti::internal::Header* description) {
  ++prepare_forwarding.calls;
  prepare_forwarding.context = context;
  prepare_forwarding.description = description;
  std::memcpy(prepare_forwarding.bytes.data(), description, prepare_forwarding.bytes.size());
  return prepare_forwarding.result;
}

uint32_t QueryInput(void**, opti::internal::Header* header) {
  *reinterpret_cast<opti::internal::QueryMemory*>(header)->memory = input_reply;
  return 0;
}

int32_t RealEnable(void*, uint32_t enabled) {
  enabled_value = enabled;
  caller = _ReturnAddress();
  return 31;
}
int32_t ObservedEnable(void*, uint32_t) {
  ++observed;
  return 47;
}
static_assert(sizeof(opti::internal::Header) == sizeof(ffxApiHeader));
static_assert(offsetof(opti::internal::Header, next) == offsetof(ffxApiHeader, pNext));
static_assert(sizeof(opti::internal::MemoryUsage) == sizeof(FfxApiEffectMemoryUsage));
static_assert(sizeof(opti::internal::QueryMemory) == sizeof(ffxQueryDescFrameGenerationGetGPUMemoryUsage));
static_assert(offsetof(opti::internal::QueryMemory, memory) == offsetof(ffxQueryDescFrameGenerationGetGPUMemoryUsage, gpuMemoryUsageFrameGeneration));
}  // namespace

int wmain(int count, wchar_t** arguments) {
  if (count != 2)
    return 2;
  const auto library = LoadLibraryExW(arguments[1], nullptr,
                                      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (library == nullptr)
    return 3;
  const auto invoke =
      reinterpret_cast<Invoke>(GetProcAddress(library, "InvokeSdkEnable"));
  void* original = reinterpret_cast<void*>(&RealEnable);
  const auto forward =
      reinterpret_cast<Enable>(xefg::internal::CreateSdkEnableDispatch(
          &original, reinterpret_cast<void*>(&ObservedEnable)));
  if (invoke == nullptr || forward == nullptr)
    return 4;
  void* handle = reinterpret_cast<void*>(uintptr_t{19});
  if (invoke(forward, handle, 1) != 47 || observed != 1)
    return 5;
  xefg::internal::source_temporal_sdk_context =
      reinterpret_cast<uintptr_t>(handle);
  if (invoke(forward, reinterpret_cast<void*>(uintptr_t{20}), 1) != 47 || observed != 2)
    return 6;
  if (invoke(forward, handle, 0x12345678u) != 31 || enabled_value != 0x12345678u || observed != 2)
    return 7;
  HMODULE actual_caller = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(caller), &actual_caller)
      || actual_caller != library)
    return 8;
  if (invoke(forward, handle, 0) != 47 || observed != 3)
    return 9;
  xefg::internal::source_temporal_sdk_context = 0;
  if (invoke(forward, handle, 0) != 47 || observed != 4)
    return 10;
  if (opti::OwnsPublicUpscaleEntry(library) || opti::internal::ReadPublicFfxTable(library, arguments[1])) return 14;
  const auto entry = reinterpret_cast<void*>(invoke);
  const opti::internal::PublicFfxTable loader{.opti = library,
      .opti_entries = {entry, entry, entry, entry, entry}};
  auto split = loader;
  split.library = GetModuleHandleW(nullptr);
  if (!opti::internal::SameOptiPublicEntries(loader, split)) return 15;
  split.opti_entries.back() = reinterpret_cast<void*>(&QueryInput);
  if (opti::internal::SameOptiPublicEntries(loader, split)) return 16;
  split = loader;
  split.opti = GetModuleHandleW(nullptr);
  if (opti::internal::SameOptiPublicEntries(loader, split)) return 17;
  FreeLibrary(library);
  opti::internal::state.installed = true;
  opti::internal::state.query = QueryInput;
  input_reply = {.total = 32768, .aliasable = 32768};
  if (!opti::UsesPublicFfxInput()) return 11;
  input_reply.total = 4096;
  if (opti::UsesPublicFfxInput()) return 12;
  input_reply = {.total = 32768, .aliasable = 4096};
  if (opti::UsesPublicFfxInput()) return 13;
  opti::internal::state.installed = false;
  opti::internal::state.query = nullptr;
  const renodx::addons::dlss5::output_framerate::OutputIdentity window_a{.swapchain = 0x31, .device = 0x44, .view = 0x61, .generation = 2};
  const auto window_b = renodx::addons::dlss5::output_framerate::OutputIdentity{.swapchain = 0x32, .device = 0x44, .view = 0x62, .generation = 2};
  auto window_a_new = window_a;
  ++window_a_new.generation;
  opti::internal::state.configured_native_outputs.emplace(handle, window_a);
  if (!opti::internal::NativeOwnsOutputLocked(window_a)) return 18;
  if (opti::internal::NativeOwnsOutputLocked(window_b) || opti::internal::NativeOwnsOutputLocked(window_a_new)) return 19;
  auto pending = std::make_shared<opti::internal::Owner>();
  pending->access = {.output = window_a_new, .source_owner = 9, .source_generation = 2,
                     .context = 24, .epoch = 3, .backbuffer = 52, .attempt = 90};
  pending->pending_slot = 0;
  pending->pending_attempt = 90;
  opti::internal::state.owner = pending;
  auto older = pending->access;
  older.epoch = 2;
  opti::Finish(older, S_OK);
  older = pending->access;
  --older.attempt;
  opti::Finish(older, S_OK);
  if (pending->pending_slot != 0 || pending->pending_attempt != 90) return 20;
  opti::internal::RetireOwner(9);
  if (!pending->retired || pending->pending_slot != 0 || opti::internal::state.owner != pending) return 21;
  pending->pending_slot = UINT32_MAX;
  opti::internal::RetireOwner(9);
  if (opti::internal::state.owner != nullptr) return 22;
  const auto app = renodx::addons::dlss5::output_framerate::OutputIdentity{
      .swapchain = 0x55, .device = 0x44, .generation = 9};
  xefg::ExternalSourceFrame pair{.application_output = app, .application_registration = app,
      .backbuffer = pending->access.backbuffer, .application_sequence = 6,
      .sdk = pending->access.Identity(), .sdk_output = pending->access.output, .queue = pending->access.queue};
  if (app == window_a_new || !pair.Matches(pending->access, app, 6)) return 23;
  auto wrong_source = pending->access;
  ++wrong_source.source_generation;
  if (pair.Matches(wrong_source, app, 6) || pair.Matches(pending->access, app, 7)
      || pair.Matches(pending->access, window_a_new, 6)) return 24;
  if (!pair.Consume() || pair.Consume()) return 30;
  auto next_application = pair;
  ++next_application.application_sequence;
  next_application.consumed = false;
  if (!next_application.Consume()) return 31;
  const auto& physical = pending->access;
  auto observed_source = std::make_shared<xefg::internal::BridgeSourceSwapchain>();
  observed_source->generation = physical.source_generation;
  auto observed_context = std::make_shared<xefg::internal::Context>();
  observed_context->output_identity = physical.output;
  observed_context->epoch = physical.epoch;
  observed_context->enabled = true;
  const auto context_handle = reinterpret_cast<void*>(physical.context);
  xefg::internal::state.bridge_swapchains.emplace(physical.source_owner, observed_source);
  xefg::internal::state.contexts.emplace(context_handle, observed_context);
  if (xefg::SourceTemporalFeedReady(physical) || !xefg::SourceTemporalOutputActive(physical)) return 32;
  if (xefg::ReadExternalOwner(physical.output, physical) != xefg::ObservedOwner::UNATTRIBUTED) return 34;
  observed_context->opti_init_origin = true;
  if (xefg::ReadExternalOwner(physical.output, physical) != xefg::ObservedOwner::OPTI) return 35;
  if (xefg::ReadExternalOwner(window_b, physical) != xefg::ObservedOwner::NONE) return 36;
  if (!panel::IsExternalOwner(panel::Owner::EXTERNAL_XEFG)
      || panel::IsExternalOwner(panel::Owner::NEXUS_XEFG)) return 37;
  ++observed_context->epoch;
  if (xefg::SourceTemporalOutputActive(physical)) return 33;
  xefg::internal::state.contexts.erase(context_handle);
  xefg::internal::state.bridge_swapchains.erase(physical.source_owner);
  if (!pending->access.SameSdkGeneration(pending->access)) return 25;
  auto new_sdk = pending->access;
  ++new_sdk.epoch;
  if (pending->access.SameSdkGeneration(new_sdk)) return 26;
  xefg::internal::BridgeSourceSwapchain registration;
  if (!registration.AcceptTemporalObservation(51, true)) return 27;
  if (registration.AcceptTemporalObservation(50, true)
      || registration.AcceptTemporalObservation(52, false) || registration.temporal_observed_attempt != 51) return 28;
  if (!registration.AcceptTemporalObservation(52, true)) return 29;
  opti::internal::state.configured_native_outputs.clear();
  opti::internal::state.query = QueryInput;
  opti::internal::state.installed = true;
  opti::internal::state.backend = library;
  opti::internal::state.real[2] = reinterpret_cast<void*>(&ConfigureStock);
  input_reply = {.total = 32768, .aliasable = 32768};
  auto stock_ready = physical;
  stock_ready.queue = reinterpret_cast<ID3D12CommandQueue*>(uintptr_t{1});
  if (!opti::UsesPublicFfxInput() || opti::Ready(stock_ready)) return 38; // query does not authorize SaveXeFG Create.
  auto stock = std::make_shared<opti::internal::Owner>();
  stock->generator = handle;
  stock->destroy = DestroyVendor;
  stock->release_revoked = ReleaseRevoked;
  stock->pending_slot = 0;
  stock->pending_attempt = 41;
  pending_stock = stock.get();
  opti::internal::state.owner = stock;
  const opti::internal::ConfigureEffect native_config{
      .header = {.type = opti::internal::CONFIGURE_EFFECT}};
  {
    const std::unique_lock source_owner_busy(stock->mutex);
    opti::internal::OwnCall nested(stock.get());
    // The real callsite is the app exe, not the companion, despite TLS.
    if (opti::internal::ObserveConfigure(&handle, &native_config.header) != 0
        || !stock->effect_revoked.load() || stock->pending_slot != 0) return 39;
  }
  stock->pending_slot = UINT32_MAX;
  if (!opti::internal::RetireOwner(0)) return 40;
  pending_stock = nullptr;
  stock.reset();
  if (native_stock_calls != 1 || local_releases != 1 || vendor_destroys != 0) return 40;
  opti::internal::state.real[3] = reinterpret_cast<void*>(&DispatchStock);
  const auto [effect_entry, inserted] = opti::internal::observed_effects.try_emplace(
      handle, opti::internal::EffectBinding{.lifetime = 7,
                                           .device = window_a.device,
                                           .swapchain = window_a.swapchain,
                                           .configured_frame = 52,
                                           .last_prepare = 50});
  auto& effect = effect_entry->second;
  if (!inserted) return 55;
  char native_depth = 0, native_motion = 0;
  const auto forward_prepare = [&](uint64_t frame_id, bool has_motion, uint32_t result) {
    const ffxDispatchDescFrameGenerationPrepare prepare{
        .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE},
        .frameID = frame_id,
        .renderSize = {640, 360},
        .motionVectorScale = {640.f, 360.f},
        .frameTimeDelta = 16.67f,
        .depth = {.resource = &native_depth},
        .motionVectors = {.resource = (has_motion ? &native_motion : nullptr)}};
    decltype(prepare_forwarding.bytes) original;
    std::memcpy(original.data(), &prepare, original.size());
    prepare_forwarding = {.result = result};
    const auto* description = reinterpret_cast<const opti::internal::Header*>(&prepare.header);
    return opti::internal::ObserveDispatch(&handle, description) == result
           && prepare_forwarding.calls == 1 && prepare_forwarding.context == &handle
           && prepare_forwarding.description == description
           && prepare_forwarding.bytes == original
           && std::memcmp(original.data(), &prepare, sizeof(prepare)) == 0;
  };
  // A late native Prepare is still forwarded, but must not spend the current
  // Configure ticket or make missing guides a request for Nexus data.
  if (!forward_prepare(51, false, 23) || effect.configured_frame != 52
      || effect.last_prepare != 50 || opti::Ready(stock_ready)) return 48;
  if (!forward_prepare(52, true, 0) || effect.configured_frame || effect.last_prepare != 52) return 49;
  if (!forward_prepare(52, false, 0) || effect.configured_frame || effect.last_prepare != 52) return 50;

  effect.configured_frame = 53;
  if (!forward_prepare(54, true, 0) || effect.configured_frame || effect.last_prepare != 54) return 51;
  effect.configured_frame = 54;
  if (effect.BeginPrepare(54) != 0 || effect.configured_frame) return 52;

  // The stock zero-ID reset still clears the ticket and allows a new sequence.
  effect.configured_frame = 55;
  if (!forward_prepare(0, false, 0) || effect.configured_frame || effect.last_prepare != 0) return 53;
  effect.configured_frame = 1;
  if (effect.BeginPrepare(1) != window_a.swapchain || effect.BeginPrepare(1) != 0) return 56;
  opti::internal::observed_effects.erase(handle);
  if (opti::internal::state.owner != nullptr || vendor_destroys != 0 || local_releases != 1) return 54;

  static struct FenceMock final : ID3D12Fence {
    uint64_t completed = 2;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
    UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return completed; }
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Signal(UINT64) override { return E_NOTIMPL; }
  } fence;
  static struct QueueMock final : ID3D12CommandQueue {
    ID3D12Fence* expected_fence = nullptr;
    bool accept = false;
    uint64_t enqueued = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
        const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*,
        const UINT*, D3D12_TILE_MAPPING_FLAGS) override {}
    void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
        ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*,
        D3D12_TILE_MAPPING_FLAGS) override {}
    void STDMETHODCALLTYPE ExecuteCommandLists(UINT, ID3D12CommandList* const*) override {}
    void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
    void STDMETHODCALLTYPE EndEvent() override {}
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* target, UINT64 value) override {
      if (!accept || target != expected_fence) return E_FAIL;
      enqueued = value;
      return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence*, UINT64) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return E_NOTIMPL; }
    D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return {}; }
  } queue;
  queue.expected_fence = &fence;
  auto unfenced = std::make_shared<opti::internal::Owner>();
  unfenced->access.source_owner = 10;
  unfenced->queue = &queue;
  unfenced->fence = &fence;
  unfenced->pending_slot = 0;
  unfenced->signaled = 2;
  unfenced->generator = handle;
  unfenced->destroy = DestroyVendor;
  unfenced->release_revoked = ReleaseRevoked;
  unfenced->CompleteTail(E_FAIL, 3);
  unfenced->pending_slot = UINT32_MAX;
  opti::internal::state.owner = unfenced;
  opti::Stop();
  if (!unfenced->retired || unfenced->unfenced_tail != 3 || unfenced->signaled != 2
      || opti::UsesPublicFfxInput() || opti::internal::state.owner != unfenced) return 41;
  pending_stock = unfenced.get();
  if (opti::internal::ObserveConfigure(&handle, &native_config.header) != 0
      || !unfenced->effect_revoked.load() || opti::internal::state.owner != unfenced) return 42;
  pending_stock = nullptr;
  queue.accept = true;
  if (opti::internal::RetireOwner(10) || queue.enqueued != 3 || unfenced->unfenced_tail != 0
      || unfenced->signaled != 3 || opti::internal::state.owner != unfenced
      || local_releases != 1 || vendor_destroys != 0) return 43;
  fence.completed = 3;
  if (!opti::internal::RetireOwner(10) || opti::internal::state.owner != nullptr
      || local_releases != 2 || vendor_destroys != 0) return 44;
  unfenced.reset();
  if (local_releases != 2 || vendor_destroys != 0) return 45;

  // A late Finish reference can outlive removal. End A's vendor authority
  // before its state slot vanishes or B begins, not at reference destruction.
  auto late = std::make_shared<opti::internal::Owner>();
  late->generator = handle;
  late->destroy = DestroyVendor;
  late->release_revoked = ReleaseRevoked;
  opti::internal::state.owner = late;
  if (!opti::internal::RetireOwner(0) || opti::internal::state.owner != nullptr
      || vendor_destroys != 1 || late->generator != nullptr) return 46;
  opti::internal::RevokeBeforeNativeStockEffect();
  late.reset();
  if (vendor_destroys != 1 || local_releases != 2) return 47;
#if defined(NR_NEXUS_DEV_CONTROL)
  constexpr uint32_t dev = 1;
#else
  constexpr uint32_t dev = 0;
#endif
  std::cout << "PASS temporal opti ffx evidence=CPU+MOCK cases=51 dev=" << dev << '\n';
  return 0;
}
