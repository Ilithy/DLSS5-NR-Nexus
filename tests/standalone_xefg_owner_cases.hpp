/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include <temporal/standalone_xefg_present_adapter.hpp>

namespace standalone_xefg_owner_cases {
namespace adapter = renodx::addons::dlss5::temporal_backend::standalone_xefg_present;
namespace sdk = adapter::sdk;
namespace backend = renodx::addons::dlss5::temporal_backend;

// Only the Windows x64 COM methods used by the owner are populated. All GPU
// completion, DXGI and XeFG results are driven by the fixture.
struct Mock {
  struct Com {
    using Entry = void (*)();
    const Entry* vtable = nullptr;
    std::array<Entry, 42> entries{};
    Mock* mock;
    ULONG refs = 1;

    explicit Com(Mock* state) : mock(state) {
      vtable = entries.data();
      Set(0, +[](Com* self, REFIID, void** out) -> HRESULT { return self->Give(out); });
      Set(1, +[](Com* self) -> ULONG { return ++self->refs; });
      Set(2, +[](Com* self) -> ULONG { return --self->refs; });
    }

    template <typename F>
    void Set(size_t slot, F callback) {
      entries[slot] = reinterpret_cast<Entry>(callback);
    }

    HRESULT Give(void** out) {
      ++refs;
      *out = this;
      return S_OK;
    }

    template <typename T>
    T* As() { return reinterpret_cast<T*>(this); }
  };

  Com device{this}, queue{this}, factory{this}, proxy{this}, allocator{this}, list{this};
  Com backbuffer{this}, motion{this}, depth{this}, ui{this}, fence{this}, guide_fence{this};
  sdk::ComPtr<IUnknown> proxy_lifetime;
  IDXGISwapChain2* latency_chain = nullptr;
  std::shared_ptr<sdk::Runtime> runtime = std::make_shared<sdk::Runtime>();
  std::vector<uint64_t> signals;
  std::vector<std::pair<ID3D12Fence*, uint64_t>> waits;
  std::vector<uint32_t> bound_ids;
  std::vector<uint32_t> tagged_resets;
  float tagged_frame_time_ms = -1.f;
  std::optional<std::array<float, 2>> camera_jitter_pixels;
  uint64_t estimate_reference_sequence = 0;
  std::array<float, 2> tagged_jitter_pixels{};
  std::vector<xefg_swapchain_resource_type_t> tags;
  std::vector<xefg_swapchain_ui_composition_state_t> ui_states;
  std::vector<uint32_t> initialized_interpolations;
  std::vector<uint32_t> interpolation_requests;
  uint32_t max_supported_interpolations = 1;
  std::optional<uint32_t> format_max_interpolations;
  uint32_t sdk_interpolations = 0;
  std::atomic_uint32_t output_fps{0};
  backend::fg_limit::Clock::time_point proxy_entered;
  std::optional<uint32_t> reported_frames;
  std::optional<DXGI_FRAME_STATISTICS> display_statistics;
  IDXGIFactory2* initialization_factory = nullptr;
  xefg_swapchain_d3d12_init_params_t initialization{};
  xefg_swapchain_present_status_t status{};
  xell_sleep_params_t sleep{};
  UINT fixed_buffer_count = 0;
  HRESULT present = S_OK;
  HRESULT get_buffer = S_OK;
  HRESULT color_space = S_OK;
  HRESULT set_proxy_private_data = S_OK;
  bool recording = false;
  bool camera_neutral_marked = false;
  bool auto_complete = true;
  bool fail_signal = false;
  bool fail_disable = false;
  bool enabled = false;
  bool wants_reset = false;
  bool reject_interpolation = false;
  bool fixed_interpolation_capacity = false;
  xefg_swapchain_result_t swap_chain_init_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t initialization_readback_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t query_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t end_resize_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t id_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t ui_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_resource_type_t fail_tag = XEFG_SWAPCHAIN_RES_COUNT;
  uint64_t completed = 0;
  unsigned executed = 0;
  unsigned close_calls = 0;
  unsigned test_calls = 0;
  unsigned present_calls = 0;
  unsigned status_calls = 0;
  unsigned fg_destroys = 0;
  unsigned ll_destroys = 0;

  Mock() {
    device.Set(9, +[](Com* self, D3D12_COMMAND_LIST_TYPE, REFIID, void** out) -> HRESULT {
      return self->mock->allocator.Give(out);
    });
    device.Set(12, +[](Com* self, UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*,
                       ID3D12PipelineState*, REFIID, void** out) -> HRESULT {
      self->mock->recording = true;
      self->mock->camera_neutral_marked = false;
      return self->mock->list.Give(out);
    });
    device.Set(36, +[](Com* self, UINT64, D3D12_FENCE_FLAGS, REFIID, void** out) -> HRESULT {
      return self->mock->fence.Give(out);
    });
    device.Set(37, +[](Com*) -> HRESULT { return S_OK; });
    const auto get_device = +[](Com* self, REFIID, void** out) -> HRESULT { return self->mock->device.Give(out); };
    const auto resource_desc = +[](Com* self, D3D12_RESOURCE_DESC* out) -> D3D12_RESOURCE_DESC* {
      const bool low_resolution_guide = self == &self->mock->motion || self == &self->mock->depth;
      *out = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
              .Width = (low_resolution_guide ? 10u : 20u), .Height = (low_resolution_guide ? 5u : 10u),
              .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0}};
      return out;
    };
    for (auto* resource : {&backbuffer, &motion, &depth, &ui}) {
      resource->Set(7, get_device);
      resource->Set(10, resource_desc);
    }
    queue.Set(7, get_device);
    queue.Set(10, +[](Com* self, UINT, ID3D12CommandList* const*) { ++self->mock->executed; });
    queue.Set(14, +[](Com* self, ID3D12Fence*, UINT64 value) -> HRESULT {
      auto& m = *self->mock;
      m.signals.push_back(value);
      if (std::exchange(m.fail_signal, false)) return E_ACCESSDENIED;
      if (m.auto_complete) m.completed = value;
      return S_OK;
    });
    queue.Set(15, +[](Com* self, ID3D12Fence* fence, UINT64 value) -> HRESULT {
      self->mock->waits.emplace_back(fence, value);
      return S_OK;
    });
    queue.Set(18, +[](Com*, D3D12_COMMAND_QUEUE_DESC* out) -> D3D12_COMMAND_QUEUE_DESC* {
      *out = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
      return out;
    });
    allocator.Set(8, +[](Com*) -> HRESULT { return S_OK; });
    list.Set(4, +[](Com* self, REFGUID tag, UINT size, const void* data) -> HRESULT {
      if (tag != backend::CAMERA_NEUTRAL_COMMANDS_DX12 || size != sizeof(uint32_t) || data == nullptr
          || *static_cast<const uint32_t*>(data) != backend::CAMERA_NEUTRAL_COMMANDS_DX12_VERSION) return E_INVALIDARG;
      self->mock->camera_neutral_marked = true;
      return S_OK;
    });
    list.Set(9, +[](Com* self) -> HRESULT {
      ++self->mock->close_calls;
      return std::exchange(self->mock->recording, false) ? S_OK : E_FAIL;
    });
    list.Set(10, +[](Com* self, ID3D12CommandAllocator*, ID3D12PipelineState*) -> HRESULT {
      return std::exchange(self->mock->recording, true) ? E_FAIL : S_OK;
    });
    list.Set(17, +[](Com*, ID3D12Resource*, ID3D12Resource*) {});
    list.Set(26, +[](Com*, UINT, const D3D12_RESOURCE_BARRIER*) {});
    fence.Set(8, +[](Com* self) -> UINT64 { return self->mock->completed; });
    fence.Set(9, +[](Com*, UINT64, HANDLE) -> HRESULT { return E_FAIL; });
    proxy.Set(2, +[](Com* self) -> ULONG {
      const auto refs = --self->refs;
      if (refs == 0) {
        self->mock->proxy_lifetime.Reset();
      }
      return refs;
    });
    proxy.Set(3, +[](Com* self, REFGUID key, UINT size, const void* data) -> HRESULT {
      if (key == backend::XEFG_APPLICATION_LATENCY_CHAIN_DXGI && size == 0 && data == nullptr) {
        self->mock->latency_chain = nullptr;
        return S_OK;
      }
      if (key != backend::FIXED_BUFFER_COUNT_DXGI || data == nullptr || size != sizeof(UINT)) return E_INVALIDARG;
      self->mock->fixed_buffer_count = *static_cast<const UINT*>(data);
      return S_OK;
    });
    proxy.Set(4, +[](Com* self, REFGUID, const IUnknown* data) -> HRESULT {
      const auto result = self->mock->set_proxy_private_data;
      if (SUCCEEDED(result)) {
        self->mock->proxy_lifetime = const_cast<IUnknown*>(data);
      }
      return result;
    });
    proxy.Set(5, +[](Com* self, REFGUID key, UINT* size, void* data) -> HRESULT {
      if (key == backend::XEFG_APPLICATION_LATENCY_CHAIN_DXGI && self->mock->latency_chain != nullptr) {
        if (size == nullptr || data == nullptr || *size != sizeof(IDXGISwapChain2*)) return E_INVALIDARG;
        *static_cast<IDXGISwapChain2**>(data) = self->mock->latency_chain;
        return S_OK;
      }
      if (key != backend::FIXED_BUFFER_COUNT_DXGI || self->mock->fixed_buffer_count == 0) return DXGI_ERROR_NOT_FOUND;
      if (size == nullptr || data == nullptr || *size != sizeof(UINT)) return E_INVALIDARG;
      *static_cast<UINT*>(data) = self->mock->fixed_buffer_count;
      return S_OK;
    });
    proxy.Set(8, +[](Com* self, UINT, UINT flags) -> HRESULT {
      auto& m = *self->mock;
      if ((flags & DXGI_PRESENT_TEST) != 0) {
        ++m.test_calls;
        m.status = {};
        return S_OK;
      }
      ++m.present_calls;
      m.proxy_entered = backend::fg_limit::Clock::now();
      m.status = {.framesPresented = (m.enabled && !m.wants_reset
                                         ? m.reported_frames.value_or(1u + m.sdk_interpolations) : 1u),
                  .frameGenResult = (m.enabled && m.wants_reset ? XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES
                                                             : XEFG_SWAPCHAIN_RESULT_SUCCESS),
                  .isFrameGenEnabled = m.enabled};
      if (m.reject_interpolation) {
        m.status.frameGenResult = XEFG_SWAPCHAIN_RESULT_WARNING_FRAMES_ID_MISMATCH;
      }
      return m.present;
    });
    proxy.Set(9, +[](Com* self, UINT, REFIID, void** out) -> HRESULT {
      return FAILED(self->mock->get_buffer) ? self->mock->get_buffer : self->mock->backbuffer.Give(out);
    });
    proxy.Set(16, +[](Com* self, DXGI_FRAME_STATISTICS* out) -> HRESULT {
      const auto& statistics = self->mock->display_statistics;
      if (!statistics.has_value()) return DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
      *out = *statistics;
      return S_OK;
    });
    proxy.Set(18, +[](Com*, DXGI_SWAP_CHAIN_DESC1* out) -> HRESULT {
      *out = {.Width = 20, .Height = 10, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .BufferCount = 1};
      return S_OK;
    });
    proxy.Set(36, +[](Com*) -> UINT { return 0; });
    proxy.Set(37, +[](Com*, DXGI_COLOR_SPACE_TYPE, UINT* out) -> HRESULT {
      *out = DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT;
      return S_OK;
    });
    proxy.Set(38, +[](Com* self, DXGI_COLOR_SPACE_TYPE) -> HRESULT { return self->mock->color_space; });

    runtime->xellD3D12CreateContext = +[](ID3D12Device* device, xell_context_handle_t* out) {
      *out = reinterpret_cast<xell_context_handle_t>(reinterpret_cast<Com*>(device)->mock);
      return XELL_RESULT_SUCCESS;
    };
    runtime->xellSetSleepMode = +[](xell_context_handle_t handle, const xell_sleep_params_t* request) {
      reinterpret_cast<Mock*>(handle)->sleep = *request;
      return XELL_RESULT_SUCCESS;
    };
    runtime->xellGetSleepMode = +[](xell_context_handle_t handle, xell_sleep_params_t* out) {
      *out = reinterpret_cast<Mock*>(handle)->sleep;
      return XELL_RESULT_SUCCESS;
    };
    runtime->xellAddMarkerData = +[](xell_context_handle_t, uint32_t, xell_latency_marker_type_t) {
      return XELL_RESULT_ERROR_INVALID_ARGUMENT;
    };
    runtime->xellDestroyContext = +[](xell_context_handle_t handle) {
      ++reinterpret_cast<Mock*>(handle)->ll_destroys;
      return XELL_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainD3D12CreateContext = +[](ID3D12Device* device, xefg_swapchain_handle_t* out) {
      auto* mock = reinterpret_cast<Com*>(device)->mock;
      if (mock->proxy.refs == 0) {
        mock->proxy.refs = 1;
      }
      *out = reinterpret_cast<xefg_swapchain_handle_t>(mock);
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainSetLatencyReduction = +[](xefg_swapchain_handle_t, void*) {
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainGetProperties = +[](xefg_swapchain_handle_t handle, xefg_swapchain_properties_t* out) {
      out->maxSupportedInterpolations = reinterpret_cast<Mock*>(handle)->max_supported_interpolations;
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainD3D12GetProperties =
        +[](xefg_swapchain_handle_t handle, const xefg_swapchain_d3d12_init_params_t*, uint32_t,
            uint32_t, DXGI_FORMAT, xefg_swapchain_properties_t* out) {
          const auto& m = *reinterpret_cast<Mock*>(handle);
          if (m.end_resize_result >= 0) {
            out->maxSupportedInterpolations = m.format_max_interpolations.value_or(m.max_supported_interpolations);
          }
          return m.end_resize_result;
        };
    runtime->xefgSwapChainD3D12InitFromSwapChainDesc =
        +[](xefg_swapchain_handle_t handle, HWND, const DXGI_SWAP_CHAIN_DESC1*, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*,
            ID3D12CommandQueue*, IDXGIFactory2* factory, const xefg_swapchain_d3d12_init_params_t* init) {
          auto& m = *reinterpret_cast<Mock*>(handle);
          m.initialization_factory = factory;
          m.initialization = *init;
          m.initialized_interpolations.push_back(init->maxInterpolatedFrames);
          if (m.swap_chain_init_result < 0) return m.swap_chain_init_result;
          m.sdk_interpolations = init->maxInterpolatedFrames;
          return XEFG_SWAPCHAIN_RESULT_SUCCESS;
        };
    runtime->xefgSwapChainD3D12GetInitializationParameters =
        +[](xefg_swapchain_handle_t handle, xefg_swapchain_d3d12_init_params_t* out) {
          const auto& m = *reinterpret_cast<Mock*>(handle);
          if (m.initialization_readback_result >= 0) {
            *out = m.initialization;
          }
          return m.initialization_readback_result;
        };
    runtime->xefgSwapChainD3D12GetSwapChainPtr = +[](xefg_swapchain_handle_t handle, REFIID, void** out) {
      reinterpret_cast<Mock*>(handle)->proxy.Give(out);
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainSetEnabled = +[](xefg_swapchain_handle_t handle, uint32_t enabled) {
      auto& m = *reinterpret_cast<Mock*>(handle);
      if (enabled == 0 && m.fail_disable) return XEFG_SWAPCHAIN_RESULT_ERROR_WRONG_CALL_ORDER;
      m.enabled = enabled != 0;
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainSetNumInterpolatedFrames = +[](xefg_swapchain_handle_t handle, uint32_t count) {
      auto& m = *reinterpret_cast<Mock*>(handle);
      m.interpolation_requests.push_back(count);
      if (count == 0 || count > m.initialization.maxInterpolatedFrames
          || (m.fixed_interpolation_capacity && count != m.initialization.maxInterpolatedFrames)) {
        return XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
      }
      m.sdk_interpolations = count;
      return XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    runtime->xefgSwapChainD3D12TagFrameResource =
        +[](xefg_swapchain_handle_t handle, ID3D12CommandList*, uint32_t, const xefg_swapchain_d3d12_resource_data_t* tag) {
          auto& m = *reinterpret_cast<Mock*>(handle);
          m.tags.push_back(tag->type);
          return tag->type == m.fail_tag ? XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT : XEFG_SWAPCHAIN_RESULT_SUCCESS;
        };
    runtime->xefgSwapChainTagFrameConstants =
        +[](xefg_swapchain_handle_t handle, uint32_t, const xefg_swapchain_frame_constant_data_t* constants) {
          auto& m = *reinterpret_cast<Mock*>(handle);
          m.tagged_resets.push_back(constants->resetHistory);
          m.tagged_frame_time_ms = constants->frameRenderTime;
          m.tagged_jitter_pixels = {constants->jitterOffsetX, constants->jitterOffsetY};
          m.wants_reset = constants->resetHistory != 0;
          return XEFG_SWAPCHAIN_RESULT_SUCCESS;
        };
    runtime->xefgSwapChainSetUiCompositionState = +[](xefg_swapchain_handle_t handle, xefg_swapchain_ui_composition_state_t state) {
      auto& mock = *reinterpret_cast<Mock*>(handle);
      mock.ui_states.push_back(state);
      return mock.ui_result;
    };
    runtime->xefgSwapChainSetPresentId = +[](xefg_swapchain_handle_t handle, uint32_t id) {
      auto& m = *reinterpret_cast<Mock*>(handle);
      m.bound_ids.push_back(id);
      return m.id_result;
    };
    runtime->xefgSwapChainGetLastPresentStatus = +[](xefg_swapchain_handle_t handle, xefg_swapchain_present_status_t* out) {
      auto& m = *reinterpret_cast<Mock*>(handle);
      ++m.status_calls;
      *out = m.status;
      return m.query_result;
    };
    runtime->xefgSwapChainDestroy = +[](xefg_swapchain_handle_t handle) {
      auto& m = *reinterpret_cast<Mock*>(handle);
      ++m.fg_destroys;
      return m.proxy.As<IDXGISwapChain4>()->Release() != 0
          ? XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE : XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
  }

  xefg_swapchain_result_t Initialize(sdk::Window* window, const sdk::Settings& settings = {},
                                   uint32_t maximum_interpolations = 0, sdk::QuiesceXeLLGpu quiesce = nullptr) {
    return window->Initialize({.runtime = runtime, .queue = queue.As<ID3D12CommandQueue>(),
        .factory = proxy.As<IDXGIFactory2>(), .window = reinterpret_cast<HWND>(this),
        .description = {.Width = 20, .Height = 10, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .BufferCount = 1},
        .maximum_interpolations = maximum_interpolations, .ui_mode = XEFG_SWAPCHAIN_UI_MODE_AUTO,
        .settings = settings, .quiesce_xell_gpu = quiesce});
  }

  backend::WindowFrameDx12 Frame(uint64_t sequence) {
    return {.final_color = backbuffer.As<ID3D12Resource>(), .motion = motion.As<ID3D12Resource>(),
            .depth = depth.As<ID3D12Resource>(), .producer_fence = fence.As<ID3D12Fence>(), .producer_value = 3,
            .source_epoch = 1, .source_sequence = sequence, .color_version = sequence};
  }

  static void Resolve(const backend::WindowFrameDx12*, IDXGISwapChain4*, adapter::FrameInputs* out, void* context) noexcept {
    auto* mock = static_cast<Mock*>(context);
    // A stationary perspective camera for the fixture's 20x10 viewport.
    out->camera.view[0] = out->camera.view[5] = out->camera.view[10] = out->camera.view[15] = 1.f;
    out->camera.projection[0] = 0.5f;
    out->camera.projection[5] = 1.f;
    out->camera.projection[10] = 100.f / 99.f;
    out->camera.projection[11] = 1.f;
    out->camera.projection[14] = -100.f / 99.f;
    out->camera.available = true;
    out->camera.jitter_pixels = mock->camera_jitter_pixels;
    out->guides_fence = mock->guide_fence.As<ID3D12Fence>();
    out->guides_value = 7;
    out->estimate_reference_sequence = mock->estimate_reference_sequence;
  }
};

template <typename Check>
void CheckPhysicalOutputRebinding(Check check) {
  namespace staged = backend::standalone_xefg_output;
  struct Fixture : Mock {
    Com display{this}, physical{this}, stage{this};
    sdk::ComPtr<IDXGIFactory2> stage_parent;
    DXGI_SWAP_CHAIN_DESC1 physical_description{};
    ID3D12CommandQueue* display_queue_seen = nullptr;
    unsigned creates = 0;
    unsigned wraps = 0;
  };
  auto fixture = std::make_shared<Fixture>();
  fixture->device.Set(7, +[](Mock::Com*) -> UINT { return 1; });
  fixture->device.Set(8, +[](Mock::Com* self, const D3D12_COMMAND_QUEUE_DESC*, REFIID, void** out) -> HRESULT {
    return static_cast<Fixture*>(self->mock)->display.Give(out);
  });
  fixture->display.Set(7, +[](Mock::Com* self, REFIID, void** out) -> HRESULT {
    return self->mock->device.Give(out);
  });
  fixture->physical.Set(18, +[](Mock::Com* self, DXGI_SWAP_CHAIN_DESC1* out) -> HRESULT {
    *out = static_cast<Fixture*>(self->mock)->physical_description;
    return S_OK;
  });
  const auto create = +[](IDXGIFactory2*, IUnknown* queue, HWND, const DXGI_SWAP_CHAIN_DESC1* desc,
                          const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1** out) noexcept -> HRESULT {
    auto& fixture = *static_cast<Fixture*>(reinterpret_cast<Mock::Com*>(queue)->mock);
    ++fixture.creates;
    fixture.physical_description = *desc;
    return fixture.physical.Give(reinterpret_cast<void**>(out));
  };
  const auto wrap = +[](IDXGISwapChain4*, IDXGIFactory2* parent, ID3D12CommandQueue*, ID3D12CommandQueue* display,
                        void* context, IDXGISwapChain1** out) noexcept -> HRESULT {
    auto& fixture = *static_cast<Fixture*>(context);
    ++fixture.wraps;
    fixture.stage_parent = parent;
    fixture.display_queue_seen = display;
    return fixture.stage.Give(reinterpret_cast<void**>(out));
  };
  const HWND hwnd = reinterpret_cast<HWND>(fixture.get());
  const auto retained = std::make_shared<staged::PhysicalOutput>();
  const DXGI_SWAP_CHAIN_DESC1 desc{.Width = 20, .Height = 10, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc = {1, 0}, .BufferCount = 2, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
      .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
  const auto create_factory = [&] {
    sdk::ComPtr<staged::Factory> factory;
    factory.Attach(new staged::Factory(hwnd, fixture->proxy.As<IDXGIFactory2>(), nullptr,
        fixture->device.As<ID3D12Device>(), create, wrap, fixture, nullptr, false, retained));
    return factory;
  };
  const auto open = [&](staged::Factory* factory, const DXGI_SWAP_CHAIN_DESC1& description, IDXGISwapChain1** chain) {
    return factory->CreateSwapChainForHwnd(fixture->queue.As<ID3D12CommandQueue>(), hwnd, &description, nullptr, nullptr, chain);
  };
  auto first = create_factory();
  sdk::ComPtr<IDXGISwapChain1> stage;
  check(open(first.Get(), desc, &stage) == S_OK && first->Attached()
            && retained->Chain() == fixture->physical.As<IDXGISwapChain4>()
            && fixture->display_queue_seen == fixture->display.As<ID3D12CommandQueue>(),
        "the first presenter retains the real chain and the display queue used to create it");
  first.Reset();
  auto early = create_factory();
  sdk::ComPtr<IDXGISwapChain1> other;
  check(open(early.Get(), desc, &other) == DXGI_ERROR_INVALID_CALL && other == nullptr
            && fixture->creates == 1 && fixture->wraps == 1,
        "a second generation cannot wrap the chain while the first staging presenter holds its factory");
  early.Reset();
  stage.Reset();
  fixture->stage_parent.Reset();
  auto changed = create_factory();
  auto changed_desc = desc;
  ++changed_desc.Width;
  check(open(changed.Get(), changed_desc, &other) == DXGI_ERROR_INVALID_CALL && other == nullptr
            && fixture->creates == 1,
        "a changed output description does not cause a second physical creation");
  changed.Reset();
  auto second = create_factory();
  check(open(second.Get(), desc, &stage) == S_OK && second->Attached()
            && retained->Chain() == fixture->physical.As<IDXGISwapChain4>() && fixture->creates == 1
            && fixture->wraps == 2 && fixture->display_queue_seen == fixture->display.As<ID3D12CommandQueue>(),
        "the new presenter binds the original physical chain on its original display queue after retirement");
  stage.Reset();
  fixture->stage_parent.Reset();
}

template <typename Check>
void RunOutputLimit(Check check) {
  using Clock = backend::fg_limit::Clock;
  {
    adapter::Owner held;
    held.SetOutputFps(116);
    auto old = std::make_shared<sdk::PhysicalGroup>(1, 7, 1, 40, 4);
    const auto at = Clock::now();
    held.output_limit_clock.Accepted(116, 4, at, false);
    held.last_group_frames = 4;
    held.last_group_physical = old;
    const auto full = held.output_limit_clock.Deadline(116, held.OutputBudgetFrames());
    old->Accepted(1, 10);
    check(held.OutputBudgetFrames() == 4 && held.output_limit_clock.Deadline(116, held.OutputBudgetFrames()) == full,
          "an open source retains all possible slots even after one physical I");
    old->Accepted(0, 20, backend::PacingOwner::UNCONFIRMED, 0, true);
    old->Accepted(2, 30);
    check(held.OutputBudgetFrames() == 2
              && held.output_limit_clock.Deadline(116, held.OutputBudgetFrames()) == held.output_limit_clock.Deadline(116, 2),
          "a late tagged B closes only its original source and cannot accept a following I");
    auto legacy = std::make_shared<sdk::PhysicalGroup>(1, 8, 1, 41, 2);
    legacy->Accepted(0, 40);
    held.last_group_physical = legacy;
    held.last_group_frames = 2;
    check(held.OutputBudgetFrames() == 2 && legacy->Read().mask == 1,
          "a known B does not discharge the earlier unidentified legacy range");
    sdk::Receipt status{.interpolation_enabled = true, .planned_outputs = 4};
    check(adapter::AcceptedGroupReservation(status) == 4, "missing SDK status does not buy the next turn for one B");
    status.present_id_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
    status.present_status_valid = true;
    status.sdk_present.framesPresented = 1;
    check(adapter::AcceptedGroupReservation(status) == 1 && held.OutputBudgetFrames() == 2,
          "a bound SDK queue report cannot alter the earlier physical group's confirmed phases");
    status.sdk_present.frameGenResult = XEFG_SWAPCHAIN_RESULT_WARNING_FRAMES_ID_MISMATCH;
    check(adapter::AcceptedGroupReservation(status) == 4, "an ID mismatch retains the admitted range");
    status.sdk_present.frameGenResult = XEFG_SWAPCHAIN_RESULT_SUCCESS;
    status.present_status_result = XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES;
    check(adapter::AcceptedGroupReservation(status) == 4 && status.present_status_valid,
          "a warm SDK warning can preserve its reported fields but may not reduce an unresolved group budget");
    held.SetOutputFps(0);
    check(held.OutputBudgetFrames() == 1 && held.output_limit_clock.Deadline(0, 4) == Clock::time_point{},
          "explicit unlimited retires the prior bound and adds no wait");
  }
  Mock mock;
  mock.max_supported_interpolations = 3;
  mock.output_fps = 20;
  adapter::Owner owner;
  owner.options = {.resolve = &Mock::Resolve, .context = &mock,
      .read_output_fps = +[](void* context, backend::dynamic_fg::OutputLinkReference, uint32_t, bool) noexcept {
        return backend::dynamic_fg::OutputLimitChoice{.fps = static_cast<Mock*>(context)->output_fps.load()};
      }};
  const sdk::Settings settings{.interpolations = 3, .output_fps = mock.output_fps};
  const bool initialized = mock.Initialize(owner.window.get(), settings) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(initialized, "initialize the owner with a unified cap and a 4x request");
  if (!initialized) return;

  backend::WindowReceiptDx12 receipt;
  const auto prepare = [&](uint64_t sequence, bool nonblocking = false) {
    auto source = mock.Frame(sequence);
    source.do_not_wait = nonblocking;
    return adapter::Prepare(&owner, &source, &receipt) == backend::WindowResult::READY;
  };
  const auto present = [&](UINT flags = 0) { return adapter::Present(&owner, 0, flags, &receipt); };

  check(prepare(1) && present() == S_OK && !receipt.generation_scheduled && owner.last_group_frames == 1,
        "the first history-seeding B consumes a single frame of output budget");
  const auto after_one = owner.output_limit_clock.Deadline(mock.output_fps, 1);
  check(prepare(2) && present() == S_OK && mock.proxy_entered >= after_one && receipt.generation_scheduled
            && owner.last_group_frames == 4 && mock.present_calls == 2,
        "B-only to 4x: the real blocking SDK call follows the previous B's one-frame budget");
  mock.reported_frames = 1;
  const auto after_four = owner.output_limit_clock.Deadline(mock.output_fps, 4);
  check(prepare(3) && present() == S_OK && mock.proxy_entered >= after_four && !receipt.generation_scheduled
            && owner.last_group_frames == 1 && mock.present_calls == 3,
        "4x to B-only: the real blocking SDK call follows the previous group's four-frame budget");
  const auto limit = adapter::QueryDiagnostics(&owner).output_limit;
  check(limit.has_value() && limit->target_fps == 20 && limit->owner == backend::PacingOwner::NEXUS
            && limit->accepted_fps == 0.f && mock.sleep.minimumIntervalUs == 0,
        "the software cap is separate from XeLL; proxy success does not report physical FPS");

  constexpr auto nonblocking = DXGI_PRESENT_DO_NOT_WAIT;
  mock.reported_frames.reset();
  owner.output_limit_clock.Accepted(mock.output_fps, 1, Clock::now() - std::chrono::milliseconds(100), false);
  check(prepare(4, true) && present(nonblocking) == S_OK && receipt.generation_scheduled && owner.last_group_frames == 4,
        "B-only to 4x: a nonblocking SDK call is allowed after the one-frame budget with four-frame time still left");
  mock.reported_frames = 1;
  check(prepare(5, true), "prepare the next B once for its nonblocking retries");
  const auto id = adapter::NextPresentId(&owner);
  const auto hold_until = Clock::now() + std::chrono::seconds(5);
  owner.output_limit_clock.Accepted(mock.output_fps, 4, hold_until, false);
  check(present(nonblocking) == DXGI_ERROR_WAS_STILL_DRAWING && present(nonblocking) == DXGI_ERROR_WAS_STILL_DRAWING
            && present(DXGI_PRESENT_TEST) == S_OK && adapter::NextPresentId(&owner) == id
            && receipt.source_sequence == 5 && mock.present_calls == 4,
        "4x to B-only: nonblocking retries and a TEST preserve the source while the previous group still owns the budget");

  mock.output_fps = 0;
  mock.present = DXGI_ERROR_WAS_STILL_DRAWING;
  check(present(nonblocking) == DXGI_ERROR_WAS_STILL_DRAWING && mock.present_calls == 5 && mock.bound_ids.back() == id
            && !adapter::QueryDiagnostics(&owner).output_limit,
        "turning off the limit releases the original retry and exposes the real SDK busy");
  mock.present = S_OK;
  check(present(nonblocking) == S_OK && mock.present_calls == 6 && mock.bound_ids.back() == id,
        "the same source settles once after SDK backpressure");

  mock.output_fps = 104;
  mock.reported_frames = 1;
  const auto live_cap = [&] { return adapter::QueryDiagnostics(&owner).output_limit; };
  check(prepare(6, true) && present(nonblocking) == S_OK && !receipt.generation_scheduled
            && owner.last_group_frames == 1 && live_cap().has_value() && live_cap()->target_fps == 104,
        "confirmed B-only output uses the full target as the base limit, regardless of selected multiplier");
  mock.reported_frames.reset();
  uint64_t next_sequence = 7;
  for (const uint32_t count : {2u, 1u}) {
    const auto selection = adapter::ApplySettings(&owner, {.interpolations = count, .output_fps = 104});
    const bool seeded = prepare(next_sequence++) && present() == S_OK && !receipt.generation_scheduled;
    const bool generated = prepare(next_sequence++) && present() == S_OK && receipt.generation_scheduled;
    check(selection.applied_interpolations == count && seeded && generated && owner.last_group_frames == count + 1,
          "a hot switch charges the actual 3x or 2x group and retains the shared output target");
  }
  const bool ready_to_cancel = prepare(next_sequence);
  const auto cancelled_deadline = Clock::now() + std::chrono::seconds(3);
  owner.output_limit_clock.Accepted(mock.output_fps, owner.last_group_frames, cancelled_deadline, false);
  std::jthread ownership_change([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    mock.output_fps = 0;
  });
  check(ready_to_cancel && present() == S_OK && mock.proxy_entered < cancelled_deadline
            && !adapter::QueryDiagnostics(&owner).output_limit,
        "an explicit zero or loss of ownership cancels a blocking source wait before its old deadline");
  ownership_change.join();
  adapter::Disable(&owner);
  check(!adapter::QueryDiagnostics(&owner).output_limit,
        "loss of independent ownership clears this output's limit state");
}

template <typename Check>
void RunDynamicWorkload(Check check) {
  sdk::DynamicOutput output;
  const auto select = [&] { return output.Select({.enabled = true, .maximum = 2, .target_fps = 116}, 2, 0x1c); };
  const auto mode = select();
  const auto delivery = [&](uint64_t sequence, uint64_t work, bool pending) {
    const auto at = static_cast<int64_t>(sequence) * 18'000'000;
    output.Observe({.source = {.run = mode, .epoch = 1, .sequence = sequence, .source_ns = at, .nr_workload = work,
                              .nr_pending = pending},
        .accepted_mask = 3, .multiplier = 2, .accepted_ns = {at + 10'000'000, at + 2'000'000},
        .first_owner = backend::PacingOwner::NEXUS}, {});
  };
  for (uint64_t n = 1; n <= 120; ++n) delivery(n, 42, false);
  const auto first = output.Read();
  check(first.applied == 2 && first.window_serial != 0 && first.multiplier_observed == 2.
            && first.window_end_ns - first.window_begin_ns >= 2'000'000'000ll,
        "the true paired receipts yield a current two-half physical interval for adaptive NR");
  delivery(121, 0, true);
  const auto unknown = output.Read();
  check(unknown.applied == 2 && unknown.window_serial == 0 && unknown.physical_fps == 0.,
        "an unassociated NR workload cannot use the preceding allocation as this source's rate scope");
  for (uint64_t n = 122; n <= 241; ++n) delivery(n, 84, false);
  const auto changed = output.Read();
  check(changed.intent == first.intent && changed.applied == 2 && changed.window_serial > first.window_serial
            && changed.window_begin_ns >= 122 * 18'000'000ll,
        "the new actual size starts its own observation without forcing a multiplier change");

  struct Session final : sdk::streamline::Session {
    HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept override {
      return E_NOTIMPL;
    }
  };
  using Pacing = backend::PacingOwner;
  adapter::Owner owner;
  owner.options.streamline_session = std::make_shared<Session>();
  owner.last_group_frames = 3;
  auto run = owner.dynamic.Select({.enabled = true, .maximum = 3, .target_fps = 100}, 3, 1u << 3);
  const auto report = [&](uint32_t source, Pacing pacing, uint32_t count, bool complete = true) {
    const auto at = static_cast<int64_t>(source) * 25'000'000;
    owner.source_attempt = {.run = run, .epoch = 1, .sequence = source, .color = source, .source_ns = at};
    auto group = std::make_shared<sdk::PhysicalGroup>(1, source, source, source, run.multiplier);
    owner.last_group_physical = group;
    group->Accepted(0, sdk::sdk_direct::internal::AsQpc(at + 10'000'000), pacing,
                    sdk::sdk_direct::internal::AsQpc(at + 8'000'000), complete, 1, 0, count);
    owner.AcceptSource(group, false, true);
  };
  for (uint32_t n = 1; n <= 81; ++n) {
    if (n % 4 == 0) {
      report(n, Pacing::UNCONFIRMED, 0);
    } else {
      report(n, Pacing::STREAMLINE, 3);
    }
  }
  const auto delivered = owner.last_group_physical->Read();
  const auto measured = adapter::QueryDiagnostics(&owner).dynamic;
  check(delivered.mask == 1 && delivered.streamline_presented == 3 && delivered.phases[1].entered == 0
            && delivered.phases[1].returned == 0 && delivered.phases[2].returned == 0 && owner.OutputBudgetFrames() == 3,
        "the SL batch settles the group budget without inventing an interpolation call or timestamp");
  check(measured.applied == 3 && measured.last_confirmed == 3 && measured.accepted_mask == 1 && !measured.BaseOnly()
            && measured.streamline_presented == 3 && measured.first_owner == Pacing::STREAMLINE
            && measured.delivery == sdk::DynamicDelivery::CONFIRMED && measured.window_serial != 0
            && measured.evidence == backend::dynamic_fg::Evidence::STREAMLINE_REPORTED
            && measured.multiplier_observed == 2.5 && measured.physical_fps > 99.99 && measured.physical_fps < 100.01,
        "Auto includes 60 full SL groups and 20 base-only returns in the same two-second rate");
  report(82, Pacing::UNCONFIRMED, 0);
  const auto paused = adapter::QueryDiagnostics(&owner).dynamic;
  check(paused.applied == 0 && paused.BaseOnly() && paused.streamline_presented == 0 && paused.first_owner == Pacing::UNCONFIRMED
            && paused.delivery == sdk::DynamicDelivery::BASE_ONLY && owner.OutputBudgetFrames() == 1,
        "SL suspension releases unused slots and cannot reuse an old group's interpolation evidence");
  report(83, Pacing::NEXUS, 3);
  check(owner.dynamic.Read().applied == 0 && owner.OutputBudgetFrames() == 1,
        "the same count from an unrelated writer cannot confirm an SL group");
  report(84, Pacing::STREAMLINE, 2);
  check(owner.dynamic.Read().applied == 0 && owner.OutputBudgetFrames() == 1,
        "a mismatched SL count cannot stand in for the committed multiplier");
  report(85, Pacing::STREAMLINE, 3, false);
  check(owner.dynamic.Read().applied == 0 && owner.OutputBudgetFrames() == 3,
        "an unresolved SL range retains the reservation without being reported as applied");
  const auto pair = owner.dynamic.Select({.enabled = true, .maximum = 2, .target_fps = 80}, 2, 1u << 2);
  report(86, Pacing::STREAMLINE, 3);
  check(owner.dynamic.Read().intent == pair.intent && owner.dynamic.Read().applied == 0
            && owner.dynamic.Read().evidence == backend::dynamic_fg::Evidence::NONE,
        "an old SL group cannot confirm a different request or publish its old window");
  run = pair;
  report(87, Pacing::STREAMLINE, 2);
  check(owner.dynamic.Read().applied == 2 && owner.dynamic.Read().accepted_mask == 1
            && owner.dynamic.Read().streamline_presented == 2 && owner.OutputBudgetFrames() == 2,
        "SL 2x requires the new source's own confirmed pair");
}

template <typename Check>
void RunDynamicStability(Check check) {
  {
    Mock legacy;
    adapter::Owner owner;
    legacy.runtime->xellSleep = +[](xell_context_handle_t, uint32_t) { return XELL_RESULT_SUCCESS; };
    const sdk::Settings old_settings{.xell_minimum_interval_us = 10'000};
    const bool booted = legacy.Initialize(owner.window.get(), {}, 0, +[](void*) noexcept { return true; })
        == XEFG_SWAPCHAIN_RESULT_SUCCESS;
    check(booted, "initialize a legacy XeLL writer");
    if (booted) {
      owner.window->SleepBeforeInput(1);
      const auto prior = owner.window->ApplySettings(old_settings);
      owner.SetLiveOutputFps({.fps = 116, .linked = true});
      check(prior.xell_mode_valid && prior.xell_minimum_interval_us == 10'000 && owner.output_fps == 0,
            "the existing live source budget cannot stack with an active legacy XeLL interval");
      owner.output_link_reference.store({.fps = 116, .fresh = true});
      auto linked_auto = old_settings;
      linked_auto.dynamic = {.enabled = true, .target_as_limit = true};
      const auto retained = adapter::SelectSourceSettings(owner, linked_auto);
      check(retained.xell_minimum_interval_us == 10'000 && owner.output_fps == 0,
            "Auto with a fresh display reference must retain the existing legacy XeLL interval");
      const auto released = owner.window->ApplySettings({});
      owner.SetLiveOutputFps({.fps = 116, .linked = true});
      check(released.xell_mode_valid && released.xell_minimum_interval_us == 0 && owner.output_fps == 116,
            "the same live budget starts only after the SDK confirms the legacy interval is released");
      adapter::SelectSourceSettings(owner, old_settings);
      check(owner.output_fps == 0,
            "restoring the legacy XeLL setting retires the temporary Nexus budget first");
    }
  }
  namespace policy = backend::dynamic_fg;
  using Owner = backend::PacingOwner;
  using Group = sdk::DynamicOutput::Run;
  enum class Scenario {
    OWNER, CLOCK, CLOCK_REFERENCE, CLOCK_UNRESOLVED, CLOCK_COST, SCAN_DRIFT, DISPLAY_HOLE, LEGACY_PAIR, PRICE_HIGH, PRICE_LOW
  };
  for (const auto scenario : {Scenario::OWNER, Scenario::CLOCK, Scenario::CLOCK_REFERENCE,
                              Scenario::CLOCK_UNRESOLVED, Scenario::CLOCK_COST, Scenario::SCAN_DRIFT,
                              Scenario::DISPLAY_HOLE, Scenario::LEGACY_PAIR, Scenario::PRICE_HIGH, Scenario::PRICE_LOW}) {
    sdk::DynamicOutput output;
    const auto select = [&] {
      return output.Select({.enabled = true}, (scenario == Scenario::LEGACY_PAIR ? 2u : 3u),
                           (scenario == Scenario::LEGACY_PAIR || scenario == Scenario::PRICE_LOW ? 0xcu : 0x18u));
    };
    const bool fixed_scan = scenario == Scenario::SCAN_DRIFT || scenario == Scenario::DISPLAY_HOLE;
    auto display = (fixed_scan ? policy::DisplayMode::FIXED_FULL_SCAN : policy::DisplayMode::VRR);
    if (scenario == Scenario::CLOCK_REFERENCE) {
      display = policy::DisplayMode::TEARING;
    }
    const policy::Limits external{.external_output = 116, .refresh_hz = 120., .display = display};
    auto unobserved = external;
    if (scenario == Scenario::SCAN_DRIFT) {
      unobserved.refresh_hz = 119.9;
    } else {
      unobserved.external_output = 0;
    }
    if (scenario == Scenario::DISPLAY_HOLE) {
      unobserved.refresh_hz = 0.;
      unobserved.display = policy::DisplayMode::UNKNOWN;
    }
    int64_t base = 1'000'000'000;
    uint64_t seq = 0;
    constexpr int64_t three_at_114 = 26'315'790, four_at_114 = 35'087'720;
    const auto group = [&](Group run, int64_t source_period, Owner pacing, const policy::Limits& environment,
                           bool images = true) {
      base += source_period;
      sdk::DynamicOutput::Delivery picture{
          .source = {.run = run, .epoch = 1, .sequence = ++seq, .color = seq, .source_ns = base - 40'000'000},
          .accepted_mask = (images ? (1u << run.multiplier) - 1 : 1u), .multiplier = run.multiplier,
          .accepted_ns = {base}, .first_owner = pacing, .attempted = true};
      for (uint32_t phase = 1; images && phase < run.multiplier; ++phase) {
        picture.accepted_ns[phase] = base - source_period * (run.multiplier - phase) / run.multiplier;
      }
      output.Observe(picture, environment);
    };
    const auto observe = [&](Group run, int64_t source_period, Owner pacing, int windows) {
      auto window = output.Read().window_serial;
      for (int n = 0; select().intent == run.intent && windows > 0 && n < 500; ++n) {
        group(run, source_period, pacing, external);
        const auto current = output.Read().window_serial;
        if (current != 0 && current != window) {
          --windows;
          window = current;
        }
      }
      return output.Read();
    };
    const auto first = select();
    if (scenario == Scenario::LEGACY_PAIR) {
      const auto next = observe(first, 20'000'000, Owner::NEXUS, 2);
      check(next.desired == 3 && next.decision == policy::Action::PROBE_UP,
            "a measured low legacy pair can still ask for the adjacent 3x receiver");
      const auto higher = select();
      group(first, 20'000'000, Owner::NEXUS, external);
      check(output.Read().intent == higher.intent && output.Read().applied == 0,
            "a late legacy I and B cannot confirm the next high receiver");
      const auto recovered = observe(higher, 25'862'070, Owner::INTEL_SDK, 1);
      check(recovered.desired == 3 && recovered.applied == 3 && recovered.decision == policy::Action::ACCEPT_TRIAL
                && recovered.first_owner == Owner::INTEL_SDK,
            "same-intent 3x Intel output still wins after a genuine 2x Nexus delivery");
      continue;
    }

    if (scenario == Scenario::PRICE_HIGH || scenario == Scenario::PRICE_LOW) {
      constexpr int64_t three_at_110 = 27'272'728;
      const bool up = scenario == Scenario::PRICE_HIGH;
      const uint32_t mode = (up ? 4u : 2u);
      const auto owner = (up ? Owner::NVIDIA_DRIVER : Owner::NEXUS);
      const auto trial = observe(first, three_at_110, Owner::INTEL_SDK, 2);
      check(trial.desired == mode && trial.decision == (up ? policy::Action::PROBE_UP : policy::Action::PROBE_DOWN),
            "actual 110 FPS at 3x starts the bounded legal neighbor trial");
      const auto candidate = select();
      for (int n = 0; n < (up ? 8 : 12); ++n) {
        group(candidate, (up ? 27'000'000 : 35'000'000), owner, external, false);
      }
      group(candidate, 40'000'000, owner, external);
      check(output.Read().applied == mode, "the priced trial has its own first physical I and B");
      const auto measured = observe(candidate, (up ? 34'482'760 : 17'241'380), owner, 1);
      if (up) {
        // .256s * 110 - (8B + 4 accepted) = 16.16, not 8 * (4 - 1) = 24.
        check(measured.desired == 4 && measured.decision == policy::Action::ACCEPT_TRIAL,
              "the 116 FPS high mode repays 16.16 lost changes measured from old actual output");
      } else {
        // .46s * 110 - (12B + 2 accepted) = 36.6, not 12 * (2 - 1) = 12.
        check(measured.desired == 3 && measured.decision == policy::Action::RESTORE,
              "the 116 FPS low mode cannot repay 36.6 lost changes measured from old actual output");
      }
      continue;
    }

    const auto incumbent_period = (scenario == Scenario::CLOCK_COST ? 27'272'728 : three_at_114);
    const auto initial = observe(first, incumbent_period, Owner::NVIDIA_DRIVER, 2);
    check(initial.desired == 4 && initial.decision == policy::Action::PROBE_UP,
          "an unresolved two FPS difference allows the first bounded 3x to 4x trial");
    const auto candidate = select();
    if (scenario != Scenario::OWNER) {
      group(first, three_at_114, Owner::NVIDIA_DRIVER, external);
      check(output.Read().intent == candidate.intent && output.Read().applied == 0,
            "delayed receipts from the settled 3x do not confirm a fresh 4x intent");
      if (scenario == Scenario::CLOCK_COST) {
        // Twelve B-only turns lose 36 changes during handoff. A six-FPS
        // improvement over the next four seconds cannot pay that cost.
        for (int n = 0; n < 12; ++n) {
          group(candidate, four_at_114, Owner::NVIDIA_DRIVER, n < 6 ? external : unobserved, false);
        }
      }
      group(candidate, four_at_114, Owner::NVIDIA_DRIVER, unobserved);
      const auto moment = output.Read();
      const auto live_goal = (scenario == Scenario::DISPLAY_HOLE ? 0. : scenario == Scenario::CLOCK_REFERENCE ? 120. : 116.);
      check(moment.applied == 4 && moment.external_output == unobserved.external_output && moment.goal.effective == live_goal,
            "the real 4x, known external limit and live fallback target are still reported truthfully");
      if (scenario == Scenario::CLOCK_UNRESOLVED) {
        for (int n = 0; n < 80 && output.Read().intent == candidate.intent; ++n) {
          group(candidate, four_at_114, Owner::NVIDIA_DRIVER, unobserved);
        }
        check(output.Read().desired == 3 && output.Read().decision == policy::Action::RESTORE,
              "an entire interval without comparable external evidence takes the old bounded restore");
        continue;
      }
    } else {
      group(candidate, four_at_114, Owner::NVIDIA_DRIVER, external);
    }
    const auto declined = observe(candidate, scenario == Scenario::CLOCK_COST ? 34'482'760 : four_at_114,
                                  Owner::NVIDIA_DRIVER, 2);
    const auto restored_three = declined.desired == 3 && declined.decision == policy::Action::RESTORE;
    switch (scenario) {
      case Scenario::CLOCK_COST:
        check(restored_three, "a clock observation gap does not erase the cost of B-only turns during handoff");
        break;
      case Scenario::SCAN_DRIFT:
        check(restored_three, "same-mode fixed scan samples at 119.9 and 120.0 do not re-anchor the trial");
        break;
      case Scenario::DISPLAY_HOLE:
        check(restored_three, "a temporary missing display result at the real first 4x does not re-anchor the trial");
        break;
      default:
        check(restored_three, "observed 114 FPS at 4x restores 3x across a temporary clock observation");
        break;
    }
    if (declined.desired != 3 || scenario != Scenario::OWNER) continue;
    const auto restored = select();
    observe(restored, three_at_114, Owner::NVIDIA_DRIVER, 1);
    group(restored, three_at_114, Owner::INTEL_SDK, external);
    check(output.Read().first_owner == Owner::INTEL_SDK && output.Read().applied == 3,
          "one accepted Intel 3x group still reports its native owner");
    const auto steady = observe(restored, three_at_114, Owner::NVIDIA_DRIVER, 3);
    check(steady.intent == restored.intent && steady.desired == 3 && steady.window_serial != 0,
          "one Intel group amid otherwise identical NVIDIA 3x output does not reopen the failed 4x");
    if (steady.desired != 3) continue;
    const auto supply_changed = observe(restored, 30'000'000, Owner::NVIDIA_DRIVER, 4);
    check(supply_changed.desired == 4 && supply_changed.decision == policy::Action::PROBE_UP,
          "a real sustained 3x loss still permits a fresh neighboring trial");
    const auto benefited = observe(select(), 34'482'760, Owner::NVIDIA_DRIVER, 1);
    check(benefited.desired == 4 && benefited.applied == 4 && benefited.decision == policy::Action::ACCEPT_TRIAL,
          "fresh actual 116 FPS still wins under the existing comparison policy");
  }
}

template <typename Check>
void RunDynamicExternalLimit(Check check) {
  sdk::DisplayHints display{.monitor = reinterpret_cast<HMONITOR>(uintptr_t{1}), .profile_limit = 116,
      .nominal_refresh = 120., .vrr = {.status = backend::standalone_vfg::DisplayVrrStatus::OK,
                                     .enabled = true, .requested = true, .in_vrr_mode = true}};
  const auto handoff = [&](sdk::DynamicReturnClock& cadence, int64_t period, backend::PacingOwner owner, uint32_t cap = 0,
                          std::optional<uint32_t> bypassed_gate = std::nullopt, bool software_waited = false,
                          int64_t at = 1'000'000'000) {
    backend::dynamic_fg::Limits limits;
    const auto multiplier = (owner == backend::PacingOwner::NEXUS ? 2u : 3u);
    for (uint32_t source = 1; source <= 8; ++source) {
      sdk::PhysicalGroup fresh(1, source, 1, source, multiplier);
      for (const auto phase : {1u, 2u, 0u}) {
        if (phase >= multiplier) continue;
        at += period;
        const auto hold = (phase == 1 ? 1'400'000ll : phase == 2 ? 5'100'000ll : 3'600'000ll);
        fresh.Accepted(phase, sdk::sdk_direct::internal::AsQpc(at), owner,
                       sdk::sdk_direct::internal::AsQpc(at - hold), true, 1, 0);
      }
      if (bypassed_gate) {
        fresh.ExpectGate(*bypassed_gate);
        if (*bypassed_gate != 0) fresh.ResolveGate(*bypassed_gate, false);
      }
      if (software_waited) fresh.RecordSoftwareWait();
      limits = cadence.Observe(display, fresh.Read(), cap);
    }
    return limits;
  };
  sdk::DynamicReturnClock verified;
  const auto proven = handoff(verified, 8'620'690, backend::PacingOwner::INTEL_SDK);
  const auto automatic = backend::dynamic_fg::ResolveGoal({}, proven);
  check(proven.external_output == 116 && proven.nexus_output == 0 && automatic.effective == 116
            && automatic.source == backend::dynamic_fg::GoalSource::EXTERNAL_LIMIT,
        "physical B and I blocked by the same external 116 grant drive Auto without adding Nexus limit");
  const auto verified_scope = verified.ScopeEpoch();
  const auto incomplete_return = 1'300'000'000ll;
  sdk::PhysicalGroup incomplete(1, 9, 1, 9, 3);
  incomplete.Accepted(0, sdk::sdk_direct::internal::AsQpc(incomplete_return), backend::PacingOwner::UNCONFIRMED,
      sdk::sdk_direct::internal::AsQpc(incomplete_return - 2'000'000), false, 1, 0);
  check(verified.Observe(display, incomplete.Read(), 0).external_output == 116 && verified.ScopeEpoch() == verified_scope,
        "an incomplete physical group does not revoke a previously verified external limiter");
  check(handoff(verified, 8'000'000, backend::PacingOwner::INTEL_SDK, 0, std::nullopt, false,
                incomplete_return).external_output == 0 && verified.ScopeEpoch() != verified_scope,
        "actual early returns rather than an unknown group still disconfirm external 116");
  sdk::DynamicReturnClock fixed_clock;
  auto fixed = display;
  fixed.vrr.requested = false;
  fixed.vrr.in_vrr_mode = false;
  const auto as_qpc = sdk::sdk_direct::internal::AsQpc;
  fixed_clock.Observe(fixed, incomplete.Read(), 0);
  fixed_clock.ObserveScan(101, as_qpc(1'400'000'000));
  fixed_clock.ObserveScan(102, as_qpc(1'408'333'333));
  const auto fixed_nominal = fixed_clock.Observe(fixed, incomplete.Read(), 0);
  const auto fixed_epoch = fixed_clock.ScopeEpoch();
  fixed_clock.ObserveScan(103, as_qpc(1'416'673'617));
  const auto fixed_resample = fixed_clock.Observe(fixed, incomplete.Read(), 0);
  check(fixed_nominal.display == backend::dynamic_fg::DisplayMode::FIXED_FULL_SCAN && fixed_nominal.refresh_hz == 120.
            && fixed_resample.refresh_hz == 119.9 && fixed_clock.ScopeEpoch() == fixed_epoch,
        "a real fixed scan resample reports the measured rate without inventing a new hardware mode");
  auto missing_display = fixed;
  missing_display.nominal_refresh = 0.;
  missing_display.vrr = {};
  const auto unavailable = fixed_clock.Observe(missing_display, incomplete.Read(), 0);
  check(unavailable.display == backend::dynamic_fg::DisplayMode::UNKNOWN && fixed_clock.ScopeEpoch() == fixed_epoch,
        "a failed display observation cannot on its own close the physical mode");
  fixed.nominal_refresh = 60.;
  const auto switched = fixed_clock.Observe(fixed, incomplete.Read(), 0);
  check(fixed_clock.ScopeEpoch() != fixed_epoch && switched.display == backend::dynamic_fg::DisplayMode::UNKNOWN,
        "a confirmed nominal 120-to-60 change starts a new hardware scope, discarding the preceding scan measurement");
  sdk::DynamicReturnClock refresh_only;
  const auto no_frl = handoff(refresh_only, 8'333'333, backend::PacingOwner::INTEL_SDK);
  check(no_frl.external_output == 0 && backend::dynamic_fg::ResolveGoal({}, no_frl).source == backend::dynamic_fg::GoalSource::VRR_HEADROOM,
        "the same DRS hint and a 120Hz return do not masquerade as an external output cap");
  sdk::DynamicReturnClock only_meter;
  check(handoff(only_meter, 8'620'690, backend::PacingOwner::NVIDIA_DRIVER).external_output == 0,
        "a known NVAPI batch alone cannot teach an independent driver limiter");
  sdk::DynamicReturnClock unpaced_legacy;
  check(handoff(unpaced_legacy, 8'620'690, backend::PacingOwner::NEXUS).external_output == 116,
        "a managed legacy writer with no timer can separately confirm a real external 116 limit");
  sdk::DynamicReturnClock nexus_with_profile;
  check(handoff(nexus_with_profile, 8'620'690, backend::PacingOwner::NEXUS, 116).external_output == 0,
        "a Nexus-paced trace under its own equal cap cannot teach external FRL from a matching profile");
  sdk::DynamicReturnClock expedited, gated_base, serial;
  check(handoff(expedited, 8'620'690, backend::PacingOwner::UNCONFIRMED, 0, 2).external_output == 0
            && handoff(gated_base, 8'620'690, backend::PacingOwner::UNCONFIRMED, 0, 0).external_output == 0
            && handoff(serial, 8'620'690, backend::PacingOwner::UNCONFIRMED, 0, std::nullopt, true).external_output == 0,
        "a writer's gate or completed software wait cannot establish an independent FRL");
  sdk::DynamicReturnClock nexus;
  display.profile_limit = 0;
  const auto internal = handoff(nexus, 8'620'690, backend::PacingOwner::NVIDIA_DRIVER, 116);
  check(internal.nexus_output == 116 && internal.external_output == 0
            && backend::dynamic_fg::ResolveGoal({}, internal).source == backend::dynamic_fg::GoalSource::NEXUS_LIMIT,
        "only the existing Nexus budget is named when the external limiter is disabled");
}

template <typename Check>
void Run(Check check) {
  CheckPhysicalOutputRebinding(check);
  Mock mock;
  auto owner = std::make_unique<adapter::Owner>();
  owner->options = {.resolve = &Mock::Resolve, .context = &mock};
  const bool initialized = mock.Initialize(owner->window.get()) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(initialized, "XeFG mock owner initializes");
  if (!initialized) return;
  auto* proxy = owner->window->SwapChain();
  check(mock.fixed_buffer_count == 1 && backend::SupportsResizeBufferCount(proxy, 0)
            && backend::SupportsResizeBufferCount(proxy, 1) && !backend::SupportsResizeBufferCount(proxy, 2),
        "the Intel presenting owner preserves its actual buffer count across resize");
  backend::WindowReceiptDx12 receipt;
  auto frame = mock.Frame(1);
  auto* context = owner.get();
  const auto prepare = [&] { return adapter::Prepare(context, &frame, &receipt); };
  const auto present = [&](UINT flags = 0) { return adapter::Present(context, 0, flags, &receipt); };

  mock.get_buffer = DXGI_ERROR_INVALID_CALL;
  check(prepare() == backend::WindowResult::FAILED && present() == DXGI_ERROR_INVALID_CALL && !mock.recording,
        "GetBuffer failure leaves no open list and preserves HRESULT");
  mock.get_buffer = S_OK;
  mock.fail_tag = XEFG_SWAPCHAIN_RES_DEPTH;
  mock.auto_complete = false;
  mock.fail_signal = true;
  check(prepare() == backend::WindowResult::FAILED && present() == E_ACCESSDENIED
            && receipt.first_read_fence == nullptr && mock.executed == 1 && mock.camera_neutral_marked && mock.motion.refs > 1
            && mock.waits == std::vector<std::pair<ID3D12Fence*, uint64_t>>{
                {mock.fence.As<ID3D12Fence>(), 3}, {mock.guide_fence.As<ID3D12Fence>(), 7}},
        "the marked SDK list executes partial Tags and retains resources through failed Signal");

  frame = mock.Frame(2);
  frame.do_not_wait = true;
  mock.fail_tag = XEFG_SWAPCHAIN_RES_COUNT;
  check(prepare() == backend::WindowResult::WARMING && present(DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING
            && mock.signals == std::vector<uint64_t>{1, 1} && mock.present_calls == 0 && mock.motion.refs > 1,
        "nonblocking busy slot retains its frame and polls a successfully signaled value only");
  mock.completed = 1;
  mock.auto_complete = true;
  mock.present = DXGI_ERROR_WAS_STILL_DRAWING;
  check(present(DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING && receipt.first_read_value == 2,
        "deferred Prepare publishes the read fence at the first actual Present");
  const auto retry_id = mock.bound_ids.back();
  check(present(DXGI_PRESENT_TEST) == S_OK && mock.test_calls == 1 && mock.status_calls == 1,
        "TEST leaves owner state untouched and takes no formal status sample");
  mock.present = S_OK;
  mock.query_result = XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES;
  check(present(DXGI_PRESENT_DO_NOT_WAIT) == S_OK && mock.bound_ids.back() == retry_id
            && mock.bound_ids[mock.bound_ids.size() - 2] == retry_id && receipt.reset_to_scratch
            && !receipt.generation_scheduled && mock.signals.back() > receipt.first_read_value,
        "retry rebinds its ID, preserves a query warning and fences after Present");
  const auto retry = adapter::QueryDiagnostics(context).submission;
  check(retry.present_status_valid && retry.present_status_result == XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES,
        "positive LastPresentStatus warning retains its raw value and output");

  mock.query_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  frame = mock.Frame(3);
  frame.nr_edited = true;
  frame.ui = mock.ui.As<ID3D12Resource>();
  frame.complete_base = frame.final_color;
  mock.tags.clear();
  check(prepare() == backend::WindowResult::READY && present() == S_OK && receipt.reset_to_scratch
            && mock.tags == std::vector<xefg_swapchain_resource_type_t>{XEFG_SWAPCHAIN_RES_BACKBUFFER,
                XEFG_SWAPCHAIN_RES_MOTION_VECTOR, XEFG_SWAPCHAIN_RES_DEPTH, XEFG_SWAPCHAIN_RES_UI},
        "accepted NR edit change resets history and tags complete base plus UI without HUDless");
  frame = mock.Frame(4);
  frame.nr_edited = true;
  frame.ui = mock.ui.As<ID3D12Resource>();
  frame.complete_base = frame.final_color;
  frame.jitter_x = -.375f;
  frame.jitter_y = .25f;
  check(prepare() == backend::WindowResult::READY && present() == S_OK && receipt.generation_scheduled
            && mock.tagged_frame_time_ms == 0.f && mock.tagged_jitter_pixels == std::array{-.375f, .25f},
        "a valid pair keeps the frontend's jitter when the resolved camera supplies none");

  frame = mock.Frame(5);
  mock.camera_jitter_pixels = std::array{.25f, -.125f};
  mock.id_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
  check(prepare() == backend::WindowResult::READY && present() == S_OK && !receipt.generation_scheduled && !mock.enabled
            && mock.tagged_jitter_pixels == *mock.camera_jitter_pixels,
        "SetPresentId failure disables generation and preserves the accepted base");
  const auto failed_id = mock.bound_ids.back();
  mock.id_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  frame = mock.Frame(6);
  frame.frame_time_ms = 23.5f;
  mock.present = DXGI_STATUS_OCCLUDED;
  check(prepare() == backend::WindowResult::READY && present() == DXGI_STATUS_OCCLUDED
            && mock.bound_ids.back() > failed_id && mock.tagged_frame_time_ms == 23.5f,
        "a new attempted ID tags the supplied render time even if the base is later occluded");
  mock.present = S_OK;
  frame = mock.Frame(7);
  check(prepare() == backend::WindowResult::READY && present() == S_OK && receipt.reset_to_scratch,
        "a nonaccepted attempt does not seed history");

  frame = mock.Frame(8);
  mock.fail_tag = XEFG_SWAPCHAIN_RES_DEPTH;
  check(prepare() == backend::WindowResult::WARMING && present() == S_OK
          && receipt.first_read_fence != nullptr && !receipt.generation_scheduled,
        "partially tagged base is accepted after teardown of the failed interpolation attempt");
  frame = mock.Frame(9);
  mock.fail_disable = true;
  const auto present_calls = mock.present_calls;
  check(prepare() == backend::WindowResult::FAILED && FAILED(present()) && mock.present_calls == present_calls,
        "rejected disable prevents an unsafe fallback Present");
  mock.fail_disable = false;
  mock.fail_tag = XEFG_SWAPCHAIN_RES_COUNT;
  frame = mock.Frame(10);
  check(prepare() == backend::WindowResult::READY && present() == S_OK && receipt.reset_to_scratch,
        "accepted history recovers after a failed stop");
  frame = mock.Frame(11);
  mock.reject_interpolation = true;
  check(prepare() == backend::WindowResult::READY && present() == S_OK && !receipt.generation_scheduled
          && adapter::QueryDiagnostics(context).submission.sdk_present.framesPresented == 2,
        "SDK count is recorded even when the interpolation result contradicts it");
  mock.reject_interpolation = false;

  check(adapter::BeginResizeChecked(context) == S_OK, "resize drains the owner and releases old slots");
  mock.end_resize_result = XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE;
  check(adapter::EndResize(context, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) == backend::WindowResult::WARMING
            && adapter::QueryDiagnostics(context).resize_end_result == XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE,
        "a usable resized base can present while SDK properties are unavailable");
  frame = mock.Frame(12);
  mock.tags.clear();
  check(prepare() == backend::WindowResult::WARMING && present() == S_OK && receipt.first_color_read_submitted
            && !receipt.generation_scheduled && mock.tags.empty(),
        "the new generation presents its base without any interpolation tags");
  mock.end_resize_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(adapter::EndResize(context, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) == backend::WindowResult::READY,
        "resize can explicitly recover the same physical generation");
  frame = mock.Frame(13);
  check(prepare() == backend::WindowResult::READY && present() == S_OK && receipt.reset_to_scratch
            && !receipt.generation_scheduled,
        "the first eligible base seeds fresh interpolation history after recovery");
  frame = mock.Frame(14);
  check(prepare() == backend::WindowResult::READY && present() == S_OK && receipt.generation_scheduled,
        "the following eligible pair can generate");
  frame = mock.Frame(15);
  mock.estimate_reference_sequence = 13;
  check(prepare() == backend::WindowResult::READY && present() == S_OK && receipt.reset_to_scratch
            && !receipt.generation_scheduled,
        "an estimated reference behind the last accepted base cannot authorize interpolation");
  frame = mock.Frame(16);
  mock.estimate_reference_sequence = 15;
  check(prepare() == backend::WindowResult::READY && present() == S_OK && !receipt.reset_to_scratch
            && receipt.generation_scheduled,
        "a matching estimate can follow the newly accepted base");
  check(adapter::BeginResizeChecked(context) == S_OK, "the next resize can retire the recovered generation");
  mock.color_space = DXGI_ERROR_INVALID_CALL;
  check(adapter::EndResize(context, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) == backend::WindowResult::FAILED,
        "a rejected physical color space keeps the base unavailable");
  mock.color_space = S_OK;
  check(adapter::EndResize(context, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709) == backend::WindowResult::READY,
        "the base becomes available once the physical color space is restored");

  Mock::Com physical{&mock};
  physical.Set(32, +[](Mock::Com* self, UINT* latency) -> HRESULT {
    if (self->refs == 0) return DXGI_ERROR_INVALID_CALL;
    *latency = 2;
    return S_OK;
  });
  sdk::ComPtr<IDXGISwapChain2> staged_owner;
  staged_owner.Attach(physical.As<IDXGISwapChain2>());
  mock.latency_chain = staged_owner.Get();
  sdk::ComPtr<IDXGISwapChain4> outstanding = owner->window->SwapChain();
  auto application_latency = backend::TakeXeFGApplicationLatencyChain(outstanding.Get());
  check(application_latency.Get() == staged_owner.Get() && physical.refs == 2
            && backend::TakeXeFGApplicationLatencyChain(outstanding.Get()) == nullptr,
        "frontend takes one reference to the original physical latency target");
  const std::weak_ptr<sdk::Runtime> runtime = mock.runtime;
  mock.runtime.reset();
  owner.release();
  check(!adapter::TryDestroy(context) && mock.fg_destroys == 1 && mock.ll_destroys == 0 && !runtime.expired(),
        "-19 keeps XeLL and owner alive after FG's terminal destroy");
  check(!adapter::TryDestroy(context) && mock.fg_destroys == 1 && mock.ll_destroys == 0 && !runtime.expired()
            && adapter::QueryDiagnostics(context).retirement_result == XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE,
        "another retirement attempt stays blocked while the external proxy reference is held");
  outstanding.Reset();
  check(adapter::TryDestroy(context) && mock.fg_destroys == 1 && mock.ll_destroys == 1 && runtime.expired(),
        "returning proxy refs permits remaining retirement without destroying FG twice");
  staged_owner.Reset();
  UINT latency = 0;
  check(physical.refs == 1 && application_latency->GetMaximumFrameLatency(&latency) == S_OK && latency == 2,
        "frontend can still control the original physical chain after the old owners retire");
  application_latency.Reset();
  check(physical.refs == 0, "frontend releases the last reference to the physical chain");

  Mock failed_init;
  void* retired = nullptr;
  auto initializing = std::make_unique<adapter::Owner>();
  initializing->options = {.retirement_failure = +[](void* owner, xefg_swapchain_result_t result, void* state) noexcept {
      if (result == XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE) {
        *static_cast<void**>(state) = owner;
      }
    }, .context = &retired};
  failed_init.color_space = DXGI_ERROR_INVALID_CALL;
  sdk::ComPtr<IDXGISwapChain4> initialization_reference = failed_init.proxy.As<IDXGISwapChain4>();
  const auto failure = failed_init.Initialize(initializing->window.get());
  const auto failed_owner = initializing.release();
  check(failure == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED && !adapter::TryDestroy(failed_owner)
            && retired == failed_owner && failed_init.ll_destroys == 0,
        "partial initialization transfers failed cleanup to the retirement callback");
  check(!adapter::TryDestroy(failed_owner) && failed_init.fg_destroys == 1 && failed_init.ll_destroys == 0,
        "retirement of a partially initialized owner also waits for proxy destruction");
  initialization_reference.Reset();
  check(adapter::TryDestroy(failed_owner) && failed_init.fg_destroys == 1 && failed_init.ll_destroys == 1,
        "partially initialized owner retires after returning the remaining references");

  Mock no_lifetime;
  sdk::Window unpublished;
  no_lifetime.set_proxy_private_data = E_ACCESSDENIED;
  check(no_lifetime.Initialize(&unpublished) == XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE
            && unpublished.Close() == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && no_lifetime.fg_destroys == 1 && no_lifetime.ll_destroys == 1,
        "a proxy without a lifetime witness fails initialization before publication and retires normally");

  Mock composition;
  sdk::Window window;
  const bool composition_ready = composition.Initialize(&window) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(composition_ready, "UI cadence fixture initializes");
  if (!composition_ready) return;
  sdk::Frame ui_frame{.base = {.texture = composition.backbuffer.As<ID3D12Resource>()},
      .motion = {.texture = composition.motion.As<ID3D12Resource>()}, .depth = {.texture = composition.depth.As<ID3D12Resource>()},
      .ui = {.texture = composition.ui.As<ID3D12Resource>()}, .source_epoch = 1, .camera_valid = true};
  sdk::Receipt ui_receipt;
  const auto prepare_ui = [&](uint32_t id) {
    ui_frame.source_sequence = id;
    ui_frame.color_version = id;
    ui_frame.present_id = id;
    return window.Prepare(ui_frame, &ui_receipt);
  };
  const auto present_ui = [&](UINT flags = 0) { return window.Present(0, flags, nullptr, &ui_receipt); };
  const auto accept_ui = [&](uint32_t id) {
    return prepare_ui(id) == XEFG_SWAPCHAIN_RESULT_SUCCESS && present_ui() == S_OK;
  };
  check(accept_ui(1) && ui_receipt.ui_state_result == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && composition.ui_states == std::vector{XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED},
        "a new context establishes UI composition with a real setter receipt");
  bool steady_ui = true;
  for (uint32_t id = 2; id <= 8; ++id) {
    steady_ui &= accept_ui(id) && ui_receipt.GeneratedOutputWasQueued() && !ui_receipt.ui_state_result.has_value();
  }
  std::printf("XeFG UI composition cadence (MOCK): prepares=8 setter_calls=%zu resource_tags=%zu\n",
              composition.ui_states.size(), composition.tags.size());
  check(steady_ui && composition.ui_states.size() == 1 && composition.tags.size() == 32,
        "steady UI skips the redundant setter and keeps each frame's B, M, D and UI tags");

  ui_frame.ui = {};
  ui_frame.do_not_wait = true;
  const bool prepared_without_ui = prepare_ui(9) == XEFG_SWAPCHAIN_RESULT_SUCCESS
      && ui_receipt.ui_state_result == XEFG_SWAPCHAIN_RESULT_SUCCESS
      && composition.ui_states.back() == XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_DISABLED;
  const auto transition_calls = composition.ui_states.size();
  composition.present = DXGI_ERROR_WAS_STILL_DRAWING;
  const bool retry_ui = present_ui(DXGI_PRESENT_DO_NOT_WAIT) == DXGI_ERROR_WAS_STILL_DRAWING;
  composition.present = S_OK;
  check(prepared_without_ui && retry_ui && present_ui(DXGI_PRESENT_TEST) == S_OK
            && present_ui(DXGI_PRESENT_DO_NOT_WAIT) == S_OK && composition.ui_states.size() == transition_calls
            && composition.bound_ids[composition.bound_ids.size() - 2] == 9 && composition.bound_ids.back() == 9,
        "closing UI switches composition once; retry and TEST reuse the same prepared ID");
  ui_frame.do_not_wait = false;
  ui_frame.ui.texture = composition.ui.As<ID3D12Resource>();
  composition.ui_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
  check(prepare_ui(10) == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT
            && ui_receipt.ui_state_result == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT
            && !ui_receipt.interpolation_enabled && !composition.enabled && present_ui() == S_OK,
        "a failed setter keeps its raw result and allows only the complete base");
  composition.ui_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(accept_ui(11) && ui_receipt.ui_state_result == XEFG_SWAPCHAIN_RESULT_SUCCESS,
        "the next legal preparation retries the failed UI state");
  check(window.Disable() == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && accept_ui(12) && ui_receipt.ui_state_result == XEFG_SWAPCHAIN_RESULT_SUCCESS,
        "re-enabling generation reestablishes the unchanged UI state");
  bool base_ready = false;
  check(window.BeginResize() == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && window.EndResize(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, base_ready) == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && base_ready && accept_ui(13) && ui_receipt.ui_state_result == XEFG_SWAPCHAIN_RESULT_SUCCESS,
        "resize reestablishes the UI state in the next usable generation");
  composition.query_result = XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS;
  const bool status_missing = accept_ui(14) && !ui_receipt.present_status_valid;
  composition.query_result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(status_missing && accept_ui(15) && ui_receipt.ui_state_result == XEFG_SWAPCHAIN_RESULT_SUCCESS,
        "an unknown accepted SDK status does not keep stale UI composition proof");
  composition.present = DXGI_STATUS_OCCLUDED;
  const bool occluded = prepare_ui(16) == XEFG_SWAPCHAIN_RESULT_SUCCESS && present_ui() == DXGI_STATUS_OCCLUDED;
  composition.present = S_OK;
  check(occluded && accept_ui(17) && ui_receipt.ui_state_result == XEFG_SWAPCHAIN_RESULT_SUCCESS,
        "a nonaccepted Present reestablishes UI state on the next new preparation");

  const auto prepare_base = [&](Mock* fixture, adapter::Owner* active_owner, uint64_t sequence) {
    const auto source = fixture->Frame(sequence);
    return adapter::Prepare(active_owner, &source, &receipt) == backend::WindowResult::READY;
  };
  const auto accept_base = [&](Mock* fixture, adapter::Owner* active_owner, uint64_t sequence) {
    return prepare_base(fixture, active_owner, sequence) && adapter::Present(active_owner, 0, 0, &receipt) == S_OK;
  };

  struct InitializationObservation {
    std::optional<sdk::InitializationCapacity> capacity;
    std::optional<xefg_swapchain_result_t> result;
    bool rebind = false;
  };
  const auto observe_initialization = [](Mock* fixture, InitializationObservation* observation, uint32_t count = 3) {
    const DXGI_SWAP_CHAIN_DESC1 description{
        .Width = 20, .Height = 10, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .BufferCount = 1};
    const backend::CreateWindowDx12 input{
        .queue = fixture->queue.As<ID3D12CommandQueue>(), .factory = fixture->factory.As<IDXGIFactory2>(),
        .window = reinterpret_cast<HWND>(fixture), .description = &description};
    const adapter::Options options{
        .context = observation, .settings = {.interpolations = count},
        .observe_initialization = +[](const sdk::InitializationCapacity& capacity, xefg_swapchain_result_t result,
                                       bool rebind, void* context) noexcept {
          *static_cast<InitializationObservation*>(context) = {.capacity = capacity, .result = result, .rebind = rebind};
        }};
    void* context = nullptr;
    sdk::ComPtr<IDXGISwapChain4> output;
    const auto result = adapter::Create(&input, options, &context, output.GetAddressOf(), nullptr, nullptr, fixture->runtime);
    output.Reset();
    adapter::TryDestroy(context);
    return result;
  };

  Mock rejected_capacity;
  rejected_capacity.max_supported_interpolations = 3;
  rejected_capacity.format_max_interpolations = 2;
  rejected_capacity.swap_chain_init_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
  InitializationObservation rejected_attempt;
  check(observe_initialization(&rejected_capacity, &rejected_attempt) == backend::WindowResult::FAILED
            && rejected_attempt.capacity.has_value() && !rejected_attempt.rebind
            && rejected_attempt.capacity->requested_interpolations == 3 && rejected_attempt.capacity->device_max == 3u
            && rejected_attempt.capacity->format_query_result == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && rejected_attempt.capacity->format_max == 2u && rejected_attempt.capacity->submitted_max == 2u
            && rejected_attempt.capacity->swap_chain_result == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT
            && rejected_attempt.result == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT
            && !rejected_attempt.capacity->readback_result && !rejected_attempt.capacity->initialized_max
            && !rejected_attempt.capacity->post_init_device_max && !rejected_attempt.capacity->applied_interpolations
            && rejected_capacity.fg_destroys == 1,
        "the initial capacity observer reports the format-capped request and a separately rejected swap chain init");

  Mock failed_readback;
  failed_readback.max_supported_interpolations = 3;
  failed_readback.initialization_readback_result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
  InitializationObservation readback_attempt;
  check(observe_initialization(&failed_readback, &readback_attempt, 2) == backend::WindowResult::FAILED
            && readback_attempt.capacity.has_value()
            && readback_attempt.capacity->swap_chain_result == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && readback_attempt.capacity->readback_result == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT
            && !readback_attempt.capacity->initialized_max && !readback_attempt.capacity->applied_interpolations
            && failed_readback.initialized_interpolations == std::vector{3u},
        "a failed initialization readback has its own result and reports no initialized or applied count");

  Mock limited_capacity;
  InitializationObservation limited_attempt;
  check(observe_initialization(&limited_capacity, &limited_attempt) == backend::WindowResult::READY
            && limited_attempt.capacity.has_value() && !limited_attempt.rebind
            && limited_attempt.capacity->requested_interpolations == 3 && limited_attempt.capacity->device_max == 1u
            && limited_attempt.capacity->format_max == 1u && limited_attempt.capacity->submitted_max == 1u
            && limited_attempt.capacity->swap_chain_result == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && limited_attempt.capacity->readback_result == XEFG_SWAPCHAIN_RESULT_SUCCESS
            && limited_attempt.capacity->initialized_max == 1u && limited_attempt.capacity->post_init_device_max == 1u
            && limited_attempt.capacity->applied_interpolations == 1u,
        "the initial capacity observer retains a requested 4x alongside the initialized and applied 2x");

  Mock fixed_capacity;
  fixed_capacity.max_supported_interpolations = 3;
  fixed_capacity.fixed_interpolation_capacity = true;
  InitializationObservation fixed_attempt;
  check(observe_initialization(&fixed_capacity, &fixed_attempt, 2) == backend::WindowResult::READY
            && fixed_attempt.capacity.has_value() && fixed_attempt.capacity->initialized_max == 2u
            && fixed_attempt.capacity->applied_interpolations == 2u
            && fixed_capacity.initialized_interpolations == std::vector{3u, 2u}
            && fixed_capacity.interpolation_requests == std::vector{2u}
            && fixed_capacity.fg_destroys == 2 && fixed_capacity.ll_destroys == 2,
        "the same runtime starts 3x at exact capacity after its wider context refuses the 3x setter");

  Mock mfg;
  mfg.max_supported_interpolations = 3;
  adapter::Owner mfg_owner;
  mfg_owner.options = {.resolve = &Mock::Resolve, .context = &mfg};
  const bool mfg_ready = mfg.Initialize(mfg_owner.window.get(), {.interpolations = 2}) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(mfg_ready, "a 3x request initializes on a device that supports three interpolations");
  if (!mfg_ready) return;
  const auto* direct_proxy = mfg_owner.window->SwapChain();
  const auto initial_selection = adapter::QueryDiagnostics(&mfg_owner).settings;
  check(direct_proxy == mfg.proxy.As<IDXGISwapChain4>() && mfg.initialization_factory == mfg.proxy.As<IDXGIFactory2>()
            && initial_selection.device_max_interpolations == 3 && initial_selection.initialized_max_interpolations == 3
            && initial_selection.requested.interpolations == 2 && initial_selection.applied_interpolations == 2
            && initial_selection.interpolation_state == sdk::SettingState::APPLIED
            && mfg.interpolation_requests == std::vector{2u},
        "the direct XeFG proxy is initialized for three interpolations and receives two for 3x");

  check(accept_base(&mfg, &mfg_owner, 1) && receipt.reset_to_scratch && !receipt.generation_scheduled
            && accept_base(&mfg, &mfg_owner, 2) && receipt.generation_scheduled,
        "3x primes with one base and allows generation on the following pair");
  const auto three_x = adapter::QueryDiagnostics(&mfg_owner);
  backend::WindowStatusDx12 mfg_status;
  adapter::Query(&mfg_owner, &mfg_status);
  check(three_x.submission.present_status_valid && three_x.submission.sdk_present.framesPresented == 3
            && three_x.settings.last_sdk_count_valid && three_x.settings.last_sdk_interpolations == 2
            && three_x.settings.last_sdk_present_id == 2 && three_x.sdk_frames_queued == 4
            && mfg.bound_ids == std::vector{1u, 2u} && mfg.present_calls == 2 && mfg.status_calls == 2
            && mfg_status.accepted_app_presents == 2 && mfg_status.generated_dispatches == 2,
        "3x submits one proxy Present per base and attributes two SDK interpolations to the second ID");

  check(prepare_base(&mfg, &mfg_owner, 3), "a 3x base is prepared before requesting 4x");
  const auto waiting = adapter::ApplySettings(&mfg_owner, {.interpolations = 3});
  check(waiting.interpolation_state == sdk::SettingState::WAITING && waiting.requested.interpolations == 3
            && waiting.applied_interpolations == 2 && mfg.interpolation_requests == std::vector{2u}
            && adapter::Present(&mfg_owner, 0, 0, &receipt) == S_OK && receipt.generation_scheduled
            && adapter::QueryDiagnostics(&mfg_owner).settings.last_sdk_interpolations == 2,
        "the pending 3x base completes at its applied count before the waiting 4x request reaches the SDK");
  const auto four_x_selected = adapter::ApplySettings(&mfg_owner, {.interpolations = 3});
  check(four_x_selected.interpolation_state == sdk::SettingState::APPLIED && four_x_selected.applied_interpolations == 3
            && !four_x_selected.last_sdk_count_valid && mfg.interpolation_requests == std::vector{2u, 3u}
            && mfg_owner.window->SwapChain() == direct_proxy,
        "the inter-frame switch applies three interpolations on the same proxy and clears the prior SDK count");
  check(accept_base(&mfg, &mfg_owner, 4) && receipt.reset_to_scratch && !receipt.generation_scheduled
            && accept_base(&mfg, &mfg_owner, 5) && receipt.generation_scheduled,
        "4x warms history after the switch and resumes generation on the following pair");
  const auto four_x = adapter::QueryDiagnostics(&mfg_owner);
  adapter::Query(&mfg_owner, &mfg_status);
  check(four_x.submission.present_status_valid && four_x.submission.sdk_present.framesPresented == 4
            && four_x.settings.last_sdk_count_valid && four_x.settings.last_sdk_interpolations == 3
            && four_x.settings.last_sdk_present_id == 5 && four_x.sdk_frames_queued == 12
            && mfg.present_calls == 5 && mfg.status_calls == 5
            && mfg_status.accepted_app_presents == 5 && mfg_status.generated_dispatches == 7
            && !mfg_status.display_statistics_valid,
        "4x accounts for three SDK interpolations on one proxy Present while DXGI display statistics are unavailable");

  mfg.reported_frames = 3;
  mfg.display_statistics = DXGI_FRAME_STATISTICS{.PresentCount = 19};
  const bool partial = accept_base(&mfg, &mfg_owner, 6);
  const auto partial_report = adapter::QueryDiagnostics(&mfg_owner);
  adapter::Query(&mfg_owner, &mfg_status);
  check(partial && partial_report.settings.requested.interpolations == 3
            && partial_report.settings.applied_interpolations == 3 && partial_report.settings.last_sdk_count_valid
            && partial_report.settings.last_sdk_interpolations == 2 && partial_report.sdk_frames_queued == 15
            && mfg_status.generated_dispatches == 9 && mfg_status.display_statistics_valid
            && mfg_status.display_statistics.PresentCount == 19,
        "a partial SDK report stays separate from both the requested 4x count and the independent DXGI statistic");

  mfg.reported_frames.reset();
  const auto three_x_selected = adapter::ApplySettings(&mfg_owner, {.interpolations = 2});
  check(three_x_selected.interpolation_state == sdk::SettingState::APPLIED && three_x_selected.applied_interpolations == 2
            && mfg.interpolation_requests == std::vector{2u, 3u, 2u} && mfg_owner.window->SwapChain() == direct_proxy
            && accept_base(&mfg, &mfg_owner, 7) && receipt.reset_to_scratch && !receipt.generation_scheduled
            && accept_base(&mfg, &mfg_owner, 8) && receipt.generation_scheduled
            && adapter::QueryDiagnostics(&mfg_owner).settings.last_sdk_interpolations == 2,
        "switching back to 3x restores two reported interpolations after warming the same proxy");

  Mock limited;
  adapter::Owner limited_owner;
  limited_owner.options = {.resolve = &Mock::Resolve, .context = &limited};
  const bool limited_ready = limited.Initialize(limited_owner.window.get(), {.interpolations = 3}) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(limited_ready, "a saved 4x request can initialize on a device limited to 2x");
  if (!limited_ready) return;
  const auto fallback = adapter::QueryDiagnostics(&limited_owner).settings;
  check(fallback.device_max_interpolations == 1 && fallback.initialized_max_interpolations == 1
            && fallback.requested.interpolations == 3 && fallback.applied_interpolations == 1
            && fallback.interpolation_state == sdk::SettingState::UNSUPPORTED,
        "the limited device preserves the unsupported 4x request and applies 2x");
  const auto unsupported = adapter::ApplySettings(&limited_owner, {.interpolations = 2});
  check(unsupported.interpolation_state == sdk::SettingState::UNSUPPORTED && unsupported.requested.interpolations == 2
            && unsupported.applied_interpolations == 1 && limited.interpolation_requests.empty()
            && accept_base(&limited, &limited_owner, 1) && receipt.reset_to_scratch && !receipt.generation_scheduled
            && accept_base(&limited, &limited_owner, 2) && receipt.generation_scheduled
            && adapter::QueryDiagnostics(&limited_owner).settings.last_sdk_interpolations == 1,
        "a live unsupported 3x request leaves the limited proxy reporting one interpolation on a steady 2x pair");

  Mock smaller_context;
  smaller_context.max_supported_interpolations = 3;
  adapter::Owner active_owner;
  active_owner.options = {.resolve = &Mock::Resolve, .context = &smaller_context};
  const bool active_ready = smaller_context.Initialize(active_owner.window.get(), {}, 1) == XEFG_SWAPCHAIN_RESULT_SUCCESS;
  check(active_ready, "a live context can have less capacity than its device");
  if (!active_ready) return;
  check(accept_base(&smaller_context, &active_owner, 1) && accept_base(&smaller_context, &active_owner, 2)
            && receipt.generation_scheduled && prepare_base(&smaller_context, &active_owner, 3),
        "2x is generating before the request and already has a prepared base");
  const auto needs_new = adapter::ApplySettings(&active_owner, {.interpolations = 2});
  check(needs_new.interpolation_state == sdk::SettingState::RECREATE_REQUIRED
            && needs_new.applied_interpolations == 1 && smaller_context.interpolation_requests.empty()
            && adapter::Present(&active_owner, 0, 0, &receipt) == S_OK && receipt.generation_scheduled,
        "the source prepared before the capacity request can finish at its original count");

  const auto previous_tags = smaller_context.tags.size();
  const auto submit_warming = [&](uint64_t sequence) {
    const auto source = smaller_context.Frame(sequence);
    const auto prepared = adapter::Prepare(&active_owner, &source, &receipt);
    const auto presented = adapter::Present(&active_owner, 0, 0, &receipt);
    return prepared == backend::WindowResult::WARMING && presented == S_OK && !receipt.generation_scheduled;
  };
  const bool three_x_base = submit_warming(4);
  const auto needs_larger = adapter::ApplySettings(&active_owner, {.interpolations = 3});
  const bool four_x_base = submit_warming(5);
  check(three_x_base && four_x_base && needs_larger.interpolation_state == sdk::SettingState::RECREATE_REQUIRED
            && smaller_context.tags.size() == previous_tags && !smaller_context.enabled
            && smaller_context.present_calls == 5 && smaller_context.fg_destroys == 0,
        "sources after a 3x or 4x rebuild request submit one base each without tagging old FG");
  const auto use_current = adapter::ApplySettings(&active_owner, {});
  check(use_current.interpolation_state == sdk::SettingState::APPLIED
            && accept_base(&smaller_context, &active_owner, 6) && receipt.reset_to_scratch && !receipt.generation_scheduled
            && accept_base(&smaller_context, &active_owner, 7) && receipt.generation_scheduled
            && smaller_context.present_calls == 7,
        "returning within the current context capacity warms from a fresh base before generating");
}
}  // namespace standalone_xefg_owner_cases
