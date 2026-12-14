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

    def run_route(self, captures, *, seconds=10, expect_timeout=False, continued=True):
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
            return scene.navigate(owner, out, self.references, seconds, event, tick=lambda: elapsed, sleep=sleep)

        desktop.capture.side_effect = capture
        with patch.dict(sys.modules, desktop=desktop):
            if expect_timeout:
                phase = "checkpoint" if continued else "main menu"
                with self.assertRaisesRegex(TimeoutError, "did not confirm " + phase):
                    run()
                result = None
            else:
                result = run()
            desktop.park_cursor.assert_called_once_with(
                owner, client_point=scene.CONTINUE_POINT, activate=False)
            if continued:
                desktop.click.assert_called_once_with(owner, *scene.CONTINUE_POINT, activate=False)
            else:
                desktop.click.assert_not_called()
        return out, result, event, desktop, owner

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
