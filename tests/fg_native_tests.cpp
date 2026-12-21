#define DEBUG_LEVEL_0
#define NR_NEXUS_TEST_SUBMISSION_FAILURE
#define NR_NEXUS_TEST_NATIVE_SDK_CLOCK
#define NR_NEXUS_TEST_LOOK_CHAIN_CLOCK
#include <numeric>
#include <windows.h>
#include <d3d12sdklayers.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <dlssnr.hpp>
// The shared FG runner uses the parent ReShade include root.
#pragma include_alias(<reshade_api.hpp>, <include/reshade_api.hpp>)
#include "vulkan_test_api_stubs.hpp"

// Reuse the WARP/list/submission host, without running the adapter matrix.
#define main UnusedXeFgTestMain
#define FG_XEFG_TEST_CUSTOM_LOGGER
#include "fg_xefg_tests.cpp"
#undef FG_XEFG_TEST_CUSTOM_LOGGER
#undef main

// CIE 1931 P3/D65 with different mastering and content luminance.
static constexpr auto kVulkanHdr10 = renodx::addons::dlss5::internal::vk::VulkanMfg::EncodeHdr10({
    .sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
    .displayPrimaryRed = {0.680f, 0.320f}, .displayPrimaryGreen = {0.265f, 0.690f},
    .displayPrimaryBlue = {0.150f, 0.060f}, .whitePoint = {0.3127f, 0.3290f},
    .maxLuminance = 1000.f, .minLuminance = 0.001f,
    .maxContentLightLevel = 2000.f, .maxFrameAverageLightLevel = 500.f});
static_assert(kVulkanHdr10.MaxMasteringLuminance == 1000 && kVulkanHdr10.MinMasteringLuminance == 10);
static_assert(kVulkanHdr10.MaxContentLightLevel == 2000 && kVulkanHdr10.MaxFrameAverageLightLevel == 500);
static_assert(kVulkanHdr10.RedPrimary[0] == 34000 && kVulkanHdr10.RedPrimary[1] == 16000
              && kVulkanHdr10.GreenPrimary[0] == 13250 && kVulkanHdr10.GreenPrimary[1] == 34500
              && kVulkanHdr10.BluePrimary[0] == 7500 && kVulkanHdr10.BluePrimary[1] == 3000
              && kVulkanHdr10.WhitePoint[0] == 15635 && kVulkanHdr10.WhitePoint[1] == 16450);

static std::vector<std::pair<int, std::string>> captured_logs;
static bool suppress_control_mask_cost_logs = false;
static uint64_t suppressed_control_mask_cost_logs = 0;

extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int level, const char* message) {
  if (suppress_control_mask_cost_logs) {
    ++suppressed_control_mask_cost_logs;
    return;
  }
  if (std::strstr(message, "DLSS5 FG interval ") != nullptr) {
    interval_diagnostic = message;
  }
  captured_logs.emplace_back(level, message);
  std::cout << message << '\n';
}
extern "C" __declspec(dllexport) bool ReShadeGetBasePath(char*, size_t* size) {
  *size = 0;
  return false;
}

static std::atomic_bool expose_native_sdk_fixture{false};
static std::atomic_bool wrap_native_sdk_controls_fixture{false};
static std::atomic_uint32_t fixture_options_calls{0};
static std::atomic_uint32_t fixture_state_calls{0};

extern "C" __declspec(dllexport) void* slGetPluginFunction(const char* name) {
  // Only the native gateway test simulates being the loaded SDK. Without
  // different observable calls, /OPT:ICF also merges unrelated fixture stubs.
  if (!expose_native_sdk_fixture.load()) return nullptr;
  const std::string_view entry(name);
  if (wrap_native_sdk_controls_fixture.load()) {
    // Return outside-module entries like a control wrapper. Discovery must
    // not call or attach these stand-ins.
    const auto system = GetModuleHandleW(L"kernel32.dll");
    if (entry == "slDLSSGSetOptions") {
      return reinterpret_cast<void*>(GetProcAddress(system, "GetCurrentProcessId"));
    }
    if (entry == "slDLSSGGetState") {
      return reinterpret_cast<void*>(GetProcAddress(system, "GetCurrentThreadId"));
    }
  }
  if (entry == "slDLSSGSetOptions") {
    return reinterpret_cast<void*>(+[](const sl::ViewportHandle&, const sl::DLSSGOptions&) {
      fixture_options_calls.fetch_add(1);
      return sl::Result::eOk;
    });
  }
  if (entry == "slDLSSGGetState") {
    return reinterpret_cast<void*>(+[](const sl::ViewportHandle&, sl::DLSSGState&, const sl::DLSSGOptions*) {
      fixture_state_calls.fetch_add(1);
      return sl::Result::eOk;
    });
  }
  if (entry == "slHookPresent") {
    return reinterpret_cast<void*>(+[](IDXGISwapChain*, UINT, UINT, bool& skip) -> HRESULT {
      skip = true;
      return S_OK;
    });
  }
  if (entry == "slHookPresent1") {
    return reinterpret_cast<void*>(+[](IDXGISwapChain*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*, bool& skip) -> HRESULT {
      skip = false;
      return S_OK;
    });
  }
  return nullptr;
}

#include "fg_funnel_accounting_tests.hpp"

namespace {
namespace native = renodx::addons::dlss5::internal;
Gpu* model_gpu = nullptr;
uint32_t model_calls = 0;
std::vector<int> model_resets;
std::vector<const NVSDK_NGX_Handle*> model_evaluated_handles;
std::vector<const NVSDK_NGX_Handle*> model_released_handles;
uint32_t fail_call = 0;
uint32_t next_handle = 0;
ID3D12QueryHeap* model_execution_query = nullptr;
ID3D12Resource* model_execution_readback = nullptr;
std::map<const NVSDK_NGX_Handle*, uint32_t> model_create_flags;
std::function<void()> model_ui_observer;
std::function<void(const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter*)> model_parameter_observer;
struct NativeRuntimeEvaluation {
  const NVSDK_NGX_Handle* model = nullptr;
  ID3D12GraphicsCommandList* list = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* mask = nullptr;
};
native::DirectEvaluateFn native_runtime_evaluate = nullptr;
native::DirectEvaluateFn native_runtime_private_evaluate = nullptr;
std::vector<NativeRuntimeEvaluation> native_runtime_evaluations;
std::vector<NVSDK_NGX_Result> native_runtime_evaluation_results;

#if defined(NR_NEXUS_TEST_NATIVE_NGX)
// The contract is mature only after both real model creations were submitted.
// A delivery status alone can also describe the released partial-stack path.
uint32_t LiveWarmFixturePassMask(const NVSDK_NGX_Handle* handle) {
  const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
  const auto feature = native::features.find(handle);
  if (feature == native::features.end()) return 0;
  uint32_t mask = 0;
  for (size_t pass = 0; pass < native::kMaxNrPasses; ++pass) {
    const auto& slot = feature->second.slots[pass];
    if (slot.handle != nullptr && !slot.failed
        && (slot.creation_completed
            || (slot.creation_recording != nullptr
                && submission::FirstHealthyUse(*slot.creation_recording, slot.handle)))) {
      mask |= 1u << pass;
    }
  }
  return mask;
}
#endif

constexpr auto NATIVE_INPUT_STATE = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
using BarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
BarrierFn real_barrier = nullptr;
std::map<ID3D12Resource*, D3D12_RESOURCE_STATES> observed_states;
ID3D12Resource* game_inputs[2]{};
uint32_t state_errors = 0;
uint32_t observed_barriers = 0;
using CopyFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, const D3D12_TEXTURE_COPY_LOCATION*,
    UINT, UINT, UINT, const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*);
CopyFn real_copy = nullptr;
uint32_t hudless_snapshot_copies = 0;
uint32_t staged_input_copies = 0;
uint32_t recorded_copies = 0;
uint32_t recorded_barriers = 0;

void STDMETHODCALLTYPE ObserveCopies(ID3D12GraphicsCommandList* list,
    const D3D12_TEXTURE_COPY_LOCATION* destination, UINT x, UINT y, UINT z,
    const D3D12_TEXTURE_COPY_LOCATION* source, const D3D12_BOX* box) {
  if (model_gpu != nullptr && list == model_gpu->list.Get()) {
    ++recorded_copies;
    for (const auto& [key, stream] : native::fg_service::streams) {
      for (const auto& slot : stream.slots) {
        if (destination->pResource == slot.original_hudless) ++hudless_snapshot_copies;
        if ((destination->pResource == slot.color[0] && source->pResource == game_inputs[0])
            || (destination->pResource == slot.color[1] && source->pResource == game_inputs[1])) {
          ++staged_input_copies;
        }
      }
    }
  }
  real_copy(list, destination, x, y, z, source, box);
}

// Observe the actual COM calls and always forward their original arguments.
// Only game inputs have independently established initial states; scratch
// texture initial states are deliberately not inferred by this observer.
void STDMETHODCALLTYPE ObserveBarriers(ID3D12GraphicsCommandList* list, UINT count,
                                       const D3D12_RESOURCE_BARRIER* barriers) {
  if (model_gpu != nullptr && list == model_gpu->list.Get()) {
    recorded_barriers += count;
    for (UINT i = 0; i < count; ++i) {
      if (barriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
      const auto& transition = barriers[i].Transition;
      const auto previous = observed_states.find(transition.pResource);
      for (size_t role = 0; role < 2; ++role) {
        if (transition.pResource != game_inputs[role]) continue;
        ++observed_barriers;
        if (previous != observed_states.end() && previous->second != transition.StateBefore) {
          ++state_errors;
          std::cerr << "STATE ERROR input=" << (role == 0 ? "backbuffer" : "HUDLess")
                    << " actual_previous=" << previous->second << " declared_before=" << transition.StateBefore
                    << " declared_after=" << transition.StateAfter << '\n';
        }
      }
      observed_states[transition.pResource] = transition.StateAfter;
    }
  }
  real_barrier(list, count, barriers);
}

NVSDK_NGX_Result NVSDK_CONV CreateModel(ID3D12GraphicsCommandList*, NVSDK_NGX_Feature feature,
                                      const NVSDK_NGX_Parameter* parameters, NVSDK_NGX_Handle** handle) {
  Check(feature == native::kFeatureDlssNr, "only NR model entry replaced");
  *handle = reinterpret_cast<NVSDK_NGX_Handle*>(new uint32_t(++next_handle));
  model_create_flags[*handle] = native::GetUInt(parameters, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags);
  return NVSDK_NGX_Result_Success;
}
NVSDK_NGX_Result NVSDK_CONV ReleaseModel(NVSDK_NGX_Handle* handle) {
  model_released_handles.push_back(handle);
  delete reinterpret_cast<uint32_t*>(handle);
  return NVSDK_NGX_Result_Success;
}
NVSDK_NGX_Result NVSDK_CONV EvaluateModel(ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* handle,
                                        const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback) {
  if (model_ui_observer) model_ui_observer();
  if (model_parameter_observer) model_parameter_observer(handle, parameters);
  model_resets.push_back(native::GetInt(parameters, "DLSSNR.Reset", -1));
  model_evaluated_handles.push_back(handle);
  if (++model_calls == fail_call) return NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
  auto* output = native::GetD3D12Resource(parameters, "DLSSNR.Output");
  ComPtr<ID3D12Device> evaluate_device;
  const bool same_device = list != nullptr
      && SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&evaluate_device)))
      && renodx::utils::directx::SameNativeObject(evaluate_device.Get(), model_gpu->device.Get());
  Check(output != nullptr && same_device, "model gets real output and a command list from the test device");
  const auto desc = output->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  uint64_t bytes = 0;
  model_gpu->device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
  auto upload = model_gpu->Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
  void* mapped = nullptr;
  Check(SUCCEEDED(upload->Map(0, nullptr, &mapped)), "model upload map");
  std::memset(mapped, 0, static_cast<size_t>(bytes));
  upload->Unmap(0, nullptr);
  native::Transition(list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_TEXTURE_COPY_LOCATION from{.pResource = upload.Get(),
      .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
  D3D12_TEXTURE_COPY_LOCATION to{.pResource = output,
      .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
  list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  native::Transition(list, output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  model_gpu->uploads.push_back(upload);
  if (model_execution_query != nullptr) {
    // This lives inside the GPU stand-in body, so replay is observable even
    // when no new NGX call or application-frame counter is recorded.
    list->EndQuery(model_execution_query, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    list->ResolveQueryData(model_execution_query, D3D12_QUERY_TYPE_TIMESTAMP, 0, 1,
                           model_execution_readback, 0);
  }
  return NVSDK_NGX_Result_Success;
}

NVSDK_NGX_Result NVSDK_CONV ObserveNativeRuntimeEvaluation(
    ID3D12GraphicsCommandList* list,
    const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* parameters,
    PFN_NVSDK_NGX_ProgressCallback progress) {
  native_runtime_evaluations.push_back({
      .model = handle,
      .list = list,
      .depth = native::GetD3D12Resource(parameters, "DLSSNR.Depth"),
      .motion = native::GetD3D12Resource(parameters, "DLSSNR.MVec"),
      .mask = native::GetD3D12Resource(parameters, "DLSSNR.ControlMask")});
  const auto evaluate = (native::direct_api.private_instance ? native_runtime_private_evaluate : native_runtime_evaluate);
  Check(evaluate != nullptr, "real NGX observation retains the selected instance's Evaluate entry");
  const NVSDK_NGX_Result result = evaluate(list, handle, parameters, progress);
  native_runtime_evaluation_results.push_back(result);
  return result;
}
}  // namespace

// The isolated idle test is defined after the existing scenarios.
int RunNativeOwnerIdleTest();
int RunNativeOptionsResumeTest(bool delayed_options = false);
void ResizeNativeTestOutput(Gpu& gpu, IDXGISwapChain3* output, ID3D12Resource* old_input);
int RunNativeGuideContractTest();
int RunPresentGuideModelsTest(bool native_ngx = false, const char* project_id_path = nullptr, bool handoff_only = false,
                              bool ordinary_signal_loss_only = false, bool bridge_shared_provider = false,
                              bool bridge_original_warm = false, bool legacy_private_checks = false,
                              bool bridge_fg_first = false, bool temporal_guides = false);
int RunNativePresentDecisionTest();
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
// The case needs the real helper bodies that follow the test main.
namespace original_warm_proxy_cases { int Run(const char* project_id_path, bool completion_only = false); }
#endif
int RunNrEditReusePresentContracts(const char* project_id_path, bool diagnostic_only = false);
// Case bodies follow the Present fixture that supplies their shared Runtime.
namespace adaptive_resource_strategy_cases {
int Run();
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
int RunNative(const char* project_id_path);
#endif
}
int RunOutputFramerateRegistrationCases();

int RunNativeRequiredMenuTest() {
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu;
    model_gpu = &gpu;
    {
      namespace shot = renodx::addons::dlss5::screenshot;
      Check(!shot::internal::pending, "planar depth fixture starts without pending capture");
      shot::internal::pending.emplace();
      shot::internal::pending->stage_planes = true;
      for (const auto format : {DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT}) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = 8;
        desc.Height = 8;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
        ComPtr<ID3D12Resource> depth;
        ComPtr<ID3D12Resource> other_depth;
        Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                  D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&depth)))
                  && SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                      D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr, IID_PPV_ARGS(&other_depth))),
              "planar depth-stencil resources");
        const D3D12_DESCRIPTOR_HEAP_DESC dsv_heap_desc{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
        ComPtr<ID3D12DescriptorHeap> dsv_heap;
        Check(SUCCEEDED(gpu.device->CreateDescriptorHeap(&dsv_heap_desc, IID_PPV_ARGS(&dsv_heap))), "planar DSV heap");
        D3D12_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
        dsv_desc.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        dsv_desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        const auto dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
        gpu.device->CreateDepthStencilView(depth.Get(), &dsv_desc, dsv);
        gpu.list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 0.375f, 0x17, 0, nullptr);
        const D3D12_RECT stencil_rect{4, 0, 8, 8};
        gpu.list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_STENCIL, 0.f, 0xe3, 1, &stencil_rect);

        const std::string name = "planar_depth_" + std::to_string(format);
        Check(shot::PrepareDiagnosticPlane(gpu.device.Get(), name.c_str(), depth.Get(), 8, 8),
              "prepare planar depth plane zero");
        auto& plane = shot::internal::pending->planes.back();
        Check(plane.source_format == format && plane.format == plane.footprint.Footprint.Format
                  && shot::internal::DiagnosticPixelBytes(plane.format) == 4
                  && shot::internal::DiagnosticFootprintValid(plane), "planar depth uses four-byte plane footprint");
        const auto export_format = plane.format;
        plane.format = DXGI_FORMAT_R16_FLOAT;
        Check(!shot::internal::DiagnosticFootprintValid(plane), "planar footprint format mismatch remains rejected");
        plane.format = export_format;
        shot::RecordDiagnosticPlaneCopy(gpu.list.Get(), name.c_str(), other_depth.Get());
        Check(!plane.recorded && plane.error == "record_source_mismatch", "planar source identity mismatch rejected");
        plane.error.clear();
        plane.source_format = DXGI_FORMAT_R32_FLOAT;
        shot::RecordDiagnosticPlaneCopy(gpu.list.Get(), name.c_str(), depth.Get());
        Check(!plane.recorded && plane.error == "record_source_mismatch", "planar source format mismatch rejected");
        plane.error.clear();
        plane.source_format = format;
        gpu.Transition(depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        shot::RecordDiagnosticPlaneCopy(gpu.list.Get(), name.c_str(), depth.Get());
        Check(plane.recorded && plane.error.empty(), "record planar depth copy");

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT stencil_footprint{};
        uint64_t stencil_bytes = 0;
        gpu.device->GetCopyableFootprints(&desc, 1, 1, 0, &stencil_footprint, nullptr, nullptr, &stencil_bytes);
        auto stencil_readback = gpu.Buffer(stencil_bytes, D3D12_HEAP_TYPE_READBACK);
        const D3D12_TEXTURE_COPY_LOCATION stencil_source{.pResource = depth.Get(),
            .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 1};
        const D3D12_TEXTURE_COPY_LOCATION stencil_destination{.pResource = stencil_readback.Get(),
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = stencil_footprint};
        gpu.list->CopyTextureRegion(&stencil_destination, 0, 0, 0, &stencil_source, nullptr);
        gpu.Submit();
        uint8_t* mapped_depth = nullptr;
        uint8_t* mapped_stencil = nullptr;
        Check(SUCCEEDED(plane.readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped_depth)))
                  && SUCCEEDED(stencil_readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped_stencil))),
              "completed planar readbacks map");
        float rgba[32]{};
        for (uint32_t y = 0; y < 8; ++y) {
          Check(shot::internal::DecodeDiagnosticRow(mapped_depth + plane.footprint.Offset
                      + y * plane.footprint.Footprint.RowPitch, 8, plane.format, rgba), "decode planar depth row");
          for (uint32_t x = 0; x < 8; ++x) {
            Check(rgba[x * 4] == 0.375f && rgba[x * 4 + 1] == 0.f
                      && rgba[x * 4 + 2] == 0.f && rgba[x * 4 + 3] == 1.f,
                  "planar depth every pixel is clear float without interleaved stencil");
            Check(mapped_stencil[stencil_footprint.Offset + y * stencil_footprint.Footprint.RowPitch + x]
                      == (x < 4 ? 0x17 : 0xe3), "independent stencil plane retains mixed clear values");
          }
        }
        plane.readback->Unmap(0, nullptr);
        stencil_readback->Unmap(0, nullptr);
        std::cout << "PASS planar depth source_format=" << format << " footprint_format=" << plane.format
                  << " depth=0.375 stencil=23/227 all 64 pixels verified\n";
      }
      auto regular = gpu.Texture();
      Check(shot::PrepareDiagnosticPlane(gpu.device.Get(), "regular_format", regular.Get(), 8, 8),
            "prepare regular diagnostic plane");
      auto& regular_plane = shot::internal::pending->planes.back();
      Check(regular_plane.source_format == regular_plane.format
                && shot::internal::DiagnosticFootprintValid(regular_plane), "regular format contract retained");
      regular_plane.source_format = DXGI_FORMAT_UNKNOWN;
      gpu.Transition(regular.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
      shot::RecordDiagnosticPlaneCopy(gpu.list.Get(), "regular_format", regular.Get());
      Check(regular_plane.recorded && regular_plane.error.empty(), "legacy manual plane source format fallback retained");
      gpu.Submit();
      shot::internal::ReleaseReadbacks(*shot::internal::pending);
      shot::internal::pending.reset();
    }
    ComPtr<ID3D12InfoQueue> info;
    if (debug != nullptr) Check(SUCCEEDED(gpu.device.As(&info)), "Required debug queue");
    std::cout << "NATIVE_REQUIRED_MENU isolated WARP; debug=" << (debug != nullptr) << '\n';
    real_barrier = reinterpret_cast<BarrierFn>((*reinterpret_cast<void***>(gpu.list.Get()))[26]);
    real_copy = reinterpret_cast<CopyFn>((*reinterpret_cast<void***>(gpu.list.Get()))[16]);
    Check(DetourTransactionBegin() == NO_ERROR, "Required observer transaction");
    Check(DetourUpdateThread(GetCurrentThread()) == NO_ERROR, "Required observer thread");
    Check(DetourAttach(reinterpret_cast<PVOID*>(&real_barrier), reinterpret_cast<PVOID>(ObserveBarriers)) == NO_ERROR,
          "Required barrier observer attach");
    Check(DetourAttach(reinterpret_cast<PVOID*>(&real_copy), reinterpret_cast<PVOID>(ObserveCopies)) == NO_ERROR,
          "Required copy observer attach");
    Check(DetourTransactionCommit() == NO_ERROR, "Required observer commit");
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::hook_point.store(native::kHookPresent);
    native::present_pre_fg.store(1);
    native::present_guides.store(native::kPresentGuidesOptional);
    native::stack_passes.store(1);
    native::nr_follow_input_res.store(false);
    native::nr_resolution_scale.store(1.f);
    native::codec_mode.store(0);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = CreateModel;
    native::direct_api.evaluate = EvaluateModel;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = renodx::addons::dlss5::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = renodx::addons::dlss5::bridge::DestroyOwnedParameters;
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "Required real queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "Required real list hooks");
    const auto submit = [&] {
      Check(SUCCEEDED(gpu.list->Close()), "Required close");
      ID3D12CommandList* lists[]{gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(1, lists);
      Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "Required signal");
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "Required completion event");
      const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
      const auto wait = SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event);
      Check(wait == WAIT_OBJECT_0, "Required bounded GPU completion");
      Check(SUCCEEDED(gpu.allocator->Reset()), "Required allocator reset");
      Check(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)), "Required list reset");
      submission::PruneCompletedGenerations();
      gpu.uploads.clear();
    };
    submit();
    auto backbuffer = gpu.Texture();
    auto hudless = gpu.Texture();
    auto ui = gpu.Texture();
    for (auto* resource : {backbuffer.Get(), hudless.Get(), ui.Get()}) {
      gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    }
    const auto write_inputs = [&](uint8_t back, uint8_t scene) {
      for (auto [resource, value] : {std::pair{backbuffer.Get(), back},
                                    std::pair{hudless.Get(), scene}, std::pair{ui.Get(), uint8_t{255}}}) {
        gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(resource, value);
        gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      }
      submit();
    };
    const auto pixels = [&](ID3D12Resource* resource) {
      const auto desc = resource->GetDesc();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      auto readback = gpu.Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
      gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = resource,
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = readback.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      gpu.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
      gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
      submit();
      uint8_t* mapped = nullptr;
      Check(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "Required readback map");
      std::vector<uint8_t> result(256);
      for (uint32_t y = 0; y < 8; ++y) {
        std::memcpy(result.data() + y * 32, mapped + footprint.Offset + y * footprint.Footprint.RowPitch, 32);
      }
      readback->Unmap(0, nullptr);
      return result;
    };
    ComPtr<ID3D12Resource> motion, depth;
    for (auto [resource, format] : {std::pair{motion.GetAddressOf(), DXGI_FORMAT_R16G16_FLOAT},
                                  std::pair{depth.GetAddressOf(), DXGI_FORMAT_R32_FLOAT}}) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = 8, .Height = 8, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
          .SampleDesc = {1, 0}};
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                NATIVE_INPUT_STATE, nullptr, IID_PPV_ARGS(resource))), "Required actual guide resource");
    }
    // Both guide formats have four bytes per pixel. Preserve exact float/half
    // bits so the fixture never relies on default-heap initialization.
    const auto write_words = [&](ID3D12Resource* resource, const std::array<uint32_t, 64>& words) {
      const auto desc = resource->GetDesc();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
      uint8_t* mapped = nullptr;
      Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "guide pattern upload map");
      std::memset(mapped, 0, static_cast<size_t>(bytes));
      for (uint32_t y = 0; y < 8; ++y) {
        std::memcpy(mapped + footprint.Offset + y * footprint.Footprint.RowPitch, words.data() + y * 8, 32);
      }
      upload->Unmap(0, nullptr);
      gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = upload.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = resource,
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
      gpu.uploads.push_back(upload);
    };
    std::array<uint32_t, 64> depth_words{}, motion_words{};
    depth_words.fill(0x3f000000u);  // Finite 0.5 depth, distinct from either far plane.
    write_words(depth.Get(), depth_words);
    write_words(motion.Get(), motion_words);
    submit();
    auto& owner = native::present_streams[nullptr];
    owner.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    owner.backbuffer_width = owner.backbuffer_height = 8;
    owner.backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    owner.prefg_target_valid = true;
    owner.prefg_target.diagnostic.bypass_host_look = true;
    owner.prefg_target.pass_transfer_strength[0] = 1.f;
    owner.prefg_target.pass_color_strength[0] = 1.f;
    renodx::addons::dlss5::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_UI, ui.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha, ui.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_DepthInverted, 1u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF018});
    native::RegisterCreatedFeatureLocked(handle, NVSDK_NGX_Feature_FrameGeneration, &parameters);
    unsigned failures = 0;
    const auto expect = [&](bool passed, const std::string& message) {
      if (!passed) ++failures;
      std::cout << (passed ? "PASS " : "FAIL ") << message << '\n';
    };
    unsigned long long frame_id = 0;
    const auto record_base = [&](bool warmup) {
      write_inputs(64, 96);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, ++frame_id);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0u);
      const auto before_calls = model_calls;
      const auto before_submitted = native::native_fg_submitted_frames.load();
      ID3D12Resource* original = nullptr;
      bool replaced = false;
      for (uint32_t attempt = 0; attempt < (warmup ? 4u : 1u) && original == nullptr; ++attempt) {
        original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle, &replaced);
        if (original == nullptr) submit();
      }
      Check(original == hudless.Get() && replaced
                && (warmup ? model_calls >= before_calls + 2 : model_calls == before_calls + 2),
            "Required base reaches actual dual NR; recovery needs only the next base evaluate");
      const auto enhanced = pixels(backbuffer.Get());
      const auto enhanced_scene = pixels(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess));
      for (size_t i = 0; i < enhanced.size(); ++i) {
        Check(enhanced[i] == (i % 4 == 3 ? 64 : 0), "Required B output keeps NR with supplied resources");
        Check(enhanced_scene[i] == (i % 4 == 3 ? 96 : 0), "Required H output keeps NR with supplied resources");
      }
      native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true, handle, replaced);
      submit();
      Check(native::native_fg_submitted_frames.load() == before_submitted + 1,
            "Required base counts exactly one actual NR application submission");
    };
    const auto reject_mfg = [&](const std::string& phase, uint32_t index = 2u) {
      // Distinct current pixels expose an old cached-color write even if it
      // does not invoke another model or increment the application counter.
      write_inputs(160, 192);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, index);
      const auto calls = model_calls;
      const auto creates = next_handle;
      const auto copies = recorded_copies;
      const auto barriers = recorded_barriers;
      const auto serial = native::native_fg_recording_serial.load();
      const auto submitted = native::native_fg_submitted_frames.load();
      bool replaced = true;
      auto* original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle, &replaced);
      expect(original == nullptr && !replaced, phase + " declines without replacement proof");
      expect(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get()
                 && native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_UI) == ui.Get(),
             phase + " preserves HUDLess/UI bindings");
      expect(model_calls == calls && next_handle == creates && recorded_copies == copies
                 && recorded_barriers == barriers, phase + " records no model, copy or barrier");
      auto& stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
      expect(stream.cached == nullptr && stream.native_serial == 0
                 && native::native_fg_marker.load() == nullptr && !native::native_fg_continuing_submission.load()
                 && native::native_fg_result.load() == fg::Result::NOT_SERVED,
             phase + " clears reusable colors and current NR submission proof");
      const auto back_pixels = pixels(backbuffer.Get());
      const auto scene_pixels = pixels(hudless.Get());
      const auto ui_pixels = pixels(ui.Get());
      expect(back_pixels == std::vector<uint8_t>(256, 160) && scene_pixels == std::vector<uint8_t>(256, 192)
                 && ui_pixels == std::vector<uint8_t>(256, 255), phase + " preserves actual GPU input pixels");
      expect(native::native_fg_recording_serial.load() == serial
                 && native::native_fg_submitted_frames.load() == submitted,
             phase + " adds no NR recording or queue-proven submission");
      if (replaced) {
        native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true, handle, replaced);
      }
      submit();
    };
    record_base(true);
    auto& stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
    Check(stream.cached != nullptr && !stream.roles[0].real_guides, "Optional base really used neutral guides");
    const auto configuration = native::configuration_generation.load();
    const auto history = native::history_reset_epoch.load();
    native::present_guides.store(native::kPresentGuidesRequired);
    native::ApplySettingEffect(native::SettingEffect::kHistory);
    Check(native::configuration_generation.load() == configuration && native::history_reset_epoch.load() == history + 1,
          "actual Required setting effect advances history without recreating the native stream");
    reject_mfg("Optional-neutral -> Required MFG");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, depth.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, motion.Get());
    record_base(false);
    Check(stream.roles[0].real_guides && stream.roles[1].real_guides, "Required recovery consumes real guides");
    std::cout << "PASS next base recovers after neutral-cache rejection\n";
    const auto calls = model_calls;
    const auto submitted = native::native_fg_submitted_frames.load();
    const auto serial = native::native_fg_recording_serial.load();
    auto* cached = stream.cached;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
    bool replaced = false;
    auto* original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle, &replaced);
    Check(original == hudless.Get() && replaced && stream.cached == cached && model_calls == calls,
          "Required real-guide MFG reuses the actual cached result without another model");
    const auto enhanced = pixels(backbuffer.Get());
    for (size_t i = 0; i < enhanced.size(); ++i) {
      Check(enhanced[i] == (i % 4 == 3 ? 64 : 0), "Required real-guide MFG GPU output");
    }
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true, handle, replaced);
    submit();
    Check(native::native_fg_recording_serial.load() == serial
              && native::native_fg_submitted_frames.load() == submitted,
          "Required valid MFG neither reevaluates nor counts another application submission");
    std::cout << "PASS Required real-guide normal MFG reuse\n";
    {
      namespace rate = renodx::addons::dlss5::output_framerate;
      const auto device_id = reinterpret_cast<uintptr_t>(owner.device_identity);
      const auto application_key = reinterpret_cast<uintptr_t>(&owner);
      const auto sdk_key = reinterpret_cast<uintptr_t>(&stream);
      const std::array base_buffers{reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffer.Get()))};
      const std::array sdk_buffers{reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(ui.Get()))};
      rate::RegisterPresentOutput(application_key, device_id, application_key, base_buffers);
      rate::RegisterPresentOutput(sdk_key, device_id, sdk_key, sdk_buffers);
      owner.output = rate::MatchPresentOutput(application_key, base_buffers[0]);
      const auto sdk_output = rate::MatchPresentOutput(sdk_key, sdk_buffers[0]);
      Check(owner.output && sdk_output && owner.output != sdk_output && owner.native_output_identity == nullptr,
            "application color and unrelated SDK output have separate generations; no SDK Present callback");
      // An existing adaptive session still gets the current output even while adaptive is off.
      stream.adaptive_session = std::make_shared<renodx::addons::dlss5::adaptive_resolution::Session>();
      record_base(false);
      Check(stream.adaptive_session->status.display_output_generation == owner.output.generation,
            "native NR uses the recorded backbuffer's output without SDK Present ownership");

      owner.native_output_identity = reinterpret_cast<const void*>(sdk_key);
      record_base(false);
      Check(stream.adaptive_session->status.display_output_generation == owner.output.generation,
            "a different SDK swapchain cannot override exact application color ownership");

      rate::DestroyPresentOutput(application_key);
      owner.output = sdk_output;
      record_base(false);
      Check(stream.adaptive_session->status.display_output_generation == sdk_output.generation,
            "the legacy SDK route still works when the application color has no registered output");

      owner.native_output_identity = nullptr;
      owner.output = {};
      record_base(false);
      Check(stream.adaptive_session->status.display_output_generation == 0,
            "an unregistered color is not assigned to a different output on the same device");

      rate::DestroyPresentOutput(sdk_key);
      stream.adaptive_session.reset();
      std::cout << "PASS native NR output follows recorded color, with legacy SDK fallback\n";
    }
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, static_cast<ID3D12Resource*>(nullptr));
    reject_mfg("Real -> missing current depth MFG");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, depth.Get());
    record_base(false);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, static_cast<ID3D12Resource*>(nullptr));
    reject_mfg("Real -> missing current motion repeated index1", 1u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, motion.Get());
    record_base(false);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectWidth, 0u);
    reject_mfg("Real -> empty current guide extent MFG");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectWidth, 8u);
    record_base(false);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 1u);
    reject_mfg("Real -> NotRenderingGameFrames MFG");
    record_base(false);
    std::cout << "PASS next base recovers after NotRenderingGameFrames rejection\n";
    // Use the real SDK callbacks and WARP inputs. This host has no ReShade
    // swapchain facade: Final's RunPresentPath gate is not exercised here.
    {
      using Phase = renodx::addons::dlss5::fg::native_options::PresentPhase;
      HWND window = CreateWindowExW(0, L"STATIC", L"NR guide scope", WS_OVERLAPPED,
          0, 0, 8, 8, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
      Check(window != nullptr, "guide scope hidden window");
      const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window_owner(window, &DestroyWindow);
      ComPtr<IDXGIFactory4> factory;
      Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "guide scope factory");
      DXGI_SWAP_CHAIN_DESC1 desc{};
      desc.Width = desc.Height = 8;
      desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      desc.SampleDesc.Count = 1;
      desc.BufferCount = 2;
      desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
      desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
      ComPtr<IDXGISwapChain1> output;
      Check(SUCCEEDED(factory->CreateSwapChainForHwnd(gpu.queue.Get(), window, &desc, nullptr, nullptr, &output)),
            "guide scope real WARP output");
      const void* identity = renodx::utils::directx::NativeIdentity(output.Get());
      int other_output = 0;
      owner.native_output_identity = identity;
      owner.native_route_id = 77;
      const auto begin = [&] {
        native::OnNativePresentObserved(output.Get(), 0, Phase::SDK_BEGIN);
        expect(native::native_sdk_present_input.decision_id != 0
                   && !native::native_sdk_present_input.guides_unavailable
                   && native::native_sdk_present_input.owner == nullptr,
               "SDK_BEGIN clears previous negative scope without proving availability");
      };
      // Each cause must survive either SDK outcome, including failed Restore.
      for (uint32_t cause = 0; cause < 4; ++cause) {
        for (const bool succeeded : {true, false}) {
          record_base(false);
          begin();
          const auto decision = native::native_sdk_present_input.decision_id;
          if (cause == 0) {
            parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, static_cast<ID3D12Resource*>(nullptr));
          }
          if (cause == 1) {
            parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, static_cast<ID3D12Resource*>(nullptr));
          }
          if (cause == 2) {
            parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectHeight, 0u);
          }
          if (cause == 3) {
            parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 1u);
          }
          reject_mfg("SDK scoped missing guides cause=" + std::to_string(cause));
          native::RestoreNativePreFg(gpu.list.Get(), &parameters, nullptr, succeeded, handle, false);
          const auto input = native::native_sdk_present_input;
          expect(input.guides_unavailable && input.identity == identity && input.decision_id == decision
                     && input.owner == &owner && input.route_id == 77 && input.backbuffer == backbuffer.Get()
                     && input.marker == nullptr && input.serial == 0,
                 succeeded ? "successful Restore preserves exact negative declaration"
                           : "failed Restore preserves exact negative declaration without NR proof");
          native::OnNativePresentObserved(output.Get(), 0, Phase::SDK_FORWARD);
          native::NativePresentInput forwarded;
          expect(!native::TakeNativePassthrough(&other_output, nullptr, false, &forwarded),
                 "other output cannot consume missing-guide declaration");
          expect(native::TakeNativePassthrough(identity, nullptr, false, &forwarded)
                     && forwarded.guides_unavailable && forwarded.owner == &owner
                     && forwarded.route_id == 77 && forwarded.decision_id == decision
                     && forwarded.backbuffer == backbuffer.Get() && forwarded.marker == nullptr && forwarded.serial == 0,
                 "SDK_FORWARD delivers current negative declaration to matching output");
          expect(native::native_sdk_present_input.decision_id == 0
                     && !native::TakeNativePassthrough(identity, nullptr), "negative ticket is consumed once");
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, depth.Get());
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, motion.Get());
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectHeight, 8u);
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0u);
          begin();
          // A failed SDK evaluate invalidates the models; allow their normal
          // warmup instead of requiring mature-model recovery after failure.
          record_base(!succeeded);
          expect(!native::native_sdk_present_input.guides_unavailable
                     && native::native_sdk_present_input.marker != nullptr,
                 "valid guides recover NR in a fresh decision without stale negative state");
        }
      }
      begin();
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, static_cast<ID3D12Resource*>(nullptr));
      reject_mfg("same decision withdraws guides");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, depth.Get());
      record_base(false);
      expect(!native::native_sdk_present_input.guides_unavailable,
             "later valid current guides clear negative declaration in the same decision");
      begin();
      native::native_sdk_present_input.identity = &other_output;
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, static_cast<ID3D12Resource*>(nullptr));
      reject_mfg("unmatched SDK output withdraws guides");
      expect(native::native_sdk_present_input.identity == &other_output
                 && !native::native_sdk_present_input.guides_unavailable
                 && native::native_sdk_present_input.owner == nullptr,
             "FG owner cannot write a negative declaration into another output scope");
      begin();
      native::present_guides.store(native::kPresentGuidesOptional);
      record_base(false);
      expect(native::native_sdk_present_input.guides_unavailable
                 && native::native_sdk_present_input.marker != nullptr,
             "Optional still runs actual NR while preserving missing-guide declaration");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, depth.Get());
      native::present_guides.store(native::kPresentGuidesRequired);
      begin();
      record_base(false);
      std::cout << "PASS negative guide SDK scope on real GPU inputs; Final RunPresentPath not exercised\n";
      native::native_sdk_present_input = {};
      native::native_passthrough_input = {};
      native::native_passthrough_identity = nullptr;
    }
    depth_words.fill(0);
    motion_words.fill(0);
    write_words(depth.Get(), depth_words);
    write_words(motion.Get(), motion_words);
    std::cout << "BEGIN Required supplied-clear guides must retain NR\n";
    record_base(false);
    std::cout << "PASS Required supplied-clear depth/MV reach both NR consumers; no content scan\n";
    native::RetirePresentStream(nullptr);
    native::ForgetSourceHandleLocked(handle);
    if (info != nullptr) {
      for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
        SIZE_T bytes = 0;
        info->GetMessage(i, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "Required debug message");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                  && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
      }
    }
    Check(DetourTransactionBegin() == NO_ERROR, "Required observer detach transaction");
    Check(DetourUpdateThread(GetCurrentThread()) == NO_ERROR, "Required observer detach thread");
    Check(DetourDetach(reinterpret_cast<PVOID*>(&real_barrier), reinterpret_cast<PVOID>(ObserveBarriers)) == NO_ERROR,
          "Required barrier observer detach");
    Check(DetourDetach(reinterpret_cast<PVOID*>(&real_copy), reinterpret_cast<PVOID>(ObserveCopies)) == NO_ERROR,
          "Required copy observer detach");
    Check(DetourTransactionCommit() == NO_ERROR, "Required observer detach commit");
    model_gpu = nullptr;
    std::cout << "NATIVE_REQUIRED_MENU failures=" << failures << '\n';
    Check(failures == 0, "Required MFG policy regressions");
    std::cout << "PASS native Required MFG policy; real NGX model not exercised\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL native Required menu: " << error.what() << '\n';
    return 1;
  }
}

#include "stage_execution_cases.hpp"
#include "same_stage_resolution_cases.hpp"
#include "present_stage_resolution_cases.hpp"
#include "native_prefg_resolution_cases.hpp"
#include "feature_switch_cases.hpp"
#include "present_chain_cases.hpp"
#include "gpu_comparison_cases.hpp"
#include "gpu_timer_cases.hpp"
#include "control_mask_gpu_cases.hpp"
static std::filesystem::path present_fixture_ini;
// A live feature retains its Evaluate function. Switch model behavior inside
// the same mock export, not by replacing the provider beneath the feature.
static native::DirectEvaluateFn edit_model_behavior = nullptr;

static NVSDK_NGX_Result NVSDK_CONV EvaluateEditModelFixture(
    ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* model,
    const NVSDK_NGX_Parameter* parameters, PFN_NVSDK_NGX_ProgressCallback callback) {
  return edit_model_behavior(list, model, parameters, callback);
}

#include "nr_edit_reuse_gpu_cases.hpp"
#include "look_chain_exit_cases.hpp"
#include "look_chain_exit_replay_cases.hpp"
#include "nr_edit_reuse_render_cases.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "look_replay_capture_cases.hpp"
#include "nr_fg_output_marker_gpu_cases.hpp"
#include "fg_consumer_capture_cases.hpp"
#include "present_handoff_capture_cases.hpp"
#endif
void PublishOriginalFgRuntimeMock() {
  Check(!native::direct_api.private_instance && native::direct_api.module != nullptr,
        "the XeFG model substitute occupies the original provider slot");
  auto& symbols = native::ngx_loader_staging;
  symbols = {};
  symbols.nr_ready = true;
  symbols.nr_module = native::direct_api.module;
  symbols.init = native::direct_api.init;
  symbols.create = native::direct_api.create;
  symbols.evaluate = native::direct_api.evaluate;
  symbols.release = native::direct_api.release;
  symbols.shutdown = native::direct_api.shutdown;
  symbols.nr_requirements = native::direct_runtime_requirements;
  native::PublishNgxLoaderSymbols();
}

#include "nr_edit_reuse_xefg_cases.hpp"
#include "control_mask_capture_cases.hpp"
#include "adaptive_fg_service_cases.hpp"
#include "adaptive_inline_cases.hpp"
#include "adaptive_status_cases.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "inline_restore_roi_cases.hpp"
#include "native_fg_frame_cases.hpp"
#endif
#include "nr_edit_reuse_native_cases.hpp"
#include "native_mfg_ordering_cases.hpp"
#include "private_streamline_retirement_cases.hpp"
#include "native_renderer_source_cases.hpp"
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
#include "nr_xefg_present_probe_cases.hpp"
#endif

#include "late_bridge_present_cases.hpp"
#include "video_color_cases.hpp"
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
#include "sr_runtime_dx12_cases.hpp"
#endif

namespace core_parameter_family_cases { int Run(); }
#if defined(NR_NEXUS_TEST_FOVEATED_NR_NATIVE)
namespace foveated_nr_native_cases {
inline int Run(const char* project_id_path, const char* shader_path);
inline int RunRoi(const char* project_id_path, const char* shader_path);
inline int RunBudget(const char* project_id_path, const char* shader_path);
inline int RunPairedBudget(const char* project_id_path, const char* shader_path, bool compose_global);
namespace host_cost { inline int Run(const char* project_id_path, bool relative_v6); }
}
#endif
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
// The original handoff case reuses the ReShade Present facade below main.
namespace present_original_handoff_cases { inline int Run(const char* project_id_path, const char* variant); }
#endif

int main(int argc, char** argv) {
  if (argc == 2 && std::strcmp(argv[1], "--core-parameter-family") == 0) return core_parameter_family_cases::Run();
  if (argc == 2 && std::strcmp(argv[1], "--adaptive-status") == 0) return adaptive_status_cases::Run();
  const auto run_edit_reuse_case = [argv](auto run, const char* evidence = "WARP+MOCK") {
    const int result = run();
    if (result == 0) {
      std::cout << "PASS case=" << (argv[1] + 2) << " evidence=" << evidence << " dev="
#if defined(NR_NEXUS_DEV_CONTROL)
                << "1\n";
#else
                << "0\n";
#endif
    }
    return result;
  };
  if (argc == 2 && std::strcmp(argv[1], "--late-bridge-ownership") == 0) {
    return run_edit_reuse_case(late_bridge_present_cases::Run, "CPU");
  }
  if (argc == 2 && std::strcmp(argv[1], "--output-framerate-sdk") == 0) {
    return run_edit_reuse_case([] {
      try {
        reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
        // Check live-rate policy for the output owners supplied by the full add-on host.
        {
          namespace adapter = renodx::addons::dlss5::temporal_backend::standalone_xefg_present;
          namespace sdk = renodx::addons::dlss5::temporal_backend::standalone_xefg;
          namespace runtime = renodx::addons::dlss5::internal;
          adapter::Owner writer;
          writer.options.require_streamline = true;
          writer.options.settings = {.interpolations = 2, .pacing_mode = sdk::PacingMode::STREAMLINE};
          const auto saved = runtime::dlss_mfg_multiplier.exchange(5);
          const auto fixed = runtime::RequestedStandaloneXeFGSettings(&writer);
          writer.options.live_multiplier = true;
          const auto raised = runtime::RequestedStandaloneXeFGSettings(&writer);
          runtime::dlss_mfg_multiplier.store(2);
          const auto lowered = runtime::RequestedStandaloneXeFGSettings(&writer);
          runtime::dlss_mfg_multiplier.store(saved);
          Check(fixed.interpolations == 2 && raised.interpolations == 4 && lowered.interpolations == 1
                    && raised.pacing_mode == sdk::PacingMode::STREAMLINE && lowered.pacing_mode == sdk::PacingMode::STREAMLINE,
                "the managed Streamline writer receives live changes while a fixed API keeps its startup value");
        }
        {
          namespace native_mfg = renodx::addons::dlss5::temporal_backend::dlss_mfg;
          native_mfg::LiveRate selection;
          Check(selection.Select(3, 3, 4) == 3, "private NVIDIA takes the configured 3x for a fresh source");
          selection.Refuse(3);
          Check(selection.Select(3, 3, 4) == 0 && selection.status.refused == 3,
                "a denied startup rate without an accepted output keeps B without trying the same rate each frame");
          Check(selection.Select(2, 3, 4) == 2 && selection.status.refused == 0,
                "a new legal rate can recover after a cold startup refusal");
          selection.status.delivered = 3;
          Check(selection.Select(4, 3, 4) == 4, "a new private source can request 4x without rebuilding the window");
          selection.Refuse(4);
          Check(selection.Select(4, 3, 4) == 3 && selection.status.refused == 4,
                "private NVIDIA keeps 3x after a legal-range SDK rejection and does not repeat 4x");
          Check(selection.Select(5, 3, 4) == 5 && selection.status.refused == 0,
                "a new in-range request clears the preceding rejection");
          selection.status.delivered = 5;
          Check(selection.Select(6, 3, 4) == 5 && selection.status.refused == 6,
                "the runtime maximum keeps the last actually delivered private rate");
          Check(selection.Select(2, 3, 4) == 2 && selection.status.refused == 0,
                "private NVIDIA downshifts without resetting the delivery owner");
        }
        output_framerate_sdk_cases::Run();
        return 0;
      } catch (const std::exception& error) {
        std::cerr << "FAIL output-framerate-sdk: " << error.what() << '\n';
        return 1;
      } catch (...) {
        return 1;
      }
    }, "MOCK");
  }
#if defined(NR_NEXUS_DEV_CONTROL) && defined(NR_NEXUS_TEST_XEFG_PRESENT_PROBE)
  if (argc == 2 && std::strcmp(argv[1], "--xefg-present-probe") == 0) return nr_xefg_present_probe_cases::Run();
#endif
#if defined(NR_NEXUS_DEV_CONTROL)
  if (argc == 2 && std::strcmp(argv[1], "--nr-fg-output-marker") == 0) return nr_fg_output_marker_gpu_cases::Run();
  if (argc == 2 && std::strcmp(argv[1], "--fg-consumer-capture") == 0) return fg_consumer_capture_cases::Run();
#endif
#if defined(NR_NEXUS_DEV_CONTROL)
  if (argc == 2 && std::strcmp(argv[1], "--native-frame-source") == 0) return native_fg_frame_cases::Run();
  if (argc == 2 && std::strcmp(argv[1], "--inline-restore-roi") == 0) return inline_restore_roi_cases::Run();
#endif
  if (argc == 2 && std::strcmp(argv[1], "--nr-edit-reuse-native-contracts") == 0) {
    return run_edit_reuse_case(+[] { return nr_edit_reuse_native_cases::Run(); });
  }
  if (argc == 2 && std::strcmp(argv[1], "--foveated-native-prefg") == 0) {
    return run_edit_reuse_case(+[] { return nr_edit_reuse_native_cases::Run(true); });
  }
  if (argc == 2 && std::strcmp(argv[1], "--private-streamline-retirement") == 0) {
    return run_edit_reuse_case(private_streamline_retirement_cases::Run, "CPU+MOCK");
  }
  if (argc == 2 && std::strcmp(argv[1], "--native-mfg-ordering") == 0) {
    return run_edit_reuse_case(native_mfg_ordering_cases::Run);
  }
  if (argc == 2 && std::strcmp(argv[1], "--native-renderer-source") == 0) {
    return run_edit_reuse_case(native_renderer_source_cases::Run);
  }
  if (argc == 2 && std::strcmp(argv[1], "--nr-edit-reuse-xefg-contracts") == 0) {
    return run_edit_reuse_case(+[] { return nr_edit_reuse_xefg_cases::Run(); });
  }
  if (argc == 2 && std::strcmp(argv[1], "--foveated-xefg-prefg") == 0) {
    return run_edit_reuse_case(+[] { return nr_edit_reuse_xefg_cases::Run(nr_edit_reuse_xefg_cases::SpatialCase::SDR); });
  }
  if (argc == 2 && std::strcmp(argv[1], "--foveated-xefg-prefg-hdr10") == 0) {
    return run_edit_reuse_case(+[] { return nr_edit_reuse_xefg_cases::Run(nr_edit_reuse_xefg_cases::SpatialCase::HDR10); });
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  if (argc == 2 && std::strcmp(argv[1], "--look-chain-replay-capture") == 0) {
    return look_replay_capture_cases::Run();
  }
#endif
  if (argc == 2 && std::strcmp(argv[1], "--look-chain-exit") == 0) {
    return run_edit_reuse_case(look_chain_exit_cases::Run);
  }
  if (argc == 2 && std::strcmp(argv[1], "--nr-edit-reuse-render-contracts") == 0) {
    return run_edit_reuse_case(nr_edit_reuse_render_cases::Run);
  }
  if (argc == 2 && std::strcmp(argv[1], "--nr-edit-reuse-present-contracts") == 0) {
    return run_edit_reuse_case([] { return RunNrEditReusePresentContracts(nullptr); });
  }
  if (argc == 2 && std::strcmp(argv[1], "--nr-edit-reuse-present-diagnostic") == 0) {
    return RunNrEditReusePresentContracts(nullptr, true);
  }
  if (argc == 2 && (std::strcmp(argv[1], "--nr-edit-reuse-contracts") == 0
                   || std::strcmp(argv[1], "--nr-edit-reuse-contracts-public") == 0)) {
    return run_edit_reuse_case(nr_edit_reuse_gpu_cases::Run);
  }
  if (argc == 2 && std::strcmp(argv[1], "--adaptive-inline") == 0) {
    return run_edit_reuse_case(adaptive_inline_cases::Run);
  }
  if (argc == 2 && std::strcmp(argv[1], "--adaptive-resource-strategy") == 0) {
    return run_edit_reuse_case(adaptive_resource_strategy_cases::Run);
  }
  if (argc == 2 && std::strcmp(argv[1], "--output-framerate-registration") == 0) {
    return run_edit_reuse_case(RunOutputFramerateRegistrationCases);
  }
  if (argc == 2 && std::strcmp(argv[1], "--adaptive-fg-service") == 0) return adaptive_fg_service_cases::Run();
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
#if defined(NR_NEXUS_TEST_FOVEATED_NR_NATIVE)
  if (argc == 4 && std::strcmp(argv[1], "--foveated-nr-native") == 0) {
    return foveated_nr_native_cases::Run(argv[2], argv[3]);
  }
  if (argc == 4 && std::strcmp(argv[1], "--foveated-nr-roi-native") == 0) {
    return foveated_nr_native_cases::RunRoi(argv[2], argv[3]);
  }
  if (argc == 4 && std::strcmp(argv[1], "--foveated-nr-budget-native") == 0) {
    return foveated_nr_native_cases::RunBudget(argv[2], argv[3]);
  }
  if (argc == 4 && std::strcmp(argv[1], "--foveated-nr-budget-paired-native") == 0) {
    return foveated_nr_native_cases::RunPairedBudget(argv[2], argv[3], false);
  }
  if (argc == 4 && std::strcmp(argv[1], "--foveated-nr-global-coexist-native") == 0) {
    return foveated_nr_native_cases::RunPairedBudget(argv[2], argv[3], true);
  }
  if (argc == 4 && std::strcmp(argv[1], "--foveated-nr-host-cost-native") == 0) {
    return foveated_nr_native_cases::host_cost::Run(argv[2], false);
  }
  if (argc == 4 && std::strcmp(argv[1], "--foveated-nr-host-cost-v6-relative-native") == 0) {
    return foveated_nr_native_cases::host_cost::Run(argv[2], true);
  }
#endif
  if (argc == 3 && std::strcmp(argv[1], "--adaptive-resource-strategy-native") == 0) {
    return adaptive_resource_strategy_cases::RunNative(argv[2]);
  }
  if (argc == 2 && std::strcmp(argv[1], "--video-runtime-dx12") == 0) return video_runtime_cases::Run();
  if (argc == 3 && std::strcmp(argv[1], "--sr-runtime-dx12") == 0) {
    const auto provider_path = [](const wchar_t* name) {
      const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
      if (required == 0) return std::wstring{};
      std::wstring path(required, L'\0');
      Check(GetEnvironmentVariableW(name, path.data(), required) == required - 1, "read optional SR runtime path");
      path.resize(required - 1);
      return path;
    };
    const auto ffx = provider_path(L"NR_NEXUS_TEST_FFX_SR_PATH");
    const auto xess = provider_path(L"NR_NEXUS_TEST_XESS_SR_PATH");
    const auto host_path = provider_path(L"NR_NEXUS_TEST_RESHADES_DLL");
    return sr_runtime_dx12_cases::Run(argv[2], ffx.empty() ? nullptr : ffx.c_str(), xess.empty() ? nullptr : xess.c_str(),
                                      host_path.empty() ? nullptr : host_path.c_str());
  }
  if (argc == 3 && std::strcmp(argv[1], "--nr-edit-reuse-present-native") == 0) {
    return RunNrEditReusePresentContracts(argv[2]);
  }
  if (argc == 3 && std::strcmp(argv[1], "--nr-edit-reuse-cost") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(
        argv[2], false, renodx::addons::dlss5::internal::kControlMaskRgb, false, false, false, false, false, false, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--nr-edit-reuse-jitter") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(
        argv[2], false, renodx::addons::dlss5::internal::kControlMaskRgb, false, false, false, false, false, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--nr-edit-reuse-cache") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(
        argv[2], false, renodx::addons::dlss5::internal::kControlMaskRgb, false, false, false, false, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--look-chain-replay-check") == 0) {
    return look_chain_exit_replay_cases::CheckInput(argv[2]);
  }
  if (argc == 6 && std::strcmp(argv[1], "--look-chain-exit-replay") == 0) {
    const std::string_view mode(argv[5]);
    if (mode != "images" && mode != "timing") return 1;
    return look_chain_exit_replay_cases::Run(argv[2], argv[3], argv[4], mode == "timing");
  }
  if (argc == 3 && std::strcmp(argv[1], "--nr-edit-reuse-history") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(
        argv[2], false, renodx::addons::dlss5::internal::kControlMaskRgb, false, false, false, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--control-mask-native-ngx-resize") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(
        argv[2], false, renodx::addons::dlss5::internal::kControlMaskRgb, false, false, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--control-mask-native-ngx-motion") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(
        argv[2], false, renodx::addons::dlss5::internal::kControlMaskRgb, false, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--control-mask-native-ngx-cost") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(
        argv[2], false, renodx::addons::dlss5::internal::kControlMaskDepthFar, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--control-mask-native-ngx") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(argv[2]);
  }
  if (argc == 3 && std::strcmp(argv[1], "--control-mask-native-ngx-toggle") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(argv[2], true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--control-mask-native-ngx-toggle-rgb") == 0) {
    return control_mask_gpu_cases::RunNativeNgx(
        argv[2], true, renodx::addons::dlss5::internal::kControlMaskRgb);
  }
  if (argc == 3 && std::strcmp(argv[1], "--temporal-guides-native") == 0) {
    return RunPresentGuideModelsTest(true, argv[2], false, false, false, false, false, false, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--control-mask-native-ngx-fg") == 0) {
    return RunPresentGuideModelsTest(true, argv[2]);
  }
  if (argc == 3 && std::strcmp(argv[1], "--bridge-xefg-private-provider") == 0) {
    return RunPresentGuideModelsTest(true, argv[2], false, false, true);
  }
  if (argc == 3 && std::strcmp(argv[1], "--original-proxy-warm") == 0) {
    return original_warm_proxy_cases::Run(argv[2]);
  }
  if (argc == 3 && std::strcmp(argv[1], "--original-proxy-present-guide-completion") == 0) {
    return original_warm_proxy_cases::Run(argv[2], true);
  }
  if ((argc == 2 || argc == 3) && std::strcmp(argv[1], "--bridge-xefg-original-warm") == 0) {
    return RunPresentGuideModelsTest(true, nullptr, false, false, false, true);
  }
  if (argc == 2 && std::strcmp(argv[1], "--bridge-xefg-original-fg-first") == 0) {
    return RunPresentGuideModelsTest(true, nullptr, false, false, false, true, false, true);
  }
  if ((argc == 3 || argc == 4) && std::strcmp(argv[1], "--present-original-handoff") == 0) {
    return present_original_handoff_cases::Run(argv[2], argc == 4 ? argv[3] : nullptr);
  }
#else
  if (argc >= 2 && (std::strncmp(argv[1], "--control-mask-native-ngx", 25) == 0
                    || std::strcmp(argv[1], "--present-original-handoff") == 0
                    || std::strcmp(argv[1], "--bridge-xefg-private-provider") == 0
                    || std::strcmp(argv[1], "--bridge-xefg-original-warm") == 0
                    || std::strcmp(argv[1], "--bridge-xefg-original-fg-first") == 0
                    || std::strcmp(argv[1], "--original-proxy-warm") == 0
                    || std::strcmp(argv[1], "--original-proxy-present-guide-completion") == 0
                    || std::strcmp(argv[1], "--look-chain-exit-replay") == 0
                    || std::strcmp(argv[1], "--look-chain-replay-check") == 0
                    || std::strcmp(argv[1], "--nr-edit-reuse-history") == 0
                    || std::strcmp(argv[1], "--nr-edit-reuse-jitter") == 0
                    || std::strcmp(argv[1], "--nr-edit-reuse-cache") == 0
                    || std::strcmp(argv[1], "--nr-edit-reuse-cost") == 0)) {
    std::cerr << "FAIL native NGX support was not compiled; rebuild with "
                 "tools/run-tests.ps1 -NativeNgxSdkLibraryDirectory containing nvsdk_ngx_s.lib\n";
    return 1;
  }
#endif
  if (argc == 2 && std::strcmp(argv[1], "--vulkan-recorded-use-contract") == 0) {
    try {
      {
        namespace video = renodx::addons::dlss5::sr::video;
        namespace device = renodx::addons::dlss5::temporal::vulkan;
        namespace backend = renodx::addons::dlss5::temporal_backend;
        using Engine = renodx::addons::dlss5::ui::independent_fg_panel::Engine;
        using Queues = device::PresentationQueues;
        const auto mode = video::mode.exchange(static_cast<uint32_t>(video::Mode::FIT));
        const auto fg = native::independent_fg_enabled.exchange(0);
        const auto estimation = native::temporal_guide_estimation_enabled.exchange(true);
        const auto engine = native::independent_fg_startup_engine.exchange(native::kDlssMfgEngine);
        const auto direct = native::vk::RequestedVulkanOutput();
        Check(direct.video && direct.dxgi && !direct.fg && !native::vk::VulkanFgGuidesRequested()
                  && direct.Queues() == Queues::ACQUIRE, "Vulkan video alone needs no FG provider");
        native::independent_fg_enabled = 1;
        const auto combined = native::vk::RequestedVulkanOutput();
        Check(combined.video && combined.dxgi && combined.fg && combined.Queues() == Queues::ACQUIRE,
              "Vulkan video and MFG share a single presentation bridge");
        native::independent_fg_startup_engine = static_cast<uint32_t>(Engine::AMD_FSR);
        const auto sdk = native::vk::RequestedVulkanOutput();
        Check(!sdk.video && !sdk.dxgi && sdk.fg && sdk.Queues() == Queues::PRESENT_AND_ACQUIRE,
              "Vulkan native SDK keeps both private queues and owns its own color");
        video::mode = mode;
        native::independent_fg_enabled = fg;
        native::temporal_guide_estimation_enabled = estimation;
        native::independent_fg_startup_engine = engine;

        const float priority = 0.5f;
        const VkDeviceQueueCreateInfo queue{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueCount = 1, .pQueuePriorities = &priority};
        const VkDeviceCreateInfo info{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
            .pQueueCreateInfos = &queue};
        std::array families{VkQueueFamilyProperties{.queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT,
            .queueCount = 2}};
        device::DeviceCreation bridge(info);
        bridge.ReservePresentationQueues(families, direct.Queues());
        Check(bridge.acquire_index == 1 && bridge.present_index == UINT32_MAX && bridge.queues[0].queueCount == 2
                  && bridge.queues[0].pQueuePriorities[0] == priority && queue.queueCount == 1,
              "Vulkan DXGI reserves the last available queue without changing the game descriptor");
        device::DeviceCreation insufficient(info);
        insufficient.ReservePresentationQueues(families, sdk.Queues());
        Check(insufficient.acquire_index == UINT32_MAX && insufficient.present_index == UINT32_MAX
                  && insufficient.queues[0].queueCount == 1, "Vulkan native SDK does not share an application queue");

        backend::vulkan::Source source{.extent = {1920, 1080}, .source_epoch = 4, .source_sequence = 23};
        backend::vulkan::EstimateReceipt guides{.dx12 = {.source_generation = 4, .source_sequence = 23,
            .width = 1920, .height = 1080}, .completion_value = 18};
        const native::vk::VulkanMfg::Frame frame{source, guides, 16.f, false};
        Check(frame.MatchedGuides() == &guides.dx12, "Vulkan video retains the submitted input-resolution guides");
        using Depth = backend::vulkan::DepthSource;
        using Policy = backend::DepthPolicy;
        namespace adapter = backend::standalone_xefg_present;
        guides.dx12.motion = reinterpret_cast<ID3D12Resource*>(uintptr_t{0xC030});
        guides.dx12.depth = reinterpret_cast<ID3D12Resource*>(uintptr_t{0xC040});
        guides.dx12.motion_ready = guides.dx12.depth_ready = true;
        backend::WindowFrameDx12 output{.motion = guides.dx12.motion, .depth = guides.dx12.depth,
            .source_epoch = 4, .source_sequence = 23};
        adapter::FrameInputs resolved;
        resolved.motion.texture = output.motion;
        resolved.depth.texture = output.depth;
        const auto verify = [&](Depth depth, Policy policy, std::optional<Policy> expected) {
          guides.depth = {.policy = policy, .source = depth};
          resolved.motion.state = resolved.depth.state = D3D12_RESOURCE_STATE_COMMON;
          Check(frame.ResolveGuides(output, resolved), "Vulkan resolver accepts the producing frame");
          const auto sdk = adapter::BuildGuidedFrame(&output, resolved, {}, 1, {}, true);
          Check(sdk.motion.texture == output.motion && sdk.depth.texture == output.depth
                    && sdk.motion.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                    && sdk.depth.state == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                "Vulkan guided FG keeps both producer textures in their actual shader-read state");
          Check(sdk.shared_depth_policy == expected && !sdk.device_depth.Needed(),
                "only relative Vulkan depth requests conversion, using its producing policy");
        };
        verify(Depth::FIXED_PLANE, Policy::FIXED_PLANE, Policy::FIXED_PLANE);
        verify(Depth::NATIVE, Policy::FIXED_PLANE, std::nullopt);
        verify(Depth::CURRENT_MODEL, Policy::EVERY_FRAME, Policy::EVERY_FRAME);
        verify(Depth::FALLBACK_PLANE, Policy::EVERY_FRAME, Policy::EVERY_FRAME);
        verify(Depth::INTERMITTENT, Policy::INTERMITTENT, Policy::INTERMITTENT);
        ++output.source_sequence;
        Check(!frame.ResolveGuides(output, resolved), "Vulkan resolver rejects another source using the same resources");
        --output.source_sequence;
        output.depth = output.motion;
        Check(!frame.ResolveGuides(output, resolved), "Vulkan resolver rejects a different depth texture");
        output.depth = guides.dx12.depth;
        guides.depth.source = Depth::UNAVAILABLE;
        Check(!frame.GenerationGuides(), "Vulkan FG requires depth provenance even when the resource is ready");
        guides.depth.source = Depth::NATIVE;
        guides.completion_value = 0;
        Check(!frame.MatchedGuides() && !frame.ResolveGuides(output, resolved),
              "Vulkan video and FG cannot borrow an unsubmitted estimate");
        guides.completion_value = 18;
        ++guides.dx12.source_sequence;
        Check(!frame.MatchedGuides(), "Vulkan video rejects another frame's guides");
        --guides.dx12.source_sequence;
        ++guides.dx12.source_generation;
        Check(!frame.MatchedGuides(), "Vulkan video rejects a stale generation");
        --guides.dx12.source_generation;
        guides.dx12.width = 3840;
        Check(!frame.MatchedGuides(), "Vulkan video matches the input grid independently of the display size");
        std::cout << "PASS Vulkan FG native and relative depth policy, matching guides and resource states" << std::endl;
        std::cout << "PASS Vulkan video routing, queue reservation and guide identity" << std::endl;
      }
      constexpr uint64_t use_id = 0xFFFFFFFFFFFFFFF0ull;
      constexpr uint64_t second_use_id = 0xFFFFFFFFFFFFFFF1ull;
      auto* const recording_a = reinterpret_cast<reshade::api::command_list*>(uintptr_t{0xC010});
      auto* const recording_b = reinterpret_cast<reshade::api::command_list*>(uintptr_t{0xC020});

      Check(native::vk::RecordedUseComplete(use_id), "unrecorded Vulkan use is retired");
      native::vk::TrackRecordedUse(recording_a, use_id);
      native::vk::TrackRecordedUse(recording_a, use_id);
      native::vk::TrackRecordedUse(recording_b, use_id);
      native::vk::TrackRecordedUse(recording_a, second_use_id);
      Check(!native::vk::RecordedUseComplete(use_id),
          "multiple Vulkan command-buffer recordings retain their shared resource use");

      native::vk::ForgetRecordedUses(recording_a);
      Check(!native::vk::RecordedUseComplete(use_id) && native::vk::RecordedUseComplete(second_use_id),
          "resetting one Vulkan recording retires only uses exclusive to that recording");
      native::vk::ForgetRecordedUses(recording_b);
      native::vk::ForgetRecordedUses(recording_b);
      Check(native::vk::RecordedUseComplete(use_id),
          "shared Vulkan use retires after every recording is reset or freed");
      struct LifetimeDevice final : nr::test::vk::DeviceApiStubs {
        uint64_t get_native() const override { return 0xC000; }
        reshade::api::device_api get_api() const override {
          return reshade::api::device_api::vulkan;
        }
        void destroy_resource(reshade::api::resource) override {
          ++destroyed_images;
        }
        void destroy_resource_view(reshade::api::resource_view) override {
          ++destroyed_views;
        }
        uint32_t destroyed_images = 0;
        uint32_t destroyed_views = 0;
      } device;
      struct LifetimeList final : nr::test::vk::CommandListApiStubs {
        reshade::api::device* device = nullptr;
        uint64_t identity = 0;
        uint64_t private_data = 0;
        uint64_t get_native() const override { return identity; }
        reshade::api::device* get_device() override { return device; }
        void get_private_data(const uint8_t[16], uint64_t* data) const override {
          *data = private_data;
        }
        void set_private_data(const uint8_t[16], uint64_t data) override {
          private_data = data;
        }
      };
      LifetimeList first_list;
      first_list.device = &device;
      first_list.identity = 0xC101;
      LifetimeList second_list;
      second_list.device = &device;
      second_list.identity = 0xC102;
      static VkResult reset_result = static_cast<VkResult>(0);
      static NVSDK_NGX_Result source_result = NVSDK_NGX_Result_Success;
      static uint32_t model_releases = 0;
      native::hooks_enabled = false;
      native::workset_free_policy = 0;
      native::vk::real_begin_command_buffer =
          +[](VkCommandBuffer, const VkCommandBufferBeginInfo*) -> VkResult {
        return reset_result;
      };
      native::vk::real_reset_command_buffer =
          +[](VkCommandBuffer, VkFlags) -> VkResult { return reset_result; };
      native::vk::slot_real[0].release = reinterpret_cast<void*>(
          +[](NVSDK_NGX_Handle*) { return source_result; });
      native::vk::runtime.release = +[](NVSDK_NGX_Handle*) {
        ++model_releases;
        return NVSDK_NGX_Result_Success;
      };
      const auto* source =
          reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{0xC201});
      const auto* model =
          reinterpret_cast<NVSDK_NGX_Handle*>(uintptr_t{0xC301});
      auto& feature = native::vk::features[source];
      feature.device = &device;
      feature.id = native::kFeatureDlss;
      feature.slots[0].handle = const_cast<NVSDK_NGX_Handle*>(model);
      Check(NVSDK_NGX_SUCCEED(
                renodx::addons::dlss5::bridge::AllocateOwnedParameters(
                    &feature.slots[0].parameters)),
            "source lifetime uses a real owned parameter block");
      auto* const parameters = feature.slots[0].parameters;
      feature.nr_use[0] = use_id;
      native::vk::live_nr_features.fetch_add(1, std::memory_order_relaxed);
      feature.worksets.push_back({});
      feature.worksets.back().images[0] = {11};
      feature.worksets.back().views[0] = {21};
      feature.worksets.back().use_id = use_id;
      auto& history = feature.look_history[0];
      history.buffers[0] = {.image = {31}, .view = {41}, .tags = {32}, .tag_view = {42}};
      history.buffers[1] = {.image = {33}, .view = {43}, .tags = {34}, .tag_view = {44}};
      auto look_recording = std::make_shared<native::vk::GuideSubmitProof>();
      history.uses.push_back(look_recording);
      native::vk::OnResetCommandList(&first_list);
      native::vk::OnResetCommandList(&second_list);
      native::vk::scale_samples[0] = {.recorded = true, .recording = &first_list};
      native::vk::scale_samples[1] = {.recorded = true, .recording = &second_list};
      native::vk::TrackRecordedUse(&first_list, use_id);
      native::vk::guide_submissions.Register(reinterpret_cast<VkCommandBuffer>(second_list.identity), look_recording);
      source_result = NVSDK_NGX_Result_FAIL_InvalidParameter;
      Check(native::vk::HookedRelease<0>(
                const_cast<NVSDK_NGX_Handle*>(source))
                    == source_result
                && native::vk::features.contains(source) && native::vk::released_features.empty() && feature.slots[0].handle == model && feature.slots[0].parameters == parameters,
            "a failed game source Release leaves its active model and "
            "parameters untouched");
      source_result = NVSDK_NGX_Result_Success;
      Check(native::vk::HookedRelease<0>(
                const_cast<NVSDK_NGX_Handle*>(source))
                    == source_result
                && !native::vk::features.contains(source) && native::vk::released_features.size() == 1 && native::vk::released_features.front().slots[0].handle == model && native::vk::released_features.front().slots[0].parameters == parameters && model_releases == 0 && device.destroyed_images == 0,
            "successful source Release stops admission without releasing "
            "replayable NR objects");
      native::vk::features[source].id = native::kFeatureDlssd;
      native::vk::features[source].device = &device;
      native::vk::OnResetCommandList(&first_list);
      Check(!native::vk::RecordedUseComplete(use_id),
            "a ReShade pre-Begin notification is not successful native reset");
      reset_result = static_cast<VkResult>(-1);
      Check(native::vk::HookedBeginCommandBuffer(
                reinterpret_cast<VkCommandBuffer>(first_list.identity),
                nullptr)
                    == reset_result
                && native::vk::HookedResetCommandBuffer(
                       reinterpret_cast<VkCommandBuffer>(first_list.identity),
                       0)
                       == reset_result
                && !native::vk::scale_samples[0].retired && !native::vk::scale_samples[1].retired
                && !native::vk::RecordedUseComplete(use_id) && native::vk::released_features.size() == 1 && model_releases == 0,
            "failed native Begin and Reset do not close the old recording or "
            "free the source");
      reset_result = static_cast<VkResult>(0);
      Check(native::vk::HookedBeginCommandBuffer(
                reinterpret_cast<VkCommandBuffer>(first_list.identity),
                nullptr)
                    == reset_result
                && native::vk::RecordedUseComplete(use_id) && !look_recording->recording_ended.load()
                && native::vk::scale_samples[0].retired && !native::vk::scale_samples[1].retired
                && native::vk::released_features.size() == 1 && model_releases == 0 && device.destroyed_images == 0
                && first_list.private_data != 0 && second_list.private_data == 0,
            "successful native Begin closes only its own old lifetime");
      Check(native::vk::HookedResetCommandBuffer(
                reinterpret_cast<VkCommandBuffer>(second_list.identity), 0)
                    == reset_result
                && look_recording->recording_ended.load() && native::vk::released_features.empty()
                && native::vk::scale_samples[1].retired
                && !native::vk::released_features_pending.load() && model_releases == 1
                && device.destroyed_images == 5 && device.destroyed_views == 5
                && native::vk::features.at(source).id == native::kFeatureDlssd,
            "the final successful native reset retires both Look payload and tag halves "
            "without another source callback or touching its replacement");
      native::vk::scale_samples[0] = {};
      native::vk::scale_samples[1] = {};
      native::vk::ForgetCommandList(&first_list);
      native::vk::ForgetCommandList(&second_list);
      Check(first_list.private_data == 0 && second_list.private_data == 0,
            "forgetting command lists also releases their real ReShade shadow data");
      native::vk::features.erase(source);
      std::cout << "VULKAN_SOURCE_RETIREMENT evidence=MOCK "
                   "failed_release=preserved pre_begin=unproven"
                   " failed_native_reset=retained "
                   "successful_native_reset=exact replacement=independent"
                   " no_followup_source_callback=drained\n";
      std::cout << "PASS Vulkan recorded-use ledger: duplicate references deduplicate; retirement waits for every recording" << std::endl;
      return 0;
    } catch (const std::exception& error) {
      std::cerr << "FAIL Vulkan recorded-use ledger: " << error.what() << std::endl;
      return 1;
    }
  }
  if (argc == 2 && std::strcmp(argv[1], "--control-mask-safety") == 0) return control_mask_gpu_cases::RunSafety(false);
  if (argc == 2 && std::strcmp(argv[1], "--control-mask-safety-hardware") == 0) return control_mask_gpu_cases::RunSafety(true);
  if (argc == 2 && std::strcmp(argv[1], "--control-mask-capture") == 0) return control_mask_capture_cases::Run();
  if (argc == 2 && std::strcmp(argv[1], "--control-mask") == 0) return control_mask_gpu_cases::Run();
  if (argc == 2 && std::strcmp(argv[1], "--gpu-pass-diagnostics") == 0) return gpu_timer_cases::Run();
  if (argc == 2 && std::strcmp(argv[1], "--native-frame-identity") == 0) {
    try {
      reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
      native::experimental_native_prefg_resolution.store(true);
      const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF001});
      native::created_feature_ids[handle] = NVSDK_NGX_Feature_FrameGeneration;
      renodx::addons::dlss5::bridge::OwnedParameters parameters;
      for (uint32_t sample = 0; sample < 4; ++sample) {
        if (sample != 0) std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        parameters.Reset();
        if (sample == 1) parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 42ull);
        if (sample == 2) parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, reinterpret_cast<void*>(uintptr_t{1}));
        const auto before = captured_logs.size();
        bool replaced = true;
        Check(native::RunNativePreFg(nullptr, &parameters, handle, &replaced) == nullptr && !replaced,
            "CPU identity observation never records an FG input");
        Check(captured_logs.size() == before + 1, "changed bounded identity observation logged");
        const auto& line = captured_logs.back().second;
        if (sample == 0) {
          Check(line.find("frame_id_class=unreadable_absence_or_type_unproven") != std::string::npos,
              "getter failure is not asserted to be a definitely absent key");
        } else if (sample == 1) {
          Check(line.find("frame_id_class=uint64_readable_semantics_unverified") != std::string::npos
              && line.find("ull=[result=0x1 value=42]") != std::string::npos,
              "a readable integer is not automatically a valid real-frame identity");
        } else if (sample == 2) {
          Check(line.find("frame_id_class=alternate_getter_readable_semantics_unverified") != std::string::npos
              && line.find("voidp=[result=0x1 nonnull=1]") != std::string::npos,
              "alternate readable types never replace the documented uint64 contract");
        } else {
          Check(line.find("identity_probe=") == std::string::npos, "typed probe budget stops after three observations");
        }
      }
      native::experimental_native_prefg_resolution.store(false);
      const auto before = captured_logs.size();
      bool replaced = true;
      native::RunNativePreFg(nullptr, &parameters, handle, &replaced);
      Check(!replaced && captured_logs.size() == before, "disabled identity diagnostic is inert");
      std::cout << "PASS native-frame-identity CPU only; no GPU, model, hook installation or frame identity invented\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << error.what() << '\n';
      return 1;
    }
  }
  if (argc == 2 && std::strcmp(argv[1], "--native-prefg-resolution") == 0) return native_prefg_resolution_cases::Run(false);
  if (argc == 2 && std::strcmp(argv[1], "--native-prefg-resolution-hardware") == 0) return native_prefg_resolution_cases::Run(true);
  if (argc == 2 && std::strcmp(argv[1], "--present-stage-resolution") == 0) return present_stage_resolution_cases::Run(false);
  if (argc == 2 && std::strcmp(argv[1], "--present-stage-resolution-hardware") == 0) return present_stage_resolution_cases::Run(true);
  if (argc == 2 && std::strcmp(argv[1], "--hdr-brightness-protection") == 0) return present_stage_resolution_cases::Run(false, true);
  if (argc == 2 && std::strcmp(argv[1], "--hdr-brightness-protection-hardware") == 0) return present_stage_resolution_cases::Run(true, true);
  if (argc == 2 && std::strcmp(argv[1], "--render-stage-resolution") == 0) return same_stage_resolution_cases::Run(false, false, true);
  if (argc == 2 && std::strcmp(argv[1], "--render-stage-resolution-hardware") == 0) return same_stage_resolution_cases::Run(true, false, true);
  if (argc == 2 && std::strcmp(argv[1], "--same-stage-model-pair") == 0) return same_stage_resolution_cases::Run(true, true);
  if (argc == 2 && std::strcmp(argv[1], "--same-stage-mixed-pair") == 0) return stage_execution_cases::Run(false, true, true);
  if (argc == 2 && std::strcmp(argv[1], "--same-stage-resolution") == 0) return same_stage_resolution_cases::Run(false);
  if (argc == 2 && std::strcmp(argv[1], "--same-stage-resolution-hardware") == 0) return same_stage_resolution_cases::Run(true);
  if (argc == 2 && std::strcmp(argv[1], "--source-lifecycle") == 0) return feature_switch_cases::RunLifecycleBoundaries();
  if (argc == 2 && std::strcmp(argv[1], "--feature-switch") == 0) return feature_switch_cases::Run(false);
  if (argc == 2 && std::strcmp(argv[1], "--feature-switch-hardware") == 0) return feature_switch_cases::Run(true);
  if (argc == 2 && std::strcmp(argv[1], "--present-chain") == 0) return present_chain_cases::Run(false);
  if (argc == 2 && std::strcmp(argv[1], "--present-chain-hardware") == 0) return present_chain_cases::Run(true);
  if (argc == 2 && std::strcmp(argv[1], "--present-chain-scrgb") == 0) return present_chain_cases::Run(false, DXGI_FORMAT_R16G16B16A16_FLOAT);
  if (argc == 2 && std::strcmp(argv[1], "--present-chain-hdr10") == 0) return present_chain_cases::Run(false, DXGI_FORMAT_R10G10B10A2_UNORM);
  if (argc == 2 && std::strcmp(argv[1], "--f5-mixed") == 0) {
    try {
      namespace addon = renodx::addons::dlss5;
      namespace shot = addon::screenshot;
      using addon::stage_plan::Reason;
      using addon::stage_plan::Stage;
      native::enabled.store(true);
      shot::source_mode.store(1);
      native::hook_point.store(native::kHookRender);
      native::stack_passes.store(2);
      native::pass_stage[0].store(2);
      const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{1});
      for (const bool dx11 : {false, true}) {
        native::d3d11_present_seen.store(dx11);
        native::d3d12_present_seen.store(!dx11);
        native::dx11_route.store(native::kDx11RouteNative);
        Check(shot::RequestCapture(), "arm mixed final request before source Evaluate");
        const auto requested = native::RequestedStagePlan(false);
        Check(requested.valid && requested.mixed && requested.reason == Reason::NONE,
              "F5 does not masquerade as FG ownership in the pure planner");
        Check(shot::WantsFinalPresent(), "pure planning leaves the capture request untouched");
        {
          const addon::EvaluateChainScope chain;
          const auto plan = native::EvaluationStagePlan(handle);
          Check(plan.valid && plan.At(Stage::RENDER).count == 1 && plan.At(Stage::UPSCALED).count == 1,
                "rejecting F5 preserves both mixed execution groups");
          Check(!shot::IsArmed() && !shot::HasPending(), "mixed request fails before any capture allocation");
          Check(std::strcmp(shot::internal::finished.outcome, "unsupported_present") == 0,
                "mixed capture has an explicit failure outcome");
          Check(native::PreSrTakes(handle) && !native::PresentTakesEvaluate(),
                "mixed source retains Render and Upscaled routing after capture rejection");
          addon::evaluate_chain.render_attempted = true;
          addon::evaluate_chain.render_complete = true;
          const auto generation = addon::evaluate_chain.configuration_generation;
          Check(shot::RequestCapture(), "arm request while real SR is in progress");
          const auto resumed = native::EvaluationStagePlan(handle);
          Check(!shot::IsArmed() && resumed.valid && resumed.requested == plan.requested
                    && resumed.effective == plan.effective && resumed.group_count == plan.group_count
                    && addon::evaluate_chain.render_complete && addon::evaluate_chain.render_attempted
                    && addon::evaluate_chain.configuration_generation == generation,
                "cached plan rejects an SR-time request without losing predecessor completion");
          Check(!native::PresentTakesEvaluate(), "SR-time request cannot redirect Upscaled to Present");
        }
        Check(shot::RequestCapture(), "arm mixed request without another Evaluate");
        native::RunPresentPath(nullptr, nullptr);
        Check(!shot::IsArmed() && !shot::HasPending()
                  && std::strcmp(shot::internal::finished.outcome, "unsupported_present") == 0,
              "Present rejects mixed capture before queue or swapchain admission");
        const auto logs = captured_logs.size();
        native::RunPresentPath(nullptr, nullptr);
        native::EvaluationStagePlan(handle);
        Check(captured_logs.size() == logs, "rejected request does not log again on later frames");
        native::auto_fg_fallback_active.store(true);
        Check(!native::RequestedStagePlan(false).valid
                  && native::RequestedStagePlan(false).reason == Reason::FG_OWNS_INPUT,
              "real automatic FG ownership still rejects mixed chains");
        native::auto_fg_fallback_active.store(false);
        addon::fg::xefg::internal::requested.store(+[]() noexcept { return true; });
        addon::fg::xefg::internal::owns_stream.store(true);
        Check(native::RequestedStagePlan(false).reason == Reason::FG_OWNS_INPUT,
              "XeFG stream ownership still rejects mixed chains");
        Check(shot::RequestCapture(), "arm capture while XeFG owns input");
        native::EvaluationStagePlan(handle);
        Check(!shot::IsArmed() && addon::fg::xefg::OwnsStream(),
              "capture rejection cannot release the XeFG owner");
        addon::fg::xefg::internal::owns_stream.store(false);
        addon::fg::xefg::internal::requested.store(nullptr);
      }
      for (const uint32_t hook : {native::kHookRender, native::kHookUpscaled, native::kHookPresent}) {
        native::hook_point.store(hook);
        native::pass_stage[0].store(0);
        Check(shot::RequestCapture(), "arm legacy single-stage capture");
        Check(native::EvaluationStagePlan(handle).valid && shot::WantsFinalPresent(),
              "single-stage Final Present capture stays armed");
        native::RunPresentPath(nullptr, nullptr);
        Check(shot::WantsFinalPresent() && native::PresentTakesEvaluate(),
              "single-stage capture retains temporary Present routing");
        shot::Disarm();
      }
      native::hook_point.store(native::kHookRender);
      native::pass_stage[0].store(2);
      shot::source_mode.store(2);
      Check(shot::RequestCapture(), "arm mixed evaluated-buffer diagnostic");
      Check(native::EvaluationStagePlan(handle).valid && shot::WantsEvaluatedBuffer(),
            "mixed model-buffer diagnostic stays armed");
      native::RunPresentPath(nullptr, nullptr);
      Check(shot::WantsEvaluatedBuffer(), "Present leaves evaluated-buffer diagnostic untouched");
      shot::Disarm();
      native::telemetry_seconds.store(1);
      native::EmitTelemetry(1);
      native::telemetry_pacing.Add(0.1);
      native::telemetry_pacing.Add(0.6);
      native::telemetry_pacing.Add(0.6);
      native::EmitTelemetry(1'000'000'001, true);
      Check(native::last_telemetry_line.find(" p50=0.75 p99=0.75 max=0.60 p95=0.75] nr[") != std::string::npos
                && native::last_telemetry_line.find("] frame_hist[bin_ms=0.25 bins=0:1,2:2] stage_plan[") != std::string::npos,
            "telemetry appends P95 and sparse bins while preserving existing field order");
      std::cout << "PASS F5 mixed request policy: DX11/DX12, cached SR return, no Evaluate, single-stage and model diagnostic; no GPU execution\n";
      return 0;
    } catch (const std::exception& error) {
      std::cerr << "FAIL F5 mixed request policy: " << error.what() << '\n';
      return 1;
    }
  }
  if (argc == 2 && std::strcmp(argv[1], "--stage-chain") == 0) return stage_execution_cases::Run();
  if (argc == 2 && std::strcmp(argv[1], "--stage-resolution") == 0) return stage_execution_cases::Run(true);
  if (argc == 2 && std::strcmp(argv[1], "--foveated-stage-resolution") == 0) return stage_execution_cases::RunFoveatedStage();
  if (argc == 2 && std::strcmp(argv[1], "--foveated-stage-hdr-relative") == 0) {
    return stage_execution_cases::RunFoveatedStage(stage_execution_cases::FoveatedTestColor::RELATIVE_V6);
  }
  if (argc == 2 && std::strcmp(argv[1], "--foveated-stage-hdr-scrgb") == 0) {
    return stage_execution_cases::RunFoveatedStage(stage_execution_cases::FoveatedTestColor::SCRGB_V6);
  }
  if (argc == 2 && std::strcmp(argv[1], "--foveated-stage-hdr10") == 0) {
    return stage_execution_cases::RunFoveatedStage(stage_execution_cases::FoveatedTestColor::PQ_V6);
  }
  if (argc == 2 && std::strcmp(argv[1], "--stage-resolution-hardware") == 0) return stage_execution_cases::Run(true, true);
  if (argc == 2 && std::strcmp(argv[1], "--native-required-menu") == 0) return RunNativeRequiredMenuTest();
  if (argc == 2 && std::strcmp(argv[1], "--native-owner-idle") == 0) return RunNativeOwnerIdleTest();
  if (argc == 2 && std::strcmp(argv[1], "--native-options-resume") == 0) return RunNativeOptionsResumeTest();
  if (argc == 2 && std::strcmp(argv[1], "--native-options-delayed") == 0) {
    return run_edit_reuse_case([] { return RunNativeOptionsResumeTest(true); });
  }
  if (argc == 2 && std::strcmp(argv[1], "--native-guide-contract") == 0) return RunNativeGuideContractTest();
  if (argc == 2 && std::strcmp(argv[1], "--present-guide-models") == 0) return RunPresentGuideModelsTest();
  if (argc == 2 && std::strcmp(argv[1], "--present-guide-models-legacy-private") == 0) {
    return RunPresentGuideModelsTest(false, nullptr, false, false, false, false, true);
  }
  if (argc == 2 && std::strcmp(argv[1], "--xefg-present-handoff") == 0) {
    return run_edit_reuse_case([] { return RunPresentGuideModelsTest(false, nullptr, true); });
  }
  if (argc == 2 && std::strcmp(argv[1], "--xefg-ordinary-receipt-first-signal") == 0) {
    return run_edit_reuse_case([] { return RunPresentGuideModelsTest(false, nullptr, true, true); });
  }
  if (argc == 2 && std::strcmp(argv[1], "--native-present-decision") == 0) {
    return run_edit_reuse_case(RunNativePresentDecisionTest);
  }
  const bool video_only = argc == 2 && std::strcmp(argv[1], "--video-sr") == 0;
  const bool trace_metadata_only = argc == 2 && std::strcmp(argv[1], "--trace-metadata") == 0;
  const bool hardware = argc == 2 && std::strcmp(argv[1], "--native-full-hardware") == 0;
  const bool software = argc == 2 && std::strcmp(argv[1], "--native-full") == 0;
  if (argc != 1 && !trace_metadata_only && !video_only && !hardware && !software) {
    std::cerr << "FAIL unavailable or unrecognized FG test case: " << argv[1] << '\n';
    return 1;
  }
  try {
    {
      const uint8_t bgra[] = {17, 32, 255, 128};
      float rgba[4]{};
      namespace capture = renodx::addons::dlss5::screenshot::internal;
      Check(capture::DiagnosticPixelBytes(DXGI_FORMAT_B8G8R8A8_TYPELESS) == 4
                && capture::DecodeDiagnosticRow(bgra, 1, DXGI_FORMAT_B8G8R8A8_TYPELESS, rgba),
            "native typeless BGRA UI readback supported");
      Check(rgba[0] == 1.f && rgba[1] == 32.f / 255.f && rgba[2] == 17.f / 255.f
                && rgba[3] == 128.f / 255.f, "native typeless UI stored codes and alpha preserved");

      const uint16_t half_motion[] = {0x3e00, 0xc100, 0x0000, 0x8000, 0x7e00, 0xfe00};
      float decoded[12]{};
      Check(capture::DiagnosticPixelBytes(DXGI_FORMAT_R16G16_FLOAT) == 4
                && capture::DecodeDiagnosticRow(reinterpret_cast<const uint8_t*>(half_motion), 3,
                                                DXGI_FORMAT_R16G16_FLOAT, decoded),
            "native half RG motion readback supported");
      Check(decoded[0] == 1.5f && decoded[1] == -2.5f
                && decoded[4] == 0.f && !std::signbit(decoded[4])
                && decoded[5] == 0.f && std::signbit(decoded[5])
                && std::isnan(decoded[8]) && std::isnan(decoded[9]),
            "native half RG preserves signed values, zero and NaN");
      for (size_t pixel = 0; pixel < 3; ++pixel) {
        Check(decoded[pixel * 4 + 2] == 0.f && decoded[pixel * 4 + 3] == 1.f,
              "native half RG pads blue zero and alpha one");
      }

      const float motion[] = {1.5f, -2.5f, 0.f, -0.f,
                              std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::quiet_NaN()};
      Check(capture::DiagnosticPixelBytes(DXGI_FORMAT_R32G32_FLOAT) == 8
                && capture::DecodeDiagnosticRow(reinterpret_cast<const uint8_t*>(motion), 3,
                                                DXGI_FORMAT_R32G32_FLOAT, decoded),
            "native float RG motion readback supported");
      for (size_t pixel = 0; pixel < 3; ++pixel) {
        Check(std::memcmp(decoded + pixel * 4, motion + pixel * 2, sizeof(float) * 2) == 0
                  && decoded[pixel * 4 + 2] == 0.f && decoded[pixel * 4 + 3] == 1.f,
              "native float RG preserves value, signed zero and NaN bits with padding");
      }

      const float depth[] = {0.25f, -2.5f, 0.f, -0.f, std::numeric_limits<float>::quiet_NaN()};
      float decoded_depth[20]{};
      for (const auto format : {DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT}) {
        Check(capture::DiagnosticPixelBytes(format) == 4
                  && capture::DecodeDiagnosticRow(reinterpret_cast<const uint8_t*>(depth), 5, format, decoded_depth),
              "native typeless and D32 float depth readback supported");
        for (size_t pixel = 0; pixel < 5; ++pixel) {
          Check(std::memcmp(decoded_depth + pixel * 4, depth + pixel, sizeof(float)) == 0
                    && decoded_depth[pixel * 4 + 1] == 0.f && decoded_depth[pixel * 4 + 2] == 0.f
                    && decoded_depth[pixel * 4 + 3] == 1.f,
                "native depth preserves float bits without color transform");
        }
      }
    }
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    const bool debug_available = SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
    if (debug_available) debug->EnableDebugLayer();
    std::cout << "D3D12 debug layer: " << (debug_available ? "enabled" : "unavailable") << '\n';
    Gpu gpu(hardware);
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    if (debug_available) Check(SUCCEEDED(gpu.device.As(&info)), "debug info queue");
    if (video_only) {
      video_color_cases::Run(&gpu);
      video_color_cases::CheckDelivery(&gpu);
      if (info) {
        for (UINT64 i = 0; i < info->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
          SIZE_T size = 0;
          info->GetMessage(i, nullptr, &size);
          std::vector<uint8_t> bytes(size);
          auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
          Check(SUCCEEDED(info->GetMessage(i, message, &size)), "read VSR debug layer message");
          if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) throw std::runtime_error(message->pDescription);
        }
      }
      std::cout << "PASS NVIDIA VSR color and delivery evidence=WARP+MOCK\n";
      return 0;
    }
    // ID3D12GraphicsCommandList::ResourceBarrier, SDK vtable slot 26.
    real_barrier = reinterpret_cast<BarrierFn>((*reinterpret_cast<void***>(gpu.list.Get()))[26]);
    real_copy = reinterpret_cast<CopyFn>((*reinterpret_cast<void***>(gpu.list.Get()))[16]);
    Check(DetourTransactionBegin() == NO_ERROR, "barrier observer transaction");
    Check(DetourUpdateThread(GetCurrentThread()) == NO_ERROR, "barrier observer thread");
    Check(DetourAttach(reinterpret_cast<PVOID*>(&real_barrier), reinterpret_cast<PVOID>(ObserveBarriers)) == NO_ERROR,
          "barrier observer attach");
    Check(DetourAttach(reinterpret_cast<PVOID*>(&real_copy), reinterpret_cast<PVOID>(ObserveCopies)) == NO_ERROR,
          "copy observer attach");
    Check(DetourTransactionCommit() == NO_ERROR, "barrier observer commit");
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::hook_point.store(native::kHookPresent);
    native::present_pre_fg.store(1);
    native::present_guides.store(native::kPresentGuidesNever);
    native::stack_passes.store(1);
    native::codec_mode.store(0);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    // Adopt a model provider through the existing NGX ABI, using production
    // owned parameters. No Record, writeback, restoration or tracker substitute.
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = CreateModel;
    native::direct_api.evaluate = EvaluateModel;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = renodx::addons::dlss5::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = renodx::addons::dlss5::bridge::DestroyOwnedParameters;
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "real queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "real list hooks");
    gpu.Submit();  // Hook-observed Reset seeds the real compute-state envelope.
    if (!trace_metadata_only) funnel_accounting_tests::Run(&gpu);

    {
      namespace trace = renodx::addons::dlss5::norm_trace;
      const auto make_trace_texture = [&] {
        const D3D12_RESOURCE_DESC desc{
            .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D, .Width = 1, .Height = 1,
            .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
            .SampleDesc = {1, 0}, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
        ComPtr<ID3D12Resource> texture;
        Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
                  &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture))),
              "trace texture fixture");
        auto upload = gpu.Buffer(256, D3D12_HEAP_TYPE_UPLOAD);
        float* pixels = nullptr;
        Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&pixels))), "trace upload");
        pixels[0] = 0.25f;
        pixels[1] = 0.125f;
        pixels[2] = pixels[3] = 0.f;
        upload->Unmap(0, nullptr);
        const D3D12_TEXTURE_COPY_LOCATION source{
            .pResource = upload.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {.Footprint = {.Format = desc.Format, .Width = 1, .Height = 1,
                                            .Depth = 1, .RowPitch = 256}}};
        const D3D12_TEXTURE_COPY_LOCATION destination{
            .pResource = texture.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        gpu.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        gpu.Transition(texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        gpu.uploads.push_back(upload);
        return texture;
      };
      auto scale = make_trace_texture();
      auto blocks = make_trace_texture();
      trace::Configure("normtrace-ring.csv");
      const auto before = trace::Published();
      for (uint32_t i = 0; i < trace::kSlots; ++i) {
        trace::Record(gpu.list.Get(), gpu.device.Get(), scale.Get(),
                      D3D12_RESOURCE_STATE_UNORDERED_ACCESS, blocks.Get(), 1, 1,
                      {.generation = i + 1, .time_ns = static_cast<int64_t>(i + 1) * 1000000,
                       .workset = 77});
      }
      trace::Poll(true);
      Check(trace::Published() == before, "trace must not publish a pending GPU batch");
      const auto dropped_before = trace::Dropped();
      trace::Record(gpu.list.Get(), gpu.device.Get(), scale.Get(),
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, blocks.Get(), 1, 1,
                    {.generation = 999, .time_ns = 999000000, .workset = 999});
      Check(trace::Dropped() == dropped_before + 1, "full trace ring skips the new sample");
      gpu.Submit();
      trace::Poll(true);
      std::cout << "Trace full-ring evidence: published=" << trace::Published() - before
                << " expected=" << trace::kSlots << '\n';
      Check(trace::Published() - before == trace::kSlots,
            "trace must drain a full ring after exact GPU completion");
      trace::Record(gpu.list.Get(), gpu.device.Get(), scale.Get(),
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, blocks.Get(), 1, 1,
                    {.generation = 17, .time_ns = 9007199254740993LL, .workset = 77,
                     .present_domain = renodx::addons::dlss5::present_restore_scope::Domain::PRE_FG_BACKBUFFER,
                     .chain_reset_epoch = 9007199254740995ULL, .last_model_pass_reset = true});
      gpu.Submit();
      trace::Poll(true);
      Check(trace::Published() - before == trace::kSlots + 1,
            "trace resumes after the full batch drains");
      trace::Poll(true);
      Check(trace::Published() - before == trace::kSlots + 1,
            "empty trace ring does not publish the completed batch twice");
      trace::ReleaseAll();
      std::cout << "PASS normalization trace drains full completed GPU ring\n";
      if (trace_metadata_only) {
        namespace edit = renodx::addons::dlss5::edit_trace;
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
        const D3D12_RESOURCE_DESC desc{
            .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = edit::kHistogramBytes,
            .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0},
            .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR, .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
        ComPtr<ID3D12Resource> histogram;
        Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
                  &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&histogram))),
              "edit histogram GPU fixture");
        auto upload = gpu.Buffer(edit::kHistogramBytes, D3D12_HEAP_TYPE_UPLOAD);
        uint32_t* words = nullptr;
        Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&words))), "edit histogram upload");
        std::fill(words, words + renodx::addons::dlss5::look::kTraceWords, 0u);
        words[64] = words[edit::kWordPixels] = 1;
        upload->Unmap(0, nullptr);
        gpu.list->CopyBufferRegion(histogram.Get(), 0, upload.Get(), 0, edit::kHistogramBytes);
        gpu.Transition(histogram.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        gpu.uploads.push_back(upload);
        edit::Configure("edittrace-ring.csv");
        const auto published = edit::Published();
        for (uint32_t i = 0; i < edit::kSlots; ++i) {
          edit::Record(gpu.list.Get(), gpu.device.Get(), histogram.Get(), blocks.Get(),
                       {.generation = i + 1, .time_ns = 9007199254740993LL + i,
                        .workset = 78, .pass = 1, .nr_width = 1, .nr_height = 1});
        }
        const auto oldest = edit::internal::slots[edit::internal::tail].meta.generation;
        const auto dropped = edit::Dropped();
        edit::Record(gpu.list.Get(), gpu.device.Get(), histogram.Get(), blocks.Get(),
                     {.generation = 999, .time_ns = 9007199254741993LL,
                      .workset = 999, .pass = 1, .nr_width = 1, .nr_height = 1});
        Check(edit::Dropped() == dropped + 1
                  && edit::internal::slots[edit::internal::tail].meta.generation == oldest,
              "full edit ring must preserve GPU-owned sample instead of overwriting it");
        edit::Poll(true);
        Check(edit::Published() == published, "edit trace cannot publish pending GPU work");
        gpu.Submit();
        edit::Poll(true);
        Check(edit::Published() == published + edit::kSlots, "full edit ring drains completed GPU batch");
        edit::Poll(true);
        Check(edit::Published() == published + edit::kSlots, "edit batch publishes only once");
        edit::ReleaseAll();
        std::ifstream csv("edittrace-ring.csv");
        std::string header, row, last;
        Check(static_cast<bool>(std::getline(csv, header)) && header.ends_with(",time_ns"), "edit CSV time column");
        while (std::getline(csv, row)) if (!row.empty()) last = row;
        Check(std::count(last.begin(), last.end(), ',') == 16
                  && last.ends_with("," + std::to_string(9007199254740993LL + edit::kSlots - 1)),
              "edit CSV exact absolute time after GPU completion");
        std::cout << "PASS edit trace full ring preserves pending copies and serializes exact time\n";
      }
    }

    if (trace_metadata_only) {
      std::ifstream csv("normtrace-ring.csv");
      std::string header, row, last_row;
      Check(static_cast<bool>(std::getline(csv, header)), "trace CSV header exists");
      Check(header.ends_with(
                ",time_ns,present_domain,chain_reset_epoch,last_model_pass_reset"),
            "trace CSV appends alignment fields");
      while (std::getline(csv, row)) if (!row.empty()) last_row = row;
      Check(std::count(last_row.begin(), last_row.end(), ',') == 18,
            "trace CSV field count matches header");
      Check(last_row.ends_with(
                ",9007199254740993,pre_fg_backbuffer,9007199254740995,1"),
            "trace CSV preserves exact nanoseconds, domain, reset epoch and actual reset");
      std::cout << "PASS GPU-completed trace serializes exact alignment metadata\n";
      return 0;
    }

    auto backbuffer = gpu.Texture();
    auto hudless = gpu.Texture();
    game_inputs[0] = backbuffer.Get();
    game_inputs[1] = hudless.Get();
    observed_states[backbuffer.Get()] = observed_states[hudless.Get()] = D3D12_RESOURCE_STATE_COMMON;
    const auto expect_native_inputs = [&](ID3D12Resource* bound_hudless) {
      for (auto* input : {backbuffer.Get(), hudless.Get(), bound_hudless}) {
        if (input == nullptr) continue;
        const auto state = observed_states.find(input);
        if (state == observed_states.end() || state->second != NATIVE_INPUT_STATE) {
          ++state_errors;
          std::cerr << "STATE ERROR FG boundary input=" << input << " expected=NPS(64) observed="
                    << (state == observed_states.end() ? -1 : static_cast<int>(state->second)) << '\n';
        }
      }
    };
    renodx::addons::dlss5::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
    auto& owner = native::present_streams[{}];
    owner.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    owner.backbuffer_width = owner.backbuffer_height = 8;
    owner.backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    owner.prefg_target_valid = true;
    owner.prefg_target.diagnostic.bypass_host_look = true;
    owner.prefg_target.ui_correction = false;
    owner.prefg_target.pass_transfer_strength[0] = 1.f;
    owner.prefg_target.pass_color_strength[0] = 1.f;

    const auto seed = [&] {
      gpu.Write(backbuffer.Get(), 64);
      gpu.Write(hudless.Get(), 96);
      gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    };
    const auto pixels = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES state) {
      const auto desc = resource->GetDesc();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      auto readback = gpu.Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
      gpu.Transition(resource, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      D3D12_TEXTURE_COPY_LOCATION from{.pResource = resource,
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
      D3D12_TEXTURE_COPY_LOCATION to{.pResource = readback.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
      gpu.Submit();
      uint8_t* mapped = nullptr;
      Check(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "native readback map");
      std::vector<uint8_t> result;
      for (uint32_t y = 0; y < 8; ++y) {
        const auto* row = mapped + footprint.Offset + y * footprint.Footprint.RowPitch;
        result.insert(result.end(), row, row + 32);
      }
      readback->Unmap(0, nullptr);
      return result;
    };

    seed();
    const auto submitted_before_warmup = native::native_fg_submitted_frames.load();
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == nullptr, "first model creation has no output");
    auto& stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&parameters)});
    Check(hudless_snapshot_copies == 0, "no HUDLess snapshot without a UI composition consumer");
    Check(stream.result == fg::Result::PREPARED && model_calls == 0, "warmup prepared without model evaluation");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == nullptr
              && native::native_fg_result.load() == fg::Result::PREPARED && model_calls == 0,
          "MFG during base-frame warmup waits for an application result without a false failure");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
    Check(native::native_fg_result.load() == fg::Result::PREPARED,
          "create-only warmup publishes PREPARED rather than NOT_SERVED");
    Check(native::native_fg_submitted_frames.load() == submitted_before_warmup
              && native::native_fg_marker.load() == nullptr && stream.native_serial == 0,
          "create-only warmup fabricates neither submitted frames nor a submission marker");
    {
      namespace ui = renodx::addons::dlss5::ui;
      const auto previous_owns = native::native_fg_owns.exchange(true);
      const auto previous_creates = native::intercepted_creates.exchange(1);
      const auto previous_present = native::d3d12_present_seen.exchange(true);
      const auto inputs = native::CollectFunnelInputs();
      const auto verdict = renodx::addons::dlss5::ComputeNrVerdict(inputs);
      const auto card = ui::ComputeStatusCard(
          native::CollectCardInputs(verdict, native::SteadyNowNs()));
      native::native_fg_owns.store(previous_owns);
      native::intercepted_creates.store(previous_creates);
      native::d3d12_present_seen.store(previous_present);
      Check(verdict.IsFgPreparing() && inputs.injected == 0 && inputs.submitted_ok == 0,
            "create-only warmup funnel reports preparation without submission proof");
      Check(card.tone == ui::CardTone::kIdle && card.glyph == ui::CardGlyph::kWaiting
                && !ui::ShowsOnHud(card),
            "create-only warmup card is neutral rather than a service failure");
    }
    std::vector<std::pair<renodx::addons::dlss5::FenceRef, uint64_t>> tokens;
    Check(submission::UseSubmissionTokens(stream.slots[0].color[0], &tokens)
              == submission::UseSubmission::kUnsubmitted,
          "PREPARED recording has no submission proof");
    Check(pixels(backbuffer.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 64),
          "warmup leaves game backbuffer intact after actual execution");
    Check(pixels(hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 96),
          "warmup leaves game HUDLess intact");
    std::cout << "PASS PREPARED is not SUBMITTED; real execute/readback preserves warmup inputs\n";

    // The HUDLess feature matures first; the next application frame creates
    // the backbuffer feature. Neither warmup is allowed to commit one side.
    native::RunNativePreFg(gpu.list.Get(), &parameters);
    gpu.Submit();
    fail_call = model_calls + 2;
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == nullptr, "second role model fails");
    Check(model_calls == fail_call, "failure occurs after successful HUDLess evaluation");
    Check(stream.result == fg::Result::FAILED && native::native_fg_result.load() == fg::Result::FAILED,
          "actual model failure publishes FAILED rather than preparation or NOT_SERVED");
    Check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
          "partial failure keeps original HUDLess binding");
    Check(pixels(backbuffer.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 64),
          "partial failure does not commit backbuffer pixels");
    Check(pixels(hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 96),
          "partial failure does not commit successful side pixels");
    std::cout << "PASS partial model failure preserves both game surfaces and HUDLess binding\n";

    fail_call = 0;
    ID3D12Resource* original = nullptr;
    for (uint32_t frame = 0; frame < 4 && original == nullptr; ++frame) {
      original = native::RunNativePreFg(gpu.list.Get(), &parameters);
      if (original == nullptr) gpu.Submit();
    }
    Check(original == hudless.Get(), "mature native transaction succeeds");
    // Ownership normally comes from the NGX dispatch. Keep the real native
    // recording/queue hooks as the only source of PREPARED/SUBMITTED here.
    native::native_fg_owns.store(true);
    native::intercepted_creates.store(1);
    native::d3d12_present_seen.store(true);
    native::emitted_any_verdict.store(false);
    const auto submit_native = [&] {
      // Gpu::Submit also reserves synthetic host proofs before Execute.
      // This lane lets the installed production queue hook own all proofs.
      Check(SUCCEEDED(gpu.list->Close()), "native close");
      ID3D12CommandList* lists[]{gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(1, lists);
      Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "native signal");
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "native completion event");
      const auto hr = gpu.fence->SetEventOnCompletion(gpu.serial, event);
      const auto wait = (SUCCEEDED(hr) ? WaitForSingleObject(event, 10000) : WAIT_FAILED);
      CloseHandle(event);
      Check(wait == WAIT_OBJECT_0, "native bounded completion");
      Check(SUCCEEDED(gpu.allocator->Reset()), "native allocator reset");
      Check(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)), "native list reset");
      submission::PruneCompletedGenerations();
      gpu.uploads.clear();
    };
    const auto verdict_lines = [] {
      return std::count_if(captured_logs.begin(), captured_logs.end(), [](const auto& entry) {
        return entry.second.find("NR-VERDICT ") != std::string::npos;
      });
    };
    const auto check_preparing = [&] {
      const auto verdict = native::MaybeEmitNrVerdict();
      Check(verdict.state == renodx::addons::dlss5::NrState::kNotEngaged
                && std::strcmp(verdict.ReasonName(), "fg_preparing") == 0
                && verdict.injected == 0,
            "PREPARED cannot claim engagement or submitted work");
      const auto card = renodx::addons::dlss5::ui::ComputeStatusCard(
          {.verdict = verdict, .active_features = 1, .present = true});
      Check(card.tone == renodx::addons::dlss5::ui::CardTone::kIdle
                && card.glyph == renodx::addons::dlss5::ui::CardGlyph::kWaiting
                && std::strcmp(card.title, "Preparing Neural Rendering") == 0,
            "PREPARED must show neutral waiting-for-submission card");
    };
    captured_logs.clear();
    check_preparing();
    const auto pending_ui_verdict = renodx::addons::dlss5::ComputeNrVerdict(native::CollectFunnelInputs());
    Check(verdict_lines() == 1, "initial PREPARED verdict remains visible");
    Check(captured_logs.back().first == static_cast<int>(reshade::log::level::info),
          "PREPARED is informational, not a warning");
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
    submit_native();
    Check(native::native_fg_result.load() == fg::Result::SUBMITTED,
          "real queue execution is required for SUBMITTED");
    Check(native::MaybeEmitNrVerdict().state == renodx::addons::dlss5::NrState::kEngaged,
          "submission proof enables ENGAGED");
    {
      funnel_accounting_tests::Restore restore;
      restore.Atomic(&native::native_fg_owns);
      restore.Atomic(&native::synthetic_tick_active);
      restore.Atomic(&native::present_unpresented_evaluates);
      restore.Atomic(&native::present_unusable);
      restore.Atomic(&native::present_prefg_upscaled_active);
      restore.Atomic(&native::present_starved_fallbacks);
      restore.Atomic(&native::present_format_fallbacks);
      restore.Value(&native::present_inline_fallback_pending);
      restore.Value(&native::present_fallback_episode);
      restore.Value(&captured_logs);
      native::native_fg_owns.store(true);
      native::synthetic_tick_active.store(true);
      native::present_unpresented_evaluates.store(native::kPresentStarvedEvaluates);
      native::present_inline_fallback_pending = false;
      Check(native::PresentTakesEvaluate() && !native::present_inline_fallback_pending,
            "native FG ownership must keep starved SR evaluates out of Upscaled NR fallback");
      native::present_unusable.store(true);
      Check(native::PresentTakesEvaluate() && !native::present_inline_fallback_pending,
            "native FG ownership must not depend on final-Present backbuffer usability");
      native::present_unusable.store(false);
      native::native_fg_owns.store(false);
      Check(!native::PresentTakesEvaluate() && native::present_inline_fallback_pending,
            "ordinary starved final-Present integration retains its existing fallback");
      std::cout << "PASS native FG ownership prevents alternate Upscaled NR during Present starvation\n";
    }
    Check(verdict_lines() == 2 && captured_logs.back().second.find("state=ENGAGED") != std::string::npos,
          "first proven submission remains immediately visible before any interval snapshot");
    native::EmitNrVerdict("interval");
    Check(captured_logs.back().second.find("state=ENGAGED") != std::string::npos,
          "periodic snapshot reports current submission proof");
    const auto normal_lines = verdict_lines();
    unsigned ui_recording_samples = 0;
    bool ui_recording_active = true;
    model_ui_observer = [&] {
      namespace ui = renodx::addons::dlss5::ui;
      const auto fresh_verdict = renodx::addons::dlss5::ComputeNrVerdict(native::CollectFunnelInputs());
      Check(fresh_verdict.IsFgPreparing() && fresh_verdict.injected == 0,
            "fresh verdict during mature model recording is preparing, never transient fg_unserved");
      // The overlay reads its verdict before the queue submits, then builds
      // the card while the next model is recording on another game thread.
      const auto inputs = native::CollectCardInputs(pending_ui_verdict, native::SteadyNowNs());
      ui_recording_active &= inputs.fg_continuing_submission
          && ui::ComputeStatusCard(inputs).id == ui::CardId::kActive;
      ++ui_recording_samples;
    };
    for (uint32_t frame = 0; frame < 4; ++frame) {
      Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(), "next native recording");
      check_preparing();
      {
        namespace ui = renodx::addons::dlss5::ui;
        const auto verdict = renodx::addons::dlss5::ComputeNrVerdict(native::CollectFunnelInputs());
        const auto inputs = native::CollectCardInputs(verdict, native::SteadyNowNs());
        Check(inputs.fg_continuing_submission && ui::ComputeStatusCard(inputs).id == ui::CardId::kActive,
              "native production card stays active while the adjacent proven stream records");
        const auto concurrent = native::CollectCardInputs(
            verdict, native::native_fg_last_submission_ns.load() - 1);
        Check(concurrent.fg_continuing_submission
                  && ui::ComputeStatusCard(concurrent).id == ui::CardId::kActive,
              "a queue publication newer than the UI tick cannot flash a pending card");
        const auto stalled = native::CollectCardInputs(verdict, native::SteadyNowNs() + 2'000'000'000LL);
        Check(!stalled.fg_continuing_submission
                  && ui::ComputeStatusCard(stalled).id == ui::CardId::kFgPreparing,
              "native card expires continuity when the next recording never submits");
        const auto epoch = native::native_fg_display_epoch.fetch_add(1);
        const auto recreated = native::CollectCardInputs(verdict, native::SteadyNowNs());
        Check(!recreated.fg_continuing_submission
                  && ui::ComputeStatusCard(recreated).id == ui::CardId::kFgPreparing,
              "native card cannot carry service continuity across a history epoch");
        native::native_fg_display_epoch.store(epoch);
      }
      native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
      submit_native();
      Check(native::MaybeEmitNrVerdict().state == renodx::addons::dlss5::NrState::kEngaged,
            "each real submission engages");
    }
    model_ui_observer = {};
    Check(ui_recording_samples == 8, "Home samples cover both model roles during four real recordings");
    Check(ui_recording_active,
          "concurrent Home read during model recording must keep the proven service active");
    Check(verdict_lines() == normal_lines, "normal PREPARED/SUBMITTED cycles do not emit change lines");
    {
      funnel_accounting_tests::Restore restore;
      restore.Atomic(&native::present_gaps);
      restore.Atomic(&native::native_fg_owns);
      restore.Value(&native::card_observation.window);
      restore.Value(&native::card_observation.configuration);
      restore.Value(&native::card_observation.declines);
      restore.Value(&native::card_observation.declines_sampled_ns);
      restore.Value(&native::card_observation.last_decline_ns);
      restore.Value(&native::card_observation.last_decline);
      native::present_gaps.store(6864);
      const auto observed = native::CollectFunnelInputs();
      const auto inputs = native::CollectCardInputs(
          renodx::addons::dlss5::ComputeNrVerdict(observed), native::SteadyNowNs());
      Check(inputs.present_gaps == 0 && inputs.present_before_fg,
            "native pre-FG card must not report final-Present bypasses as unenhanced display gaps");
      Check(inputs.fg_submitted_frames.has_value() && *inputs.fg_submitted_frames >= 5
                && observed.injected == 1,
            "native card needs cumulative proven frame submissions, not the current 0/1 handoff");
      native::native_fg_owns.store(false);
      const auto ordinary_verdict = renodx::addons::dlss5::ComputeNrVerdict(native::CollectFunnelInputs());
      const auto observation_ns = native::SteadyNowNs();
      const auto baseline = native::CollectCardInputs(ordinary_verdict, observation_ns);
      Check(baseline.recent.has_value() && baseline.present_gaps == 0,
            "ordinary final-Present starts a recent baseline instead of reviving historical gaps");
      native::present_gaps.fetch_add(3);
      Check(native::CollectCardInputs(ordinary_verdict, observation_ns + 100'000'000LL).present_gaps == 3,
            "new ordinary final-Present gap evidence remains visible on its own route");
      Check(native::CollectCardInputs(ordinary_verdict,
                observation_ns + renodx::addons::dlss5::ui::RecentHealthWindow::kWindowNs + 200'000'000LL)
                .present_gaps == 0 && native::present_gaps.load() == 6867,
            "expired gaps leave the current card without deleting historical diagnostics");
      native::native_fg_owns.store(true);
    }
    // Drive the production card/HUD tick through a healthy cycle and a real
    // failure. A neutral recording must neither re-arm nor lose recovery.
    native::hud_pill.store(false);
    native::hud_toast_until_ns.store(0);
    auto hud_now = native::SteadyNowNs();
    {
      Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(),
            "initial toast regression starts during mature native recording");
      const auto recording_verdict = native::MaybeEmitNrVerdict();
      Check(recording_verdict.IsFgPreparing()
                && native::CollectCardInputs(recording_verdict, hud_now).fg_continuing_submission,
            "initial toast regression has a current-stream submission proof");
      native::MaybeEmitStatusCard(recording_verdict, hud_now);
      Check(native::hud_toast_until_ns.load() == 0,
            "ordinary first proven service updates status without an automatic success Toast");
      native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
      submit_native();
      native::hud_toast_until_ns.store(0);
    }
    auto hud_verdict = native::MaybeEmitNrVerdict();
    native::MaybeEmitStatusCard(hud_verdict, hud_now);
    const auto first_toast = native::hud_toast_until_ns.load();
    Check(first_toast == 0, "ordinary first engagement remains Toast-silent");
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(), "HUD pending recording");
    hud_verdict = native::MaybeEmitNrVerdict();
    native::MaybeEmitStatusCard(hud_verdict, ++hud_now);
    Check(!native::hud_pill.load() && native::hud_toast_until_ns.load() == first_toast,
          "preparing is neutral and does not restart the active toast");
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
    submit_native();
    hud_verdict = native::MaybeEmitNrVerdict();
    native::MaybeEmitStatusCard(hud_verdict, ++hud_now);
    Check(native::hud_toast_until_ns.load() == first_toast, "normal handoff does not repeat toast");
    auto hud_failure = hud_verdict;
    hud_failure.state = renodx::addons::dlss5::NrState::kNotEngaged;
    hud_failure.stage = renodx::addons::dlss5::FunnelStage::kInjected;
    hud_failure.reason = "fg_handoff_failed";
    native::MaybeEmitStatusCard(hud_failure, ++hud_now);
    Check(native::hud_pill.load(), "actual service failure remains visible on HUD");
    // Production invalidates continuity on a failed native handoff. The
    // following neutral preparation has no current-stream submission proof.
    native::native_fg_continuing_submission.store(false);
    auto hud_preparing = hud_failure;
    hud_preparing.reason = "fg_preparing";
    native::MaybeEmitStatusCard(hud_preparing, ++hud_now);
    Check(!native::hud_pill.load(), "preparation after failure is neutral");
    Check(native::hud_recovery_pending && native::hud_toast_until_ns.load() == first_toast,
          "a pending card cannot consume failure recovery before current submission");
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(),
          "failure recovery records a new native handoff before toasting");
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
    submit_native();
    hud_verdict = native::MaybeEmitNrVerdict();
    native::MaybeEmitStatusCard(hud_verdict, ++hud_now);
    Check(native::hud_toast_until_ns.load() == hud_now + native::kHudToastNs,
          "real failure recovery survives intermediate preparation and toasts once");
    std::cout << "PASS production HUD healthy handoff and failure/preparing/recovery toast lifecycle\n";
    {
      auto off_verdict = hud_verdict;
      off_verdict.state = renodx::addons::dlss5::NrState::kOff;
      native::MaybeEmitStatusCard(off_verdict, ++hud_now);
      Check(native::hud_toast_until_ns.load() == 0 && !native::hud_recovery_pending,
            "turning NR off clears the previous activation toast");
      native::native_fg_continuing_submission.store(false);
      native::MaybeEmitStatusCard(hud_preparing, ++hud_now);
      Check(native::hud_toast_until_ns.load() == 0 && !native::hud_pill.load(),
            "re-enabling NR before its first submission shows neither success nor a false warning");
      Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(),
            "NR re-enable toast records a fresh handoff");
      native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
      submit_native();
      Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(),
            "NR re-enable toast samples the following native recording");
      native::MaybeEmitStatusCard(native::MaybeEmitNrVerdict(), ++hud_now);
      Check(native::hud_toast_until_ns.load() == 0,
            "re-enabled service updates status silently after the separate operation feedback");
      native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
      submit_native();
      hud_verdict = native::MaybeEmitNrVerdict();
      std::cout << "PASS native activation toast at Present sampling and NR off/on\n";
    }
    {
      namespace ui = renodx::addons::dlss5::ui;
      native::hud_enabled.store(false);
      native::MaybeEmitStatusCard(hud_verdict, ++hud_now);
      Check(!native::hud_pill.load() && native::hud_toast_until_ns.load() == 0,
            "disabled status HUD clears the active green toast and arms no pill");
      Check(ui::ComputeStatusCard(native::CollectCardInputs(hud_verdict, hud_now)).tone
                == ui::CardTone::kGood,
            "disabled status HUD keeps the healthy Home card truthful");
      // A callback already queued before disabling must return without ImGui,
      // even with stale HUD work still armed. This host has no ImGui context.
      Check(!native::hud_overlay_open.load(), "HUD switch regression runs with Home closed");
      native::hud_pill.store(true);
      native::hud_toast_until_ns.store(native::SteadyNowNs() + native::kHudToastNs);
      native::OnHudOverlay(nullptr);
      native::MaybeEmitStatusCard(hud_failure, ++hud_now);
      Check(!native::hud_pill.load() && native::hud_toast_until_ns.load() == 0,
            "disabled status HUD arms neither failure pill nor green toast");
      const auto disabled_failure_card =
          ui::ComputeStatusCard(native::CollectCardInputs(hud_failure, hud_now));
      Check(ui::ShowsOnHud(disabled_failure_card),
            "disabled status HUD keeps the actual failed Home card warning-visible");
      native::OnHudOverlay(nullptr);

      native::hud_enabled.store(true);
      native::MaybeEmitStatusCard(hud_failure, ++hud_now);
      Check(native::hud_pill.load(),
            "re-enabled status HUD shows the actual service failure warning");
      Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(),
            "re-enabled status HUD recovery records real NR work");
      native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
      submit_native();
      hud_verdict = native::MaybeEmitNrVerdict();
      Check(hud_verdict.state == renodx::addons::dlss5::NrState::kEngaged,
            "re-enabled status HUD recovery has a real submitted verdict");
      native::MaybeEmitStatusCard(hud_verdict, ++hud_now);
      Check(!native::hud_pill.load()
                && native::hud_toast_until_ns.load() == hud_now + native::kHudToastNs,
            "re-enabled status HUD toasts again after real failure recovery");
      std::cout << "PASS status HUD enable switch suppresses all HUD output and permits recovery\n";
    }
    {
      namespace ui = renodx::addons::dlss5::ui;
      char active_detail[256];
      char pending_detail[256];
      const auto submitted_card = ui::ComputeStatusCard(
          {.verdict = hud_verdict, .active_features = 1, .present = true, .fg_submitted_frames = 1234});
      const auto pending_card = ui::ComputeStatusCard(
          {.verdict = hud_preparing, .active_features = 1, .present = true, .fg_submitted_frames = 1234});
      ui::FormatCardDetail(active_detail, sizeof(active_detail), submitted_card);
      ui::FormatCardDetail(pending_detail, sizeof(pending_detail), pending_card);
      Check(std::strcmp(active_detail, "1234 NR frames submitted before FG") == 0
                && std::strcmp(active_detail, pending_detail) == 0,
            "current 0/1 verdict cannot replace cumulative submissions or remove pending detail row");
      Check(pending_card.tone == ui::CardTone::kIdle && !ui::ShowsOnHud(pending_card),
            "historical submissions do not make current preparation successful");
      const auto continuing_card = ui::ComputeStatusCard(
          {.verdict = hud_preparing, .active_features = 1, .present = true,
              .fg_submitted_frames = 1234, .fg_continuing_submission = true});
      Check(continuing_card.id == submitted_card.id
                && continuing_card.tone == submitted_card.tone
                && std::strcmp(continuing_card.title, submitted_card.title) == 0
                && std::strcmp(continuing_card.body, submitted_card.body) == 0,
            "continuous recording must not flash a waiting card between submitted frames");
      const auto failed_card = ui::ComputeStatusCard(
          {.verdict = hud_failure, .starting = true, .fg_continuing_submission = true});
      Check(ui::ShowsOnHud(failed_card), "startup grace cannot hide explicit service failure");
      auto unserved_verdict = hud_failure;
      unserved_verdict.reason = "fg_unserved";
      Check(ui::ShowsOnHud(ui::ComputeStatusCard(
                {.verdict = unserved_verdict, .starting = true, .fg_continuing_submission = true})),
            "startup grace cannot hide final NOT_SERVED");
      auto off = hud_preparing;
      off.state = renodx::addons::dlss5::NrState::kOff;
      const auto off_card = ui::ComputeStatusCard(
          {.verdict = off, .fg_submitted_frames = 1234, .fg_continuing_submission = true});
      Check(off_card.id == ui::CardId::kOffByUser, "historical submissions cannot hide Off");
      Check(native::BuildSupportReport().find("fg_submitted=") != std::string::npos,
            "support report distinguishes real FG submissions from model evaluations");
      // The real XeFG Present fixture verifies per-output outcomes and counts.
      // A global phase without a registered owner must not affect this card.
      funnel_accounting_tests::Restore restore;
      restore.Atomic(&native::native_fg_owns);
      native::native_fg_owns.store(false);
      const auto ordinary = native::CollectCardInputs();
      xefg::Configure(nullptr, nullptr, nullptr, &Requested);
      xefg::internal::owns_stream.store(true);
      const auto submitted_count = xefg::SubmittedFrames();
      for (auto phase : {fg::Result::PREPARED, fg::Result::SUBMITTED, fg::Result::FAILED, fg::Result::NOT_SERVED}) {
        xefg::internal::result.store(phase);
        const auto inputs = native::CollectCardInputs();
        Check(inputs.verdict.injected == ordinary.verdict.injected
                  && inputs.verdict.reason == ordinary.verdict.reason
                  && !inputs.fg_submitted_frames.has_value()
                  && xefg::SubmittedFrames() == submitted_count,
              "XeFG global phase without a selected owner cannot affect the ordinary status or counts");
      }
      xefg::internal::owns_stream.store(false);
      xefg::Configure(nullptr, nullptr, nullptr, nullptr);
      std::cout << "PASS FG cumulative submission label, stable detail row, pending/failure/Off truth\n";
    }
    Check(std::none_of(captured_logs.begin(), captured_logs.end(), [](const auto& entry) {
      return entry.second.find("NR-VERDICT ") != std::string::npos
          && entry.first == static_cast<int>(reshade::log::level::warning);
    }), "normal handoff phases never emit warning verdicts");
    // Repeated reads of an unsubmitted recording must stay pending, even
    // after successful prior frames and a periodic snapshot.
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(), "pending recording");
    check_preparing();
    native::EmitNrVerdict("interval");
    Check(captured_logs.back().second.find("reason=fg_preparing") != std::string::npos,
          "periodic snapshot reports actual pending state");
    native::nr_enabled_since_ns = native::SteadyNowNs() - native::kVerdictSettleNs - 1;
    native::emitted_settled_verdict = false;
    check_preparing();
    Check(captured_logs.back().second.find("trigger=settled") != std::string::npos,
          "settled snapshot remains visible during pending recording");
    for (uint32_t poll = 0; poll < 4; ++poll) check_preparing();
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, false);
    auto before_failure = verdict_lines();
    auto failed = native::MaybeEmitNrVerdict();
    Check(std::strcmp(failed.ReasonName(), "fg_handoff_failed") == 0
              && failed.state == renodx::addons::dlss5::NrState::kNotEngaged
              && verdict_lines() == before_failure + 1
              && captured_logs.back().first == static_cast<int>(reshade::log::level::warning),
          "failed handoff is visible immediately as a warning");
    native::enabled.store(false);
    Check(native::MaybeEmitNrVerdict().state == renodx::addons::dlss5::NrState::kOff
              && verdict_lines() == before_failure + 2,
          "Off remains immediately visible");
    native::enabled.store(true);
    submit_native();
    const auto submitted_before_recovery_warmup = native::native_fg_submitted_frames.load();
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == nullptr, "failed stream restarts with warmup");
    Check(native::native_fg_result.load() == fg::Result::PREPARED
              && native::native_fg_submitted_frames.load() == submitted_before_recovery_warmup,
          "re-enable warmup is preparation without a new native submission");
    Check(native::MaybeEmitNrVerdict().IsFgPreparing()
              && verdict_lines() == before_failure + 3,
          "re-enable recovery waits neutrally for its own first submission");
    Check(native::RunNativePreFg(nullptr, &parameters) == nullptr
              && native::native_fg_result.load() == fg::Result::NOT_SERVED,
          "an actual rejected recording remains NOT_SERVED during recovery");
    auto unserved = native::MaybeEmitNrVerdict();
    Check(std::strcmp(unserved.ReasonName(), "fg_unserved") == 0
              && unserved.state == renodx::addons::dlss5::NrState::kNotEngaged
              && verdict_lines() == before_failure + 4,
          "NOT_SERVED remains immediately visible after earlier submissions");
    submit_native();
    original = nullptr;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 1ull);
    for (uint32_t frame = 0; frame < 4 && original == nullptr; ++frame) {
      original = native::RunNativePreFg(gpu.list.Get(), &parameters);
      if (original == nullptr) submit_native();
    }
    Check(original == hudless.Get(), "native transaction recovers after diagnostic checks");
    std::cout << "PASS native verdict/card pending, real submission, cycle dedupe, interval/settled, failure/Off/unserved\n";
    auto* replacement = native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess);
    Check(replacement != nullptr && replacement != hudless.Get(), "real parameter getter sees private HUDLess");
    expect_native_inputs(replacement);
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true);
    expect_native_inputs(replacement);
    Check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
          "restore returns original binding");
    const auto enhanced = pixels(backbuffer.Get(), NATIVE_INPUT_STATE);
    Check(enhanced != std::vector<uint8_t>(256, 64), "successful model changes game pixels");
    for (size_t i = 0; i < enhanced.size(); ++i) {
      Check(enhanced[i] == (i % 4 == 3 ? 64 : 0), "deterministic black model output with original alpha");
    }
    Check(pixels(hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 96),
          "HUDLess source pixels preserved after successful restore");
    const auto evaluations = model_calls;
    const auto submitted_before_mfg = native::native_fg_submitted_frames.load();
    const auto serial_before_mfg = native::native_fg_recording_serial.load();
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get(), "MFG reuses application frame");
    Check(model_calls == evaluations, "MFG does not evaluate models again");
    Check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == replacement,
          "MFG rebinds same private result");
    expect_native_inputs(replacement);
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, hudless.Get(), true);
    expect_native_inputs(replacement);
    Check(pixels(backbuffer.Get(), NATIVE_INPUT_STATE) == enhanced, "MFG real copy repeats cached pixels");
    submission::PruneCompletedGenerations();
    Check(native::native_fg_recording_serial.load() == serial_before_mfg
              && native::native_fg_submitted_frames.load() == submitted_before_mfg,
          "MFG copies and retirement proofs must not count the same application NR frame again");
    std::cout << "PASS HUDLess substitution/restoration and same-frame MFG GPU reuse\n";

    // GPU completion does not close a game's replayable command list. A
    // buffered host may retain more lists than the private XeFG ring size.
    {
      auto explicit_ui = gpu.Texture();
      gpu.Write(explicit_ui.Get(), 255);
      gpu.Transition(explicit_ui.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      gpu.Submit();
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UI, explicit_ui.Get());
      const auto saved_list = gpu.list;
      const auto saved_allocator = gpu.allocator;
      std::array<ComPtr<ID3D12GraphicsCommandList>, 8> lists;
      std::array<ComPtr<ID3D12CommandAllocator>, 8> allocators;
      std::array<native::fg_service::Slot*, 8> retained_slots{};
      ComPtr<ID3D12QueryHeap> execution_query;
      const D3D12_QUERY_HEAP_DESC query_desc{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = 1};
      Check(SUCCEEDED(gpu.device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&execution_query))),
            "native replay execution query");
      auto execution_readback = gpu.Buffer(sizeof(uint64_t), D3D12_HEAP_TYPE_READBACK);
      const auto execution_stamp = [&] {
        uint64_t* mapped = nullptr;
        Check(SUCCEEDED(execution_readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped))),
              "native replay execution readback");
        const auto stamp = *mapped;
        execution_readback->Unmap(0, nullptr);
        return stamp;
      };
      uint64_t first_execution = 0;
      unsigned long long previous_frame_id = 0;
      parameters.Get(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, &previous_frame_id);
      constexpr unsigned long long kFirstReplayFrameId = 0xB200;
      const auto submitted_before = native::native_fg_submitted_frames.load();
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      const auto execute_retained = [&] {
        ID3D12CommandList* commands[]{gpu.list.Get()};
        gpu.queue->ExecuteCommandLists(1, commands);
        Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "buffered host fence");
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        Check(event != nullptr, "buffered host event");
        const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
        const auto wait = SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
        CloseHandle(event);
        Check(wait == WAIT_OBJECT_0, "buffered host completion without Reset");
      };
      for (uint32_t round = 0; round < 2; ++round) {
        for (size_t index = 0; index < lists.size(); ++index) {
          if (round == 0) {
            Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                IID_PPV_ARGS(&allocators[index]))), "buffered host allocator");
            Check(SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                allocators[index].Get(), nullptr, IID_PPV_ARGS(&lists[index]))), "buffered host list");
            Check(native::InstallCommandListStateHooks(lists[index].Get()), "buffered host state hooks");
            Check(SUCCEEDED(lists[index]->Close()), "buffered host initial close");
          }
          Check(SUCCEEDED(allocators[index]->Reset()), "buffered host allocator reuse");
          Check(SUCCEEDED(lists[index]->Reset(allocators[index].Get(), nullptr)), "buffered host list reuse");
          submission::PruneCompletedGenerations();
          gpu.list = lists[index];
          gpu.allocator = allocators[index];
          const auto frame_id = kFirstReplayFrameId + round * lists.size() + index;
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID,
                         static_cast<unsigned long long>(frame_id));
          const auto before = model_calls;
          model_execution_query = (round == 0 && index == 0 ? execution_query.Get() : nullptr);
          model_execution_readback = execution_readback.Get();
          Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get()
                    && model_calls == before + 1 && stream.cached->color_inputs_prepared,
                "every buffered host frame must run NR even beyond three replayable lists");
          Check(stream.source_frame_id == frame_id, "buffered recording binds its nonzero FG frame identity");
          model_execution_query = nullptr;
          model_execution_readback = nullptr;
          if (round == 0) retained_slots[index] = stream.cached;
          auto* cached_ui = native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_UI);
          native::RestoreNativePreFg(gpu.list.Get(), &parameters, hudless.Get(), true);
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
          Check(native::RunNativePreFg(gpu.list.Get(), &parameters) == hudless.Get()
                    && model_calls == before + 1
                    && native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_UI) == cached_ui,
                "MFG keeps the same enhanced UI without another model on buffered host lists");
          native::RestoreNativePreFg(gpu.list.Get(), &parameters, hudless.Get(), true);
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
          Check(SUCCEEDED(gpu.list->Close()), "buffered host recording close");
          execute_retained();
          if (round == 0 && index == 0) {
            first_execution = execution_stamp();
          }
          Check(!submission::ResourceReleasable(stream.cached->color[0])
                    && !submission::ResourceReleasable(stream.cached->coupled_ui)
                    && !submission::ResourceReleasable(stream.cached->coupled_hudless)
                    && !submission::ResourceReleasable(stream.cached->color_heap),
                "GPU completion alone cannot permit overwriting a replayable NR slot");
          for (size_t earlier = 0; round == 0 && earlier < index; ++earlier) {
            Check(retained_slots[earlier] != stream.cached && retained_slots[earlier]->color_inputs_prepared
                      && !submission::ResourceReleasable(retained_slots[earlier]->color_heap),
                  "buffered host frames retain distinct private NR outputs until Reset");
          }
        }
        if (round == 0) {
          gpu.list = lists[0];
          const auto calls_before_replay = model_calls;
          const auto recording_before_replay = submission::RecordingIdentity(gpu.list.Get());
          execute_retained();
          const auto replay_execution = execution_stamp();
          Check(first_execution != 0 && replay_execution > first_execution,
                "replay executes the GPU model stand-in body again after fence completion");
          Check(model_calls == calls_before_replay
                    && submission::RecordingIdentity(gpu.list.Get()) == recording_before_replay,
                "GPU replay needs neither a second model API call nor a new recording generation");
          std::vector<std::pair<renodx::addons::dlss5::FenceRef, uint64_t>> replay_submissions;
          Check(submission::UseSubmissionTokens(retained_slots[0]->color[0], &replay_submissions)
                    == submission::UseSubmission::kTokens && replay_submissions.size() == 2,
                "native replay retains two actual submission receipts for one recording");
          for (const auto& [fence, value] : replay_submissions) {
            const auto completed = fence->GetCompletedValue();
            Check(completed != UINT64_MAX && completed >= value,
                  "each replay submission has real GPU completion proof");
          }
          Check(!submission::ResourceReleasable(retained_slots[0]->color[0]),
                "completed replay submissions still retain the open recording resources");
          Check(native::native_fg_submitted_frames.load() == submitted_before + lists.size(),
                "replaying an older host list cannot count a new application NR frame");
          std::cout << "PASS B2 contract counterexample: model_gpu_timestamp=" << first_execution
                    << " replay_gpu_timestamp=" << replay_execution
                    << " recorded_fg_frame_id=" << kFirstReplayFrameId
                    << " api_call_delta=0 frame_counter_delta=0 same_recording=1 completed_submissions=2;"
                       " GPU execution is not deduplicated\n";
        }
      }
      Check(std::size(stream.slots) == lists.size(), "native slots stop growing when the host rotates its lists");
      Check(native::native_fg_submitted_frames.load() == submitted_before + 2 * lists.size(),
            "each buffered application frame has exactly one proven NR submission");
      for (size_t index = 0; index < lists.size(); ++index) {
        Check(SUCCEEDED(allocators[index]->Reset()), "buffered host cleanup allocator");
        Check(SUCCEEDED(lists[index]->Reset(allocators[index].Get(), nullptr)), "buffered host cleanup Reset");
        Check(SUCCEEDED(lists[index]->Close()), "buffered host cleanup close");
      }
      submission::PruneCompletedGenerations();
      gpu.list = saved_list;
      gpu.allocator = saved_allocator;
      gpu.Submit();
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, previous_frame_id);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UI, static_cast<void*>(nullptr));
      Check(pixels(explicit_ui.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 255),
            "buffered host composition never overwrites the original explicit UI pixels");
      std::cout << "PASS native eight-list host: 16 NR frames, coherent UI/MFG, replay protected, stable slot reuse\n";
    }

    // FG's declared scale already converts raw vectors to resource pixels.
    // Exercise the real native entry and Record with actual guide resources;
    // inspect the NGX parameter interface consumed by ProcessInline, not a
    // reconstructed FrameInput or a mirrored FeatureState field.
    constexpr uint32_t GUIDE_WIDTH = 4, GUIDE_HEIGHT = 4;
    ComPtr<ID3D12Resource> motion, depth;
    Check(native::CreateScratchTexture(gpu.device.Get(), GUIDE_WIDTH, GUIDE_HEIGHT, DXGI_FORMAT_R16G16_FLOAT,
        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON, &motion, L"FG test motion"), "real motion texture");
    Check(native::CreateScratchTexture(gpu.device.Get(), GUIDE_WIDTH, GUIDE_HEIGHT, DXGI_FORMAT_R32_FLOAT,
        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON, &depth, L"FG test depth"), "real depth texture");
    gpu.Write(motion.Get(), 0);
    gpu.Write(depth.Get(), 0);
    gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Transition(depth.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Submit();
    native::present_guides.store(native::kPresentGuidesOptional);
    renodx::addons::dlss5::bridge::OwnedParameters guide_parameters;
    guide_parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
    guide_parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
    guide_parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, motion.Get());
    guide_parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, depth.Get());
    guide_parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
    uint32_t scale_errors = 0;
    for (const uint32_t units : {0u, 1u}) {
      native::present_mvec_units.store(units);
      for (const auto declared : {std::pair{1.f, -1.f},
                                 std::pair{static_cast<float>(GUIDE_WIDTH), -static_cast<float>(GUIDE_HEIGHT)}}) {
        guide_parameters.Set(NVSDK_NGX_DLSSG_Parameter_MvecScaleX, declared.first);
        guide_parameters.Set(NVSDK_NGX_DLSSG_Parameter_MvecScaleY, declared.second);
        const auto calls_before = model_calls;
        ID3D12Resource* guide_original = nullptr;
        for (uint32_t frame = 0; frame < 4 && guide_original == nullptr; ++frame) {
          guide_original = native::RunNativePreFg(gpu.list.Get(), &guide_parameters);
          if (guide_original == nullptr) gpu.Submit();
        }
        Check(guide_original == hudless.Get() && model_calls > calls_before,
              "real-guides transaction reaches model evaluation and native writeback");
        auto& guide_stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&guide_parameters)});
        const float expected_x = declared.first * (units == 1 ? GUIDE_WIDTH : 1u);
        const float expected_y = declared.second * (units == 1 ? GUIDE_HEIGHT : 1u);
        for (uint32_t role = 0; role < 2; ++role) {
          const auto& block = guide_stream.roles[role].parameters;
          Check(guide_stream.roles[role].real_guides
                    && native::GetD3D12Resource(&block, NVSDK_NGX_Parameter_MotionVectors) == motion.Get()
                    && native::GetD3D12Resource(&block, NVSDK_NGX_Parameter_Depth) == depth.Get(),
                "both model roles consume the actual FG guides");
          const float actual_x = native::GetFloat(&block, NVSDK_NGX_Parameter_MV_Scale_X);
          const float actual_y = native::GetFloat(&block, NVSDK_NGX_Parameter_MV_Scale_Y);
          const bool matches = actual_x == expected_x && actual_y == expected_y;
          scale_errors += !matches;
          std::cout << (matches ? "PASS" : "MV SCALE ERROR") << " mode=" << (units == 0 ? "Auto" : "Normalized")
                    << " role=" << role << " declared=" << declared.first << ',' << declared.second
                    << " expected=" << expected_x << ',' << expected_y << " actual=" << actual_x << ',' << actual_y << '\n';
        }
        expect_native_inputs(native::PreFgResource(&guide_parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess));
        native::RestoreNativePreFg(gpu.list.Get(), &guide_parameters, guide_original, true);
        expect_native_inputs(nullptr);
        gpu.Submit();
      }
    }
    Check(hudless_snapshot_copies == 0, "dual NR and MFG retain no unused HUDLess snapshot copies");
    // The shared Record path receives null composition parameters for XeFG
    // disabled/AUTO; a valid native UI consumer must still retain its input.
    auto ui = gpu.Texture();
    gpu.Write(ui.Get(), 0);
    gpu.Transition(ui.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Submit();
    native::stack_passes.store(1);
    native::present_pre_fg.store(native::kPresentPreFgTwoPass);
    native::present_guides.store(native::kPresentGuidesNever);
    fg::FrameInput composition_input;
    composition_input.backbuffer = backbuffer.Get();
    composition_input.hudless = hudless.Get();
    composition_input.ui = ui.Get();
    composition_input.backbuffer_state = composition_input.hudless_state = composition_input.ui_state = NATIVE_INPUT_STATE;
    composition_input.color_width = composition_input.color_height = 8;
    composition_input.ui_mode = 0;  // XeFG AUTO.
    composition_input.ui_composition = false;
    const uint32_t configured_preset = native::preset.load();
    const std::array<uint32_t, 3> configured_pass_presets{
        native::pass_preset[0].load(), native::pass_preset[1].load(), native::pass_preset[2].load()};
    const auto preset_configuration_unchanged = [&] {
      return native::preset.load() == configured_preset
          && native::pass_preset[0].load() == configured_pass_presets[0]
          && native::pass_preset[1].load() == configured_pass_presets[1]
          && native::pass_preset[2].load() == configured_pass_presets[2];
    };
    auto& composition_slot = stream.slots[0];
    Check(native::fg_service::PrepareSurfaces(&stream, &composition_slot, composition_input), "composition surfaces");
    bool composition_ready = false;
    std::array<native::NrRecording, 2> composition_recordings;
    native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
        owner.prefg_target, &composition_ready, &composition_recordings, &parameters);
    Check(hudless_snapshot_copies == 1, "possible UI consumer retains one original HUDLess snapshot");
    Check(pixels(composition_slot.original_hudless, NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 96),
          "UI snapshot preserves original pixels before HUDLess NR");
    const auto before_null_consumer = hudless_snapshot_copies;
    const auto before_direct_input = staged_input_copies;
    const auto original_backbuffer_pixels = pixels(backbuffer.Get(), NATIVE_INPUT_STATE);
    const auto original_hudless_pixels = pixels(hudless.Get(), NATIVE_INPUT_STATE);
    for (uint32_t i = 0; i < 2; ++i) {
      gpu.Transition(composition_slot.color[i], NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Write(composition_slot.color[i], static_cast<uint8_t>(160 + i));
      gpu.Transition(composition_slot.color[i], D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    }
    gpu.Submit();
    const auto pair_funnel_before = native::CollectSessionFunnelInputs();
    native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
        owner.prefg_target, &composition_ready, &composition_recordings);
    Check(composition_ready && composition_recordings[0].model_invoked && composition_recordings[1].model_invoked,
          "direct input must actually prepare both NR outputs");
    const auto pair_funnel_after = native::CollectSessionFunnelInputs();
    Check(pair_funnel_after.eligible == pair_funnel_before.eligible + 2
              && pair_funnel_after.injected == pair_funnel_before.injected + 2
              && pair_funnel_after.unaccounted == pair_funnel_before.unaccounted,
          "two private FG color roles account for two opportunities and two successes");
    Check(hudless_snapshot_copies == before_null_consumer, "XeFG null composition parameters skip snapshot with UI present");
    Check(staged_input_copies == before_direct_input, "full-frame XeFG still copies host input through output staging");
    for (uint32_t i = 0; i < 2; ++i) {
      const auto key = native::WorksetKey{stream.roles[i].Handle(), reinterpret_cast<const ID3D12Resource*>(&stream.roles[i])};
      const auto& workset = native::worksets.at(key);
      Check(pixels(workset.original, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                == (i == 0 ? original_backbuffer_pixels : original_hudless_pixels),
            "NR copy-in read poisoned output staging instead of the original host color");
    }
    Check(pixels(backbuffer.Get(), NATIVE_INPUT_STATE) == original_backbuffer_pixels
        && pixels(hudless.Get(), NATIVE_INPUT_STATE) == original_hudless_pixels,
        "direct input recording published before the commit boundary");
    // Motion describes the immediately preceding application frame. After a
    // skipped application frame, neither role may reuse an older NR history.
    for (const uint64_t frame : {100u, 101u, 103u, 104u}) {
      composition_input.application_frame = frame;
      const auto calls_before = model_calls;
      native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
          owner.prefg_target, &composition_ready, &composition_recordings);
      Check(composition_ready && model_calls == calls_before + 2, "history continuity reaches both model roles");
      for (uint32_t role = 0; role < composition_recordings.size(); ++role) {
        const auto& recorded = composition_recordings[role];
        Check(recorded.model_evaluate_mask == 1u && recorded.model_pass_mask == 1u,
              "each color records exactly one actual evaluate and completed pass");
        Check(recorded.model_reset_mask == static_cast<uint32_t>(model_resets[
                  model_resets.size() - 1 - role]),
              "per-role diagnostic reset mask matches the actual NGX reset parameter");
        Check((recorded.model_reset_reasons[0] != 0) == (recorded.model_reset_mask != 0),
              "per-role diagnostic reset reasons match the actual reset decision");
      }
      if (frame != 100) {
        const int expected_reset = (frame == 103 ? 1 : 0);
        Check(model_resets[model_resets.size() - 2] == expected_reset
                  && model_resets.back() == expected_reset,
              "skipped application frame must reset both actual model histories exactly once");
      }
      gpu.Submit();
    }
    composition_input.application_frame = 105;
    composition_input.hudless = nullptr;
    const auto before_single_color = model_calls;
    const auto single_color_handle_begin = model_evaluated_handles.size();
    const auto single_funnel_before = native::CollectSessionFunnelInputs();
    native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
        owner.prefg_target, &composition_ready, &composition_recordings);
    Check(composition_ready && composition_input.ui_mode == 0 && !composition_input.ui_composition
              && composition_input.hudless == nullptr && composition_input.ui != nullptr
              && native::stack_passes.load() == 1 && model_calls == before_single_color + 1
              && model_evaluated_handles.size() == single_color_handle_begin + 1
              && composition_recordings[0].model_evaluate_mask == 1u
              && composition_recordings[0].model_pass_mask == 1u
              && composition_recordings[1].model_evaluate_mask == 0u
              && composition_recordings[1].model_pass_mask == 0u && model_resets.back() == 0,
          "XeFG AUTO without UI composition and HUDLess runs one Backbuffer Evaluate at one Pass");
    const auto single_funnel_after = native::CollectSessionFunnelInputs();
    Check(single_funnel_after.eligible == single_funnel_before.eligible + 1
              && single_funnel_after.injected == single_funnel_before.injected + 1
              && single_funnel_after.unaccounted == single_funnel_before.unaccounted,
          "single private FG color accounts for its own opportunity without hiding an earlier leak");
    gpu.Submit();

    {
      auto missing_color = composition_input;
      missing_color.queue = gpu.queue.Get();
      missing_color.fg_enabled = true;
      missing_color.ui_composition = true;
      const auto calls_before = model_calls;
      Check(native::fg_service::Requested(), "missing-color fixture requests production Present service");
      for (const uint32_t mode : {0u, 3u, 4u, 5u}) {
        missing_color.ui_mode = mode;
        Check(native::fg_service::Service(missing_color) == fg::Result::NOT_SERVED && model_calls == calls_before,
              "UI composition without its HUDLess input must skip NR before recording");
      }
    }
    native::stack_passes.store(2);
    for (uint32_t retry = 0; retry < 6; ++retry) {
      ++composition_input.application_frame;
      native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
          owner.prefg_target, &composition_ready, &composition_recordings);
      gpu.Submit();
      if (composition_ready && composition_recordings[0].model_evaluate_mask == 3u
          && composition_recordings[0].model_pass_mask == 3u) break;
    }
    Check(composition_ready && native::stack_passes.load() == 2
              && composition_recordings[0].model_evaluate_mask == 3u
              && composition_recordings[0].model_pass_mask == 3u
              && composition_recordings[1].model_evaluate_mask == 0u
              && composition_recordings[1].model_pass_mask == 0u,
          "single-Backbuffer XeFG AUTO matures both configured Passes without processing HUDLess");
    ++composition_input.application_frame;
    const auto before_single_color_two_pass = model_calls;
    const auto single_color_two_pass_handle_begin = model_evaluated_handles.size();
    native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
        owner.prefg_target, &composition_ready, &composition_recordings);
    Check(composition_ready && native::stack_passes.load() == 2
              && model_calls == before_single_color_two_pass + 2
              && model_evaluated_handles.size() == single_color_two_pass_handle_begin + 2
              && composition_recordings[0].model_evaluate_mask == 3u
              && composition_recordings[0].model_pass_mask == 3u
              && composition_recordings[1].model_evaluate_mask == 0u
              && composition_recordings[1].model_pass_mask == 0u
              && model_evaluated_handles[single_color_two_pass_handle_begin]
                  != model_evaluated_handles[single_color_two_pass_handle_begin + 1]
              && preset_configuration_unchanged(),
          "single Backbuffer runs exactly two actual Evaluate calls for two configured Passes");
    gpu.Submit();

    native::stack_passes.store(1);
    ++composition_input.application_frame;
    composition_input.hudless = hudless.Get();
    const auto before_dual_color_single_pass = model_calls;
    native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
        owner.prefg_target, &composition_ready, &composition_recordings);
    Check(composition_ready && native::stack_passes.load() == 1
              && model_calls == before_dual_color_single_pass + 2
              && composition_recordings[0].model_evaluate_mask == 1u
              && composition_recordings[0].model_pass_mask == 1u
              && composition_recordings[1].model_evaluate_mask == 1u
              && composition_recordings[1].model_pass_mask == 1u
              && model_resets[model_resets.size() - 2] == 1 && model_resets.back() == 0
              && preset_configuration_unchanged(),
          "restored dual-color single Pass makes exactly two Evaluates and resets HUDLess history only");
    gpu.Submit();
    {
      const bool saved_timers = native::gpu_timers_enabled.exchange(false);
      const uint32_t saved_interval = native::telemetry_seconds.exchange(1);
      stream.diagnostic_logged_ns = 0;
      ++composition_input.application_frame;
      const auto logs_before = captured_logs.size();
      native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
          owner.prefg_target, &composition_ready, &composition_recordings);
      Check(stream.diagnostic_logged_ns == 0, "disabled GPU diagnostics do not sample frame logs");
      gpu.Submit();
      native::gpu_timers_enabled.store(true);
      ++composition_input.application_frame;
      native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
          owner.prefg_target, &composition_ready, &composition_recordings);
      uint32_t frame_logs = 0;
      for (size_t log = logs_before; log < captured_logs.size(); ++log) {
        const auto& text = captured_logs[log].second;
        if (text.find("NR FG frame:") == std::string::npos) continue;
        Check(text.find("application_frame=" + std::to_string(composition_input.application_frame)) != std::string::npos
                  && text.find("evaluate_mask=1 reset_mask=0 pass_mask=1") != std::string::npos
                  && text.find("reset_reasons=1:none;") != std::string::npos
                  && text.find("counter_basis=recorded_model_calls_not_GPU_completion") != std::string::npos,
              "sampled frame log keeps actual per-role reset and execution scope");
        ++frame_logs;
      }
      Check(frame_logs == 2 && stream.diagnostic_logged_ns != 0,
            "one sampled application frame logs both color roles");
      Check(renodx::addons::dlss5::gpu_timers::internal::segments[
                renodx::addons::dlss5::gpu_timers::internal::current.idx].color_role == 1,
            "production backbuffer recording freezes its own GPU color role before submission");
      gpu.Submit();
      native::gpu_timers_enabled.store(saved_timers);
      native::telemetry_seconds.store(saved_interval);
    }
    native::stack_passes.store(2);
    for (uint32_t retry = 0; retry < 6; ++retry) {
      ++composition_input.application_frame;
      native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
          owner.prefg_target, &composition_ready, &composition_recordings);
      gpu.Submit();
      if (composition_ready && composition_recordings[0].model_evaluate_mask == 3u
          && composition_recordings[1].model_evaluate_mask == 3u) break;
    }
    Check(composition_ready && composition_recordings[0].model_evaluate_mask == 3u
              && composition_recordings[1].model_evaluate_mask == 3u,
          "two configured passes execute on both colors after model maturation");
    ++composition_input.application_frame;
    const auto multi_calls_before = model_calls;
    native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
        owner.prefg_target, &composition_ready, &composition_recordings);
    Check(composition_ready && model_calls == multi_calls_before + 4,
          "two passes on two colors make four actual NGX calls per application frame");
    Check(native::stack_passes.load() == 2 && preset_configuration_unchanged(),
          "restored dual-color XeFG route retains configured stack count and all preset selections");
    for (const auto& recorded : composition_recordings) {
      Check(recorded.model_evaluate_mask == 3u && recorded.model_pass_mask == 3u
                && recorded.model_reset_mask == 0u
                && recorded.model_reset_reasons[0] == 0 && recorded.model_reset_reasons[1] == 0,
            "continuous two-pass color chains preserve both per-pass histories");
    }
    for (size_t i = model_evaluated_handles.size() - 4; i < model_evaluated_handles.size(); ++i) {
      for (size_t j = i + 1; j < model_evaluated_handles.size(); ++j) {
        Check(model_evaluated_handles[i] != model_evaluated_handles[j],
              "each color and pass owns a distinct temporal model handle");
      }
    }
    gpu.Submit();
    {
      const auto saved_input = composition_input;
      const auto saved_guides = native::present_guides.exchange(native::kPresentGuidesRequired);
      const float saved_scale_x = native::motion_scale_x_multiplier.exchange(1.f);
      const float saved_scale_y = native::motion_scale_y_multiplier.exchange(1.f);
      composition_input.motion = motion.Get();
      composition_input.depth = depth.Get();
      composition_input.motion_state = composition_input.depth_state = NATIVE_INPUT_STATE;
      composition_input.guide_width = 2;
      composition_input.guide_height = 3;
      composition_input.motion_x = 1;
      composition_input.depth_x = 2;
      composition_input.depth_y = 1;
      composition_input.init_flags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
      composition_input.motion_scale_x = 1.25f;
      composition_input.motion_scale_y = -2.5f;
      composition_input.jitter_x = 0.125f;
      composition_input.jitter_y = -0.375f;
      // Changing from neutral guides can rebuild features. Observe only after
      // both real-guide chains have matured, then require four calls per frame.
      for (uint32_t retry = 0; retry < 6; ++retry) {
        ++composition_input.application_frame;
        native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
            owner.prefg_target, &composition_ready, &composition_recordings);
        gpu.Submit();
        if (composition_ready && composition_recordings[0].model_pass_mask == 3u
            && composition_recordings[1].model_pass_mask == 3u) break;
      }
      Check(composition_ready && composition_recordings[0].model_pass_mask == 3u
                && composition_recordings[1].model_pass_mask == 3u,
            "real-guide two-pass temporal fixture matures on both colors");
      std::array<const NVSDK_NGX_Handle*, 4> temporal_handles{};
      uint32_t observed_frame = 0;
      uint32_t observed_calls = 0;
      bool expected_reset = false;
      std::vector<std::string> parameter_errors;
      const auto observe_parameter = [&](bool matches, const std::string& message) {
        if (!matches) {
          parameter_errors.push_back("frame=" + std::to_string(observed_frame)
              + " call=" + std::to_string(observed_calls) + " " + message);
        }
      };
      model_parameter_observer = [&](const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* block) {
        observe_parameter(observed_calls < temporal_handles.size(), "one real frame has exactly four model evaluations");
        if (observed_calls >= temporal_handles.size()) {
          ++observed_calls;
          return;
        }
        // Record evaluates HUDLess Pass 1/2, then Backbuffer Pass 1/2.
        const uint32_t role = (observed_calls < 2 ? 1u : 0u);
        if (observed_frame == 0) {
          temporal_handles[observed_calls] = handle;
          for (uint32_t previous = 0; previous < observed_calls; ++previous) {
            observe_parameter(temporal_handles[previous] != handle, "each real-guide color/pass has an independent handle");
          }
        }
        observe_parameter(handle != nullptr && handle == temporal_handles[observed_calls],
              "frame parameter updates and Reset retain the same four temporal handles");
        observe_parameter(native::GetD3D12Resource(block, "DLSSNR.MVec") == motion.Get()
                  && native::GetD3D12Resource(block, "DLSSNR.Depth") == depth.Get()
                  && stream.roles[role].real_guides,
              "each actual color/pass evaluation consumes the real motion and depth resources");
        for (const auto& [key, expected] : {
                 std::pair{"DLSSNR.MVecScaleX", composition_input.motion_scale_x},
                 std::pair{"DLSSNR.MVecScaleY", composition_input.motion_scale_y},
                 std::pair{"DLSSNR.JitterOffsetX", composition_input.jitter_x},
                 std::pair{"DLSSNR.JitterOffsetY", composition_input.jitter_y}}) {
          observe_parameter(native::GetFloat(block, key, std::numeric_limits<float>::quiet_NaN()) == expected,
                key);
        }
        for (const auto& [key, expected] : {
                 std::pair{"DLSSNR.DepthSubrectBaseX", composition_input.depth_x},
                 std::pair{"DLSSNR.DepthSubrectBaseY", composition_input.depth_y},
                 std::pair{"DLSSNR.DepthSubrectWidth", composition_input.guide_width},
                 std::pair{"DLSSNR.DepthSubrectHeight", composition_input.guide_height},
                 std::pair{"DLSSNR.MVecSubrectBaseX", composition_input.motion_x},
                 std::pair{"DLSSNR.MVecSubrectBaseY", composition_input.motion_y},
                 std::pair{"DLSSNR.MVecSubrectWidth", composition_input.guide_width},
                 std::pair{"DLSSNR.MVecSubrectHeight", composition_input.guide_height}}) {
          observe_parameter(native::GetUInt(block, key, UINT32_MAX) == expected, key);
        }
        observe_parameter(native::GetInt(block, "DLSSNR.Reset", -1) == (expected_reset ? 1 : 0),
              "DLSSNR.Reset expected=" + std::to_string(expected_reset ? 1 : 0)
                  + " actual=" + std::to_string(native::GetInt(block, "DLSSNR.Reset", -1)));
        ++observed_calls;
      };
      for (; observed_frame < 4; ++observed_frame) {
        ++composition_input.application_frame;
        composition_input.motion_scale_x = 1.25f + observed_frame * 0.5f;
        composition_input.motion_scale_y = -2.5f - observed_frame * 0.25f;
        composition_input.jitter_x = (observed_frame % 2 == 0 ? 0.125f : -0.25f);
        composition_input.jitter_y = (observed_frame % 2 == 0 ? -0.375f : 0.5f);
        composition_input.motion_x = observed_frame % 3;
        composition_input.motion_y = observed_frame % 2;
        // Change the depth read layout once, independently of the game reset.
        composition_input.depth_x = (observed_frame == 0 ? 2 : 1);
        composition_input.depth_y = (observed_frame == 0 ? 1 : 0);
        composition_input.reset = observed_frame == 2;
        expected_reset = observed_frame == 1 || composition_input.reset;
        observed_calls = 0;
        const auto calls_before = model_calls;
        native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
            owner.prefg_target, &composition_ready, &composition_recordings);
        // Throw outside EvaluateModel: production catches provider exceptions.
        for (const auto& error : parameter_errors) {
          std::cerr << "TEMPORAL CONTRACT ERROR " << error << '\n';
        }
        Check(parameter_errors.empty(), "actual NGX temporal parameters match the real-frame contract");
        Check(composition_ready && observed_calls == 4 && model_calls == calls_before + 4,
              "each consecutive real frame updates both two-pass contracts at the NGX boundary");
        for (const auto& recorded : composition_recordings) {
          Check(recorded.model_evaluate_mask == 3u && recorded.model_pass_mask == 3u
                    && recorded.model_reset_mask == (expected_reset ? 3u : 0u),
                "both pass histories follow the depth layout and game resets");
        }
        gpu.Submit();
      }
      model_parameter_observer = {};
      composition_input = saved_input;
      native::present_guides.store(saved_guides);
      native::motion_scale_x_multiplier.store(saved_scale_x);
      native::motion_scale_y_multiplier.store(saved_scale_y);
      std::cout << "PASS actual NGX dual-color/two-pass real-guide MV/jitter/subrect contract and one-frame Reset\n";
    }
    native::stack_passes.store(1);
    // Switching back from the real-guide fixture can retire the neutral
    // feature pair. Mature that pair before arming the injected second-face
    // failure; otherwise the first call only creates a model and there is no
    // second NGX evaluation for fail_call to intercept.
    fail_call = 0;
    for (uint32_t retry = 0; retry < 6; ++retry) {
      ++composition_input.application_frame;
      native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
          owner.prefg_target, &composition_ready, &composition_recordings);
      gpu.Submit();
      if (composition_ready && composition_recordings[0].model_pass_mask == 1u
          && composition_recordings[1].model_pass_mask == 1u) break;
    }
    Check(composition_ready && composition_recordings[0].model_pass_mask == 1u
              && composition_recordings[1].model_pass_mask == 1u,
          "neutral two-color fixture is warm before injected partial failure");
    std::cout << "PASS application-frame gaps reset affected model histories once; continuous roles retain history\n";
    composition_input.application_frame = 0;
    fail_call = model_calls + 2;
    Check(native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
              owner.prefg_target, &composition_ready, &composition_recordings) == fg::Result::FAILED
              && !composition_ready, "direct input second-face failure must reject the transaction");
    Check(pixels(backbuffer.Get(), NATIVE_INPUT_STATE) == original_backbuffer_pixels
        && pixels(hudless.Get(), NATIVE_INPUT_STATE) == original_hudless_pixels,
        "direct input partial failure changed external game colors");
    fail_call = 0;
    {
      namespace shot = renodx::addons::dlss5::screenshot;
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha, ui.Get());
      const auto record_composition = [&] {
        Check(native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
                  owner.prefg_target, &composition_ready, &composition_recordings, &parameters) == fg::Result::PREPARED
                  && composition_ready, "capture composition reaches accepted output");
      };
      // Mature the same workset before comparing normal and diagnostic GPU work.
      for (uint32_t retry = 0; retry < 4; ++retry) {
        native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
            owner.prefg_target, &composition_ready, &composition_recordings, &parameters);
        gpu.Submit();
        if (composition_ready) break;
      }
      Check(composition_ready, "composition workset matures after preceding failure fixture");
      const auto normal_copies_before = recorded_copies;
      const auto normal_barriers_before = recorded_barriers;
      record_composition();
      const auto normal_copies = recorded_copies - normal_copies_before;
      const auto normal_barriers = recorded_barriers - normal_barriers_before;
      Check(!shot::HasPending(), "normal composition creates no pending capture");
      gpu.Submit();
      shot::stage_planes_enabled.store(true);
      shot::diagnostic_planes_enabled.store(true);
      shot::source_mode.store(2);
      Check(shot::RequestCapture(), "arm exact model capture");
      record_composition();
      const uint64_t serial = shot::PendingModelCaptureSerial(gpu.list.Get());
      Check(serial != 0 && shot::PendingModelCaptureSerial(nullptr) == 0,
            "model pending is bound to its recording list");
      ComPtr<ID3D12CommandAllocator> other_allocator;
      ComPtr<ID3D12GraphicsCommandList> other_list;
      Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&other_allocator)))
                && SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                    other_allocator.Get(), nullptr, IID_PPV_ARGS(&other_list))), "other list fixture");
      Check(shot::PendingModelCaptureSerial(other_list.Get()) == 0, "foreign recording list rejected");
      {
        std::scoped_lock lock(shot::internal::state_mutex);
        const auto& capture = *shot::internal::pending;
        Check(capture.required_planes_complete, "all five same-frame composition planes complete");
        for (const auto& [name, resource] : {
                 std::pair{"native_ui_alpha", ui.Get()},
                 std::pair{"native_original_hudless", composition_slot.original_hudless},
                 std::pair{"native_enhanced_hdrhl", composition_slot.color[1]},
                 std::pair{"native_pre_compose", composition_slot.color[0]},
                 std::pair{"native_post_compose", composition_slot.color[0]}}) {
          const auto found = std::find_if(capture.planes.begin(), capture.planes.end(),
              [&](const auto& plane) { return plane.name == name; });
          Check(found != capture.planes.end() && found->recorded && found->required
                    && found->source_identity == reinterpret_cast<uintptr_t>(resource), "exact plane source and copy");
          Check(observed_states.at(resource) == NATIVE_INPUT_STATE, "diagnostic barrier restores each source");
        }
      }
      const auto copies_before_reject = recorded_copies;
      Check(!shot::PrepareDiagnosticPlane(gpu.device.Get(), "wrong_serial", ui.Get(), 8, 8,
                std::nullopt, true, serial + 1), "wrong serial cannot attach a plane");
      Check(shot::PrepareDiagnosticPlane(gpu.device.Get(), "ownership_probe", ui.Get(), 8, 8,
                std::nullopt, true, serial), "prepare ownership copy probe");
      shot::RecordDiagnosticPlaneCopy(gpu.list.Get(), "ownership_probe", ui.Get(), serial + 1);
      shot::RecordDiagnosticPlaneCopy(other_list.Get(), "ownership_probe", ui.Get(), serial);
      Check(recorded_copies == copies_before_reject, "serial and list mismatch issue no copies");
      {
        std::scoped_lock lock(shot::internal::state_mutex);
        Check(!shot::internal::pending->planes.back().recorded, "mismatched copies leave plane unrecorded");
        // Simulate OnPresent handoff and a new pending request on the same list.
        ++shot::internal::pending->serial;
      }
      Check(!shot::PrepareDiagnosticPlane(gpu.device.Get(), "stale_serial", ui.Get(), 8, 8,
                std::nullopt, true, serial), "old serial cannot attach to replacement pending");
      shot::RecordDiagnosticPlaneCopy(gpu.list.Get(), "ownership_probe", ui.Get(), serial);
      Check(recorded_copies == copies_before_reject, "old serial cannot copy into replacement pending");
      gpu.Submit();
      {
        std::scoped_lock lock(shot::internal::state_mutex);
        shot::internal::ReleaseReadbacks(*shot::internal::pending);
        shot::internal::pending.reset();
        shot::internal::has_pending.store(false);
        shot::internal::stage_busy.store(false);
      }
      shot::stage_planes_enabled.store(false);
      shot::diagnostic_planes_enabled.store(false);
      shot::source_mode.store(1);
      const auto copies_after_capture = recorded_copies;
      const auto barriers_after_capture = recorded_barriers;
      record_composition();
      Check(recorded_copies - copies_after_capture == normal_copies
                && recorded_barriers - barriers_after_capture == normal_barriers,
            "unrequested normal path retains identical GPU copy and barrier counts");
      gpu.Submit();
      gpu.Transition(ui.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Write(ui.Get(), 255);
      gpu.Transition(ui.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      gpu.Submit();
      const auto before_legacy_ui = model_calls;
      native::fg_service::Record(&stream, &composition_slot, gpu.list.Get(), composition_input,
          owner.prefg_target, &composition_ready, &composition_recordings, &parameters, false);
      Check(composition_ready && model_calls == before_legacy_ui + 2
                && composition_recordings[0].model_recorded && composition_recordings[1].model_recorded,
            "legacy FG with opaque UI must enhance both consumed colors instead of alpha-composing to the original");
      gpu.Submit();
      Check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_UIAlpha) == ui.Get(),
            "legacy consumer resources remain bound; no HUDLess/UI tags are removed");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UIAlpha, static_cast<ID3D12Resource*>(nullptr));
      const auto* uir_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF011});
      native::RegisterCreatedFeatureLocked(uir_handle, NVSDK_NGX_Feature_FrameGeneration, &parameters);
      Check(!native::native_fg_ui_recomposition.at(uir_handle), "missing create UIR is recorded disabled");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UserInterfaceRecompositionEnabled, 1u);
      Check(!native::native_fg_ui_recomposition.at(uir_handle), "evaluate block mutation cannot enable create-time UIR");
      native::ForgetSourceHandleLocked(uir_handle);
      Check(!native::native_fg_ui_recomposition.contains(uir_handle), "FG release removes its UIR contract");
      native::RegisterCreatedFeatureLocked(uir_handle, NVSDK_NGX_Feature_FrameGeneration, &parameters);
      Check(native::native_fg_ui_recomposition.at(uir_handle), "enabled create UIR retains exact alpha path eligibility");
      native::ForgetSourceHandleLocked(uir_handle);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_UserInterfaceRecompositionEnabled, 0u);
      std::cout << "PASS exact model serial/list ownership, five planes, barrier restoration and unchanged normal GPU work\n";
    }
    auto oversized_desc = backbuffer->GetDesc();
    oversized_desc.Width = 16;
    const D3D12_HEAP_PROPERTIES oversized_heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    ComPtr<ID3D12Resource> oversized;
    Check(SUCCEEDED(gpu.device->CreateCommittedResource(&oversized_heap, D3D12_HEAP_FLAG_NONE,
              &oversized_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&oversized))),
          "oversized borrowed color fixture");
    native::PresentTarget invalid_source = owner.prefg_target;
    invalid_source.output_state = NATIVE_INPUT_STATE;
    invalid_source.source_color = oversized.Get();
    bool invalid_touched = false;
    native::NrRecording invalid_recording;
    const auto calls_before_invalid = model_calls;
    native::last_result = NVSDK_NGX_Result_Success;
    Check(!native::ProcessInline(gpu.list.Get(), stream.roles[0].Handle(), &stream.roles[0].parameters,
              &invalid_touched, &invalid_source, &invalid_recording)
              && !invalid_touched && model_calls == calls_before_invalid
              && native::last_result == NVSDK_NGX_Result_FAIL_InvalidParameter,
          "incompatible borrowed input must reject before GPU work");
    invalid_source.source_color = backbuffer.Get();
    stream.roles[0].parameters.Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 1);
    stream.roles[0].parameters.Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 1u);
    native::last_result = NVSDK_NGX_Result_Success;
    Check(!native::ProcessInline(gpu.list.Get(), stream.roles[0].Handle(), &stream.roles[0].parameters,
              &invalid_touched, &invalid_source, &invalid_recording)
              && !invalid_touched && model_calls == calls_before_invalid
              && native::last_result == NVSDK_NGX_Result_FAIL_InvalidParameter,
          "borrowed input subrect must reject before GPU work");
    stream.roles[0].parameters.Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0);
    stream.roles[0].parameters.Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, 0u);
    gpu.Submit();
    std::cout << "PASS unused HUDLess snapshot omitted; possible UI consumer preserves original pixels\n";
    {
      // Like the camcorder route: an ROI within the output with an independent
      // HUD-less origin and dedicated UI. No setting or title identity routes it.
      funnel_accounting_tests::Restore config;
      config.Atomic(&native::stack_passes);
      config.Atomic(&native::present_pre_fg);
      native::stack_passes = 2;
      native::present_pre_fg = 1;
      auto regional_backbuffer = gpu.Texture();
      auto regional_hudless = gpu.Texture();
      auto regional_ui = gpu.Texture();
      auto clear_ui = gpu.Texture(4, 3);
      gpu.Write(regional_backbuffer.Get(), 64);
      gpu.Write(regional_hudless.Get(), 96);
      gpu.Write(regional_ui.Get(), 255);
      gpu.Write(clear_ui.Get(), 0);
      for (auto* region : {regional_backbuffer.Get(), regional_hudless.Get(), regional_ui.Get(), clear_ui.Get()}) {
        gpu.Transition(region, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      }
      native::fg_service::CopyColor(gpu.list.Get(), regional_ui.Get(), NATIVE_INPUT_STATE,
          clear_ui.Get(), NATIVE_INPUT_STATE, 0, 0, 3, 4, 2, 3);
      gpu.Submit();
      renodx::addons::dlss5::bridge::OwnedParameters region;
      region.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, regional_backbuffer.Get());
      region.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, regional_hudless.Get());
      region.Set(NVSDK_NGX_DLSSG_Parameter_UI, regional_ui.Get());
      region.Set(NVSDK_NGX_DLSSG_Parameter_UserInterfaceRecompositionEnabled, 1u);
      region.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0u);
      region.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      region.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 80ull);
      for (const auto& [key, value] : {std::pair{NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseX, 2u},
               {NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectBaseY, 1u},
               {NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectWidth, 4u},
               {NVSDK_NGX_DLSSG_Parameter_InputBackbufferSubrectHeight, 3u},
               {NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseX, 1u}, {NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectBaseY, 3u},
               {NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectWidth, 4u}, {NVSDK_NGX_DLSSG_Parameter_HUDLessSubrectHeight, 3u},
               {NVSDK_NGX_DLSSG_Parameter_UISubrectBaseX, 3u}, {NVSDK_NGX_DLSSG_Parameter_UISubrectBaseY, 4u},
               {NVSDK_NGX_DLSSG_Parameter_UISubrectWidth, 4u}, {NVSDK_NGX_DLSSG_Parameter_UISubrectHeight, 3u}}) {
        region.Set(key, value);
      }
      const auto* feature = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF013});
      native::RegisterCreatedFeatureLocked(feature, NVSDK_NGX_Feature_FrameGeneration, &region);
      native::NativePreFgBindings bindings;
      bool replaced = false;
      ID3D12Resource* original = nullptr;
      uint32_t two_pass_calls = 0;
      for (uint32_t attempt = 0; attempt < 5 && !replaced; ++attempt) {
        // SDK model preparation advances on submitted, distinct source frames.
        region.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 70ull + attempt);
        const auto before = model_calls;
        original = native::RunNativePreFg(gpu.list.Get(), &region, feature, &replaced, &bindings);
        two_pass_calls = model_calls - before;
        if (!replaced) submit_native();
      }
      Check(replaced && original == regional_hudless.Get() && two_pass_calls == 2,
          "the native ROI runs two NR passes once and does not launch a second model group");
      ComPtr<ID3D12Resource> served = native::PreFgResource(&region, NVSDK_NGX_DLSSG_Parameter_HUDLess);
      Check(served.Get() != original && served->GetDesc().Width == 8 && served->GetDesc().Height == 8,
          "SDK HUD-less replacement retains the original allocation and its independent ROI");
      Check(native::PreFgResource(&region, NVSDK_NGX_DLSSG_Parameter_UI) == regional_ui.Get(),
          "regional UI stays the genuine caller resource");
      native::RestoreNativePreFg(gpu.list.Get(), &region, original, true, feature, true, &bindings);
      Check(native::PreFgResource(&region, NVSDK_NGX_DLSSG_Parameter_HUDLess) == original,
          "SDK success restores the original H binding");
      const auto result = pixels(regional_backbuffer.Get(), NATIVE_INPUT_STATE);
      const auto served_hudless = pixels(served.Get(), NATIVE_INPUT_STATE);
      for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x) {
          const size_t at = (y * 8 + x) * 4;
          Check((result[at] != 64) == (x >= 2 && x < 4 && y >= 1 && y < 4) && result[at + 3] == 64,
              "SDK UI offset protects opaque pixels and the backbuffer outside the camcorder viewport");
          Check((served_hudless[at] != 96) == (x >= 1 && x < 5 && y >= 3 && y < 6),
              "enhanced HUD-less pixels land only in their own declared crop");
        }
      }
      Check(pixels(regional_hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 96),
          "the caller's HUD-less texture was never changed");
      const auto before_repeat = model_calls;
      region.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
      region.Set(NVSDK_NGX_DLSSG_Parameter_UISubrectBaseX, 4u);
      Check(native::RunNativePreFg(gpu.list.Get(), &region, feature, &replaced, &bindings) == nullptr
              && !replaced && model_calls == before_repeat,
          "the same SDK frame cannot reuse a composite from a changed UI window on the same resource");
      region.Set(NVSDK_NGX_DLSSG_Parameter_UISubrectBaseX, 3u);
      Check(native::RunNativePreFg(gpu.list.Get(), &region, feature, &replaced, &bindings) == original
              && replaced && model_calls == before_repeat
              && native::PreFgResource(&region, NVSDK_NGX_DLSSG_Parameter_HUDLess) == served.Get(),
          "the same native generation reuses the ROI and does not evaluate NR again");
      native::RestoreNativePreFg(gpu.list.Get(), &region, original, true, feature, true, &bindings);
      gpu.Submit();

      gpu.Transition(regional_backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Write(regional_backbuffer.Get(), 72);
      gpu.Transition(regional_backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      region.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      region.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 81ull);
      for (auto& slot : native::present_prefg_compose.slot_mode) {
        submission::TrackUse(gpu.list.Get(), &slot);
      }
      const auto before_busy = model_calls;
      Check(native::RunNativePreFg(gpu.list.Get(), &region, feature, &replaced, &bindings) == nullptr
              && !replaced && model_calls == before_busy + 2,
          "a busy native region compositor never retries a second two-pass NR group on BB");
      Check(pixels(regional_backbuffer.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 72),
          "an uncomposable ROI does not publish a half-updated output");
      const auto before_same_source = model_calls;
      Check(native::RunNativePreFg(gpu.list.Get(), &region, feature, &replaced, &bindings) == nullptr
              && !replaced && model_calls == before_same_source,
          "re-entering the same SDK source after failed composition cannot evaluate NR again");
      region.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 82ull);
      const auto before_failed = model_calls;
      Check(native::RunNativePreFg(gpu.list.Get(), &region, feature, &replaced, &bindings) == original
              && replaced && model_calls == before_failed + 2, "next ROI is independently rendered");
      native::RestoreNativePreFg(gpu.list.Get(), &region, original, false, feature, true, &bindings);
      Check(pixels(regional_backbuffer.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 72)
                && native::PreFgResource(&region, NVSDK_NGX_DLSSG_Parameter_HUDLess) == original,
          "failed SDK Eval rolls back exactly the original viewport without changing outside colour");
      native::ForgetSourceHandleLocked(feature);
      std::cout << "PASS native colour window: independent SDK rectangles, 2 NR passes, untouched HUD/bar pixels and ROI rollback\n";
    }
    {
      // Explicit opaque UI reduces the SDK's color relation to B.rgb=U.rgb,
      // independently of the feature's UIR creation option.
      auto opaque_ui = gpu.Texture();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      const auto ui_desc = opaque_ui->GetDesc();
      gpu.device->GetCopyableFootprints(&ui_desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
      uint8_t* mapped = nullptr;
      Check(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "opaque UI upload map");
      std::memset(mapped, 0, static_cast<size_t>(bytes));
      for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x) {
          auto* pixel = mapped + footprint.Offset + y * footprint.Footprint.RowPitch + x * 4;
          pixel[0] = pixel[1] = pixel[2] = 64;
          pixel[3] = 255;
        }
      }
      upload->Unmap(0, nullptr);
      const D3D12_TEXTURE_COPY_LOCATION ui_source{.pResource = upload.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      const D3D12_TEXTURE_COPY_LOCATION ui_destination{.pResource = opaque_ui.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      gpu.Transition(opaque_ui.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.list->CopyTextureRegion(&ui_destination, 0, 0, 0, &ui_source, nullptr);
      gpu.Transition(opaque_ui.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
      gpu.uploads.push_back(upload);
      gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Transition(hudless.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      seed();
      gpu.Submit();
      renodx::addons::dlss5::bridge::OwnedParameters explicit_ui;
      explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
      explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
      explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_UI, opaque_ui.Get());
      explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 1ull);
      const auto* ui_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF012});
      native::RegisterCreatedFeatureLocked(ui_handle, NVSDK_NGX_Feature_FrameGeneration, &explicit_ui);
      ID3D12Resource* original = nullptr;
      const auto models_before_ui = model_calls;
      for (uint32_t attempt = 0; attempt < 4 && original == nullptr; ++attempt) {
        original = native::RunNativePreFg(gpu.list.Get(), &explicit_ui, ui_handle);
        if (original == nullptr) submit_native();
      }
      Check(original == hudless.Get(), "explicit UI regression reaches a real prepared NR output");
      ComPtr<ID3D12Resource> served_ui = native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_UI);
      native::RestoreNativePreFg(gpu.list.Get(), &explicit_ui, original, true, ui_handle);
      const auto served_back = pixels(backbuffer.Get(), NATIVE_INPUT_STATE);
      Check(served_back[0] != 64, "opaque UI fixture must actually enhance backbuffer color");
      // The current bug leaves the old explicit UI resource bound even
      // though the real image changed. This assertion needs no assumption
      // about the private UI replacement's eventual format.
      Check(served_ui.Get() != opaque_ui.Get(),
            "non-UIR NR must update the explicit UI color contract, not submit the original opaque scene");
      Check(native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_UI) == opaque_ui.Get(),
            "native FG restores the original explicit UI binding after the consumer returns");
      Check(pixels(opaque_ui.Get(), NATIVE_INPUT_STATE)[0] == 64,
            "native FG must preserve the original UI pixels");
      Check(model_calls == models_before_ui + 1, "one NR result supplies real color and both auxiliary FG colors");
      auto& ui_stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
      auto* ui_slot = ui_stream.cached;
      Check(ui_slot != nullptr, "native color fixture retains its completed recording slot");
      explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
      Check(native::RunNativePreFg(gpu.list.Get(), &explicit_ui, ui_handle) == hudless.Get()
                && native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_UI) == served_ui.Get()
                && model_calls == models_before_ui + 1,
            "MFG reuses the same coupled UI and NR output without another model evaluation");
      native::RestoreNativePreFg(gpu.list.Get(), &explicit_ui, hudless.Get(), true, ui_handle);
      Check(native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_UI) == opaque_ui.Get(),
            "MFG restores the explicit UI binding");
      gpu.Submit();
      explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      const uint8_t alphas[8]{0, 1, 64, 128, 192, 254, 255, 255};
      auto alpha_upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
      Check(SUCCEEDED(alpha_upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "alpha fixture map");
      std::memset(mapped, 0, static_cast<size_t>(bytes));
      for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x) {
          auto* pixel = mapped + footprint.Offset + y * footprint.Footprint.RowPitch + x * 4;
          pixel[0] = pixel[1] = pixel[2] = 64;
          pixel[3] = alphas[x];
        }
      }
      alpha_upload->Unmap(0, nullptr);
      auto alpha_source = ui_source;
      alpha_source.pResource = alpha_upload.Get();
      gpu.Transition(opaque_ui.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
      gpu.list->CopyTextureRegion(&ui_destination, 0, 0, 0, &alpha_source, nullptr);
      gpu.Transition(opaque_ui.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
      gpu.uploads.push_back(alpha_upload);
      for (auto [resource, value] : {std::pair{backbuffer.Get(), uint8_t{64}},
                                   std::pair{ui_slot->color[0], uint8_t{128}}}) {
        gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(resource, value);
        gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      }
      gpu.Submit();
      fg::FrameInput color_input;
      color_input.backbuffer = backbuffer.Get();
      color_input.hudless = hudless.Get();
      color_input.ui = opaque_ui.Get();
      color_input.color_width = color_input.color_height = 8;
      Check(native::fg_service::PrepareNativeColorInputs(&ui_stream, ui_slot, color_input),
            "direct color contract fixture prepares real GPU resources");
      native::fg_service::RecordNativeColorInputs(&ui_stream, ui_slot, gpu.list.Get(), color_input);
      gpu.Submit();
      const auto read_unorm16 = [&](ID3D12Resource* texture) {
        Check(texture->GetDesc().Format == DXGI_FORMAT_R16G16B16A16_UNORM,
              "FG auxiliary colors retain sixteen-bit channels");
        const auto desc = texture->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        uint64_t length = 0;
        gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, &length);
        auto readback = gpu.Buffer(length, D3D12_HEAP_TYPE_READBACK);
        const D3D12_TEXTURE_COPY_LOCATION from{.pResource = texture,
            .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        const D3D12_TEXTURE_COPY_LOCATION to{.pResource = readback.Get(),
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = fp};
        gpu.Transition(texture, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
        gpu.Submit();
        uint8_t* data = nullptr;
        Check(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&data))), "color contract readback");
        std::vector<uint16_t> result(8 * 8 * 4);
        for (uint32_t y = 0; y < 8; ++y) {
          std::memcpy(result.data() + y * 32, data + fp.Offset + y * fp.Footprint.RowPitch, 64);
        }
        readback->Unmap(0, nullptr);
        return result;
      };
      const auto h_codes = read_unorm16(ui_slot->coupled_hudless);
      const auto u_codes = read_unorm16(ui_slot->coupled_ui);
      for (uint32_t pixel = 0; pixel < 64; ++pixel) {
        const auto alpha = static_cast<uint16_t>(alphas[pixel % 8] * 257u);
        Check(u_codes[pixel * 4 + 3] == alpha, "all original alpha codes survive exactly in UNORM16");
        for (uint32_t channel = 0; channel < 3; ++channel) {
          const float u = u_codes[pixel * 4 + channel] / 65535.f;
          const float h = h_codes[pixel * 4 + channel] / 65535.f;
          Check(u_codes[pixel * 4 + channel] <= alpha,
                "derived UI respects premultiplication at zero, partial and full opacity");
          Check(std::abs(u + (1.f - alpha / 65535.f) * h - 128.f / 255.f) <= 2.f / 65535.f,
                "actual GPU colors recompose to the unchanged NR image within auxiliary quantization");
        }
      }
      Check(pixels(ui_slot->color[0], NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 128)
                && pixels(backbuffer.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 64)
                && pixels(hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 96),
            "color coupling leaves the NR result and original game color surfaces unchanged");
      {
        ComPtr<ID3D12Resource> original10, hudless10, enhanced10;
        for (auto* target : {original10.GetAddressOf(), hudless10.GetAddressOf(), enhanced10.GetAddressOf()}) {
          Check(native::CreateScratchTexture(gpu.device.Get(), 8, 8, DXGI_FORMAT_R10G10B10A2_UNORM,
                    D3D12_RESOURCE_FLAG_NONE, NATIVE_INPUT_STATE, target, L"native RGB10 color fixture"),
                "RGB10 fixture texture");
        }
        const uint32_t codes[8]{0, 1, 2, 511, 512, 1021, 1022, 1023};
        const auto write10 = [&](ID3D12Resource* texture, uint32_t rotation) {
          D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
          uint64_t length = 0;
          const auto desc = texture->GetDesc();
          gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, &length);
          auto data = gpu.Buffer(length, D3D12_HEAP_TYPE_UPLOAD);
          uint8_t* mapped_data = nullptr;
          Check(SUCCEEDED(data->Map(0, nullptr, reinterpret_cast<void**>(&mapped_data))), "RGB10 upload");
          std::memset(mapped_data, 0, static_cast<size_t>(length));
          for (uint32_t y = 0; y < 8; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(mapped_data + fp.Offset + y * fp.Footprint.RowPitch);
            for (uint32_t x = 0; x < 8; ++x) {
              row[x] = 0xc0000000u;
              for (uint32_t c = 0; c < 3; ++c) {
                row[x] |= codes[(x + y + c * 3 + rotation) % 8] << (c * 10);
              }
            }
          }
          data->Unmap(0, nullptr);
          const D3D12_TEXTURE_COPY_LOCATION from{.pResource = data.Get(),
              .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = fp};
          const D3D12_TEXTURE_COPY_LOCATION to{.pResource = texture,
              .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
          gpu.Transition(texture, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
          gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
          gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
          gpu.uploads.push_back(data);
        };
        write10(original10.Get(), 4);
        write10(hudless10.Get(), 2);
        write10(enhanced10.Get(), 0);
        gpu.Submit();
        const auto unchanged10 = pixels(enhanced10.Get(), NATIVE_INPUT_STATE);
        auto rgb10_input = color_input;
        rgb10_input.backbuffer = original10.Get();
        rgb10_input.hudless = hudless10.Get();
        auto* previous_color = ui_slot->color[0];
        ui_slot->color[0] = enhanced10.Get();
        Check(native::fg_service::PrepareNativeColorInputs(&ui_stream, ui_slot, rgb10_input),
              "RGB10 boundary fixture prepares without changing output format");
        native::fg_service::RecordNativeColorInputs(&ui_stream, ui_slot, gpu.list.Get(), rgb10_input);
        gpu.Submit();
        const auto h10 = read_unorm16(ui_slot->coupled_hudless);
        const auto u10 = read_unorm16(ui_slot->coupled_ui);
        for (uint32_t pixel = 0; pixel < 64; ++pixel) {
          const auto a = alphas[pixel % 8] * 257u;
          Check(u10[pixel * 4 + 3] == a, "RGB10 preserves the original UI alpha codes");
          for (uint32_t c = 0; c < 3; ++c) {
            const float expected = codes[(pixel % 8 + pixel / 8 + c * 3) % 8] / 1023.f;
            const float actual = (u10[pixel * 4 + c]
                + (1.f - a / 65535.f) * h10[pixel * 4 + c]) / 65535.f;
            Check(u10[pixel * 4 + c] <= a && std::abs(actual - expected) <= 2.f / 65535.f,
                  "RGB10 endpoints, unequal channels and both edit directions preserve legal color composition");
          }
        }
        Check(pixels(enhanced10.Get(), NATIVE_INPUT_STATE) == unchanged10,
              "all ten-bit NR output codes survive coupling bit for bit");
        ui_slot->color[0] = previous_color;
      }
      {
        // Coupled UI has needed only the backbuffer model so far. Losing
        // that UI must expose the known HUDLess role without a cold frame.
        gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Transition(hudless.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        seed();
        explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_UI, static_cast<ID3D12Resource*>(nullptr));
        explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
        const auto models_before_ui_loss = model_calls;
        const auto creates_before_ui_loss = next_handle;
        const auto submitted_before_ui_loss = native::native_fg_submitted_frames.load();
        auto* ui_loss_original = native::RunNativePreFg(gpu.list.Get(), &explicit_ui, ui_handle);
        Check(ui_loss_original == hudless.Get(),
              "losing explicit UI immediately records dual NR without HUDLess warmup");
        Check(model_calls == models_before_ui_loss + 2 && next_handle == creates_before_ui_loss,
              "known HUDLess model is resident before UI disappears; both roles evaluate without creation");
        auto* ui_loss_replacement = native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_HUDLess);
        Check(ui_loss_replacement != nullptr && ui_loss_replacement != hudless.Get(),
              "UI disappearance binds a private enhanced HUDLess output");
        expect_native_inputs(ui_loss_replacement);
        native::RestoreNativePreFg(gpu.list.Get(), &explicit_ui, ui_loss_original, true, ui_handle);
        Check(native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_Backbuffer) == backbuffer.Get()
                  && native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get()
                  && native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_UI) == nullptr,
              "UI disappearance restores original input bindings and preserves the absent UI binding");
        Check(native::native_fg_submitted_frames.load() == submitted_before_ui_loss,
              "dual NR recording after UI loss does not fabricate a submission");
        submit_native();
        Check(native::native_fg_result.load() == fg::Result::SUBMITTED
                  && native::native_fg_submitted_frames.load() == submitted_before_ui_loss + 1,
              "first dual NR frame after UI loss receives real queue submission proof");
        Check(pixels(backbuffer.Get(), NATIVE_INPUT_STATE) != std::vector<uint8_t>(256, 64)
                  && pixels(hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 96),
              "UI disappearance enhances the backbuffer while preserving original HUDLess pixels");
        explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_UI, opaque_ui.Get());
        std::cout << "PASS coupled UI disappearance immediately exposes resident HUDLess NR without a cold frame\n";
      }
      {
        funnel_accounting_tests::Restore substitutions;
        substitutions.Value(&native::ngx_slot_real[0]);
        substitutions.Value(&funnel_accounting_tests::result);
        substitutions.Value(&funnel_accounting_tests::delegate);
        substitutions.Atomic(&native::ngx_loader_published);
        substitutions.Atomic(&native::last_present_steady_ns);
        substitutions.Atomic(&native::lifecycle_tick_owed_ns);
        native::NgxLoaderSymbols loader;
        loader.nr_ready = loader.core_ready = true;
        native::ngx_loader_published.store(&loader);
        native::last_present_steady_ns.store(native::SteadyNowNs());
        native::lifecycle_tick_owed_ns.store(0);
        native::ngx_slot_real[0].evaluate = reinterpret_cast<void*>(funnel_accounting_tests::Evaluate);
        native::ngx_slot_real[0].evaluate_c = reinterpret_cast<void*>(funnel_accounting_tests::EvaluateC);
        funnel_accounting_tests::delegate = true;
        funnel_accounting_tests::result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
        Check(NVSDK_NGX_FAILED(native::HookedEvaluateFeatureCSlot<0>(
                  gpu.list.Get(), ui_handle, &explicit_ui, nullptr)),
              "delegated FG consumer really returns a failure");
        Check(native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get()
                  && native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_UI) == opaque_ui.Get(),
              "outer handoff owner restores both bindings before nested failure invalidates the cache");
        Check(ui_stream.cached == nullptr && native::native_fg_result.load() == fg::Result::FAILED,
              "failed delegated consumer invalidates the output and preserves a real failure verdict");
        gpu.Submit();
        explicit_ui.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
        Check(native::RunNativePreFg(gpu.list.Get(), &explicit_ui, ui_handle) == nullptr
                  && native::PreFgResource(&explicit_ui, NVSDK_NGX_DLSSG_Parameter_UI) == opaque_ui.Get(),
              "MFG cannot reuse a failed consumer's coupled colors");
      }
      native::ForgetSourceHandleLocked(ui_handle);
      std::cout << "PASS opaque explicit UI follows NR while source pixels and bindings remain protected\n";
    }
    {
      // One live FG feature may receive a different parameter block on its
      // next application frame without changing its image/history contract.
      auto frame_a = std::make_unique<renodx::addons::dlss5::bridge::OwnedParameters>();
      auto frame_b = std::make_unique<renodx::addons::dlss5::bridge::OwnedParameters>();
      for (auto* frame : {frame_a.get(), frame_b.get()}) {
        frame->Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
        frame->Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
        frame->Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      }
      frame_a->Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 1ull);
      frame_b->Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 2ull);
      const auto* stable_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF013});
      native::RegisterCreatedFeatureLocked(stable_handle, NVSDK_NGX_Feature_FrameGeneration, frame_a.get());
      const auto write_frame = [&](uint8_t back_value, uint8_t hudless_value) {
        gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Transition(hudless.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(backbuffer.Get(), back_value);
        gpu.Write(hudless.Get(), hudless_value);
        gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      };
      write_frame(64, 96);
      ID3D12Resource* frame_a_original = nullptr;
      for (uint32_t attempt = 0; attempt < 4 && frame_a_original == nullptr; ++attempt) {
        frame_a_original = native::RunNativePreFg(gpu.list.Get(), frame_a.get(), stable_handle);
        if (frame_a_original == nullptr) submit_native();
      }
      Check(frame_a_original == hudless.Get(), "stable FG handle parameter A reaches mature NR output");
      expect_native_inputs(native::PreFgResource(frame_a.get(), NVSDK_NGX_DLSSG_Parameter_HUDLess));
      native::RestoreNativePreFg(gpu.list.Get(), frame_a.get(), frame_a_original, true, stable_handle);
      Check(native::PreFgResource(frame_a.get(), NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
            "parameter A restores its original HUDLess binding");
      const auto submitted_before_a = native::native_fg_submitted_frames.load();
      submit_native();
      Check(native::native_fg_result.load() == fg::Result::SUBMITTED
                && native::native_fg_submitted_frames.load() == submitted_before_a + 1,
            "parameter A matures through a real queue-proven native submission");
      const auto frame_a_pixels = pixels(backbuffer.Get(), NATIVE_INPUT_STATE);
      Check(frame_a_pixels != std::vector<uint8_t>(256, 64)
                && pixels(hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 96),
            "parameter A enhances the backbuffer and preserves original HUDLess pixels");

      // The deterministic model outputs black RGB, preserving current alpha.
      // A different alpha makes an old-frame cache distinguishable from B.
      write_frame(160, 192);
      const auto models_before_b = model_calls;
      const auto creates_before_b = next_handle;
      const auto serial_before_b = native::native_fg_recording_serial.load();
      const auto submitted_before_b = native::native_fg_submitted_frames.load();
      auto* frame_b_original = native::RunNativePreFg(gpu.list.Get(), frame_b.get(), stable_handle);
      Check(frame_b_original == hudless.Get(),
            "same live FG handle accepts parameter B immediately without create-only warmup");
      Check(model_calls == models_before_b + 2 && next_handle == creates_before_b,
            "parameter pointer change evaluates both existing NR models without recreating them");
      Check(native::native_fg_result.load() == fg::Result::PREPARED
                && native::native_fg_recording_serial.load() == serial_before_b + 1
                && native::native_fg_submitted_frames.load() == submitted_before_b,
            "parameter B records a new application image without fabricating submission proof");
      auto* frame_b_replacement = native::PreFgResource(frame_b.get(), NVSDK_NGX_DLSSG_Parameter_HUDLess);
      Check(frame_b_replacement != nullptr && frame_b_replacement != hudless.Get(),
            "parameter B binds its private enhanced HUDLess input");
      expect_native_inputs(frame_b_replacement);
      native::RestoreNativePreFg(gpu.list.Get(), frame_b.get(), frame_b_original, true, stable_handle);
      Check(native::PreFgResource(frame_b.get(), NVSDK_NGX_DLSSG_Parameter_Backbuffer) == backbuffer.Get()
                && native::PreFgResource(frame_b.get(), NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get()
                && native::PreFgResource(frame_a.get(), NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
            "switching parameter objects preserves and restores original game bindings");
      submit_native();
      Check(native::native_fg_result.load() == fg::Result::SUBMITTED
                && native::native_fg_submitted_frames.load() == submitted_before_b + 1,
            "parameter B gains exactly one submission through the real queue hook");
      const auto frame_b_pixels = pixels(backbuffer.Get(), NATIVE_INPUT_STATE);
      Check(frame_b_pixels != frame_a_pixels, "parameter B cannot reuse the previous application image");
      for (size_t i = 0; i < frame_b_pixels.size(); ++i) {
        Check(frame_b_pixels[i] == (i % 4 == 3 ? 160 : 0),
              "parameter B output contains freshly evaluated RGB and current-frame original alpha");
      }
      Check(pixels(hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 192),
            "parameter B leaves original HUDLess source pixels untouched");
      frame_a->Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
      frame_a->Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 2ull);
      const auto models_before_pointer_mfg = model_calls;
      const auto submitted_before_pointer_mfg = native::native_fg_submitted_frames.load();
      auto* pointer_mfg_original = native::RunNativePreFg(gpu.list.Get(), frame_a.get(), stable_handle);
      Check(pointer_mfg_original == hudless.Get() && model_calls == models_before_pointer_mfg,
            "MFG may switch back to parameter A while reusing B's latest application result");
      native::RestoreNativePreFg(gpu.list.Get(), frame_a.get(), pointer_mfg_original, true, stable_handle);
      submit_native();
      Check(native::native_fg_submitted_frames.load() == submitted_before_pointer_mfg
                && pixels(backbuffer.Get(), NATIVE_INPUT_STATE) == frame_b_pixels
                && native::PreFgResource(frame_a.get(), NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
            "pointer-changing MFG preserves current-frame pixels, original binding and application count");
      const auto owner_key = std::pair{true, reinterpret_cast<uintptr_t>(&owner)};
      auto& resident = native::fg_service::streams.at(owner_key);
      Check(native::fg_service::native_bindings.at(stable_handle) == owner_key.second,
            "live FG handle binds restoration to its matched output owner");
      std::array<NVSDK_NGX_Handle*, 2> resident_models{};
      for (size_t i = 0; i < resident_models.size(); ++i) {
        resident_models[i] = native::features.at(resident.roles[i].Handle()).slots[0].handle;
        Check(resident_models[i] != nullptr, "output owner retains both mature model handles");
      }
      native::ForgetSourceHandleLocked(stable_handle);
      Check(native::fg_service::streams.contains(owner_key) && resident.cached == nullptr
                && resident.native_serial == 0
                && !native::fg_service::native_bindings.contains(stable_handle),
            "FG release retains the owner model pool but discards cached application RGB");
      for (size_t i = 0; i < resident_models.size(); ++i) {
        const auto& slot = native::features.at(resident.roles[i].Handle()).slots[0];
        Check(slot.handle == resident_models[i] && slot.pending_reset,
              "FG release preserves resident models and requires fresh temporal history");
      }

      const auto* recreated_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF014});
      native::RegisterCreatedFeatureLocked(recreated_handle, NVSDK_NGX_Feature_FrameGeneration, frame_b.get());
      write_frame(208, 224);
      const auto models_before_recreate = model_calls;
      const auto creates_before_recreate = next_handle;
      const auto resets_before_recreate = model_resets.size();
      const auto submitted_before_recreate = native::native_fg_submitted_frames.load();
      auto* recreated_original = native::RunNativePreFg(gpu.list.Get(), frame_b.get(), recreated_handle);
      Check(recreated_original == hudless.Get() && model_calls == models_before_recreate + 2
                && next_handle == creates_before_recreate,
            "new FG handle on the same output owner immediately evaluates resident NR without warmup");
      Check(native::fg_service::native_bindings.at(recreated_handle) == owner_key.second,
            "new FG handle restores through the same resident output owner");
      Check(model_resets.size() == resets_before_recreate + 2
                && model_resets[resets_before_recreate] == 1
                && model_resets[resets_before_recreate + 1] == 1,
            "first application under the new FG handle resets both retained model histories");
      Check(native::native_fg_submitted_frames.load() == submitted_before_recreate,
            "recreated FG recording does not fabricate a native submission");
      expect_native_inputs(native::PreFgResource(frame_b.get(), NVSDK_NGX_DLSSG_Parameter_HUDLess));
      native::RestoreNativePreFg(gpu.list.Get(), frame_b.get(), recreated_original, true, recreated_handle);
      Check(native::PreFgResource(frame_b.get(), NVSDK_NGX_DLSSG_Parameter_Backbuffer) == backbuffer.Get()
                && native::PreFgResource(frame_b.get(), NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
            "recreated FG restores the current game's original resource bindings");
      submit_native();
      Check(native::native_fg_result.load() == fg::Result::SUBMITTED
                && native::native_fg_submitted_frames.load() == submitted_before_recreate + 1,
            "new FG handle's first application gains its own real submission proof");
      const auto recreated_pixels = pixels(backbuffer.Get(), NATIVE_INPUT_STATE);
      Check(recreated_pixels != frame_a_pixels && recreated_pixels != frame_b_pixels,
            "new FG handle cannot serve either cached image from the released feature");
      for (size_t i = 0; i < recreated_pixels.size(); ++i) {
        Check(recreated_pixels[i] == (i % 4 == 3 ? 208 : 0),
              "new FG handle enhances the fresh application RGB while preserving its current alpha");
      }
      Check(pixels(hudless.Get(), NATIVE_INPUT_STATE) == std::vector<uint8_t>(256, 224),
            "recreated FG preserves the new application's original HUDLess pixels");
      native::native_fg_owns.store(true);
      native::native_fg_owner = recreated_handle;
      native::enabled.store(false);
      Check(renodx::addons::dlss5::ComputeNrVerdict(native::CollectFunnelInputs()).state
                == renodx::addons::dlss5::NrState::kOff,
            "mid-MFG re-enable starts from a truthful Off verdict");
      native::enabled.store(true);
      native::RecreateFeatures();
      Check(renodx::addons::dlss5::ComputeNrVerdict(native::CollectFunnelInputs()).IsFgPreparing(),
            "NR reconfiguration publishes preparation before the first new FG evaluate");
      const auto reenable_models = model_calls;
      const auto reenable_submissions = native::native_fg_submitted_frames.load();
      frame_b->Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
      Check(native::RunNativePreFg(gpu.list.Get(), frame_b.get(), recreated_handle) == nullptr
                && native::native_fg_result.load() == fg::Result::PREPARED
                && model_calls == reenable_models
                && native::native_fg_submitted_frames.load() == reenable_submissions,
            "reenabling mid-MFG waits for the next base frame without warning or cached RGB");
      frame_b->Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      // Normal output-owner retirement is the lifetime boundary for the pool.
      // This is the final scenario; no later test uses this PresentStream.
      native::RetirePresentStream(nullptr);
      Check(!native::present_streams.contains(nullptr) && !native::fg_service::streams.contains(owner_key)
                && !native::fg_service::native_bindings.contains(recreated_handle),
            "normal PresentStream retirement removes its resident native model pool");
      for (auto* model : resident_models) {
        Check(std::none_of(native::features.begin(), native::features.end(), [&](const auto& entry) {
          return std::any_of(std::begin(entry.second.slots), std::end(entry.second.slots),
                             [&](const auto& slot) { return slot.handle == model; });
        }), "retired output owner leaves no active resident model handle");
      }
      native::ForgetSourceHandleLocked(recreated_handle);
      std::cout << "PASS live FG handle retains NR across parameter objects with fresh output and real submissions\n";
      std::cout << "PASS output owner retains reset NR models across FG recreation and releases them on retirement\n";
    }
    if (info != nullptr) {
      for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
        SIZE_T bytes = 0;
        info->GetMessage(i, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "debug message read");
        if (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR || message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION) {
          ++state_errors;
          std::cerr << "D3D12 ERROR id=" << message->ID << ' ' << message->pDescription << '\n';
        }
      }
    }
    std::cout << "Native state evidence: game barriers=" << observed_barriers << " errors=" << state_errors << '\n';
    Check(observed_barriers != 0, "passthrough observer saw real game-input barriers");
    Check(state_errors == 0, "native FG inputs and final restoration must satisfy public NPS contract");
    std::cout << "PASS public NPS input state and final restoration\n";
    Check(scale_errors == 0, "Auto must preserve declared FG pixel scale; explicit Normalized retains dimension scaling");
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}

int RunNativeOwnerIdleTest() {
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu;
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    if (debug != nullptr) Check(SUCCEEDED(gpu.device.As(&info)), "idle test debug queue");
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::hook_point.store(native::kHookPresent);
    native::present_pre_fg.store(1);
    native::present_guides.store(native::kPresentGuidesNever);
    native::stack_passes.store(1);
    native::codec_mode.store(0);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = CreateModel;
    native::direct_api.evaluate = EvaluateModel;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = renodx::addons::dlss5::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = renodx::addons::dlss5::bridge::DestroyOwnedParameters;
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "idle test real queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "idle test real list hooks");
    const auto submit = [&] {
      Check(SUCCEEDED(gpu.list->Close()), "idle test close");
      ID3D12CommandList* lists[]{gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(1, lists);
      Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "idle test signal");
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "idle test event");
      const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
      const auto wait = SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event);
      Check(wait == WAIT_OBJECT_0, "idle test bounded GPU completion");
      Check(SUCCEEDED(gpu.allocator->Reset()), "idle test allocator reset");
      Check(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)), "idle test list reset");
      submission::PruneCompletedGenerations();
      gpu.uploads.clear();
    };
    submit();
    auto backbuffer = gpu.Texture();
    auto hudless = gpu.Texture();
    gpu.Write(backbuffer.Get(), 64);
    gpu.Write(hudless.Get(), 96);
    gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    auto& owner = native::present_streams[nullptr];
    owner.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    owner.backbuffer_width = owner.backbuffer_height = 8;
    owner.backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    owner.prefg_target_valid = true;
    owner.prefg_target.diagnostic.bypass_host_look = true;
    owner.prefg_target.pass_transfer_strength[0] = 1.f;
    owner.prefg_target.pass_color_strength[0] = 1.f;
    renodx::addons::dlss5::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF015});
    native::RegisterCreatedFeatureLocked(handle, NVSDK_NGX_Feature_FrameGeneration, &parameters);
    ID3D12Resource* original = nullptr;
    for (uint32_t attempt = 0; attempt < 4 && original == nullptr; ++attempt) {
      original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle);
      if (original == nullptr) submit();
    }
    Check(original == hudless.Get(), "idle test matures both native roles");
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true, handle);
    submit();
    Check(native::native_fg_result.load() == fg::Result::SUBMITTED, "idle test starts with real native submission");
    auto& resident = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
    std::array<const NVSDK_NGX_Handle*, 2> role_handles{resident.roles[0].Handle(), resident.roles[1].Handle()};
    std::array<NVSDK_NGX_Handle*, 2> model_handles{};
    for (size_t i = 0; i < role_handles.size(); ++i) {
      model_handles[i] = native::features.at(role_handles[i]).slots[0].handle;
      Check(model_handles[i] != nullptr, "idle test native models are resident before waiting");
    }

    // Ordinary streams are controls: the dormant one must still lose its
    // model, while the recently rendered one makes idle retirement eligible.
    native::PresentStream dormant, active;
    auto dormant_color = gpu.Texture();
    auto active_color = gpu.Texture();
    auto final_color = gpu.Texture();
    native::max_worksets.store(6);
    for (auto* color : {dormant_color.Get(), active_color.Get(), final_color.Get()}) {
      gpu.Write(color, 80);
      gpu.Transition(color, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    }
    native::FeatureState contract;
    contract.input_width = contract.input_height = 8;
    contract.create_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    contract.has_motion_scale_x = contract.has_motion_scale_y = true;
    contract.motion_scale_x = contract.motion_scale_y = 8.f;
    const auto record_control = [&](native::PresentStream* stream, ID3D12Resource* color, bool neutral = false) {
      native::FillPresentBlock(stream, color, resident.roles[0].neutral_motion,
          resident.roles[0].neutral_depth, contract, 8, 8, 1.f, 0, neutral);
      auto target = owner.prefg_target;
      target.workset_key = reinterpret_cast<const ID3D12Resource*>(stream);
      target.output_state = NATIVE_INPUT_STATE;
      target.domain = (stream == &owner ? renodx::addons::dlss5::present_restore_scope::Domain::FINAL_PRESENT
                                        : renodx::addons::dlss5::present_restore_scope::Domain::OTHER);
      native::NrRecording recording;
      Check(native::ProcessInline(gpu.list.Get(), stream->Handle(neutral), &stream->parameters, nullptr, &target, &recording),
            "idle test ordinary control records through ProcessInline");
      return recording;
    };
    record_control(&dormant, dormant_color.Get());
    record_control(&active, active_color.Get());
    record_control(&owner, final_color.Get());
    record_control(&owner, final_color.Get(), true);
    submit();
    const auto* final_handle = owner.Handle();
    auto* final_model = native::features.at(final_handle).slots[0].handle;
    Check(final_model != nullptr, "matched owner already has a Final Present model before idle");
    const auto* neutral_final_handle = owner.Handle(true);
    auto* neutral_final_model = native::features.at(neutral_final_handle).slots[0].handle;
    Check(neutral_final_model != nullptr && neutral_final_model != final_model,
          "matched owner has a distinct neutral Final Present model before idle");
    Check(native::worksets.size() == 6, "idle test has two native, two owner Final Present and two ordinary worksets");
    const auto wait_started = native::SteadyNowNs();
    Sleep(static_cast<DWORD>(native::kWorksetIdleRetireNs / 1'000'000 + 100));
    Check(native::SteadyNowNs() - wait_started >= native::kWorksetIdleRetireNs,
          "idle test waits actual policy time without altering workset timestamps");
    record_control(&active, active_color.Get());
    submit();
    native::RetireSupersededWorksets(native::SteadyNowNs());
    for (size_t i = 0; i < role_handles.size(); ++i) {
      Check(!native::worksets.contains({role_handles[i], reinterpret_cast<const ID3D12Resource*>(&resident.roles[i])}),
            "idle native scratch is still retired");
      Check(native::features.at(role_handles[i]).slots[0].handle == model_handles[i],
            "live native output owner must retain its model after actual idle retirement");
    }
    Check(native::features.at(dormant.Handle()).slots[0].handle == nullptr,
          "ordinary dormant stream still releases its model");
    Check(native::features.at(active.Handle()).slots[0].handle != nullptr,
          "recent ordinary stream keeps its model");
    Check(!native::worksets.contains({final_handle, reinterpret_cast<const ID3D12Resource*>(&owner)})
              && native::features.at(final_handle).slots[0].handle == final_model,
          "matched owner Final Present scratch retires while its existing model stays resident");
    Check(!native::worksets.contains({neutral_final_handle, reinterpret_cast<const ID3D12Resource*>(&owner)})
              && native::features.at(neutral_final_handle).slots[0].handle == neutral_final_model,
          "matched owner neutral Final Present scratch retires while its model stays resident");
    const auto creates_before_final_resume = next_handle;
    const auto models_before_final_resume = model_calls;
    const auto resets_before_final_resume = model_resets.size();
    const auto final_resume = record_control(&owner, final_color.Get());
    Check(final_resume.output_ready && next_handle == creates_before_final_resume && model_calls == models_before_final_resume + 1
              && model_resets.size() == resets_before_final_resume + 1 && model_resets.back() == 1,
          "same owner Final Present immediately evaluates its retained model with Reset instead of a cold frame");
    submit();
    const auto creates_before_neutral_resume = next_handle;
    const auto calls_before_neutral_resume = model_calls;
    const auto neutral_resume = record_control(&owner, final_color.Get(), true);
    Check(neutral_resume.output_ready && next_handle == creates_before_neutral_resume
              && model_calls == calls_before_neutral_resume + 1 && model_resets.back() == 1
              && model_evaluated_handles.back() == neutral_final_model,
          "neutral Final Present immediately evaluates its retained reset model after actual idle retirement");
    submit();
    const auto creates_before_resume = next_handle;
    const auto models_before_resume = model_calls;
    const auto resets_before_resume = model_resets.size();
    gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Transition(hudless.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
    gpu.Write(backbuffer.Get(), 160);
    gpu.Write(hudless.Get(), 192);
    gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle);
    Check(original == hudless.Get() && next_handle == creates_before_resume && model_calls == models_before_resume + 2,
          "native resume recreates scratch and evaluates both resident models without a cold frame");
    Check(model_resets.size() == resets_before_resume + 2
              && model_resets[resets_before_resume] == 1 && model_resets[resets_before_resume + 1] == 1,
          "scratch retirement resets retained model histories before resume");
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true, handle);
    submit();
    for (auto* resource : {backbuffer.Get(), hudless.Get()}) {
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      const auto desc = resource->GetDesc();
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      auto readback = gpu.Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
      gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = resource,
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = readback.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      gpu.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
      gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
      submit();
      uint8_t* mapped = nullptr;
      Check(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "idle resume readback");
      for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 32; ++x) {
          const auto expected = resource == hudless.Get() ? 192 : (x % 4 == 3 ? 160 : 0);
          Check(mapped[footprint.Offset + y * footprint.Footprint.RowPitch + x] == expected,
                "idle resume produces fresh NR pixels and preserves the current original HUDLess input");
        }
      }
      readback->Unmap(0, nullptr);
    }
    ++native::configuration_generation;
    const auto creates_before_contract = next_handle;
    Check(native::RunNativePreFg(gpu.list.Get(), &parameters, handle) == nullptr
              && next_handle > creates_before_contract,
          "incompatible configuration still rebuilds resident native models");
    submit();
    const auto owner_context = reinterpret_cast<uintptr_t>(&owner);
    native::RetirePresentStream(nullptr);
    Check(!native::fg_service::streams.contains({true, owner_context}),
          "actual output owner retirement removes native pool");
    for (auto* role_handle : role_handles) {
      Check(!native::features.contains(role_handle), "actual owner retirement removes native model states");
    }
    if (info != nullptr) {
      for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
        SIZE_T bytes = 0;
        info->GetMessage(i, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "idle test debug message");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                  && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
      }
    }
    std::cout << "PASS native owner idle: actual 5 s retirement, scratch freed, models retained, immediate resume, "
                 "both same-owner Final Present handles resume, ordinary retirement, incompatible reconfigure and owner teardown\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL native owner idle: " << error.what() << '\n';
    return 1;
  }
}

int RunNativeOptionsResumeTest(bool delayed_options) {
  try {
    if (delayed_options) {
      namespace input = renodx::addons::dlss5::fg::input;
      namespace reflex = renodx::addons::dlss5::fg::native_reflex;
      namespace hooks = renodx::addons::dlss5::fg::native_options::internal;
      struct FakeFrameToken : sl::FrameToken {
        explicit FakeFrameToken(uint32_t value) : token(value) {}
        operator uint32_t() const override { return token; }
        uint32_t token;
      };
      using sl::ReflexMode;
      static ReflexMode native_mode;
      static unsigned waits, statistics, marks;
      static reflex::FrameIds ids;
      funnel_accounting_tests::Restore substitutions;
      substitutions.Value(&hooks::reflex_sleep.options);
      substitutions.Value(&hooks::reflex_sleep.sleep);
      substitutions.Value(&hooks::reflex_sleep.requested);
      substitutions.Value(&hooks::reflex_sleep.yielded);
      substitutions.Value(&hooks::pcl_marker.real);
      hooks::reflex_sleep.options = +[](const sl::ReflexOptions& value) {
        native_mode = value.mode;
        return sl::Result::eOk;
      };
      hooks::reflex_sleep.sleep = +[](const sl::FrameToken&) {
        if (native_mode != ReflexMode::eOff) ++waits;
        ++statistics;
        return sl::Result::eOk;
      };
      hooks::pcl_marker.real = +[](sl::PCLMarker, const sl::FrameToken&) {
        ++statistics;
        return sl::Result::eOk;
      };
      auto& route = input::route;
      route.Configure(input::Source::DLSS_G);
      route.Attach(3);
      route.Complete(route.Begin(input::Source::DLSS_G, 0), true, true);
      sl::ReflexOptions request;
      request.mode = ReflexMode::eLowLatencyWithBoost;
      Check(hooks::HookedGameReflexOptions(request) == sl::Result::eOk, "game requested Reflex");
      Check(hooks::HookedGameReflexSleep(FakeFrameToken{0}) == sl::Result::eOk && waits == 1 && statistics == 1,
            "without a matched XeMFG owner preserve original Sleep");
      ids.Confirm(0, 6);
      reflex::target.Bind(&ids, +[](void*, const input::Lease&, uint32_t token, reflex::Yield yield) noexcept {
        if (!yield()) return reflex::WaitResult::ORIGINAL;
        auto* slot = ids.Reserve(token, 7);
        if (slot == nullptr) return reflex::WaitResult::ORIGINAL;
        if (!slot->attempted) {
          slot->attempted = true;
          slot->slept = token != 2;
          ++waits;
        }
        return slot->slept ? reflex::WaitResult::TRANSFERRED : reflex::WaitResult::FAILED_AFTER_TRANSFER;
      }, +[](void*, const input::Lease&, uint32_t token, uint8_t phase) noexcept {
        if (ids.Find(token) && phase == 0) ++marks;
      });
      hooks::HookedGameReflexSleep(FakeFrameToken{1});
      hooks::HookedGameReflexSleep(FakeFrameToken{1});
      hooks::HookedPCLMarker(sl::PCLMarker::eSimulationStart, FakeFrameToken{1});
      hooks::HookedPCLMarker(sl::PCLMarker::ePresentStart, FakeFrameToken{1});
      Check(native_mode == ReflexMode::eOff && waits == 2 && statistics == 5 && marks == 1
                && ids.Present(1, 7) == 7 && ids.Present(9, 7) == 7,
            "one wait with unchanged PCL and an exact token, no duplicate SDK Present marker");
      hooks::HookedGameReflexSleep(FakeFrameToken{2});
      Check(native_mode == request.mode && waits == 3 && statistics == 6 && ids.Present(2, 8) == 8,
            "a failed Intel attempt does not also wait in Reflex for that token");
      request.frameLimitUs = 16000;
      hooks::HookedGameReflexOptions(request);
      hooks::HookedGameReflexSleep(FakeFrameToken{3});
      Check(native_mode == request.mode && waits == 4 && ids.Find(3) == nullptr, "keep an explicit native cap");
      request.frameLimitUs = 0;
      hooks::HookedGameReflexOptions(request);
      hooks::HookedGameReflexSleep(FakeFrameToken{4});
      route.Detach(3);
      hooks::HookedGameReflexSleep(FakeFrameToken{5});
      Check(native_mode == request.mode && waits == 6 && ids.Find(5) == nullptr, "restore Reflex after losing the exact output");
      reflex::FrameIds split;
      split.Confirm(540, 777);
      auto* ahead = split.Reserve(542, 778);
      Check(ahead != nullptr && ahead->id == 779, "game thread starts two tokens ahead");
      ahead->slept = true;
      Check(split.Present(541, 778) == 778 && split.Present(542, 779) == 779,
            "a future reservation never skips the older render thread's present ID");
      request.mode = ReflexMode::eOff;
      hooks::HookedGameReflexOptions(request);
      hooks::HookedGameReflexSleep(FakeFrameToken{6});
      Check(native_mode == ReflexMode::eOff && waits == 6, "honor the game's Reflex Off");
      namespace clock = renodx::addons::dlss5::temporal_backend::sl_game;
      substitutions.Atomic(&clock::output_reflex);
      substitutions.Atomic(&clock::game_limit_us);
      substitutions.Atomic(&clock::game_boost);
      request.mode = ReflexMode::eLowLatencyWithBoost;
      request.frameLimitUs = 8621;
      hooks::HookedGameReflexOptions(request);
      const auto before = statistics;
      clock::output_reflex.store(true);
      hooks::HookedGameReflexSleep(FakeFrameToken{7});
      Check(clock::game_boost.load() && clock::game_limit_us.load() == 8621 && statistics == before && waits == 6,
            "private DLSS-G keeps Boost and cap without an extra game Reflex or XeLL wait");
      clock::output_reflex.store(false);
      hooks::HookedGameReflexSleep(FakeFrameToken{8});
      Check(statistics == before + 1 && waits == 7, "return Sleep to the game after private output stops");
      reflex::target.Unbind(&ids);
      route.Configure(input::Source::NEXUS);
      std::cout << "NR_RELEASE_PARITY native-fg-input reflex wait=single token=matched stats=retained native=restored\n";
    }
    {
      namespace input = renodx::addons::dlss5::fg::input;
      namespace options = renodx::addons::dlss5::fg::native_options;
      funnel_accounting_tests::Restore substitutions;
      substitutions.Value(&options::internal::state.real);
      substitutions.Atomic(&options::internal::options_changed);
      options::internal::options_changed.store(nullptr);
      static sl::DLSSGMode sent;
      static auto status = sl::Result::eOk;
      options::internal::state.real = +[](const sl::ViewportHandle&, const sl::DLSSGOptions& request) {
        sent = request.mode;
        return status;
      };
      sl::DLSSGOptions on;
      on.mode = sl::DLSSGMode::eOn;
      const auto call = [&](uint32_t view) {
        Check(options::internal::HookedSetOptions(sl::ViewportHandle{view}, on) == status, "preserve SDK status");
      };
      auto& route = input::route;
      substitutions.Atomic(&native::independent_fg_enabled);
      substitutions.Atomic(&native::temporal_guide_estimation_enabled);
      native::independent_fg_enabled.store(1);
      native::temporal_guide_estimation_enabled.store(false);
      route.Configure(input::Source::NEXUS);
      Check(!native::EffectiveIndependentFgEnabled(), "preserve dormant legacy FG without an explicit input");
      route.Configure(input::Source::DLSS_G);
      Check(native::EffectiveIndependentFgEnabled(), "a selected game protocol needs no estimation");
      native::temporal_guide_estimation_enabled.store(true);
      Check(!native::EstimatedIndependentFgEnabled(), "a native input never starts a second estimated Vulkan provider");
      call(0);
      Check(sent == on.mode && !route.Current(), "leave game untouched when no receiver was created");
      route.Attach(41, 91);
    namespace rate = renodx::addons::dlss5::output_framerate;
    constexpr uintptr_t foreign_images[] = {0x201, 0x202};
    constexpr uintptr_t local_images[] = {0x101, 0x102};
    rate::RegisterPresentOutput(302, 301, 42, foreign_images);
    rate::RegisterPresentOutput(303, 301, 41, local_images);
    Check(rate::BindNativeOutputFromSource(2, {.handle = 22, .generation = 1, .device = 301,
                                               .resource = foreign_images[0], .resource_generation = 1}),
          "bind a second registered swap chain before any viewport claims the frontend");
    call(2);
    Check(sent == on.mode && !route.Current(), "a known foreign viewport stays on when it arrives first");
    Check(rate::BindNativeOutputFromSource(0, {.handle = 23, .generation = 1, .device = 301,
                                               .resource = local_images[0], .resource_generation = 1}),
          "the matching registered swap chain retains the handover");
      Check(!route.Begin(input::Source::DLSS_G, 2, 92), "a foreign swap chain cannot suppress game interpolation");
      call(0);
      const auto first = route.Current();
      Check(sent == sl::DLSSGMode::eOff && on.mode == sl::DLSSGMode::eOn && first.frontend == 41,
            "native interpolation yields to the attached frontend; game request unchanged");
      call(1);
      Check(sent == on.mode && route.Current() == first, "a different viewport cannot take this lease");
      call(0);
      Check(route.Current() == first, "repeated options keep current frame history");
      route.Detach(41, true);
      Check(route.Current() && route.Current() != first, "resize expires resources without dropping enabled game mode");
      status = sl::Result::eErrorInvalidParameter;
      call(0);
      Check(!route.Current(), "failed SDK handoff cannot generate");
      status = sl::Result::eOk;
      call(0);
      const auto stale = route.Current();
      on.mode = sl::DLSSGMode::eOff;
      call(0);
      route.Complete(stale, true, true);
      Check(!route.Current(), "off cannot be undone by a late receipt");
    rate::DestroyPresentOutput(302);
    rate::DestroyPresentOutput(303);
      std::cout << "NR_RELEASE_PARITY native-fg-input handover owner=single unrelated=unchanged"
                   " resize=new-generation failed=inactive stale=ignored\n";
      route.Configure(input::Source::NEXUS);
    }
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu;
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    if (debug != nullptr) Check(SUCCEEDED(gpu.device.As(&info)), "options test debug queue");
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::hook_point.store(native::kHookPresent);
    native::present_pre_fg.store(1);
    native::present_guides.store(native::kPresentGuidesNever);
    native::stack_passes.store(1);
    native::codec_mode.store(0);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = CreateModel;
    native::direct_api.evaluate = EvaluateModel;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = renodx::addons::dlss5::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = renodx::addons::dlss5::bridge::DestroyOwnedParameters;
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "options test real queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "options test real list hooks");
    const auto submit = [&](bool preserve_proofs = false) {
      Check(SUCCEEDED(gpu.list->Close()), "options test close");
      ID3D12CommandList* lists[]{gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(1, lists);
      Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "options test signal");
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "options test event");
      const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
      const auto wait = SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event);
      Check(wait == WAIT_OBJECT_0, "options test bounded GPU completion");
      Check(SUCCEEDED(gpu.allocator->Reset()), "options test allocator reset");
      Check(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)), "options test list reset");
      if (preserve_proofs) {
        const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
        native::PruneCompletedSubmissionUses();
      } else {
        submission::PruneCompletedGenerations();
      }
      gpu.uploads.clear();
    };
    submit();
    auto backbuffer = gpu.Texture();
    auto hudless = gpu.Texture();
    gpu.Write(backbuffer.Get(), 64);
    gpu.Write(hudless.Get(), 96);
    gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    auto& owner = native::present_streams[nullptr];
    owner.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    owner.backbuffer_width = owner.backbuffer_height = 8;
    owner.backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    owner.prefg_target_valid = true;
    owner.prefg_target.diagnostic.bypass_host_look = true;
    owner.prefg_target.pass_transfer_strength[0] = 1.f;
    owner.prefg_target.pass_color_strength[0] = 1.f;
    struct RestoreParameters final : NVSDK_NGX_Parameter {
      renodx::addons::dlss5::bridge::OwnedParameters values;
      ID3D12Resource* reject_hudless = nullptr;
      uint32_t rejected_restores = 0;
#define FORWARD_PARAMETER(Type) \
      void Set(const char* name, Type value) override { values.Set(name, value); } \
      NVSDK_NGX_Result Get(const char* name, Type* out) const override { return values.Get(name, out); }
      FORWARD_PARAMETER(unsigned long long)
      FORWARD_PARAMETER(float)
      FORWARD_PARAMETER(double)
      FORWARD_PARAMETER(unsigned int)
      FORWARD_PARAMETER(int)
      FORWARD_PARAMETER(ID3D11Resource*)
#undef FORWARD_PARAMETER
      void Set(const char* name, ID3D12Resource* value) override {
        if (reject_hudless != nullptr && value == reject_hudless
            && std::strcmp(name, NVSDK_NGX_DLSSG_Parameter_HUDLess) == 0) {
          ++rejected_restores;
          return;
        }
        values.Set(name, value);
      }
      NVSDK_NGX_Result Get(const char* name, ID3D12Resource** out) const override { return values.Get(name, out); }
      void Set(const char* name, void* value) override { values.Set(name, value); }
      NVSDK_NGX_Result Get(const char* name, void** out) const override { return values.Get(name, out); }
      void Reset() override { values.Reset(); }
    } parameters;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 3u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 1ull);
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF016});
    native::RegisterCreatedFeatureLocked(handle, NVSDK_NGX_Feature_FrameGeneration, &parameters);
    native::native_fg_owner = handle;
    native::native_fg_owns.store(true);
    ID3D12Resource* original = nullptr;
    for (uint32_t attempt = 0; attempt < 4 && original == nullptr; ++attempt) {
      original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle);
      if (original == nullptr) submit();
    }
    Check(original == hudless.Get(), "options test begins with mature dual NR output");
    native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true, handle);
    submit();
    const auto submitted_before_off = native::native_fg_submitted_frames.load();
    Check(native::native_fg_result.load() == fg::Result::SUBMITTED && submitted_before_off != 0,
          "options test starts with a real submitted application image");
    const auto read_pixels = [&](ID3D12Resource* resource, uint8_t rgb, uint8_t alpha, bool required = true) {
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      const auto desc = resource->GetDesc();
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      auto readback = gpu.Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
      gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      const D3D12_TEXTURE_COPY_LOCATION source{.pResource = resource,
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION destination{.pResource = readback.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      gpu.list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
      gpu.Transition(resource, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
      submit();
      uint8_t* mapped = nullptr;
      Check(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "options resume readback");
      bool matches = true;
      for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 32; ++x) {
          matches &= mapped[footprint.Offset + y * footprint.Footprint.RowPitch + x] == (x % 4 == 3 ? alpha : rgb);
        }
      }
      if (!required) {
        std::cout << "DELAYED GPU rgb/alpha=" << unsigned(mapped[footprint.Offset]) << '/'
                  << unsigned(mapped[footprint.Offset + 3]) << " expected=" << unsigned(rgb) << '/'
                  << unsigned(alpha) << '\n';
      }
      readback->Unmap(0, nullptr);
      if (required) Check(matches, "options resume uses current pixels and never republishes pre-Off RGB");
      return matches;
    };
    unsigned delayed_failures = 0;
    if (delayed_options) {
      // SetOptions is actioned by the following application Present. A valid
      // old-mode NGX evaluate may therefore run after the request returns.
      namespace options = renodx::addons::dlss5::fg::native_options;
      funnel_accounting_tests::Restore substitutions;
      substitutions.Value(&native::ngx_slot_real[0]);
      substitutions.Atomic(&native::ngx_loader_published);
      substitutions.Atomic(&native::last_present_steady_ns);
      substitutions.Atomic(&native::lifecycle_tick_owed_ns);
      substitutions.Value(&options::internal::state.real);
      substitutions.Atomic(&options::internal::options_changed);
      substitutions.Atomic(&options::internal::decisions_ready);
      substitutions.Atomic(&xefg::internal::requested);
      substitutions.Atomic(&xefg::internal::owns_stream);
      substitutions.Value(&native::native_sdk_present_input);
      substitutions.Value(&native::native_passthrough_input);
      substitutions.Value(&native::native_passthrough_identity);
      int opaque_output = 0;
      int other_output = 0;
      uint64_t sdk_decision_id = 1000;
      owner.native_output_identity = &opaque_output;
      owner.native_route_id = 71;
      native::NgxLoaderSymbols loader;
      loader.nr_ready = loader.core_ready = true;
      native::ngx_loader_published.store(&loader);
      native::last_present_steady_ns.store(native::SteadyNowNs());
      native::lifecycle_tick_owed_ns.store(0);
      static std::function<void(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*,
          const NVSDK_NGX_Parameter*)> consume;
      static NVSDK_NGX_Result consumer_result = NVSDK_NGX_Result_Success;
      uint32_t consumer_calls = 0;
      std::function<void()> before_sdk_return;
      std::vector<ComPtr<ID3D12Resource>> consumed_hudless;
      std::vector<ComPtr<ID3D12Resource>> consumed_backbuffers;
      std::vector<ComPtr<ID3D12Resource>> consumed_ui;
      consume = [&](ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* feature,
                    const NVSDK_NGX_Parameter* input) {
        Check(list != nullptr && list == gpu.list.Get() && feature == handle && input == &parameters,
              "delayed options real FG consumer receives the registered handle and valid non-null list");
        Check(native::PreFgResource(input, NVSDK_NGX_DLSSG_Parameter_Backbuffer) == backbuffer.Get(),
              "delayed options real FG consumer retains the original backbuffer binding");
        ++consumer_calls;
        consumed_hudless.emplace_back(native::PreFgResource(input, NVSDK_NGX_DLSSG_Parameter_HUDLess));
        consumed_ui.emplace_back(native::PreFgResource(input, NVSDK_NGX_DLSSG_Parameter_UI));
        auto snapshot = gpu.Texture();
        gpu.Transition(snapshot.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        native::fg_service::CopyColor(list, snapshot.Get(), NATIVE_INPUT_STATE, backbuffer.Get(), NATIVE_INPUT_STATE);
        consumed_backbuffers.push_back(std::move(snapshot));
        if (before_sdk_return) before_sdk_return();
      };
      native::ngx_slot_real[0].evaluate_c = reinterpret_cast<void*>(+[](
          ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* feature,
          const NVSDK_NGX_Parameter* input, PFN_NVSDK_NGX_ProgressCallback_C) -> NVSDK_NGX_Result {
        consume(list, feature, input);
        return consumer_result;
      });
      native::ngx_slot_real[0].evaluate = reinterpret_cast<void*>(+[](
          ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* feature,
          const NVSDK_NGX_Parameter* input, PFN_NVSDK_NGX_ProgressCallback) -> NVSDK_NGX_Result {
        consume(list, feature, input);
        return consumer_result;
      });
      options::internal::state.real = +[](const sl::ViewportHandle&, const sl::DLSSGOptions&) {
        return sl::Result::eOk;
      };
      options::Configure(native::OnNativeFgOptions);
      options::internal::decisions_ready.store(true);
      const auto check = [&](bool ok, const char* message) {
        std::cout << "DELAYED " << (ok ? "PASS " : "FAIL ") << message << '\n';
        if (!ok) ++delayed_failures;
      };
      ComPtr<ID3D12Resource> separate_real;
      Check(native::CreateScratchTexture(gpu.device.Get(), 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM,
          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
          &separate_real, L"FG test independent real output"), "separate FG real output");
      const auto late_copy = [&] {
        // Streamline may record its real-frame copy after NGX evaluate has
        // returned. This consumer is outside both production wrappers.
        auto snapshot = gpu.Texture();
        gpu.Transition(snapshot.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        native::fg_service::CopyColor(gpu.list.Get(), snapshot.Get(), NATIVE_INPUT_STATE,
                                     backbuffer.Get(), NATIVE_INPUT_STATE);
        return snapshot;
      };
      const auto check_scope = [&](const void* identity, bool captured, bool failed_without_guides = false) {
        const auto& input = native::native_sdk_present_input;
        check(input.decision_id == sdk_decision_id && input.decision_id != 0,
              "wrapper preserves the current nonzero SDK decision ID");
        if (captured) {
          const auto& stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
          check(input.identity == identity && input.owner == &owner && input.route_id == owner.native_route_id
                    && input.backbuffer == backbuffer.Get() && stream.cached != nullptr
                    && input.marker == stream.cached->color[0] && input.serial != 0 && input.serial == stream.native_serial,
                "successful wrapper associates SDK scope with this owner, output, B, marker and NR serial");
        } else if (failed_without_guides) {
          check(input.identity == identity && input.owner == &owner && input.route_id == owner.native_route_id
                    && input.backbuffer == backbuffer.Get() && input.guides_unavailable
                    && input.marker == nullptr && input.serial == 0,
                "failed wrapper retains known missing-guide scope without capturing NR input or submission proof");
        } else {
          check(input.identity == identity && input.owner == nullptr && input.route_id == 0
                    && input.backbuffer == nullptr && input.marker == nullptr && input.serial == 0
                    && !input.guides_unavailable,
                "failed or different-output wrapper preserves scope identity without capturing NR input");
        }
        check(native::native_passthrough_identity == nullptr,
              "evaluate alone does not fabricate an SDK direct-Present permission");
      };
      for (const bool c_wrapper : {true, false}) {
        std::cout << "DELAYED wrapper=" << (c_wrapper ? "C" : "Ex/C++") << '\n';
        const auto evaluate = [&](const void* scope_identity = nullptr) {
          native::native_sdk_present_input = {.identity = (scope_identity != nullptr ? scope_identity : &opaque_output),
              .decision_id = sdk_decision_id};
          return c_wrapper
              ? native::HookedEvaluateFeatureCSlot<0>(gpu.list.Get(), handle, &parameters, nullptr)
              : native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), handle, &parameters, nullptr);
        };
        sl::DLSSGOptions off;
        off.mode = sl::DLSSGMode::eOff;
        for (const bool has_output_real : {false, true}) {
          ++sdk_decision_id;
          std::cout << "DELAYED OutputReal=" << (has_output_real ? "separate" : "null") << '\n';
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputReal,
                         has_output_real ? separate_real.Get() : static_cast<ID3D12Resource*>(nullptr));
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputInterpolated, static_cast<ID3D12Resource*>(nullptr));
          native::OnNativeFgOptions(true);
          consumer_calls = 0;
          consumed_hudless.clear();
          consumed_backbuffers.clear();
          consumed_ui.clear();
          const auto submitted_before_pending_off = native::native_fg_submitted_frames.load();
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
          gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Transition(hudless.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Write(backbuffer.Get(), 160);
          gpu.Write(hudless.Get(), 192);
          gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID,
                         (c_wrapper ? 10ull : 20ull) + (has_output_real ? 3ull : 0ull));
          const auto generation_before_off = native::native_fg_options_generation.load();
          Check(options::internal::HookedSetOptions(sl::ViewportHandle{0}, off) == sl::Result::eOk,
                "delayed options Off request returns successfully before the effective application Present");
          check(!native::native_fg_owns.load() && native::native_fg_marker.load() == nullptr
                    && native::native_fg_options_generation.load() == generation_before_off + 1,
                "changed Off relinquishes native ownership and advances the options generation");
          const auto models_before = model_calls;
          const auto creates_before = next_handle;
          Check(NVSDK_NGX_SUCCEED(evaluate()),
                "delayed options valid old-mode base evaluate reaches the real FG consumer");
          check_scope(&opaque_output, true);
          auto late_base = late_copy();
          check(consumer_calls == 1, "non-null real FG consumer was called for the pending-Off base");
          check(model_calls == models_before + 2 && next_handle == creates_before,
                "pending-Off base evaluates both mature models without creating a model");
          check(consumed_hudless.back().Get() != hudless.Get(), "pending-Off FG receives enhanced current HUDLess");
          check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
                "wrapper restores the original HUDLess binding");
          check(native::native_fg_submitted_frames.load() == submitted_before_pending_off,
                "recording pending-Off base does not invent submission proof");
          submit();
          check(native::native_fg_submitted_frames.load() == submitted_before_pending_off + 1,
                "pending-Off base receives real queue submission proof");
          const auto generation_before_repeat = native::native_fg_options_generation.load();
          const auto changed_before_repeat = native::native_fg_options_changed_ns.load();
          const auto reset_before_repeat = native::history_reset_epoch.load();
          const auto marker_before_repeat = native::native_fg_marker.load();
          check(native::native_fg_owns.load() && native::native_fg_owner == handle
                    && marker_before_repeat != nullptr,
                "valid pending-Off FG reacquires ownership and a submitted marker");
          Check(options::internal::HookedSetOptions(sl::ViewportHandle{0}, off) == sl::Result::eOk,
                "repeated Off request succeeds after FG reacquires ownership");
          check(native::native_fg_owns.load() && native::native_fg_owner == handle
                    && native::native_fg_marker.load() == marker_before_repeat
                    && native::native_fg_result.load() == fg::Result::SUBMITTED
                    && native::native_fg_options_generation.load() == generation_before_repeat
                    && native::native_fg_options_changed_ns.load() == changed_before_repeat
                    && native::history_reset_epoch.load() == reset_before_repeat,
                "same-mode Off preserves reacquired owner, submission proof and cache interval");
          check(read_pixels(consumed_backbuffers.back().Get(), 0, 160, false), "FG consumed current NR backbuffer pixels");
          check(read_pixels(late_base.Get(), 0, 160, false), "post-evaluate SDK consumer receives the same current NR pixels");
          check(read_pixels(backbuffer.Get(), 0, 160, false), "successful FG retains NR pixels for later real-frame consumers");
          check(read_pixels(consumed_hudless.back().Get(), 0, 192, false), "FG consumed current enhanced HUDLess pixels");
          check(read_pixels(hudless.Get(), 192, 192, false), "pending-Off original HUDLess pixels remain protected");
          const auto serial_before_duplicate = native::native_fg_recording_serial.load();
          const auto submitted_before_duplicate = native::native_fg_submitted_frames.load();
          Check(NVSDK_NGX_SUCCEED(evaluate()), "same-frame index1 evaluate reaches the FG consumer again");
          check_scope(&opaque_output, true);
          auto late_duplicate = late_copy();
          check(consumer_calls == 2 && model_calls == models_before + 2 && next_handle == creates_before
                    && native::native_fg_recording_serial.load() == serial_before_duplicate,
                "same nonzero FrameID index1 reuses NR without another model, creation or recording serial");
          check(consumed_hudless.back().Get() == consumed_hudless.front().Get(),
                "same-frame index1 keeps the cached enhanced HUDLess");
          submit();
          check(read_pixels(consumed_backbuffers.back().Get(), 0, 160, false)
                    && read_pixels(late_duplicate.Get(), 0, 160, false)
                    && read_pixels(backbuffer.Get(), 0, 160, false),
                "same-frame index1 FG and post-evaluate consumers both retain NR pixels");
          check(native::native_fg_submitted_frames.load() == submitted_before_duplicate,
                "same-frame index1 does not count another application NR submission");
          gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Write(backbuffer.Get(), 160);
          gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
          Check(NVSDK_NGX_SUCCEED(evaluate()),
                "delayed options current-frame MFG evaluate reaches the real FG consumer");
          check_scope(&opaque_output, true);
          auto late_mfg = late_copy();
          check(consumer_calls == 3 && model_calls == models_before + 2 && next_handle == creates_before,
                "MFG index2 consumes the current base without another evaluation or model creation");
          check(consumed_hudless.back().Get() != hudless.Get()
                    && consumed_hudless.back().Get() == consumed_hudless.front().Get(),
                "MFG index2 retains the pending-Off base HUDLess replacement");
          submit();
          check(read_pixels(consumed_backbuffers.back().Get(), 0, 160, false), "MFG index2 consumes current NR base");
          check(read_pixels(late_mfg.Get(), 0, 160, false), "post-evaluate MFG consumer receives the same NR base");
          check(read_pixels(backbuffer.Get(), 0, 160, false), "successful MFG retains NR for its later consumer");
          check(read_pixels(consumed_hudless.back().Get(), 0, 192, false), "MFG index2 uses current enhanced HUDLess pixels");
          check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
                "MFG wrapper restores the original HUDLess binding");
          check(native::native_fg_submitted_frames.load() == submitted_before_duplicate,
                "same-frame MFG does not count another application NR submission");
          Check(NVSDK_NGX_SUCCEED(evaluate(&other_output)), "same wrapper forwards a different SDK output scope");
          check_scope(&other_output, false);
          check(model_calls == models_before + 2,
                "different SDK output identity cannot trigger another model for the same application image");
          submit();
        }
        ++sdk_decision_id;
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 0ull);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
        gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(backbuffer.Get(), 144);
        gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        const auto models_before_zero = model_calls;
        Check(NVSDK_NGX_SUCCEED(evaluate()), "zero FrameID base reaches the real FG wrapper");
        check_scope(&opaque_output, true);
        check(model_calls == models_before_zero + 2, "new zero FrameID scope evaluates both current NR models");
        submit();
        const auto serial_before_zero_repeat = native::native_fg_recording_serial.load();
        Check(NVSDK_NGX_SUCCEED(evaluate()), "zero FrameID index1 repeats in the same SDK scope");
        auto late_zero_repeat = late_copy();
        check_scope(&opaque_output, true);
        check(model_calls == models_before_zero + 2
                  && native::native_fg_recording_serial.load() == serial_before_zero_repeat,
              "zero FrameID repeated index1 reuses cached NR within the exact SDK scope");
        submit();
        check(read_pixels(consumed_backbuffers.back().Get(), 0, 144, false)
                  && read_pixels(late_zero_repeat.Get(), 0, 144, false),
              "zero FrameID same-scope FG and late consumers retain the same NR pixels");
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
        Check(NVSDK_NGX_SUCCEED(evaluate()), "zero FrameID index2 forwards within the producing SDK scope");
        check_scope(&opaque_output, true);
        submit();
        check(model_calls == models_before_zero + 2
                  && read_pixels(consumed_backbuffers.back().Get(), 0, 144, false),
              "zero FrameID index2 in the same decision receives the completed cached colors");
        consumer_result = NVSDK_NGX_Result_Fail;
        Check(NVSDK_NGX_FAILED(evaluate()), "real wrapper preserves the SDK rejection of an ordered redelivery");
        submit();
        check(model_calls == models_before_zero + 2
                  && read_pixels(consumed_backbuffers.back().Get(), 0, 144, false)
                  && read_pixels(backbuffer.Get(), 0, 144, false)
                  && native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
              "rejected legacy redelivery keeps the previously accepted BB and restores HUDLess");
        consumer_result = NVSDK_NGX_Result_Success;
        Check(NVSDK_NGX_SUCCEED(evaluate()), "the same accepted colors remain available for another SDK consumer");
        check_scope(&opaque_output, true);
        submit();
        check(model_calls == models_before_zero + 2 && read_pixels(consumed_backbuffers.back().Get(), 0, 144, false),
              "a rejected legacy redelivery does not discard the accepted cache");
        {
          renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
          Check(native::RunNativePreFg(gpu.list.Get(), &parameters, handle) == hudless.Get(),
                "the older caller borrows the same accepted HUDLess without a BB output flag");
        }
        native::RestoreNativePreFg(gpu.list.Get(), &parameters, hudless.Get(), false, handle);
        submit();
        check(model_calls == models_before_zero + 2 && read_pixels(backbuffer.Get(), 0, 144, false)
                  && native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)}).cached != nullptr,
              "an older caller's rejected redelivery keeps the accepted color and cache");
        const auto base_decision = std::exchange(sdk_decision_id, 0);
        gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(backbuffer.Get(), 180);
        gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        Check(NVSDK_NGX_SUCCEED(evaluate()), "zero FrameID index2 forwards without a decision receipt");
        submit();
        check(model_calls == models_before_zero + 2 && consumed_hudless.back().Get() == hudless.Get()
                  && read_pixels(consumed_backbuffers.back().Get(), 180, 180, false),
              "zero FrameID index2 without a decision receipt preserves newly written BB");
        const auto previous_guides = native::present_guides.exchange(native::kPresentGuidesOptional);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 1u);
        Check(NVSDK_NGX_SUCCEED(evaluate()), "no-game-frame call still reaches the SDK");
        submit();
        check(model_calls == models_before_zero + 2 && consumed_hudless.back().Get() == hudless.Get()
                  && read_pixels(consumed_backbuffers.back().Get(), 180, 180, false),
              "Optional guides do not send a no-game-frame call to the model or modify BB");
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0u);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
        native::present_guides.store(previous_guides);
        sdk_decision_id = base_decision;
        ++sdk_decision_id;
        gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(backbuffer.Get(), 176);
        gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        const auto submissions_before_conflict = native::native_fg_submitted_frames.load();
        Check(NVSDK_NGX_SUCCEED(evaluate()), "zero FrameID index2 forwards in a different known SDK decision");
        check_scope(&opaque_output, false, true);
        submit();
        const bool raw_consumed = read_pixels(consumed_backbuffers.back().Get(), 176, 176, false);
        const bool raw_backbuffer = read_pixels(backbuffer.Get(), 176, 176, false);
        check(model_calls == models_before_zero + 2 && consumed_hudless.back().Get() == hudless.Get()
                  && native::native_fg_submitted_frames.load() == submissions_before_conflict
                  && raw_consumed && raw_backbuffer,
              "zero FrameID index2 in a different known SDK decision preserves current BB and HUDLess");
        gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(backbuffer.Get(), 176);
        gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
        const auto models_before_new_scope = model_calls;
        Check(NVSDK_NGX_SUCCEED(evaluate()), "zero FrameID next SDK decision reaches the real FG wrapper");
        auto late_zero_new_scope = late_copy();
        check_scope(&opaque_output, true);
        check(model_calls == models_before_new_scope + 2,
              "zero FrameID with a new SDK decision evaluates fresh NR instead of reusing the previous scope");
        submit();
        check(read_pixels(consumed_backbuffers.back().Get(), 0, 176, false)
                  && read_pixels(late_zero_new_scope.Get(), 0, 176, false),
              "zero FrameID next-scope consumers use newly written raw B as the current NR source");
        if (c_wrapper) {
          auto output = gpu.Swapchain();
          const auto context = reinterpret_cast<uintptr_t>(&owner);
          const auto old_route_id = owner.native_route_id;
          const auto old_model_generation = next_handle;
          auto* const cached = native::fg_service::streams.at({true, context}).cached;
          const auto* const old_product = cached->color[0];
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
          Check(NVSDK_NGX_SUCCEED(evaluate()), "old Native MFG consumer records before resize");
          auto old_output = consumed_backbuffers.back();
          Check(!submission::ResourceReleasable(old_product), "host recording retains the old Native cache");
          ResizeNativeTestOutput(gpu, output.Get(), backbuffer.Get());
          const bool revoked = !owner.prefg_target_valid && owner.native_route_id == 0
              && !native::fg_service::streams.contains({true, context});
          check(revoked && !submission::ResourceReleasable(old_product),
                "same-size resize revokes Native owner and cached eligibility while the host list retains its uses");
          submit();
          check(read_pixels(old_output.Get(), 0, 176, false), "already-recorded Native MFG consumes its old cache after resize");

          gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Write(backbuffer.Get(), 184);
          gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          Check(NVSDK_NGX_SUCCEED(evaluate()), "old-owner MFG forwards during resize transition");
          submit();
          check(consumed_hudless.back().Get() == hudless.Get()
                    && read_pixels(consumed_backbuffers.back().Get(), 184, 184, false),
                "old Native cache cannot modify current pixels after same-size resize");

          backbuffer = gpu.Texture();
          gpu.Write(backbuffer.Get(), 192);
          gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
          owner.prefg_target_valid = true;
          owner.native_output_identity = &opaque_output;
          owner.native_route_id = old_route_id + 1;
          ++sdk_decision_id;
          const auto before_resize_recovery = model_calls;
          bool ready = false;
          uint32_t delivery_evaluates = 0;
          for (uint32_t attempt = 0; attempt < 4 && !ready; ++attempt) {
            const auto before_attempt = model_calls;
            Check(NVSDK_NGX_SUCCEED(evaluate()), "new same-size Native input forwards after owner confirmation");
            ready = native::native_sdk_present_input.marker != nullptr;
            if (ready) delivery_evaluates = model_calls - before_attempt;
            submit();
          }
          const bool new_output = read_pixels(consumed_backbuffers.back().Get(), 0, 192, false);
          // The mock allocator may recycle a freed handle address after the
          // old recording finishes. Its creation number identifies the model.
          const bool fresh_models = delivery_evaluates == 2
              && std::ranges::all_of(std::span{model_evaluated_handles}.last(2), [old_model_generation](const auto* model) {
                   return *reinterpret_cast<const uint32_t*>(model) > old_model_generation;
                 });
          check(ready && new_output && fresh_models,
                "new Native BB delivers ordered current pixels from fresh model histories after resize");
          std::cout << "NATIVE_OWNER_RESIZE revoked=" << revoked << " recovered=" << ready
                    << " new_bb=" << new_output << " fresh_models=" << fresh_models
                    << " evaluates_total=" << model_calls - before_resize_recovery << " evaluates_delivery=" << delivery_evaluates
                    << " completed_fence=" << gpu.fence->GetCompletedValue() << '\n';
        }
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
        gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(backbuffer.Get(), 160);
        gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 999ull);
        const auto models_before_stale = model_calls;
        Check(NVSDK_NGX_SUCCEED(evaluate()), "different-frame MFG still forwards its FG consumer");
        submit();
        check(model_calls == models_before_stale && consumed_hudless.back().Get() == hudless.Get()
                  && read_pixels(backbuffer.Get(), 160, 160, false),
              "different FrameID cannot reuse NR or restore a previous application's raw snapshot");
        // Exercise the remaining admission gates with fresh base IDs and raw
        // pixels, so a cached MFG output cannot disguise an unwanted NR call.
        for (const bool xefg_owner : {false, true}) {
          native::OnNativeFgOptions(true);
          Check(options::internal::HookedSetOptions(sl::ViewportHandle{0}, off) == sl::Result::eOk,
                "boundary Off relinquishes the prior native owner");
          native::enabled.store(xefg_owner);
          xefg::internal::requested.store(&Requested);
          xefg::internal::owns_stream.store(xefg_owner);
          Check(xefg::OwnsStream() == xefg_owner, "boundary fixture establishes effective XeFG ownership");
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID,
                         (c_wrapper ? 3ull : 6ull) + (xefg_owner ? 1ull : 0ull));
          gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Write(backbuffer.Get(), 160);
          gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          const auto models_before_skip = model_calls;
          const auto creates_before_skip = next_handle;
          const auto consumers_before_skip = consumer_calls;
          const auto submitted_before_skip = native::native_fg_submitted_frames.load();
          Check(NVSDK_NGX_SUCCEED(evaluate()), "admission gate still forwards the FG consumer");
          check(consumer_calls == consumers_before_skip + 1 && model_calls == models_before_skip
                    && next_handle == creates_before_skip && consumed_hudless.back().Get() == hudless.Get(),
                xefg_owner ? "XeFG ownership prevents native NR and passes original HUDLess"
                           : "NR disabled prevents NR and passes original HUDLess");
          check(!native::native_fg_owns.load() && native::native_fg_marker.load() == nullptr
                    && xefg::internal::owns_stream.load() == xefg_owner,
                "skipped native evaluate does not acquire ownership or steal the XeFG stream");
          submit();
          check(native::native_fg_submitted_frames.load() == submitted_before_skip,
                "skipped native evaluate cannot claim an NR submission");
          check(read_pixels(backbuffer.Get(), 160, 160, false)
                    && read_pixels(hudless.Get(), 192, 192, false),
                "admission gate leaves original backbuffer and HUDLess pixels intact");
          xefg::internal::owns_stream.store(false);
          native::enabled.store(true);
        }
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputReal, backbuffer.Get());
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
        const auto models_before_alias = model_calls;
        Check(NVSDK_NGX_SUCCEED(evaluate()), "unsupported alias forwards untouched FG parameters");
        submit();
        check(model_calls == models_before_alias && consumed_hudless.back().Get() == hudless.Get()
                  && read_pixels(backbuffer.Get(), 160, 160, false),
              "input/output alias cannot be enhanced and then overwritten by input restoration");
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputReal, static_cast<void*>(nullptr));
      }
      auto failure_ui = gpu.Texture();
      gpu.Write(failure_ui.Get(), 255);
      gpu.Transition(failure_ui.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      unsigned long long failure_frame_id = 100;
      for (const bool c_wrapper : {true, false}) {
        for (const bool has_output_real : {false, true}) {
          std::cout << "DELAYED failure wrapper=" << (c_wrapper ? "C" : "Ex/C++")
                    << " OutputReal=" << (has_output_real ? "separate" : "null") << '\n';
          const auto evaluate = [&] {
            native::native_sdk_present_input = {.identity = &opaque_output, .decision_id = sdk_decision_id};
            return c_wrapper
                ? native::HookedEvaluateFeatureCSlot<0>(gpu.list.Get(), handle, &parameters, nullptr)
                : native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), handle, &parameters, nullptr);
          };
          native::OnNativeFgOptions(true);
          consumer_result = NVSDK_NGX_Result_Success;
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputReal,
                         has_output_real ? separate_real.Get() : static_cast<ID3D12Resource*>(nullptr));
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_OutputInterpolated, static_cast<ID3D12Resource*>(nullptr));
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_UI, static_cast<ID3D12Resource*>(nullptr));
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
          // A failed real evaluate retires its NR models. Warm the next case
          // through the same real wrappers before exercising failure again.
          bool ready = false;
          for (uint32_t attempt = 0; attempt < 4 && !ready; ++attempt) {
            ++sdk_decision_id;
            parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, ++failure_frame_id);
            Check(NVSDK_NGX_SUCCEED(evaluate()), "failure fixture prepares mature NR through the real wrapper");
            const auto& stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
            ready = stream.cached != nullptr;
            submit();
          }
          Check(ready, "failure fixture has mature NR before real FG failure");
          for (auto [resource, value] : {std::pair{backbuffer.Get(), uint8_t{208}},
                                        std::pair{hudless.Get(), uint8_t{224}}}) {
            gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
            gpu.Write(resource, value);
            gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          }
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_UI, failure_ui.Get());
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, ++failure_frame_id);
          ++sdk_decision_id;
          const auto calls_before_failure = consumer_calls;
          const auto models_before_failure = model_calls;
          const auto submitted_before_failure = native::native_fg_submitted_frames.load();
          consumer_result = NVSDK_NGX_Result_FAIL_UnableToInitializeFeature;
          Check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_Depth) == nullptr
                    || native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_MVecs) == nullptr,
                "failure fixture explicitly lacks current guides");
          Check(evaluate() == consumer_result, "wrapper preserves the real FG failure result");
          auto late_failed = late_copy();
          check_scope(&opaque_output, false, true);
          check(consumer_calls == calls_before_failure + 1 && model_calls > models_before_failure
                    && consumed_hudless.back().Get() != hudless.Get() && consumed_ui.back().Get() != failure_ui.Get(),
                "failing FG actually consumed enhanced B and substituted HUDLess/UI before rollback");
          check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get()
                    && native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_UI) == failure_ui.Get(),
                "failed FG restores original HUDLess and UI bindings");
          check(native::native_fg_marker.load() == nullptr && native::native_fg_result.load() == fg::Result::FAILED,
                "failed FG clears current NR submission proof");
          submit();
          check(read_pixels(consumed_backbuffers.back().Get(), 0, 208, false),
                "FG-internal failure snapshot retains the NR pixels consumed before the error");
          check(read_pixels(late_failed.Get(), 208, 208, false) && read_pixels(backbuffer.Get(), 208, 208, false),
                "failed FG rolls back current raw B before any post-evaluate consumer");
          check(read_pixels(hudless.Get(), 224, 224, false) && read_pixels(failure_ui.Get(), 255, 255, false),
                "failed FG preserves original HUDLess and UI GPU pixels");
          check(native::native_fg_submitted_frames.load() == submitted_before_failure,
                "failed FG does not publish a successful NR application submission");
          consumer_result = NVSDK_NGX_Result_Success;
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_UI, static_cast<ID3D12Resource*>(nullptr));
        }
      }
      {
        const auto recorded_before = native::native_fg_submitted_frames.load();
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
        native::OnNativeFgOptions(true);
        parameters.reject_hudless = hudless.Get();
        bool restore_failed = false;
        ID3D12Resource* retained_hudless = nullptr;
        for (unsigned long long frame = 10000; frame < 10008 && !restore_failed; ++frame) {
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, frame);
          native::native_sdk_present_input = {.identity = &opaque_output, .decision_id = ++sdk_decision_id};
          Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(
                    gpu.list.Get(), handle, &parameters, nullptr)),
                "binding restore failure preserves actual SDK success");
          restore_failed = native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) != hudless.Get();
          if (restore_failed) {
            Check(parameters.rejected_restores == 1 && consumed_hudless.back().Get() != nullptr
                      && consumed_hudless.back().Get() != hudless.Get(),
                  "the SDK consumed replaced HUDLess and the typed restoration setter rejected the original");
            const auto& native_stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
            check(native_stream.cached == nullptr && native::native_fg_marker.load() == nullptr
                      && native::native_sdk_present_input.marker == nullptr,
                  "failed binding restoration invalidates delivery and the reusable cache");
            retained_hudless = consumed_hudless.back().Get();
          }
          submit();
        }
        check(restore_failed && native::native_fg_submitted_frames.load() == recorded_before,
              "the SDK accepted a model result but failed binding restoration publishes no submission");
        Check(retained_hudless != nullptr, "the failed setter leaves a real private resource on the original block");
        consumed_hudless.clear();
        {
          const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
          auto& stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
          const auto slot = std::ranges::find_if(stream.slots, [&](const auto& candidate) {
            return candidate.color[1] == retained_hudless;
          });
          Check(slot != stream.slots.end(), "the private SDK binding came from a reusable HUDLess slot");
          const fg::FrameInput input{.backbuffer = backbuffer.Get(), .hudless = hudless.Get(),
                                     .color_width = 8, .color_height = 8};
          Check(native::fg_service::PrepareSurfaces(&stream, &*slot, input)
                    && slot->color[1] != retained_hudless,
                "reusing a completed slot allocates a separate surface while its edited HUDLess is still borrowed");
          native::RetireNativePresentOwner(&owner);
          native::DrainPresentRetired();
          Check(native::native_parameter_borrows.at(&parameters).inputs[0].replacement.Get() == retained_hudless,
                "the parameter lease outlives the Native owner's retirement");
        }
        {
          funnel_accounting_tests::Restore destroy_substitutions;
          destroy_substitutions.Value(&native::ngx_slot_real[0].destroy_parameters);
          static thread_local std::function<NVSDK_NGX_Result(NVSDK_NGX_Parameter*)> sdk_destroy;
          native::ngx_slot_real[0].destroy_parameters = reinterpret_cast<void*>(+[](
              NVSDK_NGX_Parameter* block) -> NVSDK_NGX_Result { return sdk_destroy(block); });
          const auto original_serial = native::NativePreFgParameterBorrowSerial(&parameters);
          sdk_destroy = [&](NVSDK_NGX_Parameter* block) {
            Check(block == &parameters, "DestroyParameters forwards the original live block");
            return NVSDK_NGX_Result_Fail;
          };
          Check(original_serial != 0 && native::HookedDestroyNativeParametersSlot<0>(&parameters) == NVSDK_NGX_Result_Fail
                    && native::NativePreFgParameterBorrowSerial(&parameters) == original_serial
                    && native::NativeParameterBorrowsResource(retained_hudless),
                "a real wrapper failure preserves its original failed-restoration lease");

          // Reuse the address in the mock SDK before the old wrapper settles.
          std::optional<RestoreParameters> reused_block(std::in_place);
          NVSDK_NGX_Parameter* const address = &*reused_block;
          auto old_private = gpu.Texture();
          auto new_private = gpu.Texture();
          const auto retain = [&](RestoreParameters& block, ID3D12Resource* replacement) {
            block.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, replacement);
            block.reject_hudless = hudless.Get();
            native::NativePreFgBindings bindings;
            bindings.serial = 1;
            bindings.inputs[0].original = hudless.Get();
            bindings.inputs[0].replacement = replacement;
            native::RestoreNativePreFg(nullptr, &block, hudless.Get(), true, nullptr, false, &bindings);
            Check(block.rejected_restores == 1, "the ABA fixture registers a real failed typed restoration");
          };
          retain(*reused_block, old_private.Get());
          const auto reused_serial = native::NativePreFgParameterBorrowSerial(address);
          sdk_destroy = [&](NVSDK_NGX_Parameter* block) {
            Check(block == address && reused_serial != 0, "the SDK receives the first borrowed block at the reused address");
            reused_block.reset();
            auto& replacement = reused_block.emplace();
            Check(static_cast<NVSDK_NGX_Parameter*>(&replacement) == address, "the replacement reuses the exact block address");
            replacement.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, new_private.Get());
            {
              const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
              Check(native::RecoverNativePreFgParameters(gpu.list.Get(), &replacement),
                    "the next Evaluate sees the caller replaced the old private binding");
            }
            retain(replacement, new_private.Get());
            return NVSDK_NGX_Result_Success;
          };
          Check(native::HookedDestroyNativeParametersSlot<0>(address) == NVSDK_NGX_Result_Success,
                "the old DestroyParameters success is forwarded");
          auto* const replacement_color = new_private.Get();
          new_private.Reset();
          Check(native::NativePreFgParameterBorrowSerial(address) > reused_serial
                    && native::PreFgResource(address, NVSDK_NGX_DLSSG_Parameter_HUDLess) == replacement_color
                    && native::NativeParameterBorrowsResource(replacement_color),
                "an old successful DestroyParameters leaves the new same-address borrow and private color alive");
          sdk_destroy = [&](NVSDK_NGX_Parameter* block) {
            Check(block == address, "DestroyParameters forwards the replacement block");
            reused_block.reset();
            return NVSDK_NGX_Result_Success;
          };
          const auto destroyed = native::HookedDestroyNativeParametersSlot<0>(address);
          sdk_destroy = {};
          Check(destroyed == NVSDK_NGX_Result_Success && native::NativePreFgParameterBorrowSerial(address) == 0
                    && !native::NativeParameterBorrowsResource(replacement_color),
                "a successful DestroyParameters call retires the exact borrow present at its entry");
          std::cout << "NATIVE_PARAMETER_DESTROY failure=borrow-retained reused-address=new-borrow-retained"
                       " success=entry-borrow-retired evidence=WARP+MOCK\n";
        }
        const auto before_retained_forward = model_calls;
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 10008ull);
        native::native_sdk_present_input = {.identity = &opaque_output, .decision_id = ++sdk_decision_id};
        Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureCSlot<0>(gpu.list.Get(), handle, &parameters, nullptr)),
              "a failed retry forwards the original live parameter block to the SDK");
        Check(parameters.rejected_restores == 2 && model_calls == before_retained_forward
                  && consumed_hudless.back().Get() == retained_hudless && !submission::ResourceReleasable(retained_hudless),
              "forwarding retains the borrowed private HUDLess for its actual GPU recording");
        submit();
        Check(read_pixels(retained_hudless, 0, 224, false), "the retained SDK input still contains the accepted HUDLess edit");
        parameters.reject_hudless = nullptr;
        const size_t previous_resets = model_resets.size();
        bool recovered = false;
        for (unsigned long long frame = 10009; frame < 10017 && !recovered; ++frame) {
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, frame);
          native::native_sdk_present_input = {.identity = &opaque_output, .decision_id = ++sdk_decision_id};
          Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(
                    gpu.list.Get(), handle, &parameters, nullptr)), "SDK accepts a later genuine base");
          Check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get()
                    && !native::native_parameter_borrows.contains(&parameters),
                "the same parameter block recovers its original binding through the real wrapper");
          recovered = native::native_sdk_present_input.marker != nullptr;
          submit();
        }
        check(recovered && model_resets.size() > previous_resets && model_resets[previous_resets] == 1,
              "the next deliverable base rebuilds temporal history after binding restoration failure");
        Check(recovered, "late SDK return test starts with a mature Native owner");
        for (const bool early_submit : {false, true}) {
          const uint8_t raw_color = (early_submit ? 200 : 184);
          gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Write(backbuffer.Get(), raw_color);
          gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, (early_submit ? 10099ull : 10098ull));
          native::native_sdk_present_input = {.identity = &opaque_output, .decision_id = ++sdk_decision_id};

          const auto submitted_before = native::native_fg_submitted_frames.load();
          const auto calls_before = consumer_calls;
          if (early_submit) {
            before_sdk_return = [&] {
              Check(consumed_hudless.back().Get() != hudless.Get(), "the SDK consumed this base's private HUDLess");
              const auto recorded = submission::ObserveRecording(gpu.list.Get());
              const auto& stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
              auto* const marker = stream.cached == nullptr ? nullptr : stream.cached->color[0];
              Check(recorded != nullptr && marker != nullptr && !recorded->submitted.load()
                        && native::native_fg_owner == handle,
                    "the current SDK owner holds an actual, still-unsubmitted color recording");
              submit(true);
              const std::lock_guard lock(submission::tracker_mutex);
              const auto tracked = submission::tracked_lists.find(recorded->list);
              Check(recorded->submitted.load() && recorded->closed.load() && recorded->commands_closed.load()
                        && recorded->completed_healthy
                        && std::ranges::find(recorded->completed_uses, marker) != recorded->completed_uses.end()
                        && (tracked == submission::tracked_lists.end()
                            || !tracked->second.generations.contains(recorded->generation)),
                    "real Execute, completion and Reset let the production pruner erase the exact color generation");
              Check(native::native_fg_submitted_frames.load() == submitted_before,
                    "the pruned early recording is not counted while SDK acceptance is pending");
            };
          }
          Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), handle, &parameters, nullptr)),
                "the current SDK accepts the ordinary Native delivery through the wrapper");
          before_sdk_return = {};
          Check(consumer_calls == calls_before + 1 && native::native_fg_owner == handle
                    && native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
                "the same Native owner restores the borrowed binding after its one SDK invocation");
          Check(native::native_fg_submitted_frames.load() == submitted_before + unsigned(early_submit),
                "SDK return counts an already-pruned submission but never an unsubmitted recording");
          submit();
          Check(native::native_fg_submitted_frames.load() == submitted_before + 1,
                "the late real Execute counts once; an empty Execute after early completion cannot count again");
          Check(read_pixels(consumed_backbuffers.back().Get(), 0, raw_color, false)
                    && read_pixels(backbuffer.Get(), 0, raw_color, false),
                "the SDK snapshot and real color both hold this base's edited RGB and original alpha");
        }
        gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(backbuffer.Get(), 216);
        gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 10100ull);
        native::native_sdk_present_input = {.identity = &opaque_output, .decision_id = ++sdk_decision_id};
        const auto* other_feature = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF046});
        const auto submissions_before_late_return = native::native_fg_submitted_frames.load();
        uint64_t other_serial = 0;
        uint64_t other_decision = 0;
        before_sdk_return = [&] {
          Check(consumed_hudless.back().Get() != hudless.Get(), "the stalled SDK call actually consumed A's private HUDLess");
          const auto original_recording = submission::ObserveRecording(gpu.list.Get());
          submit();
          Check(original_recording->closed.load() && original_recording->commands_closed.load(),
                "the old recording was closed and reset before the SDK returned");
          Check(native::native_fg_submitted_frames.load() == submissions_before_late_return,
                "a legacy first Execute cannot publish a submission before the SDK and binding receipt");
          gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Write(backbuffer.Get(), 232);
          gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          other_serial = native::native_fg_recording_serial.fetch_add(1) + 1;
          native::native_fg_owner = other_feature;
          native::native_fg_marker.store(&other_output);
          native::native_fg_result.store(fg::Result::SUBMITTED);
          native::native_fg_continuing_submission.store(true);
          other_decision = ++sdk_decision_id;
          native::native_sdk_present_input = {.identity = &other_output, .decision_id = other_decision,
                                             .marker = &other_output, .serial = other_serial};
        };
        consumer_result = NVSDK_NGX_Result_Fail;
        Check(NVSDK_NGX_FAILED(native::HookedEvaluateFeatureSlot<0>(
                  gpu.list.Get(), handle, &parameters, nullptr)),
              "the SDK rejects the old invocation after list reset");
        before_sdk_return = {};
        consumer_result = NVSDK_NGX_Result_Success;
        Check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get()
                  && native::native_fg_recording_serial.load() == other_serial
                  && native::native_fg_marker.load() == &other_output
                  && native::native_fg_result.load() == fg::Result::SUBMITTED
                  && native::native_fg_continuing_submission.load()
                  && native::native_sdk_present_input.identity == &other_output
                  && native::native_sdk_present_input.decision_id == other_decision
                  && native::native_sdk_present_input.serial == other_serial,
              "the late failure restores A's parameters without clearing B's submission");
        Check(read_pixels(backbuffer.Get(), 232, 232, false),
              "a late SDK failure never writes the old snapshot into the new recording");
        Check(native::native_fg_submitted_frames.load() == submissions_before_late_return,
              "a late SDK failure and owner replacement never count the old submitted recording");
        native::native_fg_owner = handle;
        native::native_fg_marker.store(nullptr);

        bool ready_after_reset = false;
        for (unsigned long long frame = 10101; frame < 10109 && !ready_after_reset; ++frame) {
          parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, frame);
          native::native_sdk_present_input = {.identity = &opaque_output, .decision_id = ++sdk_decision_id};
          Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), handle, &parameters, nullptr)),
                "the next owner rebuilds after the rejected base");
          ready_after_reset = native::native_sdk_present_input.marker != nullptr;
          submit();
        }
        Check(ready_after_reset, "resize during Evaluate starts with a mature Native owner");
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 10109ull);
        native::native_sdk_present_input = {.identity = &opaque_output, .decision_id = ++sdk_decision_id};
        before_sdk_return = [&] {
          Check(consumed_hudless.back().Get() != hudless.Get(), "the SDK still borrows A's private color when A retires");
          const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
          native::OnNativePresentStreamRetired(&owner);
        };
        consumer_result = NVSDK_NGX_Result_Fail;
        const auto retired_result = native::HookedEvaluateFeatureCSlot<0>(gpu.list.Get(), handle, &parameters, nullptr);
        before_sdk_return = {};
        consumer_result = NVSDK_NGX_Result_Success;
        Check(NVSDK_NGX_FAILED(retired_result)
                  && !native::fg_service::streams.contains({true, reinterpret_cast<uintptr_t>(&owner)})
                  && native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
              "the late C return restores the valid parameter block after its stream has retired");
        submit();
      }
      consume = {};
    } else {
      native::ObservePresentFrameGeneration(&parameters);
      Check(native::present_fg_declaration.multiplier == 4, "options test has a real pre-Off 4x declaration");
      const auto options_before_off = native::native_fg_options_generation.load();
      const auto pre_off_declaration_ns = native::present_fg_declaration.observed_ns;
      native::OnNativeFgOptions(false);
      Check(!native::native_fg_owns.load() && native::native_fg_marker.load() == nullptr,
            "public Off relinquishes ownership and current submission marker");
      Check(native::native_fg_options_generation.load() == options_before_off + 1
                && native::native_fg_options_changed_ns.load() >= pre_off_declaration_ns,
            "public Off advances the cache interval and fences out its earlier 4x declaration");
      gpu.Transition(backbuffer.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Transition(hudless.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      gpu.Write(backbuffer.Get(), 160);
      gpu.Write(hudless.Get(), 192);
      gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, 2ull);
      submit();
      native::OnNativeFgOptions(true);
      Check(!native::native_fg_owns.load(), "public On does not manufacture native ownership");
      Check(native::native_fg_options_generation.load() == options_before_off + 2
                && pre_off_declaration_ns <= native::native_fg_options_changed_ns.load(),
            "public On starts a new declaration interval rather than reviving pre-Off pacing");
      native::OnNativeFgOptions(true);
      Check(native::native_fg_options_generation.load() == options_before_off + 2,
            "repeated enabled options do not invalidate a current application frame");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 2u);
      const auto creates_before_resume = next_handle;
      const auto models_before_resume = model_calls;
      auto* mfg_original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle);
      Check(mfg_original == nullptr && model_calls == models_before_resume,
            "MFG resume after public Off cannot reuse the old application's cached RGB");
      Check(native::native_fg_marker.load() == nullptr && native::native_fg_submitted_frames.load() == submitted_before_off
                && native::native_fg_result.load() != fg::Result::SUBMITTED,
            "MFG resume without a new base cannot claim current submission proof");
      submit();
      read_pixels(backbuffer.Get(), 160, 160);
      read_pixels(hudless.Get(), 192, 192);
      native::ObservePresentFrameGeneration(&parameters);
      Check(native::present_fg_declaration.multiplier == 4
                && native::present_fg_declaration.observed_ns > native::native_fg_options_changed_ns.load(),
            "fresh FG observation after On carries a declaration from the current interval");
      parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
      const auto resets_before_base = model_resets.size();
      original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle);
      Check(original == hudless.Get() && model_calls == models_before_resume + 2 && next_handle == creates_before_resume,
            "new base after public On immediately evaluates existing mature models");
      Check(model_resets.size() == resets_before_base + 2 && model_resets[resets_before_base] == 1
                && model_resets[resets_before_base + 1] == 1,
            "new base resets temporal histories across the public options boundary");
      native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true, handle);
      Check(native::PreFgResource(&parameters, NVSDK_NGX_DLSSG_Parameter_HUDLess) == hudless.Get(),
            "options resume restores the current original HUDLess binding");
      submit();
      Check(native::native_fg_submitted_frames.load() == submitted_before_off + 1
                && native::native_fg_result.load() == fg::Result::SUBMITTED,
            "only the new base gains its own real submission");
      read_pixels(backbuffer.Get(), 0, 160);
      read_pixels(hudless.Get(), 192, 192);
    }
    native::RetirePresentStream(nullptr);
    native::ForgetSourceHandleLocked(handle);
    if (info != nullptr) {
      for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
        SIZE_T bytes = 0;
        info->GetMessage(i, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "options test debug message");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                  && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
      }
    }
    Check(delayed_failures == 0, "native delayed FG consumer lifetime, rollback and SDK scope contracts");
    if (delayed_options) {
      std::cout << "NR_RELEASE_PARITY native-prefg-present-x2 legacy-sdk-delivery"
                   " rejected-redelivery=edited-bb,hudless-restored,retry-edited,zero-evaluate"
                   " failed-binding-restore=sdk-success,cache-invalidated,zero-publish,recovery-reset"
                   " retained-parameters=same-block,private-rgba,restored-by-wrapper"
                   " late-reset=preserved-new-bb,other-display-unchanged,no-premature-submit"
                   " no-game=raw-bb,original-hudless,zero-evaluate"
                   " unknown-mfg=raw-bb,original-hudless,zero-evaluate\n";
      std::cout << "PASS native delayed options: C/Ex and null/separate OutputReal preserve late consumers, duplicate index1/MFG, "
                   "failure rollback and SDK scope association; admission gates respected; WARP/fake NR and FG only, not game proof\n";
    } else {
      std::cout << "PASS native public options resume: MFG cache invalidated, current pixels protected, "
                   "new base evaluates mature reset models and owns real submission proof\n";
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << (delayed_options ? "FAIL native delayed options: " : "FAIL native public options resume: ")
              << error.what() << '\n';
    return 1;
  }
}

namespace {
// Only the COM slots reached by RunPresentPath's face selection are provided.
// CreateFence deliberately fails before a proxy allocator/list can be requested.
struct PresentFaceProxy {
  void** vtable = nullptr;
  std::array<void*, 37> slots{};
  ID3D12Device* native = nullptr;
  ULONG references = 1;
  uint32_t fence_calls = 0;

  explicit PresentFaceProxy(ID3D12Device* device) : native(device) {
    slots.fill(reinterpret_cast<void*>(+[] { throw std::logic_error("unexpected face-probe COM method"); }));
    slots[0] = reinterpret_cast<void*>(+[](PresentFaceProxy* self, REFIID iid, void** output) -> HRESULT {
      if (output == nullptr) return E_POINTER;
      *output = nullptr;
      if (iid == __uuidof(renodx::utils::directx::ReShadeRetrieveBaseInterface)) {
        return self->native->QueryInterface(IID_IUnknown, output);
      }
      if (iid != IID_IUnknown && iid != __uuidof(ID3D12Device)) return E_NOINTERFACE;
      *output = self;
      ++self->references;
      return S_OK;
    });
    slots[1] = reinterpret_cast<void*>(+[](PresentFaceProxy* self) -> ULONG { return ++self->references; });
    slots[2] = reinterpret_cast<void*>(+[](PresentFaceProxy* self) -> ULONG { return --self->references; });
    slots[36] = reinterpret_cast<void*>(+[](PresentFaceProxy* self, UINT64, D3D12_FENCE_FLAGS,
                                         REFIID, void** output) -> HRESULT {
      ++self->fence_calls;
      if (output != nullptr) *output = nullptr;
      return E_ABORT;
    });
    vtable = slots.data();
  }
  ID3D12Device* Face() { return reinterpret_cast<ID3D12Device*>(this); }
};

struct PresentFaceDevice final : nr::test::vk::DeviceApiStubs {
  ID3D12Device* native = nullptr;
  uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(native); }
  reshade::api::device_api get_api() const override { return reshade::api::device_api::d3d12; }
  reshade::api::resource get_resource_from_view(reshade::api::resource_view view) const override {
    // The DX12 fixture uses the address of the viewed texture as its synthetic RTV.
    return {view.handle};
  }
};

struct PresentFaceQueue final : reshade::api::command_queue {
  PresentFaceDevice* device = nullptr;
  ID3D12CommandQueue* native = nullptr;
  bool allow_submit = false;
  reshade::api::command_list* immediate = nullptr;
  std::function<void()> flush;
  uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(native); }
  void get_private_data(const uint8_t[16], uint64_t*) const override { throw std::logic_error("unexpected queue data"); }
  void set_private_data(const uint8_t[16], uint64_t) override { throw std::logic_error("unexpected queue data"); }
  reshade::api::device* get_device() override { return device; }
  reshade::api::command_queue_type get_type() const override { return reshade::api::command_queue_type::graphics; }
  void wait_idle() const override { throw std::logic_error("unexpected queue wait"); }
  void flush_immediate_command_list() const override {
    if (!allow_submit) throw std::logic_error("face probe must not submit NR");
    if (flush) flush();
  }
  reshade::api::command_list* get_immediate_command_list() override {
    if (immediate == nullptr) throw std::logic_error("face probe must not record NR");
    return immediate;
  }
  void begin_debug_event(const char*, const float[4]) override { throw std::logic_error("unexpected queue event"); }
  void end_debug_event() override { throw std::logic_error("unexpected queue event"); }
  void insert_debug_marker(const char*, const float[4]) override { throw std::logic_error("unexpected queue event"); }
  bool wait(reshade::api::fence, uint64_t) override { throw std::logic_error("unexpected queue wait"); }
  bool signal(reshade::api::fence, uint64_t) override { throw std::logic_error("unexpected queue signal"); }
  uint64_t get_timestamp_frequency() const override { return 0; }
};

struct PresentRingFaceProbe final : reshade::api::swapchain {
  enum class Mode { PROXY_PROBE, NATIVE_ROUTE };
  using GetDeviceFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12Resource*, REFIID, void**);
  static inline PresentRingFaceProbe* active = nullptr;
  static inline GetDeviceFn original_get_device = nullptr;
  PresentFaceProxy proxy;
  PresentFaceDevice device;
  PresentFaceQueue queue;
  ID3D12Resource* back = nullptr;
  IDXGISwapChain* swapchain = nullptr;
  Mode mode = Mode::PROXY_PROBE;
  uint32_t back_device_calls = 0;
  renodx::utils::vtable::Slot<GetDeviceFn> get_device_slot;
  uint32_t saved_guides = native::present_guides.load();
  uint32_t saved_pre_fg = native::present_pre_fg.load();
  bool saved_unusable = native::present_unusable.load();

  PresentRingFaceProbe(Gpu* gpu, ID3D12Resource* resource, IDXGISwapChain* output,
                       Mode mode = Mode::PROXY_PROBE)
      : proxy(gpu->device.Get()), back(resource), swapchain(output), mode(mode) {
    device.native = gpu->device.Get();
    queue.device = &device;
    queue.native = gpu->queue.Get();
    queue.allow_submit = mode == Mode::NATIVE_ROUTE;
    if (mode == Mode::PROXY_PROBE) {
      Check(active == nullptr, "one bounded Present face probe");
    }
    get_device_slot = {.object = back, .index = 7, .original = &original_get_device,
        .replacement = +[](ID3D12Resource* resource, REFIID iid, void** output) -> HRESULT {
          if (active != nullptr && resource == active->back) {
            ++active->back_device_calls;
            return active->proxy.Face()->QueryInterface(iid, output);
          }
          return original_get_device(resource, iid, output);
        }};
    if (mode == Mode::PROXY_PROBE) {
      renodx::utils::vtable::Install(&get_device_slot);
      active = this;
    }
    native::present_guides = native::kPresentGuidesRequired;
    native::present_pre_fg = 0;
    native::present_sdr_white_polled_ns = native::SteadyNowNs();
  }
  ~PresentRingFaceProbe() {
    native::present_guides = saved_guides;
    native::present_pre_fg = saved_pre_fg;
    native::present_unusable = saved_unusable;
    if (mode == Mode::PROXY_PROBE) {
      renodx::utils::vtable::Uninstall(&get_device_slot);
      active = nullptr;
    }
  }
  uint64_t get_native() const override { return reinterpret_cast<uintptr_t>(swapchain); }
  void get_private_data(const uint8_t[16], uint64_t*) const override { throw std::logic_error("unexpected swapchain data"); }
  void set_private_data(const uint8_t[16], uint64_t) override { throw std::logic_error("unexpected swapchain data"); }
  reshade::api::device* get_device() override { return &device; }
  void* get_hwnd() const override { return nullptr; }
  reshade::api::resource get_back_buffer(uint32_t index) override {
    Check(index == 0, "face probe uses its real WARP backbuffer");
    return {reinterpret_cast<uintptr_t>(back)};
  }
  uint32_t get_back_buffer_count() const override { return 1; }
  uint32_t get_current_back_buffer_index() const override { return 0; }
  bool check_color_space_support(reshade::api::color_space color) const override {
    return color == reshade::api::color_space::srgb;
  }
  reshade::api::color_space get_color_space() const override { return reshade::api::color_space::srgb; }
};
}  // namespace

void ResizeNativeTestOutput(Gpu& gpu, IDXGISwapChain3* output, ID3D12Resource* old_input) {
  PresentRingFaceProbe face(&gpu, old_input, output, PresentRingFaceProbe::Mode::NATIVE_ROUTE);
  auto entry = native::present_streams.extract(nullptr);
  Check(!entry.empty(), "native resize fixture has an existing owner");
  entry.key() = &face;
  native::present_streams.insert(std::move(entry));
  native::OnDestroySwapchain(&face, true);
  entry = native::present_streams.extract(&face);
  Check(!entry.empty(), "resize keeps the Present stream available for rebind");
  entry.key() = nullptr;
  native::present_streams.insert(std::move(entry));
  DXGI_SWAP_CHAIN_DESC1 desc{};
  Check(SUCCEEDED(output->GetDesc1(&desc))
            && SUCCEEDED(output->ResizeBuffers(desc.BufferCount, desc.Width, desc.Height, desc.Format, desc.Flags)),
        "WARP ResizeBuffers retains output dimensions and format");
}

#include "nr_edit_reuse_present_cases.hpp"
#include "present_original_handoff_cases.hpp"
#include "adaptive_resource_strategy_cases.hpp"
#if defined(NR_NEXUS_TEST_FOVEATED_NR_NATIVE)
#include "foveated_nr_budget_cases.hpp"
#include "foveated_nr_host_cost_cases.hpp"
#endif
// addon.cpp's local alias would collide with the Vulkan stubs' nr namespace in this translation unit.
#define nr nr_output_registration_addon
#include "output_framerate_registration_cases.hpp"
#undef nr

namespace {
// The adaptive fixture owns just the output callbacks, without attaching the add-on.
void RegisterOutputSampling() {
  reshade::register_event<reshade::addon_event::init_swapchain>(ObserveOutputInit);
  reshade::register_event<reshade::addon_event::present>(ObserveOutputPresent);
  reshade::register_event<reshade::addon_event::destroy_swapchain>(ObserveOutputDestroy);
}

void UnregisterOutputSampling() {
  reshade::unregister_event<reshade::addon_event::destroy_swapchain>(ObserveOutputDestroy);
  reshade::unregister_event<reshade::addon_event::present>(ObserveOutputPresent);
  reshade::unregister_event<reshade::addon_event::init_swapchain>(ObserveOutputInit);
}
}  // namespace

#include "xefg_inline_handoff_cases.hpp"
#include "xefg_present_handoff_cases.hpp"
#include "bridge_xefg_provider_cases.hpp"
#include "bridge_xefg_warm_cases.hpp"

int RunPresentGuideModelsTest(bool native_ngx, const char* project_id_path, bool handoff_only,
                              bool ordinary_signal_loss_only, bool bridge_shared_provider,
                              bool bridge_original_warm, bool legacy_private_checks, bool bridge_fg_first, bool temporal_guides) {
  try {
#if !defined(NR_NEXUS_TEST_NATIVE_NGX)
    (void)bridge_fg_first;
#endif
    const bool r3_warp = !native_ngx && !handoff_only && !legacy_private_checks;
    const HMODULE test_module = GetModuleHandleW(nullptr);
    reshade::internal::get_reshade_module_handle(test_module);
    native::addon_module = test_module;
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!native_ngx && !handoff_only) {
      RunPresentHandoffCaptureCases();
    }
#endif
    if (native_ngx && !bridge_original_warm) {
      Check(project_id_path != nullptr, "native FG ProjectID path");
    }
    Gpu gpu(native_ngx, native_ngx ? 960u : 8u, native_ngx ? 540u : 8u);
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    if (debug != nullptr) Check(SUCCEEDED(gpu.device.As(&info)), "Present models debug queue");
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::hook_point.store(native::kHookPresent);
    native::present_pre_fg.store(1);
    native::present_guides.store(native::kPresentGuidesOptional);
    native::stack_passes.store(1);
    native::nr_follow_input_res.store(false);
    native::nr_resolution_scale.store(1.f);
    native::codec_mode.store(0);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    if (native_ngx && !bridge_original_warm) {
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
      native::PrimeNgxLoaderSymbols(gpu.device.Get());
      std::ifstream project_id_file(project_id_path);
      std::string project_id;
      Check(project_id_file.is_open() && std::getline(project_id_file, project_id)
                && project_id.size() == 36,
            "read the existing isolated NGX ProjectID for FG");
      const std::wstring runtime_directory = native::AddonDirectory().wstring();
      const renodx::addons::dlss5::sr::RuntimePaths runtime_paths(runtime_directory);
      NVSDK_NGX_FeatureCommonInfo common_info{};
      common_info.PathListInfo = runtime_paths.Info();
      common_info.LoggingInfo = {control_mask_gpu_cases::NativeNgxSdkLog,
          NVSDK_NGX_LOGGING_LEVEL_ON, true};
      const auto core_init = NVSDK_NGX_D3D12_Init_with_ProjectID(
          project_id.c_str(), NVSDK_NGX_ENGINE_TYPE_CUSTOM,
          "NR-Nexus-ControlMask-FG-offline-1", runtime_directory.c_str(),
          gpu.device.Get(), &common_info);
      Check(NVSDK_NGX_SUCCEED(core_init), "public SDK initializes the real FG NGX Core context");
      native::PrimeNgxLoaderSymbols(gpu.device.Get());
      {
        std::scoped_lock runtime_lock(native::runtime_mutex);
        Check(native::EnsureDirectRuntime(gpu.list.Get()),
              "real FG Runtime initializes with the public Core loaded");
        Check(native::parameter_runtime_via_core.load()
                  && native::core_evaluate_feature != nullptr,
              "real FG path adopts public Core parameters and Feature 18 calls");
        native_runtime_evaluate = native::core_evaluate_feature;
        native::core_evaluate_feature = ObserveNativeRuntimeEvaluation;
      }
#else
      throw std::runtime_error("native NGX support was not compiled; provide -NativeNgxSdkLibraryDirectory");
#endif
    } else if (!native_ngx) {
      native::direct_api.module = GetModuleHandleW(nullptr);
      native::direct_api.create = CreateModel;
      native::direct_api.evaluate = EvaluateModel;
      native::direct_api.release = ReleaseModel;
      native::direct_load_state = native::DirectLoadState::Ready;
      native::direct_device = gpu.device.Get();
      native::direct_device->AddRef();
      native::direct_device_native = gpu.device.Get();
      native::parameter_runtime_ready = true;
      native::core_allocate_parameters = renodx::addons::dlss5::bridge::AllocateOwnedParameters;
      native::core_destroy_parameters = renodx::addons::dlss5::bridge::DestroyOwnedParameters;
    }
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "Present models real queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "Present models real list hooks");
    const auto submit = [&] {
      Check(SUCCEEDED(gpu.list->Close()), "Present models close");
      ID3D12CommandList* lists[]{gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(1, lists);
      Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "Present models signal");
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "Present models event");
      const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
      const auto wait = (SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED);
      CloseHandle(event);
      Check(wait == WAIT_OBJECT_0, "Present models bounded GPU completion");
      Check(SUCCEEDED(gpu.allocator->Reset()), "Present models allocator reset");
      Check(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)), "Present models list reset");
      {
        const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
        native::PruneCompletedSubmissionUses();
      }
      gpu.uploads.clear();
    };
    submit();
    if (r3_warp) {
      const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
      std::array<uint64_t, native::kPresentGuideSets> markers{};
      const auto hold = [&](size_t index) {
        auto& set = native::present_guide_sets[index];
        Check(set.serial == 0 && set.marker == nullptr, "capture pool starts empty");
        set.marker = &markers[index];
        submission::TrackUse(gpu.list.Get(), set.marker, submission::UseKind::kIndependentGuide);
      };
      for (size_t index = 0; index < native::kRegularPresentGuideSets; ++index) {
        hold(index);
      }
      auto* const first_reserve = &native::present_guide_sets[native::kRegularPresentGuideSets];
      Check(native::NextPresentCaptureSet() == nullptr && native::NextPresentCaptureSet(true) == first_reserve,
            "DX12 guide consumers can reserve spare slots while the regular producer is replayable");
      for (size_t index = native::kRegularPresentGuideSets; index < markers.size(); ++index) {
        hold(index);
      }
      Check(native::NextPresentCaptureSet(true) == nullptr, "capture pool stays bounded while all recordings retain their slots");
      Check(SUCCEEDED(gpu.list->Close()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
            "discard the unsubmitted borrowed recording before reuse");
      Check(native::NextPresentCaptureSet(true) == std::begin(native::present_guide_sets),
            "ordinary DX12 reclaims retired regular slots before using its reserve");
      for (auto& set : native::present_guide_sets) {
        set.marker = nullptr;
      }
      std::cout << "PASS ordinary DX12 capture reserve protects replayable slots and reclaims retired regular slots\n";
    }
    if (r3_warp) {
      namespace guide_queue = renodx::addons::dlss5::native_guide_queue;
      namespace rate = renodx::addons::dlss5::output_framerate;
      const auto saved_fg = native::independent_fg_enabled.exchange(1);
      const auto saved_estimation = native::temporal_guide_estimation_enabled.exchange(true);
      const auto saved_engine = native::independent_dxgi_backend.exchange(
          static_cast<uint32_t>(renodx::addons::dlss5::ui::independent_fg_panel::Engine::AMD_FSR));
      const auto saved_xefg = native::standalone_xefg_frontend.exchange(0);
      Check(native::TracksNativeGuideQueue(gpu.queue.Get()), "DX12 guide queue observer");
      ComPtr<ID3D12CommandQueue> producer;
      ComPtr<ID3D12CommandAllocator> producer_allocator;
      ComPtr<ID3D12GraphicsCommandList> producer_list;
      ComPtr<ID3D12Fence> game, gate;
      D3D12_COMMAND_QUEUE_DESC desc{};
      Check(SUCCEEDED(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&producer)))
          && SUCCEEDED(gpu.device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&producer_allocator)))
          && SUCCEEDED(gpu.device->CreateCommandList(0, desc.Type, producer_allocator.Get(), nullptr, IID_PPV_ARGS(&producer_list)))
          && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&game)))
          && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))), "DX12 second DIRECT queue");
      auto motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      auto depth = gpu.Texture(8, 8, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      auto source = gpu.Texture(8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_SOURCE);
      auto destination = gpu.Texture(8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_DEST);
      native::PresentGuideSet capture;
      auto& stream = native::present_streams[&capture];
      stream.temporal_fg_owner = true;
      stream.temporal_frontend = 31;
      stream.standalone_dx12_queue = gpu.queue;
      stream.standalone_dx12_buffer_generation = 19;
      stream.standalone_dx12_guide_frontend = std::make_shared<guide_queue::GuideFrontend>(31, 19);
      capture.serial = 47;
      capture.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
      capture.sr_configuration = native::configuration_generation.load();
      capture.sr_recording = submission::ObserveRecording(producer_list.Get());
      capture.observes_scene_writes = true;
      capture.dx12_guide_read_required = true;
      capture.marker = &capture;
      capture.motion = motion.Get();
      capture.depth = depth.Get();
      const auto buffer = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(destination.Get()));
      const auto generation = native::AdaptiveResourceGeneration(destination.Get());
      const auto key = reinterpret_cast<uintptr_t>(&capture);
      rate::RegisterPresentOutput(key, reinterpret_cast<uintptr_t>(capture.device_identity), key, std::array{buffer});
      stream.application_output = rate::MatchPresentOutput(key, buffer);
      capture.dx12_ordered_sr_output = stream.application_output;
      capture.native_motion_source = reinterpret_cast<uintptr_t>(motion.Get());
      capture.native_depth_source = reinterpret_cast<uintptr_t>(depth.Get());
      capture.output_width = capture.output_height = 8;
      capture.contract.has_jitter = true;
      stream.temporal_source_new = true;
      stream.temporal_epoch = 13;
      stream.temporal_source.pair.current = {.output = stream.application_output,
          .source = {.kind = native::present_frame_policy::SourceKind::APPLICATION, .source = key,
              .generation = stream.application_output.generation, .sequence = 3},
          .time = {.ticks = 101}, .region = {.width = 8, .height = 8}};
      stream.standalone_source = {.frontend = stream.temporal_frontend, .application_color = buffer,
          .buffer_generation = 19, .application_attempt = 7, .source_epoch = 13, .source_sequence = 3, .complete_scene = true};
      submission::SetRecordingOwner(producer_list.Get(), submission::RecordingOwner::kBorrowedGame);
      submission::TrackUse(producer_list.Get(), &capture, submission::UseKind::kIndependentGuide);
      native::RegisterPresentGuideRead(&capture, producer_list.Get(), stream, 0);
      const auto& reader = capture.dx12_guide_read;
      Check(reader && reader->motion && reader->depth && SUCCEEDED(producer_list->Close()), "DX12 native pair registered");
      ComPtr<ID3D12GraphicsCommandList> postprocess;
      ComPtr<ID3D12Resource> sr_output;
      Check(SUCCEEDED(gpu.device->CreateCommandList(0, desc.Type, producer_allocator.Get(), nullptr, IID_PPV_ARGS(&postprocess)))
          && native::CreateScratchTexture(gpu.device.Get(), 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM,
              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
              &sr_output, L"Game SR intermediate"), "DX12 game postprocess list and SR output");
      capture.sr_source.resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(sr_output.Get()));
      capture.sr_source.resource_generation = native::AdaptiveResourceGeneration(sr_output.Get());
      native::standalone_sr_watch.Watch(capture, sr_output.Get());
      D3D12_RESOURCE_BARRIER transition{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {sr_output.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}};
      {
        namespace sr = renodx::addons::dlss5::sr;
        const sr::SourceScope scope(sr::Source::FFX, {}, transition.Transition.StateAfter);
        native::ObserveStandaloneSrTransition(postprocess.Get(), transition);
        Check(!capture.dx12_sr_read.recording, "DX12 provider state restore cannot prove a game read");
      }
      transition.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
      native::ObserveStandaloneSrTransition(postprocess.Get(), transition);
      postprocess->ResourceBarrier(1, &transition);
      Check(!capture.dx12_sr_read.recording, "DX12 split begin does not grant a reader");
      transition.Flags = D3D12_RESOURCE_BARRIER_FLAG_END_ONLY;
      native::ObserveStandaloneSrTransition(postprocess.Get(), transition);
      postprocess->ResourceBarrier(1, &transition);
      capture.dx12_sr_read = {};
      native::standalone_sr_watch.Watch(capture, sr_output.Get());
      auto application_read = std::move(capture.dx12_sr_read.recording);
      native::standalone_sr_watch.Reset();
      Check(application_read && SUCCEEDED(postprocess->Close()), "DX12 game read on a separate command list");
      // Hold the producer so the observed app Signal cannot be confused with
      // an already-completed or CPU-signalled value.
      struct ReleaseGate {
        ID3D12Fence* gate;
        ~ReleaseGate() { if (gate) gate->Signal(1); }
      } release{gate.Get()};
      Check(SUCCEEDED(producer->Wait(gate.Get(), 1)), "DX12 hold producer");
      ID3D12CommandList* batch[]{producer_list.Get(), postprocess.Get()};
      producer->ExecuteCommandLists(2, batch);
      Check(reader->forwarded_with_receipt.load() && reader->producer_queue == producer
          && guide_queue::intermediate.load().lock() == reader, "DX12 private reader forwarded on actual producer");
      Check(SUCCEEDED(producer->Signal(game.Get(), 2)) && SUCCEEDED(gpu.queue->Wait(game.Get(), 1))
          && !reader->game_waited.load() && !native::OrderStandaloneDx12GuideRead(capture, gpu.queue.Get()),
          "DX12 mismatched wait cannot order an intermediate source");
      Check(SUCCEEDED(gpu.queue->Wait(game.Get(), 2)) && reader->game_waited.load(), "DX12 exact game Signal/Wait");
      Check(!reader->private_ordered && !native::OrderStandaloneDx12GuideRead(capture, producer.Get())
          && native::OrderStandaloneDx12GuideRead(capture, gpu.queue.Get()) && reader->private_ordered,
          "DX12 application dependency alone cannot substitute for the producer's private fence");
      Check(SUCCEEDED(gate->Signal(1)), "DX12 release producer");
      release.gate = nullptr;
      const auto writer = submission::ObserveRecording(gpu.list.Get());
      submission::TrackUse(gpu.list.Get(), writer.get());
      gpu.list->CopyResource(destination.Get(), source.Get());
      capture.dx12_ordered_writes.push_back({.output = capture.dx12_ordered_sr_output,
          .resource = buffer, .resource_generation = generation, .recording = writer, .full_copy = true,
          .copy_source = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(source.Get())),
          .copy_source_generation = native::AdaptiveResourceGeneration(source.Get())});
      const auto current = [&] {
        return native::MatchesStandaloneDx12GuideRead(capture, stream, gpu.queue.Get(), destination.Get());
      };
#if defined(NR_NEXUS_DEV_CONTROL)
      capture.sr_sequence = 3;
      capture.dx12_full_sr_output = true;
      const auto decision = [&](bool selected = false) {
        native::Dx12GuideObservation event;
        event.Inspect(stream, destination.Get(), gpu.queue.Get(), &capture, selected);
        return event;
      };
#endif
      const auto observe = [&](ID3D12Resource* output, NVSDK_NGX_Result result) {
        auto observation = native::BeginStandaloneSrObservation(true);
        observation.Finish(result);
        renodx::addons::dlss5::bridge::OwnedParameters parameters;
        parameters.Set(NVSDK_NGX_Parameter_Output, output);
        const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
        const native::SuccessfulSrCoreScope scope(gpu.list.Get());
        native::ObserveSuccessfulD3D12SrOutput(nullptr, &parameters, true, observation);
        stream.application_time_ns = native::SteadyNowNs();
      };
      observe(source.Get(), NVSDK_NGX_Result_Fail);
      Check(stream.standalone_sr_activity.empty(), "DX12 failed SR does not consume a source window");
      observe(source.Get(), NVSDK_NGX_Result_Success);
      Check(stream.standalone_sr_activity.size() == 1, "DX12 AMD owner counts SR without an Intel frontend");
      capture.captured_ns = stream.application_time_ns;
      Check(!current(), "DX12 recorded-only copy is not submitted");
#if defined(NR_NEXUS_DEV_CONTROL)
      Check(std::strcmp(decision().reason, "buffer_not_submitted") == 0, "DEV separates pending final copy from missing SR");
#endif
      submit();
      Check(!current(), "DX12 unrelated whole copy cannot stand in for a consumed SR output");
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto missing = decision();
      Check(std::strcmp(missing.reason, "missing_cross_queue_scene") == 0 && missing.submitted_writes == 1
          && missing.game_waited && missing.forwarded && reader->submitted_ns > 0, "DEV separates private batch from SR read transition");
#endif
      capture.sr_sequence = 3;
      capture.dx12_full_sr_output = true;
      capture.source_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(key);
      capture.sr_source.handle = key;
      capture.sr_source.generation = 7;
      capture.sr_source.device = reinterpret_cast<uintptr_t>(capture.device_identity);
      Check(current() && !capture.SingleViewSameQueueScene(buffer),
            "DX12 an exact application dependency admits the first full scene from another queue");
      reader->game_waited.store(false);
      Check(!current(), "DX12 an unrelated whole copy without the actual game wait cannot qualify");
      reader->game_waited.store(true);
      capture.dx12_sr_read.recording = std::move(application_read);
      const auto signal_begin = reader->matched_signal_begin.exchange(1);
      Check(!current(), "DX12 a read after the observed Signal cannot qualify the final copy");
      reader->matched_signal_begin.store(signal_begin);
      Check(current() && !capture.HasOrderedScene(buffer, generation + 1)
          && !capture.HasOrderedScene(buffer + 1, generation), "DX12 exact buffer and generation through retirement");
      auto& final_copy = capture.dx12_ordered_writes.front();
      const auto first_copy = final_copy;
      auto other_copy = first_copy;
      ++other_copy.copy_source_generation;
      final_copy.ObserveNextWrite(other_copy);
      Check(!current(), "DX12 conflicting whole copies in one recording cannot identify a postprocessed scene");
      final_copy = first_copy;
      final_copy.copy_source = capture.sr_source.resource;
      final_copy.copy_source_generation = capture.sr_source.resource_generation;
      final_copy.operation = 6;
      capture.dx12_sr_overwrites.push_back({std::make_shared<submission::RecordingStatus>(), 1});
      Check(current(), "DX12 an unsubmitted overwrite cannot replace the SR version");
      capture.dx12_sr_overwrites.push_back({writer, 7});
      Check(current(), "DX12 game reuses SR storage after the final copy");
      capture.dx12_sr_overwrites.push_back({writer, 5});
      Check(!current(), "DX12 an overwrite before the final copy invalidates the SR version");
      capture.dx12_sr_overwrites.clear();
      final_copy = first_copy;
      {
        native::PresentGuideSet same_batch;
        same_batch.serial = 51;
        same_batch.sr_recording = std::make_shared<submission::RecordingStatus>();
        same_batch.dx12_guide_read = std::make_shared<guide_queue::GuideReadPacket>();
        same_batch.dx12_guide_read->producer_queue = same_batch.dx12_guide_read->present_queue = gpu.queue;
        same_batch.dx12_guide_read->capture_serial = same_batch.serial;
        same_batch.dx12_guide_read->forwarded_with_receipt.store(true);
        same_batch.dx12_sr_read.recording = std::make_shared<submission::RecordingStatus>();
        same_batch.dx12_sr_read.recording->commands_closed.store(true);
        native::StandaloneSceneWrite copy{.recording = std::make_shared<submission::RecordingStatus>()};
        same_batch.sr_recording->guide_order = {gpu.queue.Get(), 8, 9, 0};
        same_batch.dx12_sr_read.recording->guide_order = {gpu.queue.Get(), 8, 9, 1};
        copy.recording->guide_order = {gpu.queue.Get(), 8, 9, 2};
        Check(same_batch.OrderedFinalCopy(copy) && same_batch.HasOrderedSrRead(copy),
              "DX12 same DIRECT batch honors SR, postprocess and final copy positions");
        copy.recording->guide_order.position = 0;
        Check(!same_batch.OrderedFinalCopy(copy) && !same_batch.HasOrderedSrRead(copy),
              "DX12 same batch cannot qualify a copy ahead of postprocessing");
      }
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto selected = decision(true);
      Check(std::strcmp(selected.reason, "selected") == 0 && selected.single_sr && selected.ordered_scene,
          "DEV reports actual selected DX12 source");
#endif
      stream.temporal_source.pair.current.region.width = 4;
      Check(!current(), "DX12 a partial viewport cannot promote an intermediate");
      stream.temporal_source.pair.current.region.width = 8;
      stream.temporal_source_new = false;
      Check(!current(), "DX12 repeated source is not a new application frame");
      stream.temporal_source_new = true;
      const auto other = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(motion.Get()));
      rate::RegisterPresentOutput(other, reinterpret_cast<uintptr_t>(capture.device_identity), other, std::array{other});
      observe(motion.Get(), NVSDK_NGX_Result_Success);
      Check(current(), "DX12 an explicitly different output does not taint this source");
      rate::DestroyPresentOutput(other);
      observe(source.Get(), NVSDK_NGX_Result_Success);
      Check(stream.standalone_sr_activity.size() == 2 && !current(),
          "DX12 AMD rejects a second successful SR even when it did not supply guides");
#if defined(NR_NEXUS_DEV_CONTROL)
      const auto ambiguous = decision();
      Check(std::strcmp(ambiguous.reason, "sr_window_mismatch") == 0 && ambiguous.evaluations == 2,
          "DEV reports both successful SRs even with a single capture");
#endif
      stream.standalone_source_begin_ns = stream.standalone_sr_activity.front().observation.returned_ns;
      Check(!current(), "DX12 a later window cannot adopt a prior reader");
      stream.standalone_source_begin_ns = 0;
      stream.standalone_sr_activity.pop_back();
      Check(current(), "DX12 the original one-source window still matches");
      capture.dx12_ordered_writes.front().full_copy = false;
      Check(!current(), "DX12 a partial copy cannot promote an intermediate");
      capture.dx12_ordered_writes.front().full_copy = true;
      {
        auto alternate = gpu.Texture(8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_DEST);
        ComPtr<ID3D12GraphicsCommandList> overwrite;
        Check(SUCCEEDED(gpu.device->CreateCommandList(0, desc.Type, producer_allocator.Get(), nullptr,
            IID_PPV_ARGS(&overwrite))), "DX12 create pre-recorded game overwrite");
        auto& watch = native::standalone_sr_watch;
        watch.Watch(capture, sr_output.Get());
        const auto record = [&](ID3D12GraphicsCommandList* list) {
          list->CopyResource(alternate.Get(), source.Get());
          native::ObserveStandaloneSceneWrite(list, alternate.Get());
        };
        record(overwrite.Get());
        record(overwrite.Get());
        Check(SUCCEEDED(overwrite->Close()) && capture.dx12_sr_overwrites.empty(),
              "DX12 writes to the next SR target do not invalidate the current one");
        native::PresentGuideSet rotated;
        rotated.serial = 81;
        rotated.output_width = rotated.output_height = 8;
        rotated.captured_ns = capture.captured_ns + 1;
        rotated.sr_source.resource = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(alternate.Get()));
        rotated.sr_source.resource_generation = native::AdaptiveResourceGeneration(alternate.Get());
        rotated.dx12_guide_read = reader;
        rotated.sr_recording = submission::ObserveRecording(gpu.list.Get());
        submission::TrackUse(gpu.list.Get(), &rotated);
        gpu.list->CopyResource(alternate.Get(), source.Get());
        watch.Watch(rotated, alternate.Get());
        Check(rotated.dx12_sr_overwrites.size() == 1, "DX12 rotated SR inherits a pre-recorded overwrite only once");
        submit();
        ID3D12CommandList* writes[]{overwrite.Get()};
        gpu.queue->ExecuteCommandLists(1, writes);
        const auto copy_from_rotated = [&] {
          const auto recorded = submission::ObserveRecording(gpu.list.Get());
          submission::TrackUse(gpu.list.Get(), recorded.get());
          gpu.Transition(alternate.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
          gpu.list->CopyResource(destination.Get(), alternate.Get());
          gpu.Transition(alternate.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
          submit();
          return native::StandaloneSceneWrite{.recording = recorded, .copy_source = rotated.sr_source.resource,
              .copy_source_generation = rotated.sr_source.resource_generation, .operation = guide_queue::NextOperation()};
        };
        const auto copied = copy_from_rotated();
        Check(rotated.SrVersionOverwritten(copied), "DX12 pre-recorded copy overwrites rotated SR before its final copy");
        watch.Watch(rotated, alternate.Get());
        Check(!rotated.SrVersionOverwritten(copied), "DX12 prior submissions alone do not poison the next SR version");
        gpu.queue->ExecuteCommandLists(1, writes);
        Check(rotated.SrVersionOverwritten(copy_from_rotated()), "DX12 replay invalidates the next SR version");
        Check(SUCCEEDED(overwrite->Reset(producer_allocator.Get(), nullptr)) && SUCCEEDED(overwrite->Close()),
              "DX12 retire game overwrite");
        stream.standalone_source_begin_ns = rotated.captured_ns;
        for (int i = 0; i < 4; ++i) {
          record(gpu.list.Get());
          std::weak_ptr<submission::RecordingStatus> previous = submission::ObserveRecording(gpu.list.Get());
          submit();
          Check(rotated.dx12_sr_overwrites.empty() && previous.expired(),
                "DX12 a retained target cannot grow the retired SR window after disabling SR");
        }
        watch.Watch(rotated, alternate.Get());
        Check(rotated.dx12_sr_overwrites.empty(), "DX12 discarded game writes cannot move into a fresh source window");
        stream.standalone_source_begin_ns = 0;
        watch.Reset();
      }
      Check(!native::TakeRetiredGuideRead(capture), "DX12 a replayable producer still owns its private reader");
      Check(SUCCEEDED(producer_list->Reset(producer_allocator.Get(), nullptr)), "DX12 retire first producer recording");
      const auto prune = [] {
        const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
        native::PruneCompletedSubmissionUses();
      };
      prune();
      {
        auto other_reader = reader;
        Check(!native::TakeRetiredGuideRead(capture), "DX12 an outstanding reader prevents private storage reuse");
      }
      auto replacement = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      capture.motion = replacement.Get();
      Check(!native::TakeRetiredGuideRead(capture), "DX12 matching extents cannot replace clone identity");
      capture.motion = motion.Get();
      auto retired = native::TakeRetiredGuideRead(capture);
      Check(retired && !reader, "DX12 retired producer releases only its private storage");
      constexpr auto read_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      for (auto* clone : {motion.Get(), depth.Get()}) {
        gpu.Transition(clone, read_state, D3D12_RESOURCE_STATE_COMMON);
        gpu.Write(clone, clone == motion.Get() ? 0x35 : 0x63);
        gpu.Transition(clone, D3D12_RESOURCE_STATE_COMMON, read_state);
      }
      submit();
      ++capture.serial;
      capture.sr_recording = submission::ObserveRecording(producer_list.Get());
      submission::SetRecordingOwner(producer_list.Get(), submission::RecordingOwner::kBorrowedGame);
      submission::TrackUse(producer_list.Get(), capture.marker, submission::UseKind::kIndependentGuide);
      native::RegisterPresentGuideRead(&capture, producer_list.Get(), stream, 0, retired.get());
      Check(reader && reader != retired && reader->reader == retired->reader && reader->allocator == retired->allocator
          && reader->motion == retired->motion && reader->depth == retired->depth
          && !reader->forwarded_with_receipt.load() && !reader->game_waited.load() && !reader->private_ordered,
          "DX12 stable private storage with a fresh receipt");
      retired.reset();
      Check(SUCCEEDED(producer_list->Close()), "DX12 close second producer");
      producer->ExecuteCommandLists(1, batch);
      Check(reader->forwarded_with_receipt.load() && SUCCEEDED(producer->Signal(game.Get(), 3))
          && SUCCEEDED(gpu.queue->Wait(game.Get(), 3)), "DX12 second private reader submitted");
      for (auto* snapshot : {reader->motion.Get(), reader->depth.Get()}) {
        const auto transfer = gpu.CreateTextureTransfer(snapshot);
        gpu.Transition(snapshot, read_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(snapshot, transfer);
        gpu.Transition(snapshot, D3D12_RESOURCE_STATE_COPY_SOURCE, read_state);
        submit();
        const auto bytes = gpu.ReadTexture(transfer);
        const auto expected = snapshot == reader->motion.Get() ? 0x35 : 0x63;
        Check(!bytes.empty() && std::ranges::all_of(bytes, [expected](auto value) { return value == expected; }),
              "DX12 reused reader copies current M+D bytes");
      }
      producer->ExecuteCommandLists(1, batch);
      Check(SUCCEEDED(producer->Signal(game.Get(), 4)) && SUCCEEDED(gpu.queue->Wait(game.Get(), 4)),
            "DX12 replay producer without another private read");
      submit();
      Check(SUCCEEDED(producer_list->Reset(producer_allocator.Get(), nullptr)) && SUCCEEDED(producer_list->Close()),
            "DX12 retire replayed producer");
      prune();
      Check(!native::TakeRetiredGuideRead(capture), "DX12 replayed generation cannot lend private storage");
      ++capture.serial;
      Check(!current() && !capture.HasOrderedScene(buffer, generation), "DX12 previous reader cannot qualify a later source");
      // A direct renderer may never issue any application-buffer copy. Use a
      // real, untagged render target and a fresh private reader on that queue.
      ComPtr<ID3D12Resource> rendered;
      Check(native::CreateScratchTexture(gpu.device.Get(), 8, 8, DXGI_FORMAT_R8G8B8A8_UNORM,
                D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT,
                &rendered, L"Single-view application render target"), "DX12 render-only application buffer");
      const auto render_id = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(rendered.Get()));
      rate::RegisterPresentOutput(key, reinterpret_cast<uintptr_t>(capture.device_identity), key, std::array{buffer, render_id});
      stream.application_output = rate::MatchPresentOutput(key, render_id);
      stream.temporal_source.pair.current.output = stream.application_output;
      stream.temporal_source.pair.current.source.generation = stream.application_output.generation;
      stream.standalone_source.application_color = render_id;
      ComPtr<ID3D12GraphicsCommandList> prior_copy;
      Check(SUCCEEDED(gpu.device->CreateCommandList(0, desc.Type, producer_allocator.Get(), nullptr,
          IID_PPV_ARGS(&prior_copy))), "DX12 create replayable backbuffer writer");
      prior_copy->CopyResource(destination.Get(), source.Get());
      native::ObserveStandaloneSceneWrite(prior_copy.Get(), destination.Get(), nullptr, source.Get());
      Check(SUCCEEDED(prior_copy->Close()), "DX12 close replayable backbuffer writer");
      ID3D12CommandList* old_batch[]{prior_copy.Get()};
      gpu.queue->ExecuteCommandLists(1, old_batch);
      submit();
      stream.standalone_source_begin_ns = stream.application_time_ns;
      observe(sr_output.Get(), NVSDK_NGX_Result_Success);
      capture.captured_ns = stream.application_time_ns;
      capture.dx12_ordered_sr_output = stream.application_output;
      capture.dx12_ordered_writes.clear();
      capture.dx12_sr_read = {};
      capture.ObservePendingBufferWrites(native::standalone_scene_writes);
      Check(!capture.dx12_prior_buffer_writes.empty() && capture.dx12_ordered_writes.empty(),
            "DX12 a prior backbuffer execution is not a current scene write");
      Check(SUCCEEDED(producer_list->Reset(producer_allocator.Get(), nullptr)), "DX12 single-view producer reset");
      capture.sr_recording = submission::ObserveRecording(producer_list.Get());
      submission::SetRecordingOwner(producer_list.Get(), submission::RecordingOwner::kBorrowedGame);
      submission::TrackUse(producer_list.Get(), capture.marker, submission::UseKind::kIndependentGuide);
      native::RegisterPresentGuideRead(&capture, producer_list.Get(), stream, 0);
      Check(reader && reader->capture_serial == capture.serial && SUCCEEDED(producer_list->Close()),
            "DX12 render-only scene registers current native pair");
      const auto rendered_current = [&] {
        return native::MatchesStandaloneDx12GuideRead(capture, stream, gpu.queue.Get(), rendered.Get());
      };
      Check(!rendered_current(), "DX12 unsubmitted single-view scene cannot lend private guides");
      gpu.queue->ExecuteCommandLists(1, batch);
      submit();
      Check(rendered_current() && !capture.dx12_sr_read.recording
                && native::StandaloneDx12GuideSubmission(capture).second != 0,
            "DX12 first same-queue render-only scene uses the submitted native pair without image or transition");
      --stream.standalone_source.source_sequence;
      Check(!rendered_current(), "DX12 an earlier source sequence cannot lend a current native pair");
      ++stream.standalone_source.source_sequence;
      ++stream.standalone_source.buffer_generation;
      Check(!rendered_current(), "DX12 unrelated swapchain buffer generation must reject a native pair");
      --stream.standalone_source.buffer_generation;
      auto camera = std::make_shared<native::StreamlineCameraFrame>();
      camera->confirmed = true;
      camera->captured_ns = capture.captured_ns;
      camera->configuration = native::configuration_generation.load();
      camera->constants = native::StreamlineCameraConstants{};
      capture.streamline_camera = camera;
      Check(native::StandaloneStreamlineCamera(stream, &capture, rendered.Get()) == camera
                && !native::StandaloneStreamlineCamera(stream, &capture, destination.Get()),
            "DX12 render-only camera follows the confirmed motion and application buffer");
      capture.streamline_camera.reset();
      Check(!native::MatchesStandaloneDx12GuideRead(capture, stream, producer.Get(), rendered.Get())
          && !native::MatchesStandaloneDx12GuideRead(capture, stream, gpu.queue.Get(), destination.Get()),
          "DX12 render-only association requires the actual queue and application buffer");
      capture.dx12_sr_read.recording = capture.sr_recording;
      Check(rendered_current(), "DX12 SR transition alone is not a conflicting application write");
      capture.dx12_sr_read.recording = writer;
      Check(!rendered_current(), "DX12 reversed SR read cannot promote the render-only path");
      capture.dx12_sr_read = {};
      capture.dx12_ordered_writes.push_back(first_copy);
      Check(!rendered_current(), "DX12 another submitted buffer write blocks the render-only path");
      capture.dx12_ordered_writes.clear();
      capture.dx12_sr_overwrites.push_back({capture.sr_recording, guide_queue::NextOperation()});
      Check(!rendered_current(), "DX12 an explicit SR overwrite defeats single-view association");
      capture.dx12_sr_overwrites.clear();
      Check(rendered_current(), "DX12 single-view association resumes for an unambiguous scene");
      observe(sr_output.Get(), NVSDK_NGX_Result_Success);
      Check(!rendered_current(), "DX12 single-view mode rejects a second successful SR in the same window");
      Check(capture.SingleViewSameQueueScene(buffer), "DX12 an idle replayable list does not poison a later render");
      const auto direct_copy = submission::ObserveRecording(gpu.list.Get());
      submission::TrackUse(gpu.list.Get(), direct_copy.get());
      gpu.Transition(sr_output.Get(), read_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.list->CopyResource(destination.Get(), sr_output.Get());
      gpu.Transition(sr_output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, read_state);
      capture.dx12_ordered_writes.push_back({.output = stream.application_output, .resource = buffer,
          .resource_generation = generation, .recording = direct_copy, .full_copy = true,
          .copy_source = capture.sr_source.resource, .copy_source_generation = capture.sr_source.resource_generation});
      submit();
      Check(capture.HasOrderedScene(buffer, generation), "DX12 prior execution leaves a new direct copy valid");
      gpu.queue->ExecuteCommandLists(1, old_batch);
      submit();
      Check(SUCCEEDED(prior_copy->Reset(producer_allocator.Get(), nullptr)) && SUCCEEDED(prior_copy->Close()),
            "DX12 discard replayed list before presentation");
      prune();
      Check(!capture.HasOrderedScene(buffer, generation), "DX12 a replay supersedes the new direct backbuffer copy");
      capture.dx12_ordered_writes.clear();
      Check(!capture.SingleViewSameQueueScene(buffer), "DX12 replay alone cannot promote a render-only scene");
      stream.standalone_dx12_guides = {.frame = {13, 3}, .read = reader};
      stream.RetireDx12GuideFrontend();
      Check(!reader->HasCurrentFrontend() && !stream.standalone_dx12_guides.read
          && stream.standalone_sr_activity.empty(),
          "DX12 frontend retires the old delivery and source window");
      stream.temporal_fg_owner = false;
      observe(source.Get(), NVSDK_NGX_Result_Success);
      Check(stream.standalone_sr_activity.empty(), "DX12 ordinary NR cannot inherit an independent FG observation");
      rate::DestroyPresentOutput(key);
      native::present_streams.erase(&capture);
      Check(SUCCEEDED(postprocess->Reset(producer_allocator.Get(), nullptr)) && SUCCEEDED(postprocess->Close()),
            "DX12 postprocess retirement");
      Check(SUCCEEDED(producer_list->Reset(producer_allocator.Get(), nullptr)) && SUCCEEDED(producer_list->Close()),
            "DX12 producer retirement");
      guide_queue::intermediate.store({});
      {
        namespace backend = renodx::addons::dlss5::temporal_backend;
        auto color = gpu.Texture();
        auto readback = gpu.CreateTextureTransfer(color.Get());
        PresentRingFaceProbe face(&gpu, color.Get(), nullptr, PresentRingFaceProbe::Mode::NATIVE_ROUTE);
        const auto owner = reinterpret_cast<uintptr_t>(&face);
        const auto target = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(color.Get()));
        // ReShade matches the raw resource face, while the private SR reader uses COM identity.
        rate::RegisterPresentOutput(owner, reinterpret_cast<uintptr_t>(capture.device_identity), owner,
            std::array{reinterpret_cast<uintptr_t>(color.Get()), target});
        auto& direct = native::present_streams[&face];
        direct.application_output = rate::MatchPresentOutput(owner, target);
        direct.temporal_fg_owner = true;
        direct.temporal_fg_ui.installed_engine = renodx::addons::dlss5::ui::independent_fg_panel::Engine::INTEL_XEFG;
        direct.temporal_frontend = owner;
        direct.standalone_dx12_queue = gpu.queue;
        direct.standalone_dx12_buffer_generation = 1;
        direct.standalone_dx12_guide_frontend = std::make_shared<guide_queue::GuideFrontend>(owner, 1);
        direct.temporal_source_new = true;
        direct.temporal_epoch = 7;
        direct.temporal_source.pair.current.region = {.width = 8, .height = 8};
        direct.standalone_source = {.frontend = owner, .application_color = target, .buffer_generation = 1,
                                    .source_epoch = 7, .complete_scene = true};
        const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(&face);
        auto& sr = native::features[handle];
        sr.source_generation = 17;
        native::standalone_xefg_frontend.store(owner);
        const auto was_enabled = native::enabled.exchange(true);
        const auto previous_hook = native::hook_point.exchange(native::kHookPresent);
        auto companion = std::make_shared<backend::client::Module>();
        const auto previous_module = std::exchange(backend::client::modules.current, companion);
        struct Probe {
          d3d12_test::TextureTransfer* readback;
          backend::FrameDx12 observed;
          unsigned records;
          bool reject;
        };
        static Probe probe;
        companion->create = +[](const backend::CreateDx12*, void** output) noexcept {
          *output = &probe;
          return backend::Result::READY;
        };
        companion->record_shared_guides = +[](void*, const backend::FrameDx12* frame, backend::AmdFlowRefinement,
            backend::OutputDx12* output, backend::MotionSourceDx12* origin, backend::AmdFlowReceiptDx12*,
            backend::StandaloneDepthPrefixDx12*, backend::DepthPolicy) noexcept {
          probe.observed = *frame;
          ++probe.records;
          if (probe.reject) return backend::Result::INVALID_INPUT;
          const D3D12_TEXTURE_COPY_LOCATION from{.pResource = frame->color, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
          const D3D12_TEXTURE_COPY_LOCATION to{.pResource = probe.readback->readback.Get(),
              .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = probe.readback->footprint};
          native::Transition(frame->commands, frame->color, frame->color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
          frame->commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
          native::Transition(frame->commands, frame->color, D3D12_RESOURCE_STATE_COPY_SOURCE, frame->color_state);
          *origin = frame->native_motion ? backend::MotionSourceDx12::NATIVE : backend::MotionSourceDx12::AMD_ESTIMATED;
          *output = {.result = backend::Result::READY, .motion = frame->native_motion, .depth = frame->native_depth,
                     .source_generation = frame->source_generation, .source_sequence = frame->source_sequence};
          return output->result;
        };
        companion->commit = +[](void*, const backend::SubmittedDx12*) noexcept {};
        companion->destroy = +[](void*) noexcept {};
        const auto check_direct = [&](bool have_motion, bool have_depth, bool reject_early = false) {
          const auto sequence = ++sr.sr_sequence;
          direct.temporal_source.pair.current.source.sequence = direct.standalone_source.source_sequence = sequence;
          auto& set = native::present_guide_sets[0];
          set.device_identity = capture.device_identity;
          set.source_handle = handle;
          set.output = direct.application_output;
          set.serial = sequence;
          set.captured_ns = direct.application_time_ns = native::SteadyNowNs();
          set.sr_configuration = native::configuration_generation.load();
          set.sr_sequence = sequence;
          set.sr_source = {.handle = owner, .generation = sr.source_generation, .resource = target};
          set.contract.input_width = set.contract.input_height = 8;
          set.dx12_full_sr_output = set.dx12_guide_read_required = set.observes_scene_writes = true;
          set.motion = have_motion ? motion.Get() : nullptr;
          set.depth = have_depth ? depth.Get() : nullptr;
          set.marker = &set;
          Check(SUCCEEDED(producer_list->Reset(producer_allocator.Get(), nullptr)), "DX12 direct SR reset");
          set.sr_recording = submission::ObserveRecording(producer_list.Get());
          submission::SetRecordingOwner(producer_list.Get(), submission::RecordingOwner::kBorrowedGame);
          submission::TrackUse(producer_list.Get(), set.marker, submission::UseKind::kIndependentGuide);
          native::RegisterPresentGuideRead(&set, producer_list.Get(), direct, target);
          Check(set.dx12_guide_read && SUCCEEDED(producer_list->Close()), "DX12 direct SR private reader");
          // A clone can exist even when the reader could not snapshot that component.
          set.depth = depth.Get();
          const auto before = static_cast<uint8_t>(42 + sequence);
          gpu.Write(color.Get(), before);
          submit();
          gpu.queue->ExecuteCommandLists(1, batch);
          const auto attempt = native::BeginOrdinaryPresentAttempt(&face.queue, &face);
          Check(attempt && native::SelectStandaloneNativeGuides(direct, color.Get(), gpu.queue.Get(), false, false) == &set,
                "DX12 direct SR has a selected private reader");
          auto& event = native::ordinary_present_attempts.at(&face);
          Check(event.output == direct.application_output && event.pre_effects_full_color && event.event_access.allowed
                    && event.backbuffer == target && native::EffectiveIndependentFgEnabled(),
                "DX12 XeFG source has the ordinary pre-effects owner");
          probe = {.readback = &readback, .reject = reject_early};
          unsigned flushes = 0;
          face.queue.flush = [&]() { ++flushes; };
          native::RecordStandaloneD3DSource(&face.queue, &face, native::StandaloneSourceTurn::EARLY_GUIDES);
          face.queue.flush = {};
          gpu.Write(color.Get(), 219);
          submit();
          if (reject_early) {
            Check(probe.records == 1 && !direct.standalone_guides.HasGuides(7, sequence),
                  "DX12 failed early estimate leaves the source without a receipt");
            event.effects_may_have_written = true;
            probe.reject = false;
            native::RecordStandaloneD3DSource(&face.queue, &face, native::StandaloneSourceTurn::NORMAL);
            Check(probe.records == 1 && !direct.standalone_guides.HasGuides(7, sequence),
                  "DX12 XeFG cannot retry the failed estimate using a preceding effect's color");
          } else if (have_motion && have_depth) {
            Check(flushes == 0 && probe.records == 0 && !direct.standalone_guides.HasGuides(7, sequence),
                  "DX12 complete native pair keeps the deferred XeFG path");
          } else {
            Check(flushes == 1, "DX12 partial native XeFG guides drain prior writes before estimation");
            Check(probe.records == 1, "DX12 partial native XeFG guides record one estimate");
            Check(probe.observed.color == color.Get() && probe.observed.native_motion == set.dx12_guide_read->motion.Get()
                && probe.observed.native_depth == set.dx12_guide_read->depth.Get(), "DX12 XeFG estimates from the private reader");
            Check(direct.standalone_guides.HasGuides(7, sequence), "DX12 early guides retain the source identity");
            Check(std::ranges::all_of(gpu.ReadTexture(readback), [before](uint8_t pixel) { return pixel == before; }),
                "DX12 partial native XeFG guides sample the application color before a preceding effect");
          }
          native::EndOrdinaryPresentAttempt(attempt);
          Check(SUCCEEDED(producer_list->Reset(producer_allocator.Get(), nullptr)) && SUCCEEDED(producer_list->Close()),
                "DX12 direct SR retires its replayable recording after the private read");
          prune();
          set = {};
        };
        check_direct(true, true);
        check_direct(true, false);
        check_direct(false, true);
        check_direct(true, false, true);
        probe = {};
        direct.RetireDx12GuideFrontend();
        native::present_streams.erase(&face);
        native::features.erase(handle);
        rate::DestroyPresentOutput(owner);
        backend::client::modules.current = previous_module;
        native::enabled.store(was_enabled);
        native::hook_point.store(previous_hook);
        std::cout << "PASS DX12 partial native XeFG estimation precedes FX while the native pair stays deferred\n";
      }
      native::independent_fg_enabled.store(saved_fg);
      native::temporal_guide_estimation_enabled.store(saved_estimation);
      native::independent_dxgi_backend.store(saved_engine);
      native::standalone_xefg_frontend.store(saved_xefg);
      std::cout << "PASS DX12 private native M+D reader, ordered cross-queue whole-copy source and stale rejection\n";
      std::cout << "PASS DX12 native guide scene association by same-queue render, cross-queue dependency and overwrite rejection\n";
    }
    const UINT width = native_ngx ? 960u : 8u;
    const UINT height = native_ngx ? 540u : 8u;
    const DXGI_FORMAT color_format = native_ngx
        ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
    const auto wait_present_fence = [](ID3D12Fence* fence, uint64_t value) {
      if (fence == nullptr || value == 0) return;
      if (fence->GetCompletedValue() < value) {
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        Check(event != nullptr, "Present fence event");
        const HRESULT signal = fence->SetEventOnCompletion(value, event);
        const DWORD wait = SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
        CloseHandle(event);
        Check(wait == WAIT_OBJECT_0, "bounded Present GPU completion");
      }
      const auto completed = fence->GetCompletedValue();
      Check(completed != UINT64_MAX && completed >= value, "Present fence confirms GPU completion");
    };
    const auto wait_service_fence = [&](const native::fg_service::Stream& stream) {
      wait_present_fence(stream.fence, stream.submitted);
    };
    if (native_ngx) {
      std::cout << "NATIVE_NGX runtime=" << native::direct_runtime_requirements.file_version
                << " sha256=" << native::direct_runtime_sha256
                << " input=" << width << 'x' << height << std::endl;
    }
    auto color = gpu.Texture(width, height, color_format);
    auto hudless = gpu.Texture(width, height, color_format);
    gpu.Write(color.Get(), 64);
    gpu.Write(hudless.Get(), 96);
    gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    auto& owner = native::present_streams[nullptr];
    owner.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    owner.backbuffer_width = width;
    owner.backbuffer_height = height;
    owner.backbuffer_format = color_format;
    owner.prefg_target_valid = true;
    owner.prefg_target.diagnostic.bypass_host_look = true;
    owner.prefg_target.pass_transfer_strength[0] = 1.f;
    owner.prefg_target.pass_color_strength[0] = 1.f;
    if (r3_warp) {
      namespace backend = renodx::addons::dlss5::temporal_backend;
      namespace adapter = backend::standalone_xefg_present;
      const auto* key = static_cast<const void*>(&gpu);
      auto& window = native::present_streams[key];
      const uintptr_t frontend = reinterpret_cast<uintptr_t>(key);
      const auto previous_frontend = native::standalone_xefg_frontend.exchange(frontend);
      window.temporal_frontend = frontend;
      window.temporal_epoch = 7;
      window.standalone_source.complete_scene = true;
      window.standalone_source.source_epoch = 7;
      window.standalone_source.source_sequence = 4;
      window.standalone_source_begin_ns = 100;
      auto& pair = window.temporal_source.pair;
      pair.current.source.sequence = 4;
      pair.current.region = {0, 0, width, height};
      pair.previous.source.sequence = 3;
      pair.continuous = true;
      auto application_color = gpu.Texture(width, height, color_format);
      auto motion = gpu.Texture(width, height, DXGI_FORMAT_R16G16_FLOAT);
      auto depth = gpu.Texture(width, height, DXGI_FORMAT_R16_FLOAT);
      constexpr uint64_t color_generation = 23;
      Check(SUCCEEDED(application_color->SetPrivateData(native::kAdaptiveOutputIdentityGuid, sizeof(color_generation),
                                                          &color_generation)), "give the real color resource its owner generation");
      ComPtr<ID3D12Fence> model_fence;
      Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&model_fence))),
            "mixed XeFG depth has a separate model fence");
      auto context = std::make_shared<backend::client::Dx12Context>(gpu.device.Get(), width, height, color_format, backend::Shader{});
      context->module = std::make_shared<backend::client::Module>();
      auto& delivery = window.temporal_delivery;
      delivery.context = context;
      delivery.guides = {.motion = motion.Get(), .depth = depth.Get(), .source_generation = 7, .source_sequence = 4,
          .width = width, .height = height, .motion_ready = true, .depth_ready = true};
      delivery.fence = gpu.fence;
      delivery.value = 8;
      delivery.motion_source = backend::MotionSourceDx12::NATIVE;
      delivery.depth_policy = backend::DepthPolicy::EVERY_FRAME;
      delivery.standalone_depth_fence = model_fence;
      delivery.standalone_depth_value = 11;
      auto proof = std::make_shared<native::StreamlineCameraFrame>();
      proof->confirmed = true;
      proof->configuration = native::configuration_generation.load();
      proof->captured_ns = 130;
      proof->constants = native::StreamlineCameraConstants{
          .view = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, .2f, 0.f, 0.f, 1.f},
          .projection = backend::standalone_xefg_camera::internal::SdkProjection(
              {.focal_x = 1.f, .focal_y = 1.2f, .inverse_offset = .02f, .inverse_numerator = .60f}, false),
          .jitter_x = .25f, .jitter_y = -.125f};
      native::PresentGuideSet capture;
      capture.serial = 1;
      capture.sr_source.resource_generation = color_generation;
      capture.captured_ns = 140;
      capture.output_width = width;
      capture.output_height = height;
      capture.motion = motion.Get();
      capture.native_motion_source = reinterpret_cast<uintptr_t>(motion.Get());
      capture.streamline_camera = proof;
      const auto camera = native::StandaloneStreamlineCamera(window, &capture, application_color.Get());
      native::PublishStandaloneStreamlineCamera(window, camera, delivery, &capture, 7, 4);
      Check(camera == proof && window.standalone_explicit_camera.native_depth == 0 && delivery.native_depth_source == 0,
            "the production camera turn publishes proven motion with no native depth resource or identity");
      const backend::WindowFrameDx12 frame{.motion = motion.Get(), .depth = depth.Get(),
          .source_epoch = 7, .source_sequence = 4};
      const auto resolve = [&] {
        adapter::FrameInputs inputs{.complete_base = {.texture = application_color.Get()},
            .motion = {.texture = motion.Get()}, .depth = {.texture = depth.Get()}, .complete_base_known = true};
        native::ResolveStandaloneXeFGInputs(&frame, nullptr, &inputs, nullptr);
        return inputs;
      };
      for (const auto policy : {backend::DepthPolicy::EVERY_FRAME, backend::DepthPolicy::INTERMITTENT,
                               backend::DepthPolicy::FIXED_PLANE}) {
        delivery.depth_policy = policy;
        const auto inputs = resolve();
        Check(inputs.camera.available && inputs.camera.view[12] == .2f
                  && inputs.camera.jitter_pixels == std::array{.25f, -.125f}
                  && std::abs(inputs.camera.projection[10] - -.02f) < 1e-5f && inputs.camera.projection[14] == .60f
                  && inputs.relative_depth_device_scale && std::abs(*inputs.relative_depth_device_scale - .58f) < 1e-5f
                  && inputs.shared_depth_policy == policy && inputs.estimate_reference_sequence == 3,
              "native motion plus shared depth keeps the real camera, phase and projected depth encoding");
        Check(inputs.motion.texture == motion.Get() && inputs.depth.texture == depth.Get()
                  && inputs.motion.offset.x == 0 && inputs.motion.offset.y == 0
                  && inputs.motion.extent.x == width && inputs.motion.extent.y == height
                  && inputs.guides_fence == gpu.fence.Get() && inputs.guides_value == 8
                  && inputs.depth.producer_fence == model_fence.Get() && inputs.depth.producer_value == 11,
              "native motion and shared depth keep the admitted view and their ordered GPU dependencies");
      }
      {
        namespace xefg = backend::standalone_xefg;
        namespace panel = renodx::addons::dlss5::ui::independent_fg_panel;
        const bool previous_estimation = native::temporal_guide_estimation_enabled.exchange(false);
        const auto previous_request = native::independent_fg_enabled.exchange(1);
        Check(!native::EffectiveIndependentFgEnabled() && native::IndependentFgEnabledForEngine(native::kNvidiaVfgEngine),
              "upgrading leaves a dormant request dormant and preserves the color-only backend");
        native::independent_fg_enabled.store(panel::kNativeFgRequest);
        Check(native::EffectiveIndependentFgEnabled() && !native::EstimatedIndependentFgEnabled()
                  && !native::ExternalIndependentFgGuideFeedEnabled() && !native::EffectiveNativeDlaaEnabled(),
              "native-only DXGI does not enable estimation, external provisioning or standalone DLAA");
        {
          backend::client::GuideSubmission submitter;
          backend::client::Delivery adapted;
          auto companion = std::make_shared<backend::client::Module>();
          const auto previous_module = std::exchange(backend::client::modules.current, companion);
          companion->create_native_guides = +[](const backend::CreateDx12* info, void** output) noexcept {
            if (!info->normalize_native_depth || info->estimate_depth) return backend::Result::INVALID_INPUT;
            *output = info->device;
            return backend::Result::READY;
          };
          companion->record_native_guides = +[](void*, const backend::FrameDx12* source, backend::OutputDx12* output,
              backend::MotionSourceDx12* origin) noexcept {
            if (source->want_estimated_depth) return backend::Result::INVALID_INPUT;
            *output = {.result = backend::Result::READY, .motion = source->native_motion, .depth = source->native_depth,
                       .source_generation = source->source_generation, .source_sequence = source->source_sequence,
                       .motion_ready = true, .depth_ready = true};
            *origin = backend::MotionSourceDx12::NATIVE;
            return output->result;
          };
          companion->commit = +[](void*, const backend::SubmittedDx12*) noexcept {};
          companion->destroy = +[](void*) noexcept {};
          backend::FrameDx12 source{.color = application_color.Get(), .source_generation = 7, .source_sequence = 4,
                                    .native_motion = motion.Get(), .motion_includes_jitter = true};
          const auto adapt = [&] {
            return submitter.Submit(gpu.queue.Get(), source, {}, &adapted, nullptr, 0, nullptr, {}, nullptr,
                nullptr, {}, nullptr, nullptr, true, true, backend::DepthPolicy::EVERY_FRAME, false, false, true);
          };
          Check(!adapt(), "native-only FG leaves missing depth on the base frame");
          source.native_depth = depth.Get();
          Check(!adapt() && submitter.submitted == 0, "native-only FG cannot estimate missing jitter");
          source.native_jitter_known = true;
          Check(adapt() && adapted.context->native_only && !adapted.context->estimates_depth
                    && !adapted.standalone_estimate_requested && adapted.motion_source == backend::MotionSourceDx12::NATIVE
                    && adapted.depth_binding == backend::client::DepthBindingDx12::NATIVE && adapted.HasGuides(7, 4),
                "the native-only companion records and submits without any estimation entry");
          wait_present_fence(adapted.fence.Get(), adapted.value);

          // The real native adapter only has a motion pair *after* its
          // first submission. A perpetually reset producer never reaches FG.
          namespace input = renodx::addons::dlss5::fg::input;
          namespace game = native::native_fg_input;
          companion->record_native_guides = +[](void*, const backend::FrameDx12* frame, backend::OutputDx12* result,
              backend::MotionSourceDx12* origin) noexcept {
            *result = {.result = frame->reset ? backend::Result::WARMING : backend::Result::READY,
                       .motion = frame->native_motion, .depth = frame->native_depth,
                       .source_generation = frame->source_generation, .source_sequence = frame->source_sequence,
                       .motion_ready = !frame->reset, .depth_ready = true};
            if (!frame->reset) *origin = backend::MotionSourceDx12::NATIVE;
            return result->result;
          };
          native::PresentStream converted;
          converted.temporal_frontend = frontend;
          converted.temporal_fg_owner = true;
          converted.standalone_source.complete_scene = true;
          const auto original_input = input::route.Selected();
          input::route.Configure(input::Source::DLSS_G);
          input::route.Attach(frontend);
          const auto lease = input::route.Begin(input::Source::DLSS_G, 0);
          input::route.Complete(lease, true, true);
          const auto submit = [&](uint64_t sequence, uint64_t token) {
            auto& packet = game::batch.For(lease, token);
            packet.motion = game::Capture(game::Role::MOTION, motion.Get(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0, 0, width, height, true, nullptr);
            packet.depth = game::Capture(game::Role::DEPTH, depth.Get(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0, 0, width, height, true, nullptr);
            packet.parameters = game::Parameters{.scale_x = 1.f, .scale_y = 1.f, .jittered = true};
            packet.prepared = true;
            source.source_sequence = sequence;
            native::SubmitGameFgGuides(converted, gpu.queue.Get(), source);
            auto& output = converted.standalone_guides;
            if (output.HasGuides(7, sequence)) wait_present_fence(output.fence.Get(), output.value);
            return converted.native_input.Matches(frontend, 7, sequence) && output.HasNativePair(7, sequence);
          };
          Check(!submit(1, 0) && converted.standalone_guides.HasGuides(7, 1)
                    && submit(2, 1) && !submit(3, 1) && !submit(4, 2) && submit(5, 3),
                "native FG warms once, consumes each SDK token once and warms again after a gap");
          auto layer = game::Capture(game::Role::HUDLESS, motion.Get(),
              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0, 0, width, height, true, nullptr);
          auto base_shape = motion->GetDesc();
          Check(layer.FitsLayer(base_shape), "a matching auxiliary texture survives handoff");
          base_shape.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
          Check(!layer.FitsLayer(base_shape) && converted.native_input.Matches(frontend, 7, 5),
                "a foreign color format cannot cancel a valid motion/depth pair");
          layer.width--;
          Check(!layer.FitsLayer(motion->GetDesc()), "a partial auxiliary texture cannot cover the full base");
          input::route.Complete(lease, false, true);
          Check(!converted.native_input.Matches(frontend, 7, 5), "an SDK off edge revokes the ready pair immediately");
          std::cout << "NR_RELEASE_PARITY native-fg-input guide-pair warmup=once duplicate=ignored"
                       " gap=reset foreign-layer=omitted disable=revoked\n";
          input::route.Configure(original_input);
          game::batch = {};
          backend::client::modules.current = previous_module;
        }
        {
          namespace game = native::native_fg_input;
          auto enhanced = gpu.Texture(width, height, color_format);
          gpu.Write(enhanced.Get(), 80);
          gpu.Transition(enhanced.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
          game::Receipt layers;
          layers.hudless = game::Capture(game::Role::HUDLESS, hudless.Get(), NATIVE_INPUT_STATE,
              0, 0, width, height, true, nullptr);
          game::TransferEdit(&layers, gpu.device.Get(), gpu.list.Get(), enhanced.Get(), color.Get(), NATIVE_INPUT_STATE);
          auto* result = layers.edited_hudless.texture.Get();
          Check(result && result != hudless.Get(), "native FG derives a distinct, frame-owned HUD-less layer");
          auto transfer = gpu.CreateTextureTransfer(result);
          gpu.Transition(result, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
          gpu.RecordTextureReadback(result, transfer);
          gpu.Transition(result, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
          submit();
          const auto pixels = gpu.ReadTexture(transfer);
          Check(pixels.size() == width * height * 4, "HUD-less transfer dimension");
          for (size_t i = 0; i < pixels.size(); ++i) {
            Check(pixels[i] == (i % 4 == 3 ? 96 : 112), "preserve B-H and alpha after a +16 base edit");
          }
          std::cout << "NR_RELEASE_PARITY native-fg-input hudless base=64 edit=80 original=96 enhanced="
                    << unsigned(pixels[0]) << " alpha=" << unsigned(pixels[3]) << '\n';
          auto overlay = gpu.Texture(width, height, color_format);
          std::vector<uint8_t> original_ui(width * height * 4, 16);
          for (size_t i = 3; i < original_ui.size(); i += 4) original_ui[i] = 128;
          auto upload = gpu.CreateTextureTransfer(overlay.Get());
          gpu.Transition(overlay.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
          gpu.UploadTexture(overlay.Get(), upload, original_ui.data(), original_ui.size(), width * 4);
          gpu.Transition(overlay.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
          layers.ui = game::Capture(game::Role::UI, overlay.Get(), NATIVE_INPUT_STATE, 0, 0, width, height, true, nullptr);
          game::TransferEdit(&layers, gpu.device.Get(), gpu.list.Get(), enhanced.Get(), color.Get(), NATIVE_INPUT_STATE);
          auto* scene = layers.edited_hudless.texture.Get();
          auto* ui = layers.edited_ui.texture.Get();
          Check(scene && ui && ui != overlay.Get(), "derive an owned scene and UI pair");
          auto scene_copy = gpu.CreateTextureTransfer(scene);
          auto ui_copy = gpu.CreateTextureTransfer(ui);
          const auto read_layer = [&](ID3D12Resource* texture, auto& copy) {
            gpu.Transition(texture, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
            gpu.RecordTextureReadback(texture, copy);
            gpu.Transition(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
          };
          read_layer(scene, scene_copy);
          read_layer(ui, ui_copy);
          submit();
          const auto h = gpu.ReadTexture(scene_copy);
          const auto u = gpu.ReadTexture(ui_copy);
          for (size_t i = 0; i < pixels.size(); i += 4) {
            Check(h[i + 3] == 96 && u[i + 3] == 128, "preserve scene and UI alpha");
            for (size_t c = 0; c < 3; ++c) {
              const auto composed = u[i + c] + (1.0f - u[i + 3] / 255.0f) * h[i + c];
              Check(h[i + c] == 112 && u[i + c] == 24 && std::abs(composed - 80.0f) < 1.0f,
                  "premultiplied UI retains the complete NR edit under 50 percent alpha");
            }
          }
          std::cout << "NR_RELEASE_PARITY native-fg-input paired scene=" << unsigned(h[0]) << " ui="
                    << unsigned(u[0]) << " alpha=" << unsigned(u[3]) << " enhanced=80\n";
        }
        native::independent_fg_enabled.store(previous_request);
        native::temporal_guide_estimation_enabled.store(previous_estimation);
        const auto previous = delivery;
        const auto previous_camera = window.standalone_explicit_camera;
        window.standalone_explicit_camera = {};
        delivery.standalone_depth_fence.Reset();
        delivery.standalone_depth_value = 0;
        delivery.native_depth = true;
        delivery.native_depth_inverted = false;
        delivery.native_depth_convention_known = true;
        capture.native_depth_source = reinterpret_cast<uintptr_t>(depth.Get());
        delivery.native_depth_source = capture.native_depth_source;
        context->module->read_camera_with_device_depth = +[](void*, uint64_t, uint64_t, backend::CameraEstimateDx12*,
            backend::CameraReadStatusDx12* status, backend::CameraDepthMapDx12*) noexcept {
          status->stage = backend::CameraReadStageDx12::PENDING;
          return false;
        };
        const auto stamp = [&](uint64_t sequence, std::array<float, 2> jitter) {
          return delivery.StampNativePair(capture.serial, capture.native_motion_source,
              capture.native_depth_source, 7, sequence, jitter);
        };
        Check(!stamp(3, {.25f, -.125f}) && !stamp(4, {.625f, 0.f}) && !resolve().camera.available,
              "late fits cannot promote a different SR capture or an invalid raster phase");
        const bool stamped = stamp(4, {.25f, -.125f});
        const auto pending = resolve();
        const bool approximate = pending.camera.available && pending.camera.domain == xefg::CameraDomain::SR_APPROXIMATION
            && pending.camera_read.stage == backend::CameraReadStageDx12::DISABLED
            && std::ranges::equal(pending.camera.view, backend::standalone_xefg_camera::VirtualCamera::VIEW)
            && std::ranges::equal(pending.camera.projection, backend::standalone_xefg_camera::VirtualCamera::Projection(width, height));
        const bool phase = pending.camera.jitter_pixels == std::array{.25f, -.125f};
        const bool sr_pair = stamped && pending.motion.texture == motion.Get() && pending.depth.texture == depth.Get()
            && pending.motion_scale_x == width && pending.motion_scale_y == height
            && pending.guides_fence == gpu.fence.Get() && pending.guides_value == 8
            && !pending.shared_depth_policy && !pending.relative_depth_device_scale;
        Check(sr_pair && approximate && phase, "native pair keeps phase, scale and fence without waiting for the camera fit");
        delivery.native_depth_convention_known = false;
        Check(!resolve().camera.available, "unknown device depth cannot use the SR approximation");
        delivery.native_depth_convention_known = true;
        delivery.guides.source_sequence = 3;
        const bool stale_rejected = !resolve().camera.available;
        delivery.guides.source_sequence = 4;
        delivery.native_depth_inverted = true;
        delivery.reset = true;
        const auto reset = resolve();
        const xefg::FrameHistory prior{.epoch = 7, .sequence = 3, .camera_domain = pending.camera.domain};
        const xefg::FrameHistory current{.epoch = 7, .sequence = 4, .camera_domain = reset.camera.domain};
        const bool resets = reset.camera.available && reset.camera.reset_history && current.Follows(prior)
            && !current.Follows({.epoch = 7, .sequence = 3, .camera_domain = xefg::CameraDomain::SCENE});
        Check(stale_rejected && resets, "native SR rejects stale guides and restarts on reset or camera domain change");
        delivery.native_depth_inverted = false;
        native::PublishStandaloneStreamlineCamera(window, camera, delivery, &capture, 7, 4);
        const auto authored = resolve();
        const bool explicit_priority = authored.camera.available && authored.camera.domain == xefg::CameraDomain::SCENE
            && authored.camera.view[12] == .2f && authored.camera_read.stage == backend::CameraReadStageDx12::READY;
        Check(explicit_priority, "proven game camera takes precedence over the SR approximation");
        std::cout << "NR_XEFG_NATIVE sr_pair=" << sr_pair << " camera_approximate=" << approximate
                  << " explicit_priority=" << explicit_priority << " phase=" << phase
                  << " stale_rejected=" << stale_rejected << " reset=" << resets << '\n';
        context->module->read_camera_with_device_depth = nullptr;
        capture.native_depth_source = 0;
        delivery = previous;
        window.standalone_explicit_camera = previous_camera;
      }
      delivery.native_motion_source = 0;
      Check(!resolve().camera.available, "unproven native motion cannot reuse a camera receipt");
      delivery.native_motion_source = capture.native_motion_source;
      pair.current.region = {2, 1, 4, 6};
      Check(!native::StandaloneStreamlineCamera(window, &capture, application_color.Get()),
            "an unproven application crop cannot inherit the full-view camera");
      pair.current.region = {0, 0, width, height};
      proof->constants->projection[11] = 0.f;
      Check(!resolve().camera.available, "an unsupported real projection cannot inherit a virtual camera");
      window.standalone_explicit_camera = {};
      Check(!resolve().camera.available, "missing real camera keeps the base when only synthetic depth is available");
      constexpr std::array identity_view{1.f, 0.f, 0.f, 0.f,
                                         0.f, 1.f, 0.f, 0.f,
                                         0.f, 0.f, 1.f, 0.f,
                                         0.f, 0.f, 0.f, 1.f};
      for (const auto motion_source : {backend::MotionSourceDx12::AMD_ESTIMATED, backend::MotionSourceDx12::NV_ESTIMATED}) {
        delivery.motion_source = motion_source;
        const auto estimated = resolve();
        Check(estimated.camera.available && std::ranges::equal(estimated.camera.view, identity_view)
                  && estimated.camera.jitter_pixels == std::array{0.f, 0.f},
              "fully estimated input uses an identity virtual view with zero raster jitter");
        const auto& projection = estimated.camera.projection;
        Check(projection[11] == 1.f && projection[15] == 0.f
                  && std::abs(projection[10] + projection[14] / .1f - 1.f) < 1e-6f
                  && std::abs(projection[10] + projection[14] / 100000.f) < 1e-6f
                  && !estimated.relative_depth_device_scale,
              "the estimated reverse-Z projection and depth domain are unchanged");
        Check(estimated.estimate_reference_sequence == 3
                  && estimated.shared_depth_policy == backend::DepthPolicy::FIXED_PLANE
                  && estimated.depth.producer_fence == model_fence.Get() && estimated.depth.producer_value == 11,
              "an identity virtual view preserves the matched estimated depth and producer dependency");
      }
      pair.continuous = false;
      Check(!resolve().camera.available, "a broken pair never becomes interpolation eligible by filling depth");
      native::standalone_xefg_frontend.store(previous_frontend);
      native::present_streams.erase(key);
      std::cout << "PASS XeFG native motion keeps the real projection and phase with shared replacement depth\n";
    }
    if (temporal_guides) {
      namespace addon = renodx::addons::dlss5;
      native::temporal_guide_estimation_enabled.store(true);
      addon::temporal_backend::client::Load();
      {
        std::shared_lock lock(addon::temporal_backend::client::modules.mutex);
        Check(addon::temporal_backend::client::modules.current != nullptr, "packaged production estimator module loaded");
      }
      submit();
      auto neutral_motion = gpu.Texture(width, height, DXGI_FORMAT_R16G16_FLOAT);
      auto neutral_depth = gpu.Texture(width, height, DXGI_FORMAT_R32_FLOAT);
      gpu.Write(neutral_motion.Get(), 0); gpu.Write(neutral_depth.Get(), 0);
      gpu.Transition(neutral_motion.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      gpu.Transition(neutral_depth.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      submit();
      const auto output_key = reinterpret_cast<uintptr_t>(&owner);
      const std::array color_buffers{reinterpret_cast<uintptr_t>(color.Get())};
      addon::output_framerate::RegisterPresentOutput(output_key, reinterpret_cast<uintptr_t>(gpu.device.Get()),
          output_key, color_buffers);
      owner.application_output = addon::output_framerate::MatchPresentOutput(output_key, color_buffers[0]);
      Check(owner.application_output && addon::output_framerate::IsCurrentOutput(owner.application_output),
          "fixture uses an actual registered output generation");
      owner.output = owner.application_output;
      native::PresentTarget target;
      target.output_state = NATIVE_INPUT_STATE;
      target.domain = addon::present_restore_scope::Domain::FINAL_PRESENT;
      target.adaptive_output = owner.output;
      target.hdr_mode = 1;
      target.hdr_color_space = reshade::api::color_space::scrgb;
      target.units = {native::codec::Encoding::Linear, true, 80.f, false};
      target.workset_key = reinterpret_cast<const ID3D12Resource*>(&owner);
      native::SnapshotPresentRestoreConfiguration(&target);
      native::FeatureState contract;
      contract.input_width = width; contract.input_height = height;
      contract.has_motion_scale_x = contract.has_motion_scale_y = true;
      contract.motion_scale_x = static_cast<float>(width); contract.motion_scale_y = static_cast<float>(height);
      contract.create_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
      auto transfer = gpu.CreateTextureTransfer(color.Get());
      std::vector<uint16_t> pixels(static_cast<size_t>(width) * height * 4);
      struct Series {
        std::vector<float> base_ms;
        std::vector<float> interior, edge, reveal, stationary;
        std::vector<float> contrast, mean;
        uint32_t motion_reads = 0, depth_reads = 0, delivered = 0;
      };
      const auto run = [&](bool estimate) {
        Series evaluation;
        std::vector<uint8_t> previous;
        uint32_t previous_actor = 0;
        target.guide_mode = (estimate ? native::kPresentGuidesOptional : native::kPresentGuidesNever);
        native::present_guides.store(target.guide_mode);
        if (!estimate) {
          const addon::RuntimeLock lock(native::runtime_mutex);
          native::ResetPresentStreamHistory(&owner);
          owner.temporal.reset();
        }
        for (uint32_t frame = 0; frame < 120; ++frame) {
          const uint32_t actor = width / 5 + (frame * 8) % (width / 3);
          const uint32_t actor_width = width / 7;
          for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
              const bool foreground = x >= actor && x < actor + actor_width && y > height / 5 && y < height * 4 / 5;
              const float pattern = ((x / 6 + y / 6) & 1u) != 0 ? 0.18f : 0.45f;
              const float textile = foreground ? static_cast<float>(((x - actor) / 3 + y / 5) & 1u) * .17f : 0.f;
              const auto offset = (static_cast<size_t>(y) * width + x) * 4;
              pixels[offset] = DirectX::PackedVector::XMConvertFloatToHalf(foreground ? .62f + textile : pattern);
              pixels[offset + 1] = DirectX::PackedVector::XMConvertFloatToHalf(foreground ? .12f + textile : pattern * .8f);
              pixels[offset + 2] = DirectX::PackedVector::XMConvertFloatToHalf(foreground ? .06f + textile : pattern * .6f);
              pixels[offset + 3] = DirectX::PackedVector::XMConvertFloatToHalf(1.f);
            }
          }
          gpu.Transition(color.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_DEST);
          gpu.UploadTexture(color.Get(), transfer, reinterpret_cast<const uint8_t*>(pixels.data()),
              pixels.size() * sizeof(uint16_t), uint64_t(width) * 8);
          gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
          submit();
          {
            const addon::ngx_serial::PresentTurn turn;
            Check(turn.owns(), "estimated NR owns the actual NGX turn");
            const addon::RuntimeLock lock(native::runtime_mutex);
            Check(native::EnsurePresentRing(gpu.device.Get()), "actual estimator NR recording ring");
            owner.application_sequence = frame + 1;
            owner.application_time_ns = native::SteadyNowNs();
            target.base_frame = {.kind = addon::internal::present_frame_policy::SourceKind::APPLICATION,
                .source = owner.application_output.swapchain, .generation = (estimate ? 1u : 2u),
                .sequence = frame + 1, .output_epoch = owner.application_output.generation};
            auto& parameters = native::FillPresentBlock(&owner, color.Get(), neutral_motion.Get(), neutral_depth.Get(),
                contract, width, height, 1.f, frame == 0 ? 1 : 0, true);
            auto& ring = native::present_ring;
            auto* slot = &ring.slots[(ring.submitted + 1) % native::kPresentRing];
            wait_present_fence(ring.fence, slot->value);
            const auto calls_before = native_runtime_evaluations.size();
            const auto started = std::chrono::steady_clock::now();
            evaluation.delivered += native::SubmitPresentGroup(gpu.queue.Get(), nullptr, slot, owner,
                parameters, nullptr, target, true, {});
            wait_present_fence(ring.fence, ring.submitted);
            if (frame >= 48) {
              evaluation.base_ms.push_back(std::chrono::duration<float, std::milli>(
                  std::chrono::steady_clock::now() - started).count());
            }
            if (native_runtime_evaluations.size() > calls_before) {
              const auto& read = native_runtime_evaluations.back();
              Check(NVSDK_NGX_SUCCEED(native_runtime_evaluation_results.back()), "real NR Evaluate succeeded");
              if (slot->temporal_output.motion_ready) {
                Check(estimate && read.motion == slot->temporal_output.motion,
                    "real NR first read uses this source's AMD motion resource");
                ++evaluation.motion_reads;
              }
              if (slot->temporal_output.depth_ready) {
                Check(estimate && read.depth == slot->temporal_output.depth,
                    "real NR first read uses this source's learned temporal depth");
                ++evaluation.depth_reads;
              }
            }
          }
          if (frame >= 48) {
            gpu.Transition(color.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
            gpu.RecordTextureReadback(color.Get(), transfer);
            gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
            submit();
            auto current = gpu.ReadTexture(transfer);
            const auto luma = [width](const auto& bytes, uint32_t x, uint32_t y) {
              std::array<uint16_t, 4> pixel{};
              std::memcpy(pixel.data(), bytes.data() + (static_cast<size_t>(y) * width + x) * 8, sizeof(pixel));
              using DirectX::PackedVector::XMConvertHalfToFloat;
              return .2126f * XMConvertHalfToFloat(pixel[0]) + .7152f * XMConvertHalfToFloat(pixel[1])
                  + .0722f * XMConvertHalfToFloat(pixel[2]);
            };
            if (!previous.empty() && actor == previous_actor + 8) {
              for (uint32_t y = height / 4; y < height * 3 / 4; y += 11) {
                for (uint32_t x = actor + 9; x < actor + actor_width - 9; x += 7) {
                  evaluation.interior.push_back(std::abs(luma(current, x, y) - luma(previous, x - 8, y)));
                }
                for (uint32_t dx = 0; dx < 5; ++dx) {
                  const auto x = actor + actor_width - 3 + dx;
                  evaluation.edge.push_back(std::abs(luma(current, x, y) - luma(previous, x - 8, y)));
                }
                // Immediately exposed background is compared with the same
                // stationary checker color class, safely away from the actor.
                for (uint32_t dx = 1; dx < 6; ++dx) {
                  const auto x = actor - dx;
                  const auto equal_pattern = 24 + (x % 12);
                  evaluation.reveal.push_back(std::abs(luma(current, x, y) - luma(current, equal_pattern, y)));
                }
                evaluation.stationary.push_back(std::abs(luma(current, 28, y) - luma(previous, 28, y)));
                evaluation.contrast.push_back(std::abs(luma(current, 27, y) - luma(current, 33, y)));
                evaluation.mean.push_back(.5f * (luma(current, 27, y) + luma(current, 33, y)));
              }
            }
            previous = std::move(current);
            previous_actor = actor;
          }
          Sleep(16);
        }
        return evaluation;
      };
      auto estimated = run(true);
      auto neutral = run(false);
      native::present_guides.store(native::kPresentGuidesOptional);
      const auto average = [](const std::vector<float>& values) {
        return values.empty() ? 0.f : std::accumulate(values.begin(), values.end(), 0.f) / values.size();
      };
      const auto compare = [&](const char* domain, std::vector<float>& reference, std::vector<float>& guides) {
        std::ranges::sort(reference);
        std::ranges::sort(guides);
        const auto percentile = [](const auto& values, double percent) {
          return values.empty() ? 0.f : values[static_cast<size_t>((values.size() - 1) * percent)];
        };
        std::cout << "NR_QUALITY domain=" << domain << " samples=" << reference.size()
                  << " neutral=" << average(reference) << " estimated=" << average(guides)
                  << " neutral_p50=" << percentile(reference, 0.50) << " estimated_p50=" << percentile(guides, 0.50)
                  << " neutral_p95=" << percentile(reference, 0.95) << " estimated_p95=" << percentile(guides, 0.95) << '\n';
      };
      compare("interior_motion_residual", neutral.interior, estimated.interior);
      compare("moving_edge_residual", neutral.edge, estimated.edge);
      compare("newly_visible_detail_deviation", neutral.reveal, estimated.reveal);
      compare("stationary_residual", neutral.stationary, estimated.stationary);
      compare("stationary_contrast", neutral.contrast, estimated.contrast);
      compare("stationary_luminance", neutral.mean, estimated.mean);
      compare("ordered_base_submit_through_GPU_done_ms", neutral.base_ms, estimated.base_ms);
      const uint32_t motion_reads = estimated.motion_reads, depth_reads = estimated.depth_reads, delivered = estimated.delivered;
      std::cout << "TEMPORAL_NR_COUNTS motion=" << motion_reads << " depth=" << depth_reads << " delivered=" << delivered << '\n';
      Check(motion_reads > 0 && depth_reads > 0 && delivered > 0,
          "actual NR Runtime consumed AMD motion and learned depth and delivered color");
      std::cout << "TEMPORAL_NR_NATIVE sources=120 amd_motion_reads=" << motion_reads
                << " learned_depth_reads=" << depth_reads << " delivered=" << delivered << '\n';
      if (info != nullptr) {
        for (UINT64 index = 0; index < info->GetNumStoredMessagesAllowedByRetrievalFilter(); ++index) {
          SIZE_T bytes = 0; info->GetMessage(index, nullptr, &bytes);
          std::vector<uint8_t> data(bytes);
          auto* message = reinterpret_cast<D3D12_MESSAGE*>(data.data());
          Check(SUCCEEDED(info->GetMessage(index, message, &bytes)), "read native NR GPU diagnostic");
          if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
            std::cerr << message->pDescription << '\n';
            throw std::runtime_error("native estimator NR GPU debug error");
          }
        }
      }
      Check(native::ReleasePresentPath(), "estimated NR resources retire after real GPU completion");
      std::cout << "PASS production AMD plus learned depth consumed by actual NR; quality/window/FG not inferred\n";
      return 0;
    }
    renodx::addons::dlss5::bridge::OwnedParameters fg_parameters;
    fg_parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, color.Get());
    fg_parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
    fg_parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
    const auto* fg_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF018});
    native::RegisterCreatedFeatureLocked(fg_handle, NVSDK_NGX_Feature_FrameGeneration, &fg_parameters);
    if (!native_ngx) {
      // Exercise the real output-owner registration rather than seeding its resident set.
      auto* original = native::RunNativePreFg(gpu.list.Get(), &fg_parameters, fg_handle);
      if (original != nullptr) {
        native::RestoreNativePreFg(gpu.list.Get(), &fg_parameters, original, true, fg_handle);
      }
    }
    submit();

    std::array<ComPtr<ID3D12Resource>, 4> guides;
    for (size_t i = 0; i < guides.size(); ++i) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const uint32_t guide_width = native_ngx ? width : (i < 2 ? 4u : 8u);
      const uint32_t guide_height = native_ngx ? height : (i < 2 ? 4u : 8u);
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = guide_width, .Height = guide_height, .DepthOrArraySize = 1, .MipLevels = 1,
          .Format = (i % 2 == 0 ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R32_FLOAT), .SampleDesc = {1, 0}};
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&guides[i]))), "Present models guide texture");
      gpu.Write(guides[i].Get(), 0);
      gpu.Transition(guides[i].Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    }
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
    if (native_ngx && bridge_original_warm) {
      for (auto& guide : guides) {
        gpu.Transition(guide.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      }
      submit();
      adapter::modules[0].complete = true;
      adapter::modules[0].real[0] = reinterpret_cast<void*>(&FakeInit);
      adapter::modules[0].real[3] = reinterpret_cast<void*>(&FakeResource);
      adapter::modules[0].real[4] = reinterpret_cast<void*>(&FakeConstants);
      adapter::modules[0].real[5] = reinterpret_cast<void*>(&FakeId);
      adapter::modules[0].real[6] = reinterpret_cast<void*>(+[](void*, uint32_t) -> int32_t { return 0; });
      adapter::modules[0].real[8] = reinterpret_cast<void*>(+[](void*) -> int32_t { return 0; });
      adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
      adapter::proxies[0].real[1] = reinterpret_cast<void*>(&FakePresent1);
      xefg::Configure(&native::fg_service::Service, &native::fg_service::PrepareCapture,
                      &native::fg_service::Retire, &native::fg_service::Requested,
                      false, true, &native::fg_service::PrepareRuntime);
      native::stack_passes.store(2);
      bridge_xefg_warm_cases::Run(gpu, guides[3].Get(), guides[2].Get(), submit, wait_present_fence, bridge_fg_first);
      return 0;
    }
#endif
    const bool saved_control_mask_enabled = native::control_mask_enabled.exchange(true);
    const uint32_t saved_control_mask_mode = native::control_mask_mode.exchange(native::kControlMaskDepthFar);
    const bool saved_control_mask_motion = native::control_mask_motion_enabled.exchange(true);
    const std::string saved_control_mask_runtime_version = native::direct_runtime_requirements.file_version;
    if (!native_ngx) {
      native::direct_runtime_requirements.file_version = "310.9.16.0";
    } else {
      Check(native::direct_runtime_requirements.file_version == "310.9.16.0"
                && renodx::addons::dlss5::nr_model::SupportsControlMask(
                    native::direct_runtime_requirements.file_version),
            "real FG Runtime exposes ControlMask-capable Feature 18 version");
    }
    fg_parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, guides[2].Get());
    fg_parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, guides[3].Get());
    struct ConsumedMask {
      const NVSDK_NGX_Handle* model = nullptr;
      ID3D12Resource* depth = nullptr;
      ID3D12Resource* motion = nullptr;
      ID3D12Resource* mask = nullptr;
    };
    std::array<ConsumedMask, 2> consumed_masks{};
    uint32_t consumed_mask_count = 0;
    ID3D12Resource* original_with_mask = nullptr;
    for (uint32_t attempt = 0;
         attempt < native::kContractDebounceFrames + 2 && original_with_mask == nullptr; ++attempt) {
      consumed_masks = {};
      consumed_mask_count = 0;
      native_runtime_evaluations.clear();
      native_runtime_evaluation_results.clear();
      const auto calls_before = model_calls;
      if (!native_ngx) {
        model_parameter_observer = [&](const NVSDK_NGX_Handle* model, const NVSDK_NGX_Parameter* block) {
          if (consumed_mask_count >= consumed_masks.size()) return;
          consumed_masks[consumed_mask_count++] = {
              .model = model,
              .depth = native::GetD3D12Resource(block, "DLSSNR.Depth"),
              .motion = native::GetD3D12Resource(block, "DLSSNR.MVec"),
              .mask = native::GetD3D12Resource(block, "DLSSNR.ControlMask")};
        };
      }
      original_with_mask = native::RunNativePreFg(gpu.list.Get(), &fg_parameters, fg_handle);
      if (original_with_mask == nullptr) {
        submit();
        continue;
      }
      Check(original_with_mask == hudless.Get(),
            "native FG returns the original HUDLess input after its two-color evaluation");
      if (native_ngx) {
        Check(native_runtime_evaluations.size() == 2
                  && native_runtime_evaluation_results.size() == native_runtime_evaluations.size()
                  && std::all_of(native_runtime_evaluation_results.begin(), native_runtime_evaluation_results.end(),
                      [](NVSDK_NGX_Result result) { return NVSDK_NGX_SUCCEED(result); }),
              "real NGX Core successfully evaluates both native FG color roles");
      } else {
        Check(model_calls == calls_before + 2 && consumed_mask_count == consumed_masks.size(),
              "mock NGX evaluates both native FG color roles");
      }
      const auto& native_stream = native::fg_service::streams.at(
          {true, reinterpret_cast<uintptr_t>(&owner)});
      if (native_ngx) wait_service_fence(native_stream);
      for (const auto& role : native_stream.roles) {
        const auto model = native::features.at(role.Handle()).slots[0].handle;
        if (native_ngx) {
          const auto observed = std::find_if(native_runtime_evaluations.begin(), native_runtime_evaluations.end(),
              [model](const NativeRuntimeEvaluation& entry) { return entry.model == model; });
          Check(model != nullptr && observed != native_runtime_evaluations.end()
                    && observed->depth == guides[3].Get() && observed->motion == guides[2].Get()
                    && observed->mask != nullptr,
              "real NGX Backbuffer/HUDLess role consumes paired guides and its ControlMask");
        } else {
          const auto observed = std::find_if(consumed_masks.begin(), consumed_masks.end(),
              [model](const ConsumedMask& entry) { return entry.model == model; });
          Check(model != nullptr && observed != consumed_masks.end()
                    && observed->depth == guides[3].Get() && observed->motion == guides[2].Get()
                    && observed->mask != nullptr,
              "mock NGX Backbuffer/HUDLess role consumes paired guides and its ControlMask");
        }
      }
      if (native_ngx) {
        Check(native_runtime_evaluations[0].mask != native_runtime_evaluations[1].mask,
              "native FG real NGX roles receive distinct ControlMask images");
      } else {
        Check(consumed_masks[0].mask != consumed_masks[1].mask,
              "native FG mock NGX roles receive distinct ControlMask images");
      }
    }
    model_parameter_observer = {};
    Check(original_with_mask == hudless.Get(), "native FG depth ControlMask reaches a completed two-color frame");
    native::RestoreNativePreFg(gpu.list.Get(), &fg_parameters, original_with_mask, true, fg_handle);
    submit();

    if (r3_warp) {
      // Exercise the three real recording slots without borrowing a signed
      // runtime or installing a stream in Service's authoritative map.
      namespace service = native::fg_service;
      service::Stream scratch{.device = gpu.device.Get(), .queue = gpu.queue.Get()};
      scratch.device->AddRef();
      scratch.queue->AddRef();
      const auto release = [](service::Stream* stream) { service::Release(stream); };
      const std::unique_ptr<service::Stream, decltype(release)> scratch_owner(&scratch, release);
      const fg::FrameInput input{
          .queue = gpu.queue.Get(), .backbuffer = color.Get(), .hudless = hudless.Get(), .depth = guides[3].Get(), .motion = guides[2].Get(), .backbuffer_state = NATIVE_INPUT_STATE, .hudless_state = NATIVE_INPUT_STATE, .depth_state = NATIVE_INPUT_STATE, .motion_state = NATIVE_INPUT_STATE, .color_width = width, .color_height = height, .guide_width = width, .guide_height = height, .init_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted, .fg_enabled = true};
      native::PresentTarget target;
      native::SnapshotPresentRestoreConfiguration(&target);
      const auto record_slot = [&](service::Slot* slot, bool masked) {
        native::control_mask_enabled.store(masked);
        const renodx::addons::dlss5::ngx_serial::PresentTurn turn;
        Check(turn.owns(), "WARP recording has the NR serial turn");
        const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
        Check(service::BeginServiceRecording(&scratch, slot), "real XeFG recording-slot Begin/Reset on WARP");
        Check(service::PrepareSurfaces(&scratch, slot, input, false, false), "real XeFG color-slot allocation on WARP");
        for (auto* surface : slot->color) {
          const auto desc = surface->GetDesc();
          Check(desc.Width == width && desc.Height == height && desc.Format == color_format,
                "both XeFG recording surfaces retain the actual input size and format");
        }
        std::array<native::NrRecording, 2> role_recordings;
        bool ready = false;
        {
          const renodx::addons::dlss5::EvaluateChainScope chain;
          service::Record(&scratch, slot, slot->list, input, target, &ready, &role_recordings, nullptr, false);
        }
        // Record does not publish either color or confer Service permission.
        const auto status = submission::ObserveRecording(slot->list);
        Check(status != nullptr && SUCCEEDED(slot->list->Close()) && status->commands_closed.load()
                  && !status->closed.load() && !status->submitted.load(),
              "WARP XeFG recording close is not submission and does not end replay eligibility");
        ID3D12CommandList* lists[]{slot->list};
        gpu.queue->ExecuteCommandLists(1, lists);
        Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "WARP recording-slot actual queue Signal");
        wait_present_fence(gpu.fence.Get(), gpu.serial);
        Check(status->submitted.load() && !status->closed.load()
                  && submission::DiscardOwnedRecording(slot->list, submission::RecordingOwner::kXeFg)
                  && status->closed.load() && status->close_reason.load() == submission::CloseReason::kOwnerDiscarded,
              "WARP queue completion and ending owned replay are separate facts");
        native::PruneCompletedSubmissionUses();
        return ready;
      };
      native::control_mask_motion_enabled.store(false);
      for (auto& slot : scratch.slots) {
        bool ready = false;
        for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 8 && !ready; ++attempt) {
          ready = record_slot(&slot, false);
        }
        Check(ready, "each of the three WARP recording slots warms both mask-off models");
      }
      Check(scratch.slots.size() == 3 && scratch.slots[0].list != scratch.slots[1].list
                && scratch.slots[0].list != scratch.slots[2].list
                && scratch.slots[1].list != scratch.slots[2].list,
            "all three slots actually use distinct GPU recording objects");
      auto& reused = scratch.slots.front();
      auto* const previous_list = reused.list;
      for (const bool masked : {true, false}) {
        uint32_t consecutive = 0;
        for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 12 && consecutive < 6; ++attempt) {
          consumed_mask_count = 0;
          model_parameter_observer = [&](const NVSDK_NGX_Handle* model, const NVSDK_NGX_Parameter* block) {
            if (consumed_mask_count >= consumed_masks.size()) return;
            consumed_masks[consumed_mask_count++] = {
                .model = model, .depth = native::GetD3D12Resource(block, "DLSSNR.Depth"), .motion = native::GetD3D12Resource(block, "DLSSNR.MVec"), .mask = native::GetD3D12Resource(block, "DLSSNR.ControlMask")};
          };
          const auto calls = model_calls;
          const bool ready = record_slot(&reused, masked);
          model_parameter_observer = {};
          if (!ready) {
            consecutive = 0;
            continue;
          }
          Check(model_calls == calls + 2 && consumed_mask_count == consumed_masks.size()
                    && consumed_masks[0].model != consumed_masks[1].model
                    && std::ranges::all_of(consumed_masks, [&](const auto& call) {
                         return call.depth == input.depth && call.motion == input.motion
                                && (call.mask != nullptr) == masked;
                       })
                    && (!masked || consumed_masks[0].mask != consumed_masks[1].mask),
                "WARP records the two role models with actual paired guides and distinct enabled masks");
          ++consecutive;
        }
        Check(consecutive == 6 && reused.list == previous_list,
              "mask-on and restored mask-off each record six consecutive frames in the same completed slot");
      }
      std::cout << "PRESENT_GUIDE_WARP_SLOTS slots=3 sizes=exact roles=2 mask_on_off=6,6 recording=owned_submit_close_reuse\n";
    }
    if (r3_warp) {
      // The scratch and mock native-FG recording tests have completed. Keep
      // their unrelated worksets out of the two-owner SDK capacity check.
      {
        const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
        native::RetireAllWorksets();
        native::FlushRetiredResources();
      }
      adapter::modules[0].complete = true;
      adapter::modules[0].real[0] = reinterpret_cast<void*>(&FakeInit);
      adapter::modules[0].real[3] = reinterpret_cast<void*>(&FakeResource);
      adapter::modules[0].real[4] = reinterpret_cast<void*>(&FakeConstants);
      adapter::modules[0].real[5] = reinterpret_cast<void*>(&FakeId);
      adapter::modules[0].real[6] = reinterpret_cast<void*>(+[](void*, uint32_t) -> int32_t { return 0; });
      adapter::modules[0].real[8] = reinterpret_cast<void*>(+[](void*) -> int32_t { return 0; });
      adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
      adapter::proxies[0].real[1] = reinterpret_cast<void*>(&FakePresent1);
      xefg::Configure(&native::fg_service::Service, &native::fg_service::PrepareCapture,
                      &native::fg_service::Retire, &native::fg_service::Requested,
                      false, true, &native::fg_service::PrepareRuntime);
      for (auto* resource : {hudless.Get(), guides[2].Get(), guides[3].Get()}) {
        gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      }
      submit();
      Session session(&gpu);
      session.context->ui_composition = false;
      session.extent_left = session.extent_top = 0;
      session.extent_width = width;
      session.extent_height = height;
      const auto stream_key = std::pair{false, reinterpret_cast<uintptr_t>(session.handle)};
      const auto snapshot_calls = model_calls;
      Check(Hooks::Enable(session.handle, 0) == 0 && !xefg::OwnsStream(),
            "the production Service is reached through the public Off to On transition");
      Check(!native::fg_service::streams.contains(stream_key)
                && Hooks::Enable(session.handle, 1) == 0 && xefg::OwnsStream(),
            "the valid SDK context does not require a separate lifetime owner");
      bool submitted = false;
      for (uint32_t id = 90; id < 90 + native::kContractDebounceFrames + 8 && !submitted; ++id) {
        session.Guides(id, guides[3].Get(), guides[2].Get());
        session.Tag(id, HUDLESS, hudless.Get());
        const auto before = model_calls;
        session.Present(id);
        const auto found = native::fg_service::streams.find(stream_key);
        if (found != native::fg_service::streams.end()) {
          wait_present_fence(found->second.fence, found->second.submitted);
        }
        submitted = xefg::CurrentResult() == fg::Result::SUBMITTED && model_calls > before;
      }
      Check(submitted && model_calls > snapshot_calls && native::fg_service::streams.contains(stream_key)
                && !native::direct_api.private_instance && !native::NgxLoaderView().native_ready,
            "Proxy/Service submits deterministic model work on WARP without adopting a private image");
      {
        ComPtr<ID3D12Resource> backbuffer;
        Check(SUCCEEDED(session.proxy->GetBuffer(session.proxy->GetCurrentBackBufferIndex(),
                                                 IID_PPV_ARGS(&backbuffer))), "same-runtime inline handoff backbuffer");
        xefg_inline_handoff_cases::Run(gpu, session, backbuffer.Get(), guides[3].Get(), guides[2].Get(),
                                       submit, wait_present_fence);
      }
      Check(Hooks::Enable(session.handle, 0) == 0 && !xefg::OwnsStream(),
            "ordinary Present can own delivery again after public XeFG Disable");
      session.CloseSdk();
      for (auto* resource : {hudless.Get(), guides[2].Get(), guides[3].Get()}) {
        gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      }
      submit();
      std::cout << "PRESENT_GUIDE_SERVICE_WARP valid_guides=1 result=SUBMITTED model=MOCK owner_gate=none private_image=0\n";
    } else {
      if (!native_ngx) {
        native::direct_api = {};
        native::direct_api.private_instance = true;
        native::direct_api.module = test_module;
        native::direct_api.init = control_mask_gpu_cases::InitializeRuntime;
        native::direct_api.create = CreateModel;
        native::direct_api.evaluate = EvaluateModel;
        native::direct_api.release = ReleaseModel;
        native::direct_api.shutdown = control_mask_gpu_cases::ShutdownRuntime;
        native::direct_load_state = native::DirectLoadState::Ready;
        if (native::direct_device == nullptr) {
          native::direct_device = gpu.device.Get();
          native::direct_device->AddRef();
        } else {
          Check(native::direct_device == gpu.device.Get(), "XeFG mock runtime retains the test D3D12 device");
        }
        native::direct_device_native = gpu.device.Get();
        native::parameter_runtime_ready = true;
        native::parameter_runtime_via_core = false;
        native::core_allocate_parameters = renodx::addons::dlss5::bridge::AllocateOwnedParameters;
        native::core_destroy_parameters = renodx::addons::dlss5::bridge::DestroyOwnedParameters;
        native::direct_runtime_requirements.file_version = "310.9.16.0";
        native::ngx_loader_staging = {};
        native::ngx_loader_staging.nr_ready = true;
        native::ngx_loader_staging.nr_module = test_module;
        if (handoff_only) {
          // The handoff's warm untagged Present has to inherit a real match
          // to the ordinary provider previously initialized and evaluated.
          native::ngx_loader_staging.original_nr_exports = true;
          native::ngx_loader_staging.nr_image_generation = 1;
        }
        native::ngx_loader_staging.init = native::direct_api.init;
        native::ngx_loader_staging.create = CreateModel;
        native::ngx_loader_staging.evaluate = EvaluateModel;
        native::ngx_loader_staging.release = ReleaseModel;
        native::ngx_loader_staging.shutdown = native::direct_api.shutdown;
        native::ngx_loader_staging.native_ready = true;
        native::ngx_loader_staging.native_api = native::direct_api;
        native::ngx_loader_staging.nr_requirements = native::direct_runtime_requirements;
        native::PublishNgxLoaderSymbols();
      } else {
        native::PrimeNgxLoaderSymbols(gpu.device.Get(), true);
        const auto& symbols = native::NgxLoaderView();
        Check(symbols.native_ready && symbols.native_api.private_instance
                  && symbols.native_api.module != symbols.nr_module && symbols.native_api.evaluate != nullptr,
            "real XeFG service requires the actual isolated runtime image, without a model substitute");
        native_runtime_private_evaluate = symbols.native_api.evaluate;
        // Observe the real private call separately from the earlier Core calls.
        native::ngx_loader_staging.native_api.evaluate = ObserveNativeRuntimeEvaluation;
        native::PublishNgxLoaderSymbols();
      }

      adapter::modules[0].complete = true;
      adapter::modules[0].real[0] = reinterpret_cast<void*>(&FakeInit);
      adapter::modules[0].real[3] = reinterpret_cast<void*>(&FakeResource);
      adapter::modules[0].real[4] = reinterpret_cast<void*>(&FakeConstants);
      adapter::modules[0].real[5] = reinterpret_cast<void*>(&FakeId);
      adapter::modules[0].real[6] = reinterpret_cast<void*>(+[](void*, uint32_t) -> int32_t { return 0; });
      funnel_accounting_tests::Restore sdk_destroy_restore;
      sdk_destroy_restore.Value(&adapter::modules[0].real[8]);
      adapter::modules[0].real[8] = reinterpret_cast<void*>(+[](void*) -> int32_t { return 0; });
      adapter::proxies[0].real[0] = reinterpret_cast<void*>(&FakePresent);
      adapter::proxies[0].real[1] = reinterpret_cast<void*>(&FakePresent1);
      xefg::Configure(&native::fg_service::Service, &Prepare, nullptr, &Requested);
      if (handoff_only) {
        native::RetirePresentStream(nullptr);
        native::ForgetSourceHandleLocked(fg_handle);
        native::DrainRetiredResources(true);
        native::nr_adaptive_enabled = false;
        native::codec_pipeline.incremental_preparation = false;
        native::edit_reuse_enabled = false;
        native::control_mask_enabled = false;
        xefg_present_handoff_cases::Run(gpu, submit, wait_present_fence, ordinary_signal_loss_only);
        return 0;
      }
      // Session::Tag declares COMMON. Finish these transitions before its
      // private queue consumes the same guide and HUDless resources.
      for (auto* resource : {hudless.Get(), guides[2].Get(), guides[3].Get()}) {
        gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      }
      submit();
      uintptr_t xefg_context = 0;
      fg::Result xefg_result = fg::Result::NOT_SERVED;
      nlohmann::json native_handoff;
      {
        Session xefg_session(&gpu);
        xefg_session.context->ui_composition = false;
        if (native_ngx) {
          xefg_session.extent_left = 0;
          xefg_session.extent_top = 0;
          xefg_session.extent_width = width;
          xefg_session.extent_height = height;
          Check(Hooks::Enable(xefg_session.handle, 1) == 0 && xefg::Enabled(), "native handoff starts with SDK FG enabled");
        }
        xefg_context = reinterpret_cast<uintptr_t>(xefg_session.handle);
        native::control_mask_enabled.store(false);
        native::control_mask_motion_enabled.store(false);
        // Populate every private recording slot without a mask. A fast GPU
        // otherwise keeps selecting slot 0 and misses the off -> on migration.
        uint32_t warm_frame = 0;
        for (uint32_t slot_index = 0; slot_index < 3; ++slot_index) {
          bool warm = false;
          for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 8 && !warm; ++attempt) {
            if (auto stream = native::fg_service::streams.find({false, xefg_context});
                stream != native::fg_service::streams.end()) {
              for (uint32_t skipped = 0; skipped < slot_index; ++skipped) {
                stream->second.slots[skipped].quarantined = true;
              }
            }
            const uint32_t present_id = 90u + warm_frame++;
            xefg_session.Guides(present_id, guides[3].Get(), guides[2].Get());
            xefg_session.Tag(present_id, HUDLESS, hudless.Get());
            xefg_session.Present(present_id);
            warm = xefg::CurrentResult() == fg::Result::SUBMITTED;
            auto& stream = native::fg_service::streams.at({false, xefg_context});
            wait_service_fence(stream);
            for (auto& slot : stream.slots) {
              slot.quarantined = false;
            }
            submit();
          }
          Check(warm, "XeFG mask-off frame populates each private recording slot");
        }
        if (!native_ngx) {
          namespace timers = renodx::addons::dlss5::gpu_timers;
          const bool saved_timing = native::gpu_timers_enabled.load();
          const bool saved_cost = native::cost_meter_enabled.load();
          const auto saved_capture = timers::comparison_settings;
          native::gpu_timers_enabled = false;
          native::cost_meter_enabled = false;
          timers::comparison_settings = native::comparison_ui::CaptureSettings;
          timers::Poll(true, false);
          const auto first_sequence = timers::internal::next_sequence + 1;
          for (uint32_t frame = 0; frame < 2; ++frame) {
            // Deterministically schedule the existing completion-only sampler;
            // the real Service owns recording, submission, Reset and pruning.
            native::stage_cost_sample_due_ns[2] = 0;
            const uint32_t present_id = 10000u + frame;
            xefg_session.Guides(present_id, guides[3].Get(), guides[2].Get());
            xefg_session.Tag(present_id, HUDLESS, hudless.Get());
            xefg_session.Present(present_id);
            Check(xefg::CurrentResult() == fg::Result::SUBMITTED,
                  "completion-only XeFG fixture reaches the actual Service submission");
            wait_service_fence(native::fg_service::streams.at({false, xefg_context}));
            timers::Poll(true, false);
            if (frame == 0) {
              Check(!timers::execution_stats[2].valid || timers::execution_stats[2].sequence < first_sequence,
                    "GPU completion alone cannot publish a still-replayable Service recording");
            }
          }
          const auto& completed = timers::execution_stats[2];
          std::cout << "XEFG_COMPLETION_PROOF timing=off source=Service/reset/prune state="
                    << static_cast<unsigned>(completed.state) << " valid=" << completed.valid
                    << " sequence=" << completed.sequence << " expected_at_least=" << first_sequence
                    << " stage=" << completed.width << 'x' << completed.height
                    << " pass=" << completed.passes[0].width << 'x' << completed.passes[0].height << '\n';
          Check(completed.valid && completed.state == timers::SampleState::VALID
                    && completed.sequence >= first_sequence
                    && completed.width == width && completed.height == height
                    && completed.passes[0].width == width && completed.passes[0].height == height
                    && completed.total_us == 0 && completed.passes[0].total_us == 0
                    && native::CurrentGpuSample(completed, timers::NowNs()),
                "XeFG completed-list recycling preserves actual execution dimensions with both timing options off");
          native::gpu_timers_enabled = saved_timing;
          native::cost_meter_enabled = saved_cost;
          timers::comparison_settings = saved_capture;
        }
        native::control_mask_enabled.store(true);
        for (uint32_t frame = 0; frame < native::kContractDebounceFrames + 3
             && xefg_result != fg::Result::SUBMITTED; ++frame) {
          consumed_masks = {};
          consumed_mask_count = 0;
          native_runtime_evaluations.clear();
          native_runtime_evaluation_results.clear();
          const auto calls_before = model_calls;
          if (!native_ngx) {
            model_parameter_observer = [&](const NVSDK_NGX_Handle* model, const NVSDK_NGX_Parameter* block) {
              if (consumed_mask_count >= consumed_masks.size()) return;
              consumed_masks[consumed_mask_count++] = {
                  .model = model,
                  .depth = native::GetD3D12Resource(block, "DLSSNR.Depth"),
                  .motion = native::GetD3D12Resource(block, "DLSSNR.MVec"),
                  .mask = native::GetD3D12Resource(block, "DLSSNR.ControlMask")};
            };
          }
          const uint32_t present_id = 120u + frame;
          xefg_session.Guides(present_id, guides[3].Get(), guides[2].Get());
          xefg_session.Tag(present_id, HUDLESS, hudless.Get());
          xefg_session.Present(present_id);
          xefg_result = xefg::CurrentResult();
          submit();
          if (xefg_result != fg::Result::SUBMITTED) continue;

          if (native_ngx) {
            Check(native_runtime_evaluations.size() == 2
                      && native_runtime_evaluation_results.size() == native_runtime_evaluations.size()
                      && std::all_of(native_runtime_evaluation_results.begin(), native_runtime_evaluation_results.end(),
                          [](NVSDK_NGX_Result result) { return NVSDK_NGX_SUCCEED(result); }),
                  "real NGX Core successfully evaluates both XeFG color roles");
          } else {
            Check(model_calls == calls_before + 2 && consumed_mask_count == consumed_masks.size(),
                "mock NGX evaluates both XeFG color roles");
          }
          const auto& stream = native::fg_service::streams.at({false, xefg_context});
          if (native_ngx) wait_service_fence(stream);
          for (const auto& role : stream.roles) {
            const auto model = native::features.at(role.Handle()).slots[0].handle;
            if (native_ngx) {
              const auto observed = std::find_if(native_runtime_evaluations.begin(), native_runtime_evaluations.end(),
                  [model](const NativeRuntimeEvaluation& entry) { return entry.model == model; });
              Check(model != nullptr && observed != native_runtime_evaluations.end()
                        && observed->depth == guides[3].Get() && observed->motion == guides[2].Get()
                        && observed->mask != nullptr,
                  "real NGX XeFG Backbuffer/HUDLess role consumes paired guides and its ControlMask");
            } else {
              const auto observed = std::find_if(consumed_masks.begin(), consumed_masks.end(),
                  [model](const ConsumedMask& entry) { return entry.model == model; });
              Check(model != nullptr && observed != consumed_masks.end()
                        && observed->depth == guides[3].Get() && observed->motion == guides[2].Get()
                        && observed->mask != nullptr,
                  "mock NGX XeFG Backbuffer/HUDLess role consumes paired guides and its ControlMask");
            }
          }
          if (native_ngx) {
            Check(native_runtime_evaluations[0].mask != native_runtime_evaluations[1].mask,
                  "XeFG real NGX roles receive distinct ControlMask images");
          } else {
            Check(consumed_masks[0].mask != consumed_masks[1].mask,
                  "XeFG mock NGX roles receive distinct ControlMask images");
          }
        }
        model_parameter_observer = {};
        Check(xefg_result == fg::Result::SUBMITTED,
            "XeFG adapter reaches a submitted ControlMask frame with both colors");
        for (const bool masked : {true, false}) {
          native::control_mask_enabled.store(masked);
          uint32_t consecutive = 0;
          for (uint32_t frame = 0; frame < native::kContractDebounceFrames + 12 && consecutive < 6; ++frame) {
            const uint32_t present_id = (masked ? 180u : 220u) + frame;
            xefg_session.Guides(present_id, guides[3].Get(), guides[2].Get());
            xefg_session.Tag(present_id, HUDLESS, hudless.Get());
            xefg_session.Present(present_id);
            consecutive = (xefg::CurrentResult() == fg::Result::SUBMITTED ? consecutive + 1 : 0);
            wait_service_fence(native::fg_service::streams.at({false, xefg_context}));
            submit();
          }
          Check(consecutive == 6, "XeFG mask-on and restored mask-off each sustain six submitted frames");
        }
        std::cout << "CASE path=XeFG-service hot_toggle=off-on-off private_slots=3 motion=off"
                     " sustained_submissions=6+6 completion=Fence\n";
        if (native_ngx) {
          xefg::Configure(&native::fg_service::Service, &Prepare, &native::fg_service::Retire,
                          &native::fg_service::Requested);
          funnel_accounting_tests::Restore symbol_restore;
          symbol_restore.Value(&native::ngx_loader_staging.core_evaluate);
          symbol_restore.Atomic(&native::ngx_loader_published);
          native::ngx_loader_staging.core_evaluate = ObserveNativeRuntimeEvaluation;
          native::PublishNgxLoaderSymbols();
          Check(native::NgxLoaderView().core_evaluate == ObserveNativeRuntimeEvaluation
                    && native::NgxLoaderView().native_api.evaluate == ObserveNativeRuntimeEvaluation,
                "both published native providers retain their real Evaluate observers across adoption");
          ComPtr<ID3D12Resource> backbuffer;
          Check(SUCCEEDED(xefg_session.proxy->GetBuffer(xefg_session.proxy->GetCurrentBackBufferIndex(),
                                                       IID_PPV_ARGS(&backbuffer))), "native handoff DXGI backbuffer");
          xefg_inline_handoff_cases::Run(gpu, xefg_session, backbuffer.Get(), guides[3].Get(), guides[2].Get(),
                                         submit, wait_present_fence, &native_handoff);
        }
        xefg_session.CloseSdk();
      }
#if defined(NR_NEXUS_TEST_NATIVE_NGX)
      if (native_ngx && bridge_shared_provider) {
        native::stack_passes.store(2);
        bridge_xefg_provider_cases::Run(gpu, guides[3].Get(), guides[2].Get(), submit, wait_present_fence);
        native::stack_passes.store(1);
      }
#else
      (void)bridge_shared_provider;
#endif
      xefg::Configure(&Service, &Prepare, nullptr, &Requested);
      if (auto stream = native::fg_service::streams.find({false, xefg_context});
          stream != native::fg_service::streams.end()) {
        native::fg_service::Release(&stream->second);
        native::fg_service::streams.erase(stream);
      }
      for (auto* resource : {hudless.Get(), guides[2].Get(), guides[3].Get()}) {
        gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      }
      submit();
      std::cout << "CASE path=XeFG-service roles=Backbuffer+HUDLess evidence="
                << (native_ngx ? "NATIVE_GPU+NATIVE_NGX+MOCK_XeFG" : "WARP+MOCK")
                << " mask=bound+distinct" << std::endl;
      if (native_ngx) {
        native::core_evaluate_feature = native_runtime_evaluate;
        native_runtime_evaluations.clear();
        native_runtime_evaluation_results.clear();
        native::RetirePresentStream(nullptr);
        native::DrainRetiredResources(true);
        Check(gpu.fence->GetCompletedValue() >= gpu.serial
                  && SUCCEEDED(gpu.device->GetDeviceRemovedReason()),
              "native FG and XeFG ControlMask submissions complete on the GPU fence");
        {
          std::scoped_lock runtime_lock(native::runtime_mutex);
          native::ReleaseFeatureStates();
          native::RetireAllWorksets();
          native::FlushRetiredResources();
          Check(native::direct_device != nullptr && native::direct_api.shutdown != nullptr,
                "native FG Runtime owns an initialized device and shutdown entry point");
          renodx::addons::dlss5::DirectCallScope direct_call;
          const auto shutdown = native::direct_api.shutdown(native::direct_device);
          Check(NVSDK_NGX_SUCCEED(shutdown), "native FG Runtime shutdown");
          native::direct_device->Release();
          native::direct_device = nullptr;
          native::direct_device_native = nullptr;
          native::direct_api = {};
          native::direct_load_state = native::DirectLoadState::Unknown;
          native::parameter_runtime_ready = false;
          native::parameter_runtime_via_core = false;
          native::core_allocate_parameters = nullptr;
          native::core_destroy_parameters = nullptr;
          native::core_create_feature = nullptr;
          native::core_evaluate_feature = nullptr;
          native::core_release_feature = nullptr;
        }
        native::control_mask_enabled.store(saved_control_mask_enabled);
        native::control_mask_mode.store(saved_control_mask_mode);
        native::control_mask_motion_enabled.store(saved_control_mask_motion);
        native::direct_runtime_requirements.file_version = saved_control_mask_runtime_version;
        ComPtr<IDXGIAdapter3> memory_adapter;
        DXGI_QUERY_VIDEO_MEMORY_INFO local_memory{};
        auto memory_result = gpu.factory->EnumAdapterByLuid(gpu.device->GetAdapterLuid(), IID_PPV_ARGS(&memory_adapter));
        if (SUCCEEDED(memory_result)) {
          memory_result = memory_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local_memory);
        }
        auto& memory_receipt = native_handoff["gpu_memory"];
        memory_receipt["after_shutdown_query_hresult"] = static_cast<uint32_t>(memory_result);
        memory_receipt["after_shutdown_local_bytes"] = nullptr;
        if (SUCCEEDED(memory_result)) {
          memory_receipt["after_shutdown_local_bytes"] = local_memory.CurrentUsage;
        }
        size_t live_features = 0;
        for (const auto& [_, feature] : native::features) {
          live_features += std::ranges::count_if(feature.slots, [](const auto& slot) { return slot.handle != nullptr; });
        }
        memory_receipt["features_after_shutdown"] = {{"created", native::nr_features_created},
            {"released", native::nr_features_released}, {"live", live_features}, {"retired", native::retired_nr_features.size()}};
        uint64_t remaining_workset_bytes = 0;
        for (const auto& [_, workset] : native::worksets) {
          remaining_workset_bytes += workset.allocated_bytes;
        }
        for (const auto& retired : native::retired_final_resources) {
          remaining_workset_bytes += retired.resources.allocated_bytes;
        }
        memory_receipt["worksets_after_shutdown"] = {{"created", native::worksets_created},
            {"released", native::worksets_released}, {"live", native::worksets.size()},
            {"retired", native::retired_final_resources.size()}, {"remaining_allocated_bytes", remaining_workset_bytes}};
        std::ofstream receipt("xefg-inline-handoff-native.json");
        receipt << native_handoff.dump(2) << '\n';
        receipt.close();
        Check(!receipt.fail(), "write the native XeFG inline handoff receipt");
        std::cout << "PASS xefg-held-inline-handoff evidence=NATIVE_GPU+NATIVE_NGX+MOCK_XeFG"
                     " stages=Present,Render,Present,Upscaled,Present\n";
        std::cout << "PASS native FG ControlMask roles=Backbuffer+HUDLess "
                     "evidence=NATIVE_GPU+NATIVE_NGX+MOCK_XeFG runtime=310.9.16.0" << std::endl;
        model_gpu = nullptr;
        return 0;
      }
    }
    native::control_mask_enabled.store(saved_control_mask_enabled);
    native::control_mask_mode.store(saved_control_mask_mode);
    native::control_mask_motion_enabled.store(saved_control_mask_motion);
    native::direct_runtime_requirements.file_version = saved_control_mask_runtime_version;
    Check(native::EnsureDirectRuntime(gpu.list.Get(), nullptr, false),
          "ordinary Present can continue with its admitted runtime");
    // Count only this lifetime: allocators can reuse older model addresses.
    const auto releases_before_final_models = model_released_handles.size();
    std::array<native::FeatureState, 2> contracts;
    for (size_t i = 0; i < contracts.size(); ++i) {
      auto& contract = contracts[i];
      contract.input_width = contract.input_height = (i == 0 ? 4u : 8u);
      contract.create_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
      if (i == 0) {
        contract.create_flags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
      }
      contract.has_motion_scale_x = contract.has_motion_scale_y = true;
      contract.motion_scale_x = contract.motion_scale_y = static_cast<float>(contract.input_width);
    }
    auto target = owner.prefg_target;
    target.workset_key = reinterpret_cast<const ID3D12Resource*>(&owner);
    target.output_state = NATIVE_INPUT_STATE;
    target.domain = renodx::addons::dlss5::present_restore_scope::Domain::FINAL_PRESENT;
    const auto record = [&](bool neutral, int reset, const NVSDK_NGX_Handle* source = nullptr,
                            ID3D12Resource* depth_override = nullptr) {
      const size_t index = (neutral ? 1 : 0);
      if (source != nullptr) {
        native::EvaluationStagePlan(source);
      }
      const auto source_plan_sequence = native::last_source_plan.sequence;
      auto* depth = (depth_override != nullptr ? depth_override : guides[index * 2 + 1].Get());
      native::FillPresentBlock(&owner, color.Get(), guides[index * 2].Get(), depth,
          contracts[index], 8, 8, 1.f, reset, neutral, source);
      target.diagnostic_source_generation = (source != nullptr ? contracts[index].source_generation : 0);
      target.diagnostic_source_feature = (source != nullptr ? contracts[index].source_feature : NVSDK_NGX_Feature_Reserved_Unknown);
      native::NrRecording recording;
      Check(native::ProcessInline(gpu.list.Get(), owner.Handle(neutral), &owner.parameters,
                nullptr, &target, &recording), "Present models actual ProcessInline records");
      Check(native::last_source_plan.sequence == source_plan_sequence,
            "Present synthetic target cannot overwrite the last source plan observation");
      return recording;
    };
    const auto expect_pixels = [&](uint8_t alpha) {
      const auto desc = color->GetDesc();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
      uint64_t bytes = 0;
      gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
      auto readback = gpu.Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
      gpu.Transition(color.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      const D3D12_TEXTURE_COPY_LOCATION from{.pResource = color.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
      const D3D12_TEXTURE_COPY_LOCATION to{.pResource = readback.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint};
      gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
      gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, NATIVE_INPUT_STATE);
      submit();
      uint8_t* mapped = nullptr;
      Check(SUCCEEDED(readback->Map(0, nullptr, reinterpret_cast<void**>(&mapped))), "Present models readback");
      bool matches = true;
      for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 32; ++x) {
          matches &= mapped[footprint.Offset + y * footprint.Footprint.RowPitch + x] == (x % 4 == 3 ? alpha : 0);
        }
      }
      readback->Unmap(0, nullptr);
      Check(matches, "Present models fresh GPU NR RGB and original alpha, without reducing strength");
    };
    for (bool neutral : {false, true}) {
      native::NrRecording recording;
      for (uint32_t attempt = 0; attempt < 4 && !recording.output_ready; ++attempt) {
        recording = record(neutral, 0);
        submit();
      }
      Check(recording.output_ready, "Present models independently warm both contracts");
    }
    const auto creates_after_warmup = next_handle;
    // Run this before identity assertions so the API-compatible single-handle
    // control fails on the observed cold output / model recreation regression.
    auto calls_before = model_calls;
    const auto switched = record(false, 0);
    std::cout << "PRESENT_GUIDE_MODELS first_switch ready=" << switched.output_ready
              << " creates_before=" << creates_after_warmup << " creates_after=" << next_handle
              << " evaluations=" << model_calls - calls_before << '\n';
    Check(switched.output_ready && model_calls == calls_before + 1 && next_handle == creates_after_warmup,
          "Present guide switch must evaluate immediately: unexpected warmup or model rebuild");
    submit();
    const std::array handles{owner.Handle(), owner.Handle(true)};
    const std::array models{native::features.at(handles[0]).slots[0].handle,
                            native::features.at(handles[1]).slots[0].handle};
    Check(handles[0] != handles[1] && models[0] != models[1], "Present models have distinct real feature handles");
    Check(model_create_flags.at(models[0]) == 0xa && model_create_flags.at(models[1]) == 0x8,
          "Present models preserve actual NR create ABI flags for each guide contract");
    for (const auto* handle : handles) {
      Check(native::owner_resident_nr_handles.contains(handle), "real FG owner retains both Final Present models");
    }
    for (const uint64_t source_generation : {101ull, 102ull, 103ull}) {
      contracts[0].source_generation = source_generation;
      const auto* source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF101});
      // A skipped Present may build its block without evaluating the model.
      // Repeating that source must retain the reset until the next model run.
      const auto& observed = native::stage_telemetry[static_cast<size_t>(renodx::addons::dlss5::stage_plan::Stage::PRESENT)];
      const auto actual_before_request = observed.last_evaluate.sequence;
      const auto reset_accepted_before = observed.reset_accepted;
      native::FillPresentBlock(&owner, color.Get(), guides[0].Get(), guides[1].Get(),
          contracts[0], 8, 8, 1.f, 0, false, source);
      const auto request = observed.last_reset_request;
      Check(request.sequence > actual_before_request && request.source_generation == source_generation
                && (request.reasons & native::kResetSourceChange) != 0
                && observed.last_evaluate.sequence == actual_before_request && observed.reset_accepted == reset_accepted_before,
            "Present SourceChange request precedes actual NR observation and acceptance");
      native::FillPresentBlock(&owner, color.Get(), guides[0].Get(), guides[1].Get(),
          contracts[0], 8, 8, 1.f, 0, false, source);
      Check(native::features.at(owner.Handle()).slots[0].pending_reset,
            "skipped Present keeps the new source's reset pending");
      Check(observed.last_reset_request.sequence == request.sequence && observed.last_evaluate.sequence == actual_before_request,
            "repeated skipped source preserves the request and does not invent an actual evaluation");
      const auto switched_source = record(false, 0, source);
      Check(switched_source.output_ready && model_resets.back() == 1,
            "same-size real guide source changes reset the shared Present model History");
      Check(observed.last_evaluate.sequence > request.sequence && observed.last_evaluate.source_generation == source_generation
                && observed.last_evaluate.source_feature == contracts[0].source_feature && observed.last_evaluate.pass == 0
                && observed.last_evaluate.planned == renodx::addons::dlss5::stage_plan::Stage::PRESENT
                && observed.last_evaluate.reset_sent && (observed.last_evaluate.reset_reasons & native::kResetSourceChange) != 0
                && NVSDK_NGX_SUCCEED(observed.last_evaluate.result) && observed.reset_accepted == reset_accepted_before + 1,
            "accepted Present Reset carries the captured source and SourceChange reason");
      submit();
      Check(record(false, 0, source).output_ready && model_resets.back() == 0,
            "unchanged real guide source keeps continuous Present History");
      Check(!observed.last_evaluate.reset_sent && observed.last_evaluate.reset_reasons == 0
                && observed.reset_accepted == reset_accepted_before + 1, "steady Present evaluation does not accept another Reset");
      submit();
    }
    const auto* other_source = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF102});
    contracts[0].source_generation = 0;
    Check(record(false, 0, other_source).output_ready && model_resets.back() == 1,
          "different real handles reset shared Present History even without a create generation");
    submit();

    // Fill the same SDK view first with native D, then with the plane, and
    // restore native D. The source bits move while M and the read layout stay.
    auto plane = gpu.Texture(4, 4, DXGI_FORMAT_R32_FLOAT);
    auto plane_upload = gpu.CreateTextureTransfer(plane.Get());
    std::array<float, 4 * 4> plane_values;
    plane_values.fill(0.5f);
    gpu.Transition(plane.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.UploadTexture(plane.Get(), plane_upload, reinterpret_cast<const uint8_t*>(plane_values.data()),
                      sizeof(plane_values), 4 * sizeof(float));
    gpu.Transition(plane.Get(), D3D12_RESOURCE_STATE_COPY_DEST, NATIVE_INPUT_STATE);
    submit();
    uint8_t temporal_sources = 1u | 2u;
    native::ObserveTemporalGuideSources(handles, &temporal_sources, 1u | 8u);
    target.synthetic_depth_inverted = true;
    target.temporal_depth_bound = true;
    Check(record(false, 0, other_source, plane.Get()).output_ready && model_resets.back() == 0,
          "equivalent depth-only plane substitution keeps actual Present NR History");
    submit();
    native::ObserveTemporalGuideSources(handles, &temporal_sources, 1u | 2u);
    target.synthetic_depth_inverted.reset();
    target.temporal_depth_bound = false;
    Check(record(false, 0, other_source).output_ready && model_resets.back() == 0,
          "native depth recovery keeps actual Present NR History");
    submit();
    target.synthetic_depth_inverted = false;
    Check(record(false, 0, other_source).output_ready && model_resets.back() == 1,
          "changing the bound SDK depth convention resets actual Present NR History");
    submit();
    target.synthetic_depth_inverted.reset();
    Check(record(false, 0, other_source).output_ready && model_resets.back() == 1,
          "restoring the bound SDK depth convention resets actual Present NR History");
    submit();
    native::ObserveTemporalGuideSources(handles, &temporal_sources, 4u | 2u);
    Check(record(false, 0, other_source).output_ready && model_resets.back() == 1,
          "changing the motion producer still resets actual Present NR History");
    submit();
    std::cout << "PASS equivalent depth-only transitions preserve Present NR History\n";

    for (uint32_t round = 0; round < 6; ++round) {
      native::ResetPresentStreamHistory(&owner);
      for (bool neutral : {true, false}) {
        const auto index = (neutral ? 1u : 0u);
        for (int repeat = 0; repeat < 2; ++repeat) {
          const auto value = static_cast<uint8_t>(112 + round * 8 + index * 2 + repeat);
          gpu.Transition(color.Get(), NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
          gpu.Write(color.Get(), value);
          gpu.Transition(color.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
          calls_before = model_calls;
          const auto recording = record(neutral, 0);
          Check(recording.output_ready && recording.model_recorded && model_calls == calls_before + 1
                    && next_handle == creates_after_warmup, "Present repeated switching has no cold frames or new creates");
          Check(model_evaluated_handles.back() == models[index] && model_resets.back() == (repeat == 0 ? 1 : 0),
                "Present history reset reaches each actual model once without consuming the other's reset");
          Check(native::transfer_strength.load() == 1.f && native::color_strength.load() == 1.f
                    && target.pass_transfer_strength[0] == 1.f && target.pass_color_strength[0] == 1.f,
                "Present switching preserves requested input strengths");
          expect_pixels(value);
        }
      }
    }
    if (r3_warp) {
      Check(native::EnsurePresentRing(gpu.device.Get()), "estimation master uses the actual Present ring");
      auto ordinary = target;
      ordinary.guide_mode = native::kPresentGuidesOptional;
      owner.application_sequence = 1;
      auto& ring = native::present_ring;
      auto native_motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT);
      auto native_depth = gpu.Texture(8, 8, DXGI_FORMAT_R32_FLOAT);
      for (const auto& guide : {native_motion, native_depth}) {
        gpu.Write(guide.Get(), 0);
        gpu.Transition(guide.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      }
      submit();
      const auto evaluate = [&](bool estimation_enabled, native::PresentGuideSet* capture) {
        native::temporal_guide_estimation_enabled.store(estimation_enabled);
        ++owner.application_sequence;
        auto* slot = &ring.slots[(ring.submitted + 1) % native::kPresentRing];
        wait_present_fence(ring.fence, slot->value);
        auto* motion = capture != nullptr && capture->motion != nullptr ? capture->motion : guides[2].Get();
        auto* depth = capture != nullptr && capture->depth != nullptr ? capture->depth : guides[3].Get();
        auto& block = native::FillPresentBlock(&owner, color.Get(), motion, depth, contracts[1], 8, 8, 1.f, 0, true);
        const auto calls = model_calls;
        {
          const renodx::addons::dlss5::ngx_serial::PresentTurn turn;
          Check(turn.owns(), "estimation master fixture owns the NGX turn");
          const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
          Check(native::SubmitPresentGroup(gpu.queue.Get(), nullptr, slot, owner, block, capture, ordinary, true, {}),
                "Optional NR continues through ordinary Present");
        }
        wait_present_fence(ring.fence, slot->value);
        Check(model_calls > calls, "NR records a model evaluation with the selected inputs");
        Check((slot->temporal != nullptr) == estimation_enabled, "only master On admits this source to the estimator");
        if (!estimation_enabled) {
          Check(slot->temporal_output.source_sequence == 0
                    && native::GetD3D12Resource(&block, NVSDK_NGX_Parameter_MotionVectors) == motion
                    && native::GetD3D12Resource(&block, NVSDK_NGX_Parameter_Depth) == depth,
                "master Off preserves individual native and neutral guide bindings without a synthetic delivery");
        }
      };
      native::PresentGuideSet capture;
      capture.motion = native_motion.Get();
      evaluate(false, &capture);
      capture.motion = nullptr;
      capture.depth = native_depth.Get();
      evaluate(false, &capture);
      capture.motion = native_motion.Get();
      evaluate(false, &capture);
      evaluate(false, nullptr);
      evaluate(true, nullptr);
      native::temporal_guide_estimation_enabled.store(false);
      // The capture's resource pointers above borrow the fixture's textures.
      capture.motion = nullptr;
      capture.depth = nullptr;
      std::cout << "PASS ordinary Present master Off retains native and neutral bindings and records NR; On admits estimation\n";
    }
    // Leave both models referenced by a real, unsubmitted list at retirement.
    record(false, 0);
    record(true, 0);
    for (size_t i = 0; i < handles.size(); ++i) {
      Check(native::worksets.contains({handles[i], target.workset_key}) && !submission::ResourceReleasable(models[i]),
            "both Final Present worksets and recorded model uses exist before retirement");
    }
    const auto owner_context = reinterpret_cast<uintptr_t>(&owner);
    native::RetirePresentStream(nullptr);
    Check(!native::present_streams.contains(nullptr) && !native::fg_service::streams.contains({true, owner_context}),
          "actual PresentStream retirement removes its output owner and native pool");
    native::DrainRetiredResources(true);
    for (size_t i = 0; i < handles.size(); ++i) {
      Check(!native::features.contains(handles[i]) && !native::worksets.contains({handles[i], target.workset_key})
                && !native::owner_resident_nr_handles.contains(handles[i]), "retirement removes both features, worksets and residency");
      Check(std::find(model_released_handles.begin() + releases_before_final_models,
                model_released_handles.end(), models[i]) == model_released_handles.end(),
            "retirement cannot release an NR model still referenced by the unsubmitted GPU list");
      Check(std::any_of(native::retired_nr_features.begin(), native::retired_nr_features.end(), [&](const auto& entry) {
        return entry.handle == models[i] && entry.tracker_proof;
      }), "both models await exact tracker retirement");
    }
    Check(std::count_if(native::retired_final_resources.begin(), native::retired_final_resources.end(), [&](const auto& entry) {
      return entry.tracker_proof && !native::WorksetRecordingsComplete(entry.resources);
    }) >= 2, "both retired worksets retain their pending GPU recordings");
    submit();
    native::DrainRetiredResources(true);
    for (const auto* model : models) {
      Check(std::count(model_released_handles.begin() + releases_before_final_models,
                model_released_handles.end(), model) == 1,
            "exact GPU completion releases each retired model once");
    }
    Check(native::retired_nr_features.empty() && native::retired_final_resources.empty(),
          "exact GPU completion drains retired model and workset resources");
    native::ForgetSourceHandleLocked(fg_handle);
    std::cout << "PASS Present guide models: warm real/neutral contracts, 24 fresh GPU outputs, stable creates, "
                 "independent Reset and exact tracker retirement\n";
    const auto check_d3d_errors = [&] {
      if (info == nullptr) return;
      for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
        SIZE_T bytes = 0;
        info->GetMessage(i, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "Present models debug message");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                  && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
      }
    };
    if (r3_warp) {
      check_d3d_errors();
      std::cout << "PASS present-guide-models evidence=WARP+MOCK real_neutral=warm slots=3 model_recording=actual_warp"
                   " real_Service_submission=actual_warp original_provider=mock\n";
      return 0;
    }
    for (const bool via_core : {false, true}) {
      namespace addon = renodx::addons::dlss5;
      namespace providers = control_mask_gpu_cases;
      const char* provider = (via_core ? "Core" : "ordinary-image");
      native::nr_adaptive_enabled = false;
      native::codec_pipeline.incremental_preparation = false;
      native::edit_reuse_enabled = false;
      native::control_mask_enabled = false;
      native::stack_passes = 1;
      if (via_core) {
        auto& symbols = native::ngx_loader_staging;
        symbols.core_ready = true;
        symbols.core = test_module;
        symbols.core_allocate = providers::ProviderCoreAllocate;
        symbols.core_destroy = providers::ProviderCoreDestroy;
        symbols.core_create = providers::ProviderCoreCreate;
        symbols.core_evaluate = +[](ID3D12GraphicsCommandList* list, const NVSDK_NGX_Handle* model,
            const NVSDK_NGX_Parameter* block, PFN_NVSDK_NGX_ProgressCallback progress) -> NVSDK_NGX_Result {
          const auto result = providers::ProviderCoreEvaluate(list, model, block, progress);
          if (NVSDK_NGX_FAILED(result)) return result;
          return EvaluateModel(list, model, block, progress);
        };
        symbols.core_release = providers::ProviderCoreRelease;
        native::PublishNgxLoaderSymbols();
        const addon::ngx_serial::PresentTurn turn;
        Check(turn.owns(), "ordinary provider selection owns NGX turn");
        const addon::RuntimeLock lock(native::runtime_mutex);
        Check(native::TeardownProof() == submission::RecordedWork::kComplete,
              "Core fixture changes its allocator only after the preceding provider's work retires");
        native::parameter_runtime_ready = false;
        Check(native::EnsureDirectRuntime(gpu.list.Get(), nullptr, false), "ordinary provider selects the Core exports");
      }
      Check(native::direct_device == gpu.device.Get() && !native::direct_api.private_instance
                && native::parameter_runtime_via_core == via_core,
            "handoff starts with the selected ordinary provider initialized on the same WARP device");

      xefg::Configure(&native::fg_service::Service, &Prepare, &native::fg_service::Retire,
                      &native::fg_service::Requested);
      Session session(&gpu);
      Check(Hooks::Enable(session.handle, 0) == 0 && !xefg::OwnsStream(), "ordinary Present starts with XeFG off");
      session.context->ui_composition = false;
      session.extent_left = session.extent_top = 0;
      session.extent_width = width;
      session.extent_height = height;
      ComPtr<ID3D12Resource> back;
      Check(SUCCEEDED(session.proxy->GetBuffer(session.proxy->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&back))),
            "handoff actual DXGI backbuffer");
      gpu.Write(back.Get(), 64);
      submit();

      auto& ordinary = native::present_streams[session.proxy.Get()];
      native::PresentTarget ordinary_target;
      ordinary_target.output_state = D3D12_RESOURCE_STATE_COMMON;
      ordinary_target.workset_key = reinterpret_cast<const ID3D12Resource*>(&ordinary);
      ordinary_target.domain = addon::present_restore_scope::Domain::FINAL_PRESENT;
      native::SnapshotPresentRestoreConfiguration(&ordinary_target);
      const auto named_terminals = [] {
        auto count = native::SourceSuccessfulEvaluations();
        for (const auto& decline : addon::nr_decline_counts) count += decline.load();
        return count;
      };
      const auto run_ordinary = [&](bool complete = true) {
        const auto calls_before = model_calls;
        const auto presents_before = ordinary.nr_presents;
        for (uint32_t attempt = 0; attempt < native::kContractDebounceFrames + 4 && model_calls == calls_before; ++attempt) {
          {
            const addon::ngx_serial::PresentTurn turn;
            Check(turn.owns(), "ordinary Present owns NGX turn");
            const addon::RuntimeLock lock(native::runtime_mutex);
            Check(native::EnsurePresentRing(gpu.device.Get()), "handoff ordinary Present ring");
            ++native::present_generation;
            auto& block = native::FillPresentBlock(&ordinary, back.Get(), guides[2].Get(), guides[3].Get(),
                contracts[1], width, height, 1.f, 0, false);
            auto& ring = native::present_ring;
            auto* slot = &ring.slots[(ring.submitted + 1) % native::kPresentRing];
            const auto named_before = named_terminals();
            native::SubmitPresentGroup(gpu.queue.Get(), nullptr, slot, ordinary, block,
                nullptr, ordinary_target, false, {});
            Check(named_terminals() == named_before + 1,
                "ordinary preparation, pending work and color execution each name exactly one terminal");
          }
          if (complete) {
            wait_present_fence(native::present_ring.fence, native::present_ring.submitted);
            gpu.uploads.clear();
          }
        }
        return model_calls > calls_before && ordinary.nr_presents > presents_before;
      };
      Check(run_ordinary() && native::present_ring.submitted != 0 && native::PresentRingComplete()
                && native::TeardownProof() == submission::RecordedWork::kComplete,
            "ordinary Present completes its real GPU work and closes its private generation at submission");

      // The shared safety suite tests Ensure directly. These two cases must
      // also retain the provider when the actual Proxy/Service requests it.
      ComPtr<ID3D12Fence> queue_gate;
      const auto release_gate = [](ID3D12Fence* fence) noexcept { fence->Signal(1); };
      std::unique_ptr<ID3D12Fence, decltype(release_gate)> gate_release(nullptr, release_gate);
      if (via_core) {
        ++native::present_generation;
        bool touched = false;
        const addon::EvaluateChainScope chain;
        Check(native::ProcessInline(gpu.list.Get(), ordinary.Handle(), &ordinary.parameters,
                  &touched, &ordinary_target) && touched,
              "external game list records actual ordinary Core NR work");
        Check(SUCCEEDED(gpu.list->Close()), "external provider recording Close");
        ID3D12CommandList* lists[]{gpu.list.Get()};
        gpu.queue->ExecuteCommandLists(1, lists);
        gpu.submission_pending = true;
        Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "external provider completion signal");
        wait_present_fence(gpu.fence.Get(), gpu.serial);
        gpu.submission_pending = false;
      } else {
        Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&queue_gate))),
              "owned Present queue gate");
        gate_release.reset(queue_gate.Get());
        Check(SUCCEEDED(gpu.queue->Wait(queue_gate.Get(), 1)) && run_ordinary(false),
              "owned ordinary Present submits actual WARP work behind the queue gate");
        gpu.submission_pending = true;
        Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "pending Present fixture completion signal");
        Check(!native::PresentRingComplete(), "old owned Present really remains incomplete on WARP");
      }
      const auto old_destroy = native::core_destroy_parameters;
      const auto old_model = native::features.at(ordinary.Handle()).slots[0].handle;
      const auto old_parameters = native::features.at(ordinary.Handle()).slots[0].parameters;
      if (!via_core) {
        const auto& ring = native::present_ring;
        const auto& slot = ring.slots[ring.submitted % native::kPresentRing];
        const auto recording = submission::ObserveRecording(slot.list);
        Check(recording != nullptr && recording->submitted.load() && recording->closed.load()
                  && recording->close_reason.load() == submission::CloseReason::kOwnerDiscarded
                  && !submission::ResourceReleasable(old_model),
              "ordinary private replay ends at Execute while its actual model remains in flight");
      }
      const auto release_count = model_released_handles.size();
      const auto destroyed = providers::provider_core.destroys;
      const auto blocked_calls = model_calls;
      const auto handoff_waits = [] {
        return std::ranges::count_if(captured_logs, [](const auto& entry) {
          return entry.second.find("ordinary Present handoff wait: ") != std::string::npos;
        });
      };
      const auto waits_before = handoff_waits();
      auto* const outgoing_fence = native::present_ring.fence;
      const auto outgoing_value = native::present_ring.submitted;
      Check(Hooks::Enable(session.handle, 1) == 0 && xefg::OwnsStream(), "public XeFG Enable takes Present ownership");
      Check(SUCCEEDED(adapter::ProxyHooks<0>::Present(session.proxy.Get(), 0, 0)), "blocked XeFG proxy Present");
      Check(xefg::CurrentResult() == fg::Result::NOT_SERVED && model_calls == blocked_calls
                && !native::direct_api.private_instance && native::parameter_runtime_via_core == via_core
                && native::core_destroy_parameters == old_destroy && model_released_handles.size() == release_count
                && providers::provider_core.destroys == destroyed
                && native::features.at(ordinary.Handle()).slots[0].handle == old_model
                && native::features.at(ordinary.Handle()).slots[0].parameters == old_parameters,
            "real Service retains old handles, parameters and their provider until the actual obstruction ends");
      if (via_core) {
        Check(native::TeardownProof() == submission::RecordedWork::kReplayable,
              "Service cannot Reset a completed but externally replayable Core recording");
        Check(SUCCEEDED(gpu.allocator->Reset()) && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
              "game legitimately resets its own completed recording");
        submission::OnCommandListReset(gpu.list.Get());
        submission::PruneCompletedGenerations();
        gpu.uploads.clear();
      } else {
        Check(outgoing_fence != nullptr && outgoing_value != 0 && native::present_ring.fence == outgoing_fence
                  && native::present_ring.submitted == outgoing_value && native::present_ring.handoff_wait_timed_out
                  && handoff_waits() == waits_before + 1 && native::TeardownProof() == submission::RecordedWork::kPending,
              "the bounded owner handoff wait times out once and retains the old ring and GPU work");
        Check(SUCCEEDED(adapter::ProxyHooks<0>::Present(session.proxy.Get(), 0, 0)), "repeat Present during the same pending handoff");
        Check(handoff_waits() == waits_before + 1 && xefg::CurrentResult() == fg::Result::NOT_SERVED
                  && model_calls == blocked_calls && native::present_ring.fence == outgoing_fence
                  && native::present_ring.submitted == outgoing_value && !native::PresentRingComplete()
                  && !submission::ResourceReleasable(old_model) && model_released_handles.size() == release_count
                  && native::features.at(ordinary.Handle()).slots[0].parameters == old_parameters,
              "the same pending handoff cannot wait again or release in-flight model and parameters");
        std::cout << "XEFG_HANDOFF_ORDINARY_TIMEOUT attempts=2 bounded_waits=1 resources=retained\n";
        Check(SUCCEEDED(queue_gate->Signal(1)), "release only the queue gate");
        gate_release.release();
        wait_present_fence(native::present_ring.fence, native::present_ring.submitted);
        wait_present_fence(gpu.fence.Get(), gpu.serial);
        gpu.submission_pending = false;
        Check(native::TeardownProof() == submission::RecordedWork::kComplete,
              "queue completion releases the owned work whose replay was already closed at submission");
        submission::PruneCompletedGenerations();
        Check(submission::ResourceReleasable(old_model), "the completed owned model is now releasable");
        gpu.uploads.clear();
      }
      std::cout << "XEFG_SERVICE_BLOCK provider=" << provider
                << " obstruction=" << (via_core ? "external-replayable" : "owned-pending")
                << " old_objects=retained model_evals=0 evidence=WARP+MOCK\n";

      for (auto* resource : {guides[2].Get(), guides[3].Get()}) {
        gpu.Transition(resource, NATIVE_INPUT_STATE, D3D12_RESOURCE_STATE_COMMON);
      }
      submit();
      if (via_core) {
        const auto old_provider = native::core_destroy_parameters;
        const auto calls_before = model_calls;
        session.Guides(950u, guides[3].Get(), guides[2].Get());
        session.Tag(950u, DEPTH, guides[3].Get(), ONLY_NOW);
        session.Tag(950u, MOTION, guides[2].Get(), ONLY_NOW);
        const auto copied_recording = submission::ObserveRecording(gpu.list.Get());
        Check(copied_recording != nullptr && !copied_recording->closed.load()
                  && native::TeardownProof() == submission::RecordedWork::kPending,
              "SDK ONLY_NOW snapshot remains real work on its external source list");
        {
          std::lock_guard lock(submission::tracker_mutex);
          const auto& generation = submission::tracked_lists.at(copied_recording->list)
                                       .generations.at(copied_recording->generation);
          for (const auto type : {DEPTH, MOTION}) {
            const auto& tagged = session.context->frames.at(950u)->resources[type];
            const auto use = std::ranges::find(generation.classified_uses, tagged.resource.Get(),
                                               &submission::ResourceUse::object);
            std::cout << "XEFG_ONLY_NOW_SNAPSHOT type=" << type << " source=" << guides[type == DEPTH ? 3 : 2].Get()
                      << " snapshot=" << tagged.resource.Get() << " list=" << copied_recording->list
                      << " generation=" << copied_recording->generation
                      << " kind=" << (use == generation.classified_uses.end() ? -1 : static_cast<int>(use->kind))
                      << std::endl;
            Check(tagged.copy != nullptr && tagged.resource == tagged.copy->texture
                      && use != generation.classified_uses.end() && use->kind == submission::UseKind::kIndependentGuide
                      && generation.owner == submission::RecordingOwner::kBorrowedGame && use->output.resource == nullptr,
                  "actual SDK Depth and Motion snapshots have independent ownership in their exact source generation");
          }
        }
        session.Present(950u);
        Check(xefg::CurrentResult() == fg::Result::NOT_SERVED && model_calls == calls_before
                  && !native::direct_api.private_instance && native::core_destroy_parameters == old_provider,
              "unsubmitted SDK snapshots still prevent consumption and leave the ordinary provider unchanged");
        submit();
        Check(copied_recording->closed.load(), "source legitimately submits and resets its SDK snapshot recording");
      }
      native::stack_passes = 2;
      native::pass_stage[0] = 0;
      const auto previous_calls = model_calls;
      const auto switch_count = [&] {
        return addon::nr_decline_counts[static_cast<size_t>(addon::NrDeclineReason::kRuntimeSwitchPending)].load();
      };
      const auto prior_switches = switch_count();
      const auto key = std::pair{false, reinterpret_cast<uintptr_t>(session.handle)};
      auto result = fg::Result::NOT_SERVED;
      uint64_t submitted = 0;
      uint32_t frame_evals = 0;
      uint32_t sustained_submissions = 0;
      namespace rate = addon::output_framerate;
      const auto swapchain_key = reinterpret_cast<uintptr_t>(session.proxy.Get());
      const std::array buffers{reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(back.Get()))};
      rate::RegisterPresentOutput(swapchain_key,
          reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(gpu.device.Get())),
          reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(session.proxy.Get())), buffers);
      const auto captures_before_service = native::present_captures.load();
      auto ordinary_submissions_before_service = ordinary.nr_presents;
      std::array<ComPtr<ID3D12Resource>, 2> last_snapshots;
      std::vector<NativeRuntimeEvaluation> observed;
      model_parameter_observer = [&](const NVSDK_NGX_Handle* model, const NVSDK_NGX_Parameter* block) {
        observed.push_back({.model = model,
            .depth = native::GetD3D12Resource(block, "DLSSNR.Depth"),
            .motion = native::GetD3D12Resource(block, "DLSSNR.MVec")});
      };
      for (uint32_t frame = 0; frame < native::kContractDebounceFrames + 16; ++frame) {
        if (frame < 3) {
          Check(Hooks::Enable(session.handle, 0) == 0 && run_ordinary()
                    && Hooks::Enable(session.handle, 1) == 0,
                "continuous ONLY_NOW input survives repeated public Off/On provider handoffs");
          ordinary_submissions_before_service = ordinary.nr_presents;
        }
        const auto calls_before = model_calls;
        observed.clear();
        {
          const addon::ngx_serial::PresentTurn turn(true);
          Check(turn.owns(), "continuous source capture owns its serial turn");
          const addon::RuntimeLock lock(native::runtime_mutex);
          const addon::EvaluateChainScope source_chain;
          native::CapturePresentGuides(gpu.list.Get(), ordinary.Handle(), &ordinary.parameters,
              D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON);
        }
        session.Guides(1000u + frame, guides[3].Get(), guides[2].Get());
        session.Tag(1000u + frame, DEPTH, guides[3].Get(), ONLY_NOW);
        session.Tag(1000u + frame, MOTION, guides[2].Get(), ONLY_NOW);
        const auto& tagged_frame = session.context->frames.at(1000u + frame);
        last_snapshots = {tagged_frame->resources[DEPTH].resource, tagged_frame->resources[MOTION].resource};
        const auto source_recording = submission::ObserveRecording(gpu.list.Get());
        ComPtr<ID3D12Fence> snapshot_gate;
        Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&snapshot_gate))),
              "ONLY_NOW source queue gate");
        std::unique_ptr<ID3D12Fence, decltype(release_gate)> snapshot_gate_release(snapshot_gate.Get(), release_gate);
        Check(SUCCEEDED(gpu.queue->Wait(snapshot_gate.Get(), 1)) && SUCCEEDED(gpu.list->Close()),
              "source snapshot generation closes behind its actual queue gate");
        ID3D12CommandList* lists[]{gpu.list.Get()};
        gpu.queue->ExecuteCommandLists(1, lists);
        Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "source snapshot completion signal");
        auto in_flight_allocator = std::move(gpu.allocator);
        Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&gpu.allocator)))
                  && SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)),
              "game resets the source list with a fresh allocator while the preceding generation remains in flight");
        Check(source_recording != nullptr && source_recording->submitted.load() && source_recording->closed.load()
                  && gpu.fence->GetCompletedValue() < gpu.serial
                  && !submission::ResourceReleasable(last_snapshots[0].Get())
                  && !submission::ResourceReleasable(last_snapshots[1].Get()),
              "both ONLY_NOW snapshots retain their exact submitted-and-reset in-flight generation");
        session.Present(1000u + frame);
        result = xefg::CurrentResult();
        frame_evals = model_calls - calls_before;
        Check(SUCCEEDED(snapshot_gate->Signal(1)), "release the snapshot producer after the actual proxy service");
        snapshot_gate_release.release();
        if (const auto stream = native::fg_service::streams.find(key); stream != native::fg_service::streams.end()) {
          wait_service_fence(stream->second);
          submitted = stream->second.submitted;
        }
        // Source evaluations continue while the Present service adopts its
        // provider. A menu must not be needed to stop this recording stream.
        submit();
        sustained_submissions = (result == fg::Result::SUBMITTED && frame_evals == 2
            ? sustained_submissions + 1 : 0);
        if (sustained_submissions == 6) break;
      }
      rate::DestroyPresentOutput(swapchain_key);
      std::cout << "XEFG_PRESENT_HANDOFF provider=" << provider << " initial_owned_work=closed"
                << " result=" << static_cast<unsigned>(result) << " model_evals=" << model_calls - previous_calls
                << " frame_evals=" << frame_evals << " queue_submissions=" << submitted
                << " source_captures=" << native::present_captures.load() - captures_before_service
                << " sustained=" << sustained_submissions
                << " runtime_switch_pending=" << switch_count() - prior_switches
                << std::endl;
      Check(result == fg::Result::SUBMITTED && frame_evals == 2 && submitted != 0,
            "XeFG Service must take over completed ordinary Present work and submit both passes");
      Check(sustained_submissions == 6 && native::present_captures.load() == captures_before_service,
            "XeFG must converge under continuous source evaluations without recording unused ordinary guides");
      Check(ordinary.nr_presents == ordinary_submissions_before_service,
            "ordinary Present never adds a second writer while XeFG consumes the snapshot stream");
      Check(observed.size() == 2 && observed[0].model != observed[1].model
                && std::ranges::all_of(observed, [&](const auto& call) {
                      return call.depth == last_snapshots[0].Get() && call.motion == last_snapshots[1].Get();
                   }) && session.context->interval_nr_hudless_processes.load() == 0,
            "one Backbuffer feeds two distinct models with the actual owned ONLY_NOW guides and no HUDLess pass");
      if (via_core) {
        Check(providers::provider_core.handles.empty() && providers::provider_core.parameters.empty(),
              "Core handoff retires the retained Core objects with their original allocator");
      }

      const auto untagged = session.context->interval_untagged_presents;
      for (uint32_t frame = 0; frame < native::kContractDebounceFrames + 8; ++frame) {
        Check(!session.context->fresh_id, "Optional proxy entry has no new Present ID");
        observed.clear();
        const auto calls_before = model_calls;
        Check(SUCCEEDED(adapter::ProxyHooks<0>::Present(session.proxy.Get(), 0, 0)), "untagged proxy Present");
        result = xefg::CurrentResult();
        frame_evals = model_calls - calls_before;
        wait_service_fence(native::fg_service::streams.at(key));
        gpu.uploads.clear();
        if (result == fg::Result::SUBMITTED && frame_evals == 2) break;
      }
      Check(result == fg::Result::SUBMITTED && frame_evals == 2 && observed.size() == 2
                && session.context->interval_untagged_presents > untagged
                && std::ranges::all_of(observed, [&](const auto& call) {
                     return call.depth != nullptr && call.motion != nullptr
                         && call.depth != guides[3].Get() && call.motion != guides[2].Get();
                   }),
            "Optional no-ID Service submits both passes with neutral guides, without borrowing the tagged frame");
      model_parameter_observer = {};
      std::cout << "XEFG_OPTIONAL_NO_ID provider=" << provider
                << " result=SUBMITTED frame_evals=2 guides=neutral completion=Fence\n";

      if (via_core) {
        xefg_inline_handoff_cases::Run(gpu, session, back.Get(), guides[3].Get(), guides[2].Get(), submit, wait_present_fence);
      }
      Check(native::direct_api.private_instance && native::TeardownProof() == submission::RecordedWork::kComplete,
            "successful XeFG delivery has already ended private replay just before public Disable");
      Check(Hooks::Enable(session.handle, 0) == 0 && !xefg::OwnsStream(),
            "public XeFG Disable returns Present ownership without a Resize");
      if (via_core) {
        Check(native::direct_api.private_instance && native::direct_device == gpu.device.Get(),
              "face probe begins at the actual private native provider after public Disable");
        const auto evaluations_before = model_calls;
        const auto no_guides_before = addon::nr_decline_counts[
            static_cast<size_t>(addon::NrDeclineReason::kPresentNoGuides)].load();
        bool selected_proxy = false;
        {
          PresentRingFaceProbe probe(&gpu, back.Get(), session.proxy.Get());
          Check(probe.proxy.Face() != gpu.device.Get()
                    && renodx::utils::directx::SameNativeObject(probe.proxy.Face(), gpu.device.Get()),
                "distinct proxy/native faces share the actual WARP identity");
          native::RunPresentPath(&probe.queue, &probe);
          selected_proxy = probe.back_device_calls == 1 && probe.proxy.fence_calls == 1;
          const bool native_ring = native::present_ring.device == gpu.device.Get();
          const auto no_guides_after = addon::nr_decline_counts[
              static_cast<size_t>(addon::NrDeclineReason::kPresentNoGuides)].load();
          std::cout << "PRESENT_RING_FACE evidence=WARP-resource+MOCK-face-probe"
                    << " provider=private-native disable=public back_GetDevice=" << probe.back_device_calls
                    << " proxy_CreateFence=" << probe.proxy.fence_calls << " native_ring=" << native_ring
                    << " required_no_guides=" << no_guides_after - no_guides_before
                    << " model_evals=" << model_calls - evaluations_before << std::endl;
          Check(model_calls == evaluations_before && native::direct_api.private_instance,
                "bounded face probe never enters Core/model creation or changes provider");
          Check(!native_ring || no_guides_after == no_guides_before + 1,
                "old native ring stops normally at Required/no-guide before any model call");
          const addon::ngx_serial::PresentTurn turn;
          Check(turn.owns(), "face probe cleanup owns NGX turn");
          const addon::RuntimeLock lock(native::runtime_mutex);
          Check(native::ReleasePresentRing(), "face probe releases only its unsubmitted ring");
          native::RetirePresentStream(&probe);
        }
        Check(selected_proxy, "wrong-face: ordinary Present must reacquire the swapchain proxy after private native XeFG");
      }
      for (auto* resource : {guides[2].Get(), guides[3].Get()}) {
        gpu.Transition(resource, D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
      }
      submit();
      native::stack_passes = 1;
      if (via_core) {
        uint32_t sustained = 0;
        const auto capture_start = native::present_captures.load();
        {
          PresentRingFaceProbe route(&gpu, back.Get(), session.proxy.Get(),
                                     PresentRingFaceProbe::Mode::NATIVE_ROUTE);
          for (uint32_t frame = 0; frame < native::kContractDebounceFrames + 16; ++frame) {
            const auto calls_before = model_calls;
            const auto presents_before = native::present_ring.submitted;
            ++native::present_generation;
            {
              const addon::ngx_serial::PresentTurn turn(true);
              Check(turn.owns(), "return source owns its serial turn");
              const addon::RuntimeLock lock(native::runtime_mutex);
              const addon::EvaluateChainScope source_chain;
              native::CapturePresentGuides(gpu.list.Get(), ordinary.Handle(), &ordinary.parameters,
                  NATIVE_INPUT_STATE, NATIVE_INPUT_STATE);
            }
            native::present_sdr_white_polled_ns = native::SteadyNowNs();
            native::RunPresentPath(&route.queue, &route);
            wait_present_fence(native::present_ring.fence, native::present_ring.submitted);
            const bool served = model_calls == calls_before + 1
                && native::present_ring.submitted > presents_before;
            submit();
            sustained = (served ? sustained + 1 : 0);
            if (sustained == 6) break;
          }
          const addon::ngx_serial::PresentTurn turn;
          Check(turn.owns(), "live ordinary Present cleanup owns NGX turn");
          const addon::RuntimeLock lock(native::runtime_mutex);
          Check(native::ReleasePresentRing(), "live ordinary Present GPU submissions completed");
          native::RetirePresentStream(&route);
          native::DrainRetiredResources(true);
        }
        std::cout << "ORDINARY_LIVE_SOURCE guides=Required sustained=" << sustained
                  << " resumed_captures=" << native::present_captures.load() - capture_start
                  << " private_provider=" << native::direct_api.private_instance << " evidence=WARP+MOCK\n";
        Check(sustained == 6 && native::present_captures.load() > capture_start && !native::direct_api.private_instance,
              "ordinary Present must resume under continuous Required guides without a menu pause");
      }
      const auto ordinary_calls = model_calls;
      const auto ordinary_submissions = ordinary.nr_presents;
      const auto reverse_switches = switch_count();
      const bool resumed = run_ordinary();
      std::cout << "XEFG_PRESENT_RESTORE provider=" << provider
                << " disable=public no_resize=1 initial_owned_work=closed"
                << " ordinary_model_evals=" << model_calls - ordinary_calls
                << " ordinary_submissions=" << ordinary.nr_presents - ordinary_submissions
                << " runtime_switch_pending=" << switch_count() - reverse_switches << std::endl;
      Check(resumed && !native::direct_api.private_instance && native::PresentRingComplete(),
            "ordinary Present must resume on its ordinary provider after public XeFG Disable");
      {
        const addon::ngx_serial::PresentTurn turn;
        Check(turn.owns(), "Present fixture retirement owns NGX turn");
        const addon::RuntimeLock lock(native::runtime_mutex);
        Check(native::ReleasePresentRing(), "retire completed test-owned Present ring");
        native::RetirePresentStream(session.proxy.Get());
        native::DrainRetiredResources(true);
        Check(native::TeardownProof() == submission::RecordedWork::kComplete,
              "handoff fixture leaves no pending or replayable recordings");
        PresentFaceProxy ordinary_proxy(gpu.device.Get());
        native::direct_device->Release();
        native::direct_device = ordinary_proxy.Face();
        native::direct_device->AddRef();
        auto decline = addon::NrDeclineReason::kNrRuntimeUnavailable;
        Check(!native::EnsureDirectRuntime(gpu.list.Get(), &decline, false)
                  && decline == addon::NrDeclineReason::kRuntimeFaceAlternation,
              "the same ordinary provider still rejects an unsettled proxy/native face change");
        const auto initializations_before = providers::runtime_initializations;
        decline = addon::NrDeclineReason::kNrRuntimeUnavailable;
        const bool adopted = native::EnsureDirectRuntime(gpu.list.Get(), &decline, true);
        if (native::direct_device == ordinary_proxy.Face()) {
          native::direct_device->Release();
          native::direct_device = gpu.device.Get();
          native::direct_device->AddRef();
          native::runtime_face_candidate = nullptr;
          native::runtime_face_run = 0;
          native::runtime_switch_target = nullptr;
        }
        std::cout << "EXPLICIT_PROVIDER_HANDOFF provider=" << provider
                  << " adopted=" << adopted << " ordinary_face_guard=retained evidence=MOCK-device-face\n";
        Check(adopted && native::direct_api.private_instance && native::direct_device == gpu.device.Get()
                  && providers::runtime_initializations == initializations_before + 1 && ordinary_proxy.references == 1,
              "explicit private-provider handoff has no extra same-provider face-settling delay");
      }
      session.CloseSdk();
    }
    xefg_present_handoff_cases::Run(gpu, submit, wait_present_fence);
    check_d3d_errors();
    std::cout << "PASS XeFG Present handoff providers=ordinary-image+Core real_guides+Optional-no-ID"
                 " passes=2 Service_owned_pending+external_replayable public_disable_restore"
                 " evidence=WARP+MOCK real_NGX=NOT_RUN\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL Present guide models: " << error.what() << '\n';
    return 1;
  }
}

int RunNativeGuideContractTest() {
  try {
    reshade::internal::get_reshade_module_handle(GetModuleHandleW(nullptr));
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
    Gpu gpu;
    model_gpu = &gpu;
    ComPtr<ID3D12InfoQueue> info;
    if (debug != nullptr) Check(SUCCEEDED(gpu.device.As(&info)), "guide contract debug queue");
    native::enabled.store(true);
    native::hooks_enabled.store(true);
    native::hook_point.store(native::kHookPresent);
    native::present_pre_fg.store(1);
    native::present_guides.store(native::kPresentGuidesOptional);
    native::stack_passes.store(1);
    native::nr_follow_input_res.store(false);
    native::nr_resolution_scale.store(1.f);
    native::codec_mode.store(0);
    native::transfer_strength.store(1.f);
    native::color_strength.store(1.f);
    native::direct_api.module = GetModuleHandleW(nullptr);
    native::direct_api.create = CreateModel;
    native::direct_api.evaluate = EvaluateModel;
    native::direct_api.release = ReleaseModel;
    native::direct_load_state = native::DirectLoadState::Ready;
    native::direct_device = gpu.device.Get();
    native::direct_device->AddRef();
    native::direct_device_native = gpu.device.Get();
    native::parameter_runtime_ready = true;
    native::core_allocate_parameters = renodx::addons::dlss5::bridge::AllocateOwnedParameters;
    native::core_destroy_parameters = renodx::addons::dlss5::bridge::DestroyOwnedParameters;
    Check(native::InstallQueueCompletionHooks(gpu.queue.Get()), "guide contract real queue hooks");
    Check(native::InstallCommandListStateHooks(gpu.list.Get()), "guide contract real list hooks");
    const auto submit = [&] {
      Check(SUCCEEDED(gpu.list->Close()), "guide contract close");
      ID3D12CommandList* lists[]{gpu.list.Get()};
      gpu.queue->ExecuteCommandLists(1, lists);
      Check(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.serial)), "guide contract signal");
      HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      Check(event != nullptr, "guide contract event");
      const auto signal = gpu.fence->SetEventOnCompletion(gpu.serial, event);
      const auto wait = SUCCEEDED(signal) ? WaitForSingleObject(event, 10000) : WAIT_FAILED;
      CloseHandle(event);
      Check(wait == WAIT_OBJECT_0, "guide contract bounded GPU completion");
      Check(SUCCEEDED(gpu.allocator->Reset()), "guide contract allocator reset");
      Check(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)), "guide contract list reset");
      submission::PruneCompletedGenerations();
      gpu.uploads.clear();
    };
    submit();
    auto backbuffer = gpu.Texture();
    auto hudless = gpu.Texture();
    gpu.Write(backbuffer.Get(), 64);
    gpu.Write(hudless.Get(), 96);
    gpu.Transition(backbuffer.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    gpu.Transition(hudless.Get(), D3D12_RESOURCE_STATE_COMMON, NATIVE_INPUT_STATE);
    ComPtr<ID3D12Resource> motion, depth;
    for (auto [resource, format] : {std::pair{motion.GetAddressOf(), DXGI_FORMAT_R16G16_FLOAT},
                                  std::pair{depth.GetAddressOf(), DXGI_FORMAT_R32_FLOAT}}) {
      const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
      const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
          .Width = 4, .Height = 4, .DepthOrArraySize = 1, .MipLevels = 1, .Format = format,
          .SampleDesc = {1, 0}};
      Check(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                NATIVE_INPUT_STATE, nullptr, IID_PPV_ARGS(resource))),
            "guide contract actual 4x4 guide resource");
    }
    auto& owner = native::present_streams[nullptr];
    owner.device_identity = renodx::utils::directx::NativeIdentity(gpu.device.Get());
    owner.backbuffer_width = owner.backbuffer_height = 8;
    owner.backbuffer_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    owner.prefg_target_valid = true;
    owner.prefg_target.diagnostic.bypass_host_look = true;
    owner.prefg_target.pass_transfer_strength[0] = 1.f;
    owner.prefg_target.pass_color_strength[0] = 1.f;
    renodx::addons::dlss5::bridge::OwnedParameters parameters;
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, backbuffer.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_HUDLess, hudless.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_DepthInverted, 1u);
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF017});
    native::RegisterCreatedFeatureLocked(handle, NVSDK_NGX_Feature_FrameGeneration, &parameters);
    const auto record_frame = [&] {
      ID3D12Resource* original = nullptr;
      for (uint32_t attempt = 0; attempt < 4 && original == nullptr; ++attempt) {
        original = native::RunNativePreFg(gpu.list.Get(), &parameters, handle);
        if (original == nullptr) submit();
      }
      Check(original == hudless.Get(), "guide contract reaches real mature dual NR output");
      native::RestoreNativePreFg(gpu.list.Get(), &parameters, original, true, handle);
      submit();
      Check(native::native_fg_result.load() == fg::Result::SUBMITTED,
            "guide contract frame has a real native submission");
    };
    record_frame();
    auto& stream = native::fg_service::streams.at({true, reinterpret_cast<uintptr_t>(&owner)});
    const auto models = [&] {
      return std::array{native::features.at(stream.roles[0].Handle()).slots[0].handle,
                        native::features.at(stream.roles[1].Handle()).slots[0].handle};
    };
    const auto matches_flags = [&](const char* phase, uint32_t expected) {
      bool matches = true;
      for (uint32_t role = 0; role < 2; ++role) {
        const auto& feature = native::features.at(stream.roles[role].Handle());
        const auto& slot = feature.slots[0];
        const auto actual = model_create_flags.at(slot.handle);
        Check(feature.input_width == 8 && feature.input_height == 8
                  && feature.output_width == 8 && feature.output_height == 8 && slot.nr_hdr_mode == 0,
              "guide contract changes neither native working/output dimensions nor HDR");
        std::cout << "GUIDE_CONTRACT phase=" << phase << " role=" << role << " model=" << slot.handle
                  << " ABI_create_flags=0x" << std::hex << actual << " current_flags=0x" << feature.create_flags
                  << " expected=0x" << expected << std::dec << '\n';
        matches &= actual == expected;
      }
      return matches;
    };
    Check(matches_flags("neutral_initial", 0x8), "neutral models are really created with ABI flags 0x8");
    const auto neutral_models = models();
    auto creates_before_same = next_handle;
    record_frame();
    Check(models() == neutral_models && next_handle == creates_before_same,
          "identical neutral effective flags do not rebuild models");

    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, depth.Get());
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, motion.Get());
    parameters.Set("DLSSG.MVecsSubrectWidth", 4u);
    parameters.Set("DLSSG.MVecsSubrectHeight", 4u);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MvecScaleX, 1.f);
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MvecScaleY, 1.f);
    record_frame();
    const auto real_models = models();
    const bool forward_flags = matches_flags("neutral_to_real", 0xa);
    const bool forward_recreated = real_models[0] != neutral_models[0] && real_models[1] != neutral_models[1];
    creates_before_same = next_handle;
    record_frame();
    Check(models() == real_models && next_handle == creates_before_same,
          "unchanged real guide effective flags do not rebuild models");

    // Diagnostic control only: F6's existing rebuild must create from the
    // current real-guide contract, without changing the guides or settings.
    native::RecreateFeatures();
    record_frame();
    Check(matches_flags("recreate_control", 0xa), "RecreateFeatures rebuilds both models with current ABI flags 0xa");
    const auto recreated_models = models();
    Check(recreated_models[0] != real_models[0] && recreated_models[1] != real_models[1],
          "RecreateFeatures control obtains new model handles");
    creates_before_same = next_handle;
    record_frame();
    Check(models() == recreated_models && next_handle == creates_before_same,
          "same effective flags after RecreateFeatures remain stable");
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_Depth, static_cast<ID3D12Resource*>(nullptr));
    parameters.Set(NVSDK_NGX_DLSSG_Parameter_MVecs, static_cast<ID3D12Resource*>(nullptr));
    record_frame();
    const auto fallback_models = models();
    const bool reverse_flags = matches_flags("real_to_neutral", 0x8);
    const bool reverse_recreated = fallback_models[0] != recreated_models[0] && fallback_models[1] != recreated_models[1];
    creates_before_same = next_handle;
    record_frame();
    Check(models() == fallback_models && next_handle == creates_before_same,
          "unchanged fallback effective flags do not rebuild models");

    // FillPresentBlock deliberately masks the raw HDR bits. Exercise the
    // common consumer directly to distinguish raw flags from baked flags.
    auto& hdr_role = stream.roles[0];
    auto hdr_target = owner.prefg_target;
    hdr_target.hdr_mode = 2;
    hdr_target.output_state = NATIVE_INPUT_STATE;
    hdr_target.workset_key = reinterpret_cast<const ID3D12Resource*>(&hdr_role);
    hdr_target.domain = renodx::addons::dlss5::present_restore_scope::Domain::PRE_FG_BACKBUFFER;
    const auto record_hdr = [&](uint32_t raw_flags) {
      hdr_role.parameters.Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, raw_flags);
      native::NrRecording recording;
      for (uint32_t attempt = 0; attempt < 3 && !recording.output_ready; ++attempt) {
        Check(native::ProcessInline(gpu.list.Get(), hdr_role.Handle(), &hdr_role.parameters,
                  nullptr, &hdr_target, &recording), "HDR guide contract records through common consumer");
        submit();
      }
      Check(recording.output_ready, "HDR guide contract reaches a real evaluated output");
    };
    record_hdr(0x8);
    auto* hdr_model = native::features.at(hdr_role.Handle()).slots[0].handle;
    Check(model_create_flags.at(hdr_model) == 0x49,
          "HDR bakes IsHDR and AutoExposure into raw neutral flags 0x8");
    const auto creates_before_equivalent_hdr = next_handle;
    for (uint32_t raw_flags : {0x49u, 0x8u, 0x49u}) {
      record_hdr(raw_flags);
      const auto& feature = native::features.at(hdr_role.Handle());
      Check(feature.slots[0].handle == hdr_model && next_handle == creates_before_equivalent_hdr
                && model_create_flags.at(hdr_model) == 0x49,
            "raw HDR/AutoExposure changes with identical baked flags must not recreate the model");
    }
    std::cout << "GUIDE_CONTRACT HDR_equivalent_raw_flags=0x8,0x49 baked_flags=0x49 model_retained=1\n";
    native::RetirePresentStream(nullptr);
    native::ForgetSourceHandleLocked(handle);
    if (info != nullptr) {
      for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
        SIZE_T bytes = 0;
        info->GetMessage(i, nullptr, &bytes);
        std::vector<uint8_t> storage(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        Check(SUCCEEDED(info->GetMessage(i, message, &bytes)), "guide contract debug message");
        Check(message->Severity != D3D12_MESSAGE_SEVERITY_ERROR
                  && message->Severity != D3D12_MESSAGE_SEVERITY_CORRUPTION, message->pDescription);
      }
    }
    std::cout << "GUIDE_CONTRACT forward_flags=" << forward_flags << " forward_recreated=" << forward_recreated
              << " reverse_flags=" << reverse_flags << " reverse_recreated=" << reverse_recreated << '\n';
    Check(forward_flags && forward_recreated && reverse_flags && reverse_recreated,
          "guide create-contract changes must rebuild models in both directions; historical ABI flags cannot silently persist");
    std::cout << "PASS native guide contracts rebuild incompatible models and preserve identical effective flags\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL native guide contract: " << error.what() << '\n';
    return 1;
  }
}

int RunNativePresentDecisionTest() {
  try {
    namespace options = renodx::addons::dlss5::fg::native_options;
    using Phase = options::PresentPhase;
    funnel_accounting_tests::Restore gateway_fixture;
    gateway_fixture.Atomic(&expose_native_sdk_fixture);
    gateway_fixture.Atomic(&wrap_native_sdk_controls_fixture);
    expose_native_sdk_fixture = true;
    const auto feature = reinterpret_cast<const void*>(+[] {});
    const auto image = options::ReferenceOptionsImage(feature);
    Check(image == GetModuleHandleW(nullptr), "the active address identifies its module directly");
    if (image != nullptr) FreeLibrary(image);
    int not_an_image = 0;
    Check(options::ReferenceOptionsImage(&not_an_image) == nullptr
              && options::ReferenceOptionsImage(nullptr) == nullptr
              && !options::internal::ResolveOptionsImage({}).module,
          "missing active lookup and invalid active addresses do not select a mapped image");
    const auto wrapped_options = reinterpret_cast<const void*>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetCurrentProcessId"));
    const auto sdk_options = slGetPluginFunction("slDLSSGSetOptions");
    const auto sdk_state = slGetPluginFunction("slDLSSGGetState");
    Check(sdk_options != nullptr && sdk_state != nullptr && sdk_options != sdk_state,
          "the fixture's two ABI signatures cannot share an ICF-folded entry");
    const void* const sdk_present = slGetPluginFunction("slHookPresent");
    const auto sdk_present1 = slGetPluginFunction("slHookPresent1");
    // The test executable is a real plugin gateway without the conventional DLL name.
    const void* factory_stack[]{wrapped_options, feature, sdk_present};
    Check(options::GameHasMfgProvider(feature, {}) && options::GameHasMfgProvider(wrapped_options, factory_stack),
          "a renamed DLSS-G provider is recognized through direct and nested DXGI callers");
    Check(!options::GameHasMfgProvider(wrapped_options, {factory_stack, 1}),
          "a loaded but unrelated gateway does not identify a DXGI caller");
    wrap_native_sdk_controls_fixture = true;
    Check(!options::GameHasMfgProvider(feature, factory_stack),
          "a forwarded SetOptions cannot authenticate the calling image as the game's MFG provider");
    wrap_native_sdk_controls_fixture = false;
    const auto direct = options::internal::ResolveOptionsImage({.function = sdk_options});
    Check(direct.module.get() == GetModuleHandleW(nullptr) && direct.options == sdk_options,
          "direct options still discover the active SDK image");
    options::ActiveOptions wrapped{.function = wrapped_options, .present = sdk_present, .present1 = sdk_present1};
    const auto selected = options::internal::ResolveOptionsImage(wrapped);
    Check(selected.module.get() == GetModuleHandleW(nullptr) && selected.options == sdk_options
              && selected.state == sdk_state
              && selected.present == sdk_present && selected.present1 == sdk_present1,
          "wrapped options do not hide the active SDK's own two Present entries");
    for (const void* other : {static_cast<const void*>(nullptr), wrapped_options, sdk_present}) {
      wrapped.present1 = other;
      Check(!options::internal::ResolveOptionsImage(wrapped).module,
            "a missing or mismatched host Present pair grants no route to a wrapped module");
    }
    wrapped.function = nullptr;
    wrapped.present1 = sdk_present1;
    Check(options::internal::ResolveOptionsImage(wrapped).module.get() == GetModuleHandleW(nullptr),
          "two exact active Present pointers identify their module even when options are hidden");
    Check(!options::internal::ResolveOptionsImage(
              {.function = sdk_options, .present = sdk_present, .present1 = wrapped_options}).module
              && !options::internal::ResolveOptionsImage(
                  {.function = sdk_options, .present = wrapped_options}).module,
          "confirmed options cannot override conflicting physical Present pointers");
    Gpu gpu;
    {
      const auto before_create = options::internal::native_create_generation.load();
      funnel_accounting_tests::Restore restore;
      restore.Value(&native::ngx_slot_real[0]);
      native::ngx_slot_real[0].create = reinterpret_cast<void*>(+[](
          ID3D12GraphicsCommandList*, NVSDK_NGX_Feature, NVSDK_NGX_Parameter*, NVSDK_NGX_Handle** output) {
        static uint32_t token = 44;
        *output = reinterpret_cast<NVSDK_NGX_Handle*>(&token);
        return NVSDK_NGX_Result_Success;
      });
      renodx::addons::dlss5::bridge::OwnedParameters parameters;
      NVSDK_NGX_Handle* handle = nullptr;
      Check(NVSDK_NGX_SUCCEED(native::HookedCreateFeatureSlot<0>(
                gpu.list.Get(), NVSDK_NGX_Feature_FrameGeneration, &parameters, &handle))
                && handle != nullptr,
            "the production NGX wrapper records one successful frame generation create");
      const auto observed_generation = options::internal::native_create_generation.load();
      const auto provider = options::internal::FindCreateProvider(observed_generation);
      const auto future = options::internal::FindCreateProvider(observed_generation + 1);
      Check(observed_generation == before_create + 1 && provider.module.get() == GetModuleHandleW(nullptr)
                && provider.present == sdk_present && provider.present1 == sdk_present1 && future.module == nullptr,
            "the observed generation selects only its own Create caller's verified gateway");
      size_t caller_index = 0;
      {
        std::scoped_lock lock(options::internal::native_create_mutex);
        auto& origin = options::internal::native_create_origin;
        auto caller = std::find_if(origin.images.begin(), origin.images.begin() + origin.count,
            [](const auto& image) { return image.module == GetModuleHandleW(nullptr); });
        Check(caller != origin.images.begin() + origin.count, "Create captured the fixture image");
        // Same mapping address, different PE identity: only this generation's proven image may attach.
        caller_index = static_cast<size_t>(caller - origin.images.begin());
        ++caller->identity;
      }
      const auto replaced = options::internal::FindCreateProvider(observed_generation);
      Check(replaced.module == nullptr,
            "a different image at the recorded address is not the Create provider");
      {
        std::scoped_lock lock(options::internal::native_create_mutex);
        --options::internal::native_create_origin.images[caller_index].identity;
      }
      const renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
      native::ForgetSourceHandleLocked(handle);
    }
    expose_native_sdk_fixture = false;

    HWND window = CreateWindowExW(0, L"STATIC", L"NR WARP routing", WS_OVERLAPPED,
        0, 0, 8, 8, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    Check(window != nullptr, "routing hidden test window");
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window_owner(window, &DestroyWindow);
    ComPtr<IDXGIFactory4> factory;
    Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "routing DXGI factory");
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = desc.Height = 8;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferCount = 2;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> swapchain;
    Check(SUCCEEDED(factory->CreateSwapChainForHwnd(gpu.queue.Get(), window, &desc, nullptr, nullptr, &swapchain)),
          "routing real WARP swapchain");
    const void* identity = renodx::utils::directx::NativeIdentity(swapchain.Get());
    int other_output = 0;
    funnel_accounting_tests::Restore restore;
    restore.Atomic(&options::internal::present_observed);
    restore.Atomic(&options::internal::stopped);
    restore.Value(&options::internal::state.present);
    restore.Value(&options::internal::state.present1);
    options::internal::stopped.store(false);
    static bool handled = false;
    static HRESULT sdk_result = S_OK;
    static std::vector<Phase> phases;
    phases.clear();
    options::internal::present_observed.store(+[](IDXGISwapChain* output, UINT flags, Phase phase) noexcept {
      phases.push_back(phase);
      native::OnNativePresentObserved(output, flags, phase);
    });
    options::internal::state.present = +[](IDXGISwapChain*, UINT, UINT, bool& skip) {
      skip = handled;
      return sdk_result;
    };
    options::internal::state.present1 = +[](IDXGISwapChain*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*, bool& skip) {
      skip = handled;
      return sdk_result;
    };
    const auto submitted = native::native_fg_submitted_frames.load();
    for (const bool present1 : {false, true}) {
      const auto invoke = [&](UINT flags = 0u) {
        bool skip = false;
        return present1 ? options::internal::HookedPresent1(swapchain.Get(), 0, flags, nullptr, skip)
                        : options::internal::HookedPresent(swapchain.Get(), 0, flags, skip);
      };
      handled = false;
      sdk_result = S_FALSE;
      Check(invoke() == S_FALSE && phases.back() == Phase::SDK_FORWARD,
            "SDK pass-through preserves HRESULT and reports routing before COM Present");
      Check(!native::TakeNativePassthrough(&other_output, nullptr), "unrelated output cannot consume a raw ticket");
      Check(!native::TakeNativePassthrough(&other_output, identity),
            "outer proxy cannot consume a previous disabled frame's ticket before the new SDK decision");
      bool other_thread = true;
      std::thread thread([&] { other_thread = native::TakeNativePassthrough(identity, nullptr); });
      thread.join();
      Check(!other_thread && native::TakeNativePassthrough(identity, nullptr)
                && !native::TakeNativePassthrough(identity, nullptr),
            "raw ticket belongs to one output on one thread and is consumed once");
      Check(invoke() == S_FALSE && native::TakeNativePassthrough(&other_output, identity, true),
            "current deferred SDK decision can authorize the matching proxy's base output");
      handled = true;
      sdk_result = S_OK;
      native::NativePresentInput handled_input;
      Check(invoke() == S_OK && phases.back() == Phase::SDK_HANDLED
                && !native::TakeNativePassthrough(identity, nullptr, false, &handled_input)
                && handled_input.decision_id != 0 && handled_input.phase == Phase::SDK_HANDLED,
            "SDK-owned output retains its terminal result for the matching output");
      handled = false;
      sdk_result = E_FAIL;
      native::NativePresentInput failed_input;
      Check(invoke() == E_FAIL && phases.back() == Phase::SDK_FAILED
                && !native::TakeNativePassthrough(identity, nullptr, false, &failed_input)
                && failed_input.decision_id != 0 && failed_input.phase == Phase::SDK_FAILED,
            "SDK failure retains its terminal result without granting raw output");
      sdk_result = S_OK;
      Check(invoke() == S_OK && native::native_passthrough_identity == identity, "raw ticket created");
      const auto before_test = phases.size();
      Check(invoke(DXGI_PRESENT_TEST) == S_OK && phases.size() == before_test,
            "DXGI test Present does not enter or complete application routing");
      handled = true;
      Check(invoke() == S_OK && !native::TakeNativePassthrough(identity, nullptr),
            "next SDK decision clears an unused previous raw ticket");
      native::native_deferred_present = {.swapchain = reinterpret_cast<reshade::api::swapchain*>(&other_output),
          .identity = identity, .route_id = 77};
      handled = false;
      Check(invoke() == S_OK && native::native_deferred_present.swapchain == nullptr
                && !native::TakeNativePassthrough(identity, nullptr), "retired output token never invokes a stale API object");
    }
    {
      namespace rate = renodx::addons::dlss5::output_framerate;
      restore.Atomic(&native::hook_point);
      native::hook_point.store(native::kHookPresent);
      const auto canonical = reinterpret_cast<uintptr_t>(identity);
      const auto local_key = reinterpret_cast<uintptr_t>(window);
      const auto other_key = reinterpret_cast<uintptr_t>(&other_output);
      const auto device = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(gpu.device.Get()));
      std::array<ComPtr<ID3D12Resource>, 2> backbuffers;
      std::array<uintptr_t, 2> buffers{};
      for (uint32_t index = 0; index < buffers.size(); ++index) {
        Check(SUCCEEDED(swapchain->GetBuffer(index, IID_PPV_ARGS(&backbuffers[index]))), "physical output backbuffer");
        buffers[index] = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backbuffers[index].Get()));
      }
      rate::RegisterPresentOutput(local_key, device, canonical, buffers);
      rate::RegisterPresentOutput(other_key, device, other_key, buffers);
      const auto output = rate::MatchNativeSwapchain(canonical);
      const auto independent = rate::MatchNativeSwapchain(other_key);
      Check(output && independent, "native worker and independent outputs are registered");

      constexpr uintptr_t feature = 0xA40;
      uint64_t worker_source = 0;
      struct WorkerPresents {
        uint32_t yielded = 0;
        bool wrong_thread = false;
        bool wrong_endpoint = false;
        bool unrelated_output = false;
        bool exhausted_stays_retired = false;
      };
      const auto run_worker = [&](uint32_t generated, bool wrong_first = false, int64_t advance_ns = 0) {
        WorkerPresents result;
        const auto now_ns = rate::NowNs();
        const auto source = ++worker_source;
        std::thread worker([&] {
          const auto thread = GetCurrentThreadId();
          const auto evaluation = rate::BeginNativeWorkerEvaluation(output, canonical, thread, generated, now_ns);
          rate::AcceptNativeWorkerEvaluation(evaluation, feature, source, buffers[0], now_ns);
          std::thread unrelated([&] {
            result.wrong_thread = rate::ConsumeNativeWorkerPresent(output, canonical, buffers[0], GetCurrentThreadId(), now_ns);
          });
          unrelated.join();
          result.wrong_endpoint = rate::ConsumeNativeWorkerPresent(output, other_key, buffers[0], thread, now_ns);
          result.unrelated_output = rate::ConsumeNativeWorkerPresent(independent, other_key, buffers[0], thread, now_ns);
          native::PresentStream stream;
          stream.output = output;
          for (uint32_t i = 0; i < 5; ++i) {
            const auto backbuffer = buffers[(i + (wrong_first ? 1 : 0)) % buffers.size()];
            const bool owns = rate::ConsumeNativeWorkerPresent(output, canonical, backbuffer, thread, now_ns + advance_ns);
            if (native::YieldPresentToNativeFg(stream, owns)) {
              ++result.yielded;
            }
          }
          if (generated != 0) {
            rate::AcceptNativeWorkerEvaluation(evaluation, feature, source, buffers[0], now_ns);
            result.exhausted_stays_retired = !rate::ConsumeNativeWorkerPresent(output, canonical, buffers[0], thread, now_ns);
          }
        });
        worker.join();
        return result;
      };
      const auto present = [&] {
        bool skip = false;
        return options::internal::HookedPresent(swapchain.Get(), 0, 0, skip);
      };

      sdk_result = S_OK;
      handled = true;
      {
        funnel_accounting_tests::Restore route_settings;
        route_settings.Atomic(&native::enabled);
        route_settings.Atomic(&native::hooks_enabled);
        route_settings.Atomic(&native::queue_tracking_active);
        route_settings.Atomic(&native::present_pre_fg);
        route_settings.Atomic(&native::present_guides);
        route_settings.Atomic(&native::stack_passes);
        route_settings.Atomic(&native::pass_stage[0]);
        route_settings.Atomic(&options::internal::decisions_ready);
        const auto output_key = reinterpret_cast<const void*>(local_key);
        Check(!native::present_streams.contains(output_key), "the worker test creates a fresh NR owner");
        route_settings.actions.emplace_back([output_key] { native::present_streams.erase(output_key); });
        native::enabled = true;
        native::hooks_enabled = true;
        native::queue_tracking_active = true;
        native::present_pre_fg = 1;
        native::present_guides = native::kPresentGuidesRequired;
        options::internal::decisions_ready = true;
        auto& owner = native::present_streams[output_key];
        owner.output = output;
        owner.device_identity = reinterpret_cast<const void*>(device);
        owner.native_output_identity = identity;
        owner.backbuffer_width = owner.backbuffer_height = 8;
        owner.backbuffer_format = desc.Format;
        owner.prefg_target_valid = true;
        auto private_backbuffer = gpu.Texture();
        const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(feature);
        {
          native::PresentStream single;
          single.output = output;
          single.native_fg_handle = handle;
          native::present_pre_fg = native::kPresentPreFgOff;
          native::stack_passes = 1;
          native::pass_stage[0] = 0;
          Check(!native::fg_service::OwnerRequested() && !native::YieldPresentToNativeFg(single),
                "the old per-Present option keeps single-pass NR on the output");
          native::stack_passes = 2;
          Check(native::fg_service::OwnerRequested(), "two Present passes move together to the native FG input");
          native::present_pre_fg = 1;
        }
        renodx::addons::dlss5::bridge::OwnedParameters parameters;
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, private_backbuffer.Get());
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, 1u);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, 1u);
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0u);

        Check(present() == S_OK, "the SDK has handled the registered physical output");
        const auto original_model_calls = model_calls;
        const auto original_deliveries = native::native_fg_submitted_frames.load();
        bool ticket_on_decline = false, no_failed_owner = false, only_sdk_owned = false;
        std::thread worker([&] {
          native::NativePreFgBindings bindings;
          bool replaced = false;
          {
            renodx::addons::dlss5::RuntimeLock lock(native::runtime_mutex);
            // The vendor still accepts FG with inputs that do not meet NR's
            // separate guide/recording contract.
            const auto* hudless = native::RunNativePreFg(gpu.list.Get(), &parameters, handle, &replaced, &bindings);
            ticket_on_decline = hudless == nullptr && !replaced && bindings.serial == 0
                && bindings.worker_evaluation.output == output;
          }
          const auto current = options::internal::CurrentNativeBackbuffer(swapchain.Get());
          const auto yield = [&] {
            return native::YieldPresentToNativeFg(owner,
                rate::ConsumeNativeWorkerPresent(output, canonical, current, GetCurrentThreadId(), rate::NowNs()));
          };
          native::RestoreNativePreFg(gpu.list.Get(), &parameters, nullptr, false, handle, false, &bindings);
          no_failed_owner = !yield();
          native::RestoreNativePreFg(gpu.list.Get(), &parameters, nullptr, true, handle, false, &bindings);
          only_sdk_owned = yield() && yield() && !yield();
          native::RestoreNativePreFg(gpu.list.Get(), &parameters, nullptr, true, handle, false, &bindings);
          only_sdk_owned = only_sdk_owned && !yield();
        });
        worker.join();
        Check(ticket_on_decline && no_failed_owner && only_sdk_owned && model_calls == original_model_calls
                  && native::native_fg_submitted_frames.load() == original_deliveries,
              "accepted 2x FG owns exactly two Presents without an NR receipt; replay cannot reopen its batch");
      }
      Check(present() == S_OK && run_worker(0).yielded == 0,
            "a handled SDK call cannot alone suppress arbitrary worker Presents");
      const auto batch = run_worker(3);
      Check(batch.yielded == 4 && !batch.wrong_thread && !batch.wrong_endpoint && !batch.unrelated_output
                && batch.exhausted_stays_retired,
            "the native FG worker yields exactly its declared four Presents; the fifth and other producers do not yield");
      Check(present() == S_OK && run_worker(3, true).yielded == 0,
            "the first worker Present must match the SDK's captured backbuffer before rotation");
      Check(present() == S_OK && run_worker(3, false, rate::Stream::STALE_NS + 1).yielded == 0,
            "a stale receipt cannot authorize an output batch");

      handled = false;
      Check(present() == S_OK && run_worker(3).yielded == 0 && native::TakeNativePassthrough(identity, nullptr),
            "SDK_FORWARD clears route admission and keeps its exact raw ticket");
      handled = true;
      Check(present() == S_OK, "native SDK can reacquire routing");
      sdk_result = E_FAIL;
      Check(present() == E_FAIL && run_worker(3).yielded == 0,
            "a failed SDK decision revokes the earlier pending route");

      const auto older = rate::BeginNativeOutputPresent(output);
      const auto newer = rate::BeginNativeOutputPresent(output);
      const auto sdk_tid = GetCurrentThreadId();
      rate::ObserveNativePresent(output, true, rate::NowNs(), false, newer.binding, {},
          {.call = newer.serial, .first_backbuffer = buffers[0], .sdk_thread = sdk_tid,
           .registered_scope = true, .physical_call = newer.physical_serial});
      rate::ObserveNativePresent(output, true, rate::NowNs(), true, older.binding, {},
          {.call = older.serial, .first_backbuffer = buffers[0], .sdk_thread = sdk_tid,
           .registered_scope = true, .physical_call = older.physical_serial});
      Check(run_worker(3).yielded == 0 && !rate::NativeSdkOwnsPhysicalPresent(output, canonical, buffers[0]),
            "a late older SDK completion cannot revive a newer FORWARD");

      sdk_result = S_OK;
      Check(present() == S_OK, "native SDK has pending output for the first evaluation");
      constexpr auto simulated_worker = std::numeric_limits<uint32_t>::max();
      const auto first_eval = rate::BeginNativeWorkerEvaluation(output, canonical, simulated_worker, 3, rate::NowNs());
      Check(first_eval.output == output && present() == S_OK, "a newer batch replaces the first during the old evaluation");
      rate::AcceptNativeWorkerEvaluation(first_eval, feature, ++worker_source, buffers[0], rate::NowNs());
      Check(!rate::ConsumeNativeWorkerPresent(output, canonical, buffers[0], simulated_worker, rate::NowNs())
                && run_worker(3).yielded == 4,
            "even a reused first backbuffer cannot let an earlier evaluation claim the current SDK batch");
      native::PresentStream older_worker;
      older_worker.output = output;
      Check(native::YieldPresentToNativeFg(older_worker, rate::NativeSdkOwnsPhysicalPresent(output, canonical, buffers[0]))
                && native::YieldPresentToNativeFg(older_worker, rate::NativeSdkOwnsPhysicalPresent(output, canonical, buffers[1]))
                && !rate::NativeSdkOwnsPhysicalPresent(output, canonical, other_key)
                && !rate::NativeSdkOwnsPhysicalPresent(independent, other_key, buffers[0]),
            "both SDK output turns skip final NR despite the superseded source ticket, only on the routed physical chain");
      handled = false;
      sdk_result = S_FALSE;
      Check(present() == S_FALSE && native::TakeNativePassthrough(identity, nullptr)
                && !rate::NativeSdkOwnsPhysicalPresent(output, canonical, buffers[0])
                && !native::YieldPresentToNativeFg(older_worker),
            "the first real SDK_FORWARD restores final NR even with a nonzero successful HRESULT");
      handled = true;
      Check(present() == S_FALSE && rate::NativeSdkOwnsPhysicalPresent(output, canonical, buffers[0]),
            "the SDK retakes physical output after forwarding without an NR receipt");
      {
        const auto sdk_request = [&](uint32_t frame, uint64_t pre_colour) {
          const options::internal::PresentDecisionScope request(swapchain.Get(), 0);
          const auto recorded = rate::RecordNativeColourRequest(output, request.binding_generation,
              request.present_call, frame, pre_colour);
          request.Publish(S_OK, true);
          return recorded;
        };
        Check(sdk_request(40, 1) && sdk_request(41, 2), "both outstanding completed SDK calls keep their requests");
        bool old_generated = true, old_base = true, raw_base = false;
        std::thread physical_worker([&] {
          old_generated = rate::ConsumeNativeBaseOnlySource(output, canonical, 40, true, 2);
          old_base = rate::ConsumeNativeBaseOnlySource(output, canonical, 40, false, 2);
          raw_base = rate::ConsumeNativeBaseOnlySource(output, canonical, 41, false, 2);
        });
        physical_worker.join();
        Check(!old_generated && !old_base && raw_base
                  && !rate::ConsumeNativeBaseOnlySource(output, canonical, 41, false, 2),
              "late insertion and its base cannot borrow the newer raw request; that base is served once");
        Check(sdk_request(42, 2) && !rate::ConsumeNativeBaseOnlySource(output, other_key, 42, false, 2)
                  && !rate::ConsumeNativeBaseOnlySource(output, canonical, 42, false, 3),
              "an unpresented insertion does not turn an already evaluated source back into raw");
        Check(sdk_request(43, 3) && !rate::ConsumeNativeBaseOnlySource(output, canonical, 43, true, 3)
                  && !rate::ConsumeNativeBaseOnlySource(output, canonical, 43, false, 3),
              "an actual generated sibling prevents final NR even if it did not record any upstream NR");
        Check(sdk_request(44, 3) && !sdk_request(44, 3)
                  && !rate::ConsumeNativeBaseOnlySource(output, canonical, 44, false, 3),
              "a repeated SDK frame token does not authorize either delivery");
        const bool old_chi_ready = options::internal::chi_delivery.ready.exchange(true);
        const auto colour_serial = [] { return options::internal::pre_colour_serial.load(); };
        renodx::addons::dlss5::bridge::OwnedParameters parameters;
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 1u);
        Check(sdk_request(45, colour_serial()), "record the SDK's paused source request");
        native::RunNativePreFg(nullptr, &parameters);
        Check(rate::ConsumeNativeBaseOnlySource(output, canonical, 45, false, colour_serial())
                  && !rate::ConsumeNativeBaseOnlySource(output, canonical, 45, false, colour_serial()),
              "the no-game-frame Evaluate leaves precisely one ordinary base colour turn");
        Check(sdk_request(46, colour_serial()), "record the next paused source request");
        native::RunNativePreFg(nullptr, &parameters);
        Check(!rate::ConsumeNativeBaseOnlySource(output, canonical, 46, true, colour_serial())
                  && !rate::ConsumeNativeBaseOnlySource(output, canonical, 46, false, colour_serial()),
              "a generated sibling still defeats a paused source's ordinary turn");
        parameters.Set(NVSDK_NGX_DLSSG_Parameter_NotRenderingGameFrames, 0u);
        Check(sdk_request(47, colour_serial()), "record the resumed game source request");
        native::RunNativePreFg(nullptr, &parameters);
        Check(!rate::ConsumeNativeBaseOnlySource(output, canonical, 47, false, colour_serial()),
              "potential upstream NR still blocks the ordinary turn when the game resumes");
        parameters.Reset();
        Check(sdk_request(48, colour_serial()), "record a request without a paused declaration");
        native::RunNativePreFg(nullptr, &parameters);
        Check(!rate::ConsumeNativeBaseOnlySource(output, canonical, 48, false, colour_serial()),
              "an unknown SDK frame declaration cannot pass as a paused source");
        options::internal::chi_delivery.ready.store(old_chi_ready);
        Check(sdk_request(49, colour_serial()), "observe the last request before SDK input retirement");
      }
      {
        const options::internal::PresentDecisionScope request(swapchain.Get(), 0);
        constexpr uint32_t viewport = 12345;
        rate::BindNativeOutput(output, viewport);
        rate::ReleaseNativeViewport(viewport);
        Check(rate::NativeBindingGeneration(output) != request.binding_generation
                  && !rate::ConsumeNativeBaseOnlySource(output, canonical, 49, false,
                      options::internal::pre_colour_serial.load()),
              "SDK teardown replaces its input binding and retires older colour requests");
        request.Publish(S_OK, false);
        Check(native::TakeNativePassthrough(identity, nullptr)
                  && !rate::NativeSdkOwnsPhysicalPresent(output, canonical, buffers[0]),
              "the native output grants the first raw Present even if input resources retire inside that call");
      }
      sdk_result = S_OK;

      // The SDK may present generated output before the application's
      // slHookPresent returns. The active SDK request alone is not a receipt.
      {
        const options::internal::PresentDecisionScope request(swapchain.Get(), 0);
        const auto worker_buffer = (request.sdk_back_buffer == buffers[0] ? buffers[1] : buffers[0]);
        Check(worker_buffer != request.sdk_back_buffer
                  && request.sdk_back_buffer == options::internal::CurrentNativeBackbuffer(swapchain.Get())
                  && !rate::NativeSdkOwnsPhysicalPresent(output, canonical, worker_buffer),
              "the first active WARP application call has no settled SDK output ownership");
        bool evaluated = false, renewed = false;
        uint32_t owned = 0, later_owned = 0;
        const auto before_source = ++worker_source;
        const auto after_source = ++worker_source;
        std::atomic_bool worker_done = false, sdk_returned = false;
        std::thread worker([&] {
          const auto thread = GetCurrentThreadId();
          const auto ticket = rate::BeginNativeWorkerEvaluation(output, canonical, thread, 3, rate::NowNs());
          const auto actual_cursor = options::internal::CurrentNativeBackbuffer(swapchain.Get());
          evaluated = ticket.entered_sdk_present && ticket.call == request.present_call && ticket.output == output
              && actual_cursor == request.sdk_back_buffer
              && !rate::ConsumeNativeWorkerPresent(output, canonical, worker_buffer, thread, rate::NowNs())
              && !rate::AcceptNativeWorkerEvaluation(ticket, feature, before_source, other_key, rate::NowNs())
              && rate::AcceptNativeWorkerEvaluation(ticket, feature, before_source, worker_buffer, rate::NowNs());
          std::thread physical_present([&] {
            for (uint32_t i = 0; i < 5; ++i) {
              if (rate::ConsumeNativeWorkerPresent(output, canonical, worker_buffer, GetCurrentThreadId(), rate::NowNs())) {
                ++owned;
              }
            }
          });
          physical_present.join();
          worker_done.store(true, std::memory_order_release);
          worker_done.notify_one();
          sdk_returned.wait(false, std::memory_order_acquire);
          const auto later = rate::BeginNativeWorkerEvaluation(output, canonical, thread, 3, rate::NowNs());
          renewed = !later.entered_sdk_present && later.call == ticket.call
              && !rate::AcceptNativeWorkerEvaluation(later, feature, before_source, worker_buffer, rate::NowNs())
              && rate::AcceptNativeWorkerEvaluation(later, feature, after_source, worker_buffer, rate::NowNs());
          for (uint32_t i = 0; i < 5; ++i) {
            if (rate::ConsumeNativeWorkerPresent(output, canonical, worker_buffer, thread, rate::NowNs())) ++later_owned;
          }
        });
        worker_done.wait(false, std::memory_order_acquire);
        request.Publish(S_OK, true);
        sdk_returned.store(true, std::memory_order_release);
        sdk_returned.notify_one();
        worker.join();
        Check(evaluated && owned == 4 && renewed && later_owned == 4,
              "the first accepted SDK input supplies a different Present thread before return, once per genuine source");
      }
      for (const HRESULT disposition : {S_OK, E_FAIL}) {
        const options::internal::PresentDecisionScope request(swapchain.Get(), 0);
        const auto candidate = rate::BeginNativeWorkerEvaluation(output, canonical, simulated_worker, 3, rate::NowNs());
        Check(candidate.entered_sdk_present && candidate.call == request.present_call,
              "an in-scope callback has a correlation candidate before true resolution");
        request.Publish(disposition, false);
        Check(!rate::AcceptNativeWorkerEvaluation(candidate, feature, ++worker_source, request.sdk_back_buffer, rate::NowNs())
                  && !rate::ConsumeNativeWorkerPresent(output, canonical, request.sdk_back_buffer, simulated_worker, rate::NowNs()),
              "real FORWARD and failed results retire the pending candidate without claiming raw output");
        if (SUCCEEDED(disposition)) {
          Check(native::TakeNativePassthrough(identity, nullptr), "real FORWARD still grants ordinary presentation");
        }
      }

      {
        Check(present() == S_OK, "the SDK settles another genuine routing decision");
        const auto prior = rate::BeginNativeWorkerEvaluation(output, canonical, simulated_worker, 3, rate::NowNs());
        const options::internal::PresentDecisionScope next(swapchain.Get(), 0);
        Check(prior.output == output && prior.call != next.present_call
                  && rate::AcceptNativeWorkerEvaluation(prior, feature, ++worker_source, buffers[0], rate::NowNs())
                  && rate::ConsumeNativeWorkerPresent(output, canonical, buffers[0], simulated_worker, rate::NowNs()),
              "a new request alone does not withdraw the prior real SDK outcome for a distinct worker source");
        next.Publish(S_OK, false);
        Check(!rate::ConsumeNativeWorkerPresent(output, canonical, buffers[1], simulated_worker, rate::NowNs())
                  && native::TakeNativePassthrough(identity, nullptr),
              "a genuine later FORWARD retires old worker routing and keeps the ordinary path");
      }

      // Returns can be out of entry order. Ambiguity cannot be cleared by
      // the most recent handler while an earlier SDK request is still live.
      {
        const auto begin = [&](uint32_t thread) { return rate::BeginNativeOutputPresent(output, thread, rate::NowNs()); };
        const auto resolve = [&](const auto& call, uint32_t thread) {
          rate::ObserveNativePresent(output, true, rate::NowNs(), true, call.binding, std::nullopt,
              {.call = call.serial, .first_backbuffer = buffers[0], .sdk_thread = thread, .registered_scope = true});
        };
        const auto elect = [&] {
          return rate::BeginNativeWorkerEvaluation(output, canonical, simulated_worker, 3, rate::NowNs());
        };
        const auto first = begin(sdk_tid);
        const auto second = begin(sdk_tid + 1);
        Check(!elect().output, "two concurrent SDK requests cannot select a worker");
        resolve(second, sdk_tid + 1);
        Check(!elect().output, "a newer HANDLED cannot revive a contender while the first SDK request is active");
        const auto third = begin(sdk_tid + 1);
        resolve(first, sdk_tid);
        Check(!elect().output, "remaining overlap keeps the newest request ambiguous");
        resolve(third, sdk_tid + 1);
        Check(!elect().output, "later settlement cannot make its preceding overlap unambiguous");
        const auto fresh = begin(sdk_tid);
        const auto ticket = elect();
        Check(ticket.entered_sdk_present && ticket.call == fresh.serial,
              "a fresh serial is available after overlapping requests all return");
        resolve(fresh, sdk_tid);

        const auto prior = elect();
        const auto first_overlapping = begin(sdk_tid);
        const auto later_overlapping = begin(sdk_tid + 1);
        rate::ObserveNativePresent(output, true, rate::NowNs(), false, first_overlapping.binding, std::nullopt,
            {.call = first_overlapping.serial, .first_backbuffer = buffers[0], .sdk_thread = sdk_tid,
             .registered_scope = true});
        Check(prior.output == output
                  && !rate::AcceptNativeWorkerEvaluation(prior, feature, ++worker_source, buffers[0], rate::NowNs()),
              "an older settled worker cannot settle inside the still ambiguous later SDK request");
        resolve(later_overlapping, sdk_tid + 1);
      }

      constexpr uint32_t cold_viewport = 78;
      const auto unbound = rate::BeginNativeOutputPresent(independent, sdk_tid, rate::NowNs());
      rate::BindNativeOutput(independent, cold_viewport);
      Check(!rate::BeginNativeWorkerEvaluation(independent, other_key, simulated_worker, 3, rate::NowNs()).output,
            "first viewport binding cannot inherit the previous generation's in-flight callback");
      rate::ObserveNativeOptions(cold_viewport, 1, 1, 4);
      const auto cold = rate::BeginNativeOutputPresent(independent, sdk_tid, rate::NowNs());
      rate::ObserveNativePresent(independent, true, rate::NowNs(), true, unbound.binding, std::nullopt,
          {.call = unbound.serial, .first_backbuffer = buffers[0], .sdk_thread = sdk_tid, .registered_scope = true});
      Check(rate::BeginNativeWorkerEvaluation(independent, other_key, simulated_worker, 3, rate::NowNs()).call == cold.serial,
            "a newly bound SDK callback is not made ambiguous by the first binding's outstanding request");
      rate::ObserveNativeOptions(cold_viewport, 1, 0, 1);
      rate::ObserveNativeOptions(cold_viewport, 1, 1, 4);
      const auto renewed = rate::BeginNativeOutputPresent(independent, sdk_tid, rate::NowNs());
      rate::ObserveNativePresent(independent, true, rate::NowNs(), true, cold.binding, std::nullopt,
          {.call = cold.serial, .first_backbuffer = buffers[0], .sdk_thread = sdk_tid, .registered_scope = true});
      const auto new_ticket = rate::BeginNativeWorkerEvaluation(independent, other_key, simulated_worker, 3, rate::NowNs());
      Check(cold.binding != renewed.binding && new_ticket.entered_sdk_present && new_ticket.call == renewed.serial,
            "late SDK results from an unrouted pre-Off binding do not make a renewed output perpetually ambiguous");
      rate::ObserveNativePresent(independent, true, rate::NowNs(), false, renewed.binding, std::nullopt,
          {.call = renewed.serial, .first_backbuffer = buffers[0], .sdk_thread = sdk_tid, .registered_scope = true});
      rate::ReleaseNativeViewport(cold_viewport);

      constexpr uint32_t viewport = 79;
      rate::BindNativeOutput(output, viewport);
      rate::ObserveNativeOptions(viewport, 1, 1, 4);
      sdk_result = S_OK;
      Check(present() == S_OK && run_worker(3).yielded == 4,
            "native option binding does not prevent a new accepted worker batch");
      Check(present() == S_OK, "a newer application batch is pending");
      rate::ObserveNativeOptions(viewport, 1, 1, 3);
      Check(run_worker(3).yielded == 0, "a mode or multiplier change withdraws the earlier admission");
      Check(present() == S_OK && run_worker(2).yielded == 3,
            "the next native Evaluate supplies the active batch length, not the old setting");
      rate::ObserveNativeOptions(viewport, 1, 0, 1);
      Check(present() == S_OK && run_worker(3).yielded == 0, "explicit Off does not admit additional worker batches");
      rate::RegisterPresentOutput(local_key, device, canonical, buffers);
      Check(run_worker(3).yielded == 0
                && !rate::ConsumeNativeWorkerPresent(rate::MatchNativeSwapchain(canonical), canonical, buffers[0],
                    GetCurrentThreadId(), rate::NowNs()),
            "swapchain re-registration cannot reuse a previous owner's SDK receipt");
      rate::ReleaseNativeViewport(viewport);
      rate::DestroyPresentOutput(local_key);
      rate::DestroyPresentOutput(other_key);
    }
    Check(native::native_fg_submitted_frames.load() == submitted,
          "SDK routing decisions are not GPU submissions or display completion");
    native::PresentStream owner, other;
    const auto* handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF017});
    native::fg_service::native_bindings[handle] = reinterpret_cast<uintptr_t>(&owner);
    native::native_fg_owner = handle;
    native::native_fg_owns.store(true);
    const auto history = native::history_reset_epoch.load();
    native::OnNativePresentPassthrough(&other);
    Check(native::native_fg_owns.load(), "another output cannot relinquish the active FG owner");
    native::OnNativePresentPassthrough(&owner);
    Check(!native::native_fg_owns.load() && native::native_fg_owner == nullptr
              && native::history_reset_epoch.load() == history,
          "matched pass-through relinquishes only its owner without global NR history reset");
    native::fg_service::native_bindings.erase(handle);
    {
      namespace rate = renodx::addons::dlss5::output_framerate;
      const auto device = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(gpu.device.Get()));
      const auto primary = reinterpret_cast<uintptr_t>(&owner);
      const auto secondary = reinterpret_cast<uintptr_t>(&other);
      auto primary_bb = gpu.Texture();
      auto secondary_bb = gpu.Texture();
      const std::array primary_buffers{reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(primary_bb.Get()))};
      const std::array secondary_buffers{reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(secondary_bb.Get()))};
      rate::RegisterPresentOutput(primary, device, primary, primary_buffers);
      rate::RegisterPresentOutput(secondary, device, secondary, secondary_buffers);
      auto& live = native::present_streams[&owner];
      auto& closing = native::present_streams[&other];
      live.output = rate::MatchPresentOutput(primary, primary_buffers[0]);
      closing.output = rate::MatchPresentOutput(secondary, secondary_buffers[0]);
      Check(live.output && closing.output && live.output != closing.output, "two independent Native outputs");
      Check(rate::FindPresentOutput(0, primary_buffers[0]) == live.output
                && rate::FindPresentOutput(0, secondary_buffers[0]) == closing.output,
            "the Evaluate lookup resolves both canonical D3D12 backbuffers to their own outputs");
      const auto* closing_handle = reinterpret_cast<const NVSDK_NGX_Handle*>(uintptr_t{0xF018});
      live.native_fg_handle = handle;
      closing.native_fg_handle = closing_handle;
      native::created_feature_ids[closing_handle] = NVSDK_NGX_Feature_FrameGeneration;
      native::fg_service::native_bindings[closing_handle] = reinterpret_cast<uintptr_t>(&closing);
      native::fg_service::streams[{true, reinterpret_cast<uintptr_t>(&closing)}].native_handle = closing_handle;
      auto& versions = native::native_tag_source::state.versions;
      versions.push_back({.frame = 1, .output = live.output});
      versions.push_back({.frame = 2, .output = closing.output});
      {
        funnel_accounting_tests::Restore hooks;
        hooks.Atomic(&native::enabled);
        hooks.Atomic(&native::hook_point);
        hooks.Atomic(&native::present_pre_fg);
        hooks.Atomic(&native::ngx_loader_published);
        hooks.Atomic(&native::last_present_steady_ns);
        hooks.Value(&native::ngx_slot_real[0]);
        hooks.Value(&options::internal::state.real);
        hooks.Atomic(&options::internal::options_changed);
        hooks.Atomic(&options::internal::decisions_ready);
        native::enabled = true;
        native::hook_point = native::kHookPresent;
        native::present_pre_fg = native::kPresentPreFgOff;
        native::last_present_steady_ns = native::SteadyNowNs();
        native::NgxLoaderSymbols loader;
        loader.nr_ready = loader.core_ready = true;
        native::ngx_loader_published = &loader;
        static std::function<NVSDK_NGX_Result()> return_native_evaluate;
        native::ngx_slot_real[0].evaluate = reinterpret_cast<void*>(+[](
            ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter*,
            PFN_NVSDK_NGX_ProgressCallback) -> NVSDK_NGX_Result {
          return return_native_evaluate ? return_native_evaluate() : NVSDK_NGX_Result_Success;
        });
        native::ngx_slot_real[0].evaluate_c = reinterpret_cast<void*>(+[](
            ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter*,
            PFN_NVSDK_NGX_ProgressCallback_C) -> NVSDK_NGX_Result { return NVSDK_NGX_Result_Success; });
        options::internal::state.real = +[](const sl::ViewportHandle&, const sl::DLSSGOptions&) { return sl::Result::eOk; };
        options::internal::options_changed = native::OnNativeFgOptions;
        options::internal::decisions_ready = false;
        rate::BindNativeOutput(live.output, 7);
        rate::BindNativeOutput(closing.output, 8);
        sl::DLSSGOptions on;
        on.mode = sl::DLSSGMode::eOn;
        sl::DLSSGOptions off;
        off.mode = sl::DLSSGMode::eOff;
        Check(options::internal::HookedSetOptions(sl::ViewportHandle{7}, on) == sl::Result::eOk
                  && rate::NativeMode(live.output) == 1u,
              "the real Options hook records On for output A");
        native::created_feature_ids[handle] = NVSDK_NGX_Feature_FrameGeneration;
        renodx::addons::dlss5::bridge::OwnedParameters input;
        input.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, primary_bb.Get());
        Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), handle, &input, nullptr))
                  && native::native_fg_owns.load() && native::native_fg_owner == handle
                  && rate::NativeFeatureOutput(reinterpret_cast<uintptr_t>(handle)) == live.output,
              "the C++ wrapper establishes A's actual Native owner");
        Check(options::internal::HookedSetOptions(sl::ViewportHandle{9}, off) == sl::Result::eOk
                  && rate::NativeMode(live.output) == 1u,
              "an unknown viewport preserves A's established options");
        native::native_fg_marker.store(primary_bb.Get());
        native::native_fg_result.store(fg::Result::SUBMITTED);
        native::native_fg_continuing_submission.store(true);
        native::present_pre_fg = 1;
        Check(options::internal::HookedSetOptions(sl::ViewportHandle{8}, off) == sl::Result::eOk
                  && rate::NativeMode(closing.output) == 0u && live.native_options_enabled == true,
              "the real Options hook applies Off solely to output B");
        const auto off_binding = rate::NativeBindingGeneration(closing.output);
        input.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, secondary_bb.Get());
        Check(NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureCSlot<0>(gpu.list.Get(), closing_handle, &input, nullptr))
                  && NVSDK_NGX_SUCCEED(native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), closing_handle, &input, nullptr))
                  && native::native_fg_owner == handle && closing.native_fg_handle == nullptr
                  && rate::NativeBindingGeneration(closing.output) == off_binding
                  && !rate::NativeFeatureOutput(reinterpret_cast<uintptr_t>(closing_handle))
                  && native::native_fg_marker.load() == primary_bb.Get()
                  && native::native_fg_result.load() == fg::Result::SUBMITTED
                  && native::native_fg_continuing_submission.load(),
              "both wrappers forward B during Options-only Off while preserving A's active submission");
        native::present_pre_fg = native::kPresentPreFgOff;
        constexpr uintptr_t replacement_feature = 0xF019;
        uint64_t replacement_generation = 0;
        return_native_evaluate = [&] {
          rate::ReleaseNativeFeature(reinterpret_cast<uintptr_t>(handle));
          rate::BindNativeFeatureOutput(live.output, replacement_feature);
          replacement_generation = rate::NativeBindingGeneration(live.output);
          return NVSDK_NGX_Result_Fail;
        };
        input.Set(NVSDK_NGX_DLSSG_Parameter_Backbuffer, primary_bb.Get());
        const auto late_result = native::HookedEvaluateFeatureSlot<0>(gpu.list.Get(), handle, &input, nullptr);
        return_native_evaluate = {};
        Check(NVSDK_NGX_FAILED(late_result) && replacement_generation != 0
                  && rate::NativeBindingGeneration(live.output) == replacement_generation
                  && rate::NativeFeatureOutput(replacement_feature) == live.output,
              "the old SDK failure cannot rebind a feature after the output switched its Native generation");
        native::created_feature_ids.erase(handle);
      }
      native::OnNativeFgFeatureReleased(closing_handle);
      Check(live.native_fg_handle == handle && closing.native_fg_handle == nullptr
                && versions.size() == 1 && versions.front().output == live.output,
            "secondary release retires its tag without revoking the live output");
      versions.push_back({.frame = 3, .output = closing.output});
      native::RetireNativePresentOwner(&closing);
      Check(live.native_fg_handle == handle && versions.size() == 1 && versions.front().output == live.output,
            "secondary output retirement preserves the other output's tag");
      native::RetireNativePresentOwner(&live);
      native::created_feature_ids.erase(closing_handle);
      native::present_streams.erase(&owner);
      native::present_streams.erase(&other);
      rate::DestroyPresentOutput(primary);
      rate::DestroyPresentOutput(secondary);
    }
    // Reproduce the installed combination: the actual provider owns its
    // Present callbacks but an external wrapper supplies its controls.
    expose_native_sdk_fixture = true;
    wrap_native_sdk_controls_fixture = true;
    const auto presented = options::internal::ResolveOptionsImage({
        .function = slGetPluginFunction("slDLSSGSetOptions"), .present = sdk_present, .present1 = sdk_present1});
    Check(presented.module.get() == GetModuleHandleW(nullptr) && presented.HasPresentPair()
              && presented.options == nullptr && presented.state == nullptr,
          "an exact SDK Present pair remains available despite wrapped SetOptions/GetState");
    options::ActiveOptions wrapped_delivery{.function = slGetPluginFunction("slDLSSGSetOptions"),
        .present = sdk_present, .present1 = sdk_present1};
    Check(options::internal::StateObservationEntry(presented, wrapped_delivery) == nullptr,
          "the gateway's wrapped state alone is not an active state interface");
    wrapped_delivery.state = sdk_state;
    Check(options::internal::StateObservationEntry(presented, wrapped_delivery) == nullptr,
          "a disagreement between the SDK gateway and public state lookup cannot select a wrapper");
    wrapped_delivery.state = slGetPluginFunction("slDLSSGGetState");
    Check(options::internal::StateObservationEntry(presented, wrapped_delivery) == wrapped_delivery.state,
          "matching active SDK entries authorize read-only wrapped state observation without wrapped controls");
    options::Configure(+[](bool) noexcept {});
    options::Poll(+[]() noexcept -> options::ActiveOptions { return {}; });
    using Hook = options::internal::FrameHook;
    constexpr auto required = Hook::CREATE_PROVIDER_SELECTED | Hook::PRESENT_ATTACHED | Hook::PRESENT1_ATTACHED;
    Check(options::ObservesPresentDecisions() && (options::FrameHookFacts() & required) == required
              && (options::FrameHookFacts() & Hook::OPTIONS_ATTACHED) == 0
              && options::internal::state.real == nullptr && options::internal::state.get_state == nullptr
              && options::internal::state.present_record.target == sdk_present
              && options::internal::state.present1_record.target == sdk_present1,
          "real Create attaches both native Present callbacks without touching the control wrapper");
    const auto installed_present = reinterpret_cast<options::internal::Present>(const_cast<void*>(sdk_present));
    bool installed_skip = false;
    Check(installed_present(swapchain.Get(), 0, 0, installed_skip) == S_OK && installed_skip,
          "the installed entry forwards to the actual SDK callback");
    std::cout << "NR_RELEASE_PARITY native-prefg-present-x2 native-output-isolation"
                 " off=other-options-unchanged release=other-owner-and-tag-preserved"
                 " unknown-viewport=established-options-preserved options-only-off=c-and-cpp-forwarded"
                 " retire=other-owner-and-tag-preserved handled-and-failed=terminal,no-forward\n";
    std::cout << "PASS native Present decisions: output/thread binding, one-time raw routing, preserved failures and no completion claims\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL native Present decisions: " << error.what() << '\n';
    return 1;
  }
}

#include "core_parameter_family_cases.hpp"

#include "original_warm_proxy_cases.hpp"
