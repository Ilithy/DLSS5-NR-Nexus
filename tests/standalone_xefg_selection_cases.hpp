/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string_view>
#include <thread>

#include "standalone_xefg_handoff_cases.hpp"
#include "temporal/software_flip_queue.hpp"

namespace standalone_xefg_selection_cases {
namespace handoff = standalone_xefg_handoff_cases;
namespace adapter = handoff::adapter;
namespace backend = handoff::backend;
namespace dxgi = handoff::dxgi;
namespace sdk = handoff::sdk;
using handoff::ComPtr;
using handoff::Output;

struct Selection {
  std::string_view name;
  UINT interpolations;
  sdk::PacingMode mode;
  backend::PacingOwner available_owner;
  bool software = false;
};

inline constexpr Selection LEGACY{"2x", 1, sdk::PacingMode::DRIVER_PREFERRED, backend::PacingOwner::NEXUS};
inline constexpr std::array SELECTIONS{
    LEGACY,
    Selection{"3x Intel", 2, sdk::PacingMode::INTEL_SDK, backend::PacingOwner::INTEL_SDK},
    Selection{"3x NVIDIA", 2, sdk::PacingMode::NVIDIA_DRIVER, backend::PacingOwner::UNCONFIRMED},
    Selection{"4x Intel", 3, sdk::PacingMode::INTEL_SDK, backend::PacingOwner::INTEL_SDK},
    Selection{"4x NVIDIA", 3, sdk::PacingMode::NVIDIA_DRIVER, backend::PacingOwner::UNCONFIRMED},
};

struct Fixture : handoff::Fixture {
  ~Fixture() {
    if (block_old != nullptr) block_old->Signal(2);
    frontend.Reset();
    runtime->direct_attached = false;
  }

  bool Initialize(const Selection& cold, handoff::OldCallbacks callbacks = handoff::OldCallbacks::CONFIGURED_GROUP,
                  uint32_t profile_capacity = 3) {
    auto& fixture = *this;
    handoff::Fixture::active = &fixture;
    fixture.requested = cold.interpolations;
    fixture.requested_pacing = cold.mode;
    fixture.expect_software_cold = cold.software;
    fixture.simulate_interpolation = true;
    fixture.old_callbacks = callbacks;
    fixture.runtime->image_state = sdk::compatibility::State::ENABLED;
    fixture.runtime->compatibility_capacity = profile_capacity;

    const DXGI_SWAP_CHAIN_DESC1 description{
        .Width = 32, .Height = 32, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = fixture.queue_capacity,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    constexpr D3D12_COMMAND_QUEUE_DESC direct{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    if (FAILED(fixture.InitializeFixture(description))
        || FAILED(fixture.graphics_device->CreateCommandQueue(&direct, IID_PPV_ARGS(&fixture.native_producer)))) {
      return false;
    }
    fixture.proxy.Set(22, +[](handoff::cases::Mock::Com* object, UINT interval, UINT flags,
                             const DXGI_PRESENT_PARAMETERS* parameters) -> HRESULT {
      auto& state = static_cast<Fixture&>(handoff::Fixture::Get(object));
      Output output = Output::UNEXPECTED;
      if (parameters != nullptr && parameters->DirtyRectsCount == 1) {
        const auto tag = parameters->pDirtyRects->left;
        if (tag > static_cast<LONG>(Output::BASE) && tag < static_cast<LONG>(Output::UNEXPECTED)) {
          output = static_cast<Output>(tag);
        }
      }
      if (output == Output::NEW_INTERPOLATION || output == Output::OLD_INTERPOLATION) {
        DWORD unobserved = 0;
        state.first_interpolation_thread.compare_exchange_strong(unobserved, GetCurrentThreadId());
      }
      return state.RecordPhysical(interval, flags, output);
    });
    fixture.proxy.Set(32, +[](handoff::cases::Mock::Com* object, UINT* latency) -> HRESULT {
      auto& state = static_cast<Fixture&>(handoff::Fixture::Get(object));
      ++state.latency_reads;
      if (!state.physical_capacity_known.load()) return DXGI_ERROR_UNSUPPORTED;
      *latency = state.queue_capacity;
      return S_OK;
    });
    fixture.proxy.Set(20, +[](handoff::cases::Mock::Com* object, HWND* window) -> HRESULT {
      *window = reinterpret_cast<HWND>(&handoff::Fixture::Get(object));
      return S_OK;
    });
    fixture.mock_init = fixture.runtime->xefgSwapChainD3D12InitFromSwapChainDesc;
    fixture.runtime->xefgSwapChainD3D12InitFromSwapChainDesc =
        +[](xefg_swapchain_handle_t handle, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* desc,
            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, ID3D12CommandQueue* sdk_queue, IDXGIFactory2* sdk_factory,
            const xefg_swapchain_d3d12_init_params_t* init) {
          auto& state = static_cast<Fixture&>(*handoff::Fixture::active);
          if (state.reject_interpolations != 0 && init->maxInterpolatedFrames == state.reject_interpolations) {
            ++state.rate_rejections;
            return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
          }
          state.sdk_init_queue = sdk_queue;
          auto* producer = (sdk_queue == state.application_queue.Get() ? state.native_producer.Get() : sdk_queue);
          return state.mock_init(handle, hwnd, desc, fullscreen, producer, sdk_factory, init);
        };

    constexpr backend::WindowFunctionsDx12 functions{
        .create = +[](const backend::CreateWindowDx12* info, void** context, IDXGISwapChain4** chain) noexcept {
          const auto result = handoff::Fixture::Create(info, context, chain);
          const auto& state = static_cast<const Fixture&>(*handoff::Fixture::active);
          if (result == backend::WindowResult::READY && *context != nullptr && !state.expect_software_cold) {
            auto& owner = *static_cast<adapter::Owner*>(*context);
            if (owner.handoff != nullptr) {
              // WARP can exercise the retained route without NVIDIA adapter detection.
              owner.handoff->native_application_queue = info->queue;
              owner.handoff->reload_compatibility = true;
            }
          }
          return result;
        },
        .prepare = +[](void* context, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
          return adapter::Prepare(context, frame, receipt);
        }, .disable = &adapter::Disable, .observe_present = &adapter::ObservePresent,
        .begin_resize = &adapter::BeginResize, .end_resize = &adapter::EndResize, .query = &adapter::Query,
        .destroy = &adapter::Destroy, .present = &adapter::Present};
    const dxgi::CreateFrontendDx12 info{
        .window = {.queue = fixture.application_queue.Get(), .factory = fixture.factory.Get(),
                   .window = reinterpret_cast<HWND>(static_cast<handoff::Fixture*>(&fixture)), .description = &description},
        .functions = functions,
        .callbacks = {.prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void*) noexcept {
          auto& state = *handoff::Fixture::active;
          frame->source_epoch = source->buffer_generation;
          frame->source_sequence = ++state.app_sources;
          frame->color_version = source->application_attempt;
          frame->motion = state.motion_texture.Get();
          frame->depth = state.depth_texture.Get();
          frame->enabled = state.dynamic_guides_available;
          frame->source_time_ns = sdk::sdk_direct::internal::ToNs(sdk::sdk_direct::Qpc());
          frame->nr_edited = true;
          return true;
        }, .submitted = +[](const dxgi::Dx12SourceFrame*, const backend::WindowReceiptDx12* receipt,
                            HRESULT result, void*) noexcept {
          auto& state = *handoff::Fixture::active;
          ++state.app_submissions;
          if (result == S_OK && receipt->source_sequence == state.app_sources) {
            ++state.accepted_app_submissions;
          }
          state.scheduled_interpolation = result == S_OK && receipt->generation_scheduled;
        }}};
    auto* create = new dxgi::FrontendDx12(info);
    frontend.Attach(create);
    // No vendor code is loaded. Keep the attachment flag scoped to this fake runtime.
    fixture.runtime->direct_attached = true;
    managed = static_cast<adapter::Owner*>(fixture.owner);
    if (!create->initialized || managed == nullptr || managed->handoff == nullptr) return false;
    if (cold.software && (native_queue_requests != 1 || managed->handoff->native_application_queue != application_queue)) {
      return false;
    }
    physical = managed->window->RetainPhysicalOutput();
    if (physical == nullptr) return false;
    original_queue = physical->DisplayQueue();
    original_chain = physical->Chain();
    return original_queue != nullptr && original_chain != nullptr;
  }

  HRESULT PresentSource(bool paint = false) {
    if (paint) {
      ComPtr<ID3D12Resource> color;
      if (const auto hr = frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color)); FAILED(hr)) {
        return hr;
      }
      if (const auto hr = app_marker.Begin(graphics_device.Get()); FAILED(hr)) return hr;
      app_marker.Paint(graphics_device.Get(), color.Get(), marker_rtv->GetCPUDescriptorHandleForHeapStart(), app_sources + 1);
      if (const auto hr = app_marker.Submit(application_queue.Get()); FAILED(hr)) return hr;
    }
    return frontend->Present(0, source_flags);
  }

  bool DrainAt(UINT expected) {
    return handoff::Await([&] { return presented.load() >= expected; })
        && SUCCEEDED(original_queue->Signal(display_progress.Get(), ++drained))
        && handoff::Await([&] { return display_progress->GetCompletedValue() >= drained; })
        && creations == 1 && physical->Chain() == original_chain && physical->DisplayQueue() == original_queue
        && presented.load() == expected;
  }

  bool SubmitSource() {
    first_interpolation_thread = 0;
    const UINT first_output = presented.load();
    const UINT prior_source = accepted_app_submissions;
    auto result = PresentSource();
    if (result == DXGI_ERROR_WAS_STILL_DRAWING && (source_flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
      if (!handoff::Await([&] {
            result = PresentSource();
            return result != DXGI_ERROR_WAS_STILL_DRAWING;
          })) return false;
    }
    if (result != S_OK || accepted_app_submissions != prior_source + 1) return false;
    const auto diagnostics = adapter::QueryDiagnostics(managed);
    const UINT interpolations = (scheduled_interpolation ? diagnostics.settings.applied_interpolations : 0);
    const UINT expected = first_output + interpolations + 1;
    if (!DrainAt(expected)) return false;
    for (UINT position = 0; position < interpolations; ++position) {
      if (physical_outputs[first_output + position] != Output::NEW_INTERPOLATION) return false;
    }
    return physical_outputs[expected - 1] == (interpolations > 0 ? Output::NEW_SDK_BASE : Output::BASE);
  }

  bool Select(const Selection& selection) {
    requested = selection.interpolations;
    requested_pacing = selection.mode;
    // The retained host may submit B during asynchronous context replacement.
    for (unsigned source = 0; source < 5; ++source) {
      if (!SubmitSource()) return false;
      if (managed->handoff->base_active) {
        if (!handoff::Await([&] { return managed->handoff->ready.load(); })) return false;
        continue;
      }
      const auto diagnostics = adapter::QueryDiagnostics(managed);
      if (diagnostics.settings.applied_interpolations != selection.interpolations
          || diagnostics.settings.requested.pacing_mode != selection.mode) continue;
      const bool native = selection.interpolations > 1 && !selection.software;
      if (managed->window->UsesNativeOutput() != native || managed->window->UsesNexusSoftwareOutput() != selection.software
          || managed->window->RetainPhysicalOutput() != physical
          || physical->CanPresent(managed->handoff->base.Get())) return false;
      if (native) {
        if (sdk_init_queue.Get() != application_queue.Get() || generation_queue.Get() != native_producer.Get()
            || sdk_chain.Get() == original_chain || original_queue == sdk_init_queue.Get()
            || original_queue == generation_queue.Get() || managed->window->CanResizeNativeInPlace()
            || !physical->CanPresent(managed->window.get())) return false;
      } else if (managed->window->StagedPresenter() == nullptr || sdk_init_queue == nullptr
                 || !physical->CanPresent(managed->window->StagedPresenter())) {
        return false;
      }
      if (selection.mode == sdk::PacingMode::NVIDIA_DRIVER) {
        return !scheduled_interpolation && diagnostics.pacing_owner == backend::PacingOwner::UNCONFIRMED;
      }
      if (selection.software && scheduled_interpolation) {
        const DWORD submitter = first_interpolation_thread.load();
        return submitter != 0 && submitter != GetCurrentThreadId() && handoff::Await([&] {
          return adapter::QueryDiagnostics(managed).pacing_owner == selection.available_owner;
        });
      }
      if (scheduled_interpolation && diagnostics.pacing_owner == selection.available_owner) {
        return true;
      }
    }
    return false;
  }

  std::atomic<DWORD> first_interpolation_thread{0};
  std::atomic_uint32_t latency_reads{0};
  std::atomic_bool physical_capacity_known{true};
  UINT queue_capacity = 3;
  UINT source_flags = 0;
  uint32_t reject_interpolations = 0;
  std::atomic_uint32_t rate_rejections{0};
  bool expect_software_cold = false;
  decltype(sdk::Runtime::xefgSwapChainD3D12InitFromSwapChainDesc) mock_init = nullptr;
  ComPtr<ID3D12CommandQueue> native_producer;
  ComPtr<ID3D12CommandQueue> sdk_init_queue;
  ComPtr<IDXGISwapChain4> frontend;
  adapter::Owner* managed = nullptr;
  std::shared_ptr<backend::standalone_xefg_output::PhysicalOutput> physical;
  ID3D12CommandQueue* original_queue = nullptr;
  IDXGISwapChain4* original_chain = nullptr;
  UINT drained = 0;
};

template <typename Check>
bool Run(const Check& check) {
  const auto run = [&](const Selection& from, const Selection& to, bool check_refusal) {
    Fixture fixture;
    if (!fixture.Initialize(LEGACY)) return false;
    if (!fixture.Select(LEGACY) || !fixture.Select(from) || !fixture.Select(to)) return false;
    if (!check_refusal) return true;
    const auto refusal = adapter::QueryDiagnostics(fixture.managed);
    return refusal.settings.pacing_unavailable && refusal.settings.pacing_attempt == sdk::PacingAttempt::DRIVER_UNAVAILABLE
        && fixture.SubmitSource() && !fixture.scheduled_interpolation
        && adapter::QueryDiagnostics(fixture.managed).pacing_owner == backend::PacingOwner::UNCONFIRMED
        && fixture.Select(from) && fixture.Select(to);
  };

  bool directed_passed = true;
  for (const auto& from : SELECTIONS) {
    for (const auto& to : SELECTIONS) {
      if (&from == &to) continue;
      const bool passed = run(from, to, false);
      if (!passed) {
        std::printf("FAIL selection %.*s -> %.*s\n",
                    static_cast<int>(from.name.size()), from.name.data(), static_cast<int>(to.name.size()), to.name.data());
        directed_passed = false;
      }
      check(passed, "directed XeFG selection preserves physical output and routes the selected source");
    }
  }
  check(run(SELECTIONS[1], SELECTIONS[2], true), "unavailable strict NVIDIA keeps B and retries after reselecting 3x Intel");
  check(run(SELECTIONS[3], SELECTIONS[4], true), "unavailable strict NVIDIA keeps B and retries after reselecting 4x Intel");
  check(run(SELECTIONS[2], {"3x Auto", 2, sdk::PacingMode::DRIVER_PREFERRED, backend::PacingOwner::INTEL_SDK}, false),
        "automatic 3x uses Intel after an unavailable strict NVIDIA selection");
  check(run(SELECTIONS[4], {"4x Auto", 3, sdk::PacingMode::DRIVER_PREFERRED, backend::PacingOwner::INTEL_SDK}, false),
        "automatic 4x uses Intel after an unavailable strict NVIDIA selection");
  using sdk::PacingMode;
  using backend::PacingOwner;
  constexpr Selection five{"5x Intel", 4, PacingMode::INTEL_SDK, PacingOwner::INTEL_SDK};
  constexpr Selection six{"6x Intel", 5, PacingMode::INTEL_SDK, PacingOwner::INTEL_SDK};
  Fixture higher;
  const bool cold = higher.Initialize(LEGACY, handoff::OldCallbacks::CONFIGURED_GROUP, sdk::MAX_OUTPUT_INTERPOLATIONS);
  const bool valid = cold && higher.Select(LEGACY) && higher.Select(five) && higher.Select(six);
  check(valid, "Intel 5x to 6x keeps the same physical writer and delivers every requested phase");
  check(valid && higher.Select({"6x NVIDIA", 5, PacingMode::NVIDIA_DRIVER, PacingOwner::UNCONFIRMED})
            && higher.Select({"6x Preferred", 5, PacingMode::DRIVER_PREFERRED, PacingOwner::INTEL_SDK}),
        "strict NVIDIA 6x reports its missing output capability; preferred 6x uses Intel on the same writer");
  Fixture live;
  live.live_multiplier = true;
  live.queue_capacity = sdk::MAX_OUTPUT_INTERPOLATIONS + 1;
  const bool loaded = live.Initialize(LEGACY, handoff::OldCallbacks::CONFIGURED_GROUP, sdk::MAX_OUTPUT_INTERPOLATIONS)
      && live.Select(LEGACY) && live.Select(five) && live.managed->window->UsesNativeOutput();
  live.source_flags = DXGI_PRESENT_DO_NOT_WAIT;
  const bool raised = loaded && live.Select(six);
  const bool lowered = raised && live.Select(LEGACY);
  const bool recovered = lowered && live.Select(five);
  check(loaded, "start a real native output writer in the nonblocking live-rate fixture");
  check(raised, "the idle native writer accepts a higher rate under continuous nonblocking Present");
  check(lowered, "the nonblocking route can return to the legacy pair");
  check(recovered,
        "continuous DO_NOT_WAIT presents can leave native output, adopt the higher rate, and return on one chain");
  if (recovered) {
    std::puts("PASS independent XeFG native receiver nonblocking live rate evidence=WARP+MOCK");
  }
  return directed_passed;
}

template <typename Check>
void RunDynamic(const Check& check) {
  Fixture fixture;
  if (!fixture.Initialize(LEGACY) || !fixture.SubmitSource() || !fixture.SubmitSource()) {
    check(false, "initialize and establish actual legacy fixed 2x on one physical writer");
    return;
  }
  fixture.requested_dynamic = {.enabled = true, .maximum = 4, .target_fps = 116};
  const auto status = [&] { return adapter::QueryDiagnostics(fixture.managed).dynamic; };
  const auto step = [&] { return fixture.SubmitSource(); };
  if (!step() || !handoff::Await([&] { return status().applied == 2; })) {
    check(false, "an Auto 2x intent requires a new actual physical I1 and B");
    return;
  }
  const auto enabled = status();
  check(enabled.intent != 0 && enabled.desired == 2 && enabled.applied == 2 && enabled.accepted_mask == 3
            && enabled.start == sdk::DynamicStart::CONFIRMED_OUTPUT,
        "the real adapter uses its last confirmed fixed pair to start a fresh Auto 2x intent");
  fixture.dynamic_guides_available = false;
  check(step() && handoff::Await([&] { return status().delivery == sdk::DynamicDelivery::BASE_ONLY; })
            && status().intent == enabled.intent && status().desired == 2 && status().applied == 0
            && status().last_confirmed == 2 && status().accepted_mask == 1,
        "a real base-only source does not advertise the preceding Auto 2x pair");
  fixture.dynamic_guides_available = true;
  check(step() && step() && handoff::Await([&] { return status().applied == 2; })
            && status().intent == enabled.intent && status().accepted_mask == 3,
        "the same intent recovers only after its own new physical I1 and B");
  fixture.requested_dynamic.enabled = false;
  check(step() && status().intent == 0 && fixture.requested == 1 && fixture.physical->Chain() == fixture.original_chain,
        "disabling XeFG Auto restores the saved ordinary legacy mode on the original chain");
}

template <typename Check>
void RunSoftware(const Check& check) {
  using backend::PacingOwner;
  using sdk::PacingMode;
  constexpr Selection software_3{"3x Software", 2, PacingMode::NEXUS_SOFTWARE, PacingOwner::NEXUS, true};
  constexpr Selection software_4{"4x Software", 3, PacingMode::NEXUS_SOFTWARE, PacingOwner::NEXUS, true};
  constexpr Selection software_5{"5x Software", 4, PacingMode::NEXUS_SOFTWARE, PacingOwner::NEXUS, true};
  constexpr Selection software_6{"6x Software", 5, PacingMode::NEXUS_SOFTWARE, PacingOwner::NEXUS, true};
  constexpr Selection legacy_with_preference{"2x with saved Software", 1, PacingMode::NEXUS_SOFTWARE, PacingOwner::NEXUS};
  {
    namespace output = backend::standalone_xefg_output;
    using Gate = output::SoftwareFlipQueue;
    check(Gate::SupportsMode(0, DXGI_PRESENT_ALLOW_TEARING) && Gate::SupportsMode(1, 0)
              && !Gate::SupportsMode(1, DXGI_PRESENT_ALLOW_TEARING),
          "software can gate sync-one or tearing at sync-zero, and rejects sync-one with tearing");
    Fixture fixture;
    if (!fixture.Initialize(software_3)) {
      check(false, "software gate fixture creates independent WARP copy and display queues");
      return;
    }
    output::Timing timing(fixture.application_queue.Get(), fixture.physical, true, 2, nullptr, true, nullptr, true);
    Gate worker;
    auto* const copy = fixture.application_progress.Get();
    auto* const queue = fixture.original_queue;
    auto* const passed = fixture.display_progress.Get();
    worker.Initialize(fixture.original_chain, queue, copy, fixture.generation_queue.Get(), fixture.application_queue.Get(),
        &timing, +[](void* context, uint64_t epoch, bool applied) noexcept {
          static_cast<output::Timing*>(context)->RecordPacingOwner(epoch, applied ? PacingOwner::NEXUS : PacingOwner::UNCONFIRMED);
        });
    timing.BindSoftwareQueue(&worker);
    timing.BeginApplication(true, 3);
    timing.EndApplicationCall();
    const auto current = timing.ConfirmedBatch(7, 3, 3);
    const auto accept = [&](const Gate::Image& image, const Gate::Decision& decision) {
      const auto entry = output::OutputQpc();
      if (fixture.AdmitTagged(Output::NEW_INTERPOLATION, image.sync, image.flags, fixture.original_chain) != S_OK) return false;
      const auto returned = output::OutputQpc();
      worker.PresentAccepted(image, decision, entry, returned, false);
      if (image.physical != nullptr) image.physical->Accepted(image.position + 1, returned);
      return true;
    };
    const auto retire_copy = [&](uint64_t ready, uint64_t marker) {
      return SUCCEEDED(copy->Signal(ready)) && handoff::Await([&] { return passed->GetCompletedValue() == marker; });
    };
    const bool initialized = worker.Available() && SUCCEEDED(queue->Signal(passed, 1))
        && handoff::Await([&] { return passed->GetCompletedValue() == 1; });
    check(initialized, "the production software worker starts and the real WARP display queue makes progress");
    if (!initialized) return;

    const auto illegal = worker.BeforePresent({.epoch = 1, .generation = 1, .sequence = 1, .copy = 1,
        .source = 1, .outputs = 3, .sync = 1, .flags = DXGI_PRESENT_ALLOW_TEARING});
    check(illegal.gate == 0 && illegal.bypass == Gate::Bypass::PRESENT_MODE,
          "sync-one with tearing does not queue a software GPU wait");

    fixture.physical_capacity_known = false;
    const auto denied = worker.BeforePresent({.epoch = 1, .generation = 1, .sequence = 4, .copy = 1, .source = 2, .outputs = 3});
    const auto denied_tail = worker.BeforePresent(
        {.epoch = 1, .generation = 1, .sequence = 5, .copy = 1, .source = 2, .outputs = 3, .position = 1});
    check(denied.gate == 0 && denied.bypass == Gate::Bypass::CAPACITY_UNKNOWN
              && denied_tail.gate == 0 && denied_tail.bypass == Gate::Bypass::SERIAL_GROUP,
          "the real software gate returns an explicit capacity refusal and does not arm the batch tail");

    fixture.physical_capacity_known = true;
    uint64_t previous_gate = 0;
    bool released_in_order = true;
    bool separate_proofs = false;
    for (UINT position = 0; position < 3; ++position) {
      const uint64_t ready = position + 1;
      const uint64_t marker = ready + 1;
      // Match the receiver's queue order: the copy dependency precedes the gate.
      const bool copy_queued = SUCCEEDED(queue->Wait(copy, ready));
      const Gate::Image image{.epoch = 1, .generation = current.batch.generation, .sequence = 7 + position, .copy = ready,
          .pacing_epoch = current.pacing_epoch, .source = 3, .outputs = 3, .position = position, .sync = 1};
      const auto gate = worker.BeforePresent(image);
      const bool armed = copy_queued && gate.gate > previous_gate && gate.bypass == Gate::Bypass::NONE
          && SUCCEEDED(queue->Signal(passed, marker)) && passed->GetCompletedValue() < marker;
      if (position == 1) {
        // I1 has opened without an acceptance. Only I2 receives a receiver S_OK.
        const bool first_open = worker.LastOpening(image) != 0;
        separate_proofs = accept(image, gate) && first_open && timing.ReadPacingOwner() == PacingOwner::UNCONFIRMED;
      }
      const bool released = retire_copy(ready, marker);
      released_in_order &= armed && released;
      previous_gate = gate.gate;
      if (position == 0) {
        released_in_order &= handoff::Await([&] { return worker.LastOpening(image) > 0; })
            && timing.ReadPacingOwner() == PacingOwner::UNCONFIRMED;
      } else if (position == 1) {
        separate_proofs &= handoff::Await([&] { return timing.ReadPacingOwner() == PacingOwner::NEXUS; });
      }
      if (!released) break;
    }
    check(released_in_order, "three successive GPU waits pass when the real worker observes each copy fence");
    check(separate_proofs, "I1 opening and I2 acceptance cannot confirm pacing until I2's own gate opens");

    const auto own_gate = std::make_shared<sdk::PhysicalGroup>(1, 4, 1, 4, 3);
    const Gate::Image next{.epoch = 1, .generation = current.batch.generation, .sequence = 10, .copy = 4,
        .pacing_epoch = current.pacing_epoch, .source = 4, .outputs = 3, .sync = 1, .physical = own_gate};
    const auto previous_opening = worker.LastOpening(next);
    const auto pending = worker.BeforePresent(next);
    const bool queued = pending.gate > previous_gate && pending.bypass == Gate::Bypass::NONE
        && SUCCEEDED(queue->Signal(passed, 5));
    check(separate_proofs && queued && accept(next, pending) && copy->GetCompletedValue() == 3
              && passed->GetCompletedValue() < 5 && worker.LastOpening(next) == previous_opening
              && timing.ReadPacingOwner() == PacingOwner::NEXUS && own_gate->Read().pending_gate
              && own_gate->Read().phases[1].owner == PacingOwner::UNCONFIRMED,
          "an accepted I cannot borrow the preceding batch's confirmed owner while its own gate is still closed");
    fixture.physical_capacity_known = false;
    const Gate::Image bypass{.epoch = 1, .generation = current.batch.generation, .sequence = 13, .copy = 4,
        .pacing_epoch = current.pacing_epoch, .source = 5, .outputs = 3, .sync = 1};
    const auto refused = worker.BeforePresent(bypass);
    check(refused.gate == 0 && refused.bypass == Gate::Bypass::CAPACITY_UNKNOWN
              && timing.ReadPacingOwner() == PacingOwner::NEXUS && accept(bypass, refused)
              && timing.ReadPacingOwner() == PacingOwner::UNCONFIRMED,
          "a known bypass clears the last owner only after that interpolation reaches the physical receiver");
    const bool next_retired = retire_copy(4, 5)
        && handoff::Await([&] {
          const auto receipt = own_gate->Read();
          return worker.LastOpening(next) > previous_opening && !receipt.pending_gate && receipt.paced_gate;
        });
    check(next_retired && timing.ReadPacingOwner() == PacingOwner::UNCONFIRMED
              && !own_gate->Read().pending_gate && own_gate->Read().phases[1].owner == PacingOwner::NEXUS,
          "a late opening belongs to its original accepted source, not the newer confirmed bypass");

    fixture.physical_capacity_known = true;
    const Gate::Image recovered{.epoch = 1, .generation = current.batch.generation, .sequence = 16, .copy = 4,
        .pacing_epoch = current.pacing_epoch, .source = 6, .outputs = 3, .sync = 1};
    const auto replacement = worker.BeforePresent(recovered);
    const bool recovered_owner = replacement.gate > pending.gate && accept(recovered, replacement)
        && handoff::Await([&] { return timing.ReadPacingOwner() == PacingOwner::NEXUS; });

    const Gate::Image retiring{.epoch = 1, .generation = current.batch.generation, .sequence = 19, .copy = 5,
        .pacing_epoch = current.pacing_epoch, .source = 7, .outputs = 3, .sync = 1};
    const auto old_gate = worker.BeforePresent(retiring);
    const auto old_entry = output::OutputQpc();
    const auto old_result = fixture.AdmitTagged(Output::NEW_INTERPOLATION, 1, 0, fixture.original_chain);
    const auto old_return = output::OutputQpc();
    timing.Suspend();
    if (old_result == S_OK) {
      worker.PresentAccepted(retiring, old_gate, old_entry, old_return, false);
    }
    const bool sealed = SUCCEEDED(copy->Signal(5)) && handoff::Await([&] { return worker.Seal(true) == S_OK; });
    check(recovered_owner && old_gate.gate > replacement.gate && old_result == S_OK && sealed
              && timing.ConfirmedBatch(22, 3, 8).pacing_epoch != current.pacing_epoch
              && timing.ReadPacingOwner() == PacingOwner::UNCONFIRMED,
          "retiring the pacing generation clears its owner and its delayed physical receipt cannot republish it");
    timing.BindSoftwareQueue(nullptr);
  }
  {
    Fixture fixture;
    if (const bool initialized = fixture.Initialize(software_3); !initialized) {
      check(false, "software selection fixture initializes from a cold 3x request");
    } else {
      const bool cold = fixture.Select(software_3);
      check(cold && fixture.initializations == 1 && fixture.latency_reads > 0,
            "cold software 3x queues gated I/I/B through the staged worker and retires them on the retained display queue");
      check(cold && fixture.Select(SELECTIONS[1]) && fixture.Select(software_3)
                && fixture.Select(SELECTIONS[2]) && fixture.Select(software_3),
            "same-count changes switch between software worker, Intel relay and strict driver admission");
    }
  }
  {
    Fixture fixture;
    const bool started = fixture.Initialize(software_4) && fixture.Select(software_4);
    check(started && fixture.initializations == 1, "cold software 4x queues three I and B without starting on another route");
    const bool switch_started = started && handoff::Await([&] {
      if (adapter::SelectBase(fixture.managed, {.interpolations = 2, .pacing_mode = PacingMode::NEXUS_SOFTWARE}, 0)) return true;
      return adapter::QueryDiagnostics(fixture.managed).settings.applied_interpolations == 2;
    });
    check(switch_started && adapter::QueryDiagnostics(fixture.managed).pacing_owner == PacingOwner::UNCONFIRMED,
          "a real software 4x to 3x hot selection clears the previous owner before the next generated submit");
    const bool switched = switch_started && fixture.Select(software_3) && fixture.Select(software_4);
    check(switched, "software 4x to 3x to 4x uses the exact I count and the original physical writer path");
    bool legacy = false;
    if (switched && fixture.Select(legacy_with_preference)) {
      const auto reads = fixture.latency_reads.load();
      const auto initializations = fixture.initializations.load();
      legacy = fixture.Select(LEGACY) && fixture.Select(legacy_with_preference)
          && fixture.initializations.load() == initializations && fixture.latency_reads.load() == reads
          && adapter::QueryDiagnostics(fixture.managed).settings.requested.pacing_mode == PacingMode::NEXUS_SOFTWARE;
    }
    check(legacy && fixture.Select(software_4), "2x keeps the legacy pair and remembers software for the next high multiplier");
  }
  {
    Fixture fixture;
    fixture.queue_capacity = sdk::MAX_OUTPUT_INTERPOLATIONS + 1;
    fixture.live_multiplier = true;
    const bool started = fixture.Initialize(software_5, handoff::OldCallbacks::CONFIGURED_GROUP, sdk::MAX_OUTPUT_INTERPOLATIONS)
        && fixture.Select(software_5);
    check(started && adapter::QueryDiagnostics(fixture.managed).delivered_multiplier == 5,
          "fixed live rate reads a complete software group, not the request or an asynchronous SDK count");
    check(started && fixture.Select(software_6) && adapter::QueryDiagnostics(fixture.managed).delivered_multiplier == 6
              && fixture.Select(software_5) && adapter::QueryDiagnostics(fixture.managed).delivered_multiplier == 5,
          "software 5x and 6x present every interpolated phase and one base in order on the same chain");
  }
  {
    Fixture fixture;
    fixture.live_multiplier = true;
    fixture.queue_capacity = sdk::MAX_OUTPUT_INTERPOLATIONS + 1;
    fixture.reject_interpolations = 5;
    const bool started = fixture.Initialize(software_4, handoff::OldCallbacks::CONFIGURED_GROUP, sdk::MAX_OUTPUT_INTERPOLATIONS)
        && fixture.Select(software_4);
    bool preserved = false;
    if (started) {
      fixture.requested = software_6.interpolations;
      for (unsigned source = 0; source < 7; ++source) {
        if (!fixture.SubmitSource()) break;
        const auto diagnostics = adapter::QueryDiagnostics(fixture.managed);
        if (diagnostics.settings.interpolation_state == sdk::SettingState::SDK_REJECTED
            && diagnostics.settings.requested.interpolations == software_6.interpolations
            && diagnostics.delivered_multiplier == 4) {
          preserved = fixture.SubmitSource() && adapter::QueryDiagnostics(fixture.managed).delivered_multiplier == 4
              && fixture.rate_rejections == 1;
          break;
        }
        if (fixture.managed->handoff->base_active
            && !handoff::Await([&] { return fixture.managed->handoff->ready.load(); })) break;
      }
    }
    check(preserved && fixture.Select(software_3) && adapter::QueryDiagnostics(fixture.managed).delivered_multiplier == 3
              && fixture.rate_rejections == 1,
          "the independent writer rejects a new rate once, restores its last complete group, and accepts the next request");
  }
  {
    Fixture fixture;
    fixture.physical_capacity_known = false;
    bool refused = false;
    if (fixture.Initialize(software_3) && fixture.SubmitSource() && fixture.SubmitSource()) {
      refused = fixture.scheduled_interpolation && fixture.latency_reads > 0
          && fixture.first_interpolation_thread != 0 && fixture.first_interpolation_thread != GetCurrentThreadId()
          && adapter::QueryDiagnostics(fixture.managed).pacing_owner == PacingOwner::UNCONFIRMED;
    }
    check(refused, "unverified physical capacity refuses the gate, preserves I/I/B and does not credit software pacing");
    fixture.physical_capacity_known = true;
    check(refused && fixture.Select(software_3), "the next complete software batch can acquire and pass a gate after capacity recovers");
  }
  {
    Fixture fixture;
    const bool warmed = fixture.Initialize(software_3, handoff::OldCallbacks::CONFIRMED_ASYNC_TAIL)
        && fixture.PresentSource(true) == S_OK && fixture.DrainAt(1);
    check(warmed, "software pending-base fixture warms the staged receiver");
    if (!warmed) return;
    auto* const old_receiver = fixture.managed->window->StagedPresenter();
    auto old_chain = fixture.sdk_chain;
    const bool pending = old_receiver != nullptr && fixture.PresentSource(true) == S_OK
        && fixture.scheduled_interpolation && fixture.synchronous_callbacks == 1
        && old_receiver->HasUnsettledOutputRange() && fixture.block_old->GetCompletedValue() == 0;
    check(pending, "the confirmed software source has a pending SDK B and an unretired producer");
    if (!pending) return;
    fixture.requested_pacing = PacingMode::INTEL_SDK;
    std::atomic<HRESULT> switched{E_PENDING};
    std::jthread transition([&] {
      auto result = fixture.PresentSource(true);
      if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
        handoff::Await([&] {
          result = fixture.PresentSource();
          return result != DXGI_ERROR_WAS_STILL_DRAWING;
        });
      }
      switched = result;
    });
    const bool returned_while_held = handoff::Await([&] { return switched != E_PENDING; });
    if (!returned_while_held) fixture.block_old->Signal(1);
    transition.join();
    const bool handed_off = returned_while_held && switched == S_OK && fixture.managed->handoff->base_active
        && fixture.physical->CanPresent(fixture.managed->handoff->base.Get())
        && fixture.AdmitTagged(Output::OLD_SDK_BASE, 0, 0, old_chain.Get()) == DXGI_ERROR_INVALID_CALL
        && fixture.block_old->GetCompletedValue() == 0 && fixture.DrainAt(3) && fixture.accepted_app_submissions == 3
        && fixture.physical_outputs[1] == Output::BASE && fixture.physical_outputs[2] == Output::BASE;
    bool exact_bases = false;
    if (handed_off) {
      const D3D12_RANGE range{Fixture::MARKER_STRIDE, 3 * Fixture::MARKER_STRIDE};
      void* mapped = nullptr;
      if (SUCCEEDED(fixture.readback_markers->Map(0, &range, &mapped))) {
        const auto* markers = static_cast<const uint8_t*>(mapped);
        exact_bases = markers[Fixture::MARKER_STRIDE] == 2 && markers[2 * Fixture::MARKER_STRIDE] == 3;
        const D3D12_RANGE no_writes{0, 0};
        fixture.readback_markers->Unmap(0, &no_writes);
      }
    }
    check(handed_off && exact_bases, "same-count handoff retires the old writer and presents B2 then B3 once while the producer is held");
    old_chain.Reset();
    const bool retired = SUCCEEDED(fixture.block_old->Signal(1))
        && handoff::Await([&] { return fixture.managed->handoff->ready.load(); });
    check(handed_off && retired && fixture.Select(SELECTIONS[1]),
          "after the old software producer retires the Intel relay submits a full group on the same chain");
  }
}

}  // namespace standalone_xefg_selection_cases
