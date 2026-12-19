"""Synthetic PCL, host, DXGI and corrected display events. No GPU or game required."""

import json
import unittest

from reflex_timing import analyze


def trace(count=3, token=41, offset=0):
    def marker(code, qpc, tid=7, **fields):
        return dict(pid=123, tid=tid, name="PCLStatsEventV3" if code == 22 else "PCLStatsEvent",
                    qpc=offset + qpc, properties=dict(FrameID=token, Marker=code, **fields))

    pcl = [dict(pid=123, tid=4, qpc=offset + 1, name="PCLStatsInput", properties={"MsgId": 42}),
           marker(8, 4, 5), marker(0, 5, 5), marker(1, 6, 5), marker(2, 7, 6),
           marker(3, 8, 6), marker(4, 9, 6), marker(5, 12, 6), marker(9, 10), marker(22, 11, Value=count)]
    frames = []
    for i in range(count):
        q = 13 + i * 6
        pcl.extend([marker(11, q), marker(12, q + 4)])
        frames.append(dict(tid=7, swapchain=24, native=offset + q + 2, dxgi_start=offset + q + 1,
                           dxgi_end=offset + q + 3, screen_corrected=offset + 24 + i * 10,
                           screen_basis="nvidia_flip_request"))
    pcl.append(marker(10, q + 5))
    host = dict(pid=123, tid=6, name="StandaloneXeFGStreamline", qpc=offset + 13,
                properties=dict(Token=token, Epoch=2, Sequence=token + 9, EarlyReflex=1,
                                SleepBeginQpc=offset + 2, SleepEndQpc=offset + 4,
                                SubmitStartQpc=offset + 7, ProxyPresentBeginQpc=offset + 9,
                                ProxyPresentEndQpc=offset + 12))
    return frames, [host], pcl


PERIODS = [dict(name="turn", start=1, end=100)]


class TimingTests(unittest.TestCase):
    def test_multiple_rates_and_threads_with_overlapping_present(self):
        for count in range(2, 7):
            with self.subTest(count=count):
                frames, hosts, pcl = trace(count)
                result = analyze(frames[::-1], hosts, pcl[::-1], PERIODS, 1000, multiplier=count)
                json.dumps(result, allow_nan=False)
                self.assertEqual(result["rejected"], {})
                window = result["periods"]["turn"]
                self.assertEqual(window["input_to_ping"]["mean_ms"], 3)
                self.assertEqual(window["input_to_outputs"][str(count)][0]["p50_ms"], 23)
                self.assertEqual(window["input_to_base"]["mean_ms"], 23 + 10 * (count - 1))
                self.assertEqual(window["simulation_to_base"]["mean_ms"], 19 + 10 * (count - 1))
                self.assertEqual(window["sleep"]["p95_ms"], 2)
                self.assertEqual(window["proxy_present"]["mean_ms"], 3)
                self.assertEqual(window["oob_submit"]["n"], 1)
                self.assertEqual(window["display"]["fps"], 100)
                self.assertIsNone(window["base"]["fps"])

    def test_no_ping_retains_output_and_does_not_fake_zero(self):
        frames, _, pcl = trace()
        window = analyze(frames, [], pcl[:1] + pcl[2:], PERIODS, 1000)["periods"]["turn"]
        self.assertEqual((window["groups"], window["inputs"], window["pings"]), (1, 1, 0))
        self.assertEqual(window["input_to_base"]["n"], 0)
        self.assertIsNone(window["input_to_base"]["mean_ms"])
        self.assertIsNone(window["sleep"]["mean_ms"])
        self.assertEqual(window["simulation_to_base"]["n"], 1)

    def test_ping_and_batch_window_boundaries_are_independent(self):
        first = trace()
        second = trace(token=42, offset=30)
        rows = [a + b for a, b in zip(first, second)]
        periods = [dict(name="ping", start=4, end=11), dict(name="output", start=11, end=60)]
        windows = analyze(*rows, periods, 2000)["periods"]
        self.assertEqual(windows["ping"]["linked"], 1)
        self.assertEqual(windows["ping"]["groups"], 0)
        self.assertEqual(windows["ping"]["input_to_base"]["mean_ms"], 21.5)
        self.assertEqual(windows["output"]["groups"], 2)
        self.assertAlmostEqual(windows["output"]["base"]["fps"], 2000 / 30)

    def test_refuse_ambiguous_input_ping_and_wrong_token(self):
        frames, hosts, pcl = trace()
        for evidence in ([pcl[0]] + pcl, pcl + [pcl[1]], pcl[1:]):
            result = analyze(frames, hosts, evidence, PERIODS, 1000)
            self.assertEqual(result["samples"], [])
            self.assertEqual(result["counts"]["groups"], 1)
        pcl[1]["properties"]["FrameID"] += 1
        self.assertEqual(analyze(frames, hosts, pcl, PERIODS, 1000)["samples"], [])

    def test_refuse_ambiguous_native_output_and_unknown_or_reversed_scan(self):
        for failure in ("duplicate", "unbounded", "uncorrected", "inverted", "other_chain", "thread", "count"):
            with self.subTest(failure=failure):
                frames, hosts, pcl = trace()
                if failure == "duplicate":
                    frames.append(frames[0])
                elif failure == "unbounded":
                    frames[0]["dxgi_end"] = None
                elif failure == "uncorrected":
                    frames[0]["screen_basis"] = "unknown"
                elif failure == "inverted":
                    frames[1]["screen_corrected"] = 22
                elif failure == "other_chain":
                    frames[1]["swapchain"] += 1
                elif failure == "thread":
                    pcl[-2]["tid"] = 99
                elif failure == "count":
                    pcl[9]["properties"]["Value"] = 2
                result = analyze(frames, hosts, pcl, PERIODS, 1000)
                self.assertEqual(result["groups"], [])
                self.assertEqual(result["samples"], [])
                if failure in ("uncorrected", "inverted"):
                    self.assertIsNone(result["periods"]["turn"]["display"]["fps"])

    def test_one_output_cannot_serve_two_tokens(self):
        frames, hosts, pcl = trace()
        other = trace(token=42)[2]
        result = analyze(frames, hosts, pcl + other, PERIODS, 1000)
        self.assertEqual(result["rejected"]["reused_output"], 2)
        self.assertEqual(result["groups"], [])

    def test_overlapping_streamline_sessions_have_no_unambiguous_sender(self):
        frames, hosts, pcl = trace()
        pcl.append(dict(pcl[0], tid=99, qpc=55))
        result = analyze(frames, hosts, pcl, PERIODS, 1000)
        self.assertEqual(result["rejected"], dict(multiple_input_senders=1))
        self.assertEqual((result["counts"]["groups"], result["counts"]["linked"]), (1, 0))

    def test_missing_or_mixed_stage_does_not_invalidate_other_evidence(self):
        frames, hosts, pcl = trace()
        pcl[3]["qpc"] = 3
        result = analyze(frames, hosts + hosts, pcl, PERIODS, 1000)
        window = result["periods"]["turn"]
        self.assertEqual(window["linked"], 1)
        self.assertEqual(window["simulation"]["n"], 0)
        self.assertEqual(window["sleep"]["n"], 0)
        self.assertEqual(result["rejected"], dict(ambiguous_host=1, reversed_stages=1))
        hosts[0]["pid"] += 1
        with self.assertRaises(ValueError):
            analyze(frames, hosts, pcl, PERIODS, 1000)


if __name__ == "__main__":
    unittest.main()
