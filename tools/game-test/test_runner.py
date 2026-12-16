"""Regression checks for exit races and focus validation without launching a game."""
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import sys
import threading
import time
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from project_temp import project_temporary_directory
from PIL import Image, ImageDraw
import runner


class UpdatePreferencesFixtureTests(unittest.TestCase):
    def setUp(self):
        temp = project_temporary_directory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.run = self.root / 'acceptance-synthetic'
        self.backup = self.run / 'backup/ReShade.ini'
        self.backup.parent.mkdir(parents=True)
        game = self.root / 'game'
        game.mkdir()
        saves = self.root / 'profile/saves'
        saves.mkdir(parents=True)
        self.config = game / 'ReShade.ini'
        self.other = game / 'OptiScaler.ini'
        self.settings = saves.parent / 'dx12user.settings.bak'
        self.save = saves / 'original.sav'
        self.protected = [self.backup, self.other, self.settings, self.save]
        for path in self.protected:
            path.write_bytes(b'original bytes\r\n')
        self.config.write_bytes(b'test preferences\r\n')
        self.cfg = dict(executable=str(game / 'witcher3.exe'), profile=str(saves.parent), save_dir='saves')
        self.receipt_path = self.run / 'receipt.json'
        self.owner_path = self.run / 'artifact-lifecycle.json'
        runner.dump(self.owner_path, dict(schema='nr-nexus-test-output/1', status='Running', ownerPid=os.getppid(),
                                          entry=str(runner.ROOT / 'tools/run-fg-acceptance.ps1'), runId='fixture-run'))
        self.receipt = dict(restore_installation=True, install_only=False, installation_verified=True, restored=False,
                            original_files=[dict(path=str(self.config), backup=str(self.backup),
                                                 sha256=runner.sha(self.backup).upper())],
                            test_config_sha256=runner.sha(self.config).upper(),
                            update_preferences=dict(run_id='fixture-run', requested=dict(
                                AutoCheck=True, DownloadDirectory='', NextAutoCheckUtc=0)))

    def validate(self, *, preflight=False):
        runner.dump(self.receipt_path, self.receipt)
        return runner.update_preferences_fixture(self.cfg, self.receipt_path, preflight=preflight)

    def assert_write_denied(self, path):
        with self.assertRaises(PermissionError):
            path.write_bytes(b'unexpected write')

    def test_default_config_remains_read_only(self):
        with runner.protected_game_run(self.cfg, self.root / 'default', runner.protected_game_files(self.cfg)):
            self.assert_write_denied(self.config)

    def test_only_fixture_writable_and_original_files_locked_until_process_exit(self):
        self.cfg['update_preferences_fixture'] = self.validate()
        out = self.root / 'attempt'
        observations = iter([[], [{'ProcessId': 42}], [], []])

        def inventory(_):
            for path in self.protected:
                self.assert_write_denied(path)
            return next(observations)

        with (mock.patch.object(runner, 'process_inventory', side_effect=inventory),
              mock.patch.object(runner.time, 'sleep') as sleep,
              mock.patch('builtins.print')):
            with runner.protected_game_run(self.cfg, out, runner.protected_game_files(self.cfg)) as guard:
                self.assertEqual({Path(entry['path']) for entry in guard.manifest}, set(self.protected))
                self.config.write_bytes(b'flushed preferences\r\n')
            sleep.assert_called_once_with(2)
        self.assertEqual(self.config.read_bytes(), b'flushed preferences\r\n')
        self.assertTrue(all(path.read_bytes() == b'original bytes\r\n' for path in self.protected))

    def test_rejects_bad_path_hash_owner_and_missing_restoration(self):
        original = self.receipt['original_files'][0]
        for record, key, value in (
                (self.receipt, 'restore_installation', None), (self.receipt, 'install_only', True),
                (self.receipt, 'test_config_sha256', '0' * 64), (original, 'sha256', '0' * 64),
                (original, 'path', str(self.other)), (original, 'backup', str(self.other)),
                (self.receipt['update_preferences'], 'run_id', 'other-run')):
            with self.subTest(field=key), mock.patch.dict(record, {key: value}):
                if value is None:
                    del record[key]
                with self.assertRaises(ValueError):
                    self.validate()
        with (mock.patch.object(runner.os, 'getppid', return_value=os.getppid() + 1),
              mock.patch.object(runner.subprocess, 'run', return_value=mock.Mock(stdout=b'[]'))):
            with self.assertRaisesRegex(ValueError, 'active acceptance wrapper'):
                self.validate()
        self.config.unlink()
        os.link(self.backup, self.config)
        with self.assertRaisesRegex(ValueError, 'independent file'):
            self.validate()

    def test_acceptance_owner_allows_known_windows_python_launcher(self):
        owner_pid = os.getppid()
        process = dict(ProcessId=owner_pid + 1, ParentProcessId=owner_pid, ExecutablePath=sys.executable)
        with (mock.patch.object(runner.os, 'getppid', return_value=owner_pid + 1),
              mock.patch.object(runner.subprocess, 'run',
                                return_value=mock.Mock(stdout=json.dumps([process]).encode('utf-8')))):
            self.assertTrue(runner.acceptance_owner_is_parent(owner_pid))
            self.assertFalse(runner.acceptance_owner_is_parent(owner_pid + 2))

    def test_preflight_binds_original_and_runner_rechecks_hash_under_guard(self):
        with mock.patch.dict(self.receipt, installation_verified=False):
            with self.assertRaisesRegex(ValueError, 'ReShade.ini hash mismatch'):
                self.validate(preflight=True)
            self.config.write_bytes(self.backup.read_bytes())
            self.validate(preflight=True)
        self.config.write_bytes(b'test preferences\r\n')
        self.cfg['update_preferences_fixture'] = self.validate()
        self.backup.write_bytes(b'changed after preflight')
        with self.assertRaisesRegex(ValueError, 'changed before launch'):
            with runner.protected_game_run(self.cfg, self.root / 'attempt', runner.protected_game_files(self.cfg)):
                self.fail('Fixture with a changed backup reached launch')


class DumpTests(unittest.TestCase):
    def setUp(self):
        (runner.ROOT / 'tmp').mkdir(exist_ok=True)
        self.temp = project_temporary_directory()
        self.addCleanup(self.temp.cleanup)
        self.path = Path(self.temp.name) / 'progress.json'
        runner.dump(self.path, {'state': 'old'})
        self.before = self.path.read_bytes()

    @contextmanager
    def reader_without_delete_share(self):
        kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel32.CreateFileW.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                        ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE)
        kernel32.CreateFileW.restype = wintypes.HANDLE
        kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)
        kernel32.CloseHandle.restype = wintypes.BOOL
        handle = kernel32.CreateFileW(str(self.path), 0x80000000, 0x1 | 0x2, None, 3, 0, None)
        if handle == wintypes.HANDLE(-1).value:
            raise ctypes.WinError(ctypes.get_last_error())

        def release():
            nonlocal handle
            if handle is not None:
                owned, handle = handle, None
                if not kernel32.CloseHandle(owned):
                    raise ctypes.WinError(ctypes.get_last_error())

        try:
            yield release
        finally:
            release()

    def test_plain_write_replaces_complete_json_without_sleep(self):
        with mock.patch.object(runner.time, 'sleep') as sleep:
            runner.dump(self.path, {'state': 'new', 'text': '\u6d4b\u8bd5'})
        sleep.assert_not_called()
        self.assertEqual(json.loads(self.path.read_text(encoding='utf-8')),
                         {'state': 'new', 'text': '\u6d4b\u8bd5'})
        self.assertFalse(Path(str(self.path) + '.tmp').exists())

    def test_old_replace_fails_under_real_windows_reader(self):
        temp = Path(str(self.path) + '.tmp')
        temp.write_text(json.dumps({'state': 'new'}), encoding='utf-8')
        with self.reader_without_delete_share():
            with self.assertRaises(PermissionError) as raised:
                runner.os.replace(temp, self.path)
            self.assertIn(raised.exception.winerror, (5, 32))
            self.assertEqual(self.path.read_bytes(), self.before)

    def test_real_windows_reader_release_allows_atomic_update(self):
        with self.reader_without_delete_share() as release:
            timer = threading.Timer(0.1, release)
            timer.start()
            try:
                with mock.patch.object(runner.os, 'replace', wraps=runner.os.replace) as replace:
                    runner.dump(self.path, {'state': 'new'})
            finally:
                timer.join()
        self.assertGreater(replace.call_count, 1)
        self.assertEqual(json.loads(self.path.read_text(encoding='utf-8')), {'state': 'new'})
        self.assertFalse(Path(str(self.path) + '.tmp').exists())

    def test_permanent_real_windows_reader_fails_bounded_and_preserves_json(self):
        with self.reader_without_delete_share():
            started = time.monotonic()
            with self.assertRaises(PermissionError) as raised:
                runner.dump(self.path, {'state': 'new'})
            elapsed = time.monotonic() - started
            self.assertIn(raised.exception.winerror, (5, 32))
            self.assertGreaterEqual(elapsed, 0.45)
            self.assertLess(elapsed, 1.5)
            self.assertEqual(self.path.read_bytes(), self.before)
            self.assertEqual(json.loads(Path(str(self.path) + '.tmp').read_text(encoding='utf-8')),
                             {'state': 'new'})

    def test_retry_deadline_preserves_original_error(self):
        for code in (5, 32):
            with self.subTest(winerror=code):
                error = ctypes.WinError(code)
                with (mock.patch.object(runner.os, 'replace', side_effect=error) as replace,
                      mock.patch.object(runner.time, 'monotonic', side_effect=[1, 1.1, 1.5]),
                      mock.patch.object(runner.time, 'sleep') as sleep):
                    with self.assertRaises(PermissionError) as raised:
                        runner.dump(self.path, {'state': 'new'})
                self.assertIs(raised.exception, error)
                self.assertEqual(replace.call_count, 3)
                self.assertEqual(sleep.call_args_list, [mock.call(0.025), mock.call(0.025)])
                self.assertEqual(self.path.read_bytes(), self.before)

    def test_unrelated_replace_errors_are_not_retried(self):
        for error in (PermissionError('non-Windows permission error'), ctypes.WinError(2),
                      ctypes.WinError(19), OSError('other I/O failure')):
            with self.subTest(error=repr(error)):
                with (mock.patch.object(runner.os, 'replace', side_effect=error) as replace,
                      mock.patch.object(runner.time, 'sleep') as sleep):
                    with self.assertRaises(OSError) as raised:
                        runner.dump(self.path, {'state': 'new'})
                self.assertIs(raised.exception, error)
                replace.assert_called_once()
                sleep.assert_not_called()
                self.assertEqual(self.path.read_bytes(), self.before)

    def test_temporary_write_error_is_not_retried(self):
        error = ctypes.WinError(5)
        with (mock.patch.object(Path, 'write_text', side_effect=error) as write,
              mock.patch.object(runner.os, 'replace') as replace,
              mock.patch.object(runner.time, 'sleep') as sleep):
            with self.assertRaises(PermissionError) as raised:
                runner.dump(self.path, {'state': 'new'})
        self.assertIs(raised.exception, error)
        write.assert_called_once()
        replace.assert_not_called()
        sleep.assert_not_called()
        self.assertEqual(self.path.read_bytes(), self.before)


class MotionPreviewTests(unittest.TestCase):
    def setUp(self):
        (runner.ROOT / 'tmp').mkdir(exist_ok=True)
        self.temp = project_temporary_directory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def motion_recording(self, name, size=(1920, 1080), **fields):
        out = self.root / name
        runner.output_lifecycle.open_game_capture(runner.ROOT, out)
        runner.dump(out / 'protected-files.json', [])
        motion = out / 'motion-off'
        (motion / 'frames').mkdir(parents=True)
        frames = []
        for index, color in enumerate(('red', 'green', 'blue')):
            path = motion / f'frames/{index:04}.jpg'
            with Image.new('RGB', size, color) as image:
                image.save(path)
            frames.append(dict(index=index, file=f'frames/{index:04}.jpg',
                sha256=runner.sha(path), bytes=path.stat().st_size,
                capture_begin_ns=index * 200000000))
        recording = motion / 'recording.json'
        runner.dump(recording, dict(status='complete', width=size[0], height=size[1],
                                    frames=frames, **fields))
        return out, recording, frames

    def test_motion_preview_default_and_recording_width_preserve_aspect_and_cleanup(self):
        for width, size, expected in ((None, (1920, 1080), (1280, 720)),
                                      (1920, (1920, 1080), (1920, 1080)),
                                      (None, (1080, 1920), (405, 720))):
            with self.subTest(width=width, size=size), mock.patch.dict(runner.output_lifecycle.os.environ, {
                    'NR_NEXUS_TEST_BUDGET_BYTES': '0', 'NR_NEXUS_TEST_KEEP_RAW': '0'}):
                fields = {} if width is None else dict(preview_width=width)
                out, recording, frames = self.motion_recording(f'{width}-{size[0]}', size, **fields)
                runner.finish_artifacts(out, dict(result='passed'), collectors_stopped=True,
                                        game_exited=True, originals_restored=True)
                summary = json.loads((recording.parent / 'preview-summary.json').read_text())
                self.assertEqual(summary['source_sha256'], runner.sha(recording))
                self.assertTrue(summary['source_hashes_verified'])
                self.assertEqual(summary['preview_size'], list(expected))
                self.assertEqual(summary['frame_count'], len(frames))
                self.assertEqual(summary['duration_ms'], [200, 200, 200])
                with Image.open(recording.parent / 'preview.webp') as image:
                    self.assertEqual(image.size, expected)
                    self.assertEqual(image.n_frames, len(frames))
                    for index in range(len(frames)):
                        image.seek(index)
                        image.load()
                        self.assertEqual(image.info['duration'], 200)
                for index, frame in enumerate(frames):
                    self.assertEqual((recording.parent / frame['file']).exists(), index != 1)

    def test_motion_preview_rejects_invalid_recording_width_and_preserves_sources(self):
        for index, width in enumerate((None, True, 1280.0, '1920', 63, 1921)):
            with self.subTest(width=width):
                _, recording, frames = self.motion_recording(str(index), preview_width=width)
                with self.assertRaisesRegex(ValueError, 'preview_width.*integer.*64.*1920'):
                    runner.summarize_motion(recording)
                self.assertFalse((recording.parent / 'preview.webp').exists())
                for frame in frames:
                    source = recording.parent / frame['file']
                    self.assertEqual(source.stat().st_size, frame['bytes'])
                    self.assertEqual(runner.sha(source), frame['sha256'])


class ExitTests(unittest.TestCase):
    def setUp(self):
        (runner.ROOT / 'tmp').mkdir(exist_ok=True)
        self.temp = project_temporary_directory()
        self.addCleanup(self.temp.cleanup)
        self.out = Path(self.temp.name)
        self.session = runner.Session(dict(executable=str(self.out / 'game.exe'), logs=[]), self.out)
        self.session.window = dict(pid=123, created=1, hwnd=456, path='game.exe')
        park_patch = mock.patch.object(runner.desktop, 'park_cursor')
        self.park_cursor = park_patch.start()
        self.addCleanup(park_patch.stop)

    def test_manual_menu_checks_module_without_automated_ui(self):
        self.session.cfg.update(manual_ime_session=True, capture_hold_seconds=900)
        with (mock.patch.object(self.session, 'main_menu', side_effect=AssertionError('No automatic UI')),
              mock.patch.object(self.session, 'check_mod') as check_mod,
              mock.patch.object(self.session, 'capture_hold') as capture_hold):
            self.session.menu()
        check_mod.assert_called_once_with()
        capture_hold.assert_called_once_with()
        self.assertEqual(self.session.ui_state, 'manual_menu')

    def test_shutdown_scene_uses_exit_focus_validation_without_full_ocr_gate(self):
        self.session.ui_state = 'scene'
        with mock.patch.object(runner.desktop, 'same_process', side_effect=[True, False]), \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'request_exit') as request_exit, \
                mock.patch.object(self.session, 'wait_text', side_effect=AssertionError('redundant OCR gate')):
            self.session.shutdown()
        key.assert_called_once_with('ESC')
        request_exit.assert_called_once()

    def test_baseline_confirms_addon_absence_in_disk_and_modules(self):
        self.session.cfg.update(required_module='renodx-dlss5.addon64', addon_absent_control=True)
        with mock.patch.object(runner.desktop, 'modules', return_value=['C:/game/dxgi.dll']):
            self.session.check_mod()
        self.assertEqual(self.session.status['mod_load'], 'baseline_addon_absence_confirmed')

    def test_baseline_rejects_addon_loaded_from_another_directory(self):
        self.session.cfg.update(required_module='renodx-dlss5.addon64', addon_absent_control=True)
        with mock.patch.object(runner.desktop, 'modules', return_value=['C:/other/RENODX-DLSS5.ADDON64']):
            with self.assertRaisesRegex(RuntimeError, 'baseline_addon_still_present'):
                self.session.check_mod()

    def test_verified_modules_reuse_observed_paths_once(self):
        addon = self.out / 'renodx-dlss5.addon64'
        runtime = self.out / 'NR-Nexus' / 'nvngx_dlss.dll'
        runtime.parent.mkdir()
        addon.write_bytes(b'addon')
        runtime.write_bytes(b'runtime')
        self.session.cfg.update(required_module=addon.name, addon_sha256=runner.sha(addon))
        paths = [str(addon), str(runtime)]
        with mock.patch.object(runner.desktop, 'modules', return_value=paths) as enumerate_modules, \
             mock.patch.object(runner.crash_evidence, 'modules', wraps=runner.crash_evidence.modules) as snapshot:
            self.session.check_mod()
            first = (self.out / 'verified-module-identities.json').read_bytes()
            self.session.check_mod()
        self.assertEqual(enumerate_modules.call_count, 2)
        snapshot.assert_called_once()
        self.assertEqual((self.out / 'verified-module-identities.json').read_bytes(), first)
        entries = json.loads(first)['modules']
        self.assertEqual([entry['path'] for entry in entries], paths)
        self.assertTrue(all(entry['hash_status'] == 'hashed' for entry in entries))
        self.assertEqual(entries[1]['disk_sha256'], runner.sha(runtime))


    def test_smoke_pause_uses_observed_focus_without_requiring_full_ocr_sentence(self):
        order = []
        with mock.patch.object(self.session, 'main_menu'), \
                mock.patch.object(self.session, 'check_mod'), \
                mock.patch.object(self.session, 'select_menu') as select_menu, \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'load_save'), \
                mock.patch.object(self.session, 'wait_scene'), \
                mock.patch.object(self.session, 'evidence'), \
                mock.patch.object(self.session, 'capture_hold', side_effect=lambda: order.append('capture')), \
                mock.patch.object(self.session, 'scene_health', side_effect=lambda: order.append('health')), \
                mock.patch.object(self.session, 'wait_text', side_effect=AssertionError('redundant ordered OCR gate')):
            self.session.smoke()
        self.assertEqual(select_menu.call_args_list, [mock.call('继续', runner.PAUSE_MENU)])
        self.assertEqual(key.call_args_list, [mock.call('ESC'), mock.call('ESC')])
        self.assertEqual(order, ['health', 'capture'])
        self.assertEqual(self.session.status['functionality'],
            'pause_and_resume_input_response_confirmed_mod_features_not_tested')

    def test_visible_unique_save_is_clicked_before_traversing_other_rows(self):
        self.session.cfg.update(save_modified='2026-10-14T01:08:30', save='manual.sav', save_sha256='hash')
        wrong = dict(timestamp='2026-10-14T01:35:49', y=100, selected=True, text='autosave')
        target = dict(timestamp='2026-10-14T01:08:30', y=200, selected=False, text='unique manual timestamp')
        selected = dict(target, selected=True)
        with mock.patch.object(self.session, 'observe', return_value={'lines': []}), \
                mock.patch.object(runner, 'save_rows', side_effect=[[wrong, target], [selected]]), \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'click_text') as click, \
                mock.patch.object(self.session, 'evidence'), \
                mock.patch.object(runner.time, 'sleep'):
            self.session.load_save()
        self.assertEqual(key.call_args_list, [mock.call('ENTER')])
        click.assert_called_once_with({'lines': []}, 'uniquemanualtimestamp')
        receipt = json.loads((self.out / 'save-selection.json').read_text(encoding='utf-8'))
        self.assertEqual(receipt['timestamp'], '2026-10-14T01:08:30')

    def test_unparsed_focused_save_can_click_unique_target_then_reobserve(self):
        # A focused 10:33:13 row may be read as 10:3:13,
        # while the next row's target timestamp remained intact.
        self.session.cfg.update(save_modified='2026-10-14T01:08:30',
                                save='manual.sav', save_sha256='hash')
        image = Image.new('RGB', (1920, 1080), 'black')
        draw = ImageDraw.Draw(image)
        draw.rectangle((557, 544, 1610, 610), outline='white', width=2)
        image.save(self.out / 'latest.png')
        obs = dict(scale=1, lines=[dict(text=text, words=[dict(x=570, y=y, width=440, height=23)])
            for text, y in [('其他存档 - 2026年11月1日 10：3：13', 566),
                            ('目标存档 - 2026年10月14日 1：08：30', 629)]])
        rows = runner.save_rows(self.out / 'latest.png', obs)
        self.assertEqual(len(rows), 1)
        self.assertFalse(rows[0]['selected'])
        selected = dict(rows[0], selected=True)
        with mock.patch.object(self.session, 'observe', return_value=obs) as observe, \
                mock.patch.object(runner, 'save_rows', side_effect=[rows, [selected]]), \
                mock.patch.object(self.session, 'click_text') as click, \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'evidence'), mock.patch.object(runner.time, 'sleep'):
            self.session.load_save()
        self.assertEqual(observe.call_count, 2)
        click.assert_called_once_with(obs, runner.compact(rows[0]['text']))
        key.assert_called_once_with('ENTER')

    def test_target_click_without_observed_focus_never_loads_or_repeats_click(self):
        self.session.cfg.update(save_modified='2026-10-14T01:08:30', max_save_steps=3)
        target = dict(timestamp='2026-10-14T01:08:30', y=640.5, selected=False, text='target')
        with mock.patch.object(self.session, 'observe', return_value={}), \
                mock.patch.object(runner, 'save_rows', return_value=[target]), \
                mock.patch.object(self.session, 'click_text') as click, \
                mock.patch.object(self.session, 'key') as key, mock.patch.object(runner.time, 'sleep'):
            with self.assertRaisesRegex(TimeoutError, 'save_selection_timeout'):
                self.session.load_save()
        click.assert_called_once()
        key.assert_not_called()
        self.assertFalse((self.out / 'save-selection.json').exists())

    def test_duplicate_target_timestamp_rejected_even_if_one_has_focus(self):
        self.session.cfg.update(save_modified='2026-10-14T01:08:30')
        target = dict(timestamp='2026-10-14T01:08:30', y=640.5, selected=True, text='target')
        with mock.patch.object(self.session, 'observe', return_value={}), \
                mock.patch.object(runner, 'save_rows', return_value=[target, dict(target, selected=False)]), \
                mock.patch.object(self.session, 'click_text') as click, \
                mock.patch.object(self.session, 'key') as key:
            with self.assertRaisesRegex(RuntimeError, 'ambiguous_ui_save_timestamp'):
                self.session.load_save()
        click.assert_not_called()
        key.assert_not_called()

    def test_save_click_direct_load_waits_for_save_list_exit_without_enter(self):
        self.session.cfg.update(save_modified='2026-10-14T01:08:30', save='manual.sav',
                                save_sha256='hash', load_timeout=120)
        self.session.ui_state = 'load_menu'
        target = dict(timestamp='2026-10-14T01:08:30', selected=False, text='target', y=640)
        observations = [dict(text='target'), dict(text='loading tip')]
        with mock.patch.object(self.session, 'observe', side_effect=observations) as observe, \
                mock.patch.object(runner, 'save_rows', side_effect=[[target], []]), \
                mock.patch.object(self.session, 'click_text') as click, \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'evidence'), \
                mock.patch.object(self.session, 'wait_scene', side_effect=AssertionError('load transition is separate')), \
                mock.patch.object(runner.time, 'sleep'):
            self.session.load_save()
        click.assert_called_once()
        key.assert_not_called()
        self.assertEqual(self.session.ui_state, 'loading')
        self.assertEqual(observe.call_count, 2)
        receipt = json.loads((self.out / 'save-selection.json').read_text())
        self.assertEqual(receipt['timestamp'], target['timestamp'])
        self.assertIn('load menu exited', receipt['basis'])
        self.session.ui_state = 'scene'
        with mock.patch.object(runner.desktop, 'same_process', side_effect=[True, False]), \
                mock.patch.object(self.session, 'key') as exit_key, \
                mock.patch.object(self.session, 'request_exit') as request_exit:
            self.session.shutdown()
        exit_key.assert_called_once_with('ESC')
        request_exit.assert_called_once()

    def test_save_click_does_not_confirm_if_save_list_remains(self):
        self.session.cfg.update(save_modified='2026-10-14T01:08:30', max_save_steps=3)
        self.session.ui_state = 'load_menu'
        target = dict(timestamp='2026-10-14T01:08:30', selected=False, text='target', y=640)
        with mock.patch.object(self.session, 'observe', return_value=dict(text='unrelated screen text')), \
                mock.patch.object(runner, 'save_rows', return_value=[target]), \
                mock.patch.object(self.session, 'click_text') as click, \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(runner.time, 'sleep'):
            with self.assertRaisesRegex(TimeoutError, 'save_selection_timeout'):
                self.session.load_save()
        click.assert_called_once()
        key.assert_not_called()
        self.assertEqual(self.session.ui_state, 'load_menu')
        self.assertFalse((self.out / 'save-selection.json').exists())

    def test_unknown_timestamp_does_not_click_or_enter(self):
        self.session.cfg.update(save_modified='2026-10-14T01:08:30', max_save_steps=2)
        with mock.patch.object(self.session, 'observe', return_value=dict(text='unknown')), \
                mock.patch.object(runner, 'save_rows', return_value=[]), \
                mock.patch.object(self.session, 'click_text') as click, \
                mock.patch.object(self.session, 'key') as key, mock.patch.object(runner.time, 'sleep'):
            with self.assertRaises(TimeoutError):
                self.session.load_save()
        click.assert_not_called()
        key.assert_not_called()

    def test_load_wait_requires_menu_exit_and_ignores_scene_text(self):
        self.session.ui_state = 'loading'
        self.session.cfg['load_timeout'] = 120
        self.session.cfg.pop('scene_patterns', None)
        target = dict(timestamp='2026-10-14T01:08:30', selected=True, text='save row', y=640)
        observations = [dict(text='expected quest'), dict(text='wrong quest'), dict(text='')]
        with mock.patch.object(self.session, 'observe', side_effect=observations) as observe, \
                mock.patch.object(runner, 'save_rows', side_effect=[[target], [], []]), \
                mock.patch.object(self.session, 'event') as event, \
                mock.patch.object(runner.time, 'sleep'):
            result = self.session.wait_scene()
        self.assertEqual(result['text'], '')
        self.assertEqual(observe.call_count, 3)
        self.assertTrue(all(call.kwargs['region_state'] == 'load_menu' for call in observe.call_args_list))
        self.assertEqual(self.session.ui_state, 'scene')
        event.assert_called_once_with('gameplay_transition_confirmed', from_state='loading',
                                      basis='menu_absent_in_two_observations')

    def test_save_list_parks_cursor_before_capture_without_clicking(self):
        self.session.ui_state = 'load_menu'
        self.session.cfg['ocr_executable'] = 'unused-mocked-ocr'
        Image.new('RGB', (3840, 2160)).save(self.out / 'latest.png')
        order = []
        self.park_cursor.side_effect = lambda *a, **k: order.append('park')
        result = mock.Mock(returncode=0, stdout=b'{"text":"target","lines":[]}')
        with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(self.session, 'activate'), \
                mock.patch.object(runner.desktop, 'capture', side_effect=lambda *a, **k: order.append('capture') or {}), \
                mock.patch.object(runner.subprocess, 'run', return_value=result), \
                mock.patch.object(runner.desktop, 'click') as click:
            obs = self.session.observe('save-list')
        self.assertEqual(order, ['park', 'capture'])
        self.assertEqual(obs['scale'], .5)
        click.assert_not_called()
        self.assertEqual(self.session.ui_state, 'load_menu')

    def test_cursor_park_failure_blocks_capture_and_further_game_input(self):
        self.session.ui_state = 'load_menu'
        self.park_cursor.side_effect = RuntimeError('focus changed')
        with mock.patch.object(self.session, 'activate'), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.desktop, 'capture') as capture, \
                mock.patch.object(self.session, 'key') as key:
            with self.assertRaisesRegex(RuntimeError, 'focus changed'):
                self.session.observe('save-list')
            self.session.shutdown()
        capture.assert_not_called()
        key.assert_not_called()
        self.assertTrue(self.session.automation_input_blocked)

    def test_post_click_menu_probe_never_moves_cursor_even_after_menu_frame(self):
        self.session.ui_state = 'load_menu'
        self.session.cfg['ocr_executable'] = 'unused-mocked-ocr'
        Image.new('RGB', (1920, 1080)).save(self.out / 'latest.png')
        result = mock.Mock(returncode=0, stdout=b'{"text":"","lines":[]}')
        with mock.patch.object(self.session, 'activate'), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.desktop, 'capture', return_value={}), \
                mock.patch.object(runner.subprocess, 'run', return_value=result):
            self.session.observe('save-list', region_state='load_menu')
        self.park_cursor.assert_not_called()

    def test_save_click_remaining_menu_does_not_start_scene_wait(self):
        self.session.cfg.update(save_modified='2026-10-14T01:08:30', max_save_steps=3)
        target = dict(timestamp='2026-10-14T01:08:30', y=640, selected=False, text='target')
        with mock.patch.object(self.session, 'observe', return_value=dict(text='expected quest')), \
                mock.patch.object(runner, 'save_rows', return_value=[target]), \
                mock.patch.object(self.session, 'click_text'), \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'wait_scene') as wait_scene, \
                mock.patch.object(runner.time, 'sleep'):
            with self.assertRaisesRegex(TimeoutError, 'save_selection_timeout'):
                self.session.load_save()
        key.assert_not_called()
        wait_scene.assert_not_called()
        self.assertEqual(self.session.ui_state, 'load_menu')

    def test_resume_wait_requires_pause_menu_exit_without_scene_text(self):
        self.session.ui_state = 'scene'
        self.session.cfg.pop('scene_patterns', None)
        observations = [dict(text='继续'), dict(text=''), dict(text='')]
        with mock.patch.object(self.session, 'observe', side_effect=observations) as observe, \
                mock.patch.object(self.session, 'event'), \
                mock.patch.object(runner.time, 'sleep'):
            self.session.wait_scene(timeout=20)
        self.assertEqual(observe.call_count, 3)
        self.assertTrue(all(call.kwargs['region_state'] == 'pause_menu' for call in observe.call_args_list))
        self.assertEqual(self.session.ui_state, 'scene')

    def test_pending_save_click_shutdown_does_not_send_menu_escape(self):
        self.session.ui_state = 'save_click_pending'
        with mock.patch.object(runner.desktop, 'same_process', side_effect=[True, False]), \
                mock.patch.object(self.session, 'observe', return_value=dict(text='unknown')), \
                mock.patch.object(self.session, 'key') as key:
            with self.assertRaisesRegex(RuntimeError, 'No commissioned exit route'):
                self.session.shutdown()
        key.assert_not_called()

    def test_calibration_load_and_pause_keep_exit_route_without_claiming_scene_acceptance(self):
        commands = iter([{'action': 'load_menu'}, {'action': 'load_save'},
                         {'action': 'pause_menu'}, {'action': 'menu_exit'}])

        def next_command(*_args):
            if not (self.out / 'command.json').exists():
                runner.dump(self.out / 'command.json', next(commands))

        def exit_with_pause_state():
            self.assertEqual(self.session.ui_state, 'pause_menu')

        with mock.patch.object(self.session, 'main_menu', side_effect=next_command), \
                mock.patch.object(self.session, 'select_menu'), \
                mock.patch.object(self.session, 'key'), \
                mock.patch.object(self.session, 'check_mod') as check_mod, \
                mock.patch.object(self.session, 'load_save') as load_save, \
                mock.patch.object(self.session, 'wait_text') as wait_text, \
                mock.patch.object(self.session, 'observe', side_effect=next_command), \
                mock.patch.object(self.session, 'evidence'), \
                mock.patch.object(self.session, 'request_exit', side_effect=exit_with_pause_state), \
                mock.patch.object(runner.time, 'sleep'):
            self.session.calibrate()
        check_mod.assert_called_once()
        load_save.assert_called_once()
        wait_text.assert_called_once()
        self.assertEqual(self.session.status['save_load'], 'not_tested')

    def test_calibration_rejects_pause_before_requesting_scene_load(self):
        runner.dump(self.out / 'command.json', {'action': 'pause_menu'})
        self.session.ui_state = 'main_menu'
        with mock.patch.object(self.session, 'main_menu'), \
                mock.patch.object(self.session, 'key') as key:
            with self.assertRaisesRegex(ValueError, 'requires a requested scene load'):
                self.session.calibrate()
        key.assert_not_called()

    def test_capture_hold_argument_range_and_supported_scenarios(self):
        for value in ('-1', '1', '9', '901', 'not-an-integer'):
            with self.subTest(value=value), self.assertRaises(runner.argparse.ArgumentTypeError):
                runner.parse_capture_hold_seconds(value)
        self.assertEqual(runner.parse_capture_hold_seconds('0'), 0)
        self.assertEqual(runner.parse_capture_hold_seconds('10'), 10)
        self.assertEqual(runner.parse_capture_hold_seconds('120'), 120)
        self.assertEqual(runner.parse_capture_hold_seconds('900'), 900)
        runner.validate_capture_hold_scenario('menu', 900)
        with self.assertRaisesRegex(ValueError, 'only supported for smoke or menu'):
            runner.validate_capture_hold_scenario('calibrate', 10)

    def test_menu_hold_verifies_loaded_addon_without_loading_a_save(self):
        with mock.patch.object(self.session, 'main_menu') as main_menu, \
                mock.patch.object(self.session, 'check_mod') as check_mod, \
                mock.patch.object(self.session, 'capture_hold') as hold, \
                mock.patch.object(self.session, 'load_save', side_effect=AssertionError('IME needs no save')):
            self.session.cfg['capture_hold_seconds'] = 900
            self.session.menu()
        main_menu.assert_called_once()
        check_mod.assert_called_once()
        hold.assert_called_once()

    def test_capture_hold_requires_strict_matching_pid_completion_signal(self):
        self.session.cfg.update(scenario='smoke', capture_hold_seconds=10)
        foreground = dict(hwnd=456, pid=123, created=1, elapsed_ms=12)
        signal = self.out / 'capture-complete.json'
        for contents in ('[]', '{"pid":123,"pid":123,"completed":true}',
                         '{"pid":123,"completed":1}', '{"pid":123,"completed":NaN}'):
            signal.write_text(contents, encoding='utf-8')
            self.assertFalse(runner.capture_complete(self.out, 123), contents)
        runner.dump(signal, dict(pid=999, completed=True))

        def write_matching_signal(_seconds):
            runner.dump(signal, dict(pid=123, completed=True))

        with mock.patch.object(runner.desktop, 'ensure_foreground', return_value=foreground) as activate, \
                mock.patch.object(runner.desktop, 'same_process', return_value=True) as same_process, \
                mock.patch.object(runner.time, 'monotonic', side_effect=[0, 0]), \
                mock.patch.object(runner.time, 'sleep', side_effect=write_matching_signal) as sleep:
            self.session.capture_hold()
        activate.assert_called_once_with(self.session.window)
        self.assertEqual(same_process.call_count, 2)
        sleep.assert_called_once_with(1)
        ready = json.loads((self.out / 'capture-ready.json').read_text(encoding='utf-8'))
        self.assertEqual(ready['pid'], 123)
        self.assertEqual(ready['identity'], self.session.window)
        self.assertIs(ready['automatic_foreground'], True)
        self.assertEqual(ready['foreground'], foreground)
        self.assertFalse(self.session.automation_input_blocked)
        self.assertTrue(ready['time'])
        self.assertEqual(self.session.status['capture_hold'], 'completed_by_signal')

    def test_capture_hold_process_exit_fails(self):
        self.session.cfg.update(scenario='smoke', capture_hold_seconds=10)
        with mock.patch.object(runner.desktop, 'ensure_foreground', return_value={}), \
                mock.patch.object(runner.desktop, 'same_process', return_value=False), \
                mock.patch.object(runner.time, 'sleep') as sleep:
            with self.assertRaisesRegex(RuntimeError, 'capture_hold_process_exited'):
                self.session.capture_hold()
        sleep.assert_not_called()
        self.assertEqual(self.session.status['capture_hold'], 'process_exited')
        events = [json.loads(line) for line in (self.out / 'events.jsonl').read_text(encoding='utf-8').splitlines()]
        self.assertIn('capture_hold_process_exit', [event['kind'] for event in events])

    def test_automatic_capture_completion_releases_hold_without_human_confirmation(self):
        import fg_acceptance

        self.session.cfg.update(scenario='smoke', capture_hold_seconds=10)
        runner.dump(self.out / 'owned-process.json', self.session.window)
        receipt = dict(hwnd=456, pid=123, created=1, elapsed_ms=12)

        def collect_when_ready(_seconds):
            self.assertTrue(self.session.automation_input_blocked)
            self.assertTrue((self.out / 'capture-ready.json').exists())
            with mock.patch.object(fg_acceptance.time, 'sleep'):
                fg_acceptance.capture(self.out, nr_off_control=True)

        with mock.patch.object(runner.desktop, 'ensure_foreground', return_value=receipt), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.desktop, 'modules', return_value=[]), \
                mock.patch.object(runner.desktop.u, 'GetForegroundWindow', return_value=456), \
                mock.patch.object(runner.desktop, 'capture') as capture, \
                mock.patch.object(runner.desktop, 'key') as key, \
                mock.patch.object(runner.time, 'monotonic', return_value=0), \
                mock.patch.object(runner.time, 'sleep', side_effect=collect_when_ready) as sleep:
            self.session.capture_hold()
        sleep.assert_called_once_with(1)
        capture.assert_called_once_with(self.session.window, self.out / 'hdr-control-nr-off.png', activate=False)
        key.assert_not_called()
        self.assertTrue(runner.capture_complete(self.out, 123))
        self.assertEqual(self.session.status['capture_hold'], 'completed_by_signal')
        self.assertFalse(self.session.automation_input_blocked)
        self.assertFalse((self.out / 'capture-failed.json').exists())
        self.assertFalse(list(self.out.glob('computer-use-*.json')))

    def test_early_completion_keeps_input_blocked_until_strict_parent_script_ack(self):
        self.session.cfg.update(scenario='smoke', capture_hold_seconds=10, capture_script='fixture.py')
        runner.dump(self.out / 'capture-complete.json', dict(pid=123, completed=True))
        invalid = [
            '[]', '{', '{"pid":999,"exit_code":0}',
            '{"pid":true,"exit_code":0}', '{"pid":"123","exit_code":0}',
            '{"pid":123,"exit_code":1}', '{"pid":123,"exit_code":false}',
            '{"pid":123,"exit_code":0.0}', '{"pid":123,"exit_code":"0"}',
            '{"pid":123,"exit_code":0,"exit_code":0}',
            '{"pid":123,"exit_code":NaN}',
        ]
        pending = iter(invalid + ['{"pid":123,"exit_code":0}'])

        def parent_progress(_seconds):
            self.assertTrue(self.session.automation_input_blocked)
            self.assertEqual(self.session.status['capture_hold'], 'waiting')
            self.assertTrue(runner.capture_complete(self.out, 123))
            self.assertFalse(runner.capture_script_complete(self.out, 123))
            (self.out / 'capture-script-result.json').write_text(next(pending), encoding='utf-8')

        with mock.patch.object(runner.desktop, 'ensure_foreground', return_value={}), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.desktop, 'key') as key, \
                mock.patch.object(runner.time, 'monotonic', return_value=0), \
                mock.patch.object(runner.time, 'sleep', side_effect=parent_progress) as sleep:
            self.session.capture_hold()
        self.assertEqual(sleep.call_count, len(invalid) + 1)
        key.assert_not_called()
        self.assertTrue(runner.capture_script_complete(self.out, 123))
        self.assertEqual(self.session.status['capture_hold'], 'completed_by_signal')
        self.assertFalse(self.session.automation_input_blocked)

    def test_capture_hold_expiry_blocks_game_input_and_fails_closed(self):
        self.session.cfg.update(scenario='smoke', capture_hold_seconds=10)
        with mock.patch.object(runner.desktop, 'ensure_foreground', return_value={}), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.time, 'monotonic', side_effect=[0, 0, 10]), \
                mock.patch.object(runner.time, 'sleep'):
            with self.assertRaisesRegex(TimeoutError, 'capture_hold_timeout'):
                self.session.capture_hold()
        self.assertEqual(self.session.status['capture_hold'], 'timeout_not_mod_acceptance')
        self.assertTrue(self.session.automation_input_blocked)
        events = [json.loads(line) for line in (self.out / 'events.jsonl').read_text(encoding='utf-8').splitlines()]
        self.assertEqual(events[-1]['kind'], 'capture_hold_timeout')
        self.assertEqual(events[-1]['result'], 'timeout_not_mod_acceptance_no_game_input')
        with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(self.session, 'key', side_effect=AssertionError('No automatic game input')):
            self.session.shutdown()
        self.assertEqual(self.session.status['safe_exit'], 'protected_recovery_required_no_game_input')

    def test_invalid_capture_failure_receipt_still_blocks_game_input(self):
        self.session.cfg.update(scenario='smoke', capture_hold_seconds=10)
        (self.out / 'capture-failed.json').write_text('[]', encoding='utf-8')
        with mock.patch.object(runner.desktop, 'ensure_foreground', return_value={}), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True):
            with self.assertRaisesRegex(RuntimeError, 'capture_automatic_failed'):
                self.session.capture_hold()
        self.assertTrue(self.session.automation_input_blocked)
        with mock.patch.object(self.session, 'key', side_effect=AssertionError('No automatic game input')):
            self.session.shutdown()
        self.assertEqual(self.session.status['safe_exit'], 'protected_recovery_required_no_game_input')

    def test_capture_automatic_activation_failure_keeps_gate_without_ready_or_input(self):
        self.session.cfg.update(scenario='smoke', capture_hold_seconds=60)
        with mock.patch.object(runner.desktop, 'ensure_foreground',
                               side_effect=RuntimeError('automatic activation failed')) as activate, \
                mock.patch.object(runner.desktop, 'key') as key, \
                mock.patch.object(runner.desktop, 'capture') as capture:
            with self.assertRaisesRegex(RuntimeError, 'automatic activation failed'):
                self.session.capture_hold()
        activate.assert_called_once_with(self.session.window)
        key.assert_not_called()
        capture.assert_not_called()
        self.assertTrue(self.session.automation_input_blocked)
        failure = json.loads((self.out / 'capture-failed.json').read_text(encoding='utf-8'))
        self.assertEqual(failure['stage'], 'automatic_foreground_activation')
        self.assertTrue(failure['no_game_input_sent'])
        self.assertFalse((self.out / 'capture-complete.json').exists())
        self.assertFalse((self.out / 'capture-ready.json').exists())

    def test_requested_exit_waits_without_capture_or_close(self):
        self.session.exit_requested = True
        with mock.patch.object(runner.desktop, 'same_process', side_effect=[True, False, False]), \
                mock.patch.object(runner.desktop, 'capture') as capture, \
                mock.patch.object(runner.desktop, 'close') as close, \
                mock.patch.object(runner.time, 'sleep'):
            self.session.shutdown()
        capture.assert_not_called()
        close.assert_not_called()
        self.assertEqual(self.session.status['safe_exit'], 'menu_exit_pending_log_and_crash_check')

    def test_manual_ime_deadline_keeps_waiting_until_matching_completion(self):
        self.session.cfg.update(scenario='menu', capture_hold_seconds=10, manual_ime_session=True)
        with mock.patch.object(runner.desktop, 'ensure_foreground',
                               side_effect=AssertionError('No automatic activation')), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner, 'capture_complete', side_effect=[False, False, True]), \
                mock.patch.object(runner.time, 'monotonic', side_effect=[0, 10, 11]), \
                mock.patch.object(runner.time, 'sleep'), \
                mock.patch.object(self.session, 'key', side_effect=AssertionError('No automatic input')):
            self.session.capture_hold()
        self.assertTrue((self.out / 'manual-intervention-required.json').exists())
        self.assertEqual(self.session.status['capture_hold'], 'completed_by_signal')

    def test_manual_ime_shutdown_waits_for_user_without_game_input_or_termination(self):
        self.session.cfg['manual_ime_session'] = True
        self.session.status['capture_hold'] = 'completed_by_signal'
        with mock.patch.object(runner.desktop, 'same_process', side_effect=[True, False]), \
                mock.patch.object(runner.time, 'sleep'), \
                mock.patch.object(self.session, 'wait_exit') as wait_exit, \
                mock.patch.object(self.session, 'key', side_effect=AssertionError('No automatic input')), \
                mock.patch.object(runner.desktop, 'terminate', side_effect=AssertionError('No force quit')):
            self.session.shutdown()
        wait_exit.assert_called_once_with(timeout=0)
        self.assertTrue(json.loads((self.out / 'manual-exit-ready.json').read_text())['requested'])

    def test_manual_ime_recovery_holds_protection_instead_of_terminating_game(self):
        self.session.cfg['manual_ime_session'] = True
        with mock.patch.object(runner.desktop, 'same_process', side_effect=[True, True, False]), \
                mock.patch.object(runner, 'freeze_logs'), \
                mock.patch.object(runner.time, 'sleep'), \
                mock.patch.object(runner.desktop, 'terminate', side_effect=AssertionError('No force quit')):
            self.assertTrue(runner.recover_owned(self.session.cfg, self.out, self.session.window))
        self.assertTrue((self.out / 'intervention-required.json').exists())

    def test_unrequested_exit_is_not_success(self):
        with mock.patch.object(runner.desktop, 'same_process', return_value=False):
            with self.assertRaisesRegex(RuntimeError, 'without a recorded'):
                self.session.shutdown()
        self.assertEqual(self.session.status['safe_exit'], 'unexpected_exit')

    def test_exit_action_does_not_observe_destroyed_window(self):
        with mock.patch.object(self.session, 'select_menu'), mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'wait_exit') as wait, mock.patch.object(self.session, 'observe') as observe:
            self.session.request_exit()
        key.assert_called_once_with('ENTER')
        wait.assert_called_once()
        observe.assert_not_called()

    def test_paused_exit_requires_observed_confirmation_before_confirm_key(self):
        self.session.ui_state = 'pause_menu'
        with mock.patch.object(self.session, 'select_menu'), mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'wait_text', side_effect=TimeoutError('confirmation missing')), \
                mock.patch.object(self.session, 'wait_exit') as wait:
            with self.assertRaises(TimeoutError):
                self.session.request_exit()
        key.assert_called_once_with('ENTER')
        wait.assert_not_called()
        self.assertFalse(self.session.exit_requested)

    def test_pause_exit_confirmation_uses_displayed_key_then_only_waits(self):
        self.session.ui_state = 'pause_menu'
        with mock.patch.object(self.session, 'select_menu'), mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(self.session, 'wait_text'), mock.patch.object(self.session, 'wait_exit'):
            self.session.request_exit()
        self.assertEqual(key.call_args_list, [mock.call('ENTER'), mock.call('E')])

    def test_save_identity_and_selection_use_timestamp_and_two_frame_edges(self):
        image = Image.new('RGB', (1920, 1080), 'black')
        ImageDraw.Draw(image).rectangle((560, 230, 1610, 295), outline=(110,110,110), width=2)
        path = self.out / 'saves.png'
        image.save(path)
        obs = dict(scale=1, lines=[dict(text=text, words=[dict(x=570,y=y,width=400,height=23)]) for text,y in [
            ('凯尔莫罕 - 2026年10月14日 1：35：49', 189), ('凯尔莫罕 - 2026年10月14日 1：08：30', 252)]])
        rows = runner.save_rows(path,obs)
        self.assertEqual([r['timestamp'] for r in rows if r['selected']], ['2026-10-14T01:08:30'])

    def test_focus_rectangle_requires_both_sides_not_neighbor(self):
        image = Image.new('RGB', (1920, 1080), 'black')
        draw = ImageDraw.Draw(image)
        draw.rectangle((160, 677, 500, 738), outline='white', width=2)
        path = self.out / 'frame.png'
        image.save(path)
        obs = dict(scale=1, lines=[dict(text=label, words=[dict(x=285,y=375+i*46,width=95,height=23)])
                                  for i, label in enumerate(runner.MAIN_MENU)])
        self.assertEqual(runner.focused_menu(path, obs, runner.MAIN_MENU), '退出游戏')
        obs['lines'].pop()
        self.assertEqual(runner.focused_menu(path, obs, runner.MAIN_MENU), '退出游戏')

    def test_pause_menu_focus_matches_4k_scaled_layout_with_unreadable_gwent_row(self):
        image = Image.new('RGB', (3840, 2160), 'black')
        ImageDraw.Draw(image).rectangle((320, 710, 1000, 832), outline='white', width=4)
        path = self.out / 'pause-4k.png'
        image.save(path)
        visible_rows = ['继续', '存储游戏', '读取游戏', '设置', '教程', '巼特牌组', '返回主菜单', '退出游戏']
        obs = dict(scale=.5, lines=[dict(text=label, words=[dict(x=285,y=375+i*46,width=95,height=23)])
                                    for i, label in enumerate(visible_rows)])
        self.assertEqual(runner.focused_menu(path, obs, runner.PAUSE_MENU), '继续')

    def test_dim_menu_focus_keeps_two_edge_and_ambiguity_checks(self):
        image = Image.new('RGB', (1920, 1080), 'black')
        draw = ImageDraw.Draw(image)
        draw.rectangle((160, 400, 500, 461), outline=(115, 115, 115), width=2)
        path = self.out / 'dim-focus.png'
        image.save(path)
        obs = dict(scale=1, lines=[dict(text=label, words=[dict(x=285,y=375+i*46,width=95,height=23)])
                                  for i, label in enumerate(runner.MAIN_MENU)])
        self.assertEqual(runner.focused_menu(path, obs, runner.MAIN_MENU), '新游戏')
        draw.rectangle((160, 677, 500, 738), outline=(115, 115, 115), width=2)
        image.save(path)
        self.assertIsNone(runner.focused_menu(path, obs, runner.MAIN_MENU))

    def test_transient_unknown_menu_focus_reobserves_without_input(self):
        with mock.patch.object(self.session, 'observe', return_value={}), \
                mock.patch.object(runner, 'focused_menu', side_effect=[None, '继续']), \
                mock.patch.object(self.session, 'evidence'), \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(runner.time, 'sleep'):
            self.session.select_menu('继续', runner.PAUSE_MENU)
        key.assert_not_called()

    def test_persistent_unknown_menu_focus_still_rejects_input(self):
        with mock.patch.object(self.session, 'observe', return_value={}), \
                mock.patch.object(runner, 'focused_menu', return_value=None), \
                mock.patch.object(self.session, 'key') as key, \
                mock.patch.object(runner.time, 'sleep'):
            with self.assertRaisesRegex(RuntimeError, 'menu_focus_unknown'):
                self.session.select_menu('继续', runner.PAUSE_MENU)
        key.assert_not_called()

    def test_observe_parks_cursor_before_capturing_menu_states(self):
        for ui_state, region_state, should_park in (
                ('main_menu', None, True), ('pause_menu', None, True),
                ('load_menu', None, True), ('starting', 'load_menu', False),
                ('scene', None, False)):
            with self.subTest(ui_state=ui_state, region_state=region_state):
                self.session.ui_state = ui_state
                self.session.cfg['ocr_executable'] = 'ocr.exe'
                order = []
                image = mock.MagicMock()
                image.__enter__.return_value = image
                image.width, image.height = 1920, 1080
                image.resize.return_value = image
                image.crop.return_value = image
                result = mock.Mock(returncode=0, stdout=b'{"text":"","lines":[]}')
                with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                        mock.patch.object(self.session, 'activate'), \
                        mock.patch.object(runner.desktop, 'park_cursor',
                                          side_effect=lambda *_, **__: order.append('park')), \
                        mock.patch.object(runner.desktop, 'capture',
                                          side_effect=lambda *_, **__: order.append('capture') or {}), \
                        mock.patch.object(runner.Image, 'open', return_value=image), \
                        mock.patch.object(runner.subprocess, 'run', return_value=result):
                    self.session.observe('cursor-test', region_state=region_state)
                self.assertEqual(order, ['park', 'capture'] if should_park else ['capture'])

    def test_capture_hold_observation_never_reactivates_foreground(self):
        self.session.ui_state = 'capture_hold'
        self.session.cfg['ocr_executable'] = 'ocr.exe'
        image = mock.MagicMock()
        image.__enter__.return_value = image
        image.width, image.height = 1920, 1080
        image.resize.return_value = image
        image.crop.return_value = image
        result = mock.Mock(returncode=0, stdout=b'{"text":"","lines":[]}')
        with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(self.session, 'activate') as activate, \
                mock.patch.object(runner.desktop, 'capture', return_value={}) as capture, \
                mock.patch.object(runner.Image, 'open', return_value=image), \
                mock.patch.object(runner.subprocess, 'run', return_value=result):
            self.session.observe('capture-hold-scene', region_state='scene')
        activate.assert_not_called()
        capture.assert_called_once_with(self.session.window, self.out / 'latest.png', activate=False)

    def test_worker_diagnostic_failure_still_writes_result(self):
        runner.dump(self.out / 'target.json', self.session.cfg | dict(scenario='menu'))
        with mock.patch.object(runner.Session, 'launch', side_effect=RuntimeError('launch failure')), \
                mock.patch.object(runner, 'freeze_logs', side_effect=OSError('log inaccessible')):
            self.assertEqual(runner.worker(self.out), 1)
        result = json.loads((self.out / 'result.json').read_text(encoding='utf-8'))
        self.assertEqual(result['result'], 'failed')
        self.assertIn('log inaccessible', result['diagnostic_error'])

    def test_frozen_worker_runs_context_probe_in_repository_scratch(self):
        (self.out / 'saves').mkdir()
        cfg = self.session.cfg | dict(profile=str(self.out), save_dir='saves', scenario='menu')
        with (mock.patch('guard.ProtectedFiles', side_effect=RuntimeError('synthetic stop before launch')),
              mock.patch.object(runner, 'crash_reports', return_value={}),
              mock.patch.object(runner.crash_evidence, 'collect', return_value={})):
            runner.run_attempt(cfg, self.out / 'attempt')
        source = self.out / 'attempt/source'
        manifest = json.loads((self.out / 'attempt/source-manifest.json').read_text(encoding='utf-8'))
        self.assertIn('normal_process.py', [item['name'] for item in manifest['files']])
        code = '''
import json
import sys
from unittest.mock import patch
import runner

require_context = runner.normal_process.require_normal_context

def report_context():
    context = require_context()
    print(json.dumps(context))
    return context

with (patch.object(runner.normal_process, 'require_normal_context', report_context),
      patch.object(runner.Session, 'launch', side_effect=RuntimeError('synthetic worker stop')),
      patch.object(runner.Session, 'shutdown'), patch.object(runner.Session, 'finish_script_log_capture')):
    sys.exit(runner.main())
'''
        local_appdata = self.out / 'synthetic-local-appdata'
        local_appdata.mkdir()
        result = runner.subprocess.run([sys.executable, '-B', '-c', code, '--worker', str(source.parent)],
                                       cwd=source, env=dict(os.environ, LOCALAPPDATA=str(local_appdata)),
                                       capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 1, result.stderr)
        receipt = json.loads(result.stdout)
        self.assertEqual(Path(receipt['expected']).parent, runner.ROOT / 'tmp/normal-process')
        self.assertEqual(Path(receipt['actual']), Path(receipt['expected']))
        self.assertFalse(Path(receipt['actual']).exists())
        self.assertFalse((local_appdata / 'NR Nexus').exists())
        worker_result = json.loads((source.parent / 'result.json').read_text(encoding='utf-8'))
        self.assertEqual(worker_result['error'], 'synthetic worker stop')

    def test_transient_failure_retries_at_most_twice_and_keeps_attempt_records(self):
        cfg = dict(executable='game.exe', scenario='smoke')
        failure = dict(result='failed', guard='verified_original_hashes_and_released', error='scene_load_timeout')
        with mock.patch.object(runner, 'process_inventory', return_value=[]), \
                mock.patch.object(runner, 'run_attempt', return_value=failure) as attempt, \
                mock.patch('builtins.print'):
            self.assertEqual(runner.run_trials(cfg, self.out, 2), 1)
        self.assertEqual(attempt.call_count, 3)
        summary = json.loads((self.out/'suite-summary.json').read_text(encoding='utf-8'))
        self.assertEqual(len(summary['attempts']), 3)

    def test_crash_or_guard_failure_prevents_retry(self):
        cfg = dict(executable='game.exe', scenario='smoke')
        for extra in [dict(crashes=['crash']), dict(owned_process_dumps=[dict(source='game.exe.123.dmp')]),
                      dict(guard='failed'), dict(error='menu_focus_unknown')]:
            failure = dict(result='failed', guard='verified_original_hashes_and_released', error='scene_load_timeout') | extra
            with self.subTest(extra=extra), mock.patch.object(runner, 'process_inventory', return_value=[]), \
                    mock.patch.object(runner, 'run_attempt', return_value=failure) as attempt, mock.patch('builtins.print'):
                self.assertEqual(runner.run_trials(cfg, self.out, 2), 1)
                attempt.assert_called_once()

    def test_foreground_denial_is_not_retried(self):
        cfg = dict(executable='game.exe', scenario='smoke')
        for error in ('Target cannot acquire foreground; no input sent',
                      'automatic_foreground_activation_failed', 'capture_automatic_failed', 'capture_hold_timeout'):
            failure = dict(result='failed', guard='verified_original_hashes_and_released', error=error)
            with self.subTest(error=error), \
                    mock.patch.object(runner, 'process_inventory', return_value=[]), \
                    mock.patch.object(runner, 'run_attempt', return_value=failure) as attempt, \
                    mock.patch('builtins.print'):
                self.assertEqual(runner.run_trials(cfg, self.out, 2), 1)
            attempt.assert_called_once()

    def test_automatic_activation_records_verified_target_identity(self):
        receipt = dict(hwnd=456, pid=123, created=1, elapsed_ms=12)
        with mock.patch.object(runner.desktop, 'ensure_foreground', return_value=receipt) as activate:
            self.session.activate()
        activate.assert_called_once_with(self.session.window)
        events = [json.loads(line) for line in (self.out / 'events.jsonl').read_text(encoding='utf-8').splitlines()]
        self.assertEqual(len(events), 1)
        self.assertEqual(events[0]['kind'], 'automatic_foreground_confirmed')
        self.assertEqual(events[0]['phase'], 'runner_input')
        for field, value in receipt.items():
            self.assertEqual(events[0][field], value)
        self.assertIn('time', events[0])
        self.assertFalse(list(self.out.glob('computer-use-*.json')))

    def test_background_launch_automatically_activates_before_observation(self):
        self.session.cfg.update(steam='steam.exe', launch_args=['-applaunch', 'fixture'],
                                startup_timeout=10, ocr_executable='fixture-ocr.exe')
        self.session.window = None
        window = dict(hwnd=456, pid=123, created=116444736000000003, path=self.session.cfg['executable'])
        expected = window | dict(command_line=None, launch_identity=dict(pid=99, created=1), termination_authorized=True)
        order = []

        def capture_fixture(target, path, *, activate=True):
            order.append(('capture', target))
            Image.new('RGB', (1920, 1080)).save(path)
            return dict(width=1920, height=1080)

        with mock.patch.object(runner.subprocess, 'Popen', return_value=mock.Mock(pid=99)) as launch, \
                mock.patch.object(runner, 'process_inventory', side_effect=[[], [
                    dict(ProcessId=123, ParentProcessId=99, ExecutablePath=window['path'])]]), \
                mock.patch.object(runner.time, 'time_ns', return_value=100), \
                mock.patch.object(runner, 'steam_launch_parent', return_value=(
                    dict(ProcessId=123, ParentProcessId=99, ExecutablePath=window['path']),
                    dict(created=window['created']))), \
                mock.patch.object(runner.desktop, 'process_metrics',
                                  side_effect=lambda pid: dict(created=1 if pid == 99 else window['created'])), \
                mock.patch.object(runner.desktop, 'windows', return_value=[window]), \
                mock.patch.object(runner.desktop, 'modules', return_value=[]), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.desktop, 'ensure_foreground',
                    side_effect=lambda target: order.append(('activate', target)) or
                        dict(hwnd=456, pid=123, created=1, elapsed_ms=12)), \
                mock.patch.object(runner.desktop, 'capture', side_effect=capture_fixture), \
                mock.patch.object(runner.subprocess, 'run', return_value=mock.Mock(
                    returncode=0, stdout=b'{"text":"fixture","lines":[]}')):
            self.session.launch()
            self.session.observe('startup')
        launch.assert_called_once()
        self.assertEqual(order, [('activate', expected), ('capture', expected)])
        self.assertEqual(json.loads((self.out / 'owned-process.json').read_text()), expected)

    def test_resident_steam_window_attaches_without_force_authority(self):
        self.session.cfg.update(steam='steam.exe', launch_args=[], startup_timeout=10)
        path = self.session.cfg['executable']
        created = 116444736000000003
        window = dict(hwnd=456, pid=123, created=created, path=path)
        inventory = [dict(ProcessId=123, ParentProcessId=98, ExecutablePath=path)]
        with mock.patch.object(runner.subprocess, 'Popen', return_value=mock.Mock(pid=99)), \
                mock.patch.object(runner.time, 'time_ns', return_value=100), \
                mock.patch.object(runner, 'process_inventory', side_effect=[[], [], inventory]), \
                mock.patch.object(runner.desktop, 'process_metrics',
                                  side_effect=lambda pid: None if pid == 99 else dict(created=created)), \
                mock.patch.object(runner.desktop, 'windows', side_effect=[[], [window]]), \
                mock.patch.object(runner.desktop, 'modules', return_value=[]), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.time, 'sleep'):
            self.session.launch()
        self.assertEqual(self.session.window['pid'], 123)
        self.assertFalse(self.session.window['termination_authorized'])

    def test_automatic_activation_failure_blocks_observation_without_input(self):
        with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.desktop, 'ensure_foreground',
                    side_effect=RuntimeError('automatic activation failed')) as activate, \
                mock.patch.object(runner.desktop, 'capture') as capture, \
                mock.patch.object(runner.desktop, 'key') as key:
            with self.assertRaisesRegex(RuntimeError, 'automatic activation failed'):
                self.session.observe('startup')
            self.session.shutdown()
        activate.assert_called_once_with(self.session.window)
        capture.assert_not_called()
        key.assert_not_called()
        self.assertTrue(self.session.automation_input_blocked)
        self.assertEqual(self.session.status['safe_exit'], 'protected_recovery_required_no_game_input')

    def test_automatic_capture_failure_blocks_game_input_and_requests_protected_recovery(self):
        self.session.cfg.update(capture_hold_seconds=60, scenario='menu')
        (self.out / 'capture-failed.json').write_text(json.dumps(dict(
            error='automatic capture failed')))
        with mock.patch.object(runner.desktop, 'ensure_foreground', return_value={}), \
                mock.patch.object(runner.desktop, 'same_process', return_value=True):
            with self.assertRaisesRegex(RuntimeError, 'capture_automatic_failed'):
                self.session.capture_hold()
        self.assertTrue(self.session.automation_input_blocked)
        with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                mock.patch.object(runner.desktop, 'key') as key:
            self.session.shutdown()
        key.assert_not_called()
        self.assertEqual(self.session.status['safe_exit'], 'protected_recovery_required_no_game_input')

    def test_workspace_lock_rejects_second_runner_and_releases_on_error(self):
        with mock.patch.object(runner, 'ROOT', self.out):
            with self.assertRaisesRegex(ValueError, 'body'):
                with runner.runner_lock():
                    with self.assertRaisesRegex(RuntimeError, 'Another'):
                        with runner.runner_lock():
                            self.fail('Concurrent runner accepted')
                    raise ValueError('body')
            with runner.runner_lock():
                pass


class SteamLaunchTests(unittest.TestCase):
    def test_process_inventory_preserves_non_ascii_paths_without_reader_thread_decoding(self):
        process = dict(ProcessId=42, ParentProcessId=41, ExecutablePath=r'D:\游戏\仙剑七\Game.exe',
                       CommandLine='"D:\\游戏\\仙剑七\\Game.exe" -nonce')
        raw = json.dumps([process], ensure_ascii=False).encode('utf-8')
        with mock.patch.object(runner.subprocess, 'run', return_value=mock.Mock(stdout=raw)) as query:
            self.assertEqual(runner.process_inventory(process['ExecutablePath']), [process])
        command = query.call_args.args[0][-1]
        self.assertIn('[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)', command)
        self.assertIn("$ErrorActionPreference = 'Stop'", command)
        self.assertIn('ConvertTo-Json -InputObject $rows', command)
        self.assertNotIn('encoding', query.call_args.kwargs)
        self.assertNotIn('text', query.call_args.kwargs)
        self.assertTrue(query.call_args.kwargs['check'])

    def test_process_inventory_accepts_only_an_explicit_empty_list_as_no_process(self):
        for raw in (None, b'', b'  ', b'null', b'{}', b'[{}]', '仙剑'.encode('gbk')):
            with self.subTest(raw=raw), mock.patch.object(runner.subprocess, 'run',
                    return_value=mock.Mock(stdout=raw)), self.assertRaises(ValueError):
                runner.query_processes('ProcessId=42')
        with mock.patch.object(runner.subprocess, 'run', return_value=mock.Mock(stdout=b'[]\r\n')):
            self.assertEqual(runner.query_processes('ProcessId=42'), [])

    def test_broken_steam_recovery_retains_original_error_and_waits_for_verified_absence(self):
        import steam_game

        with project_temporary_directory() as temp:
            out = Path(temp)
            cfg, final = dict(executable='Game.exe', steam_scene='continue-103'), {}
            runner.dump(out / 'startup-pending.json', dict(deadline=20))
            with mock.patch.object(steam_game, 'recover_launch', side_effect=AttributeError('reader failure')):
                owned = runner.recovery_owner(cfg, out, None, final)
            self.assertIsNone(owned)
            self.assertIn('AttributeError', final['startup_attribution_error'])
            self.assertIn('reader failure', final['startup_attribution_traceback'])
            deadline = runner.pending_startup_deadline(out, owned)
            with (mock.patch.object(runner.time, 'monotonic', side_effect=[19, 20, 22, 24]),
                  mock.patch.object(runner.time, 'sleep') as delay,
                  mock.patch.object(runner, 'process_inventory',
                      side_effect=[ValueError('invalid process bytes'), [dict(ProcessId=42)], [], []]) as inventory,
                  mock.patch.object(runner.desktop, 'same_process') as same,
                  mock.patch('builtins.print') as report):
                self.assertTrue(runner.confirm_game_exit(cfg, out, owned, deadline))
            self.assertEqual(inventory.call_count, 4)
            self.assertEqual(delay.call_count, 3)
            same.assert_not_called()
            report.assert_called_once_with('HUMAN_INTERVENTION_REQUIRED=' + str(out), flush=True)
            error = json.loads((out / 'exit-inventory-error.json').read_text(encoding='utf-8'))
            self.assertIn('invalid process bytes', error['traceback'])
            self.assertIn('ValueError', error['error'])

    def test_attached_process_exit_does_not_delay_for_another_inventory(self):
        with (mock.patch.object(runner.desktop, 'same_process', return_value=False),
              mock.patch.object(runner, 'wait_for_fixture_exit') as wait):
            self.assertTrue(runner.confirm_game_exit({}, Path('.'), dict(pid=42), None))
            wait.assert_not_called()

    def test_only_verified_ancestry_can_be_claimed(self):
        root = dict(pid=10, created=100)
        game = dict(ProcessId=12, ParentProcessId=11)
        helper = dict(ProcessId=11, ParentProcessId=10)
        for timestamp, row, expected in [(110, helper, True), (99, helper, False),
                                        (120, helper, False), (110, None, False)]:
            with self.subTest(timestamp=timestamp, row=row):
                self.assertEqual(runner.steam_launch_proven(
                    game, dict(created=120), root,
                    lambda _: (row, dict(created=timestamp))), expected)
        self.assertFalse(runner.steam_launch_proven(
            dict(ProcessId=12), dict(created=120), root, mock.Mock()))


    def test_stale_enumeration_cannot_authorize_reused_pid(self):
        original = dict(ProcessId=12, ParentProcessId=10, ExecutablePath='game.exe')
        live = original | dict(ParentProcessId=11)
        launcher = dict(pid=10, created=100)
        with self.subTest('new generation between Win32 and CIM'):
            self.assertFalse(runner.steam_candidate_proven(original, dict(created=120), launcher,
                lambda _: (original, dict(created=119))))
        with self.subTest('new actual parent is not the original launch'):
            lookup = lambda pid: ((live, dict(created=120)) if pid == 12 else (None, None))
            self.assertFalse(runner.steam_candidate_proven(original, dict(created=120), launcher, lookup))


    def test_guard_does_not_consult_empty_inventory_until_startup_deadline(self):
        with mock.patch.object(runner.time, 'monotonic', side_effect=[10, 11, 20]), \
                mock.patch.object(runner.time, 'sleep') as sleep, \
                mock.patch('builtins.print') as report, \
                mock.patch.object(runner, 'process_inventory', return_value=[]) as inventory:
            runner.wait_for_fixture_exit(dict(executable='fixture.exe'), Path('.'), not_before=20)
        self.assertEqual(sleep.call_count, 2)
        self.assertEqual(inventory.call_count, 2)
        report.assert_not_called()

    def test_guard_reports_a_process_still_present_after_the_deadline(self):
        with mock.patch.object(runner.time, 'monotonic', side_effect=[19, 20, 22]), \
                mock.patch.object(runner.time, 'sleep') as sleep, \
                mock.patch('builtins.print') as report, \
                mock.patch.object(runner, 'process_inventory', side_effect=[[12], [], []]):
            runner.wait_for_fixture_exit(dict(executable='fixture.exe'), Path('.'), not_before=20)
        self.assertEqual(sleep.call_count, 2)
        report.assert_called_once_with('HUMAN_INTERVENTION_REQUIRED=.', flush=True)


    def test_only_live_attached_startup_receipt_skips_wait(self):
        with project_temporary_directory() as temp:
            out = Path(temp)
            cfg = dict(executable='fixture.exe')
            runner.dump(out / 'startup-pending.json', dict(deadline=20))
            attached = dict(hwnd=44, pid=10, created=100, path='fixture.exe')
            for ticket, alive in ((None, False), (attached | dict(hwnd=0), False),
                                  (attached, False), (attached, True)):
                with self.subTest(ticket=ticket, alive=alive), \
                        mock.patch.object(runner.desktop, 'window_alive', return_value=alive) as check:
                    self.assertEqual(runner.pending_startup_deadline(out, ticket), None if alive else 20)
                    self.assertEqual(check.called, bool(ticket and ticket['hwnd']))


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        (runner.ROOT / 'tmp').mkdir(exist_ok=True)
        self.temp = project_temporary_directory()
        self.addCleanup(self.temp.cleanup)
        self.out = Path(self.temp.name)
        self.cfg = dict(executable=str(self.out / 'game.exe'), profile=str(self.out), logs=[],
                        control_backend='script', capture_script='fixture-capture.py')
        self.owned = dict(pid=123, created=1, hwnd=456, path=self.cfg['executable'], termination_authorized=True)
        self.alive = True
        patch = mock.patch.multiple(runner.desktop, same_process=mock.DEFAULT, terminate=mock.DEFAULT,
                                    close=mock.DEFAULT, wait_exit=mock.DEFAULT,
                                    capture=mock.DEFAULT, key=mock.DEFAULT, ensure_foreground=mock.DEFAULT)
        self.desktop = patch.start()
        self.addCleanup(patch.stop)
        self.desktop['same_process'].side_effect = lambda _owned: self.alive

        def terminate(owned):
            self.assertEqual(owned, self.owned)
            self.alive = False

        self.desktop['terminate'].side_effect = terminate
        self.desktop['wait_exit'].return_value = False
        self.debugger = mock.Mock(port=37001, last_invocation=None)

        def exit_script(function, request_id):
            self.assertEqual(function, 'NRNX_TestBridgeExit')
            self.alive = False
            return 'NRNX|' + request_id + '|exit|requested'

        self.debugger.exec_bridge.side_effect = exit_script
        patch = mock.patch.object(runner.witcher_debug, 'WitcherDebugger', return_value=self.debugger)
        self.debugger_factory = patch.start()
        self.addCleanup(patch.stop)
        patch = mock.patch.object(runner.witcher_debug, 'listener_snapshot', return_value=dict(
            port=37001, listeners=[dict(local_address='127.0.0.1:37001', pid=123)]))
        self.listener = patch.start()
        self.addCleanup(patch.stop)
        for name, value in (('freeze_logs', None), ('crash_reports', [])):
            patch = mock.patch.object(runner, name, return_value=value)
            patch.start()
            self.addCleanup(patch.stop)

    def tearDown(self):
        for name in ('capture', 'key', 'ensure_foreground'):
            self.desktop[name].assert_not_called()

    def test_stopped_collector_uses_script_exit_without_releasing_capture_gate(self):
        runner.dump(self.out / 'capture-failed.json', dict(error='collector failed'))
        method = runner.recover_owned(self.cfg, self.out, self.owned, capture_stopped=True)
        self.assertEqual(method, 'game_script_api_process_exit_confirmed')
        self.debugger.exec_bridge.assert_called_once()
        self.debugger.close.assert_called_once_with()
        self.desktop['terminate'].assert_not_called()
        receipt = json.loads((self.out / 'protected-script-exit.json').read_text())
        self.assertEqual(receipt['process'], self.owned)
        self.assertTrue(receipt['capture_process_exited'])
        self.assertEqual(receipt['status'], 'script_exit_requested_process_exit_confirmed')
        self.assertTrue((self.out / 'capture-failed.json').exists())
        self.assertFalse((self.out / 'capture-complete.json').exists())

    def test_bridge_failure_or_exit_timeout_only_terminates_owned_process(self):
        for fault in ('transport', 'foreign_listener', 'exit_timeout'):
            with self.subTest(fault=fault):
                out = self.out / fault
                out.mkdir()
                self.alive = True
                self.debugger.reset_mock()
                self.desktop['terminate'].reset_mock()
                self.listener.return_value = dict(port=37001, listeners=[dict(
                    local_address='127.0.0.1:37001', pid=999 if fault == 'foreign_listener' else 123)])
                if fault == 'transport':
                    self.debugger.exec_bridge.side_effect = TimeoutError('bridge transport failed')
                else:
                    self.debugger.exec_bridge.side_effect = lambda _fn, request_id: 'NRNX|' + request_id + '|exit|requested'
                with mock.patch.object(runner.time, 'monotonic', side_effect=[0, 46]):
                    method = runner.recover_owned(self.cfg, out, self.owned, capture_stopped=True)
                self.assertEqual(method, 'owned_process_termination_or_manual_recovery')
                self.desktop['terminate'].assert_called_once_with(self.owned)
                self.debugger.close.assert_called_once_with()
                if fault == 'foreign_listener':
                    self.debugger.exec_bridge.assert_not_called()
                receipt = json.loads((out / 'protected-script-exit.json').read_text())
                self.assertEqual(receipt['status'], 'failed')

    def test_changed_owned_identity_never_contacts_or_terminates_external_process(self):
        for field, changed in (('pid', 999), ('created', 2), ('path', 'external.exe')):
            with self.subTest(field=field):
                actual = self.owned | {field: changed}
                self.desktop['same_process'].side_effect = lambda owned: all(
                    owned[key] == actual[key] for key in ('pid', 'created', 'path'))
                self.assertFalse(runner.recover_owned(self.cfg, self.out, self.owned, capture_stopped=True))
                self.debugger_factory.assert_not_called()
                self.listener.assert_not_called()
                self.desktop['terminate'].assert_not_called()

    def test_proven_startup_process_without_hwnd_can_be_recovered(self):
        self.owned.update(hwnd=0)
        runner.dump(self.out / 'startup-pending.json', dict(deadline=20))
        self.assertEqual(runner.pending_startup_deadline(self.out, self.owned), 20)
        with mock.patch.object(runner.desktop, 'window_alive', return_value=False):
            runner.recover_owned(self.cfg | dict(capture_script=None), self.out, self.owned)
        self.desktop['terminate'].assert_called_once_with(self.owned)


    def test_resident_broker_without_proof_never_force_exits(self):
        owned = self.owned | dict(termination_authorized=False)
        self.desktop['same_process'].side_effect = [True, True, True, False]
        with mock.patch.object(runner.time, 'sleep'):
            runner.recover_owned(self.cfg | dict(capture_script=None), self.out, owned, capture_stopped=False)
        self.desktop['terminate'].assert_not_called()
        self.assertIn('refusing forced exit', (self.out / 'intervention-required.json').read_text())

    def test_unconfirmed_collector_exit_holds_protection_without_game_operations(self):
        self.desktop['same_process'].side_effect = [True, True, False]
        with mock.patch.object(runner.time, 'sleep'), mock.patch('builtins.print'):
            self.assertTrue(runner.recover_owned(self.cfg, self.out, self.owned))
        self.debugger_factory.assert_not_called()
        self.desktop['terminate'].assert_not_called()
        receipt = json.loads((self.out / 'intervention-required.json').read_text())
        self.assertIn('Capture process exit is unconfirmed', receipt['error'])

    def test_manual_session_still_waits_without_script_or_termination(self):
        self.cfg['manual_ime_session'] = True
        self.desktop['same_process'].side_effect = [True, True, False]
        with mock.patch.object(runner.time, 'sleep'), mock.patch('builtins.print'):
            self.assertTrue(runner.recover_owned(self.cfg, self.out, self.owned, capture_stopped=True))
        self.debugger_factory.assert_not_called()
        self.desktop['terminate'].assert_not_called()
        self.assertTrue((self.out / 'intervention-required.json').exists())

    def test_worker_blocked_input_still_defers_script_exit_to_parent(self):
        session = runner.Session(self.cfg, self.out)
        session.window = self.owned
        session.automation_input_blocked = True
        with mock.patch.object(session, 'request_exit') as request_exit:
            session.shutdown()
        request_exit.assert_not_called()
        self.debugger.exec_bridge.assert_not_called()
        self.assertEqual(session.status['safe_exit'], 'protected_recovery_required_no_game_input')


class ScriptBackendTests(unittest.TestCase):
    def test_upscaler_probe_requires_smoke_and_game_getters_without_a_preinstalled_bridge(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            cfg = dict(game='witcher3', install=directory, scenario='smoke', control_backend='script')
            self.assertFalse(runner.supports_upscaler_probe(cfg))
            scripts = root / 'content/content0/scripts'
            (scripts / 'engine').mkdir(parents=True)
            (scripts / 'game').mkdir()
            (scripts / 'game/commonGame.ws').write_text('import final function GetInGameConfigWrapper();')
            (scripts / 'game/inGameConfigWrapper.ws').write_text('import final function GetVarValue();')
            engine = scripts / 'engine/game.ws'
            engine.write_text(''.join('import final function Get' + name + 'Enabled();' for name in
                                      ('DLSS', 'FSR', 'XESS', 'TAA', 'DLSSRR', 'DLSSG', 'FSRFramegen', 'XESSFG', 'PT', 'RT')))
            self.assertFalse(runner.supports_upscaler_probe(cfg))
            engine.write_text(engine.read_text() + 'import final function GetFSRVersion();')
            self.assertTrue(runner.supports_upscaler_probe(cfg))
            for change in (dict(scenario='menu'), dict(control_backend='desktop'), dict(game='stray')):
                self.assertFalse(runner.supports_upscaler_probe({**cfg, **change}))
            (root / 'Mods/modNRNexusTestBridge').mkdir(parents=True)
            self.assertFalse(runner.supports_upscaler_probe(cfg))

    def test_script_smoke_upscaler_receipt_precedes_capture_and_preserves_empty_version(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script', witcher_upscaler_probe=True), root)
            session.window = dict(pid=27)
            session.script_bridge_endpoint_recorded = True
            report = root / 'game-upscaler.json'
            session.capture_hold = mock.Mock(side_effect=lambda: self.assertTrue(report.is_file()))
            for method in ('main_menu', 'check_mod', 'load_save', 'wait_scene', 'scene_health', 'request_exit'):
                setattr(session, method, mock.Mock())
            with mock.patch.object(session.debugger, 'exec_bridge',
                    side_effect=lambda _, token: 'NRNX|' + token + '|upscaler|false|0|TRUE|0|false|0|0|0|0|1|3|') as call:
                session.smoke()
                observed = json.loads(report.read_text())
                self.assertEqual(observed['pid'], 27)
                self.assertEqual(observed['enabled'], dict(dlss=False, fsr=False, xess=True, taa=False,
                                 rr=False, dlss_fg=False, fsr_fg=False, xess_fg=False, pt=False, rt=True))
                self.assertEqual((observed['graphics_aa_mode'], observed['fsr_version']), ('3', ''))
                call.assert_called_once_with('NRNX_TestBridgeUpscaler', observed['request_id'])
                session.capture_hold.assert_called_once_with()
                session.cfg['witcher_upscaler_probe'] = False
                session.smoke()
                call.assert_called_once()

    def test_manual_ime_uses_legacy_backend_without_script_mod_staging(self):
        with mock.patch.object(runner.temporary_mod, 'TemporaryScriptMod') as mod:
            lease, files = runner.stage_script_mod(
                {'control_backend': 'desktop', 'install': 'game'}, Path('unused-source'))
        self.assertIsNone(lease)
        self.assertEqual(files, [])
        mod.assert_not_called()

    def test_manual_ime_cli_selects_backend_without_debugger_cli_preflight(self):
        with mock.patch.object(runner.sys, 'argv', [
                'runner.py', '--manual-ime-session', '--scenario', 'menu',
                '--capture-hold-seconds', '10']):
            with mock.patch.object(runner.normal_process, 'require_normal_context', return_value={}):
                with mock.patch.object(runner, 'resolve_target', return_value={
                        'executable': 'game.exe', 'control_backend': 'desktop'}) as resolve:
                    with mock.patch.object(runner, 'local_output_root', return_value=Path('tmp')):
                        with mock.patch.object(runner.output_lifecycle, 'maintain_workspace'):
                            with mock.patch.object(runner, 'process_inventory', return_value=[]):
                                with mock.patch.object(runner, 'run_trials', return_value=0) as run_trials:
                                    with mock.patch.object(runner, 'prepare_ocr',
                                                           side_effect=AssertionError('Manual session built OCR')):
                                        runner.main()
        self.assertEqual(resolve.call_args.kwargs['control_backend'], 'desktop')
        self.assertEqual(run_trials.call_args.args[0]['control_backend'], 'desktop')

    def test_smoke_requires_a_per_run_save_filename(self):
        with self.assertRaisesRegex(ValueError, '--save is required'):
            runner.validate_scenario_save('smoke', None)
        runner.validate_scenario_save('smoke', 'ManualSave_test.sav')
        runner.validate_scenario_save('menu', None)

    def test_default_smoke_cli_rejects_missing_save_before_target_resolution(self):
        with mock.patch.object(runner.sys, 'argv', ['runner.py']):
            with mock.patch.object(runner.normal_process, 'require_normal_context', return_value={}):
                with mock.patch.object(runner.argparse.ArgumentParser, 'error', side_effect=ValueError) as error:
                    with mock.patch.object(runner, 'resolve_target') as resolve:
                        with self.assertRaises(ValueError):
                            runner.main()
        error.assert_called_once_with('--save is required for every smoke run')
        resolve.assert_not_called()

    def test_script_backend_builds_ocr_for_title_and_intro_startup(self):
        with project_temporary_directory() as directory:
            # build-ocr.ps1 creates this directory; the subprocess mock must model that output.
            (Path(directory) / 'ocr-tool').mkdir()
            build = mock.Mock(stdout='fixture-ocr.exe\n')
            check = mock.Mock(stdout='{"text":"Load Game 123"}')
            with mock.patch.object(runner.subprocess, 'run', side_effect=[build, check]) as run:
                self.assertEqual(runner.prepare_ocr({'control_backend': 'script'}, Path(directory)),
                                 'fixture-ocr.exe')
            self.assertEqual(run.call_count, 2)

    def test_script_backend_ocr_is_limited_to_intro_and_title_before_bridge(self):
        for title in ('读取游戏 新游戏 退出游戏',
                      '读 取 游 戏 退 出 游 戏 游 戏 模 组 更 新 亮 点',
                      '读取游戏 设置 游戏模组 制作人员 退出游戏',
                      '重制版v5，01C NR GPU不可用 设置 游戏模组 更新亮点 制作人员 退 出 游 戏 CD PROJEKT RED'):
            with self.subTest(title=title), project_temporary_directory() as directory:
                root = Path(directory)
                session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                              control_backend='script', startup_timeout=10), root)
                session.window = dict(pid=123, created=1, hwnd=456, path='game.exe', title='Game')
                observations = iter((dict(text='跳过'), dict(text=title)))
                with mock.patch.object(runner.desktop, 'same_process', return_value=True):
                    with mock.patch.object(runner.desktop, 'window_alive', return_value=True):
                        with mock.patch.object(session, 'observe', side_effect=lambda *a, **k: next(observations)) as observe:
                            with mock.patch.object(session, 'activate') as activate:
                                with mock.patch.object(session, 'bridge_call', return_value=['ready', '1']) as bridge:
                                    with mock.patch.object(session, 'evidence'), \
                                            mock.patch.object(session, 'event'), \
                                            mock.patch.object(runner.desktop, 'key') as key, \
                                            mock.patch.object(runner.time, 'sleep'):
                                        session.main_menu(timeout=10)
                self.assertEqual(observe.call_count, 2)
                self.assertTrue(all(call.kwargs['script_startup'] for call in observe.call_args_list))
                activate.assert_called_once_with()
                key.assert_called_once_with(session.window, 'SPACE', .2, activate=True)
                bridge.assert_called_once_with('NRNX_TestBridgeReady')
                self.assertEqual(session.status['startup'], 'script_start_screen_confirmed')
                self.assertEqual(session.status['script_mod_reload'], 'not_requested_predeployed_mod')

    def test_startup_title_alternatives_reject_unknown_pause_and_desktop_screens(self):
        for backend, text in (
                ('script', '读取游戏 设置 退出游戏'),
                ('script', ' '.join(runner.PAUSE_MENU)),
                ('script', '读取游戏 游戏模组 退出游戏'),
                ('script', '读取游戏 更新亮点 制作人员 退出游戏'),
                ('script', '设置 游戏模组 制作人员 退出游戏'),
                ('desktop', '设置 游戏模组 更新亮点 制作人员 退出游戏'),
                ('desktop', '读取游戏 游戏模组 更新亮点 退出游戏'),
                ('desktop', '读取游戏 游戏模组 制作人员 退出游戏')):
            with self.subTest(backend=backend, text=text), project_temporary_directory() as directory:
                root = Path(directory)
                session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                              control_backend=backend, startup_timeout=1), root)
                session.window = dict(pid=123, created=1, hwnd=456, path='game.exe', title='Game')
                with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                        mock.patch.object(runner.desktop, 'window_alive', return_value=True), \
                        mock.patch.object(session, 'observe', return_value=dict(text=text)), \
                        mock.patch.object(session, 'bridge_call') as bridge, \
                        mock.patch.object(session, 'evidence') as evidence, \
                        mock.patch.object(runner.time, 'sleep'), \
                        mock.patch.object(runner.time, 'monotonic', side_effect=[0, 0, 2]):
                    with self.assertRaisesRegex(TimeoutError, 'main_menu_timeout'):
                        session.main_menu(timeout=1)
                bridge.assert_not_called()
                evidence.assert_not_called()

    def test_startup_script_compilation_error_fails_immediately(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script', startup_timeout=120), root)
            session.window = dict(pid=123, created=1, hwnd=456, path='game.exe', title='Game')
            observation = dict(text='unexpected TOKEN_STATE expecting TOKEN_IDENT near state')
            with mock.patch.object(runner.desktop, 'same_process', return_value=True):
                with mock.patch.object(runner.desktop, 'window_alive', return_value=True):
                    with mock.patch.object(session, 'observe', return_value=observation):
                        with mock.patch.object(session, 'event') as event:
                            with mock.patch.object(runner.time, 'monotonic', side_effect=[0, 0, 1]):
                                with self.assertRaisesRegex(RuntimeError, 'script_compilation_error'):
                                    session.wait_main_menu_ocr(timeout=1, script_startup=True)
            event.assert_called_once_with('script_compilation_error', ocr_text=runner.compact(observation['text']))

    def test_script_startup_waits_for_title_before_first_observation(self):
        for hwnd in (101, 202):
            with self.subTest(hwnd=hwnd), project_temporary_directory() as directory:
                root = Path(directory)
                session = runner.Session(dict(executable='game.exe', logs=[], control_backend='script'), root)
                original = dict(hwnd=101, pid=123, created=456, path='game.exe', title='',
                                command_line='game.exe -debugscripts', termination_authorized=False)
                session.window = original
                blank = dict(hwnd=hwnd, pid=123, created=456, path='game.exe', title='  ')
                ready = blank | {'title': '任意标题'}
                with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                        mock.patch.object(runner.desktop, 'window_alive', side_effect=lambda w: w['hwnd'] == hwnd), \
                        mock.patch.object(runner.desktop, 'window_exists', return_value=False), \
                        mock.patch.object(runner.desktop, 'windows', side_effect=[[blank], [ready]]) as windows, \
                        mock.patch.object(session, 'observe', return_value=dict(text='读取游戏 新游戏 退出游戏')) as observe, \
                        mock.patch.object(session, 'evidence'), mock.patch.object(session, 'key') as key, \
                        mock.patch.object(runner.time, 'sleep') as sleep:
                    session.wait_main_menu_ocr(timeout=1, script_startup=True)
                self.assertEqual(windows.call_count, 2)
                sleep.assert_called_once_with(.25)
                observe.assert_called_once_with('startup', script_startup=True)
                key.assert_not_called()
                self.assertEqual(session.window, original | ready)
                self.assertEqual(json.loads((root / 'owned-process.json').read_bytes()), session.window)

    def test_script_startup_does_not_leave_live_untitled_hwnd_or_extend_deadline(self):
        with project_temporary_directory() as directory:
            session = runner.Session(dict(executable='game.exe', logs=[], control_backend='script'), Path(directory))
            original = dict(hwnd=101, pid=123, created=456, path='game.exe', title='')
            session.window = original
            other = original | {'hwnd': 202, 'title': 'Game'}
            with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                    mock.patch.object(runner.desktop, 'window_alive', return_value=True), \
                    mock.patch.object(runner.desktop, 'windows', side_effect=[[original, other], [other], [original]]), \
                    mock.patch.object(session, 'observe') as observe, mock.patch.object(session, 'key') as key, \
                    mock.patch.object(runner.time, 'sleep'), \
                    mock.patch.object(runner.time, 'monotonic', side_effect=[0, 0, .25, .5, 1]):
                with self.assertRaisesRegex(TimeoutError, 'main_menu_timeout'):
                    session.wait_main_menu_ocr(timeout=1, script_startup=True)
            self.assertEqual(session.window, original)
            observe.assert_not_called()
            key.assert_not_called()

    def test_startup_rebinds_recreated_window_with_same_process_identity(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script'), root)
            session.window = dict(hwnd=101, pid=123, created=456, path='game.exe',
                                  command_line='game.exe -debugscripts')
            replacement = dict(hwnd=202, pid=123, created=456, path='game.exe')
            with mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                    mock.patch.object(runner.desktop, 'window_exists', return_value=False), \
                    mock.patch.object(runner.desktop, 'window_alive', side_effect=[False, True]), \
                    mock.patch.object(runner.desktop, 'windows', return_value=[replacement]), \
                    mock.patch.object(session, 'event') as event:
                self.assertTrue(session.refresh_startup_window())
            self.assertEqual(session.window['hwnd'], 202)
            self.assertEqual(session.window['command_line'], 'game.exe -debugscripts')
            event.assert_called_once_with('startup_window_rebound', previous_hwnd=101,
                                          hwnd=202, pid=123, created=456)

    def test_script_startup_capture_distinguishes_hwnd_destruction_from_focus_loss(self):
        for failure in ('hwnd_destroyed', 'focus_lost', 'focus_lost_before_grab', 'process_changed'):
            with self.subTest(failure=failure), project_temporary_directory() as directory:
                root = Path(directory)
                session = runner.Session(dict(executable='game.exe', logs=[], control_backend='script',
                                              ocr_executable='fixture-ocr.exe', startup_timeout=10), root)
                original = dict(hwnd=101, pid=123, created=456, path='game.exe', title='Game', command_line='game.exe -debugscripts')
                replacement = dict(hwnd=202, pid=123, created=456, path='game.exe', title='Game')
                session.window = original
                alive = {101}
                foreground = 101
                grabbed = []
                same_process = True

                def client_rect(hwnd, rect):
                    rect._obj.right, rect._obj.bottom = 64, 64
                    return True

                def grab(**_):
                    nonlocal foreground, same_process
                    grabbed.append(foreground)
                    if len(grabbed) == 1:
                        if failure != 'focus_lost':
                            alive.remove(101)
                            alive.add(202)
                        foreground = 202 if failure != 'focus_lost' else 999
                        same_process = failure != 'process_changed'
                    return Image.new('RGB', (64, 64), 'red' if len(grabbed) == 1 else 'green')

                ocr = mock.Mock(returncode=0, stdout='{"text":"读取游戏 新游戏 退出游戏","lines":[]}'.encode())
                user32 = mock.Mock()
                user32.IsWindow.side_effect = lambda hwnd: hwnd in alive
                user32.GetForegroundWindow.side_effect = lambda: foreground
                if failure == 'focus_lost_before_grab':
                    user32.GetForegroundWindow.side_effect = [101, 101, 999]
                user32.GetClientRect.side_effect = client_rect
                with mock.patch.object(runner.desktop, 'u', user32), \
                        mock.patch.object(runner.desktop, 'same_process', side_effect=lambda _: same_process), \
                        mock.patch.object(runner.desktop, 'window_alive', side_effect=lambda w: w['hwnd'] in alive), \
                        mock.patch.object(runner.desktop, 'windows', side_effect=[[], [replacement]]) as windows, \
                        mock.patch.object(runner.desktop.ImageGrab, 'grab', side_effect=grab), \
                        mock.patch.object(runner.subprocess, 'run', return_value=ocr) as run_ocr, \
                        mock.patch.object(runner.desktop, 'key') as key, \
                        mock.patch.object(runner.time, 'sleep'):
                    if failure == 'hwnd_destroyed':
                        session.wait_main_menu_ocr(script_startup=True)
                        self.assertEqual(grabbed, [101, 202])
                        self.assertEqual(windows.call_count, 2)
                        run_ocr.assert_called_once()
                        self.assertFalse(session.automation_input_blocked)
                        owner = json.loads((root / 'owned-process.json').read_text(encoding='utf-8'))
                        self.assertEqual(owner, original | {'hwnd': 202})
                        with Image.open(root / 'main-menu.png') as image:
                            self.assertEqual(image.getpixel((0, 0)), (0, 128, 0))
                    else:
                        error = {'focus_lost': 'foreground changed during capture',
                                 'focus_lost_before_grab': 'not foreground',
                                 'process_changed': 'unexpected_exit'}[failure]
                        with self.assertRaisesRegex(RuntimeError, error):
                            session.wait_main_menu_ocr(script_startup=True)
                        self.assertEqual(session.window, original)
                        self.assertEqual(grabbed, [] if failure == 'focus_lost_before_grab' else [101])
                        windows.assert_not_called()
                        run_ocr.assert_not_called()
                        self.assertFalse((root / 'latest.png').exists())
                        self.assertTrue(session.automation_input_blocked)
                user32.SetForegroundWindow.assert_not_called()
                key.assert_not_called()

    def test_script_startup_refuses_other_process_windows_until_existing_deadline(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable='game.exe', logs=[], control_backend='script'), root)
            original = dict(hwnd=101, pid=123, created=456, path='game.exe')
            session.window = original
            replacement = original | {'hwnd': 202, 'title': 'Game'}
            for field, value in (('pid', 124), ('path', 'other.exe'), ('created', 457)):
                with self.subTest(field=field), \
                        mock.patch.object(runner.desktop, 'same_process', return_value=True), \
                        mock.patch.object(runner.desktop, 'window_alive', side_effect=lambda w: w['hwnd'] == 202), \
                        mock.patch.object(runner.desktop, 'window_exists', return_value=False), \
                        mock.patch.object(runner.desktop, 'windows', return_value=[replacement | {field: value}]) as windows, \
                        mock.patch.object(session, 'observe') as observe, \
                        mock.patch.object(runner.time, 'monotonic', side_effect=[0, 0, 1]), \
                        mock.patch.object(runner.time, 'sleep'):
                    with self.assertRaisesRegex(TimeoutError, 'main_menu_timeout'):
                        session.wait_main_menu_ocr(timeout=1, script_startup=True)
                    windows.assert_called_once()
                    observe.assert_not_called()
                    self.assertEqual(session.window, original)
                    self.assertFalse((root / 'owned-process.json').exists())

    def test_protected_run_defers_shared_maintenance_but_runs_the_same_attempt_path(self):
        for local_output in (False, True):
            with self.subTest(local_output=local_output), project_temporary_directory() as directory:
                root = Path(directory)
                argv = ['runner.py', '--scenario', 'menu', '--output-root', str(root)]
                if local_output:
                    argv.append('--local-output-maintenance')
                with (
                    mock.patch.object(runner.sys, 'argv', argv),
                    mock.patch.object(runner.normal_process, 'require_normal_context', return_value={}),
                    mock.patch.object(runner, 'resolve_target', return_value=dict(
                        executable=str(root / 'game.exe'), control_backend='script')),
                    mock.patch.object(runner, 'local_output_root', return_value=root),
                    mock.patch.object(runner, 'process_inventory', return_value=[]),
                    mock.patch.object(runner, 'prepare_ocr', return_value='test-ocr.exe'),
                    mock.patch.object(runner, 'run_trials', return_value=0) as trials,
                    mock.patch.object(runner.output_lifecycle, 'maintain_workspace') as maintain,
                ):
                    self.assertEqual(runner.main(), 0)
                trials.assert_called_once()
                self.assertEqual(trials.call_args.args[1].parent, root)
                self.assertEqual(maintain.call_args_list, [] if local_output else [mock.call(runner.ROOT)] * 2)

    def test_preflight_does_not_build_startup_ocr(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            target = dict(executable=str(root / 'game.exe'), control_backend='script')
            with mock.patch.object(runner.sys, 'argv', ['runner.py', '--scenario', 'menu',
                                                         '--output-root', str(root), '--preflight']), \
                    mock.patch.object(runner.normal_process, 'require_normal_context', return_value={}), \
                    mock.patch.object(runner, 'resolve_target', return_value=target), \
                    mock.patch.object(runner, 'local_output_root', return_value=root), \
                    mock.patch.object(runner, 'process_inventory', return_value=[]), \
                    mock.patch.object(runner.output_lifecycle, 'maintain_workspace'), \
                    mock.patch.object(runner, 'prepare_ocr', side_effect=AssertionError('preflight built OCR')):
                with mock.patch('builtins.print') as print_output:
                    self.assertEqual(runner.main(), 0)
            cfg = json.loads(print_output.call_args.args[0])
            self.assertIsNone(cfg['ocr_executable'])

    def test_script_backend_rejects_desktop_observation_and_input(self):
        with project_temporary_directory() as directory:
            session = runner.Session(dict(executable=str(Path(directory) / 'game.exe'), logs=[],
                                          control_backend='script'), Path(directory))
            for action in (session.observe, lambda: session.key('ESC'),
                           lambda: session.click_text({}, 'target')):
                with self.subTest(action=action):
                    with self.assertRaisesRegex(RuntimeError, 'script_backend_disallows'):
                        action()

    def test_script_load_waits_for_explicit_game_save_initialization(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            save = 'ManualSave_fixture.sav'
            save_path = root / 'profile' / 'gamesaves' / save
            save_path.parent.mkdir(parents=True)
            save_path.write_bytes(b'fixture save')
            session = runner.Session(dict(
                executable=str(root / 'game.exe'), profile=str(root / 'profile'),
                save_dir='gamesaves', save=save, save_sha256=runner.sha(save_path),
                load_timeout=5, logs=[], control_backend='script'), root)
            game_filename = 'manualsave_fixture'
            responses = iter((['load', 'pending', 'saves_not_initialized'],
                              ['load', 'requested', game_filename]))
            with mock.patch.object(session, 'bridge_call', side_effect=lambda *_args: next(responses)) as call:
                with mock.patch.object(runner.time, 'monotonic', side_effect=(0, 1)):
                    with mock.patch.object(runner.time, 'sleep') as sleep:
                        session.load_save()
            self.assertEqual(call.call_count, 2)
            sleep.assert_called_once_with(1)
            self.assertEqual(session.ui_state, 'loading')
            call.assert_called_with('NRNX_TestBridgeLoadSave', game_filename)
            selected = json.loads((root / 'save-selection.json').read_text(encoding='utf-8'))
            self.assertEqual(selected['filename'], save)
            self.assertEqual(selected['game_filename'], game_filename)

    def test_deterministic_bridge_rejection_surfaces_without_startup_timeout(self):
        with project_temporary_directory() as directory:
            session = runner.Session(dict(executable=str(Path(directory) / 'game.exe'), logs=[],
                                          control_backend='script', startup_timeout=120,
                                          load_timeout=120), Path(directory))
            rejection = runner.witcher_debug.RemoteExecutionError('bridge function rejected')
            session.ui_state = 'loading'
            with mock.patch.object(session, 'wait_main_menu_ocr'):
                with mock.patch.object(session, 'bridge_call', side_effect=rejection):
                    with mock.patch.object(runner.time, 'sleep') as sleep:
                        with self.assertRaises(runner.witcher_debug.RemoteExecutionError):
                            session.main_menu()
                        with self.assertRaises(runner.witcher_debug.RemoteExecutionError):
                            session.wait_scene()
                    sleep.assert_not_called()

    def test_script_bridge_transport_timeout_is_not_retried(self):
        with project_temporary_directory() as directory:
            session = runner.Session(dict(executable=str(Path(directory) / 'game.exe'), logs=[],
                                          control_backend='script', startup_timeout=120), Path(directory))
            with mock.patch.object(session, 'wait_main_menu_ocr'):
                with mock.patch.object(session, 'bridge_call', side_effect=TimeoutError('no reply')) as call:
                    with mock.patch.object(runner.time, 'sleep') as sleep:
                        with self.assertRaisesRegex(RuntimeError, 'script_bridge_ready_transport_failure'):
                            session.main_menu()
                call.assert_called_once_with('NRNX_TestBridgeReady')
                sleep.assert_not_called()

    def test_first_script_bridge_call_records_listener_pid_and_game_identity(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script'), root)
            session.window = dict(pid=123, created=1, hwnd=456, path='game.exe')
            with mock.patch.object(runner.witcher_debug, 'listener_snapshot', return_value=dict(
                    port=37001, listeners=[dict(local_address='127.0.0.1:37001', pid=123)])):
                with mock.patch.object(session.debugger, 'exec_bridge',
                        side_effect=lambda _function, *args: 'NRNX|' + args[-1] + '|ready|1'):
                    self.assertEqual(session.bridge_call('NRNX_TestBridgeReady'), ['ready', '1'])
            endpoint = json.loads((root / 'script-bridge-endpoint.json').read_text())
            self.assertTrue(endpoint['game_pid_matches_listener'])
            events = [json.loads(line) for line in (root / 'events.jsonl').read_text().splitlines()]
            self.assertEqual(events[0]['kind'], 'script_bridge_endpoint')
            self.assertEqual(events[1]['kind'], 'script_bridge_receipt')

    def test_script_bridge_rejects_listener_not_owned_by_game(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script'), root)
            session.window = dict(pid=123, created=1, hwnd=456, path='game.exe')
            with mock.patch.object(runner.witcher_debug, 'listener_snapshot', return_value=dict(
                    port=37001, listeners=[dict(local_address='127.0.0.1:37001', pid=999)])):
                with mock.patch.object(session.debugger, 'exec_bridge') as exec_bridge:
                    with self.assertRaisesRegex(RuntimeError, 'script_bridge_listener_not_owned_by_game'):
                        session.bridge_call('NRNX_TestBridgeReady')
            exec_bridge.assert_not_called()

    def test_script_bridge_ready_precedes_menu_use_without_full_script_reload(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script', startup_timeout=120), root)
            order = []
            with mock.patch.object(session, 'wait_main_menu_ocr',
                    side_effect=lambda *_args, **_kwargs: order.append('title')):
                with mock.patch.object(session, 'bridge_call',
                        side_effect=lambda _fn: order.append('ready') or ['ready', '1']):
                    self.assertEqual(session.main_menu(), ['ready', '1'])
            self.assertEqual(order, ['title', 'ready'])
            self.assertEqual(session.status['script_bridge'], 'ready_receipt_confirmed')
            self.assertEqual(session.status['script_mod_reload'], 'not_requested_predeployed_mod')

    def test_script_exit_accepts_lost_cli_response_only_with_matching_game_log_receipt(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script'), root)
            session.window = dict(pid=123, created=1, hwnd=456, path='game.exe')
            session.script_log_path = root / 'scriptslog.txt'
            request_id = 'exit-request-123'
            session.last_script_bridge_request = dict(function='NRNX_TestBridgeExit', request_id=request_id)
            session.script_log_path.write_text(
                '[NRNXTestBridge] NRNX|' + request_id + '|exit|requested\n', encoding='utf-8')
            with mock.patch.object(session, 'bridge_call', side_effect=RuntimeError('response lost')), \
                 mock.patch.object(runner.desktop, 'same_process', side_effect=[True, False, False, False]):
                session.request_exit()
            self.assertTrue(session.exit_requested)
            self.assertEqual(session.status['safe_exit'], 'script_exit_requested_process_exit_confirmed')

    def test_script_exit_response_loss_without_matching_game_log_receipt_fails(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script'), root)
            session.window = dict(pid=123, created=1, hwnd=456, path='game.exe')
            session.script_log_path = root / 'scriptslog.txt'
            session.last_script_bridge_request = dict(
                function='NRNX_TestBridgeExit', request_id='exit-request-123')
            session.script_log_path.write_text('unrelated script output\n', encoding='utf-8')
            with mock.patch.object(session, 'bridge_call', side_effect=RuntimeError('response lost')), \
                 mock.patch.object(runner.desktop, 'same_process', side_effect=[True, False]):
                with self.assertRaisesRegex(RuntimeError, 'game_exited_without_receipt'):
                    session.request_exit()
            self.assertFalse(session.exit_requested)
            self.assertEqual(session.status['safe_exit'],
                             'unexpected_exit_before_script_exit_confirmation')

    def test_script_log_diagnostics_capture_appended_bytes_after_start_offset(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            log = root / 'scriptslog.txt'
            log.write_bytes(b'old compiler output\n')
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script'), root)
            session.begin_script_log_capture()
            with log.open('ab') as stream:
                stream.write(b'new compile result\n')
            session.finish_script_log_capture()
            self.assertEqual((root / 'scriptslog-delta.txt').read_bytes(), b'new compile result\n')
            diagnostic = json.loads((root / 'script-log-diagnostic.json').read_text())
            self.assertEqual(diagnostic['change'], 'appended')
            self.assertEqual(diagnostic['captured_bytes'], len(b'new compile result\n'))

    def test_script_log_diagnostics_capture_rewritten_file(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            log = root / 'scriptslog.txt'
            log.write_bytes(b'old compiler output\n')
            session = runner.Session(dict(executable=str(root / 'game.exe'), logs=[],
                                          control_backend='script'), root)
            session.begin_script_log_capture()
            log.write_bytes(b'new compiler output\n')
            session.finish_script_log_capture()
            self.assertEqual((root / 'scriptslog-delta.txt').read_bytes(), b'new compiler output\n')
            diagnostic = json.loads((root / 'script-log-diagnostic.json').read_text())
            self.assertEqual(diagnostic['change'], 'rewritten')

    def test_script_log_capture_uses_the_game_documents_profile(self):
        with project_temporary_directory() as directory:
            root = Path(directory)
            install = root / 'install' / 'bin'
            profile = root / 'documents' / 'The Witcher 3'
            install.mkdir(parents=True)
            profile.mkdir(parents=True)
            (profile / 'scriptslog.txt').write_bytes(b'baseline\n')
            session = runner.Session(dict(executable=str(install / 'game.exe'), profile=str(profile),
                                          logs=[], control_backend='script'), root)
            session.begin_script_log_capture()
            self.assertEqual(session.script_log_path, profile / 'scriptslog.txt')
            with (profile / 'scriptslog.txt').open('ab') as stream:
                stream.write(b'new script compiler output\n')
            session.finish_script_log_capture()
            self.assertEqual((root / 'scriptslog-delta.txt').read_bytes(), b'new script compiler output\n')


if __name__ == '__main__':
    unittest.main()
