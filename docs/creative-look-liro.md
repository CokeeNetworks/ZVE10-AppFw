# 五代创意外观 BIONZ X 4 管线 LIRO 硬件直驱方案

> **GPL-3.0 开源致谢**  
> 本模块遵循 GNU GPL v3 协议集成与适配，核心底层机理与校准数据源自以下上游开源项目：
> - **[nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin)**（GPL-3.0）：纯用户态 `/dev/mem` → RTOS (`av-cam.bin`) 无锁 Ping-Pong SHM (`0x64720000`) + Thumb-2 LIRO Hook (`0x64724000`)、`CC_Cap` / `CC_MonLV` / `EC_Dir` 挂载与 24 系数动态色度/实时滑块算法，以及 `zvp_default.zplook` 中的 `zve10m2-*` 五代原厂实测预设；
> - **[dino2048/ZV-E10-Custom-LUT](https://github.com/dino2048/ZV-E10-Custom-LUT)**（GPL-3.0）：RTOS 原生 Picture Profile / Picture Effect 硬件旁路守卫（`0x6448E5CC` / `0x6448E528`）及针对 ZV-1 II / FX2 的 `ZVLOOK01` v2（`02-sony-creative-11.bin`）校准数据包规范。

---

## 一、架构原理

此前的 `PID 0x4066` 伪装方案通过覆盖四代 Picture Profile 来逼近五代创意外观，受限于 PP 自身结构（无 3D LUT、无任意 96 点分片曲线、且会占用用户 PP1..PP10）。

**LIRO 4 管线引擎** 直接在 `appFwBoot_real.so` 初始化并接管 ZV-E10 FW 2.03 的 RTOS (`av-cam.bin`) 四大硬件色彩模块，**无需 `.ko` 内核模块、不写 Flash / `BACKUP.BIN`**，断电重启即完全还原：

1. **3×3 Q10 线性色彩矩阵**（`coord_out + 0x50`）；
2. **24 系数动态色度校正**（8 基础系数 + 随色温实时线性插值偏移 `0x63B024B5`）；
3. **96 点 16-bit 分段线性 EC Gamma**（`EC_Dir @ 0x645F5C28`，支持真实胶片趾部/高光肩部/Fade 抬黑）；
4. **5×9×9（405 节点）硬件 3D Color LUT**（覆盖 `CC_Cap @ 0x645F0864` 拍照与 `CC_MonLV @ 0x645F0884` 取景/录像）。

---

## 二、内置五代预设与原生 PP 让路机制

- 内置全部 **10 档五代创意外观**（由 `tools/looks/import_upstream_looks.py` 从 `zvp_default.zplook` 净室提取）：  
  `ST (0x00)`、`VV (0x01)`、`VV2 (0x10)`、`NT (0x02)`、`PT (0x03)`、`FL (0x0f)`、`IN (0x11)`、`SH (0x12)`、`BW (0x05)`、`SE (0x0d)`。
- 启用 LIRO 时（`creative_look_liro=1`）：
  - 四代 `COLOR_MODE` 自动归零为 `STD (0)`、`Contrast/Saturation` 归零，防止四代预设与五代 4 管线双重叠加；
  - 四代 `Sharpness (0x403c)` 仍透传给原生锐化硬件；
  - 用户选择 **`OFF (0xff)`** 或开启原生 **`Picture Profile (PP1..PP10 / S-Log2 / S-Log3 / HLG)`**（`0x4066 active=1` 或 RTOS `0x6448E5CC / 0x6448E528 != 0`）时，LIRO **自动切换至硬件旁路 (`BYPASS`)**，原生 PP 100% 独立不受任何影响；
  - 在非 FW 2.03 固件或 QEMU 模拟环境中，签名预检不通过会零写入退出并无缝回退到兼容路径。

---

## 三、热配置与 SD 卡自定义滤镜包覆写

在 `ASTRA/astra.ini` 中控制：

```ini
# 1=真机启用 /dev/mem LIRO 4管线五代创意外观 (默认), 0=关闭并回退
creative_look_liro=1
# 回退兼容性开关（仅当 LIRO 不可用或关闭时生效）
creative_look_pp=1
```

如需在真机体验或替换成 Dino 的 ZV-1 II 标定数据或 Nolan 的自定义 `.zplook`：

1. 将 **`02-sony-creative-11.bin`**（Dino `ZVLOOK01` v2）直接放入 SD 卡 `/ASTRA/looks/02-sony-creative-11.bin`；
2. 或将自定义 **`creative_looks.zplook`**（Nolan `ZPLOOK01` v1/v2）放入 `/ASTRA/looks/creative_looks.zplook`（同名项优先于 `.bin` 生效）；
3. 开机进入菜单后，系统会自动校对 CRC32 并热更新对应档位（未包含的档位保留内置预设）。

---

## 四、构建与日志验收

- 重新编译 Thumb-2 Hook Blob（使用 `ziglang` + `pyelftools`）：
  ```powershell
  uv run --with ziglang --with pyelftools python tools/build/build_isp_liro_blob.py
  ```
- 使用 `tools/diag/analyze_boot_log.py` 检查开机日志中 `G4LIRO:` 状态：
  - `G4LIRO: installed Thumb-2 LIRO (...)` — 签名校验通过，已成功接管 VTable A/B；
  - `G4LIRO: apply #... look=FL(0x0f) bank=... gen=...` — 创意外观及实时滑块已写入 Ping-Pong SHM；
  - `G4LIRO: mode=BYPASS #...` — 切至 `OFF` 或开启原生 PP 后自动还原。
