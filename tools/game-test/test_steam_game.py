import io
import json
from pathlib import Path
import struct
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from PIL import Image, ImageDraw

import steam_game
import stray_scene

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class SteamLaunchTests(unittest.TestCase):
    def test_cyberpunk_window_uses_steam_and_protects_settings_and_saves(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            steam = root / "Steam"
            binary = steam / "steamapps/common/Cyberpunk 2077/bin/x64"
            settings = root / "Local/CD Projekt Red/Cyberpunk 2077/UserSettings.json"
            slot = root / "Saved Games/CD Projekt Red/Cyberpunk 2077/ManualSave-1"
            protected = [settings, slot / "sav.dat", slot / "metadata.9.json",
                         binary / "ReShade.ini", binary / "renodx-dlss5.addon64"]
            exe = binary / "Cyberpunk2077.exe"
            for path in [*protected, exe, steam / "steam.exe"]:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            (steam / "steamapps/appmanifest_1091500.acf").write_text(
                '"appid" "1091500" "installdir" "Cyberpunk 2077"', encoding="utf-8")
            args = SimpleNamespace(game="cyberpunk2077", scene="window", launch_arg=[],
                                   candidate_dir=None, capture_seconds=0, capture_script=None)
            with (
                patch.dict(steam_game.os.environ, USERPROFILE=str(root), LOCALAPPDATA=str(root / "Local")),
                patch.object(steam_game.winreg, "OpenKey"),
                patch.object(steam_game.winreg, "QueryValueEx", return_value=(str(steam), 1)),
            ):
                cfg = steam_game.resolve_target(args)
                self.assertEqual(cfg["executable"], str(exe))
                self.assertEqual(cfg["steam_args"], [])
                self.assertFalse(cfg.get("direct_steam_environment"))
                self.assertCountEqual(cfg["lock_files"], list(map(str, protected)))
                settings.unlink()
                with self.assertRaisesRegex(ValueError, "settings"):
                    steam_game.resolve_target(args)

    def test_resolves_second_library_for_stray(self):
        profile = steam_game.PROFILES["stray"]
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            steam = root / "Steam"
            (steam / "steamapps").mkdir(parents=True)
            lib = root / "Game library"
            (steam / "steamapps/libraryfolders.vdf").write_text(
                '"libraryfolders" { "1" { "path" "' + str(lib).replace("\\", "\\\\") + '" } }',
                encoding="utf-8")
            install = lib / "steamapps/common/Stray"
            exe = install / profile["exe"]
            exe.parent.mkdir(parents=True)
            exe.touch()
            manifest = lib / "steamapps/appmanifest_1332010.acf"
            manifest.write_text('"appid" "1332010" "installdir" "Stray" "buildid" "1"', encoding="utf-8")
            self.assertEqual(steam_game.discover_install(steam, profile), (install, exe, manifest, "1"))
            manifest.write_text('"appid" "1332010" "installdir" "AnotherGame"', encoding="utf-8")
            with self.assertRaisesRegex(RuntimeError, "Unexpected Steam"):
                steam_game.discover_install(steam, profile)

    def test_nonce_must_appear_once_as_an_argument(self):
        flag = "-NRNexusGameplayDiag=example"
        for cmd, valid in (("Game.exe " + flag, True), ('Game.exe "' + flag + '"', True),
                           ("Game.exe " + flag + flag, False), ("Game.exe " + flag + " " + flag, False),
                           ("Game.exe Other" + flag, False), (None, False)):
            with self.subTest(cmd=cmd):
                self.assertEqual(steam_game.has_flag(cmd, flag), valid)

    def test_binding_rechecks_exe_nonce_and_birth_before_authorizing_exit(self):
        exe = r"D:\Fixture\Stray.exe"
        cfg = dict(executable=exe)
        launch = dict(nonce="-proof=unique", after=100)
        row = dict(ProcessId=42, ExecutablePath=exe, CommandLine="game.exe -proof=unique")
        with (
            patch.object(steam_game.runner, "process_inventory", return_value=[row]),
            patch.object(steam_game.runner, "steam_launch_parent") as reread,
            patch.object(steam_game.desktop, "same_process", return_value=True),
        ):
            for leaf, created in ((row, 99), (row | {"CommandLine": "game.exe"}, 101),
                                  (row | {"ExecutablePath": r"D:\Other\Stray.exe"}, 101)):
                reread.return_value = (leaf, dict(created=created))
                self.assertIsNone(steam_game.find_owned(cfg, launch))
            reread.return_value = (row, dict(created=101))
            self.assertEqual(steam_game.find_owned(cfg, launch),
                             dict(pid=42, created=101, path=exe, hwnd=0, termination_authorized=True))


    def test_mhr_title_needs_the_real_prompt_and_game_name(self):
        self.assertTrue(steam_game.mhr_title_text("MONSTER HUNTER R I S E SUNBREAK 按 任 意 键 LTD"))
        self.assertTrue(steam_game.mhr_title_text("怪物獵人：按任意鍵"))
        self.assertFalse(steam_game.mhr_title_text("MONSTER HUNTER RISE Auto Save Warning"))
        self.assertFalse(steam_game.mhr_title_text("Press any button to continue"))

    def test_mafia_direct_profile_requires_and_accepts_the_actual_render_window_title(self):
        cfg = steam_game.PROFILES["mafia-de"]
        self.assertEqual(cfg["app_id"], "1030840")
        self.assertTrue(cfg["direct_steam_environment"])
        self.assertEqual(cfg["scenes"], ("window",))
        self.assertTrue(steam_game.direct_window_matches(" 《四海兄弟: 最终版》\u200b", cfg))
        self.assertTrue(steam_game.direct_window_matches("Mafia: Definitive Edition", cfg))
        self.assertFalse(steam_game.direct_window_matches("2K Launcher", cfg))
        self.assertFalse(steam_game.direct_window_matches("Game Settings", cfg))

    def test_bridge_curse_launch_options_bind_the_same_steam_installation(self):
        for api in ("dx11", "dx12"):
            profile = steam_game.PROFILES["bridge-curse-" + api]
            self.assertEqual(profile["steam_arguments"], ("-" + api,))
            self.assertTrue(profile["direct_steam_environment"])
            self.assertEqual(profile["app_id"], "1611430")
            self.assertEqual(profile["scenes"], ("window", "continue"))
            self.assertNotIn("steam_uri", profile)
        for game, scene in (("bridge-curse-dx12", "window"), ("stray", "dead-city")):
            with self.assertRaisesRegex(ValueError, "requires the Bridge Curse continue"):
                steam_game.resolve_target(SimpleNamespace(game=game, scene=scene, bridge_curse_fsr2=True))

    def test_bridge_curse_capture_records_present_api_without_fsr2(self):
        for api in ("11", "12"):
            session = SimpleNamespace(
                cfg=dict(steam_scene="continue", steam_args=["-dx" + api], load_timeout=30,
                         reference_dir=".", capture_script="camera_sweep.py"),
                out=Path("."), window={"pid": 42}, status={}, event=None,
                activate=lambda: None, verify_module=lambda: None, capture_hold=lambda: None)
            with (
                patch.object(steam_game.bridge_curse_scene, "load_references"),
                patch.object(steam_game.bridge_curse_scene, "navigate", return_value={"evidence": "known_checkpoint"}),
                patch.object(steam_game.bridge_curse_scene, "present_api", return_value="d3d" + api) as probe,
                patch.object(steam_game.runner, "dump") as write,
            ):
                steam_game.SteamSession.smoke(session)
            probe.assert_called_once_with(session.window)
            receipt = write.call_args.args[1]
            self.assertEqual(receipt["api"], "d3d" + api)
            self.assertEqual(receipt["expected_api"], receipt["api"])
            self.assertEqual(receipt["evidence"], "known_checkpoint")

    def test_expired_launch_still_checks_for_late_owned_child(self):
        with project_temporary_directory() as temporary:
            out = Path(temporary)
            (out / "startup-pending.json").write_text('{"deadline": 1}', encoding="utf-8")
            with (
                patch.object(steam_game.time, "monotonic", return_value=2),
                patch.object(steam_game, "find_owned", return_value={"pid": 42}) as find_owned,
                patch.object(steam_game, "bound_windows", return_value=[]),
            ):
                self.assertEqual(steam_game.recover_launch({}, out, None), {"pid": 42})
            find_owned.assert_called_once_with({}, {"deadline": 1})


class SteamPreparationTests(unittest.TestCase):
    """Replay a delayed Steam depot check using local files and a simulated clock."""

    def setUp(self):
        self.out = Path(self.enterContext(project_temporary_directory()))
        (self.out / "logs").mkdir()
        self.log = self.out / "logs/console_log.txt"
        self.log.write_bytes(b"before the request\n")
        self.cfg = dict(steam=str(self.out / "steam.exe"), app_id="1332010", steam_args=["-novsync"],
                        startup_timeout=65, executable=str(self.out / "game.exe"))
        self.pending = self.out / "startup-pending.json"
        self.now = 0
        self.task = ('[2026-12-15 02:26:58] GameAction [AppID 1332010, ActionID 9] : '
                     'LaunchApp changed task to {} with ""\n')
        self.clock = SimpleNamespace(monotonic=lambda: self.now, sleep=self.sleep, time_ns=lambda: 0)
        self.enterContext(patch.object(steam_game, "time", self.clock))

    def sleep(self, seconds):
        self.now += seconds
        self.assertLess(self.now, 400, "the simulated startup must make progress")

    def append(self, rows):
        with self.log.open("a", encoding="utf-8") as stream:
            stream.write(rows)

    def submit(self, command, *, first_task="CheckShaderDepotManifest", **kwargs):
        launch = json.loads(self.pending.read_text(encoding="utf-8"))
        self.assertEqual(command, launch["command"])
        self.assertIn("steam_console", launch)
        self.append(f'[2026-12-15 02:26:58] ExecCommandLine: "{command[0]} -applaunch 1332010 '
                    f'"{command[3]}" -novsync"\n')
        if first_task:
            self.append(self.task.format(first_task))
        return launch

    def pending_launch(self, first_task="CheckShaderDepotManifest"):
        steam = self.cfg["steam"]
        flag = "-NRNexusGameplayDiag=" + "b" * 24
        command = [steam, "-applaunch", self.cfg["app_id"], flag, "-novsync"]
        mark = steam_game.steam_tracking.log_start(steam, "console_log.txt")
        steam_game.runner.dump(self.pending, dict(deadline=65, command=command, nonce=flag, steam_console=mark))
        return self.submit(command, first_task=first_task)

    def test_worker_survives_211_second_check_then_verifies_nonce_and_waits_for_window(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg, session.out, session.status = self.cfg, self.out, {}
        session.event = lambda *args, **kwargs: None
        child = dict(ProcessId=42, ExecutablePath=self.cfg["executable"])
        completed = False

        def inventory(exe):
            nonlocal completed
            if self.now >= 211 and not completed:
                self.append(self.task.format("RunningInstallScript") + self.task.format("Completed"))
                completed = True
            if self.now < 212:
                return [] if self.now < 80 else [child | dict(ProcessId=8, CommandLine="game.exe -other")]
            child["CommandLine"] = "game.exe " + json.loads(self.pending.read_text(encoding="utf-8"))["nonce"]
            return [child]

        with (
            patch.object(steam_game.subprocess, "Popen", side_effect=self.submit) as submit,
            patch.object(steam_game.runner, "process_inventory", side_effect=inventory),
            patch.object(steam_game.runner, "steam_launch_parent",
                         return_value=(child, dict(created=steam_game.FILETIME_EPOCH + 1))) as lookup,
            patch.object(steam_game.desktop, "same_process", return_value=True),
            patch.object(steam_game, "bound_windows", side_effect=lambda _: [dict(hwnd=7)] if self.now >= 230 else []),
        ):
            session.launch()
        submit.assert_called_once()
        lookup.assert_called_once_with(42)
        self.assertTrue(session.window["termination_authorized"])
        self.assertEqual(session.status["startup"], "steam_nonce_and_window_confirmed")
        self.assertAlmostEqual(steam_game.preparation_seconds(self.out, self.now), 211, delta=.36)
        self.assertGreaterEqual(self.now, 230)

    def test_interrupted_worker_recovers_late_child_after_old_deadline(self):
        self.pending_launch()
        self.now = 67
        with (
            patch.object(steam_game, "find_owned", side_effect=lambda *_: {"pid": 42} if self.now >= 212 else None),
            patch.object(steam_game, "bound_windows", return_value=[]),
        ):
            self.assertEqual(steam_game.recover_launch(self.cfg, self.out, None), {"pid": 42})
        self.assertGreaterEqual(self.now, 212)

    def test_first_read_already_completed_grants_one_window_for_worker_or_watchdog(self):
        for recovery in (False, True):
            with self.subTest(recovery=recovery):
                launch = self.pending_launch()
                self.now = 64
                self.append(self.task.format("Completed"))
                self.now = 65
                with (
                    patch.object(steam_game, "find_owned", side_effect=lambda *_: {"pid": 42} if self.now >= 74 else None),
                    patch.object(steam_game, "bound_windows", return_value=[]),
                ):
                    if recovery:
                        owner = steam_game.recover_launch(self.cfg, self.out, None)
                    else:
                        owner, _ = steam_game.wait_for_launch_process(self.cfg, self.out, launch)
                    self.assertEqual(owner, {"pid": 42})
                receipt = json.loads(self.pending.read_text(encoding="utf-8"))
                self.assertEqual(receipt["steam_preparation"]["resumed"], 65)
                self.assertEqual(receipt["deadline"], 130)
                with patch.object(steam_game, "find_owned", return_value=None):
                    self.assertIsNone(steam_game.recover_launch(self.cfg, self.out, None))
                    self.assertEqual(self.now, 130)

    def test_watchdog_can_bind_first_action_after_worker_stops_during_partial_row(self):
        launch = self.pending_launch(first_task=None)
        self.append(self.task.format("CheckShaderDepotManifest").rstrip())
        self.now = 65
        with (
            patch.object(steam_game, "find_owned", return_value=None),
            patch.object(self.clock, "sleep", side_effect=InterruptedError("worker stopped")),
            self.assertRaisesRegex(InterruptedError, "worker stopped"),
        ):
            steam_game.wait_for_launch_process(self.cfg, self.out, launch)
        pending = json.loads(self.pending.read_text(encoding="utf-8"))["steam_preparation"]
        self.assertEqual(pending, dict(started=0, action_id=None, task="AwaitingAction"))
        self.append("\n")
        with (
            patch.object(steam_game, "find_owned", side_effect=lambda *_: {"pid": 42} if self.now >= 74 else None),
            patch.object(steam_game, "bound_windows", return_value=[]),
            patch("builtins.print") as notify,
        ):
            self.assertEqual(steam_game.recover_launch(self.cfg, self.out, None), {"pid": 42})
        notify.assert_not_called()
        self.assertEqual(json.loads(self.pending.read_text(encoding="utf-8"))["steam_preparation"]["action_id"], "9")

    def test_unattended_timeout_keeps_parent_waiting_until_verified_child(self):
        launch = self.pending_launch()
        self.now = 300
        with (
            patch.object(steam_game, "find_owned", side_effect=lambda *_: {"pid": 42} if self.now >= 308 else None),
            patch.object(steam_game, "bound_windows", return_value=[]),
            patch("builtins.print") as notify,
        ):
            with self.assertRaisesRegex(TimeoutError, "CheckShaderDepotManifest"):
                steam_game.wait_for_launch_process(self.cfg, self.out, launch)
            self.assertEqual(steam_game.recover_launch(self.cfg, self.out, None), {"pid": 42})
            notify.assert_called_once_with("HUMAN_INTERVENTION_REQUIRED=" + str(self.out), flush=True)
        self.assertTrue((self.out / "steam-intervention-required.json").is_file())
        self.assertEqual(steam_game.preparation_seconds(self.out, self.now), 300)

    def test_rotated_log_never_authorizes_release_or_exit(self):
        self.pending_launch()
        self.log.write_bytes(b"short")
        self.now = 70
        with (
            patch.object(steam_game, "find_owned", side_effect=[None, None, {"pid": 42}]),
            patch.object(steam_game, "bound_windows", return_value=[]),
            patch("builtins.print") as notify,
        ):
            self.assertEqual(steam_game.recover_launch(self.cfg, self.out, None), {"pid": 42})
        notify.assert_called_once()
        self.assertGreater(self.now, 70)

    def test_manual_cancellation_resolves_pending_action_without_a_process(self):
        self.pending_launch()
        self.now = 300

        def inventory(*_):
            if self.now >= 306:
                self.append(self.task.format("Canceled"))
            return None

        with patch.object(steam_game, "find_owned", side_effect=inventory), patch("builtins.print") as notify:
            self.assertIsNone(steam_game.recover_launch(self.cfg, self.out, None))
        self.assertGreaterEqual(self.now, 306)
        notify.assert_called_once()

    def test_terminal_action_without_process_is_bounded_and_does_not_rearm(self):
        self.pending_launch()
        self.now = 66

        def inventory(*_):
            if 67 <= self.now < 67.35:
                self.append(self.task.format("Completed"))
            return None

        with patch.object(steam_game, "find_owned", side_effect=inventory):
            self.assertIsNone(steam_game.recover_launch(self.cfg, self.out, None))
            self.assertAlmostEqual(self.now, 132, delta=.36)
            first = self.now
            self.assertIsNone(steam_game.recover_launch(self.cfg, self.out, None))
            self.assertEqual(self.now, first)

    def test_no_request_direct_child_and_existing_owner_keep_the_original_contract(self):
        launch = self.pending_launch()
        self.now = 66
        launch["nonce"] += "mismatch"
        steam_game.runner.dump(self.pending, launch)
        with patch.object(steam_game, "find_owned", return_value=None) as discover:
            self.assertIsNone(steam_game.recover_launch(self.cfg, self.out, None))
            self.assertEqual(self.now, 66)
            self.assertEqual(steam_game.preparation_seconds(self.out, self.now), 0)
            steam_game.runner.dump(self.pending, dict(direct_child=True, deadline=65))
            self.assertIsNone(steam_game.recover_launch(self.cfg, self.out, None))
            self.assertEqual(steam_game.recover_launch(self.cfg, self.out, {"pid": 7}), {"pid": 7})
            discover.assert_called_once()

    def test_uri_and_bg3_unchanged_at_expired_startup(self):
        self.now = 65
        with (
            patch.object(steam_game, "find_owned", return_value=None),
            patch.object(steam_game.steam_tracking, "launch_progress") as progress,
        ):
            for proof in (dict(steam_log={}, required_argument="-dx12"), dict(bg3_broker={"logs": {}})):
                launch = dict(deadline=65, **proof)
                steam_game.runner.dump(self.pending, launch)
                self.assertEqual(steam_game.wait_for_launch_process(self.cfg, self.out, launch), (None, 65))
                self.assertIsNone(steam_game.recover_launch(self.cfg, self.out, None))
        progress.assert_not_called()
        self.assertEqual(self.now, 65)


class Bg3StartupTests(unittest.TestCase):
    def setUp(self):
        self.now = 0
        self.enterContext(patch.object(steam_game, "time", SimpleNamespace(
            monotonic=lambda: self.now, sleep=self.sleep)))
        self.desktop = Mock(WindowDestroyed=steam_game.desktop.WindowDestroyed)
        self.desktop.u.IsHungAppWindow.return_value = False
        self.desktop.u.GetForegroundWindow.return_value = 99
        self.enterContext(patch.object(steam_game, "desktop", self.desktop))
        self.ocr = self.enterContext(patch.object(steam_game.subprocess, "run"))
        self.ocr.return_value.stdout = b'{"lines":[{"text":"Press any key to continue","words":[1]}]}'
        session = self.session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.out = Path(self.enterContext(project_temporary_directory()))
        session.cfg = dict(save_path="slot.lsv", bg3_profiles="profiles", bg3_save_name="slot",
                           ocr_executable="ocr.exe", load_timeout=66)
        session.window = dict(title="Baldur's Gate 3 (Vulkan)", pid=42, hwnd=7)
        session.refresh_startup_window = Mock(return_value=True)
        session.event = Mock()
        self.activations = []
        session.activate = Mock(side_effect=lambda **kw: self.activations.append((self.now, session.window["hwnd"])))

    def sleep(self, seconds):
        self.now += seconds
        self.assertLessEqual(self.now, 66)

    def test_first_read_waits_through_swapchain_change_and_focus_loss_is_fatal(self):
        self.desktop.capture.side_effect = RuntimeError("Target identity or foreground changed during capture")
        with self.assertRaisesRegex(RuntimeError, "foreground changed"):
            self.session.bg3_continue()
        self.assertEqual(self.activations, [(6, 7)])
        self.desktop.capture.assert_called_once_with(self.session.window, self.session.out / "bg3-latest-menu.png",
                                                     activate=False)
        self.assertEqual(self.session.event.call_args.args[0], "bg3_startup_capture_failed")
        self.assertEqual(self.session.event.call_args.kwargs["foreground_hwnd"], 99)
        self.ocr.assert_not_called()
        self.desktop.key.assert_not_called()
        self.desktop.click.assert_not_called()

    def test_hung_or_replaced_window_restarts_observation_only_before_first_input(self):
        def refresh():
            if self.now == 4.5:
                self.session.window["hwnd"] = 8
            return True

        self.session.refresh_startup_window.side_effect = refresh
        self.desktop.u.IsHungAppWindow.side_effect = lambda hwnd: self.now == 5
        self.desktop.capture.side_effect = [None, self.desktop.WindowDestroyed("lost after Enter")]
        with self.assertRaisesRegex(self.desktop.WindowDestroyed, "lost after Enter"):
            self.session.bg3_continue()
        self.assertEqual(self.activations, [(11.25, 8)])
        self.desktop.key.assert_called_once_with(self.session.window, "ENTER", seconds=.18, activate=False)
        self.desktop.click.assert_not_called()

    def test_unsettled_window_uses_original_menu_deadline_without_activation(self):
        self.session.cfg["load_timeout"] = 8.1
        self.desktop.u.IsHungAppWindow.side_effect = lambda hwnd: self.now == 4.5
        with self.assertRaises(TimeoutError):
            self.session.bg3_continue()
        self.assertEqual(self.now, 8.1)
        self.session.activate.assert_not_called()
        self.desktop.capture.assert_not_called()

    def test_rebound_non_vulkan_window_cannot_receive_input(self):
        self.session.window.update(hwnd=8, title="Baldur's Gate 3 (DirectX 11)")
        with self.assertRaisesRegex(RuntimeError, "bound Vulkan renderer"):
            self.session.bg3_continue()
        self.session.activate.assert_not_called()
        self.desktop.capture.assert_not_called()


class Pal7EntryTests(unittest.TestCase):
    def test_match_only_the_real_window_after_its_own_login(self):
        import datetime

        with project_temporary_directory() as temporary:
            out = Path(temporary)
            source = out / "Pal7.log"
            sess = steam_game.SteamSession.__new__(steam_game.SteamSession)
            received = datetime.datetime(2026, 12, 8, 14, 16, 17).timestamp()
            sess.window = {"created": int(received * 1e7) + steam_game.FILETIME_EPOCH}
            sess.cfg = {"install": str(out / "Pal7 Fixture"), "pal7_engine_log": str(source)}
            splash = {"title": "Loading"}
            real = {"title": "Pal7 Fixture"}
            with patch.object(steam_game.desktop, "window_alive", return_value=True):
                self.assertEqual(sess.pal7_render_windows([splash, real]), [])
                format_line = "[2026.12.08-{}:624][843]LogLoad: Took 0.139809 seconds to LoadMap(/Game/Designer/Level/Login)\n"
                source.write_text(format_line.format("14.16.15"), encoding="utf-8")
                self.assertEqual(sess.pal7_render_windows([splash, real]), [])
                source.write_text(format_line.format("14.16.49"), encoding="utf-8")
                self.assertEqual(sess.pal7_render_windows([splash, real]), [real])


class StraySceneTests(unittest.TestCase):
    def test_gvas_zone_and_truncation(self):
        with project_temporary_directory() as temporary:
            save = Path(temporary) / "Data.sav"
            zone = stray_scene.DEAD_CITY.encode("utf-8") + b"\x00"
            marker = b"\x09\x00\x00\x00ZoneName\x00\x0d\x00\x00\x00NameProperty\x00"
            payload = b"GVAS" + marker + struct.pack("<IIBi", len(zone) + 4, 0, 0, len(zone)) + zone
            save.write_bytes(payload)
            self.assertEqual(stray_scene.saved_zone(save), stray_scene.DEAD_CITY)
            save.write_bytes(payload[:-1])
            with self.assertRaisesRegex(ValueError, "malformed"):
                stray_scene.saved_zone(save)

    def test_correlation_is_brightness_offset_invariant_and_flat_frames_fail(self):
        box = (0, 0, 64, 24)
        original, brighter = Image.new("L", (64, 24)), Image.new("L", (64, 24))
        original.putdata([i % 144 for i in range(64 * 24)])
        brighter.putdata([i % 144 + 45 for i in range(64 * 24)])
        first = stray_scene.vector(original, box)
        second = stray_scene.vector(brighter, box)
        self.assertAlmostEqual(sum(a * b for a, b in zip(first, second)), 1)
        self.assertFalse(any(stray_scene.vector(Image.new("L", (64, 24)), box)))

    def test_single_positive_frame_never_sends_input(self):
        now = [0]
        presses = []
        observations = iter([True, False, False])
        with patch.object(stray_scene, "matches", side_effect=lambda *_: (next(observations), [1])):
            with self.assertRaisesRegex(TimeoutError, "start-game"):
                stray_scene.navigate({}, lambda: Image.new("L", (2, 2)), lambda: presses.append(True),
                                     self.fail, .9, tick=lambda: now[0],
                                     sleep=lambda seconds: now.__setitem__(0, now[0] + seconds))
        self.assertFalse(presses)

    def test_confirm_once_per_recognized_menu_and_never_after_gameplay(self):
        now = [0]
        received = []
        matches = {name: [1] for name in stray_scene.REGIONS}
        def record(stage, _img, _result):
            received.append(stage)
        with (
            patch.object(stray_scene, "matches", return_value=(True, [1])),
            patch.object(stray_scene, "scores", return_value=[0]),
        ):
            stray_scene.navigate(matches, lambda: Image.new("L", (2, 2)),
                                 lambda: received.append("press"), record, 4,
                                 tick=lambda: now[0],
                                 sleep=lambda seconds: now.__setitem__(0, now[0] + seconds))
        self.assertEqual(received, ["start-game", "press", "slot", "press", "continue", "press", "gameplay"])

    def test_slot2_selects_only_the_confirmed_middle_card_and_waits_for_gameplay(self):
        now = [0.]
        actions = []
        states = iter([1, 1, 2, 2, 2, 3, 3, 4, 4, 0, 5, 5])
        stages = {"start-game": 1, "left-focus": 2, "middle-focus": 3, "continue": 4, "gameplay": 5}

        def recognize(stage, frame, _refs):
            return frame.getpixel((0, 0)) == stages[stage], []

        with patch.object(stray_scene, "matches_slot2", side_effect=recognize):
            stray_scene.navigate_slot2({}, lambda: Image.new("L", (1, 1), next(states)), actions.append,
                                      lambda stage, *_: actions.append(stage), 8., tick=lambda: now[0],
                                      sleep=lambda seconds: now.__setitem__(0, now[0] + seconds))
        self.assertEqual(actions, ["start-game", "A", "left-focus", "RIGHT", "middle-focus", "A", "continue", "A", "gameplay"])

    def test_slot2_title_waits_for_fade_to_settle_at_either_exposure(self):
        roi = stray_scene.SLOT2_REGIONS["start-game"][0][0]

        def title(dark, contrast):
            frame = Image.new("L", (1280, 720), dark)
            frame.paste(dark + contrast, (roi[0], roi[1], (roi[0] + roi[2]) // 2, roi[3]))
            return frame

        with title(10, 175) as reference:
            refs = {stage: [stray_scene.vector(reference, box) for box, _ in masks]
                    for stage, masks in stray_scene.SLOT2_REGIONS.items()}
        for scale in (1, .55):
            with self.subTest(scale=scale):
                now, presses = [0.], []
                # All frames match the normalized template. The contrast rises
                # from ~52 to ~86, then brightness changes at constant contrast.
                frames = iter([(44, 104), (10, 172), (30, 172), (31, 173)])

                def observe():
                    dark, contrast = next(frames, (31, 173))
                    return title(round(dark * scale), round(contrast * scale))

                with self.assertRaisesRegex(TimeoutError, "left-focus"):
                    stray_scene.navigate_slot2(refs, observe, lambda key: presses.append((key, now[0])),
                                              lambda *_: None, 1.3, tick=lambda: now[0],
                                              sleep=lambda seconds: now.__setitem__(0, now[0] + seconds))
                self.assertEqual([key for key, _ in presses], ["A"])
                self.assertAlmostEqual(presses[0][1], 1.05)

    def test_slot2_focus_and_continue_use_relative_exposure(self):
        def menu(borders, continued=False):
            frame = Image.new("L", (1280, 720), 12)
            draw = ImageDraw.Draw(frame)
            draw.rectangle((582, 120, 698, 126), fill=242)
            draw.rectangle((474, 203, 510, 209), fill=242)
            draw.rectangle((474, 440, 507, 450), fill=242)
            for (start, end), level in zip(((110, 439), (475, 805), (841, 1169)), borders, strict=True):
                draw.line((start, 242, end, 242), fill=level)
                draw.line((start, 427, end, 427), fill=level)
            if continued:
                draw.rectangle((613, 491, 667, 515), fill=238)
                draw.rectangle((633, 501, 646, 506), fill=22)
            return frame

        with menu((202, 50, 49)) as left, menu((47, 204, 49)) as middle, menu((47, 204, 49), True) as proceed:
            cases = {"left-focus": left, "middle-focus": middle, "continue": proceed}
            refs = {stage: [stray_scene.vector(frame, roi) for roi, _ in stray_scene.SLOT2_REGIONS[stage]]
                    for stage, frame in cases.items()}
            for stage, frame in cases.items():
                with self.subTest(stage=stage), frame.point(lambda value: int(value * .55 + 13)) as dimmed:
                    self.assertTrue(stray_scene.matches_slot2(stage, frame, refs)[0])
                    self.assertTrue(stray_scene.matches_slot2(stage, dimmed, refs)[0])
            self.assertFalse(stray_scene.matches_slot2("middle-focus", left, refs)[0])
            self.assertFalse(stray_scene.matches_slot2("continue", middle, refs)[0])
            with menu((204, 204, 49)) as tied:
                self.assertFalse(stray_scene.matches_slot2("middle-focus", tied, refs)[0])

            button_roi, threshold = stray_scene.SLOT2_REGIONS["continue"][0]
            with proceed.copy() as inactive, proceed.crop(button_roi).point(lambda value: int(value * .2 + 9)) as button:
                inactive.paste(button, button_roi[:2])
                self.assertGreater(stray_scene.scores("continue", inactive, refs["continue"],
                                                       regions=stray_scene.SLOT2_REGIONS)[0], threshold)
                self.assertFalse(stray_scene.matches_slot2("continue", inactive, refs)[0])

    def test_slot2_landmarks_ignore_corner_hud_but_reject_pause_and_wrong_scene(self):
        regions = stray_scene.SLOT2_REGIONS
        with Image.new("L", (1280, 720), 24) as world, Image.new("L", (1280, 720), 24) as menu:
            world.paste(56, (292, 162, 415, 316))
            world.paste(79, (809, 222, 945, 355))
            menu.paste(224, (1080, 672, 1113, 693))
            menu.paste(224, (1181, 672, 1227, 693))
            refs = {stage: [stray_scene.vector(frame, roi) for roi, _ in regions[stage]]
                    for stage, frame in (("gameplay", world), ("menu-prompts", menu))}
            world.paste(245, (0, 0, 216, 338))
            self.assertTrue(stray_scene.matches_slot2("gameplay", world, refs)[0])
            with world.copy() as paused:
                paused.paste(menu.crop((0, 660, 1280, 720)), (0, 660))
                self.assertFalse(stray_scene.matches_slot2("gameplay", paused, refs)[0])
            for roi, _ in regions["gameplay"]:
                with world.copy() as wrong_scene:
                    wrong_scene.paste(24, roi)
                    self.assertFalse(stray_scene.matches_slot2("gameplay", wrong_scene, refs)[0])

    def test_slot2_keeps_the_controller_bound_through_capture_and_records_the_save_identity(self):
        with project_temporary_directory() as temporary:
            out = Path(temporary)
            session = steam_game.SteamSession.__new__(steam_game.SteamSession)
            session.cfg = {"steam_scene": stray_scene.SLOT2_SCENE, "save_path": str(out / "Slot_2/Data.sav"),
                           "save_sha256": "proof", "reference_dir": str(out), "navigation_input": "controller",
                           "controller_path": str(out / "pad.exe"), "load_timeout": 20}
            session.out, session.window, session.status = out, {"pid": 123, "hwnd": 456, "created": 789}, {}
            order = []
            session.event = lambda *_args, **_kwargs: None
            session.verify_module = lambda: order.append("module")
            session.capture_hold = lambda: order.append("capture")
            controller = SimpleNamespace(attach=lambda: order.append("attach"), press=lambda _: None,
                                         close=lambda: order.append("close"))
            with (
                patch.object(steam_game.runner, "sha", side_effect=["proof", steam_game.virtual_controller.VERIFIED_SHA256]),
                patch.object(steam_game.virtual_controller, "BoundController", return_value=controller),
                patch.object(stray_scene, "load_slot2_references", return_value={}),
                patch.object(stray_scene, "navigate_slot2", side_effect=lambda *_: order.append("navigate")),
                patch.object(steam_game.runner, "dump") as receipt,
            ):
                session.stray_save_scene()
            self.assertEqual(order, ["attach", "navigate", "module", "capture", "close"])
            self.assertEqual(receipt.call_args.args[0], out / "scene.json")
            info = receipt.call_args.args[1]
            self.assertEqual((info["slot"], info["saved_file_sha256"], info["identity"]), (2, "proof", session.window))


    def test_prepared_controller_binds_the_same_owned_window_before_enabling_input(self):
        control = steam_game.virtual_controller
        with project_temporary_directory() as temporary:
            out = Path(temporary)
            for hwnd in (456, 457):
                with self.subTest(hwnd=hwnd):
                    ctl = control.BoundController({"path": "Stray.exe"}, out / "pad.exe", out)
                    stdin = io.StringIO()
                    process = SimpleNamespace(pid=12, stdin=stdin, poll=lambda: 0)
                    prepared = [{"event": "before_connect", "client_pid": 12, "target_pid": 0,
                                 "target_hwnd": 0, "client_session": 1},
                                {"event": "prepared", "slot": 1, "awaiting_bound_hwnd": True}]
                    bound = [{"event": "bound", "pid": 123, "hwnd": hwnd, "session": 1},
                             {"event": "ready", "slot": 1, "readback_qualified": True}]
                    with patch.object(ctl, "start_helper") as start, patch.object(
                            ctl, "rows", side_effect=[iter(prepared), iter(bound)]), patch.object(ctl, "check"):
                        start.side_effect = lambda _: setattr(ctl, "process", process)
                        ctl.prepare()
                        start.assert_called_once_with("--prepare")
                        self.assertIsNone(ctl.slot)
                        ctl.owner.update(pid=123, hwnd=456)
                        if hwnd == 456:
                            ctl.attach()
                            self.assertEqual(ctl.slot, 1)
                        else:
                            with self.assertRaisesRegex(RuntimeError, "no button sent"):
                                ctl.attach()
                            self.assertIsNone(ctl.slot)
                        self.assertEqual(stdin.getvalue(), "BIND 456\n")

    def test_pal7_resource_teardown_keeps_owned_exit_and_reports_forced_termination(self):
        for cfg, grace in ((dict(pal7_engine_log="Pal7.log"), 45), ({}, 15)):
            session = steam_game.SteamSession.__new__(steam_game.SteamSession)
            session.window = dict(hwnd=1, pid=2, path="app.exe", created=42)
            session.cfg, session.status = cfg, {}
            session.automation_input_blocked = False
            session.event = lambda *args, **kwargs: None
            with (patch.object(steam_game.desktop, "same_process", return_value=True),
                  patch.object(steam_game.desktop, "close_owned_or_terminate",
                               return_value="owned_process_terminated") as close):
                with self.assertRaisesRegex(RuntimeError, "No normal game exit"):
                    session.shutdown_game()
                close.assert_called_once_with(session.window, window=session.window, timeout=grace)
                self.assertEqual(session.status["safe_exit"], "owned_process_terminated")

    def test_prepare_before_steam_launch_and_close_on_shutdown(self):
        session = steam_game.SteamSession.__new__(steam_game.SteamSession)
        session.cfg = dict(executable="Stray.exe", controller_prepare=True, controller_path="pad.exe",
                           direct_steam_environment=True)
        session.out = Path("output")
        order = []
        controller = SimpleNamespace(prepare=lambda: order.append("prepare"), close=lambda: order.append("close"))
        session.launch_direct_steam_game = lambda: order.append("launch")
        session.shutdown_game = lambda: order.append("shutdown")
        with (patch.object(steam_game.runner, "process_inventory", return_value=[]),
              patch.object(steam_game.runner, "sha", return_value=steam_game.virtual_controller.VERIFIED_PREPARE_SHA256),
              patch.object(steam_game.virtual_controller, "BoundController", return_value=controller)):
            session.launch()
            session.shutdown()
        self.assertEqual(order, ["prepare", "launch", "shutdown", "close"])

    def test_already_read_removal_receipt_survives_failed_qualification(self):
        with project_temporary_directory() as temporary:
            ctl = steam_game.virtual_controller.BoundController({}, "pad.exe", Path(temporary))
            ctl.log.write_text(json.dumps({"event": "cleanup", "device_remove_succeeded": True}) + "\n",
                               encoding="utf-8")
            ctl.process = SimpleNamespace(poll=lambda: 1, wait=lambda _: 1)
            list(ctl.rows())
            ctl.close()

if __name__ == "__main__":
    unittest.main()
