/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "../temporal_fg_api.hpp"
#include "../temporal_xefg_pacing_api.hpp"
#include "standalone_xefg_direct.hpp"
#include "software_flip_queue.hpp"
#include "standalone_xefg_pacing_policy.hpp"
#include "standalone_xefg_output_factory.hpp"
#include "standalone_xefg_bridge_order.hpp"
#include "standalone_xefg_staged_output.hpp"
#include "xefg_streamline_output.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {
using Microsoft::WRL::ComPtr;

inline constexpr GUID PROXY_LIFETIME_DATA{0x7d4deb69, 0xc8f7, 0x40e7, {0x86, 0x0d, 0xe2, 0xe1, 0x98, 0x57, 0x38, 0x03}};

inline int64_t OutputQpc() noexcept {
  LARGE_INTEGER point{};
  QueryPerformanceCounter(&point);
  return point.QuadPart;
}

struct PacingAttribution {
  uint64_t first = 0;
  bool interpolation_submitted = false;
  bool release_wait_completed = false;
  std::optional<PacingOwner> published;

  std::optional<PacingOwner> Observe(const ConfirmedOutputPacing::Batch& batch, uint64_t sequence,
                                    bool nexus_legacy_pair, bool waited, HRESULT result) noexcept {
    if (result != S_OK || batch.outputs < 2 || sequence < batch.first || sequence - batch.first >= batch.outputs) {
      return std::nullopt;
    }
    if (first != batch.first) {
      *this = {.first = batch.first};
    }
    interpolation_submitted |= sequence - batch.first < batch.outputs - 1;
    release_wait_completed |= waited;
    if (!interpolation_submitted) return std::nullopt;
    const auto owner = (nexus_legacy_pair || release_wait_completed ? PacingOwner::NEXUS : PacingOwner::UNCONFIRMED);
    if (published == owner) return std::nullopt;
    published = owner;
    return owner;
  }
};

class SwapChain;

// Source cadence belongs to the application queue. GPU-ready observations
// use a private fence on that queue, separate from the SDK's output queue.
class Timing : public std::enable_shared_from_this<Timing> {
 public:
  struct Arrival {
    PacingPolicy::Slot slot;
    uint64_t generation = 0;
    uint32_t source_id = 0;
    DWORD application_thread = 0;
    bool application_in_present = false;
    bool scoped_source = false;
  };

  struct ReleaseTime {
    int64_t target = 0;
    int64_t source_ready = 0;
    int64_t batch_base = 0;
    bool scheduled = false;
  };

  struct ConfirmedOutput {
    ConfirmedOutputPacing::Batch batch;
    uint64_t pacing_epoch = 0;
    bool nexus_legacy_pair = false;
    std::shared_ptr<standalone_xefg::PhysicalGroup> physical;
    std::shared_ptr<const standalone_xefg::streamline::Inputs> inputs;
    bool use_ingress_base = false;
  };

  struct SdkRelaySetupFailure {
    const char* method = nullptr;
    HRESULT result = S_OK;
    UINT value = 0;
  };

  explicit Timing(ID3D12CommandQueue* source_queue, std::shared_ptr<PhysicalOutput> physical = {},
                  bool foreground_writer = true, UINT max_paced_interpolations = 1,
                  BridgeCopyOrder* bridge_copy_order = nullptr, bool pace_output = true,
                  const void* sdk_relay_writer = nullptr, bool nexus_software = false,
                  bool require_relay_source_ownership = false, DeviceIdentity relay_identity = nullptr,
                  std::shared_ptr<standalone_xefg::streamline::Session> session = {}) noexcept
      : physical_(std::move(physical)), foreground_writer_(foreground_writer), bridge_copy_order_(bridge_copy_order),
        sdk_relay_writer_(sdk_relay_writer),
        require_relay_source_ownership_(require_relay_source_ownership), relay_identity_(relay_identity),
        streamline(std::move(session)),
        snapshot_group_size_(sdk_relay_writer == nullptr && (max_paced_interpolations > 1 || streamline != nullptr)
                                 ? max_paced_interpolations + 1 : 0),
        snapshot_count_(3 * snapshot_group_size_), pace_output_(pace_output && sdk_relay_writer == nullptr && !streamline),
        nexus_software_(nexus_software && pace_output_ && snapshot_group_size_ >= 3),
        source_queue_(source_queue) {
    if (sdk_relay_writer_ != nullptr) return;
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    frequency_ = frequency.QuadPart;
    cancel_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                  TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (snapshot_count_ != 0) return;
    ComPtr<ID3D12Device> device;
    if (source_queue_ == nullptr || FAILED(source_queue_->GetDevice(IID_PPV_ARGS(&device)))
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&source_fence_)))) return;
    source_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (source_event_ == nullptr) return;
    source_progress_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    source_wait_ = CreateThreadpoolWait(
        +[](PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
          auto& timing = *static_cast<Timing*>(context);
          std::unique_lock lock(timing.mutex_);
          timing.armed_source_ = false;
          timing.RefreshSources();
        }, this, nullptr);
  }
  Timing(const Timing&) = delete;
  Timing& operator=(const Timing&) = delete;
  ~Timing() {
    if (source_wait_ != nullptr) {
      {
        std::unique_lock lock(mutex_);
        stopping_ = true;
      }
      SetThreadpoolWait(source_wait_, nullptr, nullptr);
      WaitForThreadpoolWaitCallbacks(source_wait_, TRUE);
      CloseThreadpoolWait(source_wait_);
      if (next_source_signal_ > source_fence_->GetCompletedValue()) {
        source_fence_->SetEventOnCompletion(next_source_signal_, nullptr);
      }
    }
    if (source_progress_ != nullptr) CloseHandle(source_progress_);
    if (source_event_ != nullptr) CloseHandle(source_event_);
    if (timer_ != nullptr) CloseHandle(timer_);
    if (cancel_ != nullptr) CloseHandle(cancel_);
  }

  bool Available() const noexcept {
    if (require_relay_source_ownership_ && (sdk_relay_writer_ == nullptr || source_queue_ == nullptr)) return false;
    if (sdk_relay_writer_ != nullptr) return physical_ != nullptr && physical_->ManagedHandoff() && bridge_copy_order_ == nullptr;
    return frequency_ > 0 && cancel_ != nullptr && timer_ != nullptr;
  }

  bool UsesNexusSoftwarePacing() const noexcept { return nexus_software_; }
  ID3D12CommandQueue* ApplicationQueue() const noexcept { return source_queue_.Get(); }

  std::optional<SdkRelaySetupFailure> ReadSdkRelaySetupFailure() noexcept {
    std::shared_lock lock(mutex_);
    return sdk_relay_setup_failure_;
  }

  void RecordSdkRelaySetupFailure(SdkRelaySetupFailure failure) noexcept {
    std::unique_lock lock(mutex_);
    if (!sdk_relay_setup_failure_.has_value()) {
      sdk_relay_setup_failure_ = failure;
    }
  }

  const std::shared_ptr<PhysicalOutput> physical_;
  const bool foreground_writer_;
  BridgeCopyOrder* const bridge_copy_order_;
  const void* const sdk_relay_writer_;
  const bool require_relay_source_ownership_;
  const DeviceIdentity relay_identity_;
  const std::shared_ptr<standalone_xefg::streamline::Session> streamline;
  const UINT snapshot_group_size_;
  // Accept a whole source while the previous two can still own in-flight snapshots.
  const UINT snapshot_count_;
  SwapChain* presenter = nullptr;  // Borrowed while the corresponding SDK proxy is live.

  void BindSoftwareQueue(SoftwareFlipQueue* queue) noexcept {
    std::unique_lock lock(mutex_);
    software_queue_ = queue;
  }

  void RecordSourceBackpressure(int64_t elapsed) noexcept {
    std::unique_lock lock(mutex_);
    source_backpressure_ += elapsed;
  }

  void BeginApplication(bool eligible, uint32_t source_id) noexcept {
    std::unique_lock lock(mutex_);
    application_thread_ = GetCurrentThreadId();
    application_in_present_ = true;
    application_entry_ = 0;
    if (!eligible) {
      ResetSchedule();
      return;
    }
    eligible_ = true;
    application_entry_ = OutputQpc();
    policy_.ObserveSource(application_entry_, true, std::exchange(source_backpressure_, 0));
    auto& stamp = sources_[source_index_++ % sources_.size()];
    stamp = {.entry = application_entry_, .source_id = source_id, .generation = generation_,
             .period = policy_.Period(application_entry_)};
    if (source_wait_ != nullptr && SUCCEEDED(source_queue_->Signal(source_fence_.Get(), next_source_signal_ + 1))) {
      stamp.fence = ++next_source_signal_;
      RefreshSources();
    }
  }

  void EndApplicationCall() noexcept {
    std::unique_lock lock(mutex_);
    application_in_present_ = false;
    application_entry_ = 0;
  }

  bool IsApplicationCallback(DWORD caller) noexcept {
    std::shared_lock lock(mutex_);
    return application_in_present_ && caller == application_thread_;
  }

  void EndApplication(bool accepted_pair) noexcept {
    std::unique_lock lock(mutex_);
    if (!accepted_pair) {
      ResetSchedule();
    }
  }

  void Suspend() noexcept {
    std::unique_lock lock(mutex_);
    // Retired groups can still drain in order, but cannot renew the label.
    ResetPacingEvidence();
    ResetSchedule();
  }

  void BeginOutputChange() noexcept {
    std::unique_lock lock(mutex_);
    ++output_changes_;
    ResetPacingEvidence();
    ResetSchedule();
  }

  void EndOutputChange() noexcept {
    std::unique_lock lock(mutex_);
    --output_changes_;
  }

  Arrival Assign(int64_t now, DWORD caller, bool paced) noexcept {
    std::unique_lock lock(mutex_);
    // A callback on the thread inside the Intel proxy call can use that
    // source's stamp. Other callbacks keep the burst's existing clock.
    const auto scope = (application_in_present_ && caller == application_thread_ ? application_entry_ : 0);
    const auto slot = (pace_output_ && paced && eligible_ && output_changes_ == 0 ? policy_.Assign(now, scope) : PacingPolicy::Slot{});
    const auto* stamp = FindSource(slot.source_entry);
    const auto source_id = (stamp != nullptr ? stamp->source_id : 0u);
    return {.slot = slot, .generation = generation_, .source_id = source_id,
            .application_thread = application_thread_, .application_in_present = application_in_present_,
            .scoped_source = scope != 0 && slot.source_entry == scope};
  }

  void Returned(const Arrival& arrival, int64_t now) noexcept {
    if (arrival.slot.batch == 0) return;
    std::unique_lock lock(mutex_);
    if (generation_ == arrival.generation) {
      policy_.Returned(arrival.slot.batch, now);
    }
  }

  ConfirmedOutput ConfirmedBatch(uint64_t first, UINT outputs, uint32_t source_id, bool legacy_pair = false) noexcept {
    std::shared_lock lock(mutex_);
    const auto pacing_epoch = pacing_evidence_.load(std::memory_order_relaxed) & ~PACING_EVIDENCE_MASK;
    // The managed legacy receiver owns physical release even when the optional
    // timer is off. The SDK-only path has no managed writer or confirmed range.
    const bool nexus_legacy_pair = legacy_pair && sdk_relay_writer_ == nullptr && snapshot_count_ == 0 && foreground_writer_
        && physical_ != nullptr && physical_->ManagedHandoff();
    for (const auto& stamp : sources_) {
      if (source_id != 0 && stamp.source_id == source_id && stamp.generation == generation_) {
        return {.batch = {.first = first, .generation = generation_, .source_id = source_id, .outputs = outputs,
                          .source_entry = stamp.entry, .period = stamp.period},
                .pacing_epoch = pacing_epoch, .nexus_legacy_pair = nexus_legacy_pair};
      }
    }
    return {.batch = {.first = first, .generation = generation_, .outputs = outputs},
            .pacing_epoch = pacing_epoch, .nexus_legacy_pair = nexus_legacy_pair};
  }

  bool Cancelled() const noexcept { return WaitForSingleObject(cancel_, 0) != WAIT_TIMEOUT; }

  bool IsCurrent(uint64_t generation) noexcept {
    std::shared_lock lock(mutex_);
    return generation == generation_;
  }

  std::shared_lock<std::shared_mutex> LockCurrentGeneration(uint64_t generation) noexcept {
    std::shared_lock lock(mutex_);
    if (generation != generation_) return {};
    return lock;
  }

  bool BeginRelease(const Arrival& arrival) noexcept {
    if (arrival.slot.step <= 0) return false;
    return BeginRelease(arrival.generation);
  }

  bool BeginRelease(uint64_t generation) noexcept {
    if (!pace_output_) return false;
    std::unique_lock lock(mutex_);
    if (generation_ != generation || !eligible_ || output_changes_ != 0) return false;
    ResetEvent(cancel_);
    return true;
  }

  // Resolve the observed source clock once at the batch head. The worker
  // can already hold the output when the application's queued fence fires.
  void AwaitSource(const Arrival& arrival) noexcept {
    if (source_progress_ == nullptr || source_wait_ == nullptr || arrival.slot.source_entry <= 0) return;
    const auto max_wait = frequency_ / 20;
    const auto min_wait = frequency_ / 250;
    const auto source_wait = (arrival.slot.step < max_wait / 4 ? arrival.slot.step * 4 : max_wait);
    const auto deadline = OutputQpc() + (source_wait < min_wait ? min_wait : source_wait);
    const HANDLE events[]{cancel_, source_progress_};
    for (;;) {
      {
        std::unique_lock lock(mutex_);
        if (generation_ != arrival.generation || !eligible_ || output_changes_ != 0) return;
        RefreshSources();
        const auto* stamp = FindSource(arrival.slot.source_entry);
        if (stamp == nullptr || stamp->fence == 0 || stamp->ready != 0) return;
        ResetEvent(source_progress_);
      }
      const auto remaining = deadline - OutputQpc();
      if (remaining <= 0) return;
      const auto timeout_ms = static_cast<DWORD>((remaining * 1000 + frequency_ - 1) / frequency_);
      if (WaitForMultipleObjects(2, events, FALSE, timeout_ms) != WAIT_OBJECT_0 + 1) return;
    }
  }

  ReleaseTime Schedule(const Arrival& arrival, int64_t now, bool paced) noexcept {
    std::unique_lock lock(mutex_);
    if (generation_ != arrival.generation || !eligible_ || output_changes_ != 0 || !paced
        || WaitForSingleObject(cancel_, 0) != WAIT_TIMEOUT) {
      if (generation_ == arrival.generation) {
        static_cast<void>(policy_.Schedule(arrival.slot, 0, now, false));
      }
      return {.target = now};
    }
    if (source_wait_ != nullptr) {
      RefreshSources();
    }
    const auto* stamp = FindSource(arrival.slot.source_entry);
    const auto gpu_ready = (stamp != nullptr ? stamp->ready : 0);
    const auto target = policy_.Schedule(arrival.slot, gpu_ready, now, true);
    return {.target = target, .source_ready = gpu_ready, .batch_base = policy_.BatchBase(), .scheduled = true};
  }

  void Expedite() const noexcept {
    if (cancel_ != nullptr) {
      SetEvent(cancel_);
    }
  }

  // Only the physical presenter arms this timer.
  HANDLE ArmDeadline(int64_t target) const noexcept {
    const auto remaining = target - OutputQpc();
    if (remaining <= 0) return nullptr;
    const auto ticks_100ns = static_cast<double>(remaining) * 10'000'000.0 / static_cast<double>(frequency_);
    LARGE_INTEGER due{.QuadPart = -static_cast<int64_t>(std::ceil(ticks_100ns))};
    return SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) ? timer_ : nullptr;
  }

  bool WaitUntil(int64_t target, int64_t expires = 0) const noexcept {
    return WaitForPacingTarget(target, expires, frequency_, OutputQpc,
        [this](int64_t wake) {
          const auto timer = ArmDeadline(wake);
          if (timer == nullptr) return wake <= OutputQpc();
          const HANDLE events[] = {cancel_, timer};
          return WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
        },
        [this] {
          if (Cancelled()) return false;
          YieldProcessor();
          return true;
        });
  }

  void Sent(const Arrival& arrival, int64_t entry, bool accepted, bool backpressured) noexcept {
    std::unique_lock lock(mutex_);
    if (arrival.generation == generation_) {
      policy_.OnSent(entry, accepted, backpressured);
    }
  }

  void RecordPacingOwner(uint64_t pacing_epoch, PacingOwner owner, uint32_t streamline_frames = 0) noexcept {
    auto evidence = pacing_evidence_.load(std::memory_order_relaxed);
    if ((evidence & ~PACING_EVIDENCE_MASK) != pacing_epoch) return;
    const auto expected = (streamline != nullptr ? PacingOwner::STREAMLINE : PacingOwner::NEXUS);
    const auto count = (owner == PacingOwner::STREAMLINE && streamline_frames <= 8 ? streamline_frames : 0u);
    const auto next = (owner == expected ? pacing_epoch | PACING_CONFIRMED | (uint64_t(count) << 1) : pacing_epoch);
    if (evidence != next) {
      pacing_evidence_.compare_exchange_strong(evidence, next, std::memory_order_relaxed);
    }
  }

  PacingOwner ReadPacingOwner() const noexcept {
    return ((pacing_evidence_.load(std::memory_order_relaxed) & PACING_CONFIRMED) != 0
            ? (streamline != nullptr ? PacingOwner::STREAMLINE : PacingOwner::NEXUS) : PacingOwner::UNCONFIRMED);
  }
  uint32_t ReadStreamlineMultiplier() const noexcept {
    return static_cast<uint32_t>((pacing_evidence_.load(std::memory_order_relaxed) & PACING_EVIDENCE_MASK) >> 1);
  }

  HRESULT Failure() const noexcept { return failure_.load(std::memory_order_acquire); }

  void Fail(HRESULT error) noexcept {
    HRESULT previous = S_OK;
    failure_.compare_exchange_strong(previous, error, std::memory_order_acq_rel);
    Suspend();
  }

 private:
  // The low bit records a confirmed Nexus-paced group. The generation in
  // the remaining bits keeps late worker completions from republishing it.
  static constexpr uint64_t PACING_CONFIRMED = 1;
  static constexpr uint64_t PACING_EVIDENCE_MASK = 31;

  void ResetPacingEvidence() noexcept {
    // All resets hold mutex_ exclusively. The worker only changes the low bit.
    const auto epoch = pacing_evidence_.load(std::memory_order_relaxed) & ~PACING_EVIDENCE_MASK;
    pacing_evidence_.store(epoch + PACING_EVIDENCE_MASK + 1, std::memory_order_relaxed);
  }

  struct Stamp {
    int64_t entry = 0;
    uint32_t source_id = 0;
    uint64_t generation = 0;
    int64_t period = 0;
    uint64_t fence = 0;
    int64_t ready = 0;
  };

  void ResetSchedule() noexcept {
    if (eligible_) {
      ++generation_;
      if (software_queue_) software_queue_->Invalidate();
    }
    eligible_ = false;
    policy_.Reset();
    source_backpressure_ = 0;
    Expedite();
  }

  const Stamp* FindSource(int64_t entry) const noexcept {
    if (entry <= 0) return nullptr;
    for (const auto& stamp : sources_) {
      if (stamp.entry == entry) return &stamp;
    }
    return nullptr;
  }

  void RefreshSources() noexcept {
    if (stopping_) return;
    const auto completed = source_fence_->GetCompletedValue();
    if (completed == UINT64_MAX) return;
    const auto observed = OutputQpc();
    bool advanced = false;
    for (auto& stamp : sources_) {
      if (stamp.fence != 0 && stamp.fence <= completed && stamp.ready == 0) {
        stamp.ready = observed;
        advanced = true;
      }
    }
    if (advanced && source_progress_ != nullptr) SetEvent(source_progress_);
    if (completed < next_source_signal_ && !armed_source_) {
      SetThreadpoolWait(source_wait_, source_event_, nullptr);
      armed_source_ = SUCCEEDED(source_fence_->SetEventOnCompletion(completed + 1, source_event_));
      if (!armed_source_) {
        SetThreadpoolWait(source_wait_, nullptr, nullptr);
      }
    }
  }

  std::shared_mutex mutex_;
  std::optional<SdkRelaySetupFailure> sdk_relay_setup_failure_;
  PacingPolicy policy_;
  const bool pace_output_;
  const bool nexus_software_;
  SoftwareFlipQueue* software_queue_ = nullptr;  // Borrowed until the presenter's worker has joined.
  const ComPtr<ID3D12CommandQueue> source_queue_;
  ComPtr<ID3D12Fence> source_fence_;
  std::array<Stamp, 16> sources_{};
  int64_t source_backpressure_ = 0;
  uint64_t source_index_ = 0;
  uint64_t next_source_signal_ = 0;
  uint64_t generation_ = 1;
  HANDLE source_event_ = nullptr;
  HANDLE source_progress_ = nullptr;
  PTP_WAIT source_wait_ = nullptr;
  HANDLE cancel_ = nullptr;
  HANDLE timer_ = nullptr;
  int64_t frequency_ = 0;
  int64_t application_entry_ = 0;
  DWORD application_thread_ = 0;
  unsigned output_changes_ = 0;
  std::atomic<HRESULT> failure_{S_OK};
  std::atomic_uint64_t pacing_evidence_{0};
  bool eligible_ = false;
  bool application_in_present_ = false;
  bool armed_source_ = false;
  bool stopping_ = false;
};

// SDK calls reserve staging slots. A single worker makes the real flip in
// FIFO order and releases the staging slot only after the GPU copy retires.
class SwapChain final : public IDXGISwapChain4 {
 public:
  static HRESULT Wrap(IDXGISwapChain4* physical, IDXGIFactory2* factory, ID3D12CommandQueue* producer,
                      ID3D12CommandQueue* display_queue, void* context, IDXGISwapChain1** output) noexcept {
    if (context == nullptr) return S_FALSE;
    const auto timing = static_cast<Timing*>(context)->weak_from_this().lock();
    if (timing == nullptr || !timing->Available()) return S_FALSE;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    BOOL fullscreen = FALSE;
    if (FAILED(physical->GetDesc1(&desc)) || FAILED(physical->GetFullscreenState(&fullscreen, nullptr))
        || fullscreen || desc.Stereo || desc.SampleDesc.Count != 1 || desc.BufferCount < 2
        || ((desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0
            && (timing->physical_ == nullptr || !timing->physical_->ProxyPacesLatency()))
        || (desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD && desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL)
        || (desc.Flags & (DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT
                         | DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY | DXGI_SWAP_CHAIN_FLAG_FOREGROUND_LAYER)) != 0) return S_FALSE;
    const auto slot = physical->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> buffer;
    if (slot >= desc.BufferCount || FAILED(physical->GetBuffer(slot, IID_PPV_ARGS(&buffer)))) return S_FALSE;
    auto* wrapper = new (std::nothrow) SwapChain(physical, factory, producer, display_queue, timing, desc.Flags);
    if (wrapper == nullptr) return S_FALSE;
    if (timing->require_relay_source_ownership_) {
      const auto identity = [&](ID3D12CommandQueue* queue) -> const void* {
        if (queue == nullptr) return nullptr;
        if (timing->relay_identity_ != nullptr) return timing->relay_identity_(queue);
        ComPtr<IUnknown> object;
        return (SUCCEEDED(queue->QueryInterface(IID_PPV_ARGS(&object))) ? object.Get() : nullptr);
      };
      const auto* production = identity(producer);
      const auto* display = identity(display_queue);
      const auto* application = identity(timing->ApplicationQueue());
      if (production == nullptr || display == nullptr || application == nullptr
          || production == display || production == application || display == application) {
        wrapper->Release();
        return S_FALSE;
      }
      wrapper->relay_cancelled_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
      if (wrapper->relay_cancelled_ == nullptr) {
        wrapper->Release();
        return S_FALSE;
      }
    }
    if (FAILED(wrapper->staged_.Initialize(producer, display_queue, physical, desc.BufferCount, timing->snapshot_count_))) {
      wrapper->Release();
      return S_FALSE;
    }
    if (timing->snapshot_count_ != 0 && timing->physical_ != nullptr && timing->physical_->ManagedHandoff()) {
      wrapper->tail_arrived_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
      wrapper->tail_deadline_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                         TIMER_MODIFY_STATE | SYNCHRONIZE));
    }
    if (timing->bridge_copy_order_ != nullptr && timing->snapshot_count_ == 0 && producer != display_queue
        && timing->physical_ != nullptr) {
      wrapper->copy_order_stopped_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
      if (wrapper->copy_order_stopped_ != nullptr && !wrapper->staged_.InitializeCopyOrder()) {
        wrapper->copy_order_stopped_.reset();
      }
    }
    if (timing->UsesNexusSoftwarePacing() && timing->physical_ && timing->physical_->ManagedHandoff()) {
      wrapper->software_.reset(new (std::nothrow) SoftwareFlipQueue());
      if (wrapper->software_ == nullptr) {
        wrapper->Release();
        return E_OUTOFMEMORY;
      }
      wrapper->software_->Initialize(physical, display_queue, wrapper->staged_.Fence(), producer,
          timing->ApplicationQueue(), timing.get(), +[](void* context, uint64_t epoch, bool applied) noexcept {
            static_cast<Timing*>(context)->RecordPacingOwner(epoch, applied ? PacingOwner::NEXUS : PacingOwner::UNCONFIRMED);
          });
    }
    if (timing->sdk_relay_writer_ == nullptr) {
      try {
        wrapper->worker_ = std::thread([wrapper] { wrapper->Run(); });
      } catch (...) {
        wrapper->Release();
        return S_FALSE;
      }
    }
    if (timing->physical_ != nullptr && timing->foreground_writer_) {
      if (!timing->physical_->ChangeWriter(nullptr, wrapper->WriterIdentity()) && timing->sdk_relay_writer_ != nullptr) {
        wrapper->Release();
        return S_FALSE;
      }
    }
    if (wrapper->software_ && wrapper->software_->Available()) timing->BindSoftwareQueue(wrapper->software_.get());
    timing->presenter = wrapper;
    *output = wrapper;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      ComPtr<ID3D12Resource> source;
      wrapper->staged_.GetBuffer(wrapper->staged_.Current(), IID_PPV_ARGS(&source));
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputAttach", TraceLoggingLevel(5),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(wrapper), "Output"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical), "SwapChain"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(display_queue), "Queue"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(producer), "ProducerQueue"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(buffer.Get()), "Buffer"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(source.Get()), "SourceBuffer"),
                        TraceLoggingUInt64(wrapper->staged_.AllocationBytes(), "Bytes"),
                        TraceLoggingUInt32(slot, "Slot"), TraceLoggingUInt32(desc.BufferCount, "BufferCount"),
                        TraceLoggingUInt32(desc.Flags, "ChainFlags"), TraceLoggingUInt32(desc.Format, "Format"),
                        TraceLoggingUInt32(desc.Width, "Width"), TraceLoggingUInt32(desc.Height, "Height"),
                        TraceLoggingBool(false, "ZeroCopy"));
    }
#endif
    return S_OK;
  }

  bool TryHandoffTo(SwapChain* next, uint64_t expected_outputs) noexcept {
    if (next == nullptr || next->timing_->physical_ == nullptr) return false;
    return TryHandoffToWriter(next->WriterIdentity(), *next->timing_->physical_, expected_outputs);
  }

  bool TryHandoffToWriter(const void* next, PhysicalOutput& output, uint64_t expected_outputs) noexcept {
    if (next == nullptr || timing_->physical_.get() != &output || RequiresRelaySourceOwnership()) return false;
    std::unique_lock present(present_mutex_, std::try_to_lock);
    if (!present.owns_lock()) return false;
    std::unique_lock work(work_mutex_, std::try_to_lock);
    if (!work.owns_lock() || pending_ != 0 || !recovered_bases_.empty() || presenting_
        || FAILED(Failure())) return false;
    const auto received = (timing_->sdk_relay_writer_ != nullptr ? SubmittedSequence() : sequence_);
    if (received != expected_outputs) return false;
    // Submitted copies remain ordered on the retained display queue, and
    // each receiver keeps its own storage alive through its copy fence.
    if (software_) {
      auto submission = output.LockSubmission();
      if (!output.CanPresent(this) || RetireSoftwareLocked(true) != S_OK) return false;
      return output.ChangeWriter(this, next);
    }
    return output.ChangeWriter(WriterIdentity(), next);
  }

  bool CanResizeHostBaseNow() noexcept {
    std::unique_lock lock(work_mutex_, std::try_to_lock);
    return lock.owns_lock() && !stopping_ && SUCCEEDED(Failure())
        && pending_ == 0 && recovered_bases_.empty() && !presenting_;
  }

  bool WaitForHostBaseHandoff(uint64_t expected_outputs) {
    if (timing_->physical_ == nullptr || !timing_->physical_->ManagedHandoff() || timing_->foreground_writer_
        || timing_->sdk_relay_writer_ != nullptr) return false;
    std::unique_lock work(work_mutex_);
    const auto finished = [this] { return pending_ == 0 && recovered_bases_.empty() && !presenting_; };
    // Only this host's already admitted B can be in flight. The blocking
    // caller has not admitted its next B, and no FG retirement lock is held.
    const auto settled = work_changed_.wait_for(work, std::chrono::milliseconds(50), [&] {
      return finished() || stopping_ || FAILED(Failure()) || sequence_ != expected_outputs;
    });
    return settled && !stopping_ && SUCCEEDED(Failure()) && finished() && sequence_ == expected_outputs
        && SubmittedSequence() == expected_outputs;
  }

  uint64_t SubmittedSequence() const noexcept { return submitted_sequence_.load(std::memory_order_acquire); }

  bool RequiresRelaySourceOwnership() const noexcept { return timing_->require_relay_source_ownership_; }
  bool RelayNeedsHandoff() const noexcept { return relay_rejected_.load(std::memory_order_acquire); }

  bool HasOwedRelayBase() const noexcept {
    if (!RequiresRelaySourceOwnership()) return false;
    auto submission = timing_->physical_->LockSubmission();
    return !relay_sources_.empty() && !relay_sources_.front().base.PhysicallyAccepted();
  }

  std::shared_ptr<std::atomic_bool> RetainAcceptedRelayRetry(
      const standalone_xefg::sdk_direct::RelaySource& source) const noexcept {
    if (!RequiresRelaySourceOwnership()) return {};
    auto submission = timing_->physical_->LockSubmission();
    if (relay_sources_.empty()) return {};
    const auto& pending = relay_sources_.back();
    return (pending.source == source && pending.base.delivery == BaseDelivery::PREPARING && pending.base.PhysicallyAccepted()
        ? pending.base.physical_acceptance : nullptr);
  }

  bool RetainsRelayBase(ID3D12Resource* image) noexcept {
    if (!RequiresRelaySourceOwnership() || image == nullptr) return false;
    std::lock_guard images(relay_images_mutex_);
    return std::any_of(relay_sources_.begin(), relay_sources_.end(), [image](const auto& entry) {
      return entry.base.image.Get() == image;
    });
  }

  // The caller preserves the registered texture contents until the relay or
  // host has finished reading them. A physically accepted retry needs only
  // the application receipt, which S_FALSE reports without resubmitting.
  HRESULT RegisterRelaySource(const standalone_xefg::sdk_direct::RelaySource& source, const BaseFrame& base,
                              ApplicationFrameIdentityDxgi application = {}) noexcept {
    if (!RequiresRelaySourceOwnership() || source.present_id == 0 || source.sequence == 0
        || (application.buffer_generation == 0) != (application.application_attempt == 0)
        || base.image == nullptr || base.ready_fence == nullptr || base.source_sequence != source.sequence
        || (base.flags & DXGI_PRESENT_TEST) != 0) return E_INVALIDARG;
    auto& output = *timing_->physical_;
    auto submission = output.LockSubmission();
    if (!output.CanPresent(WriterIdentity()) || WaitForSingleObject(relay_cancelled_.get(), 0) == WAIT_OBJECT_0) {
      return DXGI_ERROR_INVALID_CALL;
    }
    if (!relay_sources_.empty()) {
      const auto& last = relay_sources_.back();
      if (last.source == source) {
        if (!last_relay_admission_ || last_relay_admission_->application != application
            || last.base.delivery != BaseDelivery::PREPARING || last.base.image != base.image
            || last.base.ready_fence != base.ready_fence || last.base.ready_value != base.ready_value
            || last.base.interval != base.interval || last.base.flags != base.flags
            || last.base.color_version != base.color_version) return DXGI_ERROR_INVALID_CALL;
        if (last.base.PhysicallyAccepted()) return S_FALSE;
        return (last.next_position == 0 ? S_OK : DXGI_ERROR_WAS_STILL_DRAWING);
      }
      if (last.base.delivery == BaseDelivery::PREPARING) return DXGI_ERROR_INVALID_CALL;
    }
    const RelayAdmission admission{source, application};
    if (last_relay_admission_ && !admission.Follows(*last_relay_admission_)) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        const auto& previous = *last_relay_admission_;
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGRelaySourceRejected", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Receiver"),
            TraceLoggingUInt64(previous.source.epoch, "PreviousEpoch"),
            TraceLoggingUInt64(previous.source.sequence, "PreviousSequence"),
            TraceLoggingUInt32(previous.source.present_id, "PreviousPresentId"),
            TraceLoggingUInt64(previous.application.buffer_generation, "PreviousGeneration"),
            TraceLoggingUInt64(previous.application.application_attempt, "PreviousAttempt"),
            TraceLoggingUInt64(application.buffer_generation, "Generation"),
            TraceLoggingUInt64(application.application_attempt, "Attempt"),
            TraceLoggingUInt64(source.epoch, "Epoch"), TraceLoggingUInt64(source.sequence, "Sequence"),
            TraceLoggingUInt32(source.present_id, "PresentId"),
            TraceLoggingUInt64(base.color_version, "ColorVersion"),
            TraceLoggingInt32(DXGI_ERROR_INVALID_CALL, "Result"));
      }
#endif
      return DXGI_ERROR_INVALID_CALL;
    }
    try {
      auto preserved = base;
      preserved.delivery = BaseDelivery::PREPARING;
      preserved.physical_range_known = true;
      preserved.physical_acceptance = (preserved.physical != nullptr
          ? std::shared_ptr<std::atomic_bool>(preserved.physical, &preserved.physical->base_accepted)
          : std::make_shared<std::atomic_bool>(false));
      std::lock_guard images(relay_images_mutex_);
      relay_sources_.push_back({.source = source, .base = std::move(preserved)});
    } catch (...) {
      return E_OUTOFMEMORY;
    }
    last_relay_admission_ = admission;
    return S_OK;
  }

  void FinishRelaySource(const standalone_xefg::sdk_direct::RelaySource& source, HRESULT result) noexcept {
    if (!RequiresRelaySourceOwnership()) return;
    auto submission = timing_->physical_->LockSubmission();
    if (relay_sources_.empty() || relay_sources_.back().source != source) return;
    auto& base = relay_sources_.back().base;
    if (result == S_OK && !base.PhysicallyAccepted()) {
      base.delivery = BaseDelivery::SDK;
      // A relay which stops calling back must not keep accumulating closed
      // textures. Give normal late tails their actual ring capacity.
      if (relay_sources_.size() >= staged_.BufferCount()) {
        relay_rejected_.store(true, std::memory_order_release);
      }
    } else if (result != DXGI_ERROR_WAS_STILL_DRAWING) {
      std::lock_guard images(relay_images_mutex_);
      relay_sources_.pop_back();
    }
  }

  void StopRelayAdmission() noexcept {
    if (relay_cancelled_ != nullptr) {
      SetEvent(relay_cancelled_.get());
    }
  }

  bool RetireRelayTo(SwapChain* next, BaseFrame* retry = nullptr,
                     standalone_xefg::sdk_direct::Controller* controller = nullptr,
                     bool nonblocking = false) noexcept {
    const auto& output = timing_->physical_;
    if (!RequiresRelaySourceOwnership() || next == nullptr || next->timing_->physical_ != output
        || next->timing_->sdk_relay_writer_ != nullptr) return false;
    {
      std::unique_lock next_work(next->work_mutex_, std::defer_lock);
      if (nonblocking) {
        if (!next_work.try_lock()) return false;
      } else {
        next_work.lock();
      }
      auto submission = output->LockSubmission(nonblocking);
      if (nonblocking && output->ManagedHandoff() && !submission.owns_lock()) return false;
      if (!output->CanPresent(WriterIdentity()) || !next->recovered_bases_.empty()) return false;
      if (retry != nullptr && (relay_sources_.empty() || relay_sources_.back().base.delivery != BaseDelivery::PREPARING)) {
        return false;
      }
      std::unique_lock images(relay_images_mutex_, std::defer_lock);
      if (nonblocking) {
        if (!images.try_lock()) return false;
      } else {
        images.lock();
      }
      try {
        for (const auto& record : relay_sources_) {
          if (record.base.delivery != BaseDelivery::SDK || record.base.PhysicallyAccepted()) continue;
          next->recovered_bases_.push_back(record.base);
          next->recovered_bases_.back().delivery = BaseDelivery::HOST;
        }
      } catch (...) {
        next->recovered_bases_.clear();
        return false;
      }
      // Opening a gate and preparing host storage may be retried. Preserve
      // old admission and receipts until the physical writer actually moves.
      const auto transfer = [&] { return output->ChangeWriter(WriterIdentity(), next->WriterIdentity()); };
      if (!(controller == nullptr ? transfer() : controller->TryTransferRelayHandoff(transfer, nonblocking))) {
        next->recovered_bases_.clear();
        return false;
      }
      StopRelayAdmission();
      if (retry != nullptr) {
        *retry = std::move(relay_sources_.back().base);
      }
      relay_sources_.clear();
    }
    if (!nonblocking) {
      staged_.StopAdmission();
    }
    next->work_changed_.notify_all();
    return true;
  }

  uint64_t AdmittedSequence() noexcept {
    if (timing_->sdk_relay_writer_ != nullptr) return SubmittedSequence();
    std::unique_lock lock(work_mutex_);
    return sequence_;
  }

  bool HasCopyOrderWait() noexcept {
    std::unique_lock lock(work_mutex_);
    return copy_order_ingress_ != nullptr;
  }

  void BypassCopyOrderForDrain() noexcept {
    std::unique_lock lock(work_mutex_);
    if (copy_order_ingress_ == nullptr) return;
    timing_->bridge_copy_order_->Bypass(staged_.CopyOrderFence());
    ObserveCopyOrderBypassLocked();
  }

  void OrderCopyBeforeNextSource(ID3D12CommandQueue* source_queue, uint32_t source_id,
                                 uint64_t before) noexcept {
    if (copy_order_stopped_ == nullptr || source_queue == nullptr || source_queue == producer_.Get()
        || source_queue == display_queue_.Get()) return;
    std::unique_lock lock(work_mutex_);
    auto* const fence = staged_.CopyOrderFence();
    if (fence->GetCompletedValue() != copy_order_value_) return;
    ObserveCopyOrderBypassLocked();
    if (stopping_ || FAILED(Failure()) || !timing_->physical_->CanPresent(this)
        || scoped_copy_source_ != source_id || scoped_copy_sequence_ <= before
        || scoped_copy_sequence_ <= processed_copy_sequence_
        || copy_order_sequence_ != 0
        || !staged_.CopyOrderDisplayUseRetired()
        || (copy_order_ingress_ != nullptr && copy_order_ingress_.Get() != source_queue)) return;

    // This source has already queued its producer signal. The Bridge can
    // release the dependency during its own shutdown.
    const auto value = copy_order_value_ + 1;
    if (timing_->bridge_copy_order_->QueueWait(source_queue, fence, value) != S_OK) return;
    if (copy_order_ingress_ == nullptr) {
      copy_order_ingress_ = source_queue;
    }
    copy_order_value_ = value;
    copy_order_sequence_ = scoped_copy_sequence_;
  }
  HRESULT Failure() const noexcept { return timing_->Failure(); }
  PacingOwner ReadPacingOwner() const noexcept { return timing_->ReadPacingOwner(); }
  uint32_t ReadStreamlineMultiplier() const noexcept { return timing_->ReadStreamlineMultiplier(); }

  uint64_t BeginConfirmingOutputs() noexcept {
    std::unique_lock lock(work_mutex_);
    confirmed_sequence_ = sequence_;
    return sequence_;
  }

  bool ConfirmOutputs(uint64_t sequence, UINT outputs = 0, uint32_t source_id = 0,
                      BaseFrame* final_base = nullptr,
                      std::shared_ptr<const standalone_xefg::streamline::Inputs> inputs = {}) noexcept {
    {
      std::unique_lock lock(work_mutex_);
      if (discard_unconfirmed_.load(std::memory_order_acquire) || !confirmed_sequence_.has_value()
          || sequence < *confirmed_sequence_) return false;
      const bool snapshot_batch = timing_->snapshot_count_ != 0 && outputs != 0;
      if (snapshot_batch) {
        if (outputs > timing_->snapshot_group_size_ || sequence - *confirmed_sequence_ != outputs || sequence_ > sequence
            || confirmation_count_ == confirmations_.size()) return false;
        if (timing_->streamline != nullptr && sequence_ < *confirmed_sequence_) {
          // A second SDK receipt cannot replace a missing B from the first.
          discard_unconfirmed_ = true;
          work_changed_.notify_all();
          return false;
        }
      }
      // The B can be identifiable even when earlier slots in this range are not.
      const bool legacy_pair = !snapshot_batch && outputs == 2 && final_base != nullptr
          && sequence - *confirmed_sequence_ == outputs && confirmation_count_ < confirmations_.size();
      if (final_base != nullptr) {
        if (sequence == *confirmed_sequence_) return false;
        const bool known_range = snapshot_batch || legacy_pair || sequence - *confirmed_sequence_ == 1;
        try {
          const auto& physical = final_base->physical;
          auto accepted = (physical != nullptr
              ? std::shared_ptr<std::atomic_bool>(physical, &physical->base_accepted)
              : std::make_shared<std::atomic_bool>(false));
          confirmed_bases_.push_back({sequence, accepted, physical, known_range});
          final_base->physical_range_known = known_range;
          final_base->physical_acceptance = std::move(accepted);
        } catch (const std::bad_alloc&) {
          return false;
        }
      }
      // Legacy 2× can carry the same proven I…B range without changing its
      // copy/schedule path. The caller only supplies the count for a known set.
      if (snapshot_batch || legacy_pair) {
        const auto tail = (confirmation_head_ + confirmation_count_) % confirmations_.size();
        auto& group = confirmations_[tail];
        group = timing_->ConfirmedBatch(*confirmed_sequence_ + 1, outputs, source_id, legacy_pair);
        group.inputs = std::move(inputs);
        if (final_base != nullptr) group.physical = final_base->physical;
        ++confirmation_count_;
        if (timing_->streamline != nullptr && final_base && WaitingForPairBaseLocked(sequence)) {
          const auto& base = group.inputs->retained_base;
          if (base.image && base.image == final_base->image && base.ready_fence == final_base->ready_fence
              && base.ready_value == final_base->ready_value && base.color_version == final_base->color_version
              && base.source_sequence == final_base->source_sequence && base.source_sequence == group.inputs->frame.source_sequence) {
            // Choose once under the admission lock. An SDK callback arriving
            // before the worker runs must retire in exactly the same way.
            group.use_ingress_base = true;
            late_sdk_base_ = sequence;
          }
        }
      }
      confirmed_sequence_ = sequence;
    }
    work_changed_.notify_all();
    return true;
  }

  bool HasUnsettledOutputRange() noexcept {
    std::unique_lock lock(work_mutex_);
    return HasRejectedOutput() || (confirmed_sequence_.has_value() && sequence_ != *confirmed_sequence_);
  }

  bool SeparateBuffers(std::span<const void* const> colors, const void* (*identify)(IUnknown*) noexcept) const noexcept {
    const auto count = staged_.BufferCount();
    if (count == 0 || colors.empty()) return false;
    for (UINT i = 0; i < count; ++i) {
      ComPtr<ID3D12Resource> image;
      if (FAILED(staged_.GetBuffer(i, IID_PPV_ARGS(&image)))) return false;
      ComPtr<IUnknown> native;
      if (!identify && FAILED(image.As(&native))) return false;
      const auto* identity = identify ? identify(image.Get()) : native.Get();
      if (!identity || std::ranges::find(colors, identity) != colors.end()) return false;
    }
    return true;
  }

  bool ReadyForNextStagedSource(UINT outputs, std::chrono::milliseconds confirmed_tail_wait,
                                bool separate_pair = false) noexcept {
    std::unique_lock lock(work_mutex_);
    const auto usable = [this] {
      return !stopping_ && SUCCEEDED(Failure()) && !HasRejectedOutput() && !HasUnacceptedBase();
    };
    const auto unavailable = [&](const char* reason) {
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGStagedSourceUnavailable", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"), TraceLoggingString(reason, "Reason"),
            TraceLoggingUInt32(outputs, "RequestedOutputs"),
            TraceLoggingUInt64(confirmed_sequence_.value_or(0), "Confirmed"),
            TraceLoggingUInt64(sequence_, "Enqueued"), TraceLoggingUInt64(SubmittedSequence(), "Submitted"),
            TraceLoggingUInt32(static_cast<uint32_t>(pending_ + (presenting_ ? 1 : 0)), "Pending"),
            TraceLoggingBool(HasRejectedOutput(), "Rejected"), TraceLoggingBool(HasUnacceptedBase(), "MissedBase"),
            TraceLoggingHResult(Failure(), "Failure"));
      }
#endif
      return false;
    };
    if (!usable() || !confirmed_sequence_.has_value()) return unavailable("receiver-not-usable");
    const auto confirmed = *confirmed_sequence_;
    if (timing_->streamline != nullptr && confirmed_tail_wait.count() > 0) {
      // The locked 2x proxy can post B during the next application Present,
      // before its I. Keep this tail in the original FIFO and reserve space
      // for B plus the new pair. Never lend a second outstanding range.
      const auto can_overlap = [&] {
        if (!separate_pair || outputs != 2) return false;
        if (late_sdk_base_ == confirmed) {
          return SubmittedSequence() == confirmed && pending_ == 0 && !presenting_
              && staged_.SnapshotWritable(outputs);
        }
        return WaitingForPairBaseLocked(confirmed) && SubmittedSequence() == confirmed - 2
            && staged_.SnapshotWritable(3);
      };
      // A first activation can outlast an entire snapshot ring.
      const auto settled = work_changed_.wait_for(lock, std::chrono::seconds(1), [&] {
        return !usable() || sequence_ > confirmed
            || (sequence_ == confirmed && pending_ == 0 && !presenting_) || can_overlap();
      });
      return (settled && usable() && sequence_ <= confirmed
                  && (sequence_ < confirmed || staged_.SnapshotWritable(outputs)))
          || unavailable("streamline-tail");
    }
    if (!staged_.SnapshotWritable(outputs)) {
      if (!timing_->UsesNexusSoftwarePacing() || confirmed_tail_wait.count() <= 0 || sequence_ != confirmed) {
        return unavailable("snapshot-capacity");
      }
      // A confirmed backlog can temporarily fill the snapshot ring when the
      // game renders faster than the software-paced display. These pictures
      // already belong to this writer and can retire without another source.
      const auto wait_begin = OutputQpc();
      staged_.WatchSnapshotRoom(outputs, &work_mutex_, &work_changed_);
      const auto ready = work_changed_.wait_for(lock, std::chrono::nanoseconds(SoftwareFlipQueue::STALL_NS), [&] {
        return !usable() || sequence_ != confirmed || staged_.SnapshotWritable(outputs);
      });
      staged_.WatchSnapshotRoom(0);
      if (!ready || !usable() || sequence_ != confirmed) return unavailable("snapshot-drain");
      timing_->RecordSourceBackpressure(OutputQpc() - wait_begin);
      return true;
    }
    if (sequence_ == confirmed) return true;
    if (confirmed_tail_wait.count() <= 0 || sequence_ > confirmed
        || tail_arrived_ == nullptr || tail_deadline_ == nullptr) return unavailable("tail-not-eligible");
    // The previous SDK receipt already owns this range. Give its callbacks a
    // short chance to enqueue the tail. A normal Windows wait timeout can
    // round a millisecond up to a scheduler tick.
    LARGE_INTEGER due{.QuadPart = -10'000 * confirmed_tail_wait.count()};  // Relative 100 ns units.
    if (!ResetEvent(tail_arrived_.get())
        || !SetWaitableTimer(tail_deadline_.get(), &due, 0, nullptr, nullptr, FALSE)) return false;
    const HANDLE wake[]{tail_deadline_.get(), tail_arrived_.get()};
    waiting_for_confirmed_tail_ = true;
    while (sequence_ < confirmed && usable()) {
      lock.unlock();
      const auto result = WaitForMultipleObjects(static_cast<DWORD>(std::size(wake)), wake, FALSE, INFINITE);
      lock.lock();
      if (result != WAIT_OBJECT_0 + 1) break;
    }
    waiting_for_confirmed_tail_ = false;
    CancelWaitableTimer(tail_deadline_.get());
    return (usable() && sequence_ == confirmed && staged_.SnapshotWritable(outputs)) || unavailable("tail-wait");
  }

  bool HasRejectedOutput() const noexcept { return discard_unconfirmed_.load(std::memory_order_acquire); }

  bool HasUnacceptedBase() const noexcept { return missed_base_.load(std::memory_order_acquire); }

  bool HasWholeGroupCapacity(UINT outputs) noexcept {
    std::unique_lock lock(work_mutex_);
    return !stopping_ && staged_.SnapshotWritable(outputs);
  }

  bool HasUnconfirmedOutputs() noexcept {
    std::unique_lock lock(work_mutex_);
    return confirmed_sequence_.has_value() && sequence_ > *confirmed_sequence_;
  }

  void StopReceivingOutputs() noexcept {
    StopRelayAdmission();
    std::unique_lock present(present_mutex_, std::defer_lock);
    if (timing_->sdk_relay_writer_ != nullptr) {
      present.lock();
    }
    {
      std::unique_lock lock(work_mutex_);
      StopWorkerAdmissionLocked();
      timing_->Suspend();
    }
    work_changed_.notify_all();
  }

  HRESULT PollSoftwareRetirement() noexcept {
    if (!software_ || !software_->Available()) return S_OK;
    auto& output = *timing_->physical_;
    auto submission = output.LockSubmission();
    return RetireSoftwareLocked(output.CanPresent(this));
  }

  bool RetireTo(SwapChain* next, std::deque<BaseFrame>* bases, BaseFrame* retry = nullptr,
                bool nonblocking = false) noexcept {
    const auto& output = timing_->physical_;
    if (next == nullptr || output == nullptr || next->timing_->physical_ != output) return false;
    if (retry != nullptr && (bases->empty() || bases->back().delivery != BaseDelivery::PREPARING)) return false;
    std::unique_lock present(present_mutex_, std::defer_lock);
    // A relay must finish the current callback before handing off. The SDK
    // owner verifies the closing B because the relay sees untyped DXGI calls.
    if (timing_->sdk_relay_writer_ != nullptr && (retry != nullptr || !bases->empty() || !present.try_lock())) return false;
    if (next->timing_->sdk_relay_writer_ != nullptr && (!bases->empty() || retry != nullptr)) return false;
    {
      std::unique_lock work(work_mutex_, std::defer_lock);
      if (nonblocking) {
        if (!work.try_lock()) return false;
      } else {
        work.lock();
      }
      // Only actual physical submissions are serialized across the boundary.
      // The old worker and its staged resources can retire on their own queues.
      auto submission = output->LockSubmission(nonblocking);
      if (nonblocking && output->ManagedHandoff() && !submission.owns_lock()) return false;
      std::unique_lock next_work(next->work_mutex_, std::defer_lock);
      if (nonblocking && !next_work.try_lock()) return false;
      if (software_ && (!output->CanPresent(this) || RetireSoftwareLocked(true) != S_OK)) return false;
      if (timing_->streamline != nullptr
          && (!output->CanPresent(this) || FAILED(timing_->streamline->DisableForHandoff(nonblocking)))) return false;
      if (!output->ChangeWriter(WriterIdentity(), next->WriterIdentity())) return false;
      std::erase_if(*bases, [](const BaseFrame& base) { return base.PhysicallyAccepted(); });
      // The pending retry has no accepted output. Keep it with the caller;
      // the worker inherits only bases from accepted application presents.
      if (retry != nullptr) {
        *retry = std::move(bases->back());
        bases->pop_back();
      }
      if (!nonblocking) next_work.lock();
      next->recovered_bases_.swap(*bases);
      next_work.unlock();
      StopWorkerAdmissionLocked();
      timing_->Suspend();
    }
    work_changed_.notify_all();
    next->work_changed_.notify_all();
    return true;
  }

  HRESULT PresentRetainedBase(const BaseFrame& base) noexcept {
    const auto& output = timing_->physical_;
    if (output == nullptr || !output->CanPresent(this)) return DXGI_ERROR_INVALID_CALL;
    const bool nonblocking = (base.flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
    std::unique_lock present(present_mutex_, std::defer_lock);
    if (nonblocking) {
      if (!present.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      present.lock();
    }
    if (base.PhysicallyAccepted()) return S_OK;
    {
      std::unique_lock work(work_mutex_);
      // Older, already accepted bases take precedence over this retry.
      const auto idle = [this] { return stopping_ || (pending_ == 0 && recovered_bases_.empty() && !presenting_); };
      if (nonblocking && !idle()) return DXGI_ERROR_WAS_STILL_DRAWING;
      work_changed_.wait(work, idle);
      if (stopping_) return DXGI_ERROR_INVALID_CALL;
    }
    if (const auto error = Failure(); FAILED(error)) return error;
    const auto epoch = epoch_.load(std::memory_order_relaxed);
    if (retained_copy_.source_fence != base.ready_fence || retained_copy_.source_value != base.ready_value
        || retained_copy_.epoch != epoch || retained_copy_.destination != physical_->GetCurrentBackBufferIndex()) {
      if (nonblocking) {
        const auto completed = base.ready_fence->GetCompletedValue();
        if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
        if (completed < base.ready_value || !staged_.DisplayIdle()) return DXGI_ERROR_WAS_STILL_DRAWING;
      }
      StagedOutput::Transfer transfer;
      const auto copied = staged_.Begin(physical_.Get(), staged_.Current(), &transfer, output.get(), this, &base);
      if (copied != S_OK) return copied;
      retained_copy_ = {.source_fence = base.ready_fence, .source_value = base.ready_value, .epoch = epoch,
                        .display_value = transfer.fence_value, .destination = transfer.destination_index};
    }
    if (nonblocking) {
      const auto completed = staged_.Fence()->GetCompletedValue();
      if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
      if (completed < retained_copy_.display_value) return DXGI_ERROR_WAS_STILL_DRAWING;
    }
    HRESULT result;
    {
      auto submission = output->LockSubmission();
      if (!output->CanPresent(this)) return DXGI_ERROR_INVALID_CALL;
      const auto entered = (base.physical != nullptr ? OutputQpc() : 0);
      result = physical_->Present(base.interval, base.flags);
      if (result == S_OK) {
        if (base.physical != nullptr) {
          base.physical->Accepted(0, OutputQpc(), PacingOwner::UNCONFIRMED, entered, base.physical_range_known,
                                  base.interval, base.flags);
        }
        if (base.physical_acceptance != nullptr) base.physical_acceptance->store(true, std::memory_order_release);
      }
    }
    if (result != DXGI_ERROR_WAS_STILL_DRAWING) retained_copy_ = {};
    if (result == S_OK) {
      std::unique_lock work(work_mutex_);
      staged_.AdvanceRetainedBase();
      submitted_sequence_.store(++sequence_, std::memory_order_release);
    }
    return result;
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** value) override {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    if (iid != __uuidof(IUnknown) && iid != __uuidof(IDXGIObject)
        && iid != __uuidof(IDXGIDeviceSubObject) && iid != __uuidof(IDXGISwapChain)
        && iid != __uuidof(IDXGISwapChain1) && iid != __uuidof(IDXGISwapChain2)
        && iid != __uuidof(IDXGISwapChain3) && iid != __uuidof(IDXGISwapChain4)) return E_NOINTERFACE;
    *value = static_cast<IDXGISwapChain4*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (remaining == 0) delete this;
    return remaining;
  }

  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
    return physical_->SetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* data) override {
    // Intel can forward the proxy's private data to this receiver. The
    // retained physical swap chain outlives it across a writer handoff.
    if (name == PROXY_LIFETIME_DATA) {
      std::lock_guard lock(work_mutex_);
      proxy_lifetime_ = const_cast<IUnknown*>(data);
      return S_OK;
    }
    return physical_->SetPrivateDataInterface(name, data);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
    if (name == FULLSCREEN_MODE_DXGI) {
      if (size == nullptr) return E_INVALIDARG;
      const auto capacity = *size;
      *size = sizeof(FullscreenMode);
      if (data == nullptr) return S_OK;
      if (capacity < *size) return DXGI_ERROR_MORE_DATA;
      // The managed DX12 frontend queries this after a mode change and
      // after a resize while blocked. Publish one answer to both owners.
      std::unique_lock lock(present_mutex_);
      if (!fullscreen_.Windowed()) fullscreen_ = ReadFullscreenMode(physical_.Get(), true);
      std::memcpy(data, &fullscreen_, sizeof(fullscreen_));
      return S_OK;
    }
    if (name == PROXY_LIFETIME_DATA) {
      if (size == nullptr) return E_INVALIDARG;
      std::lock_guard lock(work_mutex_);
      if (proxy_lifetime_ == nullptr) return DXGI_ERROR_NOT_FOUND;
      const auto capacity = *size;
      *size = sizeof(IUnknown*);
      if (data == nullptr) return S_OK;
      if (capacity < *size) return DXGI_ERROR_MORE_DATA;
      proxy_lifetime_.CopyTo(static_cast<IUnknown**>(data));
      return S_OK;
    }
    return physical_->GetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** value) override { return factory_->QueryInterface(iid, value); }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** value) override {
    const auto result = physical_->GetDevice(iid, value);
    if (SUCCEEDED(result) && iid == __uuidof(ID3D12CommandQueue) && *value != nullptr && producer_ != display_queue_) {
      static_cast<ID3D12CommandQueue*>(*value)->Release();
      return producer_->QueryInterface(iid, value);
    }
    return result;
  }

  HRESULT STDMETHODCALLTYPE Present(UINT interval, UINT flags) override { return PresentOutput(interval, flags, nullptr, false); }

  HRESULT PresentHostBase(UINT interval, UINT flags, std::shared_ptr<standalone_xefg::PhysicalGroup> physical) noexcept {
    return PresentOutput(interval, flags, nullptr, false, std::move(physical));
  }
  HRESULT STDMETHODCALLTYPE Present1(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) override {
    return PresentOutput(interval, flags, parameters, true);
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** value) override {
    const auto result = staged_.GetBuffer(index, iid, value);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (SUCCEEDED(result) && xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputBuffer", TraceLoggingLevel(5),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
                        TraceLoggingUInt64(epoch_.load(std::memory_order_relaxed), "Epoch"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(*value), "Buffer"),
                        TraceLoggingUInt32(index, "Slot"), TraceLoggingUInt64(OutputQpc(), "Qpc"));
    }
#endif
    return result;
  }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return staged_.Current(); }
  FullscreenMode OutputMode() noexcept {
    std::shared_lock lock(present_mutex_);
    return fullscreen_;
  }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled, IDXGIOutput* target) override {
    if (!enabled && target == nullptr && timing_->physical_ != nullptr) {
      std::unique_lock present(present_mutex_);
      auto& output = *timing_->physical_;
      uint64_t pending_through = 0;
      if (timing_->streamline != nullptr) {
        std::unique_lock work(work_mutex_);
        pending_through = (std::max)(sequence_, confirmed_sequence_.value_or(0));
      }
      auto submission = (timing_->sdk_relay_writer_ == nullptr ? output.LockSubmission() : std::unique_lock<std::shared_mutex>{});
      BOOL current_fullscreen = TRUE;
      if (output.CanPresent(WriterIdentity()) && physical_->GetFullscreenState(&current_fullscreen, nullptr) == S_OK
          && !current_fullscreen) {
        // This may be the last DXGI call before plugin unload. Release the viewport without
        // changing the output epoch so a subsequent present can resume on the same buffers.
        if (auto* proxy = output.Proxy(); proxy != nullptr) {
          if (timing_->streamline != nullptr) {
            // Bound the drain while the game and the physical writer are excluded.
            if (const auto hr = staged_.WaitForPresentation(1000); FAILED(hr)) return hr;
          }
          const auto disabled = proxy->Disable();
          if (FAILED(disabled)) return disabled;
          streamline_disabled_through_ = pending_through;
        }
        const auto result = physical_->SetFullscreenState(FALSE, nullptr);
        if (result == S_OK) fullscreen_ = {.query = S_OK};
        return result;
      }
    }
    return ChangeOutput([&] {
      const auto result = physical_->SetFullscreenState(enabled, target);
      if (SUCCEEDED(result)) {
        fullscreen_ = ReadFullscreenMode(physical_.Get(), enabled != FALSE);
      }
      return result;
    });
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* enabled, IDXGIOutput** target) override {
    return physical_->GetFullscreenState(enabled, target);
  }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* desc) override {
    const auto hr = physical_->GetDesc(desc);
    if (SUCCEEDED(hr)) RestoreLatencyFlag(desc->Flags);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* desc) override {
    const auto hr = physical_->GetDesc1(desc);
    if (SUCCEEDED(hr)) RestoreLatencyFlag(desc->Flags);
    return hr;
  }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* desc) override {
    return physical_->GetFullscreenDesc(desc);
  }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND* window) override { return physical_->GetHwnd(window); }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID iid, void** value) override { return physical_->GetCoreWindow(iid, value); }
  HRESULT ResizeForSdk(IDXGISwapChain4* sdk_proxy, const void* writer, UINT count, UINT width, UINT height,
                       DXGI_FORMAT format, UINT flags) noexcept {
    if (sdk_proxy == nullptr || writer == nullptr || writer == this || timing_->physical_ == nullptr) {
      return DXGI_ERROR_INVALID_CALL;
    }
    return ChangeOutput([&] {
      // Release the inactive host lane's copy destinations before the SDK
      // resizes its physical target. ResizeBuffers commits host storage only on success.
      retained_copy_ = {};
      return staged_.ResizeBuffers(physical_.Get(), 0, width, height, format, [&] {
        return sdk_proxy->ResizeBuffers(count, width, height, format, flags);
      });
    }, writer);
  }
  HRESULT RefreshSdkStorage(const void* writer, const DXGI_SWAP_CHAIN_DESC1& actual) noexcept {
    return ChangeOutput([&] {
      ComPtr<ID3D12Resource> image;
      if (const auto result = staged_.GetBuffer(0, IID_PPV_ARGS(&image)); FAILED(result)) return result;
      const auto allocated = image->GetDesc();
      if (staged_.BufferCount() != actual.BufferCount || allocated.Width != actual.Width
          || allocated.Height != actual.Height || allocated.Format != actual.Format) {
        // The SDK can resolve the requested size differently. Match the host
        // textures to the observed physical layout without another DXGI resize.
        const auto result = staged_.ResizeBuffers(physical_.Get(), actual.BufferCount, actual.Width, actual.Height,
                                                   actual.Format, [] { return S_OK; });
        if (FAILED(result)) return result;
      }
      chain_flags_ = actual.Flags;
      return S_OK;
    }, writer);
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) override {
    flags = PhysicalFlags(flags);
    return ChangeOutput([&] {
      const auto result = staged_.ResizeBuffers(physical_.Get(), count, width, height, format, [&] {
        const auto native = physical_->ResizeBuffers(count, width, height, format, flags);
#if defined(NR_NEXUS_DEV_CONTROL)
        if (timing_->physical_ != nullptr && timing_->physical_->ManagedHandoff() && xefg_stage_timing::Enabled()) {
          TraceLoggingWrite(xefg_stage_timing::Provider(), "XeFGNativeResizeBuffers", TraceLoggingLevel(5),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
              TraceLoggingUInt32(count, "BufferCount"), TraceLoggingUInt32(width, "Width"), TraceLoggingUInt32(height, "Height"),
              TraceLoggingUInt32(static_cast<uint32_t>(format), "Format"), TraceLoggingUInt32(flags, "Flags"),
              TraceLoggingInt32(native, "Result"));
        }
#endif
        return native;
      });
      if (SUCCEEDED(result)) {
        chain_flags_ = flags;
      }
      return result;
    });
  }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags,
                                           const UINT* nodes, IUnknown* const* queues) override {
    flags = PhysicalFlags(flags);
    return ChangeOutput([&] {
      DXGI_SWAP_CHAIN_DESC1 desc{};
      if (const auto hr = physical_->GetDesc1(&desc); FAILED(hr)) return hr;
      const auto buffers = (count != 0 ? count : desc.BufferCount);
      if (buffers < 2 || buffers > DXGI_MAX_SWAP_CHAIN_BUFFERS) return DXGI_ERROR_INVALID_CALL;
      ComPtr<IUnknown> expected;
      if (FAILED(producer_.As(&expected))) return DXGI_ERROR_INVALID_CALL;
      std::array<IUnknown*, DXGI_MAX_SWAP_CHAIN_BUFFERS> display_queues{};
      for (UINT index = 0; index < buffers; ++index) {
        if (nodes != nullptr && nodes[index] > 1) return DXGI_ERROR_UNSUPPORTED;
        if (queues != nullptr) {
          ComPtr<IUnknown> actual;
          if (queues[index] == nullptr || FAILED(queues[index]->QueryInterface(IID_PPV_ARGS(&actual)))
              || actual != expected) return DXGI_ERROR_UNSUPPORTED;
          display_queues[index] = display_queue_.Get();
        }
      }
      const auto result = staged_.ResizeBuffers(physical_.Get(), count, width, height, format, [&] {
        return physical_->ResizeBuffers1(count, width, height, format, flags, nodes,
                                         queues != nullptr ? display_queues.data() : nullptr);
      });
      if (SUCCEEDED(result)) {
        chain_flags_ = flags;
      }
      return result;
    });
  }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* mode) override {
    return ChangeOutput([&] { return physical_->ResizeTarget(mode); });
  }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** output) override { return physical_->GetContainingOutput(output); }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* stats) override {
    return physical_->GetFrameStatistics(stats);
  }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* value) override { return physical_->GetLastPresentCount(value); }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return physical_->IsTemporaryMonoSupported(); }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** output) override {
    return physical_->GetRestrictToOutput(output);
  }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* color) override {
    if (timing_->physical_ == nullptr || !timing_->physical_->ManagedHandoff()) return physical_->SetBackgroundColor(color);
    return ChangeOutput([&] { return physical_->SetBackgroundColor(color); });
  }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* color) override { return physical_->GetBackgroundColor(color); }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION rotation) override {
    return ChangeOutput([&] { return physical_->SetRotation(rotation); });
  }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* rotation) override { return physical_->GetRotation(rotation); }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT width, UINT height) override {
    return ChangeOutput([&] { return physical_->SetSourceSize(width, height); });
  }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override { return physical_->GetSourceSize(width, height); }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT value) override {
    if (ForwardsApplicationLatency()) {
      if (timing_->physical_->ProxyPacesLatency()) return DXGI_ERROR_INVALID_CALL;
      return physical_->SetMaximumFrameLatency(value);
    }
    // This is the SDK's virtual ring. Its own latency limit is valid even
    // before the host hands off the physical writer.
    const auto result = staged_.SetMaximumLatency(value);
    RecordSdkRelaySetupFailure("SetMaximumFrameLatency", result, value);
    return result;
  }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* value) override {
    if (ForwardsApplicationLatency()) {
      if (timing_->physical_->ProxyPacesLatency()) return DXGI_ERROR_INVALID_CALL;
      return physical_->GetMaximumFrameLatency(value);
    }
    const auto result = staged_.GetMaximumLatency(value);
    RecordSdkRelaySetupFailure("GetMaximumFrameLatency", result);
    return result;
  }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
    if (ForwardsApplicationLatency()) {
      if (timing_->physical_->ProxyPacesLatency()) return nullptr;
      return physical_->GetFrameLatencyWaitableObject();
    }
    const auto handle = staged_.DuplicateCapacity();
    if (handle == nullptr && timing_->sdk_relay_writer_ != nullptr) {
      const auto error = GetLastError();
      RecordSdkRelaySetupFailure("GetFrameLatencyWaitableObject", error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL);
      SetLastError(error);
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGOutputCapacity", TraceLoggingLevel(5),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
                        TraceLoggingUInt64(reinterpret_cast<uintptr_t>(handle), "Handle"),
                        TraceLoggingUInt64(OutputQpc(), "Qpc"), TraceLoggingUInt32(GetCurrentThreadId(), "ThreadId"));
    }
#endif
    return handle;
  }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* transform) override {
    return ChangeOutput([&] { return physical_->SetMatrixTransform(transform); });
  }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* transform) override {
    return physical_->GetMatrixTransform(transform);
  }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* flags) override {
    return physical_->CheckColorSpaceSupport(space, flags);
  }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override {
    const auto& output = timing_->physical_;
    if (output != nullptr && !output->CanPresent(WriterIdentity())) {
      return (output->color_space.load(std::memory_order_acquire) == space ? S_OK : DXGI_ERROR_INVALID_CALL);
    }
    return ChangeOutput([&] {
      const auto result = physical_->SetColorSpace1(space);
      if (SUCCEEDED(result) && output != nullptr) {
        output->color_space.store(space, std::memory_order_release);
      }
      return result;
    });
  }
  HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* data) override {
    return ChangeOutput([&] { return physical_->SetHDRMetaData(type, size, data); });
  }

 private:
  void RecordSdkRelaySetupFailure(const char* method, HRESULT result, UINT value = 0) noexcept {
    if (FAILED(result) && timing_->sdk_relay_writer_ != nullptr && SubmittedSequence() == 0) {
      timing_->RecordSdkRelaySetupFailure({.method = method, .result = result, .value = value});
    }
  }

  const void* WriterIdentity() const noexcept {
    return (timing_->sdk_relay_writer_ != nullptr ? timing_->sdk_relay_writer_ : this);
  }

  SwapChain(IDXGISwapChain4* physical, IDXGIFactory2* factory, ID3D12CommandQueue* producer, ID3D12CommandQueue* display_queue,
            const std::shared_ptr<Timing>& timing, UINT flags) noexcept
      : timing_(timing), physical_(physical), factory_(factory), producer_(producer), display_queue_(display_queue), chain_flags_(flags) {}

  bool ForwardsApplicationLatency() const noexcept {
    return !timing_->foreground_writer_ && timing_->physical_ != nullptr && timing_->physical_->Proxy() != nullptr;
  }

  UINT PhysicalFlags(UINT flags) const noexcept {
    return (timing_->physical_ != nullptr && timing_->physical_->ProxyPacesLatency()
        ? flags & ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT
        : flags | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
  }

  void RestoreLatencyFlag(UINT& flags) const noexcept {
    if (timing_->physical_ != nullptr && timing_->physical_->Proxy() != nullptr) {
      flags = (timing_->foreground_writer_ ? flags | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT
                                           : PhysicalFlags(flags));
    }
  }

  void StopWorkerAdmissionLocked() noexcept {
    if (stopping_) return;
    stopping_ = true;
    staged_.StopAdmission();
    // A window without an established Bridge wait drains its accepted output
    // in the usual way, including when an older companion never claimed it.
    if (copy_order_ingress_ == nullptr) return;
    SetEvent(copy_order_stopped_.get());
    timing_->bridge_copy_order_->Detach(staged_.CopyOrderFence());
    copy_order_sequence_ = 0;
    staged_.SealCopyOrder(copy_order_ingress_.Get(), copy_order_display_signal_value_ != 0);
  }

  void ObserveCopyOrderBypassLocked() noexcept {
    if (!timing_->bridge_copy_order_->WasBypassed(staged_.CopyOrderFence(), copy_order_value_)) return;
    copy_order_sequence_ = 0;
    if (copy_order_display_signal_value_ == copy_order_value_) {
      // A GPU Signal of the cancelled value may still be in the display
      // queue. Retire it before publishing a larger value on this fence.
      staged_.SealCopyOrderDisplay();
      copy_order_display_signal_value_ = 0;
    }
  }

  HRESULT RetireSoftwareLocked(bool writer) noexcept {
    if (!software_ || !software_->Available()) return S_OK;
    const auto hr = software_->Seal(true, writer);
    return hr == S_OK && writer ? software_->RestoreLatency() : hr;
  }

  ~SwapChain() {
    if (!worker_.joinable() && timing_->presenter != this) return;
    timing_->BeginOutputChange();
    {
      std::unique_lock lock(work_mutex_);
      StopWorkerAdmissionLocked();
    }
    work_changed_.notify_all();
    if (worker_.joinable()) {
      worker_.join();
    }
    if (software_) timing_->BindSoftwareQueue(nullptr);
    if (timing_->physical_ != nullptr) {
      auto submission = software_ ? timing_->physical_->LockSubmission() : std::unique_lock<std::shared_mutex>{};
      if (software_ && timing_->physical_->CanPresent(this)) {
        software_->Finish();
        software_->RestoreLatency();
      }
      timing_->physical_->ChangeWriter(WriterIdentity(), nullptr);
    }
    timing_->presenter = nullptr;
    timing_->EndOutputChange();
  }

  struct Output {
    Timing::Arrival arrival;
    std::vector<RECT> dirty_rects;
    std::optional<UINT> snapshot;
    RECT scroll_rect{};
    POINT scroll_offset{};
    int64_t handoff = 0;
    uint64_t sequence = 0;
    uint64_t epoch = 0;
    DWORD caller = 0;
    UINT slot = 0;
    UINT interval = 0;
    UINT flags = 0;
    bool present1 = false;
    bool parameters = false;
    bool scroll = false;
    bool display_paced = false;
    std::shared_ptr<standalone_xefg::PhysicalGroup> host_receipt;
  };

  struct BaseOutputReceipt {
    uint64_t sequence;
    std::shared_ptr<std::atomic_bool> accepted;
    std::shared_ptr<standalone_xefg::PhysicalGroup> physical;
    bool known_range = false;
  };

  struct RelayAdmission {
    standalone_xefg::sdk_direct::RelaySource source;
    ApplicationFrameIdentityDxgi application;

    bool Follows(const RelayAdmission& previous) const noexcept {
      // Guided frames and B-only frames can belong to different temporal
      // histories. A given frontend always uses one physical ordering clock.
      if (application.buffer_generation != 0) {
        return previous.application.buffer_generation != 0
            && (application.buffer_generation > previous.application.buffer_generation
                || (application.buffer_generation == previous.application.buffer_generation
                    && application.application_attempt > previous.application.application_attempt));
      }
      // ABI v5 frontends without the optional route only carry logical IDs.
      return previous.application.buffer_generation == 0
          && (source.epoch > previous.source.epoch
              || (source.epoch == previous.source.epoch && source.sequence > previous.source.sequence));
    }
  };

  struct RelaySourceReceipt {
    standalone_xefg::sdk_direct::RelaySource source;
    BaseFrame base;
    uint64_t generation = 0;
    uint64_t batch = 0;
    uint32_t outputs = 0;
    uint32_t next_position = 0;
  };

  BaseOutputReceipt TakeBaseReceiptLocked(uint64_t sequence) noexcept {
    while (!confirmed_bases_.empty() && confirmed_bases_.front().sequence <= sequence) {
      auto receipt = std::move(confirmed_bases_.front());
      confirmed_bases_.pop_front();
      if (receipt.sequence == sequence) return receipt;
    }
    return {};
  }

  bool WaitingForPairBaseLocked(uint64_t confirmed) const noexcept {
    if (confirmed < 2 || sequence_ != confirmed - 1 || confirmation_count_ != 1
        || confirmed_bases_.size() != 1 || confirmed_bases_.front().sequence != confirmed) return false;
    const auto& pair = confirmations_[confirmation_head_];
    return pair.batch.first == sequence_ && pair.batch.outputs == 2 && pair.batch.source_id != 0
        && pair.inputs && pair.inputs->frame.enabled && pair.inputs->frame.interpolations == 1;
  }

  Timing::ConfirmedOutput TakeConfirmationLocked(uint64_t sequence) noexcept {
    if (confirmation_count_ == 0) return {};
    const auto confirmation = confirmations_[confirmation_head_];
    const auto& batch = confirmation.batch;
    if (sequence < batch.first || sequence - batch.first >= batch.outputs) return {};
    if (sequence - batch.first + 1 == batch.outputs) {
      confirmations_[confirmation_head_] = {};
      confirmation_head_ = (confirmation_head_ + 1) % confirmations_.size();
      --confirmation_count_;
    }
    return confirmation;
  }

  // A retry can see the same backbuffer after physical backpressure. Reuse
  // the already submitted copy so each poll does not restart GPU work.
  struct RetainedCopy {
    ComPtr<ID3D12Fence> source_fence;
    uint64_t source_value = 0;
    uint64_t epoch = 0;
    uint64_t display_value = 0;
    UINT destination = 0;
  };

  template <class Change>
  HRESULT ChangeOutput(const Change& change, const void* writer = nullptr) noexcept {
    timing_->BeginOutputChange();
    std::unique_lock lock(present_mutex_);
    const auto& output = timing_->physical_;
    const auto* expected_writer = (writer != nullptr ? writer : WriterIdentity());
    if (output != nullptr && !output->CanPresent(expected_writer)) {
      timing_->EndOutputChange();
      return DXGI_ERROR_INVALID_CALL;
    }
    const auto idle = [this] { return stopping_ || (pending_ == 0 && recovered_bases_.empty() && !presenting_); };
    for (;;) {
      std::unique_lock work(work_mutex_);
      if (idle()) break;
      // An already accepted XeFG job can still need its SDK Present callback.
      // Let it through, then recheck quiescence with admission excluded.
      lock.unlock();
      work_changed_.wait(work, idle);
      work.unlock();
      lock.lock();
      if (output != nullptr && !output->CanPresent(expected_writer)) {
        timing_->EndOutputChange();
        return DXGI_ERROR_INVALID_CALL;
      }
    }
    // The SDK can call a relay method while the outer host already holds the
    // physical lock. The relay's present lock and writer identity serialize it.
    auto submission = (output != nullptr && timing_->sdk_relay_writer_ == nullptr
        ? output->LockSubmission() : std::unique_lock<std::shared_mutex>{});
    if (output != nullptr && !output->CanPresent(expected_writer)) {
      timing_->EndOutputChange();
      return DXGI_ERROR_INVALID_CALL;
    }
    if (software_ && software_->Available()) {
      const auto invalidated = software_->Invalidate();
      if (invalidated != S_OK) {
        timing_->EndOutputChange();
        return invalidated;
      }
    }
    if (output != nullptr && output->Proxy() != nullptr) {
      const auto result = output->Proxy()->Disable();
      if (FAILED(result)) {
        timing_->EndOutputChange();
        return result;
      }
    }
    const auto result = change();
    if (SUCCEEDED(result)) {
      epoch_.fetch_add(1, std::memory_order_relaxed);
    }
    timing_->EndOutputChange();
    return result;
  }

  HRESULT PresentOutput(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters, bool is_present1,
                        std::shared_ptr<standalone_xefg::PhysicalGroup> host_receipt = {}) noexcept {
    if ((flags & DXGI_PRESENT_TEST) != 0) {
      return (is_present1 ? physical_->Present1(interval, flags, parameters) : physical_->Present(interval, flags));
    }
    const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
    if (parameters != nullptr && ((parameters->DirtyRectsCount != 0 && parameters->pDirtyRects == nullptr)
        || (parameters->pScrollRect == nullptr) != (parameters->pScrollOffset == nullptr))) return E_INVALIDARG;
    if (timing_->sdk_relay_writer_ != nullptr) {
      std::unique_lock present(present_mutex_, std::defer_lock);
      if (nonblocking) {
        if (!present.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
      } else {
        present.lock();
      }
      auto* const output = timing_->physical_.get();
      const auto* const writer = WriterIdentity();
      if (!output->CanPresent(writer) || stopping_) return DXGI_ERROR_INVALID_CALL;
      if (const auto error = timing_->Failure(); FAILED(error)) return error;
      using standalone_xefg::sdk_direct::CurrentRelaySubmission;
      using standalone_xefg::sdk_direct::internal::Role;
      const bool require_source = RequiresRelaySourceOwnership();
      RelaySourceReceipt* receipt = nullptr;
      const auto* submitted = (require_source ? CurrentRelaySubmission(this) : nullptr);
      std::unique_lock<std::shared_mutex> submission;
      if (require_source) {
        if (submitted == nullptr || submitted->source.present_id == 0) {
          relay_rejected_.store(true, std::memory_order_release);
          return DXGI_ERROR_WAS_STILL_DRAWING;
        }
        if (!nonblocking) {
          const auto ready = staged_.WaitForSdkRelayCopy(relay_cancelled_.get());
          if (ready != S_OK) return (ready == S_FALSE ? DXGI_ERROR_WAS_STILL_DRAWING : ready);
        }
        submission = output->LockSubmission(nonblocking);
        if (!submission.owns_lock() || !output->CanPresent(writer)
            || WaitForSingleObject(relay_cancelled_.get(), 0) == WAIT_OBJECT_0) return DXGI_ERROR_WAS_STILL_DRAWING;
        // The oldest unpaid B owns the next group. The physical lane cannot
        // let a younger group's I or B pass an unresolved older source.
        const auto oldest = relay_sources_.begin();
        if (oldest == relay_sources_.end() || oldest->base.PhysicallyAccepted() || oldest->source != submitted->source
            || oldest->next_position != submitted->position || submitted->position >= submitted->outputs
            || (submitted->role == Role::BASE) != (submitted->position + 1 == submitted->outputs)
            || (oldest->next_position != 0 && (oldest->generation != submitted->generation
                || oldest->batch != submitted->batch || oldest->outputs != submitted->outputs))) {
          relay_rejected_.store(true, std::memory_order_release);
          return DXGI_ERROR_WAS_STILL_DRAWING;
        }
        receipt = &*oldest;
      }
      // Strict relays already waited outside submission. A nonblocking
      // copy here never holds the physical writer lock across a fence wait.
      const auto copied = staged_.CopyForSdkRelay(physical_.Get(), output, writer, require_source || nonblocking);
      if (copied != S_OK) return copied == S_FALSE ? DXGI_ERROR_INVALID_CALL : copied;
#if defined(NR_NEXUS_DEV_CONTROL)
      const bool trace_relay = submitted != nullptr && xefg_stage_timing::Enabled();
      int64_t present_enter = 0;
#endif
      int64_t observed_entry = 0;
      const auto result = standalone_xefg::sdk_direct::PresentRelay(this, interval, flags, [&] {
#if defined(NR_NEXUS_DEV_CONTROL)
        if (trace_relay) present_enter = OutputQpc();
#endif
        if (receipt != nullptr && receipt->base.physical != nullptr) observed_entry = OutputQpc();
        const auto physical_result = (is_present1 ? physical_->Present1(interval, flags, parameters)
                                                  : physical_->Present(interval, flags));
        if (physical_result == S_OK && receipt != nullptr && submitted->role == Role::BASE && submitted->outputs > 1) {
          const auto* scope = standalone_xefg::sdk_direct::internal::RelayPresentScope::active;
          if (scope != nullptr && scope->receiver == this && scope->submitted_to_dxgi
              && &scope->submission == submitted && scope->owner != nullptr) {
            // The relay still owns the physical submission lock. Report before
            // PresentRelay calls After, which closes the controller's batch.
            const auto last_error = GetLastError();
            if (scope->owner->NeedsRetraceBaseWitness()) {
              UINT ordinal = 0;
              if (physical_->GetLastPresentCount(&ordinal) == S_OK && ordinal != 0) {
                const auto received_qpc = OutputQpc();
                if (received_qpc > 0) {
                  scope->owner->RecordAcceptedRelayBase(*submitted, ordinal, received_qpc);
                }
              }
            }
            SetLastError(last_error);
          }
        }
        return physical_result;
      }, require_source);
#if defined(NR_NEXUS_DEV_CONTROL)
      if (trace_relay && present_enter != 0) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGRelayPresent", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Receiver"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(output->DisplayQueue()), "Queue"),
            TraceLoggingUInt64(submitted->source.epoch, "Epoch"), TraceLoggingUInt64(submitted->source.sequence, "Sequence"),
            TraceLoggingUInt32(submitted->source.present_id, "PresentId"), TraceLoggingUInt64(submitted->generation, "Generation"),
            TraceLoggingUInt64(submitted->batch, "Batch"), TraceLoggingUInt32(submitted->position, "Position"),
            TraceLoggingUInt32(submitted->outputs, "Outputs"), TraceLoggingBool(submitted->role == Role::BASE, "Base"),
            TraceLoggingUInt64(present_enter, "PresentEnterQpc"), TraceLoggingUInt64(OutputQpc(), "PresentReturnQpc"),
            TraceLoggingUInt32(flags, "Flags"), TraceLoggingInt32(result, "Result"));
      }
#endif
      if (result == S_OK) {
        if (receipt != nullptr) {
          receipt->generation = submitted->generation;
          receipt->batch = submitted->batch;
          receipt->outputs = submitted->outputs;
          ++receipt->next_position;
          if (receipt->base.physical != nullptr
              && (submitted->outputs == 1 || submitted->outputs == receipt->base.physical->multiplier)) {
            const auto phase = (submitted->role == Role::BASE ? 0u : submitted->position + 1);
            receipt->base.physical->Accepted(phase, OutputQpc(), PacingOwner::UNCONFIRMED, observed_entry, true, interval, flags);
          }
          if (submitted->role == Role::BASE) {
            receipt->base.physical_acceptance->store(true, std::memory_order_release);
            if (receipt->base.delivery == BaseDelivery::SDK) {
              std::lock_guard images(relay_images_mutex_);
              relay_sources_.pop_front();
            }
          }
        }
        staged_.AdvanceRetainedBase();
        submitted_sequence_.fetch_add(1, std::memory_order_release);
      }
      return result;
    }
    Output item{.handoff = OutputQpc(), .caller = GetCurrentThreadId(), .interval = interval,
                .flags = flags, .present1 = is_present1, .parameters = parameters != nullptr, .host_receipt = std::move(host_receipt)};
    if (parameters != nullptr) {
      if (parameters->DirtyRectsCount != 0) {
        try {
          item.dirty_rects.assign(parameters->pDirtyRects, parameters->pDirtyRects + parameters->DirtyRectsCount);
        } catch (...) {
          return E_OUTOFMEMORY;
        }
      }
      if (parameters->pScrollRect != nullptr) {
        item.scroll = true;
        item.scroll_rect = *parameters->pScrollRect;
        item.scroll_offset = *parameters->pScrollOffset;
      }
    }

    const bool snapshot = timing_->snapshot_count_ != 0;
    const auto refused = [this, snapshot]() noexcept {
      if (snapshot) discard_unconfirmed_.store(true, std::memory_order_release);
      return DXGI_ERROR_WAS_STILL_DRAWING;
    };
    std::shared_lock lock(present_mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return refused();
    } else {
      lock.lock();
    }
    if (timing_->physical_ != nullptr && !timing_->physical_->CanPresent(this)) return DXGI_ERROR_INVALID_CALL;
    if (const auto error = timing_->Failure(); FAILED(error)) return error;
    item.display_paced = fullscreen_.DisplayPaced(interval, chain_flags_, flags);
    bool at_wrap = false;
    for (;;) {
      std::unique_lock work(work_mutex_, std::defer_lock);
      if (nonblocking) {
        if (!work.try_lock()) return refused();
      } else {
        work.lock();
      }
      if (stopping_) return DXGI_ERROR_INVALID_CALL;
      if (snapshot && timing_->streamline != nullptr && confirmed_sequence_
          && (late_sdk_base_ || WaitingForPairBaseLocked(*confirmed_sequence_))
          && timing_->IsApplicationCallback(item.caller)) {
        // In the locked 2x proxy a synchronous callback inside the next
        // Present can be its I. Never consume it as the missing previous B.
        discard_unconfirmed_ = true;
        work_changed_.notify_all();
        return DXGI_ERROR_WAS_STILL_DRAWING;
      }
      if (late_sdk_base_) {
        // The matching ingress B owns presentation. Acknowledge the actual
        // SDK write in FIFO order without scheduling a second physical B.
        const auto hr = staged_.RetireSnapshotWrite(nonblocking);
        if (hr == S_OK) {
          ++sequence_;
          late_sdk_base_.reset();
        } else {
          discard_unconfirmed_ = true;
          // No display job follows a retired B to propagate a lost device.
          if (FAILED(hr) && hr != DXGI_ERROR_WAS_STILL_DRAWING) timing_->Fail(hr);
        }
        work_changed_.notify_all();
        return hr;
      }
      uint64_t handoff_value = 0;
      UINT snapshot_index = 0;
      const auto admit = (snapshot ? staged_.AdmitSnapshot(nonblocking, &item.slot, &handoff_value, &snapshot_index)
                                   : staged_.Admit(nonblocking, &item.slot, &handoff_value));
      if (admit == S_OK) {
        item.sequence = ++sequence_;
        item.epoch = epoch_.load(std::memory_order_relaxed);
        if (snapshot) {
          item.snapshot = snapshot_index;
        } else {
          item.arrival = timing_->Assign(item.handoff, item.caller, !item.display_paced);
          at_wrap = !nonblocking && !staged_.Writable();
          if (copy_order_stopped_ != nullptr && item.arrival.scoped_source
              && item.arrival.slot.position == 0 && item.arrival.source_id != 0) {
            scoped_copy_sequence_ = item.sequence;
            scoped_copy_source_ = item.arrival.source_id;
          }
        }
        if (at_wrap) {
          capacity_pressure_ = true;
          timing_->Expedite();
        }
#if defined(NR_NEXUS_DEV_CONTROL)
        if (xefg_stage_timing::Enabled()) {
          TraceLoggingWrite(
              xefg_stage_timing::Provider(), "StandaloneXeFGOutputAdmitted", TraceLoggingLevel(5),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
              TraceLoggingUInt64(item.epoch, "Epoch"), TraceLoggingUInt64(item.sequence, "Sequence"),
              TraceLoggingUInt64(item.handoff, "HandoffQpc"), TraceLoggingUInt64(OutputQpc(), "AdmitQpc"),
              TraceLoggingUInt64(reinterpret_cast<uintptr_t>(staged_.HandoffFence()), "HandoffFence"),
              TraceLoggingUInt64(handoff_value, "HandoffFenceValue"),
              TraceLoggingUInt32(item.caller, "ThreadId"), TraceLoggingUInt32(item.slot, "Slot"),
              TraceLoggingBool(snapshot, "HasSnapshot"), TraceLoggingUInt32(snapshot_index, "SnapshotSlot"),
              TraceLoggingUInt32(static_cast<uint32_t>(pending_ + 1 + (presenting_ ? 1 : 0)), "QueueDepth"),
              TraceLoggingUInt32(item.arrival.source_id, "TimingSourceId"),
              TraceLoggingUInt64(item.arrival.slot.batch, "TimingBatch"),
              TraceLoggingUInt64(item.arrival.generation, "TimingGeneration"),
              TraceLoggingUInt32(item.arrival.slot.position, "BatchPosition"),
              TraceLoggingBool(item.arrival.scoped_source, "ScopedSource"),
              TraceLoggingBool(at_wrap, "CapacityWait"));
        }
#endif
        // Each queued item owns a receive slot. The worker holds its head separately.
        jobs_[(head_ + pending_) % jobs_.size()] = std::move(item);
        ++pending_;
        if (waiting_for_confirmed_tail_) {
          SetEvent(tail_arrived_.get());
        }
        if (!snapshot && confirmed_sequence_.has_value() && sequence_ > *confirmed_sequence_
            && sequence_ - *confirmed_sequence_ > staged_.BufferCount()) {
          // The SDK filled the ring before it could return the group count.
          // Let the worker release these slots and recover B from the host.
          discard_unconfirmed_ = true;
        }
        work.unlock();
        work_changed_.notify_all();
        break;
      }
      if (admit != DXGI_ERROR_WAS_STILL_DRAWING) return admit;
      if (snapshot) {
        // The game still owns its Present call. A full receiver may be
        // waiting on old GPU work, so return and recover B on the host lane.
        refused();
        capacity_pressure_ = true;
        timing_->Expedite();
        work_changed_.notify_all();
        return admit;
      }
      if (nonblocking && waiting_for_confirmation_ && sequence_ >= *confirmed_sequence_
          && sequence_ - *confirmed_sequence_ >= staged_.BufferCount()) {
        discard_unconfirmed_ = true;
        work_changed_.notify_all();
      }
      if (nonblocking) {
        return admit;
      }
      capacity_pressure_ = true;
      timing_->Expedite();
      work.unlock();
      const auto available = staged_.WaitWritable(true);
      if (FAILED(available)) return available;
    }
    if (at_wrap) {
      // Acceptance has happened. Await only the next writable slot to keep
      // the SDK from writing a slot that the worker is still reading.
      if (const auto failure = staged_.WaitWritable(); FAILED(failure)
          && (timing_->physical_ == nullptr || timing_->physical_->CanPresent(this))) {
        timing_->Fail(failure);
      }
    }
    const auto sdk_return = OutputQpc();
    timing_->Returned(item.arrival, sdk_return);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(
          xefg_stage_timing::Provider(), "StandaloneXeFGOutputReturned", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
          TraceLoggingUInt64(item.epoch, "Epoch"), TraceLoggingUInt64(item.sequence, "Sequence"),
          TraceLoggingUInt64(sdk_return, "ReturnQpc"), TraceLoggingUInt32(item.caller, "ThreadId"));
    }
#endif
    return S_OK;
  }

  void Run() noexcept {
    SetThreadDescription(GetCurrentThread(), L"Nexus XeFG output");
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto display_priority = display_queue_->GetDesc().Priority;
#endif
    uint64_t last_batch = 0;
    uint64_t last_generation = 0;
    ConfirmedOutputPacing confirmed_pacing;
    PacingAttribution pacing_attribution;
    uint64_t last_software_generation = 0;
    int64_t last_software_accept = 0;
    auto* output = timing_->physical_.get();
    const bool managed = output != nullptr && output->ManagedHandoff();
    const bool host_base_lane = managed && !timing_->foreground_writer_;
    auto* const streamline = timing_->streamline.get();
    for (;;) {
      Output item;
      std::array<UINT, std::tuple_size_v<decltype(standalone_xefg::streamline::ProviderBatch::images)>> generated{};
      UINT generated_count = 0;
      BaseFrame recovered;
      const BaseFrame* ingress_base = nullptr;
      Timing::ConfirmedOutput confirmation;
      const auto& confirmed_batch = confirmation.batch;
      BaseOutputReceipt base_receipt{};
      {
        std::unique_lock lock(work_mutex_);
        work_changed_.wait(lock, [this] { return pending_ != 0 || !recovered_bases_.empty() || stopping_; });
        if (!recovered_bases_.empty()) {
          recovered = std::move(recovered_bases_.front());
          recovered_bases_.pop_front();
          item.handoff = OutputQpc();
          item.interval = recovered.interval;
          item.flags = recovered.flags;
          item.display_paced = true;
        } else {
          if (pending_ == 0) return;
          item = std::move(jobs_[head_]);
          head_ = (head_ + 1) % jobs_.size();
          --pending_;
        }
        presenting_ = true;
      }
      auto result = timing_->Failure();
      if (result == S_OK && item.snapshot.has_value() && HasUnacceptedBase()) result = S_FALSE;
      unsigned confirmed_position = 0;
      if (item.snapshot.has_value() && result == S_OK) {
        std::unique_lock lock(work_mutex_);
        const auto confirmed = [&] { return !confirmed_sequence_.has_value() || item.sequence <= *confirmed_sequence_; };
        waiting_for_confirmation_ = !confirmed();
        work_changed_.wait(lock, [&] { return stopping_ || confirmed() || discard_unconfirmed_; });
        waiting_for_confirmation_ = false;
        if (!confirmed() || stopping_) {
          result = S_FALSE;
        } else {
          base_receipt = TakeBaseReceiptLocked(item.sequence);
          confirmation = TakeConfirmationLocked(item.sequence);
          if (confirmed_batch.outputs != 0) confirmed_position = static_cast<unsigned>(item.sequence - confirmed_batch.first);
          if (streamline != nullptr) {
            // Intel can return the count before posting B. Keep I1...In in
            // the snapshot ring and make just one SL submission, with B as
            // the real frame. The producer queue signals B after all I.
            if (confirmed_batch.first != item.sequence || confirmed_batch.outputs == 0
                || confirmed_batch.outputs > generated.size() + 1) {
              result = E_UNEXPECTED;
            } else if (confirmation.use_ingress_base) {
              // This item's snapshot is I. B is already available on the
              // ingress fence and both resources share the display lease.
              ++item.sequence;
              base_receipt = TakeBaseReceiptLocked(item.sequence);
              confirmation = TakeConfirmationLocked(item.sequence);
              if (!base_receipt.accepted || !confirmation.use_ingress_base) {
                result = E_UNEXPECTED;
              } else {
                confirmed_position = 1;
                ingress_base = &confirmation.inputs->retained_base;
                item.interval = ingress_base->interval;
                item.flags = ingress_base->flags;
              }
            } else if (confirmed_batch.outputs > 1) {
              const auto count = confirmed_batch.outputs - 1;
              work_changed_.wait(lock, [&] {
                return pending_ >= count || stopping_ || discard_unconfirmed_ || FAILED(timing_->Failure());
              });
              if (pending_ < count || stopping_ || discard_unconfirmed_) result = S_FALSE;
              for (UINT i = 0; result == S_OK && i < count; ++i) {
                const auto& next = jobs_[(head_ + i) % jobs_.size()];
                if (next.sequence != item.sequence + i + 1 || next.epoch != item.epoch || !next.snapshot.has_value()) {
                  result = E_UNEXPECTED;
                }
              }
              if (result == S_OK) {
                for (UINT i = 0; i < count; ++i) {
                  generated[generated_count++] = *item.snapshot;
                  item = std::move(jobs_[head_]);
                  head_ = (head_ + 1) % jobs_.size();
                  --pending_;
                }
                base_receipt = TakeBaseReceiptLocked(item.sequence);
                confirmation = TakeConfirmationLocked(item.sequence);
                confirmed_position = count;
                if (base_receipt.accepted == nullptr) result = E_UNEXPECTED;
              }
            }
          }
        }
      }
      const bool high_multiplier = streamline == nullptr && item.snapshot.has_value() && confirmed_batch.source_id != 0
                                   && confirmed_batch.outputs >= 3;
      const bool confirmed_interpolation = high_multiplier && confirmed_position + 1 < confirmed_batch.outputs;
      const bool software_mode = timing_->UsesNexusSoftwarePacing();
      const bool software_group = software_mode && high_multiplier
          && standalone_xefg::SupportsSoftwarePacedOutputCount(confirmed_batch.outputs);
      const bool software_release = software_group && software_ && software_->Available() &&
          SoftwareFlipQueue::SupportsMode(item.interval, item.flags & ~DXGI_PRESENT_DO_NOT_WAIT) &&
          timing_->BeginRelease(confirmed_batch.generation);
      bool pressure = false;
      if (item.snapshot.has_value()) {
        std::unique_lock lock(work_mutex_);
        pressure = capacity_pressure_;
      }
      bool discard = confirmed_interpolation && ((!software_mode && pressure) || !timing_->IsCurrent(confirmed_batch.generation));
      if (discard && result == S_OK) {
        result = S_FALSE;
      }
      int64_t head = 0;
      bool can_pace = false;
      ConfirmedOutputPacing::Release high_plan;
      Timing::ReleaseTime plan;
      // A confirmed Intel group queues its final snapshot signal after
      // all generated images. Streamline can take the batch now and wait
      // on that GPU dependency rather than on the output thread.
      const bool gpu_ordered_snapshot = streamline != nullptr && streamline->UsesOrderedSnapshotQueue()
          && ingress_base == nullptr && item.snapshot.has_value();
      [[maybe_unused]] int64_t snapshot_wait_begin = 0;
      const auto expired = [&](int64_t when) noexcept {
        return high_plan.discard || (can_pace && (timing_->Cancelled() || (high_plan.expires != 0 && when > high_plan.expires)));
      };
      HANDLE software_deadline = nullptr;
      if (item.snapshot.has_value()) {
        if (result == S_OK) {
          std::unique_lock lock(work_mutex_);
          pressure = capacity_pressure_;
          can_pace = !software_mode && high_multiplier && !stopping_ && !pressure && !item.display_paced
                     && timing_->BeginRelease(confirmed_batch.generation);
        }
        snapshot_wait_begin = OutputQpc();
        HANDLE deadline = nullptr;
        if (result == S_OK && software_release) {
          software_deadline = deadline = timing_->ArmDeadline(snapshot_wait_begin + software_->StallTicks());
          if (!deadline) result = E_FAIL;
        }
        if (result == S_OK && can_pace && confirmed_interpolation) {
          high_plan = confirmed_pacing.Schedule(
              confirmed_batch, confirmed_position, snapshot_wait_begin, true, false, false);
          if (high_plan.expires != 0) {
            deadline = timing_->ArmDeadline(high_plan.expires);
            if (high_plan.discard || deadline == nullptr) {
              result = S_FALSE;
              discard = true;
            }
          }
        }
        if (result == S_OK && ingress_base == nullptr && !gpu_ordered_snapshot) {
          result = staged_.WaitForSnapshot(*item.snapshot, deadline);
          discard = confirmed_interpolation && result == S_FALSE;
        }
        head = OutputQpc();
        if (result == S_OK) {
          std::unique_lock lock(work_mutex_);
          pressure = capacity_pressure_;
          can_pace = can_pace && !stopping_ && !pressure && !timing_->Cancelled();
          if (!software_mode) {
            high_plan = confirmed_pacing.Schedule(confirmed_batch, confirmed_position, head, can_pace, pressure);
          }
        }
        plan = {.target = high_plan.target, .scheduled = can_pace};
        if (result == S_OK && confirmed_interpolation
            && (expired(head) || !timing_->IsCurrent(confirmed_batch.generation))) {
          result = S_FALSE;
          discard = true;
        }
      }
      StagedOutput::Transfer transfer;
      [[maybe_unused]] const auto copy_begin = OutputQpc();
      if (result == S_OK) {
        // Use the current physical buffer while this worker owns it. The
        // copy can run during the cadence wait, and the physical Present is
        // ordered after the copy on the same DIRECT queue.
        if (item.snapshot.has_value()) {
          result = staged_.BeginSnapshot(physical_.Get(), *item.snapshot, &transfer, output, this,
                                         software_deadline, ingress_base, gpu_ordered_snapshot);
          if (software_release && transfer.allocator_wait_begin) {
            software_->ObserveWait(SoftwareFlipQueue::WaitOwner::DISPLAY_ALLOCATOR, item.sequence, item.epoch,
                                   transfer.allocator_dependency, transfer.allocator_wait_begin, transfer.allocator_wait_end);
          }
        } else {
          result = staged_.Begin(physical_.Get(), item.slot, &transfer, output, this,
                                 recovered.image != nullptr ? &recovered : nullptr, copy_order_stopped_.get());
        }
      }
      [[maybe_unused]] const auto copy_end = OutputQpc();
      if (item.sequence != 0 && copy_order_stopped_ != nullptr) {
        std::unique_lock lock(work_mutex_);
        processed_copy_sequence_ = item.sequence;
        if (copy_order_sequence_ == item.sequence) {
          copy_order_sequence_ = 0;
          auto* const order = staged_.CopyOrderFence();
          if (result == S_OK && transfer.fence_value != 0) {
            if (timing_->bridge_copy_order_->QueueDisplaySignal(display_queue_.Get(), order, copy_order_value_) == S_OK) {
              copy_order_display_signal_value_ = copy_order_value_;
            }
          } else {
            timing_->bridge_copy_order_->Bypass(order);
          }
        }
      }
      if (result == S_OK && !item.snapshot.has_value()) {
        std::unique_lock lock(work_mutex_);
        // The copy can free a virtual slot before the SDK returns its count.
        // The worker must not hand an unconfirmed B to DXGI at that point.
        const auto confirmed = [&] { return !confirmed_sequence_.has_value() || item.sequence <= *confirmed_sequence_; };
        waiting_for_confirmation_ = !confirmed();
        work_changed_.wait(lock, [&] { return stopping_ || confirmed() || discard_unconfirmed_; });
        waiting_for_confirmation_ = false;
        if (confirmed() && !HasUnacceptedBase()) {
          base_receipt = TakeBaseReceiptLocked(item.sequence);
          confirmation = TakeConfirmationLocked(item.sequence);
          if (confirmed_batch.outputs != 0) confirmed_position = static_cast<unsigned>(item.sequence - confirmed_batch.first);
          can_pace = !stopping_ && !capacity_pressure_ && !item.display_paced && timing_->BeginRelease(item.arrival);
        } else {
          result = S_FALSE;
        }
      }
      if (!item.snapshot.has_value()) {
        if (can_pace && (last_batch != item.arrival.slot.batch || last_generation != item.arrival.generation)) {
          timing_->AwaitSource(item.arrival);
          last_batch = item.arrival.slot.batch;
          last_generation = item.arrival.generation;
        }
        head = OutputQpc();
        plan = timing_->Schedule(item.arrival, head, can_pace);
      }
      const bool waiting_for_target = result == S_OK && plan.target > OutputQpc();
      const bool waited = waiting_for_target
          && timing_->WaitUntil(plan.target, confirmed_interpolation ? high_plan.expires : 0);
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto completed = (transfer.fence_value != 0 ? staged_.Fence()->GetCompletedValue() : 0);
      const auto ready = (completed != 0 && completed != UINT64_MAX && transfer.fence_value <= completed ? OutputQpc() : 0);
#endif
      auto entry = OutputQpc();
      SoftwareFlipQueue::Image image{
          .epoch = item.epoch, .generation = confirmed_batch.generation, .sequence = item.sequence,
          .copy = transfer.fence_value, .pacing_epoch = confirmation.pacing_epoch,
          .source = confirmed_batch.source_id, .outputs = confirmed_batch.outputs, .position = confirmed_position,
          .sync = item.interval, .flags = item.flags & ~DXGI_PRESENT_DO_NOT_WAIT,
          .receiver_arrival = item.handoff, .source_entry = confirmed_batch.source_entry,
          .source_period = confirmed_batch.period, .stage_ready = head, .physical = confirmation.physical};
      SoftwareFlipQueue::Decision decision;
      bool considered = false;
      bool serial_ready = false, serial_timed = false;
      int64_t first_attempt = 0;
      bool issued = false;
      bool backpressured = false;
      bool rejected_host_base = false;
      standalone_xefg::streamline::Submission delivered;
      HRESULT retirement = S_OK;
      int64_t observed_entry = 0, observed_return = 0;
      UINT observed_flags = 0;
      if (result == S_OK && software_release) result = software_->RecoverFailedGate();
      if (result == S_OK) {
        const DXGI_PRESENT_PARAMETERS damage{
            .DirtyRectsCount = static_cast<UINT>(item.dirty_rects.size()),
            .pDirtyRects = item.dirty_rects.empty() ? nullptr : item.dirty_rects.data(),
            .pScrollRect = item.scroll ? &item.scroll_rect : nullptr,
            .pScrollOffset = item.scroll ? &item.scroll_offset : nullptr};
        const UINT physical_flags = item.flags & ~DXGI_PRESENT_DO_NOT_WAIT;
        // Retry actual DXGI backpressure here, outside the ownership lock.
        // Closing an old lane must be able to cancel its unaccepted Present.
        const UINT flags = software_mode ? item.flags : physical_flags | (managed && !streamline ? DXGI_PRESENT_DO_NOT_WAIT : 0u);
        bool retried_status = false;
        for (;;) {
          bool retry_status = false;
          bool wait_serial = false;
          {
            auto submission = (output != nullptr ? output->LockSubmission() : std::unique_lock<std::shared_mutex>{});
            if ((output != nullptr && !output->CanPresent(this))
                || (copy_order_stopped_ != nullptr
                    && WaitForSingleObject(copy_order_stopped_.get(), 0) == WAIT_OBJECT_0)) {
              result = S_FALSE;
              break;
            }
            // Invalidation takes the exclusive timing lock. Keep the epoch
            // stable through the nonblocking physical submission of this I.
            auto generation = (confirmed_interpolation ? timing_->LockCurrentGeneration(confirmed_batch.generation)
                                                       : std::shared_lock<std::shared_mutex>{});
            entry = OutputQpc();
            if (confirmed_interpolation && (!generation.owns_lock() || expired(entry))) {
              result = S_FALSE;
              discard = true;
              break;
            }
            if (software_release && !considered) {
              decision = software_->BeforePresent(image);
              considered = true;
            }
            wait_serial = considered && !decision.gate && !serial_ready;
            if (!wait_serial) {
              if (considered) {
                entry = OutputQpc();
                if (!first_attempt) first_attempt = entry;
              }
              issued = true;
              const bool observe = recovered.physical != nullptr || base_receipt.physical != nullptr
                  || confirmation.physical != nullptr || item.host_receipt != nullptr;
              if (observe) {
                observed_entry = OutputQpc();
                observed_flags = flags;
              }
              if (streamline != nullptr && item.snapshot.has_value()) {
                std::array<ID3D12Resource*, generated.size()> images{};
                for (UINT i = 0; i < generated_count; ++i) images[i] = staged_.PendingSnapshot(generated[i]);
                if (ingress_base) images[0] = staged_.PendingSnapshot(*item.snapshot);
                // A batch waiting for B when the viewport closed must still deliver B
                // without reactivating the feature during shutdown.
                const bool disabled = confirmed_batch.first <= streamline_disabled_through_;
                const UINT count = disabled ? 0u : (ingress_base ? 1u : generated_count);
                result = streamline->Present(physical_.Get(), item.interval, flags,
                    disabled ? nullptr : confirmation.inputs.get(), std::span(images.data(), count), &delivered);
                // A successful flip is irreversible even if the following
                // retirement signal fails. Never replay B on that failure.
                retirement = staged_.SealPresentation(&transfer, delivered.host.input_fence.Get(),
                    delivered.host.input_value, confirmation.inputs);
              } else if (streamline != nullptr && FAILED(streamline->Disable())) {
                result = E_FAIL;
              } else {
                result = (item.present1 ? physical_->Present1(item.interval, flags, item.parameters ? &damage : nullptr)
                                        : physical_->Present(item.interval, flags));
              }
              if (observe && result == S_OK) {
                // Provider completion and input retirement happen outside
                // the proxy Present. Keep that work out of cadence feedback.
                if (streamline != nullptr && item.snapshot.has_value()) {
                  observed_entry = delivered.host.present_begin_qpc;
                  observed_return = delivered.host.present_end_qpc;
                } else {
                  observed_return = OutputQpc();
                }
              }
              if (result == S_OK && item.sequence != 0) {
                submitted_sequence_.store(item.sequence, std::memory_order_release);
                if (base_receipt.accepted != nullptr) base_receipt.accepted->store(true, std::memory_order_release);
              }
              if (result == S_OK && recovered.physical_acceptance != nullptr) {
                recovered.physical_acceptance->store(true, std::memory_order_release);
              }
              if (host_base_lane && result != S_OK && SUCCEEDED(result)) {
                // A status without an accepted flip can be retried on the same
                // buffer. An unexpected repeated status ends this writer before
                // it can deliver a younger B or hand back an incomplete range.
                retry_status = !retried_status && physical_->GetCurrentBackBufferIndex() == transfer.destination_index;
                rejected_host_base = !retry_status;
              }
            }
          }
          if (wait_serial) {
            const auto limit = timing_->ArmDeadline(OutputQpc() + software_->StallTicks());
            result = limit ? staged_.WaitForSoftwareCopy(image.copy, limit) : E_FAIL;
            if (result != S_OK) break;
            const auto interval = decision.interval > 0 ? decision.interval : image.source_period / image.outputs;
            const auto previous = last_software_generation == image.generation ? last_software_accept : 0;
            const auto anchor = (std::max)(previous, software_->LastOpening(image));
            const auto now = OutputQpc();
            if (anchor && interval > 0 && interval <= software_->StallTicks() / 2 && anchor + interval > now) {
              serial_timed = timing_->WaitUntil(anchor + interval);
            }
            serial_ready = true;
            continue;
          }
          if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
            backpressured = true;
            if (!managed || streamline != nullptr) break;
            if (considered) {
              software_->ExpediteRetry(decision.gate);
              if (OutputQpc() - first_attempt >= software_->StallTicks()) {
                result = S_FALSE;
                discard = confirmed_interpolation;
                break;
              }
              const auto dependency = software_->RetryPressure();
              const auto wait_begin = OutputQpc();
              Sleep(1);
              software_->ObserveWait(SoftwareFlipQueue::WaitOwner::DISPLAY_RETRY, item.sequence, item.epoch,
                                     dependency, wait_begin, OutputQpc());
            } else {
              Sleep(1);
            }
          } else if (retry_status) {
            retried_status = true;
            Sleep(1);
          } else {
            break;
          }
        }
      }
      [[maybe_unused]] const auto returned = OutputQpc();
      if (software_group && software_ && result == S_OK) {
        if (considered) {
          last_software_accept = returned;
          last_software_generation = image.generation;
        }
        software_->PresentAccepted(image, decision, entry, returned, backpressured || serial_ready, serial_timed);
      } else if (software_group && confirmed_interpolation && result == S_OK) {
        timing_->RecordPacingOwner(confirmation.pacing_epoch, PacingOwner::UNCONFIRMED);
      }
      if (software_ && !software_group && base_receipt.accepted && result == S_OK) {
        software_->BaseOnly();
        last_software_accept = 0;
      }
      auto owner = PacingOwner::UNCONFIRMED;
      if (streamline != nullptr) {
        if (delivered.interpolated) owner = PacingOwner::STREAMLINE;
        timing_->RecordPacingOwner(confirmation.pacing_epoch, owner, delivered.interpolated ? delivered.host.presented : 0);
      } else if (!software_mode) {
        if (const auto actual = pacing_attribution.Observe(confirmed_batch, item.sequence, confirmation.nexus_legacy_pair,
                plan.scheduled && waited && entry >= plan.target, result); actual.has_value()) {
          owner = *actual;
          timing_->RecordPacingOwner(confirmation.pacing_epoch, owner);
        }
      }
      if (result == S_OK) {
        if (serial_timed || (plan.scheduled && waited && entry >= plan.target)) {
          const auto* physical = (item.host_receipt != nullptr ? &item.host_receipt
              : recovered.physical != nullptr ? &recovered.physical
              : base_receipt.physical != nullptr ? &base_receipt.physical : &confirmation.physical);
          if (*physical != nullptr) (*physical)->RecordSoftwareWait();
        }
        if (item.host_receipt != nullptr) {
          item.host_receipt->Accepted(0, observed_return, PacingOwner::UNCONFIRMED, observed_entry, true, item.interval,
                                      observed_flags);
        } else if (recovered.physical != nullptr) {
          recovered.physical->Accepted(0, observed_return, PacingOwner::UNCONFIRMED, observed_entry,
                                       recovered.physical_range_known, item.interval, observed_flags);
        } else if (base_receipt.physical != nullptr) {
          base_receipt.physical->Accepted(0, observed_return, owner, observed_entry, base_receipt.known_range,
                                          item.interval, observed_flags, delivered.interpolated ? delivered.host.presented : 0u);
        } else if (confirmation.physical != nullptr && confirmed_batch.outputs == confirmation.physical->multiplier) {
          confirmation.physical->Accepted(confirmed_position + 1, observed_return, owner, observed_entry, false,
                                          item.interval, observed_flags);
        }
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (software_mode && xefg_stage_timing::Enabled()) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "NxUnlockerSoftwareOutput",
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "Chain"),
            TraceLoggingUInt64(image.epoch, "Epoch"), TraceLoggingUInt64(image.sequence, "Sequence"),
            TraceLoggingUInt32(image.source, "Source"), TraceLoggingUInt32(image.outputs, "Outputs"),
            TraceLoggingUInt32(image.position, "Position"), TraceLoggingUInt64(decision.gate, "Gate"),
            TraceLoggingBool(issued, "Issued"), TraceLoggingHResult(result, "Result"));
      }
#endif
      if (base_receipt.accepted != nullptr && result != S_OK) {
        // A later I or B must not overtake this source. RetireTo can recover
        // the unaccepted B from its ingress image on the original chain.
        missed_base_.store(true, std::memory_order_release);
      }
      const auto failure = (FAILED(retirement) ? retirement : rejected_host_base ? E_UNEXPECTED : result);
      if (FAILED(failure)) {
        staged_.Fail(failure);
        timing_->Fail(failure);
      }
      if (item.snapshot.has_value()) {
        for (UINT i = 0; i < generated_count; ++i) staged_.ReleaseSnapshot(generated[i], transfer.fence_value);
        staged_.ReleaseSnapshot(*item.snapshot, transfer.fence_value);
        confirmed_pacing.Sent(confirmed_batch, confirmed_position, entry, result == S_OK);
      } else {
        timing_->Sent(item.arrival, entry, result == S_OK, backpressured);
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      if (xefg_stage_timing::Enabled()) {
        TraceLoggingWrite(
            xefg_stage_timing::Provider(), "StandaloneXeFGOutputPresent", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Output"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(physical_.Get()), "SwapChain"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(display_queue_.Get()), "Queue"),
            TraceLoggingUInt64(item.epoch, "Epoch"), TraceLoggingUInt64(item.sequence, "Attempt"),
            TraceLoggingUInt64(item.sequence, "Sequence"), TraceLoggingUInt64(item.handoff, "HandoffQpc"),
            TraceLoggingUInt64(recovered.source_sequence, "RecoveredSourceSequence"),
            TraceLoggingUInt64(head, "HeadQpc"), TraceLoggingInt64(plan.target, "PlannedQpc"),
            TraceLoggingUInt64(confirmed_batch.first, "ConfirmedBatchFirst"),
            TraceLoggingUInt32(confirmed_batch.source_id, "ConfirmedSourceId"),
            TraceLoggingUInt32(confirmed_batch.outputs, "ConfirmedOutputs"),
            TraceLoggingUInt32(confirmed_position, "ConfirmedPosition"),
            TraceLoggingBool(ingress_base != nullptr, "IngressBase"),
            TraceLoggingInt64(confirmed_batch.source_entry, "SourceEntryQpc"),
            TraceLoggingInt64(confirmed_batch.period, "SourcePeriodQpc"),
            TraceLoggingInt64(snapshot_wait_begin, "SnapshotWaitBeginQpc"),
            TraceLoggingBool(gpu_ordered_snapshot, "SnapshotGpuOrdered"),
            TraceLoggingBool(pressure, "ReceivePressure"),
            TraceLoggingInt64(high_plan.expires, "ExpiryQpc"),
            TraceLoggingBool(discard, "DiscardedInterpolation"),
            TraceLoggingUInt64(item.arrival.slot.batch, "TimingBatch"),
            TraceLoggingUInt64(item.arrival.generation, "TimingGeneration"),
            TraceLoggingUInt32(item.arrival.slot.position, "BatchPosition"),
            TraceLoggingUInt64(plan.batch_base, "BatchBaseQpc"),
            TraceLoggingUInt64(issued ? entry : 0, "PresentEnterQpc"), TraceLoggingUInt64(returned, "PresentReturnQpc"),
            TraceLoggingUInt32(GetCurrentThreadId(), "ThreadId"),
            TraceLoggingUInt32(item.caller, "ProducerThreadId"),
            TraceLoggingInt32(display_priority, "QueuePriority"),
            TraceLoggingUInt32(item.arrival.application_thread, "ApplicationThreadId"),
            TraceLoggingBool(item.arrival.application_in_present, "ApplicationInPresent"),
            TraceLoggingBool(item.display_paced, "DisplayPaced"), TraceLoggingBool(waited, "Waited"),
            TraceLoggingString(discard ? "expired-interpolation" : !issued && result == S_FALSE ? "retired"
                               : item.display_paced ? "display-paced" : waited ? "timer"
                               : waiting_for_target ? "cancelled" : plan.scheduled ? "deadline-due" : "immediate", "Reason"),
            TraceLoggingBool(issued, "Issued"), TraceLoggingBool(result == S_OK, "Accepted"),
            TraceLoggingHResult(result, "Result"), TraceLoggingUInt64(plan.source_ready, "SourceReadyObservedQpc"),
            TraceLoggingUInt64(ready, "CopyReadyObservedQpc"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(staged_.Fence()), "CopyFence"),
            TraceLoggingUInt64(transfer.fence_value, "CopyFenceValue"),
            TraceLoggingUInt64(copy_begin, "CopySubmitBeginQpc"), TraceLoggingUInt64(copy_end, "CopySubmitEndQpc"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(transfer.source), "StageBuffer"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(transfer.destination), "DestinationBuffer"),
            TraceLoggingUInt32(transfer.destination_index, "DestinationSlot"),
            TraceLoggingUInt32(item.slot, "Slot"), TraceLoggingUInt32(item.interval, "Interval"),
            TraceLoggingUInt32(item.flags, "Flags"), TraceLoggingBool(item.present1, "Present1"));
      }
#endif
      {
        std::unique_lock lock(work_mutex_);
        presenting_ = false;
        const bool writable = (timing_->snapshot_count_ != 0 ? staged_.SnapshotWritable() : staged_.Writable());
        if (writable) {
          capacity_pressure_ = false;
        }
      }
      work_changed_.notify_all();
    }
  }

  ComPtr<IUnknown> proxy_lifetime_;
  // The session in Timing owns the module implementing the proxy below.
  const std::shared_ptr<Timing> timing_;
  const ComPtr<IDXGISwapChain4> physical_;
  const ComPtr<IDXGIFactory2> factory_;
  const ComPtr<ID3D12CommandQueue> producer_;
  const ComPtr<ID3D12CommandQueue> display_queue_;
  // StagedOutput drains the fence callbacks which can wake this admission lock.
  std::mutex work_mutex_;
  std::condition_variable work_changed_;
  StagedOutput staged_;
  std::unique_ptr<SoftwareFlipQueue> software_;
  ComPtr<ID3D12CommandQueue> copy_order_ingress_;
  std::unique_ptr<void, decltype(&CloseHandle)> copy_order_stopped_{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> tail_arrived_{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> tail_deadline_{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> relay_cancelled_{nullptr, &CloseHandle};
  std::shared_mutex present_mutex_;
  RetainedCopy retained_copy_;  // Protected by the exclusive present lock.
  std::array<Output, std::max<UINT>(DXGI_MAX_SWAP_CHAIN_BUFFERS, StagedOutput::SNAPSHOT_CAPACITY)> jobs_;
  std::array<Timing::ConfirmedOutput, DXGI_MAX_SWAP_CHAIN_BUFFERS> confirmations_{};
  std::deque<BaseOutputReceipt> confirmed_bases_;
  std::deque<BaseFrame> recovered_bases_;
  // Submission protects source order, receipts and writer changes. Ingress only
  // checks borrowed images, so ledger membership and image moves take a separate
  // lock inside submission, away from the physical Present call.
  std::mutex relay_images_mutex_;
  std::deque<RelaySourceReceipt> relay_sources_;
  std::optional<RelayAdmission> last_relay_admission_;
  std::thread worker_;
  size_t head_ = 0;
  size_t pending_ = 0;
  size_t confirmation_head_ = 0;
  size_t confirmation_count_ = 0;
  uint64_t sequence_ = 0;
  uint64_t streamline_disabled_through_ = 0;  // Physical submission lock.
  uint64_t scoped_copy_sequence_ = 0;
  uint32_t scoped_copy_source_ = 0;
  uint64_t processed_copy_sequence_ = 0;
  uint64_t copy_order_sequence_ = 0;
  uint64_t copy_order_value_ = 0;
  uint64_t copy_order_display_signal_value_ = 0;
  std::optional<uint64_t> confirmed_sequence_;
  std::optional<uint64_t> late_sdk_base_;
  std::atomic_uint64_t submitted_sequence_ = 0;
  std::atomic_bool missed_base_ = false;
  std::atomic_bool relay_rejected_ = false;
  std::atomic<ULONG> references_{1};
  std::atomic_uint64_t epoch_{1};
  UINT chain_flags_ = 0;
  FullscreenMode fullscreen_{.query = S_OK};  // Wrap accepts only a windowed receiver.
  bool presenting_ = false;
  bool capacity_pressure_ = false;
  bool waiting_for_confirmation_ = false;
  bool waiting_for_confirmed_tail_ = false;
  std::atomic_bool discard_unconfirmed_ = false;
  bool stopping_ = false;
};
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
