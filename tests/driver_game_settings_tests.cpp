#include "../driver_game_settings.hpp"

#include <chrono>
#include <cstdio>
#include <cwchar>

namespace settings = renodx::addons::dlss5::driver_game_settings;

static_assert(settings::ValidValue(settings::Kind::VSYNC, settings::kVsyncApp));
static_assert(settings::ValidValue(settings::Kind::VSYNC, settings::kVsyncFast));
static_assert(!settings::ValidValue(settings::Kind::VSYNC, 1));
static_assert(settings::ValidValue(settings::Kind::FPS_LIMIT, 0));
static_assert(settings::ValidValue(settings::Kind::FPS_LIMIT, 116));
static_assert(!settings::ValidValue(settings::Kind::FPS_LIMIT, 1024));
static_assert(settings::ValidValue(settings::Kind::GSYNC, settings::kGsyncDisabled));
static_assert(settings::ValidValue(settings::Kind::GSYNC, settings::kGsyncEnabled));
static_assert(!settings::ValidValue(settings::Kind::GSYNC, 2));

namespace renodx::addons::dlss5::driver_game_settings::internal {

struct TestAccess {
  static int32_t SeedLegacyGsyncProfile() {
    Session session;
    if (session.status != 0) return session.status;
    auto result = session.Find();
    if (result != 0) return result;
    Profile profile{};
    result = session.ProfileInfo(&profile);
    if (result != 0) return result;
    if (profile.predefined != 0 || profile.app_count != 1 || _wcsicmp(profile.name, session.path_) != 0) return -5;

    // Earlier RHI profiles contained only these three fields, without Application Mode.
    constexpr std::array legacy{GsyncField{0x1094F157, 0}, GsyncField{0x10A879AC, 1}, GsyncField{0x10A879CF, 1}};
    for (const auto& field : legacy) {
      result = session.SetRaw(field.id, field.disabled_value);
      if (result != 0) return result;
    }
    return session.Save();
  }

  static int32_t RemoveTestProfile() {
    Session session;
    if (session.status != 0) return session.status;
    auto result = session.Find();
    if (result == kNotFound) return 0;
    if (result != 0) return result;
    Profile profile{};
    result = session.ProfileInfo(&profile);
    if (result != 0) return result;
    // Delete only the synthetic profile created for this GUID-qualified executable.
    if (profile.predefined != 0 || profile.app_count != 1 || _wcsicmp(profile.name, session.path_) != 0) return -5;
    const auto remove = session.Get<int32_t(__cdecl*)(void*, void*)>(0x17093206);
    if (!remove) return -3;
    result = remove(session.session_, session.profile_);
    if (result != 0) return result;
    return session.Save();
  }
};

}  // namespace renodx::addons::dlss5::driver_game_settings::internal

namespace {

bool Match(settings::Setting setting, uint32_t value, bool inherited) {
  return setting.status == 0 && setting.value == value && setting.inherited == inherited;
}

void Print(const char* name, settings::Snapshot snapshot) {
  std::printf("%s: status=%d apps=%u vsync=(%d,0x%08x,inherited=%d) fps=(%d,%u,inherited=%d) gsync=(%d,%u,inherited=%d)\n",
              name, snapshot.status, snapshot.app_count, snapshot.vsync.status, snapshot.vsync.value,
              snapshot.vsync.inherited, snapshot.fps.status, snapshot.fps.value, snapshot.fps.inherited,
              snapshot.gsync.status, snapshot.gsync.value, snapshot.gsync.inherited);
}

bool CheckWrite(settings::Kind kind, std::optional<uint32_t> value, const char* name) {
  const auto start = std::chrono::steady_clock::now();
  const int32_t result = settings::Write(kind, value);
  const auto duration = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  std::printf("%s: write=%d %.1f ms\n", name, result, duration);
  return result == 0;
}

bool Exercise(settings::Snapshot baseline) {
  if (!CheckWrite(settings::Kind::VSYNC, settings::kVsyncOn, "force-on")) return false;
  {
    settings::internal::Session session;
    settings::internal::Application app{};
    settings::internal::Profile profile{};
    if (session.status != 0 || session.Find(&app) != 0 || session.ProfileInfo(&profile) != 0) return false;
    std::wprintf(L"DRS native profile name='%ls' application name='%ls' apps=%u\n", profile.name, app.names[0], profile.app_count);
    // Native DRS may normalize the application association to use a basename;
    // the unique executable name prevents collision with user applications.
    if (profile.app_count != 1 || profile.predefined != 0) return false;
  }
  const auto on = settings::Read();
  Print("on", on);
  if (on.app_count != 1 || !Match(on.vsync, settings::kVsyncOn, false)
      || !Match(on.fps, baseline.fps.value, true)) return false;

  if (!CheckWrite(settings::Kind::FPS_LIMIT, 116, "fps-116")) return false;
  const auto capped = settings::Read();
  Print("116", capped);
  if (!Match(capped.fps, 116, false) || !Match(capped.vsync, settings::kVsyncOn, false)) return false;

  if (!CheckWrite(settings::Kind::FPS_LIMIT, 137, "fps-custom-137")) return false;
  const auto custom = settings::Read();
  Print("137", custom);
  if (!Match(custom.fps, 137, false) || !Match(custom.vsync, settings::kVsyncOn, false)) return false;

  if (settings::internal::TestAccess::SeedLegacyGsyncProfile() != 0) return false;
  const auto legacy = settings::Read();
  Print("gsync-legacy-three-fields", legacy);
  if (!Match(legacy.gsync, settings::kGsyncEnabled, true)) return false;

  if (!CheckWrite(settings::Kind::GSYNC, settings::kGsyncDisabled, "gsync-disabled")) return false;
  const auto disabled = settings::Read();
  Print("gsync-disabled", disabled);
  if (!Match(disabled.gsync, settings::kGsyncDisabled, false) || !Match(disabled.fps, 137, false)
      || !Match(disabled.vsync, settings::kVsyncOn, false)) return false;
  if (!CheckWrite(settings::Kind::GSYNC, settings::kGsyncEnabled, "gsync-enabled")) return false;
  const auto enabled = settings::Read();
  Print("gsync-enabled", enabled);
  if (!Match(enabled.gsync, settings::kGsyncEnabled, true) || !Match(enabled.fps, 137, false)
      || !Match(enabled.vsync, settings::kVsyncOn, false)) return false;

  if (!CheckWrite(settings::Kind::VSYNC, std::nullopt, "restore-vsync")) return false;
  const auto inherited_vsync = settings::Read();
  Print("inherited-vsync", inherited_vsync);
  if (!Match(inherited_vsync.vsync, baseline.vsync.value, true) || !Match(inherited_vsync.fps, 137, false)) return false;
  if (!CheckWrite(settings::Kind::FPS_LIMIT, std::nullopt, "restore-fps")) return false;
  const auto restored = settings::Read();
  Print("restored", restored);
  return Match(restored.vsync, baseline.vsync.value, true) && Match(restored.fps, baseline.fps.value, true);
}

}  // namespace

int main(int argc, char**) {
  if (settings::Write(settings::Kind::VSYNC, 1) != -5
      || settings::Write(settings::Kind::FPS_LIMIT, 1024) != -5
      || settings::Write(settings::Kind::GSYNC, 2) != -5) return 1;
  const auto baseline = settings::Read();
  Print("baseline", baseline);
  if (argc == 1) return 0;  // Default test is read-only on all CI hosts.

  // The runner assigns a fresh GUID executable name for every native write test.
  settings::internal::Session initial;
  if (initial.status != 0 || initial.Find() != settings::internal::kNotFound
      || baseline.status != 0 || baseline.app_count != 0
      || baseline.vsync.status != 0 || baseline.fps.status != 0) return 2;

  std::array<settings::Setting, settings::internal::kGsyncFields.size()> global_gsync{};
  {
    settings::internal::Session global;
    if (global.status != 0 || global.Global() != 0) return 2;
    for (size_t i = 0; i < global_gsync.size(); ++i) {
      global_gsync[i] = global.ReadRaw(settings::internal::kGsyncFields[i].id);
    }
  }
  const bool passed = Exercise(baseline);
  const auto cleanup = settings::internal::TestAccess::RemoveTestProfile();
  settings::internal::Session final_session;
  const auto find = final_session.Find();
  const auto final = settings::Read();
  Print("final", final);
  std::printf("cleanup=%d find=%d\n", cleanup, find);
  if (cleanup != 0 || find != settings::internal::kNotFound
      || final.app_count != 0 || !Match(final.vsync, baseline.vsync.value, true)
      || !Match(final.fps, baseline.fps.value, true)) return 3;
  settings::internal::Session global;
  if (global.status != 0 || global.Global() != 0) return 3;
  for (size_t i = 0; i < global_gsync.size(); ++i) {
    const auto id = settings::internal::kGsyncFields[i].id;
    const auto setting = global.ReadRaw(id);
    const auto previous = global_gsync[i];
    std::printf("global G-SYNC field %08x before=(%d,%u,%d) after=(%d,%u,%d)\n",
                id, previous.status, previous.value, previous.inherited, setting.status, setting.value, setting.inherited);
    if (setting.status != previous.status || setting.value != previous.value || setting.inherited != previous.inherited) return 3;
  }
  return passed ? 0 : 4;
}
