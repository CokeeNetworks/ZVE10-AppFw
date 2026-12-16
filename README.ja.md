# ZVE10-AppFw

**Sony ZV-E10 (Gen 4) × Gen 5 ASTRA オープンファームウェア拡張プロジェクト**

[简体中文](README.md) | [English](README.en.md) | [繁體中文](README.zh-TW.md) | **日本語**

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
>    - **クリエイティブルック（`FL`、`VV2`、`IN`、`SH` 等）**：デフォルト有効の **`creative_look_pp=1`** により Gen 4 ハードウェア Picture Profile（`PID 0x4066` 54B）へ自動合成されます。Gen 5 純正 ISP ルックアップテーブル自体は未接続です（LUT ベース実装は [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) を参照）。
>    - **カスタム User LUT**：[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) のパイプラインを用いた学習・生成が必要です。
> 4. **書き込み前の必須バックアップ**：実機への書き込み操作前には必ず純正 `nflasha15.bin`（`/usr`）および `nflasha5.bin`（`WBI1`）の完全バックアップを取得し、`0x2C000` セクタ保護ルールを厳守してください。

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
| **連写 `Hi` クラッシュ修正 & `Hi+` (11fps)** | ✅ 修正済み / 検証待ち | `PID 0x401b` の積層 CMOS 用 `cap_mode=0x21` を `0x01` へ書き換えて 2 枚後のハードリセットを解消。`cont_hi_plus=1` でメニュー `Hi` を ZV-E10 `Hi+` (11fps) 化可能 |
| **静止画再生プレビュー** | ✅ 実機検証済み | 6000×4000 デコード動作。サムネイルスワイプ用 DMM プール再マップは再生安定性保護のため別ブランチへ分離 |
| **Gen 5 `0x02cf` 隔離設定永続化** | ✅ 統合済み | `/setting/astra/g5_backup.kv` へ `GBK5` + CRC32 + 500ms 非同期デバウンス保存（**純正 `BACKUP.BIN` には一切触れない設計**） |
| **SD カード熱設定（`astra.ini`）＆自動ログ出力** | ✅ 統合済み | `/ASTRA/astra.ini` で 26 個の実行時キー（EFCS・電子後幕静音 `silent_shutter`・`cont_hi_plus`・フリッカーレス `0x4116`・初回 KV なし OOBE `oobe_on_fresh_kv` 等）を同期し `/ASTRA/logs/` へ自動書き出し |
| **Creative Look PP 合成 / 物理キー / 自撮り / E マウント** | ✅ 統合済み | `FL`/`VV2`/`IN`/`SH` → `0x4066` 54B PP 合成、天面 Still/Movie/S&Q ＆ W/T ズーム、180° 自撮り OSD XOR、E マウント/レンズ補正自動（`0x40a1..a3`） |
| **システム電子音 / シャッター音 & テーマ重ね合わせ** | ✅ 統合済み | `GOT[fopen]` で `/usr/share/avsystemsound/*.bin` → `Dslr_Emnt_*.bin` にマップ。`apply_theme_overlay.py` で無損失適用・`--revert` 復元 |
| **カメラ内フォーマット & USB UVC / HDMI / IEM 抑制** | ✅ 統合済み | `Fsys_FormatV2` 安全ブリッジ、USB UVC/UAC ストリーミング、Micro-HDMI 同期・Clean HDMI（`hdmi_clean_output`）、IEM ポップアップ抑制（`hide_iem_nag`） |
| **動画録画＆結合出力（`C*.MP4`）** | ✅ 実機検証済み | Gen 5 `0x02f9` Backup サブシステム分離、Gen 4 `0x18 B` `AudioInfo` ストライド適合（`err=0xb` 解消）、PrFILE2 `pf2_combine` による `Fsys_Combine` 結合実装で録画・保存完了（`f9b76a5`） |
| **WBI ウォームブートイメージ生成** | ⏸️ 延期中 | 動画録画の完結後に `nflasha5` `WBI1` 書込み検証を再開予定 |
| **カスタムスキン / 色彩ワークフロー / 5GHz Wi-Fi & FTP** | 🔭 長期目標 | 録画・再生・設定永続化・電源断の基盤完成後に順次展開予定 |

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
        Bridges["モジュール別プロトコルブリッジ\nipc / isp / optics / input / media(fsys,dmm,avbbc) / backup / usb"]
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
| [src/appFwBoot_g4host.c](src/appFwBoot_g4host.c) | メインシムコーディネータ（<5,500 行）：**16 MB 専用スタックスレッド**生成、GOT/IPC フック統合、サブモジュール連携 |
| [src/g4host_target_qemu.h](src/g4host_target_qemu.h) / [src/g4host_target_real.h](src/g4host_target_real.h) | プラットフォームアダプタ：QEMU ソフトラスタライザ／UART 入力 と 実機 `g4_handoff_real_device` 表示・WDT・WBI・ログ回収 |
| [src/g4host_core_hook.h](src/g4host_core_hook.h) | 単一ページ W^X トランポリンプール、Thumb-2 命令/PC 相対検証器、`dl_iterate_phdr` ベースキャッシュ |
| [src/g4host_astra_config.h](src/g4host_astra_config.h) | `/ASTRA/astra.ini` 26 キー設定パーサ（`efcs`/`silent_shutter`/`cont_hi_plus`/`oobe_on_fresh_kv` 等）、SD 同期＆自動ログ出力 |
| [src/g4host_bridge_ipc.h](src/g4host_bridge_ipc.h) | `CamUserIf` 書き換え：`0x4074`、`0x4049`（レンズなしロック解除）、`0x401b`/`0x400e`（連写 `Hi` 修正＆`Hi+`）、`0x1006`、`0x2040`、`0x204e` |
| [src/g4host_bridge_isp.h](src/g4host_bridge_isp.h) | ISP・カラーモード変換、Creative Look（`FL`/`VV2`/`IN`/`SH`）→ `0x4066` 54B PP 合成、強制静止画起動パッチ |
| [src/g4host_bridge_optics.h](src/g4host_bridge_optics.h) | VDF、E マウントシャッター/レンズロック解除（PRM `0x0bd`/`0x235`）、`libMWF.so` シャドウ継承ブリッジ |
| [src/g4host_bridge_input.h](src/g4host_bridge_input.h) | 天面 Still/Movie/S&Q キー＆W/T ズーム、180° 自撮り OSD XOR、タッチ連動、`osal_msg_size`・100 フレーム正常リセット（`sched` 統合） |
| [src/g4host_bridge_media.h](src/g4host_bridge_media.h) | メディア管理ディスパッチャ＆`mpr` ロック追跡。[fsys](src/g4host_bridge_fsys.h)（`Fsys_FormatV2`）、[dmm](src/g4host_bridge_dmm.h)、[avbbc](src/g4host_bridge_avbbc.h) へ分割 |
| [src/g4host_bridge_backup.h](src/g4host_bridge_backup.h) | Gen 5 `0x02cf` 隔離 KV ストア（`GBK5` + CRC32 + 500ms 非同期デバウンス保存、ヒストグラム/Clean HDMI/IEM 既定値） |
| [src/g4host_bridge_usb.h](src/g4host_bridge_usb.h) | USB MSC / PTP / UVC ストリーミングブリッジ、ConflictLock 待機、キーキャッシュ＆Micro-HDMI 同期 |
| [src/libObjShim.S](src/libObjShim.S) | Gen 5 依存の最小 ELF 互換スタブライブラリ |
| [src/test_bridge_media.c](src/test_bridge_media.c) | ソニー独自バイナリ不要のホスト C 単体テスト（51 項目：IPC・設定・DMM・KV・音声パス・連写修正等を検証） |

---

## リポジトリ構成

```text
ZVE10-AppFw/
├── src/                      # C/ASM ランタイムシム、プロトコルブリッジヘッダ、ホスト単体テスト
├── tools/
│   ├── build/                # 入力準備、同一 Hash シンボル改名、パッチ、テーマ重ね合わせ、300 MB ext2 検証
│   ├── diag/                 # 実機 boot.log 自動診断・異常解析スクリプト
│   ├── qemu/                 # QEMU (-M zve10) initramfs 生成、ソフトラスタライザ＆Web タッチコンソール
│   └── flash/                # camtool (Jiritsu/MSC)、toolkit_fastboot、WBI1 保護差分フラッシュ＆復旧ツール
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

## クイックスタート（開発者ワークフロー）

### 前提依存と上流クレジット

| リソース / コンポーネント | 上流ソース | ローカル規約 / 用途 |
| :--- | :--- | :--- |
| **ZV-E10 2.03 公式ファームウェア** | [Sony 公式ダウンロード](https://www.sony.com/electronics/support/e-mount-body-zv-e-series/zv-e10/downloads) | 各自で `Update_ZVE10V203.dmg` を用意し `nflasha15.bin` を抽出 |
| **Sony Linux カーネルソース** | [linux-kernel.tar.gz](https://prodgpl.blob.core.windows.net/download/DI/ZV-E10_Ver.2.02/linux-kernel.tar.gz) | `work/linux-kernel.tar.gz`（QEMU 用カーネルビルド） |
| **QEMU 11.1.2 & ツールチェーン** | [qemu-11.1.2.tar.xz](https://download.qemu.org/qemu-11.1.2.tar.xz) / [Bootlin armv7-eabihf 2020.08-1](https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--glibc--stable-2020.08-1.tar.bz2) | `-M zve10` エミュレーション環境構築用 |
| **ホストツールチェーン** | [`uv`](https://docs.astral.sh/uv/)（`ziglang`、`pyelftools`、`pyusb` 等を自動取得） | ホスト側 `uv` + WSL2（`e2fsck`/`debugfs`/QEMU 用） |
| **ベース移植上流リポジトリ** | [nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) | 本プロジェクトが継承するオリジナルの GPLv3 上流基盤 |
| **USB / Camtool スイート** | [nolan2628/Sony-ZVE-10-Camtool](https://github.com/nolan2628/Sony-ZVE-10-Camtool) | Jiritsu/MSC オンラインデバッグ＆パッチ注入（`tools/flash/camtool/` に同梱） |
| **Fastboot 書き込みアーキテクチャ** | [dino2048/zv-e10-toolkit](https://github.com/dino2048/zv-e10-toolkit) | `stage1.bin` + `stage2-flash.bin` 1 MiB Sparse 書き込み・Darwin `0x16` キープアライブ（`tools/flash/toolkit_fastboot/`） |
| **QEMU / 解析 / LUT 研究** | [chocotan/zve10-qemu](https://github.com/chocotan/zve10-qemu) · [chocotan/a7c2-qemu](https://github.com/chocotan/a7c2-qemu) · [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE)<br>[Erlla/sony-a7m4-custom-firmware](https://github.com/Erlla/sony-a7m4-custom-firmware) · [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | `-M zve10` マシンモデル、ファーム展開、カスタム LUT・クリエイティブルック研究 |

### Step 1：ベースラインファームウェア入力の準備

[docs/firmware-extraction.md](docs/firmware-extraction.md) に従いローカル `firmware/` 配下へファイルを配置して実行します：

```powershell
uv run python tools/build/prepare_inputs.py `
  --gen4-image firmware/backup/nflasha15.bin `
  --gen5-root <展開済み_ZV1M2_ルートディレクトリ>
```

### Step 2：ライブラリ前処理とシムのクロスコンパイル

```powershell
# 1. Gen 4 ホスト前処理 (im.elf リレー起動 + libMWF シャドウ継承 + libIMDB トリム; libObj.so は純正維持)
uv run python tools/build/patch_im_elf.py
uv run python tools/build/patch_mwf_shadow.py
uv run python tools/build/generate_hybrid_imdb.py --variant dump

# 2. Gen 5 SONAME 書き換え＆等長同一 Hash シンボル分離
uv run python tools/build/p2_patch_soname.py
uv run python tools/build/batch_rename_g5.py

# 3. スタブ＆世代間ブートローダーシムのクロスビルド (e_flags=0x05000002, GLIBC<=2.4)
uv run --with ziglang python tools/build/build_libobjshim.py
uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target all
# 実機リリース時は IPC probe ログ負荷を抑えるため以下を推奨：
# uv run --with ziglang --with pyelftools python tools/build/build_appfwboot.py --target real --no-ipc-probe
```

### Step 3A：ホスト単体テストの実行（独自バイナリ不要）

ソニー独自バイナリなしで 47 項目の C 単体テストおよび Python スモーク回帰テストを実行できます：

```bash
gcc -std=gnu99 -Wall -Wextra -Werror -O2 -I src src/test_bridge_media.c -o /tmp/test_bridge_media -pthread && /tmp/test_bridge_media
uv run --with pytest pytest tests -q
```

### Step 3B：QEMU (`-M zve10`) Web UI でのメニュー・タッチ検証

[docs/qemu-prerequisites.md](docs/qemu-prerequisites.md) に従い環境（デフォルト `~/zve10-qemu/work`、`ZVE10_QEMU_WORK` で変更可）を構築後：

```powershell
wsl -e bash tools/qemu/prepare_astra_qemu.sh
.\tools\qemu\start-astra-web.ps1 -Port 8765 -OpenBrowser
```

### Step 3C：実機イメージの生成と安全な差分書き込み（開発者限定）

実行前に必ず [docs/hardware-flashing-and-recovery.md](docs/hardware-flashing-and-recovery.md) を熟読してください：

```powershell
# 1. 300 MB ext2 本番イメージの生成と整合性チェック
uv run python tools/build/build_prod_image.py --output build_out/nflasha15_astra_prod.bin
uv run python tools/build/verify_prod_image.py --image build_out/nflasha15_astra_prod.bin

# 2. フィンガープリント確認 + 0x2C000 (WBI1) 保護付き差分フラッシュ
uv run python tools/flash/check_image.py
uv run python tools/flash/flash_robust.py `
  --image build_out/nflasha15_astra_prod.bin `
  --diff-from firmware/backup/nflasha15.bin `
  --flash
```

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

## ライセンスと帰属（License）

本リポジトリに含まれるすべてのソースコード、ビルドスクリプト、およびオリジナルドキュメントは **[GNU General Public License v3.0 (GPLv3)](LICENSE)** の下で公開されています。改変・二次配布・派生開発を行う場合は、上流リポジトリ（[nolan2628/ZVE10-Astra-Public](https://github.com/nolan2628/ZVE10-Astra-Public) および [CITATION.cff](CITATION.cff)）の著作権・出典表記を保持した上で、同一の GPLv3 ライセンスにてソースコードを開示してください。サードパーティ製コンポーネントの権利表記は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) に記載しています。
