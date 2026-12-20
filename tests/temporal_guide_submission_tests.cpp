/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <native_guide_read.hpp>
#include <temporal_client.hpp>
#include <temporal/nvof_stage.hpp>

#include "d3d12_test_gpu.hpp"

namespace {
namespace backend = renodx::addons::dlss5::temporal_backend;
using backend::client::GuideSubmission;
using d3d12_test::Check;
using Microsoft::WRL::ComPtr;

struct SignalFaultQueue final : ID3D12CommandQueue {
  ID3D12CommandQueue* real = nullptr;
  bool fail_signal = true;
  uint32_t executions = 0, waits = 0, signals = 0;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override { return real->QueryInterface(iid, out); }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDevice(REFIID iid, void** out) override { return real->GetDevice(iid, out); }
  void STDMETHODCALLTYPE UpdateTileMappings(ID3D12Resource*, UINT, const D3D12_TILED_RESOURCE_COORDINATE*,
      const D3D12_TILE_REGION_SIZE*, ID3D12Heap*, UINT, const D3D12_TILE_RANGE_FLAGS*, const UINT*,
      const UINT*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE CopyTileMappings(ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*,
      ID3D12Resource*, const D3D12_TILED_RESOURCE_COORDINATE*, const D3D12_TILE_REGION_SIZE*, D3D12_TILE_MAPPING_FLAGS) override {}
  void STDMETHODCALLTYPE ExecuteCommandLists(UINT count, ID3D12CommandList* const* lists) override {
    ++executions;
    real->ExecuteCommandLists(count, lists);
  }
  void STDMETHODCALLTYPE SetMarker(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE BeginEvent(UINT, const void*, UINT) override {}
  void STDMETHODCALLTYPE EndEvent() override {}
  HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* fence, UINT64 value) override {
    ++signals;
    return (fail_signal ? E_FAIL : real->Signal(fence, value));
  }
  HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* fence, UINT64 value) override {
    ++waits;
    return real->Wait(fence, value);
  }
  HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64*, UINT64*) override { return E_NOTIMPL; }
  D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override { return real->GetDesc(); }
};

struct Probe {
  std::array<ComPtr<ID3D12Resource>, 3> outputs;
  backend::SubmittedDx12 first_commit, last_commit;
  unsigned commits = 0, discards = 0;
  unsigned shared_records = 0, inference_submissions = 0;
  bool depth_prepared = false;
};

Probe* probe = nullptr;
unsigned context_destroys = 0;

void Wait(const GuideSubmission::ReadPoint& point) {
  auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Check(event != nullptr, "fence event");
  const auto registration = point.fence->SetEventOnCompletion(point.value, event);
  const auto waited = (SUCCEEDED(registration) ? WaitForSingleObject(event, 5000) : WAIT_FAILED);
  CloseHandle(event);
  Check(waited == WAIT_OBJECT_0 && point.fence->GetCompletedValue() != UINT64_MAX, "healthy queue retirement");
}

void CheckDeferredNvof(d3d12_test::Gpu& gpu) {
  using backend::MotionSourceDx12;
  using backend::Result;
  SignalFaultQueue queue;
  queue.real = gpu.queue.Get();
  queue.fail_signal = false;
  struct Fixture {
    backend::dx12::NvofMotionStage flow;
    ComPtr<ID3D12Fence> vectors;
    ComPtr<ID3D12Resource> motion;
    unsigned stages = 0, records = 0, commits = 0, discards = 0;
    bool fallback = false;
  } fixture;
  fixture.flow.upload_queue = &queue;
  fixture.motion = gpu.Texture(32, 32, DXGI_FORMAT_R16G16_FLOAT);
  auto color = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto other = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  ComPtr<ID3D12Fence> writer;
  Check(SUCCEEDED(gpu.device->CreateFence(1, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&writer)))
        && SUCCEEDED(gpu.device->CreateFence(1, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fixture.vectors))),
        "independent snapshot and vector fences");
  GuideSubmission submission;
  backend::client::Delivery delivery;
  auto context = std::make_shared<backend::client::Dx12Context>(
      gpu.device.Get(), 32, 32, DXGI_FORMAT_R8G8B8A8_UNORM, backend::Shader{});
  context->module = std::make_shared<backend::client::Module>();
  context->native = &fixture;
  delivery.context = context;
  auto& module = *context->module;
  module.destroy = +[](void*) noexcept {};
  module.commit = +[](void* raw, const backend::SubmittedDx12*) noexcept { ++static_cast<Fixture*>(raw)->commits; };
  module.discard_nvof = +[](void* raw, const backend::FrameDx12* frame) noexcept {
    auto& state = *static_cast<Fixture*>(raw);
    ++state.discards;
    state.flow.Discard(*frame);
  };
  module.release_completed_nvof_sources = +[](void* raw) noexcept {
    static_cast<Fixture*>(raw)->flow.ReleaseCompletedSources();
  };
  module.record_shared_guides = +[](void* raw, const backend::FrameDx12* frame, backend::AmdFlowRefinement,
      backend::OutputDx12* output, MotionSourceDx12* origin, backend::AmdFlowReceiptDx12*,
      backend::StandaloneDepthPrefixDx12*, backend::DepthPolicy) noexcept {
    auto& state = *static_cast<Fixture*>(raw);
    ++state.records;
    auto& product = state.flow.products[frame->slot];
    const bool staged = product.Matches(*frame) && !state.fallback;
    if (staged && !state.flow.OrderVectors(product)) return Result::FAILED;
    *origin = staged ? MotionSourceDx12::NV_ESTIMATED : MotionSourceDx12::AMD_ESTIMATED;
    *output = {.result = Result::READY, .motion = state.motion.Get(), .source_generation = frame->source_generation,
               .source_sequence = frame->source_sequence, .motion_ready = true};
    return Result::READY;
  };
  backend::FrameDx12 frame{.color = color.Get(), .source_generation = 3, .source_sequence = 1};
  constexpr auto policy = backend::DepthPolicy::FIXED_PLANE;
  const auto serial = [&] {
    return submission.Submit(&queue, frame, {}, &delivery, nullptr, 0, nullptr, {}, nullptr, nullptr,
                             {}, nullptr, nullptr, false, false, policy);
  };
  const backend::NvofOptionDx12 options{.shader = {.data = &fixture, .size = 1}};
  const auto stage = [&] {
    return submission.TryStage(&queue, frame, {}, &delivery, writer.Get(), 1, options, {}, policy);
  };
  Check(!stage() && serial(), "a new producer starts on the ordinary path");
  Wait({delivery.fence, delivery.value});
  Check(submission.RetireVideoSourceForResize() && queue.signals == 1, "ordinary guides add no resize marker");
  ++frame.source_sequence;
  Check(!stage(), "an older companion keeps immediate staging");
  module.stage_nvof_deferred = +[](void* raw, const backend::StageNvofDx12* request, const backend::NvofTuningDx12*,
      const backend::AnalysisExtent*, backend::NvofOutcomeDx12* result, backend::NvofSettingsReceiptDx12* settings,
      backend::DeviceIdentityDx12) noexcept {
    auto& state = *static_cast<Fixture*>(raw);
    ++state.stages;
    const auto& source = *request->source;
    if (FAILED(request->queue->Wait(request->source_fence, request->source_value))) return result->result = Result::FAILED;
    state.flow.products[source.slot] = {.receipt = {.fence = state.vectors.Get(), .value = 1}, .result = Result::READY,
        .generation = source.source_generation, .sequence = source.source_sequence,
        .application_color = source.color, .copied = true, .pending_wait = true};
    settings->initialized_grid = 4;
    return result->result = Result::READY;
  };
  frame.native_depth = other.Get();
  Check(!stage(), "native depth cannot be delayed past its original borrow");
  frame.native_depth = nullptr;
  Check(stage() && stage() && !serial() && fixture.stages == 1 && fixture.records == 1 && queue.waits == 1
        && !delivery.HasGuides(3, 2), "snapshot is ordered once without a vector wait or premature publication");
  Check(submission.Staged(gpu.queue.Get(), color.Get(), 3, 2, writer.Get(), 1)
        && !submission.Staged(&queue, other.Get(), 3, 2, writer.Get(), 1)
        && !submission.Staged(&queue, color.Get(), 4, 2, writer.Get(), 1)
        && !submission.Staged(&queue, color.Get(), 3, 3, writer.Get(), 1)
        && !submission.Staged(&queue, color.Get(), 3, 2, fixture.vectors.Get(), 1)
        && !submission.Staged(&queue, color.Get(), 3, 2, writer.Get(), 2), "match the exact queue, source and writer");
  auto moved = std::move(submission);
  Check(!submission.SubmitStaged(&delivery) && moved.SubmitStaged(&delivery) && !moved.SubmitStaged(&delivery)
        && queue.waits == 2 && fixture.stages == 1 && fixture.commits == 2 && fixture.discards == 0
        && delivery.HasGuides(3, 2) && delivery.motion_source == MotionSourceDx12::NV_ESTIMATED
        && delivery.nvof_settings.initialized_grid == 4, "one vector wait and one delivery survive ownership transfer");
  Check(moved.RetireVideoSourceForResize() && queue.signals == 2 && delivery.fence->GetCompletedValue() >= delivery.value,
        "a submitted delayed source reuses its existing guide tail");
  submission = std::move(moved);
  ++frame.source_sequence;
  Check(stage(), "stage a frame before a resize");
  ComPtr<ID3D12Fence> gate;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))
        && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fixture.flow.upload_fence))),
        "independent upload gate");
  auto& upload = fixture.flow.conversions[0];
  upload.source = color;
  upload.value = 1;
  const auto blocked = gpu.queue->Wait(gate.Get(), 1);
  const auto uploaded = gpu.queue->Signal(fixture.flow.upload_fence.Get(), 1);
  submission.CancelStaged();
  submission.ReleaseCompletedSourceColors(delivery);
  const bool retained = upload.source && fixture.flow.upload_fence->GetCompletedValue() == 0;
  queue.fail_signal = true;
  const bool rejected = !submission.RetireVideoSourceForResize();
  queue.fail_signal = false;
  Check(SUCCEEDED(gate->Signal(1)) && SUCCEEDED(blocked) && SUCCEEDED(uploaded) && retained && rejected,
        "polling and a failed tail signal preserve the outstanding upload read");
  Check(submission.RetireVideoSourceForResize() && fixture.flow.upload_fence->GetCompletedValue() == 1
        && queue.signals == 4 && submission.submitted == delivery.value, "resize drains only the cancelled snapshot");
  submission.ReleaseCompletedSourceColors(delivery);
  Check(!upload.source && !submission.SubmitStaged(&delivery) && fixture.discards == 1
        && submission.RetireVideoSourceForResize() && queue.signals == 4, "one cancellation and no repeated resize wait");
  Check(stage(), "stage the next frame before a failed tail signal");
  queue.fail_signal = true;
  const bool published = submission.SubmitStaged(&delivery);
  queue.fail_signal = false;
  Check(!published && !delivery.HasGuides(3, 3) && fixture.discards == 1 && fixture.commits == 2,
        "an executed vector read cannot be cancelled on Signal failure");
  Check(submission.RetireVideoSourceForResize() && fixture.commits == 3 && fixture.discards == 1,
        "the recovered tail commits the exact vector read");
  ++frame.source_sequence;
  delivery.context = context;
  Check(serial(), "prime the next source after the failed delivery");
  Wait({delivery.fence, delivery.value});
  ++frame.source_sequence;
  const auto executions = queue.executions;
  fixture.fallback = true;
  Check(stage() && !submission.SubmitStaged(&delivery) && queue.executions == executions && fixture.discards == 2,
        "a missing staged product must not execute a fallback read of post-effects colour");
  auto& slot = *submission.slots[submission.next_guide_slot];
  Check(slot.commands != nullptr, "a rejected model result keeps a healthy closed list");
  auto* allocator = slot.allocator.Get();
  slot.commands.Reset();
  delivery.context = context;
  ++frame.source_sequence;
  Check(serial() && slot.commands && slot.allocator.Get() == allocator, "recreate only the discarded guide list");
  Wait({delivery.fence, delivery.value});
  Check(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&upload.allocator)))
        && upload.Open(gpu.device.Get()) && upload.Close(), "open and close a fresh conversion list");
  allocator = upload.allocator.Get();
  upload.commands.Reset();
  Check(upload.Open(gpu.device.Get()) && upload.Close() && upload.allocator.Get() == allocator,
        "recreate only the discarded conversion list");
  std::cout << "PASS WARP+MOCK deferred NVOF snapshot identity, ordering, cancellation and recovery\n";
}

void CheckCompletedSourceRetirement() {
  d3d12_test::Gpu gpu;
  CheckDeferredNvof(gpu);
  auto done_color = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto pending_color = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto depth_color = gpu.Texture(32, 32, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto protected_motion = gpu.Texture(32, 32, DXGI_FORMAT_R16G16_FLOAT);
  ComPtr<ID3D12Fence> direct, compute, upload;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&direct)))
        && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&compute)))
        && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&upload))), "real fence setup");
  backend::dx12::NvofMotionStage nvof;
  nvof.upload_fence = upload;
  nvof.conversions[0].source = done_color;
  nvof.conversions[0].value = 1;
  nvof.conversions[1].source = pending_color;
  nvof.conversions[1].value = 2;
  auto context = std::make_shared<backend::client::Dx12Context>(gpu.device.Get(),32,32,
      DXGI_FORMAT_R8G8B8A8_UNORM,backend::Shader{});
  context->module=std::make_shared<backend::client::Module>();
  context->module->destroy=+[](void*) noexcept {};
  context->module->release_completed_nvof_sources=+[](void* pointer) noexcept {
    static_cast<backend::dx12::NvofMotionStage*>(pointer)->ReleaseCompletedSources();
  };
  context->native=&nvof;
  backend::client::Delivery delivery;
  delivery.context=context;
  GuideSubmission submission;
  submission.device=gpu.device;
  submission.queue=gpu.queue;
  submission.fence=direct;
  submission.submitted=submission.signaled=2;
  for (unsigned i=0;i<3;++i) submission.slots[i]=std::make_unique<GuideSubmission::Slot>();
  auto& submitted=*submission.slots[0];
  auto& pending=*submission.slots[1];
  auto& split=*submission.slots[2];
  submitted.inputs[0]=done_color;
  submitted.inputs[1]=protected_motion;
  submitted.fence_value=1;
  pending.inputs[0]=pending_color;
  pending.fence_value=2;
  split.inputs[0]=depth_color;
  split.fence_value=1;
  split.depth_done={.fence=compute,.value=1};
  Check(SUCCEEDED(direct->Signal(1)) && SUCCEEDED(upload->Signal(1)),"complete only first DIRECT and upload dependency");
  submission.ReleaseCompletedSourceColors(delivery);
  Check(submitted.inputs[0]==nullptr && nvof.conversions[0].source==nullptr,
       "without DLAA, release completed guide and upload source");
  Check(pending.inputs[0]!=nullptr && nvof.conversions[1].source!=nullptr
        && split.inputs[0]!=nullptr && submitted.inputs[1]==protected_motion && delivery.context==context,
        "unfinished DIRECT, upload, split-depth or non-colour owner stays intact");
  ComPtr<ID3D12Fence> removed_depth;
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&removed_depth)))
        && SUCCEEDED(removed_depth->Signal(UINT64_MAX))
        && removed_depth->GetCompletedValue()==UINT64_MAX, "represent the documented fence removal sentinel");
  split.depth_done={.fence=removed_depth,.value=1};
  submission.ReleaseCompletedSourceColors(delivery);
  const bool retained_through_removed_fence = split.inputs[0]!=nullptr;
  split.depth_done={.fence=compute,.value=1};
  if (!retained_through_removed_fence) split.inputs[0]=depth_color;
  Check(SUCCEEDED(direct->Signal(2)) && SUCCEEDED(upload->Signal(2)) && SUCCEEDED(compute->Signal(1)),
       "complete the remaining actual fence versions");
  submission.ReleaseCompletedSourceColors(delivery);
  Check(retained_through_removed_fence, "depth removal sentinel cannot authorize source color release");
  Check(pending.inputs[0]==nullptr && split.inputs[0]==nullptr && nvof.conversions[1].source==nullptr
        && submitted.inputs[1]==protected_motion,"release only after real fence completion");
  std::cout << "Resize reference retirement passed: actual DIRECT / split and NVOF fences; no DLAA; non-colour preserved\n";
}

}  // namespace

int wmain(int argc, wchar_t** argv) try {
  using namespace renodx::addons::dlss5::native_guide_queue;
  GuideReadPacket frontend_packet;
  frontend_packet.frontend = 7;
  frontend_packet.buffer_generation = 3;
  Check(!frontend_packet.HasCurrentFrontend(), "unregistered guide frontend cannot publish a reader");
  auto frontend_lease = std::make_shared<GuideFrontend>(7, 3);
  frontend_packet.frontend_owner = frontend_lease;
  Check(frontend_packet.HasCurrentFrontend(), "guide submission accepts the current independent frontend generation");
  frontend_packet.buffer_generation = 2;
  Check(!frontend_packet.HasCurrentFrontend(), "old packet does not belong to the current buffer generation");
  frontend_packet.buffer_generation = 3;
  frontend_lease->current.store(false);
  Check(!frontend_packet.HasCurrentFrontend(), "frontend retired while a packet still exists");
  frontend_lease = std::make_shared<GuideFrontend>(7, 3);
  Check(!frontend_packet.HasCurrentFrontend(), "recycled handle and generation cannot revive an old packet");
  if (argc != 1 && (argc != 4 || std::wstring_view(argv[1]) != L"--resolved-depth")) {
    std::cerr << "usage: temporal_guide_submission_tests [--resolved-depth <companion.dll> <guides.cso>]\n";
    return 2;
  }
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "Guide submission fixture mode: DEV\n";
#else
  std::cout << "Guide submission fixture mode: ordinary\n";
#endif
  ComPtr<ID3D12Debug> debug;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
    debug->EnableDebugLayer();
  }
  if (argc == 1) CheckCompletedSourceRetirement();
  if (argc == 4) {
    d3d12_test::Gpu gpu;
    std::ifstream shader_file(std::filesystem::path(argv[3]), std::ios::binary);
    const std::vector<uint8_t> shader((std::istreambuf_iterator<char>(shader_file)), {});
    Check(!shader.empty(), "read production guide shader");
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> module(
        LoadLibraryExW(argv[2], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS),
        &FreeLibrary);
    Check(module != nullptr, "load production temporal companion");
    const auto create = reinterpret_cast<backend::CreateDx12Fn>(GetProcAddress(module.get(), "NexusTemporalCreateDx12"));
    const auto destroy = reinterpret_cast<backend::DestroyDx12Fn>(GetProcAddress(module.get(), "NexusTemporalDestroyDx12"));
    const auto legacy = reinterpret_cast<backend::RecordSharedGuidesDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalRecordSharedGuidesDx12"));
    const auto resolved = reinterpret_cast<backend::RecordSharedGuidesDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalRecordResolvedGuidesDx12"));
    const auto coverage = reinterpret_cast<backend::ReadDepthCoverageDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalReadDepthCoverageDx12"));
    Check(create && destroy && legacy && resolved && coverage, "require legacy and resolved companion exports");

    constexpr uint32_t WIDTH = 256, HEIGHT = 128, LEFT = 3, TOP = 5, ROI_WIDTH = 222, ROI_HEIGHT = 111;
    constexpr auto FORMAT = DXGI_FORMAT_R8G8B8A8_UNORM;
    const backend::CreateDx12 create_info{.device = gpu.device.Get(), .width = WIDTH, .height = HEIGHT,
        .analysis_width = WIDTH, .analysis_height = HEIGHT, .format = FORMAT,
        .guides_shader = {.data = shader.data(), .size = shader.size()}};
    void* raw = nullptr;
    Check(create(&create_info, &raw) == backend::Result::READY && raw != nullptr, "create guide context without a model");
    const std::unique_ptr<void, backend::DestroyDx12Fn> context(raw, destroy);
    auto color = gpu.Texture(WIDTH, HEIGHT, FORMAT);
    auto motion = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R16G16_FLOAT);
    gpu.Write(color.Get(), 0x7f);
    gpu.Write(motion.Get(), 0);
    gpu.Transition(motion.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Submit();

    using backend::DepthPolicy;
    using backend::DepthCoverage;
    backend::FrameDx12 frame{.commands = gpu.list.Get(), .color = color.Get(),
        .source_generation = 1, .native_motion = motion.Get(), .visible_x = LEFT, .visible_y = TOP,
        .visible_width = ROI_WIDTH, .visible_height = ROI_HEIGHT};
    for (const auto [record, policy] : {std::pair{legacy, DepthPolicy::INTERMITTENT},
             std::pair{resolved, DepthPolicy::INTERMITTENT}, std::pair{resolved, DepthPolicy::EVERY_FRAME},
             std::pair{resolved, DepthPolicy::FIXED_PLANE}}) {
      ++frame.source_sequence;
      backend::OutputDx12 delivered;
      backend::MotionSourceDx12 origin;
      backend::AmdFlowReceiptDx12 receipt{};
      backend::StandaloneDepthPrefixDx12 prefix{.owner = gpu.queue.Get()};
      const auto result = record(context.get(), &frame, backend::AmdFlowRefinement::STANDARD,
                                 &delivered, &origin, &receipt, &prefix, policy);
      Check(result == backend::Result::READY || result == backend::Result::WARMING, "record guides on WARP");
      if (record == legacy) {
        Check(!delivered.depth_ready, "legacy missing depth stays unavailable");
        gpu.Submit();
        continue;
      }
      Check(delivered.motion_ready && origin == backend::MotionSourceDx12::NATIVE,
            "missing modeled depth preserves native motion");
      Check(delivered.depth_ready && delivered.depth != nullptr, "resolved depth is available to the ordered reader");
      const auto desc = delivered.depth->GetDesc();
      Check(desc.Format == DXGI_FORMAT_R16_FLOAT && desc.Width == WIDTH && desc.Height == HEIGHT,
            "resolved depth format and extent match the producer contract");
      const auto transfer = gpu.CreateTextureTransfer(delivered.depth);
      // Model an ordered first reader by recording its copy on the producer list.
      gpu.Transition(delivered.depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      gpu.RecordTextureReadback(delivered.depth, transfer);
      gpu.Transition(delivered.depth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      gpu.Submit();
      Check(coverage(context.get(), &delivered, gpu.fence.Get(), gpu.serial) == DepthCoverage::UNAVAILABLE,
            "raw coverage stays unavailable for a plane without a depth candidate");
      const auto pixels = gpu.ReadTexture(transfer);
      for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
          const bool inside = x >= LEFT && x < LEFT + ROI_WIDTH && y >= TOP && y < TOP + ROI_HEIGHT;
          Check(pixels[(y * WIDTH + x) * 2] == 0 && pixels[(y * WIDTH + x) * 2 + 1] == (inside ? 0x38 : 0),
                "ordered depth read sees R16 0.5 throughout the ROI and zero outside");
        }
      }
    }
    std::cout << "PASS WARP resolved depth on model warmup and fixed depth, with legacy missing depth unchanged\n";

    const auto create_native = reinterpret_cast<backend::CreateDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalCreateNativeGuidesDx12"));
    const auto record_native = reinterpret_cast<backend::RecordWithMotionSourceDx12Fn>(
        GetProcAddress(module.get(), "NexusTemporalRecordNativeGuidesDx12"));
    Check(create_native && record_native, "require native-only companion exports");
    auto native_info = create_info;
    native_info.normalize_native_depth = true;
    void* native_raw = nullptr;
    Check(create_native(&native_info, &native_raw) == backend::Result::READY && native_raw != nullptr,
          "create native guide adaptation context");
    const std::unique_ptr<void, backend::DestroyDx12Fn> native_context(native_raw, destroy);
    auto native_motion = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
    auto native_depth = gpu.Texture(WIDTH, HEIGHT, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST);
    const std::vector<std::array<float, 2>> native_vectors(WIDTH * HEIGHT, std::array{0.5f, -0.5f});
    const std::vector<float> native_depth_values(WIDTH * HEIGHT, 0.25f);
    auto motion_upload = gpu.CreateTextureTransfer(native_motion.Get());
    auto depth_upload = gpu.CreateTextureTransfer(native_depth.Get());
    gpu.UploadTexture(native_motion.Get(), motion_upload, reinterpret_cast<const uint8_t*>(native_vectors.data()),
                      native_vectors.size() * sizeof(native_vectors.front()), WIDTH * sizeof(native_vectors.front()));
    gpu.UploadTexture(native_depth.Get(), depth_upload, reinterpret_cast<const uint8_t*>(native_depth_values.data()),
                      native_depth_values.size() * sizeof(float), WIDTH * sizeof(float));
    gpu.Transition(native_motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Transition(native_depth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gpu.Submit();

    backend::FrameDx12 native_frame{.commands = gpu.list.Get(), .color = color.Get(), .source_generation = 2,
        .motion_to_uv_x = 0.5f, .native_depth_inverted = false, .want_estimated_depth = true};
    for (const auto [has_motion, has_depth] : {std::pair{false, true}, std::pair{true, false}, std::pair{true, true}}) {
      ++native_frame.source_sequence;
      native_frame.native_motion = (has_motion ? native_motion.Get() : nullptr);
      native_frame.native_depth = (has_depth ? native_depth.Get() : nullptr);
      backend::OutputDx12 delivered;
      backend::MotionSourceDx12 origin;
      const auto result = record_native(native_context.get(), &native_frame, &delivered, &origin);
      Check(result == (has_motion ? backend::Result::READY : backend::Result::WARMING)
                && delivered.dispatched_sources == 0,
            "native recording adapts available inputs without estimator dispatch");
      Check(delivered.motion_ready == has_motion && (delivered.motion != nullptr) == has_motion
                && origin == (has_motion ? backend::MotionSourceDx12::NATIVE : backend::MotionSourceDx12::UNAVAILABLE),
            "native-only motion preserves provenance or remains unavailable");
      Check(delivered.depth_ready == has_depth && (delivered.depth != nullptr) == has_depth,
            "native-only depth remains independently available");

      const auto read = [&](ID3D12Resource* field, DXGI_FORMAT format) {
        Check(field->GetDesc().Format == format, "native guide has the required output format");
        auto transfer = gpu.CreateTextureTransfer(field);
        gpu.Transition(field, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.RecordTextureReadback(field, transfer);
        gpu.Transition(field, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        return transfer;
      };
      const auto adapted_motion = (has_motion ? std::optional{read(delivered.motion, DXGI_FORMAT_R16G16_FLOAT)} : std::nullopt);
      const auto adapted_depth = (has_depth ? std::optional{read(delivered.depth, DXGI_FORMAT_R16_FLOAT)} : std::nullopt);
      gpu.Submit();
      if (adapted_motion) {
        const auto pixels = gpu.ReadTexture(*adapted_motion);
        for (size_t i = 0; i < pixels.size(); i += 4) {
          Check(pixels[i] == 0 && pixels[i + 1] == 0x34 && pixels[i + 2] == 0 && pixels[i + 3] == 0xb8,
                "ordered motion read sees scaled half-float UV displacement");
        }
      }
      if (adapted_depth) {
        const auto pixels = gpu.ReadTexture(*adapted_depth);
        for (size_t i = 0; i < pixels.size(); i += 2) {
          Check(pixels[i] == 0 && pixels[i + 1] == 0x3a, "ordered depth read sees inverted half-float native depth");
        }
      }
    }
    std::cout << "PASS WARP native-only capture adaptation for D only, M only and both\n";
  }
  d3d12_test::Gpu gpu;
  Probe observation{.outputs = {gpu.Texture(8, 8, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_COPY_DEST),
                              gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST),
                              gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, D3D12_RESOURCE_STATE_COPY_DEST)}};
  probe = &observation;
  auto module = std::make_shared<backend::client::Module>();
  module->create = +[](const backend::CreateDx12*, void** output) noexcept {
    *output = probe;
    return backend::Result::READY;
  };
  module->destroy = +[](void*) noexcept { ++context_destroys; };
  module->record = +[](void* context, const backend::FrameDx12* frame, backend::OutputDx12* output) noexcept {
    const auto& state = *static_cast<Probe*>(context);
    const std::array inputs{frame->color, frame->native_motion, frame->native_depth};
    for (size_t i = 0; i < inputs.size(); ++i) {
      frame->commands->CopyResource(state.outputs[i].Get(), inputs[i]);
    }
    *output = {.result = backend::Result::READY, .source_generation = frame->source_generation,
               .source_sequence = frame->source_sequence};
    return output->result;
  };
  module->commit = +[](void* context, const backend::SubmittedDx12* point) noexcept {
    auto& state = *static_cast<Probe*>(context);
    state.last_commit = *point;
    if (++state.commits == 1) {
      state.first_commit = *point;
    }
  };
  module->discard_camera = +[](void* context, const backend::FrameDx12*) noexcept { ++static_cast<Probe*>(context)->discards; };
  backend::client::modules.current = std::move(module);

  SignalFaultQueue queue;
  queue.real = gpu.queue.Get();
  ComPtr<ID3D12CommandQueue> compute;
  SignalFaultQueue depth_queue;
  ComPtr<ID3D12CommandAllocator> depth_allocator;
  ComPtr<ID3D12GraphicsCommandList> depth_commands;
  GuideSubmission submission;
  backend::client::Delivery delivery;
  struct Gate {
    ComPtr<ID3D12Fence> fence;
    SignalFaultQueue* queue;
    GuideSubmission::ReadPoint* retired_point = nullptr;
    ~Gate() {
      queue->fail_signal = false;
      if (fence != nullptr) fence->Signal(1);
      if (retired_point != nullptr && *retired_point) {
        GuideSubmission::CollectRetired();
        try { Wait(*retired_point); } catch (...) {}
        GuideSubmission::CollectRetired();
      }
    }
  } gate{gpu.fence, &queue}, depth_gate{{}, &depth_queue};
  const auto color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
  const auto copy_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
  auto color = gpu.Texture(8, 8, color_format, copy_state);
  auto motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, copy_state);
  auto depth = gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, copy_state);
  const auto later_color = gpu.Texture(8, 8, color_format, copy_state);
  const auto later_motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, copy_state);
  const auto later_depth = gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, copy_state);
  backend::FrameDx12 frame{.color = color.Get(), .color_state = copy_state, .source_generation = 7,
                           .source_sequence = 1, .native_motion = motion.Get(), .native_depth = depth.Get()};
  GuideSubmission::ReadPoint point;
  const backend::Shader camera{};
  const auto submit = [&](ID3D12CommandQueue* owner) {
    return submission.Submit(owner, frame, {}, &delivery, gate.fence.Get(), 1, nullptr, {}, &camera,
                             nullptr, {}, nullptr, &point);
  };
  Check(!submit(&queue) && point && point.value == 1 && queue.executions == 1 && observation.commits == 0
            && !delivery.HasGuides(7, 1), "failed Signal reports the actual Execute without publishing guides");
  const auto first = point;
  auto* slot = submission.slots[0].get();
  Check(slot != nullptr && slot->inputs[0].Get() == color.Get() && slot->inputs[1].Get() == motion.Get()
            && slot->inputs[2].Get() == depth.Get() && slot->input_fence.Get() == gate.fence.Get(),
        "submission holds exact raw resources and inbound fence");
  color.Reset();
  motion.Reset();
  depth.Reset();
  frame.color = later_color.Get();
  frame.native_motion = later_motion.Get();
  frame.native_depth = later_depth.Get();
  frame.source_sequence = 2;
  Check(!submit(&queue) && !point && queue.executions == 1, "unsealed tail blocks new Execute and clears old receipt");
  point = first;
  Check(!submit(gpu.queue.Get()) && !point && submission.queue.Get() == &queue,
        "another queue cannot retire the outstanding reader");
  submission.WaitForRetirement();
  Check(first.fence->GetCompletedValue() == 0 && slot->inputs[0] != nullptr && observation.discards == 0,
        "retirement skips an unsignaled value and keeps its actual references");

  queue.fail_signal = false;
  submission.RetireCompleted(&delivery);
  Check(observation.commits == 1 && observation.first_commit.fence == first.fence.Get()
            && observation.first_commit.value == first.value && observation.first_commit.source_sequence == 1
            && observation.first_commit.slot == 0 && first.fence->GetCompletedValue() == 0 && slot->input_fence != nullptr,
        "same queue tail attaches the exact backend commit and keeps the slot until completion");
  for (; frame.source_sequence <= backend::RING_SIZE; ++frame.source_sequence) {
    Check(submit(&queue) && point && point.value == frame.source_sequence, "other slots fill behind the real queue wait");
  }
  Check(!submit(&queue) && !point && queue.executions == backend::RING_SIZE,
        "ring never reuses the recovered first slot before its queue point completes");
  Check(SUCCEEDED(gate.fence->Signal(1)), "release real GPU work");
  Wait({.fence = first.fence, .value = backend::RING_SIZE});

  constexpr auto compute_type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
  const D3D12_COMMAND_QUEUE_DESC depth_desc{.Type = compute_type};
  Check(SUCCEEDED(gpu.device->CreateCommandQueue(&depth_desc, IID_PPV_ARGS(&compute))), "WARP depth queue");
  depth_queue.real = compute.Get();
  Check(SUCCEEDED(gpu.device->CreateCommandAllocator(compute_type, IID_PPV_ARGS(&depth_allocator))),
        "depth read allocator");
  Check(SUCCEEDED(gpu.device->CreateCommandList(0, compute_type, depth_allocator.Get(), nullptr,
                                               IID_PPV_ARGS(&depth_commands))),
        "depth read commands");
  depth_commands->CopyResource(observation.outputs[0].Get(), slot->inputs[0].Get());
  Check(SUCCEEDED(depth_commands->Close()), "close depth read");
  ComPtr<ID3D12Fence> packed_input;
  GuideSubmission::ReadPoint depth_read{.value = first.value};
  Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&packed_input)))
            && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&depth_gate.fence)))
            && SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&depth_read.fence))),
        "depth input, gate and completion fences");
  Check(SUCCEEDED(queue.Signal(packed_input.Get(), depth_read.value))
            && SUCCEEDED(depth_queue.Wait(packed_input.Get(), depth_read.value))
            && SUCCEEDED(depth_queue.Wait(depth_gate.fence.Get(), 1)),
        "compute queue waits for the packed input and test gate");
  slot->depth_input_fence = packed_input;
  slot->in_flight_depth_queue = &depth_queue;
  slot->depth_done = depth_read;
  slot->depth_unfenced = true;
  auto* packed_input_identity = packed_input.Get();
  packed_input.Reset();
  ID3D12CommandList* depth_lists[]{depth_commands.Get()};
  depth_queue.ExecuteCommandLists(1, depth_lists);

  Check(!slot->SealDepth() && !slot->DepthRetired(), "failed depth Signal leaves the compute read unfenced");
  submission.RetireCompleted(&delivery);
  Check(!submit(&queue) && !point && queue.executions == backend::RING_SIZE && slot->depth_unfenced
            && slot->depth_input_fence.Get() == packed_input_identity && slot->inputs[0] != nullptr,
        "completed DIRECT work cannot retire or reuse a slot with an unfenced compute read");

  depth_queue.fail_signal = false;
  submission.RetireCompleted(&delivery);
  Check(!submit(&queue) && !point && queue.executions == backend::RING_SIZE && !slot->depth_unfenced
            && !slot->DepthRetired() && slot->depth_input_fence.Get() == packed_input_identity
            && slot->inputs[0] != nullptr,
        "a successful depth Signal still holds the slot and packed input until compute completion");

  Check(SUCCEEDED(depth_gate.fence->Signal(1)), "release the compute read");
  Wait(depth_read);
  Check(slot->DepthRetired(), "compute completion retires the depth read");
  submission.RetireCompleted(&delivery);
  Check(slot->inputs[0] == nullptr && slot->inputs[1] == nullptr && slot->inputs[2] == nullptr
            && slot->input_fence == nullptr && slot->source == nullptr && observation.discards == 0
            && !slot->depth_done && slot->depth_input_fence == nullptr && slot->in_flight_depth_queue == nullptr,
        "both queues completing releases the first slot and its depth input without a fake discard");
  Check(submit(&queue) && point && point.value == backend::RING_SIZE + 1 && submission.slots[0].get() == slot,
        "ring reuses the exact retired slot");
  Wait(point);

  for (const bool reset_owner : {false, true}) {
    GuideSubmission::ReadPoint detached_point;
    std::weak_ptr<backend::client::Dx12Context> detached_source;
    Gate detached_gate{{}, &queue, &detached_point};
    Check(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&detached_gate.fence))), "detached input gate");
    const auto commits = observation.commits;
    const uint64_t source_sequence = (reset_owner ? 42 : 41);
    queue.fail_signal = true;
    {
      backend::client::Delivery abandoned_delivery;
      GuideSubmission abandoned;
      auto abandoned_color = gpu.Texture(8, 8, color_format, copy_state);
      auto abandoned_motion = gpu.Texture(8, 8, DXGI_FORMAT_R16G16_FLOAT, copy_state);
      auto abandoned_depth = gpu.Texture(8, 8, DXGI_FORMAT_R16_FLOAT, copy_state);
      const backend::FrameDx12 abandoned_frame{.color = abandoned_color.Get(), .color_state = copy_state, .source_generation = 8,
          .source_sequence = source_sequence, .native_motion = abandoned_motion.Get(), .native_depth = abandoned_depth.Get()};
      Check(!abandoned.Submit(&queue, abandoned_frame, {}, &abandoned_delivery, detached_gate.fence.Get(), 1,
                nullptr, {}, &camera, nullptr, {}, nullptr, &detached_point) && detached_point,
            "retirement case starts from an actual Execute with no Signal");
      const auto* active_slot = abandoned.slots[0].get();
      detached_source = active_slot->source;
      if (reset_owner) {
        GuideSubmission moved(std::move(abandoned));
        Check(abandoned.queue == nullptr && abandoned.submitted == 0 && moved.fence.Get() == detached_point.fence.Get()
                  && moved.slots[0].get() == active_slot,
              "move construction transfers the exact in-flight slot and empties the source");
        abandoned = std::move(moved);
        Check(moved.queue == nullptr && moved.submitted == 0 && abandoned.slots[0].get() == active_slot,
              "move assignment restores ownership of the same in-flight slot");
        abandoned = {};
        Check(abandoned.queue == nullptr && abandoned.submitted == 0 && !detached_source.expired(),
              "assigning an empty owner retires the previous in-flight slot");
      }
    }
    GuideSubmission::CollectRetired();
    Check(!detached_source.expired() && detached_point.fence->GetCompletedValue() == 0 && observation.commits == commits,
          "retirement transfers the unfenced producer to a retryable owner");
    queue.fail_signal = false;
    GuideSubmission::CollectRetired();
    Check(!detached_source.expired() && detached_point.fence->GetCompletedValue() == 0
              && observation.commits == commits + 1 && observation.last_commit.fence == detached_point.fence.Get()
              && observation.last_commit.value == detached_point.value && observation.last_commit.source_generation == 8
              && observation.last_commit.source_sequence == source_sequence,
          "retired producer retries its exact queue point and holds resources until real completion");
    Check(SUCCEEDED(detached_gate.fence->Signal(1)), "unblock the retired owner's GPU work");
    Wait(detached_point);
    ++frame.source_sequence;
    Check(submit(&queue) && detached_source.expired(), "a later Submit collects the completed retired owner");
    Wait(point);
  }
  {
    using backend::DepthPolicy;
    auto shared_module = backend::client::modules.current;
    shared_module->record_shared_guides = +[](void* context, const backend::FrameDx12* source,
        backend::AmdFlowRefinement, backend::OutputDx12* output, backend::MotionSourceDx12* origin,
        backend::AmdFlowReceiptDx12*, backend::StandaloneDepthPrefixDx12* prefix, DepthPolicy policy) noexcept {
      auto& state = *static_cast<Probe*>(context);
      ++state.shared_records;
      state.depth_prepared = prefix != nullptr && prefix->owner != nullptr
          && policy == DepthPolicy::EVERY_FRAME && source->want_estimated_depth && source->native_depth == nullptr;
      *origin = backend::MotionSourceDx12::AMD_ESTIMATED;
      *output = {.result = backend::Result::READY, .motion = state.outputs[1].Get(), .depth = state.outputs[2].Get(),
          .source_generation = source->source_generation, .source_sequence = source->source_sequence, .motion_ready = true,
          .depth_ready = source->native_depth != nullptr || (source->want_estimated_depth && policy == DepthPolicy::FIXED_PLANE)};
      return output->result;
    };
    shared_module->enable_standalone_estimate = +[](void*, ID3D12CommandQueue*) noexcept {};
    shared_module->enqueue_standalone_estimate = +[](void* context, const backend::FrameDx12*,
        backend::StandaloneEstimatedGuidesDx12* output) noexcept {
      auto& state = *static_cast<Probe*>(context);
      if (!state.depth_prepared) return false;
      ++state.inference_submissions;
      state.depth_prepared = false;
      *output = {.depth = state.outputs[2].Get()};
      return true;
    };
    GuideSubmission shared_submission;
    backend::client::Delivery shared_delivery;
    backend::FrameDx12 source{.color = later_color.Get(), .color_state = copy_state,
        .source_generation = 10, .source_sequence = 1};
    const auto submit_shared = [&](DepthPolicy policy, uint64_t write = 1) {
      return shared_submission.Submit(&queue, source, {}, &shared_delivery, gate.fence.Get(), write,
                                      nullptr, {}, nullptr, nullptr, {}, nullptr, nullptr, false, false, policy);
    };
    Check(submit_shared(DepthPolicy::FIXED_PLANE) && shared_delivery.guides.depth_ready
            && shared_delivery.depth_policy == DepthPolicy::FIXED_PLANE
            && observation.inference_submissions == 0, "fixed depth publishes without inference");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});
    Check(submit_shared(DepthPolicy::EVERY_FRAME) && shared_delivery.depth_policy == DepthPolicy::FIXED_PLANE
            && observation.shared_records == 1, "a second reader keeps the source's selected policy");
    Check(SUCCEEDED(gate.fence->Signal(2)), "mark the rewritten source");
    Check(submit_shared(DepthPolicy::EVERY_FRAME, 2) && shared_delivery.guides.depth_ready
            && shared_delivery.depth_policy == DepthPolicy::EVERY_FRAME
            && observation.shared_records == 2 && observation.inference_submissions == 1,
          "a rewritten source gets exactly one current-depth submission");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});
    ++source.source_sequence;
    source.native_depth = later_depth.Get();
    Check(submit_shared(DepthPolicy::EVERY_FRAME, 2) && shared_delivery.native_depth && shared_delivery.guides.depth_ready
            && observation.shared_records == 3 && observation.inference_submissions == 1, "native depth skips inference");
    Wait({.fence = shared_delivery.fence, .value = shared_delivery.value});

    ++source.source_sequence;
    source.native_depth = nullptr;
    queue.fail_signal = true;
    Check(!submit_shared(DepthPolicy::EVERY_FRAME, 2) && observation.inference_submissions == 2,
          "an executed source with a missing Signal publishes no guides");
    queue.fail_signal = false;
    auto moved_submission = std::move(shared_submission);
    shared_submission = std::move(moved_submission);
    Check(!submit_shared(DepthPolicy::EVERY_FRAME, 2) && observation.shared_records == 4
            && observation.inference_submissions == 2, "the same source never retries model execution");
    std::cout << "PASS shared depth selection, native priority and one submission per source version\n";
  }
  ComPtr<ID3D12InfoQueue> info;
  if (debug != nullptr && SUCCEEDED(gpu.device.As(&info))) {
    D3D12_MESSAGE_SEVERITY severities[]{D3D12_MESSAGE_SEVERITY_CORRUPTION, D3D12_MESSAGE_SEVERITY_ERROR};
    D3D12_INFO_QUEUE_FILTER filter{.AllowList = {.NumSeverities = 2, .pSeverityList = severities}};
    Check(SUCCEEDED(info->AddRetrievalFilterEntries(&filter)) && info->GetNumStoredMessagesAllowedByRetrievalFilter() == 0,
          "D3D12 debug layer reports no resource lifetime errors");
  }
  submission = {};
  delivery = {};
  const auto destroys = context_destroys;
  auto normal_context = std::make_shared<backend::client::Dx12Context>(gpu.device.Get(), 8, 8, color_format, camera);
  Check(normal_context->native == &observation, "normal release uses the mock native context");
  normal_context.reset();
  Check(context_destroys == destroys + 1, "normal release destroys the mock native context exactly once");

  auto terminating_context = std::make_shared<backend::client::Dx12Context>(gpu.device.Get(), 8, 8, color_format, camera);
  Check(terminating_context->native == &observation, "termination release uses the mock native context");
  const std::weak_ptr<backend::client::Dx12Context> terminating_context_lifetime = terminating_context;
  // Run last because marking process termination is irreversible.
  backend::client::BeginProcessTermination();
  terminating_context.reset();
  Check(terminating_context_lifetime.expired() && context_destroys == destroys + 1,
        "last context release during process termination skips the mock destroy callback");

  std::cout << "PASS WARP+MOCK GuideSubmission Signal failure, split depth retirement, ring reuse, "
               "retirement after destruction or move reset, "
               "and context release during process termination\n";
  return 0;
} catch (const std::exception& failure) {
  std::cerr << failure.what() << '\n';
  return 1;
}
