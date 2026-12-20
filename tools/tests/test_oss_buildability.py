import pathlib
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
            self.assertTrue(any("tu-darwin-abi-dir" in e for e in errs))

    def test_leak_detection_catches_lan_ip_and_user_path(self):
        with tempfile.TemporaryDirectory() as td:
            p = pathlib.Path(td)
            (p / ".gitignore").write_text("/src/\n")
            f = p / "notes.txt"
            f.write_text("ssh piano@10.0.0.204 /Users/joney/test\n")
            errs = mod.check_clean_tree(p)
            self.assertTrue(any("LAN IP" in e for e in errs))
            self.assertTrue(any("Local Mac user path" in e for e in errs))


if __name__ == "__main__":
    unittest.main()
