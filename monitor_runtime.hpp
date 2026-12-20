/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Composed after the configuration adapters. Only the selected GUI runtime
// owns this cache and ImGui geometry; other callbacks publish atomic intent.
struct MonitorSnapshot {
  NrVerdict verdict;
  ui::CardInputs inputs;
  ui::StatusCard card;
  ui::MonitorInputs monitor;
  ui::StatusSummaryFields summary;
  ui::frame_metrics::Sample frame;
  output_framerate::OutputIdentity output;
  std::optional<fg::xefg::StatusSnapshot> xefg_status;
  std::array<uint64_t, 3> adaptive_sources{};
  std::string execution;
  unsigned warnings = 0;
  uint64_t key = 0;
  uint64_t edit_reuse_revision = 0;
  int64_t sampled_ns = 0;
  int64_t attempted_ns = 0;
  int64_t valid_until_ns = INT64_MAX;
  bool complete = false;
  uint64_t refreshes = 0;
  uint64_t deferred = 0;
};
inline thread_local MonitorSnapshot monitor_snapshot;
inline constexpr int64_t kMonitorRefreshNs = 100'000'000;
inline constexpr int64_t kIndependentHeadlineRefreshNs = 250'000'000;
inline uint64_t ui_monitor_seen_epoch = UINT64_MAX;
inline int ui_monitor_drawn_frame = -1;
inline uint64_t ui_monitor_hidden_requests = 0;
inline bool ui_monitor_was_interactive = false;
inline bool ui_monitor_saved_detailed = false;
inline uint64_t ui_monitor_save_batches = 0;

struct MonitorHistoryRuntime {
  ui::MonitorHistory values;
  bool active = false;
  bool needs_baseline = true;
  bool reset_cursor = false;
  uint64_t epoch = UINT64_MAX;
  uint64_t configuration = UINT64_MAX;
  uint64_t session = UINT64_MAX;
  uint64_t consumed = 0;
  std::array<gpu_timers::Stats, 3> latest{};
  std::array<gpu_timers::Stats, 3> contracts{};
  std::array<uint64_t, 3> summed{};
};
inline thread_local MonitorHistoryRuntime monitor_history;

struct MonitorCadence {
  const reshade::api::effect_runtime* owner = nullptr;
  output_framerate::OutputIdentity output;
  output_framerate::OutputIdentity output_registration;
  int frame = -1;
  uint64_t epoch = 0;
  unsigned samples = 0;
  int64_t first_ns = 0;
  int64_t last_ns = 0;
  int64_t formatted_ns = 0;
  std::string text;
  ui::frame_metrics::Stream fallback;
  ui::frame_metrics::Stream present;
  ui::frame_metrics::Sample selected;
  uint64_t consumed = 0;
  bool recording = false;
  bool fps_uses_output = false;
  output_framerate::OutputIdentity fps_output;
  output_framerate::Source fps_output_source = output_framerate::Source::NONE;
  uint64_t fps_output_generation = 0;
  uint64_t fps_output_serial = 0;
  output_framerate::MonitorPresenterSample independent_rates;
  output_framerate::OutputIdentity independent_registration;
  uintptr_t independent_frontend = 0;
  bool independent_xefg = false;
  bool independent_vfg = false;
  struct VfgSample {
    uint64_t generation = 0;
    int64_t observed_ns = 0;
    uint32_t multiplier = 0;
  } vfg;
  struct XeFGSample {
    bool dynamic = false;
    bool confirms_groups = false;
    uint32_t multiplier = 0;
    bool base_only = false;
    bool streamline_hosted = false;
  } xefg;
  struct PacingSample {
    uintptr_t frontend = 0;
    uint64_t generation = 0;
    uint64_t reset = 0;
    int64_t sampled_ns = 0;
    temporal_backend::PacingOwner owner = temporal_backend::PacingOwner::UNCONFIRMED;
  } pacing;
  output_framerate::OutputIdentity headline_output;
  uint64_t headline_generation = 0;
  int64_t headline_sampled_ns = 0;
  std::optional<double> headline_rate;
  const char* fps_label = "Game FPS";
  const char* fps_tip = ui::frame_metrics::SourceTip(ui::frame_metrics::Source::NONE);

  void ClearIndependentOutput() {
    independent_rates = {};
    independent_registration = {};
    independent_frontend = 0;
    independent_xefg = false;
    independent_vfg = false;
    vfg = {};
    xefg = {};
    pacing = {};
  }

  void SamplePacingOwner(uintptr_t frontend, uint64_t generation, uint64_t reset,
                         temporal_backend::PacingOwner observed, int64_t now) {
    // Only switches between confirmed owners need the display debounce.
    // After invalidation the next valid receipt can restore attribution immediately.
    const auto unknown = temporal_backend::PacingOwner::UNCONFIRMED;
    if (pacing.frontend != frontend || pacing.generation != generation || pacing.reset != reset
        || observed == unknown || pacing.owner == unknown
        || now < pacing.sampled_ns || now - pacing.sampled_ns >= kIndependentHeadlineRefreshNs) {
      pacing = {frontend, generation, reset, now, observed};
    }
  }

  static bool HasGameBaseRate(const output_framerate::Snapshot& output) {
    return output.available && output.source == output_framerate::Source::PRESENT
        && std::isfinite(output.fps) && output.fps > 0.;
  }

  void FormatRate(const output_framerate::Snapshot& output, const ui::frame_metrics::Sample& frame_sample,
                  std::optional<double> rate = {}, bool independent = false) {
    text.clear();
    fps_label = "Game FPS";
    fps_tip = ui::frame_metrics::SourceTip(ui::frame_metrics::Source::NONE);
    const bool xefg_reported = output.available && output.output.view != 0 && !output.fg_off
        && output.source == output_framerate::Source::XEFG_STATUS
        && std::isfinite(output.fps) && output.fps >= 0.;
    double fps = 0.;
    if (independent) {
      fps_label = "Submitted FPS";
      fps_tip = "Physically accepted FPS";
      if (!rate.has_value()) return;
      fps = *rate;
    } else if (rate && std::isfinite(*rate) && *rate > 0.) {
      fps = *rate;
      fps_label = "Displayed output FPS";
      fps_tip = "Displayed output FPS";
    } else if (xefg_reported) {
      // The scoped proxy's successful SDK counts include base and generated
      // frames. This is neither a requested multiplier nor a scanout rate.
      fps = output.fps;
      fps_label = "Submitted FPS";
      fps_tip = output_framerate::SourceText(output.source);
    } else if (HasGameBaseRate(output)) {
      fps = output.fps;
      fps_tip = output_framerate::SourceText(output.source);
    } else if (frame_sample.valid && frame_sample.source == ui::frame_metrics::Source::PRESENT) {
      fps = frame_sample.Fps();
      fps_tip = ui::frame_metrics::SourceTip(frame_sample.source);
    }
    if (std::isfinite(fps) && (fps > 0. || ((independent || xefg_reported) && fps == 0.))) {
      char value[32];
      std::snprintf(value, sizeof(value), "%.0f", fps);
      text = value;
    }
  }
  void FormatHeadlineRate(const output_framerate::Snapshot& output, const ui::frame_metrics::Sample& frame_sample,
      std::optional<double> accepted, bool independent, output_framerate::OutputIdentity identity,
      uint64_t generation, int64_t now) {
    if (!independent || !accepted || !std::isfinite(*accepted) || *accepted < 0.) {
      headline_rate.reset();
      FormatRate(output, frame_sample, {}, independent);
      return;
    }
    if (!identity || !headline_rate || identity != headline_output || generation != headline_generation
        || now < headline_sampled_ns || now - headline_sampled_ns >= kIndependentHeadlineRefreshNs) {
      headline_output = identity;
      headline_generation = generation;
      headline_sampled_ns = now;
      headline_rate = accepted;
    }
    FormatRate(output, frame_sample, headline_rate, true);
  }

};
inline thread_local MonitorCadence monitor_cadence;

// FPS tracks application frames only; the separate interval graph can fall back to ImGui cadence.
// Both use only the selected runtime's device/backbuffer identity.
inline void UpdateMonitorCadence(reshade::api::effect_runtime* runtime) {
  const auto owner = monitor_runtime.load();
  if (runtime != nullptr && owner != nullptr && runtime != owner) return;
  const auto now = SteadyNowNs();
  const auto epoch = monitor_history_epoch.load();
  auto& cadence = monitor_cadence;
  if (runtime == nullptr || cadence.owner != runtime || cadence.epoch != epoch) {
    if (runtime == nullptr || cadence.owner != runtime) monitor_history.values.ClearCadence();
    cadence = {.owner = runtime, .epoch = epoch, .first_ns = now};
  }
  if (runtime == nullptr || cadence.frame == ImGui::GetFrameCount()) return;
  // Keep the registration proved by this exact HUD backbuffer alongside
  // the resolved rate view, which can have a different SDK identity.
  cadence.output_registration = MatchRuntimePresentOwner(runtime).owner;
  cadence.output = output_framerate::ResolveRegisteredPresentOutput(cadence.output_registration);
  cadence.frame = ImGui::GetFrameCount();
  cadence.last_ns = now;
  ++cadence.samples;
  const ui::frame_metrics::Identity target{
      .device = reinterpret_cast<uint64_t>(runtime->get_device()),
      .surface = (runtime->get_back_buffer_count() != 0 ? runtime->get_back_buffer(0).handle : 0),
      .runtime = reinterpret_cast<uint64_t>(runtime), .epoch = epoch,
      .configuration = configuration_generation.load()};
  cadence.fallback.Observe(ui::frame_metrics::Source::IMGUI, target, now, ImGui::GetIO().DeltaTime * 1000.f);
  std::unique_lock pacing_lock(present_metrics.mutex);
  if (present_metrics.target != target) {
    present_metrics.target = target;
    present_metrics.stream.Reset(ui::frame_metrics::Source::PRESENT, target);
  }
  cadence.present = present_metrics.stream;
  pacing_lock.unlock();
  const auto selected = ui::frame_metrics::Select(cadence.present.Read(now), cadence.fallback.Read(now), target, now);
  const auto output = output_framerate::Read(cadence.output, now);
  const bool output_available = MonitorCadence::HasGameBaseRate(output);
  const bool fps_changed = output_available != cadence.fps_uses_output
      || (output_available && (output.output != cadence.fps_output
          || output.source != cadence.fps_output_source
          || output.source_generation != cadence.fps_output_generation));
  const bool changed = selected.source != cadence.selected.source || selected.identity != cadence.selected.identity
      || selected.generation != cadence.selected.generation;
  const bool record = monitor_history.active && monitor_requested.load();
  const bool record_changed = record != cadence.recording;
  const auto& stream = (selected.source == ui::frame_metrics::Source::PRESENT ? cadence.present : cadence.fallback);
  const bool reset_cursor = changed || record_changed || stream.published < cadence.consumed
      || stream.published - cadence.consumed > stream.CAPACITY;
  if (reset_cursor || fps_changed) {
    if (cadence.recording || record) {
      monitor_history.values.BeginSegment();
    }
  }
  if (reset_cursor) {
    cadence.consumed = stream.published;
  }
  cadence.selected = selected;
  cadence.recording = record;
  if (record) {
    for (; cadence.consumed < stream.published; ++cadence.consumed) {
      const auto& sample = stream.events[cadence.consumed % stream.CAPACITY];
      if (sample.generation != selected.generation || sample.identity != selected.identity) continue;
      monitor_history.values.Add(ui::MonitorMetric::INTERVAL, sample.time_ns, sample.raw_interval_ms, sample.valid);
      if (!output_available) {
        monitor_history.values.Add(ui::MonitorMetric::FPS, sample.time_ns, sample.Fps(),
                                   sample.valid && sample.source == ui::frame_metrics::Source::PRESENT);
      }
    }
    if (!selected.valid) {
      monitor_history.values.Add(ui::MonitorMetric::INTERVAL, now, 0.f, false);
    }
    if (!output_available && (!selected.valid || selected.source != ui::frame_metrics::Source::PRESENT)) {
      monitor_history.values.Add(ui::MonitorMetric::FPS, now, 0.f, false);
    }
    if (output_available && (fps_changed || record_changed || output.window_serial != cadence.fps_output_serial)) {
      monitor_history.values.Add(ui::MonitorMetric::FPS, now, static_cast<float>(output.fps), true, false, true);
    }
  } else {
    cadence.consumed = stream.published;
  }
  cadence.fps_uses_output = output_available;
  cadence.fps_output = output.output;
  cadence.fps_output_source = output.source;
  cadence.fps_output_generation = output.source_generation;
  cadence.fps_output_serial = output.window_serial;
  if (changed || fps_changed || now - cadence.formatted_ns >= kMonitorRefreshNs) {
    cadence.FormatRate(output, selected);
    cadence.formatted_ns = now;
  }
}

inline uint64_t MonitorSnapshotKey(const output_framerate::OutputIdentity& output = {}) {
  uint64_t key = 1469598103934665603ULL;
  const auto mix = [&](uint64_t value) { key = (key ^ value) * 1099511628211ULL; };
  mix(monitor_observation_epoch.load());
  mix(monitor_settings_epoch.load(std::memory_order_acquire));
  mix(configuration_generation.load());
  mix(profile_commit_epoch.load());
  mix(profile_reload_epoch.load());
  mix(enabled.load());
  mix(nr_adaptive_enabled.load());
  mix(edit_reuse_enabled.load());
  mix(reinterpret_cast<uintptr_t>(monitor_runtime.load()));
  mix(hook_point.load());
  mix(stack_passes.load());
  mix(stage_source_rr.load());
  mix(health_active_mask.load());
  mix(nr_runtime_fault.load());
  mix(history_reset_epoch.load());
  if (output.view != 0) {
    mix(fg::xefg::Enabled(output));
  } else if (output) {
    mix(output_framerate::NativeBindingGeneration(output));
    mix(output_framerate::NativeMode(output).value_or(UINT32_MAX));
  }
  mix(ui_language_choice.load());
  return key;
}

struct MonitorEditReuseResult {
  EditReuseDelivery delivery = EditReuseDelivery::NONE;
  EditReuseBlock reason = EditReuseBlock::NONE;
  PresentEditReuseRejection rejection = PresentEditReuseRejection::NONE;
};

inline MonitorEditReuseResult ReadDeliveredEditReuse(
    const std::array<EditReuseMonitorFrame, 2>& frames, uint64_t source_generation,
    uint64_t sequence, stage_plan::Stage stage, int64_t now,
    uint64_t delivery_epoch = 0, int64_t rejected_ns = 0) {
  const auto is_current = [&](const EditReuseMonitorFrame& frame) {
    return frame.stage == stage && frame.source_generation == source_generation
        && frame.configuration == configuration_generation.load() && frame.reset_epoch == history_reset_epoch.load()
        && (delivery_epoch == 0 || frame.delivery_epoch == delivery_epoch) && frame.recorded_ns > rejected_ns
        && frame.sequence != 0 && frame.sequence <= sequence && sequence - frame.sequence <= 1
        && now >= frame.recorded_ns
        && now - frame.recorded_ns <= ui::RecentHealthWindow::kStaleNs;
  };
  const auto delivered = [](const EditReuseMonitorFrame& frame) {
    if (frame.borrowed_delivery != nullptr) {
      return *frame.borrowed_delivery == adaptive_resolution::DeliveryReceipt::DELIVERED;
    }
    if (frame.handed_off) return true;
    if (frame.recording == nullptr || !frame.recording->submitted.load()) return false;
    std::lock_guard lock(submission::tracker_mutex);
    if (frame.recording->completed_healthy) return true;
    const auto list = submission::tracked_lists.find(frame.recording->list);
    if (list == submission::tracked_lists.end()) return false;
    const auto generation = list->second.generations.find(frame.recording->generation);
    if (generation == list->second.generations.end()) return false;
    return std::ranges::any_of(generation->second.submissions, &submission::GenerationSubmission::CanSupplyContents);
  };
  const auto& latest = frames[0];
  const auto& previous = frames[1];
  if (!is_current(latest)) return {};
  if (latest.delivery == EditReuseDelivery::NONE) return {.reason = latest.reason};
  const bool latest_delivered = delivered(latest);
  if (latest.borrowed_delivery != nullptr && !latest_delivered) return {};
  if (latest_delivered && latest.delivery != EditReuseDelivery::REFRESH) {
    return {.delivery = latest.delivery, .reason = latest.reason};
  }
  if (is_current(previous) && delivered(previous) && previous.sequence + 1 == latest.sequence
      && previous.device == latest.device && previous.output_width == latest.output_width
      && previous.output_height == latest.output_height && previous.delivery_epoch == latest.delivery_epoch
      && (!latest_delivered || previous.delivery == EditReuseDelivery::REUSED)) {
    return {.delivery = previous.delivery, .reason = previous.reason};
  }
  return {};
}

template <typename MatchesRuntime>
inline MonitorEditReuseResult ReadMonitorPresentEditReuse(const void* device, const std::vector<const void*>& buffers,
    int64_t now, const MatchesRuntime& matches_runtime) {
  if (device == nullptr || buffers.empty() || std::ranges::find(buffers, nullptr) != buffers.end()) return {};
  const PresentStream* selected = nullptr;
  for (const auto& [_, stream] : present_streams) {
    if (stream.mixed_device != device || !std::ranges::equal(stream.mixed_buffers, buffers)) continue;
    if (selected != nullptr) return {};
    selected = &stream;
  }
  if (selected == nullptr) return {};
  const auto generation = selected->base_frame_epoch;
  const auto& attempt = selected->edit_reuse_monitor;
  const bool attempt_current = attempt.rejected_ns > 0 && attempt.generation == generation && attempt.device == device
      && attempt.configuration == configuration_generation.load() && attempt.reset_epoch == history_reset_epoch.load()
      && std::ranges::find(buffers, attempt.backbuffer) != buffers.end();
  if (attempt_current && attempt.reason != PresentEditReuseRejection::NONE) return {.rejection = attempt.reason};
  if (generation == 0) return {};

  const FeatureState* source = nullptr;
  for (const auto& [handle, feature] : features) {
    const auto& latest = feature.edit_reuse_monitor[0];
    if (latest.delivery_epoch != generation || !EditReuseSourceConfirmed(handle, feature) || !matches_runtime(latest)) continue;
    if (source != nullptr) return {};
    source = &feature;
  }
  if (source == nullptr) return {};
  return ReadDeliveredEditReuse(source->edit_reuse_monitor, source->source_generation, source->sr_sequence,
      stage_plan::Stage::PRESENT, now, generation, attempt_current ? attempt.rejected_ns : 0);
}

// Called with runtime_mutex held. Only the consumer of this output can
// confirm delivery; a model result or session rate cannot.
inline MonitorDelivery ReadSelectedMonitorDelivery(const output_framerate::OutputIdentity& output,
    const stage_plan::Group& group, int64_t now) {
  if (group.count == 0 || !output_framerate::IsCurrentOutput(output)) return {};
  const auto configuration = configuration_generation.load();
  const auto reset_epoch = history_reset_epoch.load();
  const auto fence_done = [](ID3D12Fence* fence, uint64_t value) {
    if (fence == nullptr || value == 0) return false;
    const auto completed = fence->GetCompletedValue();
    return completed != UINT64_MAX && completed >= value;
  };
  const auto completed_native_recording = [&](const fg_service::NativeWorkerMonitorColor& sample) {
    const auto& recording = *sample.recording;
    std::lock_guard lock(submission::tracker_mutex);
    if (const auto list = submission::tracked_lists.find(recording.list); list != submission::tracked_lists.end()) {
      if (const auto found = list->second.generations.find(recording.generation);
          found != list->second.generations.end()) {
        const auto& generation = found->second;
        if (generation.status.get() != &recording || generation.unreserved_submissions != 0
            || generation.submissions.size() != 1
            || std::ranges::find(generation.uses, sample.marker) == generation.uses.end()) return false;
        const auto& submission = generation.submissions.front();
        return submission.healthy_native_forward && submission.CanSupplyContents()
            && fence_done(submission.fence.fence, submission.value);
      }
    }
    // A later recording can legitimately reuse this scratch texture. Read
    // the submitted generation's retained receipt, not other uses of its address.
    return recording.completed_healthy && recording.completed_native_forward && recording.completed_submission_count == 1
        && std::ranges::find(recording.completed_uses, sample.marker) != recording.completed_uses.end();
  };
  MonitorDelivery result;
  const auto xefg_status = (output.view != 0 ? fg::xefg::ReadStatus(output) : std::nullopt);
  if (output.view == 0 && output_framerate::NativeMode(output).value_or(0) == 0) {
    const auto owner = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
    if (owner != present_streams.end()) {
      const auto& receipt = owner->second.ordinary_monitor_delivery;
      if (receipt.frame.pass_begin == group.begin && receipt.frame.pass_count == group.count
          && CurrentMonitorDelivery(receipt, output, configuration, reset_epoch, receipt.frame, now)) {
        result = receipt;
      }
    }
  }
  for (const auto& [key, stream] : fg_service::streams) {
    auto receipt = stream.monitor_delivery;
    const auto& frame = stream.base_frame_clock.frame;
    const bool paired = stream.base_frame_clock.complete && frame.pass_begin == group.begin && frame.pass_count == group.count
        && CurrentMonitorDelivery(receipt, output, configuration, reset_epoch, frame, now);
    if (key.first) {
      const auto owner = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
      if (owner == present_streams.end() || owner->second.output != output || output.view != 0
          || key.second != reinterpret_cast<uintptr_t>(&owner->second) || output_framerate::NativeMode(output) == 0) continue;
      if (!paired || receipt.consumer != MonitorConsumer::NATIVE_FG
          || stream.native_options_generation != owner->second.native_options_revision
          || stream.native_pending_parameters != nullptr || stream.native_pair_discarded || stream.native_pair_replayed
          || !fence_done(stream.native_pair_completion.fence, stream.native_pair_completion_value)) {
        receipt = {};
        const auto binding = output_framerate::CurrentNativeBindingGeneration(output);
        if (!binding.has_value()) continue;
        for (const auto& sample : stream.native_worker_monitor_colors) {
          const auto& delivered = sample.delivery;
          const auto& submitted = delivered.frame;
          if (sample.recording == nullptr || sample.marker == nullptr || sample.binding_generation != *binding
              || sample.output_options_revision != owner->second.native_options_revision
              || submitted.generation != output.generation
              || submitted.pass_begin != group.begin || submitted.pass_count != group.count
              || now - delivered.accepted_ns > kNativeFgDisplayContinuityNs
              || !CurrentMonitorDelivery(delivered, output, configuration, reset_epoch, submitted, now)
              || delivered.accepted_ns <= receipt.accepted_ns) continue;
          if (completed_native_recording(sample)) {
            receipt = delivered;
          }
        }
        if (receipt.consumer == MonitorConsumer::NONE) continue;
      }
    } else {
      if (!xefg_status || !xefg_status->owned || xefg_status->output != output || xefg_status->epoch != stream.epoch
          || stream.service_stopped || stream.service_exit_pending || stream.fence == nullptr
          || !fg::xefg::ServiceContextCurrent(key.second, stream.epoch)) continue;
      const auto outcome = xefg_status->DisplayOutcome();
      if (outcome != fg::Result::SUBMITTED
          && !(xefg_status->recording && xefg_status->continuing_submission)) continue;
      const auto completed = stream.fence->GetCompletedValue();
      if (completed == UINT64_MAX) continue;
      receipt = {};
      for (const auto& sample : stream.xefg_monitor_colors) {
        const auto& accepted = sample.delivery;
        const auto& submitted = accepted.frame;
        const auto& pending = stream.pending_monitor_delivery.frame;
        if ((stream.awaiting_xefg_delivery && present_frame_policy::Known(pending)
                 && !present_frame_policy::SameSource(pending, submitted))
            || sample.fence_value == 0 || completed < sample.fence_value
            || accepted.consumer != MonitorConsumer::XE_FG || submitted.source != key.second
            || submitted.generation != stream.epoch || submitted.pass_begin != group.begin || submitted.pass_count != group.count
            || !CurrentMonitorDelivery(accepted, output, configuration, reset_epoch, submitted, now)
            || submitted.sequence <= receipt.frame.sequence) continue;
        receipt = accepted;
      }
      if (receipt.consumer == MonitorConsumer::NONE) continue;
    }
    if (result.consumer != MonitorConsumer::NONE) return {};
    result = receipt;
  }
  return result;
}

inline bool CurrentSelectedMonitorSample(const gpu_timers::Stats& sample, const stage_plan::Group& group,
    const output_framerate::OutputIdentity& output, int64_t now, const gpu_comparison::Identity& settings) {
  return output && sample.identity.display_output_generation == output.generation
      && CurrentCompletedGroup(sample, group, now, &settings);
}

inline bool ReadVideoCompletion(const stage_plan::Group& group, const output_framerate::OutputIdentity& output,
    int64_t now, const gpu_comparison::Identity& settings, gpu_timers::Stats* proof) {
  if (!output || group.stage != stage_plan::Stage::PRESENT || group.count < 2 || !video::OwnsNr()) return false;
  const auto owner = present_streams.find(reinterpret_cast<const void*>(output.swapchain));
  if (owner == present_streams.end() || owner->second.application_output != output) return false;
  const auto split = owner->second.video_completion.lock();
  if (!split || split->output != output || split->reset_epoch != history_reset_epoch.load()
      || split->split != sr::video::passes_before.load() || split->count != group.count
      || !output_framerate::IsCurrentOutput(output)) return false;
  split->Poll(now);
  if (!CurrentSelectedMonitorSample(split->completed, group, output, now, settings)) return false;
  *proof = split->completed;
  return true;
}

inline void InvalidateMonitorDisplay(const std::optional<fg::xefg::StatusSnapshot>& xefg) {
  auto& cached = monitor_snapshot;
  auto pending = ProjectSelectedCardInputs(
      {.verdict = ComputeNrVerdict(CollectFunnelInputs(xefg))}, xefg.has_value(), nullptr, {}, {}, xefg);
  cached.verdict = pending.verdict;
  cached.inputs = pending;
  pending.runtime_fault = static_cast<ui::RuntimeFault>(nr_runtime_fault.load());
  cached.card = ui::ComputeStatusCard(pending);
  if (cached.card.tone == ui::CardTone::kGood || cached.card.title[0] == 0) {
    ui::card_internal::Set(cached.card, ui::CardId::kStarting, ui::CardTone::kIdle, ui::CardGlyph::kWaiting,
        "Checking Neural Rendering", "Waiting for a fresh GPU result for the current settings.");
  }
  cached.execution = ui::Tr("Execution stage pending confirmation");
  cached.monitor = {.card = cached.card};
  cached.summary = {};
  cached.summary.fg = "—";
  cached.complete = false;
  cached.valid_until_ns = INT64_MAX;
}

inline void NotifyCompletedModelAdjustments(int64_t now) {
  RuntimeTryLock lock(runtime_mutex);
  if (!lock.owns_lock()) return;
  const auto plan = RequestedStagePlan();
  gpu_comparison::Identity current_identity;
  if (gpu_timers::comparison_settings != nullptr) gpu_timers::comparison_settings(&current_identity);
  for (size_t stage = 0; plan.valid && stage < stage_telemetry.size(); ++stage) {
    const gpu_timers::Stats* latest = nullptr;
    for (const auto* completed : {&gpu_timers::execution_stats[stage], &gpu_timers::stage_stats[stage],
             &gpu_timers::completed_stats[stage]}) {
      if (!CurrentGpuSample(*completed, now, &current_identity)
          || gpu_timers::StageIndex(completed->path) != stage) continue;
      if (latest == nullptr || completed->sequence > latest->sequence) latest = completed;
    }
    if (latest == nullptr) continue;
    for (const auto& pass : latest->passes) {
      if (pass.state != gpu_timers::SampleState::VALID || pass.id >= plan.pass_count
          || static_cast<size_t>(plan.effective[pass.id]) != stage
          || pass.width == 0 || pass.height == 0) continue;
      const uint32_t requested = (pass.id == 0 || pass_preset[pass.id - 1].load() == 0
          ? preset.load() : pass_preset[pass.id - 1].load());
      NotifyModelRequestAdjustment(nr_model::PresetName(requested), nr_model::PresetName(pass.model), pass.id);
    }
  }
}

#if defined(IMGUI_ENABLE_TEST_ENGINE)
inline void (*monitor_snapshot_before_lock)() = nullptr;
#endif

inline double MonitorSdkOutputEstimate(const output_framerate::Snapshot& rate) {
  using output_framerate::Source;
  if (!rate.available || (rate.source != Source::XEFG_STATUS && rate.source != Source::NATIVE_STATE)
      || !std::isfinite(rate.fps) || rate.fps <= 0.) return 0.;
  return rate.fps;
}

inline ui::MonitorOutputRates ReadIndependentMonitorRates(const output_framerate::PresenterCadence& cadence, int64_t now) {
  return {.displayed = cadence.displayed.Read(now), .submitted = cadence.submitted.Read(now),
          .accepted_multiplier = cadence.accepted.Read(now), .independent_attached = true};
}

inline const MonitorSnapshot& RefreshMonitorSnapshot(bool need_monitor,
    const std::optional<fg::xefg::StatusSnapshot>* observed_xefg = nullptr, bool read_display_intervals = false) {
  auto& cached = monitor_snapshot;
  auto now = SteadyNowNs();
  auto& cadence = monitor_cadence;
  const auto owner = monitor_runtime.load();
  const auto epoch = monitor_history_epoch.load();
  const auto& frame = cadence.selected;
  const bool frame_current = frame.valid && now >= frame.time_ns
      && now - frame.time_ns <= ui::frame_metrics::Stream::STALE_NS
      && frame.identity.runtime == reinterpret_cast<uint64_t>(owner)
      && frame.identity.epoch == epoch
      && frame.identity.configuration == configuration_generation.load();
  cached.frame = frame;
  cached.frame.valid = frame_current;
  const auto matched_output = (cadence.owner == owner && cadence.epoch == epoch
      ? cadence.output : output_framerate::OutputIdentity{});
  const auto output_rate = output_framerate::Read(matched_output, now);
  const auto& output = output_rate.output;
  const bool adaptive_sizing = nr_adaptive_enabled.load();
  std::array<uint64_t, 3> adaptive_sources{};
  if (adaptive_sizing && output) {
    for (size_t stage = 0; stage < adaptive_sources.size(); ++stage) {
      adaptive_sources[stage] = CopyAdaptiveStatus(output, static_cast<stage_plan::Stage>(stage), now)
          .display_source_generation;
    }
  }
  ui::MonitorOutputRates output_rates{.sdk_estimate = MonitorSdkOutputEstimate(output_rate)};
  std::optional<vk::PresentDlaaReceipt> vulkan_dlaa;
  output_framerate::OutputIdentity headline_output;
  uint64_t headline_generation = 0;
  const bool fg_requested = independent_fg_enabled.load(std::memory_order_relaxed) != 0;
  const bool dlaa_requested = need_monitor && EffectiveNativeDlaaEnabled();
  const auto vfg_confirmed = [&] {
    const auto& vfg = cadence.vfg;
    return vfg.multiplier > 0 && vfg.observed_ns > 0 && now >= vfg.observed_ns
        && now - vfg.observed_ns <= output_framerate::PresenterCadence::STALE_NS;
  };
  const auto independent_registration = (output.view == 0 ? output : cadence.output_registration);
  if (!output || !independent_registration || cadence.independent_registration != independent_registration
      || cadence.independent_rates.output != output) {
    cadence.ClearIndependentOutput();
  }
  if (owner != nullptr) {
    const auto* device = owner->get_device();
    if (device != nullptr && device->get_api() == reshade::api::device_api::vulkan && owner->get_back_buffer_count() != 0) {
      const auto observation = vk::ReadPresentOutputReceipt(reinterpret_cast<VkDevice>(device->get_native()),
          reinterpret_cast<VkImage>(owner->get_current_back_buffer().handle));
      if (observation.independent_attached && (observation.mfg ? EffectiveIndependentFgEnabled() : EstimatedIndependentFgEnabled())) {
        output_rates = {.submitted = observation.submitted_fps, .accepted_multiplier = observation.accepted_multiplier,
                        .independent_attached = true};
      }
      output_rates.accepted_output_owner = observation.accepted_output_owner;
      output_rates.accepted_output_fps = observation.accepted_output_fps;
      headline_output = observation.accepted_output_identity;
      if (dlaa_requested) vulkan_dlaa = observation.dlaa;
    } else if (independent_registration) {
      {
        RuntimeTryLock lock(runtime_mutex);
        if (lock.owns_lock()) {
          const auto stream = present_streams.find(reinterpret_cast<const void*>(independent_registration.swapchain));
          if (stream != present_streams.end() && stream->second.application_output == output && stream->second.temporal_fg_owner) {
            cadence.independent_rates = {.output = output, .cadence = stream->second.temporal_fg_cadence, .read_ns = now};
            cadence.independent_registration = independent_registration;
            if (cadence.independent_frontend != stream->second.temporal_registered_frontend) {
              cadence.headline_rate.reset();
            }
            cadence.independent_frontend = stream->second.temporal_registered_frontend;
            const auto& actual = stream->second.temporal_fg_ui;
            const bool dlss_mfg = actual.owner == ui::independent_fg_panel::Owner::NEXUS_DLSS_MFG;
            const bool vfg_streamline = actual.UsesVfgStreamline();
            cadence.independent_xefg = (dlss_mfg && !vfg_streamline) || actual.owner == ui::independent_fg_panel::Owner::NEXUS_XEFG;
            cadence.independent_vfg = vfg_streamline || actual.owner == ui::independent_fg_panel::Owner::NEXUS_VFG;
            const auto& vfg = stream->second.temporal_vfg_status;
            const auto vfg_generation = (cadence.independent_vfg && vfg ? vfg->generation : 0);
            if (cadence.vfg.generation != vfg_generation) {
              cadence.headline_rate.reset();
            }
            const bool dynamic_vfg = cadence.independent_vfg && !dlss_mfg && independent_vfg_dynamic.load(std::memory_order_relaxed) != 0;
            const auto multiplier = (vfg_streamline || dynamic_vfg ? actual.vfg_applied_multiplier.value_or(0)
                : vfg_generation != 0 && vfg->availability == temporal_backend::VfgAvailability::READY
                    && vfg->generated_presents != 0 ? vfg->multiplier : 0);
            cadence.vfg = {vfg_generation, stream->second.temporal_fg_status_ns, multiplier};
            const bool dynamic_xefg = fg_requested && cadence.independent_xefg && !dlss_mfg
                && independent_xefg_dynamic.load(std::memory_order_relaxed) != 0;
            const auto& facts = stream->second.temporal_xefg_ui;
            const bool confirms_groups = cadence.independent_xefg && !dlss_mfg && facts && facts->live_rate;
            cadence.xefg = {.dynamic = dynamic_xefg,
                .confirms_groups = confirms_groups,
                .multiplier = confirms_groups ? facts->delivered_multiplier : (dynamic_xefg && facts ? facts->dynamic.applied : 0u),
                .base_only = confirms_groups ? facts->delivered_multiplier == 1 : (dynamic_xefg && facts && facts->dynamic.BaseOnly()),
                .streamline_hosted = dlss_mfg || (cadence.independent_xefg && facts && facts->streamline_hosted)};
            if (need_monitor && fg_requested && cadence.independent_xefg && cadence.independent_frontend != 0) {
              const auto actual_owner = (dlss_mfg && actual.dlss && actual.dlss->model == 0
                  ? actual.generation_scheduled ? temporal_backend::PacingOwner::STREAMLINE : temporal_backend::PacingOwner::UNCONFIRMED
                  : dynamic_xefg
                  ? facts && cadence.xefg.multiplier >= 2 ? facts->dynamic.first_owner : temporal_backend::PacingOwner::UNCONFIRMED
                  : facts ? facts->pacing_owner : temporal_backend::PacingOwner::UNCONFIRMED);
              cadence.SamplePacingOwner(cadence.independent_frontend, stream->second.temporal_fg_cadence.application_generation,
                  stream->second.temporal_fg_pacing_reset, actual_owner, now);
            } else if (need_monitor && fg_requested && cadence.independent_vfg && cadence.independent_frontend != 0) {
              cadence.SamplePacingOwner(cadence.independent_frontend, stream->second.temporal_fg_cadence.application_generation,
                  stream->second.temporal_fg_pacing_reset,
                  vfg_confirmed() && cadence.vfg.multiplier > 1 && stream->second.temporal_vfg_pacing.generation == vfg_generation
                      ? stream->second.temporal_vfg_pacing.owner : temporal_backend::PacingOwner::UNCONFIRMED, now);
            }
          } else {
            cadence.ClearIndependentOutput();
          }
        }
      }
      // A busy runtime is not a transfer of ownership. The frontend publication
      // independently expires its measurement; retain the selected identity only.
      if ((cadence.independent_vfg || cadence.xefg.dynamic || cadence.xefg.confirms_groups) && !fg_requested) {
        cadence.ClearIndependentOutput();
      }
      if (cadence.independent_frontend != 0 && cadence.independent_rates.output == output) {
        const auto* native = &cadence.independent_rates.cadence;
        output_rates = ReadIndependentMonitorRates(*native, now);
        if (cadence.independent_vfg) {
          // Async intake and physical submission advance independently. The configured
          // mode is confirmed by the presenter's first successful I in this generation.
          output_rates.accepted_multiplier = 0.;
          if (vfg_confirmed()) {
            output_rates.vfg_applied_multiplier = cadence.vfg.multiplier;
          }
        } else if (cadence.xefg.dynamic || cadence.xefg.confirms_groups) {
          output_rates.accepted_multiplier = 0.;
          if (cadence.xefg.multiplier >= 2) {
            output_rates.xefg_applied_multiplier = cadence.xefg.multiplier;
          }
          output_rates.xefg_base_only = cadence.xefg.base_only;
        }
        output_rates.accepted_output_owner = true;
        headline_output = output;
        headline_generation = native->application_generation;
        std::shared_ptr<temporal_backend::client::Module> module;
        {
          std::shared_lock lock(temporal_backend::client::modules.mutex);
          module = temporal_backend::client::modules.current;
        }
        double rate = 0.;
        // This reads an owner publication, not the SDK or swapchain.
        if (module != nullptr && module->accepted_output_dxgi != nullptr
            && module->accepted_output_dxgi(reinterpret_cast<IDXGISwapChain4*>(cadence.independent_frontend),
                nullptr, native->application_generation, false, &rate)) {
          output_rates.accepted_output_fps = rate;
        }
        // A Streamline group has no per-picture mapping to the proxy's DXGI display timestamps.
        if (read_display_intervals && (cadence.independent_xefg || cadence.independent_vfg)
            && !cadence.xefg.streamline_hosted) {
          output_framerate::DisplayIntervals intervals{};
          if (module != nullptr && module->read_display_intervals_dxgi != nullptr) {
            module->read_display_intervals_dxgi(reinterpret_cast<IDXGISwapChain4*>(cadence.independent_frontend),
                static_cast<HWND>(owner->get_hwnd()), native->application_generation, &intervals);
          }
          output_rates.displayed_intervals = intervals;
        }
      }
    }
  }
  if (!need_monitor || !fg_requested || (!cadence.independent_xefg && !cadence.independent_vfg)
      || cadence.independent_frontend == 0) {
    cadence.pacing = {};
  }
  std::optional<temporal_backend::PacingOwner> pacing_owner;
  if (cadence.pacing.frontend != 0) {
    pacing_owner = cadence.pacing.owner;
  }
  monitor_cadence.FormatHeadlineRate(output_rate, cached.frame, output_rates.accepted_output_fps,
      output_rates.accepted_output_owner, headline_output, headline_generation, now);
  if (!frame_current && monitor_history.active && monitor_requested.load()) {
    monitor_history.values.Add(ui::MonitorMetric::INTERVAL, now, 0.f, false);
    if (!MonitorCadence::HasGameBaseRate(output_rate)) {
      monitor_history.values.Add(ui::MonitorMetric::FPS, now, 0.f, false);
    }
  }
  const auto& previous_rates = cached.monitor.output_rates;
  const bool display_measurement_changed = previous_rates.accepted_output_fps.has_value() != output_rates.accepted_output_fps.has_value()
      || previous_rates.accepted_output_owner != output_rates.accepted_output_owner
      || previous_rates.independent_attached != output_rates.independent_attached
      || previous_rates.vfg_applied_multiplier != output_rates.vfg_applied_multiplier
      || previous_rates.xefg_applied_multiplier != output_rates.xefg_applied_multiplier
      || previous_rates.xefg_base_only != output_rates.xefg_base_only
      || (previous_rates.accepted_multiplier > 0.) != (output_rates.accepted_multiplier > 0.);
  const auto refresh_cadence = [&] {
    cached.summary.fps = cached.monitor.summary.fps = monitor_cadence.text;
    cached.summary.fps_label = cached.monitor.summary.fps_label = monitor_cadence.fps_label;
    cached.summary.fps_tip = cached.monitor.summary.fps_tip = monitor_cadence.fps_tip;
    cached.card.frame_ms = cached.monitor.card.frame_ms = (frame_current ? frame.interval_ms : 0.f);
    cached.monitor.output_rates = output_rates;
    cached.monitor.fg_pacing_owner = pacing_owner;
  };
  const auto summarize_fg = [&](ui::StatusSummaryFields* summary,
                                const std::optional<temporal_backend::WindowResult>& independent_fg) {
    summary->fg = "—";
    char multiplier[96]{};
    char multiplier_detail[96]{};
    const bool independent = output_rates.independent_attached;
    const bool native_off = !independent && (output_rate.fg_off || output_rate.native_mode == 0u);
    const double observed_multiplier = (independent ? output_rates.accepted_multiplier : output_rate.observed_multiplier);
    if (native_off || (independent && independent_fg == temporal_backend::WindowResult::DISABLED)) {
      summary->fg = ui::Tr("Not enabled");
    } else if (output_rates.vfg_applied_multiplier || output_rates.xefg_applied_multiplier) {
      const auto applied = output_rates.vfg_applied_multiplier.value_or(output_rates.xefg_applied_multiplier.value_or(0u));
      std::snprintf(multiplier, sizeof(multiplier), "%ux", applied);
    } else if (observed_multiplier > 0.) {
      std::snprintf(multiplier_detail, sizeof(multiplier_detail), ui::Tr("Observed ~%.1fx"), observed_multiplier);
      const double rounded = std::round(observed_multiplier);
      if (std::abs(observed_multiplier - rounded) < .05) {
        std::snprintf(multiplier, sizeof(multiplier), "%.0fx", rounded);
      } else {
        std::snprintf(multiplier, sizeof(multiplier), "%.1fx", observed_multiplier);
      }
    } else if (output_rate.dynamic && !independent) {
      summary->fg = ui::Tr("Dynamic");
    } else if (!independent && output_rate.declared_multiplier > 1) {
      std::snprintf(multiplier, sizeof(multiplier), "%ux", output_rate.declared_multiplier);
      std::snprintf(multiplier_detail, sizeof(multiplier_detail), ui::Tr("Declared %ux"), output_rate.declared_multiplier);
    } else if (!independent && output_rate.requested_multiplier > 1) {
      std::snprintf(multiplier, sizeof(multiplier), "%ux", output_rate.requested_multiplier);
      std::snprintf(multiplier_detail, sizeof(multiplier_detail), ui::Tr("Requested %ux"), output_rate.requested_multiplier);
    }
    if (multiplier[0] != 0) summary->fg = multiplier;
    summary->fg_tip = ui::Tr(independent ? "Submitted FPS" : output_framerate::SourceText(output_rate.source));
    if (output_rates.vfg_applied_multiplier || output_rates.xefg_applied_multiplier) {
      summary->fg_tip = std::string(ui::Tr("FG multiplier"))
          + "\n" + ui::Tr("Physically accepted FPS") + ": "
          + (cadence.text.empty() ? ui::Tr("Pending confirmation") : cadence.text);
    }
    if (multiplier_detail[0] != 0) summary->fg_tip += std::string("\n") + multiplier_detail;
    if (output_rates.xefg_base_only && independent_fg != temporal_backend::WindowResult::DISABLED) {
      summary->fg = ui::Tr("Base frames only");
    } else if (independent && multiplier[0] == 0) {
      if (independent_fg != temporal_backend::WindowResult::DISABLED) {
        summary->fg = ui::Tr("Pending confirmation");
      }
      summary->fg_tip = ui::Tr(independent_fg && *independent_fg != temporal_backend::WindowResult::READY
          ? IndependentFgStatusText(*independent_fg) : "FG output rate is unknown");
    } else if (!independent && fg_requested && !native_off && !output_rate.dynamic && multiplier[0] == 0) {
      summary->fg = ui::Tr("Pending confirmation");
      summary->fg_tip = std::string(ui::Tr("Independent frame generation")) + "\n" + ui::Tr("FG output rate is unknown");
    }
  };
  refresh_cadence();
  const auto key = MonitorSnapshotKey(output);
  const auto xefg = (observed_xefg != nullptr ? *observed_xefg : ReadSelectedXefgStatus());
  // Entering a proven next frame does not invalidate the already checked
  // delivery. A new epoch, an actual refusal, or losing continuity still does.
  auto card_status = xefg;
  if (card_status && card_status->continuing_submission) {
    card_status->recording = false;
  }
  const bool changed = key != cached.key || cached.output != output || cached.adaptive_sources != adaptive_sources
      || cached.xefg_status != card_status;
  const bool edit_reuse_changed = need_monitor && cached.edit_reuse_revision
      != present_edit_reuse_monitor_revision.load(std::memory_order_acquire);
  if (!changed && !display_measurement_changed && !edit_reuse_changed && (!need_monitor || cached.complete)
      && now <= cached.valid_until_ns && now >= cached.attempted_ns
      && now - cached.attempted_ns < kMonitorRefreshNs) return cached;
  if (changed || now > cached.valid_until_ns
      || (cached.sampled_ns != 0 && now - cached.sampled_ns > ui::RecentHealthWindow::kStaleNs)) {
    InvalidateMonitorDisplay(xefg);
    if (cached.output != output) {
      monitor_history.latest = {};
      monitor_history.contracts = {};
      monitor_history.summed = {};
      monitor_history.reset_cursor = true;
      monitor_history.values.ClearCadence();
      monitor_history.values.ClearGpu();
    }
    refresh_cadence();
  }
  cached.key = key;
  cached.output = output;
  cached.xefg_status = card_status;
  cached.adaptive_sources = adaptive_sources;
  cached.attempted_ns = now;
#if defined(IMGUI_ENABLE_TEST_ENGINE)
  if (monitor_snapshot_before_lock != nullptr) {
    monitor_snapshot_before_lock();
  }
#endif
  RuntimeTryLock lock(runtime_mutex);
  if (!lock.owns_lock()) {
    if (!output_rates.independent_attached || cadence.independent_vfg) {
      // Scoped SDK status or the sampled VFG receipt is available without this lock.
      summarize_fg(&cached.summary, std::nullopt);
      cached.monitor.summary.fg = cached.summary.fg;
      cached.monitor.summary.fg_tip = cached.summary.fg_tip;
    }
    if (edit_reuse_changed) {
      cached.monitor.current_conclusion.clear();
      cached.monitor.edit_reuse_effective.clear();
      cached.monitor.edit_reuse_reason.clear();
    }
    ++cached.deferred;
    return cached;
  }
  if (need_monitor) {
    cached.edit_reuse_revision = present_edit_reuse_monitor_revision.load(std::memory_order_relaxed);
  }
  now = SteadyNowNs();
  cached.attempted_ns = now;
  if (monitor_history.reset_cursor) {
    monitor_history.consumed = gpu_timers::monitor_events.published;
    monitor_history.reset_cursor = false;
  }
  const auto session_inputs = CollectCardInputs(ComputeNrVerdict(CollectFunnelInputs(xefg)), now, xefg);
  const auto health_mask = health_active_mask.load();
  const auto plan = RequestedStagePlan();
  const auto queried = need_monitor ? QueryConfigurationCapability() : capability::Result{};
  auto timings = std::array{gpu_timers::stage_stats[0], gpu_timers::stage_stats[1], gpu_timers::stage_stats[2]};
  auto proofs = std::array{gpu_timers::execution_stats[0], gpu_timers::execution_stats[1], gpu_timers::execution_stats[2]};
  std::array<gpu_timers::Stats, 3> completions;
  {
    std::shared_lock observation_lock(card_observation.mutex);
    completions = card_observation.completions;
  }
  gpu_comparison::Identity current_identity;
  if (gpu_timers::comparison_settings != nullptr) gpu_timers::comparison_settings(&current_identity);
  const bool vulkan_sr_owner = (need_monitor && owner != nullptr && cadence.owner == owner
      && cadence.epoch == epoch && stage_source_api.load() == capability::Api::VULKAN
      && owner->get_device() == vk::game_api_device.load()
      && nr_foveated_enabled.load(std::memory_order_relaxed));
  bool vulkan_spatial_current = false;
  if (vulkan_sr_owner) {
    vk::spatial_monitor.Poll(now);
    const auto& sample = vk::spatial_monitor.completed;
    const auto& identity = sample.identity;
    const auto& facts = vk::configuration_facts;
    const auto upside = plan.At(stage_plan::Stage::UPSCALED);
    vulkan_spatial_current = FreshGpuSample(sample, now) && upside.count == 1 && upside.begin == sample.passes[0].id
        && identity.source_generation == facts.source_generation && facts.source_generation != 0
        && identity.configuration_generation == current_identity.configuration_generation
        && identity.device_session == gpu_timers::device_session && identity.config_epoch == current_identity.config_epoch
        && identity.settings_hash == current_identity.settings_hash && identity.resolution_hash == current_identity.resolution_hash
        && identity.route == current_identity.route && identity.fg == current_identity.fg;
    if (vulkan_spatial_current) {
      constexpr auto after = static_cast<size_t>(stage_plan::Stage::UPSCALED);
      proofs[after] = sample;
      if (sample.total_us != 0) timings[after] = sample;
    }
  }
  std::array<bool, 3> timing_current{}, proof_current{}, completion_fallback{};
  bool video_completion = false;
  std::array<const gpu_timers::Stats*, 3> adaptive_completions{};
  for (size_t stage = 0; stage < timings.size(); ++stage) {
    const auto group = plan.At(static_cast<stage_plan::Stage>(stage));
    timing_current[stage] = CurrentSelectedMonitorSample(timings[stage], group, output, now, current_identity);
    proof_current[stage] = CurrentSelectedMonitorSample(proofs[stage], group, output, now, current_identity);
    if (!proof_current[stage] && group.stage == stage_plan::Stage::PRESENT) {
      video_completion = ReadVideoCompletion(group, output, now, current_identity, &proofs[stage]);
      proof_current[stage] = video_completion;
    }
    if (vulkan_sr_owner && group.stage == stage_plan::Stage::UPSCALED) {
      // Vulkan has a proved NR device/stage, not a DXGI output generation.
      proof_current[stage] = vulkan_spatial_current;
      timing_current[stage] = vulkan_spatial_current && proofs[stage].total_us != 0;
    }
    // A newer completion can prove a different working contract while an
    // older timed recording is still fresh. Do not attach its cost to that size.
    if (timing_current[stage] && proof_current[stage] && proofs[stage].sequence > timings[stage].sequence) {
      for (size_t pass = 0; pass < timings[stage].passes.size(); ++pass) {
        const auto& timed = timings[stage].passes[pass];
        const auto& completed = proofs[stage].passes[pass];
        timing_current[stage] &= timed.id == completed.id && timed.model == completed.model
            && timed.width == completed.width && timed.height == completed.height
            && timed.output_width == completed.output_width && timed.output_height == completed.output_height
            && timed.state == completed.state && timed.look_measured == completed.look_measured
            && timed.spatial == completed.spatial;
      }
    }
    completion_fallback[stage] = !timing_current[stage] && !proof_current[stage]
        && CurrentSelectedMonitorSample(completions[stage], group, output, now, current_identity);
    if (!adaptive_sizing || !output || group.count == 0) continue;
    // The publisher can change while the monitor waits for the runtime lock.
    cached.adaptive_sources[stage] = CopyAdaptiveStatus(output, group.stage, now).display_source_generation;
    const AdaptiveCompletionKey scope_key{output.generation, cached.adaptive_sources[stage]};
    const auto& scopes = adaptive_completion_scopes[stage];
    if (const auto it = scopes.find(scope_key); it != scopes.end()
        && CurrentCompletedGroup(it->second.retained, group, now, nullptr, &scope_key)) {
      adaptive_completions[stage] = &it->second.retained;
    }
  }
  std::array<PassResolutionSettings, kMaxNrPasses> resolutions;
  std::array<uint32_t, kMaxNrPasses> models{};
  std::array<uint32_t, kMaxNrPasses> resolved_models{};
  for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
    resolutions[pass] = CurrentPassResolution(pass);
    models[pass] = pass == 0 || pass_preset[pass - 1].load() == 0 ? preset.load() : pass_preset[pass - 1].load();
    resolved_models[pass] = nr_model::ResolvePreset(models[pass], 0, direct_runtime_requirements.dual_models);
  }
  if (monitor_history.active && monitor_requested.load()) {
    auto& history = monitor_history;
    auto& events = gpu_timers::monitor_events;
    if (history.needs_baseline || history.session != gpu_timers::device_session) {
      if (history.session != UINT64_MAX && history.session != gpu_timers::device_session) {
        history.values.BeginSegment();
      }
      history.values.ClearGpu();
      history.latest = {};
      history.contracts = {};
      history.summed = {};
      history.consumed = events.published;
      history.session = gpu_timers::device_session;
      history.needs_baseline = false;
    }
    if (events.published < history.consumed || events.published - history.consumed > events.CAPACITY) {
      history.values.BeginSegment();
      history.values.ClearGpu();
      history.latest = {};
      history.contracts = {};
      history.summed = {};
      history.consumed = (events.published > events.CAPACITY ? events.published - events.CAPACITY : 0);
    }
    for (; history.consumed < events.published; ++history.consumed) {
      const auto& event = events.samples[history.consumed % events.CAPACITY];
      const size_t stage = gpu_timers::StageIndex(event.path);
      const auto group = plan.At(static_cast<stage_plan::Stage>(stage));
      if (group.count == 0) continue;
      const bool current = output && event.identity.display_output_generation == output.generation
            && CurrentGpuSample(event, now, &current_identity);
      const auto& previous = history.contracts[stage];
      bool same_contract = previous.sequence == 0 || (previous.identity == event.identity
          && previous.queue == event.queue && previous.width == event.width && previous.height == event.height);
      for (size_t pass = 0; pass < event.passes.size() && same_contract && previous.sequence != 0; ++pass) {
        const auto& a = previous.passes[pass];
        const auto& b = event.passes[pass];
        same_contract = a.id == b.id && a.model == b.model && a.width == b.width && a.height == b.height
            && a.output_width == b.output_width && a.output_height == b.output_height
            && a.look_measured == b.look_measured && a.spatial == b.spatial;
      }
      if (current && !same_contract) {
        history.values.BeginSegment();
        history.latest = {};
        history.contracts = {};
        history.summed = {};
      }
      // Rejected events invalidate the latest measurement and leave a gap;
      // their absent queue/dimensions cannot replace a known valid contract.
      if (current) history.contracts[stage] = event;
      history.latest[stage] = event;
      for (uint32_t local = 0; local < group.count; ++local) {
        const auto id = group.begin + local;
        const auto& pass = event.passes[local];
        history.values.Add(static_cast<ui::MonitorMetric>(static_cast<unsigned>(ui::MonitorMetric::PASS_1) + id),
            event.measured_ns, pass.total_us / 1000.f, current && pass.id == id
                && pass.model == resolved_models[id] && pass.state == gpu_timers::SampleState::VALID
                && pass.width != 0 && pass.height != 0 && pass.output_width != 0 && pass.output_height != 0);
      }
      std::array<bool, 3> raw_current{};
      bool all_new = true;
      for (uint32_t index = 0; index < plan.group_count; ++index) {
        const auto required = static_cast<size_t>(plan.groups[index].stage);
        raw_current[required] = output && history.latest[required].identity.display_output_generation == output.generation
            && CurrentGpuSample(history.latest[required], now, &current_identity);
        all_new &= history.latest[required].sequence > history.summed[required];
      }
      const auto raw_total = SummarizeMonitorGpu(plan, history.latest, raw_current, resolved_models);
      if (raw_total.valid && all_new) {
        history.values.Add(ui::MonitorMetric::GPU, event.measured_ns, raw_total.milliseconds, true, raw_total.reference);
        for (size_t index = 0; index < history.latest.size(); ++index) history.summed[index] = history.latest[index].sequence;
      } else if (!raw_total.valid) {
        history.values.Add(ui::MonitorMetric::GPU, event.measured_ns, 0.f, false);
      }
    }
    // Expiry marks a gap once. A UI cache read never appends a measurement.
    for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
      const auto stage = static_cast<size_t>(plan.effective[pass]);
      if (!CurrentGpuSample(history.latest[stage], now, &current_identity)) {
        history.values.Add(static_cast<ui::MonitorMetric>(static_cast<unsigned>(ui::MonitorMetric::PASS_1) + pass), now, 0.f, false);
        history.values.Add(ui::MonitorMetric::GPU, now, 0.f, false);
      }
    }
  }
  const auto current_execution = [&](size_t stage) -> const gpu_timers::Stats* {
    if (adaptive_sizing && adaptive_completions[stage] != nullptr) return adaptive_completions[stage];
    if (proof_current[stage] && (!timing_current[stage] || proofs[stage].sequence > timings[stage].sequence)) {
      return &proofs[stage];
    }
    if (timing_current[stage]) return &timings[stage];
    if (completion_fallback[stage]) return &completions[stage];
    return nullptr;
  };
  const auto& present_group = plan.At(stage_plan::Stage::PRESENT);
  const auto delivery = (plan.valid ? ReadSelectedMonitorDelivery(output, present_group, now) : MonitorDelivery{});
  const gpu_timers::Stats* first_execution = nullptr;
  bool all_groups_executed = plan.valid && plan.group_count != 0;
  for (uint32_t index = 0; index < plan.group_count; ++index) {
    const auto& group = plan.groups[index];
    const auto* found = current_execution(static_cast<size_t>(group.stage));
    if (index == 0) first_execution = found;
    all_groups_executed &= (found != nullptr);
  }
  const auto inputs = ProjectSelectedCardInputs(session_inputs, present_group.count != 0,
      (all_groups_executed || present_group.count != 0 ? first_execution : nullptr), delivery, output_rate, xefg);
  const auto& verdict = inputs.verdict;
  const auto independent_fg = (fg_requested ? ReadIndependentDxgiStatus(output, now) : std::nullopt);
  auto card = ui::ComputeStatusCard(inputs);
  if (!xefg && present_group.count != 0 && current_execution(static_cast<size_t>(stage_plan::Stage::PRESENT)) != nullptr
      && delivery.consumer == MonitorConsumer::NONE && inputs.verdict.state == NrState::kNotEngaged) {
    ui::card_internal::Set(card, ui::CardId::kStarting, ui::CardTone::kIdle, ui::CardGlyph::kWaiting,
        "GPU complete: single submission", "Pending confirmation");
  }
  lock.unlock();

  card.observed_fg_route = (inputs.present_before_fg ? ui::FgRoute::kBeforeFg : ui::FgRoute::kUnknown);
  ui_fg_route.route = card.observed_fg_route;
  card.fg_declared = output_framerate::IsCurrentOutput(output)
      && (fg::xefg::Enabled(output) || output_framerate::NativeMode(output).value_or(0) != 0);
  unsigned warnings = card.tone == ui::CardTone::kWarn || card.tone == ui::CardTone::kBad ? 1u : 0u;
  for (size_t issue = 0; issue < health::kRowCount; ++issue) {
    warnings += ((health_mask >> issue) & 1u) != 0 && health::kRows[issue].tone == health::Tone::kWarn;
  }
  warnings += streamline_hooks_enabled.load() && hooks_enabled.load();
  warnings += card.present_gaps != 0;
  std::string execution;
  for (size_t stage = 0; stage < timings.size(); ++stage) {
    if (current_execution(stage) == nullptr) continue;
    if (!execution.empty()) execution += " + ";
    execution += ui::StageDisplayName(static_cast<stage_plan::Stage>(stage));
  }
  if (execution.empty()) execution = ui::Tr("Execution stage pending confirmation");
  // Independent stage windows support a reference work sum, never a shared
  // execution-cycle latency. Keep that distinction out of the legacy FPS estimate.
  card.nr_gpu_ms = card.nr_present_ms = 0.f;
  card.frame_ms = (frame_current ? frame.interval_ms : 0.f);
  const auto gpu_total = SummarizeMonitorGpu(plan, timings, timing_current, resolved_models);
  if (gpu_total.valid && !gpu_total.reference) card.nr_gpu_ms = gpu_total.milliseconds;
  ui::StatusSummaryFields summary;
  summary.fps = monitor_cadence.text;
  summary.fps_label = monitor_cadence.fps_label;
  summary.fps_tip = monitor_cadence.fps_tip;
  summary.stage = execution;
  summarize_fg(&summary, independent_fg);
  summary.gpu_reference = gpu_total.reference;
  if (gpu_total.reference) {
    summary.gpu_tip = "Reference sum of recent stage GPU times, including each stage's shared work once. Not same-frame or FG end-to-end latency.";
  } else if (gpu_total.incompatible) {
    summary.gpu_tip = "Stage measurements use different queues or conditions. See per-pass GPU times.";
  } else if (gpu_total.missing_stages != 0) {
    summary.gpu_tip = "Some stages have no current GPU measurement. See per-pass GPU times.";
  }
  if (gpu_total.valid) {
    char cost[64];
    std::snprintf(cost, sizeof(cost), "%.1fms", gpu_total.milliseconds);
    summary.gpu = cost;
  }
  summary.resolution = ui::Tr("Pending confirmation");
  summary.resolution_tip = ui::Tr("No current completed sample");
  ui::MonitorInputs monitor{.card = card, .now_ns = now, .output_rates = output_rates, .fg_pacing_owner = pacing_owner};
  monitor.summary = summary;
  if (dlaa_requested) {
    const auto selected = std::ranges::find_if(present_streams, [&](const auto& entry) {
      return output && entry.second.application_output == output;
    });
    const char* status = "No DLAA color input on this output";
    if (vulkan_dlaa.has_value()) {
      const auto& dlaa = *vulkan_dlaa;
      const std::string_view reason = (dlaa.status.reason != nullptr ? dlaa.status.reason : "");
      if (dlaa.accepted_ns > 0 && now >= dlaa.accepted_ns && now - dlaa.accepted_ns <= ui::RecentHealthWindow::kStaleNs) {
        status = (dlaa.experimental_jitter ? "Active (experimental)" : "Active");
      } else if (reason == "vulkan_dlaa_device_restart_required" || reason == "vulkan_dlaa_requires_device_restart") {
        status = "Restart the game.";
      } else if (reason == "official_vulkan_sr_unavailable") {
        status = "Official DLSS Super Resolution runtime unavailable";
      } else if (reason == "current_guides_not_ready") {
        status = "Waiting for motion and depth";
      } else if (dlaa.status.result == native_dlaa::ResultVk::BUSY || dlaa.status.result == native_dlaa::ResultVk::READY) {
        status = "Pending confirmation";
      }
    } else if (selected != present_streams.end()) {
      const auto& dlaa = selected->second.dlaa;
      if (dlaa.accepted && now >= dlaa.accepted_ns && now - dlaa.accepted_ns <= ui::RecentHealthWindow::kStaleNs) {
        status = (dlaa.experimental_jitter ? "Active (experimental)" : "Active");
      } else if (dlaa.status.reason != nullptr && std::string_view(dlaa.status.reason) == "official_sr_unavailable") {
        status = "Official DLSS Super Resolution runtime unavailable";
      } else if (dlaa.status.reason != nullptr && std::string_view(dlaa.status.reason) == "current_guides_not_ready") {
        status = "Waiting for motion and depth";
      } else if (dlaa.status.result == native_dlaa::Result::BUSY || dlaa.status.result == native_dlaa::Result::READY) {
        status = "Pending confirmation";
      }
    }
    monitor.dlaa = ui::Tr(status);
  }
  if (need_monitor) {
    if (edit_reuse_enabled.load()) {
      MonitorEditReuseResult observed;
      auto* const runtime = monitor_runtime.load();
      if (enabled.load() && runtime != nullptr && plan.valid && plan.group_count == 1
          && (runtime->get_device()->get_api() == reshade::api::device_api::d3d12
              || runtime->get_device()->get_api() == reshade::api::device_api::d3d11)
          && runtime->get_back_buffer_count() != 0) {
        const auto stage = plan.groups[0].stage;
        auto* const api_device = runtime->get_device();
        const auto device = renodx::utils::directx::NativeIdentity(reinterpret_cast<IUnknown*>(api_device->get_native()));
        const auto geometry = api_device->get_resource_desc(runtime->get_back_buffer(0)).texture;
        std::vector<const void*> buffers;
        if (stage == stage_plan::Stage::PRESENT) {
          const auto count = runtime->get_back_buffer_count();
          buffers.reserve(count);
          for (uint32_t index = 0; index < count; ++index) {
            buffers.push_back(renodx::utils::directx::NativeIdentity(
                reinterpret_cast<IUnknown*>(runtime->get_back_buffer(index).handle)));
          }
        }
        const auto matches_runtime = [&](const EditReuseMonitorFrame& frame) {
          if (frame.stage != stage || frame.device != device || device == nullptr
              || frame.recorded_ns <= 0 || now < frame.recorded_ns
              || now - frame.recorded_ns > ui::RecentHealthWindow::kStaleNs
              || frame.output_width != geometry.width || frame.output_height != geometry.height) return false;
          if (stage != stage_plan::Stage::PRESENT) return true;
          return frame.surface != nullptr && std::ranges::find(buffers, frame.surface) != buffers.end();
        };
        if (stage == stage_plan::Stage::PRESENT && fg::xefg::OwnsStream()) {
          const fg_service::Stream* selected = nullptr;
          for (const auto& [key, stream] : fg_service::streams) {
            if (key.first || stream.result != fg::Result::SUBMITTED || !matches_runtime(stream.edit_reuse_monitor[0])) continue;
            if (selected != nullptr) {
              selected = nullptr;
              break;
            }
            selected = &stream;
          }
          if (selected != nullptr) observed = ReadDeliveredEditReuse(
              selected->edit_reuse_monitor, selected->epoch, selected->application_frame, stage, now);
        } else if (stage == stage_plan::Stage::PRESENT) {
          if (!native_fg_owns.load()) {
            observed = ReadMonitorPresentEditReuse(device, buffers, now, matches_runtime);
          }
        } else {
          const FeatureState* selected = nullptr;
          for (const auto& [handle, source] : features) {
            if (!EditReuseSourceConfirmed(handle, source) || !matches_runtime(source.edit_reuse_monitor[0])) continue;
            if (selected != nullptr) {
              selected = nullptr;
              break;
            }
            selected = &source;
          }
          if (selected != nullptr) {
            const auto latest = features.find(last_source_plan.source_handle);
            if (last_source_plan.source_released || latest == features.end() || &latest->second != selected
                || selected->source_generation != last_source_plan.source_generation
                || std::ranges::any_of(live_effect_runtimes, [&](auto* other) {
                     return other != runtime && other->get_device()->get_api() == api_device->get_api()
                         && device == renodx::utils::directx::NativeIdentity(
                             reinterpret_cast<IUnknown*>(other->get_device()->get_native()));
                   })) selected = nullptr;
          }
          if (selected != nullptr) observed = ReadDeliveredEditReuse(
              selected->edit_reuse_monitor, selected->source_generation, selected->sr_sequence, stage, now);
        }
      }
      if (observed.rejection != PresentEditReuseRejection::NONE) {
        monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorOriginal);
        monitor.edit_reuse_reason = ui::Tr((observed.rejection == PresentEditReuseRejection::HDR10_SOURCE_UNCONFIRMED
            ? ui::text::kEditReuseMonitorHdr10SourceUnconfirmed : "Could not verify the game frame for x2 edit reuse"));
        if (observed.rejection == PresentEditReuseRejection::HDR10_SOURCE_UNCONFIRMED
            && card.id == ui::CardId::kStreamlineSetting) {
          monitor.current_conclusion.swap(monitor.edit_reuse_reason);
        }
      } else {
        switch (observed.delivery) {
          case EditReuseDelivery::REUSED: monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorActive); break;
          case EditReuseDelivery::PER_FRAME: monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorPerFrame); break;
          case EditReuseDelivery::ORIGINAL: monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorOriginal); break;
          default: monitor.edit_reuse_effective = ui::Tr(ui::text::kEditReuseMonitorWaiting); break;
        }
      }
      switch (observed.reason) {
        case EditReuseBlock::PASSES: monitor.edit_reuse_reason = ui::Tr("x2 is unavailable for this pass configuration."); break;
        case EditReuseBlock::MASK: monitor.edit_reuse_reason = ui::Tr("An external region mask is active."); break;
        case EditReuseBlock::ADAPTIVE: monitor.edit_reuse_reason = ui::Tr("Adaptive resolution owns the current frame."); break;
        case EditReuseBlock::ROUTE: monitor.edit_reuse_reason = ui::Tr("The current delivery path does not support x2."); break;
        case EditReuseBlock::INPUTS: monitor.edit_reuse_reason = ui::Tr("The current inputs are incompatible with x2."); break;
        case EditReuseBlock::GEOMETRY: monitor.edit_reuse_reason = ui::Tr("The current resolution or Look is incompatible with x2."); break;
        case EditReuseBlock::ORDER: monitor.edit_reuse_reason = ui::Tr("The previous frame is not ready for reuse."); break;
        case EditReuseBlock::HISTORY: monitor.edit_reuse_reason = ui::Tr("The edit history is not ready for reuse."); break;
        case EditReuseBlock::NR_FAILED: monitor.edit_reuse_reason = ui::Tr("Neural Rendering failed for this frame."); break;
        case EditReuseBlock::SELECT_ORIGINAL: monitor.edit_reuse_reason = ui::Tr("Could not combine the reused edit with the original pixels."); break;
        case EditReuseBlock::SR_FAILED: monitor.edit_reuse_reason = ui::Tr("The game's super resolution failed for this frame."); break;
        default: break;
      }
    }
    if (inputs.recent) {
      const auto& recent = *inputs.recent;
      monitor.recent = {.available = true, .ready = recent.ready, .partial = recent.partial,
          .eligible = recent.eligible, .injected = recent.injected, .gaps = recent.gaps, .last_sample_ns = recent.last_sample_ns};
    }
    monitor.pass_count = plan.pass_count;
    monitor.gpu_scope = ui::Tr(summary.gpu_tip);
    if (gpu_total.incompatible) monitor.gpu_notice = ui::Tr(summary.gpu_tip);
    if (gpu_total.missing_stages != 0) {
      monitor.gpu_notice = std::string(ui::Tr("GPU timing unavailable")) + ": ";
      bool first = true;
      for (size_t stage = 0; stage < timings.size(); ++stage) {
        if ((gpu_total.missing_stages & (1u << stage)) == 0) continue;
        if (!first) monitor.gpu_notice += ", ";
        monitor.gpu_notice += ui::StageDisplayName(static_cast<stage_plan::Stage>(stage));
        first = false;
      }
      monitor.gpu_scope += std::string("\n") + monitor.gpu_notice;
    }
    monitor.current_limit = queried.CanSubmit() ? ""
        : ui::Tr(queried.configuration.reason == capability::Reason::PLAN_REJECTED
            ? stage_plan::ReasonText(queried.plan_reason) : capability::ReasonText(queried.configuration.reason));
    if (inputs.gap_reason != nullptr) monitor.current_limit += std::string("\n") + ui::Tr(inputs.gap_reason);
    for (size_t issue = 0; issue < health::kRowCount; ++issue) {
      if (((health_mask >> issue) & 1u) != 0 && health::Counted(health::kRows[issue])) {
        monitor.current_limit += std::string("\n") + ui::Tr(health::kRows[issue].title);
        break;
      }
    }
    for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
      auto& row = monitor.passes[pass];
      const auto stage = static_cast<size_t>(plan.effective[pass]);
      row.requested_stage = ui::StageDisplayName(plan.requested[pass]);
      row.effective_stage = plan.valid ? ui::StageDisplayName(plan.effective[pass]) : ui::Tr("Blocked");
      if (!plan.valid || plan.requested[pass] != plan.effective[pass]) {
        row.stage_reason = ui::Tr(stage_plan::ReasonText(plan.reason));
      }
      row.requested_model = nr_model::PresetName(models[pass]);
      const auto resolution = resolutions[pass];
      row.requested_size = resolution.follow_input ? ui::Tr("Follow input")
          : std::to_string(static_cast<int>(std::lround(resolution.scale * 100.f))) + "%";
      if (adaptive_sizing) {
        row.saved_manual_limit = row.requested_size;
        row.requested_size = ui::Tr("Pending confirmation");
      }
      const bool show_spatial = pass == 0 && nr_foveated_enabled.load(std::memory_order_relaxed);
      if (show_spatial) {
        row.spatial_layout = ui::Tr("Pending confirmation");
      }
      row.execution_proof = row.actual_model_proof = ui::Tr("Pending confirmation");
      row.actual_size = ui::Tr("No current completed sample");
      const auto& timing = timings[stage];
      const auto& proof = proofs[stage];
      const auto* completed = timing_current[stage] ? &timing : proof_current[stage] ? &proof : nullptr;
      if (proof_current[stage] && (completed == nullptr || proof.sequence > completed->sequence)) completed = &proof;
      if (completed == nullptr && completion_fallback[stage]) {
        completed = &completions[stage];
      }
      // A split recording proves the two work grids together. A single
      // adaptive stage sample cannot replace it or attest a common cap.
      const bool split_video = video_completion && plan.effective[pass] == stage_plan::Stage::PRESENT;
      if (adaptive_sizing && !split_video && !(vulkan_sr_owner && plan.effective[pass] == stage_plan::Stage::UPSCALED)) {
        completed = adaptive_completions[stage];
      }
      const gpu_timers::PassStats* observed_pass = nullptr;
      if (completed != nullptr) {
        for (const auto& sample : completed->passes) {
          if (sample.id != pass || sample.state != gpu_timers::SampleState::VALID
              || sample.width == 0 || sample.height == 0) continue;
          observed_pass = &sample;
          row.created_model_request = nr_model::PresetName(sample.model);
          row.model_adjustment_reason = ui::Tr(ModelRequestAdjustmentReason(models[pass], sample.model));
          row.execution_proof = ui::Tr("GPU complete: single submission");
          row.execution_confirmed = true;
          if (plan.effective[pass] == stage_plan::Stage::PRESENT && delivery.consumer == MonitorConsumer::NONE) {
            row.execution_proof += std::string("; ") + ui::Tr("Final presentation") + ": " + ui::Tr("Pending confirmation");
          }
          row.actual_size = std::to_string(sample.width) + " x " + std::to_string(sample.height);
          if (completed->width != 0 && completed->height != 0) {
            row.actual_scale = static_cast<float>(sample.width) / completed->width;
            char ratio[32];
            std::snprintf(ratio, sizeof(ratio), "%.0f%%", row.actual_scale * 100.f);
            row.actual_size += std::string(" (") + ratio + ")";
            if (pass == 0) {
              summary.resolution_ratio = ratio;
              const char* reference = ui::text::kResolutionReferenceUpscaled;
              switch (plan.effective[pass]) {
                case stage_plan::Stage::RENDER: reference = ui::text::kResolutionReferenceRender; break;
                case stage_plan::Stage::UPSCALED: break;
                case stage_plan::Stage::PRESENT: reference = ui::text::kResolutionReferencePresent; break;
              }
              summary.resolution_tip = std::string(ui::Tr("Pass")) + " 1\n"
                  + ui::Tr("Actual working resolution") + ": " + row.actual_size + "\n"
                  + ui::Tr(reference) + ": " + std::to_string(completed->width) + " x "
                  + std::to_string(completed->height);
            }
            if (adaptive_sizing && !split_video) {
              // The adaptive controller owns the uniform cap; NR consumes the
              // compact grid. These are distinct measurements of this receipt.
              if (sample.spatial.global_width != 0) {
                std::snprintf(ratio, sizeof(ratio), "%.0f%%",
                             100.f * static_cast<float>(sample.spatial.global_width) / completed->width);
              }
              row.requested_size = ratio;
            }
          }
          if (show_spatial && sample.spatial.layout != gpu_timers::SpatialLayout::NOT_REQUESTED) {
            using gpu_timers::SpatialLayout;
            const auto layout = sample.spatial.layout;
            row.spatial_layout = ui::Tr(layout == SpatialLayout::CENTER ? "Center-prioritized layout" : "Regular layout");
            switch (layout) {
              case SpatialLayout::PATH: row.spatial_reason = ui::Tr("The current NR path or settings require the regular layout."); break;
              case SpatialLayout::GUIDES: row.spatial_reason = ui::Tr("This frame lacks usable motion, depth or sampling position."); break;
              case SpatialLayout::RESOURCE:
              case SpatialLayout::RETRY: row.spatial_reason = ui::Tr("The compact NR model is temporarily unavailable."); break;
              case SpatialLayout::SIZE: row.spatial_reason = ui::Tr("The working size does not shrink with this layout."); break;
              default: break;
            }
          }
          if (pass == 0) {
            summary.resolution = row.actual_size;
          }
        }
      }
      if (timing_current[stage]) {
        for (const auto& sample : timing.passes) {
          if (sample.id != pass || sample.state != gpu_timers::SampleState::VALID
              || sample.model != resolved_models[pass] || sample.width == 0 || sample.height == 0
              || sample.output_width == 0 || sample.output_height == 0) continue;
          char cost[64];
          std::snprintf(cost, sizeof(cost), "%.3f ms", sample.total_us / 1000.f);
          if (show_spatial && observed_pass != nullptr
              && observed_pass->spatial.layout != gpu_timers::SpatialLayout::NOT_REQUESTED
              && observed_pass->spatial == sample.spatial
              && observed_pass->width == sample.width && observed_pass->height == sample.height) {
            char stage_cost[32];
            std::snprintf(stage_cost, sizeof(stage_cost), "%.3f ms", timing.total_us / 1000.f);
            row.spatial_layout += std::string("  |  ") + stage_cost;
            if (!row.spatial_reason.empty()) {
              row.spatial_reason += '\n';
            }
            row.spatial_reason += std::string(ui::Tr("Complete NR stage GPU time")) + ": " + stage_cost;
            if (vulkan_sr_owner && plan.effective[pass] == stage_plan::Stage::UPSCALED) {
              char model_cost[32];
              std::snprintf(model_cost, sizeof(model_cost), "%.3f ms", sample.eval_us / 1000.f);
              row.spatial_reason += std::string("\n") + ui::Tr("NR GPU") + ": " + model_cost;
            }
          }
          row.gpu_cost = cost;
          row.gpu_state = ui::MonitorGpuState::CURRENT;
        }
      }
    }
  }
  cached.verdict = verdict;
  cached.inputs = inputs;
  cached.card = card;
  cached.summary = summary;
  monitor.summary = summary;
  cached.monitor = std::move(monitor);
  cached.execution = std::move(execution);
  cached.warnings = warnings;
  cached.sampled_ns = now;
  cached.valid_until_ns = now + ui::RecentHealthWindow::kStaleNs;
  for (size_t stage = 0; stage < timings.size(); ++stage) {
    if (timing_current[stage]) cached.valid_until_ns = (std::min)(cached.valid_until_ns,
        timings[stage].recorded_ns + gpu_timers::internal::kSampleAgeNs);
    if (proof_current[stage]) cached.valid_until_ns = (std::min)(cached.valid_until_ns,
        proofs[stage].recorded_ns + gpu_timers::internal::kSampleAgeNs);
    if (completion_fallback[stage]) cached.valid_until_ns = (std::min)(cached.valid_until_ns,
        completions[stage].recorded_ns + gpu_timers::internal::kSampleAgeNs);
    if (adaptive_completions[stage] != nullptr) cached.valid_until_ns = (std::min)(cached.valid_until_ns,
        adaptive_completions[stage]->recorded_ns + gpu_timers::internal::kSampleAgeNs);
  }
  if (delivery.consumer != MonitorConsumer::NONE) {
    cached.valid_until_ns = (std::min)(cached.valid_until_ns, delivery.accepted_ns + gpu_timers::internal::kSampleAgeNs);
  }
  cached.complete = need_monitor;
  ++cached.refreshes;
  return cached;
}

inline ui::StatusCard CurrentOutputCard(reshade::api::effect_runtime* runtime,
    const std::optional<fg::xefg::StatusSnapshot>& xefg) {
  // Never borrow another effect runtime's HUD, even on the same device.
  if (runtime == nullptr || runtime != monitor_runtime.load()) {
    return ui::ComputeStatusCard(ProjectSelectedCardInputs(
        {.verdict = ComputeNrVerdict(CollectFunnelInputs(std::nullopt))}, false, nullptr));
  }
  UpdateMonitorCadence(runtime);
  return RefreshMonitorSnapshot(monitor_requested.load(), &xefg).card;
}

inline void SaveMonitorVisibility() {
  if (!monitor_visibility_dirty.load()) return;
  {
    std::shared_lock config_lock(present_restore_configuration.mutex);
    if (!present_restore_configuration.global_writable) return;
  }
  std::optional<bool> visible_preference;
  {
    std::unique_lock visibility_lock(monitor_visibility_mutex);
    if (monitor_visibility_dirty.exchange(false)) {
      visible_preference = monitor_visible_preference.load();
    }
  }
  if (visible_preference.has_value()) {
    configuration::Set(nullptr, kConfigSection, "UiMonitorVisible", *visible_preference);
  }
}

inline void SaveMonitorSettings() {
  SaveMonitorVisibility();
  if (!ui_monitor_geometry_dirty || ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsAnyItemActive()) return;
  {
    std::shared_lock config_lock(present_restore_configuration.mutex);
    if (!present_restore_configuration.global_writable) return;
  }
  ++ui_monitor_save_batches;
  const auto& state = ui_runtime_monitor_state;
  const auto& geometry = state.geometry;
  if (geometry.valid) {
    configuration::Set(nullptr, kConfigSection, "UiMonitorX", geometry.position.x);
    configuration::Set(nullptr, kConfigSection, "UiMonitorY", geometry.position.y);
    configuration::Set(nullptr, kConfigSection, "UiMonitorWidth", geometry.size.x);
    configuration::Set(nullptr, kConfigSection, "UiMonitorHeight", geometry.size.y);
    configuration::Set(nullptr, kConfigSection, "UiMonitorScale", geometry.ui_scale);
  }
  configuration::Set(nullptr, kConfigSection, "UiMonitorPinned", state.pin);
  configuration::Set(nullptr, kConfigSection, "UiMonitorDetailed", state.detailed);
  configuration::Set(nullptr, kConfigSection, "UiMonitorAutoFit", state.auto_fit);
  configuration::Set(nullptr, kConfigSection, "UiMonitorOpacity", state.background_opacity);
  configuration::Set(nullptr, kConfigSection, "UiMonitorTrends", state.trends);
  configuration::Set(nullptr, kConfigSection, "UiMonitorHistorySeconds", state.history_seconds);
  configuration::Set(nullptr, kConfigSection, "UiMonitorTrendMask", state.trend_mask);
  configuration::Set(nullptr, kConfigSection, "UiMonitorAnchor", state.anchor);
  configuration::Set(nullptr, kConfigSection, "UiMonitorOffsetX", state.offset.x);
  configuration::Set(nullptr, kConfigSection, "UiMonitorOffsetY", state.offset.y);
  ui_monitor_geometry_dirty = false;
  ui_monitor_saved_pin = state.pin;
  ui_monitor_saved_detailed = state.detailed;
}

inline void PrepareMonitorHistory(bool record_history) {
  auto& history = monitor_history;
  const auto history_epoch = monitor_history_epoch.load();
  const auto configuration = configuration_generation.load();
  if (history.configuration != UINT64_MAX && (history.configuration != configuration
      || history.epoch != history_epoch || history.active != record_history)) {
    history.values.BeginSegment();
    history.latest = {};
    history.contracts = {};
    history.summed = {};
    // Old GPU samples remain in their segment; queued samples belong to the
    // previous contract and cannot seed a current number after the switch.
    history.reset_cursor = true;
    monitor_snapshot.attempted_ns = 0;
  }
  // Visibility, F11 and trend toggles stop sampling but do not erase the
  // previous time axis. The next valid sample naturally leaves a gap.
  history.epoch = history_epoch;
  history.configuration = configuration;
  history.active = record_history;
  gpu_timers::monitor_events.enabled = record_history;
}

inline void DrawIndependentMonitor(reshade::api::effect_runtime* runtime, bool menu) {
  if (shutting_down.load() || !monitor_requested.load()) return;
  const auto* owner = monitor_runtime.load();
  if (runtime != nullptr && owner != nullptr && runtime != owner) return;
  const auto epoch = monitor_observation_epoch.load();
  if (ui_monitor_seen_epoch != epoch) {
    ui_monitor_seen_epoch = epoch;
    ui_monitor_drawn_frame = -1;
    ui_monitor_was_interactive = false;
    monitor_snapshot.attempted_ns = 0;
  }
  if (ui_monitor_drawn_frame == ImGui::GetFrameCount()) return;
  RefreshUiLanguage();
  const bool record_history = ui_runtime_monitor_state.trends;
  PrepareMonitorHistory(record_history);
  UpdateMonitorCadence(runtime);
  const bool interactive = menu || hud_overlay_open.load();
  if (!interactive && runtime != nullptr) {
    const auto window = static_cast<HWND>(runtime->get_hwnd());
    // A hidden swapchain's last image can be stretched when its window first appears.
    if (IsWindow(window) && !IsWindowVisible(window)) {
      // Keep the regular monitor state warm without renewing display statistics.
      RefreshMonitorSnapshot(true);
      if (++ui_monitor_hidden_requests == 1) {
        const auto extent = ImGui::GetIO().DisplaySize;
        std::ostringstream message;
        message << "passive monitor deferred on hidden window, viewport=" << extent.x << 'x' << extent.y;
        Log(reshade::log::level::debug, message.str());
      }
      return;
    }
  }
  const auto& snapshot = RefreshMonitorSnapshot(true, nullptr, /*read_display_intervals=*/true);
  ui_monitor_drawn_frame = ImGui::GetFrameCount();
  ui::SetTheme(ui_theme_choice.load());
  ui_runtime_monitor_state.open = true;
  monitor_snapshot.monitor.history = (record_history ? &monitor_history.values : nullptr);
  monitor_snapshot.monitor.now_ns = SteadyNowNs();
  const auto binding = monitor_hotkey.load();
  monitor_snapshot.monitor.hotkey = (binding != 0 && !MonitorKeyConflict(binding)
      ? VirtualKeyName(binding) : "");
  const auto mode_binding = monitor_mode_key.load();
  monitor_snapshot.monitor.mode_hotkey = (mode_binding != 0 && !MonitorModeKeyConflict(mode_binding)
      ? VirtualKeyName(mode_binding) : "");
  if (interactive && !ui_monitor_was_interactive) ImGui::SetNextWindowFocus();
  ui_monitor_was_interactive = interactive;
  const auto actions = ui::DrawRuntimeMonitor(snapshot.monitor, &ui_runtime_monitor_state, nullptr, interactive, true);
  if (ui_monitor_hidden_requests != 0) {
    const auto extent = ImGui::GetIO().DisplaySize;
    const auto size = ui_runtime_monitor_state.geometry.size;
    std::ostringstream message;
    message << "monitor drawn after hidden requests=" << std::exchange(ui_monitor_hidden_requests, 0)
            << ", viewport=" << extent.x << 'x' << extent.y << ", card=" << size.x << 'x' << size.y
            << ", interactive=" << interactive;
    Log(reshade::log::level::debug, message.str());
  }
  if (actions.open_diagnostics) ui_open_diagnostics = true;
  if (!ui_runtime_monitor_state.open) {
    std::unique_lock visibility_lock(monitor_visibility_mutex);
    monitor_requested = false;
    monitor_visible_preference = false;
    monitor_visibility_dirty = true;
    gpu_timers::monitor_events.enabled = false;
    monitor_history.active = false;
    monitor_observation_epoch.fetch_add(1);
    monitor_history_epoch.fetch_add(1);
  }
  ui_monitor_geometry_dirty |= actions.geometry_changed || actions.settings_changed
      || ui_monitor_saved_pin != ui_runtime_monitor_state.pin
      || ui_monitor_saved_detailed != ui_runtime_monitor_state.detailed;
  SaveMonitorSettings();
}
