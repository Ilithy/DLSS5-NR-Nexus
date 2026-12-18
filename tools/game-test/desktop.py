"""Small Windows desktop adapter. No injection, hooks, or game-memory reads."""
import ctypes as C
from ctypes import wintypes as W
import os
import time
from pathlib import Path
from PIL import ImageGrab, ImageStat

u = C.WinDLL('user32', use_last_error=True)
k = C.WinDLL('kernel32', use_last_error=True)
u.SetProcessDpiAwarenessContext.argtypes = [W.HANDLE]
u.SetProcessDpiAwarenessContext(C.c_void_p(-4))
k.OpenProcess.argtypes = [W.DWORD, W.BOOL, W.DWORD]
k.OpenProcess.restype = W.HANDLE
k.CloseHandle.argtypes = [W.HANDLE]
k.QueryFullProcessImageNameW.argtypes = [W.HANDLE, W.DWORD, W.LPWSTR, C.POINTER(W.DWORD)]
u.GetForegroundWindow.restype = W.HWND
u.AllowSetForegroundWindow.argtypes = [W.DWORD]
u.AllowSetForegroundWindow.restype = W.BOOL
u.IsHungAppWindow.argtypes = [W.HWND]
u.PostMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
u.SetForegroundWindow.argtypes = [W.HWND]
u.GetClientRect.argtypes = [W.HWND, C.POINTER(W.RECT)]
u.ClientToScreen.argtypes = [W.HWND, C.POINTER(W.POINT)]
u.GetWindowThreadProcessId.argtypes = [W.HWND, C.POINTER(W.DWORD)]
u.GetWindowThreadProcessId.restype = W.DWORD
u.GetKeyboardLayout.argtypes = [W.DWORD]
u.GetKeyboardLayout.restype = C.c_void_p
u.LoadKeyboardLayoutW.argtypes = [W.LPCWSTR, W.UINT]
u.LoadKeyboardLayoutW.restype = C.c_void_p
u.SystemParametersInfoW.argtypes = [W.UINT, W.UINT, C.c_void_p, W.UINT]
u.SystemParametersInfoW.restype = W.BOOL
u.IsWindowVisible.argtypes = [W.HWND]
u.IsWindow.argtypes = [W.HWND]
u.ShowWindow.argtypes = [W.HWND, C.c_int]
u.IsIconic.argtypes = [W.HWND]
u.AttachThreadInput.argtypes = [W.DWORD, W.DWORD, W.BOOL]
u.BringWindowToTop.argtypes = [W.HWND]
k.GetProcessTimes.argtypes = [W.HANDLE] + [C.POINTER(W.FILETIME)] * 4
k.WaitForSingleObject.argtypes = [W.HANDLE, W.DWORD]
k.WaitForSingleObject.restype = W.DWORD
k.TerminateProcess.argtypes = [W.HANDLE, W.UINT]
QUERY_SYNC = 0x1000 | 0x100000

class ForegroundActivationDenied(RuntimeError):
    def __init__(self, message, diagnostics=None):
        super().__init__(message)
        self.diagnostics = diagnostics

class WindowDestroyed(RuntimeError):
    """The target HWND no longer exists, independently of process ownership."""

def window_exists(hwnd):
    return bool(u.IsWindow(hwnd))

def _window_failure(window, error):
    if not window_exists(window['hwnd']):
        return WindowDestroyed(str(error))
    return error

def _running(handle):
    status = k.WaitForSingleObject(handle, 0)
    if status == 0x102:
        return True
    if status == 0:
        return False
    raise C.WinError(C.get_last_error())

def _metrics(handle):
    if not _running(handle):
        return None
    created, exited, kernel, user = (W.FILETIME() for _ in range(4))
    if not k.GetProcessTimes(handle, C.byref(created), C.byref(exited), C.byref(kernel), C.byref(user)):
        raise C.WinError(C.get_last_error())
    value = lambda f: (f.dwHighDateTime << 32) | f.dwLowDateTime
    if value(exited) or not _running(handle):
        return None
    return dict(created=value(created), cpu_seconds=(value(kernel)+value(user))/1e7)

def _path(handle):
    buf, size = C.create_unicode_buffer(32768), W.DWORD(32768)
    return buf.value if k.QueryFullProcessImageNameW(handle, 0, buf, C.byref(size)) else None

def _same_handle(handle, window):
    metrics = _metrics(handle)
    if not metrics or metrics['created'] != window['created']:
        return False
    path = _path(handle)
    if path is None:
        error = C.get_last_error()
        if not _running(handle):
            return False
        raise C.WinError(error)
    return path == window['path'] and _running(handle)

def process_metrics(pid):
    h = k.OpenProcess(QUERY_SYNC, False, pid)
    if not h:
        error = C.get_last_error()
        if error == 87:
            return None
        raise C.WinError(error)
    try:
        return _metrics(h)
    finally:
        k.CloseHandle(h)

def same_process(window):
    h = k.OpenProcess(QUERY_SYNC, False, window['pid'])
    if not h:
        error = C.get_last_error()
        if error == 87:
            return False
        raise C.WinError(error)
    try:
        return _same_handle(h, window)
    finally:
        k.CloseHandle(h)

def window_alive(window):
    """Check HWND existence, ownership, and the recorded process identity."""
    if not window_exists(window['hwnd']):
        return False
    pid = W.DWORD()
    if not (u.GetWindowThreadProcessId(window['hwnd'], C.byref(pid))
            and pid.value == window['pid'] and same_process(window)):
        return False
    # Recheck ownership after the potentially slower process query.
    return bool(window_exists(window['hwnd'])
                and u.GetWindowThreadProcessId(window['hwnd'], C.byref(pid))
                and pid.value == window['pid'])

def _layout_language_id(layout):
    return int(layout) & 0x3ff

def is_english_input_language(layout):
    return _layout_language_id(layout) == 0x09

def input_language_for_window(window):
    """Return the HKL used by a verified window's owning UI thread."""
    pid = W.DWORD()
    thread = u.GetWindowThreadProcessId(window['hwnd'], C.byref(pid))
    if not thread or pid.value != window['pid']:
        raise RuntimeError('Target window identity changed while reading input language')
    layout = u.GetKeyboardLayout(thread)
    if not layout:
        raise C.WinError(C.get_last_error())
    return int(layout)

def _default_input_language():
    layout = C.c_void_p()
    if not u.SystemParametersInfoW(0x0059, 0, C.byref(layout), 0):
        raise C.WinError(C.get_last_error())
    return int(layout.value or 0)

def activate_english_input_language():
    """Set the session default and current foreground window to US English."""
    before_default = _default_input_language()
    hwnd = u.GetForegroundWindow()
    if not hwnd:
        raise RuntimeError('No foreground window for input-language preflight')
    pid = W.DWORD()
    thread = u.GetWindowThreadProcessId(hwnd, C.byref(pid))
    if not thread:
        raise C.WinError(C.get_last_error())
    before_foreground = u.GetKeyboardLayout(thread)
    if not before_foreground:
        raise C.WinError(C.get_last_error())

    english = u.LoadKeyboardLayoutW('00000409', 0)
    if not english:
        raise C.WinError(C.get_last_error())
    english = int(english)
    layout = C.c_void_p(english)
    if not u.SystemParametersInfoW(0x005A, 0, C.byref(layout), 0x0002):
        raise C.WinError(C.get_last_error())

    if not u.PostMessageW(hwnd, 0x0050, 0, english):
        raise C.WinError(C.get_last_error())
    deadline = time.monotonic() + 1
    after_foreground = 0
    while time.monotonic() < deadline:
        if u.GetForegroundWindow() != hwnd:
            raise RuntimeError('Foreground window changed during input-language preflight')
        after_foreground = u.GetKeyboardLayout(thread)
        if after_foreground and is_english_input_language(after_foreground):
            break
        time.sleep(.02)
    after_default = _default_input_language()
    if (not after_foreground or not is_english_input_language(after_foreground)
            or not is_english_input_language(after_default)):
        raise RuntimeError('Windows did not activate English as the session input language')
    return dict(default_before=before_default, default_after=after_default,
                foreground_hwnd=int(hwnd), foreground_pid=pid.value, foreground_thread=thread,
                foreground_before=int(before_foreground), foreground_after=int(after_foreground))

def process_path(pid):
    h = k.OpenProcess(0x1000, False, pid)
    if not h:
        return None
    try:
        return _path(h)
    finally:
        k.CloseHandle(h)

def windows(exe=None):
    result = []
    callback_type = C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    def callback(hwnd, _):
        pid = W.DWORD()
        u.GetWindowThreadProcessId(hwnd, C.byref(pid))
        path = process_path(pid.value)
        if path and u.IsWindowVisible(hwnd) and (exe is None or Path(path) == Path(exe)):
            title = C.create_unicode_buffer(1024)
            u.GetWindowTextW(hwnd, title, 1024)
            metrics = process_metrics(pid.value)
            if metrics:
                result.append(dict(hwnd=int(hwnd), pid=pid.value, path=path, title=title.value, created=metrics['created']))
        return True
    u.EnumWindows(callback_type(callback), 0)
    return result

def activate(window):
    deadline = time.monotonic() + 8
    attempts = 0
    first_attempt = last_attempt = None
    while time.monotonic() < deadline:
        if not window_alive(window):
            raise _window_failure(window, RuntimeError('Target window disappeared or process identity changed'))
        foreground = u.GetForegroundWindow()
        if foreground == window['hwnd']:
            return dict(result='already_foreground', foreground_hwnd=int(foreground))
        foreground_pid = W.DWORD()
        thread = u.GetWindowThreadProcessId(foreground, C.byref(foreground_pid)) if foreground else 0
        current = k.GetCurrentThreadId()
        attach_error = None
        attached = False
        if thread and thread != current:
            C.set_last_error(0)
            attached = bool(u.AttachThreadInput(current, thread, True))
            if not attached:
                attach_error = C.get_last_error()
        try:
            minimized = bool(u.IsIconic(window['hwnd']))
            if minimized:
                u.ShowWindow(window['hwnd'], 9)
            C.set_last_error(0)
            brought_to_top = bool(u.BringWindowToTop(window['hwnd']))
            bring_error = None if brought_to_top else C.get_last_error()
            C.set_last_error(0)
            set_foreground = bool(u.SetForegroundWindow(window['hwnd']))
            set_foreground_error = None if set_foreground else C.get_last_error()
        finally:
            detach_result = None
            if attached:
                C.set_last_error(0)
                detach_result = bool(u.AttachThreadInput(current, thread, False))
        after = u.GetForegroundWindow()
        after_pid = W.DWORD()
        after_thread = u.GetWindowThreadProcessId(after, C.byref(after_pid)) if after else 0
        attempts += 1
        diagnostic = dict(attempt=attempts, caller_pid=os.getpid(), caller_thread=current,
            foreground_before=dict(hwnd=int(foreground or 0), pid=foreground_pid.value, thread=thread),
            foreground_after=dict(hwnd=int(after or 0), pid=after_pid.value, thread=after_thread),
            target=dict(hwnd=window['hwnd'], pid=window['pid'], visible=bool(u.IsWindowVisible(window['hwnd'])),
                        minimized=minimized),
            attach_thread_input=attached, attach_error=attach_error,
            bring_to_top=brought_to_top, bring_error=bring_error,
            set_foreground=set_foreground, set_foreground_error=set_foreground_error,
            detach_thread_input=detach_result)
        first_attempt = first_attempt or diagnostic
        last_attempt = diagnostic
        if after == window['hwnd'] and window_alive(window):
            return dict(result='activated', **diagnostic)
        time.sleep(min(.05, max(0, deadline - time.monotonic())))
    diagnostics = dict(attempts=attempts, first_attempt=first_attempt, last_attempt=last_attempt)
    raise _window_failure(window, ForegroundActivationDenied(
        'Target cannot acquire foreground; no input sent', diagnostics))

def ensure_foreground(window):
    """Acquire and verify the exact target window without a human handoff."""
    started = time.monotonic()
    activation = activate(window)
    if not window_alive(window) or u.GetForegroundWindow() != window['hwnd']:
        raise _window_failure(window, ForegroundActivationDenied(
            'Target lost foreground or identity after activation; no input sent'))
    return dict(hwnd=window['hwnd'], pid=window['pid'], created=window['created'],
                elapsed_ms=round((time.monotonic() - started) * 1000, 3), activation=activation)

def require_foreground(window, action):
    if not window_alive(window):
        raise _window_failure(window, RuntimeError(f'Target identity changed; no {action} performed'))
    if u.GetForegroundWindow() != window['hwnd']:
        raise _window_failure(window, RuntimeError(f'Target is not foreground; no {action} performed'))

def grant_foreground_permission(pid):
    """Ask Windows to let this test worker activate its owned game window."""
    if not 0 < pid <= 0xffffffff:
        raise ValueError('Invalid foreground permission process id')
    C.set_last_error(0)
    granted = bool(u.AllowSetForegroundWindow(pid))
    foreground = u.GetForegroundWindow()
    foreground_pid = W.DWORD()
    foreground_thread = u.GetWindowThreadProcessId(foreground, C.byref(foreground_pid)) if foreground else 0
    return dict(granted=granted, error=None if granted else C.get_last_error(), caller_pid=os.getpid(),
        foreground_hwnd=int(foreground or 0), foreground_pid=foreground_pid.value,
        foreground_thread=foreground_thread, requested_pid=pid)

def client_screen_rect(window):
    rect, point = W.RECT(), W.POINT()
    if not u.GetClientRect(window['hwnd'], C.byref(rect)) or not u.ClientToScreen(window['hwnd'], C.byref(point)):
        raise _window_failure(window, C.WinError(C.get_last_error()))
    if rect.right < 64 or rect.bottom < 64:
        raise RuntimeError('Target window is minimized or too small')
    return point.x, point.y, point.x + rect.right, point.y + rect.bottom


def capture(window, destination, *, activate=True):
    if activate:
        ensure_foreground(window)
    else:
        require_foreground(window, 'capture')
    img = ImageGrab.grab(bbox=client_screen_rect(window), all_screens=True)
    if not window_alive(window) or u.GetForegroundWindow() != window['hwnd']:
        raise _window_failure(window, RuntimeError('Target identity or foreground changed during capture'))
    img.save(destination)
    thumb = img.resize((64, 36)).convert('L')
    stat = ImageStat.Stat(thumb)
    return dict(width=img.width, height=img.height, mean_luma=stat.mean[0], std_luma=stat.stddev[0],
                dark_fraction=sum(v < 8 for v in thumb.getdata()) / (64 * 36))

ULONG_PTR = C.c_size_t
class KEYBDINPUT(C.Structure):
    _fields_ = [('wVk', W.WORD), ('wScan', W.WORD), ('dwFlags', W.DWORD), ('time', W.DWORD), ('dwExtraInfo', ULONG_PTR)]
class MOUSEINPUT(C.Structure):
    _fields_ = [('dx', W.LONG), ('dy', W.LONG), ('mouseData', W.DWORD), ('dwFlags', W.DWORD), ('time', W.DWORD), ('dwExtraInfo', ULONG_PTR)]
class INPUTUNION(C.Union):
    _fields_ = [('ki', KEYBDINPUT), ('mi', MOUSEINPUT)]
class INPUT(C.Structure):
    _anonymous_ = ('value',)
    _fields_ = [('type', W.DWORD), ('value', INPUTUNION)]
u.SendInput.argtypes = [W.UINT, C.POINTER(INPUT), C.c_int]
u.SendInput.restype = W.UINT
# Physical Scan 1 positions, not text/character translation. Microsoft table:
# https://learn.microsoft.com/windows/win32/inputdev/about-keyboard-input#scan-codes
KEYS = dict(
    A=0x1E, B=0x30, C=0x2E, D=0x20, E=0x12, F=0x21, G=0x22, H=0x23,
    I=0x17, J=0x24, K=0x25, L=0x26, M=0x32, N=0x31, O=0x18, P=0x19,
    Q=0x10, R=0x13, S=0x1F, T=0x14, U=0x16, V=0x2F, W=0x11, X=0x2D, Y=0x15, Z=0x2C,
    ESC=0x01, BACKSPACE=0x0E, TAB=0x0F, ENTER=0x1C, SPACE=0x39,
    MINUS=0x0C, EQUAL=0x0D, LEFTBRACKET=0x1A, RIGHTBRACKET=0x1B, BACKSLASH=0x2B,
    SEMICOLON=0x27, APOSTROPHE=0x28, GRAVE=0x29, COMMA=0x33, PERIOD=0x34, SLASH=0x35,
    ISO_BACKSLASH=0x56, CAPSLOCK=0x3A, NUMLOCK=0x45, SCROLLLOCK=0x46,
    UP=0x48, DOWN=0x50, LEFT=0x4B, RIGHT=0x4D, HOME=0x47, END=0x4F,
    INSERT=0x52, DELETE=0x53, PAGEUP=0x49, PAGEDOWN=0x51,
    LCTRL=0x1D, RCTRL=0x1D, LALT=0x38, RALT=0x38, LSHIFT=0x2A, RSHIFT=0x36,
    LWIN=0x5B, RWIN=0x5C, APPS=0x5D, PRINTSCREEN=0x37,
    NUMPAD0=0x52, NUMPAD1=0x4F, NUMPAD2=0x50, NUMPAD3=0x51, NUMPAD4=0x4B,
    NUMPAD5=0x4C, NUMPAD6=0x4D, NUMPAD7=0x47, NUMPAD8=0x48, NUMPAD9=0x49,
    NUMPAD_ADD=0x4E, NUMPAD_SUBTRACT=0x4A, NUMPAD_MULTIPLY=0x37, NUMPAD_DIVIDE=0x35,
    NUMPAD_DECIMAL=0x53, NUMPAD_ENTER=0x1C, NUMPAD_EQUAL=0x59, NUMPAD_COMMA=0x7E)
KEYS.update({name: scan for name, scan in zip('1234567890', range(0x02, 0x0C))})
KEYS.update({f'F{number}': scan for number, scan in enumerate(
    [*range(0x3B, 0x45), 0x57, 0x58, *range(0x64, 0x6F), 0x76], 1)})
EXTENDED_KEYS = frozenset(('UP', 'DOWN', 'LEFT', 'RIGHT', 'HOME', 'END', 'INSERT', 'DELETE',
                         'PAGEUP', 'PAGEDOWN', 'RCTRL', 'RALT', 'LWIN', 'RWIN', 'APPS',
                         'NUMPAD_DIVIDE', 'NUMPAD_ENTER', 'PRINTSCREEN'))
KEY_ALIASES = dict(RETURN='ENTER', ESCAPE='ESC', BACK='BACKSPACE', SPACEBAR='SPACE',
    INS='INSERT', DEL='DELETE', PGUP='PAGEUP', PGDN='PAGEDOWN', PRIOR='PAGEUP', NEXT='PAGEDOWN',
    CTRL='LCTRL', CONTROL='LCTRL', LCONTROL='LCTRL', RCONTROL='RCTRL',
    ALT='LALT', ALTGR='RALT', SHIFT='LSHIFT', WIN='LWIN', MENU='APPS',
    LEFTCTRL='LCTRL', RIGHTCTRL='RCTRL', LEFTALT='LALT', RIGHTALT='RALT',
    LEFTSHIFT='LSHIFT', RIGHTSHIFT='RSHIFT', LEFTWIN='LWIN', RIGHTWIN='RWIN',
    PRTSC='PRINTSCREEN', PRTSCN='PRINTSCREEN', PRINT='PRINTSCREEN',
    KP_ENTER='NUMPAD_ENTER', KP_ADD='NUMPAD_ADD', KP_SUBTRACT='NUMPAD_SUBTRACT',
    KP_MULTIPLY='NUMPAD_MULTIPLY', KP_DIVIDE='NUMPAD_DIVIDE', KP_DECIMAL='NUMPAD_DECIMAL',
    KP_EQUAL='NUMPAD_EQUAL', KP_COMMA='NUMPAD_COMMA')
KEY_ALIASES.update({f'KP_{n}': f'NUMPAD{n}' for n in range(10)})
KEY_ALIASES.update(dict(zip("-=[]\\;'`,./", ('MINUS', 'EQUAL', 'LEFTBRACKET', 'RIGHTBRACKET',
    'BACKSLASH', 'SEMICOLON', 'APOSTROPHE', 'GRAVE', 'COMMA', 'PERIOD', 'SLASH'))))

def key(window, name, seconds=.2, *, activate=True):
    name = name.upper() if isinstance(name, str) else ''
    name = KEY_ALIASES.get(name, name)
    # Pause uses E1, which KEYEVENTF_EXTENDEDKEY cannot represent. Never alias
    # it to NumLock or pretend that the raw multi-byte sequence is a held key.
    if name in ('PAUSE', 'BREAK'):
        raise ValueError('Pause/Break is not supported by this single scan-code hold path')
    if name not in KEYS or type(seconds) not in (int, float) or not 0 < seconds <= 2:
        raise ValueError('Unsupported key or hold duration')
    if activate:
        ensure_foreground(window)
    else:
        require_foreground(window, 'key input')
    scan = KEYS[name]
    flags = 8 | (1 if name in EXTENDED_KEYS else 0)
    down = INPUT(type=1, ki=KEYBDINPUT(0, scan, flags, 0, 0))
    up = INPUT(type=1, ki=KEYBDINPUT(0, scan, flags | 2, 0, 0))
    try:
        if u.SendInput(1, C.byref(down), C.sizeof(INPUT)) != 1:
            raise C.WinError(C.get_last_error())
        # Hold across render polls; short menu taps can be consumed between frames.
        time.sleep(seconds)
    finally:
        if u.SendInput(1, C.byref(up), C.sizeof(INPUT)) != 1:
            raise RuntimeError('Key release failed')

def move_camera(window, dx, dy):
    """Send bounded relative movement to the verified active capture window."""
    if any(type(delta) is not int or not -200 <= delta <= 200 for delta in (dx, dy)):
        raise ValueError('Camera deltas must be integers between -200 and 200')
    movement = INPUT(type=0, mi=MOUSEINPUT(dx, dy, 0, 0x0001, 0, 0))
    if not window_alive(window):
        raise RuntimeError('Target window disappeared or process identity changed; no input sent')
    if u.GetForegroundWindow() != window['hwnd']:
        raise RuntimeError('Target is not foreground; no camera input sent')
    if u.SendInput(1, C.byref(movement), C.sizeof(INPUT)) != 1:
        raise RuntimeError('Camera movement failed')


def park_cursor(window, *, activate=True, client_point=None):
    """Keep the rendered menu cursor outside the text without clicking."""
    if activate:
        ensure_foreground(window)
    else:
        require_foreground(window, 'cursor movement')
    rect = W.RECT()
    if not u.GetClientRect(window['hwnd'], C.byref(rect)):
        raise C.WinError(C.get_last_error())
    if rect.right <= 0 or rect.bottom <= 0:
        raise ValueError('Empty client area')
    x, y = client_point if client_point is not None else (rect.right - 1, rect.bottom - 1)
    if not (0 <= x < rect.right and 0 <= y < rect.bottom):
        raise ValueError('Cursor target outside the owned client area')
    point = W.POINT(x, y)
    if not u.ClientToScreen(window['hwnd'], C.byref(point)):
        raise C.WinError(C.get_last_error())
    left, top = u.GetSystemMetrics(76), u.GetSystemMetrics(77)
    width, height = u.GetSystemMetrics(78), u.GetSystemMetrics(79)
    if width <= 1 or height <= 1 or not (left <= point.x < left + width and top <= point.y < top + height):
        raise ValueError('Cursor target outside virtual desktop')
    # SetCursorPos alone did not move the rendered game cursor. Send a real
    # movement event; VIRTUALDESK also supports windows on a secondary display.
    movement = INPUT(type=0, mi=MOUSEINPUT(
        round((point.x - left) * 65535 / (width - 1)),
        round((point.y - top) * 65535 / (height - 1)), 0, 0xC001, 0, 0))
    if u.SendInput(1, C.byref(movement), C.sizeof(INPUT)) != 1:
        raise RuntimeError('Cursor movement failed')
    # The game renders its cursor; let the next frame consume the movement.
    time.sleep(.12)


def click(window, x, y, *, activate=True):
    if activate:
        ensure_foreground(window)
    else:
        require_foreground(window, 'mouse input')
    rect, p = W.RECT(), W.POINT()
    u.GetClientRect(window['hwnd'], C.byref(rect))
    u.ClientToScreen(window['hwnd'], C.byref(p))
    if not 0 <= x < rect.right or not 0 <= y < rect.bottom:
        raise ValueError('Click outside client area')
    if not u.SetCursorPos(p.x + int(x), p.y + int(y)):
        raise C.WinError(C.get_last_error())
    down, up = INPUT(type=0, mi=MOUSEINPUT(0, 0, 0, 2, 0, 0)), INPUT(type=0, mi=MOUSEINPUT(0, 0, 0, 4, 0, 0))
    try:
        if not activate:
            require_foreground(window, 'mouse input')
        if u.SendInput(1, C.byref(down), C.sizeof(INPUT)) != 1:
            raise RuntimeError('Mouse down failed')
        # Frame-polled overlays can miss a down/up pair delivered between frames.
        time.sleep(.12)
    finally:
        if u.SendInput(1, C.byref(up), C.sizeof(INPUT)) != 1:
            raise RuntimeError('Mouse release failed')

def close(window):
    if window_alive(window):
        if not u.PostMessageW(window['hwnd'], 0x10, 0, 0):
            error = C.get_last_error()
            if error != 1400:
                raise C.WinError(error)

def _timeout_ms(timeout):
    if not 0 <= timeout <= 3600:
        raise ValueError('Exit timeout must be between 0 and 3600 seconds')
    return int(timeout * 1000)

def _wait_exit(handle, milliseconds):
    status = k.WaitForSingleObject(handle, milliseconds)
    if status == 0:
        return True
    if status == 0x102:
        return False
    raise C.WinError(C.get_last_error())

def wait_exit(window, timeout=5):
    """Return whether the recorded process exited within timeout seconds."""
    milliseconds = _timeout_ms(timeout)
    h = k.OpenProcess(QUERY_SYNC, False, window['pid'])
    if not h:
        error = C.get_last_error()
        if error == 87:  # No process with this PID.
            return True
        raise C.WinError(error)
    try:
        return not _same_handle(h, window) or _wait_exit(h, milliseconds)
    finally:
        k.CloseHandle(h)

def close_owned_or_terminate(owned, window=None, timeout=15):
    """Fall back to terminating only the identity already bound by this run."""
    if not same_process(owned):
        return 'already_exited'
    if window is not None and all(window.get(key) == owned.get(key) for key in ('pid', 'created', 'path')):
        try:
            close(window)
        except OSError:
            # The owned window may have stopped responding or disappeared.
            pass
    if wait_exit(owned, timeout):
        return 'normal_exit_confirmed'
    terminate(owned)
    return 'owned_process_terminated'


def terminate(window, timeout=5):
    milliseconds = _timeout_ms(timeout)
    h = k.OpenProcess(QUERY_SYNC | 1, False, window['pid'])
    if not h:
        raise C.WinError(C.get_last_error())
    try:
        # Validate the very handle being terminated; a separate PID lookup can race reuse.
        if not _same_handle(h, window):
            raise RuntimeError('Refusing to terminate changed process identity')
        if not k.TerminateProcess(h, 1):
            error = C.get_last_error()
            if _running(h):
                raise C.WinError(error)
        if not _wait_exit(h, milliseconds):
            raise TimeoutError('Target process did not exit after termination')
    finally:
        k.CloseHandle(h)

def modules(window):
    """Return loaded module paths for the recorded process (read-only PSAPI).

    Paths identify loaded images; callers must hash files themselves. Enumeration
    is a snapshot and can fail if modules unload or the process exits during it.
    """
    h = k.OpenProcess(QUERY_SYNC | 0x400 | 0x10, False, window['pid'])
    if not h:
        raise C.WinError(C.get_last_error())
    try:
        if not _same_handle(h, window):
            raise RuntimeError('Target process identity changed')
        psapi = C.WinDLL('psapi', use_last_error=True)
        psapi.EnumProcessModulesEx.argtypes = [W.HANDLE, C.POINTER(W.HMODULE), W.DWORD, C.POINTER(W.DWORD), W.DWORD]
        psapi.GetModuleFileNameExW.argtypes = [W.HANDLE, W.HMODULE, W.LPWSTR, W.DWORD]
        capacity = 256
        for _ in range(4):
            handles, needed = (W.HMODULE * capacity)(), W.DWORD()
            if not psapi.EnumProcessModulesEx(h, handles, C.sizeof(handles), C.byref(needed), 3):
                raise C.WinError(C.get_last_error())
            if needed.value <= C.sizeof(handles):
                break
            capacity = (needed.value + C.sizeof(W.HMODULE) - 1) // C.sizeof(W.HMODULE)
        else:
            raise RuntimeError('Module list kept growing during enumeration')
        paths = []
        for module in handles[:needed.value // C.sizeof(W.HMODULE)]:
            buf = C.create_unicode_buffer(32768)
            length = psapi.GetModuleFileNameExW(h, module, buf, len(buf))
            if not length:
                raise C.WinError(C.get_last_error())
            if length >= len(buf):
                raise RuntimeError('Module path was truncated')
            paths.append(buf.value)
        if not _same_handle(h, window):
            raise RuntimeError('Target process exited during module enumeration')
        return paths
    finally:
        k.CloseHandle(h)
