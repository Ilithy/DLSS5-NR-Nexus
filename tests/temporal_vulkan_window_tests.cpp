/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <d3d12sdklayers.h>
#include <algorithm>
#include <atomic>
#include <thread>
#if __has_include(<reshade.hpp>)
#include <reshade.hpp>
#endif
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "../temporal/vk_device.hpp"
#include "../temporal/vk_generator.hpp"

namespace backend = renodx::addons::dlss5::temporal_backend;
namespace vk = backend::vulkan;
namespace device_selection = renodx::addons::dlss5::temporal::vulkan;

// The host must reject even a non-null core GDPA result if the requested
// instance API version isn't known. A real enabled KHR command remains legal.
static_assert(!device_selection::AllowsHostTimelineEntry("vkWaitSemaphores", true));
static_assert(!device_selection::AllowsHostTimelineEntry("vkGetSemaphoreCounterValue", false));
static_assert(!device_selection::AllowsHostTimelineEntry("vkWaitSemaphoresKHR", false));
static_assert(device_selection::AllowsHostTimelineEntry("vkWaitSemaphoresKHR", true));
static_assert(device_selection::AllowsHostTimelineEntry("vkGetSemaphoreCounterValueKHR", true));
static_assert(device_selection::AllowsHostTimelineEntry("vkQueueSubmit", false));
static_assert(device_selection::AllowsHostTimelineEntry("vkWaitSemaphores", false, true));
static_assert(device_selection::AllowsHostTimelineEntry("vkGetSemaphoreCounterValue", false, true));
static_assert(!device_selection::AllowsHostTimelineEntry("vkWaitSemaphoresKHR", false, true));

void Require(VkResult result, const char* step) {
  if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
    throw std::runtime_error(std::string(step) + ": " + std::to_string(result));
  }
}

#if __has_include(<reshade.hpp>)
struct BatchRetirementProbe {
  VkSwapchainKHR target = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  PFN_vkQueueSubmit submit = nullptr;
  const VkSubmitInfo* request = nullptr;
  VkFence done = VK_NULL_HANDLE;
  VkResult queued = VK_NOT_READY;
};
static BatchRetirementProbe* retirement_probe = nullptr;

// ReShade has reset its own effect runtime but has not yet forwarded the
// native destroy. Only the unrelated second window's GPU work is gated here.
static void DelayOtherWindowAtDestroy(reshade::api::swapchain* chain, bool resize) {
  auto* probe = retirement_probe;
  if (probe == nullptr || resize || reinterpret_cast<VkSwapchainKHR>(chain->get_native()) != probe->target) return;
  probe->queued = probe->submit(probe->queue, 1, probe->request, probe->done);
}
#endif

struct VulkanWindow {
  HMODULE loader = LoadLibraryW(L"vulkan-1.dll");
  vk::Device native;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  HWND hwnd = nullptr;
  bool id = false;
  bool timing = false;
  bool hdr = false;
  VkExtent2D extent{640, 360};
  VkSurfaceFormatKHR color{.format = VK_FORMAT_UNDEFINED};

  template <typename T>
  T Instance(const char* name) const {
    return reinterpret_cast<T>(native.instance_proc(native.instance, name));
  }
  template <typename T>
  T Device(const char* name) const {
    return reinterpret_cast<T>(native.device_proc(native.device, name));
  }

  explicit VulkanWindow(std::wstring_view mode) {
    if (loader == nullptr) throw std::runtime_error("Vulkan loader unavailable");
    native.instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    const char* extensions[]{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
        VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME};
    const bool khr_timeline = mode.starts_with(L"host-khr11");
    const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "NR Nexus Vulkan window test",
        .apiVersion = (khr_timeline ? VK_API_VERSION_1_1 : VK_API_VERSION_1_2)};
    const VkInstanceCreateInfo instance{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
        .enabledExtensionCount = 3, .ppEnabledExtensionNames = extensions};
    Require(Instance<PFN_vkCreateInstance>("vkCreateInstance")(&instance, nullptr, &native.instance), "create instance");
    native.device_proc = Instance<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
    HINSTANCE app_module = GetModuleHandleW(nullptr);
    WNDCLASSW registration{.lpfnWndProc = DefWindowProcW, .hInstance = app_module,
        .lpszClassName = L"NexusTemporalVulkanWindowTest"};
    if (RegisterClassW(&registration) == 0) throw std::runtime_error("register fixture window");
    RECT size{0, 0, static_cast<LONG>(extent.width), static_cast<LONG>(extent.height)};
    AdjustWindowRect(&size, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd = CreateWindowExW(WS_EX_NOACTIVATE, registration.lpszClassName, L"NR Nexus Vulkan native test",
        WS_OVERLAPPEDWINDOW, 32, 32, size.right - size.left, size.bottom - size.top, nullptr, nullptr, app_module, nullptr);
    if (hwnd == nullptr) throw std::runtime_error("create fixture window");
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    const VkWin32SurfaceCreateInfoKHR win32{.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
        .hinstance = app_module, .hwnd = hwnd};
    Require(Instance<PFN_vkCreateWin32SurfaceKHR>("vkCreateWin32SurfaceKHR")(native.instance, &win32, nullptr, &surface), "create surface");
    uint32_t physical_count = 0;
    const auto enumerate = Instance<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
    Require(enumerate(native.instance, &physical_count, nullptr), "physical GPU count");
    std::vector<VkPhysicalDevice> physical(physical_count);
    Require(enumerate(native.instance, &physical_count, physical.data()), "physical GPU list");
    const auto families = Instance<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
    const auto supports = Instance<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>("vkGetPhysicalDeviceSurfaceSupportKHR");
    std::vector<VkQueueFamilyProperties> props;
    for (auto gpu : physical) {
      VkPhysicalDeviceProperties description{};
      Instance<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(gpu, &description);
      if (description.vendorID != 0x10de) continue;
      uint32_t count = 0;
      families(gpu, &count, nullptr);
      props.resize(count);
      families(gpu, &count, props.data());
      for (uint32_t family = 0; family < count; ++family) {
        VkBool32 present = VK_FALSE;
        if (props[family].queueCount < 3 || (props[family].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
            != (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) continue;
        if (supports(gpu, family, surface, &present) == VK_SUCCESS && present) {
          native.physical = gpu;
          native.queue_family = family;
          std::printf("GPU=%s family=%u driver=%u\n", description.deviceName, family, description.driverVersion);
          break;
        }
      }
      if (native.physical != VK_NULL_HANDLE) break;
    }
    if (native.physical == VK_NULL_HANDLE) throw std::runtime_error("no NVIDIA graphics/compute/present family with three actual queues");
    uint32_t extension_count = 0;
    const auto enumerate_extensions = Instance<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
    Require(enumerate_extensions(native.physical, nullptr, &extension_count, nullptr), "device extension count");
    std::vector<VkExtensionProperties> available(extension_count);
    Require(enumerate_extensions(native.physical, nullptr, &extension_count, available.data()), "device extension list");
    VkPhysicalDevicePresentWaitFeaturesKHR wait_features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    VkPhysicalDevicePresentIdFeaturesKHR id_features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, .pNext = &wait_features};
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
        .pNext = &id_features};
    const auto has = [&](const char* name) {
      return std::ranges::any_of(available, [&](const auto& item) { return std::strcmp(name, item.extensionName) == 0; });
    };
    id = has(VK_KHR_PRESENT_ID_EXTENSION_NAME) && has(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    if (!id) {
      timeline.pNext = nullptr;
    }
    VkPhysicalDeviceFeatures2 features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &timeline};
    Instance<PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2")(native.physical, &features);
    id = id && id_features.presentId && wait_features.presentWait;
    timing = has(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
    hdr = has(VK_EXT_HDR_METADATA_EXTENSION_NAME);
    const bool host = mode.starts_with(L"host");
    std::vector<std::string> required{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    if (khr_timeline) {
      if (!has(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME) || !timeline.timelineSemaphore) {
        throw std::runtime_error("Vulkan 1.1 device lacks KHR timeline semaphore support");
      }
      required.emplace_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
    }
    if (!host) {
      required.emplace_back(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
      required.emplace_back(VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME);
    }
    if (id) {
      required.emplace_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
      required.emplace_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
    } else {
      timeline.pNext = nullptr;
    }
    if (timing) {
      required.emplace_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
    }
    if (hdr) {
      required.emplace_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
    }
    if (!host && !timeline.timelineSemaphore) throw std::runtime_error("timeline semaphores missing");
    const float priority = 1.f;
    const VkDeviceQueueCreateInfo queue{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = native.queue_family,
        .queueCount = 1, .pQueuePriorities = &priority};
    const void* feature_chain = &timeline;
    if (host && !khr_timeline && mode != L"host-batch-retire") {
      feature_chain = (id ? &id_features : nullptr);
    }
    const VkDeviceCreateInfo create{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = feature_chain,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue};
    device_selection::DeviceCreation prepared(create);
    prepared.AddExtensions(required, available);
    using Queues = device_selection::PresentationQueues;
    prepared.ReservePresentationQueues(props, host ? Queues::NONE : Queues::PRESENT_AND_ACQUIRE);
    if (!prepared.unavailable.empty()) throw std::runtime_error("required external/WSI extensions missing");
    Require(Instance<PFN_vkCreateDevice>("vkCreateDevice")(native.physical, &prepared.info, nullptr, &native.device), "device create");
    if (khr_timeline) {
      const bool core_wait = native.device_proc(native.device, "vkWaitSemaphores") != nullptr;
      const bool core_count = native.device_proc(native.device, "vkGetSemaphoreCounterValue") != nullptr;
      const bool khr_wait = native.device_proc(native.device, "vkWaitSemaphoresKHR") != nullptr;
      const bool khr_count = native.device_proc(native.device, "vkGetSemaphoreCounterValueKHR") != nullptr;
      std::printf("timeline_api=1.1 wait_core=%d count_core=%d wait_khr=%d count_khr=%d\n",
          int(core_wait), int(core_count), int(khr_wait), int(khr_count));
      std::fflush(stdout);
      if (!khr_wait || !khr_count) throw std::runtime_error("Enabled Vulkan timeline KHR entry points are missing");
    }
    const auto get_queue = Device<PFN_vkGetDeviceQueue>("vkGetDeviceQueue");
    get_queue(native.device, native.queue_family, 0, &native.game_queue);
    if (!host) {
      get_queue(native.device, native.queue_family, prepared.present_index, &native.present_queue);
      get_queue(native.device, native.queue_family, prepared.acquire_index, &native.acquire_queue);
    }
    uint32_t formats_count = 0;
    const auto formats = Instance<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>("vkGetPhysicalDeviceSurfaceFormatsKHR");
    Require(formats(native.physical, surface, &formats_count, nullptr), "surface formats count");
    std::vector<VkSurfaceFormatKHR> list(formats_count);
    Require(formats(native.physical, surface, &formats_count, list.data()), "surface formats list");
    const auto selected_format = (mode.ends_with(L"pq") ? VK_FORMAT_A2B10G10R10_UNORM_PACK32
        : mode.ends_with(L"scrgb") ? VK_FORMAT_R16G16B16A16_SFLOAT
        : mode.ends_with(L"bgra") ? VK_FORMAT_B8G8R8A8_UNORM
        : mode.ends_with(L"srgb") ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM);
    const auto selected_space = (mode.ends_with(L"pq") ? VK_COLOR_SPACE_HDR10_ST2084_EXT
        : mode.ends_with(L"scrgb") ? VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
    for (const auto& candidate : list) {
      std::printf("surface_format=%d color_space=%d\n", candidate.format, candidate.colorSpace);
      if (candidate.format == selected_format && candidate.colorSpace == selected_space) {
        color = candidate;
      }
    }
    if (color.format == VK_FORMAT_UNDEFINED && mode.empty()) {
      for (const auto& candidate : list) {
        if (candidate.format == VK_FORMAT_B8G8R8A8_UNORM && candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
          color = candidate;
          break;
        }
      }
    }
    if (color.format == VK_FORMAT_UNDEFINED) throw std::runtime_error("requested backbuffer format/color space is not supported by current monitor");
  }

  ~VulkanWindow() {
    if (native.device != VK_NULL_HANDLE) {
      Device<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(native.device);
      Device<PFN_vkDestroyDevice>("vkDestroyDevice")(native.device, nullptr);
    }
    if (surface != VK_NULL_HANDLE) {
      Instance<PFN_vkDestroySurfaceKHR>("vkDestroySurfaceKHR")(native.instance, surface, nullptr);
    }
    if (hwnd != nullptr) {
      DestroyWindow(hwnd);
      UnregisterClassW(L"NexusTemporalVulkanWindowTest", GetModuleHandleW(nullptr));
    }
    if (native.instance != VK_NULL_HANDLE) {
      Instance<PFN_vkDestroyInstance>("vkDestroyInstance")(native.instance, nullptr);
    }
    if (loader != nullptr) {
      FreeLibrary(loader);
    }
  }
};

struct LocalImage {
  VulkanWindow* window;
  VkImage handle = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;

  LocalImage(VulkanWindow* owner, VkFormat format) : window(owner) {
    const VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = format, .extent = {owner->extent.width, owner->extent.height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    Require(window->Device<PFN_vkCreateImage>("vkCreateImage")(window->native.device, &info, nullptr, &handle), "create guide image");
    VkMemoryRequirements need{};
    window->Device<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(window->native.device, handle, &need);
    VkPhysicalDeviceMemoryProperties memory_types{};
    window->Instance<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties")(window->native.physical, &memory_types);
    uint32_t type = UINT32_MAX;
    for (uint32_t index = 0; index < memory_types.memoryTypeCount; ++index) {
      if ((need.memoryTypeBits & (1u << index)) != 0
          && (memory_types.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
        type = index;
        break;
      }
    }
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = need.size, .memoryTypeIndex = type};
    Require(window->Device<PFN_vkAllocateMemory>("vkAllocateMemory")(window->native.device, &allocation, nullptr, &memory), "allocate guide image");
    Require(window->Device<PFN_vkBindImageMemory>("vkBindImageMemory")(window->native.device, handle, memory, 0), "bind guide image");
  }
  ~LocalImage() {
    window->Device<PFN_vkDestroyImage>("vkDestroyImage")(window->native.device, handle, nullptr);
    window->Device<PFN_vkFreeMemory>("vkFreeMemory")(window->native.device, memory, nullptr);
  }
};

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc < 5) throw std::runtime_error("Usage: VulkanWindowTests sdk-module estimator-module shader [assets]");
    Microsoft::WRL::ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
    }
    const auto sdk_module = LoadLibraryW(argv[1]);
    const auto backend_module = LoadLibraryW(argv[2]);
    if (!sdk_module || !backend_module) throw std::runtime_error("A production DLL did not load");
    const auto query = reinterpret_cast<vk::QuerySdkApi>(GetProcAddress(sdk_module, "NexusTemporalQueryVulkanSdk"));
    vk::SdkApi api;
    if (!query || !query(&api)) throw std::runtime_error("SDK WSI ABI missing");
    const auto function = [&](const char* name) { return GetProcAddress(backend_module, name); };
    const vk::EstimatorApi estimator_api{
        .create = reinterpret_cast<backend::CreateDx12Fn>(function("NexusTemporalCreateDx12")),
        .record = reinterpret_cast<backend::RecordDx12Fn>(function("NexusTemporalRecordDx12")),
        .commit = reinterpret_cast<backend::CommitDx12Fn>(function("NexusTemporalCommitDx12")),
        .destroy = reinterpret_cast<backend::DestroyDx12Fn>(function("NexusTemporalDestroyDx12"))};
    const vk::GeneratorApi generator_api{
        .create = reinterpret_cast<backend::CreateGeneratorDx12Fn>(function("NexusTemporalCreateGeneratorDx12")),
        .record = reinterpret_cast<backend::RecordGeneratorDx12Fn>(function("NexusTemporalRecordGeneratorDx12")),
        .destroy = reinterpret_cast<backend::DestroyGeneratorDx12Fn>(function("NexusTemporalDestroyGeneratorDx12"))};
    std::ifstream file(argv[3], std::ios::binary);
    const std::vector<char> shader((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (shader.empty()) throw std::runtime_error("The production guide shader did not load");
    const std::wstring_view mode = (argc > 5 ? argv[5] : L"");
    const bool recreate = mode.starts_with(L"host-rebuild");
    const uint32_t cycles = (recreate ? 2u : 1u);
    for (uint32_t cycle = 1; cycle <= cycles; ++cycle) {
      const auto snapshot = [&](int*) {
        if (!recreate) return;
        wchar_t executable[32768]{};
        if (GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable))) == 0) return;
        const auto folder = std::filesystem::path(executable).parent_path();
        std::error_code error;
        std::filesystem::copy_file(folder / L"ReShade.log",
            folder / (std::wstring(L"instance-") + std::to_wstring(cycle) + L".reshade.log"),
            std::filesystem::copy_options::overwrite_existing, error);
      };
      int cycle_owner = 0;
      const std::unique_ptr<int, decltype(snapshot)> after_window(&cycle_owner, snapshot);
      VulkanWindow window(mode);
      const auto& native = window.native;
      VkSurfaceCapabilitiesKHR caps{};
      Require(window.Instance<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>("vkGetPhysicalDeviceSurfaceCapabilitiesKHR")(
          native.physical, window.surface, &caps), "surface caps");
      const auto extent = window.extent;
      const VkSwapchainCreateInfoKHR create{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
          .surface = window.surface, .minImageCount = std::max(3u, caps.minImageCount),
          .imageFormat = window.color.format, .imageColorSpace = window.color.colorSpace,
          .imageExtent = extent, .imageArrayLayers = 1,
          .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
          .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = caps.currentTransform,
          .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE};
      if (mode == L"host-batch" || mode == L"host-batch-retire") {
        const bool retire_one = mode == L"host-batch-retire";
        struct Chain {
          VkSurfaceKHR surface = VK_NULL_HANDLE;
          VkSwapchainKHR handle = VK_NULL_HANDLE;
          std::vector<VkImage> images;
          std::vector<VkImageLayout> layouts;
          VkFence acquire = VK_NULL_HANDLE;
        };
        const auto device = native.device;
        const auto create_chain = window.Device<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR");
        const auto get_images = window.Device<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
        const auto acquire = window.Device<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR");
        const auto present = window.Device<PFN_vkQueuePresentKHR>("vkQueuePresentKHR");
        const auto create_fence = window.Device<PFN_vkCreateFence>("vkCreateFence");
        const auto wait_fence = window.Device<PFN_vkWaitForFences>("vkWaitForFences");
        const auto reset_fence = window.Device<PFN_vkResetFences>("vkResetFences");
        const auto app = GetModuleHandleW(nullptr);
        HWND second = CreateWindowExW(WS_EX_NOACTIVATE, L"NexusTemporalVulkanWindowTest", L"Nexus Vulkan batch B",
            WS_OVERLAPPEDWINDOW, 708, 32, 640, 360, nullptr, nullptr, app, nullptr);
        if (second == nullptr) throw std::runtime_error("second native window could not be created");
        RECT frame_size{0, 0, static_cast<LONG>(extent.width), static_cast<LONG>(extent.height)};
        AdjustWindowRect(&frame_size, WS_OVERLAPPEDWINDOW, FALSE);
        SetWindowPos(second, nullptr, 0, 0, frame_size.right - frame_size.left, frame_size.bottom - frame_size.top,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(second, SW_SHOWNOACTIVATE);
        std::array<Chain, 2> chains;
        chains[0].surface = window.surface;
        const VkWin32SurfaceCreateInfoKHR win32{.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
            .hinstance = app, .hwnd = second};
        Require(window.Instance<PFN_vkCreateWin32SurfaceKHR>("vkCreateWin32SurfaceKHR")(
            native.instance, &win32, nullptr, &chains[1].surface), "second native surface");
        constexpr uint64_t frames = 72;
        std::array<VkSemaphore, frames> frame_signals{};
        VkCommandPool pool = VK_NULL_HANDLE;
        VkFence rendered = VK_NULL_HANDLE;
        const auto retire = [&](int*) {
          window.Device<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(device);
          const auto destroy_fence = window.Device<PFN_vkDestroyFence>("vkDestroyFence");
          const auto destroy_chain = window.Device<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR");
          for (auto& chain : chains) {
            if (chain.acquire != VK_NULL_HANDLE) {
              destroy_fence(device, chain.acquire, nullptr);
            }
            if (chain.handle != VK_NULL_HANDLE) {
              destroy_chain(device, chain.handle, nullptr);
            }
          }
          if (rendered != VK_NULL_HANDLE) {
            destroy_fence(device, rendered, nullptr);
          }
          if (pool != VK_NULL_HANDLE) {
            window.Device<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device, pool, nullptr);
          }
          const auto destroy_semaphore = window.Device<PFN_vkDestroySemaphore>("vkDestroySemaphore");
          for (const auto signal : frame_signals) {
            if (signal != VK_NULL_HANDLE) {
              destroy_semaphore(device, signal, nullptr);
            }
          }
          window.Instance<PFN_vkDestroySurfaceKHR>("vkDestroySurfaceKHR")(native.instance, chains[1].surface, nullptr);
          DestroyWindow(second);
        };
        int owner = 0;
        const std::unique_ptr<int, decltype(retire)> release(&owner, retire);
        VkSwapchainKHR swapchains[2]{};
        const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        for (uint32_t i = 0; i < chains.size(); ++i) {
          auto& chain = chains[i];
          auto info = create;
          info.surface = chain.surface;
          Require(create_chain(device, &info, nullptr, &chain.handle), "cached create for a batch member");
          swapchains[i] = chain.handle;
          uint32_t count = 0;
          Require(get_images(device, chain.handle, &count, nullptr), "batch member image count");
          chain.images.resize(count);
          chain.layouts.resize(count, VK_IMAGE_LAYOUT_UNDEFINED);
          Require(get_images(device, chain.handle, &count, chain.images.data()), "batch member images");
          Require(create_fence(device, &fence, nullptr, &chain.acquire), "batch member acquire fence");
        }
        Require(create_fence(device, &fence, nullptr, &rendered), "batch source submit fence");
        const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        const auto create_semaphore = window.Device<PFN_vkCreateSemaphore>("vkCreateSemaphore");
        for (auto& signal : frame_signals) {
          Require(create_semaphore(device, &semaphore, nullptr, &signal), "batch independent binary signal");
        }
        const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = native.queue_family};
        Require(window.Device<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device, &pool_info, nullptr, &pool), "batch app pool");
        const VkCommandBufferAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkCommandBuffer command = VK_NULL_HANDLE;
        Require(window.Device<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, &allocate, &command), "batch app commands");
        const auto barrier = window.Device<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
        const auto render = [&](VkCommandBuffer commands, uint32_t i, uint32_t index, uint64_t n) {
          auto& chain = chains[i];
          VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = chain.layouts[index],
              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
              .image = chain.images[index], .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
          barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              0, 0, nullptr, 0, nullptr, 1, &image);
          const VkClearColorValue color{{0.1f + 0.2f * static_cast<float>(i),
              0.2f + 0.01f * static_cast<float>(n), 0.7f - 0.3f * static_cast<float>(i), 1.f}};
          window.Device<PFN_vkCmdClearColorImage>("vkCmdClearColorImage")(commands, image.image,
              image.newLayout, &color, 1, &image.subresourceRange);
          image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          image.dstAccessMask = 0;
          image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
          image.newLayout = chain.layouts[index] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
          barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
              0, 0, nullptr, 0, nullptr, 1, &image);
        };
        uint32_t first_open = 0;
        for (uint64_t n = 1; n <= frames; ++n) {
          MSG message;
          while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
          }
          uint32_t indices[2]{};
          for (uint32_t i = first_open; i < chains.size(); ++i) {
            const auto& chain = chains[i];
            Require(reset_fence(device, 1, &chain.acquire), "reset acquire fence");
            Require(acquire(device, chain.handle, UINT64_MAX, VK_NULL_HANDLE, chain.acquire, &indices[i]), "cached batch acquire");
            Require(wait_fence(device, 1, &chain.acquire, VK_TRUE, 2'000'000'000ull), "wait batch acquire");
          }
          if (n > 1) {
            Require(wait_fence(device, 1, &rendered, VK_TRUE, 2'000'000'000ull), "batch command retired");
            Require(reset_fence(device, 1, &rendered), "reset batch submit fence");
          }
          Require(window.Device<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(command, 0), "reset batch app buffer");
          const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
          Require(window.Device<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command, &begin), "begin batch app buffer");
          for (uint32_t i = first_open; i < chains.size(); ++i) {
            render(command, i, indices[i], n);
          }
          Require(window.Device<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command), "end batch application buffer");
          const auto* signal = &frame_signals[n - 1];
          const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
              .commandBufferCount = 1, .pCommandBuffers = &command, .signalSemaphoreCount = 1, .pSignalSemaphores = signal};
          Require(window.Device<PFN_vkQueueSubmit>("vkQueueSubmit")(native.game_queue, 1, &submit, rendered), "submit both sources once");
          const uint64_t ids[]{n, n + 1000};
          const VkPresentIdKHR count_ids{.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR,
              .swapchainCount = 2 - first_open, .pPresentIds = ids + first_open};
          VkResult results[2]{VK_NOT_READY, VK_NOT_READY};
          const VkPresentInfoKHR info{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = (window.id ? &count_ids : nullptr),
              .waitSemaphoreCount = 1, .pWaitSemaphores = signal,
              .swapchainCount = 2 - first_open, .pSwapchains = swapchains + first_open,
              .pImageIndices = indices + first_open, .pResults = results + first_open};
          Require(present(native.game_queue, &info), "cached real batch present");
          for (uint32_t i = first_open; i < chains.size(); ++i) {
            Require(results[i], "individual batch member result routed");
          }
          if (retire_one && n == 36) {
#if __has_include(<reshade.hpp>)
            if (!window.id) throw std::runtime_error("independent A and B native endpoint IDs unavailable");
            const auto wait_present = window.Device<PFN_vkWaitForPresentKHR>("vkWaitForPresentKHR");
            Require(wait_present(device, swapchains[0], ids[0], 2'000'000'000ull), "A already presented before retirement");
            Require(wait_present(device, swapchains[1], ids[1], 2'000'000'000ull), "B previous source displayed");
            Require(wait_fence(device, 1, &rendered, VK_TRUE, 2'000'000'000ull), "all unchanged preceding application work completed");

            uint32_t other_index = 0;
            Require(reset_fence(device, 1, &chains[1].acquire), "reset next B acquire");
            Require(acquire(device, chains[1].handle, UINT64_MAX, VK_NULL_HANDLE, chains[1].acquire, &other_index), "acquire actual delayed B");
            Require(wait_fence(device, 1, &chains[1].acquire, VK_TRUE, 2'000'000'000ull), "wait for actual B image");
            VkCommandBuffer other_commands = VK_NULL_HANDLE;
            Require(window.Device<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, &allocate, &other_commands), "allocate delayed B command");
            Require(window.Device<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(other_commands, &begin), "begin delayed B draw");
            render(other_commands, 1, other_index, n + 1);
            Require(window.Device<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(other_commands), "record delayed B draw");

            VkSemaphore delayed = VK_NULL_HANDLE;
            VkFence delivered = VK_NULL_HANDLE;
            const VkSemaphoreTypeCreateInfo type{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
            const VkSemaphoreCreateInfo gate_info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
            Require(create_semaphore(device, &gate_info, nullptr, &delayed), "owner B timeline");
            Require(create_fence(device, &fence, nullptr, &delivered), "owner B completion");
            const uint64_t release_value = 1, binary_value = 0;
            const VkTimelineSemaphoreSubmitInfo payload{.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &release_value,
                .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &binary_value};
            const VkPipelineStageFlags wait_all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            const auto& b_signal = frame_signals[n];
            const VkSubmitInfo delayed_work{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &payload,
                .waitSemaphoreCount = 1, .pWaitSemaphores = &delayed, .pWaitDstStageMask = &wait_all,
                .commandBufferCount = 1, .pCommandBuffers = &other_commands, .signalSemaphoreCount = 1, .pSignalSemaphores = &b_signal};
            BatchRetirementProbe probe{.target = swapchains[0], .queue = native.game_queue,
                .submit = window.Device<PFN_vkQueueSubmit>("vkQueueSubmit"), .request = &delayed_work, .done = delivered};
            const auto reshade_module = GetModuleHandleW(L"ReShade64.dll");
            if (!reshade::register_addon(GetModuleHandleW(nullptr), reshade_module)) throw std::runtime_error("attach fixture's public ReShade observer");
            reshade::register_event<reshade::addon_event::destroy_swapchain>(DelayOtherWindowAtDestroy);
            retirement_probe = &probe;
            HANDLE permit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (permit == nullptr) throw std::runtime_error("fixture timeline host event");
            std::atomic_bool early_release{false};
            std::atomic<VkResult> signal_status{VK_NOT_READY};
            const auto signal_cpu = window.Device<PFN_vkSignalSemaphore>("vkSignalSemaphore");
            std::jthread release_b([&] {
              early_release.store(WaitForSingleObject(permit, 750) != WAIT_OBJECT_0);
              const VkSemaphoreSignalInfo signal_info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
                  .semaphore = delayed, .value = release_value};
              signal_status.store(signal_cpu(device, &signal_info));
            });
            window.Device<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR")(device, chains[0].handle, nullptr);
            chains[0].handle = VK_NULL_HANDLE;
            const auto b_before = window.Device<PFN_vkGetFenceStatus>("vkGetFenceStatus")(device, delivered);
            SetEvent(permit);
            release_b.join();
            CloseHandle(permit);
            retirement_probe = nullptr;
            reshade::unregister_event<reshade::addon_event::destroy_swapchain>(DelayOtherWindowAtDestroy);
            reshade::unregister_addon(GetModuleHandleW(nullptr), reshade_module);
            Require(probe.queued, "B was actually queued after host runtime reset");
            Require(signal_status.load(), "release only window B");
            Require(wait_fence(device, 1, &delivered, VK_TRUE, 2'000'000'000ull), "B gated draw completed after A retired");
            window.Device<PFN_vkDestroyFence>("vkDestroyFence")(device, delivered, nullptr);
            window.Device<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device, delayed, nullptr);

            const uint64_t b_id = n + 1001;
            const VkPresentIdKHR resumed_id{.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .swapchainCount = 1, .pPresentIds = &b_id};
            const VkPresentInfoKHR resumed{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = &resumed_id,
                .waitSemaphoreCount = 1, .pWaitSemaphores = &b_signal, .swapchainCount = 1,
                .pSwapchains = swapchains + 1, .pImageIndices = &other_index};
            Require(present(native.game_queue, &resumed), "present the actual delayed B after A destroy");
            Require(wait_present(device, swapchains[1], b_id, 2'000'000'000ull), "driver observed continued B present ID");
            std::printf("vulkan_scoped_retire A_id=%llu delayed_B_id=%llu B_at_A_exit=%d fallback_host_release=%d\n",
                static_cast<unsigned long long>(ids[0]), static_cast<unsigned long long>(b_id), b_before, int(early_release.load()));
            if (early_release.load() || b_before != VK_NOT_READY) throw std::runtime_error("A retirement waited for unrelated B GPU work");
            first_open = 1;
            ++n;
#else
            throw std::runtime_error("ReShade public header needed for the actual retirement fixture");
#endif
          }
          Sleep(24);
        }
        if (window.id) {
          const auto wait = window.Device<PFN_vkWaitForPresentKHR>("vkWaitForPresentKHR");
          if (!retire_one) {
            Require(wait(device, swapchains[0], frames, 2'000'000'000ull), "first exact driver ID from shared batch");
          }
          Require(wait(device, swapchains[1], frames + 1000, 2'000'000'000ull), "second exact driver ID from shared batch");
        }
        std::printf("host_batch_count=%llu native_windows=2 original_waits_per_batch=1 driver_ids=%d\n",
            static_cast<unsigned long long>(frames), int(window.id));
        std::fflush(stdout);
        continue;
      }
      if (mode.starts_with(L"host")) {
        const bool effects_marker = mode.starts_with(L"host-fx");
        const bool implicit_layout = mode.starts_with(L"host-rp") || effects_marker;
        VkRenderPass render_pass = VK_NULL_HANDLE;
        std::vector<VkImageView> rendered_views;
        std::vector<VkFramebuffer> framebuffers;
        if (implicit_layout) {
          const VkAttachmentDescription attachment{
              .format = window.color.format, .samples = VK_SAMPLE_COUNT_1_BIT,
              .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
              .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
              .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
          const VkAttachmentReference target{.attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
          const VkSubpassDescription subpass{.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
              .colorAttachmentCount = 1, .pColorAttachments = &target};
          const VkRenderPassCreateInfo info{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
              .attachmentCount = 1, .pAttachments = &attachment, .subpassCount = 1, .pSubpasses = &subpass};
          Require(window.Device<PFN_vkCreateRenderPass>("vkCreateRenderPass")(native.device, &info, nullptr, &render_pass),
              "host render pass before its first swapchain");
        }
        auto create_native = window.Device<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR");
        auto images_native = window.Device<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
        auto acquire_native = window.Device<PFN_vkAcquireNextImage2KHR>("vkAcquireNextImage2KHR");
        auto acquire_legacy = window.Device<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR");
        auto present_native = window.Device<PFN_vkQueuePresentKHR>("vkQueuePresentKHR");
        VkSwapchainKHR real = VK_NULL_HANDLE;
        Require(create_native(native.device, &create, nullptr, &real), "host cached swapchain create");
        const auto release = [&](VkSwapchainKHR_T* chain) {
          window.Device<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(native.device);
          window.Device<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR")(native.device, chain, nullptr);
        };
        std::unique_ptr<VkSwapchainKHR_T, decltype(release)> output(real, release);
        uint32_t count = 0;
        Require(images_native(native.device, real, &count, nullptr), "host image count");
        std::vector<VkImage> slots(count);
        Require(images_native(native.device, real, &count, slots.data()), "host game-visible images");
        if (implicit_layout) {
          rendered_views.resize(count);
          framebuffers.resize(count);
          for (uint32_t i = 0; i < count; ++i) {
            const VkImageViewCreateInfo view{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = slots[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = window.color.format,
                .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
            Require(window.Device<PFN_vkCreateImageView>("vkCreateImageView")(native.device, &view, nullptr, &rendered_views[i]),
                "ordinary host swapchain attachment");
            const VkFramebufferCreateInfo framebuffer{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                .renderPass = render_pass, .attachmentCount = 1, .pAttachments = &rendered_views[i],
                .width = extent.width, .height = extent.height, .layers = 1};
            Require(window.Device<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(native.device, &framebuffer, nullptr, &framebuffers[i]),
                "ordinary host framebuffer");
          }
        }
        if (window.hdr && window.color.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
          const VkHdrMetadataEXT metadata{.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
              .displayPrimaryRed = {0.708f, 0.292f}, .displayPrimaryGreen = {0.170f, 0.797f},
              .displayPrimaryBlue = {0.131f, 0.046f}, .whitePoint = {0.3127f, 0.3290f},
              .maxLuminance = 1000.f, .minLuminance = 0.005f, .maxContentLightLevel = 600.f, .maxFrameAverageLightLevel = 400.f};
          window.Device<PFN_vkSetHdrMetadataEXT>("vkSetHdrMetadataEXT")(native.device, 1, &real, &metadata);
        }
        std::vector<VkImageLayout> layouts(count, VK_IMAGE_LAYOUT_UNDEFINED);
        VkBuffer marker_buffer = VK_NULL_HANDLE;
        VkDeviceMemory marker_memory = VK_NULL_HANDLE;
        void* marker_bytes = nullptr;
        bool observed_effect = false;
        if (effects_marker) {
          const VkBufferCreateInfo buffer{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4,
              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
          Require(window.Device<PFN_vkCreateBuffer>("vkCreateBuffer")(native.device, &buffer, nullptr, &marker_buffer), "effect marker readback");
          VkMemoryRequirements need{};
          window.Device<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(native.device, marker_buffer, &need);
          VkPhysicalDeviceMemoryProperties types{};
          window.Instance<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties")(native.physical, &types);
          constexpr auto host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
          uint32_t type = UINT32_MAX;
          for (uint32_t i = 0; i < types.memoryTypeCount; ++i) {
            if ((need.memoryTypeBits & (1u << i)) != 0 && (types.memoryTypes[i].propertyFlags & host) == host) {
              type = i;
              break;
            }
          }
          if (type == UINT32_MAX) throw std::runtime_error("no coherent host marker readback");
          const VkMemoryAllocateInfo memory{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
              .allocationSize = need.size, .memoryTypeIndex = type};
          Require(window.Device<PFN_vkAllocateMemory>("vkAllocateMemory")(native.device, &memory, nullptr, &marker_memory), "allocate marker readback");
          Require(window.Device<PFN_vkBindBufferMemory>("vkBindBufferMemory")(native.device, marker_buffer, marker_memory, 0), "bind marker readback");
          Require(window.Device<PFN_vkMapMemory>("vkMapMemory")(native.device, marker_memory, 0, 4, 0, &marker_bytes), "map marker readback");
        }
        const VkCommandPoolCreateInfo pool_info{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = native.queue_family};
        VkCommandPool pool = VK_NULL_HANDLE;
        Require(window.Device<PFN_vkCreateCommandPool>("vkCreateCommandPool")(native.device, &pool_info, nullptr, &pool), "host source pool");
        const VkCommandBufferAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkCommandBuffer command = VK_NULL_HANDLE;
        Require(window.Device<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(native.device, &allocate, &command), "host source buf");
        const VkFenceCreateInfo fence_info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence acquire = VK_NULL_HANDLE, rendered = VK_NULL_HANDLE;
        const auto create_fence = window.Device<PFN_vkCreateFence>("vkCreateFence");
        Require(create_fence(native.device, &fence_info, nullptr, &acquire), "host acquisition fence");
        Require(create_fence(native.device, &fence_info, nullptr, &rendered), "host producer fence");
        std::vector<VkSemaphore> ready(count, VK_NULL_HANDLE);
        const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (auto& slot_signal : ready) {
          Require(window.Device<PFN_vkCreateSemaphore>("vkCreateSemaphore")(native.device, &semaphore, nullptr, &slot_signal),
              "host per-image producer wait");
        }
        const uint64_t samples = (recreate ? 72 : 135);
        for (uint64_t frame = 1; frame <= samples; ++frame) {
          MSG message;
          while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
          }
          VkDevice const device = native.device;
          const auto reset = window.Device<PFN_vkResetFences>("vkResetFences");
          const auto wait = window.Device<PFN_vkWaitForFences>("vkWaitForFences");
          Require(reset(device, 1, &acquire), "reset host acquire");
          uint32_t index = 0;
          if (acquire_native != nullptr && (frame % 2) == 0) {
            const VkAcquireNextImageInfoKHR info{.sType = VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR,
                .swapchain = real, .timeout = UINT64_MAX, .fence = acquire, .deviceMask = 1};
            Require(acquire_native(device, &info, &index), "cached Acquire2");
          } else {
            Require(acquire_legacy(device, real, UINT64_MAX, VK_NULL_HANDLE, acquire, &index), "cached Acquire");
          }
          Require(wait(device, 1, &acquire, VK_TRUE, 4'000'000'000ull), "wait actual acquire");
          if (frame > 1) {
            Require(wait(device, 1, &rendered, VK_TRUE, 4'000'000'000ull), "reuse app command");
            Require(reset(device, 1, &rendered), "reset app GPU fence");
          }
          Require(window.Device<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(command, 0), "reset app command");
          const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
              .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
          Require(window.Device<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command, &begin), "begin app command");
          const bool inspect_fx = effects_marker && !observed_effect && frame >= 35 && layouts[index] == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
          if (inspect_fx) {
            VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = slots[index], .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
            const auto barrier = window.Device<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
            barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
            const VkBufferImageCopy sample{.imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
                .imageOffset = {static_cast<int32_t>(extent.width / 2), static_cast<int32_t>(extent.height / 2), 0},
                .imageExtent = {1, 1, 1}};
            window.Device<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(command, slots[index],
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, marker_buffer, 1, &sample);
            std::swap(image.oldLayout, image.newLayout);
            image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            image.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
            const VkBufferMemoryBarrier visible{.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .buffer = marker_buffer, .size = 4};
            barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                0, 0, nullptr, 1, &visible, 1, &image);
          }
          if (implicit_layout) {
            const VkClearValue background{.color = {{0.07f, 0.12f, 0.16f, 1.f}}};
            const VkRenderPassBeginInfo pass{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                .renderPass = render_pass, .framebuffer = framebuffers[index],
                .renderArea = {.extent = extent}, .clearValueCount = 1, .pClearValues = &background};
            window.Device<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass")(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
            const VkClearAttachment highlights[] = {
                {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0, .clearValue = {.color = {{0.57f, 0.17f, 0.10f, 1.f}}}},
                {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0, .clearValue = {.color = {{0.12f, 0.63f, 0.25f, 1.f}}}},
                {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0, .clearValue = {.color = {{0.38f, 0.12f, 0.79f, 1.f}}}}};
            const VkClearRect rectangles[] = {
                {.rect = {.offset = {static_cast<int32_t>(80 + frame * 2), 68}, .extent = {128, 92}}, .layerCount = 1},
                {.rect = {.offset = {448, 172}, .extent = {108, 120}}, .layerCount = 1},
                {.rect = {.offset = {16, 12}, .extent = {58, 32}}, .layerCount = 1}};
            const auto clear = window.Device<PFN_vkCmdClearAttachments>("vkCmdClearAttachments");
            for (size_t i = 0; i < std::size(highlights); ++i) {
              clear(command, 1, &highlights[i], 1, &rectangles[i]);
            }
            window.Device<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass")(command);
          } else {
            VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = layouts[index],
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = slots[index], .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
            const auto barriers = window.Device<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
            barriers(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
            const float progress = static_cast<float>(frame % 48) / 48.f;
            const VkClearColorValue pixel{{0.1f + 0.7f * progress, 0.21f, 0.73f - 0.5f * progress, 1.f}};
            window.Device<PFN_vkCmdClearColorImage>("vkCmdClearColorImage")(command, slots[index],
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &pixel, 1, &image.subresourceRange);
            image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            image.dstAccessMask = 0;
            image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            image.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            barriers(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
          }
          Require(window.Device<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command), "end app command");
          layouts[index] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
          const VkSubmitInfo submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
              .pCommandBuffers = &command, .signalSemaphoreCount = 1, .pSignalSemaphores = &ready[index]};
          Require(window.Device<PFN_vkQueueSubmit>("vkQueueSubmit")(native.game_queue, 1, &submit, rendered), "app submit");
          if (inspect_fx) {
            Require(wait(device, 1, &rendered, VK_TRUE, 2'000'000'000ull), "GPU marker completed");
            const auto* rgba = static_cast<const uint8_t*>(marker_bytes);
            observed_effect = rgba[0] >= 251 && rgba[1] <= 4 && rgba[2] >= 251;
            if (observed_effect) {
              std::printf("actual_reacquired_after_fx_rgb=%u,%u,%u source_before_fx=1\n", rgba[0], rgba[1], rgba[2]);
            }
          }
          const VkPresentIdKHR present_ids{.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .swapchainCount = 1, .pPresentIds = &frame};
          VkResult chain_result = VK_SUCCESS;
          const VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = window.id ? &present_ids : nullptr,
              .waitSemaphoreCount = 1, .pWaitSemaphores = &ready[index],
              .swapchainCount = 1, .pSwapchains = &real, .pImageIndices = &index, .pResults = &chain_result};
          Require(present_native(native.game_queue, &present), "cached application Present");
          Require(chain_result, "actual chain result");
          Sleep(24);
        }
        if (window.id) {
          Require(window.Device<PFN_vkWaitForPresentKHR>("vkWaitForPresentKHR")(native.device, real, samples, 2'000'000'000ull),
              "driver confirmed last original application ID");
        }
        window.Device<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(native.device);
        if (effects_marker) {
          window.Device<PFN_vkUnmapMemory>("vkUnmapMemory")(native.device, marker_memory);
          window.Device<PFN_vkDestroyBuffer>("vkDestroyBuffer")(native.device, marker_buffer, nullptr);
          window.Device<PFN_vkFreeMemory>("vkFreeMemory")(native.device, marker_memory, nullptr);
          if (!observed_effect) throw std::runtime_error("The real host's effects marker never populated a presented base image");
        }
        for (const auto signal : ready) {
          window.Device<PFN_vkDestroySemaphore>("vkDestroySemaphore")(native.device, signal, nullptr);
        }
        window.Device<PFN_vkDestroyFence>("vkDestroyFence")(native.device, acquire, nullptr);
        window.Device<PFN_vkDestroyFence>("vkDestroyFence")(native.device, rendered, nullptr);
        window.Device<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(native.device, pool, nullptr);
        if (implicit_layout) {
          for (auto framebuffer : framebuffers) {
            window.Device<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer")(native.device, framebuffer, nullptr);
          }
          for (auto view : rendered_views) {
            window.Device<PFN_vkDestroyImageView>("vkDestroyImageView")(native.device, view, nullptr);
          }
          window.Device<PFN_vkDestroyRenderPass>("vkDestroyRenderPass")(native.device, render_pass, nullptr);
        }
        std::printf("host_application_frames=%llu cached_WSI=1 ordinary_present_layout=1 implicit_renderpass=%d engine_queue_count=1"
            " app_requested_external=0 app_requested_timeline=0 driver_id=%d matrix_format=%d instance_cycle=%u\n",
            static_cast<unsigned long long>(samples), int(implicit_layout), int(window.id), window.color.format, cycle);
        std::fflush(stdout);
        continue;
      }
      VkSwapchainKHR real = VK_NULL_HANDLE;
      void* context = nullptr;
      Require(api.create(&native, &create, nullptr, &context, &real), "SDK real window create");
      const auto release = [&](void* owner) {
        api.wait(owner);
        api.destroy(owner);
        api.release_device(native.device);
      };
      std::unique_ptr<void, decltype(release)> present_owner(context, release);
      if (window.hdr && mode == L"pq") {
        const VkHdrMetadataEXT metadata{.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
            .displayPrimaryRed = {0.708f, 0.292f}, .displayPrimaryGreen = {0.170f, 0.797f},
            .displayPrimaryBlue = {0.131f, 0.046f}, .whitePoint = {0.3127f, 0.3290f},
            .maxLuminance = 1000.f, .minLuminance = 0.005f, .maxContentLightLevel = 850.f,
            .maxFrameAverageLightLevel = 350.f};
        api.hdr(context, &metadata);
        std::puts("HDR10 native metadata submitted");
      }
      uint32_t count = 0, driver_count = 0;
      Require(api.images(context, &count, nullptr), "SDK game slots count");
      Require(window.Device<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR")(native.device, real, &driver_count, nullptr), "actual driver's physical chain");
      std::vector<VkImage> slots(count), physical(driver_count);
      std::vector<VkImageLayout> layouts(count, VK_IMAGE_LAYOUT_UNDEFINED);
      Require(api.images(context, &count, slots.data()), "SDK game slots");
      Require(window.Device<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR")(native.device, real, &driver_count, physical.data()), "physical slot list");
      if (std::ranges::any_of(slots, [&](VkImage image) {
            return std::ranges::find(physical, image) != physical.end();
          })) throw std::runtime_error("game and physical SDK slots were not separate");
      std::printf("real_swapchain=%p physical_images=%u game_images=%u\n", real, driver_count, count);

      LocalImage motion(&window, VK_FORMAT_R16G16_SFLOAT), depth(&window, VK_FORMAT_R16_SFLOAT);
      vk::Guides targets{.motion = motion.handle, .depth = depth.handle, .extent = extent};
      vk::Estimator estimator(native, estimator_api, native.game_queue, extent, window.color.format,
          {.data = shader.data(), .size = shader.size()}, argc > 4 ? argv[4] : nullptr);
      const std::filesystem::path fg_dll = std::filesystem::path(argv[4]) / backend::INDEPENDENT_FFX_DX12_DLL;
      const auto dx_space = (mode == L"pq" ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
          : mode == L"scrgb" ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
      vk::Generator generator(&estimator, generator_api, dx_space, fg_dll.c_str());
      const auto create_fence = window.Device<PFN_vkCreateFence>("vkCreateFence");
      const auto acquire_fence_info = VkFenceCreateInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      VkFence acquire = VK_NULL_HANDLE;
      Require(create_fence(native.device, &acquire_fence_info, nullptr, &acquire), "app acquire fence");
      const auto destroy_acquire = [&](VkFence_T* fence) { estimator.destroy_fence(native.device, fence, nullptr); };
      std::unique_ptr<VkFence_T, decltype(destroy_acquire)> acquire_lifetime(acquire, destroy_acquire);
      const auto drop_gpu = [&](int*) { window.Device<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(native.device); };
      int scope = 0;
      const std::unique_ptr<int, decltype(drop_gpu)> gpu_lifetime(&scope, drop_gpu);
      const auto clear = window.Device<PFN_vkCmdClearColorImage>("vkCmdClearColorImage");
      VkCommandBuffer app_commands = VK_NULL_HANDLE;
      const VkCommandBufferAllocateInfo allocate{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
          .commandPool = estimator.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
      Require(estimator.allocate_commands(native.device, &allocate, &app_commands), "allocate source producer commands");
      const bool test_depth_region = mode == L"fsr-depth-region";
      uint64_t ready_count = 0, depth_count = 0;
      uint64_t cropped_ready = 0;
      bool missing_depth_ready = false;
      uint64_t last_present_id = 0;
      for (uint64_t frame = 1; frame <= 120; ++frame) {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
          TranslateMessage(&message);
          DispatchMessageW(&message);
        }
        uint32_t index = 0;
        Require(estimator.reset_fences(native.device, 1, &acquire), "reset app acquire");
        Require(api.acquire(context, UINT64_MAX, VK_NULL_HANDLE, acquire, &index), "app acquire underlying proxy");
        Require(estimator.wait_fences(native.device, 1, &acquire, VK_TRUE, 4'000'000'000ull), "app acquired recycling slot");
        Require(estimator.reset(app_commands, 0), "reset producer commands");
        const VkCommandBufferBeginInfo start{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        Require(estimator.begin(app_commands, &start), "record producer commands");
        VkImageMemoryBarrier image{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = layouts[index], .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = slots[index],
            .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}};
        estimator.barrier(app_commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
        // Fixed deterministic moving color values give real FI inputs. This
        // window probe verifies output logistics; texture accuracy is separate.
        const float phase = static_cast<float>(frame % 60) / 60.f;
        const float hdr_scale = (mode == L"scrgb" ? 4.f : 1.f);
        const VkClearColorValue color{{hdr_scale * (0.20f + 0.5f * phase), 0.25f, 0.65f - 0.3f * phase, 1.f}};
        clear(app_commands, slots[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &image.subresourceRange);
        image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        image.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        image.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        estimator.barrier(app_commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
        Require(estimator.end(app_commands), "close producer commands");
        layouts[index] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        const VkSubmitInfo produced{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &app_commands};
        Require(estimator.submit(native.game_queue, 1, &produced, VK_NULL_HANDLE), "submit genuine input color");
        const bool cropped_view = test_depth_region && frame >= 16 && frame < 48;
        const VkRect2D crop{.offset = {8, 8}, .extent = {extent.width - 16, extent.height - 16}};
        const vk::Source source{.queue = native.game_queue, .color = slots[index], .layout = layouts[index], .extent = extent,
            .format = window.color.format, .color_space = window.color.colorSpace, .source_epoch = 1,
            .source_sequence = frame, .reset = frame == 1 || (test_depth_region && (frame == 16 || frame == 48)),
            .minimum_luminance = (mode == L"pq" ? 0.005f : 0.f), .visible = (cropped_view ? crop : VkRect2D{})};
        const VkPresentIdKHR present_ids{.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .swapchainCount = 1, .pPresentIds = &frame};
        const VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = window.id ? &present_ids : nullptr,
            .swapchainCount = 1, .pSwapchains = &real, .pImageIndices = &index};
        auto estimated = estimator.Record(source, targets, present);
        if (!estimated.guides_submitted) throw std::runtime_error("real Vulkan guide submit declined");
        targets = estimated.guides;
        depth_count += targets.depth_ready;
        const bool missing_depth = test_depth_region && frame == 70;
        if (missing_depth) {
          auto invalid_source = source;
          invalid_source.visible = {.offset = {8, 0}, .extent = extent};
          auto invalid_motion = estimated;
          invalid_motion.dx12.motion = nullptr;
          auto invalid_color = estimated;
          invalid_color.dx12.source_color = nullptr;
          if (!estimated.dx12.motion_ready || generator.Record(invalid_source, estimated, frame, 28.f, false).ready_value != 0
              || generator.Record(source, invalid_motion, frame, 28.f, false).ready_value != 0
              || generator.Record(source, invalid_color, frame, 28.f, false).ready_value != 0) {
            throw std::runtime_error("FSR treated invalid B, M, or an out-of-bounds view as depth-only");
          }
          estimated.dx12.depth_ready = false;
          estimated.dx12.depth = nullptr;
        }
        const auto generated = generator.Record(source, estimated, frame, 28.f, false);
        const bool ready = generated.status == backend::WindowResult::READY;
        ready_count += ready;
        cropped_ready += cropped_view && ready;
        missing_depth_ready |= missing_depth && ready;
        const vk::SdkConfiguration config{.backend_sequence = generated.backend_sequence, .extent = extent,
            .enabled = generated.status == backend::WindowResult::READY,
            .generate = vk::Generator::RecordImport, .context = &generator};
        Require(api.present(context, native.game_queue, &present, &config), "SDK Vulkan window present");
        const auto& guide_slot = estimator.slots[frame % backend::RING_SIZE];
        Require(estimator.wait_fences(native.device, 1, &guide_slot.guides_complete, VK_TRUE, 5'000'000'000ull), "fixture source recycle");
        last_present_id = frame;
        Sleep(24);
      }
      api.wait(context);
      vk::SdkPresentCounts counts;
      api.counts(context, &counts);
      std::printf("real_present_base=%llu generated=%llu FI_READY=%llu depth_sources=%llu native_status=%d\n",
          counts.base, counts.generated, ready_count, depth_count, counts.native_result);
      if (counts.base < 110 || counts.generated == 0 || ready_count == 0 || (!test_depth_region && depth_count == 0)) {
        throw std::runtime_error("actual constructed window did not send FI frames");
      }
      if (test_depth_region) {
        if (cropped_ready == 0 || !missing_depth_ready
            || !backend::fsr_prepare::MatchesRaster(generator.fallback_depth.texture.Get(), extent.width, extent.height)) {
          throw std::runtime_error("FSR failed to prepare a full-raster plane for cropped or missing depth");
        }
        std::printf("fsr_offset_crop_ready=%llu fsr_missing_depth_ready=%d invalid_B_M_rect_rejected=1\n",
            cropped_ready, missing_depth_ready);
      }
      if (window.id) {
        Require(window.Device<PFN_vkWaitForPresentKHR>("vkWaitForPresentKHR")(native.device, real, last_present_id, 2'000'000'000ull),
            "driver confirmed last original base ID");
        std::printf("driver_wait_for_present_id=%llu\n", last_present_id);
      }
      Microsoft::WRL::ComPtr<ID3D12InfoQueue> messages;
      uint32_t errors = 0;
      if (SUCCEEDED(estimator.device.dx12.As(&messages))) {
        for (uint64_t i = 0; i < messages->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
          SIZE_T size = 0;
          messages->GetMessage(i, nullptr, &size);
          std::vector<char> data(size);
          auto* message = reinterpret_cast<D3D12_MESSAGE*>(data.data());
          messages->GetMessage(i, message, &size);
          if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
            std::puts(message->pDescription);
            ++errors;
          }
        }
      }
      std::printf("D3D12_debug_errors=%u\n", errors);
      if (errors != 0) throw std::runtime_error("D3D12 debug errors");
      std::puts("PASS NATIVE_GPU actual Win32 Vulkan window presented base and AMD FI-generated frames");
      return 0;
    }
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
  }
}
