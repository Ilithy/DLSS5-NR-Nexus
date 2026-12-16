#define RESHADE_ADDON 1
#define NR_NEXUS_TEST_NATIVE_SDK_CLOCK
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <include/reshade.hpp>
#include "d3d12_test_gpu.hpp"
#include <fg_xefg.hpp>
#include <fg_native_options.hpp>

std::string interval_diagnostic;
size_t sdk_present_diagnostics = 0;
#ifndef FG_XEFG_TEST_CUSTOM_LOGGER
extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char* message) {
  if (std::strstr(message, "DLSS5 FG interval ") != nullptr) {
    interval_diagnostic = message;
  }
  if (std::strstr(message, "present_handoff event=sdk_present_return") != nullptr) {
    ++sdk_present_diagnostics;
  }
}
#endif

namespace {
using Microsoft::WRL::ComPtr;
using d3d12_test::Check;
using d3d12_test::Gpu;
namespace fg = renodx::addons::dlss5::fg;
namespace xefg = fg::xefg;
namespace adapter = xefg::internal;
namespace submission = renodx::addons::dlss5::submission;
using renodx::addons::dlss5::FenceRef;
using Hooks = adapter::SdkHooks<0>;
constexpr int32_t HUDLESS = 0, DEPTH = 1, MOTION = 2, BACKBUFFER = 4;
constexpr int32_t UNTIL_NEXT_PRESENT = 0, ONLY_NOW = 1;

void TestDiagnosticBudgets() {
  adapter::ContractTrace<int> trace;
  uint32_t emitted = 0;
  for (uint32_t id = 1; id <= 3; ++id) emitted += trace.Observe(id, 7);
  Check(emitted == 3 && trace.frame_samples == 3 && trace.change_samples == 0,
        "resource diagnostic emits at most three initial frame samples");
  for (int value = 8; value < 20; ++value) emitted += trace.Observe(3, value);
  Check(trace.change_samples == 8 && emitted == 11,
        "resource diagnostic emits at most eight contract changes");
  Check(!trace.Observe(3, 20), "resource diagnostic budget suppresses later changes");

  adapter::ContractTrace<std::array<int64_t, 3>> ui_trace;
  Check(ui_trace.Observe(0, {1, 0, 1}), "UI diagnostic emits its first state");
  for (int status = 1; status <= 8; ++status) {
    Check(ui_trace.Observe(0, {status + 1, 0, status + 1}),
          "UI diagnostic emits each bounded state change");
  }
  Check(ui_trace.frame_samples == 1 && ui_trace.change_samples == 8
            && !ui_trace.Observe(0, {99, 0, 99}),
        "UI diagnostic budget is one initial sample plus eight changes");
}
sl::Result options_result = sl::Result::eOk;
uint32_t options_calls = 0;
uint32_t options_events = 0;
bool last_options_enabled = true;
sl::Result FakeOptions(const sl::ViewportHandle&, const sl::DLSSGOptions&) {
  ++options_calls;
  return options_result;
}
void OptionsChanged(bool enabled) noexcept {
  ++options_events;
  last_options_enabled = enabled;
}
struct SdkCall {
  void* context;
  ID3D12CommandList* list;
  uint32_t id;
  xefg::abi::Resource resource;
};
std::vector<SdkCall> sdk_calls;
std::vector<fg::FrameInput> service_calls;
int32_t sdk_status = 0;
bool policy = true;
bool service_observed_pending = true;
fg::Result service_outcome = fg::Result::SUBMITTED;
std::vector<fg::Result> observed_display_results;
bool Requested() noexcept { return policy; }
bool Prepare(ID3D12GraphicsCommandList*) noexcept { return true; }
fg::Result Service(const fg::FrameInput& input) noexcept {
  service_observed_pending &= xefg::CurrentResult() == fg::Result::PENDING;
  observed_display_results.push_back(xefg::DisplayResult());
  service_calls.push_back(input);
  return (input.depth != nullptr && input.motion != nullptr && input.has_constants
      ? service_outcome : fg::Result::NOT_SERVED);
}
int32_t FakeInit(void*, ID3D12CommandQueue*, const xefg::abi::Init*) { return sdk_status; }
int32_t FakeResource(void* context, ID3D12CommandList* list, uint32_t id, const xefg::abi::Resource* resource) {
  if (resource != nullptr) sdk_calls.push_back({context, list, id, *resource});
  return sdk_status;
}
int32_t FakeConstants(void*, uint32_t, const xefg::abi::Constants*) { return sdk_status; }
int32_t FakeId(void*, uint32_t) { return sdk_status; }
std::atomic_bool receipt_device_destroyed{false};
std::atomic_bool receipt_device_release_unlocked{false};
// CPU receipt tests supply captured identities explicitly; the Bridge WARP
// fixture separately checks real D3D11 GetDevice capture and source matching.
struct ReceiptDeviceIdentity : IUnknown {
  ULONG references = 1;
  bool supports_device11 = true;
  bool supports_device12 = false;
  HRESULT device11_query_result = S_OK;
  HRESULT device12_query_result = S_OK;
  bool null_device11_interface = false;
  bool null_device12_interface = false;
  ComPtr<IUnknown> native_identity;
  uint32_t device11_queries = 0;
  uint32_t device12_queries = 0;
  void (*on_destroy)() = nullptr;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (iid == __uuidof(renodx::utils::directx::ReShadeRetrieveBaseInterface) && native_identity != nullptr) {
      return native_identity->QueryInterface(IID_IUnknown, output);
    }
    if (iid == __uuidof(ID3D11Device)) {
      ++device11_queries;
      if (supports_device11 && (FAILED(device11_query_result) || null_device11_interface)) return device11_query_result;
    }
    if (iid == __uuidof(ID3D12Device)) {
      ++device12_queries;
      if (supports_device12 && (FAILED(device12_query_result) || null_device12_interface)) return device12_query_result;
    }
    if (iid != IID_IUnknown && !(iid == __uuidof(ID3D11Device) && supports_device11)
        && !(iid == __uuidof(ID3D12Device) && supports_device12)) return E_NOINTERFACE;
    *output = this;
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references;
    if (remaining == 0) {
      if (on_destroy != nullptr) on_destroy();
      delete this;
    }
    return remaining;
  }
};
struct ReceiptSwapchain : IDXGISwapChain3 {
  ULONG references = 1;
  uint32_t get_device_calls = 0;
  ComPtr<IUnknown> reported_device;
  ComPtr<IDXGISwapChain> native_swapchain;
  ComPtr<IUnknown> reported_device12;
  ComPtr<IUnknown> current_back_buffer;
  HRESULT device11_result = S_OK;
  HRESULT device12_result = S_OK;
  bool null_device11 = false;
  bool null_device12 = false;
  HRESULT (*present_callback)(ReceiptSwapchain*, UINT, UINT) = nullptr;
  explicit ReceiptSwapchain(IUnknown* device, IDXGISwapChain* native = nullptr)
      : reported_device(device), native_swapchain(native) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** output) override {
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    if (iid == __uuidof(renodx::utils::directx::ReShadeRetrieveBaseInterface) && native_swapchain != nullptr) {
      return native_swapchain->QueryInterface(__uuidof(IDXGISwapChain), output);
    }
    if (iid == __uuidof(IDXGISwapChain3) && current_back_buffer != nullptr) {
      *output = static_cast<IDXGISwapChain3*>(this);
      AddRef();
      return S_OK;
    }
    if (iid != IID_IUnknown && iid != __uuidof(IDXGIObject) && iid != __uuidof(IDXGIDeviceSubObject)
        && iid != __uuidof(IDXGISwapChain)) return E_NOINTERFACE;
    *output = static_cast<IDXGISwapChain*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = --references;
    if (remaining == 0) {
      delete this;
    }
    return remaining;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** output) override {
    ++get_device_calls;
    if (output == nullptr) return E_POINTER;
    *output = nullptr;
    IUnknown* device = nullptr;
    HRESULT result = S_OK;
    bool null_device = false;
    if (iid == __uuidof(ID3D11Device)) {
      device = reported_device.Get();
      result = device11_result;
      null_device = null_device11;
    } else if (iid == __uuidof(ID3D12Device)) {
      device = reported_device12.Get();
      result = device12_result;
      null_device = null_device12;
    }
    if (FAILED(result) || null_device) return result;
    if (device == nullptr) return E_NOINTERFACE;
    // The identity-only MOCK supports the IUnknown methods used by capture;
    // no D3D device method or GPU operation is emulated or executed.
    *output = device;
    device->AddRef();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Present(UINT interval, UINT flags) override {
    return (present_callback != nullptr ? present_callback(this, interval, flags) : E_NOTIMPL);
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(UINT index, REFIID iid, void** output) override {
    return (index == 0 && current_back_buffer != nullptr ? current_back_buffer->QueryInterface(iid, output) : E_NOTIMPL);
  }
  HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL*, IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetHwnd(HWND*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Present1(UINT, UINT, const DXGI_PRESENT_PARAMETERS*) override { return E_NOTIMPL; }
  BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
  HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetSourceSize(UINT, UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetSourceSize(UINT*, UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT*) override { return E_NOTIMPL; }
  HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return nullptr; }
  HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
  UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return 0; }
  HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*) override {
    return E_NOTIMPL;
  }
};
xefg::BridgeSourceIdentity receipt_source;
bool receipt_source_available = true;
uint32_t receipt_candidates = 1;
uint32_t receipt_device12_matches = 1;
int32_t receipt_sdk_status = 0;
void (*receipt_during_sdk)() = nullptr;
#if defined(NR_NEXUS_DEV_CONTROL)
void (*receipt_after_sdk_observer)() = nullptr;
bool receipt_after_sdk_observer_pending = false;
#endif
IUnknown* receipt_proxy = nullptr;  // Borrowed only across the mock SDK callback.
IUnknown* receipt_secondary_proxy = nullptr;
IDXGISwapChain* receipt_inner_source = nullptr;
void* receipt_context_handle = nullptr;
xefg::abi::PresentStatus receipt_present_status{.frames_presented = 1};
int32_t receipt_present_status_result = 0;
void (*receipt_during_present_status)() = nullptr;
xefg::BridgeSourceObservation ObserveReceiptSource(uintptr_t device11) noexcept {
  xefg::BridgeSourceObservation observation{.queried_device11 = device11,
      .state = xefg::BridgeSnapshotState::RUNTIME_BUSY};
  if (!receipt_source_available) return observation;
  observation.state = xefg::BridgeSnapshotState::LOCKED;
  observation.candidates = receipt_candidates;
  if (receipt_source.device11 == device11) {
    observation.identity = receipt_source;
    observation.matches = 1;
  } else {
    observation.identity.device11 = device11;
  }
  return observation;
}
xefg::BridgeSourceObservation ObserveReceiptD3D12Source(uintptr_t device12) noexcept {
#if defined(NR_NEXUS_DEV_CONTROL)
  if (receipt_after_sdk_observer_pending && receipt_after_sdk_observer != nullptr) {
    receipt_after_sdk_observer_pending = false;
    receipt_after_sdk_observer();
  }
#endif
  xefg::BridgeSourceObservation observation{.state = xefg::BridgeSnapshotState::RUNTIME_BUSY,
      .queried_device12 = device12};
  if (!receipt_source_available) return observation;
  observation.state = xefg::BridgeSnapshotState::LOCKED;
  observation.candidates = receipt_device12_matches;
  if (receipt_source.device11 == 0 && receipt_source.device12 == device12) {
    observation.matches = receipt_device12_matches;
    if (receipt_device12_matches == 1) observation.identity = receipt_source;
  }
  observation.identity.device12 = device12;
  return observation;
}
int32_t FakeReceiptPresentStatus(void*, xefg::abi::PresentStatus* status) {
  *status = receipt_present_status;
  if (receipt_during_present_status != nullptr) {
    std::exchange(receipt_during_present_status, nullptr)();
  }
  return receipt_present_status_result;
}
int32_t ReceiptSdkCall() {
  Check(!xefg::QueryBridgeOff(receipt_source).available, "old Off cannot authorize while the SDK contract call is in flight");
  if (receipt_during_sdk != nullptr) {
    receipt_during_sdk();
  }
  return receipt_sdk_status;
}
int32_t FakeReceiptEnable(void*, uint32_t) {
  const auto status = ReceiptSdkCall();
#if defined(NR_NEXUS_DEV_CONTROL)
  receipt_after_sdk_observer_pending = receipt_after_sdk_observer != nullptr;
#endif
  return status;
}
int32_t FakeReceiptInit(void*, ID3D12CommandQueue*, const xefg::abi::Init*) { return ReceiptSdkCall(); }
int32_t FakeReceiptInitDesc(void*, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*,
    ID3D12CommandQueue*, IDXGIFactory2*, const xefg::abi::Init*) { return ReceiptSdkCall(); }
int32_t FakeReceiptGetSwapchain(void*, REFIID iid, void** output) {
  const auto status = ReceiptSdkCall();
  if (status != 0 || receipt_proxy == nullptr) return status;
  return receipt_proxy->QueryInterface(iid, output);
}
int32_t FakeReceiptDestroy(void*) { return ReceiptSdkCall(); }
uint32_t fake_present_calls = 0;
bool fake_present_owns_stream = false;
HRESULT STDMETHODCALLTYPE FakePresent(IDXGISwapChain*, UINT, UINT) {
  ++fake_present_calls;
  fake_present_owns_stream = xefg::OwnsStream();
  return S_OK;
}
HRESULT STDMETHODCALLTYPE FakeSourcePresent(IDXGISwapChain* swapchain, UINT interval, UINT flags) {
  return swapchain->Present(interval, flags);
}
HRESULT STDMETHODCALLTYPE FailedReceiptPresent(IDXGISwapChain*, UINT, UINT) { return E_FAIL; }
HRESULT STDMETHODCALLTYPE OccludedReceiptPresent(IDXGISwapChain*, UINT, UINT) { return DXGI_STATUS_OCCLUDED; }
HRESULT STDMETHODCALLTYPE FakePresent1(IDXGISwapChain1* swapchain, UINT interval, UINT flags,
                                      const DXGI_PRESENT_PARAMETERS*) {
  return adapter::ProxyHooks<0>::Present(swapchain, interval, flags);
}
struct Session {
  Gpu* gpu;
  ComPtr<IDXGISwapChain3> proxy;
  void* handle = this;
  std::shared_ptr<adapter::Context> context;
  uint32_t extent_left = 1;
  uint32_t extent_top = 2;
  uint32_t extent_width = 4;
  uint32_t extent_height = 3;
  bool sdk_closed = false;
  explicit Session(Gpu* value, int32_t ui_mode = 0, uint32_t init_flags = 17,
                   DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM,
                   ID3D12CommandQueue* sdk_queue_without_application = nullptr,
                   IDXGISwapChain3* sdk_output = nullptr)
      : gpu(value), proxy(sdk_output != nullptr ? ComPtr<IDXGISwapChain3>(sdk_output) : value->Swapchain(format)) {
    const bool has_application = sdk_queue_without_application == nullptr;
    xefg::abi::Init init{.application_swapchain = (has_application ? proxy.Get() : nullptr),
        .flags = init_flags, .max_interpolated = 1, .ui_mode = ui_mode};
    auto* sdk_queue = (has_application ? gpu->queue.Get() : sdk_queue_without_application);
    Check(Hooks::Init(handle, sdk_queue, &init) == 0, "SDK init");
    context = adapter::state.contexts.at(handle);
    context->proxy_identity = adapter::Identity(proxy.Get());
    context->enabled = true;
    context->ui_composition = true;
    adapter::RefreshOwnership();
  }
  void CloseSdk() {
    const auto previous_output = context->output_identity;
    Check(context->presents_in_flight == 0 && context->present_colors.empty()
              && previous_output && renodx::addons::dlss5::output_framerate::IsCurrentOutput(previous_output),
          "close an idle SDK fixture with its live output still registered");
    Check(Hooks::Destroy(handle) == 0, "SDK fixture Destroy reaches the application hook");
    {
      const std::shared_lock lock(adapter::state.mutex);
      Check(!adapter::state.contexts.contains(handle), "closed SDK context no longer matches another output");
    }
    Check(!renodx::addons::dlss5::output_framerate::IsCurrentOutput(previous_output),
          "closed SDK fixture retires its old output generation");
    sdk_closed = true;
  }
  ~Session() {
    if (sdk_closed) return;
    // Some fixtures do not install an SDK Destroy callback. Do not leave a dead proxy's
    // recycled COM identity eligible for another session's Present.
    context->enabled = false;
    context->proxy_identity = 0;
    adapter::RefreshOwnership();
  }
  xefg::abi::Resource Tag(uint32_t id, int32_t type, ID3D12Resource* resource, int32_t validity = UNTIL_NEXT_PRESENT) {
    const xefg::abi::Resource data{.type = type, .validity = validity,
        .base = {extent_left, extent_top}, .size = {extent_width, extent_height},
        .resource = resource, .state = D3D12_RESOURCE_STATE_COMMON};
    Check(Hooks::Resource(handle, gpu->list.Get(), id, &data) == sdk_status, "SDK resource result forwarding");
    Check(data.resource == resource && data.validity == validity, "caller tag mutated");
    return data;
  }
  void Guides(uint32_t id, ID3D12Resource* depth, ID3D12Resource* motion) {
    Tag(id, DEPTH, depth);
    Tag(id, MOTION, motion);
    const xefg::abi::Constants constants{.jitter_x = .25f, .jitter_y = -.5f,
        .motion_scale_x = 8.f, .motion_scale_y = -8.f, .frame_time_ms = 16.5f};
    Check(Hooks::Constants(handle, id, &constants) == sdk_status, "SDK constants result forwarding");
  }
  void Present(uint32_t id, UINT flags = 0) {
    Check(Hooks::PresentId(handle, id) == sdk_status, "SDK present id result forwarding");
    Check(SUCCEEDED(adapter::ProxyHooks<0>::Present(proxy.Get(), 0, flags)), "proxy present forwarding");
  }
};


void TestStockOffSourceTurn(Gpu* gpu, const Session& session) {
  namespace outputs = renodx::addons::dlss5::output_framerate;
  struct HostSwapchain : ReceiptSwapchain {
    explicit HostSwapchain(IUnknown* color) : ReceiptSwapchain(nullptr) { current_back_buffer = color; }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* width, UINT* height) override {
      *width = 8;
      *height = 8;
      return S_OK;
    }
  };
  const auto buffer = adapter::CurrentPresentColor(session.proxy.Get());
  const auto color = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(buffer.Get()));
  const auto queue = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(gpu->queue.Get()));
  auto& context = *session.context;
  ComPtr<HostSwapchain> host;
  host.Attach(new HostSwapchain(buffer.Get()));
  const auto owner = reinterpret_cast<uintptr_t>(&session);
  outputs::RegisterPresentOutput(owner, reinterpret_cast<uintptr_t>(context.device_identity.Get()),
      context.proxy_identity, std::array{color});
  auto source = std::make_shared<adapter::BridgeSourceSwapchain>();
  source->owner = owner;
  source->identity = context.proxy_identity;
  source->stock_host = host.Get();
  adapter::state.bridge_swapchains.emplace(owner, source);
  const auto output = outputs::MatchPresentOutput(owner, color);
  const auto physical = outputs::MatchPresentColorOwner(output, color);
  Check(output.swapchain == context.proxy_identity && physical.swapchain == owner
          && output != physical, "distinct SDK receiver view and original stock host owner");
  const auto native = xefg::QueryOrdinaryPresent(context.proxy_identity, color, output);
  const auto writer = xefg::QueryOrdinaryPresent(owner, color, output);
  Check(native.allowed && writer.allowed && writer.requires_off_turn, "stock guarded path exercises the real SDK ownership requirement");
  namespace input = renodx::addons::dlss5::fg::input;
  const auto receiver = reinterpret_cast<uintptr_t>(session.handle);
  input::route.Configure(input::Source::XESS_FG);
  input::route.Attach(owner);
  const auto ticket = input::route.Begin(input::Source::XESS_FG, receiver);
  Check(xefg::QueryOrdinaryPresent(owner, color, output) == writer, "pending input cannot bypass the SDK turn");
  input::route.Complete(ticket, true, true);
  const auto captured = xefg::QueryOrdinaryPresent(owner, color, output);
  Check(captured.allowed && !captured.requires_off_turn && captured.game_input_generation == ticket.generation,
        "yielded game XeFG receiver lets Nexus record NR before interpolation");
  input::route.Detach(owner, true);
  Check(xefg::TryRecordOrdinaryPresentDelivery(captured, [] {}) == xefg::OrdinaryPresentRecordResult::kOwnerRejected,
        "previous input generation cannot commit to a resized output");
  input::route.Forget(input::Source::XESS_FG, receiver);
  input::route.Complete(input::route.Begin(input::Source::XESS_FG, receiver + 1), true, true);
  Check(xefg::QueryOrdinaryPresent(owner, color, output) == writer, "another receiver does not unlock the SDK turn");
  input::route.Configure(input::Source::NEXUS);
  const auto check = [&](adapter::PresentUpdate update, uint64_t token, bool allow) {
    adapter::BridgeSourcePresent entry(host.Get(), 0);
    entry.update = update;
    entry.stock_host_turn = token;
    Check((xefg::StockOffSourceTurn(native, queue) != 0) == allow
            && (xefg::StockOffSourceTurn(writer, queue) != 0) == allow,
          "stock callback and actual producer alias agree on full-source geometry");
    bool written = false;
    if (allow) {
      Check(xefg::WithOrdinaryPresentCommit(writer, [&] { written = true; }, true, {}, token) && written,
            "one validated stock source executes under the existing final ownership lock");
      written = false;
      context.fresh_id = true;
      Check(!xefg::WithOrdinaryPresentCommit(writer, [&] { written = true; }, true, {}, token) && !written,
            "a concurrently tagged SDK color invalidates the stock write at the final lock");
      context.fresh_id = false;
    }
  };
  RECT part{0, 0, 7, 8};
  RECT full{0, 0, 8, 8};
  POINT offset{1, 0};
  DXGI_PRESENT_PARAMETERS known_full{.DirtyRectsCount = 1, .pDirtyRects = &full};
  DXGI_PRESENT_PARAMETERS known_local{.DirtyRectsCount = 1, .pDirtyRects = &part};
  DXGI_PRESENT_PARAMETERS known_scroll{.pScrollRect = &part, .pScrollOffset = &offset};
  check({}, 1, true);
  check({.present1 = true, .parameters = &known_full}, 2, true);
  check({.present1 = true, .parameters = &known_local}, 3, false);
  check({.present1 = true, .parameters = &known_scroll}, 4, false);
  {
    adapter::BridgeSourcePresent outer(host.Get(), 0);
    outer.update = {.present1 = true, .parameters = &known_scroll};
    check({}, 5, false);
  }
  check({}, 0, false);
  outputs::DestroyPresentOutput(owner);
  xefg::ForgetBridgeSourceSwapchain(owner);
  std::cout << "PASS stock XeFG Off writer uses actual full source and SDK owner aliases\n";
}

void TestColdOrdinaryOffReceipt(Gpu* gpu) {
  Session session(gpu);
  auto& context = *session.context;
  context.enabled = false;
  context.bridge_proxy_ready = true;
  // Real Intel can return a D3D12 object to GetDevice(ID3D11Device).
  const auto device = reinterpret_cast<uintptr_t>(gpu->device.Get());
  context.bridge_proxy_observation = {.device11_result = S_OK, .device12_result = S_OK,
      .returned_device_identity = device, .device11_interface_result = E_NOINTERFACE,
      .device12_interface_result = S_OK, .device12_interface_identity = device, .returned_device_request = 11};
  context.ui_composition = false;
  context.get_status = +[](void*, xefg::abi::PresentStatus* result) -> int32_t {
    *result = {.frames_presented = 1};
    return 0;
  };
  const auto finish = [&](UINT flags, HRESULT result) {
    auto frame = adapter::BeginPresent(session.proxy.Get(), flags);
    Check(frame.context == session.context, "cold Off samples come from the exact SDK proxy");
    adapter::EndPresent(&frame, result);
  };
  Check(context.ordinary_off_epoch == 0, "cold SDK proxy has no explicit Disable receipt");
  finish(DXGI_PRESENT_TEST, S_OK);
  finish(0, DXGI_STATUS_OCCLUDED);
  Check(context.ordinary_off_epoch == 0, "TEST and occlusion cannot establish Off");

  auto older = adapter::BeginPresent(session.proxy.Get(), 0);
  auto newer = adapter::BeginPresent(session.proxy.Get(), 0);
  adapter::EndPresent(&older, S_OK);
  adapter::EndPresent(&newer, S_OK);
  Check(context.ordinary_off_epoch == 0, "overlapping presents cannot certify an exact SDK receipt");

  context.bridge_proxy_observation.device11_interface_result = S_OK;
  finish(0, S_OK);
  Check(context.ordinary_off_epoch == 0, "a genuine D3D11 interface must not enter the native cold route");
  context.bridge_proxy_observation.device11_interface_result = E_NOINTERFACE;
  finish(0, S_OK);
  Check(context.ordinary_off_epoch == context.epoch, "exact cold base-only present establishes SDK Off without SetEnabled");
  TestStockOffSourceTurn(gpu, session);
#ifndef FG_XEFG_TEST_CUSTOM_LOGGER
  const auto log_off = [&](HRESULT status) {
    auto frame = adapter::BeginPresent(session.proxy.Get(), 0);
    auto early = frame.ordinary_off.access;
    early.call = 0;
    xefg::ObserveOrdinaryPresentSubmission(early, {.reason = "submitted", .recording = {1, 1}});
    frame.trace_handoff = false;
    frame.ordinary_claim = xefg::OrdinaryPresentClaim::COVERED;
    const auto count = sdk_present_diagnostics;
    adapter::EndPresent(&frame, status);
    return sdk_present_diagnostics - count;
  };
  Check(log_off(DXGI_STATUS_OCCLUDED) == 1 && context.ordinary_off_logged_epoch == 0,
        "an occluded SDK return remains logged but cannot use the first successful Off sample");
  Check(log_off(S_OK) == 1 && context.ordinary_off_logged_epoch == context.epoch,
        "early ordinary writes cannot hide the first actually accepted Off return");
  Check(log_off(S_OK) == 0 && log_off(E_FAIL) == 1, "steady Off suppresses success repeats, retaining SDK failures");
#endif
  context.ordinary_off_epoch = 0;
  context.get_status = +[](void*, xefg::abi::PresentStatus* result) -> int32_t {
    *result = {.frames_presented = 2, .enabled = 1};
    return 0;
  };
  finish(0, S_OK);
  Check(context.ordinary_off_epoch == 0 && context.bridge_present_fg_on, "actually enabled receipt cannot establish Off");
  std::cout << "PASS exact cold D3D12 SDK Off receipt\n";
}

void TestRouteDiagnostics(Gpu* gpu) {
  Session session(gpu);
  auto hudless = gpu->Texture();
  auto depth = gpu->Texture();
  auto motion = gpu->Texture();
  uint32_t id = 1200;
  const auto verify = [&](const char* route, const char* reason, fg::Result outcome,
                          uint32_t hudless_calls, uint32_t backbuffer_calls, bool composed = false,
                          bool record_stats = true, bool tag_hudless = true, bool repeated = false) {
    service_outcome = outcome;
    session.Guides(++id, depth.Get(), motion.Get());
    if (tag_hudless) {
      session.Tag(id, HUDLESS, hudless.Get());
    }
    gpu->Submit();
    Check(Hooks::PresentId(session.handle, id) == 0, "route diagnostic Present ID");
    if (repeated) {
      session.context->last_id_known = true;
      session.context->last_id = id;
    }
    auto present = adapter::BeginPresent(session.proxy.Get(), 0);
    if (record_stats && present.service_eligible) {
      adapter::RecordServiceStats(present.input.diagnostic_context, hudless_calls + backbuffer_calls,
          hudless_calls + backbuffer_calls, hudless_calls, backbuffer_calls,
          hudless_calls != 0 && backbuffer_calls != 0, composed);
    }
    session.context->interval_start = std::chrono::steady_clock::now() - std::chrono::seconds(6);
    interval_diagnostic.clear();
    adapter::EndPresent(&present, S_OK);
    Check(interval_diagnostic.find(std::string("last_nr_route=") + route + " ") != std::string::npos,
          "last route must match successful role counts, not available inputs or earlier frames");
    Check(interval_diagnostic.find(std::string("last_nr_route_reason=") + reason + ";") != std::string::npos,
          "last route reason must match the serviced frame contract");
    Check(interval_diagnostic.find("nr_service[frames=") != std::string::npos
              && interval_diagnostic.find("public_SDK_status_not_visual_acceptance") != std::string::npos,
          "route fields preserve legacy counters and the log suffix without truncation");
  };
  session.context->omit_optional_hudless = true;
  session.context->ui_composition = false;
  verify("single_backbuffer", "single_color_default", fg::Result::SUBMITTED, 0, 1);
  session.context->ui_composition = true;
  verify("dual_chain", "ui_composition", fg::Result::SUBMITTED, 1, 1);
  session.context->omit_optional_hudless = false;
  session.context->ui_composition = false;
  verify("dual_chain", "manual_dual", fg::Result::SUBMITTED, 1, 1);
  session.context->init.ui_mode = 4;
  verify("dual_chain", "ui_mode", fg::Result::SUBMITTED, 1, 1);
  session.context->ui_composition = true;
  for (const int32_t mode : {1, 2}) {
    session.context->init.ui_mode = mode;
    verify("single_backbuffer", "ui_mode", fg::Result::SUBMITTED, 0, 1);
    Check(service_calls.back().hudless == nullptr, "NONE/UItexture diagnostics must follow SDK consumers");
  }
  session.context->init.ui_mode = 3;
  verify("single_hudless_composed", "ui_composition", fg::Result::SUBMITTED, 1, 0, true);
  session.context->init.ui_mode = 0;
  session.context->ui_composition = false;
  verify("single_backbuffer", "hudless_unavailable", fg::Result::SUBMITTED, 0, 1, false, true, false);
  verify("not_processed", "service_stats_unavailable", fg::Result::SUBMITTED, 0, 0, false, false);
  verify("not_processed", "failed", fg::Result::FAILED, 1, 1);
  verify("not_processed", "not_served", fg::Result::PREPARED, 1, 1);
  verify("not_processed", "not_served", fg::Result::NOT_SERVED, 0, 0);
  verify("not_processed", "not_served", fg::Result::SUBMITTED, 0, 0, false, false, true, true);
  policy = false;
  verify("not_processed", "nr_off", fg::Result::SUBMITTED, 0, 0);
  policy = true;
  session.context->enabled = false;
  verify("not_processed", "fg_off", fg::Result::SUBMITTED, 0, 0);
  service_outcome = fg::Result::SUBMITTED;
  gpu->Submit();
  submission::ResetAll();
  std::cout << "PASS last Present route/reason diagnostics: successful roles, SDK consumers, Off, skipped and failed\n";
}
}  // namespace
#include "output_framerate_sdk_cases.hpp"
void TestGameLatencyOrder() {
  const auto saved_real = adapter::modules[0].real;
  auto& latency_slot = adapter::latency_modules[0];
  const auto saved_destroy = latency_slot.destroy;
  adapter::modules[0].real[adapter::LATENCY_BIND] =
      reinterpret_cast<void*>(+[](void*, void*) -> int32_t { return receipt_sdk_status; });
  adapter::modules[0].real[8] = reinterpret_cast<void*>(&FakeReceiptDestroy);
  latency_slot.destroy = reinterpret_cast<void*>(+[](void* context) -> int32_t {
    Check(adapter::state.mutex.try_lock(), "XeLL release must run outside the adapter lock");
    adapter::state.mutex.unlock();
    ++*static_cast<int*>(context);
    return 0;
  });
  int generator1 = 0, generator2 = 0, shared = 0, other = 0;
  Check(Hooks::BindLatency(&generator1, &shared) == 0 && Hooks::BindLatency(&generator1, &shared) == 0
            && Hooks::BindLatency(&generator2, &shared) == 0 && adapter::state.latency_bindings.size() == 2,
      "repeated and shared latency binding");
  receipt_sdk_status = -4;
  Check(Hooks::BindLatency(&generator1, &other) == -4 && adapter::DestroyGameLatency<0>(&other) == 0 && other == 1,
      "rejected XeLL binding must not acquire lifetime");
  Check(adapter::DestroyGameLatency<0>(&shared) == 0 && shared == 0 && Hooks::Destroy(&generator1) == -4 && shared == 0,
      "early XeLL release waits through failed generator destruction");
  receipt_sdk_status = 0;
  Check(Hooks::Destroy(&generator1) == 0 && shared == 0 && Hooks::Destroy(&generator2) == 0 && shared == 1,
      "XeLL released exactly once after the last generator");
  Check(Hooks::BindLatency(&generator1, &other) == 0 && Hooks::Destroy(&generator1) == 0 && other == 1
            && adapter::DestroyGameLatency<0>(&other) == 0 && other == 2 && adapter::state.latency_bindings.empty(),
      "SDK-order cleanup remains direct");
  for (const bool tracked : {false, true}) {
    int pending = 0;
    auto lifetime = std::make_shared<adapter::ReceiverLifetime>();
    lifetime->notice = adapter::ReceiverLifetime::Notice::ATTACHED;
    if (tracked) {
      auto context = std::make_shared<adapter::Context>();
      context->observed_receiver_identity = 1;
      context->observed_receiver_lifetime = lifetime;
      adapter::state.contexts[&generator1] = std::move(context);
    }
    Check(Hooks::BindLatency(&generator1, &pending) == 0 && adapter::DestroyGameLatency<0>(&pending) == 0,
        "an early release belongs to the bound FG handle");
    receipt_sdk_status = -19;
    Check(Hooks::Destroy(&generator1) == -19 && pending == 0,
        "POINTER_STILL_IN_USE is a failed SDK Destroy, even without a receiver tracker");
    if (tracked) {
      (new adapter::ReceiverLifetimeNotice(lifetime))->Release();
      xefg::Poll(false);
      Check(lifetime->Released() && adapter::state.retired_contexts.empty() && pending == 0,
          "COM release retires the receiver but not the generator's XeLL dependency");
    }
    receipt_sdk_status = 0;
    Check(Hooks::Destroy(&generator1) == 0 && pending == 1 && adapter::state.latency_bindings.empty(),
        "the caller's successful Destroy retry releases XeLL exactly once");
  }
  adapter::modules[0].real = saved_real;
  latency_slot.destroy = saved_destroy;
  std::cout << "PASS XeSS-FG and XeLL lifetime: early, shared, rejected, failed, outstanding proxy, and ordered release\n";
}

int main(int argc, char** argv) {
  try {
    const bool bridge_off_cpu = argc == 2 && std::strcmp(argv[1], "--bridge-off-cpu") == 0;
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    output_framerate_sdk_cases::Run();
    TestDiagnosticBudgets();
    TestGameLatencyOrder();
    std::cout << "PASS bounded XeFG contract diagnostics\n";
    fg::native_options::internal::state.real = &FakeOptions;
    fg::native_options::Configure(&OptionsChanged);
    sl::DLSSGOptions options;
    const sl::ViewportHandle viewport(0);
    options_result = sl::Result::eErrorInvalidParameter;
    Check(fg::native_options::internal::HookedSetOptions(viewport, options) == options_result
        && options_events == 0, "rejected native Off changed ownership");
    options_result = sl::Result::eOk;
    Check(fg::native_options::internal::HookedSetOptions(viewport, options) == sl::Result::eOk
        && options_events == 1 && !last_options_enabled, "successful native Off not forwarded");
    options.mode = sl::DLSSGMode::eOn;
    fg::native_options::internal::HookedSetOptions(viewport, options);
    Check(options_events == 2 && last_options_enabled, "native enable request left Off latched");
    fg::native_options::Stop();
    options.mode = sl::DLSSGMode::eOff;
    fg::native_options::internal::HookedSetOptions(viewport, options);
    Check(options_events == 2 && options_calls == 4, "stopped native hook did not pass through");
    std::cout << "PASS native options result, explicit Off/On and stopped pass-through\n";
    {
      Check(adapter::state.contexts.empty(), "CPU Off receipt starts without a live XeFG context");
      const auto saved_real = adapter::modules[0].real;
      ComPtr<IUnknown> identity;
      identity.Attach(new ReceiptDeviceIdentity());
      ComPtr<IUnknown> other_identity;
      other_identity.Attach(new ReceiptDeviceIdentity());
      auto* context_handle = reinterpret_cast<void*>(uintptr_t{0xEF001});
      receipt_source = {.device11 = reinterpret_cast<uintptr_t>(identity.Get()), .handle = 0xD311, .generation = 1};
      const std::array<std::pair<xefg::BridgeSourceObservation, const char*>, 6> classifications{{
          {{.queried_device11 = receipt_source.device11, .state = xefg::BridgeSnapshotState::RUNTIME_BUSY}, "runtime_busy"},
          {{.queried_device11 = receipt_source.device11, .state = xefg::BridgeSnapshotState::SHUTTING_DOWN}, "shutting_down"},
          {{.queried_device11 = receipt_source.device11, .state = xefg::BridgeSnapshotState::LOCKED}, "no_live_source"},
          {{.queried_device11 = receipt_source.device11, .state = xefg::BridgeSnapshotState::LOCKED, .candidates = 1}, "device_mismatch"},
          {{.identity = {.device11 = receipt_source.device11}, .queried_device11 = receipt_source.device11,
               .state = xefg::BridgeSnapshotState::LOCKED, .candidates = 2, .matches = 2}, "ambiguous"},
          {{.identity = receipt_source, .queried_device11 = receipt_source.device11,
               .state = xefg::BridgeSnapshotState::LOCKED, .candidates = 1, .matches = 1}, "matched"},
      }};
      for (const auto& [observation, expected] : classifications) {
        Check(std::strcmp(xefg::BridgeSourceReason(observation), expected) == 0,
            "source observation classifies unavailable locks, usable D3D11 candidates and exact matches");
      }
      const auto fresh_context = [&] {
        adapter::state.contexts.clear();
        auto context = std::make_shared<adapter::Context>();
        context->bridge_context_ready = context->bridge_proxy_ready = true;
        context->bridge_application_device11 = identity;
        context->bridge_proxy_device11 = identity;
        context->proxy_identity = 0xEF111;
        context->bridge_declaration = ++adapter::state.bridge_declaration;
        adapter::state.contexts[context_handle] = context;
        return context;
      };
      adapter::modules[0].real[0] = reinterpret_cast<void*>(&FakeReceiptInit);
      adapter::modules[0].real[1] = reinterpret_cast<void*>(&FakeReceiptInitDesc);
      adapter::modules[0].real[2] = reinterpret_cast<void*>(&FakeReceiptGetSwapchain);
      adapter::modules[0].real[5] = reinterpret_cast<void*>(&FakeId);
      adapter::modules[0].real[6] = reinterpret_cast<void*>(&FakeReceiptEnable);
      adapter::modules[0].real[8] = reinterpret_cast<void*>(&FakeReceiptDestroy);
      xefg::ConfigureBridgeSource(&ObserveReceiptSource);
      auto context = fresh_context();
      {
        ComPtr<ReceiptSwapchain> native_swapchain;
        native_swapchain.Attach(new ReceiptSwapchain(identity.Get()));
        ComPtr<ReceiptSwapchain> wrapper;
        wrapper.Attach(new ReceiptSwapchain(other_identity.Get(), native_swapchain.Get()));
        const auto native_refs = native_swapchain->references;
        const auto wrapper_refs = wrapper->references;
        const auto captured = adapter::BridgeDeviceIdentity(wrapper.Get());
        Check(captured.Get() == identity.Get() && wrapper->get_device_calls == 0 && native_swapchain->get_device_calls == 1,
            "known ReShade swapchain base supplies the canonical source device before proxy GetDevice can select another face");
        Check(wrapper->references == wrapper_refs && native_swapchain->references == native_refs,
            "Bridge identity capture balances outer and borrowed-base swapchain references");
        xefg::BridgeDeviceObservation application_observation;
        Check(adapter::BridgeDeviceIdentity(nullptr, &application_observation) == nullptr
                  && !application_observation.object_present && application_observation.swapchain_result == E_PENDING,
            "missing application swapchain records unattempted queries rather than a D3D11 failure result");
        xefg::BridgeDeviceObservation proxy_observation;
        Check(adapter::BridgeDeviceIdentity(wrapper.Get(), &proxy_observation).Get() == identity.Get()
                  && proxy_observation.object_present && proxy_observation.swapchain_unwrapped
                  && proxy_observation.swapchain_result == S_OK && proxy_observation.device11_result == S_OK
                  && proxy_observation.device12_result == E_NOINTERFACE,
            "lock-free capture preserves the known ReShade unwrap and separate D3D11/D3D12 GetDevice results");
        context->bridge_application_device11.Reset();
        context->bridge_proxy_device11 = captured;
        context->bridge_init_kind = "InitDesc";
        context->bridge_application_observation = application_observation;
        context->bridge_proxy_observation = proxy_observation;
        const auto metadata_only = xefg::QueryBridgeOff(receipt_source);
        Check(!metadata_only.available && metadata_only.application == application_observation
                  && metadata_only.proxy_device == proxy_observation && std::strcmp(metadata_only.init_kind, "InitDesc") == 0,
            "captured host API metadata is visible but cannot itself authorize Off");
        Hooks::Enable(context_handle, 0);
        Check(xefg::QueryBridgeOff(receipt_source).available,
            "the captured matching native device still requires and accepts a successful same-source SDK Disable");
        context = fresh_context();
        ComPtr<ReceiptSwapchain> different_swapchain;
        different_swapchain.Attach(new ReceiptSwapchain(other_identity.Get()));
        context->bridge_application_device11.Reset();
        context->bridge_proxy_device11 = adapter::BridgeDeviceIdentity(different_swapchain.Get());
        Hooks::Enable(context_handle, 0);
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "an unwrapped but genuinely different device cannot claim the source's Disable receipt");
        ComPtr<ReceiptSwapchain> device12_swapchain;
        device12_swapchain.Attach(new ReceiptSwapchain(nullptr));
        ComPtr<ReceiptDeviceIdentity> device12_identity;
        device12_identity.Attach(new ReceiptDeviceIdentity());
        device12_identity->supports_device11 = false;
        device12_identity->supports_device12 = true;
        device12_swapchain->reported_device12 = device12_identity.Get();
        xefg::BridgeDeviceObservation device12_observation;
        Check(adapter::BridgeDeviceIdentity(device12_swapchain.Get(), &device12_observation) == nullptr
                  && device12_observation.device11_result == E_NOINTERFACE && device12_observation.device12_result == S_OK
                  && device12_observation.returned_device_request == 12
                  && adapter::BridgeDeviceCaptureReady(device12_observation, nullptr, false),
            "normal D3D12 GetDevice fallback verifies the returned interface without inventing a D3D11 identity");
        device12_swapchain->device12_result = E_FAIL;
        Check(adapter::BridgeDeviceIdentity(device12_swapchain.Get(), &device12_observation) == nullptr
                  && device12_observation.returned_device_request == 0
                  && !adapter::BridgeDeviceCaptureReady(device12_observation, nullptr, false),
            "failed GetDevice calls leave the context contract unready");
        device12_swapchain->device12_result = S_OK;
        device12_swapchain->null_device12 = true;
        Check(adapter::BridgeDeviceIdentity(device12_swapchain.Get(), &device12_observation) == nullptr
                  && device12_observation.returned_device_request == 0
                  && !adapter::BridgeDeviceCaptureReady(device12_observation, nullptr, false),
            "S_OK with a null getter object is not a confirmed API");
        xefg::BridgeDeviceObservation absent_device;
        Check(adapter::BridgeDeviceCaptureReady(absent_device, nullptr, true)
                  && !adapter::BridgeDeviceCaptureReady(absent_device, nullptr, false),
            "InitDesc alone may omit the application object while the SDK proxy must be observed");
        context = fresh_context();
        for (const auto& [supports_device11, supports_device12] : std::array<std::pair<bool, bool>, 4>{
                 {{false, false}, {false, true}, {true, false}, {true, true}}}) {
          ComPtr<ReceiptDeviceIdentity> returned_device;
          returned_device.Attach(new ReceiptDeviceIdentity());
          returned_device->supports_device11 = supports_device11;
          returned_device->supports_device12 = supports_device12;
          ComPtr<ReceiptSwapchain> reported_swapchain;
          reported_swapchain.Attach(new ReceiptSwapchain(returned_device.Get()));
          if (supports_device12) {
            reported_swapchain->reported_device12 = returned_device.Get();
          }
          const auto device_refs = returned_device->references;
          const auto swapchain_refs = reported_swapchain->references;
          xefg::BridgeDeviceObservation typed_observation;
          auto captured_device = adapter::BridgeDeviceIdentity(reported_swapchain.Get(), &typed_observation);
          const auto expected_identity = reinterpret_cast<uintptr_t>(static_cast<IUnknown*>(returned_device.Get()));
          Check(typed_observation.device11_result == S_OK
                    && typed_observation.device12_result == (supports_device12 ? S_OK : E_NOINTERFACE)
                    && typed_observation.returned_device_identity == expected_identity && typed_observation.returned_device_request == 11
                    && typed_observation.device11_interface_result == (supports_device11 ? S_OK : E_NOINTERFACE)
                    && typed_observation.device12_interface_result == (supports_device12 ? S_OK : E_NOINTERFACE)
                    && typed_observation.device11_interface_identity == (supports_device11 ? expected_identity : 0)
                    && typed_observation.device12_interface_identity == (supports_device12 ? expected_identity : 0),
              "returned-device diagnostics separate getter success, explicit interface capability and canonical identity");
          Check(captured_device.Get() == (supports_device11 ? returned_device.Get() : nullptr)
                    && adapter::BridgeDeviceCaptureReady(typed_observation, captured_device.Get(), false)
                        == (supports_device11 || supports_device12),
              "only a verified D3D11 face supplies its identity and unknown API capability keeps the contract unready");
          context->bridge_proxy_observation = typed_observation;
          const auto typed_evidence = xefg::QueryBridgeOff(receipt_source);
          Check(!typed_evidence.available && typed_evidence.proxy_device == typed_observation,
              "returned-device interface metadata cannot independently grant an Off receipt");
          captured_device.Reset();
          const auto query11_before = returned_device->device11_queries;
          const auto query12_before = returned_device->device12_queries;
          auto identity_only = adapter::BridgeDeviceIdentity(reported_swapchain.Get());
          Check(identity_only.Get() == (supports_device11 ? returned_device.Get() : nullptr)
                    && returned_device->device11_queries == query11_before + 1 && returned_device->device12_queries == query12_before,
              "captures without an observation verify D3D11 alone without adding full per-Present API diagnostics");
          identity_only.Reset();
          Check(returned_device->references == device_refs && reported_swapchain->references == swapchain_refs,
              "successful and rejected interface probes balance device and swapchain references");
        }
        {
          ComPtr<ReceiptDeviceIdentity> failed_interface;
          failed_interface.Attach(new ReceiptDeviceIdentity());
          failed_interface->supports_device12 = true;
          failed_interface->device11_query_result = E_FAIL;
          ComPtr<ReceiptSwapchain> failed_swapchain;
          failed_swapchain.Attach(new ReceiptSwapchain(failed_interface.Get()));
          failed_swapchain->reported_device12 = failed_interface.Get();
          const auto references = failed_interface->references;
          xefg::BridgeDeviceObservation failed_observation;
          Check(adapter::BridgeDeviceIdentity(failed_swapchain.Get(), &failed_observation) == nullptr
                    && failed_observation.device11_interface_result == E_FAIL
                    && !adapter::BridgeDeviceCaptureReady(failed_observation, nullptr, false),
              "a failed QI11 is not an explicit D3D11 absence even when QI12 succeeds");
          failed_interface->device11_query_result = S_OK;
          failed_interface->null_device11_interface = true;
          Check(adapter::BridgeDeviceIdentity(failed_swapchain.Get(), &failed_observation) == nullptr
                    && failed_observation.device11_interface_result == S_OK && failed_observation.device11_interface_identity == 0
                    && !adapter::BridgeDeviceCaptureReady(failed_observation, nullptr, false)
                    && failed_interface->references == references,
              "S_OK with a null interface remains unready and failed/successful probes balance references");
        }
        std::cout << "PASS CPU MOCK device-interface classification: IUnknown/D3D12/D3D11/dual, fallback, failure, null and balanced references; GPU=NotRun\n";
      }
      Check(!xefg::QueryBridgeOff(receipt_source).available, "default enabled=false is not an observed Disable");
      receipt_sdk_status = -19;
      Check(Hooks::Enable(context_handle, 0) == -19 && !xefg::QueryBridgeOff(receipt_source).available,
          "failed SetEnabled(false) cannot publish Off");
      receipt_sdk_status = 0;
      receipt_source_available = false;
      receipt_during_sdk = +[] { receipt_source_available = true; };
      Hooks::Enable(context_handle, 0);
      Check(!xefg::QueryBridgeOff(receipt_source).available, "a source arriving during Disable cannot claim that declaration");
      receipt_during_sdk = nullptr;
      Hooks::Enable(context_handle, 0);
      const auto accepted = xefg::QueryBridgeOff(receipt_source);
      Check(accepted.available && accepted.source == receipt_source && accepted.epoch == context->epoch,
          "successful false with the same captured context/proxy/source publishes a current receipt");
      receipt_during_sdk = +[] { receipt_candidates = 2; };
      Hooks::Enable(context_handle, 0);
      const auto metadata_changed = xefg::QueryBridgeOff(receipt_source);
      Check(metadata_changed.available && metadata_changed.before.identity == metadata_changed.after.identity
                && metadata_changed.before.candidates == 1 && metadata_changed.after.candidates == 2
                && metadata_changed.before != metadata_changed.after,
          "diagnostic candidate changes do not alter the original before/after identity-only admission comparison");
      receipt_during_sdk = nullptr;
      receipt_candidates = 1;
      auto wrong_source = receipt_source;
      ++wrong_source.generation;
      Check(!xefg::QueryBridgeOff(wrong_source).available, "a rebuilt source cannot inherit an older Disable");
      wrong_source = receipt_source;
      ++wrong_source.device11;
      Check(!xefg::QueryBridgeOff(wrong_source).available, "a different D3D11 device cannot inherit Off");
      receipt_source_available = false;
      Hooks::Enable(context_handle, 0);
      Check(!xefg::QueryBridgeOff(receipt_source).available, "unavailable source snapshot revokes the prior Off receipt");
      Check(std::strcmp(xefg::BridgeSourceReason(xefg::QueryBridgeOff(receipt_source).before), "runtime_busy") == 0,
          "a busy observer is diagnosed and its empty identity still revokes Off immediately");
      receipt_source_available = true;
      Hooks::Enable(context_handle, 0);
      Hooks::Enable(context_handle, 1);
      Check(context->enabled && !xefg::QueryBridgeOff(receipt_source).available, "reenable immediately revokes Off");
      Hooks::Enable(context_handle, 0);
      Check(xefg::QueryBridgeOff(receipt_source).available, "a fresh successful Disable recovers after reenable");
      receipt_during_sdk = +[] { ++receipt_source.generation; };
      Hooks::Enable(context_handle, 0);
      Check(!xefg::QueryBridgeOff(receipt_source).available, "source generation changing inside SDK call rejects the result");
      receipt_during_sdk = nullptr;
      Hooks::Enable(context_handle, 0);
      adapter::ReleaseFrames(context.get());
      Check(!xefg::QueryBridgeOff(receipt_source).available, "context epoch changes invalidate an existing receipt");
      Hooks::Enable(context_handle, 0);
      adapter::state.contexts[reinterpret_cast<void*>(uintptr_t{0xEF002})] = std::make_shared<adapter::Context>();
      Check(!xefg::QueryBridgeOff(receipt_source).available, "multiple XeFG contexts are ambiguous");
      context = fresh_context();
      context->bridge_proxy_device11 = other_identity;
      Hooks::Enable(context_handle, 0);
      Check(!xefg::QueryBridgeOff(receipt_source).available, "conflicting original/proxy D3D11 identities reject Off");
      context = fresh_context();
      context->bridge_application_device11.Reset();
      context->bridge_proxy_device11.Reset();
      Hooks::Enable(context_handle, 0);
      Check(!xefg::QueryBridgeOff(receipt_source).available, "unknown D3D11 identity cannot infer the source from a private D3D12 context");
      context = fresh_context();
      Hooks::Enable(context_handle, 0);
      receipt_sdk_status = -19;
      Hooks::Init(context_handle, nullptr, nullptr);
      Check(!xefg::QueryBridgeOff(receipt_source).available && !context->bridge_context_ready,
          "failed Init revokes old Off before entering SDK");
      context = fresh_context();
      receipt_sdk_status = 0;
      Hooks::Enable(context_handle, 0);
      receipt_sdk_status = -19;
      Hooks::InitDesc(context_handle, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
      Check(!xefg::QueryBridgeOff(receipt_source).available && !context->bridge_context_ready,
          "failed InitDesc revokes old Off before entering SDK");
      context = fresh_context();
      receipt_sdk_status = 0;
      Hooks::Enable(context_handle, 0);
      receipt_sdk_status = -19;
      void* proxy = nullptr;
      Hooks::GetSwapchain(context_handle, IID_IUnknown, &proxy);
      Check(!xefg::QueryBridgeOff(receipt_source).available && !context->bridge_proxy_ready,
          "failed proxy observation revokes old Off before entering SDK");
      context = fresh_context();
      receipt_sdk_status = 0;
      Hooks::Enable(context_handle, 0);
      receipt_sdk_status = -19;
      Hooks::Destroy(context_handle);
      Check(!xefg::QueryBridgeOff(receipt_source).available && !context->bridge_context_ready,
          "failed Destroy cannot leave an old Off receipt valid");
      context = fresh_context();
      receipt_sdk_status = 0;
      Hooks::Enable(context_handle, 0);
      adapter::state.contexts.erase(context_handle);
      Hooks::Enable(context_handle, 0);
      Check(!xefg::QueryBridgeOff(receipt_source).available, "a missing tracked context is never positive Off evidence");
      context = fresh_context();
      Check(!xefg::QueryBridgeOff(receipt_source).available, "replacement context starts without inherited Off");
      Hooks::Enable(context_handle, 0);
      Check(xefg::QueryBridgeOff(receipt_source).available, "replacement context can accept its own fresh Disable");
      {
        context = fresh_context();
        ComPtr<ReceiptSwapchain> source_swapchain;
        source_swapchain.Attach(new ReceiptSwapchain(identity.Get()));
        ComPtr<ReceiptSwapchain> sdk_proxy;
        sdk_proxy.Attach(new ReceiptSwapchain(other_identity.Get()));
        receipt_proxy = sdk_proxy.Get();
        receipt_context_handle = context_handle;
        context->bridge_application_device11.Reset();
        context->bridge_proxy_device11 = other_identity;
        context->proxy_identity = adapter::Identity(sdk_proxy.Get());
        const auto saved_proxy_real = adapter::proxies[0].real;
        const auto saved_source_real = adapter::source_present_slots[0].real;
        adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
        adapter::source_present_slots[0].real[0] = reinterpret_cast<void*>(&FakeSourcePresent);
        const auto register_source = [&](ReceiptSwapchain* swapchain, uintptr_t owner) {
          auto source = std::make_shared<adapter::BridgeSourceSwapchain>();
          source->owner = owner;
          source->identity = adapter::Identity(swapchain);
          source->device11 = adapter::BridgeDeviceIdentity(swapchain);
          source->generation = ++adapter::state.bridge_source_generation;
          source->hook_ready = true;  // MOCK registration; no code detour or GPU is installed.
          adapter::state.bridge_swapchains[owner] = source;
          return source;
        };
        constexpr uintptr_t SOURCE_OWNER = 0xED001;
        auto registration = register_source(source_swapchain.Get(), SOURCE_OWNER);
        const auto source_refs = source_swapchain->references;
        const auto normal_present = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
          return adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
        };
        source_swapchain->present_callback = normal_present;
        const auto run_source = [&](UINT flags = 0) {
          return adapter::SourcePresentHooks<0>::Present(source_swapchain.Get(), 0, flags);
        };
        const auto accept_link = [&] {
          Check(run_source() == S_OK, "source wrapper forwards its exact successful SDK proxy call");
          Hooks::Enable(context_handle, 0);
          Check(xefg::QueryBridgeOff(receipt_source).available, "a proven host link still requires a fresh successful Disable");
        };
        Hooks::Enable(context_handle, 0);
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "different device identities cannot infer a host link from the sole registered source");
        adapter::ProxyHooks<0>::Present(sdk_proxy.Get(), 0, 0);
        Check(context->bridge_source_swapchain == 0, "an SDK proxy outside the source call stack does not establish a link");
        Check(run_source(DXGI_PRESENT_TEST) == S_OK && context->bridge_source_swapchain == 0,
            "test Presents do not establish a source link");
        accept_link();
        const auto linked = xefg::QueryBridgeOff(receipt_source);
        Check(linked.uses_source_link && linked.source_swapchain == SOURCE_OWNER
                  && linked.source_swapchain_generation == registration->generation
                  && linked.proxy_device11 == reinterpret_cast<uintptr_t>(other_identity.Get())
                  && source_swapchain->references == source_refs,
            "host mapping preserves the different raw SDK device and never retains the source swapchain");
        Check(run_source() == S_OK && xefg::QueryBridgeOff(receipt_source).available
                  && context->bridge_link_generation == linked.source_link_generation,
            "repeated identical successful calls do not churn an existing link or Disable receipt");
        adapter::proxies[0].real[0] = reinterpret_cast<void*>(&OccludedReceiptPresent);
        Check(run_source() == DXGI_STATUS_OCCLUDED && xefg::QueryBridgeOff(receipt_source).available
                  && context->bridge_link_generation == linked.source_link_generation,
            "a normal positive Present status preserves the call relation without claiming image delivery");
        adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
        source_swapchain->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
          const auto status = adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
          Hooks::Enable(receipt_context_handle, 1);
          Hooks::Enable(receipt_context_handle, 0);
          return status;
        };
        Check(run_source() == S_OK && xefg::QueryBridgeOff(receipt_source).available
                  && context->bridge_link_generation == linked.source_link_generation,
            "an interleaved Enable/Disable owns its new receipt without an old Present candidate revoking the stable link");
        source_swapchain->present_callback = normal_present;
        receipt_source_available = false;
        Check(run_source() == S_OK && xefg::QueryBridgeOff(receipt_source).available,
            "a busy nonblocking observer cannot grant a link or revoke an unchanged proven one");
        receipt_source_available = true;
        {
          adapter::BridgeSourcePresent present1(source_swapchain.Get(), 0);
          Check(run_source() == S_OK, "same-wrapper nested Present forwarding");
          present1.Finish(S_OK);
        }
        Check(context->bridge_link_generation == linked.source_link_generation,
            "the same wrapper's Present1-to-Present nesting counts one exact SDK call");
        adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FailedReceiptPresent);
        Check(run_source() == E_FAIL && !xefg::QueryBridgeOff(receipt_source).available
                  && std::strcmp(xefg::QueryBridgeOff(receipt_source).source_link_reason, "proxy_present_failed") == 0,
            "a failed inner SDK Present revokes the source link with a distinct reason");
        adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
        accept_link();
        source_swapchain->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) -> HRESULT {
          adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
          throw std::runtime_error("MOCK source Present exception");
        };
        bool caught = false;
        try { run_source(); } catch (const std::runtime_error&) { caught = true; }
        Check(caught && adapter::BridgeSourcePresent::current == nullptr && !xefg::QueryBridgeOff(receipt_source).available,
            "an exceptional outer return restores TLS and cannot preserve a mapped Disable receipt");
        source_swapchain->present_callback = normal_present;
        accept_link();
        source_swapchain->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
          HRESULT status = E_FAIL;
          std::thread worker([&] {
            status = adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
          });
          worker.join();
          return status;
        };
        Check(run_source() == S_OK && !xefg::QueryBridgeOff(receipt_source).available,
            "another thread's SDK Present cannot establish the caller's source association");
        source_swapchain->present_callback = normal_present;
        accept_link();
        ComPtr<ReceiptSwapchain> other_proxy;
        other_proxy.Attach(new ReceiptSwapchain(other_identity.Get()));
        receipt_secondary_proxy = other_proxy.Get();
        auto second_context = std::make_shared<adapter::Context>();
        second_context->bridge_context_ready = second_context->bridge_proxy_ready = true;
        second_context->proxy_identity = adapter::Identity(other_proxy.Get());
        second_context->bridge_declaration = ++adapter::state.bridge_declaration;
        adapter::state.contexts[reinterpret_cast<void*>(uintptr_t{0xEF002})] = second_context;
        source_swapchain->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
          adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
          return adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_secondary_proxy), interval, flags);
        };
        Check(run_source() == S_OK && context->bridge_source_swapchain == 0,
            "two exact SDK proxies in one source call are ambiguous rather than last-write-wins");
        adapter::state.contexts.erase(reinterpret_cast<void*>(uintptr_t{0xEF002}));
        Check(!xefg::QueryBridgeOff(receipt_source).available, "removing a second context cannot revive the revoked receipt");
        source_swapchain->present_callback = normal_present;
        accept_link();
        ComPtr<ReceiptSwapchain> second_source;
        second_source.Attach(new ReceiptSwapchain(identity.Get()));
        second_source->present_callback = normal_present;
        register_source(second_source.Get(), SOURCE_OWNER + 1);
        Check(adapter::SourcePresentHooks<0>::Present(second_source.Get(), 0, 0) == S_OK
                  && context->bridge_source_swapchain == 0,
            "two different source wrappers calling one proxy revoke the previous association");
        Check(run_source() == S_OK && context->bridge_source_swapchain == 0,
            "subsequent calls cannot overwrite an unresolved multiple-source association");
        xefg::ForgetBridgeSourceSwapchain(SOURCE_OWNER + 1);
        accept_link();
        source_swapchain->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
          const auto status = adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
          ++receipt_source.generation;
          return status;
        };
        Check(run_source() == S_OK && !xefg::QueryBridgeOff(receipt_source).available,
            "a source rebuilt inside Present cannot receive the old source generation's link");
        source_swapchain->present_callback = normal_present;
        accept_link();
        receipt_during_sdk = +[] { ++receipt_source.generation; };
        Hooks::Enable(context_handle, 0);
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "mapped devices retain the original before/after source-generation Disable requirement");
        receipt_during_sdk = nullptr;
        accept_link();
        {
          adapter::BridgeSourcePresent pending(source_swapchain.Get(), 0);
          adapter::ProxyHooks<0>::Present(sdk_proxy.Get(), 0, 0);
          xefg::ForgetBridgeSourceSwapchain(SOURCE_OWNER);
          registration = register_source(source_swapchain.Get(), SOURCE_OWNER);
          pending.Finish(S_OK);
        }
        Check(context->bridge_source_swapchain == 0 && !xefg::QueryBridgeOff(receipt_source).available,
            "resize/re-registration during Present cannot grant to a replacement registration at the same address");
        accept_link();
        Hooks::Enable(context_handle, 1);
        Check(!xefg::QueryBridgeOff(receipt_source).available, "reenabling revokes a mapped Off receipt");
        Hooks::Enable(context_handle, 0);
        Check(xefg::QueryBridgeOff(receipt_source).available, "a current link can receive its own fresh Disable after reenable");
        xefg::ForgetBridgeSourceSwapchain(SOURCE_OWNER);
        Check(!xefg::QueryBridgeOff(receipt_source).available && source_swapchain->references == source_refs,
            "source destroy revokes its mapped Off and leaves the source swapchain's COM ownership unchanged");
        adapter::proxies[0].real = saved_proxy_real;
        adapter::source_present_slots[0].real = saved_source_real;
        receipt_proxy = receipt_secondary_proxy = nullptr;
        const auto register_release_probe = [&](uintptr_t owner) {
          receipt_device_destroyed = receipt_device_release_unlocked = false;
          ComPtr<ReceiptDeviceIdentity> device;
          device.Attach(new ReceiptDeviceIdentity());
          device->on_destroy = +[] {
            std::thread probe([] {
              std::unique_lock lock(adapter::state.mutex, std::try_to_lock);
              receipt_device_destroyed.store(true);
              receipt_device_release_unlocked.store(lock.owns_lock());
            });
            probe.join();
          };
          auto source = std::make_shared<adapter::BridgeSourceSwapchain>();
          source->owner = owner;
          source->device11 = device;
          adapter::state.bridge_swapchains[owner] = std::move(source);
        };
        register_release_probe(SOURCE_OWNER);
        xefg::ForgetBridgeSourceSwapchain(SOURCE_OWNER);
        Check(receipt_device_destroyed && receipt_device_release_unlocked,
            "source unregister releases the last device reference after unlocking XeFG state");
        register_release_probe(SOURCE_OWNER);
        xefg::Stop();
        Check(receipt_device_destroyed && receipt_device_release_unlocked && adapter::state.bridge_swapchains.empty(),
            "Stop retires registered devices outside the state lock");
        adapter::stopped.store(false);
        std::cout << "PASS CPU MOCK source Present association: nested SDK boundary, identity, failure, ambiguity and teardown\n";
      }
      {
        const auto saved_proxy_real = adapter::proxies[0].real;
        auto& source_slot = adapter::source_present_slots[0];
        const auto saved_source_real = source_slot.real;
        const auto saved_source_target = source_slot.records[0].target;
        const bool saved_source_installed = source_slot.installed;
        const bool saved_source_complete = source_slot.complete;
        ComPtr<ReceiptDeviceIdentity> native_device12;
        native_device12.Attach(new ReceiptDeviceIdentity());
        native_device12->supports_device11 = false;
        native_device12->supports_device12 = true;
        ComPtr<ReceiptDeviceIdentity> wrapped_device12;
        wrapped_device12.Attach(new ReceiptDeviceIdentity());
        wrapped_device12->supports_device11 = false;
        wrapped_device12->supports_device12 = true;
        wrapped_device12->native_identity = native_device12.Get();
        ComPtr<ReceiptSwapchain> source_swapchain;
        source_swapchain.Attach(new ReceiptSwapchain(nullptr));
        source_swapchain->reported_device12 = native_device12.Get();
        ComPtr<ReceiptSwapchain> sdk_proxy;
        sdk_proxy.Attach(new ReceiptSwapchain(nullptr));
        sdk_proxy->reported_device = wrapped_device12.Get();
        sdk_proxy->reported_device12 = wrapped_device12.Get();
        receipt_proxy = sdk_proxy.Get();
        receipt_context_handle = context_handle;
        receipt_source = {.handle = 0xD312, .generation = 1,
            .device12 = reinterpret_cast<uintptr_t>(static_cast<IUnknown*>(native_device12.Get()))};
        xefg::ConfigureD3D12Source(&ObserveReceiptD3D12Source);
        context = fresh_context();
        context->bridge_application_device11.Reset();
        context->bridge_proxy_device11.Reset();
        context->device_identity = native_device12.Get();
        context->proxy_identity = adapter::Identity(sdk_proxy.Get());
        context->get_status = &FakeReceiptPresentStatus;
        const auto capture_proxy = [&] {
          context->bridge_proxy_device11 = adapter::BridgeDeviceIdentity(sdk_proxy.Get(), &context->bridge_proxy_observation);
          context->bridge_proxy_ready = adapter::BridgeDeviceCaptureReady(
              context->bridge_proxy_observation, context->bridge_proxy_device11.Get(), false);
        };
        capture_proxy();
        Check(context->bridge_proxy_device11 == nullptr && context->bridge_proxy_ready
                  && context->bridge_proxy_observation.device11_result == S_OK
                  && context->bridge_proxy_observation.device11_interface_result == E_NOINTERFACE
                  && context->bridge_proxy_observation.device12_interface_result == S_OK
                  && context->bridge_proxy_observation.returned_device_identity == adapter::Identity(wrapped_device12.Get())
                  && context->bridge_proxy_observation.device12_interface_identity == adapter::Identity(wrapped_device12.Get())
                  && renodx::utils::directx::NativeIdentity(wrapped_device12.Get()) == native_device12.Get(),
            "a D3D12-only object returned for GetDevice11 keeps its raw wrapper identity without being mislabeled D3D11");
        adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
        // Reuse a MOCK installed slot, so registration exercises its real
        // bookkeeping without installing a detour or creating a GPU device.
        source_slot.real[0] = reinterpret_cast<void*>(&FakeSourcePresent);
        source_slot.records[0].target = reinterpret_cast<uint8_t*>((*reinterpret_cast<void***>(source_swapchain.Get()))[8]);
        source_slot.installed = source_slot.complete = true;
        constexpr uintptr_t SOURCE_OWNER = 0xED012;
        const auto source_refs = source_swapchain->references;
        const auto register_source = [&] {
          Check(xefg::RegisterD3D12SourceSwapchain(SOURCE_OWNER, source_swapchain.Get()),
              "D3D12 source registration reuses its captured native device and installed source hook");
        };
        const auto normal_present = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
          return adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
        };
        source_swapchain->present_callback = normal_present;
        const auto run_source = [&](UINT flags = 0) {
          return adapter::SourcePresentHooks<0>::Present(source_swapchain.Get(), 0, flags);
        };
        const auto accept_link = [&] {
          Check(run_source() == S_OK, "D3D12 source forwards one successful nested SDK proxy Present");
          Hooks::Enable(context_handle, 0);
          Check(xefg::QueryBridgeOff(receipt_source).available,
              "D3D12 linked source accepts its own successful explicit Disable");
        };
        register_source();
        Check(adapter::BridgeDeviceIdentity(source_swapchain.Get()) == nullptr
                  && adapter::D3D12SourceDeviceIdentity(source_swapchain.Get()) == native_device12,
            "D3D12 identity stays separate from the established D3D11 capture contract");
        ComPtr<ReceiptDeviceIdentity> unknown_proxy_device;
        unknown_proxy_device.Attach(new ReceiptDeviceIdentity());
        unknown_proxy_device->supports_device11 = false;
        sdk_proxy->reported_device = unknown_proxy_device.Get();
        sdk_proxy->reported_device12 = unknown_proxy_device.Get();
        capture_proxy();
        Check(!context->bridge_proxy_ready && context->bridge_proxy_device11 == nullptr
                  && run_source() == S_OK && Hooks::Enable(context_handle, 0) == 0
                  && !xefg::QueryBridgeOff(receipt_source).available && context->bridge_source_swapchain == 0,
            "an unknown returned object cannot acquire a native D3D12 link or Off receipt through a null D3D11 identity");
        ComPtr<ReceiptDeviceIdentity> dual_proxy_device;
        dual_proxy_device.Attach(new ReceiptDeviceIdentity());
        dual_proxy_device->supports_device12 = true;
        sdk_proxy->reported_device = dual_proxy_device.Get();
        sdk_proxy->reported_device12 = dual_proxy_device.Get();
        capture_proxy();
        Check(context->bridge_proxy_ready && context->bridge_proxy_device11 != nullptr
                  && run_source() == S_OK && Hooks::Enable(context_handle, 0) == 0
                  && !xefg::QueryBridgeOff(receipt_source).available && context->bridge_source_swapchain == 0,
            "a true dual-interface device retains D3D11 classification and cannot enter the native D3D12 source contract");
        sdk_proxy->reported_device = wrapped_device12.Get();
        sdk_proxy->reported_device12 = wrapped_device12.Get();
        capture_proxy();
        Hooks::Enable(context_handle, 0);
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "same device and a unique D3D12 source cannot substitute for a nested source/proxy link");
        adapter::ProxyHooks<0>::Present(sdk_proxy.Get(), 0, 0);
        const auto sdk_output = renodx::addons::dlss5::output_framerate::Read(
            renodx::addons::dlss5::output_framerate::NowNs());
        Check(sdk_output.fg_off && sdk_output.identity == reinterpret_cast<uintptr_t>(context.get())
                  && !xefg::QueryBridgeOff(receipt_source).available,
            "SDK Off samples expose the real output context token without inventing a Disable receipt");
        Check(run_source(DXGI_PRESENT_TEST) == S_OK && context->bridge_source_swapchain == 0,
            "D3D12 test Presents cannot establish the source/proxy relation");
        accept_link();
        const auto linked = xefg::QueryBridgeOff(receipt_source);
        Check(linked.context == reinterpret_cast<uintptr_t>(context_handle)
                  && linked.context_identity == sdk_output.identity && linked.uses_source_link
                  && linked.source == receipt_source && linked.source_swapchain == SOURCE_OWNER
                  && linked.source.device11 == 0 && source_swapchain->references == source_refs
                  && linked.source_present_thread_id == GetCurrentThreadId() && linked.source_present_proxy_entry_depth == 0,
            "D3D12 Off evidence binds SDK handle, output identity, source generation and borrowed source swapchain");
        auto matched_output = sdk_output;
        matched_output.available = true;  // MOCK ready window; no wall-clock/GPU measurement.
        Check(linked.MatchesOutput(matched_output), "D3D12 Off receipt accepts a ready Off SDK window from its exact context");
        ++matched_output.identity;
        Check(!linked.MatchesOutput(matched_output), "D3D12 Off receipt rejects another context's SDK FPS");
        matched_output.identity = linked.context_identity;
        matched_output.source = renodx::addons::dlss5::output_framerate::Source::PRESENT;
        Check(!linked.MatchesOutput(matched_output), "D3D12 Off receipt does not relabel Present cadence as SDK output");
        matched_output.source = sdk_output.source;
        matched_output.fg_off = false;
        Check(!linked.MatchesOutput(matched_output), "D3D12 Off receipt rejects SDK windows without Off samples");
        matched_output.fg_off = true;
        matched_output.available = false;
        Check(!linked.MatchesOutput(matched_output), "D3D12 Off receipt rejects a warming or stale SDK window");
        matched_output.available = true;
        auto unobserved_off = linked;
        unobserved_off.available = false;
        Check(!unobserved_off.MatchesOutput(matched_output), "ready SDK Off samples cannot replace an explicit Disable receipt");

        namespace rate = renodx::addons::dlss5::output_framerate;
        const auto output = linked.output_identity;
        int host_writes = 0;
        const auto record_write = [&] { ++host_writes; };
        rate::Invalidate(output);
        Check(!rate::Read(output, rate::NowNs()).available && !xefg::BlocksHostWrite(output)
                  && xefg::WithHostWritePermission(output, &linked, record_write) && host_writes == 1,
            "a live Disable authorizes the write across a missing FPS window");

        receipt_present_status.enabled = 1;
        receipt_present_status_result = -19;
        Check(run_source() == S_OK && xefg::QueryBridgeOff(receipt_source, output).available,
            "a failed SDK status query cannot revoke an established Off receipt");
        receipt_present_status_result = 0;
        Check(run_source(DXGI_PRESENT_TEST) == S_OK && xefg::QueryBridgeOff(receipt_source, output).available,
            "a TEST Present cannot revoke Off even when the status getter would report On");

        ComPtr<ReceiptSwapchain> another_proxy;
        another_proxy.Attach(new ReceiptSwapchain(other_identity.Get()));
        auto another_context = std::make_shared<adapter::Context>();
        auto* another_handle = reinterpret_cast<void*>(uintptr_t{0xEF003});
        another_context->device_identity = other_identity;
        another_context->bridge_application_device11 = other_identity;
        another_context->proxy_identity = adapter::Identity(another_proxy.Get());
        another_context->bridge_declaration = ++adapter::state.bridge_declaration;
        another_context->get_status = &FakeReceiptPresentStatus;
        adapter::state.contexts.emplace(another_handle, another_context);
        Check(adapter::ProxyHooks<0>::Present(another_proxy.Get(), 0, 0) == S_OK
                  && xefg::BlocksHostWrite(another_context->output_identity)
                  && xefg::QueryBridgeOff(receipt_source, output).available
                  && xefg::WithHostWritePermission(output, &linked, record_write) && host_writes == 2,
            "On on a different output cannot invalidate an exact source/output receipt");
        rate::ReleaseXeFGOutput(another_context->output_identity);
        adapter::state.contexts.erase(another_handle);

        receipt_during_present_status = +[] {
          Check(Hooks::Enable(receipt_context_handle, 0) == 0, "explicit Disable while the prior status query returns");
        };
        Check(run_source() == S_OK, "SDK Present returns an On status from before the newer Disable");
        const auto fresh_off = xefg::QueryBridgeOff(receipt_source, output);
        Check(fresh_off.available && fresh_off.declaration != linked.declaration && !xefg::BlocksHostWrite(output)
                  && fresh_off.write_epoch == linked.write_epoch
                  && xefg::WithHostWritePermission(output, &linked, record_write)
                  && xefg::WithHostWritePermission(output, &fresh_off, record_write) && host_writes == 4,
            "an older On cannot revoke a newer Disable, and equivalent Off receipts preserve write permission");

        receipt_during_present_status = +[] {
          std::thread overlapping([] {
            Check(adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), 0, DXGI_PRESENT_TEST) == S_OK,
                "a concurrent proxy Present enters before the first status return");
          });
          overlapping.join();
        };
        Check(run_source() == S_OK && xefg::QueryBridgeOff(receipt_source, output).available,
            "ambiguous overlapping Presents cannot revoke a still-current Disable");

        constexpr uint32_t repeated_id = 42;
        receipt_present_status.enabled = 0;
        Check(Hooks::PresentId(context_handle, repeated_id) == 0 && run_source() == S_OK,
            "publish Off status for a tagged application frame");
        receipt_present_status.enabled = 1;
        Check(Hooks::PresentId(context_handle, repeated_id) == 0 && run_source() == S_OK
                  && !rate::Read(output, rate::NowNs()).available
                  && !xefg::QueryBridgeOff(receipt_source, output).available && xefg::BlocksHostWrite(output)
                  && !xefg::WithHostWritePermission(output, &fresh_off, record_write)
                  && !xefg::WithHostWritePermission(output, nullptr, record_write) && host_writes == 4,
            "one current SDK On on a repeated ID immediately blocks both XeFG and same-output Native Off writes");
        receipt_present_status.enabled = 0;
        Check(run_source() == S_OK && xefg::BlocksHostWrite(output)
                  && !xefg::QueryBridgeOff(receipt_source, output).available,
            "a subsequent Off status cannot restore either write route");
        Check(Hooks::Enable(context_handle, 0) == 0 && !xefg::BlocksHostWrite(output)
                  && xefg::QueryBridgeOff(receipt_source, output).available
                  && !xefg::WithHostWritePermission(output, &fresh_off, record_write) && host_writes == 4,
            "a new successful Disable restores the current source/output permission");
        source_swapchain->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
          Check(adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags) == S_OK
                    && Hooks::Enable(receipt_context_handle, 0) == 0,
              "a fresh Disable completes inside the old outer Present");
          return E_FAIL;
        };
        Check(run_source() == E_FAIL && xefg::QueryBridgeOff(receipt_source, output).available,
            "a late failed mapping observation cannot revoke a newer Disable");
        source_swapchain->present_callback = normal_present;

        Check(run_source() == S_OK && Hooks::Enable(context_handle, 0) == 0
                  && xefg::QueryBridgeOff(receipt_source).available
                  && context->epoch == linked.epoch && context->bridge_link_generation == linked.source_link_generation
                  && context->bridge_declaration != linked.declaration,
            "repeated identical Disable calls preserve the stable epoch/link cache key");
        receipt_sdk_status = -19;
        Hooks::Enable(context_handle, 0);
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "D3D12 failed Disable revokes the old receipt despite Off status samples");
        receipt_sdk_status = 0;
        accept_link();
        receipt_source_available = false;
        Hooks::Enable(context_handle, 0);
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "a busy D3D12 observer cannot preserve the previous Disable receipt");
        receipt_source_available = true;
        accept_link();
        receipt_during_sdk = +[] { ++receipt_source.generation; };
        Hooks::Enable(context_handle, 0);
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "D3D12 source generation changing inside Disable rejects the result");
        receipt_during_sdk = nullptr;
        accept_link();
        receipt_device12_matches = 2;
        Check(run_source() == S_OK && !xefg::QueryBridgeOff(receipt_source).available,
            "multiple D3D12 SR sources on one device revoke the established relation");
        receipt_device12_matches = 1;
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "removing the source ambiguity cannot revive its old Disable receipt");
        accept_link();
        ComPtr<ReceiptSwapchain> second_source;
        second_source.Attach(new ReceiptSwapchain(nullptr));
        second_source->reported_device12 = native_device12.Get();
        Check(xefg::RegisterD3D12SourceSwapchain(SOURCE_OWNER + 1, second_source.Get())
                  && !xefg::QueryBridgeOff(receipt_source).available,
            "a second registered D3D12 chain immediately revokes same-device Off before it presents");
        Check(run_source() == S_OK && context->bridge_source_swapchain == 0,
            "a proven chain cannot overwrite same-device D3D12 chain ambiguity");
        xefg::ForgetBridgeSourceSwapchain(SOURCE_OWNER + 1);
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "removing the second D3D12 chain does not revive a revoked receipt");
        accept_link();
        context->device_identity = other_identity;
        Check(run_source() == S_OK && !xefg::QueryBridgeOff(receipt_source).available,
            "a nested proxy on another D3D12 device cannot authorize the source");
        context->device_identity = native_device12.Get();
        accept_link();
        const auto before_enable = context->output_identity;
        receipt_during_sdk = +[] {
          const auto inflight_output = adapter::state.contexts.at(receipt_context_handle)->output_identity;
          Check(xefg::BlocksHostWrite(inflight_output), "same-output Enable in flight blocks the Native Off shortcut");
        };
        Check(Hooks::Enable(context_handle, 1) == 0, "D3D12 Enable succeeds at the real hook");
        receipt_during_sdk = nullptr;
        Check(!xefg::QueryBridgeOff(receipt_source).available && xefg::BlocksHostWrite(before_enable)
                  && context->output_identity && xefg::BlocksHostWrite(context->output_identity),
            "D3D12 Enable revokes Off and keeps the current output claimed before another Present");
        Hooks::Enable(context_handle, 0);
        Check(xefg::QueryBridgeOff(receipt_source).available && context->epoch != linked.epoch,
            "D3D12 reenable/disable changes the epoch before accepting a new receipt");
        adapter::BeforeResize(sdk_proxy.Get());
        Check(!xefg::QueryBridgeOff(receipt_source).available,
            "D3D12 SDK proxy resize revokes its source link and Disable receipt");
        accept_link();
        xefg::ForgetBridgeSourceSwapchain(SOURCE_OWNER);
        Check(!xefg::QueryBridgeOff(receipt_source).available && source_swapchain->references == source_refs,
            "D3D12 source teardown revokes Off without retaining the swapchain");
        sdk_proxy->present_callback = normal_present;
        Check(xefg::RegisterD3D12SourceSwapchain(SOURCE_OWNER, sdk_proxy.Get()),
            "MOCK can register the SDK proxy itself to test rejection at the nested boundary");
        Check(adapter::SourcePresentHooks<0>::Present(sdk_proxy.Get(), 0, 0) == S_OK
                  && context->bridge_source_swapchain == 0 && !xefg::QueryBridgeOff(receipt_source).available,
            "D3D12 SDK proxy cannot self-certify as an independent source chain");
        xefg::ForgetBridgeSourceSwapchain(SOURCE_OWNER);
        register_source();
        accept_link();
        {
          // Reverse the same callbacks: the SDK proxy now presents the
          // registered D3D12 chain inside its own original Present call.
          const auto saved_secondary_real = adapter::proxies[1].real[0];
          adapter::proxies[1].real[0] = reinterpret_cast<void*>(&FakePresent);
          adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakeSourcePresent);
          receipt_inner_source = source_swapchain.Get();
          const auto leaf_present = +[](ReceiptSwapchain*, UINT, UINT) { return S_OK; };
          source_swapchain->present_callback = leaf_present;
          const auto reverse_present = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
            return adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
          };
          sdk_proxy->present_callback = reverse_present;
          const auto run_proxy = [&](UINT flags = 0) {
            return adapter::ProxyHooks<0>::Present(sdk_proxy.Get(), 0, flags);
          };
          const auto accept_reverse = [&] {
            Check(run_proxy() == S_OK && Hooks::Enable(context_handle, 0) == 0
                      && xefg::QueryBridgeOff(receipt_source).available,
                "one successful reverse D3D12 proxy/source call accepts its own public Disable");
          };
          adapter::BeforeResize(sdk_proxy.Get());
          sdk_proxy->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
            const auto status = adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
            Check(adapter::state.contexts.at(receipt_context_handle)->bridge_source_swapchain == 0,
                "a completed inner D3D12 source cannot grant a link before the outer SDK proxy returns");
            return status;
          };
          accept_reverse();
          sdk_proxy->present_callback = reverse_present;
          const auto reverse_link = xefg::QueryBridgeOff(receipt_source);
          Check(std::strcmp(reverse_link.source_link_reason, "proxy_to_source_mapping_observed") == 0,
              "reverse mapping reports its actual observed call direction as metadata");
          Check(reverse_link.source_present_thread_id == GetCurrentThreadId()
                    && reverse_link.source_present_proxy_entry_depth == 1,
              "reverse source metadata records its actual entry thread and SDK proxy depth");
          accept_reverse();
          Check(xefg::QueryBridgeOff(receipt_source).source_link_generation == reverse_link.source_link_generation
                    && source_swapchain->references == source_refs,
              "repeated reverse Presents retain the link generation without owning the source swapchain");
          {
            const auto worker_source_present = +[] {
              HRESULT status = E_FAIL;
              std::thread worker([&] {
                status = adapter::SourcePresentHooks<0>::Present(receipt_inner_source, 0, 0);
              });
              worker.join();
              Check(status == S_OK, "a non-nested worker source Present preserves its original success status");
            };
#if defined(NR_NEXUS_DEV_CONTROL)
            const auto events_after = [](uint64_t sequence) {
              const auto snapshot = xefg::CopyBridgeEvents();
              std::vector<xefg::BridgeEvent> events;
              for (uint32_t index = 0; index < snapshot.count; ++index) {
                if (snapshot.events[index].sequence > sequence) {
                  events.push_back(snapshot.events[index]);
                }
              }
              return events;
            };
#endif
            for (const bool during_disable : {true, false}) {
#if defined(NR_NEXUS_DEV_CONTROL)
              const auto trace_start = xefg::CopyBridgeEvents().last_sequence;
#endif
              const auto before_on = xefg::QueryBridgeOff(receipt_source);
              const auto initial_epoch = context->epoch;
              Check(before_on.available && Hooks::Enable(context_handle, 1) == 0
                        && context->epoch == initial_epoch + 1
                        && context->bridge_link_generation == before_on.source_link_generation,
                  "Enable advances its frame epoch without changing the independently proven source relation");
              const auto on_epoch = context->epoch;
              if (during_disable) {
                receipt_during_sdk = worker_source_present;
              }
              const auto disable_status = Hooks::Enable(context_handle, 0);
              receipt_during_sdk = nullptr;
              const auto after_disable = xefg::QueryBridgeOff(receipt_source);
              Check(disable_status == 0 && context->epoch == on_epoch + 1 && !context->enabled,
                  "successful Disable advances its own epoch in either worker ordering");
              if (during_disable) {
                Check(!after_disable.available && std::strcmp(after_disable.reason, "context_changed_during_disable") == 0,
                    "a link revoked inside Disable cannot inherit that call's stale source-link generation");
              } else {
                Check(after_disable.available && after_disable.epoch == context->epoch
                          && after_disable.source_link_generation == before_on.source_link_generation,
                    "Disable with an unchanged link accepts the new epoch before any later worker Present");
                worker_source_present();
              }
              const auto revoked = xefg::QueryBridgeOff(receipt_source);
              Check(!revoked.available && context->bridge_source_swapchain == 0
                        && revoked.source_link_generation > before_on.source_link_generation
                        && std::strcmp(revoked.source_link_reason, "nested_proxy_unobserved") == 0
                        && revoked.source_present_thread_id != GetCurrentThreadId() && revoked.source_present_proxy_entry_depth == 0,
                  "a worker Present outside the SDK proxy revokes the link whether it runs inside or after Disable");
              const auto off_epoch = context->epoch;
              Check(run_proxy() == S_OK, "the main SDK proxy can re-observe the same source after the worker Present");
              const auto remapped = xefg::QueryBridgeOff(receipt_source);
              Check(!remapped.available && remapped.context_identity == before_on.context_identity
                        && remapped.proxy == before_on.proxy && remapped.source == before_on.source
                        && remapped.source_swapchain == before_on.source_swapchain
                        && remapped.source_swapchain_generation == before_on.source_swapchain_generation
                        && remapped.source_link_generation > revoked.source_link_generation && context->epoch == off_epoch
                        && std::strcmp(remapped.reason, "source_mapping_changed") == 0,
                  "re-proving unchanged identities creates a new link but cannot revive the old Disable receipt");
              Check(Hooks::Enable(context_handle, 0) == 0 && xefg::QueryBridgeOff(receipt_source).available
                        && context->epoch == off_epoch && context->bridge_link_generation == remapped.source_link_generation,
                  "a fresh public Disable after stable mapping grants its own receipt without another epoch or link change");
#if defined(NR_NEXUS_DEV_CONTROL)
              const auto events = events_after(trace_start);
              Check(events.size() == 8 && events[0].kind == xefg::BridgeEventKind::ENABLE_BEGIN
                        && events[1].kind == xefg::BridgeEventKind::ENABLE_END
                        && events[2].kind == xefg::BridgeEventKind::ENABLE_BEGIN,
                  "DEV events record only SDK boundaries and actual link changes, not repeated stable Presents");
              const auto& disable_begin = events[2];
              const auto& disable_end = events[during_disable ? 4 : 3];
              const auto& revoke = events[during_disable ? 3 : 4];
              const auto& observed = events[5];
              Check(disable_end.kind == xefg::BridgeEventKind::ENABLE_END
                        && revoke.kind == xefg::BridgeEventKind::LINK_REVOKED
                        && disable_begin.declaration == disable_end.declaration
                        && disable_begin.enabled_request == 0 && disable_end.enabled_request == 0
                        && disable_end.sdk_status == 0 && disable_end.off_observed == !during_disable
                        && disable_begin.observed_ns <= disable_end.sdk_return_ns
                        && disable_end.sdk_return_ns <= disable_end.observed_ns,
                  "DEV Disable events bind the real SDK return and later receipt result to one declaration");
              Check(during_disable ? revoke.observed_ns <= disable_end.sdk_return_ns
                                   : revoke.observed_ns >= disable_end.observed_ns,
                  "DEV timestamps preserve callback revocation before the return sample and later revocation after receipt commit");
              Check(revoke.source == before_on.source && revoke.source_swapchain == before_on.source_swapchain
                        && revoke.source_swapchain_generation == before_on.source_swapchain_generation
                        && revoke.link_generation == revoked.source_link_generation && !revoke.off_observed
                        && revoke.context_identity == before_on.context_identity
                        && std::strcmp(revoke.reason, "nested_proxy_unobserved") == 0
                        && revoke.source_entry.method == xefg::BridgePresentMethod::PRESENT
                        && revoke.source_entry.return_address != 0 && revoke.source_entry.thread_id == revoke.thread_id
                        && revoke.source_entry.thread_id != GetCurrentThreadId()
                        && revoke.source_entry.proxy_entry_depth == 0
                        && revoke.source_entry.interval == 0 && revoke.source_entry.flags == 0,
                  "DEV revocation preserves the old identity, new generation, and actual non-nested worker entry");
              Check(observed.kind == xefg::BridgeEventKind::LINK_OBSERVED
                        && observed.source == before_on.source && observed.link_generation == remapped.source_link_generation
                        && observed.source_entry.thread_id == GetCurrentThreadId() && observed.source_entry.proxy_entry_depth == 1
                        && events[6].kind == xefg::BridgeEventKind::ENABLE_BEGIN
                        && events[7].kind == xefg::BridgeEventKind::ENABLE_END && events[7].off_observed
                        && events[7].declaration == events[6].declaration
                        && events[7].declaration > disable_end.declaration,
                  "DEV re-proof and a fresh Disable remain separate events and cannot revive an old Off receipt");
              for (size_t index = 1; index < events.size(); ++index) {
                Check(events[index].sequence == events[index - 1].sequence + 1
                          && events[index].observed_ns >= events[index - 1].observed_ns,
                    "DEV link and SDK events retain one ordered sequence and steady clock across threads");
              }
#endif
              std::cout << "OBS CPU MOCK Disable/source order: worker=" << (during_disable ? "inside_disable" : "after_disable")
                        << " epoch=" << context->epoch << " link=" << context->bridge_link_generation
                        << " repeated_disable_off=1; GPU=NotRun\n";
            }
#if defined(NR_NEXUS_DEV_CONTROL)
            const auto trace_before_observer = xefg::CopyBridgeEvents().last_sequence;
            receipt_after_sdk_observer = worker_source_present;
            const auto observer_disable_status = Hooks::Enable(context_handle, 0);
            receipt_after_sdk_observer = nullptr;
            const auto observer_events = events_after(trace_before_observer);
            Check(observer_disable_status == 0 && !xefg::QueryBridgeOff(receipt_source).available
                      && observer_events.size() == 3
                      && observer_events[0].kind == xefg::BridgeEventKind::ENABLE_BEGIN
                      && observer_events[1].kind == xefg::BridgeEventKind::LINK_REVOKED
                      && observer_events[2].kind == xefg::BridgeEventKind::ENABLE_END
                      && observer_events[2].sdk_return_ns <= observer_events[1].observed_ns
                      && observer_events[1].observed_ns <= observer_events[2].observed_ns
                      && !observer_events[2].off_observed,
                "DEV SDK return timestamp separates post-return observer revocation from the later rejected receipt commit");
            Check(run_proxy() == S_OK && Hooks::Enable(context_handle, 0) == 0
                      && xefg::QueryBridgeOff(receipt_source).available,
                "a fresh explicit Disable recovers after post-return revocation without relaxing source gates");
            const auto trace_before_reentry = xefg::CopyBridgeEvents().last_sequence;
            receipt_during_sdk = +[] {
              receipt_during_sdk = nullptr;
              Check(Hooks::Enable(receipt_context_handle, 0) == 0,
                  "a reentrant public Disable preserves the real SDK success status");
            };
            const auto reentrant_status = Hooks::Enable(context_handle, 0);
            receipt_during_sdk = nullptr;
            const auto reentrant_events = events_after(trace_before_reentry);
            Check(reentrant_status == 0 && !xefg::QueryBridgeOff(receipt_source).available
                      && xefg::BlocksHostWrite(context->output_identity)
                      && context->bridge_enable_inflight == 0 && reentrant_events.size() == 4
                      && reentrant_events[0].kind == xefg::BridgeEventKind::ENABLE_BEGIN
                      && reentrant_events[1].kind == xefg::BridgeEventKind::ENABLE_BEGIN
                      && reentrant_events[2].kind == xefg::BridgeEventKind::ENABLE_END
                      && reentrant_events[3].kind == xefg::BridgeEventKind::ENABLE_END
                      && reentrant_events[0].declaration == reentrant_events[3].declaration
                      && reentrant_events[1].declaration == reentrant_events[2].declaration
                      && reentrant_events[1].declaration > reentrant_events[0].declaration
                      && !reentrant_events[2].off_observed && !reentrant_events[3].off_observed
                      && std::strcmp(reentrant_events[2].reason, "context_changed_during_disable") == 0
                      && std::strcmp(reentrant_events[3].reason, "context_changed_during_disable") == 0
                      && std::strcmp(context->bridge_off_reason, "set_enabled_in_flight") == 0,
                "DEV END metadata belongs to its own rejected declaration and does not rewrite the production context reason");
            Check(Hooks::Enable(context_handle, 0) == 0 && xefg::QueryBridgeOff(receipt_source).available,
                "reentrant declarations still require a fresh stable explicit Disable for Off evidence");
            const auto trace_before_overflow = xefg::CopyBridgeEvents().last_sequence;
            for (uint32_t index = 0; index < 17; ++index) {
              Check(Hooks::Enable(context_handle, 0) == 0 && xefg::QueryBridgeOff(receipt_source).available,
                  "bounded event retention does not alter stable explicit Off evidence");
            }
            const auto overflow = xefg::CopyBridgeEvents();
            const auto repeated = xefg::CopyBridgeEvents();
            Check(overflow.count == 32 && overflow.last_sequence == trace_before_overflow + 34
                      && overflow.overwritten == overflow.last_sequence - overflow.count
                      && overflow.events[0].sequence == overflow.last_sequence - 31
                      && overflow.events[31].sequence == overflow.last_sequence
                      && repeated.count == overflow.count && repeated.last_sequence == overflow.last_sequence
                      && repeated.overwritten == overflow.overwritten && xefg::QueryBridgeOff(receipt_source).available,
                "DEV event storage retains the newest 32 records with an explicit overwrite count and non-consuming reads");
            for (uint32_t index = 1; index < overflow.count; ++index) {
              Check(overflow.events[index].sequence == overflow.events[index - 1].sequence + 1,
                  "DEV ring wrap preserves append order");
            }
            std::cout << "PASS CPU MOCK bounded DEV source/Disable events: SDK return/commit, source entries, re-proof and 32-event wrap; GPU=NotRun\n";
#endif
            std::cout << "PASS CPU MOCK Disable/source ordering: inside/after revocation, stable re-proof and explicit repeated Disable; GPU=NotRun\n";
          }
          {
            // Function detours also see unregistered objects sharing the same
            // Present implementation; their scope must not hide the SDK call.
            ComPtr<ReceiptSwapchain> unregistered_outer;
            unregistered_outer.Attach(new ReceiptSwapchain(nullptr));
            unregistered_outer->reported_device12 = native_device12.Get();
            unregistered_outer->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
              return adapter::ProxyHooks<0>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
            };
            ComPtr<ReceiptSwapchain> unregistered_inner;
            unregistered_inner.Attach(new ReceiptSwapchain(nullptr));
            unregistered_inner->reported_device12 = native_device12.Get();
            unregistered_inner->present_callback = leaf_present;
            Check(adapter::Identity(unregistered_outer.Get()) != adapter::Identity(sdk_proxy.Get())
                      && adapter::Identity(unregistered_outer.Get()) != adapter::Identity(source_swapchain.Get())
                      && adapter::Identity(sdk_proxy.Get()) != adapter::Identity(source_swapchain.Get()),
                "unregistered outer, SDK proxy and registered source use different IUnknown identities");
            const auto run_wrapped_proxy = [&] {
              return adapter::SourcePresentHooks<0>::Present(unregistered_outer.Get(), 0, 0);
            };
            adapter::BeforeResize(sdk_proxy.Get());
            receipt_inner_source = unregistered_inner.Get();
            Check(run_wrapped_proxy() == S_OK && Hooks::Enable(context_handle, 0) == 0
                      && !xefg::QueryBridgeOff(receipt_source).available && context->bridge_source_swapchain == 0,
                "an unregistered outer and unregistered inner cannot certify a D3D12 source relation");
            receipt_inner_source = source_swapchain.Get();
            sdk_proxy->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
              adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
              return adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
            };
            Check(run_wrapped_proxy() == S_OK && Hooks::Enable(context_handle, 0) == 0
                      && !xefg::QueryBridgeOff(receipt_source).available && context->bridge_source_swapchain == 0,
                "an unregistered outer does not authorize two registered inner source Presents");
            std::cout << "PASS CPU MOCK unregistered-scope safety: missing registered inner and duplicate inner remain rejected\n";
            sdk_proxy->present_callback = reverse_present;
            source_swapchain->present_callback = +[](ReceiptSwapchain*, UINT, UINT) {
              Check(adapter::proxy_entry_depth == 1,
                  "the registered source runs inside the actual instrumented SDK proxy call");
              Check(adapter::state.contexts.at(receipt_context_handle)->bridge_source_swapchain == 0,
                  "the unregistered-wrapper reverse candidate stays pending until outer SDK success");
              std::cout << "OBS CPU MOCK unregistered-scope inner: proxy_entry_depth=" << adapter::proxy_entry_depth
                        << " reverse_scope=" << (adapter::D3D12ProxyPresentObservation::current != nullptr) << '\n';
              return S_OK;
            };
            const auto presents_before = context->application_frame;
            const auto status = run_wrapped_proxy();
            const auto disable = Hooks::Enable(context_handle, 0);
            const auto wrapped_link = xefg::QueryBridgeOff(receipt_source);
            std::cout << "OBS CPU MOCK unregistered-scope result: present_status=" << status << " disable_status=" << disable
                      << " sdk_application_presents=" << context->application_frame - presents_before
                      << " source_link_reason=" << wrapped_link.source_link_reason
                      << " source_link_generation=" << wrapped_link.source_link_generation
                      << " available=" << wrapped_link.available << "; GPU=NotRun\n";
            Check(status == S_OK && disable == 0 && wrapped_link.available
                      && std::strcmp(wrapped_link.source_link_reason, "proxy_to_source_mapping_observed_unregistered_outer") == 0
                      && wrapped_link.source_present_thread_id == GetCurrentThreadId()
                      && wrapped_link.source_present_proxy_entry_depth == 1,
                "an unregistered source detour wrapper must not hide the strict reverse D3D12 source/proxy relation");
            source_swapchain->present_callback = leaf_present;
          }
          sdk_proxy->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
            adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
            return E_FAIL;
          };
          Check(run_proxy() == E_FAIL && !xefg::QueryBridgeOff(receipt_source).available
                    && context->bridge_source_swapchain == 0,
              "a successful inner source cannot preserve proof after its outer proxy fails");
          sdk_proxy->present_callback = reverse_present;
          accept_reverse();
          sdk_proxy->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
            adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
            return adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
          };
          Check(run_proxy() == S_OK && !xefg::QueryBridgeOff(receipt_source).available
                    && context->bridge_source_swapchain == 0,
              "two inner D3D12 source Presents cannot certify a one-to-one reverse relation");
          sdk_proxy->present_callback = reverse_present;
          accept_reverse();
          source_swapchain->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
            return adapter::ProxyHooks<1>::Present(static_cast<IDXGISwapChain*>(receipt_proxy), interval, flags);
          };
          Check(run_proxy() == S_OK && !xefg::QueryBridgeOff(receipt_source).available,
              "another proxy entry inside the reverse source revokes the one-to-one proof");
          source_swapchain->present_callback = leaf_present;
          accept_reverse();
          sdk_proxy->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
            const auto status = adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
            ++receipt_source.generation;
            return status;
          };
          Check(run_proxy() == S_OK && !xefg::QueryBridgeOff(receipt_source).available
                    && context->bridge_source_swapchain == 0,
              "a source rebuilt after the inner return cannot receive the outer proxy's pending link");
          adapter::BeforeResize(sdk_proxy.Get());
          sdk_proxy->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
            const auto status = adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
            ++adapter::state.contexts.at(receipt_context_handle)->epoch;
            return status;
          };
          Check(run_proxy() == S_OK && !xefg::QueryBridgeOff(receipt_source).available
                    && context->bridge_source_swapchain == 0,
              "an epoch change after the inner return cannot accept a pending reverse link");
          sdk_proxy->present_callback = reverse_present;
          accept_reverse();
          sdk_proxy->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) {
            const auto status = adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
            adapter::state.contexts.at(receipt_context_handle) = std::make_shared<adapter::Context>();
            return status;
          };
          Check(run_proxy() == S_OK && !xefg::QueryBridgeOff(receipt_source).available
                    && context->bridge_source_swapchain == 0,
              "a replacement context at the same SDK handle cannot receive a pending reverse link");
          adapter::state.contexts[context_handle] = context;
          sdk_proxy->present_callback = reverse_present;
          accept_reverse();
          sdk_proxy->present_callback = +[](ReceiptSwapchain*, UINT interval, UINT flags) -> HRESULT {
            adapter::SourcePresentHooks<0>::Present(receipt_inner_source, interval, flags);
            throw std::runtime_error("MOCK outer SDK proxy exception");
          };
          bool caught = false;
          try { run_proxy(); } catch (const std::runtime_error&) { caught = true; }
          Check(caught && !xefg::QueryBridgeOff(receipt_source).available
                    && adapter::BridgeSourcePresent::current == nullptr
                    && adapter::D3D12ProxyPresentObservation::current == nullptr && adapter::proxy_entry_depth == 0,
              "an exceptional reverse outer return revokes proof and restores all observation TLS");
          sdk_proxy->present_callback = reverse_present;
          accept_reverse();
          sdk_proxy->present_callback = leaf_present;
          Check(run_proxy() == S_OK && !xefg::QueryBridgeOff(receipt_source).available
                    && context->bridge_source_swapchain == 0,
              "a later SDK proxy without its registered inner source revokes an earlier reverse proof");
          sdk_proxy->present_callback = reverse_present;
          Check(run_proxy(DXGI_PRESENT_TEST) == S_OK && context->bridge_source_swapchain == 0,
              "reverse test Presents cannot establish a source relation");
          accept_reverse();
          adapter::BeforeResize(sdk_proxy.Get());
          xefg::ConfigureD3D12Source(nullptr);
          Check(run_proxy() == S_OK && context->bridge_source_swapchain == 0
                    && adapter::D3D12ProxyPresentObservation::current == nullptr,
              "an unconfigured production observer cannot activate reverse D3D12 observation");
          xefg::ConfigureD3D12Source(&ObserveReceiptD3D12Source);
          receipt_inner_source = nullptr;
          adapter::proxies[1].real[0] = saved_secondary_real;
          adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
          source_swapchain->present_callback = normal_present;
          sdk_proxy->present_callback = nullptr;
          accept_link();
          std::cout << "PASS CPU MOCK reverse D3D12 Present: deferred commit, public Disable, failure, ambiguity, generation and TLS; GPU=NotRun\n";
        }
        receipt_sdk_status = -19;
        Hooks::Init(context_handle, nullptr, nullptr);
        Check(!xefg::QueryBridgeOff(receipt_source).available && !context->bridge_context_ready,
            "D3D12 failed reinitialization revokes Off before the real SDK call");
        receipt_sdk_status = 0;
        xefg::ForgetBridgeSourceSwapchain(SOURCE_OWNER);
        xefg::ConfigureD3D12Source(nullptr);
        adapter::proxies[0].real = saved_proxy_real;
        source_slot.real = saved_source_real;
        source_slot.records[0].target = saved_source_target;
        source_slot.installed = saved_source_installed;
        source_slot.complete = saved_source_complete;
        receipt_proxy = nullptr;
        std::cout << "PASS CPU MOCK D3D12 explicit Off: nested source/proxy/device identity, SDK FPS token, failure and revocation; GPU=NotRun\n";
      }
      adapter::state.contexts.clear();
      adapter::modules[0].real = saved_real;
      xefg::ConfigureBridgeSource(nullptr);
      receipt_source = {};
      std::cout << "PASS CPU mocked SDK Off receipt: in-flight/failure, source/proxy/context identity, reenable and recovery\n";
    }
    if (bridge_off_cpu) {
      std::cout << "PASS CPU-only Bridge device capture and existing Off receipts; GPU=NotRun\n";
      return 0;
    }
    adapter::modules[0].complete = true;
    adapter::modules[0].real[0] = reinterpret_cast<void*>(&FakeInit);
    adapter::modules[0].real[3] = reinterpret_cast<void*>(&FakeResource);
    adapter::modules[0].real[4] = reinterpret_cast<void*>(&FakeConstants);
    adapter::modules[0].real[5] = reinterpret_cast<void*>(&FakeId);
    adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
    adapter::proxies[0].real[1] = reinterpret_cast<void*>(&FakePresent1);
    xefg::Configure(&Service, &Prepare, nullptr, &Requested);
    Check(adapter::Requested() && !xefg::Enabled() && !xefg::ReadStatus({}, true),
        "an unmatched output without an external XeFG owner preserves the native NR verdict");
    Gpu gpu;
    TestColdOrdinaryOffReceipt(&gpu);
    TestRouteDiagnostics(&gpu);
    xefg::Configure(&Service, &Prepare, nullptr, &Requested, false, false);
    Check(!adapter::sdk_detours_enabled.load(), "XeFG SDK detour diagnostic switch did not latch");
    xefg::Configure(&Service, &Prepare, nullptr, &Requested);
    Check(adapter::sdk_detours_enabled.load(), "XeFG SDK detours did not restore for the contract fixture");
    {
      std::vector<std::pair<FenceRef, uint64_t>> waits;
      waits.emplace_back(FenceRef(gpu.fence.Get()), 2);
      waits.emplace_back(FenceRef(gpu.fence.Get()), 5);
      waits.emplace_back(FenceRef(gpu.fence.Get()), 3);
      adapter::CoalesceWaits(&waits);
      Check(waits.size() == 1 && waits.front().second == 5,
            "same XeFG consumer fence waits coalesce to the highest value");
      adapter::Context stats;
      adapter::RecordServiceStats(reinterpret_cast<uintptr_t>(&stats), 2, 5, 1, 1, true, false);
      Check(stats.interval_nr_frames.load() == 1
                && stats.interval_nr_processes.load() == 2
                && stats.interval_nr_evaluates.load() == 5
                && stats.interval_nr_hudless_processes.load() == 1
                && stats.interval_nr_backbuffer_processes.load() == 1
                && stats.interval_nr_two_color_frames.load() == 1
                && stats.interval_nr_composed_frames.load() == 0,
            "XeFG service diagnostic counters preserve role and evaluation scope");
    }
    {
      Session nested(&gpu);
      auto depth = gpu.Texture();
      auto motion = gpu.Texture();
      bool nested_contracts_passed = true;
      for (uint32_t mode = 0; mode < 3; ++mode) {
        nested.context->enabled = mode != 0;
        policy = mode != 1;
        adapter::RefreshOwnership();
        if (mode == 2) {
          const auto unknown_owner = xefg::ReadStatus({}, true);
          Check(unknown_owner && !unknown_owner->owned && !unknown_owner->outcome,
              "an ambiguous live external XeFG owner still waits for its own result");
        }
        nested.Guides(mode, depth.Get(), motion.Get());
        gpu.Submit();
        Check(Hooks::PresentId(nested.handle, mode) == 0, "nested SDK present id");
        const auto application_frame = nested.context->application_frame;
        const auto next_fence = nested.context->next_fence;
        const auto calls = service_calls.size();
        const auto presents = fake_present_calls;
        nested.context->interval_start = std::chrono::steady_clock::now();
        nested.context->interval_presents = 0;
        DXGI_PRESENT_PARAMETERS parameters{};
        Check(SUCCEEDED(adapter::ProxyHooks<0>::Present1(nested.proxy.Get(), 0, 0, &parameters)),
              "nested proxy Present1 forwarding");
        const auto frames_delta = nested.context->application_frame - application_frame;
        const auto fence_delta = nested.context->next_fence - next_fence;
        const auto service_delta = service_calls.size() - calls;
        const bool owned = mode == 2;
        const bool passed = frames_delta == 1 && fence_delta == 0 && nested.context->interval_presents == 1
            && service_delta == (owned ? 1u : 0u) && fake_present_calls == presents + 1
            && fake_present_owns_stream == owned && xefg::OwnsStream() == owned;
        nested_contracts_passed &= passed;
        std::cout << (passed ? "PASS" : "FAIL") << " nested Present1->Present "
                  << (mode == 0 ? "FGOff" : (mode == 1 ? "policyOff" : "FGOn"))
                  << " application_frame_delta=" << frames_delta << " next_fence_delta=" << fence_delta
                  << " interval_presents=" << nested.context->interval_presents
                  << " service_delta=" << service_delta << " owns_stream=" << fake_present_owns_stream << '\n';
      }
      Check(nested_contracts_passed, "nested proxy Present counted more than once or changed FG ownership/service");
      nested.context->enabled = false;
      adapter::RefreshOwnership();
      service_calls.clear();
      gpu.Submit();
    }
    Session first(&gpu), second(&gpu);
    auto color = gpu.Texture();
    auto depth = gpu.Texture();
    auto motion = gpu.Texture();
    auto decoy = gpu.Texture();
    gpu.Write(color.Get(), 0x31);
    gpu.Write(depth.Get(), 0x52);
    gpu.Write(motion.Get(), 0x73);
    const auto original = first.Tag(10, HUDLESS, color.Get(), ONLY_NOW);
    const auto forwarded = sdk_calls.back();
    Check(forwarded.resource.resource != color.Get() && forwarded.resource.validity == UNTIL_NEXT_PRESENT,
          "HUDLESS ONLY_NOW must forward owned UNTIL_NEXT_PRESENT texture");
    Check(forwarded.context == first.handle && forwarded.id == 10 && forwarded.list == gpu.list.Get()
        && forwarded.resource.type == original.type && forwarded.resource.base.x == original.base.x
        && forwarded.resource.base.y == original.base.y && forwarded.resource.size.x == original.size.x
        && forwarded.resource.size.y == original.size.y, "SDK routing/region parameters changed");
    first.Tag(10, DEPTH, depth.Get(), ONLY_NOW);
    auto captured_depth = first.context->frames.at(10)->resources[DEPTH].resource;
    Check(sdk_calls.back().resource.resource == depth.Get() && sdk_calls.back().resource.validity == ONLY_NOW,
          "non-HUDLESS SDK input changed");
    first.Tag(10, MOTION, motion.Get(), ONLY_NOW);
    auto captured_motion = first.context->frames.at(10)->resources[MOTION].resource;
    const xefg::abi::Constants constants{.motion_scale_x = 8.f, .motion_scale_y = -8.f, .frame_time_ms = 16.5f};
    Check(Hooks::Constants(first.handle, 10, &constants) == 0, "constants");
    first.Tag(10, BACKBUFFER, decoy.Get());
    gpu.Write(color.Get(), 0x91);
    gpu.Write(depth.Get(), 0xa2);
    gpu.Write(motion.Get(), 0xb3);
    gpu.Submit();
    gpu.ExpectPixels(forwarded.resource.resource, 0x31);
    gpu.ExpectPixels(captured_depth.Get(), 0x52);
    gpu.ExpectPixels(captured_motion.Get(), 0x73);
    gpu.ExpectPixels(color.Get(), 0x91);
    std::cout << "PASS ONLY_NOW GPU snapshots survive source rewrites; HUDLESS SDK forwarding\n";
    const auto submitted_before = xefg::SubmittedFrames();
    first.Present(10, DXGI_PRESENT_TEST);
    Check(service_calls.empty() && first.context->frames.contains(10), "TEST Present consumed frame");
    Check(xefg::SubmittedFrames() == submitted_before, "TEST Present inflated submitted frame count");
    first.Present(10);
    Check(service_calls.size() == 1 && xefg::CurrentResult() == fg::Result::SUBMITTED, "valid frame not served");
    Check(xefg::SubmittedFrames() == submitted_before + 1, "real service submission not counted once");
    Check(service_observed_pending, "the current call remains pending while the service records");
    Check(service_calls.back().hudless == forwarded.resource.resource
        && service_calls.back().depth == captured_depth.Get() && service_calls.back().motion == captured_motion.Get(),
          "service received original resources instead of ONLY_NOW snapshots");
    ComPtr<ID3D12Resource> real_backbuffer;
    Check(SUCCEEDED(first.proxy->GetBuffer(first.proxy->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&real_backbuffer))), "real BB");
    Check(service_calls.back().backbuffer == real_backbuffer.Get() && service_calls.back().backbuffer != decoy.Get(),
          "BACKBUFFER tag substituted for proxy GetBuffer");
    const auto first_application_frame = first.context->application_frame;
    first.Present(10);
    Check(service_calls.size() == 1 && first.context->application_frame == first_application_frame,
          "duplicate id served twice or advanced the application frame");
    Check(xefg::SubmittedFrames() == submitted_before + 1, "repeated ID inflated submitted frame count");
    const auto calls_before_untagged = service_calls.size();
    Check(SUCCEEDED(adapter::ProxyHooks<0>::Present(first.proxy.Get(), 0, 0)), "repeat Present");
    Check(service_calls.size() == calls_before_untagged + 1
        && first.context->application_frame == first_application_frame + 1,
          "untagged application Present did not reach the Backbuffer fallback");
    Check(!service_calls.back().has_present_id && service_calls.back().backbuffer != nullptr
        && service_calls.back().hudless == nullptr && service_calls.back().depth == nullptr
        && service_calls.back().motion == nullptr && !service_calls.back().has_constants,
          "untagged Present borrowed stale XeFG guides or frame constants");
    Check(xefg::CurrentResult() != fg::Result::SUBMITTED,
          "untagged Backbuffer fallback incorrectly reported a served XeFG frame");
    first.Guides(11, depth.Get(), motion.Get());
    first.Present(11);
    Check(service_calls.size() == calls_before_untagged + 2 && service_calls.back().has_present_id
        && service_calls.back().application_frame == first_application_frame + 2,
          "next tagged Present did not resume the real-frame sequence");
    std::cout << "PASS repeated IDs are skipped; untagged Presents use Backbuffer-only fallback without stale guides\n";
    first.Guides(20, depth.Get(), motion.Get());
    second.Tag(20, HUDLESS, color.Get());
    second.Present(20);
    Check(service_calls.back().context == reinterpret_cast<uintptr_t>(second.handle)
        && service_calls.back().depth == nullptr && service_calls.back().motion == nullptr,
          "guides leaked across contexts sharing presentId");
    Check(xefg::CurrentResult() == fg::Result::NOT_SERVED, "missing guides incorrectly successful");
    first.Present(20);
    Check(service_calls.back().context == reinterpret_cast<uintptr_t>(first.handle)
        && service_calls.back().depth == depth.Get(), "matching context frame lost");
    first.Tag(21, HUDLESS, color.Get());
    first.Present(21);
    Check(service_calls.back().depth == nullptr && service_calls.back().motion == nullptr
        && !service_calls.back().has_constants, "previous presentId guides reused");
    std::cout << "PASS context+presentId association and no stale guides\n";
    first.Guides(30, depth.Get(), motion.Get());
    first.Tag(30, HUDLESS, color.Get(), ONLY_NOW);
    second.Guides(31, depth.Get(), motion.Get());
    const auto calls_before_unrelated = service_calls.size();
    second.Present(31);
    Check(service_calls.size() == calls_before_unrelated + 1 && xefg::CurrentResult() == fg::Result::SUBMITTED,
          "unrelated unsubmitted capture blocked another context");
    const auto calls_before_unsubmitted = service_calls.size();
    first.Present(30);
    Check(service_calls.size() == calls_before_unsubmitted && xefg::CurrentResult() != fg::Result::SUBMITTED,
          "unsubmitted relevant copy served");
    gpu.Submit();
    std::cout << "PASS relevant unsubmitted copy blocks service; unrelated context remains serviceable\n";
    first.Guides(40, depth.Get(), motion.Get());
    sdk_status = -7;
    first.Tag(40, HUDLESS, color.Get(), ONLY_NOW);
    sdk_status = 0;
    gpu.Submit();
    const auto calls_before_rejection = service_calls.size();
    first.Present(40);
    Check(service_calls.size() == calls_before_rejection && xefg::CurrentResult() != fg::Result::SUBMITTED,
          "SDK rejected resource reported successful");
    first.Guides(41, depth.Get(), motion.Get());
    sdk_status = -9;
    Check(Hooks::Constants(first.handle, 41, &constants) == -9, "constants SDK rejection masked");
    sdk_status = 0;
    first.Present(41);
    Check(!service_calls.back().has_constants && xefg::CurrentResult() != fg::Result::SUBMITTED,
          "rejected constants reported successful");
    std::cout << "PASS SDK resource/constants rejection\n";
    Session consumer(&gpu);
    consumer.Guides(50, depth.Get(), motion.Get());
    consumer.Tag(50, HUDLESS, color.Get(), ONLY_NOW);
    const auto retained = consumer.context->frames.at(50)->resources[HUDLESS].copy;
    gpu.Submit();
    ComPtr<ID3D12Fence> gate;
    Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))), "consumer gate");
    Check(SUCCEEDED(gpu.queue->Wait(gate.Get(), 1)), "consumer queue wait");
    consumer.Present(50);
    const bool consumer_pending = retained->consumer_fence != nullptr
        && retained->consumer_fence->GetCompletedValue() < retained->consumer_value;
    consumer.Tag(51, HUDLESS, color.Get(), ONLY_NOW);
    const auto next = consumer.context->frames.at(51)->resources[HUDLESS].copy;
    const bool distinct_while_pending = next != retained;
    // Unblock the real queue before an assertion can unwind the host.
    Check(SUCCEEDED(gate->Signal(1)), "release consumer gate");
    gpu.Submit();
    Check(consumer_pending && distinct_while_pending, "surface reused before proxy consumer fence completion");
    Check(retained->consumer_fence->GetCompletedValue() >= retained->consumer_value, "consumer never completed");
    consumer.Tag(52, HUDLESS, color.Get(), ONLY_NOW);
    Check(consumer.context->frames.at(52)->resources[HUDLESS].copy == retained,
          "completed surface not returned to pool");
    gpu.Submit();
    std::cout << "PASS normal Present consumer fence prevents early surface reuse\n";
    policy = false;
    consumer.Present(51);
    Check(!consumer.context->frames.contains(51) && !next->reserved,
          "policy-off Present failed to release previously substituted input");
    consumer.Present(52);
    policy = true;
    gpu.Submit();
    std::cout << "PASS policy-off Present cleanup\n";
    Session routing(&gpu);
    for (uint32_t mode = 0; mode <= 5; ++mode) {
      for (const bool composition : {false, true}) {
        routing.context->init.ui_mode = static_cast<int32_t>(mode);
        routing.context->ui_composition = composition;
        const uint32_t id = 60 + mode * 2 + static_cast<uint32_t>(composition);
        routing.Guides(id, depth.Get(), motion.Get());
        routing.Tag(id, HUDLESS, color.Get());
        const auto tagged = sdk_calls.back().resource.resource;
        routing.Present(id);
        const bool consumes_hudless = !composition || (mode != 1 && mode != 2);
        Check((service_calls.back().hudless != nullptr) == consumes_hudless,
              "NR colors do not follow XeFG UI composition consumer mode");
        Check(tagged == color.Get(), "consumer routing changed SDK HUDLess input");
        Check(service_calls.back().backbuffer != nullptr, "consumer routing lost actual backbuffer");
      }
    }
    gpu.Submit();
    submission::ResetAll();
    std::cout << "PASS public UI modes select NR color consumers without changing SDK tags\n";
    xefg::Configure(&Service, &Prepare, nullptr, &Requested, true);
    Session final_color(&gpu);
    Check(final_color.context->omit_optional_hudless, "AUTO context did not latch the experimental single-color policy");
    final_color.context->ui_composition = false;
    final_color.Guides(80, depth.Get(), motion.Get());
    final_color.Tag(80, 3, decoy.Get());
    const auto before_optional = sdk_calls.size();
    final_color.Tag(80, HUDLESS, color.Get(), ONLY_NOW);
    Check(sdk_calls.size() == before_optional, "optional HUDLess still reached SDK in final-color mode");
    Check(final_color.context->frames.at(80)->captures.empty(), "blocked optional HUDLess still copied");
    final_color.Present(80);
    Check(service_calls.back().hudless == nullptr && service_calls.back().backbuffer != nullptr
        && service_calls.back().depth == depth.Get() && service_calls.back().motion == motion.Get()
        && service_calls.back().ui == decoy.Get(),
        "final-color mode changed guides or kept a second NR consumer");
    policy = false;
    final_color.Tag(81, HUDLESS, color.Get());
    Check(sdk_calls.size() == before_optional + 1,
          "NR Off did not restore SDK HUDLess forwarding");
    Check(sdk_calls.back().resource.resource == color.Get() && sdk_calls.back().resource.type == HUDLESS,
          "NR Off forwarded the wrong HUDLess resource");
    final_color.Present(81);
    policy = true;
    final_color.context->ui_composition = true;
    final_color.Tag(82, HUDLESS, color.Get());
    Check(sdk_calls.size() == before_optional + 2, "UI composition must forward HUDLess to the SDK");
    final_color.Present(82);
    Check(service_calls.back().hudless == color.Get() && service_calls.back().backbuffer != nullptr,
          "AUTO UI composition must retain both color consumers");
    final_color.context->ui_composition = false;
    final_color.context->enabled = false;
    final_color.Tag(83, HUDLESS, color.Get());
    Check(sdk_calls.size() == before_optional + 3, "FG Off must forward HUDLess to the SDK");
    final_color.Present(83);
    final_color.context->enabled = true;
    sdk_status = -7;
    final_color.Tag(85, HUDLESS, color.Get(), 2);
    Check(sdk_calls.size() == before_optional + 4, "unsupported tag validity was hidden");
    const xefg::abi::Resource invalid_region{.type = HUDLESS, .validity = ONLY_NOW,
        .size = {0, 0}, .resource = color.Get()};
    Check(Hooks::Resource(final_color.handle, gpu.list.Get(), 86, &invalid_region) == -7,
          "invalid region error was hidden");
    const xefg::abi::Resource missing_list{.type = HUDLESS, .validity = ONLY_NOW,
        .size = {4, 3}, .resource = color.Get()};
    Check(Hooks::Resource(final_color.handle, nullptr, 87, &missing_list) == -7,
          "ONLY_NOW without command list error was hidden");
    sdk_status = 0;
    xefg::Configure(&Service, &Prepare, nullptr, &Requested);
    final_color.Tag(84, HUDLESS, color.Get());
    Check(sdk_calls.size() == before_optional + 6, "live option change altered an existing context's color contract");
    final_color.Present(84);
    Session dual_color(&gpu);
    dual_color.context->ui_composition = false;
    Check(!dual_color.context->omit_optional_hudless, "disabled experiment changed the default dual-color context");
    dual_color.Guides(88, depth.Get(), motion.Get());
    const auto before_dual_color = sdk_calls.size();
    dual_color.Tag(88, HUDLESS, color.Get());
    dual_color.Present(88);
    Check(sdk_calls.size() == before_dual_color + 1 && service_calls.back().hudless == color.Get(),
          "new default context did not preserve the dual-color route");
    xefg::Configure(&Service, &Prepare, nullptr, &Requested, true);
    Session non_auto(&gpu, 1);
    non_auto.context->ui_composition = false;
    Check(!non_auto.context->omit_optional_hudless, "non-AUTO XeFG context accepted the AUTO-only experiment");
    non_auto.Guides(89, depth.Get(), motion.Get());
    const auto before_non_auto = sdk_calls.size();
    non_auto.Tag(89, HUDLESS, color.Get());
    non_auto.Present(89);
    Check(sdk_calls.size() == before_non_auto + 1 && service_calls.back().hudless == color.Get(),
          "non-AUTO XeFG route stopped forwarding HUDLess");
    // An Off tag may already have been privately copied by the SDK. Resuming
    // NR in that same frame must not enhance only the backbuffer.
    for (const auto validity : {UNTIL_NEXT_PRESENT, ONLY_NOW}) {
      const uint32_t id = 90 + static_cast<uint32_t>(validity);
      policy = false;
      const auto before_tag = sdk_calls.size();
      final_color.Tag(id, HUDLESS, color.Get(), validity);
      Check(sdk_calls.size() == before_tag + 1 && sdk_calls.back().resource.resource == color.Get(),
            "Off tag must reach the real SDK unchanged");
      policy = true;
      const auto before_service = service_calls.size();
      final_color.Guides(id, depth.Get(), motion.Get());
      final_color.Present(id);
      Check(service_calls.size() == before_service, "Off-to-On frame mixed original HUDLess with NR backbuffer");
      final_color.Guides(id + 10, depth.Get(), motion.Get());
      final_color.Tag(id + 10, HUDLESS, color.Get());
      final_color.Present(id + 10);
      Check(service_calls.size() == before_service + 1 && service_calls.back().hudless == nullptr,
            "next complete On frame must resume single-color processing");
    }
    xefg::Configure(&Service, &Prepare, nullptr, &Requested);
    gpu.Submit();
    submission::ResetAll();
    std::cout << "PASS AUTO single-color option stays latched; UI composition/non-AUTO retain colors; Off/On stays consistent\n";
    {
      Session continuous(&gpu);
      const auto submit = [&](uint32_t id, fg::Result outcome) {
        service_outcome = outcome;
        continuous.Guides(id, depth.Get(), motion.Get());
        continuous.Present(id);
      };
      submit(900, fg::Result::SUBMITTED);
      Check(observed_display_results.back() == fg::Result::PENDING, "a new context waits for its first outcome");
      submit(901, fg::Result::SUBMITTED);
      Check(observed_display_results.back() == fg::Result::SUBMITTED
                && xefg::CurrentResult() == fg::Result::SUBMITTED,
            "adjacent successful frames flash waiting while recording");
      continuous.Present(902);
      Check(xefg::DisplayResult() == fg::Result::NOT_SERVED, "declined return retained an active display");
      submit(903, fg::Result::SUBMITTED);
      Check(observed_display_results.back() == fg::Result::PENDING, "a submission gap ends display continuity");
      const auto count = xefg::SubmittedFrames();
      submit(904, fg::Result::PREPARED);
      Check(observed_display_results.back() == fg::Result::SUBMITTED
                && xefg::DisplayResult() == fg::Result::PREPARED && xefg::SubmittedFrames() == count,
            "completed preparation fabricated a successful submission");
      submit(905, fg::Result::FAILED);
      Check(observed_display_results.back() == fg::Result::PENDING
                && xefg::DisplayResult() == fg::Result::FAILED,
            "actual failure was hidden by service activity");
      submit(906, fg::Result::SUBMITTED);
      adapter::BeforeResize(continuous.proxy.Get());
      submit(907, fg::Result::SUBMITTED);
      Check(observed_display_results.back() == fg::Result::PENDING, "a new epoch waits for its own first result");
      policy = false;
      Check(xefg::DisplayResult() == fg::Result::NOT_SERVED, "NR Off retained active display");
      continuous.Present(908);
      policy = true;
      submit(909, fg::Result::SUBMITTED);
      Check(observed_display_results.back() == fg::Result::PENDING, "reenabling NR starts a new observation");
      Check(service_observed_pending, "the current frame stays pending until the service records its result");
      std::cout << "PASS continuous UI service with exact phase, gap, pending, failure, epoch and Off truth\n";
    }
    gpu.Submit();
    submission::ResetAll();
    std::cout << "All XeFG adapter WARP contracts passed (fake SDK slots; no SDK/game loaded).\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
