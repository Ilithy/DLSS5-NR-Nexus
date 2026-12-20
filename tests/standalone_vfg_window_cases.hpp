/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include "../temporal/standalone_vfg_async_window.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <shared_mutex>
#include <span>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../detour_guard.hpp"
#include "../temporal/dlss_mfg_live_rate.hpp"
#include "../temporal/standalone_vfg_pacing.hpp"
#include "../temporal/standalone_vfg_window.hpp"
#include "../temporal/vfg_endpoint_dx12.hpp"
#if defined(NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT)
#include "../temporal_dxgi.hpp"
#else
#define NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT 1
#include "../temporal_dxgi.hpp"
#undef NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT
#endif
#include "d3d12_test_gpu.hpp"
#include "standalone_vfg_streamline_cases.hpp"

namespace standalone_vfg_window_cases {
namespace backend = renodx::addons::dlss5::temporal_backend;
namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
namespace vfg = backend::standalone_vfg;
namespace detours = renodx::addons::dlss5::detour_guard;
using Microsoft::WRL::ComPtr;
using d3d12_test::Check;
using namespace std::chrono_literals;

using Pixel = std::array<uint8_t, 4>;
inline constexpr DXGI_FORMAT FORMAT = DXGI_FORMAT_R8G8B8A8_UNORM;
inline constexpr DXGI_FORMAT HDR10_FORMAT = DXGI_FORMAT_R10G10B10A2_UNORM;
inline constexpr DXGI_COLOR_SPACE_TYPE SDR_SPACE = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
inline constexpr DXGI_COLOR_SPACE_TYPE HDR10_SPACE = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
inline constexpr UINT WIDTH = 72, RESIZED_WIDTH = 80, HEIGHT = 32, BUFFERS = 3;
inline constexpr std::array<Pixel, 3> GENERATED_COLORS{{{25, 87, 219, 255}, {51, 199, 32, 255}, {92, 9, 165, 255}}};
inline constexpr Pixel CLEAR_PIXEL{};

inline void RunGamePacing() {
  Check(vfg::MatchesPresentRefresh(7, 7, 42, 42) && !vfg::MatchesPresentRefresh(7, 8, 42, 42)
            && !vfg::MatchesPresentRefresh(7, 7, 42, 43) && !vfg::MatchesPresentRefresh(0, 0, 42, 42)
            && !vfg::MatchesPresentRefresh(7, 7, 0, 0),
        "VFG anchors to SyncQPC only for the same nonzero B ordinal and refresh");
  Check(vfg::MatchesDisplayedPresent(7, 7, 42) && !vfg::MatchesDisplayedPresent(7, 6, 42)
            && !vfg::MatchesDisplayedPresent(7, 7, 0),
        "VFG confirms display from the exact predecessor ordinal and a real refresh");
  Check(vfg::ReadPresentFeedback(7, 6, 42) == vfg::PresentFeedback::QUEUED
            && vfg::ReadPresentFeedback(2, UINT32_MAX, 42) == vfg::PresentFeedback::QUEUED
            && vfg::ReadPresentFeedback(7, 8, 42) == vfg::PresentFeedback::UNKNOWN
            && vfg::ReadPresentFeedback(7, 6, 0) == vfg::PresentFeedback::UNKNOWN,
        "VFG distinguishes a reported queued predecessor from missing feedback and preserves ordinal wrap");

  constexpr vfg::Clock::time_point arrival{1s};
  vfg::BaseDisplayTiming base_timing;
  base_timing.OnAccepted(true);
  base_timing.ObserveScan(8ms);
  base_timing.ObserveReceipt(vfg::ReadPresentFeedback(7, 6, 42), arrival, arrival + 1ms);
  Check(base_timing.Estimate() == 8ms, "VFG retains the scan tail while B is still queued");
  base_timing.ObserveReceipt(vfg::ReadPresentFeedback(7, 7, 43), arrival, arrival + 2ms);
  base_timing.ObserveReceipt(vfg::ReadPresentFeedback(7, 7, 43), arrival, arrival + 20ms);
  base_timing.OnAccepted(false);
  base_timing.ObserveReceipt(vfg::ReadPresentFeedback(8, 8, 44), arrival, arrival + 1ms);
  Check(base_timing.Estimate() == 2ms, "VFG bounds a stale B scan tail once with its own displayed ordinal");
  base_timing.OnAccepted(true);
  base_timing.ObserveReceipt(vfg::ReadPresentFeedback(9, 9, 45), arrival, arrival + 10ms);
  Check(base_timing.Estimate() == 4ms, "VFG's observed B allowance can grow again with a slower output");
  base_timing = {};
  base_timing.ObserveReceipt(vfg::ReadPresentFeedback(9, 9, 45), arrival, arrival + 10ms);
  base_timing.ObserveScan(8ms);
  base_timing.OnAccepted(true);
  base_timing.ObserveReceipt(vfg::ReadPresentFeedback(10, 10, 46), arrival, arrival + 9ms);
  Check(base_timing.Estimate() == 0ms, "VFG adds no display wait from an uncalibrated CPU observation");
  Check(!vfg::InPhysicalPresentInterval(arrival + 30ms, arrival + 38ms, arrival + 39ms)
            && vfg::InPhysicalPresentInterval(arrival + 38100us, arrival + 38ms, arrival + 39ms)
            && !vfg::InPhysicalPresentInterval(arrival + 40ms, arrival + 38ms, arrival + 39ms),
        "VFG rejects a refresh between preparation and the actual DXGI Present call");
}

inline void RunStreamlinePhaseWait() {
  constexpr vfg::Clock::time_point start{1s};
  constexpr auto deadline = start + 33ms;
  vfg::Batch pair{.multiplier = 2};
  pair.phases[0].Enter(vfg::ModelStage::CUDA, start);
  Check(vfg::StreamlinePhaseDeadline(pair, 1, start, start + 17ms) == start + 18ms
            && vfg::StreamlinePhaseDeadline(pair, 1, start, start + 66500us) == start + 67ms
            && vfg::StreamlinePhaseDeadline(pair, 1, start, start + 67ms) == start + 67ms,
        "VFG Streamline limits the last phase to one extra millisecond inside the original watchdog");

  vfg::Batch batch{.multiplier = 3};
  batch.phases[0].Enter(vfg::ModelStage::CUDA, start);
  auto& tail = batch.phases[1];
  tail.Enter(vfg::ModelStage::SUBMITTING, start);
  batch.ready_phases.store(1u << 1);

  // Advance by the requested interval. Fail a third wait even if a
  // regression turns the fixed deadline into a rolling one.
  auto now = start;
  unsigned calls = 0;
  bool cancelled = false;
  const auto expire = [&](vfg::Clock::time_point at, vfg::Clock::time_point limit) -> DWORD {
    if (++calls > 2 || at != now || limit <= at) return WAIT_FAILED;
    now = limit;
    return WAIT_TIMEOUT;
  };
  const auto run = [&](bool nonblocking, auto&& wait) {
    now = start;
    calls = 0;
    return vfg::WaitForStreamlinePhase(batch, 2, start, deadline, nonblocking,
                                       [&] { return cancelled; }, [&] { return now; }, wait);
  };
  Check(!run(false, expire) && calls == 1 && now == deadline, "VFG Streamline extended an unsubmitted last phase");
  tail.Enter(vfg::ModelStage::CUDA, deadline + 1us);
  Check(!run(false, expire) && calls == 1 && now == deadline, "VFG Streamline granted time to a late CUDA submission");
  tail.Enter(vfg::ModelStage::CUDA, deadline);
  Check(!run(true, expire) && calls == 0, "VFG Streamline blocked a DO_NOT_WAIT group on CUDA");
  Check(!run(false, expire) && calls == 2 && now == deadline + 1ms,
        "VFG Streamline must recheck a submitted last phase once without renewing its deadline");
  const auto publish = [&](auto at, auto limit) {
    const auto result = expire(at, limit);
    if (calls == 2) {
      batch.ready_phases.fetch_or(1u << 2);
      batch.finished.store(true);
    }
    return result;
  };
  Check(run(false, publish) && calls == 2 && now == deadline + 1ms,
        "VFG Streamline lost a final publication racing the timeout");
  batch.ready_phases.store(1u << 1);
  batch.finished.store(false);
  const auto cancel = [&](auto at, auto limit) {
    cancelled = true;
    batch.ready_phases.fetch_or(1u << 2);
    return expire(at, limit);
  };
  Check(!run(false, cancel) && calls == 1 && now == deadline,
        "VFG Streamline ignored cancellation racing the last publication");
  batch.ready_phases.store(0);
  Check(vfg::StreamlinePhaseDeadline(batch, 1, start, deadline) == deadline
            && vfg::StreamlinePhaseDeadline(batch, 2, start, deadline) == deadline,
        "VFG Streamline cannot extend a nonterminal phase or an incomplete prefix");
}

inline void RunWorkerPairResults() {
  using backend::VfgAvailability;
  using backend::vfg::Error;
  using backend::vfg::Status;
  constexpr uint64_t generation = 7;
  constexpr Error run_failed{Status::EVALUATION_FAILED, "NvVFX_Run", -1};
  constexpr Error retire_failed{Status::CUDA_FAILED, "cuStreamSynchronize", 700};

  vfg::Worker worker{.availability = VfgAvailability::READY};
  vfg::Batch measuring{.generation = generation};
  worker.request.revision = 9;
  worker.timing_generation = generation;
  constexpr auto queued = vfg::Clock::time_point{1s};
  measuring.phases[0].Enter(vfg::ModelStage::QUEUED, queued);
  measuring.phases[0].Enter(vfg::ModelStage::INPUT_READY, queued + 4ms);
  measuring.phases[0].Enter(vfg::ModelStage::SUBMITTING, queued + 5ms);
  measuring.phases[0].Enter(vfg::ModelStage::CUDA, queued + 10ms);
  vfg::ReportedBaseTiming clock;
  vfg::PhysicalPresentHistory::Entry receipt{.called = queued, .reported_by = queued + 7ms, .ordinal = 5,
                                              .phase = 0, .epoch = 8, .preceding_report = queued + 3ms};
  clock.Observe(receipt);
  const auto position = [&](int ms) { return vfg::Milliseconds(queued + std::chrono::milliseconds(ms)); };
  Check(clock.Tail(8) == 3. && clock.Constrain(8, 5, position(1)) == position(3)
            && clock.Constrain(8, 5, position(5)) == position(5) && clock.Constrain(8, 5, position(9)) == position(7)
            && clock.Constrain(8, 4, position(1)) == position(1) && clock.Constrain(9, 5, position(1)) == position(1)
            && !clock.Tail(9), "VFG only corrects a soft estimate outside the same reported B interval");
  receipt.phase = 1;
  receipt.ordinal = 6;
  receipt.preceding_report = queued + 6ms;
  clock.Observe(receipt);
  Check(clock.Tail(8) == 3. && clock.Constrain(8, 6, position(1)) == position(1), "VFG does not train B dispatch from a reported I");
  vfg::PhasePublicationHistory finished;
  for (const auto latency : {4ms, 5ms, 7ms}) {
    vfg::PhaseProgress old;
    old.Enter(vfg::ModelStage::SUBMITTING, queued);
    old.Enter(vfg::ModelStage::CUDA, queued + latency - 1ms);
    finished.Observe(old, queued + latency);
  }
  vfg::PhaseProgress actual;
  Check(!finished.Project(actual, queued + 32ms).measured, "VFG an unstarted phase does not borrow completed SDK service");
  actual.Enter(vfg::ModelStage::SUBMITTING, queued + 30ms);
  Check(finished.Project(actual, queued + 33ms).at == vfg::Milliseconds(queued + 35ms)
            && finished.Project(actual, queued + 36ms).at == vfg::Milliseconds(queued + 37ms),
        "VFG remaining service follows the current phase's actual Run and excludes already overtaken samples");
  actual.Enter(vfg::ModelStage::CUDA, queued + 33ms);
  const auto overrun = finished.Project(actual, queued + 35ms);
  Check(finished.Project(actual, queued + 33ms).at == vfg::Milliseconds(queued + 34ms)
            && overrun.measured && !overrun.at,
        "VFG actual CUDA submission replaces the queue estimate but does not predict a finished image without evidence");
  namespace playout = vfg::pacing::playout;
  const playout::Group source{.source = {1, 2, 3, 4}, .base_at = 1040., .base_tail_ms = 2.,
                             .step_ms = 5., .multiplier = 3, .timing = playout::Timing::MEASURED};
  const playout::Opportunity slot{.display_at = 1040., .writable_at = 1033.};
  playout::Phase inflight{.index = 2, .state = playout::PhaseState::IN_FLIGHT,
                         .readable_at = finished.Project(actual, queued + 33ms).at, .tail_ms = .8};
  playout::Observation owner{.source = source.source, .now = 1033., .opportunities = {&slot, 1},
                             .phases = {&inflight, 1}, .last_phase = 1, .base_ready = true};
  Check(playout::Choose(source, owner).action == playout::Action::WAIT,
        "VFG a measured in-flight I2 can buy a wait, not a physical image");
  inflight.readable_at = overrun.at;
  owner.now = 1035.;
  Check(playout::Choose(source, owner).action == playout::Action::BASE,
        "VFG an overrun phase with no credible opening leaves the frozen B available now");
  const auto& samples = worker.Timings(measuring).phase_times[0];
  const auto& submitted = samples[static_cast<size_t>(vfg::ModelStage::SUBMITTING)];
  measuring.cancelled.store(true);
  Check(!worker.CanTimeClosedPhase(measuring, 9), "VFG does not sample a phase cancelled by invalidation");
  worker.RecordSubmittedPhase(measuring, 1, 9);
  Check(submitted.Durations().empty(), "VFG excludes cancelled input without normal B acceptance from timing");
  measuring.base_presented.store(true);
  Check(worker.CanTimeClosedPhase(measuring, 9) && !worker.CanTimeClosedPhase(measuring, 8),
        "VFG first phase timing can finish after actual B acceptance only in its own model request");
  worker.Timings(measuring).first_phase_timed = true;
  Check(!worker.CanTimeClosedPhase(measuring, 9), "VFG does not repeatedly time phases after B");
  worker.RecordSubmittedPhase(measuring, 1, 8);
  Check(submitted.Durations().empty(), "VFG excludes SDK timings from an obsolete model revision");
  worker.RecordSubmittedPhase(measuring, 1, 9);
  Check(submitted.Durations().size() == 1 && submitted.Durations().front() == 5.
            && samples[static_cast<size_t>(vfg::ModelStage::CUDA)].Durations().empty()
            && samples[static_cast<size_t>(vfg::ModelStage::PUBLISHING)].Durations().empty(),
        "VFG learns actual SDK time after B without treating CUDA or publication as complete");
  measuring.queued_at = queued;
  measuring.queued_behind_model = true;
  measuring.dispatch_at.store(queued + 14ms);
  const auto& service = worker.Timings(measuring).playout_service_times[0];
  Check(!worker.RecordOvertakenExport(measuring, 9, 10, 9, queued + 26ms)
            && !worker.RecordOvertakenExport(measuring, 9, 10, UINT64_MAX, queued + 26ms)
            && !worker.RecordOvertakenExport(measuring, 8, 10, 10, queued + 26ms)
            && !worker.RecordOvertakenExport(measuring, 9, 0, 11, queued + 40ms) && service.Durations().empty(),
        "VFG excludes unfinished, stale and ambiguous exports from recovery and timing");
  const bool late_export = worker.RecordOvertakenExport(measuring, 9, 10, 10, queued + 26ms);
  measuring.phases[0].Enter(vfg::ModelStage::PUBLISHING, queued + 12ms);
  Check(late_export && worker.RecordOvertakenExport(measuring, 9, 10, 10, queued + 30ms)
            && service.Durations().size() == 1 && service.Durations().front() == 26. && measuring.ready_phases.load() == 0,
        "VFG learns the late, fence-confirmed first export without publishing twice or extending the closed pair");
  const auto& measured = worker.Timings(measuring);
  Check(measured.first_from_dispatch.Durations().size() == 1 && measured.first_from_dispatch.Durations().front() == 12.
            && measured.first_from_busy_queue.Durations().size() == 1 && measured.first_from_busy_queue.Durations().front() == 26.,
        "VFG separates actual model occupation from time the source spent behind its predecessor");

  vfg::Batch four_busy{.generation = generation, .multiplier = 4, .queued_at = queued,
                       .queued_behind_model = true, .variable_timing = true};
  vfg::Batch four_idle{.generation = generation, .multiplier = 4, .variable_timing = true};
  vfg::Batch three_busy{.generation = generation, .multiplier = 3, .queued_at = queued + 4ms,
                        .queued_behind_model = true, .variable_timing = true};
  four_busy.base_presented = three_busy.base_presented = true;
  Check(worker.RecordOvertakenExport(three_busy, 9, 8, 8, queued + 15ms)
            && worker.RecordOvertakenExport(four_busy, 9, 9, 9, queued + 27ms)
            && worker.Timings(three_busy).playout_service_times[0].Durations().front() == 11.
            && worker.Timings(four_busy).playout_service_times[0].Durations().front() == 27.
            && worker.Timings(four_idle).playout_service_times[0].Durations().empty(),
        "a late export trains its own multiplier and queue burden without replacing the new group's estimate");
  worker.RecordPairResult(generation, run_failed, true, false);
  Check(worker.availability == VfgAvailability::READY && worker.runtime_result == -1 && worker.retrying_evaluation,
        "VFG keeps the worker ready for a fresh pair after a safely retired Run failure");
  worker.RecordPairResult(generation, {}, false, false);
  Check(worker.availability == VfgAvailability::READY && worker.runtime_result == -1 && worker.retrying_evaluation,
        "VFG preserves the retained Run error and retry state for a pair without a completed export");
  worker.RecordPairResult(generation, {}, false, late_export);
  Check(worker.availability == VfgAvailability::READY && worker.runtime_result == 0 && !worker.retrying_evaluation,
        "VFG clears the retained error and restores one retry after a completed export");
  worker.RecordPairResult(generation, run_failed, true, false);
  Check(worker.availability == VfgAvailability::READY && worker.retrying_evaluation,
        "VFG allows a fresh retry after a completed export");
  worker.RecordPairResult(generation, run_failed, true, false);
  Check(worker.availability == VfgAvailability::EVALUATION_FAILED && worker.runtime_result == -1
            && worker.output_allocation_failed_generation == 0 && worker.output_allocation_result == 0,
        "VFG stops the worker after two consecutive failed pairs without a completed export");

  for (const auto& failure : std::array{run_failed, retire_failed}) {
    vfg::Worker unsafe_worker{.availability = VfgAvailability::READY};
    unsafe_worker.RecordPairResult(generation, failure, false, false);
    Check(unsafe_worker.availability == VfgAvailability::EVALUATION_FAILED
              && unsafe_worker.runtime_result == failure.native_code && !unsafe_worker.retrying_evaluation
              && unsafe_worker.output_allocation_failed_generation == 0 && unsafe_worker.output_allocation_result == 0,
          "VFG stops the worker immediately after a Run or CUDA retirement failure without retry authorization");
  }

  vfg::Worker allocation_worker{.availability = VfgAvailability::READY};
  allocation_worker.RecordPairResult(generation, {Status::OUTPUT_ALLOCATION_FAILED, "output slot", E_OUTOFMEMORY},
                                     false, false);
  Check(allocation_worker.availability == VfgAvailability::READY && allocation_worker.runtime_result == 0
            && !allocation_worker.retrying_evaluation && allocation_worker.output_allocation_failed_generation == generation
            && allocation_worker.output_allocation_result == E_OUTOFMEMORY,
        "VFG keeps output allocation failure scoped to the requesting generation");

  vfg::Worker dynamic_worker{.availability = VfgAvailability::READY};
  const auto next_four = std::make_shared<vfg::Batch>();
  next_four->generation = generation;
  next_four->multiplier = 4;
  next_four->variable_timing = true;
  const auto next_three = std::make_shared<vfg::Batch>();
  next_three->generation = generation;
  next_three->multiplier = 3;
  next_three->variable_timing = true;
  dynamic_worker.jobs.push_back(next_four);
  dynamic_worker.jobs.push_back(next_three);
  dynamic_worker.RecordPairResult(generation, {Status::OUTPUT_ALLOCATION_FAILED, "output slot", E_OUTOFMEMORY},
                                  false, true, 4);
  dynamic_worker.CancelQueued(true);
  Check(dynamic_worker.availability == VfgAvailability::READY && dynamic_worker.AllocationRefused(generation, 4)
            && !dynamic_worker.AllocationRefused(generation, 3) && !dynamic_worker.AllocationRefused(generation)
            && dynamic_worker.jobs.size() == 1 && dynamic_worker.jobs.front() == next_three
            && next_four->finished && !next_three->cancelled,
        "a dynamic output refusal retires only queued work at the refused multiplier in the same generator");
}

template <typename PixelType>
std::vector<uint8_t> Pixels(UINT width, const PixelType& scene, const PixelType* left = nullptr) {
  std::vector<uint8_t> pixels(static_cast<size_t>(width) * HEIGHT * sizeof(PixelType));
  for (UINT y = 0; y < HEIGHT; ++y) {
    for (UINT x = 0; x < width; ++x) {
      const auto& pixel = (left != nullptr && x < width / 2 ? *left : scene);
      std::memcpy(pixels.data() + (y * width + x) * sizeof(PixelType), pixel.data(), sizeof(PixelType));
    }
  }
  return pixels;
}

inline std::vector<uint8_t> MediaTile(uint32_t phase) {
  constexpr Pixel BACKGROUND{41, 75, 112, 255}, TILE{211, 191, 168, 255};
  constexpr UINT TILE_WIDTH = WIDTH / 8;
  const UINT left = (phase + 1) * TILE_WIDTH;
  auto pixels = Pixels(WIDTH, BACKGROUND);
  for (UINT y = HEIGHT / 4; y < 3 * HEIGHT / 4; ++y) {
    for (UINT x = left; x < left + TILE_WIDTH; ++x) {
      std::memcpy(pixels.data() + (y * WIDTH + x) * sizeof(Pixel), TILE.data(), sizeof(Pixel));
    }
  }
  return pixels;
}

struct WorkerScript {
  std::shared_ptr<vfg::Images> images = std::make_shared<vfg::Images>();
  std::array<vfg::SharedImage, renodx::addons::dlss5::temporal_backend::vfg::MAX_OUTPUT_SLOTS> outputs;
  vfg::Worker* worker = nullptr;
  std::promise<void> ready, exited;
  std::promise<std::shared_ptr<vfg::Batch>> phases_published;
  uint64_t published_qpc = 0;
  std::binary_semaphore publish_permit{0};
  std::binary_semaphore release{0};
  std::chrono::milliseconds first_phase_prepare_delay{}, first_phase_delay{};
  bool withhold_phases = false, hold_publication = false, forced_release = false;
  bool continuous = false, restore_surface = false;
  size_t bank_count = 0;
  std::array<std::shared_ptr<vfg::Batch>, backend::vfg::OUTPUT_BANK_COUNT> banks;
  std::atomic_bool publish_continuous_phases{false};
  HRESULT retirement_result = E_PENDING;

  // Called under the worker lock. The 2x fixture preloads a different
  // single-phase image for each bank, while 3x uses two images in one bank.
  size_t NextBank() const noexcept {
    size_t index = 0;
    while (index < bank_count && banks[index] && !worker->CanReuseOutput(*banks[index])) ++index;
    return index;
  }
};

inline std::atomic<std::shared_ptr<WorkerScript>> worker_script;

inline void RunWorker(vfg::Worker& worker) {
  const auto script = worker_script.load();
  if (script == nullptr) return;
  const auto exit = [&] { script->exited.set_value(); };
  std::unique_lock lock(worker.mutex);
  if (worker.stopping || !worker.request.enabled) {
    exit();
    return;
  }
  script->images->packed_on_copy_queue = (!script->images->sc_rgb && worker.packed_model_done != nullptr);
  script->images->model_read_done = (script->images->packed_on_copy_queue ? worker.packed_model_done : worker.model_done);
  worker.images = script->images;
  worker.availability = backend::VfgAvailability::READY;
  script->worker = &worker;
  script->ready.set_value();
  if (script->continuous) {
    const auto original_surface = worker.request.surface;
    uint64_t registered_input = 0, ready_value = 0;
    while (true) {
      worker.wake.wait(lock, [&] {
        return worker.stopping || !worker.jobs.empty() || (script->restore_surface && worker.request.enabled
            && worker.images == nullptr && worker.request.surface == original_surface);
      });
      if (worker.stopping) break;
      if (worker.jobs.empty()) {
        // The rejected resize returned to the layout of our preloaded images.
        worker.images = script->images;
        worker.availability = backend::VfgAvailability::READY;
        worker.wake.notify_all();
        continue;
      }
      if (script->bank_count != 0 && worker.jobs.front()->output_closed.load()) {
        worker.jobs.front()->Finish(true);
        worker.jobs.pop_front();
        worker.wake.notify_all();
        continue;
      }
      const auto bank = script->NextBank();
      if (script->bank_count != 0 && bank == script->bank_count) {
        worker.wake.wait_for(lock, 1ms);
        continue;
      }
      const auto batch = std::move(worker.jobs.front());
      worker.jobs.pop_front();
      worker.active_batch = batch;
      if (script->bank_count != 0) {
        script->banks[bank] = batch;
      }
      lock.unlock();
      const auto input = worker.WaitForInput(script->images->input_ready.Get(), *batch, &registered_input);
      lock.lock();
      if (input == S_OK && script->publish_continuous_phases.load(std::memory_order_acquire)
          && !batch->cancelled.load(std::memory_order_acquire) && !batch->output_closed.load(std::memory_order_acquire)) {
        uint32_t mask = 0;
        for (auto phase = batch->FirstPhase(); phase < batch->EndPhase(); ++phase) {
          batch->outputs[phase - 1] = script->outputs[bank + phase - 1];
          batch->ready_values[phase - 1] = ++ready_value;
          mask |= 1u << phase;
        }
        if (SUCCEEDED(script->images->image_ready->Signal(ready_value))) {
          batch->ready_phases.store(mask, std::memory_order_release);
        }
      }
      // All packed D3D writes are ordered by the input fence. This worker
      // borrows no input for inference and publishes only preloaded WARP images.
      batch->Finish(true);
      worker.active_batch.reset();
      worker.wake.notify_all();
      worker.NotifyOutput();
    }
    exit();
    return;
  }
  worker.wake.wait(lock, [&] { return worker.stopping || !worker.jobs.empty(); });
  if (worker.stopping) {
    exit();
    return;
  }
  const auto batch = worker.jobs.front();
  worker.jobs.pop_front();
  worker.active_batch = batch;
  lock.unlock();
  const std::unique_ptr<void, decltype(&CloseHandle)> input_event(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
  const auto& input_fence = script->images->input_ready;
  const bool inputs_ready = input_event != nullptr
      && SUCCEEDED(input_fence->SetEventOnCompletion(batch->input_value, input_event.get()))
      && WaitForSingleObject(input_event.get(), 1000) == WAIT_OBJECT_0;
  const bool produce_phases = inputs_ready && !script->withhold_phases
      && (!script->hold_publication || script->publish_permit.try_acquire_for(4s))
      && !batch->cancelled.load(std::memory_order_acquire);
  const bool delayed_first = script->first_phase_delay > 0ms;
  if (produce_phases && delayed_first) {
    if (script->first_phase_prepare_delay > 0ms) {
      std::this_thread::sleep_for(script->first_phase_prepare_delay);
    }
    std::this_thread::sleep_for(script->first_phase_delay);
  }
  lock.lock();
  batch->outputs = script->outputs;
  batch->ready_values = {1, 2, 3};
  if (produce_phases && delayed_first) {
    if (SUCCEEDED(script->images->image_ready->Signal(1))) {
      batch->ready_phases.store(1u << 1, std::memory_order_release);
    }
  } else if (produce_phases && (batch->media_full_color || batch->media)
             && SUCCEEDED(script->images->image_ready->Signal(3))) {
    uint32_t ready = 0;
    for (auto phase = batch->FirstPhase(); phase < batch->EndPhase(); ++phase) {
      ready |= 1u << phase;
    }
    batch->ready_phases.store(ready, std::memory_order_release);
  } else if (produce_phases && SUCCEEDED(script->images->image_ready->Signal(1))
      && SUCCEEDED(script->images->image_ready->Signal(2))) {
    // Phase 2 advanced the real timeline during cleanup without a success
    // receipt. Phase 3 has a value and a receipt but its fence is still held.
    batch->ready_phases.store((1u << 1) | (1u << 3), std::memory_order_release);
  }
  LARGE_INTEGER published{};
  QueryPerformanceCounter(&published);
  script->published_qpc = static_cast<uint64_t>(published.QuadPart);
  script->phases_published.set_value(batch);
  worker.wake.notify_all();
  SetEvent(worker.output_changed.get());
  lock.unlock();
  // Let a regressed future queue wait unwind so its failure stays observable.
  script->forced_release = !script->release.try_acquire_for(8s);
  script->retirement_result = script->images->image_ready->Signal(3);
  lock.lock();
  batch->Finish(true);
  worker.wake.notify_all();
  SetEvent(worker.output_changed.get());
  lock.unlock();
  exit();
}

struct PhysicalPresent {
  vfg::Clock::time_point entered;
  uint64_t begin_qpc = 0, return_qpc = 0;
  UINT before = 0, after = 0, flags = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  HRESULT result = E_PENDING;
  std::vector<uint8_t> pixels;
};

struct Submission {
  backend::WindowReceiptDx12 receipt;
  uint64_t attempt = 0;
  HRESULT result = E_PENDING;
  DXGI_FORMAT source_format = DXGI_FORMAT_UNKNOWN;
  DXGI_COLOR_SPACE_TYPE source_space = SDR_SPACE;
};

struct Case {
  d3d12_test::Gpu* gpu = nullptr;
  ComPtr<IDXGISwapChain4> physical;
  vfg::Window* window_owner = nullptr;
  DXGI_FORMAT format = FORMAT;
  DXGI_COLOR_SPACE_TYPE window_color_space = SDR_SPACE;
  vfg::Settings settings{.enabled = true, .model = 1, .multiplier = 4};
  backend::WindowMediaTimingDx12 media;
  ID3D12Resource* media_clean_scene = nullptr;
  bool omit_media_scene = false;
  float frame_time_ms = 800.f;
  vfg::Clock::time_point application_present_begin;
  std::optional<vfg::Clock::time_point> source_time;
  std::array<PhysicalPresent, 32> presents;
  std::array<Submission, 12> submissions;
  Submission last_accepted_submission;
  size_t present_count = 0, submission_count = 0, preparations = 0, physical_tests = 0;
  size_t busy_physical_calls = 0;
  bool physical_bound = false, busy_next_base = false, busy_next_generated = false, fake_worker = false;
  bool mock_physical_present = false, observe_native_present = false;
  size_t mock_held_index = 0;
  HRESULT mock_held_result = S_OK;
  std::binary_semaphore* physical_entered = nullptr;
  std::binary_semaphore* physical_release = nullptr;
  std::binary_semaphore* seed_entered = nullptr;
  std::binary_semaphore* seed_release = nullptr;
  std::binary_semaphore* generated_entered = nullptr;
  std::future<std::shared_ptr<vfg::Batch>>* phase_before_present = nullptr;
  std::exception_ptr capture_error;
  std::shared_ptr<StreamlineSession> streamline;
};

using NativePresent = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, UINT, UINT);
inline Case* active = nullptr;
inline NativePresent native_present = nullptr;
inline detours::Record native_present_record;

inline HRESULT STDMETHODCALLTYPE ObservePhysicalPresent(IDXGISwapChain4* chain, UINT sync, UINT flags) {
  if (active == nullptr || chain != active->physical.Get()) return native_present(chain, sync, flags);
  auto& test = *active;
  if (test.mock_physical_present) {
    if (test.present_count == test.presents.size()) return E_UNEXPECTED;
    const auto index = test.present_count++;
    const bool held = index == test.mock_held_index;
    auto& observed = test.presents[index];
    observed.entered = vfg::Clock::now();
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    observed.begin_qpc = static_cast<uint64_t>(qpc.QuadPart);
    observed.flags = flags;
    observed.result = (test.observe_native_present ? native_present(chain, sync, flags) : (held ? test.mock_held_result : S_OK));
    if (index == 0 && test.seed_entered != nullptr) {
      test.seed_entered->release();
      test.seed_release->acquire();
    }
    if (index == 1 && test.generated_entered != nullptr && (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) {
      test.generated_entered->release();
    }
    if (held && test.physical_entered != nullptr) {
      test.physical_entered->release();
      test.physical_release->acquire();
    }
    QueryPerformanceCounter(&qpc);
    observed.return_qpc = static_cast<uint64_t>(qpc.QuadPart);
    return observed.result;
  }
  if ((flags & DXGI_PRESENT_TEST) != 0) {
    ++test.physical_tests;
    return native_present(chain, sync, flags);
  }
  auto* gpu = test.gpu;
  try {
    Check(test.present_count < test.presents.size(), "VFG physical Present trace capacity");
    auto& observed = test.presents[test.present_count++];
    observed.entered = vfg::Clock::now();
    observed.before = chain->GetCurrentBackBufferIndex();
    observed.flags = flags;
    ComPtr<ID3D12Resource> target;
    Check(SUCCEEDED(chain->GetBuffer(observed.before, IID_PPV_ARGS(&target))), "VFG current physical backbuffer");
    observed.format = target->GetDesc().Format;
    // Capture before the actual flip while this is still the writable DXGI buffer.
    auto transfer = gpu->CreateTextureTransfer(target.Get());
    gpu->Transition(target.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu->RecordTextureReadback(target.Get(), transfer);
    gpu->Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    gpu->Submit();
    observed.pixels = gpu->ReadTexture(transfer);
    const bool generated_attempt = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
    auto& inject_busy = (generated_attempt ? test.busy_next_generated : test.busy_next_base);
    if (test.busy_physical_calls != 0) {
      --test.busy_physical_calls;
      observed.result = DXGI_ERROR_WAS_STILL_DRAWING;
    } else if (inject_busy) {
      inject_busy = false;
      observed.result = DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      observed.result = native_present(chain, sync, flags);
    }
    observed.after = chain->GetCurrentBackBufferIndex();
    return observed.result;
  } catch (...) {
    test.capture_error = std::current_exception();
    return E_FAIL;
  }
}

inline detours::Hook PresentHook() {
  return {"test VFG physical Present retry", reinterpret_cast<void**>(&native_present),
          reinterpret_cast<void*>(&ObservePhysicalPresent), &native_present_record};
}

inline constexpr DXGI_SWAP_CHAIN_DESC1 DESCRIPTION{.Width = WIDTH, .Height = HEIGHT, .Format = FORMAT,
    .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = BUFFERS,
    .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
    .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};

inline void Upload(d3d12_test::Gpu* gpu, ID3D12Resource* resource, const std::vector<uint8_t>& pixels);

struct DisplaySignalFault {
  using Signal = HRESULT(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, ID3D12Fence*, UINT64);
  static inline Signal native = nullptr;
  static inline detours::Record record;
  static inline DisplaySignalFault* active = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ComPtr<ID3D12Fence> primary, tail;
  std::atomic_bool armed{true};
  unsigned refused = 0;

  static HRESULT STDMETHODCALLTYPE Invoke(ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value) {
    auto* fault = active;
    if (fault != nullptr && queue == fault->queue && fault->armed.load()) {
      if (fault->primary == nullptr) fault->primary = fence;
      if (fence == fault->primary.Get()) {
        ++fault->refused;
        return E_FAIL;
      }
      if (fault->tail == nullptr) {
        fault->tail = fence;
        // The second accepted B must survive even before the first tail is sealed.
        return E_FAIL;
      }
    }
    return native(queue, fence, value);
  }
};

struct OutputTimerObservation {
  static inline decltype(&SetWaitableTimer) native = &SetWaitableTimer;
  static inline detours::Record record;
  static inline std::atomic<OutputTimerObservation*> active = nullptr;
  std::binary_semaphore armed{0};

  static BOOL WINAPI Invoke(HANDLE timer, const LARGE_INTEGER* due, LONG period,
                            PTIMERAPCROUTINE callback, void* context, BOOL resume) {
    const auto result = native(timer, due, period, callback, context, resume);
    // Require substantial remaining time on the 1 FPS wait before cancelling it.
    if (result != FALSE && due->QuadPart <= -6'500'000) {
      if (auto* observation = active.exchange(nullptr); observation != nullptr) {
        observation->armed.release();
      }
    }
    return result;
  }
};

inline void RunAsyncBaseAfterDisplaySealFailure(d3d12_test::Gpu* gpu, HWND hwnd) {
  const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> output;
  ComPtr<IDXGISwapChain1> swapchain;
  ComPtr<ID3D12Fence> gate;
  Case test{.gpu = gpu, .settings = {.enabled = false}, .mock_physical_present = true};
  Check(gpu->device->CreateCommandQueue(&desc, IID_PPV_ARGS(&output)) == S_OK
            && gpu->factory->CreateSwapChainForHwnd(output.Get(), hwnd, &DESCRIPTION, nullptr, nullptr, &swapchain) == S_OK
            && SUCCEEDED(swapchain.As(&test.physical))
            && SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))),
        "VFG seal fault creates a WARP physical queue and gate");
  auto source = gpu->Texture(WIDTH, HEIGHT, FORMAT);
  auto next = gpu->Texture(WIDTH, HEIGHT, FORMAT);
  const auto pixels = Pixels(WIDTH, Pixel{24, 183, 64, 255});
  Upload(gpu, source.Get(), Pixels(WIDTH, Pixel{101, 42, 16, 255}));
  Upload(gpu, next.Get(), pixels);
  gpu->Submit();

  DisplaySignalFault fault{.queue = output.Get()};
  DisplaySignalFault::active = &fault;
  DisplaySignalFault::native = reinterpret_cast<DisplaySignalFault::Signal>((*reinterpret_cast<void***>(output.Get()))[14]);
  const detours::Hook signal_hook{"test VFG physical recording Signal", reinterpret_cast<void**>(&DisplaySignalFault::native),
      reinterpret_cast<void*>(&DisplaySignalFault::Invoke), &DisplaySignalFault::record};
  active = &test;
  native_present = reinterpret_cast<NativePresent>((*reinterpret_cast<void***>(test.physical.Get()))[8]);
  const auto unhook = [&](Case*) {
    detours::Detach(signal_hook);
    detours::Detach(PresentHook());
    DisplaySignalFault::active = nullptr;
    active = nullptr;
  };
  const std::unique_ptr<Case, decltype(unhook)> registration(&test, unhook);
  size_t failed = 0;
  Check(detours::AttachAll(std::array{PresentHook(), signal_hook}, &failed) == 2, "VFG async seal fault hooks");
  std::binary_semaphore entered(0), release(0);
  test.physical_entered = &entered;
  test.physical_release = &release;
  vfg::AsyncWindow window(+[]() noexcept { return active->settings; });
  Check(window.Initialize(gpu->queue.Get(), output.Get(), test.physical.Get(), SDR_SPACE, nullptr,
                          +[](vfg::Worker&) {}) == S_OK, "VFG async seal fault owner");
  bool opened = false;
  const auto permit = [&](ID3D12Fence* fence) {
    fault.armed.store(false);
    if (!std::exchange(opened, true)) release.release();
    fence->Signal(1);
  };
  const std::unique_ptr<ID3D12Fence, decltype(permit)> unblock(gate.Get(), permit);
  Check(output->Wait(gate.Get(), 1) == S_OK, "VFG physical GPU read remains in flight");
  backend::WindowFrameDx12 frame{.enabled = false, .complete_base = source.Get()};
  backend::WindowReceiptDx12 receipt;
  window.Prepare(frame, &receipt);
  Check(window.Present(0, 0, &receipt) == S_OK && receipt.backend_sequence == 1 && entered.try_acquire_for(2s),
        "VFG sends the first actual B despite failure after Execute");
  frame.complete_base = next.Get();
  window.Prepare(frame, &receipt);
  Check(window.Present(0, 0, &receipt) == S_OK && receipt.backend_sequence == 2,
        "VFG retains the second accepted B while the first physical call is pending");
  opened = true;
  release.release();
  backend::WindowStatusDx12 status;
  const auto limit = vfg::Clock::now() + 2s;
  do {
    window.Query(&status);
    if (status.base_callbacks == 2) break;
    std::this_thread::sleep_for(1ms);
  } while (vfg::Clock::now() < limit);
  Check(status.base_callbacks == 2 && test.present_count == 2 && fault.refused >= 2
            && fault.primary->GetCompletedValue() == 0 && fault.tail != nullptr && fault.tail->GetCompletedValue() == 0,
        "VFG executes both physical B calls while both fences remain uncompleted");
  Check(gate->Signal(1) == S_OK, "VFG physical reads may retire on the GPU");
  window.BeginResize();
  Check(fault.primary->GetCompletedValue() == 0 && fault.tail->GetCompletedValue() > 0,
        "VFG retires the failed primary read only through the independent physical queue tail");
  ComPtr<ID3D12Resource> displayed;
  Check(test.physical->GetBuffer(test.physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&displayed)) == S_OK,
        "VFG fault recovery updated the physical buffer");
  auto readback = gpu->CreateTextureTransfer(displayed.Get());
  gpu->Transition(displayed.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu->RecordTextureReadback(displayed.Get(), readback);
  gpu->Transition(displayed.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
  gpu->Submit();
  Check(gpu->ReadTexture(readback) == pixels, "VFG fault recovery copies the actual second B pixels");
}

struct ModelInputGate {
  using Signal = DisplaySignalFault::Signal;
  static inline Signal native = nullptr;
  static inline detours::Record record;
  static inline ModelInputGate* active = nullptr;
  ID3D12Fence* fence;
  ID3D12CommandQueue* snapshot_queue = nullptr;
  ID3D12Fence* gui_gate = nullptr;
  uint64_t trigger_value = 2;
  std::atomic_bool hold_next_snapshot{false};
  D3D12_COMMAND_LIST_TYPE queue_type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  std::binary_semaphore entered{0}, release{0};

  static HRESULT STDMETHODCALLTYPE Invoke(ID3D12CommandQueue* queue, ID3D12Fence* fence, UINT64 value) {
    auto* gate = active;
    if (gate != nullptr && gate->fence == fence && value == gate->trigger_value) {
      gate->queue_type = queue->GetDesc().Type;
      gate->entered.release();
      gate->release.acquire();
    }
    const auto result = native(queue, fence, value);
    if (SUCCEEDED(result) && gate != nullptr && queue == gate->snapshot_queue && gate->hold_next_snapshot.exchange(false)) {
      return queue->Wait(gate->gui_gate, 3);
    }
    return result;
  }
};

enum class AsyncModelCase { PREFEED, DISABLED, DELAYED_PRODUCER, BUSY_BASE, DYNAMIC_TWO };

template <typename DriverProbe = std::nullptr_t>
inline void RunAsyncModelPreparation(d3d12_test::Gpu* gpu, HWND hwnd, AsyncModelCase scenario = AsyncModelCase::PREFEED,
                                     DriverProbe probe = nullptr) {
  constexpr bool driver = !std::is_same_v<DriverProbe, std::nullptr_t>;
  const bool disable = scenario == AsyncModelCase::DISABLED;
  const bool dynamic_two = scenario == AsyncModelCase::DYNAMIC_TWO;
  const bool delayed = scenario == AsyncModelCase::DELAYED_PRODUCER || dynamic_two;
  const bool busy_base = scenario == AsyncModelCase::BUSY_BASE;
  const auto script = std::make_shared<WorkerScript>();
  script->withhold_phases = !delayed && !busy_base;
  script->hold_publication = busy_base;
  auto ready = script->ready.get_future();
  auto received_pair = script->phases_published.get_future();
  auto worker_exited = script->exited.get_future();
  auto base = gpu->Texture(WIDTH, HEIGHT, FORMAT);
  ComPtr<ID3D12Resource> clean, gui;
  ComPtr<ID3D12Fence> producer_gate;
  Upload(gpu, base.Get(), Pixels(WIDTH, Pixel{20, 153, 52, 255}));
  if (delayed) {
    clean = gpu->Texture(WIDTH, HEIGHT, FORMAT);
    gui = gpu->Texture(WIDTH, HEIGHT, FORMAT);
    Upload(gpu, clean.Get(), Pixels(WIDTH, Pixel{57, 122, 67, 255}));
    Upload(gpu, gui.Get(), Pixels(WIDTH, CLEAR_PIXEL));
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&producer_gate)) == S_OK,
          "VFG delayed clean and complete producer gate");
  }
  gpu->Submit();
  const auto texture = base->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  UINT64 size = 0;
  gpu->device->GetCopyableFootprints(&texture, 0, 1, 0, &footprint, nullptr, nullptr, &size);
  const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = size, .Height = 1,
      .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
  const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
  for (auto& input : script->images->inputs) {
    Check(gpu->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COMMON,
              nullptr, IID_PPV_ARGS(&input.buffer)) == S_OK, "VFG async model input buffer");
    input.footprint = footprint;
  }
  if (delayed || busy_base) {
    auto& phase = script->outputs[0];
    phase.footprint = footprint;
    Check(gpu->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COMMON,
              nullptr, IID_PPV_ARGS(&phase.buffer)) == S_OK
              && script->images->compositor.Initialize(gpu->device.Get(), FORMAT).result
                     == backend::fg_ui_composition::Result::READY,
          "VFG async model has a private phase output and GUI compositor");
    script->images->compositor_ready = true;
    if (busy_base) {
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = base.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = phase.buffer.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          .PlacedFootprint = footprint};
      gpu->Transition(base.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu->Transition(phase.buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu->list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
      gpu->Transition(phase.buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
      gpu->Transition(base.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
      gpu->Submit();
    }
  }
  Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&script->images->input_ready)) == S_OK
            && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&script->images->image_ready)) == S_OK,
        "VFG async model input fences");
  const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> output;
  ComPtr<IDXGISwapChain1> swapchain;
  Case test{.gpu = gpu, .settings = {.enabled = true, .multiplier = 2,
      .dynamic = {.enabled = dynamic_two, .maximum = 2}}, .mock_physical_present = true};
  if constexpr (driver) {
    test.settings.multiplier = 3;
    test.mock_held_index = 1;
  }
  Check(gpu->device->CreateCommandQueue(&desc, IID_PPV_ARGS(&output)) == S_OK
            && gpu->factory->CreateSwapChainForHwnd(output.Get(), hwnd, &DESCRIPTION, nullptr, nullptr, &swapchain) == S_OK
            && SUCCEEDED(swapchain.As(&test.physical)), "VFG async model physical chain");
  std::binary_semaphore present_entered(0), present_release(0), generated_entered(0), seed_entered(0), seed_release(0);
  if (busy_base) {
    test.mock_held_index = 1;
    test.mock_held_result = DXGI_ERROR_WAS_STILL_DRAWING;
    test.seed_entered = &seed_entered;
    test.seed_release = &seed_release;
  }
  test.physical_entered = &present_entered;
  test.physical_release = &present_release;
  test.generated_entered = (delayed ? &generated_entered : nullptr);
  ModelInputGate gate{.fence = script->images->input_ready.Get(), .snapshot_queue = delayed ? gpu->queue.Get() : nullptr,
                      .gui_gate = producer_gate.Get(), .trigger_value = 2u};
  ModelInputGate::active = &gate;
  ModelInputGate::native = reinterpret_cast<ModelInputGate::Signal>((*reinterpret_cast<void***>(output.Get()))[14]);
  const detours::Hook signal_hook{"test VFG model-input Signal gate", reinterpret_cast<void**>(&ModelInputGate::native),
      reinterpret_cast<void*>(&ModelInputGate::Invoke), &ModelInputGate::record};
  active = &test;
  worker_script.store(script);
  native_present = reinterpret_cast<NativePresent>((*reinterpret_cast<void***>(test.physical.Get()))[8]);
  const auto unhook = [&](Case*) {
    worker_exited.wait_for(2s);
    detours::Detach(signal_hook);
    detours::Detach(PresentHook());
    ModelInputGate::active = nullptr;
    worker_script.store(nullptr);
    active = nullptr;
  };
  const std::unique_ptr<Case, decltype(unhook)> registration(&test, unhook);
  size_t failed = 0;
  Check(detours::AttachAll(std::array{PresentHook(), signal_hook}, &failed) == 2, "VFG async model hooks");
  vfg::AsyncWindow window(+[]() noexcept { return active->settings; });
  bool models_released = false, physical_released = false, publication_released = false, seed_released = false;
  auto seed_accepted_at = vfg::Clock::time_point{};
  const auto release_model = [&] { if (!std::exchange(models_released, true)) gate.release.release(); };
  const auto release_physical = [&] { if (!std::exchange(physical_released, true)) present_release.release(); };
  const auto release_seed = [&] {
    if (busy_base && !std::exchange(seed_released, true)) {
      seed_accepted_at = vfg::Clock::now();
      seed_release.release();
    }
  };
  const auto release_publication = [&] {
    if (busy_base && !std::exchange(publication_released, true)) script->publish_permit.release();
  };
  const auto unblock = [&](Case*) {
    if (producer_gate != nullptr) {
      producer_gate->Signal(3);
    }
    release_model();
    release_physical();
    release_seed();
    release_publication();
    script->release.release();
  };
  const std::unique_ptr<Case, decltype(unblock)> permits(&test, unblock);
  Check(window.Initialize(gpu->queue.Get(), output.Get(), test.physical.Get(), SDR_SPACE, nullptr, RunWorker) == S_OK
            && ready.wait_for(2s) == std::future_status::ready, "VFG async model worker ready");
  const auto wait_for_bases = [&](uint64_t count) {
    backend::WindowStatusDx12 status;
    const auto deadline = vfg::Clock::now() + 2s;
    do {
      window.Query(&status);
      if (status.base_callbacks >= count) break;
      std::this_thread::sleep_for(1ms);
    } while (vfg::Clock::now() < deadline);
    return status;
  };
  const auto dynamic_status = [&](uint32_t expected_mask, uint32_t applied) {
    backend::VfgDynamicStatusDxgi status;
    UINT size = sizeof(status);
    Check(test.physical->GetPrivateData(backend::NVIDIA_VFG_DYNAMIC_STATUS_DXGI, &size, &status) == S_OK
              && size == sizeof(status) && status.intent != 0 && status.desired == 2 && status.applied == applied
              && status.group_accepted_mask == expected_mask,
          "VFG dynamic 2x reports only the last closed source's physical evidence");
    return status;
  };
  backend::WindowFrameDx12 frame{.final_color = clean.Get(), .color_state = D3D12_RESOURCE_STATE_COMMON,
      .source_epoch = 1, .source_sequence = 1, .color_version = 1,
      .frame_time_ms = (delayed || busy_base ? 80.f : 100.f), .color_space = SDR_SPACE,
      .ui = gui.Get(), .complete_base = base.Get()};
  if constexpr (driver) {
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&producer_gate)) == S_OK,
          "VFG creates a driver input gate");
    release_model();
    probe(window, frame, producer_gate.Get(), release_physical);
    return;
  }
  backend::WindowReceiptDx12 receipt;
  window.Prepare(frame, &receipt);
  if (delayed) {
    Check(gpu->queue->Wait(producer_gate.Get(), 1) == S_OK, "VFG warm-up B has outstanding producer work");
  }
  Check(window.Present(0, 0, &receipt) == S_OK && receipt.backend_sequence == 1
            && (busy_base || present_entered.try_acquire_for(2s)), "VFG seed B reaches physical Present");
  const auto preceding_source = frame.source_sequence;
  constexpr Pixel RETRY_BASE{74, 39, 164, 255};
  if (busy_base) {
    Check(seed_entered.try_acquire_for(2s), "VFG reaches the held seed B physical call");
    // Give B1 a later natural position on the source clock, even though the
    // preceding physical B remains in flight when the application queues it.
    std::this_thread::sleep_for(100ms);
    Upload(gpu, base.Get(), Pixels(WIDTH, RETRY_BASE));
    gpu->Submit();
  }
  uint64_t dynamic_intent = 0;
  if (delayed) {
    release_physical();
    Check(wait_for_bases(1).base_callbacks == 1 && receipt.first_read_fence != nullptr
              && receipt.first_read_fence->GetCompletedValue() < receipt.first_read_value,
          "VFG records seed B acceptance while its producer is still pending");
    if (dynamic_two) {
      dynamic_intent = dynamic_status(1, 0).intent;
    }
    // The next turn can learn from this accepted B's pending-to-ready interval.
    std::this_thread::sleep_for(450ms);
    Check(producer_gate->Signal(1) == S_OK, "VFG completes the warm-up B producer");
    gpu->Submit();
  }
  ++frame.source_sequence;
  ++frame.color_version;
  if (delayed) {
    Check(gpu->queue->Wait(producer_gate.Get(), 2) == S_OK, "VFG next clean scene is still on the producer queue");
    // Hold the producer after its first snapshot submission for this source.
    gate.hold_next_snapshot = true;
  }
  window.Prepare(frame, &receipt);
  const auto prepare_read_value = receipt.first_read_value;
  if (delayed) {
    Check(gpu->queue->Wait(producer_gate.Get(), 3) == S_OK, "VFG next complete B has an independent later producer point");
  }
  auto accepted = std::async(std::launch::async, [&] { return window.Present(0, 0, &receipt); });
  const bool pack_entered = gate.entered.try_acquire_for(2s);
  const bool app_returned = accepted.wait_for(500ms) == std::future_status::ready;
  std::future<void> disabled;
  bool disable_returned = false;
  if (disable && app_returned && pack_entered) {
    disabled = std::async(std::launch::async, [&] { window.Disable(); });
    disable_returned = disabled.wait_for(500ms) == std::future_status::ready;
  }
  // A failed wait can still leave either async call inside the fixture's gates.
  if (!app_returned || !pack_entered || (disable && !disable_returned)) {
    release_physical();
    release_seed();
    release_model();
  }
  Check(accepted.get() == S_OK && app_returned && pack_entered && receipt.backend_sequence == preceding_source + 1
            && receipt.result == backend::WindowResult::WARMING && !receipt.generation_scheduled
            && receipt.first_read_fence != nullptr && receipt.first_read_value != 0,
        "VFG accepts the next B while its private model pack is held, without a generation receipt");
  Check(gate.queue_type == D3D12_COMMAND_LIST_TYPE_COPY, "VFG packed input completes on the original window's copy queue");
  if (disable) {
    if (disabled.valid()) disabled.get();
    Check(disable_returned, "VFG disables a source while its private model pack is held");

    release_physical();
    const auto before_model_release = wait_for_bases(2);
    Check(before_model_release.accepted_app_presents == 2 && before_model_release.base_callbacks == 2
              && before_model_release.last_present_result == S_OK && test.present_count == 2
              && script->images->input_ready->GetCompletedValue() < 2,
          "VFG finishes both physical base calls while the cancelled model input Signal is still held");

    const std::unique_ptr<void, decltype(&CloseHandle)> model_retired(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
    Check(model_retired != nullptr && script->images->input_ready->SetEventOnCompletion(2, model_retired.get()) == S_OK,
          "VFG observes the delayed input fence retirement");
    release_model();
    Check(WaitForSingleObject(model_retired.get(), 2000) == WAIT_OBJECT_0,
          "VFG retires the cancelled model input on its actual D3D12 queue");
    Check(received_pair.wait_for(100ms) == std::future_status::timeout,
          "VFG cancelled model preparation cannot publish a pair before resize");
  } else if (delayed) {
    release_model();
    // Cross the old 80 ms source budget with time left in the producer
    // interval estimated from the warm-up B.
    const bool waiting_for_input = received_pair.wait_for(150ms) == std::future_status::timeout;
    backend::WindowStatusDx12 before_release;
    window.Query(&before_release);
    const auto input_before_release = script->images->input_ready->GetCompletedValue();
    const auto image_before_release = script->images->image_ready->GetCompletedValue();
    Check(producer_gate->Signal(2) == S_OK, "VFG completes the late clean scene");
    Check(waiting_for_input && input_before_release < 2 && image_before_release == 0
              && before_release.base_callbacks == 1 && before_release.generated_callbacks == 0,
          "VFG keeps the viable pair while neither the next model input nor its full B is readable");
    const bool published = received_pair.wait_for(2s) == std::future_status::ready;
    const auto pair = (published ? received_pair.get() : nullptr);
    const bool generated = (pair && generated_entered.try_acquire_for(2s));
    Check(generated && pair->reference_sequence == 1
              && receipt.first_read_fence->GetCompletedValue() < prepare_read_value
              && receipt.first_read_fence->GetCompletedValue() < receipt.first_read_value,
          "VFG submits I1 from the clean source while this source's GUI and full B are still pending");
    if (dynamic_two) {
      Check(dynamic_status(1, 0).intent == dynamic_intent,
            "accepted I1 alone does not yet close or confirm this dynamic intent");
    }
    Check(producer_gate->Signal(3) == S_OK, "VFG completes the independent true B");
    const auto delivered = wait_for_bases(2);
    Check(delivered.base_callbacks == 2 && delivered.generated_callbacks == 1 && test.present_count == 3
              && test.presents[0].flags == 0 && test.presents[1].flags == DXGI_PRESENT_DO_NOT_WAIT && test.presents[2].flags == 0,
          "VFG delivers B0, I1 and B1 exactly once in physical order");
    if (dynamic_two) {
      const auto closed = dynamic_status(3, 2);
      Check(closed.intent == dynamic_intent && closed.last_confirmed == 2
                && closed.delivery == backend::VfgDynamicDeliveryState::CONFIRMED,
            "the same dynamic 2x intent is confirmed only by its actual physical I1 and B");
      ++frame.source_sequence;
      ++frame.color_version;
      frame.enabled = false;
      window.Prepare(frame, &receipt);
      Check(window.Present(0, 0, &receipt) == S_OK && wait_for_bases(3).base_callbacks == 3,
            "VFG still delivers a real B when this source cannot be interpolated");
      const auto fallback = dynamic_status(1, 0);
      Check(fallback.intent == dynamic_intent && fallback.last_confirmed == 2
                && fallback.delivery == backend::VfgDynamicDeliveryState::UNAVAILABLE,
            "a subsequent ineligible B retires current 2x without erasing the last true pair");
    }
  } else if (busy_base) {
    release_model();
    release_seed();
    Check(present_entered.try_acquire_for(2s) && test.presents[1].flags == 0
              && test.presents[1].result == DXGI_ERROR_WAS_STILL_DRAWING,
          "VFG attempts the same B before a GPU-ready phase is published");
    // The new phase arrives after the failed submission and still has a
    // meaningful slot between the seed and B1's natural presentation time.
    std::this_thread::sleep_until(seed_accepted_at + 60ms);
    Check(received_pair.wait_for(0ms) == std::future_status::timeout
              && script->images->input_ready->GetCompletedValue() >= 2
              && script->images->image_ready->GetCompletedValue() == 0
              && receipt.first_read_fence->GetCompletedValue() >= receipt.first_read_value,
          "VFG holds the busy B call with its source ready while I1 remains unpublished");
    release_publication();
    Check(received_pair.wait_for(2s) == std::future_status::ready, "VFG publishes I1 during the busy B call");
    const auto pair = received_pair.get();
    Check(pair->reference_sequence == 1 && (pair->ready_phases.load(std::memory_order_acquire) & (1u << 1)) != 0,
          "VFG retains a GPU-ready I1 for the same source pair");
    release_physical();
    const auto delivered = wait_for_bases(2);
    const bool in_order = delivered.accepted_app_presents == 2 && delivered.base_callbacks == 2
        && delivered.generated_callbacks == 1 && delivered.last_source_epoch == 1 && delivered.last_source_sequence == 2
        && test.present_count == 4 && test.presents[2].flags == DXGI_PRESENT_DO_NOT_WAIT && test.presents[2].result == S_OK
        && test.presents[3].flags == 0 && test.presents[3].result == S_OK;
    if (!in_order) {
      std::cerr << "VFG busy B app=" << delivered.accepted_app_presents << " B=" << delivered.base_callbacks
                << " I=" << delivered.generated_callbacks << " source=" << delivered.last_source_sequence
                << " I_publication_qpc=" << script->published_qpc
                << " I_fence_completed=" << script->images->image_ready->GetCompletedValue()
                << " I_fence_required=" << pair->ready_values[0];
      if (delivered.base_callbacks == 2) {
        std::cerr << " physical_calls=" << test.present_count;
        for (size_t index = 0; index < test.present_count; ++index) {
          const auto& call = test.presents[index];
          std::cerr << " [flags=" << call.flags << " result=" << call.result
                    << " begin_qpc=" << call.begin_qpc << " return_qpc=" << call.return_qpc << ']';
        }
      }
      std::cerr << '\n';
    }
    Check(in_order, "VFG retries with B0, busy B1, valid I1, then the same accepted B1");

    ComPtr<ID3D12Fence> physical_tail;
    const std::unique_ptr<void, decltype(&CloseHandle)> retired(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
    Check(retired != nullptr && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&physical_tail)) == S_OK
              && output->Signal(physical_tail.Get(), 1) == S_OK
              && physical_tail->SetEventOnCompletion(1, retired.get()) == S_OK
              && WaitForSingleObject(retired.get(), 2000) == WAIT_OBJECT_0
              && script->images->image_ready->GetCompletedValue() < 3 && !pair->finished.load(std::memory_order_acquire),
          "VFG retires the physical B without waiting for the unfinished model batch");
    ComPtr<ID3D12Resource> displayed;
    Check(test.physical->GetBuffer(test.physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&displayed)) == S_OK,
          "VFG retains the physical retry buffer for readback");
    auto readback = gpu->CreateTextureTransfer(displayed.Get());
    gpu->Transition(displayed.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu->RecordTextureReadback(displayed.Get(), readback);
    gpu->Transition(displayed.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    gpu->Submit();
    Check(gpu->ReadTexture(readback) == Pixels(WIDTH, RETRY_BASE),
          "VFG restores the exact B1 pixels after I1 overwrites the physical buffer");
  } else {
    release_model();
    Check(received_pair.wait_for(2s) == std::future_status::ready, "VFG worker receives the adjacent source pair");
    const auto pair = received_pair.get();
    Check(pair->reference_sequence == preceding_source && pair->multiplier == 2
              && !pair->variable_timing,
          "VFG pre-feeds model input while the previous B is in flight");
  }
  release_physical();
  window.BeginResize();
  backend::WindowStatusDx12 status;
  window.Query(&status);
  Check(status.base_callbacks == preceding_source + 1 + dynamic_two,
        "VFG async preparation delivers every accepted base at drain");
  if (disable) {
    Check(received_pair.wait_for(0s) != std::future_status::ready, "VFG cancelled model preparation cannot publish a pair");
  }
}

inline void RunAsyncIntake(d3d12_test::Gpu* gpu, HWND hwnd, bool change_attempt = false) {
  if (!change_attempt) {
    RunAsyncBaseAfterDisplaySealFailure(gpu, hwnd);
    RunAsyncModelPreparation(gpu, hwnd);
    RunAsyncModelPreparation(gpu, hwnd, AsyncModelCase::DISABLED);
    RunAsyncModelPreparation(gpu, hwnd, AsyncModelCase::DELAYED_PRODUCER);
    RunAsyncModelPreparation(gpu, hwnd, AsyncModelCase::BUSY_BASE);
  }
  const D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> output;
  ComPtr<IDXGISwapChain1> swapchain;
  Case test{.gpu = gpu, .settings = {.enabled = false}, .mock_physical_present = true};
  Check(gpu->device->CreateCommandQueue(&desc, IID_PPV_ARGS(&output)) == S_OK
            && gpu->factory->CreateSwapChainForHwnd(output.Get(), hwnd, &DESCRIPTION, nullptr, nullptr, &swapchain) == S_OK
            && SUCCEEDED(swapchain.As(&test.physical)), "VFG async physical chain");
  active = &test;
  native_present = reinterpret_cast<NativePresent>((*reinterpret_cast<void***>(test.physical.Get()))[8]);
  size_t failed = 0;
  Check(detours::AttachAll(std::array{PresentHook()}, &failed) == 1, "VFG async physical hook");
  const auto unhook = [](Case*) { detours::Detach(PresentHook()); active = nullptr; };
  const std::unique_ptr<Case, decltype(unhook)> registration(&test, unhook);
  std::binary_semaphore entered(0), release(0);
  test.physical_entered = &entered;
  test.physical_release = &release;
  vfg::AsyncWindow window(+[]() noexcept { return active->settings; });
  Check(window.Initialize(gpu->queue.Get(), output.Get(), test.physical.Get(), SDR_SPACE, nullptr, +[](vfg::Worker&) {}) == S_OK,
        "VFG async window initialization");
  bool released = false;
  const auto open = [&] { if (!std::exchange(released, true)) release.release(); };
  const auto unblock = [&](void*) { open(); };
  const std::unique_ptr<void, decltype(unblock)> physical_permit(&test, unblock);
  const auto base = gpu->Texture(WIDTH, HEIGHT, FORMAT);
  const auto changed_base = gpu->Texture(WIDTH, HEIGHT, FORMAT);
  const auto closed_pixels = Pixels(WIDTH, Pixel{18, 177, 72, 255});
  const auto replacement = Pixels(WIDTH, Pixel{7, 21, 211, 255});
  Upload(gpu, base.Get(), closed_pixels);
  Upload(gpu, changed_base.Get(), replacement);
  gpu->Submit();
  backend::WindowFrameDx12 frame{.enabled = false, .complete_base = base.Get()};
  backend::WindowReceiptDx12 receipt;
  Check(window.Prepare(frame, &receipt) == backend::WindowResult::DISABLED
            && window.Present(0, DXGI_PRESENT_DO_NOT_WAIT, &receipt) == S_OK && receipt.backend_sequence == 1,
        "VFG returns after accepting the complete source packet");
  Check(entered.try_acquire_for(2s), "VFG worker reached the still-blocked physical Present");
  Check(window.Prepare(frame, &receipt) == backend::WindowResult::DISABLED
            && window.Present(0, DXGI_PRESENT_DO_NOT_WAIT, &receipt) == S_OK && receipt.backend_sequence == 2,
        "VFG can admit the next B while the first physical Present is pending");
  ComPtr<ID3D12Fence> held_source_copy;
  if (change_attempt) {
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&held_source_copy)) == S_OK
              && gpu->queue->Wait(held_source_copy.Get(), 1) == S_OK,
          "VFG test holds the abandoned staging copy");
  }
  const auto release_copy = [](ID3D12Fence* gate) { gate->Signal(1); };
  const std::unique_ptr<ID3D12Fence, decltype(release_copy)> copy_gate(held_source_copy.Get(), release_copy);
  Check(window.Prepare(frame, &receipt) == backend::WindowResult::DISABLED
            && window.Present(0, DXGI_PRESENT_DO_NOT_WAIT, &receipt) == DXGI_ERROR_WAS_STILL_DRAWING
            && receipt.backend_sequence == 0 && receipt.first_read_value != 0,
        "VFG closes the next B while the first is physically blocked and keeps it pending at full intake");
  const auto held_copy = receipt.first_read_value;
  if (change_attempt) {
    frame.complete_base = changed_base.Get();
    Check(window.Prepare(frame, &receipt) == backend::WindowResult::WARMING
              && window.Present(0, DXGI_PRESENT_DO_NOT_WAIT, &receipt) == DXGI_ERROR_WAS_STILL_DRAWING,
          "A changed attempt stays busy until the abandoned copy retires");
    Check(held_source_copy->Signal(1) == S_OK, "VFG abandoned copy may retire");
  } else {
    Check(receipt.first_read_fence->SetEventOnCompletion(held_copy, nullptr) == S_OK,
          "VFG can finish reading the next B without releasing physical Present");
    Upload(gpu, base.Get(), replacement);
    gpu->Submit();
  }
  open();
  Check(window.Present(0, 0, &receipt) == S_OK && receipt.backend_sequence == 3
            && (change_attempt ? receipt.first_read_value > held_copy : receipt.first_read_value == held_copy),
        "VFG admits the original closed source after room becomes available");
  window.BeginResize();
  backend::WindowStatusDx12 status;
  window.Query(&status);
  Check(test.present_count == 3 && status.accepted_app_presents == 3 && status.base_callbacks == 3,
        "VFG drains exactly one physical B for each accepted packet");
  ComPtr<ID3D12Resource> displayed;
  Check(test.physical->GetBuffer(test.physical->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&displayed)) == S_OK,
        "VFG retains an observable physical B");
  auto readback = gpu->CreateTextureTransfer(displayed.Get());
  gpu->Transition(displayed.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
  gpu->RecordTextureReadback(displayed.Get(), readback);
  gpu->Transition(displayed.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
  gpu->Submit();
  Check(gpu->ReadTexture(readback) == (change_attempt ? replacement : closed_pixels),
        "VFG retry uses the complete source of the intended attempt");

  if (change_attempt) {
    test.present_count = 0;
    test.mock_held_result = DXGI_ERROR_WAS_STILL_DRAWING;
    released = false;
    Check(window.EndResize(SDR_SPACE) == backend::WindowResult::READY
              && window.Prepare(frame, &receipt) == backend::WindowResult::DISABLED
              && window.Present(0, 0, &receipt) == S_OK
              && entered.try_acquire_for(2s), "VFG B remains owned until physical retry");
    auto resizing = std::async(std::launch::async, [&] { window.BeginResize(); });
    const auto resize_state = resizing.wait_for(20ms);
    open();
    resizing.get();
    window.Query(&status);
    Check(resize_state == std::future_status::timeout && test.present_count == 2 && status.base_callbacks == 4,
          "VFG resize retries an already accepted busy B");

    test.present_count = 0;
    test.mock_held_result = S_OK;
    test.physical_entered = nullptr;
    test.settings = {.enabled = true, .multiplier = 4, .output_fps = 100};
    frame.enabled = true;
    Check(window.EndResize(SDR_SPACE) == backend::WindowResult::READY, "VFG cap fixture resumes the output");
    for (uint32_t source = 1; source <= 3; ++source) {
      // Anonymous B-only input exercises the physical cap alone.
      frame.source_epoch = 0;
      frame.source_sequence = source;
      frame.color_version = source;
      window.Prepare(frame, &receipt);
      Check(window.Present(0, 0, &receipt) == S_OK, "VFG capped B-only source is accepted");
    }
    const auto limit = vfg::Clock::now() + 2s;
    do {
      window.Query(&status);
      if (status.base_callbacks >= 7) break;
      std::this_thread::sleep_for(1ms);
    } while (vfg::Clock::now() < limit);
    backend::VfgOutputLimitDxgi cap;
    UINT size = sizeof(cap);
    const auto first_delta = test.presents[1].entered - test.presents[0].entered;
    const auto total_delta = test.presents[2].entered - test.presents[0].entered;
    const auto fetched = test.physical->GetPrivateData(backend::NVIDIA_VFG_OUTPUT_LIMIT_DXGI, &size, &cap);
    // A late timer wake can shorten the following gap on the same clock.
    // Compare each call against its cumulative slot and leave room for the
    // fixture's detour and OS wake overhead. A 4x division needs at least 80 ms.
    const bool paced = test.presents[0].entered != vfg::Clock::time_point{}
        && first_delta >= 9ms && total_delta >= 19ms && total_delta < 70ms;
    const bool reported = fetched == S_OK && cap.target_fps == 100 && cap.owner == backend::PacingOwner::NEXUS
        && cap.software_waits != 0 && std::isfinite(cap.accepted_fps) && cap.accepted_fps > 0.f;
    if (!(paced && reported)) {
      std::cerr << "VFG cap first_ms=" << vfg::Milliseconds(first_delta) << " total_ms=" << vfg::Milliseconds(total_delta)
                << " target=" << cap.target_fps << " waits=" << cap.software_waits << " accepted_fps=" << cap.accepted_fps << '\n';
    }
    Check(status.base_callbacks == 7 && test.present_count == 3 && paced && reported,
          "VFG software limits actual B-only output without dividing by the requested 4x");
    window.BeginResize();
    Check(test.physical->GetPrivateData(backend::NVIDIA_VFG_OUTPUT_LIMIT_DXGI, &size, &cap) == S_OK
              && cap.target_fps == 0 && cap.owner == backend::PacingOwner::UNCONFIRMED,
          "VFG resize releases the software cap and its ownership");

    OutputTimerObservation observation;
    OutputTimerObservation::active.store(&observation);
    const detours::Hook timer_hook{"test VFG obsolete output timer",
        reinterpret_cast<void**>(&OutputTimerObservation::native),
        reinterpret_cast<void*>(&OutputTimerObservation::Invoke), &OutputTimerObservation::record};
    const auto remove_timer_hook = [&](OutputTimerObservation*) {
      OutputTimerObservation::active.store(nullptr);
      detours::Detach(timer_hook);
    };
    const std::unique_ptr<OutputTimerObservation, decltype(remove_timer_hook)> timer_registration(
        &observation, remove_timer_hook);
    Check(detours::AttachAll(std::array{timer_hook}, &failed) == 1, "VFG observes the armed output timer");

    test.present_count = 0;
    test.settings.output_fps = 1;
    Check(window.EndResize(SDR_SPACE) == backend::WindowResult::READY, "VFG resumes with a one-second output interval");
    frame.source_epoch = 0;
    frame.source_sequence = 1;
    frame.color_version = 1;
    window.Prepare(frame, &receipt);
    Check(window.Present(0, 0, &receipt) == S_OK && receipt.backend_sequence == 8, "VFG accepts the 1 FPS seed B");
    ++frame.source_sequence;
    ++frame.color_version;
    window.Prepare(frame, &receipt);
    Check(window.Present(0, 0, &receipt) == S_OK && receipt.backend_sequence == 9
              && observation.armed.try_acquire_for(2s),
          "VFG accepts B while a real 1 FPS timer delays its physical submission");
    window.Query(&status);
    Check(status.accepted_app_presents == 9 && status.base_callbacks == 8,
          "VFG owes one real B before resize cancels the armed output wait");
    const auto drain_started = vfg::Clock::now();
    window.BeginResize();
    const auto drain_elapsed = vfg::Clock::now() - drain_started;
    window.Query(&status);
    std::cout << "VFG stale output timer resize_ms="
              << std::chrono::duration_cast<std::chrono::milliseconds>(drain_elapsed).count() << '\n';
    Check(drain_elapsed < 400ms && status.base_callbacks == 9 && test.present_count == 2
              && test.presents[1].entered >= drain_started
              && test.presents[1].entered - test.presents[0].entered < 1s,
          "VFG resize wakes the stale output timer and delivers the pending B exactly once");

    const auto cadence = std::make_shared<WorkerScript>();
    cadence->continuous = true;
    const auto texture = frame.complete_base->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes = 0;
    gpu->device->GetCopyableFootprints(&texture, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
    for (auto& input : cadence->images->inputs) {
      input = {.buffer = gpu->Buffer(bytes, D3D12_HEAP_TYPE_DEFAULT), .footprint = footprint};
    }
    for (size_t index = 0; index < GENERATED_COLORS.size(); ++index) {
      const auto color = gpu->Texture(WIDTH, HEIGHT, FORMAT);
      Upload(gpu, color.Get(), Pixels(WIDTH, GENERATED_COLORS[index]));
      auto& image = cadence->outputs[index];
      image = {.buffer = gpu->Buffer(bytes, D3D12_HEAP_TYPE_DEFAULT), .footprint = footprint};
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = image.buffer.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      gpu->Transition(color.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu->Transition(image.buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu->list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
      gpu->Transition(image.buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    }
    gpu->Submit();
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&cadence->images->input_ready)) == S_OK
              && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&cadence->images->image_ready)) == S_OK,
          "VFG source cadence uses real packed-input and generated-image fences");
    const auto unregister_worker = [](WorkerScript*) { worker_script.store(nullptr); };
    const std::unique_ptr<WorkerScript, decltype(unregister_worker)> worker_registration(cadence.get(), unregister_worker);
    worker_script.store(cadence);
    auto ready = cadence->ready.get_future();
    test.settings.output_fps = 104;
    test.present_count = 0;
    test.observe_native_present = true;
    vfg::AsyncWindow cadence_window(+[]() noexcept { return active->settings; });
    Check(cadence_window.Initialize(gpu->queue.Get(), output.Get(), test.physical.Get(), SDR_SPACE, nullptr, RunWorker) == S_OK
              && ready.wait_for(2s) == std::future_status::ready, "VFG source cadence worker ready");

    uint64_t accepted = 0;
    const auto await_bases = [&](uint64_t expected) {
      const auto deadline = vfg::Clock::now() + 2s;
      do {
        cadence_window.Query(&status);
        if (status.base_callbacks >= expected) return status.base_callbacks == expected;
        std::this_thread::sleep_for(1ms);
      } while (vfg::Clock::now() < deadline);
      return false;
    };
    const auto application_present = [&] {
      ++frame.source_sequence;
      ++frame.color_version;
      cadence_window.Prepare(frame, &receipt);
      Check(cadence_window.Present(0, 0, &receipt) == S_OK, "VFG accepts the next application source exactly once");
      return vfg::Clock::now();
    };
    const auto wait_for_batch = [&](uint64_t count, bool expect_only_b = false) {
      Check(await_bases(count) && status.accepted_app_presents == count && receipt.backend_sequence == count,
            "VFG returns one receipt and sends one B for the application source");
      const auto attempts = std::span(test.presents).first(test.present_count);
      const auto accepted_b = std::ranges::count_if(attempts, [](const auto& present) {
        return present.result == S_OK && (present.flags & DXGI_PRESENT_DO_NOT_WAIT) == 0;
      });
      const auto accepted_i = std::ranges::count_if(attempts, [](const auto& present) {
        return present.result == S_OK && (present.flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
      });
      Check(accepted_b == 1 && (!expect_only_b || accepted_i == 0), "VFG observes native physical B/I acceptance separately");
      test.present_count = 0;
      return accepted_i;
    };
    frame.source_epoch = 3;
    frame.source_sequence = frame.color_version = 0;
    const auto first_return = application_present();
    wait_for_batch(++accepted, true);
    auto waiting = std::async(std::launch::async, [&] { return application_present(); });
    ++accepted;
    Check(await_bases(accepted) && waiting.wait_for(0s) == std::future_status::timeout
              && status.accepted_app_presents == accepted,
          "VFG consumes the startup B while the application Present is source-paced");
    const auto second_return = waiting.get();
    wait_for_batch(accepted, true);
    Check(second_return - first_return >= 35ms && second_return - first_return < 65ms,
          "VFG begins 104/4 source pacing after the first B anchors the application clock");

    auto last_return = second_return;
    for (unsigned pair = 0; pair < 4; ++pair) {
      last_return = application_present();
      wait_for_batch(++accepted, true);
    }
    const auto base_only_return = application_present();
    wait_for_batch(++accepted, true);
    Check(base_only_return - last_return < 33ms && status.generated_callbacks == 0,
          "VFG drops the divided source budget after continuous physical B-only delivery while 104/4 stays selected");

    {
      std::unique_lock lock(cadence->worker->mutex);
      // Seed the deterministic mock's service estimate before publication so
      // recovery does not depend on which worker wins the first admission race.
      const vfg::Batch effective{.multiplier = test.settings.multiplier};
      for (auto& samples : cadence->worker->Timings(effective).playout_service_times) {
        samples.Record(2.);
      }
      cadence->publish_continuous_phases.store(true, std::memory_order_release);
    }
    unsigned groups_with_i = 0;
    for (unsigned attempt = 0; attempt < 6 && groups_with_i < 2; ++attempt) {
      // Give the physical consumer room for recovered I before measuring the
      // source budget again with back-to-back application calls.
      std::this_thread::sleep_for(55ms);
      application_present();
      const auto delivered_i = wait_for_batch(++accepted);
      if (delivered_i == 3) {
        groups_with_i = 2;
      } else {
        groups_with_i = (delivered_i > 0 ? groups_with_i + 1 : 0);
      }
    }
    Check(groups_with_i == 2, "VFG recovery is backed by physically accepted I, not by model publication alone");
    const auto recovery_anchor = application_present();
    ++accepted;
    const auto recovered_return = application_present();
    ++accepted;
    Check(await_bases(accepted) && receipt.backend_sequence == accepted && recovered_return - recovery_anchor >= 35ms
              && status.generated_callbacks != 0,
          "VFG restores the divided 104/4 application cadence after actual B/I delivery recovers");
    std::cout << "VFG source cadence startup_ms=" << vfg::Milliseconds(second_return - first_return)
              << " only_b_ms=" << vfg::Milliseconds(base_only_return - last_return)
              << " recovered_ms=" << vfg::Milliseconds(recovered_return - recovery_anchor)
              << " native_accepted_i=" << status.generated_callbacks << '\n';
    test.present_count = 0;

    test.settings.output_fps = 16;
    test.settings.multiplier = 2;
    const auto first_hot_return = application_present();
    wait_for_batch(++accepted);
    const auto second_hot_return = application_present();
    wait_for_batch(++accepted);
    const auto hot_interval = second_hot_return - first_hot_return;
    Check(hot_interval >= 105ms && hot_interval < 220ms,
          "VFG hot 4x to 2x uses the new source interval without resize");

    test.settings.output_fps = 0;
    const auto uncapped_start = vfg::Clock::now();
    Check(application_present() - uncapped_start < 85ms,
          "VFG hot zero cap clears the application source wait");
    wait_for_batch(++accepted);

    test.settings.output_fps = 16;
    application_present();
    wait_for_batch(++accepted);
    ++frame.source_sequence;
    ++frame.color_version;
    cadence_window.Prepare(frame, &receipt);
    const auto nonblocking_start = vfg::Clock::now();
    Check(cadence_window.Present(0, DXGI_PRESENT_DO_NOT_WAIT, &receipt) == DXGI_ERROR_WAS_STILL_DRAWING
              && vfg::Clock::now() - nonblocking_start < 85ms && receipt.backend_sequence == 0
              && receipt.first_read_value != 0 && receipt.source_epoch == frame.source_epoch
              && receipt.source_sequence == frame.source_sequence && receipt.color_version == frame.color_version,
          "VFG immediately defers acquisition of the same closed B while the explicit source budget is owed");
    const auto closed_snapshot = receipt.first_read_value;
    cadence_window.Query(&status);
    Check(status.accepted_app_presents == accepted && status.base_callbacks == accepted && status.last_source_epoch == frame.source_epoch
              && status.last_source_sequence + 1 == frame.source_sequence,
          "VFG budget busy advances neither application acceptance nor physical B");
    const auto retry_deadline = vfg::Clock::now() + 2s;
    HRESULT retry;
    do {
      retry = cadence_window.Present(0, DXGI_PRESENT_DO_NOT_WAIT, &receipt);
      if (retry != DXGI_ERROR_WAS_STILL_DRAWING) break;
      std::this_thread::sleep_for(1ms);
    } while (vfg::Clock::now() < retry_deadline);
    ++accepted;
    Check(retry == S_OK && receipt.backend_sequence == accepted && receipt.first_read_value == closed_snapshot
              && receipt.source_epoch == frame.source_epoch && receipt.source_sequence == frame.source_sequence
              && receipt.color_version == frame.color_version && await_bases(accepted)
              && status.last_source_epoch == frame.source_epoch && status.last_source_sequence == frame.source_sequence,
          "VFG accepts the original nonblocking B and snapshot once when the source budget opens");
    cadence_window.BeginResize();
    cadence_window.Query(&status);
    Check(status.accepted_app_presents == accepted && status.base_callbacks == accepted,
          "VFG source limit and hot changes preserve one physical B per accepted source");

    cadence->publish_continuous_phases.store(false, std::memory_order_release);
    test.settings.output_fps = 104;
    test.settings.multiplier = 4;
    ++frame.source_epoch;
    frame.source_sequence = frame.color_version = 0;
    test.present_count = 0;
    const auto generated_before_warmup = status.generated_callbacks;
    Check(cadence_window.EndResize(SDR_SPACE) == backend::WindowResult::READY, "VFG opens a fresh warm-up source");
    {
      std::shared_lock lock(cadence->worker->mutex);
      Check(cadence->worker->request.enabled && cadence->worker->availability == backend::VfgAvailability::WARMING
                && cadence->worker->images == nullptr,
            "VFG starts warm-up with the model request live and no images published");
    }
    const auto model_status = [&] {
      backend::VfgStatusDxgi published;
      UINT size = sizeof(published);
      Check(test.physical->GetPrivateData(backend::NVIDIA_VFG_STATUS_DXGI, &size, &published) == S_OK
                && size == sizeof(published),
            "VFG physical output publishes its actual model availability");
      return published;
    };
    vfg::Clock::time_point previous_warming_return;
    for (unsigned warm_b = 0; warm_b < 6; ++warm_b) {
      const auto warmed_return = application_present();
      wait_for_batch(++accepted, true);
      if (warm_b == 5) {
        Check(warmed_return - previous_warming_return < 33ms, "VFG long warm-up releases the divided source budget");
      }
      previous_warming_return = warmed_return;
    }
    const auto warming = model_status();
    Check(warming.availability == backend::VfgAvailability::WARMING && warming.multiplier == 4,
          "VFG stays warming across the physical B-only window");
    {
      std::unique_lock lock(cadence->worker->mutex);
      cadence->worker->images = cadence->images;
      cadence->worker->availability = backend::VfgAvailability::READY;
      cadence->worker->NotifyOutput();
    }
    const auto ready_anchor = application_present();
    wait_for_batch(++accepted, true);
    const auto ready_status = model_status();
    Check(ready_status.availability == backend::VfgAvailability::READY && ready_status.generation == warming.generation
              && ready_status.model == warming.model && ready_status.multiplier == warming.multiplier
              && status.last_source_epoch == frame.source_epoch && status.generated_callbacks == generated_before_warmup,
          "VFG observes READY in the same output generation before any I is published");
    const auto rearmed_return = application_present();
    wait_for_batch(++accepted, true);
    Check(rearmed_return - ready_anchor >= 35ms && rearmed_return - ready_anchor < 65ms,
          "VFG reacquires the 104/4 source budget immediately after observing READY");

    auto previous_ready_return = rearmed_return;
    for (unsigned ready_b = 0; ready_b < 4; ++ready_b) {
      const auto ready_return = application_present();
      wait_for_batch(++accepted, true);
      if (ready_b == 3) {
        Check(ready_return - previous_ready_return < 33ms && status.generated_callbacks == generated_before_warmup,
              "VFG READY rearms only once and sustained physical B-only delivery releases the budget again");
      }
      previous_ready_return = ready_return;
    }
    std::cout << "VFG warm-up READY rearm_ms=" << vfg::Milliseconds(rearmed_return - ready_anchor) << '\n';
    cadence_window.BeginResize();
  }
}

inline ComPtr<IDXGISwapChain4> OpenFrontend(Case* test, HWND window, DXGI_COLOR_SPACE_TYPE requested_space = SDR_SPACE) {
  auto description = DESCRIPTION;
  description.Format = test->format;
  if (test->streamline != nullptr) {
    description.Flags = 0;
  }
  const dxgi::CreateFrontendDx12 create{
      .window = {.queue = test->gpu->queue.Get(), .factory = test->gpu->factory.Get(),
                 .window = window, .description = &description, .color_space = requested_space},
      .functions = {
          .create = +[](const backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
            try {
              ComPtr<IDXGIFactory2> factory;
              ComPtr<IDXGISwapChain1> native;
              auto& physical = active->physical;
              auto output_description = *info->description;
              if (active->streamline != nullptr) {
                output_description.Flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
              }
              if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory)))
                  || FAILED(factory->CreateSwapChainForHwnd(info->queue, info->window, &output_description,
                        info->fullscreen, nullptr, &native))
                  || FAILED(native.As(&physical))
                  || (active->streamline != nullptr && FAILED(NexusTemporalBindXeFGApplicationLatency(physical.Get(), physical.Get())))
                  || FAILED(physical->SetPrivateData(backend::NVIDIA_VFG_PHYSICAL_OUTPUT,
                        sizeof(backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION), &backend::NVIDIA_VFG_PHYSICAL_OUTPUT_VERSION))) {
                return backend::WindowResult::FAILED;
              }
              auto window_owner = std::make_unique<vfg::Window>(+[]() noexcept { return active->settings; });
              native_present = reinterpret_cast<NativePresent>((*reinterpret_cast<void***>(physical.Get()))[8]);
              size_t failed = 0;
              if (detours::AttachAll(std::array{PresentHook()}, &failed) != 1) return backend::WindowResult::FAILED;
              active->physical_bound = true;
              const auto initialized = (active->fake_worker
                  ? window_owner->Initialize(info->queue, physical.Get(), info->color_space, nullptr, &RunWorker,
                                             nullptr, nullptr, nullptr, nullptr, active->streamline)
                  : window_owner->Initialize(info->queue, physical.Get(), info->color_space, info->library_path));
              if (FAILED(initialized)) {
                return backend::WindowResult::FAILED;
              }
              active->window_color_space = info->color_space;
              physical.CopyTo(output);
              active->window_owner = window_owner.get();
              *owner = window_owner.release();
              return backend::WindowResult::READY;
            } catch (...) {
              return backend::WindowResult::FAILED;
            }
          },
          .prepare = +[](void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
            try {
              const auto input_time = std::exchange(active->source_time, std::nullopt);
              const auto now = input_time.value_or(vfg::Clock::now());
              auto* window = static_cast<vfg::Window*>(owner);
              if (active->omit_media_scene || active->media_clean_scene != nullptr) {
                Check(frame->complete_base != nullptr && frame->final_color == frame->complete_base && frame->ui == nullptr,
                      "VFG frontend supplies the closed media base");
                auto media_frame = *frame;
                // AsyncWindow omits the scene texture when both color roles alias the closed base.
                media_frame.final_color = active->media_clean_scene;
                return window->Prepare(media_frame, receipt, now);
              }
              return window->Prepare(*frame, receipt, now);
            } catch (...) {
              return receipt->result = backend::WindowResult::FAILED;
            }
          },
          .disable = +[](void* owner) noexcept { static_cast<vfg::Window*>(owner)->Disable(); },
          .observe_present = +[](void*, HRESULT) noexcept {},
          .begin_resize = +[](void* owner) noexcept { static_cast<vfg::Window*>(owner)->BeginResize(); },
          .end_resize = +[](void* owner, DXGI_COLOR_SPACE_TYPE space) noexcept {
            return static_cast<vfg::Window*>(owner)->EndResize(space);
          },
          .query = +[](void* owner, backend::WindowStatusDx12* status) noexcept { static_cast<vfg::Window*>(owner)->Query(status); },
          .destroy = +[](void* owner) noexcept { delete static_cast<vfg::Window*>(owner); },
          .present = +[](void* owner, UINT sync, UINT flags, backend::WindowReceiptDx12* receipt) noexcept {
            if (auto* publication = (active != nullptr ? std::exchange(active->phase_before_present, nullptr) : nullptr);
                publication != nullptr) {
              // Prime the mock after Prepare closes the input, before entering the nonblocking owner call.
              if (publication->wait_for(1s) != std::future_status::ready) return E_FAIL;
            } else if (active != nullptr && active->streamline != nullptr && receipt->generation_scheduled) {
              // Keep the complete-group case independent of WARP's scheduling latency.
              const auto script = worker_script.load();
              auto& worker = *script->worker;
              std::unique_lock lock(worker.mutex);
              if (!worker.wake.wait_for(lock, 1s, [&] {
                    return worker.active_batch == nullptr && (worker.jobs.empty()
                        || (script->bank_count != 0 && script->NextBank() == script->bank_count));
                  })) {
                return E_FAIL;
              }
            }
            return static_cast<vfg::Window*>(owner)->Present(sync, flags, receipt);
          }},
      .callbacks = {
          .prepare = +[](const dxgi::Dx12SourceFrame* source, backend::WindowFrameDx12* frame, void* context) noexcept {
             auto& test = *static_cast<Case*>(context);
             ++test.preparations;
            frame->source_epoch = source->buffer_generation;
            frame->source_sequence = source->application_attempt;
            frame->color_version = source->application_attempt;
             frame->frame_time_ms = test.frame_time_ms;
             frame->media = test.media;
            frame->enabled = true;
            return true;
          },
          .submitted = +[](const dxgi::Dx12SourceFrame* source, const backend::WindowReceiptDx12* receipt,
                           HRESULT result, void* context) noexcept {
            auto& test = *static_cast<Case*>(context);
            const Submission submission{.receipt = *receipt, .attempt = source->application_attempt, .result = result,
                                        .source_format = source->closed_color->GetDesc().Format, .source_space = source->color_space};
            if (result == S_OK) test.last_accepted_submission = submission;
            if (test.submission_count < test.submissions.size()) {
              test.submissions[test.submission_count++] = submission;
            }
          },
          .context = test}};
  ComPtr<IDXGISwapChain4> frontend;
  void* owner = nullptr;
  Check(NexusTemporalCreateNvidiaVfgFrontendDx12(&create, &owner, &frontend) == backend::WindowResult::READY,
        "VFG real DXGI frontend with isolated application buffers");
  if (requested_space != SDR_SPACE) {
    Check(frontend->SetColorSpace1(requested_space) == S_OK, "VFG real DXGI HDR color space");
  }
  return frontend;
}

inline backend::VfgStatusDxgi Status(IDXGISwapChain4* frontend) {
  backend::VfgStatusDxgi result;
  UINT size = sizeof(result);
  Check(frontend->GetPrivateData(backend::NVIDIA_VFG_STATUS_DXGI, &size, &result) == S_OK
            && size == sizeof(result), "VFG generation and presentation status");
  return result;
}

inline void CheckPresent(const Case& test, size_t index, HRESULT result,
                         const std::vector<uint8_t>& pixels, const char* message) {
  if (test.capture_error != nullptr) std::rethrow_exception(test.capture_error);
  Check(index < test.present_count, message);
  const auto& observed = test.presents[index];
  const UINT expected_index = (result == S_OK ? (observed.before + 1) % BUFFERS : observed.before);
  Check(observed.result == result && observed.format == test.format
            && observed.pixels == pixels && observed.after == expected_index, message);
}

inline void Upload(d3d12_test::Gpu* gpu, ID3D12Resource* resource, const std::vector<uint8_t>& pixels) {
  auto transfer = gpu->CreateTextureTransfer(resource);
  gpu->Transition(resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  gpu->UploadTexture(resource, transfer, pixels.data(), pixels.size(), transfer.row_bytes);
  gpu->Transition(resource, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
}

enum class FixtureCase { ORDINARY, MEDIA_CAPTION, MEDIA_EMPTY, MEDIA_FULL_COLOR, LATE_FIRST_PHASE, GENERATED_RETRY,
                         NONBLOCKING, DBL_BUSY, ORDERED_INPUT, QUEUED_INPUT, FINISHED_INPUT_PENDING,
                         LATE_FIRST_PHASE_PROJECTED_CLOCK, STREAMLINE_2X, STREAMLINE_3X, STREAMLINE_PARTIAL, STREAMLINE_RATE,
                         STREAMLINE_PARTIAL_BUSY, STREAMLINE_DIRECT_2X, STREAMLINE_DIRECT_3X,
                         STREAMLINE_RETIRE, STREAMLINE_RETIRE_PRIVATE };

inline void SubmitBase(Case* test, IDXGISwapChain4* frontend, const std::vector<uint8_t>& pixels, UINT flags = 0,
                       HRESULT expected = S_OK) {
  ComPtr<ID3D12Resource> app;
  Check(frontend->GetBuffer(frontend->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&app)) == S_OK, "fixture B buffer");
  Upload(test->gpu, app.Get(), pixels);
  test->gpu->Submit();
  test->application_present_begin = vfg::Clock::now();
  const auto result = frontend->Present(0, flags);
  if (result != expected) {
    std::cerr << "VFG fixture B flags=" << flags << " expected=" << expected << " result=" << result
              << " physical_calls=" << test->present_count << " submissions=" << test->submission_count
              << " scripted_busy_remaining=" << test->busy_physical_calls << '\n';
  }
  Check(result == expected, "fixture B result");
}

inline void SubmitBase(Case* test, IDXGISwapChain4* frontend, const Pixel& color, UINT flags = 0, HRESULT expected = S_OK) {
  SubmitBase(test, frontend, Pixels(WIDTH, color), flags, expected);
}

struct MediaColorClock {
  using GetStatistics = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, DXGI_FRAME_STATISTICS*);
  static inline GetStatistics native_statistics = nullptr;
  static inline detours::Record record;

  static HRESULT STDMETHODCALLTYPE Observe(IDXGISwapChain4* chain, DXGI_FRAME_STATISTICS* statistics) {
    // A QPC-scripted color-flow case has no display scan feedback. Let the
    // separate fixed-slot fixture provide controlled refresh observations.
    if (active != nullptr && active->physical.Get() == chain) return DXGI_ERROR_UNSUPPORTED;
    return native_statistics(chain, statistics);
  }
};

inline void RunMediaPhases(Case* test, IDXGISwapChain4* frontend, FixtureCase scenario) {
  const bool full_color = scenario == FixtureCase::MEDIA_FULL_COLOR;
  const detours::Hook clock{"test VFG media color clock", reinterpret_cast<void**>(&MediaColorClock::native_statistics),
      reinterpret_cast<void*>(&MediaColorClock::Observe), &MediaColorClock::record};
  auto stop_clock = [&](Case*) { detours::Detach(clock); };
  std::unique_ptr<Case, decltype(stop_clock)> clock_scope(nullptr, stop_clock);
  if (full_color) {
    auto** vtable = *reinterpret_cast<void***>(test->physical.Get());
    MediaColorClock::native_statistics = reinterpret_cast<MediaColorClock::GetStatistics>(vtable[16]);
    size_t failed = 0;
    Check(detours::AttachAll(std::array{clock}, &failed) == 1, "VFG media color uses the scripted source clock");
    clock_scope.reset(test);
  }
  constexpr std::array<Pixel, 3> SCENES{{{41, 75, 112, 255}, {92, 26, 37, 255}, {22, 106, 24, 255}}};
  constexpr Pixel CAPTION{211, 191, 168, 255};
  auto* gpu = test->gpu;
  std::array<ComPtr<ID3D12Resource>, SCENES.size()> clean;
  ComPtr<ID3D12Resource> layer;
  if (!full_color) {
    for (size_t i = 0; i < clean.size(); ++i) {
      clean[i] = gpu->Texture(WIDTH, HEIGHT, FORMAT);
      Upload(gpu, clean[i].Get(), Pixels(WIDTH, SCENES[i]));
    }
    if (scenario == FixtureCase::MEDIA_CAPTION) {
      layer = gpu->Texture(WIDTH, HEIGHT, FORMAT);
      Upload(gpu, layer.Get(), Pixels(WIDTH, CLEAR_PIXEL, &CAPTION));
    }
    gpu->Submit();
  } else {
    clean[1] = gpu->Texture(WIDTH, HEIGHT, FORMAT);
    Upload(gpu, clean[1].Get(), Pixels(WIDTH, SCENES[1]));
    gpu->Submit();
  }
  LARGE_INTEGER frequency{}, qpc{};
  Check(QueryPerformanceFrequency(&frequency) && QueryPerformanceCounter(&qpc), "media fixture clock");
  const auto interval = frequency.QuadPart * 4 / 5;
  const auto first_due = qpc.QuadPart - interval / 8;
  test->media = {.identified = true, .base_due_qpc = first_due, .clock = 1};
  test->omit_media_scene = full_color;
  test->media_clean_scene = clean[0].Get();
  const auto seed = (full_color ? MediaTile(0) : Pixels(WIDTH, SCENES[0]));
  SubmitBase(test, frontend, seed);
  CheckPresent(*test, 0, S_OK, seed, "first media B keeps the full scene");
  Check(test->present_count == 1 && !test->submissions[0].receipt.generation_scheduled,
        "first media B seeds timing without scheduling a generated frame");

  test->media.base_due_qpc += interval;
  const auto buffer_index = frontend->GetCurrentBackBufferIndex();
  ComPtr<ID3D12Resource> application;
  Check(frontend->GetBuffer(buffer_index, IID_PPV_ARGS(&application)) == S_OK, "media host GUI application buffer");
  const backend::HostGuiDrawDx12 draw{.frontend = frontend, .queue = gpu->queue.Get(),
      .complete_base = application.Get(), .buffer_index = buffer_index};
  Check(dxgi::ObserveHostGuiDx12(&draw) != 0, "host GUI is observed on the second media base");
  test->media_clean_scene = clean[1].Get();
  if (full_color) {
    // Both bases are complete. Only the second endpoint also carries a separate clean scene.
    test->omit_media_scene = false;
    const auto multiplier = test->settings.multiplier;
    const auto base = MediaTile(multiplier);
    SubmitBase(test, frontend, base);
    Check(test->submissions[1].receipt.generation_scheduled && test->present_count == multiplier + 1,
          "same-stage complete bases present every phase despite one extra clean scene and unknown midpoint UI");
    for (uint32_t phase = 1; phase < multiplier; ++phase) {
      Check((test->presents[phase].flags & DXGI_PRESENT_DO_NOT_WAIT) != 0,
            "full-color media phase reaches physical DXGI Present as generated");
      CheckPresent(*test, phase, S_OK, MediaTile(phase), "full-color media presents the exact temporal tile in order");
    }
    CheckPresent(*test, multiplier, S_OK, base, "full-color media preserves the following base tile");

    test->media_clean_scene = nullptr;
    test->media.interpolation_ui_known = true;
    const auto repeated = MediaTile(multiplier + 1);
    SubmitBase(test, frontend, repeated);
    CheckPresent(*test, multiplier + 1, S_OK, repeated, "non-advancing media timestamp retains full B");
    Check(test->present_count == multiplier + 2 && !test->submissions[2].receipt.generation_scheduled,
          "same-stage full color requires an advancing timestamp");

    test->media.base_due_qpc = 0;
    const auto missing = MediaTile(multiplier + 2);
    SubmitBase(test, frontend, missing);
    CheckPresent(*test, multiplier + 2, S_OK, missing, "missing media timestamp retains full B");
    Check(test->present_count == multiplier + 3 && !test->submissions[3].receipt.generation_scheduled,
          "same-stage full color requires a trusted timestamp");
    return;
  }

  test->media.interpolation_ui_known = true;
  test->media.interpolation_ui = layer.Get();
  const auto base = Pixels(WIDTH, SCENES[1], layer != nullptr ? &CAPTION : nullptr);
  SubmitBase(test, frontend, base);
  const bool scheduled = test->submissions[1].receipt.generation_scheduled;
  if (!scheduled || test->present_count != 3) {
    std::cerr << "VFG media scheduled=" << scheduled << " physical_calls=" << test->present_count;
    for (size_t index = 0; index < test->present_count; ++index) {
      const auto& physical = test->presents[index];
      std::cerr << " [flags=" << physical.flags << " result=" << physical.result << " format=" << physical.format << ']';
    }
    std::cerr << '\n';
  }
  Check(scheduled, "media 4x schedules its trusted midpoint");
  Check(test->present_count == 3, "media 4x presents one midpoint and one B before the next source");
  Check((test->presents[1].flags & DXGI_PRESENT_DO_NOT_WAIT) != 0, "media 4x physically attempts its generated midpoint");
  CheckPresent(*test, 1, S_OK, Pixels(WIDTH, GENERATED_COLORS[1], layer != nullptr ? &CAPTION : nullptr),
               "4x separated media presents only the trusted midpoint with its exact layer");
  CheckPresent(*test, 2, S_OK, base, "media midpoint leaves the source B untouched");

  test->media_clean_scene = clean[2].Get();
  test->media.clock = 2;
  test->media.base_due_qpc += interval;
  test->media.interpolation_ui = nullptr;
  const auto unrelated_clock = Pixels(WIDTH, SCENES[2], &CAPTION);
  SubmitBase(test, frontend, unrelated_clock);
  CheckPresent(*test, 3, S_OK, unrelated_clock, "separated media with a different clock retains full B");
  Check(test->present_count == 4 && !test->submissions[2].receipt.generation_scheduled,
        "separated media does not generate across unrelated clocks");
}

inline void RunLateFirstPhase(Case* test, IDXGISwapChain4* frontend, FixtureCase scenario,
                              std::future<std::shared_ptr<vfg::Batch>>* publication) {
  const bool retry_generated = scenario == FixtureCase::GENERATED_RETRY;
  const bool projected_clock = retry_generated || scenario == FixtureCase::LATE_FIRST_PHASE_PROJECTED_CLOCK;
  constexpr Pixel BASE_A{53, 69, 94, 255}, BASE_B{185, 29, 69, 255};
  const auto source_clock = vfg::Clock::now();
  if (projected_clock) test->source_time = source_clock - 400ms;
  // The retry case puts the previous endpoint's exact pixels in I1's output.
  SubmitBase(test, frontend, (retry_generated ? GENERATED_COLORS[0] : BASE_A));
  std::this_thread::sleep_for(80ms);
  if (projected_clock) test->source_time = source_clock;
  if (retry_generated) test->phase_before_present = publication;
  test->busy_next_generated = retry_generated;
  SubmitBase(test, frontend, BASE_B);
  if (!retry_generated) {
    const auto pixels = Pixels(WIDTH, BASE_B);
    const bool published = publication->wait_for(0ms) == std::future_status::ready;
    if (published || test->present_count != 2 || test->presents[1].pixels != pixels || test->presents[1].result != S_OK) {
      std::cerr << "VFG late first I projected_clock=" << projected_clock
                << " physical_calls=" << test->present_count << " published_at_return=" << published;
      for (size_t index = 0; index < test->present_count; ++index) {
        const auto& call = test->presents[index];
        std::cerr << " [flags=" << call.flags << " result=" << call.result
                  << " entry_from_B1_app_ms=" << vfg::Milliseconds(call.entered - test->application_present_begin)
                  << " before=" << call.before << " after=" << call.after
                  << " matches_B1=" << (call.pixels == pixels)
                  << " matches_I1=" << (call.pixels == Pixels(WIDTH, GENERATED_COLORS[0])) << ']';
      }
      std::cerr << '\n';
    }
    CheckPresent(*test, 1, S_OK, pixels, "VFG directly sends B before the late phase is GPU-ready");
    Check(test->present_count == 2 && !published, "VFG sends B without awaiting an unpublished phase merely to fill a slot");
    std::cout << "PASS VFG cold B precedes unpublished I projected_clock=" << projected_clock
              << " B_entry_from_B1_app_ms=" << vfg::Milliseconds(test->presents[1].entered - test->application_present_begin)
              << " physical_B_interval_ms=" << vfg::Milliseconds(test->presents[1].entered - test->presents[0].entered) << '\n';
    return;
  }
  const auto generated_pixels = Pixels(WIDTH, GENERATED_COLORS[0]);
  const size_t accepted_phase = (retry_generated ? 2 : 1);
  if (retry_generated) {
    CheckPresent(*test, 1, DXGI_ERROR_WAS_STILL_DRAWING, generated_pixels, "VFG physical I1 returns busy once");
  }
  CheckPresent(*test, accepted_phase, S_OK, generated_pixels,
               "VFG presents the late I1 before B");
  CheckPresent(*test, accepted_phase + 1, S_OK, Pixels(WIDTH, BASE_B), "late VFG phase preserves the base");
  Check(test->present_count == accepted_phase + 2, "VFG skips the unpublished I2");
  if (retry_generated) {
    Check(test->presents[1].before == test->presents[2].before
              && (test->presents[1].flags & DXGI_PRESENT_DO_NOT_WAIT) != 0
              && test->presents[1].flags == test->presents[2].flags
              && Status(frontend).generated_presents == 1,
          "VFG retries the same unflipped I1 buffer and records exactly one generated acceptance");
    Check(test->presents[0].pixels == test->presents[accepted_phase].pixels
              && test->presents[accepted_phase].pixels != test->presents[accepted_phase + 1].pixels,
          "VFG submits a GPU-ready I1 matching the previous endpoint's pixels before the distinct B1");
    Check(test->submission_count == 2 && test->preparations == 2 && test->submissions[1].receipt.generation_scheduled
              && test->submissions[1].receipt.first_read_value == test->submissions[0].receipt.first_read_value + 2,
          "VFG retry uses one physical I1 copy and one B copy");
  }
}

inline void RunNonblocking(Case* test, IDXGISwapChain4* frontend, HANDLE frame_capacity) {
  constexpr Pixel BASE_A{53, 69, 94, 255}, BASE_B{185, 29, 69, 255};
  SubmitBase(test, frontend, BASE_A);
  Check(WaitForSingleObject(frame_capacity, 5000) == WAIT_OBJECT_0, "VFG physical capacity for nonblocking B");
  SubmitBase(test, frontend, BASE_B, DXGI_PRESENT_DO_NOT_WAIT);
  CheckPresent(*test, 1, S_OK, Pixels(WIDTH, BASE_B), "VFG nonblocking B does not need a generated phase");
  Check(test->present_count == 2 && test->submission_count == 2 && test->submissions[1].receipt.generation_scheduled
            && (test->presents[1].flags & DXGI_PRESENT_DO_NOT_WAIT) != 0 && Status(frontend).generated_presents == 0,
        "VFG preserves DO_NOT_WAIT and delivers only B while the worker withholds all phases");
  // The fake worker holds all phase receipts. A phase wait would spend the
  // multi-second pacing window before even reaching the physical B call.
  Check(test->presents[1].entered - test->application_present_begin < 1s,
        "VFG nonblocking Present reaches the real B call without waiting for the phase deadline");
}

inline void RunDoubleBusy(Case* test, IDXGISwapChain4* frontend, HANDLE frame_capacity,
                          std::future<std::shared_ptr<vfg::Batch>>* phases_published) {
  constexpr Pixel BASE_A{53, 69, 94, 255}, BASE_B{185, 29, 69, 255};
  constexpr UINT FLAGS = DXGI_PRESENT_DO_NOT_WAIT;
  const auto source_clock = vfg::Clock::now();
  test->source_time = source_clock - 800ms;
  SubmitBase(test, frontend, BASE_A);
  Check(WaitForSingleObject(frame_capacity, 5000) == WAIT_OBJECT_0, "VFG physical capacity before double-busy fixture");
  std::this_thread::sleep_until(test->presents[0].entered + 240ms);
  test->source_time = source_clock;
  test->phase_before_present = phases_published;
  test->busy_physical_calls = 2;
  const auto app_index = frontend->GetCurrentBackBufferIndex();
  SubmitBase(test, frontend, BASE_B, FLAGS, DXGI_ERROR_WAS_STILL_DRAWING);
  const auto i1 = Pixels(WIDTH, GENERATED_COLORS[0]);
  const auto base = Pixels(WIDTH, BASE_B);
  // DO_NOT_WAIT can retain the prepared I1 when the real copy finishes
  // before its predicted submission time. Neither scripted busy has fired.
  const bool staged = test->present_count == 1;
  if (staged) {
    Check(test->busy_physical_calls == 2 && test->preparations == 2 && test->submission_count == 2
              && frontend->GetCurrentBackBufferIndex() == app_index,
          "VFG retains the application attempt before the first physical call");
    Check(frontend->Present(0, FLAGS) == DXGI_ERROR_WAS_STILL_DRAWING,
          "VFG reports the first physical busy after staging I1");
  }
  CheckPresent(*test, 1, DXGI_ERROR_WAS_STILL_DRAWING, i1, "VFG scripted nonblocking I1 busy");
  Check(frontend->Present(0, FLAGS) == DXGI_ERROR_WAS_STILL_DRAWING, "VFG reports a second physical busy result");
  CheckPresent(*test, 2, DXGI_ERROR_WAS_STILL_DRAWING, i1, "VFG keeps the same nonblocking I1 on the second busy retry");
  Check(test->busy_physical_calls == 0 && test->present_count == 3 && test->submission_count == (staged ? 4u : 3u)
            && test->submissions[1].attempt == test->submissions[test->submission_count - 1].attempt
            && test->submissions[1].receipt.generation_scheduled && frontend->GetCurrentBackBufferIndex() == app_index,
        "VFG retains the application frame when both physical submissions are busy");

  const auto third = frontend->Present(0, FLAGS);
  Check(third == S_OK || third == DXGI_ERROR_WAS_STILL_DRAWING, "VFG nonblocking retry can still owe B after I1");
  CheckPresent(*test, 3, S_OK, i1, "VFG accepts the same I1 exactly once");
  if (third == DXGI_ERROR_WAS_STILL_DRAWING) {
    const auto limit = vfg::Clock::now() + 1s;
    HRESULT next = DXGI_ERROR_WAS_STILL_DRAWING;
    while (next == DXGI_ERROR_WAS_STILL_DRAWING && vfg::Clock::now() < limit) {
      std::this_thread::sleep_for(1ms);
      next = frontend->Present(0, FLAGS);
    }
    Check(next == S_OK, "VFG eventually accepts the original B on a later nonblocking opportunity");
  }
  CheckPresent(*test, 4, S_OK, base, "VFG accepts the original B after I1");
  const auto& first = test->submissions[0].receipt;
  const auto& last_accepted = test->last_accepted_submission;
  const auto& last = last_accepted.receipt;
  const auto current = frontend->GetCurrentBackBufferIndex();
  const auto generated = Status(frontend).generated_presents;
  const bool preserved = test->present_count == 5 && test->submission_count >= 4 && test->preparations == 2
      && test->submissions[1].attempt == test->submissions[2].attempt
      && last_accepted.attempt == test->submissions[1].attempt && last_accepted.result == S_OK
      && test->presents[1].before == test->presents[2].before && test->presents[2].before == test->presents[3].before
      && last.first_read_fence == first.first_read_fence && last.first_read_value == first.first_read_value + 2
      && current == (app_index + 1) % BUFFERS && generated == 1;
  auto& details = preserved ? std::cout : std::cerr;
  details << "VFG double busy physical_calls=" << test->present_count << " recorded_submissions=" << test->submission_count
              << " preparations=" << test->preparations << " attempts=" << test->submissions[1].attempt
              << ',' << test->submissions[2].attempt << ',' << last_accepted.attempt
              << " final_hresult=" << last_accepted.result << " I_buffers=" << test->presents[1].before
              << ',' << test->presents[2].before << ',' << test->presents[3].before
              << " same_read_fence=" << (last.first_read_fence == first.first_read_fence)
              << " B_read_values=" << first.first_read_value << ',' << last.first_read_value
              << " app_index_before=" << app_index << " app_index_after=" << current << " generated=" << generated << '\n';
  Check(preserved, "VFG retries one application attempt with one I1 recopy and one B copy");
}

inline void RunPhaseLifecycle(d3d12_test::Gpu* gpu, HWND window, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE color_space,
                              FixtureCase scenario = FixtureCase::ORDINARY) {
  Check(active == nullptr && IsWindow(window), "VFG requires an unused real HWND fixture");
  const auto frame_pixels = [format](UINT width, const Pixel& scene, const Pixel* left = nullptr) {
    if (format != HDR10_FORMAT) return Pixels(width, scene, left);
    const auto pack = [](const Pixel& rgba) -> Pixel {
      // Preserve independent R/G/B codes in all ten bits and explicit A2.
      const auto rgb10 = [](uint8_t value) { return (static_cast<uint32_t>(value) * 1023u + 127u) / 255u; };
      const uint32_t word = rgb10(rgba[0]) | (rgb10(rgba[1]) << 10) | (rgb10(rgba[2]) << 20)
          | (((static_cast<uint32_t>(rgba[3]) * 3u + 127u) / 255u) << 30);
      return {static_cast<uint8_t>(word), static_cast<uint8_t>(word >> 8),
              static_cast<uint8_t>(word >> 16), static_cast<uint8_t>(word >> 24)};
    };
    if (left == nullptr) return Pixels(width, pack(scene));
    const auto packed_left = pack(*left);
    return Pixels(width, pack(scene), &packed_left);
  };
  const auto script = std::make_shared<WorkerScript>();
  auto ready = script->ready.get_future();
  auto exited = script->exited.get_future();
  auto phases_published = script->phases_published.get_future();
  auto& images = *script->images;
  const auto image_template = gpu->Texture(WIDTH, HEIGHT, format);
  const auto texture = image_template->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  UINT64 required_bytes = 0;
  gpu->device->GetCopyableFootprints(&texture, 0, 1, 0, &footprint, nullptr, nullptr, &required_bytes);
  const auto bytes = footprint.Offset + static_cast<UINT64>(footprint.Footprint.RowPitch) * HEIGHT;
  Check(bytes >= required_bytes && footprint.Footprint.RowPitch > WIDTH * sizeof(Pixel), "VFG padded footprint");
  const auto allocate = [&] {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = bytes, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    vfg::SharedImage result{.footprint = footprint};
    Check(SUCCEEDED(gpu->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&result.buffer))), "VFG staging image buffer");
    return result;
  };
  for (auto& input : images.inputs) input = allocate();
  for (size_t phase = 0; phase < GENERATED_COLORS.size(); ++phase) {
    auto& output = script->outputs[phase];
    output = allocate();
    const auto upload = gpu->Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
    const auto pixels = (scenario == FixtureCase::MEDIA_FULL_COLOR ? MediaTile(static_cast<uint32_t>(phase + 1))
                                                                   : frame_pixels(WIDTH, GENERATED_COLORS[phase]));
    const D3D12_RANGE no_reads{};
    uint8_t* mapped = nullptr;
    Check(SUCCEEDED(upload->Map(0, &no_reads, reinterpret_cast<void**>(&mapped))), "VFG fake image upload");
    std::memset(mapped, 0, static_cast<size_t>(bytes));
    for (UINT row = 0; row < HEIGHT; ++row) {
      std::memcpy(mapped + footprint.Offset + row * footprint.Footprint.RowPitch,
                  pixels.data() + row * WIDTH * sizeof(Pixel), WIDTH * sizeof(Pixel));
    }
    upload->Unmap(0, nullptr);
    gpu->Retain(upload.Get());
    gpu->Transition(output.buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu->list->CopyResource(output.buffer.Get(), upload.Get());
    gpu->Transition(output.buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  }
  gpu->Submit();
  Check(SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&images.input_ready)))
            && SUCCEEDED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&images.image_ready))),
        "VFG real input and phase fences");
  images.compositor_ready = images.compositor.Initialize(gpu->device.Get(), format).result
      == backend::fg_ui_composition::Result::READY;
  Check(images.compositor_ready, "VFG real GUI compositor");

  Case test{.gpu = gpu, .format = format, .fake_worker = true};
  const bool partial_busy = scenario == FixtureCase::STREAMLINE_PARTIAL_BUSY;
  const bool partial = scenario == FixtureCase::STREAMLINE_PARTIAL || partial_busy;
  const bool live_rate = scenario == FixtureCase::STREAMLINE_RATE;
  const bool fixed_two = scenario == FixtureCase::STREAMLINE_2X || scenario == FixtureCase::STREAMLINE_DIRECT_2X;
  const bool fixed_three = scenario == FixtureCase::STREAMLINE_3X || scenario == FixtureCase::STREAMLINE_DIRECT_3X;
  if (fixed_two || fixed_three || partial || live_rate) {
    test.streamline = std::make_shared<StreamlineSession>(gpu);
    test.streamline->surface = texture;
    test.streamline->space = color_space;
    test.streamline->EnableLiveMultiplier(true);
    test.settings.multiplier = (fixed_two || live_rate) ? 2 : 3;
    script->continuous = !partial;
    script->restore_surface = fixed_two;
    if (scenario == FixtureCase::STREAMLINE_DIRECT_2X || scenario == FixtureCase::STREAMLINE_DIRECT_3X) {
      script->bank_count = fixed_two ? 2 : 1;
      test.streamline->buffers = script->outputs;
    }
    script->publish_continuous_phases.store(true);
  }
  const bool finished_input_pending = scenario == FixtureCase::FINISHED_INPUT_PENDING;
  const bool queued_input = scenario == FixtureCase::QUEUED_INPUT || finished_input_pending;
  if (scenario == FixtureCase::ORDERED_INPUT || queued_input) {
    test.settings.multiplier = 2;
    test.mock_physical_present = true;
  }
  const bool late_first_phase = scenario == FixtureCase::LATE_FIRST_PHASE || scenario == FixtureCase::LATE_FIRST_PHASE_PROJECTED_CLOCK;
  if (late_first_phase) {
    test.settings.multiplier = 3;
    test.frame_time_ms = 300.f;
    // With unknown refresh, the former 200 ms cutoff expired before the simulated Run started.
    script->first_phase_prepare_delay = 210ms;
    script->first_phase_delay = 15ms;
  } else if (scenario == FixtureCase::GENERATED_RETRY) {
    test.settings.multiplier = 3;
    test.frame_time_ms = 180.f;
    script->first_phase_delay = 50ms;
  }
  if (scenario == FixtureCase::NONBLOCKING) {
    test.frame_time_ms = 3000.f;
    script->withhold_phases = true;
  }
  active = &test;
  worker_script.store(script);
  bool release_requested = false;
  const auto release = [&] {
    if (!release_requested) {
      script->release.release();
      release_requested = true;
    }
  };
  const auto cleanup = [&](Case*) {
    release();
    if (test.physical_bound) {
      exited.wait_for(10s);
      detours::Detach(PresentHook());
    }
    active = nullptr;
    worker_script.store(nullptr);
  };
  const std::unique_ptr<Case, decltype(cleanup)> scope(&test, cleanup);
  if (scenario == FixtureCase::STREAMLINE_RETIRE || scenario == FixtureCase::STREAMLINE_RETIRE_PRIVATE) {
    // Exercise the physical owner's final drain directly. A frontend also
    // begins a resize during teardown and would inject an earlier timeout.
    test.settings.multiplier = 2;
    ComPtr<IDXGISwapChain1> physical;
    ComPtr<ID3D12Fence> gate;
    Check(gpu->factory->CreateSwapChainForHwnd(gpu->queue.Get(), window, &DESCRIPTION, nullptr, nullptr, &physical) == S_OK
              && SUCCEEDED(physical.As(&test.physical))
              && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)) == S_OK,
          "VFG Streamline creates a physical chain and a separate provider read gate");
    const auto unblock = [&](ID3D12Fence* fence) {
      fence->Signal(1);
      vfg::Window::TryRetireStreamline(gpu->device.Get());
    };
    const std::unique_ptr<ID3D12Fence, decltype(unblock)> release_gate(gate.Get(), unblock);
    auto* const graphics_context = (scenario == FixtureCase::STREAMLINE_RETIRE ? gpu->device.Get() : nullptr);
    const auto present_pair = [&](const std::shared_ptr<WorkerScript>& model, ID3D12Fence* held) {
      worker_script.store(model);
      model->continuous = true;
      model->publish_continuous_phases.store(true);
      auto session = std::make_shared<StreamlineSession>(gpu);
      session->surface = texture;
      session->buffers = model->outputs;
      session->held_input = held;
      {
        vfg::Window owner(+[]() noexcept { return active->settings; });
        Check(owner.Initialize(gpu->queue.Get(), test.physical.Get(), color_space, nullptr, &RunWorker,
                               nullptr, nullptr, nullptr, graphics_context, session) == S_OK
                  && owner.AdoptStreamline() == session.get() && ready.wait_for(5s) == std::future_status::ready,
              "VFG Streamline adopts the new session on the exact graphics device");
        for (uint64_t sequence = 1; sequence <= 2; ++sequence) {
          Upload(gpu, image_template.Get(), Pixels(WIDTH, GENERATED_COLORS[sequence]));
          gpu->Submit();
          session->source = {.buffer_generation = 1, .application_attempt = sequence};
          backend::WindowFrameDx12 frame{.final_color = image_template.Get(), .color_state = D3D12_RESOURCE_STATE_COMMON,
              .producer_fence = gpu->fence.Get(), .producer_value = gpu->serial, .source_epoch = 1,
              .source_sequence = sequence, .color_version = sequence, .complete_base = image_template.Get()};
          backend::WindowReceiptDx12 receipt;
          owner.Prepare(frame, &receipt);
          if (sequence == 2) {
            auto& worker = *model->worker;
            std::unique_lock lock(worker.mutex);
            Check(receipt.generation_scheduled && worker.wake.wait_for(lock, 1s, [&] {
                    return worker.jobs.empty() && worker.active_batch == nullptr;
                  }), "VFG Streamline completes the model job before the final source");
          }
          const auto result = owner.Present(0, 0, &receipt);
          if (session->error != nullptr) std::rethrow_exception(session->error);
          Check(result == S_OK && session->calls == sequence && session->phases.size() == sequence - 1,
                "VFG Streamline delivers the fresh 2x pair on the same device");
        }
        ComPtr<ID3D12Fence> tail;
        Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&tail)) == S_OK
                  && gpu->queue->Signal(tail.Get(), 1) == S_OK && vfg::WaitForStreamlineRead(tail.Get(), 1) == S_OK,
              "VFG Streamline proves physical queue completion before final destruction");
      }
      Check(exited.wait_for(2s) == std::future_status::ready, "VFG Streamline stops the old generator");
      return session;
    };
    auto old = present_pair(script, gate.Get());
    Check(old->closes == 0 && gate->GetCompletedValue() == 0, "VFG Streamline keeps a pending provider alive on exit");
    vfg::Window::TryRetireStreamline(gpu->device.Get());
    Check(old->closes == 0 && gate->Signal(1) == S_OK, "VFG Streamline cannot close an unfinished external read");
    vfg::Window::TryRetireStreamline(nullptr);
    Check(old->closes == 0, "VFG Streamline requires an identified device to retire a completed read");
    vfg::Window::TryRetireStreamline(gpu->device.Get());
    vfg::Window::TryRetireStreamline(gpu->device.Get());
    Check(old->closes == 1, graphics_context ? "VFG Streamline reclaims the completed session exactly once"
                                            : "VFG Streamline retires a private queue device without a graphics context");
    const std::weak_ptr<StreamlineSession> retired = old;
    old.reset();
    Check(retired.expired(), "VFG Streamline releases the retired session before same-device recreation");

    const auto replacement = std::make_shared<WorkerScript>();
    replacement->outputs = script->outputs;
    replacement->images->inputs = images.inputs;
    ready = replacement->ready.get_future();
    exited = replacement->exited.get_future();
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&replacement->images->input_ready)) == S_OK
              && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&replacement->images->image_ready)) == S_OK,
          "VFG Streamline starts a fresh generator timeline on the same device");
    Check(present_pair(replacement, nullptr)->closes == 1, "VFG Streamline closes the rebuilt idle session normally");
    return;
  }
  auto frontend = OpenFrontend(&test, window, color_space);
  Check(ready.wait_for(5s) == std::future_status::ready, "VFG fake generator warmed");
  {
    std::shared_lock lock(script->worker->mutex);
    const auto& surface = script->worker->request.surface;
    Check(surface.format == format && surface.GeneratorFormat() == format && surface.space == color_space,
          "VFG generator request preserves the native input format and color space");
  }
  HWND physical_window = nullptr;
  Check(test.physical->GetHwnd(&physical_window) == S_OK && physical_window == window, "VFG uses original HWND");
  if (scenario == FixtureCase::ORDERED_INPUT || queued_input) {
    ComPtr<ID3D12Fence> read_gate;
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&read_gate)) == S_OK,
          "VFG ordered-input display read gate");
    const auto open_gate = [](ID3D12Fence* fence) { fence->Signal(1); };
    const std::unique_ptr<ID3D12Fence, decltype(open_gate)> unblock(read_gate.Get(), open_gate);
    auto& owner = *test.window_owner;
    backend::WindowFrameDx12 frame{.final_color = image_template.Get(), .color_state = D3D12_RESOURCE_STATE_COMMON,
        .producer_fence = gpu->fence.Get(), .producer_value = gpu->serial,
        .source_epoch = 1, .source_sequence = 1, .color_version = 1, .frame_time_ms = 80.f,
        .complete_base = image_template.Get()};
    backend::WindowReceiptDx12 receipt;
    const auto source_clock = vfg::Clock::now();
    Check(owner.Prepare(frame, &receipt, source_clock - 100ms) == backend::WindowResult::WARMING
              && owner.Present(0, 0, &receipt) == S_OK,
          "VFG ordered-input seed B");
    ++frame.source_sequence;
    ++frame.color_version;
    Check(owner.Prepare(frame, &receipt, source_clock) == backend::WindowResult::READY
              && phases_published.wait_for(1s) == std::future_status::ready,
          "VFG ordered-input previous pair produces I1");
    const auto old = phases_published.get();
    if (queued_input) {
      std::unique_lock lock(script->worker->mutex);
      const auto first_image = old->ready_values[0];
      Check(script->worker->timing_generation == old->generation && test.present_count == 1 && !old->base_presented.load()
                && script->images->input_ready->GetCompletedValue() == old->input_value
                && (old->ready_phases.load() & (1u << 1)) != 0 && first_image != 0
                && script->images->image_ready->GetCompletedValue() >= first_image,
            "VFG ordered-input mock certifies I1 after its real input and output fences and before the paired B");
      // The real publication worker times I1 after GPU export. This mock keeps the
      // pair active to exercise retirement, so provide that completed timing state.
      script->worker->Timings(*old).first_phase_timed = true;
    }
    if (!queued_input) {
      release();
      Check(exited.wait_for(1s) == std::future_status::ready, "VFG ordered-input previous worker retires");
    }
    std::this_thread::sleep_until(test.presents[0].entered + 60ms);
    Check(gpu->queue->Wait(read_gate.Get(), 1) == S_OK && owner.Present(0, 0, &receipt) == S_OK && test.present_count == 3,
          "VFG queues one generated read and B behind the held graphics queue");
    const auto previous_base_read = receipt.first_read_value;
    Check(receipt.first_read_fence->GetCompletedValue() + 1 < previous_base_read,
          "VFG previous generated read is still outstanding");
    if (finished_input_pending) {
      // The frontend observed READY before the worker closed dispatch.
      // That transition cannot release CUDA's old input slots.
      old->Finish(false);
    }
    ++frame.source_sequence;
    ++frame.color_version;
    Check(owner.Prepare(frame, &receipt) == backend::WindowResult::READY
              && receipt.generation_scheduled
              && script->images->input_ready->GetCompletedValue() == 2,
          "VFG admits the next pair without letting CUDA read before graphics retirement");
    const auto& next = script->worker->jobs.back();
    if (queued_input) {
      Check(old->cancelled.load(std::memory_order_acquire)
                && old->finished.load(std::memory_order_acquire) == finished_input_pending
                && old->HoldsInput(old->previous)
                && script->worker->active_batch == old && next->previous == old->current
                && next->current != old->previous && next->current != old->current,
            "VFG queues a new input without replacing either image still borrowed by the retiring pair");
      release();
      Check(exited.wait_for(1s) == std::future_status::ready, "VFG retires old CUDA ownership before rebind");
    }
    Check(next->input_value == 3 && read_gate->Signal(1) == S_OK
              && script->images->input_ready->SetEventOnCompletion(next->input_value, nullptr) == S_OK
              && receipt.first_read_fence->GetCompletedValue() >= previous_base_read,
          "VFG publishes the next CUDA input only after the previous graphics reads");
    return;
  }
  if (test.streamline != nullptr) {
    DXGI_SWAP_CHAIN_DESC1 application{};
    Check(frontend->GetDesc1(&application) == S_OK && (application.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0
              && frontend->GetFrameLatencyWaitableObject() == nullptr
              && frontend->SetMaximumFrameLatency(BUFFERS) == DXGI_ERROR_INVALID_CALL,
          "VFG Streamline keeps a private waitable chain out of the non-waitable application contract");
  }
  auto* capacity = test.streamline != nullptr ? test.physical.Get() : frontend.Get();
  const auto latency = capacity->GetFrameLatencyWaitableObject();
  Check(latency != nullptr && capacity->SetMaximumFrameLatency(BUFFERS) == S_OK, "VFG real frame capacity");
  const std::unique_ptr<void, decltype(&CloseHandle)> latency_handle(latency, &CloseHandle);
  if (late_first_phase || scenario == FixtureCase::GENERATED_RETRY) {
    RunLateFirstPhase(&test, frontend.Get(), scenario, &phases_published);
    return;
  }
  if (scenario == FixtureCase::NONBLOCKING) {
    RunNonblocking(&test, frontend.Get(), latency_handle.get());
    return;
  }
  if (scenario == FixtureCase::DBL_BUSY) {
    RunDoubleBusy(&test, frontend.Get(), latency_handle.get(), &phases_published);
    return;
  }
  if (scenario != FixtureCase::ORDINARY && test.streamline == nullptr) {
    RunMediaPhases(&test, frontend.Get(), scenario);
    return;
  }

  const auto application_buffer = [&](UINT index) {
    ComPtr<ID3D12Resource> buffer, physical;
    Check(frontend->GetBuffer(index, IID_PPV_ARGS(&buffer)) == S_OK
              && test.physical->GetBuffer(index, IID_PPV_ARGS(&physical)) == S_OK && buffer != physical
              && buffer->GetDesc().Format == format && physical->GetDesc().Format == format,
          "VFG app and physical buffers are separate resources in the requested format");
    return buffer;
  };
  const auto identity = [&] {
    backend::ApplicationFrameIdentityDxgi result;
    UINT size = sizeof(result);
    Check(frontend->GetPrivateData(backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &result) == S_OK
              && size == sizeof(result), "VFG application epoch and attempt");
    return result;
  };
  const auto draw_gui = [&](const Pixel& scene, const Pixel& gui_color) {
    const auto index = frontend->GetCurrentBackBufferIndex();
    const auto app = application_buffer(index);
    const auto clean = gpu->Texture(WIDTH, HEIGHT, format);
    const auto layer = gpu->Texture(WIDTH, HEIGHT, format);
    Upload(gpu, app.Get(), frame_pixels(WIDTH, scene, &gui_color));
    Upload(gpu, clean.Get(), frame_pixels(WIDTH, scene));
    Upload(gpu, layer.Get(), frame_pixels(WIDTH, CLEAR_PIXEL, &gui_color));
    gpu->Submit();
    const backend::HostGuiDrawDx12 draw{.frontend = frontend.Get(), .queue = gpu->queue.Get(),
        .complete_base = app.Get(), .buffer_index = index};
    const auto ticket = dxgi::ObserveHostGuiDx12(&draw);
    ComPtr<ID3D12Fence> reader;
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&reader)) == S_OK, "VFG GUI read fence");
    const backend::HostGuiFrameDx12 capture{.draw = draw, .clean_fx = clean.Get(), .layer = layer.Get(),
        .producer_fence = gpu->fence.Get(), .reader_fence = reader.Get(), .value = gpu->serial};
    Check(ticket != 0 && dxgi::PublishHostGuiDx12(ticket, &capture), "VFG same-attempt clean scene and GUI publication");
    return std::pair{app, reader};
  };

  constexpr Pixel BASE_0{17, 51, 129, 255}, BASE_1{193, 31, 61, 255}, BASE_2{47, 103, 177, 255};
  constexpr Pixel GUI_0{30, 220, 73, 255}, GUI_1{209, 46, 64, 255}, GUI_2{172, 98, 24, 255};
  if (test.streamline != nullptr) {
    auto& session = *test.streamline;
    const bool direct_buffers = script->bank_count != 0;
    const bool two_banks = script->bank_count == 2;
    const auto output_pixels = [&](const Pixel& scene, const Pixel& gui) {
      return frame_pixels(WIDTH, scene, direct_buffers ? nullptr : &gui);
    };
    const auto submit = [&](const Pixel& scene, const Pixel& gui, HRESULT expected) {
      const auto pixels = output_pixels(scene, gui);
      if (direct_buffers) {
        const auto app = application_buffer(frontend->GetCurrentBackBufferIndex());
        Upload(gpu, app.Get(), pixels);
        gpu->Submit();
      } else {
        draw_gui(scene, gui);
      }
      session.source = identity();
      const auto index = test.present_count;
      const auto result = frontend->Present(0, 0);
      if (session.error != nullptr) std::rethrow_exception(session.error);
      CheckPresent(test, index, expected, pixels, "VFG Streamline presents the complete physical B exactly once");
      Check(result == expected && session.calls == index + 1 && test.present_count == session.calls
                && test.submission_count == session.calls && test.presents[index].flags == 0
                && (!session.supported || session.base == pixels),
            "VFG Streamline submits one group per source without a separate generated flip");
      const auto& read = test.submissions[index].receipt;
      Check(read.first_read_fence == script->worker->d3d_done.Get() && read.first_read_value != 0
                && read.first_read_fence->GetCompletedValue() >= read.first_read_value
                && (index == 0 || read.first_read_value > test.submissions[index - 1].receipt.first_read_value),
            "VFG Streamline returns the display queue's B read fence to the frontend");
    };
    test.source_time = vfg::Clock::now() - 800ms;
    submit(BASE_0, GUI_0, S_OK);
    Check(session.phases.empty() && !test.submissions[0].receipt.generation_scheduled,
          "VFG Streamline seeds history with the first B alone");
    auto& worker = *script->worker;
    const auto check_pending_bank = [&](size_t index, size_t source) {
      ComPtr<ID3D12Fence> progress;
      Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&progress)) == S_OK
                && gpu->queue->Signal(progress.Get(), 1) == S_OK && vfg::WaitForStreamlineRead(progress.Get(), 1) == S_OK,
            "VFG Streamline leaves the physical queue free while the provider holds a direct buffer");
      std::shared_lock lock(worker.mutex);
      const auto& bank = script->banks[index];
      Check(bank && bank->inputs_retired.load() && bank->output_closed.load()
                && bank->provider_input == session.held_input && !bank->ProviderReadComplete()
                && bank->last_display_read.load() > test.submissions[source].receipt.first_read_value
                && images.last_d3d_use.load() == bank->last_display_read.load()
                && worker.CompletedDisplayReads() >= bank->last_display_read.load() && !worker.CanReuseOutput(*bank),
            "VFG Streamline protects the bank after the post-B queue tail has retired");
    };
    ComPtr<ID3D12Fence> first_input;
    if (two_banks) {
      Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&first_input)) == S_OK,
            "VFG Streamline first direct bank gate");
      session.held_input = first_input;
    }
    const auto unblock_first = [](ID3D12Fence* fence) { fence->Signal(1); };
    const std::unique_ptr<ID3D12Fence, decltype(unblock_first)> release_first(first_input.Get(), unblock_first);
    if (partial) {
      test.phase_before_present = &phases_published;
      test.busy_next_base = partial_busy;
    }
    submit(BASE_1, GUI_1, partial_busy ? DXGI_ERROR_WAS_STILL_DRAWING : S_OK);
    if (partial) {
      const auto pending = phases_published.get();
      const auto published = pending->ready_phases.load();
      Check(!pending->finished.load() && (published & (1u << 1)) != 0 && (published & (1u << 2)) == 0
                && images.image_ready->GetCompletedValue() == 2 && session.phases.empty()
                && !test.submissions[1].receipt.generation_scheduled && Status(frontend.Get()).generated_presents == 0,
            "VFG Streamline drops the whole late 3x group even when I1 and the I2 fence are ready");
      if (partial_busy) {
        Check(pending->output_closed.load() && identity() == session.source,
              "VFG Streamline closes an expired group even when its B is busy");
        const auto result = frontend->Present(0, 0);
        if (session.error != nullptr) std::rethrow_exception(session.error);
        Check(result == S_OK && session.phases.empty() && session.calls == 3 && test.preparations == 2
                  && test.present_count == 3 && Status(frontend.Get()).generated_presents == 0,
              "VFG Streamline retries only the original B after the group timed out");
        CheckPresent(test, 2, S_OK, output_pixels(BASE_1, GUI_1), "VFG Streamline preserves B on the timeout retry");
      }
      release();
      return;
    }
    const auto interpolations = test.settings.multiplier - 1;
    backend::VfgPacingDxgi pacing;
    UINT size = sizeof(pacing);
    Check(session.phases.size() == interpolations && test.submissions[1].receipt.generation_scheduled
              && Status(frontend.Get()).generated_presents == interpolations
              && frontend->GetPrivateData(backend::NVIDIA_VFG_PACING_DXGI, &size, &pacing) == S_OK
              && size == sizeof(pacing) && pacing.owner == backend::PacingOwner::STREAMLINE,
          "VFG Streamline owns pacing and counts only the confirmed 2x or 3x group");
    for (size_t i = 0; i < session.phases.size(); ++i) {
      Check(session.phases[i] == output_pixels(GENERATED_COLORS[i], GUI_0),
            "VFG Streamline supplies each ordered phase with only the applicable previous GUI");
    }
    if (live_rate) {
      const auto switch_rate = [&](uint32_t requested, uint32_t submitted, backend::dlss_mfg::LiveRateStatus expected) {
        test.settings.multiplier = requested;
        submit(BASE_2, GUI_2, S_OK);
        Check(session.phases.empty(), "VFG Streamline seeds a fresh history after a rate change");
        backend::WindowStatusDx12 seeded;
        test.window_owner->Query(&seeded);
        submit(BASE_0, GUI_0, S_OK);
        backend::dlss_mfg::LiveRateStatus actual;
        UINT bytes = sizeof(actual);
        backend::WindowStatusDx12 counts;
        vfg::Window::StreamlineStatus group;
        test.window_owner->Query(&counts, &group);
        // DXGI status starts a new generation at each seed. The driver's
        // callback counts span the entire window, including older rates.
        const auto generated = session.refuse_rate ? 0u : submitted - 1;
        Check(group.rate == expected && group.model == Status(frontend.Get())
                  && counts.generated_callbacks == seeded.generated_callbacks + generated
                  && group.model.generated_presents == generated
                  && group.pacing.generation == group.model.generation
                  && group.pacing.owner == (session.refuse_rate ? backend::PacingOwner::UNCONFIRMED : backend::PacingOwner::STREAMLINE),
              "VFG exposes one completed Streamline group to the Vulkan observer");
        Check(session.phases.size() == submitted - 1 && session.phases[0] == frame_pixels(WIDTH, GENERATED_COLORS[0], &GUI_2)
                  && frontend->GetPrivateData(backend::dlss_mfg::LIVE_RATE_DXGI, &bytes, &actual) == S_OK
                  && bytes == sizeof(actual) && actual == expected && Status(frontend.Get()).multiplier == expected.delivered,
              "VFG Streamline distinguishes requested, submitted, refused and delivered rates on one live session");
      };
      switch_rate(3, 3, {.delivered = 3});
      switch_rate(2, 2, {.delivered = 2});
      session.refuse_rate = true;
      switch_rate(3, 3, {.delivered = 2, .refused = 3});
      Check(!session.Unavailable() && Status(frontend.Get()).generated_presents == 0,
            "VFG Streamline declines the new rate without replaying B or losing the previous rate");
      session.refuse_rate = false;
      switch_rate(3, 2, {.delivered = 2, .refused = 3});
      Check(Status(frontend.Get()).generated_presents == 1, "VFG Streamline returns to the prior confirmed multiplier");

      return;
    }
    if (two_banks) {
      check_pending_bank(0, 1);
      session.buffers = std::span(script->outputs).subspan(1, 1);
    }
    // Hold the input after a provider rejection or a busy physical flip. A
    // bounded helper releases it even if the faulty path waits inside Present.
    Check(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&session.held_input)) == S_OK,
          "VFG Streamline input retirement gate");
    std::binary_semaphore draining{0}, drained{0};
    auto retire = std::async(std::launch::async, [&, gate = session.held_input] {
      const bool waited = draining.try_acquire_for(5s) && !drained.try_acquire_for(30ms);
      return gate->Signal(1) == S_OK && waited;
    });
    test.busy_next_base = fixed_three;
    session.confirm = fixed_three;
    submit(BASE_2, GUI_2, fixed_three ? DXGI_ERROR_WAS_STILL_DRAWING : S_OK);
    Check(session.phases.size() == interpolations && !test.submissions[2].receipt.generation_scheduled
              && Status(frontend.Get()).generated_presents == interpolations
              && (!fixed_three || identity() == session.source),
          "VFG Streamline does not count unconfirmed I or advance a busy B");
    if (direct_buffers) {
      check_pending_bank(two_banks ? 1 : 0, 2);
    }
    if (two_banks) {
      Check(session.phases[0] == output_pixels(GENERATED_COLORS[1], GUI_1),
            "VFG Streamline uses the other direct buffer while the first is held");
      session.held_input.Reset();
      session.confirm = true;
      submit(BASE_0, GUI_0, S_OK);
      Check(session.phases.empty() && Status(frontend.Get()).generated_presents == 1
                && !worker.CanReuseOutput(*script->banks[0]) && !worker.CanReuseOutput(*script->banks[1]),
            "VFG Streamline presents only B while both direct banks are occupied");
      Check(first_input->Signal(1) == S_OK && worker.CanReuseOutput(*script->banks[0]),
            "VFG Streamline returns the first direct bank independently");
      session.buffers = script->outputs;
      submit(BASE_1, GUI_1, S_OK);
      Check(session.phases.size() == 1 && session.phases[0] == output_pixels(GENERATED_COLORS[0], GUI_0)
                && Status(frontend.Get()).generated_presents == 2 && !worker.CanReuseOutput(*script->banks[1]),
            "VFG Streamline resumes on the freed bank without overwriting the other reader");
      test.window_owner->BeginResize();
      backend::WindowStatusDx12 failed;
      test.window_owner->Query(&failed);
      Check(static_cast<HRESULT>(failed.sdk_return_code) == DXGI_ERROR_WAIT_TIMEOUT
                && test.window_owner->EndResize(color_space) == backend::WindowResult::FAILED
                && !worker.CanReuseOutput(*script->banks[1]),
            "VFG Streamline cannot release the outstanding bank or reconfigure after a failed drain");
    }
    if (fixed_three) {
      test.settings.enabled = false;
      session.disabled_retry = true;
      Check(frontend->Present(0, DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
                && session.calls == 3 && test.present_count == 3 && identity() == session.source
                && session.held_input->GetCompletedValue() == 0,
            "VFG Streamline keeps the busy B without re-entering the proxy on a nonblocking retry");
      draining.release();
      const auto result = frontend->Present(0, 0);
      drained.release();
      if (session.error != nullptr) std::rethrow_exception(session.error);
      Check(result == S_OK && retire.get() && session.calls == 4 && test.present_count == 4 && test.preparations == 3
                && identity().application_attempt == session.source.application_attempt + 1,
            "VFG Streamline retires a busy group before retrying its original B with interpolation disabled");
      CheckPresent(test, 3, S_OK, output_pixels(BASE_2, GUI_2), "VFG Streamline preserves B during the retry");
      Check(!direct_buffers || worker.CanReuseOutput(*script->banks[0]),
            "VFG Streamline releases the direct output bank after the B retry retires its input");
      return;
    }
    draining.release();
    test.window_owner->BeginResize();
    drained.release();
    backend::WindowStatusDx12 status;
    test.window_owner->Query(&status);
    Check(retire.get() && !status.enabled && SUCCEEDED(static_cast<HRESULT>(status.sdk_return_code))
              && (!two_banks || worker.CanReuseOutput(*script->banks[1])),
          "VFG Streamline disables output and drains the failed group's input fence before resize");
    session.held_input.Reset();
    session.confirm = true;
    session.supported = false;
    Check(test.window_owner->EndResize(color_space) == backend::WindowResult::READY,
          "VFG Streamline keeps B available on an unsupported output");
    submit(BASE_0, GUI_0, S_OK);
    session.supported = true;
    // A one-buffer flip chain fails in DXGI after the owner has drained.
    // Recovery must recheck support at the actual, unchanged dimensions.
    const auto before = Status(frontend.Get()).generation;
    const auto epoch = identity().buffer_generation;
    DXGI_SWAP_CHAIN_DESC1 retained{};
    Check(FAILED(frontend->ResizeBuffers(1, RESIZED_WIDTH, HEIGHT, format, 0))
              && test.physical->GetDesc1(&retained) == S_OK && retained.Width == WIDTH && retained.Height == HEIGHT
              && Status(frontend.Get()).generation != before && identity().buffer_generation == epoch,
          "VFG Streamline restores the old output after the physical resize fails");
    {
      std::unique_lock lock(worker.mutex);
      Check(worker.wake.wait_for(lock, 1s, [&] { return worker.images == script->images; }),
            "VFG Streamline restores the model's original surface");
    }
    submit(BASE_1, GUI_1, S_OK);
    Check(session.phases.empty(), "VFG Streamline resumes with a fresh B at the old dimensions");
    submit(BASE_2, GUI_2, S_OK);
    Check(session.phases.size() == 1 && session.phases[0] == output_pixels(GENERATED_COLORS[0], GUI_1)
              && Status(frontend.Get()).generated_presents == 1,
          "VFG Streamline resumes interpolation using only the recovered surface's history");
    return;
  }
  const auto source_clock = vfg::Clock::now();
  test.source_time = source_clock - 800ms;
  draw_gui(BASE_0, GUI_0);
  Check(frontend->Present(0, 0) == S_OK, "VFG B0 accepted");
  CheckPresent(test, 0, S_OK, frame_pixels(WIDTH, BASE_0, &GUI_0), "VFG B0 pixels and physical flip");
  Check(test.submission_count == 1 && !test.submissions[0].receipt.generation_scheduled, "VFG B0 only seeds history");
  const auto after_b0 = identity();
  if (color_space == HDR10_SPACE) {
    DXGI_HDR_METADATA_HDR10 metadata{.RedPrimary = {34000, 16000}, .GreenPrimary = {13250, 34500},
        .BluePrimary = {7500, 3000}, .WhitePoint = {15635, 16450}, .MaxMasteringLuminance = 10000000,
        .MinMasteringLuminance = 1, .MaxContentLightLevel = 1000, .MaxFrameAverageLightLevel = 400};
    Check(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(metadata), &metadata) == S_OK
              && identity() == after_b0,
          "VFG HDR10 metadata leaves the accepted B0 application lineage intact");
  }
  Check(WaitForSingleObject(latency, 5000) == WAIT_OBJECT_0, "VFG capacity for generated Present");
  std::this_thread::sleep_until(test.presents[0].entered + 220ms);
  test.source_time = source_clock;
  test.phase_before_present = &phases_published;

  auto [app_1, reader_1] = draw_gui(BASE_1, GUI_1);
  const auto busy_index = frontend->GetCurrentBackBufferIndex();
  const auto busy_identity = identity();
  Check(busy_identity.buffer_generation == after_b0.buffer_generation, "VFG B1 starts in B0's application generation");
  const auto busy_gui_fence_value = gpu->serial;
  test.busy_next_base = true;
  const auto busy = frontend->Present(0, 0);
  if (test.capture_error != nullptr) std::rethrow_exception(test.capture_error);
  Check(busy == DXGI_ERROR_WAS_STILL_DRAWING && !test.busy_next_base, "VFG first B1 physical acceptance returns busy");
  CheckPresent(test, 1, S_OK, frame_pixels(WIDTH, GENERATED_COLORS[0], &GUI_0), "VFG I1 keeps its own pixels and B0 GUI");
  CheckPresent(test, 2, DXGI_ERROR_WAS_STILL_DRAWING, frame_pixels(WIDTH, BASE_1, &GUI_1),
               "VFG B1 keeps full pixels after I1");
  Check(phases_published.wait_for(0s) == std::future_status::ready && test.present_count == 3
            && (test.presents[1].flags & DXGI_PRESENT_DO_NOT_WAIT) != 0
            && test.submission_count == 2 && test.preparations == 2, "VFG only I1 reaches physical Present");
  for (size_t source = 0; source < 2; ++source) {
    Check(test.submissions[source].source_format == format && test.submissions[source].source_space == color_space,
          "VFG B0 and B1 retain color space and the original format at the frontend handoff");
  }
  const auto batch = phases_published.get();
  const auto& first_b1 = test.submissions[1].receipt;
  const auto b0_last_read = test.submissions[0].receipt.first_read_value;
  const auto published = batch->ready_phases.load(std::memory_order_acquire);
  Check(images.image_ready->GetCompletedValue() == 2 && batch->ready_values[1] == 2 && batch->ready_values[2] == 3
            && (published & (1u << 2)) == 0 && (published & (1u << 3)) != 0 && !batch->finished.load(),
        "VFG I2 fence advanced without publication and I3's published value remains GPU-pending");
  // The model input is on its own timeline. The display timeline has only I1 and B1.
  Check(first_b1.generation_scheduled && first_b1.first_read_fence == test.submissions[0].receipt.first_read_fence
            && first_b1.first_read_value == b0_last_read + 2
            && images.last_d3d_use.load(std::memory_order_acquire) == b0_last_read + 1,
        "VFG I2 and I3 never copy to a physical buffer");
  Check(first_b1.first_read_fence != nullptr && first_b1.first_read_fence->GetCompletedValue() >= first_b1.first_read_value
            && reader_1->GetCompletedValue() >= busy_gui_fence_value,
        "VFG D3D last-read and borrowed GUI retire while I3 remains held");
  const auto retry_identity = identity();
  Check(frontend->GetCurrentBackBufferIndex() == busy_index
            && test.physical->GetCurrentBackBufferIndex() != busy_index
            && retry_identity == busy_identity
            && application_buffer(busy_index) == app_1 && ReadTexture(gpu, app_1.Get()) == frame_pixels(WIDTH, BASE_1, &GUI_1),
        "VFG busy B retains the exact application identity and pixels across I1's flip");
  const auto pending_retry = [&] {
    backend::ApplicationFrameIdentityDxgi pending;
    UINT size = sizeof(pending);
    Check(frontend->GetPrivateData(backend::NVIDIA_VFG_RETRY_DXGI, &size, &pending) == S_OK
              && size == sizeof(pending), "VFG exposes the pending retry identity");
    return pending;
  };
  Check(pending_retry() == busy_identity, "VFG retry token belongs to the busy B1");
  const auto before_test = test.physical_tests;
  Check(frontend->Present(0, DXGI_PRESENT_TEST) == S_OK && test.physical_tests == before_test + 1
            && identity() == busy_identity && pending_retry() == busy_identity && test.present_count == 3,
        "VFG TEST preserves the pending B");
  const backend::HostGuiDrawDx12 retry_draw{.frontend = frontend.Get(), .queue = gpu->queue.Get(),
      .complete_base = app_1.Get(), .buffer_index = busy_index};
  Check(dxgi::ObserveHostGuiDx12(&retry_draw) == 0 && pending_retry() == busy_identity
            && identity() == busy_identity && frontend->GetCurrentBackBufferIndex() == busy_index
            && test.preparations == 2 && test.submission_count == 2 && test.present_count == 3,
        "VFG second host GUI draw leaves the same closed B1 pending");
  Check(frontend->Present(0, 0) == S_OK, "VFG same B retry succeeds with I3 held");
  CheckPresent(test, 3, S_OK, frame_pixels(WIDTH, BASE_1, &GUI_1), "VFG retry flips the same B1 pixels");
  backend::ApplicationFrameIdentityDxgi retired_retry;
  UINT retry_size = sizeof(retired_retry);
  Check(frontend->GetPrivateData(backend::NVIDIA_VFG_RETRY_DXGI, &retry_size, &retired_retry) == DXGI_ERROR_NOT_FOUND,
        "VFG acceptance clears the pending retry identity");
  Check(test.present_count == 4 && test.submission_count == 3 && test.preparations == 2
            && test.submissions[1].attempt == busy_identity.application_attempt
            && test.submissions[1].result == DXGI_ERROR_WAS_STILL_DRAWING
            && test.submissions[2].attempt == busy_identity.application_attempt
            && test.submissions[2].result == S_OK
            && test.submissions[2].receipt.first_read_value == first_b1.first_read_value
            && test.submissions[2].receipt.backend_sequence == 2
            && frontend->GetCurrentBackBufferIndex() == (busy_index + 1) % BUFFERS
            && identity().application_attempt == busy_identity.application_attempt + 1
            && identity().buffer_generation == after_b0.buffer_generation
            && images.image_ready->GetCompletedValue() == 2 && Status(frontend.Get()).generated_presents == 1,
        "VFG B1 retry completes once without another copy, preparation, or I");

  app_1.Reset();
  draw_gui(BASE_2, GUI_2);
  Check(frontend->Present(0, 0) == S_OK, "VFG next B succeeds while the old pair still owns two inputs");
  CheckPresent(test, 4, S_OK, frame_pixels(WIDTH, BASE_2, &GUI_2), "VFG B2 flips in source order");
  {
    std::shared_lock lock(script->worker->mutex);
    const auto& queued = script->worker->jobs;
    Check(test.present_count == 5 && !batch->finished.load() && script->worker->active_batch == batch
              && test.submissions[3].receipt.generation_scheduled && queued.size() == 1
              && queued.back()->previous == batch->current && queued.back()->current != batch->previous
              && queued.back()->current != batch->current && images.input_ready->GetCompletedValue() >= batch->input_value,
          "VFG stages the new B on a free input without rebinding the unfinished pair");
  }
  const auto read_input = [&](uint32_t slot, const Pixel& expected) {
    Check(slot < images.inputs.size(), "VFG private input slot");
    const auto readback = gpu->Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
    const auto& input = images.inputs[slot].buffer;
    gpu->Transition(input.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu->list->CopyResource(readback.Get(), input.Get());
    gpu->Transition(input.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    gpu->Submit();
    const auto pixels = frame_pixels(WIDTH, expected);
    const D3D12_RANGE read_range{0, static_cast<SIZE_T>(bytes)};
    uint8_t* mapped = nullptr;
    Check(SUCCEEDED(readback->Map(0, &read_range, reinterpret_cast<void**>(&mapped))),
          "VFG private input readback");
    bool matches = true;
    for (UINT row = 0; row < HEIGHT; ++row) {
      matches &= std::memcmp(mapped + footprint.Offset + row * footprint.Footprint.RowPitch,
                             pixels.data() + row * WIDTH * sizeof(Pixel), WIDTH * sizeof(Pixel)) == 0;
    }
    const D3D12_RANGE no_writes{};
    readback->Unmap(0, &no_writes);
    Check(matches, "VFG held pair retains the original clean scene");
  };
  read_input(batch->previous, BASE_0);
  read_input(batch->current, BASE_1);
  Check(batch->overlay != nullptr && batch->overlay->ui != nullptr
            && ReadTexture(gpu, batch->overlay->ui.Get()) == frame_pixels(WIDTH, CLEAR_PIXEL, &GUI_0),
        "VFG held pair retains the previous real source's GUI");

  const auto original_status = Status(frontend.Get());
  {
    std::unique_lock lock(script->worker->mutex);
    script->worker->output_allocation_failed_generation = batch->generation;
    script->worker->output_allocation_result = E_OUTOFMEMORY;
  }
  constexpr Pixel FALLBACK_BASE{58, 77, 171, 255};
  draw_gui(FALLBACK_BASE, GUI_2);
  Check(frontend->Present(0, 0) == S_OK, "VFG output slot allocation failure leaves B available");
  CheckPresent(test, 5, S_OK, frame_pixels(WIDTH, FALLBACK_BASE, &GUI_2), "VFG unavailable slot falls back to B");
  const auto failed_allocation = Status(frontend.Get());
  Check(failed_allocation.availability == backend::VfgAvailability::EVALUATION_FAILED
            && failed_allocation.runtime_result == E_OUTOFMEMORY && !test.submissions[4].receipt.generation_scheduled,
        "VFG unavailable output slot suppresses generation in the failed presenter generation");
  const auto base_only = [&](UINT width, const Pixel& color, size_t index, const Pixel* previous = nullptr) {
    const auto app = application_buffer(frontend->GetCurrentBackBufferIndex());
    const auto pixels = frame_pixels(width, color);
    Upload(gpu, app.Get(), pixels);
    gpu->Submit();
    if (previous != nullptr) {
      RECT dirty{0, 0, static_cast<LONG>(width / 2), HEIGHT};
      const DXGI_PRESENT_PARAMETERS regions{.DirtyRectsCount = 1, .pDirtyRects = &dirty};
      Check(frontend->Present1(0, 0, &regions) == S_OK, "VFG HDR10 partial Present1 succeeds after clearing metadata");
      CheckPresent(test, index, S_OK, frame_pixels(width, *previous, &color),
                   "VFG HDR10 dirty half updates while the prior accepted B supplies the other half");
    } else {
      Check(frontend->Present(0, 0) == S_OK, "VFG B-only Present succeeds");
      CheckPresent(test, index, S_OK, pixels, "VFG B-only generation uses the current base and physical buffer");
    }
    Check(test.present_count == index + 1 && Status(frontend.Get()).generated_presents == 0,
          "VFG invalidated I stays off the physical chain");
  };
  test.settings.multiplier = 2;
  base_only(WIDTH, {74, 33, 119, 255}, 6);
  const auto lower_rate = Status(frontend.Get());
  Check(lower_rate.generation > failed_allocation.generation && lower_rate.multiplier == 2
            && lower_rate.availability == backend::VfgAvailability::READY
            && test.submissions[5].receipt.first_color_read_submitted,
        "VFG lowering the multiplier resumes input without reloading the model");
  test.settings.model = 2;
  base_only(WIDTH, {80, 91, 112, 255}, 7);
  const auto changed_model = Status(frontend.Get());
  Check(changed_model.generation > original_status.generation && changed_model.model == 2 && batch->cancelled.load()
            && !batch->finished.load() && images.image_ready->GetCompletedValue() == 2,
        "VFG model change closes old I while B advances");
  const auto before_resize = identity();
  Check(frontend->ResizeBuffers(BUFFERS, RESIZED_WIDTH, HEIGHT, format, DESCRIPTION.Flags) == S_OK,
        "VFG real ResizeBuffers succeeds with old phase still held");
  const auto after_resize = identity();
  DXGI_SWAP_CHAIN_DESC1 resized{};
  Check(after_resize.buffer_generation == before_resize.buffer_generation + 1
            && test.physical->GetDesc1(&resized) == S_OK && resized.Width == RESIZED_WIDTH
            && application_buffer(frontend->GetCurrentBackBufferIndex())->GetDesc().Width == RESIZED_WIDTH,
        "VFG Resize publishes a new application epoch and real physical dimensions");
  constexpr Pixel RESIZED_BASE{101, 69, 157, 255};
  base_only(RESIZED_WIDTH, RESIZED_BASE, 8);
  Check(images.image_ready->GetCompletedValue() == 2 && !batch->finished.load(), "VFG post-resize B precedes old I3 retirement");
  release();
  Check(exited.wait_for(5s) == std::future_status::ready && !script->forced_release
            && script->retirement_result == S_OK && images.image_ready->GetCompletedValue() == 3 && batch->finished.load(),
        "VFG old I3 retires only on explicit late completion");
  test.settings.enabled = false;
  if (color_space == HDR10_SPACE) {
    const auto before_clear = identity();
    Check(frontend->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr) == S_OK && identity() == before_clear,
          "VFG clearing HDR10 metadata preserves the current application identity");
    base_only(RESIZED_WIDTH, {179, 123, 41, 255}, 9, &RESIZED_BASE);
  } else {
    base_only(RESIZED_WIDTH, {179, 123, 41, 255}, 9);
  }
}

inline void RunMissingSdk(d3d12_test::Gpu* gpu, HWND window, DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE color_space) {
  Check(active == nullptr && IsWindow(window), "VFG missing-SDK case requires an unused real HWND fixture");
  Case test{.gpu = gpu, .format = format};
  active = &test;
  const auto cleanup = [](Case* test) {
    if (test->physical_bound) {
      detours::Detach(PresentHook());
    }
    active = nullptr;
  };
  const std::unique_ptr<Case, decltype(cleanup)> scope(&test, cleanup);
  // Keep the default G22 create parameter and let the VFG frontend derive FP16 scRGB.
  auto frontend = OpenFrontend(&test, window);
  Check(test.window_color_space == color_space, "VFG derives the expected color space before creating the window owner");
  const auto latency = frontend->GetFrameLatencyWaitableObject();
  Check(latency != nullptr, "VFG missing SDK keeps the physical waitable");
  const std::unique_ptr<void, decltype(&CloseHandle)> latency_handle(latency, &CloseHandle);
  const vfg::Surface surface{.width = WIDTH, .height = HEIGHT, .format = format, .space = color_space,
                             .alpha = DESCRIPTION.AlphaMode};
  const auto fallback = (surface.SupportsInterpolation() ? backend::VfgAvailability::MISSING_RUNTIME
                                                          : backend::VfgAvailability::UNSUPPORTED_COLOR);
  bool settled = false;
  for (size_t frame = 0; frame < 6 && (frame < 2 || !settled); ++frame) {
    ComPtr<ID3D12Resource> app;
    const UINT app_index = frontend->GetCurrentBackBufferIndex();
    Check(frontend->GetBuffer(app_index, IID_PPV_ARGS(&app)) == S_OK && app->GetDesc().Format == format,
          "VFG B-only keeps the application format");
    const auto pixels = (format == DXGI_FORMAT_R16G16B16A16_FLOAT
        // Raw half-float bit patterns for negative, above-white and distinct blue values.
        ? Pixels(WIDTH, std::array<uint16_t, 4>{0xB800, 0x4000, static_cast<uint16_t>(0x3400 + frame * 32), 0x3C00})
        : Pixels(WIDTH, Pixel{static_cast<uint8_t>(18 + frame * 23), 94, 187, 255}));
    Upload(gpu, app.Get(), pixels);
    gpu->Submit();
    const auto result = frontend->Present(0, 0);
    CheckPresent(test, frame, S_OK, pixels, "VFG B-only still flips the exact native pixels");
    const auto status = Status(frontend.Get());
    settled = status.availability == fallback;
    Check(result == S_OK && status.generated_presents == 0 && test.present_count == frame + 1
              && test.submission_count == frame + 1 && !test.submissions[frame].receipt.generation_scheduled
              && test.submissions[frame].source_format == format && test.submissions[frame].source_space == color_space
              && frontend->GetCurrentBackBufferIndex() == (app_index + 1) % BUFFERS
              && (settled || status.availability == backend::VfgAvailability::WARMING),
          "VFG advances only B while the native source format and color space stay intact");
    if (!settled) {
      std::this_thread::sleep_for(100ms);
    }
  }
  Check(settled, "VFG reports missing runtime or an unsupported color space");
}

inline void RunCancellableInputWait(d3d12_test::Gpu* gpu) {
  vfg::Worker worker;
  worker.input_arrived.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  worker.input_cancelled.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  ComPtr<ID3D12Fence> fence;
  Check(worker.input_arrived && worker.input_cancelled
            && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)) == S_OK,
        "VFG cancellable input wait fixture");
  uint64_t registered = 0;

  vfg::Batch expired;
  expired.input_value = 1;
  auto first = std::async(std::launch::async, [&] { return worker.WaitForInput(fence.Get(), expired, &registered); });
  const bool waiting_for_input = first.wait_for(10ms) == std::future_status::timeout;
  worker.Cancel(expired);
  const bool cancelled_before_fence = first.wait_for(200ms) == std::future_status::ready;
  if (!cancelled_before_fence) fence->Signal(1);
  Check(first.get() == S_FALSE && waiting_for_input && cancelled_before_fence && fence->GetCompletedValue() == 0,
        "VFG retires the cancelled worker wait without waiting for its final color");

  vfg::Batch next;
  next.input_value = 2;
  auto second = std::async(std::launch::async, [&] { return worker.WaitForInput(fence.Get(), next, &registered); });
  const auto old_signal = fence->Signal(1);
  const bool old_signal_ignored = second.wait_for(10ms) == std::future_status::timeout;
  const auto new_signal = fence->Signal(2);
  if (FAILED(new_signal)) worker.Cancel(next);
  Check(second.get() == S_OK && old_signal == S_OK && new_signal == S_OK && old_signal_ignored,
        "VFG accepts the next pair only after its own final color fence");

  // The queue tail may fail to seal during teardown. Stopping generation
  // cannot require the pending input or a successful queue drain.
  const auto pending = std::make_shared<vfg::Batch>();
  pending->input_value = 3;
  worker.active_batch = pending;
  auto stopped = std::async(std::launch::async, [&] {
    return worker.WaitForInput(fence.Get(), *pending, &registered);
  });
  const bool still_pending = stopped.wait_for(10ms) == std::future_status::timeout;
  worker.Stop();
  const bool stopped_before_fence = stopped.wait_for(200ms) == std::future_status::ready;
  const auto completed_at_stop = fence->GetCompletedValue();
  const auto late_signal = fence->Signal(3);
  Check(stopped.get() == S_FALSE && still_pending && stopped_before_fence && worker.stopping
            && registered == 3 && completed_at_stop == 2 && late_signal == S_OK,
        "VFG stop wakes the invalidated pair and a real late fence signal only retires its lease");
}

inline void RunColdCalibration(d3d12_test::Gpu* gpu) {
  constexpr uint64_t GENERATION = 7, REVISION = 3;
  vfg::Worker worker{.availability = backend::VfgAvailability::READY};
  worker.timing_generation = GENERATION;
  worker.request.revision = REVISION;
  worker.input_arrived.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  worker.input_cancelled.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  ComPtr<ID3D12Fence> fence;
  Check(worker.input_arrived && worker.input_cancelled
            && gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)) == S_OK,
        "VFG cold calibration uses a real WARP input fence");

  vfg::Batch first{.generation = GENERATION, .input_value = 1};
  uint64_t registered = 0;
  std::promise<vfg::Clock::time_point> started;
  auto first_wait = std::async(std::launch::async, [&] {
    started.set_value(vfg::Clock::now());
    return worker.WaitForInput(fence.Get(), first, &registered);
  });
  const auto start = started.get_future().get();
  std::this_thread::sleep_until(start + 20ms);
  const auto before_input = fence->GetCompletedValue();
  first.base_presented.store(true, std::memory_order_release);
  worker.CloseOutput(first);
  worker.CloseOutput(first);
  const bool kept_waiting = first_wait.wait_for(0ms) == std::future_status::timeout;
  const bool kept_first = first.output_closed.load() && !first.cancelled.load()
      && first.first_phase_calibration.load() && worker.calibration_input == 1
      && worker.CanTimeClosedPhase(first, REVISION);

  std::this_thread::sleep_until(start + 21ms);
  const auto signaled_first = fence->Signal(1);
  if (FAILED(signaled_first)) worker.Cancel(first);
  const auto finished_first = first_wait.get();
  Check(before_input == 0 && kept_waiting && kept_first && signaled_first == S_OK
            && finished_first == S_OK && registered == 1 && first.ready_phases.load() == 0,
        "VFG closes output at the scripted 20 ms B acceptance and retains the registered 21 ms input for timing");

  vfg::Batch second{.generation = GENERATION, .input_value = 2};
  auto second_wait = std::async(std::launch::async, [&] {
    return worker.WaitForInput(fence.Get(), second, &registered);
  });
  worker.Cancel(first);
  const bool still_waits = second_wait.wait_for(10ms) == std::future_status::timeout;
  const auto signaled_second = fence->Signal(2);
  if (FAILED(signaled_second)) worker.Cancel(second);
  Check(second_wait.get() == S_OK && signaled_second == S_OK && still_waits && registered == 2
            && first.cancelled.load() && !worker.CanTimeClosedPhase(first, REVISION)
            && !second.cancelled.load() && !second.output_closed.load() && !second.first_phase_calibration.load(),
        "VFG hard cancellation revokes the old calibration and leaves the next source live until its own fence");
}

inline void RunEndpointComparison(d3d12_test::Gpu* gpu) {
  constexpr UINT WIDTH = 67, HEIGHT = 11, ROW_PITCH = 512;
  constexpr size_t WORDS = ROW_PITCH / sizeof(uint32_t);
  constexpr size_t BYTES = ROW_PITCH * HEIGHT;
  constexpr uint32_t A = 0xc43f1387u, B = 0xc6b3d03au;
  const auto make_input = [&](uint32_t color, uint32_t padding, uint32_t last) {
    auto source = gpu->Buffer(BYTES, D3D12_HEAP_TYPE_UPLOAD);
    auto target = gpu->Buffer(BYTES, D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RANGE no_reads{};
    uint32_t* pixels = nullptr;
    Check(source->Map(0, &no_reads, reinterpret_cast<void**>(&pixels)) == S_OK, "VFG endpoint upload");
    std::fill_n(pixels, WORDS * HEIGHT, padding);
    for (UINT row = 0; row < HEIGHT; ++row) std::fill_n(pixels + row * WORDS, WIDTH, color);
    pixels[(HEIGHT - 1) * WORDS + WIDTH - 1] = last;
    source->Unmap(0, nullptr);
    gpu->list->CopyResource(target.Get(), source.Get());
    gpu->Transition(target.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    gpu->Submit();
    return target;
  };
  const auto previous = make_input(A, 0u, A);
  const auto current = make_input(B, 0u, B);
  const auto copy = make_input(A & 0x3fffffffu, 0xffffffffu, A & 0x3fffffffu);
  const auto moved = make_input(A, 0u, A ^ 0x10000000u);
  const auto interpolated = make_input(A ^ 0x00100000u, 0u, A ^ 0x00100000u);
  backend::vfg::EndpointComparison endpoints;
  Check(endpoints.Initialize(gpu->device.Get(), WIDTH, HEIGHT, ROW_PITCH, HDR10_FORMAT) == S_OK,
        "VFG offline endpoint shader creates on WARP");
  bool duplicate = false;
  Check(endpoints.Begin(previous.Get(), current.Get(), copy.Get()) == S_OK, "VFG begins endpoint comparison");
  const auto repeated_begin = endpoints.Begin(previous.Get(), current.Get(), moved.Get());
  const auto finished = endpoints.Finish(&duplicate);
  Check(repeated_begin == E_UNEXPECTED && finished == S_OK && duplicate,
        "VFG rejects a repeated Begin and finishes the original endpoint comparison despite alpha and padding changes");
  Check(endpoints.Compare(previous.Get(), current.Get(), current.Get(), &duplicate) == S_OK && duplicate,
        "VFG offline comparison identifies an exact copy of the next endpoint");
  Check(endpoints.Compare(previous.Get(), current.Get(), interpolated.Get(), &duplicate) == S_OK && !duplicate,
        "VFG offline comparison identifies an image distinct from both endpoints by the sparse dispatch");
  Check(endpoints.Compare(previous.Get(), moved.Get(), copy.Get(), &duplicate) == S_OK && duplicate,
        "VFG restores the full dispatch when only the last pixel distinguishes the endpoints");
  Check(endpoints.Begin(previous.Get(), current.Get(), copy.Get()) == S_OK && endpoints.Retire() == S_OK,
        "VFG retires a comparison without reading its result");
  Check(endpoints.Begin(previous.Get(), current.Get(), moved.Get()) == S_OK
            && endpoints.Finish(&duplicate) == S_OK && !duplicate,
        "VFG reuses the retired comparison and detects a 10-bit image change away from the sample grid");
  Check(endpoints.Compare(previous.Get(), previous.Get(), copy.Get(), &duplicate) == S_OK && !duplicate,
        "VFG offline comparison distinguishes a static pair with equal endpoints");
}

inline void RunMedia(d3d12_test::Gpu* gpu, HWND window) {
  namespace playout = vfg::pacing::playout;
  constexpr uint32_t MIDPOINT = 2, MULTIPLIER = 4;
  const vfg::MediaMidpoint timing{.previous_due = vfg::Clock::time_point{}, .target = vfg::Clock::time_point{20ms},
                                  .base_due = vfg::Clock::time_point{40ms}};
  const auto cold = playout::Admit({.source = {1, 1, 2, 3}, .source_period_ms = 40.,
                                   .first_image_tail_ms = .5, .base_tail_ms = .5, .multiplier = MULTIPLIER,
                                   .sample_model_generation = 3, .natural_base_at = 40.});
  playout::Phase midpoint{.index = MIDPOINT, .state = playout::PhaseState::READABLE, .readable_at = 10., .tail_ms = .5};
  midpoint.not_before = vfg::Milliseconds(timing.PhaseDue(MIDPOINT, MULTIPLIER));
  constexpr playout::Opportunity early{.display_at = 10.5, .writable_at = 10.};
  playout::Observation observed{.source = cold.source, .now = 10., .opportunities = {&early, 1},
                                .phases = {&midpoint, 1}, .base_ready = true};
  Check(cold.timing == playout::Timing::UNMEASURED && cold.base_at == 40. && midpoint.not_before == 20.
            && playout::Choose(cold, observed).action == playout::Action::WAIT,
        "VFG cold media does not expose a GPU-ready midpoint before its authorized phase time");
  constexpr playout::Opportunity due{.display_at = 20.5, .writable_at = 20.};
  observed.now = 20.;
  observed.opportunities = {&due, 1};
  const auto selected = playout::Choose(cold, observed);
  Check(selected.action == playout::Action::IMAGE && selected.phase == MIDPOINT,
        "VFG cold media can present its GPU-ready I2 at the authorized 20 ms opportunity");

  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::MEDIA_CAPTION);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::MEDIA_EMPTY);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::MEDIA_FULL_COLOR);
}

inline void RunColdSourceClocks(d3d12_test::Gpu* gpu, HWND window) {
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::LATE_FIRST_PHASE);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::LATE_FIRST_PHASE_PROJECTED_CLOCK);
}

inline void Run(d3d12_test::Gpu* gpu, HWND window) {
  RunEndpointComparison(gpu);
  RunMissingSdk(gpu, window, FORMAT, SDR_SPACE);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE);
  RunPhaseLifecycle(gpu, window, HDR10_FORMAT, HDR10_SPACE);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::STREAMLINE_2X);
  RunPhaseLifecycle(gpu, window, HDR10_FORMAT, HDR10_SPACE, FixtureCase::STREAMLINE_3X);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::STREAMLINE_DIRECT_2X);
  RunPhaseLifecycle(gpu, window, HDR10_FORMAT, HDR10_SPACE, FixtureCase::STREAMLINE_DIRECT_3X);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::STREAMLINE_RETIRE);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::STREAMLINE_RETIRE_PRIVATE);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::STREAMLINE_PARTIAL);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::STREAMLINE_PARTIAL_BUSY);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::STREAMLINE_RATE);
  RunMedia(gpu, window);
  RunColdSourceClocks(gpu, window);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::GENERATED_RETRY);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::NONBLOCKING);
  RunPhaseLifecycle(gpu, window, FORMAT, SDR_SPACE, FixtureCase::DBL_BUSY);
  RunMissingSdk(gpu, window, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
}
}  // namespace standalone_vfg_window_cases
