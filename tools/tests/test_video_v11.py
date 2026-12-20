#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Static gates for the PianoVideo V11 source (SM8750 Iris VPU 3.5: VP9/AV1 decode + H.264/HEVC encode).

These are source-level checks only — nothing here compiles, links or touches a device.
Run: python3 -m unittest discover -s tools/tests -v
"""

import subprocess
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
VIDEO = REPO / "drivers" / "PianoVideo"
SCRIPT = REPO / "tooling" / "k27" / "build-native-piano-video.sh"

# Both verified vpu35_4v.mbn variants: the pins committed in drivers/PianoVideo/VideoHw.h kFirmwarePins.
FW_PIN_OS3 = "2409160:95c5882f9b66b93ad2635604b7db563cc310481e017fa6b82e0ce6cbb9eae01b"  # OS3.0.303.0 stock odm_a
FW_PIN_OS4 = "2413256:299d8d85e911ff85e0a62f85bdd33779fc17a4af58da291fd23958faef3f4469"  # newer mainline (device-verified)

# Media fixtures, firmware blobs and build outputs that must never be committed under drivers/PianoVideo.
FORBIDDEN_SUFFIXES = {
    ".mp4", ".h264", ".264", ".hevc", ".265", ".ivf", ".vp8", ".vp9", ".av1", ".webm", ".mkv",
    ".yuv", ".nv12", ".nv21", ".i420", ".bin", ".mbn", ".mdn", ".b01", ".b02", ".melf",
    ".elf", ".o", ".a", ".so", ".dylib", ".img", ".fw", ".fat", ".efi",
}
MAX_BYTES = 2 * 1024 * 1024
ELF_MAGIC = b"\x7fELF"
MACHO_MAGMAS = (b"\xcf\xfa\xed\xfe", b"\xfe\xed\xfa\xcf", b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca")


def read_video(rel):
    path = VIDEO / rel
    assert path.is_file(), f"missing V11 source file: {rel}"
    return path.read_text(encoding="utf-8", errors="replace")


def read_script():
    assert SCRIPT.is_file(), "missing tooling/k27/build-native-piano-video.sh"
    return SCRIPT.read_text(encoding="utf-8", errors="replace")


class V11SourceFiles(unittest.TestCase):
    """The V11 files the codec matrix and the encoder host are built from."""

    def test_v11_files_present(self):
        for rel in (
            "vt/PianoVideoCaps.h",
            "vt/PianoVideoVP9.h",
            "vt/PianoVideoAV1.h",
            "vt/PianoVideoHevcRandomAccess.h",
            "vt/PianoVideoVTEncHost.h",
            "vt/PianoVideoVTEncHost.cpp",
            "vt/PianoVideoVTEncoder.h",
            "VideoZeroCopy.h",
            "VideoEncGeometry.h",
            "VideoEncSession.h",
            "PianoSmmuLock.h",
        ):
            self.assertTrue((VIDEO / rel).is_file(), f"missing V11 source: {rel}")

    def test_v9_only_files_gone(self):
        # Superseded by VideoEncSession.h / VideoEncGeometry.h in V11; nothing may import them.
        for rel in ("VideoEncodeSession.h", "tests/VideoEncodePeer.h"):
            self.assertFalse((VIDEO / rel).exists(), f"stale V9-only file still present: {rel}")


class V11CodecCapabilities(unittest.TestCase):
    """The capability table and the per-codec admission gates behind the README matrix."""

    def test_caps_table_fourccs(self):
        caps = read_video("vt/PianoVideoCaps.h")
        for fourcc in ("0x61766331u", "0x68766331u", "0x76703039u", "0x61763031u"):  # avc1, hvc1, vp09, av01
            self.assertIn(fourcc, caps)
        for name in ('"avc1"', '"hvc1"', '"vp09"', '"av01"'):
            self.assertIn(name, caps)
        # hev1 is accepted as an HEVC alias.
        self.assertIn("0x68657631u", caps)

    def test_caps_table_profiles_and_limits(self):
        caps = read_video("vt/PianoVideoCaps.h")
        self.assertIn("{66u, 77u, 100u, 0u}", caps)   # AVC Baseline/Main/High
        self.assertIn("{1u, 2u, 0u, 0u}", caps)      # HEVC Main/Main10
        self.assertIn("{0u, 2u, 0u, 0u}", caps)      # VP9 Profile 0/2
        self.assertIn("kMaxWidth = 8192", caps)
        self.assertIn("kMaxHeight = 8192", caps)
        self.assertIn("kMaxMbpf = 139264", caps)     # (8192 * 4352) / 256, NUM_MBS_8K

    def test_vp9_gate(self):
        vp9 = read_video("vt/PianoVideoVP9.h")
        self.assertIn("profile != 0 && profile != 2", vp9)
        self.assertIn("profile == 0 && bitDepth != 8", vp9)
        self.assertIn("profile == 2 && bitDepth != 10", vp9)

    def test_av1_gate(self):
        av1 = read_video("vt/PianoVideoAV1.h")
        self.assertIn("profile != 0", av1)
        self.assertIn("twelveBit || monochrome || !subX || !subY", av1)

    def test_encoder_host_codecs(self):
        enc = read_video("vt/PianoVideoVTEncHost.cpp")
        self.assertIn("kAvcEncoderId", enc)
        self.assertIn("kHevcEncoderId", enc)
        self.assertIn('cc("avc1")', enc)
        self.assertIn('cc("hvc1")', enc)
        self.assertIn("convertHevcAnnexBToHvcc", enc)
        self.assertIn("buildHvcC", enc)


class BuildScriptGates(unittest.TestCase):
    """tooling/k27/build-native-piano-video.sh stays a valid, monorepo-clean, dual-pin build entry."""

    def test_bash_syntax(self):
        result = subprocess.run(["bash", "-n", str(SCRIPT)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_compiles_encoder_host(self):
        script = read_script()
        self.assertIn("$P/vt/PianoVideoVTEncHost.cpp", script)

    def test_no_stale_package_paths(self):
        script = read_script()
        self.assertNotIn("package/", script)
        for path in VIDEO.rglob("*"):
            if path.is_file() and path.suffix in (".h", ".cpp", ".c", ".mm", ".sh", ".py"):
                text = path.read_text(encoding="utf-8", errors="replace")
                self.assertNotIn("package/", text, f"stale package/ path in {path.relative_to(REPO)}")

    def test_hevc_files_host_guarded(self):
        # The owned v9 HEVC .mp4 fixtures are not committed and ffprobe is a host tool: the file
        # check must stay guarded so a clean clone skips it instead of failing under set -e.
        script = read_script()
        self.assertIn('[ -f "$P/tests/fixtures/v9/main10-1080.mp4" ]', script)
        self.assertIn('[ -f "$P/tests/fixtures/v9/main8-1080.mp4" ]', script)
        self.assertIn('command -v ffprobe', script)
        self.assertIn('skipping hevc_files_host.py', script)
        invocations = [l for l in script.splitlines()
                       if 'hevc_files_host.py' in l and not l.lstrip().startswith('#')]
        self.assertTrue(invocations, 'hevc_files_host.py invocation missing')
        for line in invocations:
            self.assertTrue(line.startswith((' ', '\t')),
                            f'un guarded hevc_files_host.py invocation: {line!r}')

    def test_no_personal_firmware_fallback(self):
        script = read_script()
        # No $HOME/Downloads legacy path: the owner's copy comes from PIANO_VIDEO_FW, the sibling
        # checkout, or the repo-local unit-fw directory (PIANO_VIDEO_FW_LOCAL overridable).
        self.assertNotIn('$HOME/Downloads', script)
        self.assertIn('PIANO_VIDEO_FW', script)
        self.assertIn('PIANO_VIDEO_FW_LOCAL', script)

    def test_no_gpl_spdx_under_driver(self):
        # The kext is BSD-2-Clause-Patent (README + LICENSE); no GPL SPDX identifier may reappear.
        for path in VIDEO.rglob('*'):
            if path.is_file() and path.suffix in ('.h', '.cpp', '.c', '.mm', '.sh', '.py'):
                text = path.read_text(encoding='utf-8', errors='replace')
                self.assertNotIn('SPDX-License-Identifier: GPL', text,
                                 f'GPL SPDX identifier in {path.relative_to(REPO)}')

    def test_dual_firmware_pin_verification(self):
        script = read_script()
        # Both verified variants are named, the owner's copy is pinned as whichever it is, and anything else is refused.
        self.assertIn(FW_PIN_OS3, script)
        self.assertIn(FW_PIN_OS4, script)
        self.assertIn('"$FW_PIN_OS3"|"$FW_PIN_OS4"', script)
        self.assertIn("is not a verified vpu35_4v.mbn", script)
        # Pin verification stays on: staging still goes through firmware.py with the selected verified pin.
        self.assertIn('"$FW=$FW_SPEC"', script)
        # The driver's own pin table carries both variants.
        hw = read_video("VideoHw.h")
        self.assertIn("kFirmwarePins", hw)
        self.assertIn("{2409160,", hw)
        self.assertIn("{2413256,", hw)
        self.assertIn("0x95, 0xc5, 0x88, 0x2f", hw)   # OS3.0.303.0 stock odm_a digest prefix
        self.assertIn("0x29, 0x9d, 0x8d, 0x85", hw)   # newer mainline digest prefix
        fw = read_video("VideoFirmware.h")
        self.assertIn("pinCount", fw)
        self.assertIn("kFirmwarePins", fw)


class NoBinaryFixtures(unittest.TestCase):
    """drivers/PianoVideo stays pure source: no media fixtures, firmware blobs, objects or big files."""

    def test_no_media_or_binary_files(self):
        for path in VIDEO.rglob("*"):
            if not path.is_file():
                continue
            rel = path.relative_to(VIDEO)
            self.assertNotIn(path.suffix.lower(), FORBIDDEN_SUFFIXES, f"binary/media fixture committed: {rel}")
            self.assertLessEqual(path.stat().st_size, MAX_BYTES, f"file over 2 MiB committed: {rel}")
            with path.open("rb") as fh:
                head = fh.read(4)
            self.assertNotIn(head, MACHO_MAGMAS, f"Mach-O binary committed: {rel}")
            self.assertFalse(head.startswith(ELF_MAGIC), f"ELF binary committed: {rel}")


if __name__ == "__main__":
    unittest.main()