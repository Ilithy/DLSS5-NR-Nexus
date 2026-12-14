"""Visual Continue route for the reviewed 4K Bridge Curse DX12 checkpoint."""
import ctypes
import math
from pathlib import Path
import time

from PIL import Image


CLIENT_SIZE = (3840, 2160)
CONTINUE_POINT = (220, 1020)
POLL_SECONDS = .22
# The selected row can match before the menu transition has finished.
# Keep checking the hovered menu under the original navigation deadline.
CONTINUE_HOVER_SECONDS = 2
REFERENCES = {
    "content-screen": ((30, 19, 130, 49), .80),
    "main-menu": ((7, 39, 21, 47), .88),
    # The left brick wall and doorway retain their structure when the light in
    # the far corridor varies.
    "checkpoint": ((4, 17, 44, 74), .90),
}


def _features(frame, region):
    pixels = frame.crop(region).tobytes()
    mean = sum(pixels) / len(pixels)
    centered = [pixel - mean for pixel in pixels]
    scale = math.sqrt(sum(pixel * pixel for pixel in centered)) or 1
    return [pixel / scale for pixel in centered]


def _thumbnail(frame):
    return frame.convert("L").resize((160, 90), Image.Resampling.LANCZOS)


def load_references(directory):
    """Read the three named full-client PNGs from the supplied D: directory."""
    root = Path(directory).resolve(strict=True)
    if root.drive.upper() != "D:" or not root.is_dir():
        raise ValueError("Bridge Curse references require a D: directory")
    templates = {}
    for stage, (region, _) in REFERENCES.items():
        path = (root / (stage + ".png")).resolve(strict=True)
        if path.parent != root:
            raise ValueError("Bridge Curse reference escaped its directory: " + stage)
        with Image.open(path) as frame:
            if frame.size != CLIENT_SIZE:
                raise ValueError("Bridge Curse reference must be a 3840x2160 client capture: " + stage)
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


def navigate(owner, output, references, deadline, event, *, tick=time.monotonic, sleep=time.sleep):
    """Use the already-owned foreground window and return confirmed scene evidence."""
    import desktop

    output = Path(output)
    probe = output / "latest.png"
    until = min(deadline, tick() + 31)
    content_sent = continued = False
    hovered_at = None
    last, consecutive = "unknown", 0
    scores = {}
    acknowledged_warnings = set()
    scene_focus_restored = False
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
        with Image.open(probe) as frame:
            stage, scores = classify(frame, references)
        if stage == "checkpoint" and (stats["dark_fraction"] >= .75 or stats["std_luma"] < 8):
            stage = "unknown"
        if stage != "main-menu":
            hovered_at = None
        consecutive = consecutive + 1 if stage == last else 1
        last = stage
        if tick() >= until:
            break
        if consecutive >= 2:
            if not continued and not content_sent and stage == "content-screen":
                probe.replace(output / "bridge-curse-content-screen.png")
                desktop.key(owner, "ENTER", seconds=.20, activate=False)
                content_sent = True
                until = min(until, tick() + 14)
                event("bridge_curse_navigation", state=stage, scores=scores)
            elif not continued and stage == "main-menu":
                if hovered_at is None:
                    desktop.park_cursor(owner, client_point=CONTINUE_POINT, activate=False)
                    hovered_at = tick()
                elif tick() - hovered_at >= CONTINUE_HOVER_SECONDS:
                    probe.replace(output / "bridge-curse-main-menu.png")
                    desktop.click(owner, *CONTINUE_POINT, activate=False)
                    continued = True
                    until = min(deadline, tick() + 27)
                    event("bridge_curse_navigation", state=stage, scores=scores)
            elif continued and stage == "checkpoint":
                desktop.require_foreground(owner, "Bridge Curse checkpoint confirmation")
                image = output / "bridge-curse-checkpoint.png"
                probe.replace(image)
                event("bridge_curse_navigation", state=stage, scores=scores)
                return dict(entry="main_menu_continue", evidence="known_checkpoint", image=image.name, scores=scores)
        sleep(min(POLL_SECONDS, max(0, until - tick())))
    phase = "checkpoint" if continued else "main menu"
    raise TimeoutError(f"Bridge Curse did not confirm {phase}; last observation: {last}, scores: {scores}")
