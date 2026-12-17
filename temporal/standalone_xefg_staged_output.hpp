/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include "standalone_xefg_output_factory.hpp"
#include "standalone_xefg_physical_group.hpp"

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {
using Microsoft::WRL::ComPtr;

enum class BaseDelivery { PREPARING, SDK, HOST };

struct BaseFrame {
  ComPtr<ID3D12Resource> image;
  ComPtr<ID3D12Fence> ready_fence;
  uint64_t ready_value = 0;
  uint64_t source_sequence = 0;
  std::shared_ptr<std::atomic_bool> physical_acceptance;
  BaseDelivery delivery = BaseDelivery::PREPARING;
  UINT interval = 0;
  UINT flags = 0;
  uint64_t color_version = 0;
  std::shared_ptr<standalone_xefg::PhysicalGroup> physical;
  bool physical_range_known = false;

  bool PhysicallyAccepted() const noexcept {
    return physical_acceptance != nullptr && physical_acceptance->load(std::memory_order_acquire);
  }
};

// The SDK writes the virtual ring on its producer queue. The output worker
// selects and fills the physical backbuffer on the display queue.
class StagedOutput {
 public:
  // Up to three in-flight groups, each with five interpolations and one base.
  static constexpr UINT SNAPSHOT_CAPACITY = 18;

  struct Transfer {
    uint64_t fence_value = 0;
    uint32_t slot = 0;
    uint32_t destination_index = 0;
    const void* source = nullptr;
    const void* destination = nullptr;
    uint64_t allocator_dependency = 0;
    int64_t allocator_wait_begin = 0;
    int64_t allocator_wait_end = 0;
  };

  StagedOutput() = default;
  StagedOutput(const StagedOutput&) = delete;
  StagedOutput& operator=(const StagedOutput&) = delete;
  ~StagedOutput() {
    bool admission_closed = false;
    if (capacity_wait_ != nullptr) {
      {
        std::unique_lock lock(mutex_);
        admission_closed = stopping_;
      }
      StopAdmission();
      SetThreadpoolWait(capacity_wait_, nullptr, nullptr);
      WaitForThreadpoolWaitCallbacks(capacity_wait_, TRUE);
    }
    if (snapshot_wait_ != nullptr) {
      SetThreadpoolWait(snapshot_wait_, nullptr, nullptr);
      WaitForThreadpoolWaitCallbacks(snapshot_wait_, TRUE);
      CloseThreadpoolWait(snapshot_wait_);
    }
    const auto drain = [this](ID3D12CommandQueue* queue, ID3D12Fence* fence, uint64_t value, HRESULT signal_error) {
      if (value == 0) return;
      while (fence->GetCompletedValue() < value && SUCCEEDED(device_->GetDeviceRemovedReason())) {
        if (queue != nullptr && FAILED(signal_error)) {
          signal_error = queue->Signal(fence, value);
        }
        if (SUCCEEDED(signal_error) && SUCCEEDED(fence->SetEventOnCompletion(value, nullptr))) break;
        // A failed signal or wait registration leaves GPU ownership unchanged.
        Sleep(1);
      }
    };
    // The proxy has joined the worker, but a failed output may still own GPU work.
    drain(display_.Get(), fence_.Get(), submitted_, signal_error_);
    // A rejected queue Wait leaves the external reader outside the display
    // timeline. Only the owner of that fence can complete it.
    for (const auto& copy : copies_) {
      if (copy.unqueued_input != 0) {
        drain(nullptr, copy.input_fence.Get(), copy.unqueued_input, S_OK);
      }
    }
    if (producer_ != nullptr) {
      // An SDK callback can have written its slot before its Present gets
      // rejected by retirement. Seal the producer after the proxy is released.
      const auto last_writer = handoff_submitted_ + ((admission_closed || FAILED(handoff_signal_error_)) ? 1 : 0);
      const auto signal = (admission_closed ? producer_->Signal(handoff_fence_.Get(), last_writer) : handoff_signal_error_);
      drain(producer_.Get(), handoff_fence_.Get(), last_writer, signal);
    }
    // Cancellation may satisfy the order fence while either queue still
    // retains a Wait or Signal on it. Keep it alive through both queue tails.
    for (const auto* use : {&copy_order_ingress_use_, &copy_order_display_use_}) {
      if (use->queue != nullptr) drain(use->queue.Get(), use->retired.Get(), use->value, use->signal_error);
    }
    fence_.Reset();
    if (capacity_wait_ != nullptr) {
      CloseThreadpoolWait(capacity_wait_);
    }
    if (notify_ != nullptr) {
      CloseHandle(notify_);
    }
    if (snapshot_notify_ != nullptr) {
      CloseHandle(snapshot_notify_);
    }
    if (snapshot_stopped_ != nullptr) {
      CloseHandle(snapshot_stopped_);
    }
    if (copy_ready_ != nullptr) {
      CloseHandle(copy_ready_);
    }
    if (failed_ != nullptr) {
      CloseHandle(failed_);
    }
    if (capacity_ != nullptr) {
      CloseHandle(capacity_);
    }
  }

  HRESULT Initialize(ID3D12CommandQueue* producer, ID3D12CommandQueue* display, IDXGISwapChain4* chain,
                     UINT count, UINT snapshot_count = 0) noexcept {
    if (producer == nullptr || display == nullptr) return E_INVALIDARG;
    if (count < 2 || count > buffers_.size()) return DXGI_ERROR_UNSUPPORTED;
    if (snapshot_count != 0 && (snapshot_count < 4 || snapshot_count > snapshots_.size())) {
      return DXGI_ERROR_UNSUPPORTED;
    }
    if (const auto hr = display->GetDevice(IID_PPV_ARGS(&device_)); FAILED(hr)) return hr;
    if (producer != display) {
      ComPtr<ID3D12Device> producer_device;
      if (const auto hr = producer->GetDevice(IID_PPV_ARGS(&producer_device)); FAILED(hr)) return hr;
      if (producer_device.Get() != device_.Get()) return DXGI_ERROR_UNSUPPORTED;
    }
    if (producer != display || snapshot_count != 0) {
      if (const auto hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&handoff_fence_)); FAILED(hr)) return hr;
      producer_ = producer;
    }
    ComPtr<ID3D12Resource> physical;
    if (const auto hr = chain->GetBuffer(0, IID_PPV_ARGS(&physical)); FAILED(hr)) return hr;

    display_ = display;
    const auto description = physical->GetDesc();
    if (const auto hr = MakeTextures(description, count, &buffers_); FAILED(hr)) return hr;
    buffer_count_ = count;
    allocation_bytes_ = device_->GetResourceAllocationInfo(0, 1, &description).SizeInBytes * (count + snapshot_count);
    // In addition to the actual backbuffers, allow one recording in front of
    // the real Present that will apply DXGI's own submission backpressure.
    if (const auto hr = MakeAllocators(count + 1); FAILED(hr)) return hr;
    copy_count_ = count + 1;
    if (const auto hr = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                  copies_[0].allocator.Get(), nullptr,
                                                  IID_PPV_ARGS(&commands_)); FAILED(hr)) return hr;
    if (const auto hr = commands_->Close(); FAILED(hr)) return hr;
    if (const auto hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)); FAILED(hr)) return hr;
    if (snapshot_count != 0) {
      if (const auto hr = MakeTextures(description, snapshot_count, &snapshots_, D3D12_RESOURCE_STATE_COMMON);
          FAILED(hr)) return hr;
      for (UINT index = 0; index < snapshot_count; ++index) {
        if (const auto hr = device_->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&snapshots_[index].allocator)); FAILED(hr)) return hr;
      }
      if (const auto hr = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                    snapshots_[0].allocator.Get(), nullptr,
                                                    IID_PPV_ARGS(&snapshot_commands_)); FAILED(hr)) return hr;
      if (const auto hr = snapshot_commands_->Close(); FAILED(hr)) return hr;
      snapshot_count_ = snapshot_count;
      snapshot_stopped_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      if (snapshot_stopped_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
      snapshot_notify_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (snapshot_notify_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
      snapshot_wait_ = CreateThreadpoolWait(
          +[](PTP_CALLBACK_INSTANCE, void* owner, PTP_WAIT, TP_WAIT_RESULT) {
            auto& output = *static_cast<StagedOutput*>(owner);
            output.CapacityFenceCompleted(&output.snapshot_notification_value_);
          }, this, nullptr);
      if (snapshot_wait_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    }
    capacity_ = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    if (capacity_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    notify_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (notify_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    copy_ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (copy_ready_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    failed_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (failed_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    capacity_wait_ = CreateThreadpoolWait(
        +[](PTP_CALLBACK_INSTANCE, void* owner, PTP_WAIT, TP_WAIT_RESULT) {
          auto& output = *static_cast<StagedOutput*>(owner);
          output.CapacityFenceCompleted(&output.notification_value_);
        }, this, nullptr);
    if (capacity_wait_ == nullptr) return HRESULT_FROM_WIN32(GetLastError());
    // Device removal must also wake DXGI waiters when the ring is full of
    // admitted outputs and the worker has yet to submit a copy for this slot.
    return fence_->SetEventOnCompletion(UINT64_MAX, capacity_);
  }

  HRESULT GetBuffer(UINT index, REFIID iid, void** value) const noexcept {
    if (value == nullptr) return E_POINTER;
    *value = nullptr;
    std::shared_lock lock(mutex_);
    if (index >= buffer_count_) return DXGI_ERROR_INVALID_CALL;
    return buffers_[index].image->QueryInterface(iid, value);
  }

  UINT Current() const noexcept {
    std::shared_lock lock(mutex_);
    return current_;
  }

  HANDLE DuplicateCapacity() const noexcept {
    HANDLE result = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), capacity_, GetCurrentProcess(), &result, SYNCHRONIZE, FALSE, 0)) return nullptr;
    return result;
  }

  ID3D12Fence* Fence() const noexcept { return fence_.Get(); }
  ID3D12Fence* HandoffFence() const noexcept { return handoff_fence_.Get(); }
  uint64_t AllocationBytes() const noexcept { return allocation_bytes_.load(std::memory_order_relaxed); }

  bool InitializeCopyOrder() noexcept {
    return SUCCEEDED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copy_order_ingress_use_.retired)))
           && SUCCEEDED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copy_order_display_use_.retired)))
           && SUCCEEDED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copy_order_fence_)));
  }

  ID3D12Fence* CopyOrderFence() const noexcept { return copy_order_fence_.Get(); }

  // The order owner has serialized this seal with the final Wait and Signal.
  void SealCopyOrder(ID3D12CommandQueue* ingress, bool display_signaled) noexcept {
    if (ingress != nullptr) {
      copy_order_ingress_use_.Seal(ingress);
    }
    if (display_signaled) {
      SealCopyOrderDisplay();
    }
  }

  void SealCopyOrderDisplay() noexcept { copy_order_display_use_.Seal(display_.Get()); }

  bool CopyOrderDisplayUseRetired() const noexcept {
    const auto& use = copy_order_display_use_;
    return use.value == 0 || use.retired->GetCompletedValue() >= use.value;
  }

  // The output worker must be idle before testing its most recent display copy.
  bool DisplayIdle() const noexcept {
    const auto completed = fence_->GetCompletedValue();
    return completed != UINT64_MAX && completed >= submitted_;
  }

  HRESULT SetMaximumLatency(UINT value) noexcept {
    if (value == 0 || value > DXGI_MAX_SWAP_CHAIN_BUFFERS) return DXGI_ERROR_INVALID_CALL;
    std::unique_lock lock(mutex_);
    uint64_t completed = 0;
    if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
    maximum_latency_ = value;
    RefreshCapacity();
    return failure_;
  }

  HRESULT GetMaximumLatency(UINT* value) const noexcept {
    if (value == nullptr) return E_INVALIDARG;
    std::shared_lock lock(mutex_);
    *value = (maximum_latency_ == 0 ? buffer_count_ : maximum_latency_);
    return failure_;
  }

  bool Writable() noexcept {
    std::unique_lock lock(mutex_);
    uint64_t completed = 0;
    return !stopping_ && SUCCEEDED(ReadCompleted(&completed)) && SlotWritable(current_, completed);
  }

  UINT BufferCount() const noexcept {
    std::shared_lock lock(mutex_);
    return buffer_count_;
  }

  void AdvanceRetainedBase() noexcept {
    std::unique_lock lock(mutex_);
    current_ = (current_ + 1) % buffer_count_;
    RefreshCapacity();
  }

  void StopAdmission() noexcept {
    std::unique_lock lock(mutex_);
    stopping_ = true;
    SetEvent(capacity_);
    if (snapshot_stopped_ != nullptr) {
      SetEvent(snapshot_stopped_);
    }
  }

  HRESULT WaitWritable(bool for_admission = false, HANDLE cancelled = nullptr) noexcept {
    for (;;) {
      {
        std::unique_lock lock(mutex_);
        if (cancelled != nullptr && WaitForSingleObject(cancelled, 0) == WAIT_OBJECT_0) return S_FALSE;
        if (stopping_) return DXGI_ERROR_INVALID_CALL;
        uint64_t completed = 0;
        if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
        if (SlotWritable(current_, completed) && (!for_admission || HasAdmissionRoom(completed))) return S_OK;
      }
      const HANDLE events[]{capacity_, cancelled};
      const auto wait = WaitForMultipleObjects(cancelled != nullptr ? 2u : 1u, events, FALSE, INFINITE);
      if (wait == WAIT_OBJECT_0 + 1) return S_FALSE;
      if (wait == WAIT_FAILED) {
        Fail(HRESULT_FROM_WIN32(GetLastError()));
      }
    }
  }

  // The caller publishes the accepted slot to its FIFO before waiting again.
  HRESULT Admit(bool nonblocking, UINT* slot, uint64_t* handoff_value = nullptr) noexcept {
    if (slot == nullptr) return E_POINTER;
    std::unique_lock lock(mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      lock.lock();
    }
    if (stopping_) return DXGI_ERROR_INVALID_CALL;
    uint64_t completed = 0;
    if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
    const auto successor = (current_ + 1) % buffer_count_;
    if (!SlotWritable(current_, completed) || !HasAdmissionRoom(completed)
        || (nonblocking && !SlotWritable(successor, completed))) {
      return DXGI_ERROR_WAS_STILL_DRAWING;
    }

    auto& buffer = buffers_[current_];
    if (handoff_fence_ != nullptr) {
      const auto value = handoff_submitted_ + 1;
      const auto hr = producer_->Signal(handoff_fence_.Get(), value);
      if (FAILED(hr)) {
        handoff_signal_error_ = hr;
        return LatchFailure(hr);
      }
      handoff_submitted_ = value;
      buffer.handoff = value;
    }
    *slot = current_;
    if (handoff_value != nullptr) {
      *handoff_value = buffer.handoff;
    }
    buffer.pending = true;
    current_ = successor;
    RefreshCapacity();
    return S_OK;
  }

  // Intel submits its write before entering Present and uses the same queue
  // for its next slot. The snapshot read is already ahead of that next write
  // when admission returns, including when the virtual ring wraps.
  HRESULT AdmitSnapshot(bool nonblocking, UINT* virtual_slot, uint64_t* handoff_value, UINT* snapshot_index) noexcept {
    if (virtual_slot == nullptr || handoff_value == nullptr || snapshot_index == nullptr) return E_POINTER;
    std::unique_lock lock(mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      lock.lock();
    }
    if (stopping_ || snapshot_count_ == 0) return DXGI_ERROR_INVALID_CALL;
    const auto room = SnapshotCapacity();
    if (FAILED(failure_)) return failure_;
    if (room.index == snapshot_count_) return DXGI_ERROR_WAS_STILL_DRAWING;

    auto& snapshot = snapshots_[room.index];
    snapshot.external_read.Reset();
    snapshot.external_value = 0;
    if (const auto hr = snapshot.allocator->Reset(); FAILED(hr)) return LatchFailure(hr);
    if (const auto hr = snapshot_commands_->Reset(snapshot.allocator.Get(), nullptr); FAILED(hr)) return LatchFailure(hr);
    auto* source = buffers_[current_].image.Get();
    std::array<D3D12_RESOURCE_BARRIER, 2> barriers{
        D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                               .Transition = {source, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE}},
        D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                               .Transition = {snapshot.image.Get(), 0, D3D12_RESOURCE_STATE_COMMON,
                                              D3D12_RESOURCE_STATE_COPY_DEST}},
    };
    snapshot_commands_->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    snapshot_commands_->CopyResource(snapshot.image.Get(), source);
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    snapshot_commands_->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    if (const auto hr = snapshot_commands_->Close(); FAILED(hr)) return LatchFailure(hr);
    ID3D12CommandList* work[]{snapshot_commands_.Get()};
    producer_->ExecuteCommandLists(1, work);
    if (const auto hr = SignalSnapshotWrite(); FAILED(hr)) return hr;

    snapshot.write_retire = handoff_submitted_;
    snapshot.pending = true;
    *virtual_slot = current_;
    *handoff_value = snapshot.write_retire;
    *snapshot_index = room.index;
    current_ = (current_ + 1) % buffer_count_;
    RefreshCapacity();
    return S_OK;
  }

  // A retained ingress base already supplied this output. The SDK still
  // wrote its virtual buffer, so resize and teardown must wait for that write.
  HRESULT RetireSnapshotWrite(bool nonblocking) noexcept {
    std::unique_lock lock(mutex_, std::defer_lock);
    if (nonblocking) {
      if (!lock.try_lock()) return DXGI_ERROR_WAS_STILL_DRAWING;
    } else {
      lock.lock();
    }
    if (stopping_ || snapshot_count_ == 0) return DXGI_ERROR_INVALID_CALL;
    uint64_t completed = 0;
    if (const auto hr = ReadCompleted(&completed, handoff_fence_.Get()); FAILED(hr)) return hr;
    if (const auto hr = SignalSnapshotWrite(); FAILED(hr)) return hr;
    current_ = (current_ + 1) % buffer_count_;
    return S_OK;
  }

  bool SnapshotWritable(UINT needed = 1) noexcept {
    std::unique_lock lock(mutex_);
    if (stopping_ || needed == 0 || needed > snapshot_count_) return false;
    const auto room = SnapshotCapacity(needed);
    if (next_input_retire_ != 0 && room.read_completed >= next_input_retire_ && SUCCEEDED(failure_)) {
      // Source preparation can reuse a completed guide before this specific
      // display allocator is selected again. Drop references outside the lock.
      RetiredInputs retired;
      CollectInputs(room.read_completed, &retired);
      lock.unlock();
    }
    return room.available >= needed;
  }

  // A blocking source can need more slots than the single-slot DXGI waitable.
  // Its synchronization objects outlive the staged fence callbacks.
  void WatchSnapshotRoom(UINT needed, std::mutex* admission_mutex = nullptr,
                         std::condition_variable* admission_changed = nullptr) noexcept {
    std::unique_lock lock(mutex_);
    snapshot_room_watch_ = {.needed = needed, .mutex = admission_mutex, .changed = admission_changed};
    if (needed != 0) {
      RefreshCapacity();
    }
  }

  HRESULT WaitForSnapshot(UINT index, HANDLE deadline = nullptr) noexcept {
    uint64_t ready = 0;
    {
      std::shared_lock lock(mutex_);
      if (index >= snapshot_count_ || !snapshots_[index].pending) return DXGI_ERROR_INVALID_CALL;
      ready = snapshots_[index].write_retire;
    }
    return WaitForFence(handoff_fence_.Get(), ready, snapshot_stopped_, deadline);
  }

  // The FIFO worker borrows the image until it releases this pending slot.
  ID3D12Resource* PendingSnapshot(UINT index) const noexcept {
    std::shared_lock lock(mutex_);
    if (index >= snapshot_count_ || !snapshots_[index].pending) return nullptr;
    return snapshots_[index].image.Get();
  }

  uint64_t PendingSnapshotWrite(UINT index) const noexcept {
    std::shared_lock lock(mutex_);
    return index < snapshot_count_ && snapshots_[index].pending ? snapshots_[index].write_retire : 0;
  }

  ID3D12Fence* SnapshotWriteFence() const noexcept { return handoff_fence_.Get(); }

  // The worker owns the slot until ReleaseSnapshot, even on cancellation.
  // Admission must publish the index before its FIFO hands it to the worker.
  HRESULT BeginSnapshot(IDXGISwapChain4* physical, UINT index, Transfer* transfer,
                        PhysicalOutput* output, const void* writer, HANDLE deadline = nullptr,
                        const BaseFrame* retained_base = nullptr, bool gpu_ordered = false) noexcept {
    BaseFrame source;
    if (retained_base != nullptr) {
      if (retained_base->image == nullptr || (retained_base->ready_value != 0 && retained_base->ready_fence == nullptr)) {
        return E_INVALIDARG;
      }
      // I still belongs to this snapshot. BeginCopy waits separately for
      // the ingress B that will populate the physical backbuffer.
      if (const auto hr = WaitForSnapshot(index, deadline); hr != S_OK) return hr;
    } else {
      std::shared_lock lock(mutex_);
      if (index >= snapshot_count_ || !snapshots_[index].pending) return DXGI_ERROR_INVALID_CALL;
      const auto& snapshot = snapshots_[index];
      source.image = snapshot.image;
      source.ready_fence = handoff_fence_;
      source.ready_value = snapshot.write_retire;
      retained_base = &source;
    }
    return BeginCopy(physical, index, transfer, output, writer, retained_base, index, snapshot_stopped_,
                     gpu_ordered ? CopyMode::FENCE_ORDERED : CopyMode::QUEUED, deadline);
  }

  // The sole worker seals a complete presentation batch after Present. Its
  // input reads can outlive the backbuffer copy, including on a failed Present.
  HRESULT SealPresentation(Transfer* transfer, ID3D12Fence* input_fence, uint64_t input_value,
                           std::shared_ptr<const void> inputs) noexcept {
    if (transfer == nullptr) return E_POINTER;
    if (input_fence == nullptr && input_value != 0) return E_INVALIDARG;
    auto* copy = pending_presentation_.copy;
    {
      std::shared_lock lock(mutex_);
      if (copy == nullptr || transfer->fence_value != copy->retire || copy->retire != submitted_
          || transfer->slot != pending_presentation_.snapshot_index || transfer->slot >= snapshot_count_
          || !snapshots_[transfer->slot].pending || transfer->source != copy->snapshot.Get()) {
        return DXGI_ERROR_INVALID_CALL;
      }
    }
    pending_presentation_ = {};
    copy->input_fence = input_fence;
    const auto wait = (input_value != 0 ? display_->Wait(input_fence, input_value) : S_OK);
    if (FAILED(wait)) {
      copy->unqueued_input = input_value;
    }
    copy->retire = ++submitted_;
    transfer->fence_value = copy->retire;
    const auto signal = display_->Signal(fence_.Get(), submitted_);
    std::unique_lock lock(mutex_);
    copy->inputs.swap(inputs);
    copy->input_retire = (copy->inputs != nullptr ? copy->retire : 0);
    if (next_input_retire_ == 0) {
      next_input_retire_ = copy->input_retire;
    }
    snapshots_[transfer->slot].read_retire = copy->retire;
    if (FAILED(signal)) {
      signal_error_ = signal;
    }
    if (FAILED(wait)) return LatchFailure(wait);
    if (FAILED(signal)) return LatchFailure(signal);
    last_presentation_ = copy->retire;
    return failure_;
  }

  // The physical submission lock excludes new seals. Only wait for the last
  // submitted presentation, never for a copy whose B may still be pending.
  HRESULT WaitForPresentation(DWORD timeout_ms) noexcept {
    std::unique_lock lock(mutex_);
    uint64_t completed = 0;
    if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
    const auto value = last_presentation_;
    if (completed >= value) return S_OK;
    if (timeout_ms == 0) return DXGI_ERROR_WAIT_TIMEOUT;
    lock.unlock();
    // The worker can be using copy_ready_ to await the next snapshot.
    std::unique_ptr<void, decltype(&CloseHandle)> ready{CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle};
    if (!ready) return HRESULT_FROM_WIN32(GetLastError());
    if (const auto hr = fence_->SetEventOnCompletion(value, ready.get()); FAILED(hr)) return hr;
    const HANDLE events[]{failed_, ready.get()};
    const auto result = WaitForMultipleObjects(2, events, FALSE, timeout_ms);
    if (result == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
    lock.lock();
    if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
    return completed >= value ? S_OK : DXGI_ERROR_WAIT_TIMEOUT;
  }

  // A discarded item supplies zero. A submitted copy retains its recorded
  // read retirement even if returning that copy to the caller failed.
  void ReleaseSnapshot(UINT index, uint64_t display_fence_value,
                       ID3D12Fence* external_fence = nullptr, uint64_t external_value = 0) noexcept {
    std::unique_lock lock(mutex_);
    if (index >= snapshot_count_ || !snapshots_[index].pending) return;
    auto& snapshot = snapshots_[index];
    snapshot.read_retire = (std::max)(snapshot.read_retire, display_fence_value);
    snapshot.external_read = external_fence;
    snapshot.external_value = external_value;
    snapshot.pending = false;
    RefreshCapacity();
    // The borrowed game's GPU read must not wait ahead of a later Intel
    // write on either queue. Wake admission on the external reader fence.
    if (external_fence != nullptr && external_fence->GetCompletedValue() < external_value) {
      if (const auto hr = external_fence->SetEventOnCompletion(external_value, capacity_); FAILED(hr)) LatchFailure(hr);
    }
  }

  // The sole output worker takes the slot from the FIFO. The caller drains
  // that FIFO and excludes the worker and admission during physical resize.
  HRESULT Begin(IDXGISwapChain4* physical, UINT slot, Transfer* transfer,
                PhysicalOutput* output, const void* writer, const BaseFrame* base,
                HANDLE cancelled = nullptr) noexcept {
    return BeginCopy(physical, slot, transfer, output, writer, base, UINT_MAX, cancelled);
  }

  // The relay serializes the copy and physical Present under its own writer
  // lock. The virtual index is committed separately after DXGI accepts it.
  HRESULT WaitForSdkRelayCopy(HANDLE cancelled) noexcept {
    if (const auto result = WaitWritable(true, cancelled); result != S_OK) return result;
    // The relay serializes its own callbacks. The selected allocator can't
    // acquire a new reader while this callback is waiting for its old use.
    const auto oldest = std::min_element(copies_.begin(), copies_.begin() + copy_count_, [](const auto& a, const auto& b) {
      return a.retire < b.retire;
    });
    return WaitForCopy(oldest->retire, cancelled);
  }

  HRESULT CopyForSdkRelay(IDXGISwapChain4* physical, PhysicalOutput* output, const void* writer,
                          bool nonblocking) noexcept {
    Transfer transfer;
    return BeginCopy(physical, Current(), &transfer, output, writer, nullptr, UINT_MAX, nullptr,
                     nonblocking ? CopyMode::RELAY_NONBLOCKING : CopyMode::RELAY_BLOCKING);
  }

 private:
  enum class CopyMode { QUEUED, FENCE_ORDERED, RELAY_BLOCKING, RELAY_NONBLOCKING };

  // State lock held. Keep an unsignalled write on the producer drain path.
  HRESULT SignalSnapshotWrite() noexcept {
    const auto hr = producer_->Signal(handoff_fence_.Get(), ++handoff_submitted_);
    if (FAILED(hr)) {
      handoff_signal_error_ = hr;
      return LatchFailure(hr);
    }
    return S_OK;
  }

  HRESULT BeginCopy(IDXGISwapChain4* physical, UINT slot, Transfer* transfer,
                    PhysicalOutput* output, const void* writer, const BaseFrame* base, UINT snapshot_index,
                     HANDLE cancelled, CopyMode mode = CopyMode::QUEUED, HANDLE deadline = nullptr) noexcept {
    if (transfer == nullptr) return E_POINTER;
    if (output != nullptr && !output->CanPresent(writer)) return S_FALSE;
    const bool snapshot = snapshot_index != UINT_MAX;
    const bool relay = mode == CopyMode::RELAY_BLOCKING || mode == CopyMode::RELAY_NONBLOCKING;
    const auto end = copies_.begin() + copy_count_;
    auto copy = end;
    for (;;) {
      uint64_t completed = 0;
      bool relay_room = true;
      {
        std::unique_lock lock(mutex_);
        if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
        if (base == nullptr && (slot >= buffer_count_ || (!relay && !buffers_[slot].pending))) {
          return DXGI_ERROR_INVALID_CALL;
        }
        if (relay) {
          if (stopping_) return DXGI_ERROR_INVALID_CALL;
          relay_room = SlotWritable(slot, completed) && HasAdmissionRoom(completed);
        }
      }
      if (!relay_room) {
        if (mode == CopyMode::RELAY_NONBLOCKING) return DXGI_ERROR_WAS_STILL_DRAWING;
        if (const auto hr = WaitWritable(true); hr != S_OK) return hr;
        continue;
      }
      copy = std::find_if(copies_.begin(), end, [completed](const auto& item) { return item.retire <= completed; });
      if (copy != end) {
        copy->input_fence.Reset();
        break;
      }
      if (mode == CopyMode::RELAY_NONBLOCKING) return DXGI_ERROR_WAS_STILL_DRAWING;
      const auto oldest = std::min_element(copies_.begin(), end, [](const auto& a, const auto& b) {
        return a.retire < b.retire;
      });
      if (deadline != nullptr) {
        LARGE_INTEGER start{}, end{};
        QueryPerformanceCounter(&start);
        const auto hr = WaitForFence(fence_.Get(), oldest->retire, cancelled, deadline);
        QueryPerformanceCounter(&end);
        transfer->allocator_dependency = hr == S_OK ? oldest->retire : 0;
        transfer->allocator_wait_begin = start.QuadPart;
        transfer->allocator_wait_end = end.QuadPart;
        if (hr != S_OK) return hr;
      } else if (const auto hr = WaitForCopy(oldest->retire, cancelled); hr != S_OK) {
        return hr;
      }
    }

    const auto fail = [this](HRESULT error) {
      Fail(error);
      return error;
    };
    auto* source = (base != nullptr ? nullptr : &buffers_[slot]);
    auto* image = (base != nullptr ? base->image.Get() : source->image.Get());
    auto* ready_fence = (base != nullptr ? base->ready_fence.Get() : handoff_fence_.Get());
    const auto ready_value = (base != nullptr ? base->ready_value : source->handoff);
    if (ready_value != 0 && mode == CopyMode::QUEUED) {
      // Submit to the physical queue once this producer is ready. Waiting here
      // keeps an unresolved handoff out of the display scheduler.
      if (const auto hr = WaitForFence(ready_fence, ready_value, cancelled, deadline); hr != S_OK) return hr;
    }
    // Check ownership while serialized with the other physical writers.
    // Producer waits stay outside this lock even when retirement is pending.
    auto submission = (output != nullptr && !relay ? output->LockSubmission() : std::unique_lock<std::shared_mutex>{});
    if (output != nullptr && !output->CanPresent(writer)) return S_FALSE;
    if (cancelled != nullptr && WaitForSingleObject(cancelled, 0) == WAIT_OBJECT_0) return S_FALSE;
    const UINT destination_index = physical->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> destination;
    if (const auto hr = physical->GetBuffer(destination_index, IID_PPV_ARGS(&destination)); FAILED(hr)) return fail(hr);
    if (const auto hr = copy->allocator->Reset(); FAILED(hr)) return fail(hr);
    if (const auto hr = commands_->Reset(copy->allocator.Get(), nullptr); FAILED(hr)) return fail(hr);

#if defined(NR_NEXUS_DEV_CONTROL)
    const auto copy_value = submitted_ + 1;
    copy->timing.Start(device_.Get(), display_.Get(),
                       {.group = xefg_stage_timing::OUTPUT_COPY_GROUP, .sequence = copy_value}, 4);
    copy->timing.Mark(commands_.Get(), 0);
#endif
    // The snapshot uses implicit read promotion so display and FG can read it concurrently.
    const UINT barrier_count = (base != nullptr ? 1u : 2u);
    std::array<D3D12_RESOURCE_BARRIER, 2> barriers{
        D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                              .Transition = {destination.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST}},
        D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                              .Transition = {image, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE}},
    };
    commands_->ResourceBarrier(barrier_count, barriers.data());
#if defined(NR_NEXUS_DEV_CONTROL)
    copy->timing.Mark(commands_.Get(), 1);
#endif
    commands_->CopyResource(destination.Get(), image);
#if defined(NR_NEXUS_DEV_CONTROL)
    copy->timing.Mark(commands_.Get(), 2);
#endif
    for (auto& barrier : barriers) {
      std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    }
    commands_->ResourceBarrier(barrier_count, barriers.data());
#if defined(NR_NEXUS_DEV_CONTROL)
    copy->timing.Mark(commands_.Get(), 3);
    copy->timing.Resolve(commands_.Get());
#endif
    if (const auto hr = commands_->Close(); FAILED(hr)) return fail(hr);

    if (mode == CopyMode::FENCE_ORDERED && ready_value != 0) {
      // For Streamline this is the client Present queue. Its fence orders
      // the copy of B and SDK access to all earlier Intel snapshots.
      if (const auto hr = display_->Wait(ready_fence, ready_value); FAILED(hr)) return fail(hr);
    }
    if (relay && producer_ != nullptr) {
      // The SDK completed submission of its writes before this callback. Keep
      // the dependency on the queues so DO_NOT_WAIT never waits for GPU work.
      const auto ready = handoff_submitted_ + 1;
      if (const auto hr = producer_->Signal(handoff_fence_.Get(), ready); FAILED(hr)) {
        std::unique_lock lock(mutex_);
        handoff_signal_error_ = hr;
        return LatchFailure(hr);
      }
      handoff_submitted_ = ready;
      if (const auto hr = display_->Wait(handoff_fence_.Get(), ready); FAILED(hr)) return fail(hr);
    }
    copy->snapshot = (base != nullptr ? base->image : nullptr);
    copy->destination = std::move(destination);
    ID3D12CommandList* work[]{commands_.Get()};
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto submit_before = (copy->timing.Active() ? xefg_stage_timing::Qpc() : 0);
#endif
    display_->ExecuteCommandLists(1, work);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (submit_before != 0) {
      copy->timing.RecordCpu(submit_before, xefg_stage_timing::Qpc());
    }
#endif
    copy->retire = ++submitted_;
    const auto hr = display_->Signal(fence_.Get(), submitted_);
    // A refused Present leaves this same slot writable by the SDK again.
    // Both a retry and the next image must follow the outstanding read.
    const auto producer_wait = (SUCCEEDED(hr) && relay && producer_ != nullptr ? producer_->Wait(fence_.Get(), copy->retire) : S_OK);
#if defined(NR_NEXUS_DEV_CONTROL)
    copy->timing.Submitted(fence_.Get(), submitted_, 0, copy_value);
#endif
    {
      std::unique_lock lock(mutex_);
      if (source != nullptr) {
        source->retire = copy->retire;
        source->pending = false;
      }
      if (snapshot) {
        snapshots_[snapshot_index].read_retire = copy->retire;
      }
      if (FAILED(hr)) {
        signal_error_ = hr;
        return LatchFailure(hr);
      }
      if (FAILED(producer_wait)) return LatchFailure(producer_wait);
      RefreshCapacity();
      if (FAILED(failure_)) return failure_;
    }
    pending_presentation_ = {.copy = (snapshot ? &*copy : nullptr), .snapshot_index = snapshot_index};
    *transfer = {.fence_value = copy->retire, .slot = slot, .destination_index = destination_index,
                 .source = image, .destination = copy->destination.Get(), .allocator_dependency = transfer->allocator_dependency,
                 .allocator_wait_begin = transfer->allocator_wait_begin, .allocator_wait_end = transfer->allocator_wait_end};
    return S_OK;
  }

 public:
  // The worker owns the copy event. Resources still belong to this object
  // until retirement when a terminal failure cancels its wait.
  HRESULT WaitForSoftwareCopy(uint64_t value, HANDLE deadline) noexcept {
    return WaitForFence(fence_.Get(), value, snapshot_stopped_, deadline);
  }

  HRESULT WaitForCopy(uint64_t value, HANDLE cancelled = nullptr) noexcept {
    if (value > submitted_) return DXGI_ERROR_INVALID_CALL;
    return WaitForFence(fence_.Get(), value, cancelled);
  }

  void Fail(HRESULT error) noexcept {
    std::unique_lock lock(mutex_);
    LatchFailure(error);
  }

  template <class Resize>
  HRESULT ResizeBuffers(IDXGISwapChain4* physical, UINT count, UINT width, UINT height, DXGI_FORMAT format,
                        const Resize& resize) noexcept {
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (const auto hr = physical->GetDesc1(&desc); FAILED(hr)) return hr;
    const auto next_count = (count != 0 ? count : desc.BufferCount);
    if (next_count < 2 || next_count > buffers_.size()) return DXGI_ERROR_INVALID_CALL;

    // The game frontends normally supply explicit raster sizes. For the
    // DXGI automatic-size form, allocate against the same client extent.
    if (width == 0 || height == 0) {
      HWND hwnd = nullptr;
      RECT client{};
      if (FAILED(physical->GetHwnd(&hwnd)) || !GetClientRect(hwnd, &client)) return DXGI_ERROR_INVALID_CALL;
      if (width == 0) width = static_cast<UINT>((std::max)(1L, client.right - client.left));
      if (height == 0) height = static_cast<UINT>((std::max)(1L, client.bottom - client.top));
    }
    D3D12_RESOURCE_DESC description{};
    uint64_t completed = 0;
    {
      std::unique_lock lock(mutex_);
      if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
      const auto end = buffers_.begin() + buffer_count_;
      if (std::any_of(buffers_.begin(), end, [](const auto& buffer) { return buffer.pending; })) {
        return DXGI_ERROR_INVALID_CALL;
      }
      const auto snapshot_end = snapshots_.begin() + snapshot_count_;
      if (std::any_of(snapshots_.begin(), snapshot_end, [](const auto& snapshot) { return snapshot.pending; })) {
        return DXGI_ERROR_INVALID_CALL;
      }
      description = buffers_[0].image->GetDesc();
    }
    description.Width = width;
    description.Height = height;
    if (format != DXGI_FORMAT_UNKNOWN) {
      description.Format = format;
    }
    std::array<Buffer, DXGI_MAX_SWAP_CHAIN_BUFFERS> next;
    if (const auto hr = MakeAllocators(next_count + 1); FAILED(hr)) return hr;
    if (const auto hr = MakeTextures(description, next_count, &next); FAILED(hr)) return hr;
    std::array<Snapshot, SNAPSHOT_CAPACITY> next_snapshots;
    if (snapshot_count_ != 0) {
      if (const auto hr = MakeTextures(description, snapshot_count_, &next_snapshots, D3D12_RESOURCE_STATE_COMMON);
          FAILED(hr)) return hr;
      if (const auto hr = WaitForFence(handoff_fence_.Get(), handoff_submitted_, snapshot_stopped_); hr != S_OK) {
        return (hr == S_FALSE ? DXGI_ERROR_INVALID_CALL : hr);
      }
    }
    if (completed < submitted_) {
      if (const auto hr = fence_->SetEventOnCompletion(submitted_, nullptr); FAILED(hr)) {
        return hr;
      }
    }
    {
      RetiredInputs retired;
      std::unique_lock lock(mutex_);
      if (const auto hr = ReadCompleted(&completed); FAILED(hr)) return hr;
      CollectInputs(completed, &retired);
    }
    for (auto& copy : copies_) {
      copy.snapshot.Reset();
      copy.destination.Reset();
      copy.input_fence.Reset();
    }
    pending_presentation_ = {};
    const auto result = resize();
    if (SUCCEEDED(result)) {
      const auto allocation = device_->GetResourceAllocationInfo(0, 1, &description).SizeInBytes
                              * (next_count + snapshot_count_);
      std::unique_lock lock(mutex_);
      buffers_ = std::move(next);
      for (UINT index = 0; index < snapshot_count_; ++index) {
        snapshots_[index].image = std::move(next_snapshots[index].image);
      }
      buffer_count_ = next_count;
      copy_count_ = next_count + 1;
      current_ = 0;
      allocation_bytes_ = allocation;
      RefreshCapacity();
    }
    return result;
  }

 private:
  struct Buffer {
    ComPtr<ID3D12Resource> image;
    uint64_t retire = 0;
    uint64_t handoff = 0;
    bool pending = false;
  };
  struct Snapshot {
    ComPtr<ID3D12Resource> image;
    ComPtr<ID3D12CommandAllocator> allocator;
    uint64_t write_retire = 0;
    uint64_t read_retire = 0;
    ComPtr<ID3D12Fence> external_read;
    uint64_t external_value = 0;
    bool pending = false;
  };

  struct SnapshotRoom {
    UINT index;
    UINT available = 0;
    uint64_t read_completed = 0;
    uint64_t next_write = UINT64_MAX;
    uint64_t next_read = UINT64_MAX;
  };

  struct SnapshotRoomWatch {
    UINT needed = 0;
    std::mutex* mutex = nullptr;
    std::condition_variable* changed = nullptr;
  };

  struct Copy {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Resource> snapshot;
    ComPtr<ID3D12Resource> destination;
    // Only the guide lease is shared with admission. The sole worker owns
    // the display allocator and can advance its retirement independently.
    std::shared_ptr<const void> inputs;
    uint64_t input_retire = 0;
    ComPtr<ID3D12Fence> input_fence;
    uint64_t unqueued_input = 0;
    uint64_t retire = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
    xefg_stage_timing::Sample timing;
#endif
  };

  using RetiredInputs = std::array<std::shared_ptr<const void>, DXGI_MAX_SWAP_CHAIN_BUFFERS + 1>;

  // State lock held. A failed Wait or Signal closes admission before the
  // input references can be reclaimed through this path.
  void CollectInputs(uint64_t completed, RetiredInputs* retired) noexcept {
    next_input_retire_ = 0;
    for (UINT i = 0; i < copy_count_; ++i) {
      auto& copy = copies_[i];
      if (copy.input_retire == 0) continue;
      if (copy.input_retire <= completed) {
        (*retired)[i] = std::move(copy.inputs);
        copy.input_retire = 0;
      } else if (next_input_retire_ == 0 || copy.input_retire < next_input_retire_) {
        next_input_retire_ = copy.input_retire;
      }
    }
  }

  HRESULT MakeAllocators(UINT count) noexcept {
    for (UINT index = 0; index < count; ++index) {
      auto& allocator = copies_[index].allocator;
      if (allocator != nullptr) continue;
      const auto hr = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
      if (FAILED(hr)) return hr;
    }
    return S_OK;
  }

  template <class Slot, std::size_t Count>
  HRESULT MakeTextures(const D3D12_RESOURCE_DESC& description, UINT count, std::array<Slot, Count>* slots,
                       D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_PRESENT) noexcept {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    for (UINT index = 0; index < count; ++index) {
      const auto result = device_->CreateCommittedResource(
          &heap, D3D12_HEAP_FLAG_NONE, &description, initial_state, nullptr, IID_PPV_ARGS(&(*slots)[index].image));
      if (FAILED(result)) return result;
    }
    return S_OK;
  }

  // State lock held. UINT64_MAX signals device removal, not a usable slot.
  HRESULT ReadCompleted(uint64_t* completed, ID3D12Fence* fence = nullptr) noexcept {
    if (FAILED(failure_)) return failure_;
    if (fence == nullptr) {
      fence = fence_.Get();
    }
    *completed = fence->GetCompletedValue();
    if (*completed == UINT64_MAX) {
      const auto removed = device_->GetDeviceRemovedReason();
      return LatchFailure(FAILED(removed) ? removed : DXGI_ERROR_DEVICE_REMOVED);
    }
    return S_OK;
  }

  // The worker (or an exclusive resize) owns copy_ready_. A notification
  // left by a cancelled wait can wake a later wait before its own fence.
  HRESULT WaitForFence(ID3D12Fence* fence, uint64_t value, HANDLE cancelled, HANDLE deadline = nullptr) noexcept {
    const HANDLE events[]{failed_, copy_ready_, cancelled, deadline};
    const auto event_count = (deadline != nullptr ? 4u : (cancelled != nullptr ? 3u : 2u));
    bool registered = false;
    for (;;) {
      {
        std::unique_lock lock(mutex_);
        uint64_t completed = 0;
        if (const auto hr = ReadCompleted(&completed, fence); FAILED(hr)) return hr;
        if (cancelled != nullptr && WaitForSingleObject(cancelled, 0) == WAIT_OBJECT_0) return S_FALSE;
        if (completed >= value) return S_OK;
      }
      if (!registered) {
        if (const auto hr = fence->SetEventOnCompletion(value, copy_ready_); FAILED(hr)) {
          std::unique_lock lock(mutex_);
          return LatchFailure(hr);
        }
        registered = true;
      }
      const auto outcome = WaitForMultipleObjects(event_count, events, FALSE, INFINITE);
      if (outcome == WAIT_OBJECT_0 + 2 || outcome == WAIT_OBJECT_0 + 3) return S_FALSE;
      if (outcome == WAIT_FAILED) {
        const auto hr = HRESULT_FROM_WIN32(GetLastError());
        std::unique_lock lock(mutex_);
        return LatchFailure(hr);
      }
    }
  }

  HRESULT LatchFailure(HRESULT error) noexcept {
    if (SUCCEEDED(failure_)) {
      failure_ = (FAILED(error) ? error : E_FAIL);
      SetEvent(failed_);
      SetEvent(capacity_);
    }
    return failure_;
  }

  bool SlotWritable(UINT slot, uint64_t completed) const noexcept {
    const auto& buffer = buffers_[slot];
    return !buffer.pending && buffer.retire <= completed;
  }

  bool HasAdmissionRoom(uint64_t completed) const noexcept {
    if (maximum_latency_ == 0 || maximum_latency_ >= buffer_count_) return true;
    UINT occupied = 0;
    for (UINT index = 0; index < buffer_count_; ++index) {
      if (!SlotWritable(index, completed)) ++occupied;
    }
    return occupied < maximum_latency_;
  }

  // State lock held. A queued snapshot owns its image until the worker
  // releases it, even when the producer write has already retired.
  SnapshotRoom SnapshotCapacity(UINT needed = 1) noexcept {
    SnapshotRoom room{.index = snapshot_count_};
    uint64_t write_completed = 0;
    if (FAILED(ReadCompleted(&room.read_completed)) || FAILED(ReadCompleted(&write_completed, handoff_fence_.Get()))) {
      return room;
    }
    for (UINT index = 0; index < snapshot_count_; ++index) {
      const auto& snapshot = snapshots_[index];
      if (snapshot.pending) continue;
      if (snapshot.write_retire > write_completed) {
        room.next_write = (std::min)(room.next_write, snapshot.write_retire);
      } else if (snapshot.read_retire > room.read_completed) {
        room.next_read = (std::min)(room.next_read, snapshot.read_retire);
      } else if (snapshot.external_read == nullptr || snapshot.external_read->GetCompletedValue() >= snapshot.external_value) {
        if (room.available == 0) room.index = index;
        if (++room.available == needed) break;
      }
    }
    return room;
  }

  void CapacityFenceCompleted(uint64_t* notification_value) noexcept {
    SnapshotRoomWatch watch;
    {
      std::unique_lock lock(mutex_);
      *notification_value = 0;
      RefreshCapacity();
      watch = snapshot_room_watch_;
    }
    if (watch.changed != nullptr) {
      // Serialize the notification with the receiver's predicate and sleep,
      // without reversing the receiver-to-stage lock order.
      std::lock_guard lock(*watch.mutex);
      watch.changed->notify_all();
    }
  }

  void RefreshCapacity() noexcept {
    if (stopping_) return;
    const auto arm = [this](ID3D12Fence* fence, uint64_t value, PTP_WAIT wait, HANDLE event, uint64_t* pending) {
      if (value == UINT64_MAX || (*pending != 0 && *pending <= value)) return;
      SetThreadpoolWait(wait, event, nullptr);
      const auto hr = fence->SetEventOnCompletion(value, event);
      if (FAILED(hr)) {
        LatchFailure(hr);
        return;
      }
      *pending = value;
    };
    if (snapshot_count_ != 0) {
      // DXGI can accept one snapshot; an advancing source may need a whole batch.
      const auto needed = (std::max)(1u, snapshot_room_watch_.needed);
      auto room = SnapshotCapacity(needed);
      if (room.available == 0 && SUCCEEDED(failure_)) {
        ResetEvent(capacity_);
        room = SnapshotCapacity(needed);
      }
      if (FAILED(failure_)) return;
      if (room.available != 0) {
        SetEvent(capacity_);
      }
      if (room.available >= needed) return;
      // A cancelled write can retire independently of an older display read.
      arm(handoff_fence_.Get(), room.next_write, snapshot_wait_, snapshot_notify_, &snapshot_notification_value_);
      arm(fence_.Get(), room.next_read, capacity_wait_, notify_, &notification_value_);
      return;
    }
    uint64_t completed = 0;
    if (FAILED(ReadCompleted(&completed))) return;
    if (SlotWritable(current_, completed) && HasAdmissionRoom(completed)) {
      SetEvent(capacity_);
      return;
    }

    ResetEvent(capacity_);
    // Recheck after resetting so removal cannot race with clearing the event.
    if (FAILED(ReadCompleted(&completed))) return;
    if (SlotWritable(current_, completed) && HasAdmissionRoom(completed)) {
      SetEvent(capacity_);
      return;
    }
    if (buffers_[current_].pending || notification_value_ != 0) return;

    uint64_t next_retirement = buffers_[current_].retire;
    if (next_retirement <= completed) {
      next_retirement = UINT64_MAX;
      for (UINT index = 0; index < buffer_count_; ++index) {
        const auto& buffer = buffers_[index];
        if (!buffer.pending && buffer.retire > completed) {
          next_retirement = (std::min)(next_retirement, buffer.retire);
        }
      }
      if (next_retirement == UINT64_MAX) return;
    }

    arm(fence_.Get(), next_retirement, capacity_wait_, notify_, &notification_value_);
    // The callback rechecks the current slot before restoring the signal.
  }

  mutable std::shared_mutex mutex_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> display_;
  ComPtr<ID3D12CommandQueue> producer_;
  ComPtr<ID3D12GraphicsCommandList> commands_;
  ComPtr<ID3D12GraphicsCommandList> snapshot_commands_;
  ComPtr<ID3D12Fence> fence_;
  ComPtr<ID3D12Fence> handoff_fence_;
  struct OrderQueueUse {
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> retired;
    uint64_t value = 0;
    HRESULT signal_error = S_OK;

    void Seal(ID3D12CommandQueue* used) noexcept {
      queue = used;
      signal_error = queue->Signal(retired.Get(), ++value);
    }
  };
  ComPtr<ID3D12Fence> copy_order_fence_;
  OrderQueueUse copy_order_ingress_use_;
  OrderQueueUse copy_order_display_use_;
  std::array<Buffer, DXGI_MAX_SWAP_CHAIN_BUFFERS> buffers_;
  std::array<Snapshot, SNAPSHOT_CAPACITY> snapshots_;
  std::array<Copy, DXGI_MAX_SWAP_CHAIN_BUFFERS + 1> copies_;
  struct {
    Copy* copy = nullptr;
    UINT snapshot_index = UINT_MAX;
  } pending_presentation_;
  HANDLE capacity_ = nullptr;
  HANDLE notify_ = nullptr;
  HANDLE copy_ready_ = nullptr;
  HANDLE failed_ = nullptr;
  HANDLE snapshot_notify_ = nullptr;
  HANDLE snapshot_stopped_ = nullptr;
  PTP_WAIT capacity_wait_ = nullptr;
  PTP_WAIT snapshot_wait_ = nullptr;
  UINT current_ = 0;
  UINT buffer_count_ = 0;
  UINT copy_count_ = 0;
  UINT snapshot_count_ = 0;
  UINT maximum_latency_ = 0;
  uint64_t submitted_ = 0;
  uint64_t last_presentation_ = 0;
  uint64_t next_input_retire_ = 0;
  uint64_t handoff_submitted_ = 0;
  std::atomic_uint64_t allocation_bytes_ = 0;
  SnapshotRoomWatch snapshot_room_watch_;
  uint64_t notification_value_ = 0;
  uint64_t snapshot_notification_value_ = 0;
  bool stopping_ = false;
  HRESULT failure_ = S_OK;
  HRESULT signal_error_ = S_OK;
  HRESULT handoff_signal_error_ = S_OK;
};
}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
