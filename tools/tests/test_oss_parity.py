#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline unit tests for tools/check-oss-parity.py (temp fixtures + the real repo).

Run: python3 -m unittest discover -s tools/tests -v
"""

import importlib.util
import json
import shutil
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


parity = load_module("check_oss_parity", TOOLS / "check-oss-parity.py")


class TestBackupSuffixes(unittest.TestCase):
    def test_flags_backups(self):
        names = ["drivers/X/a.c.bak", "drivers/X/b.c.orig", "drivers/X/c.rej", "d.swp",
                 "e.c.fix12bak", "f.c.pre-2026", "drivers/ok.c"]
        self.assertEqual(parity.find_backup_suffixes(names),
                         sorted(["drivers/X/a.c.bak", "drivers/X/b.c.orig", "drivers/X/c.rej",
                                 "d.swp", "e.c.fix12bak", "f.c.pre-2026"]))

    def test_clean(self):
        self.assertEqual(parity.find_backup_suffixes(["a.c", "b.h", "README.md"]), [])


class TestForbiddenBinaries(unittest.TestCase):
    def _repo(self, files):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        for name, data in files.items():
            p = root / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        return root

    def test_flags_suffix_magic_and_size(self):
        big = b"x" * (parity.MAX_BYTES + 1)
        root = self._repo({
            "out/libfoo.o": b"\0" * 16,
            "firmware/x.mbn": b"\0" * 16,
            "media/clip.mp4": b"\0" * 16,
            "elf.bin-ish": b"\x7fELF" + b"\0" * 16,
            "macho-ish.c": b"\xcf\xfa\xed\xfe" + b"\0" * 16,
            "huge.c": big,
            "clean.c": b"int main(void) { return 0; }\n",
        })
        names = ["out/libfoo.o", "firmware/x.mbn", "media/clip.mp4", "elf.bin-ish",
                 "macho-ish.c", "huge.c", "clean.c"]
        bad = parity.find_forbidden_binaries(names, root)
        joined = " | ".join(bad)
        self.assertIn("out/libfoo.o (forbidden suffix)", joined)
        self.assertIn("firmware/x.mbn (forbidden suffix)", joined)
        self.assertIn("media/clip.mp4 (forbidden suffix)", joined)
        self.assertIn("elf.bin-ish (binary magic)", joined)
        self.assertIn("macho-ish.c (binary magic)", joined)
        self.assertIn("huge.c (over 2 MiB)", joined)
        self.assertNotIn("clean.c", joined)

    def test_clean_repo_passes(self):
        self.assertEqual(parity.find_forbidden_binaries(parity.tracked_files(REPO), REPO), [])


class TestStalePackageRefs(unittest.TestCase):
    def _write(self, text):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        d = Path(tmp.name) / "tooling" / "k27"
        d.mkdir(parents=True)
        (d / "build-native-thing.sh").write_text(text)
        return Path(tmp.name)

    def test_prose_is_not_a_path_reference(self):
        root = self._write(
            "# Build package/PianoVideo (the video core)\n"
            '|| { echo "Error: package/PianoVideo/$f has drifted from package/PianoPower/$f" >&2; exit 1; }\n')
        self.assertEqual(parity.find_stale_package_refs(root), [])

    def test_path_references_are_flagged(self):
        root = self._write(
            'P=$D/package/PianoVideo\n'
            'diff <(tail -n +4 "$P/$f") <(tail -n +2 "$D/package/PianoPower/$f")\n'
            'cp "package/include/X.h" out/\n')
        hits = parity.find_stale_package_refs(root)
        self.assertEqual(len(hits), 3, hits)

    def test_real_repo_is_clean(self):
        self.assertEqual(parity.find_stale_package_refs(REPO), [])


class TestUserlandSources(unittest.TestCase):
    def _write(self, text):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        (root / "configs").mkdir(parents=True)
        (root / "configs/userland.toml").write_text(text)
        return root

    def test_planned_skipped_nonplanned_fails(self):
        root = self._write(
            '[[unit]]\nname = "ready"\ndefault_on = true\n\n'
            '[[unit.file]]\nsource = "tooling/exists.sh"\n\n'
            '[[unit]]\nname = "pending"\nstatus = "planned"\n\n'
            '[[unit.file]]\nsource = "tooling/not-merged-yet.sh"\n')
        (root / "tooling").mkdir()
        (root / "tooling/exists.sh").write_text("#!/bin/sh\n")
        missing, skipped = parity.find_missing_userland_sources(root)
        self.assertEqual(missing, [])
        self.assertEqual(skipped, ["tooling/not-merged-yet.sh"])

    def test_missing_nonplanned_reported(self):
        root = self._write('[[unit]]\nname = "ready"\n\n[[unit.file]]\nsource = "gone.sh"\n')
        missing, skipped = parity.find_missing_userland_sources(root)
        self.assertEqual(missing, ["gone.sh"])
        self.assertEqual(skipped, [])

    def test_real_repo_all_present(self):
        missing, _ = parity.find_missing_userland_sources(REPO)
        self.assertEqual(missing, [])


class TestProfiles(unittest.TestCase):
    def _run(self, text, name="piano-120hz.toml"):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        (root / "configs" / "profiles").mkdir(parents=True)
        (root / "configs" / "profiles" / name).write_text(text)
        return parity.check_profiles(root)

    def test_clean(self):
        self.assertEqual(self._run('boot-args = "piano-dpu-modes=120"\n'), [])

    def test_overlong_boot_arg(self):
        self.assertTrue(any("> 1008" in i for i in self._run('boot-args = "' + "a" * 1009 + '"\n')))

    def test_combined_over_4095(self):
        issues = self._run('boot-args = "' + "a" * 1100 + '"\nboot-args-extra = "' + "b" * 1100
                           + '"\nboot-args-more = "' + "c" * 1100 + '"\nboot-args-final = "' + "d" * 1100 + '"\n')
        self.assertTrue(any("> 4095" in i for i in issues), issues)

    def test_reset_after_and_bluetoothd_and_identifiers(self):
        text = ('boot-args = "piano-reset-after=30"\n'
                'serial = "A1B2C3D4E5"\n'
                'mac = "aa:bb:cc:dd:ee:ff"\n')   # the allowlist's documentation-example MAC
        issues = self._run(text)
        joined = " | ".join(issues)
        self.assertIn("piano-reset-after", joined)
        self.assertTrue(any("serial" in i for i in issues), issues)
        self.assertTrue(any("MAC" in i for i in issues), issues)

    def test_absent_directory_is_clean(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.assertEqual(parity.check_profiles(Path(tmp.name)), [])

    def test_args_array_clean(self):
        # Positive: the batch-1 `args = [...]` schema (multi-line, trailing-comma style) passes.
        text = ('format = 1\n'
                'name = "piano-120hz-v2"\n'
                'refresh_hz = 120\n'
                'args = [\n'
                '  "kt_fixed_zones=120" ,\n'
                '  "piano-dpu-modes=120" ,\n'
                ']\n')
        self.assertEqual(self._run(text), [])

    def test_args_array_over_4095(self):
        # Negative: unique tokens whose joined total overflows the merge buffer.
        toks = [f'  "t{i}={"v" * 60}" ,' for i in range(80)]
        text = 'refresh_hz = 120\nargs = [\n' + "\n".join(toks) + '\n]\n'
        issues = self._run(text)
        self.assertTrue(any("> 4095" in i for i in issues), issues)

    def test_args_array_overlong_token(self):
        text = 'args = [\n  "' + "a" * 1009 + '" ,\n]\n'
        self.assertTrue(any("> 1008" in i for i in self._run(text)))

    def test_args_array_data_store_lba(self):
        text = 'args = [\n  "data-store-lba=19313664" ,\n]\n'
        self.assertTrue(any("data-store-lba" in i for i in self._run(text)))

    def test_args_array_forbidden_keys_and_duplicates(self):
        text = ('args = [\n'
                '  "piano-reset-after=30" ,\n'
                '  "piano-wifi-country=US" ,\n'
                '  "smp=1" ,\n'
                '  "smp=0" ,\n'
                '  "bluetoothd-disable=1" ,\n'
                ']\n')
        issues = self._run(text)
        joined = " | ".join(issues)
        self.assertIn("piano-reset-after", joined)
        self.assertIn("piano-wifi-country", joined)
        self.assertIn("duplicate boot-arg key smp", joined)
        self.assertTrue(any("bluetoothd" in i for i in issues), issues)

    def test_args_array_private_identifiers(self):
        text = ('args = [\n'
                '  "eth-mac=aa:bb:cc:dd:ee:ff" ,\n'
                '  "dev-uuid=11111111-2222-3333-4444-555555555555" ,\n'
                ']\n')
        issues = self._run(text)
        joined = " | ".join(issues)
        self.assertIn("MAC", joined)
        self.assertIn("UUID", joined)

    def test_refresh_hz_and_dpu_60(self):
        self.assertTrue(any("refresh_hz" in i for i in self._run('refresh_hz = 60\nargs = []\n')))
        self.assertTrue(any("piano-dpu-modes=60" in i
                            for i in self._run('args = [\n  "piano-dpu-modes=60" ,\n]\n')))

    def test_duplicate_top_level_keys(self):
        issues = self._run('name = "a"\nname = "b"\n')
        self.assertTrue(any("duplicate" in i.lower() for i in issues), issues)

    def test_args_array_batch1_schema_compatible(self):
        # Positive: the batch-1 profile schema in shape (leading comments, format, name,
        # refresh_hz, optional_env, a multi-line args array in the trailing-space-comma
        # style, the long-boot-args selector) passes clean — including the boot_args.fit()
        # cross-check against the repository's own tooling/adt/boot_args.py.
        text = ('# Public, machine-independent V2 baseline. 120 Hz only.\n'
                '# PIANO_DATA_STORE_LBA is required at build time for the selected device and seed.\n'
                '# PIANO_WIFI_COUNTRY and PIANO_DEBUG_FLAGS are optional local overrides.\n'
                'format = 1\n'
                'name = "piano-120hz-v2"\n'
                'refresh_hz = 120\n'
                'optional_env = ["PIANO_WIFI_COUNTRY", "PIANO_DEBUG_FLAGS", "PIANO_DATA_STORE_LBA"]\n'
                'args = [\n'
                '  "kt_fixed_zones=120" ,\n'
                '  "-no_slto_panic" ,\n'
                '  "smp=1" ,\n'
                '  "piano-long-boot-args=1" ,\n'
                '  "native-ufs-root=1" ,\n'
                '  "native-ufs-root-part=macos" ,\n'
                '  "data-store-concurrent=2" ,\n'
                '  "data-store-write-back=1" ,\n'
                '  "piano-metal-v2-ws=1" ,\n'
                '  "piano-dpu-modes=120" ,\n'
                '  "native-gop-display-flip=1" ,\n'
                ']\n')
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        (root / "configs" / "profiles").mkdir(parents=True)
        (root / "configs" / "profiles" / "piano-120hz-v2.toml").write_text(text)
        adt = root / "tooling" / "adt"
        adt.mkdir(parents=True)
        shutil.copyfile(REPO / "tooling" / "adt" / "boot_args.py", adt / "boot_args.py")
        self.assertEqual(parity.check_profiles(root), [])


class TestPatchSeries(unittest.TestCase):
    VALID = ("diff --git a/bsd/kern/x.c b/bsd/kern/x.c\n"
             "--- a/bsd/kern/x.c\n"
             "+++ b/bsd/kern/x.c\n"
             "@@ -1,2 +1,3 @@\n a\n+b\n c\n")

    def _root(self, files):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        for rel, text in files.items():
            p = root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(text)
        return root

    def test_valid_series_passes(self):
        root = self._root({"k27/patches/k27/0053-a.patch": self.VALID,
                           "k27/patches/k27/0054-b.patch": self.VALID})
        self.assertEqual(parity.check_patch_series(root), [])

    def test_missing_header_fails(self):
        root = self._root({"k27/patches/k27/0055-broken.patch": "just some text\n"})
        issues = parity.check_patch_series(root)
        self.assertTrue(any("no valid diff header" in i for i in issues), issues)

    def test_duplicate_prefix_fails(self):
        root = self._root({"k27/patches/k27/0056-a.patch": self.VALID,
                           "k27/patches/k27/0056-b.patch": self.VALID})
        issues = parity.check_patch_series(root)
        self.assertTrue(any("duplicate patch prefix 0056" in i for i in issues), issues)

    def test_real_repo_series_is_clean(self):
        self.assertEqual(parity.check_patch_series(REPO), [])


class TestCli(unittest.TestCase):
    def test_real_repo_passes(self):
        proc = subprocess.run([sys.executable, str(TOOLS / "check-oss-parity.py"), "--json"],
                              capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        report = json.loads(proc.stdout[proc.stdout.index("{"):])
        self.assertTrue(report["pass"])
        self.assertEqual(len(report["results"]), 6)

    def test_fixture_repo_fails_clearly(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            (root / "tooling/k27").mkdir(parents=True)
            (root / "tooling/k27/build-native-x.sh").write_text("P=$D/package/X\n")
            (root / "configs").mkdir()
            (root / "configs/userland.toml").write_text('[[unit]]\nname="u"\n\n[[unit.file]]\nsource="gone.sh"\n')
            proc = subprocess.run([sys.executable, str(TOOLS / "check-oss-parity.py"),
                                   "--repo", str(root)], capture_output=True, text=True)
            self.assertEqual(proc.returncode, 1)
            self.assertIn("FAIL  package/ refs", proc.stdout)
            self.assertIn("FAIL  userland sources", proc.stdout)


if __name__ == "__main__":
    unittest.main()
