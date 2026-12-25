#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Per-install macOS administrator account, auto-login, and region provisioning for Xiaomi Pad 8 Pro (piano).

Adapted from yzddmr6/onepluspad-2pro-macos image/seed_settings.py (BSD-2-Clause-Patent), tuned for piano:
- Keeps ``;DisabledTags;SecureToken`` in ``authentication_authority`` so ``ODRecordChangePassword`` works cleanly
  alongside ``KeyStoreStandIn`` (matches ``tooling/userland/make-k273-data-seed-linux.sh``).
- Preserves piano's cover-keyboard ANSI type mapping (``20555-6900-0``, ``20565-6900-0``, ``4178-6900-0`` = 40).
- Keeps ecosystem daemons enabled in ``disabled.plist`` (never disables ``fairplayd``, ``identityservicesd``,
  ``bluetoothd``, ``sharingd``, or ``fskitd``).
- Supports interactive CLI prompting, TOML/JSON recipe files, and direct application to a mounted APFS Data seed
  (either on a Linux build host or inside the on-tablet RAM installer).
"""
from __future__ import annotations

import argparse
import datetime
import getpass
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import sys
import uuid

try:
    import tomllib
except ModuleNotFoundError:
    try:
        import tomli as tomllib
    except ModuleNotFoundError:
        from pip._vendor import tomli as tomllib

LOGIN_PLIST = "Library/Preferences/com.apple.loginwindow.plist"
DISABLED_DIR = "private/var/db/com.apple.xpc.launchd"
DISABLED_PLIST = f"{DISABLED_DIR}/disabled.plist"
USERS_DIR = "private/var/db/dslocal/nodes/Default/users"
GROUPS_DIR = "private/var/db/dslocal/nodes/Default/groups"
STAFF_PLIST = f"{GROUPS_DIR}/staff.plist"
ADMIN_PLIST = f"{GROUPS_DIR}/admin.plist"
SETUP_MANAGED_PLIST = "Library/Managed Preferences/com.apple.SetupAssistant.managed.plist"
GLOBAL_PLIST = "Library/Preferences/.GlobalPreferences.plist"
HITOOLBOX_PLIST = "Library/Preferences/com.apple.HIToolbox.plist"
KEYBOARDTYPE_PLIST = "Library/Preferences/com.apple.keyboardtype.plist"
SOFTWARE_UPDATE_PLIST = "Library/Preferences/com.apple.SoftwareUpdate.plist"
USER_TEMPLATE_DIR = "Library/User Template"
WALLPAPER_INDEX = "Library/Application Support/com.apple.wallpaper/Store/Index.plist"

SKIP_PANES = (
    "Accessibility AdditionalPrivacySettings Appearance AppleID AppStore Biometric Diagnostics "
    "DisplayTone EnableLockdownMode FileVault iCloudDiagnostics iCloudStorage Intelligence Location "
    "OSShowcase Privacy Restore Safety ScreenTime Siri SoftwareUpdate TermsOfAddress TextSize TOS "
    "TouchIDPrompt UnlockWithWatch Wallpaper Welcome"
).split()

# Mirrors tooling/userland/make-k273-data-seed-linux.sh Class-A crash-looping disables.
# Ecosystem daemons (fairplayd, identityservicesd, bluetoothd, sharingd, fskitd) stay enabled.
SYSTEM_DISABLED_JOBS = (
    "com.apple.watchdogd",
    "com.apple.mobileactivationd",
    "com.apple.security.xprotectd",
    "com.apple.PerfPowerServices",
    "com.apple.AppSSODaemon",
    "com.apple.security.cryptexd",
)
USER_DISABLED_JOBS = (
    "com.apple.passd",
    "com.apple.routined",
)
ECOSYSTEM_PROTECTED_JOBS = frozenset((
    "com.apple.fairplayd",
    "com.apple.identityservicesd",
    "com.apple.bluetoothd",
    "com.apple.sharingd",
    "com.apple.filesystems.fskitd",
))

PIANO_KEYBOARD_TYPES = {
    "20555-6900-0": 40,
    "20565-6900-0": 40,
    "4178-6900-0": 40,
}

REGIONS = {
    "zh_CN": ("zh-Hans", "zh_CN", "Asia/Shanghai"),
    "zh_TW": ("zh-Hant", "zh_TW", "Asia/Taipei"),
    "en_US": ("en", "en_US", "America/New_York"),
    "en_GB": ("en", "en_GB", "Europe/London"),
    "ja_JP": ("ja", "ja_JP", "Asia/Tokyo"),
    "ko_KR": ("ko", "ko_KR", "Asia/Seoul"),
}
DEFAULT_REGION = "zh_CN"
DEFAULT_LANGUAGE = "zh-Hans"
LOCALES = {"zh-Hans": "zh_CN", "zh-Hant": "zh_TW", "en": "en_US", "ja": "ja_JP", "ko": "ko_KR"}
LEGACY_TEMPLATES = {
    "en": "English",
    "ja": "Japanese",
    "fr": "French",
    "de": "German",
    "es": "Spanish",
    "it": "Italian",
    "nl": "Dutch",
}
INPUT_MODES = {
    "zh-Hans": ("com.apple.inputmethod.SCIM", "com.apple.inputmethod.SCIM.ITABC"),
}
TIME_ZONES = {
    "CN": "Asia/Shanghai",
    "TW": "Asia/Taipei",
    "US": "America/New_York",
    "GB": "Europe/London",
    "JP": "Asia/Tokyo",
    "KR": "Asia/Seoul",
}
DISPLAY_OPTIONS = {
    "reduce_transparency": "reduceTransparency",
    "reduce_motion": "reduceMotion",
}
RESERVED_USERS = frozenset(
    (
        "root daemon nobody shared amavisd appowner appserver atsserver calendar clamav cyrusimap "
        "devdocs eppc ftp jabber lp mailman mcxalr mysql postfix qtss sandbox securityagent "
        "spotlight sshd teamsserver tokend unknown windowserver www"
    ).split()
)
ABC_INPUT = {
    "InputSourceKind": "Keyboard Layout",
    "KeyboardLayout ID": 252,
    "KeyboardLayout Name": "ABC",
}
KCPASSWORD_KEY = bytes.fromhex("7d895223d2bcddeaa3b91f")
SYMLINK_MODE = 0o120755
DEFAULT_USER = "piano"
DEFAULT_UID = 501
DEFAULT_GID = 20
PBKDF2_ITERATIONS = 100000
MAX_USER_LEN = 31


def account_fault(name: str, password: str) -> str | None:
    """Return 'user', 'reserved', or 'password' if invalid, else None."""
    if not isinstance(name, str) or not re.fullmatch(r"[a-z][a-z0-9_]{0,30}", name):
        return "user"
    if name in RESERVED_USERS:
        return "reserved"
    if not isinstance(password, str) or not password or "\0" in password:
        return "password"
    return None


def encode_kcpassword(password: str | bytes) -> bytes:
    """Encode a macOS auto-login password matching /private/etc/kcpassword XOR obfuscation."""
    raw = password.encode("utf-8") if isinstance(password, str) else bytes(password)
    if not raw or b"\0" in raw:
        raise ValueError("auto-login password must be non-empty and free of NUL bytes")
    padded = raw + b"\0"
    padded += bytes((-len(padded)) % len(KCPASSWORD_KEY))
    return bytes(b ^ KCPASSWORD_KEY[i % len(KCPASSWORD_KEY)] for i, b in enumerate(padded))


def decode_kcpassword(blob: bytes) -> str:
    """Decode /private/etc/kcpassword bytes back to the password string (for verification/tests)."""
    decoded = bytes(b ^ KCPASSWORD_KEY[i % len(KCPASSWORD_KEY)] for i, b in enumerate(blob))
    return decoded.split(b"\0", 1)[0].decode("utf-8")


def hash_password_pbkdf2(password: str, *, salt: bytes | None = None, iterations: int = PBKDF2_ITERATIONS) -> dict:
    """Build a SALTED-SHA512-PBKDF2 dictionary suitable for macOS dslocal ShadowHashData."""
    if not password or "\0" in password:
        raise ValueError("password must be non-empty and free of NUL bytes")
    if salt is None:
        salt = os.urandom(32)
    entropy = hashlib.pbkdf2_hmac("sha512", password.encode("utf-8"), salt, iterations, 128)
    return {
        "SALTED-SHA512-PBKDF2": {
            "entropy": entropy,
            "iterations": iterations,
            "salt": salt,
        }
    }


def skips_setup(settings: dict) -> bool:
    return bool(settings.get("skip_setup", bool(settings.get("user"))))


def localization(settings: dict) -> tuple[list[str], str, list[str]]:
    """Return (AppleLanguages, AppleLocale, user_template_folders) for settings."""
    region = settings.get("region")
    if region:
        if region not in REGIONS:
            raise ValueError(f"unsupported region {region!r} (known: {', '.join(REGIONS)})")
        def_lang, def_locale, _def_tz = REGIONS[region]
    else:
        def_lang, def_locale = DEFAULT_LANGUAGE, LOCALES[DEFAULT_LANGUAGE]
    language = settings.get("language", def_lang)
    locale = settings.get("locale", LOCALES.get(language, def_locale))
    parts = re.fullmatch(r"[a-z]{2,3}(?:[-_][A-Z][a-z]{3})?_([A-Z]{2})", locale)
    if not re.fullmatch(r"[a-z]{2,3}(?:-[A-Z][a-z]{3})?", language) or not parts:
        raise ValueError(f"invalid language/locale pair ({language!r}, {locale!r})")
    base, country = language.split("-")[0], parts[1]
    languages = [f"{language}-{country}"] + ([] if base == "en" else [f"en-{country}"])
    templates = [f"{locale}.lproj", f"{base}.lproj", f"{LEGACY_TEMPLATES.get(base, base)}.lproj"]
    return languages, locale, list(dict.fromkeys(templates))


def time_zone_for(settings: dict, locale: str) -> str | None:
    if settings.get("time_zone"):
        zone = str(settings["time_zone"])
    elif settings.get("region") in REGIONS:
        zone = REGIONS[settings["region"]][2]
    else:
        zone = TIME_ZONES.get(locale.rsplit("_", 1)[-1])
    if zone is not None and not re.fullmatch(r"[A-Za-z_]+(?:/[A-Za-z0-9_+-]+)*", zone):
        raise ValueError(f"invalid time zone {zone!r}")
    return zone


def input_sources(language: str) -> dict | None:
    if language not in INPUT_MODES:
        return None
    bundle, mode = INPUT_MODES[language]
    enabled = [
        ABC_INPUT,
        {"Bundle ID": bundle, "InputSourceKind": "Keyboard Input Method"},
        {"Bundle ID": bundle, "Input Mode": mode, "InputSourceKind": "Input Mode"},
    ]
    return {
        "AppleEnabledInputSources": enabled,
        "AppleSelectedInputSources": [ABC_INPUT],
        "AppleCurrentKeyboardLayoutInputSourceID": "com.apple.keylayout.ABC",
    }


def launchd_overrides(previous: bytes | None, jobs: tuple[str, ...]) -> bytes:
    original = plistlib.loads(previous) if previous is not None else {}
    disabled = dict(original)
    for job in jobs:
        if job in ECOSYSTEM_PROTECTED_JOBS:
            continue
        disabled[job] = True
    for protected in ECOSYSTEM_PROTECTED_JOBS:
        disabled.pop(protected, None)
    return plistlib.dumps(disabled, fmt=plistlib.FMT_BINARY)


def load_recipe(path: Path) -> dict:
    """Load a TOML or JSON account recipe file and return its normalized settings dict."""
    path = Path(path)
    raw = path.read_text(encoding="utf-8")
    if path.suffix.lower() == ".json":
        doc = json.loads(raw)
    else:
        doc = tomllib.loads(raw)
    settings = dict(doc.get("settings", doc))
    if settings.get("user"):
        fault = account_fault(settings["user"], settings.get("password", ""))
        if fault:
            raise ValueError(
                {
                    "user": f"invalid local account name {settings['user']!r}",
                    "reserved": f"{settings['user']!r} is a reserved macOS account or folder",
                    "password": "account password must be non-empty and free of NUL bytes",
                }[fault]
            )
    return settings


def prompt_account_interactive(
    *,
    default_user: str = DEFAULT_USER,
    default_region: str = DEFAULT_REGION,
    input_fn=input,
    password_fn=getpass.getpass,
) -> dict:
    """Prompt the user interactively for custom macOS administrator account, auto-login, and region."""
    print("\n=== 设置 macOS 管理员账户 ===")
    print("（用户名须以小写字母开头，仅含小写字母/数字/下划线，最多 31 位）")
    while True:
        user = input_fn(f"请输入管理员用户名 [{default_user}]: ").strip() or default_user
        if not re.fullmatch(r"[a-z][a-z0-9_]{0,30}", user):
            print("用户名格式无效，请重新输入。")
            continue
        if user in RESERVED_USERS:
            print(f"{user!r} 为系统保留账户名，请换一个。")
            continue
        break
    while True:
        pw1 = password_fn("请输入管理员密码: ")
        if not pw1 or "\0" in pw1:
            print("密码不能为空。")
            continue
        pw2 = password_fn("请再次确认密码: ")
        if pw1 != pw2:
            print("两次输入的密码不一致，请重试。")
            continue
        break
    auto_ans = input_fn("是否开启开机自动登录该账户? [Y/n]: ").strip().lower()
    auto_login = auto_ans != "n"
    if auto_login:
        print("提示：自动登录会按 macOS 标准格式保存 kcpassword（可逆混淆），请勿使用其他重要站点密码。")
    regions_str = ", ".join(REGIONS.keys())
    while True:
        region = input_fn(f"请选择系统语言与地区 ({regions_str}) [{default_region}]: ").strip() or default_region
        if region not in REGIONS:
            print(f"不支持的地区 {region!r}，可选：{regions_str}")
            continue
        break
    lang, locale, tz = REGIONS[region]
    return {
        "user": user,
        "password": pw1,
        "auto_login": auto_login,
        "accessibility_keyboard": True,
        "skip_setup": True,
        "region": region,
        "language": lang,
        "locale": locale,
        "time_zone": tz,
    }


def build_overlays(
    settings: dict,
    originals: dict[str, bytes],
    *,
    now: datetime.datetime | None = None,
    salt: bytes | None = None,
    user_guid: str | None = None,
    iterations: int = PBKDF2_ITERATIONS,
    replace_users: tuple[str, ...] = (),
) -> tuple[list[tuple[str, bytes, int, int, int]], list[str], dict]:
    """Generate Data overlay entries, files to remove, and metadata for a custom admin account.

    Returns ``(entries, remove_paths, info)`` where each entry is ``(relpath, content, mode, uid, gid)``.
    Note: entries with ``mode == SYMLINK_MODE`` carry the symlink target string encoded as UTF-8 bytes.
    """
    entries: list[tuple[str, bytes, int, int, int]] = []
    remove_paths: list[str] = []

    def updated(path: str, additions: dict, mode: int = 0o644, uid: int = 0, gid: int = 0):
        values = plistlib.loads(originals[path]) if path in originals else {}
        values.update(additions)
        return path, plistlib.dumps(values, fmt=plistlib.FMT_BINARY), mode, uid, gid

    now = now or datetime.datetime.now(datetime.timezone.utc).replace(tzinfo=None, microsecond=0)

    previous_disabled = originals.get(DISABLED_PLIST)
    entries.append((DISABLED_PLIST, launchd_overrides(previous_disabled, SYSTEM_DISABLED_JOBS), 0o644, 0, 0))

    if skips_setup(settings):
        entries.append(("private/var/db/.AppleSetupDone", b"", 0o444, 0, 0))
        languages, locale, templates = localization(settings)
        entries.append(updated(GLOBAL_PLIST, {"AppleLanguages": languages, "AppleLocale": locale}))
        zone = time_zone_for(settings, locale)
        if zone:
            entries.append(("private/etc/localtime", f"/var/db/timezone/zoneinfo/{zone}".encode("utf-8"), SYMLINK_MODE, 0, 0))
        entries.append(updated(KEYBOARDTYPE_PLIST, {"keyboardtype": dict(PIANO_KEYBOARD_TYPES)}))
        entries.append(updated(SETUP_MANAGED_PLIST, {"SkipSetupItems": list(SKIP_PANES)}))
    else:
        languages, locale, templates = localization(settings)
        zone = time_zone_for(settings, locale)

    # macOS OTA updates require personalized Apple boot; keep security data updates on.
    entries.append(
        updated(
            SOFTWARE_UPDATE_PLIST,
            {
                "AutomaticCheckEnabled": False,
                "AutomaticDownload": False,
                "AutomaticallyInstallMacOSUpdates": False,
                "ConfigDataInstall": True,
                "CriticalUpdateInstall": True,
            },
        )
    )

    name = settings.get("user")
    if not name:
        if any(settings.get(k) for k in ("auto_login", "accessibility_keyboard", *DISPLAY_OPTIONS)):
            raise ValueError("auto_login / accessibility_keyboard / display options require a user")
        return entries, remove_paths, {"user": None, "locale": locale, "time_zone": zone, "auto_login": False}

    fault = account_fault(name, settings.get("password", ""))
    if fault:
        raise ValueError(
            {
                "user": "invalid local account name",
                "reserved": f"{name} is a reserved macOS account or folder",
                "password": "supply a nonempty account password",
            }[fault]
        )

    uid = int(settings.get("uid", DEFAULT_UID))
    gid = int(settings.get("gid", DEFAULT_GID))
    realname = str(settings.get("realname") or name)
    password = settings["password"]
    replace_set = {u for u in replace_users if u}

    # Refuse colliding UID/name unless explicitly replacing an old default seed account.
    dropped_guids: set[str] = set()
    for path, data in originals.items():
        if not path.startswith(USERS_DIR + "/") or not path.endswith(".plist"):
            continue
        rec = plistlib.loads(data)
        rec_names = set(rec.get("name", []))
        rec_uids = set(rec.get("uid", []))
        if rec_names & replace_set:
            remove_paths.append(path)
            dropped_guids.update(rec.get("generateduid", []))
            continue
        if name in rec_names or str(uid) in rec_uids:
            raise ValueError(f"user name {name!r} or UID {uid} already present in Data seed")

    guid = (user_guid or str(uuid.uuid4())).upper()
    shadow = plistlib.dumps(hash_password_pbkdf2(password, salt=salt, iterations=iterations), fmt=plistlib.FMT_BINARY)
    home = f"Users/{name}"
    user_record = {
        "name": [name],
        "realname": [realname],
        "uid": [str(uid)],
        "gid": [str(gid)],
        "home": [f"/{home}"],
        "shell": ["/bin/zsh"],
        "generateduid": [guid],
        "passwd": ["********"],
        # Retain ;DisabledTags;SecureToken so ODRecordChangePassword succeeds with KeyStoreStandIn.
        "authentication_authority": [";ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2>", ";DisabledTags;SecureToken"],
        "ShadowHashData": [shadow],
        "_writers_passwd": [name],
        "_writers_realname": [name],
        "_writers_hint": [name],
    }
    entries.append((f"{USERS_DIR}/{name}.plist", plistlib.dumps(user_record, fmt=plistlib.FMT_BINARY), 0o600, 0, 0))
    entries.append((f"{DISABLED_DIR}/disabled.{uid}.plist", launchd_overrides(None, USER_DISABLED_JOBS), 0o644, 0, 0))

    for group_path in (STAFF_PLIST, ADMIN_PLIST):
        if group_path not in originals:
            continue
        members = plistlib.loads(originals[group_path])
        users_list = [u for u in members.get("users", []) if u not in replace_set and u != name]
        users_list.append(name)
        guids_list = [g for g in members.get("groupmembers", []) if g not in dropped_guids and g != guid]
        guids_list.append(guid)
        members["users"] = users_list
        members["groupmembers"] = guids_list
        entries.append((group_path, plistlib.dumps(members, fmt=plistlib.FMT_BINARY), 0o600, 0, 0))

    if skips_setup(settings):
        entries.append((f"{home}/.skipbuddy", b"", 0o600, uid, gid))
        copied = next(
            (originals[p] for p in (f"{USER_TEMPLATE_DIR}/{t}/{GLOBAL_PLIST}" for t in (*templates, "English.lproj")) if p in originals),
            None,
        )
        gvals = plistlib.loads(copied) if copied else {}
        gvals.update({"AppleLanguages": languages, "AppleLocale": locale})
        entries.append((f"{home}/{GLOBAL_PLIST}", plistlib.dumps(gvals, fmt=plistlib.FMT_BINARY), 0o600, uid, gid))
        lang_key = settings.get("language", REGIONS[settings["region"]][0] if settings.get("region") in REGIONS else DEFAULT_LANGUAGE)
        sources = input_sources(lang_key)
        if sources:
            entries.append((f"{home}/{HITOOLBOX_PLIST}", plistlib.dumps(sources, fmt=plistlib.FMT_BINARY), 0o600, uid, gid))

    login_updates: dict = {}
    auto_login = bool(settings.get("auto_login", False))
    if auto_login:
        login_updates["autoLoginUser"] = name
        entries.append(("private/etc/kcpassword", encode_kcpassword(password), 0o600, 0, 0))
    else:
        remove_paths.append("private/etc/kcpassword")
        if LOGIN_PLIST in originals:
            old_login = plistlib.loads(originals[LOGIN_PLIST])
            if "autoLoginUser" in old_login:
                old_login.pop("autoLoginUser", None)
                entries.append((LOGIN_PLIST, plistlib.dumps(old_login, fmt=plistlib.FMT_BINARY), 0o644, 0, 0))

    access = {key: True for opt, key in DISPLAY_OPTIONS.items() if settings.get(opt)}
    if settings.get("accessibility_keyboard"):
        keyboard = {"virtualKeyboardOnOff": True, "AssistiveControlType": 2}
        login_updates["accessibilitySettings"] = keyboard
        access.update(keyboard, virtualKeyboardEnabledByAccessibility=True)
    if access:
        entries.append(updated(f"{home}/Library/Preferences/com.apple.universalaccess.plist", access, 0o600, uid, gid))
    if login_updates:
        base_login = plistlib.loads(originals[LOGIN_PLIST]) if LOGIN_PLIST in originals else {}
        if not auto_login:
            base_login.pop("autoLoginUser", None)
        base_login.update(login_updates)
        entries.append((LOGIN_PLIST, plistlib.dumps(base_login, fmt=plistlib.FMT_BINARY), 0o644, 0, 0))

    return entries, remove_paths, {
        "user": name,
        "uid": uid,
        "gid": gid,
        "guid": guid,
        "auto_login": auto_login,
        "locale": locale,
        "languages": languages,
        "time_zone": zone,
    }


def _read_existing_originals(mnt: Path, settings: dict) -> dict[str, bytes]:
    paths = [
        LOGIN_PLIST,
        DISABLED_PLIST,
        STAFF_PLIST,
        ADMIN_PLIST,
        SETUP_MANAGED_PLIST,
        GLOBAL_PLIST,
        KEYBOARDTYPE_PLIST,
        SOFTWARE_UPDATE_PLIST,
    ]
    if settings.get("user"):
        paths.append(f"Users/{settings['user']}/Library/Preferences/com.apple.universalaccess.plist")
    _, _, templates = localization(settings)
    for t in (*templates, "English.lproj"):
        paths.append(f"{USER_TEMPLATE_DIR}/{t}/{GLOBAL_PLIST}")
    originals: dict[str, bytes] = {}
    for rel in paths:
        fp = mnt / rel
        if fp.is_file() and not fp.is_symlink():
            originals[rel] = fp.read_bytes()
    users_dir = mnt / USERS_DIR
    if users_dir.is_dir():
        for fp in sorted(users_dir.glob("*.plist")):
            if fp.is_file():
                originals[f"{USERS_DIR}/{fp.name}"] = fp.read_bytes()
    return originals


def apply_to_mounted_data(
    mnt: Path,
    settings: dict,
    *,
    replace_default_user: str | None = DEFAULT_USER,
    update_existing: bool = True,
    chown_files: bool = True,
    now: datetime.datetime | None = None,
    salt: bytes | None = None,
    user_guid: str | None = None,
    iterations: int = PBKDF2_ITERATIONS,
) -> dict:
    """Apply account/auto-login/region overlays directly onto a mounted APFS Data directory (or test fixture dir)."""
    mnt = Path(mnt)
    originals = _read_existing_originals(mnt, settings)
    rep_list = []
    if replace_default_user:
        rep_list.append(replace_default_user)
    if update_existing and settings.get("user") and settings["user"] not in rep_list:
        rep_list.append(settings["user"])
    replace_tuple = tuple(rep_list)
    entries, remove_paths, info = build_overlays(
        settings,
        originals,
        now=now,
        salt=salt,
        user_guid=user_guid,
        iterations=iterations,
        replace_users=replace_tuple,
    )
    can_chown = chown_files and hasattr(os, "chown") and os.geteuid() == 0

    for rel in remove_paths:
        target = mnt / rel
        if target.is_symlink() or target.is_file():
            target.unlink()

    # If replacing the template default home (e.g. Users/<default> -> Users/<user>), rename it.
    new_user = info.get("user")
    if new_user and replace_default_user and replace_default_user != new_user:
        old_home = mnt / "Users" / replace_default_user
        new_home = mnt / "Users" / new_user
        if old_home.is_dir() and not new_home.exists():
            shutil.move(str(old_home), str(new_home))
            if can_chown:
                for root_dir, dirs, files in os.walk(new_home):
                    os.chown(root_dir, info["uid"], info["gid"], follow_symlinks=False)
                    for item in (*dirs, *files):
                        os.chown(os.path.join(root_dir, item), info["uid"], info["gid"], follow_symlinks=False)

    for rel, content, mode, uid, gid in entries:
        target = mnt / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        if target.is_symlink() or target.is_file():
            target.unlink()
        if mode == SYMLINK_MODE:
            os.symlink(content.decode("utf-8"), target)
            if can_chown:
                os.chown(target, uid, gid, follow_symlinks=False)
            continue
        target.write_bytes(content)
        os.chmod(target, mode)
        if can_chown:
            os.chown(target, uid, gid)

    if new_user:
        home_dir = mnt / "Users" / new_user
        home_dir.mkdir(parents=True, exist_ok=True)
        os.chmod(home_dir, 0o750)
        if can_chown:
            os.chown(home_dir, info["uid"], info["gid"])
    return info


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--data-root", type=Path, required=True, help="Mounted APFS Data volume directory")
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--recipe", type=Path, help="TOML/JSON recipe file with [settings]")
    src.add_argument("--interactive", action="store_true", help="Prompt interactively for username/password/auto-login")
    ap.add_argument("--replace-default", default=DEFAULT_USER, help="Replace existing default template user (default: piano)")
    ap.add_argument("--no-replace-default", action="store_true", help="Do not replace any existing account")
    args = ap.parse_args(argv)
    if args.recipe:
        settings = load_recipe(args.recipe)
    else:
        settings = prompt_account_interactive()
    replace_user = None if args.no_replace_default else args.replace_default
    info = apply_to_mounted_data(args.data_root, settings, replace_default_user=replace_user)
    print(json.dumps(info, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
