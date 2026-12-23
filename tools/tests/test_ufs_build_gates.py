#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Source-level guards for the native UFS kext build and its GIC SPI completion path.

Pins the contracts that must not drift without a matching edit: the build script drops
the poll-only define, carries the drivers include, and probes the kernel's exports for
the CPU QoS symbol; the driver declares the four armcpu_spi entry points as strong
imports and publishes IRQ mode before unmasking the host controller's interrupt enable.

Run: python3 -m unittest discover -s tools/tests -v
"""

import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
BUILD_SCRIPT = REPO / "tooling" / "k27" / "build-native-ufs.sh"
DRIVER_SOURCE = REPO / "drivers" / "NativeUfs" / "NativeUfs.cpp"


class UfsBuildGateTest(unittest.TestCase):
    def test_build_native_ufs_drops_poll_only_and_adds_drivers_include(self):
        script = BUILD_SCRIPT.read_text()
        self.assertNotIn("NATIVE_UFS_POLL_ONLY", script)
        self.assertIn('-I "$D/drivers/include"', script)
        self.assertIn("NATIVE_UFS_CPU_QOS=1", script)
        self.assertIn("piano_find_llvm_nm", script)
        self.assertIn("piano_cpuidle_latency_hold", script)
        self.assertIn("${K27_KERNEL:-$K/out/k27/kernel-k27-0059-native.macho}", script)

    def test_native_ufs_spi_exports_and_enable_sequence(self):
        source = DRIVER_SOURCE.read_text()
        self.assertNotIn("NATIVE_UFS_POLL_ONLY", source)
        self.assertNotIn("armcpu_spi_mask", source)
        for line in source.splitlines():
            if "armcpu_spi_" in line:
                self.assertNotIn("weak_import", line)
        self.assertIn("armcpu_spi_attach", source)
        self.assertIn("armcpu_spi_enable", source)
        self.assertIn("armcpu_spi_disable", source)
        self.assertIn("kUfsIrqReadbackLevel = 0xA003u", source)

        start = source.index("static void hostEnableInterrupt (void)")
        end = source.index("\n}\n", start)
        body = source[start:end]
        markers = [
            "hostWrite (0x24, 0)",
            "armcpu_spi_attach",
            "__atomic_store_n (&gIrqMode, true, __ATOMIC_RELEASE)",
            "hostWrite (0x24, 1)",
        ]
        positions = []
        for marker in markers:
            self.assertIn(marker, body)
            positions.append(body.index(marker))
        self.assertEqual(positions, sorted(positions))


if __name__ == "__main__":
    unittest.main()