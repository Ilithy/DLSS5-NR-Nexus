/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>

#include <exception>
#include <iostream>
#include <memory>
#include <string_view>
#include <type_traits>

#define NR_NEXUS_TEMPORAL_DXGI_TEST_DIRECT 1
#include "../temporal_dxgi.hpp"
#include "dynamic_fg_policy_cases.hpp"
#include "standalone_vfg_dx11_cases.hpp"
#include "standalone_vfg_fixed_window_cases.hpp"
#include "standalone_vfg_native_intake_cases.hpp"
#include "standalone_vfg_pacing_cases.hpp"
#include "standalone_vfg_same_pair_cases.hpp"
#include "standalone_vfg_window_cases.hpp"

int main(int argc, char** argv) {
  try {
#if defined(NR_NEXUS_DEV_CONTROL)
    if (argc == 3) {
      const std::string_view option = argv[1];
      using standalone_vfg_same_pair_cases::Scenario;
      if (option == "--native-same-pair-async") {
        standalone_vfg_same_pair_cases::Run(argv[2], Scenario::NORMAL);
        return 0;
      }
      if (option == "--native-same-pair-export-failure") {
        standalone_vfg_same_pair_cases::Run(argv[2], Scenario::CUDA_EXPORT_FAILURE);
        return 0;
      }
      if (option == "--native-same-pair-d3d-observation-failure") {
        standalone_vfg_same_pair_cases::Run(argv[2], Scenario::D3D_OBSERVATION_FAILURE);
        return 0;
      }
    }
    if (argc == 3 && std::string_view(argv[1]) == "--native-intake") {
      const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window(
          CreateWindowExW(0, L"STATIC", L"NVIDIA VFG native intake fixture", WS_OVERLAPPEDWINDOW,
                          CW_USEDEFAULT, CW_USEDEFAULT, 980, 590, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
          &DestroyWindow);
      d3d12_test::Check(window != nullptr, "native VFG fixture HWND");
      ShowWindow(window.get(), SW_SHOW);
      standalone_vfg_native_intake_cases::Run(window.get(), argv[2]);
      return 0;
    }
#endif
    const auto mode = (argc == 2 ? std::string_view(argv[1]) : std::string_view{});
    const bool pacing_only = mode == "--pacing-only";
    const bool endpoints_only = mode == "--endpoints-only";
    const bool dx11_bridge_only = mode == "--dx11-bridge-only";
    const bool ordered_input_only = mode == "--ordered-input-only";
    const bool async_intake_only = mode == "--async-intake-only";
    const bool media_only = mode == "--media-only";
    const bool fixed_window_only = mode == "--fixed-window-only";
    const bool double_busy_only = mode == "--double-busy-only";
    const bool cold_clocks_only = mode == "--cold-clocks-only";
    if (argc != 1 && !pacing_only && !endpoints_only && !dx11_bridge_only
        && !ordered_input_only && !async_intake_only && !media_only && !fixed_window_only && !double_busy_only && !cold_clocks_only) {
      std::cerr << "Usage: standalone_vfg_window_tests [--pacing-only | --endpoints-only | --dx11-bridge-only | "
                   "--ordered-input-only | --async-intake-only | --media-only | --fixed-window-only | "
                   "--double-busy-only | --cold-clocks-only]\n";
#if defined(NR_NEXUS_DEV_CONTROL)
      std::cerr << "       standalone_vfg_window_tests --native-same-pair-async <sdk-root>\n"
                   "       standalone_vfg_window_tests --native-same-pair-export-failure <sdk-root>\n"
                   "       standalone_vfg_window_tests --native-same-pair-d3d-observation-failure <sdk-root>\n";
#endif
      return 2;
    }
    if (!endpoints_only && !dx11_bridge_only && !ordered_input_only && !media_only && !fixed_window_only
        && !double_busy_only && !cold_clocks_only) {
      dynamic_fg_policy_cases::Run();
      standalone_vfg_pacing_cases::Run();
      standalone_vfg_window_cases::vfg::WindowPacingFixture::CheckSourceAnchor();
      standalone_vfg_window_cases::vfg::WindowPacingFixture::CheckDynamicFeedback();
      standalone_vfg_window_cases::RunGamePacing();
      standalone_vfg_window_cases::RunStreamlinePhaseWait();
      standalone_vfg_window_cases::RunWorkerPairResults();
      std::cout << "PASS standalone NVIDIA VFG dynamic same-source physical receipt replay evidence=CPU\n";
      std::cout << "PASS standalone NVIDIA VFG source-clock playout evidence=CPU\n";
    }
    if (pacing_only) return 0;
    d3d12_test::Gpu gpu;
    if (argc == 1) {
      standalone_vfg_window_cases::RunColdCalibration(&gpu);
      std::cout << "PASS standalone NVIDIA VFG cold calibration input lifetime evidence=WARP\n";
    }
    if (fixed_window_only || ordered_input_only || async_intake_only || argc == 1) {
      const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> hidden(
          CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"NVIDIA VFG input ordering", WS_POPUP,
                          0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
          &DestroyWindow);
      d3d12_test::Check(hidden != nullptr, "VFG ordered-input hidden HWND");
      using namespace standalone_vfg_window_cases;
      if (fixed_window_only || argc == 1) {
        vfg::WindowPacingFixture::CheckFixedNativeGraphicsContext(&gpu);
        using Scenario = vfg::WindowPacingFixture::Scenario;
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::LONG_BASE_COPY);
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::PENDING_BASE_COPY);
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::PUBLISHED_DURING_BASE_COPY);
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::PUBLISHED_AFTER_DEADLINE);
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::LATE_PHASE_REACHES);
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::LATE_PHASE_MISSES);
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::PAID_VRR_BUSY_BASE);
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::FIXED_TWO_NEXUS);
        vfg::WindowPacingFixture::Run(&gpu, hidden.get(), Scenario::AUTO_TWO_NEXUS);
        std::cout << "PASS standalone NVIDIA VFG fixed-slot liveness and late phase evidence=WARP+MOCK\n";
        if (fixed_window_only) return 0;
      }
      if (!ordered_input_only) {
        vfg::WindowPacingFixture::CheckReusableSourceSnapshots(&gpu);
        vfg::WindowPacingFixture::CheckAsyncDriverResume(&gpu, hidden.get());
        RunAsyncIntake(&gpu, hidden.get());
        RunAsyncIntake(&gpu, hidden.get(), true);
        RunAsyncModelPreparation(&gpu, hidden.get(), AsyncModelCase::DYNAMIC_TWO);
        std::cout << "PASS standalone NVIDIA VFG async original-window intake and dynamic 2x evidence=WARP+MOCK\n";
      }
      if (!async_intake_only) {
        RunPhaseLifecycle(&gpu, hidden.get(), FORMAT, SDR_SPACE, FixtureCase::ORDERED_INPUT);
        std::cout << "PASS standalone NVIDIA VFG input fence behind previous display reads evidence=WARP+MOCK\n";
        RunPhaseLifecycle(&gpu, hidden.get(), FORMAT, SDR_SPACE, FixtureCase::QUEUED_INPUT);
        RunPhaseLifecycle(&gpu, hidden.get(), FORMAT, SDR_SPACE, FixtureCase::FINISHED_INPUT_PENDING);
        std::cout << "PASS standalone NVIDIA VFG queues the next pair behind CUDA retirement evidence=WARP+MOCK\n";
      }
      if (ordered_input_only || async_intake_only) return 0;
    }
    if (!media_only && !double_busy_only && !cold_clocks_only) {
      if (!dx11_bridge_only) standalone_vfg_window_cases::RunCancellableInputWait(&gpu);
      if (endpoints_only) {
        standalone_vfg_window_cases::RunEndpointComparison(&gpu);
        std::cout << "PASS standalone NVIDIA VFG offline endpoint comparison evidence=WARP\n";
        return 0;
      }
      standalone_vfg_dx11_cases::Run(&gpu);
      standalone_vfg_dx11_cases::Run(&gpu, true);
      std::cout << "PASS standalone NVIDIA VFG DX11 Bridge source contract evidence=WARP+MOCK\n";
      if (dx11_bridge_only) return 0;
    }
    const std::unique_ptr<std::remove_pointer_t<HWND>, decltype(&DestroyWindow)> window(
        CreateWindowExW(0, L"STATIC", L"NVIDIA VFG fixture", WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT, CW_USEDEFAULT, 160, 120, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr),
        &DestroyWindow);
    d3d12_test::Check(window != nullptr, "VFG fixture HWND");
    ShowWindow(window.get(), SW_SHOWNOACTIVATE);
    if (double_busy_only) {
      using namespace standalone_vfg_window_cases;
      RunPhaseLifecycle(&gpu, window.get(), FORMAT, SDR_SPACE, FixtureCase::DBL_BUSY);
      return 0;
    }
    if (cold_clocks_only) {
      standalone_vfg_window_cases::RunColdSourceClocks(&gpu, window.get());
      return 0;
    }
    if (media_only) {
      standalone_vfg_window_cases::RunMedia(&gpu, window.get());
      std::cout << "PASS standalone NVIDIA VFG media midpoint evidence=WARP+MOCK\n";
      return 0;
    }
    standalone_vfg_window_cases::Run(&gpu, window.get());
    std::cout << "PASS standalone NVIDIA VFG Streamline evidence=WARP+MOCK color-only complete-group base-only retirement\n";
#if defined(NR_NEXUS_DEV_CONTROL)
    constexpr int dev = 1;
#else
    constexpr int dev = 0;
#endif
    std::cout << "PASS standalone NVIDIA VFG window evidence=WARP+MOCK dev=" << dev
              << " phase-admission base-retry generated-retry nonblocking gui-retirement resize"
                 " gpu-ready-phases media-midpoint source-clock-playout\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    return 1;
  }
}
