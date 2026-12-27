"""Device-specific settings must not change other models' defaults."""
import runpy
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROFILE = ROOT / "configs/profiles/piano-16-512.toml"
TARGET = dict(PIANO_RAM_GB="16", PIANO_STORAGE_GB="512", PIANO_DATA_STORE_LBA="130000000")
profile = runpy.run_path(str(ROOT / "tooling/adt/profile_args.py"))


class DeviceProfileTests(unittest.TestCase):
    def test_require_target_tiers_and_store(self):
        for key in TARGET:
            env = TARGET.copy()
            del env[key]
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                profile["load_profile"](PROFILE, env)
        for ram, storage in (("12", "512"), ("24", "512"), ("auto", "512"),
                             ("16", "256"), ("16", "1024")):
            with self.subTest(ram=ram, storage=storage), self.assertRaises(ValueError):
                profile["load_profile"](PROFILE, dict(TARGET, PIANO_RAM_GB=ram, PIANO_STORAGE_GB=storage))

    def test_measured_settings(self):
        args = profile["load_profile"](PROFILE, TARGET)
        names = {a.split("=", 1)[0] for a in args}
        self.assertEqual(len(names), len(args))
        self.assertTrue(set("""
            piano-dpu-modes=120 piano-mem-mode=adopted piano-input=2 piano-metal-v2-client=2
            piano-metal-v2-ws=1 piano-gpu-pt-2m=0 piano-audio-mic-gain=114
            piano-audio-recover-stereo=2 piano-audio-gain=231 piano-audio-ceiling=1
            piano-wifi-awdl=1 piano-wifi-awdl-stream=1
            piano-sleep=1 piano-sleep-max=8 piano-sleep-poll=20 piano-sleep-wake=1
            piano-idle-wfi-mask=8 piano-thermal=2 piano-touch=2 data-persist=2
            """.split()).issubset(args))
        self.assertFalse(names.intersection({"piano-input-sim", "piano-sleep-test-key-ms",
                                           "piano-wifi-awdl-bulk", "piano-reset-after",
                                           "data-store-replace", "data-store-flatten"}))

    def test_loader_and_adt_budgets(self):
        builder = runpy.run_path(str(ROOT / "tooling/bootimg/build-ram-images.py"))
        boot = types.SimpleNamespace(**runpy.run_path(str(ROOT / "tooling/adt/boot_args.py")))
        args = profile["load_profile"](PROFILE, TARGET)
        base = builder["deny_exec"](args, (), [])
        base = [v for v in base if not v.startswith("data-persist=")]
        base.extend(["data-persist=2", "droidvm-utc=20261220120000"])
        one, smp, tail = builder["boot_entry_args"](boot, base)
        self.assertIn("piano-metal-v2-client=2", tail)
        for line in (one, smp):
            self.assertIn("piano-metal-v2-ws=1", line.split())
            self.assertIn("piano-mem-mode=adopted", line.split())
            merged = " ".join([line, *tail]).encode()
            self.assertLessEqual(len(line.encode()), 1008)
            self.assertLessEqual(len(merged), 4095)
            self.assertLess(len(boot.legacy_clip(merged)), 1023)
