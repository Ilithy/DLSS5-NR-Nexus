"""Capture only the NVIDIA Alt+R PC latency row for protected gameplay."""
import argparse
import ctypes as C
from ctypes import wintypes as W
import json
import os
from pathlib import Path
import re
import statistics
import struct
import subprocess
import tempfile
import time
import unicodedata

from PIL import Image, ImageGrab


# The 4K horizontal row includes the latency field even when earlier values
# change its X position. Keep the adjacent NVIDIA FG OVR label for Chinese OCR.
DEFAULT_CLIENT = (3840, 2160)
DEFAULT_BOX = (2420, 28, 3070, 70)
SAMPLE = re.compile(r'alt-r-([a-z][a-z0-9_-]*)-(\d+)\Z')
EXPLICIT_LABEL = re.compile(r'(?<![a-z0-9])pc\s*(?:latency|延\s*[迟遲])', re.I)
SHORT_LABEL = re.compile(r'(?:^|[|丨《》\]]\s*)延\s*[迟遲]')
NVIDIA_ANCHOR = re.compile(r'(?<![a-z0-9])f\s*g\s*o\s*v\s*r(?![a-z0-9])', re.I)
READING = re.compile(r'\s*:?\s*(?:(?P<value>\d+(?:\s*[.·]\s*\d+)?)\s*(?:ms|毫\s*秒)(?![a-z0-9])|(?P<na>n\s*/\s*a)(?![a-z0-9]))', re.I)


def choose_region(client_size, dpi, spec=None):
    """Return physical client coordinates, or None for a different geometry."""
    expected = DEFAULT_CLIENT if spec is None else tuple(spec['client_size'])
    box = DEFAULT_BOX if spec is None else tuple(spec['box'])
    if (len(expected) != 2 or len(box) != 4 or any(type(v) is not int for v in (*expected, *box))
            or not (0 <= box[0] < box[2] <= expected[0] and 0 <= box[1] < box[3] <= expected[1])):
        raise ValueError('Invalid pc_latency_roi dimensions')
    if box == (0, 0, *expected):
        raise ValueError('pc_latency_roi must be a crop, not the whole client')
    if tuple(client_size) != expected or (spec is not None and spec.get('dpi', dpi) != dpi):
        return None
    return box


def _copy_gdi_region(screen, box):
    """Copy only the requested pixels into a top-down RGB bitmap."""
    g = C.WinDLL('gdi32', use_last_error=True)
    handle, out_pointer = W.HANDLE, C.POINTER(C.c_void_p)
    for name, args, result in (
        ('CreateCompatibleDC', [W.HDC], W.HDC),
        ('CreateDIBSection', [W.HDC, C.c_void_p, W.UINT, out_pointer, handle, W.DWORD], handle),
        ('SelectObject', [W.HDC, handle], handle),
        ('DeleteObject', [handle], W.BOOL),
        ('DeleteDC', [W.HDC], W.BOOL),
        ('BitBlt', [W.HDC, C.c_int, C.c_int, C.c_int, C.c_int, W.HDC, C.c_int, C.c_int, W.DWORD], W.BOOL),
        ('GdiFlush', [], W.BOOL),
    ):
        fn = getattr(g, name)
        fn.argtypes, fn.restype = args, result
    x, y, r, b = box
    width, height = r - x, b - y
    header = C.create_string_buffer(struct.pack('<IiiHHIIiiII', 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0))
    dest = bitmap = old_bitmap = None
    try:
        bits = C.c_void_p()
        dest = g.CreateCompatibleDC(screen)
        bitmap = g.CreateDIBSection(screen, header, 0, C.byref(bits), None, 0)
        if not dest or not bitmap or not bits:
            raise C.WinError(C.get_last_error())
        old_bitmap = g.SelectObject(dest, bitmap)
        if not old_bitmap or not g.BitBlt(dest, 0, 0, width, height, screen, x, y, 0x00CC0020) or not g.GdiFlush():
            raise C.WinError(C.get_last_error())
        return Image.frombytes('RGB', (width, height), C.string_at(bits, width * height * 4), 'raw', 'BGRX')
    finally:
        if old_bitmap:
            g.SelectObject(dest, old_bitmap)
        if bitmap:
            g.DeleteObject(bitmap)
        if dest:
            g.DeleteDC(dest)


def _gdi_region(box):
    u = C.WinDLL('user32', use_last_error=True)
    u.GetDC.argtypes, u.GetDC.restype = [W.HWND], W.HDC
    u.ReleaseDC.argtypes, u.ReleaseDC.restype = [W.HWND, W.HDC], C.c_int
    screen = u.GetDC(None)
    if not screen:
        raise C.WinError(C.get_last_error())
    try:
        return _copy_gdi_region(screen, box)
    finally:
        u.ReleaseDC(None, screen)


def grab_region(box):
    try:
        return _gdi_region(box), 'gdi_region'
    except OSError:
        # Pillow clips its Windows grab in memory before it is returned.
        return ImageGrab.grab(bbox=box, all_screens=True), 'pillow_memory_crop'


def capture(run, window, name, *, spec=None):
    """Store one original-size ROI and its receipt, with no hotkey side effects."""
    import desktop
    import runner
    match = SAMPLE.fullmatch(name)
    if not match:
        raise ValueError('Expected alt-r-<phase>-<index>')
    run = runner.output_lifecycle.require_open_game_capture(run)
    review = run / runner.output_lifecycle.CAPTURE_REVIEW
    if runner.output_lifecycle._is_link(review):
        raise ValueError('Alt+R review directory is redirected')
    review.mkdir(exist_ok=True)
    png, sidecar = review / (name + '.png'), review / (name + '.json')
    if sidecar.exists() or png.exists():
        raise FileExistsError(f'Existing Alt+R sample: {name}')
    desktop.require_foreground(window, 'Alt+R latency capture')
    bounds = desktop.client_screen_rect(window)
    hwnd = window['hwnd']
    desktop.u.GetDpiForWindow.argtypes, desktop.u.GetDpiForWindow.restype = [W.HWND], W.UINT
    dpi = desktop.u.GetDpiForWindow(hwnd)
    w, h = bounds[2] - bounds[0], bounds[3] - bounds[1]
    box = choose_region((w, h), dpi, spec) if dpi else None
    run_id = runner.output_lifecycle._read(run)['runId']
    receipt = dict(kind='nvidia_pc_latency_roi', run_id=run_id, phase=match[1], sample=int(match[2]),
                   pid=window['pid'], hwnd=hwnd, process_created=window['created'],
                   client_size=[w, h], client_screen_box=list(bounds), dpi=dpi,
                   roi_client=list(box) if box else None, status='layout_mismatch')
    receipt['qpc_start_ns'] = time.perf_counter_ns()
    if box is not None:
        screen_box = tuple(v + o for v, o in zip(box, bounds[:2] * 2))
        roi, capture_method = grab_region(screen_box)
        receipt['qpc_end_ns'] = time.perf_counter_ns()
        with roi:
            desktop.require_foreground(window, 'Alt+R latency capture')
            if desktop.client_screen_rect(window) != bounds or desktop.u.GetDpiForWindow(hwnd) != dpi:
                raise RuntimeError('Alt+R capture geometry changed')
            if roi.size != (box[2] - box[0], box[3] - box[1]):
                raise RuntimeError('Unexpected Alt+R pixel region')
            with png.open('xb') as output:
                roi.save(output, format='PNG')
        receipt.update(status='captured', roi_screen=list(screen_box), capture_method=capture_method,
                       png=png.name, sha256=runner.sha(png))
    else:
        receipt['qpc_end_ns'] = time.perf_counter_ns()
    runner.dump(sidecar, receipt)
    return receipt


def parse_latency(lines):
    readings = []
    for text in lines:
        normalized = unicodedata.normalize('NFKC', text)
        labels = list(EXPLICIT_LABEL.finditer(normalized))
        if not labels and NVIDIA_ANCHOR.search(normalized):
            labels = list(SHORT_LABEL.finditer(normalized))
        for label in labels:
            readings.append(READING.match(normalized, label.end()))
    if len(readings) > 1:
        return dict(reading='ambiguous', pc_latency_ms=None)
    if not readings or readings[0] is None:
        return dict(reading='no_reading', pc_latency_ms=None)
    v = readings[0]['value']
    value = float(re.sub(r'\s+', '', v).replace('·', '.')) if v else None
    return dict(reading='measured' if v else 'unavailable', pc_latency_ms=value)


def ocr_latency(image, ocr, scratch):
    """Upscale only the OCR input; keep the saved evidence lossless and unchanged."""
    with tempfile.TemporaryDirectory(prefix='alt-r-ocr-', dir=scratch) as temporary:
        temp = Path(temporary)
        enlarged = temp / 'roi.png'
        env = os.environ | dict.fromkeys(('TEMP', 'TMP', 'TMPDIR'), str(temp))

        def read_at(scale):
            with image.resize((image.width * scale, image.height * scale), Image.Resampling.BICUBIC) as scaled:
                scaled.save(enlarged)
            output = subprocess.run([str(ocr), str(enlarged)], cwd=temp, env=env,
                                    capture_output=True, check=True, timeout=25)
            return [line['text'] for line in json.loads(output.stdout)['lines']]

        lines = read_at(4)
        result = parse_latency(lines)
        # Tiny overlay glyphs sometimes OCR differently at 5x. Never fill a
        # missing unit or accept a bare number; validate the entire row again.
        if result['reading'] == 'no_reading' and any(
                EXPLICIT_LABEL.search(line) or SHORT_LABEL.search(line) for line in lines):
            return parse_latency(read_at(5))
        return result


def summarize(run, ocr):
    import runner
    run = runner.local_output_root(run)
    state = runner.output_lifecycle._read(run)
    review = run / runner.output_lifecycle.CAPTURE_REVIEW
    if review.resolve() != review:
        raise ValueError('Alt+R review directory is redirected')
    samples, phases = [], {}
    for path in sorted(review.glob('alt-r-*.json')):
        receipt = json.loads(path.read_text(encoding='utf-8-sig'))
        if receipt.get('kind') != 'nvidia_pc_latency_roi' or receipt.get('run_id') != state['runId']:
            raise ValueError(f'Unbound Alt+R sample: {path.name}')
        if receipt['status'] == 'captured':
            png = path.with_suffix('.png')
            if receipt['png'] != png.name or png.resolve(strict=True) != png or runner.sha(png) != receipt['sha256']:
                raise ValueError(f'Changed Alt+R image: {png.name}')
            x, y, r, b = receipt['roi_client']
            with Image.open(png) as image:
                if image.size != (r - x, b - y):
                    raise ValueError(f'Changed Alt+R image geometry: {png.name}')
                receipt.update(ocr_latency(image, ocr, run))
        else:
            receipt.update(reading='layout_mismatch', pc_latency_ms=None)
        values = phases.setdefault(receipt['phase'], [])
        if receipt['pc_latency_ms'] is not None:
            values.append(receipt['pc_latency_ms'])
        samples.append(receipt)
    if not samples:
        raise ValueError('No retained ROI samples for this run')
    return dict(run_id=state['runId'], samples=samples,
                phases={key: dict(count=len(values), median_ms=statistics.median(values) if values else None)
                        for key, values in phases.items()})


def main():
    parser = argparse.ArgumentParser(description='Read the PC-latency ROI receipts of one protected run.')
    parser.add_argument('run', type=Path)
    parser.add_argument('--ocr', required=True, type=Path, help='Existing project WinRT ocr.exe')
    args = parser.parse_args()
    print(json.dumps(summarize(args.run, args.ocr.resolve(strict=True)), ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
