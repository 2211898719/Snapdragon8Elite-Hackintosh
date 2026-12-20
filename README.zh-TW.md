<p align="center">
  <img src="docs/assets/header.webp" alt="Snapdragon8Elite-Hackintosh" width="100%">
</p>

<h1 align="center">Snapdragon8Elite-Hackintosh</h1>

<p align="center">
  <b>在驍龍 8 至尊版平板上，從 UEFI 直接開機進入 macOS 27 —— 原生零轉譯 Metal</b><br>
  小米平板 8 Pro · SM8750 · 8 核 Oryon · Adreno 830 · macOS 27.3（26C5035r）
</p>

<p align="center">
  <a href="README.md">简体中文</a> · <b>繁體中文</b> · <a href="README.en.md">English</a>
</p>

<p align="center">
  <a href="docs/zh-CN/install.md">安裝教學</a> ·
  <a href="docs/zh-CN/benchmarks.md">跑分與最佳化</a> ·
  <a href="docs/reproducible-build/PLAN.md">可重現建置</a> ·
  <a href="docs/testkit/FEASIBILITY.md">測試包可行性</a> ·
  <a href="CONTRIBUTING.md">參與貢獻</a>
</p>

---

> [!WARNING]
> 本專案仍在實驗階段，一切依現狀提供。刷機或開機失敗可能讓裝置暫時無法開機，也可能損壞資料，請務必先備份，只在你不介意風險的裝置上試用。本專案是社群獨立、非營利的開源工作，與 Apple、高通、小米沒有任何官方關係。倉庫裡沒有 Apple 系統檔案，也沒有高通或小米的韌體。

## 這是什麼

Snapdragon8Elite-Hackintosh 讓 macOS 27 **直接跑在驍龍 8 至尊版（SM8750）平板上**：不用虛擬機器，也不借 Linux 宿主。

開機有兩條路：

- **RAM 開機（測試首選）**：`fastboot boot` 載入 RAM 映像（UEFI FD + k27 核心 `kernel-k273-v13.21-fix13-native.macho` + ADT + 酬載），經 DarwinBoot 進入核心，不寫入 UFS。
- **磁碟安裝**：UEFI FD 的啟動選單（`unixnu.toml`：macOS / HyperOS / Linux / Reboot to Bootloader）從 ESP 分區（分區 37）讀取酬載，經 DarwinBoot 進入核心。

核心是 Apple 開源 XNU 的 k27 移植線（xnu-12377 + 修補 0001–0076），由 `UniXNU-xiaomipad8pro` 原始碼樹（`5ba8df86`）建置。驅動基座來自 `lenzhang/UniXNU-xiaomipad8pro`；本專案在此之上增加了 Native Metal V2 原生零轉譯 GPU 路徑、BO/fence 閉環、藍牙、多系統切換等工作。所有 kext 與 macOS 27.3 附帶的 kext 一起連結成 Kernel Collection。

**GPU 零轉譯**是本專案的核心：AIR → NIR → IR3 → PM4 直接編譯成 Adreno 830 原生指令，不經過 Turnip/Vulkan 轉譯層。桌面合成和系統直接跑在原生驅動上。

## 跑分（Geekbench 7，同一台小米平板 8 Pro）

| 項目 | macOS 27.3（本專案，原生零轉譯） | Debian Linux（同機） | Windows（同機，文件參考） |
| --- | ---: | ---: | ---: |
| CPU 單核 | **2,479** | 2,639 | 2,350 |
| CPU 多核 | **8,717** | 9,326 | 9,000 |
| GPU Metal | **12,095** | — | 18,800 |

fix13 上 GPU Metal 為 12,022，11 個子測試全部通過。轉譯路徑的歷史最高分為 14,387，但主線堅持原生零轉譯。分數將在正式發布版本上重新實測。測試方法和逐版本最佳化見[跑分與最佳化](docs/zh-CN/benchmarks.md)。

## 硬體支援

| 功能 | 狀態 | 說明 |
| --- | :---: | --- |
| Oryon CPU（8 核） | ✅ | 全核 SMP |
| Adreno 830 原生 Metal（零轉譯） | ✅ | 桌面合成和系統直接跑在原生驅動上 |
| 第三方 Metal 應用相容 | 🔧 | Maps、Torchlight 等應用正在修復 |
| 內建顯示器 120Hz | ✅ | 120Hz 更新率 |
| UFS / APFS 持久安裝 | ✅ | macOS 分區 + 持久 Data 儲存 |
| 觸控螢幕 | ✅ | |
| 鍵盤蓋 / 觸控板 | ✅ | |
| Wi-Fi | ✅ | |
| 藍牙 | ✅ | 鍵盤、滑鼠、耳機/喇叭音訊、手機配對 |
| AirDrop / Handoff | ✅ | |
| 喇叭 / 麥克風 | ✅ | |
| 電池 / 充電 | ✅ | 原裝小米 67W 充電器約 22.5W，80% 充電上限 |
| 攝影機 | ✅ | |
| 硬體視訊解碼 | ✅ | |
| Safari / Chrome GPU 加速（WebGL 2 / WebGPU） | ✅ | |
| 多系統切換（Android / macOS / Debian） | ✅ | |
| 硬體視訊編碼、USB 主機 / OTG、外接顯示器、自動旋轉 | 🔧 | 除錯中 |
| 睡眠與喚醒、FaceTime | ⏳ | 待驗證 |

✅ 已在實機驗證 · 🔧 除錯中 · ⏳ 待驗證。只在小米平板 8 Pro（原廠 ROM OS3.0.303.0 / OS4.0.5）上驗證過；144Hz、指紋和 NPU 不支援。

## 快速開始

可重現建置尚未就緒，腳本正在準備中，見 [docs/reproducible-build/PLAN.md](docs/reproducible-build/PLAN.md)。計畫流程如下：

1. 先跑 `tools/doctor.sh` 檢查環境和輸入雜湊。
2. 從你自己下載的 macOS IPSW 和裝置原廠分割區提取 Apple / 高通檔案（本倉庫不散布這些檔案）。
3. 用 `tools/gen-identity.py` 為本機生成獨立的序列號、MLB 和 MAC。
4. `tools/build.sh --profile fix14-21g-ws-on` 建置映像。
5. `tools/verify.sh --profile fix14-21g-ws-on` 驗證各元件雜湊。
6. 先用 `fastboot boot` 以 RAM 開機測試，不寫入 UFS。

> [!IMPORTANT]
> 每台裝置都必須用 `gen-identity.py` 生成自己的身分。不要複製別人的 `config/machine.env`，也不要把自己的提交到倉庫（該檔案權限為 0600，已被 `.gitignore` 排除）。

## 儲存庫結構

| 路徑 | 內容 |
| --- | --- |
| `src/UniXNU-xiaomipad8pro/` | 裝置原始碼（子模組，含完整歷史） |
| `docs/` | 文件：跑分、建置計畫、交接與證據 |
| `tools/` | 建置與驗證工具（`doctor.sh`、`build.sh`、`verify.sh` 正在準備中；`repro-check.py` 已就緒） |
| `reviews/` | 審查記錄 |
| `refs/` | 上游固定參考快照（見 `refs/INDEX.md`） |
| `telemetry/` | 實機跑分與遙測日誌（本地證據，未入庫） |
| `out/` | 建置輸出（不入庫） |

## 參與貢獻

回饋透過 [GitHub Issues](https://github.com/mccding/Snapdragon8Elite-Hackintosh/issues) 提交，貢獻透過 Pull Request。每個 PR 都必須通過 `doctor.sh → build.sh → verify.sh`、更新 `inventory.json`、通過 `tools/repro-check.py`，且不得包含二進位檔案或個人資料；涉及裝置的變更需附 RAM 開機測試證據。詳見 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 致謝

本專案站在這些開源專案的肩膀上（按字母排序）：

- [AFK-surf/xnulinux](https://github.com/AFK-surf/xnulinux) — XNU/Linux 啟動與核心參考
- [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) — Apple 開放原始碼 XNU（k27 核心基座）
- [Droid-VM/macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM) — k27 核心、KC 工具鏈與 seed 血統
- [gdsjzh/SnapMetal](https://github.com/gdsjzh/SnapMetal) — 原生零轉譯 Metal 參考
- [IssacL04/UniXNU-sm8750-common](https://github.com/IssacL04/UniXNU-sm8750-common) — Sm8750Platform 工具包
- [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) — 小米平板 8 Pro 裝置原始碼基座
- [mesa/mesa](https://gitlab.freedesktop.org/mesa/mesa) — freedreno / ir3 / adreno_pm4 設計參考
- [mccding/UniXNU-sheng](https://github.com/mccding/UniXNU-sheng) — UniXNU-sheng 分支參考
- [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) — UEFI 韌體框架
- [ry-diffusion/Crimson](https://github.com/ry-diffusion/Crimson) — GPU / 著色器管線參考
- [slwyts/Project-SunUEFI](https://github.com/slwyts/Project-SunUEFI) — SunUEFI 啟動與分區命名來源
- [Snapintosh/air2ir3](https://github.com/Snapintosh/air2ir3) — AIR → IR3 著色器編譯參考
- [Snapintosh/SnapAdreno](https://github.com/Snapintosh/SnapAdreno) — Adreno 驅動參考
- [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh) — `gen-identity.py` 與文件格式參考
- [torvalds/linux](https://github.com/torvalds/linux) — `drm/msm` / `dma-buf` / `fastrpc` 設計參考
- [UniXNU](https://github.com/UniXNU/UniXNU) — 組織：UniXNU、NativeMetal、Ath12kWifi、DarwinBoot、ArmDTPlatform、AdrenoMetal、GopFramebuffer、UniXNU-sm8550-common
- [u0er/Unixnu-WCN7860-WiFiDriver](https://github.com/u0er/Unixnu-WCN7860-WiFiDriver) — WCN7860 Wi-Fi 驅動參考
- [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) — Adreno 830 / SM8750 參考
- [yzddmr6/xiaomipad-8pro-mainline](https://github.com/yzddmr6/xiaomipad-8pro-mainline) — 主線 Linux 核心參考
- [zheznanohana/nekodrop](https://github.com/zheznanohana/nekodrop) — AirDrop / AWDL 協定參考

以及所有貢獻者。完整列表見 `refs/INDEX.md`。

## 授權

本專案原創程式碼以 [MIT 授權](LICENSE) 發布，第三方程式碼說明見 [NOTICE](NOTICE)。各原始檔案以檔案頭標註的授權為準。

## 捐贈

如果這個專案對你有幫助，歡迎請作者喝杯咖啡：

<p align="center">
  <img src="docs/assets/wechat-donate.png" width="200" alt="微信贊賞"><br>
  微信贊賞
</p>
