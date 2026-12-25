# 项目交接文档：小米平板 8 Pro (`piano`) 成品离线懒人包与触控安装器

> **仓库地址**：https://github.com/2211898719/Snapdragon8Elite-Hackintosh （默认分支：`main`）  
> **预编译辅助包 Release**：https://github.com/2211898719/Snapdragon8Elite-Hackintosh/releases/tag/offline-prebuilt-0.7.4  
> **配套使用与打包手册**：`docs/zh-CN/offline-installer.md`

本文档用于跨电脑 / 跨开发者 / 跨 AI Agent 无缝交接。另一台存有基础镜像的打包电脑在拉取本仓库后，可直接按本文档第三节顺序接力产出最终的**成品离线懒人包**。

---

## 一、已完成的核心目标与当前进度

本项目在上游 `mccding/Snapdragon8Elite-Hackintosh` 基础上，参考 `yzddmr6/onepluspad-2pro-macos` 的双端安装体验，完成了**零修改上游受控源码、100% 离线优先**的成品懒人包体系改造：

1. **单包通吃全配置离线懒人包（`tools/piano-pack` + `tools/piano-install`）**
   - 一套离线包同时兼容 **256 GB / 512 GB / 1 TB** UFS、**8 / 12 / 16 / 24 GB** 内存、**BOE / CSOT** 两种触控屏以及 **澎湃 OS3 / OS4** 底包（利用只读 `SHNGROOT` `root.img` + 安装时按实际分区尾部动态计算 `PersistOverlay` 的 `data_store_lba`）。
   - 导出离线包时自动剥离维护者 `piano.adt` 中的序列号、MLB、Wi‑Fi/蓝牙 MAC、UDID 与 NVV3 NVRAM 区块；安装时在目标平板本地自动生成（或无损复用）专属 `machine.env` 并通过内存 `Gate 6A` 校验。
   - 离线包内嵌自包含纯 Python 运行时与 Windows（`install_windows.bat`，基于 `kernel32` 原生串口，零第三方 `pip` 依赖）、macOS（`install_macos.command`）、Linux（`install_linux.sh`）双击向导脚本；终端使用者无需克隆仓库或安装任何编译工具链。

2. **平板端 `3200×2136` 全触控图形安装器（`boot/installer/`）**
   - 完整移植并按小米平板 8 Pro 原生 `3200×2136` 屏幕比例重排 LVGL `v9.6.1` 触控前端（`ui.c` / `main.c`），支持自动读取 `/etc/piano/thp-calibration.json` 适配 BOE `invert_y` 触控反转、中英文实时切换、屏幕虚拟键盘输入与 2 秒长按防误触确认。
   - 状态机后端 `piano-setup-server.py` 检测到本地挂载离线包（如 OTG U 盘）时**自动跳过 Wi‑Fi 下载页**，全程离线写盘。

3. **默认部署免电脑开机多系统菜单（Stage 0 `boot_a` + UniXNU）**
   - 安装时自动提取目标平板原厂 `boot_a` 的 `rollback_index` 与 AVB 属性，在本地用纯 Python 组合 `原厂 boot_a + selector.bin + boot-piano-uefi.img` 并完成 `SHA256_RSA4096` AVB 签名及 LUN 4 GPT A 槽 `0x7F` 启动成功标记（彻底规避 ABL 7 次启动回退 fastboot 的问题）。
   - 自动生成 4K 扇区 FAT32 `macos_esp` 及 `EFI/UniXNU/unixnu.toml` 横屏菜单，日常开机免插电脑直接切换 `macOS`、`macOS (Previous)`（无损升级自动生成的回滚项）、`HyperOS`、`Ubuntu Linux`、`Install and update` 与 `Fastboot`。

4. **安装时直接设定自定义 macOS 管理员账户、密码与开机自动登录**
   - 触控图形界面（新增“开机自动登录：已开启/已关闭”双向切换按钮）、电脑端交互向导与 CLI `--recipe` 配方三端统一支持。
   - 自动替换模板默认 `piano` 账户并重命名家目录，生成 PBKDF2‑SHA512 `ShadowHashData`（保留 `;DisabledTags;SecureToken` 确保系统设置内改密与 `KeyStoreStandIn` 正常）、写入 `/private/etc/kcpassword` 与 `com.apple.loginwindow.plist` 自动登录，并保持 Apple ID / AirDrop / 蓝牙等生态守护进程不被禁用。

---

## 二、新增文件与模块架构索引

所有改造均为独立新增文件（共 32 个业务/测试文件 + 本交接文档），未改动 `docs/reproducible-build/inventory.json` 锁定的任何既有源码：

| 目录 / 文件 | 核心职责 |
| :--- | :--- |
| `tools/piano-pack` | 维护者打包与校验 CLI（封装 `tooling/offline/bundle.py`，自动脱敏 ADT、打包双底包 KC、嵌入跨平台运行时与启动器） |
| `tools/piano-installer-build` | 离线合成 `piano-installer.img` 与 ESP `esp-installer/` 载荷（纯 Python 生成 SVR4 `newc` cpio 叠加层，零 `sudo`/宿主机 `cpio` 依赖） |
| `tools/piano-install` | 跨平台（Win/Mac/Linux）安装器 CLI 与交互向导（支持 `wizard`、`install`、`update`、`reinstall-macos`、`restore-android`、`boot-touch-ui`、`inspect`、`pack-personal-ram`、`verify-bundle`） |
| `tooling/offline/account_settings.py` | 自定义 macOS 管理员账户校验、PBKDF2 哈希、`kcpassword` 编解码、语言时区与磁吸键盘配置、APFS Data 目录树注入 |
| `tooling/offline/dbrdisk.py` | `DBRDISK1` 稀疏 Data 种子解析/解包/重打包（与 `tooling/persist/common.py::seed_info` 100% 一致）及 Linux `apfs.ko` 挂载定制封装 |
| `tooling/offline/adt_personalize.py` | 纯 Python 二进制 Apple Device Tree 脱敏器、单机三码/蓝牙 MAC/NVV3/动态内存窗口注入器与内存 `Gate 6A` 校验器（零 `dtc` 依赖） |
| `tooling/offline/avb_seal.py` | 纯 Python AVB 2.0 `SHA256_RSA4096` 签名/验签器与 `pack-selector.py` Stage 0 `boot_a` 合成封装 |
| `tooling/offline/fat32_image.py` | 纯 Python 512B / 4096B 扇区 FAT32 镜像生成器（支持 `hidden_sectors`、双 FAT 镜像、FSInfo、LFN 长文件名，通过仓库双解析器校验） |
| `tooling/offline/layout_planner.py` | 256G / 512G / 1T 全容量四布局（`android-macos`、`android-linux-macos`、`macos`、`linux-macos`）GPT 规划器（严格保护 `userdata` 前原厂分区及尾部 `windows` 分区） |
| `tooling/offline/menu_config.py` | `EFI/UniXNU/unixnu.toml` 免电脑多系统开机菜单与 120 Hz 启动参数组装器 |
| `tooling/offline/boot_slot.py` | LUN 4 (`sde`) 主备 GPT `boot_a` A 槽启动成功位（`0x7F`）原子写入与自动回滚保护 |
| `tooling/offline/transport.py` | POSIX `termios` / Windows `kernel32` COM / TCP / 平板本机四合一零依赖传输层（含 `fastboot flash boot_a` 未签名拦截锁） |
| `tooling/offline/installer_core.py` | 电脑端与平板触控端共用的核心安装、无损升级、还原澎湃 OS 与离线合成个人试跑镜像事务引擎 |
| `tooling/offline/launchers/*` | `install_windows.bat`、`install_macos.command`、`install_linux.sh` 双击向导入口及 Linux `udev` 规则 |
| `boot/installer/init` & `piano-setup-server.py` | RAM 安装环境 PID 1 初始化脚本（默认块设备只读锁、USB ACM 串口守护、`apfs.ko` 加载）与触控 UI JSON 状态机后端 |
| `boot/installer/ui/*` | `3200×2136` LVGL 触控前端 C11 源码（`main.c`、`ui.c`、`ui.h`、`lv_conf.h`）、SHA‑256 锁定清单 `ui.lock.toml`、离线构建器 `build` 与无头协议测试 `test-protocol` |
| `tools/tests/test_offline_installer.py` | 覆盖上述全部模块的端到端单元与集成测试套件 |

---

## 三、已完成验证 vs 打包机接力步骤

### 1. 已在前序开发机全部跑通的工作

- **代码与全量门禁**：仓库全量 `575` 项 Python 单元测试（含新增 `test_offline_installer.py`）、`check-oss-parity.py`、`check-oss-buildability.py --ref HEAD`、`check-kb-sync.py`、`repro-check.py --public`、`privacy-scan.py` 全部 100% 通过。
- **不依赖大镜像的编译与宿主机实测**：
  - 已编译裸机 Stage 0 选择器 `out/selector/selector.bin`（`12,008 B`，通过 19,869 项 `bootflag` 检查与 14 项反汇编结构审计）；
  - 已拉取并 SHA‑256 校验锁定全部 UI 依赖 `out/installer-ui/inputs/`（LVGL `9.6.1`、`cJSON`、`NotoSansCJKsc-Regular.otf`），并在宿主机用 ASan/UBSan 真编译跑通 `39` 步无头触控交互协议测试；
  - 已跑通 15 套 C/C++20 原生驱动与 Native Metal V2 A830 PM4 宿主机测试（超 2,900 万项断言 0 失败）；
  - 已预编译 `PianoStatus.app`、`PianoMicCheck.app`、`gop-shot`、`piano-brightness-sync`、`piano-brightness-control`、`piano-durability` 等开源用户态组件，并统一上传至本仓 Release `offline-prebuilt-0.7.4`。

### 2. 在存有镜像的 Linux 打包电脑上的接力清单

将以下流程在**存有基础镜像的 Linux 电脑**上依次执行（如果由另一台电脑上的 AI Agent 接手，可直接让它阅读本节执行）：

#### 第 1 步：克隆仓库并解压预编译辅助包到 `out/`

```bash
git clone https://github.com/2211898719/Snapdragon8Elite-Hackintosh.git
cd Snapdragon8Elite-Hackintosh

curl -fLO https://github.com/2211898719/Snapdragon8Elite-Hackintosh/releases/download/offline-prebuilt-0.7.4/piano-offline-prebuilt-0.7.4.tar.gz
tar -xzf piano-offline-prebuilt-0.7.4.tar.gz
rm -f piano-offline-prebuilt-0.7.4.tar.gz
```

解压后直接获得：
- `out/selector/selector.bin`（免重新编译 Stage 0 选择器）
- `out/installer-ui/inputs/`（免联网下载 LVGL / cJSON / 思源黑体）

#### 第 2 步：确认或构建核心系统载荷

- **若该电脑上已经有现成编译好的载荷**（`root.img`、`kc-k273-native.bin`、`piano.adt`、`kernel.macho.trustcache`、`scratch-data.img`、`boot-piano-uefi.img`）：**直接跳到第 3 步**。
- **若该电脑上只有原始输入大镜像**（如 macOS 27.3 `26C5035r` IPSW、Apple CLT `.pkg`、提取的高通固件）：按原仓流程跑一次纯离线 Linux 构建编排脚本产出 `out/` 载荷：
  ```bash
  K273_INPUTS=/path/to/your/k273-inputs \
  CLT_PKG=/path/to/CommandLineTools.pkg \
  bash tooling/linux/build-all-linux.sh
  ```

#### 第 3 步：纯离线编译平板 `aarch64` 触控前端并合成 `piano-installer.img`

利用第 1 步已就位的 `out/installer-ui/inputs/`（全程无需联网，不加 `--fetch`）编译平板端静态 `aarch64` 二进制，并叠加到本地已有的小米平板 8 Pro 主线 Linux RAM 维护镜像（如 `boot-ram-maintenance.img`）及对应内核的 `apfs.ko` 上：

```bash
# 1) 在 Linux aarch64（或配有 aarch64-linux-gnu sysroot 的 Linux x86_64）上纯离线编译触控界面
python3 boot/installer/ui/build --device \
  --inputs ./out/installer-ui/inputs \
  ./out/installer-ui-device

# 2) 离线合成 piano-installer.img 与 ESP 菜单项 esp-installer/
python3 tools/piano-installer-build \
  --from-bootimg /path/to/boot-ram-maintenance.img \
  --ui-bin ./out/installer-ui-device/piano-installer-ui \
  --apfs-ko /path/to/apfs.ko \
  --version 0.7.4 \
  --out ./out/installer-image
```

> **重要说明**：若希望用户在安装阶段设定自定义 macOS 管理员用户名/密码与自动登录，`piano-installer.img` 内核必须具备可写 `apfs` 支持（内核内置 `CONFIG_APFS_FS=y` 或通过 `--apfs-ko` 传入与该 Linux 内核匹配的 `linux-apfs-rw` `apfs.ko`）。

#### 第 4 步：一键打包并校验成品离线懒人包

```bash
python3 tools/piano-pack pack \
  --out ./out/piano-macos-offline-bundle \
  --root-img /path/to/root.img \
  --kc /path/to/kc-k273-native.bin \
  --adt /path/to/piano.adt \
  --trust /path/to/kernel.macho.trustcache \
  --seed /path/to/scratch-data.img \
  --uefi-boot /path/to/boot-piano-uefi.img \
  --selector ./out/selector/selector.bin \
  --installer-img ./out/installer-image/piano-installer.img \
  --esp-installer-dir ./out/installer-image/esp-installer \
  --firmware-dir /path/to/out/firmware \
  --compress-root \
  --version 0.7.4

# 复核全文件 SHA-256 与 ADT 三码脱敏状态
python3 tools/piano-pack verify ./out/piano-macos-offline-bundle
```

（若同时有澎湃 OS3 与 OS4 两套 KC，可将 `--kc` 替换为 `--kc-os3 ... --kc-os4 ...`；若想把 Windows/macOS/Linux 的 `fastboot` 可执行文件也内置进包里，可额外加 `--bin-dir /path/to/platform-tools-dir`。）

#### 第 5 步：分发前真机自测检查表

1. **零写盘 RAM 试跑校验**：
   ```bash
   python3 tools/piano-install pack-personal-ram \
     --bundle ./out/piano-macos-offline-bundle \
     --ram-gb 16 \
     --out ./out/boot-piano-macos-personal.img
   fastboot boot ./out/boot-piano-macos-personal.img
   ```
2. **完整安装与功能验收**：
   - 运行双击脚本（或 `tools/piano-install wizard --bundle ./out/piano-macos-offline-bundle`，或 OTG U 盘启动平板触控界面）执行一次 `android-macos` 双系统安装，设定自定义用户名、密码与开启自动登录；
   - 验证重启后无需连电脑直接出现 **UniXNU 横屏多系统菜单**；
   - 验证倒计时自动进入 **macOS 120 Hz 桌面** 且自动登录到刚设定的自定义管理员账户，系统设置内可正常修改密码；
   - 验证重启后在菜单中选择 **HyperOS** 可正常进入原厂澎湃 OS，再次重启依然回到 UniXNU 多系统菜单。
3. 验收通过后，将 `./out/piano-macos-offline-bundle` 压缩即可直接发给小范围用户开箱即用（切勿将含 Apple 系统文件的最终成品懒人包上传到公开 GitHub 仓库）。

---

## 四、后续迭代与仓库门禁红线（开发者 / AI Agent 必读）

后续在本仓库继续修改代码并提交到 GitHub 前，必须遵守以下仓库约束：

1. **禁止提交二进制与超限文件**：Git 分支内严禁提交 `.img`、`.bin`、`.o`、`.macho`、`.kc`、`.adt`、`.ipsw`、`.zip`、`.tar.gz`、`.zst`、`.pem`、`.key` 以及任何 `> 2 MiB` 的文件（纯开源预编译件统一放到 GitHub Release，含 Apple/高通专有文件的成品懒人包仅做私下离线分发）。
2. **禁止泄露隐私特征**：代码、测试与文档中不得出现真实个人家目录路径（如 `/Users/<个人名>`、`/home/<个人名>`）、局域网 IP（`10.*` / `192.168.*` / `172.16-31.*`）、真实十六进制 MAC 地址（示例统一写 `XX:XX:XX:XX:XX:XX`）或明文密码（示例统一写 `changeme`）。
3. **非正式 KB 版本 Tag 命名规则**：`tools/check-kb-sync.py` 要求所有以 `v*` 开头的 Git Tag 必须在 `docs/kb/versions.json` 注册；因此日常发布预编译辅助 Release 时，Tag 请统一使用 `offline-*` 前缀（如 `offline-prebuilt-0.7.4`）。
4. **每次 `git commit / push` 前必跑的 6 条门禁命令**：
   ```bash
   python3 -m unittest discover -s tools/tests -q
   python3 tools/check-oss-parity.py
   python3 tools/check-kb-sync.py
   python3 tools/repro-check.py --public
   python3 scripts/ci/privacy-scan.py --diff upstream/main
   python3 tools/check-oss-buildability.py --ref HEAD
   ```
