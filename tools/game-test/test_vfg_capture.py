from contextlib import nullcontext
import subprocess
import tempfile
from pathlib import Path
import unittest
from unittest import mock

import vfg_capture


class VfgTraceShutdownTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(dir=Path(__file__).resolve().parents[2] / "tmp")
        self.addCleanup(directory.cleanup)
        self.out = Path(directory.name)
        self.owner = dict(pid=12, created=34, hwnd=56, path="fixture.exe")
        self.session = "NexusVfg-" + "a" * 32
        self.etl = self.out / "vfg-display.etl"
        self.intent = self.out / "vfg-trace-intent.json"
        self.closed = self.out / "vfg-trace-closed.json"
        vfg_capture.runner.dump(self.intent, dict(session=self.session, etl=str(self.etl), **self.owner))
        self.active = self.result(0, f"名称: {self.session}\r\n根路径: {self.out}\r\n输出位置: {self.etl}\r\n")
        self.gone = self.result(vfg_capture.TRACE_NOT_FOUND - 2**32)
        self.failed = self.result(vfg_capture.TRACE_STOP_TRANSIENT)
        self.run = self.enterContext(mock.patch.object(vfg_capture, "trace_command"))
        self.enterContext(mock.patch.object(vfg_capture.time, "sleep"))

    @staticmethod
    def result(code=0, data=""):
        return subprocess.CompletedProcess([], code, stdout=data.encode("utf-8"))

    def commands(self):
        return [call.args[2] for call in self.run.call_args_list]

    def test_transient_failure_rechecks_the_same_session_and_closes_before_sealing(self):
        self.run.side_effect = [self.result(), self.active, self.failed, self.active, self.result(), self.gone]
        with (mock.patch.object(vfg_capture, "clock", return_value=123),
              mock.patch.object(vfg_capture.uuid, "uuid4", return_value=mock.Mock(hex="a" * 32))):
            with vfg_capture.trace(self.out, self.owner, 10) as receipt:
                self.etl.write_bytes(b"fixture")
        self.assertEqual(self.commands(), ["create", "query", "stop", "query", "stop", "query"])
        self.assertTrue(receipt["stopped"])
        self.assertIn("etl_sha256", receipt)
        proof = vfg_capture.read(self.closed)
        self.assertEqual(proof["stop_codes"], [vfg_capture.TRACE_STOP_TRANSIENT, 0])
        self.assertEqual(proof["final_query_code"], vfg_capture.TRACE_NOT_FOUND)
        self.etl.rename(self.out / "review.etl")
        self.assertTrue(vfg_capture.runner.confirm_capture_shutdown(self.out, self.owner, True, {}))
        self.assertEqual(self.run.call_count, 6)

    def test_failed_stop_followed_by_absence_is_not_repeated(self):
        self.run.side_effect = [self.active, self.failed, self.gone]
        self.assertTrue(vfg_capture.runner.confirm_capture_shutdown(self.out, self.owner, True, {}))
        self.assertTrue(vfg_capture.read(self.closed)["recovered"])
        self.assertEqual(self.commands(), ["query", "stop", "query"])

    def test_transient_query_requires_a_verified_result_before_stop(self):
        self.run.side_effect = [self.failed, self.active, self.result(), self.failed, self.gone]
        vfg_capture.ensure_trace_stopped(self.out, self.owner)
        self.assertEqual(self.commands(), ["query", "query", "stop", "query", "query"])
        self.assertEqual(vfg_capture.read(self.closed)["stop_codes"], [0])

    def test_transient_query_does_not_extend_the_shutdown_budget(self):
        self.run.side_effect = [self.failed] * 4
        with self.assertRaises(subprocess.CalledProcessError):
            vfg_capture.ensure_trace_stopped(self.out, self.owner)
        self.assertEqual(self.commands(), ["query"] * 4)
        self.assertFalse(self.closed.exists())

    def test_changed_output_or_owner_never_authorizes_a_stop(self):
        for key, replacement in (("pid", 1), ("created", 1), ("hwnd", 1), ("path", "other.exe")):
            with self.subTest(key=key):
                self.assertFalse(vfg_capture.runner.confirm_capture_shutdown(
                    self.out, self.owner | {key: replacement}, True, {}))
        self.assertFalse(vfg_capture.runner.confirm_capture_shutdown(self.out, self.owner, False, {}))
        self.run.assert_not_called()
        wrong = self.result(0, f"Name: {self.session}\nRoot: {self.out}\nOutput: {self.etl}.other")
        self.run.side_effect = [self.active, self.failed, wrong]
        final = {}
        self.assertFalse(vfg_capture.runner.confirm_capture_shutdown(self.out, self.owner, True, final))
        self.assertIn("trace_stop_error", final)
        self.assertEqual(self.commands(), ["query", "stop", "query"])
        self.assertFalse(self.closed.exists())

    def test_repeated_failures_or_unknown_query_never_prove_cleanup(self):
        self.run.side_effect = [self.active, self.failed] * 3 + [self.active]
        self.assertFalse(vfg_capture.runner.confirm_capture_shutdown(self.out, self.owner, True, {}))
        self.assertEqual(self.commands().count("stop"), 3)
        self.assertFalse(self.closed.exists())
        self.run.side_effect = [self.result(5)]
        self.assertFalse(vfg_capture.runner.confirm_capture_shutdown(self.out, self.owner, True, {}))
        self.assertFalse(self.closed.exists())
        self.intent.unlink()
        self.assertTrue(vfg_capture.runner.confirm_capture_shutdown(self.out, self.owner, True, {}))


class VfgCapCaptureTests(unittest.TestCase):
    def test_trace_space_is_independent_of_the_number_of_settings(self):
        self.assertEqual(vfg_capture.trace_limit_mib({}, 6), 1536)
        self.assertEqual(vfg_capture.trace_limit_mib({"trace_limit_mib": 640}, 6), 640)
        with self.assertRaises(ValueError):
            vfg_capture.trace_limit_mib({"trace_limit_mib": 0}, 6)

    def test_each_multiplier_has_its_own_natural_rate_and_distinct_cap_samples(self):
        self.assertEqual(vfg_capture.capture_arms({
            "multipliers": [2, 3], "cap_fps_by_multiplier": {"2": [116, 70], "3": [130, 110]}}),
            [(2, 0), (2, 116), (2, 70), (3, 0), (3, 130), (3, 110)])
        for limits in ({"4": [90]}, {"2": [70, 70]}, {"2": [False]}):
            with self.subTest(limits=limits), self.assertRaises(ValueError):
                vfg_capture.capture_arms({"multipliers": [2, 3], "cap_fps_by_multiplier": limits})

    def test_cap_arm_follows_the_uncapped_4x_in_the_same_capture(self):
        self.assertEqual(vfg_capture.capture_arms({}), [(3, None), (0, None), (2, None), (4, None)])
        self.assertEqual(vfg_capture.capture_arms({"multipliers": [4, 2], "cap_fps": 90}),
                         [(4, 0), (4, 90), (2, 0)])
        for options in ({"multipliers": [2], "cap_fps": 90}, {"multipliers": [4, 4], "cap_fps": 90},
                        {"cap_fps": True}, {"cap_fps": 0}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                vfg_capture.capture_arms(options)

    def test_cap_only_change_uses_the_saved_setting_and_waits_for_readback(self):
        key = vfg_capture.OUTPUT_FPS_KEY
        status = {"model": 1, "multiplier": 4, "availability": 2, "presenter_generation": 17}
        states = [{"state": {"settings": {"NRIndependentFG": 1, key: fps}, "nvidia_vfg": status}}
                  for fps in (0, 0, 90)]
        client = mock.Mock()
        client.set.return_value = {"ok": True}
        client.status.side_effect = [{"state": {"available": False, "reason": "runtime_busy"}}, *states]
        with mock.patch.object(vfg_capture.time, "sleep"):
            changes, before = vfg_capture.selected_phase(client, 4, mock.Mock(), 90)
        client.set.assert_called_once_with(key, 90)
        self.assertEqual(changes, [{"ok": True}])
        self.assertEqual(before, states[-1]["state"])

    def test_cap_receipt_has_an_independent_window_and_pixel_directory(self):
        directory = Path(__file__).resolve().parents[2] / "tmp"
        key = vfg_capture.OUTPUT_FPS_KEY
        owner = {"hwnd": 10, "pid": 20, "created": 30}
        states = [{"settings": {key: fps}, "nvidia_vfg": {"presenter_generation": 17}} for fps in (0, 90)]
        client = mock.Mock()
        client.status.side_effect = [{"state": state} for state in states]
        with tempfile.TemporaryDirectory(dir=directory) as temporary:
            out = Path(temporary)
            with (mock.patch.object(vfg_capture, "context", return_value=(out, owner, {}, 80)),
                  mock.patch.object(vfg_capture, "read", return_value={"vfg_capture": {"multipliers": [4], "cap_fps": 90}}),
                  mock.patch.object(vfg_capture.camera_sweep, "verify_scene"),
                  mock.patch.object(vfg_capture.desktop, "require_foreground"),
                  mock.patch.object(vfg_capture, "Client", return_value=client),
                  mock.patch.object(vfg_capture, "trace", return_value=nullcontext({"etl_sha256": "sealed"})) as trace,
                  mock.patch.object(vfg_capture, "selected_phase", side_effect=[([], state) for state in states]),
                  mock.patch.object(vfg_capture, "runtime_modules", return_value={}),
                  mock.patch.object(vfg_capture, "sample_pixels", return_value=([], "not_requested")) as sample,
                  mock.patch.object(vfg_capture, "clock", side_effect=(100, 200, 300, 400)),
                  mock.patch.object(vfg_capture.time, "sleep")):
                vfg_capture.capture(out)
            trace.assert_called_once_with(out, owner, 384)
            self.assertEqual([call.args[1].name for call in sample.call_args_list], ["vfg-4", "vfg-4-cap-90"])
            baseline, = vfg_capture.read(out / "vfg-stages.json")
            cap = vfg_capture.read(out / "vfg-cap-stage.json")
            self.assertEqual((baseline["output_fps"], cap["output_fps"]), (0, 90))
            self.assertEqual((cap["baseline_start_qpc"], cap["start_qpc"], cap["end_qpc"]), (100, 300, 400))
            self.assertTrue(cap["same_presenter_generation"] and cap["output_fps_setting_held"])


class VfgPixelCaptureTests(unittest.TestCase):
    def test_first_turn_input_is_isolated_in_each_direction(self):
        owner = {"hwnd": 10, "pid": 20, "created": 30}
        with (mock.patch.object(vfg_capture, "clock", side_effect=range(50, 62)),
              mock.patch.object(vfg_capture.time, "sleep") as wait,
              mock.patch.object(vfg_capture.desktop, "move_camera") as move):
            events = vfg_capture.movement(owner, mock.Mock())
        self.assertEqual([event["dx"] for event in events], [180, 180, 180, -180, -180, -180])
        self.assertEqual(move.call_count, 6)
        self.assertEqual(wait.call_args_list[::4], [mock.call(.45), mock.call(.45)])
        self.assertEqual(events[3], {"dx": -180, "begin_qpc": 56, "end_qpc": 57})

    def test_pixel_receipt_requires_a_valid_frame_copied_before_input(self):
        directory = Path(__file__).resolve().parents[2] / "tmp"
        input_events = [{"begin_qpc": 100, "end_qpc": 103}]
        owner = {"hwnd": 10, "pid": 20, "created": 30}
        cases = (
            ("before_input", "0,80,95,0", "captured"),
            ("copied_during_input", "0,80,100,0", "missing_pre_turn_frame"),
            ("after_input", "0,101,105,0", "missing_pre_turn_frame"),
            ("masked", "0,80,95,1", "missing_pre_turn_frame"),
        )
        for name, row, expected in cases:
            with self.subTest(name=name), tempfile.TemporaryDirectory(dir=directory) as staging:
                target = Path(staging) / "vfg-4"
                child = mock.Mock(returncode=0)
                child.poll.side_effect = [None, 0, 0]

                def start_sampler(_argv, **_kwargs):
                    (target / "capture.ready").touch()
                    (target / "frames.bin").write_bytes(b"sample")
                    (target / "frames.csv").write_text(
                        "index,last_present_qpc,copy_done_qpc,protected_masked\n" + row + "\n", encoding="ascii")
                    (target / "capture-complete.txt").touch()
                    return child

                with mock.patch.object(vfg_capture.subprocess, "Popen", side_effect=start_sampler), \
                     mock.patch.object(vfg_capture, "movement", return_value=input_events) as turn:
                    check = mock.Mock()
                    result = vfg_capture.sample_pixels(Path("sampler.exe"), target, owner, check)
                    self.assertEqual(result, (input_events, expected))
                    turn.assert_called_once_with(owner, check)


if __name__ == "__main__":
    unittest.main()
