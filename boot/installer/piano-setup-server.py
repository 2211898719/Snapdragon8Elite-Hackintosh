#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""On-tablet LVGL touch UI controller for Xiaomi Pad 8 Pro (piano).

Adapted from yzddmr6/onepluspad-2pro-macos tools/installer/setup_server.py (BSD-2-Clause-Patent) for piano:
- Drives ``piano-installer-ui`` (3200x2136) over newline-delimited JSON messages.
- Supports **offline local bundle mode** automatically: when an offline bundle directory is mounted or
  staged locally (e.g. USB drive, ESP, or ``--bundle``), skips the Wi-Fi screen and jumps directly from
  the macOS administrator account screen to the 2-second hold-to-confirm screen!
- Carries custom macOS administrator ``user``, ``password``, and ``auto_login`` preferences into the
  installer transaction.
"""
from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import threading
import time
import traceback
import urllib.request

DEVICE = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(DEVICE / "tooling/offline"))
import account_settings  # noqa: E402
import layout_planner  # noqa: E402

DEFAULT_RELEASE_JSON = Path("/opt/piano/release.json")
DEFAULT_UI_BIN = "/bin/piano-installer-ui"
HOST_LOCK_FILE = Path("/run/piano/installer-host")

STEPS = {
    "install": ("check", "partition", "download", "assemble", "boot"),
    "reinstall-macos": ("check", "partition", "download", "assemble", "boot"),
    "update": ("check", "download", "assemble", "boot"),
    "restore-android": ("check", "boot", "partition"),
}

GIB = 1 << 30
NOMINAL_BYTES = {
    "check": 64 << 20,
    "partition": 1 * GIB,
    "download": 9 * GIB,
    "assemble": 25 * GIB,
    "boot": 256 << 20,
}
WRITE_RATE = 300e6
DOWNLOAD_RATE = 25e6
RATE_WINDOW = 10
RATE_MIN_SPAN = 2
REBOOT_SECONDS = 10
PROXY_RE = re.compile(r"(?:http://)?([A-Za-z0-9.-]+|\[[0-9A-Fa-f:.]+\]):([0-9]{1,5})")
PROXY_TIMEOUT = 5


class MemoryLog(io.TextIOBase):
    def __init__(self) -> None:
        self.lines: list[str] = []
        self.lock = threading.Lock()

    def write(self, text: str) -> int:
        with self.lock:
            self.lines.append(text)
        return len(text)

    def text(self) -> str:
        with self.lock:
            return "".join(self.lines)


class ProgressTracker:
    """Byte-weighted progress and ETA calculator for touch UI progress screen."""

    def __init__(self, steps: tuple[str, ...], totals: dict[str, int] | None = None) -> None:
        totals = totals or {}
        self.steps = list(steps)
        self.state = {name: "pending" for name in self.steps}
        self.done = {name: 0 for name in self.steps}
        self.total = {name: max(1, totals.get(name, NOMINAL_BYTES.get(name, 1 << 20))) for name in self.steps}
        self.started: dict[str, tuple[float, int]] = {}
        self.samples: dict[str, list[tuple[float, int]]] = {}
        self.shown = 0

    def activate(self, name: str) -> None:
        if name not in self.state:
            return
        idx = self.steps.index(name)
        for earlier in self.steps[:idx]:
            if self.state[earlier] != "done":
                self.state[earlier] = "done"
                self.done[earlier] = self.total[earlier]
        self.state[name] = "active"
        if name not in self.started:
            self.started[name] = (time.monotonic(), self.done[name])
            self.samples[name] = [self.started[name]]

    def update(self, name: str, done: int, total: int) -> None:
        if name not in self.state:
            return
        if self.state[name] == "pending":
            self.activate(name)
        if total > 0:
            self.total[name] = total
        self.done[name] = min(done, self.total[name])
        now = time.monotonic()
        samples = self.samples[name]
        samples.append((now, self.done[name]))
        while len(samples) > 1 and samples[1][0] <= now - RATE_WINDOW:
            samples.pop(0)

    def finish(self) -> None:
        for name in self.steps:
            self.state[name] = "done"
            self.done[name] = self.total[name]

    def _nominal_rate(self, name: str) -> float:
        return DOWNLOAD_RATE if name == "download" else WRITE_RATE

    def rate(self, name: str) -> float | None:
        if name not in self.started:
            return None
        now = time.monotonic()
        began, at_start = self.started[name]
        elapsed = now - began
        if name != "download":
            return (self.done[name] - at_start) / elapsed if elapsed > 0 and self.done[name] > at_start else self._nominal_rate(name)
        if elapsed < RATE_MIN_SPAN:
            return None
        start = max(now - RATE_WINDOW, began)
        base = [d for at, d in self.samples[name] if at <= start][-1]
        return (self.done[name] - base) / max(0.001, now - start)

    def message(self) -> dict:
        total = sum(self.total.values())
        pct = int(100 * sum(self.done.values()) / total) if total else 0
        self.shown = percent = max(self.shown, min(100, pct))
        eta: float | None = 0.0
        steps_out = []
        for name in self.steps:
            st = self.state[name]
            item: dict = {"id": name, "state": st}
            rate = None
            if st != "done":
                rate = self.rate(name) if st == "active" else self._nominal_rate(name)
                eta = (eta + (self.total[name] - self.done[name]) / rate) if (eta is not None and rate) else None
            if name == "download" and st == "active":
                item.update(
                    done_bytes=self.done[name],
                    total_bytes=self.total[name],
                    rate_bps=None if rate is None else int(rate),
                )
            steps_out.append(item)
        return {
            "screen": "progress",
            "percent": percent,
            "eta_s": None if eta is None else int(eta),
            "steps": steps_out,
        }


class SetupServer:
    """State-machine backend connecting the LVGL touch UI to offline/online tablet installation."""

    def __init__(
        self,
        send_line,
        *,
        backend,
        release: dict | None = None,
        offline_bundle: Path | None = None,
        net_helper: str = "piano-net",
        reboot_fn=None,
    ) -> None:
        self.send_line = send_line
        self.backend = backend
        self.release = release or {"version": "0.7.4", "macos": "27.3 (26C5035r)"}
        self.offline_bundle = Path(offline_bundle) if offline_bundle else None
        self.net_helper = net_helper
        self.reboot_fn = reboot_fn or (lambda act: subprocess.run(["sh", "-c", f"sync; {act} -f"], check=False))
        self.log = MemoryLog()
        self.lock = threading.Lock()
        self.history: list[dict] = []
        self.mode: str | None = None
        self.layout: str | None = None
        self.region = account_settings.DEFAULT_REGION
        self.account: dict = {}
        self.lang = "zh"
        self.worker: threading.Thread | None = None
        self.progress: ProgressTracker | None = None
        self.last_sent = 0.0
        self.stopping = False
        self.probe_info: dict = {}

    def has_offline_bundle(self) -> bool:
        if self.offline_bundle and (self.offline_bundle / "install.json").is_file():
            return True
        return bool(self.backend.has_local_bundle())

    def send(self, message: dict, remember: bool = True) -> None:
        with self.lock:
            self.send_line(json.dumps(message, separators=(",", ":"), ensure_ascii=False))
        if remember and message.get("screen") not in ("progress", "error"):
            if not self.history or self.history[-1]["screen"] != message["screen"]:
                self.history.append(message)
            else:
                self.history[-1] = message

    def current(self) -> dict | None:
        return self.history[-1] if self.history else None

    def report(self, text: str) -> None:
        self.log.write(time.strftime("%H:%M:%S ") + text + "\n")

    def start(self) -> None:
        try:
            self.probe_info = self.backend.inspect_device()
            self.region = self.probe_info.get("saved_region") or self.region
            self.send(self.welcome_message())
        except Exception as exc:
            self.fail("check", exc)

    def welcome_message(self) -> dict:
        info = self.probe_info
        installed = info.get("installed")
        modes = info.get("modes") or (["update", "reinstall-macos", "install", "restore-android"] if installed else ["install"])
        return {
            "screen": "welcome",
            "device": {
                "model": info.get("model", "PIANO"),
                "ram_gb": info.get("ram_gb", 16),
                "disk_gb": info.get("disk_gb", 512),
                "battery": info.get("battery", 100),
                "charging": bool(info.get("charging", True)),
                "unlocked": bool(info.get("unlocked", True)),
                "systems": info.get("systems", ["android"]),
            },
            "version": self.release.get("version", "0.7.4"),
            "macos": self.release.get("macos", "27.3 (26C5035r)"),
            "installed": installed,
            "modes": modes,
        }

    def layouts_message(self) -> dict:
        gpt = self.probe_info["gpt"]
        installed = self.probe_info.get("installed")
        names = [installed["layout"]] if (self.mode == "reinstall-macos" and installed) else [
            "android-macos",
            "android-linux-macos",
            "macos",
            "linux-macos",
        ]
        options = []
        for name in names:
            reuse = self.mode == "reinstall-macos"
            plan = layout_planner.plan_layout(gpt, name, reuse_existing=reuse)
            lba = plan["lba_bytes"]
            by_name = {p.name: p for p in plan["partitions"]}
            parts = []
            if "android" in layout_planner.LAYOUTS.get(name, ()) and "userdata" in by_name:
                parts.append(["android", by_name["userdata"].size_bytes(lba) // GIB])
            if "linux" in layout_planner.LAYOUTS.get(name, ()) and "linux_rootfs" in by_name and "linux_data" in by_name:
                linux_sz = by_name["linux_rootfs"].size_bytes(lba) + by_name["linux_data"].size_bytes(lba)
                parts.append(["linux", linux_sz // GIB])
            if "macos" in by_name:
                parts.append(["macos", by_name["macos"].size_bytes(lba) // GIB])
            options.append({"id": name, "parts": parts})
        selected = self.layout if self.layout in names else names[0]
        return {
            "screen": "layouts",
            "disk_gb": gpt["total_bytes"] // GIB,
            "options": options,
            "selected": selected,
            "region": self.region,
            "regions": list(account_settings.REGIONS.keys()),
        }

    def wifi_message(self, networks: list[dict] | None = None, connecting: str | None = None, error: str | None = None) -> dict:
        prev = self.current() if (self.current() and self.current().get("screen") == "wifi") else {}
        dl_gib = 0.0 if self.has_offline_bundle() else (0.3 if self.mode == "update" else 13.3)
        return {
            "screen": "wifi",
            "networks": networks if networks is not None else prev.get("networks", []),
            "connecting": connecting,
            "error": error,
            "download_gib": dl_gib,
        }

    def confirm_message(self) -> dict:
        gpt = self.probe_info["gpt"]
        installed = self.probe_info.get("installed")
        existing = layout_planner.detect_existing_layout(gpt)
        had = set(self.probe_info.get("systems", ["android"]))
        layout = self.layout or (installed["layout"] if installed else "android-macos")
        keep: list[str] = []
        erase: list[str] = []
        sizes: list[list] = []
        reserved: list[str] = []

        if self.mode == "install":
            erase = ["android_data"] + [f"{s}_data" for s in ("linux", "macos") if s in had]
            if "android" in layout_planner.LAYOUTS[layout]:
                keep.append("android_system")
            plan = layout_planner.plan_layout(gpt, layout)
            lba = plan["lba_bytes"]
            by_name = {p.name: p for p in plan["partitions"]}
            if "macos" in by_name:
                sizes.append(["macos", by_name["macos"].size_bytes(lba) // GIB])
            if "linux" in layout_planner.LAYOUTS[layout]:
                sizes.append(["linux", (by_name["linux_rootfs"].size_bytes(lba) + by_name["linux_data"].size_bytes(lba)) // GIB])
                if not existing["has_linux"]:
                    reserved.append("linux")
            if "android" in layout_planner.LAYOUTS[layout] and "userdata" in by_name:
                sizes.append(["android", by_name["userdata"].size_bytes(lba) // GIB])
            minutes = 6 if self.has_offline_bundle() else 20
        elif self.mode == "reinstall-macos":
            erase = ["macos_data"]
            keep = [k for s, k in (("android", "android_data"), ("android", "android_system"), ("linux", "linux_data")) if s in had]
            minutes = 5 if self.has_offline_bundle() else 18
        elif self.mode == "update":
            keep = [k for s, k in (("android", "android_data"), ("android", "android_system"), ("linux", "linux_data"), ("macos", "macos_data")) if s in had]
            minutes = 2
        else:
            erase, keep, minutes = ["all"], ["android_system"], 1

        return {
            "screen": "confirm",
            "mode": self.mode,
            "erase": erase,
            "keep": keep,
            "sizes": sizes,
            "minutes": minutes,
            "reserved": reserved,
        }

    def needs_wifi(self) -> bool:
        if self.mode == "restore-android" or self.has_offline_bundle():
            return False
        return not self.backend.is_online()

    # Progress callbacks from backend.
    def step(self, name: str) -> None:
        self.report(f"STEP {name}")
        if self.progress:
            self.progress.activate(name)
            self.send(dict(self.progress.message(), mode=self.mode))

    def transferred(self, name: str, done: int, total: int) -> None:
        if not self.progress:
            return
        self.progress.update(name, done, total)
        now = time.monotonic()
        if now - self.last_sent >= 0.4:
            self.last_sent = now
            self.send(dict(self.progress.message(), mode=self.mode))

    def _run_transaction(self) -> None:
        self.progress = ProgressTracker(STEPS[self.mode or "install"])
        self.send(dict(self.progress.message(), mode=self.mode))
        try:
            if HOST_LOCK_FILE.exists():
                raise RuntimeError("电脑端正在通过 USB 操作此平板（tools/piano-install），请在电脑端完成或重启平板。")
            result = self.backend.execute_transaction(
                mode=self.mode,
                layout=self.layout,
                region=self.region,
                account=self.account,
                offline_bundle=self.offline_bundle,
                events=self,
                log=self.log,
            )
        except Exception as exc:
            self.fail(self._active_step(), exc)
            return
        self.progress.finish()
        self.send(dict(self.progress.message(), mode=self.mode))
        unmarked = bool((result or {}).get("boot_unmarked", False))
        reserved = (result or {}).get("reserved", [])
        self.send(
            {
                "screen": "done",
                "mode": self.mode,
                "reboot_in": 0 if unmarked else REBOOT_SECONDS,
                "reserved": reserved,
                "unmarked": unmarked,
            }
        )

    def _active_step(self) -> str:
        if not self.progress:
            return "check"
        active = [s for s in self.progress.steps if self.progress.state[s] == "active"]
        return active[-1] if active else self.progress.steps[0]

    def fail(self, step: str, error: Exception) -> None:
        self.report("ERROR " + "".join(traceback.format_exception(error)))
        detail = " ".join(str(error).split())[:300] or type(error).__name__
        log_rel = self.backend.flush_install_log(self.log.text())
        self.send({"screen": "error", "step": step, "detail": detail, "log": log_rel})

    def handle(self, action: dict) -> None:
        try:
            self._dispatch(action)
        except Exception as exc:
            self.fail(self._active_step(), exc)

    def _dispatch(self, action: dict) -> None:
        kind = action.get("action", "")
        self.report(f"ACTION {kind}")
        if self.worker and self.worker.is_alive() and kind != "lang":
            return
        screen = (self.current() or {}).get("screen")

        if kind == "lang":
            self.lang = action.get("value", self.lang)
        elif kind == "mode":
            self.mode = action["value"]
            self.account = {}
            self.layout = None
            if self.mode in ("install", "reinstall-macos"):
                self.send(self.layouts_message())
            elif self.mode == "update":
                inst = self.probe_info.get("installed") or {}
                self.layout = inst.get("layout", "android-macos")
                self.send(self.wifi_message(networks=self.backend.scan_wifi()) if self.needs_wifi() else self.confirm_message())
            else:
                self.send(self.confirm_message())
        elif kind == "layout" and screen == "layouts":
            self.layout = action["id"]
            self.region = action.get("region", self.region)
            self.send({"screen": "account", "auto_login": True, "error": None})
        elif kind in ("account", "default_account") and screen == "account":
            auto_login = bool(action.get("auto_login", True))
            if kind == "account":
                user = action.get("user", "")
                pw = action.get("password", "")
                confirm = action.get("confirm", "")
                fault = account_settings.account_fault(user, pw) or ("password" if pw != confirm else None)
                if fault:
                    self.send({"screen": "account", "auto_login": auto_login, "error": fault})
                    return
                self.account = {"user": user, "password": pw, "auto_login": auto_login}
            else:
                self.account = {"use_default": True, "auto_login": auto_login}
            self.history[-1] = {"screen": "account", "auto_login": auto_login, "error": None}
            self.send(self.wifi_message(networks=self.backend.scan_wifi()) if self.needs_wifi() else self.confirm_message())
        elif kind == "wifi_scan":
            self.send(self.wifi_message(networks=self.backend.scan_wifi()))
        elif kind == "wifi_connect":
            self._connect_wifi(action.get("ssid", ""), action.get("psk", ""), action.get("proxy", ""))
        elif kind == "confirm" and screen == "confirm":
            self.worker = threading.Thread(target=self._run_transaction, daemon=True)
            self.worker.start()
        elif kind in ("back", "retry"):
            self._back()
        elif kind in ("reboot", "poweroff") and not self.stopping:
            self.stopping = True
            self.backend.flush_install_log(self.log.text())
            self.reboot_fn(kind)

    def _connect_wifi(self, ssid: str, psk: str, proxy_raw: str) -> None:
        typed = proxy_raw.strip()
        m = PROXY_RE.fullmatch(typed)
        if typed and not (m and 1 <= int(m[2]) <= 65535):
            self.send(self.wifi_message(error="proxy"))
            return
        proxy_url = f"http://{m[1]}:{int(m[2])}" if (typed and m) else None
        for env_key in ("http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY"):
            if proxy_url:
                os.environ[env_key] = proxy_url
            else:
                os.environ.pop(env_key, None)
        urllib.request.install_opener(None)
        self.send(self.wifi_message(connecting=ssid))
        err = self.backend.connect_wifi(ssid, psk)
        if err:
            self.send(self.wifi_message(error=err))
            return
        if typed and m:
            try:
                socket.create_connection((m[1].strip("[]"), int(m[2])), timeout=PROXY_TIMEOUT).close()
            except OSError:
                self.send(self.wifi_message(error="proxy"))
                return
        self.history[-1] = self.wifi_message()
        self.send(self.confirm_message())

    def _back(self) -> None:
        if not self.history:
            self.start()
            return
        if self.history[-1].get("screen") == "confirm" and self.progress is not None:
            self.progress = None
            self.send(self.wifi_message(networks=self.backend.scan_wifi()) if self.needs_wifi() else self.confirm_message())
            return
        if len(self.history) > 1:
            self.history.pop()
        if self.current():
            self.send(self.current())


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--ui", default=DEFAULT_UI_BIN, help="Path to piano-installer-ui executable")
    ap.add_argument("--bundle", type=Path, help="Optional pre-mounted offline bundle directory")
    ap.add_argument("--release-json", type=Path, default=DEFAULT_RELEASE_JSON)
    args = ap.parse_args(argv)

    import installer_core  # loaded lazily from tooling/offline

    release = json.loads(args.release_json.read_text(encoding="utf-8")) if args.release_json.is_file() else None
    backend = installer_core.LocalTabletBackend(default_bundle=args.bundle)
    ui = subprocess.Popen([args.ui], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def send_line(line: str) -> None:
        assert ui.stdin is not None
        ui.stdin.write(line + "\n")
        ui.stdin.flush()

    server = SetupServer(send_line, backend=backend, release=release, offline_bundle=args.bundle)
    server.start()
    assert ui.stdout is not None
    for line in ui.stdout:
        try:
            action = json.loads(line)
        except json.JSONDecodeError:
            server.report("Unreadable JSON line from UI")
            continue
        server.handle(action)
    return ui.wait()


if __name__ == "__main__":
    raise SystemExit(main())
