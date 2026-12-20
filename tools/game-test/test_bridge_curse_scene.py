import ctypes
import itertools
from pathlib import Path
import random
import sys
import unittest
from unittest.mock import Mock, call, patch

from PIL import Image

import bridge_curse_scene as scene

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class BridgeCurseSceneTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(cls.enterClassContext(project_temporary_directory()))
        cls.reference_dir = cls.root / "references"
        cls.reference_dir.mkdir()
        cls.frames = {}
        for seed, stage in enumerate(scene.REFERENCES, 1):
            thumbnail = Image.frombytes("L", (160, 90), random.Random(seed).randbytes(160 * 90))
            frame = thumbnail.resize(scene.CLIENT_SIZE, Image.Resampling.NEAREST)
            cls.frames[stage] = frame
            frame.save(cls.reference_dir / (stage + ".png"))
        cls.frames["unknown"] = Image.new("L", scene.CLIENT_SIZE)
        cls.references = scene.load_references(cls.reference_dir)

    def test_visual_references_require_known_full_size_patterns(self):
        for stage, frame in self.frames.items():
            with self.subTest(stage=stage):
                self.assertEqual(scene.classify(frame, self.references)[0], stage)
        self.assertEqual(scene.classify(Image.new("L", (1920, 1080)), self.references), ("unknown", {}))
        ambiguous = self.frames["main-menu"]
        features = scene._thumbnail(ambiguous)
        mixed = self.references | {
            "checkpoint": scene._features(features, scene.REFERENCES["checkpoint"][0]),
        }
        self.assertEqual(scene.classify(ambiguous, mixed)[0], "unknown")

    def test_checkpoint_uses_corridor_even_when_left_pillar_lighting_reverses(self):
        checkpoint = self.frames["checkpoint"]
        pillar = (0, 0, 1152, checkpoint.height)
        relit = checkpoint.copy()
        relit.paste(checkpoint.crop(pillar).point(lambda value: 255 - value), pillar)
        tiles = (0, 1920, checkpoint.width, checkpoint.height)
        relit.paste(checkpoint.crop(tiles).point(lambda value: 255 - value), tiles)
        self.assertEqual(scene.classify(relit, self.references)[0], "checkpoint")

        # The same wall alone cannot identify a different view of the corridor.
        other = checkpoint.copy()
        other.paste(0, (pillar[2], 0, checkpoint.width, checkpoint.height))
        self.assertEqual(scene.classify(other, self.references)[0], "unknown")

    def test_present_api_uses_only_current_owner_present_verdicts(self):
        binary = self.root / "bin"
        binary.mkdir()
        owner = dict(path=str(binary / "game.exe"), created=1)
        log = self.root / "ReShade.log"
        (binary / "ReShade.ini").write_text(f"[INSTALL]\nBasePath={self.root}\n", encoding="utf-8")
        init = f"Initializing ReShade into '{owner['path']}' ...\n"
        verdict = "NR-VERDICT v3 state=ENGAGED presents=12 trigger=change api=d3d11 path=present\n"
        log.write_text(init + "Redirecting D3D12CreateDevice(...)\n" +
                       verdict.replace("=12 ", "=0 ").replace("d3d11", "d3d12") + verdict, encoding="utf-8")
        self.assertEqual(scene.present_api(owner), "d3d11")
        self.assertIsNone(scene.present_api(owner | {"created": 10**18}))
        self.assertIsNone(scene.present_api(owner | {"path": str(binary / "other.exe")}))
        log.write_text(init + verdict + verdict.replace("d3d11", "d3d12"), encoding="utf-8")
        self.assertIsNone(scene.present_api(owner))

    @staticmethod
    def menu_frame(*, on, focused=False):
        frame = Image.new("RGB", scene.CLIENT_SIZE)
        frame.paste("red", (1150, 220, 1250, 305))
        frame.paste("white", (1080, 610, 1600, 690))
        frame.paste("white", (510, 1400, 870, 1425))
        top = 1364 if focused else 404
        frame.paste("white", (325, top, 330, top + 110))
        if on is not None:
            frame.paste("red", (2500, 1390, 2640, 1410) if on else (1510, 1390, 1640, 1410))
        return frame

    def test_fsr_toggle_needs_a_recognized_page_and_the_correct_row(self):
        references = {}
        for name, focused in (("graphics-menu", False), ("fsr-on", True)):
            frame = self.menu_frame(on=True, focused=focused)
            references[name] = scene._features(scene._thumbnail(frame), scene.FSR_REFERENCES[name][0])
        for on, focused, step, expected in (
            (None, False, "graphics-menu", "unknown"), (True, False, "graphics-menu", "fsr-on"),
            (False, False, "graphics-menu", "fsr-off"), (False, False, "focus", "unknown"),
            (False, True, "focus", "fsr-off"), (False, True, "enable", "unknown"),
            (True, True, "enable", "fsr-on"),
        ):
            with self.subTest(on=on, focused=focused, step=step):
                frame = self.menu_frame(on=on, focused=focused)
                self.assertEqual(scene._menu_stage(frame, references, step)[0], expected)

    def run_route(self, captures, *, seconds=10, expect_timeout=False, continued=True, fsr2=False,
                  point=scene.CONTINUE_POINT):
        out = self.root / self._testMethodName
        out.mkdir()
        frames = iter(captures)
        owner = {"hwnd": 11}
        desktop = Mock()
        desktop.u.GetForegroundWindow.return_value = owner["hwnd"]
        event = Mock()
        elapsed = 0

        def capture(window, path, *, activate):
            self.assertIs(window, owner)
            self.assertFalse(activate)
            stage, clear = next(frames)
            self.frames[stage].save(path)
            return dict(std_luma=31 if clear else 2, dark_fraction=.04 if clear else .99)

        def sleep(seconds):
            nonlocal elapsed
            elapsed += seconds

        def run():
            return scene.navigate(owner, out, self.references, seconds, event, fsr2=fsr2,
                                  tick=lambda: elapsed, sleep=sleep)

        desktop.capture.side_effect = capture
        with patch.dict(sys.modules, desktop=desktop):
            if expect_timeout:
                phase = "checkpoint" if continued else "main menu"
                with self.assertRaisesRegex(TimeoutError, "did not confirm " + phase):
                    run()
                result = None
            else:
                result = run()
            if fsr2:
                return out, result, event, desktop, owner
            desktop.park_cursor.assert_called_once_with(
                owner, client_point=point, activate=False)
            if continued:
                desktop.click.assert_called_once_with(owner, *point, activate=False)
            else:
                desktop.click.assert_not_called()
        return out, result, event, desktop, owner

    def run_menu(self, initially_on):
        observed = ["settings-menu"]
        if not initially_on:
            observed += ["fsr-off", "fsr-off"]
        observed += ["fsr-on", "resume-menu"]
        menu = [(stage, {}) for stage in observed for _ in range(2)]
        captures = ([("main-menu", True)] * 12 + [("unknown", True)] * len(menu)
                    + [("main-menu", True)] * 14 + [("checkpoint", True)] * 2)
        with patch.object(scene, "_menu_stage", side_effect=menu):
            _, result, _, desktop, owner = self.run_route(captures, fsr2=True, seconds=22)
        self.assertEqual(result["fsr2"]["initial"], "on" if initially_on else "off")
        self.assertEqual(result["fsr2"]["final"], "on")
        self.assertEqual(result["fsr2"]["changed_by_key"], not initially_on)
        self.assertEqual(result["evidence"], "known_checkpoint")
        self.assertEqual(desktop.click.call_args_list, [
            call(owner, 270, 1506, activate=False), call(owner, 1470, 279, activate=False),
            call(owner, *scene.CONTINUE_POINT, activate=False)])
        return [entry.args[1] for entry in desktop.key.call_args_list]

    def test_already_enabled_skips_adjustment(self):
        self.assertEqual(self.run_menu(True), ["ESC"])

    def test_explicit_off_selects_fsr_exactly_once(self):
        self.assertEqual(self.run_menu(False), ["S"] * 6 + ["D", "ESC"])

    def test_content_continue_and_confirmed_gameplay(self):
        captures = [
            ("checkpoint", True), ("checkpoint", True),
            ("content-screen", True), ("content-screen", True), ("content-screen", True),
            *[("main-menu", True)] * 14,
            ("checkpoint", False), ("unknown", False), ("checkpoint", True), ("checkpoint", True),
        ]
        out, result, event, desktop, owner = self.run_route(captures)
        desktop.key.assert_called_once_with(owner, "ENTER", seconds=.20, activate=False)
        desktop.require_foreground.assert_called_once_with(owner, "Bridge Curse checkpoint confirmation")
        self.assertEqual([entry.kwargs["state"] for entry in event.call_args_list],
                         ["content-screen", "main-menu", "checkpoint"])
        self.assertEqual(result["entry"], "main_menu_continue")
        self.assertEqual(result["evidence"], "known_checkpoint")
        with Image.open(out / result["image"]) as frame:
            self.assertEqual(scene.classify(frame, self.references)[0], "checkpoint")

    def test_disappearing_hovered_menu_is_not_clicked(self):
        captures = itertools.chain([("main-menu", True)] * 3, itertools.repeat(("unknown", True)))
        _, _, event, _, _ = self.run_route(captures, seconds=3, expect_timeout=True, continued=False)
        event.assert_not_called()

    def test_exclusive_1080p_maps_coordinates_but_preserves_the_original_capture(self):
        small = {name: img.resize((1920, 1080), Image.Resampling.BOX) for name, img in self.frames.items()}
        with patch.dict(self.frames, small):
            out, result, _, _, _ = self.run_route(
                [("main-menu", True)] * 14 + [("checkpoint", True)] * 2, point=(110, 510))
        with Image.open(out / result["image"]) as frame:
            self.assertEqual(frame.size, (1920, 1080))

    def test_unresponsive_click_confirms_only_the_selected_continue_once(self):
        menu = self.frames["main-menu"].convert("RGB")
        menu.paste("red", (565, 1000, 655, 1036))
        self.assertTrue(scene._continue_selected(menu))
        other = menu.copy()
        other.paste("red", (565, 1122, 655, 1158))
        self.assertFalse(scene._continue_selected(other))
        with patch.dict(self.frames, {"main-menu": menu}):
            captures = [("main-menu", True)] * 32 + [("checkpoint", True)] * 2
            _, _, event, desktop, owner = self.run_route(captures)
        desktop.key.assert_called_once_with(owner, "ENTER", seconds=.20, activate=False)
        self.assertEqual([entry.kwargs["state"] for entry in event.call_args_list],
                         ["main-menu", "confirm-selected-continue", "checkpoint"])

    def test_unknown_post_continue_image_never_counts_as_gameplay(self):
        captures = itertools.chain(
            [("main-menu", True)] * 14, itertools.repeat(("unknown", True)),
        )
        out, _, event, desktop, _ = self.run_route(captures, seconds=4, expect_timeout=True)
        desktop.key.assert_not_called()
        desktop.require_foreground.assert_not_called()
        self.assertEqual(event.call_args_list, [call("bridge_curse_navigation", state="main-menu",
                                                     scores=event.call_args.kwargs["scores"])])
        self.assertFalse((out / "bridge-curse-checkpoint.png").exists())

    def test_save_warning_requires_the_owned_foreground_process_and_observed_text(self):
        owner = {"hwnd": 11, "pid": 19, "created": 23, "path": "game"}
        warning = owner | {"hwnd": 31}
        desktop = Mock()
        from ctypes import wintypes
        desktop.W = wintypes
        desktop.u.GetForegroundWindow.return_value = warning["hwnd"]
        desktop.windows.return_value = [warning | {"created": 41}]
        self.assertIsNone(scene._owned_foreground(owner, desktop, warning["hwnd"]))
        desktop.windows.return_value = [warning]
        self.assertEqual(scene._owned_foreground(owner, desktop, warning["hwnd"]), warning)
        desktop.u.EnumChildWindows.side_effect = lambda hwnd, callback, _: callback(hwnd, 0)
        desktop.u.GetWindowThreadProcessId.side_effect = lambda _, pid: setattr(pid._obj, "value", warning["pid"])

        def read(_, message, limit, address, flags, timeout, count):
            if (message, limit, flags, timeout) != (0x000D, 256, 0x0002, 150):
                return 0
            text = (ctypes.c_wchar * limit).from_address(address)
            text.value = caption
            count._obj.value = len(caption)
            return 1

        caption = "Other dialog"
        desktop.u.SendMessageTimeoutW.side_effect = read
        with self.assertRaisesRegex(RuntimeError, "does not match"):
            scene._require_save_warning(warning, desktop)
        caption = "储存设定档时发生异常"
        scene._require_save_warning(warning, desktop)
        desktop.u.GetWindowThreadProcessId.side_effect = lambda _, pid: setattr(pid._obj, "value", 41)
        with self.assertRaisesRegex(RuntimeError, "does not match"):
            scene._require_save_warning(warning, desktop)
        self.assertEqual(desktop.u.SendMessageTimeoutW.call_count, 2)
        desktop.u.GetWindowThreadProcessId.side_effect = lambda _, pid: setattr(pid._obj, "value", warning["pid"])
        desktop.u.SendMessageTimeoutW.side_effect = lambda *_: 0
        with self.assertRaisesRegex(RuntimeError, "does not match"):
            scene._require_save_warning(warning, desktop)


if __name__ == "__main__":
    unittest.main()
