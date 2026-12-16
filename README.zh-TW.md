# ZVE10-AppFw

**Sony ZV-E10（Gen 4）× Gen 5 ASTRA 開放韌體增強專案**

[简体中文](README.md) | [English](README.en.md) | **繁體中文** | [日本語](README.ja.md)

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
>    - **創意外觀（`FL`、`VV2`、`IN`、`SH` 等）**：現已預設透過 **`creative_look_pp=1`** 自動合成對應至四代硬體 Picture Profile（`PID 0x4066` 54B）即時成片；五代原廠 ISP 查表與完整 LUT 管線尚未直接接入（如需原廠級查表可參考 [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge)）。
>    - **自訂 User LUT**：須配合 [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) 之流程進行訓練與生成。
> 4. **刷機前置備份**：執行任何實機寫入操作前，務必完整備份原廠 `nflasha15.bin`（`/usr`）與 `nflasha5.bin`（`WBI1`），並嚴格遵守 `0x2C000` 磁區保護規程。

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
| **連拍 `Hi` 當機修復與 `Hi+` (11fps)** | ✅ 程式碼修復 / 待實測 | 攔截 `PID 0x401b` 將五代堆疊專用 `cap_mode=0x21` 改寫為四代 `0x01` 消除拍 2 張後硬重啟；`cont_hi_plus=1` 可選將選單 `Hi` 升級為 ZV-E10 `Hi+`（11fps） |
| **靜態相片回放預覽** | ✅ 實機已驗證 | `6000×4000` 正常開啟；部分滑動縮圖 DMM 池將於獨立分支逐項驗證，避免影響主回放 |
| **五代 `0x02cf` 隔離設定持久化** | ✅ 已併入實測 | 於 `/setting/astra/g5_backup.kv` 實作 `GBK5` + CRC32 + 500ms 非同步合併防抖落盤（**絕不觸碰原廠 `BACKUP.BIN`**） |
| **SD 卡熱設定（`astra.ini`）與自動匯出日誌** | ✅ 已併入實測 | 支援 26 項執行期參數經 `/ASTRA/astra.ini` 同步（EFCS、靜音電子後簾 `silent_shutter`、`cont_hi_plus`、防閃爍 `0x4116`、首次無 KV 精靈 `oobe_on_fresh_kv` 等）並自動匯出 `/log/astra/*` 至 `/ASTRA/logs/` |
| **創意外觀 PP 合成與實體按鍵 / 翻轉屏 / E 接環** | ✅ 已併入實測 | `FL`/`VV2`/`IN`/`SH` → `0x4066` 54B 硬體 PP、頂部 Still/Movie/S&Q 與 W/T 變焦桿、180° 自拍 OSD XOR、E 接環快門/鏡頭解鎖及鏡頭補償自動（`0x40a1..a3`） |
| **全系統提示音 / 快門音 & 主題疊加工具** | ✅ 已併入實測 | `GOT[fopen]` 映射 `/usr/share/avsystemsound/*.bin` → `Dslr_Emnt_*.bin`；`apply_theme_overlay.py` 支援音效/主題無損疊加與 `--revert` 還原 |
| **機內格式化 & USB UVC / HDMI / IEM 彈窗抑制** | ✅ 已併入實測 | 橋接 `Fsys_FormatV2`（A 槽安全護欄）、USB UVC/UAC 串流、Micro-HDMI 同步與 Clean HDMI（`hdmi_clean_output`）、抑制 IEM 彈窗（`hide_iem_nag`） |
| **影片錄製與成片合併（`C*.MP4`）** | ✅ 實機已驗證 | 隔離五代 `0x02f9` Backup 子系統、適配四代 `0x18 B` `AudioInfo` 步長（解決 `err=0xb`）並透過 PrFILE2 `pf2_combine` 實作 `Fsys_Combine` 簇鏈合片（停錄/存檔正常） |
| **WBI 熱啟動映像寫入** | ⏸️ 排期延後 | 階段性延後至核心錄影閉環完成後再統一聯調 `nflasha5` `WBI1` 暖啟動寫入 |
| **自訂皮膚 / 完整色彩工作流 / 5GHz Wi-Fi & FTP** | 🔭 長期演進目標 | 待基礎拍照/錄影/設定/電源閉環完成後逐步推進 UI 皮膚客製化、色彩工作流與無線傳圖增強 |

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
        Bridges["模組化協定橋接層\nipc / isp / optics / input / media(fsys,dmm,avbbc) / backup / usb"]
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
| [src/appFwBoot_g4host.c](src/appFwBoot_g4host.c) | 核心引導墊片（<5,500 行）：建立 **16 MB 專屬堆疊執行緒**、掛載 GOT/IPC 鉤子並協調各橋接子模組與目標適配層 |
| [src/g4host_target_qemu.h](src/g4host_target_qemu.h) / [src/g4host_target_real.h](src/g4host_target_real.h) | 平台適配拆分：QEMU 軟體光柵 / UART 注入後端 與 實機 `g4_handoff_real_device` 顯存/看門狗/WBI/日誌採集後端 |
| [src/g4host_core_hook.h](src/g4host_core_hook.h) | 單頁 W^X 跳板池、Thumb-2 指令邊界與 PC 相對預檢校驗器、`dl_iterate_phdr` 模組基底位址快取 |
| [src/g4host_astra_config.h](src/g4host_astra_config.h) | `/ASTRA/astra.ini` 26 項熱設定解析、`efcs`/`silent_shutter`/`cont_hi_plus`/`oobe_on_fresh_kv` 等開關、SD 卡雙向同步與自動匯出日誌 |
| [src/g4host_bridge_ipc.h](src/g4host_bridge_ipc.h) | `CamUserIf` 跨代訊息改寫器：`0x4074`、`0x4049`（無鏡頭鎖）、`0x401b`/`0x400e`（連拍 `Hi` 修復與 `Hi+`）、`0x1006`、`0x2040`、`0x204e` |
| [src/g4host_bridge_isp.h](src/g4host_bridge_isp.h) | ISP / 色彩模式對應、Creative Look（`FL`/`VV2`/`IN`/`SH`）→ `0x4066` 54B Picture Profile 合成與開機強制拍照修補 |
| [src/g4host_bridge_optics.h](src/g4host_bridge_optics.h) | VDF、E 接環實體快門/鏡頭接環解鎖（PRM `0x0bd`/`0x235`）與 `libMWF.so` 影子繼承橋接 |
| [src/g4host_bridge_input.h](src/g4host_bridge_input.h) | Vlog 頂部 Still/Movie/S&Q 鍵與 W/T 變焦桿、180° 自拍 OSD XOR、觸控方向連動、`osal_msg_size` 與 100 幀健康重設（已合併原 `sched`） |
| [src/g4host_bridge_media.h](src/g4host_bridge_media.h) | 媒體管理核心調度與 `mpr` 在途鎖追蹤；拆分 [fsys](src/g4host_bridge_fsys.h)（含 `Fsys_FormatV2`）、[dmm](src/g4host_bridge_dmm.h)、[avbbc](src/g4host_bridge_avbbc.h) 三子模組 |
| [src/g4host_bridge_backup.h](src/g4host_bridge_backup.h) | 五代 `0x02cf` 隔離 KV 儲存（`GBK5` + CRC32 + 500ms 非同步合併防抖，以及直方圖 / Clean HDMI / IEM 虛擬預設值） |
| [src/g4host_bridge_usb.h](src/g4host_bridge_usb.h) | USB MSC / PTP / UVC 串流橋接、ConflictLock 等待、按鍵快取與 Micro-HDMI 熱插拔同步 |
| [src/libObjShim.S](src/libObjShim.S) | 提供五代相依的最小 ELF 符號相容樁（僅匯出必要進入點） |
| [src/test_bridge_media.c](src/test_bridge_media.c) | 無專有依賴的宿主機 C 單元測試套件（51 項測試，全面覆蓋 IPC、熱設定、DMM、Backup KV、音效、連拍等邏輯） |

---

## 儲存庫目錄結構

```text
ZVE10-AppFw/
├── src/                      # C/ASM 執行時期墊片、跨代橋接標頭檔與宿主機單元測試
├── tools/
│   ├── build/                # 輸入準備、等長同 Hash 符號重新命名、修補、主題疊加與 300 MB ext2 打包校驗
│   ├── diag/                 # 實機 boot.log 自動診斷與異常分析腳本
│   ├── qemu/                 # QEMU (-M zve10) initramfs 打包、軟體光柵與 Web 觸控控制台
│   └── flash/                # camtool (Jiritsu/MSC)、toolkit_fastboot、WBI1 保護差分刷寫與救磚工具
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

## 快速開始（開發者工作流程）

### 前置相依與開源致謝

| 資源 / 元件 | 來源 / 上游專案 | 本地約定 / 用途說明 |
| :--- | :--- | :--- |
| **ZV-E10 2.03 官方韌體** | [Sony 官方下載](https://www.sony.com/electronics/support/e-mount-body-zv-e-series/zv-e10/downloads) | 自備 `Update_ZVE10V203.dmg` 擷取 `nflasha15.bin` |
| **Sony Linux 核心原始碼** | [linux-kernel.tar.gz](https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz) | `work/linux-kernel.tar.gz`（用於 QEMU 核心編譯） |
| **QEMU 11.1.2 & 工具鏈** | [qemu-11.1.2.tar.xz](https://download.qemu.org/qemu-11.1.2.tar.xz) / [Bootlin armv7-eabihf 2020.08-1](https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2) | 用於 `-M zve10` 模擬環境 |
| **宿主機基礎工具鏈** | [`uv`](https://docs.astral.sh/uv/)（自動拉取 `ziglang`、`pyelftools`、`pyusb` 等） | 宿主機安裝 `uv` 與 WSL2（用於 `e2fsck`/`debugfs`/QEMU） |
| **基礎移植上游** | [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | 本儲存庫的原始開源上游基礎（GPLv3） |
| **USB / Camtool 套件** | [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | Jiritsu/MSC 線上除錯與修補注入（已整合至 `tools/flash/camtool/`） |
| **Fastboot 刷寫架構** | [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | `stage1.bin` + `stage2-flash.bin` 1 MiB Sparse 刷寫與 Darwin `0x16` 保活（整合至 `tools/flash/toolkit_fastboot/`） |
| **QEMU / 逆向 / LUT 研究** | [chocotan/zve10-qemu](https://github.com/chocotan/zve10-qemu) · [chocotan/a7c2-qemu](https://github.com/chocotan/a7c2-qemu) · [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)<br>[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) · [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | `-M zve10` 機器模型、韌體解包、自訂 LUT 與創意外觀橋接研究 |

### Step 1：準備基線韌體輸入

依 [docs/firmware-extraction.md](docs/firmware-extraction.md) 從個人實機備份或官方安裝包擷取檔案至本地 `firmware/` 後執行：

```powershell
uv run python tools/build/prepare_inputs.py `
  --gen4-image firmware/backup/nflasha15.bin `
  --gen5-root <你的_ZV1M2_解包根目錄>
```

### Step 2：預處理宿主函式庫與交叉編譯墊片

```powershell
# 1. 四代宿主預處理（im.elf 背景接力 + libMWF 影子繼承 + libIMDB 裁剪；libObj.so 維持出廠原件）
uv run python tools/build/patch_im_elf.py
uv run python tools/build/patch_mwf_shadow.py
uv run python tools/build/generate_hybrid_imdb.py --variant dump

# 2. 五代函式庫 SONAME 改寫與等長同 Hash 符號隔離
uv run python tools/build/p2_patch_soname.py
uv run python tools/build/batch_rename_g5.py

# 3. 交叉編譯樁函式庫與跨代引導墊片 (e_flags=0x05000002, GLIBC<=2.4)
uv run --with ziglang python tools/build/build_libobjshim.py
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target all
# 實機正式發布建議關閉 IPC probe 以消除熱路徑日誌開銷：
# uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe
```

### Step 3A：執行宿主機單元測試（零專有韌體相依）

無須任何 Sony 二進位檔案即可於 Linux / WSL2 / MSYS2 環境執行 47 項 C 單元測試與 Python 冒煙迴歸：

```bash
gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media
uv run --with pytest pytest tests -q
```

### Step 3B：QEMU (`-M zve10`) Web UI 模擬驗證

依 [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) 設定模擬環境（預設位於 `~/zve10-qemu/work`，可透過 `ZVE10_QEMU_WORK` 覆寫）：

```powershell
wsl -e bash tools/qemu/prepare_astra_qemu.sh
.\tools\qemu\start-astra-web.ps1 -Port 8765 -OpenBrowser
```

### Step 3C：建置生產映像並安全差分刷入（僅限開發者）

刷機前務必詳閱 [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md)：

```powershell
# 1. 打包並校驗 300 MB ext2 生產映像
uv run python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
uv run python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin

# 2. 指紋核對 + 保護 0x2C000 (WBI1) 之差分刷入
uv run python tools/flash/check_image.py
uv run python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin `
  --diff-from firmware/backup/nflasha15.bin `
  --flash
```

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

## 開源授權與署名（License）

本儲存庫中的所有原始碼、建置腳本與原創文件皆以 **[GNU General Public License v3.0 (GPLv3)](LICENSE)** 授權開源。任何基於本專案的二次開發、修改或分發行為，均須保留原始版權與上游儲存庫出處署名（[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) 及 [CITATION.cff](CITATION.cff)），並以相同的 GPLv3 授權公開衍生作品原始碼；第三方元件版權詳見 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
