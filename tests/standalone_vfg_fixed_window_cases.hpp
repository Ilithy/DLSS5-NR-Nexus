/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <thread>
#include <utility>

#include "standalone_vfg_window_cases.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

struct WindowPacingFixture {
  enum class Scenario {
    LONG_BASE_COPY, LATE_PHASE_REACHES, LATE_PHASE_MISSES, PENDING_BASE_COPY, PUBLISHED_DURING_BASE_COPY,
    PUBLISHED_AFTER_DEADLINE, PAID_VRR_BUSY_BASE, FIXED_TWO_NEXUS, AUTO_TWO_NEXUS
  };

  using GetStatistics = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, DXGI_FRAME_STATISTICS*);
  inline static GetStatistics native_statistics = nullptr;
  inline static detour_guard::Record statistics_record;
  inline static DXGI_FRAME_STATISTICS feedback{};
  inline static decltype(&GetForegroundWindow) native_foreground = GetForegroundWindow;
  inline static detour_guard::Record foreground_record;
  inline static HWND fixture_foreground = nullptr;

  static HWND WINAPI ObserveForeground() { return fixture_foreground; }

  static HRESULT STDMETHODCALLTYPE ObserveStatistics(IDXGISwapChain4* chain, DXGI_FRAME_STATISTICS* statistics) {
    const auto* test = standalone_vfg_window_cases::active;
    if (test == nullptr || test->physical.Get() != chain) return native_statistics(chain, statistics);
    *statistics = feedback;
    return S_OK;
  }

  static void CheckFixedNativeGraphicsContext(d3d12_test::Gpu* gpu) {
    using d3d12_test::Check;
    Window window(nullptr);
    window.worker_ = std::make_shared<Worker>();
    const auto detach = [&window](void*) { window.worker_.reset(); };
    const std::unique_ptr<void, decltype(detach)> reset(&window, detach);
    window.surface_ = {.width = 3840, .height = 2160, .format = DXGI_FORMAT_R10G10B10A2_UNORM,
                       .space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020};
    const auto& request = window.worker_->request;
    Settings chosen{.enabled = true, .multiplier = 2, .output_fps = 116};
    window.ApplyModelSettings(chosen);
    Check(request.enabled && !request.graphics_context, "DX11 Bridge kept independent CUDA");
    window.worker_->graphics_context_device = gpu->device;
    window.ApplyModelSettings(chosen);
    Check(request.graphics_context, "native DX12 fixed2 requested the graphics-context route");
    const auto native_revision = request.revision;
    chosen.output_fps = 0;
    window.ApplyModelSettings(chosen);
    Check(request.graphics_context && request.revision == native_revision, "an output cap edit rebuilt the generator context");
    auto after_fixed = chosen;
    after_fixed.dynamic.enabled = true;
    const SourceRun admitted_fixed{.admission = 17, .fixed_two_at_admission = true};
    Check(window.ApplyModelSettings(after_fixed, admitted_fixed) && request.graphics_context
              && request.revision == native_revision,
          "a later Auto edit changed an accepted fixed source before model preparation");

    auto prior = std::make_shared<Batch>();
    // Finished model work can still owe the old source an accepted I and B.
    prior->finished.store(true, std::memory_order_release);
    window.worker_->active_batch = prior;
    chosen.dynamic.enabled = true;
    const SourceRun automatic_two{.multiplier = 2, .dynamic = true, .admission = 18};
    Check(!window.ApplyModelSettings(chosen, automatic_two) && request.graphics_context && request.revision == native_revision
              && !prior->cancelled.load(std::memory_order_acquire),
          "the next source's soft Auto edit cancelled a still-presentable old source");
    window.worker_->active_batch.reset();
    window.worker_->jobs.push_back(prior);
    Check(!window.ApplyModelSettings(chosen, automatic_two) && !prior->cancelled.load(std::memory_order_acquire),
          "switching context discarded a current queued source");
    window.worker_->jobs.clear();
    window.worker_->active_batch = prior;
    prior->output_closed.store(true, std::memory_order_release);
    Check(window.ApplyModelSettings(chosen, automatic_two), "a closed old source delayed the new generator context");
    Check(!request.graphics_context && request.revision == native_revision + 1,
          "Auto should use the existing context across its multipliers");
    const auto auto_revision = request.revision;
    auto after_auto = chosen;
    after_auto.dynamic.enabled = false;
    Check(window.ApplyModelSettings(after_auto, automatic_two) && !request.graphics_context && request.revision == auto_revision,
          "a later fixed edit moved an accepted Auto source to CiG");
    chosen.multiplier = 4;
    window.ApplyModelSettings(chosen, {.multiplier = 4, .dynamic = true});
    Check(!request.graphics_context && request.revision == auto_revision, "an Auto tier rebuilt the generator context");
    chosen.dynamic.enabled = false;
    window.ApplyModelSettings(chosen);
    Check(!request.graphics_context && request.revision == auto_revision, "higher fixed tiers switched CUDA contexts");
    chosen.multiplier = 2;
    window.ApplyModelSettings(chosen);
    Check(request.graphics_context && request.revision == auto_revision + 1, "returning to native fixed2 did not restore CiG");
    window.worker_->request.graphics_context = false;
    window.worker_->graphics_context_unavailable = true;
    const auto fallback_revision = request.revision;
    window.ApplyModelSettings(chosen);
    Check(!request.graphics_context && request.revision == fallback_revision,
          "a driver or SDK fallback restarted the independent context");
  }

  static void CheckReusableSourceSnapshots(d3d12_test::Gpu* gpu) {
    using d3d12_test::Check;
    using standalone_vfg_window_cases::Upload;
    AsyncWindow window(+[]() noexcept { return Settings{}; });
    window.reuse_source_storage_ = true;
    Check(SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&window.copied_)))
              && SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&window.displayed_reads_))),
          "VFG snapshot test fences");
    auto& slot = window.slots_[0];
    slot.base.image = gpu->Texture();
    window.prior_color_.image = slot.base.image;
    Check(window.FreeSlot() == &window.slots_[1], "color comparison keeps the previous source when another slot is free");
    window.slots_[1].state = window.slots_[2].state = AsyncWindow::State::RETIRING;
    Check(window.FreeSlot() == &slot, "the previous color never blocks admission to the only free slot");
    window.slots_[1].state = window.slots_[2].state = AsyncWindow::State::FREE;
    window.prior_color_ = {};
    const auto close = [&]() {
      slot.base.image = gpu->Texture();
      slot.gui.image = gpu->Texture();
      slot.textures = std::make_shared<SourceTextures>(SourceTextures{.complete_base = slot.base.image, .ui = slot.gui.image});
      slot.state = AsyncWindow::State::RETIRING;
      slot.copy_value = slot.read_value = 7;
      return slot.textures;
    };
    auto first = close();
    auto* original_b = first->complete_base.Get();
    auto* original_gui = first->ui.Get();
    Upload(gpu, original_b, std::vector<uint8_t>(8u * 8u * 4u, 0x51));
    Upload(gpu, original_gui, std::vector<uint8_t>(8u * 8u * 4u, 0xa4));
    gpu->Submit();
    window.Reclaim();
    Check(slot.state == AsyncWindow::State::RETIRING, "VFG does not recycle ahead of source copy");
    Check(SUCCEEDED(window.copied_->Signal(7)), "VFG snapshot copy signal");
    window.Reclaim();
    Check(slot.state == AsyncWindow::State::RETIRING && slot.base.image.Get() == original_b,
          "VFG does not recycle ahead of the display read fence");
    slot.model_preparing = true;
    Check(SUCCEEDED(window.displayed_reads_->Signal(7)), "VFG snapshot read signal");
    window.Reclaim();
    Check(slot.state == AsyncWindow::State::RETIRING, "VFG preparing model keeps its source slot");
    slot.model_preparing = false;
    window.Reclaim();
    Check(slot.state == AsyncWindow::State::FREE && !slot.base.image && !slot.gui.image,
          "VFG does not overwrite sources still serving a previous pair");
    auto second = close();
    window.Reclaim();
    Check(!slot.base.image && !slot.gui.image, "a live previous source is not a reusable pair");
    gpu->ExpectPixels(first->complete_base.Get(), 0x51);
    gpu->ExpectPixels(first->ui.Get(), 0xa4);
    first.reset();
    auto third = close();
    window.Reclaim();
    Check(slot.base.image.Get() == original_b && slot.gui.image.Get() == original_gui,
          "VFG reuses exactly the retired B and GUI backing textures");
    // Exercise the real early GUI copy and closed B copy, with the physical owner
    // already busy. The intake retry must keep the same images and copy receipt.
    window.device_ = gpu->device;
    window.producer_ = gpu->queue;
    window.copy_value_ = 7;
    Check(SUCCEEDED(gpu->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
              && SUCCEEDED(gpu->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
                                                          nullptr, IID_PPV_ARGS(&slot.commands)))
              && SUCCEEDED(slot.commands->Close()), "VFG recovered snapshot recording slot");
    auto new_base = gpu->Texture();
    auto new_gui = gpu->Texture();
    Upload(gpu, new_base.Get(), std::vector<uint8_t>(8u * 8u * 4u, 0x35));
    Upload(gpu, new_gui.Get(), std::vector<uint8_t>(8u * 8u * 4u, 0x63));
    gpu->Submit();
    WindowFrameDx12 frame{.enabled = true, .ui = new_gui.Get(), .complete_base = new_base.Get()};
    WindowReceiptDx12 receipt;
    Check(window.Prepare(frame, &receipt) == WindowResult::WARMING && receipt.first_color_read_submitted,
          "VFG real Prepare stages GUI in the returned storage");
    window.queued_ = &window.slots_[1];
    Check(window.Present(0, DXGI_PRESENT_DO_NOT_WAIT, &receipt) == DXGI_ERROR_WAS_STILL_DRAWING
              && slot.base_closed && slot.base.image.Get() == original_b && slot.gui.image.Get() == original_gui,
          "VFG real Present stages the new B without overwriting live sources or consuming a busy output");
    const auto copied = slot.copy_value;
    Check(copied > 7 && SUCCEEDED(window.copied_->SetEventOnCompletion(copied, nullptr))
              && window.Present(0, DXGI_PRESENT_DO_NOT_WAIT, &receipt) == DXGI_ERROR_WAS_STILL_DRAWING
              && slot.copy_value == copied, "VFG intake retry uses the already copied B");
#if defined(NR_NEXUS_DEV_CONTROL)
    Check(slot.base.from_retained && slot.base.reused && slot.gui.from_retained && slot.gui.reused,
          "VFG both actual matching copies consumed retired storage");
#endif
    window.queued_ = window.staged_ = nullptr;
    gpu->ExpectPixels(slot.base.image.Get(), 0x35);
    gpu->ExpectPixels(slot.gui.image.Get(), 0x63);
    Check(slot.base.image.Get() != second->complete_base.Get() && slot.gui.image.Get() != third->ui.Get(),
          "VFG retains independent images for live source pairs");
    auto fourth = close();
    window.Reclaim();
    auto overflow = close();
    window.Reclaim();
    Check(slot.state == AsyncWindow::State::FREE && !slot.base.image && !slot.gui.image,
          "VFG cache pressure never waits for a reader or returns its image");
    window.Disable();
    Check(std::ranges::none_of(window.retained_storage_, [](const auto& s) { return s.base || s.gui; }),
          "disabling VFG releases optional storage without releasing its borrowers");
    Check(second->complete_base && third->ui && fourth->complete_base && overflow->ui,
          "sources remain independently owned during disable");
  }

  static void CheckDynamicFeedback() {
    using namespace std::chrono_literals;
    {
      static Settings raw;
      raw = {.enabled = true, .output_fps = 105, .dynamic = {.enabled = true, .target_fps = 116}};
      AsyncWindow window(+[]() noexcept { return raw; });
      d3d12_test::Check(window.output_.OutputSettings().output_fps == 105,
                       "unlinked VFG source and physical settings share the saved independent cap");
      raw.dynamic.target_as_limit = true;
      d3d12_test::Check(window.output_.OutputSettings().output_fps == 116 && raw.output_fps == 105,
                       "VFG's physical and source settings read the linked manual target without overwriting the old cap");
      raw.dynamic.enabled = false;
      d3d12_test::Check(window.output_.OutputSettings().output_fps == 105,
                       "the original VFG cap returns when the player selects a fixed mode");
      raw.output_fps = 0;
      raw.dynamic.target_fps = 100;
      window.output_.pacing_sync_ = 0;
      window.output_.PublishDriverClock(116);
      const auto clock = window.output_.DriverClock(0, DXGI_PRESENT_ALLOW_TEARING);
      raw.dynamic.enabled = true;
      d3d12_test::Check(static_cast<uint32_t>(clock) == 116 && window.output_.OutputSettings().output_fps == 0
                            && window.output_.DriverClock(0, DXGI_PRESENT_ALLOW_TEARING) == clock,
                       "the fixed output's actual driver clock displaces a new linked cap before Auto starts");

      window.output_.PublishDriverClock(0);
      const auto display = dynamic_fg::Limits{.refresh_hz = 120., .display = dynamic_fg::DisplayMode::VRR};
      auto& reference = window.output_.auto_output_reference_;
      reference.Observe(display, 0, true, true);
      window.output_.output_link_reference_.store(reference.value);
      raw.dynamic.target_fps = 0;
      d3d12_test::Check(window.output_.OutputSettings().output_fps == 116,
                        "the display reference can start a linked Auto cap while freshly verified");
      raw.dynamic.enabled = false;
      window.output_.display_foreground_ = true;
      window.output_.RefreshDisplayVrr();
      raw.dynamic.enabled = true;
      d3d12_test::Check(window.output_.OutputSettings().output_fps == 0,
                        "a missing fixed-mode observation cannot start a new linked cap from a stale Auto reference");
    }
    {
      AsyncWindow input(+[]() noexcept { return Settings{}; });
      const Settings settings{.enabled = true, .multiplier = 4,
                              .dynamic = {.enabled = true, .maximum = 4, .target_fps = 116}};
      input.StartDynamic(settings.dynamic, settings.multiplier);
      AsyncWindow::Slot slot;
      slot.frame.source_epoch = 7;
      slot.frame.source_sequence = 1;
      slot.run = {.multiplier = 4, .dynamic = true, .intent = input.dynamic_.intent, .admission = 1};
      slot.queued_base.accepted = Clock::time_point{100ms};
      DynamicDelivery delivered{.limits = {.nexus_output = 116}, .run = slot.run, .generation = 1,
          .clock_epoch = 1, .source_epoch = 7, .source_sequence = 1, .model = settings.model,
          .arrival = Clock::time_point{90ms}, .completed = Clock::time_point{133ms},
          .accepted = 1, .usable = true, .preparation = WindowResult::WARMING};
      input.ObserveDynamic(slot, delivered, settings);
      d3d12_test::Check(input.dynamic_.requested == 4 && input.dynamic_.applied == 0,
                       "a warmed or partial base is not an applied multiplier or a capability failure");
      slot.frame.source_sequence = 2;
      slot.run.admission = 2;
      delivered.run = slot.run;
      delivered.source_sequence = 2;
      delivered.arrival = Clock::time_point{124ms};
      delivered.completed = Clock::time_point{167ms};
      delivered.refused_multipliers = 1u << 4;
      delivered.preparation = WindowResult::FAILED;
      input.ObserveDynamic(slot, delivered, settings);
      d3d12_test::Check(input.dynamic_.requested == 3 && input.dynamic_.applied == 0
                           && input.dynamic_.decision.action == dynamic_fg::Action::REFUSED,
                       "a real first-mode refusal selects a legal neighbor without labeling the fault as a policy base");
      slot.frame.source_sequence = 3;
      slot.run = {.multiplier = 3, .dynamic = true, .intent = input.dynamic_.intent, .admission = 3};
      delivered.run = slot.run;
      delivered.source_sequence = 3;
      delivered.arrival = Clock::time_point{158ms};
      delivered.completed = Clock::time_point{193ms};
      delivered.accepted = 7;
      delivered.pictures[0] = {.returned = Clock::time_point{193ms}, .ordinal = 5, .clock_epoch = 1};
      delivered.pictures[1] = {.returned = Clock::time_point{175ms}, .ordinal = 3, .clock_epoch = 1};
      delivered.pictures[2] = {.returned = Clock::time_point{184ms}, .ordinal = 4, .clock_epoch = 1};
      delivered.preparation = WindowResult::READY;
      input.ObserveDynamic(slot, delivered, settings);
      d3d12_test::Check(input.dynamic_.applied == 3 && input.dynamic_.refused == (1u << 4),
                       "the lower choice becomes applied only from its own physical interpolation");
      const auto deliver_nr = [&](uint64_t actual_workload) {
        ++slot.frame.source_sequence;
        slot.run.admission = slot.frame.source_sequence;
        slot.run.intent = input.dynamic_.intent;
        slot.run.nr_workload = actual_workload;
        delivered.run = slot.run;
        delivered.source_sequence = slot.frame.source_sequence;
        delivered.nr_edited = true;
        delivered.arrival += 30ms;
        delivered.completed += 30ms;
        slot.queued_base.accepted = delivered.arrival + 1ms;
        for (auto& picture : delivered.pictures) {
          if (picture.ordinal != 0) {
            picture.returned += 30ms;
            picture.ordinal += 3;
          }
        }
        input.ObserveDynamic(slot, delivered, settings);
      };
      for (unsigned n = 0; n < 75 && !input.dynamic_.last_window; ++n) deliver_nr(64u * 43u);
      const auto same_work = input.dynamic_.intent;
      d3d12_test::Check(input.dynamic_.applied == 3 && input.dynamic_.last_window
                           && input.dynamic_.scope->nr_workload == 64u * 43u,
                       "actual NR geometry is comparable across consecutive groups");
      deliver_nr(32u * 21u);
      d3d12_test::Check(input.dynamic_.intent == same_work && input.dynamic_.applied == 3
                           && !input.dynamic_.last_window && input.dynamic_.scope->nr_workload == 32u * 21u
                           && input.dynamic_.scope->limits.nexus_output == 116,
                       "new real NR geometry retires predictions without changing the hard output limit");
    }
    {
      AsyncWindow input(+[]() noexcept { return Settings{}; });
      Settings settings{.enabled = true, .multiplier = 4, .output_fps = 116,
                        .dynamic = {.enabled = true, .maximum = 2, .target_fps = 24}};
      WindowFrameDx12 frame{.source_epoch = 7, .source_sequence = 1885, .color_version = 3, .enabled = true};
      AsyncWindow::Slot slot;
      slot.frame = frame;
      slot.run = input.SelectSourceRun(frame, settings);
      slot.run.admission = frame.source_sequence;
      slot.queued_base.accepted = Clock::time_point{125ms};
      DynamicDelivery accepted{.limits = {.nexus_output = 116},
          .run = slot.run, .generation = 6, .clock_epoch = 17,
          .source_epoch = frame.source_epoch, .source_sequence = frame.source_sequence, .model = settings.model,
          .arrival = Clock::time_point{100ms}, .completed = Clock::time_point{144ms},
          .accepted = 3, .usable = true, .preparation = WindowResult::READY};
      accepted.pictures[1] = {.returned = Clock::time_point{135ms}, .ordinal = 6207, .clock_epoch = 17};
      accepted.pictures[0] = {.returned = Clock::time_point{144ms}, .ordinal = 6208, .clock_epoch = 17};
      input.ObserveDynamic(slot, accepted, settings);
      d3d12_test::Check(input.dynamic_.applied == 2, "initial two-times is confirmed by its own I and B");

      frame.source_sequence = 1887;
      settings.dynamic.maximum = 4;
      const auto first = input.SelectSourceRun(frame, settings);
      d3d12_test::Check(first.multiplier == 2 && first.intent != slot.run.intent,
                       "raising the maximum starts with the actually applied mode");
      settings.dynamic.target_fps = 116;
      const auto retry = input.SelectSourceRun(frame, settings);
      d3d12_test::Check(retry.intent == first.intent && retry.multiplier == 2,
                       "a return-busy attempt keeps its original dynamic decision");
      frame.source_sequence = 1889;
      const auto second = input.SelectSourceRun(frame, settings);
      d3d12_test::Check(second.multiplier == 2 && second.intent != first.intent && input.dynamic_.applied == 0
                           && !input.dynamic_.last_window && !input.dynamic_.scope,
                       "adjacent soft edits keep the confirmed mode as a starting point");

      slot.frame = frame;
      slot.run = second;
      slot.run.admission = frame.source_sequence;
      slot.queued_base.accepted = Clock::time_point{215ms};
      accepted.run = slot.run;
      accepted.source_sequence = frame.source_sequence;
      accepted.arrival = Clock::time_point{211ms};
      accepted.completed = Clock::time_point{230ms};
      accepted.accepted = 1;
      accepted.pictures[0] = {.returned = accepted.completed, .ordinal = 6212, .clock_epoch = 17};
      accepted.pictures[1] = {};
      accepted.preparation = WindowResult::WARMING;
      input.ObserveDynamic(slot, accepted, settings);
      d3d12_test::Check(input.dynamic_.requested == 2 && input.dynamic_.applied == 0 && input.dynamic_.window.Empty(),
                       "the carried starting point never confirms or trains a warmed new intent");

      ++frame.source_sequence;
      settings.dynamic.enabled = false;
      d3d12_test::Check(input.SelectSourceRun(frame, settings).Multiplier(settings) == 4,
                       "leaving dynamic still restores the saved fixed setting");
      ++frame.source_sequence;
      settings.dynamic.enabled = true;
      d3d12_test::Check(input.SelectSourceRun(frame, settings).multiplier == 2 && input.dynamic_.applied == 0,
                       "reentry without a newly delivered fixed group starts from this output's last real mode");
      ++frame.source_sequence;
      settings.dynamic.enabled = false;
      settings.multiplier = 8;
      input.confirmed_mode_ = {.multiplier = 8, .model = settings.model};
      const auto fixed = input.SelectSourceRun(frame, settings);
      settings.dynamic.enabled = true;
      const auto pending_fixed = input.SelectSourceRun(frame, settings);
      d3d12_test::Check(!fixed.dynamic && !pending_fixed.dynamic && pending_fixed.multiplier == 8,
                       "a retried fixed B's original plan is not replaced by dynamic admission");
      ++frame.source_sequence;
      d3d12_test::Check(input.SelectSourceRun(frame, settings).multiplier == 4 && input.dynamic_.applied == 0,
                       "a real fixed 8x is clipped to the dynamic maximum without applying the new intent");
      settings.dynamic.enabled = false;
      settings.multiplier = 4;
      ++frame.source_sequence;
      input.SelectSourceRun(frame, settings);
      input.confirmed_mode_ = {.multiplier = 3, .model = settings.model};
      settings.dynamic.enabled = true;
      ++frame.source_sequence;
      d3d12_test::Check(input.SelectSourceRun(frame, settings).multiplier == 3 && input.dynamic_.applied == 0,
                       "a same-output real 3x is a better starting point than unexecuted fixed 4x");
      AsyncWindow another(+[]() noexcept { return Settings{}; });
      d3d12_test::Check(another.SelectSourceRun(frame, settings).multiplier == 4 && another.dynamic_.applied == 0,
                       "another output starts from its saved mode rather than this output's confirmation");
    }
    {
      AsyncWindow input(+[]() noexcept { return Settings{}; });
      const Settings settings{.enabled = true, .multiplier = 4, .output_fps = 0,
                              .dynamic = {.enabled = true, .maximum = 2, .target_fps = 24}};
      input.StartDynamic(settings.dynamic, settings.multiplier);
      AsyncWindow::Slot slot;
      const auto close = [&](uint32_t mode, WindowResult preparation, uint32_t accepted_mask = 1) {
        const auto source = ++slot.frame.source_sequence;
        slot.frame.source_epoch = 7;
        slot.run = {.multiplier = mode, .dynamic = true, .intent = input.dynamic_.intent, .admission = source};
        const auto arrival = Clock::time_point{source * 17ms};
        slot.queued_base.accepted = arrival + 1ms;
        DynamicDelivery observed{.limits = {.external_output = 116}, .run = slot.run,
            .generation = 6, .clock_epoch = 17, .external_clock = (3ull << 32) | 116,
            .source_epoch = 7, .source_sequence = source, .arrival = arrival, .completed = arrival + 4ms,
            .accepted = accepted_mask, .usable = true, .preparation = preparation};
        const auto ordinal = static_cast<uint32_t>(2 * source);
        observed.pictures[0] = {.returned = observed.completed, .ordinal = ordinal, .clock_epoch = 17,
            .external_clock = observed.external_clock};
        observed.pictures[1] = {.returned = arrival + 2ms, .ordinal = ordinal - 1, .clock_epoch = 17,
            .external_clock = observed.external_clock};
        input.ObserveDynamic(slot, observed, settings);
      };
      for (int n = 0; n < 140; ++n) close(2, WindowResult::WARMING);
      d3d12_test::Check(input.dynamic_.requested == 2 && input.dynamic_.applied == 0,
                       "normal warming is not evidence for an initial fallback even after two seconds");
      const auto initial = input.dynamic_.intent;
      for (int n = 0; n < 150; ++n) close(2, WindowResult::READY);
      d3d12_test::Check(input.dynamic_.requested == 2 && input.dynamic_.applied == 0
                           && input.dynamic_.intent == initial && !input.dynamic_.last_window
                           && input.dynamic_.scope->limits.external_output == 116,
                       "sustained missed interpolation preserves the 2x intent and original external clock");
      d3d12_test::Check(input.dynamic_.delivery == VfgDynamicDeliveryState::BASE_ONLY && input.dynamic_.group_accepted_mask == 1
                           && input.dynamic_.transition_outputs == 290,
                       "real B-only attempts contribute their accepted count, not a multiplier");
      close(2, WindowResult::READY, 2);
      d3d12_test::Check(input.dynamic_.applied == 0 && input.dynamic_.delivery == VfgDynamicDeliveryState::UNAVAILABLE,
                       "a successful I with no successful B does not apply 2x");
      close(2, WindowResult::READY, 3);
      d3d12_test::Check(input.dynamic_.applied == 2 && input.dynamic_.delivery == VfgDynamicDeliveryState::CONFIRMED,
                       "I1 and B of the same attempt confirm 2x");
      for (int n = 0; n < 122; ++n) close(2, WindowResult::READY);
      d3d12_test::Check(input.dynamic_.delivery == VfgDynamicDeliveryState::BASE_ONLY
                           && input.dynamic_.last_window && !input.dynamic_.last_window->Valid()
                           && input.dynamic_.last_window->shown == input.dynamic_.last_window->groups
                           && input.dynamic_.last_window->accepted_phases[1] == 0
                           && input.dynamic_.last_window->late_phase_mask == 2
                           && input.dynamic_.intent == initial,
                       "a closed raw B-only window keeps measured output and missing I, never trains successful 2x");
      close(2, WindowResult::READY, 3);
      d3d12_test::Check(input.dynamic_.delivery == VfgDynamicDeliveryState::CONFIRMED
                           && input.dynamic_.intent == initial,
                       "the same 2x request resumes only on its new real I1 and B");
    }
    {
      AsyncWindow input(+[]() noexcept { return Settings{}; });
      Settings settings{.enabled = true, .multiplier = 2,
                        .dynamic = {.enabled = true, .maximum = 4, .target_fps = 116}};
      AsyncWindow::Slot slot;
      slot.frame = {.source_epoch = 4, .source_sequence = 1, .color_version = 4, .enabled = true};
      slot.run = input.SelectSourceRun(slot.frame, settings);
      slot.run.admission = 1;
      input.ObserveDynamic(slot, {.run = slot.run, .generation = 1, .clock_epoch = 1,
          .source_epoch = 4, .source_sequence = 1, .model = settings.model,
          .arrival = Clock::time_point{8ms}, .completed = Clock::time_point{22ms}, .accepted = 1,
          .refused_multipliers = (1u << 2), .usable = true, .preparation = WindowResult::FAILED}, settings);
      ++slot.frame.source_sequence;
      settings.dynamic.maximum = 2;
      const auto limited = input.SelectSourceRun(slot.frame, settings);
      ++slot.frame.source_sequence;
      input.confirmed_mode_ = {.multiplier = 3, .model = settings.model};
      settings.dynamic.maximum = 4;
      const auto lifted = input.SelectSourceRun(slot.frame, settings);
      d3d12_test::Check(limited.multiplier == 2 && lifted.multiplier == 2 && !input.dynamic_.scope,
                       "editing the maximum alone does not install a previously failed 2x or skip it");
      ++slot.frame.source_sequence;
      settings.dynamic.target_fps = 100;
      const auto retry = input.SelectSourceRun(slot.frame, settings);
      d3d12_test::Check(retry.multiplier == 2 && retry.intent != slot.run.intent && input.dynamic_.applied == 0
                           && input.dynamic_.refused == (1u << 2),
                       "a soft target edit cannot turn an independent refused 2x into a request for untried 3x");
    }
    {
      AsyncWindow input(+[]() noexcept { return Settings{}; });
      const Settings settings{.enabled = true, .multiplier = 3,
                              .dynamic = {.enabled = true, .maximum = 3, .target_fps = 116}};
      input.StartDynamic(settings.dynamic, settings.multiplier);
      AsyncWindow::Slot slot;
      slot.frame.source_epoch = 2;
      auto arrival = Clock::time_point{100ms};
      uint32_t ordinal = 0;
      const auto close = [&](uint32_t mask, Clock::duration interval) {
        const auto source = ++slot.frame.source_sequence;
        slot.run = {.multiplier = input.dynamic_.requested, .dynamic = true, .intent = input.dynamic_.intent, .admission = source};
        arrival += interval;
        slot.queued_base.accepted = arrival + 1ms;
        DynamicDelivery observed{.limits = {.external_output = 116}, .run = slot.run,
            .generation = 7, .clock_epoch = 5, .external_clock = (5ull << 32) | 116,
            .source_epoch = 2, .source_sequence = source, .model = settings.model,
            .arrival = arrival, .completed = arrival + 34ms, .accepted = mask, .usable = true,
            .preparation = WindowResult::READY};
        for (uint32_t phase = 1; phase < slot.run.multiplier; ++phase) {
          if ((mask & (1u << phase)) != 0) {
            observed.pictures[phase] = {.returned = arrival + (8 + 8 * phase) * 1ms, .ordinal = ++ordinal,
                .clock_epoch = observed.clock_epoch, .external_clock = observed.external_clock};
          }
        }
        observed.pictures[0] = {.returned = observed.completed, .ordinal = ++ordinal,
            .clock_epoch = observed.clock_epoch, .external_clock = observed.external_clock};
        input.ObserveDynamic(slot, observed, settings);
      };
      for (int n = 0; n < 190 && input.dynamic_.requested == 3; ++n) close(7, 25863us);
      d3d12_test::Check(input.dynamic_.requested == 2 && input.dynamic_.decision.action == dynamic_fg::Action::PROBE_DOWN,
                       "an actually working 3x starts a real lower trial");
      for (int n = 0; n < 120 && input.dynamic_.requested == 2; ++n) close(1, 18ms);
      const auto restore = input.dynamic_.intent;
      const auto old_serial = input.dynamic_.window_serial;
      d3d12_test::Check(input.dynamic_.requested == 3 && input.dynamic_.decision.action == dynamic_fg::Action::RESTORE
                           && input.dynamic_.applied == 3 && input.dynamic_.applied_intent != restore,
                       "the inconclusive trial restores the last real 3x as a request, not as current delivery");
      for (int n = 0; n < 360; ++n) close(1, 18ms);
      d3d12_test::Check(input.dynamic_.requested == 3 && input.dynamic_.intent == restore
                           && input.dynamic_.applied_intent != restore && input.dynamic_.window_serial == old_serial,
                       "the restored intent cannot learn from B-only sources or repeat the failed lower trial");
      close(7, 25863us);
      d3d12_test::Check(input.dynamic_.applied_intent == restore && input.dynamic_.delivery == VfgDynamicDeliveryState::CONFIRMED
                           && !input.dynamic_.last_window,
                       "only a new same-source physical pair confirms restored 3x and starts its fresh window");
    }
    for (const bool more_sources : {false, true}) {
      AsyncWindow input(+[]() noexcept { return Settings{}; });
      const Settings settings{.enabled = true, .multiplier = 4,
                              .dynamic = {.enabled = true, .maximum = 4, .target_fps = 116}};
      input.StartDynamic(settings.dynamic, settings.multiplier);
      AsyncWindow::Slot slot;
      auto at = Clock::time_point{1s};
      const auto deliver = [&](uint32_t multiplier, Clock::duration cycle, uint64_t intent = 0) {
        const auto source = ++slot.frame.source_sequence;
        slot.frame.source_epoch = 7;
        slot.run = {.multiplier = multiplier, .dynamic = true,
                    .intent = intent != 0 ? intent : input.dynamic_.intent, .admission = source};
        at += cycle;
        slot.queued_base.accepted = at - (more_sources && multiplier == 3 ? 28ms : 33ms);
        DynamicDelivery delivery{.limits = {.external_output = 116},
            .run = slot.run, .generation = 1, .clock_epoch = 3, .external_clock = (3ull << 32) | 116,
            .source_epoch = 7, .source_sequence = source, .model = settings.model,
            .arrival = at - (more_sources && multiplier == 3 ? 30ms : 35ms), .completed = at,
            .accepted = (1u << multiplier) - 1, .gpu_readable = ((1u << multiplier) - 1) & ~1u,
            .usable = true, .preparation = WindowResult::READY};
        for (uint32_t phase = 1; phase < multiplier; ++phase) {
          delivery.pictures[phase] = {.returned = at - cycle + cycle * phase / multiplier,
                                      .ordinal = static_cast<uint32_t>(source * 8 + phase), .clock_epoch = 3, .external_clock = delivery.external_clock};
        }
        delivery.pictures[0] = {.returned = at, .ordinal = static_cast<uint32_t>(source * 8 + 7), .clock_epoch = 3};
        input.ObserveDynamic(slot, delivery, settings);
      };
      const auto old = input.dynamic_.intent;
      for (unsigned n = 0; n < 130 && input.dynamic_.requested == 4; ++n) deliver(4, 34482us);
      d3d12_test::Check(input.dynamic_.requested == 3 && input.dynamic_.applied == 4 && input.dynamic_.intent != old,
                       "both observed external 116 prefixes try the same adjacent mode");
      deliver(4, 34482us, old);
      d3d12_test::Check(input.dynamic_.applied == 4 && input.dynamic_.requested == 3,
                       "a closed old source is not a success receipt for a new intent");
      for (unsigned n = 0; n < 100 && input.dynamic_.requested == 3; ++n) {
        deliver(3, more_sources ? 25862us : 34482us);
        if (more_sources && input.dynamic_.decision.action == dynamic_fg::Action::ACCEPT_TRIAL) break;
      }
      d3d12_test::Check(input.dynamic_.requested == (more_sources ? 3u : 4u)
                           && input.dynamic_.decision.action == (more_sources ? dynamic_fg::Action::ACCEPT_TRIAL
                                                                            : dynamic_fg::Action::RESTORE),
                       "the same physical clock accepts or rejects a probe only from its measured delivery");
    }
    enum class TrialChange {
      OWNER, CLOCK, UNKNOWN_PROFILE, FALLBACK_REFERENCE, UNOBSERVABLE, SWITCH_COST, VRR_MISSING, VRR_DISABLED, LIMIT, REVOKED, MONITOR
    };
    for (const auto change : {TrialChange::OWNER, TrialChange::CLOCK, TrialChange::UNKNOWN_PROFILE,
                              TrialChange::FALLBACK_REFERENCE, TrialChange::UNOBSERVABLE, TrialChange::SWITCH_COST,
                              TrialChange::VRR_MISSING, TrialChange::VRR_DISABLED,
                              TrialChange::LIMIT, TrialChange::REVOKED, TrialChange::MONITOR}) {
      AsyncWindow input(+[]() noexcept { return Settings{}; });
      const bool new_constraint = change == TrialChange::LIMIT || change == TrialChange::REVOKED
          || change == TrialChange::MONITOR || change == TrialChange::VRR_DISABLED;
      const bool reacquire = change != TrialChange::OWNER && !new_constraint;
      const bool tearing_reference = change == TrialChange::FALLBACK_REFERENCE;
      auto output_mode = (tearing_reference ? dynamic_fg::DisplayMode::TEARING : dynamic_fg::DisplayMode::VRR);
      bool display_missing = false;
      const Settings settings{.enabled = true, .multiplier = 3, .prefer_driver_pacing = true,
                              .dynamic = {.enabled = true, .maximum = 4, .target_fps = (reacquire ? 0u : 116u)}};
      // Isolate the upper neighbor; this simulated runtime has refused 2x.
      input.StartDynamic(settings.dynamic, settings.multiplier, 1u << 2, settings.model);
      AsyncWindow::Slot slot;
      auto at = Clock::time_point{1s};
      uint32_t ordinal = 0, profile_cap = 116;
      uintptr_t monitor = 1;
      uint64_t epoch = 3, external = (3ull << 32) | 116, driver_limit_epoch = 0;
      const auto close = [&](Clock::duration step, bool nexus_first, std::optional<uint64_t> first_clock = {},
                             bool images = true) {
        const auto source = ++slot.frame.source_sequence;
        slot.frame.source_epoch = 7;
        const auto mode = input.dynamic_.requested;
        slot.run = {.multiplier = mode, .dynamic = true, .intent = input.dynamic_.intent, .admission = source};
        at += mode * step;
        const auto arrival = at - 35ms;
        slot.queued_base.accepted = arrival + 1ms;

        DynamicDelivery delivery{.limits = {.external_output = static_cast<uint32_t>(external), .refresh_hz = 120.,
                                           .display = output_mode},
            .run = slot.run, .generation = 1, .clock_epoch = epoch, .external_clock = external,
            .driver_limit_epoch = driver_limit_epoch, .source_epoch = 7, .source_sequence = source, .display_monitor = monitor, .model = settings.model,
            .driver_limit_hint = profile_cap, .allow_tearing = true, .display_observation_missing = display_missing,
            .arrival = arrival, .completed = at, .accepted = (images ? (1u << mode) - 1 : 1u),
            .gpu_readable = (images ? ((1u << mode) - 1) & ~1u : 0u),
            .usable = true, .prefer_driver = true, .preparation = WindowResult::READY};
        for (uint32_t phase = 1; images && phase < mode; ++phase) {
          delivery.pictures[phase] = {.returned = at - (mode - phase) * step, .ordinal = ++ordinal,
              .clock_epoch = delivery.clock_epoch,
              .external_clock = (phase == 1 ? first_clock.value_or(external) : external),
              .pacing = (phase == 1 && nexus_first ? PacingOwner::NEXUS : PacingOwner::NVIDIA_DRIVER)};
        }
        delivery.pictures[0] = {.returned = at, .ordinal = ++ordinal, .clock_epoch = delivery.clock_epoch,
            .external_clock = delivery.external_clock};
        input.ObserveDynamic(slot, delivery, settings);
      };
      const auto score = [&](Clock::duration step, bool one_nexus = false) {
        const auto serial = input.dynamic_.window_serial;
        for (unsigned n = 0; n < 120 && input.dynamic_.window_serial == serial; ++n) close(step, one_nexus && n == 0);
        d3d12_test::Check(input.dynamic_.window_serial > serial && input.dynamic_.last_window,
                         "each replay supplies a full physical-count window");
      };
      const auto incumbent_step = (change == TrialChange::SWITCH_COST ? 9091us : 8772us);
      score(incumbent_step);
      score(incumbent_step);
      d3d12_test::Check(input.dynamic_.requested == 4 && input.dynamic_.decision.action == dynamic_fg::Action::PROBE_UP,
                       "a measured deficit at 3x starts a trial of the legal higher mode");
      if (reacquire) {
        const auto trial = input.dynamic_.intent;
        if (change == TrialChange::SWITCH_COST) {
          for (int n = 0; n < 12; ++n) {
            close(8772us, false, {}, false);
          }
        }
        const auto old_clock = std::exchange(external, 0);
        if (change == TrialChange::VRR_MISSING) {
          ++epoch;
          display_missing = true;
          output_mode = dynamic_fg::DisplayMode::TEARING;
        }
        if (change == TrialChange::UNKNOWN_PROFILE) {
          profile_cap = 0;
        }
        close(8772us, false, old_clock);
        d3d12_test::Check(input.dynamic_.intent == trial && input.dynamic_.applied == 4
                             && input.confirmed_mode_.multiplier == 4 && input.dynamic_.controller.Active() == 3
                             && input.dynamic_.controller.Changing()
                             && input.dynamic_.goal.effective
                                 == (output_mode == dynamic_fg::DisplayMode::TEARING ? 120. : 116.),
                         "a temporary fallback reference is live, but real 4x does not replace its 3x trial incumbent");
        if (change == TrialChange::SWITCH_COST) {
          d3d12_test::Check(input.dynamic_.conversion_cost.changes_lost > 20.,
                           "the frozen 110-FPS baseline still prices a switch across a lost-clock first 4x receipt");
        }
        if (change == TrialChange::UNOBSERVABLE) {
          for (int n = 0; n < 100 && input.dynamic_.requested == 4; ++n) {
            close(8621us, false);
          }
          d3d12_test::Check(input.dynamic_.requested == 3 && input.dynamic_.decision.action == dynamic_fg::Action::RESTORE
                               && !input.dynamic_.last_window,
                           "an entire 116-FPS interval on an unobserved external clock bounds the old trial without a score");
          continue;
        }
        // The returning clock changes identity, not the cap or the goal.
        profile_cap = 116;
        external = (5ull << 32) | 116;
        if (change == TrialChange::VRR_MISSING) {
          display_missing = false;
          output_mode = dynamic_fg::DisplayMode::VRR;
        }
        ++epoch;
        close(8772us, false, 0);
        d3d12_test::Check(!input.dynamic_.last_window && input.dynamic_.window.Empty()
                             && input.dynamic_.intent == trial && input.dynamic_.controller.Active() == 3,
                         "mixed clocks cannot finish a trial or pollute its next complete window");
        score(change == TrialChange::SWITCH_COST ? 8621us : 8772us);
        d3d12_test::Check(input.dynamic_.requested == 3 && input.dynamic_.decision.action == dynamic_fg::Action::RESTORE,
                         "the first comparable 4x window still restores when throughput fails to repay the trial");
        continue;
      }
      if (new_constraint) {
        if (change == TrialChange::LIMIT) {
          profile_cap = 118;
          external = (5ull << 32) | profile_cap;
        } else if (change == TrialChange::REVOKED) {
          external = 0;
          ++driver_limit_epoch;
        } else if (change == TrialChange::VRR_DISABLED) {
          external = 0;
          output_mode = dynamic_fg::DisplayMode::TEARING;
        } else {
          monitor = 2;
        }
        ++epoch;
        close(8772us, false);
        d3d12_test::Check(input.dynamic_.applied == 4 && input.dynamic_.controller.Active() == 4
                             && !input.dynamic_.controller.Changing() && input.dynamic_.goal.effective == 116.,
                         "an actual new limit or monitor starts a distinct comparison even at the same goal");
        continue;
      }
      score(8772us);
      d3d12_test::Check(input.dynamic_.requested == 3 && input.dynamic_.decision.action == dynamic_fg::Action::RESTORE,
                       "equal 4x delivery fails its own measured trial");
      score(8772us);
      score(8772us, true);
      d3d12_test::Check(input.dynamic_.last_window->pacing_mask == ((1u << static_cast<unsigned>(PacingOwner::NEXUS))
                            | (1u << static_cast<unsigned>(PacingOwner::NVIDIA_DRIVER))),
                       "one physically accepted software I contributes to the mixed owner window");
      score(8772us);
      score(8772us);
      d3d12_test::Check(input.dynamic_.requested == 3 && input.dynamic_.applied == 3,
                       "one software I must not erase a measured rejection and provoke another 4x trial");

      score(10ms);
      score(10ms);
      d3d12_test::Check(input.dynamic_.requested == 4 && input.dynamic_.decision.action == dynamic_fg::Action::PROBE_UP,
                       "a real sustained source slowdown can reopen the higher trial");
      score(8620us);
      d3d12_test::Check(input.dynamic_.requested == 4 && input.dynamic_.decision.action == dynamic_fg::Action::ACCEPT_TRIAL,
                       "genuinely higher physical delivery can still keep 4x");
    }
  }

  static void CheckAsyncDriverResume(d3d12_test::Gpu* gpu, HWND hwnd) {
    using namespace std::chrono_literals;
    using namespace standalone_vfg_window_cases;
    enum class Trial { QUEUED, EXPIRED, CURRENT };
    for (const auto trial : {Trial::QUEUED, Trial::EXPIRED, Trial::CURRENT}) {
      const auto probe = [&](AsyncWindow& input, WindowFrameDx12 frame, ID3D12Fence* gate, auto release_physical) {
        constexpr UINT flags = DXGI_PRESENT_ALLOW_TEARING;
        // The physical Present is mocked. Do not take a disjoint clock
        // or a scan from the underlying chain that never received that Present.
        feedback = {};
        native_statistics = reinterpret_cast<GetStatistics>((*reinterpret_cast<void***>(active->physical.Get()))[16]);
        const detours::Hook hook{"test VFG async driver feedback", reinterpret_cast<void**>(&native_statistics),
                                 reinterpret_cast<void*>(&ObserveStatistics), &statistics_record};
        size_t failed = 0;
        Check(detours::AttachAll(std::array{hook}, &failed) == 1, "VFG holds the synthetic driver epoch");
        const auto detach = [&](void*) { detours::Detach(hook); };
        const std::unique_ptr<void, decltype(detach)> bound(active, detach);
        auto& output = input.output_;
        const auto submit = [&] {
          WindowReceiptDx12 receipt;
          input.Prepare(frame, &receipt);
          Check(input.Present(0, flags, &receipt) == S_OK && receipt.backend_sequence == frame.source_sequence,
                "VFG accepts the driver recovery source once");
        };
        const auto await_base = [&] {
          std::unique_lock lock(input.mutex_);
          Check(input.wake_.wait_for(lock, 2s, [&] { return input.status_.base_callbacks == frame.source_sequence; }),
                "VFG driver recovery reaches the physical consumer");
        };
        submit();
        await_base();
        // Scale the source clock to keep scheduler jitter away from the
        // deadline. The old B scanned early, yet the B estimate exceeds D.
        const auto now = Clock::now();
        const auto settings = active->settings;
        output.PublishDriverClock(2);
        const auto clock = output.DriverClock(0, flags);
        Check(clock && output.history_, "VFG seeds a driver clock and a preceding B");
        output.history_->arrival = output.history_->source_clock = now - 750ms;
        output.last_output_submitted_ = now - 700ms;
        output.previous_base_scan_ = Window::BaseTime{frame.source_epoch, frame.source_sequence, output.pacing_epoch_, now - 350ms};
        output.source_to_output_ = 400ms;
        output.post_driver_return_[0] = 4s;
        {
          auto& worker = *output.worker_;
          std::unique_lock lock(worker.mutex);
          const Batch planned{.multiplier = 3};
          worker.Timings(planned).playout_service_times[0].Record(500.);
          if (trial == Trial::QUEUED) {
            worker.active_batch = std::make_shared<Batch>();
            worker.active_batch->inputs_retired.store(true);
          }
        }
        auto& source = input.source_feedback_;
        source = {.settings = settings, .epoch = frame.source_epoch, .sequence = frame.source_sequence};
        for (int n = 0; n < 4; ++n) source.Observe(0, 3, clock, flags, false);
        input.source_cadence_ = {.settings = settings, .driver_clock = clock, .epoch = frame.source_epoch,
                                 .sequence = frame.source_sequence, .anchor = output.last_output_submitted_};
        Check(source.suspended && input.producer_->Wait(gate, 1) == S_OK, "VFG suspends the budget and holds the new B");
        ++frame.source_sequence;
        ++frame.color_version;
        submit();
        Check(active->physical_entered->try_acquire_for(2s), "VFG attempts B while the new source fence is pending");
        {
          std::scoped_lock lock(input.mutex_);
          Check(input.presenting_ != nullptr, "VFG keeps the B owner through physical return");
          auto& slot = *input.presenting_;
          Check(slot.source_driver_clock == clock && !slot.source_budget.Current() && slot.source_budget_due > Clock::now()
                    && slot.model.batch && slot.model.batch->queued_behind_model == (trial == Trial::QUEUED)
                    && input.copied_->GetCompletedValue() < slot.copy_value,
                "VFG reaches the suspended driver path with the intended model backlog and source deadline");
          // Admission was timely. Only the physical return misses its deadline.
          if (trial == Trial::EXPIRED) slot.source_budget_due = Clock::now() - 1ms;
        }
        release_physical();
        await_base();
        Check(active->present_count == 2 && !input.status_.generated_callbacks && output.DriverClock(0, flags) == clock
                  && source.suspended == (trial != Trial::CURRENT)
                  && source.retried_driver_clock == (trial == Trial::CURRENT ? clock : 0)
                  && output.LastClosedMode().stale_driver_clock == (trial == Trial::EXPIRED ? clock : 0),
              "VFG restores only an idle, current driver group and preserves the already accepted B");
      };
      RunAsyncModelPreparation(gpu, hwnd, AsyncModelCase::PREFEED, probe);
    }
  }

  static void CheckDriverResume(AsyncWindow& input) {
    using namespace pacing::playout;
    using namespace std::chrono_literals;
    using d3d12_test::Check;
    // DX12 3x, in ms relative to source arrival. Split the
    // observed B projection into a synthetic submit and post-return cost.
    constexpr double period = 1000. / 116.;
    constexpr double previous = -11.5312, scan = -5.620;
    const Group group{.source = {9, 3, 1643, 7}, .base_at = 17.934, .step_ms = period, .multiplier = 3,
                      .timing = Timing::MEASURED, .natural_base_at = 6.403};
    const Opportunity slot{.display_at = 6.403, .writable_at = .1656};
    const Phase i1{.index = 1, .state = PhaseState::IN_FLIGHT, .readable_at = 11.654};
    const DriverReturnBudget driver{.period_ms = period, .last_return = previous + 1.0973,
                                    .base = {.submit_ms = .1074, .after_receipt_ms = 28.886}};
    const auto cost = driver.base.after_receipt_ms;
    const auto choice = Choose(group, {.source = group.source, .now = slot.writable_at, .opportunities = {&slot, 1},
                                      .phases = {&i1, 1}, .base_source_pending = true, .driver_output = driver});
    const bool stale = StaleDriverBaseCost(group, choice, 0., previous, scan, cost);
    Check(choice.action == Action::BASE && choice.display_at && std::abs(*choice.display_at - 29.159) < 1e-8 && stale,
          "VFG detects a B-only driver projection disproved by the preceding scan");
    Check(!StaleDriverBaseCost(group, choice, 0., previous, std::nullopt, cost)
              && !StaleDriverBaseCost(group, choice, 0., previous, .5, cost)
              && !StaleDriverBaseCost(group, choice, 0., previous, scan, 5.5),
          "VFG cannot retry without a matched early scan or when actual GPU work explains the cost");
    // Healthy 3x #1244 delivered I1 and I2 and projected B before its deadline.
    const Group healthy{.source = {9, 3, 1244, 7}, .base_at = 42.079, .step_ms = period, .multiplier = 3};
    const Choice on_time{.action = Action::BASE, .display_at = 33.556};
    Check(!StaleDriverBaseCost(healthy, on_time, 0., -25.6146, 7.619, cost)
              && !StaleDriverBaseCost(healthy, on_time, 0., previous, scan, cost),
          "VFG leaves a feasible B projection alone");

    constexpr UINT flags = DXGI_PRESENT_ALLOW_TEARING;
    auto& output = input.output_;
    output.PublishDriverClock(116);
    const auto clock = output.DriverClock(0, flags);
    const auto other = clock + (1ull << 32);
    output.closed_mode_.stale_driver_clock = clock;
    output.submit_cost_ = 1ms;
    output.post_driver_return_ = {28ms, 2ms};
    output.base_copy_gpu_cost_ = 3ms;
    output.DiscardStaleDriverCost(other);
    Check(clock && output.submit_cost_ == 1ms && output.post_driver_return_[0] == 28ms,
          "VFG discarded a cost on the wrong driver clock");
    auto& state = input.source_feedback_;
    state = {.settings = {.enabled = true, .multiplier = 3, .prefer_driver_pacing = true}, .epoch = 3};
    const auto available = [&] { return input.SourceBudgetAvailable(state.settings, state.epoch); };
    const auto suspend = [&] {
      for (unsigned n = 1; n <= 4; ++n) {
        Check(!state.Observe(0, 3, clock, flags, stale) && available() == (n < 4),
              "VFG preserves all four empty groups before suspending the source budget");
      }
    };
    suspend();
    Check(!state.Observe(0, 3, clock, flags, false) && !state.Observe(0, 3, clock, flags | DXGI_PRESENT_DO_NOT_WAIT, stale)
              && !state.Observe(0, 3, 0, flags, stale) && state.suspended,
          "VFG cannot retry an unproven, nonblocking or unclocked source");
    auto two = state;
    two.settings.multiplier = 2;
    auto dynamic = state;
    dynamic.run.dynamic = true;
    Check(!two.Observe(0, 2, clock, flags, stale) && !dynamic.Observe(0, 3, clock, flags, stale),
          "VFG fixed driver recovery leaked into 2x or dynamic admission");
    Check(state.Observe(0, 3, clock, flags, stale) && available(),
          "VFG did not restore the next source budget after a proven stale projection");
    output.DiscardStaleDriverCost(clock);
    Check(output.submit_cost_ == 1ms && output.post_driver_return_[0] == 0ms && output.post_driver_return_[1] == 2ms
              && output.base_copy_gpu_cost_ == 3ms && output.DriverClock(0, flags) == clock
              && !output.LastClosedMode().stale_driver_clock,
          "VFG recovery must clear only the stale B cost and keep GPU work and the external cadence");
    suspend();
    Check(!state.Observe(0, 3, clock, flags, stale) && state.suspended,
          "VFG retried the same driver generation indefinitely");
    auto renewed = state;
    Check(renewed.Observe(0, 3, other, flags, stale) && !renewed.suspended,
          "VFG confused a new driver clock with a spent same-rate clock");
    Check(!state.Observe(1, 3, clock, flags, false) && state.suspended
              && !state.Observe(1, 3, clock, flags, false) && !state.suspended,
          "VFG lost the existing two productive group recovery");
    suspend();
    Check(!state.Observe(0, 3, clock, flags, stale) && state.suspended,
          "VFG partial groups renewed a consumed driver retry");
    Check(!state.Observe(2, 3, clock, flags, false) && !state.suspended,
          "VFG did not resume after a complete 3x group");
    suspend();
    Check(state.Observe(0, 3, clock, flags, stale) && !state.suspended,
          "VFG did not rearm after confirmed full delivery");
  }

  static void CheckSourceAnchor() {
    using namespace std::chrono_literals;
    Window window(nullptr);
    window.source_knots_.push_back({.time = 10.4, .source = 1});
    window.RefineSourceToOutput(10400us, 1, false);
    window.RefineSourceToOutput(22400us, 2, false);
    d3d12_test::Check(window.source_to_output_ == 13400us && std::abs(window.source_knots_[0].time - 13.4) < 1e-9
                         && window.source_knots_[0].exact_time == pacing::exact::Rational(134, 10),
                      "VFG Window updates an intake estimate from the B-only opportunity");
    window.RefineSourceToOutput(24100us, 2, true);
    window.RefineSourceToOutput(18400us, 2, false);
    d3d12_test::Check(window.source_to_output_ == 24100us && std::abs(window.source_knots_[0].time - 24.1) < 1e-9,
                      "VFG Window uses matched actual scan in preference to an estimated B opportunity");
    window.RefineSourceToOutput(26500us, 3, false);
    d3d12_test::Check(window.source_to_output_ == 24700us,
                      "a missing scan for the next source does not permanently freeze the old presentation offset");
    constexpr int64_t ticks = 499999, frequency = 10000000;
    const auto point = TimeFromQpc(ticks, frequency);
    const auto exact = pacing::exact::FromQpc(ticks, 0, frequency);
    pacing::FixedOpportunityClock clock;
    clock.Reset(3, Milliseconds(point), 60, 1, 40, 0., exact);
    d3d12_test::Check(ExactMilliseconds(point.time_since_epoch()) == exact
                         && clock.ExactTimeOf(3) == pacing::exact::Rational(499999, 10000)
                         && clock.ExactTimeOf(4) == exact + pacing::exact::Rational(50, 3),
                      "DXGI QPC and fixed opportunities keep their actual anchor on the source clock");

    AsyncWindow input(+[]() noexcept { return Settings{}; });
    Settings selected{.enabled = true, .multiplier = 3, .output_fps = 116,
                      .dynamic = {.enabled = true, .maximum = 4}};
    WindowFrameDx12 frame{.source_epoch = 5, .source_sequence = 7, .color_version = 7, .enabled = true};
    const auto old = input.SelectSourceRun(frame, selected);
    input.dynamic_.requested = 4;
    input.dynamic_.intent = ++input.next_dynamic_intent_;
    d3d12_test::Check(old.dynamic && old.multiplier == 3 && input.SelectSourceRun(frame, selected).multiplier == 3,
                      "busy retry retains the same source plan despite a newer selection");
    auto next = frame;
    ++next.source_sequence;
    ++next.color_version;
    const auto newer = input.SelectSourceRun(next, selected);
    pacing::playout::SourceBudgetLease lease;
    lease.Publish(10);
    std::atomic<const Window::QueuedBase*> queued{nullptr};
    std::atomic_bool retiring{false}, cancelled{false};
    const Window::Backpressure grant{nullptr, queued, retiring, cancelled, selected, lease, 10, 0, true,
                                    old, frame.source_epoch, frame.source_sequence};
    d3d12_test::Check(newer.dynamic && newer.multiplier == 4
                         && grant.SourceBudgetMatches(selected, frame.source_epoch, frame.source_sequence)
                         && !grant.SourceBudgetMatches(selected, next.source_epoch, next.source_sequence),
                      "the new rate leaves the old lease live but cannot consume its admission");
    auto manual = selected;
    manual.dynamic.enabled = false;
    auto inactive = manual;
    inactive.dynamic.maximum = 7;
    d3d12_test::Check(SameSourceBudget(manual, inactive, false),
                      "editing an inactive maximum leaves the original fixed clock in place");
    CheckDriverResume(input);
  }

  static void Run(d3d12_test::Gpu* gpu, HWND hwnd, Scenario scenario) {
    using namespace std::chrono_literals;
    using namespace standalone_vfg_window_cases;
    constexpr UINT FLAGS = DXGI_PRESENT_DO_NOT_WAIT;
    constexpr UINT ANCHOR_REFRESH = 100;
    constexpr UINT PREVIOUS_PRESENT = 7;
    constexpr uint8_t PHASE_BYTE = 0x58;
    const bool phase_reaches = scenario == Scenario::LATE_PHASE_REACHES;
    const bool phase_misses = scenario == Scenario::LATE_PHASE_MISSES;
    const UINT sync = (phase_reaches ? 0u : 1u);
    const bool slow_copy = scenario == Scenario::PENDING_BASE_COPY;
    const bool paid_retry = scenario == Scenario::PAID_VRR_BUSY_BASE;
    const bool auto_two = scenario == Scenario::AUTO_TWO_NEXUS;
    const bool nexus_two = auto_two || scenario == Scenario::FIXED_TWO_NEXUS;
    const bool during_copy = scenario == Scenario::PUBLISHED_DURING_BASE_COPY || scenario == Scenario::PUBLISHED_AFTER_DEADLINE;
    const bool use_phase = phase_reaches || phase_misses || during_copy || nexus_two;
    const UINT refresh_hz = (use_phase || slow_copy ? 10 : 120);
    // Keep the synthetic source dates away from a refresh boundary so QPC
    // conversion differences do not move the reserved B into a different slot.
    const auto source_interval = (phase_reaches ? 110ms : phase_misses ? 95ms : 33ms);

    Case test{.gpu = gpu, .mock_physical_present = true};
    if (during_copy || (nexus_two && !auto_two)) test.settings.multiplier = 2;
    if (nexus_two) test.settings.prefer_driver_pacing = true;
    test.settings.dynamic.enabled = auto_two;
    if (paid_retry) test.settings.output_fps = 116;
    ComPtr<IDXGISwapChain1> chain;
    Check(active == nullptr
              && gpu->factory->CreateSwapChainForHwnd(gpu->queue.Get(), hwnd, &DESCRIPTION, nullptr, nullptr, &chain) == S_OK
              && SUCCEEDED(chain.As(&test.physical)),
          "VFG fixed pacing creates a WARP swap chain on the fixture window");
    auto** vtable = *reinterpret_cast<void***>(test.physical.Get());
    native_present = reinterpret_cast<NativePresent>(vtable[8]);
    native_statistics = reinterpret_cast<GetStatistics>(vtable[16]);
    const detours::Hook statistics_hook{"test VFG fixed refresh feedback", reinterpret_cast<void**>(&native_statistics),
        reinterpret_cast<void*>(&ObserveStatistics), &statistics_record};
    active = &test;
    const detours::Hook foreground_hook{"test VFG VRR window eligibility", reinterpret_cast<void**>(&native_foreground),
        reinterpret_cast<void*>(&ObserveForeground), &foreground_record};
    const auto unhook = [&](Case*) {
      if (paid_retry) {
        detours::Detach(foreground_hook);
        fixture_foreground = nullptr;
      }
      detours::Detach(statistics_hook);
      detours::Detach(PresentHook());
      active = nullptr;
    };
    const std::unique_ptr<Case, decltype(unhook)> registration(&test, unhook);
    size_t failed = 0;
    Check(detours::AttachAll(std::array{PresentHook(), statistics_hook}, &failed) == 2, "VFG fixed pacing hooks");
    if (paid_retry) {
      fixture_foreground = hwnd;
      Check(detours::AttachAll(std::array{foreground_hook}, &failed) == 1, "VFG mock foreground query");
    }

    Window window(+[]() noexcept { return active->settings; });
    Check(window.Initialize(gpu->queue.Get(), test.physical.Get(), SDR_SPACE, nullptr, +[](Worker&) {}) == S_OK,
          "VFG fixed pacing initializes production Window");
    auto base = gpu->Texture(WIDTH, HEIGHT, FORMAT);
    const auto base_pixels = Pixels(WIDTH, Pixel{20, 153, 52, 255});
    Upload(gpu, base.Get(), base_pixels);
    const auto images = std::make_shared<Images>();
    const auto batch = std::make_shared<Batch>();
    batch->generation = window.model_generation_;
    batch->reference_sequence = 1;
    batch->multiplier = (nexus_two ? 2u : test.settings.multiplier);
    Check(SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&images->image_ready))),
          "VFG fixed pacing uses a WARP output fence");
    if (use_phase) {
      auto& output = batch->outputs[0];
      const auto desc = base->GetDesc();
      UINT64 bytes = 0;
      gpu->device->GetCopyableFootprints(&desc, 0, 1, 0, &output.footprint, nullptr, nullptr, &bytes);
      const auto upload = gpu->Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
      void* mapped = nullptr;
      const D3D12_RANGE no_reads{};
      Check(SUCCEEDED(upload->Map(0, &no_reads, &mapped)), "VFG late phase maps WARP staging pixels");
      std::memset(mapped, PHASE_BYTE, static_cast<size_t>(bytes));
      upload->Unmap(0, nullptr);
      output.buffer = gpu->Buffer(bytes, D3D12_HEAP_TYPE_DEFAULT);
      gpu->Retain(upload.Get());
      gpu->list->CopyResource(output.buffer.Get(), upload.Get());
      gpu->Transition(output.buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      batch->ready_values[0] = 1;
    }
    gpu->Submit();
    ComPtr<ID3D12Resource> backbuffer;
    Check(SUCCEEDED(test.physical->GetBuffer(test.physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer))),
          "VFG fixed pacing writable WARP backbuffer");
    const auto expect_pixels = [&](const auto& pixels, const char* message) {
      auto transfer = gpu->CreateTextureTransfer(backbuffer.Get());
      gpu->Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu->RecordTextureReadback(backbuffer.Get(), transfer);
      gpu->Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
      gpu->Submit();
      Check(gpu->ReadTexture(transfer) == pixels, message);
    };

    const auto arrival = Clock::now();
    batch->queued_at = arrival;
    window.history_ = Source{.epoch = 1, .sequence = 1, .color_version = 1, .arrival = arrival - source_interval,
                             .source_clock = arrival - source_interval};
    window.last_picture_ = {.source = 1, .phase = pacing::BASE_PHASE};
    const Window::PreparedModel prepared{.batch = batch, .images = images, .result = WindowResult::READY,
                                         .generation = batch->generation};
    const WindowFrameDx12 frame{.source_epoch = 1, .source_sequence = 2, .color_version = 2, .complete_base = base.Get()};
    WindowReceiptDx12 receipt;
    const auto run = (auto_two ? SourceRun{.multiplier = 2, .dynamic = true, .intent = 1} : SourceRun{});
    Check(window.Prepare(frame, &receipt, arrival, 0, gpu->fence.Get(), gpu->serial, &prepared, {}, false, run) == WindowResult::READY
              && receipt.generation_scheduled && gpu->fence->GetCompletedValue() >= gpu->serial,
          "VFG fixed pacing has a readable B and an active pair");
    if (nexus_two) {
      Check(SUCCEEDED(images->image_ready->Signal(1)), "VFG 2x has a real WARP I1 fence");
      batch->ready_phases.store(1u << 1, std::memory_order_release);
      const auto now = Milliseconds(Clock::now());
      auto& pending = *window.pending_;
      pending.playout = pacing::playout::Group{
          .source = {window.generation_, pending.source.epoch, pending.source.sequence, batch->generation},
          .base_at = now + 500., .step_ms = 15., .multiplier = 2, .first_image_at = now, .natural_base_at = now};
      pending.playout_clock_epoch = window.pacing_epoch_;
      // A ready, otherwise viable old meter exposes the actual route on I1
      // without requiring an NVIDIA driver on the WARP device.
      window.flip_target_.emplace();
      pending.flip_plan = FlipMeterPlan{.outputs = 2, .batch_ms = 32.f, .first_display = now + 200., .base_due = now + 500.};
      bool attempted = false;
      Check(window.Present(0, 0, &receipt, &attempted) == S_OK && attempted
                && test.present_count == 2 && (test.presents[0].flags & FLAGS) != 0
                && (test.presents[1].flags & FLAGS) == 0 && window.pacing_owner_ == PacingOwner::NEXUS
                && !window.last_output_metered_ && window.current_settings_.prefer_driver_pacing,
            "the actual 2x group uses Nexus for I1 and B without clearing the saved NVIDIA preference");
      expect_pixels(base_pixels, "VFG Nexus 2x preserves the true B pixels");
      return;
    }
    if (paid_retry) {
      // Only DXGI acceptance, ownership and VRR feedback are mocked. B's
      // retries exercise the real Window, copy fence and backbuffer.
      const auto start = Clock::now();
      window.pacing_sync_ = 0;
      window.pacing_tearing_ = true;
      window.output_limit_.target_fps = 116;
      window.refresh_rate_ = {120, 1};
      window.display_foreground_ = true;
      window.display_vrr_ = {.status = DisplayVrrStatus::OK, .enabled = true, .in_vrr_mode = true};
      window.next_vrr_sample_ = start + 2s;
      window.next_budget_submission_ = Milliseconds(start + 2s);
      feedback = {};
      auto& pending = *window.pending_;
      pending.playout = pacing::playout::Group{
          .source = {window.generation_, pending.source.epoch, pending.source.sequence, batch->generation},
          .base_at = Milliseconds(start + 100ms), .step_ms = 1000. / 116., .multiplier = batch->multiplier,
          .natural_base_at = Milliseconds(start + 10ms)};
      pending.playout_clock_epoch = window.pacing_epoch_;
      batch->finished.store(true, std::memory_order_release);
      std::atomic<const Window::QueuedBase*> queued = nullptr;
      const std::atomic_bool idle = false;
      pacing::playout::SourceBudgetLease lease;
      lease.Publish(2);
      const Window::Backpressure granted{gpu->fence.Get(), queued, idle, idle, test.settings, lease, 2};
      test.mock_held_index = 0;
      test.mock_held_result = DXGI_ERROR_WAS_STILL_DRAWING;
      constexpr UINT flags = FLAGS | DXGI_PRESENT_ALLOW_TEARING;
      bool attempted = false;
      for (auto result = DXGI_ERROR_WAS_STILL_DRAWING; !attempted && Clock::now() < start + 350ms;) {
        result = window.Present(0, flags, &receipt, &attempted, &granted);
        Check(result == DXGI_ERROR_WAS_STILL_DRAWING, "VFG first paid physical B is busy");
        if (!attempted) std::this_thread::sleep_for(1ms);
      }
      Check(attempted && test.present_count == 1 && window.pending_ && window.pending_->retained_paid_base_at
              && window.physical_presents_.Earliest(1) == Clock::time_point{},
            "VFG the reserved B reaches a real busy attempt without charging quota");
      const auto read = window.pending_->last_read;
      Check(window.Present(0, flags, &receipt, &attempted, &granted) == S_OK && attempted
              && test.present_count == 2 && !window.pending_ && receipt.first_read_value == read
              && window.physical_presents_.Earliest(1) != Clock::time_point{}
              && window.physical_presents_.Earliest(2) == Clock::time_point{},
            "VFG retries the identical B without restoring its stale source preference and charges once");
      expect_pixels(base_pixels, "VFG source-paid VRR fallback preserves the physical B pixels");
      return;
    }
    if (during_copy) {
      // Publish on the real WARP fence at the first settings observation after
      // staging B. Both decisions began with the same unpublished image.
      test.window_owner = &window;
      window.settings_ = +[]() noexcept {
        auto& owner = *active->window_owner;
        if (owner.pending_ && owner.pending_->copied_to && owner.pending_->batch
            && owner.pending_->batch->ready_phases.load() == 0
            && SUCCEEDED(owner.pending_->images->image_ready->Signal(1))) {
          owner.pending_->batch->ready_phases.store(1u << 1, std::memory_order_release);
          owner.worker_->NotifyOutput();
        }
        return active->settings;
      };
      window.pacing_sync_ = 0;
      window.pacing_tearing_ = true;
      const auto start = Milliseconds(Clock::now());
      const bool room = scenario == Scenario::PUBLISHED_DURING_BASE_COPY;
      auto& pending = *window.pending_;
      pending.playout = pacing::playout::Group{
          .source = {window.generation_, pending.source.epoch, pending.source.sequence, batch->generation},
          .base_at = start + (room ? 35. : -2.), .step_ms = 15., .multiplier = 2,
          .timing = pacing::playout::Timing::MEASURED, .first_image_at = start, .natural_base_at = start - 5.};
      pending.playout_clock_epoch = window.pacing_epoch_;
      bool attempted = false;
      const auto result = window.Present(0, DXGI_PRESENT_ALLOW_TEARING, &receipt, &attempted);
      Check(result == S_OK && attempted && batch->ready_phases.load() == (1u << 1)
                && test.present_count == (room ? 2u : 1u)
                && (!room || (test.presents[0].flags & DXGI_PRESENT_DO_NOT_WAIT) != 0)
                && (test.presents[test.present_count - 1].flags & DXGI_PRESENT_DO_NOT_WAIT) == 0,
            "VFG reconsiders a publication during the B copy only if the original group still has a usable slot");
      expect_pixels(base_pixels, "VFG restores the original B after a last-minute publication");
      return;
    }
    if (phase_misses) {
      Check(window.PrepareBaseCopy(*window.pending_, true) == S_OK && window.pending_->last_read != 0
                && SUCCEEDED(window.worker_->d3d_done->SetEventOnCompletion(window.pending_->last_read, nullptr)),
            "VFG missed phase fixture has a completed B copy");
    }

    // Reuse one matched scan from this chain without reporting future scans.
    const auto since_anchor = (phase_reaches ? 60ms : phase_misses ? 90ms : slow_copy ? 50ms : 2ms);
    LARGE_INTEGER qpc{}, frequency{};
    Check(QueryPerformanceFrequency(&frequency) && QueryPerformanceCounter(&qpc), "VFG fixed pacing QPC");
    const auto anchor = Clock::now() - since_anchor;
    feedback = {.PresentCount = PREVIOUS_PRESENT, .PresentRefreshCount = ANCHOR_REFRESH,
                .SyncRefreshCount = ANCHOR_REFRESH};
    feedback.SyncQPCTime.QuadPart = qpc.QuadPart - (frequency.QuadPart * since_anchor.count()) / 1000;
    window.pacing_sync_ = sync;
    window.refresh_rate_ = {refresh_hz, 1};
    window.refresh_raw_ = ANCHOR_REFRESH;
    window.refresh_ordinal_ = ANCHOR_REFRESH;
    window.refresh_clock_at_ = anchor;
    const double anchor_ms = Milliseconds(anchor);
    window.fixed_clock_.Reset(ANCHOR_REFRESH, anchor_ms, refresh_hz, 1);
    window.fixed_classifier_.Reset(refresh_hz, 1);
    for (int preceding = 2; preceding >= 0; --preceding) {
      window.fixed_classifier_.Observe(ANCHOR_REFRESH - preceding,
                                      anchor_ms - preceding * window.fixed_clock_.PeriodMs(), true);
    }
    window.last_output_ordinal_ = PREVIOUS_PRESENT;
    window.last_output_was_base_ = true;
    window.last_output_submit_begin_ = anchor - 2ms;
    window.last_output_submitted_ = anchor - 2ms;
    window.source_to_output_ = anchor - window.history_->source_clock;
    window.base_copy_gpu_cost_ = (phase_reaches ? 4ms : phase_misses ? 24ms : slow_copy ? 2ms : 10ms);
    if (phase_reaches) {
      // Seed a measured earlier pair so the first fixed opportunity is reachable
      // in the clock before this pair's image is verified on its own fence.
      window.worker_->timing_generation = batch->generation;
      window.worker_->Timings(*batch).playout_service_times[0].Record(28.);
    }

    if (slow_copy) {
      ComPtr<ID3D12Fence> gate;
      Check(SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))),
            "VFG staged B can hold a real copy fence");
      const auto signal = [](ID3D12Fence* fence) { fence->Signal(1); };
      const std::unique_ptr<ID3D12Fence, decltype(signal)> unblock(gate.Get(), signal);
      Check(gpu->queue->Wait(gate.Get(), 1) == S_OK && window.PrepareBaseCopy(*window.pending_, true) == S_OK,
            "VFG stages B while the physical copy waits on the GPU");
      window.timer_latency_ = 55ms;
      std::this_thread::sleep_for(5ms);
      const auto staged_read = window.pending_->last_read;
      bool base_attempted = false;
      const auto deferred = window.Present(sync, FLAGS, &receipt, &base_attempted);
      const bool recorded = window.pending_ && window.pending_->first_base_opportunity.has_value();
      if (deferred != DXGI_ERROR_WAS_STILL_DRAWING || base_attempted || !window.pending_ || recorded
          || test.present_count != 0) {
        std::cerr << "fixed staged B result=" << deferred << " B_attempted=" << base_attempted
                  << " has_pending=" << window.pending_.has_value() << " recorded_slot=" << recorded
                  << " physical_calls=" << test.present_count
                  << " copy_completed=" << window.worker_->CompletedDisplayReads() << " copy_required=" << staged_read
                  << " fixed=" << window.fixed_clock_.IsValid() << '\n';
      }
      Check(deferred == DXGI_ERROR_WAS_STILL_DRAWING && !base_attempted && window.pending_ && !recorded
                && test.present_count == 0,
            "VFG does not book an earlier B opportunity when its staged copy outlasts the measured mean");
      Check(SUCCEEDED(gate->Signal(1))
                && SUCCEEDED(window.worker_->d3d_done->SetEventOnCompletion(window.pending_->last_read, nullptr)),
            "VFG staged B completes after its real copy signal");
    }

    const auto publish = [&] {
      // Submit already completed the image. Set its fence at the chosen time.
      Check(SUCCEEDED(images->image_ready->Signal(1)), "VFG publishes late I1 on the WARP timeline");
      batch->ready_phases.store(1u << 1, std::memory_order_release);
      window.worker_->NotifyOutput();
    };
    if (phase_misses) {
      window.timer_latency_ = 6ms;
      // The playout calculation may already have moved B for an opportunity
      // that ultimately did not produce any physical I.
      window.pending_->used_optional_slot = true;
      publish();
    }
    if (phase_reaches) {
      // Scale 5, 7.4 and 8.333 ms to 60, 88.8 and 100 ms. Allow for
      // timer wake latency while retaining a real copy-to-scan budget.
      window.timer_latency_ = 6ms;
      bool base_attempted = false;
      Check(window.Present(sync, FLAGS, &receipt, &base_attempted) == DXGI_ERROR_WAS_STILL_DRAWING
                && !base_attempted && test.present_count == 0,
            "VFG keeps the first fixed slot open while only B is readable");
      const auto planned_base = (window.pending_ && window.pending_->playout
                                     ? window.pending_->playout->base_at - anchor_ms : -1.);
      const auto publication = anchor + 88800us;
      std::this_thread::sleep_until(publication - 16ms);
      while (Clock::now() < publication) std::this_thread::yield();
      publish();

      HRESULT result = DXGI_ERROR_WAS_STILL_DRAWING;
      while (test.present_count == 0 && result == DXGI_ERROR_WAS_STILL_DRAWING && Clock::now() < anchor + 100ms) {
        result = window.Present(sync, FLAGS, &receipt, &base_attempted);
      }
      if (test.present_count != 1 || base_attempted || window.last_fixed_slot_ != ANCHOR_REFRESH + 1) {
        std::cerr << "fixed fixture elapsed_ms=" << Milliseconds(Clock::now() - anchor)
                  << " physical_calls=" << test.present_count << " result=" << result
                  << " B=" << base_attempted << " slot=" << window.last_fixed_slot_.value_or(-1)
                  << " phase_copy=" << batch->last_display_read.load() << " phase_ready=" << images->image_ready->GetCompletedValue()
                  << " generation_closed=" << batch->output_closed.load() << " fixed=" << window.fixed_clock_.IsValid()
                  << " admitted_B_ms=" << planned_base << '\n';
      }
      Check(result == DXGI_ERROR_WAS_STILL_DRAWING && !base_attempted && test.present_count == 1
                && window.last_fixed_slot_ == ANCHOR_REFRESH + 1 && batch->last_display_read.load() != 0,
            "VFG submits late I1 to physical Present in the first fixed slot before B");
      expect_pixels(Pixels(WIDTH, Pixel{PHASE_BYTE, PHASE_BYTE, PHASE_BYTE, PHASE_BYTE}), "VFG late I1 copy pixels");
      batch->Finish(true);
      window.worker_->NotifyOutput();
    }

    const auto retry_until = Clock::now() + 500ms;
    HRESULT result = DXGI_ERROR_WAS_STILL_DRAWING;
    bool base_attempted = false;
    while (result == DXGI_ERROR_WAS_STILL_DRAWING && Clock::now() < retry_until) {
      result = window.Present(sync, FLAGS, &receipt, &base_attempted);
      if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
        window.WaitForTarget(Clock::now() + 1ms, nullptr);
      }
    }
    WindowStatusDx12 status;
    window.Query(&status);
    const size_t generated = (phase_reaches ? 1 : 0);
    const bool delivered = result == S_OK && base_attempted && window.last_fixed_slot_.has_value()
        && receipt.backend_sequence == 1 && receipt.first_read_fence != nullptr && receipt.first_read_value != 0
        && status.base_callbacks == 1 && status.generated_callbacks == generated && test.present_count == generated + 1;
    if (!delivered) {
      std::cerr << "fixed scenario=" << static_cast<int>(scenario) << " result=" << result << " B_attempted=" << base_attempted
                << " fixed=" << window.fixed_clock_.IsValid() << " selected_slot=" << window.last_fixed_slot_.value_or(-1)
                << " backend_sequence=" << receipt.backend_sequence << " has_read_fence=" << (receipt.first_read_fence != nullptr)
                << " read_value=" << receipt.first_read_value << " B=" << status.base_callbacks
                << " I=" << status.generated_callbacks << " expected_I=" << generated << " calls=" << test.present_count
                << " has_pending=" << window.pending_.has_value()
                << " admitted_B_ms=" << (window.pending_ && window.pending_->playout
                                             ? window.pending_->playout->base_at - anchor_ms : -1.)
                << " staged_copy=" << (window.pending_ ? window.pending_->last_read : 0)
                << " copy_completed=" << window.worker_->CompletedDisplayReads()
                << " timer_ms=" << Milliseconds(window.timer_latency_) << '\n';
    }
    Check(delivered, "VFG stages and accepts one B on the fixed grid via bounded nonblocking retries");
    Check(window.LastClosedMode().multiplier == (generated != 0 ? batch->multiplier : 0),
          "a fixed-mode anchor requires this B's own physical I, not a planned optional slot");
    if (phase_misses) {
      if (window.last_fixed_slot_ != ANCHOR_REFRESH + 1 || test.presents[0].entered >= anchor + 100ms) {
        std::cerr << "fixed missed I chose slot=" << window.last_fixed_slot_.value_or(-1)
                  << " B_entry_ms=" << Milliseconds(test.presents[0].entered - anchor)
                  << " physical_calls=" << test.present_count << " generated=" << status.generated_callbacks
                  << " retired_copy=" << window.worker_->CompletedDisplayReads() << '\n';
      }
      Check(window.last_fixed_slot_ == ANCHOR_REFRESH + 1 && test.presents[0].entered < anchor + 100ms,
            "VFG selects the retired B copy for the slot the published I1 cannot reach");
    }
    expect_pixels(base_pixels, "VFG fixed-grid B copy pixels");
    Check(receipt.first_read_fence->GetCompletedValue() >= receipt.first_read_value, "VFG fixed-grid B copy retired on WARP");

    if (scenario != Scenario::LONG_BASE_COPY) return;
    // Give the WARP copy a deterministic amount of time between physical
    // calls. The exact 104 FPS schedule and I3 admission are covered on CPU.
    constexpr UINT CAPPED_FLAGS = FLAGS | DXGI_PRESENT_ALLOW_TEARING;
    test.settings.output_fps = 5;
    const auto budget_due = window.last_output_submit_begin_ + 200ms;
    const auto calls_before_cap = test.present_count;
    const Window::PreparedModel base_only{.result = WindowResult::WARMING};
    const WindowFrameDx12 next_frame{.source_epoch = 1, .source_sequence = 3, .color_version = 3, .complete_base = base.Get()};
    Check(window.Prepare(next_frame, &receipt, Clock::now(), 0, gpu->fence.Get(), gpu->serial, &base_only) == WindowResult::WARMING,
          "VFG continuous cap prepares a real B on the owner queue");
    Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted) == DXGI_ERROR_WAS_STILL_DRAWING
              && !base_attempted && test.present_count == calls_before_cap && window.pending_ && window.pending_->last_read != 0,
          "VFG continuous cap enqueues B's physical copy before the next physical call is due");
    const auto staged_read = window.pending_->last_read;
    Check(SUCCEEDED(window.worker_->d3d_done->SetEventOnCompletion(staged_read, nullptr)),
          "VFG staged B copy retires while capped");
    test.mock_held_index = calls_before_cap;
    test.mock_held_result = DXGI_ERROR_WAS_STILL_DRAWING;
    std::this_thread::sleep_until(budget_due);
    Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted) == DXGI_ERROR_WAS_STILL_DRAWING
              && base_attempted && test.present_count == calls_before_cap + 1 && !window.next_budget_submission_,
          "VFG physical busy does not consume the capped opportunity");
    Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted) == S_OK
              && base_attempted && test.present_count == calls_before_cap + 2 && receipt.first_read_value == staged_read
              && test.presents[calls_before_cap].entered >= budget_due && window.next_budget_submission_,
          "VFG retries the same staged B without another cap wait and consumes one opportunity on success");

    std::atomic<const Window::QueuedBase*> queued_base = nullptr;
    const std::atomic_bool draining = false, cancelled = true;
    const pacing::playout::SourceBudgetLease source_budget;
    const Window::Backpressure cancellation{gpu->fence.Get(), queued_base, draining, cancelled, {}, source_budget, 0};
    test.settings.multiplier = 3;
    const auto calls_before_cancel = test.present_count;
    const auto previous_budget = window.next_budget_submission_;
    const WindowFrameDx12 cancelled_frame{.source_epoch = 1, .source_sequence = 4, .color_version = 4, .complete_base = base.Get()};
    Check(window.Prepare(cancelled_frame, &receipt, Clock::now(), 0, gpu->fence.Get(), gpu->serial, &base_only) == WindowResult::WARMING,
          "VFG preserves the full B while replacing an interpolation source");
    Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted, &cancellation) == DXGI_ERROR_WAS_STILL_DRAWING
              && !base_attempted && test.present_count == calls_before_cancel && window.pending_
              && window.next_budget_submission_ == previous_budget,
          "VFG retains the real output cap when the current B's interpolation is cancelled during a hot change");
    test.settings.output_fps = 0;
    Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted, &cancellation) == S_OK
              && base_attempted && test.present_count == calls_before_cancel + 1 && !window.next_budget_submission_
              && window.physical_presents_.Earliest(1) == Clock::time_point{},
          "VFG clearing the cap releases the same cancelled group's B without another cap wait");

    const WindowFrameDx12 driver_frame{.source_epoch = 1, .source_sequence = 5, .color_version = 5, .complete_base = base.Get()};
    Check(window.Prepare(driver_frame, &receipt, Clock::now(), 0, gpu->fence.Get(), gpu->serial, &base_only) == WindowResult::WARMING
              && window.PrepareBaseCopy(*window.pending_, false) == S_OK,
          "VFG keeps a staged B for a source paced by the driver");
    window.PublishDriverClock(116);
    const auto driver_clock = window.DriverClock(0, CAPPED_FLAGS);
    pacing::playout::SourceBudgetLease driver_lease;
    driver_lease.Publish(5);
    const Window::Backpressure driver_source{gpu->fence.Get(), queued_base, draining, draining, test.settings, driver_lease, 5,
                                             driver_clock, true};
    const auto calls_before_revoke = test.present_count;
    const auto copied = window.pending_->last_read;
    const auto prior_return = window.last_output_submitted_;
    Check(driver_clock != 0 && driver_source.SourceBudgetMatches(test.settings, frame.source_epoch, frame.source_sequence) && driver_lease.Revoke(5),
          "VFG revokes the same confirmed source grant after choosing the physical output");
    for (const auto phase : {0u, 1u}) {
      bool deferred = false;
      Check(window.PresentPhysical(*window.pending_, 0, CAPPED_FLAGS, phase, *window.pending_->copied_to, copied,
                                   nullptr, {}, &driver_source, true, &deferred) == S_FALSE && deferred
                && test.present_count == calls_before_revoke && window.last_output_submitted_ == prior_return,
            "VFG rechecks the driver source lease inside the physical lock before B or I can consume a grant");
    }
    Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted, &driver_source) == S_OK
              && base_attempted && test.present_count == calls_before_revoke + 1
              && receipt.first_read_value == copied && !window.pending_,
          "VFG reselects and accepts the same staged B once after the source grant was revoked");
    expect_pixels(base_pixels, "VFG retains original B pixels after driver source grant revocation");

    test.settings.prefer_driver_pacing = true;
    const WindowFrameDx12 expired_frame{.source_epoch = 1, .source_sequence = 6, .color_version = 6, .complete_base = base.Get()};
    Check(window.Prepare(expired_frame, &receipt, Clock::now(), 0, gpu->fence.Get(), gpu->serial, &base_only) == WindowResult::WARMING
              && window.PrepareBaseCopy(*window.pending_, false) == S_OK,
          "VFG stages B before an expiring driver window");
    window.pending_->next_phase = 2;
    window.pending_->flip_plan = FlipMeterPlan{.outputs = 2, .batch_ms = 16.f,
        .first_display = Milliseconds(Clock::now()) - 10., .base_due = Milliseconds(Clock::now()) + 20.};
    const auto expired_copy = window.pending_->last_read;
    const auto calls_before_expiry = test.present_count;
    bool expired = false;
    Check(window.PresentPhysical(*window.pending_, 0, CAPPED_FLAGS, 0, *window.pending_->copied_to, expired_copy,
                                 nullptr, {}, nullptr, false, &expired, nullptr, true, .2) == S_FALSE
              && expired && !window.pending_->flip_plan && window.pending_->last_read == expired_copy
              && test.present_count == calls_before_expiry,
          "VFG expired metered B must not use the driver's old call time on the software path");
    Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted) == S_OK
              && base_attempted && test.present_count == calls_before_expiry + 1
              && receipt.first_read_value == expired_copy && !window.pending_,
          "VFG falls back with the same B and copy after the expired driver slot");
    expect_pixels(base_pixels, "VFG fallback preserves the staged B after missing a driver slot");

    const WindowFrameDx12 external_frame{.source_epoch = 1, .source_sequence = 7, .color_version = 7,
                                         .complete_base = base.Get()};
    Check(window.Prepare(external_frame, &receipt, Clock::now(), 0, gpu->fence.Get(), gpu->serial, &base_only) == WindowResult::WARMING
              && window.PrepareBaseCopy(*window.pending_, false) == S_OK,
          "VFG stages the B for a combined external driver grant");
    window.PublishDriverClock(116);
    auto& external = *window.pending_;
    const auto last_read = external.last_read;
    external.next_phase = 2;
    external.flip_plan = FlipMeterPlan{.outputs = 2, .batch_ms = 100.f, .first_display = Milliseconds(Clock::now()),
        .base_due = Milliseconds(Clock::now() + 100ms), .external_clock = window.DriverClock(0, CAPPED_FLAGS),
        .external_tearing = true};
    const auto previous_calls = test.present_count;
    {
      ComPtr<ID3D12Fence> next_fence;
      Check(SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&next_fence))),
            "VFG successor readiness comes from a native snapshot fence");
      const Window::QueuedBase new_base{.value = 1, .epoch = 1, .sequence = 8, .arrival = Clock::now()};
      const std::atomic<const Window::QueuedBase*> successor = &new_base;
      const Window::Backpressure competition{next_fence.Get(), successor, draining, draining, test.settings, driver_lease,
                                              5, external.flip_plan->external_clock, true};
      external.next_phase = 1;
      const auto* known = window.ReadySuccessor(external, &competition);
      Check(known == nullptr && SUCCEEDED(next_fence->Signal(1)), "the successor retires only after planning this I");
      bool reconsider = false;
      Check(window.PresentPhysical(external, 0, CAPPED_FLAGS, 1, *external.copied_to, last_read, nullptr, {},
                                   &competition, false, &reconsider, nullptr, true, .2,
                                   Milliseconds(Clock::now() + 100ms)) == S_FALSE
                && reconsider && external.flip_plan && external.last_read == last_read && test.present_count == previous_calls
                && window.ReadySuccessor(external, &competition) == &new_base,
            "an actual just-ready B causes a same-group rechoice before a metered I spends the grant");
      external.next_phase = 2;
    }
    bool clock_deferred = false;
    Check(window.PresentPhysical(external, 0, CAPPED_FLAGS, 0, *external.copied_to, last_read, nullptr, Clock::now() + 25ms,
                                 nullptr, false, &clock_deferred, nullptr, true, .2) == S_FALSE
              && clock_deferred && external.flip_plan && test.present_count == previous_calls,
          "VFG preparation with an external grant still cannot issue a native call before the granted floor");
    window.PublishDriverClock(0);
    Check(window.PresentPhysical(external, 0, CAPPED_FLAGS, 0, *external.copied_to, last_read, nullptr, {},
                                 nullptr, false, &clock_deferred, nullptr, true, .2) == S_FALSE
              && clock_deferred && !external.flip_plan && external.last_read == last_read && test.present_count == previous_calls,
          "VFG will not present a combined batch against a withdrawn FRL clock");
    Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted) == S_OK && base_attempted && !window.pending_
              && test.present_count == previous_calls + 1 && receipt.first_read_value == last_read,
          "VFG loss of the combined driver clock reselects and submits the same physical B");

    {
      const auto original_refresh = window.refresh_rate_;
      const auto original_foreground = window.display_foreground_;
      const auto original_sync = window.pacing_sync_;
      const auto original_cap = window.current_settings_.output_fps;
      const auto profile = window.worker_->driver_profile_fps.exchange(116);
      window.refresh_rate_ = {120, 1};
      window.display_foreground_ = true;
      window.current_settings_.output_fps = 0;
      Check(window.DriverProbeFps(1, 0) == 116 && !window.DriverClock(1, 0) && !window.DriverClock(1, DXGI_PRESENT_DO_NOT_WAIT),
            "synchronized B and I may observe the profile but cannot spend it before real confirmation");
      window.pacing_sync_ = 0;
      window.PublishDriverClock(116);
      const auto unsynchronized = window.DriverClock(0, DXGI_PRESENT_ALLOW_TEARING);
      Check(static_cast<uint32_t>(unsynchronized) == 116 && !window.DriverClock(1, 0),
            "switching to Sync1 must not borrow the tearing mode's confirmed native clock");
      window.pacing_sync_ = 1;
      window.PublishDriverClock(116);
      const auto synchronized = window.DriverClock(1, 0);
      Check(static_cast<uint32_t>(synchronized) == 116 && synchronized != unsynchronized
                && window.DriverClock(1, DXGI_PRESENT_DO_NOT_WAIT) == synchronized
                && !window.DriverClock(0, DXGI_PRESENT_ALLOW_TEARING),
            "game and generated presents share only their own synchronized external clock");
      window.current_settings_.output_fps = 116;
      Check(window.DriverProbeFps(1, 0) == 0, "an equal Nexus cap cannot start a second output meter");
      window.PublishDriverClock(0);
      window.current_settings_.output_fps = original_cap;
      window.pacing_sync_ = original_sync;
      window.refresh_rate_ = original_refresh;
      window.display_foreground_ = original_foreground;
      window.worker_->driver_profile_fps.store(profile);
    }

    for (const bool metered : {false, true}) {
      const auto sequence = (metered ? 9u : 8u);
      const WindowFrameDx12 frame{.source_epoch = 1, .source_sequence = sequence,
          .color_version = sequence, .complete_base = base.Get()};
      Check(window.Prepare(frame, &receipt, Clock::now(), 0, gpu->fence.Get(), gpu->serial, &base_only) == WindowResult::WARMING,
            "VFG copy timing fixture opens the next B");
      window.ObserveBaseReadiness(&window.pending_->base_readiness, Clock::now());
      Check(!window.pending_->base_readiness.Pending(), "VFG copy timing fixture isolates the display fence from the producer");
      ComPtr<ID3D12Fence> gate;
      Check(SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))),
            "VFG copy timing fixture blocks the same output queue");
      const auto signal = [](ID3D12Fence* fence) { fence->Signal(1); };
      const std::unique_ptr<ID3D12Fence, decltype(signal)> unblock(gate.Get(), signal);
      window.last_output_metered_ = metered;
      window.last_physical_epoch_ = window.pacing_epoch_;
      window.base_copy_gpu_cost_ = {};
      window.base_copy_ready_samples_ = {};
      Check(SUCCEEDED(gpu->queue->Wait(gate.Get(), 1)) && window.PrepareBaseCopy(*window.pending_, true) == S_OK,
            "VFG records B behind an output fence that has not retired");
      auto& prepared = window.pending_->base_readiness;
      const auto enqueued = prepared.display_submitted;
      window.ObserveBaseReadiness(&prepared, enqueued + 6ms);
      Check(prepared.display_pending == enqueued + 6ms && prepared.display_ready == Clock::time_point{},
            "VFG did not see a copy retire while its real fence was held");
      // A software fallback/native receipt can change the current owner
      // before observation, but not the owner this copy was queued behind.
      window.last_output_metered_ = !metered;
      Check(SUCCEEDED(gate->Signal(1))
                && SUCCEEDED(window.worker_->d3d_done->SetEventOnCompletion(prepared.display_copy, nullptr)),
            "VFG waits for the identical WARP copy before comparing training");
      window.ObserveBaseReadiness(&prepared, enqueued + 8ms);
      const auto samples = window.base_copy_ready_samples_.Durations();
      Check(prepared.display_ready == enqueued + 8ms
                && window.base_copy_gpu_cost_ == (metered ? Clock::duration{} : Clock::duration(6ms))
                && (metered ? samples.empty() : (samples.size() == 1 && samples.front() == 7.)),
            "VFG observes real copy readiness without training software on a driver-paced queue");
      Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted) == S_OK && base_attempted && !window.pending_,
            "VFG delivers the same B copy regardless of which display timing can learn");
    }
    enum class SnapshotClock { REPLACED_BEFORE_PREPARE, STABLE, WITHDRAWN_IN_PRESENT };
    for (const auto clock : {SnapshotClock::REPLACED_BEFORE_PREPARE, SnapshotClock::STABLE, SnapshotClock::WITHDRAWN_IN_PRESENT}) {
      constexpr auto natural_tail = 15ms;
      const bool same_clock = clock != SnapshotClock::REPLACED_BEFORE_PREPARE;
      const auto source = window.history_->sequence + 1;
      const auto next_arrival = Clock::now() - 51ms;
      window.history_->arrival = window.history_->source_clock = next_arrival - 34500us;
      window.history_->late_pacing_time = {};
      window.PublishDriverClock(116);
      const auto token = window.DriverClock(0, CAPPED_FLAGS);
      ComPtr<ID3D12Fence> snapshot;
      Check(SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&snapshot))),
            "VFG queued B natural clock owns an actual snapshot fence");
      const Window::Pending previous{.source = *window.history_};
      const Window::QueuedBase queued{.value = 1, .epoch = previous.source.epoch, .sequence = source, .arrival = next_arrival};
      queued_base.store(&queued);
      const Window::Backpressure backlog{snapshot.Get(), queued_base, draining, draining, test.settings, driver_lease, 0, token};
      Check(window.ReadySuccessor(previous, &backlog, token) == nullptr && !window.queued_snapshot_ready_,
            "VFG does not predict an earlier ready time when the queued B fence has not retired");
      Check(SUCCEEDED(gpu->queue->Signal(snapshot.Get(), queued.value))
                && SUCCEEDED(snapshot->SetEventOnCompletion(queued.value, nullptr))
                && window.ReadySuccessor(previous, &backlog, token) == &queued,
            "VFG observes the exact full B snapshot while its predecessor owns the window");
      const auto observed_ready = window.queued_snapshot_ready_->at;
      Check(window.ReadySuccessor(previous, &backlog, token) == &queued
                && window.queued_snapshot_ready_->at == observed_ready,
            "VFG keeps the first completed snapshot observation, not a later poll");
      queued_base.store(nullptr);
      if (!same_clock) {
        window.PublishDriverClock(0);
        window.PublishDriverClock(116);
        Check(window.DriverClock(0, CAPPED_FLAGS) != token, "same external FPS after rearm is a different clock");
      }

      const auto next_batch = std::make_shared<Batch>();
      next_batch->generation = window.model_generation_;
      next_batch->reference_sequence = previous.source.sequence;
      next_batch->multiplier = test.settings.multiplier;
      next_batch->finished = true;
      const auto next_images = std::make_shared<Images>();
      next_images->input_ready = next_images->image_ready = snapshot;
      const Window::PreparedModel model{.batch = next_batch, .images = next_images, .result = WindowResult::READY};
      const WindowFrameDx12 queued_frame{.source_epoch = queued.epoch, .source_sequence = source,
          .color_version = source, .enabled = true, .complete_base = base.Get()};
      Check(window.Prepare(queued_frame, &receipt, next_arrival, 0, snapshot.Get(), queued.value, &model) == WindowResult::READY
                && receipt.generation_scheduled
                && window.pending_->base_readiness.ready_before_owner == (same_clock ? observed_ready : Clock::time_point{}),
            "VFG installs only the matching source and clock's real queued readiness");

      window.worker_->timing_generation = next_batch->generation;
      window.worker_->Timings(*next_batch).playout_service_times[0].Record(17.);
      window.source_to_output_ = 86ms;
      window.source_to_output_sample_ = previous.source.sequence;
      window.source_to_output_from_scan_ = false;
      window.accepted_base_readiness_ = {};
      window.copy_cost_ = window.submit_cost_ = 1ms;
      window.base_copy_gpu_cost_ = 12ms;
      window.post_meter_return_[0] = 2ms;
      window.post_driver_return_[0] = 22ms;
      window.flip_target_.emplace();
      window.last_physical_epoch_ = window.pacing_epoch_;
      window.last_output_submitted_ = Clock::now() + 20ms;
      const auto prior_calls = test.present_count;
      Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted) == DXGI_ERROR_WAS_STILL_DRAWING
                && !base_attempted && test.present_count == prior_calls && window.pending_->playout,
            "VFG stages the same late B without taking an unearned driver grant");
      const auto& group = *window.pending_->playout;
      const auto expected = same_clock ? observed_ready + natural_tail : next_arrival + 86ms;
      if (!group.natural_base_at || std::abs(*group.natural_base_at - Milliseconds(expected)) >= 0.001
          || group.base_at > group.natural_base_at.value_or(0.) + 34.5) {
        std::cerr << "VFG queued anchor same_clock=" << same_clock
                  << " natural=" << group.natural_base_at.value_or(0.) - Milliseconds(next_arrival)
                  << " expected=" << Milliseconds(expected - next_arrival)
                  << " D=" << group.base_at - Milliseconds(next_arrival)
                  << " source=" << group.source.sequence
                  << " cycle=" << window.pending_->playout_source_period << '\n';
      }
      Check(group.natural_base_at && std::abs(*group.natural_base_at - Milliseconds(expected)) < 0.001
                && group.base_at <= *group.natural_base_at + 34.5,
            "VFG freezes the new B from its own measured readiness, never the earlier owner's residence");
      const auto ordinary_sample = TimeAt(window.pending_->first_base_opportunity->time) - window.pending_->source.source_clock;
      if (clock == SnapshotClock::WITHDRAWN_IN_PRESENT) {
        // Seed the same return detector that owns the external clock. This
        // native B succeeds after the profile disappears, without a prior reset.
        const auto period = PhysicalReturnCadence::Period(116);
        auto previous_return = Clock::now() - 80ms;
        for (uint32_t index = 0; index < 4; ++index) {
          const auto next_return = previous_return + period;
          window.physical_return_clock_.Observe(116, previous_return, previous_return + (index % 2 ? 6ms : 1ms),
                                                next_return, index % 2);
          previous_return = next_return;
        }
        Check(window.physical_return_clock_.OutputFps() == 116 && window.DriverProbeFps(0, CAPPED_FLAGS) == 0,
              "VFG will observe the withdrawn profile on the next real physical call");
        window.last_output_metered_ = false;
      }
      window.last_output_submitted_ = Clock::now() - 20ms;
      Check(window.Present(0, CAPPED_FLAGS, &receipt, &base_attempted) == S_OK
                && base_attempted && test.present_count == prior_calls + 1 && !window.pending_,
            "VFG delivers the same native B on the retained external permit");
      if (clock == SnapshotClock::WITHDRAWN_IN_PRESENT) {
        Check(static_cast<uint32_t>(window.DriverClock(0, CAPPED_FLAGS)) == 0
                  && window.source_to_output_ == (86ms * 3 + ordinary_sample) / 4,
              "VFG cannot train a withdrawn clock from the successful B that disproved it");
      } else if (same_clock) {
        Check(window.last_base_used_optional_slot_ && window.source_to_output_ < 86ms,
              "a later display receipt cannot restore old batch residence to the sampled B clock");
      }
      expect_pixels(base_pixels, "VFG queued readiness did not change which B pixels were submitted");
    }
    {
      window.PublishDriverClock(0);
      const auto profile = window.worker_->driver_profile_fps.exchange(0);
      const auto foreground = window.display_foreground_;
      window.display_foreground_ = true;
      const auto source = window.history_->sequence + 1;
      const WindowFrameDx12 frame{.source_epoch = 1, .source_sequence = source,
                                  .color_version = source, .complete_base = base.Get()};
      Check(window.Prepare(frame, &receipt, Clock::now(), 0, gpu->fence.Get(), gpu->serial, &base_only) == WindowResult::WARMING
                && window.PrepareBaseCopy(*window.pending_, false) == S_OK,
            "the uncapped physical owner keeps the real staged B");
      auto& pending = *window.pending_;
      const auto copy = pending.last_read;
      const auto buffer = *pending.copied_to;
      const auto start = Clock::now();
      const auto native_before = test.present_count;
      pending.next_phase = 2;
      pending.flip_plan = FlipMeterPlan{.outputs = 2, .batch_ms = 16.f, .first_display = Milliseconds(start) - 20.,
          .base_due = Milliseconds(start) + 100., .uncapped_tearing = true};
      bool deferred = false;
      Check(window.PresentPhysical(pending, 0, CAPPED_FLAGS, 0, buffer, copy, nullptr, start + 100ms,
                                   nullptr, false, &deferred, nullptr, true, .2, Milliseconds(start) + 100.) == S_FALSE
                && deferred && pending.flip_plan && test.present_count == native_before,
            "staging does not send the B before its same-source call");
      const auto plan = *pending.flip_plan;
      deferred = false;
      Check(window.PresentPhysical(pending, 0, CAPPED_FLAGS, 0, buffer, copy, nullptr, {}, nullptr, false, &deferred,
                                   nullptr, true, .2, Milliseconds(start) - .001) == S_FALSE
                && deferred && !pending.flip_plan && pending.last_read == copy && test.present_count == native_before,
            "an expired meter hands the same prepared B back without a premature native call");
      pending.flip_plan = plan;
      deferred = false;
      Check(window.PresentPhysical(pending, 0, CAPPED_FLAGS, 0, buffer, copy, nullptr, {}, nullptr, false, &deferred,
                                   nullptr, true, .2, Milliseconds(start) + 100.) == S_OK
                && !deferred && test.present_count == native_before + 1 && window.last_output_metered_,
            "after waking, the prepared B remains on the meter despite passing the soft nominal time");
      window.worker_->driver_profile_fps.store(profile);
      window.display_foreground_ = foreground;
      expect_pixels(base_pixels, "the paced native submit uses the same original B pixels");
    }
    window.BeginResize();
    Check(!window.next_budget_submission_ && window.last_output_submit_begin_ == Clock::time_point{},
          "VFG output rebuild discards the prior output's budget and submit anchor");
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
