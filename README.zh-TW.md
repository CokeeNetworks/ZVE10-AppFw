# ZVE10-AppFw

**Sony ZV-E10（Gen 4）× Gen 5 ASTRA 開放韌體增強專案**

[简体中文](README.md) | [English](README.en.md) | **繁體中文** | [日本語](README.ja.md) | [更新日誌 (CHANGELOG)](CHANGELOG.md)

> **CokeeNetworks/ZVE10-AppFw** 是一個面向開發者的社群持續維護開源韌體增強工程，旨在將 **Sony ZV-1M2（Gen 5 ASTRA）** 的新版觸控選單 UI 與完整互動架構移植到 **Sony ZV-E10（Gen 4）** 硬體平台。本專案基於上游開源儲存庫 [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public)（GNU GPLv3）獨立演進，持續推進跨代協定逆向工程、實機穩定性修補與日常可用性強化。

<p>
  <img src="https://img.shields.io/badge/Audience-Developers%20Only-critical" height="20" alt="Audience: Developers Only">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" height="20" alt="License: GPLv3"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/stargazers"><img src="https://img.shields.io/github/stars/CokeeNetworks/ZVE10-AppFw?style=flat" height="20" alt="GitHub Stars"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/issues"><img src="https://img.shields.io/github/issues/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Issues"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/pulls"><img src="https://img.shields.io/github/issues-pr/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Pull Requests"></a>
  <a href="#贊助支持"><img src="https://img.shields.io/badge/Sponsor-Support%20Dev-ff69b4?logo=githubsponsors&logoColor=white" height="20" alt="Sponsor"></a>
</p>

> [!CAUTION]
> **僅限開發者 · 嚴禁一般使用者直接刷入（防變磚警告）**
> 本專案目前處於實驗性工程研發階段，**僅面向具備嵌入式 Linux、ARM 逆向工程、Fastboot/UART 硬體除錯與救磚能力的開發者**。**嚴禁一般使用者直接編譯或向實機刷入韌體**——分割區基線不符、未重設保護計數或誤寫 `nflasha5` 的 `0x2C000` (`WBI1`) 磁區皆會導致相機無法開機（硬變磚）。

> [!WARNING]
> **版權、免責與目前功能邊界聲明**
> 1. **零專有韌體分發**：本儲存庫**不包含**任何 Sony 專有韌體、分割區映像、共用函式庫或 UI 資源（`appFw.so`、`libObj.so`、`nflasha15.bin` 等）。開發者須自行從合法擁有的裝置或官方更新檔擷取基線至本地 `firmware/` 目錄（已由 `.gitignore` 忽略）。
> 2. **保留非 Sony 開源/刷機載荷**：儲存庫僅包含非 Sony 的底層 Fastboot 刷機載荷（`tools/flash/stage2.bin`、`tools/flash/stage2_turbo_cmd25.bin`、`tools/flash/hardware/fastboot_zve10.bin`）與開源 `pmca` 元件（詳見 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)）。
> 3. **已知功能邊界（創意外觀 / 自訂 LUT）**：
>    - **創意外觀（`FL`、`VV2`、`IN`、`SH`、`BW`、`SE` 等）與底片顆粒**：現已預設透過 **`creative_look_liro=1`** 啟用四代 LIRO 硬體四管線實時注入（含黑白矩陣同步、128 幀休眠自癒與 YAP 五檔硬體顆粒 `yap_grain`），並保留 Picture Profile（`PID 0x4066` 54B，`creative_look_pp=1`）作為回退方案；同時支援載入自訂 `.zplook` 套件（延伸查表研究可參考 [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge)）。
>    - **自訂 User LUT**：可打包為 `.zplook` 或配合 [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) 之流程進行訓練與生成。
> 4. **刷機前置備份**：執行任何實機寫入操作前，務必完整備份原廠 `nflasha15.bin`（`/usr`）與 `nflasha5.bin`（`WBI1`），並嚴格遵守 `0x2C000` 磁區保護規程。

> [!TIP]
> **Astra Flasher 跨平台桌面刷機與本機一鍵編譯工具（推薦）**
> - **Windows / macOS / Linux 原生桌面版**（[tools/flasher_rs/](tools/flasher_rs/README.md) · [GitHub Releases 下載](https://github.com/CokeeNetworks/ZVE10-AppFw/releases)）：純 Rust 零相依原生程式（Windows 單檔 `.exe` / macOS Universal `.app` / Linux x64 `.tar.gz`，免 Python、零專有韌體），預設離線安全啟動並內建免責與使用指南；支援 **三平台 Wi-Fi 自動掃描相機 IP**、有線 Fastboot（內建 Pico 注入）、USB 開機模式部署 Agent；支援 **一鍵環境編譯自檢（實測 ARMv7 交叉編譯）** 與 **本機電腦一鍵拉取 GitHub 原始碼（或選本地目錄 / `.zip` / `.so`）編譯韌體**（內建純 Rust `ext2` 引擎免 WSL 直接產出 300 MiB 映像並自動體檢）；支援原廠備份、獨立修復 WBI1 與**清除 WBI1 前 512 位元組**（3 項雙重確認 + 回讀校驗）；支援**一鍵匯出軟體與相機日誌並打包 `.zip`**。
> - **跨平台本機網頁版**（[使用手冊](docs/astra-flasher-guide.md)）：於儲存庫根目錄執行 `python -IB tools/flasher/app.py`（Python 3.10+）。
> - **統一分支約定**：刷機軟體與韌體原始碼統一於 `dev` / `main` 分支維護，推送 `flasher-v*` 標籤即可由 GitHub Actions 自動編譯發布 Windows / macOS / Linux 測試版與正式版。

---

## 實機拍攝展示（拍照 / 錄影 UI & 觸控操作示範）

| 實機靜態拍照觸控主畫面 | 實機錄影 / CineVlog 觸控介面 | 實機相簿回放與觸控縮放 (`Zoom I/O`) |
| :---: | :---: | :---: |
| ![實機靜態拍照觸控主畫面](docs/assets/demo-shooting-still.jpg) | ![實機錄影與 CineVlog 觸控介面](docs/assets/demo-shooting-movie.jpg) | ![實機相簿回放與觸控縮放](docs/assets/demo-playback-touch.jpg) |

**實機觸控互動實錄（9 宮格相簿點選 → 觸控縮放平移 → 拍照主畫面 → 滑動切換相片）：**

<p align="center">
  <img src="docs/assets/demo-real-touch.gif" width="480" alt="ZV-E10 實機觸控互動示範動圖"><br>
  <sub>完整原畫含音訊示範影片：<a href="docs/assets/demo-real-touch.mp4"><code>docs/assets/demo-real-touch.mp4</code></a></sub>
</p>

---

## 實機功能矩陣與工程路線圖

| 功能模組 | 目前狀態 | 技術實作與關鍵結論 |
| :--- | :--- | :--- |
| **開機直入靜態拍照 + 新觸控 UI** | ✅ 實機已驗證 | 透過 `0x01d6eb5a` 分支修補與 `0x02cf1111` 鉗位直入拍照模式，觸控與直向選單穩定運作 |
| **靜態拍照存檔（`DSC*.JPG`）** | ✅ 實機已驗證 | 修補 `osal_msg_size` 池桶 `>=` 判據與 `NID 0x1006` Gen4→Gen5 `+0x20 B` 對齊偏移，`mpr::RecordStill` 回傳 `mpr_err = 0` |
| **手動鏡頭無鏡頭釋放快門** | ✅ 實機已驗證 | `CamUserIf` 訊息 `0x4074` 原地協定重寫 + `0x4085 = 1` 解鎖無鏡頭快門釋放 |
| **曝光 / ISO / VDF / DISP 連動與直方圖** | ✅ 實機已驗證 | VDF 透傳零逾時，曝光參數、半按快門、`DISP_MODE_OPTION` 遮罩與 DISP 即時直方圖（`0x02cf0cb0`）正常連動 |
| **連拍 `Hi` 當機修復與 `Hi+` (11fps)** | ✅ 實機已驗證 | 攔截 `PID 0x401b` 將五代堆疊專用 `cap_mode=0x21` 改寫為四代 `0x01` 消除拍 2 張後硬重啟；`cont_hi_plus=1` 可選將選單 `Hi` 升級為 ZV-E10 `Hi+`（11fps） |
| **靜態相片回放預覽、滑動防花屏與 516 張當機修復** | ✅ 實機已驗證 | `6000×4000` 正常開啟；修復 `~516` 張相片 `Fsys_Lock 0x10001` 當機與 `0x100f` ABI（`e9ba345`）、左右滑動切圖花屏（`appFw:dmm_alloc_core` `0x64d -> 0x389(4)+0x50b3f(1)` 雙池重映射，`73c3f78`），補齊 SDF `0x0056000f` 綠邊修復、`ReceiveASync(Ex)` 逾時封頂與 `AvbbcDecChangeSpeed` 載荷修正 |
| **五代 `0x02cf` 隔離設定持久化** | ✅ 實機已驗證 | 於 `/setting/astra/g5_backup.kv` 實作 `GBK5` + CRC32 + 500ms 非同步合併防抖落盤（**絕不觸碰原廠 `BACKUP.BIN`**） |
| **SD 卡熱設定（`astra.ini`）、安全模式與日誌匯出** | ✅ 實機已驗證 | 支援 **38** 項執行期參數經 `/ASTRA/astra.ini` 同步（`efcs`、`silent_shutter`、`ui60_touch_opt`、`touch_fullscreen`、`wifi_5ghz_unlock`、`bt_debug`、`wake_orient_fix`、`yap_grain`、`lcd_cal_preset`、`oobe_on_fresh_kv` 等），提供 `ASTRA_SAFE`/`ASTRA_RESET` 逃生門禁並自動匯出日誌 |
| **LIRO 硬體外觀、PrFILE2 12 目錄多濾鏡包、`FL2`/`FL3`、YAP 顆粒與機背屏校色** | ✅ 實機已驗證 | 四管線 LIRO 硬體注入（`creative_look_liro=1`，12 槽全含 `FL2`/`FL3`）、SD 卡多濾鏡包流式切換（[g4host_bridge_isp_liro_packs.h](src/g4host_bridge_isp_liro_packs.h)：支援 **PrFILE2 `A:/` 12 目錄直掃與流式讀取**，相容 ≥64GB exFAT 卡無 `/mnt/sd` 場景，支援 `.zplook`/`.zvlook`/`.bin`/`.zpl`/`.zvl` 與 `*.ZPL*` 8.3 回退、自動分頁與 10+2 槽位映射）、黑白矩陣同步與 128 幀休眠自癒、YAP 五檔顆粒、PP 回退及 VPH 機背屏實時校色 |
| **60Hz UI、全螢幕觸控、四點觸控校準、HDMI 觸控對焦與雙撥輪** | ✅ 已修復待複測 | 實體電源撥片 `OFF` 關機已驗證；60Hz UI PLL + 單擊直達（`ui60_touch_opt`）；透過 `SetResourceTpMode(0)` + 底層 `touch_rect_tbl` 即時聯鎖解除硬體邊緣死區（`touch_fullscreen=1`，`1d3f132`）；新增 Cokee 第 12 項「觸控校準」（45 秒亂序四角採點、中心 `[64..191]` 零漂移邊緣線性拉伸、原子落盤 `/setting/astra/dg2tp.bin`，預設恆等映射）；修復 HDMI 觸控對焦冗餘 `PID 0x408b` 與 `PID 0x4122` `13B->12B`；ZV-E10 雙撥輪 `dial_config=3` + P/A/S/M 映射、`ISO AUTO` 最小快門 `0x0164`、106 項五表選單與 180° 自拍 OSD XOR |
| **系統音效、錄影起止提示音、多國語言解鎖與主題疊加** | ✅ 實機已驗證 | `GOT[fopen]` 映射 `/usr/share/avsystemsound/*.bin` → `Dslr_Emnt_*.bin`；新增 **錄影開始/結束提示音補全**（ADF `0x0204` `slot=5/6` 零音量回退 `3` + `mpr::SetIssueEvent(0x1006/0x1007)` 獨立非同步音訊執行緒兜底播音）；非國行 34 國語言解鎖 + `cn_wIcon.ttf`；`apply_theme_overlay.py` 無損疊加與 `--revert` |
| **5GHz Wi-Fi、BLE、Creators' App 與 USB MSC 驅動接管 / HDMI** | ✅ 實機已驗證 | 2.4GHz 手動 AP 二開與 Wi-Fi Direct 已驗證；5GHz Wi-Fi NVRAM 覆寫（`wifi_5ghz_unlock=0` 零掛鉤回退）、NetService `0x013e8402`、缺失 ODL 虛擬化、`0x02bb6244` 5s 非同步等待封頂、`GetMacAddress` bool 與三級 MAC 兜底、Creators' App 偽裝（`usb_spoof_zv1m2`、`ble_spoof_u0`）、`G4BLE_SE_EVT/RSP` 與 `bt_debug`、**五代 BLE GATT 注入（`8000CC00`/`8000EE00`）**、USB MSC `wait_conflict` 完成態過濾 + **`/dev/mmca` `BLKGETSIZE64` 容量預檢與 `libInfraMediaCommon.so` `mcmn_drv_open`/`close` 自動接管釋放**、UVC/UAC 與 Clean HDMI |
| **息屏防盲拍、旋轉透傳與真實電量** | ✅ 實機已驗證 | InfoLITHIUM 真實電量百分比已驗證（無有效上報時自動安全回退原廠電量條，避免假 `0%`）；息屏 S1/S2 喚醒防盲拍、調暗態半按 S1 直通與 S1 鬆開對帳、`CondVar::wait_timed` / VDF 端口自癒、冷啟動霍爾基線校準與麥克風指向性防卡頓 |
| **影片錄製、合併與 ShotMark** | ✅ 實機已驗證 | 隔離五代 `0x02f9` Backup、適配四代 `0x18 B` `AudioInfo` + WP TOCTOU 快照、PrFILE2 `Fsys_Combine`、`Fsys_FormatV2`、`Fsys_Lock(fd)`、`mcmn_log_record_string` 越界防護與 EFCS 極性修正（`0x4099`） |
| **Cokee 自訂頁（12 項）與五代開機精靈 (OOBE)** | ✅ 實機已驗證 | `My Menu` 第 1 頁 `Tab[0]` 標題覆寫為 `Cokee` 並原生融合 **12** 項（第 1 頁：`ISO AUTO` 最小快門 `0x0164`、`LIRO` `0x0116`、SD 濾鏡包 `0x0069`、濾鏡風格 `0x0201`、`YAP` 膠片顆粒、`Hi+` `0x0123`、全螢幕觸控 `0x0073`；第 2 頁：觸控校準 `0x01d4`、`UI 60Hz` `0x0072`、螢幕即時校色、螢幕色溫微調、一鍵恢復預設）；`oobe_on_fresh_kv=1` 無 KV 時展示 OOBE |
| **WBI 熱啟動映像寫入** | ⏸️ 排期延後 | 階段性延後至核心閉環完全驗證後再統一聯調 `nflasha5` `WBI1` 暖啟動寫入 |
| **自訂皮膚 / 無鎖快門音 / FTP** | 🔭 長期演進目標 | 推進 UI 皮膚客製化、無鎖雙槽快門音（`adf=12/13`）與 FTP 增強 |

---

## 跨代執行時期橋接架構

```mermaid
flowchart TB
    subgraph G5["Gen 5 ASTRA 使用者態（等長同 Hash 符號隔離）"]
        AppFw["appFw.so (ZV-1M2 UI / 序列引擎)"]
        LibMp5["libmp5.so / libOb5.so / libFsys5.so"]
    end

    subgraph Shim["跨代引導與執行時期墊片 (src/)"]
        Loader["appFwBoot_g4host.c\n16 MB 專屬堆疊調度 · GOT/IPC 路由"]
        Targets["target_qemu / target_real\nQEMU 與實機平台適配層"]
        CoreCfg["core_hook (W^X) / astra_config (astra.ini)"]
        Bridges["模組化協定橋接層\nipc / isp(+liro) / optics / input / ui60 / pwrsave / menu / net(+wireless) / extras(lang,batt,lcd_cal) / media(fsys,dmm,avbbc) / backup / usb"]
        ObjShim["libObjShim.S\n最小相容性符號樁"]
    end

    subgraph G4["Gen 4 原生宿主與硬體底盤 (ZV-E10)"]
        Host["im.elf (背景接力) · libObj.so · libmpr.so"]
        Drivers["libInfraSKD.so · libInfraLensCommunicator.so · /sabin/"]
    end

    AppFw --> Loader
    LibMp5 --> Loader
    Loader --> Targets
    Loader --> CoreCfg
    Loader --> Bridges
    AppFw --> ObjShim
    Bridges --> Host
    Targets --> Host
    ObjShim --> Host
    Host --> Drivers
```

### 核心原始碼模組（[src/](src/)）

| 檔案 | 職責說明 |
| :--- | :--- |
| [src/appFwBoot_g4host.c](src/appFwBoot_g4host.c) | 核心引導墊片：建立 **16 MB 專屬堆疊執行緒**、掛載 GOT/IPC 鉤子並協調各橋接子模組與目標適配層 |
| [src/g4host_target_qemu.h](src/g4host_target_qemu.h) / [src/g4host_target_real.h](src/g4host_target_real.h) | 平台適配拆分：QEMU 軟體光柵 / UART 注入後端 與 實機 `g4_handoff_real_device` 顯存/看門狗/WBI/日誌採集後端 |
| [src/g4host_core_hook.h](src/g4host_core_hook.h) | 單頁 W^X 跳板池、Thumb-2 指令邊界與 PC 相對預檢校驗器、`dl_iterate_phdr` 模組基底位址快取 |
| [src/g4host_astra_config.h](src/g4host_astra_config.h) | `/ASTRA/astra.ini` **38** 項熱設定解析（`ui60_touch_opt`、`touch_fullscreen`、`wifi_5ghz_unlock`、`bt_debug`、`wake_orient_fix`、`yap_grain`、`battery_pct`、`lcd_cal_*`、`usb_spoof_zv1m2`、`ble_spoof_u0` 等）、`ASTRA_SAFE`/`ASTRA_RESET` 逃生門禁與日誌匯出 |
| [src/g4host_bridge_ipc.h](src/g4host_bridge_ipc.h) | `CamUserIf` / `ADF` 跨代訊息改寫與門控：`0x4074`（`fixed[0x0d4]` 原子模式鎖）、`0x4099`/`0x4105`/`0x40e3` EFCS 真值表、`0x4044`/`0x4049`、`0x401b`、`0x412e`、`0x408b`/`0x4122` HDMI 對焦對齊、`0x2040`/`0x204e`/`0x2053`、AF 與錄影提示音門控 |
| [src/g4host_bridge_isp.h](src/g4host_bridge_isp.h) / [src/g4host_bridge_isp_liro.h](src/g4host_bridge_isp_liro.h) / [src/g4host_bridge_isp_liro_packs.h](src/g4host_bridge_isp_liro_packs.h) | ISP / 色彩模式、ADF 錄影提示音零音量回退與播音追蹤、四管線 LIRO 硬體外觀注入（`FL2`/`FL3`）、**PrFILE2 `A:/` 12 目錄直掃**與多濾鏡包流式切換、黑白矩陣同步、128 幀休眠自癒、YAP 五檔顆粒與 `0x4066` PP 回退 |
| [src/g4host_bridge_optics.h](src/g4host_bridge_optics.h) | VDF、E 接環實體快門/鏡頭接環解鎖（PRM `0x0bd`/`0x235`）、ZV-E1 雙編碼器 / 我的轉盤重映射與 `libMWF.so` 影子繼承橋接 |
| [src/g4host_bridge_input.h](src/g4host_bridge_input.h) 與 [src/g4host_bridge_ui60.h](src/g4host_bridge_ui60.h) | Vlog 按鍵與 W/T 變焦、ZV-E10 `WHEEL2`/`WHEEL3` 雙撥輪對齊與 P/A/S/M 映射、180° 自拍 OSD/TP XOR、`SetResourceTpMode(0)` 全螢幕觸控 + **四點觸控邊緣線性校準（`DG7-TP`）**、60Hz UI PLL + 單擊直達觸控、PCM 越界攔截與 100 幀健康重設 |
| [src/g4host_bridge_pwrsave.h](src/g4host_bridge_pwrsave.h) | `CondVar::wait_timed` 與 VDF 端口自癒、息屏 S1/S2 喚醒防盲拍、重力 `0x13000001` 原廠透傳回退（防重複旋轉）、SDF `0x0056000f` 綠邊與 `ReceiveASync(Ex)` 修復、麥克風指向性防卡頓 |
| [src/g4host_bridge_menu.h](src/g4host_bridge_menu.h) | `Tab[0]` `Cokee` **12** 項原生融合（`ISO AUTO` 最小快門 `0x0164`、`LIRO` `0x0116`、SD 濾鏡包 `0x0069`、濾鏡風格 `0x0201`、`YAP` 顆粒、`Hi+` `0x0123`、全螢幕觸控 `0x0073`、觸控校準 `0x01d4`、`UI 60Hz` `0x0072`、螢幕校色/色溫、一鍵恢復預設）、ISO/ISO 範圍遮罩解灰、106 項五表硬體選單與像素映射防當機保護 |
| [src/g4host_bridge_net.h](src/g4host_bridge_net.h) / [src/g4host_bridge_wireless.h](src/g4host_bridge_wireless.h) | 5GHz Wi-Fi NVRAM 覆寫、NetService `0x013e8402`（含 `cmd=0x25` 旁路與 `0x013e0002` 截斷 AP KV 保護）、缺失 ODL（含 `0x02d9`）虛擬化、`0x02bb6244` 5s 非同步等待封頂、BLE `0x01a00581` 放行、`GetMacAddress` bool + 三級原廠 MAC 兜底與 Creators' App 模式保留 |
| [src/g4host_bridge_extras.h](src/g4host_bridge_extras.h)（[lang](src/g4host_bridge_lang.h)、[batt](src/g4host_bridge_batt.h)、[lcd_cal](src/g4host_bridge_lcd_cal.h)） | 擴充聚合模組：34 國語言解鎖（`cn_wIcon.ttf` 軟連）、真實電量 `%`（`0x01bb794c`）與 VPH 機背屏校色（`/dev/mem`） |
| [src/g4host_bridge_media.h](src/g4host_bridge_media.h) | 媒體管理核心調度、`AudioInfo` 步長/WP 快照、`0x1006/0x1007` 錄影事件回調與 ShotMark 鉤子；拆分 [fsys](src/g4host_bridge_fsys.h)（`mcmn_log_record_string` 越界防護、`Fsys_FormatV2`/`Combine`/`Lock`、掛載前釋放 MSC 驅動）、[dmm](src/g4host_bridge_dmm.h)（`0x64d -> 0x389(4)+0x50b3f(1)` 回放滑動雙池）、[avbbc](src/g4host_bridge_avbbc.h) |
| [src/g4host_bridge_backup.h](src/g4host_bridge_backup.h) | 五代 `0x02cf`/`0x02f9` 隔離 KV 儲存（`GBK5` + CRC32 + 500ms 防抖、OOBE 判定、Cokee 預設與 5GHz 虛擬 NVRAM 讀取覆寫） |
| [src/g4host_bridge_usb.h](src/g4host_bridge_usb.h) | USB MSC（`wait_conflict` 完成態過濾 + **`/dev/mmca` `BLKGETSIZE64` 容量預檢與 `mcmn_drv_open`/`close` 驅動生命週期**）/ PTP（`usb_spoof_zv1m2`）/ UVC 串流橋接、BLE `U0` 偽裝、`bt_debug`、`G4BLE_SE_EVT/RSP` 追蹤與五代 `8000CC00`/`8000EE00` GATT 注入、冷啟動霍爾基線與 Micro-HDMI 熱插拔同步 |
| [src/libObjShim.S](src/libObjShim.S) | 提供五代相依的最小 ELF 符號相容樁（僅匯出必要進入點） |
| [src/test_bridge_media.c](src/test_bridge_media.c) | 無專有依賴的宿主機 C 單元測試套件（**82** 項測試，覆蓋 IPC、EFCS、SDF、回放雙池 DMM、LIRO/YAP、PrFILE2 `A:/` 12 目錄濾鏡包、全螢幕觸控與四點校準、USB MSC `/dev/mmca` 驅動、錄影提示音、LCD 校色、5GHz KV、MAC、BLE/GATT、雙撥輪、音效、喚醒防盲拍、選單與 OOBE 等邏輯） |

---

## 儲存庫目錄結構

```text
ZVE10-AppFw/
├── src/                      # C/ASM 執行時期墊片、跨代橋接標頭檔與宿主機單元測試
├── tools/
│   ├── build/                # 輸入準備、等長同 Hash 符號重新命名、修補、`cn_wIcon.ttf` 字體合成、主題疊加與 300 MB ext2 校驗
│   ├── diag/                 # 實機 `boot.log` 自動診斷（`analyze_boot_log.py`）與 ARM/Thumb-2 離線反組譯探針（`re_probe.py`）
│   ├── qemu/                 # QEMU (-M zve10) initramfs 打包、軟體光柵與 Web 觸控控制台
│   ├── flash/                # camtool (Jiritsu/MSC)、toolkit_fastboot、WBI1 保護差分刷寫與救磚工具
│   ├── flasher_rs/           # Astra Flasher 原生桌面版（Rust 單檔 EXE：三通道刷寫、免 WSL 本機一鍵編譯、WBI1 維護與日誌打包）
│   └── flasher/              # Astra 快速刷機工具（Python 跨平台本機網頁版）
├── tests/                    # Python 迴歸、設定鍵冒煙檢查與建置/刷寫單元測試套件
├── manifests/                # prod_image_manifest.json、rename_plan.json 等確定性清單
├── docs/                     # 架構圖、工程公理、韌體擷取、QEMU 建置與實機刷寫手冊
│   └── assets/               # 實機截圖、QEMU 錄影與贊助 QR Code
├── .agents/skills/           # 4 套標準化 AI 協作 Skill（總覽/QEMU/移植/逆向方法論）
├── LICENSE                   # GNU General Public License v3.0
├── CITATION.cff              # 學術與工程引用中繼資料
└── THIRD_PARTY_NOTICES.md    # 第三方開源元件與刷機載荷聲明
```

---

## 前置相依與開源致謝

| 資源 / 元件 | 來源 / 上游專案 | 本地約定 / 用途說明 |
| :--- | :--- | :--- |
| **ZV-E10 2.03 官方韌體** | [Sony 官方下載](https://www.sony.com/electronics/support/e-mount-body-zv-e-series/zv-e10/downloads) | 自備 `Update_ZVE10V203.dmg` 或實機備份擷取 `nflasha15.bin` |
| **Sony Linux 核心原始碼** | [linux-kernel.tar.gz](https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz) | `work/linux-kernel.tar.gz`（用於 QEMU 核心編譯） |
| **QEMU 11.1.2 & 工具鏈** | [qemu-11.1.2.tar.xz](https://download.qemu.org/qemu-11.1.2.tar.xz) / [Bootlin armv7-eabihf 2020.08-1](https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2) | 用於 `-M zve10` 模擬環境 |
| **宿主機基礎工具鏈** | [`uv`](https://docs.astral.sh/uv/)（自動拉取 `ziglang`、`pyelftools`、`pyusb` 等） | 宿主機安裝 `uv` 與 WSL2 / Linux（提供 `e2fsck`/`debugfs`/QEMU） |
| **基礎移植上游** | [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | 本儲存庫的原始開源上游基礎（GPLv3） |
| **USB / Camtool 套件** | [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | Jiritsu/MSC 線上除錯與修補注入（已整合至 `tools/flash/camtool/`） |
| **RAM-Live 與底層逆向研究** | [hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10) | MIT 授權；移植借鏡 LIRO 矩陣同步/YAP 顆粒、60Hz UI 與單擊觸控、雙撥輪、5GHz Wi-Fi/BLE/ODL、休眠喚醒/重力方向、SDF/CondVar 自癒、LCD 校色、真實電量、中文解鎖、`re_probe.py` 與 `cn_wIcon.ttf` 字體合成 |
| **ISO AUTO 最小快門與 `ZVLOOK01` 參考** | [dino2048/ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods) | `ISO AUTO` 最小快門速度（`0x0164`）功能機制參考（經由 `zve-10` 專案引入），以及 `ZVLOOK01`（v1/v2）多濾鏡包格式相容 |
| **Fastboot 刷寫架構** | [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | `stage1.bin` + `stage2-flash.bin` 1 MiB Sparse 刷寫與 Darwin `0x16` 保活（整合至 `tools/flash/toolkit_fastboot/`） |
| **QEMU / 逆向 / LUT 研究** | [chocotan/zve10-qemu](https://github.com/chocotan/zve10-qemu) · [chocotan/a7c2-qemu](https://github.com/chocotan/a7c2-qemu) · [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)<br>[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) · [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | `-M zve10` 機器模型、韌體解包、自訂 LUT 與創意外觀橋接研究 |

---

## 🤖 AI Agent 自主建置、打包與部署操作手冊（For AI Agents）

> [!IMPORTANT]
> **面向外部 AI Coding Agent（Claude Code / Codex / Cursor / Gemini CLI 等）的執行規範**。
> 執行編譯、打包、校驗或實機部署時，請**嚴格依本節決策矩陣與 Stage 0–6 門禁執行**，禁止猜測韌體基線、跳過校驗或未經人類授權觸發硬體寫入。

### 1. AI 強制安全紅線

1. **先讀 Skill 再動手**：先閱讀 [`.agents/skills/zve10-astra-overview/SKILL.md`](.agents/skills/zve10-astra-overview/SKILL.md) 及對應專項 Skill（實機讀 [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md)，QEMU 讀 [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md)）。
2. **分區與 NVRAM 紅線**：嚴禁修改 `nflasha3`、`nflasha7` 與 **`nflasha5` `0x2C000` (`WBI1`)**（僅 `nflasha15` `/usr` `314,572,800 B` 可寫）；嚴禁在 C/H 程式碼讀寫或刪除 `/setting/BACKUP.BIN`（五代設定僅存 `/setting/astra/g5_backup.kv`）。
3. **ELF ABI 與符號隔離硬門禁**：
   - 嚴禁在 `src/` 使用 `__thread` / `_Thread_local`（會產生 `PT_TLS`、`__tls_get_addr` 與 `R_ARM_TLS_DTPMOD32` 導致無法開機，`build_appfwboot.py` 已強制攔截）；
   - 嚴禁以 `dlsym(RTLD_DEFAULT, ...)` 查找 `libOb5.so` 同 Hash 改名符號（須對照 `manifests/rename_plan.json` 僅於 `libOb5.so` 句柄解析）；
   - 產物須滿足 `e_flags=0x05000002`、`<= GLIBC_2.4`（建議按職責拆分橋接標頭檔，不再設 5,500 行硬上限）。
4. **Git 零污染 & 寫盤授權**：嚴禁 `git add` `firmware/`、`build_out/`、`release_builds/` 或任何專有二進位；任何 `--flash` 前須確認已備妥原廠 `nflasha15.bin` + `nflasha5.bin` 並取得人類批准。

### 2. 版本、分支與目標決策矩陣

```text
dev（正在開發） ─(單測+門禁通過)─▶ testing（待實機實測） ─(實機驗收通過)─▶ main（已實測穩定版 + Tag）
```

| 項目 | 選型規則 | 判據 / 備註 |
| :--- | :--- | :--- |
| **Git 分支** | **`main`**：已實測穩定基線<br>**`testing`**：待實機驗收發測分支<br>**`dev`**：活躍開發主分支（含回放滑動雙池防花屏、`SetResourceTpMode(0)` 全螢幕觸控、Cokee **12** 項含四點觸控校準、USB MSC `/dev/mmca` 驅動接管、錄影提示音、PrFILE2 `A:/` 12 目錄濾鏡掃描與 **82** 項 C 單測） | 建置穩定版預設選 `main`；驗證補丁切 `testing`；寫程式改動切 `dev` |
| **四代 `/usr` (`nflasha15.bin`)** | **ZV-E10 Ver 2.03**，`314,572,800 B`（SHA-256 `cb15bc410800add6ad605a3433773c7a287703140c85b1b2939192976240bc60`） | 內部 `/lib/libObj.so` SHA-256 須為 `bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea` |
| **`libIMDB.so` (`--variant`)** | `dump`：`37,044 B`（實機匯出）；`fw`：`37,204 B`（官方 DMG 解包） | 預設 `--variant dump` 對齊 `manifests/prod_image_manifest.json` |
| **五代來源 (`--gen5-root`)** | **ZV-1M2** 解包根目錄 | `appFw.so` `64,273,528 B`、`libOb5.so` `3,931,624 B`、`libmp5.so` `3,038,540 B`、`AdjChkConfig.so` `82,440 B`、`/share/app/` `232` 檔 |
| **`build_appfwboot.py`** | 實機正式：**`--target real --no-ipc-probe`** | 除錯用 `--target real`；沙盒 `--target sandbox`；仿真 `--target qemu`；回歸 `--target all` |

### 3. Stage 0 -> Stage 6 確定性流水線

```powershell
# Stage 0 & 1: 環境、編譯門禁與宿主張測試 (無專有韌體亦可執行)
git status --short
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target all
uv run --with pytest pytest tests -q
wsl -e bash -c "cd \"$(wsl wslpath -a '$PWD')\" && gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media"

# Stage 2 & 3: 擷取基線、宿主修補與符號隔離 (正式發布可再跑 --target real --no-ipc-probe)
uv run python tools/build/prepare_inputs.py --gen4-image firmware/backup/nflasha15.bin --gen5-root <你的_ZV1M2_解包根目錄>
uv run python tools/build/patch_im_elf.py
uv run python tools/build/patch_mwf_shadow.py
uv run python tools/build/generate_hybrid_imdb.py --variant dump
uv run python tools/build/p2_patch_soname.py
uv run python tools/build/batch_rename_g5.py
uv run --with ziglang python tools/build/build_libobjshim.py
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe

# Stage 4: 打包並嚴格校驗 300 MB ext2 生產映像 (任一項失敗即 STOP)
uv run --with pyelftools python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
uv run --with pyelftools python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin

# Stage 6: 清零熔斷計數 + 預演 + 經授權差分刷入
uv run --with pyusb --with libusb-package --with pycryptodome python tools/flash/camtool/cam.py sh `
  "> /log/astra/boot.log && echo 0 > /setting/astra/fail_v2 && rm -rf /tmp/astra* /setting/astra/disable"
uv run --with pyusb --with libusb-package python tools/flash/probe_state.py
uv run --with pyusb --with libusb-package python tools/flash/check_image.py
uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin --diff-from firmware/backup/nflasha15.bin --dry-run
uv run --with pyusb --with libusb-package python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin --diff-from firmware/backup/nflasha15.bin --flash
```

---

## 🧑‍💻 人類開發者詳細教學（從零準備到實機部署與救磚）

1. **環境與克隆**：安裝 WSL2（含 `e2fsck`/`debugfs`）與 [`uv`](https://docs.astral.sh/uv/)，若需刷機先用 [Zadig](https://zadig.akeo.ie/) 為 Fastboot（`18D1:4EE0`）安裝 `libusbK` 或 `WinUSB`。克隆預設建議 **`main`**（已實測穩定版），測最新候選功能切 **`testing`**，開發切 **`dev`**：
   ```powershell
   git clone -b main https://github.com/CokeeNetworks/ZVE10-AppFw.git
   cd ZVE10-AppFw
   ```
2. **選型對照**：相機須先處於 **ZV-E10 2.03** 並備份 `firmware/backup/nflasha15.bin` 與 `nflasha5.bin`；五代來源使用 **ZV-1M2** 解包目錄；日常編譯用 `--target real --no-ipc-probe`。
3. **編譯、測試與打包**：依序執行上方 Stage 1–4。若需 QEMU 瀏覽器預覽（需先跑 `--target qemu` 或 `all`），參考 [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) 後執行 `wsl -e bash tools/qemu/prepare_astra_qemu.sh` 與 `.\tools\qemu\start-astra-web.ps1 -Port 8765 -OpenBrowser`。
4. **實機部署（二選一）**：
   - **方式 A（已裝 Astra 快速升級）**：將 `build_out/appFwBoot_real.so` 更名為 `appFwBoot.so` 替換相機 `/usr/lib/appFwBoot.so`（並可同步更新 `/tool/LeakTracer.so`）後重啟。
   - **方式 B（首次安裝 / 完整 300 MB 映像差分刷入）**：透過 `cam.py` 清 `fail_v2`，Pico 15 秒窗口注入 `stage1.bin` 進 Fastboot，依序跑 `probe_state.py`、`check_image.py`、`--dry-run` 與 `flash_robust.py --flash`（細節見 [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md)）。
5. **SD 卡熱設定與救磚**：開機後檢視 `/ASTRA/logs/version.txt` 與全部 **38** 項 `/ASTRA/astra.ini` 參數（含 `touch_fullscreen`、`bt_debug`，支援 `/ASTRA_SAFE` 安全降級或 `/ASTRA_RESET` 熔斷複位；若首次無 KV 的 `oobe_on_fresh_kv=1` 向導卡住，在 `astra.ini` 設為 `0` 即可跳過），`MENU -> 我的選單` 第 1 頁為 `Cokee`（**12** 項預置，含 `ISO AUTO` 最小快門 `0x0164`、SD 濾鏡包 `0x0069`、濾鏡風格 `0x0201`、全螢幕觸控 `0x0073` 與四點觸控校準 `0x01d4`）。紅燈不亮進 Fastboot 跑 `restore_wbi_auto.py`；黑屏/回退跑 `extract_fat_logs.py --partitions all` + `analyze_boot_log.py`；還原原廠執行 `restore_factory_pure.py --fresh`。

---

## 文件與 AI Skills 索引

### 工程文件（[docs/](docs/) · 目前以簡體中文為主）

- [docs/architecture.md](docs/architecture.md) —— 4 張系統架構圖、載入時序與關鍵檔案映射
- [docs/methodology.md](docs/methodology.md) —— 跨代移植四大工程公理與逆向定位方法論
- [docs/firmware-extraction.md](docs/firmware-extraction.md) —— 官方韌體解包、實機備份與基線雜湊核對
- [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) —— QEMU `-M zve10`、核心與 `initramfs-ui` 建置教學
- [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md) —— Pico 串列注入、USB 沙盒驗證、差分刷寫與救磚規程
- [docs/OPERATIONS_RUNBOOK.md](docs/OPERATIONS_RUNBOOK.md) —— 實機日常開發指令速查表與常見問題排查

### 內建 AI Agent Skills（[`.agents/skills/`](.agents/skills/zve10-astra-overview/SKILL.md)）

- [`zve10-astra-overview`](.agents/skills/zve10-astra-overview/SKILL.md) —— 儲存庫結構總覽與任務路由入口
- [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md) —— QEMU 模擬建置、軟體光柵與 Web 觸控控制台除錯
- [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md) —— USB 沙盒預檢、生產映像建置、差分刷寫與救磚
- [`zve10-astra-methodology`](.agents/skills/zve10-astra-methodology/SKILL.md) —— 跨代符號隔離、堆疊幀分析與崩潰定位方法論

---

## 參與貢獻與協作

歡迎所有從事 Sony 微單逆向工程、嵌入式 ARM 與跨代驅動移植的開發者參與協作：

- **問題回報與任務追蹤**：[GitHub Issues](https://github.com/CokeeNetworks/ZVE10-AppFw/issues)（請盡量附上實機串列/開機日誌與重現步驟）
- **提交程式碼**：[GitHub Pull Requests](https://github.com/CokeeNetworks/ZVE10-AppFw/pulls)

**提交 PR 前請確認遵守以下工程規範**：
1. 嚴禁提交任何 Sony 專有二進位檔、韌體碎片或解密金鑰；
2. 對 `src/` 橋接程式碼的修改須附帶並通過 [src/test_bridge_media.c](src/test_bridge_media.c) 宿主機單元測試（`-Wall -Wextra -Werror`）；
3. 任何涉及 NVRAM（`BACKUP.BIN`）或高風險 DMM 重映射的改動，必須先經獨立驗證並提供隔離兜底方案。

---

## 贊助支持

如果本專案對您研究 Sony 相機逆向或跨代韌體移植有所幫助，歡迎透過微信贊賞碼支持開發維護團隊（**h** 與 **Cokee**），以持續支應實機損耗、硬體除錯設備與 **AI 輔助逆向開銷**：

| h 的贊賞碼 | Cokee 的贊賞碼 |
| :---: | :---: |
| <img src="docs/assets/sponsor-h.jpg" width="220" alt="h 的贊賞碼"> | <img src="docs/assets/sponsor-cokee.jpg" width="220" alt="Cokee 的贊賞碼"> |

---

## 致謝與上游引用（Acknowledgements & References）

本專案與 **Astra Flasher** 桌面刷機工具建立並參考了以下開源專案與社群逆向研究，謹此致謝：

- **[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public)**（GPLv3）：原始跨代引導／墊片架構、符號隔離與刷機安全紅線基線。
- **[dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)**（MIT）：BootROM Fastboot `stage1.bin` / `stage2-flash.bin`、Pico 串列注入協議、Windows 長度界定 Senser 幀讀取（修復 32 KiB 阻塞）、ZV-E10 2.03 Jiritsu `GET_FILE` / `MOUNT` / 440 B 開源載入器（`launch.S` / `launch.so`）與工作區安全清理流程。
- **[nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool)**：ZV-E10 USB 服務模式（Senser / Jiritsu）協議觀測、macOS 握手流程與 Windows 驅動／USB 掛死診斷參考。
- **[ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE)**（MIT）：Sony Senser USB 認證與底層傳輸協議。
- **[hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10)**（MIT）與 **[dino2048/ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods)**：跨代硬體選單、無線與濾鏡逆向研究。
- **[pbatard/libwdi (Zadig)](https://github.com/pbatard/libwdi)**（GPLv3，[zadig.akeo.ie](https://zadig.akeo.ie/)）：Astra Flasher 內建 Windows WinUSB 驅動快速下載與安裝助手所呼叫的官方開源工具。

完整授權與第三方聲明詳見 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

---

## 開源授權與署名（License）

本儲存庫中的所有原始碼、建置腳本與原創文件皆以 **[GNU General Public License v3.0 (GPLv3)](LICENSE)** 授權開源。任何基於本專案的二次開發、修改或分發行為，均須保留原始版權與上游儲存庫出處署名（[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) 及 [CITATION.cff](CITATION.cff)），並以相同的 GPLv3 授權公開衍生作品原始碼；第三方元件版權詳見 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
