# 参与贡献

欢迎给 Snapdragon8Elite-Hackintosh 提反馈和代码。本仓库先以
私有形式维护，公开之前会先通过可复现构建验收
（`TASK-REPRO-001`）。所有内容按 MIT 许可证发布，第三方组件
的许可证见 `LICENSES/` 与 `NOTICE`。

## 提交 Issue

- **测试反馈 / Bug**：用 Issue 模板（`.github/ISSUE_TEMPLATE/`），
  写明设备内存（12 / 16 / 24 GB）、UFS 容量、系统版本
  （OS3.0.303.0 或 OS4.0.5）、镜像变体与 SHA-256、是否能进
  桌面、地图 / 游戏表现、掉帧、发热与日志。
- **硬件支持**：新机型或新内存 / 容量组合先开
  `hardware-support` Issue，不要直接提 PR。
- Issue 里不要贴真实序列号、MAC、密码或固件文件。

## 提 Pull Request

每个 PR 必须同时满足：

1. **完整流水线通过**：`doctor.sh → build.sh → verify.sh`（含 `tools/check-kc-gates.py` 5 項硬門禁） (including the `tools/check-kc-gates.py` 5 hard gates)（含 `tools/check-kc-gates.py` 5 项硬门禁）
   全部通过，并附上输出摘要。
2. **更新清单**：改动构建输入时同步更新
   `docs/reproducible-build/inventory.json`，并通过
   `tools/repro-check.py`（本地与 Debian Linux 双端退出码 0）。
3. **实机证据**：涉及设备行为的改动必须附上 RAM 启动证据
   （控制台日志、SHA-256、内存等级与系统版本）；没有实机
   证据的改动只接受文档 / 工具类 PR。
4. **零闭源二进制、零隐私数据**：PR 不得包含 Apple / 高通
   二进制（`*.img`、`*.mbn`、`*.bin`、`*.macho`、`*.p12`、
   `*.dylib` 等）、真实设备身份（序列号、MAC、平台 UUID）
   或任何密码 / 令牌。只提交源码生成器、补丁脚本和
   SHA-256 校验钉。
5. **许可与归属**：新增代码按 MIT 许可证；引用第三方代码
   必须保留原许可证与版权声明，并在 `NOTICE` 中登记。
6. **提交规范**：使用 `feat(<area>):`、`fix(<area>):`、
   `docs(<area>):`、`chore(<area>):`，并在描述中写明验证
   行为与测试范围。

## 行为准则

保持友善、就事论事。争议以实机证据和可复现构建结果为准，
不以猜测或转述为准。
