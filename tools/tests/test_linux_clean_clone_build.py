#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Regression gates for a clean Linux clone build: the flags, exec bits and paths a fresh
checkout needs before the kext builds and host tests can run (link wrappers, submodule
recursion, the Linux CommonCrypto shim, exec bits on the run suites the kext builds invoke,
the retired package/ layout, the verified-block-only globals, and the C host tests'
portability).

Run: python3 -m unittest discover -s tools/tests -v
"""

import importlib.util
import re
import shutil
import subprocess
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


def git_modes(rel):
    out = subprocess.run(["git", "-C", str(REPO), "ls-files", "--stage", "--", rel],
                         capture_output=True, text=True, check=True).stdout
    return {line.split("\t")[0].split()[0] for line in out.splitlines() if "\t" in line}


class TestLinkWrappersFuseLld(unittest.TestCase):
    """Clang's Darwin driver only forwards -platform_version when the link goes through lld
    explicitly (-fuse-ld=lld); --ld-path alone leaves it off and ld64.lld refuses."""

    def test_link_branches_fuse_lld_before_ld_path(self):
        for name in ("darwin-a830-cc", "darwin-a830-cxx"):
            text = (REPO / "metal-v2" / "bin" / name).read_text()
            link_lines = [line for line in text.splitlines() if "--ld-path" in line]
            self.assertEqual(len(link_lines), 1, name)
            line = link_lines[0]
            self.assertIn("-fuse-ld=lld", line, name)
            self.assertLess(line.index("-fuse-ld=lld"), line.index("--ld-path"), name)


class TestFrame2FixtureGeneration(unittest.TestCase):
    """build.rs embeds the local Metal -> ir3 fixtures when they exist; the generated include
    path must carry the assets/ segment so both a fixture-full tree and a clean clone compile."""

    def test_generated_include_path_uses_the_assets_dir(self):
        text = (REPO / "metal-v2" / "unixnu-nativemetal" / "rust" / "harness-host" / "build.rs").read_text()
        self.assertIn('/assets/{rel}', text)
        self.assertIn('F2_FRAME2_ASSETS_PRESENT', text)


class TestFirmwareSubmodulesAreRecursive(unittest.TestCase):
    def test_setup_mu_updates_submodules_recursively(self):
        text = (REPO / "tooling" / "firmware" / "setup-mu.sh").read_text()
        self.assertRegex(text, r"submodule update[^\n]*--init --recursive")


class TestLinuxCommonCryptoShim(unittest.TestCase):
    SHIM = REPO / "drivers" / "include" / "linux-host" / "CommonCrypto" / "CommonDigest.h"

    def test_shim_exists_and_covers_the_used_surface(self):
        self.assertTrue(self.SHIM.is_file())
        text = self.SHIM.read_text()
        for symbol in ("CC_SHA256_DIGEST_LENGTH", "CC_SHA256_CTX", "CC_SHA256_Init",
                       "CC_SHA256_Update", "CC_SHA256_Final", "CC_SHA256", "CC_LONG"):
            self.assertIn(symbol, text, symbol)
        self.assertIn("#include <openssl/sha.h>", text)
        self.assertIn("OPENSSL_SUPPRESS_DEPRECATED", text)

    def test_no_references_to_the_untracked_include_dir(self):
        names = subprocess.run(["git", "-C", str(REPO), "ls-files"],
                               capture_output=True, text=True, check=True).stdout.splitlines()
        for name in names:
            if not name.endswith((".sh", ".py")):
                continue
            if name == "tools/tests/test_linux_clean_clone_build.py":
                continue          # this gate quotes the forbidden path in its own source
            text = (REPO / name).read_text(errors="replace")
            self.assertNotIn("out/linux-host-include", text, name)

    def test_video_builds_point_at_the_tracked_shim(self):
        builder = (REPO / "tooling" / "k27" / "build-native-piano-video.sh").read_text()
        runner = (REPO / "drivers" / "PianoVideo" / "tests" / "run-bringup-host.sh").read_text()
        self.assertIn('-I "$D/drivers/include/linux-host"', builder)
        self.assertIn("-I drivers/include/linux-host", runner)


class TestRunSuitesAreExecutable(unittest.TestCase):
    """A clean clone must be able to run the host suites the kext builds invoke directly."""

    REQUIRED = ("drivers/common/tests/run.sh", "drivers/PianoDwc3/tests/run.sh")

    def test_run_suites_tracked_as_755(self):
        targets = set(self.REQUIRED)
        for script in sorted((REPO / "tooling" / "k27").glob("build-native-*.sh")):
            base = None
            for line in script.read_text().splitlines():
                if line.lstrip().startswith("#"):
                    continue          # prose, not a command
                for match in re.finditer(r'\$D/([A-Za-z0-9_./-]*run[A-Za-z0-9_-]*\.sh)', line):
                    targets.add(match.group(1))
                assign = re.match(r'\s*(?:P|D)=\$D/([A-Za-z0-9_./-]+)\s*$', line)
                if assign:
                    base = assign.group(1)
                if base:
                    for match in re.finditer(r'\$(?:P)/([A-Za-z0-9_./-]*run[A-Za-z0-9_-]*\.sh)', line):
                        targets.add(f"{base}/{match.group(1)}")
        for rel in sorted(targets):
            self.assertTrue((REPO / rel).is_file(), rel)
            self.assertEqual(git_modes(rel), {"100755"}, f"{rel}: git modes {git_modes(rel)}")


class TestNoStalePackagePaths(unittest.TestCase):
    REPORTED = ("drivers/include/tests/region0_allow_check.py",
                "drivers/PianoIR/tests/run-ir-host.sh",
                "drivers/common/tests/run-firmware-tests.py",
                "drivers/PianoBluetooth/tests/run-firmware-host.py")

    def test_reported_files_have_no_package_refs(self):
        for rel in self.REPORTED:
            self.assertNotIn("package/", (REPO / rel).read_text(), rel)

    def test_build_scripts_have_no_functional_package_refs(self):
        self.assertEqual(parity.find_stale_package_refs(REPO), [])


class TestVerifiedOnlyGlobalsAndDeadVariables(unittest.TestCase):
    def test_native_ufs_root_globals_guarded(self):
        text = (REPO / "drivers" / "NativeUfs" / "NativeUfs.cpp").read_text()
        idx = text.index("static uint32_t gRootObjects;")
        guard = text.rfind("#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK", 0, idx)
        self.assertGreater(guard, -1)
        # every use sits behind the same guard
        self.assertEqual(text.count("gRootObjects = layout->objects;"), 1)

    def test_piano_dp_has_no_write_only_counter(self):
        self.assertNotIn("gLoads", (REPO / "drivers" / "PianoDp" / "PianoDp.cpp").read_text())

    def test_kext_build_appends_to_caller_ccc_overrides(self):
        text = (REPO / "tooling" / "k27" / "build-native-kext.py").read_text()
        self.assertIn("os.environ.get('CCC_OVERRIDE_OPTIONS')", text)


C_TESTS = (
    "drivers/PianoAudio/tests/pcm_host.c",
    "drivers/PianoAudio/tests/live_host.c",
    "drivers/PianoAudio/tests/session_host.c",
    "drivers/PianoSensors/tests/orient.c",
    "drivers/PianoSensors/tests/load.c",
    "drivers/PianoSensors/tests/bringup.c",
)


@unittest.skipUnless(shutil.which("cc"), "no C compiler")
class TestHostCTestPortability(unittest.TestCase):
    def test_syntax_under_c11_werror(self):
        for rel in C_TESTS:
            result = subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                                     str(REPO / rel)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, f"{rel}: {result.stderr}")

    def test_no_comment_backslash_hazards_in_driver_sources(self):
        # A trailing backslash in a // comment is a -Wcomment multi-line-comment hazard under
        # GCC -Werror (clang stays quiet, so only a gcc-built host test ever sees it).
        for ext in ("*.c", "*.h", "*.cpp", "*.mm"):
            for path in sorted((REPO / "drivers").rglob(ext)):
                for i, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
                    self.assertNotRegex(line, r"^\s*//.*\\$",
                                        f"{path.relative_to(REPO)}:{i} ends a // comment with a backslash")

    def test_feature_and_math_guards_present(self):
        load = (REPO / "drivers" / "PianoSensors" / "tests" / "load.c").read_text()
        self.assertLess(load.index("_POSIX_C_SOURCE"), load.index("#include"))
        for rel in ("drivers/PianoAudio/tests/pcm_host.c", "drivers/PianoAudio/tests/live_host.c",
                    "drivers/PianoSensors/tests/orient.c"):
            text = (REPO / rel).read_text()
            self.assertIn("#define M_PI", text, rel)
            self.assertLess(text.index("_POSIX_C_SOURCE"), text.index("#include <math.h>"), rel)
        bringup = (REPO / "drivers" / "PianoSensors" / "tests" / "bringup.c").read_text()
        self.assertRegex(bringup, r"if \(length\)\s*(?:/\*[^*]*\*/\s*)?memcpy\(copy, blob, length\)")


class TestRunnerPlatformGuards(unittest.TestCase):
    def test_audio_control_host_is_darwin_only(self):
        text = (REPO / "drivers" / "PianoAudio" / "tests" / "run-audio-host.sh").read_text()
        self.assertRegex(text, r'if \[ "\$\(uname -s\)" = Darwin \]; then\s*\n\s*run_test control_host')
        self.assertIn("SKIP control_host", text)

    def test_firmware_tests_skip_the_darwin_chain_off_macos(self):
        text = (REPO / "drivers" / "common" / "tests" / "run-firmware-tests.py").read_text()
        self.assertIn("sys.platform == 'darwin'", text)
        self.assertIn("SKIP firmware_host", text)
        self.assertIn("SKIP kernel-constraint compile", text)

    def test_sensors_runner_defaults_asan_off_leaks_on_linux(self):
        text = (REPO / "drivers" / "PianoSensors" / "tests" / "run-host-tests.py").read_text()
        self.assertRegex(text, r"sys\.platform != 'darwin'")
        self.assertIn("detect_leaks=0", text)


if __name__ == "__main__":
    unittest.main()
