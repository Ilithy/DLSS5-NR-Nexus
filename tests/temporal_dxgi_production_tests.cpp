/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
// Loads the unmodified ordinary candidate as a real ReShade add-on. Test
// hooks observe its public native consumers; no Nexus core is compiled here.
#include <d3d12sdklayers.h>
#include <DirectXPackedVector.h>
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <include/reshade.hpp>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include "../temporal_backend_api.hpp"
#include "../temporal_dxgi.hpp"
#include "d3d12_test_gpu.hpp"

namespace dxgi = renodx::addons::dlss5::temporal_dxgi;
namespace backend = renodx::addons::dlss5::temporal_backend;
namespace guard = renodx::addons::dlss5::detour_guard;
using Microsoft::WRL::ComPtr;
constexpr uint32_t WIDTH = 960, HEIGHT = 540;
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain4*, UINT, UINT);
struct Capture {
  ComPtr<ID3D12Resource> pixels;
  backend::WindowObservationDx12 identity;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  uint32_t left = 0, top = 0, width = 0, height = 0;
  uint64_t marker_offset = 0;
};
struct Prepared {
  uint64_t source = 0, color = 0;
  bool nr_edited = false, read = false, scheduled = false;
  uintptr_t final_color = 0, motion = 0, depth = 0;
};
struct Evidence {
  std::shared_mutex mutex;
  std::vector<Capture> captures;
  std::map<uint64_t, Prepared> prepared;
  std::map<uintptr_t, uint32_t> latest_write;
  std::set<uint32_t> consumed;
  std::map<uint32_t, uint32_t> displayed_ids;
  ComPtr<IDXGISwapChain4> driver;
  backend::WindowObserverDx12 observer = nullptr;
  void* observer_context = nullptr;
  void* window_owner = nullptr;
  backend::WindowStatusDx12 final_status;
  std::atomic_uint64_t application{0}, edited_reads{0}, generated_pixels{0};
};
Evidence evidence;
bool stop_on_nr_failure = false;
backend::CreateWindowDx12Fn create_window_original = nullptr;
backend::PrepareWindowDx12Fn prepare_window_original = nullptr;
backend::DestroyWindowDx12Fn destroy_window_original = nullptr;
backend::QueryWindowDx12Fn query_window = nullptr;
dxgi::FactoryCreateHwnd driver_create_original = nullptr;
PresentFn driver_present_original = nullptr;
guard::Record create_window_record, prepare_window_record, destroy_window_record, driver_create_record, driver_present_record;

void CapturePresented(const backend::WindowObservationDx12* frame, void*) noexcept {
  try {
    if (frame == nullptr || frame->commands == nullptr || frame->color == nullptr) return;
    const auto description = frame->color->GetDesc();
    if (description.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) return;
    Capture capture{.identity = {.color_state = frame->color_state, .backend_sequence = frame->backend_sequence, .source_epoch = frame->source_epoch, .source_sequence = frame->source_sequence, .color_version = frame->color_version, .generated = frame->generated}};
    capture.identity.commands = nullptr;
    capture.identity.color = nullptr;
    capture.width = std::min(128u, static_cast<uint32_t>(description.Width));
    capture.height = std::min(32u, description.Height);
    const auto x = 64u + 8u * static_cast<uint32_t>(frame->source_sequence % 88u);
    capture.left = std::min(x - 16u, static_cast<uint32_t>(description.Width) - capture.width);
    capture.top = std::min(HEIGHT / 2 - 16u, description.Height - capture.height);
    ComPtr<ID3D12Device> device;
    if (FAILED(frame->color->GetDevice(IID_PPV_ARGS(&device)))) return;
    D3D12_RESOURCE_DESC region = description;
    region.Width = capture.width;
    region.Height = capture.height;
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&region, 0, 1, 0, &capture.footprint, nullptr, nullptr, &bytes);
    capture.marker_offset = (bytes + 511ull) & ~511ull;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC buffer{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = capture.marker_offset + 512, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&capture.pixels)))) return;
    if (frame->color_state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
      const D3D12_RESOURCE_BARRIER before{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                          .Transition = {.pResource = frame->color, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = frame->color_state, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
      frame->commands->ResourceBarrier(1, &before);
    }
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = frame->color, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = capture.pixels.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = capture.footprint};
    const D3D12_BOX box{capture.left, capture.top, 0, capture.left + capture.width, capture.top + capture.height, 1};
    frame->commands->CopyTextureRegion(&destination, 0, 0, 0, &source, &box);
    const D3D12_TEXTURE_COPY_LOCATION marker_destination{.pResource = capture.pixels.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = {.Offset = capture.marker_offset, .Footprint = {.Format = description.Format, .Width = 2, .Height = 2, .Depth = 1, .RowPitch = 256}}};
    const D3D12_BOX marker_box{static_cast<UINT>(description.Width) - 6, description.Height - 6, 0,
                               static_cast<UINT>(description.Width) - 4, description.Height - 4, 1};
    frame->commands->CopyTextureRegion(&marker_destination, 0, 0, 0, &source, &marker_box);
    if (frame->color_state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
      const D3D12_RESOURCE_BARRIER after{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                         .Transition = {.pResource = frame->color, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE, .StateAfter = frame->color_state}};
      frame->commands->ResourceBarrier(1, &after);
    }
    {
      std::unique_lock lock(evidence.mutex);
      const auto index = static_cast<uint32_t>(evidence.captures.size());
      evidence.latest_write[reinterpret_cast<uintptr_t>(frame->color)] = index;
      evidence.captures.push_back(std::move(capture));
    }
    if (frame->generated) ++evidence.generated_pixels;
    if (evidence.observer != nullptr) evidence.observer(frame, evidence.observer_context);
  } catch (...) {
  }
}

backend::WindowResult ObserveCreateWindow(const backend::CreateWindowDx12* input, void** owner, IDXGISwapChain4** output) noexcept {
  auto observed = *input;
  evidence.observer = input->observer;
  evidence.observer_context = input->observer_context;
  observed.observer = &CapturePresented;
  observed.observer_context = nullptr;
  const auto result = create_window_original(&observed, owner, output);
  if (result == backend::WindowResult::READY) evidence.window_owner = *owner;
  return result;
}
backend::WindowResult ObservePrepareWindow(void* owner, const backend::WindowFrameDx12* frame, backend::WindowReceiptDx12* receipt) noexcept {
  const auto result = prepare_window_original(owner, frame, receipt);
  if (frame != nullptr && receipt != nullptr) {
    std::unique_lock lock(evidence.mutex);
    evidence.prepared[receipt->backend_sequence] = {.source = frame->source_sequence, .color = frame->color_version, .nr_edited = frame->nr_edited, .read = receipt->first_color_read_submitted, .scheduled = receipt->generation_scheduled, .final_color = reinterpret_cast<uintptr_t>(frame->final_color), .motion = reinterpret_cast<uintptr_t>(frame->motion), .depth = reinterpret_cast<uintptr_t>(frame->depth)};
    if (frame->nr_edited && receipt->first_color_read_submitted) ++evidence.edited_reads;
  }
  return result;
}
void ObserveDestroyWindow(void* owner) noexcept {
  if (query_window != nullptr) query_window(owner, &evidence.final_status);
  destroy_window_original(owner);
  evidence.window_owner = nullptr;
}

HRESULT STDMETHODCALLTYPE ObserveDriverPresent(IDXGISwapChain4* chain, UINT sync, UINT flags) {
  uint32_t capture = UINT32_MAX;
  if (evidence.driver.Get() == chain && (flags & DXGI_PRESENT_TEST) == 0) {
    ComPtr<ID3D12Resource> image;
    if (SUCCEEDED(chain->GetBuffer(chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&image)))) {
      std::unique_lock lock(evidence.mutex);
      const auto found = evidence.latest_write.find(reinterpret_cast<uintptr_t>(image.Get()));
      if (found != evidence.latest_write.end() && evidence.consumed.insert(found->second).second) capture = found->second;
    }
  }
  const auto result = driver_present_original(chain, sync, flags);
  if (result == S_OK && capture != UINT32_MAX) {
    uint32_t count = 0;
    chain->GetLastPresentCount(&count);
    std::unique_lock lock(evidence.mutex);
    evidence.displayed_ids[count] = capture;
  }
  return result;
}
HRESULT STDMETHODCALLTYPE ObserveDriverCreate(IDXGIFactory2* factory, IUnknown* device, HWND window,
                                              const DXGI_SWAP_CHAIN_DESC1* description, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                              IDXGIOutput* restrict_output, IDXGISwapChain1** output) {
  const auto result = driver_create_original(factory, device, window, description, fullscreen, restrict_output, output);
  if (SUCCEEDED(result) && evidence.driver == nullptr) {
    ComPtr<IDXGISwapChain4> driver;
    if (SUCCEEDED((*output)->QueryInterface(IID_PPV_ARGS(&driver)))) {
      evidence.driver = driver;
      driver_present_original = reinterpret_cast<PresentFn>((*reinterpret_cast<void***>(driver.Get()))[8]);
      const std::array hooks{guard::Hook{"production physical DXGI Present observation", reinterpret_cast<void**>(&driver_present_original), reinterpret_cast<void*>(&ObserveDriverPresent), &driver_present_record}};
      size_t failed = 0;
      guard::AttachAll(hooks, &failed);
    }
  }
  return result;
}
struct DisplayEvents {
  std::atomic_bool stopping{false};
  std::thread worker;
  std::vector<DXGI_FRAME_STATISTICS> displayed;
  explicit DisplayEvents(IDXGISwapChain4* driver) {
    worker = std::thread([this, chain = ComPtr<IDXGISwapChain4>(driver)] {
      uint32_t last = 0;
      while (!stopping.load()) {
        DXGI_FRAME_STATISTICS statistics{};
        if (SUCCEEDED(chain->GetFrameStatistics(&statistics)) && statistics.PresentCount != last) {
          displayed.push_back(statistics);
          last = statistics.PresentCount;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    });
  }
  void Stop() {
    stopping.store(true);
    if (worker.joinable()) worker.join();
  }
  ~DisplayEvents() { Stop(); }
};

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc != 2) throw std::runtime_error("select fg-only or joint using the staged initial ReShade.ini");
    std::cout.setf(std::ios::unitbuf);
    std::wcout.setf(std::ios::unitbuf);
    const bool joint = std::wstring_view(argv[1]) == L"joint";
    std::array<wchar_t, 2> probe_setting{};
    stop_on_nr_failure = GetEnvironmentVariableW(L"NR_NEXUS_TEST_NR_FAILURE_PROBE", probe_setting.data(), static_cast<DWORD>(probe_setting.size())) == 1 && probe_setting[0] == L'1';
    std::array<wchar_t, 2> nr_only_setting{};
    const bool nr_only = GetEnvironmentVariableW(L"NR_NEXUS_TEST_NR_ONLY", nr_only_setting.data(), static_cast<DWORD>(nr_only_setting.size())) == 1 && nr_only_setting[0] == L'1';
    std::array<wchar_t, 2> fx_setting{};
    const bool final_fx = GetEnvironmentVariableW(L"NR_NEXUS_TEST_FINAL_FX", fx_setting.data(), static_cast<DWORD>(fx_setting.size())) == 1 && fx_setting[0] == L'1';
    const auto directory = std::filesystem::current_path();
    std::wcout << L"START actual production candidate mode=" << argv[1] << L" cwd=" << directory.c_str() << std::endl;
    SetEnvironmentVariableW(L"RESHADE_DISABLE_LOADING_CHECK", L"1");
    SetEnvironmentVariableW(L"RESHADE_DISABLE_INPUT_HOOK", L"1");
    SetEnvironmentVariableW(L"RESHADE_DISABLE_NETWORK_HOOK", L"1");
    LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto companion = LoadLibraryExW((directory / L"NR-Nexus" / L"nexus-temporal.dll").c_str(), nullptr,
                                          LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    d3d12_test::Check(companion != nullptr, "prepared real companion");
    create_window_original = reinterpret_cast<backend::CreateWindowDx12Fn>(GetProcAddress(companion, "NexusTemporalCreateWindowDx12"));
    prepare_window_original = reinterpret_cast<backend::PrepareWindowDx12Fn>(GetProcAddress(companion, "NexusTemporalPrepareWindowDx12"));
    destroy_window_original = reinterpret_cast<backend::DestroyWindowDx12Fn>(GetProcAddress(companion, "NexusTemporalDestroyWindowDx12"));
    query_window = reinterpret_cast<backend::QueryWindowDx12Fn>(GetProcAddress(companion, "NexusTemporalQueryWindowDx12"));
    const auto owns = reinterpret_cast<dxgi::OwnsFrontendDx12Fn>(GetProcAddress(companion, "NexusTemporalOwnsFrontendDx12"));
    d3d12_test::Check(create_window_original && prepare_window_original && destroy_window_original && query_window && owns,
                      "actual public consumer exports");
    ComPtr<IDXGIFactory2> native_factory;
    d3d12_test::Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&native_factory))), "native factory before host");
    driver_create_original = reinterpret_cast<dxgi::FactoryCreateHwnd>((*reinterpret_cast<void***>(native_factory.Get()))[15]);
    const std::array hooks{
        guard::Hook{"production Window create observation", reinterpret_cast<void**>(&create_window_original), reinterpret_cast<void*>(&ObserveCreateWindow), &create_window_record},
        guard::Hook{"production Window first read observation", reinterpret_cast<void**>(&prepare_window_original), reinterpret_cast<void*>(&ObservePrepareWindow), &prepare_window_record},
        guard::Hook{"production Window release observation", reinterpret_cast<void**>(&destroy_window_original), reinterpret_cast<void*>(&ObserveDestroyWindow), &destroy_window_record},
        guard::Hook{"production physical DXGI create observation", reinterpret_cast<void**>(&driver_create_original), reinterpret_cast<void*>(&ObserveDriverCreate), &driver_create_record}};
    size_t failures = 0;
    d3d12_test::Check(guard::AttachAll(hooks, &failures) == hooks.size(), "install test-only consumer observation");
    const auto remove_hooks = [&](int*) {
      guard::Detach({"production physical DXGI Present observation", reinterpret_cast<void**>(&driver_present_original), reinterpret_cast<void*>(&ObserveDriverPresent), &driver_present_record});
      for (const auto& hook : hooks) guard::Detach(hook);
    };
    int hook_token = 0;
    const std::unique_ptr<int, decltype(remove_hooks)> hooks_owner(&hook_token, remove_hooks);

    const auto host = LoadLibraryExW((directory / L"ReShade64.dll").c_str(), nullptr,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    d3d12_test::Check(host != nullptr, "load real full Add-on ReShade");
    const auto host_factory = reinterpret_cast<decltype(&CreateDXGIFactory1)>(GetProcAddress(host, "CreateDXGIFactory1"));
    const auto host_device = reinterpret_cast<decltype(&D3D12CreateDevice)>(GetProcAddress(host, "D3D12CreateDevice"));
    d3d12_test::Check(host_factory && host_device, "public host device and factory exports");
    ComPtr<IDXGIFactory2> application_factory;
    d3d12_test::Check(SUCCEEDED(host_factory(IID_PPV_ARGS(&application_factory))), "cache real host factory before add-on create_device");
    const auto cached_create = reinterpret_cast<dxgi::FactoryCreateHwnd>((*reinterpret_cast<void***>(application_factory.Get()))[15]);
    std::array<wchar_t, 2> debug_setting{};
    const bool debug_layer_enabled = GetEnvironmentVariableW(L"NR_NEXUS_TEST_D3D12_DEBUG", debug_setting.data(), static_cast<DWORD>(debug_setting.size())) != 1 || debug_setting[0] != L'0';
    ComPtr<ID3D12Debug> debug;
    if (debug_layer_enabled) {
      d3d12_test::Check(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))), "requested D3D12 debug layer");
      debug->EnableDebugLayer();
    }
    std::cout << "D3D12 debug_layer_enabled=" << debug_layer_enabled << std::endl;
    d3d12_test::Gpu gpu(true, WIDTH, HEIGHT, host_device);
    d3d12_test::Check(GetModuleHandleW(L"renodx-dlss5.addon64") != nullptr, "ordinary candidate auto-loaded at real create_device");
    ComPtr<ID3D12Device> native_device;
    constexpr GUID unwrapped{0x7f2c9a11, 0x3b4e, 0x4d6a, {0x81, 0x2f, 0x5e, 0x9c, 0xd3, 0x7a, 0x1b, 0x42}};
    d3d12_test::Check(SUCCEEDED(gpu.device->QueryInterface(unwrapped, reinterpret_cast<void**>(native_device.GetAddressOf())))
                          && native_device.Get() != gpu.device.Get(),
                      "real ReShade device proxy");
    ComPtr<ID3D12InfoQueue> info_queue;
    native_device.As(&info_queue);
    RECT rectangle{0, 0, WIDTH, HEIGHT};
    AdjustWindowRect(&rectangle, WS_OVERLAPPEDWINDOW, FALSE);
    const auto window = CreateWindowExW(0, L"STATIC", L"Nexus actual production temporal chain", WS_OVERLAPPEDWINDOW,
                                        CW_USEDEFAULT, CW_USEDEFAULT, rectangle.right - rectangle.left, rectangle.bottom - rectangle.top,
                                        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    d3d12_test::Check(window != nullptr, "native application window");
    ShowWindow(window, SW_SHOWNOACTIVATE);
    const DXGI_SWAP_CHAIN_DESC1 description{.Width = WIDTH, .Height = HEIGHT, .Format = DXGI_FORMAT_R16G16B16A16_FLOAT, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT, .BufferCount = 3, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    ComPtr<IDXGISwapChain1> created;
    const auto create_result = cached_create(application_factory.Get(), gpu.queue.Get(), window, &description, nullptr, nullptr, &created);
    d3d12_test::Check(SUCCEEDED(create_result), "previously cached host factory creates production chain");
    ComPtr<IDXGISwapChain4> application;
    created.As(&application);
    created.Reset();
    ComPtr<IDXGISwapChain4> frontend;
    if (!nr_only) {
      d3d12_test::Check(SUCCEEDED(application->QueryInterface(unwrapped, reinterpret_cast<void**>(frontend.GetAddressOf())))
                            && owns(frontend.Get()),
                        "actual host owns actual Nexus frontend");
    }
    frontend.Reset();
    d3d12_test::Check(SUCCEEDED(application->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)), "actual scRGB chain");
    d3d12_test::Check(evidence.driver != nullptr && (nr_only || evidence.window_owner != nullptr), "real physical driver and requested independent FG owner");
    std::vector<d3d12_test::TextureTransfer> transfers(description.BufferCount);
    for (uint32_t index = 0; index < description.BufferCount; ++index) {
      ComPtr<ID3D12Resource> buffer;
      d3d12_test::Check(SUCCEEDED(application->GetBuffer(index, IID_PPV_ARGS(&buffer))), "initial application transfer allocation");
      transfers[index] = gpu.CreateTextureTransfer(buffer.Get());
    }
    DisplayEvents display(evidence.driver.Get());
    // Native capture resources must retire while their actual ReShade
    // device wrapper still exists, including on a failed pixel assertion.
    const auto release_outputs = [&](int*) {
      display.Stop();
      application.Reset();
      evidence.captures.clear();
      evidence.driver.Reset();
      DestroyWindow(window);
    };
    int output_token = 0;
    const std::unique_ptr<int, decltype(release_outputs)> output_owner(&output_token, release_outputs);

    std::vector<uint16_t> pixels(static_cast<size_t>(WIDTH) * HEIGHT * 4);
    const uint16_t alpha = DirectX::PackedVector::XMConvertFloatToHalf(1.f);
    const std::array<float, 4> bright{2.f, 0.12f, 0.04f, 1.f};
    auto target = std::chrono::steady_clock::now();
    uint64_t sources = 0;
    for (uint32_t sequence = 1; sequence <= (nr_only ? 16u : 240u); ++sequence) {
      evidence.application.store(sequence);
      const auto position = 64u + 8u * (sequence % 88u);
      for (uint32_t y = 0; y < HEIGHT; ++y)
        for (uint32_t x = 0; x < WIDTH; ++x) {
          const auto offset = (static_cast<size_t>(y) * WIDTH + x) * 4;
          const bool foreground = x >= position && x < position + 64u && y >= HEIGHT / 2 - 64u && y < HEIGHT / 2 + 64u;
          const float level = (((x / 12u) + (y / 12u)) % 2u != 0 ? 0.32f : 0.12f);
          for (uint32_t channel = 0; channel < 3; ++channel) {
            float value = (foreground ? bright[channel] : level);
            if (foreground && channel == 0 && (((x - position) / 8u + y / 8u) % 2u != 0)) value *= 0.7f;
            pixels[offset + channel] = DirectX::PackedVector::XMConvertFloatToHalf(value);
          }
          pixels[offset + 3] = alpha;
        }
      ComPtr<ID3D12Resource> buffer;
      const auto buffer_index = application->GetCurrentBackBufferIndex();
      d3d12_test::Check(SUCCEEDED(application->GetBuffer(buffer_index, IID_PPV_ARGS(&buffer))), "actual host application resource");
      auto& transfer = transfers[buffer_index];
      gpu.Transition(buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.UploadTexture(buffer.Get(), transfer, reinterpret_cast<const uint8_t*>(pixels.data()), pixels.size() * sizeof(uint16_t), WIDTH * 8);
      gpu.Transition(buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
      gpu.Submit();
      const auto present_result = application->Present(1, 0);
      d3d12_test::Check(SUCCEEDED(present_result), "actual production application Present");
      if (stop_on_nr_failure) {
        std::ifstream runtime_log(directory / L"ReShade.log");
        std::string line;
        while (std::getline(runtime_log, line)) {
          if (line.find("feature 18 evaluate failed") != std::string::npos) {
            std::cout << "actual add-on reported NR failure source=" << sequence << ": " << line << std::endl;
            TerminateProcess(GetCurrentProcess(), 1);
          }
        }
      }

      ++sources;
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      if (sequence >= 120 && evidence.generated_pixels.load() >= 24 && (!joint || evidence.edited_reads.load() >= 24)) break;
      target += std::chrono::nanoseconds(16666667);
      std::this_thread::sleep_until(target);
    }
    gpu.Submit();
    application.Reset();
    display.Stop();
    // Observe the add-on's own successful-evaluation ledger. Patching the
    // vendor evaluator changes the SDK caller and invalidates this path.
    uint64_t nr_successes = 0;
    {
      std::ifstream runtime_log(directory / L"ReShade.log");
      std::string line;
      while (std::getline(runtime_log, line)) {
        if (line.find("NR-VERDICT") == std::string::npos) continue;
        const auto field = line.find(" evals=");
        if (field == std::string::npos) continue;
        uint64_t value = 0;
        if (std::from_chars(line.data() + field + 7, line.data() + line.size(), value).ec == std::errc{}) {
          nr_successes = std::max(nr_successes, value);
        }
      }
    }
    const bool nr_runtime_loaded = GetModuleHandleW(L"nvngx_dlssnr.dll") != nullptr;
    std::cout << "nr_runtime_loaded=" << nr_runtime_loaded << std::endl;
    std::cout << "production source=" << sources << " nr_success_ledger=" << nr_successes
              << " nr_edited_first_reads=" << evidence.edited_reads.load()
              << " generated_capture=" << evidence.generated_pixels.load() << " real_fi_dispatch=" << evidence.final_status.generated_dispatches
              << " driver_present_ids=" << evidence.displayed_ids.size() << " independent_display_events=" << display.displayed.size() << std::endl;
    uint32_t displayed_generated = 0, displayed_base = 0, lineage_mismatch = 0;
    uint32_t fx_base_marked = 0, fx_generated_marked = 0;
    std::map<uint64_t, float> base_centroids, generated_centroids;
    for (const auto& event : display.displayed) {
      const auto found = evidence.displayed_ids.find(event.PresentCount);
      if (found == evidence.displayed_ids.end() || found->second >= evidence.captures.size()) continue;
      const auto& capture = evidence.captures[found->second];
      const auto prepared = evidence.prepared.find(capture.identity.backend_sequence);
      if (prepared == evidence.prepared.end() || !prepared->second.read || prepared->second.source != capture.identity.source_sequence
          || prepared->second.color != capture.identity.color_version) ++lineage_mismatch;
      if (capture.identity.generated)
        ++displayed_generated;
      else
        ++displayed_base;
      uint8_t* bytes = nullptr;
      const D3D12_RANGE range{0, capture.marker_offset + 512};
      d3d12_test::Check(SUCCEEDED(capture.pixels->Map(0, &range, reinterpret_cast<void**>(&bytes))), "completed actual display pixels");
      double weight = 0., weighted_x = 0.;
      for (uint32_t y = 0; y < capture.height; ++y) {
        const auto* row = reinterpret_cast<const uint16_t*>(bytes + capture.footprint.Offset + static_cast<size_t>(y) * capture.footprint.Footprint.RowPitch);
        for (uint32_t x = 0; x < capture.width; ++x) {
          const float red = DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4]);
          const float green = DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4 + 1]);
          const float blue = DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4 + 2]);
          const float selected = std::max(0.f, red - std::max(green, blue) - 0.2f);
          weight += selected;
          weighted_x += selected * x;
        }
      }
      const auto* marker = reinterpret_cast<const uint16_t*>(bytes + capture.marker_offset);
      const bool final_fx_pixel = std::abs(DirectX::PackedVector::XMConvertHalfToFloat(marker[0]) - 0.125f) < 0.005f
                                  && std::abs(DirectX::PackedVector::XMConvertHalfToFloat(marker[1]) - 0.75f) < 0.005f
                                  && std::abs(DirectX::PackedVector::XMConvertHalfToFloat(marker[2]) - 0.25f) < 0.005f;
      if (final_fx_pixel) {
        if (capture.identity.generated)
          ++fx_generated_marked;
        else
          ++fx_base_marked;
      }
      const D3D12_RANGE no_write{0, 0};
      capture.pixels->Unmap(0, &no_write);
      if (weight > 1.) {
        auto& centroids = (capture.identity.generated ? generated_centroids : base_centroids);
        centroids[capture.identity.source_sequence] = static_cast<float>(weighted_x / weight);
      }
    }
    std::vector<float> offsets;
    for (const auto& [source, generated] : generated_centroids) {
      if (source % 88u < 4u) continue;
      const auto base = base_centroids.find(source);
      if (base != base_centroids.end()) offsets.push_back(generated - base->second);
    }
    std::sort(offsets.begin(), offsets.end());
    const float median_offset = (offsets.empty() ? 0.f : offsets[offsets.size() / 2]);
    std::cout << "displayed_base=" << displayed_base << " displayed_generated=" << displayed_generated
              << " first_read_lineage_mismatch=" << lineage_mismatch << " matched_centroid_pairs=" << offsets.size()
              << " midpoint_minus_base_px=" << median_offset << std::endl;
    std::cout << "final_fx_requested=" << final_fx << " final_fx_displayed_base=" << fx_base_marked
              << " final_fx_displayed_generated=" << fx_generated_marked << std::endl;
    if (nr_only) {
      d3d12_test::Check(nr_successes >= 12, "real NR-only accepted repeated evaluations");
    } else {
      if (final_fx) d3d12_test::Check(fx_base_marked >= 5 && fx_generated_marked >= 5, "final ReShade FX marker survives actual base and generated display");
      d3d12_test::Check(displayed_generated >= 5 && displayed_base >= 5, "real display events contain generated and base pixels");
      d3d12_test::Check(lineage_mismatch == 0, "actual first-read resource/version maps to displayed pixels");
      d3d12_test::Check(offsets.size() >= 5 && std::abs(median_offset + 4.f) < 2.f, "actual displayed middle image is spatially intermediate");
      if (joint)
        d3d12_test::Check(nr_successes >= 24 && evidence.edited_reads >= 24, "real NR successfully edited and delivered before independent FG read");
      else
        d3d12_test::Check(nr_successes == 0 && evidence.edited_reads == 0 && !nr_runtime_loaded, "FG-only works without NR runtime or invocation");
    }
    if (info_queue != nullptr) {
      for (uint64_t index = 0; index < info_queue->GetNumStoredMessagesAllowedByRetrievalFilter(); ++index) {
        SIZE_T bytes = 0;
        info_queue->GetMessage(index, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        info_queue->GetMessage(index, message, &bytes);
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
          std::cerr << message->pDescription << '\n';
          throw std::runtime_error("production D3D12 debug error");
        }
      }
    }
    std::cout << "PASS real ordinary candidate + stock ReShade create_device + cached host factory + float16 requested consumers/display; debug_layer_enabled=" << debug_layer_enabled << "; debug_errors=" << (debug_layer_enabled ? "0" : "not_collected") << "\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL production E2E " << error.what() << std::endl;
    return 1;
  }
}
