// SPDX-License-Identifier: MIT

#pragma once

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <utility>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output {

using CreatePhysical = HRESULT (*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept;
using WrapOutput = HRESULT (*)(IDXGISwapChain4*, IDXGIFactory2* virtual_parent, ID3D12CommandQueue* producer,
                               ID3D12CommandQueue* display, void* context, IDXGISwapChain1**) noexcept;
using DeviceIdentity = const void* (*)(IUnknown*) noexcept;
using ExternalReceiver = bool (*)(HWND, IDXGISwapChain1*) noexcept;

// A proxy owns its factory/runtime through the lifetime of the physical
// swap chain, even while the SDK receiver is being replaced.
struct PresentationProxy {
  virtual HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                         const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept = 0;
  virtual HRESULT Disable() noexcept = 0;
  virtual ~PresentationProxy() = default;
};

struct ResizeBuffersRouteDx12 {
  HRESULT (*begin)(void*) noexcept = nullptr;
  HRESULT (*resize)(void*, UINT, UINT, UINT, DXGI_FORMAT, UINT) noexcept = nullptr;
};
// The managed begin call has kept a physically accepted retry for a failed Resize.
inline constexpr HRESULT RESIZE_PRESERVES_RETRY = S_FALSE;
inline constexpr GUID RESIZE_BUFFERS_ROUTE_DXGI{0x59e2d261, 0x867b, 0x48ea, {0x92, 0x9b, 0x10, 0x48, 0x3e, 0xef, 0x28, 0xfa}};

struct OutputChangeRouteDx12 {
  HRESULT (*set_color_space)(void*, DXGI_COLOR_SPACE_TYPE) noexcept = nullptr;
};
inline constexpr GUID OUTPUT_CHANGE_ROUTE_DXGI{0x991c1593, 0x0638, 0x496b, {0x89, 0xb4, 0x50, 0x76, 0xea, 0x1e, 0x95, 0xaf}};

struct FullscreenMode {
  BOOL exclusive = FALSE;
  HRESULT query = E_PENDING;

  bool Windowed() const noexcept { return query == S_OK && !exclusive; }

  bool DisplayPaced(UINT interval, UINT chain_flags, UINT present_flags) const noexcept {
    return interval != 0 || exclusive || (chain_flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) == 0
        || (present_flags & DXGI_PRESENT_ALLOW_TEARING) == 0;
  }
};
inline constexpr GUID FULLSCREEN_MODE_DXGI{0xb776c6bb, 0x024b, 0x4f20, {0xa0, 0xac, 0x00, 0x54, 0xb9, 0x5a, 0x91, 0x51}};

inline FullscreenMode ReadFullscreenMode(IDXGISwapChain4* chain, bool requested) noexcept {
  // A successful fullscreen request can still leave the receiver windowed.
  BOOL actual = FALSE;
  const auto query = chain->GetFullscreenState(&actual, nullptr);
  return {.exclusive = query == S_OK ? actual != FALSE : requested, .query = query};
}

#if defined(NR_NEXUS_DEV_CONTROL)
using ObserveFullscreenDx12 = void (*)(bool requested, HRESULT set_result, HRESULT query_result, BOOL actual) noexcept;
inline constexpr GUID OBSERVE_FULLSCREEN_DXGI{0x5cdfa23e, 0xa8f9, 0x4866, {0x97, 0x88, 0xa2, 0x2a, 0x66, 0x9b, 0x0d, 0x03}};
#endif

using BeginWindowChangeDx11 = HRESULT (*)(void*) noexcept;
inline constexpr GUID BEGIN_WINDOW_CHANGE_DX11_DXGI{0xfe84202b, 0x79bf, 0x4635, {0x9e, 0x28, 0xc0, 0xb8, 0x05, 0xca, 0x1f, 0x46}};
inline constexpr GUID BEGIN_EXPLICIT_RESIZE_DX11_DXGI{0xb335220f, 0x1f8b, 0x4308, {0xb0, 0x94, 0x54, 0xa8, 0xee, 0x75, 0x24, 0x61}};

class PhysicalOutput {
 public:
  explicit PhysicalOutput(bool managed_handoff = false, std::shared_ptr<PresentationProxy> proxy = {},
                          UINT application_flags = 0) noexcept
      : managed_handoff_(managed_handoff), proxy_(std::move(proxy)),
        proxy_paces_latency_(proxy_ != nullptr && (application_flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) == 0) {}
  IDXGISwapChain4* Chain() const noexcept { return chain_.Get(); }
  ID3D12CommandQueue* DisplayQueue() const noexcept { return queue_.Get(); }
  bool ManagedHandoff() const noexcept { return managed_handoff_; }
  PresentationProxy* Proxy() const noexcept { return proxy_.get(); }
  bool ProxyPacesLatency() const noexcept { return proxy_paces_latency_; }

  bool CanPresent(const void* writer) const noexcept {
    return !managed_handoff_ || writer_.load(std::memory_order_acquire) == writer;
  }

  bool ChangeWriter(const void* current, const void* replacement) noexcept {
    return managed_handoff_ && writer_.compare_exchange_strong(current, replacement, std::memory_order_acq_rel);
  }

  std::unique_lock<std::shared_mutex> LockSubmission(bool nonblocking = false) noexcept {
    if (!managed_handoff_) return {};
    if (nonblocking) return std::unique_lock(submission_mutex_, std::try_to_lock);
    return std::unique_lock(submission_mutex_);
  }

  HRESULT SetColorSpaceForWriter(IDXGISwapChain4* sdk_proxy, const void* writer,
                                 DXGI_COLOR_SPACE_TYPE space) noexcept {
    auto submission = LockSubmission();
    if (sdk_proxy == nullptr || writer == nullptr || !CanPresent(writer)) return DXGI_ERROR_INVALID_CALL;
    const auto result = sdk_proxy->SetColorSpace1(space);
    if (SUCCEEDED(result)) color_space.store(space, std::memory_order_release);
    return result;
  }

  HRESULT RefreshDescription(DXGI_SWAP_CHAIN_DESC1* description, const void* sdk_writer = nullptr) noexcept {
    if (presenter_attached_.load(std::memory_order_acquire)
        && (sdk_writer == nullptr || !CanPresent(sdk_writer))) return DXGI_ERROR_INVALID_CALL;
    const auto result = chain_->GetDesc1(description);
    if (SUCCEEDED(result)) {
      description_ = *description;
      request_ = *description;
      if (proxy_ != nullptr) request_.Flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    }
    return result;
  }

  std::atomic<DXGI_COLOR_SPACE_TYPE> color_space{DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};

 private:
  friend class Factory;

  std::shared_mutex submission_mutex_;
  std::atomic_bool presenter_attached_{false};
  const bool managed_handoff_;
  const std::shared_ptr<PresentationProxy> proxy_;
  const bool proxy_paces_latency_;
  std::atomic<const void*> writer_{nullptr};
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
  Microsoft::WRL::ComPtr<IDXGISwapChain4> chain_;
  Microsoft::WRL::ComPtr<IDXGIOutput> restriction_;
  HWND window_ = nullptr;
  DXGI_SWAP_CHAIN_DESC1 request_{};
  DXGI_SWAP_CHAIN_DESC1 description_{};
};

struct RetainedFactoryResult {
  const char* stage = "not-entered";
  std::optional<HRESULT> factory_hr;
  std::optional<HRESULT> transport_hr;
#if defined(NR_NEXUS_DEV_CONTROL)
  const char* rejection = nullptr;
  const char* field = nullptr;
  UINT expected = 0;
  UINT observed = 0;
#endif
};

class Factory final : public IDXGIFactory7 {
 public:
  // original_factory is the non-null native factory used by the physical callback.
  // Wrap returns S_OK with an owned virtual interface. On failure or S_FALSE
  // it leaves no physical chain reference in the callback context.
  Factory(HWND window, IDXGIFactory2* original_factory, IDXGIOutput* bound_output, ID3D12Device* expected_device,
          CreatePhysical create_physical, WrapOutput wrap_output, std::shared_ptr<void> wrap_context,
          DeviceIdentity identify = nullptr, bool high_priority_display_queue = false,
          std::shared_ptr<PhysicalOutput> physical_output = {}, bool sdk_native = false,
          bool allow_sdk_queue_relay = false, bool require_sdk_queue_relay = false,
          ExternalReceiver external_receiver = nullptr) noexcept
      : window_(window),
        original_(original_factory),
        bound_output_(bound_output),
        expected_device_(expected_device),
        create_physical_(create_physical),
        wrap_output_(wrap_output),
        wrap_context_(std::move(wrap_context)),
        identify_(identify),
        high_priority_display_queue_(high_priority_display_queue),
        physical_output_(std::move(physical_output)),
        sdk_native_(sdk_native), allow_sdk_queue_relay_(allow_sdk_queue_relay),
        require_sdk_queue_relay_(require_sdk_queue_relay),
        retaining_output_(physical_output_ != nullptr && physical_output_->Chain() != nullptr),
        external_receiver_(external_receiver) {
    original_.As(&factory3_);
    original_.As(&factory4_);
    original_.As(&factory5_);
    original_.As(&factory6_);
    original_.As(&factory7_);
  }

  [[nodiscard]] bool Attached() const noexcept {
    const auto creation = creation_.load();
    return creation == Creation::VIRTUAL_PUBLISHED || creation == Creation::NATIVE_PUBLISHED;
  }
  ID3D12CommandQueue* NativeProducer() const noexcept { return native_producer_.Get(); }
  RetainedFactoryResult ReadRetainedResult() const noexcept { return retained_result_.load(std::memory_order_relaxed); }
  bool RefusedExternalReceiver() const noexcept { return external_receiver_refused_.load(); }
  void FinishInitialization() noexcept {
    auto available = Creation::AVAILABLE;
    creation_.compare_exchange_strong(available, Creation::CLOSED);
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IDXGIObject) || iid == __uuidof(IDXGIFactory)
        || iid == __uuidof(IDXGIFactory1) || iid == __uuidof(IDXGIFactory2)
        || (iid == __uuidof(IDXGIFactory3) && factory3_ != nullptr)
        || (iid == __uuidof(IDXGIFactory4) && factory4_ != nullptr)
        || (iid == __uuidof(IDXGIFactory5) && factory5_ != nullptr)
        || (iid == __uuidof(IDXGIFactory6) && factory6_ != nullptr)
        || (iid == __uuidof(IDXGIFactory7) && factory7_ != nullptr)) {
      *output = static_cast<IDXGIFactory7*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references_;
    if (remaining == 0) {
      delete this;
    }
    return remaining;
  }

  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID name, UINT size, const void* data) override {
    return original_->SetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID name, const IUnknown* object) override {
    return original_->SetPrivateDataInterface(name, object);
  }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID name, UINT* size, void* data) override {
    return original_->GetPrivateData(name, size, data);
  }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID iid, void** parent) override { return original_->GetParent(iid, parent); }
  HRESULT STDMETHODCALLTYPE EnumAdapters(UINT index, IDXGIAdapter** adapter) override {
    return original_->EnumAdapters(index, adapter);
  }
  HRESULT STDMETHODCALLTYPE MakeWindowAssociation(HWND window, UINT flags) override {
    return original_->MakeWindowAssociation(window, flags);
  }
  HRESULT STDMETHODCALLTYPE GetWindowAssociation(HWND* window) override { return original_->GetWindowAssociation(window); }
  HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain** output) override {
    return RejectCreation(output);
  }
  HRESULT STDMETHODCALLTYPE CreateSoftwareAdapter(HMODULE module, IDXGIAdapter** adapter) override {
    return original_->CreateSoftwareAdapter(module, adapter);
  }
  HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT index, IDXGIAdapter1** adapter) override {
    return original_->EnumAdapters1(index, adapter);
  }
  BOOL STDMETHODCALLTYPE IsCurrent() override { return original_->IsCurrent(); }
  BOOL STDMETHODCALLTYPE IsWindowedStereoEnabled() override { return original_->IsWindowedStereoEnabled(); }

  HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IUnknown* device_or_queue, HWND window,
                                                   const DXGI_SWAP_CHAIN_DESC1* description,
                                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                                   IDXGIOutput* restrict_output, IDXGISwapChain1** output) override {
    const auto finish = [&](const char* stage, HRESULT hr, std::optional<HRESULT> transport_hr = {}) noexcept {
      if (retaining_output_) {
        retained_result_.store({.stage = stage, .factory_hr = hr, .transport_hr = transport_hr},
                               std::memory_order_relaxed);
      }
      return hr;
    };
    if (output == nullptr) return finish("invalid-arguments", DXGI_ERROR_INVALID_CALL);
    *output = nullptr;
    if (window == nullptr || window != window_ || device_or_queue == nullptr || description == nullptr
        || create_physical_ == nullptr) return finish("invalid-arguments", DXGI_ERROR_INVALID_CALL);

    auto available = Creation::AVAILABLE;
    // Reserve before invoking either callback, which can reenter this factory or
    // dispatch to another thread. Keep the claim across the unpublished candidate and fallback.
    if (!creation_.compare_exchange_strong(available, Creation::CREATING)) {
      return finish("factory-claim", DXGI_ERROR_INVALID_CALL);
    }

    auto* physical_output = (restrict_output != nullptr ? restrict_output : bound_output_.Get());
    if (physical_output_ != nullptr && !owns_physical_output_) {
      if (physical_output_->presenter_attached_.exchange(true, std::memory_order_acq_rel)) {
        creation_.store(Creation::CLOSED);
        return finish("physical-claim", DXGI_ERROR_INVALID_CALL);
      }
      owns_physical_output_ = true;
    }
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> producer;
    Microsoft::WRL::ComPtr<ID3D12Device> producer_device;
    D3D12_COMMAND_QUEUE_DESC producer_description{};
    bool can_wrap = false;
    if ((wrap_output_ != nullptr || sdk_native_) && expected_device_ != nullptr
        && SUCCEEDED(device_or_queue->QueryInterface(IID_PPV_ARGS(&producer)))
        && producer != nullptr && SUCCEEDED(producer->GetDevice(IID_PPV_ARGS(&producer_device)))
        && producer_device != nullptr && SameObject(expected_device_.Get(), producer_device.Get(), identify_)
        && (bound_output_ == nullptr || SameObject(bound_output_.Get(), physical_output))) {
      producer_description = producer->GetDesc();
      can_wrap = producer_description.Type == D3D12_COMMAND_LIST_TYPE_DIRECT
                 && producer_description.NodeMask <= 1 && producer_device->GetNodeCount() == 1;
    }

    const auto try_wrap = [&](IDXGISwapChain1* physical, ID3D12CommandQueue* display, bool remember) noexcept -> HRESULT {
      if (physical_output_ != nullptr && physical_output_->ManagedHandoff()
          && SameObject(display, producer.Get(), require_sdk_queue_relay_ ? identify_ : nullptr)) {
        return S_FALSE;
      }
      Microsoft::WRL::ComPtr<IDXGISwapChain4> physical4;
      if (FAILED(physical->QueryInterface(IID_PPV_ARGS(&physical4))) || physical4 == nullptr) return S_FALSE;

      DXGI_SWAP_CHAIN_DESC1 actual{};
      if (remember && physical_output_ != nullptr && FAILED(physical4->GetDesc1(&actual))) return S_FALSE;
      Microsoft::WRL::ComPtr<IDXGISwapChain1> wrapped;
      const auto result = wrap_output_(physical4.Get(), this, producer.Get(), display, wrap_context_.get(),
                                       wrapped.GetAddressOf());
      if (result == S_FALSE || FAILED(result)) return result;
      if (result != S_OK || wrapped == nullptr || SameObject(physical, wrapped.Get())) return E_UNEXPECTED;
      if (remember && physical_output_ != nullptr) {
        physical_output_->chain_ = std::move(physical4);
        physical_output_->queue_ = display;
        physical_output_->restriction_ = physical_output;
        physical_output_->window_ = window;
        physical_output_->request_ = *description;
        physical_output_->description_ = actual;
      }
      *output = wrapped.Detach();
      creation_.store(Creation::VIRTUAL_PUBLISHED);
      return S_OK;
    };

    constexpr UINT UNSUPPORTED_FLAGS = DXGI_SWAP_CHAIN_FLAG_HW_PROTECTED | DXGI_SWAP_CHAIN_FLAG_RESTRICTED_CONTENT
                                       | DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY | DXGI_SWAP_CHAIN_FLAG_FOREGROUND_LAYER;
    const bool can_try_display = can_wrap && (fullscreen == nullptr || fullscreen->Windowed)
                                 && !description->Stereo && description->SampleDesc.Count == 1
                                 && description->BufferCount >= 2 && description->BufferCount <= DXGI_MAX_SWAP_CHAIN_BUFFERS
                                 && (description->SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD
                                     || description->SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL)
                                 && (description->Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0
                                 && (description->Flags & UNSUPPORTED_FLAGS) == 0;
    if (physical_output_ != nullptr && physical_output_->chain_ != nullptr) {
      DXGI_SWAP_CHAIN_DESC1 actual{};
      Microsoft::WRL::ComPtr<ID3D12Device> display_device;
      const bool same_restriction = physical_output == nullptr && physical_output_->restriction_ == nullptr;
      const auto same_description = [](const DXGI_SWAP_CHAIN_DESC1& first, const DXGI_SWAP_CHAIN_DESC1& second) {
        return first.Width == second.Width && first.Height == second.Height && first.Format == second.Format
            && first.Stereo == second.Stereo && first.SampleDesc.Count == second.SampleDesc.Count
            && first.SampleDesc.Quality == second.SampleDesc.Quality && first.BufferUsage == second.BufferUsage
            && first.BufferCount == second.BufferCount && first.Scaling == second.Scaling
            && first.SwapEffect == second.SwapEffect && first.AlphaMode == second.AlphaMode && first.Flags == second.Flags;
      };
      if (!can_try_display || physical_output_->window_ != window
          || (!same_restriction && !SameObject(physical_output, physical_output_->restriction_.Get()))
          || !same_description(*description, physical_output_->request_)
          || FAILED(physical_output_->chain_->GetDesc1(&actual))
          || !same_description(actual, physical_output_->description_)
          || FAILED(physical_output_->queue_->GetDevice(IID_PPV_ARGS(&display_device)))
          || !SameObject(producer_device.Get(), display_device.Get(), identify_)) {
        creation_.store(Creation::CLOSED);
#if defined(NR_NEXUS_DEV_CONTROL)
        // Report the rejected contract without retrying a COM or SDK call.
        RetainedFactoryResult reason{.stage = "description-or-device", .factory_hr = DXGI_ERROR_INVALID_CALL};
        const auto difference = [&](const DXGI_SWAP_CHAIN_DESC1& expected, const DXGI_SWAP_CHAIN_DESC1& observed) {
          const auto compare = [&](const char* field, UINT before, UINT now) {
            if (before != now && reason.field == nullptr) {
              reason.field = field;
              reason.expected = before;
              reason.observed = now;
            }
          };
          compare("Width", expected.Width, observed.Width);
          compare("Height", expected.Height, observed.Height);
          compare("Format", expected.Format, observed.Format);
          compare("Stereo", expected.Stereo, observed.Stereo);
          compare("SampleCount", expected.SampleDesc.Count, observed.SampleDesc.Count);
          compare("SampleQuality", expected.SampleDesc.Quality, observed.SampleDesc.Quality);
          compare("BufferUsage", expected.BufferUsage, observed.BufferUsage);
          compare("BufferCount", expected.BufferCount, observed.BufferCount);
          compare("Scaling", expected.Scaling, observed.Scaling);
          compare("SwapEffect", expected.SwapEffect, observed.SwapEffect);
          compare("AlphaMode", expected.AlphaMode, observed.AlphaMode);
          compare("Flags", expected.Flags, observed.Flags);
        };
        if (!can_wrap) {
          reason.rejection = "producer-or-output";
        } else if (!can_try_display) {
          reason.rejection = (fullscreen != nullptr && !fullscreen->Windowed ? "fullscreen" : "display-contract");
          difference(physical_output_->request_, *description);
        } else if (physical_output_->window_ != window) {
          reason.rejection = "window";
        } else if (!same_description(*description, physical_output_->request_)) {
          reason.rejection = "sdk-request";
          difference(physical_output_->request_, *description);
        } else if (actual.SampleDesc.Count == 0) {
          reason.rejection = (same_restriction ? "physical-query" : "restriction-or-query");
        } else if (!same_description(actual, physical_output_->description_)) {
          reason.rejection = "physical-output";
          difference(physical_output_->description_, actual);
        } else {
          reason.rejection = "display-device";
        }
        retained_result_.store(reason, std::memory_order_relaxed);
        return DXGI_ERROR_INVALID_CALL;
#else
        return finish("description-or-device", DXGI_ERROR_INVALID_CALL);
#endif
      }
      if (sdk_native_) {
        // Returning an existing DXGI target cannot change its queue. Intel
        // must be able to use the actual queue supplied at physical creation.
        if (!SameObject(producer.Get(), physical_output_->queue_.Get(), identify_)) {
          // Intel created a new producer for this context. Keep the HWND's
          // original display queue and return a synchronous transport, if supplied.
          if ((allow_sdk_queue_relay_ || require_sdk_queue_relay_) && wrap_output_ != nullptr) {
            const auto result = try_wrap(physical_output_->chain_.Get(), physical_output_->queue_.Get(), false);
            if (result == S_OK) {
              native_producer_ = producer;
              return finish("sync-relay", S_OK, result);
            }
            creation_.store(Creation::CLOSED);
            return finish("sync-relay", DXGI_ERROR_UNSUPPORTED, result);
          }
          creation_.store(Creation::CLOSED);
          return finish("different-queue", DXGI_ERROR_UNSUPPORTED);
        }
        if (require_sdk_queue_relay_) {
          creation_.store(Creation::CLOSED);
          return finish("relay-requires-independent-queue", DXGI_ERROR_UNSUPPORTED);
        }
        const auto result = physical_output_->chain_->QueryInterface(IID_PPV_ARGS(output));
        if (SUCCEEDED(result)) native_producer_ = producer;
        creation_.store(SUCCEEDED(result) ? Creation::NATIVE_PUBLISHED : Creation::CLOSED);
        return finish("direct-return", result);
      }
      const auto result = try_wrap(physical_output_->chain_.Get(), physical_output_->queue_.Get(), false);
      if (result != S_OK) {
        creation_.store(Creation::CLOSED);
        return finish("staged-wrap", FAILED(result) ? result : DXGI_ERROR_UNSUPPORTED, result);
      }
      return finish("staged-wrap", S_OK, result);
    }
    if (require_sdk_queue_relay_ && (!sdk_native_ || !can_try_display || physical_output_ == nullptr
                                    || !physical_output_->ManagedHandoff() || wrap_output_ == nullptr)) {
      creation_.store(Creation::CLOSED);
      return DXGI_ERROR_UNSUPPORTED;
    }
    const auto create_unpublished = [&](IUnknown* queue, Microsoft::WRL::ComPtr<IDXGISwapChain1>* chain) noexcept {
      auto* proxy = (physical_output_ != nullptr ? physical_output_->Proxy() : nullptr);
      // Intel waits for a virtual slot. Only the game's original request
      // decides whether the application or the SL pacer owns physical latency.
      auto physical = *description;
      if (proxy != nullptr && physical_output_->ProxyPacesLatency()) {
        physical.Flags &= ~DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
      }
      const auto result = (proxy != nullptr
          ? proxy->Create(original_.Get(), queue, window, &physical, fullscreen, physical_output, chain->GetAddressOf())
          : create_physical_(original_.Get(), queue, window, description, fullscreen, physical_output, chain->GetAddressOf()));
      if (SUCCEEDED(result) && *chain != nullptr && external_receiver_ != nullptr
          && external_receiver_(window, chain->Get())) {
        // Leave the external receiver to its owner and end this private
        // creation attempt before assigning a writer or starting a worker.
        chain->Reset();
        external_receiver_refused_.store(true);
        creation_.store(Creation::CLOSED);
        return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
      }
      return result;
    };
    if (sdk_native_ && !require_sdk_queue_relay_) {
      if (!can_try_display || physical_output_ == nullptr) {
        creation_.store(Creation::CLOSED);
        return DXGI_ERROR_UNSUPPORTED;
      }
      Microsoft::WRL::ComPtr<IDXGISwapChain1> native;
      const auto result = create_unpublished(device_or_queue, std::addressof(native));
      creation_.store(Creation::CLOSED);
      if (FAILED(result)) return result;
      Microsoft::WRL::ComPtr<IDXGISwapChain4> native4;
      DXGI_SWAP_CHAIN_DESC1 actual{};
      HWND actual_window = nullptr;
      if (native == nullptr || FAILED(native.As(&native4)) || FAILED(native4->GetHwnd(&actual_window))
          || actual_window != window || FAILED(native4->GetDesc1(&actual))) return DXGI_ERROR_UNSUPPORTED;

      physical_output_->chain_ = std::move(native4);
      physical_output_->queue_ = producer;
      native_producer_ = producer;
      physical_output_->restriction_ = physical_output;
      physical_output_->window_ = window;
      physical_output_->request_ = *description;
      physical_output_->description_ = actual;
      *output = native.Detach();
      creation_.store(Creation::NATIVE_PUBLISHED);
      return result;
    }
    if (can_try_display) {
      D3D12_FEATURE_DATA_COMMAND_QUEUE_PRIORITY high_priority{
          .CommandListType = D3D12_COMMAND_LIST_TYPE_DIRECT,
          .Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH,
      };
      const bool supports_high = high_priority_display_queue_
                                 && SUCCEEDED(producer_device->CheckFeatureSupport(
                                     D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, &high_priority, sizeof(high_priority)))
                                 && high_priority.PriorityForTypeIsSupported;
      for (const auto priority : {D3D12_COMMAND_QUEUE_PRIORITY_HIGH, D3D12_COMMAND_QUEUE_PRIORITY_NORMAL}) {
        if (priority == D3D12_COMMAND_QUEUE_PRIORITY_HIGH && !supports_high) continue;
        const D3D12_COMMAND_QUEUE_DESC display_description{
            .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
            .Priority = priority,
            .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
            .NodeMask = producer_description.NodeMask,
        };
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> display;
        if (FAILED(producer_device->CreateCommandQueue(&display_description, IID_PPV_ARGS(&display)))
            || display == nullptr) continue;
        Microsoft::WRL::ComPtr<IDXGISwapChain1> candidate;
        const auto result = create_unpublished(display.Get(), std::addressof(candidate));
        if (RefusedExternalReceiver()) return result;
        if (SUCCEEDED(result) && candidate != nullptr && try_wrap(candidate.Get(), display.Get(), true) == S_OK) {
          if (require_sdk_queue_relay_) {
            native_producer_ = producer;
          }
          return result;
        }
        if (physical_output_ != nullptr && physical_output_->Proxy() != nullptr) {
          creation_.store(Creation::CLOSED);
          return FAILED(result) ? result : DXGI_ERROR_UNSUPPORTED;
        }
        // The HWND accepts one flip chain. Release this unpublished chain and
        // its display queue before trying the next compatible path.
      }
    }

    if (require_sdk_queue_relay_ || (physical_output_ != nullptr && physical_output_->Proxy() != nullptr)) {
      creation_.store(Creation::CLOSED);
      return DXGI_ERROR_UNSUPPORTED;
    }

    Microsoft::WRL::ComPtr<IDXGISwapChain1> physical;
    const auto result = create_unpublished(device_or_queue, std::addressof(physical));
    if (RefusedExternalReceiver()) return result;
    if (FAILED(result)) {
      physical.Reset();
      creation_.store(Creation::AVAILABLE);
      return result;
    }
    if (physical == nullptr) {
      creation_.store(Creation::PHYSICAL_CLAIMED);
      return E_UNEXPECTED;
    }

    if (can_wrap) {
      const auto wrap_result = try_wrap(physical.Get(), producer.Get(), true);
      if (wrap_result == S_OK) return result;
      if (FAILED(wrap_result)) {
        creation_.store(Creation::PHYSICAL_CLAIMED);
        return wrap_result;
      }
    }

    *output = physical.Detach();
    creation_.store(Creation::PHYSICAL_CLAIMED);
    return result;
  }

  HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindow(IUnknown*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                                         IDXGIOutput*, IDXGISwapChain1** output) override {
    return RejectCreation(output);
  }
  HRESULT STDMETHODCALLTYPE GetSharedResourceAdapterLuid(HANDLE resource, LUID* luid) override {
    return original_->GetSharedResourceAdapterLuid(resource, luid);
  }
  HRESULT STDMETHODCALLTYPE RegisterStereoStatusWindow(HWND window, UINT message, DWORD* cookie) override {
    return original_->RegisterStereoStatusWindow(window, message, cookie);
  }
  HRESULT STDMETHODCALLTYPE RegisterStereoStatusEvent(HANDLE event, DWORD* cookie) override {
    return original_->RegisterStereoStatusEvent(event, cookie);
  }
  void STDMETHODCALLTYPE UnregisterStereoStatus(DWORD cookie) override { original_->UnregisterStereoStatus(cookie); }
  HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusWindow(HWND window, UINT message, DWORD* cookie) override {
    return original_->RegisterOcclusionStatusWindow(window, message, cookie);
  }
  HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusEvent(HANDLE event, DWORD* cookie) override {
    return original_->RegisterOcclusionStatusEvent(event, cookie);
  }
  void STDMETHODCALLTYPE UnregisterOcclusionStatus(DWORD cookie) override { original_->UnregisterOcclusionStatus(cookie); }
  HRESULT STDMETHODCALLTYPE CreateSwapChainForComposition(IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*,
                                                          IDXGISwapChain1** output) override {
    return RejectCreation(output);
  }

  UINT STDMETHODCALLTYPE GetCreationFlags() override {
    return (factory3_ != nullptr ? factory3_->GetCreationFlags() : 0);
  }
  HRESULT STDMETHODCALLTYPE EnumAdapterByLuid(LUID luid, REFIID iid, void** adapter) override {
    if (factory4_ == nullptr) return E_NOINTERFACE;
    return factory4_->EnumAdapterByLuid(luid, iid, adapter);
  }
  HRESULT STDMETHODCALLTYPE EnumWarpAdapter(REFIID iid, void** adapter) override {
    if (factory4_ == nullptr) return E_NOINTERFACE;
    return factory4_->EnumWarpAdapter(iid, adapter);
  }
  HRESULT STDMETHODCALLTYPE CheckFeatureSupport(DXGI_FEATURE feature, void* data, UINT size) override {
    if (factory5_ == nullptr) return E_NOINTERFACE;
    return factory5_->CheckFeatureSupport(feature, data, size);
  }
  HRESULT STDMETHODCALLTYPE EnumAdapterByGpuPreference(UINT index, DXGI_GPU_PREFERENCE preference,
                                                        REFIID iid, void** adapter) override {
    if (factory6_ == nullptr) return E_NOINTERFACE;
    return factory6_->EnumAdapterByGpuPreference(index, preference, iid, adapter);
  }
  HRESULT STDMETHODCALLTYPE RegisterAdaptersChangedEvent(HANDLE event, DWORD* cookie) override {
    if (factory7_ == nullptr) return E_NOINTERFACE;
    return factory7_->RegisterAdaptersChangedEvent(event, cookie);
  }
  HRESULT STDMETHODCALLTYPE UnregisterAdaptersChangedEvent(DWORD cookie) override {
    if (factory7_ == nullptr) return E_NOINTERFACE;
    return factory7_->UnregisterAdaptersChangedEvent(cookie);
  }

 private:
  enum class Creation { AVAILABLE, CREATING, PHYSICAL_CLAIMED, VIRTUAL_PUBLISHED, NATIVE_PUBLISHED, CLOSED };

  ~Factory() {
    // The staging swapchain retains its factory through worker shutdown and
    // the last display copy. Its successor may borrow this target afterwards.
    if (owns_physical_output_) {
      physical_output_->presenter_attached_.store(false, std::memory_order_release);
    }
  }

  template <typename SwapChain>
  static HRESULT RejectCreation(SwapChain** output) noexcept {
    // This factory is private to the SDK's one HWND creation path.
    if (output != nullptr) {
      *output = nullptr;
    }
    return DXGI_ERROR_INVALID_CALL;
  }

  static bool SameObject(IUnknown* first, IUnknown* second, DeviceIdentity identify = nullptr) noexcept {
    if (first == second) return first != nullptr;
    if (first == nullptr || second == nullptr) return false;
    if (identify != nullptr) {
      const auto* first_identity = identify(first);
      return first_identity != nullptr && first_identity == identify(second);
    }
    Microsoft::WRL::ComPtr<IUnknown> first_identity;
    Microsoft::WRL::ComPtr<IUnknown> second_identity;
    return SUCCEEDED(first->QueryInterface(IID_PPV_ARGS(&first_identity))) && first_identity != nullptr
           && SUCCEEDED(second->QueryInterface(IID_PPV_ARGS(&second_identity))) && first_identity == second_identity;
  }

  std::atomic_ulong references_{1};
  std::atomic<Creation> creation_{Creation::AVAILABLE};
  const HWND window_;
  const Microsoft::WRL::ComPtr<IDXGIFactory2> original_;
  Microsoft::WRL::ComPtr<IDXGIFactory3> factory3_;
  Microsoft::WRL::ComPtr<IDXGIFactory4> factory4_;
  Microsoft::WRL::ComPtr<IDXGIFactory5> factory5_;
  Microsoft::WRL::ComPtr<IDXGIFactory6> factory6_;
  Microsoft::WRL::ComPtr<IDXGIFactory7> factory7_;
  const Microsoft::WRL::ComPtr<IDXGIOutput> bound_output_;
  const Microsoft::WRL::ComPtr<ID3D12Device> expected_device_;
  const CreatePhysical create_physical_;
  const WrapOutput wrap_output_;
  const std::shared_ptr<void> wrap_context_;
  const DeviceIdentity identify_;
  const bool high_priority_display_queue_;
  const std::shared_ptr<PhysicalOutput> physical_output_;
  const bool sdk_native_;
  const bool allow_sdk_queue_relay_;
  const bool require_sdk_queue_relay_;
  const bool retaining_output_;
  const ExternalReceiver external_receiver_;
  std::atomic_bool external_receiver_refused_{false};
  std::atomic<RetainedFactoryResult> retained_result_{};
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> native_producer_;
  bool owns_physical_output_ = false;
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_output
