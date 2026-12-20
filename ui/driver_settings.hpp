/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <cstdint>
#include <format>
#include <optional>
#include <string>

#include "../driver_game_settings.hpp"
#include "widgets.hpp"

namespace renodx::addons::dlss5::ui::driver_settings {

namespace drs = driver_game_settings;
struct Operation {
  decltype(&drs::Read) read;
  decltype(&drs::Write) write;
  std::optional<drs::Kind> kind;
  std::optional<uint32_t> value;
  HMODULE module = nullptr;
  std::atomic_bool done = false;
  std::optional<int32_t> write_status;
  drs::Snapshot snapshot;

  static void CALLBACK Run(PTP_CALLBACK_INSTANCE instance, void* context) noexcept {
    std::unique_ptr<std::shared_ptr<Operation>> reference(static_cast<std::shared_ptr<Operation>*>(context));
    auto& op = **reference;
    // Keep the code and DRS session alive even if the overlay is closed or the add-on is unloaded.
    FreeLibraryWhenCallbackReturns(instance, op.module);
    try {
      if (op.kind) op.write_status = op.write(*op.kind, op.value);
      op.snapshot = op.read();
    } catch (...) {
      op.snapshot.status = -1;
      if (op.kind) op.write_status = -1;
    }
    op.done.store(true, std::memory_order_release);
  }
};

struct State {
  decltype(&drs::Read) read = drs::Read;
  decltype(&drs::Write) write = drs::Write;
  drs::Snapshot snapshot;
  int last_frame = -1;
  std::optional<int32_t> write_status;
  bool editing = false;
  int custom = 120;
  std::shared_ptr<Operation> pending;

  bool Busy() const { return pending != nullptr; }

  void Start(std::optional<drs::Kind> kind = {}, std::optional<uint32_t> value = {}) {
    if (pending) return;
    auto next = std::make_shared<Operation>();
    next->read = read;
    next->write = write;
    next->kind = kind;
    next->value = value;
    auto reference = std::make_unique<std::shared_ptr<Operation>>(next);
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Operation::Run), &next->module)) {
      if (TrySubmitThreadpoolCallback(Operation::Run, reference.get(), nullptr)) {
        reference.release();
        pending = std::move(next);
        return;
      }
      FreeLibrary(next->module);
    }
    if (kind) write_status = -1;
    else snapshot.status = -1;
  }

  void Poll() {
    if (!pending || !pending->done.load(std::memory_order_acquire)) return;
    snapshot = pending->snapshot;
    write_status = pending->write_status;
    if (pending->kind == drs::Kind::FPS_LIMIT && write_status == 0) editing = false;
    pending.reset();
  }
};
inline State state;

inline void Draw(bool dlss) {
  constexpr std::array modes{"App controlled", "Force off", "Force on", "Fast Sync"};
  struct Cap { int fps, hz; };
  constexpr Cap caps[]{{59, 60}, {73, 75}, {97, 100}, {116, 120}, {138, 144}, {157, 165}, {171, 180},
                       {189, 200}, {224, 240}, {258, 280}, {275, 300}, {324, 360}, {416, 480}};
  state.Poll();
  const int frame = ImGui::GetFrameCount();
  // DRS loads the driver database. Only query on entry, explicit refresh or after an edit.
  if (state.last_frame < 0 || frame < state.last_frame || frame > state.last_frame + 1) {
    state.Start();
    state.editing = false;
    state.write_status.reset();
  }
  state.last_frame = frame;
  if (dlss) ImGui::TextWrapped("%s", Tr("For smoother frame pacing, enable G-SYNC and driver V-Sync, then set a driver FPS limit here."));
  const auto& snapshot = state.snapshot;
  const bool gsync_ok = snapshot.status == 0 && snapshot.gsync.status == 0;
  const bool vsync_ok = snapshot.status == 0 && snapshot.vsync.status == 0;
  const bool fps_ok = snapshot.status == 0 && snapshot.fps.status == 0;
  const auto preview = [](const drs::Setting& setting, const std::string& effective) {
    return setting.inherited ? std::format("{} ({})", Tr("Global"), effective) : effective;
  };
  std::string sync = std::format("0x{:08X}", snapshot.vsync.value);
  for (size_t i = 0; i < modes.size(); ++i) {
    if (snapshot.vsync.value == drs::kVsyncValues[i]) sync = Tr(modes[i]);
  }
  if (snapshot.app_count > 1) {
    ImGui::TextWrapped(Tr("This driver profile is shared by %u executables."), snapshot.app_count);
  }
  constexpr const char* gsync_help = "Enabled lets this game use G-SYNC when it is enabled for your display. Disabled turns it off for this game profile.";
  RowLabel("Driver G-SYNC", gsync_help);
  ImGui::BeginDisabled(!gsync_ok || state.Busy());
  if (ImGui::BeginCombo("##driver_gsync", gsync_ok ? Tr(snapshot.gsync.value ? "Enabled" : "Disabled") : Tr("Unknown"))) {
    if (ImGui::Selectable(Tr("Enabled"), snapshot.gsync.value == drs::kGsyncEnabled)
        && (snapshot.gsync.value != drs::kGsyncEnabled || !snapshot.gsync.inherited)) {
      state.Start(drs::Kind::GSYNC, drs::kGsyncEnabled);
    }
    if (ImGui::Selectable(Tr("Disabled"), snapshot.gsync.value == drs::kGsyncDisabled)
        && snapshot.gsync.value != drs::kGsyncDisabled) {
      state.Start(drs::Kind::GSYNC, drs::kGsyncDisabled);
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();
  RowLabel("Driver V-Sync");
  ImGui::BeginDisabled(!vsync_ok || state.Busy());
  if (ImGui::BeginCombo("##driver_vsync", vsync_ok ? preview(snapshot.vsync, sync).c_str() : Tr("Unknown"))) {
    if (ImGui::Selectable(Tr("Global"), snapshot.vsync.inherited) && !snapshot.vsync.inherited) {
      state.Start(drs::Kind::VSYNC, {});
    }
    for (size_t i = 0; i < modes.size(); ++i) {
      const bool selected = !snapshot.vsync.inherited && snapshot.vsync.value == drs::kVsyncValues[i];
      if (ImGui::Selectable(Tr(modes[i]), selected) && !selected) state.Start(drs::Kind::VSYNC, drs::kVsyncValues[i]);
    }
    ImGui::EndCombo();
  }
  ImGui::EndDisabled();

  const auto cap_label = [](Cap cap) { return std::format("{} FPS ({} Hz)", cap.fps, cap.hz); };
  const auto fps = snapshot.fps.value;
  std::string fps_label = (fps == 0 ? Tr("Off") : std::format("{} FPS ({})", fps, Tr("Custom")));
  for (const auto cap : caps) {
    if (fps == static_cast<uint32_t>(cap.fps)) fps_label = cap_label(cap);
  }
  RowLabel("Driver FPS limit");
  ImGui::BeginDisabled(!fps_ok || state.Busy());
  if (ImGui::BeginCombo("##driver_fps", fps_ok ? preview(snapshot.fps, fps_label).c_str() : Tr("Unknown"),
                        ImGuiComboFlags_HeightLarge)) {
    if (ImGui::Selectable(Tr("Global"), snapshot.fps.inherited)) {
      state.editing = false;
      if (!snapshot.fps.inherited) state.Start(drs::Kind::FPS_LIMIT, {});
    }
    const bool off = !snapshot.fps.inherited && fps == 0;
    if (ImGui::Selectable(Tr("Off"), off)) {
      state.editing = false;
      if (!off) state.Start(drs::Kind::FPS_LIMIT, 0);
    }
    ImGui::TextDisabled("%s", Tr("VRR cap"));
    for (const auto cap : caps) {
      const bool selected = !snapshot.fps.inherited && static_cast<uint32_t>(cap.fps) == fps;
      if (ImGui::Selectable(cap_label(cap).c_str(), selected)) {
        state.editing = false;
        if (!selected) state.Start(drs::Kind::FPS_LIMIT, static_cast<uint32_t>(cap.fps));
      }
    }
    if (ImGui::Selectable(Tr("Custom"), state.editing)) {
      state.custom = (fps >= 20 && fps <= 1000 ? static_cast<int>(fps) : 120);
      state.editing = true;
    }
    ImGui::EndCombo();
  }
  if (state.editing) {
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.f);
    const bool enter = ImGui::InputInt("##driver_custom_fps", &state.custom, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    const bool valid = state.custom >= 20 && state.custom <= 1000;
    ImGui::BeginDisabled(!valid);
    const bool apply = ImGui::Button(std::format("{}###driver_apply", Tr("Apply")).c_str());
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("20-1000 FPS");
    if (valid && (enter || apply)) state.Start(drs::Kind::FPS_LIMIT, static_cast<uint32_t>(state.custom));
  }
  ImGui::EndDisabled();
  if (state.Busy()) {
    ImGui::TextDisabled("%s", Tr("Working..."));
  } else if (state.write_status && *state.write_status != 0) {
    ImGui::TextWrapped("%s (%d)", Tr("Driver profile could not be saved."), *state.write_status);
  } else if (state.write_status == 0) {
    ImGui::TextWrapped("%s", Tr("Saved to this game’s NVIDIA driver profile. Restart the game to use the new settings."));
  }
  if (!state.Busy() && (!gsync_ok || !vsync_ok || !fps_ok)) {
    const int code = (snapshot.status != 0 ? snapshot.status : !gsync_ok ? snapshot.gsync.status
        : !vsync_ok ? snapshot.vsync.status : snapshot.fps.status);
    ImGui::TextWrapped("%s (%d)", Tr("NVIDIA driver profile unavailable."), code);
  }
  ImGui::BeginDisabled(state.Busy());
  if (ImGui::SmallButton(std::format("{}###driver_refresh", Tr("Refresh")).c_str())) {
    state.Start();
    state.write_status.reset();
    state.editing = false;
  }
  ImGui::EndDisabled();
}

}  // namespace renodx::addons::dlss5::ui::driver_settings
