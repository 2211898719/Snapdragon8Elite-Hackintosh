# Roadmap — `v13.19` & Beyond

---

## Milestone `v13.19` — Unified Stability, Media, Bluetooth, Storage & Camera Release

User-approved scope (all items merged cleanly into one verified `v13.19` cycle):

| Workstream | Scope & Deliverables | Acceptance Gate |
|---|---|---|
| **W1: Auth & Password Prompt Loop** | Fix `KeyStoreStandIn.cpp` `piano-aks-ui=1` Path C to refuse `coreautha` / `coreauthd` / `SecurityAgent` (`kIOReturnNotReady`), keeping Control Center/Widgets active; ensure seed script includes `;DisabledTags;SecureToken`. | Unlocking System Settings lock / Privacy & Security toggles accepts password on first try with no MKB `-536870212` errors. |
| **W2: Bluetooth Path A + Accessibility** | Extract stock `26C5035r` thin `arm64e` `bluetoothd` (`sha256: 82e244d5...`) outside Git; apply `native_macos27.py`; cross-compile `QcaBTType0.dylib`, `BlueTool`, `piano-bt-runtime-mount`; extend `sign_macho_4k.py` with XML/DER entitlements; deploy 9 files to persistent Data + update `trustcache`; add `piano-bt=5 piano-bt-delay=60`. | Bluetooth powers on; `codesign --verify --strict` passes; Accessibility pane opens instantaneously (`+[HCUtilities supportsLEA2]` unblocked); `0` hung `SPBluetoothDataType` processes. |
| **W3: APFS Volume Group (`.pkg` + Storage)** | Implement Droid-VM P1+P2: set `Data` (`disk3s1`) role `D`, create merged `PianoSystem` (`-role S -groupWith disk3s1`), keep `PianoOS`/`PianoSystemOS` untouched for rollback, add ~40-line backwards-compatible XNU boot patch. | `diskutil apfs listVolumeGroups` shows `PianoSystem+Data`; `.pkg` `rootVolumeOnly="true"` (`RecognizeMe-1.3.0.pkg`) passes `-volinfo` & installs; Storage "macOS / System Data" finishes calculating. |
| **W4: CPU & Power Hot-Path Fixes** | Short-circuit unchanged `Ktz8866` code & remove per-apply 16-read `checkFullPwm()`; fix `PianoA830` `PianoThermal` `OSDictionary*` leak + log spam; optimize `PianoVideo` WC/TLB copies, drop per-frame double SHA-256 & 1000+ `IOLog`/s. | `NativeGopDisplay` + `PianoVideo` + `PianoA830` host tests pass; measurable drop in idle & 1080p/4K playback `kernel_task` CPU. |
| **W5: 2K/4K Video & Codecs** | Enable 684 MiB mixed HEVC arena for 2K/4K `hvc1`/`hev1` P010 & restore Safari HEVC; widen `PianoVideoAVC.h` 2K/4K + `refs <= 16`; port `vp09` (4K60 P010) from `UniXNU-sheng`; run AV1 Gate A (`VTPV` `decs`) + Gate B (`vpu35_4v.mbn` single-frame submit). | `VTIsHardwareDecodeSupported` reports `true` for `avc1`, `hvc1`, `hev1`, `vp09`; 2K/4K HEVC/H.264/VP9 hardware decode confirmed on tablet; definitive empirical verdict on AV1 hardware decode. |
| **W6: Native Dual CSI Camera** | Enable `piano-camera=5 piano-camera-pattern=0`; cross-compile `piano-camera-grab` + `PianoCamera.app`/`.systemextension`; implement version-locked `26C5035r` `sysextd` `text_fixups` patch for zero-cert Linux `CMIOExtension` (with optional `.p12` `rcodesign` support). | `piano-camera-grab both` captures rear `S5KJN1` & front `OV32D40` images; Photo Booth / QuickTime / browser list and stream native camera. |
| **W7: Release Packaging** | Build & verify both `120hz` & `60hz` RAM images (`verify-ram-images.py build-A-bundled.json`), preserve `PianoTouch.o` calibration & `PIANO_DATA_PERSIST=2`, pull to `out/releases/v13.19/` with SHA-256 verification. | Exact SHA-256 match Debian <-> Windows; zero regressions on touch, keyboard, Wi-Fi, 120 Hz scanout. |

---

## Backlog (`v13.20+`)

- **Metal Compute Camera ISP**: Move `CameraIsp.h` quad-average demosaic from CPU (`73–143 ms`) to Adreno 830 Metal compute to deliver 1080p/1440p30 video calls without increasing DMA buffer sizes (`docs/drivers/camera-raw-isp.md`).
- **Iris Hardware Video Encode (`B10` E2+)**: Expose `PianoVideo` H.264/HEVC encoder path to `VideoToolbox` `encs`.
- **USB-C Host Mode / OTG (`B7`)**: Complete `PianoXhciHost` IRQ re-registration, SC8541 5 V reverse VBUS boost, and `UVCAssistant` testing.
- **Full APFS Aux Volumes (Droid-VM P5)**: Optional `Preboot`/`VM`/`Update`/`xART` volumes if needed for OS-level installers.
