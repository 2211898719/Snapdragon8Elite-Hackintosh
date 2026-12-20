#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Source-parity tests for the backported kext drivers: AWDL Wi-Fi, MT2 trackpad, full-range
backlight, dynamic-refresh display/DPU, and the power/thermal kext sources.

Checks that every ported source file and boot-arg reader exists under drivers/, that the updated
tooling/k27/build-native-*.sh scripts pass bash -n with zero functional package/ paths and wire in
the new translation units, and that the touched trees carry no forbidden artifacts.

Run: python3 -m unittest discover -s tools/tests -v
"""

import json
import subprocess
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DRIVERS = REPO / "drivers"
K27 = REPO / "tooling" / "k27"

# Every file this backport added, with the license marker it must carry near the top.
NEW_FILES = {
    "PianoWifi": ["NwAwdlProto.c", "NwAwdlProto.h", "PianoWifiAwdl.h", "WifiAwdlCore.h",
                  "WifiAwdlEngine.h", "WifiAwdlIoucRing.h", "WifiAwdlProbe.h", "WifiHe.h",
                  "tests/awdl_host.cpp", "tests/datapath.cpp", "tests/he.cpp",
                  "tests/he_assoc.cpp", "tests/pcie_sleep_host.cpp"],
    "PianoKeyboard": ["PianoClickpad.h", "PianoI2cRecovery.h", "PianoMt2.h",
                      "tests/test_i2c_recovery_host.cpp"],
    "NativeGopDisplay": ["GopDensity.h", "GopPacing.h", "GopScale.h", "SwapChainTimeline.h",
                         "tests/density.cpp", "tests/flip-boot-back.cpp", "tests/scale-policy.cpp",
                         "tests/scaling.cpp", "tests/swap-timeline.cpp",
                         "tests/test_dyn_refresh_host.cpp"],
    "PianoDpu": ["DpuCursorYield.h", "DpuScale.h", "PianoDpuTelemetry.h", "SleepScanout.h",
                 "tests/dpu_cursor_yield_host.cpp", "tests/sleep_scanout_host.cpp"],
    "PianoPower": ["Dio4485Switch.h", "OtgPolicy.h", "PianoMcaScan.h", "PianoMcaScan_v2.h",
                   "UsbcWake.h", "tests/test_mca_os4_scan_host.cpp",
                   "tests/usbc_wake_otg_mux_host.cpp"],
    "PianoThermal": ["PianoMemlat.h", "SchedulerCallbacks.inc", "Schedutil.h",
                     "ThermalEnvelope.h", "tests/envelope_governor_host.cpp",
                     "tests/governor_model_host.cpp", "tests/registered_callbacks.inc",
                     "tests/schedutil_busy_host.cpp"],
}

# The scripts this backport updated, and the new translation units / checks each must wire in.
UPDATED_SCRIPTS = {
    "build-native-piano-wifi.sh": ["NwAwdlProto.c", "awdl_host"],
    "build-native-piano-wifi-ethernet.sh": ["NwAwdlProto.c", "awdl_host", "awdlIfIoctl",
                                            "awdlIfOutput", "awdlStatsSysctl",
                                            "__ZN18IOBasicOutputQueue"],
    "build-native-gop-display.sh": ["resolveInitialM3Mode(", "copyMatchingService("],
    "build-native-piano-dpu.sh": ["dpu_cursor_yield_host", "__ZNK9IOSurface20getMapCacheAttributeEv"],
    "build-native-piano-power.sh": ["usbc_wake_otg_mux_host"],
    "build-native-piano-thermal.sh": ["envelope_governor_host", "governor_model_host"],
}

# Every build-native script in the touched subsystems (updated or not) must stay clean.
TOUCHED_SCRIPTS = sorted(set(list(UPDATED_SCRIPTS) + [
    "build-native-piano-keyboard.sh", "build-native-piano-backlight.sh"]))

BINARY_MAGICS = (b"\xcf\xfa\xed\xfe", b"\xfe\xed\xfa\xcf", b"\xce\xfa\xed\xfe",
                 b"\xfe\xed\xfa\xce", b"\x7fELF", b"PK\x03\x04", b"\x1f\x8b")


def read(rel):
    path = REPO / rel
    assert path.is_file(), f"missing {rel}"
    return path.read_text()


class WifiAwindowsTests(unittest.TestCase):
    def test_awdl_sources_and_boot_arg_readers_exist(self):
        for name in NEW_FILES["PianoWifi"]:
            self.assertTrue((DRIVERS / "PianoWifi" / name).is_file(), f"PianoWifi/{name}")
        ethernet = read("drivers/PianoWifi/PianoWifiEthernet.cpp")
        self.assertIn('PE_parse_boot_argn("piano-wifi-awdl"', ethernet)
        self.assertIn('PE_parse_boot_argn("piano-wifi-en0-name"', ethernet)
        wifi = read("drivers/PianoWifi/PianoWifi.cpp")
        self.assertIn('PE_parse_boot_argn("piano-wifi-country"', wifi)
        # The country is a per-device boot argument validated at parse time, never a baked default.
        self.assertIn("countryValid", wifi)


class InputAndBacklightTests(unittest.TestCase):
    def test_mt2_clickpad_sources_exist(self):
        for name in NEW_FILES["PianoKeyboard"]:
            self.assertTrue((DRIVERS / "PianoKeyboard" / name).is_file(), f"PianoKeyboard/{name}")
        keyboard = read("drivers/PianoKeyboard/PianoKeyboard.cpp")
        self.assertIn("piano-keyboard-mt2", keyboard)

    def test_full_range_backlight_reader_exists(self):
        backlight = read("drivers/PianoBacklight/PianoBacklight.cpp")
        self.assertIn("piano-backlight-full-range", backlight)


class DisplayAndDpuTests(unittest.TestCase):
    def test_dynamic_refresh_sources_exist(self):
        for name in NEW_FILES["NativeGopDisplay"]:
            self.assertTrue((DRIVERS / "NativeGopDisplay" / name).is_file(),
                            f"NativeGopDisplay/{name}")
        for name in NEW_FILES["PianoDpu"]:
            self.assertTrue((DRIVERS / "PianoDpu" / name).is_file(), f"PianoDpu/{name}")
        gop = read("drivers/NativeGopDisplay/NativeGopDisplay.cpp")
        self.assertIn("native-gop-display-dyn-refresh", gop)
        slices = read("drivers/PianoDpu/DpuSliceArgs.h")
        self.assertIn("native-gop-display-dyn-refresh", slices)


class PowerAndThermalTests(unittest.TestCase):
    def test_mca_scan_sources_exist(self):
        for name in NEW_FILES["PianoPower"]:
            self.assertTrue((DRIVERS / "PianoPower" / name).is_file(), f"PianoPower/{name}")
        power = read("drivers/PianoPower/PianoPower.cpp")
        self.assertIn("piano-power-mca-scan", power)

    def test_thermal_kext_sources_exist(self):
        for name in NEW_FILES["PianoThermal"]:
            self.assertTrue((DRIVERS / "PianoThermal" / name).is_file(),
                            f"PianoThermal/{name}")


class LicenseTests(unittest.TestCase):
    def test_new_files_carry_a_license_marker(self):
        for directory, names in NEW_FILES.items():
            for name in names:
                path = DRIVERS / directory / name
                head = "\n".join(path.read_text().splitlines()[:15])
                self.assertTrue("SPDX" in head or "Copyright" in head or "License" in head,
                                f"{directory}/{name} has no license marker")


class BuildScriptTests(unittest.TestCase):
    def test_updated_scripts_pass_bash_n(self):
        for name in TOUCHED_SCRIPTS:
            result = subprocess.run(["bash", "-n", str(K27 / name)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, f"{name}: {result.stderr}")

    def test_updated_scripts_have_no_functional_package_paths(self):
        for name in TOUCHED_SCRIPTS:
            for lineno, line in enumerate((K27 / name).read_text().splitlines(), 1):
                if line.lstrip().startswith("#"):
                    continue
                self.assertNotIn("package/", line, f"{name}:{lineno} keeps a package/ path")

    def test_updated_scripts_wire_in_the_new_translation_units(self):
        for name, needles in UPDATED_SCRIPTS.items():
            text = (K27 / name).read_text()
            for needle in needles:
                self.assertIn(needle, text, f"{name} does not reference {needle}")


class ArtifactTests(unittest.TestCase):
    def test_no_forbidden_artifacts_in_the_touched_trees(self):
        for directory in list(NEW_FILES) + ["PianoBacklight"]:
            root = DRIVERS / directory
            for path in sorted(root.rglob("*")):
                if not path.is_file():
                    continue
                self.assertNotIn(path.suffix, (".bak", ".orig", ".o", ".a", ".dylib"),
                                 f"{path.relative_to(REPO)}")
                self.assertFalse(path.name.endswith(".bak") or ".bak." in path.name,
                                 f"{path.relative_to(REPO)}")
                size = path.stat().st_size
                self.assertLessEqual(size, 2 * 1024 * 1024, f"{path.relative_to(REPO)} exceeds 2 MiB")
                head = path.read_bytes()[:8192]
                self.assertFalse(any(head.startswith(m) for m in BINARY_MAGICS) or b"\0" in head[:1024],
                                 f"{path.relative_to(REPO)} looks binary")

    def test_wifi_ethernet_descriptor_declares_the_private_kpi(self):
        doc = json.loads(read("tooling/k27/kext/PianoWifiEthernet.json"))
        libraries = doc.get("libraries", {})
        self.assertIn("com.apple.kpi.private", libraries)


if __name__ == "__main__":
    unittest.main()