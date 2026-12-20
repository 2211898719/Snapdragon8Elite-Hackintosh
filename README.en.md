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
  <a href="docs/testkit/FEASIBILITY.md">Test kit feasibility</a> ·
  <a href="CONTRIBUTING.md">Contributing</a>
</p>

---

> [!WARNING]
> This project is still experimental and is provided as is. A failed flash or boot can leave your device temporarily unbootable or damage your data, so back up first and only try it on a device you can afford to risk. This is independent, non-profit, open-source community work with no official connection to Apple, Qualcomm or Xiaomi. The repository contains no Apple system files and no Qualcomm or Xiaomi firmware.

## What is it

Snapdragon8Elite-Hackintosh runs macOS 27 **directly on a Snapdragon 8 Elite (SM8750) tablet**: no virtual machine, no Linux host.

There are two boot paths:

- **RAM boot (preferred for testing)**: `fastboot boot` loads a RAM image (UEFI FD + k27 kernel `kernel-k273-v13.21-fix13-native.macho` + ADT + payload) into DarwinBoot and then the kernel, without writing to UFS.
- **Disk install**: the UEFI FD boot menu (`unixnu.toml`: macOS / HyperOS / Linux / Reboot to Bootloader) reads the payload from the ESP partition (partition 37), then DarwinBoot starts the kernel.

The kernel is the k27 port of Apple's open-source XNU (xnu-12377 + patches 0001–0076), built from the `UniXNU-xiaomipad8pro` source tree (`5ba8df86`). The driver base comes from `lenzhang/UniXNU-xiaomipad8pro`; this project adds the Native Metal V2 zero-translation GPU path, the BO/fence closure, Bluetooth, multi-system switching and more on top. All kexts are linked into a Kernel Collection together with the kexts shipped with macOS 27.3.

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
| Oryon CPU (8 cores) | ✅ | Full SMP |
| Adreno 830 native Metal (zero translation) | ✅ | Desktop compositing and the system run directly on the native driver |
| Third-party Metal app compatibility | 🔧 | Maps, Torchlight and similar apps are being fixed |
| Built-in display 120 Hz | ✅ | 120 Hz refresh rate |
| UFS / APFS persistent install | ✅ | macOS partition + persistent Data store |
| Touchscreen | ✅ | |
| Keyboard cover / trackpad | ✅ | |
| Wi-Fi | ✅ | |
| Bluetooth | ✅ | Keyboard, mouse, headphone/speaker audio, phone pairing |
| AirDrop / Handoff | ✅ | |
| Speakers / microphone | ✅ | |
| Battery / charging | ✅ | Stock Xiaomi 67W charger at about 22.5 W, 80% charge limit |
| Camera | ✅ | |
| Hardware video decoding | ✅ | |
| Safari / Chrome GPU acceleration (WebGL 2 / WebGPU) | ✅ | |
| Multi-system switching (Android / macOS / Debian) | ✅ | |
| Hardware video encoding, USB host/OTG, external display, auto-rotation | 🔧 | In debugging |
| Sleep and wake, FaceTime | ⏳ | To be verified |

✅ Verified on real hardware · 🔧 In debugging · ⏳ To be verified. Verified only on the Xiaomi Pad 8 Pro (stock ROM OS3.0.303.0 / OS4.0.5); 144 Hz, fingerprint and NPU are not supported.

## Quick start

The reproducible build is not ready yet; the scripts are being prepared — see [docs/reproducible-build/PLAN.md](docs/reproducible-build/PLAN.md). The planned flow:

1. Run `tools/doctor.sh` to check the environment and input hashes.
2. Extract Apple / Qualcomm files yourself from a macOS IPSW you download and from your own device's stock partitions (this repository does not distribute them).
3. Generate a unique identity for this machine with `tools/gen-identity.py`.
4. `tools/build.sh --profile fix14-21g-ws-on` to build the image.
5. `tools/verify.sh --profile fix14-21g-ws-on` to verify component hashes.
6. Test first with `fastboot boot` (RAM boot, no UFS writes).

> [!IMPORTANT]
> Every device must generate its own identity with `gen-identity.py`. Never copy someone else's `config/machine.env`, and never commit your own (it is mode 0600 and excluded by `.gitignore`).

## Repository layout

| Path | Contents |
| --- | --- |
| `src/UniXNU-xiaomipad8pro/` | Device source (submodule, full history kept) |
| `docs/` | Documentation: benchmarks, build plan, handoffs and evidence |
| `tools/` | Build and verification tools (`doctor.sh`, `build.sh`, `verify.sh` being prepared; `repro-check.py` ready) |
| `reviews/` | Review records |
| `refs/` | Pinned upstream reference snapshots (see `refs/INDEX.md`) |
| `telemetry/` | On-device benchmark and telemetry logs (local evidence, not committed) |
| `out/` | Build output (not committed) |

## Contributing

Feedback goes through [GitHub Issues](https://github.com/mccding/Snapdragon8Elite-Hackintosh/issues) and contributions through pull requests. Every PR must pass `doctor.sh → build.sh → verify.sh`, update `inventory.json`, pass `tools/repro-check.py`, and contain no binaries or personal data; device-related changes must attach RAM-boot test evidence. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Credits

This project stands on the shoulders of these open-source projects (alphabetical):

- [AFK-surf/xnulinux](https://github.com/AFK-surf/xnulinux) — XNU/Linux boot and kernel reference
- [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) — Apple open-source XNU (k27 kernel base)
- [Droid-VM/macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM) — k27 kernel, KC toolchain, and seed lineage
- [gdsjzh/SnapMetal](https://github.com/gdsjzh/SnapMetal) — native zero-translation Metal reference
- [IssacL04/UniXNU-sm8750-common](https://github.com/IssacL04/UniXNU-sm8750-common) — Sm8750Platform kits
- [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) — Xiaomi Pad 8 Pro device source base
- [mesa/mesa](https://gitlab.freedesktop.org/mesa/mesa) — freedreno / ir3 / adreno_pm4 design reference
- [mccding/UniXNU-sheng](https://github.com/mccding/UniXNU-sheng) — UniXNU-sheng branch reference
- [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) — UEFI firmware framework
- [ry-diffusion/Crimson](https://github.com/ry-diffusion/Crimson) — GPU / shader pipeline reference
- [slwyts/Project-SunUEFI](https://github.com/slwyts/Project-SunUEFI) — SunUEFI boot and partition naming origin
- [Snapintosh/air2ir3](https://github.com/Snapintosh/air2ir3) — AIR → IR3 shader compilation reference
- [Snapintosh/SnapAdreno](https://github.com/Snapintosh/SnapAdreno) — Adreno driver reference
- [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh) — `gen-identity.py` and document format reference
- [torvalds/linux](https://github.com/torvalds/linux) — `drm/msm` / `dma-buf` / `fastrpc` design reference
- [UniXNU](https://github.com/UniXNU/UniXNU) — organization: UniXNU, NativeMetal, Ath12kWifi, DarwinBoot, ArmDTPlatform, AdrenoMetal, GopFramebuffer, UniXNU-sm8550-common
- [u0er/Unixnu-WCN7860-WiFiDriver](https://github.com/u0er/Unixnu-WCN7860-WiFiDriver) — WCN7860 Wi-Fi driver reference
- [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) — Adreno 830 / SM8750 reference
- [yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline) — mainline Linux kernel reference
- [zheznanohana/nekodrop](https://github.com/zheznanohana/nekodrop) — AirDrop / AWDL protocol reference

And all contributors. Full list: `refs/INDEX.md`.

## License

This project's original code is released under the [MIT License](LICENSE); third-party code is described in [NOTICE](NOTICE). Each source file follows the license in its header.

## Donation

If this project helps you, consider buying the author a coffee:

<p align="center">
  <img src="docs/assets/wechat-donate.png" width="200" alt="WeChat Pay"><br>
  WeChat Pay
</p>
