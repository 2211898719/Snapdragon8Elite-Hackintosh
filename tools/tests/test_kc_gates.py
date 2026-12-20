#!/usr/bin/env python3
"""Offline unit tests for tools/check-kc-gates.py (synthetic fixtures only).

Run: python3 -m unittest discover -s tools/tests -v
"""

import hashlib
import importlib.util
import os
import plistlib
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
TOOLS = REPO / "tools"


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


gates = load_module("check_kc_gates", TOOLS / "check-kc-gates.py")

SQE_GOOD = "9c8f009bea112d7c06dd2ccb67e889999459e53b92f0f4859f5ea0db067ad6b5"
SQE_STALE = "30ee3301534f95799d4afaf73864f3c369baa5a5dea8481e7f0cb8cc941f396c"
CDHASH = "4d91069d069327297110d7d12266a70c93ca0e28"


def make_plist_segment():
    doc = {
        "KMBuildVersion": "test",
        "_PrelinkInfoDictionary": [
            {"CFBundleIdentifier": "com.apple.iokit.IOStorageFamily",
             "IOKitPersonalities": {"IOBlockStorageDriver": {}}},
            {"CFBundleIdentifier": "com.unixnu.driver.ARMPlatformStandIn",
             "IOKitPersonalities": {"AppleKeyStore": {}, "Diagnostic": {}}},
        ],
    }
    return plistlib.dumps(doc)


def make_kc(applekeystore_count=22, personalities=True, bundles=None,
            metalv2=4, device=1, v2_ws=3, include_sqe=True, include_stale=False):
    parts = [b"AppleKeyStore" * applekeystore_count]
    parts.append(b"NativeAdrenoMetalV2" * metalv2)
    parts.append(b"NativeAdrenoMetalV2Device" * device)
    parts.append(b"piano_gpu_v2_ws" * v2_ws)
    names = bundles if bundles is not None else [
        "ARMPlatformStandIn", "PianoA830", "NativeUfs", "NativeRamBlock",
        "PianoDpu", "PianoPower", "PianoWifi", "PianoSensors",
        *[f"Extra{i}" for i in range(21)],
    ]
    for name in names:
        parts.append(f"com.unixnu.driver.{name}".encode())
    if personalities:
        parts.append(make_plist_segment())
    if include_sqe:
        parts.append(bytes.fromhex(SQE_GOOD))
    if include_stale:
        parts.append(bytes.fromhex(SQE_STALE))
    return b"\x00" * 16 + b"\x00".join(parts)


def make_trustcache(cdhash_present=True, num_entries=10001):
    """Header: u32 segment count + offsets; body: 24-byte records."""
    records = b""
    for i in range(num_entries):
        records += struct.pack("<I", 2) + bytes([i % 251]) * 20
    if cdhash_present:
        records += struct.pack("<I", 2) + bytes.fromhex(CDHASH)
    body = records
    header = struct.pack("<I", 1) + struct.pack("<I", 4 + 4)
    return header + body


class TestGate1(unittest.TestCase):
    def test_pass(self):
        ok, detail = gates.gate1_applekeystore(make_kc())
        self.assertTrue(ok, detail)

    def test_fail_low_count(self):
        ok, _ = gates.gate1_applekeystore(make_kc(applekeystore_count=15))  # plist adds 2 more
        self.assertFalse(ok)

    def test_fail_no_personality(self):
        ok, _ = gates.gate1_applekeystore(make_kc(personalities=False))
        self.assertFalse(ok)


class TestGate2(unittest.TestCase):
    def test_pass(self):
        self.assertTrue(gates.gate2_v2_switch(make_kc())[0])

    def test_fail_each_threshold(self):
        self.assertFalse(gates.gate2_v2_switch(make_kc(metalv2=2))[0])  # +1 from the Device substring
        self.assertFalse(gates.gate2_v2_switch(make_kc(device=0))[0])
        self.assertFalse(gates.gate2_v2_switch(make_kc(v2_ws=2))[0])


class TestGate3(unittest.TestCase):
    def test_pass(self):
        ok, _ = gates.gate3_firmware_pin([("board-obj", bytes.fromhex(SQE_GOOD))],
                                         SQE_GOOD, SQE_STALE)
        self.assertTrue(ok)

    def test_fail_expected_absent(self):
        ok, _ = gates.gate3_firmware_pin([("kc", b"\x00" * 32)], SQE_GOOD)
        self.assertFalse(ok)

    def test_fail_forbidden_present(self):
        blob = bytes.fromhex(SQE_GOOD) + bytes.fromhex(SQE_STALE)
        ok, _ = gates.gate3_firmware_pin([("kc", blob)], SQE_GOOD, SQE_STALE)
        self.assertFalse(ok)


class TestGate4(unittest.TestCase):
    def test_pass(self):
        ok, _ = gates.gate4_kext_integrity(make_kc())
        self.assertTrue(ok)

    def test_fail_missing_mandatory(self):
        ok, _ = gates.gate4_kext_integrity(
            make_kc(bundles=["ARMPlatformStandIn"] + [f"X{i}" for i in range(30)]))
        self.assertFalse(ok)

    def test_fail_too_few_bundles(self):
        ok, _ = gates.gate4_kext_integrity(make_kc(bundles=["ARMPlatformStandIn"]))
        self.assertFalse(ok)

    def test_log_pass_and_fail(self):
        good = "vtable check A vs B: 0 problem slots\nkeeping 60 kexts\n"
        self.assertTrue(gates.gate4_kext_integrity(make_kc(), good)[0])
        bad = "vtable check A vs B: 1 problem slots\nkeeping 60 kexts\n"
        self.assertFalse(gates.gate4_kext_integrity(make_kc(), bad)[0])
        low = "vtable check A vs B: 0 problem slots\nkeeping 59 kexts\n"
        self.assertFalse(gates.gate4_kext_integrity(make_kc(), low)[0])


    def test_no_vtable_evidence_and_nonzero_ending_in_zero_fail(self):
        kc = b' '.join(f'com.unixnu.driver.Test{n}'.encode() for n in range(29))
        kc += b' ' + b' '.join(f'com.unixnu.driver.{name}'.encode() for name in gates.MANDATORY_BUNDLES)
        for lines in ('keeping 60 kexts', 'vtable check sample: 10 problem slots\nkeeping 60 kexts'):
            self.assertFalse(gates.gate4_kext_integrity(kc, lines)[0])

class TestGate5(unittest.TestCase):
    def test_pass(self):
        ok, detail = gates.gate5_trustcache(make_trustcache(), CDHASH)
        self.assertTrue(ok, detail)

    def test_fail_cdhash_absent(self):
        ok, _ = gates.gate5_trustcache(make_trustcache(cdhash_present=False), CDHASH)
        self.assertFalse(ok)

    def test_fail_too_few_entries(self):
        ok, _ = gates.gate5_trustcache(make_trustcache(num_entries=100), CDHASH)
        self.assertFalse(ok)


class TestGitClean(unittest.TestCase):
    def _repo(self, dirty):
        tmp = tempfile.TemporaryDirectory()
        subprocess.run(["git", "init", "-q", tmp.name], check=True)
        env = dict(os.environ, GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t",
                   GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t")
        if not dirty:
            (Path(tmp.name) / "a.txt").write_text("x")
            subprocess.run(["git", "-C", tmp.name, "add", "."], check=True, env=env)
            subprocess.run(["git", "-C", tmp.name, "commit", "-qm", "init"],
                           check=True, env=env)
        else:
            (Path(tmp.name) / "untracked.txt").write_text("x")
        return tmp

    def test_clean_repo(self):
        with self._repo(False) as repo:
            ok, _ = gates.check_git_clean(repo)
            self.assertTrue(ok)

    def test_dirty_repo(self):
        with self._repo(True) as repo:
            ok, _ = gates.check_git_clean(repo)
            self.assertFalse(ok)


class TestCli(unittest.TestCase):
    def _write_fixtures(self, tmp):
        kc = Path(tmp) / "kc.bin"
        kc.write_bytes(make_kc())
        board = Path(tmp) / "PianoA830Board.o"
        board.write_bytes(bytes.fromhex(SQE_GOOD))
        trust = Path(tmp) / "kernel.macho.trustcache"
        trust.write_bytes(make_trustcache())
        log = Path(tmp) / "kc-build.log"
        log.write_text("vtable check A vs B: 0 problem slots\nkeeping 60 kexts\n")
        return kc, board, trust, log

    def _run(self, *args):
        return subprocess.run(
            [sys.executable, str(TOOLS / "check-kc-gates.py"), *map(str, args)],
            capture_output=True, text=True)

    def test_cli_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            kc, board, trust, log = self._write_fixtures(tmp)
            proc = self._run("--kc", kc, "--board-obj", board,
                             "--trustcache", trust, "--kc-log", log,
                             "--expect-sqe-sha256", SQE_GOOD,
                             "--forbid-sqe-sha256", SQE_STALE,
                             "--expect-bundle-cdhash", CDHASH)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            for gate in ("Gate 1", "Gate 2", "Gate 3", "Gate 4", "Gate 5"):
                self.assertIn(f"PASS  {gate}", proc.stdout)

    def test_cli_fail_bad_cdhash(self):
        with tempfile.TemporaryDirectory() as tmp:
            kc, board, trust, log = self._write_fixtures(tmp)
            proc = self._run("--kc", kc, "--board-obj", board,
                             "--trustcache", trust, "--kc-log", log,
                             "--expect-sqe-sha256", SQE_GOOD,
                             "--expect-bundle-cdhash", "ff" * 20)
            self.assertEqual(proc.returncode, 1)
            self.assertIn("FAIL  Gate 5", proc.stdout)

    def test_cli_json(self):
        with tempfile.TemporaryDirectory() as tmp:
            kc, board, trust, log = self._write_fixtures(tmp)
            proc = self._run("--kc", kc, "--board-obj", board,
                             "--trustcache", trust, "--kc-log", log,
                             "--expect-sqe-sha256", SQE_GOOD,
                             "--expect-bundle-cdhash", CDHASH, "--json")
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            import json
            report = json.loads(proc.stdout[proc.stdout.index("{"):])
            self.assertTrue(report["pass"])
            self.assertEqual(len(report["results"]), 5)


if __name__ == "__main__":
    unittest.main()
