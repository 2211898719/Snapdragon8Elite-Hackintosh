# 參與貢獻

歡迎為 Snapdragon8Elite-Hackintosh 提供回饋與程式碼。本倉庫先以
私有形式維護，通過可重現建置驗收（`TASK-REPRO-001`）後才公開。
所有內容依 MIT 授權釋出，第三方元件的授權見 `LICENSES/` 與
`NOTICE`。

## 提交 Issue

- **測試回饋 / Bug**：使用 Issue 範本（`.github/ISSUE_TEMPLATE/`），
  寫明裝置記憶體（12 / 16 / 24 GB）、UFS 容量、系統版本
  （OS3.0.303.0 或 OS4.0.5）、映像變體與 SHA-256、是否能進
  桌面、地圖 / 遊戲表現、掉幀、發熱與日誌。
- **硬體支援**：新機型或新記憶體 / 容量組合先開
  `hardware-support` Issue，不要直接提 PR。
- Issue 裡不要貼真實序號、MAC、密碼或韌體檔案。

## 提 Pull Request

每個 PR 必須同時滿足：

1. **完整流水線通過**：`doctor.sh → build.sh → verify.sh`（含 `tools/check-kc-gates.py` 5 項硬門禁） (including the `tools/check-kc-gates.py` 5 hard gates)（含 `tools/check-kc-gates.py` 5 项硬门禁）
   全部通過，並附上輸出摘要。
2. **更新清單**：改動建置輸入時同步更新
   `docs/reproducible-build/inventory.json`，並通過
   `tools/repro-check.py`（本機與 Debian Linux 雙端退出碼 0）。
3. **實機證據**：涉及裝置行為的改動必須附上 RAM 開機證據
   （主控台日誌、SHA-256、記憶體等級與系統版本）；沒有實機
   證據的改動只接受文件 / 工具類 PR。
4. **零封閉原始碼二進位、零隱私資料**：PR 不得包含 Apple /
   高通二進位（`*.img`、`*.mbn`、`*.bin`、`*.macho`、
   `*.p12`、`*.dylib` 等）、真實裝置身份（序號、MAC、平台
   UUID）或任何密碼 / 權杖。只提交原始碼產生器、修補腳本與
   SHA-256 校驗釘。
5. **授權與歸屬**：新增程式碼依 MIT 授權；引用第三方程式碼
   必須保留原授權與著作權聲明，並在 `NOTICE` 中登記。
6. **提交規範**：使用 `feat(<area>):`、`fix(<area>):`、
   `docs(<area>):`、`chore(<area>):`，並在描述中寫明驗證
   行為與測試範圍。

## 行為準則

保持友善、就事論事。爭議以實機證據與可重現建置結果為準，
不以猜測或轉述為準。
