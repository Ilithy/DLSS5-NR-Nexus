/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

template <typename Check>
__declspec(noinline) void RunLegacyNativeMonitorDeliveryCases(const Check& check,
    const renodx::addons::dlss5::output_framerate::OutputIdentity& output,
    const renodx::addons::dlss5::output_framerate::OutputIdentity& other) {
  namespace addon = renodx::addons::dlss5;
  namespace r = addon::internal;
  namespace rate = addon::output_framerate;
  const addon::stage_plan::Group group{.stage = addon::stage_plan::Stage::PRESENT, .count = 2};
  const auto* key = reinterpret_cast<const void*>(output.swapchain);
  auto& owner = r::present_streams[key];
  owner.output = output;
  const uintptr_t feature = output.swapchain + 0x600;
  auto& stream = r::fg_service::streams[{true, reinterpret_cast<uintptr_t>(&owner)}];
  const auto unbound = rate::CurrentNativeBindingGeneration(output);
  auto old_output = output;
  ++old_output.generation;
  check(unbound == 0 && output.generation != 0 && !rate::CurrentNativeBindingGeneration(old_output),
        "a live unbound worker is distinct from an unavailable physical output");
  const auto config = r::configuration_generation.load();
  const auto epoch = r::history_reset_epoch.load();
  const auto now = r::SteadyNowNs();
  const int color = 1;
  auto recording = std::make_shared<addon::submission::RecordingStatus>();
  recording->list = 0xFCB11;
  recording->generation = 7;
  const r::present_frame_policy::Frame base{
      .kind = r::present_frame_policy::SourceKind::SDK_SCOPE,
      .source = output.swapchain, .generation = output.generation, .sequence = 9, .output_epoch = output.generation,
      .pass_count = group.count, .roles = 1};
  auto& sample = stream.native_worker_monitor_colors[0];
  sample = {.delivery = {.output = output, .configuration = config, .reset_epoch = epoch,
                  .frame = base, .accepted_ns = now, .consumer = r::MonitorConsumer::NATIVE_FG},
            .binding_generation = unbound.value_or(0), .recording = recording, .marker = &color};
  const auto read = [&](const rate::OutputIdentity& selected, int64_t at) {
    const addon::RuntimeLock lock(r::runtime_mutex);
    return r::ReadSelectedMonitorDelivery(selected, group, at);
  };
  const auto done = [&](unsigned count, bool native_forward) {
    const std::lock_guard lock(addon::submission::tracker_mutex);
    recording->completed_healthy = true;
    recording->completed_native_forward = native_forward;
    recording->completed_submission_count = count;
    recording->completed_uses = {&color};
  };
  check(read(output, now).consumer == r::MonitorConsumer::NONE,
        "accepted legacy native routing is not a GPU submission");
  done(1, false);
  check(read(output, now).consumer == r::MonitorConsumer::NONE,
        "a receipt without a healthy native queue forward cannot turn the monitor green");
  done(2, true);
  check(read(output, now).consumer == r::MonitorConsumer::NONE,
        "a replayed legacy native recording does not certify the application frame");
  done(1, true);
  sample.delivery.frame.pass_count = 1;
  check(read(output, now).consumer == r::MonitorConsumer::NONE,
        "a single pass does not masquerade as the configured native double pass");
  sample.delivery.frame.pass_count = group.count;
  const auto completed = read(output, now);
  const auto card = addon::ui::ComputeStatusCard(r::ProjectSelectedCardInputs({}, true, nullptr, completed));
  check(completed.consumer == r::MonitorConsumer::NATIVE_FG && card.tone == addon::ui::CardTone::kGood
        && read(other, now).consumer == r::MonitorConsumer::NONE,
        "an actually submitted worker colour is active on the same output without a viewport binding");
  namespace tracker = addon::submission;
  constexpr uintptr_t next_recording = 0xFCB12;
  {
    const std::lock_guard lock(tracker::tracker_mutex);
    auto& later = tracker::tracked_lists[next_recording].generations[1];
    later.uses.push_back(&color);
    ++tracker::live_uses[&color];
  }
  check(read(output, now).consumer == r::MonitorConsumer::NATIVE_FG,
        "a later recording borrowing the same scratch color does not conceal the exact completed native submission");
  done(2, true);
  check(read(output, now).consumer == r::MonitorConsumer::NONE,
        "actual replay of the exact native recording still rejects the monitor receipt");
  done(1, true);
  {
    const std::lock_guard lock(tracker::tracker_mutex);
    auto& pending = tracker::tracked_lists[recording->list].generations[recording->generation];
    pending.uses.push_back(&color);
    pending.status = recording;
    pending.unreserved_submissions = 1;
  }
  check(read(output, now).consumer == r::MonitorConsumer::NONE,
        "an exact recording with unresolved execution is never credited by another receipt");
  {
    const std::lock_guard lock(tracker::tracker_mutex);
    tracker::tracked_lists.erase(recording->list);
    tracker::tracked_lists.erase(next_recording);
    tracker::live_uses.erase(&color);
  }
  ++owner.native_options_revision;
  check(read(output, now).consumer == r::MonitorConsumer::NONE,
        "the native worker monitor does not reuse output options from an earlier revision");
  sample.output_options_revision = owner.native_options_revision;
  stream.native_options_generation = owner.native_options_revision + 8;
  check(read(output, now).consumer == r::MonitorConsumer::NATIVE_FG,
        "a matched worker receipt uses the output revision even when legacy recording used a global option counter");
  rate::BindNativeFeatureOutput(output, feature);
  const auto binding = rate::CurrentNativeBindingGeneration(output);
  check(binding.has_value() && binding != unbound && read(output, now).consumer == r::MonitorConsumer::NONE,
        "binding a native feature invalidates the previous unbound monitor receipt");
  sample.binding_generation = binding.value_or(0);
  check(read(output, now).consumer == r::MonitorConsumer::NATIVE_FG,
        "new binding keeps the same proven output frame identity");
  stream.native_worker_monitor_colors[1] = sample;
  stream.native_worker_monitor_colors[1].recording = std::make_shared<addon::submission::RecordingStatus>();
  stream.native_worker_monitor_colors[1].delivery.accepted_ns += 1;
  check(read(output, now + 1).accepted_ns == now,
        "pending next native recording does not erase the already proven colour");
  r::configuration_generation.store(config + 1);
  check(read(output, now + 1).consumer == r::MonitorConsumer::NONE, "legacy native colour is scoped to NR settings");
  r::configuration_generation.store(config);
  r::history_reset_epoch.store(epoch + 1);
  check(read(output, now + 1).consumer == r::MonitorConsumer::NONE, "legacy native colour is scoped to the reset epoch");
  r::history_reset_epoch.store(epoch);
  check(read(output, now + r::kNativeFgDisplayContinuityNs + 2).consumer == r::MonitorConsumer::NONE,
        "old native colour cannot keep the monitor active when submissions stop");
  rate::ReleaseNativeFeature(feature);
  check(read(output, now + 1).consumer == r::MonitorConsumer::NONE,
        "a retired native binding invalidates its completed colour even on the same output");
  r::fg_service::streams.erase({true, reinterpret_cast<uintptr_t>(&owner)});
  r::present_streams.erase(key);
}

template <typename Check>
__declspec(noinline) void RunOrdinaryMonitorDeliveryCases(const Check& check,
    const renodx::addons::dlss5::output_framerate::OutputIdentity& output_a,
    const renodx::addons::dlss5::output_framerate::OutputIdentity& output_b) {
  namespace addon = renodx::addons::dlss5;
  namespace r = addon::internal;
  namespace timers = addon::gpu_timers;
  namespace backend = addon::temporal_backend;
  const auto hook = r::hook_point.exchange(r::kHookPresent);
  const auto passes = r::stack_passes.exchange(2);
  const auto stage = r::pass_stage[0].exchange(0);
  const auto second_stage = r::pass_stage[1].exchange(0);
  const auto group = r::RequestedStagePlan().At(addon::stage_plan::Stage::PRESENT);
  const r::PresentNrColorWrite completed{.pass_begin = group.begin, .pass_count = group.count};
  const auto configuration = r::configuration_generation.load();
  const auto* key = reinterpret_cast<const void*>(output_a.swapchain);
  const addon::fg::xefg::OrdinaryPresentAttempt attempt{output_a.swapchain, 71};
  r::present_streams.try_emplace(key);
  r::ordinary_present_attempts[key] = {.attempt = attempt,
      .monitor_configuration = configuration, .output = output_a, .pre_effects_full_color = true};
  r::ordinary_present_event_attempts.push_back(attempt);
  const auto read = [&](const auto& output, int64_t at = 0) {
    const addon::RuntimeLock lock(r::runtime_mutex);
    return r::ReadSelectedMonitorDelivery(output, group, at == 0 ? r::SteadyNowNs() : at);
  };
  {
    const addon::RuntimeLock lock(r::runtime_mutex);
    r::RememberOrdinaryMonitorColor(attempt, output_a, {});
  }
  r::ResolveOrdinaryMonitorColor(attempt, S_OK);
  check(read(output_a).consumer == r::MonitorConsumer::NONE,
        "ordinary Present without written NR does not activate the monitor");
  {
    const addon::RuntimeLock lock(r::runtime_mutex);
    r::RememberOrdinaryMonitorColor(attempt, output_a, {.pass_begin = group.begin, .pass_count = 1});
  }
  r::ResolveOrdinaryMonitorColor(attempt, S_OK);
  check(group.count == 2 && read(output_a).consumer == r::MonitorConsumer::NONE,
        "ordinary Present cannot promote one completed pass to a configured two-pass group");
  {
    const addon::RuntimeLock lock(r::runtime_mutex);
    r::RememberOrdinaryMonitorColor(attempt, output_b, completed);
  }
  r::ResolveOrdinaryMonitorColor(attempt, S_OK);
  check(read(output_a).consumer == r::MonitorConsumer::NONE && read(output_b).consumer == r::MonitorConsumer::NONE,
        "writing a different output cannot activate either monitor");
  {
    const addon::RuntimeLock lock(r::runtime_mutex);
    r::RememberOrdinaryMonitorColor(attempt, output_a, completed);
  }
  r::ResolveOrdinaryMonitorColor(attempt, DXGI_STATUS_OCCLUDED);
  r::ResolveOrdinaryMonitorColor(attempt, DXGI_ERROR_WAS_STILL_DRAWING);
  r::ResolveOrdinaryMonitorColor({output_a.swapchain, attempt.serial + 1}, S_OK);
  check(read(output_a).consumer == r::MonitorConsumer::NONE,
        "an attempted write, non-accept, and another attempt cannot activate the monitor");
  r::ResolveOrdinaryMonitorColor(attempt, S_OK);
  const auto delivered = read(output_a);
  r::ResolveOrdinaryMonitorColor(attempt, S_OK);
  check(delivered.consumer == r::MonitorConsumer::DXGI && read(output_a).accepted_outputs == 1
        && delivered.frame.pass_begin == completed.pass_begin && delivered.frame.pass_count == completed.pass_count
        && delivered.frame.roles == 1 && read(output_b).consumer == r::MonitorConsumer::NONE,
        "the exact accepted ordinary DXGI colour activates only its output, once");
  check(read(output_a, delivered.accepted_ns + timers::internal::kSampleAgeNs + 1).consumer == r::MonitorConsumer::NONE,
        "the last actually accepted ordinary output expires when it stops arriving");
  r::configuration_generation.store(configuration + 1);
  check(read(output_a).consumer == r::MonitorConsumer::NONE, "ordinary evidence cannot cross NR configuration");
  r::configuration_generation.store(configuration);
  constexpr uintptr_t video_frontend = 0xFA801, video_buffer = 0xFA901;
  {
    const addon::RuntimeLock lock(r::runtime_mutex);
    auto& scene = r::present_streams.at(key);
    scene.application_output = output_a;
    scene.ordinary_monitor_delivery = {};
    auto& owner = r::ordinary_present_attempts.at(key);
    ++owner.attempt.serial;
    r::ordinary_present_event_attempts.back() = owner.attempt;
    owner.swapchain = video_frontend;
    owner.backbuffer = video_buffer;
    using Color = r::video::MonitorColor;
    check(!Color::Match(video_frontend + 1, video_buffer, configuration).output
              && !Color::Match(video_frontend, video_buffer + 1, configuration).output
              && !Color::Match(video_frontend, video_buffer, configuration + 1).output,
          "a video pass cannot guess display ownership from the buffer, frontend or settings alone");
    owner.pre_effects_full_color = false;
    check(!Color::Match(video_frontend, video_buffer, configuration).output,
          "a partial application Present cannot supply a complete video receipt");
    owner.pre_effects_full_color = true;
    scene.application_output = output_b;
    check(!Color::Match(video_frontend, video_buffer, configuration).output,
          "a replaced application output cannot inherit a video receipt");
    scene.application_output = output_a;
  }
  const auto video_color = [&](const r::PresentNrColorWrite& written = {}) {
    const addon::RuntimeLock lock(r::runtime_mutex);
    auto color = r::video::MonitorColor::Match(video_frontend, video_buffer, configuration);
    color.Submitted(written);
    return color;
  };
  {
    auto pending = video_color();
    check(pending.output == output_a, "the current video frame selects its application output");
    pending.Presented(S_OK);
    pending = video_color({.pass_begin = group.begin, .pass_count = 1});
    pending.Presented(S_OK);
    for (const auto result : std::array<HRESULT, 2>{DXGI_STATUS_OCCLUDED, E_FAIL}) {
      pending = video_color(completed);
      pending.Presented(result);
      pending.Presented(S_OK);
    }
    pending = video_color(completed);
    ++r::history_reset_epoch;
    pending.Presented(S_OK);
    --r::history_reset_epoch;
    pending = video_color(completed);
    pending.Presented(DXGI_ERROR_WAS_STILL_DRAWING);
    r::present_streams.at(key).application_output = output_b;
    pending.Presented(S_OK);
    r::present_streams.at(key).application_output = output_a;
    check(read(output_a).consumer == r::MonitorConsumer::NONE,
          "video bypass, partial write, non-acceptance, output replacement and reset cannot confirm NR");
    auto written = completed;
    written.motion_source = backend::MotionSourceDx12::NV_ESTIMATED;
    pending = video_color(written);
    pending.Presented(DXGI_ERROR_WAS_STILL_DRAWING);
    check(read(output_a).consumer == r::MonitorConsumer::NONE, "a busy video image is not yet accepted");
    auto prior = r::ordinary_present_attempts.extract(key);
    pending.Presented(S_OK);
    pending.Presented(S_OK);
    r::ordinary_present_attempts.insert(std::move(prior));
    const auto accepted = read(output_a);
    const auto card = r::ProjectSelectedCardInputs({}, true, nullptr, accepted);
    check(accepted.consumer == r::MonitorConsumer::DXGI && accepted.accepted_outputs == 1
              && accepted.motion_source == backend::MotionSourceDx12::NV_ESTIMATED
              && read(output_b).consumer == r::MonitorConsumer::NONE && card.verdict.state == addon::NrState::kEngaged
              && !card.fg_submitted_frames && !card.present_before_fg,
          "a retained video retry outlives its event, counts only once and supplies no generated or displayed frames");
  }
  {
    addon::RuntimeTryLock lock(r::runtime_mutex);
    lock.lock();
    constexpr auto stage_id = addon::stage_plan::Stage::PRESENT;
    constexpr uint32_t stage_index = static_cast<uint32_t>(stage_id);
    auto& telemetry = r::stage_telemetry[stage_index];
    const auto saved_telemetry = telemetry;
    const auto saved_stable_epoch = r::comparison_stable_epochs[stage_index];
    const auto saved_stable_after = r::comparison_stable_after_ns[stage_index];
    auto& timer = timers::internal::current;
    const auto saved_timer = timer;
    auto& segment = timers::internal::segments[0];
    const auto saved_comparison = segment.comparison;
    const auto saved_reset_epoch = segment.ordinary_present_reset_epoch;
    const auto saved_guide_serial = segment.guide_serial;
    const auto saved_segment_sequence = segment.sequence;
    const auto saved_sequence = timers::internal::next_sequence;
    const auto saved_history = r::history_reset_epoch.load();
    const auto saved_settings = timers::comparison_settings;
    const auto saved_source_sequence = r::source_diagnostic_sequence;
    const auto saved_enabled = r::enabled.exchange(true);
    timers::comparison_settings = r::comparison_ui::CaptureSettings;
    telemetry = {};
    timer = {.active = true, .idx = 0};
    segment.comparison = {.stage = stage_index};
    r::comparison_ui::CaptureSettings(&segment.comparison.identity);
    segment.comparison.identity.device_session = timers::device_session;
    const auto plan = r::RequestedStagePlan();
    const r::FeatureState feature{};
    const auto video = r::video::MonitorColor::Match(video_frontend, video_buffer, configuration);
    auto target = r::PresentTarget{.adaptive_output = video.output, .stage_execution_plan = &plan, .video_group = group,
        .domain = addon::present_restore_scope::Domain::FINAL_PRESENT, .diagnostic_source_generation = 17};
    const auto make_proof = [&] {
      r::BindComparisonContext(feature, feature, 0, 3840, 2160, DXGI_FORMAT_R10G10B10A2_UNORM, plan, &target);
      segment.sequence = ++timers::internal::next_sequence;
      const auto now = r::SteadyNowNs();
      timers::Stats sample{.total_us = 16'000, .path = "present", .width = 3840, .height = 2160,
          .valid = true, .state = timers::SampleState::VALID, .sequence = segment.sequence,
          .measured_ns = now, .identity = segment.comparison.identity, .recorded_ns = now,
          .ordinary_present_reset_epoch = segment.ordinary_present_reset_epoch};
      for (uint32_t pass = 0; pass < group.count; ++pass) {
        sample.passes[pass] = {.id = group.begin + pass, .width = 3840, .height = 2160, .state = timers::SampleState::VALID};
      }
      return sample;
    };
    auto completion = make_proof();
    completion.total_us = 0;
    const auto completed_ns = r::SteadyNowNs();
    check(!completion.ordinary_present_reset_epoch
              && r::CurrentSelectedMonitorSample(completion, group, output_a, completed_ns, completion.identity)
              && !r::CurrentSelectedMonitorSample(completion, group, output_b, completed_ns, completion.identity),
          "both video passes can be confirmed without a duration or the ordinary Optional guide exception");
    {
      namespace vsr = addon::sr::video;
      const auto mode = vsr::mode.exchange(static_cast<uint32_t>(vsr::Mode::FIT));
      const auto split_at = vsr::passes_before.exchange(1);
      const auto saved_adaptive = r::nr_adaptive_enabled.exchange(true);
      auto& owner = r::ordinary_present_attempts.at(key);
      ++owner.attempt.serial;
      r::ordinary_present_event_attempts.back() = owner.attempt;
      auto color = r::video::MonitorColor::Match(video_frontend, video_buffer, configuration);
      color.Submitted(completed);
      auto split = std::make_shared<r::PresentStream::VideoCompletion>();
      const int before = 1, after = 2;
      auto recording = std::make_shared<addon::submission::RecordingStatus>();
      recording->list = 0xFCB17;
      recording->generation = 7;
      recording->closed = recording->submitted = true;
      recording->close_reason = addon::submission::CloseReason::kOwnerDiscarded;
      timers::Stats observed;
      auto identity = completion.identity;
      r::comparison_ui::CaptureSettings(&identity);
      *split = {.output = output_a, .reset_epoch = saved_history, .source_generation = identity.source_generation,
          .attempt = color.attempt.serial, .split = 1, .count = 2, .recording = recording, .colors = {&before, &after},
          .pending = {.path = "present", .sequence = completion.sequence, .identity = identity, .recorded_ns = completed_ns}};
      split->pending.passes[0] = {.id = 0, .width = 1920, .height = 1080};
      split->pending.passes[1] = {.id = 1, .width = 3840, .height = 2160};
      const auto read_split = [&] {
        return r::ReadVideoCompletion(group, output_a, r::SteadyNowNs(), identity, &observed);
      };
      color.Presented(DXGI_ERROR_WAS_STILL_DRAWING, split);
      check(!read_split(), "a busy video Present cannot confirm the split recording");
      color.Presented(S_OK, split);
      check(!read_split(), "video acceptance cannot establish GPU completion");
      recording->completed_healthy = true;
      recording->completed_submission_count = 1;
      recording->completed_uses = {&before};
      check(!read_split(), "a missing post-filter write cannot be taken from another recording");
      recording->completed_uses.push_back(&after);
      recording->completed_submission_count = 2;
      check(!read_split(), "a replayed video recording cannot confirm a split stack");
      recording->completed_submission_count = 1;
      check(read_split() && observed.passes[0].width == 1920 && observed.passes[0].height == 1080
                && observed.passes[1].width == 3840 && observed.passes[1].height == 2160
                && observed.width == 0 && observed.total_us == 0 && !observed.passes[0].total_us && !observed.passes[1].total_us,
            "one completed recording proves two distinct NR working sizes without charging the intervening filter");
      const auto saved_snapshot = std::make_unique<r::MonitorSnapshot>(r::monitor_snapshot);
      const auto saved_cadence = std::make_unique<r::MonitorCadence>(r::monitor_cadence);
      r::monitor_cadence.owner = r::monitor_runtime.load();
      r::monitor_cadence.output = output_a;
      r::monitor_cadence.epoch = r::monitor_history_epoch.load();
      r::monitor_snapshot.attempted_ns = 0;
      lock.unlock();
      const auto& rows = r::RefreshMonitorSnapshot(true).monitor.passes;
      check(rows[0].execution_confirmed && rows[0].actual_size == "1920 x 1080"
                && rows[1].execution_confirmed && rows[1].actual_size == "3840 x 2160",
            "adaptive sizing does not replace completed video passes with an incomplete per-stage observation");
      lock.lock();
      r::monitor_cadence = std::move(*saved_cadence);
      r::monitor_snapshot = std::move(*saved_snapshot);
      ++identity.settings_hash;
      check(!read_split(), "changed settings invalidate split execution evidence");
      --identity.settings_hash;
      ++r::history_reset_epoch;
      check(!read_split(), "a history reset invalidates both sides of a video recording");
      r::history_reset_epoch.store(saved_history);
      split.reset();
      check(!read_split(), "a retired video owner cannot leave a completed split sample behind");
      r::nr_adaptive_enabled.store(saved_adaptive);
      vsr::passes_before.store(split_at);
      vsr::mode.store(mode);
    }
    target = {.adaptive_output = output_a, .domain = addon::present_restore_scope::Domain::FINAL_PRESENT,
        .diagnostic_source_generation = 17, .ordinary_optional_guides = true};
    r::NrFeatureSlot reset_slot{};
    reset_slot.model_reset = true;
    reset_slot.model_reset_reasons = r::kResetSourceChange;
    const auto real_guides = make_proof();
    r::ObserveNrEvaluation(stage_id, nullptr, feature, reset_slot, group.begin, NVSDK_NGX_Result_Success, plan, &target);
    check(!r::CurrentGpuSample(real_guides, r::SteadyNowNs()),
          "an accepted guide reset still breaks stable comparative cost evidence");
    target.diagnostic_source_generation = 0;
    r::ObserveLocalHistoryReset(stage_id, 0, r::kResetSourceChange, true);
    r::ObserveNrEvaluation(stage_id, nullptr, feature, reset_slot, group.begin, NVSDK_NGX_Result_Success, plan, &target);
    const auto select = [&](const timers::Stats& sample, const auto& output, int64_t now) {
      return r::CurrentSelectedMonitorSample(sample, group, output, now, sample.identity);
    };
    check(select(real_guides, output_a, r::SteadyNowNs()), "Optional neutral guides retain a real completed ordinary pass group");
    check(!select(real_guides, output_b, r::SteadyNowNs()), "retained execution cannot cross outputs");
    const auto neutral = make_proof();
    auto incomplete = neutral;
    incomplete.passes[1].state = timers::SampleState::NOT_EXECUTED;
    check(!select(incomplete, output_a, r::SteadyNowNs()), "an incomplete group still does not confirm the passes");
    check(!select(neutral, output_a, neutral.recorded_ns + timers::internal::kSampleAgeNs + 1),
          "execution still expires at the normal bound");
    r::ObserveNrEvaluation(stage_id, nullptr, feature, reset_slot, group.begin,
        NVSDK_NGX_Result_FAIL_UnableToInitializeFeature, plan, &target);
    check(!select(neutral, output_a, r::SteadyNowNs()), "a real failure invalidates already completed ordinary execution evidence");
    const auto recovered = make_proof();
    check(select(recovered, output_a, r::SteadyNowNs()), "the next completed group can recover from a failure");
    const auto obsolete = make_proof();
    r::ObserveLocalHistoryReset(stage_id, 0, r::kResetDimensions);
    check(!select(obsolete, output_a, r::SteadyNowNs()), "actual model geometry recreation invalidates prior execution evidence");
    const auto before_reset = make_proof();
    r::history_reset_epoch.store(saved_history + 1);
    check(!select(before_reset, output_a, r::SteadyNowNs()), "a real output history epoch does not inherit previous work");
    r::history_reset_epoch.store(saved_history);
    timers::comparison_settings = saved_settings;
    r::source_diagnostic_sequence = saved_source_sequence;
    r::enabled.store(saved_enabled);
    timers::internal::next_sequence = saved_sequence;
    segment.sequence = saved_segment_sequence;
    segment.guide_serial = saved_guide_serial;
    segment.ordinary_present_reset_epoch = saved_reset_epoch;
    segment.comparison = saved_comparison;
    timer = saved_timer;
    r::comparison_stable_epochs[stage_index] = saved_stable_epoch;
    r::comparison_stable_after_ns[stage_index] = saved_stable_after;
    telemetry = saved_telemetry;
  }

  // Independent FG status is not NR acceptance, not a display count, and
  // must not be borrowed by a second output on the same graphics device.
  auto& independent = r::present_streams[key];
  independent.application_output = output_a;
  independent.temporal_fg_owner = true;
  const auto frontend = reinterpret_cast<uintptr_t>(&independent);
  independent.temporal_registered_frontend = frontend;
  independent.temporal_epoch = 11;
  independent.temporal_source.pair.current.source.sequence = 19;
  backend::WindowReceiptDx12 fg_receipt{.result = backend::WindowResult::READY, .source_epoch = 11, .source_sequence = 19};
  r::PublishIndependentWindowFrame(frontend, 1, fg_receipt, S_OK, {}, 0., -1, 0);
  {
    const addon::RuntimeLock lock(r::runtime_mutex);
    check(r::ReadIndependentDxgiStatus(output_a, r::SteadyNowNs()) == backend::WindowResult::WARMING,
          "accepted base alone cannot report independent FG readiness");
  }
  fg_receipt.first_color_read_submitted = true;
  fg_receipt.generation_scheduled = true;
  independent.prepared_fg_motion = {.epoch = 11, .sequence = 18, .source = backend::MotionSourceDx12::NV_ESTIMATED};
  r::PublishIndependentWindowFrame(frontend, 1, fg_receipt, S_OK, {}, 0., -1, 0);
  check(!independent.temporal_fg_motion.Read(r::SteadyNowNs(), r::configuration_generation.load()),
        "a stale prepared motion source never proves the current FG consumer used it");
  independent.prepared_fg_motion = {.epoch = 11, .sequence = 19, .source = backend::MotionSourceDx12::AMD_ESTIMATED};
  r::PublishIndependentWindowFrame(frontend, 1, fg_receipt, S_OK, {}, 0., -1, 0);
  check(independent.temporal_fg_motion.Read(r::SteadyNowNs(), r::configuration_generation.load())
            == backend::MotionSourceDx12::AMD_ESTIMATED
        && !independent.temporal_fg_motion.Read(r::SteadyNowNs(), r::configuration_generation.load() + 1),
        "same-source, successful FG work carries the actual motion source and is scoped to current configuration");
  {
    const addon::RuntimeLock lock(r::runtime_mutex);
    check(r::ReadIndependentDxgiStatus(output_a, r::SteadyNowNs()) == backend::WindowResult::READY
          && !r::ReadIndependentDxgiStatus(output_b, r::SteadyNowNs()),
          "an independent FG result is reported only on its current owner");
    check(!r::ReadIndependentDxgiStatus(output_a, independent.temporal_fg_status_ns + timers::internal::kSampleAgeNs + 1),
          "an old independent FG result does not imply that it is still running");
  }
  {
    namespace panel = ui::independent_fg_panel;
    const auto saved_ui = independent.temporal_fg_ui;
    independent.temporal_fg_ui.owner = panel::Owner::NEXUS_VFG;
    independent.temporal_fg_ui.installed_engine = panel::Engine::NVIDIA_VFG;
    independent.temporal_vfg_source.buffer_generation = 1;
    backend::VfgStatusDxgi vfg{.generation = 9};
    const backend::VfgOutputLimitDxgi limit{.target_fps = 120, .owner = backend::PacingOwner::NEXUS,
                                          .software_waits = 0, .accepted_fps = 108.f};
    r::PublishIndependentWindowFrame(frontend, 1, fg_receipt, S_OK, {}, 0., -1, 0, nullptr, &vfg, &limit);
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      const auto now = r::SteadyNowNs();
      const auto current = r::ReadIndependentVfgOutputLimit(independent, output_a, now);
      check(current && current->target_fps == 120 && current->owner == backend::PacingOwner::NEXUS
            && current->software_waits == 0 && current->accepted_fps == 108.f
            && independent.temporal_fg_cadence.displayed.Read(now) == 0.
            && std::string_view(panel::RateLabel(panel::RateBasis::PHYSICALLY_ACCEPTED)) == "Physically accepted FPS",
            "the VFG cap owner, zero waits and physical acceptance are separate from display feedback");
      check(!r::ReadIndependentVfgOutputLimit(independent, output_b, now)
            && !r::ReadIndependentVfgOutputLimit(independent, output_a,
                now + addon::output_framerate::PresenterCadence::STALE_NS + 1),
            "another output and an expired receipt cannot report the VFG limit");
      ++independent.temporal_registered_frontend;
      check(!r::ReadIndependentVfgOutputLimit(independent, output_a, now), "replacement frontend hides the old limit receipt");
      independent.temporal_registered_frontend = frontend;
      independent.temporal_vfg_source.buffer_generation = 2;
      check(!r::ReadIndependentVfgOutputLimit(independent, output_a, now), "resize hides the old limit receipt");
      independent.temporal_vfg_source.buffer_generation = 1;
      independent.temporal_fg_ui.owner = panel::Owner::EXTERNAL_XEFG;
      check(!r::ReadIndependentVfgOutputLimit(independent, output_a, now), "external handoff hides the Nexus limit receipt");
      independent.temporal_fg_ui.owner = panel::Owner::NEXUS_VFG;
    }
    ++vfg.generation;
    r::PublishIndependentWindowFrame(frontend, 1, fg_receipt, S_OK, {}, 0., -1, 0, nullptr, &vfg);
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      check(!r::ReadIndependentVfgOutputLimit(independent, output_a, r::SteadyNowNs()),
            "a new VFG generation without a limit sample must not inherit the old sample");
      independent.temporal_fg_ui = saved_ui;
      independent.temporal_vfg_status.reset();
      independent.temporal_vfg_source = {};
    }
    independent.temporal_fg_ui.owner = panel::Owner::NEXUS_FSR;
    independent.temporal_fg_ui.installed_engine = panel::Engine::AMD_FSR;
    const backend::OutputLimitStatusDxgi fsr_limit{1, {.target_fps = 104, .owner = backend::PacingOwner::NEXUS,
                                                       .software_waits = 3}};
    r::PublishIndependentWindowFrame(frontend, 1, fg_receipt, S_OK, {}, 0., -1, 0, nullptr, nullptr, nullptr, &fsr_limit);
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      const auto now = r::SteadyNowNs();
      check(r::ReadIndependentOutputLimit(independent, output_a, now) == fsr_limit.limit
                && !r::ReadIndependentOutputLimit(independent, output_b, now), "FSR limit feedback belongs to its own output");
      independent.temporal_fg_ui.owner = panel::Owner::GAME;
      check(!r::ReadIndependentOutputLimit(independent, output_a, now), "game-owned FG releases the FSR limit observation");
      independent.temporal_fg_ui = saved_ui;
      independent.temporal_fsr_output_limit.reset();
    }
  }
  const auto first_display_ns = r::SteadyNowNs();
  constexpr int64_t retained_display_age_ns = 700'000'000;
  constexpr int64_t display_age_limit_ns = addon::output_framerate::PresenterCadence::STALE_NS;
  r::PublishIndependentWindowFrame(frontend, 1, fg_receipt, S_OK, {}, 88., 0, first_display_ns);
  r::PublishIndependentWindowFrame(frontend, 1, fg_receipt, S_OK, {}, 88., retained_display_age_ns,
                                   first_display_ns + retained_display_age_ns);
  const auto& displayed = independent.temporal_fg_cadence.displayed;
  check(displayed.Read(first_display_ns + retained_display_age_ns) == 88.
        && displayed.Read(first_display_ns + display_age_limit_ns + 1) == 0.,
        "re-publishing a retained native display sample does not extend its expiration");
  r::PublishIndependentWindowFrame(frontend, 2, fg_receipt, S_OK, {}, 0., -1, 0);
  check(independent.temporal_fg_cadence.application_generation == 2
        && displayed.Read(first_display_ns + retained_display_age_ns) == 0.,
        "new frontend buffer generation cannot publish the prior display rate");
  {
    const addon::RuntimeLock lock(r::runtime_mutex);
    r::present_streams.erase(key);
    r::InvalidateOrdinaryPresentAttemptsLocked(output_a.swapchain);
  }
  r::hook_point.store(hook);
  r::stack_passes.store(passes);
  r::pass_stage[0].store(stage);
  r::pass_stage[1].store(second_stage);

  namespace rate = addon::output_framerate;
  namespace frame = addon::ui::frame_metrics;
  // Two fixed frame histories per cadence share the menu fixture's stack
  // with the entire production snapshot builder when testing an F11 refresh.
  const auto cadence_storage = std::make_unique<r::MonitorCadence>();
  auto& cadence = *cadence_storage;
  const rate::Snapshot estimate{.available = true, .source = rate::Source::XEFG_STATUS, .fps = 89.};
  cadence.FormatRate({.available = true, .source = rate::Source::PRESENT, .fps = 45.}, {});
  check(cadence.text == "45" && std::string_view(cadence.fps_label) == "Game FPS",
        "application-only cadence is titled Game FPS and is not multiplied");
  cadence.FormatRate(estimate, {.source = frame::Source::PRESENT, .interval_ms = 1000.f / 45.f, .valid = true});
  check(cadence.text == "45" && r::MonitorSdkOutputEstimate(estimate) == 89.,
        "an unscoped SDK estimate does not replace actual game cadence");
  cadence.FormatRate({.available = true, .source = rate::Source::PRESENT, .fps = 45.}, {}, 92.);
  check(cadence.text == "92" && std::string_view(cadence.fps_label) == "Displayed output FPS"
        && std::string_view(cadence.fps_tip) == "Displayed output FPS",
        "a current display measurement is labelled as displayed output");
  const rate::Snapshot game_base{.available = true, .source = rate::Source::PRESENT, .fps = 45.};
  cadence.FormatRate(game_base, {}, 90., true);
  check(cadence.text == "90" && std::string_view(cadence.fps_label) == "Submitted FPS"
        && std::string_view(cadence.fps_tip) == "Physically accepted FPS",
        "the independent headline identifies accepted submissions even when base FPS is available");
  cadence.FormatRate(game_base, {}, 0., true);
  check(cadence.text == "0", "a readable independently owned output can report zero");
  cadence.FormatRate(game_base, {}, {}, true);
  check(cadence.text.empty(), "an unmeasurable independently owned output never substitutes game base FPS");
  cadence.FormatRate(game_base, {});
  check(cadence.text == "45", "after leaving independent ownership the original FPS source resumes");
  constexpr int64_t t = 10'000'000'000;
  const rate::OutputIdentity first{.swapchain = 10, .device = 20, .generation = 1};
  cadence.FormatHeadlineRate(game_base, {}, 90., true, first, 1, t);
  cadence.FormatHeadlineRate(game_base, {}, 95., true, first, 1, t + 249'999'999);
  check(cadence.text == "90", "independent F11 holds only the headline for 250 ms");
  cadence.FormatHeadlineRate(game_base, {}, 95., true, first, 1, t + 250'000'000);
  check(cadence.text == "95", "independent F11 picks the latest measurement at 250 ms");
  cadence.FormatHeadlineRate(game_base, {}, {}, true, first, 1, t + 251'000'000);
  check(cadence.text.empty(), "measurement loss clears the held headline immediately");
  cadence.FormatHeadlineRate(game_base, {}, 0., true, first, 1, t + 252'000'000);
  check(cadence.text == "0", "a valid zero is immediately available after a gap");
  cadence.FormatHeadlineRate(game_base, {}, 72., true, first, 2, t + 253'000'000);
  check(cadence.text == "72", "independent owner generation refreshes immediately");
  cadence.FormatHeadlineRate(game_base, {}, 84., true,
      {.swapchain = 30, .device = 20, .generation = 2}, 1, t + 254'000'000);
  check(cadence.text == "84", "a different output cannot reuse the previous number");
  cadence.FormatHeadlineRate(game_base, {}, {}, false, {}, 0, t + 255'000'000);
  check(cadence.text == "45", "giving up independent ownership restores the unchanged base path");
  rate::AcceptedOutputRate short_window;
  for (int64_t sample = 0; sample <= 5; ++sample) {
    const auto elapsed = sample * 40'000'000;
    const auto presents = (elapsed + 7'000'000) * 116 / 1'000'000'000;
    short_window.Observe(100 + presents, t + elapsed);
  }
  cadence.FormatRate(game_base, {}, short_window.Read(t + 200'000'000), true);
  check(cadence.text == "120" && std::string_view(cadence.fps_label) == "Submitted FPS",
        "a 200 ms counter window can include 24 evenly spaced submissions at 116 Hz");
  using PacingOwner = backend::PacingOwner;
  cadence.SamplePacingOwner(10, 1, 0, PacingOwner::NVIDIA_DRIVER, t);
  cadence.SamplePacingOwner(10, 1, 0, PacingOwner::INTEL_SDK, t + 249'999'999);
  check(cadence.pacing.owner == PacingOwner::NVIDIA_DRIVER, "F11 keeps pacing attribution stable for 250 ms");
  cadence.SamplePacingOwner(10, 1, 0, PacingOwner::INTEL_SDK, t + 250'000'000);
  check(cadence.pacing.owner == PacingOwner::INTEL_SDK, "F11 reads the latest successful fallback at its refresh");
  cadence.SamplePacingOwner(10, 1, 1, PacingOwner::UNCONFIRMED, t + 251'000'000);
  check(cadence.pacing.owner == PacingOwner::UNCONFIRMED, "hot switch clears the previous pacing owner immediately");
  cadence.SamplePacingOwner(10, 1, 2, PacingOwner::NEXUS, t + 252'000'000);
  check(cadence.pacing.owner == PacingOwner::NEXUS, "a reset followed by a submission between two HUD reads is visible");
  cadence.SamplePacingOwner(10, 2, 2, PacingOwner::UNCONFIRMED, t + 253'000'000);
  check(cadence.pacing.owner == PacingOwner::UNCONFIRMED, "a rebuilt buffer generation has its own pacing owner");
  cadence.SamplePacingOwner(30, 1, 0, PacingOwner::NVIDIA_DRIVER, t + 254'000'000);
  check(cadence.pacing.frontend == 30 && cadence.pacing.owner == PacingOwner::NVIDIA_DRIVER,
        "F11 uses the newly selected frontend's report");
  cadence.SamplePacingOwner(30, 1, 0, PacingOwner::UNCONFIRMED, t + 268'000'000);
  cadence.SamplePacingOwner(30, 1, 0, PacingOwner::UNCONFIRMED, t + 284'000'000);
  check(cadence.pacing.owner == PacingOwner::UNCONFIRMED, "F11 still clears ownership during a same-generation base-only run");
  cadence.SamplePacingOwner(30, 1, 0, PacingOwner::NVIDIA_DRIVER, t + 304'000'000);
  check(cadence.pacing.owner == PacingOwner::NVIDIA_DRIVER,
        "the first valid NVIDIA receipt restores F11 immediately after a same-generation base-only handoff");
  cadence.SamplePacingOwner(30, 1, 0, PacingOwner::NEXUS, t + 308'000'000);
  check(cadence.pacing.owner == PacingOwner::NVIDIA_DRIVER, "confirmed-to-confirmed attribution remains debounced");
  namespace worker = backend::standalone_xefg_output;
  worker::PacingAttribution attribution;
  const auto managed_output = std::make_shared<worker::PhysicalOutput>(true);
  worker::Timing legacy_receiver(nullptr, managed_output, true, 1, nullptr, false);
  worker::Timing passthrough(nullptr, std::make_shared<worker::PhysicalOutput>(false));
  worker::Timing staged_receiver(nullptr, managed_output, true, 3);
  worker::Timing host_base(nullptr, managed_output, false);
  const auto pair = legacy_receiver.ConfirmedBatch(11, 2, 0, true);
  check(pair.nexus_legacy_pair && !passthrough.ConfirmedBatch(11, 2, 0, true).nexus_legacy_pair
        && !staged_receiver.ConfirmedBatch(11, 2, 0, true).nexus_legacy_pair
        && !host_base.ConfirmedBatch(11, 2, 0, true).nexus_legacy_pair,
        "the managed legacy writer with its timer off is distinct from SDK passthrough, a short staged group and host B");
  const auto owner = attribution.Observe(pair.batch, 11, pair.nexus_legacy_pair, false, S_OK);
  check(owner == PacingOwner::NEXUS
        && !attribution.Observe(pair.batch, 12, pair.nexus_legacy_pair, false, S_OK),
        "the first accepted I in an independently managed 2x pair proves Nexus even when both releases are immediate");
  if (owner) {
    legacy_receiver.RecordPacingOwner(pair.pacing_epoch, *owner);
  }
  check(legacy_receiver.ReadPacingOwner() == PacingOwner::NEXUS, "an accepted pair publishes to the receiver");
  legacy_receiver.BeginOutputChange();
  if (owner) {
    legacy_receiver.RecordPacingOwner(pair.pacing_epoch, *owner);
  }
  legacy_receiver.EndOutputChange();
  check(legacy_receiver.ReadPacingOwner() == PacingOwner::UNCONFIRMED,
        "an invalidated output's late worker publication cannot restore the old owner");
  const auto forwarded_pair = passthrough.ConfirmedBatch(13, 2, 0, true);
  check(attribution.Observe(forwarded_pair.batch, 13, forwarded_pair.nexus_legacy_pair, false, S_OK)
            == PacingOwner::UNCONFIRMED
        && !attribution.Observe(forwarded_pair.batch, 14, forwarded_pair.nexus_legacy_pair, false, S_OK),
        "an accepted SDK passthrough pair supplies no evidence of Nexus pacing");
  const auto next_pair = legacy_receiver.ConfirmedBatch(15, 2, 0, true);
  check(!attribution.Observe(next_pair.batch, 15, next_pair.nexus_legacy_pair, false, DXGI_ERROR_WAS_STILL_DRAWING)
        && !attribution.Observe(next_pair.batch, 16, next_pair.nexus_legacy_pair, true, S_OK)
        && !attribution.Observe({.first = 17, .outputs = 1}, 17, false, true, S_OK),
        "a rejected I, a base-only range or an isolated B cannot publish Nexus");
  const worker::ConfirmedOutputPacing::Batch paced_group{.first = 18, .outputs = 4};
  check(attribution.Observe(paced_group, 18, false, true, S_OK) == PacingOwner::NEXUS
        && !attribution.Observe(paced_group, 19, false, false, S_OK)
        && attribution.Observe({.first = 22, .outputs = 4}, 22, false, false, S_OK) == PacingOwner::UNCONFIRMED,
        "actual I pacing proves its group and the next passthrough cannot borrow it");
  cadence.FormatRate(estimate, {.source = frame::Source::IMGUI, .interval_ms = 8.f, .valid = true});
  check(cadence.text.empty() && std::string_view(cadence.fps_label) == "Game FPS",
        "SDK and UI cadence cannot stand in for unavailable base FPS");
  check(r::MonitorSdkOutputEstimate({.source = rate::Source::XEFG_STATUS, .fps = 89.}) == 0.
            && r::MonitorSdkOutputEstimate({.available = true, .source = rate::Source::NATIVE_FIXED, .fps = 90.}) == 0.,
        "stale SDK rates and configured multipliers cannot be reported as estimates");

  constexpr int64_t start = 1'000'000'000, tick = 100'000'000;
  const frame::Sample base_rate{.source = frame::Source::PRESENT, .interval_ms = 40.f, .valid = true};
  const auto external = rate::RegisterXeFGOutput(0xFCB01, output_a.device, 0xFCB02, output_a.swapchain);
  rate::ObserveXeFGOutputLink(external, output_a.swapchain, output_a.swapchain);
  rate::ObserveXeFGMetadata(external, 6, 2);
  uint64_t serial = 0;
  int64_t current = start;
  const auto accepted = [&](uint32_t count, bool off = false) {
    for (size_t i = 0; i != 61; ++i) {
      rate::ObserveXeFG(external, ++serial, current += 40'000'000, true, true, count, true, off);
    }
  };
  const auto read_foreign = [&](const auto& output) {
    return rate::Read(rate::ResolveRegisteredPresentOutput(output), current);
  };
  accepted(4);
  const auto foreign = read_foreign(output_a);
  cadence.FormatHeadlineRate(foreign, base_rate, {}, false, {}, 0, current);
  check(foreign.output == external && foreign.requested_multiplier == 2 && cadence.text == "100"
            && std::string_view(cadence.fps_tip) == rate::SourceText(rate::Source::XEFG_STATUS),
        "selected foreign XeFG headline counts four SDK-reported frames at 25 Hz, not the requested 2x");
  cadence.FormatHeadlineRate(read_foreign(output_b), base_rate, {}, false, {}, 0, current);
  check(cadence.text == "25", "another output does not borrow foreign XeFG submissions");
  rate::ObserveXeFG(external, ++serial, current += 40'000'000, true, false, 0, true, false);
  cadence.FormatHeadlineRate(read_foreign(output_a), base_rate, {}, false, {}, 0, current);
  check(cadence.text == "25", "a failed SDK status withdraws the foreign headline measurement");
  accepted(0);
  cadence.FormatHeadlineRate(read_foreign(output_a), base_rate, {}, false, {}, 0, current);
  check(cadence.text == "0", "an accepted foreign SDK window can genuinely produce zero frames");
  accepted(4, true);
  cadence.FormatHeadlineRate(read_foreign(output_a), base_rate, {}, false, {}, 0, current);
  check(cadence.text == "25", "FG disabled does not label base cadence as active foreign XeFG");
  rate::ReleaseXeFGOutput(external);

  rate::PresenterCadence physical;
  for (int64_t i = 0; i <= 3; ++i) {
    physical.submitted.Observe(100 + 2 * i, start + i * tick, false);
  }
  auto rates = r::ReadIndependentMonitorRates(physical, start + 3 * tick);
  check(rates.submitted == 20. && rates.displayed == 0. && rates.sdk_estimate == 0.,
        "a physical submission count is not a display-time measurement");
  for (int64_t i = 0; i <= 3; ++i) {
    // Independently timed display events, not the CPU submission sampling clock.
    physical.displayed.Observe(100 + i, start + 7'000'000 + i * tick, true);
  }
  rates = r::ReadIndependentMonitorRates(physical, start + 3 * tick + 7'000'000);
  check(rates.displayed == 10. && rates.submitted == 20.,
        "independent event time can provide a display rate without replacing submission telemetry");
  physical.displayed.Observe(105, start + 4 * tick, true);
  check(r::ReadIndependentMonitorRates(physical, start + 4 * tick).displayed == 0.
            && r::ReadIndependentMonitorRates(physical, start + 3 * tick + rate::PresenterCadence::STALE_NS + 1).submitted == 0.,
        "a missing display identity or stale samples withdraw only their own current rate");
}

// Include after dlssnr.hpp and the real ImGui internal header in ui_menu_tests.
// Call between frames, with no concurrent production workers or pending input.
// Frame accepts const ui::MonitorInputs& and renders it through the existing
// monitor_fixture branch, restoring the caller's fixture selectors afterward.
// The existing fixture must own ./ReShade.ini and ./profile-fixture-local.
template <typename Check, typename Frame>
void RunMonitorSessionCases(const Check& check, const Frame& frame) {
  namespace addon = renodx::addons::dlss5;
  namespace r = addon::internal;
  namespace ui = addon::ui;
  namespace timers = addon::gpu_timers;
  const auto* original_context = ImGui::GetCurrentContext();
  if (original_context == nullptr || original_context->WithinFrameScope
      || addon::runtime_lock::State::HeldByThisThread()) {
    check(false, "monitor session cases require an initialized idle ImGui context and no runtime lock");
    return;
  }
  {
    using Delivery = r::EditReuseDelivery;
    using Block = r::EditReuseBlock;
    const auto stage = addon::stage_plan::Stage::RENDER;
    const auto now = r::SteadyNowNs();
    std::array<r::EditReuseMonitorFrame, 2> observations{};
    auto reused = r::EditReuseMonitorFrame{
        .delivery = Delivery::REUSED, .stage = stage, .configuration = r::configuration_generation.load(),
        .reset_epoch = r::history_reset_epoch.load(), .source_generation = 7, .sequence = 41,
        .delivery_epoch = 3, .recorded_ns = now};
    observations[0] = reused;
    check(r::ReadDeliveredEditReuse(observations, 7, 41, stage, now).delivery == Delivery::NONE,
          "recording a skipped evaluate alone leaves x2 waiting for delivery");
    reused.handed_off = true;
    r::StoreEditReuseMonitorFrame(&observations, reused);
    check(r::ReadDeliveredEditReuse(observations, 7, 41, stage, now).delivery == Delivery::REUSED,
          "a delivered frame with a skipped evaluate shows x2 active");
    auto next = reused;
    next.sequence = 42;
    next.delivery = Delivery::REFRESH;
    r::StoreEditReuseMonitorFrame(&observations, next);
    check(r::ReadDeliveredEditReuse(observations, 7, 42, stage, now).delivery == Delivery::REUSED,
          "an adjacent refresh keeps current evidence of the delivered reuse");
    ++next.delivery_epoch;
    r::StoreEditReuseMonitorFrame(&observations, next);
    check(r::ReadDeliveredEditReuse(observations, 7, 42, stage, now).delivery == Delivery::NONE,
          "a new delivery epoch cannot borrow old x2 evidence");
    next.delivery = Delivery::PER_FRAME;
    next.reason = Block::MASK;
    r::StoreEditReuseMonitorFrame(&observations, next);
    const auto fallback = r::ReadDeliveredEditReuse(observations, 7, 42, stage, now);
    check(fallback.delivery == Delivery::PER_FRAME && fallback.reason == Block::MASK,
          "an actual per-frame fallback replaces x2 and retains its reason");
    next.delivery = Delivery::ORIGINAL;
    next.reason = Block::SELECT_ORIGINAL;
    r::StoreEditReuseMonitorFrame(&observations, next);
    check(r::ReadDeliveredEditReuse(observations, 7, 42, stage, now).delivery == Delivery::ORIGINAL,
          "a delivered original frame is distinct from per-frame NR");
    check(r::ReadDeliveredEditReuse(observations, 8, 42, stage, now).delivery == Delivery::NONE,
          "a different source generation cannot inherit an x2 outcome");
  }
  {
    using Delivery = r::EditReuseDelivery;
    using Rejection = addon::PresentEditReuseRejection;
    constexpr auto stage = addon::stage_plan::Stage::PRESENT;
    const uint64_t configuration = r::configuration_generation.load();
    const uint64_t reset_epoch = r::history_reset_epoch.load();
    const auto now = r::SteadyNowNs();
    const int device_a = 0, device_b = 0, swapchain_a = 0, swapchain_b = 0;
    const int buffer_a0 = 0, buffer_a1 = 0, buffer_b0 = 0, buffer_b1 = 0;
    const std::vector<const void*> buffers_a{&buffer_a0, &buffer_a1}, buffers_b{&buffer_b0, &buffer_b1};
    const addon::RuntimeLock lock(r::runtime_mutex);
    auto& stream_a = r::present_streams[&swapchain_a];
    auto& stream_b = r::present_streams[&swapchain_b];
    stream_a.mixed_device = stream_b.mixed_device = &device_a;
    stream_a.mixed_buffers = buffers_a;
    stream_b.mixed_buffers = buffers_b;
    stream_a.base_frame_epoch = 11;
    stream_b.base_frame_epoch = 12;
    const auto read = [&](const void* device, const std::vector<const void*>& buffers) {
      return r::ReadMonitorPresentEditReuse(device, buffers, now, [&](const r::EditReuseMonitorFrame& frame) {
        return frame.stage == stage && frame.device == device
            && std::ranges::find(buffers, frame.surface) != buffers.end();
      });
    };
    const auto* handle_a = stream_a.Handle();
    const auto* handle_b = stream_b.Handle();
    for (const auto* stream : {&stream_a, &stream_b}) {
      const auto* handle = stream->Handle();
      auto& created = r::create_contracts[handle];
      auto& source = r::features[handle];
      created.source_type_confirmed = source.source_type_confirmed = true;
      created.source_generation = source.source_generation = 7;
      source.sr_sequence = 41;
      r::StoreEditReuseMonitorFrame(&source.edit_reuse_monitor, {
          .delivery = Delivery::REUSED, .stage = stage, .configuration = configuration, .reset_epoch = reset_epoch,
          .source_generation = 7, .sequence = 41, .delivery_epoch = stream->base_frame_epoch, .recorded_ns = now - 3,
          .device = &device_a, .surface = stream->mixed_buffers[0], .handed_off = true});
    }
    check(read(&device_a, buffers_a).delivery == Delivery::REUSED
              && read(&device_a, buffers_b).delivery == Delivery::REUSED,
          "two swapchains sharing a device read their own delivered x2 evidence");

    auto& observed = stream_a.edit_reuse_monitor;
    observed.Reject(&device_a, &buffer_a1, 11, 21, Rejection::HDR10_SOURCE_UNCONFIRMED,
        now - 2, configuration, reset_epoch);
    const auto rejected = read(&device_a, buffers_a);
    check(rejected.rejection == Rejection::HDR10_SOURCE_UNCONFIRMED && rejected.delivery == Delivery::NONE
              && r::features.at(handle_a).sr_sequence == 41,
          "an unclaimed Present rejection replaces active x2 without changing successful SR or claiming delivery");
    check(read(&device_b, buffers_a).rejection == Rejection::NONE
              && read(&device_a, {&buffer_a0, &buffer_b1}).rejection == Rejection::NONE
              && read(&device_a, buffers_b).delivery == Delivery::REUSED
              && read(&device_a, buffers_b).rejection == Rejection::NONE,
          "the rejection cannot follow another device, buffer inventory or swapchain");
    observed.Deliver(12, 22);
    observed.Deliver(11, 20);
    check(read(&device_a, buffers_a).rejection == Rejection::HDR10_SOURCE_UNCONFIRMED,
          "an older attempt or different generation cannot replace the current rejection");

    auto& source = r::features.at(handle_a);
    auto refresh = source.edit_reuse_monitor[0];
    refresh.sequence = ++source.sr_sequence;
    refresh.recorded_ns = now - 1;
    refresh.surface = &buffer_a0;
    refresh.delivery = Delivery::REFRESH;
    r::StoreEditReuseMonitorFrame(&source.edit_reuse_monitor, refresh);
    observed.Deliver(11, 22);
    const auto refreshed = read(&device_a, buffers_a);
    check(refreshed.rejection == Rejection::NONE && refreshed.delivery == Delivery::NONE,
          "next real delivery clears the rejection without reviving pre-rejection x2 on a refresh");
    refresh.sequence = ++source.sr_sequence;
    refresh.recorded_ns = now;
    refresh.delivery = Delivery::REUSED;
    r::StoreEditReuseMonitorFrame(&source.edit_reuse_monitor, refresh);
    check(read(&device_a, buffers_a).delivery == Delivery::REUSED,
          "newly delivered reuse can become active after the rejection");
    observed.Reject(&device_a, &buffer_a0, 11, 23, Rejection::SOURCE_UNCONFIRMED,
        now, configuration, reset_epoch);
    check(read(&device_a, buffers_a).rejection == Rejection::SOURCE_UNCONFIRMED,
          "a later unclaimed attempt can report a new rejection reason");
    ++stream_a.base_frame_epoch;
    const auto rebuilt = read(&device_a, buffers_a);
    check(rebuilt.rejection == Rejection::NONE && rebuilt.delivery == Delivery::NONE,
          "a rebuilt swapchain cannot read the previous generation's rejection or delivery");
    observed.Reset();
    r::features.erase(handle_a);
    r::features.erase(handle_b);
    r::create_contracts.erase(handle_a);
    r::create_contracts.erase(handle_b);
    r::present_streams.erase(&swapchain_a);
    r::present_streams.erase(&swapchain_b);
  }
  const auto fixture_directory = std::filesystem::current_path();
  const auto appdata_capacity = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
  if (appdata_capacity == 0) {
    check(false, "monitor session cases require the existing isolated menu fixture environment");
    return;
  }
  std::wstring appdata(appdata_capacity, L'\0');
  const auto appdata_length = GetEnvironmentVariableW(L"LOCALAPPDATA", appdata.data(),
                                                      appdata_capacity);
  if (appdata_length == 0 || appdata_length >= appdata_capacity
      || std::filesystem::path(appdata.data()).lexically_normal()
          != (fixture_directory / "profile-fixture-local").lexically_normal()) {
    check(false, "monitor session cases require the existing isolated menu fixture environment");
    return;
  }
  const auto ini_path = fixture_directory / "ReShade.ini";
  const auto read_ini = [&]() -> std::optional<std::string> {
    if (!std::filesystem::exists(ini_path)) return std::nullopt;
    std::ifstream input(ini_path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read the menu fixture INI.");
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
  };
  const auto original_ini = read_ini();
  std::vector<std::function<void()>> restore_values;
  const auto preserve = [&](auto& value) {
    restore_values.emplace_back([&value, saved = value]() mutable { value = std::move(saved); });
  };
  const auto preserve_atomic = [&](auto& value) {
    restore_values.emplace_back([&value, saved = value.load()] { value.store(saved); });
  };
  const auto restore = [&] {
    {
      std::scoped_lock lock(r::runtime_mutex, r::overlay_listener_mutex,
                            r::monitor_key_mutex, r::card_observation.mutex);
      for (auto it = restore_values.rbegin(); it != restore_values.rend(); ++it) (*it)();
    }
    // Normally no write occurs: these callbacks and the diagnostic frame must
    // leave the fixture INI untouched. Restore even if a throwing check unwinds.
    if (read_ini() != original_ini) {
      WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.string().c_str());
      if (original_ini) {
        std::ofstream output(ini_path, std::ios::binary | std::ios::trunc);
        output.write(original_ini->data(), static_cast<std::streamsize>(original_ini->size()));
        output.close();
        if (!output) throw std::runtime_error("Cannot restore the menu fixture INI.");
      } else {
        std::filesystem::remove(ini_path);
      }
      WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.string().c_str());
    }
  };
  const auto runtime_a_fixture = std::make_unique<OutputRuntimeFixture>(false);
  const auto runtime_b_fixture = std::make_unique<OutputRuntimeFixture>(false);
  struct Restore {
    const decltype(restore)* callback;
    ~Restore() noexcept(false) { (*callback)(); }
  } restore_scope{&restore};

  preserve_atomic(r::monitor_hotkey);
  preserve_atomic(r::host_overlay_hotkey);
  preserve_atomic(r::toggle_hotkey);
  preserve_atomic(r::screenshot_hotkey);
  preserve_atomic(r::official_cycle_key);
  preserve_atomic(r::custom_cycle_key);
  preserve_atomic(r::official_cycle_enabled);
  preserve_atomic(r::custom_cycle_enabled);
  preserve_atomic(r::monitor_mode_key);
  preserve_atomic(r::monitor_mode_cycle_request);
  preserve_atomic(r::monitor_settings_epoch);
  preserve_atomic(r::hotkey_capture_target);
  preserve_atomic(r::hud_overlay_open);
  preserve_atomic(r::monitor_requested);
  preserve_atomic(r::monitor_visible_preference);
  preserve_atomic(r::monitor_visibility_dirty);
  preserve_atomic(r::monitor_visibility_initialized);
  preserve_atomic(r::monitor_keep_visible);
  preserve_atomic(r::monitor_observation_epoch);
  preserve_atomic(r::monitor_history_epoch);
  preserve_atomic(r::monitor_runtime);
  preserve_atomic(r::enabled);
  preserve_atomic(r::hook_point);
  preserve_atomic(r::stack_passes);
  preserve_atomic(r::stage_source_rr);
  preserve_atomic(r::configuration_generation);
  preserve_atomic(r::gpu_timers_enabled);
  preserve_atomic(r::cost_meter_enabled);
  preserve_atomic(r::preset);
  preserve_atomic(r::nr_resolution_scale);
  preserve_atomic(r::hud_enabled);
  preserve_atomic(r::profile_feedback_until_ns);
  preserve(r::profile_feedback.message);
  preserve(r::profile_feedback.operation);
  preserve_atomic(r::nr_cost_gpu_ms);
  preserve_atomic(r::nr_cost_present_ms);
  preserve_atomic(r::nr_cost_frame_ms);
  preserve_atomic(r::ngx_ever_hooked);
  preserve_atomic(r::cmd_hooks_ever_installed);
  preserve_atomic(r::ui_welcomed);
  preserve(r::monitor_key_edge);
  preserve(r::monitor_mode_key_edge);
  preserve(r::live_effect_runtimes);
  preserve(r::effect_runtime_generations);
  preserve(r::effect_runtime_generation_serial);
  preserve(r::monitor_status_output);
  preserve(r::monitor_snapshot);
  restore_values.emplace_back([saved = std::make_shared<r::MonitorCadence>(r::monitor_cadence)] {
    r::monitor_cadence = std::move(*saved);
  });
  preserve(ImGui::GetIO().Framerate);
  preserve(r::ui_monitor_seen_epoch);
  preserve(r::ui_monitor_drawn_frame);
  preserve(r::ui_monitor_hidden_requests);
  preserve(r::ui_monitor_was_interactive);
  preserve(r::ui_monitor_save_batches);
  preserve(r::ui_runtime_monitor_state);
  preserve(r::ui_monitor_geometry_dirty);
  preserve(r::ui_monitor_saved_pin);
  preserve(r::ui_fg_route);
  for (auto& signature : r::model_adjustment_notice_signatures) preserve_atomic(signature);
  preserve(r::profile_ui::writable);
  preserve(r::flush_profile_storage);
  preserve(r::card_observation.window);
  preserve(r::card_observation.completions);
  preserve(r::card_observation.configuration);
  preserve(r::card_observation.declines);
  preserve(r::card_observation.declines_sampled_ns);
  preserve(r::card_observation.last_decline_ns);
  preserve(r::card_observation.last_decline);
  preserve(timers::comparison_settings);
  preserve(r::stage_telemetry);
  for (auto& stats : timers::stage_stats) preserve(stats);
  for (auto& proof : timers::execution_stats) preserve(proof);
  for (auto& proof : timers::completed_stats) preserve(proof);
  preserve(ImGui::GetStyle());
  const auto original_theme = ui::CurrentThemeId();
  const int original_language = ui::CurrentLanguage();
  restore_values.emplace_back([=] {
    ui::SetTheme(original_theme);
    ui::SelectLanguage(original_language);
  });
  // Home-close must never flush profile storage or touch user profile files.
  r::flush_profile_storage = nullptr;
  // This case exercises the monitor session in isolation. Profile loading and
  // first-run/template migration belong to the profile tests and may persist
  // ProfileGameId while a monitor frame is being rendered.
  r::profile_ui::writable = false;
  ui::SelectLanguage(0);
  r::ui_welcomed = true;

  const auto reset_key = [&](std::uint32_t binding = VK_F11) {
    r::monitor_hotkey = binding;
    r::host_overlay_hotkey = VK_INSERT;
    r::toggle_hotkey = VK_F6;
    r::screenshot_hotkey = VK_F5;
    r::official_cycle_key = VK_F9;
    r::custom_cycle_key = VK_F10;
    r::monitor_requested = false;
    r::monitor_visible_preference = false;
    r::monitor_visibility_dirty = false;
    r::hud_overlay_open = false;
    std::scoped_lock lock(r::monitor_key_mutex);
    r::monitor_key_edge = {};
  };
  reset_key();
  const auto toggle_epoch = r::monitor_observation_epoch.load();
  r::ToggleMonitor();
  check(r::monitor_requested.load() && r::monitor_observation_epoch.load() == toggle_epoch + 1,
        "ToggleMonitor opens once and invalidates the observation epoch");
  check(r::monitor_visible_preference.load() && r::monitor_visibility_dirty.load(),
        "an explicit opening queues the visible preference without an exit-time write");
  r::ToggleMonitor();
  check(!r::monitor_requested.load() && r::monitor_observation_epoch.load() == toggle_epoch + 2,
        "ToggleMonitor closes once and invalidates the observation epoch");
  check(!r::monitor_visible_preference.load() && r::monitor_visibility_dirty.load(),
        "an explicit closing queues the hidden preference");
  {
    const auto toggle_many = [] {
      for (int index = 0; index < 50; ++index) r::ToggleMonitor();
    };
    std::thread first(toggle_many), second(toggle_many);
    first.join();
    second.join();
    check(!r::monitor_requested.load() && !r::monitor_visible_preference.load(),
          "concurrent user toggles cannot persist an out-of-order display intent");
  }
  reset_key();
  r::PollMonitorKey(true, true, false);
  check(!r::monitor_requested.load(), "initially held default F11 is consumed");
  r::PollMonitorKey(false, true, false);
  r::PollMonitorKey(true, true, false);
  check(r::monitor_requested.load(), "a fresh default F11 press opens the monitor");
  const auto pressed_epoch = r::monitor_observation_epoch.load();
  for (int tick = 0; tick < 5; ++tick) r::PollMonitorKey(true, true, false);
  check(r::monitor_requested.load() && r::monitor_observation_epoch.load() == pressed_epoch,
        "holding F11 produces exactly one toggle and one epoch change");
  r::monitor_hotkey = 'M';
  r::PollMonitorKey(true, true, false);
  check(r::monitor_requested.load(), "rebinding to a held custom key does not toggle");
  r::PollMonitorKey(false, true, false);
  r::PollMonitorKey(true, true, false);
  check(!r::monitor_requested.load(), "a released and pressed custom monitor key works");
  for (std::uint32_t binding : {VK_F6, VK_F5, VK_F9, VK_F10, VK_HOME, VK_INSERT}) {
    for (bool cycles_enabled : {false, true}) {
      reset_key(binding);
      r::official_cycle_enabled = cycles_enabled;
      r::custom_cycle_enabled = cycles_enabled;
      const auto epoch = r::monitor_observation_epoch.load();
      r::PollMonitorKey(false, true, false);
      r::PollMonitorKey(true, true, false);
      check(!r::monitor_requested.load() && r::monitor_observation_epoch.load() == epoch,
            "duplicate action bindings, Home and the custom host-overlay key never toggle the monitor");
    }
  }
  reset_key();
  r::PollMonitorKey(false, true, false);
  r::PollMonitorKey(true, true, false);
  const auto focus_epoch = r::monitor_observation_epoch.load();
  r::PollMonitorKey(true, false, false);
  r::PollMonitorKey(true, true, false);
  check(r::monitor_requested.load() && r::monitor_observation_epoch.load() == focus_epoch,
        "a key held across focus loss and regain never repeats");
  r::PollMonitorKey(false, false, false);
  r::PollMonitorKey(true, true, false);
  check(r::monitor_requested.load() && r::monitor_observation_epoch.load() == focus_epoch,
        "a fake release while unfocused cannot rearm a physically held monitor key");
  r::PollMonitorKey(false, true, false);
  r::PollMonitorKey(true, true, false);
  check(!r::monitor_requested.load(), "a later focused release rearms the next real press");

  reset_key();
  r::PollMonitorKey(false, true, false);
  r::PollMonitorKey(true, true, false);
  r::OnReshadeOpenOverlay(nullptr, true, reshade::api::input_source::keyboard);
  const auto home_epoch = r::monitor_observation_epoch.load();
  r::PollMonitorKey(false, true, true);
  r::PollMonitorKey(true, true, true);
  check(r::hud_overlay_open.load() && r::monitor_requested.load()
            && r::monitor_observation_epoch.load() == home_epoch,
        "Home reader switch consumes a fake release/repress without a second toggle");
  r::PollMonitorKey(false, true, true);
  r::PollMonitorKey(true, true, true);
  check(!r::monitor_requested.load(), "a real overlay-reader press toggles after release");
  r::monitor_keep_visible = true;
  r::OnReshadeOpenOverlay(nullptr, false, reshade::api::input_source::keyboard);
  const auto close_epoch = r::monitor_observation_epoch.load();
  r::PollMonitorKey(false, true, false);
  r::PollMonitorKey(true, true, false);
  check(!r::monitor_requested.load() && r::monitor_observation_epoch.load() == close_epoch,
        "returning to the gameplay reader cannot double-trigger the held key");
  for (bool keep : {true, false}) {
    r::monitor_keep_visible = keep;
    r::monitor_requested = true;
    r::OnReshadeOpenOverlay(nullptr, true, reshade::api::input_source::keyboard);
    r::hotkey_capture_target = 5;
    const auto epoch = r::monitor_observation_epoch.load();
    const auto history_epoch = r::monitor_history_epoch.load();
    check(!r::OnReshadeOpenOverlay(nullptr, false, reshade::api::input_source::keyboard)
              && !r::hud_overlay_open.load() && r::monitor_requested.load() == keep
              && r::monitor_observation_epoch.load() == epoch + 1 && r::flush_profile_storage == nullptr
              && r::hotkey_capture_target.load() == 0,
          "closing Home honors keep-visible, cancels monitor rebinding and never flushes profiles");
    check(r::monitor_history_epoch.load() == history_epoch + (keep ? 0u : 1u),
          "Home editing preserves HUD history unless closing the menu actually closes the monitor");
  }
  {
    r::monitor_mode_key = VK_F8;
    r::monitor_mode_key_edge = {};
    r::monitor_mode_cycle_request = 0;
    r::PollMonitorModeKey(false, true, false);
    r::PollMonitorModeKey(true, true, false);
    check(r::monitor_mode_cycle_request.exchange(0) == 1, "fresh F8 queues one mode cycle");
    r::PollMonitorModeKey(true, true, false);
    check(r::monitor_mode_cycle_request.load() == 0, "held F8 never repeats a mode cycle");
    r::PollMonitorModeKey(false, true, true);
    r::PollMonitorModeKey(true, true, true);
    check(r::monitor_mode_cycle_request.load() == 0, "Home input context transition cannot reuse held F8");
    r::PollMonitorModeKey(false, true, true);
    r::PollMonitorModeKey(true, true, true);
    check(r::monitor_mode_cycle_request.exchange(0) == 1, "fresh F8 in the Home context queues one mode cycle");
    r::PollMonitorModeKey(false, false, true);
    r::PollMonitorModeKey(true, true, true);
    check(r::monitor_mode_cycle_request.load() == 0, "focus or text input exclusion requires release before rearming F8");
    for (uint32_t binding : {0u, uint32_t{VK_F11}, uint32_t{VK_F6}, uint32_t{VK_HOME}}) {
      r::monitor_mode_key = binding;
      r::monitor_mode_key_edge = {};
      for (int tick = 0; tick < 3; ++tick) {
        r::PollMonitorModeKey(false, true, false);
        r::PollMonitorModeKey(true, true, false);
      }
      check(r::monitor_mode_cycle_request.load() == 0, "unbound or conflicting F8 action cannot cycle modes");
    }
    r::monitor_mode_key = VK_F8;
    const bool visible = r::monitor_requested.load();
    for (unsigned mode = 0; mode < 4; ++mode) {
      const auto before = ui::MonitorModeIndex(r::ui_runtime_monitor_state);
      r::CycleMonitorMode();
      check(ui::MonitorModeIndex(r::ui_runtime_monitor_state) == (before + 1u) % 4u
                && r::monitor_requested.load() == visible, "production mode cycle preserves F11 visibility");
      bool detailed = !r::ui_runtime_monitor_state.detailed;
      bool trends = !r::ui_runtime_monitor_state.trends;
      bool auto_fit = !r::ui_runtime_monitor_state.auto_fit;
      reshade::get_config_value(nullptr, r::kConfigSection, "UiMonitorDetailed", detailed);
      reshade::get_config_value(nullptr, r::kConfigSection, "UiMonitorTrends", trends);
      reshade::get_config_value(nullptr, r::kConfigSection, "UiMonitorAutoFit", auto_fit);
      check(detailed == r::ui_runtime_monitor_state.detailed && trends == r::ui_runtime_monitor_state.trends
                && auto_fit == r::ui_runtime_monitor_state.auto_fit, "each F8 mode persists existing detailed, trends and fit preferences");
    }
  }
  // The mode action intentionally persists. Keep this isolated input test
  // separate from the read-only monitor sampling assertions below.
  if (read_ini() != original_ini) {
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.string().c_str());
    if (original_ini) {
      std::ofstream output(ini_path, std::ios::binary | std::ios::trunc);
      output << *original_ini;
    } else {
      std::filesystem::remove(ini_path);
    }
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, ini_path.string().c_str());
  }

  // The holder has a bounded escape so a regression to blocking acquisition
  // fails an assertion instead of hanging the entire production UI suite.
  const auto refresh_while_locked = [&](bool force_refresh = true) {
    std::promise<void> acquired, release;
    auto acquired_future = acquired.get_future();
    auto release_future = release.get_future();
    std::atomic_bool holder_released{false};
    const auto refreshes = r::monitor_snapshot.refreshes;
    const auto deferred = r::monitor_snapshot.deferred;
    if (force_refresh) r::monitor_snapshot.attempted_ns = 0;
    std::jthread holder([&] {
      std::unique_lock lock(r::runtime_mutex);
      acquired.set_value();
      release_future.wait_for(std::chrono::seconds(2));
      holder_released = true;
    });
    acquired_future.wait();
    const auto snapshot = r::RefreshMonitorSnapshot(true);
    const bool returned_while_locked = !holder_released.load();
    release.set_value();
    holder.join();
    check(returned_while_locked && snapshot.deferred == deferred + 1 && snapshot.refreshes == refreshes,
          "RefreshMonitorSnapshot defers under another thread's lock without blocking or sampling");
    return snapshot;
  };
  const auto seed_old_display = [&] {
    auto& cached = r::monitor_snapshot;
    cached.key = r::MonitorSnapshotKey();
    cached.sampled_ns = r::SteadyNowNs();
    cached.valid_until_ns = INT64_MAX;
    cached.complete = true;
    cached.card.nr_gpu_ms = 99.f;
    cached.monitor.pass_count = 1;
    cached.monitor.passes[0].gpu_state = ui::MonitorGpuState::CURRENT;
    cached.monitor.passes[0].gpu_cost = "OLD_GPU_CACHE";
  };
  const auto no_old_gpu = [](const r::MonitorSnapshot& snapshot) {
    bool current = false;
    for (const auto& pass : snapshot.monitor.passes) {
      current |= pass.gpu_state == ui::MonitorGpuState::CURRENT || !pass.gpu_cost.empty();
    }
    return !current && snapshot.card.nr_gpu_ms == 0.f && !snapshot.complete;
  };

  // The real callback queries the first runtime's back buffers while electing the owner.
  auto* runtime_a = runtime_a_fixture.get();
  auto* runtime_b = runtime_b_fixture.get();
  r::live_effect_runtimes.clear();
  r::effect_runtime_generations.clear();
  r::monitor_runtime = nullptr;
  const auto initial_epoch = r::monitor_observation_epoch.load();
  r::OnInitEffectRuntime(runtime_a);
  check(r::monitor_runtime.load() == runtime_a && r::live_effect_runtimes.size() == 1
            && r::monitor_observation_epoch.load() == initial_epoch + 1,
        "first runtime becomes monitor owner and advances the epoch");
  check(!r::monitor_status_output.owner && !r::monitor_status_output.ambiguous,
        "an owner with no back buffers does not select a different output");
  r::OnInitEffectRuntime(runtime_b);
  check(r::monitor_runtime.load() == runtime_a && r::live_effect_runtimes.size() == 2
            && r::monitor_observation_epoch.load() == initial_epoch + 2,
        "a second runtime preserves the current owner and invalidates observations");
  const auto second_epoch = r::monitor_observation_epoch.load();
  r::OnDestroyEffectRuntime(runtime_b);
  check(r::monitor_runtime.load() == runtime_a && r::live_effect_runtimes.size() == 1
            && r::monitor_observation_epoch.load() == second_epoch,
        "destroying a non-owner preserves owner and observation epoch");
  r::OnInitEffectRuntime(runtime_b);
  seed_old_display();
  const auto owner_epoch = r::monitor_observation_epoch.load();
  r::OnDestroyEffectRuntime(runtime_a);
  check(r::monitor_runtime.load() == runtime_b && r::monitor_observation_epoch.load() == owner_epoch + 1
            && r::monitor_key_edge.binding == 0,
        "destroying the owner switches to the survivor and resets its key latch");
  check(no_old_gpu(refresh_while_locked()), "owner handoff cannot display the previous runtime's cached GPU result");
  seed_old_display();
  const auto last_epoch = r::monitor_observation_epoch.load();
  r::OnDestroyEffectRuntime(runtime_b);
  check(r::monitor_runtime.load() == nullptr && r::live_effect_runtimes.empty()
            && r::monitor_observation_epoch.load() == last_epoch + 1,
        "destroying the last runtime removes the owner and advances the epoch");
  r::OnInitEffectRuntime(runtime_a);
  check(r::monitor_runtime.load() == runtime_a && r::monitor_observation_epoch.load() == last_epoch + 2,
        "recreating a runtime establishes a fresh owner epoch");
  check(no_old_gpu(refresh_while_locked()), "runtime recreation cannot reuse old cached GPU evidence");

  // Source selection and warming use deterministic timestamps in RunFrameMetricsCases.
  r::monitor_cadence = std::move(*std::make_unique<r::MonitorCadence>());
  ImGui::GetIO().Framerate = 144.f;
  r::UpdateMonitorCadence(nullptr);
  check(r::monitor_cadence.text.empty(), "offscreen null-runtime fixtures cannot invent a real FPS source");
  const auto visible_intent = r::monitor_visible_preference.load();
  const auto runtime_count = r::live_effect_runtimes.size();
  r::OnInitEffectRuntime(runtime_a);
  check(r::live_effect_runtimes.size() == runtime_count && r::monitor_visible_preference.load() == visible_intent,
        "repeated runtime initialization keeps a single owner and cannot overwrite player intent");

  // No graphics API: two registered outputs on the same fake device. The
  // native-return adapter before the monitor projection is tested below.
  constexpr std::array<uintptr_t, 1> buffer_a{0xFC901};
  constexpr std::array<uintptr_t, 1> buffer_b{0xFC902};
  addon::output_framerate::RegisterPresentOutput(0xFC801, 0xFC100, 0xFC801, buffer_a);
  addon::output_framerate::RegisterPresentOutput(0xFC802, 0xFC100, 0xFC802, buffer_b);
  const auto output_a = addon::output_framerate::MatchPresentOutput(0xFC801, buffer_a[0]);
  const auto output_b = addon::output_framerate::MatchPresentOutput(0xFC802, buffer_b[0]);
  restore_values.emplace_back([] {
    addon::output_framerate::DestroyPresentOutput(0xFC801);
    addon::output_framerate::DestroyPresentOutput(0xFC802);
  });
  check(output_a && output_b && output_a != output_b, "same-device windows have distinct output identities");
  {
    auto& timer = timers::internal::current;
    auto& segment = timers::internal::segments[0];
    preserve(timer);
    preserve(segment.comparison);
    preserve(segment.guide_serial);
    timer = {};
    timer.active = true;
    segment.comparison = {.stage = static_cast<uint32_t>(addon::stage_plan::Stage::PRESENT)};
    const r::AdaptiveFrameScope fixed_resolution(nullptr);
    const r::FeatureState feature{};
    const r::PresentTarget target{.adaptive_output = output_b};
    r::BindComparisonContext(feature, feature, 0, 16, 16, DXGI_FORMAT_R10G10B10A2_UNORM, {}, &target);
    check(segment.comparison.identity.display_output_generation == output_b.generation,
          "Present timing follows its proven output without an adaptive session");
    const r::PresentTarget unbound{};
    r::BindComparisonContext(feature, feature, 0, 16, 16, DXGI_FORMAT_R10G10B10A2_UNORM, {}, &unbound);
    check(segment.comparison.identity.display_output_generation == 0,
          "a new unbound timing recording does not inherit the selected output");
    timer.active = false;
  }
  {
    const auto now = r::SteadyNowNs();
    const auto configuration = r::configuration_generation.load();
    const auto reset = r::history_reset_epoch.load();
    const r::present_frame_policy::Frame frame_a{.source = 31, .generation = 1, .sequence = 1};
    const r::present_frame_policy::Frame frame_b{.source = 32, .generation = 1, .sequence = 1};
    r::MonitorDelivery receipt{.output = output_a, .configuration = configuration, .reset_epoch = reset,
        .frame = frame_a, .accepted_ns = now, .consumer = r::MonitorConsumer::DXGI};
    ui::CardInputs session;
    session.verdict.state = addon::NrState::kEngaged;
    session.active_features = 16;  // Other outputs must not leak.
    session.output_width = 9999;
    timers::Stats b_execution;
    b_execution.width = 1920;
    b_execution.height = 1080;
    b_execution.passes[0].width = 1280;
    b_execution.passes[0].height = 720;
    addon::output_framerate::Snapshot rate{.available = true, .observed_multiplier = 3., .output = output_b};
    const auto render = [&](const addon::output_framerate::OutputIdentity& selected, uint64_t config,
        const r::present_frame_policy::Frame& identity, const timers::Stats* execution) {
      const auto matched = (r::CurrentMonitorDelivery(receipt, selected, config, reset, identity, now)
          ? receipt : r::MonitorDelivery{});
      return ui::ComputeStatusCard(r::ProjectSelectedCardInputs(session, true, execution, matched, rate));
    };
    check(render(output_a, configuration, frame_a, nullptr).id == ui::CardId::kActive,
          "A confirmed DXGI colour is active");
    const auto gpu_only = render(output_b, configuration, frame_b, &b_execution);
    check(gpu_only.id != ui::CardId::kActive && gpu_only.input_width == 1280 && gpu_only.output_width == 1920,
          "B GPU metadata is visible without borrowing A delivery or global dimensions");
    receipt.output = output_b;
    receipt.frame = frame_b;
    check(render(output_b, configuration, frame_b, &b_execution).id == ui::CardId::kActive,
          "matching B DXGI colour is active");
    const auto reconfigured = render(output_b, configuration + 1, frame_b, nullptr);
    check(reconfigured.id != ui::CardId::kActive && reconfigured.output_width == 0,
          "B reconfigure withdraws old delivery and GPU sizes");
    r::AcceptMonitorDelivery(&receipt, {.output = output_b, .configuration = configuration,
        .reset_epoch = reset, .frame = frame_b, .consumer = r::MonitorConsumer::NATIVE_FG}, now);
    const auto native = render(output_b, configuration, frame_b, &b_execution);
    check(native.id == ui::CardId::kActive && native.present_before_fg && native.fg_submitted_frames == 1
              && native.frame_gen_multiplier == 3 && std::string_view(native.title) == "NR submitted before FG",
          "matching native return retains the real before-FG title and selected output multiplier");
    r::AcceptMonitorDelivery(&receipt, {.output = output_b, .configuration = configuration,
        .reset_epoch = reset, .frame = frame_b, .consumer = r::MonitorConsumer::XE_FG}, now);
    const auto xefg = render(output_b, configuration, frame_b, &b_execution);
    check(xefg.id == ui::CardId::kActive && xefg.present_before_fg && xefg.fg_submitted_frames == 1
              && xefg.frame_gen_multiplier == 3 && std::string_view(xefg.title) == "NR submitted before FG",
          "matching XeFG return retains the real title and multiplier without borrowing native counts");
    rate.output = output_a;
    check(render(output_b, configuration, frame_b, &b_execution).frame_gen_multiplier == 0,
          "wrong-output FG rate cannot appear on the card");
    ui::MonitorInputs fg_ui{.card = xefg, .now_ns = now};
    fg_ui.summary.fg = "3x";
    frame(fg_ui);
    check(!r::CurrentMonitorDelivery(receipt, output_b, configuration, reset, frame_a, now)
              && !r::CurrentMonitorDelivery(receipt, output_b, configuration, reset, frame_b,
                  now + timers::internal::kSampleAgeNs + 1),
          "consumer cannot cross source or age");
  }
  RunOrdinaryMonitorDeliveryCases(check, output_a, output_b);
  RunLegacyNativeMonitorDeliveryCases(check, output_a, output_b);
  r::monitor_cadence.owner = r::monitor_runtime.load();
  r::monitor_cadence.output = output_b;
  r::monitor_cadence.epoch = r::monitor_history_epoch.load();

  {
    namespace backend = addon::temporal_backend;
    const auto saved_cadence = std::make_unique<r::MonitorCadence>(r::monitor_cadence);
    const auto saved_snapshot = std::make_unique<r::MonitorSnapshot>(r::monitor_snapshot);
    const auto saved_fg = r::independent_fg_enabled.exchange(1);
    const auto saved_guides = r::temporal_guide_estimation_enabled.exchange(true);
    const auto key = reinterpret_cast<const void*>(output_a.swapchain);
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      const auto [entry, inserted] = r::present_streams.try_emplace(key);
      check(inserted, "pacing fixture owns the independent output");
      auto& stream = entry->second;
      stream.application_output = output_a;
      stream.temporal_fg_owner = true;
      stream.temporal_registered_frontend = output_a.swapchain;
      stream.temporal_fg_ui.owner = ui::independent_fg_panel::Owner::NEXUS_XEFG;
      stream.temporal_xefg_ui.emplace().pacing_owner = backend::PacingOwner::NVIDIA_DRIVER;
    }
    r::monitor_cadence.output = output_a;
    const auto active_owner = r::RefreshMonitorSnapshot(true).monitor.fg_pacing_owner;
    r::monitor_cadence.output = output_b;
    const auto other_owner = r::RefreshMonitorSnapshot(true).monitor.fg_pacing_owner;
    r::monitor_cadence.output = output_a;
    const auto restored_owner = r::RefreshMonitorSnapshot(true).monitor.fg_pacing_owner;
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      r::present_streams.at(key).temporal_fg_ui.owner = ui::independent_fg_panel::Owner::EXTERNAL_XEFG;
    }
    const auto external_owner = r::RefreshMonitorSnapshot(true).monitor.fg_pacing_owner;
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      r::present_streams.at(key).temporal_fg_ui.owner = ui::independent_fg_panel::Owner::NEXUS_XEFG;
    }
    r::independent_fg_enabled.store(0);
    const auto stopped_owner = r::RefreshMonitorSnapshot(true).monitor.fg_pacing_owner;
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      r::present_streams.erase(key);
    }
    r::independent_fg_enabled.store(saved_fg);
    r::temporal_guide_estimation_enabled.store(saved_guides);
    r::monitor_cadence = std::move(*saved_cadence);
    r::monitor_snapshot = std::move(*saved_snapshot);
    check(active_owner == backend::PacingOwner::NVIDIA_DRIVER && !other_owner
          && restored_owner == backend::PacingOwner::NVIDIA_DRIVER && !external_owner && !stopped_owner,
          "live F11 drops attribution on another output, external FG ownership and FG shutdown");
    std::puts("PASS F11 pacing attribution 250ms generation-reset fg-off output-scope paced-vs-passthrough");
  }

  {
    namespace backend = addon::temporal_backend;
    namespace panel = ui::independent_fg_panel;
    const auto saved_cadence = std::make_unique<r::MonitorCadence>(r::monitor_cadence);
    const auto saved_snapshot = std::make_unique<r::MonitorSnapshot>(r::monitor_snapshot);
    const auto saved_fg = r::independent_fg_enabled.exchange(1);
    const auto key = reinterpret_cast<const void*>(output_a.swapchain);
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      auto& stream = r::present_streams[key];
      stream.application_output = output_a;
      stream.temporal_fg_owner = true;
      stream.temporal_registered_frontend = output_a.swapchain;
      stream.temporal_fg_ui.owner = panel::Owner::NEXUS_VFG;
      stream.temporal_fg_ui.installed_engine = panel::Engine::NVIDIA_VFG;
    }
    r::monitor_cadence.output = output_a;
    // No accepted-rate sample and an application receipt that proves only B.
    backend::WindowReceiptDx12 base{.result = backend::WindowResult::READY};
    backend::VfgStatusDxgi status{.availability = backend::VfgAvailability::READY, .multiplier = 2, .generation = 1};
    const auto publish = [&] {
      r::PublishIndependentWindowFrame(output_a.swapchain, 1, base, S_OK, {}, 0., -1, 0, nullptr, &status);
    };
    publish();
    check(r::RefreshMonitorSnapshot(true).summary.fg == ui::Tr("Pending confirmation"),
          "F11 does not show VFG mode before the presenter has submitted an I");
    status.generated_presents = 1;
    publish();
    {
      // App intake and physical submissions have different timelines. Even
      // a measured ratio of those counters does not identify a VFG mode.
      const addon::RuntimeLock lock(r::runtime_mutex);
      auto& accepted = r::present_streams.at(key).temporal_fg_cadence.accepted;
      accepted.multiplier = 1.5;
      accepted.measured_ns = r::SteadyNowNs();
    }
    const auto& confirmed = r::RefreshMonitorSnapshot(true);
    check(confirmed.summary.fg == "2x"
          && confirmed.summary.fg_tip.find(ui::Tr("Applied to this window")) == std::string::npos
          && confirmed.summary.fg_tip.find(std::string(ui::Tr("Physically accepted FPS")) + ": "
              + ui::Tr("Pending confirmation")) != std::string::npos
          && confirmed.monitor.output_rates.accepted_multiplier == 0.
          && !confirmed.monitor.output_rates.accepted_output_fps,
          "a VFG submission confirms the mode; async intake ratio is ignored and physical FPS is separately pending");
    status = {.availability = backend::VfgAvailability::READY, .multiplier = 3, .generation = 2};
    publish();
    check(r::RefreshMonitorSnapshot(true).summary.fg == ui::Tr("Pending confirmation"),
          "the new VFG generation cannot reuse its prior confirmed mode");
    status.generated_presents = 1;
    publish();
    check(r::RefreshMonitorSnapshot(true).summary.fg == "3x", "F11 reports the newly confirmed VFG mode");
    r::monitor_cadence.output = output_b;
    check(!r::RefreshMonitorSnapshot(true).monitor.output_rates.vfg_applied_multiplier,
          "the selected output cannot borrow another window's VFG mode");
    r::monitor_cadence.output = output_a;
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      r::present_streams.at(key).temporal_fg_status_ns -= addon::output_framerate::PresenterCadence::STALE_NS + 1;
    }
    check(r::RefreshMonitorSnapshot(true).summary.fg == ui::Tr("Pending confirmation"),
          "a stale VFG receipt cannot confirm the current mode");
    publish();
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      r::present_streams.at(key).temporal_fg_ui.owner = panel::Owner::NEXUS_XEFG;
    }
    check(!r::RefreshMonitorSnapshot(true).monitor.output_rates.vfg_applied_multiplier,
          "changing backend on the same output cannot reuse a VFG mode");
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      r::present_streams.at(key).temporal_fg_ui.owner = panel::Owner::NEXUS_VFG;
    }
    check(r::RefreshMonitorSnapshot(true).summary.fg == "3x", "the VFG receipt belongs to the VFG owner");
    r::independent_fg_enabled.store(0);
    check(!r::RefreshMonitorSnapshot(true).monitor.output_rates.vfg_applied_multiplier,
          "turning off FG hides the mode even before a new presenter receipt");
    {
      const addon::RuntimeLock lock(r::runtime_mutex);
      r::present_streams.erase(key);
    }
    r::independent_fg_enabled.store(saved_fg);
    r::monitor_cadence = std::move(*saved_cadence);
    r::monitor_snapshot = std::move(*saved_snapshot);
  }

  {
    namespace rate = addon::output_framerate;
    const auto now = r::SteadyNowNs();
    constexpr uintptr_t feature = 0xFCA00;
    uint64_t worker_source = 0;
    const auto declare = [&] {
      const auto call = rate::BeginNativeOutputPresent(output_b);
      rate::ObserveNativePresent(output_b, true, now, true, call.binding, std::nullopt,
          {.call = call.serial, .first_backbuffer = buffer_b[0], .sdk_thread = 11});
      const auto evaluation = rate::BeginNativeWorkerEvaluation(output_b, 0xFC802, 12, 2, now);
      check(evaluation.call == call.serial && evaluation.output == output_b, "the output owns the native worker declaration");
      check(rate::AcceptNativeWorkerEvaluation(evaluation, feature, ++worker_source, buffer_b[0], now),
            "a distinct source earns the scoped worker declaration");
    };
    declare();
    const auto scoped = rate::Read(output_b, now);
    check(scoped.declared_multiplier == 3 && !scoped.available && scoped.observed_multiplier == 0.,
          "actual Native SDK acceptance contributes only scoped declared UI status, not measured frames or FPS");
    check(rate::Read(output_a, now).declared_multiplier == 0
              && rate::Read(output_b, now + rate::Stream::STALE_NS + 1).declared_multiplier == 0,
          "the declaration is neither global nor indefinite");
    const auto summary = refresh_while_locked();
    check(summary.summary.fg == "3x" && summary.summary.fg_tip.find("Declared 3x") != std::string::npos
              && summary.monitor.summary.fg == summary.summary.fg,
          "the selected live native declaration survives a busy NR runtime without a fabricated FPS");
    rate::ReleaseNativeFeature(feature);
    check(refresh_while_locked().summary.fg != "3x", "releasing the matching feature removes the compact declaration");
    declare();
    const auto forwarded = rate::BeginNativeOutputPresent(output_b);
    rate::ObserveNativePresent(output_b, true, now, false, forwarded.binding, std::nullopt, {.call = forwarded.serial});
    check(refresh_while_locked().summary.fg != "3x", "the same output forwarding raw clears the prior worker declaration");
    constexpr uint32_t viewport = 59;
    rate::BindNativeOutput(output_b, viewport);
    rate::ObserveNativeOptions(viewport, 1, 1, 4, output_b);
    declare();
    check(refresh_while_locked().summary.fg == "3x", "a current SDK declaration has priority over an unconfirmed 4x request");
    rate::ObserveNativeOptions(viewport, 1, 3, 4, output_b);
    declare();
    check(refresh_while_locked().summary.fg == "Dynamic", "variable multiplier is not labeled as a static worker count");
    rate::ObserveNativeOptions(viewport, 1, 0, 0, output_b);
    check(refresh_while_locked().summary.fg == "Not enabled", "a scoped Native Off decision clears and replaces the prior label");
    rate::ReleaseNativeViewport(viewport);
  }

  // Synthetic published metadata, never a model invocation or measured GPU cost.
  static thread_local addon::gpu_comparison::Identity identity;
  static thread_local std::uint64_t identity_reads = 0;
  preserve(identity);
  preserve(identity_reads);
  identity = {.configuration_generation = r::configuration_generation.load(),
              .settings_hash = 17, .resolution_hash = 23};
  identity.device_session = timers::device_session;
  identity.display_output_generation = output_b.generation;
  identity_reads = 0;
  timers::comparison_settings = +[](addon::gpu_comparison::Identity* output) {
    ++identity_reads;
    *output = identity;
  };
  r::enabled = true;
  r::hook_point = r::kHookUpscaled;
  r::stack_passes = 1;
  r::stage_source_rr = false;
  r::gpu_timers_enabled = true;
  r::cost_meter_enabled = true;
  r::nr_cost_gpu_ms = 1.25f;
  r::nr_cost_present_ms = 0.f;
  r::nr_cost_frame_ms = 16.f;
  for (auto& stats : timers::stage_stats) stats = {};
  for (auto& proof : timers::execution_stats) proof = {};
  for (auto& proof : timers::completed_stats) proof = {};
  r::card_observation.completions = {};
  const auto plan = r::RequestedStagePlan();
  check(plan.valid && plan.pass_count == 1, "fixture has a valid single-pass production stage plan");
  const auto stage = static_cast<std::size_t>(plan.effective[0]);
  auto& measured = timers::stage_stats[stage];
  std::strcpy(measured.path, "postSR");
  measured.valid = true;
  measured.state = timers::SampleState::VALID;
  measured.measured_ns = r::SteadyNowNs();
  measured.recorded_ns = measured.measured_ns;
  measured.identity = identity;
  measured.total_us = 1250;
  measured.sequence = 1;
  measured.passes[0] = {.id = 0, .model = addon::nr_model::ResolvePreset(r::preset.load(), 0, r::direct_runtime_requirements.dual_models),
                        .width = 2560, .height = 1440, .output_width = 2560, .output_height = 1440, .total_us = 1250,
                        .state = timers::SampleState::VALID};
  r::monitor_snapshot = {};
  const auto current = r::RefreshMonitorSnapshot(true);
  check(current.complete && current.monitor.pass_count == 1
            && current.monitor.passes[0].gpu_state == ui::MonitorGpuState::CURRENT
            && current.monitor.passes[0].gpu_cost == "1.250 ms" && identity_reads != 0,
        "fresh production snapshot displays the exact current synthetic timestamp sample");
  {
    constexpr uint64_t source_generation = 372;
    auto scoped = measured;
    scoped.identity.source_generation = source_generation;
    scoped.width = 3840;
    scoped.height = 2160;
    const r::AdaptiveCompletionKey scoped_key{output_b.generation, source_generation};
    r::adaptive_completion_scopes[stage][scoped_key].retained = scoped;
    r::PublishAdaptiveStatus({.display_output_generation = output_b.generation,
        .display_source_generation = source_generation, .display_stage = static_cast<uint32_t>(stage)});
    const auto saved_adaptive = r::nr_adaptive_enabled.exchange(true);
    r::monitor_snapshot.attempted_ns = 0;
    const auto compact = r::RefreshMonitorSnapshot(false);
    check(!compact.complete && compact.adaptive_sources[stage] == source_generation
              && compact.execution == addon::stage_plan::Name(plan.effective[0]),
          "without F11 the real compact snapshot takes the selected adaptive completion");
    r::nr_adaptive_enabled = saved_adaptive;
    r::adaptive_completion_scopes[stage].erase(scoped_key);
    {
      std::unique_lock lock(r::adaptive_status.mutex);
      r::adaptive_status.outputs.erase(output_b.generation);
    }
  }
  r::nr_cost_gpu_ms = 99.f;
  r::nr_cost_present_ms = 88.f;
  r::monitor_snapshot.attempted_ns = 0;
  const auto exact_cost = r::RefreshMonitorSnapshot(true);
  check(exact_cost.card.nr_gpu_ms == 1.25f && exact_cost.card.nr_present_ms == 0.f
            && exact_cost.summary.gpu == "1.2ms",
        "single-stage monitor cost comes from its current completed group, never retained global cost");
  const auto saved_measured = measured;
  {
    const auto requested = r::preset.load();
    const auto generation = r::configuration_generation.load();
    const auto dual_models = r::direct_runtime_requirements.dual_models;
    r::direct_runtime_requirements.dual_models = false;
    r::preset = 2;
    measured.passes[0].model = 1;
    r::monitor_requested = false;
    for (auto& signature : r::model_adjustment_notice_signatures) signature = 0;
    r::profile_feedback_until_ns = 0;
    r::NotifyCompletedModelAdjustments(r::SteadyNowNs());
    const auto deadline = r::profile_feedback_until_ns.load();
    check(deadline > r::SteadyNowNs() && deadline <= r::SteadyNowNs() + r::kHudToastNs
              && r::profile_feedback.message.find(std::string(addon::nr_model::PresetName(2)) + " -> "
                  + addon::nr_model::PresetName(1)) != std::string::npos,
          "completed adjustment produces a bounded notification with the monitor hidden");
    r::NotifyCompletedModelAdjustments(r::SteadyNowNs());
    r::monitor_snapshot.attempted_ns = 0;
    check(r::RefreshMonitorSnapshot(true).monitor.passes[0].model_adjustment_reason
              == "Runtime compatibility fallback.", "full adjustment reason remains in current diagnostic evidence");
    check(r::profile_feedback_until_ns.load() == deadline, "repeated evidence and monitor views cannot extend or retrigger the notification");
    ++r::configuration_generation;
    identity.configuration_generation = r::configuration_generation.load();
    r::NotifyCompletedModelAdjustments(r::SteadyNowNs());
    check(r::profile_feedback_until_ns.load() == deadline, "old completed evidence cannot notify for a new configuration");
    measured.identity = identity;
    r::profile_feedback_until_ns = 0;
    r::NotifyCompletedModelAdjustments(r::SteadyNowNs());
    check(r::profile_feedback_until_ns.load() > 0, "new current configuration evidence can notify again");
    const bool notices_enabled = r::hud_enabled.load();
    r::hud_enabled = false;
    const auto windows = ImGui::GetCurrentContext()->Windows.Size;
    r::OnHudOverlay(nullptr);
    check(ImGui::GetCurrentContext()->Windows.Size == windows, "disabled on-screen notifications draw no adjustment window");
    r::hud_enabled = notices_enabled;
    r::preset = requested;
    r::direct_runtime_requirements.dual_models = dual_models;
    r::configuration_generation = generation;
    identity.configuration_generation = generation;
    measured = saved_measured;
  }
  for (const auto state : {timers::SampleState::PENDING, timers::SampleState::REPLAYED,
                           timers::SampleState::EXPIRED}) {
    measured.state = state;
    r::card_observation.completions[stage] = saved_measured;
    r::monitor_snapshot.attempted_ns = 0;
    const auto retained = r::RefreshMonitorSnapshot(true);
    check(retained.monitor.passes[0].execution_confirmed
              && retained.monitor.passes[0].actual_size == current.monitor.passes[0].actual_size
              && retained.monitor.passes[0].gpu_cost.empty() && retained.summary.gpu.empty()
              && retained.card.nr_gpu_ms == 0.f,
          "a current retained completion preserves execution and size without reusing rejected timing costs");
    // The negative case has no independent current completion to fall back to.
    r::card_observation.completions = {};
    timers::completed_stats[stage] = measured;
    r::monitor_snapshot.attempted_ns = 0;
    const auto rejected = r::RefreshMonitorSnapshot(true);
    check(rejected.summary.gpu.empty() && !rejected.monitor.passes[0].execution_confirmed,
          "valid flag alone cannot promote pending, replayed or expired samples");
    timers::completed_stats[stage] = {};
  }
  measured = saved_measured;
  auto& newer_proof = timers::execution_stats[stage];
  newer_proof = measured;
  newer_proof.sequence = measured.sequence + 1;
  newer_proof.passes[0].width = 1715;
  newer_proof.passes[0].height = 965;
  r::monitor_snapshot.attempted_ns = 0;
  const auto newer_size = r::RefreshMonitorSnapshot(true);
  check(newer_size.monitor.passes[0].actual_size.starts_with("1715 x 965")
            && newer_size.monitor.passes[0].gpu_cost.empty() && newer_size.summary.gpu.empty(),
        "a newer completed working size cannot inherit an older timed contract's GPU cost");
  newer_proof = {};
  r::stack_passes = 2;
  r::hook_point = r::kHookRender;
  preserve_atomic(r::pass_stage[0]);
  r::pass_stage[0] = 2;
  auto& render = timers::stage_stats[0];
  render = measured;
  std::strcpy(render.path, "preSR");
  measured.passes[0].id = 1;
  measured.passes[0].model = addon::nr_model::ResolvePreset(r::preset.load(), r::pass_preset[0].load(), r::direct_runtime_requirements.dual_models);
  for (auto* sample : {&render, &measured}) {
    sample->queue = reinterpret_cast<void*>(uintptr_t{0x1234});
    sample->identity.source_generation = 77;
    sample->identity.sr_width = 1280;
    sample->identity.sr_height = 720;
    sample->identity.out_width = 2560;
    sample->identity.out_height = 1440;
    const auto sample_stage = timers::StageIndex(sample->path);
    sample->identity.stable_epoch = r::comparison_stable_epochs[sample_stage];
    r::stage_telemetry[sample_stage].last_evaluate.source_generation = 77;
    r::stage_telemetry[sample_stage].last_evaluate.source_released = false;
  }
  render.total_us = 1809;
  measured.total_us = 4781;
  r::monitor_snapshot.attempted_ns = 0;
  const auto cross_stage = r::RefreshMonitorSnapshot(true);
  check(cross_stage.monitor.passes[0].execution_confirmed && cross_stage.monitor.passes[1].execution_confirmed
            && cross_stage.summary.gpu == "6.6ms" && cross_stage.summary.gpu_reference && cross_stage.card.nr_gpu_ms == 0.f
            && cross_stage.card.nr_present_ms == 0.f,
        "complete compatible stage spans expose a reference sum without claiming common-cycle latency");
  const auto valid_cross = measured;
  for (int rejection = 0; rejection < 12; ++rejection) {
    measured = valid_cross;
    switch (rejection) {
      case 0: measured.queue = reinterpret_cast<void*>(uintptr_t{0x5678}); break;
      case 1: ++measured.identity.configuration_generation; break;
      case 2: ++measured.identity.device_session; break;
      case 3: ++measured.identity.source_generation; break;
      case 4: measured.recorded_ns -= timers::internal::kSampleAgeNs + 1; break;
      case 5: measured.state = timers::SampleState::REPLAYED; break;
      case 6: measured.passes[0].state = timers::SampleState::NOT_EXECUTED; break;
      case 7: measured.passes[0].id = 0; break;
      case 8: measured.passes[0].model = 99; break;
      case 9: measured.passes[0].width = 0; break;
      case 10: ++measured.identity.hdr; break;
      case 11: measured.passes[1] = measured.passes[0]; break;
    }
    r::monitor_snapshot.attempted_ns = 0;
    const auto unavailable = r::RefreshMonitorSnapshot(true);
    check(unavailable.summary.gpu.empty() && !unavailable.summary.gpu_reference
              && unavailable.monitor.passes[0].gpu_state == ui::MonitorGpuState::CURRENT,
          "missing, stale, mismatched, replayed, duplicate or incompatible stage data never produces a partial sum");
  }
  measured = valid_cross;
  // Group totals include common processing; pass totals and Look are not added.
  render.passes[0].total_us = 1000;
  render.passes[0].look_us = 200;
  measured.passes[0].total_us = 4000;
  measured.passes[0].look_us = 300;
  r::monitor_snapshot.attempted_ns = 0;
  check(r::RefreshMonitorSnapshot(true).summary.gpu == "6.6ms",
        "cross-stage reference counts each group's common overhead and nested Look exactly once");
  {
    const auto saved_history = std::make_shared<r::MonitorHistoryRuntime>(r::monitor_history);
    const auto saved_events = std::make_shared<decltype(timers::monitor_events.samples)>(timers::monitor_events.samples);
    const auto saved_published = timers::monitor_events.published;
    const bool saved_recording = timers::monitor_events.enabled.load();
    restore_values.emplace_back([saved_history, saved_events, saved_published, saved_recording] {
      r::monitor_history = *saved_history;
      timers::monitor_events.samples = *saved_events;
      timers::monitor_events.published = saved_published;
      timers::monitor_events.enabled = saved_recording;
    });
    auto& history = r::monitor_history;
    r::monitor_requested = true;
    history.values.Clear();
    history.active = true;
    history.needs_baseline = false;
    history.session = timers::device_session;
    history.consumed = timers::monitor_events.published;
    history.latest = {};
    history.contracts = {};
    history.summed = {};
    timers::monitor_events.enabled = true;
    auto raw_render = render;
    auto raw_upscaled = measured;
    raw_render.sequence = 100;
    raw_upscaled.sequence = 101;
    raw_render.measured_ns = raw_upscaled.measured_ns = r::SteadyNowNs();
    timers::QueueMonitorSample(raw_render);
    timers::QueueMonitorSample(raw_upscaled);
    r::monitor_snapshot.attempted_ns = 0;
    r::RefreshMonitorSnapshot(true);
    const auto& gpu_history = history.values.series[static_cast<unsigned>(ui::MonitorMetric::GPU)];
    const auto valid_points = [&] {
      size_t count = 0;
      for (size_t index = 0; index < gpu_history.count; ++index) count += gpu_history.At(index).valid;
      return count;
    };
    check(valid_points() == 1 && gpu_history.At(gpu_history.count - 1).reference,
          "new raw completion events produce one reference-history sample");
    for (int tick = 0; tick < 3; ++tick) {
      r::monitor_snapshot.attempted_ns = 0;
      r::RefreshMonitorSnapshot(true);
    }
    check(valid_points() == 1, "repeated UI cache refreshes cannot duplicate a real GPU measurement");
    ++raw_render.sequence;
    timers::QueueMonitorSample(raw_render);
    r::monitor_snapshot.attempted_ns = 0;
    r::RefreshMonitorSnapshot(true);
    check(valid_points() == 1, "cross-stage history waits for a new event from every required stage");
    raw_upscaled.sequence += 2;
    const auto recovered_upscaled = raw_upscaled;
    raw_upscaled.valid = false;
    raw_upscaled.state = timers::SampleState::REPLAYED;
    raw_upscaled.queue = nullptr;
    raw_upscaled.width = raw_upscaled.height = 0;
    timers::QueueMonitorSample(raw_upscaled);
    r::monitor_snapshot.attempted_ns = 0;
    r::RefreshMonitorSnapshot(true);
    check(!gpu_history.At(gpu_history.count - 1).valid, "rejected GPU events leave explicit curve gaps");
    const auto history_generation = history.values.generation;
    raw_upscaled = recovered_upscaled;
    ++raw_upscaled.sequence;
    timers::QueueMonitorSample(raw_upscaled);
    r::monitor_snapshot.attempted_ns = 0;
    r::RefreshMonitorSnapshot(true);
    check(valid_points() == 2 && history.values.generation == history_generation,
          "same-contract recovery preserves earlier GPU history and the rejected-event gap");
    const auto published = timers::monitor_events.published;
    timers::monitor_events.enabled = false;
    timers::QueueMonitorSample(raw_render);
    check(timers::monitor_events.published == published, "closed trend recording does no dedicated GPU history work");

    // Exercise configuration boundaries through the production preparation
    // and completion-event consumers, retaining the original time axis.
    history.configuration = r::configuration_generation.load();
    history.epoch = r::monitor_history_epoch.load();
    history.active = true;
    timers::monitor_events.enabled = true;
    for (const auto hook : {r::kHookRender, r::kHookUpscaled, r::kHookPresent, r::kHookRender}) {
      r::hook_point = hook;
      r::stack_passes = 1;
      const auto count = gpu_history.count;
      const auto segment = history.values.segment;
      ++r::configuration_generation;
      identity.configuration_generation = r::configuration_generation.load();
      r::PrepareMonitorHistory(true);
      check(gpu_history.count == count && history.values.segment > segment,
            "Render, Upscaled and Present configuration boundaries retain previous GPU history");
      r::monitor_snapshot.attempted_ns = 0;
      check(r::RefreshMonitorSnapshot(true).summary.gpu.empty(), "stage changes cannot use previous current GPU numbers");
      auto fresh = raw_render;
      fresh.identity = identity;
      fresh.measured_ns = fresh.recorded_ns = r::SteadyNowNs();
      fresh.sequence = ++raw_render.sequence;
      std::strcpy(fresh.path, hook == r::kHookRender ? "preSR" : hook == r::kHookPresent ? "present" : "upscaled");
      fresh.identity.stable_epoch = r::comparison_stable_epochs[timers::StageIndex(fresh.path)];
      timers::QueueMonitorSample(fresh);
      r::monitor_snapshot.attempted_ns = 0;
      r::RefreshMonitorSnapshot(true);
      check(gpu_history.count > count && gpu_history.At(gpu_history.count - 1).valid
                && gpu_history.At(gpu_history.count - 1).segment == history.values.segment,
            "fresh stage completion starts a separate valid segment on the same time axis");
    }
    for (int change = 0; change < 5; ++change) {
      const auto count = gpu_history.count;
      const auto segment = history.values.segment;
      if (change < 2) r::stack_passes = change == 0 ? 2 : 1;
      else if (change < 4) r::preset = change == 2 ? 1 : 2;
      else r::nr_resolution_scale = .67f;
      ++r::configuration_generation;
      identity.configuration_generation = r::configuration_generation.load();
      r::PrepareMonitorHistory(true);
      check(gpu_history.count == count && history.values.segment > segment,
            "pass count, model and scale changes retain history with a new configuration segment");
    }
    const auto retained = gpu_history.count;
    r::ToggleMonitor();
    r::ToggleMonitor();
    auto segment = history.values.segment;
    r::PrepareMonitorHistory(true);
    check(gpu_history.count == retained && history.values.segment > segment, "F11 reopen retains history and begins a new segment");
    r::PrepareMonitorHistory(false);
    segment = history.values.segment;
    r::PrepareMonitorHistory(true);
    check(gpu_history.count == retained && history.values.segment > segment, "trend pause and resume retain history without joining the gap");
    const auto session = history.session;
    history.session = session + 1;
    r::monitor_snapshot.attempted_ns = 0;
    r::RefreshMonitorSnapshot(true);
    check(valid_points() == 0 && history.session == timers::device_session, "device-session mismatch safely resets incompatible GPU history");
    history.active = false;
  }
  render = {};
  // F11 changed the synthetic census epoch; no runtime callback established it.
  r::monitor_cadence.epoch = r::monitor_history_epoch.load();
  measured = saved_measured;
  r::stack_passes = 1;
  r::hook_point = r::kHookUpscaled;
  r::monitor_snapshot.attempted_ns = 0;
  r::RefreshMonitorSnapshot(true);
  const auto reads_after_refresh = identity_reads;
  const auto refreshes_after_refresh = r::monitor_snapshot.refreshes;
  r::monitor_snapshot.attempted_ns = r::SteadyNowNs();
  const auto& hit = r::RefreshMonitorSnapshot(true);
  check(hit.refreshes == refreshes_after_refresh && identity_reads == reads_after_refresh,
        "a cache hit does not reread GPU identities or repeat snapshot collection");
  r::monitor_snapshot.edit_reuse_revision = addon::present_edit_reuse_monitor_revision.load();
  r::monitor_snapshot.monitor.current_conclusion = ui::Tr(ui::text::kEditReuseMonitorHdr10SourceUnconfirmed);
  r::monitor_snapshot.monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorOriginal);
  addon::present_edit_reuse_monitor_revision.fetch_add(1);
  const auto deferred_edit = refresh_while_locked(false);
  check(deferred_edit.monitor.current_conclusion.empty() && deferred_edit.monitor.edit_reuse_effective.empty(),
        "a replaced Present result drops the cached HDR10 headline even while the runtime lock is held");
  seed_old_display();
  r::monitor_snapshot.valid_until_ns = r::SteadyNowNs() - 1;
  r::monitor_snapshot.attempted_ns = r::SteadyNowNs();
  check(no_old_gpu(refresh_while_locked(false)),
        "GPU evidence expires immediately inside the 100ms cache interval even while the runtime lock is held");
  seed_old_display();
  r::monitor_snapshot.sampled_ns = r::SteadyNowNs() - ui::RecentHealthWindow::kStaleNs - 1;
  check(no_old_gpu(refresh_while_locked()), "an expired snapshot clears current GPU costs even when refresh is deferred");
  seed_old_display();
  r::configuration_generation.fetch_add(1);
  identity.configuration_generation = r::configuration_generation.load();
  check(no_old_gpu(refresh_while_locked()), "a configuration change clears current GPU costs before lock acquisition");
  r::monitor_snapshot.attempted_ns = 0;
  const auto changed = r::RefreshMonitorSnapshot(true);
  check(changed.complete && changed.monitor.passes[0].gpu_state != ui::MonitorGpuState::CURRENT
            && changed.monitor.passes[0].gpu_cost.empty(),
        "old recorded configuration identity is not relabeled as a current measurement");
  measured.measured_ns = r::SteadyNowNs() - timers::internal::kSampleAgeNs - 1;
  identity.configuration_generation = r::configuration_generation.load();
  measured.identity = identity;
  r::monitor_snapshot.attempted_ns = 0;
  const auto stale = r::RefreshMonitorSnapshot(true);
  check(stale.monitor.passes[0].gpu_state != ui::MonitorGpuState::CURRENT
            && stale.monitor.passes[0].gpu_cost.empty(),
        "expired GPU metadata never displays as a current timestamp cost");

  r::gpu_timers_enabled = false;
  r::cost_meter_enabled = false;
  measured = {};
  auto& proof = timers::execution_stats[stage];
  std::strcpy(proof.path, "postSR");
  proof.valid = true;
  proof.state = timers::SampleState::VALID;
  proof.measured_ns = r::SteadyNowNs();
  proof.recorded_ns = proof.measured_ns;
  proof.identity = identity;
  proof.sequence = 2;
  proof.width = 3840;
  proof.height = 2160;
  proof.passes[0] = {.id = 0, .width = 2560, .height = 1440, .state = timers::SampleState::VALID};
  r::monitor_snapshot.attempted_ns = 0;
  const auto proof_only = r::RefreshMonitorSnapshot(true);
  check(proof_only.monitor.passes[0].execution_proof == ui::Tr("GPU complete: single submission")
            && proof_only.monitor.passes[0].actual_size.starts_with("2560 x 1440")
            && std::abs(proof_only.monitor.passes[0].actual_scale - 2.f / 3.f) < .0001f
            && proof_only.execution == addon::stage_plan::Name(plan.effective[0]),
        "disabled optional timing exposes actual size and scale from the completed Stage reference");
  check(proof_only.card.nr_gpu_ms == 0.f && proof_only.card.nr_present_ms == 0.f
            && proof_only.monitor.passes[0].gpu_cost.empty()
            && proof_only.monitor.passes[0].gpu_state != ui::MonitorGpuState::CURRENT,
        "completion proof cannot inherit old costs or invent a zero-millisecond GPU measurement");
  frame(proof_only.monitor);
  check(ImGui::GetCurrentContext() == original_context && !original_context->WithinFrameScope,
        "production monitor frame reuses the caller's ImGui context");
  proof.measured_ns = proof.recorded_ns = r::SteadyNowNs() - timers::internal::kSampleAgeNs - 1;
  // Both by-value copies represent the same completion aging past its deadline.
  r::card_observation.completions[stage] = proof;
  r::monitor_snapshot.attempted_ns = 0;
  const auto expired_proof = r::RefreshMonitorSnapshot(true);
  check(expired_proof.monitor.passes[0].execution_proof != ui::Tr("GPU complete: single submission")
            && expired_proof.monitor.passes[0].gpu_cost.empty(),
        "expired proof loses its execution confirmation without inventing a cost");
  frame(expired_proof.monitor);
  {
    // The fixture owns a full monitor snapshot, as do the two heap fixtures above.
    const auto output = std::make_unique<OutputRuntimeFixture>();
    output->window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
        -10000, -10000, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(output->window != nullptr, "created a hidden low-resolution monitor fixture window");
    restore_values.emplace_back([window = output->window] { DestroyWindow(window); });
    preserve(r::present_restore_configuration.global_writable);
    r::present_restore_configuration.global_writable = false;
    r::monitor_requested = true;
    r::hud_overlay_open = false;
    r::ui_runtime_monitor_state.trends = true;
    const auto before = r::ui_runtime_monitor_state.geometry;
    const auto saves = r::ui_monitor_save_batches;
    ImGui::NewFrame();
    r::DrawIndependentMonitor(output.get(), false);
    const auto& geometry = r::ui_runtime_monitor_state.geometry;
    check(r::ui_monitor_drawn_frame != ImGui::GetFrameCount() && r::monitor_history.active
              && r::monitor_cadence.frame == ImGui::GetFrameCount() && r::monitor_snapshot.attempted_ns != 0
              && r::ui_monitor_save_batches == saves && geometry.position.x == before.position.x
              && geometry.position.y == before.position.y && geometry.size.x == before.size.x && geometry.size.y == before.size.y,
          "a hidden passive window still samples and keeps its saved geometry and frame available");
    r::DrawIndependentMonitor(output.get(), true);
    check(r::ui_monitor_drawn_frame == ImGui::GetFrameCount() && r::ui_monitor_was_interactive,
          "an interactive request can draw in the same frame as a hidden passive request");
    ImGui::Render();
    ShowWindow(output->window, SW_SHOWNOACTIVATE);
    ImGui::NewFrame();
    r::DrawIndependentMonitor(output.get(), false);
    check(r::ui_monitor_drawn_frame == ImGui::GetFrameCount() && !r::ui_monitor_was_interactive,
          "a visible low-resolution window draws its passive monitor immediately");
    ImGui::Render();
  }
  check(read_ini() == original_ini, "session callbacks and monitor frames leave the isolated fixture INI unchanged");
  check(r::flush_profile_storage == nullptr, "profile storage remains disconnected for the entire session test");
}
