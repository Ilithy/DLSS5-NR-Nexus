/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <d3d12.h>
#include <detours.h>
#include <dxgi1_6.h>
#include <intrin.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <thread>
#include <utility>

#include "../temporal_xefg_pacing_api.hpp"
#include "standalone_xefg_compatibility.hpp"
#include "standalone_xefg_direct_gate_pacing.hpp"
#include "standalone_xefg_direct_meter.hpp"
#include "standalone_xefg_direct_wait.hpp"
#include "standalone_xefg_physical_group.hpp"
#include "standalone_xefg_retrace_feedback.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct {

using Microsoft::WRL::ComPtr;

inline int64_t Qpc() noexcept {
  LARGE_INTEGER now{};
  return QueryPerformanceCounter(&now) ? now.QuadPart : 0;
}

struct RelaySource {
  uint64_t epoch = 0;
  uint64_t sequence = 0;
  uint32_t present_id = 0;

  bool operator==(const RelaySource&) const = default;
};

namespace internal {

inline int64_t Frequency() noexcept {
  static const auto frequency = [] {
    LARGE_INTEGER value{};
    return QueryPerformanceFrequency(&value) ? value.QuadPart : 0;
  }();
  return frequency;
}

inline int64_t ToNs(int64_t qpc) noexcept {
  const auto frequency = Frequency();
  if (qpc <= 0 || frequency <= 0) return 0;
  // Split quotient and remainder to preserve precision on long-running systems.
  return qpc / frequency * 1'000'000'000 + qpc % frequency * 1'000'000'000 / frequency;
}

inline int64_t AsQpc(int64_t nanoseconds) noexcept {
  const auto frequency = Frequency();
  if (nanoseconds <= 0 || frequency <= 0) return 0;
  return nanoseconds / 1'000'000'000 * frequency + nanoseconds % 1'000'000'000 * frequency / 1'000'000'000;
}

template <typename T>
inline bool Read(uintptr_t address, T* result) noexcept {
  SIZE_T bytes = 0;
  return address != 0 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                                           result, sizeof(*result), &bytes) && bytes == sizeof(*result);
}

inline bool SameComObject(IUnknown* left, IUnknown* right) noexcept {
  ComPtr<IUnknown> left_id;
  ComPtr<IUnknown> right_id;
  return left != nullptr && right != nullptr && SUCCEEDED(left->QueryInterface(IID_PPV_ARGS(&left_id)))
      && SUCCEEDED(right->QueryInterface(IID_PPV_ARGS(&right_id))) && left_id != nullptr && left_id.Get() == right_id.Get();
}

// XeFG 1.3.1.78 x64, compatibility::XEFG_IMAGE. Relative call sites identify
// native frame roles. Each site is checked independently of generation edits.
inline constexpr uint32_t NATIVE_PRESENT = 0x21f730;
inline constexpr uint32_t SDK_PACE = 0x21ee30;
inline constexpr uint32_t FIRST_RETURN = 0x220db2;
inline constexpr uint32_t EXTRA_RETURN = 0x2202ed;
inline constexpr uint32_t BASE_RETURN = 0x220467;
inline constexpr uint32_t BASE_ONLY_RETURN = 0x220a57;
inline constexpr uint32_t QUEUED_PACE_RETURN = 0x220416;
inline constexpr uint32_t CONTEXT_TABLE = 0x157c3a0;
inline constexpr uint32_t CHAIN_TABLE = 0x157a980;
inline constexpr uint32_t CHAIN_GETTER = 0xf410;

enum class Role { UNKNOWN, FIRST, EXTRA, BASE };

struct Call {
  void* presenter;
  UINT sync;
  UINT flags;
  uint64_t frame;
  const DXGI_PRESENT_PARAMETERS* parameters;
  ID3D12Resource* const* resource;
  bool generated;
  uintptr_t return_address;
  uintptr_t return_slot;
};

struct Submission {
  uint64_t generation = 0;
  uint64_t batch = 0;
  Role role = Role::UNKNOWN;
  RelaySource source;
  uint32_t position = 0;
  uint32_t outputs = 0;
};

#if defined(NR_NEXUS_DEV_CONTROL)
struct DriverBatchTrace {
  uintptr_t receiver = 0;
  uintptr_t swap_chain = 0;
  uintptr_t queue = 0;
  uintptr_t context = 0;
  uint64_t generation = 0;
  uint64_t batch = 0;
  RelaySource source;
  uint64_t native_frame = 0;
  int64_t first_qpc = 0;
  uint32_t outputs = 0;
};

struct SdkPaceTrace {
  DriverBatchTrace batch;
  int64_t decision_qpc = 0;
  uint64_t gate = 0;
  bool first_submitted = false;
  bool reset_pending = false;
};
#endif

class Gate {
 public:
  bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue) {
    device_ = device;
    queue_ = queue;
    if (Frequency() <= 0 || FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&ready_)))
        || FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate_)))
        || FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&pass_)))) return false;
    // A failed CPU Signal must be recoverable from a queue independent of the
    // display queue blocked by the gate.
    const D3D12_COMMAND_QUEUE_DESC description{
        .Type = D3D12_COMMAND_LIST_TYPE_DIRECT, .NodeMask = queue_->GetDesc().NodeMask};
    if (FAILED(device_->CreateCommandQueue(&description, IID_PPV_ARGS(&rescue_queue_)))
        || rescue_queue_ == nullptr || SameComObject(rescue_queue_.Get(), queue_.Get())
        || FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&rescue_tail_)))) {
      failed_ = true;
      return true;
    }
    precise_wait_.Initialize();
    worker_ = std::thread([this] { Run(); });
    return true;
  }

  ~Gate() {
    if (!worker_.joinable()) return;
    {
      std::unique_lock lock(mutex_);
      stopping_ = true;
      CancelPending();
    }
    // The controller remains published until Retire has covered all GPU references.
    worker_.join();
  }

  bool TryOpenForHandoff(bool nonblocking = false) noexcept {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return false;
    } else {
      lock.lock();
    }
    // Only a recorded CPU or rescue signal makes the display queue safe for
    // a new writer. Cancelling the schedule still leaves this writer usable.
    CancelPending();
    return opened_ == issued_;
  }

  bool Retire(bool wait_for_gpu = true) noexcept {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 40ms;
    std::unique_lock lock(mutex_, std::defer_lock);
    if (wait_for_gpu) {
      lock.lock();
    } else if (!lock.try_lock()) {
      return false;
    }
    retiring_ = true;
    if (wait_for_gpu) {
      frame_witness_.Stop();
    }
    CancelPending();
    while (worker_.joinable()) {
      if (FAILED(device_->GetDeviceRemovedReason())) return true;
      if (opened_ == issued_) {
        if (issued_ != 0 && !pass_queued_) {
          pass_queued_ = queue_->Signal(pass_.Get(), issued_) == S_OK;
        }
        const bool passed = issued_ == 0 || (pass_queued_ && pass_->GetCompletedValue() >= issued_);
        const auto ready_tail = (std::max)(ready_without_wait_, registered_ready_);
        const bool ready_retired = ready_tail == 0 || ready_->GetCompletedValue() >= ready_tail;
        if (rescue_submitted_ != 0 && !rescue_tail_queued_) {
          rescue_tail_queued_ = rescue_queue_->Signal(rescue_tail_.Get(), rescue_submitted_) == S_OK;
        }
        const bool rescue_retired = rescue_submitted_ == 0
            || (rescue_tail_queued_ && rescue_tail_->GetCompletedValue() >= rescue_submitted_);
        if (passed && ready_retired && rescue_retired) return true;
      }
      if (!wait_for_gpu || std::chrono::steady_clock::now() >= deadline) return false;
      wake_.wait_for(lock, 1ms);
    }
    return true;
  }

  bool CanAdmit() const noexcept {
    std::shared_lock lock(mutex_);
    return worker_.joinable() && !stopping_ && !retiring_ && !failed_
        && count_ < pending_.size() && pass_->GetCompletedValue() != UINT64_MAX;
  }

  bool HasOutstandingPass(uint64_t value) const noexcept {
    std::shared_lock lock(mutex_);
    const auto completed = pass_->GetCompletedValue();
    return opened_ < value || completed == UINT64_MAX || completed < value;
  }

  uint64_t Arm(uint64_t generation, int64_t handoff, int64_t batch_ticks, UINT buffers,
               uint32_t outputs, const SourceHandoff& source, bool allow_retrace = false) noexcept {
    std::unique_lock lock(mutex_);
    if (stopping_ || retiring_ || failed_ || count_ == pending_.size()
        || pass_->GetCompletedValue() == UINT64_MAX) return 0;
    const auto value = issued_ + 1;
    if (queue_->Signal(ready_.Get(), value) != S_OK) {
      failed_ = true;
      return 0;
    }
    const auto wait_result = queue_->Wait(gate_.Get(), value);
    const auto armed = Qpc();
    if (wait_result != S_OK) {
      ready_without_wait_ = value;
      failed_ = true;
      return 0;
    }
    // A successful Wait always acquires a worker-owned FIFO slot, even when
    // its trailing retirement Signal fails and this batch returns to SDK pacing.
    issued_ = value;
    pass_queued_ = queue_->Signal(pass_.Get(), value) == S_OK;
    failed_ = !pass_queued_;
    pending_[(head_ + count_) % pending_.size()] = {.generation = generation, .value = value,
        .handoff = handoff, .armed = armed, .batch_ticks = batch_ticks, .buffers = buffers,
        .outputs = outputs, .source = source, .allow_retrace = allow_retrace};
    ++count_;
    wake_.notify_all();
    return pass_queued_ ? value : 0;
  }

  int64_t Interval() const noexcept {
    std::shared_lock lock(mutex_);
    return pacing_.Interval();
  }

  void StartWitness(uint64_t generation, IDXGISwapChain4* chain, HWND window) noexcept {
    std::unique_lock lock(mutex_);
    if (!stopping_ && !retiring_ && !failed_) {
      try {
        frame_witness_.Start(generation, chain, window, precise_wait_.WakeEvent());
      } catch (const std::bad_alloc&) {
        // The original first-gate deadline remains in effect.
      }
    }
  }

  void StopWitness() noexcept {
    std::unique_lock lock(mutex_);
    frame_witness_.Stop();
  }

  bool HasWitness() const noexcept {
    std::shared_lock lock(mutex_);
    return frame_witness_.Active();
  }

  void RecordBase(const retrace::Base& base) noexcept {
    std::unique_lock lock(mutex_);
    frame_witness_.Accept(base);
  }

  void Flush() noexcept {
    std::unique_lock lock(mutex_);
    pacing_.Reset();
    frame_witness_.Stop();
    CancelPending();
  }

 private:
  struct Item {
    uint64_t generation;
    uint64_t value;
    int64_t handoff;
    int64_t armed;
    int64_t batch_ticks;
    UINT buffers;
    uint32_t outputs;
    SourceHandoff source;
    bool allow_retrace;
    bool cancelled = false;
  };

  void CancelPending() noexcept {
    precise_wait_.Interrupt();
    for (size_t i = 0; i < count_; ++i) {
      pending_[(head_ + i) % pending_.size()].cancelled = true;
    }
    wake_.notify_all();
  }

  void Run() noexcept {
    using namespace std::chrono_literals;
    std::unique_lock lock(mutex_);
    for (;;) {
      wake_.wait(lock, [this] { return count_ != 0 || stopping_; });
      if (count_ == 0) break;
      const auto item = pending_[head_];
      const auto value = item.value;
      auto plan = pacing_.Begin(item.generation, value, item.buffers, item.outputs, ToNs(item.handoff),
                                 ToNs(item.armed), ToNs(item.batch_ticks), item.source);
      bool use_precise_wait = precise_wait_.Available();
      const auto wait_until = [&](int64_t deadline_ns, bool watch_ready, bool precise) {
        if (!use_precise_wait) return false;
        // Only one event registration can remain outstanding across cancellation.
        if (watch_ready && registered_ready_ < value && ready_->GetCompletedValue() >= registered_ready_) {
          if (ready_->SetEventOnCompletion(value, precise_wait_.ReadyEvent()) != S_OK) {
            use_precise_wait = false;
            return true;
          }
          registered_ready_ = value;
        }
        lock.unlock();
        use_precise_wait = precise_wait_.Until(deadline_ns, watch_ready, precise, [] { return ToNs(Qpc()); });
        lock.lock();
        return true;
      };
      while (!stopping_ && !retiring_ && !failed_ && !pending_[head_].cancelled) {
        const auto completed = ready_->GetCompletedValue();
        if (completed == UINT64_MAX) break;
        const auto now_qpc = Qpc();
        const auto now = ToNs(now_qpc);
        if (plan.PollBeforeOpen(now, completed >= value)) break;
        // The DX11 relay queues the back-buffer copy and ready Signal ahead
        // of the gate on the display queue. Once the prior B has scanned,
        // signal before the copy retires to avoid stopping that queue again.
        if (item.allow_retrace && frame_witness_.MayOpen({item.source.epoch, item.source.sequence, item.source.sdk_present_id, item.generation},
                                   now_qpc, AsQpc(plan.signal_ns))) {
          break;
        }
        const bool watch_ready = plan.ready_before_ns == 0;
        if (wait_until(plan.signal_ns, watch_ready, true)) continue;
        const auto remaining = plan.signal_ns - now;
        wake_.wait_for(lock, std::chrono::nanoseconds(watch_ready ? (std::min)(remaining, int64_t{200'000}) : remaining));
      }

      const bool normal_release = gate_->Signal(value) == S_OK;
      bool opened = normal_release;
      const auto opened_ns = (normal_release ? ToNs(Qpc()) : 0);
      if (!opened) {
        failed_ = true;
        while (SUCCEEDED(device_->GetDeviceRemovedReason())) {
          if (rescue_submitted_ == value) {
            const auto completed = gate_->GetCompletedValue();
            if (completed != UINT64_MAX && completed >= value) {
              opened = true;
              break;
            }
          } else if (rescue_queue_->Signal(gate_.Get(), value) == S_OK) {
            rescue_submitted_ = value;
            rescue_tail_queued_ = rescue_queue_->Signal(rescue_tail_.Get(), value) == S_OK;
          }
          wake_.wait_for(lock, 1ms);
          // Once the rescue queue owns the signal, avoid racing it with a CPU signal.
          if (rescue_submitted_ != value && gate_->Signal(value) == S_OK) {
            opened = true;
            break;
          }
        }
      }
      if (opened) {
        opened_ = value;
      }
      const bool cancelled_at_open = pending_[head_].cancelled;
      head_ = (head_ + 1) % pending_.size();
      --count_;
      wake_.notify_all();

      // Keep the feedback in gate order. A gate may open before the GPU reaches
      // its ready Signal, including when earlier work on this same queue is busy.
      auto feedback = ReadyFeedback::RELEASE_FAILED;
      auto observed_ready_ns = plan.ready_before_ns;
      if (normal_release) {
        const auto observation_deadline = std::chrono::steady_clock::now()
            + std::chrono::nanoseconds(FirstGatePlan::POST_READY_LIMIT_NS);
        for (;;) {
          const bool cancelled = cancelled_at_open || stopping_ || retiring_ || failed_ || !pacing_.Current(plan);
          const auto completed = (cancelled ? uint64_t{0} : ready_->GetCompletedValue());
          const auto now = ToNs(Qpc());
          const auto steady_now = std::chrono::steady_clock::now();
          feedback = plan.PollAfterOpen(now, opened_ns, completed >= value, cancelled,
                                        completed == UINT64_MAX, steady_now >= observation_deadline);
          if (feedback == ReadyFeedback::AFTER_OPEN) {
            observed_ready_ns = now;
          }
          if (feedback != ReadyFeedback::WAITING) break;
          const auto time_left = std::chrono::duration_cast<std::chrono::nanoseconds>(
              observation_deadline - steady_now).count();
          if (wait_until(now + time_left, true, false)) continue;
          wake_.wait_until(lock, (std::min)(observation_deadline, steady_now + 200us));
        }
      }
      pacing_.FinishFeedback(plan, feedback, observed_ready_ns, opened_ns);
    }
  }

  mutable std::shared_mutex mutex_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12CommandQueue> rescue_queue_;
  ComPtr<ID3D12Fence> ready_;
  ComPtr<ID3D12Fence> gate_;
  ComPtr<ID3D12Fence> pass_;
  ComPtr<ID3D12Fence> rescue_tail_;
  std::condition_variable_any wake_;
  std::thread worker_;
  GateWait precise_wait_;
  retrace::GateFrameWitness frame_witness_;
  FirstGateClock pacing_;
  std::array<Item, 64> pending_{};
  size_t head_ = 0;
  size_t count_ = 0;
  uint64_t issued_ = 0;
  uint64_t opened_ = 0;
  uint64_t ready_without_wait_ = 0;
  uint64_t registered_ready_ = 0;
  uint64_t rescue_submitted_ = 0;
  bool pass_queued_ = false;
  bool rescue_tail_queued_ = false;
  bool stopping_ = false;
  bool retiring_ = false;
  bool failed_ = false;
};

}  // namespace internal

class Controller {
 public:
  explicit Controller(uintptr_t image) noexcept : image_(image) {}

  bool Bind(void* handle, HWND window, IDXGISwapChain4* factory_chain, ID3D12CommandQueue* factory_queue,
            IDXGISwapChain4* relay_receiver = nullptr, ID3D12CommandQueue* display_queue = nullptr,
            bool managed_dx11 = false) {
    using internal::Read;
    if (handle == nullptr || window == nullptr || factory_chain == nullptr || factory_queue == nullptr
        || (relay_receiver == nullptr) != (display_queue == nullptr) || context_.handle != 0) return false;
    context_.handle = reinterpret_cast<uintptr_t>(handle);
    uintptr_t table = 0;
    uintptr_t getter = 0;
    if (!Read(context_.handle + 8, &context_.implementation) || !Read(context_.implementation, &table)
        || table != image_ + internal::CONTEXT_TABLE || !Read(table + 0x80, &getter) || getter != image_ + internal::CHAIN_GETTER
        || !Read(context_.implementation + 8, &context_.chain) || !Read(context_.chain, &table)
        || table != image_ + internal::CHAIN_TABLE || !Read(context_.chain + 0x120, &context_.presenter)
        || !Read(context_.chain + 0x30, &context_.native) || !Read(context_.chain + 0x28, &context_.queue)
        || !Read(context_.presenter, &context_.device) || !Live(context_.presenter)) return false;

    auto* const sdk_chain = (relay_receiver == nullptr ? factory_chain : relay_receiver);
    if (!internal::SameComObject(reinterpret_cast<ID3D12CommandQueue*>(context_.queue), factory_queue)
        || !internal::SameComObject(reinterpret_cast<IDXGISwapChain1*>(context_.native), sdk_chain)
        || factory_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || FAILED(factory_queue->GetDevice(IID_PPV_ARGS(&device_)))
        || !internal::SameComObject(reinterpret_cast<ID3D12Device*>(context_.device), device_.Get())) return false;
    if (relay_receiver != nullptr) {
      ComPtr<ID3D12Device> display_device;
      if (internal::SameComObject(relay_receiver, factory_chain) || internal::SameComObject(display_queue, factory_queue)
          || display_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
          || FAILED(display_queue->GetDevice(IID_PPV_ARGS(&display_device)))
          || !internal::SameComObject(display_device.Get(), device_.Get())) return false;
    }
    HWND actual = nullptr;
    if (FAILED(factory_chain->GetHwnd(&actual)) || actual != window) return false;
    chain_ = factory_chain;
    window_ = window;
    managed_dx11_ = managed_dx11 && relay_receiver != nullptr;
    queue_ = (display_queue == nullptr ? factory_queue : display_queue);
    relay_receiver_ = relay_receiver;
    luid_ = device_->GetAdapterLuid();
    if (!gate_.Initialize(device_.Get(), queue_.Get())) return false;
    bound_ = true;
    return true;
  }

  bool CanPublish(HMODULE image) const noexcept {
    std::shared_lock lock(mutex_);
    return bound_ && !retired_ && image_ == reinterpret_cast<uintptr_t>(image);
  }

  bool Owns(void* presenter) const noexcept {
    return reinterpret_cast<uintptr_t>(presenter) == context_.presenter;
  }

  const IDXGISwapChain4* RelayReceiver() const noexcept { return relay_receiver_; }

  PacingOwner ReadRelayOwner() const noexcept {
    std::shared_lock lock(mutex_);
    return relay_owner_;
  }

  // The window applies settings between application sources on this output.
  bool SetPacingMode(PacingMode mode, uint32_t interpolations) noexcept {
    std::unique_lock lock(mutex_);
    if (!pacing_selection_.Select(mode, interpolations)) return false;
    ResetLocked();
    retrace_preferred_ = managed_dx11_ && mode == PacingMode::NVIDIA_DRIVER && interpolations > 1;
    return true;
  }

  std::optional<PacingAttempt> StrictPacingBlock() const noexcept {
    std::shared_lock lock(mutex_);
    return pacing_selection_.StrictBlock();
  }

  void SetEligible(bool eligible) noexcept {
    std::unique_lock lock(mutex_);
    if (eligible && !retired_) {
      eligible_ = true;
    } else if (eligible_ || batch_ || (driver_.NeedsReset() && reset_state_ != ResetState::WAITING_FOR_INDEPENDENT_FLIP)) {
      ResetLocked();
    }
  }

  void BeginApplicationSource(uint64_t epoch, uint64_t sequence, uint32_t sdk_present_id,
                              bool base_only = false, std::shared_ptr<PhysicalGroup> physical = {}) noexcept {
    std::unique_lock lock(mutex_);
    if (retired_) return;
    application_source_ = {.epoch = epoch, .sequence = sequence, .sdk_present_id = sdk_present_id,
                           .thread = GetCurrentThreadId(), .base_only = base_only, .physical = std::move(physical)};
  }

  // An empty receipt leaves the output's most recent confirmed batch intact.
  // A receipt survives a later proxy error if the actual first I was submitted.
  std::optional<BatchPacingOwner> EndApplicationSource(HRESULT result, PacingAttempt* attempt = nullptr) noexcept {
    std::unique_lock lock(mutex_);
    if (attempt != nullptr) {
      *attempt = PacingAttempt::NOT_ATTEMPTED;
    }
    if (application_source_.thread != GetCurrentThreadId()) return std::nullopt;
    if (result != S_OK || !application_source_.claimed) {
      source_handoffs_.Invalidate();
    }
    const auto source = std::exchange(application_source_, {});
    if (attempt != nullptr) {
      *attempt = source.attempt;
    }
    return source.owner;
  }

  void Reset() noexcept {
    std::unique_lock lock(mutex_);
    ResetLocked();
  }

  bool Quiesce() noexcept { return Quiesce(true); }

  bool TryQuiesce(bool* sealed = nullptr) noexcept { return Quiesce(false, sealed); }

  // The relay holds the physical submission lock across preparation and
  // transfer, so another callback cannot install a gate between the two.
  template <typename Transfer>
  bool TryTransferRelayHandoff(Transfer&& transfer, bool nonblocking) noexcept {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return false;
    } else {
      lock.lock();
    }
    if (bound_) {
      if (FAILED(device_->GetDeviceRemovedReason()) || !gate_.TryOpenForHandoff(nonblocking)) return false;
      ResetDriver();
      if (driver_.NeedsReset()) return false;
    }
    if (!transfer()) return false;
    if (bound_ && !retired_) {
      StopAdmissionLocked(!nonblocking);
    }
    return true;
  }

 private:
  void StopAdmissionLocked(bool flush_gate = true) noexcept {
    retired_ = true;
    eligible_ = false;
    application_source_ = {};
    relay_owner_ = PacingOwner::UNCONFIRMED;
    ClearClock(flush_gate);
    batch_.reset();
  }

  bool Quiesce(bool wait_for_gpu, bool* sealed = nullptr) noexcept {
    {
      std::unique_lock lock(mutex_, std::defer_lock);
      if (wait_for_gpu) {
        lock.lock();
      } else if (!lock.try_lock()) {
        return false;
      }
      if (!bound_) return true;
      if (!retired_) {
        StopAdmissionLocked(wait_for_gpu);
      }
      if (sealed != nullptr) *sealed = true;
    }
    const bool gate_retired = gate_.Retire(wait_for_gpu);
    std::unique_lock lock(mutex_, std::defer_lock);
    if (wait_for_gpu) {
      lock.lock();
    } else if (!lock.try_lock()) {
      return false;
    }
    if (FAILED(device_->GetDeviceRemovedReason())) return true;
    ResetDriver();
    return gate_retired && !driver_.NeedsReset();
  }

 public:
  internal::Submission Before(const internal::Call& call, int64_t arrival) {
    using namespace internal;
    std::unique_lock lock(mutex_);
    if ((call.flags & DXGI_PRESENT_TEST) != 0 || retired_) return {};
    const auto site = call.return_address - image_;
    const auto reject_unverified_first = [&] {
      if (call.generated && site == FIRST_RETURN) {
        pacing_selection_.RecordAttempt(PacingAttempt::DRIVER_UNAVAILABLE);
        if (application_source_.thread == GetCurrentThreadId() && !application_source_.claimed) {
          application_source_.attempt = pacing_selection_.StrictBlock().value_or(PacingAttempt::NOT_ATTEMPTED);
        }
      }
      RejectLocked();
    };
    if (!Live(reinterpret_cast<uintptr_t>(call.presenter))) {
      reject_unverified_first();
      return {};
    }
    const bool is_base = !call.generated && site == BASE_RETURN;
    if (site == FIRST_RETURN && call.generated) {
      uintptr_t resources = 0;
      const auto generated = FirstCount(call, &resources);
      if (generated == 0 || batch_) {
        reject_unverified_first();
        return {};
      }
      batch_ = Batch{.id = ++batch_serial_, .frame = call.frame, .resources = resources,
                     .count = generated + 1, .sync = call.sync, .flags = call.flags, .first_qpc = arrival};
      SourceHandoff source{};
      // Scope the receipt and cadence samples to this thread's actual SDK
      // Present. The backend supplies the ID only after a successful SDK bind.
      const bool claimed = application_source_.thread == GetCurrentThreadId() && !application_source_.claimed;
      if (claimed) {
        application_source_.claimed = true;
        if (!application_source_.base_only) {
          batch_->source = {.epoch = application_source_.epoch, .sequence = application_source_.sequence,
                            .present_id = application_source_.sdk_present_id};
          if (application_source_.physical != nullptr && application_source_.physical->multiplier == batch_->count) {
            batch_->physical = application_source_.physical;
          }
        }
      }
      const auto admission = pacing_selection_.Admission(generated);
      const auto strict_block = pacing_selection_.StrictBlock();
      const bool try_driver = admission == PacingAdmission::TRY_DRIVER
          || (admission == PacingAdmission::REQUIRE_DRIVER && !strict_block);
      if (claimed && eligible_ && try_driver) {
        source = source_handoffs_.Observe({
            .generation = generation_, .epoch = application_source_.epoch, .sequence = application_source_.sequence,
            .sdk_present_id = application_source_.sdk_present_id, .sdk_native_frame = call.frame,
            .outputs = batch_->count, .handoff_ns = ToNs(arrival)});
      } else {
        source_handoffs_.Invalidate();
      }
      if (try_driver) {
        if (relay_receiver_ != nullptr) {
          batch_->relay_meter = source;
        } else {
          MeterFirst(source, claimed, call.sync, call.flags);
        }
      } else if (claimed && admission == PacingAdmission::REQUIRE_DRIVER && strict_block) {
        application_source_.attempt = *strict_block;
      }
      batch_->pacing.reset_pending = reset_state_ != ResetState::COMPLETE;
      return {.generation = generation_, .batch = batch_->id, .role = Role::FIRST,
              .source = batch_->source, .position = 0, .outputs = batch_->count};
    }

    if (batch_ && call.frame == batch_->frame && call.sync == batch_->sync && call.flags == batch_->flags
        && batch_->next < batch_->count) {
      const auto position = batch_->next;
      const bool is_extra = site == EXTRA_RETURN && call.generated && position + 1 < batch_->count
          && reinterpret_cast<uintptr_t>(call.resource) == batch_->resources + position * sizeof(uintptr_t);
      if (is_extra || (is_base && position + 1 == batch_->count)) {
        ++batch_->next;
        if (batch_->pacing.gate == 0 && reset_state_ == ResetState::FAILED) {
          ResetDriver();
        }
        return {.generation = generation_, .batch = batch_->id, .role = (is_extra ? Role::EXTRA : Role::BASE),
                .source = batch_->source, .position = position, .outputs = batch_->count};
      }
    }
    // A standalone B is identifiable only in a bound, synchronous B-only
    // request. A queued generated batch keeps its own source through its tail.
    const bool is_base_only = !call.generated && (site == BASE_ONLY_RETURN || is_base);
    if (is_base_only && !batch_ && (relay_receiver_ != nullptr || application_source_.physical != nullptr)
        && application_source_.base_only
        && !application_source_.claimed && application_source_.thread == GetCurrentThreadId()) {
      if (relay_receiver_ != nullptr) application_source_.claimed = true;
      return {.generation = generation_, .role = Role::BASE,
              .source = {.epoch = application_source_.epoch, .sequence = application_source_.sequence,
                         .present_id = application_source_.sdk_present_id},
              .outputs = 1};
    }
    if (is_base || batch_ || driver_.NeedsReset()) {
      RejectLocked();
    }
    return {};
  }

  bool NeedsRetraceBaseWitness() const noexcept {
    std::shared_lock lock(mutex_);
    return retrace_preferred_ && !retired_ && gate_.HasWitness();
  }

  void RecordAcceptedRelayBase(const internal::Submission& submitted, UINT ordinal, int64_t received_qpc) noexcept {
    std::unique_lock lock(mutex_);
    if (!retrace_preferred_ || retired_ || !batch_ || submitted.role != internal::Role::BASE
        || submitted.generation != generation_ || submitted.batch != batch_->id || batch_->source != submitted.source) return;
    gate_.RecordBase({{submitted.source.epoch, submitted.source.sequence, submitted.source.present_id, generation_},
                      ordinal, received_qpc});
  }

  void BeforeRelayPresent(const internal::Submission& submitted, UINT sync, UINT flags) noexcept {
    if (submitted.role != internal::Role::FIRST) return;
    std::unique_lock lock(mutex_);
    if (!batch_ || submitted.generation != generation_ || submitted.batch != batch_->id) return;
    if (const auto source = std::exchange(batch_->relay_meter, std::nullopt); source.has_value()) {
      const bool claimed = application_source_.claimed && application_source_.thread == GetCurrentThreadId();
      MeterFirst(*source, claimed, sync, flags);
    } else if (reset_state_ != ResetState::COMPLETE) {
      // Retry a refused mode-change reset before the first SDK-paced flip.
      ResetDriver();
    }
    batch_->pacing.reset_pending = reset_state_ != ResetState::COMPLETE;
  }

  void After(const internal::Submission& submitted, int64_t returned, HRESULT result,
             int64_t entered, UINT sync, UINT flags) noexcept {
    using internal::Role;
    if (submitted.role == Role::UNKNOWN) return;
    std::unique_lock lock(mutex_);
    if (submitted.generation != generation_) return;
    if (!batch_) {
      if (result == S_OK && submitted.role == Role::BASE && submitted.outputs == 1
          && application_source_.physical != nullptr && application_source_.base_only
          && submitted.source == RelaySource{.epoch = application_source_.epoch,
              .sequence = application_source_.sequence, .present_id = application_source_.sdk_present_id}) {
        application_source_.physical->Accepted(0, returned, PacingOwner::UNCONFIRMED, entered, true, sync, flags);
      }
      return;
    }
    if (submitted.batch != batch_->id) return;
    if (submitted.role == Role::FIRST) {
      const auto owner = batch_->pacing.OnFirstPresent(result == S_OK);
      batch_->accepted_owner = owner.value_or(PacingOwner::UNCONFIRMED);
      if (owner && relay_receiver_ != nullptr) {
        relay_owner_ = *owner;
      }
      if (owner && application_source_.claimed && application_source_.thread == GetCurrentThreadId()) {
        application_source_.owner = owner;
        if (*owner == PacingOwner::NVIDIA_DRIVER) {
          application_source_.attempt = PacingAttempt::DRIVER_CONFIRMED;
        }
      }
    }
    if (result == S_OK && batch_->physical != nullptr && submitted.source == batch_->source) {
      const auto phase = (submitted.role == Role::BASE ? 0u : submitted.position + 1);
      batch_->physical->Accepted(phase, returned, batch_->accepted_owner, entered, true, sync, flags);
    }
    if (result != S_OK) {
      RejectLocked();
    } else if (submitted.role == Role::BASE) {
      if (batch_->pacing.reset_pending && reset_state_ != ResetState::WAITING_FOR_INDEPENDENT_FLIP) {
        ClearClock();
      } else {
        last_first_ = batch_->first_qpc;
        last_return_ = returned;
        last_count_ = batch_->count;
        last_frame_ = batch_->frame;
        // A late native return alone does not prove backpressure from our gate.
        last_gate_pending_ = batch_->pacing.gate != 0 && gate_.HasOutstandingPass(batch_->pacing.gate);
      }
      batch_.reset();
    }
  }

  bool SkipPace(const void* bundle, uintptr_t return_address
#if defined(NR_NEXUS_DEV_CONTROL)
                , internal::SdkPaceTrace* trace
#endif
                ) noexcept {
    const auto address = reinterpret_cast<uintptr_t>(bundle);
    if (address == 0 || return_address != image_ + internal::QUEUED_PACE_RETURN) return false;
    uintptr_t resources = 0;
    uint64_t count = 0;
    uint64_t frame = 0;
    if (!internal::Read(address + 0x30, &frame) || !internal::Read(address, &resources)
        || !internal::Read(address + 8, &count)) return false;
    std::shared_lock lock(mutex_);
    const bool skipped = !retired_ && eligible_ && batch_ && batch_->pacing.CanSkipSdkPace()
        && frame == batch_->frame && resources == batch_->resources && count == batch_->count - 1;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (batch_ && frame == batch_->frame && resources == batch_->resources && count == batch_->count - 1
        && xefg_stage_timing::Enabled()) {
      *trace = {.batch = ReadDriverBatchTrace(), .decision_qpc = Qpc(), .gate = batch_->pacing.gate,
                .first_submitted = batch_->pacing.first_submitted, .reset_pending = batch_->pacing.reset_pending};
    }
#endif
    return skipped;
  }

 private:
  struct Context {
    uintptr_t handle = 0;
    uintptr_t implementation = 0;
    uintptr_t chain = 0;
    uintptr_t presenter = 0;
    uintptr_t native = 0;
    uintptr_t queue = 0;
    uintptr_t device = 0;
  };

  struct Batch {
    uint64_t id;
    uint64_t frame;
    uintptr_t resources;
    uint32_t count;
    UINT sync;
    UINT flags;
    int64_t first_qpc;
    uint32_t next = 1;
    BatchPacing pacing{};
    std::optional<SourceHandoff> relay_meter;
    RelaySource source;
    std::shared_ptr<PhysicalGroup> physical;
    PacingOwner accepted_owner = PacingOwner::UNCONFIRMED;
  };

  struct ApplicationSource {
    uint64_t epoch = 0;
    uint64_t sequence = 0;
    uint32_t sdk_present_id = 0;
    DWORD thread = 0;
    bool base_only = false;
    bool claimed = false;
    std::optional<BatchPacingOwner> owner;
    PacingAttempt attempt = PacingAttempt::NOT_ATTEMPTED;
    std::shared_ptr<PhysicalGroup> physical;
  };

  struct Metering {
    uint64_t gate = 0;
    PacingAttempt attempt = PacingAttempt::DRIVER_UNAVAILABLE;
  };

#if defined(NR_NEXUS_DEV_CONTROL)
  // Both sites already hold mutex_ and have identified the live batch.
  internal::DriverBatchTrace ReadDriverBatchTrace() const noexcept {
    return {.receiver = reinterpret_cast<uintptr_t>(relay_receiver_), .swap_chain = reinterpret_cast<uintptr_t>(chain_.Get()),
            .queue = reinterpret_cast<uintptr_t>(queue_.Get()), .context = context_.handle,
            .generation = generation_, .batch = batch_->id, .source = batch_->source, .native_frame = batch_->frame,
            .first_qpc = batch_->first_qpc, .outputs = batch_->count};
  }
#endif

  bool Live(uintptr_t presenter) const noexcept {
    using internal::Read;
    uint32_t magic = 0;
    uintptr_t implementation = 0;
    uintptr_t chain = 0;
    uintptr_t current_presenter = 0;
    uintptr_t native = 0;
    uintptr_t chain_native = 0;
    uintptr_t queue = 0;
    uintptr_t chain_queue = 0;
    uint8_t intel = 0;
    uint8_t hardware = 0;
    uint8_t software = 0;
    return presenter != 0 && presenter == context_.presenter
        && Read(context_.handle, &magic) && magic == 0x47466558
        && Read(context_.handle + 8, &implementation) && implementation == context_.implementation
        && Read(implementation + 8, &chain) && chain == context_.chain
        && Read(chain + 0x120, &current_presenter) && current_presenter == presenter
        && Read(chain + 0x30, &chain_native) && chain_native == context_.native
        && Read(presenter + 0x18, &native) && native == chain_native
        && Read(chain + 0x28, &chain_queue) && chain_queue == context_.queue
        && Read(presenter + 0x10, &queue) && queue == chain_queue
        && Read(presenter + 0x64, &intel) && intel == 0
        && Read(presenter + 0x340, &hardware) && hardware == 0
        && Read(presenter + 0x341, &software) && software == 1;
  }

  static uint32_t FirstCount(const internal::Call& call, uintptr_t* resources) noexcept {
    using internal::Read;
    ULONG_PTR low = 0;
    ULONG_PTR high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    const auto slot = call.return_slot;
    if ((slot & 7) != 0 || slot < low || slot >= high || high - slot < 0xf4) return 0;
    uintptr_t saved_return = 0;
    uintptr_t pair = 0;
    uintptr_t parameters = 0;
    uintptr_t first_resource = 0;
    uint64_t frame = 0;
    uint64_t count = 0;
    uint32_t presented = 0;
    uint32_t sync = 0;
    uint32_t flags = 0;
    // The locked caller's local bundle and copied arguments must agree with
    // the intercepted ABI before its first-output count can steer the driver.
    if (!Read(slot, &saved_return) || saved_return != call.return_address
        || !Read(slot + 0xe8, &pair) || pair == 0 || !Read(slot + 0xf0, &presented) || presented != 1
        || !Read(slot + 0xd8, &frame) || frame != call.frame
        || !Read(slot + 0xe0, &parameters) || parameters != reinterpret_cast<uintptr_t>(call.parameters)
        || !Read(slot + 0xc8, &sync) || sync != call.sync || !Read(slot + 0xd0, &flags) || flags != call.flags
        || !Read(pair, resources) || *resources != reinterpret_cast<uintptr_t>(call.resource)
        || !Read(pair + 8, &count) || count == 0 || count > compatibility::MAX_INTERPOLATIONS
        || !Read(*resources, &first_resource) || first_resource == 0) return 0;
    return static_cast<uint32_t>(count);
  }

  void MeterFirst(const SourceHandoff& source, bool claimed, UINT sync, UINT flags) noexcept {
    Metering metering;
    try {
      metering = TryMeter(batch_->first_qpc, source, sync, flags);
    } catch (...) {
      ReturnToSdk();
    }
    batch_->pacing.gate = metering.gate;
    pacing_selection_.RecordAttempt(metering.attempt);
    if (claimed) {
      application_source_.attempt = metering.attempt;
    }
  }

  Metering TryMeter(int64_t arrival, const SourceHandoff& source, UINT sync, UINT flags) {
    using internal::Frequency;
    DXGI_SWAP_CHAIN_DESC1 description{};
    const bool can_meter = batch_->count > 2 && DriverMeter::SupportsPresent(sync, flags)
        && SUCCEEDED(chain_->GetDesc1(&description)) && description.BufferCount >= 2;
    const auto frequency = Frequency();
    const auto sample = arrival - last_first_;
    if (!can_meter || frequency <= 0) {
      ClearClock();
      ResetDriver();
      return {};
    }
    if (!eligible_ || last_first_ == 0 || last_count_ != batch_->count || batch_->frame <= last_frame_
        || sample < frequency / 250 || sample > frequency / 4) {
      ClearClock();
      ResetDriver();
      return {.attempt = PacingAttempt::WARMUP};
    }
    if (!last_gate_pending_ || arrival - last_return_ >= frequency / 500) {
      period_ = (period_ == 0 ? sample : period_ + (sample - period_) / 4);
    }
    if (period_ <= 0 || !gate_.CanAdmit()) {
      ReturnToSdk();
      return {};
    }
    if (reset_state_ == ResetState::FAILED) {
      ResetDriver();
      if (reset_state_ == ResetState::FAILED) return {.attempt = PacingAttempt::DRIVER_REJECTED};
    }
    // With no independent flip, a zero-frame request can be refused too. The
    // next probe may replace it on the same queue and display. Configure still
    // requires cleanup of the former target before metering a different one.
    auto batch_ticks = period_;
#if defined(NR_NEXUS_DEV_CONTROL)
    bool period_from_gate = false;
#endif
    const auto interval_ns = gate_.Interval();
    if (interval_ns > 0) {
      const auto from_gate = interval_ns * batch_->count * frequency / 1'000'000'000;
      if (from_gate >= frequency / 250 && from_gate <= frequency / 4) {
        batch_ticks = from_gate;
#if defined(NR_NEXUS_DEV_CONTROL)
        period_from_gate = true;
#endif
      }
    }
    const auto period_ms = static_cast<float>(1000.0 * batch_ticks / frequency);
    const auto configured = driver_.Configure(queue_.Get(), chain_.Get(), luid_, batch_->count, period_ms);
#if defined(NR_NEXUS_DEV_CONTROL)
    // Keep the enabled trace write out of the NVAPI-to-Gate::Arm interval.
    const auto trace_meter = [&](uint64_t gate) noexcept {
      if (!configured.called || !xefg_stage_timing::Enabled()) return;
      const auto trace = ReadDriverBatchTrace();
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGDriverBatchMeter", TraceLoggingLevel(5),
                        TraceLoggingUInt64(trace.receiver, "Receiver"), TraceLoggingUInt64(trace.swap_chain, "SwapChain"),
                        TraceLoggingUInt64(trace.queue, "Queue"), TraceLoggingUInt64(trace.context, "Context"),
                        TraceLoggingUInt64(trace.generation, "Generation"), TraceLoggingUInt64(trace.batch, "Batch"),
                        TraceLoggingUInt64(trace.source.epoch, "Epoch"), TraceLoggingUInt64(trace.source.sequence, "Sequence"),
                        TraceLoggingUInt32(trace.source.present_id, "PresentId"), TraceLoggingUInt64(trace.native_frame, "NativeFrame"),
                        TraceLoggingInt64(trace.first_qpc, "FirstQpc"), TraceLoggingUInt32(trace.outputs, "Outputs"),
                        TraceLoggingUInt32(configured.target.source, "DisplaySource"), TraceLoggingInt32(configured.status, "Status"),
                        TraceLoggingUInt32(configured.feedback, "Feedback"), TraceLoggingUInt64(gate, "Gate"),
                        TraceLoggingFloat32(period_ms, "TimePerBatchMs"),
                        TraceLoggingString(period_from_gate ? "GateInterval" : "CallbackCadence", "PeriodOrigin"),
                        TraceLoggingInt64(period_, "CallbackPeriodQpc"), TraceLoggingInt64(sample, "CallbackSampleQpc"),
                        TraceLoggingInt64(interval_ns, "GateIntervalNs"), TraceLoggingInt64(frequency, "QpcFrequency"));
    };
#endif
    if (!configured.accepted) {
#if defined(NR_NEXUS_DEV_CONTROL)
      trace_meter(0);
#endif
      ReturnToSdk();
      return {.attempt = (configured.called || reset_state_ != ResetState::COMPLETE
          ? PacingAttempt::DRIVER_REJECTED : PacingAttempt::DRIVER_UNAVAILABLE)};
    }
    reset_state_ = ResetState::COMPLETE;
    const auto allow_retrace = retrace::Eligible(retrace_preferred_, sync, flags);
    if (allow_retrace) {
      gate_.StartWitness(generation_, chain_.Get(), window_);
    } else {
      gate_.StopWitness();
    }
    const auto value = gate_.Arm(generation_, arrival, batch_ticks, description.BufferCount, batch_->count,
                                 source, allow_retrace);
#if defined(NR_NEXUS_DEV_CONTROL)
    trace_meter(value);
#endif
    if (value == 0) {
      ReturnToSdk();
      return {};
    }
    return {.gate = value, .attempt = PacingAttempt::DRIVER_NOT_CONFIRMED};
  }

  void ClearClock(bool flush_gate = true) noexcept {
    source_handoffs_.Invalidate();
    last_first_ = 0;
    last_return_ = 0;
    last_count_ = 0;
    last_frame_ = 0;
    period_ = 0;
    last_gate_pending_ = false;
    // Runtime retirement already cancels the gate. The worker can release its
    // observer instead of taking its swapchain lock in DO_NOT_WAIT Present.
    if (flush_gate) {
      gate_.Flush();
    }
  }

  void ReturnToSdk() noexcept {
    // Each admitted Wait retains its FIFO owner while cancelling the timing
    // and feedback from this run of driver pacing.
    gate_.Flush();
    ResetDriver();
  }

  void ResetDriver() noexcept {
    reset_state_ = driver_.Reset(queue_.Get());
  }

  void RejectLocked() noexcept {
    ClearClock();
    ResetDriver();
    batch_.reset();
  }

  void ResetLocked() noexcept {
    RejectLocked();
    application_source_ = {};
    relay_owner_ = PacingOwner::UNCONFIRMED;
    eligible_ = false;
    ++generation_;
  }

  mutable std::shared_mutex mutex_;
  const uintptr_t image_;
  Context context_;
  const IDXGISwapChain4* relay_receiver_ = nullptr;  // Borrowed from the Window through controller retirement.
  ComPtr<IDXGISwapChain4> chain_;
  HWND window_ = nullptr;
  bool managed_dx11_ = false;
  bool retrace_preferred_ = false;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  LUID luid_{};
  DriverMeter driver_;
  internal::Gate gate_;
  std::optional<Batch> batch_;
  ApplicationSource application_source_{};
  SourceHandoffs source_handoffs_;
  uint64_t generation_ = 1;
  uint64_t batch_serial_ = 0;
  uint64_t last_frame_ = 0;
  int64_t last_first_ = 0;
  int64_t last_return_ = 0;
  int64_t period_ = 0;
  uint32_t last_count_ = 0;
  PacingSelection pacing_selection_;
  PacingOwner relay_owner_ = PacingOwner::UNCONFIRMED;
  bool bound_ = false;  // Immutable once published.
  bool eligible_ = false;
  bool retired_ = false;
  using ResetState = DriverMeter::ResetState;
  ResetState reset_state_ = ResetState::COMPLETE;
  bool last_gate_pending_ = false;
};

namespace internal {

using NativePresent = HRESULT (*)(void*, UINT, UINT, uint64_t, const DXGI_PRESENT_PARAMETERS*,
                                  ID3D12Resource* const*, bool);
using NativePace = bool (*)(void*, const void*, uint8_t, const void*, uint32_t);

inline std::shared_mutex attach_mutex;
inline HMODULE attached_image = nullptr;
inline NativePresent original_present = nullptr;
inline NativePace original_pace = nullptr;
// A failed drain must keep the published owner alive even at process exit.
inline auto& current_controller = *new std::atomic<std::shared_ptr<Controller>>{};

struct RelayPresentScope {
  RelayPresentScope(Controller* owner, const IDXGISwapChain4* receiver, Submission submission) noexcept
      : owner(owner), receiver(receiver), submission(submission), previous(std::exchange(active, this)) {}

  ~RelayPresentScope() { active = previous; }

  static inline thread_local RelayPresentScope* active = nullptr;
  Controller* const owner;
  const IDXGISwapChain4* const receiver;
  const Submission submission;
  RelayPresentScope* const previous;
  bool submitted_to_dxgi = false;
};

__declspec(noinline) inline HRESULT HookPresent(void* presenter, UINT sync, UINT flags, uint64_t frame,
                                                const DXGI_PRESENT_PARAMETERS* parameters,
                                                ID3D12Resource* const* resource, bool generated) {
  const auto incoming_error = GetLastError();
  const Call call{.presenter = presenter, .sync = sync, .flags = flags, .frame = frame,
                  .parameters = parameters, .resource = resource, .generated = generated,
                  .return_address = reinterpret_cast<uintptr_t>(_ReturnAddress()),
                  .return_slot = reinterpret_cast<uintptr_t>(_AddressOfReturnAddress())};
  const auto owner = current_controller.load(std::memory_order_acquire);
  const bool owned = owner && owner->Owns(presenter);
  Submission submitted{};
  if (owned) {
    try {
      submitted = owner->Before(call, Qpc());
    } catch (...) {
      owner->Reset();
    }
  }
  auto* const relay_owner = (owned && owner->RelayReceiver() != nullptr ? owner.get() : nullptr);
  RelayPresentScope relay_scope(relay_owner, relay_owner != nullptr ? relay_owner->RelayReceiver() : nullptr, submitted);
  const auto entered = (submitted.role != Role::UNKNOWN && relay_owner == nullptr ? Qpc() : 0);
  SetLastError(incoming_error);
  const auto result = original_present(presenter, sync, flags, frame, parameters, resource, generated);
  const auto outgoing_error = GetLastError();
  if (submitted.role != Role::UNKNOWN && !relay_scope.submitted_to_dxgi) {
    // A relay callback can return without copying or reaching physical DXGI.
    owner->After(submitted, Qpc(), relay_owner == nullptr ? result : E_UNEXPECTED, entered, sync, flags);
  }
  SetLastError(outgoing_error);
  return result;
}

__declspec(noinline) inline bool HookPace(void* presenter, const void* bundle, uint8_t first_fence,
                                         const void* summary, uint32_t index) {
  const auto incoming_error = GetLastError();
  const auto owner = current_controller.load(std::memory_order_acquire);
#if defined(NR_NEXUS_DEV_CONTROL)
  SdkPaceTrace trace{};
#endif
  const bool skipped = owner && owner->Owns(presenter)
      && owner->SkipPace(bundle, reinterpret_cast<uintptr_t>(_ReturnAddress())
#if defined(NR_NEXUS_DEV_CONTROL)
                         , &trace
#endif
      );
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto begin = (!owner && xefg_stage_timing::Enabled() ? Qpc() : 0);
#endif
  SetLastError(incoming_error);
  // The locked queued-path caller ignores this result. All other calls
  // continue through the original SDK pacing function.
#if defined(NR_NEXUS_DEV_CONTROL)
  const auto result = skipped ? false : original_pace(presenter, bundle, first_fence, summary, index);
  if (begin != 0) {
    const auto outgoing_error = GetLastError();
    const auto end = Qpc();
    TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGSdkPaceSpan", TraceLoggingLevel(5),
        TraceLoggingPointer(presenter, "Presenter"), TraceLoggingPointer(bundle, "Bundle"),
        TraceLoggingUInt32(index, "SdkIndex"), TraceLoggingInt64(begin, "BeginQpc"),
        TraceLoggingInt64(end, "EndQpc"), TraceLoggingBool(result, "Result"));
    SetLastError(outgoing_error);
  }
  if (trace.batch.batch != 0) {
    const auto outgoing_error = GetLastError();
    const auto& batch = trace.batch;
    TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGSdkPace", TraceLoggingLevel(5),
                      TraceLoggingUInt64(batch.receiver, "Receiver"), TraceLoggingUInt64(batch.swap_chain, "SwapChain"),
                      TraceLoggingUInt64(batch.queue, "Queue"), TraceLoggingUInt64(batch.context, "Context"),
                      TraceLoggingUInt64(batch.generation, "Generation"), TraceLoggingUInt64(batch.batch, "Batch"),
                      TraceLoggingUInt64(batch.source.epoch, "Epoch"), TraceLoggingUInt64(batch.source.sequence, "Sequence"),
                      TraceLoggingUInt32(batch.source.present_id, "PresentId"), TraceLoggingUInt64(batch.native_frame, "NativeFrame"),
                      TraceLoggingInt64(batch.first_qpc, "FirstQpc"), TraceLoggingUInt32(batch.outputs, "Outputs"),
                      TraceLoggingInt64(trace.decision_qpc, "DecisionQpc"), TraceLoggingUInt32(index, "SdkIndex"),
                      TraceLoggingUInt64(trace.gate, "Gate"), TraceLoggingBool(trace.first_submitted, "FirstSubmitted"),
                      TraceLoggingBool(trace.reset_pending, "ResetPending"), TraceLoggingBool(skipped, "Skipped"));
    SetLastError(outgoing_error);
  }
  return result;
#else
  return skipped ? false : original_pace(presenter, bundle, first_fence, summary, index);
#endif
}

inline bool VerifySites(HMODULE image) noexcept {
  struct Site {
    uint32_t rva;
    size_t size;
    std::string_view sha256;
  };
  constexpr std::array sites{
      Site{NATIVE_PRESENT, 32, "36CB0C7E859A03325ABB47433C3D2C57B021FD519E566341B73862A5A507C740"},
      Site{SDK_PACE, 32, "C8313468FD85E34620B4C193AA87403890B34A9E03C3B55BE6ABECCD8546E5D6"},
      Site{0x220c70, 322, "F48DFD88DBB48C7D396FE4F13A0AC61AB50FB1447F17D568660DB6AC8CA68BED"},
      Site{EXTRA_RETURN - 5, 5, "B585A29EB442CEA0C2903A30D64876CCDF642E5EAF511CBA5E2CA9DA91E3ED5D"},
      Site{BASE_RETURN - 5, 5, "8ABEC3451735F6E4C43846BD1E6CB22D6FE6953CCAA2BC04277B7EB53899EF31"},
      Site{BASE_ONLY_RETURN - 5, 5, "472CE835C7DDBC20A462A6320E5C1176EB9D1A863F287C447944FC81E31DA2CB"},
      Site{0x25c0, 5, "36AE4424862D96AD67E86EBEAA38AA78BC2A5DAC29D24CB36E12E458BEA88CD1"},
      Site{0x3100, 5, "5B31E326E811B9EB8D51A24DA5C40051172B0E68029335480AFE2CC6287A67BA"},
      Site{QUEUED_PACE_RETURN - 5, 10, "35744AD21F2E46A7962A77ADF83631B3EDB11A275469A36499FE08FF799EFEDB"},
  };
  const auto base = reinterpret_cast<uintptr_t>(image);
  for (const auto& site : sites) {
    const auto* address = reinterpret_cast<const uint8_t*>(base + site.rva);
    MEMORY_BASIC_INFORMATION region{};
    if (VirtualQuery(address, &region, sizeof(region)) != sizeof(region) || region.AllocationBase != image
        || region.Type != MEM_IMAGE || region.State != MEM_COMMIT || region.Protect != PAGE_EXECUTE_READ) return false;
    const auto offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(region.BaseAddress);
    if (offset >= region.RegionSize || site.size > region.RegionSize - offset
        || !compatibility::MatchesHash({address, site.size}, site.sha256)) return false;
  }
  return true;
}

}  // namespace internal

inline const internal::Submission* CurrentRelaySubmission(const IDXGISwapChain4* receiver) noexcept {
  const auto* scope = internal::RelayPresentScope::active;
  if (scope == nullptr || receiver == nullptr || scope->receiver != receiver || scope->submitted_to_dxgi
      || scope->submission.role == internal::Role::UNKNOWN) return nullptr;
  return &scope->submission;
}

template <typename Present>
HRESULT PresentRelay(IDXGISwapChain4* receiver, UINT sync, UINT flags, Present&& present,
                     bool require_source = false) noexcept {
  if (CurrentRelaySubmission(receiver) == nullptr) {
    return (require_source ? DXGI_ERROR_WAS_STILL_DRAWING : present());
  }
  auto* const scope = internal::RelayPresentScope::active;

  scope->submitted_to_dxgi = true;
  const auto incoming_error = GetLastError();
  if (scope->owner != nullptr) {
    scope->owner->BeforeRelayPresent(scope->submission, sync, flags);
  }
  const auto entered = (scope->owner != nullptr ? Qpc() : 0);
  SetLastError(incoming_error);
  const auto result = present();
  const auto outgoing_error = GetLastError();
  if (scope->owner != nullptr) {
    scope->owner->After(scope->submission, Qpc(), result, entered, sync, flags);
  }
  SetLastError(outgoing_error);
  return result;
}

// Call on the loader's exclusively admitted, compatibility-verified image
// before creating its first context. Detach after the context and proxy exit.
inline bool Attach(HMODULE image) noexcept {
  using namespace internal;
  std::unique_lock lock(attach_mutex);
  if (image == nullptr || attached_image != nullptr || !VerifySites(image)) return false;
  const auto base = reinterpret_cast<uintptr_t>(image);
  original_present = reinterpret_cast<NativePresent>(base + NATIVE_PRESENT);
  original_pace = reinterpret_cast<NativePace>(base + SDK_PACE);
  if (DetourTransactionBegin() != NO_ERROR) return false;
  if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR
      || DetourAttach(&original_present, &HookPresent) != NO_ERROR
      || DetourAttach(&original_pace, &HookPace) != NO_ERROR) {
    DetourTransactionAbort();
    return false;
  }
  if (DetourTransactionCommit() != NO_ERROR) return false;
  attached_image = image;
  return true;
}

inline bool Publish(const std::shared_ptr<Controller>& owner) noexcept {
  using namespace internal;
  std::shared_lock lock(attach_mutex);
  if (owner == nullptr || attached_image == nullptr || !owner->CanPublish(attached_image)) return false;
  std::shared_ptr<Controller> vacant;
  return current_controller.compare_exchange_strong(vacant, owner, std::memory_order_acq_rel);
}

// Call before releasing the SDK context or physical chain. Failure leaves the
// controller published and requires the caller to defer teardown.
inline bool Unpublish(const std::shared_ptr<Controller>& owner) noexcept {
  using namespace internal;
  if (owner == nullptr || !owner->Quiesce()) return false;
  auto expected = owner;
  if (current_controller.compare_exchange_strong(expected, {}, std::memory_order_acq_rel)) return true;
  return expected == nullptr;
}

inline bool Detach(HMODULE image) noexcept {
  using namespace internal;
  std::unique_lock lock(attach_mutex);
  if (attached_image != image || image == nullptr || current_controller.load(std::memory_order_acquire) != nullptr
      || DetourTransactionBegin() != NO_ERROR) return false;
  if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR
      || DetourDetach(&original_pace, &HookPace) != NO_ERROR
      || DetourDetach(&original_present, &HookPresent) != NO_ERROR) {
    DetourTransactionAbort();
    return false;
  }
  if (DetourTransactionCommit() != NO_ERROR) return false;
  attached_image = nullptr;
  return VerifySites(image);
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg::sdk_direct
