# 跑分与优化（Geekbench 7）

同一台小米平板 8 Pro（SM8750，Adreno 830）。主线为原生零转译 Metal；
分数将在正式发布版本上重新实测。

## 成绩

| 项目 | 分数 | 版本 | 日期 | 日志 |
| --- | ---: | --- | --- | --- |
| CPU 单核 | 2,479 | fix13 | 2026-12-18 | `local/telemetry/fix13-live/gb7-cpu.log` |
| CPU 多核 | 8,717 | fix13 | 2026-12-18 | `local/telemetry/fix13-live/gb7-cpu.log` |
| GPU Metal（原生零转译） | 12,095 | r9.15 | 2026-12-14 | `local/telemetry/r9.15-live/r915-stageb4-gb7.txt` |
| GPU Metal（原生零转译，11 子测试全部通过） | 12,022 | fix13 | 2026-12-18 | `local/telemetry/fix13-live/` |
| CPU 单核（Debian Linux，同机） | 2,639 | Debian | — | 日志在案 |
| CPU 多核（Debian Linux，同机） | 9,326 | Debian | — | 日志在案 |
| CPU 单核 / 多核（Windows，同机） | 2,350 / 9,000 | Windows | 文档参考 | 文档参考，非本项目实测 |
| GPU（Windows，同机） | 18,800 | Windows | 文档参考 | 文档参考，非本项目实测 |
| GPU Metal（转译路径历史最高） | 14,387 | 转译路径 | — | 仅供参考；主线坚持原生零转译 |

## 说明

- GPU Metal 分数来自 Native Metal V2 原生驱动（AIR → NIR → IR3 → PM4
  直接编译，无 Turnip/Vulkan 转译层）。
- fix13 的 12,022 分 11 个子测试全部通过，说明驱动覆盖完整子测试面。
- 转译路径（Turnip/Vulkan）历史最高 14,387 分高于原生路径，但主线不
  采用转译层；原生路径的性能优化仍在进行中。
- Debian Linux 与 Windows 列为同机对照；Windows 列为文档参考值
  （版本未确认），不是本项目实测。
- 正式发布前会用最终版本重新实测全部项目并更新本表。
