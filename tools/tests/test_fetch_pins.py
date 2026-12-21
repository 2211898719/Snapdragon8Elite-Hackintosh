#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""scripts/fetch-pins.py's UniXNU patch wiring: apply_patch_dir applies a directory's
numbered patches idempotently (the setup-mu.sh reverse-check probe), a pin bump on a
patched checkout force-switches without tripping over the local deltas, --dry-run
reports without touching the checkout, and --verify stays patch-free -- against real
local git repositories and the repository's own firmware/patches/unixnu directory."""

from __future__ import annotations

import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / 'scripts'
FETCH = SCRIPTS / 'fetch-pins.py'
PATCH_DIR = ROOT / 'firmware' / 'patches' / 'unixnu'


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    # fetch-pins.py imports repo_manifest from its own directory.
    inserted = False
    if str(SCRIPTS) not in sys.path:
        sys.path.insert(0, str(SCRIPTS))
        inserted = True
    try:
        spec.loader.exec_module(module)
    finally:
        if inserted:
            sys.path.remove(str(SCRIPTS))
    return module


fetch_pins = load_module('fetch_pins_test', FETCH)


def git(path, *args):
    return subprocess.check_output(['git', '-C', str(path), *args], text=True).strip()


def make_commit(path, message='Fixture'):
    git(path, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.test',
        'commit', '--allow-empty', '-qm', message)
    return git(path, 'rev-parse', 'HEAD')


def creation_patch(name, filename, line):
    return (f'diff --git a/{filename} b/{filename}\n'
            f'new file mode 100644\n'
            f'--- /dev/null\n'
            f'+++ b/{filename}\n'
            f'@@ -0,0 +1 @@\n'
            f'+{line}\n')


class ApplyPatchDir(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        base = Path(self._tmp.name)
        self.repo = base / 'repo'
        self.repo.mkdir()
        git(self.repo, 'init', '-q')
        (self.repo / 'seed.txt').write_text('seed\n')
        git(self.repo, 'add', 'seed.txt')
        make_commit(self.repo)
        self.patches = base / 'patches'
        self.patches.mkdir()
        (self.patches / '0001-first.patch').write_text(creation_patch('0001-first.patch', 'marker-a.txt', 'A'))
        (self.patches / '0002-second.patch').write_text(creation_patch('0002-second.patch', 'marker-b.txt', 'B'))

    def test_fresh_apply_changes_the_checkout(self):
        fetch_pins.apply_patch_dir(str(self.repo), str(self.patches))
        self.assertEqual((self.repo / 'marker-a.txt').read_text(), 'A\n')
        self.assertEqual((self.repo / 'marker-b.txt').read_text(), 'B\n')

    def test_rerun_is_idempotent(self):
        fetch_pins.apply_patch_dir(str(self.repo), str(self.patches))
        # The reverse-check probe now sees both patches in place...
        for patch in ('0001-first.patch', '0002-second.patch'):
            subprocess.run(['git', '-C', str(self.repo), 'apply', '--reverse', '--check',
                            str(self.patches / patch)], check=True, capture_output=True)
        # ...so a second run is a clean no-op: no error, nothing double-applied.
        fetch_pins.apply_patch_dir(str(self.repo), str(self.patches))
        self.assertEqual((self.repo / 'marker-a.txt').read_text(), 'A\n')
        self.assertEqual((self.repo / 'marker-b.txt').read_text(), 'B\n')

    def test_dry_run_reports_without_modifying(self):
        import io
        from contextlib import redirect_stdout
        buffer = io.StringIO()
        with redirect_stdout(buffer):
            fetch_pins.apply_patch_dir(str(self.repo), str(self.patches), dry_run=True)
        out = buffer.getvalue()
        self.assertIn('would apply', out)
        self.assertIn('0001-first.patch', out)
        self.assertIn('0002-second.patch', out)
        self.assertFalse((self.repo / 'marker-a.txt').exists())
        self.assertFalse((self.repo / 'marker-b.txt').exists())

    def test_partially_applied_directory_applies_only_the_rest(self):
        git(self.repo, 'apply', str(self.patches / '0001-first.patch'))
        fetch_pins.apply_patch_dir(str(self.repo), str(self.patches))
        self.assertEqual((self.repo / 'marker-a.txt').read_text(), 'A\n')
        self.assertEqual((self.repo / 'marker-b.txt').read_text(), 'B\n')


class FetchCommitForce(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        base = Path(self._tmp.name)
        self.source = base / 'source'
        self.source.mkdir()
        git(self.source, 'init', '-q')
        (self.source / 'tracked.txt').write_text('one\n')
        git(self.source, 'add', 'tracked.txt')
        self.commit_a = make_commit(self.source, 'A')
        (self.source / 'tracked.txt').write_text('two\n')
        git(self.source, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.test',
            'commit', '-qam', 'B')
        self.commit_b = git(self.source, 'rev-parse', 'HEAD')
        self.dest = base / 'dest'

    def test_plain_checkout_refuses_a_patched_dirty_tree_and_force_succeeds(self):
        fetch_pins.fetch_commit(str(self.dest), self.source.as_uri(), self.commit_a)
        # Simulate a patch's local delta on top of the pin.
        (self.dest / 'tracked.txt').write_text('patched\n')
        with self.assertRaises(subprocess.CalledProcessError):
            fetch_pins.fetch_commit(str(self.dest), self.source.as_uri(), self.commit_b)
        fetch_pins.fetch_commit(str(self.dest), self.source.as_uri(), self.commit_b, force=True)
        self.assertEqual(git(self.dest, 'rev-parse', 'HEAD'), self.commit_b)


    def test_reapply_after_pin_bump_restores_both_files(self):
        # A mixed patch like firmware/patches/unixnu/0003: a tracked-file delta plus a
        # created file whose +++ side carries a tab-separated timestamp. A pin bump's
        # force checkout reverts the tracked file but leaves the created one untracked;
        # re-applying must clear exactly that survivor and land both deltas again.
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        base = Path(tmp.name)
        source = base / 'source'
        source.mkdir()
        git(source, 'init', '-q')
        (source / 'tracked.txt').write_text('one\n')
        (source / 'other.txt').write_text('x\n')
        git(source, 'add', '.')
        commit_a = make_commit(source, 'A')
        (source / 'other.txt').write_text('y\n')
        git(source, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.test',
            'commit', '-qam', 'B')
        commit_b = git(source, 'rev-parse', 'HEAD')
        patches = base / 'patches'
        patches.mkdir()
        (patches / '0003-mixed.patch').write_text(
            '--- a/tracked.txt\t2026-01-01 00:00:00 +0000\n'
            '+++ b/tracked.txt\t2026-01-01 00:00:00 +0000\n'
            '@@ -1 +1 @@\n'
            '-one\n'
            '+patched\n'
            '--- a/added.txt\t1970-01-01 07:30:00\n'
            '+++ b/added.txt\t2026-01-01 00:00:00 +0000\n'
            '@@ -0,0 +1,1 @@\n'
            '+created\n')
        dest = base / 'dest'
        fetch_pins.fetch_commit(str(dest), source.as_uri(), commit_a)
        fetch_pins.apply_patch_dir(str(dest), str(patches))
        self.assertEqual((dest / 'tracked.txt').read_text(), 'patched\n')
        self.assertEqual((dest / 'added.txt').read_text(), 'created\n')
        # The bump: tracked files revert, the created file survives untracked (the trap).
        fetch_pins.fetch_commit(str(dest), source.as_uri(), commit_b, force=True)
        self.assertEqual((dest / 'tracked.txt').read_text(), 'one\n')
        self.assertEqual((dest / 'other.txt').read_text(), 'y\n')
        self.assertTrue((dest / 'added.txt').is_file())
        # Re-applying clears exactly that survivor and lands both deltas again.
        fetch_pins.apply_patch_dir(str(dest), str(patches))
        self.assertEqual((dest / 'tracked.txt').read_text(), 'patched\n')
        self.assertEqual((dest / 'added.txt').read_text(), 'created\n')


class UniXnuWiring(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        base = Path(self._tmp.name)
        self.source = base / 'source'
        self.source.mkdir()
        git(self.source, 'init', '-q')
        (self.source / 'README').write_text('fixture upstream\n')
        git(self.source, 'add', 'README')
        self.commit = make_commit(self.source)
        self.research = base / 'research'
        self.lock = base / 'unixnu.lock'
        self.lock.write_text(
            f'[pin."UniXNU"]\ngit = {json.dumps(self.source.as_uri())}\ncommit = "{self.commit}"\n')

    def run_fetch(self, *args):
        return subprocess.run(
            [sys.executable, str(FETCH), '--lock', str(self.lock), *args],
            env=dict(os.environ, UNIXNU_RESEARCH=str(self.research)),
            capture_output=True, text=True, timeout=60)

    def test_the_273_owned_memory_patch_exists_and_is_wired(self):
        self.assertTrue((PATCH_DIR / '0002-devicetree-owned-memory-up-to-13-GiB.patch').is_file())
        source = FETCH.read_text()
        self.assertIn('apply_patch_dir(dest', source)
        self.assertIn('dry_run=args.dry_run', source)
        self.assertIn('force=name == "UniXNU" and bool(head)', source)
        self.assertIn('"firmware", "patches", "unixnu"', source)

    def test_dry_run_reports_the_fetch_and_the_patches_without_touching_anything(self):
        result = self.run_fetch('--only', 'UniXNU', '--dry-run')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('would fetch UniXNU', result.stdout)
        self.assertIn('would apply', result.stdout)
        self.assertIn('0002-devicetree-owned-memory-up-to-13-GiB.patch', result.stdout)
        self.assertFalse((self.research / 'UniXNU').exists())

    def test_verify_stays_patch_free(self):
        result = self.run_fetch('--only', 'UniXNU', '--verify')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f'ok   UniXNU @ {self.commit[:10]}', result.stdout)
        self.assertNotIn('apply', result.stdout)


if __name__ == '__main__':
    unittest.main()
