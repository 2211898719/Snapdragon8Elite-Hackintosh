<p align="center">
  <img src="docs/assets/header.webp" alt="Snapdragon8Elite-Hackintosh" width="100%">
</p>

<h1 align="center">Snapdragon8Elite-Hackintosh</h1>

<p align="center">
  <b>macOS 27 booting straight from UEFI on a Snapdragon 8 Elite tablet — native, zero-translation Metal</b><br>
  Xiaomi Pad 8 Pro · SM8750 · 8-core Oryon · Adreno 830 · macOS 27.3 (26C5035r)
</p>

<p align="center">
  <a href="README.md">简体中文</a> · <a href="README.zh-TW.md">繁體中文</a> · <b>English</b>
</p>

<p align="center">
  <a href="docs/zh-CN/install.md">安装教程</a> ·
  <a href="docs/zh-CN/benchmarks.md">Benchmarks</a> ·
  <a href="docs/reproducible-build/PLAN.md">Reproducible build</a> ·
  <a href="CONTRIBUTING.md">Contributing</a>
</p>

---

> [!WARNING]
> This project is still experimental and is provided as is. A failed flash or boot can leave your device temporarily unbootable or damage your data, so back up first and only try it on a device you can afford to risk. This is independent, non-profit, open-source community work with no official connection to Apple, Qualcomm or Xiaomi. The repository contains no Apple system files and no Qualcomm or Xiaomi firmware.

## What is it

Snapdragon8Elite-Hackintosh runs macOS 27 **directly on a Snapdragon 8 Elite (SM8750) tablet**: no virtual machine, no Linux host.

```
fastboot boot (testing)  ──► RAM image (UEFI FD + k27 kernel + ADT + payload)
                              │
                              ▼
                         DarwinBoot ──► XNU (EL1) + native drivers

Disk install            ──► ABL → BootShim + UniXNU FD → boot menu (unixnu.toml)
                              │
                              ▼
                         ESP partition payload ──► DarwinBoot ──► XNU (EL1) + native drivers
```

The kernel is the k27 port of Apple's open-source XNU (xnu-12377 + patches 0001–0076), built from the `UniXNU-xiaomipad8pro` source tree (`5ba8df86`). The driver base comes from `lenzhang/UniXNU-xiaomipad8pro`; this project adds the Native Metal V2 zero-translation GPU path (AIR → NIR → IR3 → PM4), the BO/fence closure, full Bluetooth and three-system switching on top. All kexts are linked into a Kernel Collection together with the kexts shipped with macOS 27.3.

**GPU zero translation** is the core of this project: AIR → NIR → IR3 → PM4 are compiled directly to native Adreno 830 instructions, with no Turnip/Vulkan translation layer. Desktop compositing and the system run directly on the native driver.

## Benchmarks (Geekbench 7, same Xiaomi Pad 8 Pro)

| Item | macOS 27.3 (this project, native zero-translation) | Debian Linux (same device) | Windows (same device, documentation reference) |
| --- | ---: | ---: | ---: |
| CPU single-core | **2,479** | 2,639 | 2,350 |
| CPU multi-core | **8,717** | 9,326 | 9,000 |
| GPU Metal | **12,095** | — | 18,800 |

On fix13 the GPU Metal score was 12,022 with all 11 subtests passing. The highest translation-path score on record is 14,387, but the main line stays native zero-translation. Scores will be re-run on the final release. Methodology and per-version optimization notes are in [Benchmarks](docs/zh-CN/benchmarks.md).

## Hardware support

| Feature | Status | Notes |
| --- | :---: | --- |
| Oryon CPU (8 cores) | ✅ | Full SMP, Android-aligned frequency curve, TSENS thermal throttling |
| Adreno 830 native Metal (zero translation) | ✅ | Native Metal V2 desktop compositing and system rendering (AIR → NIR → IR3 → PM4, no Turnip/Vulkan translation layer), 4 KiB paged VRAM and 4 GiB client window |
| Built-in display 120 Hz | ✅ | 120 Hz refresh rate, Night Shift (DSPP PCC), auto brightness, native screenshots |
| UFS storage / APFS | ✅ | Boots and persistent installs from built-in UFS, Data volume preserved, concurrent read/write and write-back acceleration |
| Touchscreen | ✅ | Native built-in multi-touch gestures (tap, long-press, scroll, pinch zoom, rotate, palm rejection), bound to the built-in display |
| Keyboard cover / trackpad | ✅ | Native typing and trackpad, usable in the login window and boot menu |
| Wi-Fi | ✅ | Auto-connect on boot, toggle control, automatic reconnect |
| Bluetooth | ✅ | Bluetooth keyboard, mouse/trackpad, headphone/speaker audio, phone pairing |
| AirDrop / Handoff | ✅ | AirDrop (AWDL) bidirectional transfer, Handoff and other Apple ecosystem features |
| Speakers / microphone | ✅ | Stock Dolby audio output, built-in microphone (with RNNoise noise reduction) and active full-duplex |
| Battery / charging | ✅ | Battery and charging status, about 22.5 W fast charging with the stock Xiaomi 67W charger, 80% charge limit supported |
| Camera | ✅ | Photo Booth front-camera live preview, front and rear video recording |
| Hardware video decoding | ✅ | Iris video core H.264 / HEVC hardware decoding (smooth Safari, QuickTime, Chrome playback) |
| Safari / Chrome GPU acceleration | ✅ | Parameter-free WebGL 2 and WebGPU (Adreno 830 hardware adaptation) |
| Multi-system switching (Android / macOS / Debian) | ✅ | UniXNU boot menu three-system switching (reserved Windows partition untouched) |
| Third-party Metal app compatibility | 🔧 | Some apps (Maps, Torchlight II) still have black-screen windows being fixed |
| Hardware video encoding (Iris VPU) | 🔧 | 480p / 1080p H.264 hardware encoding self-tests pass; system-level integration in debugging |
| USB host / OTG | 🔧 | Controller starts; VBUS power and device enumeration in debugging |
| External display (USB-C DP) | 🔧 | In debugging |
| Auto-rotation | 🔧 | Accelerometer data flows; everyday auto-rotation in debugging |
| Sleep and wake | ⏳ | Cover and power-key policies in place; physical hardware verification pending |
| FaceTime | ⏳ | Camera and microphone permissions ready; video-call preview pending verification |

✅ Verified on real hardware · 🔧 In debugging · ⏳ To be verified. Verified only on the Xiaomi Pad 8 Pro (stock ROM OS3.0.303.0 / OS4.0.5); 144 Hz, fingerprint and NPU are not supported.

## Quick start

Full steps are in the **[Installation guide](docs/zh-CN/install.md)**. Roughly:

1. Run [`tools/doctor.sh`](tools/doctor.sh) to check the environment and input hashes.
2. Extract Apple / Qualcomm files yourself from a macOS IPSW you download and from your own device's stock partitions (this repository does not distribute them).
3. Generate a unique identity for this machine with [`tools/gen-identity.py`](tools/gen-identity.py) ([Direct download](https://github.com/mccding/Snapdragon8Elite-Hackintosh/raw/main/tools/gen-identity.py)) (serial number, MAC prefix and platform UUID).
4. Run [`tools/install-volatile.py`](tools/install-volatile.py) ([Direct download](https://github.com/mccding/Snapdragon8Elite-Hackintosh/raw/main/tools/install-volatile.py)): auto-detects 12 / 16 / 24 GB RAM, verifies SHA-256, and prints the exact `fastboot boot` command.
5. Test first with `fastboot boot` (RAM boot, no UFS writes).

`build.sh`, `verify.sh` and the containerized build are in progress — see [docs/reproducible-build/PLAN.md](docs/reproducible-build/PLAN.md).

> [!IMPORTANT]
> Every device must generate its own identity with `gen-identity.py`. Never copy someone else's `config/machine.env`, and never commit your own (it is mode 0600 and excluded by `.gitignore`).

## Repository layout

| Path | Contents |
| --- | --- |
| [`tools/`](tools/) | Build and verification tools: [`doctor.sh`](tools/doctor.sh), [`gen-identity.py`](tools/gen-identity.py) ([Direct download](https://github.com/mccding/Snapdragon8Elite-Hackintosh/raw/main/tools/gen-identity.py)), [`install-volatile.py`](tools/install-volatile.py), [`repro-check.py`](tools/repro-check.py) ready; `build.sh` / `verify.sh` in progress |
| [`docs/`](docs/) | Documentation: installation guide, benchmarks, reproducible-build plan and evidence |
| [`config/`](config/) | Per-machine config template (`machine.env.example`) |
| [`reviews/`](reviews/) | Review records |
| [`refs/INDEX.md`](refs/INDEX.md) | Pinned upstream reference snapshot index |
| [`src/UniXNU-xiaomipad8pro/`](src/UniXNU-xiaomipad8pro/) | Device source (submodule, full history kept) |
| `out/` | Build output (not committed) |

## Contributing

Feedback goes through [GitHub Issues](https://github.com/mccding/Snapdragon8Elite-Hackintosh/issues) and contributions through pull requests. Every PR must pass `doctor.sh → build.sh → verify.sh`, update `inventory.json`, pass `tools/repro-check.py`, and contain no binaries or personal data; device-related changes must attach RAM-boot test evidence. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Credits

This project stands on the shoulders of these open-source projects (alphabetical): [AFK-surf/xnulinux](https://github.com/AFK-surf/xnulinux) (XNU/Linux boot and kernel reference), [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) (Apple open-source XNU), [Droid-VM/macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM) (k27 kernel, KC toolchain, and seed lineage), [gdsjzh/SnapMetal](https://github.com/gdsjzh/SnapMetal) (native zero-translation Metal reference), [IssacL04/UniXNU-sm8750-common](https://github.com/IssacL04/UniXNU-sm8750-common) (Sm8750Platform kits), [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) (device source base), [mesa/mesa](https://gitlab.freedesktop.org/mesa/mesa) (freedreno / ir3 / adreno_pm4 design reference), [mccding/UniXNU-sheng](https://github.com/mccding/UniXNU-sheng) (UniXNU-sheng branch reference), [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) (UEFI firmware framework), [ry-diffusion/Crimson](https://github.com/ry-diffusion/Crimson) (GPU / shader pipeline reference), [slwyts/Project-SunUEFI](https://github.com/slwyts/Project-SunUEFI) (SunUEFI boot and partition naming origin), [Snapintosh/air2ir3](https://github.com/Snapintosh/air2ir3) (AIR → IR3 shader compilation reference), [Snapintosh/SnapAdreno](https://github.com/Snapintosh/SnapAdreno) (Adreno driver reference), [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh) (`gen-identity.py` and document format reference), [torvalds/linux](https://github.com/torvalds/linux) (`drm/msm` / `dma-buf` / `fastrpc` design reference), [UniXNU](https://github.com/UniXNU/UniXNU) (organization: UniXNU, NativeMetal, Ath12kWifi, DarwinBoot, ArmDTPlatform, AdrenoMetal, GopFramebuffer, UniXNU-sm8550-common), [u0er/Unixnu-WCN7860-WiFiDriver](https://github.com/u0er/Unixnu-WCN7860-WiFiDriver) (WCN7860 Wi-Fi driver reference), [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) (Adreno 830 / SM8750 reference), [yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline) (mainline Linux kernel reference), [zheznanohana/nekodrop](https://github.com/zheznanohana/nekodrop) (AirDrop / AWDL protocol reference), and all contributors. Full list: `refs/INDEX.md`.

## License

This project's original code is released under the [MIT License](LICENSE); third-party code is described in [NOTICE](NOTICE). Each source file follows the license in its header.

## Donation

If this project helps you, consider buying the author a coffee:

<p align="center">
  <img src="docs/assets/wechat-donate.png" width="200" alt="WeChat Pay"><br>
  WeChat Pay
</p>
