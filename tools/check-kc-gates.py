#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Binary hard gates for a built kernel collection (KC) and RAM image.

Pure Python 3 stdlib. Verifies the five binary properties that every
Round 5 (fix14-21g + R5) build must satisfy, plus an optional git
cleanliness check:

  Gate 1  AppleKeyStore: enough occurrences in the KC and the
          com.unixnu.driver.ARMPlatformStandIn personality present in
          the KC's _PrelinkInfoDictionary plist.
  Gate 2  V2 zero-translation switch markers in the KC.
  Gate 3  GPU firmware pin parity: expected SQE SHA-256 bytes present
          (and forbidden stale-pin bytes absent) in the board object
          and/or the KC.
  Gate 4  Native kext bundle integrity + kc-build.log vtable/keeping.
  Gate 5  Trustcache contains the target bundle's CDHash.

With --image, the KC and trustcache are extracted in memory from the
Android boot image's FAT32 ramdisk (EFI/UniXNU/Payloads/) — no mounts.

Exit status: 0 when every gate passes, 1 otherwise. --json prints a
machine-readable report as well.
"""

import argparse
import json
import plistlib
import re
import struct
import subprocess
import sys
from pathlib import Path

MIN_KEEPING_DEFAULT = 60
MIN_TRUST_ENTRIES = 10000
MANDATORY_BUNDLES = {
    "ARMPlatformStandIn", "PianoA830", "NativeUfs", "NativeRamBlock",
    "PianoDpu", "PianoPower", "PianoWifi", "PianoSensors",
}
BUNDLE_ID_RE = re.compile(rb"com\.unixnu\.driver\.([A-Za-z0-9_]+)")


# --------------------------------------------------------------------------
# Android boot image + FAT32 (read-only, in memory)
# --------------------------------------------------------------------------

def parse_android_boot(data):
    """Return (kernel_bytes, ramdisk_bytes) from an Android boot image."""
    if data[:8] != b"ANDROID!":
        raise ValueError("not an Android boot image (bad magic)")
    (kernel_size, _kaddr, ramdisk_size, _raddr,
     second_size, _saddr, _tags, page_size, _ver, _os) = struct.unpack_from(
        "<10I", data, 8)
    if page_size == 0:
        raise ValueError("Android boot header has page_size 0")
    kernel = data[page_size:page_size + kernel_size]
    offset = page_size + ((kernel_size + page_size - 1) // page_size) * page_size
    ramdisk = data[offset:offset + ramdisk_size]
    if len(kernel) != kernel_size or len(ramdisk) != ramdisk_size:
        raise ValueError("truncated Android boot image")
    return kernel, ramdisk


class Fat32:
    """Minimal read-only FAT32 reader over a bytes object."""

    def __init__(self, data):
        self.data = data
        bpb = data[:512]
        self.bytes_per_sector = struct.unpack_from("<H", bpb, 11)[0]
        self.sectors_per_cluster = bpb[13]
        self.reserved_sectors = struct.unpack_from("<H", bpb, 14)[0]
        self.num_fats = bpb[16]
        self.fat_size = struct.unpack_from("<I", bpb, 36)[0]
        self.root_cluster = struct.unpack_from("<I", bpb, 44)[0]
        if self.bytes_per_sector == 0 or self.sectors_per_cluster == 0 \
                or self.fat_size == 0:
            raise ValueError("not a FAT32 filesystem")
        self.cluster_size = self.bytes_per_sector * self.sectors_per_cluster
        self.fat_offset = self.reserved_sectors * self.bytes_per_sector
        self.data_offset = (self.reserved_sectors
                            + self.num_fats * self.fat_size) * self.bytes_per_sector

    def _cluster_offset(self, cluster):
        return self.data_offset + (cluster - 2) * self.cluster_size

    def _next_cluster(self, cluster):
        pos = self.fat_offset + cluster * 4
        return struct.unpack_from("<I", self.data, pos)[0] & 0x0FFFFFFF

    def read_chain(self, first_cluster):
        chunks = []
        cluster = first_cluster
        seen = set()
        while 2 <= cluster < 0x0FFFFFF8 and cluster not in seen:
            seen.add(cluster)
            pos = self._cluster_offset(cluster)
            chunks.append(self.data[pos:pos + self.cluster_size])
            cluster = self._next_cluster(cluster)
        return b"".join(chunks)

    def _read_dir(self, first_cluster):
        """Yield (name, first_cluster, size) for non-deleted entries.

        Long file names (LFN entries, attr 0x0F) preceding a short entry
        are reassembled and preferred over the 8.3 alias.
        """
        raw = self.read_chain(first_cluster)
        lfn_parts = []
        for pos in range(0, len(raw) - 31, 32):
            entry = raw[pos:pos + 32]
            if entry[0] == 0x00:
                break
            if entry[0] == 0xE5:  # deleted
                continue
            if entry[11] == 0x0F:  # LFN fragment
                seq = entry[0] & 0x1F
                chars = (entry[1:11] + entry[14:26] + entry[28:32])
                text = chars.decode("utf-16-le", "replace").rstrip("\x00\uffff")
                lfn_parts.append((seq, text))
                continue
            name = entry[0:8].decode("ascii", "replace").rstrip()
            ext = entry[8:11].decode("ascii", "replace").rstrip()
            full = name + ("." + ext if ext else "")
            if lfn_parts:
                full = "".join(text for _seq, text in sorted(lfn_parts))
                lfn_parts = []
            first = (struct.unpack_from("<H", entry, 20)[0] << 16) \
                | struct.unpack_from("<H", entry, 26)[0]
            size = struct.unpack_from("<I", entry, 28)[0]
            yield full, first, size

    def extract(self, path):
        """Read a file by '/'-separated path (case-insensitive)."""
        parts = [p for p in path.split("/") if p]
        cluster = self.root_cluster
        for depth, part in enumerate(parts):
            found = None
            for name, first, size in self._read_dir(cluster):
                if name.upper() == part.upper():
                    found = (first, size)
                    break
            if found is None:
                raise FileNotFoundError(f"{path} (missing component {part!r})")
            if depth == len(parts) - 1:
                return self.read_chain(found[0])[:found[1]]
            cluster = found[0]
        raise FileNotFoundError(path)


def extract_from_image(image_path):
    """Return (kc_bytes, trustcache_bytes) from an Android boot image."""
    data = Path(image_path).read_bytes()
    _kernel, ramdisk = parse_android_boot(data)
    fat = Fat32(ramdisk)
    kc = fat.extract("EFI/UniXNU/Payloads/kernel.macho")
    trust = fat.extract("EFI/UniXNU/Payloads/kernel.macho.trustcache")
    return kc, trust


# --------------------------------------------------------------------------
# Gates
# --------------------------------------------------------------------------

def gate1_applekeystore(kc):
    count = kc.count(b"AppleKeyStore")
    personality_ok = False
    for match in re.finditer(rb"<plist[^>]*>", kc):
        end = kc.find(b"</plist>", match.start())
        if end < 0:
            continue
        segment = kc[match.start():end + 8]
        if b"_PrelinkInfoDictionary" not in segment:
            continue
        try:
            plist = plistlib.loads(segment)
        except Exception:
            continue
        for entry in plist.get("_PrelinkInfoDictionary", []) or []:
            if isinstance(entry, dict) and \
                    entry.get("CFBundleIdentifier") == \
                    "com.unixnu.driver.ARMPlatformStandIn":
                personalities = entry.get("IOKitPersonalities", {}) or {}
                personality_ok = "AppleKeyStore" in personalities
    ok = count >= 22 and personality_ok
    return ok, f"AppleKeyStore occurrences={count} (need >=22), " \
               f"ARMPlatformStandIn AppleKeyStore personality={personality_ok}"


def gate2_v2_switch(kc):
    counts = {
        "NativeAdrenoMetalV2": kc.count(b"NativeAdrenoMetalV2"),
        "NativeAdrenoMetalV2Device": kc.count(b"NativeAdrenoMetalV2Device"),
        "piano_gpu_v2_ws": kc.count(b"piano_gpu_v2_ws"),
    }
    ok = counts["NativeAdrenoMetalV2"] >= 4 \
        and counts["NativeAdrenoMetalV2Device"] >= 1 \
        and counts["piano_gpu_v2_ws"] >= 3
    detail = ", ".join(f"{k}={v}" for k, v in counts.items()) + \
             " (need >=4 / >=1 / >=3)"
    return ok, detail


def gate3_firmware_pin(blobs, expected_sha256, forbid_sha256=None):
    """blobs: list of (label, bytes). Expected bytes must be present in
    every blob; forbidden bytes must be absent from every blob."""
    expected = bytes.fromhex(expected_sha256)
    details = []
    ok = True
    for label, blob in blobs:
        present = expected in blob
        details.append(f"{label}: expected_present={present}")
        ok = ok and present
        if forbid_sha256:
            forbidden = bytes.fromhex(forbid_sha256)
            absent = forbidden not in blob
            details.append(f"{label}: forbidden_absent={absent}")
            ok = ok and absent
    return ok, "; ".join(details)


def _prelink_entry_count(kc):
    for match in re.finditer(rb"<plist[^>]*>", kc):
        end = kc.find(b"</plist>", match.start())
        if end < 0:
            continue
        segment = kc[match.start():end + 8]
        if b"_PrelinkInfoDictionary" not in segment:
            continue
        try:
            return len(plistlib.loads(segment).get("_PrelinkInfoDictionary", []) or [])
        except Exception:
            return None
    return None


def gate4_kext_integrity(kc, kc_log_text=None, min_keeping=MIN_KEEPING_DEFAULT):
    found = {m.decode() for m in BUNDLE_ID_RE.findall(kc)}
    missing = sorted(MANDATORY_BUNDLES - found)
    details = [f"unique com.unixnu.driver.* bundles={len(found)} (need >=29), "
               f"missing_mandatory={missing or 'none'}"]
    ok = len(found) >= 29 and not missing
    if kc_log_text is not None:
        vtables = [ln for ln in kc_log_text.splitlines() if "vtable check" in ln]
        bad_vtables = [ln for ln in vtables if not re.search(r'\b0 problem slots\b', ln)]
        if not vtables:
            details.append('KC log is missing vtable check output')
            ok = False
        keeping_match = re.search(r"keeping (\d+) kexts", kc_log_text)
        keeping = int(keeping_match.group(1)) if keeping_match else None
        if keeping is None:
            # Some build logs (kc-build*.log) do not echo the keeping line;
            # fall back to the number of entries embedded in the KC's
            # _PrelinkInfoDictionary (all linked kexts, a superset of kept).
            keeping = _prelink_entry_count(kc)
            details.append(f"keeping=None in log; _PrelinkInfoDictionary entries={keeping} "
                           f"(fallback, need >= {min_keeping})")
        else:
            details.append(f"vtable_problem_lines={len(bad_vtables)} "
                           f"(need 0), keeping={keeping} (need >= {min_keeping})")
        ok = ok and not bad_vtables and keeping is not None \
            and keeping >= min_keeping
    return ok, "; ".join(details)


def parse_trustcache(data):
    """Return (entry_count, set_of_cdhash_bytes) for this trustcache layout.

    Header: u32 segment count followed by that many u32 segment offsets;
    segment bodies follow contiguously. Entry count is the total segment
    bytes divided by the 24-byte record stride (a sanity bound; the
    authoritative check is the raw CDHash presence).
    """
    if len(data) < 8:
        raise ValueError("trustcache too small")
    count = struct.unpack_from("<I", data, 0)[0]
    if count == 0 or count > 10000 or 4 + 4 * count > len(data):
        raise ValueError(f"implausible trustcache segment count {count}")
    offsets = struct.unpack_from(f"<{count}I", data, 4)
    total = 0
    for i, start in enumerate(offsets):
        end = offsets[i + 1] if i + 1 < len(offsets) else len(data)
        total += max(0, end - start)
    return total // 24, data


def gate5_trustcache(trustcache, expect_cdhash):
    entries, data = parse_trustcache(trustcache)
    present = bytes.fromhex(expect_cdhash) in data
    ok = present and entries >= MIN_TRUST_ENTRIES
    return ok, f"entries~{entries} (need >= {MIN_TRUST_ENTRIES}), " \
               f"CDHash {expect_cdhash} present={present}"


def check_git_clean(repo_dir):
    proc = subprocess.run(["git", "-C", str(repo_dir), "status", "--porcelain"],
                          capture_output=True, text=True, timeout=60)
    if proc.returncode != 0:
        return False, f"git status failed: {proc.stderr.strip() or proc.returncode}"
    lines = [ln for ln in proc.stdout.splitlines() if ln.strip()]
    if lines:
        return False, f"git status dirty ({len(lines)} entries, e.g. {lines[0]})"
    return True, "git status --porcelain is empty"


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------

def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kc", help="path to the built KC .bin")
    ap.add_argument("--image", help="path to an Android boot .img (extract KC "
                                    "and trustcache from its FAT ramdisk)")
    ap.add_argument("--trustcache", help="path to kernel.macho.trustcache")
    ap.add_argument("--board-obj", help="path to PianoA830Board.o (Gate 3)")
    ap.add_argument("--expect-sqe-sha256", help="expected SQE firmware SHA-256 (hex)")
    ap.add_argument("--firmware-dir",
                    help="directory containing gen80000_sqe.fw; its SHA-256 "
                         "becomes the expected SQE hash")
    ap.add_argument("--forbid-sqe-sha256",
                    help="forbidden stale SQE SHA-256 (hex, full or prefix)")
    ap.add_argument("--expect-bundle-cdhash", help="expected bundle CDHash (40 hex)")
    ap.add_argument("--kc-log", help="path to kc-build.log (Gate 4)")
    ap.add_argument("--min-keeping", type=int, default=MIN_KEEPING_DEFAULT)
    ap.add_argument("--check-git-clean", metavar="REPO_DIR")
    ap.add_argument("--json", action="store_true", help="also print JSON report")
    args = ap.parse_args(argv)

    kc = None
    trustcache = None
    if args.image:
        try:
            kc, trustcache = extract_from_image(args.image)
        except Exception as exc:
            print(f"FAIL  image extraction: {exc}")
            return 1
    if args.kc:
        kc = Path(args.kc).read_bytes()
    if args.trustcache:
        trustcache = Path(args.trustcache).read_bytes()
    if kc is None:
        print("FAIL  no KC: pass --kc or --image")
        return 1

    expect_sqe = args.expect_sqe_sha256
    if args.firmware_dir:
        import hashlib
        sqe = Path(args.firmware_dir) / "gen80000_sqe.fw"
        expect_sqe = hashlib.sha256(sqe.read_bytes()).hexdigest()

    results = []

    def run(name, ok, detail):
        results.append({"gate": name, "pass": bool(ok), "detail": detail})
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {detail}")

    run("Gate 1 AppleKeyStore", *gate1_applekeystore(kc))
    run("Gate 2 V2 zero-translation switch", *gate2_v2_switch(kc))

    if expect_sqe:
        blobs = [("kc", kc)]
        if args.board_obj:
            blobs.insert(0, ("board-obj", Path(args.board_obj).read_bytes()))
        run("Gate 3 firmware pin parity",
            *gate3_firmware_pin(blobs, expect_sqe, args.forbid_sqe_sha256))
    else:
        run("Gate 3 firmware pin parity", False,
            "no --expect-sqe-sha256 or --firmware-dir given")

    kc_log_text = None
    if args.kc_log:
        kc_log_text = Path(args.kc_log).read_text(errors="replace")
    if kc_log_text is None:
        run("Gate 4 kext & vtable integrity", False, "no --kc-log given")
    else:
        run("Gate 4 kext & vtable integrity",
            *gate4_kext_integrity(kc, kc_log_text, args.min_keeping))

    if trustcache is not None and args.expect_bundle_cdhash:
        try:
            run("Gate 5 trustcache CDHash parity",
                *gate5_trustcache(trustcache, args.expect_bundle_cdhash))
        except Exception as exc:
            run("Gate 5 trustcache CDHash parity", False, f"parse error: {exc}")
    else:
        run("Gate 5 trustcache CDHash parity", False,
            "no trustcache (pass --trustcache or --image) or no "
            "--expect-bundle-cdhash given")

    if args.check_git_clean:
        run("Git cleanliness", *check_git_clean(args.check_git_clean))

    overall = all(r["pass"] for r in results)
    print(f"{'ALL GATES PASS' if overall else 'GATES FAILED'}")
    if args.json:
        print(json.dumps({"pass": overall, "results": results}, indent=2))
    return 0 if overall else 1


if __name__ == "__main__":
    sys.exit(main())
