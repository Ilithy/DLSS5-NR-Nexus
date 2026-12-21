/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_video_capture.hpp"
#endif

// Included inside dlssnr.hpp's internal namespace, next to the foreground
// Present owner. The companion supplies a closed image, never a game list.
namespace video {

using temporal_backend::VideoExtent;
using temporal_backend::VideoFrameDx12;

// Called at the same validated full-frame boundary as ordinary Present NR.
// Older companions and scaled outputs retain their existing final-color turn.
inline bool RunHostColor(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain) noexcept {
  if (!OwnsNr() || queue == nullptr || swapchain == nullptr || queue->get_device() == nullptr
      || queue->get_device() != swapchain->get_device()) return false;
  const auto api = queue->get_device()->get_api();
  if (api != reshade::api::device_api::d3d11 && api != reshade::api::device_api::d3d12) return false;
  auto* frontend = reinterpret_cast<IDXGISwapChain4*>(swapchain->get_native());
  if (!Attached(frontend)) return false;
  if (HoldingRuntimeLock() || !temporal_callbacks_active.load(std::memory_order_acquire)
      || shutting_down.load(std::memory_order_acquire) || !hooks_enabled.load() || NrYieldsToForeign()
      || teardown_pending.load() || !CurrentOrdinaryPresentAttempt(swapchain)) return true;
  std::shared_ptr<temporal_backend::client::Module> module;
  {
    std::shared_lock lock(temporal_backend::client::modules.mutex);
    module = temporal_backend::client::modules.current;
  }
  if (!module) return true;
  const bool dx12 = api == reshade::api::device_api::d3d12;
  const auto owns = (dx12 ? module->owns_frontend12 : module->owns_frontend11);
  if (!owns || !owns(frontend)) return true;
  temporal_backend::VideoHostColorDxgi route;
  UINT size = sizeof(route);
  if (FAILED(frontend->GetPrivateData(temporal_backend::VIDEO_HOST_COLOR_DXGI, &size, &route))
      || size != sizeof(route) || !route.run
      || !renodx::utils::directx::SameNativeObject(route.queue, reinterpret_cast<IUnknown*>(queue->get_native()))) return true;
  temporal_backend::ApplicationFrameIdentityDxgi source;
  size = sizeof(source);
  if (FAILED(frontend->GetPrivateData(temporal_backend::APPLICATION_FRAME_IDENTITY_DXGI, &size, &source))
      || size != sizeof(source) || !source.buffer_generation || !source.application_attempt) return true;
  const auto buffer = swapchain->get_current_back_buffer();
  Microsoft::WRL::ComPtr<IUnknown> application;
  if (FAILED(frontend->GetBuffer(swapchain->get_current_back_buffer_index(),
          dx12 ? __uuidof(ID3D12Resource) : __uuidof(ID3D11Texture2D),
          reinterpret_cast<void**>(application.GetAddressOf())))
      || !renodx::utils::directx::SameNativeObject(application.Get(), reinterpret_cast<IUnknown*>(buffer.handle))) return true;
  const InjectedCommandScope injected;
  if (dx12) queue->flush_immediate_command_list();
  route.run(frontend, source, application.Get());
  return true;
}

// Only the plain DXGI output borrows this from the frontend's video
// stage. Submitted and Present are serialized on that frontend.
struct DirectSubmission {
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  uint64_t pending = 0;
  uint64_t previous = 0;

  void Submitted(ID3D12Fence* producer, uint64_t value) noexcept {
    if (fence.Get() != producer) {
      fence = producer;
      previous = 0;
    }
    pending = producer && value != UINT64_MAX ? value : 0;
  }

  uint64_t Presented(HRESULT result, UINT flags, bool foreground) noexcept {
    if ((flags & DXGI_PRESENT_TEST) || result == DXGI_ERROR_WAS_STILL_DRAWING) return 0;
    const auto current = std::exchange(pending, 0);
    if (result != S_OK || !current || !foreground || (flags & (DXGI_PRESENT_RESTART | DXGI_PRESENT_DO_NOT_WAIT))) {
      previous = 0;
      return 0;
    }
    return std::exchange(previous, current);
  }
};

struct DirectWindow {
  Microsoft::WRL::ComPtr<IDXGISwapChain4> chain;
  HWND window = nullptr;
  DirectSubmission* output = nullptr;
  HANDLE ready = nullptr;

  ~DirectWindow() {
    if (ready) CloseHandle(ready);
  }

  HRESULT Present(UINT sync, UINT flags) noexcept {
    const auto result = chain->Present(sync, flags);
    if (!output) return result;
    // Submit first. Overlap the current frame with the next simulation,
    // but avoid accumulating older copies ahead of the display.
    const auto wait = output->Presented(result, flags, GetForegroundWindow() == window && !IsIconic(window));
    if (wait && output->fence->GetCompletedValue() < wait) {
      if (!ready) ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      // This is a pacing hint, not a resource lifetime wait. Give up after
      // one 60 Hz interval. A late signal must not wake a future frame.
      if (ready && SUCCEEDED(output->fence->SetEventOnCompletion(wait, ready))
          && WaitForSingleObject(ready, 17) != WAIT_OBJECT_0) {
        CloseHandle(std::exchange(ready, nullptr));
      }
    }
    return result;
  }
};

// A regular hardware swap chain remains the sole owner when FG is off.
// Frontends share their dirty-region, resize, retry and retirement logic.
inline constexpr temporal_backend::WindowFunctionsDx12 kDirectWindowFunctions{
    .create = +[](const temporal_backend::CreateWindowDx12* info, void** owner, IDXGISwapChain4** output) noexcept {
      using temporal_backend::WindowResult;
      if (!info || !info->factory || !info->window || !info->queue || !info->description || !owner || !output) {
        return WindowResult::INVALID_INPUT;
      }
      Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
      Microsoft::WRL::ComPtr<IDXGISwapChain1> native;
      const temporal_dxgi::InternalCreationScope scope(temporal_dxgi::internal_restrict_output);
      if (FAILED(info->factory->QueryInterface(IID_PPV_ARGS(&factory)))) return WindowResult::FAILED;
      if (FAILED(factory->CreateSwapChainForHwnd(info->queue, info->window, info->description, info->fullscreen,
              temporal_dxgi::internal_restrict_output, &native))) return WindowResult::FAILED;
      std::unique_ptr<DirectWindow> direct(new (std::nothrow) DirectWindow());
      if (!direct || FAILED(native.As(&direct->chain))) return WindowResult::FAILED;
      direct->window = info->window;
      if (!(info->description->Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)) {
        direct->output = static_cast<DirectSubmission*>(info->observer_context);
      }
      direct->chain.CopyTo(output);
      *owner = direct.release();
      return WindowResult::READY;
    },
    .prepare = +[](void*, const temporal_backend::WindowFrameDx12*, temporal_backend::WindowReceiptDx12*) noexcept {
      return temporal_backend::WindowResult::DISABLED;
    },
    .disable = +[](void*) noexcept {},
    .observe_present = +[](void*, HRESULT) noexcept {},
    .begin_resize = +[](void* owner) noexcept {
      if (auto* output = static_cast<DirectWindow*>(owner)->output) *output = {};
    },
    .end_resize = +[](void*, DXGI_COLOR_SPACE_TYPE) noexcept { return temporal_backend::WindowResult::READY; },
    .query = +[](void*, temporal_backend::WindowStatusDx12* status) noexcept { if (status) *status = {}; },
    .destroy = +[](void* owner) noexcept { delete static_cast<DirectWindow*>(owner); },
    .present = +[](void* owner, UINT sync, UINT flags, temporal_backend::WindowReceiptDx12*) noexcept {
      return static_cast<DirectWindow*>(owner)->Present(sync, flags);
    }};

// Vulkan has already transferred the matching pair to this DIRECT queue.
// A nested Present must not inherit guides from a different swap chain.
class GuideScope {
 public:
  GuideScope(IDXGISwapChain4* frontend, const temporal_backend::OutputDx12* guides,
             temporal_backend::MotionSourceDx12 motion, temporal_backend::client::DepthBindingDx12 depth, bool reset)
      : frontend_(frontend), previous_(std::exchange(current_, this)) {
    delivery_.guides = *guides;
    delivery_.motion_source = motion;
    delivery_.depth_binding = depth;
    delivery_.reset = reset;
    delivery_.native_depth = depth == temporal_backend::client::DepthBindingDx12::NATIVE;
  }
  ~GuideScope() { current_ = previous_; }
  GuideScope(const GuideScope&) = delete;
  GuideScope& operator=(const GuideScope&) = delete;

  static const temporal_backend::client::Delivery* For(IDXGISwapChain4* frontend) noexcept {
    return current_ && current_->frontend_ == frontend ? &current_->delivery_ : nullptr;
  }

 private:
  inline static thread_local GuideScope* current_ = nullptr;
  IDXGISwapChain4* frontend_;
  GuideScope* previous_;
  temporal_backend::client::Delivery delivery_;
};

class Output final : public temporal_backend::VideoOutputDx12 {
  using State = sr::video::State;
  using Mode = sr::video::Mode;
  using Feature = sr::video::FeatureDx12;
  using Session = native_dlaa::SessionDx12;
  using Status = native_dlaa::Status;
  using Result = native_dlaa::Result;

 public:
  Output(ID3D12Device* device, sr::Api api, Mode mode) : device_(device), api_(api), mode_(mode) {}
  ~Output() {
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Retire(this);
#endif
    auto& published = sr::video::output;
    std::unique_lock lock(published.mutex);
    if (published.owner == this) {
      published.latest = {};
      published.owner = nullptr;
    }
  }
  ULONG AddRef() noexcept override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
  ULONG Release() noexcept override {
    const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (!remaining) delete this;
    return remaining;
  }

  VideoExtent Destination(HWND window, VideoExtent source, bool windowed) const noexcept override {
    if (mode_ != Mode::FIT || !window || !source.width || !source.height) return source;
    RECT rect{};
    if (windowed) {
      if (!GetClientRect(window, &rect)) return source;
    } else {
      MONITORINFO monitor{sizeof(MONITORINFO)};
      if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return source;
      rect = monitor.rcMonitor;
    }
    const auto width = rect.right - rect.left;
    const auto height = rect.bottom - rect.top;
    if (width <= static_cast<LONG>(source.width) || height <= static_cast<LONG>(source.height)) return source;
    // Keep the application's aspect ratio. Any letterboxing or stretch
    // remains the swap chain's responsibility, exactly as for the source.
    const auto scale = (std::min)(double(width) / source.width, double(height) / source.height);
    return {static_cast<UINT>(source.width * scale + .5), static_cast<UINT>(source.height * scale + .5)};
  }

  HRESULT Record(const VideoFrameDx12& frame) noexcept override {
    if (!frame.commands || !frame.input || !frame.output || !frame.queue || frame.input == frame.output) return E_INVALIDARG;
    signature_ = 0;
    HRESULT hr = E_FAIL;
    try {
      hr = Resolve(frame);
    } catch (...) {
      // The fallback overwrites any earlier NR write with the untouched base.
      nr_.DiscardWrite();
      latest_.before = latest_.after = signature_ = 0;
      latest_.state = State::FAILED;
      hr = colors_.Fallback(frame, frame.input);
    }
    if (SUCCEEDED(hr) && frame.edit) {
      const auto& written = nr_.Written();
      *frame.edit = {.nr_edited = written.pass_count != 0, .reset = signature_ != accepted_signature_,
                     .nr_workload = written.workload};
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (SUCCEEDED(hr)) video_capture::Record(this, frame, api_, latest_);
#endif
    if (FAILED(hr)) Submitted(nullptr, 0);
    return hr;
  }

  DirectSubmission* Direct() noexcept { return &direct_.emplace(); }

  void RetireBuffers() noexcept override {
    // A busy resize can still retry the closed image retained by the frontend.
    pre_color_.Reset();
    colors_.RetireBuffers();
  }

  void Submitted(ID3D12Fence* fence, uint64_t value) noexcept override {
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Submitted(this, fence, value);
#endif
    nr_.Submitted(fence, value);
    guides_.Submitted(fence, value);
    submitted_ = fence && value != 0 && value != UINT64_MAX;
    if (direct_) direct_->Submitted(fence, value);
    if (!submitted_) {
      latest_.state = State::FAILED;
      Publish();
    }
  }

  void Presented(HRESULT result) noexcept override {
#if defined(NR_NEXUS_DEV_CONTROL)
    video_capture::Presented(this, result);
#endif
    if (submitted_) nr_.Presented(result);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING || !std::exchange(submitted_, false)) return;
    if (SUCCEEDED(result) && result != S_OK) return;
    if (result == S_OK) {
      accepted_signature_ = signature_;
      if (latest_.state == State::ACTIVE) ++latest_.accepted;
    }
    if (FAILED(result)) latest_.state = State::FAILED;
    Publish();
  }

 private:
  void Publish() noexcept {
    auto& published = sr::video::output;
    std::unique_lock lock(published.mutex);
    published.owner = this;
    published.latest = latest_;
  }

  Status Prepare(const VideoFrameDx12& frame, DXGI_FORMAT format) {
    if (feature_) return feature_->Read();
    if (!session_) {
      if (api_ == sr::Api::DX11) {
        RuntimeLock lock(runtime_mutex);
        if (bridge.device12 != device_.Get()) return {.result = Result::UNSUPPORTED, .reason = "vsr_bridge_changed"};
        if (!bridge.dlaa_session) bridge.dlaa_session = std::make_shared<Session>();
        session_ = bridge.dlaa_session;
      } else {
        session_ = Session::ForDevice(temporal_backend::client::NATIVE_DEVICE_IDENTITY(device_.Get()));
        if (!session_) return {.result = Result::BUSY, .reason = "vsr_previous_device_retiring"};
      }
    }
    Status status{.result = Result::BUSY, .reason = "vsr_session_pending"};
    auto* runtime = session_->ReadVideo(&status);
    if (!runtime) {
      if (!session_->Started() && status.result == Result::BUSY) {
        // Bridge devices are private, even when the game's own API loaded
        // another NGX Core. Never shut down a title's borrowed D3D12 session.
        HMODULE core = nullptr;
        if (api_ == sr::Api::DX12) {
          core = GetModuleHandleW(L"_nvngx.dll");
          if (!core) core = GetModuleHandleW(L"nvngx.dll");
        }
        session_->Start({.device = device_.Get(), .game_core = core, .owns_device_startup = !core,
                         .application_data = AddonDirectory(),
                         .identify_device = temporal_backend::client::NATIVE_DEVICE_IDENTITY,
                         .may_initialize = (api_ != sr::Api::DX12 ? nullptr : +[] {
                           return !GetModuleHandleW(L"_nvngx.dll") && !GetModuleHandleW(L"nvngx.dll");
                         }),
                         .keep_initialized_device = api_ == sr::Api::DX11,
                         .initialize_if_missing = true, .owned_log = &sr::ReceiveNgxLog});
      }
      return status;
    }
    native_recording_ = runtime->device.Get() != device_.Get();
    if (native_recording_) {
      auto* list = frame.commands;
      if (!renodx::utils::directx::NativeFromReShadeProxy(&list) || !runtime->CanRecord(list)) {
        return {.result = Result::UNSUPPORTED, .reason = "vsr_command_device_mismatch"};
      }
    }
    feature_ = Feature::Start(session_, runtime, {latest_.input_width, latest_.input_height},
                              {latest_.output_width, latest_.output_height},
                              format == DXGI_FORMAT_R16G16B16A16_FLOAT ? DXGI_FORMAT_R10G10B10A2_UNORM : format,
                              latest_.level);
    return feature_->Read();
  }

  HRESULT Resolve(const VideoFrameDx12& frame) {
    using namespace sr::video;
    const auto input = frame.input->GetDesc();
    const auto output = frame.output->GetDesc();
    const auto previous = latest_;
    const bool upscale = input.Width != output.Width || input.Height != output.Height;
    latest_ = {.state = State::OFF, .mode = mode_, .input_width = static_cast<uint32_t>(input.Width),
               .input_height = input.Height, .output_width = static_cast<uint32_t>(output.Width),
               .output_height = output.Height, .level = QualityLevel(upscale, quality.load()),
               .accepted = previous.accepted};
    const bool active = temporal_callbacks_active.load(std::memory_order_acquire)
        && hooks_enabled.load(std::memory_order_relaxed) && !shutting_down.load(std::memory_order_acquire) && Requested();
    Status status{};
    if (active) {
      const auto hr = colors_.Prepare(frame);
      if (SUCCEEDED(hr)) {
        status = Prepare(frame, input.Format);
        latest_.state = status.result == Result::BUSY ? State::PREPARING
            : status.result == Result::UNSUPPORTED ? State::UNAVAILABLE : State::FAILED;
      } else {
        status = {.result = Result::UNSUPPORTED, .hresult = hr, .reason = "vsr_color_unavailable"};
        latest_.state = State::UNSUPPORTED;
      }
    }
    auto* source = frame.input;
    const auto passes = active && OwnsNr() ? RequestedStagePlan().pass_count : 0u;
    const auto split = (std::min)(passes, passes_before.load());
    const auto acquire = [&](bool after_video) -> const temporal_backend::client::Delivery* {
      if (GuideMode() == kPresentGuidesNever) return nullptr;
      return api_ == sr::Api::VULKAN ? GuideScope::For(frame.application) : guides_.Acquire(frame, after_video);
    };
    const auto* guides = split ? acquire(false) : nullptr;
    if (!passes) nr_.Reset();
    if (split) {
      // Never edit the retained complete base: a later dirty update may
      // still need pixels outside its region from this exact source image.
      const auto size = pre_color_ ? pre_color_->GetDesc() : D3D12_RESOURCE_DESC{};
      // ResizeBuffers drains this queue. A SourceSize change alone may
      // advance the generation without retiring the prior image.
      if (size.Width != input.Width || size.Height != input.Height || size.Format != input.Format) {
        const auto allocated = temporal_backend::AllocateVideoColor(device_.Get(),
            {latest_.input_width, latest_.input_height}, input.Format, pre_color_.ReleaseAndGetAddressOf());
        if (FAILED(allocated)) CountNrDecline(NrDeclineReason::kWorksetSetupFailed);
      }
      if (pre_color_) {
        latest_.before = nr_.Record(frame, pre_color_.Get(), {stage_plan::Stage::PRESENT, 0, split}, guides, false);
        if (latest_.before != 0) source = pre_color_.Get();
      }
    }
    if (active && status.result == Result::READY) {
      ID3D12Resource* in = nullptr;
      ID3D12Resource* out = nullptr;
      if (SUCCEEDED(colors_.Encode(frame, source, &in, &out))) {
        auto* list = frame.commands;
        if (native_recording_) {
          renodx::utils::directx::NativeFromReShadeProxy(&list);
          renodx::utils::directx::NativeFromReShadeProxy(&in);
          renodx::utils::directx::NativeFromReShadeProxy(&out);
        }
        const auto amount = (std::min)(strength.load(), 100u);
        status = feature_->Record(list, in, out, latest_.level, amount * .01f);
        if (status.result == Result::READY && SUCCEEDED(colors_.Decode(frame, source))) {
          latest_.state = State::ACTIVE;
          // Reserve zero for the unfiltered fallback, regardless of why
          // it ran. Both NR and interpolation consume this color history.
          signature_ = (latest_.level << 8u) | amount;
        }
        if (status.result == Result::BUSY) latest_.state = State::BUSY;
      }
    }
    if (active) latest_.sdk_result = static_cast<uint32_t>(status.sdk);
    if (latest_.state != State::ACTIVE) {
      if (const auto hr = colors_.Fallback(frame, source); FAILED(hr)) return hr;
    }
    if (split == latest_.before && passes > split) {
      if (split == 0) {
        guides = acquire(latest_.state == State::ACTIVE);
        if (frame.prefix && FAILED(frame.prefix->result)) return frame.prefix->result;
      }
      latest_.after = nr_.Record(frame, frame.output, {stage_plan::Stage::PRESENT, split, passes - split},
                                 guides, true, signature_);
    }
    if (const auto motion = nr_.Written().motion_source) {
      using Motion = temporal_backend::MotionSourceDx12;
      latest_.flow_deferred = *motion == Motion::NV_ESTIMATED && frame.prefix && frame.prefix->submitted;
      latest_.nr_motion = *motion == Motion::NATIVE ? "native" : *motion == Motion::NV_ESTIMATED ? "nvof"
          : *motion == Motion::AMD_ESTIMATED ? "amd" : "neutral";
      const auto grid = nr_.GuideSize();
      latest_.guide_width = grid.width;
      latest_.guide_height = grid.height;
    }
    if (previous.state != latest_.state || previous.level != latest_.level
        || previous.input_width != latest_.input_width || previous.input_height != latest_.input_height
        || previous.output_width != latest_.output_width || previous.output_height != latest_.output_height
        || previous.before != latest_.before || previous.after != latest_.after
        || previous.flow_deferred != latest_.flow_deferred) {
      GuardHook([&] {
        const auto identity = feature_ ? feature_->Identity() : sr::RuntimeIdentity{};
        std::ostringstream message;
        message << "VSR " << (api_ == sr::Api::DX12 ? "DX12" : api_ == sr::Api::DX11 ? "DX11" : "Vulkan")
                << " " << input.Width << 'x' << input.Height << " -> " << output.Width << 'x' << output.Height
                << " format=" << input.Format << " space=" << frame.color_space << " level=" << latest_.level
                << " NR=" << latest_.before << '+' << latest_.after
                << " motion=" << latest_.nr_motion << " grid=" << latest_.guide_width << 'x' << latest_.guide_height
                << " deferred_wait=" << latest_.flow_deferred
                << " result=" << (latest_.state == State::ACTIVE ? "recorded" : status.reason ? status.reason : "off")
                << " sdk=0x" << std::hex << latest_.sdk_result << " hr=0x" << status.hresult << std::dec;
        if (identity) message << " runtime=" << identity.major << '.' << identity.minor << '.' << identity.patch;
        Log(reshade::log::level::info, message.str());
      });
    }
    return latest_.state == State::ACTIVE ? S_OK : S_FALSE;
  }

  std::atomic<ULONG> references_{1};
  Microsoft::WRL::ComPtr<ID3D12Device> device_;
  const sr::Api api_;
  const Mode mode_;
  std::shared_ptr<Session> session_;
  std::shared_ptr<Feature> feature_;
  bool native_recording_ = false;
  bool submitted_ = false;
  std::optional<DirectSubmission> direct_;
  uint32_t signature_ = 0, accepted_signature_ = 0;
  sr::video::Observation latest_;
  Microsoft::WRL::ComPtr<ID3D12Resource> pre_color_;
  ColorPass colors_;
  D3DGuides guides_;
  NrStages nr_;
};

inline Microsoft::WRL::ComPtr<Output> MakeOutput(ID3D12CommandQueue* queue, sr::Api api) {
  Microsoft::WRL::ComPtr<Output> output;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (queue && queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device)))
      && fg::PinRuntimeCallback()) {
    // The private Vulkan bridge never receives ReShade's D3D12 device
    // callback. Prime the codec libraries here, before NR takes runtime_mutex.
    if (api == sr::Api::VULKAN && hooks_enabled.load() && !HoldingRuntimeLock()) {
      NoteFirstDirectxInitialize();
      renodx::utils::directx::Initialize();
    }
    output.Attach(new Output(device.Get(), api, static_cast<sr::video::Mode>(sr::video::mode.load())));
  }
  return output;
}

}  // namespace video
