#!/usr/bin/env python3
"""Ad-hoc 4 KiB-page Mach-O LC_CODE_SIGNATURE signer matching Apple codesign."""

import argparse
import hashlib
import os
import shutil
import struct
import sys
from pathlib import Path

MH_MAGIC_64 = 0xFEEDFACF
MH_EXECUTE = 0x2

LC_SYMTAB = 0x2
LC_DYSYMTAB = 0xB
LC_SEGMENT_64 = 0x19
LC_CODE_SIGNATURE = 0x1D
LC_DYLD_INFO = 0x22
LC_FUNCTION_STARTS = 0x26
LC_DATA_IN_CODE = 0x29
LC_DYLIB_CODE_SIGN_DRS = 0x2B
LC_LINKER_OPTIMIZATION_HINT = 0x2E
LC_DYLD_INFO_ONLY = 0x80000022
LC_DYLD_EXPORTS_TRIE = 0x80000033
LC_DYLD_CHAINED_FIXUPS = 0x80000034

CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CSMAGIC_REQUIREMENTS = 0xFADE0C01
CSMAGIC_BLOBWRAPPER = 0xFADE0B01

CSSLOT_CODEDIRECTORY = 0x0
CSSLOT_REQUIREMENTS = 0x2
CSSLOT_SIGNATURESLOT = 0x10000

CS_SUPPORTSEXECSEG = 0x20400
CS_ADHOC = 0x2
CS_EXECSEG_MAIN_BINARY = 0x1

PAGE_SIZE = 4096
PAGE_SHIFT = 12
VM_PAGE_SIZE = 0x4000
CMS_RESERVE_BYTES = 18000


def align_up(value: int, align: int) -> int:
    return (value + align - 1) & ~(align - 1)


def _max_linkedit_end(data: bytes, cmd: int, off: int) -> int:
    if cmd == LC_SYMTAB:
        symoff, nsyms, stroff, strsize = struct.unpack_from("<IIII", data, off + 8)
        return max(symoff + nsyms * 16 if nsyms else 0, stroff + strsize if strsize else 0)
    if cmd == LC_DYSYMTAB:
        (
            _ilocalsym, _nlocalsym, _iextdefsym, _nextdefsym, _iundefsym, _nundefsym,
            tocoff, ntoc, modtaboff, nmodtab, extrefsymoff, nextrefsyms,
            indirectsymoff, nindirectsyms, extreloff, nextrel, locreloff, nlocrel,
        ) = struct.unpack_from("<18I", data, off + 8)
        return max(
            tocoff + ntoc * 8 if ntoc else 0,
            modtaboff + nmodtab * 56 if nmodtab else 0,
            extrefsymoff + nextrefsyms * 4 if nextrefsyms else 0,
            indirectsymoff + nindirectsyms * 4 if nindirectsyms else 0,
            extreloff + nextrel * 8 if nextrel else 0,
            locreloff + nlocrel * 8 if nlocrel else 0,
        )
    if cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY):
        r_off, r_sz, b_off, b_sz, w_off, w_sz, l_off, l_sz, e_off, e_sz = struct.unpack_from("<10I", data, off + 8)
        return max(
            r_off + r_sz if r_sz else 0,
            b_off + b_sz if b_sz else 0,
            w_off + w_sz if w_sz else 0,
            l_off + l_sz if l_sz else 0,
            e_off + e_sz if e_sz else 0,
        )
    if cmd in (
        LC_FUNCTION_STARTS,
        LC_DATA_IN_CODE,
        LC_DYLIB_CODE_SIGN_DRS,
        LC_LINKER_OPTIMIZATION_HINT,
        LC_DYLD_EXPORTS_TRIE,
        LC_DYLD_CHAINED_FIXUPS,
    ):
        doff, dsize = struct.unpack_from("<II", data, off + 8)
        return doff + dsize if dsize else 0
    return 0


def parse_macho(buf: bytearray) -> dict:
    """Parse Mach-O 64-bit LE header, segments, and optional LC_CODE_SIGNATURE."""
    if len(buf) < 32:
        raise ValueError("File too small to be a Mach-O 64-bit binary")
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = struct.unpack_from("<8I", buf, 0)
    if magic != MH_MAGIC_64:
        raise ValueError(f"Unsupported Mach-O magic {hex(magic)}; expected single 64-bit LE Mach-O (0xfeedfacf)")

    off = 32
    end_cmds = 32 + sizeofcmds
    if end_cmds > len(buf):
        raise ValueError("Mach-O load commands extend past end of file")

    text_seg = None
    linkedit_seg = None
    code_sig_cmd = None
    min_section_off = len(buf)
    max_linkedit_end = 0
    cmds = []

    for idx in range(ncmds):
        if off + 8 > end_cmds:
            raise ValueError("Truncated load command")
        cmd, cmdsize = struct.unpack_from("<II", buf, off)
        if cmdsize < 8 or off + cmdsize > end_cmds:
            raise ValueError(f"Invalid load command size {cmdsize} at offset {off}")
        cmds.append((idx, cmd, off, cmdsize))

        if cmd == LC_SEGMENT_64:
            segname = buf[off + 8 : off + 24].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            vmaddr, vmsize, fileoff, filesize, maxprot, initprot, nsects, segflags = struct.unpack_from(
                "<QQQQIIII", buf, off + 24
            )
            seg_info = {
                "cmd_off": off,
                "name": segname,
                "vmaddr": vmaddr,
                "vmsize": vmsize,
                "fileoff": fileoff,
                "filesize": filesize,
            }
            if segname == "__TEXT":
                text_seg = seg_info
            elif segname == "__LINKEDIT":
                linkedit_seg = seg_info
            elif fileoff > 0 and filesize > 0 and fileoff < min_section_off:
                min_section_off = fileoff

            sec_off = off + 72
            for _ in range(nsects):
                s_off = struct.unpack_from("<I", buf, sec_off + 48)[0]
                if s_off > 0 and s_off < min_section_off:
                    min_section_off = s_off
                sec_off += 80
        elif cmd == LC_CODE_SIGNATURE:
            cs_off, cs_size = struct.unpack_from("<II", buf, off + 8)
            code_sig_cmd = {"idx": idx, "cmd_off": off, "cmdsize": cmdsize, "dataoff": cs_off, "datasize": cs_size}
        else:
            max_linkedit_end = max(max_linkedit_end, _max_linkedit_end(buf, cmd, off))

        off += cmdsize

    if text_seg is None:
        raise ValueError("Missing __TEXT segment")
    if linkedit_seg is None:
        raise ValueError("Missing __LINKEDIT segment")

    return {
        "filetype": filetype,
        "ncmds": ncmds,
        "sizeofcmds": sizeofcmds,
        "text_seg": text_seg,
        "linkedit_seg": linkedit_seg,
        "code_sig_cmd": code_sig_cmd,
        "min_section_off": min_section_off,
        "max_linkedit_end": max_linkedit_end,
    }


def strip_code_signature(buf: bytearray) -> bytearray:
    """Remove LC_CODE_SIGNATURE and truncate trailing signature bytes cleanly."""
    info = parse_macho(buf)
    cs = info["code_sig_cmd"]
    if cs is None:
        return buf

    cs_off = cs["dataoff"]
    if cs_off < info["max_linkedit_end"]:
        raise ValueError(
            f"Existing LC_CODE_SIGNATURE at {cs_off} precedes other __LINKEDIT data ending at {info['max_linkedit_end']}"
        )

    cmd_off = cs["cmd_off"]
    cmdsize = cs["cmdsize"]
    end_cmds = 32 + info["sizeofcmds"]
    if cmd_off + cmdsize < end_cmds:
        tail_len = end_cmds - (cmd_off + cmdsize)
        buf[cmd_off : cmd_off + tail_len] = buf[cmd_off + cmdsize : end_cmds]
        buf[end_cmds - cmdsize : end_cmds] = b"\x00" * cmdsize
    else:
        buf[cmd_off : cmd_off + cmdsize] = b"\x00" * cmdsize

    ncmds = info["ncmds"] - 1
    sizeofcmds = info["sizeofcmds"] - cmdsize
    struct.pack_into("<II", buf, 16, ncmds, sizeofcmds)

    # Refresh __LINKEDIT bounds before truncating.
    le = info["linkedit_seg"]
    le_filesize = cs_off - le["fileoff"]
    le_vmsize = align_up(le_filesize, VM_PAGE_SIZE)
    struct.pack_into("<Q", buf, le["cmd_off"] + 32, le_vmsize)
    struct.pack_into("<Q", buf, le["cmd_off"] + 48, le_filesize)

    return bytearray(buf[:cs_off])


def build_superblob(
    macho_prefix: bytes,
    code_limit: int,
    identifier: str,
    exec_seg_base: int,
    exec_seg_limit: int,
    exec_seg_flags: int,
    flags: int,
    info_plist_bytes: bytes | None,
    code_resources_bytes: bytes | None,
) -> tuple[bytes, str]:
    """Build Apple-compatible SuperBlob containing 4K CodeDirectory, RequirementSet, and CMS wrapper."""
    req_blob = struct.pack(">III", CSMAGIC_REQUIREMENTS, 12, 0)
    cms_blob = struct.pack(">II", CSMAGIC_BLOBWRAPPER, 8)

    special_hashes = [
        hashlib.sha256(info_plist_bytes).digest() if info_plist_bytes is not None else b"\x00" * 32,
        hashlib.sha256(req_blob).digest(),
    ]
    if code_resources_bytes is not None:
        special_hashes.append(hashlib.sha256(code_resources_bytes).digest())

    n_special = len(special_hashes)
    ident_bytes = identifier.encode("utf-8") + b"\x00"
    ident_offset = 88
    hash_offset = ident_offset + len(ident_bytes) + n_special * 32
    n_code_slots = (code_limit + PAGE_SIZE - 1) // PAGE_SIZE

    code_hashes = bytearray()
    for page_idx in range(n_code_slots):
        start = page_idx * PAGE_SIZE
        end = min(start + PAGE_SIZE, code_limit)
        code_hashes.extend(hashlib.sha256(macho_prefix[start:end]).digest())

    cd_len = hash_offset + len(code_hashes)
    code_limit_32 = code_limit if code_limit < (1 << 32) else 0
    code_limit_64 = 0 if code_limit < (1 << 32) else code_limit

    cd_header = struct.pack(
        ">IIIIIIIIIbbbbIIIIQQQQ",
        CSMAGIC_CODEDIRECTORY,
        cd_len,
        CS_SUPPORTSEXECSEG,
        flags,
        hash_offset,
        ident_offset,
        n_special,
        n_code_slots,
        code_limit_32,
        32,         # hashSize (SHA-256)
        2,          # hashType (SHA-256)
        0,          # platform
        PAGE_SHIFT, # pageSize (2^12 = 4096)
        0,          # spare2
        0,          # scatterOffset
        0,          # teamOffset
        0,          # spare3
        code_limit_64,
        exec_seg_base,
        exec_seg_limit,
        exec_seg_flags,
    )

    # Special slots sit immediately before hashOffset in reverse index order (-n_special .. -1).
    special_bytes = b"".join(reversed(special_hashes))
    cd_bytes = cd_header + ident_bytes + special_bytes + bytes(code_hashes)
    assert len(cd_bytes) == cd_len

    cdhash = hashlib.sha256(cd_bytes).hexdigest()[:40]

    sb_header_len = 12 + 3 * 8
    cd_off = sb_header_len
    req_off = cd_off + len(cd_bytes)
    cms_off = req_off + len(req_blob)
    sb_len = cms_off + len(cms_blob)

    sb_header = struct.pack(
        ">III",
        CSMAGIC_EMBEDDED_SIGNATURE,
        sb_len,
        3,
    ) + struct.pack(
        ">IIIIII",
        CSSLOT_CODEDIRECTORY, cd_off,
        CSSLOT_REQUIREMENTS, req_off,
        CSSLOT_SIGNATURESLOT, cms_off,
    )

    superblob = sb_header + cd_bytes + req_blob + cms_blob
    assert len(superblob) == sb_len
    return superblob, cdhash


def sign_macho_4k(
    raw_data: bytes,
    identifier: str,
    info_plist_bytes: bytes | None = None,
    code_resources_bytes: bytes | None = None,
    flags: int = CS_ADHOC,
) -> tuple[bytes, str]:
    """Ad-hoc sign a single 64-bit LE Mach-O binary with 4 KiB pages."""
    buf = strip_code_signature(bytearray(raw_data))
    info = parse_macho(buf)

    end_cmds = 32 + info["sizeofcmds"]
    if end_cmds + 16 > info["min_section_off"]:
        raise ValueError(
            f"Insufficient Mach-O header pad ({info['min_section_off'] - end_cmds} bytes free, need 16)"
        )

    cs_off = align_up(len(buf), 16)
    if cs_off > len(buf):
        buf.extend(b"\x00" * (cs_off - len(buf)))

    # SuperBlob size depends only on cs_off, identifier, and special slots, not cs_size.
    n_special = 3 if code_resources_bytes is not None else 2
    ident_len = len(identifier.encode("utf-8")) + 1
    n_code_slots = (cs_off + PAGE_SIZE - 1) // PAGE_SIZE
    cd_len = 88 + ident_len + (n_special + n_code_slots) * 32
    sb_len = (12 + 3 * 8) + cd_len + 12 + 8
    cs_size = align_up(sb_len + CMS_RESERVE_BYTES, 16)

    # Insert LC_CODE_SIGNATURE and update Mach-O header and __LINKEDIT before hashing pages.
    struct.pack_into("<IIII", buf, end_cmds, LC_CODE_SIGNATURE, 16, cs_off, cs_size)
    struct.pack_into("<II", buf, 16, info["ncmds"] + 1, info["sizeofcmds"] + 16)

    le = info["linkedit_seg"]
    le_filesize = (cs_off + cs_size) - le["fileoff"]
    le_vmsize = align_up(le_filesize, VM_PAGE_SIZE)
    struct.pack_into("<Q", buf, le["cmd_off"] + 32, le_vmsize)
    struct.pack_into("<Q", buf, le["cmd_off"] + 48, le_filesize)

    text_seg = info["text_seg"]
    exec_seg_flags = CS_EXECSEG_MAIN_BINARY if info["filetype"] == MH_EXECUTE else 0

    superblob, cdhash = build_superblob(
        macho_prefix=bytes(buf),
        code_limit=cs_off,
        identifier=identifier,
        exec_seg_base=text_seg["fileoff"],
        exec_seg_limit=text_seg["filesize"],
        exec_seg_flags=exec_seg_flags,
        flags=flags,
        info_plist_bytes=info_plist_bytes,
        code_resources_bytes=code_resources_bytes,
    )
    assert len(superblob) == sb_len

    sig_padded = superblob + b"\x00" * (cs_size - sb_len)
    return bytes(buf) + sig_padded, cdhash


def main() -> int:
    parser = argparse.ArgumentParser(description="Ad-hoc 4 KiB-page Mach-O LC_CODE_SIGNATURE signer")
    parser.add_argument("input_macho", type=Path, help="Input 64-bit LE Mach-O binary")
    parser.add_argument("--output", type=Path, default=None, help="Output path (defaults to in-place overwrite)")
    parser.add_argument("--identifier", required=True, help="CodeDirectory identifier string")
    parser.add_argument("--info-plist", type=Path, default=None, help="Path to Info.plist for special slot -1")
    parser.add_argument("--code-resources", type=Path, default=None, help="Path to CodeResources for special slot -3")
    parser.add_argument("--flags", type=lambda x: int(x, 0), default=CS_ADHOC, help="CodeDirectory flags (default: 0x2)")
    args = parser.parse_args()

    raw_data = args.input_macho.read_bytes()
    info_plist_bytes = args.info_plist.read_bytes() if args.info_plist is not None else None
    code_resources_bytes = args.code_resources.read_bytes() if args.code_resources is not None else None

    signed_data, cdhash = sign_macho_4k(
        raw_data=raw_data,
        identifier=args.identifier,
        info_plist_bytes=info_plist_bytes,
        code_resources_bytes=code_resources_bytes,
        flags=args.flags,
    )

    out_path = args.output if args.output is not None else args.input_macho
    out_path.parent.mkdir(parents=True, exist_ok=True)
    mode = args.input_macho.stat().st_mode
    tmp_path = out_path.with_name(f".{out_path.name}.tmp.{os.getpid()}")
    tmp_path.write_bytes(signed_data)
    os.chmod(tmp_path, mode)
    tmp_path.replace(out_path)

    print(f"CDHash: {cdhash}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
