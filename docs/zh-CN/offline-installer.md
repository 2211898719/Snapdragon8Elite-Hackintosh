# 小米平板 8 Pro (`piano`) 成品离线懒人包打包与安装指南

> **16 GB + 512 GB 版本请用[无镜像更新指南](piano-16-512.md)**，其中包含 Apple、小米官方下载、哈希校验、本机 RAM 更新与回退步骤。本页其余内容介绍旧的通用安装器，不能直接用于这个更新包。请勿混用旧版触控安装器、启动镜像和新内核。

本指南面向两类读者：

1. **打包维护者**：在你已经拥有编译产物/基础镜像的电脑上，将构建产物一键封装为**脱敏、免编译、全配置通用**的成品离线懒人包（一套懒人包同时通吃 256 GB / 512 GB / 1 TB 存储、8 / 12 / 16 / 24 GB 内存、BOE / CSOT 两种屏幕面板以及澎湃 OS3 / OS4 底包）。
2. **终端使用者**：无需配置任何交叉编译环境、无需下载源码或数十 GB 依赖，支持**平板屏幕 3200×2136 全触控图形界面安装**或 **Windows / macOS / Linux 双击向导一键安装**，安装时直接设定你自己的 **macOS 管理员用户名、密码与开机自动登录**，并默认配置好**免电脑开机多系统菜单**。

---

## 一、核心架构特性

| 特性 | 说明 |
| :--- | :--- |
| **单包通吃全配置** | `root.img` 为固定大小的只读 `SHNGROOT` 系统卷；用户可写数据通过 `PersistOverlay` 在安装时按目标平板实际 `macos` 分区尾部动态计算 `data_store_lba`，无需像固定镜像方案那样按 256G/512G 分别打包。 |
| **自动脱敏与单机注入** | `tools/piano-pack` 导出时自动剥离维护者 `piano.adt` 中的序列号、MLB、Wi‑Fi/蓝牙 MAC、UDID 与 NVV3 NVRAM 区块；安装时在目标平板本地自动生成（或复用已有）专属 `machine.env` 并通过 `Gate 6A` 校验。 |
| **自定义管理员与自动登录** | 触控界面与电脑端安装向导均支持在安装阶段直接设定自己的 macOS 管理员账户名、密码（PBKDF2‑SHA512 + `;DisabledTags;SecureToken`）以及**开机自动登录开关**（自动生成 `/private/etc/kcpassword` 与 `com.apple.loginwindow.plist`）。 |
| **免电脑开机多系统菜单** | 默认打包并采用原厂 `boot_a` 同款 `rollback_index` 本地 AVB 签名 Stage 0 选择器，配合 `macos_esp` 上的 `EFI/UniXNU/unixnu.toml` 横屏菜单，日常开机无需连接电脑即可在 `macOS`、`HyperOS`、`Ubuntu Linux`、`Install and update` 与 `Fastboot` 之间自由切换。 |
| **无损升级与一键还原** | `update` 模式完整保留个人数据与三码，并自动备份上一版内核生成 `macOS (Previous)` 回滚项；`restore-android` 一键还原备份的原厂 `boot_a` 并将空间归还给 `userdata`。 |

---

## 二、维护者指南：在已有镜像的电脑上制作成品离线懒人包

全程**零强制联网下载**。只需把你另一台电脑上已有的构建产物或源码缓存目录通过参数传入即可。

### 1. （可选）离线编译 3200×2136 平板触控安装器前端 `piano-installer-ui`

如果你本地已有 LVGL `v9.6.1`、cJSON `v1.7.19` 与 `NotoSansCJKsc-Regular.otf`（SHA‑256 锁定见 `boot/installer/ui/ui.lock.toml`），放入同一个本地目录（例如 `./local-ui-inputs/`，支持解压后的 `lvgl/`、`cJSON/` 目录或原始 `.tar.gz` 压缩包）：

```bash
# 在 Linux aarch64 主机或交叉编译环境中离线编译触控前端二进制
boot/installer/ui/build --inputs ./local-ui-inputs --out ./out-ui

# （可选）在宿主机运行 ASan/UBSan 无头触控协议自检（零设备依赖）
boot/installer/ui/test-protocol --inputs ./local-ui-inputs
```

> 提示：若在联网机器上首次准备依赖缓存，可显式加 `--fetch` 让脚本下载并校验 SHA‑256 后缓存到目录中；默认不加 `--fetch` 时绝不发起任何网络请求。

### 2. 离线合成 `piano-installer.img`（RAM 安装环境）

基于本地已有的小米平板 8 Pro 主线 Linux RAM 维护镜像（如 `boot-ram-maintenance.img`，或显式传入 `--kernel Image --initramfs initramfs.cpio.gz --dtb piano.dtb`），叠加触控界面、Python 安装状态机与可选的 `apfs.ko`（用于在平板端直接挂载定制 `scratch-data.img` 管理员账户）：

```bash
python3 tools/piano-installer-build \
  --from-bootimg /path/to/boot-ram-maintenance.img \
  --ui-bin ./out-ui/piano-installer-ui \
  --apfs-ko /path/to/apfs.ko \
  --version 0.7.4 \
  --out ./out-installer
```

输出目录 `./out-installer/` 将生成：
- `piano-installer.img`：供 `fastboot boot` 启动的 RAM 安装镜像（绝不直接刷入分区）。
- `esp-installer/`：包含 `Image`、`initramfs.img`、`piano.dtb`、`cmdline`，打包进离线包后会自动部署到平板 ESP 的 `EFI/piano-installer/`，在开机菜单中提供免电脑的 **`Install and update`** 入口。

### 3. 一键封装通用成品离线懒人包 (`tools/piano-pack`)

```bash
python3 tools/piano-pack pack \
  --out ./piano-macos-offline-bundle \
  --root-img /path/to/root.img \
  --kc-os3 /path/to/kc-os3.macho \
  --kc-os4 /path/to/kc-os4.macho \
  --adt /path/to/piano.adt \
  --trust /path/to/kernel.macho.trustcache \
  --seed /path/to/scratch-data.img \
  --uefi-boot /path/to/boot-piano-uefi.img \
  --selector /path/to/selector.bin \
  --installer-img ./out-installer/piano-installer.img \
  --esp-installer-dir ./out-installer/esp-installer \
  --firmware-dir /path/to/out/firmware \
  --compress-root \
  --version 0.7.4
```

- 如果你的内核集合不区分底包，也可以只传 `--kc /path/to/kernel.macho`。
- `--compress-root` 会调用本地 `zstd` 将 ~25 GB 的 `root.img` 压缩为 ~9 GB 的 `payloads/root.img.zst`，同时在 `install.json` 中记录压缩前后双份 SHA‑256。
- 如果你希望连 `fastboot` 可执行文件也一并随包分发，可通过 `--bin-dir ./platform-tools-bundle` 放入 `windows/fastboot.exe`、`macos/fastboot`、`linux/fastboot`。
- 制作日后仅用于更新内核与驱动的轻量升级包时，去掉 `--root-img` 并加上 `--update-only` 即可（体积仅百余 MB）。

打包完成后，随时可离线复核完整性与隐私脱敏状态：

```bash
python3 tools/piano-pack verify ./piano-macos-offline-bundle
```

生成的 `./piano-macos-offline-bundle/` 目录结构自包含跨平台运行环境，直接压缩发给小范围测试用户即可：

```text
piano-macos-offline-bundle/
├── install.json               # 懒人包清单（含全部载荷大小、SHA-256 与版本信息）
├── install_windows.bat        # Windows 双击安装向导
├── install_macos.command      # macOS 双击安装向导
├── install_linux.sh           # Linux 一键安装向导
├── payloads/                  # 脱敏 ADT 模板、KC、trustcache、Data seed、root.img(.zst)、selector、UEFI 等
└── runtime/                   # 自包含纯 Python 安装引擎（用户无需克隆 Git 仓库）
```

---

## 三、使用者指南：零编译直接安装

### 安装前准备

1. 平板已解锁 Bootloader（`unlocked: yes`），电量建议 **≥ 50%**。
2. 重要个人数据已备份（首次全新安装切分 `userdata` 会清空平板内原有 Android 应用数据）。
3. 电脑已安装 **Python 3.10+**（Windows / macOS / Linux 均可，**无需安装任何第三方 pip 依赖**；Windows 串口通信直接基于系统内置 `kernel32` 实现），且具备 `fastboot`（若懒人包 `bin/` 目录已内置则自动调用）。
   - **Linux 电脑首次连接提示**：若开启了 `ModemManager` 或非 `root` 用户无串口权限，先执行一次包内附带的 `udev` 规则：
     ```bash
     sudo install -m 644 runtime/tooling/offline/70-piano-macos-installer.rules /etc/udev/rules.d/
     sudo udevadm control --reload && sudo udevadm trigger
     ```
4. 按住平板 **音量减 + 电源键** 进入 **Fastboot** 模式（屏幕显示 `FASTBOOT` 字样），用 USB 数据线连接电脑。

---

### 方式 A：双击电脑端向导一键安装（Windows / macOS / Linux）

1. 解压离线懒人包。
2. 根据你的电脑系统双击运行：
   - **Windows**：双击 `install_windows.bat`
   - **macOS**：双击 `install_macos.command`（或在终端运行 `./install_macos.command`）
   - **Linux**：在终端运行 `./install_linux.sh`
3. 按中文交互提示依次选择：
   - **操作模式**：`1) 全新安装 macOS + 免电脑开机多系统菜单（推荐保留澎湃 OS 双系统）`
   - **分区布局**：
     - `android-macos`（默认推荐：保留澎湃 OS + macOS 双系统）
     - `android-linux-macos`（澎湃 OS + Ubuntu 预留分区 + macOS 三系统）
     - `macos`（纯享单系统 macOS，最大化 macOS 可用空间）
     - `linux-macos`（Ubuntu 预留分区 + macOS 双系统）
   - **语言与时区**：默认 `zh_CN`（简体中文 · 中国大陆，东八区），可选 `zh_TW`、`en_US`、`en_GB`、`ja_JP`、`ko_KR`。
   - **设定你的 macOS 管理员账户**：
     - 输入你想设置的**管理员用户名**（小写字母开头，如 `alice`）
     - 输入并确认你的 **macOS 登录密码**
     - 选择是否开启**开机自动登录**（默认开启：开机免输密码直达 macOS 桌面；也可选择关闭以在登录界面输入密码）
4. 向导会先连接平板读取硬件配置，并打印完整的**只读变更预览计划（Dry‑Run Plan）**（包括保留的原厂分区、动态计算的 `PersistOverlay` 容量与 `data_store_lba`、自动匹配的 OS3/OS4 内核以及多系统菜单项）。
5. 核对无误后输入 `INSTALL` 回车，安装器将自动完成：
   - 冷备份原厂 GPT 分区表与原厂 `boot_a.img`（同时保存在电脑 `piano-work/backup/` 与平板 ESP `EFI/piano-installer/backup/`）；
   - 安全无损切分尾部空间（严格保护 `userdata` 之前的全部原厂固件分区，若检测到已有 `windows` 分区也自动保护不覆盖）；
   - 流式写入并全量回读校验 `root.img` 的 SHA‑256；
   - 生成本机专属三码注入 ADT（内存通过 `Gate 6A` 门禁）并定制你的 macOS 管理员账户与自动登录配置；
   - 部署 4K 扇区 FAT32 `macos_esp`（含免电脑 `unixnu.toml` 多系统菜单）以及本地 AVB 签名的 Stage 0 `boot_a` 并标记 A 槽启动成功；
   - 自动重启进入免电脑多系统菜单。

---

### 方式 B：在平板屏幕上全触控图形界面安装

如果你更喜欢直接在平板 3200×2136 触控屏上点选操作：

1. 将离线懒人包目录拷入 FAT32/exFAT U 盘（或通过电脑向导选 `4) 仅在平板屏幕上启动触控图形安装界面`）：
   ```bash
   python3 runtime/tools/piano-install boot-touch-ui --bundle .
   ```
2. 平板进入横屏图形安装器后（若通过 OTG 接入拷有离线懒人包的 U 盘，安装器会自动识别本地包并**自动跳过 Wi‑Fi 下载页**）：
   - 点击 **开始**（右上角支持随时中英文切换）；
   - 选择 **布局**（实时显示各系统分配的 GB 容量条）与 **语言地区**；
   - 在 **macOS 管理员** 页面使用屏幕触控键盘输入你自己的**用户名**、**密码**，并点选 **开机自动登录：已开启 / 已关闭** 切换按钮；
   - 在确认页核对“将清空”与“保留”的数据项，**按住按钮 2 秒** 开始安装，完成后自动倒计时重启进入 macOS。

---

### 方式 C：高级命令行与自动化配方 (`tools/piano-install`)

所有写盘子命令在**不加 `--execute` 时均为只读 Dry‑Run 预览**，绝对不会向平板写入任何字节：

```bash
# 1. 仅探测平板硬件信息、分区布局与电池状态（零写入）
python3 tools/piano-install inspect --bundle ./piano-macos-offline-bundle

# 2. 使用 TOML/JSON 配方文件预览安装计划（Dry-Run，零写入）
cat > my-account.toml <<'EOF'
[settings]
region = "zh_CN"
user = "alice"
password = "changeme"
auto_login = true
EOF

python3 tools/piano-install install \
  --bundle ./piano-macos-offline-bundle \
  --layout android-macos \
  --recipe ./my-account.toml

# 3. 确认计划无误后正式执行安装
python3 tools/piano-install install \
  --bundle ./piano-macos-offline-bundle \
  --layout android-macos \
  --recipe ./my-account.toml \
  --erase-android \
  --execute

# 4. 免刷写 UFS：纯离线合成单机专属 RAM 试跑镜像（用于 fastboot boot 体验）
python3 tools/piano-install pack-personal-ram \
  --bundle ./piano-macos-offline-bundle \
  --ram-gb 16 \
  --bt-mac XX:XX:XX:XX:XX:XX \
  --out ./boot-piano-macos-personal.img
```

---

## 四、免电脑开机多系统菜单与日常维护

### 1. 日常免电脑开机与系统切换

安装完成后，每次正常开机都会直接进入 **UniXNU 横屏多系统菜单**（默认等待 5 秒自动进入 `macOS`）：
- **macOS**：进入日常 120 Hz 原生 macOS（若开启了自动登录则直接进入桌面）。
- **HyperOS**：通过 Stage 0 启动标志一键无损切回原厂澎湃 OS（双系统模式下可用）。
- **Ubuntu Linux**：引导预留或已安装的 Ubuntu Linux 分区（三系统/`linux-macos` 布局下可用）。
- **Install and update**：直接从平板 ESP 启动内置触控安装与维护环境，全程无需电脑。
- **Fastboot / Restart / Power off**：一键进入 ABL Fastboot、重启或关机。

### 2. 日后无损升级 (`update`)

拿到新版离线包（完整包或轻量 `--update-only` 升级包）后：
- 在双击向导中选择 `2) 无损升级已安装的 macOS 内核、驱动与开机菜单`，或运行：
  ```bash
  python3 tools/piano-install update --bundle ./piano-macos-update-bundle --execute
  ```
- 升级过程**完全保留**你的 macOS 个人数据（`PersistOverlay` 数据区与已定制的 `scratch-data.img`）、本机三码 `machine.env` 以及澎湃 OS 数据，并自动将旧版内核移入 `EFI/UniXNU/Payloads/previous/`，在开机菜单中生成 **`macOS (Previous)`** 一键回滚入口。

### 3. 一键卸载并恢复原厂澎湃 OS (`restore-android`)

若需彻底移除 macOS 并把全部存储空间归还给澎湃 OS：
- 在双击向导中选择 `5) 卸载 macOS 并恢复原厂澎湃 OS`，或运行：
  ```bash
  python3 tools/piano-install restore-android --execute
  ```
- 安装器会自动从备份还原未修改的原厂 `boot_a`（校验无 Stage 0 选择器残留且 AVB 完整），并将 `macos_esp`、`macos` 等分区空间合并回原厂 `userdata`（若有独立 `windows` 分区仍保持不动）。
