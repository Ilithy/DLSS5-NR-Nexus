"""Small offline tests for the NVIDIA latency evidence path; no desktop is used."""
import ctypes as C
from ctypes import wintypes as W
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock

from PIL import Image

with mock.patch.object(C, 'WinDLL'):
    import desktop
    import runner
import nvidia_pc_latency as latency


class LatencyTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(
            prefix='alt-r-fixture-', dir=runner.ROOT / 'tmp')
        self.addCleanup(scratch.cleanup)
        self.run = runner.output_lifecycle.open_game_capture(runner.ROOT, Path(scratch.name) / 'game')
        self.review = self.run / 'capture-review'
        self.window = dict(hwnd=12, pid=34, created=56)
        self.size = (650, 42)

    def test_uses_physical_region_and_protected_receipt(self):
        with (mock.patch.object(desktop, 'require_foreground') as foreground,
              mock.patch.object(desktop, 'client_screen_rect', return_value=(-3840, -10, 0, 2150)),
              mock.patch.object(desktop.u, 'GetDpiForWindow', return_value=144),
              mock.patch.object(latency, 'grab_region',
                                return_value=(Image.new('RGB', self.size, (1, 30, 180)), 'gdi_region')) as grab):
            receipt = latency.capture(self.run, self.window, 'alt-r-observed-3')
            grab.assert_called_once_with((-1420, 18, -770, 60))
            self.assertEqual(foreground.call_count, 2)
            self.assertEqual(receipt['dpi'], 144)
            self.assertEqual(receipt['sample'], 3)
            self.assertEqual(receipt['run_id'], runner.output_lifecycle._read(self.run)['runId'])
            self.assertLessEqual(receipt['qpc_start_ns'], receipt['qpc_end_ns'])
            self.assertEqual(receipt, json.loads((self.review / 'alt-r-observed-3.json').read_text()))
            png = self.review / receipt['png']
            with Image.open(png) as image:
                self.assertEqual(image.size, self.size)
                self.assertEqual(image.getpixel((0, 0)), (1, 30, 180))
            self.assertEqual(set(p.name for p in self.review.iterdir()),
                             {'alt-r-observed-3.png', 'alt-r-observed-3.json'})
            self.assertEqual(receipt['sha256'], runner.sha(png))
            with self.assertRaises(FileExistsError):
                latency.capture(self.run, self.window, 'alt-r-observed-3')
            with mock.patch.object(latency, 'ocr_latency',
                                   return_value=dict(reading='measured', pc_latency_ms=60.3)):
                summary = latency.summarize(self.run, Path('fixture-ocr.exe'))
                self.assertEqual(summary['phases']['observed'], dict(count=1, median_ms=60.3))
                png.write_bytes(b'changed')
                with self.assertRaisesRegex(ValueError, 'Changed Alt'):
                    latency.summarize(self.run, Path('fixture-ocr.exe'))

    def test_mismatch_writes_no_image(self):
        with (mock.patch.object(desktop, 'require_foreground'),
              mock.patch.object(desktop, 'client_screen_rect', return_value=(0, 0, 2560, 1440)),
              mock.patch.object(desktop.u, 'GetDpiForWindow', return_value=144),
              mock.patch.object(latency, 'grab_region') as grab):
            receipt = latency.capture(self.run, self.window, 'alt-r-observed-0')
            grab.assert_not_called()
        self.assertEqual(receipt['status'], 'layout_mismatch')
        self.assertEqual([p.name for p in self.review.iterdir()], ['alt-r-observed-0.json'])
        summary = latency.summarize(self.run, Path('fixture-ocr.exe'))
        self.assertEqual(summary['phases']['observed'], dict(count=0, median_ms=None))
        self.assertIsNone(summary['samples'][0]['pc_latency_ms'])
        custom = dict(client_size=(2560, 1440), box=(1900, 18, 2300, 48), dpi=144)
        self.assertEqual(latency.choose_region((2560, 1440), 144, custom), custom['box'])
        self.assertIsNone(latency.choose_region((2560, 1440), 96, custom))
        with self.assertRaisesRegex(ValueError, 'whole client'):
            latency.choose_region((2560, 1440), 144, dict(custom, box=(0, 0, 2560, 1440)))

    def test_shift_during_capture_does_not_write(self):
        before = (0, 0, 3840, 2160)
        after = (1, 0, 3841, 2160)
        with (mock.patch.object(desktop, 'require_foreground'),
              mock.patch.object(desktop, 'client_screen_rect', side_effect=[before, after]),
              mock.patch.object(desktop.u, 'GetDpiForWindow', return_value=96),
              mock.patch.object(latency, 'grab_region', return_value=(Image.new('RGB', self.size), 'gdi_region'))):
            with self.assertRaisesRegex(RuntimeError, 'geometry changed'):
                latency.capture(self.run, self.window, 'alt-r-observed-0')
        self.assertEqual(list(self.review.iterdir()), [])

    def test_requires_runner_registered_directory(self):
        ordinary = self.run.parent / 'ordinary'
        runner.output_lifecycle.initialize(ordinary)
        with mock.patch.object(desktop, 'require_foreground') as foreground:
            with self.assertRaisesRegex(RuntimeError, 'exact registered game output'):
                latency.capture(ordinary, self.window, 'alt-r-observed-0')
            foreground.assert_not_called()
        self.assertFalse((ordinary / 'capture-review').exists())

    def test_normal_screenshot_still_writes_the_full_client(self):
        destination = self.run / 'nr-quality.png'
        with (mock.patch.object(desktop, 'require_foreground'),
              mock.patch.object(desktop, 'client_screen_rect', return_value=(5, 8, 325, 188)),
              mock.patch.object(desktop, 'window_alive', return_value=True),
              mock.patch.object(desktop.u, 'GetForegroundWindow', return_value=self.window['hwnd']),
              mock.patch.object(desktop.ImageGrab, 'grab',
                                return_value=Image.new('RGB', (320, 180), (1, 30, 180))) as grab):
            metrics = desktop.capture(self.window, destination, activate=False)
            grab.assert_called_once_with(bbox=(5, 8, 325, 188), all_screens=True)
        with Image.open(destination) as image:
            self.assertEqual(image.size, (320, 180))
        self.assertEqual((metrics['width'], metrics['height']), (320, 180))

    def test_native_failure_falls_back_to_memory_crop(self):
        box = (-1420, 18, -770, 60)
        with (mock.patch.object(latency, '_gdi_region', side_effect=OSError),
              mock.patch.object(latency.ImageGrab, 'grab', return_value=Image.new('RGB', self.size)) as grab):
            image, source = latency.grab_region(box)
            with image:
                self.assertEqual(image.size, self.size)
            self.assertEqual(source, 'pillow_memory_crop')
            grab.assert_called_once_with(bbox=box, all_screens=True)

    def test_parser_requires_actual_label_and_unit(self):
        arms = [
            ('| PC latency: 98.7 ms | FPS 116', 'measured', 98.7),
            ('丨 PC 延迟：81.2 毫秒丨', 'measured', 81.2),
            ('· 5 W 丨 延 迟 60 . 3 ms 丨 FG OV R 关 ,', 'measured', 60.3),
            ('丨 延迟 N / A 丨 FG OVR', 'unavailable', None),
            ('| GPU latency 120 ms | FPS 115', 'no_reading', None),
            ('延迟 99 ms', 'no_reading', None),
            ('| 延迟 83.0 m | FG OVR', 'no_reading', None),
            ('| PC latency 83.0 ms | PC latency N / A', 'ambiguous', None),
        ]
        for line, reading, value in arms:
            with self.subTest(line=line):
                self.assertEqual(latency.parse_latency([line]), dict(reading=reading, pc_latency_ms=value))

    def test_native_gdi_crop_on_owned_memory_bitmap(self):
        # No window or screen DC: fill a 4x3 source bitmap with distinct pixels.
        gdi = C.WinDLL('gdi32', use_last_error=True)
        gdi.CreateCompatibleDC.argtypes = [W.HDC]
        gdi.CreateCompatibleDC.restype = W.HDC
        gdi.CreateDIBSection.argtypes = [W.HDC, C.c_void_p, W.UINT, C.POINTER(C.c_void_p), W.HANDLE, W.DWORD]
        gdi.CreateDIBSection.restype = W.HANDLE
        gdi.SelectObject.argtypes, gdi.SelectObject.restype = [W.HDC, W.HANDLE], W.HANDLE
        gdi.DeleteObject.argtypes, gdi.DeleteObject.restype = [W.HANDLE], W.BOOL
        gdi.DeleteDC.argtypes, gdi.DeleteDC.restype = [W.HDC], W.BOOL
        source = gdi.CreateCompatibleDC(None)
        self.assertTrue(source)
        self.addCleanup(gdi.DeleteDC, source)
        bits = C.c_void_p()
        header = C.create_string_buffer(struct.pack('<IiiHHIIiiII', 40, 4, -3, 1, 32, 0, 0, 0, 0, 0, 0))
        bitmap = gdi.CreateDIBSection(source, header, 0, C.byref(bits), None, 0)
        self.assertTrue(bitmap and bits)
        self.addCleanup(gdi.DeleteObject, bitmap)
        previous = gdi.SelectObject(source, bitmap)
        self.assertTrue(previous)
        self.addCleanup(gdi.SelectObject, source, previous)
        source_bytes = bytes(value for y in range(3) for x in range(4) for value in (9, y, x, 255))
        C.memmove(bits, source_bytes, len(source_bytes))
        with latency._copy_gdi_region(source, (1, 1, 3, 3)) as image:
            self.assertEqual(image.size, (2, 2))
            self.assertEqual(list(image.get_flattened_data()), [(1, 1, 9), (2, 1, 9), (1, 2, 9), (2, 2, 9)])


if __name__ == '__main__':
    unittest.main()
