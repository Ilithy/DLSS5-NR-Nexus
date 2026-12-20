/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "standalone_xefg_handoff_cases.hpp"

namespace xefg_staged_seal_cases {

enum class PairCase { INLINE_COLLISION, CALLBACK_BASE, WINDOWED_CALLBACK, RETAINED_BASE };

template <typename Check>
bool RunStreamlinePairs(const Check& check, const DXGI_SWAP_CHAIN_DESC1& description, PairCase scenario) {
  using standalone_xefg_handoff_cases::Await;
  using standalone_xefg_handoff_cases::Fixture;
  namespace sdk = standalone_xefg_handoff_cases::backend::standalone_xefg;
  namespace staged = standalone_xefg_handoff_cases::backend::standalone_xefg_output;
  namespace sl_fg = sdk::streamline;
  const bool direct = scenario == PairCase::RETAINED_BASE;
  const bool windowed = scenario == PairCase::WINDOWED_CALLBACK;
  struct PairSession final : sl_fg::Session {
    explicit PairSession(bool ordered) : Session(ordered) {}
    Fixture* state = nullptr;
    UINT held_source = 1;
    UINT windowed_source = 0;
    std::atomic_uint last_submission = 0;
    HRESULT Create(IDXGIFactory2*, IUnknown* queue, HWND window, const DXGI_SWAP_CHAIN_DESC1*,
                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1** out) noexcept override {
      state = reinterpret_cast<Fixture*>(window);
      if (FAILED(queue->QueryInterface(IID_PPV_ARGS(&state->display_queue)))) return E_INVALIDARG;
      ++state->creations;
      return state->proxy.Give(reinterpret_cast<void**>(out));
    }
    HRESULT Present(IDXGISwapChain4* chain, UINT interval, UINT flags, const sl_fg::Inputs* inputs,
                    std::span<ID3D12Resource* const> images, sl_fg::Submission* submission) noexcept override {
      const UINT index = state->presented.load();
      if (index + 1 == windowed_source) {
        if (inputs || !images.empty()) return E_UNEXPECTED;
        last_submission = index + 1;
        return chain->Present(interval, flags);
      }
      if (!inputs || inputs->frame.source_sequence != index + 1 || images.size() != (index == 0 ? 0u : 1u)
          || (windowed_source != 0 && index == windowed_source && !inputs->frame.enabled)) {
        return E_UNEXPECTED;
      }
      // The mock physical receiver reads B at index. Read the single I in a
      // different part of that same readback buffer, before releasing the lease.
      if (index != 0) {
        auto& commands = state->display_marker;
        if (!images.front() || FAILED(commands.Begin(state->graphics_device.Get()))) return E_FAIL;
        const D3D12_TEXTURE_COPY_LOCATION source{.pResource = images.front(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        const D3D12_TEXTURE_COPY_LOCATION target{.pResource = state->readback_markers.Get(),
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {(8ull + index) * Fixture::MARKER_STRIDE,
                {state->physical_desc.Format, 1, 1, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}}};
        const D3D12_BOX pixel{0, 0, 0, 1, 1, 1};
        commands.list->CopyTextureRegion(&target, 0, 0, 0, &source, &pixel);
        if (FAILED(commands.Submit(state->display_queue.Get()))) return E_FAIL;
      }
      if (index + 1 == held_source) {
        submission->host.input_fence = state->block_old;
        submission->host.input_value = 1;
      }
      last_submission = index + 1;
      return chain->Present(interval, flags);
    }
  };

  Fixture state;
  state.simulate_interpolation = true;
  constexpr D3D12_COMMAND_QUEUE_DESC queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  if (!check(SUCCEEDED(state.InitializeFixture(description))
                 && SUCCEEDED(state.graphics_device->CreateCommandQueue(&queue, IID_PPV_ARGS(&state.generation_queue))),
             "Streamline pairs use an independent WARP producer")) return false;
  const auto session = std::make_shared<PairSession>(direct);
  if (direct) session->held_source = 2;
  if (windowed) {
    session->windowed_source = 3;
    state.proxy.Set(10, +[](Fixture::Com*, BOOL enabled, IDXGIOutput* target) -> HRESULT {
      return !enabled && target == nullptr ? S_OK : E_UNEXPECTED;
    });
  }
  const auto physical = std::make_shared<staged::PhysicalOutput>(true, session, description.Flags);
  const auto timing = std::make_shared<staged::Timing>(state.application_queue.Get(), physical, true, 1, nullptr,
      false, nullptr, false, false, nullptr, session);
  const auto window = reinterpret_cast<HWND>(&state);
  sdk::ComPtr<staged::Factory> factory;
  factory.Attach(new staged::Factory(window, state.factory.Get(), nullptr, state.graphics_device.Get(),
      &Fixture::CreatePhysical, &staged::SwapChain::Wrap, timing, nullptr, false, physical));
  sdk::ComPtr<IDXGISwapChain1> proxy, base;
  const auto release = [](Fixture* target) { target->block_old->Signal(1); };
  const std::unique_ptr<Fixture, decltype(release)> gate(&state, release);
  if (!check(factory->CreateSwapChainForHwnd(state.generation_queue.Get(), window, &description, nullptr, nullptr, &proxy) == S_OK
                 && timing->presenter && staged::SwapChain::Wrap(physical->Chain(), state.factory.Get(), state.application_queue.Get(),
                        physical->DisplayQueue(), std::make_shared<staged::Timing>(
                            state.application_queue.Get(), physical, false).get(), &base) == S_OK,
             "a managed pair receiver and the host share one mock physical chain")) return false;
  auto* receiver = timing->presenter;
  auto* host = static_cast<staged::SwapChain*>(base.Get());
  std::array<const void*, 2> colors{};
  for (UINT i = 0; i < colors.size(); ++i) {
    colors[i] = sdk::CanonicalDeviceIdentity(state.backbuffers[i].Get());
  }
  auto aliases = colors;
  sdk::ComPtr<ID3D12Resource> last;
  if (!check(SUCCEEDED(receiver->GetBuffer(1, IID_PPV_ARGS(&last))), "inspect the second virtual buffer")) return false;
  aliases.back() = sdk::CanonicalDeviceIdentity(last.Get());
  const bool separate = receiver->SeparateBuffers(colors, nullptr);
  const bool alias = receiver->SeparateBuffers(aliases, nullptr);
  constexpr auto blocking = std::chrono::milliseconds(1);
  if (!check(separate && !alias && !receiver->SeparateBuffers({}, nullptr)
                 && !receiver->SeparateBuffers(colors, +[](IUnknown*) noexcept -> const void* { return nullptr; })
                 && !receiver->ReadyForNextStagedSource(2, blocking, separate),
             "overlap needs distinct canonical buffers and a confirmed range")) return false;

  const auto first = receiver->BeginConfirmingOutputs();
  std::array<staged::BaseFrame, 7> bases{};
  const auto paint = [&](staged::SwapChain* writer, UINT slot, UINT marker, ID3D12CommandQueue* producer) {
    sdk::ComPtr<ID3D12Resource> image;
    auto& commands = (writer == host ? state.app_marker : state.sdk_base_copy);
    if (FAILED(writer->GetBuffer(slot, IID_PPV_ARGS(&image))) || FAILED(commands.Begin(state.graphics_device.Get()))) return false;
    commands.Paint(state.graphics_device.Get(), image.Get(), state.marker_rtv->GetCPUDescriptorHandleForHeapStart(), marker);
    return SUCCEEDED(commands.Submit(producer));
  };
  const auto admit = [&](UINT marker) {
    return paint(receiver, receiver->GetCurrentBackBufferIndex(), marker, state.generation_queue.Get())
        && receiver->Present(0, 0) == S_OK;
  };
  std::weak_ptr<const sl_fg::Inputs> first_pair;
  const auto receive = [&](UINT source, bool enabled = true, UINT async_tail = 0) {
    auto inputs = std::make_shared<sl_fg::Inputs>();
    inputs->frame = {.source_epoch = 1, .source_sequence = source, .color_version = source,
                     .present_id = source, .interpolations = 1, .enabled = enabled};
    auto& receipt = bases[source - 1];
    receipt.source_sequence = source;
    receipt.delivery = staged::BaseDelivery::SDK;
    if (direct && enabled) {
      // Host slots model the independent ingress copies. B3 deliberately
      // carries a mismatched version and distinct pixels from the SDK B3.
      const auto slot = source % description.BufferCount;
      if (!paint(host, slot, source == 3 ? 213 : 10 + source, state.application_queue.Get())
          || FAILED(host->GetBuffer(slot, IID_PPV_ARGS(&receipt.image)))
          || FAILED(state.application_queue->Signal(state.application_progress.Get(), source))) return false;
      receipt.ready_fence = state.application_progress;
      receipt.ready_value = source;
      receipt.color_version = source;
      receipt.interval = 1;
      inputs->retained_base = receipt;
      if (source == 3) ++inputs->retained_base.color_version;
      if (source == 2) first_pair = inputs;
    }
    timing->BeginApplication(enabled, source);
    const bool posted = (async_tail == 0 || std::async(std::launch::async, [&] { return admit(async_tail); }).get())
        && admit(source == 1 ? 11 : 20 + source);
    timing->EndApplicationCall();
    timing->EndApplication(enabled);
    return posted && receiver->ConfirmOutputs(first + 2 * source - 1, source == 1 ? 1 : 2, enabled ? source : 0, &receipt, inputs);
  };
  const auto readback = [&](UINT count, UINT last_pair) {
    if (!check(SUCCEEDED(state.display_queue->Signal(state.display_progress.Get(), 1))
                   && Await([&] { return state.display_progress->GetCompletedValue() == 1; }),
               "wait for all physical B and provider I marker copies")) return false;
    void* mapped = nullptr;
    if (!check(SUCCEEDED(state.readback_markers->Map(0, nullptr, &mapped)), "read physical B and provider I markers")) return false;
    const auto* pixels = static_cast<const uint8_t*>(mapped);
    bool ordered = true;
    for (UINT i = 0; i < count; ++i) {
      ordered &= pixels[i * Fixture::MARKER_STRIDE] == 11 + i;
      if (i + 1 == session->windowed_source) continue;
      if (i > 0 && i < last_pair) ordered &= pixels[(8 + i) * Fixture::MARKER_STRIDE] == 21 + i;
    }
    const D3D12_RANGE no_write{};
    state.readback_markers->Unmap(0, &no_write);
    return check(ordered, "every B keeps its original pixels and each submitted I belongs to its own source");
  };
  if (!check(receive(1, false) && Await([&] { return bases[0].PhysicallyAccepted(); })
                 && receive(2) && receiver->ReadyForNextStagedSource(2, blocking, separate)
                 && !receiver->ReadyForNextStagedSource(2, std::chrono::milliseconds(0), separate)
                 && !receiver->ReadyForNextStagedSource(2, std::chrono::milliseconds(0), false),
             "only a blocking steady pair can advance after I while its confirmed B is missing")) return false;
  if (direct) {
    if (!check(Await([&] { return bases[1].PhysicallyAccepted(); }) && state.presented == 2
                   && receiver->AdmittedSequence() == first + 2 && receiver->SubmittedSequence() == first + 3
                   && state.physical_arguments[1] == std::pair{1u, 0u} && !first_pair.expired()
                   && !receiver->ConfirmOutputs(first + 3, 2, 2, &bases[1]) && !receiver->HasRejectedOutput()
                   && receiver->ReadyForNextStagedSource(2, blocking, separate),
               "retained B2 reaches the proxy with I2 before its SDK callback, without advancing SDK admission")) return false;
    if (!check(receive(3, true, 212) && !first_pair.expired() && SUCCEEDED(state.block_old->Signal(1))
                   && admit(13) && Await([&] { return bases[2].PhysicallyAccepted() && receiver->HasWholeGroupCapacity(6); })
                   && first_pair.expired() && state.presented == 3 && state.physical_arguments[2] == std::pair{0u, 0u},
               "late async B2 only retires its callback, while a mismatched retained B3 uses the SDK pixels")) return false;
    if (!check(receive(4) && Await([&] { return bases[3].PhysicallyAccepted(); })
                   && receiver->ReadyForNextStagedSource(2, blocking, separate),
               "a new matching ingress B can again be delivered before its callback")) return false;
  }
  if (direct || scenario == PairCase::INLINE_COLLISION) {
    const auto before = receiver->AdmittedSequence();
    timing->BeginApplication(true, direct ? 5 : 3);
    const auto result = receiver->Present(0, 0);
    timing->EndApplicationCall();
    timing->EndApplication(false);
    if (!check(result == DXGI_ERROR_WAS_STILL_DRAWING && receiver->HasRejectedOutput()
                   && receiver->AdmittedSequence() == before && bases[1].PhysicallyAccepted() == direct
                   && state.presented == (direct ? 4u : 1u),
               "a synchronous new application callback cannot stand in for the old missing B")) return false;
    if (!direct) return true;
    std::deque<staged::BaseFrame> accepted{bases[3]};
    if (!check(receiver->RetireTo(host, &accepted) && receiver->Present(0, 0) == DXGI_ERROR_INVALID_CALL
                   && paint(host, host->GetCurrentBackBufferIndex(), 15, state.application_queue.Get())
                   && host->Present(0, 0) == S_OK && Await([&] { return host->CanResizeHostBaseNow(); })
                   && state.presented == 5 && state.creations == 1,
               "cancelling the late B4 callback cannot replay the accepted base before the next host B")) return false;
    return readback(5, 4);
  }
  if (!windowed) {
    auto aliased = std::async(std::launch::async, [&] { return receiver->ReadyForNextStagedSource(2, blocking, alias); });
    const bool wider = receiver->ReadyForNextStagedSource(3, blocking, separate);
    if (!check(!aliased.get() && !wider && !bases[1].PhysicallyAccepted(),
               "a buffer alias or a multiplier change cannot borrow the missing B slot")) return false;
  }
  if (!check(receive(3, true, 12) && Await([&] { return bases[1].PhysicallyAccepted(); }),
             "late B2 arrives before I3 and its confirmed B3 is still missing")) return false;
  if (!windowed && !check(receiver->HasWholeGroupCapacity(2) && !receiver->HasWholeGroupCapacity(3)
                              && !receiver->ReadyForNextStagedSource(2, blocking, separate),
                          "the held seed and first pair leave two slots, insufficient for B plus a new pair")) return false;
  if (!check(SUCCEEDED(state.block_old->Signal(1)) && Await([&] { return receiver->HasWholeGroupCapacity(3); })
                 && receiver->ReadyForNextStagedSource(2, blocking, separate),
             "releasing the seed leaves room for late B3 and the following pair")) return false;
  if (windowed && !check(receiver->SetFullscreenState(FALSE, nullptr) == S_OK && physical->CanPresent(receiver),
                         "a windowed request disables Streamline without replacing the writer")) return false;
  if (!check(admit(13), "the original receiver accepts late B3")) return false;
  if (windowed && !check(Await([&] { return bases[2].PhysicallyAccepted(); })
                             && session->last_submission == 3 && state.presented == 3,
                         "the disabled session submits B3 without inputs or I3")) return false;
  if (!check(receive(4) && admit(14)
                 && receiver->ReadyForNextStagedSource(2, blocking, separate) && bases[3].PhysicallyAccepted()
                 && session->last_submission == 4 && physical->CanPresent(receiver)
                 && !receiver->ConfirmOutputs(first + 7, 2, 4, &bases[3]) && !receiver->HasRejectedOutput(),
             "the original writer submits I4 and B4 in order after late B3")) return false;
  if (windowed) return readback(4, 4);
  if (!check(receive(5, false) && !receiver->ReadyForNextStagedSource(2, blocking, separate)
                 && admit(15) && Await([&] { return bases[4].PhysicallyAccepted(); }),
             "an unpaced or disabled receipt cannot lend its missing B")) return false;

  if (!check(receive(6) && receiver->ReadyForNextStagedSource(2, blocking, separate),
             "the unambiguous delayed pair may advance once")) return false;
  // The next SDK count arrives with B6 still missing. A refused range
  // leaves B7 with the host, without assigning an identity to a late callback.
  timing->BeginApplication(true, 7);
  timing->EndApplicationCall();
  timing->EndApplication(true);
  bases[6].source_sequence = 7;
  bases[6].delivery = staged::BaseDelivery::HOST;
  bases[6].physical_acceptance = std::make_shared<std::atomic_bool>(false);
  if (!check(!receiver->ConfirmOutputs(first + 13, 2, 7, &bases[6]) && receiver->HasRejectedOutput()
                 && !receiver->ReadyForNextStagedSource(2, blocking, separate)
                 && !bases[5].PhysicallyAccepted() && !bases[6].PhysicallyAccepted(),
             "the next confirmation cannot advance past an unresolved B")) return false;
  std::deque<staged::BaseFrame> pending;
  for (UINT slot = 0; slot < 2; ++slot) {
    auto& owed = bases[5 + slot];
    if (!check(paint(host, slot, 16 + slot, state.application_queue.Get())
                   && SUCCEEDED(host->GetBuffer(slot, IID_PPV_ARGS(&owed.image))),
               "retain an independent ingress B for each unresolved receipt")) return false;
    owed.ready_fence = state.application_progress;
    owed.ready_value = 1;
    pending.push_back(owed);
  }
  if (!check(SUCCEEDED(state.application_queue->Signal(state.application_progress.Get(), 1))
                 && receiver->RetireTo(host, &pending) && receiver->Present(0, 0) == DXGI_ERROR_INVALID_CALL
                 && Await([&] { return bases[5].PhysicallyAccepted() && bases[6].PhysicallyAccepted(); })
                 && state.presented == 7 && state.creations == 1,
             "late callbacks lose ownership and the original host recovers both missing bases once")) return false;
  return readback(7, 5);
}

template <typename Check>
void Run(const Check& check) {
  using standalone_xefg_handoff_cases::Await;
  using standalone_xefg_handoff_cases::Fixture;
  using Output = standalone_xefg_handoff_cases::backend::standalone_xefg_output::StagedOutput;
  const auto require = [&](bool condition, std::string_view message) {
    check(condition, message);
    return condition;
  };
  Fixture fixture;
  constexpr DXGI_SWAP_CHAIN_DESC1 description{
      .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  constexpr D3D12_COMMAND_QUEUE_DESC queue{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  constexpr UINT count = 4;
  for (const auto scenario : {PairCase::INLINE_COLLISION, PairCase::CALLBACK_BASE, PairCase::WINDOWED_CALLBACK,
                              PairCase::RETAINED_BASE}) {
    if (!RunStreamlinePairs(require, description, scenario)) return;
  }
  auto* chain = fixture.proxy.As<IDXGISwapChain4>();
  if (!require(SUCCEEDED(fixture.InitializeFixture(description))
                   && SUCCEEDED(fixture.graphics_device->CreateCommandQueue(&queue, IID_PPV_ARGS(&fixture.display_queue))),
               "Streamline snapshot WARP queues initialize")) return;
  std::weak_ptr<int> retained;
  UINT slot = 0;
  uint64_t ready = 0;
  {
    Output output;
    if (!require(output.Initialize(fixture.application_queue.Get(), fixture.display_queue.Get(), chain,
                                   description.BufferCount, count) == S_OK,
                 "Streamline uses the existing staged snapshot ring")) return;
    const auto release = [&](Fixture* owner) { owner->block_old->Signal(5); };
    const std::unique_ptr<Fixture, decltype(release)> gate(&fixture, release);
    for (const auto external : {true, false}) {
      std::array<UINT, count> images{};
      for (auto& image : images) {
        if (!require(output.AdmitSnapshot(false, &slot, &ready, &image) == S_OK && output.PendingSnapshot(image) != nullptr,
                     "each admitted phase has an independently borrowed snapshot")) return;
      }
      Output::Transfer transfer;
      if (!require(output.PendingSnapshot(count) == nullptr
                       && output.BeginSnapshot(chain, images.back(), &transfer, nullptr, nullptr) == S_OK
                       && transfer.source == output.PendingSnapshot(images.back()) && retained.expired(),
                   "B owns the current display copy and completed inputs are reclaimed on reuse")) return;
      const auto copied = transfer.fence_value;
      auto stale = transfer;
      --stale.fence_value;
      check(output.SealPresentation(&stale, nullptr, 0, {}) == DXGI_ERROR_INVALID_CALL
                && output.SealPresentation(&transfer, nullptr, 1, {}) == E_INVALIDARG,
            "stale or incomplete submission receipts cannot consume the current transfer");
      if (!external && !require(SUCCEEDED(fixture.display_queue->Wait(fixture.block_old.Get(), 2)),
                               "hold the presenting queue after its copy")) return;
      auto inputs = std::make_shared<int>(1);
      retained = inputs;
      if (!require(output.SealPresentation(&transfer, external ? fixture.block_old.Get() : nullptr,
                                           external ? 1 : 0, std::move(inputs)) == S_OK
                       && transfer.fence_value > copied && !retained.expired()
                       && output.SealPresentation(&transfer, nullptr, 0, {}) == DXGI_ERROR_INVALID_CALL,
                   "one seal extends the copy through the last external or presenting-queue read")) return;
      for (const auto image : images) {
        output.ReleaseSnapshot(image, transfer.fence_value);
        check(output.PendingSnapshot(image) == nullptr, "released snapshots cannot be borrowed");
      }
      UINT next = 0;
      check(Await([&] { return output.Fence()->GetCompletedValue() == copied; })
                && !output.DisplayIdle() && !output.SnapshotWritable() && !retained.expired()
                && output.AdmitSnapshot(false, &slot, &ready, &next) == DXGI_ERROR_WAS_STILL_DRAWING,
            "finishing B's copy alone cannot release any phase or guide");
      check(output.WaitForPresentation(0) == DXGI_ERROR_WAIT_TIMEOUT
                && output.WaitForPresentation(1) == DXGI_ERROR_WAIT_TIMEOUT,
            "a blocked presentation times out both polling and waiting for its final read");
      if (!require(SUCCEEDED(fixture.block_old->Signal(external ? 1 : 2))
                       && output.WaitForPresentation(4000) == S_OK && output.DisplayIdle(),
                   "a timed-out presentation can still retire after the held fence is released")) return;
      if (external) {
        check(output.SnapshotWritable(count) && retained.expired(),
              "checking admission reclaims all four snapshots and guides before allocator reuse");
      }
    }
    std::weak_ptr<int> older;
    for (const UINT value : {3u, 4u}) {
      UINT image = 0;
      Output::Transfer transfer;
      auto inputs = std::make_shared<int>(1);
      older = retained;
      retained = inputs;
      if (!require(output.AdmitSnapshot(false, &slot, &ready, &image) == S_OK
                       && output.BeginSnapshot(chain, image, &transfer, nullptr, nullptr) == S_OK
                       && output.SealPresentation(&transfer, fixture.block_old.Get(), value, std::move(inputs)) == S_OK,
                   "two display copies can hold independent input leases")) return;
      output.ReleaseSnapshot(image, transfer.fence_value);
    }
    if (!require(!older.expired() && !retained.expired() && SUCCEEDED(fixture.block_old->Signal(3))
                     && Await([&] { return output.SnapshotWritable(count - 1); })
                     && older.expired() && !retained.expired() && !output.SnapshotWritable(count),
                 "admission collects the retired input without releasing a younger reader")) return;
    if (!require(SUCCEEDED(fixture.block_old->Signal(4)) && Await([&] { return output.DisplayIdle(); }),
                 "retire the younger reader without another admission")) return;
  }
  check(retained.expired(), "closing the staged output releases its last guide lease");

  {
    Output output;
    Microsoft::WRL::ComPtr<ID3D12Fence> held_producer;
    const auto release = [](ID3D12Fence* gate) { gate->Signal(1); };
    std::unique_ptr<ID3D12Fence, decltype(release)> release_producer(nullptr, release);
    if (!require(output.Initialize(fixture.application_queue.Get(), fixture.display_queue.Get(), chain,
                                   description.BufferCount, count) == S_OK
                     && SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                                                       IID_PPV_ARGS(&held_producer))),
                 "prepare a real blocked staging producer")) return;
    release_producer.reset(held_producer.Get());
    UINT image = 0;
    Output::Transfer transfer;
    if (!require(SUCCEEDED(fixture.application_queue->Wait(held_producer.Get(), 1))
                     && output.AdmitSnapshot(false, &slot, &ready, &image) == S_OK,
                 "snapshot accepted while Intel's producer queue has not completed")) return;
    auto enqueued = std::async(std::launch::async, [&] {
      const auto began = output.BeginSnapshot(chain, image, &transfer, nullptr, nullptr, nullptr, nullptr, true);
      return began == S_OK ? output.SealPresentation(&transfer, nullptr, 0, {}) : began;
    });
    const bool early = enqueued.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    const bool held = early && output.WaitForPresentation(0) == DXGI_ERROR_WAIT_TIMEOUT;
    release_producer.reset();
    if (!require(enqueued.get() == S_OK && early && held,
                 "Streamline client Present can queue its copy without reading the unfinished snapshot")) return;
    output.ReleaseSnapshot(image, transfer.fence_value);
    if (!require(Await([&] { return output.DisplayIdle(); }) && output.SnapshotWritable(count),
                 "a successful producer release retires the copy and reopens all slots")) return;
  }

  {
    Output output;
    const auto release = [](Fixture* owner) { owner->block_old->Signal(6); };
    std::unique_ptr<Fixture, decltype(release)> gate(&fixture, release);
    UINT image = 0;
    Output::Transfer transfer;
    if (!require(output.Initialize(fixture.application_queue.Get(), fixture.display_queue.Get(), chain,
                                   description.BufferCount, count) == S_OK
                     && output.AdmitSnapshot(false, &slot, &ready, &image) == S_OK
                     && output.BeginSnapshot(chain, image, &transfer, nullptr, nullptr) == S_OK
                     && output.SealPresentation(&transfer, fixture.block_old.Get(), 6, {}) == S_OK,
                 "hold an independent presentation across a terminal failure")) return;
    output.ReleaseSnapshot(image, transfer.fence_value);
    std::promise<HRESULT> poll;
    auto started = poll.get_future();
    auto waiter = std::async(std::launch::async, [&] {
      poll.set_value(output.WaitForPresentation(0));
      return output.WaitForPresentation(4000);
    });
    const bool blocked = started.wait_for(std::chrono::seconds(1)) == std::future_status::ready
        && started.get() == DXGI_ERROR_WAIT_TIMEOUT
        && waiter.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout;
    if (!blocked) gate.reset();
    output.Fail(E_FAIL);
    const bool woke = waiter.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    gate.reset();
    check(blocked && woke && waiter.get() == E_FAIL && output.WaitForPresentation(0) == E_FAIL,
          "terminal failure wakes the presentation waiter before the GPU gate opens and remains latched");
  }

  // Forward real copies and signals to WARP, rejecting just the extra Wait
  // or Signal. The synthetic external fence can only finish via a CPU wait.
  using Com = Fixture::Com;
  fixture.queue.Set(7, +[](Com* self, REFIID iid, void** out) {
    return Fixture::Get(self).display_queue->GetDevice(iid, out);
  });
  fixture.queue.Set(10, +[](Com* self, UINT n, ID3D12CommandList* const* lists) {
    Fixture::Get(self).display_queue->ExecuteCommandLists(n, lists);
  });
  fixture.queue.Set(14, +[](Com* self, ID3D12Fence* fence, UINT64 value) -> HRESULT {
    auto& owner = Fixture::Get(self);
    owner.signals.push_back(value);
    if (std::exchange(owner.fail_signal, false)) return E_ACCESSDENIED;
    return owner.display_queue->Signal(fence, value);
  });
  fixture.queue.Set(15, +[](Com*, ID3D12Fence*, UINT64) -> HRESULT { return E_ACCESSDENIED; });
  fixture.queue.Set(16, +[](Com* self, UINT64* frequency) {
    return Fixture::Get(self).display_queue->GetTimestampFrequency(frequency);
  });
  fixture.queue.Set(17, +[](Com* self, UINT64* gpu, UINT64* cpu) {
    return Fixture::Get(self).display_queue->GetClockCalibration(gpu, cpu);
  });
  fixture.fence.Set(9, +[](Com* self, UINT64 value, HANDLE event) -> HRESULT {
    if (event != nullptr) return E_INVALIDARG;
    self->mock->completed = value;
    return S_OK;
  });
  for (const auto reject_wait : {true, false}) {
    fixture.signals.clear();
    {
      Output output;
      UINT image = 0;
      Output::Transfer transfer;
      if (!require(output.Initialize(fixture.application_queue.Get(), fixture.queue.As<ID3D12CommandQueue>(),
                                     chain, description.BufferCount, count) == S_OK
                       && output.AdmitSnapshot(false, &slot, &ready, &image) == S_OK
                       && output.BeginSnapshot(chain, image, &transfer, nullptr, nullptr) == S_OK,
                   "copy succeeds before the injected presentation error")) return;
      fixture.fail_signal = !reject_wait;
      auto inputs = std::make_shared<int>(1);
      retained = inputs;
      check(output.SealPresentation(&transfer, reject_wait ? fixture.fence.As<ID3D12Fence>() : nullptr,
                                    reject_wait ? 7 : 0, std::move(inputs)) == E_ACCESSDENIED,
            "a failed presentation Wait or Signal is reported");
      output.ReleaseSnapshot(image, transfer.fence_value);
      check(!output.SnapshotWritable() && !retained.expired() && output.WaitForPresentation(0) == E_ACCESSDENIED
                && output.AdmitSnapshot(false, &slot, &ready, &image) == E_ACCESSDENIED,
            "a terminal fence error stops admission and preserves the GPU lease");
    }
    check(retained.expired() && (reject_wait ? fixture.completed == 7 : fixture.signals == std::vector<uint64_t>{1, 2, 2}),
          "destruction drains the unqueued reader or retries the failed display signal");
  }

  namespace backend = standalone_xefg_handoff_cases::backend;
  namespace adapter = backend::standalone_xefg_present;
  namespace sdk = backend::standalone_xefg;
  namespace staged = backend::standalone_xefg_output;
  // Hold both images until the CPU queues the pair, then release them in opposite orders.
  enum class PairFence { BASE_FIRST, INTERPOLATION_FIRST, REJECT_BASE };
  for (const auto order : {PairFence::BASE_FIRST, PairFence::INTERPOLATION_FIRST, PairFence::REJECT_BASE}) {
    const bool base_first = order == PairFence::BASE_FIRST;
    // Forward only the two expected waits. A wrong value would strand the WARP queue on teardown.
    Com display{&fixture};
    display.entries = fixture.queue.entries;
    display.Set(15, +[](Com* self, ID3D12Fence* fence, UINT64 value) -> HRESULT {
      auto& owner = Fixture::Get(self);
      if (std::erase(owner.waits, std::pair{fence, value}) != 1) return E_INVALIDARG;
      return owner.display_queue->Wait(fence, value);
    });
    display.Set(10, +[](Com* self, UINT n, ID3D12CommandList* const* lists) {
      auto& owner = Fixture::Get(self);
      if (owner.waits.empty()) {
        ++owner.executed;
      }
      owner.display_queue->ExecuteCommandLists(n, lists);
    });

    constexpr uint64_t UNBLOCK_VALUE = 2;
    sdk::ComPtr<ID3D12Fence> producer;
    staged::BaseFrame base{.ready_value = UNBLOCK_VALUE};
    Output output;
    if (!require(output.Initialize(fixture.application_queue.Get(), display.As<ID3D12CommandQueue>(), chain,
                                   description.BufferCount, count) == S_OK
                     && SUCCEEDED(output.GetBuffer(1, IID_PPV_ARGS(&base.image)))
                     && SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&producer)))
                     && SUCCEEDED(fixture.graphics_device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                                                       IID_PPV_ARGS(&base.ready_fence))),
                 "prepare independent I and retained B fences")) return;
    const auto release = [](ID3D12Fence* fence) { fence->Signal(UNBLOCK_VALUE); };
    std::unique_ptr<ID3D12Fence, decltype(release)> interpolation(producer.Get(), release);
    std::unique_ptr<ID3D12Fence, decltype(release)> ingress(base.ready_fence.Get(), release);
    UINT image = 0;
    if (!require(SUCCEEDED(fixture.application_queue->Wait(producer.Get(), UNBLOCK_VALUE))
                     && output.AdmitSnapshot(false, &slot, &ready, &image) == S_OK && slot != 1,
                 "the pending interpolation uses a different image from the retained base")) return;

    fixture.signals.clear();
    fixture.waits = {{output.HandoffFence(), ready}};
    if (order != PairFence::REJECT_BASE) {
      fixture.waits.emplace_back(base.ready_fence.Get(), base.ready_value);
    }
    const auto executed = fixture.executed;
    Output::Transfer transfer;
    auto inputs = std::make_shared<int>(1);
    retained = inputs;
    auto submitted = std::async(std::launch::async, [&] {
      const auto result = output.BeginSnapshot(chain, image, &transfer, nullptr, nullptr, nullptr, &base, true);
      if (result != S_OK) return result;
      return output.SealPresentation(&transfer, nullptr, 0, std::move(inputs));
    });
    const bool early = submitted.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    if (!early) {
      // A CPU wait must be released before joining the worker, including on regression.
      interpolation.reset();
      ingress.reset();
    }
    const auto result = submitted.get();
    if (order == PairFence::REJECT_BASE) {
      if (!require(early && result == E_INVALIDARG && fixture.executed == executed && fixture.waits.empty()
                       && fixture.signals == std::vector<uint64_t>{1} && output.WaitForPresentation(0) == E_INVALIDARG,
                   "a refused B fence retires the queued I wait without executing a copy")) return;
      continue;
    }
    if (!require(result == S_OK && early && fixture.executed == executed + 1
                     && transfer.source == base.image.Get(),
                 "both dependencies precede the retained B copy without stopping the CPU")) return;
    output.ReleaseSnapshot(image, transfer.fence_value);
    auto& first = (base_first ? ingress : interpolation);
    first.reset();
    auto* released = (base_first ? base.ready_fence.Get() : output.HandoffFence());
    const auto expected = (base_first ? base.ready_value : ready);
    if (!require(Await([&] { return released->GetCompletedValue() == expected; })
                     && output.WaitForPresentation(0) == DXGI_ERROR_WAIT_TIMEOUT
                     && output.Fence()->GetCompletedValue() == 0 && !output.SnapshotWritable(count) && !retained.expired(),
                 "one ready image cannot retire the copy, interpolation slot or input lease")) return;
    interpolation.reset();
    ingress.reset();
    if (!require(output.WaitForPresentation(4000) == S_OK && output.DisplayIdle() && output.SnapshotWritable(count)
                     && retained.expired(), "the pair and its inputs retire once both images are ready")) return;
  }

  constexpr UINT waitable = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
  struct Latency : Fixture {
    UINT physical_calls = 0;
    UINT latency = 0;
    UINT disable_calls = 0;
    UINT windowed_calls = 0;
    HRESULT disable_result = S_OK;
    bool disabled = false;
  };
  struct Proxy final : staged::PresentationProxy {
    Latency* state = nullptr;
    HRESULT Create(IDXGIFactory2*, IUnknown*, HWND window, const DXGI_SWAP_CHAIN_DESC1* desc,
                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1** out) noexcept override {
      state = reinterpret_cast<Latency*>(window);
      ++state->creations;
      state->physical_desc = *desc;
      return state->proxy.Give(reinterpret_cast<void**>(out));
    }
    HRESULT Disable() noexcept override {
      ++state->disable_calls;
      state->disabled = SUCCEEDED(state->disable_result);
      return state->disable_result;
    }
  };
  for (const UINT flags : {0u, waitable}) {
    Latency state;
    if (!require(SUCCEEDED(state.InitializeFixture(description)), "initialize the latency receiver")) return;
    state.proxy.Set(10, +[](Com* self, BOOL enabled, IDXGIOutput* target) -> HRESULT {
      auto& window = *static_cast<Latency*>(self->mock);
      ++window.windowed_calls;
      if (enabled || target != nullptr || !std::exchange(window.disabled, false)) return E_UNEXPECTED;
      return window.windowed_calls == 1 ? DXGI_STATUS_MODE_CHANGE_IN_PROGRESS : S_OK;
    });
    state.proxy.Set(31, +[](Com* self, UINT value) -> HRESULT {
      auto& target = *static_cast<Latency*>(self->mock);
      ++target.physical_calls;
      target.latency = value;
      return S_OK;
    });
    state.proxy.Set(32, +[](Com* self, UINT* value) -> HRESULT {
      auto& target = *static_cast<Latency*>(self->mock);
      ++target.physical_calls;
      *value = target.latency;
      return S_OK;
    });
    state.proxy.Set(33, +[](Com* self) -> HANDLE {
      ++static_cast<Latency*>(self->mock)->physical_calls;
      return CreateEventW(nullptr, TRUE, FALSE, nullptr);
    });
    const auto physical = std::make_shared<staged::PhysicalOutput>(true, std::make_shared<Proxy>(), flags);
    const auto open = [&](const DXGI_SWAP_CHAIN_DESC1& request, IDXGISwapChain1** output) {
      auto window = reinterpret_cast<HWND>(&state);
      sdk::ComPtr<staged::Factory> factory;
      factory.Attach(new staged::Factory(window, state.factory.Get(), nullptr, state.graphics_device.Get(),
          &Fixture::CreatePhysical, &staged::SwapChain::Wrap,
          std::make_shared<staged::Timing>(state.application_queue.Get(), physical), nullptr, false, physical));
      return factory->CreateSwapChainForHwnd(state.application_queue.Get(), window, &request, nullptr, nullptr, output);
    };
    sdk::ComPtr<IDXGISwapChain1> receiver, base;
    if (!require(open(description, &receiver) == S_OK && state.physical_desc.Flags == flags
                     && physical->ProxyPacesLatency() == (flags == 0)
                     && staged::SwapChain::Wrap(physical->Chain(), state.factory.Get(), state.application_queue.Get(),
                            physical->DisplayQueue(), std::make_shared<staged::Timing>(
                                state.application_queue.Get(), physical, false).get(), &base) == S_OK,
                 "only the game request sets the physical Streamline waitable bit")) return;
    auto* host = static_cast<staged::SwapChain*>(base.Get());
    auto* intel = static_cast<staged::SwapChain*>(receiver.Get());
    DXGI_SWAP_CHAIN_DESC1 visible{};
    UINT limit = 0;
    using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
    const Handle virtual_slot(intel->GetFrameLatencyWaitableObject(), &CloseHandle);
    check(intel->GetDesc1(&visible) == S_OK && visible.Flags == waitable && virtual_slot != nullptr
              && WaitForSingleObject(virtual_slot.get(), 0) == WAIT_OBJECT_0
              && intel->SetMaximumFrameLatency(1) == S_OK && intel->GetMaximumFrameLatency(&limit) == S_OK
              && limit == 1 && state.physical_calls == 0, "Intel always owns a virtual waitable and latency limit");
    const Handle actual(host->GetFrameLatencyWaitableObject(), &CloseHandle);
    const auto expected = (flags ? S_OK : DXGI_ERROR_INVALID_CALL);
    check(host->GetDesc1(&visible) == S_OK && visible.Flags == flags && (actual != nullptr) == (flags != 0)
              && host->SetMaximumFrameLatency(2) == expected && host->GetMaximumFrameLatency(&limit) == expected
              && state.physical_calls == (flags ? 3u : 0u) && (!flags || limit == 2),
          "the host never touches an unrequested physical latency handle or limiter");
    if (!require(host->SetFullscreenState(FALSE, nullptr) == DXGI_ERROR_INVALID_CALL
                     && state.disable_calls == 0 && state.windowed_calls == 0 && physical->CanPresent(intel),
                 "a non-writer cannot disable Streamline or forward windowed control")) return;
    state.disable_result = E_ACCESSDENIED;
    if (!require(intel->SetFullscreenState(FALSE, nullptr) == E_ACCESSDENIED
                     && state.disable_calls == 1 && state.windowed_calls == 0 && physical->CanPresent(intel),
                 "a failed Streamline disable prevents the native windowed call")) return;
    state.disable_result = S_OK;
    receiver.Reset();
    // A pending B reuses its physical copy only while the output epoch is unchanged.
    state.old_callbacks = standalone_xefg_handoff_cases::OldCallbacks::STAGED_RETRY;
    {
      staged::BaseFrame seed, retry;
      if (!require(physical->ChangeWriter(nullptr, host)
                       && host->GetBuffer(0, IID_PPV_ARGS(&seed.image)) == S_OK
                       && host->GetBuffer(1, IID_PPV_ARGS(&retry.image)) == S_OK
                       && host->PresentRetainedBase(seed) == S_OK
                       && host->PresentRetainedBase(retry) == DXGI_ERROR_WAS_STILL_DRAWING,
                   "the host retains a copied B across native backpressure")) return;
      if (!require(state.physical_buffer_lookups == 2
                       && host->SetFullscreenState(FALSE, nullptr) == DXGI_STATUS_MODE_CHANGE_IN_PROGRESS
                       && host->SetFullscreenState(FALSE, nullptr) == S_OK
                       && state.disable_calls == 3 && state.windowed_calls == 2 && physical->CanPresent(host)
                       && host->PresentRetainedBase(retry) == S_OK && state.presented == 2
                       && state.physical_buffer_lookups == 2,
                   "repeated windowed calls disable Streamline first and preserve native status, writer and B copy")) return;
    }
    if (!require(host->ResizeBuffers(description.BufferCount, 40, 40, description.Format, waitable) == S_OK
                     && physical->RefreshDescription(&visible) == S_OK && visible.Flags == flags,
                 "host resize preserves the original physical waitable contract")) return;
    visible.Flags |= waitable;
    check(open(visible, &receiver) == S_OK && receiver->GetDesc1(&visible) == S_OK
              && visible.Flags == waitable && state.creations == 1, "Intel reuses the resized chain with its virtual flag");
  }
  fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
  fixture.runtime->compatibility_capacity = 3;
  fixture.requested = 3;
  const backend::CreateWindowDx12 create{.queue = fixture.application_queue.Get(), .factory = fixture.factory.Get(),
      .window = reinterpret_cast<HWND>(&fixture), .description = &description};
  sdk::ComPtr<IDXGISwapChain4> frontend;
  auto* previous = std::exchange(Fixture::active, &fixture);
  const auto close = [&](Fixture* state) {
    state->teardown.store(true);
    frontend.Reset();
    adapter::TryDestroy(state->owner);
    Fixture::active = previous;
  };
  const std::unique_ptr<Fixture, decltype(close)> scope(&fixture, close);
  {
    struct RefusedSession final : sdk::streamline::Session {
      unsigned creates = 0, closes = 0;
      void* retired = nullptr;
      HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                     const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1** output) noexcept override {
        ++creates;
        *output = nullptr;
        return E_NOTIMPL;
      }
      HRESULT Close() noexcept override { return ++closes == 1 ? E_FAIL : S_OK; }
    };
    const auto session = std::make_shared<RefusedSession>();
    const adapter::Options options{
        .retirement_failure = +[](void* owner, xefg_swapchain_result_t result, void* context) noexcept {
          if (result == XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE) static_cast<RefusedSession*>(context)->retired = owner;
        },
        .context = session.get(), .settings = {.interpolations = fixture.requested.load()},
        .create_paced_output = &Fixture::CreatePhysical, .select_base = &Fixture::Select,
        .streamline_presentation = true, .streamline_session = session};
    bool deferred = false;
    const auto result = adapter::Create(&create, options, &fixture.owner, &frontend, nullptr, &deferred, fixture.runtime);
    if (!require(result == backend::WindowResult::FAILED && deferred && fixture.owner == nullptr && frontend == nullptr
                     && session->creates == 1 && session->closes == 1 && session->retired != nullptr
                     && fixture.creations == 0 && fixture.ll_destroys == 1,
                 "failed unpublished Streamline shutdown transfers the owner to retirement before fallback")) return;
    if (!require(adapter::TryDestroy(session->retired) && session->closes == 2 && fixture.ll_destroys == 1,
                 "retry closes the retained session without destroying XeLL twice while local options still exist")) return;
  }
  if (!require(Fixture::Create(&create, &fixture.owner, &frontend) == backend::WindowResult::READY
                   && adapter::BeginResizeChecked(fixture.owner) == S_OK
                   && adapter::ResizeBuffers(fixture.owner, description.BufferCount, 40, 40,
                                             description.Format, description.Flags) == S_OK
                   && adapter::EndResize(fixture.owner, create.color_space) == backend::WindowResult::READY
                   && Fixture::Select(fixture.owner),
               "DX12 resize gives the retained chain to the host while the replacement starts")) return;
  auto& owner = *static_cast<adapter::Owner*>(fixture.owner);
  auto& handoff = *owner.handoff;
  if (!require(Await([&] { return handoff.ready.load(); }) && handoff.result >= 0 && !handoff.setup.managed_dx11_bridge,
               "the replacement DX12 receiver is ready to take back the same chain")) return;
  // WARP cannot initialize DLSS-G. Exercise the session-specific handback
  // policy only after creating both receivers on the regular staged path.
  struct Session final : sdk::streamline::Session {
    using sdk::streamline::Session::CompleteProvider;
    HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept override {
      return E_NOTIMPL;
    }
  };
  for (const auto failure : {sl::Result::eErrorNGXFailed, sl::Result::eErrorFeatureNotSupported}) {
    Session activation;
    activation.CompleteProvider(true, true, {}, {.presented = 1, .tagged = true, .enabled = true,
                                                  .reset = true, .state_valid = true});
    activation.CompleteProvider(true, true, {}, {.result = sl::Result::eErrorInvalidState, .stage = "frame_pending"});
    activation.CompleteProvider(true, true, {}, {.result = sl::Result::eWarnOutOfVRAM,
                                                  .activation_result = sl::Result::eWarnOutOfVRAM});
    check(!activation.Unavailable(), "warmup B, a pending token and a memory warning allow the next source");
    activation.CompleteProvider(true, true, {}, {.presented = 1, .tagged = true, .state_valid = true,
                                                  .result = failure, .activation_result = failure});
    check(activation.Unavailable(), "a failed DLSS-G activation suspends generation even after B was accepted");
  }
  {
    const sdk::streamline::Receipt refused{.presented = 1, .tagged = true, .state_valid = true,
        .result = sl::Result::eErrorInvalidParameter, .activation_result = sl::Result::eErrorInvalidParameter,
        .stage = "slDLSSGSetOptions"};
    Session live;
    live.EnableLiveMultiplier(true);
    live.CompleteProvider(true, true, {}, refused, S_OK, 4);
    check(!live.Unavailable() && live.TakeRejectedInterpolations() == 4 && live.TakeRejectedInterpolations() == 0,
        "a refused live rate that sent only B yields one recoverable refusal");
    live.CompleteProvider(true, true, {.incomplete = true}, refused, S_OK, 4);
    check(live.Unavailable(), "a late-provider hazard remains a terminal failure");
  }
  const auto session = std::make_shared<Session>();
  // Hold B inside physical Present until SelectBase has applied the requested
  // count and released the owner lock. This avoids timing the handoff wait.
  fixture.runtime->xefgSwapChainSetNumInterpolatedFrames = +[](xefg_swapchain_handle_t, uint32_t requested) {
    Fixture::active->sdk_interpolations = requested;
    Fixture::active->tail_boundary_entered.store(requested == 3);
    return XEFG_SWAPCHAIN_RESULT_SUCCESS;
  };
  fixture.proxy.Set(8, +[](Com* self, UINT interval, UINT flags) -> HRESULT {
    auto& state = Fixture::Get(self);
    ++state.old_physical_attempts;
    if (!Await([&] {
          return state.teardown.load() || (state.tail_boundary_entered.load()
              && std::shared_lock(static_cast<adapter::Owner*>(state.owner)->mutex, std::try_to_lock).owns_lock());
        })) return E_UNEXPECTED;
    return state.RecordPhysical(interval, flags, standalone_xefg_handoff_cases::Output::BASE);
  });
  constexpr std::array<std::pair<bool, UINT>, 3> attempts{{{false, 0}, {true, DXGI_PRESENT_DO_NOT_WAIT}, {true, 0}}};
  for (const auto& [hosted, flags] : attempts) {
    handoff.setup.streamline_session = (hosted ? session : nullptr);
    if (!require(handoff.replacement->ApplySettings({.interpolations = 2}).applied_interpolations == 2
                     && adapter::Present(fixture.owner, 0, 0, nullptr) == S_OK
                     && Await([&] { return fixture.old_physical_attempts == handoff.base_outputs; }),
                 "the ready receiver encounters an accepted host B still inside physical Present")) return;
    const bool host = Fixture::SelectWithFlags(fixture.owner, flags);
    if (!require(host == (!hosted || flags != 0) && host == handoff.base_active
                     && Await([&] { return fixture.presented == handoff.base_outputs; }),
                 "only blocking Streamline handback drains B, preserving ordinary DX12 and DO_NOT_WAIT")) return;
  }
  check(owner.window != nullptr && owner.window->StagedPresenter() != nullptr && fixture.creations == 1
            && handoff.setup.retained_output->CanPresent(owner.window->StagedPresenter()) && fixture.presented == attempts.size(),
        "the replacement owns the same chain with exactly one host B per selection");
  if (owner.window == nullptr || owner.window->StagedPresenter() == nullptr) return;
  auto* old_writer = owner.window->StagedPresenter();
  std::atomic_bool submission_held = false, release_submission = false;
  std::thread blocker([&] {
    auto lock = handoff.setup.retained_output->LockSubmission();
    submission_held.store(lock.owns_lock());
    Await([&] { return release_submission.load(); });
  });
  const bool held = Await([&] { return submission_held.load(); });
  const bool moved = held && owner.window->TryHandoffTo(handoff.base.Get(), nullptr, true, true);
  release_submission.store(true);
  blocker.join();
  check(held && !moved && handoff.setup.retained_output->CanPresent(old_writer),
        "DO_NOT_WAIT leaves the old writer untouched while the actual physical submission lock is held");
}
}  // namespace xefg_staged_seal_cases
