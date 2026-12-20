#!/usr/bin/env python3
"""Offline unit tests for tools/gen-identity.py, tools/install-volatile.py,
and tools/doctor.sh. Pure Python 3 stdlib; no device, no network, no builds.

Run: python3 -m unittest discover -s tools/tests -v
"""

import hashlib
import importlib.util
import os
import re
import stat
import subprocess
import sys
import tempfile
import unittest
import uuid
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
TOOLS = REPO / "tools"


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


gen_identity = load_module("gen_identity", TOOLS / "gen-identity.py")
install_volatile = load_module("install_volatile", TOOLS / "install-volatile.py")

SERIAL_RE = re.compile(r"^[CDFGHJKLMNPQRTVWXY0123456789]{10}$")
MAC_RE = re.compile(r"^([0-9a-f]{2}:){3}[0-9a-f]{2}$")


class TestGenIdentity(unittest.TestCase):
    def test_new_identity_formats(self):
        ident = gen_identity.new_identity()
        self.assertTrue(SERIAL_RE.match(ident["PIANO_SERIAL"]),
                        ident["PIANO_SERIAL"])
        self.assertTrue(MAC_RE.match(ident["PIANO_MAC_PREFIX"]))
        first = int(ident["PIANO_MAC_PREFIX"].split(":")[0], 16)
        # Locally administered (bit 1 set) and unicast (bit 0 clear).
        self.assertEqual(first & 0x01, 0, "MAC prefix must be unicast")
        self.assertEqual(first & 0x02, 0x02, "MAC prefix must be locally administered")
        parsed = uuid.UUID(ident["PIANO_PLATFORM_UUID"])
        self.assertEqual(parsed.version, 4)
        self.assertEqual(ident["PIANO_PLATFORM_UUID"], ident["PIANO_PLATFORM_UUID"].upper())

    def test_print_writes_nothing(self):
        with tempfile.TemporaryDirectory() as tmp:
            env = Path(tmp) / "config" / "machine.env"
            rc = gen_identity.main(["--print", "--env-file", str(env)])
            self.assertEqual(rc, 0)
            self.assertFalse(env.exists())

    def test_write_creates_0600_and_refuses_second_without_force(self):
        with tempfile.TemporaryDirectory() as tmp:
            env = Path(tmp) / "config" / "machine.env"
            self.assertEqual(gen_identity.main(["--env-file", str(env)]), 0)
            self.assertTrue(env.is_file())
            self.assertEqual(stat.S_IMODE(env.stat().st_mode), 0o600)
            first = env.read_text()
            self.assertTrue(re.search(r"^PIANO_SERIAL=[CDFGHJKLMNPQRTVWXY0123456789]{10}$", first, re.MULTILINE))
            # Second run without --force must refuse and leave the file alone.
            self.assertEqual(gen_identity.main(["--env-file", str(env)]), 1)
            self.assertEqual(env.read_text(), first)
            # --force replaces the identity.
            self.assertEqual(gen_identity.main(["--env-file", str(env), "--force"]), 0)
            self.assertNotEqual(env.read_text(), first)

    def test_example_is_copied_when_present(self):
        with tempfile.TemporaryDirectory() as tmp:
            example = Path(tmp) / "config" / "machine.env.example"
            example.parent.mkdir(parents=True)
            example.write_text("# template\nPIANO_SERIAL=\n")
            env = Path(tmp) / "config" / "machine.env"
            self.assertEqual(gen_identity.main(["--env-file", str(env)]), 0)
            self.assertIn("# template", env.read_text())
            self.assertTrue(re.search(r"^PIANO_SERIAL=[CDFGHJKLMNPQRTVWXY0123456789]{10}$", env.read_text(), re.MULTILINE))


class TestInstallVolatile(unittest.TestCase):
    def test_parse_meminfo_kb(self):
        self.assertEqual(install_volatile.parse_meminfo_kb("MemTotal:       22966628 kB\n"), 22966628)
        self.assertIsNone(install_volatile.parse_meminfo_kb("MemFree: 1 kB\n"))
        self.assertIsNone(install_volatile.parse_meminfo_kb(""))

    def test_select_variant_thresholds(self):
        self.assertEqual(install_volatile.select_variant_for_kb(22966628), "24g")
        self.assertEqual(install_volatile.select_variant_for_kb(18 * 1024 * 1024), "24g")
        self.assertEqual(install_volatile.select_variant_for_kb(15000000), "16g")
        self.assertEqual(install_volatile.select_variant_for_kb(13 * 1024 * 1024), "16g")
        self.assertEqual(install_volatile.select_variant_for_kb(11000000), "12g")
        self.assertEqual(install_volatile.select_variant_for_kb(None), "12g")

    def test_detect_ram_fallback_when_adb_missing(self):
        # Force a PATH without adb.
        env = dict(os.environ)
        env["PATH"] = ""
        with tempfile.TemporaryDirectory() as tmp:
            real_which = install_volatile.shutil.which
            try:
                install_volatile.shutil.which = lambda name: None
                kb, warning = install_volatile.detect_ram_kb()
            finally:
                install_volatile.shutil.which = real_which
        self.assertIsNone(kb)
        self.assertTrue(warning)
        self.assertEqual(install_volatile.select_variant_for_kb(kb), "12g")

    def test_detect_ram_via_injected_runner(self):
        def runner(argv):
            self.assertEqual(argv, ["adb", "shell", "cat", "/proc/meminfo"])
            return 0, "MemTotal:       22966628 kB\nMemFree: 1 kB\n", ""
        kb, warning = install_volatile.detect_ram_kb(runner=runner, which=lambda name: "/usr/bin/adb")
        self.assertEqual(kb, 22966628)
        self.assertIsNone(warning)
        self.assertEqual(install_volatile.select_variant_for_kb(kb), "24g")

    def _mock_package(self, tmp):
        pkg = Path(tmp)
        data = b"\x00" * 16
        (pkg / "boot-piano-macos-ram-24g.img").write_bytes(data)
        manifest = {"variants": [{
            "ram": "24g",
            "file": "boot-piano-macos-ram-24g.img",
            "sha256": hashlib.sha256(data).hexdigest(),
            "window": "0x540000000",
            "volatile_mib": 3072,
        }]}
        (pkg / "manifest.json").write_text(__import__("json").dumps(manifest))
        return pkg

    def test_verify_manifest_entry_passes_and_rejects_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg = self._mock_package(tmp)
            entry = install_volatile.load_manifest(pkg)["variants"][0]
            self.assertEqual(install_volatile.verify_manifest_entry(pkg, entry).name,
                             "boot-piano-macos-ram-24g.img")
            bad = dict(entry, sha256="0" * 64)
            with self.assertRaises(SystemExit):
                install_volatile.verify_manifest_entry(pkg, bad)
            missing = dict(entry, file="nope.img")
            with self.assertRaises(SystemExit):
                install_volatile.verify_manifest_entry(pkg, missing)

    def test_main_ram_override_prints_command(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg = self._mock_package(tmp)
            proc = subprocess.run(
                [sys.executable, str(TOOLS / "install-volatile.py"),
                 "--ram", "24", "--package-dir", str(pkg)],
                capture_output=True, text=True)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertIn(f"fastboot boot {pkg / 'boot-piano-macos-ram-24g.img'}",
                          proc.stdout)
            self.assertNotIn("fastboot flash", proc.stdout)


class TestDoctor(unittest.TestCase):
    def test_doctor_runs_and_does_not_modify_workspace(self):
        before = {str(p.relative_to(REPO)): p.stat().st_mtime_ns
                  for p in REPO.rglob("*") if p.is_file() and ".git" not in p.parts}
        proc = subprocess.run([str(TOOLS / "doctor.sh")], cwd=str(REPO),
                              capture_output=True, text=True, timeout=120)
        self.assertIn("== summary:", proc.stdout)
        self.assertIn("PASS", proc.stdout)
        after = {str(p.relative_to(REPO)): p.stat().st_mtime_ns
                 for p in REPO.rglob("*") if p.is_file() and ".git" not in p.parts}
        self.assertEqual(before, after, "doctor.sh must not modify the workspace")
        # Exit code may be 1 if this host lacks adb/fastboot; only the
        # read-only/summary behaviour is asserted here.


if __name__ == "__main__":
    unittest.main()
