# SPDX-License-Identifier: BSD-2-Clause-Patent
"""File allowlist for one image-free, local-only Xiaomi Pad 8 Pro update."""
import hashlib
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROFILE = "configs/profiles/piano-16-512.toml"
BUNDLE = "NativeAdrenoMetalV2Client2.bundle"
CLIENT = "5e7115b43addbfd82934401ed4ef9565af335b1b"
PREFIX = f"payloads/{BUNDLE}/Contents/"
APP = "Piano AirDrop Progress.app/Contents"
SHIM = "7199075c0eb24bda0395d7e35ae7a3931f11c6df845ec71fe60eb7302508c0e9"
FD = "bceb109198c0fc2a6228f1b51411fec38347d636e380bb2d02d01df292e56af1"
DTB = "50636effb5f54306ec0ab9a3061cd163d7f003d8797e04585a33205918856840"
SOURCES = {
    "apple": ("UniversalMac_27.3_26C5035r_Restore.ipsw", 27206093542,
              "1f372fa17c2a6c7e10fd135213b928028e9fbe73d54b949deb6c04bea57c93fa"),
    "xiaomi": ("piano-ota_full-OS4.0.5.0.XPYCNXM-user-17.0-86f6af9e1b.zip", 10268905041,
               "6e2e811af259d838fcfcdb6c88c31901ce6b0c9686b9cd4087115f1690198ff0"),
    "maintenance": ("boot-ram-maintenance.img", 49180672,
                    "54001a50a13fe80c3bd8e926161608b71d91e57e2d6be6b83cdc2bc62b5f6fbc"),
}
# Only the host and its nested system extension. No approval data or capture client.
CAMERA = "tablet/PianoCamera.app/Contents/"
EXT_ID = "com.unixnu.PianoCamera.Extension"
EXT = f"{CAMERA}Library/SystemExtensions/{EXT_ID}.systemextension/Contents/"
CAMERA_HASHES = ("84b9ae18b0ae8e531b66b18f4e3244df0ae7634b", "4c5863922cd7f163b6450a314d03040abb7b770f")
PINS = {
    "payloads/kernel.macho": "8b35aaf345b6e341915078a92df3f376b2f5553d14bbb8e0094bfdab56d42bfd",
    "payloads/kernel.macho.trustcache": "794502bc37e30d7f7f1ce0dce672d8a34fce64510a971edfc5486a4441a33fdc",
    "payloads/firmware/gen80000_sqe.fw": "9c8f009bea112d7c06dd2ccb67e889999459e53b92f0f4859f5ea0db067ad6b5",
    "payloads/firmware/PianoAudio/fs19xx.fsm": "ab060b8476065bd789f327f7f8e724a2e17d94e93a85e2e8aa4b4954ce88b90e",
    CAMERA + "Info.plist": "0eeaeb3ee3c30d1dd0d274e4757893d9e4a809554385e1b6d8c4054000923de0",
    EXT + "Info.plist": "e4ec0ec55f733730b121fe88423191f802153b08b6b793aeaa727dd1c7720007",
    EXT + f"MacOS/{EXT_ID}": "961a482aa0bc5da5143c1ced8a278ea98dc0faf622b7190c0c0afea5fb534c82",
    EXT + "_CodeSignature/CodeResources": "defd65cce4ce91a943c0bdcfae0d097b989174f552ccfa0a7603c16eeb138832",
    CAMERA + "MacOS/PianoCamera": "c3712f61414abf455c1bc884894cff07146bd39eb38bf4694e15cbd4d76cf3d3",
    CAMERA + "_CodeSignature/CodeResources": "58241970b37b53e3eedd4dec06d8e34b42eab6fdd574e47848b4b905179c820d",
    PREFIX + "Info.plist": "f153383c7cc11a22cf47715ef43af1ba1cbb0ca1bac868bdd68c25f4ee1d59b1",
    PREFIX + "MacOS/NativeAdrenoMetalV2Client2": "18a3dd60f83140e07e5cf7aa048504126b05cee7baf7faea2beb9c9112586c2b",
    PREFIX + "Resources/NativeAdrenoMetalV2.publish": "729b54019a47ad47b3374666738b258d9a94fe3adf2b76218fb0668e99b0ca66",
    PREFIX + "_CodeSignature/CodeResources": "0b19d4185c2cd01f88cfaeab047dd6b357888b409d4670a5f6b35343af87bb57",
    f"Mac/{APP}/MacOS/Piano AirDrop Progress": "911d85001c023bed834da978fbe60fe10189e91b9c3d0409d5a40ea5c3824c21",
    f"tablet/{APP}/MacOS/Piano AirDrop Progress": "0cb457a36043683202c5e5502ee71eca6072bc3471dbc13f79755b7616ae34d2",
    "Mac/piano-awdl-check-arm64": "28a34d0926d5e84552fe6da930d5ee008d4cbac2ba10a5b54c60c49e9a1ffa6b",
    "tablet/piano-awdl-check-arm64e": "edbd33d7a0516d0288c17439d83fbe34b9e65a44bb17e128bfbf6da842287128",
    "tablet/piano-mic-diag-arm64e": "db6c09645caf9094c8435afb2c4e0f41ba1656fc76a25a160a7ec4c94b9ae696",
    "tablet/piano-audio-probe-arm64e": "85a4f34b6420cfb9e7ea9936ace8ec6acd9bf76d1a4d73bb9677a3681a3ddc47",
    "tablet/piano-metal-check-arm64e": "87e9ca6f74e25bbb89bf2ed8679c2d77abdc92b5341be2f0376667f28d6fc194",
}
for arch in ("Mac", "tablet"):
    PINS[f"{arch}/{APP}/Info.plist"] = "6e8b82df5e08668204a444fa545ab3625fc909f9ea85b890c7c673d8f9cc65a8"
    PINS[f"{arch}/{APP}/_CodeSignature/CodeResources"] = "defd65cce4ce91a943c0bdcfae0d097b989174f552ccfa0a7603c16eeb138832"

# Repository source -> installed filename. No recursive copies of build or firmware directories.
FILES = {path: path for path in (
    "LICENSE", PROFILE, "tools/piano-update-16-512", "tools/check-kc-gates.py",
    "tooling/bootimg/verify-ram-images.py", "tooling/linux/gpt-layout.py",
    "tooling/adt/adt_extra_ram.py", "tooling/adt/nvv3.py", "tooling/adt/boot_args.py",
    "tooling/offline/piano_kit.py", "tooling/persist/common.py", "tooling/persist/firmware.py",
    "docs/zh-CN/piano-16-512.md", "docs/drivers/airdrop-progress.md",
    "docs/drivers/airdrop-evidence.md", "docs/drivers/wireless-validation.md",
)}
FILES["tooling/offline/piano-camera-stage.pl"] = "tablet/piano-camera-stage.pl"
FILES["tooling/offline/piano-camera-16-512.command"] = "tablet/Camera.command"
FILES["tooling/offline/piano-16-512.command"] = "tablet/Client2.command"
FILES["tooling/offline/piano-mac-update.command"] = "Mac/Build.command"
FILES["tooling/offline/piano-16-512.Dockerfile"] = "Mac/Dockerfile"
FILES["tooling/offline/piano-16-512-readme.md"] = "README.md"
EXPECTED = set(FILES.values()) | set(PINS) | {"payloads/kc-checks.txt"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    require(path.is_file() and not path.is_symlink(), "Expected a regular input file")
    with path.open("rb") as fp:
        h = hashlib.sha256()
        for block in iter(lambda: fp.read(4 << 20), b""):
            h.update(block)
    return h.hexdigest()


def verify_source(kind, path):
    name, size, sha = SOURCES[kind]
    require(size is None or path.stat().st_size == size, f"Wrong length for {name}")
    require(digest(path) == sha, f"Wrong SHA-256 for {name}")
    print(f"PASS  {name}")


def component_name(name):
    # The CLI suppresses unexpected long errors. Only print known kit-relative names.
    if name.startswith(EXT):
        return "camera extension/" + name.removeprefix(EXT)
    return name


def parse_manifest(text):
    result = {}
    for line in text.splitlines():
        sha, sep, name = line.partition("  ")
        require(sep and name in EXPECTED and name not in result and re.fullmatch("[a-f0-9]{64}", sha),
                "Unknown, repeated or malformed checksum entry")
        require(sha == PINS.get(name, sha), f"Release pin mismatch for {component_name(name)}")
        result[name] = sha
    require(set(result) == EXPECTED, "Incomplete kit manifest")
    return result


def verify_kit(root=ROOT):
    manifest = root / "SHA256SUMS"
    require(manifest.is_file() and not manifest.is_symlink(), "Unpack the private kit first")
    targets = parse_manifest(manifest.read_text("utf-8"))
    for name, expected in targets.items():
        p = root / name
        require(p.is_file() and p.resolve() == root.resolve() / name and digest(p) == expected,
                f"Damaged kit file: {component_name(name)}")
    print(f"PASS  {len(targets)} files, including {len(PINS)} pinned binaries and resources")
