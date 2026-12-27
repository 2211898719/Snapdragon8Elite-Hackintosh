"""Offline, synthetic tests for the local update. No block devices or personal data."""
import runpy
import struct
import sys
import tempfile
import unittest
from types import SimpleNamespace
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tooling/offline"))
import piano_kit as kit

UPDATE = runpy.run_path(str(ROOT / "tools/piano-update-16-512"))
PACK = runpy.run_path(str(ROOT / "tooling/linux/pack-piano-16-512.py"))
PROFILE = runpy.run_path(str(ROOT / "tooling/persist/common.py"))["toml_loads"]((ROOT / kit.PROFILE).read_text())
STATE = ("format=1\nbuild=26C5035r\nclient=" + kit.CLIENT + "\nseed=deadbeef\nlba=15000000\npages=8\n").encode()


class UpdateTests(unittest.TestCase):
    def test_current_fat_is_preserved_without_staging(self):
        current = {UPDATE[k]: str(i) * 64 for i, k in enumerate(("KC", "TRUST", "ADT"), 1)}
        disk = b"existing FAT allocation"
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(StringIO()) as output:
            root = Path(tmp)
            result = UPDATE["update_fat"](disk, current, current.copy(), b"adt", root)
            self.assertIs(result, disk)
            self.assertFalse(list(root.iterdir()))
            self.assertIn("Already current", output.getvalue())

    def test_each_payload_change_requires_an_update(self):
        update = UPDATE["update_fat"]
        current = {UPDATE[k]: str(i) * 64 for i, k in enumerate(("KC", "TRUST", "ADT"), 1)}
        for item in current:
            with self.subTest(item=item), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                payload = root / "payload"
                payload.mkdir()
                for name in ("kernel.macho", "kernel.macho.trustcache"):
                    (payload / name).write_bytes(b"fixture")
                with patch.dict(update.__globals__, PAYLOAD=payload), patch("subprocess.run") as stage:
                    stage.side_effect = OSError("synthetic copy failure")
                    with self.assertRaisesRegex(OSError, "synthetic copy failure"):
                        update(b"copy", current, {**current, item: "0" * 64}, b"adt", root)
                    stage.assert_called_once()
                    self.assertEqual(stage.call_args.args[0][0], "mcopy")

    def test_manifest(self):
        rows = [kit.PINS.get(k, "0" * 64) + "  " + k for k in sorted(kit.EXPECTED)]
        self.assertEqual(set(kit.parse_manifest("\n".join(rows))), kit.EXPECTED)
        for malformed in (rows[:-1], rows + [rows[0]], rows + ["0" * 64 + "  ../outside"],
                          [("0" * 64 + r[64:]) if r.endswith("kernel.macho") else r for r in rows]):
            with self.assertRaises(ValueError):
                kit.parse_manifest("\n".join(malformed))
        for name in kit.EXPECTED:
            self.assertNotIn(Path(name).suffix.lower(), {".img", ".ipsw", ".dmg", ".fd", ".adt", ".zip", ".env"})
            self.assertFalse(name.startswith("/") or ".." in Path(name).parts)
        for name in kit.FILES:
            self.assertTrue((ROOT / name).is_file(), name)

    def test_camera_only_includes_host_and_provider(self):
        args = SimpleNamespace(**{k: Path(k) for k in
                               ("kc", "trust", "client_dir", "camera_dir", "diagnostics", "audio", "sqe")})
        sources = PACK["mapping"](args)
        camera = {name: path for name, path in sources.items() if name.startswith(kit.CAMERA)}
        self.assertEqual(len(camera), 6)
        self.assertEqual(sum("/MacOS/" in name for name in camera), 2)
        self.assertEqual(len(kit.CAMERA_HASHES), 2)
        self.assertTrue(all(path == args.camera_dir / name.removeprefix("tablet/")
                            for name, path in camera.items()))
        self.assertTrue(all(name in kit.PINS for name in camera))
        self.assertFalse(any(any(bad in name for bad in ("PianoCameraCapture", "sysextd", "db.plist",
                                                        "sysext-seed", "receipt.tsv")) for name in sources))
        for rel in camera:
            rows = [(("0" * 64) if name == rel else kit.PINS.get(name, "1" * 64)) + "  " + name
                    for name in sorted(kit.EXPECTED)]
            with self.subTest(rel=rel), self.assertRaisesRegex(ValueError, "Release pin mismatch"):
                kit.parse_manifest("\n".join(rows))

    def test_kit_errors_identify_nested_components_without_absolute_paths(self):
        labels = set()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "SHA256SUMS").write_text("fixture\n")
            for name in sorted(kit.EXPECTED):
                label = kit.component_name(name)
                self.assertNotIn(label, labels)
                labels.add(label)
                self.assertLess(len("Release pin mismatch for " + label), 140)
                if not name.startswith(kit.EXT):
                    continue
                self.assertTrue(label.startswith("camera extension/"))
                with self.subTest(name=name), patch.object(kit, "parse_manifest", return_value={name: kit.PINS[name]}):
                    with self.assertRaises(ValueError) as error:
                        kit.verify_kit(root)
                    self.assertEqual(str(error.exception), "Damaged kit file: " + label)
                    self.assertNotIn(str(root), str(error.exception))

    def test_stereo_update_changes_only_validated_mode(self):
        line = "piano-boot-args=ram data-store-lba=15000000"
        old = ["piano-audio-recover-stereo=1" if item.startswith("piano-audio-recover-stereo=")
               else item for item in PROFILE["args"]]
        updated, lba = UPDATE["update_tail"](PROFILE, line, old)
        self.assertEqual(lba, 15000000)
        self.assertEqual([(a, b) for a, b in zip(old, updated) if a != b],
                         [("piano-audio-recover-stereo=1", "piano-audio-recover-stereo=2")])
        self.assertEqual(updated, PROFILE["args"])
        self.assertEqual(UPDATE["update_tail"](PROFILE, line, updated), (updated, lba))

    def test_vtable_evidence_requires_every_row(self):
        rows = [f"vtable check Device{i} vs Storage: 0 problem slots" for i in range(13)]
        output = PACK["checks"]("unrelated\n" + "\n".join(rows), "keeping 74 kexts: unrelated")
        self.assertNotIn(b"unrelated", output)
        for bad in (rows[:12], rows + [rows[0]], rows[:12] + [rows[-1].replace("0 problem", "2 problem")]):
            with self.assertRaises(ValueError):
                PACK["checks"]("\n".join(bad), "keeping 74 kexts")

    def test_profile_updates_do_not_reorder_or_rebind_data(self):
        line = "piano-boot-args=ram data-store-lba=15000000"
        old = [v for v in PROFILE["args"] if v != "piano-metal-v2-client=2"]
        old[old.index("piano-input=2")] = "piano-input=1"
        original = list(old)
        updated, lba = UPDATE["update_tail"](PROFILE, line, old + ["piano-input-sim=1"])
        self.assertEqual(old, original)
        self.assertEqual(lba, 15000000)
        self.assertEqual(set(updated), set(PROFILE["args"]))
        self.assertEqual(UPDATE["update_tail"](PROFILE, line, updated), (updated, lba))

    def test_reject_unsafe_profile_overrides(self):
        line = "piano-boot-args=ram data-store-lba=15000000"
        for token in ("data-store-replace=1", "data-store-flatten=1", "piano-reset-after=10", "data-persist=0",
                      "piano-input=1", "piano-sleep-test-key-ms=10", "piano-wifi-awdl-bulk=1",
                      "piano-wifi-country=bad", "piano-thermal=0"):
            with self.subTest(token=token), self.assertRaises(ValueError):
                UPDATE["update_tail"](PROFILE, line, PROFILE["args"] + [token])
        for option in ("piano-input-sim=1", "data-store-lba=45"):
            with self.assertRaises(ValueError):
                UPDATE["update_tail"](PROFILE, line + " " + option, PROFILE["args"])

    def test_geometry_and_state(self):
        props = {("/chosen", key): struct.pack("<Q", val) for key, val in UPDATE["GEOMETRY"].items()}
        props[("/", "model")] = b"Mac17,11\0"
        UPDATE["check_geometry"](props)
        for changed in props:
            with self.assertRaises(ValueError):
                UPDATE["check_geometry"]({**props, changed: bytes(8)})
        self.assertEqual(UPDATE["private_state"](STATE)["pages"], "8")
        for bad in (STATE.replace(b"deadbeef", b"00000000"), STATE + b"seed=deadbeef\n",
                    STATE.replace(b"26C5035r", b"other"), STATE.replace(kit.CLIENT.encode(), b"other")):
            with self.assertRaises(ValueError):
                UPDATE["private_state"](bad)

    def test_layout_rejects_mismatched_tiers_stores_and_overlaps(self):
        mac = dict(first_lba=10000, last_lba=15000000 + 262144 + 9, name="macos", protected=False)
        gpt = dict(lba_bytes=4096, total_bytes=512000000000, current_lba=1, first_usable_lba=6,
                   last_usable_lba=124999990, backup_lba=124999999, partitions=[mac])
        state = UPDATE["private_state"](STATE)
        seed = dict(identity_sha256="deadbeef" + "0" * 56, pages=8, store_blocks=10)
        check = UPDATE["check_layout"]
        check(gpt, state, seed, 15000000)
        for change in ({"total_bytes": 256000000000}, {"total_bytes": 1024000000000},
                       {"lba_bytes": 512}, {"partitions": [mac, dict(mac, name="windows", protected=True)]},
                       {"partitions": [dict(mac, protected=True)]}, {"partitions": [dict(mac, name="linux_data")]},
                       {"partitions": [dict(mac, last_lba=mac["last_lba"] - 1)]}):
            with self.assertRaises(ValueError):
                check({**gpt, **change}, state, seed, 15000000)
        for change in ({"pages": 9}, {"identity_sha256": "0" * 64}, {"store_blocks": 9}):
            with self.assertRaises(ValueError):
                check(gpt, state, {**seed, **change}, 15000000)
        with self.assertRaises(ValueError):
            check(gpt, state, seed, 15000001)

    def test_source_requires_complete_regular_input(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "synthetic"
            path.write_bytes(b"partial")
            for source in kit.SOURCES:
                with self.assertRaises(ValueError):
                    kit.verify_source(source, path)
            with self.assertRaises(ValueError):
                UPDATE["checked_input"](path, 3)
