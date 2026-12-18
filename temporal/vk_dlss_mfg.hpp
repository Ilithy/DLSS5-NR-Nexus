/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Included in the Vulkan owner namespace. A Win32 surface can have only
// one flip owner: Vulkan keeps the game's render targets, and the existing
// D3D12 frontend owns the real window, model and Streamline present.
class VulkanMfg {
  template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
  using Device = vulkan_backend::Device;
  using Source = vulkan_backend::Source;
  using Interop = vulkan_backend::InteropDevice;
  using WindowResult = temporal_backend::WindowResult;
  using Startup = temporal_dxgi::StartupOutcome;

  struct Slot {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkCommandBuffer export_commands = VK_NULL_HANDLE;
    VkCommandBuffer acquire_commands = VK_NULL_HANDLE;
    VkFence export_complete = VK_NULL_HANDLE;
    bool export_pending = false;
    std::unique_ptr<vulkan_backend::SharedBuffer> color;
    ComPtr<ID3D12Resource> shared_color;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    uint64_t consumed = 0;
    bool acquired = false;
  };

 public:
  struct Frame {
    const Source& source;
    const vulkan_backend::EstimateReceipt& guides;
    float frame_ms;
    bool edited;
    bool generated = false;
  };

  explicit VulkanMfg(const Device& device) : interop_(device, UnwrapPresentInteropDevice) {}

  ~VulkanMfg() {
    Retire();
    ReleaseVulkan();
  }

  void ReleaseVulkan() noexcept {
    if (vulkan_released_) return;
    vulkan_released_ = true;
    const auto device = interop_.native.device;
    if (identity_) destroy_swapchain_(device, identity_, nullptr);
    if (identity_surface_) destroy_surface_(interop_.native.instance, identity_surface_, nullptr);
    if (identity_window_) {
      if (GetWindowThreadProcessId(identity_window_, nullptr) == GetCurrentThreadId()) {
        DestroyWindow(identity_window_);
      } else {
        PostMessageW(identity_window_, WM_CLOSE, 0, 0);
      }
    }
    if (acquire_pool_) destroy_pool_(device, acquire_pool_, nullptr);
    if (pool_) destroy_pool_(device, pool_, nullptr);
    for (auto& slot : slots_) {
      if (slot.export_complete) destroy_fence_(device, slot.export_complete, nullptr);
      if (slot.image) destroy_image_(device, slot.image, nullptr);
      if (slot.memory) interop_.free_memory(device, slot.memory, nullptr);
    }
    ready_.reset();
    shared_retired_.reset();
    if (event_) CloseHandle(event_);
  }

  VulkanMfg(const VulkanMfg&) = delete;
  VulkanMfg& operator=(const VulkanMfg&) = delete;

  ID3D12CommandQueue* Queue() const noexcept { return queue_.Get(); }
  std::unique_ptr<Interop> GuideDevice() const { return std::make_unique<Interop>(interop_); }

  VkSwapchainKHR Identity() const noexcept { return identity_; }
  bool UsesSharedColor() const noexcept { return shared_retired_ != nullptr; }

  // Optional operations such as waiting for a Vulkan presentation ID
  // require an ICD display queue, not a Streamline DXGI output.
  static bool Supported(const VkSwapchainCreateInfoKHR& info, const NativeWsiDevice& owner) {
    const auto& dispatch = owner.dispatch;
    const auto flags = VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
    if (info.imageArrayLayers != 1 || (info.flags & ~flags) != 0 || !info.imageExtent.width || !info.imageExtent.height
        || info.preTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR || info.imageSharingMode != VK_SHARING_MODE_EXCLUSIVE
        || !dispatch.acquire || !dispatch.get_images || !dispatch.destroy_swapchain || !dispatch.present
        || !dispatch.submit || !dispatch.acquire_queue || !dispatch.game_queue
        || !(dispatch.game_queue_flags & VK_QUEUE_GRAPHICS_BIT)) return false;
    for (const auto& ext : dispatch.enabled_extensions) {
      if (ext == "VK_KHR_present_wait" || ext == "VK_KHR_present_wait2" || ext == "VK_GOOGLE_display_timing"
          || ext == "VK_KHR_shared_presentable_image" || ext == "VK_EXT_swapchain_maintenance1"
          || ext == "VK_KHR_swapchain_maintenance1" || ext == "VK_EXT_full_screen_exclusive") return false;
    }
    return true;
  }

  Startup Create(const VkSwapchainCreateInfoKHR& info, const temporal_backend::client::Module& module, HWND window) {
    using namespace temporal_backend;
    if (!window || !IsWindow(window) || !GetClientRect(window, &client_)) return Startup::UNSUPPORTED;
    if (!module.create_frontend12) return Startup::MISSING_COMPONENTS;
    window_ = window;
    extent_ = info.imageExtent;
    format_ = info.imageFormat;
    const auto format = vulkan_backend::Estimator::SourceFormat(format_);
    if (format == DXGI_FORMAT_UNKNOWN || (info.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0) return Startup::UNSUPPORTED;
    // The application writes the real final B. The frontend snapshots it
    // and performs interpolation, so it needs no second Present-stage NR.
    DXGI_SWAP_CHAIN_DESC1 desc{.Width = extent_.width, .Height = extent_.height, .Format = format,
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 3,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD};
    const auto hdr = info.imageColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
    if (!hdr && info.imageColorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return Startup::UNSUPPORTED;
    const auto color_space = hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    sync_ = (info.presentMode == VK_PRESENT_MODE_FIFO_KHR || info.presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    const auto& native = interop_.native;
    const auto get = [&]<class T>(T& fn, const char* name) {
      fn = reinterpret_cast<T>(native.device_proc(native.device, name));
      return fn != nullptr;
    };
    PFN_vkCreateCommandPool create_pool{};
    PFN_vkAllocateCommandBuffers allocate{};
    PFN_vkCreateImage create_image{};
    PFN_vkBindImageMemory bind{};
    PFN_vkGetImageMemoryRequirements requirements{};
    if (!get(create_pool, "vkCreateCommandPool") || !get(destroy_pool_, "vkDestroyCommandPool")
        || !get(allocate, "vkAllocateCommandBuffers") || !get(create_image, "vkCreateImage")
        || !get(destroy_image_, "vkDestroyImage") || !get(bind, "vkBindImageMemory")
        || !get(requirements, "vkGetImageMemoryRequirements") || !get(reset_, "vkResetCommandBuffer")
        || !get(begin_, "vkBeginCommandBuffer") || !get(end_, "vkEndCommandBuffer")
        || !get(barrier_, "vkCmdPipelineBarrier") || !get(export_, "vkCmdCopyImageToBuffer")
        || !get(submit_, "vkQueueSubmit")) return Startup::UNSUPPORTED;

    auto* device = interop_.dx12.Get();
    const D3D12_COMMAND_QUEUE_DESC q{};
    if (FAILED(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue_)))
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&retired_)))) return Startup::FAILED;
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_) return Startup::FAILED;
    ready_ = std::make_unique<vulkan_backend::SharedFence>(&interop_);
    const D3D12_RESOURCE_DESC raster{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = extent_.width, .Height = extent_.height, .DepthOrArraySize = 1, .MipLevels = 1,
        .Format = format, .SampleDesc = {1, 0}};
    UINT64 bytes{};
    device->GetCopyableFootprints(&raster, 0, 1, 0, &footprint_, nullptr, nullptr, &bytes);
    const VkCommandPoolCreateInfo pi{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = native.queue_family};
    if (create_pool(native.device, &pi, nullptr, &pool_) != VK_SUCCESS) return Startup::FAILED;
    const VkCommandBufferAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool_, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    const VkImageCreateInfo image{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = (info.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) ? VkImageCreateFlags(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) : 0u,
        .imageType = VK_IMAGE_TYPE_2D, .format = format_, .extent = {extent_.width, extent_.height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = info.imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    slots_.resize(std::max(3u, info.minImageCount));
    PFN_vkCreateFence create_fence{};
    const VkFenceCreateInfo fence_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (hdr && format_ == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && !image.flags && device->GetNodeCount() == 1
        && get(create_fence, "vkCreateFence") && get(destroy_fence_, "vkDestroyFence")
        && get(wait_fences_, "vkWaitForFences") && get(reset_fences_, "vkResetFences")
        && get(queue_idle_, "vkQueueWaitIdle")
        && create_pool(native.device, &pi, nullptr, &acquire_pool_) == VK_SUCCESS) {
      auto acquire_info = ai;
      acquire_info.commandPool = acquire_pool_;
      try {
        auto shared_retired = std::make_unique<vulkan_backend::SharedFence>(&interop_);
        if (std::ranges::all_of(slots_, [&](Slot& slot) {
              return CreateSharedImage(image, raster, create_image, requirements, bind, slot)
                  && allocate(native.device, &acquire_info, &slot.acquire_commands) == VK_SUCCESS
                  && create_fence(native.device, &fence_info, nullptr, &slot.export_complete) == VK_SUCCESS;
            })) {
          retired_ = shared_retired->dx12;
          shared_retired_ = std::move(shared_retired);
        }
      } catch (const std::exception&) {
        // No image was exposed. Use the existing buffer contract for the whole chain.
      }
      if (!shared_retired_) {
        destroy_pool_(native.device, acquire_pool_, nullptr);
        acquire_pool_ = VK_NULL_HANDLE;
        for (auto& slot : slots_) {
          if (slot.export_complete) destroy_fence_(native.device, slot.export_complete, nullptr);
          if (slot.image) destroy_image_(native.device, slot.image, nullptr);
          if (slot.memory) interop_.free_memory(native.device, slot.memory, nullptr);
          slot = {};
        }
      }
    }
    for (auto& slot : slots_) {
      if (!shared_retired_) {
        if (create_image(native.device, &image, nullptr, &slot.image) != VK_SUCCESS) return Startup::UNSUPPORTED;
        VkMemoryRequirements req{};
        requirements(native.device, slot.image, &req);
        uint32_t type = 0;
        for (; type < interop_.memory_properties.memoryTypeCount; ++type) {
          if ((req.memoryTypeBits & (1u << type))
              && (interop_.memory_properties.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) break;
        }
        if (type == interop_.memory_properties.memoryTypeCount) return Startup::UNSUPPORTED;
        const VkMemoryAllocateInfo alloc{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = req.size, .memoryTypeIndex = type};
        if (interop_.allocate_memory(native.device, &alloc, nullptr, &slot.memory) != VK_SUCCESS
            || bind(native.device, slot.image, slot.memory, 0) != VK_SUCCESS) return Startup::FAILED;
        slot.color = std::make_unique<vulkan_backend::SharedBuffer>(&interop_, bytes);
      }
      if (allocate(native.device, &ai, &slot.export_commands) != VK_SUCCESS) return Startup::FAILED;
      if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator)))
          || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(),
              nullptr, IID_PPV_ARGS(&slot.commands))) || FAILED(slot.commands->Close())) return Startup::FAILED;
    }
    if (!CreateIdentity(info)) return Startup::UNSUPPORTED;
    const auto choice = dlss_mfg_startup.load(std::memory_order_acquire);
    interpolations_ = choice.multiplier - 1;
    const bool nvidia = choice.model == 0;
    const auto library = nvidia ? module.assets / L"streamline" : module.assets / INDEPENDENT_XEFG_DX12_DLL;
    if (!std::filesystem::exists(module.assets / L"streamline" / L"sl.interposer.dll")
        || (!nvidia && (!std::filesystem::exists(library) || !std::filesystem::exists(module.assets / INDEPENDENT_XELL_DX12_DLL)))) {
      return Startup::MISSING_COMPONENTS;
    }
    temporal_dxgi::InternalCreationScope creation;
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return Startup::FAILED;
    temporal_dxgi::CreateFrontendDx12 create{
        .window = {.queue = queue_.Get(), .factory = factory.Get(), .window = window_,
            .description = &desc, .library_path = library.c_str(), .color_space = color_space},
        .functions = nvidia ? kDlssMfgFunctions : kStandaloneXeFGWindowFunctions,
        .callbacks = {.prepare = Prepare, .submitted = Submitted, .context = this}};
    if (nvidia) {
      create.functions.create = &CreateStandaloneDlssMfg<false, Resolve>;
    } else {
      create.functions.create = +[](const CreateWindowDx12* window, void** owner, IDXGISwapChain4** chain) noexcept {
        return CreateStandaloneXeFG(window, owner, chain, StandaloneXeFGHandoff::DX12, true, nullptr, Resolve);
      };
    }
    void* owner = nullptr;
    const auto result = module.create_frontend12(&create, &owner, &frontend_);
    if (result != WindowResult::READY || !frontend_) {
      if (result == WindowResult::EXTERNAL_PENDING) return Startup::EXTERNAL_PENDING;
      return result == WindowResult::INVALID_INPUT ? Startup::UNSUPPORTED : Startup::FAILED;
    }
    if (hdr && FAILED(frontend_->SetColorSpace1(color_space))) return Startup::UNSUPPORTED;
    exposed_ = true;
    return Startup::UNKNOWN;
  }

  bool Drain() noexcept {
    if (!queue_ || !retired_) return true;
    if (shared_retired_) {
      for (const auto& slot : slots_) {
        if (slot.export_pending
            && wait_fences_(interop_.native.device, 1, &slot.export_complete, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return false;
      }
    }
    const auto final = ++sequence_;
    if (FAILED(queue_->Signal(retired_.Get(), final))) return false;
    return SUCCEEDED(retired_->SetEventOnCompletion(final, nullptr));
  }

  bool Retire() noexcept {
    if (!frontend_) return true;
    accepting_ = false;
    if (shared_retired_ && exposed_) {
      const auto idle = queue_idle_(interop_.native.acquire_queue);
      if (idle != VK_SUCCESS && idle != VK_ERROR_DEVICE_LOST) return false;
      for (const auto& slot : slots_) {
        if (!slot.export_pending || idle == VK_ERROR_DEVICE_LOST) continue;
        const auto result = wait_fences_(interop_.native.device, 1, &slot.export_complete, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) return false;
      }
      vulkan_retired_ = true;
    }
    const bool drained = Drain();
    if (!drained && shared_retired_ && SUCCEEDED(interop_.dx12->GetDeviceRemovedReason())) return false;
    frontend_.Reset();
    NexusStreamlineSession::EndDevice(interop_.dx12.Get());
    return true;
  }

  static void Destroy(void* proxy) noexcept {
    auto* self = static_cast<VulkanMfg*>(proxy);
    // Terminal queue errors without device removal give no completion proof.
    // Keep the interop resources alive rather than free objects still in use.
    if (self->Retire()) {
      delete self;
    } else {
      if (self->vulkan_retired_) {
        self->failed_ready_ = self->ready_->dx12;
        self->ReleaseVulkan();
      }
      Log(reshade::log::level::error, "Vulkan DLSS MFG: interop retirement failed; retaining in-flight resources");
    }
  }

  VkResult Images(uint32_t* count, VkImage* images) const noexcept {
    if (!count) return VK_ERROR_INITIALIZATION_FAILED;
    const auto available = static_cast<uint32_t>(slots_.size());
    *count = images ? std::min(*count, available) : available;
    if (images) {
      for (uint32_t i = 0; i < *count; ++i) images[i] = slots_[i].image;
    }
    return *count < available ? VK_INCOMPLETE : VK_SUCCESS;
  }

  VkResult Acquire(uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index) noexcept {
    std::lock_guard lock(acquire_);
    if (!frontend_ || !accepting_ || !index) return VK_ERROR_OUT_OF_DATE_KHR;
    RECT current{};
    if (!GetClientRect(window_, &current)) return VK_ERROR_SURFACE_LOST_KHR;
    if (!EqualRect(&client_, &current)) return VK_ERROR_OUT_OF_DATE_KHR;
    uint32_t selected = UINT32_MAX;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < slots_.size(); ++i) {
      auto& slot = slots_[i];
      if (!slot.acquired && slot.consumed < oldest) {
        oldest = slot.consumed;
        selected = i;
      }
    }
    if (selected == UINT32_MAX) return timeout ? VK_TIMEOUT : VK_NOT_READY;
    const auto start = GetTickCount64();
    while (retired_->GetCompletedValue() < oldest) {
      if (!timeout) return VK_NOT_READY;
      const auto elapsed = GetTickCount64() - start;
      const auto ms = timeout / 1'000'000 + (timeout % 1'000'000 != 0);
      if (elapsed >= ms) return VK_TIMEOUT;
      if (FAILED(retired_->SetEventOnCompletion(oldest, event_))) return VK_ERROR_DEVICE_LOST;
      const auto wait = WaitForSingleObject(event_, timeout == UINT64_MAX ? INFINITE
          : static_cast<DWORD>(std::min<uint64_t>(INFINITE - 1u, ms - elapsed)));
      if (wait == WAIT_TIMEOUT) return VK_TIMEOUT;
      if (wait != WAIT_OBJECT_0) return VK_ERROR_DEVICE_LOST;
    }
    if (retired_->GetCompletedValue() == UINT64_MAX) return VK_ERROR_DEVICE_LOST;
    // The reserved queue signals the application's acquire objects. No
    // acquisition or present on the private ICD metadata surface.
    auto& slot = slots_[selected];
    if (slot.export_pending) {
      const auto elapsed = (GetTickCount64() - start) * 1'000'000u;
      const auto remaining = timeout == UINT64_MAX ? timeout : timeout - std::min(timeout, elapsed);
      const auto ready = wait_fences_(interop_.native.device, 1, &slot.export_complete, VK_TRUE, remaining);
      if (ready != VK_SUCCESS) return ready == VK_TIMEOUT && !timeout ? VK_NOT_READY : ready;
      if (reset_fences_(interop_.native.device, 1, &slot.export_complete) != VK_SUCCESS) {
        accepting_ = false;
        return VK_ERROR_DEVICE_LOST;
      }
      slot.export_pending = false;
    }
    constexpr VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    constexpr uint64_t binary_value = 0;
    const VkD3D12FenceSubmitInfoKHR values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
        .waitSemaphoreValuesCount = 1, .pWaitSemaphoreValues = &oldest,
        .signalSemaphoreValuesCount = semaphore ? 1u : 0u,
        .pSignalSemaphoreValues = semaphore ? &binary_value : nullptr};
    if (shared_retired_) {
      const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
      if (reset_(slot.acquire_commands, 0) != VK_SUCCESS || begin_(slot.acquire_commands, &begin) != VK_SUCCESS)
        return VK_ERROR_DEVICE_LOST;
      TransferOwnership(slot.acquire_commands, slot.image, true, oldest == 0);
      if (end_(slot.acquire_commands) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    }
    const VkSubmitInfo signal{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = shared_retired_ && oldest ? &values : nullptr,
        .waitSemaphoreCount = shared_retired_ && oldest ? 1u : 0u,
        .pWaitSemaphores = shared_retired_ && oldest ? &shared_retired_->semaphore : nullptr,
        .pWaitDstStageMask = shared_retired_ && oldest ? &stage : nullptr,
        .commandBufferCount = shared_retired_ ? 1u : 0u,
        .pCommandBuffers = shared_retired_ ? &slot.acquire_commands : nullptr,
        .signalSemaphoreCount = semaphore ? 1u : 0u, .pSignalSemaphores = semaphore ? &semaphore : nullptr};
    const auto result = submit_(interop_.native.acquire_queue, 1, &signal, fence);
    if (result == VK_SUCCESS) {
      *index = selected;
      slots_[selected].acquired = true;
    }
    return result;
  }

  VkResult Present(VkQueue queue, const VkPresentInfoKHR& request, Frame& frame, bool enable) {
    if (!frontend_ || !accepting_ || request.swapchainCount != 1 || !request.pImageIndices
        || *request.pImageIndices >= slots_.size() || queue != interop_.native.game_queue) return VK_ERROR_OUT_OF_DATE_KHR;
    auto& slot = slots_[*request.pImageIndices];
    const auto value = ++sequence_;
    const Source post{.color = slot.image, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .extent = extent_};
    auto command = slot.export_commands;
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (reset_(command, 0) != VK_SUCCESS || begin_(command, &begin) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    if (shared_retired_) {
      TransferOwnership(command, slot.image, false);
    } else {
      vulkan_backend::ExportPresentedColor(command, barrier_, export_, interop_.native.queue_family,
          footprint_.Footprint.Format, footprint_, post, slot.color.get());
    }
    if (end_(command) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
    ComPtr<ID3D12Resource> target;
    if (FAILED(frontend_->GetBuffer(frontend_->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&target)))
        || FAILED(slot.allocator->Reset()) || FAILED(slot.commands->Reset(slot.allocator.Get(), nullptr))) return VK_ERROR_DEVICE_LOST;
    auto* list = slot.commands.Get();
    D3D12_RESOURCE_BARRIER to_copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = target.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = D3D12_RESOURCE_STATE_PRESENT, .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
    list->ResourceBarrier(1, &to_copy);
    D3D12_RESOURCE_BARRIER source_copy{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = slot.shared_color.Get(), .Subresource = 0,
            .StateBefore = D3D12_RESOURCE_STATE_COMMON, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    D3D12_TEXTURE_COPY_LOCATION from{};
    if (shared_retired_) {
      list->ResourceBarrier(1, &source_copy);
      from = {.pResource = slot.shared_color.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    } else {
      slot.color->Transition(list, D3D12_RESOURCE_STATE_COPY_SOURCE);
      from = {.pResource = slot.color->dx12.Get(),
          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = footprint_};
    }
    const D3D12_TEXTURE_COPY_LOCATION to{.pResource = target.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    if (shared_retired_) {
      std::swap(source_copy.Transition.StateBefore, source_copy.Transition.StateAfter);
      list->ResourceBarrier(1, &source_copy);
    } else {
      slot.color->Transition(list, D3D12_RESOURCE_STATE_COMMON);
    }
    std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
    list->ResourceBarrier(1, &to_copy);
    if (FAILED(list->Close())) return VK_ERROR_DEVICE_LOST;
    const std::vector<VkPipelineStageFlags> stages(request.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    const std::vector<uint64_t> binary_wait_values(request.waitSemaphoreCount, 0);
    const VkD3D12FenceSubmitInfoKHR values{.sType = VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR,
        .waitSemaphoreValuesCount = request.waitSemaphoreCount, .pWaitSemaphoreValues = binary_wait_values.data(),
        .signalSemaphoreValuesCount = 1, .pSignalSemaphoreValues = &value};
    const VkSubmitInfo transfer{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &values,
        .waitSemaphoreCount = request.waitSemaphoreCount, .pWaitSemaphores = request.pWaitSemaphores,
        .pWaitDstStageMask = stages.data(), .commandBufferCount = 1, .pCommandBuffers = &command,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &ready_->semaphore};
    const auto result = submit_(queue, 1, &transfer, slot.export_complete);
    if (result != VK_SUCCESS) return result;
    slot.export_pending = shared_retired_ != nullptr;
    if (FAILED(queue_->Wait(ready_->dx12.Get(), value))) {
      accepting_ = false;
      return VK_ERROR_DEVICE_LOST;
    }
    ID3D12CommandList* lists[]{list};
    queue_->ExecuteCommandLists(1, lists);
    if (FAILED(queue_->Signal(retired_.Get(), value))) {
      accepting_ = false;
      return VK_ERROR_DEVICE_LOST;
    }
    {
      std::lock_guard lock(acquire_);
      slot.consumed = value;
      slot.acquired = false;
    }
    // This synchronous frontend owns the sole model submission. Even a
    // missing guide pair must deliver the actual post-effects base once.
    current_ = enable ? &frame : nullptr;
    const auto hr = frontend_->Present(sync_, 0);
    current_ = nullptr;
    if (hr == S_OK) {
      std::lock_guard lock(counters_);
      ++delivered_.base;
      if (frame.generated) delivered_.generated += interpolations_;
    }
    return SUCCEEDED(hr) ? VK_SUCCESS
        : hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_DATE_KHR;
  }

  void Counts(vulkan_backend::SdkPresentCounts* counts) {
    std::lock_guard lock(counters_);
    *counts = delivered_;
  }

  static constexpr DXGI_HDR_METADATA_HDR10 EncodeHdr10(const VkHdrMetadataEXT& metadata) noexcept {
    const auto unit = [](float v) { return static_cast<UINT16>(std::clamp(v, 0.f, 1.f) * 50000.f + 0.5f); };
    return DXGI_HDR_METADATA_HDR10{
        .RedPrimary = {unit(metadata.displayPrimaryRed.x), unit(metadata.displayPrimaryRed.y)},
        .GreenPrimary = {unit(metadata.displayPrimaryGreen.x), unit(metadata.displayPrimaryGreen.y)},
        .BluePrimary = {unit(metadata.displayPrimaryBlue.x), unit(metadata.displayPrimaryBlue.y)},
        .WhitePoint = {unit(metadata.whitePoint.x), unit(metadata.whitePoint.y)},
        // DXGI stores the maximum in whole nits and the minimum in 0.0001 nit.
        .MaxMasteringLuminance = static_cast<UINT>(std::clamp(metadata.maxLuminance, 0.f, 10000.f)),
        .MinMasteringLuminance = static_cast<UINT>(std::clamp(metadata.minLuminance, 0.f, 10000.f) * 10000.f),
        .MaxContentLightLevel = static_cast<UINT16>(std::clamp(metadata.maxContentLightLevel, 0.f, 65535.f)),
        .MaxFrameAverageLightLevel = static_cast<UINT16>(std::clamp(metadata.maxFrameAverageLightLevel, 0.f, 65535.f))};
  }

  void Hdr(const VkHdrMetadataEXT& metadata) noexcept {
    if (!frontend_) return;
    auto hdr = EncodeHdr10(metadata);
    frontend_->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(hdr), &hdr);
  }

 private:
  bool CreateSharedImage(VkImageCreateInfo image, D3D12_RESOURCE_DESC raster,
      PFN_vkCreateImage create, PFN_vkGetImageMemoryRequirements requirements,
      PFN_vkBindImageMemory bind, Slot& slot) {
    const auto& native = interop_.native;
    const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
        native.instance_proc(native.instance, "vkGetPhysicalDeviceImageFormatProperties2"));
    if (!query || !interop_.get_win32_properties) return false;
    constexpr auto handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    const VkPhysicalDeviceExternalImageFormatInfo external{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
        .handleType = handle_type};
    const VkPhysicalDeviceImageFormatInfo2 input{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        .pNext = &external, .format = image.format, .type = image.imageType,
        .tiling = image.tiling, .usage = image.usage, .flags = image.flags};
    VkExternalImageFormatProperties caps{.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 output{.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &caps};
    if (query(native.physical, &input, &output) != VK_SUCCESS
        || !(caps.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)
        || !(caps.externalMemoryProperties.compatibleHandleTypes & handle_type)
        || image.extent.width > output.imageFormatProperties.maxExtent.width
        || image.extent.height > output.imageFormatProperties.maxExtent.height) return false;

    if (image.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) raster.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (image.usage & VK_IMAGE_USAGE_STORAGE_BIT) raster.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    auto* device = interop_.dx12.Get();
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &raster,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&slot.shared_color)))) return false;
    const VkExternalMemoryImageCreateInfo external_image{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = handle_type};
    image.pNext = &external_image;
    if (create(native.device, &image, nullptr, &slot.image) != VK_SUCCESS) return false;

    HANDLE handle{};
    if (FAILED(device->CreateSharedHandle(slot.shared_color.Get(), nullptr, GENERIC_ALL, nullptr, &handle))) return false;
    VkMemoryWin32HandlePropertiesKHR properties{.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    VkMemoryRequirements req{};
    requirements(native.device, slot.image, &req);
    const VkMemoryDedicatedAllocateInfo dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .image = slot.image};
    const VkImportMemoryWin32HandleInfoKHR import{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
        .pNext = &dedicated, .handleType = handle_type, .handle = handle};
    const auto compatible = interop_.get_win32_properties(native.device, handle_type, handle, &properties) == VK_SUCCESS
        ? properties.memoryTypeBits & req.memoryTypeBits : 0u;
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &import, .allocationSize = req.size, .memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(compatible))};
    const auto result = compatible ? interop_.allocate_memory(native.device, &allocation, nullptr, &slot.memory)
                                   : VK_ERROR_INVALID_EXTERNAL_HANDLE;
    CloseHandle(handle);
    return result == VK_SUCCESS && bind(native.device, slot.image, slot.memory, 0) == VK_SUCCESS;
  }

  void TransferOwnership(VkCommandBuffer command, VkImage image, bool acquire, bool initial = false) const noexcept {
    const auto family = interop_.native.queue_family;
    const auto external = VK_QUEUE_FAMILY_EXTERNAL;
    constexpr auto access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    const VkImageMemoryBarrier transfer{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = acquire ? 0u : VkAccessFlags(access), .dstAccessMask = acquire ? VkAccessFlags(access) : 0u,
        .oldLayout = acquire ? (initial ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL)
                            : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .newLayout = acquire ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = acquire ? (initial ? VK_QUEUE_FAMILY_IGNORED : external) : family,
        .dstQueueFamilyIndex = acquire && initial ? VK_QUEUE_FAMILY_IGNORED : (acquire ? family : external),
        .image = image, .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
    barrier_(command, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        acquire ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
        0, nullptr, 0, nullptr, 1, &transfer);
  }

  // ReShade associates its runtime via vkSetPrivateData immediately after
  // create. Private data and debug labels need a real ICD object, not a
  // pointer to our adapter. A tiny non-visible surface supplies that identity
  // without competing for the game's HWND. It is never acquired or presented.
  bool CreateIdentity(const VkSwapchainCreateInfoKHR& request) {
    const auto& vk = interop_.native;
    const auto create_surface = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(
        vk.instance_proc(vk.instance, "vkCreateWin32SurfaceKHR"));
    const auto capabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
        vk.instance_proc(vk.instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    destroy_surface_ = reinterpret_cast<PFN_vkDestroySurfaceKHR>(vk.instance_proc(vk.instance, "vkDestroySurfaceKHR"));
    const auto create = reinterpret_cast<PFN_vkCreateSwapchainKHR>(vk.device_proc(vk.device, "vkCreateSwapchainKHR"));
    destroy_swapchain_ = reinterpret_cast<PFN_vkDestroySwapchainKHR>(vk.device_proc(vk.device, "vkDestroySwapchainKHR"));
    if (!create_surface || !destroy_surface_ || !capabilities || !create || !destroy_swapchain_) return false;
    RECT bounds{};
    if (!GetWindowRect(window_, &bounds)) return false;
    const auto module = GetModuleHandleW(nullptr);
    identity_window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
        bounds.left, bounds.top, 1, 1, nullptr, nullptr, module, nullptr);
    if (!identity_window_) return false;
    const VkWin32SurfaceCreateInfoKHR win{.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
        .hinstance = module, .hwnd = identity_window_};
    if (create_surface(vk.instance, &win, nullptr, &identity_surface_) != VK_SUCCESS) return false;
    VkSurfaceCapabilitiesKHR caps{};
    if (capabilities(vk.physical, identity_surface_, &caps) != VK_SUCCESS) return false;
    const VkSwapchainCreateInfoKHR info{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = identity_surface_, .minImageCount = caps.minImageCount,
        .imageFormat = request.imageFormat, .imageColorSpace = request.imageColorSpace,
        .imageExtent = caps.currentExtent.width == UINT32_MAX ? caps.minImageExtent : caps.currentExtent,
        .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE};
    return create(vk.device, &info, nullptr, &identity_) == VK_SUCCESS;
  }

  static bool Prepare(const temporal_dxgi::Dx12SourceFrame*, temporal_backend::WindowFrameDx12* output, void* instance) noexcept {
    auto* self = static_cast<VulkanMfg*>(instance);
    if (!self->current_) return false;
    const auto& input = *self->current_;
    const auto& source = input.source;
    const auto& data = input.guides.dx12;
    if (!input.guides.completion_value || !data.motion_ready || !data.depth_ready || !data.motion || !data.depth
        || data.source_generation != source.source_epoch || data.source_sequence != source.source_sequence
        || data.width != source.extent.width || data.height != source.extent.height
        || source.media_identified || input.frame_ms <= 0.f) return false;
    output->motion = data.motion;
    output->depth = data.depth;
    output->source_epoch = source.source_epoch;
    output->source_sequence = output->color_version = source.source_sequence;
    output->source_time_ns = source.observed_ns;
    output->frame_time_ms = input.frame_ms;
    output->motion_scale_x = static_cast<float>(data.width);
    output->motion_scale_y = static_cast<float>(data.height);
    output->inverted_depth = true;
    output->minimum_luminance = source.minimum_luminance;
    output->maximum_luminance = source.maximum_luminance;
    output->nr_edited = input.edited;
    output->discontinuity = source.reset;
    output->enabled = true;
    return true;
  }

  static void Resolve(const temporal_backend::WindowFrameDx12* frame, IDXGISwapChain4*,
      temporal_backend::standalone_xefg_present::FrameInputs* inputs, void*) noexcept {
    using namespace temporal_backend;
    if (!frame || !frame->enabled || !frame->motion || !frame->depth || !inputs || !inputs->complete_base_known) return;
    // The Vulkan producer normalizes guides to output-space motion and
    // reverse depth. No game camera matrix is invented for this pair.
    const auto size = inputs->complete_base.texture->GetDesc();
    std::ranges::copy(standalone_xefg_camera::VirtualCamera::VIEW, inputs->camera.view);
    std::ranges::copy(standalone_xefg_camera::VirtualCamera::Projection(static_cast<uint32_t>(size.Width), size.Height),
        inputs->camera.projection);
    inputs->camera.jitter_pixels = std::array{0.f, 0.f};
    inputs->camera.available = true;
    inputs->camera.domain = standalone_xefg::CameraDomain::ESTIMATED_GUIDES;
    inputs->camera_read.stage = CameraReadStageDx12::READY;
    inputs->shared_depth_policy = RequestedTemporalDepthPolicy();
  }

  static void Submitted(const temporal_dxgi::Dx12SourceFrame*, const temporal_backend::WindowReceiptDx12* receipt,
      HRESULT result, void* instance) noexcept {
    auto& self = *static_cast<VulkanMfg*>(instance);
    if (!self.current_ || !receipt) return;
    if (receipt->first_read_fence && receipt->first_read_value
        && FAILED(self.queue_->Wait(receipt->first_read_fence, receipt->first_read_value))) return;
    self.current_->generated = result == S_OK && receipt->generation_scheduled
        && receipt->source_epoch == self.current_->source.source_epoch
        && receipt->source_sequence == self.current_->source.source_sequence;
  }

  Interop interop_;
  std::vector<Slot> slots_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<ID3D12Fence> retired_;
  ComPtr<ID3D12Fence> failed_ready_;
  ComPtr<IDXGISwapChain4> frontend_;
  std::unique_ptr<vulkan_backend::SharedFence> ready_;
  std::unique_ptr<vulkan_backend::SharedFence> shared_retired_;
  VkCommandPool acquire_pool_ = VK_NULL_HANDLE;
  PFN_vkQueueWaitIdle queue_idle_ = nullptr;
  PFN_vkDestroyFence destroy_fence_ = nullptr;
  PFN_vkWaitForFences wait_fences_ = nullptr;
  PFN_vkResetFences reset_fences_ = nullptr;

  VkCommandPool pool_ = VK_NULL_HANDLE;
  PFN_vkDestroyCommandPool destroy_pool_ = nullptr;
  PFN_vkDestroyImage destroy_image_ = nullptr;
  PFN_vkResetCommandBuffer reset_ = nullptr;
  PFN_vkBeginCommandBuffer begin_ = nullptr;
  PFN_vkEndCommandBuffer end_ = nullptr;
  PFN_vkCmdPipelineBarrier barrier_ = nullptr;
  PFN_vkCmdCopyImageToBuffer export_ = nullptr;
  PFN_vkQueueSubmit submit_ = nullptr;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint_{};
  VkExtent2D extent_{};
  VkFormat format_{};
  HWND window_ = nullptr;
  HWND identity_window_ = nullptr;
  VkSurfaceKHR identity_surface_{};
  VkSwapchainKHR identity_{};
  PFN_vkDestroySurfaceKHR destroy_surface_ = nullptr;
  PFN_vkDestroySwapchainKHR destroy_swapchain_ = nullptr;
  RECT client_{};
  HANDLE event_ = nullptr;
  std::mutex acquire_, counters_;
  vulkan_backend::SdkPresentCounts delivered_;
  bool exposed_ = false;
  bool accepting_ = true;
  bool vulkan_retired_ = false;
  bool vulkan_released_ = false;
  uint64_t sequence_ = 0;
  UINT sync_ = 0;
  uint32_t interpolations_ = 0;
  Frame* current_ = nullptr;
};

inline constexpr vulkan_backend::SdkApi kVulkanMfgApi{
    .destroy = VulkanMfg::Destroy,
    .images = +[](void* proxy, uint32_t* count, VkImage* images) noexcept {
      return static_cast<VulkanMfg*>(proxy)->Images(count, images);
    },
    .acquire = +[](void* proxy, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index) noexcept {
      return static_cast<VulkanMfg*>(proxy)->Acquire(timeout, semaphore, fence, index);
    },
    .present = +[](void* proxy, VkQueue queue, const VkPresentInfoKHR* info,
                   const vulkan_backend::SdkConfiguration* config) noexcept {
      VkResult result = VK_ERROR_UNKNOWN;
      try {
        result = static_cast<VulkanMfg*>(proxy)->Present(queue, *info,
            *static_cast<VulkanMfg::Frame*>(config->context), config->enabled);
      } catch (...) {
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
      }
      if (info->pResults) info->pResults[0] = result;
      return result;
    },
    .hdr = +[](void* proxy, const VkHdrMetadataEXT* metadata) noexcept {
      static_cast<VulkanMfg*>(proxy)->Hdr(*metadata);
    },
    .wait = +[](void* proxy) noexcept { return static_cast<VulkanMfg*>(proxy)->Drain(); },
    .counts = +[](void* proxy, vulkan_backend::SdkPresentCounts* counts) noexcept {
      static_cast<VulkanMfg*>(proxy)->Counts(counts);
    }};
