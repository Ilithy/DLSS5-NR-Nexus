from pathlib import Path
import sys
import unittest

import steam_tracking

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from project_temp import project_temporary_directory


class SteamTrackingTests(unittest.TestCase):
    def test_console_progress_needs_fresh_exact_nonce_appid_path_and_unique_action(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            (root / "logs").mkdir()
            log = root / "logs/console_log.txt"
            steam = root / "steam.exe"
            nonce = "-NRNexusGameplayDiag=" + "a" * 24
            command = f'[2026-12-15 02:26:58] ExecCommandLine: "{steam} -applaunch 1332010 "{nonce}" -novsync"\n'
            action = ('[2026-12-15 02:26:58] GameAction [AppID 1332010, ActionID 9] : '
                      'LaunchApp changed task to CheckShaderDepotManifest with ""\n')
            log.write_text(command + action, encoding="utf-8")
            mark = steam_tracking.log_start(steam, "console_log.txt")

            def read():
                return steam_tracking.launch_progress(mark, steam, "1332010", nonce)

            def append(rows):
                with log.open("a", encoding="utf-8") as stream:
                    stream.write(rows)

            self.assertIsNone(read())
            for other in (command.replace(nonce, nonce + "b"), command.replace("1332010", "13320100"),
                          command.replace("steam.exe", "other.exe"), command.replace("-novsync", nonce),
                          command.replace(nonce, "other" + nonce)):
                append(other + action)
                self.assertIsNone(read())
            append(command)
            self.assertEqual(read(), dict(action_id=None, task="AwaitingAction"))
            append(action.replace("1332010", "42") + action.rstrip())
            self.assertEqual(read(), dict(action_id=None, task="AwaitingAction"))
            append("\n")
            self.assertEqual(read(), dict(action_id="9", task="CheckShaderDepotManifest"))
            append(action.replace("CheckShaderDepotManifest", "Completed").rstrip())
            self.assertEqual(read()["task"], "CheckShaderDepotManifest")
            append("\n")
            self.assertEqual(read()["task"], "Completed")
            append(action.replace("ActionID 9", "ActionID 10"))
            with self.assertRaisesRegex(RuntimeError, "Ambiguous"):
                read()
            log.write_bytes(b"short\n")
            with self.assertRaisesRegex(RuntimeError, "rotated"):
                read()

    def test_fresh_appid_pid_required_argument_and_complete_line(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            (root / "logs").mkdir()
            logfile = root / "logs/gameprocess_log.txt"
            valid = b"AppID 1611430 adding PID 938 as a tracked process TBC.exe -DX12\n"
            logfile.write_bytes(valid)  # A matching but stale entry must not establish ownership.
            proof = steam_tracking.log_start(root / "Steam.exe")
            self.assertIsNone(steam_tracking.new_tracking_record(proof, "1611430", 938, "-dx12"))
            with logfile.open("ab") as stream:
                stream.write(valid.replace(b"1611430", b"22222"))
                stream.write(valid.replace(b"938", b"1200"))
                stream.write(valid.replace(b"DX12", b"DX12off"))
                stream.write(valid.rstrip(b"\n"))
            self.assertIsNone(steam_tracking.new_tracking_record(proof, "1611430", 938, "-dx12"))
            with logfile.open("ab") as stream:
                stream.write(b"\n")
            self.assertEqual(steam_tracking.new_tracking_record(proof, "1611430", 938, "-dx12"),
                             valid.decode("ascii").strip())

    def test_truncated_log_cannot_provide_fresh_ownership(self):
        with project_temporary_directory() as temporary:
            root = Path(temporary)
            (root / "logs").mkdir()
            logfile = root / "logs/gameprocess_log.txt"
            logfile.write_bytes(b"before request")
            proof = steam_tracking.log_start(root / "Steam.exe")
            logfile.write_bytes(b"rotated")
            with self.assertRaisesRegex(RuntimeError, "rotated"):
                steam_tracking.new_tracking_record(proof, "1611430", 938, "-dx12")


if __name__ == "__main__":
    unittest.main()
