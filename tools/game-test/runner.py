"""Bounded real-game smoke tests. All receipts are local; no automatic upload."""
import sys

if __name__ == '__main__':
    sys.dont_write_bytecode = True

import argparse
import hashlib
import json
from itertools import islice
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import time
import traceback
import uuid
from datetime import datetime, timezone
import winreg
from contextlib import contextmanager
import msvcrt
from PIL import Image, ImageDraw, ImageFont, ImageChops, ImageStat
import desktop
from receipt_json import write_json as dump
import normal_process
import crash_evidence
import hang_evidence
import temporary_mod
import witcher_debug
try:
    import output_lifecycle
except ModuleNotFoundError:
    import importlib.util
    _spec = importlib.util.spec_from_file_location("output_lifecycle", Path(__file__).resolve().parents[1] / 'offline/output_lifecycle.py')
    output_lifecycle = importlib.util.module_from_spec(_spec)
    _spec.loader.exec_module(output_lifecycle)

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
PS = ['pwsh.exe', '-NoProfile', '-NonInteractive', '-Command']

def local_output_root(path):
    path = Path(os.path.abspath(path))
    if not any(path.is_relative_to(ROOT / name) for name in ('tmp', 'artifacts')):
        raise ValueError('Output must remain below this repository tmp/ or artifacts/')
    if any(output_lifecycle._is_link(item) for item in (path, *path.parents)):
        raise ValueError(f'Output crosses a reparse point: {path}')
    path.mkdir(parents=True, exist_ok=True)
    return path

def stamp():
    return datetime.now(timezone.utc).isoformat()

def parse_capture_hold_seconds(value):
    try:
        seconds = int(value)
    except (TypeError, ValueError) as error:
        raise argparse.ArgumentTypeError('must be 0 or an integer from 10 to 900') from error
    if seconds != 0 and not 10 <= seconds <= 900:
        raise argparse.ArgumentTypeError('must be 0 or an integer from 10 to 900')
    return seconds

def validate_capture_hold_scenario(scenario, seconds):
    if seconds and scenario not in ('smoke', 'menu'):
        raise ValueError('--capture-hold-seconds is only supported for smoke or menu scenarios')

def validate_scenario_save(scenario, save):
    if scenario == 'smoke' and not save:
        raise ValueError('--save is required for every smoke run')

def capture_script_path(path):
    path = Path(path).resolve(strict=True)
    if (not path.is_file() or path.suffix.lower() != '.py'
            or not any(path.is_relative_to((ROOT / name).resolve()) for name in ('tools', 'tmp'))):
        raise ValueError('Capture script must be a Python file below repository tools/ or tmp/')
    return path

def _unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError('Duplicate JSON object key')
        result[key] = value
    return result

def _reject_json_constant(value):
    raise ValueError('Invalid JSON constant: ' + value)

def capture_complete(out, pid):
    try:
        signal = json.loads((out / 'capture-complete.json').read_text(encoding='utf-8'),
                            object_pairs_hook=_unique_json_object, parse_constant=_reject_json_constant)
    except (OSError, UnicodeError, ValueError):
        return False
    return (isinstance(signal, dict) and type(signal.get('pid')) is int
            and signal['pid'] == pid and signal.get('completed') is True)

def capture_script_complete(out, pid):
    try:
        result = json.loads((out / 'capture-script-result.json').read_text(encoding='utf-8'),
                            object_pairs_hook=_unique_json_object, parse_constant=_reject_json_constant)
    except (OSError, UnicodeError, ValueError):
        return False
    return (isinstance(result, dict) and type(result.get('pid')) is int and result['pid'] == pid
            and type(result.get('exit_code')) is int and result['exit_code'] == 0)

def sha(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()

def acceptance_owner_is_parent(owner_pid):
    if type(owner_pid) is not int or owner_pid <= 0:
        return False
    parent = os.getppid()
    if parent == owner_pid:
        return True
    # Windows venv redirectors and the supported py.exe launcher can add one process.
    rows = query_processes(f'ProcessId={parent}')
    if len(rows) != 1 or rows[0]['ProcessId'] != parent:
        return False
    launcher = rows[0]
    executable = Path(launcher.get('ExecutablePath') or '')
    return (launcher.get('ParentProcessId') == owner_pid
            and (executable == Path(sys.executable) or executable.name.lower() == 'py.exe'))

def independent_fixture_file(path):
    from guard import _plain_path
    path = _plain_path(path, file=True)
    if path.stat().st_nlink != 1:
        raise ValueError(f'Update preferences fixture requires an independent file: {path}')
    return path

def expected_addon_path(cfg, fallback=None):
    return (Path(cfg['external_addon_path']) if cfg.get('external_addon_path')
            else Path(cfg['executable']).parent / (cfg.get('required_module') or fallback))

def addon_mapping_matches(cfg, paths, expected):
    if not cfg.get('external_addon_path'):
        return [Path(path) for path in paths if Path(path) == expected]
    same_name = [Path(path) for path in paths if Path(path).name.casefold() == expected.name.casefold()]
    if same_name and same_name != [expected]:
        raise RuntimeError('external_addon_identity_mismatch')
    return same_name

def update_preferences_fixture(cfg, receipt_path, *, preflight=False):
    receipt_path = independent_fixture_file(receipt_path)
    run = receipt_path.parent
    if (receipt_path.name != 'receipt.json' or not run.name.startswith('acceptance-')
            or not any(run.is_relative_to(ROOT / name) for name in ('tmp', 'artifacts'))):
        raise ValueError('Update preferences fixture requires a repository acceptance receipt')
    marker = independent_fixture_file(run / 'artifact-lifecycle.json')
    owner = json.loads(marker.read_text(encoding='utf-8-sig'), object_pairs_hook=_unique_json_object)
    receipt = json.loads(receipt_path.read_text(encoding='utf-8-sig'), object_pairs_hook=_unique_json_object)
    preferences = receipt.get('update_preferences') or {}
    if (owner.get('schema') != 'nr-nexus-test-output/1' or owner.get('status') != 'Running'
            or not acceptance_owner_is_parent(owner.get('ownerPid'))
            or Path(owner.get('entry') or '') != ROOT / 'tools/run-fg-acceptance.ps1'
            or not owner.get('runId') or owner['runId'] != preferences.get('run_id')
            or set(preferences.get('requested') or {}) != {'AutoCheck', 'DownloadDirectory', 'NextAutoCheckUtc'}):
        raise ValueError('Update preferences fixture does not belong to the active acceptance wrapper')
    if (receipt.get('restore_installation') is not True or receipt.get('install_only') is not False
            or receipt.get('installation_verified') is not (not preflight)
            or receipt.get('restored') is not False or receipt.get('restore_pending')):
        raise ValueError('Update preferences fixture requires an active game run with full restoration')

    config = independent_fixture_file(Path(cfg['executable']).parent / 'ReShade.ini')
    originals = [entry for entry in receipt['original_files'] if Path(entry['path']) == config]
    backup = run / 'backup/ReShade.ini'
    if len(originals) != 1 or Path(originals[0]['backup']) != backup:
        raise ValueError('Update preferences fixture requires the matching game ReShade.ini and acceptance backup')
    original_hash = originals[0]['sha256'].lower()
    if sha(independent_fixture_file(backup)) != original_hash:
        raise ValueError('Update preferences original backup hash mismatch')
    initial_hash = original_hash if preflight else receipt['test_config_sha256'].lower()
    if sha(config) != initial_hash:
        raise ValueError('Update preferences ReShade.ini hash mismatch')
    return dict(receipt=str(receipt_path), run_id=owner['runId'], path=str(config), backup=str(backup),
                original_sha256=original_hash, initial_sha256=initial_hash)

def protected_game_files(cfg):
    if cfg.get('steam_scene'):
        return [Path(path) for path in cfg['lock_files']]
    profile = Path(cfg['profile'])
    protected = [p for p in (profile / cfg['save_dir']).iterdir() if p.is_file()]
    protected += list(profile.glob('*.settings*'))
    protected += list(Path(cfg['executable']).parent.glob('*.ini'))
    return protected

def wait_for_fixture_exit(cfg, out, not_before=0):
    waiting = False
    error_recorded = False
    while True:
        if time.monotonic() < not_before:
            time.sleep(2)
            continue
        try:
            if (not process_inventory(cfg['executable']) and not process_inventory('CrashReporter.exe')
                    and (not cfg.get('luto_launcher') or not process_inventory(cfg['luto_launcher']))):
                return
        except Exception as error:
            # An unreadable inventory cannot authorize release of the locks.
            if not error_recorded:
                try:
                    dump(out / 'exit-inventory-error.json', dict(time=stamp(), error=repr(error),
                         traceback=traceback.format_exc(), state='waiting_with_original_file_locks_held'))
                    error_recorded = True
                except OSError:
                    pass
        if not waiting:
            try:
                print('HUMAN_INTERVENTION_REQUIRED=' + str(out), flush=True)
            except OSError:
                pass  # A disconnected supervisor cannot release protection.
            waiting = True
        time.sleep(2)

def pending_startup_deadline(out, owned):
    pending_path = out / 'startup-pending.json'
    if not pending_path.is_file():
        return None
    try:
        if owned and owned.get('hwnd') and desktop.window_alive(owned):
            return None
    except OSError:
        pass  # An unverifiable receipt cannot skip the startup window.
    pending = json.loads(pending_path.read_text(encoding='utf-8'))
    return pending['deadline']


def recovery_owner(cfg, out, owned, final):
    try:
        receipt = out / 'owned-process.json'
        if receipt.exists():
            owned = json.loads(receipt.read_text(encoding='utf-8'))
        if cfg.get('steam_scene') and not owned:
            from steam_game import recover_launch
            owned = recover_launch(cfg, out, owned)
    except Exception as error:
        # A broken attribution probe must not unwind the file guard. Leave
        # unowned processes untouched and retain the original failure.
        final.update(startup_attribution_error=repr(error), startup_attribution_traceback=traceback.format_exc())
    return owned


def confirm_game_exit(cfg, out, owned, startup_deadline):
    if owned and startup_deadline is None:
        try:
            if not desktop.same_process(owned):
                return True
        except OSError:
            pass
    # The worker could have issued the launch request before it failed to
    # identify the child. Only an actual empty inventory can settle that case.
    try:
        dump(out / 'ownership-unverified.json', dict(time=stamp(),
            state='no_verified_process_exit', last_receipt=owned))
    finally:
        wait_for_fixture_exit(cfg, out, not_before=startup_deadline or 0)
    return True


@contextmanager
def bg3_external_addon_config(cfg, out):
    external = cfg.get('external_addon_path')
    if external is None:
        yield
        return
    path = independent_fixture_file(Path(cfg['executable']).parent / 'ReShade.ini')
    backup = out / 'external-addon-original.ini'
    original = path.read_bytes()
    ending = b'\r\n' if b'\r\n' in original else b'\n'
    def update(data, name, settings):
        header = rb'(?m)^\[' + re.escape(name) + rb'\][ \t]*(?:\r?\n|$)'
        matches = list(re.finditer(header, data))
        if len(matches) != 1:
            raise ValueError(f'Expected one ReShade INI section: {name!r}')
        first = matches[0].end()
        following = re.search(rb'(?m)^\[', data[first:])
        end = first + following.start() if following else len(data)
        section = data[first:end]
        for key, value in settings.items():
            expression = rb'(?mi)^' + re.escape(key) + rb'=[^\r\n]*'
            line = key + b'=' + value
            section, count = re.subn(expression, lambda _: line, section)
            if count > 1:
                raise ValueError(f'Duplicate ReShade setting: {key!r}')
            if not count:
                section = line + ending + section
        return data[:first] + section + data[end:]
    staged = update(original, b'ADDON', {b'AddonPath': str(Path(external).parent).encode('utf8')})
    staged = update(staged, b'RenoDX.DLSS5', {
        b'NeuralUplift': b'1', b'NRTemporalGuideEstimation': b'1', b'NRIndependentFG': b'1',
        b'NRIndependentFGBackend': b'3', b'NRDLSSMFGModel': b'1', b'NRDLSSMFGMultiplier': b'3',
        b'NRFrameGenerationInput': b'0', b'NRIndependentFGOutputFps': b'0',
        b'NRPasses': b'2', b'NRPass2Stage': b'3', b'NRHookPoint': b'2', b'NRPresentBlockHudless': b'1',
    })
    if process_inventory(cfg['executable']) or process_inventory('bg3_dx11.exe'):
        raise RuntimeError('Existing BG3 process cannot be adopted')
    with backup.open('xb') as file:
        file.write(original)
        file.flush()
        os.fsync(file.fileno())
    if backup.read_bytes() != original or path.read_bytes() != original:
        raise RuntimeError('External add-on fixture original changed before staging')
    original_mtime = path.stat().st_mtime_ns
    try:
        path.write_bytes(staged)
        if path.read_bytes() != staged:
            raise RuntimeError('External add-on fixture was not staged exactly')
        yield
    finally:
        wait_for_fixture_exit(cfg, out)
        current = path.read_bytes()
        if current != staged and current != original:
            raise RuntimeError(f'Unexpected ReShade.ini bytes; original retained at {backup}')
        path.write_bytes(backup.read_bytes())
        if path.read_bytes() != original:
            raise RuntimeError('External add-on fixture restoration hash mismatch')
        os.utime(path, ns=(path.stat().st_atime_ns, original_mtime))
        dump(out / 'external-addon-restored.json', dict(path=str(path), sha256=sha(path), restored=True))

@contextmanager
def protected_game_run(cfg, out, protected):
    from guard import ProtectedFiles

    fixture = cfg.get('update_preferences_fixture')
    if fixture:
        config, backup = Path(fixture['path']), Path(fixture['backup'])
        protected.remove(config)
        protected.append(backup)
    with bg3_external_addon_config(cfg, out), ProtectedFiles(protected, out / 'protected') as guard:
        if fixture:
            backup_entry = next(entry for entry in guard.manifest if Path(entry['path']) == backup)
            if (backup_entry['sha256'] != fixture['original_sha256']
                    or sha(independent_fixture_file(config)) != fixture['initial_sha256']):
                raise ValueError('Update preferences fixture hash changed before launch')
        try:
            yield guard
        finally:
            if fixture or (cfg.get('luto_launcher') and (out / 'startup-pending.json').exists()):
                wait_for_fixture_exit(cfg, out)

def resolve_target(game, platform, save, addon_absent_control=False, target_path=None, control_backend='script'):
    if not re.fullmatch(r'[a-z0-9-]+', game) or not re.fullmatch(r'[a-z0-9-]+', platform):
        raise ValueError('Invalid target name')
    target_path = target_path or ROOT / '.local/game-test' / f'{game}-{platform}.json'
    cfg = json.loads(Path(target_path).read_text(encoding='utf-8'))
    if cfg['game'] != game or cfg['platform'] != platform:
        raise ValueError('Target identity does not match the selected adapter')
    if game != 'witcher3':
        raise ValueError('Only the existing Witcher adapter is supported')
    if platform != 'steam':
        raise ValueError('Platform adapter has not been implemented or validated')
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r'Software\Valve\Steam') as key:
        steam = Path(winreg.QueryValueEx(key, 'SteamPath')[0])
    libraries = re.findall(r'"path"\s+"([^"]+)"', (steam / 'steamapps/libraryfolders.vdf').read_text(encoding='utf-8'))
    matches = []
    for library in libraries:
        lib = Path(library.replace('\\\\', '\\'))
        manifest = lib / f'steamapps/appmanifest_{cfg["app_id"]}.acf'
        if manifest.exists():
            text = manifest.read_text(encoding='utf-8')
            install = re.search(r'"installdir"\s+"([^"]+)"', text).group(1)
            if install != cfg['install_dir']:
                raise RuntimeError('Unexpected Steam install directory')
            matches.append((lib / 'steamapps/common' / install, manifest))
    if len(matches) != 1:
        raise RuntimeError(f'Expected one installed target; found {len(matches)}')
    install, manifest = matches[0]
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r'Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders') as key:
        documents = Path(os.path.expandvars(winreg.QueryValueEx(key, 'Personal')[0]))
    profile = documents / cfg['documents_dir']
    save = save or cfg['default_save']
    if (Path(save).name != save or not re.fullmatch(r'[A-Za-z0-9_.-]+\.sav', save, re.IGNORECASE)):
        raise ValueError('Save must be a plain ASCII .sav filename within the target save directory')
    cfg.update(steam=str(steam / 'steam.exe'), install=str(install), executable=str(install / cfg['exe']),
               profile=str(profile), save=save, manifest_sha256=sha(manifest))
    if control_backend == 'script':
        debugger_cli = Path(cfg.get('debugger_cli') or ROOT / '.local/game-test/rw3d_cli.exe')
        if not debugger_cli.is_absolute():
            debugger_cli = ROOT / debugger_cli
        if not debugger_cli.is_file():
            raise FileNotFoundError('Place the verified Witcher debugger CLI at ' + str(debugger_cli))
        debugger_cli_sha256 = sha(debugger_cli)
        if debugger_cli_sha256 != witcher_debug.CLI_SHA256:
            raise RuntimeError('Unexpected Witcher debugger CLI SHA-256: ' + debugger_cli_sha256)
        cfg.update(debugger_cli=str(debugger_cli.resolve()), debugger_cli_sha256=debugger_cli_sha256)
    for path in (cfg['steam'], cfg['executable'], profile / cfg['save_dir'] / save):
        if not Path(path).is_file():
            raise FileNotFoundError(path)
    cfg['save_sha256'] = sha(profile / cfg['save_dir'] / save)
    cfg['save_modified'] = datetime.fromtimestamp((profile / cfg['save_dir'] / save).stat().st_mtime).isoformat()
    if control_backend == 'desktop':
        selected_time = datetime.fromisoformat(cfg['save_modified']).replace(microsecond=0)
        collisions = [p.name for p in (profile / cfg['save_dir']).glob('*.sav')
                      if datetime.fromtimestamp(p.stat().st_mtime).replace(microsecond=0) == selected_time]
        if collisions != [save]:
            raise RuntimeError('Save timestamp is not unique; legacy desktop selection cannot safely identify this file')
    elif control_backend != 'script':
        raise ValueError('Unknown Witcher game control backend')
    cfg['addon_absent_control'] = addon_absent_control
    cfg['control_backend'] = control_backend
    if addon_absent_control:
        if (Path(cfg['executable']).parent / cfg['required_module']).exists():
            raise RuntimeError('Baseline control requires the add-on file to be absent')
        cfg['addon_sha256'] = None
    else:
        cfg['addon_sha256'] = sha(Path(cfg['executable']).parent / cfg['required_module'])
    return cfg

def prepare_ocr(cfg, output_root):
    if cfg['control_backend'] not in ('desktop', 'script'):
        raise ValueError('Unknown Witcher game control backend')
    ocr_output = output_root / 'ocr-tool'
    build = subprocess.run(['pwsh.exe', '-NoProfile', '-File', str(HERE / 'build-ocr.ps1'),
                            '-OutputDirectory', str(ocr_output)], capture_output=True, text=True, timeout=60, check=True)
    executable = build.stdout.strip()
    fixture = ocr_output / 'selftest.png'
    img = Image.new('RGB', (600, 100), 'white')
    ImageDraw.Draw(img).text((15, 15), 'Load Game 123', fill='black',
        font=ImageFont.truetype(str(Path(os.environ['WINDIR']) / 'Fonts/arial.ttf'), 40))
    img.save(fixture)
    check = subprocess.run([executable, str(fixture)], capture_output=True, encoding='utf-8', timeout=25, check=True)
    if '123' not in json.loads(check.stdout)['text']:
        raise RuntimeError('OCR self-test did not recognize the fixture')
    return executable

def steam_launch_proven(process, metrics, launcher, parent_lookup):
    # A pre-existing Steam broker, a fresh timestamp or a matching name
    # alone is not evidence that our request created the game process.
    child_created = metrics['created']
    while True:
        pid = process.get('ParentProcessId')
        if not pid or pid == process['ProcessId']:
            return False
        if pid == launcher['pid']:
            return child_created > launcher['created']
        parent, identity = parent_lookup(pid)
        if parent is None or identity is None:
            return False
        created = identity['created']
        if not launcher['created'] < created < child_created:
            return False
        process, child_created = parent, created


def steam_candidate_proven(process, metrics, launcher, lookup):
    if launcher is None:
        return False
    # The enumeration row and subsequent native handle could have observed
    # different processes reusing the PID. Rebind also the leaf before granting
    # termination authority, not just the intermediate parents.
    leaf, identity = lookup(process['ProcessId'])
    if (leaf is None or identity is None or identity['created'] != metrics['created']
            or leaf.get('ExecutablePath') != process.get('ExecutablePath')):
        return False
    return steam_launch_proven(leaf, identity, launcher, lookup)


def steam_launch_parent(pid):
    # File creation times come from actual process handles, not CIM wall-clock
    # values. Recheck after the process-table query to reject PID turnover.
    before = desktop.process_metrics(pid)
    if not before:
        return None, None
    rows = query_processes(f'ProcessId={pid:d}')
    after = desktop.process_metrics(pid)
    if not after or after['created'] != before['created'] or len(rows) != 1:
        return None, None
    return rows[0], after


def process_inventory(exe):
    # Query every matching process, including those without a window; never adopt a prior session.
    name = Path(exe).name
    if not re.fullmatch(r'[A-Za-z0-9_.-]+', name):
        raise ValueError('Invalid executable filename')
    return query_processes(f"Name='{name}'")


def query_processes(filter_expression):
    # A Steam launch may inherit a legacy console code page, even under
    # pwsh. Decode the bytes explicitly so decoding errors reach the guard.
    command = ("$ErrorActionPreference = 'Stop'; [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false); "
               '$rows = @(Get-CimInstance Win32_Process -Filter "' + filter_expression
               + '" | Select-Object ProcessId,ParentProcessId,ExecutablePath,CreationDate,CommandLine); '
               'ConvertTo-Json -InputObject $rows -Compress')
    result = subprocess.run(PS + [command], capture_output=True, timeout=20, check=True)
    if not isinstance(result.stdout, bytes) or not result.stdout.strip():
        raise ValueError('Process query returned no JSON inventory')
    data = json.loads(result.stdout.decode('utf-8-sig'))
    if not isinstance(data, list) or any(not isinstance(row, dict)
            or type(row.get('ProcessId')) is not int or row['ProcessId'] <= 0 for row in data):
        raise ValueError('Invalid process inventory')
    return data

def crash_reports(cfg):
    root = Path(os.environ['LOCALAPPDATA']) / 'REDEngine/ReportQueue'
    pattern = 'Cyberpunk2077-*' if cfg.get('game') == 'cyberpunk2077' else 'Witcher3_*'
    return {p.name: p for p in root.glob(pattern) if p.is_dir()}

def collect_crashes(before, out, cfg, owned):
    fresh = {name: path for name, path in crash_reports(cfg).items() if name not in before}
    if cfg.get('game') == 'cyberpunk2077':
        if not owned:
            return []
        # REDengine names reports with the game PID followed by the thread ID.
        # Compare directory creation with the owned process FILETIME, independent of local time.
        pattern = re.compile(rf"Cyberpunk2077-\d{{8}}-\d{{6}}-{owned['pid']}-\d+")
        started_ns = (owned['created'] - 116444736000000000) * 100
        reports = []
        for name, path in fresh.items():
            if pattern.fullmatch(name):
                info = path.stat()
                if getattr(info, 'st_birthtime_ns', info.st_ctime_ns) >= started_ns:
                    reports.append(name)
        # Keep the report identity only. The queue may contain large private dumps.
        return reports
    records, budget = [], crash_evidence.Budget()
    if len(fresh) > crash_evidence.MAX_FILES:
        records.append(dict(status='skipped', reason='report_enumeration_limit'))
    for name, source in islice(fresh.items(), crash_evidence.MAX_FILES):
        dest = out / 'crashes' / name
        dest.mkdir(parents=True, exist_ok=True)
        for index, item in enumerate(islice(source.iterdir(), crash_evidence.MAX_FILES + 1)):
            if index == crash_evidence.MAX_FILES:
                records.append(dict(source=str(source), status='skipped', reason='file_enumeration_limit'))
                break
            if item.is_file():
                target = dest / item.name
                try:
                    records.append(budget.copy(item, target))
                except Exception as error:
                    records.append(dict(source=str(item), error=str(error)))
    if records:
        crash_evidence.write_new(out / ('crash-copy-' + uuid.uuid4().hex + '.json'), json.dumps(records, indent=2))
    return list(fresh)

def freeze_logs(cfg, out):
    out.mkdir(exist_ok=True)
    records = []
    for name in cfg['logs']:
        source = Path(cfg['executable']).parent / name
        if source.exists():
            try:
                with source.open('rb') as stream:
                    content = stream.read(32 * 1024 * 1024)
                (out / name).write_bytes(content)
                records.append(dict(name=name, bytes=len(content), sha256=hashlib.sha256(content).hexdigest(),
                                    truncated=source.stat().st_size > len(content)))
            except OSError as error:
                records.append(dict(name=name, error=str(error)))
    dump(out / 'files.json', records)

def script_log_identity(path):
    try:
        size = path.stat().st_size
        digest = hashlib.sha256()
        with path.open('rb') as stream:
            remaining = size
            while remaining:
                block = stream.read(min(1024 * 1024, remaining))
                if not block:
                    return dict(exists=True, size=size, error='short_read')
                digest.update(block)
                remaining -= len(block)
        return dict(exists=True, size=size, sha256=digest.hexdigest())
    except FileNotFoundError:
        return dict(exists=False)
    except OSError as error:
        return dict(exists=None, error=repr(error))


def script_log_prefix_sha256(path, size):
    digest = hashlib.sha256()
    remaining = size
    try:
        with path.open('rb') as stream:
            while remaining:
                block = stream.read(min(1024 * 1024, remaining))
                if not block:
                    return None
                digest.update(block)
                remaining -= len(block)
    except OSError:
        return None
    return digest.hexdigest()


def stage_script_mod(cfg, source_root):
    if cfg.get('control_backend', 'desktop') != 'script':
        return None, []
    lease = temporary_mod.TemporaryScriptMod(cfg['install'], source_root)
    return lease, lease.install()


def supports_upscaler_probe(cfg):
    if (cfg.get('game') != 'witcher3' or cfg.get('scenario') != 'smoke'
            or cfg.get('control_backend') != 'script'):
        return False
    install = Path(cfg['install'])
    if (install / 'Mods/modNRNexusTestBridge').exists():
        # An already-installed base bridge must remain byte-identical and reusable.
        return False
    scripts = install / 'content/content0/scripts'
    try:
        api = b'\n'.join((scripts / path).read_bytes() for path in
                         ('engine/game.ws', 'game/commonGame.ws', 'game/inGameConfigWrapper.ws'))
    except OSError:
        return False
    probe = (HERE / 'mods/NRNXTestUpscaler.ws').read_bytes()
    declared = set(re.findall(rb'\bimport\s+final\s+function\s+(\w+)\s*\(', api))
    return set(re.findall(rb'\.(Get\w+)\(', probe)) <= declared


class Session:
    def __init__(self, cfg, out):
        self.cfg, self.out, self.window, self.number = cfg, out, None, 0
        self.control_backend = cfg.get('control_backend', 'desktop')
        self.debugger = (witcher_debug.WitcherDebugger(
            cfg.get('debugger_cli', ROOT / '.local/game-test/rw3d_cli.exe'),
            timeout=cfg.get('debug_timeout', 3))
                         if self.control_backend == 'script' else None)
        self.script_bridge_endpoint_recorded = False
        self.last_script_bridge_request = None
        self.script_log_path = None
        self.script_log_baseline = None
        self.crashes_before = crash_reports(cfg)
        self.exit_requested = False
        self.automation_input_blocked = False
        self.ui_state = 'starting'
        crash_log = Path(cfg['executable']).parent / 'RenoDX-DLSS5-crash.log'
        self.log_offset = crash_log.stat().st_size if crash_log.exists() else 0
        self.status = dict(started=stamp(), startup='not_tested', save_load='not_tested', mod_load='not_tested',
                           script_mod_reload='not_tested', script_bridge='not_tested',
                           functionality='not_tested', visual_quality='not_tested', stability='not_tested', safe_exit='not_tested')

    def event(self, kind, **data):
        with (self.out / 'events.jsonl').open('a', encoding='utf-8') as stream:
            stream.write(json.dumps(dict(time=stamp(), kind=kind, **data), ensure_ascii=False) + '\n')

    def activate(self, *, startup_observation=False):
        try:
            receipt = desktop.ensure_foreground(self.window)
            self.event('automatic_foreground_confirmed', phase='runner_input', **receipt)
        except Exception as error:
            if startup_observation and isinstance(error, desktop.WindowDestroyed):
                raise
            self.automation_input_blocked = True
            self.event('automatic_foreground_failed', phase='runner_input', error=repr(error),
                       diagnostics=getattr(error, 'diagnostics', None))
            raise

    def refresh_startup_window(self, *, require_title=False):
        """Wait for the owned window, rebinding only after its HWND is destroyed."""
        previous = self.window
        if not previous or not desktop.same_process(previous):
            raise RuntimeError('unexpected_exit')
        alive = desktop.window_alive(previous)
        if alive and (not require_title or previous.get('title', '').strip()):
            return True
        if not alive and desktop.window_exists(previous['hwnd']):
            raise RuntimeError('Target startup window identity changed')
        # Witcher can expose a transparent, untitled startup window. Its title
        # can appear in place or the game can replace the HWND altogether.
        candidates = [window for window in desktop.windows(self.cfg['executable'])
                      if (alive or window['hwnd'] != previous['hwnd'])
                      and window['pid'] == previous['pid']
                      and window['created'] == previous['created']
                      and window['path'] == previous['path']]
        if len(candidates) != 1:
            return False
        candidate = candidates[0]
        if ((alive and candidate['hwnd'] != previous['hwnd'])
                or (require_title and not candidate.get('title', '').strip())
                or not desktop.window_alive(candidate)):
            return False
        if not alive and desktop.window_exists(previous['hwnd']):
            raise RuntimeError('Target startup window identity changed')
        self.window = previous | candidate
        dump(self.out / 'owned-process.json', self.window)
        self.event('startup_window_titled' if alive else 'startup_window_rebound', previous_hwnd=previous['hwnd'],
                   hwnd=self.window['hwnd'], pid=self.window['pid'],
                   created=self.window['created'])
        return True

    def observe(self, label='observe', *, region_state=None, script_startup=False):
        if self.control_backend == 'script' and not script_startup:
            raise RuntimeError('script_backend_disallows_ocr_observation')
        if not desktop.same_process(self.window):
            raise RuntimeError('unexpected_exit')
        capture_hold = self.ui_state == 'capture_hold'
        startup_observation = script_startup and self.ui_state == 'starting'
        if not capture_hold:
            self.activate(startup_observation=startup_observation)
        self.number += 1
        path = self.out / 'latest.png'
        if region_state is None and self.ui_state in ('main_menu', 'pause_menu', 'load_menu'):
            try:
                desktop.park_cursor(self.window)
            except Exception:
                self.automation_input_blocked = True
                raise
        region_state = region_state or self.ui_state
        try:
            metrics = desktop.capture(self.window, path, activate=not (capture_hold or startup_observation))
        except Exception as error:
            if startup_observation and not isinstance(error, desktop.WindowDestroyed):
                self.automation_input_blocked = True
            raise
        region = {
            'main_menu': (.08, .31, .27, .73), 'pause_menu': (.08, .31, .27, .73),
            'load_menu': (.29, .15, .84, .80), 'scene': (.78, .25, .995, .37),
            'loading': (.78, .25, .995, .37), 'exit_confirm': (.35, .35, .65, .50),
        }.get(region_state)
        with Image.open(path) as img:
            # Preserve text detail in small UI crops; full-screen OCR remains bounded to 1920 pixels.
            scale = min(1, 1920 / (img.width * (region[2]-region[0]) if region_state in ('scene', 'loading') else img.width))
            ocr_image = img.resize((round(img.width * scale), round(img.height * scale)))
        offset_x = offset_y = 0
        if region:
            # Isolate UI text from animated backgrounds/overlays which distort OCR's angle estimate.
            box = tuple(round(n * (ocr_image.width if i % 2 == 0 else ocr_image.height)) for i, n in enumerate(region))
            offset_x, offset_y = box[:2]
            ocr_image = ocr_image.crop(box)
        ocr_image.save(self.out / 'ocr.png')
        result = subprocess.run([self.cfg['ocr_executable'], str(self.out / 'ocr.png')], capture_output=True, timeout=25)
        if result.returncode:
            raise RuntimeError('OCR failed: ' + result.stderr.decode('utf-8', errors='replace'))
        data = json.loads(result.stdout.decode('utf-8-sig'))
        for line in data['lines']:
            for word in line['words']:
                word['x'] += offset_x
                word['y'] += offset_y
        data.update(metrics=metrics, scale=scale, time=stamp(), label=label)
        dump(self.out / 'observation.json', data)
        self.event('observation', label=label, text=data['text'], metrics=metrics)
        return data

    def evidence(self, label):
        shutil.copyfile(self.out / 'latest.png', self.out / f'{label}.png')
        shutil.copyfile(self.out / 'observation.json', self.out / f'{label}.json')

    def frame_evidence(self, label):
        if not desktop.same_process(self.window):
            raise RuntimeError('unexpected_exit')
        self.number += 1
        path = self.out / 'latest.png'
        metrics = desktop.capture(self.window, path, activate=self.ui_state != 'capture_hold')
        shutil.copyfile(path, self.out / f'{label}.png')
        record = dict(time=stamp(), label=label, backend='script', metrics=metrics,
                      process=dict(self.window))
        dump(self.out / f'{label}.json', record)
        self.event('frame_capture', label=label, metrics=metrics)
        return metrics

    def record_script_bridge_endpoint(self):
        if self.debugger is not None and not self.script_bridge_endpoint_recorded:
            endpoint = witcher_debug.listener_snapshot(self.debugger.port)
            game_pid = self.window.get('pid') if self.window else None
            endpoint.update(time=stamp(), game_pid=game_pid,
                            debugger_cli_sha256=self.cfg.get('debugger_cli_sha256'),
                            game_pid_matches_listener=any(
                                listener['pid'] == game_pid for listener in endpoint['listeners'])
                            if game_pid is not None else None)
            dump(self.out / 'script-bridge-endpoint.json', endpoint)
            event_data = dict(endpoint)
            event_data.pop('time', None)
            self.event('script_bridge_endpoint', **event_data)
            self.script_bridge_endpoint_recorded = True
            if endpoint['game_pid_matches_listener'] is not True:
                raise RuntimeError('script_bridge_listener_not_owned_by_game')

    def bridge_call(self, function, *arguments):
        self.record_script_bridge_endpoint()
        request_id = uuid.uuid4().hex
        self.last_script_bridge_request = dict(function=function, request_id=request_id)
        output = self.debugger.exec_bridge(function, *arguments, request_id)
        invocation = self.debugger.last_invocation
        if invocation is not None:
            self.event('script_bridge_cli_result', function=function, request_id=request_id,
                       executable_sha256=self.cfg.get('debugger_cli_sha256'), **invocation)
        marker = 'NRNX|' + request_id + '|'
        matches = re.findall(re.escape(marker) + r'([^\r\n]+)', output)
        if len(matches) != 1:
            raise RuntimeError('script_bridge_receipt_missing:' + function)
        result = matches[0].strip().split('|')
        self.event('script_bridge_receipt', function=function, request_id=request_id, result=result)
        return result

    def script_log_confirms_bridge_receipt(self, function, request_id, result):
        if function != 'NRNX_TestBridgeExit' or self.script_log_path is None:
            return False
        receipt = 'NRNX|' + request_id + '|' + '|'.join(result)
        try:
            with self.script_log_path.open('r', encoding='utf-8', errors='replace') as stream:
                return any(receipt in line for line in stream)
        except OSError:
            return False

    def begin_script_log_capture(self):
        if self.control_backend != 'script':
            return
        log_root = Path(self.cfg.get('profile') or Path(self.cfg['executable']).parent)
        self.script_log_path = log_root / 'scriptslog.txt'
        self.script_log_baseline = script_log_identity(self.script_log_path)
        dump(self.out / 'script-log-start.json', dict(
            time=stamp(), log_name=self.script_log_path.name, identity=self.script_log_baseline))

    def finish_script_log_capture(self):
        if self.script_log_baseline is None:
            return
        current = script_log_identity(self.script_log_path)
        baseline = self.script_log_baseline
        diagnostic = dict(time=stamp(), log_name=self.script_log_path.name,
                          baseline=baseline, current=current)
        capture_from = None
        if current.get('exists') is None or baseline.get('exists') is None:
            diagnostic['change'] = 'unreadable'
        elif not baseline['exists'] and not current['exists']:
            diagnostic['change'] = 'absent'
        elif not current['exists']:
            diagnostic['change'] = 'missing_after_start'
        elif not baseline['exists']:
            diagnostic['change'] = 'created'
            capture_from = 0
        elif (current.get('sha256') == baseline.get('sha256')
              and current.get('size') == baseline.get('size')):
            diagnostic['change'] = 'unchanged'
        elif (current['size'] >= baseline['size'] and
              script_log_prefix_sha256(self.script_log_path, baseline['size']) == baseline['sha256']):
            diagnostic['change'] = 'appended'
            capture_from = baseline['size']
        else:
            diagnostic['change'] = 'rewritten'
            capture_from = 0
        if capture_from is not None:
            destination = self.out / 'scriptslog-delta.txt'
            try:
                with self.script_log_path.open('rb') as source:
                    source.seek(capture_from)
                    with destination.open('wb') as target:
                        shutil.copyfileobj(source, target)
                diagnostic['captured_bytes'] = destination.stat().st_size
                diagnostic['captured_sha256'] = sha(destination)
                diagnostic['capture_file'] = destination.name
            except OSError as error:
                diagnostic['capture_error'] = repr(error)
        dump(self.out / 'script-log-diagnostic.json', diagnostic)

    def key(self, name, seconds=.2, *, script_startup=False):
        if self.control_backend == 'script' and not script_startup:
            raise RuntimeError('script_backend_disallows_keyboard_input')
        try:
            desktop.key(self.window, name, seconds, activate=self.ui_state != 'capture_hold')
        except Exception:
            self.automation_input_blocked = True
            raise
        self.event('key', key=name, seconds=seconds, state=self.ui_state)

    def main_menu(self, timeout=None):
        if self.control_backend == 'script':
            self.wait_main_menu_ocr(timeout, script_startup=True)
            self.status['script_mod_reload'] = 'not_requested_predeployed_mod'
            self.event('script_mod_reload', result='not_requested',
                       basis='temporary_mod_deployed_before_game_start')
            deadline = time.monotonic() + (timeout or self.cfg['startup_timeout'])
            while time.monotonic() < deadline:
                try:
                    result = self.bridge_call('NRNX_TestBridgeReady')
                    if result == ['ready', '1']:
                        self.ui_state = 'main_menu'
                        self.status['startup'] = 'script_start_screen_confirmed'
                        self.status['script_bridge'] = 'ready_receipt_confirmed'
                        dump(self.out / 'game-start-state.json', dict(
                            time=stamp(), state='start_screen_ready', backend='script'))
                        return result
                    if result != ['ready', '0']:
                        raise RuntimeError('script_bridge_unexpected_ready_state:' + repr(result))
                except (OSError, TimeoutError, witcher_debug.ProtocolError) as error:
                    self.event('script_bridge_transport_failure',
                               function='NRNX_TestBridgeReady', error=repr(error))
                    raise RuntimeError('script_bridge_ready_transport_failure') from error
                time.sleep(1)
            raise TimeoutError('script_start_screen_timeout')
        return self.wait_main_menu_ocr(timeout)

    def wait_main_menu_ocr(self, timeout=None, *, script_startup=False):
        deadline = time.monotonic() + (timeout or self.cfg['startup_timeout'])
        last_skip = 0
        startup_observation = script_startup and self.ui_state == 'starting'
        while time.monotonic() < deadline:
            if startup_observation and not self.refresh_startup_window(require_title=True):
                time.sleep(.25)
                continue
            try:
                obs = self.observe('startup', script_startup=script_startup)
            except desktop.WindowDestroyed as error:
                if not startup_observation:
                    raise
                if not desktop.same_process(self.window):
                    self.automation_input_blocked = True
                    raise RuntimeError('unexpected_exit') from error
                time.sleep(.25)
                continue
            text = compact(obs['text'])
            normalized_text = text.casefold()
            if 'unexpected' in normalized_text and 'token_' in normalized_text:
                self.event('script_compilation_error', ocr_text=text)
                raise RuntimeError('script_compilation_error')
            script_title = (script_startup and '游戏模组' in text
                            and (('读取游戏' in text and ('更新亮点' in text or '制作人员' in text))
                                 or ('设置游戏模组更新亮点制作人员退出游戏' in text)))
            if '退出游戏' in text and (('读取游戏' in text and '新游戏' in text) or script_title):
                self.ui_state = 'main_menu'
                self.status['startup'] = ('ocr_title_confirmed_for_script_bridge' if script_startup
                                          else 'main_menu_confirmed')
                self.evidence('main-menu')
                return obs
            if '跳过' in text and time.monotonic() - last_skip > 3:
                if script_startup:
                    self.activate()
                self.key('SPACE', script_startup=script_startup)
                last_skip = time.monotonic()
            time.sleep(1)
        raise TimeoutError('main_menu_timeout')

    def select_menu(self, label, labels):
        # Keyboard selection is accepted only after the observed focus rectangle moves.
        unknown_observations = 0
        for _ in range(len(labels) + 1):
            obs = self.observe('menu-focus')
            selected = focused_menu(self.out / 'latest.png', obs, labels)
            self.event('menu_focus', selected=selected, target=label)
            if selected == label:
                self.evidence('selected-' + str(labels.index(label)))
                return obs
            if selected is None:
                unknown_observations += 1
                if unknown_observations >= 3:
                    raise RuntimeError('menu_focus_unknown')
                time.sleep(.5)
                continue
            unknown_observations = 0
            down = (labels.index(label) - labels.index(selected)) % len(labels)
            up = (labels.index(selected) - labels.index(label)) % len(labels)
            step = 'DOWN' if down <= up else 'UP'
            self.key(step)
            time.sleep(.25)
        raise RuntimeError('menu_focus_did_not_move')

    def request_exit(self):
        if self.control_backend == 'script':
            if not desktop.same_process(self.window):
                raise RuntimeError('unexpected_exit_before_script_exit')
            try:
                result = self.bridge_call('NRNX_TestBridgeExit')
            except Exception as error:
                if desktop.same_process(self.window):
                    raise RuntimeError('script_exit_result_unknown_game_still_alive') from error
                request = self.last_script_bridge_request or {}
                if (request.get('function') != 'NRNX_TestBridgeExit'
                        or not self.script_log_confirms_bridge_receipt(
                            'NRNX_TestBridgeExit', request.get('request_id', ''), ['exit', 'requested'])):
                    self.status['safe_exit'] = 'unexpected_exit_before_script_exit_confirmation'
                    raise RuntimeError('script_exit_result_unknown_game_exited_without_receipt') from error
                self.exit_requested = True
                self.ui_state = 'exited'
                self.event('exit_requested', method='game_script_api_log_receipt_response_lost',
                           request_id=request['request_id'], error=repr(error))
                self.wait_exit()
                return
            if result != ['exit', 'requested']:
                raise RuntimeError('script_exit_not_acknowledged:' + repr(result))
            self.ui_state = 'exit_requested'
            self.exit_requested = True
            self.event('exit_requested', method='game_script_api')
            self.wait_exit()
            return
        paused = self.ui_state == 'pause_menu'
        self.select_menu('退出游戏', PAUSE_MENU if paused else MAIN_MENU)
        if paused:
            self.key('ENTER')
            self.ui_state = 'exit_confirm'
            self.wait_text('你确定要退出.*未存储的进度将无法恢复', timeout=10, label='exit-confirm')
        self.ui_state = 'exit_requested'
        self.exit_requested = True
        # Do not take another screenshot: the window can be destroyed before the process exits.
        self.key('E' if paused else 'ENTER')
        self.event('exit_requested', method='game_menu')
        self.wait_exit()

    def wait_exit(self, timeout=45):
        deadline = time.monotonic() + timeout
        while desktop.same_process(self.window) and time.monotonic() < deadline:
            time.sleep(.25)
        if desktop.same_process(self.window):
            raise TimeoutError('menu_exit_timeout')
        self.ui_state = 'exited'
        self.status['safe_exit'] = ('script_exit_requested_process_exit_confirmed'
                                    if self.control_backend == 'script'
                                    else 'menu_exit_pending_log_and_crash_check')

    def menu(self):
        if self.cfg.get('manual_ime_session'):
            # The user handles startup and every UI action in a manual session.
            # Module/process checks do not require capture or foreground input.
            self.ui_state = 'manual_menu'
            self.status['startup'] = 'process_and_dx12_path_confirmed_user_menu_required'
        else:
            self.main_menu()
        if self.cfg.get('capture_hold_seconds', 0):
            self.check_mod()
            self.capture_hold()

    def check_mod(self):
        paths = desktop.modules(self.window)
        expected = expected_addon_path(self.cfg)
        matches = [str(path) for path in addon_mapping_matches(self.cfg, paths, expected)]
        if self.cfg.get('addon_absent_control'):
            matches = [p for p in paths if Path(p).name.lower() == expected.name.lower()]
            dump(self.out / 'loaded-modules.json', dict(time=stamp(), process=self.window,
                expected_absent=str(expected), matching_paths=matches, modules=paths))
            if matches or expected.exists():
                raise RuntimeError('baseline_addon_still_present')
            self.status['mod_load'] = 'baseline_addon_absence_confirmed'
            return
        receipt = dict(time=stamp(), process=self.window, expected_path=str(expected),
                       expected_sha256=self.cfg['addon_sha256'], matching_paths=matches,
                       modules=paths)
        if len(matches) == 1:
            receipt['actual_sha256'] = sha(matches[0])
        dump(self.out / 'loaded-modules.json', receipt)
        if len(matches) != 1 or receipt['actual_sha256'] != self.cfg['addon_sha256']:
            raise RuntimeError('required_mod_identity_mismatch')
        self.status['mod_load'] = 'loaded_path_and_disk_hash_confirmed'
        identities = self.out / 'verified-module-identities.json'
        if not identities.exists():
            snapshot = crash_evidence.modules(self.window, lambda _: paths, self.cfg['required_module'])
            snapshot['time'] = stamp()
            crash_evidence.write_new(identities, json.dumps(snapshot, ensure_ascii=False, indent=2))

    def wait_text(self, pattern, timeout=60, label='wait'):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            obs = self.observe(label)
            if re.search(pattern, re.sub(r'\s+', '', obs['text'])):
                self.evidence(label)
                return obs
            time.sleep(1)
        raise TimeoutError(f'{label}: expected text {pattern!r} not found')

    def click_text(self, obs, text):
        if self.control_backend == 'script':
            raise RuntimeError('script_backend_disallows_mouse_input')
        candidates = [line for line in obs['lines'] if text in re.sub(r'\s+', '', line['text'])]
        if len(candidates) != 1:
            raise RuntimeError(f'OCR target must be unique: {text}, matches={len(candidates)}')
        words = candidates[0]['words']
        x = (min(w['x'] for w in words) + max(w['x']+w['width'] for w in words))/2/obs['scale']
        y = (min(w['y'] for w in words) + max(w['y']+w['height'] for w in words))/2/obs['scale']
        try:
            desktop.click(self.window, x, y, activate=self.ui_state != 'capture_hold')
        except Exception:
            self.automation_input_blocked = True
            raise
        self.event('click_text', text=text, x=x, y=y)

    def launch(self):
        dump(self.out / 'early-modules.json', crash_evidence.modules(None, desktop.modules))
        arguments = list(self.cfg['launch_args'])
        if self.control_backend == 'script':
            for flag in ('-net', '-debugscripts'):
                if flag not in arguments:
                    arguments.append(flag)
        command = [self.cfg['steam']] + arguments
        dump(self.out / 'game-launch.json', dict(time=stamp(), backend=self.control_backend,
                                                 command=command, steam_arguments=arguments))
        self.begin_script_log_capture()
        if process_inventory(self.cfg['executable']):
            raise RuntimeError('Target already running before Steam request')
        started = time.time_ns() // 100 + 116444736000000000  # Windows FILETIME
        deadline = time.monotonic() + self.cfg['startup_timeout']
        dump(self.out / 'startup-pending.json', dict(command=command, deadline=deadline))
        launcher = subprocess.Popen(command, creationflags=0x08000000)
        # Keep the actual launch handle alive while checking ancestry. A matching
        # name, time or window alone does not establish causation.
        launch_metrics = desktop.process_metrics(launcher.pid)
        launch_identity = (dict(pid=launcher.pid, created=launch_metrics['created'])
                           if launch_metrics else None)
        while time.monotonic() < deadline:
            windows = desktop.windows(self.cfg['executable'])
            candidates = []
            for process in process_inventory(self.cfg['executable']):
                pid = process['ProcessId']
                path = process.get('ExecutablePath')
                if not path or Path(path) != Path(self.cfg['executable']):
                    continue
                metrics = desktop.process_metrics(pid)
                if metrics is None or metrics['created'] < started:
                    continue
                proven = steam_candidate_proven(process, metrics, launch_identity, steam_launch_parent)
                matching = [w for w in windows if w['pid'] == pid and w['created'] == metrics['created']
                            and Path(w['path']) == Path(path)]
                if len(matching) > 1:
                    raise RuntimeError('Multiple target windows; refusing input')
                # A fresh verified window is enough for normal test interaction,
                # not evidence that the Steam request caused the launch.
                if not matching and not proven:
                    continue
                owned = dict(pid=pid, created=metrics['created'], path=path, hwnd=0,
                             command_line=process.get('CommandLine'), launch_identity=launch_identity,
                             termination_authorized=proven)
                if matching:
                    owned.update(matching[0])
                if desktop.same_process(owned):
                    candidates.append(owned)
            if len(candidates) > 1:
                raise RuntimeError('Multiple matching startup targets; refusing input')
            if candidates:
                owned = candidates[0]
                dump(self.out / 'owned-process.json', owned)
                self.window = owned
                dump(self.out / 'early-modules.json', crash_evidence.modules(owned, desktop.modules, self.cfg.get('required_module')))
                if owned['hwnd']:
                    self.status['startup'] = 'process_and_dx12_path_confirmed'
                    self.event('window', **owned)
                    return
            time.sleep(1)
        raise TimeoutError('startup_timeout: Steam did not produce a DX12 game window')

    def calibrate(self):
        # First-adapter commissioning only: bounded, local command mailbox, no arbitrary shell commands.
        self.main_menu()
        print('Calibration ready: ' + str(self.out), flush=True)
        deadline = time.monotonic() + 300
        while time.monotonic() < deadline:
            command = self.out / 'command.json'
            if not command.exists():
                time.sleep(.5)
                continue
            request = json.loads(command.read_text(encoding='utf-8-sig'))
            command.unlink()
            action = request['action']
            if self.control_backend == 'script':
                if action == 'exit':
                    return
                if action == 'menu_exit':
                    self.request_exit()
                    return
                if action == 'load_save':
                    if self.ui_state != 'main_menu':
                        raise ValueError('Script calibration load requires the confirmed start screen')
                    self.check_mod()
                    self.load_save()
                    self.wait_scene()
                    self.status['save_load'] = 'script_exact_save_loaded_gameplay_ready'
                elif action == 'state':
                    result = self.bridge_call('NRNX_TestBridgeState')
                    dump(self.out / 'calibration-state.json', dict(time=stamp(), result=result))
                elif action == 'exec':
                    function = request.get('function', '')
                    if not isinstance(function, str) or not function.startswith('NRNX_'):
                        raise ValueError('Script calibration may call only NRNX_ bridge functions')
                    arguments = request.get('arguments', [])
                    if not isinstance(arguments, list) or any(not isinstance(item, str) for item in arguments):
                        raise ValueError('Script calibration arguments must be a list of strings')
                    result = self.bridge_call(function, *arguments)
                    dump(self.out / 'calibration-command-result.json', dict(
                        time=stamp(), function=function, result=result))
                else:
                    raise ValueError('Unknown script calibration action')
                continue
            if action == 'exit':
                return
            if action == 'menu_exit':
                self.request_exit()
                return
            if action == 'load_menu':
                self.select_menu('读取游戏', MAIN_MENU)
                self.key('ENTER')
                self.ui_state = 'load_menu'
                time.sleep(.5)
            elif action == 'load_save':
                if self.ui_state != 'load_menu':
                    raise ValueError('Calibration save loading requires the observed load menu')
                self.check_mod()
                self.load_save()
                if self.ui_state != 'scene':
                    self.ui_state = 'loading'
            elif action == 'pause_menu':
                if self.ui_state not in ('loading', 'scene'):
                    raise ValueError('Calibration pause requires a requested scene load')
                self.key('ESC')
                self.ui_state = 'pause_menu'
                self.wait_text('读取游戏.*教程.*返回主菜单.*退出游戏', timeout=10, label='calibration-pause-menu')
            elif action == 'key':
                self.key(request['key'], request.get('seconds', .08))
            elif action == 'click_text':
                self.click_text(self.observe(), request['text'])
            elif action != 'observe':
                raise ValueError('Unknown calibration action')
            self.observe(action)
            self.evidence(f'calibration-{self.number}')

    def smoke(self):
        self.main_menu()
        self.check_mod()
        self.load_save()
        self.wait_scene()
        if self.control_backend == 'desktop':
            self.status['save_load'] = 'unique_save_selected_load_menu_exited'
            self.status['visual_quality'] = 'not_tested_screenshots_only'
            self.evidence('scene-loaded')
        else:
            self.status['visual_quality'] = 'not_tested_no_visual_capture_requested'
        self.scene_health()
        if self.control_backend == 'script' and self.cfg.get('witcher_upscaler_probe'):
            fields = self.bridge_call('NRNX_TestBridgeUpscaler')
            names = ('dlss', 'fsr', 'xess', 'taa', 'rr', 'dlss_fg', 'fsr_fg', 'xess_fg', 'pt', 'rt')
            flags = {'true': True, 'false': False, '1': True, '0': False}
            if (len(fields) != len(names) + 3 or fields[0] != 'upscaler'
                    or any(value.lower() not in flags for value in fields[1:-2])):
                raise RuntimeError('script_upscaler_receipt_invalid:' + repr(fields))
            dump(self.out / 'game-upscaler.json', dict(
                time=stamp(), pid=self.window['pid'], request_id=self.last_script_bridge_request['request_id'],
                enabled={key: flags[value.lower()] for key, value in zip(names, fields[1:-2])},
                graphics_aa_mode=fields[-2], fsr_version=fields[-1]))
        self.capture_hold()
        if self.control_backend == 'script':
            self.status['functionality'] = 'script_bridge_save_load_and_exit_confirmed_mod_features_not_tested'
            self.request_exit()
            return
        self.key('ESC')
        self.ui_state = 'pause_menu'
        self.select_menu('继续', PAUSE_MENU)
        self.evidence('pause-menu')
        # Escape resumes the observed pause menu even when OCR inferred the
        # focused row from its neighbours and did not recognize its own text.
        self.key('ESC')
        self.ui_state = 'scene'
        self.wait_scene(timeout=20)
        self.status['functionality'] = 'pause_and_resume_input_response_confirmed_mod_features_not_tested'

    def capture_hold(self):
        seconds = self.cfg.get('capture_hold_seconds', 0)
        if not seconds:
            return
        validate_capture_hold_scenario(self.cfg.get('scenario'), seconds)
        # Until this hold receives a valid completion receipt, every failure
        # path must leave shutdown to protected recovery instead of game keys.
        self.automation_input_blocked = True
        identity = dict(self.window)
        ready = dict(time=stamp(), pid=self.window['pid'], identity=identity)
        if not self.cfg.get('manual_ime_session'):
            try:
                foreground = desktop.ensure_foreground(self.window)
            except Exception as error:
                self.status['capture_hold'] = 'automatic_foreground_activation_failed'
                dump(self.out / 'capture-failed.json', dict(time=stamp(), phase='capture_ready',
                    stage='automatic_foreground_activation', error=repr(error),
                    diagnostics=getattr(error, 'diagnostics', None), no_game_input_sent=True))
                raise
            ready.update(automatic_foreground=True, foreground=foreground)
        dump(self.out / 'capture-ready.json', ready)
        self.status['capture_hold'] = 'waiting'
        self.event('capture_hold_ready', pid=self.window['pid'], seconds=seconds, identity=identity,
                   foreground='automatic')
        deadline = time.monotonic() + seconds
        while True:
            if not desktop.same_process(self.window):
                self.status['capture_hold'] = 'process_exited'
                self.event('capture_hold_process_exit', pid=self.window['pid'])
                raise RuntimeError('capture_hold_process_exited')
            capture_failure = self.out / 'capture-failed.json'
            if capture_failure.exists():
                try:
                    details = json.loads(capture_failure.read_text(encoding='utf-8'))
                except (OSError, UnicodeError, ValueError):
                    details = {}
                if not isinstance(details, dict):
                    details = {}
                self.status['capture_hold'] = 'automatic_capture_failed'
                self.event('capture_hold_capture_failed', error=details.get('error', 'invalid_failure_receipt'))
                raise RuntimeError('capture_automatic_failed')
            if (capture_complete(self.out, self.window['pid'])
                    and (not self.cfg.get('capture_script')
                         or capture_script_complete(self.out, self.window['pid']))):
                self.status['capture_hold'] = 'completed_by_signal'
                self.event('capture_hold_complete', pid=self.window['pid'])
                self.automation_input_blocked = False
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                if self.cfg.get('manual_ime_session'):
                    if self.status['capture_hold'] != 'deadline_waiting_for_user':
                        self.status['capture_hold'] = 'deadline_waiting_for_user'
                        self.event('manual_ime_deadline', state='protection_held_no_automatic_game_input')
                        dump(self.out / 'manual-intervention-required.json', dict(
                            time=stamp(), pid=self.window['pid'], state='finish_editing_then_request_manual_exit'))
                    time.sleep(1)
                    continue
                self.status['capture_hold'] = 'timeout_not_mod_acceptance'
                self.event('capture_hold_timeout', pid=self.window['pid'], seconds=seconds,
                           result='timeout_not_mod_acceptance_no_game_input')
                raise TimeoutError('capture_hold_timeout')
            time.sleep(min(1, remaining))

    def load_save(self):
        if self.control_backend == 'script':
            path = Path(self.cfg['profile']) / self.cfg['save_dir'] / self.cfg['save']
            if sha(path) != self.cfg['save_sha256']:
                raise RuntimeError('target_save_changed_before_script_load')
            game_filename = Path(self.cfg['save']).stem.lower()
            deadline = time.monotonic() + self.cfg.get('load_timeout', 120)
            while True:
                result = self.bridge_call('NRNX_TestBridgeLoadSave', game_filename)
                if result != ['load', 'pending', 'saves_not_initialized']:
                    break
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('script_save_list_initialization_timeout')
                self.event('script_save_list_wait', state='saves_not_initialized')
                time.sleep(min(1, remaining))
            if len(result) != 3 or result[:2] != ['load', 'requested'] or result[2] != game_filename:
                raise RuntimeError('script_save_load_not_acknowledged:' + repr(result))
            self.ui_state = 'loading'
            self.status['save_load'] = 'script_requested_exact_save'
            dump(self.out / 'save-selection.json', dict(
                time=stamp(), filename=self.cfg['save'], game_filename=game_filename,
                sha256=self.cfg['save_sha256'],
                basis='disk save hash plus canonical game ListSavedGames filename match and LoadGameInit receipt'))
            return
        expected = datetime.fromisoformat(self.cfg['save_modified']).replace(microsecond=0).isoformat()
        deadline = time.monotonic() + 60
        seen = set()
        clicked_target = False
        for _ in range(self.cfg.get('max_save_steps', 40)):
            if time.monotonic() > deadline:
                break
            obs = (self.observe('save-list', region_state='load_menu') if clicked_target
                   else self.observe('save-list'))
            rows = save_rows(self.out / 'latest.png', obs)
            if clicked_target:
                self.ui_state = 'load_menu' if rows else 'save_click_pending'
                if not rows:
                    self.ui_state = 'loading'
                    dump(self.out / 'save-selection.json', dict(
                        time=stamp(), filename=self.cfg['save'], sha256=self.cfg['save_sha256'],
                        timestamp=expected, clicked=clicked_row,
                        basis='unique original-file mtime, unique UI timestamp click, load menu exited'))
                    return
            target = [row for row in rows if row['timestamp'] == expected]
            if len(target) > 1:
                raise RuntimeError('ambiguous_ui_save_timestamp')
            selected = [row for row in rows if row['selected']]
            if target and not clicked_target and (not selected or
                    (len(selected) == 1 and selected[0]['timestamp'] != expected)):
                # Navigate directly to the unique visible target. An intervening
                # focused row may have an unreadable timestamp and be absent
                # from rows. Reobserve focus or confirm the expected scene.
                self.click_text(obs, compact(target[0]['text']))
                clicked_target = True
                clicked_row = target[0]
                self.ui_state = 'save_click_pending'
                time.sleep(.5)
                continue
            if len(selected) != 1:
                time.sleep(.5)
                continue
            current = selected[0]['timestamp']
            self.event('save_selection', expected=expected, current=current, rows=rows)
            if current == expected:
                self.evidence('selected-save')
                dump(self.out / 'save-selection.json', dict(time=stamp(), filename=self.cfg['save'], sha256=self.cfg['save_sha256'],
                                                           timestamp=expected, selected=selected[0], basis='unique original-file mtime, UI timestamp, observed focus frame'))
                self.key('ENTER')
                self.ui_state = 'loading'
                return
            if current in seen:
                raise RuntimeError('save_selection_did_not_move')
            seen.add(current)
            self.key('UP' if target and target[0]['y'] < selected[0]['y'] else 'DOWN')
            time.sleep(.5)
        raise TimeoutError('save_selection_timeout')

    def wait_scene(self, timeout=None):
        if self.control_backend == 'script':
            if self.ui_state != 'loading':
                raise RuntimeError('script_gameplay_wait_requires_requested_save')
            deadline = time.monotonic() + (timeout or self.cfg['load_timeout'])
            ready_count = 0
            last_error = None
            while time.monotonic() < deadline:
                try:
                    result = self.bridge_call('NRNX_TestBridgeState')
                    last_error = None
                except (OSError, TimeoutError, witcher_debug.ProtocolError) as error:
                    message = repr(error)
                    if message != last_error:
                        self.event('script_load_state_wait', error=message)
                        last_error = message
                    ready_count = 0
                    time.sleep(1)
                    continue
                if result == ['state', 'gameplay_ready']:
                    ready_count += 1
                    if ready_count >= 2:
                        self.ui_state = 'scene'
                        self.status['save_load'] = 'script_exact_save_loaded_gameplay_ready'
                        self.event('gameplay_transition_confirmed', from_state='loading',
                                   basis='non_error_load_progress_and_player_present_twice')
                        dump(self.out / 'load-state.json', dict(time=stamp(), result=result,
                            stable_observations=ready_count, filename=self.cfg['save'],
                            save_sha256=self.cfg['save_sha256']))
                        self.frame_evidence('scene-loaded')
                        return result
                elif result == ['state', 'missing_content'] or result == ['state', 'error']:
                    raise RuntimeError('script_game_load_failed:' + result[1])
                elif result not in (['state', 'loading'], ['state', 'waiting']):
                    raise RuntimeError('script_game_state_unrecognized:' + repr(result))
                else:
                    ready_count = 0
                time.sleep(1)
            raise TimeoutError('script_gameplay_load_timeout')
        loading = self.ui_state == 'loading'
        if not loading and self.ui_state != 'scene':
            raise RuntimeError('scene_transition_requires_loading_or_scene_state')
        deadline = time.monotonic() + (timeout or self.cfg['load_timeout'])
        consecutive = 0
        while time.monotonic() < deadline:
            region_state = 'load_menu' if loading else 'pause_menu'
            obs = self.observe('scene-wait', region_state=region_state)
            if loading:
                menu_visible = bool(save_rows(self.out / 'latest.png', obs))
            else:
                text = compact(obs['text'])
                menu_visible = any(compact(label) in text for label in PAUSE_MENU)
            consecutive = 0 if menu_visible else consecutive + 1
            if consecutive >= 2:
                previous_state = self.ui_state
                self.ui_state = 'scene'
                self.event('gameplay_transition_confirmed', from_state=previous_state,
                           basis='menu_absent_in_two_observations')
                return obs
            time.sleep(1)
        raise TimeoutError('scene_load_timeout' if loading else 'scene_resume_timeout')

    def scene_health(self):
        if self.control_backend == 'script':
            samples = []
            deadline = time.monotonic() + self.cfg.get('scene_seconds', 8)
            while time.monotonic() < deadline:
                result = self.bridge_call('NRNX_TestBridgeState')
                if result in (['state', 'missing_content'], ['state', 'error']):
                    raise RuntimeError('script_gameplay_state_lost:' + result[1])
                if result != ['state', 'gameplay_ready']:
                    raise RuntimeError('script_gameplay_state_unconfirmed:' + repr(result))
                metrics = desktop.process_metrics(self.window['pid'])
                hung = bool(desktop.window_alive(self.window) and desktop.u.IsHungAppWindow(self.window['hwnd']))
                sample = dict(time=stamp(), state='gameplay_ready', process=metrics, hung=hung)
                samples.append(sample)
                dump(self.out / 'scene-health.json', samples)
                if metrics is None or hung:
                    raise RuntimeError('scene_unresponsive')
                time.sleep(1)
            self.status['stability'] = 'script_gameplay_state_and_process_responsive'
            return
        samples, last, black_since = [], None, None
        deadline = time.monotonic() + self.cfg.get('scene_seconds', 8)
        while time.monotonic() < deadline:
            obs = self.observe('scene-health')
            with Image.open(self.out / 'latest.png') as img:
                scene = img.crop((img.width*.3, img.height*.3, img.width*.75, img.height*.9)).resize((160, 90)).convert('L')
            stat = ImageStat.Stat(scene)
            delta = ImageStat.Stat(ImageChops.difference(scene, last)).mean[0] if last else None
            sample = dict(time=stamp(), mean=stat.mean[0], std=stat.stddev[0], delta=delta,
                          process=desktop.process_metrics(self.window['pid']), hung=bool(desktop.u.IsHungAppWindow(self.window['hwnd'])))
            samples.append(sample)
            last = scene
            black_since = (black_since or time.monotonic()) if stat.mean[0] < 3 and stat.stddev[0] < 3 else None
            dump(self.out / 'scene-health.json', samples)
            if black_since and time.monotonic() - black_since > 5:
                raise RuntimeError('persistent_black_scene')
            time.sleep(1)
        if any(s['hung'] or s['process'] is None for s in samples):
            raise RuntimeError('scene_unresponsive')
        if not any((s['delta'] or 0) > .05 for s in samples):
            raise RuntimeError('suspected_frozen_scene')
        self.evidence('scene-observed')
        self.status['stability'] = 'bounded_scene_responsive_and_changing'

    def shutdown(self):
        if not self.window:
            self.status['safe_exit'] = 'no_owned_window'
            return
        if self.automation_input_blocked:
            self.status['safe_exit'] = 'protected_recovery_required_no_game_input'
            self.event('shutdown_deferred_to_protected_recovery', pid=self.window['pid'],
                       reason='Automatic foreground or capture verification failed')
            return
        if self.exit_requested:
            self.wait_exit()
            return
        if self.cfg.get('manual_ime_session'):
            # Completion is the owner's explicit request to end the session.
            # The owner closes native/overlay windows and exits from the game
            # menu; this path sends no keys and never terminates the game.
            self.exit_requested = self.status.get('capture_hold') == 'completed_by_signal'
            self.event('manual_exit_wait', requested=self.exit_requested, pid=self.window['pid'])
            dump(self.out / 'manual-exit-ready.json', dict(
                time=stamp(), pid=self.window['pid'], requested=self.exit_requested))
            while desktop.same_process(self.window):
                time.sleep(.5)
            if not self.exit_requested:
                self.status['safe_exit'] = 'manual_exit_without_recorded_request'
                raise RuntimeError('Manual game exit preceded the completion request')
            self.event('exit_requested', method='user_game_menu')
            self.wait_exit(timeout=0)
            return
        if not desktop.same_process(self.window):
            self.status['safe_exit'] = 'unexpected_exit'
            raise RuntimeError('Game exited without a recorded menu exit request')
        try:
            if self.control_backend == 'script':
                self.request_exit()
                return
            if self.ui_state == 'scene':
                self.key('ESC')
                self.ui_state = 'pause_menu'
            if self.ui_state == 'pause_menu':
                self.request_exit()
                return
            if self.ui_state == 'load_menu':
                self.key('ESC')
                self.ui_state = 'main_menu'
                self.wait_text('读取游戏', timeout=10, label='return-main-menu')
            obs = self.observe('before-exit')
            text = compact(obs['text'])
            if '读取游戏' in text and '新游戏' in text and '退出游戏' in text:
                self.request_exit()
                return
            raise RuntimeError('No commissioned exit route for current screen')
        finally:
            if desktop.same_process(self.window):
                freeze_logs(self.cfg, self.out / 'recovery-logs')
                self.status['safe_exit'] = 'failed_required_termination'
                if self.window.get('termination_authorized') is not True:
                    raise RuntimeError('Steam startup attribution unproven; refusing forced exit')
                desktop.terminate(self.window)
                self.event('recovery', method='owned_process_termination', reason='menu_exit_unavailable')


def compact(text):
    return re.sub(r'\s+', '', text)


MAIN_MENU = ['继续', '新游戏', '读取游戏', '设置', '游戏模组', '更新亮点', '制作人员', '退出游戏']
PAUSE_MENU = ['继续', '存储游戏', '读取游戏', '设置', '教程', '昆特牌组', '返回主菜单', '退出游戏']


def frame_at(img, left, right, y, half_height=.035, threshold=125):
    above, below = [], []
    for yy in range(max(0, round(y-img.height*half_height)), min(img.height, round(y+img.height*half_height))):
        if abs(yy-y) < img.height*.012:
            continue
        pixels = [img.getpixel((xx, yy)) for xx in range(max(0, round(left)), min(img.width, round(right))) ]
        (above if yy < y else below).append(sum(min(p) > threshold and max(p)-min(p) < 35 for p in pixels)/max(1,len(pixels)))
    return bool(above and below and min(max(above), max(below)) > .8)


def save_rows(image, obs):
    with Image.open(image) as raw:
        img = raw.resize((round(raw.width*obs['scale']), round(raw.height*obs['scale']))).convert('RGB')
    rows = []
    pattern = r'(\d{4})年(\d{1,2})月(\d{1,2})日(\d{1,2})[：:.．](\d{2})[：:.．](\d{2})'
    for line in obs['lines']:
        match = re.search(pattern, compact(line['text']))
        if not match:
            continue
        timestamp = datetime(*map(int, match.groups())).isoformat()
        words = line['words']
        y = (min(w['y'] for w in words)+max(w['y']+w['height'] for w in words))/2
        rows.append(dict(timestamp=timestamp, y=y, text=line['text'],
                         selected=frame_at(img, img.width*.31, img.width*.81, y, threshold=90)))
    return rows


def focused_menu(image, obs, labels):
    """Find the white focus rectangle around a known OCR menu row; reject ambiguity."""
    with Image.open(image) as raw:
        img = raw.resize((round(raw.width * obs['scale']), round(raw.height * obs['scale']))).convert('RGB')
    anchors = []
    for index, label in enumerate(labels):
        lines = [line for line in obs['lines'] if compact(line['text']) == label]
        if len(lines) != 1:
            continue
        words = lines[0]['words']
        x = (min(w['x'] for w in words) + max(w['x'] + w['width'] for w in words)) / 2
        y = (min(w['y'] for w in words) + max(w['y'] + w['height'] for w in words)) / 2
        anchors.append((index, x, y))
    if len(anchors) < 3:
        return None
    n = len(anchors)
    mean_i, mean_y = sum(a[0] for a in anchors)/n, sum(a[2] for a in anchors)/n
    pitch = sum((i-mean_i)*(y-mean_y) for i, x, y in anchors) / sum((i-mean_i)**2 for i, x, y in anchors)
    origin, x = mean_y - pitch * mean_i, sum(a[1] for a in anchors)/n
    if not img.height * .035 < pitch < img.height * .055 or any(abs(y-origin-i*pitch) > img.height*.007 for i, _, y in anchors):
        return None
    matches = []
    for index, label in enumerate(labels):
        y = origin + index * pitch
        # Infer rows only from a consistent observed menu layout; the pointer can occlude the selected text.
        left, right = max(0, round(x - img.width * .078)), min(img.width, round(x + img.width * .078))
        above, below = [], []
        for yy in range(max(0, round(y - img.height * .035)), min(img.height, round(y + img.height * .035))):
            if abs(yy - y) < img.height * .012:
                continue
            pixels = [img.getpixel((xx, yy)) for xx in range(left, right)]
            (above if yy < y else below).append(sum(min(p) > 100 and max(p)-min(p) < 35 for p in pixels) / max(1, len(pixels)))
        if above and below and min(max(above), max(below)) > .8:
            matches.append(label)
    return matches[0] if len(matches) == 1 else None

def worker(out):
    cfg = json.loads((out / 'target.json').read_text(encoding='utf-8'))
    if cfg.get('steam_scene'):
        from steam_game import SteamSession
        session = SteamSession(cfg, out)
    else:
        session = Session(cfg, out)
    try:
        session.launch()
        getattr(session, cfg['scenario'])()
        session.status['result'] = 'calibrated' if cfg['scenario'] == 'calibrate' else 'passed'
    except Exception as error:
        session.status.update(result='failed', error=str(error), traceback=traceback.format_exc())
    finally:
        try:
            session.shutdown()
        except Exception as error:
            session.status.update(result='failed', exit_error=str(error))
        finally:
            if session.debugger is not None:
                session.debugger.close()
        try:
            session.finish_script_log_capture()
        except Exception as error:
            session.status.update(result='failed', script_log_diagnostic_error=repr(error))
        try:
            freeze_logs(cfg, out / 'logs')
            crashes = collect_crashes(session.crashes_before, out, cfg, session.window)
        except Exception as error:
            crashes = []
            session.status.update(result='failed', diagnostic_error=str(error))
        if session.status['safe_exit'] == 'menu_exit_pending_log_and_crash_check':
            # Process disappearance alone also occurs on a D3D crash. Require this PID's detach receipt.
            log = out / 'logs/RenoDX-DLSS5-crash.log'
            content = log.read_bytes() if log.exists() else b''
            content = content[session.log_offset:] if len(content) >= session.log_offset else content
            content = content.decode('utf-8', errors='replace')
            pid = session.window['pid']
            if cfg.get('addon_absent_control'):
                # This diagnostic has no NR add-on to produce a detach marker.
                # Preserve the distinct exit evidence instead of claiming one.
                session.status['safe_exit'] = 'baseline_menu_exit_without_addon_detach_marker'
            elif re.search(r'\[exit\][^\n]*pid=' + str(pid) + r'\b[^\n]*process-exit', content):
                session.status['safe_exit'] = 'menu_exit_and_detach_confirmed'
            else:
                session.status.update(result='failed', safe_exit='exit_log_unconfirmed')
        session.status['finished'] = stamp()
        if crashes:
            session.status.update(result='failed', safe_exit='failed_crash_report_created', crashes=crashes)
        dump(out / 'result.json', session.status)
    return 0 if session.status['result'] != 'failed' else 1

def confirm_capture_shutdown(out, owned, capture_process_stopped, final):
    if not capture_process_stopped:
        return False
    if (out / 'vfg-trace-intent.json').exists():
        try:
            from vfg_capture import ensure_trace_stopped
            ensure_trace_stopped(out, owned)
        except Exception as error:
            final['trace_stop_error'] = repr(error)
            return False
    return True


def recover_owned(cfg, out, owned, *, capture_stopped=False):
    """Do not release original-file locks while the owned game may still be alive."""
    if not owned:
        return False
    try:
        if not desktop.same_process(owned):
            return False
        freeze_logs(cfg, out / 'recovery-logs')
        if cfg.get('manual_ime_session'):
            raise RuntimeError('Manual IME session requires user exit; automatic game termination disabled')
        if cfg.get('capture_script') and not capture_stopped:
            raise RuntimeError('Capture process exit is unconfirmed; protected recovery must wait')
        if cfg.get('control_backend') == 'script' and capture_stopped:
            session = None
            try:
                session = Session(cfg, out)
                session.window = owned
                session.script_log_path = Path(cfg.get('profile') or Path(cfg['executable']).parent) / 'scriptslog.txt'
                session.request_exit()
                dump(out / 'protected-script-exit.json', dict(time=stamp(), process=owned,
                    status=session.status['safe_exit'], capture_process_exited=True))
                return 'game_script_api_process_exit_confirmed'
            except Exception as error:
                dump(out / 'protected-script-exit.json', dict(time=stamp(), process=owned,
                    status='failed', error=repr(error), capture_process_exited=True))
            finally:
                if session is not None and session.debugger is not None:
                    session.debugger.close()
        if not desktop.same_process(owned):
            return 'owned_process_exited_before_termination'
        if owned.get('termination_authorized') is not True:
            raise RuntimeError('Steam startup attribution unproven; refusing forced exit')
        method = desktop.close_owned_or_terminate(owned, window=owned)
        dump(out / 'owned-process-recovery.json', dict(time=stamp(), process=owned, method=method))
        if desktop.same_process(owned):
            raise RuntimeError('Owned process survived termination')
    except Exception as error:
        dump(out / 'intervention-required.json', dict(time=stamp(), process=owned, error=str(error),
                                                     state='waiting_with_original_file_locks_held'))
        print('HUMAN_INTERVENTION_REQUIRED=' + str(out), flush=True)
        # Permission failures are unknown state, not proof of exit. Keep protection until it is known.
        while True:
            try:
                if not desktop.same_process(owned):
                    break
            except OSError:
                pass
            time.sleep(2)
        dump(out / 'intervention-resolved.json', dict(time=stamp(), owned_process_exited=True))
    return 'owned_process_termination_or_manual_recovery'


def summarize_motion(recording):
    """Verify sampled JPEGs and their playback before releasing source frames."""
    record = json.loads(recording.read_text(encoding='utf-8'))
    preview_width = record.get('preview_width', 1280)
    if type(preview_width) is not int or not 64 <= preview_width <= 1920:
        raise ValueError('Motion preview_width must be an integer from 64 to 1920')
    preview_height = round(preview_width * 720 / 1280)
    frames = record['frames']
    if record['status'] != 'complete' or len(frames) < 2:
        raise ValueError('Motion recording is incomplete; preserve source frames')
    starts = [frame['capture_begin_ns'] for frame in frames]
    intervals = [(b - a) / 1e6 for a, b in zip(starts, starts[1:])]
    if any(value <= 0 for value in intervals):
        raise ValueError('Motion timestamps must increase')
    durations, elapsed, rounded = [], 0.0, 0
    for duration in intervals + [statistics.median(intervals)]:
        elapsed += duration
        next_rounded = round(elapsed)
        durations.append(max(1, next_rounded - rounded))
        rounded = next_rounded
    images, sources = [], []
    preview = recording.parent / 'preview.webp'
    try:
        for index, frame in enumerate(frames):
            _, source = output_lifecycle._relative_file(recording.parent, Path(frame['file']))
            if frame['index'] != index or source.stat().st_size != frame['bytes'] or sha(source) != frame['sha256']:
                raise ValueError(f'Motion source identity mismatch: {index}')
            with Image.open(source) as image:
                if image.size != (record['width'], record['height']) or image.mode != 'RGB':
                    raise ValueError(f'Motion source format mismatch: {index}')
                sample = image.copy()
                sample.thumbnail((preview_width, preview_height), Image.Resampling.LANCZOS)
                images.append(sample)
            sources.append(source)
        with preview.open('xb') as stream:
            images[0].save(stream, format='WEBP', save_all=True, append_images=images[1:],
                           duration=durations, loop=0, quality=90, method=4)
        with Image.open(preview) as image:
            if image.n_frames != len(frames):
                raise ValueError('Motion preview frame count mismatch')
            for index, duration in enumerate(durations):
                image.seek(index)
                image.load()
                if image.info.get('duration') != duration:
                    raise ValueError('Motion preview timing mismatch')
        dump(recording.parent / 'preview-summary.json', dict(
            source_recording=recording.name, source_sha256=sha(recording), source_hashes_verified=True,
            preview=preview.name, preview_sha256=sha(preview), frame_count=len(frames),
            duration_ms=durations, preview_size=list(images[0].size),
            limitation='SDR sampling preview; resolution may be reduced and native game FPS is not preserved'))
        return sources
    finally:
        for image in images:
            image.close()


def acceptance_capture_parent(out):
    """An acceptance wrapper owns install restoration for its nested game run."""
    parent = out.parent.parent
    if out.parent.name != 'game-runs' or not parent.name.startswith('acceptance-'):
        return None
    owner = output_lifecycle._read(parent)
    receipt = json.loads((parent / 'receipt.json').read_text(encoding='utf-8-sig'))
    if (owner.get('schema') != output_lifecycle.SCHEMA
            or Path(owner.get('entry') or '') != ROOT / 'tools/run-fg-acceptance.ps1'
            or not owner.get('runId') or receipt.get('capture_run_owner_id') != owner['runId']):
        raise RuntimeError('This game run has no verified matching acceptance wrapper')
    return parent, owner['runId']


def finish_artifacts(out, final, *, collectors_stopped, game_exited, originals_restored):
    """Release navigation captures and verified save copies after their consumers finish."""
    status = 'Failed' if final['result'] == 'failed' else 'Passed'
    checks = dict(collectors_stopped=collectors_stopped, game_exited=game_exited,
                  originals_restored=originals_restored)
    if not all(checks.values()):
        return output_lifecycle.finish_game_capture(out, status, **checks)
    retained = list(out.glob('hdr-*.png')) + list(out.glob('addon-menu-*.png'))
    retained += [out / 'crash-evidence', out / 'hang-evidence', out / 'hang-evidence-manual', out / 'model-pair']
    retained += [out / name for name in (
        'script-bridge-endpoint.json', 'script-bridge-state.json', 'script-log-start.json',
        'script-log-diagnostic.json', 'scriptslog-delta.txt') if (out / name).exists()]
    if final['result'] == 'failed':
        retained.append(out / 'latest.png')
    disposables = [path for path in out.glob('*.png') if path not in retained]
    for entry in json.loads((out / 'protected-files.json').read_text(encoding='utf-8')):
        backup = Path(entry['backup_path'])
        if Path(entry['path']).suffix.lower() in {'.ini', '.settings', '.bak'}:
            retained.append(backup)
        else:
            disposables.append(backup)
    for recording in out.glob('motion-*/recording.json'):
        if output_lifecycle._read(out).get('keepRawArtifacts'):
            continue
        try:
            frames = summarize_motion(recording)
            retained += frames[:1] + frames[-1:]
            retained.append(recording.parent / 'preview.webp')
            disposables += frames[1:-1]
        except (OSError, ValueError, KeyError) as error:
            retained.append(recording.parent)
            dump(recording.parent / 'preview-error.json', dict(error=str(error)))
    return output_lifecycle.finish_game_capture(out, status, retained=retained, disposables=disposables,
                                                **checks)


def run_attempt(cfg, out):
    acceptance_parent = acceptance_capture_parent(out)
    out = output_lifecycle.open_game_capture(ROOT, out, outer_owner=acceptance_parent[1] if acceptance_parent else None)
    cfg = dict(cfg, witcher_upscaler_probe=supports_upscaler_probe(cfg))
    dump(out / 'target.json', dict(cfg, capture_outputs=output_lifecycle.game_capture_layout()))
    source = out / 'source'
    source.mkdir()
    sources = []
    worker_sources = ('runner.py', 'receipt_json.py', 'desktop.py', 'guard.py', 'normal_process.py', 'crash_evidence.py',
                      'hang_evidence.py', 'temporary_mod.py', 'witcher_debug.py')
    if cfg.get('steam_scene'):
        worker_sources += ('steam_game.py', 'stray_scene.py', 'virtual_controller.py', 'steam_tracking.py',
                           'ffxv_scene.py', 'bridge_curse_scene.py')
        if cfg.get('game') == 'pal7':
            worker_sources += ('pal7_scene.py',)
        if cfg.get('game') == 'forest':
            worker_sources += ('forest_scene.py',)
        if cfg.get('game') == 'bg3-vulkan':
            worker_sources += ('bg3_scene.py', 'bg3_steam.py')
        if cfg.get('game') == 'luto':
            worker_sources += ('luto_scene.py', 'luto_steam.py')
    for name in worker_sources:
        shutil.copyfile(HERE / name, source / name)
        sources.append(dict(name=name, sha256=sha(source / name)))
    bridge_source = HERE / 'mods' / 'modNRNexusTestBridge'
    shutil.copytree(bridge_source, source / 'mods' / bridge_source.name)
    if cfg['witcher_upscaler_probe']:
        shutil.copyfile(HERE / 'mods/NRNXTestUpscaler.ws',
                        source / 'mods' / bridge_source.name / 'content/scripts/local/NRNXTestUpscaler.ws')
    for bridge_file in sorted((source / 'mods' / bridge_source.name).rglob('*.ws')):
        sources.append(dict(name=str(bridge_file.relative_to(source)), sha256=sha(bridge_file)))
    shutil.copyfile(Path(output_lifecycle.__file__), source / 'output_lifecycle.py')
    sources.append(dict(name='output_lifecycle.py', sha256=sha(source / 'output_lifecycle.py')))
    dump(out / 'source-manifest.json', dict(files=sources, target_sha256=sha(out / 'target.json'),
                                          ocr_sha256=sha(cfg['ocr_executable']) if cfg.get('ocr_executable') else None))
    print('RUN_DIRECTORY=' + str(out), flush=True)
    protected = protected_game_files(cfg)
    child, capture_child, capture_log, owned, problem, guard_ok = None, None, None, None, None, False
    mod_lease = None
    mod_installed_by_runner = False
    capture_started = False
    capture_spawned = False
    capture_exited_without_stop_request = False
    capture_process_stopped = False
    capture_stopped = False
    game_exited = False
    mod_restored = True
    hang_capture_reason = None
    crashes_before = crash_reports(cfg)
    final = dict(result='failed', started=stamp())
    try:
        mod_lease, mod_files = stage_script_mod(
            cfg, source / 'mods' / 'modNRNexusTestBridge')
        if mod_lease is not None:
            mod_installed_by_runner = mod_lease.owned
            protected.extend(mod_files)
            dump(out / 'temporary-mod.json', dict(time=stamp(), name='modNRNexusTestBridge',
                installed_by_runner=mod_lease.owned,
                files=[dict(path=str(path), sha256=sha(path)) for path in mod_files]))
        with protected_game_run(cfg, out, protected) as guard:
            dump(out / 'protected-files.json', guard.manifest)
            freeze_logs(cfg, out / 'logs-before')
            crash_evidence.configurations(cfg, out / 'deployment-config')
            dump(out / 'early-modules.json', crash_evidence.modules(None, lambda p: desktop.modules(p)))
            try:
                with (out / 'worker.log').open('w', encoding='utf-8') as log:
                    child = subprocess.Popen([sys.executable, '-B', str(source / 'runner.py'), '--worker', str(out)], stdout=log, stderr=log, creationflags=0x08000000)
                    foreground_permission = desktop.grant_foreground_permission(child.pid)
                    dump(out / 'foreground-grant.json', dict(time=stamp(), process_id=child.pid,
                                                             **foreground_permission))
                    started, hung_since = time.monotonic(), None
                    capture_ready_announced = False
                    while child.poll() is None:
                        if (cfg.get('capture_hold_seconds', 0) and not capture_ready_announced
                                and (out / 'capture-ready.json').exists()):
                            print('CAPTURE_READY=' + str(out), flush=True)
                            capture_ready_announced = True
                        if (cfg.get('capture_script') and not capture_started
                                and (out / 'capture-ready.json').exists()
                                and not (out / 'capture-failed.json').exists()):
                            capture_started = True
                            try:
                                script = capture_script_path(cfg['capture_script'])
                                if sha(script) != cfg['capture_script_sha256']:
                                    raise RuntimeError('Capture script changed after preflight')
                                capture_log = (out / 'automatic-capture.log').open('w', encoding='utf-8')
                                capture_child = subprocess.Popen([sys.executable, '-B', str(script), str(out)],
                                    stdout=capture_log, stderr=capture_log, creationflags=0x08000000)
                                capture_spawned = True
                                dump(out / 'automatic-capture-process.json', dict(time=stamp(),
                                    pid=capture_child.pid, script=str(script), sha256=cfg['capture_script_sha256']))
                                desktop.grant_foreground_permission(capture_child.pid)
                            except Exception as error:
                                dump(out / 'capture-failed.json', dict(time=stamp(),
                                    stage='automatic_capture_start', error=repr(error)))
                        if capture_child is not None and capture_child.poll() is not None:
                            capture_exited_without_stop_request = True
                            capture_result = capture_child.returncode
                            capture_pid = json.loads((out / 'owned-process.json').read_text(encoding='utf-8'))['pid']
                            if capture_result != 0 or not capture_complete(out, capture_pid):
                                dump(out / 'capture-failed.json', dict(time=stamp(),
                                    stage='automatic_capture_exit', exit_code=capture_result,
                                    error='Automatic capture failed or omitted its completion receipt'))
                            else:
                                dump(out / 'capture-script-result.json', dict(time=stamp(),
                                    pid=capture_pid, exit_code=capture_result))
                            capture_child = None
                        ownership = out / 'owned-process.json'
                        if ownership.exists():
                            owned = json.loads(ownership.read_text(encoding='utf-8'))
                            alive = desktop.same_process(owned)
                            hung = alive and desktop.window_alive(owned) and bool(desktop.u.IsHungAppWindow(owned['hwnd']))
                            hung_since = (hung_since or time.monotonic()) if hung else None
                            with (out / 'monitor.jsonl').open('a', encoding='utf-8') as monitor:
                                monitor.write(json.dumps(dict(time=stamp(), alive=alive, hung=hung, process=desktop.process_metrics(owned['pid'])))+'\n')
                            if hung_since and time.monotonic() - hung_since > 30:
                                problem = 'persistent_unresponsive'
                        now = time.monotonic()
                        overrun = now - started - cfg['run_timeout']
                        if overrun > 0:
                            preparation = 0
                            if cfg.get('steam_scene'):
                                from steam_game import preparation_seconds
                                preparation = preparation_seconds(out, now)
                            if overrun > preparation:
                                problem = 'run_timeout'
                        if problem:
                            hang_capture_reason = problem
                            freeze_logs(cfg, out / 'watchdog-logs')
                            dump(out / 'watchdog.json', dict(time=stamp(), reason=problem))
                            break
                        time.sleep(.2 if cfg.get('capture_script') else 2)
            finally:
                # Keep file locks held through recovery, even if the worker or monitor raises.
                try:
                    if capture_child is not None:
                        capture_stop_errors = []

                        def note_capture_stop_error(stage, error):
                            nonlocal problem
                            problem = 'capture_stop_failed'
                            capture_stop_errors.append(dict(stage=stage, error=repr(error)))

                        def capture_is_alive():
                            try:
                                return capture_child.poll() is None
                            except Exception as error:
                                note_capture_stop_error('poll', error)
                                return True

                        def wait_for_capture(timeout, stage):
                            try:
                                capture_child.wait(timeout=timeout)
                            except subprocess.TimeoutExpired:
                                return False
                            except Exception as error:
                                note_capture_stop_error(stage, error)
                                return False
                            return not capture_is_alive()

                        def best_effort_capture_receipt(name, receipt):
                            try:
                                dump(out / name, receipt)
                            except Exception as error:
                                note_capture_stop_error('write_' + name, error)

                        capture_exited_without_stop_request = capture_exited_without_stop_request or not capture_is_alive()
                        if not capture_exited_without_stop_request:
                            best_effort_capture_receipt('capture-cancel.json',
                                dict(time=stamp(), reason='protected_runner_stopping'))
                            if not wait_for_capture(5, 'cancel_wait') and capture_is_alive():
                                try:
                                    capture_child.terminate()
                                except Exception as error:
                                    note_capture_stop_error('terminate', error)
                                if not wait_for_capture(5, 'terminate_wait') and capture_is_alive():
                                    try:
                                        capture_child.kill()
                                    except Exception as error:
                                        note_capture_stop_error('kill', error)
                                    if not wait_for_capture(5, 'kill_wait') and capture_is_alive():
                                        note_capture_stop_error('exit_unconfirmed',
                                            RuntimeError('Capture process remained alive after bounded stop'))

                            if capture_stop_errors:
                                best_effort_capture_receipt('capture-stop-error.json', dict(
                                    time=stamp(), capture_pid=capture_child.pid, errors=capture_stop_errors))
                            if capture_is_alive():
                                best_effort_capture_receipt('capture-intervention-required.json', dict(
                                    time=stamp(), capture_pid=capture_child.pid,
                                    state='waiting_with_original_file_locks_held'))
                                print('HUMAN_INTERVENTION_REQUIRED=' + str(out), flush=True)
                                while capture_is_alive():
                                    time.sleep(2)
                                best_effort_capture_receipt('capture-intervention-resolved.json', dict(
                                    time=stamp(), capture_pid=capture_child.pid, capture_process_exited=True))
                        elif capture_stop_errors:
                            best_effort_capture_receipt('capture-stop-error.json', dict(
                                time=stamp(), capture_pid=capture_child.pid, errors=capture_stop_errors))
                    capture_process_stopped = capture_child is None or not capture_is_alive()
                    if capture_log is not None:
                        capture_log.close()
                    if child and child.poll() is None:
                        try:
                            child.terminate()
                            child.wait(10)
                        except Exception as error:
                            problem = problem or 'worker_stop_failed'
                            dump(out / 'worker-stop-error.json', dict(time=stamp(), error=str(error)))
                            child.kill()
                            try:
                                child.wait(10)
                            except subprocess.TimeoutExpired:
                                pass
                finally:
                    if child and child.poll() is None:
                        dump(out / 'worker-intervention-required.json', dict(time=stamp(), worker_pid=child.pid,
                                                                            state='waiting_with_original_file_locks_held'))
                        print('HUMAN_INTERVENTION_REQUIRED=' + str(out), flush=True)
                        while child.poll() is None:
                            time.sleep(2)
                    owned = recovery_owner(cfg, out, owned, final)
                    if 'startup_attribution_error' in final:
                        problem = problem or 'startup_attribution_failed'
                    startup_deadline = pending_startup_deadline(out, owned)
                    if hang_capture_reason and owned:
                        try:
                            final['hang_evidence'] = dict(reason=hang_capture_reason,
                                **hang_evidence.capture(owned, out / 'hang-evidence'))
                        except Exception as error:
                            final['hang_evidence'] = dict(reason=hang_capture_reason,
                                status='failed', error=str(error))
                    for action in (
                        lambda: dump(out / 'recovery-modules.json', crash_evidence.modules(owned, lambda p: desktop.modules(p), cfg.get('required_module'))),
                        lambda: freeze_logs(cfg, out / 'pre-restore-logs'),
                        lambda: collect_crashes(crashes_before, out, cfg, owned),
                        lambda: crash_evidence.collect(cfg, out, final['started'], 'pre-restore'),
                    ):
                        try:
                            action()
                        except Exception as error:
                            final['diagnostic_error'] = str(error)
                            problem = problem or 'diagnostic_collection_failed'
                    capture_stopped = confirm_capture_shutdown(out, owned, capture_process_stopped, final)
                    if not capture_stopped:
                        problem = problem or 'capture_stop_failed'
                    recovery_method = recover_owned(cfg, out, owned, capture_stopped=capture_stopped)
                    game_exited = confirm_game_exit(cfg, out, owned, startup_deadline)

                    if recovery_method:
                        problem = problem or 'worker_left_owned_process'
                        final['protected_recovery_method'] = recovery_method
                        dump(out / 'recovery.json', dict(time=stamp(), reason=problem, method=recovery_method))
        guard_ok = True
    except BaseException as error:
        problem = problem or str(error)
        final.update(parent_error=str(error), parent_traceback=traceback.format_exc())
    finally:
        if mod_lease is not None:
            try:
                mod_lease.cleanup()
                dump(out / 'temporary-mod-restored.json', dict(time=stamp(), restored=True,
                    installed_by_runner=mod_installed_by_runner))
            except Exception as error:
                mod_restored = False
                problem = problem or 'temporary_mod_restore_failed'
                final['temporary_mod_restore_error'] = repr(error)
                dump(out / 'temporary-mod-restore-error.json', dict(time=stamp(), error=repr(error)))
        if (out / 'result.json').exists():
            try:
                data = json.loads((out / 'result.json').read_text(encoding='utf-8'))
                if not isinstance(data, dict) or data.get('result') not in ('passed', 'failed', 'calibrated'):
                    raise ValueError('Invalid worker result schema')
                final.update(data)
            except (OSError, ValueError) as error:
                problem = problem or 'invalid_worker_result'
                final['worker_receipt_error'] = str(error)
        elif not problem:
            problem = 'worker_failed_without_result'
        try:
            freeze_logs(cfg, out / 'final-logs')
            diagnostics = crash_evidence.collect(cfg, out, final['started'], 'post-exit')
            crashes = collect_crashes(crashes_before, out, cfg, owned)
            process_dumps = crash_evidence.owned_process_dumps(diagnostics, owned)
            if process_dumps:
                problem = problem or 'owned_process_crash_dump'
                final['owned_process_dumps'] = process_dumps
            if crashes:
                problem = problem or 'crash_report_created'
                final['crashes'] = crashes
                final['safe_exit'] = 'failed_crash_report_created'
        except Exception as error:
            problem = problem or 'diagnostic_collection_failed'
            final['diagnostic_error'] = str(error)
        originals_restored = guard_ok and mod_restored
        final.update(guard='verified_original_hashes_and_released' if originals_restored else 'failed',
                     finished=stamp())
        if problem or not originals_restored or (child and child.returncode):
            final.update(result='failed', parent_problem=problem)
        # A failed script can leave an independent ETW session alive. Its
        # shutdown proof and the script's own exit are both required.
        external_hold = (cfg.get('capture_hold_seconds') and not cfg.get('capture_script')
                         and (out / 'capture-ready.json').exists())
        external_stopped = not external_hold or (owned is not None and capture_complete(out, owned['pid']))
        collectors_stopped = (capture_stopped and external_stopped
                              and (not capture_spawned or capture_exited_without_stop_request))
        dump(out / 'guard-complete.json', dict(time=stamp(), verified=originals_restored,
             owned_process_exited=game_exited, collectors_stopped=collectors_stopped))
        dump(out / 'result.json', final)
        # The wrapper still owns deployment/INI restoration after this child returns.
        finish_artifacts(out, final, collectors_stopped=collectors_stopped,
                         game_exited=game_exited,
                         originals_restored=originals_restored and acceptance_parent is None)
    return final


def should_retry(final, scenario):
    if (scenario == 'calibrate' or final.get('guard') != 'verified_original_hashes_and_released'
            or final.get('crashes') or final.get('owned_process_dumps') or final.get('diagnostic_error')):
        return False
    if final.get('parent_problem'):
        return final['parent_problem'] in ('run_timeout', 'persistent_unresponsive')
    return final.get('error') in (
        'main_menu_timeout', 'startup_timeout: Steam did not produce a DX12 game window',
        'scene_load_timeout', 'save_selection_timeout', 'persistent_black_scene', 'suspected_frozen_scene')


def run_trials(cfg, out, retries):
    if retries not in range(3):
        raise ValueError('At most two automatic retries are allowed')
    attempts = []
    for number in range(retries + 1):
        if process_inventory(cfg['executable']) or process_inventory('CrashReporter.exe'):
            raise RuntimeError('Existing game or crash reporter; no safe retry')
        attempt_out = out if number == 0 else out / f'retry-{number}'
        final = run_attempt(cfg, attempt_out)
        attempts.append(dict(attempt=number, directory=str(attempt_out), result=final['result'],
                             error=final.get('error'), parent_problem=final.get('parent_problem')))
        dump(out / 'attempts.json', attempts)
        dump(out / 'suite-summary.json', dict(result=final['result'], attempts=attempts, finished=stamp()))
        print(json.dumps(final, ensure_ascii=False, indent=2), flush=True)
        if final['result'] != 'failed':
            return 0
        # Retry diagnosed transient failures only after recovery and file verification complete.
        if cfg.get('manual_ime_session') or not should_retry(final, cfg['scenario']):
            break
    return 1


@contextmanager
def runner_lock():
    directory = ROOT / 'artifacts/game-tests'
    directory.mkdir(parents=True, exist_ok=True)
    with (directory / '.runner.lock').open('a+b') as stream:
        stream.seek(0, 2)
        if not stream.tell():
            stream.write(b'0')
            stream.flush()
        stream.seek(0)
        try:
            msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError as error:
            raise RuntimeError('Another game-test runner holds the workspace lock') from error
        try:
            yield
        finally:
            stream.seek(0)
            msvcrt.locking(stream.fileno(), msvcrt.LK_UNLCK, 1)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--game', default='witcher3')
    parser.add_argument('--platform', default='steam')
    parser.add_argument('--target', type=Path)
    parser.add_argument('--output-root', type=Path, default=ROOT / 'artifacts/game-tests')
    parser.add_argument('--scenario', default='smoke', choices=['smoke', 'menu', 'calibrate'])
    parser.add_argument('--capture-hold-seconds', type=parse_capture_hold_seconds, default=0)
    parser.add_argument('--capture-script', type=Path,
                        help='Run a local capture script automatically when capture-ready is published')
    parser.add_argument('--manual-ime-session', action='store_true')
    parser.add_argument('--save')
    parser.add_argument('--preflight', action='store_true')
    parser.add_argument('--local-output-maintenance', action='store_true',
                        help='Only clean this run; shared budget maintenance happens outside protected installation')
    parser.add_argument('--update-preferences-receipt', type=Path, help=argparse.SUPPRESS)
    parser.add_argument('--addon-absent-control', action='store_true')
    parser.add_argument('--retries', type=int, choices=range(3), default=0,
                        help='Retries after a safely recovered failure (default: 0)')
    parser.add_argument('--worker', type=Path)
    args = parser.parse_args()
    filesystem_context = normal_process.require_normal_context()
    if args.update_preferences_receipt and (args.worker or args.scenario == 'calibrate' or args.retries):
        parser.error('Update preferences require a single protected acceptance game run')
    try:
        validate_capture_hold_scenario(args.scenario, args.capture_hold_seconds)
    except ValueError as error:
        parser.error(str(error))
    if args.worker:
        return worker(args.worker)
    try:
        validate_scenario_save(args.scenario, args.save)
    except ValueError as error:
        parser.error(str(error))
    if args.manual_ime_session and (args.scenario != 'menu' or not args.capture_hold_seconds or args.retries != 0):
        parser.error('--manual-ime-session requires menu, nonzero capture hold and --retries 0')
    if args.capture_script and (not args.capture_hold_seconds or args.manual_ime_session):
        parser.error('--capture-script requires nonzero capture hold and cannot use --manual-ime-session')
    script = capture_script_path(args.capture_script) if args.capture_script else None
    output_root = local_output_root(args.output_root)
    if not args.local_output_maintenance and not (args.update_preferences_receipt and args.preflight):
        output_lifecycle.maintain_workspace(ROOT)
    control_backend = 'desktop' if args.manual_ime_session else 'script'
    cfg = resolve_target(args.game, args.platform, args.save, args.addon_absent_control,
                         args.target, control_backend=control_backend)
    if 'update_preferences_fixture' in cfg:
        raise ValueError('Update preferences fixture must come from the active acceptance wrapper')
    if args.update_preferences_receipt:
        fixture = update_preferences_fixture(cfg, args.update_preferences_receipt, preflight=args.preflight)
        if not args.preflight:
            cfg['update_preferences_fixture'] = fixture
    cfg['scenario'] = args.scenario
    cfg['capture_hold_seconds'] = args.capture_hold_seconds
    cfg['manual_ime_session'] = args.manual_ime_session
    cfg['filesystem_context'] = filesystem_context
    if script:
        cfg.update(capture_script=str(script), capture_script_sha256=sha(script))
    if process_inventory(cfg['executable']):
        raise RuntimeError('A game session already exists; refusing to adopt or stop it')
    if process_inventory(Path(cfg['executable']).parent / 'crashreporter/CrashReporter.exe'):
        raise RuntimeError('An existing crash reporter blocks launch; preserve and dismiss it first')
    if args.preflight:
        cfg['ocr_executable'] = None
        print(json.dumps(dict(cfg, capture_outputs=output_lifecycle.game_capture_layout()),
                         ensure_ascii=False, indent=2))
        return 0
    cfg['ocr_executable'] = None if args.manual_ime_session else prepare_ocr(cfg, output_root)
    out = output_root / (datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ') + '-' + os.urandom(3).hex())
    try:
        return run_trials(cfg, out, args.retries)
    finally:
        # run_attempt still closes and maintains its own output; do not keep game
        # files temporarily installed while rewalking unrelated historical runs.
        if not args.local_output_maintenance:
            output_lifecycle.maintain_workspace(ROOT)

if __name__ == '__main__':
    if '--worker' in sys.argv:
        sys.exit(main())
    with runner_lock():
        sys.exit(main())
