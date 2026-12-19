/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <iostream>
#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

#include "../temporal/standalone_xefg_present_adapter.hpp"
#include "standalone_xefg_owner_cases.hpp"
#include "standalone_xefg_pacing_cases.hpp"
#include "standalone_xefg_handoff_cases.hpp"
#include "standalone_xefg_direct_cases.hpp"
#include "standalone_xefg_relay_lifetime_cases.hpp"
#include "standalone_xefg_sdk_relay_cases.hpp"
#include "standalone_xefg_selection_cases.hpp"
#include "xefg_streamline_provider_cases.hpp"
#include "xefg_staged_seal_cases.hpp"

int main(int argc, char** argv) {
#if defined(NR_NEXUS_DEV_CONTROL)
  std::cout << "Standalone XeFG fixture mode: DEV\n";
#else
  std::cout << "Standalone XeFG fixture mode: ordinary\n";
#endif
  unsigned checks = 0, failures = 0;
  const auto check = [&](bool passed, std::string_view message) {
    ++checks;
    if (!passed) {
      ++failures;
      std::cerr << "FAIL standalone XeFG: " << message << '\n';
    }
  };
  namespace compatibility = renodx::addons::dlss5::temporal_backend::standalone_xefg::compatibility;
  const auto compatibility_begin = failures;
  constexpr std::array<uint8_t, 3> bytes{'a', 'b', 'c'};
  check(compatibility::MatchesHash(bytes, "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"),
        "the compatibility fingerprint matches known SHA-256 bytes");
  check(!compatibility::MatchesHash(bytes, compatibility::XEFG_IMAGE.sha256),
        "a different file cannot satisfy the locked XeFG fingerprint");
  if (failures == compatibility_begin) {
    std::cout << "PASS standalone XeFG locked image fingerprints evidence=CPU\n";
  }
  using renodx::addons::dlss5::temporal_backend::InputProgress;
  using renodx::addons::dlss5::temporal_backend::WindowInput;
  const auto input_begin = failures;
  {
    using Lead = InputProgress::Lead;
    InputProgress serial{.started = 4, .completed = 4, .submitted = 4};
    serial.Measure(4);
    check(serial.lead == Lead::SERIAL, "a stalled producer does not repeat the trial on every poll");
    serial.ObservePing();
    check(serial.Submit(5), "a serialized producer keeps PCL statistics");
    using namespace std::chrono_literals;
    check(!serial.Restart(5, 53ms, 55ms, 25ms) && !serial.Restart(6, 4ms, 25ms, 55ms)
              && !serial.Restart(7, 5ms, 25ms, 25ms) && serial.lead == Lead::SERIAL,
          "the trial's own delay and a steady serialized interval cannot trigger a new trial");
    check(serial.Restart(8, 130ms, 132ms, 25ms) && serial.lead == Lead::UNKNOWN,
          "a loading stall invalidates a menu's observation before another poll");
    InputProgress split{.started = 5, .completed = 4, .submitted = 4};
    split.Measure(4);
    check(split.lead == Lead::OVERLAP, "a long Sleep proves overlap without repeating a full trial or assuming a queued source");
    split.completed = 5;
    split.Measure(4);
    split.ObservePing();
    check(split.lead == Lead::CURRENT && !split.Submit(4) && !split.Submit(5) && split.Submit(6),
          "an old or already started split frame cannot take a newly arrived ping");
    InputProgress queued{.started = 5, .completed = 5, .submitted = 5};
    queued.Measure(4);
    queued.ObservePing();
    check(queued.lead == Lead::NEXT && !queued.Submit(6) && queued.Submit(7) && !queued.Submit(8),
          "independent submission shifts the target by one even between submit and the next Sleep");
    queued.completed = 9;
    queued.ObservePing();
    check(!queued.Submit(9) && !queued.Submit(10) && queued.Submit(11),
          "a ping between wake and submit skips both the started and queued split frames");
    check(queued.Restart(12, 4ms, 25ms, 80ms) && queued.lead == Lead::UNKNOWN,
          "a faster clock after loading can establish its own queue depth");
  }
  {
    using Stage = WindowInput::Stage;
    const auto window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, nullptr, nullptr);
    const auto ping = RegisterWindowMessageW(L"NRNexusTest.WindowInput.Ping");
    check(window && ping, "a private thread queue and registered test message are available");
    if (window && ping) {
      WindowInput input;
      input.Attach(window, ping);
      check(!input.Advance(Stage::SLEEP, 4, 1, true), "starting a frame cannot synthesize an input");
      MSG message{};
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_NOREMOVE)
                && !input.Advance(Stage::SUBMIT, 4, 1, true), "peeking a ping does not consume it");
      check(PeekMessageW(&message, window, ping, ping, PM_REMOVE)
                && !input.Advance(Stage::SLEEP, 4, 2, true)
                && input.Advance(Stage::SUBMIT, 4, 2, true)
                && !input.Advance(Stage::SUBMIT, 4, 2, true), "the first consuming source takes the ping once");
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE)
                && !input.Advance(Stage::SLEEP, 5, 1, true)
                && !input.Advance(Stage::SUBMIT, 5, 1, true), "an old ping cannot cross a source epoch");
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE),
            "a second active epoch can see the registered message");
      check(!input.Advance(Stage::SUBMIT, 4, 3, true) && input.Advance(Stage::SUBMIT, 5, 2, true),
            "a previous epoch's late submission cannot replace the live producer or clear its ping");
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE),
            "an active source can receive a ping before suspension");
      input.Cancel();
      check(!input.Advance(Stage::SUBMIT, 5, 2, false), "suspension discards pending input");
      input.Detach();
      check(PostMessageW(window, ping, 0, 0) && PeekMessageW(&message, window, ping, ping, PM_REMOVE)
                && !input.Advance(Stage::SUBMIT, 5, 3, false), "a detached writer cannot claim input");
    }
    if (window) {
      DestroyWindow(window);
    }
  }
  if (failures == input_begin) {
    std::cout << "PASS Reflex window ping consumption and retirement evidence=CPU\n";
  }
  using OutputEvidence = renodx::addons::dlss5::temporal_backend::standalone_xefg::streamline::Session::OutputEvidence;
  const auto evidence_begin = failures;
  OutputEvidence window, replacement;
  check(window.Generated() == 0 && window.Multiplier() == 0, "no Vulkan rate before an actual private delivery");
  window.Confirm(3);
  check(window.Generated() == 2 && window.Multiplier() == 3, "actual Vulkan 3x adds two generated images");
  window.SetRejectedMultiplier(4);
  check(window.Generated() == 2 && window.Multiplier() == 3 && window.RejectedMultiplier() == 4,
        "a refused Vulkan rate preserves the last real output");
  window.SetRejectedMultiplier(0);
  window.Confirm(4);
  check(window.Generated() == 5 && window.Multiplier() == 4 && window.RejectedMultiplier() == 0, "the same window grows from 3x to 4x");
  window.Confirm(3);
  check(window.Generated() == 7 && window.Multiplier() == 3
            && replacement.Generated() == 0 && replacement.Multiplier() == 0,
        "downshift uses the latest actual group and does not seed a different Vulkan window");
  if (failures == evidence_begin) {
    std::cout << "PASS Vulkan XeSS private Streamline live output counter evidence=CPU\n";
  }
  const auto physical_clock_begin = failures;
  standalone_xefg_owner_cases::RunDynamicExternalLimit(check);
  standalone_xefg_owner_cases::RunDynamicWorkload(check);
  standalone_xefg_owner_cases::RunDynamicStability(check);
  if (failures == physical_clock_begin) {
    std::cout << "PASS XeFG Auto clock, workload and trial stability evidence=CPU\n";
    std::cout << "PASS XeFG Streamline complete and base-only group accounting evidence=CPU\n";
  }
  if (argc == 2 && std::string_view(argv[1]) == "--dynamic-only") {
    std::cout << "Standalone XeFG Auto contracts: " << checks << " checks, " << failures << " failures\n";
    return (failures == 0 ? 0 : 1);
  }
  const bool provider_native = argc == 2 && std::string_view(argv[1]) == "--streamline-provider-native";
  const bool provider_only = provider_native || (argc == 2 && std::string_view(argv[1]) == "--streamline-provider");
  const auto provider_begin = failures;
  xefg_streamline_provider_cases::Run(check, provider_native, provider_only);
  if (failures == provider_begin) {
    std::cout << "PASS XeFG Streamline phase outputs evidence=" << (provider_native ? "NATIVE_GPU" : "WARP") << "+MOCK\n";
  }
  if (provider_only) return (failures == 0 ? 0 : 1);
  namespace backend = renodx::addons::dlss5::temporal_backend;
  namespace adapter = backend::standalone_xefg_present;
  namespace sdk = backend::standalone_xefg;
  using Mock = standalone_xefg_owner_cases::Mock;
  const auto routing_begin = failures;
  for (bool tensor : {false, true}) {
    Mock mock;
    mock.max_supported_interpolations = 3;
    // GetNodeCount is the only device query before opening the optional
    // file. An invalid Windows path cannot accidentally select a local build.
    mock.device.Set(7, +[](Mock::Com*) -> UINT { return 1; });
    mock.runtime->tensor_fatbin = L"<missing>/xefg_cuda_layers.fatbin";
    mock.runtime->xellSleep = +[](xell_context_handle_t, uint32_t) { return XELL_RESULT_SUCCESS; };
    const DXGI_SWAP_CHAIN_DESC1 description{
        .Width = 20, .Height = 10, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .BufferCount = 1};
    const backend::CreateWindowDx12 input{
        .queue = mock.queue.As<ID3D12CommandQueue>(), .factory = mock.factory.As<IDXGIFactory2>(),
        .window = reinterpret_cast<HWND>(&mock), .description = &description};
    struct Session final : sdk::streamline::Session {
      using sdk::streamline::Session::CompleteProvider;
      unsigned closes = 0;
      HRESULT Close() noexcept override { return ++closes == 1 ? E_FAIL : S_OK; }
      HRESULT Create(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                     const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**) noexcept override {
        return E_NOTIMPL;
      }
    };
    adapter::Options options{
        .resolve = &Mock::Resolve, .context = &mock,
        .settings = {.interpolations = 2, .xell_minimum_interval_us = 10'000, .pacing_mode = sdk::PacingMode::INTEL_SDK},
        .quiesce_xell_gpu = +[](void*) noexcept { return true; },
        .tensor_acceleration = tensor, .streamline_presentation = true, .streamline_session = std::make_shared<Session>()};
    adapter::Owner selection;
    selection.options = options;
    const auto hosted = adapter::SelectSourceSettings(selection, options.settings);
    check(hosted.pacing_mode == sdk::PacingMode::STREAMLINE && hosted.xell_minimum_interval_us == 0
              && sdk::ResolvePacingAdmission(hosted.pacing_mode, 1) == sdk::PacingAdmission::STREAMLINE
              && sdk::ResolvePacingAdmission(hosted.pacing_mode, 2) == sdk::PacingAdmission::STREAMLINE,
          "an attached Streamline session selects its own timing for both pairs and multiframe batches");
    selection.output_link_reference.store({.fps = 116, .fresh = true});
    selection.options.read_output_fps = +[](void*, backend::dynamic_fg::OutputLinkReference reference,
                                             uint32_t applied, bool xell_available) noexcept {
      return adapter::SelectLinkedOutputLimit({.enabled = true, .target_as_limit = true}, 0, xell_available, reference, applied);
    };
    check(selection.ReadLiveOutputLimit().fps == 116,
          "a saved XeLL interval does not suppress linked Auto while Streamline owns pacing");
    selection.options.streamline_session.reset();
    check(selection.ReadLiveOutputLimit().fps == 0,
          "the fallback honors the saved XeLL limit even if Streamline was requested");
    void* context = nullptr;
    sdk::ComPtr<IDXGISwapChain4> output;
    const auto create = [&] {
      return adapter::Create(&input, options, &context, output.GetAddressOf(), nullptr, nullptr, mock.runtime);
    };
    check(create() == backend::WindowResult::FAILED && context == nullptr && output == nullptr
              && mock.initialized_interpolations.empty(),
          "Streamline cannot publish a window without the managed physical handoff");
    if (!tensor) {
      auto cold = options;
      cold.settings.interpolations = 3;
      check(adapter::InitialSettings(cold).interpolations == 3, "a fixed SL startup keeps the player's full request");
      cold.settings.dynamic.enabled = true;
      cold.settings.dynamic.maximum = 4;
      check(adapter::InitialSettings(cold).interpolations == 1 && cold.settings.interpolations == 3,
            "Auto admits an SL device with only one available interpolation before its limit is known");
      cold.streamline_session.reset();
      check(adapter::InitialSettings(cold).interpolations == 3, "the prior Auto startup count survives SL fallback");
      for (const auto failure : {0, 1, 2}) {
        auto unavailable = std::make_shared<Session>();
        unavailable->CompleteProvider(false, false, {});
        unavailable->CompleteProvider(true, true, {.disabled = 1});
        check(!unavailable->Unavailable(), "warming, disabled and reset batches do not stop SL");
        unavailable->CompleteProvider(true, failure != 0,
                                      {.rejected = (failure == 1 ? 1u : 0u), .incomplete = (failure == 2)});
        unavailable->CompleteProvider(false, false, {});
        adapter::Owner failed;
        failed.options.streamline_session = unavailable;
        failed.diagnostics.streamline_hosted = true;
        failed.diagnostics.pacing_owner = backend::PacingOwner::STREAMLINE;
        const auto status = adapter::QueryDiagnostics(&failed);
        check(unavailable->Unavailable() && unavailable->BeginFrame(1, 2) == S_FALSE
                  && status.settings.pacing_unavailable && status.pacing_owner == backend::PacingOwner::UNCONFIRMED,
              "an unbound, rejected or incomplete group suspends the session without credit for later bases");
      }
      auto session = std::make_shared<Session>();
      auto held = std::make_shared<backend::standalone_xefg_output::PhysicalOutput>(true, session);
      auto* retiring = new adapter::Owner();
      retiring->options.streamline_session = session;
      retiring->handoff = std::make_unique<adapter::Handoff>();
      retiring->handoff->setup.retained_output = held;
      const bool deferred = !adapter::TryDestroy(retiring);
      check(deferred && session->closes == 0, "a frontend reference keeps the physical SL chain alive");
      held.reset();
      const bool retry = deferred && !adapter::TryDestroy(retiring);
      check(retry && session->closes == 1, "a failed SL shutdown retains the owner even while local options hold the session");
      check(retry && adapter::TryDestroy(retiring) && session->closes == 2, "the same owner retries SL shutdown after SDK retirement");
    }
    options.streamline_session.reset();
    const auto fallback = create();
    check(fallback == backend::WindowResult::READY && output.Get() == mock.proxy.As<IDXGISwapChain4>()
              && mock.initialization_factory == input.factory,
          "unpublished Streamline refusal leaves the original XeFG factory and proxy available");
    if (fallback == backend::WindowResult::READY) {
      check(adapter::SleepBeforeInput(context, 1) == XELL_RESULT_SUCCESS
                && adapter::ApplySettings(context, options.settings).xell_state == sdk::SettingState::APPLIED,
            "fallback accepts the saved XeLL interval after a successful pre-input sleep");
      backend::WindowReceiptDx12 receipt;
      const auto submit = [&](uint64_t sequence) {
        const auto frame = mock.Frame(sequence);
        return adapter::Prepare(context, &frame, &receipt) == backend::WindowResult::READY
            && adapter::Present(context, 0, 0, &receipt) == S_OK;
      };
      check(submit(1) && receipt.reset_to_scratch && !receipt.generation_scheduled
                && submit(2) && receipt.generation_scheduled,
            "fallback primes one base then queues the matching interpolation pair");
      const auto actual = adapter::QueryDiagnostics(context);
      const auto stats = static_cast<adapter::Owner*>(context)->window->TensorStatistics();
      const bool preserved = actual.tensor_requested == tensor && !actual.tensor_active && stats.launches == 0 && stats.submitted_launches == 0
                && (!tensor || std::string_view(stats.status) == "fatbin_missing")
                && actual.streamline_requested && !actual.streamline_hosted
                && actual.pacing_owner != backend::PacingOwner::STREAMLINE
                && actual.settings.requested.pacing_mode == sdk::PacingMode::INTEL_SDK
                && actual.settings.xell_minimum_interval_us == options.settings.xell_minimum_interval_us
                && actual.settings.applied_interpolations == 2 && actual.sdk_frames_queued == 4
                && mock.present_calls == 2 && mock.tags.size() == 6;
      if (!preserved) {
        std::cerr << "Tensor fallback: selected=" << tensor << " requested=" << actual.tensor_requested
                  << " active=" << actual.tensor_active << " status=" << stats.status << " launches=" << stats.launches
                  << "/" << stats.submitted_launches << " streamline=" << actual.streamline_requested << "/"
                  << actual.streamline_hosted << " owner=" << static_cast<unsigned>(actual.pacing_owner)
                  << " mode=" << static_cast<unsigned>(actual.settings.requested.pacing_mode)
                  << " interval=" << actual.settings.xell_minimum_interval_us << " I=" << actual.settings.applied_interpolations
                  << " queued=" << actual.sdk_frames_queued << " calls=" << mock.present_calls << " tags=" << mock.tags.size() << "\n";
      }
      check(preserved, "Tensor Off and missing fatbin preserve input tags, 3x Intel output, and saved XeLL timing");
    }
    output.Reset();
    check(adapter::TryDestroy(context) && mock.fg_destroys == 1 && mock.ll_destroys == 1,
          "only the published XeFG context and its XeLL context need retiring");
  }
  if (failures == routing_begin) {
    std::cout << "PASS XeFG Tensor Off and missing fatbin preserve 3x tags and output evidence=MOCK\n";
    std::cout << "PASS XeFG Streamline handoff refusal preserves Intel and XeLL evidence=MOCK\n";
  }
  standalone_xefg_owner_cases::Run(check);
  const auto seal_begin = failures;
  xefg_staged_seal_cases::Run(check);
  if (failures == seal_begin) {
    std::cout << "PASS XeFG Streamline snapshot and guide fence retirement evidence=WARP+MOCK\n";
  }
  standalone_xefg_owner_cases::RunOutputLimit(check);
  standalone_xefg_relay_lifetime_cases::Run(check);
  const auto pacing_begin = failures;
  standalone_xefg_pacing_cases::Run(check);
  if (failures == pacing_begin) {
    std::cout << "PASS standalone XeFG bounded output pacing policy\n";
  }
  const auto first_present_begin = failures;
  standalone_xefg_direct_cases::RunFirstPresentOwnership(check);
  if (failures == first_present_begin) {
    std::cout << "PASS SDK direct first-I submit ownership and Intel fallback evidence=CPU+MOCK\n";
  }
  const auto first_gate_begin = failures;
  standalone_xefg_direct_cases::RunFirstGateFeedback(check);
  if (failures == first_gate_begin) {
    std::cout << "PASS SDK direct first-I readiness feedback and generation isolation evidence=CPU\n";
  }
  const auto relay_begin = failures;
  standalone_xefg_sdk_relay_cases::Run(check);
  if (failures == relay_begin) {
    std::cout << "PASS SDK queue relay retains one writer and forwards DXGI results evidence=WARP+MOCK\n";
  }
  if (standalone_xefg_selection_cases::Run(check)) {
    std::cout << "PASS standalone XeFG five-state directed selections (20) evidence=WARP+MOCK\n";
  }
  const auto auto_selection_begin = failures;
  standalone_xefg_selection_cases::RunDynamic(check);
  if (failures == auto_selection_begin) {
    std::cout << "PASS standalone XeFG Auto 2x physical apply, base-only and recovery evidence=WARP+MOCK\n";
  }
  const auto software_selection_begin = failures;
  standalone_xefg_selection_cases::RunSoftware(check);
  if (failures == software_selection_begin) {
    std::cout << "PASS standalone XeFG software pacing selection, gate and pending base handoff evidence=WARP+MOCK\n";
  }
  const bool handoff = standalone_xefg_handoff_cases::Run() == 0;
  check(handoff, "staged DX12 FG handoff under a held old fence");
  if (handoff) {
    std::cout << "PASS staged DX12 FG handoff evidence=WARP+MOCK\n";
  }
  std::cout << "Standalone XeFG owner contracts: " << checks << " checks, " << failures << " failures\n";
  return (failures == 0 ? 0 : 1);
}
