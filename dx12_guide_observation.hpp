/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// DEV only, included inside the Present implementation. Observe the result of
// the production selector. Never submit a reader, wait, or create a resource
// identity here, including when recording a rejected application source.
struct Dx12GuideObservation {
  uintptr_t buffer = 0;
  uint64_t buffer_generation = 0;
  uint32_t evaluations = 0, writes = 0, submitted_writes = 0;
  int64_t last_evaluation_ns = 0;
  const StandaloneSceneWrite* write = nullptr;
  bool forwarded = false, current_frontend = false, same_queue = false, game_waited = false;
  bool single_sr = false, ordered_scene = false;
  uint32_t signals = 0;
  uint64_t ordered_capture = 0;
  const char* reason = "no_capture";

  void Inspect(const PresentStream& stream, ID3D12Resource* color, ID3D12CommandQueue* queue,
               const PresentGuideSet* capture, bool selected) {
    buffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color));
    UINT size = sizeof(buffer_generation);
    if (color == nullptr || FAILED(color->GetPrivateData(kAdaptiveOutputIdentityGuid, &size, &buffer_generation))
        || size != sizeof(buffer_generation)) buffer_generation = 0;
    const auto owner = output_framerate::MatchPresentColorOwner(stream.application_output, buffer);
    const auto configuration = configuration_generation.load(std::memory_order_relaxed);
    for (const auto& activity : stream.standalone_sr_activity) {
      const auto& sr = activity.observation;
      if (activity.d3d11 || sr.owner != owner || sr.configuration != configuration
          || sr.returned_ns <= stream.standalone_source_begin_ns || sr.returned_ns > stream.application_time_ns) continue;
      ++evaluations;
      last_evaluation_ns = std::max(last_evaluation_ns, sr.returned_ns);
    }
    if (!capture) return;
    const auto& read = capture->dx12_guide_read;
    const auto& tail = capture->native_copy_tail;
    const bool ordered = !tail.sealed && capture->dx12_ordered_sr_output
        && capture->dx12_ordered_sr_output == stream.application_output;
    const auto& region = stream.temporal_source.pair.current.region;
    single_sr = HasSingleStandaloneSr(*capture, stream, buffer);
    if (read) {
      current_frontend = read->HasCurrentFrontend();
      forwarded = read->forwarded_with_receipt.load(std::memory_order_acquire);
      same_queue = forwarded && renodx::utils::directx::SameNativeObject(read->producer_queue.Get(), queue);
      game_waited = read->game_waited.load(std::memory_order_acquire);
      const std::shared_lock lock(read->handoff_mutex);
      signals = read->next_signal;
    }
    for (const auto& candidate : capture->dx12_ordered_writes) {
      if (candidate.resource != buffer || candidate.resource_generation != buffer_generation) continue;
      ++writes;
      if (candidate.recording->submitted.load()) {
        ++submitted_writes;
        write = &candidate;
      } else if (write == nullptr) {
        write = &candidate;
      }
    }
    if (write) ordered_capture = write->recording->ordered_guide_capture.load(std::memory_order_acquire);
    const auto& view = stream.dx12_view;
    const bool matched = view.Matches(capture->serial, capture->sr_source, stream.standalone_source);
    ordered_scene = ordered && capture->HasOrderedScene(buffer, buffer_generation, matched);
    // The selected serial is authoritative. On rejection expose the first
    // missing prerequisite for the candidate along with independent facts.
    reason = [&]() -> const char* {
      if (selected) return "selected";
      if (!stream.standalone_source.complete_scene) return "incomplete_scene";
      if (capture->captured_ns <= stream.standalone_source_begin_ns
          || capture->captured_ns > stream.application_time_ns) return "outside_window";
      if (capture->sr_configuration != configuration) return "configuration_changed";
      if (!capture->sr_sequence || !capture->sr_recording) return "unidentified_sr";
      if (!capture->dx12_full_sr_output) return "partial_sr";
      if (!capture->native_motion_source || !capture->native_depth_source) return "missing_guide";
      if (!capture->contract.has_jitter) return "missing_jitter";
      if (!capture->observes_scene_writes) return "write_observer_unavailable";
      if (!read) return "no_private_reader";
      if (!capture->sr_recording->submitted.load()) return "sr_not_submitted";
      if (!forwarded) return "no_reader_receipt";
      if (!current_frontend) return "frontend_retired";
      if (!ordered && !tail.sealed && capture->sr_source.resource != buffer) return "unassociated_output";
      if (!same_queue && !game_waited) return signals ? "missing_game_wait" : "missing_game_signal";
      if (ordered) {
        if (!single_sr) return "sr_window_mismatch";
        if (region.x || region.y || region.width != capture->output_width
            || region.height != capture->output_height) return "viewport_mismatch";
        if (!matched && MatchesStandaloneDx12GuideRead(*capture, stream, queue, color, GuideSelection::OBSERVE_VIEW)
            && !MatchesStandaloneDx12GuideRead(*capture, stream, queue, color)) return view.reason;
        if (!buffer_generation) return "buffer_unidentified";
        if (!writes) return "missing_buffer_write";
        if (!submitted_writes) return "buffer_not_submitted";
        if (submitted_writes > 1) return "multiple_buffer_writes";
        if (!write->full_copy) return "no_full_copy";
        if (capture->SrVersionOverwritten(*write)) return "sr_overwritten";
        if (write->copy_source != capture->sr_source.resource) {
          if (write->conflicting_copies) return "conflicting_copies";
          if (capture->dx12_sr_read.recording) {
            if (!capture->HasOrderedSrRead(*write)) return "unordered_sr_read";
          } else if (!capture->CrossQueueScene(*write)) {
            return same_queue ? "missing_sr_read_transition" : "missing_cross_queue_scene";
          }
        }
        if (write->recording != capture->sr_recording && !capture->OrderedFinalCopy(*write)) return "unordered_copy";
        if (!ordered_scene) return "scene_identity_mismatch";
      }
      if (!MatchesStandaloneDx12GuideRead(*capture, stream, queue, color)) return "reader_mismatch";
      if (!StandaloneDx12GuideSubmission(*capture).second) return "submission_unusable";
      return "source_or_queue_conflict";
    }();
  }
};

inline void TraceDx12GuideDecision(PresentStream& stream, ID3D12Resource* color, ID3D12CommandQueue* queue,
                                   const PresentGuideSet* selected, const char* consumer) {
  namespace trace = temporal_backend::xefg_stage_timing;
  if (!stream.temporal_fg_owner || !stream.temporal_source_new || !trace::Enabled()) return;
  const auto key = std::pair{stream.temporal_epoch, stream.temporal_source.pair.current.source.sequence};
  if (stream.dx12_guide_decision == key) return;
  stream.dx12_guide_decision = key;
  const PresentGuideSet* capture = selected;
  uint32_t captures = 0;
  for (const auto& set : present_guide_sets) {
    if (!set.serial || set.d3d11 || reinterpret_cast<uintptr_t>(set.device_identity) != stream.application_output.device) continue;
    if (set.captured_ns > stream.standalone_source_begin_ns && set.captured_ns <= stream.application_time_ns) ++captures;
    if (!selected && (!capture || set.serial > capture->serial)) capture = &set;
  }
  Dx12GuideObservation event;
  event.Inspect(stream, color, queue, capture, selected != nullptr);
  const auto* read = capture ? capture->dx12_guide_read.get() : nullptr;
  const auto* recording = capture ? capture->sr_recording.get() : nullptr;
  const auto* write = event.write;
  uint64_t producer_end = 0, copy_begin = 0;
  if (recording) {
    const std::lock_guard lock(submission::tracker_mutex);
    producer_end = recording->guide_order.end;
    if (write) copy_begin = write->recording->guide_order.begin;
  }
  const bool single_view = selected && !selected->native_copy_tail.sealed && selected->dx12_ordered_sr_output
      && selected->dx12_ordered_sr_output == stream.application_output && !event.submitted_writes;
  const auto association = !selected ? "none"
      : single_view ? "single_view_same_queue"
      : !write || write->copy_source == selected->sr_source.resource ? "direct"
      : selected->CrossQueueScene(*write) ? "cross_queue_scene" : "ordered_postprocess";
  const auto& view = stream.dx12_view;
  const auto& history = view.history;
  TraceLoggingWrite(trace::Provider(), "StandaloneXeFGDx12GuideDecision", TraceLoggingLevel(5),
      TraceLoggingUInt64(stream.temporal_frontend, "Frontend"),
      TraceLoggingUInt64(key.first, "Epoch"), TraceLoggingUInt64(key.second, "Sequence"),
      TraceLoggingString(consumer, "Consumer"), TraceLoggingString(event.reason, "Reason"),
      TraceLoggingString(association, "Association"),
      TraceLoggingString(history.Verified() ? "view_matched" : view.reason, "ViewStatus"),
      TraceLoggingBool(capture && view.Matches(capture->serial, capture->sr_source, stream.standalone_source), "ViewMatched"),
      TraceLoggingUInt64(view.pending.frame.capture, "ViewPending"),
      TraceLoggingUInt64(history.compared, "ViewCompared"),
      TraceLoggingUInt64(history.matches[0].capture, "ViewLatest"),
      TraceLoggingUInt64(history.matches[1].capture, "ViewPrior"),
      TraceLoggingUInt32(history.agreement.global, "ViewGlobal"),
      TraceLoggingUInt32(history.agreement.local, "ViewLocal"),
      TraceLoggingUInt32(capture ? capture->dx12_sr_format : DXGI_FORMAT_UNKNOWN, "ViewSrFormat"),
      TraceLoggingUInt32(color ? color->GetDesc().Format : DXGI_FORMAT_UNKNOWN, "ViewDisplayFormat"),
      TraceLoggingUInt64(selected ? selected->serial : 0, "SrCapture"),
      TraceLoggingUInt64(capture ? capture->serial : 0, "Candidate"),
      TraceLoggingUInt64(capture ? capture->sr_source.handle : 0, "SrHandle"),
      TraceLoggingUInt64(capture ? capture->sr_source.generation : 0, "SrGeneration"),
      TraceLoggingUInt64(capture ? capture->sr_sequence : 0, "SrSequence"),
      TraceLoggingUInt64(capture ? capture->sr_source.resource : 0, "SrOutput"),
      TraceLoggingUInt64(capture ? capture->native_motion_source : 0, "SrMotion"),
      TraceLoggingUInt64(capture ? capture->native_depth_source : 0, "SrDepth"),
      TraceLoggingUInt64(event.buffer, "ApplicationColor"), TraceLoggingUInt64(event.buffer_generation, "ResourceGeneration"),
      TraceLoggingUInt64(stream.standalone_source.buffer_generation, "BufferGeneration"),
      TraceLoggingUInt64(stream.standalone_source.application_attempt, "ApplicationAttempt"),
      TraceLoggingInt64(stream.standalone_source_begin_ns, "WindowBeginNs"),
      TraceLoggingInt64(stream.application_time_ns, "WindowEndNs"),
      TraceLoggingInt64(event.last_evaluation_ns, "LastSrNs"),
      TraceLoggingInt64(capture ? capture->captured_ns : 0, "CapturedNs"),
      TraceLoggingInt64(event.forwarded ? read->submitted_ns : 0, "ReaderSubmittedNs"),
      TraceLoggingUInt32(captures, "WindowCaptures"), TraceLoggingUInt32(event.evaluations, "WindowEvaluations"),
      TraceLoggingBool(stream.standalone_source.complete_scene, "CompleteScene"),
      TraceLoggingBool(event.single_sr, "SingleSr"),
      TraceLoggingUInt64(recording ? recording->list : 0, "SrList"),
      TraceLoggingUInt64(recording ? recording->generation : 0, "SrRecording"),
      TraceLoggingBool(recording && recording->commands_closed.load(), "SrClosed"),
      TraceLoggingBool(recording && recording->submitted.load(), "SrSubmitted"),
      TraceLoggingBool(read != nullptr, "Reader"), TraceLoggingBool(event.forwarded, "ReaderForwarded"),
      TraceLoggingBool(read && read->reused_resources, "ReaderReused"),
      TraceLoggingBool(event.current_frontend, "ReaderCurrent"),
      TraceLoggingUInt64(event.forwarded ? reinterpret_cast<uintptr_t>(read->producer_queue.Get()) : 0, "SrQueue"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(queue), "PresentQueue"),
      TraceLoggingUInt32(event.signals, "ObservedSignals"), TraceLoggingBool(event.game_waited, "GameWaited"),
      TraceLoggingUInt64(producer_end, "SrBatchEnd"),
      TraceLoggingUInt64(read ? read->matched_signal_begin.load() : 0, "MatchedSignal"),
      TraceLoggingUInt64(copy_begin, "CopyBatchBegin"),
      TraceLoggingUInt32(capture ? capture->dx12_sr_read.returned_state : UINT_MAX, "SrReturnedState"),
      TraceLoggingUInt32(capture ? capture->dx12_sr_read.before : UINT_MAX, "GameStateBefore"),
      TraceLoggingUInt32(capture ? capture->dx12_sr_read.after : UINT_MAX, "GameStateAfter"),
      TraceLoggingUInt32(capture ? capture->dx12_sr_read.flags : UINT_MAX, "GameBarrierFlags"),
      TraceLoggingUInt32(capture ? static_cast<uint32_t>(capture->dx12_sr_read.use) : 0, "GameReadKind"),
      TraceLoggingBool(capture && capture->dx12_sr_read.early, "GameReadRecordedEarly"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(standalone_sr_watch.native.load()), "WatchedNative"),
      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(standalone_sr_watch.alias.load()), "WatchedAlias"),
      TraceLoggingUInt64(capture ? capture->dx12_sr_read.game_resource : 0, "GameReadResource"),
      TraceLoggingUInt64(capture && capture->dx12_sr_read.recording ? capture->dx12_sr_read.recording->list : 0, "GameReadList"),
      TraceLoggingUInt64(write ? write->recording->list : 0, "GameCopyList"),
      TraceLoggingBool(capture && write && capture->HasOrderedSrRead(*write), "GameReadOrdered"),
      TraceLoggingBool(capture && write && capture->dx12_sr_read.use != StandaloneSrRead::Use::COPY
          && capture->HasOrderedSrRead(*write), "SrReadTransition"),
      TraceLoggingBool(capture && capture->native_copy_tail.sealed, "SealedCopy"),
      TraceLoggingUInt32(capture ? static_cast<uint32_t>(capture->dx12_ordered_writes.size()) : 0, "AllWrites"),
      TraceLoggingUInt32(event.writes, "BufferWrites"), TraceLoggingUInt32(event.submitted_writes, "SubmittedWrites"),
      TraceLoggingUInt64(write ? write->copy_source : 0, "FinalCopySource"),
      TraceLoggingBool(write && write->full_copy, "FullCopy"),
      TraceLoggingUInt64(event.ordered_capture, "OrderedCapture"),
      TraceLoggingBool(event.ordered_scene, "OrderedScene"));
}
