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
          and/or the KC. With --firmware-dir, the real gen80000_sqe.fw
          payload bytes (not just the 32-byte pin digest) must be linked
          into the KC followed by their little-endian size constant, so
          --no-firmware pins and uncoalesced weak NativeAdrenoFirmware-
          Defaults defaults cannot pass; a real arm64 Mach-O blob's
          symbol table is scanned for leftover weak definitions, and
          --coalesce-report verifies coalesce-weak.py kept the firmware
          image symbols strong in PianoA830Firmware.o.
  Gate 4  Native kext bundle integrity + kc-build.log vtable/keeping.
  Gate 5  Trustcache contains the target bundle's CDHash.

With --image, the KC and trustcache are extracted in memory from the
Android boot image's FAT32 ramdisk (EFI/UniXNU/Payloads/) — no mounts.

Exit status: 0 when every gate passes, 1 otherwise. --json prints a
machine-readable report as well.
"""

import argparse
import json
import hashlib
import plistlib
import re
import struct
import subprocess
import sys
from pathlib import Path

# The SHA-256 of 0 bytes: what a placeholder/weak "firmware" default would pin.
# Gate 3 rejects it — a 0-byte file's hash is never a real GPU firmware pin, so a
# missing or emptied gen80000_sqe.fw can no longer slip past the gate as a "pass".
EMPTY_SHA256 = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

# A real GPU microcode payload is never this small (gen80000_sqe.fw is ~112 KiB):
# anything under this is a placeholder, not firmware.
SQE_PAYLOAD_MIN = 4096
# The firmware image symbols (asm labels; the report may carry either form).
COALESCE_SYMBOLS = ("_native_adreno_sqe_firmware_image",
                    "_native_adreno_sqe_firmware_image_size")
# Mirrors tooling/k27/coalesce-weak.py's nlist filters.
MH_MAGIC_64 = 0xfeedfacf
LC_SYMTAB = 2
N_STAB, N_EXT, N_TYPE, N_SECT, N_WEAK_DEF = 0xe0, 0x01, 0x0e, 0x0e, 0x0080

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
    every blob; forbidden bytes must be absent from every blob.

    The expected hash must not be the SHA-256 of 0 bytes (EMPTY_SHA256): that
    is a placeholder/weak firmware default, not a pin, and would "pass" against
    a build that simply carries the empty file's hash."""
    if (expected_sha256 or "").lower() == EMPTY_SHA256:
        return False, ("expected SQE hash is the SHA-256 of 0 bytes: a "
                       "placeholder/weak firmware default, not a pin")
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


def gate3_firmware_payload(kc, sqe_bytes):
    """The real firmware payload — not just its 32-byte pin digest — must be linked
    into the KC: the .incbin'd image body followed (within 8-byte alignment, as
    tooling/k27/stage-piano-gpu-firmware.py emits) by its little-endian size
    constant. A --no-firmware staging keeps the pin but links the weak
    NativeAdrenoFirmwareDefaults {0}/size=0 default, which fails this check."""
    n = len(sqe_bytes)
    if n < SQE_PAYLOAD_MIN:
        return False, (f"firmware payload is {n} bytes (< {SQE_PAYLOAD_MIN}): "
                       f"a placeholder, not the GPU firmware")
    idx = kc.find(sqe_bytes)
    if idx < 0:
        return False, ("kc does not contain the gen80000_sqe.fw payload bytes "
                       "(only the pin digest?): the weak NativeAdrenoFirmwareDefaults "
                       "default would be active")
    tail = kc[idx + n: idx + n + 16]
    if struct.pack('<Q', n) not in tail:
        return False, ("kc payload is not followed by its little-endian size "
                       "constant (stage-piano-gpu-firmware emits .p2align 3 + .quad)")
    return True, f"kc contains the {n}-byte payload and its size constant"


def macho_weak_definitions(blob, names):
    """If blob is a real arm64 MH_MAGIC_64 Mach-O, return the subset of `names`
    that still carry a weak definition in its symbol table (what an uncoalesced
    NativeAdrenoFirmwareDefaults default looks like). Returns None for non-Mach-O
    blobs (synthetic fixtures) so callers can skip the scan."""
    if len(blob) < 32 or struct.unpack_from('<I', blob, 0)[0] != MH_MAGIC_64:
        return None
    try:
        ncmds, = struct.unpack_from('<I', blob, 16)
        offset, table = 32, None
        for _ in range(ncmds):
            if offset + 8 > len(blob):
                break
            cmd, size = struct.unpack_from('<II', blob, offset)
            if cmd == LC_SYMTAB and offset + 24 <= len(blob):
                table = struct.unpack_from('<4I', blob, offset + 8)
                break
            offset += size
        if table is None:
            return None
        symoff, nsyms, stroff, strsize = table
        strings = blob[stroff:stroff + strsize]
        weak = set()
        for i in range(nsyms):
            at = symoff + 16 * i
            if at + 16 > len(blob):
                break
            strx, n_type, n_sect, n_desc, _ = struct.unpack_from('<IBBHQ', blob, at)
            if n_type & N_STAB or not n_type & N_EXT or n_type & N_TYPE != N_SECT:
                continue
            if not n_desc & N_WEAK_DEF:
                continue
            if strx >= len(strings):
                continue
            end = strings.find(b'\0', strx)
            name = strings[strx:end if end >= 0 else len(strings)].decode(errors='replace')
            if name in names:
                weak.add(name)
        return weak
    except (struct.error, ValueError):
        return None


def check_coalesce_report(path):
    """--coalesce-report: coalesce-weak.py's coalesce-report.json must show the
    firmware image symbols kept STRONG in PianoA830Firmware.o with the weak
    NativeAdrenoFirmwareDefaults.o default dropped — otherwise the uncoalesced
    weak {0} default can still win references in other translation units."""
    try:
        data = json.loads(Path(path).read_text())
    except (OSError, ValueError) as exc:
        return False, f"coalesce report unreadable: {exc}"
    if not isinstance(data, dict):
        return False, "coalesce report is not a JSON object"
    details, ok = [], True
    for sym in COALESCE_SYMBOLS:
        entry = next((data[k] for k in (sym, sym.lstrip('_')) if k in data), None)
        if entry is None:
            ok = False
            details.append(f"{sym}: no record in the report (an uncoalesced weak "
                           f"default cannot be ruled out)")
            continue
        kept = str(entry.get('kept', ''))
        kind = str(entry.get('kind', ''))
        dropped = [str(d) for d in entry.get('dropped', [])]
        defaults_dropped = any('NativeAdrenoFirmwareDefaults.o' in d for d in dropped)
        good = kind == 'strong' and 'PianoA830Firmware.o' in kept and defaults_dropped
        ok = ok and good
        details.append(f"{sym}: kept={kept or '?'} kind={kind or '?'} "
                       f"defaults_dropped={defaults_dropped}")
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
                         "becomes the expected SQE hash and its payload bytes "
                         "must be linked into the KC")
    ap.add_argument("--coalesce-report",
                    help="coalesce-weak.py's coalesce-report.json; verifies the "
                         "firmware image symbols were kept strong in "
                         "PianoA830Firmware.o with the weak default dropped")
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
    sqe_bytes = None
    if args.firmware_dir:
        # A missing, 0-byte or tiny gen80000_sqe.fw must fail here, clearly:
        # hashing it would pin a placeholder and Gate 3 would "pass" on a
        # build with no real GPU firmware (see EMPTY_SHA256 / SQE_PAYLOAD_MIN).
        sqe = Path(args.firmware_dir) / "gen80000_sqe.fw"
        if not sqe.is_file():
            print(f"FAIL  --firmware-dir: no {sqe}")
            return 1
        sqe_bytes = sqe.read_bytes()
        if len(sqe_bytes) == 0:
            print(f"FAIL  --firmware-dir: {sqe} is 0 bytes: a placeholder, "
                  f"not the GPU firmware")
            return 1
        if len(sqe_bytes) < SQE_PAYLOAD_MIN:
            print(f"FAIL  --firmware-dir: {sqe} is {len(sqe_bytes)} bytes "
                  f"(< {SQE_PAYLOAD_MIN}): a placeholder, not the GPU firmware")
            return 1
        expect_sqe = hashlib.sha256(sqe_bytes).hexdigest()
    if expect_sqe and expect_sqe.lower() == EMPTY_SHA256:
        print("FAIL  --expect-sqe-sha256: the SHA-256 of 0 bytes is not a pin")
        return 1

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
        ok_pin, detail = gate3_firmware_pin(blobs, expect_sqe, args.forbid_sqe_sha256)
        if sqe_bytes is not None:
            # The pin digest alone is not enough: --no-firmware staging compiles
            # the real 32-byte hash into the board object while the weak
            # {0}/size=0 NativeAdrenoFirmwareDefaults default stays linked.
            ok_payload, detail_payload = gate3_firmware_payload(kc, sqe_bytes)
            ok_pin, detail = ok_pin and ok_payload, f"{detail} | {detail_payload}"
        # A real arm64 Mach-O blob must carry no weak definition of the firmware
        # image symbols (an uncoalesced weak default); synthetic blobs skip.
        weak_hits = []
        for label, blob in blobs:
            weak = macho_weak_definitions(blob, COALESCE_SYMBOLS)
            if weak:
                weak_hits.append(f"{label}: weak {', '.join(sorted(weak))}")
        if weak_hits:
            ok_pin = False
            detail += f" | uncoalesced weak defaults: {'; '.join(weak_hits)}"
        if args.coalesce_report:
            ok_coalesce, detail_coalesce = check_coalesce_report(args.coalesce_report)
            ok_pin, detail = ok_pin and ok_coalesce, f"{detail} | {detail_coalesce}"
        run("Gate 3 firmware pin parity", ok_pin, detail)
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
