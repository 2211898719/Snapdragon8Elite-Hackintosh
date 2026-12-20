import pathlib
import struct
import tempfile
import unittest
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import importlib.util

spec = importlib.util.spec_from_file_location("check_oss_buildability", ROOT / "tools/check-oss-buildability.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)


class TestOssBuildability(unittest.TestCase):
    def test_unanchored_src_gitignore_fails(self):
        with tempfile.TemporaryDirectory() as td:
            p = pathlib.Path(td)
            (p / ".gitignore").write_text("src/\n")
            errs = mod.check_clean_tree(p)
            self.assertTrue(any("unanchored 'src/'" in e for e in errs))

    def test_missing_mesa_anchors_fails(self):
        with tempfile.TemporaryDirectory() as td:
            p = pathlib.Path(td)
            (p / ".gitignore").write_text("/src/\n")
            mp = p / "metal-v2/patches/mesa/0001-mesa-85fda3b-darwin-a830-gen8.patch"
            mp.parent.mkdir(parents=True, exist_ok=True)
            mp.write_text("# empty\n")
            errs = mod.check_clean_tree(p)
            self.assertTrue(any("compiler->gen >= 8" in e for e in errs))
            self.assertTrue(any("compiler-only scope" in e for e in errs))

    def test_leak_detection_catches_lan_ip_and_user_path(self):
        with tempfile.TemporaryDirectory() as td:
            p = pathlib.Path(td)
            (p / ".gitignore").write_text("/src/\n")
            f = p / "notes.txt"
            f.write_text("192.168.254.253 /Users/" + "joney/test" + chr(10))
            errs = mod.check_clean_tree(p)
            self.assertTrue(any("LAN IP" in e for e in errs))
            self.assertTrue(any("Local Mac user path" in e for e in errs))

    def test_broken_k27_patch_directory_fails(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            for rel in ('configs/unixnu.lock', 'scripts/repo_manifest.py', 'scripts/fetch-pins.py'):
                dest = root / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes((ROOT / rel).read_bytes())
            patchdir = root / 'k27/patches/k27-tree'
            patchdir.mkdir(parents=True)
            self.assertTrue(any('numbered k27 patch' in err for err in mod.check_clean_tree(root)))
            (patchdir / '0001-fixture.patch').write_text('fixture')
            self.assertFalse(any('numbered k27 patch' in err for err in mod.check_clean_tree(root)))

    def test_device_identifier_binary_and_html(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            (root / 'notes').write_text('fastboot -s 0123abcd boot fixture.img')
            (root / 'renamed-build-output').write_bytes(bytes.fromhex('cffaedfe'))
            (root / '0001.patch').write_text('<html>challenge</html>')
            errs = mod.check_clean_tree(root)
            self.assertTrue(any('Fastboot serial' in e for e in errs))
            self.assertTrue(any('FORBIDDEN binary signature' in e for e in errs))
            self.assertTrue(any('HTML anti-bot' in e for e in errs))
            self.assertFalse(any('0123abcd' in e for e in errs))

    def test_bundle_file_type_subtype_and_fixups(self):
        path = ROOT / 'metal-v2/f1-tools/check_bundle_macho.py'
        spec = importlib.util.spec_from_file_location('check_bundle_macho', path)
        gate = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gate)

        def fixture(subtype=0x80000002, kind=8, cmd=0x80000034, offset=48, length=28):
            header = struct.pack('<8I', 0xFEEDFACF, 0x0100000C, subtype, kind, 1, 16, 0, 0)
            return header + struct.pack('<4I', cmd, 16, offset, length) + bytes(28)

        gate.verify_bundle(fixture())
        for sample in (fixture(subtype=0), fixture(kind=6), fixture(cmd=0x2),
                       fixture(offset=8), fixture(length=0), fixture()[:-1]):
            with self.subTest(sample=sample), self.assertRaises(ValueError):
                gate.verify_bundle(sample)


if __name__ == "__main__":
    unittest.main()
