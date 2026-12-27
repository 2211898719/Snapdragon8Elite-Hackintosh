"""Test the project-only CMIO migration without opening any machine's system settings."""
import hashlib
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
STAGE = ROOT / "tooling/offline/piano-camera-stage.pl"
KIT = runpy.run_path(str(ROOT / "tooling/offline/piano_kit.py"))
APP = "PianoCamera.app"
UNIT = "piano-camera-sysextd"
SRC = f"files/{UNIT}/"
FALLBACK = "sysext-seed"
EXT = "com.unixnu.PianoCamera.Extension.systemextension"
DEST = "/private/var/piano/camera-sysextd/"
OTHER = "files/another-unit/payload"
HASH = hashlib.sha256(b"unrelated").hexdigest()


def pins(section):
    text = STAGE.read_text().split("my %" + section + " = (", 1)[1].split(");", 1)[0]
    return dict(re.findall(r" '([^']+)' => '([a-f0-9]{64})'", text))


def entry(src, dest, digest, unit=UNIT):
    mode = "0755" if "/MacOS/" in src else "0644"
    return "\t".join([unit, "file", "1", mode, "root", "wheel", digest, src, dest, "-"]) + "\n"


def make_tables():
    original = [entry(OTHER, "/path/elsewhere", HASH, "another-unit")]
    fake_id = "-".join(("a" * n for n in (8, 4, 4, 4, 12)))
    for k, digest in pins("old").items():
        rel = f"{APP}/{k}"
        original.append(entry(SRC + rel, "/Applications/" + rel, digest))
        if EXT in k:
            item = k.split("Library/SystemExtensions/")[1]
            offline = f"{FALLBACK}/{fake_id}/{item}"
            original.append(entry(SRC + offline, DEST + offline, digest))
    rel = FALLBACK + "/db.plist"
    original.append(entry(SRC + rel, DEST + rel, hashlib.sha256(b"placeholder").hexdigest()))
    digests = {row.split("\t")[7]: row.split("\t")[6] for row in original}
    # A pre-existing difference in another unit must not be silently blessed.
    digests[OTHER] = "1" * 64
    digests["manifest.tsv"] = "0" * 64
    return "# fixture\n" + "".join(original), "".join(f"{v}  {k}\n" for k, v in sorted(digests.items()))


def run_migration(m, s):
    # Load only the pure text transform. All privileged paths remain unreachable.
    code = r"""require $ARGV[0]; my $input = do { local $/; <STDIN> }; my ($m,$s) = split /\0/, $input, 2;
my ($a,$b,undef,$current) = migrate($m,$s);
print $a,"\0",$b,"\0",0+$current;"""
    return subprocess.run(["perl", "-e", code, str(STAGE)], text=True, input=m + "\0" + s,
                          capture_output=True, timeout=10, env=dict(os.environ, LC_ALL="C"))


class CameraPackageTests(unittest.TestCase):
    def test_exact_camera_payloads(self):
        values = pins("new")
        self.assertEqual(len(values), 6)
        self.assertEqual(set(values), set(pins("old")))
        self.assertEqual({f"tablet/{APP}/{k}": v for k, v in values.items()},
                         {k: v for k, v in KIT["PINS"].items() if k.startswith(KIT["CAMERA"])})
        checker = (ROOT / "tooling/offline/piano-camera-16-512.command").read_text()
        for name, digest in values.items():
            self.assertIn(f"{digest}  {APP}/{name}\n", checker)

    @unittest.skipUnless(shutil.which("perl"), "Perl required for the staging tool")
    def test_manifest_migration_and_replay(self):
        m, s = make_tables()
        r = run_migration(m, s)
        self.assertEqual(r.returncode, 0, r.stderr)
        out, sums, current = r.stdout.split("\0")
        self.assertEqual(current, "0")
        self.assertNotIn(FALLBACK, out + sums)
        self.assertIn(m.splitlines()[1] + "\n", out)
        self.assertIn("1" * 64 + "  " + OTHER + "\n", sums)
        self.assertIn(hashlib.sha256(out.encode()).hexdigest() + "  manifest.tsv\n", sums)
        self.assertEqual(len(out.splitlines()), 8)
        for rel, digest in pins("new").items():
            self.assertIn(digest + "  " + SRC + APP + "/" + rel + "\n", sums)
        replay = run_migration(out, sums)
        self.assertEqual(replay.returncode, 0, replay.stderr)
        self.assertEqual(replay.stdout.split("\0"), [out, sums, "1"])

    @unittest.skipUnless(shutil.which("perl"), "Perl required for the staging tool")
    def test_malformed_or_mixed_inputs_fail(self):
        m, s = make_tables()
        pin = pins("old")["Contents/MacOS/PianoCamera"]
        for bad, bad_sums in (
                (m.replace(pin, HASH), s.replace(pin, HASH)),
                (m + m.splitlines(True)[2], s),
                (m.replace("/Applications/PianoCamera", "/elsewhere/PianoCamera", 1), s),
                (m.replace("0755", "0777", 1), s),
                (m.replace("aaaa-", "bbbb-", 1), s.replace("aaaa-", "bbbb-", 1)),
                (m.replace("/db.plist", "/other.plist"), s.replace("/db.plist", "/other.plist")),
                (m, s.replace(pin, HASH)), (m, s + s.splitlines(True)[1]),
                (m, s.replace("  manifest.tsv", "  missing"))):
            with self.subTest(first=bad[:40]):
                self.assertNotEqual(run_migration(bad, bad_sums).returncode, 0)
