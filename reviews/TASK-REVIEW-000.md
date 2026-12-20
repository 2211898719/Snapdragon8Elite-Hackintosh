STATUS: CHANGES_REQUESTED

# TASK-REVIEW-000 — 收尾门禁记录（BLOCKED，非 Carbon 审查判决）

> 本文件的首行 `STATUS: CHANGES_REQUESTED` 是 **Lead 流程门禁状态**，不是 Carbon 模型的审查结论。
> Carbon 没有产出任何可用审查原文。禁止把本文件当作模型判决引用；禁止自行补写 APPROVED。
> 本轮审查未通过前置门禁，状态为 BLOCKED。已尝试次数：**2**（见下）。

## 1. 结论与门禁

- 本地全绿门禁：**未通过**。`reviews/test-evidence/TASK-TEST-000/result.md` 记录：0 个测试通过；Adreno830 聚焦/全量、PM4-A830、IR3 Gen8 全部在构建阶段阻塞（本机仅 Apple clang 14.0.3 不支持 `-std=c++23`；x86_64 上 `ArmSmmu4KMmio` AArch64-only；`test_a830regs` 缺 `a8xx_regs.txt`/`a8xx_gmu_regs.txt`；PM4 缺 `-framework IOKit/CoreFoundation` 与 Debian `darwin-a830-cc`；IR3 缺 `meson`/`ninja`）。
- 前置条件未满足：metal-refs 的固定 revision 完整文件清单尚未交付（`refs/INDEX.md` 仅 3 行，无 revision/SHA-256 清单）；既有包是在测试未跑时提交的，不能计为本地全绿审查。
- 因此本轮不构成有效 Carbon 审查。待 refs 清单与本地适用检查全绿后，必须重建包并重新走唯一一次审查请求。

## 2. 已尝试次数与原始证据（全部保留，未删除、未改写）

### attempt 1 — 权限拒绝 1061

- 命令：`/Users/joney/.local/bin/agx chat --mode webchannel -m carbon -e max --feature-mode remy --output-format json`，包经 stdin 传入。
- 原始 JSON：`docs/handoff/review-material/TASK-REVIEW-000/agx-raw-attempt1-1061.json`（与 `agx-raw.json` 相同副本）。
- 校验结果：`ok=false`，`errors=[{code: 1061.0, message: "The caller does not have permission"}]`，`timed_out=false`，`channel=webchannel`，`text_len=0`，`model="Carbon (ultra)"`。
- 门禁判定：FAIL。`model` 不是 `4 Carbon` / `4 Carbon (ultra)`；`ok`/`errors`/`text` 均不满足。未产出任何审查正文。

### attempt 2 — 已终止，无 JSON 输出

- 依据失效恢复规则先执行了 `agx login --chrome --color never`（exit 0，绑定 Chrome Profile 1 · u/0），随后以同一固定命令重试一次。
- 观察到的结果：进程以 **exit 143（SIGTERM，`Terminated: 15`）** 结束，`docs/handoff/review-material/TASK-REVIEW-000/agx-raw-attempt2.json` 为 **0 字节**，`agx-stderr-attempt2.log` 为 **0 字节**。无 JSON、无正文、无 `STATUS` 首行。
- 收尾时复核：`pgrep -fl agx` 无进程在途。**不再发送任何 agx 请求，不再重登录，不绕过鉴权、不更换账号。**

## 3. 包缺陷（重建时必须修复）

- 现包 `docs/handoff/review-material/TASK-REVIEW-000/packet.txt`（141,311 字符，`ceil(chars/4)` ≈ 35,328 tokens，SHA-256 见 manifest）：仅含 SPEC.md 全文、AGENTS.md §6、6 个完整 `.h`、4 个完整上游文件与 `git diff -U25`。**未包含现役代码的完整相关函数**（如 `NativeAdrenoSubmit.cpp`、`A830Fence.cpp`、`A830Smmu.cpp`、`NativeAdrenoMemory.cpp`、`NativeAdrenoVm.cpp`、`NativeAdrenoRing.cpp` 的 fence/submit/SMMU/retire 实现），不能只审 SPEC/头文件。
- `git diff -U25` 实际内容：仅 `AGENTS.md` 28 行插入；无源码 diff。重建包时须按当时真实 diff 记录，不得假设 empty diff。
- SPEC.md 只是初版待审提案，不是已锁定契约；其中硬件特定契约须用上游与活码证据验证，不得直接当作审查基准。
- 因预算排除：`reference/UniXNU-NativeMetal/objc/NativeAdrenoMetalV2/NativeMetalV2FFI.h`（已完整读入本地上下文但未入包）、`NativeAdrenoRing.h`、`A830Cp.h`、`GopCompose.h`。重建包须重新做优先级与预算取舍并在 manifest 中声明。
- refs 上游文件未带固定 revision 引用（metal-refs 清单待交付）。

## 4. 保留的原始材料

- 包：`docs/handoff/review-material/TASK-REVIEW-000/packet.txt`
- 清单：`docs/handoff/review-material/TASK-REVIEW-000/manifest.json`
- attempt 1 原始 JSON：`docs/handoff/review-material/TASK-REVIEW-000/agx-raw-attempt1-1061.json`（副本 `agx-raw.json`）
- attempt 2 原始 stdout/stderr：`docs/handoff/review-material/TASK-REVIEW-000/agx-raw-attempt2.json`、`agx-stderr-attempt2.log`（均 0 字节，保留现状）
- 本地测试证据：`reviews/test-evidence/TASK-TEST-000/result.md`

## 5. 下一步（由 Lead 协调）

1. metal-refs 交付固定 revision 完整文件清单（URL/revision、本地路径、字节数、SHA-256）。
2. 在具备 C++23 clang / AArch64 / meson+ninja / IOKit 框架 / Mesa regs 的环境跑通适用 host tests 并回传全绿证据。
3. 重建审查包：SPEC（标注草案）+ 完整相关头文件 + 现役代码完整相关函数 + 固定 revision 上游完整函数 + 当时真实 `git diff -U25`，15K–40K tokens。
4. 前置条件全绿后，只提交唯一一次 agx Carbon 请求；原文 JSON 与正文原样保留，`STATUS` 必须来自审查结果。

本轮收尾完成，worker 转 idle。
