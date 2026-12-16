/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

namespace intel {
namespace sdk = sr::xess::internal;
namespace abi = sr::xess::vk::internal;

struct Provider {
  struct Recommendation {
    sr::RenderExtent nominal{}, minimum{}, maximum{};

    bool operator==(const Recommendation&) const = default;

    bool Contains(sr::RenderExtent size) const {
      return minimum.width <= size.width && size.width <= maximum.width
          && minimum.height <= size.height && size.height <= maximum.height;
    }
  };

  static constexpr uint32_t LOWER_MODE = 102;
  static inline Provider* active = nullptr;
  HMODULE module = nullptr;
  void* context = nullptr;
  const std::shared_ptr<dlaa::RuntimeVk>* runtime = nullptr;
  VkQueryPool statistics = VK_NULL_HANDLE;
  PFN_vkCmdBeginQuery begin = nullptr;
  PFN_vkCmdEndQuery end = nullptr;
  int32_t (*execute)(void*, VkCommandBuffer, const abi::Execution*) = nullptr;
  int32_t (*destroy)(void*) = nullptr;
  sr::provider_resolution::internal::OptimalFn optimal = nullptr;
  uint32_t mode = 0, calls = 0, retirements = 0;
  sr::RenderExtent input{};
  Recommendation baseline{}, lower{};
  std::vector<std::string> required_instance;

  ~Provider() {
    if (module) FreeLibrary(module);
  }

  template <typename Function>
  Function Export(const char* name) const {
    const auto proc = GetProcAddress(module, name);
    if (!proc) throw std::runtime_error(std::string("missing Intel export: ") + name);
    return reinterpret_cast<Function>(proc);
  }

  static void Succeeded(int32_t status, const char* operation) {
    if (status < 0) throw std::runtime_error(std::string(operation) + " XeSS status=" + std::to_string(status));
    if (status > 0) std::cout << "VK_XESS " << operation << " warning=" << status << std::endl;
  }

  static void Merge(std::vector<std::string>& into, uint32_t count, const char* const* names) {
    for (uint32_t i = 0; i < count; ++i) {
      Check(names && names[i] && names[i][0], "valid required XeSS extension");
      if (std::find(into.begin(), into.end(), names[i]) == into.end()) into.emplace_back(names[i]);
    }
  }

  vk_test::ProviderRequirements Load() {
    const auto path = addon::AddonDirectory() / L"libxess.dll";
    module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    Check(module != nullptr, "load isolated Intel Vulkan upscaler");
    std::wstring loaded(32768, L'\0');
    const auto length = GetModuleFileNameW(module, loaded.data(), static_cast<DWORD>(loaded.size()));
    Check(length && length < loaded.size() && std::filesystem::equivalent(loaded.substr(0, length), path),
          "Intel module matches staged libxess.dll");
    struct Version { uint16_t major, minor, patch, reserved; } version{};
    Succeeded(Export<int32_t (*)(Version*)>("xessGetVersion")(&version), "xessGetVersion");
    using Instance = int32_t (*)(uint32_t*, const char* const**, uint32_t*);
    const char* const* names = nullptr;
    uint32_t count = 0, api_version = 0;
    Succeeded(Export<Instance>("xessVKGetRequiredInstanceExtensions")(&count, &names, &api_version),
              "xessVKGetRequiredInstanceExtensions");
    Merge(required_instance, count, names);
    std::cout << "VK_XESS version=" << version.major << '.' << version.minor << '.' << version.patch
              << " instance_extensions=" << count << " minimum_api=" << VK_API_VERSION_MAJOR(api_version)
              << '.' << VK_API_VERSION_MINOR(api_version) << std::endl;
    return {.minimum_api = api_version, .xess_features =
        Export<int32_t (*)(VkInstance, VkPhysicalDevice, void**)>("xessVKGetRequiredDeviceFeatures")};
  }

  void Extensions(VkInstance instance, VkPhysicalDevice physical, std::vector<std::string>& into) const {
    if (!physical) {
      for (const auto& name : required_instance) {
        if (std::find(into.begin(), into.end(), name) == into.end()) into.push_back(name);
      }
      return;
    }
    using Device = int32_t (*)(VkInstance, VkPhysicalDevice, uint32_t*, const char* const**);
    const char* const* names = nullptr;
    uint32_t count = 0;
    Succeeded(Export<Device>("xessVKGetRequiredDeviceExtensions")(instance, physical, &count, &names),
              "xessVKGetRequiredDeviceExtensions");
    Merge(into, count, names);
    std::cout << "VK_XESS device_extensions=" << count << std::endl;
  }

  // Intel does not accept an application proc resolver. Measure actual
  // compute work before and after the replacement on the game's command
  // buffer. Exclude the SR/NR recording itself from both queries.
  static sr::DispatchResult Record(const sr::FrameVk& frame) noexcept {
    if (++active->calls != 1) return sr::DispatchResult::FAILED;
    active->end(frame.command_buffer, active->statistics, 0);
    const auto result = sr::RecordVk(frame, *active->runtime, &probe->list);
    active->begin(frame.command_buffer, active->statistics, 1, 0);
    return result;
  }

  static void Retire(sr::Source source, uintptr_t id) noexcept {
    ++active->retirements;
    sr::RetireVk(source, id);
  }

  Recommendation Size(uint32_t quality) const {
    const sr::RenderExtent display{OUTPUT_W, OUTPUT_H};
    sr::RenderExtent nominal{}, minimum{}, maximum{};
    Succeeded(optimal(context, &display, quality, &nominal, &minimum, &maximum), "xessGetOptimalInputResolution");
    std::cout << "VK_XESS mode=" << quality << " render=" << nominal.width << 'x' << nominal.height
              << " range=" << minimum.width << 'x' << minimum.height << '-' << maximum.width << 'x' << maximum.height
              << " output=" << display.width << 'x' << display.height << std::endl;
    return {nominal, minimum, maximum};
  }

  void Initialize(uint32_t quality) const {
    using Init = int32_t (*)(void*, const sdk::Configuration*);
    const sdk::Configuration config{.output = {OUTPUT_W, OUTPUT_H}, .quality = quality,
                                     .flags = sdk::INVERTED_DEPTH | sdk::AUTO_EXPOSURE};
    Succeeded(Export<Init>("xessVKInit")(context, &config), "xessVKInit");
    Succeeded(Export<int32_t (*)(void*, float, float)>("xessSetVelocityScale")(
                  context, -static_cast<float>(input.width), static_cast<float>(input.height)),
              "xessSetVelocityScale");
    std::cout << "VK_XESS initialized=" << quality << " application_render=" << input.width << 'x' << input.height
              << " output=" << config.output.x << 'x' << config.output.y << std::endl;
  }

  void Open(const std::shared_ptr<dlaa::RuntimeVk>& session) {
    active = this;
    runtime = &session;
    auto& gpu = probe->gpu;
    const VkQueryPoolCreateInfo info{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = 2,
        .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT};
    vk_test::Require(gpu.DeviceProc<PFN_vkCreateQueryPool>("vkCreateQueryPool")(
        gpu.device, &info, nullptr, &statistics), "create XeSS compute query pool");
    begin = gpu.DeviceProc<PFN_vkCmdBeginQuery>("vkCmdBeginQuery");
    end = gpu.DeviceProc<PFN_vkCmdEndQuery>("vkCmdEndQuery");
    using CreateContext = int32_t (*)(VkInstance, VkPhysicalDevice, VkDevice, void**);
    const auto create = Export<CreateContext>("xessVKCreateContext");
    execute = Export<decltype(execute)>("xessVKExecute");
    destroy = Export<decltype(destroy)>("xessDestroyContext");
    optimal = Export<decltype(optimal)>("xessGetOptimalInputResolution");
    sr::enabled = false;
    const auto enabled = []() noexcept { return sr::enabled.load(); };
    Check(sr::xess::vk::Install(module, Record, Retire, enabled)
              && sr::provider_resolution::Install(module, sr::provider_resolution::Kind::XESS, enabled),
          "attach production Intel Vulkan and size hooks");
    Succeeded(create(gpu.instance, gpu.physical, gpu.device, &context), "xessVKCreateContext");
    Check(context != nullptr, "real XeSS context created");
    // XeSS SDK releases have used different quality labels for 1.5x.
    for (const auto candidate : {104u, 103u}) {
      baseline = Size(candidate);
      input = baseline.nominal;
      if (input == sr::RenderExtent{INPUT_W, INPUT_H}) {
        mode = candidate;
        break;
      }
    }
    Check(mode != 0, "find a native 1.5x XeSS mode for the same input and output images");
    lower = Size(LOWER_MODE);
    Initialize(mode);
  }

  void Enable() {
    constexpr auto MODE = sr::GameMode::BALANCED;  // XeSS enum 102, independent of the SDK's nominal scale.
    const auto before = sr::SizeQuerySnapshot(sr::Source::XESS, MODE);
    sr::game_ratios[static_cast<size_t>(MODE)] = 6667;
    sr::enabled = true;
    // Open recorded the SDK's unmodified recommendation before either
    // initialization. Preserve its DRS bounds, including on fallback.
    Check(lower.nominal.width && lower.nominal.height && lower.Contains(lower.nominal)
              && lower.nominal.width < input.width && lower.nominal.height < input.height && lower.Contains(input),
          "XeSS Balanced supports the requested input within its native range");
    const auto changed = Size(LOWER_MODE);
    Check(Size(mode) == baseline, "the adjacent XeSS mode retains its nominal size and dynamic range");
    const auto query = sr::SizeQuerySnapshot(sr::Source::XESS, MODE);
    Check(query.size_queries == before.size_queries + 1 && query.size_mode == static_cast<int>(LOWER_MODE)
              && !query.size_unified && query.size_basis_points == 6667 && query.output == sr::RenderExtent{OUTPUT_W, OUTPUT_H}
              && query.original == lower.nominal && query.returned == changed.nominal
              && query.minimum == lower.minimum && query.maximum == lower.maximum
              && changed.minimum == lower.minimum && changed.maximum == lower.maximum && changed.nominal == input,
          "only the XeSS Balanced recommendation changes, preserving display and DRS bounds");
    // The original XeSS submission has completed and the application has
    // read it back. Reinitialize the same context for the mode just queried.
    input = changed.nominal;
    Initialize(LOWER_MODE);
  }

  void Dispatch(bool original) {
    auto& gpu = probe->gpu;
    auto request = XessFrame();
    request.render = {input.width, input.height};
    request.reset = original;
    calls = 0;
    gpu.DeviceProc<PFN_vkCmdResetQueryPool>("vkCmdResetQueryPool")(gpu.command_buffer, statistics, 0, 2);
    begin(gpu.command_buffer, statistics, 0, 0);
    const auto result = execute(context, gpu.command_buffer, &request);
    end(gpu.command_buffer, statistics, calls ? 1 : 0);
    Succeeded(result, "xessVKExecute");
    Check(calls == (original ? 0u : 1u), "the Intel provider takes exactly one selected execution path");
  }

  void VerifyCompute(bool original) const {
    auto& gpu = probe->gpu;
    uint64_t values[2]{};
    vk_test::Require(gpu.DeviceProc<PFN_vkGetQueryPoolResults>("vkGetQueryPoolResults")(
        gpu.device, statistics, 0, original ? 1 : 2, sizeof(values), values, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT),
        "read XeSS compute statistics after submission fence");
    std::cout << "VK_XESS mapped_to_SR=" << calls << " outside_SR_compute_invocations=" << values[0] << '+'
              << values[1] << std::endl;
    Check(original ? values[0] > 0 : values[0] == 0 && values[1] == 0,
          "the original XeSS dispatch executes only when DLSS is disabled");
  }

  void Destroy() {
    Succeeded(destroy(context), "xessDestroyContext");
    context = nullptr;
    Check(retirements == 1, "Intel context destruction retires exactly one SR stream");
  }

  void Close() {
    if (context && destroy) destroy(context);
    sr::provider_resolution::Uninstall();
    sr::xess::vk::Uninstall();
    if (statistics) {
      auto& gpu = probe->gpu;
      gpu.DeviceProc<PFN_vkDestroyQueryPool>("vkDestroyQueryPool")(gpu.device, statistics, nullptr);
    }
    active = nullptr;
  }
};
}  // namespace intel
