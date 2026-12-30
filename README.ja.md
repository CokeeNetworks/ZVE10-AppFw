# ZVE10-AppFw

**Sony ZV-E10 (Gen 4) × Gen 5 ASTRA オープンファームウェア拡張プロジェクト**

[简体中文](README.md) | [English](README.en.md) | [繁體中文](README.zh-TW.md) | **日本語** | [更新履歴 (CHANGELOG)](CHANGELOG.md)

> **CokeeNetworks/ZVE10-AppFw** は、**Sony ZV-1M2（Gen 5 ASTRA）** の新タッチメニュー UI および操作フレームワークを **Sony ZV-E10（Gen 4）** ハードウェアへ移植するコミュニティ継続メンテナンスリポジトリです。上流の [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public)（GNU GPLv3）を基盤として独立して開発を継続し、世代間プロトコルのリバースエンジニアリング、実機安定性修正、日常的な実用性向上を進めています。

<p>
  <img src="https://img.shields.io/badge/Audience-Developers%20Only-critical" height="20" alt="Audience: Developers Only">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" height="20" alt="License: GPLv3"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/stargazers"><img src="https://img.shields.io/github/stars/CokeeNetworks/ZVE10-AppFw?style=flat" height="20" alt="GitHub Stars"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/issues"><img src="https://img.shields.io/github/issues/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Issues"></a>
  <a href="https://github.com/CokeeNetworks/ZVE10-AppFw/pulls"><img src="https://img.shields.io/github/issues-pr/CokeeNetworks/ZVE10-AppFw" height="20" alt="GitHub Pull Requests"></a>
  <a href="#スポンサー"><img src="https://img.shields.io/badge/Sponsor-Support%20Dev-ff69b4?logo=githubsponsors&logoColor=white" height="20" alt="Sponsor"></a>
</p>

> [!CAUTION]
> **開発者専用 · 一般ユーザーの書き込み厳禁（文鎮化防止警告）**
> 本プロジェクトは実験的な研究開発コードベースであり、組込み Linux・ARM リバースエンジニアリング・Fastboot/UART ハードウェアデバッグおよび復旧手順に習熟した**開発者のみを対象**としています。**一般ユーザーがビルドまたは実機へ書き込むことは厳禁です**。パーティションベースラインの不一致、保護カウンタ未リセット、または `nflasha5` の `0x2C000` (`WBI1`) セクタへの誤書き込みにより起動不能（ハード文鎮化）となる恐れがあります。

> [!WARNING]
> **著作権・免責・機能境界に関する重要事項**
> 1. **プロプライエタリファームウェアの非同梱**：本リポジトリにはソニー独自のファームウェア、パーティションダンプ、共有ライブラリ、UI アセット（`appFw.so`、`libObj.so`、`nflasha15.bin` 等）は**一切含まれていません**。開発者自身の正当な実機または公式アップデータからローカルの `firmware/` ディレクトリ（`.gitignore` 指定済み）へ抽出してください。
> 2. **同梱されている非ソニー製ペイロード**：非ソニー製の低レベル書き込み補助ペイロード（`tools/flash/stage2.bin`、`tools/flash/stage2_turbo_cmd25.bin`、`tools/flash/hardware/fastboot_zve10.bin`）およびオープンソース `pmca` コンポーネントのみ同梱しています（詳細は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) を参照）。
> 3. **既知の制約（クリエイティブルック / カスタム LUT）**：
>    - **クリエイティブルック（`FL`、`VV2`、`IN`、`SH`、`BW`、`SE` 等）＆フィルムグレイン**：現在は **`creative_look_liro=1`**（デフォルト有効）による Gen 4 LIRO ハードウェア 4 パイプライン実時間注入（モノクロ行列同期・128 フレーム休止自己修復・YAP 5 段階グレイン `yap_grain` 対応）を主系とし、Picture Profile（`PID 0x4066` 54B、`creative_look_pp=1`）をフォールバックとして併用します。独自 `.zplook` パッケージ読込にも対応（拡張 LUT 研究は [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) を参照）。
>    - **カスタム User LUT**：`.zplook` 生成または [Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) の学習・生成パイプラインを併用してください。
> 4. **書き込み前の必須バックアップ**：実機への書き込み操作前には必ず純正 `nflasha15.bin`（`/usr`）および `nflasha5.bin`（`WBI1`）の完全バックアップを取得し、`0x2C000` セクタ保護ルールを厳守してください。

> [!TIP]
> **Astra Flasher クロスプラットフォーム書き込み＆ローカル一括ビルドツール（推奨）**
> - **Windows / macOS / Linux ネイティブ版**（[tools/flasher_rs/](tools/flasher_rs/README.md) · [GitHub Releases](https://github.com/CokeeNetworks/ZVE10-AppFw/releases)）：Python 不要・純正ファーム非同梱の純 Rust ビルド（Windows `.exe` / macOS Universal `.app` / Linux x64 `.tar.gz`）。オフライン安全モード起動、免責同意・使用ガイド内蔵。**3 OS 対応 Wi-Fi カメラ IP 自動検出**・有線 Fastboot（Pico UART 注入内蔵）・USB 通常起動エージェント配備、**ビルド環境セルフチェック（`--env-check`、ARMv7 クロスコンパイル実測）**、**ローカル PC のみで GitHub URL（またはローカルフォルダ / `.zip` / `.so`）からファームをワンクリックビルド**（WSL 不要の純 Rust `ext2` 注入エンジン）、純正バックアップ、WBI1 個別修復・**先頭 512 バイト消去**（3 項目二重確認＋リードバック検証）、**アプリ＆カメラログ一括 `.zip` エクスポート**を搭載。
> - **クロスプラットフォーム Web UI 版**（[ガイド（中国語）](docs/astra-flasher-guide.md)）：リポジトリルートで `python -IB tools/flasher/app.py`（Python 3.10+）を実行。
> - **ブランチ統一**：書き込みアプリとファームウェアは `dev` / `main` ブランチで一元管理され、`flasher-v*` タグのプッシュで GitHub Actions が Windows / macOS / Linux 版を一括公開します。

---

## 実機動作デモ（静止画・動画 UI & タッチ操作実演）

| 実機 静止画撮影タッチメイン画面 | 実機 動画・CineVlog タッチ画面 | 実機 再生・タッチズーム (`Zoom I/O`) |
| :---: | :---: | :---: |
| ![実機 静止画撮影タッチメイン画面](docs/assets/demo-shooting-still.jpg) | ![実機 動画・CineVlog タッチ画面](docs/assets/demo-shooting-movie.jpg) | ![実機 再生・タッチズーム](docs/assets/demo-playback-touch.jpg) |

**実機タッチ操作実録（9 分割サムネイル選択 → タッチ拡大・移動 → 撮影 UI → スワイプ切替）：**

<p align="center">
  <img src="docs/assets/demo-real-touch.gif" width="480" alt="ZV-E10 実機タッチ操作デモ GIF"><br>
  <sub>音声付きフル解像度 MP4 動画：<a href="docs/assets/demo-real-touch.mp4"><code>docs/assets/demo-real-touch.mp4</code></a></sub>
</p>

---

## 実機検証マトリクス＆開発ロードマップ

| 機能モジュール | 状態 | 実装・検証ノート |
| :--- | :--- | :--- |
| **静止画モード起動 + 新タッチ UI** | ✅ 実機検証済み | `0x01d6eb5a` 分岐パッチと `0x02cf1111` クランプにより静止画モードで起動。タッチ・縦型メニュー安定動作 |
| **静止画 SD 保存（`DSC*.JPG`）** | ✅ 実機検証済み | `osal_msg_size` プールバケット `>=` 判定および `NID 0x1006` Gen4→Gen5 `+0x20 B` アラインメント修正により `mpr_err = 0` で保存成功 |
| **マニュアルレンズ（レンズなしレリーズ）** | ✅ 実機検証済み | `CamUserIf` `0x4074` インプレース書き換え + `0x4085 = 1` によりレリーズ許可を解除 |
| **露出 / ISO / VDF / DISP 連動＆ヒストグラム** | ✅ 実機検証済み | VDF パススルータイムアウト 0 回、半押し・露出 3 要素・`DISP_MODE_OPTION`・DISP リアルタイムヒストグラム（`0x02cf0cb0`）正常動作 |
| **連写 `Hi` クラッシュ修正 & `Hi+` (11fps)** | ✅ 実機検証済み | `PID 0x401b` の積層 CMOS 用 `cap_mode=0x21` を `0x01` へ書き換えて 2 枚後のハードリセットを解消。`cont_hi_plus=1` でメニュー `Hi` を ZV-E10 `Hi+` (11fps) 化可能 |
| **静止画再生プレビュー・スワイプ乱れ＆516 枚クラッシュ修正** | ✅ 実機検証済み | 6000×4000 デコード動作。約 516 枚目の `Fsys_Lock 0x10001` クラッシュ＆`0x100f` ABI 修正（`e9ba345`）、スワイプ切替時の画面乱れ修正（`appFw:dmm_alloc_core` `0x64d -> 0x389(4)+0x50b3f(1)` デュアルプール再マップ、`73c3f78`）、SDF `0x0056000f` 緑縁修正、`ReceiveASync(Ex)` タイムアウト上限、`AvbbcDecChangeSpeed` 補正を統合 |
| **Gen 5 `0x02cf` 隔離設定永続化** | ✅ 実機検証済み | `/setting/astra/g5_backup.kv` へ `GBK5` + CRC32 + 500ms 非同期デバウンス保存（**純正 `BACKUP.BIN` には一切触れない設計**） |
| **SD 熱設定（`astra.ini`）・セーフモード＆ログ出力** | ✅ 実機検証済み | `/ASTRA/astra.ini` で **38** 個の実行時キー（`efcs`、`silent_shutter`、`ui60_touch_opt`、`touch_fullscreen`、`wifi_5ghz_unlock`、`bt_debug`、`wake_orient_fix`、`yap_grain`、`lcd_cal_preset`、`oobe_on_fresh_kv` 等）を同期、`ASTRA_SAFE`/`ASTRA_RESET` 退避ゲート＆自動ログ書出し対応 |
| **LIRO ハードウェアルック・PrFILE2 12 フォルダ複数パック・`FL2`/`FL3`・YAP 粒子・LCD 較正** | ✅ 実機検証済み | 4 パイプライン Gen 4 LIRO 注入（`creative_look_liro=1`：`FL2`/`FL3` 含む 12 スロット）、SD 複数フィルタパック切替（[g4host_bridge_isp_liro_packs.h](src/g4host_bridge_isp_liro_packs.h)：**PrFILE2 `A:/` 12 ディレクトリ直接スキャン＆ストリーム読込**で exFAT SDXC に対応、`.zplook`/`.zvlook`/`.bin`/`.zpl`/`.zvl`＋`*.ZPL*` 8.3 フォールバック、自動ページング＆10+2 マップ）、BW 行列同期・128 フレーム復旧、YAP 5 段階グレイン、PP フォールバック＆VPH 背面液晶色較正 |
| **60Hz UI・フルスクリーンタッチ・4 点タッチ較正・HDMI タッチ AF＆デュアルダイヤル** | ✅ 修正済 / 実機再検証待ち | 物理電源 `OFF` 電源断検証済み。60Hz UI PLL＆ワンタップ操作（`ui60_touch_opt`）、`SetResourceTpMode(0)`＋`touch_rect_tbl` リアルタイム連動でハードウェア端死角を解消（`touch_fullscreen=1`、`1d3f132`）、Cokee 12 項目目 **タッチ較正**（45 秒順不同 4 隅タップ・中央 `[64..191]` ズレ無し端ストレッチ・`/setting/astra/dg2tp.bin` 原子保存・未較正時は恒等 `(0,0,0,0)`）、HDMI タッチ AF 冗長 `PID 0x408b` 除去＆`PID 0x4122` `13B->12B` 補正、ZV-E10 デュアルダイヤル `dial_config=3`＋P/A/S/M 対応、`ISO AUTO` 低速限界 `0x0164`、106 項目 5 テーブルメニュー＆180° 自撮り OSD XOR |
| **システム音声・録画開始/終了ビープ・多言語解除＆テーマ適用** | ✅ 実機検証済み | `GOT[fopen]` で `/usr/share/avsystemsound/*.bin` → `Dslr_Emnt_*.bin` マップ；**動画録画開始/停止ビープ音を補完**（ADF `0x0204` `slot=5/6` ゼロ音量フォールバック `0->3`＋`mpr::SetIssueEvent(0x1006/0x1007)` 非同期オーディオスレッド補完）；34 言語解除＋`cn_wIcon.ttf`；`apply_theme_overlay.py` 適用・`--revert` |
| **5GHz Wi-Fi・BLE・Creators' App＆USB MSC 駆動制御 / HDMI** | ✅ 実機検証済み | 2.4GHz 手動 AP 再オープン＆Wi-Fi Direct 検証済み。5GHz Wi-Fi NVRAM（`wifi_5ghz_unlock=0` ゼロフック）、NetService `0x013e8402`、欠落 ODL 仮想化、`0x02bb6244` 5s 非同期待機上限、`GetMacAddress` bool + 3 段 MAC フォールバック、Creators' App 維持（`usb_spoof_zv1m2`、`ble_spoof_u0`）、`G4BLE_SE_EVT/RSP`＆`bt_debug`、**Gen5 BLE GATT 注入（`8000CC00`/`8000EE00`）**、USB MSC `wait_conflict` 完了済判定＋**`/dev/mmca` `BLKGETSIZE64` 容量検証＆`libInfraMediaCommon.so` `mcmn_drv_open`/`close` 駆動ライフサイクル管理**、UVC/UAC＆Clean HDMI |
| **休止誤写防止・回転パススルー＆実バッテリー残量** | ✅ 実機検証済み | InfoLITHIUM 実残量 % 検証済み（有効値未取得時は純正バー表示へ安全フォールバック）。画面消灯 S1/S2 復帰誤写ガード、減光時 S1 即時復帰＆リリース整合、`CondVar::wait_timed` / VDF 自己修復、コールドブートホール基準較正＆マイク指向性固まり解消 |
| **動画録画・結合・ShotMark** | ✅ 実機検証済み | Gen 5 `0x02f9` Backup 分離、Gen 4 `0x18 B` `AudioInfo` + WP TOCTOU スナップショット、PrFILE2 `Fsys_Combine`/`FormatV2`/`Lock(fd)`、`mcmn_log_record_string` 境界保護＆EFCS 極性修正（`0x4099`） |
| **Cokee カスタムページ（12 項目）＆初回 OOBE** | ✅ 実機検証済み | `My Menu` 1 ページ目 `Tab[0]` タイトルを `Cokee` へ書換え **12** 項目をネイティブ統合（1 頁：`ISO AUTO` 低速限界 `0x0164`・`LIRO` `0x0116`・SD フィルタパック `0x0069`・フィルタスタイル `0x0201`・`YAP` 粒子・`Hi+` `0x0123`・フルスクリーンタッチ `0x0073`；2 頁：タッチ較正 `0x01d4`・`UI 60Hz` `0x0072`・LCD 色較正・色温度微調整・設定リセット）。`oobe_on_fresh_kv=1` で KV 未作成時に OOBE 表示 |
| **WBI ウォームブートイメージ生成** | ⏸️ 延期中 | 基盤機能の完全検証後に `nflasha5` `WBI1` 書込み検証を再開予定 |
| **カスタムスキン＆無ロックシャッター音 / FTP** | 🔭 長期目標 | UI スキンカスタマイズ、無ロック 2 スロットシャッター音（`adf=12/13`）、FTP 拡張を順次推進 |

---

## 世代間ランタイムブリッジアーキテクチャ

```mermaid
flowchart TB
    subgraph G5["Gen 5 ASTRA ユーザー空間（等長同一 Hash シンボル分離）"]
        AppFw["appFw.so (ZV-1M2 UI / シーケンスエンジン)"]
        LibMp5["libmp5.so / libOb5.so / libFsys5.so"]
    end

    subgraph Shim["世代間ブートローダー＆ランタイムシム (src/)"]
        Loader["appFwBoot_g4host.c\n16 MB 専用スタックコーディネータ · GOT/IPC ルーター"]
        Targets["target_qemu / target_real\nQEMU＆実機プラットフォームアダプタ"]
        CoreCfg["core_hook (W^X) / astra_config (astra.ini)"]
        Bridges["モジュール別プロトコルブリッジ\nipc / isp(+liro) / optics / input / ui60 / pwrsave / menu / net(+wireless) / extras(lang,batt,lcd_cal) / media(fsys,dmm,avbbc) / backup / usb"]
        ObjShim["libObjShim.S\n最小互換シンボルスタブ"]
    end

    subgraph G4["Gen 4 ネイティブホスト＆ハードウェア基盤 (ZV-E10)"]
        Host["im.elf (リレー起動) · libObj.so · libmpr.so"]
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

### 主要ソースモジュール（[src/](src/)）

| ファイル | 役割 |
| :--- | :--- |
| [src/appFwBoot_g4host.c](src/appFwBoot_g4host.c) | メインシムコーディネータ：**16 MB 専用スタックスレッド**生成、GOT/IPC フック統合、サブモジュール連携 |
| [src/g4host_target_qemu.h](src/g4host_target_qemu.h) / [src/g4host_target_real.h](src/g4host_target_real.h) | プラットフォームアダプタ：QEMU ソフトラスタライザ／UART 入力 と 実機 `g4_handoff_real_device` 表示・WDT・WBI・ログ回収 |
| [src/g4host_core_hook.h](src/g4host_core_hook.h) | 単一ページ W^X トランポリンプール、Thumb-2 命令/PC 相対検証器、`dl_iterate_phdr` ベースキャッシュ |
| [src/g4host_astra_config.h](src/g4host_astra_config.h) | `/ASTRA/astra.ini` **38** キー設定パーサ（`ui60_touch_opt`/`touch_fullscreen`/`wifi_5ghz_unlock`/`bt_debug`/`wake_orient_fix`/`yap_grain`/`battery_pct`/`lcd_cal_*`/`usb_spoof_zv1m2`/`ble_spoof_u0` 等）、`ASTRA_SAFE`/`ASTRA_RESET` 退避ゲート＆ログ出力 |
| [src/g4host_bridge_ipc.h](src/g4host_bridge_ipc.h) | `CamUserIf` / `ADF` 書き換え＆ゲート：`0x4074`（`fixed[0x0d4]` モード固定）、`0x4099`/`0x4105`/`0x40e3` EFCS 真理値表、`0x4044`/`0x4049`、`0x401b`、`0x412e`、`0x408b`/`0x4122` HDMI スポット AF、`0x2040`/`0x204e`/`0x2053`、AF・録画ビープ判定 |
| [src/g4host_bridge_isp.h](src/g4host_bridge_isp.h) / [src/g4host_bridge_isp_liro.h](src/g4host_bridge_isp_liro.h) / [src/g4host_bridge_isp_liro_packs.h](src/g4host_bridge_isp_liro_packs.h) | ISP・カラー変換、ADF 録画ビープ音量フォールバック（`0x0204`）＆再生追跡（`0x0203`）、4 パイプライン Gen 4 LIRO 注入（`FL2`/`FL3`）、**PrFILE2 `A:/` 12 フォルダ直読**＆複数パック切替、BW 行列同期、128 フレーム復旧、YAP 5 段階粒子＆`0x4066` PP フォールバック |
| [src/g4host_bridge_optics.h](src/g4host_bridge_optics.h) | VDF、E マウントシャッター/レンズロック解除（PRM `0x0bd`/`0x235`）、ZV-E1 デュアルダイヤル/マイダイヤル再配置＆`libMWF.so` シャドウ継承ブリッジ |
| [src/g4host_bridge_input.h](src/g4host_bridge_input.h) & [src/g4host_bridge_ui60.h](src/g4host_bridge_ui60.h) | Vlog キー＆W/T ズーム、ZV-E10 `WHEEL2`/`WHEEL3` デュアルダイヤル整合＆P/A/S/M 対応、180° 自撮り OSD/TP XOR、`SetResourceTpMode(0)` フルスクリーンタッチ＋**4 点タッチ較正（`DG7-TP`）**、60Hz UI PLL＆ワンタップ操作、PCM 境界保護＆100 フレーム正常リセット |
| [src/g4host_bridge_pwrsave.h](src/g4host_bridge_pwrsave.h) | `CondVar::wait_timed`＆VDF ポート自己修復、画面消灯 S1/S2 誤写防止、`0x13000001` 純正パススルー復帰（重複回転回避）、SDF `0x0056000f` 緑縁・`ReceiveASync(Ex)` 修正＆マイク指向性固まり解消 |
| [src/g4host_bridge_menu.h](src/g4host_bridge_menu.h) | `Tab[0]` `Cokee` **12** 項目ネイティブ統合（`ISO AUTO` 低速限界 `0x0164`・`LIRO` `0x0116`・SD フィルタパック `0x0069`・フィルタスタイル `0x0201`・`YAP` 粒子・`Hi+` `0x0123`・フルスクリーンタッチ `0x0073`・タッチ較正 `0x01d4`・`UI 60Hz` `0x0072`・LCD 較正/色温度・リセット）、ISO/ISO 範囲マスク解除、106 項目 5 テーブルハードウェアメニュー＆ピクセルマッピングクラッシュ保護 |
| [src/g4host_bridge_net.h](src/g4host_bridge_net.h) / [src/g4host_bridge_wireless.h](src/g4host_bridge_wireless.h) | 5GHz Wi-Fi NVRAM オーバーレイ、NetService `0x013e8402`（`cmd=0x25` バイパス＆`0x013e0002` 切り詰め AP KV 保護）、欠落 ODL（`0x02d9` 含む）仮想化、`0x02bb6244` 5s 非同期待機上限、BLE `0x01a00581` 許可、`GetMacAddress` bool + 3 段 MAC 取得＆Creators' App 維持 |
| [src/g4host_bridge_extras.h](src/g4host_bridge_extras.h)（[lang](src/g4host_bridge_lang.h)、[batt](src/g4host_bridge_batt.h)、[lcd_cal](src/g4host_bridge_lcd_cal.h)） | 拡張集約モジュール：34 言語解除（`cn_wIcon.ttf` リンク）、実バッテリー %（`0x01bb794c`）、VPH 背面 LCD 色較正（`/dev/mem`） |
| [src/g4host_bridge_media.h](src/g4host_bridge_media.h) | メディア管理、`AudioInfo` ストライド/WP スナップショット、`0x1006/0x1007` 録画イベント通知＆ShotMark フック。[fsys](src/g4host_bridge_fsys.h)（`mcmn_log_record_string` 保護、`Fsys_FormatV2`/`Combine`/`Lock`、マウント前 MSC 解放）、[dmm](src/g4host_bridge_dmm.h)（`0x64d -> 0x389(4)+0x50b3f(1)` 再生スワイプデュアルプール）、[avbbc](src/g4host_bridge_avbbc.h) |
| [src/g4host_bridge_backup.h](src/g4host_bridge_backup.h) | Gen 5 `0x02cf`/`0x02f9` 隔離 KV（`GBK5` + CRC32 + 500ms デバウンス、OOBE 判定、Cokee 既定値＆5GHz NVRAM 仮想読込オーバーレイ） |
| [src/g4host_bridge_usb.h](src/g4host_bridge_usb.h) | USB MSC（`wait_conflict` 完了済フィルタ＋**`/dev/mmca` `BLKGETSIZE64` 容量検証＆`mcmn_drv_open`/`close` 駆動制御**）/ PTP（`usb_spoof_zv1m2`）/ UVC ストリーミング、BLE `U0` 偽装、`bt_debug`、`G4BLE_SE_EVT/RSP` 追跡＆Gen5 `8000CC00`/`8000EE00` GATT 注入、コールドブートホール基準較正＆Micro-HDMI 同期 |
| [src/libObjShim.S](src/libObjShim.S) | Gen 5 依存の最小 ELF 互換スタブライブラリ |
| [src/test_bridge_media.c](src/test_bridge_media.c) | ソニー独自バイナリ不要のホスト C 単体テスト（**82** 項目：IPC・EFCS・SDF・再生デュアルプール DMM・LIRO/YAP・PrFILE2 `A:/` 12 フォルダ複数パック・フルスクリーンタッチ＆4 点較正・USB MSC `/dev/mmca` 駆動・録画ビープ・LCD 較正・5GHz KV・MAC・BLE/GATT・デュアルダイヤル・音声・復帰ガード・メニュー・OOBE 等を検証） |

---

## リポジトリ構成

```text
ZVE10-AppFw/
├── src/                      # C/ASM ランタイムシム、プロトコルブリッジヘッダ、ホスト単体テスト
├── tools/
│   ├── build/                # 入力準備、同一 Hash シンボル改名、パッチ、`cn_wIcon.ttf` 合成、テーマ重ね合わせ、300 MB ext2 検証
│   ├── diag/                 # 実機 `boot.log` 自動診断（`analyze_boot_log.py`）＆ARM/Thumb-2 逆アセンブル解析プローブ（`re_probe.py`）
│   ├── qemu/                 # QEMU (-M zve10) initramfs 生成、ソフトラスタライザ＆Web タッチコンソール
│   ├── flash/                # camtool (Jiritsu/MSC)、toolkit_fastboot、WBI1 保護差分フラッシュ＆復旧ツール
│   ├── flasher_rs/           # Astra Flasher ネイティブデスクトップ版（Rust 単一 EXE：3 経路書き込み・WSL 不要ビルド・WBI1 操作・ログ ZIP）
│   └── flasher/              # Astra Flasher クロスプラットフォーム Web UI（Python 版）
├── tests/                    # Python 回帰・設定キー スモークチェック・ビルド/フラッシュ単体テスト
├── manifests/                # prod_image_manifest.json、rename_plan.json 等の確定マニフェスト
├── docs/                     # アーキテクチャ図、設計公理、抽出・QEMU・実機書き込みガイド
│   └── assets/               # 実機スクリーンショット、QEMU 録画、スポンサー QR コード
├── .agents/skills/           # 標準化 AI エージェントスキル 4 種（概要・QEMU・移植・逆向手法）
├── LICENSE                   # GNU General Public License v3.0
├── CITATION.cff              # 引用・帰属メタデータ
└── THIRD_PARTY_NOTICES.md    # サードパーティ OSS および非ソニー製補助バイナリ表記
```

---

## 前提依存と上流クレジット

| リソース / コンポーネント | 上流ソース | ローカル規約 / 用途 |
| :--- | :--- | :--- |
| **ZV-E10 2.03 公式ファームウェア** | [Sony 公式ダウンロード](https://www.sony.com/electronics/support/e-mount-body-zv-e-series/zv-e10/downloads) | 各自で `Update_ZVE10V203.dmg` または実機ダンプから `nflasha15.bin` を用意 |
| **Sony Linux カーネルソース** | [linux-kernel.tar.gz](https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz) | `work/linux-kernel.tar.gz`（QEMU 用カーネルビルド） |
| **QEMU 11.1.2 & ツールチェーン** | [qemu-11.1.2.tar.xz](https://download.qemu.org/qemu-11.1.2.tar.xz) / [Bootlin armv7-eabihf 2020.08-1](https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2) | `-M zve10` エミュレーション環境構築用 |
| **ホストツールチェーン** | [`uv`](https://docs.astral.sh/uv/)（`ziglang`、`pyelftools`、`pyusb` 等を自動取得） | ホスト側 `uv` + WSL2 / Linux（`e2fsck`/`debugfs`/QEMU 用） |
| **ベース移植上流リポジトリ** | [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | 本プロジェクトが継承するオリジナルの GPLv3 上流基盤 |
| **USB / Camtool スイート** | [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | Jiritsu/MSC オンラインデバッグ＆パッチ注入（`tools/flash/camtool/` に同梱） |
| **RAM-Live・低層逆解析研究** | [hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10) | MIT License。LIRO 行列同期・YAP 粒子、60Hz UI/ワンタップ、デュアルダイヤル、5GHz Wi-Fi/BLE/ODL、復帰/向き修正、SDF/CondVar 自己修復、LCD 較正、実残量、多言語解除、`re_probe.py`＆`cn_wIcon.ttf` 合成を移植参考 |
| **ISO AUTO 低速限界＆`ZVLOOK01` 参考** | [dino2048/ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods) | `ISO AUTO` 低速限界シャッター速度（`0x0164`）機構の参考（`zve-10` 経由）＆`ZVLOOK01`（v1/v2）フィルタパック形式互換 |
| **Fastboot 書き込みアーキテクチャ** | [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | `stage1.bin` + `stage2-flash.bin` 1 MiB Sparse 書き込み・Darwin `0x16` キープアライブ（`tools/flash/toolkit_fastboot/`） |
| **QEMU / 解析 / LUT 研究** | [chocotan/zve10-qemu](https://github.com/chocotan/zve10-qemu) · [chocotan/a7c2-qemu](https://github.com/chocotan/a7c2-qemu) · [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)<br>[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) · [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | `-M zve10` マシンモデル、ファーム展開、カスタム LUT・クリエイティブルック研究 |

---

## 🤖 AI エージェント向け自律ビルド・パッケージング・デプロイ手順（For AI Agents）

> [!IMPORTANT]
> **外部 AI コーディングエージェント（Claude Code / Codex / Cursor / Gemini CLI 等）向け仕様**。
> バージョン選定・ビルド・検証・実機書き込みでは本セクションの判断基準と Stage 0–6 ゲートを厳守し、ベースライン推測や無断書き込みを禁止します。

### 1. 絶対遵守ガードレール

1. **先に Skill を読む**: [`.agents/skills/zve10-astra-overview/SKILL.md`](.agents/skills/zve10-astra-overview/SKILL.md) および作業に応じた [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md) / [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md) を参照する。
2. **パーティション・NVRAM 保護**: `nflasha3` / `nflasha7` / **`nflasha5` `0x2C000` (`WBI1`)** の変更は厳禁（書込対象は `nflasha15` `314,572,800 B` のみ）。C/H コードで `/setting/BACKUP.BIN` を読み書き・削除しないこと（Gen 5 設定は `/setting/astra/g5_backup.kv` に隔離）。
3. **ELF ABI & シンボル分離ゲート**:
   - `src/` で `__thread` / `_Thread_local` 使用禁止（`PT_TLS` / `__tls_get_addr` / `R_ARM_TLS_DTPMOD32` が入り起動不能になるため `build_appfwboot.py` がビルド時強制検査）。
   - `libOb5.so` の同一 Hash 改名シンボルに `dlsym(RTLD_DEFAULT, ...)` を使わない（`manifests/rename_plan.json` を確認し `libOb5.so` ハンドルから解決）。
   - `e_flags=0x05000002`、`<= GLIBC_2.4` を維持する（`appFwBoot_g4host.c` はモジュール分割を推奨するが 5,500 行の厳格な上限は設けない）。
4. **Git 非汚染・書込許可**: `firmware/`、`build_out/`、`release_builds/` 等をステージしない。実機 `--flash` 前には純正 `nflasha15.bin` + `nflasha5.bin` バックアップ存在確認とユーザー承認を必須とする。

### 2. ブランチ・ファームウェア・ターゲット選択基準

```text
dev（開発中） ─(単体テスト+ELFゲート合格)─▶ testing（実機検証待ち） ─(実機合格)─▶ main（検証済み安定版 + Tag）
```

| 選択対象 | 基準 | 判定仕様 / 備考 |
| :--- | :--- | :--- |
| **Git ブランチ** | **`main`**：検証済み安定ベースライン<br>**`testing`**：実機検証待ち候補ブランチ<br>**`dev`**：日常開発（再生スワイプデュアルプール修正、`SetResourceTpMode(0)` フルスクリーンタッチ、Cokee **12** 項目＋4 点タッチ較正、USB MSC `/dev/mmca` 駆動制御、録画ビープ、PrFILE2 `A:/` 12 フォルダスキャン＆**82** 項目テスト収録） | 安定版ビルドは既定で `main`、検証用は `testing`、開発作業は `dev` |
| **Gen 4 `/usr` (`nflasha15.bin`)** | **ZV-E10 Ver 2.03**、`314,572,800 B`（SHA-256 `cb15bc410800add6ad605a3433773c7a287703140c85b1b2939192976240bc60`） | 内部 `/lib/libObj.so` SHA-256 は `bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea` |
| **`libIMDB.so` (`--variant`)** | `dump`：`37,044 B`（実機抽出）；`fw`：`37,204 B`（公式 DMG 抽出） | 既定は `manifests/prod_image_manifest.json` 準拠の `--variant dump` |
| **Gen 5 ソース (`--gen5-root`)** | **ZV-1M2** 展開ルート | `appFw.so` `64,273,528 B`、`libOb5.so` `3,931,624 B`、`libmp5.so` `3,038,540 B`、`AdjChkConfig.so` `82,440 B`、`/share/app/` `232` ファイル |
| **`build_appfwboot.py`** | 本番実機：**`--target real --no-ipc-probe`** | 解析用 `--target real` / サンドボックス `--target sandbox` / QEMU `--target qemu` / 全体検証 `--target all` |

### 3. Stage 0 -> Stage 6 確定パイプライン

```powershell
# Stage 0 & 1: 環境確認・コンパイルゲート・ホストテスト (独自バイナリ不要)
git status --short
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target all
uv run --with pytest pytest tests -q
wsl -e bash -c "cd \"$(wsl wslpath -a '$PWD')\" && gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media"

# Stage 2 & 3: 入力抽出・ホストパッチ・シンボル分離
uv run python tools/build/prepare_inputs.py --gen4-image firmware/backup/nflasha15.bin --gen5-root <展開済み_ZV1M2_ルートディレクトリ>
uv run python tools/build/patch_im_elf.py
uv run python tools/build/patch_mwf_shadow.py
uv run python tools/build/generate_hybrid_imdb.py --variant dump
uv run python tools/build/p2_patch_soname.py
uv run python tools/build/batch_rename_g5.py
uv run --with ziglang python tools/build/build_libobjshim.py
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe

# Stage 4: 300 MB ext2 イメージ構築＆厳格オフライン監査 (失敗時は即停止)
uv run --with pyelftools python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
uv run --with pyelftools python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin

# Stage 6: 保護カウンタ初期化・予行演習・承認済み差分フラッシュ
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

## 🧑‍💻 開発者向け詳細ガイド（準備〜実機デプロイ・復旧）

1. **環境＆リポジトリ取得**：Windows + WSL2（`e2fsck`/`debugfs`）または Linux に [`uv`](https://docs.astral.sh/uv/) を導入。Fastboot（`18D1:4EE0`）書込時は [Zadig](https://zadig.akeo.ie/) で `libusbK` / `WinUSB` を適用します。安定版は **`main`**、検証候補は **`testing`**、開発は **`dev`** を利用：
   ```powershell
   git clone -b main https://github.com/CokeeNetworks/ZVE10-AppFw.git
   cd ZVE10-AppFw
   ```
2. **バージョン選定**：カメラは **ZV-E10 2.03**（`nflasha15.bin` + `nflasha5.bin` を `firmware/backup/` へ退避）、Gen 5 は **ZV-1M2** 展開ルートを指定。通常ビルドは `--target real --no-ipc-probe`、`libIMDB` は実機ダンプ版なら `--variant dump`（公式アップデータ抽出なら `--variant fw`）。
3. **ビルド＆検証**：上記 Stage 1–4 を実行。QEMU Web UI（[docs/qemu-prerequisites.md](docs/qemu-prerequisites.md)）は `--target qemu` ビルド後、`wsl -e bash tools/qemu/prepare_astra_qemu.sh` と `.\tools\qemu\start-astra-web.ps1 -Port 8765 -OpenBrowser` で起動できます。
4. **実機デプロイ（2 通り）**：
   - **方法 A（導入済み環境の高速更新）**：`build_out/appFwBoot_real.so` を `appFwBoot.so` にリネームしてカメラ側 `/usr/lib/appFwBoot.so`（必要に応じて `/tool/LeakTracer.so` も）へ上書き再起動。
   - **方法 B（初回導入 / 全イメージ差分更新）**：`cam.py` で `fail_v2` リセット後、Pico 経由で `stage1.bin` を注入し、`probe_state.py` → `check_image.py` → `--dry-run` → `flash_robust.py --flash` を実行（詳細：[docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md)）。
5. **SD 熱設定と復旧**：`/ASTRA/logs/version.txt` と全 **38** キー `/ASTRA/astra.ini`（`touch_fullscreen`・`bt_debug` 含む、`/ASTRA_SAFE` でセーフモード、`/ASTRA_RESET` で設定初期化、KV なし OOBE が進まない場合は `oobe_on_fresh_kv=0`）を確認。`MENU -> マイメニュー` 1 ページ目が `Cokee`（**12** 項目、`ISO AUTO` 低速限界 `0x0164`・SD フィルタパック `0x0069`・フィルタスタイル `0x0201`・フルスクリーンタッチ `0x0073`・4 点タッチ較正 `0x01d4` 含む）となります。赤 LED 不点灯時は Fastboot で `restore_wbi_auto.py`、起動停止時は `extract_fat_logs.py --partitions all` + `analyze_boot_log.py`、純正復旧は `restore_factory_pure.py --fresh` を実行。

---

## ドキュメント＆AI エージェントスキル

### 技術ガイド（[docs/](docs/) · 主に簡体字中国語で記述）

- [docs/architecture.md](docs/architecture.md) —— 4 枚の Mermaid アーキテクチャ図・起動シーケンス・ファイル対応表
- [docs/methodology.md](docs/methodology.md) —— 世代間移植の 4 大設計公理およびリバースエンジニアリング手法
- [docs/firmware-extraction.md](docs/firmware-extraction.md) —— 公式ファーム展開・実機ダンプ・ベースラインハッシュ検証
- [docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) —— QEMU `-M zve10`・カーネル・`initramfs-ui` 構築手順
- [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md) —— Pico UART 注入・USB サンドボックス検証・差分フラッシュ・文鎮復旧手順
- [docs/OPERATIONS_RUNBOOK.md](docs/OPERATIONS_RUNBOOK.md) —— 実機開発コマンド早見表＆トラブルシューティング

### 内蔵プロジェクトスキル（[`.agents/skills/`](.agents/skills/zve10-astra-overview/SKILL.md)）

- [`zve10-astra-overview`](.agents/skills/zve10-astra-overview/SKILL.md) —— リポジトリ全体構成とタスクルーティング
- [`zve10-astra-qemu`](.agents/skills/zve10-astra-qemu/SKILL.md) —— QEMU ビルド・ソフトラスタライザ・Web タッチコンソールデバッグ
- [`zve10-astra-porting`](.agents/skills/zve10-astra-porting/SKILL.md) —— USB サンドボックス確認・イメージ生成・差分フラッシュ・復旧
- [`zve10-astra-methodology`](.agents/skills/zve10-astra-methodology/SKILL.md) —— シンボル分離・スタックフレーム解析・クラッシュ切り分け手法

---

## コントリビューション

ソニーカメラの解析、組込み ARM Linux、ドライバブリッジ開発に取り組む開発者の参加を歓迎します：

- **バグ報告・課題管理**：[GitHub Issues](https://github.com/CokeeNetworks/ZVE10-AppFw/issues)（実機シリアル／起動ログおよび再現手順を可能な限り添付してください）
- **コード・ドキュメント提出**：[GitHub Pull Requests](https://github.com/CokeeNetworks/ZVE10-AppFw/pulls)

**PR 提出前の確認事項**：
1. ソニー独自のバイナリ、パーティションダンプ、暗号鍵などを絶対に含めないこと；
2. `src/` 配下のブリッジ変更には [src/test_bridge_media.c](src/test_bridge_media.c) のホスト単体テスト（`-Wall -Wextra -Werror`）を通過させること；
3. NVRAM（`BACKUP.BIN`）や DMM プールに触れる変更は十分に分離・検証し、静止画撮影や再生を破壊しないこと。

---

## スポンサー

本プロジェクトがソニー製カメラのファームウェア解析や世代間移植研究の一助となりましたら、実機検証コスト・機材維持・**AI 解析コスト**の支援として、メンテナンスチーム（**h** および **Cokee**）への WeChat 賛賞コードによるサポートをご検討ください：

| h へのサポート | Cokee へのサポート |
| :---: | :---: |
| <img src="docs/assets/sponsor-h.jpg" width="220" alt="h へのサポート"> | <img src="docs/assets/sponsor-cokee.jpg" width="220" alt="Cokee へのサポート"> |

---

## 謝辞・参照プロジェクト（Acknowledgements & References）

本プロジェクトおよび **Astra Flasher** は、以下のオープンソースプロジェクトとリバースエンジニアリング研究の成果に基づいています：

- **[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public)**（GPLv3）：オリジナルの世代間ブート／シム設計・シンボル分離・安全ガードレール基盤。
- **[dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit)**（MIT）：BootROM Fastboot `stage1.bin` / `stage2-flash.bin`、Pico シリアル注入プロトコル、Windows 長さ指定 Senser フレーミング（32 KiB 停止問題の修正）、ZV-E10 2.03 Jiritsu `GET_FILE` / `MOUNT` / 440 B 一時ローダー（`launch.S` / `launch.so`）およびワークスペース安全な初期化プロトコル。
- **[nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool)**：ZV-E10 USB サービスモード（Senser / Jiritsu）のプロトコル解析、macOS ハンドシェイク手順、Windows ドライバ／USB 診断の参照。
- **[ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE)**（MIT）：Sony Senser USB 認証・通信プロトコル基盤。
- **[hgong0505-cpu/zve-10](https://github.com/hgong0505-cpu/zve-10)**（MIT）・**[dino2048/ZV-E10-Mods](https://github.com/dino2048/ZV-E10-Mods)**：メニュー・光学・無線・フィルターパック解析研究。
- **[pbatard/libwdi (Zadig)](https://github.com/pbatard/libwdi)**（GPLv3、[zadig.akeo.ie](https://zadig.akeo.ie/)）：Astra Flasher の Windows WinUSB ドライバ簡易ダウンロード／導入アシスタントから起動する公式オープンソースツール。

詳細なライセンス表記は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) を参照してください。

---

## ライセンスと帰属（License）

本リポジトリに含まれるすべてのソースコード、ビルドスクリプト、およびオリジナルドキュメントは **[GNU General Public License v3.0 (GPLv3)](LICENSE)** の下で公開されています。改変・二次配布・派生開発を行う場合は、上流リポジトリ（[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) および [CITATION.cff](CITATION.cff)）の著作権・出典表記を保持した上で、同一の GPLv3 ライセンスにてソースコードを開示してください。サードパーティ製コンポーネントの権利表記は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) に記載しています。
