/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

#include "standalone_xefg_handoff_cases.hpp"

namespace standalone_xefg_sdk_relay_cases {
namespace handoff = standalone_xefg_handoff_cases;
namespace sdk = handoff::sdk;
namespace staged = handoff::backend::standalone_xefg_output;
using handoff::ComPtr;
using handoff::Output;

struct Fixture : handoff::Fixture {
  static constexpr UINT PHYSICAL_LATENCY = 2;

  struct PhysicalCall {
    UINT interval;
    UINT flags;
    Output output;
    bool present1;
    bool operator==(const PhysicalCall&) const = default;
  };

  HRESULT Receive(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, bool present1) {
    Output output = Output::BASE;
    if (parameters != nullptr && parameters->DirtyRectsCount == 1 && parameters->pDirtyRects != nullptr) {
      output = static_cast<Output>(parameters->pDirtyRects[0].left);
    }
    {
      std::lock_guard lock(calls_mutex);
      if (call_count >= calls.size()) return E_UNEXPECTED;
      calls[call_count++] = {interval, flags, output, present1};
      if ((flags & DXGI_PRESENT_TEST) != 0) return DXGI_STATUS_OCCLUDED;
      if (output == Output::NEW_SDK_BASE && next_base_busy) {
        next_base_busy = false;
        return DXGI_ERROR_WAS_STILL_DRAWING;
      }
    }
    return RecordPhysical(interval, flags, output);
  }

  std::size_t CallCount() {
    std::lock_guard lock(calls_mutex);
    return call_count;
  }

  std::mutex calls_mutex;
  std::array<PhysicalCall, 5> calls{};
  std::size_t call_count = 0;
  bool next_base_busy = true;
  UINT physical_latency = PHYSICAL_LATENCY;
  UINT physical_latency_sets = 0;
  UINT physical_latency_gets = 0;
  UINT physical_latency_waitables = 0;
  UINT windowed_calls = 0;
  std::atomic_uint physical_lookups = 0;
  ComPtr<ID3D12CommandQueue> sdk_application_queue;
};

template <typename Check>
void RunOwnedSources(const Check& check, bool fifth_is_base, std::optional<HRESULT> resize_result = {},
                     bool with_identity = false) {
  const auto require = [&](bool passed, const char* message) {
    check(passed, message);
    return passed;
  };
  namespace direct = sdk::sdk_direct;
  using direct::internal::Role;
  Fixture fixture;
  handoff::Fixture::active = &fixture;
  fixture.simulate_interpolation = true;
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  if (!require(SUCCEEDED(fixture.InitializeFixture(description))
                 && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&queue, IID_PPV_ARGS(&fixture.generation_queue))),
             "source-owned relay initializes WARP")) return;
  fixture.proxy.Set(9, +[](handoff::cases::Mock::Com* object, UINT index, REFIID iid, void** buffer) -> HRESULT {
    auto& fixture = static_cast<Fixture&>(handoff::Fixture::Get(object));
    ++fixture.physical_lookups;
    return fixture.backbuffers.at(index)->QueryInterface(iid, buffer);
  });
  fixture.proxy.Set(10, +[](handoff::cases::Mock::Com* object, BOOL enabled, IDXGIOutput* target) -> HRESULT {
    auto& fixture = static_cast<Fixture&>(handoff::Fixture::Get(object));
    if (enabled || target != nullptr) return E_UNEXPECTED;
    ++fixture.windowed_calls;
    return DXGI_STATUS_MODE_CHANGE_IN_PROGRESS;
  });
  const auto window = reinterpret_cast<HWND>(static_cast<handoff::Fixture*>(&fixture));
  auto physical = std::make_shared<staged::PhysicalOutput>(true);
  const int sdk_writer = 0;
  auto timing = std::make_shared<staged::Timing>(
      fixture.application_queue.Get(), physical, true, 1, nullptr, false, &sdk_writer, false, true);
  ComPtr<staged::Factory> factory;
  factory.Attach(new staged::Factory(window, fixture.factory.Get(), nullptr, fixture.graphics_device.Get(),
      &handoff::Fixture::CreatePhysical, &staged::SwapChain::Wrap,
      timing, nullptr, false, physical, true, true, true));
  ComPtr<IDXGISwapChain1> relay;
  if (!require(factory->CreateSwapChainForHwnd(fixture.generation_queue.Get(), window, &description, nullptr, nullptr, &relay)
                 == S_OK && timing->presenter != nullptr && factory->NativeProducer() == fixture.generation_queue.Get()
                 && fixture.creations == 1 && physical->DisplayQueue() != fixture.generation_queue.Get()
                 && physical->DisplayQueue() != fixture.application_queue.Get(),
             "cold source-owned relay creates an independent display queue and one physical chain")) return;
  auto* const receiver = timing->presenter;
  const auto host_timing = std::make_shared<staged::Timing>(fixture.application_queue.Get(), physical, false);
  ComPtr<IDXGISwapChain1> host;
  if (!require(staged::SwapChain::Wrap(physical->Chain(), fixture.factory.Get(), fixture.application_queue.Get(),
                                        physical->DisplayQueue(), host_timing.get(), &host) == S_OK,
             "host B uses separate slots on the same physical chain")) return;

  // Pause interpolation on the second B. Without a temporal ticket the
  // frontend supplies buffer generation 2 instead of temporal epoch 1.
  using handoff::backend::ApplicationFrameIdentityDxgi;
  const auto application = [&](uint64_t attempt) {
    return with_identity ? ApplicationFrameIdentityDxgi{2, attempt} : ApplicationFrameIdentityDxgi{};
  };
  const uint64_t paused_epoch = with_identity ? 2 : 1;
  const auto make_base = [&](uint64_t sequence) {
    staged::BaseFrame result{.ready_fence = fixture.application_progress, .ready_value = sequence,
        .source_sequence = sequence, .color_version = 1,
        .physical = std::make_shared<sdk::PhysicalGroup>(sequence == 2 ? paused_epoch : 1, sequence, 1,
                                                       16u + static_cast<uint32_t>(sequence), 4)};
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const auto desc = fixture.backbuffers.front()->GetDesc();
    if (FAILED(fixture.graphics_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&result.image)))
        || FAILED(fixture.app_marker.Begin(fixture.graphics_device.Get()))) return staged::BaseFrame{};
    fixture.app_marker.Paint(fixture.graphics_device.Get(), result.image.Get(),
                             fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), static_cast<UINT>(160 + sequence));
    if (FAILED(fixture.app_marker.Submit(fixture.application_queue.Get()))
        || FAILED(fixture.application_queue->Signal(result.ready_fence.Get(), sequence))) return staged::BaseFrame{};
    return result;
  };
  const auto emit = [&](const direct::RelaySource& source, Role role, UINT position, UINT outputs) {
    direct::internal::RelayPresentScope scope(nullptr, receiver,
        {.generation = 1, .batch = source.sequence, .role = role, .source = source, .position = position, .outputs = outputs});
    return fixture.AdmitTagged(role == Role::BASE ? Output::OLD_SDK_BASE : Output::OLD_INTERPOLATION, 0, 0, relay.Get());
  };
  const direct::RelaySource first{.epoch = 1, .sequence = 1, .present_id = 17};
  const auto first_base = make_base(1);
  if (!require(receiver->RegisterRelaySource(first, first_base, application(1)) == S_OK
                 && emit(first, Role::FIRST, 0, 4) == S_OK && emit(first, Role::EXTRA, 1, 4) == S_OK
                 && emit(first, Role::EXTRA, 2, 4) == S_OK && emit(first, Role::BASE, 3, 4) == S_OK,
             "the first source claims exactly three I and one B")) return;
  receiver->FinishRelaySource(first, S_OK);
  const auto first_delivery = first_base.physical->Read();
  check(first_delivery.mask == 15 && first_delivery.phases[1].entered > 0
            && first_delivery.phases[1].entered <= first_delivery.phases[1].returned
            && first_delivery.phases[3].returned <= first_delivery.phases[0].entered
            && first_delivery.phases[1].returned <= first_delivery.phases[2].returned
            && first_delivery.phases[2].returned <= first_delivery.phases[3].returned
            && first_delivery.phases[3].returned <= first_delivery.phases[0].returned,
        "the group receipt contains the real ordered I1, I2, I3 and B acceptances");
  ComPtr<ID3D12Fence> held_display_read;
  const auto unblock_display = [&held_display_read](void*) {
    if (held_display_read != nullptr) {
      held_display_read->Signal(1);
    }
  };
  std::unique_ptr<void, decltype(unblock_display)> display_guard(&fixture, unblock_display);
  if (!fifth_is_base) {
    if (!require(SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 1))
                     && handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == 1; })
                     && receiver->SetMaximumFrameLatency(1) == S_OK
                     && SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                            IID_PPV_ARGS(&held_display_read)))
                     && SUCCEEDED(fixture.display_queue->Wait(held_display_read.Get(), 1)),
                 "hold the next old relay read and exhaust its virtual capacity")) return;
  }
  const direct::RelaySource second{.epoch = paused_epoch, .sequence = 2, .present_id = 18};
  const auto old_base = make_base(2);
  if (with_identity) {
    check(receiver->RegisterRelaySource(second, old_base, {1, 9}) == DXGI_ERROR_INVALID_CALL
              && receiver->RegisterRelaySource(second, old_base, application(1)) == DXGI_ERROR_INVALID_CALL
              && receiver->RegisterRelaySource(second, old_base) == DXGI_ERROR_INVALID_CALL
              && receiver->RegisterRelaySource(second, old_base, {2, 0}) == E_INVALIDARG,
          "a new logical source cannot reuse an application attempt, rewind its generation or discard its identity");
  } else {
    check(receiver->RegisterRelaySource({.epoch = 0, .sequence = 2, .present_id = 18}, old_base) == DXGI_ERROR_INVALID_CALL
              && receiver->RegisterRelaySource({.epoch = 1, .sequence = 1, .present_id = 18}, first_base) == DXGI_ERROR_INVALID_CALL
              && receiver->RegisterRelaySource(second, old_base, {2, 2}) == DXGI_ERROR_INVALID_CALL,
          "a legacy receiver rejects stale logical sources and cannot switch clocks midstream");
  }
  if (!require(receiver->RegisterRelaySource(second, old_base, application(2)) == S_OK
                 && emit(second, fifth_is_base ? Role::BASE : Role::FIRST, 0, fifth_is_base ? 1 : 4) == S_OK
                 && receiver->SubmittedSequence() == 5,
             "the same five physical acceptances can end at either B or I1")) return;
  receiver->FinishRelaySource(second, S_OK);
  check(old_base.physical->Read().mask == (fifth_is_base ? 1u : 2u),
        "an SDK success with the same count does not affirm a still-unpaid physical B");
  check(receiver->RetainsRelayBase(old_base.image.Get()) != fifth_is_base
            && receiver->HasOwedRelayBase() != fifth_is_base,
        "only an unpaid B keeps its snapshot reserved after the SDK application result");
  {
    auto submission = physical->LockSubmission();
    std::atomic_bool checked = false;
    bool retained = false;
    std::jthread reader([&] {
      retained = receiver->RetainsRelayBase(old_base.image.Get());
      checked.store(true, std::memory_order_release);
    });
    const auto completed = handoff::Await([&] { return checked.load(std::memory_order_acquire); });
    submission.unlock();
    reader.join();
    check(completed && retained != fifth_is_base && physical->CanPresent(&sdk_writer),
          "ingress can check whether a B snapshot is still borrowed while physical Present owns submission");
  }
  check(host->SetFullscreenState(FALSE, nullptr) == DXGI_ERROR_INVALID_CALL && fixture.windowed_calls == 0
            && relay->SetFullscreenState(FALSE, nullptr) == DXGI_STATUS_MODE_CHANGE_IN_PROGRESS && fixture.windowed_calls == 1
            && receiver->HasOwedRelayBase() != fifth_is_base && physical->CanPresent(&sdk_writer),
        "repeated windowed control preserves the current writer, outstanding B and native result");

  if (fifth_is_base) {
    staged::BaseFrame no_retry;
    check(!receiver->RetireRelayTo(host_timing->presenter, &no_retry) && physical->CanPresent(&sdk_writer)
              && !physical->CanPresent(host_timing->presenter),
          "a handoff with no matching retry leaves the original physical writer in place");
  }
  const direct::RelaySource third{.epoch = 1, .sequence = 3, .present_id = 19};
  const auto retry_base = make_base(3);
  if (!require(receiver->RegisterRelaySource(third, retry_base, application(3)) == S_OK,
               "the resumed temporal source follows the paused B in application order")) return;
  const auto before_rejected = fixture.physical_lookups.load();
  check(relay->Present(0, 0) == DXGI_ERROR_WAS_STILL_DRAWING && fixture.physical_lookups == before_rejected,
        "a callback without a recognized source and role cannot acquire a physical buffer");
  if (fifth_is_base) {
    if (!require(emit(third, Role::BASE, 0, 1) == S_OK,
                 "after the refused handoff the old writer still physically accepts the next B")) return;
  } else {
    direct::internal::RelayPresentScope scope(nullptr, receiver,
        {.generation = 1, .batch = third.sequence, .role = Role::BASE, .source = third, .position = 0, .outputs = 1});
    check(fixture.AdmitTagged(Output::OLD_SDK_BASE, 0, DXGI_PRESENT_DO_NOT_WAIT, relay.Get())
              == DXGI_ERROR_WAS_STILL_DRAWING && fixture.physical_lookups == before_rejected,
          "a younger B cannot overtake the older source's still unpaid B");
  }
  receiver->FinishRelaySource(third, DXGI_ERROR_WAS_STILL_DRAWING);
  if (fifth_is_base) {
    if (with_identity) {
      check(receiver->RegisterRelaySource(third, retry_base, application(4)) == DXGI_ERROR_INVALID_CALL,
            "a different application cannot reclaim the physical B of a pending retry");
    }
    check(receiver->RegisterRelaySource(third, retry_base, application(3)) == S_FALSE,
          "the same retry may acknowledge its already accepted physical B without a second submit");
  }

  if (resize_result.has_value()) {
    check(receiver->RetainAcceptedRelayRetry(third) != nullptr && receiver->RetainAcceptedRelayRetry(second) == nullptr,
          "the live relay preserves only the exactly accepted application retry");
  }
  const auto unblock = [](ID3D12Fence* fence) { fence->Signal(1); };
  const std::unique_ptr<ID3D12Fence, decltype(unblock)> hold(fixture.block_old.Get(), unblock);
  if (!require(SUCCEEDED(fixture.generation_queue->Wait(hold.get(), 1))
                 && SUCCEEDED(fixture.generation_queue->Signal(fixture.old_progress.Get(), 1)),
             "retirement is held only on the old producer queue")) return;
  staged::BaseFrame retry;
  auto* const host_writer = host_timing->presenter;
  if (fifth_is_base) {
    std::atomic_bool finished = false;
    bool moved = false;
    auto submission = physical->LockSubmission();
    std::jthread attempt([&] {
      moved = receiver->RetireRelayTo(host_writer, &retry, nullptr, true);
      finished.store(true, std::memory_order_release);
    });
    const bool returned = handoff::Await([&] { return finished.load(std::memory_order_acquire); });
    submission.unlock();
    attempt.join();
    if (!require(returned && !moved && physical->CanPresent(&sdk_writer) && retry.image == nullptr,
                 "DO_NOT_WAIT leaves the old relay and retry intact while its submission lock is busy")) return;
  }
  std::atomic_bool callback_entered = false;
  std::atomic<HRESULT> callback_result = E_PENDING;
  std::jthread callback;
  if (!fifth_is_base) {
    const std::unique_ptr<void, decltype(&CloseHandle)> capacity(
        static_cast<IDXGISwapChain2*>(receiver)->GetFrameLatencyWaitableObject(), &CloseHandle);
    check(capacity != nullptr && WaitForSingleObject(capacity.get(), 0) == WAIT_TIMEOUT,
          "the old relay slot is still busy before the blocking callback");
    callback = std::jthread([&] {
      callback_entered.store(true);
      callback_result.store(emit(second, Role::EXTRA, 1, 4));
    });
    const bool callback_started = handoff::Await([&] { return callback_entered.load(); });
    const auto completed_while_held = WaitForSingleObject(callback.native_handle(), 12);
    check(callback_started && completed_while_held == WAIT_TIMEOUT && callback_result == E_PENDING,
          "the old callback cannot proceed while its virtual slot is busy");
  }
  const bool transferred = receiver->RetireRelayTo(host_writer, &retry, nullptr, fifth_is_base);
  if (!fifth_is_base) {
    check(handoff::Await([&] { return callback_result.load() != E_PENDING; })
              && callback_result == DXGI_ERROR_WAS_STILL_DRAWING && held_display_read->GetCompletedValue() == 0,
          "writer transfer cancels the old blocking callback before its copy fence can retire");
    display_guard.reset();
    callback.join();
  }
  if (!require(transferred && retry.PhysicallyAccepted() == fifth_is_base,
             "handoff transfers the exact physical receipt of the unretired application retry")) return;
  if (with_identity) {
    check(receiver->RegisterRelaySource(third, retry_base, application(3)) == DXGI_ERROR_INVALID_CALL,
          "the retired receiver cannot reclaim the application acknowledgement transferred to its host");
  }
  if (resize_result.has_value()) {
    if (!require(SUCCEEDED(hold->Signal(1))
                     && handoff::Await([&] { return fixture.old_progress->GetCompletedValue() == 1; }),
                 "retire the old producer before the resize experiment")) return;
    relay.Reset();
    factory.Reset();
    fixture.next_sdk_resize = *resize_result;
    fixture.proxy.Set(13, +[](handoff::cases::Mock::Com* object, UINT count, UINT width, UINT height,
                               DXGI_FORMAT format, UINT flags) -> HRESULT {
      auto& fixture = static_cast<Fixture&>(handoff::Fixture::Get(object));
      ++fixture.physical_resizes;
      const auto next = std::exchange(fixture.next_sdk_resize, S_OK);
      if (FAILED(next)) return next;
      if (count != fixture.backbuffers.size()) return DXGI_ERROR_INVALID_CALL;
      fixture.physical_desc.Width = width;
      fixture.physical_desc.Height = height;
      fixture.physical_desc.Format = format;
      fixture.physical_desc.Flags = flags;
      return fixture.AllocateBackbuffers();
    });

    namespace adapter = handoff::adapter;
    namespace backend = handoff::backend;
    adapter::Owner owner;
    owner.window.reset();
    owner.handoff = std::make_unique<adapter::Handoff>();
    auto& state = *owner.handoff;
    state.setup = {.description = description, .retained_output = physical, .managed_dx11_bridge = true};
    state.base = host_writer;
    state.base_active = true;
    state.replacement = std::make_unique<sdk::Window>();
    state.retry_base = std::move(retry);
    owner.pending = true;
    owner.retry_interval = state.retry_base.interval;
    owner.retry_flags = state.retry_base.flags;
    owner.receipt = {.source_epoch = third.epoch, .source_sequence = third.sequence, .color_version = 1};

    const auto before = fixture.presented.load();
    const auto begin = adapter::BeginResizeChecked(&owner, true);
    if (!require(SUCCEEDED(begin) && fixture.physical_resizes == 0, "begin a real resize while the acknowledged application retry is pending")) return;
    const auto actual = adapter::ResizeBuffers(&owner, description.BufferCount, 40, 40, description.Format, description.Flags);
    const auto end = adapter::EndResize(&owner, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    std::printf("resize begin=0x%08lx physical=0x%08lx calls=%u end=%d\n", static_cast<unsigned long>(begin), static_cast<unsigned long>(actual), fixture.physical_resizes, static_cast<int>(end));
    if (!require(actual == *resize_result && fixture.physical_resizes == 1
                     && end == backend::WindowResult::READY
                     && physical->CanPresent(host_writer) && fixture.creations == 1,
                 "the physical resize result flows through the real managed owner transaction")) return;

    if (FAILED(actual)) {
      backend::WindowReceiptDx12 app;
      const auto result = adapter::Present(&owner, 0, 0, &app);
      if (!require(SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 3))
                       && handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == 3; }),
                   "retire the post-failure retry display work")) return;
      const bool duplicate = handoff::Await([&] { return fixture.presented.load() > before; }, std::chrono::milliseconds(75));
      std::printf("failed-resize retry status=0x%08lx, source=%llu, before=%u, after=%u, app=%llu\n",
                  static_cast<unsigned long>(result), static_cast<unsigned long long>(app.source_sequence),
                  before, fixture.presented.load(), static_cast<unsigned long long>(owner.status.accepted_app_presents));
      check(result == S_OK && !duplicate && app.source_epoch == third.epoch && app.source_sequence == third.sequence
                && owner.status.accepted_app_presents == 1 && owner.status.last_source_sequence == third.sequence && !owner.pending,
            "failed physical Resize retains the original app acknowledgement and never resubmits its accepted B");
    } else {
      const auto prepared = backend::WindowFrameDx12{.source_epoch = third.epoch + 1, .source_sequence = 1, .color_version = 2};
      backend::WindowReceiptDx12 app;
      check(!owner.pending && adapter::Prepare(&owner, &prepared, &app) == backend::WindowResult::DISABLED
                && app.source_epoch == prepared.source_epoch && app.source_sequence == prepared.source_sequence
                && app.color_version == prepared.color_version && fixture.presented == before,
            "successful Resize discards the old ticket and permits a fresh source without an application retry");
    }
    return;
  }

  const auto before_late = fixture.physical_lookups.load();
  if (fifth_is_base) {
    check(emit(second, Role::BASE, 0, 1) != S_OK && fixture.physical_lookups == before_late,
          "the retired writer cannot even inspect a physical backbuffer");
  } else {
    check(emit(second, Role::EXTRA, 1, 4) != S_OK, "a late old interpolation cannot enter the host's chain");
    if (!require(host_writer->PresentRetainedBase(retry) == S_OK, "the host retries B3 after recovering B2")) return;
    const auto after_retry = fixture.presented.load();
    check(retry.PhysicallyAccepted() && host_writer->PresentRetainedBase(retry) == S_OK
              && fixture.presented == after_retry,
          "the host re-acknowledges its accepted retry without copying or presenting it again");
  }
  const auto next_base = make_base(4);
  if (!require(host_writer->PresentRetainedBase(next_base) == S_OK
                 && SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), 2))
                 && handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == 2; }),
             "the host presents and its reads retire while the old producer and relay reference remain held")) return;
  const auto restored = old_base.physical->Read();
  check(restored.mask == (fifth_is_base ? 1u : 3u) && retry_base.physical->Read().mask == 1u
            && (fifth_is_base || restored.phases[0].returned > restored.phases[1].returned),
        "writer handoff finishes the original physical B without replaying a missing I");
  const UINT last = (fifth_is_base ? 6u : 7u);
  check(fixture.presented == last + 1 && fixture.old_progress->GetCompletedValue() == 0 && fixture.creations == 1,
        "the host fills only unpaid old frames and never creates a second physical chain");
  void* mapped = nullptr;
  const D3D12_RANGE range{5 * Fixture::MARKER_STRIDE, (last + 1) * Fixture::MARKER_STRIDE};
  if (!require(SUCCEEDED(fixture.readback_markers->Map(0, &range, &mapped)), "map the host's accepted physical pixels")) return;
  const auto* pixels = static_cast<const uint8_t*>(mapped);
  check(pixels[last * Fixture::MARKER_STRIDE] == 164
            && (fifth_is_base || (pixels[5 * Fixture::MARKER_STRIDE] == 162 && pixels[6 * Fixture::MARKER_STRIDE] == 163)),
        "the host copies the old B pixels in source order before the next B");
  const D3D12_RANGE unwritten{};
  fixture.readback_markers->Unmap(0, &unwritten);
}

enum class HostBaseCase { NONE, RESIZE_WHILE_QUEUED, RETRY_WHILE_REPLACEMENT_READY };

template <typename Check>
void RunResizeDuringReplacementInitialization(const Check& check, bool fail_physical = false, bool timeout_case = false,
                                              HostBaseCase host_base_case = HostBaseCase::NONE) {
  namespace adapter = handoff::adapter;
  namespace backend = handoff::backend;
  using Mock = handoff::cases::Mock;
  constexpr DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
      .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  const auto require = [&](bool passed, const char* message) {
    check(passed, message);
    return passed;
  };

  struct Observation {
    adapter::Owner* owner = nullptr;
    std::atomic_bool entered{false};
    std::atomic_bool release{false};
    std::atomic_bool reentered{false};
    std::atomic<xefg_swapchain_result_t> result{XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED};
    decltype(sdk::Runtime::xefgSwapChainD3D12GetInitializationParameters) readback = nullptr;
  };
  struct ResizeFixture : Fixture {
    Observation observation;
  } fixture;
  handoff::Fixture::active = &fixture;
  if (!require(SUCCEEDED(fixture.InitializeFixture(description)), "WARP software adapter initializes")) return;
  const auto destroy_window = [](HWND hwnd) { DestroyWindow(hwnd); };
  const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(destroy_window)> window(
      CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"DX11 retained native resize", WS_POPUP,
                      0, 0, 32, 32, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr), destroy_window);
  if (!require(window != nullptr, "create a hidden non-activating HWND for native DXGI")) return;

  constexpr D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> producer, display;
  if (!require(SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&producer)))
                   && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&display))),
               "the retained native display, SDK producer and ingress queues are separate")) return;
  const auto create_physical = +[](IDXGIFactory2* factory, IUnknown* queue, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* restricted,
                                   IDXGISwapChain1** chain) noexcept {
    return factory->CreateSwapChainForHwnd(queue, hwnd, desc, fullscreen, restricted, chain);
  };
  auto physical = std::make_shared<staged::PhysicalOutput>(true);
  {
    ComPtr<staged::Factory> factory;
    factory.Attach(new staged::Factory(window.get(), fixture.factory.Get(), nullptr, fixture.graphics_device.Get(),
        create_physical, nullptr, {}, nullptr, false, physical, true));
    ComPtr<IDXGISwapChain1> created;
    if (!require(factory->CreateSwapChainForHwnd(display.Get(), window.get(), &description, nullptr, nullptr, &created) == S_OK
                     && physical->DisplayQueue() == display.Get(),
                 "create the one real native DXGI chain on the retained display queue")) return;
  }
  auto* const native_chain = physical->Chain();
  const auto timing = std::make_shared<staged::Timing>(fixture.application_queue.Get(), physical, false);
  ComPtr<IDXGISwapChain1> wrapped;
  if (!require(staged::SwapChain::Wrap(native_chain, fixture.factory.Get(), fixture.application_queue.Get(),
                                      display.Get(), timing.get(), &wrapped) == S_OK
                   && physical->ChangeWriter(nullptr, timing->presenter),
               "the host owns the physical writer before the new receiver is prepared")) return;

  // A controllable CPU fence keeps the production old Window's real Drain
  // path blocked without involving the native display or application queue.
  struct Old : Mock {
    std::atomic_uint64_t completed_value{0};
    std::atomic<HANDLE> completion{nullptr};
  } old;
  old.fence.Set(8, +[](Mock::Com* self) -> UINT64 {
    return static_cast<Old*>(self->mock)->completed_value.load();
  });
  old.fence.Set(9, +[](Mock::Com* self, UINT64 value, HANDLE event) -> HRESULT {
    auto& mock = *static_cast<Old*>(self->mock);
    mock.completion.store(event);
    if (mock.completed_value.load() >= value) SetEvent(event);
    return S_OK;
  });

  adapter::Owner owner;
  owner.options = {.resolve = &Mock::Resolve, .context = &old};
  if (!require(old.Initialize(owner.window.get()) == XEFG_SWAPCHAIN_RESULT_SUCCESS, "initialize the old mock SDK window")) return;
  old.auto_complete = false;
  const auto frame = old.Frame(1);
  backend::WindowReceiptDx12 receipt;
  const auto submitted = adapter::Prepare(&owner, &frame, &receipt) == backend::WindowResult::READY
      && adapter::Present(&owner, 0, 0, &receipt) == S_OK && !old.signals.empty();
  if (!require(submitted, "submit work owned by the old SDK fence")) {
    if (!old.signals.empty()) old.completed_value.store(old.signals.back());
    return;
  }
  const auto old_tail = old.signals.back();
  const auto release_old = [&] {
    old.completed_value.store(old_tail);
    if (const auto event = old.completion.load(); event != nullptr) SetEvent(event);
  };
  owner.handoff = std::make_unique<adapter::Handoff>();
  auto& transition = *owner.handoff;
  transition.setup = {.runtime = fixture.runtime, .queue = producer.Get(), .factory = fixture.factory.Get(),
                      .window = window.get(), .description = description, .maximum_interpolations = 1,
                      .create_paced_output = create_physical, .pace_output = false, .retained_output = physical,
                      .managed_handoff = true, .application_queue = fixture.application_queue.Get(), .managed_dx11_bridge = true};
  transition.base = timing->presenter;
  transition.base_active = true;
  transition.replacement = std::move(owner.window);

  auto& observation = fixture.observation;
  observation.owner = &owner;
  observation.readback = fixture.runtime->xefgSwapChainD3D12GetInitializationParameters;
  fixture.runtime->xefgSwapChainD3D12GetInitializationParameters =
      +[](xefg_swapchain_handle_t context, xefg_swapchain_d3d12_init_params_t* parameters) {
        auto& state = static_cast<ResizeFixture*>(handoff::Fixture::active)->observation;
        const auto result = state.readback(context, parameters);
        state.result.store(result);
        state.entered.store(true);
        state.release.wait(false);
        backend::WindowStatusDx12 status{};
        adapter::Query(state.owner, &status);
        state.reentered.store(true);
        return result;
      };
  const auto cleanup = [&](adapter::Owner*) {
    release_old();
    observation.release.store(true);
    observation.release.notify_all();
    if (transition.worker.joinable()) transition.worker.join();
  };
  const std::unique_ptr<adapter::Owner, decltype(cleanup)> finish(&owner, cleanup);
  const auto begin = [&] { return adapter::BeginResizeChecked(&owner, true, true); };
  adapter::StartReplacementLocked(owner, {.interpolations = 1});
  if (!require(handoff::Await([&] { return old.completion.load() != nullptr; })
                   && !observation.entered.load() && !transition.ready.load(),
               "the replacement worker remains in the real old Window::Drain")) return;
  const auto old_begin = begin();
  check(old_begin == DXGI_ERROR_WAS_STILL_DRAWING && old.completed_value.load() == 0,
        "old retirement is immediately busy and leaves the old fence untouched");

  release_old();
  if (!require(handoff::Await([&] { return observation.entered.load(); })
                   && observation.result >= 0 && observation.reentered == false
                   && old.fg_destroys == 1 && old.ll_destroys == 1 && !transition.ready.load()
                   && physical->CanPresent(timing->presenter),
               "old Close finished and only the real retained replacement initialization is still active")) return;

  if (host_base_case != HostBaseCase::NONE) {
    // Hold only physical submission, leaving the production host worker and
    // the SDK initializer independent. The real B must be admitted first.
    auto hold_physical = physical->LockSubmission();
    UINT before = 0;
    UINT held = 0;
    const backend::WindowFrameDx12 frame{.source_epoch = 2, .source_sequence = 2, .color_version = 1};
    backend::WindowReceiptDx12 base_receipt{};
    if (!require(native_chain->GetLastPresentCount(&before) == S_OK
                     && adapter::Prepare(&owner, &frame, &base_receipt) == backend::WindowResult::DISABLED
                     && adapter::Present(&owner, 0, 0, &base_receipt) == S_OK
                     && base_receipt.source_sequence == frame.source_sequence && transition.base_outputs == 1
                     && !transition.HasBaseRetry() && !timing->presenter->CanResizeHostBaseNow()
                     && native_chain->GetLastPresentCount(&held) == S_OK && held == before,
                 "the confirmed host B is admitted and cannot yet reach real DXGI")) return;

    if (host_base_case == HostBaseCase::RETRY_WHILE_REPLACEMENT_READY) {
      constexpr UINT flags = DXGI_PRESENT_DO_NOT_WAIT;
      constexpr sdk::Settings requested{.interpolations = 1};
      auto* const host = timing->presenter;
      const backend::WindowFrameDx12 retry{.source_epoch = 2, .source_sequence = 3, .color_version = 1};
      const auto slot = host->GetCurrentBackBufferIndex();
      if (!require(host->SetMaximumFrameLatency(1) == S_OK
                       && adapter::Prepare(&owner, &retry, &base_receipt) == backend::WindowResult::DISABLED
                       && adapter::Present(&owner, 0, flags, &base_receipt) == DXGI_ERROR_WAS_STILL_DRAWING
                       && base_receipt.source_sequence == retry.source_sequence && transition.base_outputs == 1
                       && host->GetCurrentBackBufferIndex() == slot,
                   "capacity refusal leaves the ordinary host B in the original slot")) return;
      hold_physical.unlock();
      observation.release.store(true);
      observation.release.notify_all();
      if (!require(handoff::Await([&] {
                     return transition.ready.load() && host->CanResizeHostBaseNow()
                         && native_chain->GetLastPresentCount(&held) == S_OK && held == before + 1;
                   }) && transition.result >= 0,
                   "the replacement is ready and the previously queued host B has reached DXGI")) return;
      if (!require(adapter::SelectBase(&owner, requested, flags) && physical->CanPresent(host)
                       && host->GetCurrentBackBufferIndex() == slot,
                   "a ready replacement cannot claim the writer during the ordinary host retry")) return;
      HRESULT retry_result = DXGI_ERROR_WAS_STILL_DRAWING;
      if (!require(handoff::Await([&] {
                     retry_result = adapter::Present(&owner, 0, flags, &base_receipt);
                     return retry_result != DXGI_ERROR_WAS_STILL_DRAWING;
                   }) && retry_result == S_OK && base_receipt.source_epoch == retry.source_epoch
                       && base_receipt.source_sequence == retry.source_sequence && transition.base_outputs == 2,
                   "the unchanged request retires with its original source receipt")) return;
      check(handoff::Await([&] {
              return host->CanResizeHostBaseNow() && native_chain->GetLastPresentCount(&held) == S_OK && held == before + 2;
            }) && !adapter::SelectBase(&owner, requested, flags) && !physical->CanPresent(host)
                && physical->Chain() == native_chain,
            "the original chain receives the retry exactly once before the replacement takes over");
      return;
    }

    std::atomic<HRESULT> begun{E_PENDING};
    HRESULT resized = E_PENDING;
    backend::WindowResult ended = backend::WindowResult::FAILED;
    std::jthread resize([&] {
      begun.store(begin());
      if (FAILED(begun.load())) return;
      resized = adapter::ResizeBuffers(&owner, description.BufferCount, 40, 40, description.Format, description.Flags);
      ended = adapter::EndResize(&owner, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    });
    bool waited = false;
    const bool decided = handoff::Await([&] {
      std::unique_lock lock(owner.mutex, std::try_to_lock);
      if (!lock.owns_lock()) return false;
      waited = transition.waiting_for_resize;
      return waited || begun.load() != E_PENDING;
    }, std::chrono::milliseconds(160));
    const auto before_release = begun.load();
    hold_physical.unlock();

    UINT accepted = 0;
    const bool base_drained = handoff::Await([&] {
      return native_chain->GetLastPresentCount(&accepted) == S_OK && accepted == before + 1
          && timing->presenter->CanResizeHostBaseNow();
    }, std::chrono::milliseconds(160));
    const bool init_still_held = !transition.ready.load() && !observation.reentered.load();
    const bool resize_still_waited = begun.load() == E_PENDING;
    observation.release.store(true);
    observation.release.notify_all();
    if (WaitForSingleObject(resize.native_handle(), 4000) != WAIT_OBJECT_0) {
      std::fprintf(stderr, "replacement or native Resize did not return after release\n");
      std::fflush(stderr);
      TerminateProcess(GetCurrentProcess(), 3);
    }
    resize.join();

    DXGI_SWAP_CHAIN_DESC1 actual{};
    const auto read = native_chain->GetDesc1(&actual);
    std::printf("host B queued: waited=%d early=%#010lx native_count=%u->%u ready_before_init_release=%d "
                "resize_still_waited=%d begin=%#010lx physical=%#010lx end=%d size=%ux%u\n",
                waited, static_cast<unsigned long>(before_release), before, accepted, base_drained, resize_still_waited,
                static_cast<unsigned long>(begun.load()), static_cast<unsigned long>(resized), static_cast<int>(ended),
                actual.Width, actual.Height);
    check(base_drained && init_still_held && transition.base_outputs == 1,
          "the one confirmed B is physically accepted on the original chain before SDK initialization completes");
    check(decided && waited && before_release == E_PENDING && resize_still_waited && begun == S_OK && resized == S_OK
              && ended == backend::WindowResult::READY && read == S_OK && actual.Width == 40 && actual.Height == 40
              && observation.reentered && physical->Chain() == native_chain && physical->CanPresent(timing->presenter),
          "explicit Resize waits across pending host B, then resizes the same native DXGI chain after B and initialization");
    return;
  }


  if (timeout_case) {
    const auto previous_app_presents = owner.status.accepted_app_presents;
    UINT initial_presents = 0;
    UINT accepted_presents = 0;
    if (!require(native_chain->GetLastPresentCount(&initial_presents) == S_OK
                     && native_chain->Present(0, 0) == S_OK
                     && native_chain->GetLastPresentCount(&accepted_presents) == S_OK
                     && accepted_presents == initial_presents + 1,
                 "native DXGI accepts a B before the outer application acknowledgement")) return;
    // The previous SDK's application call returned busy after this physical B.
    constexpr uint64_t epoch = 7;
    constexpr uint64_t pending_source = 8;
    const auto acceptance = std::make_shared<std::atomic_bool>(true);
    transition.retry_base = {.source_sequence = pending_source, .physical_acceptance = acceptance, .color_version = 1};
    owner.pending = true;
    owner.retry_flags = 0;
    owner.receipt = {.source_epoch = epoch, .source_sequence = pending_source, .color_version = 1};

    std::atomic<HRESULT> timed_result{E_PENDING};
    std::atomic<int64_t> elapsed_ms{0};
    std::jthread resize([&] {
      const auto start = std::chrono::steady_clock::now();
      timed_result.store(begin());
      elapsed_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    });
    const auto returned = WaitForSingleObject(resize.native_handle(), 1200);
    const auto release_init = [&] {
      observation.release.store(true);
      observation.release.notify_all();
    };
    std::printf("resize-with-init-held wait=%#010lx begin=%#010lx elapsed=%lldms\n",
                static_cast<unsigned long>(returned), static_cast<unsigned long>(timed_result.load()),
                static_cast<long long>(elapsed_ms.load()));
    if (!require(returned == WAIT_OBJECT_0 && timed_result == DXGI_ERROR_WAS_STILL_DRAWING
                     && elapsed_ms >= 180 && !observation.release.load() && !transition.ready.load(),
                 "explicit Resize times out itself while replacement initialization remains parked")) {
      release_init();
      if (WaitForSingleObject(resize.native_handle(), 4000) != WAIT_OBJECT_0) {
        std::fflush(stderr);
        TerminateProcess(GetCurrentProcess(), 3);
      }
      resize.join();
      return;
    }
    resize.join();

    DXGI_SWAP_CHAIN_DESC1 unchanged{};
    check(native_chain->GetDesc1(&unchanged) == S_OK && unchanged.Width == description.Width
              && unchanged.Height == description.Height && physical->Chain() == native_chain
              && physical->CanPresent(timing->presenter) && transition.base_active && !transition.waiting_for_resize
              && owner.pending && owner.retry_flags == 0 && owner.receipt.source_epoch == epoch
              && owner.receipt.source_sequence == pending_source && transition.retry_base.physical_acceptance == acceptance,
          "timeout preserves the old native layout and host writer, and leaves the exact B acknowledgement pending");

    backend::WindowReceiptDx12 ack{};
    const auto acknowledgement = adapter::Present(&owner, 0, 0, &ack);
    UINT after_ack = 0;
    const auto ack_count_status = native_chain->GetLastPresentCount(&after_ack);
    std::printf("ack=%#010lx source=%llu native=%u/%u app=%llu(+%llu)\n",
                static_cast<unsigned long>(acknowledgement), static_cast<unsigned long long>(ack.source_sequence),
                accepted_presents, after_ack, static_cast<unsigned long long>(owner.status.accepted_app_presents),
                static_cast<unsigned long long>(owner.status.accepted_app_presents - previous_app_presents));
    check(acknowledgement == S_OK && ack.source_epoch == epoch && ack.source_sequence == pending_source
              && ack_count_status == S_OK && after_ack == accepted_presents
              && !owner.pending && transition.base_outputs == 0 && owner.status.accepted_app_presents == previous_app_presents + 1,
          "retry acknowledges the accepted B exactly once without another native Present");

    const backend::WindowFrameDx12 next{.source_epoch = epoch, .source_sequence = pending_source + 1, .color_version = 1};
    backend::WindowReceiptDx12 fresh{};
    const auto prepared = adapter::Prepare(&owner, &next, &fresh);
    const auto write = adapter::Present(&owner, 0, 0, &fresh);
    UINT last = 0;
    const bool native_wrote_next = handoff::Await([&] {
      return native_chain->GetLastPresentCount(&last) == S_OK && last == accepted_presents + 1;
    });
    std::printf("next=%#010lx source=%llu native=%u/%u app=%llu(+%llu)\n",
                static_cast<unsigned long>(write), static_cast<unsigned long long>(fresh.source_sequence),
                accepted_presents, last, static_cast<unsigned long long>(owner.status.accepted_app_presents),
                static_cast<unsigned long long>(owner.status.accepted_app_presents - previous_app_presents));
    check(prepared == backend::WindowResult::DISABLED && write == S_OK && native_wrote_next
              && fresh.source_sequence == next.source_sequence && transition.base_outputs == 1
              && owner.status.accepted_app_presents == previous_app_presents + 2 && !observation.reentered.load(),
          "the following source reaches the same native chain before the initializer is released");

    release_init();
    if (!require(handoff::Await([&] { return observation.reentered.load() && transition.ready.load(); }),
                 "the parked SDK callback and replacement worker finish after late release")) return;
    if (!require(handoff::Await([&] { return timing->presenter->CanResizeHostBaseNow(); }),
                 "the host's next output drains on the same native chain")) return;
    const auto retry = begin();
    const auto native = retry == S_OK
        ? adapter::ResizeBuffers(&owner, description.BufferCount, 40, 40, description.Format, description.Flags) : retry;
    const auto end = SUCCEEDED(native)
        ? adapter::EndResize(&owner, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) : backend::WindowResult::FAILED;
    DXGI_SWAP_CHAIN_DESC1 resized{};
    check(retry == S_OK && native == S_OK && end == backend::WindowResult::READY
              && native_chain->GetDesc1(&resized) == S_OK && resized.Width == 40 && resized.Height == 40
              && physical->Chain() == native_chain && physical->CanPresent(timing->presenter),
          "late completion lets a new explicit Resize change the same real native chain and retain the host writer");
    return;
  }

  check(adapter::BeginResizeChecked(&owner, true) == DXGI_ERROR_WAS_STILL_DRAWING,
        "automatic resize retains the worker-busy result");
  transition.retry_base.image = fixture.backbuffers.front();
  const auto owed_begin = begin();
  transition.retry_base = {};
  check(owed_begin == DXGI_ERROR_WAS_STILL_DRAWING, "an unpaid original retry still prevents waiting and any physical resize");

  ComPtr<ID3D12Resource> retained_native_buffer;
  if (fail_physical && !require(SUCCEEDED(native_chain->GetBuffer(0, IID_PPV_ARGS(&retained_native_buffer))),
                                "hold a real native backbuffer to force the physical resize refusal")) return;
  const auto expected = fail_physical ? DXGI_ERROR_INVALID_CALL : S_OK;
  const auto extent = fail_physical ? 32u : 40u;
  std::atomic<HRESULT> begun{E_PENDING};
  HRESULT resized = E_PENDING;
  backend::WindowResult ended = backend::WindowResult::FAILED;
  std::jthread resize([&] {
    begun.store(begin());
    if (FAILED(begun.load())) return;
    resized = adapter::ResizeBuffers(&owner, description.BufferCount, 40, 40, description.Format, description.Flags);
    ended = adapter::EndResize(&owner, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
  });
  const auto before = WaitForSingleObject(resize.native_handle(), 100);
  observation.release.store(true);
  observation.release.notify_all();
  const bool returned = WaitForSingleObject(resize.native_handle(), 4000) == WAIT_OBJECT_0;
  if (!returned) {
    std::fprintf(stderr, "initialization callback or native Resize failed to return\n");
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 3);
  }
  resize.join();
  DXGI_SWAP_CHAIN_DESC1 readback{};
  const auto read = native_chain->GetDesc1(&readback);
  std::printf("old=%#010lx resize-before-init-complete=%#010lx begin=%#010lx physical=%#010lx end=%d size=%ux%u callback=%d\n",
              static_cast<unsigned long>(old_begin), static_cast<unsigned long>(before),
              static_cast<unsigned long>(begun.load()), static_cast<unsigned long>(resized), static_cast<int>(ended),
              readback.Width, readback.Height, observation.reentered.load());
  check(before == WAIT_TIMEOUT && observation.reentered && begun == S_OK && resized == expected
            && ended == backend::WindowResult::READY && read == S_OK && readback.Width == extent && readback.Height == extent
            && physical->Chain() == native_chain && physical->CanPresent(timing->presenter),
        "explicit host Resize waits for the new initialization without locking out its callback and actually resizes native DXGI");
}

template <typename Check>
void RunRetainedQueueTopology(const Check& check) {
  Fixture fixture;
  handoff::Fixture::active = &fixture;
  fixture.simulate_interpolation = true;
  fixture.old_callbacks = handoff::OldCallbacks::CONFIGURED_GROUP;
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC direct{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> creation_queue;
  ComPtr<ID3D12Fence> future_output;
  const bool ready = SUCCEEDED(fixture.InitializeFixture(description))
      && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&direct, IID_PPV_ARGS(&creation_queue)))
      && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&direct, IID_PPV_ARGS(&fixture.generation_queue)))
      && SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&future_output)));
  const auto* game_identity = sdk::CanonicalDeviceIdentity(fixture.application_queue.Get());
  const auto* producer_identity = sdk::CanonicalDeviceIdentity(fixture.generation_queue.Get());
  const auto* physical_identity = sdk::CanonicalDeviceIdentity(creation_queue.Get());
  const bool independent = ready && game_identity != nullptr && producer_identity != nullptr && physical_identity != nullptr
      && game_identity != producer_identity && game_identity != physical_identity && producer_identity != physical_identity;
  check(independent, "retained relay has independent WARP game, Intel producer and physical creation queues");
  if (!independent) return;

  fixture.proxy.Set(20, +[](handoff::cases::Mock::Com* object, HWND* window) -> HRESULT {
    *window = reinterpret_cast<HWND>(&handoff::Fixture::Get(object));
    return S_OK;
  });
  const auto window = reinterpret_cast<HWND>(static_cast<handoff::Fixture*>(&fixture));
  const auto physical = std::make_shared<staged::PhysicalOutput>(true);
  ComPtr<staged::Factory> original;
  original.Attach(new staged::Factory(window, fixture.factory.Get(), nullptr, fixture.graphics_device.Get(),
      &handoff::Fixture::CreatePhysical, nullptr, {}, nullptr, false, physical, true));
  {
    ComPtr<IDXGISwapChain1> chain;
    const auto created = original->CreateSwapChainForHwnd(creation_queue.Get(), window, &description, nullptr, nullptr, &chain);
    const bool retained = created == S_OK && chain.Get() == fixture.proxy.As<IDXGISwapChain1>()
        && physical->DisplayQueue() == creation_queue.Get() && fixture.creations == 1;
    check(retained, "the retained swap chain records its original physical creation queue");
    if (!retained) return;
  }
  original.Reset();

  fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
  fixture.runtime->compatibility_capacity = 3;
  fixture.runtime->xefgSwapChainD3D12InitFromSwapChainDesc =
      +[](xefg_swapchain_handle_t, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
          const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, ID3D12CommandQueue* application,
          IDXGIFactory2* factory, const xefg_swapchain_d3d12_init_params_t* init) {
        auto& mock = static_cast<Fixture&>(*handoff::Fixture::active);
        mock.sdk_application_queue = application;
        mock.initialization = *init;
        ComPtr<IDXGISwapChain1> chain;
        const auto created = factory->CreateSwapChainForHwnd(mock.generation_queue.Get(), hwnd, desc, fullscreen, nullptr, &chain);
        return (SUCCEEDED(created) && SUCCEEDED(chain.As(&mock.sdk_chain))
                    ? XEFG_SWAPCHAIN_RESULT_SUCCESS : XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE);
      };
  sdk::Window replacement;
  // The fake SDK supplies the receiver calls. No Intel image or Detour is loaded.
  fixture.runtime->direct_attached = true;
  const auto initialized = handoff::adapter::InitializeWindow(&replacement,
      {.runtime = fixture.runtime, .queue = fixture.generation_queue.Get(), .factory = fixture.factory.Get(),
       .window = window, .description = description, .settings = {.interpolations = 3},
       .create_paced_output = &handoff::Fixture::CreatePhysical, .retained_output = physical,
       .managed_handoff = true, .application_queue = fixture.application_queue.Get()},
      nullptr, nullptr, fixture.application_queue.Get());
  fixture.runtime->direct_attached = false;
  const bool same_output = initialized >= 0 && replacement.UsesNativeOutput() && fixture.sdk_chain != nullptr
      && fixture.sdk_chain.Get() != physical->Chain() && physical->Chain() == fixture.proxy.As<IDXGISwapChain4>()
      && fixture.display_queue.Get() == creation_queue.Get() && physical->DisplayQueue() == creation_queue.Get()
      && fixture.creations == 1;
  check(same_output && fixture.sdk_application_queue.Get() == fixture.application_queue.Get(),
        "retained SDK initialization receives the distinct game queue and keeps the original physical chain and queue");
  if (!same_output || fixture.sdk_application_queue == nullptr) return;
  const bool writer = replacement.TakeOutputFrom(nullptr, 0);
  check(writer, "the replacement SDK Window takes the retained writer");
  if (!writer) return;

  ComPtr<ID3D12Resource> source;
  auto* const relay = fixture.sdk_chain.Get();
  const auto buffer = relay->GetBuffer(relay->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&source));
  const bool paint_ready = SUCCEEDED(buffer) && SUCCEEDED(fixture.sdk_base_copy.Begin(fixture.graphics_device.Get()));
  check(paint_ready, "the producer has a virtual slot for a distinct test pixel");
  if (!paint_ready) return;
  constexpr UINT marker = 173;
  fixture.sdk_base_copy.Paint(fixture.graphics_device.Get(), source.Get(),
                             fixture.marker_rtv->GetCPUDescriptorHandleForHeapStart(), marker);

  // With a shared application/display queue, the relay's producer wait would
  // prevent the future signal. Unblock both fences on every failure path.
  const auto release_gates = [&](ID3D12Fence* producer_gate) {
    future_output->Signal(1);
    producer_gate->Signal(1);
  };
  std::unique_ptr<ID3D12Fence, decltype(release_gates)> gate(fixture.block_old.Get(), release_gates);
  const bool submitted = SUCCEEDED(fixture.sdk_base_copy.Submit(fixture.generation_queue.Get()))
      && SUCCEEDED(fixture.sdk_application_queue->Wait(future_output.Get(), 1))
      && SUCCEEDED(fixture.sdk_application_queue->Signal(fixture.application_progress.Get(), 1))
      && fixture.AdmitTagged(Output::NEW_INTERPOLATION, 0, DXGI_PRESENT_DO_NOT_WAIT, relay) == S_OK
      && SUCCEEDED(fixture.generation_queue->Wait(gate.get(), 1))
      && SUCCEEDED(fixture.generation_queue->Signal(future_output.Get(), 1))
      && SUCCEEDED(creation_queue->Signal(fixture.display_progress.Get(), 1));
  check(submitted, "one relay Present reaches the original physical receiver while a future producer signal is held");
  if (!submitted) return;

  const bool copy_finished = handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == 1; });
  bool copied_pixel = false;
  if (copy_finished) {
    const D3D12_RANGE range{0, 1};
    void* mapped = nullptr;
    if (SUCCEEDED(fixture.readback_markers->Map(0, &range, &mapped))) {
      copied_pixel = *static_cast<const uint8_t*>(mapped) == marker;
      const D3D12_RANGE unwritten{0, 0};
      fixture.readback_markers->Unmap(0, &unwritten);
    }
  }
  check(copy_finished && copied_pixel && fixture.presented == 1 && future_output->GetCompletedValue() == 0
            && fixture.application_progress->GetCompletedValue() == 0,
        "the original display queue copies the pixel before the SDK game queue's future-output wait resolves");
  if (!copy_finished) return;
  const bool drained = SUCCEEDED(gate->Signal(1)) && handoff::Await([&] {
    return future_output->GetCompletedValue() == 1 && fixture.application_progress->GetCompletedValue() == 1;
  });
  check(drained, "releasing the gate lets the Intel producer and SDK game queue retire in order");
  if (drained) {
    static_cast<void>(gate.release());
  }
}

template <typename Check>
void Run(const Check& check) {
  RunRetainedQueueTopology(check);
  RunOwnedSources(check, true, {}, true);
  RunOwnedSources(check, false);
  RunOwnedSources(check, true, DXGI_ERROR_INVALID_CALL);
  RunOwnedSources(check, true, S_OK);
  RunResizeDuringReplacementInitialization(check);
  RunResizeDuringReplacementInitialization(check, true);
  RunResizeDuringReplacementInitialization(check, false, true);
  RunResizeDuringReplacementInitialization(check, false, false, HostBaseCase::RESIZE_WHILE_QUEUED);
  RunResizeDuringReplacementInitialization(check, false, false, HostBaseCase::RETRY_WHILE_REPLACEMENT_READY);
  Fixture fixture;
  handoff::Fixture::active = &fixture;
  const DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC direct_queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  const bool ready = SUCCEEDED(fixture.InitializeFixture(description))
      && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&direct_queue, IID_PPV_ARGS(&fixture.generation_queue)));
  check(ready, "SDK relay fixture has two distinct queues on one WARP device");
  if (!ready) return;

  fixture.proxy.Set(20, +[](handoff::cases::Mock::Com* object, HWND* window) -> HRESULT {
    *window = reinterpret_cast<HWND>(&handoff::Fixture::Get(object));
    return S_OK;
  });
  fixture.proxy.Set(8, +[](handoff::cases::Mock::Com* object, UINT interval, UINT flags) -> HRESULT {
    return static_cast<Fixture&>(handoff::Fixture::Get(object)).Receive(interval, flags, nullptr, false);
  });
  fixture.proxy.Set(22, +[](handoff::cases::Mock::Com* object, UINT interval, UINT flags,
                            const DXGI_PRESENT_PARAMETERS* parameters) -> HRESULT {
    return static_cast<Fixture&>(handoff::Fixture::Get(object)).Receive(interval, flags, parameters, true);
  });
  fixture.proxy.Set(31, +[](handoff::cases::Mock::Com* object, UINT latency) -> HRESULT {
    auto& mock = static_cast<Fixture&>(handoff::Fixture::Get(object));
    ++mock.physical_latency_sets;
    mock.physical_latency = latency;
    return S_OK;
  });
  fixture.proxy.Set(32, +[](handoff::cases::Mock::Com* object, UINT* latency) -> HRESULT {
    auto& mock = static_cast<Fixture&>(handoff::Fixture::Get(object));
    ++mock.physical_latency_gets;
    *latency = mock.physical_latency;
    return S_OK;
  });
  fixture.proxy.Set(33, +[](handoff::cases::Mock::Com* object) -> HANDLE {
    ++static_cast<Fixture&>(handoff::Fixture::Get(object)).physical_latency_waitables;
    return nullptr;
  });

  const auto window = reinterpret_cast<HWND>(static_cast<handoff::Fixture*>(&fixture));
  const auto physical = std::make_shared<staged::PhysicalOutput>(true);
  const auto factory = [&](const std::shared_ptr<staged::Timing>& relay = {}, bool allow_relay = false) {
    ComPtr<staged::Factory> result;
    result.Attach(new staged::Factory(window, fixture.factory.Get(), nullptr, fixture.graphics_device.Get(),
        &handoff::Fixture::CreatePhysical, relay ? &staged::SwapChain::Wrap : nullptr,
        relay, nullptr, false, physical, true, allow_relay));
    return result;
  };
  const auto open = [&](IDXGIFactory2* owner, ID3D12CommandQueue* producer, IDXGISwapChain1** chain) {
    return owner->CreateSwapChainForHwnd(producer, window, &description, nullptr, nullptr, chain);
  };
  auto original = factory();
  ComPtr<IDXGISwapChain1> chain;
  const bool created = open(original.Get(), fixture.application_queue.Get(), &chain) == S_OK
      && chain.Get() == fixture.proxy.As<IDXGISwapChain1>() && fixture.creations == 1
      && physical->DisplayQueue() == fixture.application_queue.Get();
  check(created, "the original SDK factory creates exactly one physical chain on its original queue");
  if (!created) return;
  chain.Reset();
  original.Reset();

  auto unwrapped = factory();
  check(open(unwrapped.Get(), fixture.generation_queue.Get(), &chain) == DXGI_ERROR_UNSUPPORTED
            && chain == nullptr && fixture.creations == 1,
        "a different producer cannot borrow the physical chain without relay opt-in");
  unwrapped.Reset();

  const int previous_writer = 0;
  const int sdk_writer = 0;
  const bool has_writer = physical->ChangeWriter(nullptr, &previous_writer);
  check(has_writer, "the original physical writer is held while the relay is created");
  if (!has_writer) return;
  const auto timing = std::make_shared<staged::Timing>(
      fixture.generation_queue.Get(), physical, false, 1, nullptr, false, &sdk_writer);
  auto replacement = factory(timing, true);
  ComPtr<IDXGISwapChain4> relay;
  const bool relayed = open(replacement.Get(), fixture.generation_queue.Get(), &chain) == S_OK
      && SUCCEEDED(chain.As(&relay)) && relay.Get() != physical->Chain()
      && physical->Chain() == fixture.proxy.As<IDXGISwapChain4>()
      && physical->DisplayQueue() == fixture.application_queue.Get() && fixture.creations == 1;
  check(relayed, "the opt-in relay exposes a separate DXGI receiver on the retained physical chain and queue");
  if (!relayed) return;
  UINT initial_latency = 0;
  UINT repeated_latency = 0;
  const auto initial_latency_result = relay->GetMaximumFrameLatency(&initial_latency);
  const auto repeated_latency_result = relay->GetMaximumFrameLatency(&repeated_latency);
  check(initial_latency_result == S_OK && repeated_latency_result == S_OK
            && initial_latency == description.BufferCount && repeated_latency == initial_latency,
        "SDK initialization can read the virtual default twice before acquiring the writer");
  UINT virtual_latency = 0;
  const bool latency_configured = relay->SetMaximumFrameLatency(1) == S_OK
      && relay->GetMaximumFrameLatency(&virtual_latency) == S_OK && virtual_latency == 1;
  check(latency_configured, "SDK initialization can set and read back a one-slot virtual limit before handoff");
  const std::unique_ptr<void, decltype(&CloseHandle)> capacity(relay->GetFrameLatencyWaitableObject(), &CloseHandle);
  check(capacity != nullptr && WaitForSingleObject(capacity.get(), 0) == WAIT_OBJECT_0,
        "SDK initialization obtains a signaled virtual waitable without the physical writer");
  check(fixture.physical_latency == Fixture::PHYSICAL_LATENCY && fixture.physical_latency_sets == 0
            && fixture.physical_latency_gets == 0 && fixture.physical_latency_waitables == 0,
        "virtual latency setup leaves the original physical limit and waitable untouched");
  check(relay->Present(0, 0) == DXGI_ERROR_INVALID_CALL && fixture.CallCount() == 0,
        "the relay cannot submit before the original writer transfers ownership");
  if (!latency_configured || capacity == nullptr) return;
  const bool transferred = physical->ChangeWriter(&previous_writer, &sdk_writer);
  check(transferred, "the retained physical chain grants the relay its single writer");
  if (!transferred) return;

  const UINT initial_index = relay->GetCurrentBackBufferIndex();
  check(relay->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED && fixture.CallCount() == 1
            && fixture.presented == 0 && relay->GetCurrentBackBufferIndex() == initial_index,
        "TEST returns the physical status and consumes neither buffer");
  // Hold the display queue ahead of the copy. The public Present result can
  // succeed while its read still occupies the SDK's virtual capacity.
  const auto release_reads = [](ID3D12Fence* fence) { fence->Signal(1); };
  std::unique_ptr<ID3D12Fence, decltype(release_reads)> hold(fixture.block_old.Get(), release_reads);
  const bool read_held = SUCCEEDED(fixture.display_queue->Wait(hold.get(), 1));
  check(read_held, "the display queue holds the first relay read");
  if (!read_held) return;
  check(fixture.AdmitTagged(Output::NEW_INTERPOLATION, 0, 0, relay.Get()) == S_OK
            && fixture.CallCount() == 2 && fixture.presented == 1
            && relay->GetCurrentBackBufferIndex() == (initial_index + 1) % description.BufferCount,
        "successful SDK Present1 returns after one physical acceptance and advances once");
  const UINT base_index = relay->GetCurrentBackBufferIndex();
  constexpr uint64_t first_read_retired = 1;
  check(SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), first_read_retired))
            && fixture.display_progress->GetCompletedValue() < first_read_retired
            && WaitForSingleObject(capacity.get(), 0) == WAIT_TIMEOUT,
        "one unretired read consumes the one-slot limit after physical acceptance");
  check(fixture.AdmitTagged(Output::NEW_SDK_BASE, 0, DXGI_PRESENT_DO_NOT_WAIT, relay.Get())
            == DXGI_ERROR_WAS_STILL_DRAWING && fixture.CallCount() == 2 && fixture.presented == 1
            && relay->GetCurrentBackBufferIndex() == base_index,
        "virtual DO_NOT_WAIT backpressure leaves the late base pending before physical submission");
  const auto released = hold->Signal(1);
  if (SUCCEEDED(released)) {
    static_cast<void>(hold.release());
  }
  const bool capacity_restored = SUCCEEDED(released) && WaitForSingleObject(capacity.get(), 4000) == WAIT_OBJECT_0
      && handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == first_read_retired; });
  check(capacity_restored, "retiring the read signals the same SDK waitable and restores capacity");
  if (!capacity_restored) return;

  HRESULT late_base = E_PENDING;
  std::jthread late_callback([&] {
    late_base = fixture.AdmitTagged(Output::NEW_SDK_BASE, 0, DXGI_PRESENT_DO_NOT_WAIT, relay.Get());
  });
  late_callback.join();
  check(late_base == DXGI_ERROR_WAS_STILL_DRAWING && fixture.CallCount() == 3 && fixture.presented == 1
            && relay->GetCurrentBackBufferIndex() == base_index,
        "a late base returns the actual DO_NOT_WAIT refusal and retains its buffer");
  constexpr uint64_t retry_ready = 2;
  const bool retired = SUCCEEDED(fixture.display_queue->Signal(fixture.display_progress.Get(), retry_ready))
      && handoff::Await([&] { return fixture.display_progress->GetCompletedValue() == retry_ready; });
  check(retired, "the rejected base's issued display copy retires before the retry");
  if (!retired) return;
  check(fixture.AdmitTagged(Output::NEW_SDK_BASE, 0, DXGI_PRESENT_DO_NOT_WAIT, relay.Get()) == S_OK
            && fixture.CallCount() == 4 && fixture.presented == 2
            && relay->GetCurrentBackBufferIndex() == (base_index + 1) % description.BufferCount,
        "retrying the same late base accepts it once and advances once");
  check(relay->Present(1, 0) == S_OK && fixture.CallCount() == 5 && fixture.presented == 3,
        "plain Present also forwards exactly once with its physical result");

  const std::array expected{
      Fixture::PhysicalCall{0, DXGI_PRESENT_TEST, Output::BASE, false},
      Fixture::PhysicalCall{0, 0, Output::NEW_INTERPOLATION, true},
      Fixture::PhysicalCall{0, DXGI_PRESENT_DO_NOT_WAIT, Output::NEW_SDK_BASE, true},
      Fixture::PhysicalCall{0, DXGI_PRESENT_DO_NOT_WAIT, Output::NEW_SDK_BASE, true},
      Fixture::PhysicalCall{1, 0, Output::BASE, false}};
  {
    std::scoped_lock lock(fixture.calls_mutex, fixture.output_mutex);
    check(fixture.calls == expected && fixture.physical_outputs[0] == Output::NEW_INTERPOLATION
              && fixture.physical_outputs[1] == Output::NEW_SDK_BASE && fixture.physical_outputs[2] == Output::BASE,
          "the retained chain sees the ordered DXGI calls and no duplicate accepted base");
  }
  check(timing->ReadPacingOwner() == handoff::backend::PacingOwner::UNCONFIRMED,
        "the untyped DXGI relay does not publish a pacing owner");
}

}  // namespace standalone_xefg_sdk_relay_cases
