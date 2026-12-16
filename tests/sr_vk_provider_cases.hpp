/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

// Only the opt-in provider case receives AMD binaries from the test runner.
// The public backend resolver lets us count the provider's own Vulkan work
// independently of the add-on's dispatch counters and NGX observations.
namespace amd {
namespace abi = sr::ffx::internal;
namespace queries = sr::provider_resolution::internal;
using Query = uint32_t (*)(void**, queries::Header*);

struct Provider {
  static inline Provider* active = nullptr;
  HMODULE loader = nullptr;
  void* context = nullptr;
  abi::DestroyFn destroy = nullptr;
  abi::DispatchApiFn dispatch = nullptr;
  Query query = nullptr;
  PFN_vkGetDeviceProcAddr resolve = nullptr;
  PFN_vkCmdDispatch cmd_dispatch = nullptr;
  PFN_vkCmdDispatchIndirect cmd_indirect = nullptr;
  VkCommandBuffer tracked = VK_NULL_HANDLE;
  const std::shared_ptr<dlaa::RuntimeVk>* runtime = nullptr;
  uint32_t ffx_commands = 0;
  uint32_t replacements = 0;
  uint32_t retirements = 0;
  sr::RenderExtent input{};

  static void VKAPI_CALL Compute(VkCommandBuffer commands, uint32_t x, uint32_t y, uint32_t z) {
    if (commands == active->tracked) ++active->ffx_commands;
    active->cmd_dispatch(commands, x, y, z);
  }

  static void VKAPI_CALL Indirect(VkCommandBuffer commands, VkBuffer buffer, VkDeviceSize offset) {
    if (commands == active->tracked) ++active->ffx_commands;
    active->cmd_indirect(commands, buffer, offset);
  }

  static PFN_vkVoidFunction VKAPI_CALL Resolve(VkDevice device, const char* name) {
    if (std::strcmp(name, "vkCmdDispatch") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&Compute);
    if (std::strcmp(name, "vkCmdDispatchIndirect") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&Indirect);
    return active->resolve(device, name);
  }

  static sr::DispatchResult Record(const sr::FrameVk& frame) noexcept {
    ++active->replacements;
    return sr::RecordVk(frame, *active->runtime, &probe->list);
  }

  static void Retire(sr::Source source, uintptr_t id) noexcept {
    ++active->retirements;
    sr::RetireVk(source, id);
  }

  sr::RenderExtent Size(uint32_t quality) {
    sr::RenderExtent result{};
    queries::SizeQuery request{{queries::GET_SIZE}, {OUTPUT_W, OUTPUT_H}, quality, &result.width, &result.height};
    Check(query(&context, &request.header) == 0 && request.display == sr::RenderExtent{OUTPUT_W, OUTPUT_H},
          "query FFX render resolution without altering display size");
    return result;
  }

  uint64_t SelectVersion(abi::DevicesVk& devices) {
    // The SDK 2.4 loader expects a VkDeviceContext address, not VkDevice.
    uint64_t count = 0;
    struct Versions {
      queries::Header header;
      uint64_t effect;
      void* device;
      uint64_t* count;
      uint64_t* ids;
      const char** names;
    } versions{{4}, abi::CREATE_UPSCALE, &devices, &count};
    auto result = query(nullptr, &versions.header);
    std::cout << "VK_PROVIDER enumerate=" << result << " versions=" << count << std::endl;
    Check(result == 0 && count && count <= 64, "enumerate upscalers supported by this Vulkan device");
    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    versions.ids = ids.data();
    versions.names = names.data();
    result = query(nullptr, &versions.header);
    Check(result == 0 && count && count <= ids.size(), "read Vulkan upscaler provider IDs");
    auto selected = ids.front();
    for (size_t i = 0; i < count; ++i) {
      const std::string_view name = names[i] ? names[i] : "unreported";
      std::cout << "VK_PROVIDER candidate=" << ids[i] << " name=" << name << std::endl;
      if (name.find("3.1.") != std::string_view::npos) selected = ids[i];
    }
    return selected;
  }

  void Open(PFN_vkGetDeviceProcAddr gdpa, const std::shared_ptr<dlaa::RuntimeVk>& session) {
    active = this;
    resolve = gdpa;
    runtime = &session;
    auto& gpu = probe->gpu;
    tracked = gpu.command_buffer;
    cmd_dispatch = gpu.DeviceProc<PFN_vkCmdDispatch>("vkCmdDispatch");
    cmd_indirect = gpu.DeviceProc<PFN_vkCmdDispatchIndirect>("vkCmdDispatchIndirect");
    const auto path = addon::AddonDirectory() / L"amd_fidelityfx_loader_vk.dll";
    loader = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    Check(loader && cmd_dispatch && cmd_indirect, "load isolated AMD Vulkan loader and real dispatch functions");
    const auto create = reinterpret_cast<abi::CreateFn>(GetProcAddress(loader, "ffxCreateContext"));
    destroy = reinterpret_cast<abi::DestroyFn>(GetProcAddress(loader, "ffxDestroyContext"));
    dispatch = reinterpret_cast<abi::DispatchApiFn>(GetProcAddress(loader, "ffxDispatch"));
    query = reinterpret_cast<Query>(GetProcAddress(loader, "ffxQuery"));
    Check(create && dispatch && query && destroy, "resolve public Vulkan FFX API");
    const auto enabled = []() noexcept { return sr::enabled.load(); };
    const auto bypass = [](const sr::FrameDx12&) noexcept { return sr::DispatchResult::BYPASS; };
    Check(sr::ffx::Install(loader, bypass, Retire, enabled, Record, Retire)
              && sr::provider_resolution::Install(loader, sr::provider_resolution::Kind::FFX, enabled),
          "attach production FFX dispatch and query hooks to the real loader");
    sr::enabled = false;
    // SDK 2.4 Vulkan sample chains the current backend, the upscaler
    // header version and (independently) the selected implementation.
    struct Override {
      abi::Header header;
      uint64_t id;
    } selection{{5}};
    struct HeaderVersion {
      abi::Header header;
      uint32_t version;
    } api_version{{0x1000b, &selection.header}, (4u << 22) | (1u << 12) | 2u};
    struct Backend {
      abi::Header header;
      abi::DevicesVk vk;
    } backend{{0x01000003, &api_version.header}, {gpu.device, gpu.physical, Resolve}};
    selection.id = SelectVersion(backend.vk);
    abi::CreateInfo init{.header = {abi::CREATE_UPSCALE, &backend.header},
                         .flags = abi::HDR | abi::AUTO_EXPOSURE | abi::INVERTED_DEPTH,
                         .max_render = {INPUT_W, INPUT_H}, .max_output = {OUTPUT_W, OUTPUT_H}};
    const auto status = create(&context, &init.header, nullptr);
    std::cout << "VK_PROVIDER create=" << status << " selected=" << selection.id << std::endl;
    Check(status == 0 && context, "create AMD Vulkan upscaler context");
    const auto module = GetModuleHandleW(L"amd_fidelityfx_upscaler_vk.dll");
    std::wstring file(32768, L'\0');
    const auto length = module ? GetModuleFileNameW(module, file.data(), static_cast<DWORD>(file.size())) : 0;
    Check(length && length < file.size() && std::filesystem::equivalent(
              file.substr(0, length), path.parent_path() / L"amd_fidelityfx_upscaler_vk.dll"),
          "AMD loader selected the staged Vulkan upscaler");
    struct Version {
      queries::Header header;
      uint64_t id;
      const char* name;
    } version{{6}};
    const auto queried = query(&context, &version.header);
    std::cout << "VK_PROVIDER version_query=" << queried << " id=" << version.id
              << " name=" << (queried == 0 && version.name ? version.name : "unreported") << std::endl;
    Check(queried == 0 && version.id && version.id == selection.id, "read back the selected AMD Vulkan provider");
    input = Size(1);  // FFX Quality
    Check(input == sr::RenderExtent{INPUT_W, INPUT_H}, "original FFX Quality render resolution");
  }

  void Enable() {
    constexpr uint32_t PERFORMANCE = 3, BALANCED = 2;
    constexpr auto MODE = sr::GameMode::PERFORMANCE;
    const auto ratio = [&](uint32_t mode) {
      float result = 0.f;
      queries::RatioQuery request{{queries::GET_RATIO}, mode, &result};
      Check(query(&context, &request.header) == 0 && result >= 1.f, "query the public FFX scale factor");
      return result;
    };
    const auto original = Size(PERFORMANCE);
    const auto original_ratio = ratio(PERFORMANCE);
    const auto balanced = Size(BALANCED);
    const auto balanced_ratio = ratio(BALANCED);
    const auto before = sr::SizeQuerySnapshot(sr::Source::FFX, MODE);
    sr::game_ratios[static_cast<size_t>(MODE)] = 6667;
    sr::enabled = true;
    input = Size(PERFORMANCE);
    const auto scale = ratio(PERFORMANCE);
    Check(Size(BALANCED) == balanced && ratio(BALANCED) == balanced_ratio && balanced != input,
          "FFX Balanced retains both provider answers");
    const auto seen = sr::SizeQuerySnapshot(sr::Source::FFX, MODE);
    std::cout << "VK_PROVIDER performance=" << original.width << 'x' << original.height
              << " basis_points=" << seen.size_basis_points << " returned=" << input.width << 'x' << input.height
              << " ratio=" << original_ratio << "->" << scale << " Balanced=" << balanced.width << 'x' << balanced.height
              << " output=" << seen.output.width << 'x' << seen.output.height << std::endl;
    Check(seen.size_queries == before.size_queries + 1 && seen.size_mode == static_cast<int>(PERFORMANCE)
              && seen.ratio_queries == before.ratio_queries + 1 && seen.ratio_mode == static_cast<int>(PERFORMANCE)
              && !seen.size_unified && !seen.ratio_unified && seen.size_basis_points == 6667 && seen.ratio_basis_points == 6667
              && seen.original_ratio == original_ratio && seen.returned_ratio == scale && original_ratio == 2.f
              && static_cast<uint32_t>(OUTPUT_W / scale) == input.width
              && static_cast<uint32_t>(OUTPUT_H / scale) == input.height
              && seen.output == sr::RenderExtent{OUTPUT_W, OUTPUT_H} && seen.original == original
              && original == sr::RenderExtent{OUTPUT_W / 2, OUTPUT_H / 2}
              && seen.returned == input && input == sr::RenderExtent{INPUT_W, INPUT_H},
          "the FFX Performance size and reciprocal scale agree at the original presentation size");
  }

  void Dispatch(bool original) {
    auto request = FfxFrame();
    request.render = {input.width, input.height};
    request.reset = original;
    const auto calls = replacements;
    ffx_commands = 0;
    const auto result = dispatch(&context, &request.header);
    std::cout << "VK_PROVIDER dispatch=" << result << " AMD_compute=" << ffx_commands
              << " mapped_to_SR=" << replacements - calls << std::endl;
    Check(result == 0 && (original ? ffx_commands && calls == replacements
                                  : !ffx_commands && replacements == calls + 1),
          "the AMD upscaler and DLSS record mutually exclusive GPU work");
  }

  void Destroy() {
    const auto result = destroy(&context, nullptr);
    if (result == 0) context = nullptr;
    Check(result == 0 && retirements == 1, "real FFX Destroy retires exactly one SR stream");
  }

  void Close() {
    if (!loader) return;
    if (context && destroy) destroy(&context, nullptr);
    sr::provider_resolution::Uninstall();
    sr::ffx::Uninstall();
    FreeLibrary(std::exchange(loader, nullptr));
    active = nullptr;
  }
};
}  // namespace amd
