# 小米平板 8 Pro（SM8750）零 Mac 纯 Linux 从零构建与装机完整指南

本指南面向**仅有一台 Windows 电脑 + 一台已解锁 Bootloader 的小米平板 8 Pro** 的用户（**零 Mac、零 Xcode、零 Apple KDK、零虚拟机**），提供开箱即用、可逐行复制粘贴的端到端纯 Linux 构建与装机流程：

> **核心路线**：Windows 给平板划分区并引导双系统 Debian → 在平板 Debian（或任意 x86_64 / aarch64 Debian・Ubuntu 机器）安装完整构建环境 → 纯 Linux 提取 `MacOSX.sdk`、拆解官方 27.3 IPSW、制作 `systemos.img` / `scratch-data.img` / `root.img` 与独立 TrustCache → 纯 Linux 编译内核 / UEFI FD / 原生 kext / Metal V2 / KC / 三码 ADT / 120 Hz RAM 镜像 → 动态校验 GPT 并安全写入 `macos` 分区 → Windows 侧 `fastboot boot` 进 macOS 桌面。

- **内存全档位通用**：12 GB（8 GiB 窗口）/ 16 GB（13 GiB 窗口）/ 24 GB（21 GiB 窗口）
- **容量全档位通用**：256 GB / 512 GB / 1 TB UFS（由 `tooling/linux/gpt-layout.py` 动态读取本机 GPT，无任何单机写死 LBA）
- **纯 Linux 为唯一构建路径**：仓内全部旧 macOS 宿主机专属脚本已彻底清理。

> [!WARNING]
> - **永远只用 `fastboot boot`（内存启动），严禁 `fastboot flash` 任何分区**（特别是 `boot_a`/`boot_b`、`vendor_boot`、`init_boot`）。
> - **严禁触碰 Android 分区与预留 `windows` 分区**：`userdata`/`super`/`metadata`/`misc` 及任何 `windows`/`win*` 分区一律禁止写入；写 `root.img` 时只能写到 `gpt-layout.py` 校验通过的 `/dev/disk/by-partlabel/macos`（或对应 `/dev/sda<N>` 分区节点），**严禁手算整盘 `/dev/sda` 的 `seek=` 偏移**。
> - **严禁提交或泄露个人三码与专有文件**：`config/machine.env`（`0600`）、`private/`、`out/`、`local/` 均在 `.gitignore` 中，切勿 `git add -f`。
> - 本仓库不分发任何 Apple IPSW / SDK / KDK 或高通 / 小米专有固件，所有专有输入均由用户从官方渠道或自己设备获取。

---

## 一、支持范围与用户自备输入

### 1.1 硬件与容量档位速查表

| 维度 | 档位 | 构建参数 | 实机状态 |
| --- | --- | --- | --- |
| 物理内存 | **24 GB** | `PIANO_RAM_GB=24` / `--ram-window 0x540000000`（21 GiB） | ✅ 已实机验证（OS4.0.5） |
| 物理内存 | **16 GB** | `PIANO_RAM_GB=16` / `--ram-window 0x340000000`（13 GiB） | ⏳ 通用窗口已就绪，待实机反馈 |
| 物理内存 | **12 GB** | `PIANO_RAM_GB=12` / `--ram-window 0x200000000`（8 GiB） | ⏳ 通用窗口已就绪，待实机反馈 |
| UFS 存储 | **256 GB / 512 GB / 1 TB** | 由 `tooling/linux/gpt-layout.py` 动态读取 GPT 计算 | ✅ 1 TB 已验证；256/512 GB 动态适配 |
| 显示刷新率 | **120 Hz 唯一目标** | `piano-dpu-modes=120`（`configs/profiles/piano-120hz-v2.toml`） | ✅ 已验证 |
| 原厂 ROM | OS3.0.303.0 / OS4.0.5 | 必须先官方解锁 Bootloader | ✅ 均已支持（`--auto-pins`） |

### 1.2 用户自备的 3 项专有输入（全程无需 Mac）

| 专有输入 | 获取方式 | 所需磁盘空间 |
| --- | --- | --- |
| **macOS 27.3（`26C5035r`）IPSW 成员** | 本仓 `tooling/repro/fetch-ipsw.py` 自动从 Apple 官方 CDN 按需拉取并逐项校验 SHA-256（约 13.3 GB，无需整包下载 27.2 GB） | 峰值约 45 GB（加 `--remove-aea` 清理 `.aea` 后最终约 26 GB） |
| **`MacOSX.sdk`（Apple Command Line Tools SDK）** | `tooling/linux/extract-macos-sdk.py --fetch-apple-cdn` 从 Apple 官方公开 Software Update CDN 免登录自动拉取并提取（约 62 MB，零 Apple ID、零登录、零 `7z`）；离线兜底：本地 `Command_Line_Tools_for_Xcode_*.pkg`（`CLT_PKG=...`） | 约 62 MB |
| **自己平板的 GPU / Wi-Fi / BT / 音频 / VPU 固件** | 在平板 Debian 或 Android Root 下从本机 `vendor_a` / `odm_a` 提取，或从官方同版本 OTA 线刷包提取 | 约 100 MB |

---

## 二、准备双系统 Debian 与平板分区（纯 Windows + 小米平板 8 Pro）

> 如果你已有独立 Linux 电脑（Debian 13/sid 或 Ubuntu 24.04+），可直接跳到第三章在 Linux 电脑上编译，仅在写入 `root.img` 时进平板 Debian 即可。如果**只有一台 Windows 电脑 + 一台平板**，按本节先让平板跑起双系统 Debian：

1. **备份与解锁**：完成小米官方 Bootloader 解锁（会清空数据，先备份）。在 Windows 电脑安装 [Android Platform-Tools](https://developer.android.com/tools/releases/platform-tools)（含 `adb` 与 `fastboot`）和小米 USB 驱动。
2. **引导维护/双系统 Debian**：
   - 准备主线 Linux 维护引导镜像（如 `xiaomipad-8pro-mainline` 发布的 Debian/Ubuntu 引导与根文件系统），在 Windows 终端用 **`fastboot boot`** 临时引导进维护 Linux，按主线双系统教程划出：
     - 一个 Debian 根分区（如 `sunuefi_root` / `linux_rootfs`，建议 ≥ 80 GB，若直接在平板上全量编译，建议 ≥ 100 GB 以容纳 IPSW + SystemOS + XNU + Mesa 构建缓存）；
     - 一个专门给 macOS 用的空 GPT 分区，**分区名（PARTLABEL）设为 `macos`**，容量建议 **≥ 64 GB**（最低底线 40 GB：约 25.2 GB `root.img` + 12 GiB 持久化 Data store + 1 GiB reserve；**256 GB 平板建议 64 GB，512 GB/1 TB 建议 100 GB 以上**）。
   - **安全红线**：划分区时绝不删除或改动 `userdata`、`super`、`metadata`、`misc`、`boot_*` 及任何预留的 `windows` 分区。
3. **验证 GPT 分区表（只读）**：平板进入 Debian 后，先克隆本仓并运行只读分区检测：

```bash
git clone https://github.com/mccding/Snapdragon8Elite-Hackintosh.git
cd Snapdragon8Elite-Hackintosh

# 只读检查本机 UFS GPT，确认已识别 macos（或 linux_data）且自动避开了 Android / windows 分区
sudo python3 tooling/linux/gpt-layout.py --device /dev/sda
```

---

## 三、Linux 构建环境完整安装清单（零遗漏，可直接复制粘贴）

本清单与已实机跑通的 **Debian `forky/sid` (`aarch64`)** 构建环境逐项对齐，同时兼容 Debian 13 (`trixie`) 与 Ubuntu 24.04+ (`x86_64` / `aarch64`)。

### 方式 A（一键脚本）：使用仓库内置安装器

```bash
# 1. 先预览全部待执行的安装命令（不修改系统）
bash tooling/linux/install-host-deps.sh --print-only

# 2. 执行完整安装（apt 依赖 + apfs-dkms/apfsprogs + ipsw + /opt/unixnu-linux + Rust nightly）
sudo bash tooling/linux/install-host-deps.sh
```

### 方式 B（手动逐项复制粘贴，透明可控）

#### 3.1 系统 `apt` 依赖包（编译 XNU、UEFI FD、kext、Mesa/Metal V2、APFS 镜像全部所需）

```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential clang lld llvm llvm-dev \
  gcc-aarch64-linux-gnu nasm acpica-tools \
  cmake ninja-build meson bison flex \
  libssl-dev zlib1g-dev libbsd-dev uuid-dev libclang-dev \
  device-tree-compiler dosfstools mtools parted gdisk \
  7zip zstd fuse3 dkms \
  git curl wget rsync patch tcsh unifdef perl pkg-config \
  xz-utils bzip2 cpio util-linux kmod \
  python3 python3-dev python3-pefile python3-yaml python3-mako \
  python3-requests python3-cryptography \
  "linux-headers-$(uname -r)"
```

> 若在 Debian `forky/sid` 上同时提供 `lld-24`，建议额外确认 `ld64.lld`（或 `ld64.lld-24` / `ld64.lld-20`）可用；本仓 `tooling/lib/portable.sh` 会自动探测 `ld64.lld-24` → `ld64.lld-19` → `ld64.lld`。

#### 3.2 APFS 内核模块（`apfs-dkms`）与格式化工具（`apfsprogs`）

- **Debian `trixie` / `forky` / `sid`（推荐，官方源直装）**：

```bash
sudo apt-get install -y apfs-dkms apfsprogs
sudo modprobe apfs
grep '^apfs ' /proc/modules
which mkapfs || ls -l /sbin/mkapfs /usr/sbin/mkapfs
```

- **Ubuntu 24.04+（若 apt 源暂无 `apfs-dkms` / `apfsprogs`，从上游源码编译安装）**：

```bash
# 上游 GPL-2.0 Linux APFS 驱动与工具（独立安装在系统，不合入本仓源码）
mkdir -p ~/src-apfs && cd ~/src-apfs
git clone https://github.com/linux-apfs/linux-apfs-rw.git
make -C linux-apfs-rw -j"$(nproc)"
sudo make -C linux-apfs-rw install
sudo depmod -a && sudo modprobe apfs

git clone https://github.com/linux-apfs/apfsprogs.git
make -C apfsprogs -j"$(nproc)"
sudo install -m 0755 apfsprogs/mkapfs/mkapfs /usr/local/sbin/mkapfs
sudo install -m 0755 apfsprogs/apfsck/apfsck /usr/local/sbin/apfsck
```

#### 3.3 安装 `blacktop/ipsw`（纯 Linux 解密 `.dmg.aea` 必需）

```bash
ARCH=$(uname -m)
case "$ARCH" in aarch64|arm64) IPSW_ARCH=arm64 ;; x86_64|amd64) IPSW_ARCH=x86_64 ;; esac
IPSW_URL=$(python3 -c "import json,urllib.request; rel=json.loads(urllib.request.urlopen('https://api.github.com/repos/blacktop/ipsw/releases/latest').read()); print(next(a['browser_download_url'] for a in rel['assets'] if 'linux_${IPSW_ARCH}.tar.gz' in a['name'] and 'extras' not in a['name']))")
curl -fsSL "$IPSW_URL" -o /tmp/ipsw.tar.gz
sudo mkdir -p /opt/unixnu-linux/bin
sudo tar -xzf /tmp/ipsw.tar.gz -C /opt/unixnu-linux/bin ipsw
rm -f /tmp/ipsw.tar.gz
/opt/unixnu-linux/bin/ipsw version
```

#### 3.4 安装 `/opt/unixnu-linux` Darwin 交叉工具链（零 Xcode、含 `lzfse` 与 `ld64-956.6`）

```bash
cd /path/to/Snapdragon8Elite-Hackintosh
python3 scripts/fetch-pins.py
sudo python3 unixnu-research/UniXNU/scripts/linux/setup-toolchain.py /opt/unixnu-linux -j"$(nproc)"
```

安装完成后，`/opt/unixnu-linux/` 目录应包含以下核心组件（请核对 `ld -v` 必须为 **`ld64-956.6` 或更新版本**，绝不能是旧 `ld64-609`）：

| 路径 | 用途 |
| --- | --- |
| `/opt/unixnu-linux/bin/ipsw` | 纯 Linux 解密 Apple `.dmg.aea`（`ipsw fw aea`） |
| `/opt/unixnu-linux/bin/lzfse` | 纯 Linux 解压 `kernelcache.release.mac17j`（`lzfse -decode`） |
| `/opt/unixnu-linux/llvm/bin/clang` | 带 `__builtin_xnu_type_summary` 补丁的 XNU Clang 交叉编译器 |
| `/opt/unixnu-linux/CommandLineTools/usr/bin/{ld,libtool,lipo,mig,xnu-host-cc,otool,nm,ar}` | `cctools` `ld64-956.6` 与 XNU 宿主工具 |
| `/opt/unixnu-linux/XcodeDefault.xctoolchain/usr/bin/iig` | DriverKit/IOKit 接口生成器 |
| `/opt/unixnu-linux/sdks/MacOSX.sdk` | 下一步纯 Linux 提取的 `MacOSX.sdk`（软链指向最新 `MacOSX26.x.sdk`） |

#### 3.5 安装 Rust `nightly` + `rust-src`（编译 Metal V2 必需）

```bash
curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y --default-toolchain nightly --no-modify-path
export PATH="$HOME/.cargo/bin:$PATH"
rustup toolchain install nightly
rustup component add rust-src --toolchain nightly
```

#### 3.6 纯 Linux 宿主机环境一键自检（必须 0 FAIL）

```bash
export PATH="/opt/unixnu-linux/bin:$HOME/.cargo/bin:$PATH"
bash tooling/linux/install-host-deps.sh --check
bash tools/doctor.sh --mode build
```

> [!TIP]
> 也支持直接使用仓库发布的 GHCR Linux 构建容器（`ghcr.io/mccding/snapdragon8elite-hackintosh-builder:latest`）完成内核与 Metal V2 编译；但涉及 `apfs-dkms` 挂载（`make-systemos-linux.sh` / `make-k273-data-seed-linux.sh` / `stage.py`）时，需在已加载 `apfs` 内核模块的 Linux 宿主机（或 `--privileged` 容器）上执行。

---

## 四、纯 Linux 提取 `MacOSX.sdk`（零 Mac、零 Apple ID）

**主流程（零 Apple ID、零登录、零 `7z`）**：一行命令从 Apple 官方公开 Software Update CDN（`swscan.apple.com` → `swcdn.apple.com`）免登录自动拉取最新 CLTools SDK 包（约 62 MB）并提取：

```bash
sudo python3 tooling/linux/extract-macos-sdk.py --fetch-apple-cdn --out /opt/unixnu-linux/sdks

# 确认 SDK 路径并导出（MacOSX.sdk 软链自动指向最新提取的 MacOSX26.x.sdk）
ls -la /opt/unixnu-linux/sdks
export MACOS_SDK="/opt/unixnu-linux/sdks/MacOSX.sdk"
```

**离线兜底（可选）**：手头已有离线下载的 `Command_Line_Tools_for_Xcode_*.pkg`（或 `developer.apple.com` 的 `.dmg` 先经 `7z x` 拆包）时，可完全离线提取：

```bash
# 1.（仅 .dmg 需先拆包）用 7zip 拆开 Apple 官方 .dmg 得到 "Command Line Tools.pkg"
mkdir -p /tmp/clt-extract
7z x ~/Downloads/Command_Line_Tools_for_Xcode_*.dmg -o/tmp/clt-extract

# 2. 纯 Python（零外部 xar/pbzx 依赖）提取 MacOSX*.sdk 到 /opt/unixnu-linux/sdks
sudo python3 tooling/linux/extract-macos-sdk.py \
  "/tmp/clt-extract/Command Line Tools/Command Line Tools.pkg" \
  --out /opt/unixnu-linux/sdks

# 3. 清理临时目录并确认 SDK 路径
rm -rf /tmp/clt-extract
ls -la /opt/unixnu-linux/sdks
export MACOS_SDK="/opt/unixnu-linux/sdks/MacOSX.sdk"
```

---

## 五、填写本机三码（Serial / MLB / ROM + NVV3 NVRAM）

构建 ADT 时自动注入每机独立三码与 64 KiB CRC32 `'NVV3'` NVRAM 银行（Apple ID / iCloud / AirDrop 前提），存入未入库的 `config/machine.env`（自动 `0600`）：

```bash
# 方式 1：一键生成全新合规三码
python3 tools/gen-identity.py

# 方式 2：若已有自己的三码，直接命令行填入
# python3 tools/gen-identity.py --force \
#   --serial "<10~12位序列号>" \
#   --mlb "<17位MLB主板码>" \
#   --rom "<6字节单播MAC，如 02:11:22:33:44:55>"

# 方式 3：交互式填写（留空回车自动生成）
# python3 tools/gen-identity.py --interactive --force
```

---

## 六、纯 Linux 完整构建流水线（从 IPSW 到 120 Hz RAM 镜像）

> 可使用总控脚本 `bash tooling/linux/build-all-linux.sh --dry-run` 预览全部步骤，或按下方分步命令透明执行（每步可断点续跑）。

先统一导出环境变量：

```bash
export PATH="/opt/unixnu-linux/bin:$HOME/.cargo/bin:$PATH"
export UNIXNU_TOOLCHAIN="/opt/unixnu-linux"
export UNIXNU_RESEARCH="$PWD/unixnu-research"
export MACOS_SDK="/opt/unixnu-linux/sdks/MacOSX.sdk"
export K273_INPUTS="$PWD/out/inputs/k273"
export K273_ROOT_PART="macos"        # 与第二章所建 GPT 分区名一致（旧双系统可用 linux_data）
export PIANO_RAM_GB=24               # 按本机实际内存修改：24 / 16 / 12
export JOBS="$(nproc)"
```

### 第 1 步：拉取 27.3 IPSW 成员、纯 Linux 解密 AEA 并解压基础 KC

```bash
# 按 pins.json 精确拉取 K114c 成员 -> ipsw fw aea 解密 -> lzfse 解压 kc273-mac17j.bin
# 加 --remove-aea 可在校验通过后立即删除 13.9 GB .aea 归档以节省硬盘空间
python3 tooling/repro/fetch-ipsw.py --inputs "$K273_INPUTS" --remove-aea

# 核对全部 Apple 输入 100% 匹配 pins.json
python3 tooling/repro/fetch-ipsw.py --check --inputs "$K273_INPUTS"
```

### 第 2 步：暂存本机平板 GPU 固件并生成匹配的固件钉

```bash
# 指向从自己平板 vendor_a/odm_a 提取的固件目录（OS3.0.303 / OS4.0.5 均通过 --auto-pins 自动适配）
python3 tooling/k27/stage-piano-gpu-firmware.py \
  --source /path/to/your/tablet-gpu-firmware \
  --auto-pins --profile custom --pins-file out/firmware/gpu-pins.json
export PIANO_GPU_FW_PROFILE=custom
export PIANO_GPU_PINS_FILE="$PWD/out/firmware/gpu-pins.json"
```

### 第 3 步：纯 Linux 编译原生 `k27` XNU 内核与 27.3 重链接

```bash
OUT="$PWD/out/k27-linux" \
WORK="$PWD/out/linux-k27-work" \
bash tooling/linux/bootstrap-k27-linux.sh

# 准备 27.3 重链接树（输出 out/k273/k27-tree 与 kernel-k273-*-native.macho）
PIANO_K27_TREE="$UNIXNU_RESEARCH/k27-tree" \
bash tooling/k273/prepare-k27-tree.sh
```

### 第 4 步：纯 Linux 制作 `systemos.img`（10 GiB）、`scratch-data.img` 与 `root.img`

> Linux `apfs-dkms` 以非压缩方式写入 8.21 GiB SystemOS 文件树（27,352 项），因此 `make-systemos-linux.sh` 默认容量为 **10240 MiB（10.7 GB）**，最终 `root.img` 为 **25.2 GB**（25,231,884,288 字节）。

```bash
mkdir -p "$K273_INPUTS/root"

# 4.1 制作纯 Linux SystemOS APFS 镜像（10240 MiB）
sudo PIANO_K27_TREE="$UNIXNU_RESEARCH/k27-tree" \
  bash tooling/k273/make-systemos-linux.sh \
    "$K273_INPUTS/26C5035r/141-22233-021.dmg" \
    "$K273_INPUTS/26C5035r/141-22145-021.dmg" \
    "$K273_INPUTS/26C5035r/141-22106-021.dmg" \
    "$K273_INPUTS/root/systemos.img" \
    10240

# 4.2 校验 SystemOS 27,352 项文件树清单
sudo python3 tooling/repro/volume-manifest.py \
  --image "$K273_INPUTS/root/systemos.img" \
  --json "$K273_INPUTS/root/systemos.manifest.json" \
  --compare tooling/repro/pins.json

# 4.3 制作独立 APFS Data Seed（scratch-data.img，12 GiB 稀疏盘，打包后约 42 MB）
sudo bash tooling/userland/make-k273-data-seed-linux.sh \
  "$K273_INPUTS/26C5035r/141-22233-021.dmg" \
  "$K273_INPUTS/root/scratch-data.img" \
  12288

# 4.4 组装 root.img + 纯 Linux 独立 TrustCache（自动扫描 systemos-shims）+ 动态 GPT 校验
#     在平板 Debian 上运行时传入 GPT_DEVICE=/dev/sda；在独立 Linux PC 上编译时可省略 GPT_DEVICE
PIANO_K27_TREE="$UNIXNU_RESEARCH/k27-tree" \
K273_SEED="$K273_INPUTS/root/scratch-data.img" \
bash tooling/k273/make-root-image.sh "$K273_INPUTS/root"

# 4.5 校验 root.img 结构与全量 SHA-256
python3 tooling/repro/verify-root.py "$K273_INPUTS/root" \
  --manifest-json "$K273_INPUTS/root/systemos.manifest.json"
```

### 第 5 步：编译 UEFI FD、全部原生 kext 与 `NativeAdrenoMetalV2.bundle`

```bash
# 5.1 UEFI FD（内置 21 GiB 窗口上限，向下兼容 16/12 GB）
JOBS="$JOBS" bash tooling/firmware/build-fd.sh

# 5.2 全部原生 kext 驱动
K273_KC="$K273_INPUTS/kc/kc273-mac17j.bin" \
K27_DIR="$UNIXNU_RESEARCH/k27-tree" \
WORK="$PWD/out/ci" \
OUT="$PWD/out/ci/out" \
bash tooling/ci/build-kexts.sh

# 5.3 原生 Metal V2（自动拉取 Mesa 85fda3b、打 Gen8 补丁并完成 4K Mach-O 签名）
ALLOW_HIGH_JOBS=1 JOBS="$JOBS" AUTO_FETCH_MESA=1 \
  bash metal-v2/build-bundle-f1-a830-debian.sh

export BUNDLE_CDHASH="$(cat metal-v2/build-bundle/NativeAdrenoMetalV2.cdhash)"
```

### 第 5.4 步：全量一致用户态一键暂存（PianoStatus + 蓝牙 Path 1 + 灵动岛）

```bash
# 一键完成：构建 PianoStatus.app -> 从 systemos.img 只读挂载提取原始 bluetoothd / MenuBarAgent（Git 仓外临时目录，退出自动清理）
# -> 纯 Linux 交叉编译 + 4K 签名蓝牙运行时（build-runtime.py）与灵动岛运行时（build-di-runtime.py，双 slice CDHash）
# -> stage.py 全量暂存（含 NativeAdrenoMetalV2.bundle），输出 out/userland/full-parity/{scratch-data.img, kernel.macho.trustcache}
bash tooling/linux/stage-full-parity-linux.sh
# 调试：--dry-run 预览 / --skip-bt / --skip-di / --skip-status（默认三者全开）
```

> `build-all-linux.sh` 默认在 `image` 前自动执行该步（`parity` 步），并经 `PIANO_SEED`/`PIANO_TRUST` 把暂存结果交给镜像步骤
> （`build-native-image.sh` 文档化的覆盖入口）。平板 macOS 上安装时 `install.sh` 还会自动为 `/Library/GPUBundles` 根
> `chown -R root:wheel` + `chflags -R restricted`（XNU 0078 `native_macos_gpu_bundle_vnode_allowed` 要求沙盒进程能 mmap
> GPU bundle；纯 Linux `apfs.ko` 写不了该 BSD 标志，`--check` 会报告缺失）。
> BOE/CSOT 触摸屏需要本机触控校准：`PIANO_TOUCH_CALIBRATION`（`kexts` 步依次查环境变量 -> `~/.config/piano/env` ->
> `/usr/share/piano-thp/calibration.json` -> `out/firmware/unit-*-calibration.json`，缺失时打印提取命令警告）。

### 第 6 步：将 Metal V2 + 用户态写入 Seed、链接 KC、注入三码并打包 120 Hz RAM 镜像

```bash
# 6.1 纯 Linux 写入 Metal V2 bundle + 用户态 + 追加 CDHash 到 TrustCache
sudo MACOS_SDK="$MACOS_SDK" python3 tooling/userland/stage.py \
  --seed "$K273_INPUTS/root/scratch-data.img" \
  --trust "$K273_INPUTS/root/kernel.macho.trustcache" \
  --gpu-bundle metal-v2/build-bundle/NativeAdrenoMetalV2.bundle \
  --out out/userland/stage

# 6.2 按 configs/k27-native-kexts.txt 严格顺序链接 27.3 Kernel Collection
mkdir -p out/k27/kext out/k273
OUT_JSON="$(python3 -c 'import json, sys; print(json.dumps(sys.argv[1])[1:-1])' "$PWD/out")"
OUT_SED="$(printf '%s' "$OUT_JSON" | sed 's/[\\&#]/\\&/g')"
DESCRIPTORS=()
for k in $(awk 'NF && $1 !~ /^#/ {print $1}' configs/k27-native-kexts.txt); do
  sed "s#@OUT@#$OUT_SED#g" "tooling/k27/kext/$k.json" > "out/k27/kext/$k.json"
  DESCRIPTORS+=("$PWD/out/k27/kext/$k.json")
done

PIANO_K27_TREE="$PWD/out/ci/k273-tree" \
KC_BASE="$K273_INPUTS/kc/kc273-mac17j.bin" \
KC_BUILDER=k27/kc-build273-piano.py \
bash tooling/kc/build-kc-k27.sh \
  "$PWD/out/ci/out/kernel-k273-native.macho" \
  out/k273/kc-k273-native.bin \
  "${DESCRIPTORS[@]}"

# 6.3 注入三码与 SystemOS UUID 生成 27.3 ADT（--require-identity 拦截空三码）
export PIANO_ROOT_VOLUME_UUID="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["os_volume_uuid"])' "$K273_INPUTS/root/root.json")"
export PIANO_SYSTEMOS_UUID="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["systemos_volume_uuid"])' "$K273_INPUTS/root/root.json")"
case "$PIANO_RAM_GB" in
  24) export RAM_WINDOW=0x540000000 ;;
  16) export RAM_WINDOW=0x340000000 ;;
  12) export RAM_WINDOW=0x200000000 ;;
esac

python3 tooling/adt/make-piano-adt.py out/adt/piano.adt \
  --dtb-out out/adt/piano.dtb \
  --unique-chip-id "${UNIQUE_CHIP_ID:-0x0000000000000001}" \
  --ram-window "$RAM_WINDOW" \
  --identity configs/k273-adt.toml \
  --machine-env config/machine.env \
  --require-identity \
  --data --trust

# 6.4 打包 120 Hz RAM 启动镜像（首次测试固定 PIANO_DATA_PERSIST=0 零持久化写入；必须带 PIANO_FW_ADDON=1）
PIANO_FW_ADDON=1 \
PIANO_DATA_PERSIST=0 \
PIANO_EXTRA_ARGS="native-ufs-root-part=$K273_ROOT_PART" \
python3 tooling/bootimg/build-ram-images.py \
  --fd out/fd/piano-uefi-A-bundled.fd \
  --dtb out/adt/piano.dtb \
  --fd-name A-bundled \
  --kc out/k273/kc-k273-native.bin \
  --trust out/userland/stage/kernel.macho.trustcache \
  --seed out/userland/stage/scratch-data.img \
  --adt out/adt/piano.adt \
  --utc "$(date +%s)" \
  --profile configs/profiles/piano-120hz-v2.toml \
  --out out/ram
```

> `build-all-linux.sh` 的 `image` 步在 `PIANO_RAM_GB=24` 时自动传 `PIANO_EXTRA_RAM=1`（映射为 `build-ram-images.py
> --extra-ram`：21 GiB 窗口的共享 extra-RAM 预留占位），并在仓库根存在 `private/bluetooth-address` 时自动传
> `PIANO_BT_ADDRESS_FILE=private/bluetooth-address`；手动流程按需自行加 `--extra-ram` 与该文件。

### 第 7 步：上机前强制 6/6 二进制硬门禁（全部 PASS 才允许启动）

```bash
RAM_IMAGE="out/ram/boot-piano-macos-ram-A-bundled.img"

python3 tools/check-kc-gates.py \
  --ram-img "$RAM_IMAGE" \
  --firmware-dir out/firmware \
  --expect-bundle-cdhash "$BUNDLE_CDHASH" \
  --kc-log out/k273/kc-k273-native.bin.log \
  --check-git-clean "$PWD"
```

---

## 七、将 `root.img` 安全写入 `macos` 分区并 `fastboot boot` 启动

### 7.1 在平板 Debian 里安全写入 `root.img`

> [!CAUTION]
> **必须先用 `gpt-layout.py` 确认分区节点，并通过 `/dev/disk/by-partlabel/macos`（或 `gpt-layout.py` 校验输出的 `/dev/sda<N>` 分区节点）写入**。严禁手动对整盘 `/dev/sda` 使用 `seek=`，防止输错偏移覆盖 Android 或 `windows` 分区！

```bash
ROOT_IMG="$K273_INPUTS/root/root.img"
ROOT_BYTES="$(stat -c %s "$ROOT_IMG")"

# 1. 只读校验本机 GPT 容量与防重叠（256 GB / 512 GB / 1 TB 通用，遇 Android/windows 自动拒绝退出）
sudo python3 tooling/linux/gpt-layout.py \
  --device /dev/sda \
  --partition "$K273_ROOT_PART" \
  --root-bytes "$ROOT_BYTES"

# 2. 核对上面的输出确认目标分区正确无误，且未挂载，再写入分区块设备
TARGET_DEV="/dev/disk/by-partlabel/$K273_ROOT_PART"
ls -l "$TARGET_DEV"
findmnt "$TARGET_DEV" && { echo "ERROR: target partition is mounted!"; exit 1; } || true

sudo dd if="$ROOT_IMG" of="$TARGET_DEV" bs=4M conv=fsync status=progress
sudo sync
```

### 7.2 在 Windows 电脑用 `fastboot boot` 启动进 macOS 桌面

1. 将构建好的 `out/ram/boot-piano-macos-ram-A-bundled.img` 拷到 Windows 电脑（U 盘 / SCP / HTTP 均可）。
2. 平板关机，按住 **音量下 + 电源键** 进入 Fastboot 模式，连接 Windows 电脑。
3. 在 Windows PowerShell / CMD 运行（**严禁写成 `fastboot flash`！**）：

```powershell
fastboot boot boot-piano-macos-ram-A-bundled.img
```

等待 UniXNU 菜单引导进入 macOS 27.3 桌面（默认用户 `piano`，初始密码 `piano123456`）。

---

## 八、将 macOS 接入纯 UniXNU ESP 多系统菜单（与 HyperOS / Linux 共存）

> 不必每次 `fastboot boot`：把 27.3 载荷部署到平板 ESP 的 `EFI/UniXNU/`，由我们打过补丁的 UniXNU UEFI FD
> （`firmware/patches/unixnu/0003-UniXNULib-piano-boot-flag-menu-actions.patch`）原生菜单在
> **macOS / HyperOS / Linux / Fastboot** 之间直启切换。

### 8.1 一键部署（纯 Python、零第三方依赖、安全幂等）

```bash
# 前提：第 5.4 步全量一致暂存（out/userland/full-parity）与第 6 步 KC/ADT 已构建
python3 tooling/linux/deploy-esp-multiboot.py \
  --esp-mount /boot/efi \
  --kc out/k273/kc-k273-native.bin \
  --adt out/adt/piano.adt \
  --trust out/userland/full-parity/kernel.macho.trustcache \
  --seed out/userland/full-parity/scratch-data.img \
  --firmware-dir out/firmware \
  --root-part "$K273_ROOT_PART" \
  --data-store-lba 123456789        # 可选：本机 Data 存储 LBA（省略则 data-persist=0 易失安全）
# 可选：--keep-prev（上一版载荷备份到 Payloads/previous/ 并加 macos-prev 回滚项）、--logo-bmp <bmp>、
#       --linux-kernel/--linux-dtb/--linux-root（或自动探测 ESP 内 Linux-yz/vmlinuz + .dtb）、--dry-run 预览
```

### 8.2 部署器保证

- 绝不触碰 `EFI/Microsoft`、`EFI/systemd`、`EFI/ubuntu`、`EFI/debian`、`loader/`（所有写入限定在 `EFI/UniXNU/` 下）；
- 写 `unixnu.toml` 前自动备份为 `unixnu.toml.bak-<时间戳>`；
- 每个载荷（`kernel.macho`/`.adt`/`.trustcache`/`scratch-data.img`/固件）都原子临时文件写入 + SHA-256 回读校验；
- 生成的 `EFI/UniXNU/unixnu.toml`：`[boot] timeout = 5`、`default = "macos"`、`connect_all = true`；`[ui]` 横屏启动图
  （`title = "Xiaomi Pad 8 Pro"`）；`[kits] autoload = false`；条目 `macos`（默认）、可选 `macos-prev` 回滚、
  `android`（HyperOS）、可选 `linux`、`fastboot`（Reboot to Bootloader）；
- 不写入任何三码、MAC、序列号或个人 LBA（存储 LBA 只能经 `--data-store-lba` 显式给出）。

### 8.3 菜单动作与引导标志

`android` 条目经 FD 的 PianoBootFlag 菜单动作写 SID 0 SDAM 0x7100 偏移 0x49 引导标志（一次性进 HyperOS，重启后回落
macOS 默认）；组合 boot_a 的选择器在 UEFI 之前消费该标志。音量下键直通 ABL fastboot（FD 内建，无需菜单条目）。

---

## 九、首次开机验收清单（平板端 Terminal）

> 平板端不要执行未装 CLT 的 `/usr/bin/python3` / `clang` stub，使用系统自带 `ioreg`、`nvram`、`sysctl`、`ifconfig`：

```bash
# 1. 核对三码注入（Serial / MLB / PlatformUUID）
ioreg -rd1 -c IOPlatformExpertDevice | grep -E 'IOPlatformSerialNumber|mlb-serial-number|IOPlatformUUID|model'

# 2. 核对 64 KiB NVV3 NVRAM 银行里的 MLB 与 ROM
nvram 4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB 4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:ROM

# 3. 核对虚拟化标志关闭、Wi-Fi en0 / AWDL、蓝牙与原生 Metal V2
sysctl kern.hv_vmm_present machdep.piano_aks_auth machdep.piano_fairplay_diag
ifconfig en0 | head -n 6
ifconfig awdl0 | head -n 4
ioreg -l | grep -E 'NativeAdrenoMetalV2|PianoBluetooth' | head -n 10
```

确认首启（`PIANO_DATA_PERSIST=0`）一切稳定后，如需开启持久化 Data（`PIANO_DATA_PERSIST=2`），只需按 `gpt-layout.py` 输出的 `boot_args_fragment`（`native-ufs-root-part=macos data-store-lba=<本机真实LBA>`）重打一次 RAM 镜像即可，**切勿重建 `scratch-data.img`**。

---

## 十、常见问题速查

| 现象 | 常见原因 | 处理方式 |
| --- | --- | --- |
| `modprobe apfs` 报错找不到模块 | 缺少当前内核版本的 `linux-headers-$(uname -r)` 或 Ubuntu 源无 `apfs-dkms` | 安装对应 `linux-headers`，或按 §3.2 从 `linux-apfs-rw` 源码编译安装 |
| `install-host-deps.sh --check` 报 `ld64-609` | 误装旧版 cctools | 必须通过 `UniXNU/scripts/linux/setup-toolchain.py` 安装 `ld64-956.6` |
| `decrypt-aea.py` 报磁盘空间不足或跨盘重命名失败 | 磁盘剩余空间不足或手动把输出指到 `/tmp` tmpfs | 确保 `K273_INPUTS` 所在 ext4 分区有 ≥ 45 GB 空间，加 `--remove-aea` |
| `make-systemos-linux.sh` 报 `No space left on device` | 误传旧的 `6144` MiB 参数 | Linux 非压缩写入必须使用默认 `10240` MiB |
| `gpt-layout.py` 报 `REFUSED` | 目标分区命中 Android / `misc` / `windows` 保护名单 | 另建名为 `macos` 的独立分区（≥ 64 GB），绝不覆盖保护分区 |
| `check-kc-gates.py` Gate 3 失败 | GPU 固件钉缺失或与当前 ROM 不匹配 | 用 `--auto-pins` 重新执行 `stage-piano-gpu-firmware.py` |
| `check-kc-gates.py` Gate 6A 失败 | 未注入三码导致缺少 `NVV3` NVRAM 或 27.3 必需属性 | 用 `make-piano-adt.py --identity configs/k273-adt.toml --machine-env config/machine.env --require-identity` 重生成 ADT |
| 更多启动 / 驱动排查 | — | 见 [`docs/zh-CN/troubleshooting.md`](troubleshooting.md) 与 [`docs/BUILD-GUIDE.md`](../BUILD-GUIDE.md) |
