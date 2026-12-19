/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <ratio>

#include "dynamic_fg_feedback.hpp"
#include "reflex_input.hpp"
#include "reflex_motion.hpp"
#include "standalone_vfg_window.hpp"
#include "streamline_game.hpp"

namespace renodx::addons::dlss5::temporal_backend::standalone_vfg {

// FE callbacks are serialized by the application's frontend. After intake,
// one consumer owns the physical chain, its history and all generated phases.
class AsyncWindow {
 public:
  explicit AsyncWindow(Window::ReadSettings settings) : output_(settings) {}
  ~AsyncWindow();

  HRESULT Initialize(ID3D12CommandQueue* producer, ID3D12CommandQueue* output, IDXGISwapChain4* chain,
                     DXGI_COLOR_SPACE_TYPE space, const wchar_t* sdk_directory, void (*run_worker)(Worker&) = nullptr,
                     ID3D12CommandQueue* meter_queue = nullptr, ID3D12Device* graphics_context_device = nullptr,
                     std::shared_ptr<standalone_xefg::streamline::Session> session = {});
  WindowResult Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt);
  HRESULT Present(UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept;
  HRESULT Drain() noexcept;
  void Disable() noexcept;
  void BeginResize() noexcept;
  WindowResult EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept;
  void Query(WindowStatusDx12* status, Window::StreamlineStatus* writer = nullptr) const noexcept;

 private:
  friend struct WindowPacingFixture;
  enum class State { FREE, STAGING, QUEUED, PRESENTING, RETIRING };
  struct Snapshot {
    ComPtr<ID3D12Resource> image;
    ComPtr<ID3D12Resource> source;
#if defined(NR_NEXUS_DEV_CONTROL)
    bool reused = false, from_retained = false;
#endif
  };
  struct RetainedSourceStorage {
    std::weak_ptr<const SourceTextures> readers;
    ComPtr<ID3D12Resource> base, gui;
  };
  struct ColorReference {
    ComPtr<ID3D12Resource> image;
    uint64_t epoch = 0, sequence = 0;
  };
  struct Slot {
    State state = State::FREE;
    WindowFrameDx12 frame;
    Settings source_settings;
    SourceRun run;
    bool received_uncapped = false;
    pacing::playout::SourceBudgetLease source_budget;
    Clock::time_point source_budget_due, arrival;
    uint64_t source_driver_clock = 0;
    Clock::duration intake_wait{}, prior_source_wait{};
    uint64_t arrival_qpc = 0;
    Snapshot base, scene, gui, media;
    ComPtr<ID3D12Resource> prior_color;
    ReflexMotionSample input_motion;
    uint64_t motion_pair = 0;
    bool motion_accepted = false;
    ComPtr<IUnknown> clean_borrow;
    ComPtr<ID3D12Fence> clean_producer;
    uint64_t clean_producer_value = 0;
    std::shared_ptr<SourceTextures> textures;
    Window::PreparedModel model;
    Window::QueuedBase queued_base;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    uint64_t copy_value = 0, early_scene_value = 0, read_value = 0;
    UINT sync = 0, flags = 0;
    bool base_closed = false, model_preparing = false;
    std::atomic_bool model_prepared{false};
    std::atomic_bool model_cancelled{false};
  };
  struct UnstagedBase {
    WindowFrameDx12 frame;
    ComPtr<ID3D12Resource> image;
    Clock::time_point arrival;
    uint64_t arrival_qpc = 0;
  };
  struct SourceCadence {
    Settings settings;
    SourceRun run;
    uint64_t driver_clock = 0;
    uint64_t epoch = 0, sequence = 0;
    Clock::time_point anchor;
  };
  struct SourceAttempt {
    uint64_t epoch = 0, sequence = 0, color_version = 0;
    SourceRun run;
    uint32_t fixed_multiplier = 0;
  };
  struct SourceFeedback {
    Settings settings;
    SourceRun run;
    uint64_t epoch = 0, sequence = 0;
    uint32_t empty_pairs = 0, productive_pairs = 0;
    bool suspended = false;
    uint64_t retried_driver_clock = 0;

    bool Observe(uint64_t generated, uint32_t multiplier, uint64_t driver_clock, UINT flags, bool stale_driver_cost) noexcept {
      constexpr uint32_t EMPTY_PAIRS_BEFORE_SUSPEND = 4;
      constexpr uint32_t PRODUCTIVE_PAIRS_BEFORE_RESUME = 2;
      const bool complete = generated >= multiplier - 1;
      const bool fixed_driver = driver_clock && multiplier > vfg::MIN_MULTIPLIER && !run.dynamic && !settings.dynamic.enabled
          && (flags & ~DXGI_PRESENT_ALLOW_TEARING) == 0;
      if (complete && fixed_driver && driver_clock == retried_driver_clock) retried_driver_clock = 0;
      if (!suspended) {
        empty_pairs = (generated == 0 ? empty_pairs + 1 : 0);
        suspended = empty_pairs >= EMPTY_PAIRS_BEFORE_SUSPEND;
        return false;
      }

      // The current B is already sealed. A disproved physical cost can give
      // later sources one ordinary warm-up on this driver clock. A partial
      // delivery may resume normal cadence, but cannot rearm that trial.
      const bool retry = generated == 0 && stale_driver_cost && fixed_driver && driver_clock != retried_driver_clock;
      if (retry) retried_driver_clock = driver_clock;
      productive_pairs = (generated != 0 ? productive_pairs + 1 : 0);
      if (retry || complete || productive_pairs >= PRODUCTIVE_PAIRS_BEFORE_RESUME) {
        suspended = false;
        empty_pairs = 0;
        productive_pairs = 0;
      }
      return retry;
    }
  };

  struct DynamicScope {
    uint64_t generation = 0, clock_epoch = 0, external_clock = 0, driver_limit_epoch = 0, source_epoch = 0, nr_workload = 0;
    uintptr_t display_monitor = 0;
    uint32_t model = 0, sync_interval = 0;
    bool allow_tearing = false, nr_edited = false, prefer_driver = false;
    dynamic_fg::Limits limits;
    bool operator==(const DynamicScope&) const = default;
  };
  struct DynamicState {
    dynamic_fg::Options options;
    std::optional<DynamicScope> scope;
    dynamic_fg::Controller controller;
    dynamic_fg::FeedbackWindow window;
    std::optional<dynamic_fg::Sample> last_window;
    std::array<std::array<dynamic_fg::Cost, dynamic_fg::MAX_MULTIPLIER + 1>, dynamic_fg::MAX_MULTIPLIER + 1> costs{};
    dynamic_fg::Cost conversion_cost;
    double transition_baseline_fps = 0.;
    Clock::time_point last_closed, last_physical, last_arrival, transition_begin;
    Clock::time_point sample_begin, measured_begin, measured_at;
    uint64_t intent = 0, applied_intent = 0, last_source = 0, window_serial = 0;
    uint32_t requested = 0, applied = 0, from = 0, transition_outputs = 0, refused = 0, refused_model = 0;
    uint32_t group_accepted_mask = 0, confirmed_external_limit = 0;
    VfgDynamicDeliveryState delivery = VfgDynamicDeliveryState::PREPARING;
    WindowResult preparation = WindowResult::DISABLED;
    dynamic_fg::Decision decision;
    dynamic_fg::Goal goal;
  };

  HRESULT WaitForFence(ID3D12Fence* fence, uint64_t value) const noexcept;
  HRESULT Copy(Snapshot& destination, ID3D12Resource* source, D3D12_RESOURCE_STATES state, Slot& slot) noexcept;
  HRESULT Execute(Slot& slot) noexcept;
  Slot* FreeSlot() noexcept;
  size_t Reclaim() noexcept;
  void DiscardStaged() noexcept;
  void UpdateSourceSurface(DXGI_COLOR_SPACE_TYPE space) noexcept;
  uint64_t SourceDriverClock(const Settings& settings, UINT sync, UINT flags) const noexcept {
    const auto token = output_.DriverClock(sync, flags);
    const auto fps = static_cast<uint32_t>(token);
    return fps && (!settings.output_fps || fps < settings.output_fps) ? token : 0;
  }
  bool SourceBudgetEligible(const Settings& settings, SourceRun run = {}) const noexcept;
  bool SourceBudgetAvailable(const Settings& settings, uint64_t epoch, SourceRun run = {}) const noexcept;
  SourceRun SelectSourceRun(const WindowFrameDx12& frame, const Settings& settings) noexcept;
  void StartDynamic(const dynamic_fg::Options& options, uint32_t start, uint32_t refused = 0, uint32_t model = 0) noexcept;
  void ObserveDynamic(const Slot& slot, const DynamicDelivery& delivery, const Settings& settings) noexcept;
  void PublishDynamicStatus(const Settings& settings) noexcept;
  void NotifySourceCadenceChange() noexcept {
    if (source_waiting_) {
      SetEvent(source_changed_.get());
    }
    wake_.notify_all();
  }
  void PrepareQueuedModels() noexcept;
  void CancelModelPreparation() noexcept;
  void Consume() noexcept;

  Window output_;
  sl_output::Session* session_ = nullptr;
  HWND input_window_ = nullptr;
  std::optional<WindowInput> input_;
  ColorReference prior_color_;

  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> producer_, physical_;
  IDXGISwapChain4* chain_ = nullptr;
  ComPtr<ID3D12Fence> copied_, displayed_reads_;
  static constexpr size_t SOURCE_SLOTS = 3;
  std::array<Slot, SOURCE_SLOTS> slots_;
  // This cache never reserves source/output slots or stalls either owner.
  std::array<RetainedSourceStorage, SOURCE_SLOTS> retained_storage_;
  bool reuse_source_storage_ = false;
  Slot* staged_ = nullptr;
  std::optional<UnstagedBase> unstaged_;
  Slot* queued_ = nullptr;
  Slot* presenting_ = nullptr;
  uint64_t copy_value_ = 0, read_value_ = 0, intake_count_ = 0;
  HRESULT transfer_error_ = S_OK;
  HRESULT resize_drain_ = S_OK;
  bool stop_ = false, reset_requested_ = false, model_reset_requested_ = false;
  std::atomic_bool draining_{false};
  std::atomic<const Window::QueuedBase*> queued_base_{nullptr};
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  SourceCadence source_cadence_;
  Clock::duration prior_source_wait_{};
  SourceFeedback source_feedback_;
  std::optional<SourceAttempt> source_attempt_;
  SourceRun previous_run_;
  // A physical receipt on this output can seed a new intent, not confirm it.
  Window::ClosedMode confirmed_mode_;
  DynamicState dynamic_;
  uint64_t next_dynamic_intent_ = 0, next_dynamic_window_ = 0;
  VfgDynamicStatusDxgi dynamic_status_;
  Surface source_surface_;
  VfgStatusDxgi source_status_;
  std::unique_ptr<void, decltype(&CloseHandle)> source_timer_{nullptr, &CloseHandle};
  std::unique_ptr<void, decltype(&CloseHandle)> source_changed_{nullptr, &CloseHandle};
  bool source_waiting_ = false;
  WindowStatusDx12 status_;
  Window::StreamlineStatus writer_status_;
  std::thread model_thread_, thread_;
};

inline HRESULT AsyncWindow::Initialize(ID3D12CommandQueue* producer, ID3D12CommandQueue* output, IDXGISwapChain4* chain,
                                       DXGI_COLOR_SPACE_TYPE space, const wchar_t* sdk_directory,
                                       void (*run_worker)(Worker&), ID3D12CommandQueue* meter_queue,
                                       ID3D12Device* graphics_context_device,
                                       std::shared_ptr<standalone_xefg::streamline::Session> session) {
  producer_ = producer;
  physical_ = output;
  chain_ = chain;
  auto result = producer_->GetDevice(IID_PPV_ARGS(&device_));
  if (FAILED(result)) return result;
  result = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copied_));
  if (FAILED(result)) return result;
  result = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&displayed_reads_));
  if (FAILED(result)) return result;
  for (auto& slot : slots_) {
    result = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator));
    if (FAILED(result)) return result;
    result = device_->CreateCommandList(producer_->GetDesc().NodeMask, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                        slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.commands));
    if (FAILED(result)) return result;
    MarkCameraNeutralCommandsDx12(slot.commands.Get());
    result = slot.commands->Close();
    if (FAILED(result)) return result;
  }
  ComPtr<ID3D12CommandQueue> model_queue;
  auto model_desc = producer->GetDesc();
  model_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
  device_->CreateCommandQueue(&model_desc, IID_PPV_ARGS(&model_queue));
  result = output_.Initialize(output, chain, space, sdk_directory, run_worker,
                              (model_queue != nullptr ? model_queue.Get() : producer), displayed_reads_.Get(), meter_queue,
                              graphics_context_device, session);
  if (FAILED(result)) return result;
  UpdateSourceSurface(space);
  source_timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_MODIFY_STATE | SYNCHRONIZE));
  if (source_timer_ != nullptr) {
    source_changed_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  }
  try {
    model_thread_ = std::thread([this] { PrepareQueuedModels(); });
    thread_ = std::thread([this] { Consume(); });
  } catch (...) {
    {
      std::scoped_lock lock(mutex_);
      stop_ = true;
      wake_.notify_all();
    }
    if (model_thread_.joinable()) model_thread_.join();
    return E_FAIL;
  }
  session_ = output_.AdoptStreamline();
  // A Streamline session owns its own input clock. Leave the game's native
  // Reflex route alone even when Nexus supplies the VFG color.
  if (session_ == nullptr && !sl_game::Lookup(sl_game::REFLEX)) {
    HWND window = nullptr;
    if (SUCCEEDED(chain_->GetHwnd(&window))) {
      input_window_ = window;
    }
  }
  if (output_.HasCopyPackQueue()) {
    // Missing optional private data leaves the frontend on its snapshot path.
    chain_->SetPrivateData(NVIDIA_VFG_DX11_CLEAN_BORROW, sizeof(NVIDIA_VFG_DX11_CLEAN_BORROW_VERSION),
                           &NVIDIA_VFG_DX11_CLEAN_BORROW_VERSION);
  }
  return S_OK;
}

inline HRESULT AsyncWindow::WaitForFence(ID3D12Fence* fence, uint64_t value) const noexcept {
  if (session_ != nullptr) return WaitForStreamlineRead(fence, value);
  const auto completed = fence->GetCompletedValue();
  if (completed == UINT64_MAX) return DXGI_ERROR_DEVICE_REMOVED;
  return completed >= value ? S_OK : fence->SetEventOnCompletion(value, nullptr);
}

inline HRESULT AsyncWindow::Copy(Snapshot& destination, ID3D12Resource* source, D3D12_RESOURCE_STATES state,
                                 Slot& slot) noexcept {
  auto description = source->GetDesc();
  description.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
  description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  if (destination.image != nullptr) {
    const auto current = destination.image->GetDesc();
    if (current.Width != description.Width || current.Height != description.Height || current.Format != description.Format
        || current.SampleDesc.Count != description.SampleDesc.Count || current.SampleDesc.Quality != description.SampleDesc.Quality
        || current.Dimension != description.Dimension || current.MipLevels != description.MipLevels
        || current.DepthOrArraySize != description.DepthOrArraySize) destination.image.Reset();
  }
  if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return E_INVALIDARG;
#if defined(NR_NEXUS_DEV_CONTROL)
  destination.reused = destination.image != nullptr;
#endif
  if (destination.image == nullptr) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    const auto result = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&destination.image));
    if (FAILED(result)) return result;
  }
  destination.source = source;
  const std::array before{Transition(source, state, D3D12_RESOURCE_STATE_COPY_SOURCE),
                         Transition(destination.image.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)};
  const std::array after{Transition(destination.image.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON),
                        Transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, state)};
  if (state == D3D12_RESOURCE_STATE_COPY_SOURCE) {
    slot.commands->ResourceBarrier(1, &before[1]);
    slot.commands->CopyResource(destination.image.Get(), source);
    slot.commands->ResourceBarrier(1, &after[0]);
  } else {
    slot.commands->ResourceBarrier(static_cast<UINT>(before.size()), before.data());
    slot.commands->CopyResource(destination.image.Get(), source);
    slot.commands->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
  }
  return S_OK;
}

inline HRESULT AsyncWindow::Execute(Slot& slot) noexcept {
  const auto closed = slot.commands->Close();
  if (FAILED(closed)) return closed;
  ID3D12CommandList* lists[]{slot.commands.Get()};
  producer_->ExecuteCommandLists(1, lists);
  const auto value = ++copy_value_;
  slot.copy_value = value;
  const auto result = producer_->Signal(copied_.Get(), value);
  if (FAILED(result)) {
    std::scoped_lock lock(mutex_);
    transfer_error_ = result;
  }
  return result;
}

inline AsyncWindow::Slot* AsyncWindow::FreeSlot() noexcept {
  // Prefer keeping the previous B for a color comparison. If it is the
  // only free slot, take it immediately and skip that comparison.
  Slot* fallback = nullptr;
  for (auto& slot : slots_) {
    if (slot.state != State::FREE) continue;
    if (!prior_color_.image || slot.base.image.Get() != prior_color_.image.Get()) return &slot;
    fallback = &slot;
  }
  return fallback;
}

inline size_t AsyncWindow::Reclaim() noexcept {
  const auto copied = copied_->GetCompletedValue();
  const auto read = displayed_reads_->GetCompletedValue();
  size_t outstanding = 0;
  for (auto& slot : slots_) {
    if (slot.state != State::RETIRING) {
      if (slot.state == State::QUEUED || slot.state == State::PRESENTING) ++outstanding;
      continue;
    }
    if (copied < slot.copy_value || read < slot.read_value || slot.model_preparing) {
      ++outstanding;
      continue;
    }
    slot.model = {};
#if defined(NR_NEXUS_DEV_CONTROL)
    slot.base.from_retained = slot.gui.from_retained = false;
#endif
    if (slot.textures.use_count() > 1) {
      // A source can still seed a new pair or supply its GUI. Keep that
      // immutable content even though its intake slot can accept another B.
      // Only these two textures belong to intake. An active reader retains the
      // immutable SourceTextures, including queued model copies and GUI reads.
      // Swap back an older, unborrowed pair rather than freeing and allocating
      // full-size GPU resources on every generated frame. Never cache a game texture.
      auto available = retained_storage_.end();
      if (reuse_source_storage_ && copied != UINT64_MAX && read != UINT64_MAX) {
        available = std::ranges::find_if(retained_storage_, [](const auto& storage) {
          return storage.readers.expired();
        });
      }
      if (available != retained_storage_.end()) {
        available->readers = slot.textures;
        available->base.Swap(slot.base.image);
        available->gui.Swap(slot.gui.image);
#if defined(NR_NEXUS_DEV_CONTROL)
        slot.base.from_retained = slot.base.image != nullptr;
        slot.gui.from_retained = slot.gui.image != nullptr;
#endif
      } else {
        slot.base.image.Reset();
        slot.gui.image.Reset();
      }
      slot.media.image.Reset();
      if (slot.clean_producer == nullptr) slot.scene.image.Reset();
    }
    if (slot.motion_accepted && copied != UINT64_MAX && read != UINT64_MAX) {
      if (const auto delta = slot.input_motion.Read()) {
        session_->host.ObserveInputMotion(slot.frame.source_epoch, slot.motion_pair, slot.frame.source_sequence,
                                          *delta, InputMotion::Metric::COLOR);
      }
    }
    slot.motion_accepted = false;
    slot.motion_pair = 0;
    slot.prior_color.Reset();
    slot.textures.reset();
    slot.base.source.Reset();
    slot.scene.source.Reset();
    slot.clean_borrow.Reset();
    slot.clean_producer.Reset();
    slot.clean_producer_value = 0;
    slot.gui.source.Reset();
    slot.media.source.Reset();
    slot.copy_value = 0;
    slot.early_scene_value = 0;
    slot.read_value = 0;
    slot.state = State::FREE;
  }
  return outstanding;
}

inline void AsyncWindow::DiscardStaged() noexcept {
  unstaged_.reset();
  if (staged_ == nullptr) return;
  staged_->state = State::RETIRING;
  staged_ = nullptr;
}

inline void AsyncWindow::UpdateSourceSurface(DXGI_COLOR_SPACE_TYPE space) noexcept {
  DXGI_SWAP_CHAIN_DESC1 desc{};
  source_surface_ = {};
  if (SUCCEEDED(chain_->GetDesc1(&desc))) {
    source_surface_ = {.width = desc.Width, .height = desc.Height, .format = desc.Format,
                       .space = space, .alpha = desc.AlphaMode};
  }
}

inline bool AsyncWindow::SourceBudgetEligible(const Settings& settings, SourceRun run) const noexcept {
  if (stop_ || reset_requested_ || draining_.load(std::memory_order_relaxed) || FAILED(transfer_error_)) return false;
  if (source_status_.model != settings.model || (!run.dynamic && source_status_.multiplier != run.Multiplier(settings))) return true;
  // Warm-up is eligible. Only a reported unusable backend withdraws this budget.
  return source_status_.availability == VfgAvailability::DISABLED
      || source_status_.availability == VfgAvailability::WARMING
      || source_status_.availability == VfgAvailability::READY;
}

inline bool AsyncWindow::SourceBudgetAvailable(const Settings& settings, uint64_t epoch, SourceRun run) const noexcept {
  if (source_feedback_.suspended && source_feedback_.epoch == epoch
      && source_feedback_.run.Multiplier(source_feedback_.settings) == run.Multiplier(settings)
      && SameSourceBudget(source_feedback_.settings, settings, run.multiplier != 0)) return false;
  return SourceBudgetEligible(settings, run);
}

inline SourceRun AsyncWindow::SelectSourceRun(const WindowFrameDx12& frame, const Settings& settings) noexcept {
  if (source_attempt_ && source_attempt_->epoch == frame.source_epoch && source_attempt_->sequence == frame.source_sequence
      && source_attempt_->color_version == frame.color_version) {
    // An attempt begun on the fixed path still belongs to that path when
    // the player selects Dynamic before its nonblocking retry succeeds.
    if (source_attempt_->run.multiplier == 0
        && (settings.dynamic.enabled || source_attempt_->fixed_multiplier != settings.multiplier)) {
      source_attempt_->run.multiplier = source_attempt_->fixed_multiplier;
    }
    return source_attempt_->run;
  }
  SourceRun run;
  if (settings.enabled && settings.dynamic.enabled && frame.enabled) {
    if (dynamic_.intent == 0 || dynamic_.options != settings.dynamic) {
      const auto start = (confirmed_mode_.model == settings.model && confirmed_mode_.multiplier != 0
                              ? confirmed_mode_.multiplier : settings.multiplier);
      // Changing T or Mmax does not restore resource-capability bits.
      const auto refused = (dynamic_.refused_model == settings.model ? dynamic_.refused : 0u);
      StartDynamic(settings.dynamic, start, refused, settings.model);
    }
    run = {.multiplier = dynamic_.requested, .dynamic = true, .intent = dynamic_.intent};
    if (frame.nr_edited && chain_ != nullptr) {
      VfgNrWorkloadDxgi nr;
      UINT size = sizeof(nr);
      if (chain_->GetPrivateData(NVIDIA_VFG_NR_WORKLOAD_DXGI, &size, &nr) == S_OK && size == sizeof(nr)
          && nr.source_epoch == frame.source_epoch && nr.source_sequence == frame.source_sequence
          && nr.color_version == frame.color_version) {
        run.nr_workload = nr.applied_size;
        run.nr_size_pending = nr.applied_size == 0;
      }
    }
  } else if (!settings.enabled || !settings.dynamic.enabled) {
    if (!settings.enabled) confirmed_mode_ = {};
    if (previous_run_.dynamic) run.multiplier = settings.multiplier;
    if (dynamic_.intent != 0) dynamic_ = {};
  }
  source_attempt_ = SourceAttempt{frame.source_epoch, frame.source_sequence, frame.color_version, run, settings.multiplier};
  return run;
}

inline WindowResult AsyncWindow::Prepare(const WindowFrameDx12& frame, WindowReceiptDx12* receipt) {
  *receipt = {.result = WindowResult::FAILED, .source_epoch = frame.source_epoch,
              .source_sequence = frame.source_sequence, .color_version = frame.color_version};
  if (frame.complete_base == nullptr) return WindowResult::FAILED;
  const auto arrival = Clock::now();
  uint64_t arrival_qpc = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (xefg_stage_timing::Enabled()) {
    arrival_qpc = xefg_stage_timing::Qpc();
  }
#endif
  {
    std::scoped_lock lock(mutex_);
    DiscardStaged();
    if (reuse_source_storage_ && !frame.enabled) retained_storage_ = {};
    reuse_source_storage_ = frame.enabled;
    Reclaim();
    if (FAILED(transfer_error_) || FAILED(device_->GetDeviceRemovedReason())) return receipt->result;
    auto* slot = FreeSlot();
    if (!slot) {
      // The frontend retains the closed B across retries. An early GUI
      // capture can retire before a slot opens, so keep the full-color route.
      unstaged_.emplace(UnstagedBase{.frame = frame, .image = frame.complete_base,
                                    .arrival = arrival, .arrival_qpc = arrival_qpc});
      auto& waiting = unstaged_->frame;
      waiting.final_color = frame.complete_base;
      waiting.ui = nullptr;
      waiting.media.interpolation_ui = nullptr;
      waiting.media.interpolation_ui_known = false;
      receipt->result = WindowResult::WARMING;
      return receipt->result;
    }
    staged_ = slot;
    staged_->state = State::STAGING;
  }
  auto& slot = *staged_;
  slot.arrival = arrival;
  slot.intake_wait = {};
  slot.base_closed = false;
  slot.arrival_qpc = arrival_qpc;
  slot.frame = frame;
  slot.frame.motion = nullptr;
  slot.frame.depth = nullptr;
  slot.frame.producer_fence = nullptr;
  slot.frame.producer_value = 0;
  slot.base.source = frame.complete_base;
  const auto distinct_scene = frame.enabled && frame.final_color != nullptr && frame.final_color != frame.complete_base;
  const auto copy_gui = frame.enabled ? frame.ui : nullptr;
  const auto copy_media = frame.enabled ? frame.media.interpolation_ui : nullptr;
  if (distinct_scene && copy_gui != nullptr && frame.premultiplied_ui && !frame.media.identified
      && frame.color_state == D3D12_RESOURCE_STATE_COMMON && frame.producer_fence != nullptr && frame.producer_value != 0) {
    UINT size = sizeof(IUnknown*);
    ComPtr<IUnknown> lease;
    if (SUCCEEDED(frame.final_color->GetPrivateData(NVIDIA_VFG_DX11_CLEAN_BORROW, &size, lease.GetAddressOf()))
        && size == sizeof(IUnknown*) && lease != nullptr) {
      slot.scene.source = frame.final_color;
      slot.clean_borrow = std::move(lease);
      slot.clean_producer = frame.producer_fence;
      slot.clean_producer_value = frame.producer_value;
    }
  }
  const bool snapshot_scene = distinct_scene && slot.clean_borrow == nullptr;
  if (snapshot_scene || copy_gui != nullptr || copy_media != nullptr) {
    const auto publish_read = [&] {
      receipt->first_read_fence = copied_.Get();
      receipt->first_read_value = slot.copy_value;
      receipt->first_color_read_submitted = true;
    };
    auto result = slot.allocator->Reset();
    if (SUCCEEDED(result)) result = slot.commands->Reset(slot.allocator.Get(), nullptr);
    if (FAILED(result)) {
      slot.frame.enabled = false;
      return receipt->result;
    }
    if (snapshot_scene) result = Copy(slot.scene, frame.final_color, frame.color_state, slot);
    if (SUCCEEDED(result) && snapshot_scene && copy_gui != nullptr && frame.premultiplied_ui && !frame.media.identified) {
      // Ordinary VFG reads only the scene. The next pair uses this GUI layer
      // after B, whose producer signal still follows both snapshot copies.
      result = Execute(slot);
      if (FAILED(result)) {
        slot.frame.enabled = false;
        return receipt->result;
      }
      slot.early_scene_value = slot.copy_value;
      // The scene was already submitted. Preserve its receipt if GUI staging fails.
      publish_read();
      result = slot.commands->Reset(slot.allocator.Get(), nullptr);
      if (FAILED(result)) {
        slot.frame.enabled = false;
        return receipt->result;
      }
    }
    if (SUCCEEDED(result) && copy_gui != nullptr) result = Copy(slot.gui, copy_gui, D3D12_RESOURCE_STATE_COMMON, slot);
    if (SUCCEEDED(result) && copy_media != nullptr) result = Copy(slot.media, copy_media, D3D12_RESOURCE_STATE_COMMON, slot);
    if (SUCCEEDED(result)) result = Execute(slot);
    else slot.commands->Close();
    if (FAILED(result)) {
      slot.frame.enabled = false;
      return receipt->result;
    }
    publish_read();
    if (snapshot_scene && slot.early_scene_value == 0) slot.early_scene_value = slot.copy_value;
  }
  slot.frame.final_color = (slot.clean_borrow != nullptr ? slot.scene.source.Get()
                                                        : distinct_scene ? slot.scene.image.Get() : nullptr);
  slot.frame.ui = copy_gui != nullptr ? slot.gui.image.Get() : nullptr;
  slot.frame.media.interpolation_ui = copy_media != nullptr ? slot.media.image.Get() : nullptr;
  slot.frame.color_state = D3D12_RESOURCE_STATE_COMMON;
  receipt->result = frame.enabled ? WindowResult::WARMING : WindowResult::DISABLED;
  return receipt->result;
}

inline HRESULT AsyncWindow::Present(UINT sync, UINT flags, WindowReceiptDx12* receipt) noexcept {
  if ((flags & DXGI_PRESENT_TEST) != 0) return output_.Test(sync, flags);
  if (receipt == nullptr) return E_INVALIDARG;
  std::unique_lock lock(mutex_);
  if (FAILED(transfer_error_)) return transfer_error_;
  if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) return removed;
  if (staged_ == nullptr && unstaged_) SelectSourceRun(unstaged_->frame, output_.OutputSettings());
  while (staged_ == nullptr && unstaged_) {
    Reclaim();
    if (auto* available = FreeSlot()) {
      available->state = State::STAGING;
      available->frame = unstaged_->frame;
      available->base.source = unstaged_->image;
      available->frame.final_color = nullptr;
      available->frame.color_state = D3D12_RESOURCE_STATE_COMMON;
      available->arrival = unstaged_->arrival;
      available->intake_wait = {};
      available->arrival_qpc = unstaged_->arrival_qpc;
      available->base_closed = false;
      staged_ = available;
      unstaged_.reset();
      break;
    }
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) return DXGI_ERROR_WAS_STILL_DRAWING;
    wake_.wait_for(lock, std::chrono::milliseconds(1));
    if (FAILED(transfer_error_)) return transfer_error_;
    if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) return removed;
  }
  if (staged_ == nullptr) return DXGI_ERROR_INVALID_CALL;
  auto& slot = *staged_;
  const auto intake_settings = output_.OutputSettings();
  const auto run = SelectSourceRun(slot.frame, intake_settings);
  // Leave Reflex's fallback interval to the display worker when this call
  // may return WAS_STILL_DRAWING. A rejected intake cannot own a new Sleep.
  auto* session = (slot.frame.enabled && intake_settings.enabled && (flags & DXGI_PRESENT_DO_NOT_WAIT) == 0
                   && slot.frame.source_epoch != 0 && slot.frame.source_sequence != 0
                       ? session_ : nullptr);
  if (!slot.base_closed) {
    const auto motion = session ? session->host.InputMotionRequest(slot.frame.source_epoch, slot.frame.source_sequence)
                                : InputMotion::Request{};
    if (motion.pair && !slot.frame.discontinuity && prior_color_.epoch == slot.frame.source_epoch
        && prior_color_.sequence + 1 == slot.frame.source_sequence) {
      slot.prior_color = std::move(prior_color_.image);
    }
    lock.unlock();
    if (session != nullptr) {
      session->BeginFrame(slot.frame.source_epoch, slot.frame.source_sequence, false);
      session->BeginSubmit(slot.frame.source_epoch, slot.frame.source_sequence);
    }
    // Bridge has now enqueued B's dependency even when the clean scene was
    // available during Prepare. Stage it while the preceding B can still be
    // on the worker, and retain this copy across a nonblocking intake retry.
    auto result = slot.copy_value == 0 ? slot.allocator->Reset() : S_OK;
    if (SUCCEEDED(result)) result = slot.commands->Reset(slot.allocator.Get(), nullptr);
    if (SUCCEEDED(result)) {
      result = Copy(slot.base, slot.base.source.Get(), D3D12_RESOURCE_STATE_COMMON, slot);
      // The previous snapshot was closed on this same queue. Take both
      // samples before handing off B, with no additional submit or wait.
      if (SUCCEEDED(result) && slot.prior_color
          && slot.input_motion.RecordColor(device_.Get(), slot.commands.Get(), slot.prior_color.Get(), slot.base.image.Get())) {
        slot.motion_pair = motion.pair;
      }
      if (SUCCEEDED(result)) result = Execute(slot);
      else slot.commands->Close();
    }
    lock.lock();
    if (FAILED(result)) {
      DiscardStaged();
      return result;
    }
    slot.base_closed = true;
    prior_color_ = motion.tracking ? ColorReference{slot.base.image, slot.frame.source_epoch, slot.frame.source_sequence}
                                   : ColorReference{};
  }
  receipt->first_read_fence = copied_.Get();
  receipt->first_read_value = slot.copy_value;
  const auto capacity = [&] {
    const auto outstanding = Reclaim();
    // Retain room for one producer turn while the preceding frame is
    // handled by the physical owner, including its resource read retirement.
    return queued_ == nullptr && outstanding < 2;
  };
  while (!capacity()) {
    if ((flags & DXGI_PRESENT_DO_NOT_WAIT) != 0) return DXGI_ERROR_WAS_STILL_DRAWING;
    if (FAILED(transfer_error_)) return transfer_error_;
    if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) return removed;
    // Charge only capacity wait during which the source is already copied.
    // Earlier GPU production still belongs to the real source interval.
    const auto before = Clock::now();
    const auto copied = copied_->GetCompletedValue();
    wake_.wait_for(lock, std::chrono::milliseconds(1));
    if (copied != UINT64_MAX && copied >= slot.copy_value) slot.intake_wait += Clock::now() - before;
  }
  if (FAILED(transfer_error_)) {
    DiscardStaged();
    return transfer_error_;
  }
  const auto settings = output_.OutputSettings();
  const auto driver_clock = SourceDriverClock(settings, sync, flags);
  const auto output_fps = driver_clock ? static_cast<uint32_t>(driver_clock) : settings.output_fps;
  const auto multiplier = run.Multiplier(settings);
  const auto source = SourceCadence{.settings = settings, .run = run, .driver_clock = driver_clock, .epoch = slot.frame.source_epoch,
                                    .sequence = slot.frame.source_sequence};
  // Without a usable media due time the existing media path only outputs B.
  const bool media_base_only = slot.frame.media.identified
      && (slot.frame.media.observed_timing || slot.frame.media.base_due_qpc <= 0);
  const bool budget_candidate = slot.frame.enabled && settings.enabled && output_fps != 0
      && multiplier >= vfg::MIN_MULTIPLIER && multiplier <= vfg::MAX_MULTIPLIER
      && source.epoch != 0 && source.sequence != 0 && !media_base_only
      && slot.frame.color_space == source_surface_.space && source_surface_.SupportsInterpolation();
  const bool limit_source = budget_candidate && SourceBudgetAvailable(settings, source.epoch, run);
  Clock::time_point deadline;
  Clock::duration period{};
  if (budget_candidate && SourceBudgetEligible(settings, run) && !slot.frame.discontinuity
      && source_cadence_.anchor != Clock::time_point{}
      && SameSourceBudget(source_cadence_.settings, settings, run.multiplier != 0 || source_cadence_.run.multiplier != 0)
      && source_cadence_.driver_clock == driver_clock && source_cadence_.epoch == source.epoch
      && source_cadence_.sequence == source.sequence - 1) {
    period = std::chrono::ceil<Clock::duration>(
        std::chrono::duration<double>(static_cast<double>(multiplier) / output_fps));
    deadline = source_cadence_.anchor + period;
  }
  const bool nonblocking = (flags & DXGI_PRESENT_DO_NOT_WAIT) != 0;
  if (nonblocking && limit_source && Clock::now() < deadline) {
    // Keep the copied B and its receipt for a retry. Only acceptance advances cadence.
    return DXGI_ERROR_WAS_STILL_DRAWING;
  }
  slot.frame.complete_base = slot.base.image.Get();
  if (!slot.frame.enabled || slot.frame.final_color == nullptr) slot.frame.final_color = slot.frame.complete_base;
  if (!slot.frame.enabled) {
    slot.frame.ui = nullptr;
    slot.frame.media.interpolation_ui = nullptr;
  }
  slot.frame.producer_fence = copied_.Get();
  slot.frame.producer_value = slot.early_scene_value != 0 && slot.frame.enabled ? slot.early_scene_value : slot.copy_value;
  if (slot.frame.enabled && slot.clean_borrow != nullptr) {
    slot.frame.producer_fence = slot.clean_producer.Get();
    slot.frame.producer_value = slot.clean_producer_value;
  }
  slot.received_uncapped = output_fps == 0;
  slot.source_settings = (budget_candidate ? settings : Settings{});
  slot.run = run;
  slot.prior_source_wait = prior_source_wait_;
  source_attempt_.reset();
  previous_run_ = run;
  const auto admission = ++intake_count_;
  slot.run.admission = admission;
  // The model worker may start after a UI change. Keep this source's CUDA intent.
  slot.run.fixed_two_at_admission = !run.dynamic && multiplier == vfg::MIN_MULTIPLIER;
  slot.source_budget_due = deadline;
  slot.source_driver_clock = driver_clock;
  // Withdrawal stops imposing a source wait. A source that already spent
  // the interval may still use the shared physical pacing route.
  const bool source_budgeted = !slot.frame.media.identified && SourceBudgetOffer(Clock::now(), deadline, limit_source);
  slot.source_budget.Publish(source_budgeted ? admission : 0);
  slot.sync = sync;
  slot.flags = flags;
  slot.model_prepared.store(false, std::memory_order_relaxed);
  slot.model_cancelled.store(false, std::memory_order_relaxed);
  slot.queued_base = {.value = slot.copy_value, .epoch = slot.frame.source_epoch,
                      .sequence = slot.frame.source_sequence, .arrival = slot.arrival,
                      .accepted = Clock::now(),
                      .model = &slot.model, .model_ready = &slot.model_prepared};
  slot.state = State::QUEUED;
  queued_ = std::exchange(staged_, nullptr);
  if (presenting_ != nullptr && (slot.frame.discontinuity || presenting_->frame.source_epoch != source.epoch)) {
    presenting_->source_budget.Publish(0);
  }
  queued_base_.store(&slot.queued_base, std::memory_order_release);
  output_.NotifySourceAccepted();
  receipt->backend_sequence = admission;
  receipt->result = slot.frame.enabled ? WindowResult::WARMING : WindowResult::DISABLED;
  receipt->generation_scheduled = false;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (slot.arrival_qpc != 0) {
    const bool borrowed_clean = slot.frame.enabled && slot.clean_borrow != nullptr;
    TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneVfgIntake", TraceLoggingLevel(5),
                      TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_), "PhysicalSwapChain"),
                      TraceLoggingUInt64(slot.arrival_qpc, "SourceArrivalQpc"),
                      TraceLoggingUInt64(slot.frame.source_epoch, "SourceEpoch"),
                      TraceLoggingUInt64(slot.frame.source_sequence, "SourceSequence"),
                      TraceLoggingUInt64(slot.frame.color_version, "ColorVersion"),
                      TraceLoggingUInt64(xefg_stage_timing::Qpc(), "IntakeQpc"),
                      TraceLoggingUInt64(slot.copy_value, "SnapshotFenceValue"),
                      TraceLoggingBool(slot.base.reused, "ReusedBaseStorage"),
                      TraceLoggingBool(slot.frame.ui != nullptr && slot.gui.reused, "ReusedGuiStorage"),
                      TraceLoggingUInt32((slot.base.reused && slot.base.from_retained ? 1u : 0u)
                                         | (slot.frame.ui != nullptr && slot.gui.reused && slot.gui.from_retained ? 2u : 0u),
                                         "UsedRetainedStorageMask"),
                      TraceLoggingBool(borrowed_clean, "BorrowedClean"),
                      TraceLoggingUInt64(borrowed_clean ? reinterpret_cast<uintptr_t>(slot.clean_producer.Get()) : 0,
                                         "BorrowedCleanProducerFence"),
                      TraceLoggingUInt64(borrowed_clean ? slot.clean_producer_value : 0, "BorrowedCleanProducerValue"),
                      TraceLoggingUInt32(source_budgeted ? output_fps : 0u, "SourceBudgetOutputFps"),
                      TraceLoggingUInt32(source_budgeted ? multiplier : 0u, "SourceBudgetMultiplier"),
                      TraceLoggingUInt32(multiplier, "PlanMultiplier"), TraceLoggingBool(run.dynamic, "Dynamic"),
                      TraceLoggingUInt64(admission, "AdmissionId"));
  }
#endif
  source_cadence_ = (budget_candidate ? source : SourceCadence{});
  wake_.notify_all();
  if (session != nullptr) {
    // Start the next simulation before the application samples input. The
    // display worker may be submitting this group while Reflex sleeps.
    lock.unlock();
    if (source.sequence != UINT64_MAX) session->BeginFrame(source.epoch, source.sequence + 1);
    return S_OK;
  }
  // B is already accepted. Observe only the producer's existing source
  // budget, never the physical worker or a nonblocking admission retry.
  using Stage = WindowInput::Stage;
  const bool pace_input = input_window_ && source_budgeted && limit_source && !nonblocking && source.sequence != UINT64_MAX;
  if (input_) {
    if (pace_input) {
      input_->Advance(Stage::SUBMIT, source.epoch, source.sequence, false);
    } else {
      input_->Cancel();
    }
  }
  Clock::time_point source_wait_began;
  if (!nonblocking && limit_source && deadline != Clock::time_point{}) {
    // The B is already owned by the backend. Time since the previous return
    // includes rendering and any intake backpressure, while physical playout
    // can use the remainder of this period concurrently.
    while (SourceBudgetAvailable(settings, source.epoch, run)
           && source_cadence_.epoch == source.epoch && source_cadence_.sequence == source.sequence
           && SourceDriverClock(settings, sync, flags) == driver_clock
           && SameSourceBudget(settings, output_.OutputSettings(), run.multiplier != 0)) {
      const auto now = Clock::now();
      if (now >= deadline) break;
      if (source_wait_began == Clock::time_point{}) {
        source_wait_began = now;
        if (pace_input) {
          if (!input_) {
            input_.emplace().Attach(input_window_, 0, WindowInput::Schedule::SOURCE_LIMITER);
          }
          input_->Advance(Stage::SLEEP, source.epoch, source.sequence + 1, true);
        }
      }
      // Settings are read from atomics and have no event of their own.
      const auto recheck = std::min(deadline, now + std::chrono::milliseconds(16));
      const auto ticks = std::chrono::ceil<std::chrono::duration<int64_t, std::ratio<1, 10000000>>>(recheck - now);
      LARGE_INTEGER due{};
      due.QuadPart = -ticks.count();
      if (source_changed_ != nullptr && SetWaitableTimer(source_timer_.get(), &due, 0, nullptr, nullptr, FALSE)) {
        const HANDLE events[]{source_changed_.get(), source_timer_.get()};
        source_waiting_ = true;
        lock.unlock();
        const auto result = WaitForMultipleObjects(2, events, FALSE, INFINITE);
        lock.lock();
        source_waiting_ = false;
        if (result != WAIT_FAILED) continue;
      }
      wake_.wait_until(lock, recheck);
    }
  }
  if (source_budgeted && (Clock::now() < deadline || !SourceBudgetEligible(settings, run)
      || SourceDriverClock(settings, sync, flags) != driver_clock
      || source_cadence_.epoch != source.epoch || source_cadence_.sequence != source.sequence
      || !SameSourceBudget(settings, output_.OutputSettings(), run.multiplier != 0))) {
    if (slot.source_budget.Revoke(admission)) output_.NotifySourceAccepted();
  }
  if (budget_candidate && source_cadence_.epoch == source.epoch && source_cadence_.sequence == source.sequence) {
    source_cadence_.anchor = SourcePeriodAnchor(deadline, Clock::now(), period, source_wait_began != Clock::time_point{});
  }
  if (run.dynamic) {
    // The following source can bound the observed wait within its interval;
    // outstanding GPU work may still overlap it.
    prior_source_wait_ = slot.intake_wait;
    if (source_wait_began != Clock::time_point{}) prior_source_wait_ += Clock::now() - source_wait_began;
  }
  if (pace_input && input_) {
    if (source_wait_began != Clock::time_point{} && slot.source_budget.Active(admission)) {
      // A source budget has no SL token and produces no PCL markers.
      input_->OnWake(source.epoch, source.sequence + 1, 0, source_wait_began, Clock::now());
    } else {
      input_->Cancel();
    }
  }
  return S_OK;
}

inline void AsyncWindow::PrepareQueuedModels() noexcept {
  SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG Model Input");
  std::unique_lock lock(mutex_);
  const auto next = [&]() -> Slot* {
    Slot* oldest = nullptr;
    const auto consider = [&](Slot* slot) {
      if (slot != nullptr && !slot->model_prepared && !slot->model_cancelled
          && (oldest == nullptr || slot->copy_value < oldest->copy_value)) oldest = slot;
    };
    consider(presenting_);
    consider(queued_);
    return oldest;
  };
  for (;;) {
    wake_.wait(lock, [&] { return stop_ || model_reset_requested_ || next() != nullptr; });
    if (stop_) return;
    if (model_reset_requested_) {
      lock.unlock();
      output_.DisableModel();
      lock.lock();
      model_reset_requested_ = false;
      wake_.notify_all();
      continue;
    }

    auto& slot = *next();
    // Consume can deliver a cancelled source as B-only while this thread
    // still reads the immutable packet. Reclaim waits for that borrow.
    slot.model_preparing = true;
    auto clean_borrow = std::move(slot.clean_borrow);
    lock.unlock();
    output_.ReclaimModelCopies();
    std::shared_ptr<SourceTextures> textures;
    Window::PreparedModel model;
    try {
      if (!slot.model_cancelled.load(std::memory_order_acquire)) {
        if (slot.frame.enabled) {
          textures = std::make_shared<SourceTextures>(SourceTextures{
              .complete_base = slot.base.image, .clean = slot.frame.final_color, .ui = slot.frame.ui,
              .media_ui = slot.frame.media.interpolation_ui, .producer = copied_,
              .full_value = slot.copy_value, .clean_value = slot.frame.producer_value,
              .clean_producer = slot.clean_producer,
          });
        }
        model = output_.PrepareModel(slot.frame, textures, &slot.model_cancelled, std::move(clean_borrow), slot.run);
      }
    } catch (...) {
      model.result = WindowResult::FAILED;
    }
    lock.lock();
    if (slot.model_cancelled.load(std::memory_order_acquire)) output_.CloseModelOutput(model);
    slot.textures = std::move(textures);
    slot.model = std::move(model);
    slot.model_preparing = false;
    slot.model_prepared.store(true, std::memory_order_release);
    output_.NotifySourceAccepted();
    wake_.notify_all();
  }
}

inline void AsyncWindow::StartDynamic(const dynamic_fg::Options& options, uint32_t start, uint32_t refused, uint32_t model) noexcept {
  const bool retain_two = dynamic_.requested == vfg::MIN_MULTIPLIER
      && dynamic_.controller.Active() == vfg::MIN_MULTIPLIER && (refused & (1u << vfg::MIN_MULTIPLIER)) != 0;
  dynamic_ = {};
  dynamic_.options = options;
  dynamic_.refused = refused;
  dynamic_.refused_model = model;
  prior_source_wait_ = {};
  const auto highest = std::clamp(options.maximum, vfg::MIN_MULTIPLIER, vfg::MAX_MULTIPLIER);
  const auto range = (1u << (highest + 1)) - (1u << dynamic_fg::MIN_MULTIPLIER);
  dynamic_.controller.Reset(retain_two ? vfg::MIN_MULTIPLIER : start, range & ~refused, retain_two);
  dynamic_.intent = ++next_dynamic_intent_;
  dynamic_.requested = dynamic_.controller.Desired();
  dynamic_.decision = {dynamic_.requested, dynamic_fg::Action::INITIAL};
}

inline void AsyncWindow::ObserveDynamic(const Slot& slot, const DynamicDelivery& delivery, const Settings& settings) noexcept {
  auto& state = dynamic_;
  const auto& run = delivery.run;
  if (!delivery.usable || !settings.dynamic.enabled || state.options != settings.dynamic || !run.dynamic
      || run.intent == 0 || run.intent != state.intent || run.admission == 0 || run.admission != slot.run.admission
      || run.multiplier != state.requested || run.multiplier < vfg::MIN_MULTIPLIER
      || delivery.source_epoch != slot.frame.source_epoch || delivery.source_sequence != slot.frame.source_sequence) return;

  DynamicScope scope{.generation = delivery.generation, .clock_epoch = delivery.clock_epoch,
      .external_clock = delivery.external_clock, .driver_limit_epoch = delivery.driver_limit_epoch,
      .source_epoch = delivery.source_epoch,
      .nr_workload = (run.nr_workload != 0 ? run.nr_workload
                      : delivery.nr_edited && state.scope ? state.scope->nr_workload : 0),
      .display_monitor = delivery.display_monitor, .model = delivery.model, .sync_interval = delivery.sync_interval,
      .allow_tearing = delivery.allow_tearing, .nr_edited = delivery.nr_edited, .prefer_driver = delivery.prefer_driver,
      .limits = delivery.limits};
  const auto returned = delivery.completed;
  if (returned == Clock::time_point{} || returned <= state.last_closed) return;
  const bool base_accepted = (delivery.accepted & 1u) != 0;
  const bool mode_delivered = base_accepted && (run.multiplier == 2
      ? (delivery.accepted & 2u) != 0 : (delivery.accepted & ~1u) != 0);
  if (mode_delivered) {
    confirmed_mode_ = {.multiplier = run.multiplier, .model = delivery.model};
  }
  const auto goal = dynamic_fg::ResolveGoal(state.options, delivery.limits);
  const bool missing_vrr = delivery.display_observation_missing && state.scope && scope.display_monitor != 0
      && state.scope->display_monitor == scope.display_monitor && state.scope->generation == scope.generation
      && state.scope->source_epoch == scope.source_epoch && state.scope->sync_interval == scope.sync_interval
      && state.scope->allow_tearing == scope.allow_tearing && state.scope->limits.refresh_hz == scope.limits.refresh_hz
      && state.scope->limits.display == dynamic_fg::DisplayMode::VRR
      && (scope.limits.display == dynamic_fg::DisplayMode::TEARING || scope.limits.display == dynamic_fg::DisplayMode::UNKNOWN);
  // A failed query on the same foreground route is not a confirmed VRR exit.
  // Keep its identity for the trial, while publishing the current fallback target.
  if (missing_vrr) {
    scope.limits.display = dynamic_fg::DisplayMode::VRR;
  }
  if (state.scope && *state.scope != scope) {
    auto with_new_clock = *state.scope;
    with_new_clock.clock_epoch = scope.clock_epoch;
    with_new_clock.external_clock = scope.external_clock;
    with_new_clock.limits.external_output = scope.limits.external_output;
    // A zero profile hint can also mean the profile could not be read.
    const bool same_external_limit = (scope.limits.external_output != 0
        ? scope.limits.external_output == state.confirmed_external_limit
        : state.confirmed_external_limit == 0 || delivery.driver_limit_hint == 0
            || delivery.driver_limit_hint == state.confirmed_external_limit);
    if (scope.display_monitor != 0 && with_new_clock == scope && same_external_limit) {
      // The public target can temporarily come from the display reference.
      // That fallback is not a new hard constraint or proof the trial won.
      state.window.Reset();
      state.last_window.reset();
      state.last_source = 0;
      state.controller.InvalidateSamples();
    } else {
      const bool same_generation = state.scope->generation == scope.generation && state.scope->source_epoch == scope.source_epoch;
      const auto prior_intent = state.intent;
      const auto start = (mode_delivered || state.applied == 0 ? run.multiplier : state.applied);
      StartDynamic(settings.dynamic, start, delivery.refused_multipliers, delivery.model);
      if (!same_generation || state.requested != run.multiplier) {
        state.scope = scope;
        state.confirmed_external_limit = scope.limits.external_output;
        return;
      }
      // A sizing or timing change invalidates comparisons, not the actual
      // I and B that just closed under the unchanged source intent.
      state.intent = prior_intent;
    }
  }
  state.scope = scope;
  if (scope.limits.external_output != 0) {
    state.confirmed_external_limit = scope.limits.external_output;
  }
  state.goal = goal;
  const bool external_unknown = scope.limits.external_output == 0 && state.confirmed_external_limit != 0;
  auto comparison_goal = goal;
  if (external_unknown || missing_vrr) {
    auto previous_limits = scope.limits;
    if (external_unknown) {
      previous_limits.external_output = state.confirmed_external_limit;
    }
    comparison_goal = dynamic_fg::ResolveGoal(state.options, previous_limits);
  }
  state.group_accepted_mask = delivery.accepted;
  state.preparation = delivery.preparation;
  if (mode_delivered) {
    state.delivery = VfgDynamicDeliveryState::CONFIRMED;
  } else if (!base_accepted || (delivery.refused_multipliers & (1u << run.multiplier)) != 0
             || delivery.preparation == WindowResult::FAILED || delivery.preparation == WindowResult::INVALID_INPUT
             || delivery.preparation == WindowResult::HOST_GUI_FAILED) {
    state.delivery = VfgDynamicDeliveryState::UNAVAILABLE;
  } else if (delivery.preparation == WindowResult::WARMING || delivery.preparation == WindowResult::EXTERNAL_PENDING) {
    state.delivery = VfgDynamicDeliveryState::PREPARING;
  } else {
    state.delivery = VfgDynamicDeliveryState::BASE_ONLY;
  }
  const auto issued = [&](dynamic_fg::Decision decision) {
    state.decision = decision;
    if (decision.multiplier == state.requested) return;
    state.from = state.applied;
    state.transition_baseline_fps = (state.last_window && state.last_window->Valid()
                                         && state.last_window->multiplier == state.from ? state.last_window->Fps() : 0.);
    state.requested = decision.multiplier;
    state.intent = ++next_dynamic_intent_;
    state.group_accepted_mask = 0;
    state.delivery = VfgDynamicDeliveryState::PREPARING;
    state.preparation = WindowResult::DISABLED;
    state.transition_begin = {};
    state.transition_outputs = 0;
    state.conversion_cost = {};
    state.window.Reset();
  };
  const auto new_refusals = delivery.refused_multipliers & ~state.refused;
  if (new_refusals != 0) {
    state.refused |= new_refusals;
    state.refused_model = delivery.model;
    for (uint32_t mode = vfg::MIN_MULTIPLIER; mode <= vfg::MAX_MULTIPLIER; ++mode) {
      if ((new_refusals & (1u << mode)) != 0) state.controller.Refused(mode);
    }
    if (state.controller.Desired() != state.requested) {
      // The failed mode may already have delivered a real I. A B-only failure
      // instead leaves the last confirmed multiplier alone until a new turn.
      if (mode_delivered) {
        state.applied = run.multiplier;
        state.applied_intent = run.intent;
      }
      issued({state.controller.Desired(), dynamic_fg::Action::REFUSED});
      return;
    }
  }
  const auto count = static_cast<uint32_t>(std::popcount(delivery.accepted));
  if (state.applied_intent != run.intent || state.applied != run.multiplier) {
    if (state.transition_begin == Clock::time_point{}) state.transition_begin = slot.queued_base.accepted;
    const auto elapsed = std::max(0., Milliseconds(returned - state.transition_begin)) / 1000.;
    if (!mode_delivered) {
      // These B-only turns belong to an attempted transition, not the
      // steady-state delivery of the requested multiplier.
      state.transition_outputs += count;
      issued(state.controller.Observe({.multiplier = state.applied != 0 ? state.applied : run.multiplier,
                                       .seconds = elapsed, .request_unapplied = true},
                                      comparison_goal, state.costs[state.from][run.multiplier]));
      return;
    }
    if (state.from != 0 && state.from != run.multiplier && state.transition_baseline_fps > 0.) {
      state.conversion_cost = {.recovery_seconds = elapsed,
          .changes_lost = std::max(0., state.transition_baseline_fps * elapsed - state.transition_outputs - count)};
      state.costs[state.from][run.multiplier] = state.conversion_cost;
    }
    state.applied = run.multiplier;
    state.applied_intent = run.intent;
    state.last_window.reset();
    state.window.Reset();
    state.last_closed = state.last_physical = returned;
    state.last_arrival = delivery.arrival;
    state.last_source = delivery.source_sequence;
    return;
  }
  // Mixed clock epochs and an unknown current NR size are not comparable.
  // Neither invalidates the physical application receipt above.
  bool comparable = !run.nr_size_pending;
  for (uint32_t phase = 1; phase < run.multiplier; ++phase) {
    if ((delivery.accepted & (1u << phase)) != 0
        && (delivery.pictures[phase].clock_epoch != scope.clock_epoch
            || delivery.pictures[phase].external_clock != scope.external_clock)) {
      comparable = false;
      break;
    }
  }
  if (!comparable) {
    state.window.Reset();
    state.last_window.reset();
    state.last_source = 0;
    return;
  }

  const auto previous = state.last_closed;
  const auto previous_arrival = state.last_arrival;
  const auto previous_source = state.last_source;
  state.last_closed = returned;
  state.last_arrival = delivery.arrival;
  state.last_source = delivery.source_sequence;
  if (previous_source + 1 != delivery.source_sequence || delivery.arrival <= previous_arrival) {
    state.window.Reset();
    if (base_accepted) state.last_physical = returned;
    return;
  }
  std::array<double, vfg::MAX_MULTIPLIER> gaps{};
  size_t gaps_count = 0;
  auto before = state.last_physical;
  const auto add = [&](Clock::time_point after) {
    if (after >= before) gaps[gaps_count++] = Milliseconds(after - before);
    before = after;
  };
  uint32_t pacing = 0;
  for (uint32_t phase = 1; phase < run.multiplier; ++phase) {
    if ((delivery.accepted & (1u << phase)) == 0) continue;
    const auto& picture = delivery.pictures[phase];
    add(picture.returned);
    pacing |= 1u << static_cast<unsigned>(picture.pacing);
  }
  if (base_accepted) add(delivery.pictures[0].returned);
  state.last_physical = before;
  if (state.window.Empty()) state.sample_begin = previous;
  if (auto feedback = state.window.Record(
          {.elapsed_ms = Milliseconds(returned - previous), .source_interval_ms = Milliseconds(delivery.arrival - previous_arrival),
           .source_wait_ms = Milliseconds(slot.prior_source_wait),
           .base_age_ms = Milliseconds(returned - delivery.arrival), .gaps_ms = {gaps.data(), gaps_count},
           .accepted_mask = delivery.accepted, .readable_mask = delivery.gpu_readable, .missing_base = base_accepted ? 0u : 1u,
           .pacing_mask = pacing},
          run.multiplier, dynamic_fg::Evidence::PHYSICAL)) {
    if (external_unknown || missing_vrr) {
      // A whole interval without this display or bound can close a trial
      // without evidence, but cannot score it or train a new move.
      feedback->comparable = false;
      state.last_window.reset();
      issued(state.controller.Observe(*feedback, comparison_goal, state.conversion_cost, &state.costs[run.multiplier]));
      return;
    }
    // Mixed ownership changes which scores can be compared, not which
    // changes already failed at this target and workload.
    if (state.last_window && state.last_window->multiplier == run.multiplier && feedback->pacing_mask != 0
        && state.last_window->pacing_mask != 0 && state.last_window->pacing_mask != feedback->pacing_mask) {
      state.controller.InvalidateSamples();
    }
    state.last_window = feedback;
    state.measured_begin = state.sample_begin;
    state.measured_at = returned;
    state.window_serial = ++next_dynamic_window_;
    // The pure controller keeps the trial state. Use the measured switch
    // cost for its first comparable result, then price new neighbor moves.
    issued(state.controller.Observe(*feedback, state.goal, state.conversion_cost, &state.costs[run.multiplier]));
    state.conversion_cost = {};
  }
}

inline void AsyncWindow::PublishDynamicStatus(const Settings& settings) noexcept {
  VfgDynamicStatusDxgi status;
  const auto& state = dynamic_;
  if (settings.dynamic.enabled && settings.enabled && state.intent != 0) {
    status = {.generation = state.scope ? state.scope->generation : 0, .intent = state.intent,
              .desired = state.requested,
              .applied = (state.applied_intent == state.intent && state.delivery == VfgDynamicDeliveryState::CONFIRMED
                                  && state.applied == state.requested
                              ? state.applied : 0),
              .maximum = state.options.maximum,
              .target_fps = state.options.target_fps, .nexus_limit = state.scope ? state.scope->limits.nexus_output : 0,
              .driver_limit = state.scope ? state.scope->limits.external_output : 0,
              .goal = state.goal.effective, .target = state.goal.requested,
              .target_source = static_cast<uint32_t>(state.goal.source),
              .last_confirmed = (confirmed_mode_.model == settings.model ? confirmed_mode_.multiplier : 0),
              .group_accepted_mask = state.group_accepted_mask,
              .delivery = state.delivery, .preparation = state.preparation,
              .allocation_refused = (state.refused & (1u << state.requested)) != 0,
              .driver_limit_configured = output_.OutputLinkEvidence().driver_configured};
    if (state.scope && state.scope->limits.display == dynamic_fg::DisplayMode::FIXED_FULL_SCAN) {
      status.full_refresh_capacity = state.scope->limits.refresh_hz;
    }
    if (state.applied_intent == state.intent && state.last_window
        && state.last_window->multiplier == state.applied && state.applied == state.requested) {
      const auto& sample = *state.last_window;
      status.window_serial = state.window_serial;
      status.end_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(state.measured_at.time_since_epoch()).count();
      status.begin_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(state.measured_begin.time_since_epoch()).count();
      status.split_fps[0] = sample.left_fps;
      status.split_fps[1] = sample.right_fps;
      status.accepted_fps = sample.Fps();
      status.source_fps = sample.source_fps;
      if (sample.accepted_phases[0] > 0 && sample.missing_base == 0) {
        status.accepted_multiplier = sample.shown / sample.accepted_phases[0];
      }
      status.proxy_error = sample.Error();
      status.rate_comparable = sample.Valid();
    }
  }
  if (status != dynamic_status_ && SUCCEEDED(chain_->SetPrivateData(NVIDIA_VFG_DYNAMIC_STATUS_DXGI, sizeof(status), &status))) {
    dynamic_status_ = status;
  }
}

inline void AsyncWindow::CancelModelPreparation() noexcept {
  if (input_) {
    input_->Cancel();
  }
  model_reset_requested_ = true;
  source_attempt_.reset();
  previous_run_ = {};
  prior_source_wait_ = {};
  if (dynamic_.intent != 0) dynamic_ = {};
  if (dynamic_status_.intent != 0) PublishDynamicStatus(output_.OutputSettings());
  source_cadence_ = {};
  source_feedback_ = {.retried_driver_clock = source_feedback_.retried_driver_clock};
  source_status_ = {};
  if (presenting_ != nullptr) presenting_->source_budget.Publish(0);
  if (queued_ != nullptr) queued_->source_budget.Publish(0);
  output_.CancelPreparedInterpolation(presenting_ != nullptr ? &presenting_->model_cancelled : nullptr,
                                      queued_ != nullptr ? &queued_->model_cancelled : nullptr);
  NotifySourceCadenceChange();
}

inline void AsyncWindow::Consume() noexcept {
  SetThreadDescription(GetCurrentThread(), L"" NR_NEXUS_NAME L" NVIDIA VFG Present");
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, [&] { return queued_ != nullptr || reset_requested_ || stop_; });
    if (queued_ == nullptr && stop_) return;
    if (reset_requested_) {
      reset_requested_ = false;
      // Discard the source attempt while the same window still owns the
      // physical chain. BeginResize and destruction release the output.
      output_.Disable(Window::ResetScope::SOURCE);
      if (session_) output_.Query(&status_, &writer_status_);
      if (dynamic_status_.intent != 0) PublishDynamicStatus(output_.OutputSettings());
    }
    if (queued_ == nullptr) continue;
    auto& slot = *std::exchange(queued_, nullptr);
    const Window::Backpressure backpressure{copied_.Get(), queued_base_, draining_, slot.model_cancelled,
                                           slot.source_settings, slot.source_budget, slot.source_budget.Current(),
                                           slot.source_driver_clock, slot.queued_base.accepted < slot.source_budget_due,
                                           slot.run, slot.frame.source_epoch, slot.frame.source_sequence};
    queued_base_.store(nullptr, std::memory_order_release);
    presenting_ = &slot;
    slot.state = State::PRESENTING;
    wake_.notify_all();
    wake_.wait(lock, [&] { return slot.model_prepared || slot.model_cancelled.load(std::memory_order_acquire); });
    auto frame = slot.frame;
    if (slot.model_cancelled.load(std::memory_order_acquire)) frame.enabled = false;
    const auto model = (slot.model_prepared ? slot.model : Window::PreparedModel{});
    const auto generated_before = status_.generated_callbacks;
    lock.unlock();
    HRESULT result = S_OK;
    bool prepared = false;
    WindowReceiptDx12 receipt;
    for (;;) {
      if (const auto removed = device_->GetDeviceRemovedReason(); FAILED(removed)) {
        result = removed;
        break;
      }
      try {
        if (!prepared) {
          output_.Prepare(frame, &receipt, slot.arrival, slot.arrival_qpc, copied_.Get(), slot.copy_value,
                          &model, slot.intake_wait, slot.received_uncapped, slot.run);
          prepared = true;
        }
        if (prepared) {
          if (draining_.load(std::memory_order_acquire)) output_.CancelPreparedInterpolation();
          // Intake already honored the application's DO_NOT_WAIT. The
          // accepted B still belongs to this owner during a resize or handoff.
          bool base_attempted = false;
          result = output_.Present(slot.sync, slot.flags & ~DXGI_PRESENT_DO_NOT_WAIT, &receipt, &base_attempted, &backpressure);
          if (base_attempted && result != DXGI_ERROR_WAS_STILL_DRAWING) break;
          // A failed SL handoff can close this group before its physical
          // call. Never retry a closed B or report it as an attempted flip.
          if (session_ != nullptr && FAILED(result) && !output_.HasPendingBase()) break;
        }
      } catch (...) {
        result = E_FAIL;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    output_.CloseModelOutput(model);
    uint64_t value = 0;
    const auto sealed = output_.SignalDisplayTail(&value);
    auto delivery = output_.TakeDynamicDelivery();
    lock.lock();
    read_value_ = value;
    slot.read_value = value;
    slot.state = State::RETIRING;
    presenting_ = nullptr;
    if (FAILED(sealed)) transfer_error_ = sealed;
    output_.Query(&status_, session_ ? &writer_status_ : nullptr);
    status_.last_present_result = result;
    slot.motion_accepted = slot.motion_pair && result == S_OK && SUCCEEDED(sealed)
        && status_.last_source_epoch == frame.source_epoch && status_.last_source_sequence == frame.source_sequence
        && status_.generated_callbacks > generated_before;
    const auto settings = output_.OutputSettings();
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto prior_intent = dynamic_.intent;
    const auto prior_window = dynamic_.window_serial;
#endif
    if (SUCCEEDED(sealed) && !slot.model_cancelled.load(std::memory_order_acquire)
        && !draining_.load(std::memory_order_relaxed)) {
      if (delivery && delivery->usable) {
        ObserveDynamic(slot, *delivery, settings);
      } else if (result == S_OK && slot.run.admission != 0
                 && status_.last_source_epoch == frame.source_epoch && status_.last_source_sequence == frame.source_sequence) {
        const auto closed = output_.LastClosedMode();
        if (!slot.run.dynamic && frame.enabled && closed.multiplier != 0) {
          confirmed_mode_ = closed;
        } else if (closed.multiplier == 0 && settings.enabled && settings.dynamic.enabled && dynamic_.intent != 0
                   && dynamic_.options == settings.dynamic && dynamic_.scope
                   && dynamic_.scope->source_epoch == frame.source_epoch
                   && (!frame.enabled || (delivery && delivery->run.intent == dynamic_.intent))) {
          // This writer still accepted B although its source was ineligible for generation.
          // Discard the comparable sample, not the last physically confirmed mode.
          dynamic_.group_accepted_mask = 1;
          dynamic_.delivery = VfgDynamicDeliveryState::UNAVAILABLE;
          dynamic_.preparation = receipt.result;
          dynamic_.window.Reset();
          dynamic_.last_window.reset();
          dynamic_.last_source = 0;
        }
      }
    }
    if (settings.dynamic.enabled || dynamic_status_.intent != 0) PublishDynamicStatus(settings);
#if defined(NR_NEXUS_DEV_CONTROL)
    namespace trace = xefg_stage_timing;
    if (delivery && slot.arrival_qpc != 0 && trace::Enabled()) {
      uint32_t metered = 0;
      for (uint32_t phase = 0; phase < delivery->run.multiplier; ++phase) {
        if (delivery->pictures[phase].pacing == PacingOwner::NVIDIA_DRIVER) metered |= 1u << phase;
      }
      TraceLoggingWrite(trace::Provider(), "StandaloneVfgDynamicGroup", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_), "PhysicalSwapChain"),
          TraceLoggingUInt64(delivery->generation, "WindowGeneration"),
          TraceLoggingUInt64(delivery->source_epoch, "SourceEpoch"), TraceLoggingUInt64(delivery->source_sequence, "SourceSequence"),
          TraceLoggingUInt64(slot.arrival_qpc, "SourceArrivalQpc"), TraceLoggingUInt64(delivery->run.admission, "Admission"),
          TraceLoggingUInt64(delivery->run.intent, "GroupIntent"), TraceLoggingUInt64(dynamic_.intent, "IntentAfterGroup"),
          TraceLoggingUInt64(delivery->clock_epoch, "PacingEpoch"), TraceLoggingUInt64(delivery->external_clock, "ExternalClock"),
          TraceLoggingUInt64(delivery->run.nr_workload, "NrWorkload"), TraceLoggingUInt32(delivery->run.multiplier, "Committed"),
          TraceLoggingUInt32(dynamic_.requested, "Desired"), TraceLoggingUInt32(dynamic_status_.applied, "Applied"),
          TraceLoggingUInt32(dynamic_status_.last_confirmed, "LastConfirmed"),
          TraceLoggingUInt32(static_cast<uint32_t>(dynamic_status_.delivery), "DeliveryState"),
          TraceLoggingUInt32(delivery->limits.nexus_output, "NexusLimit"),
          TraceLoggingUInt32(static_cast<uint32_t>(delivery->limits.display), "DisplayMode"),
          TraceLoggingUInt32(delivery->accepted, "AcceptedMask"), TraceLoggingUInt32(delivery->gpu_readable, "GpuReadableMask"),
          TraceLoggingUInt32(metered, "NvidiaMeteredMask"), TraceLoggingUInt32(delivery->pictures[0].ordinal, "BasePresentOrdinal"),
          TraceLoggingUInt32(delivery->refused_multipliers, "RefusedModes"),
          TraceLoggingUInt32(static_cast<uint32_t>(delivery->preparation), "Preparation"),
          TraceLoggingUInt32(static_cast<uint32_t>(prior_intent != dynamic_.intent || prior_window != dynamic_.window_serial
                       ? dynamic_.decision.action : dynamic_fg::Action::HOLD), "Decision"),
          TraceLoggingHResult(result, "BaseResult"), TraceLoggingBool(delivery->usable, "EligibleOutput"));
      if (dynamic_.window_serial != prior_window && dynamic_.last_window) {
        const auto& sample = *dynamic_.last_window;
        TraceLoggingWrite(trace::Provider(), "StandaloneVfgDynamicWindow", TraceLoggingLevel(5),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(chain_), "PhysicalSwapChain"),
            TraceLoggingUInt64(delivery->generation, "WindowGeneration"),
            TraceLoggingUInt64(delivery->run.intent, "GroupIntent"), TraceLoggingUInt64(dynamic_.window_serial, "WindowSerial"),
            TraceLoggingUInt32(sample.multiplier, "Applied"), TraceLoggingFloat64(sample.seconds, "Seconds"),
            TraceLoggingBool(sample.Valid(), "Comparable"),
            TraceLoggingFloat64(sample.Fps(), "AcceptedFps"), TraceLoggingFloat64(sample.source_fps, "SourceFps"),
            TraceLoggingFloat64(sample.left_fps, "LeftFps"), TraceLoggingFloat64(sample.right_fps, "RightFps"),
            TraceLoggingFloat64(dynamic_.goal.requested, "SoftTarget"), TraceLoggingFloat64(dynamic_.goal.effective, "EffectiveTarget"),
            TraceLoggingFloat64(sample.base_age_p95.value_or(-1.), "BaseAcceptanceAgeP95Ms"),
            TraceLoggingFloat64(sample.gap_p95.value_or(-1.), "AcceptanceGapP95Ms"),
            TraceLoggingFloat64(dynamic_fg::ExcessHoldP95(sample.gap_p95, sample.Fps()).value_or(-1.), "AcceptanceExcessHoldP95Ms"),
            TraceLoggingUInt32(sample.late_phase_mask, "MissingPhaseMask"), TraceLoggingUInt32(sample.missing_base, "MissingBases"));
      }
    }
#endif
    const auto multiplier = slot.run.Multiplier(settings);
    bool backend_ready = false;
    bool backend_became_ready = false;
    if (frame.enabled && (settings.output_fps != 0 || SourceDriverClock(settings, slot.sync, slot.flags)) && !slot.model_cancelled.load(std::memory_order_acquire)) {
      VfgStatusDxgi vfg_status{};
      UINT status_size = sizeof(vfg_status);
      if (SUCCEEDED(chain_->GetPrivateData(NVIDIA_VFG_STATUS_DXGI, &status_size, &vfg_status))
          && status_size == sizeof(vfg_status)) {
        backend_ready = vfg_status.availability == VfgAvailability::READY
            && vfg_status.model == settings.model && vfg_status.multiplier == multiplier;
        backend_became_ready = backend_ready
            && source_status_.model == vfg_status.model && source_status_.multiplier == vfg_status.multiplier
            && source_status_.availability != VfgAvailability::DISABLED
            && source_status_.availability != VfgAvailability::READY;
        source_status_ = vfg_status;
      }
    } else {
      source_status_ = {};
    }
    if (result != S_OK || FAILED(sealed)) {
      source_cadence_ = {};
    }
    // These counters belong to the physical consumer. Measure only the I
    // accepted during this B's turn, even when the B had to retry.
    if (result != S_OK || FAILED(sealed) || !frame.enabled || !slot.source_settings.enabled
        || slot.model_cancelled.load(std::memory_order_acquire) || draining_.load(std::memory_order_relaxed)
        || !SameSourceBudget(slot.source_settings, settings, slot.run.multiplier != 0)
        || status_.last_source_epoch != frame.source_epoch
        || status_.last_source_sequence != frame.source_sequence || status_.generated_callbacks < generated_before) {
      source_feedback_ = {.retried_driver_clock = source_feedback_.retried_driver_clock};
    } else if (backend_became_ready || !SameSourceBudget(source_feedback_.settings, settings, slot.run.multiplier != 0)
               || source_feedback_.run.Multiplier(source_feedback_.settings) != multiplier
               || source_feedback_.epoch != frame.source_epoch || source_feedback_.sequence != frame.source_sequence - 1) {
      // A loaded or recovered backend gets one new chance at the full source cadence.
      source_feedback_ = {.settings = settings, .run = slot.run, .epoch = frame.source_epoch, .sequence = frame.source_sequence,
                          .retried_driver_clock = source_feedback_.retried_driver_clock};
    } else {
      auto& feedback = source_feedback_;
      feedback.sequence = frame.source_sequence;
      const auto generated = status_.generated_callbacks - generated_before;
      const auto clock = slot.source_driver_clock;
      const bool stale = feedback.suspended && backend_ready && !session_ && !model_reset_requested_
          && !frame.discontinuity && !frame.media.identified && !slot.run.dynamic && !settings.dynamic.enabled
          && clock && output_.LastClosedMode().stale_driver_clock == clock && Clock::now() < slot.source_budget_due
          && SourceDriverClock(settings, slot.sync, slot.flags) == clock && SourceBudgetEligible(settings, slot.run);
      if (feedback.Observe(generated, multiplier, clock, slot.flags, stale)) output_.DiscardStaleDriverCost(clock);
    }
    // The preceding result can withdraw the offer while this B is already
    // queued and its application's source wait has not returned yet.
    if (queued_ != nullptr && (!SourceBudgetEligible(queued_->source_settings, queued_->run)
        || !SourceBudgetOffer(Clock::now(), queued_->source_budget_due,
                              SourceBudgetAvailable(queued_->source_settings, queued_->frame.source_epoch, queued_->run))
        || source_cadence_.epoch != queued_->frame.source_epoch || source_cadence_.sequence != queued_->frame.source_sequence)) {
      queued_->source_budget.Publish(0);
    }
    NotifySourceCadenceChange();
  }
}

inline void AsyncWindow::Disable() noexcept {
  std::scoped_lock lock(mutex_);
  DiscardStaged();
  prior_color_ = {};
  reuse_source_storage_ = false;
  retained_storage_ = {};
  confirmed_mode_ = {};
  reset_requested_ = true;
  CancelModelPreparation();
}

inline HRESULT AsyncWindow::Drain() noexcept {
  std::unique_lock lock(mutex_);
  draining_.store(true, std::memory_order_release);
  DiscardStaged();
  prior_color_ = {};
  CancelModelPreparation();
  wake_.wait(lock, [&] { return presenting_ == nullptr && queued_ == nullptr && !model_reset_requested_; });
  if (FAILED(transfer_error_) && SUCCEEDED(device_->GetDeviceRemovedReason())) {
    // A failed queue signal may have followed an executed command list.
    // Take a fresh tail on both queues before freeing any of their operands.
    const auto new_copy = producer_->Signal(copied_.Get(), copy_value_);
    const auto new_read = physical_->Signal(displayed_reads_.Get(), read_value_);
    if (FAILED(new_copy)) return new_copy;
    if (FAILED(new_read)) return new_read;
  }
  auto result = WaitForFence(copied_.Get(), copy_value_);
  if (SUCCEEDED(result)) result = WaitForFence(displayed_reads_.Get(), read_value_);
  if (SUCCEEDED(result)) {
    Reclaim();
    transfer_error_ = S_OK;
  }
  draining_.store(false, std::memory_order_release);
  return result;
}

inline void AsyncWindow::BeginResize() noexcept {
  const auto result = Drain();
  std::scoped_lock lock(mutex_);
  resize_drain_ = result;
  if (SUCCEEDED(result)) {
    reuse_source_storage_ = false;
    retained_storage_ = {};
    output_.BeginResize();
    output_.Query(&status_, session_ ? &writer_status_ : nullptr);
  } else {
    status_.sdk_return_code = static_cast<uint32_t>(result);
  }
}

inline WindowResult AsyncWindow::EndResize(DXGI_COLOR_SPACE_TYPE space) noexcept {
  std::scoped_lock lock(mutex_);
  if (FAILED(resize_drain_)) return WindowResult::FAILED;
  const auto result = output_.EndResize(space);
  source_cadence_ = {};
  source_feedback_ = {.retried_driver_clock = source_feedback_.retried_driver_clock};
  source_status_ = {};
  source_surface_ = {};
  if (result == WindowResult::READY) {
    UpdateSourceSurface(space);
  }
  NotifySourceCadenceChange();
  output_.Query(&status_, session_ ? &writer_status_ : nullptr);
  return result;
}

inline void AsyncWindow::Query(WindowStatusDx12* status, Window::StreamlineStatus* writer) const noexcept {
  std::scoped_lock lock(mutex_);
  *status = status_;
  if (writer) *writer = writer_status_;
  status->accepted_app_presents = intake_count_;
}

inline AsyncWindow::~AsyncWindow() {
  if (input_) {
    input_->Detach();
  }
  if (!thread_.joinable()) return;
  const auto result = Drain();
  {
    std::scoped_lock lock(mutex_);
    stop_ = true;
    wake_.notify_all();
  }
  thread_.join();
  model_thread_.join();
  if (FAILED(result) && SUCCEEDED(device_->GetDeviceRemovedReason())) {
    for (auto& slot : slots_) {
      slot.allocator.Detach();
      slot.commands.Detach();
      slot.prior_color.Detach();
      if (slot.motion_pair) slot.input_motion.Abandon();
      for (auto* texture : {&slot.base, &slot.scene, &slot.gui, &slot.media}) {
        texture->source.Detach();
        texture->image.Detach();
      }
    }
  }
}

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_vfg
