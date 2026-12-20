# Reproducible build plan (TASK-REPRO-001)

Decided by the Lead on 2026-12-20, as delegated by the user.

**Goal.** Starting from an empty machine, with none of the existing Debian environment, any agent or person who follows this repository's instructions builds an image on the first try. The device-independent components of that image must be byte-identical to the published release.

**Source of truth.** The repository plus `build.lock.json` define the build. The tablet's Debian environment is no longer the reference.

## 1. Hard principles

1. **No implicit state.** Every input is either in the repository (directly or as a pinned submodule) or listed in `build.lock.json` with a SHA-256. Anything else does not exist for the build.
2. **No prebuilt objects.** Every `.o`, kext, KC, bundle and stand-in is compiled from source. Today's restore of `NativeUfs.o` from a backup is not allowed under this plan. The source and `Sm8750Platform` kits for that version must be recovered and added as a pinned submodule.
3. **One container.** All compiling, linking, signing, trustcache, seed staging and image packaging happen in one OCI image pinned by digest. It is built from the in-repo `container/Containerfile` with pinned package versions and toolchain source hashes. The host only needs Docker or Podman. It supports linux/arm64 and linux/amd64.
4. **One command.** `tools/doctor.sh` checks first, then `tools/build.sh --profile <profile>` builds, then `tools/verify.sh --profile <profile>` verifies. The process is non-interactive and requires no judgment calls.
5. **Fail before building.** `doctor.sh` checks every input hash, tool version, disk space, container digest and personal parameter before the build. Any failure prints the exact missing item and how to fix it, then stops. The build never fails halfway with an unclear cause.
6. **Nothing destructive.** The build writes only to `out/<profile>/<run-id>/`. It never cleans or overwrites existing artifacts elsewhere. Today a failed script deleted `NativeUfs.o`; that cannot happen under this plan.
7. **Determinism.** The build fixes `SOURCE_DATE_EPOCH`, uses a fixed in-container path (`/work`), sets `LC_ALL=C` and `TZ=UTC`, and passes `-ffile-prefix-map`. It sorts file inputs, embeds no timestamps or hostnames, uses deterministic ad-hoc signing, and runs compression and packaging with fixed parameters.
8. **Data store safety.** The store window is computed by the in-repo guard from the base seed identity. Profiles may only use known-good partition and LBA combinations. `--replace-data` and RELAYOUT can never be enabled by default and must not appear in any profile.

## 2. Three input classes

| Class | Examples | Source | Committed? |
|---|---|---|---|
| A. Open source | Device source (fork submodule), `Sm8750Platform` kits, NativeMetal/Mesa, k27-tree scripts, descriptors, kc-keep, bootargs profiles | Pinned git submodule or in-repo files | Yes |
| B. Proprietary, extracted by the user | Apple ipsw / kernel / base KC / dyld, Qualcomm GPU and DSP firmware, base seed | `tools/fetch/*.sh`: the ipsw is downloaded from Apple's official URL and the firmware is extracted from the user's own device or official OTA. Every item is verified against the lockfile SHA. | No. Only the SHA and the extraction method are committed. |
| C. Device-personal | Serial number, MLB, Wi-Fi/BT MAC, platform UUID | Existing installs: `tools/fetch/device-identity.sh` reads them from the user's own device into the uncommitted `local/identity.json`. First install: `tools/gen-identity.py`, ported from the X1 author's MIT tool, generates a random but correctly formatted identity into the uncommitted `config/machine.env` | No |

## 3. Profiles and verification

- `profiles/<name>.json` fixes the kernel, KC keep set, descriptors, bootargs, refresh rate (120Hz by default), store parameters and the source commits.
- The first profile is `fix14-21g-ws-on`, which must reproduce the current baseline. Each later fix gets its own new profile.
- `releases/<profile>/SHA256SUMS` lists the published hashes of the device-independent components: kernel, every kext, KC, GPU bundle with its CDHash, and trustcache module. `verify.sh` compares each one.
- Components that contain class C data, such as the ADT and the final image, are verified against the user's local identity using reproducible derivation rules. Their hashes are not compared across users.

## 4. Rules for agents

The new `AGENTS.md` for the open-source repository allows only `doctor.sh`, `build.sh` and `verify.sh`. Agents may not edit scripts, the lockfile or profiles. On failure, the agent reports the full `doctor.sh` or `build.sh` output and stops. Changes to the build environment go only through a lockfile or profile commit and must pass CI.

## 5. Acceptance criteria (all required)

1. **Clean-room reproduction.** On a new machine or VM with no existing Debian state, start from `git clone` plus class B and C extraction. The `fix14-21g-ws-on` build matches every component hash recorded for fix14-21g. Given the same personal inputs, the image SHA matches `7a925377…`. Differences must be resolved one by one before the criterion counts as met.
2. **Cross-host.** linux/arm64 and linux/amd64 produce the same component hashes.
3. **Cross-agent.** At least two different agents and models each read only the README and `AGENTS.md`, succeed on the first try, and pass `verify.sh`.
4. **CI.** GitHub Actions builds `fix14-21g-ws-on` in the container on every commit and compares hashes. The CI uses class B placeholders or a private cache; the cache is never made public. It must go green twice in a row.
5. **Device check.** The clean-room image passes an on-device smoke test using RAM boot only. The Data store must resume. The smoke test covers the desktop, Maps and Torchlight.

## 6. Phases

| Phase | Content | Timing |
|---|---|---|
| 0 | **Input inventory**, read-only. Starting from the fix14-21g image, trace every input to its exact file, hash, source and class (A/B/C). Mark every item that is untracked, missing from git, or only available as a backup. | Now, in parallel |
| 1 | Recover the sources for items that exist only as backups (NativeUfs and kits); commit or pin every class A item; write the lockfile | After this round of GPU fixes passes review |
| 2 | Containerfile plus `fetch/`, `doctor.sh`, `build.sh` and `verify.sh` | Phase 1 done |
| 3 | Clean-room reproduction of `fix14-21g-ws-on`, cross-host check, CI | Phase 2 done |
| 4 | Cross-agent acceptance and device smoke test | Phase 3 done |
| 5 | Open-source release (TASK-OSS-001) | After acceptance, with user confirmation |

During development, Debian on the tablet may still be used for fast iteration. However, any build that goes on the device, into a release, or into review must eventually be reproduced by the container path.

## 7. Keep the inventory in sync with every fix (user hard rule, 2026-12-20)

Each fix updates the reproducible build plan at the same time. Gaps must not wait until the open-source release to be found.

1. **Definition of done includes the inventory.** A delivery from any worker that changes source, scripts, configuration, descriptors, environment variables, toolchains, firmware, seeds or bootargs must update `docs/reproducible-build/inventory.json` and `INPUT-INVENTORY.md` in the same delivery. The update records the path, the old and new SHA, the source, the class and the status. A delivery without this update counts as incomplete, and the Lead does not accept it.
2. **No new untracked state.** Any new item marked untracked, backup-only or missing must name an owner and a recovery path in the same delivery. Also add it to the gap list.
3. **Machine check.** `tools/repro-check.py` compares the live sources and scripts on Debian and the MacBook against `inventory.json`, reporting files that changed but are unregistered and registered items whose hash does not match. A non-zero exit means fail. The Lead runs it before releasing tests, review or a device test. It becomes a required CI step after Phase 2.
4. **Review covers it.** The review packet includes the inventory diff for that fix. The reviewer checks that the inventory changes match the code changes.
5. **Profiles stay current.** Every image that goes onto the device gets a matching `profiles/<name>.json`. Its component hashes are recorded in `releases/<name>/SHA256SUMS`, even before the container exists.

## 8. Three-system switching must be reproducible (user requirement, 2026-12-20)

Three-system switching between Android, macOS and Debian is part of the release. Other users must be able to reproduce it from scratch. It is part of the TASK-REPRO-001 acceptance criteria.

1. **Inventory.** Add every component involved in switching to `inventory.json`:
   - the boot menu and UEFI side: menu and keyboard DXE, FD, ESP layout, boot entries;
   - how the ABL/fastboot entry is reached;
   - the UFS partition layout: the macos partition, the Debian rootfs, Android slots, and the Data store location;
   - the Debian installation: version, image source, package list, kernel/DTB;
   - the boot flags and sysctls for switching, and the `reboot` → fastboot behavior.
2. **Scripts.**
   - `tools/multiboot/detect-layout.py` is read-only. It detects the user's partition table and slots and refuses any layout it does not recognize.
   - `tools/multiboot/plan.py` generates the partitioning and write plan and shows it to the user for confirmation. It does not run anything.
   - `tools/multiboot/apply.sh` runs only after confirmation. It backs up the partition table and Android-critical partitions first, and every step has a rollback.
   - The Debian setup uses a fixed image or a debootstrap package list, with hashes registered in the inventory.
3. **Safety.** Android/userdata are never touched by default. Every UFS write first backs up the partition table and the affected partitions and verifies them by SHA-256 read-back. Writing to boot_a/boot_b, vendor_boot or init_boot is forbidden, matching the existing hard rule. `fastboot flash` never appears in scripts that end users run by default.
4. **Acceptance.** On a second Xiaomi Pad 8 Pro (OS3.0.303.0 or OS4.0.5), following only the repository docs, set up the three systems and switch between them: Android ↔ macOS ↔ Debian. All three boot normally, and Android user data is unaffected.
5. **Phase 0 extension.** `metal-refs` traces the implementation and inventory of switching on the user's current device, read-only. The output is the "multi-system switching" section of `INPUT-INVENTORY.md` plus a gap list.
