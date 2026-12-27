# SPDX-License-Identifier: MIT
"""Synthetic slot and provenance checks. No driver or tablet access."""
import unittest

from grade_paced import analyze, summarize


def row(index, frame, response=.001):
    t = 1 + index / 120 + .0002
    return dict(frame=frame, window=0, cpu_begin_s=t, cpu_encode_begin_s=t + .00001,
                cpu_submit_s=t + .00003, gpu_start_s=t + .0001, gpu_end_s=t + .0009,
                completion_callback_s=t + response, presented_s="", present_callback_s="",
                status="completed")


class Paced(unittest.TestCase):
    def setUp(self):
        self.frames = [row(0, 9), row(2, 10, .010), row(479, 11)]
        self.log = [
            "METAL_SUSTAIN_BEGIN mode=paced seconds=4 width=100 height=100 draws=97 start=1",
            "METAL_SUSTAIN_PACED hz=120 slots=480 target=offscreen",
            "METAL_SUSTAIN_TIMER source=dispatch strict=1",
            "WINDOW index=0 submitted=3 completed=3 errors=0 pending=0 gpu_timed=3 presented=0 present_callbacks=0",
            "METAL_SUSTAIN_PIXELS count=10000 opaque=10000 varied=8000 changed=4000 replay_diff=0",
            "METAL_SUSTAIN_END rc=0 elapsed_s=4.000000 windows=1 drawable_misses=0 unfinished=0",
        ]

    def test_on_time_and_missing(self):
        stats = analyze(self.log, self.frames)
        self.assertEqual([stats[k] for k in ("missed", "late", "on_time")], [477, 1, 2])
        self.assertEqual(stats["compute_p50_ms"], .8)
        self.assertEqual(stats["slot_to_done_p99_ms"], 10.2)
        self.assertEqual(stats["wakeup_p100_ms"], .2)

    def test_wrong_clock_and_order(self):
        for change in (dict(frame=17), dict(cpu_submit_s=float("inf")), dict(window=2),
                       dict(gpu_start_s=-1), dict(present_callback_s=4),
                       dict(status="failed"), dict(gpu_end_s=float("nan"))):
            bad = [self.frames[0], dict(self.frames[1], **change)]
            self.assertRaises(ValueError, summarize, bad, 1, 120, 4)
        for i in (0, 480):
            self.assertRaises(ValueError, summarize, [row(0, 1), row(i, 2)], 1, 120, 4)
        self.assertRaises(ValueError, summarize, [], 1, 120, 4)

    def test_pin(self):
        pin = "a" * 40
        event = f"plugin_verified cdhash={pin} images=1"
        log = [event] + self.log + [event]
        self.assertEqual(analyze(log, self.frames, pin)["frames"], 3)
        for expected in (None, "b" * 40):
            self.assertRaises(ValueError, analyze, log, self.frames, expected)
        self.assertRaises(ValueError, analyze, log[:-1], self.frames, pin)
        self.assertRaises(ValueError, analyze, log + ["plugin_error additional_image"], self.frames, pin)

    def test_capture_validation(self):
        for i in range(len(self.log)):
            self.assertRaises(ValueError, analyze, self.log[:i] + self.log[i+1:], self.frames)
            self.assertRaises(ValueError, analyze, self.log + [self.log[i]], self.frames)
        for old, new in (("slots=480", "slots=479"), ("completed=3", "completed=2"),
                         ("replay_diff=0", "replay_diff=1"), ("rc=0", "rc=1"),
                         ("strict=1", "strict=0"), ("pending=0", "pending=1")):
            bad = [s.replace(old, new) for s in self.log]
            self.assertRaises(ValueError, analyze, bad, self.frames)


if __name__ == "__main__":
    unittest.main()
