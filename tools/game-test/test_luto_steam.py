import sys
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

import luto_steam
import steam_game

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class LutoSteamTests(unittest.TestCase):
    def setUp(self):
        self.launcher = r"D:\Test library\Luto\Luto.exe"
        self.exe = r"D:\Test library\Luto\Luto\Binaries\Win64\Luto-Win64-Shipping.exe"
        self.cfg = dict(luto_launcher=self.launcher, executable=self.exe, app_id="1729740")
        self.client = dict(pid=18, created=2, path=r"D:\Fixture\Steam.exe")
        self.launch = dict(luto_broker=self.client, steam_log={}, nonce="-NRNexusGameplayDiag=unique", after=20)
        self.rows = [
            f'[time] AppID 1729740 adding PID 21 as a tracked process ""{self.launcher}" {self.launch["nonce"]}"',
            f'[time] AppID 1729740 adding PID 25 as a tracked process ""{self.exe}" Luto "']
        self.leaf = (dict(ExecutablePath=self.exe, ParentProcessId=21), dict(created=25))
        self.boot = (dict(ExecutablePath=self.launcher, ParentProcessId=18), dict(created=21))

    def parse(self, rows):
        return luto_steam.registrations("\n".join(rows), self.launcher, self.exe, self.launch["nonce"])

    def test_both_registrations_and_request_nonce_are_required(self):
        self.assertEqual(self.parse(self.rows), (21, 25))
        self.assertIsNone(self.parse(self.rows[:1]))
        self.assertIsNone(self.parse(self.rows[1:]))
        self.assertIsNone(self.parse([row.replace("unique", "notunique") for row in self.rows]))
        self.assertIsNone(self.parse([row.replace("1729740", "17297401") for row in self.rows]))
        self.assertIsNone(self.parse([row.replace("Luto.exe", "AnotherLuto.exe") for row in self.rows]))
        with self.assertRaisesRegex(RuntimeError, "Ambiguous"):
            self.parse([*self.rows, self.rows[1]])

    def test_binds_only_fresh_shipping_and_steam_ancestry_in_same_session(self):
        with (patch.object(luto_steam.steam_tracking, "log_delta", return_value="\n".join(self.rows)),
              patch.object(luto_steam.runner, "steam_launch_parent") as lookup,
              patch.object(luto_steam, "require_same_user") as check,
              patch.object(luto_steam.desktop, "process_metrics", return_value=None)):
            for leaf, parent in (
                    ((self.leaf[0], dict(created=19)), self.boot),
                    ((self.leaf[0] | dict(ParentProcessId=42), self.leaf[1]), self.boot),
                    (self.leaf, (self.boot[0] | dict(ParentProcessId=42), self.boot[1])),
                    (self.leaf, (self.boot[0], dict(created=26))),
                    (self.leaf, (self.boot[0] | dict(ExecutablePath="wrong.exe"), self.boot[1]))):
                lookup.side_effect = [leaf, parent]
                self.assertIsNone(steam_game.find_owned(self.cfg, self.launch))
            check.assert_not_called()
            for parent in (self.boot, (None, None)):
                lookup.side_effect = [self.leaf, parent]
                owner = steam_game.find_owned(self.cfg, self.launch)
                self.assertEqual((owner["pid"], owner["created"], owner["steam_launcher"]), (25, 25, 21))
                self.assertIs(owner["termination_authorized"], True)
                self.assertEqual(check.call_args.args[0], self.client)
            lookup.side_effect = [self.leaf, self.boot]
            check.side_effect = RuntimeError("account mismatch")
            with self.assertRaisesRegex(RuntimeError, "account mismatch"):
                steam_game.find_owned(self.cfg, self.launch)

    def test_title_boundaries_surround_single_capture(self):
        import luto_scene
        session = Mock(cfg=dict(steam_scene="main-title", load_timeout=60))
        stages = []
        session.capture_hold.side_effect = lambda: stages.append("capture")

        def title(owner, deadline, phase="before"):
            stages.append(phase)
            (owner.out / f"luto-title-{phase}.png").write_bytes(b"fake")
            return dict(scene="main-title")

        with project_temporary_directory() as directory, patch.object(luto_scene, "confirm_owned_title", title):
            session.out = Path(directory)
            session.status = {}
            steam_game.SteamSession.smoke(session)
            self.assertEqual(stages, ["before", "capture", "after"])
            session.verify_module.assert_called_once_with()
            self.assertEqual(len(list((session.out / "capture-review").glob("*.png"))), 2)
