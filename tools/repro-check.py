#!/usr/bin/env python3
"""repro-check.py — read-only drift check for docs/reproducible-build/inventory.json.

Compares every hash-bearing, checkable inventory item against the live
files on the MacBook (local hashlib) and on Debian (ssh `sha256sum`,
read-only), and reports:
  * registered items whose hash does not match (drift),
  * registered items whose file is missing,
  * files present in watched directories but not registered in the
    inventory (unregistered state).

Exit 0 = consistent, 1 = drift or error. Never writes anything, never
builds, never touches the tablet. SSH is read-only (`sha256sum`, `ls`
only) and per-file, so it is safe to run while another agent builds on
Debian.

Usage:
    python3 tools/repro-check.py [--inventory docs/reproducible-build/inventory.json]
                                 [--local-root .]
                                 [--debian-host piano-debian] [--debian-user piano]
                                 [--debian-root ~/piano-macos-build/Snapdragon8Elite-Hackintosh]
                                 [--skip-debian] [--skip-local] [--quiet]

Examples:
    python3 tools/repro-check.py --local-root /Volumes/project/piano-macos
    python3 tools/repro-check.py --skip-debian        # MacBook only
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

SSH_TIMEOUT = 30


def sha256_local(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def ssh_sha256(host, user, remote_path, timeout=SSH_TIMEOUT):
    """Return sha256 hex of a remote file, or None if missing/unreadable."""
    cmd = ["ssh", "-o", "BatchMode=yes", "-o", f"ConnectTimeout=15",
           f"{user}@{host}", f"sha256sum -- {remote_path}"]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    except (subprocess.TimeoutExpired, OSError) as e:
        raise RuntimeError(f"ssh {user}@{host} failed: {e}")
    if r.returncode != 0:
        return None
    return r.stdout.split()[0].lower()


def ssh_list(host, user, remote_path, timeout=SSH_TIMEOUT):
    cmd = ["ssh", "-o", "BatchMode=yes", "-o", f"ConnectTimeout=15",
           f"{user}@{host}", f"ls -1 -- {remote_path}"]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if r.returncode != 0:
        return []
    return [ln.strip() for ln in r.stdout.splitlines() if ln.strip()]


def resolve(debian_root, path):
    if path.startswith("~") or path.startswith("/"):
        return path
    return f"{debian_root.rstrip('/')}/{path}"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--inventory", default="docs/reproducible-build/inventory.json")
    ap.add_argument("--local-root", default=".")
    ap.add_argument("--debian-host", default="piano-debian")
    ap.add_argument("--debian-user", default="piano")
    ap.add_argument("--debian-root", default="~/piano-macos-build/Snapdragon8Elite-Hackintosh")
    ap.add_argument("--skip-debian", action="store_true")
    ap.add_argument("--public", action="store_true", help="verify only public source hashes without SSH")
    ap.add_argument("--skip-local", action="store_true")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    doc = json.loads(Path(args.inventory).read_text())
    problems = []

    if args.public:
        root = Path(args.local_root).resolve()
        records = doc.get('oss_audit_source_changes', [])
        if not records or args.skip_local:
            ap.error('--public requires local checks and a public source inventory')
        paths = set()
        for item in records:
            rel = Path(item['path'])
            path = root / rel
            if rel.is_absolute() or '..' in rel.parts or rel in paths or item.get('class') != 'A':
                problems.append(f'INVALID public source path: {rel}')
                continue
            paths.add(rel)
            if not path.is_file() or path.is_symlink() or sha256_local(path) != item['new_sha256']:
                problems.append(f'MISMATCH or missing public source: {rel}')
        for issue in problems:
            print(issue)
        if not problems:
            print(f'repro-check: {len(records)} public source hashes match')
        return bool(problems)

    def check_one(item_id, expected, root_kind, local_path=None, debian_path=None):
        if root_kind == "local":
            if args.skip_local:
                return
            p = Path(args.local_root) / local_path
            if not p.is_file():
                problems.append(f"MISSING  {item_id}: {p}")
                return
            got = sha256_local(p)
        elif root_kind == "debian":
            if args.skip_debian:
                return
            remote = resolve(args.debian_root, debian_path)
            got = ssh_sha256(args.debian_host, args.debian_user, remote)
            if got is None:
                problems.append(f"MISSING  {item_id}: {args.debian_user}@{args.debian_host}:{remote}")
                return
        else:
            return
        if expected and got != expected.lower():
            problems.append(f"MISMATCH {item_id}: expected {expected[:16]}…, got {got[:16]}… ({root_kind})")
        elif not args.quiet:
            print(f"OK       {item_id} ({root_kind}) {got[:16]}…")

    for item in doc.get("items", []):
        kind = item.get("check", "manual")
        if kind == "debian" and "descriptor_hashes" in item:
            for name, expected in item["descriptor_hashes"].items():
                check_one(f"{item['id']}.{name}", expected, "debian",
                          debian_path=item["debian_paths"][name])
            continue
        if item.get("sha256") and kind in ("local", "debian"):
            check_one(item["id"], item["sha256"], kind,
                      local_path=item.get("local_path"),
                      debian_path=item.get("debian_path"))

    # Unregistered detection: files in watched dirs not named in the inventory.
    known = set()
    for item in doc.get("items", []):
        for key in ("local_path", "debian_path"):
            if item.get(key):
                known.add(Path(item[key]).name)
        for name in item.get("descriptor_hashes", {}):
            known.add(f"{name}.json")
    for wd in doc.get("watch_dirs", []):
        if wd["root"] == "local" and args.skip_local:
            continue
        if wd["root"] == "debian" and args.skip_debian:
            continue
        if wd["root"] == "local":
            d = Path(args.local_root) / wd["path"]
            names = [p.name for p in d.glob(wd["glob"])] if d.is_dir() else []
        else:
            remote = resolve(args.debian_root, wd["path"])
            names = [n for n in ssh_list(args.debian_host, args.debian_user, remote)
                     if Path(n).match(wd["glob"])]
        for n in sorted(set(names) - known):
            problems.append(f"UNREGISTERED {wd['root']}:{wd['path']}/{n} — not in inventory")

    if problems:
        print("\nDRIFT DETECTED:")
        for p in problems:
            print(" ", p)
        return 1
    print("repro-check: consistent (all checked items match, no unregistered files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
