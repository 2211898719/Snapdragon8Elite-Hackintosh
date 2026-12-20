#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The per-machine Apple Silicon V3 ('NVV3') NVRAM proxy bank for make-piano-adt.py's identity injection.

IONVRAMV3Handler's image is a 24-byte store header, then variable entries packed contiguously from
offset 24 — each a 36-byte header (startId 0x55AA, state VAR_ADDED 0x7F, name size including the NUL,
value size, the 16-byte RFC 4122 GUID, the IEEE CRC-32 of the value), the NUL-terminated name, the raw
value — then 0xFF fill to the end of the 64 KiB bank. This is the layout verified on Debian against
IONVRAMV3Handler.cpp:31-76 and DarwinBundle.c; docs/apple-ecosystem/platform-identity/
piano_identity_gen.py::v3_pack_identity is the reference packer and build() below is byte-identical to
it for the two variables this repo carries (MLB first, then ROM, under the EFI global GUID).

The ADT injection (make-piano-adt.py --machine-env) pairs the bank with /chosen/nvram-bank-size =
len(bank), /chosen/nvram-proxy-data = bank and /chosen/nvram-raw = <u32 0> — the last one is required:
without it IONVRAMV3Handler creation fails and XNU panics (docs/apple-ecosystem/platform-identity/
PLATFORM-IDENTITY-DESIGN.md §1.2). XNU's unserializeVariables() publishes each entry as
"<GUID>:<name>", so the EFI GUID plus the bare names MLB/ROM are what identityservicesd and akd read.

    nvv3.py BANK      parse, CRC-verify and summarise a bank (names and sizes only; never the values)
"""
import struct
import sys
import uuid
import zlib
from pathlib import Path

SIGNATURE = 0x4E565633            # 'NVV3': the little-endian u32 reads b'3VVN' in the bank
VERSION = 1
STORE_HDR_BYTES = 24
VAR_HDR_BYTES = 36
VAR_DATA = 0x55AA                 # startId of a variable entry
VAR_ADDED = 0x7F                  # state of a variable entry
BANK_SIZE = 0x10000               # 64 KiB, the size /chosen/nvram-bank-size must carry
SYSTEM_SIZE = 0x4000              # the system region's capacity; the rest is the common region
EFI_GLOBAL_GUID = uuid.UUID('4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14')


class Nvv3Error(ValueError):
    """Raised when a bank or a variable entry fails a structural or CRC-32 check."""


def crc32_ieee(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def empty(bank_size=BANK_SIZE, system_size=SYSTEM_SIZE):
    """A fresh 0xFF-filled bank with its store header (generation 1, version 1, no variables)."""
    if bank_size < STORE_HDR_BYTES or system_size > bank_size:
        raise Nvv3Error(f'invalid bank geometry: {bank_size} with system {system_size}')
    buf = bytearray(b'\xff' * bank_size)
    struct.pack_into('<IIIBBBBII', buf, 0, SIGNATURE, bank_size, 1, 0, 0, VERSION, 0,
                     system_size, bank_size - system_size)
    return bytes(buf)


def _used_end(image):
    """The offset the next variable starts at: past every well-formed entry, at the first 0xFF."""
    off = STORE_HDR_BYTES
    size = len(image)
    while off < size and image[off] != 0xFF:
        if size - off < VAR_HDR_BYTES:
            raise Nvv3Error(f'truncated variable header at {off}')
        _, _, _, _, nsz, dsz, _, _ = struct.unpack_from('<HBBIII16sI', image, off)
        if nsz < 2 or off + VAR_HDR_BYTES + nsz + dsz > size:
            raise Nvv3Error(f'invalid variable lengths at {off}')
        off += VAR_HDR_BYTES + nsz + dsz
    return off


def append_var(image, name, value):
    """Append one variable (bare name, EFI global GUID) after the existing entries; the tail stays 0xFF."""
    name_bytes = name.encode('utf-8') + b'\x00'
    if not name or '\x00' in name or '=' in name:
        raise Nvv3Error(f'invalid variable name {name!r}')
    if not isinstance(value, (bytes, bytearray)):
        raise Nvv3Error(f'{name}: value must be bytes')
    buf = bytearray(image)
    off = _used_end(bytes(image))
    need = VAR_HDR_BYTES + len(name_bytes) + len(value)
    if off + need > len(buf):
        raise Nvv3Error('V3 NVRAM bank out of space')
    struct.pack_into('<HBBIII16sI', buf, off, VAR_DATA, VAR_ADDED, 0, 0,
                     len(name_bytes), len(value), EFI_GLOBAL_GUID.bytes, crc32_ieee(value))
    start = off + VAR_HDR_BYTES
    buf[start:start + len(name_bytes)] = name_bytes
    buf[start + len(name_bytes):start + len(name_bytes) + len(value)] = value
    buf[off + need:] = b'\xff' * (len(buf) - off - need)
    return bytes(buf)


def build(mlb=None, rom=None):
    """The bank for a machine's identity: MLB (str) first, then ROM (6 bytes), each only when given.

    Byte-identical to piano_identity_gen.v3_pack_identity()'s two variables; the token formats are
    validated by the caller (make-piano-adt.py), not here.
    """
    bank = empty()
    if mlb is not None:
        if not isinstance(mlb, str):
            raise Nvv3Error('MLB must be a str')
        bank = append_var(bank, 'MLB', mlb.encode('ascii'))
    if rom is not None:
        if not isinstance(rom, (bytes, bytearray)) or len(rom) != 6:
            raise Nvv3Error('ROM must be 6 bytes')
        bank = append_var(bank, 'ROM', bytes(rom))
    return bank


def parse(image):
    """Validate a bank header-to-tail and return its header fields and entries (values included).

    Every check mirrors piano_identity_gen.v3_parse_vars: signature, version, size, region capacities,
    entry headers, name rules and the per-value CRC-32; the free tail must be pure 0xFF.
    """
    image = bytes(image)
    if len(image) < STORE_HDR_BYTES:
        raise Nvv3Error('V3 NVRAM image truncated')
    sig, size, generation, _state, _flags, version, _res, system_cap, common_raw = \
        struct.unpack_from('<IIIBBBBII', image, 0)
    if sig != SIGNATURE or version != VERSION or size != len(image):
        raise Nvv3Error(f'invalid store header (sig=0x{sig:08x}, version={version}, size={size} vs {len(image)})')
    if common_raw < STORE_HDR_BYTES or system_cap > size or system_cap + common_raw != size:
        raise Nvv3Error('invalid system/common capacities')
    entries = []
    off = STORE_HDR_BYTES
    while off < size:
        if image[off] == 0xFF:
            if any(b != 0xFF for b in image[off:]):
                raise Nvv3Error(f'non-0xFF byte in the free tail at {off}')
            break
        if size - off < VAR_HDR_BYTES:
            raise Nvv3Error(f'truncated variable header at {off}')
        start_id, state, _vres, _attrs, nsz, dsz, guid_b, crc = struct.unpack_from('<HBBIII16sI', image, off)
        if start_id != VAR_DATA or state != VAR_ADDED:
            raise Nvv3Error(f'invalid variable header at {off} (startId=0x{start_id:04x}, state=0x{state:02x})')
        if nsz < 2 or off + VAR_HDR_BYTES + nsz + dsz > size:
            raise Nvv3Error(f'invalid variable lengths at {off}')
        name_off = off + VAR_HDR_BYTES
        name_raw = image[name_off:name_off + nsz]
        if name_raw[-1] != 0 or b'\x00' in name_raw[:-1] or b'=' in name_raw[:-1]:
            raise Nvv3Error(f'malformed variable name at {off}')
        value = image[name_off + nsz:name_off + nsz + dsz]
        if crc32_ieee(value) != crc:
            raise Nvv3Error(f'CRC-32 mismatch on {name_raw[:-1].decode("utf-8", "replace")!r}')
        entries.append({'guid': str(uuid.UUID(bytes=guid_b)).upper(),
                        'name': name_raw[:-1].decode('utf-8', 'strict'),
                        'value': value, 'offset': off, 'length': VAR_HDR_BYTES + nsz + dsz})
        off += VAR_HDR_BYTES + nsz + dsz
    return {'size': size, 'generation': generation, 'system_cap': system_cap,
            'common_cap': common_raw - STORE_HDR_BYTES, 'entries': entries, 'used_end': off}


def variables(image):
    """{(GUID, name): value} for every entry of a verified bank."""
    return {(e['guid'], e['name']): e['value'] for e in parse(image)['entries']}


def main(argv):
    if len(argv) != 2:
        sys.exit(__doc__)
    try:
        info = parse(Path(argv[1]).read_bytes())
    except (OSError, Nvv3Error) as error:
        sys.exit(str(error))
    names = ', '.join(f'{e["guid"]}:{e["name"]} ({len(e["value"])} B, CRC ok)' for e in info['entries']) or 'empty'
    print(f'{argv[1]}: NVV3 {info["size"]} B, {len(info["entries"])} variable(s): {names}')


if __name__ == '__main__':
    main(sys.argv)
