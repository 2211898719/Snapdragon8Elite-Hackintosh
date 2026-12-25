# 待实机验证修复与调优记录（按独立问题原子提交指南）

> **所属分支**：`fix/siri-mic-awdl-perf`（基于 `main` @ `01e994b` 切出，`main` 分支保持未改动）  
> **当前状态**：**宿主机 ASan/UBSan 单元测试与全仓 6 项 CI 门禁 100% 通过；尚未在小米平板 8 Pro 真机上刷入实测**  
> **关联交接文档**：`docs/zh-CN/HANDOFF.md`

为确保在未实机测试前**绝不产生跨子系统交叉干扰**，本分支上的 4 项修复/调优已严格按子系统拆分为 **4 个文件零重叠、运行期二进制完全独立的原子提交**。在具备 K27 编译环境与真机的机器上，既可以逐个提交单独拣选（`git cherry-pick`）构建测试，也可以在集成测试中对任意单项一键无冲突回滚（`git revert`）或通过运行期参数降级。

---

## 一、四个独立原子提交总览（零文件交叉）

| 序号 | 提交 SHA | 问题域 / 摘要 | 修改文件范围（互不重叠） | 对应编译产物 | 宿主机已通过验证 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **1** | `3dd301fd6b71f46f891076f64256eb055a52db75` | **Siri 麦克风 `AUDIO-003`**：暴露 `IOAudio2` DataSource 选择器（输入 `'imic'` / 输出 `'ispk'`） | `drivers/PianoAudio/*`（5 个）<br>`tooling/native/*`（3 个） | `PianoAudio.kext`<br>`piano-audio-probe` | 19 套 C/C++20 音频宿主机测试（891 项检查）+ 7 项 Python 采集审计单测 |
| **2** | `75e40275a747664ef4b869154e23ff64bf706f0b` | **WCN7860 AirDrop 提速**：5 GHz 同频对齐、264 ms 多时隙驻留、8 槽流水线突发 TX 与即时唤醒 | `drivers/PianoWifi/*`（6 个） | `PianoWifi.kext`<br>`PianoWifiEthernet.kext` | `drivers/include/tests/run.sh` + 24 套 `PianoWifi` 宿主机测试（含 `awdl_host` 8 大套件 755 项检查） |
| **3** | `41789b942369d370b15ad533301fc53493c30a28` | **Oryon CPU 温控与提频**：修复 `87 C` 迟滞释放 bug、应用启动亚毫秒 FastChannel 提频、Balanced 交互底频 | `drivers/PianoThermal/*`（5 个） | `PianoThermal.kext` | `drivers/common/tests/run.sh` + 6 套 `PianoThermal` 宿主机测试 |
| **4** | `c7149a4c19534bf153e6f1638b97b722e74dc8e4` | **Adreno 830 GPU 调优**：12 MiB GMEM `96x32` 对齐 `960x512` 分块器与每绘制 `VFD`/`UBO`/`vec4` 常量合并 | `metal-v2/unixnu-nativemetal/cpp/pm4-a830/*`（5 个） | `NativeAdrenoMetalV2.bundle`（纯用户态，不进 KC） | `compiler_shim_test` + `pm4_a830_flex_test`（开启 `NM_V2_PM4_VALIDATE=1` 硬件包校验） |

---

## 二、分项技术细节、真机验收清单与独立回滚方案

### 1. Siri 麦克风 `AUDIO-003` 数据源修复（`3dd301f`）

- **问题根因**：
  `SiriFoundation` 的 `SOAudioDeviceManager` 在筛选内置语音输入设备时，要求 `IOAudio2Device` 同时满足 `TransportType == BuiltIn`、`DefaultSystemDevice` 以及输入端 `kAudioDevicePropertyDataSource` 返回 `'imic'`（`Suitability >= 100`）。此前 `PianoAudioDevice` 仅暴露了静音开关（Control ID `0`/`1`），未暴露 selector `2` 数据源选择器，导致 Siri 与听写无法自动路由到平板内置麦克风阵列。
- **修改文件**：
  - `drivers/PianoAudio/AudioDataSource.h`
  - `drivers/PianoAudio/AudioControl.h`
  - `drivers/PianoAudio/PianoAudioDevice.cpp`
  - `drivers/PianoAudio/tests/control_host.c`
  - `drivers/PianoAudio/tests/data_source_host.cpp`
  - `tooling/native/piano-audio-probe.c`
  - `tooling/native/check-audio-control-capture.py`
  - `tooling/native/tests/test_audio_control_capture.py`
- **独立构建命令**（在配有 `PIANO_K27_TREE` 的编译机上）：
  ```bash
  bash tooling/k27/build-native-piano-audio.sh
  ```
- **真机验收清单**：
  1. 在真机 macOS 编译并运行 `tooling/native/piano-audio-probe.c`，确认输入设备输出 `input_data_source=imic`、输出设备输出 `output_data_source=ispk`；
  2. 运行 `python3 tooling/native/check-audio-control-capture.py <probe.txt> <ioreg.txt>` 确认审计全绿；
  3. 打开系统设置 → 声音 → 输入，确认类型显示为内置麦克风；唤醒 **Siri** 与键盘**听写（Dictation）**，验证波形跳动与语音识别正常，且不影响四扬声器外放与静音键。
- **单独拣选 / 单独回滚**：
  ```bash
  # 仅在 main 上单独测试此项：
  git checkout -b verify/siri-mic main && git cherry-pick 3dd301fd6b71f46f891076f64256eb055a52db75

  # 在集成分支上单独回滚此项（零冲突）：
  git revert 3dd301fd6b71f46f891076f64256eb055a52db75
  ```

---

### 2. WCN7860 AirDrop / AWDL 信道对齐与吞吐优化（`75e4027`）

- **问题根因与优化点**：
  1. **同频对齐与连续驻留**：当 `en0` 已关联 5 GHz Wi‑Fi 时，`NwAwdlProto` Master 信道序列现自动优先对齐 `44`（5220 MHz）或 `149`（5745 MHz）社交信道，并修复 `nw_awdl_proto_consecutive_slot_dwell_ms` 使其合并最多 4 个连续非零同频时隙（单次 ROC 连续驻留由 `66 ms` 提升至最高 `264 ms`），同频/轻载 ROC 间隙缩短至 `8 ms` / `16 ms`；
  2. **8 槽流水线 TX 与无损回压**：`P2pRocEngine` 与 `PianoWifi::awdlEngineTurn` 由单帧串行等待 `MGMT_TX_COMPLETION` 升级为 8 槽并发流水线（`18,432 B` DMA 池），突发数据期间自动穿插到期的 PSF/MIF 同步帧，并在 CE 环满（`rc == 0`）时保持队列头部不丢包重试，避免 AirDrop TCP 拥塞窗口崩溃；
  3. **大容量队列与零空泡调度**：AWDL TX/RX 环扩容至 `256` 槽、单轮 RX 批处理提升至 `64` 帧、`HTT_ERR_DST` 单轮排空提升至 `256` 项、`awdl0` 链路速率上报提升至 `866 Mbps`，并新增 `notifyAwdlImmediateTurn()` 消除工作线程 `2–20 ms` 睡眠空泡。
- **修改文件**：
  - `drivers/PianoWifi/NwAwdlProto.h`
  - `drivers/PianoWifi/NwAwdlProto.c`
  - `drivers/PianoWifi/PianoWifiAwdl.h`
  - `drivers/PianoWifi/WifiAwdlEngine.h`
  - `drivers/PianoWifi/PianoWifi.cpp`
  - `drivers/PianoWifi/tests/awdl_host.cpp`
- **独立构建命令**（因 `PianoWifiEthernet` 引用了 `PianoWifiAwdl.h` 中的 `kAwdlLinkSpeedBps`，需同时编译两个 kext）：
  ```bash
  bash tooling/k27/build-native-piano-wifi.sh
  bash tooling/k27/build-native-piano-wifi-ethernet.sh
  ```
- **真机验收清单**：
  1. 执行 `sysctl machdep.piano_wifi_awdl_hw` 观察 `en=1`、`freq`、`peers`、`psf`、`mif`、`data` 计数正常增长且无 `err` 异常激增；
  2. **同频场景**：平板与 Mac / iPhone 连接同一 5 GHz Wi‑Fi，互传 `500 MB+` 文件，记录 AirDrop 吞吐率并确认传输期间 `en0` 网页/流媒体不断流；
  3. **异频/仅连接路由或未连路由场景**：断开 Wi‑Fi 仅开 Wi‑Fi 开关 + 蓝牙与 iPhone / Mac 互传文件，以及平板连 2.4 GHz / DFS 信道时测试发现延迟与大文件完整性（SHA‑256 一致）；
  4. 测试睡眠唤醒（合盖/亮屏）一次，确认 `piano_wifi_net_awdl_sleep_quiesce` 正常排空 8 槽流水线且无内核栈/锁异常。
- **免重编运行期降级开关 & 单独回滚**：
  ```bash
  # 运行期临时关闭原生 AWDL（修改 UniXNU boot-args）：
  # piano-wifi-awdl=0

  # 仅在 main 上单独测试此项：
  git checkout -b verify/wifi-awdl main && git cherry-pick 75e40275a747664ef4b869154e23ff64bf706f0b

  # 在集成分支上单独回滚此项（零冲突）：
  git revert 75e40275a747664ef4b869154e23ff64bf706f0b
  ```

---

### 3. Oryon CPU `87 C` 热敏迟滞修复与启动/交互提频（`41789b9`）

- **问题根因与优化点**：
  1. **`95 C -> 87 C` 迟滞释放 bug 修复**：`Perf.h` 与代码注释均设计满血表在 `95 C` 触发限频、降温至 `87 C`（`8 C` 迟滞）后逐级释放，但 `PianoThermal.cpp` 启动参数 `piano-cpufreq-fullopp-release` 默认值误写为 `95`，导致芯片在 `94–95 C` 边界反复升频/降频震荡；现修正默认值为 `87`；
  2. **亚毫秒级应用启动提频**：`launchListener` 捕获 `.app/Contents/MacOS/` 启动时直接调用 `boostLaunchNow()` 通过 SCMI FastChannel 立即拉升双簇频率（严格受热敏 `ds.clampLevel` 上限钳制），消除原 `100 ms` 温控轮询等待延迟；
  3. **交互突发底频与双核 Prime 多核底频**：在 Balanced 与 High Power 模式启用仅活跃期生效的 `1.69 GHz` 交互突发底频（空闲立即回落 `1017.6 MHz`），并修正双核 Prime 簇在 High Power 模式下的多核底频核心数判定（`minMtCores = 2`）。
- **修改文件**：
  - `drivers/PianoThermal/Schedutil.h`
  - `drivers/PianoThermal/SchedulerCallbacks.inc`
  - `drivers/PianoThermal/PianoThermal.cpp`
  - `drivers/PianoThermal/tests/thermal_host.cpp`
  - `drivers/PianoThermal/tests/envelope_governor_host.cpp`
- **独立构建命令**：
  ```bash
  bash tooling/k27/build-native-piano-thermal.sh
  ```
- **真机验收清单**：
  1. 静置待机 3 分钟，观察双簇频率仍正常回落至最低档（无待机功耗抬升）；
  2. Balanced 模式下冷启动 Safari / 系统设置 / 终端，对比启动首帧响应速度与窗口拖拽流畅度；
  3. 连续多核满载压测至 SoC 触及 `95 C` 触发限频后停止负载，确认温度回落到 `87 C` 以下才恢复满血 OPP，无 `94–95 C` 锯齿抖动。
- **免重编运行期降级开关 & 单独回滚**：
  ```bash
  # 在真机 macOS 运行期一键关闭启动/输入提频（无需重启）：
  sudo sysctl -w machdep.piano_cpufreq_boost=0

  # 或通过 UniXNU boot-args 单独覆盖参数（无需重编 kext）：
  # piano-cpufreq-fullopp-release=95 piano-cpufreq-boosts=0

  # 仅在 main 上单独测试此项：
  git checkout -b verify/oryon-thermal main && git cherry-pick 41789b942369d370b15ad533301fc53493c30a28

  # 在集成分支上单独回滚此项（零冲突）：
  git revert 41789b942369d370b15ad533301fc53493c30a28
  ```

---

### 4. Adreno 830 12 MiB GMEM 分块与 PM4 绘制状态合并（`c7149a4`）

- **问题根因与优化点**：
  1. **12 MiB GMEM `96x32` 对齐分块器**：此前 `gmem_a830.cpp` 沿用了 A740 的 `512x512`（`32x16` 对齐）上限，不仅未满足 Adreno 830 Gen8 `96x32` 硬件宏块对齐，还浪费了 12 MiB GMEM 容量；现针对 Adreno 830 启用 17 档 `96x32` 对齐候选表（最高 `960x512`，严格校验 `(tw * min_cpp) % 64 == 0`、`1 Bpp -> tw % 192 == 0` 及 16 KiB 附件对齐），使平板原生 `3200x2136` 渲染 Pass 分块数由 **35 块降至 20 块（减少 42.9% Tile Replay 开销）**，同时完整保留 A740/A750 兼容分支；
  2. **连续同 PSO 绘制 PM4 状态合并**：在同一 Pass / Tile / IB2 段内 `skip_sp_config == 1` 时，自动跳过未变更的 `VFD` 顶点缓冲/指令包、`ST6_UBO` 描述符加载以及值未变化的 `ST6_CONSTANTS`（按单 `vec4` 粒度追踪脏区间；切换 Pass、GMEM Tile、IB2、SYSMEM 分段或 PSO 时自动全量重发）。
- **修改文件**：
  - `metal-v2/unixnu-nativemetal/cpp/pm4-a830/src/gmem_a830.cpp`
  - `metal-v2/unixnu-nativemetal/cpp/pm4-a830/src/pm4_a830_cabi.cpp`
  - `metal-v2/unixnu-nativemetal/cpp/pm4-a830/vendor_nmv2/include/nmv2_pm4_a830.h`
  - `metal-v2/unixnu-nativemetal/cpp/pm4-a830/vendor_nmv2/src/nmv2_pm4_encoder.c`
  - `metal-v2/unixnu-nativemetal/cpp/pm4-a830/tests/pm4_a830_flex_test.cpp`
- **独立构建命令**（纯用户态 Bundle，**不涉及内核 KC，可在真机用户态直接替换测试**）：
  ```bash
  bash metal-v2/build-bundle-f1-a830-debian.sh
  ```
- **真机验收清单**：
  1. 在 `3200x2136` 桌面运行 WindowServer / Safari / `nm-gpubench` 及多层混合 UI 动画，检查画面边缘 Tile 拼接处无撕裂、黑块或采样错位；
  2. 运行多 Draw Call 3D / UI 场景，确认内核日志无 Adreno 830 GPU page fault / hang，且 CPU 侧 PM4 编码耗时与帧率稳定提升；
  3. 用 `NM_A830_CONST_DIRTY=0` 与默认开启状态对同一 Metal 程序做 A/B 画面与帧率对比。
- **免重编运行期降级开关 & 单独回滚**：
  ```bash
  # 在真机启动单个 Metal 应用时关闭常量/UBO 脏合并做 A/B 排查（无需重编）：
  NM_A830_CONST_DIRTY=0 /Applications/YourApp.app/Contents/MacOS/YourApp

  # 仅在 main 上单独测试此项：
  git checkout -b verify/a830-metal main && git cherry-pick c7149a4c19534bf153e6f1638b97b722e74dc8e4

  # 在集成分支上单独回滚此项（零冲突）：
  git revert c7149a4c19534bf153e6f1638b97b722e74dc8e4
  ```

---

## 三、推荐的真机零交叉分步验证流程（SOP）

为避免多个未实机验证的改动同时上机导致问题难以归因，建议按以下顺序推进：

1. **优先零写盘测试纯用户态第 4 项（Adreno 830 `NativeAdrenoMetalV2.bundle`）**：无需重编或刷写 `kc-k273-native.bin`，可直接在现有可启动系统上替换/挂载测试并支持环境变量秒级回退。
2. **使用 `fastboot boot` 临时 RAM 镜像逐个测试内核驱动（1 → 3 → 2）**：
   - 每次只从 `main` 拣选一个提交（或逐个叠加已通过真机验收的提交）编译对应 kext 并打包进个人试跑 RAM 镜像（不改写平板 UFS 分区）：
     ```bash
     python3 tools/piano-install pack-personal-ram \
       --bundle ./out/piano-macos-offline-bundle \
       --ram-gb 16 \
       --out ./out/boot-piano-verify.img
     fastboot boot ./out/boot-piano-verify.img
     ```
   - 建议顺序：先测逻辑最独立的 **`PianoAudio`（提交 1）** → 再测 **`PianoThermal`（提交 3）** → 最后测涉及多设备射频交互的 **`PianoWifi`（提交 2）**。
3. **逐项合入 `main` 并更新离线懒人包**：每有一项在真机验收通过，即可单独 `git cherry-pick <SHA>` 合入 `main`（若全部 4 项均验收通过，可直接将 `fix/siri-mic-awdl-perf` 快进合入 `main`），随后按 `docs/zh-CN/HANDOFF.md` 重新生成离线懒人包。
