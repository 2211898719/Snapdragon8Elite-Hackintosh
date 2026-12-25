#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Copyright (c) 2026 Leo Zhang.
"""Strict host-side checks of bounded IOAudio2 test captures; no tablet access."""
import argparse
import math
from pathlib import Path
import re
import sys


class InvalidCapture(ValueError):
    pass


def records(text, prefix):
    found = []
    for line in text.splitlines():
        if not line.startswith(prefix):
            continue
        pairs = re.findall(r"(?:^|\s)(\w+)=(\S*)", line[len(prefix):])
        record = dict(pairs)
        if len(record) != len(pairs):
            raise InvalidCapture(f"duplicate field in {prefix.strip()} record")
        found.append(record)
    return found


def one(text, prefix):
    found = records(text, prefix)
    if len(found) != 1:
        raise InvalidCapture(f"expected one {prefix.strip()} record, got {len(found)}")
    return found[0]


def success(text, tag):
    codes = re.findall(rf"^{re.escape(tag)}=(.*)$", text, re.M)
    if any(c in ("124", "137", "142") for c in codes) or re.search(
            r"Alarm clock|timed? out|TIMEOUT", text, re.I):
        raise InvalidCapture(f"TIMEOUT ({tag}); no numeric readback")
    if codes != ["0"]:
        raise InvalidCapture(f"incomplete/failed capture: {tag}={codes}")


def getter(text, wanted=None):
    success(text, "getter_rc")
    lines = text.strip().splitlines()
    # A numeric substring in stderr or a second answer can never be a value.
    if len(lines) != 2 or not re.fullmatch(r"(?:0|[1-9][0-9]?|100)", lines[0]) or lines[1] != "getter_rc=0":
        raise InvalidCapture("expected one whole-line integer 0..100 and getter_rc=0")
    value = int(lines[0])
    if wanted is not None and value != wanted:
        raise InvalidCapture(f"readback {value}, wanted {wanted}")
    return value


def number(record, key):
    s = record.get(key, "")
    if not re.fullmatch(r"[-+]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][-+]?[0-9]+)?", s):
        raise InvalidCapture(f"invalid {key}={s}")
    n = float(s)
    if not math.isfinite(n):
        raise InvalidCapture(f"nonfinite {key}={s}")
    return n


def require(record, **fields):
    for key, expected in fields.items():
        if record.get(key) != str(expected):
            raise InvalidCapture(f"{key}={record.get(key)}, expected {expected}")


def _validate_datasource(text, all_controls, is_input, require_datasource=False):
    want_scope = "0x696e7074(inpt)" if is_input else "0x6f757470(outp)"
    want_source = "0x696d6963(imic)" if is_input else "0x6973706b(ispk)"
    want_domain = "imic" if is_input else "ispk"
    dsrc_controls = [c for c in all_controls if c.get("class") == "0x64737263(dsrc)"]
    ds_records = records(text, "datasource_control ")
    dev_ds_records = records(text, "device_datasource ")
    if not (dsrc_controls or ds_records or dev_ds_records):
        if require_datasource:
            raise InvalidCapture(f"missing IOAudio2 DataSource ({want_domain}) control")
        return ""
    if len(dsrc_controls) != 1:
        raise InvalidCapture(f"expected one dsrc control, got {len(dsrc_controls)}")
    dsrc = dsrc_controls[0]
    require(dsrc, base="0x736c6374(slct)", scope_status=0, scope=want_scope,
            element_status=0, element=0, class_status=0, base_status=0)
    if ds_records:
        if len(ds_records) != 1:
            raise InvalidCapture(f"expected one datasource_control record, got {len(ds_records)}")
        require(ds_records[0], id=dsrc["id"], status=0, item=want_source,
                base="0x736c6374(slct)", scope=want_scope)
    if dev_ds_records:
        if len(dev_ds_records) != 1:
            raise InvalidCapture(f"expected one device_datasource record, got {len(dev_ds_records)}")
        dev_ds = dev_ds_records[0]
        require(dev_ds, direction="input" if is_input else "output", status=0,
                source=want_source, transport_status=0, transport="0x626c746e(bltn)")
        if is_input or "siri_suitability" in dev_ds:
            suit = dev_ds.get("siri_suitability", "")
            if not re.fullmatch(r"[0-9]+", suit):
                raise InvalidCapture(f"invalid siri_suitability={suit}")
            if is_input and int(suit) < 100:
                raise InvalidCapture(f"siriInputDevice Suitability {suit} < 100")
    return f" domain={want_domain}"


def probe(text, wanted=None, require_datasource=False):
    success(text, "probe_rc")
    out_recs = records(text, "default_output ")
    in_recs = records(text, "default_input ")
    if len(out_recs) + len(in_recs) != 1:
        raise InvalidCapture("expected exactly one default_output or default_input record")
    is_input = bool(in_recs)
    dev = in_recs[0] if is_input else out_recs[0]
    require(dev, status=0)
    selected = records(text, "selected_device ")
    if selected:
        if len(selected) != 1:
            raise InvalidCapture(f"expected one selected_device record, got {len(selected)}")
        require(selected[0], direction="input" if is_input else "output")
        if is_input:
            require(selected[0], exact_mic_uid=1)
        device_id = selected[0].get("device", "")
    else:
        device_id = dev.get("device", "")
    if not re.fullmatch(r"[1-9][0-9]*", dev.get("device", "")) or not re.fullmatch(r"[1-9][0-9]*", device_id):
        raise InvalidCapture("no default input" if is_input else "no default output")
    controls = one(text, "control_list_read ")
    require(controls, status=0)
    all_controls = records(text, "control ")
    if not all_controls or controls.get("count") != str(len(all_controls)):
        raise InvalidCapture("incomplete control list")
    ids = [c.get("id", "") for c in all_controls]
    if len(set(ids)) != len(ids) or not all(re.fullmatch(r"[1-9][0-9]*", cid) for cid in ids):
        raise InvalidCapture("control IDs must be unique positive integers")
    want_scope = "0x696e7074(inpt)" if is_input else "0x6f757470(outp)"
    level = [c for c in all_controls if c.get("class") == "0x766c6d65(vlme)"]
    if len(level) != 1:
        raise InvalidCapture("expected one main volume control")
    level = level[0]
    require(level, scope_status=0, scope=want_scope, element_status=0,
            element=0, class_status=0, base_status=0, scalar_status=0, db_status=0)
    db = number(level, "db")
    if not -36 <= db <= 0:
        raise InvalidCapture(f"dB outside advertised range: {db}")
    domain_suffix = _validate_datasource(text, all_controls, is_input, require_datasource=require_datasource)
    main = [c for c in records(text, "device_volume ") if c.get("element") == "0"]
    if len(main) != 1:
        raise InvalidCapture("missing main volm")
    main = main[0]
    vm = one(text, "virtual_main ")
    require(main, status=0, size=4)
    require(vm, status=0, size=4)
    scalars = [number(c, "scalar") for c in (level, main, vm)]
    if not all(0 <= n <= 1 for n in scalars) or max(scalars)-min(scalars) > 0.00001:
        raise InvalidCapture(f"incoherent scalar properties: {scalars}")
    if wanted is not None and any(abs(n-wanted/100) > 0.00001 for n in scalars):
        raise InvalidCapture(f"scalars {scalars}, wanted {wanted}%")
    return f"device={device_id} controls=" + ",".join(sorted(ids)) + domain_suffix


def identity(text, require_datasource=False):
    ids = probe(text, require_datasource=require_datasource)
    before = one(text, "pid_before ")
    after = one(text, "pid_after ")
    require(before, rc=0)
    require(after, rc=0)
    if not re.fullmatch(r"[1-9][0-9]*", before.get("pid", "")) or before["pid"] != after.get("pid"):
        raise InvalidCapture("coreaudiod PID absent/changing within snapshot")
    return ids + f" pid={before['pid']}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("getter", "probe", "identity", "stable"))
    parser.add_argument("files", type=Path, nargs="+")
    parser.add_argument("--wanted", type=int)
    parser.add_argument("--require-datasource", action="store_true",
                        help="require IOAudio2 DataSource (imic/ispk) and Siri Suitability >= 100 on input")
    args = parser.parse_args()
    try:
        texts = [p.read_text() for p in args.files]
        if args.kind == "stable":
            identities = [identity(t, require_datasource=args.require_datasource) for t in texts]
            if len(identities) < 2 or len(set(identities)) != 1:
                raise InvalidCapture(f"unstable identities: {identities}")
            print("stable " + identities[0])
        elif len(texts) != 1:
            raise InvalidCapture("expected one capture file")
        elif args.kind == "getter":
            print(getter(texts[0], args.wanted))
        elif args.kind == "probe":
            print("finite coherent level/volm/vmvc; " +
                  probe(texts[0], args.wanted, require_datasource=args.require_datasource))
        else:
            print(identity(texts[0], require_datasource=args.require_datasource))
    except (ValueError, OSError, KeyError) as error:
        print(str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
