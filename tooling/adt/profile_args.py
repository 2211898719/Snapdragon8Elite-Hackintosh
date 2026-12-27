# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Load a public boot profile and merge caller overrides by boot-argument name."""
from pathlib import Path
import re

try:
    import tomllib
except ModuleNotFoundError:
    try:
        import tomli as tomllib
    except ModuleNotFoundError:
        from pip._vendor import tomli as tomllib

MANAGED = {"piano-boot-args", "sheng-smp"}
FORBIDDEN = re.compile(r"^(?:piano-reset-after|droidvm-disable-jobs|data-store-lba)(?:=|$)")

def load_profile(path, environ=None):
    environ = environ or {}
    data = tomllib.loads(Path(path).read_text())
    # A tier-specific profile is opt-in. Generic profiles have no such keys.
    for field in ("ram_gb", "storage_gb"):
        if field in data:
            variable = "PIANO_" + field.upper()
            tier = data[field]
            if type(tier) is not int or tier <= 0 or environ.get(variable) != str(tier):
                raise ValueError(f"{path}: this profile requires {variable}={tier}")
    args = data.get("args", [])
    if not isinstance(args, list) or any(not isinstance(x, str) or not x for x in args):
        raise ValueError(f"{path}: args must be an array of nonempty strings")
    if data.get("refresh_hz") != 120 or "piano-dpu-modes=120" not in args:
        raise ValueError(f"{path}: only a 120 Hz profile is accepted")
    if any(FORBIDDEN.match(x) for x in args):
        raise ValueError(f"{path}: contains a forbidden or machine-specific argument")
    if sum(x.startswith("data-persist=") for x in args) > 1:
        raise ValueError(f"{path}: data-persist may appear once")
    if not any(x.startswith("data-persist=") for x in args):
        args.append("data-persist=2")
    if any(x.startswith("data-store-lba=") for x in args):
        raise ValueError(f"{path}: data-store-lba must come from the build environment")
    # The LBA is the persistent Data store's window: required only when the image actually
    # opens one -- a macos root (the profile's own, not overridden by PIANO_EXTRA_ARGS) with a
    # persistent data-persist. PIANO_DATA_PERSIST=0 is a volatile RAM test that opens no store,
    # so it neither demands the LBA nor gets a data-store-lba= token (docs/data-store.md).
    has_macos_root = any(x.startswith("native-ufs-root-part=macos") for x in args)
    for token in (environ.get("PIANO_EXTRA_ARGS") or "").split():
        if token.startswith("native-ufs-root-part="):
            has_macos_root = token.split("=", 1)[1] == "macos"
    volatile = (environ.get("PIANO_DATA_PERSIST") or "").strip() == "0"
    if has_macos_root and not volatile:
        lba = environ.get("PIANO_DATA_STORE_LBA", "").strip()
        if not lba.isdigit() or int(lba) <= 0:
            raise ValueError("PIANO_DATA_STORE_LBA must supply this device and seed’s Data store window start LBA "
                             "(the macos partition end minus the reserve blocks and the store blocks)")
        args.append(f"data-store-lba={lba}")
    country = environ.get("PIANO_WIFI_COUNTRY", "").strip()
    if country:
        if not re.fullmatch(r"[A-Z]{2}", country):
            raise ValueError("PIANO_WIFI_COUNTRY must be two uppercase ASCII letters")
        args.append(f"piano-wifi-country={country}")
    debug = environ.get("PIANO_DEBUG_FLAGS", "").split()
    if any(not re.fullmatch(r"debug=[A-Za-z0-9x]+", x) for x in debug):
        raise ValueError("PIANO_DEBUG_FLAGS must contain only debug= hexadecimal-style tokens")
    args.extend(debug)
    return args

def merge_args(*groups):
    """Keep one token per key, with the rightmost group's value taking precedence."""
    result, positions = [], {}
    for group in groups:
        for token in group:
            key = token.split("=", 1)[0]
            if key in MANAGED:
                continue
            if key in positions:
                result[positions[key]] = token
            else:
                positions[key] = len(result)
                result.append(token)
    return result
