"""Capture original-window VFG timing during the protected gameplay hold."""

from contextlib import contextmanager
import csv
import ctypes as ct
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import uuid

import camera_sweep
import desktop
import runner
from static_capture import context, integer, read

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dev_control import Client


PROVIDERS = (
    "{CA11C036-0102-4A2D-A6AD-F03CFED5D3C9} 0x2 5\n"  # DXGI
    "{802EC45A-1E99-4B83-9920-87C98277BA9D} 0x8000001 5\n"  # DxgKrnl
    "{8C416C79-D49B-4F01-A467-E56D3AA8234C} 0x100000000000 4\n"  # Win32k
    "{9E9BBA3C-2E38-40CB-99F4-9E8281425164} 0x1 4\n"  # DWM-Core
    "{C00E8F13-A380-4F1C-B763-765F852B4E1F} 0xffffffffffffffff 5\n"  # Nexus
    "{87F2230C-53B5-43B5-8EE0-106D7A6A62DD} 0xffffffffffffffff 5\n"
)
PHASES = (3, 0, 2, 4)
OUTPUT_FPS_KEY = "NRIndependentFGOutputFps"
PIXEL_MS = 4200
PIXEL_BASELINE_SECONDS = .25
FIRST_TURN_SAMPLE_SECONDS = .45
TRACE_NOT_FOUND = 0x80300002  # PLA_E_DCS_NOT_FOUND
TRACE_STOP_TRANSIENT = 0x80071068


def clock(name="QueryPerformanceCounter"):
    value = ct.c_longlong()
    if not getattr(desktop.k, name)(ct.byref(value)):
        raise ct.WinError(ct.get_last_error())
    return value.value


def trace_limit_mib(options, stage_count):
    default = max(384, 256 * stage_count) if stage_count > 2 else 384
    return integer(options.get("trace_limit_mib", default), "trace_limit_mib", 1, 0xFFFFFFFF)


def trace_command(out, label, *args):
    logman = Path(os.environ["SystemRoot"]) / "System32/logman.exe"
    result = subprocess.run([str(logman), *args], cwd=out, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=12, creationflags=subprocess.CREATE_NO_WINDOW)
    (out / f"vfg-etw-{label}.log").write_bytes(result.stdout)
    return result


def trace_query_matches(data, session, out):
    # logman localizes the labels. Compare complete field values in the
    # requested session, including the directory and the exact ETL filename.
    expected = (session, str(out), str(out / "vfg-display.etl"))
    for encoding in ("utf-8", "oem"):
        values = [row.partition(":")[2].strip().casefold()
                  for row in data.decode(encoding, "replace").splitlines()]
        if all(values.count(value.casefold()) == 1 for value in expected):
            return True
    return False


def ensure_trace_stopped(out, owner, *, expected_session=None):
    """Reap only this run's trace, including after the capture process failed."""
    intent_path = out / "vfg-trace-intent.json"
    intent = read(intent_path)
    session = intent["session"]
    if (not owner or not re.fullmatch(r"NexusVfg-[0-9a-f]{32}", session)
            or (expected_session is not None and session != expected_session)
            or any(intent[key] != owner[key] for key in ("pid", "created", "hwnd", "path"))
            or Path(intent["etl"]) != out / "vfg-display.etl"):
        raise RuntimeError("VFG trace intent does not match this game and capture directory")
    proof = dict(session=session, pid=owner["pid"], intent_sha256=runner.sha(intent_path),
                 final_query_code=TRACE_NOT_FOUND)
    closed = out / "vfg-trace-closed.json"
    if expected_session is None and closed.is_file():
        recorded = read(closed)
        if all(recorded.get(key) == value for key, value in proof.items()):
            return
    prefix = "recovery-" if expected_session is None else ""
    stops = []
    for attempt in range(4):
        if attempt:
            time.sleep(.2)
        label = ("query", "closed", "closed-2", "closed-3")[attempt]
        query = trace_command(out, prefix + label, "query", session, "-ets")
        if query.returncode & 0xFFFFFFFF == TRACE_NOT_FOUND:
            runner.dump(closed, dict(**proof, stop_codes=stops, recovered=bool(prefix)))
            return
        # logman can report the same transient WMI error on query as on stop.
        # Spend the existing retry budget without acting on an unverified trace.
        if query.returncode & 0xFFFFFFFF == TRACE_STOP_TRANSIENT and attempt < 3:
            continue
        query.check_returncode()
        if not trace_query_matches(query.stdout, session, out) or runner.sha(intent_path) != proof["intent_sha256"]:
            raise RuntimeError("VFG trace session, output path or intent changed before stop")
        if attempt == 3 or (stops and stops[-1] not in (0, TRACE_STOP_TRANSIENT)):
            raise RuntimeError(f"VFG trace remains active after stop codes {stops}")
        label = "stop" if not attempt else f"stop-{attempt + 1}"
        stop = trace_command(out, prefix + label, "stop", session, "-ets")
        # A failed stop may already have closed the session. Always query it
        # before deciding whether to retry, and recheck ownership each time.
        stops.append(stop.returncode & 0xFFFFFFFF)


@contextmanager
def trace(out, owner, size_mib):
    etl = out / "vfg-display.etl"
    providers = out / "vfg-providers.txt"
    providers.write_text(PROVIDERS, encoding="ascii")
    session = "NexusVfg-" + uuid.uuid4().hex
    receipt = dict(session=session, **owner, qpc_frequency=clock("QueryPerformanceFrequency"),
                   providers_sha256=runner.sha(providers), etl=str(etl), size_limit_mib=size_mib)
    runner.dump(out / "vfg-trace-intent.json", receipt)

    started = False
    try:
        trace_command(out, "start", "create", "trace", session, "-ets", "-o", str(etl), "-f", "bin",
                      "-ct", "perf", "-bs", "128", "-nb", "32", "128", "-max", str(size_mib),
                      "-pf", str(providers)).check_returncode()
        started = True
        receipt["start_qpc"] = clock()
        yield receipt
    finally:
        receipt["end_qpc"] = clock()
        ensure_trace_stopped(out, owner, expected_session=session)
        receipt["stopped"] = True
        if started and etl.is_file() and etl.stat().st_size:
            receipt["etl_sha256"] = runner.sha(etl)
        runner.dump(out / "vfg-capture-receipt.json", receipt)


def capture_arms(options):
    phases = options.get("multipliers", PHASES)
    if not isinstance(phases, (list, tuple)) or not phases or not any(phases) or any(
            type(phase) is not int or phase not in PHASES for phase in phases):
        raise ValueError("VFG capture multipliers must include a supported generation mode")
    if "cap_fps_by_multiplier" in options:
        limits = options["cap_fps_by_multiplier"]
        if "cap_fps" in options or not isinstance(limits, dict) or not limits:
            raise ValueError("Specify one set of per-multiplier VFG output limits")
        supported = {str(phase) for phase in phases if phase}
        if not limits.keys() <= supported or len(set(phases)) != len(phases):
            raise ValueError("Each output-limit comparison needs one matching multiplier")
        arms = []
        for phase in phases:
            arms.append((phase, 0))
            caps = limits.get(str(phase), [])
            if not isinstance(caps, list):
                raise ValueError("Expected an array of output limits for this multiplier")
            values = [integer(value, "output FPS", 1, 1_000_000) for value in caps]
            if len(set(values)) != len(values):
                raise ValueError("Repeated output limits would overwrite the same pixel evidence")
            arms.extend((phase, value) for value in values)
        return arms
    if "cap_fps" not in options:
        return [(multiplier, None) for multiplier in phases]
    cap = integer(options["cap_fps"], "vfg_capture.cap_fps", 1, 1_000_000)
    if phases.count(4) != 1:
        raise ValueError("VFG cap comparison requires exactly one uncapped 4x arm")
    arms = [(multiplier, 0) for multiplier in phases]
    arms.insert(phases.index(4) + 1, (4, cap))
    return arms


def selected_phase(client, multiplier, check, output_fps=None):
    def set_value(key, value):
        check()
        result = client.set(key, value)
        if result.get("ok") is not True:
            raise RuntimeError(f"VFG phase change failed: {key}: {result.get('reason') or result.get('code')}")
        return result

    changes = []
    until = time.monotonic() + 9
    check()
    observed = client.status()["state"]
    while observed.get("reason") in {"runtime_busy", "configuration_changed"} and time.monotonic() < until:
        time.sleep(.06)
        check()
        observed = client.status()["state"]
    saved = observed.get("settings", {})
    vfg = observed.get("nvidia_vfg") or {}
    if output_fps is not None:
        if OUTPUT_FPS_KEY not in saved:
            raise RuntimeError("DEV candidate does not expose the common VFG output limit")
        if saved[OUTPUT_FPS_KEY] != output_fps:
            changes.append(set_value(OUTPUT_FPS_KEY, output_fps))
    if multiplier and vfg.get("multiplier") != multiplier:
        changes.append(set_value("NRIndependentVFGMultiplier", multiplier))
    if saved.get("NRIndependentFG") != int(multiplier != 0):
        changes.append(set_value("NRIndependentFG", int(multiplier != 0)))
    while True:
        check()
        state = client.status()["state"]
        vfg = state.get("nvidia_vfg") or {}
        cap_matches = output_fps is None or state.get("settings", {}).get(OUTPUT_FPS_KEY) == output_fps
        if cap_matches and (not multiplier or (vfg.get("model") == 1 and vfg.get("multiplier") == multiplier
                                               and vfg.get("availability") == 2)):
            return changes, state
        if time.monotonic() >= until:
            raise TimeoutError(f"VFG arm {multiplier}x, output FPS {output_fps}, did not become ready: {vfg}")
        time.sleep(.10)


def movement(owner, check):
    events = []
    for delta in (180, -180):
        for pulse in range(3):
            check()
            before = clock()
            desktop.move_camera(owner, delta, 0)
            events.append(dict(dx=delta, begin_qpc=before, end_qpc=clock()))
            # Isolate the first input in each direction before the fast-turn pulses.
            time.sleep(FIRST_TURN_SAMPLE_SECONDS if pulse == 0 else .07)
        time.sleep(.3)
    return events


def sample_pixels(sampler, folder, owner, check):
    if sampler is None:
        return movement(owner, check), "not_requested"
    folder.mkdir()
    argv = [str(sampler), str(owner["hwnd"]), str(owner["pid"]), str(owner["created"]), str(folder),
            str(PIXEL_MS), "0", "0", "0"]
    with (folder / "sampler.log").open("wb") as log:
        child = subprocess.Popen(argv, cwd=folder, stdout=log, stderr=subprocess.STDOUT,
                                 creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            while not (folder / "capture.ready").is_file():
                check()
                if child.poll() is not None:
                    return movement(owner, check), f"stopped_before_capture:{child.returncode}"
                time.sleep(.02)
            # The sampler publishes readiness before it acquires a frame.
            # Give it part of the existing pixel window to capture the pre-turn view.
            before_turn = time.monotonic() + PIXEL_BASELINE_SECONDS
            pixels = folder / "frames.bin"
            while child.poll() is None and time.monotonic() < before_turn:
                check()
                if pixels.is_file() and pixels.stat().st_size > 0:
                    break
                time.sleep(.02)
            events = movement(owner, check)
            while child.poll() is None:
                check()
                time.sleep(.04)
            if child.returncode or not (folder / "capture-complete.txt").is_file():
                return events, f"incomplete_capture:{child.returncode}"
            with (folder / "frames.csv").open(newline="", encoding="ascii") as index:
                baseline = any(
                    row["protected_masked"] == "0"
                    and 0 < int(row["last_present_qpc"]) <= int(row["copy_done_qpc"]) < events[0]["begin_qpc"]
                    for row in csv.DictReader(index)
                )
            return events, ("captured" if baseline else "missing_pre_turn_frame")
        finally:
            if child.poll() is None:
                (folder / "capture.stop").touch()
                try:
                    child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=3)


def runtime_modules(owner, expected):
    directory = Path(owner["path"]).parent
    mapped = {Path(path).resolve() for path in desktop.modules(owner)}
    if any("optiscaler" in str(path).casefold() or path == directory / "version.dll" for path in mapped):
        raise RuntimeError("A competing frame-generation loader is mapped")
    receipts = {}
    for relative, digest in expected.items():
        path = (directory / relative).resolve(strict=True)
        if path not in mapped or runner.sha(path).lower() != digest.lower():
            raise RuntimeError(f"VFG capture could not confirm the loaded {path.name}")
        receipts[relative] = {"path": str(path), "sha256": digest}
    return receipts


def capture(run):
    out, owner, _, remaining = context(run, __file__, static_budget=False)
    camera_sweep.verify_scene(out, owner)
    deadline = time.monotonic() + remaining - 12
    target = read(out / "target.json")
    options = target.get("vfg_capture", {})
    arms = capture_arms(options)
    sampler = None
    if "pixel_sampler" in options:
        sampler = Path(options["pixel_sampler"]).resolve(strict=True)
        if sampler.drive.upper() != "D:" or runner.sha(sampler).lower() != options["pixel_sampler_sha256"].lower():
            raise RuntimeError("VFG pixel sampler differs from the sealed input")
    pixel_root = out / runner.output_lifecycle.CAPTURE_REVIEW
    pixel_root.mkdir(exist_ok=True)
    client = Client(owner["pid"], str(owner["created"]), timeout=2)

    def check():
        if time.monotonic() >= deadline or (out / "capture-cancel.json").is_file():
            raise TimeoutError("VFG gameplay hold ended")
        desktop.require_foreground(owner, "VFG capture")

    check()
    rows = []
    capped_rows = []
    mapped = False
    with trace(out, owner, trace_limit_mib(options, len(arms))) as receipt:
        for multiplier, output_fps in arms:
            changes, beginning = selected_phase(client, multiplier, check, output_fps)
            if multiplier and not mapped:
                runner.dump(out / "vfg-mapped-modules.json", runtime_modules(owner, options.get("runtime_sha256", {})))
                mapped = True
            time.sleep(.35)
            check()
            start = clock()
            pixel_name = f"vfg-{multiplier}-cap-{output_fps}" if output_fps else f"vfg-{multiplier}"
            inputs, pixel_status = sample_pixels(sampler, pixel_root / pixel_name, owner, check)
            end = clock()
            check()
            after = client.status()["state"]
            row = dict(multiplier=multiplier, start_qpc=start, end_qpc=end, input=inputs, pixels=pixel_status,
                       requests=changes, before=beginning, after=after)
            if output_fps is not None:
                row["output_fps"] = output_fps
                row["output_fps_setting_held"] = after.get("settings", {}).get(OUTPUT_FPS_KEY) == output_fps
            if output_fps:
                baseline = rows[-1]
                generations = [(state.get("nvidia_vfg") or {}).get("presenter_generation")
                               for state in (baseline["before"], baseline["after"], beginning, after)]
                row["baseline_start_qpc"] = baseline["start_qpc"]
                row["same_presenter_generation"] = bool(generations[0]) and len(set(generations)) == 1
                if "cap_fps_by_multiplier" in options:
                    capped_rows.append(row)
                    runner.dump(out / "vfg-cap-stages.json", capped_rows)
                else:
                    runner.dump(out / "vfg-cap-stage.json", row)
            else:
                rows.append(row)
                runner.dump(out / "vfg-stages.json", rows)
    if not receipt.get("etl_sha256"):
        raise RuntimeError("VFG unified ETL is missing")
    runner.dump(out / "capture-complete.json", {"pid": owner["pid"], "completed": True})


if __name__ == "__main__":
    capture(Path(sys.argv[1]))
