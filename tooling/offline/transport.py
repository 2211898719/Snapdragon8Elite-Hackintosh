#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Cross-platform (Windows / macOS / Linux) Fastboot + USB ACM / TCP transport for Xiaomi Pad 8 Pro (piano).

Zero third-party Python dependencies on all three desktop OSes:
- Linux & macOS use stdlib ``termios`` / ``tty`` / ``select`` over ``/dev/ttyACM*`` and ``/dev/cu.usbmodem*``.
- Windows uses stdlib ``winreg`` + ``ctypes`` Win32 ``kernel32`` serial APIs (``CreateFileW``, ``SetCommState``,
  ``SetCommTimeouts``, ``ReadFile``, ``WriteFile``) over ``COM*`` ports — no ``pyserial`` install needed.
- TCP maintenance shells (`tcp://host:port`) are also supported for ``boot-ram-maintenance.img`` or forwarded ports.
- ``LocalTabletShell`` and ``LocalTabletFastboot`` run directly inside the on-tablet RAM installer (or unit tests).
"""
from __future__ import annotations

import base64
import binascii
from collections import deque
import ctypes
import glob
import gzip
import hashlib
import os
from pathlib import Path
import plistlib
import re
import select
import shlex
import shutil
import socket
import struct
import subprocess
import sys
import time
from xml.parsers.expat import ExpatError
import zlib

if sys.platform != "win32":
    import grp
    import termios
    import tty

UDEV_RULE_NAME = "70-piano-macos-installer.rules"
UDEV_DIRS = ("/etc/udev/rules.d", "/usr/lib/udev/rules.d", "/lib/udev/rules.d")
UDEV_HELP = (
    f"  sudo install -m 644 tooling/offline/{UDEV_RULE_NAME} /etc/udev/rules.d/\n"
    "  sudo udevadm control --reload && sudo udevadm trigger"
)
LINUX_ACCESS_HELP = (
    "Current Linux user lacks permission for the installer USB serial port. Install the udev rule once:\n" + UDEV_HELP
)
LINUX_MODEM_HELP = (
    "ModemManager is active and sends AT commands into USB ACM ports. Install the udev rule first:\n" + UDEV_HELP
)

UPLOAD_CHUNK = 4 << 20  # 4 MiB chunks over framed USB ACM
ABL_CMDLINE_PATH = "/run/piano/abl-cmdline"
BOOT_SLOTS_FORBIDDEN_RAW = frozenset(("boot", "boot_a", "boot_b", "init_boot", "init_boot_a", "init_boot_b"))


def quote(val: object) -> str:
    return shlex.quote(str(val))


def preflight_host() -> None:
    """Check Linux udev / ModemManager rules before booting the tablet into RAM installer."""
    if sys.platform != "linux":
        return
    installed_rules = [Path(d, UDEV_RULE_NAME) for d in UDEV_DIRS if Path(d, UDEV_RULE_NAME).exists()]
    if _modem_manager_running():
        if not any("ID_MM_DEVICE_IGNORE" in r.read_text(encoding="utf-8", errors="ignore") for r in installed_rules):
            raise PermissionError(LINUX_MODEM_HELP)
    if os.geteuid() == 0 or installed_rules:
        return
    try:
        dialout_gid = grp.getgrnam("dialout").gr_gid
    except KeyError:
        return
    if dialout_gid not in os.getgroups():
        raise PermissionError(LINUX_ACCESS_HELP)


def _modem_manager_running() -> bool:
    for comm in Path("/proc").glob("[0-9]*/comm"):
        try:
            if comm.read_text(encoding="utf-8").strip() == "ModemManager":
                return True
        except OSError:
            continue
    return False


def find_fastboot(bundle_dir: Path | None = None, explicit: str | None = None) -> str:
    """Locate ``fastboot`` binary across bundle ``bin/<os>/``, ``PATH``, and common SDK install locations."""
    if explicit:
        return explicit
    exe_name = "fastboot.exe" if sys.platform == "win32" else "fastboot"
    plat_dirs = {
        "win32": ("windows", "win32", "win-x64", "platform-tools"),
        "darwin": ("macos", "darwin", "mac", "platform-tools"),
        "linux": ("linux", "linux-x86_64", "linux-arm64", "platform-tools"),
    }.get(sys.platform, ("platform-tools",))

    candidates: list[Path] = []
    if bundle_dir:
        bdir = Path(bundle_dir)
        for sub in plat_dirs:
            candidates.append(bdir / "bin" / sub / exe_name)
        candidates.append(bdir / "bin" / exe_name)
        candidates.append(bdir / "platform-tools" / exe_name)

    for cand in candidates:
        if cand.is_file():
            return str(cand)

    found = shutil.which(exe_name) or shutil.which("fastboot")
    if found:
        return found

    extra = [
        Path.home() / "Library/Android/sdk/platform-tools" / exe_name,
        Path("/opt/homebrew/bin/fastboot"),
        Path("/usr/local/bin/fastboot"),
        Path("C:/platform-tools/fastboot.exe"),
    ]
    for cand in extra:
        if cand.is_file():
            return str(cand)
    raise FileNotFoundError(
        "fastboot executable not found. Put Android platform-tools in bundle bin/ or add fastboot to PATH."
    )


def _check_safe_boot_flash(partition: str, image_path: Path) -> None:
    """Safety interlock: NEVER allow flashing an unsigned/non-selector raw macOS kernel image to boot_a/boot_b."""
    part_clean = partition.strip().lower()
    if part_clean not in ("boot", "boot_a", "boot_b"):
        return
    blob = Path(image_path).read_bytes()
    if blob[:8] != b"ANDROID!":
        raise ValueError(f"refused to flash non-Android boot image {image_path} to {partition}")
    # Must either carry AVB footer (stock Android restore or AVB-sealed Stage 0 selector)
    if blob[-64:-60] != b"AVBf":
        raise ValueError(
            f"SAFETY REFUSAL: {image_path.name} has no AVBf footer; never flash unsealed RAM images to {partition}!"
        )


class Fastboot:
    """Host ``fastboot`` CLI wrapper with Piano safety interlocks."""

    def __init__(self, serial: str | None = None, executable: str = "fastboot") -> None:
        self.serial = serial
        self.executable = executable
        self.base = [executable, *(["-s", serial] if serial else [])]

    @classmethod
    def discover_single_device(cls, executable: str = "fastboot", serial: str | None = None) -> Fastboot:
        if serial:
            return cls(serial=serial, executable=executable)
        out = subprocess.check_output([executable, "devices"], text=True, stderr=subprocess.STDOUT, timeout=30)
        devs = []
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 2 and parts[1] in ("fastboot", "fastbootd"):
                devs.append((parts[0], parts[1]))
        if not devs:
            raise RuntimeError("No tablet detected in Fastboot mode. Hold Volume Down + Power and connect USB.")
        if len(devs) > 1:
            ids = ", ".join(d[0] for d in devs)
            raise RuntimeError(f"Multiple Fastboot devices connected ({ids}); specify --serial <ID>.")
        if devs[0][1] == "fastbootd":
            raise RuntimeError("Tablet is in userspace fastbootd; run `fastboot reboot bootloader` to enter ABL fastboot.")
        return cls(serial=devs[0][0], executable=executable)

    def run(self, *args: object, timeout: int | None = None) -> str:
        str_args = [str(a) for a in args]
        cmd = [*self.base, *str_args]
        print("HOST " + " ".join(cmd), flush=True)
        res = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=timeout or (1800 if "flash" in str_args else 120),
        )
        if res.stdout.strip():
            print(res.stdout.strip(), flush=True)
        res.check_returncode()
        return res.stdout

    def variable(self, name: str) -> str:
        out = self.run("getvar", name)
        m = re.search(r"(?:^|\s)" + re.escape(name) + r":\s*(\S*)", out)
        if not m:
            raise RuntimeError(f"Missing fastboot variable: {name}")
        return m.group(1).strip()

    def check_abl_ready(self) -> dict[str, str]:
        is_user = self.variable("is-userspace").lower()
        if is_user == "yes":
            raise RuntimeError("Tablet is in userspace fastbootd instead of ABL bootloader fastboot.")
        unlocked = self.variable("unlocked").lower()
        if unlocked != "yes":
            raise RuntimeError("Bootloader is locked (unlocked != yes); unlock bootloader before installing.")
        slot = self.variable("current-slot").lower().lstrip("_")
        if slot != "a":
            self.set_active("a")
            slot = "a"
        product = self.variable("product")
        return {"product": product, "unlocked": unlocked, "slot": slot}

    def boot(self, image_path: Path | str) -> str:
        return self.run("boot", Path(image_path), timeout=180)

    def flash(self, partition: str, image_path: Path | str) -> str:
        p = Path(image_path)
        _check_safe_boot_flash(partition, p)
        return self.run("-S", "256M", "flash", partition, p, timeout=1800)

    def erase(self, partition: str) -> str:
        return self.run("erase", partition)

    def set_active(self, slot: str = "a") -> str:
        return self.run("--set-active=" + slot)

    def reboot(self) -> str:
        return self.run("reboot")

    def reboot_bootloader(self) -> str:
        return self.run("reboot", "bootloader")


class _FramedChannelMixin:
    """Shared framed ``I<seq> <cmd>`` -> ``BEGIN`` / ``READY`` / ``END`` protocol methods."""

    sequence: int

    def _write_all(self, data: bytes, deadline: float) -> None:
        raise NotImplementedError

    def _read_line(self, deadline: float) -> bytes:
        raise NotImplementedError

    def close(self) -> None:
        raise NotImplementedError

    def run(
        self,
        command: str,
        *,
        timeout: float = 180.0,
        label: str | None = None,
        data: bytes | None = None,
        quiet: bool = False,
    ) -> str:
        self.sequence += 1
        token = f"I{self.sequence}"
        if not quiet:
            print("TABLET " + (label or command), flush=True)
        deadline = time.monotonic() + timeout
        self._write_all((f"{token} {command}\n").encode("utf-8"), deadline)
        output = bytearray()
        started = False
        begin_tag = f"BEGIN {token}".encode("ascii")
        end_prefix = f"END {token} ".encode("ascii")

        while True:
            line = self._read_line(deadline)
            if line == begin_tag:
                started = True
                continue
            if not started:
                continue
            if data is not None and line == b"READY":
                self._write_all(data, deadline)
                data = None
                continue
            if line.startswith(end_prefix):
                rc = int(line.split()[-1])
                text = output.decode("utf-8", errors="replace").strip()
                if rc != 0:
                    raise RuntimeError(text or f"remote command failed with exit code {rc}: {command}")
                return text
            output += line + b"\n"

    def download(self, remote: str, local: Path | str, *, overwrite: bool = False) -> Path:
        local_p = Path(local)
        local_p.parent.mkdir(parents=True, exist_ok=True)
        encoded = self.run(f"gzip -c <{quote(remote)} | base64", timeout=600, label=f"download {remote} -> {local_p.name}")
        try:
            raw = gzip.decompress(base64.b64decode(encoded))
        except (binascii.Error, EOFError, OSError, zlib.error) as exc:
            raise RuntimeError(f"Download of {remote} corrupted: {exc}") from None
        mode = "wb" if overwrite else "xb"
        with local_p.open(mode) as f:
            f.write(raw)
            f.flush()
            os.fsync(f.fileno())
        return local_p

    def upload(self, local: Path | str, remote: str, *, progress_cb=None) -> str:
        local_p = Path(local)
        size = local_p.stat().st_size
        print(f"TABLET upload {local_p.name} -> {remote} ({size} bytes)", flush=True)
        self.run(f": > {quote(remote)}", quiet=True)
        sent = 0
        shown = 0
        h = hashlib.sha256()
        with local_p.open("rb") as f:
            while chunk := f.read(UPLOAD_CHUNK):
                h.update(chunk)
                encoded = base64.b64encode(gzip.compress(chunk, compresslevel=1, mtime=0)) + b"\n"
                self.run(
                    f"printf 'READY\\n'; head -c {len(encoded)} | base64 -d | gunzip -c >> {quote(remote)}",
                    data=encoded,
                    timeout=300,
                    quiet=True,
                )
                sent += len(chunk)
                if progress_cb:
                    progress_cb(sent, size)
                if size and (sent * 10 // size > shown):
                    shown = sent * 10 // size
                    print(f"TABLET upload {sent * 100 // size}% ({sent}/{size} bytes)", flush=True)
        want_sha = h.hexdigest()
        got_sha = self.run(f"sha256sum {quote(remote)} | awk '{{print $1}}'", quiet=True).strip()
        if got_sha != want_sha:
            raise RuntimeError(f"Upload SHA-256 mismatch for {remote}: expected {want_sha}, got {got_sha}")
        return want_sha

    def stream_to_block(
        self,
        local: Path | str,
        remote_dev: str,
        *,
        is_zstd: bool = False,
        expected_raw_bytes: int | None = None,
        expected_raw_sha256: str | None = None,
        progress_cb=None,
    ) -> dict:
        """Stream a large image (e.g. root.img or root.img.zst) directly into a block partition with read-back SHA-256."""
        local_p = Path(local)
        total = local_p.stat().st_size
        print(f"TABLET stream {local_p.name} -> {remote_dev} ({total} bytes)", flush=True)
        offset = 0
        raw_written = 0
        if not is_zstd:
            # Direct chunked dd at exact byte offsets.
            with local_p.open("rb") as f:
                while chunk := f.read(UPLOAD_CHUNK):
                    encoded = base64.b64encode(gzip.compress(chunk, compresslevel=1, mtime=0)) + b"\n"
                    self.run(
                        f"printf 'READY\\n'; head -c {len(encoded)} | base64 -d | gunzip -c | "
                        f"dd of={quote(remote_dev)} bs=4096 seek={offset // 4096} conv=notrunc status=none",
                        data=encoded,
                        timeout=300,
                        quiet=True,
                    )
                    offset += len(chunk)
                    raw_written += len(chunk)
                    if progress_cb:
                        progress_cb(offset, total)
        else:
            # Stream compressed zstd file into a FIFO/pipe on tmpfs or chunked temp file if zstd streaming needed.
            # Since root.img.zst can exceed RAM tmpfs, pipe through python/zstd decoder if host decompresses on the fly,
            # or upload if small. Prefer host-side zstd/python streaming when zstd CLI exists on host!
            zstd_bin = shutil.which("zstd")
            if not zstd_bin:
                raise RuntimeError(
                    f"{local_p.name} is zstd-compressed; install `zstd` CLI on host or run installer directly on tablet."
                )
            proc = subprocess.Popen([zstd_bin, "-dc", str(local_p)], stdout=subprocess.PIPE)
            assert proc.stdout is not None
            try:
                while chunk := proc.stdout.read(UPLOAD_CHUNK):
                    encoded = base64.b64encode(gzip.compress(chunk, compresslevel=1, mtime=0)) + b"\n"
                    self.run(
                        f"printf 'READY\\n'; head -c {len(encoded)} | base64 -d | gunzip -c | "
                        f"dd of={quote(remote_dev)} bs=4096 seek={offset // 4096} conv=notrunc status=none",
                        data=encoded,
                        timeout=300,
                        quiet=True,
                    )
                    offset += len(chunk)
                    raw_written += len(chunk)
                    if progress_cb:
                        progress_cb(min(raw_written, expected_raw_bytes or raw_written), expected_raw_bytes or raw_written)
            finally:
                rc = proc.wait()
                if rc != 0:
                    raise RuntimeError(f"zstd decompression of {local_p} failed with exit code {rc}")

        self.run(f"sync; blockdev --flushbufs {quote(remote_dev)} 2>/dev/null || true", quiet=True)
        check_len = expected_raw_bytes or raw_written
        got_sha = ""
        if expected_raw_sha256:
            got_sha = self.run(
                f"head -c {check_len} {quote(remote_dev)} | sha256sum | awk '{{print $1}}'",
                timeout=900,
                label=f"verify sha256 {remote_dev} ({check_len} bytes)",
            ).strip()
            if got_sha != expected_raw_sha256:
                raise RuntimeError(
                    f"Block read-back SHA-256 mismatch on {remote_dev}: expected {expected_raw_sha256}, got {got_sha}"
                )
        return {"bytes_written": raw_written, "sha256": got_sha}

    def reboot_bootloader(self) -> None:
        self.run("sync; (sleep 1; reboot -f bootloader 2>/dev/null || reboot-bootloader 2>/dev/null || reboot -f) >/dev/null 2>&1 &")


def _linux_usb_serial(tty_name: str) -> str | None:
    try:
        return Path("/sys/class/tty", tty_name, "device", "..", "serial").read_text(encoding="utf-8").strip()
    except OSError:
        return None


def _macos_usb_ports(serial: str) -> set[str]:
    cmd = ["/usr/sbin/ioreg", "-alir", "-c", "IOUSBHostDevice"]
    try:
        out = subprocess.check_output(cmd, stderr=subprocess.PIPE)
        roots = plistlib.loads(out) if out else []
    except (OSError, subprocess.CalledProcessError, ExpatError, ValueError):
        return set()
    if not isinstance(roots, list):
        return set()
    ports: set[str] = set()
    stack: list[tuple[dict, str | None]] = [(r, None) for r in roots if isinstance(r, dict)]
    while stack:
        entry, owner = stack.pop()
        if "IOUSBHostDevice" in entry.get("IOObjectInheritance", ""):
            owner = entry.get("USB Serial Number", owner)
        if owner == serial and "IOCalloutDevice" in entry:
            ports.add(entry["IOCalloutDevice"])
        for child in entry.get("IORegistryEntryChildren", ()):
            if isinstance(child, dict):
                stack.append((child, owner))
    return ports


def discover_posix_ports(serial: str | None = None) -> list[str]:
    linux = [p for p in glob.glob("/dev/ttyACM*") if serial is None or _linux_usb_serial(Path(p).name) == serial]
    if linux and Path("/run/udev/control").exists():
        ready = {os.path.realpath(link) for link in glob.glob("/dev/serial/by-id/*")}
        if ready:
            linux = [p for p in linux if p in ready]
    macos = glob.glob("/dev/cu.usbmodem*")
    if macos and serial:
        matched = _macos_usb_ports(serial)
        if matched:
            macos = [p for p in macos if p in matched]
    return sorted(linux + macos)


class PosixSerialChannel(_FramedChannelMixin):
    """POSIX USB ACM channel for macOS and Linux."""

    def __init__(self, port: str | None = None, *, timeout: float = 120.0, serial: str | None = None) -> None:
        if sys.platform == "win32":
            raise RuntimeError("PosixSerialChannel is only supported on POSIX systems")
        deadline = time.monotonic() + timeout
        chosen = None
        while True:
            ports = [port] if port else discover_posix_ports(serial)
            ports = [p for p in ports if p and Path(p).exists()]
            if len(ports) > 1:
                raise ValueError(f"Multiple USB serial devices ({', '.join(ports)}); pass --port explicitly.")
            if ports:
                chosen = ports[0]
                break
            if time.monotonic() >= deadline:
                raise TimeoutError("Timed out waiting for tablet RAM installer USB ACM serial port.")
            time.sleep(1.0)
        try:
            self.fd = os.open(chosen, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except PermissionError:
            raise PermissionError(LINUX_ACCESS_HELP) from None
        tty.setraw(self.fd)
        attrs = termios.tcgetattr(self.fd)
        attrs[2] |= termios.CLOCAL | termios.CREAD | termios.CS8
        attrs[4] = attrs[5] = termios.B115200
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        if sys.platform == "darwin":
            try:
                import fcntl

                fcntl.ioctl(self.fd, 0x20007479)  # TIOCSDTR: wake Linux f_acm gadget
            except OSError:
                pass
        self.partial = b""
        self.lines: deque[bytes] = deque()
        self.sequence = 0

    def close(self) -> None:
        if getattr(self, "fd", -1) >= 0:
            os.close(self.fd)
            self.fd = -1

    def _write_all(self, data: bytes, deadline: float) -> None:
        view = memoryview(data)
        while view:
            rem = max(0.0, deadline - time.monotonic())
            if not select.select([], [self.fd], [], rem)[1]:
                raise TimeoutError("USB serial write timed out")
            written = os.write(self.fd, view)
            view = view[written:]

    def _read_line(self, deadline: float) -> bytes:
        while not self.lines:
            rem = max(0.0, deadline - time.monotonic())
            if not select.select([self.fd], [], [], rem)[0]:
                raise TimeoutError("USB serial read timed out")
            chunk = os.read(self.fd, 1 << 20)
            if not chunk:
                raise ConnectionError("USB serial disconnected")
            *complete, self.partial = (self.partial + chunk).split(b"\n")
            self.lines.extend(complete)
        return self.lines.popleft().rstrip(b"\r")


def discover_windows_com_ports() -> list[str]:
    """Enumerate active COM ports from Windows Registry ``HARDWARE\\DEVICEMAP\\SERIALCOMM``."""
    if sys.platform != "win32":
        return []
    import winreg

    ports: list[str] = []
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DEVICEMAP\SERIALCOMM") as key:
            idx = 0
            while True:
                try:
                    _, val, _ = winreg.EnumValue(key, idx)
                    if isinstance(val, str) and val.upper().startswith("COM"):
                        ports.append(val.upper())
                    idx += 1
                except OSError:
                    break
    except OSError:
        pass
    return sorted(set(ports))


class _WinDCB(ctypes.Structure):
    _fields_ = [
        ("DCBlength", ctypes.c_uint32),
        ("BaudRate", ctypes.c_uint32),
        ("flags", ctypes.c_uint32),
        ("wReserved", ctypes.c_uint16),
        ("XonLim", ctypes.c_uint16),
        ("XoffLim", ctypes.c_uint16),
        ("ByteSize", ctypes.c_uint8),
        ("Parity", ctypes.c_uint8),
        ("StopBits", ctypes.c_uint8),
        ("XonChar", ctypes.c_char),
        ("XoffChar", ctypes.c_char),
        ("ErrorChar", ctypes.c_char),
        ("EofChar", ctypes.c_char),
        ("EvtChar", ctypes.c_char),
        ("wReserved1", ctypes.c_uint16),
    ]


class _WinCommTimeouts(ctypes.Structure):
    _fields_ = [
        ("ReadIntervalTimeout", ctypes.c_uint32),
        ("ReadTotalTimeoutMultiplier", ctypes.c_uint32),
        ("ReadTotalTimeoutConstant", ctypes.c_uint32),
        ("WriteTotalTimeoutMultiplier", ctypes.c_uint32),
        ("WriteTotalTimeoutConstant", ctypes.c_uint32),
    ]


class WindowsSerialChannel(_FramedChannelMixin):
    """Zero-dependency Win32 ``kernel32`` COM serial channel for Windows hosts."""

    GENERIC_READ_WRITE = 0xC0000000
    OPEN_EXISTING = 3
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

    def __init__(
        self,
        port: str | None = None,
        *,
        timeout: float = 120.0,
        baseline_ports: set[str] | None = None,
    ) -> None:
        if sys.platform != "win32":
            raise RuntimeError("WindowsSerialChannel requires Windows")
        self.k32 = ctypes.windll.kernel32
        deadline = time.monotonic() + timeout
        chosen = None
        while True:
            if port:
                candidates = [port.upper()]
            else:
                now_ports = discover_windows_com_ports()
                if baseline_ports:
                    diff = [p for p in now_ports if p not in baseline_ports]
                    candidates = diff or now_ports
                else:
                    candidates = now_ports
            if len(candidates) > 1 and not port:
                raise ValueError(f"Multiple Windows COM ports ({', '.join(candidates)}); pass --port COMx.")
            if candidates:
                chosen = candidates[0]
                break
            if time.monotonic() >= deadline:
                raise TimeoutError("Timed out waiting for tablet USB COM port on Windows.")
            time.sleep(1.0)

        dev_path = chosen if chosen.startswith("\\\\.\\") else f"\\\\.\\{chosen}"
        self.k32.CreateFileW.restype = ctypes.c_void_p
        handle = self.k32.CreateFileW(
            ctypes.c_wchar_p(dev_path),
            ctypes.c_uint32(self.GENERIC_READ_WRITE),
            ctypes.c_uint32(0),
            None,
            ctypes.c_uint32(self.OPEN_EXISTING),
            ctypes.c_uint32(0),
            None,
        )
        if handle in (None, 0, self.INVALID_HANDLE_VALUE):
            err = ctypes.GetLastError()
            raise OSError(f"Failed to open Windows serial port {chosen} (WinError {err})")
        self.handle = ctypes.c_void_p(handle)

        dcb = _WinDCB()
        dcb.DCBlength = ctypes.sizeof(_WinDCB)
        if not self.k32.GetCommState(self.handle, ctypes.byref(dcb)):
            self.close()
            raise OSError(f"GetCommState failed on {chosen}")
        dcb.BaudRate = 115200
        dcb.flags = 0x0001 | 0x0010 | 0x1000  # fBinary | fDtrControl=ENABLE | fRtsControl=ENABLE
        dcb.ByteSize = 8
        dcb.Parity = 0
        dcb.StopBits = 0
        if not self.k32.SetCommState(self.handle, ctypes.byref(dcb)):
            self.close()
            raise OSError(f"SetCommState failed on {chosen}")

        timeouts = _WinCommTimeouts(50, 0, 250, 0, 5000)
        self.k32.SetCommTimeouts(self.handle, ctypes.byref(timeouts))
        self.partial = b""
        self.lines: deque[bytes] = deque()
        self.sequence = 0

    def close(self) -> None:
        if getattr(self, "handle", None) is not None and self.handle.value:
            self.k32.CloseHandle(self.handle)
            self.handle = ctypes.c_void_p(0)

    def _write_all(self, data: bytes, deadline: float) -> None:
        view = memoryview(data)
        written = ctypes.c_uint32(0)
        while view:
            if time.monotonic() >= deadline:
                raise TimeoutError("Windows COM write timed out")
            chunk = bytes(view[:65536])
            ok = self.k32.WriteFile(
                self.handle,
                ctypes.c_char_p(chunk),
                ctypes.c_uint32(len(chunk)),
                ctypes.byref(written),
                None,
            )
            if not ok:
                raise OSError(f"WriteFile failed (WinError {ctypes.GetLastError()})")
            view = view[written.value :]

    def _read_line(self, deadline: float) -> bytes:
        buf = ctypes.create_string_buffer(65536)
        got = ctypes.c_uint32(0)
        while not self.lines:
            if time.monotonic() >= deadline:
                raise TimeoutError("Windows COM read timed out")
            ok = self.k32.ReadFile(self.handle, buf, ctypes.c_uint32(len(buf)), ctypes.byref(got), None)
            if not ok:
                raise ConnectionError(f"ReadFile failed (WinError {ctypes.GetLastError()})")
            if got.value == 0:
                continue
            chunk = buf.raw[: got.value]
            *complete, self.partial = (self.partial + chunk).split(b"\n")
            self.lines.extend(complete)
        return self.lines.popleft().rstrip(b"\r")


class TcpCommandChannel(_FramedChannelMixin):
    """TCP socket command channel (`tcp://host:port`) for maintenance RAM boots or test harnesses."""

    def __init__(self, host: str, port: int, *, timeout: float = 60.0) -> None:
        deadline = time.monotonic() + timeout
        last_err: Exception | None = None
        while True:
            try:
                self.sock = socket.create_connection((host, port), timeout=5.0)
                self.sock.setblocking(False)
                break
            except OSError as exc:
                last_err = exc
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"Timed out connecting to {host}:{port}: {last_err}") from None
                time.sleep(1.0)
        self.partial = b""
        self.lines: deque[bytes] = deque()
        self.sequence = 0

    def close(self) -> None:
        if getattr(self, "sock", None) is not None:
            self.sock.close()
            self.sock = None

    def _write_all(self, data: bytes, deadline: float) -> None:
        view = memoryview(data)
        while view:
            rem = max(0.0, deadline - time.monotonic())
            if not select.select([], [self.sock], [], rem)[1]:
                raise TimeoutError("TCP write timed out")
            sent = self.sock.send(view)
            view = view[sent:]

    def _read_line(self, deadline: float) -> bytes:
        while not self.lines:
            rem = max(0.0, deadline - time.monotonic())
            if not select.select([self.sock], [], [], rem)[0]:
                raise TimeoutError("TCP read timed out")
            chunk = self.sock.recv(1 << 20)
            if not chunk:
                raise ConnectionError("TCP command channel closed")
            *complete, self.partial = (self.partial + chunk).split(b"\n")
            self.lines.extend(complete)
        return self.lines.popleft().rstrip(b"\r")


def open_command_channel(
    port: str | None = None,
    *,
    timeout: float = 120.0,
    serial: str | None = None,
    baseline_win_ports: set[str] | None = None,
):
    """Open the appropriate tablet command channel across Linux, macOS, Windows, or TCP."""
    if port and port.startswith("tcp://"):
        host_port = port[len("tcp://") :]
        host, sep, p_str = host_port.rpartition(":")
        if not sep:
            raise ValueError(f"expected tcp://HOST:PORT, got {port!r}")
        return TcpCommandChannel(host.strip("[]"), int(p_str), timeout=timeout)
    if sys.platform == "win32":
        return WindowsSerialChannel(port=port, timeout=timeout, baseline_ports=baseline_win_ports)
    return PosixSerialChannel(port=port, timeout=timeout, serial=serial)


class LocalTabletShell:
    """Direct local execution channel when running inside the tablet RAM installer (or test fixtures)."""

    def __init__(self, root: Path | str = "/") -> None:
        self.root = Path(root)

    def path(self, target: str | Path) -> Path:
        p = Path(target)
        if self.root == Path("/") or p == self.root or self.root in p.parents:
            return p
        return self.root / str(target).lstrip("/")

    def close(self) -> None:
        pass

    def run(
        self,
        command: str,
        *,
        timeout: float = 600.0,
        label: str | None = None,
        data: bytes | None = None,
        quiet: bool = False,
    ) -> str:
        if not quiet:
            print("LOCAL " + (label or command), flush=True)
        res = subprocess.run(
            ["sh", "-c", command],
            input=data,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
        )
        out = res.stdout
        if data is not None and out.startswith(b"READY\n"):
            out = out[len(b"READY\n") :]
        text = out.decode("utf-8", errors="replace").strip()
        if res.returncode != 0:
            raise RuntimeError(text or f"local command failed ({res.returncode}): {command}")
        return text

    def download(self, remote: str, local: Path | str, *, overwrite: bool = False) -> Path:
        local_p = Path(local)
        local_p.parent.mkdir(parents=True, exist_ok=True)
        mode = "wb" if overwrite else "xb"
        with self.path(remote).open("rb") as src, local_p.open(mode) as dst:
            shutil.copyfileobj(src, dst, UPLOAD_CHUNK)
            dst.flush()
            os.fsync(dst.fileno())
        return local_p

    def upload(self, local: Path | str, remote: str, *, progress_cb=None) -> str:
        local_p = Path(local)
        dst_p = self.path(remote)
        dst_p.parent.mkdir(parents=True, exist_ok=True)
        size = local_p.stat().st_size
        h = hashlib.sha256()
        sent = 0
        with local_p.open("rb") as src, dst_p.open("wb") as dst:
            while chunk := src.read(UPLOAD_CHUNK):
                h.update(chunk)
                dst.write(chunk)
                sent += len(chunk)
                if progress_cb:
                    progress_cb(sent, size)
            dst.flush()
            os.fsync(dst.fileno())
        return h.hexdigest()

    def stream_to_block(
        self,
        local: Path | str,
        remote_dev: str,
        *,
        is_zstd: bool = False,
        expected_raw_bytes: int | None = None,
        expected_raw_sha256: str | None = None,
        progress_cb=None,
    ) -> dict:
        local_p = Path(local)
        dst_p = self.path(remote_dev)
        raw_written = 0
        h_written = hashlib.sha256()
        if not is_zstd:
            total = local_p.stat().st_size
            with local_p.open("rb") as src, dst_p.open("r+b" if dst_p.exists() else "wb") as dst:
                while chunk := src.read(UPLOAD_CHUNK):
                    dst.write(chunk)
                    h_written.update(chunk)
                    raw_written += len(chunk)
                    if progress_cb:
                        progress_cb(raw_written, total)
                dst.flush()
                os.fsync(dst.fileno())
        else:
            zstd_bin = shutil.which("zstd")
            if not zstd_bin:
                raise RuntimeError("zstd binary required to decompress .zst payload on tablet")
            proc = subprocess.Popen([zstd_bin, "-dc", str(local_p)], stdout=subprocess.PIPE)
            assert proc.stdout is not None
            try:
                with dst_p.open("r+b" if dst_p.exists() else "wb") as dst:
                    while chunk := proc.stdout.read(UPLOAD_CHUNK):
                        dst.write(chunk)
                        h_written.update(chunk)
                        raw_written += len(chunk)
                        if progress_cb:
                            tot = expected_raw_bytes or raw_written
                            progress_cb(min(raw_written, tot), tot)
                    dst.flush()
                    os.fsync(dst.fileno())
            finally:
                if proc.wait() != 0:
                    raise RuntimeError(f"zstd -dc failed on {local_p}")

        check_len = expected_raw_bytes or raw_written
        got_sha = ""
        if expected_raw_sha256:
            h_read = hashlib.sha256()
            rem = check_len
            with dst_p.open("rb") as f:
                while rem > 0:
                    c = f.read(min(UPLOAD_CHUNK, rem))
                    if not c:
                        break
                    h_read.update(c)
                    rem -= len(c)
            got_sha = h_read.hexdigest()
            if got_sha != expected_raw_sha256:
                raise RuntimeError(
                    f"Local block read-back SHA-256 mismatch on {remote_dev}: expected {expected_raw_sha256}, got {got_sha}"
                )
        return {"bytes_written": raw_written, "sha256": got_sha or h_written.hexdigest()}

    def reboot_bootloader(self) -> None:
        self.run("sync", quiet=True)
