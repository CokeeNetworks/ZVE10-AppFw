# 创意外观 (Creative Look) 原厂 DCP 客观校准指南

本指南说明如何从免费版 **Adobe DNG Converter** 中提取索尼五代机（`ZV-1M2` / `ILCE-7M4`）的 8 份原厂创意外观 `.dcp` 配置文件，使用纯 Python 工具客观量化影调与色彩偏移，并自动拟合出可直接放入 SD 卡 `ASTRA/looks/` 的 8 份四代硬件 ISP Picture Profile（`PID 0x4066`）配方文件：

- `ASTRA/looks/fl.ini`（Film 胶片）
- `ASTRA/looks/vv2.ini`（Vivid 2 鲜艳 2）
- `ASTRA/looks/in.ini`（Instant 拍立得）
- `ASTRA/looks/sh.ini`（Soft Highkey 柔和高调）
- `ASTRA/looks/st.ini`（Standard 标准，默认基准）
- `ASTRA/looks/pt.ini`（Portrait 人像）
- `ASTRA/looks/nt.ini`（Neutral 中性）
- `ASTRA/looks/vv.ini`（Vivid 鲜艳）

> **版权与合规说明**：Adobe Camera Raw / DNG Converter 附带的 `.dcp` 属于第三方专有色彩配置文件，**严禁提交到本仓库**。请在本机安装免费版 Adobe DNG Converter 后本地提取并运行脚本生成 `.ini`。

---

## 1. 提取原厂 `.dcp` 配置文件

### 1.1 下载免费版 Adobe DNG Converter

从 Adobe 官网下载并安装免费版 **Adobe DNG Converter**（无需 Adobe 付费订阅或登录）：

- Windows / macOS 官方页面：搜索 `Adobe DNG Converter`（Helpx 官方下载页），安装后即可在本地获得完整的 Camera Matching `.dcp` 配置库。

### 1.2 定位 ZV-1M2 或 ILCE-7M4 的 8 份 `.dcp`

安装完成后，在以下目录中找到对应机型的相机匹配配置文件：

- **Windows**：
  - `C:\ProgramData\Adobe\CameraRaw\CameraProfiles\Camera\Sony ZV-1M2\`
  - 或 `C:\ProgramData\Adobe\CameraRaw\CameraProfiles\Camera\Sony ILCE-7M4\`
  - （注：`C:\ProgramData` 为隐藏目录，可在资源管理器地址栏或 PowerShell 中直接访问。）
- **macOS**：
  - `/Library/Application Support/Adobe/CameraRaw/CameraProfiles/Camera/Sony ZV-1M2/`
  - 或 `/Library/Application Support/Adobe/CameraRaw/CameraProfiles/Camera/Sony ILCE-7M4/`

确认目录内包含以下 8 份原厂创意外观 `.dcp`（以 `ZV-1M2` 为例，`ILCE-7M4` 同理）：

1. `Sony ZV-1M2 Camera ST.dcp`
2. `Sony ZV-1M2 Camera VV.dcp`
3. `Sony ZV-1M2 Camera VV2.dcp`
4. `Sony ZV-1M2 Camera PT.dcp`
5. `Sony ZV-1M2 Camera NT.dcp`
6. `Sony ZV-1M2 Camera FL.dcp`
7. `Sony ZV-1M2 Camera IN.dcp`
8. `Sony ZV-1M2 Camera SH.dcp`

> 注：`BW` 与 `SE` 在 ZV-E10 宿主中走四代原生黑白/棕褐通道，不经过 `ASTRA/looks/*.ini` 合成。

---

## 2. 一键解析、拟合与校验

以下所有命令均在仓库根目录（`ZVE10-Astra-Public`）下执行，脚本仅依赖 Python 3.10+ 标准库，无需额外安装第三方依赖。

### 方式 A：分步执行（生成 JSON / Markdown 客观量化报告 + 8 份 `.ini`）

**Windows PowerShell 示例（以 `ZV-1M2` 为例）：**

```powershell
$DCP_DIR = "C:\ProgramData\Adobe\CameraRaw\CameraProfiles\Camera\Sony ZV-1M2"

# 1. 解析 .dcp，导出相对 ST 的客观量化 JSON 与 Markdown 报告
uv run python tools/looks/parse_dcp_creative_looks.py `
  --input-dir "$DCP_DIR" `
  --camera "ZV-1M2" `
  --baseline st `
  --json-out work/looks_dcp_metrics.json `
  --md-out work/looks_dcp_report.md

# 2. 基于客观量化 JSON 拟合 8 份 SD 卡 .ini 配方
uv run python tools/looks/fit_pp_recipes.py fit `
  --dcp-json work/looks_dcp_metrics.json `
  --out-dir work/ASTRA/looks `
  --require-all-8 `
  --summary-json work/looks_fitted_summary.json

# 3. 严格校验 8 份 .ini 的键名、四代精确线码、取值范围与 C 端缓冲区限制
uv run python tools/looks/fit_pp_recipes.py validate `
  work/ASTRA/looks `
  --require-all-8
```

**macOS / Linux 示例（以 `ILCE-7M4` 为例）：**

```bash
DCP_DIR="/Library/Application Support/Adobe/CameraRaw/CameraProfiles/Camera/Sony ILCE-7M4"

uv run python tools/looks/parse_dcp_creative_looks.py \
  --input-dir "$DCP_DIR" \
  --camera "ILCE-7M4" \
  --baseline st \
  --json-out work/looks_dcp_metrics.json \
  --md-out work/looks_dcp_report.md

uv run python tools/looks/fit_pp_recipes.py fit \
  --dcp-json work/looks_dcp_metrics.json \
  --out-dir work/ASTRA/looks \
  --require-all-8

uv run python tools/looks/fit_pp_recipes.py validate \
  work/ASTRA/looks \
  --require-all-8
```

### 方式 B：一步直出 `.ini`

如果不需要单独保留中间 JSON，可直接把 `--dcp-dir` 传给 `fit_pp_recipes.py`：

```powershell
uv run python tools/looks/fit_pp_recipes.py fit `
  --dcp-dir "C:\ProgramData\Adobe\CameraRaw\CameraProfiles\Camera\Sony ZV-1M2" `
  --camera "ZV-1M2" `
  --out-dir work/ASTRA/looks `
  --require-all-8

uv run python tools/looks/fit_pp_recipes.py validate work/ASTRA/looks --require-all-8
```

---

## 3. 部署到 SD 卡

将 `work/ASTRA/looks/` 目录下的 8 份 `.ini` 文件完整复制到相机 SD 卡根目录下的 `ASTRA/looks/`：

```text
<SD卡根目录>/
└── ASTRA/
    └── looks/
        ├── fl.ini
        ├── vv2.ini
        ├── in.ini
        ├── sh.ini
        ├── st.ini
        ├── pt.ini
        ├── nt.ini
        └── vv.ini
```

启动 ASTRA 后，`g4isp_load_custom_look_recipes_from_sd()` 会自动读取这些 `.ini` 文件覆盖内置默认表。若某个文件缺失，对应档位会自动回退到固件内置配方。

---

## 4. 解析指标与 `.ini` 字段规范

### 4.1 DCP 原始标签与客观量化方法

`tools/looks/parse_dcp_creative_looks.py` 按标准 TIFF/IFD 规范解析：

- `0xC6FC` (`ProfileToneCurve`)：1D 分段线性影调曲线，采样计算相对 `ST` 的暗部黑阶（`x=0.0`）、趾部（`0.02..0.05`）、阴影（`0.10..0.25`）、中灰（`0.40..0.60`）、高光（`0.75..0.90`）偏移及反差斜率 `(y(0.75)-y(0.25))/0.50` 偏移。
- `0xC725` (`ProfileLookTableDims`) + `0xC726` (`ProfileLookTableData`)：按 DNG 规范 `Value -> Hue -> Saturation` 索引顺序展开 3D HSV 查找表；当 `sat_divs > 1` 时排除 `s = 0`（无彩色灰轴），分别聚合 **R (0°) / Y (60°) / G (120°) / C (180°) / B (240°) / M (300°)** 六大色相区的平均 `Hue (°)`、`Sat`、`Val` 偏移。

### 4.2 四代 `PID 0x4066` 精确原厂线码（严禁填 `0 / 1 / 2`）

经 `appFw.so` 反汇编实证（`set_picture_profile_i_colormode` / `set_picture_profile_i_gamma`），四代 BIONZ X 仅接受以下真实线码（`0` 为五代 S-Cinetone，`1 / 2` 为非法枚举，发往四代机将被直接拒绝）：

- **`color_mode`（`pp[0x08]`）合法值**：`3` (`PRO`)、`4` (`ITU709_MATRIX`)、`5` (`MOVIE`)、`6` (`STILL`)、`7` (`CINEMA`)、`8` (`BW`)、`9` (`SGAMUT`)、`10` (`SGAMUT3`)、`11` (`SGAMUT3_CINE`)、`21` (`709`)、`22` (`BT2020`)。
- **`gamma`（`pp[0x1a]`）合法值**：`3` (`ITU709`)、`4` (`MOVIE`)、`5` (`STILL`)、`6` (`CINE1`)、`7` (`CINE2`)、`8` (`CINE3`)、`9` (`CINE4`)、`10` (`SLOG2`)、`11` (`ITU709_800`)、`12` (`SLOG3`)、`13` (`HLG1`)、`14` (`HLG2`)、`15` (`HLG3`)、`16` (`HLG`)。

### 4.3 `.ini` 键名与硬件钳位范围（对齐 `src/g4host_bridge_isp.h`）

单个 `.ini` 文件必须满足 UTF-8 编码、文件大小 `<= 4096` 字节、单行长度 `<= 255` 字节，全部 20 个合法键及其范围如下：

| 键名 | 合法范围 / 枚举 | 对应 PP 含义 / 拟合依据 |
|------|-----------------|-------------------------|
| `color_mode` | `{3..11, 21, 22}`（或名称） | 色彩模式基座（由全局饱和度、色相旋转与反差斜率决定，默认 `6=STILL`） |
| `depth_r` / `depth_g` / `depth_b` / `depth_c` / `depth_m` / `depth_y` | `-7..+7` | 六轴色彩深度（由对应色相区 `-val_delta` 与残差 `sat_delta` 拟合） |
| `saturation` | `-32..+32` | 全局饱和度（由六区平均 `sat_delta` 拟合） |
| `color_phase` | `-7..+7` | 全局色彩相位（由六区平均 `hue_delta_deg` 拟合） |
| `black_level` | `-15..+15` | 黑阶偏移（由曲线 `black_delta` 与 `toe_delta` 拟合） |
| `black_gamma_range` | `0..2` | 黑色伽马范围：`0=WIDE`, `1=MIDDLE`, `2=NARROW` |
| `black_gamma_level` | `-7..+7` | 黑色伽马强度（由 `shadow_delta` 拟合） |
| `gamma` | `3..16`（或名称） | 伽马曲线槽位（由 `contrast_slope_delta`、中灰与高光偏移决定，默认 `5=STILL`） |
| `knee_mode` | `0..1` | 膝点模式：`0=AUTO`, `1=MANUAL`（高光偏移显著时切换 `MANUAL`） |
| `knee_auto_point` | `0..4` | 自动膝点阈值 |
| `knee_auto_sens` | `0..2` | 自动膝点灵敏度 |
| `knee_manual_point` | `0..12` | 手动膝点位置（由 `highlight_delta` 拟合） |
| `knee_manual_slope` | `-5..+5` | 手动膝点斜率（由 `highlight_delta` 拟合） |
| `detail_mode` | `0..1` | 细节模式：`0=AUTO`, `1=MANUAL` |
| `detail_level` | `-7..+7` | 细节锐度（`.dcp` 不含空间锐化信息，默认保持中性 `0`） |

> 提示：由于 Adobe `.dcp` 仅描述影调与色彩查找表而不包含空间锐化参数，`fit_pp_recipes.py` 会将 `detail_level` 保持为中性 `0`。如需调整锐度，可直接在机内使用五代创意外观的锐度/清晰度滑块，或手动编辑 `.ini` 后再次运行 `validate` 校验。
