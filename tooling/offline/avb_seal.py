#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Pure-Python AVB 2.0 signer/verifier for Xiaomi Pad 8 Pro (piano) Stage 0 combined ``boot_a``.

Produces standard ``AVB0`` + ``AvbHashDescriptor`` + ``AvbPropertyDescriptor`` + ``AVBf`` footer images
using ``SHA256_RSA4096`` (algorithm 2) with the exact ``rollback_index`` and properties from the tablet's
stock ``boot_a`` image, so ``tooling/switch/pack-selector.py --check-signed`` passes without needing an
external ``avbtool`` binary or remote signing server.

Requires Python ``cryptography`` only when generating keys or signing; inspection and verification use stdlib only.
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import secrets
import struct

DEVICE = Path(__file__).resolve().parents[2]
_ps_spec = importlib.util.spec_from_file_location("pack_selector", DEVICE / "tooling/switch/pack-selector.py")
pack_selector = importlib.util.module_from_spec(_ps_spec)
_ps_spec.loader.exec_module(pack_selector)

AVB_MAGIC = b"AVB0"
AVB_FOOTER_MAGIC = b"AVBf"
AVB_ALG_SHA256_RSA4096 = 2
AVB_HEADER_SIZE = 256
AVB_RSA4096_BYTES = 512
AVB_SHA256_BYTES = 32
AVB_BLOCK_ALIGN = 64
AVB_DESC_ALIGN = 8
PAGE = 4096
BOOT_PARTITION_BYTES = pack_selector.BOOT_PARTITION


def _align(n: int, step: int) -> int:
    return ((n + step - 1) // step) * step


def _avb_encode_rsa4096_pubkey(public_key) -> bytes:
    """Encode an RSA-4096 public key into libavb's ``AvbRSAPublicKeyHeader`` format."""
    numbers = public_key.public_numbers()
    n = numbers.n
    if n.bit_length() != 4096:
        raise ValueError(f"AVB SHA256_RSA4096 requires a 4096-bit RSA key (got {n.bit_length()} bits)")
    b = 1 << 32
    n0inv = (-pow(n, -1, b)) % b
    rr = pow(1 << 4096, 2, n)
    return (
        struct.pack(">II", 4096, n0inv)
        + n.to_bytes(AVB_RSA4096_BYTES, "big")
        + rr.to_bytes(AVB_RSA4096_BYTES, "big")
    )


def generate_rsa4096_key(out_path: Path | None = None):
    """Generate a local RSA-4096 private key (optional 0600 PEM save). Never bundle or commit keys."""
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import rsa

    key = rsa.generate_private_key(public_exponent=65537, key_size=4096)
    if out_path is not None:
        out_path = Path(out_path)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        pem = key.private_bytes(
            encoding=serialization.Encoding.PEM,
            format=serialization.PrivateFormat.PKCS8,
            encryption_algorithm=serialization.NoEncryption(),
        )
        out_path.write_bytes(pem)
        try:
            os.chmod(out_path, 0o600)
        except OSError:
            pass
    return key


def load_rsa4096_key(key_path: Path):
    """Load an unencrypted PEM RSA-4096 private key."""
    from cryptography.hazmat.primitives import serialization

    return serialization.load_pem_private_key(Path(key_path).read_bytes(), password=None)


def _hash_descriptor(image_data: bytes, partition_name: str, salt: bytes) -> bytes:
    name_b = partition_name.encode("utf-8")
    digest = hashlib.sha256(salt + image_data).digest()
    body = (
        struct.pack(">Q32sIIII60x", len(image_data), b"sha256", len(name_b), len(salt), len(digest), 0)
        + name_b
        + salt
        + digest
    )
    padded = body + bytes((-len(body)) % AVB_DESC_ALIGN)
    return struct.pack(">QQ", 2, len(padded)) + padded


def _property_descriptor(key: str, value: str) -> bytes:
    kb = key.encode("utf-8")
    vb = value.encode("utf-8")
    if not kb or b"\x00" in kb or b"\x00" in vb:
        raise ValueError(f"invalid AVB property descriptor key={key!r}")
    body = struct.pack(">QQ", len(kb), len(vb)) + kb + b"\x00" + vb + b"\x00"
    padded = body + bytes((-len(body)) % AVB_DESC_ALIGN)
    return struct.pack(">QQ", 0, len(padded)) + padded


def seal_boot_image(
    unsigned_image: bytes,
    *,
    partition_name: str = "boot",
    partition_size: int = BOOT_PARTITION_BYTES,
    rollback_index: int,
    props: dict[str, str],
    private_key=None,
    key_path: Path | None = None,
    salt: bytes | None = None,
    release_string: str = "piano-offline-avb 1.0",
) -> bytes:
    """Append an AVB 2.0 SHA256_RSA4096 vbmeta + footer to an unsigned boot image and pad to ``partition_size``."""
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import padding

    if rollback_index <= 0:
        raise ValueError("rollback_index must be positive (copy it from stock boot_a)")
    if not props:
        raise ValueError("stock AVB properties dict must not be empty")
    if private_key is None:
        if key_path is not None:
            private_key = load_rsa4096_key(key_path)
        else:
            private_key = generate_rsa4096_key()

    salt = secrets.token_bytes(32) if salt is None else bytes(salt)
    orig_size = len(unsigned_image)

    descs = bytearray()
    descs += _hash_descriptor(unsigned_image, partition_name, salt)
    for k, v in sorted(props.items()):
        descs += _property_descriptor(k, v)
    descs_bytes = bytes(descs)

    pubkey_bytes = _avb_encode_rsa4096_pubkey(private_key.public_key())
    auth_raw_size = AVB_SHA256_BYTES + AVB_RSA4096_BYTES
    auth_block_size = _align(auth_raw_size, AVB_BLOCK_ALIGN)

    aux_raw = descs_bytes + pubkey_bytes
    aux_block_size = _align(len(aux_raw), AVB_BLOCK_ALIGN)
    aux_block = aux_raw + bytes(aux_block_size - len(aux_raw))

    vbmeta_size = AVB_HEADER_SIZE + auth_block_size + aux_block_size
    vbmeta_offset = _align(orig_size, PAGE)
    if vbmeta_offset + vbmeta_size + 64 > partition_size:
        raise ValueError(
            f"signed boot image ({vbmeta_offset + vbmeta_size + 64} B) exceeds partition size ({partition_size} B)"
        )

    rel_bytes = release_string.encode("ascii", "replace")[:47].ljust(48, b"\x00")
    header = struct.pack(
        ">4sIIQQIQQQQQQQQQQQII48s80x",
        AVB_MAGIC,
        1,
        0,
        auth_block_size,
        aux_block_size,
        AVB_ALG_SHA256_RSA4096,
        0,  # hash_offset
        AVB_SHA256_BYTES,  # hash_size
        AVB_SHA256_BYTES,  # signature_offset
        AVB_RSA4096_BYTES,  # signature_size
        len(descs_bytes),  # public_key_offset
        len(pubkey_bytes),  # public_key_size
        0,  # public_key_metadata_offset
        0,  # public_key_metadata_size
        0,  # descriptors_offset
        len(descs_bytes),  # descriptors_size
        rollback_index,
        0,  # flags
        0,  # rollback_index_location
        rel_bytes,
    )
    assert len(header) == AVB_HEADER_SIZE

    digest = hashlib.sha256(header + aux_block).digest()
    signature = private_key.sign(header + aux_block, padding.PKCS1v15(), hashes.SHA256())
    assert len(signature) == AVB_RSA4096_BYTES

    auth_block = digest + signature + bytes(auth_block_size - auth_raw_size)
    vbmeta = header + auth_block + aux_block

    footer = struct.pack(
        ">4sIIQQQ28x",
        AVB_FOOTER_MAGIC,
        1,
        0,
        orig_size,
        vbmeta_offset,
        len(vbmeta),
    )
    assert len(footer) == 64

    out = bytearray(partition_size)
    out[:orig_size] = unsigned_image
    out[vbmeta_offset : vbmeta_offset + len(vbmeta)] = vbmeta
    out[partition_size - 64 :] = footer
    return bytes(out)


def pack_and_seal_selector_boot(
    stock_android_boot: bytes,
    selector_bin: bytes,
    uefi_boot_image: bytes,
    *,
    private_key=None,
    key_path: Path | None = None,
    salt: bytes | None = None,
) -> tuple[bytes, dict]:
    """Combine stock Android boot_a + Stage 0 selector + UEFI payload and AVB-seal with stock metadata."""
    avb = pack_selector.stock_avb(stock_android_boot)
    android_boot = pack_selector.read_boot(stock_android_boot[: avb["original_size"]])
    uefi_avb = pack_selector.avb_info(uefi_boot_image)
    uefi_boot = pack_selector.read_boot(uefi_boot_image[: uefi_avb["original_size"]] if uefi_avb else uefi_boot_image)
    if uefi_boot["ramdisk"]:
        raise ValueError("UEFI payload image must not carry a ramdisk")

    combined_kernel, lay = pack_selector.wrap(
        android_boot["kernel"],
        selector_bin,
        uefi_boot["kernel"],
        len(android_boot["ramdisk"]),
    )
    unsigned = pack_selector.write_boot(android_boot, combined_kernel)
    signed = seal_boot_image(
        unsigned,
        partition_name=avb["partition_name"],
        partition_size=avb["partition_size"],
        rollback_index=avb["rollback_index"],
        props=avb["props"],
        private_key=private_key,
        key_path=key_path,
        salt=salt,
    )
    meta = dict(
        lay,
        unsigned_sha256=hashlib.sha256(unsigned).hexdigest(),
        signed_sha256=hashlib.sha256(signed).hexdigest(),
        avb={k: avb[k] for k in ("partition_name", "partition_size", "rollback_index", "props")},
    )
    return signed, meta


def verify_signed_selector_boot(signed_bytes: bytes, stock_android_boot: bytes) -> tuple[bool, list[str]]:
    """Verify signed Stage 0 boot_a metadata, selector tag, and AVB footer match stock Android boot_a."""
    oi = pack_selector.stock_avb(stock_android_boot)
    si = pack_selector.avb_info(signed_bytes)
    errs: list[str] = []
    if not si:
        return False, ["no AVB footer"]
    for k in ("partition_name", "partition_size", "rollback_index", "props"):
        if si[k] != oi[k]:
            errs.append(f"{k}: {si[k]} != stock {oi[k]}")
    if si["algorithm"] != AVB_ALG_SHA256_RSA4096:
        errs.append(f"algorithm {si['algorithm']} != SHA256_RSA4096")
    body = pack_selector.read_boot(signed_bytes[: si["original_size"]])["kernel"]
    m = body.find(pack_selector.META_MAGIC)
    if m < 0 or body[m + 80 : m + 96] != pack_selector.SEL_TAG:
        errs.append("no selector tag in signed image kernel")
    return not errs, errs
