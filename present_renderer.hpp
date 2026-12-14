/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once
// Included in dlss5::internal after the native recording and texture helpers.
inline bool InstallPresentSourceHooks(ID3D12GraphicsCommandList* list);
inline bool RendererWritesCovered(ID3D12GraphicsCommandList* list);
namespace native_renderer_hook {
inline bool InstallList(ID3D12GraphicsCommandList* list);
}
namespace native_renderer {

// Cache only the measured color relationship. Frames and images always
// require a fresh submitted pair and an exact SDK consumer.
struct Graph {
  native_hdr_pair::Display display, blend;
  uint64_t sample = 0;
  uint32_t width = 0, height = 0;
  DXGI_FORMAT layer = DXGI_FORMAT_UNKNOWN;

  bool operator==(const Graph&) const = default;
};

struct Snapshot {
  Microsoft::WRL::ComPtr<ID3D12Resource> scene, ui;
  std::shared_ptr<submission::RecordingStatus> producer;
  const void* device = nullptr;
  Graph graph;
  native_hdr_pair::Profile profile;
  Image hudless = 0;
  Image backbuffer = 0;
  std::atomic_bool current = false;
};

inline std::mutex pool_mutex;
// The graphics producer can get ahead of three SDK consumers. Allocate
// one more producer slot only if all four images are still in use after
// the normal nonblocking retirement pass.
inline std::array<std::shared_ptr<Snapshot>, 5> pool;
inline std::shared_ptr<Snapshot> published;
inline bool claimed = false;
inline std::atomic<Image> watched_h = 0, watched_b = 0;
inline constexpr auto kSnapshotState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

inline void Revoke(Image image) {
  if (image == 0 || (image != watched_h.load(std::memory_order_acquire) && image != watched_b.load(std::memory_order_acquire))) return;
  std::lock_guard lock(pool_mutex);
  if (published && (published->hudless == image || published->backbuffer == image)) {
    published->current = false;
    published.reset();
    watched_h = watched_b = 0;
  }
}

inline std::shared_ptr<Snapshot> Acquire(ID3D12Device* device, const Plane& source) {
  const auto identity = renodx::utils::directx::NativeIdentity(device);
  const auto available = [](bool allow_growth = false) -> std::shared_ptr<Snapshot> {
    std::lock_guard lock(pool_mutex);
    for (auto& slot : pool) {
      if (!slot) {
        if (&slot == &pool.back() && !allow_growth) break;
        slot = std::make_shared<Snapshot>();
      }
      if (slot.use_count() != 1 || !submission::ResourceReleasable(slot->scene.Get())
          || !submission::ResourceReleasable(slot->ui.Get())) continue;
      return slot;
    }
    return {};
  };
  auto selected = available();
  if (!selected) {
    if (!HoldingRuntimeLock()) {
      RuntimeTryLock lock(runtime_mutex);
      if (lock.owns_lock()) PruneCompletedSubmissionUses();
    }
    selected = available(true);
  }
  if (!selected) return {};
  auto& slot = *selected;
  slot.current = false;
  slot.producer.reset();
  slot.graph = {};
  slot.profile = {};
  if (slot.device != identity || !slot.scene || slot.scene->GetDesc().Width != source.width
      || slot.scene->GetDesc().Height != source.height) {
    slot.scene.Reset();
    slot.ui.Reset();
    slot.device = identity;
  }
  if (!slot.scene && !CreateScratchTexture(device, source.width, source.height, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_NONE, kSnapshotState, slot.scene.GetAddressOf(), L"" NR_NEXUS_NAME " HDR scene")) return {};
  return selected;
}

struct Binding {
  SIZE_T cpu = 0;
  View view;

  [[nodiscard]] bool Unchanged(const Device& owner) const {
    const auto at = owner.descriptors.find(cpu);
    return view.version && at != owner.descriptors.end() && view.version == at->second.version;
  }
};

struct LocalState {
  ID3D12Resource* texture = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
};

struct List {
  std::pair<uint64_t, uint64_t> copy_recording;
  std::shared_ptr<Device> owner;
  Pipeline pipeline;
  ID3D12RootSignature* root = nullptr;
  native_renderer_root::Layout layout;
  std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 64> tables{};
  uint64_t heap_gpu = 0;
  SIZE_T heap_cpu = 0;
  UINT heap_count = 0, stride = 0;
  std::vector<uint64_t> constants;
  Plane render_target;
  UINT rtv_stride = 0;
  std::array<Image, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> attachments{};

  void WriteAttachments() {
    for (auto image : attachments) {
      if (image) Write(image);
    }
  }
  D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
  D3D12_VIEWPORT viewport{};
  D3D12_RECT scissor{};
  bool single_viewport = false, single_scissor = false;
  std::unordered_map<Image, LocalState> transitions;
  std::vector<Image> writes;
  native_hdr_pair::Sample sample;
  Binding sample_input;
  native_hdr_pair::Sample before_h;
  Binding before_h_input;
  size_t prefix = 0;
  native_hdr_pair::Frame frame;
  std::array<Binding, 4> inputs;
  std::shared_ptr<Snapshot> snapshot;
  bool unknown_prefix = false;

  void Constants(UINT parameter, UINT offset, std::span<const uint32_t> data) {
    if (parameter >= 64 || !(layout.constant_mask & (uint64_t{1} << parameter)) || offset >= 64) return;
    // Do not interpret any register as a color setting. Compare the raw
    // words at both draws, including partial and out-of-order updates.
    for (uint32_t i = 0; i < data.size() && offset + i < 64; ++i) {
      const auto index = static_cast<uint64_t>(parameter * 64 + offset + i) << 32;
      auto pos = std::ranges::lower_bound(constants, index);
      if (pos == constants.end() || (*pos >> 32) != (index >> 32))
        constants.insert(pos, index | data[i]);
      else
        *pos = index | data[i];
    }
  }

  [[nodiscard]] native_hdr_pair::Display Transform() const {
    return {pipeline.identity, reinterpret_cast<uintptr_t>(root), constants};
  }

  [[nodiscard]] Binding Input(size_t index) const {
    const auto& texture = pipeline.textures[index];
    return Read(layout.Find(texture.space, texture.reg));
  }

  [[nodiscard]] Binding Read(const native_renderer_root::TextureSlot& slot) const {
    if (!slot.known || slot.parameter >= tables.size() || heap_gpu == 0 || !heap_cpu || !stride) return {};
    const auto table = tables[slot.parameter].ptr;
    if (table < heap_gpu || (table - heap_gpu) % stride) return {};
    const auto offset = (table - heap_gpu) / stride + slot.table_offset;
    if (offset >= heap_count) return {};
    const SIZE_T cpu = heap_cpu + offset * stride;
    return {cpu, ReadView(owner.get(), cpu)};
  }

  void RecordWrite(Image image) {
    if (!image) return;
    Revoke(image);
    if (writes.empty() || writes.back() != image) writes.push_back(image);
    sample.Write(image);
  }

  void Write(Image image) {
    RecordWrite(image);
    frame.Write(image);
    if (!frame.intermediate) snapshot.reset();
  }

  void Unknown() {
    sample = {};
    frame = {};
    snapshot.reset();
    transitions.clear();
    unknown_prefix = true;
  }

  bool Capture(ID3D12GraphicsCommandList* list, const Plane& src, ID3D12Resource* destination) const {
    const auto at = transitions.find(src.image);
    if (at == transitions.end()) return false;
    const auto [texture, state] = at->second;
    constexpr auto allowed = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | kSnapshotState
                             | D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    if ((state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) == 0 || (state & ~allowed) != 0) return false;
    // The borrowed pointer came from this recording's barrier, never from a
    // descriptor cache. Restore both states without disturbing graphics binds.
    const InjectedCommandScope scope;
    submission::TrackUse(list, destination);
    Transition(list, texture, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(list, destination, kSnapshotState, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyResource(destination, texture);
    Transition(list, destination, D3D12_RESOURCE_STATE_COPY_DEST, kSnapshotState);
    Transition(list, texture, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
    return true;
  }
};

// D3D12 serializes recording on each list, but different lists are routinely
// recorded concurrently. Only reset and destruction change the map.
inline std::shared_mutex list_mutex;
inline std::unordered_map<ID3D12CommandList*, List> lists;

inline void OnReset(ID3D12GraphicsCommandList* list, ID3D12PipelineState* initial) {
  if (!list || !has_renderer.load(std::memory_order_acquire)) return;
  // Even an inactive producer must forget the previous recording when
  // the application recycles its list. Retire its resources separately.
  {
    std::unique_lock lock(list_mutex);
    lists.erase(list);
  }
  const auto type = list->GetType();
  if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COPY
      && type != D3D12_COMMAND_LIST_TYPE_COMPUTE) return;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
  auto owner = FindDevice(device.Get());
  if (!owner || (!owner->requested.load(std::memory_order_acquire) && !watched_h.load(std::memory_order_acquire))) return;
  // The SDK can run on a different queue. Observe the actual graphics list
  // without changing which list supplies the original compute-state hooks.
  auto** table = *reinterpret_cast<void***>(list);
  auto** observed = owner->graphics_table.load(std::memory_order_acquire);
  if (!observed) {
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || !RendererWritesCovered(list) || !native_renderer_hook::InstallList(list)
        || !InstallPresentSourceHooks(list)) return;
    owner->graphics_table.store(table, std::memory_order_release);
  } else if (type == D3D12_COMMAND_LIST_TYPE_DIRECT && observed != table) {
    return;
  }
  std::unique_lock lock(list_mutex);
  if (!has_renderer.load(std::memory_order_acquire)
      || (!owner->requested.load(std::memory_order_acquire) && !watched_h.load(std::memory_order_acquire))) return;
  lists[list] = {.owner = std::move(owner), .pipeline = BoundPipeline(initial), .stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV), .rtv_stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)};
}

template <class Handler>
inline bool OnList(ID3D12GraphicsCommandList* list, Handler&& update) {
  if (!has_renderer.load(std::memory_order_relaxed)) return false;
  std::shared_lock lock(list_mutex);
  const auto it = lists.find(list);
  if (it == lists.end()) return false;
  update(&it->second);
  return true;
}

inline void OnPipeline(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso) {
  OnList(list, [&](List* state) { state->pipeline = BoundPipeline(pso); });
}

inline void OnRoot(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root) {
  OnList(list, [&](List* state) {
    if (state->root == root) return;
    state->root = root;
    state->layout = native_renderer_root::ActualBinding(root);
    state->constants.clear();
    state->tables = {};
  });
}

inline void OnHeaps(ID3D12GraphicsCommandList* list, UINT count, ID3D12DescriptorHeap* const* heaps) {
  OnList(list, [&](List* state) {
    uint64_t gpu = 0;
    SIZE_T cpu = 0;
    UINT slots = 0;
    for (UINT i = 0; heaps && i < count; ++i) {
      auto* actual = heaps[i];
      if (!actual) continue;
      renodx::utils::directx::NativeFromReShadeProxy(&actual);
      const auto desc = actual->GetDesc();
      if (desc.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) continue;
      gpu = actual->GetGPUDescriptorHandleForHeapStart().ptr;
      cpu = actual->GetCPUDescriptorHandleForHeapStart().ptr;
      slots = desc.NumDescriptors;
      break;
    }
    if (state->heap_gpu != gpu || state->heap_cpu != cpu) state->tables = {};
    state->heap_gpu = gpu;
    state->heap_cpu = cpu;
    state->heap_count = slots;
  });
}

inline void BindColors(ID3D12GraphicsCommandList* list, UINT count, const D3D12_CPU_DESCRIPTOR_HANDLE* descriptors,
                       bool contiguous) {
  OnList(list, [&](List* state) {
    state->render_target = {};
    state->attachments = {};
    if (!descriptors || count > state->attachments.size()) return;
    for (UINT i = 0; i < count; ++i) {
      const auto cpu = contiguous ? descriptors[0].ptr + i * state->rtv_stride : descriptors[i].ptr;
      const auto plane = ReadView(state->owner.get(), cpu).plane;
      if (count == 1) state->render_target = plane;
      state->attachments[i] = plane.image;
    }
  });
}

inline void OnWrite(ID3D12GraphicsCommandList* list, ID3D12Resource* resource) {
  if (!OnList(list, [&](List* state) { state->Write(Identity(resource)); })
      && watched_h.load(std::memory_order_relaxed)) Revoke(Identity(resource));
}

inline void OnClear(ID3D12GraphicsCommandList* list, SIZE_T descriptor) {
  OnList(list, [&](List* state) { state->Write(ReadView(state->owner.get(), descriptor).plane.image); });
}

enum class BoundaryEffect { CLEAR_BINDINGS, UNKNOWN_LAYOUT, POSSIBLE_DRAW };

inline void Boundary(ID3D12GraphicsCommandList* list, BoundaryEffect effect = BoundaryEffect::CLEAR_BINDINGS) {
  OnList(list, [&](List* state) {
    if (effect == BoundaryEffect::POSSIBLE_DRAW) state->WriteAttachments();
    // A barrier invalidates our layout proof without unbinding the OM.
    // Keep the targets for write detection only, never to qualify a draw.
    if (effect == BoundaryEffect::CLEAR_BINDINGS) state->attachments = {};
    state->Unknown();
    state->root = nullptr;
    state->layout = {};
    state->tables = {};
    state->constants.clear();
    state->pipeline = {};
    state->render_target = {};
    state->single_viewport = state->single_scissor = false;
  });
}

inline void Barrier(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RESOURCE_BARRIER* barriers) {
  OnList(list, [&](List* state) {
    for (UINT i = 0; barriers && i < count; ++i) {
      const auto& item = barriers[i];
      if (item.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE || item.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
        state->Unknown();
        continue;
      }
      if (item.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
      const auto& transition = item.Transition;
      const auto image = Identity(transition.pResource);
      if (!image) continue;
      if (transition.StateAfter & D3D12_RESOURCE_STATE_UNORDERED_ACCESS) state->Write(image);
      state->transitions.insert_or_assign(image, LocalState{transition.pResource, transition.StateAfter});
    }
  });
}

inline bool CaptureLayer(List* state, ID3D12GraphicsCommandList* list, const Plane& layer) {
  auto& texture = state->snapshot->ui;
  if (texture && texture->GetDesc().Format != layer.format) texture.Reset();
  if (!texture) {
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))
        || !CreateScratchTexture(device.Get(), layer.width, layer.height, layer.format, D3D12_RESOURCE_FLAG_NONE,
                                 kSnapshotState, texture.GetAddressOf(), L"" NR_NEXUS_NAME " HUD layer")) return false;
  }
  return state->Capture(list, layer, texture.Get());
}

inline void OnDraw(ID3D12GraphicsCommandList* list, UINT vertices, UINT instances, bool unpredicated) {
  OnList(list, [&](List* state) {
    const auto& target = state->render_target;
    if (!target) {
      state->WriteAttachments();
      state->Unknown();
      return;
    }
    const bool triangle = state->topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST && (vertices == 3 || vertices == 6);
    const bool strip = state->topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP && vertices == 4;
    if (!state->pipeline || !state->root || (!triangle && !strip) || !unpredicated || instances != 1
        || !state->single_viewport || !state->single_scissor || state->viewport.TopLeftX != 0 || state->viewport.TopLeftY != 0
        || state->viewport.Width != target.width || state->viewport.Height != target.height
        || state->scissor.left > 0 || state->scissor.top > 0 || state->scissor.right < static_cast<LONG>(target.width)
        || state->scissor.bottom < static_cast<LONG>(target.height)) {
      state->Write(target.image);
      return;
    }
    auto input = state->Input(0);
    Binding layer;
    const bool dual = state->pipeline.count == 2;
    if (dual) {
      layer = state->Input(1);
      if (layer.view.plane.format == DXGI_FORMAT_R16G16B16A16_FLOAT) std::swap(input, layer);
    }
    const auto& src = input.view.plane;
    if (src.format != DXGI_FORMAT_R16G16B16A16_FLOAT || src.width != target.width || src.height != target.height
        || src.image == target.image) {
      state->Write(target.image);
      return;
    }
    if (!dual && target.format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
      state->Write(target.image);
      state->sample = {src.image, target.image, state->pipeline.identity};
      state->sample_input = input;
      return;
    }
    auto& frame = state->frame;
    if (dual && target.format == DXGI_FORMAT_R16G16B16A16_FLOAT && state->snapshot) {
      const auto& ui = layer.view.plane;
      if ((ui.format == DXGI_FORMAT_B8G8R8A8_UNORM || ui.format == DXGI_FORMAT_R8G8B8A8_UNORM)
          && ui.width == target.width && ui.height == target.height
          && frame.Composite(src.image, ui.image, target.image, std::span(state->writes).subspan(state->prefix))) {
        if (!CaptureLayer(state, list, ui)) {
          state->snapshot.reset();
          frame = {};
          state->Write(target.image);
          return;
        }
        state->snapshot->graph.blend = state->Transform();
        state->snapshot->graph.layer = ui.format;
        state->RecordWrite(target.image);
        state->inputs[1] = input;
        state->inputs[2] = layer;
        return;
      }
    }
    if (!dual && target.format == DXGI_FORMAT_R10G10B10A2_UNORM) {
      if (state->snapshot && frame.Output(src.image, target.image, state->Transform())) {
        state->RecordWrite(target.image);
        state->inputs[3] = input;
        return;
      }
      const auto plan = RequestedStagePlan(stage_source_rr.load(std::memory_order_relaxed), capability::Api::DX12);
      if (enabled.load(std::memory_order_relaxed) && hook_point.load(std::memory_order_relaxed) == kHookPresent
          && plan.valid && !plan.mixed && plan.At(stage_plan::Stage::PRESENT).count == 2
          && present_pre_fg.load(std::memory_order_relaxed) != kPresentPreFgTwoPass
          && queue_tracking_active.load(std::memory_order_acquire)
          && !frame.intermediate && state->owner->Reserve(target)
          && frame.Begin(src.image, target.image, state->Transform())) {
        state->RecordWrite(target.image);
        state->prefix = state->writes.size();
        state->before_h = state->sample;
        state->before_h_input = state->sample_input;
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&device)))) {
          auto snapshot = Acquire(device.Get(), src);
          if (snapshot && state->Capture(list, src, snapshot->scene.Get())) {
            snapshot->producer = submission::ObserveRecording(list);
            state->inputs[0] = input;
            state->snapshot = std::move(snapshot);
            return;
          }
        }
        frame = {};
      }
    }
    state->Write(target.image);
  });
}

inline void OnCopy(ID3D12GraphicsCommandList* list, ID3D12Resource* from, ID3D12Resource* to, bool whole) {
  const bool observed = OnList(list, [&](List* state) {
    auto& frame = state->frame;
    if (whole && state->snapshot && Identity(from) == frame.hudless_target) {
      // The SDK's destination often has no public init_resource event or view.
      const auto target = Texture(to, DXGI_FORMAT_R10G10B10A2_UNORM);
      if (target && target.width == state->inputs[0].view.plane.width
          && target.height == state->inputs[0].view.plane.height && frame.Copy(Identity(from), target.image)) {
        // Reading an identity marks a generation observed. Do this at the
        // actual copy, never between nested native and proxy Reset returns.
        state->copy_recording = submission::RecordingIdentity(list);
        state->RecordWrite(target.image);
        return;
      }
    }
    const auto image = Identity(to);
    state->Write(image ? image : Texture(to, DXGI_FORMAT_R10G10B10A2_UNORM).image);
  });
  if (!observed && watched_h.load(std::memory_order_relaxed)) Revoke(Identity(to));
}

// The dependency may be local, or split between adjacent recordings in
// the same submit. CPU callback order never establishes this relationship.
inline std::shared_ptr<Snapshot> SubmittedPair(UINT count, ID3D12CommandList* const* batch,
                                               std::span<const submission::PendingSubmission> pending) {
  if (!has_renderer.load(std::memory_order_relaxed) || !batch) return {};
  std::shared_lock lock(list_mutex);
  // A list recorded before the current pair can overwrite it afterwards.
  // Check the actual submit, including replay and untracked single lists.
  const auto h = watched_h.load(std::memory_order_acquire);
  const auto b = watched_b.load(std::memory_order_acquire);
  if (h && b) {
    for (auto* list : std::span(batch, count)) {
      const auto entry = lists.find(list);
      if (entry == lists.end()) continue;
      const auto& writes = entry->second.writes;
      const auto hit = std::ranges::find_if(writes, [h, b](Image image) { return image == h || image == b; });
      if (hit == writes.end()) continue;
      Revoke(*hit);
      break;
    }
  }
  if (count == 0 || pending.empty()) return {};
  const auto last = lists.find(batch[count - 1]);
  if (last == lists.end() || !last->second.snapshot) return {};
  const auto& tail = last->second;
  const auto& producer = tail.snapshot->producer;
  if (!producer || !tail.frame.hudless_copy || (producer->list >> 63) != 0
      || producer->list != tail.copy_recording.first || producer->generation != tail.copy_recording.second
      || std::ranges::none_of(pending, [&](const auto& item) {
           return item.list == producer->list && item.generation == producer->generation && item.submission_index == 0;
         })
      || std::count(batch, batch + count, batch[count - 1]) != 1) return {};
  const auto& frame = tail.frame;
  const Binding* sampled = nullptr;
  uint64_t sample_pipeline = 0;
  if (frame.scene != frame.intermediate) {
    if (frame.Matches(tail.before_h)) {
      sampled = &tail.before_h_input;
      sample_pipeline = tail.before_h.pipeline;
    } else {
      if (count < 2 || tail.unknown_prefix) return {};
      const auto prev = lists.find(batch[count - 2]);
      if (prev == lists.end() || prev->second.owner != tail.owner || !frame.Matches(prev->second.sample)) return {};
      const auto prefix = std::span(tail.writes).first(tail.prefix);
      if (std::ranges::find(prefix, frame.scene) != prefix.end()
          || std::ranges::find(prefix, frame.intermediate) != prefix.end()) return {};
      sampled = &prev->second.sample_input;
      sample_pipeline = prev->second.sample.pipeline;
    }
  } else if (!frame.backbuffer) {
    return {};
  }
  // Validate only referenced slots at execution. Traffic in other tables
  // is independent of the four sampled inputs and any preceding copy.
  std::shared_lock descriptors(tail.owner->mutex);
  if ((sampled && !sampled->Unchanged(*tail.owner))
      || !std::ranges::all_of(tail.inputs, [&](const Binding& input) { return input.Unchanged(*tail.owner); })) return {};
  auto snapshot = tail.snapshot;
  snapshot->graph.display = frame.display;
  snapshot->graph.sample = sample_pipeline;
  snapshot->graph.width = tail.inputs[0].view.plane.width;
  snapshot->graph.height = tail.inputs[0].view.plane.height;
  snapshot->hudless = tail.frame.hudless_copy;
  snapshot->backbuffer = tail.frame.backbuffer;
  return snapshot;
}

inline void Publish(const std::shared_ptr<Snapshot>& snapshot) {
  std::lock_guard lock(pool_mutex);
  if (std::ranges::find(pool, snapshot) == pool.end()) return;
  if (published) published->current = false;
  published = snapshot;
  claimed = false;
  watched_h = snapshot->hudless;
  watched_b = snapshot->backbuffer;
  snapshot->current = true;
}

inline std::shared_ptr<Snapshot> Take(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                                      ID3D12Resource* hudless, ID3D12Resource* backbuffer) {
  if (!has_output_pipeline.load(std::memory_order_acquire) || !device || !list || !hudless || !backbuffer) return {};
  // Wait for a real native consumer before taking any private images. The
  // same PSOs also run on title screens with no frame-generation request.
  renodx::utils::directx::NativeFromReShadeProxy(&device);
  auto owner = FindDevice(device);
  if (!owner) return {};
  const auto desc = backbuffer->GetDesc();
  if (desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM || hudless->GetDesc().Format != desc.Format) return {};
  owner->Request(static_cast<uint32_t>(desc.Width), desc.Height);
  has_renderer.store(true, std::memory_order_release);
  const auto h = Identity(hudless);
  const auto b = Identity(backbuffer);
  std::shared_ptr<Snapshot> snapshot;
  {
    std::lock_guard lock(pool_mutex);
    if (!published || claimed || !published->current || !h || !b || h != published->hudless || b != published->backbuffer
        || renodx::utils::directx::NativeIdentity(device) != published->device) return {};
    snapshot = published;
    claimed = true;
  }
  // Use only on this SDK read of the same two textures. The game's GPU
  // dependency on H/B covers our earlier copies in that very submission,
  // even when the SDK reads them on another queue. CPU completion is still
  // mandatory for pool reuse, not for recording this dependent read.
  std::vector<std::pair<FenceRef, uint64_t>> tokens;
  const auto result = submission::UseSubmissionTokens(snapshot->scene.Get(), &tokens, snapshot->producer.get(), true);
  if (result != submission::UseSubmission::kRetiredOnce
      && (result != submission::UseSubmission::kTokens || tokens.size() != 1
          || tokens.front().first.fence->GetCompletedValue() == UINT64_MAX)) return {};
  return snapshot;
}

}  // namespace native_renderer
