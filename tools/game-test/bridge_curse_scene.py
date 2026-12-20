"""Visual Continue route for the reviewed Bridge Curse checkpoint."""
import configparser
import ctypes
import math
from pathlib import Path
import re
import time

from PIL import Image, ImageStat


CLIENT_SIZE = (3840, 2160)
CONTINUE_POINT = (220, 1020)
POLL_SECONDS = .22
# The selected row can match before the menu transition has finished.
# Keep checking the hovered menu under the original navigation deadline.
CONTINUE_HOVER_SECONDS = 2
REFERENCES = {
    "content-screen": ((30, 19, 130, 49), .80),
    "main-menu": ((7, 39, 21, 47), .88),
    # Match the doorway, corridor lamp and lit floor tiles. The near left
    # pillar and foreground tiles change contrast with relighting. Exclude
    # both and the lower-right HUD, while retaining the lamp and its shadow.
    "checkpoint": ((52, 19, 149, 78), .90),
}
FSR_REFERENCES = {
    # The help strip survives the transition into the first settings tab.
    "settings-menu": ((42, 81, 116, 87), .80),
    # Exclude both the first and the FSR row, whose focus borders move.
    "graphics-menu": ((15, 23, 145, 55), .89),
    # Only the label and focus frame, independent of the current toggle.
    "fsr-on": ((13, 56, 49, 62), .84),
    "resume-menu": ((7, 59, 23, 66), .86),
}


def present_api(owner):
    """Device probes can span both APIs. Bind the verdict to this run's presents."""
    binary = Path(owner["path"]).parent
    ini = configparser.RawConfigParser(strict=False, allow_no_value=True)
    ini.read(binary / "ReShade.ini", encoding="utf-8-sig")
    base = ini.get("INSTALL", "BasePath", fallback="") or ""
    log = binary / base / "ReShade.log"
    if not log.is_file() or log.stat().st_mtime_ns // 100 + 116444736000000000 < owner["created"]:
        return None
    with log.open("rb") as stream:
        text = stream.read(32 * 1024 * 1024).decode("utf-8-sig", errors="replace")
    if ("into '" + owner["path"] + "'").casefold() not in text.partition("\n")[0].casefold():
        return None
    apis = set(re.findall(r"\bNR-VERDICT v\d+ .*?\bpresents=[1-9]\d* .*?\bapi=(d3d1[12])\b", text))
    return next(iter(apis)) if len(apis) == 1 else None


def _red(frame, region):
    red, green, _ = ImageStat.Stat(frame.crop(region).convert("RGB")).mean
    return red - green


def _continue_selected(frame):
    # To the right of the labels, only the selected row has a red band.
    first = _red(frame, (565, 1000, 655, 1036))
    second = _red(frame, (565, 1122, 655, 1158))
    return first > 50 and first - second > 35


def _fsr_state(frame):
    # Compare the red backgrounds of Off and On, excluding the text.
    difference = _red(frame, (2500, 1390, 2640, 1410)) - _red(frame, (1510, 1390, 1640, 1410))
    return "on" if difference > 10 else "off" if difference < -10 else "unknown"


def _focused(frame, top):
    # The selected row has a bright left-hand border.
    return ImageStat.Stat(frame.crop((325, top + 4, 330, top + 110)).convert("L")).mean[0] > 95


def _menu_stage(frame, references, step):
    if frame.size != CLIENT_SIZE:
        return "unknown", {}
    name = "graphics-menu" if step in ("focus", "enable") else step
    region, threshold = FSR_REFERENCES[name]
    gray = _thumbnail(frame)
    score = sum(a * b for a, b in zip(_features(gray, region), references[name], strict=True))
    scores = {name: score}
    if score < threshold or name == "resume-menu":
        return (name if score >= threshold else "unknown"), scores
    tab = _red(frame, (1150, 220, 1250, 305)) - _red(frame, (340, 220, 440, 305))
    if name == "settings-menu":
        return (name if tab < -20 else "unknown"), scores
    if tab <= 20:
        return "unknown", scores
    state = _fsr_state(frame)
    if step == "graphics-menu":
        if state == "on" or (state == "off" and _focused(frame, 404)):
            return "fsr-" + state, scores
    elif _focused(frame, 1364):
        region, threshold = FSR_REFERENCES["fsr-on"]
        scores["fsr-row"] = sum(a * b for a, b in zip(_features(gray, region), references["fsr-on"], strict=True))
        if scores["fsr-row"] >= threshold and (state == "on" or (step == "focus" and state == "off")):
            return "fsr-" + state, scores
    return "unknown", scores


def _features(frame, region):
    pixels = frame.crop(region).tobytes()
    mean = sum(pixels) / len(pixels)
    centered = [pixel - mean for pixel in pixels]
    scale = math.sqrt(sum(pixel * pixel for pixel in centered)) or 1
    return [pixel / scale for pixel in centered]


def _thumbnail(frame):
    return frame.convert("L").resize((160, 90), Image.Resampling.LANCZOS)


def load_references(directory, *, fsr2=False):
    """Read the named full-client PNGs from the supplied D: directory."""
    root = Path(directory).resolve(strict=True)
    if root.drive.upper() != "D:" or not root.is_dir():
        raise ValueError("Bridge Curse references require a D: directory")
    templates = {}
    stages = REFERENCES | FSR_REFERENCES if fsr2 else REFERENCES
    for stage, (region, _) in stages.items():
        path = (root / (stage + ".png")).resolve(strict=True)
        if path.parent != root:
            raise ValueError("Bridge Curse reference escaped its directory: " + stage)
        with Image.open(path) as frame:
            if frame.size != CLIENT_SIZE:
                raise ValueError("Bridge Curse reference must be a 3840x2160 client capture: " + stage)
            if stage == "fsr-on" and (_fsr_state(frame) != "on" or not _focused(frame, 1364)):
                raise ValueError("Bridge Curse requires a focused FSR 2.0 On reference")
            template = _features(_thumbnail(frame), region)
        if not any(template):
            raise ValueError("Bridge Curse reference lacks structure: " + stage)
        templates[stage] = template
    return templates


def classify(frame, references):
    """Require an unambiguous match to a reviewed menu or gameplay region."""
    if frame.size != CLIENT_SIZE:
        return "unknown", {}
    gray = _thumbnail(frame)
    scores = {
        stage: sum(a * b for a, b in zip(_features(gray, region), references[stage], strict=True))
        for stage, (region, _) in REFERENCES.items()
    }
    qualified = [stage for stage, (_, threshold) in REFERENCES.items() if scores[stage] >= threshold]
    return (qualified[0] if len(qualified) == 1 else "unknown"), scores


def _owned_foreground(owner, desktop, foreground):
    if foreground == owner["hwnd"]:
        return owner
    windows = [window for window in desktop.windows(owner["path"])
               if window["hwnd"] == foreground and
               all(window[key] == owner[key] for key in ("pid", "created", "path"))]
    return windows[0] if len(windows) == 1 else None


def _require_save_warning(window, desktop):
    captions = []
    # GetWindowTextW cannot reliably read a control owned by another
    # process. Only query this game's visible dialog children, with a
    # bounded WM_GETTEXT so a hung window cannot stall protected recovery.
    W = desktop.W
    send = desktop.u.SendMessageTimeoutW
    send.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM, W.UINT, W.UINT, ctypes.POINTER(ctypes.c_size_t)]
    send.restype = W.LPARAM
    wm_gettext, abort_if_hung = 0x000D, 0x0002

    @ctypes.WINFUNCTYPE(desktop.W.BOOL, desktop.W.HWND, desktop.W.LPARAM)
    def read_caption(hwnd, _):
        pid = W.DWORD()
        desktop.u.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value != window["pid"] or not desktop.u.IsWindowVisible(hwnd):
            return True
        caption = ctypes.create_unicode_buffer(256)
        count = ctypes.c_size_t()
        if send(hwnd, wm_gettext, len(caption), ctypes.addressof(caption), abort_if_hung, 150, ctypes.byref(count)):
            if 0 < count.value < len(caption):
                captions.append(caption.value)
        return True

    desktop.u.EnumChildWindows(window["hwnd"], read_caption, 0)
    if not any("储存设定档时发生异常" in caption for caption in captions):
        raise RuntimeError("Foreground dialog does not match the Bridge Curse protected-save warning")


def navigate(owner, output, references, deadline, event, *, fsr2=False, tick=time.monotonic, sleep=time.sleep):
    """Use the already-owned foreground window and return confirmed scene evidence."""
    import desktop

    output = Path(output)
    probe = output / "latest.png"
    until = min(deadline, tick() + 31)
    content_sent = continued = False
    confirm_at = None
    hovered_at = None
    last, consecutive = "unknown", 0
    scores = {}
    acknowledged_warnings = set()
    scene_focus_restored = False
    step = None
    receipt = {}
    client_size = None
    while tick() < until:
        foreground = desktop.u.GetForegroundWindow()
        active = _owned_foreground(owner, desktop, foreground)
        if active is None:
            if not continued or scene_focus_restored:
                raise RuntimeError("Foreground window is outside the owned Bridge Curse process")
            receipt = desktop.ensure_foreground(owner)
            scene_focus_restored = True
            event("bridge_curse_navigation", state="post-continue-foreground", activation=receipt)
            continue
        if active["hwnd"] != owner["hwnd"]:
            if active["hwnd"] not in acknowledged_warnings:
                dialog = output / "bridge-curse-dialog.png"
                desktop.capture(active, dialog, activate=False)
                _require_save_warning(active, desktop)
                dialog.replace(output / "bridge-curse-save-warning.png")
                desktop.key(active, "ENTER", seconds=.20, activate=False)
                acknowledged_warnings.add(active["hwnd"])
                event("bridge_curse_navigation", state="protected-save-warning", hwnd=active["hwnd"])
            sleep(min(POLL_SECONDS, max(0, until - tick())))
            continue
        stats = desktop.capture(owner, probe, activate=False)
        with Image.open(probe) as capture:
            # Exclusive 1080p without an upscaler changes the desktop mode.
            # Match the same reference regions, but keep clicks in client pixels.
            if client_size != capture.size:
                client_size = capture.size
                last, consecutive, hovered_at, confirm_at = "unknown", 0, None, None
            small = client_size == (1920, 1080) and not fsr2
            frame = capture.resize(CLIENT_SIZE, Image.Resampling.BILINEAR) if small else capture
            continue_point = tuple(value // 2 for value in CONTINUE_POINT) if small else CONTINUE_POINT
            stage, scores = _menu_stage(frame, references, step) if step else classify(frame, references)
            if confirm_at is not None and (stage != "main-menu" or not _continue_selected(frame)):
                confirm_at = None
        if stage == "checkpoint" and (stats["dark_fraction"] >= .75 or stats["std_luma"] < 8):
            stage = "unknown"
        if stage != "main-menu":
            hovered_at = None
        consecutive = consecutive + 1 if stage == last else 1
        last = stage
        if tick() >= until:
            break
        if consecutive >= 2:
            if step and stage != "unknown":
                event("bridge_curse_navigation", state=stage, step=step, scores=scores)
                consecutive = 0
                if stage == "settings-menu":
                    probe.replace(output / "bridge-curse-settings-menu.png")
                    desktop.click(owner, 1470, 279, activate=False)
                    step = "graphics-menu"
                elif stage == "fsr-off" and step == "graphics-menu":
                    receipt["initial"] = "off"
                    probe.replace(output / "bridge-curse-fsr-off.png")
                    for _ in range(6):
                        if tick() >= until:
                            raise TimeoutError("Bridge Curse FSR navigation expired")
                        desktop.key(owner, "S", seconds=.16, activate=False)
                        sleep(.07)
                    step = "focus"
                elif stage == "fsr-off" and step == "focus":
                    probe.replace(output / "bridge-curse-fsr-focused.png")
                    desktop.key(owner, "D", seconds=.19, activate=False)
                    step = "enable"
                elif stage == "fsr-on":
                    image = output / "bridge-curse-fsr-on.png"
                    probe.replace(image)
                    receipt.setdefault("initial", "on")
                    receipt.update(final="on", changed_by_key=step == "enable", image=image.name)
                    desktop.key(owner, "ESC", seconds=.20, activate=False)
                    step = "resume-menu"
                elif stage == "resume-menu":
                    probe.replace(output / "bridge-curse-resume-menu.png")
                    desktop.park_cursor(owner, client_point=CONTINUE_POINT, activate=False)
                    step = None
                    until = min(deadline, tick() + 14)
            elif not continued and not content_sent and stage == "content-screen":
                probe.replace(output / "bridge-curse-content-screen.png")
                desktop.key(owner, "ENTER", seconds=.20, activate=False)
                content_sent = True
                until = min(until, tick() + 14)
                event("bridge_curse_navigation", state=stage, scores=scores)
            elif not continued and stage == "main-menu":
                if hovered_at is None:
                    desktop.park_cursor(owner, client_point=continue_point, activate=False)
                    hovered_at = tick()
                elif tick() - hovered_at >= CONTINUE_HOVER_SECONDS:
                    if fsr2 and not receipt:
                        probe.replace(output / "bridge-curse-before-settings.png")
                        desktop.click(owner, 270, 1506, activate=False)
                        step = "settings-menu"
                        until = min(deadline, tick() + 26)
                        continue
                    probe.replace(output / "bridge-curse-main-menu.png")
                    desktop.click(owner, *continue_point, activate=False)
                    continued = True
                    confirm_at = tick() + 3
                    until = min(deadline, tick() + 27)
                    event("bridge_curse_navigation", state=stage, scores=scores)
            elif continued and confirm_at is not None and tick() >= confirm_at:
                # With a smaller exclusive backbuffer the pointer can miss
                # the item. Only confirm a continuously selected Continue.
                confirm_at = None
                desktop.key(owner, "ENTER", seconds=.20, activate=False)
                event("bridge_curse_navigation", state="confirm-selected-continue", scores=scores)
            elif continued and stage == "checkpoint":
                desktop.require_foreground(owner, "Bridge Curse checkpoint confirmation")
                image = output / "bridge-curse-checkpoint.png"
                probe.replace(image)
                event("bridge_curse_navigation", state=stage, scores=scores)
                scene = dict(entry="main_menu_continue", evidence="known_checkpoint", image=image.name, scores=scores)
                if fsr2:
                    scene["fsr2"] = receipt
                return scene
        sleep(min(POLL_SECONDS, max(0, until - tick())))
    phase = step or ("checkpoint" if continued else "main menu")
    raise TimeoutError(f"Bridge Curse did not confirm {phase}; last observation: {last}, scores: {scores}")
