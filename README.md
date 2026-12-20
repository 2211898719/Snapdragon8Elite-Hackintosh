<p align="center">
  <img src="docs/assets/header.webp" alt="Snapdragon8Elite-Hackintosh" width="100%">
</p>

<h1 align="center">Snapdragon8Elite-Hackintosh</h1>

<p align="center">
  <b>在骁龙 8 至尊版平板上，从 UEFI 直接启动 macOS 27 —— 原生零转译 Metal</b><br>
  小米平板 8 Pro · SM8750 · 8 核 Oryon · Adreno 830 · macOS 27.3（26C5035r）
</p>

<p align="center">
  <b>简体中文</b> · <a href="README.zh-TW.md">繁體中文</a> · <a href="README.en.md">English</a>
</p>

<p align="center">
  <a href="docs/zh-CN/install.md">安装教程</a> ·
  <a href="docs/zh-CN/benchmarks.md">跑分与优化</a> ·
  <a href="docs/reproducible-build/PLAN.md">可复现构建</a> ·
  <a href="docs/testkit/FEASIBILITY.md">测试包可行性</a> ·
  <a href="CONTRIBUTING.md">参与贡献</a>
</p>

---

> [!WARNING]
> 本项目仍在实验阶段，一切按现状提供。刷机或启动失败可能让设备暂时无法开机，也可能损坏数据，请务必先备份，只在你不介意风险的设备上试用。本项目是社区独立、非营利的开源工作，与 Apple、高通、小米没有任何官方关系。仓库里没有 Apple 系统文件，也没有高通或小米的固件。

## 这是什么

Snapdragon8Elite-Hackintosh 让 macOS 27 **直接跑在骁龙 8 至尊版（SM8750）平板上**：不用虚拟机，也不借 Linux 宿主。

启动有两条路：

- **RAM 启动（测试首选）**：`fastboot boot` 加载 RAM 镜像（UEFI FD + k27 内核 `kernel-k273-v13.21-fix13-native.macho` + ADT + 载荷），经 DarwinBoot 进入内核，不写 UFS。
- **磁盘安装**：UEFI FD 的引导菜单（`unixnu.toml`：macOS / HyperOS / Linux / Reboot to Bootloader）从 ESP 分区（分区 37）读取载荷，经 DarwinBoot 进入内核。

内核是 Apple 开源 XNU 的 k27 移植线（xnu-12377 + 补丁 0001–0076），由 `UniXNU-xiaomipad8pro` 源码树（`5ba8df86`）构建。驱动基座来自 `lenzhang/UniXNU-xiaomipad8pro`；本项目在此之上增加了 Native Metal V2 原生零转译 GPU 路径、BO/fence 闭环、蓝牙、多系统切换等工作。所有 kext 与 macOS 27.3 自带的 kext 一起链接成 Kernel Collection。

**GPU 零转译**是本项目的核心：AIR → NIR → IR3 → PM4 直接编译成 Adreno 830 原生指令，不经过 Turnip/Vulkan 转译层。桌面合成和系统直接跑在原生驱动上。

## 跑分（Geekbench 7，同一台小米平板 8 Pro）

| 项目 | macOS 27.3（本项目，原生零转译） | Debian Linux（同机） | Windows（同机，文档参考） |
| --- | ---: | ---: | ---: |
| CPU 单核 | **2,479** | 2,639 | 2,350 |
| CPU 多核 | **8,717** | 9,326 | 9,000 |
| GPU Metal | **12,095** | — | 18,800 |

fix13 上 GPU Metal 为 12,022，11 个子测试全部通过。转译路径的历史最高分为 14,387，但主线坚持原生零转译。分数将在正式发布版本上重新实测。测试方法和逐版本优化见[跑分与优化](docs/zh-CN/benchmarks.md)。

## 硬件支持

| 功能 | 状态 | 说明 |
| --- | :---: | --- |
| Oryon CPU（8 核） | ✅ | 全核 SMP |
| Adreno 830 原生 Metal（零转译） | ✅ | 桌面合成和系统直接跑在原生驱动上 |
| 第三方 Metal 应用兼容 | 🔧 | Maps、Torchlight 等应用正在修复 |
| 内置显示器 120Hz | ✅ | 120Hz 刷新率 |
| UFS / APFS 持久安装 | ✅ | macOS 分区 + 持久 Data 存储 |
| 触摸屏 | ✅ | |
| 键盘盖 / 触控板 | ✅ | |
| Wi-Fi | ✅ | |
| 蓝牙 | ✅ | 键盘、鼠标、耳机/扬声器音频、手机配对 |
| AirDrop / Handoff | ✅ | |
| 扬声器 / 麦克风 | ✅ | |
| 电池 / 充电 | ✅ | 原装小米 67W 充电器约 22.5W，80% 充电上限 |
| 摄像头 | ✅ | |
| 硬件视频解码 | ✅ | |
| Safari / Chrome GPU 加速（WebGL 2 / WebGPU） | ✅ | |
| 多系统切换（Android / macOS / Debian） | ✅ | |
| 硬件视频编码、USB 主机 / OTG、外接显示器、自动旋转 | 🔧 | 调试中 |
| 睡眠与唤醒、FaceTime | ⏳ | 待验证 |

✅ 已在实机验证 · 🔧 调试中 · ⏳ 待验证。只在小米平板 8 Pro（原厂 ROM OS3.0.303.0 / OS4.0.5）上验证过；144Hz、指纹和 NPU 不支持。

## 快速开始

可复现构建尚未就绪，脚本正在准备中，见 [docs/reproducible-build/PLAN.md](docs/reproducible-build/PLAN.md)。计划流程如下：

1. 先跑 `tools/doctor.sh` 检查环境和输入哈希。
2. 从你自己下载的 macOS IPSW 和设备原厂分区提取 Apple / 高通文件（本仓库不分发这些文件）。
3. 用 `tools/gen-identity.py` 为本机生成独立的序列号、MLB 和 MAC。
4. `tools/build.sh --profile fix14-21g-ws-on` 构建镜像。
5. `tools/verify.sh --profile fix14-21g-ws-on` 校验各组件哈希。
6. 先用 `fastboot boot` 以 RAM 启动测试，不写入 UFS。

> [!IMPORTANT]
> 每台设备都必须用 `gen-identity.py` 生成自己的身份。不要复制别人的 `config/machine.env`，也不要把自己的提交到仓库（该文件权限为 0600，已被 `.gitignore` 排除）。

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| `src/UniXNU-xiaomipad8pro/` | 设备源码（子模块，含完整历史） |
| `docs/` | 文档：跑分、构建计划、交接与证据 |
| `tools/` | 构建与校验工具（`doctor.sh`、`build.sh`、`verify.sh` 正在准备中；`repro-check.py` 已就绪） |
| `reviews/` | 审查记录 |
| `refs/` | 上游固定参考快照（见 `refs/INDEX.md`） |
| `telemetry/` | 实机跑分与遥测日志（本地证据，未入库） |
| `out/` | 构建输出（不入库） |

## 参与贡献

反馈通过 [GitHub Issues](https://github.com/mccding/Snapdragon8Elite-Hackintosh/issues) 提交，贡献通过 Pull Request。每个 PR 都必须通过 `doctor.sh → build.sh → verify.sh`、更新 `inventory.json`、通过 `tools/repro-check.py`，且不得包含二进制文件或个人数据；涉及设备的变更需附 RAM 启动测试证据。详见 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 致谢

本项目站在这些开源项目的肩膀上（按字母排序）：

- [AFK-surf/xnulinux](https://github.com/AFK-surf/xnulinux) — XNU/Linux 引导与内核参考
- [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) — Apple 开源 XNU（k27 内核基座）
- [Droid-VM/macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM) — k27 内核、KC 工具链与 seed 血统
- [gdsjzh/SnapMetal](https://github.com/gdsjzh/SnapMetal) — 原生零转译 Metal 参考
- [IssacL04/UniXNU-sm8750-common](https://github.com/IssacL04/UniXNU-sm8750-common) — Sm8750Platform 工具包
- [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) — 小米平板 8 Pro 设备源码基座
- [mesa/mesa](https://gitlab.freedesktop.org/mesa/mesa) — freedreno / ir3 / adreno_pm4 设计参考
- [mccding/UniXNU-sheng](https://github.com/mccding/UniXNU-sheng) — UniXNU-sheng 分支参考
- [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) — UEFI 固件框架
- [ry-diffusion/Crimson](https://github.com/ry-diffusion/Crimson) — GPU / 着色器管线参考
- [slwyts/Project-SunUEFI](https://github.com/slwyts/Project-SunUEFI) — SunUEFI 启动与分区命名来源
- [Snapintosh/air2ir3](https://github.com/Snapintosh/air2ir3) — AIR → IR3 着色器编译参考
- [Snapintosh/SnapAdreno](https://github.com/Snapintosh/SnapAdreno) — Adreno 驱动参考
- [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh) — `gen-identity.py` 与文档格式参考
- [torvalds/linux](https://github.com/torvalds/linux) — `drm/msm` / `dma-buf` / `fastrpc` 设计参考
- [UniXNU](https://github.com/UniXNU/UniXNU) — 组织：UniXNU、NativeMetal、Ath12kWifi、DarwinBoot、ArmDTPlatform、AdrenoMetal、GopFramebuffer、UniXNU-sm8550-common
- [u0er/Unixnu-WCN7860-WiFiDriver](https://github.com/u0er/Unixnu-WCN7860-WiFiDriver) — WCN7860 Wi-Fi 驱动参考
- [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) — Adreno 830 / SM8750 参考
- [yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline) — 主线 Linux 内核参考
- [zheznanohana/nekodrop](https://github.com/zheznanohana/nekodrop) — AirDrop / AWDL 协议参考

以及所有贡献者。完整列表见 `refs/INDEX.md`。

## 许可证

本项目原创代码以 [MIT 许可证](LICENSE) 发布，第三方代码说明见 [NOTICE](NOTICE)。各源文件以文件头标注的许可证为准。

## 捐赠

如果这个项目对你有帮助，欢迎请作者喝杯咖啡：

<p align="center">
  <img src="docs/assets/wechat-donate.png" width="200" alt="微信赞赏"><br>
  微信赞赏
</p>
