"""Synthetic parser controls. Real measurements are kept outside the tree."""
import runpy
import unittest
from pathlib import Path

CHECK = Path(__file__).resolve().parents[2] / "tooling/native/piano-sleep-check.py"
evaluate = runpy.run_path(str(CHECK))["evaluate"]

EXAMPLE = """
PianoInput: key power down (PON [10] 90, GPIO6 [10] 01)
PianoInput: key power up (PON [10] 10, GPIO6 [10] 01)
PianoPolicy: power key: short press (120 ms), display on: the display is on: sleep now
PianoPolicy: root domain: kIOPMSleepNow (power key)
PianoDpu: sleep #3 entry: display-power=off panel=unmanaged scanout=stopped
piano-sleep: suspend 5: CPUs down to ret, wake on power-key timer, poll 20 ms
piano-sleep: suspend 5: woke after 1.420 s by power-key; 71 polls
PianoInput: wake 3: polling again
PianoDpu: display-scan (wake #3): dt=201ms intf1[te=1 st=1 cen=0 df=24 hz=119] intf2[te=1 st=1 cen=0 df=24 hz=119]
"""


class SleepCheckTest(unittest.TestCase):
    def test_physical_format(self):
        result = evaluate(EXAMPLE)
        self.assertTrue(result["physical_key_verified"])
        self.assertEqual(result["sleep_ms"], 1420)

    def test_timer_never_proves_hardware(self):
        fixture = EXAMPLE.replace("by power-key", "by timer").replace("90,", "10,")
        with self.assertRaises(ValueError):
            evaluate(fixture)
        with self.assertRaises(ValueError):
            evaluate(fixture, True)
        fixture = "PianoInput: sim 2: power down\n" + fixture
        self.assertFalse(evaluate(fixture, True)["physical_key_verified"])
        with self.assertRaises(ValueError):
            evaluate(fixture)

    def test_require_one_coherent_cycle(self):
        for before, after in (("90,", "10,"), ("10, GPIO6", "90, GPIO6"), ("120 ms", "1500 ms"),
                              ("display-power=off", "display-power=on"), ("stopped", "running"),
                              ("suspend 5: woke", "suspend 6: woke"), ("wake #3", "wake #2"),
                              ("polling again", "stopped"), ("hz=119", "hz=60"), ("by power-key", "by usb"),
                              ("71 polls", "0 polls"), ("PianoInput: key", "PianoInput: sim 9\nPianoInput: key")):
            with self.subTest(before=before), self.assertRaises(ValueError):
                evaluate(EXAMPLE.replace(before, after))
        for text in (EXAMPLE + EXAMPLE, EXAMPLE + "piano-sleep: suspend 6 aborted"):
            with self.assertRaises(ValueError):
                evaluate(text)

    def test_key_trial_is_distinct(self):
        fixture = "PianoInput: sim 2: power down\n" + EXAMPLE.replace("90,", "10,").replace(
            "woke after 1.420 s by power-key; 71 polls",
            "samples 81, errors 0, test-delay 1600 ms, released 1 in 100 ms\n"
            "piano-sleep: suspend 5: woke after 1.605 s by test-key; 80 polls")
        result = evaluate(fixture, key_trial=True)
        self.assertFalse(result["physical_key_verified"])
        self.assertEqual(result["samples"], 81)
        self.assertEqual(result["release_ms"], 100)
        for timer, key in [(True, False), (False, False), (True, True)]:
            with self.assertRaises(ValueError):
                evaluate(fixture, timer, key)
        for before, after in (("10, GPIO6", "90, GPIO6"), ("errors 0", "errors 1"),
                              ("released 1", "released 0"), ("in 100 ms", "in 0 ms"),
                              ("samples 81", "samples 80"), ("samples", "missing"),
                              ("1600 ms", "0 ms"), ("1.605", "8.001"),
                              ("by test-key", "by power-key"), ("by test-key", "by timer")):
            with self.subTest(before=before), self.assertRaises(ValueError):
                evaluate(fixture.replace(before, after), key_trial=True)


if __name__ == "__main__":
    unittest.main()
