from pathlib import Path
import sys
import unittest
from unittest.mock import patch

import camera_sweep as sweep

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class CameraSweepTests(unittest.TestCase):
    def setUp(self):
        self.identity = {"hwnd": 21, "pid": 14, "created": 111, "path": r"F:\Game\Game.exe"}

    def test_bridge_continue_checks_actual_api_and_checkpoint(self):
        for name, api in (("bridge-curse-dx11", "d3d11"), ("bridge-curse-dx12", "d3d12")):
            target = {"game": name, "steam_scene": "continue"}
            scene = {"identity": self.identity, "api": api, "evidence": "known_checkpoint"}
            with patch.object(sweep, "read", side_effect=[target, scene]):
                sweep.verify_scene(Path("."), self.identity)
            for other in (scene | {"api": "unknown"}, scene | {"evidence": "main-menu"}):
                with patch.object(sweep, "read", side_effect=[target, other]), self.assertRaises(RuntimeError):
                    sweep.verify_scene(Path("."), self.identity)

    def test_capture_requires_the_same_verified_gameplay_scene(self):
        target = {"game": "stray", "steam_scene": "dead-city"}
        scene = {"scene": "dead-city", "identity": self.identity}
        with patch.object(sweep, "read", side_effect=[target, scene]):
            sweep.verify_scene(Path("."), self.identity)
        with patch.object(sweep, "read", side_effect=[target, scene | {"identity": self.identity | {"hwnd": 22}}]):
            with self.assertRaisesRegex(RuntimeError, "does not belong"):
                sweep.verify_scene(Path("."), self.identity)
        with patch.object(sweep, "read", return_value=target | {"steam_scene": "window"}):
            with self.assertRaisesRegex(ValueError, "not a window"):
                sweep.verify_scene(Path("."), self.identity)

    def test_stray_slot2_requires_the_selected_save_identity(self):
        target = {"game": "stray", "steam_scene": sweep.SLOT2_SCENE, "save_sha256": "slot2-proof"}
        scene = {"scene": sweep.SLOT2_SCENE, "identity": self.identity, "slot": 2, "saved_file_sha256": "slot2-proof"}
        with patch.object(sweep, "read", side_effect=[target, scene]):
            sweep.verify_scene(Path("."), self.identity)
        for other in (scene | {"slot": 1}, scene | {"saved_file_sha256": "other-slot"}):
            with patch.object(sweep, "read", side_effect=[target, other]):
                with self.assertRaisesRegex(RuntimeError, "no matching confirmed saved scene"):
                    sweep.verify_scene(Path("."), self.identity)

    def test_reuses_the_measured_three_pulses_in_each_direction_and_reports_only_its_pid(self):
        with project_temporary_directory() as temporary:
            run = Path(temporary)
            with (
                patch.object(sweep, "context", return_value=(run, self.identity, {}, 12.)) as ready,
                patch.object(sweep, "verify_scene") as scene,
                patch.object(sweep.desktop, "require_foreground"),
                patch.object(sweep.desktop, "move_camera") as move,
                patch.object(sweep.desktop, "capture", return_value={"width": 3840, "height": 2160}) as snapshot,
                patch.object(sweep.runner, "dump") as dump,
            ):
                sweep.capture(run, now=lambda: 0., sleep=lambda _: None)
            ready.assert_called_once_with(run, sweep.__file__, static_budget=False)
            scene.assert_called_once_with(run, self.identity)
            self.assertEqual([call.args[1] for call in move.call_args_list],
                             [180, 180, 180, -180, -180, -180])
            self.assertEqual(snapshot.call_count, 3)
            self.assertEqual(dump.call_args_list[-1].args,
                             (run / "capture-complete.json", {"pid": 14, "completed": True}))

    def test_cancel_after_first_pulse_never_sends_more_or_claims_capture(self):
        with project_temporary_directory() as temporary:
            run = Path(temporary)
            with (
                patch.object(sweep, "context", return_value=(run, self.identity, {}, 12.)),
                patch.object(sweep, "verify_scene"),
                patch.object(sweep.desktop, "require_foreground"),
                patch.object(sweep.desktop, "move_camera",
                             side_effect=lambda *_: (run / "capture-cancel.json").touch()) as move,
                patch.object(sweep.desktop, "capture", return_value={}),
                patch.object(sweep.runner, "dump") as dump,
            ):
                with self.assertRaisesRegex(RuntimeError, "cancelled"):
                    sweep.capture(run, now=lambda: 0., sleep=lambda _: None)
            move.assert_called_once_with(self.identity, 180, 0)
            dump.assert_not_called()


if __name__ == "__main__":
    unittest.main()
