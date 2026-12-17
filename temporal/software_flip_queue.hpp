/* SPDX-License-Identifier: MIT
 * Nexus staged DXGI presenter. Upstream clock: unlocker_pacing_meter.h, MFG-Unlocker
 * 753953773d4925bece82f92f191d0747b9973105. See LICENSE-MFG-Unlocker.
 */
#pragma once

#include "../temporal_xefg_pacing_api.hpp"
#include "standalone_xefg_physical_group.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif
#include "software_batch_pacing.hpp"
#include "unlocker_pacing_meter.h"

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {

class SoftwareGateRetirement {
 public:
  template <typename Open, typename Signal, typename Completed, typename Device>
  HRESULT Seal(bool has_gates, bool require_retired, bool may_submit, Open open, Signal signal, Completed completed,
               Device device) noexcept {
    if (const auto removed = device(); FAILED(removed)) return removed;
    if (!has_gates) return S_OK;
    const auto failure = [device](HRESULT result) {
      const auto removed = device();
      return (FAILED(removed) ? removed : result);
    };
    if (!signaled_) {
      if (!may_submit) return DXGI_ERROR_WAS_STILL_DRAWING;
      if (const auto result = open(); result != S_OK) {
        return failure(FAILED(result) ? result : DXGI_ERROR_WAS_STILL_DRAWING);
      }
      const auto result = signal();
      if (result != S_OK) return failure(FAILED(result) ? result : DXGI_ERROR_WAS_STILL_DRAWING);
      signaled_ = true;
    }
    if (!require_retired) return S_OK;
    const auto value = completed();
    if (value == UINT64_MAX) return failure(DXGI_ERROR_DEVICE_REMOVED);
    return (value >= 1 ? S_OK : failure(DXGI_ERROR_WAS_STILL_DRAWING));
  }

 private:
  bool signaled_ = false;
};

class SoftwareFlipQueue {
  using Clock = ::sdk_pacing::cadence::JitterBufferClock;
  using Lead = ::sdk_pacing::cadence::GatePassLead;
  using Margin = ::sdk_pacing::cadence::WaitMargin;
  template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
 public:
  struct Image {
    uint64_t epoch{}, generation{}, sequence{}, copy{}, pacing_epoch{};
    uint32_t source{}, outputs{}, position{}, sync{}, flags{};
    int64_t receiver_arrival{}, source_entry{}, source_period{}, stage_ready{};
    std::shared_ptr<standalone_xefg::PhysicalGroup> physical;
  };
  enum class Bypass : uint32_t {
    NONE, PRESENT_MODE, SMALL_CHAIN, GROUP_MISMATCH, WATCHDOG, QUEUE_FULL, GATE_FAILURE,
    UNAVAILABLE, CAPACITY_UNKNOWN, SERIAL_GROUP,
  };
  enum class WaitOwner : uint32_t { RECEIVER, DISPLAY_ALLOCATOR, DISPLAY_RETRY, SERIAL_COPY, SERIAL_TIMER };
  struct Decision {
    uint64_t gate = 0;
    uint64_t serial = 0;
    Bypass bypass = Bypass::NONE;
    int64_t handoff = 0;
    int64_t interval = 0;
  };

  static constexpr int64_t STALL_NS = 250'000'000;

  using Publish = void (*)(void*, uint64_t pacing_epoch, bool applied) noexcept;

  bool Available() const noexcept { return usable_; }

  bool CanPace() noexcept {
    std::lock_guard lock(mutex_);
    return usable_ && !failed_ && !stop_;
  }

  HRESULT RecoverFailedGate() noexcept {
    std::lock_guard lock(mutex_);
    if (!usable_ || !failed_ || issued_ <= opened_) return S_OK;
    const auto result = FlushLocked();
    if (result == S_OK) return S_OK;
    const auto removed = device_->GetDeviceRemovedReason();
    return (FAILED(removed) ? removed : DXGI_ERROR_WAS_STILL_DRAWING);
  }
  static bool SupportsMode(UINT sync, UINT flags) noexcept {
    return (sync == 0 && (flags & ~DXGI_PRESENT_ALLOW_TEARING) == 0) || (sync == 1 && flags == 0);
  }

  void Initialize(IDXGISwapChain4* chain, ID3D12CommandQueue* display, ID3D12Fence* copy,
                  ID3D12CommandQueue* producer, ID3D12CommandQueue* application,
                  void* context, Publish publish) noexcept {
    context_ = context;
    publish_ = publish;
    chain_ = chain;
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) return;
    frequency_ = frequency.QuadPart;
    if (!display || !copy || !producer || !application) return;
    Ptr<IUnknown> display_id, producer_id, application_id;
    if (FAILED(display->QueryInterface(IID_PPV_ARGS(&display_id))) ||
        FAILED(producer->QueryInterface(IID_PPV_ARGS(&producer_id))) ||
        FAILED(application->QueryInterface(IID_PPV_ARGS(&application_id))) ||
        display_id == producer_id || display_id == application_id) return;
    Ptr<ID3D12Device> device;
    if (FAILED(display->GetDevice(IID_PPV_ARGS(&device))) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate_))) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&retired_)))) return;
    device_ = device;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&pass_));
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ready_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    interrupt_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                    TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!wake_ || !ready_event_ || !interrupt_ || !timer_) return;
    display_ = display;
    copy_ = copy;
    try { worker_ = std::thread([this] { Run(); }); }
    catch (...) { return; }
    usable_ = true;
  }
  ~SoftwareFlipQueue() {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
      if (interrupt_ != nullptr) SetEvent(interrupt_);
      if (wake_ != nullptr) SetEvent(wake_);
    }
    if (worker_.joinable()) worker_.join();
    for (auto h : {wake_, ready_event_, interrupt_, timer_}) if (h) CloseHandle(h);
  }

  // Call under physical submission ownership. With require_retired, poll
  // only: Close retains the receiver until the fence has actually retired.
  bool DeviceRemoved() const noexcept { return device_ != nullptr && FAILED(device_->GetDeviceRemovedReason()); }

  HRESULT Seal(bool require_retired = false, bool may_submit = true) noexcept {
    std::lock_guard lock(mutex_);
    stop_ = true;
    if (interrupt_ != nullptr) SetEvent(interrupt_);
    if (wake_ != nullptr) SetEvent(wake_);
    return retirement_.Seal(issued_ != 0, require_retired, may_submit,
        [this] { return FlushLocked(); },
        [this] {
          const auto result = display_->Signal(retired_.Get(), 1);
#if defined(NR_NEXUS_DEV_CONTROL)
          if (xefg_stage_timing::Enabled()) {
            TraceLoggingWrite(xefg_stage_timing::Provider(), "NxUnlockerSoftwareGateSeal",
                TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "Chain"),
                TraceLoggingUInt64(issued_, "LastGate"), TraceLoggingHResult(result, "Result"));
          }
#endif
          return result;
        },
        [this] { return retired_->GetCompletedValue(); },
        [this] { return device_ != nullptr ? device_->GetDeviceRemovedReason() : S_OK; });
  }

  // The physical submission owner serializes every latency change. Yield to a
  // newly observed external setting for the rest of this receiver's lifetime.
  HRESULT RestoreLatency() noexcept {
    if (!written_latency_) return S_OK;
    UINT current{};
    if (FAILED(chain_->GetMaximumFrameLatency(&current))) return DXGI_ERROR_WAS_STILL_DRAWING;
    if (current == written_latency_) {
      if (FAILED(chain_->SetMaximumFrameLatency(original_latency_)) ||
          FAILED(chain_->GetMaximumFrameLatency(&current))) return DXGI_ERROR_WAS_STILL_DRAWING;
      if (current == written_latency_) return DXGI_ERROR_WAS_STILL_DRAWING;
    }
    external_latency_ |= current != original_latency_;
    written_latency_ = 0;
    return S_OK;
  }

  void Finish() noexcept {
    if (!usable_) return;
    if (Seal(false) == S_OK && issued_ && retired_->GetCompletedValue() < 1) {
      retired_->SetEventOnCompletion(1, nullptr);
    }
  }

  // A timing generation changes without closing this physical writer.
  HRESULT Invalidate() noexcept {
    std::lock_guard lock(mutex_);
    const auto result = FlushLocked();
    if (result == S_OK) {
      last_epoch_ = last_generation_ = 0;
    }
    return result;
  }

  Decision BeforePresent(const Image& image) noexcept {
    const bool first = image.position == 0;
    const bool mode = SupportsMode(image.sync, image.flags);
    const bool supported_count = standalone_xefg::SupportsSoftwarePacedOutputCount(image.outputs);
    UINT buffers = 0, latency = 0;
    if (first && chain_ && mode) {
      DXGI_SWAP_CHAIN_DESC1 desc{};
      if (SUCCEEDED(chain_->GetDesc1(&desc))) buffers = desc.BufferCount;
      if (FAILED(chain_->GetMaximumFrameLatency(&latency))) latency = 0;
      if (written_latency_ && latency && latency != written_latency_) {
        external_latency_ = true;
        written_latency_ = 0;
      }
      const auto needed = image.outputs - 1;
      if (CanPace() && !external_latency_ && supported_count &&
          image.source && buffers >= needed && latency && latency < needed) {
        if (chain_->SetMaximumFrameLatency(needed) == S_OK) {
          if (!written_latency_) original_latency_ = latency;
          written_latency_ = needed;
          if (FAILED(chain_->GetMaximumFrameLatency(&latency))) latency = 0;
        }
      }
      if (image.sync) RefreshFloor();
    }
    // Capacity queries must let the meter release gates while DXGI runs.
    std::lock_guard lock(mutex_);
    if ((last_epoch_ != image.epoch || last_generation_ != image.generation) && FlushLocked() == S_OK) {
      last_epoch_ = image.epoch;
      last_generation_ = image.generation;
    }
    SelectOwnerScope(image);
    if (first) {
      buffers_ = buffers;
      base_latency_ = latency_ = latency;
      capacity_known_ = buffers >= 2 && buffers <= DXGI_MAX_SWAP_CHAIN_BUFFERS && latency > 0 && latency <= 16;
      capacity_ = (capacity_known_ ? latency : 0);
    }
    const auto now = Qpc();
    const auto previous_handoff = last_handoff_;
    if (first) last_handoff_ = now;
    const auto bypass = [&](Bypass reason) {
      serial_group_ = true;
      restart_clock_ = true;
      TraceBypass(image, reason, now);
      return Decision{.serial = serial_.load(), .bypass = reason,
                      .handoff = (first ? now : 0), .interval = last_interval_};
    };
    if (!mode || !image.source || !supported_count) {
      return bypass(Bypass::PRESENT_MODE);
    }
    if (!usable_ || !image.copy || failed_ || stop_) return bypass(Bypass::UNAVAILABLE);
    if (issued_ > opened_ && Ns(now - progress_) > 400'000'000) {
      failed_ = true;
      FlushLocked();
      return bypass(Bypass::WATCHDOG);
    }
    if (first) {
      group_ = {};
      serial_group_ = false;
      if (!capacity_known_) return bypass(Bypass::CAPACITY_UNKNOWN);
      if (::sdk_pacing::cadence::SmallChain(false, capacity_, image.outputs - 1)) {
        return bypass(Bypass::SMALL_CHAIN);
      }
      group_ = image;
    } else if (serial_group_) {
      return bypass(Bypass::SERIAL_GROUP);
    } else if (!group_.source || image.source != group_.source || image.outputs != group_.outputs ||
               image.position != next_ || image.position >= image.outputs ||
               image.sequence != group_.sequence + image.position || image.sync != group_.sync) {
      group_ = {};
      return bypass(Bypass::GROUP_MISMATCH);
    }
    if (count_ == ring_.size()) {
      group_ = {};
      return bypass(Bypass::QUEUE_FULL);
    }
    next_ = image.position + 1;
    if (next_ == image.outputs) group_ = {};
    Item& item = ring_[(head_ + count_) % ring_.size()];
    item = {};
    item.image = image;
    item.value = issued_ + 1;
    item.serial = serial_.load();
    item.buffers = buffers_;
    item.base_latency = base_latency_;
    item.latency = latency_;
    item.capacity = capacity_;
    item.enqueued = now;
    if (accepted_anchor_sequence_ != 0 && accepted_anchor_sequence_ + 1 == image.sequence) {
      item.accepted_entry = accepted_anchor_entry_;
      item.accepted_return = accepted_anchor_return_;
    }
    if (first) {
      item.handoff = now;
      item.previous_handoff = previous_handoff;
      item.restart = std::exchange(restart_clock_, false);
      if (accepted_base_gate_ && accepted_base_sequence_ + 1 == image.sequence) {
        item.previous_base_gate = accepted_base_gate_;
        item.previous_base_accept = accepted_base_return_;
      }
      if (!item.restart && previous_handoff && wait_total_ > 0) {
        item.own_wait = wait_total_;
        item.coupled = pressure_proven_;
        item.full = pressure_proven_ && latency_ > image.outputs;
      }
      wait_total_ = 0;
      pressure_proven_ = false;
    }
    item.floor = image.sync ? refresh_ns_ : 0;
    // The staged queue's copy Signal already precedes this GPU Wait. Reserve an item before
    // installing the Wait; failed calls never leave an unowned wait on the game display queue.
    ++count_;
    if (FAILED(display_->Wait(gate_.Get(), item.value))) {
      --count_;
      failed_ = true;
      FlushLocked();
      return bypass(Bypass::GATE_FAILURE);
    }
    random_ ^= random_ << 13; random_ ^= random_ >> 17; random_ ^= random_ << 5;
    if (pass_ && !pass_off_.load() && (random_ & (samples_.load() < 128 ? 7u : 31u)) == 0) {
      item.pass = SUCCEEDED(display_->Signal(pass_.Get(), item.value));
      if (!item.pass) pass_off_ = true;
    }
    if (issued_ == opened_) progress_ = now;
    gates_[item.value % gates_.size()] = {.gate = item.value, .sequence = image.sequence};
    issued_ = item.value;
    SetEvent(wake_);
    return {.gate = issued_, .serial = item.serial, .handoff = item.handoff, .interval = last_interval_};
  }

  uint64_t RetryPressure() noexcept {
    std::lock_guard lock(mutex_);
    // Only accepted Presents can establish that our closed gates fill the chain.
    if (!capacity_known_) return 0;
    unsigned pending = 0;
    uint64_t latest = 0;
    for (const auto gate : accepted_gates_) {
      if (gate > opened_) {
        ++pending;
        latest = (std::max)(latest, gate);
      }
    }
    return pending >= latency_ ? latest : 0;
  }
  void PresentAccepted(const Image& image, const Decision& decision, int64_t entry, int64_t returned,
                       bool reanchor, bool serial_timed = false) noexcept {
    std::lock_guard lock(mutex_);
    const bool current = image.epoch == last_epoch_ && image.generation == last_generation_;
    if (current && image.source && image.physical != nullptr && decision.gate != 0) {
      image.physical->ExpectGate(image.position + 1 < image.outputs ? image.position + 1 : 0u);
    }
    if (current && image.source && image.position + 1 < image.outputs) {
      if (!decision.gate && (!decision.serial || decision.serial == serial_.load())) {
        // A small chain can use a serial timer instead of a queue gate.
        // The timed wait on this exact accepted I is the pacing receipt.
        if (image.sequence > owner_sequence_) SelectOwnerScope(image);
        PublishOutcome(image, serial_timed ? GateOutcome::PACED : GateOutcome::BYPASSED);
      } else {
        auto& proof = gates_[decision.gate % gates_.size()];
        if (decision.serial == serial_.load() && proof.gate == decision.gate && proof.sequence == image.sequence) {
          proof.accepted = true;
          PublishOutcome(image, proof.outcome);
        }
      }
    }
    if (!current || decision.serial != serial_.load()) return;
    const auto gate = decision.gate;
    if (gate > opened_) accepted_gates_[gate % accepted_gates_.size()] = gate;
    accepted_anchor_sequence_ = (reanchor ? image.sequence : 0);
    accepted_anchor_entry_ = (reanchor ? entry : 0);
    accepted_anchor_return_ = (reanchor ? returned : 0);
    if (image.outputs >= 2 && image.position + 1 == image.outputs) {
      accepted_base_gate_ = gate;
      accepted_base_sequence_ = image.sequence;
      accepted_base_return_ = returned;
    }
  }

  void ExpediteRetry(uint64_t gate) noexcept {
    std::lock_guard lock(mutex_);
    if (gate <= opened_ || expedite_gate_.load() == gate) return;
    expedite_gate_.store(gate);
    SetEvent(wake_);
  }
  void BaseOnly() noexcept {
    std::lock_guard lock(mutex_);
    group_ = {};
    restart_clock_ = true;
    last_handoff_ = last_interval_ = last_opening_ = wait_total_ = 0;
    accepted_anchor_sequence_ = 0;
    accepted_anchor_entry_ = accepted_anchor_return_ = 0;
    accepted_base_gate_ = accepted_base_sequence_ = 0;
    accepted_base_return_ = 0;
    pressure_proven_ = false;
  }

  int64_t LastOpening(const Image& image) noexcept {
    std::lock_guard lock(mutex_);
    return (image.epoch == last_epoch_ && image.generation == last_generation_ ? last_opening_ : 0);
  }

  void ObserveWait(WaitOwner owner, uint64_t sequence, uint64_t epoch, uint64_t value,
                   int64_t start, int64_t end, [[maybe_unused]] bool verified_game_thread = false) noexcept {
    if (start <= 0 || start >= end) return;
    std::lock_guard lock(mutex_);
    const auto begin = owner == WaitOwner::RECEIVER ? start : (std::max)(start, last_handoff_);
    int64_t overlap = -1;
    if (value && last_epoch_ == epoch && begin < end &&
        (last_hold_count_ < holds_.size() || begin >= holds_[last_hold_next_].start)) {
      overlap = 0;
      const auto intersect = [&](const Hold& hold) {
        if (!hold.gate) return;
        if (owner == WaitOwner::DISPLAY_RETRY) {
          if (hold.gate > value || accepted_gates_[hold.gate % accepted_gates_.size()] != hold.gate) return;
        } else if (hold.copy >= value) {
          return;
        }
        overlap += (std::max)(int64_t{0}, (std::min)(hold.end, end) - (std::max)(hold.start, begin));
      };
      for (const auto& hold : holds_) intersect(hold);
      auto active = active_hold_;
      if (active.gate) {
        active.end = Qpc();
        intersect(active);
      }
      // The display worker serializes its own waits between two first handoffs.
      // A receiver wait can overlap that interval and is reported separately.
      if (overlap > 0 && last_handoff_ && (owner == WaitOwner::DISPLAY_ALLOCATOR || owner == WaitOwner::DISPLAY_RETRY)) {
        wait_total_ += overlap;
        if (owner == WaitOwner::DISPLAY_RETRY) pressure_proven_ = true;
      }
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "NxUnlockerSoftwareWait",
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "Chain"),
          TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(sequence, "Sequence"),
          TraceLoggingUInt32(static_cast<uint32_t>(owner), "Owner"),
          TraceLoggingUInt64(value, "DependencyValue"), TraceLoggingInt64(start, "WaitBeginQpc"),
          TraceLoggingInt64(end, "WaitEndQpc"), TraceLoggingInt64(overlap > 0 ? overlap : -1, "OwnWaitQpc"),
          TraceLoggingBool(verified_game_thread, "VerifiedGameThread"));
    }
#endif
  }

  int64_t StallTicks() const noexcept { return Ticks(STALL_NS); }

 private:
  enum class GateOutcome { PENDING, PACED, BYPASSED };

  // Keep the latest resolved physical I while a newer I has only half its proof.
  // A completed bypass outranks every older opening, including one in the same batch.
  void PublishOutcome(const Image& image, GateOutcome outcome) noexcept {
    // This callback is reached only after both gate outcome and real Present
    // acceptance. Keep the late proof on this exact source, not the latest UI owner.
    if (outcome != GateOutcome::PENDING && image.physical != nullptr) {
      image.physical->ResolveGate(image.position + 1, outcome == GateOutcome::PACED);
    }
    if (outcome == GateOutcome::PENDING || image.sequence <= owner_sequence_
        || image.outputs != owner_outputs_ || image.pacing_epoch != owner_epoch_) return;
    owner_sequence_ = image.sequence;
    const bool applied = outcome == GateOutcome::PACED;
    if (applied != applied_) {
      applied_ = applied;
      if (publish_) publish_(context_, owner_epoch_, applied);
    }
  }

  void ResetOwner() noexcept {
    if (applied_ && publish_) publish_(context_, owner_epoch_, false);
    applied_ = false;
    owner_sequence_ = 0;
    gates_ = {};
  }

  void SelectOwnerScope(const Image& image) noexcept {
    if (image.pacing_epoch == owner_epoch_ && image.outputs == owner_outputs_) return;
    ResetOwner();
    owner_epoch_ = image.pacing_epoch;
    owner_outputs_ = image.outputs;
    if (image.sequence) owner_sequence_ = image.sequence - 1;
  }

  struct GateProof {
    uint64_t gate{}, sequence{};
    bool accepted{};
    GateOutcome outcome = GateOutcome::PENDING;
  };
  std::array<GateProof, 64> gates_{};
  uint64_t owner_sequence_ = 0, owner_epoch_ = 0;
  uint32_t owner_outputs_ = 0;
  bool applied_ = false;
  void* context_ = nullptr;
  Publish publish_ = nullptr;

  struct Item {
    Image image{};
    uint64_t value{}, serial{};
    uint64_t previous_base_gate{};
    uint32_t buffers{},base_latency{},latency{},capacity{};
    int64_t floor{}, enqueued{}, own_wait{-1}, handoff{}, previous_handoff{}, accepted_entry{}, accepted_return{};
    int64_t previous_base_accept{};
    bool coupled{}, full{}, pass{}, restart{};
  };
  struct Hold { uint64_t gate{}, copy{}; int64_t start{}, end{}; };
  static int64_t Qpc() noexcept { LARGE_INTEGER v{}; QueryPerformanceCounter(&v); return v.QuadPart; }
  int64_t Ns(int64_t ticks) const noexcept {
    return ticks / frequency_ * 1000000000 + ticks % frequency_ * 1000000000 / frequency_;
  }
  int64_t Ticks(int64_t ns) const noexcept {
    return ns / 1000000000 * frequency_ + ns % 1000000000 * frequency_ / 1000000000;
  }
  void RefreshFloor() noexcept {
    const auto now = Qpc();
    if (last_refresh_ && Ns(now - last_refresh_) < 1000000000) return;
    last_refresh_ = now;
    DXGI_FRAME_STATISTICS stats{};
    if (SUCCEEDED(chain_->GetFrameStatistics(&stats)) && stats.SyncQPCTime.QuadPart > 0) {
      if (refresh_count_ && stats.SyncRefreshCount > refresh_count_ && stats.SyncQPCTime.QuadPart > refresh_qpc_)
        refresh_ns_ = Ns(stats.SyncQPCTime.QuadPart - refresh_qpc_) / (stats.SyncRefreshCount - refresh_count_);
      refresh_count_ = stats.SyncRefreshCount;
      refresh_qpc_ = stats.SyncQPCTime.QuadPart;
    }
  }
  HRESULT FlushLocked() noexcept {
    ++serial_;
    ResetOwner();
    if (interrupt_) SetEvent(interrupt_);
    if (wake_) SetEvent(wake_);
    const auto reached = (issued_ != 0 ? gate_->GetCompletedValue() : 0);
    if (reached == UINT64_MAX) {
      failed_ = true;
      const auto removed = device_->GetDeviceRemovedReason();
      return (FAILED(removed) ? removed : DXGI_ERROR_DEVICE_REMOVED);
    }
    if (reached < issued_) {
      const auto result = gate_->Signal(issued_);
      const auto after = gate_->GetCompletedValue();
      const auto device_result = device_->GetDeviceRemovedReason();
      const bool removed = FAILED(device_result);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "NxUnlockerSoftwareGateReset",
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()), "Chain"),
            TraceLoggingUInt64(last_epoch_, "Epoch"), TraceLoggingUInt64(last_generation_, "Generation"),
            TraceLoggingUInt64(reached + 1, "FirstGate"), TraceLoggingUInt64(issued_, "LastGate"),
            TraceLoggingInt64(Qpc(), "AttemptQpc"), TraceLoggingHResult(result, "Result"),
            TraceLoggingBool(removed, "DeviceRemoved"));
      }
#endif
      if (removed || after == UINT64_MAX) {
        failed_ = true;
        return (removed ? device_result : DXGI_ERROR_DEVICE_REMOVED);
      }
      if (result != S_OK || after < issued_) {
        failed_ = true;
        return (FAILED(result) ? result : DXGI_ERROR_WAS_STILL_DRAWING);
      }
    }
    opened_ = issued_;
    head_ = count_ = next_ = 0;
    group_ = {};
    accepted_gates_ = {};
    accepted_anchor_sequence_ = 0;
    accepted_anchor_entry_ = accepted_anchor_return_ = 0;
    accepted_base_gate_ = accepted_base_sequence_ = 0;
    accepted_base_return_ = 0;
    expedite_gate_.store(0);
    wait_total_ = 0;
    pressure_proven_ = false;
    holds_ = {};
    active_hold_ = {};
    last_handoff_ = last_opening_ = last_interval_ = 0;
    serial_group_ = false;
    restart_clock_ = false;
    last_hold_count_ = last_hold_next_ = 0;
    return S_OK;
  }
  void TraceBypass([[maybe_unused]] const Image& i, [[maybe_unused]] Bypass reason,
                   [[maybe_unused]] int64_t now) const noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled())
      TraceLoggingWrite(xefg_stage_timing::Provider(), "NxUnlockerSoftwareBypass",
        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()),"Chain"), TraceLoggingUInt64(i.epoch,"Epoch"),
        TraceLoggingUInt64(i.sequence,"Sequence"), TraceLoggingUInt32(i.source,"Source"),
        TraceLoggingUInt32(i.position,"Position"), TraceLoggingUInt32(i.outputs,"Outputs"),
        TraceLoggingUInt32(static_cast<uint32_t>(reason),"Reason"), TraceLoggingUInt32(buffers_,"Buffers"),
        TraceLoggingUInt32(base_latency_,"BaseLatency"),TraceLoggingUInt32(latency_,"Latency"),
        TraceLoggingUInt32(capacity_,"Capacity"),TraceLoggingBool(capacity_known_,"CapacityKnown"),
        TraceLoggingUInt64(i.generation,"Generation"),TraceLoggingInt64(now,"DecisionQpc"),
        TraceLoggingInt64(i.position == 0 ? now : 0,"PhysicalHandoffQpc"),
        TraceLoggingInt64(i.receiver_arrival,"ReceiverArrivalQpc"),TraceLoggingInt64(i.source_entry,"SourceEntryQpc"));
#endif
  }
  bool ShouldOpenEarly(const Item& item) const noexcept {
    return expedite_gate_.load() == item.value;
  }

  bool SleepUntil(int64_t target, const Item& item) noexcept {
    const auto spin = wait_margin_.Margin();
    while (serial_.load() == item.serial && !ShouldOpenEarly(item)) {
      const auto now = Ns(Qpc());
      if (now >= target) return true;
      const auto due = target - spin;
      if (timer_ && due > now + 100000) {
        LARGE_INTEGER relative{};
        relative.QuadPart = -(due - now) / 100;
        if (SetWaitableTimer(timer_, &relative, 0, nullptr, nullptr, FALSE)) {
          const HANDLE handles[]{interrupt_, wake_, timer_};
          if (WaitForMultipleObjects(3, handles, FALSE, 100) == WAIT_OBJECT_0 + 2) {
            wait_margin_.Add(Ns(Qpc()) - due);
          }
          continue;
        }
      }
      YieldProcessor();
    }
    return false;
  }
  // 1 = GPU ready, 0 = open early, -1 = retired, device loss or stall.
  int AwaitCopy(const Item& item, int64_t deadline, int64_t& observed, bool may_expedite = false) noexcept {
    if (serial_.load() != item.serial) return -1;
    if (may_expedite && ShouldOpenEarly(item)) return 0;
    auto completed = copy_->GetCompletedValue();
    if (completed == UINT64_MAX) return -1;
    if (completed >= item.image.copy) { observed = Qpc(); return 1; }
    if (deadline > 0 && Ns(Qpc()) >= deadline) return 0;
    if (FAILED(copy_->SetEventOnCompletion(item.image.copy, ready_event_))) return -1;
    const auto stall = Ns(Qpc()) + STALL_NS;
    const auto until = deadline > 0 ? (std::min)(stall,deadline) : stall;
    for (;;) {
      if (serial_.load() != item.serial) return -1;
      if (may_expedite && ShouldOpenEarly(item)) return 0;
      completed = copy_->GetCompletedValue();
      if (completed == UINT64_MAX) return -1;
      if (completed >= item.image.copy) { observed = Qpc(); return 1; }
      auto left = until - Ns(Qpc());
      if (left <= 0) return deadline > 0 && deadline <= stall ? 0 : -1;
      const HANDLE handles[]{interrupt_, ready_event_, wake_, timer_};
      // Readiness is allowed to wake the worker before the signal deadline.
      if (timer_ && left > wait_margin_.Margin()) {
        LARGE_INTEGER rel{}; rel.QuadPart = -(left - wait_margin_.Margin()) / 100;
        if (SetWaitableTimer(timer_,&rel,0,nullptr,nullptr,FALSE)) {
          const auto timer_due = until - wait_margin_.Margin();
          if (WaitForMultipleObjects(4,handles,FALSE,250) == WAIT_OBJECT_0+3)
            wait_margin_.Add(Ns(Qpc())-timer_due);
          continue;
        }
      }
      if (left > 2000000) WaitForMultipleObjects(3,handles,FALSE,1);
      else YieldProcessor();
    }
  }
  void Run() noexcept {
    SetThreadDescription(GetCurrentThread(), L"Nexus Unlocker software gate");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    Clock clock;
    clock.SetBufferFraction(0.5); clock.SetFirstAtReadiness(true); clock.SetUnmetered(true);
    SoftwareBatchPacing batch_pacing;
    uint64_t previous_serial = 0, previous_gate = 0;
    int64_t last_open = 0, nominal_base = 0;
    for (;;) {
      Item item;
      bool successor_queued = false;
      {
        std::unique_lock lock(mutex_);
        if (stop_) return;
        if (failed_) {
          FlushLocked();
          return;
        }
        if (!count_) { lock.unlock(); WaitForSingleObject(wake_,50); continue; }
        item = ring_[head_]; head_ = (head_+1)%ring_.size(); --count_;
        if (count_) {
          const auto& next = ring_[head_];
          successor_queued = next.serial == item.serial && next.image.sequence == item.image.sequence + 1 &&
                             next.image.outputs == item.image.outputs;
        }
        ResetEvent(interrupt_);
      }
      if (previous_serial != item.serial || item.restart) {
        clock.Reset(); last_open = nominal_base = 0; previous_serial = item.serial;
        batch_pacing.Reset();
        previous_gate = 0;
      }
      const bool first = item.image.position == 0;
      const bool base = item.image.position + 1 == item.image.outputs;
      clock.SetCapacity(item.buffers);
      if (first) clock.SetFloor(item.floor);
      auto slot = clock.Slot(first);
      const auto interval = clock.Interval();
      if (slot > 0 && item.accepted_return > 0) {
        // Retry and serialized output rejoin at successful DXGI return.
        slot = (std::max)(slot, Ns(item.accepted_return) + interval);
      }
      if (first) nominal_base = slot > 0 ? slot + (item.image.outputs-1)*clock.Interval() : 0;
      [[maybe_unused]] const auto untrimmed_base = (base ? slot : 0);
      [[maybe_unused]] const auto unadjusted_slot = slot;
      const auto previous_base_accept = (item.previous_base_gate == previous_gate ? item.previous_base_accept : 0);
      slot = batch_pacing.SelectSlot(slot, interval, item.image.outputs, item.image.position,
                                     item.image.sync != 0, Ns(previous_base_accept), item.accepted_return > 0,
                                     successor_queued);
      auto lead = pass_off_.load() ? int64_t{500000} : pass_lead_.Lead(500000);
      if (item.image.sync && item.floor > 0 && clock.Interval() > 0 && clock.Interval() <= item.floor)
        lead = (std::max)(lead,item.floor/2);
      auto committed = slot;
      int64_t ready = 0;
      const auto waited = AwaitCopy(item, slot > 0 ? slot - lead : 0, ready, true);
      if (waited == 1 && slot > 0) {
        committed = (std::min)(slot, Ns(ready)+Clock::kMaximumHold);
        {
          std::lock_guard lock(mutex_);
          if (item.serial != serial_.load()) continue;
          if (Ns(ready) < committed - lead) {
            active_hold_ = {.gate = item.value, .copy = item.image.copy, .start = ready};
          }
        }
        SleepUntil(committed - lead, item);
      }
      int64_t signal = 0;
      bool expedited = false;
      {
        std::lock_guard lock(mutex_);
        if (item.serial != serial_.load()) continue;
        if (expedite_gate_.load() == item.value) {
          expedited = true;
          expedite_gate_.store(0);
        }
        if (expedited) {
          committed = 0;
        }
        signal = Qpc();
        if (FAILED(gate_->Signal(item.value))) {
          failed_ = true;
          FlushLocked();
          continue;
        }
        opened_ = item.value; progress_ = signal;
        auto& proof = gates_[item.value % gates_.size()];
        if (expedited && proof.gate == item.value) {
          proof.outcome = GateOutcome::BYPASSED;
          if (proof.accepted) PublishOutcome(item.image, proof.outcome);
        }
        if (active_hold_.gate == item.value) {
          active_hold_.end = signal;
          holds_[last_hold_next_] = active_hold_;
          last_hold_next_ = (last_hold_next_+1)%holds_.size();
          last_hold_count_ = (std::min)(last_hold_count_+1,holds_.size());
          active_hold_ = {};
        }
      }
      const bool readable = waited == 1 || (waited == 0 && AwaitCopy(item,0,ready) == 1);
      if (item.serial != serial_.load()) continue;
      Clock::Release release{};
      [[maybe_unused]] const auto previous_compensation = clock.Compensated();
      if (readable) {
        const auto earliest_open = Ns((std::max)(ready, signal));
        // The current output is already released. Feed its actual lower bound
        // into Plan so a timer overshoot or late copy moves every later slot.
        const auto opening = (std::max)(committed, earliest_open);
        clock.SetPassLatency(slot <= 0 && !pass_off_.load() ? pass_lead_.Pass() : 0);
        release = clock.Plan(Ns(ready), first ? Ns(item.handoff) : 0, first, item.image.outputs,
          last_open,item.coupled,item.full,item.own_wait >= 0 ? Ns(item.own_wait) : -1,
          opening,0,-1);
        batch_pacing.ObserveOpening(slot, release.ns, earliest_open, Ns(ready), Ns(item.image.source_entry),
                                    release.interval, item.image.outputs,
                                    item.image.position, item.image.sync != 0, expedited);
      } else {
        clock.Reset();
        batch_pacing.Reset();
        release.ns = Ns((std::max)(signal, ready));
      }
      previous_gate = item.value;
      last_open = readable ? Ns((std::max)(signal,ready)) : Ns(signal);
      {
        std::lock_guard lock(mutex_);
        if (item.serial != serial_.load()) continue;
        auto& proof = gates_[item.value % gates_.size()];
        if (!expedited && proof.gate == item.value) {
          proof.outcome = readable ? GateOutcome::PACED : GateOutcome::BYPASSED;
          if (proof.accepted) PublishOutcome(item.image, proof.outcome);
        }
        last_interval_ = Ticks(release.interval);
        last_opening_ = Ticks(last_open);
      }
      if (item.pass && waited == 1 && !pass_off_.load()) {
        const auto limit = signal + Ticks(3000000);
        int64_t elapsed = 0;
        while (serial_.load() == item.serial) {
          const auto value = pass_->GetCompletedValue();
          const auto now = Qpc();
          if (value == UINT64_MAX) { pass_off_ = true; break; }
          if (value >= item.value) { elapsed = (std::max)(int64_t{1},Ns(now-signal)); break; }
          if (now >= limit) { elapsed = 3000000; break; }
          YieldProcessor();
        }
        if (elapsed) { pass_lead_.Add(elapsed); samples_ = pass_lead_.Samples(); }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        const auto& i = item.image;
        const unsigned flags = (waited == 1 ? 1u : 0u) | (waited == 0 ? 2u : 0u) |
          (item.coupled ? 4u : 0u) | (item.full ? 8u : 0u) | (readable ? 16u : 0u) |
          (item.own_wait >= 0 ? 32u : 0u) | (previous_compensation != clock.Compensated() ? 64u : 0u);
        TraceLoggingWrite(xefg_stage_timing::Provider(),"NxUnlockerSoftwareRelease",
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_.Get()),"Chain"),TraceLoggingUInt64(i.epoch,"Epoch"),
          TraceLoggingUInt64(i.sequence,"Sequence"),TraceLoggingUInt32(i.source,"Source"),
          TraceLoggingUInt32(i.outputs,"Outputs"),TraceLoggingUInt32(i.position,"Position"),
          TraceLoggingUInt64(item.value,"Gate"),TraceLoggingInt64(item.handoff,"BatchArrivalQpc"),
          TraceLoggingInt64(Ticks(release.interval * i.outputs),"SourcePeriodQpc"),
          TraceLoggingInt64(i.stage_ready,"StageReadyQpc"),TraceLoggingInt64(ready,"BackbufferReadyQpc"),
          TraceLoggingInt64(Ticks(slot),"SlotQpc"),TraceLoggingInt64(signal,"ReleaseQpc"),
          TraceLoggingInt64(Ticks(release.ns),"OpeningQpc"),TraceLoggingInt64(item.own_wait,"OwnWaitQpc"),
          TraceLoggingInt64(Ticks(nominal_base),"NominalBaseQpc"),
          TraceLoggingInt64(item.enqueued,"EnqueuedQpc"),TraceLoggingUInt64(i.copy,"CopyFenceValue"),
          TraceLoggingUInt32(item.buffers,"Buffers"),TraceLoggingUInt32(item.base_latency,"BaseLatency"),
          TraceLoggingUInt32(item.latency,"Latency"),TraceLoggingUInt32(item.capacity,"Capacity"),
          TraceLoggingUInt32(flags,"Flags"),TraceLoggingUInt64(i.generation,"Generation"),
          TraceLoggingInt64(item.handoff,"PhysicalHandoffQpc"),
          TraceLoggingInt64(item.previous_handoff,"PreviousHandoffQpc"),
          TraceLoggingInt64(i.receiver_arrival,"ReceiverArrivalQpc"),
          TraceLoggingInt64(i.source_entry,"SourceEntryQpc"),
          TraceLoggingInt64(i.source_period,"AppPeriodQpc"),
          TraceLoggingInt64(item.accepted_entry,"PreviousRetryAcceptEntryQpc"),
          TraceLoggingInt64(item.accepted_return,"PreviousAcceptReturnQpc"),
          TraceLoggingBool(expedited,"ExpeditedForRetry"),
          TraceLoggingBool(false,"RetiredBorrowedI"),
          TraceLoggingBool(base,"IsBase"),
          TraceLoggingInt64(Ticks(untrimmed_base),"UntrimmedBaseQpc"),
          TraceLoggingBool(base && batch_pacing.LateInterpolation() && slot == unadjusted_slot,
                           "PreservedLateGroupSpacing"),
          TraceLoggingInt64(Ticks(batch_pacing.BaseTarget()),"PhaseBaseTargetQpc"),
          TraceLoggingInt64(previous_base_accept,"PhasePreviousBaseAcceptQpc"),
          TraceLoggingInt64(Ticks(batch_pacing.LateInterpolation() ? unadjusted_slot - slot : 0),
                            "PhaseRecoveryQpc"));
      }
#endif
      if (!readable) {
        std::lock_guard lock(mutex_);
        if (item.serial == serial_.load()) {
          failed_ = true;
          FlushLocked();
        }
      }
    }
  }
  UINT original_latency_ = 0, written_latency_ = 0;
  bool external_latency_ = false;
  Ptr<IDXGISwapChain4> chain_;
  Ptr<ID3D12Device> device_;
  Ptr<ID3D12CommandQueue> display_;
  Ptr<ID3D12Fence> gate_,pass_,copy_,retired_;
  std::mutex mutex_;
  std::thread worker_;
  HANDLE wake_{},ready_event_{},interrupt_{},timer_{};
  std::array<Item,64> ring_{};
  std::array<Hold,64> holds_{};
  std::array<uint64_t,64> accepted_gates_{};
  Hold active_hold_{};
  size_t head_{},count_{},last_hold_count_{},last_hold_next_{};
  uint64_t issued_{},opened_{},last_epoch_{},last_generation_{};
  uint64_t accepted_anchor_sequence_{};
  uint64_t accepted_base_gate_{}, accepted_base_sequence_{};
  std::atomic_uint64_t expedite_gate_{0};
  std::atomic_uint64_t serial_{1},samples_{0};
  std::atomic_bool pass_off_{false};
  Image group_{};
  unsigned next_{},buffers_{},latency_{},base_latency_{},capacity_{},refresh_count_{};
  uint32_t random_{0xb598d3a1u};
  int64_t frequency_{1},progress_{},wait_total_{},refresh_qpc_{},refresh_ns_{},last_refresh_{};
  int64_t last_handoff_{}, last_opening_{}, last_interval_{}, accepted_anchor_entry_{}, accepted_anchor_return_{};
  int64_t accepted_base_return_{};
  Lead pass_lead_;
  Margin wait_margin_;
  bool stop_{},failed_{},usable_{},capacity_known_{},pressure_proven_{},serial_group_{},restart_clock_{};
  SoftwareGateRetirement retirement_;
};

}
