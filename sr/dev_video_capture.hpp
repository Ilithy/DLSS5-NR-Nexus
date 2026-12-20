/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included by video_output.hpp inside dlssnr.hpp's internal namespace.
#if defined(NR_NEXUS_DEV_CONTROL)
namespace video_capture {

using Microsoft::WRL::ComPtr;

struct Status {
  uint64_t id = 0;
  const char* phase = "idle";
  const char* reason = "";
  std::filesystem::path directory;
};

struct Plane {
  ComPtr<ID3D12Resource> readback;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
  uint64_t row_bytes = 0;
};

struct Job {
  std::filesystem::path parent;
  const void* owner = nullptr;
  sr::Api api{};
  sr::video::Observation model;
  DXGI_COLOR_SPACE_TYPE color_space{};
  uint64_t generation = 0, attempt = 0;
  uint32_t slot = 0;
  std::array<Plane, 2> planes;
  bool recorded = false;
  ComPtr<ID3D12Fence> fence;
  uint64_t value = 0;
  const char* error = nullptr;

  ~Job() {
    // A failed queue signal or a timeout can leave live GPU operands with
    // no completion proof. A discarded list never owns those operands.
    if (recorded && (!fence || fence->GetCompletedValue() < value)) {
      for (auto& plane : planes) plane.readback.Detach();
    }
  }
};

inline std::mutex mutex;
inline std::condition_variable changed;
inline std::unique_ptr<Job> pending;
inline Status status;
inline std::atomic_bool watching{false};

inline Status Read() {
  std::scoped_lock lock(mutex);
  return status;
}

inline const char* StateName(sr::video::State state) noexcept {
  using sr::video::State;
  switch (state) {
    case State::NOT_ATTACHED: return "not_attached";
    case State::PREPARING: return "preparing";
    case State::ACTIVE: return "active";
    case State::UNAVAILABLE: return "unavailable";
    case State::UNSUPPORTED: return "unsupported";
    case State::FAILED: return "failed";
    case State::BUSY: return "busy";
    case State::OFF: return "off";
  }
  return "unknown";
}

inline void FinishLocked(const char* error) noexcept {
  pending->error = error;
  status.phase = "draining";
  watching.store(false, std::memory_order_release);
  changed.notify_one();
}

inline void Record(const void* owner, const temporal_backend::VideoFrameDx12& frame,
                   sr::Api api, const sr::video::Observation& model) noexcept {
  if (!watching.load(std::memory_order_acquire)) return;
  std::scoped_lock lock(mutex);
  if (!watching.load()) return;
  auto& job = *pending;
  if (job.owner != nullptr) {
    // A new recording supersedes an unaccepted nonblocking Present.
    if (job.owner == owner) FinishLocked("frame_superseded");
    return;
  }
  ComPtr<ID3D12Device> device;
  if (owner == nullptr || !frame.commands || !frame.input || !frame.output || frame.input == frame.output
      || FAILED(frame.commands->GetDevice(IID_PPV_ARGS(&device)))) return FinishLocked("invalid_source");
  const std::array images{frame.input, frame.output};
  D3D12_RESOURCE_BARRIER barriers[2]{};
  for (size_t i = 0; i < images.size(); ++i) {
    const auto desc = images[i]->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.DepthOrArraySize != 1
        || desc.SampleDesc.Count != 1 || desc.MipLevels != 1
        || (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM
            && desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM && desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)) {
      return FinishLocked("unsupported_layout");
    }
    auto& plane = job.planes[i];
    UINT rows = 0;
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &plane.layout, &rows, &plane.row_bytes, &bytes);
    if (rows != desc.Height || !bytes || bytes == UINT64_MAX
        || plane.row_bytes != desc.Width * screenshot::internal::DiagnosticPixelBytes(desc.Format)
        || !screenshot::internal::MakeReadbackBuffer(device.Get(), bytes, &plane.readback, false)) {
      return FinishLocked("readback_allocation_failed");
    }
    barriers[i] = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                   .Transition = {images[i], 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE}};
  }
  job.owner = owner;
  job.model = model;
  job.api = api;
  job.color_space = frame.color_space;
  job.generation = frame.buffer_generation;
  job.attempt = frame.application_attempt;
  job.slot = frame.slot;
  frame.commands->ResourceBarrier(2, barriers);
  for (size_t i = 0; i < images.size(); ++i) {
    const auto& plane = job.planes[i];
    const D3D12_TEXTURE_COPY_LOCATION dest{.pResource = plane.readback.Get(),
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = plane.layout};
    const D3D12_TEXTURE_COPY_LOCATION source{.pResource = images[i],
        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    frame.commands->CopyTextureRegion(&dest, 0, 0, 0, &source, nullptr);
    std::swap(barriers[i].Transition.StateBefore, barriers[i].Transition.StateAfter);
  }
  frame.commands->ResourceBarrier(2, barriers);
  job.recorded = true;
  status.phase = "recorded";
}

inline void Submitted(const void* owner, ID3D12Fence* fence, uint64_t value) noexcept {
  if (!watching.load(std::memory_order_acquire)) return;
  std::scoped_lock lock(mutex);
  if (!watching.load() || pending->owner != owner || pending->fence) return;
  if (!fence || !value || value == UINT64_MAX) {
    const bool discarded = !fence && value == 0;
    if (discarded) pending->recorded = false;
    return FinishLocked(discarded ? "list_discarded" : "signal_failed");
  }
  pending->fence = fence;
  pending->value = value;
  status.phase = "submitted";
}

inline void Presented(const void* owner, HRESULT result) noexcept {
  if (!watching.load(std::memory_order_acquire) || result == DXGI_ERROR_WAS_STILL_DRAWING) return;
  std::scoped_lock lock(mutex);
  if (watching.load() && pending->owner == owner && pending->fence) {
    FinishLocked(result == S_OK ? nullptr : "present_not_accepted");
  }
}

inline void Retire(const void* owner) noexcept {
  if (!watching.load(std::memory_order_acquire)) return;
  std::scoped_lock lock(mutex);
  if (watching.load() && pending->owner == owner) FinishLocked("owner_retired");
}

inline bool Save(const Job& job, uint64_t id, const std::filesystem::path& directory) {
  constexpr std::array names{"input", "output"};
  nlohmann::json meta{
      {"schema", "nr-nexus-video-pair-v1"}, {"capture_id", id},
      {"api", job.api == sr::Api::DX12 ? "DX12" : job.api == sr::Api::DX11 ? "DX11" : "Vulkan"},
      {"buffer_generation", job.generation}, {"application_attempt", job.attempt}, {"slot", job.slot},
      {"color_space", static_cast<uint32_t>(job.color_space)}, {"fence_value", job.value},
      {"gpu_completed", true}, {"present_result", S_OK},
      {"model", {{"state", StateName(job.model.state)}, {"level", job.model.level},
                 {"mode", static_cast<uint32_t>(job.model.mode)}, {"sdk_result", job.model.sdk_result},
                 {"nr_motion", job.model.nr_motion}, {"guide_width", job.model.guide_width},
                 {"guide_height", job.model.guide_height},
                 {"deferred_wait", job.model.flow_deferred},
                 {"nr_before", job.model.before}, {"nr_after", job.model.after}}}};
  const std::array files{directory / L"input.raw", directory / L"output.raw", directory / L"metadata.json"};
  uint64_t bytes = 0;
  for (size_t i = 0; i < names.size(); ++i) {
    const auto& plane = job.planes[i];
    const auto& shape = plane.layout.Footprint;
    bytes += shape.Height * plane.row_bytes;
    meta[names[i]] = {{"file", files[i].filename().string()}, {"width", shape.Width}, {"height", shape.Height},
                      {"format", static_cast<uint32_t>(shape.Format)}, {"row_bytes", plane.row_bytes}};
  }
  const auto json = meta.dump(2);
  std::error_code ec;
  std::filesystem::path parent;
  if (!screenshot::ResolveCaptureParent(job.parent, &parent) || parent != directory.parent_path()
      || std::filesystem::space(parent, ec).available < bytes + json.size() || ec
      || !std::filesystem::create_directory(directory, ec)) return false;
  bool complete = false;
  try {
    bool saved = true;
    for (size_t i = 0; i < job.planes.size() && saved; ++i) {
      const auto& plane = job.planes[i];
      saved = screenshot::internal::WriteRawReadback(files[i], plane.readback.Get(), plane.layout,
                                                     plane.layout.Footprint.Height, plane.row_bytes);
    }
    if (saved) {
      std::ofstream manifest(files.back(), std::ios::binary);
      manifest << json;
      manifest.close();
      complete = static_cast<bool>(manifest);
    }
  } catch (...) {
    complete = false;
  }
  if (!complete) {
    for (const auto& file : files) std::filesystem::remove(file, ec);
    std::filesystem::remove(directory, ec);
  }
  return complete;
}

inline void CALLBACK Worker(PTP_CALLBACK_INSTANCE instance, void* module) noexcept {
  FreeLibraryWhenCallbackReturns(instance, static_cast<HMODULE>(module));
  CallbackMayRunLong(instance);
  std::filesystem::path directory;
  const char* error = nullptr;
  try {
    auto& job = *pending;
    std::filesystem::path resolved;
    if (!screenshot::ResolveCaptureParent(job.parent, &resolved)) {
      error = "invalid_output_directory";
    } else {
      const auto deadline = GetTickCount64() + 30000;
      const auto expired = [&] {
        return screenshot::internal::shutdown_requested.load() || GetTickCount64() >= deadline;
      };
      {
        std::unique_lock lock(mutex);
        status.phase = "armed";
        watching.store(true, std::memory_order_release);
        while (watching.load() && !expired()) changed.wait_for(lock, std::chrono::milliseconds(100));
        if (watching.load()) FinishLocked("source_or_present_timeout");
        error = job.error;
      }
      if (job.fence) {
        auto completed = job.fence->GetCompletedValue();
        while (completed < job.value && !expired()) {
          Sleep(1);
          completed = job.fence->GetCompletedValue();
        }
        if (completed == UINT64_MAX) error = "device_removed";
        else if (completed < job.value) error = "gpu_timeout";
      }
      if (screenshot::internal::shutdown_requested.load()) error = "shutdown";
      if (!error) {
        directory = resolved / (L"nr-video-" + std::to_wstring(GetCurrentProcessId()) + L"-"
                                + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(status.id));
        if (!Save(job, status.id, directory)) error = "export_failed";
      }
    }
  } catch (...) {
    error = "capture_exception";
  }
  std::unique_ptr<Job> retired;
  {
    std::scoped_lock lock(mutex);
    watching.store(false, std::memory_order_release);
    retired = std::move(pending);
    status.phase = error ? "failed" : "saved";
    status.reason = error ? error : "";
    if (!error) status.directory = std::move(directory);
  }
}

inline const char* Start(std::filesystem::path parent) {
  if (!parent.is_absolute() || _wcsicmp(parent.root_name().c_str(), L"D:") != 0
      || parent.native().find(L'\0') != std::wstring::npos) return "invalid_output_directory";
  {
    std::scoped_lock lock(mutex);
    if (pending) return "capture_busy";
    if (screenshot::internal::shutdown_requested.load()) return "shutdown";
    pending = std::make_unique<Job>();
    pending->parent = std::move(parent);
    status = {.id = status.id + 1, .phase = "queued"};
  }
  HMODULE module = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Worker), &module)) {
    if (TrySubmitThreadpoolCallback(&Worker, module, nullptr)) return nullptr;
    FreeLibrary(module);
  }
  std::scoped_lock lock(mutex);
  pending.reset();
  status.phase = "failed";
  status.reason = "worker_unavailable";
  return status.reason;
}

}  // namespace video_capture
#endif
