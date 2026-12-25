# USB-Host 常驻仲裁与 Type-C DisplayPort / HDMI 副屏实现记录（按子系统原子提交与实机验证指南）

> **所属分支**：`fix/usbhost-dp-altmode`（基于 `main` @ `01e994b` 独立切出，`main` 与 `fix/siri-mic-awdl-perf` 分支均保持原样未改动）  
> **当前状态**：**宿主机 ASan/UBSan + `-Wframe-larger-than=2048` 寄存器级仿真单测与全仓 6 项 CI 门禁 100% 通过；尚未在小米平板 8 Pro 真机上刷入实测**  
> **关联文档**：`docs/zh-CN/HANDOFF.md`、`docs/zh-CN/UNVERIFIED-FIXES-GUIDE.md`、`docs/drivers/displayport.md`、`docs/drivers/usb-host.md`

为确保在缺乏真机验证前**绝不破坏现有 USB Gadget（`COM4/COM5/COM6` 调试串口 + ECM 网卡）、PD 快充遥测与其他已工作驱动**，本分支遵循两项核心安全准则：

1. **按子系统严格拆分原子提交（零文件交叉）**：全部代码改动按独立硬件/软件层拆为 **4 个互不重叠的原子提交**，支持单独拣选（`git cherry-pick`）或对任意子系统零冲突回滚（`git revert`）。
2. **默认零副作用 + 死人租约（Dead-Man Safety Lease）硬件保护**：所有可能翻转 Type‑C 角色、VBUS 供电、DIO4485 SBU 模拟开关或 QMP Combo PHY 模式的开关（`host`、`source`、`sinkhost`、`drswap`、`dp`）开机默认均为 `0`。实机测试时通过 `piano-usbc-ctl arm <profile> --lease 60` 限时授权；一旦终端失联或倒计时归零，内核 `PolicyStore` 自动将全部高风险开关清零并退回安全的 USB Device 模式。

---

## 一、四个独立原子提交总览（零文件交叉）

| 序号 | 提交 SHA | 子系统 / 摘要 | 修改文件范围（互不重叠） | 对应编译产物 | 宿主机已通过验证 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **1** | `4957e88adaafe9c9e1c6c71bcf81b873ba16f9a9` | **USB-C 死人租约仲裁器与有界 `SET_UOR` 中继**：`machdep.piano_usbc.*` 12 开关 `PolicyStore` + 共享邮箱 `0x00810009` | `drivers/include/*`（2 个）<br>`drivers/PianoPower/*`（5 个） | `PianoPower.kext` | `drivers/include/tests/run.sh` + 5 套 `PianoPower` USBC 宿主机测试（含 `usbc_wake_otg_mux_host` 145 项、`contract_init_host` 9223 项） |
| **2** | `121e1aa7d296ab00f89c384a8b1bc4d7d5e433a8` | **USB-Host PD 扩展坞 DR-Swap 闭环与 Pin D 并发保护**：连通共享邮箱 `UsbcDrSwapBroker` + `planQmpPinD` 无损带起 USB3 | `drivers/PianoUsbHost/*`（3 个） | `PianoUsbHostStack.kext`<br>`PianoUsbHostStackA2.kext` | 11 套 `PianoUsbHost` 宿主机测试（含 `session_lifecycle_host` 新增 Pin C/E 跳过与 Pin D USB3+DP2 寄存器测试） |
| **3** | `9a7f9a4c23780373d7e7f8a4048bc7d7554ad7fa` | **Type-C DP / HDMI 转换分支、QMP/DIO4485 路由、音频 SDP 与 Level 2–4 状态机** | `drivers/PianoDp/*`（11 个）<br>`tooling/k27/build-native-piano-dp.sh`<br>`docs/reproducible-build/inventory.json` | `PianoDp.kext` | 6 套 `PianoDp` 宿主机测试（含 `dp_hdmi_branch_host`、`dp_audio_sdp_host`、`qmp_combo_mux_host`、`dp_controller_host` 44 项检查 + `<2048 B` 栈帧门禁） |
| **4** | `8cbd5bfcb4aebcc6a931046b0365032ed6ce82fd` | **原生 `arm64e` 死人租约控制工具 `piano-usbc-ctl`**：支持 `arm` / `renew` / `panic` 与 6 套测试预设 | `tooling/native/piano-usbc/*`（3 个） | `piano-usbc-ctl`（纯用户态 CLI） | `test_piano_usbc_ctl_host.sh` 模拟 sysctl 全路径测试（27 项检查 0 失败） |

> **拣选依赖关系说明**：
> - 提交 **1 (`4957e88`)** 与提交 **4 (`8cbd5bf`)** 均可直接在 `main` 上完全独立拣选构建；
> - 提交 **2 (`121e1aa`, `PianoUsbHost`)** 与提交 **3 (`9a7f9a4`, `PianoDp`)** 仅依赖提交 **1 (`4957e88`)** 导出的 `_piano_usbc_*` 契约符号，**2 与 3 之间完全解耦、互不依赖**（可单独构建 `1 + 2` 仅测 USB‑Host/扩展坞，或单独构建 `1 + 3` 仅测 DP/HDMI 副屏）。

---

## 二、分项技术细节、独立构建与单测命令

### 1. `PianoPower` USB-C 死人租约仲裁器与共享邮箱 `SET_UOR`（`4957e88`）

- **解决的核心缺口**：
  1. `main` 分支中 `PianoPower` 独占 ADSP UCSI 共享邮箱（`0x800b`），此前仅允许 `GET_CONNECTOR_STATUS`，未提供向外置 PD 充电扩展坞发起数据角色切换（`SET_UOR`）的受控通道；
  2. 缺少跨 `PianoPower`、`PianoUsbHost`、`PianoDp` 统一读取且带自动超时降级的内核级运行期安全租约存储。
- **关键实现**：
  - 新增 `drivers/include/PianoUsbcArbiter.h`（`BSD-2-Clause-Patent`）：实现 `pianousbc::PolicyStore`（12 个运行期开关：`host`、`host_deadline_s`、`strict`、`source`、`sinkhost`、`repeater`、`drswap`、`dp`、`lanes`、`dio_usb`、`lease_s`、`nopan`）与 `PianoUsbcPlan` 实时遥测快照。租约超时后 `policyGet()` 自动强制清零 `host/source/sinkhost/drswap/dp`；
  - 在 `drivers/PianoPower/ChargeContract.h` 实现白名单有界命令提交 `piano_contract_submit_command`：仅放行 Connector 1 的 `SET_UOR`（`0x00810009`，请求 DFP、`AcceptSwaps=0`）。若对端（普通充电头或不支持 DR_Swap 的线材）返回 `CCI_NOT_SUPPORTED` 或 `CCI_ERROR`，自动读取 `GET_ERROR_STATUS (0x07)` 并通过 `ext_done_seq/ext_cci/ext_error` 回传结果，**绝不触发 `piano_contract_fail()` 熔断正常的电池/快充监控**；在 `gOtgActive` 或 `gCpSessionActive`（高压电荷泵快充激活）期间严格拒绝下发 `SET_UOR`；
  - 在 `drivers/PianoPower/PianoPower.cpp` 注册 PAC 安全的 `machdep.piano_usbc.{state,<switch>,renew,reset}` sysctl 树，并将 `dpMuxEnabledNow()` 接入实时租约状态。
- **修改文件**：
  - `drivers/include/PianoUsbcArbiter.h`
  - `drivers/include/PianoUsbcContract.h`
  - `drivers/PianoPower/ChargeContract.h`
  - `drivers/PianoPower/UsbcRelay.h`
  - `drivers/PianoPower/PianoUsbcRelay.cpp`
  - `drivers/PianoPower/PianoPower.cpp`
  - `drivers/PianoPower/tests/usbc_wake_otg_mux_host.cpp`
- **独立构建命令**（在配有 `PIANO_K27_TREE` 的编译机上）：
  ```bash
  bash tooling/k27/build-native-piano-power.sh
  ```

---

### 2. `PianoUsbHost` 共享邮箱 DR-Swap 实连与 Pin D (`USB3 + 2-Lane DP`) 并发（`121e1aa`）

- **解决的核心缺口**：
  1. `main` 分支 `PianoUsbHost.cpp` 中原本写死 `dsi.bootDrSwap = !shared && gArgs.uor == 1;` 且丢弃了 `(void)drSwap.step(dsi);` 的返回值，导致当 `PianoPower` 处于共享邮箱模式时，PD 供电扩展坞（平板为 `Power=Sink, Partner=DFP`）永远无法发起 DR‑Swap 切入 xHCI Host；
  2. `XhciHost.h::qmpSwitchOrientation` 此前只要检测到 `DP_COM_PHY_MODE` 含 `kPhyModeDp` 就一律跳过（`skippedDp = true`），导致 Pin Assignment D（2‑Lane DP + 2‑Lane USB3，`mux == 3`）多功能扩展坞被迫降级或无法带起 SuperSpeed USB3 PCS。
- **关键实现**：
  - 在 `drivers/PianoUsbHost/PianoUsbHost.cpp` 中将 `UsbcDrSwapBroker` 实连到 `piano_usbc_policy_get`、`piano_usbc_request_uor` 与 `piano_usbc_uor_result`，实时向 `piano_usbc_plan_set` 发布 `PianoUsbcPlan` 仲裁快照；
  - 将 `ControllerLoan` 与 `portWait` 接入运行期死人租约剩余时间、`host_deadline_s` 与 `sinkhost` 策略覆盖：租约到期立即在安全边界归还控制器至 Gadget 模式；
  - 在 `drivers/PianoUsbHost/XhciHost.h` 中接入 `UsbHostPinDPolicy.h::planQmpPinD`：当处于 Pin D（`allowPinD && mux == 3`）且 Type‑C 正反插方向一致时，在不触发 `GCC_USB3_PHY_BCR`、不触发 `DP_COM_SW_RESET`、不断言 DP Reset Override `[1:0]` 的前提下将 `DP_COM_PHY_MODE` 从 `0x2` 升级至 `0x3`（Combo USB3+DP）并仅释放 USB3 PCS 软复位；Pin C/E（4‑Lane DP）或方向冲突时仍安全跳过，保护在跑的 DP 画面不闪断。
- **修改文件**：
  - `drivers/PianoUsbHost/XhciHost.h`
  - `drivers/PianoUsbHost/PianoUsbHost.cpp`
  - `drivers/PianoUsbHost/tests/session_lifecycle_host.cpp`
- **独立构建命令**：
  ```bash
  bash tooling/k27/build-native-piano-usbhost.sh
  ```

---

### 3. `PianoDp` Type-C DP / HDMI 分支转换器、音频 SDP 与 Level 2–4 控制器引擎（`9a7f9a4`）

- **解决的核心缺口**：
  `main` 分支中 `PianoDp` 仅处于 Level 1 只读勘测与假热插拔模拟（`DpSurvey.h` / `DpFake.h`）：未接管 `DIO4485` SBU AUX 模拟开关，未包含 Type‑C 转 HDMI 主动转换芯片（LSPCON / Parade PS176 / MegaChips MCDP2900）及被动 DP++ 适配器协商逻辑，未构造 DP 音频 InfoFrame SDP，且缺少洁净室 Level 2–4 AUX/I2C‑over‑AUX 与链路训练会话编排器。
- **关键实现**：
  - `drivers/PianoDp/QmpComboArbiter.h`：追踪 QMP Combo PHY（`0x088eb000`）`Idle` / `Usb3Only` / `Dp4Lane` / `Dp2PlusUsb3` 四态转换与 `DIO4485` SBU 路由规划；
  - `drivers/PianoDp/DpHdmiBranch.h` + `DpEdidQuirks.h`：解析 DPCD `0x005/0x080–0x08F`、`0x300–0x30B`（含 MegaChips `00-1C-F8` / Parade `00-1C-B8` OUI），支持 LSPCON PCON 模式切换、HDMI 2.0 6 Gbps SCDC 扰码配置、4K60 带宽不足自动降级 `YCbCr 4:2:0` 或 `4K30 RGB`，以及奇异 EDID 清洗兜底；
  - `drivers/PianoDp/DpAudioSdp.h`：纯头文件构造 `48 kHz / 16-bit & 24-bit` 立体声 IEC 60958 LPCM ACR（`Mvid/Nvid`）与 `CEA-861` Audio InfoFrame SDP 寄存器写入序列；
  - `drivers/PianoDp/DpController.h`（`BSD-2-Clause-Patent` 洁净室实现）：在 `GCC_USB3_PHY_GDSC` 与 `MDSS_GDSC` 双时钟门控保护下封装 SM8750 DP Controller（`0x0ae90000`）Native AUX / 分片式 I2C‑over‑AUX 读写引擎、可注入外部校准表的 QMP DP PHY 序列器，以及串联 DPCD → Branch/LSPCON → EDID → `DpExternalModes` 选模 → `DpLinkTrain` CR/EQ 训练 → 主链路视频流与音频 SDP 启停的 `DpControllerSession<Hal>` 状态机；
  - `drivers/PianoDp/PianoDp.cpp`：将 `runSurvey` 改为堆分配 `SurveyScratch`（消除原本 `3312 B` 超栈帧隐患，通过 `-Wframe-larger-than=2048` 门禁），并在 HPD 热插拔路径联动 `_piano_dio4485_set_mux` 与 `_piano_usbc_policy_get` 死人租约开关。
- **修改文件**：
  - `drivers/PianoDp/QmpComboArbiter.h`
  - `drivers/PianoDp/DpHdmiBranch.h`
  - `drivers/PianoDp/DpEdidQuirks.h`
  - `drivers/PianoDp/DpAudioSdp.h`
  - `drivers/PianoDp/DpController.h`
  - `drivers/PianoDp/DpExternalModes.h`
  - `drivers/PianoDp/PianoDp.cpp`
  - `drivers/PianoDp/tests/dp_hdmi_branch_host.cpp`
  - `drivers/PianoDp/tests/dp_audio_sdp_host.cpp`
  - `drivers/PianoDp/tests/qmp_combo_mux_host.cpp`
  - `drivers/PianoDp/tests/dp_controller_host.cpp`
  - `tooling/k27/build-native-piano-dp.sh`
  - `docs/reproducible-build/inventory.json`
- **独立构建命令**：
  ```bash
  bash tooling/k27/build-native-piano-dp.sh
  ```
  > **注意（洁净室 PHY 校准表说明）**：公开仓库出于许可证隔离不包含 GPL‑2.0 的 Linux QMP 寄存器表 `data/dp/qmp-sm8750-dp.tbl`。在仅做协议栈与状态机编译时无需该表；真机实测高速主链路前，需在本地私有构建环境中按 `drivers/PianoDp/tools/gen-qmp-tables.py` 生成或向 `QmpDpPhySequencer` 注入实机提取的 SERDES/TX/PCS 表。

---

### 4. `piano-usbc-ctl` 原生 `arm64e` 死人租约控制工具（`8cbd5bf`）

- **功能定位**：
  零第三方依赖的 macOS `arm64e` 命令行工具，封装 `machdep.piano_usbc.*` sysctl 读写，强制所有非 `safe` 的硬件预设必须携带 `10..600` 秒死人租约（默认 `60` 秒），并提供一键紧急切回安全态的 `panic` 子命令。
- **修改文件**：
  - `tooling/native/piano-usbc/Makefile`
  - `tooling/native/piano-usbc/piano-usbc-ctl.c`
  - `tooling/native/piano-usbc/tests/test_piano_usbc_ctl_host.sh`
- **编译与宿主机自检命令**：
  ```bash
  # 运行 27 项宿主机模拟测试：
  (cd tooling/native/piano-usbc && CC=clang bash tests/test_piano_usbc_ctl_host.sh)

  # 交叉/本地编译平板 macOS arm64e 二进制：
  make -C tooling/native/piano-usbc
  ```

---

## 三、真机分步安全验证 SOP（必读）

> **铁律**：在全部目标场景验证稳定前，**严禁直接覆盖平板 ESP 分区上的常驻启动镜像**。请始终通过 `fastboot boot out/boot-test.img` 进行单次内存启动测试——任何异常只需长按电源键强制重启即可 100% 回到原稳定系统。

### 第 1 步：验证默认启动零回归（未授权租约态）

1. 使用 `fastboot boot` 启动包含新 kext 的测试镜像（可附加 `piano-dp=1` 开启只读 DP 端口通知观测）；
2. 进入 macOS 后将编译好的 `piano-usbc-ctl` 放入 `/usr/local/bin/`，执行：
   ```bash
   piano-usbc-ctl status
   ```
3. **验收标准**：
   - `lease_active=0`、`host=0`、`drswap=0`、`dp=0`；
   - 原有 USB Gadget（`COM4/COM5/COM6` + USB 网卡）与 Type‑C PD 充电状态 `ioreg -rn AppleSmartBattery` 完全正常。

### 第 2 步：验证无供电 / 自供电 USB 外设与 PD 充电扩展坞（USB-Host & DR-Swap）

1. **连接 Wi‑Fi SSH**（因为切入 USB‑Host 期间有线 USB Gadget 会按租约暂时让出控制器）；
2. **场景 A（普通自供电 Hub / 键鼠 U 盘，平板已为 DFP）**：
   ```bash
   sudo piano-usbc-ctl arm a2-dock --lease 60
   ```
   在 60 秒窗口内观察 `ioreg -p IOUSB` 是否枚举出 xHCI 外设；不执行 `renew`，等待 60 秒到期后确认 `piano-usbc-ctl status` 自动恢复 `lease_active=0` 且控制器平滑归还 Gadget 模式；
3. **场景 B（外接 PD 供电扩展坞，平板为 Sink + UFP，需发起 `SET_UOR` DR-Swap）**：
   ```bash
   sudo piano-usbc-ctl arm a5-drswap --lease 60
   ```
   观察内核日志 `PianoPower: usbc:` 与 `PianoUsbHost: dr-swap:`：
   - 支持 DR‑Swap 的 PD 扩展坞应在约 `1–2 s` 内完成 `UFP -> DFP` 切换并枚举 USB 外设，同时保持 PD Sink 充电不断电；
   - 若故意插在普通 PD 充电头上测试，应干净记录 `CCI_NOT_SUPPORTED` / `rejected` 并保持快充遥测零报错。

### 第 3 步：验证 Type-C DisplayPort / Type-C 转 HDMI 副屏与 Pin D 多功能扩展坞

1. **4-Lane 纯显示线（Type‑C 直连显示器或 Type‑C 转 HDMI 2.0 线，Pin C/E）**：
   ```bash
   sudo piano-usbc-ctl arm a4-dp4 --lease 60
   ```
   观察 `PianoDp` 日志中的 `DIO4485` SBU 切换、DPCD / Branch OUI 识别、EDID 首选分辨率与副屏点亮情况；
2. **多功能扩展坞（2-Lane DP/HDMI + USB3 并发，Pin D）**：
   ```bash
   sudo piano-usbc-ctl arm a6-pin-d --lease 60
   ```
   确认副屏保持输出的同时，扩展坞上的 USB 3.0 U 盘/网卡以 SuperSpeed 正常枚举，且无画面闪断；
3. **租约续期或紧急退出**：
   ```bash
   # 测试正常，续期 120 秒：
   sudo piano-usbc-ctl renew 120

   # 任何时候立即强制切回安全 Device 模式：
   sudo piano-usbc-ctl panic
   ```

---

## 四、运行期免重编降级开关与逐提交独立回滚指南

### 1. 运行期免重编紧急开关

| 控制层级 | 参数 / 命令 | 作用 |
| :--- | :--- | :--- |
| **用户态一键熔断** | `sudo piano-usbc-ctl panic` | 立即清零全部 12 项高风险策略开关并撤销租约，回退至安全 USB Device 模式 |
| **Boot-arg 禁用 DP SBU 切换** | `piano-dp-mux=0` | 禁止 `PianoDp` 请求 `DIO4485` 切换 SBU 至 DP AUX，仅做只读监听 |
| **Boot-arg 禁用 DP 音频 SDP** | `piano-dp-audio=0` | 仅输出 DP/HDMI 视频流，不下发音频 ACR / InfoFrame SDP |
| **Boot-arg 禁用启动期 UOR** | `piano-usb-uor=0`（默认即为 `0`） | 禁止启动期主动发起 UCSI `SET_UOR` 角色翻转 |

### 2. 按独立提交拣选（Cherry-Pick）或无冲突回滚（Revert）

```bash
# 方案 A：在 main 上仅拣选 USB-Host + PD 扩展坞 DR-Swap（完全不引入 PianoDp 改动）
git checkout -b verify/usbhost-only main
git cherry-pick 4957e88adaafe9c9e1c6c71bcf81b873ba16f9a9 \
                121e1aa7d296ab00f89c384a8b1bc4d7d5e433a8 \
                8cbd5bfcb4aebcc6a931046b0365032ed6ce82fd

# 方案 B：在 main 上仅拣选 PianoDp 副屏栈（完全不引入 PianoUsbHost 改动）
git checkout -b verify/dp-only main
git cherry-pick 4957e88adaafe9c9e1c6c71bcf81b873ba16f9a9 \
                9a7f9a4c23780373d7e7f8a4048bc7d7554ad7fa \
                8cbd5bfcb4aebcc6a931046b0365032ed6ce82fd

# 方案 C：在 fix/usbhost-dp-altmode 分支上单独回滚任意一个子系统（零文件冲突）
git revert 9a7f9a4c23780373d7e7f8a4048bc7d7554ad7fa   # 仅回滚 PianoDp 改动
git revert 121e1aa7d296ab00f89c384a8b1bc4d7d5e433a8   # 仅回滚 PianoUsbHost 改动
git revert 8cbd5bfcb4aebcc6a931046b0365032ed6ce82fd   # 仅回滚 piano-usbc-ctl 工具
```
