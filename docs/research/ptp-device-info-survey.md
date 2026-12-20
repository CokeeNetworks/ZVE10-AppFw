# Gen 4 ZV-E10 (FW 2.03) PTP/MTP 机型上报链路静态分析报告

- **分析目录**：`firmware/gen4_fw203/firmware.tar_unpacked/0700_part_image/dev/nflasha15_unpacked/lib/`
- **目标架构**：32-bit ARM Little-Endian（Thumb-2 / ARM 混编，动态链接 ELF 共享库）
- **分析方式**：纯静态只读 ELF 解析（`pyelftools`）与 Thumb-2/ARM 反汇编（`capstone`），未修改固件或 `src/` 下任何文件。

## 核心结论速览

1. **PTP/MTP `GetDeviceInfo` 中的 `Model`（`"ZV-E10"`）不是 `.rodata` 硬编码常量，也不是来自 `libInfraNetDeviceInfo.so`**。
   - 扫描 `nflasha15_unpacked/lib/` 下全部 `.so` 中的 `"ZV-E10"`（ASCII 与 UTF-16LE）结果为 **0 命中**。
   - `libptp.so::ptpw_devmgr_GetDeviceInfo` 仅是通用框架默认兜底实现，使用 `.rodata` 硬编码 `'Sony Corporation'`（`0x000098f4`）和 `'Sony Digital Still Camera'`（`0x00009905`）；实际进入 MTP 或 PC Remote 模式时会被上层注册的 Worker 覆盖。
   - 真正构造并上报 `"ZV-E10"` 的所有核心链路——**PC Remote（`libInfraRemote.so`）**、**MTP（`libInfraMtpServer.so`）**、**PTP/IP 握手（`libInfraPtpControl.so`）** 及 **UPnP/网络设备描述（`libNetCommon.so`）**——统一通过 `libbackup.so` 读取同一个 **Backup/NVRAM 参数 `ID = 0x003e0005`**（最大 32 字节 ASCII 字符串）。
2. **存在多个可直接通过 `LD_PRELOAD` 或 GOT Hook 拦截并将 `"ZV-E10"` 改写为 `"ZV-1M2"` 的 C/C++ 导出符号**。
   - 所有 6 个目标库以及 `libbackup.so`、`libNetCommon.so` 均满足：`PT_GNU_RELRO = False`、无 `DT_SYMBOLIC`、无 `DT_BIND_NOW`，且内部对全局导出符号的调用均经过标准 PLT/GOT。
   - `"ZV-E10"` 与 `"ZV-1M2"` 等长（均为 6 字符 + NUL = 7 字节），不会触发 `Backup_get_datasize` 长度检查失败或 PTP UTF-16LE 字符串长度字段偏移。
   - **最推荐拦截点**：
     - **最简零副作用方案**：拦截 `libptp.so` 导出的 `ptp_put_str`（将 `"ZV-E10"` 替换为 `"ZV-1M2"`），同时覆盖 PC Remote 与 MTP 的 `GetDeviceInfo` 及 `0xD402` 属性。
     - **按模式精准拦截方案**：拦截 `libInfraRemote.so` 的 `_ZN17MrpwDeviceManager10ReadBackupEmPvi` 与 `libInfraMtpServer.so` 的 `read_backup`（仅过滤 `backup_id == 0x003e0005`）。
     - **全链路底层方案**：针对上述目标 `.so` 的 GOT 槽定向 Hook `Backup_read`（`libbackup.so`，过滤 `backup_id == 0x003e0005`），避免全局拦截影响 Exif/UI。

## 一、五个中小库的 `DT_NEEDED` 与全部 `.dynsym`（`STB_GLOBAL`）导出符号

### 概览与 ELF 链接属性

| 共享库 | 文件大小 | `GNU_RELRO` | `DT_SYMBOLIC` / `DT_BIND_NOW` | `DT_NEEDED` 数 | `STB_GLOBAL` 导出数 | 核心职责 |
| --- | ---: | :---: | :---: | ---: | ---: | --- |
| `libInfraNetDeviceInfo.so` | 7,820 B | False | 无 | 8 | 24 | 网络设备信息（HostName / UUID / MAC），读写 `0x0147xxxx` 与 `0x00a50000` |
| `libInfraPtpExtCmd.so` | 34,064 B | False | 无 | 8 | 86 | Sony 扩展 PTP 命令管道服务（`PtpExtCmd::Service` / `Pipe`），不涉及 `GetDeviceInfo` |
| `libptp.so` | 52,860 B | False | 无 | 7 | 229 | 通用 PTP 状态机、数据包序列化（`ptp_put_*`）与默认 Worker |
| `libInfraPtpControl.so` | 81,576 B | False | 无 | 7 | 310 | PTP 传输层（USB / IP / Remote `PTPT_*`）与 PTP/IP 建连管理（`PtptConnMgrThread`） |
| `libInfraMtpServer.so` | 171,296 B | False | 无 | 9 | 292 | MTP 服务器状态机与 `mtpw_*` Worker（覆盖 `GetDeviceInfo` 与 `0xD402` 设备名） |

### 1.1 `libInfraNetDeviceInfo.so`（7,820 B）

- **`DT_NEEDED` (8)**：`libbackup.so`, `libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1`
- **关键导入**：`Backup_get_datasize`, `Backup_read`, `Backup_write`
- **全部 `.dynsym STB_GLOBAL` 导出符号（24 个）**：

<details>
<summary>展开 libInfraNetDeviceInfo.so 全部 24 个 STB_GLOBAL 导出符号</summary>

```text
0x00000a71 size=    0 STT_FUNC    _init
0x00000c51 size=  172 STT_FUNC    _Z11getHostNamePhi
0x00000cfd size=  132 STT_FUNC    _Z11setHostNamePhi
0x00000d81 size=  228 STT_FUNC    _Z11getHostInfoP25NET_DEVICE_INFO_HOST_INFO
0x00000e65 size=  220 STT_FUNC    _Z11setHostInfoP25NET_DEVICE_INFO_HOST_INFO
0x00000f41 size=  140 STT_FUNC    _Z13getDeviceInfoP27NET_DEVICE_INFO_DEVICE_INFO
0x00000fcd size=  140 STT_FUNC    _Z20getUuidUniqValueInfoP42NET_DEVICE_INFO_UUID_AND_UNIQUE_VALUE_INFO
0x00001059 size=   84 STT_FUNC    _Z14getUuidDmsInfoP25NET_DEVICE_INFO_UUID_INFO
0x000010ad size=   84 STT_FUNC    _Z21getUuidWifiRemoteInfoP25NET_DEVICE_INFO_UUID_INFO
0x00001101 size=   84 STT_FUNC    _Z17getUuidWpsBssInfoP25NET_DEVICE_INFO_UUID_INFO
0x00001155 size=   84 STT_FUNC    _Z17getUuidWpsP2pInfoP25NET_DEVICE_INFO_UUID_INFO
0x000013dd size=  100 STT_FUNC    InfraNetDeviceInfo_Init
0x00001441 size=   92 STT_FUNC    InfraNetDeviceInfo_Sus
0x0000149d size=  100 STT_FUNC    InfraNetDeviceInfo_Res
0x0000160d size=   48 STT_FUNC    _ZN22InfraNetDeviceInfoBlog18NetworkTraceRecordEhhtm
0x0000163d size=   56 STT_FUNC    _ZN22InfraNetDeviceInfoBlog23NetworkTraceRecordErrorEhhtm
0x00001675 size=    0 STT_FUNC    _fini
0x00009960 size=    0 STT_NOTYPE  __bss_start
0x00009960 size=    0 STT_NOTYPE  __bss_start__
0x00009960 size=    0 STT_NOTYPE  _edata
0x00009968 size=    0 STT_NOTYPE  __bss_end__
0x00009968 size=    0 STT_NOTYPE  __end__
0x00009968 size=    0 STT_NOTYPE  _bss_end__
0x00009968 size=    0 STT_NOTYPE  _end
```

</details>

### 1.2 `libInfraPtpExtCmd.so`（34,064 B）

- **`DT_NEEDED` (8)**：`libUsbControl.so`, `libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1`
- **关键导入**：`ptp_get_u32`, `ptp_make_dat_header_packet`, `ptp_make_res_packet_noparam`
- **全部 `.dynsym STB_GLOBAL` 导出符号（86 个）**：

<details>
<summary>展开 libInfraPtpExtCmd.so 全部 86 个 STB_GLOBAL 导出符号</summary>

```text
0x00004909 size=    0 STT_FUNC    _init
0x00005231 size=   60 STT_FUNC    PtpExtCmd_Init
0x0000526d size=   56 STT_FUNC    PtpExtCmd_Exit
0x0000538b size=   64 STT_FUNC    _ZN9PtpExtCmd7Service13getExpireTimeEjPy
0x000053cb size=   68 STT_FUNC    _ZN9PtpExtCmd7Service15getTimeoutDeltaEyPj
0x0000540f size=   58 STT_FUNC    _ZN9PtpExtCmd7Service8isExpireEy
0x00005449 size=   64 STT_FUNC    _ZN9PtpExtCmd7Service10clearQueueEj
0x00005489 size=  108 STT_FUNC    _ZN9PtpExtCmd7Service10StopThreadEv
0x000054f5 size=   64 STT_FUNC    _ZN9PtpExtCmd7Service4StopEv
0x00005535 size=  176 STT_FUNC    _ZN9PtpExtCmd7Service11StartThreadEv
0x000055e5 size=  120 STT_FUNC    _ZN9PtpExtCmd7Service5StartEv
0x0000565d size=   30 STT_FUNC    _ZN9PtpExtCmd7Service4LockEv
0x0000567b size=   30 STT_FUNC    _ZN9PtpExtCmd7Service6UnlockEv
0x00005699 size=  360 STT_FUNC    _ZN9PtpExtCmd7Service14getMsgIdStringEi
0x00005a97 size=   98 STT_FUNC    _ZN9PtpExtCmd7Service10clearPipesEv
0x00005b1d size=   56 STT_FUNC    _ZN9PtpExtCmd7ServiceD1Ev
0x00005b1d size=   56 STT_FUNC    _ZN9PtpExtCmd7ServiceD2Ev
0x00005b55 size=   20 STT_FUNC    _ZN9PtpExtCmd7ServiceD0Ev
0x00005b69 size=  124 STT_FUNC    _ZN9PtpExtCmd7ServiceC1Ev
0x00005b69 size=  124 STT_FUNC    _ZN9PtpExtCmd7ServiceC2Ev
0x00006159 size=   44 STT_FUNC    _ZN9PtpExtCmd7Service7GetPipeEt
0x00006185 size=   36 STT_FUNC    _ZN9PtpExtCmd4PipeD1Ev
0x00006185 size=   36 STT_FUNC    _ZN9PtpExtCmd4PipeD2Ev
0x000061a9 size=   20 STT_FUNC    _ZN9PtpExtCmd4PipeD0Ev
0x000061bd size=   80 STT_FUNC    _ZN9PtpExtCmd4PipeC1Ejj
0x000061bd size=   80 STT_FUNC    _ZN9PtpExtCmd4PipeC2Ejj
0x0000620d size=   16 STT_FUNC    _ZN9PtpExtCmd4Pipe6IsIDLEEv
0x0000621d size=   74 STT_FUNC    _ZN9PtpExtCmd4Pipe10SetRequestEP12__extcmd_req
0x00006267 size=   10 STT_FUNC    _ZN9PtpExtCmd4Pipe13SetExpireTimeEy
0x00006271 size=   14 STT_FUNC    _ZN9PtpExtCmd4Pipe13GetExpireTimeEPy
0x0000627f size=   14 STT_FUNC    _ZN9PtpExtCmd4Pipe12ClearTimeoutEv
0x0000628d size=   14 STT_FUNC    _ZN9PtpExtCmd4Pipe14SetUserMessageEP16__extcmd_svc_msg
0x0000629b size=    8 STT_FUNC    _ZN9PtpExtCmd4Pipe14GetUserMessageEv
0x000062a3 size=   50 STT_FUNC    _ZN9PtpExtCmd4Pipe4ReadEPvi
0x000062d5 size=   48 STT_FUNC    _ZN9PtpExtCmd4Pipe5WriteEPvi
0x00006305 size=   18 STT_FUNC    _ZN9PtpExtCmd4Pipe10IsReadableEv
0x00006317 size=   18 STT_FUNC    _ZN9PtpExtCmd4Pipe10IsWritableEv
0x00006329 size=    8 STT_FUNC    _ZN9PtpExtCmd4Pipe15GetReadableSizeEv
0x00006331 size=    8 STT_FUNC    _ZN9PtpExtCmd4Pipe9GetActualEv
0x00006339 size=    8 STT_FUNC    _ZN9PtpExtCmd4Pipe9SetStatusEi
0x00006341 size=    8 STT_FUNC    _ZN9PtpExtCmd4Pipe9GetStatusEv
0x00006349 size=   14 STT_FUNC    _ZN9PtpExtCmd4Pipe4LockEv
0x00006357 size=   14 STT_FUNC    _ZN9PtpExtCmd4Pipe6UnlockEv
0x00006371 size=  156 STT_FUNC    _ZN9PtpExtCmd7Service13sendExtCmdMsgEP16__extcmd_svc_msg
0x0000640d size=   66 STT_FUNC    _ZN9PtpExtCmd7Service17RegisterTransportEv
0x0000644f size=   76 STT_FUNC    _ZN9PtpExtCmd7Service9ActivatedEP16__extcmd_svc_msg
0x0000649d size=  252 STT_FUNC    _ZN9PtpExtCmd7Service14ReqTransferCmpEPNS_4PipeE
0x00006619 size=   36 STT_FUNC    _ZN9PtpExtCmd7Service10isAttachedEt
0x00006667 size=  142 STT_FUNC    _ZN9PtpExtCmd7Service9DetachCmdEP16__extcmd_svc_msg
0x00006703 size=  168 STT_FUNC    _ZN9PtpExtCmd7Service9AttachCmdEP16__extcmd_svc_msg
0x000067ab size=  132 STT_FUNC    _ZN9PtpExtCmd7Service9CancelCmdEP16__extcmd_svc_msg
0x0000682f size=  184 STT_FUNC    _ZN9PtpExtCmd7Service14ReqTransferCmdEP16__extcmd_svc_msg
0x000068e7 size=  106 STT_FUNC    _ZN9PtpExtCmd7Service16funcExtCmdOsalCbEPvS1_
0x00006999 size=   10 STT_FUNC    _ZN9PtpExtCmd7Service11SetPtpErrorEt
0x000069a3 size=   10 STT_FUNC    _ZN9PtpExtCmd7Service11GetPtpErrorEv
0x000069ad size=  152 STT_FUNC    _ZN9PtpExtCmd7Service19onResGetExtResponseEtP11PtpOpInfo_t
0x00006a45 size=  264 STT_FUNC    _ZN9PtpExtCmd7Service19onDatGetExtResponseEtP11PtpOpInfo_t
0x00006b4d size=  120 STT_FUNC    _ZN9PtpExtCmd7Service19onCmdGetExtResponseEtP11PtpOpInfo_t
0x00006bc5 size=  128 STT_FUNC    _ZN9PtpExtCmd7Service16onGetExtResponseEP11PtpOpInfo_t
0x00006c45 size=  188 STT_FUNC    _ZN9PtpExtCmd7Service19onResSendExtCommandEtP11PtpOpInfo_t
0x00006d01 size=  196 STT_FUNC    _ZN9PtpExtCmd7Service19onDatSendExtCommandEtP11PtpOpInfo_t
0x00006dc5 size=  102 STT_FUNC    _ZN9PtpExtCmd7Service19onCmdSendExtCommandEtP11PtpOpInfo_t
0x00006e2b size=  124 STT_FUNC    _ZN9PtpExtCmd7Service16onSendExtCommandEP11PtpOpInfo_t
0x00006ea7 size=    6 STT_FUNC    _ZN9PtpExtCmd7Service10dumpOpInfoEP11PtpOpInfo_t
0x00006ead size=  114 STT_FUNC    _ZN9PtpExtCmd7Service14processCommandEP11PtpOpInfo_t
0x00006f1f size=   18 STT_FUNC    _ZN9PtpExtCmd7Service13funcPtpOsalCbEPvS1_
0x00006f31 size=  136 STT_FUNC    _ZN9PtpExtCmd7Service10sendSignalEj
0x00006fb9 size=   20 STT_FUNC    _ZN9PtpExtCmd7Service7ExecuteEv
0x00006fcd size=  260 STT_FUNC    _ZN9PtpExtCmd7Service7executeEv
0x000070d1 size=  128 STT_FUNC    _ZN9PtpExtCmd7Service10threadMainEv
0x00007151 size=   16 STT_FUNC    _ZN9PtpExtCmd7Service14funcThreadMainEPv
0x000071b9 size=  164 STT_FUNC    _ZN9PtpExtCmd5Debug9BlogWriteEhhtm
0x00007269 size=    0 STT_FUNC    _fini
0x0000750b size=   21 STT_OBJECT  _ZTSN9PtpExtCmd7ServiceE
0x00007520 size=   18 STT_OBJECT  _ZTSN9PtpExtCmd4PipeE
0x0000fb50 size=   16 STT_OBJECT  _ZTVN9PtpExtCmd7ServiceE
0x0000fb60 size=    8 STT_OBJECT  _ZTIN9PtpExtCmd7ServiceE
0x0000fb68 size=   16 STT_OBJECT  _ZTVN9PtpExtCmd4PipeE
0x0000fb78 size=    8 STT_OBJECT  _ZTIN9PtpExtCmd4PipeE
0x0000ff80 size=    0 STT_NOTYPE  __bss_start
0x0000ff80 size=    0 STT_NOTYPE  __bss_start__
0x0000ff80 size=    0 STT_NOTYPE  _edata
0x0000ff88 size=    0 STT_NOTYPE  __bss_end__
0x0000ff88 size=    0 STT_NOTYPE  __end__
0x0000ff88 size=    0 STT_NOTYPE  _bss_end__
0x0000ff88 size=    0 STT_NOTYPE  _end
```

</details>

### 1.3 `libptp.so`（52,860 B）

- **`DT_NEEDED` (7)**：`libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1`
- **关键导入**：`PTPT_open`, `PTPT_close`, `PTPT_get_buffer`, `PTPT_free_buffer`, `PTPT_recv_data`, `PTPT_send_data`, `PTPT_send_event`, `PTPT_set_error`, `PTPT_set_status`
- **`.rodata` 相关字符串**：`0x000098f4: 'Sony Corporation'`, `0x00009905: 'Sony Digital Still Camera'`
- **全部 `.dynsym STB_GLOBAL` 导出符号（229 个）**：

<details>
<summary>展开 libptp.so 全部 229 个 STB_GLOBAL 导出符号</summary>

```text
0x00003a39 size=    0 STT_FUNC    _init
0x00004359 size=    6 STT_FUNC    pb_trace_blog_init
0x0000435f size=    6 STT_FUNC    pb_trace_blog_destroy
0x00004365 size=  156 STT_FUNC    pb_trace_blog
0x00004401 size=   68 STT_FUNC    pb_dbg_init
0x00004445 size=   44 STT_FUNC    pb_dbg_destroy
0x00004471 size=  184 STT_FUNC    pb_dbg_trace
0x00004529 size=   92 STT_FUNC    pfw_initMemoryEx
0x00004585 size=   60 STT_FUNC    pfw_initMemory
0x000045c1 size=  144 STT_FUNC    pfw_clearMemoryEx
0x00004651 size=   32 STT_FUNC    pfw_clearMemory
0x00004671 size=  188 STT_FUNC    pfw_allocMemory
0x0000472d size=   26 STT_FUNC    pfw_callocMemory
0x00004749 size=  144 STT_FUNC    pfw_freeMemory
0x000047d9 size=   64 STT_FUNC    pfw_reallocMemory
0x00004819 size=  132 STT_FUNC    pfw_dumpMemory
0x000048c5 size=   56 STT_FUNC    pfw_evt_create
0x000048fd size=   38 STT_FUNC    pfw_evt_delete
0x00004923 size=   50 STT_FUNC    pfw_evt_set
0x00004955 size=   60 STT_FUNC    pfw_evt_wait
0x000049b9 size=   56 STT_FUNC    pfw_mbx_create
0x000049f1 size=   38 STT_FUNC    pfw_mbx_delete
0x00004a17 size=   92 STT_FUNC    pfw_mbx_send
0x00004a73 size=   82 STT_FUNC    pfw_mbx_recv
0x00004ac5 size=   72 STT_FUNC    pfw_mbx_recv_nowait
0x00004b35 size=   44 STT_FUNC    pfw_sem_create
0x00004b61 size=   30 STT_FUNC    pfw_sem_delete
0x00004b7f size=   28 STT_FUNC    pfw_sem_lock
0x00004b9b size=   28 STT_FUNC    pfw_sem_unlock
0x00004bb7 size=    8 STT_FUNC    pfw_timer_start
0x00004bbf size=    6 STT_FUNC    pfw_timer_stop
0x00004bfd size=   40 STT_FUNC    pfw_tsk_create
0x00004c25 size=   72 STT_FUNC    pfw_tsk_start
0x00004c6d size=   28 STT_FUNC    pfw_tsk_terminate
0x00004c89 size=   36 STT_FUNC    pfw_tsk_delete
0x00004cad size=   18 STT_FUNC    pfw_tsk_sleep
0x00004cbf size=   50 STT_FUNC    ptp_check_cmd_header_packet
0x00004cf1 size=   18 STT_FUNC    ptp_strlen
0x00004d03 size=   28 STT_FUNC    ptp_put_str
0x00004d1f size=   68 STT_FUNC    ptp_put_strn
0x00004d63 size=   32 STT_FUNC    ptp_get_str
0x00004d83 size=   76 STT_FUNC    ptp_put_u64
0x00004dcf size=   24 STT_FUNC    ptp_put_u32
0x00004de7 size=   16 STT_FUNC    ptp_put_u16
0x00004df7 size=   94 STT_FUNC    ptp_make_res_packet_params
0x00004e55 size=   54 STT_FUNC    ptp_make_res_packet_noparam
0x00004e8b size=   54 STT_FUNC    ptp_make_dat_header_packet
0x00004ec1 size=   94 STT_FUNC    ptp_make_evt_packet
0x00004f1f size=   12 STT_FUNC    ptp_put_u8
0x00004f2b size=   36 STT_FUNC    ptp_set_u32
0x00004f4f size=   24 STT_FUNC    ptp_set_u16
0x00004f67 size=   18 STT_FUNC    ptp_set_u8
0x00004f79 size=   32 STT_FUNC    ptp_get_u32
0x00004f99 size=   20 STT_FUNC    ptp_get_u16
0x00004fad size=   16 STT_FUNC    ptp_get_u8
0x00004fbd size=   34 STT_FUNC    put_supported_op_num
0x00004fdf size=   32 STT_FUNC    put_supported_op_codes
0x00004fff size=   32 STT_FUNC    put_supported_evt_num
0x0000501f size=   32 STT_FUNC    put_supported_evt_codes
0x0000503f size=   32 STT_FUNC    put_supported_ofc_num
0x0000505f size=   34 STT_FUNC    put_supported_ofc_codes
0x00005081 size=   34 STT_FUNC    check_supported_ofc_code
0x000050a3 size=  100 STT_FUNC    PTP_fin
0x00005107 size=  232 STT_FUNC    PTP_init
0x000051ef size=   82 STT_FUNC    PTP_send_event
0x00005241 size=   68 STT_FUNC    PTP_is_busy
0x00005285 size=  156 STT_FUNC    PTP_notify
0x00005379 size=  172 STT_FUNC    ASYNC_start
0x00005425 size=  120 STT_FUNC    ASYNC_stop
0x0000549d size=   88 STT_FUNC    ASYNC_queue_job
0x000054f5 size=    8 STT_FUNC    ASYNC_cancel_job
0x0000550d size=   64 STT_FUNC    ptpm_ini_mbx
0x0000554d size=   68 STT_FUNC    ptpm_clean_mbx
0x00005591 size=   32 STT_FUNC    ptpm_fin_mbx
0x000055b1 size=   64 STT_FUNC    ptpm_ini_sem
0x000055f1 size=   32 STT_FUNC    ptpm_fin_sem
0x00005611 size=   32 STT_FUNC    ptpm_lock_sem
0x00005631 size=   32 STT_FUNC    ptpm_unlock_sem
0x00005651 size=  100 STT_FUNC    ptpm_send_message
0x000056b5 size=   76 STT_FUNC    ptpm_recv_message
0x00005701 size=   36 STT_FUNC    ptpm_get_state
0x00005725 size=   68 STT_FUNC    ptpm_set_state
0x00005869 size=   24 STT_FUNC    ptpm_register_upper_cb
0x00005881 size=   28 STT_FUNC    ptpm_unregister_upper_cb
0x0000589d size=   28 STT_FUNC    ptpm_call_upper_cb
0x000058b9 size=   36 STT_FUNC    ptpm_error
0x000058dd size=  152 STT_FUNC    ptpm_store_op_info
0x00005975 size=   28 STT_FUNC    ptpm_register_worker
0x00005991 size=   28 STT_FUNC    ptpm_unregister_worker
0x000059ad size=   44 STT_FUNC    ptpm_thread_start
0x000059d9 size=   32 STT_FUNC    ptpm_thread_stop
0x000059f9 size=   32 STT_FUNC    ptpm_is_active
0x00005a19 size=   20 STT_FUNC    ptpm_is_busy
0x00005a2d size=   88 STT_FUNC    ptpm_send_event
0x00005ce5 size=    6 STT_FUNC    ptpm_act_nop
0x00005ceb size=   12 STT_FUNC    ptpm_act_start
0x00005cf9 size=  104 STT_FUNC    ptpm_act_start_comp
0x00005d61 size=   12 STT_FUNC    ptpm_act_stop
0x00005d6d size=   44 STT_FUNC    ptpm_act_stop_comp
0x00005d99 size=   56 STT_FUNC    ptpm_act_cmd_phase_start
0x00005dd1 size=   48 STT_FUNC    ptpm_act_cmd_recvd
0x00005e01 size=   48 STT_FUNC    ptpm_act_cmd_recvd_with_reset
0x00005e31 size=  116 STT_FUNC    ptpm_act_cmd_worker_comp
0x00005ea5 size=   44 STT_FUNC    ptpm_act_dat_rx_phase_start
0x00005ed1 size=   60 STT_FUNC    ptpm_act_dat_rx_recvd
0x00005f0d size=   60 STT_FUNC    ptpm_act_dat_rx_worker_comp
0x00005f49 size=   68 STT_FUNC    ptpm_act_dat_rx_continue
0x00005f8d size=   44 STT_FUNC    ptpm_act_dat_tx_phase_start
0x00005fb9 size=   60 STT_FUNC    ptpm_act_dat_tx_sent
0x00005ff5 size=   56 STT_FUNC    ptpm_act_dat_tx_worker_comp
0x0000602d size=   68 STT_FUNC    ptpm_act_dat_tx_continue
0x00006071 size=   12 STT_FUNC    ptpm_act_res_phase_start
0x0000607d size=   16 STT_FUNC    ptpm_act_res_worker_comp
0x0000608d size=   18 STT_FUNC    ptpm_act_res_sent
0x0000609f size=   56 STT_FUNC    ptpm_act_cancel_start
0x000060d7 size=   56 STT_FUNC    ptpm_act_reset_start
0x0000610f size=   18 STT_FUNC    ptpm_act_cancel_complete
0x00006121 size=   64 STT_FUNC    ptpm_act_err_generic
0x00006161 size=   20 STT_FUNC    ptpm_act_err_transport
0x00006175 size=   24 STT_FUNC    ptpm_act_notify_to_upper
0x0000618d size=   52 STT_FUNC    ptpm_get_action
0x00006535 size=   20 STT_FUNC    ptpm_exec_ini_worker
0x00006549 size=   20 STT_FUNC    ptpm_exec_fin_worker
0x0000655d size=   20 STT_FUNC    ptpm_exec_can_worker
0x00006571 size=   20 STT_FUNC    ptpm_exec_rst_worker
0x00006585 size=   20 STT_FUNC    ptpm_exec_cmd_worker
0x00006599 size=   32 STT_FUNC    ptpm_exec_cmd_worker_with_reset
0x000065b9 size=   20 STT_FUNC    ptpm_exec_dat_worker
0x000065cd size=   20 STT_FUNC    ptpm_exec_res_worker
0x000065e1 size=   48 STT_FUNC    wcmn_sem_cre
0x00006611 size=   40 STT_FUNC    wcmn_sem_del
0x00006639 size=   24 STT_FUNC    wcmn_sem_lock
0x00006651 size=   24 STT_FUNC    wcmn_sem_unlock
0x00006669 size=   76 STT_FUNC    ptpw_evt_StoreAdded
0x000066b5 size=   58 STT_FUNC    ptpw_evt_StoreRemoved
0x000066f1 size=  412 STT_FUNC    ptpw_devmgr_GetDeviceInfo
0x00007261 size=  176 STT_FUNC    ptpw_objmgr_InitManager
0x00007311 size=   52 STT_FUNC    ptpw_objmgr_HaltObjManager
0x00007345 size=  168 STT_FUNC    ptpw_objmgr_CheckParams
0x000073ed size=  344 STT_FUNC    ptpw_objmgr_GetObjectInfo
0x00007545 size=  140 STT_FUNC    ptpw_objmgr_GetObjectSize
0x000075d1 size=  128 STT_FUNC    ptpw_objmgr_GetObject
0x00007651 size=  128 STT_FUNC    ptpw_objmgr_GetPartialObject
0x000076d1 size=  164 STT_FUNC    ptpw_objmgr_GetThumbSize
0x00007775 size=  344 STT_FUNC    ptpw_objmgr_GetPartialThumb
0x000078cd size=   20 STT_FUNC    ptpw_objmgr_SetCurrentDir
0x000078e1 size=   18 STT_FUNC    ptpw_objmgr_MakeHandle
0x00007a59 size=  364 STT_FUNC    ptpw_objmgr_GetObjectHandles
0x00007bc5 size=  312 STT_FUNC    ptpw_objmgr_GetNumObjects
0x00007cfd size=  136 STT_FUNC    ptpw_objmgr_UpdateObjManager
0x00007d85 size=  116 STT_FUNC    ptpw_objmgr_TerminateGetObject
0x00007df9 size=  100 STT_FUNC    ptpw_objmgr_TerminateGetPartialObject
0x00007e5d size=  168 STT_FUNC    ptpw_objmgr_FinManager
0x00007f05 size=   36 STT_FUNC    ptpw_objmgr_CancelOperation
0x00007f29 size=   68 STT_FUNC    ptpw_ssnmgr_OpenSession
0x00007f6d size=   44 STT_FUNC    ptpw_ssnmgr_CloseSession
0x00007f99 size=   16 STT_FUNC    ptpw_ssnmgr_GetSessionID
0x00007fa9 size=   36 STT_FUNC    ptpw_ssnmgr_InitManager
0x00007fcd size=   28 STT_FUNC    ptpw_ssnmgr_FinManager
0x00007fe9 size=   84 STT_FUNC    ptpw_strgmgr_InitManager
0x0000803d size=   28 STT_FUNC    ptpw_strgmgr_FinManager
0x00008059 size=  148 STT_FUNC    ptpw_strgmgr_GetStorageIDs
0x000080ed size=  204 STT_FUNC    ptpw_strgmgr_AddStorage
0x000081b9 size=   68 STT_FUNC    ptpw_strgmgr_RemoveStorage
0x000081fd size=   80 STT_FUNC    ptpw_strgmgr_GetStoreState
0x0000824d size=   76 STT_FUNC    ptpw_strgmgr_GetAllStoreState
0x00008299 size=  456 STT_FUNC    ptpw_strgmgr_GetStorageInfo
0x00008461 size=  120 STT_FUNC    ptpw_strgmgr_GetMediatypeFromStorageID
0x000084d9 size=   68 STT_FUNC    ptpw_strgmgr_GetStorageIDFromMediatype
0x0000851d size=    8 STT_FUNC    ptpw_cmd_CloseSession
0x00008525 size=   92 STT_FUNC    ptpw_res_CloseSession
0x00008581 size=    8 STT_FUNC    ptpw_cmd_GetDeviceInfo
0x00008589 size=  110 STT_FUNC    ptpw_dat_GetDeviceInfo
0x000085f7 size=   26 STT_FUNC    ptpw_res_GetDeviceInfo
0x00008611 size=    8 STT_FUNC    ptpw_cmd_GetNumObjects
0x00008619 size=  234 STT_FUNC    ptpw_res_GetNumObjects
0x00008705 size=  108 STT_FUNC    ptpw_cmd_GetObject
0x00008771 size=  368 STT_FUNC    ptpw_dat_GetObject
0x000088e1 size=   26 STT_FUNC    ptpw_res_GetObject
0x000088fd size=  172 STT_FUNC    ptpw_cmd_GetObjectHandles
0x000089a9 size=  408 STT_FUNC    ptpw_dat_GetObjectHandles
0x00008b41 size=   26 STT_FUNC    ptpw_res_GetObjectHandles
0x00008b5b size=   32 STT_FUNC    ptpw_cmd_GetObjectInfo
0x00008b7b size=  130 STT_FUNC    ptpw_dat_GetObjectInfo
0x00008bfd size=   26 STT_FUNC    ptpw_res_GetObjectInfo
0x00008c19 size=  112 STT_FUNC    ptpw_cmd_GetPartialObject
0x00008c89 size=  456 STT_FUNC    ptpw_dat_GetPartialObject
0x00008e51 size=   56 STT_FUNC    ptpw_res_GetPartialObject
0x00008e89 size=   78 STT_FUNC    ptpw_cmd_GetStorageIDs
0x00008ed7 size=  120 STT_FUNC    ptpw_dat_GetStorageIDs
0x00008f4f size=   26 STT_FUNC    ptpw_res_GetStorageIDs
0x00008f69 size=   32 STT_FUNC    ptpw_cmd_GetStorageInfo
0x00008f89 size=  126 STT_FUNC    ptpw_dat_GetStorageInfo
0x00009007 size=   26 STT_FUNC    ptpw_res_GetStorageInfo
0x00009021 size=  108 STT_FUNC    ptpw_cmd_GetThumb
0x0000908d size=  388 STT_FUNC    ptpw_dat_GetThumb
0x00009211 size=   26 STT_FUNC    ptpw_res_GetThumb
0x0000922b size=    8 STT_FUNC    ptpw_cmd_OpenSession
0x00009233 size=  140 STT_FUNC    ptpw_res_OpenSession
0x000093e5 size=  144 STT_FUNC    ptpw_fwrap_InitWrapper
0x00009475 size=  124 STT_FUNC    ptpw_fwrap_FinWrapper
0x000094f1 size=   44 STT_FUNC    ptpw_fwrap_GetStorageInfo
0x0000951d size=   24 STT_FUNC    ptpw_fwrap_DirGetObjMinMaxNum
0x00009535 size=   20 STT_FUNC    ptpw_fwrap_DirGetObjectCount
0x00009549 size=   76 STT_FUNC    ptpw_fwrap_ObjGetObjectInfo
0x00009595 size=   20 STT_FUNC    ptpw_fwrap_ObjGetObjectType
0x000095a9 size=  220 STT_FUNC    ptpw_fwrap_GetObjectPath
0x00009685 size=   56 STT_FUNC    ptpw_fwrap_GetObjectProperty
0x000096bd size=  160 STT_FUNC    ptpw_fwrap_SeekAndReadFile
0x0000975d size=   64 STT_FUNC    ptpw_fwrap_ParseExif
0x0000979d size=   64 STT_FUNC    ptpw_fwrap_Open
0x000097dd size=   24 STT_FUNC    ptpw_fwrap_Close
0x000097f5 size=   36 STT_FUNC    ptpw_fwrap_Read
0x00009819 size=   68 STT_FUNC    ptpw_fwrap_Seek
0x0000985d size=   16 STT_FUNC    ptpw_fwrap_SetCurrentDrive
0x0000986d size=    0 STT_FUNC    _fini
0x000148ec size=    0 STT_NOTYPE  __bss_start
0x000148ec size=    0 STT_NOTYPE  __bss_start__
0x000148ec size=    0 STT_NOTYPE  _edata
0x000148f4 size=    4 STT_OBJECT  gh_pfw_alloc
0x0001490c size=    8 STT_OBJECT  ptpw_event_tbl
0x00014914 size=   20 STT_OBJECT  ptpw_operation_tbl
0x00034a10 size=   16 STT_OBJECT  pb_dbg
0x00034a20 size=  544 STT_OBJECT  ag_pfw_alloc_buf
0x00034c40 size=  204 STT_OBJECT  ptpm
0x00034d0c size=    0 STT_NOTYPE  __bss_end__
0x00034d0c size=    0 STT_NOTYPE  __end__
0x00034d0c size=    0 STT_NOTYPE  _bss_end__
0x00034d0c size=    0 STT_NOTYPE  _end
```

</details>

### 1.4 `libInfraPtpControl.so`（81,576 B）

- **`DT_NEEDED` (7)**：`libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1`
- **关键导入**：`Backup_get_datasize`, `Backup_read`, `Backup_write`, `PTPT_*_ip`, `ptp_make_dat_header_packet`, `ptp_make_res_packet_noparam`, `usb_still_register_gadget`, `usb_still_unregister_gadget`
- **全部 `.dynsym STB_GLOBAL` 导出符号（310 个）**：

<details>
<summary>展开 libInfraPtpControl.so 全部 310 个 STB_GLOBAL 导出符号</summary>

```text
0x00008749 size=    0 STT_FUNC    _init
0x00009b05 size=   14 STT_FUNC    InfraPtpControl_Init
0x00009b13 size=   14 STT_FUNC    InfraPtpControl_Exit
0x00009b85 size=   12 STT_FUNC    PTPT_register_callback
0x00009b91 size=   12 STT_FUNC    PTPT_unregister_callback
0x00009b9d size=   88 STT_FUNC    PTPT_init
0x00009bf5 size=   60 STT_FUNC    PTPT_init2
0x00009c31 size=   52 STT_FUNC    PTPT_fin
0x00009c65 size=  108 STT_FUNC    PTPT_open
0x00009cd1 size=   64 STT_FUNC    PTPT_close
0x00009d11 size=   92 STT_FUNC    PTPT_get_buffer
0x00009d6d size=   56 STT_FUNC    PTPT_free_buffer
0x00009da5 size=   96 STT_FUNC    PTPT_send_data
0x00009e05 size=   92 STT_FUNC    PTPT_recv_data
0x00009e61 size=   56 STT_FUNC    PTPT_send_event
0x00009e99 size=   44 STT_FUNC    PTPT_set_payloadsize
0x00009ec5 size=   32 STT_FUNC    PTPT_set_payloadsize_with_divide
0x00009ee5 size=   36 STT_FUNC    PTPT_set_status
0x00009f09 size=   36 STT_FUNC    PTPT_set_error
0x00009f2d size=   24 STT_FUNC    PTPT_EE_isCbRegistered
0x00009f45 size=   40 STT_FUNC    PTPT_EE_isProcessingEE
0x00009f6d size=   32 STT_FUNC    PTPT_EE_init
0x00009f8d size=   32 STT_FUNC    PTPT_EE_fin
0x00009fad size=   40 STT_FUNC    PTPT_EE_send_data
0x00009fd5 size=   52 STT_FUNC    PTPT_EE_end
0x0000a009 size=   40 STT_FUNC    PTPT_EE_event_cb
0x0000a031 size=   32 STT_FUNC    PTPT_set_pairing_mode
0x0000a051 size=   32 STT_FUNC    PTPT_respond_for_pairing_request
0x0000a071 size=   32 STT_FUNC    PTPT_get_pairing_info
0x0000a519 size=   20 STT_FUNC    PTPT_register_callback_usb
0x0000a52d size=   20 STT_FUNC    PTPT_unregister_callback_usb
0x0000a541 size=   56 STT_FUNC    PTPT_init_usb
0x0000a579 size=   56 STT_FUNC    PTPT_init_remote
0x0000a5b1 size=   32 STT_FUNC    PTPT_fin_usb
0x0000a5d1 size=  236 STT_FUNC    PTPT_open_usb
0x0000a6bd size=  320 STT_FUNC    PTPT_open_remote
0x0000a7fd size=  104 STT_FUNC    PTPT_close_usb
0x0000a865 size=   48 STT_FUNC    PTPT_get_buffer_usb
0x0000a895 size=   24 STT_FUNC    PTPT_free_buffer_usb
0x0000a8ad size=   32 STT_FUNC    PTPT_send_data_usb
0x0000a8cd size=   32 STT_FUNC    PTPT_recv_data_usb
0x0000a8ed size=   28 STT_FUNC    PTPT_send_event_usb
0x0000a909 size=   44 STT_FUNC    PTPT_set_status_usb
0x0000a935 size=   68 STT_FUNC    PTPT_set_error_usb
0x0000a979 size=  156 STT_FUNC    PTPT_close_remote
0x0000aa15 size=  104 STT_FUNC    PTPT_EE_send_data_usb
0x0000aa7d size=   36 STT_FUNC    PTPT_EE_end_usb
0x0000ac0d size=   14 STT_FUNC    _ZN12PtptIpRemote11StartThreadEv
0x0000ac1b size=   16 STT_FUNC    _ZN12PtptIpRemote10StopThreadEv
0x0000ac2b size=  118 STT_FUNC    _ZN12PtptIpRemote19AllocTransferBufferEv
0x0000aca1 size=   64 STT_FUNC    _ZN12PtptIpRemoteC1EPc
0x0000aca1 size=   64 STT_FUNC    _ZN12PtptIpRemoteC2EPc
0x0000ace1 size=   40 STT_FUNC    _ZN12PtptIpRemote18FreeTransferBufferEv
0x0000ad09 size=   26 STT_FUNC    _ZN12PtptIpRemoteD1Ev
0x0000ad09 size=   26 STT_FUNC    _ZN12PtptIpRemoteD2Ev
0x0000ad23 size=   46 STT_FUNC    _ZN12PtptIpRemote16ExecRecvDataProcEPhi
0x0000ad51 size=   44 STT_FUNC    _ZN12PtptIpRemote16ExecSendDataProcEPhS0_i
0x0000ad7d size=   14 STT_FUNC    _ZN12PtptIpRemote17ExecSendEventProcEPhi
0x0000ad8b size=   24 STT_FUNC    _ZN12PtptIpRemote14SetPayloadSizeEy
0x0000ada3 size=   32 STT_FUNC    _ZN12PtptIpRemote24SetPayloadSizeWithDivideEy
0x0000adc3 size=   14 STT_FUNC    _ZN12PtptIpRemote14SetPairingModeE17PTPT_PAIRING_MODE
0x0000add1 size=   14 STT_FUNC    _ZN12PtptIpRemote19SetPairingNecessityE22PTPT_PAIRING_NECESSITY
0x0000addf size=   14 STT_FUNC    _ZN12PtptIpRemote24RespondForPairingRequestE21PTPT_PAIRING_RESPONSE
0x0000aded size=   14 STT_FUNC    _ZN12PtptIpRemote14GetPairingInfoEP17PTPT_PAIRING_INFO
0x0000adfb size=   14 STT_FUNC    _ZN12PtptIpRemote13CancelPairingEv
0x0000ae09 size=   14 STT_FUNC    _ZN12PtptIpRemote14SetOptionFlagsEj
0x0000ae17 size=   12 STT_FUNC    _ZN12PtptIpRemote25GetTransferBufferVirtAddrEv
0x0000ae23 size=    8 STT_FUNC    _ZN12PtptIpRemote24GetTransferBufferPhyAddrEv
0x0000ae2b size=   18 STT_FUNC    _ZN12PtptIpRemote21GetTransferBufferSizeEv
0x0000ae3d size=   26 STT_FUNC    _ZN8PtptIpEe9PtpSendCbEPhii
0x0000af59 size=   90 STT_FUNC    _ZN8PtptIpEeC1Ev
0x0000af59 size=   90 STT_FUNC    _ZN8PtptIpEeC2Ev
0x0000afb3 size=   58 STT_FUNC    _ZN8PtptIpEeD1Ev
0x0000afb3 size=   58 STT_FUNC    _ZN8PtptIpEeD2Ev
0x0000afed size=   56 STT_FUNC    _ZN8PtptIpEe11PictureDataEPNS_10st_ee_infoE
0x0000b025 size=   56 STT_FUNC    _ZN8PtptIpEe19PictureExtendedInfoEPNS_10st_ee_infoE
0x0000b05d size=  156 STT_FUNC    _ZN8PtptIpEe15PictureResponseEPNS_10st_ee_infoE
0x0000b0f9 size=  154 STT_FUNC    _ZN8PtptIpEe10MmapEEJpegEPPhjj
0x0000b195 size=  260 STT_FUNC    _ZN8PtptIpEe13PictureHeaderEPNS_10st_ee_infoE
0x0000b299 size=   88 STT_FUNC    _ZN8PtptIpEe11PictureSendEPNS_10st_ee_infoE
0x0000b3f1 size=    6 STT_FUNC    _ZN15PtptIpEeDmmAcsrC1Ev
0x0000b3f1 size=    6 STT_FUNC    _ZN15PtptIpEeDmmAcsrC2Ev
0x0000b3f7 size=    6 STT_FUNC    _ZN15PtptIpEeDmmAcsrD1Ev
0x0000b3f7 size=    6 STT_FUNC    _ZN15PtptIpEeDmmAcsrD2Ev
0x0000b3fd size=  232 STT_FUNC    _ZN15PtptIpEeDmmAcsr14pvtDmmOpenUnitEP10dmm_extentj
0x0000b4e5 size=  184 STT_FUNC    _ZN15PtptIpEeDmmAcsr15pvtDmmCloseUnitEj
0x0000b59d size=   46 STT_FUNC    _ZN15PtptIpEeDmmAcsr9pubMunmapEPvjj
0x0000b5cd size=  212 STT_FUNC    _ZN15PtptIpEeDmmAcsr18pvtDmmAllocUnitSubEjtPjPPvS0_
0x0000b6a1 size=   22 STT_FUNC    _ZN15PtptIpEeDmmAcsr15pubDmmAllocUnitEjPj
0x0000b6b9 size=  208 STT_FUNC    _ZN15PtptIpEeDmmAcsr17pvtDmmFreeUnitSubEjt
0x0000b789 size=   14 STT_FUNC    _ZN15PtptIpEeDmmAcsr14pubDmmFreeUnitEj
0x0000b799 size=   48 STT_FUNC    _ZN15PtptIpEeDmmAcsr13pvtDevMemOpenEPi
0x0000b7c9 size=   24 STT_FUNC    _ZN15PtptIpEeDmmAcsr14pvtDevMemCloseEi
0x0000b7e1 size=  212 STT_FUNC    _ZN15PtptIpEeDmmAcsr7pubMmapEPPvS1_PjS2_j
0x0000b9f9 size=   48 STT_FUNC    _Z21_ptpt_close_ip_remotev
0x0000ba29 size=   44 STT_FUNC    _Z25_ptpt_recv_data_ip_remotePhiPFvS_iiE
0x0000ba55 size=   18 STT_FUNC    PTPT_close_ip_remote
0x0000ba69 size=  144 STT_FUNC    PTPT_EE_send_data_ip_remote
0x0000bb49 size=   80 STT_FUNC    PTPT_get_pairing_info_ip_remote
0x0000bbad size=   80 STT_FUNC    PTPT_respond_for_pairing_request_ip_remote
0x0000bbfd size=   80 STT_FUNC    PTPT_set_pairing_necessity_ip_remote
0x0000bc4d size=   80 STT_FUNC    PTPT_set_pairing_mode_ip_remote
0x0000bc9d size=  100 STT_FUNC    PTPT_EE_end_ip_remote
0x0000bd01 size=   76 STT_FUNC    PTPT_set_payloadsize_with_divide_ip_remote
0x0000bd4d size=   76 STT_FUNC    PTPT_set_payloadsize_ip_remote
0x0000bd99 size=   76 STT_FUNC    PTPT_send_event_ip_remote
0x0000bde5 size=   88 STT_FUNC    PTPT_recv_data_ip_remote
0x0000be3d size=  108 STT_FUNC    PTPT_send_data_ip_remote
0x0000bea9 size=   96 STT_FUNC    PTPT_free_buffer_ip_remote
0x0000bf09 size=  148 STT_FUNC    PTPT_get_buffer_ip_remote
0x0000bf9d size=  168 STT_FUNC    PTPT_open_ip_remote
0x0000c045 size=  144 STT_FUNC    PTPT_fin_ip_remote
0x0000c0d5 size=  188 STT_FUNC    PTPT_init_ip_remote
0x0000c2ed size=   28 STT_FUNC    _ZN14PtptThreadBaseD1Ev
0x0000c2ed size=   28 STT_FUNC    _ZN14PtptThreadBaseD2Ev
0x0000c351 size=   20 STT_FUNC    _ZN14PtptThreadBaseD0Ev
0x0000c419 size=   72 STT_FUNC    _ZN14PtptThreadBaseC1Ev
0x0000c419 size=   72 STT_FUNC    _ZN14PtptThreadBaseC2Ev
0x0000c461 size=  164 STT_FUNC    _ZN14PtptThreadBase16WaitSendCompleteEi
0x0000c505 size=   14 STT_FUNC    _ZN14PtptThreadBase18IsAlreadyConnectedEv
0x0000c515 size=   92 STT_FUNC    _ZN14PtptThreadBase11SndAsyncMsgEPN3MWF6ObjMsgES2_j
0x0000c571 size=  104 STT_FUNC    _ZN14PtptThreadBase10SndSyncMsgEPN3MWF6ObjMsgES2_j
0x0000c5d9 size=  120 STT_FUNC    _ZN14PtptThreadBase14SendRestartEvtEv
0x0000c651 size=   36 STT_FUNC    _ZN14PtptThreadBase15ResetConnectionEv
0x0000c675 size=  256 STT_FUNC    _ZN14PtptThreadBase16SendConnectedEvtEi
0x0000c775 size=   42 STT_FUNC    _ZN14PtptThreadBase11read_backupEmPvi
0x0000c79f size=   38 STT_FUNC    _ZN14PtptThreadBase13ChangeToUtf16EPcS0_
0x0000c7c5 size=  112 STT_FUNC    _ZN14PtptThreadBase19ConvPipeDataToErrCdERKh
0x0000c835 size=  288 STT_FUNC    _ZN14PtptThreadBase11WriteSocketEiPhiiS0_
0x0000c955 size=  398 STT_FUNC    _ZN14PtptThreadBase10ReadSocketEiPhiij
0x0000cae3 size=  238 STT_FUNC    _ZN14PtptThreadBase12AcceptSocketEP11sockaddr_ini
0x0000cc25 size=   14 STT_FUNC    _ZN14PtptMainThread11GetMySocketEv
0x0000cc33 size=   16 STT_FUNC    _ZN14PtptMainThread15GetMyWakeupPipeEv
0x0000cc43 size=   16 STT_FUNC    _ZN14PtptMainThread15GetMyCancelPipeEv
0x0000cc53 size=   18 STT_FUNC    _ZN14PtptMainThread14WakeupDestPipeEPKc
0x0000cc65 size=   18 STT_FUNC    _ZN14PtptMainThread12WakeupMyPipeEPKc
0x0000cc77 size=   18 STT_FUNC    _ZN14PtptMainThread14CancelDestPipeEPKc
0x0000cc89 size=   18 STT_FUNC    _ZN14PtptMainThread12CancelMyPipeEPKc
0x0000cdd9 size=  176 STT_FUNC    _ZN14PtptMainThreadD1Ev
0x0000cdd9 size=  176 STT_FUNC    _ZN14PtptMainThreadD2Ev
0x0000ce89 size=   20 STT_FUNC    _ZN14PtptMainThreadD0Ev
0x0000ce9d size=  120 STT_FUNC    _ZN14PtptMainThread11StartThreadEv
0x0000cf15 size=  296 STT_FUNC    _ZN14PtptMainThread10StopThreadEv
0x0000d03d size=  432 STT_FUNC    _ZN14PtptMainThreadC1EjPcj
0x0000d03d size=  432 STT_FUNC    _ZN14PtptMainThreadC2EjPcj
0x0000d1ed size=   90 STT_FUNC    _ZN14PtptMainThread10ReqRecvMsgEv
0x0000d247 size=   90 STT_FUNC    _ZN14PtptMainThread10ReqSendMsgEv
0x0000d2a1 size=   42 STT_FUNC    _ZN14PtptMainThread16ErrorProc4ThreadEji
0x0000d2cb size=  102 STT_FUNC    _ZN14PtptMainThread18SendCancelResponseEv
0x0000d331 size=  104 STT_FUNC    _ZN14PtptMainThread24CheckInitiatorConnectionEv
0x0000d399 size=   12 STT_FUNC    _ZN14PtptMainThread18OnWritePollTimeOutEv
0x0000d3a5 size=   28 STT_FUNC    _ZN14PtptMainThread17OnReadPollTimeOutEv
0x0000d3c1 size=   16 STT_FUNC    _ZN14PtptMainThread17ExecSendEventProcEPhi
0x0000d3fd size=   44 STT_FUNC    _ZN14PtptMainThread22IsDivDataStatusEqualtoEh
0x0000d429 size=   34 STT_FUNC    _ZN14PtptMainThread14IsTotalSizeSetEv
0x0000d44b size=   36 STT_FUNC    _ZN14PtptMainThread16GetTotalSendSizeEv
0x0000d46f size=   52 STT_FUNC    _ZN14PtptMainThread15GetSocketBufferEPPhS1_Pj
0x0000d4a3 size=   34 STT_FUNC    _ZN14PtptMainThread16SetDivDataStatusEh
0x0000d4c5 size=   34 STT_FUNC    _ZN14PtptMainThread15SetTotalSizeSetEb
0x0000d4e7 size=   36 STT_FUNC    _ZN14PtptMainThread16SetTotalSendSizeEy
0x0000d50b size= 1254 STT_FUNC    _ZN14PtptMainThread12SendSockDataEv
0x0000d9f1 size=   48 STT_FUNC    _ZN14PtptMainThread15SetSocketBufferENS_15socket_buffer_tE
0x0000da21 size= 1224 STT_FUNC    _ZN14PtptMainThread12RecvSockDataEv
0x0000dee9 size=   66 STT_FUNC    _ZN14PtptMainThread10ProcessMsgEj
0x0000df2b size=  184 STT_FUNC    _ZN14PtptMainThread10PtptThreadEv
0x0000dfe3 size=   12 STT_FUNC    _ZN14PtptMainThread5EntryEPv
0x0000dfef size=    6 STT_FUNC    _ZN13PtptEvtThread18OnWritePollTimeOutEv
0x0000e03d size=   14 STT_FUNC    _ZN13PtptEvtThread11GetMySocketEv
0x0000e04b size=   16 STT_FUNC    _ZN13PtptEvtThread15GetMyWakeupPipeEv
0x0000e05b size=   16 STT_FUNC    _ZN13PtptEvtThread15GetMyCancelPipeEv
0x0000e06b size=   18 STT_FUNC    _ZN13PtptEvtThread14WakeupDestPipeEPKc
0x0000e07d size=   18 STT_FUNC    _ZN13PtptEvtThread12WakeupMyPipeEPKc
0x0000e08f size=   18 STT_FUNC    _ZN13PtptEvtThread14CancelDestPipeEPKc
0x0000e0a1 size=   18 STT_FUNC    _ZN13PtptEvtThread12CancelMyPipeEPKc
0x0000e0b5 size=   36 STT_FUNC    _ZN13PtptEvtThreadD1Ev
0x0000e0b5 size=   36 STT_FUNC    _ZN13PtptEvtThreadD2Ev
0x0000e0d9 size=   20 STT_FUNC    _ZN13PtptEvtThreadD0Ev
0x0000e1c9 size=   84 STT_FUNC    _ZN13PtptEvtThread11StartThreadEv
0x0000e21d size=  128 STT_FUNC    _ZN13PtptEvtThread10StopThreadEv
0x0000e29d size=   26 STT_FUNC    _ZN13PtptEvtThread17OnReadPollTimeOutEv
0x0000e2b9 size=   84 STT_FUNC    _ZN13PtptEvtThreadC1EP19PtptSocketContainerP19PtptCallBackWrapperP12PtptPipeAcsrN14PtptThreadBase11osal_qids_tE
0x0000e2b9 size=   84 STT_FUNC    _ZN13PtptEvtThreadC2EP19PtptSocketContainerP19PtptCallBackWrapperP12PtptPipeAcsrN14PtptThreadBase11osal_qids_tE
0x0000e30d size=  122 STT_FUNC    _ZN13PtptEvtThread14AddSendSockEvtEPN3MWF6ObjMsgEPhi
0x0000e389 size=  120 STT_FUNC    _ZN13PtptEvtThread10ReqSendMsgEPhi
0x0000e401 size=   72 STT_FUNC    _ZN13PtptEvtThread16ErrorProc4ThreadEji
0x0000e449 size=  226 STT_FUNC    _ZN13PtptEvtThread11SendSockEvtEv
0x0000e52b size=   94 STT_FUNC    _ZN13PtptEvtThread16SendProbeRequestEv
0x0000e589 size=   64 STT_FUNC    _ZN13PtptEvtThread10ProcessMsgEj
0x0000e5c9 size=   32 STT_FUNC    _ZN13PtptEvtThread15FreeSendSockEvtEPN3MWF6ObjMsgE
0x0000e5e9 size=   38 STT_FUNC    _ZN13PtptEvtThread13FreeEvtCmdMsgEPN3MWF6ObjMsgE
0x0000e60f size=  118 STT_FUNC    _ZN13PtptEvtThread11ReqRecvDataEv
0x0000e685 size=  360 STT_FUNC    _ZN13PtptEvtThread11RecvSockEvtEv
0x0000e7ed size=  182 STT_FUNC    _ZN13PtptEvtThread8WaitPipeEv
0x0000e8a3 size=   50 STT_FUNC    _ZN13PtptEvtThread11ProcessWaitEv
0x0000e8d5 size=  236 STT_FUNC    _ZN13PtptEvtThread10PtptThreadEv
0x0000e9c1 size=   12 STT_FUNC    _ZN13PtptEvtThread5EntryEPv
0x0000eacd size=    6 STT_FUNC    _ZN19PtptSocketContainerD1Ev
0x0000eacd size=    6 STT_FUNC    _ZN19PtptSocketContainerD2Ev
0x0000ead3 size=    8 STT_FUNC    _ZN19PtptSocketContainer15GetListenSocketEv
0x0000eadb size=   42 STT_FUNC    _ZN19PtptSocketContainer11read_backupEmPvi
0x0000eb05 size=   92 STT_FUNC    _ZN19PtptSocketContainer17InitTimeoutValuesEv
0x0000eb61 size=   82 STT_FUNC    _ZN19PtptSocketContainerC1EPc
0x0000eb61 size=   82 STT_FUNC    _ZN19PtptSocketContainerC2EPc
0x0000ebe1 size=   68 STT_FUNC    _ZN19PtptSocketContainer15GetTimeoutValueENS_14timeout_type_tE
0x0000ec25 size=   58 STT_FUNC    _ZN19PtptSocketContainer14ShutdownSocketEv
0x0000ec5f size=   86 STT_FUNC    _ZN19PtptSocketContainer8FinalizeEv
0x0000ecb5 size=  234 STT_FUNC    _ZN19PtptSocketContainer10InitializeEj
0x0000ed9f size=   32 STT_FUNC    _ZN19PtptSocketContainer12GetEvtSocketEv
0x0000edbf size=   32 STT_FUNC    _ZN19PtptSocketContainer13GetDataSocketEv
0x0000eddf size=   32 STT_FUNC    _ZN19PtptSocketContainer19GetConnectionNumberEv
0x0000edff size=   52 STT_FUNC    _ZN19PtptSocketContainer15IsSocketEnabledEv
0x0000ee33 size=   98 STT_FUNC    _ZN19PtptSocketContainer16UnregisterSocketEv
0x0000ee95 size=   88 STT_FUNC    _ZN19PtptSocketContainer14RegisterSocketEii
0x0000eeed size=   32 STT_FUNC    _ZN19PtptSocketContainer19SetConnectionNumberEj
0x0000ef39 size=   10 STT_FUNC    _ZN19PtptCallBackWrapperC1Ev
0x0000ef39 size=   10 STT_FUNC    _ZN19PtptCallBackWrapperC2Ev
0x0000ef43 size=    6 STT_FUNC    _ZN19PtptCallBackWrapperD1Ev
0x0000ef43 size=    6 STT_FUNC    _ZN19PtptCallBackWrapperD2Ev
0x0000ef49 size=   32 STT_FUNC    _ZN19PtptCallBackWrapper17RegistTransportCbEPK21_ptpt_ip_transport_cb
0x0000ef69 size=   32 STT_FUNC    _ZN19PtptCallBackWrapper19UnregistTransportCbEv
0x0000ef89 size=   64 STT_FUNC    _ZN19PtptCallBackWrapper9OnReadCmpEPvii
0x0000efc9 size=   64 STT_FUNC    _ZN19PtptCallBackWrapper10OnWriteCmpEPvii
0x0000f009 size=   48 STT_FUNC    _ZN19PtptCallBackWrapper8OnCancelEv
0x0000f039 size=   48 STT_FUNC    _ZN19PtptCallBackWrapper11OnConnectedEv
0x0000f069 size=   48 STT_FUNC    _ZN19PtptCallBackWrapper16OnTransportErrorEv
0x0000f413 size=   86 STT_FUNC    _ZN12PtptPipeAcsr7GetPipeEii
0x0000f469 size=   30 STT_FUNC    _ZN12PtptPipeAcsr9WritePipeEiPKc
0x0000f487 size=   14 STT_FUNC    _ZN12PtptPipeAcsr11GetReadPipeEi
0x0000f533 size=   96 STT_FUNC    _ZN12PtptPipeAcsr8FinalizeEv
0x0000f595 size=   48 STT_FUNC    _ZN12PtptPipeAcsrC1Ev
0x0000f595 size=   48 STT_FUNC    _ZN12PtptPipeAcsrC2Ev
0x0000f5e9 size=   48 STT_FUNC    _ZN12PtptPipeAcsrD1Ev
0x0000f5e9 size=   48 STT_FUNC    _ZN12PtptPipeAcsrD2Ev
0x0000f619 size=   20 STT_FUNC    _ZN12PtptPipeAcsrD0Ev
0x0000f813 size=  242 STT_FUNC    _ZN12PtptPipeAcsr10InitializeEv
0x0000f94d size=   10 STT_FUNC    _ZN17PtptConnMgrThread15GetMyCancelPipeEv
0x0000fa85 size=   18 STT_FUNC    _ZN17PtptConnMgrThread12CancelMyPipeEPKc
0x0000fb7d size=   40 STT_FUNC    _ZN17PtptConnMgrThread13TimerCallbackEPPvS0_
0x0000fba5 size=  216 STT_FUNC    _ZN17PtptConnMgrThread23receiveInitEventRequestEv
0x0000fd11 size=   80 STT_FUNC    _ZN17PtptConnMgrThread10CONV_ERRCDEi
0x0000fd61 size=   32 STT_FUNC    _ZN17PtptConnMgrThread16getNextProcIndexENS_9ProcErrCdEj
0x0000fd81 size=  116 STT_FUNC    _ZN17PtptConnMgrThread10PtptThreadEv
0x0000fdf5 size=   12 STT_FUNC    _ZN17PtptConnMgrThread5EntryEPv
0x0000fe01 size=   58 STT_FUNC    _ZN17PtptConnMgrThread12acceptSocketERi
0x0000fe5d size=   40 STT_FUNC    _ZN17PtptConnMgrThread19notifyConnectionEvtEv
0x0000fe85 size=   42 STT_FUNC    _ZN17PtptConnMgrThread21isValidConnectionDestEPKh
0x0000feaf size=  220 STT_FUNC    _ZN17PtptConnMgrThread25receiveInitCommandRequestEv
0x0000ff8b size=   32 STT_FUNC    _ZN17PtptConnMgrThread16releaseTmpSocketERi
0x0000ffab size=   40 STT_FUNC    _ZN17PtptConnMgrThread23setTmpSocketToContainerEv
0x0000ffd3 size=  264 STT_FUNC    _ZN17PtptConnMgrThread16sendInitEventAckEv
0x000100db size=   14 STT_FUNC    _ZN17PtptConnMgrThread19respondInitEventAckEv
0x000100e9 size=  290 STT_FUNC    _ZN17PtptConnMgrThread12sendInitFailEj
0x0001020b size=  240 STT_FUNC    _ZN17PtptConnMgrThread18convertUtf16ToUtf8EPhjPtj
0x000102fd size=   60 STT_FUNC    _ZN17PtptConnMgrThread22sndSyncMsgToNetDevInfoEPv
0x00010339 size=  132 STT_FUNC    _ZN17PtptConnMgrThread18getDeviceUniqueValERA6_h
0x000103bd size=  484 STT_FUNC    _ZN17PtptConnMgrThread18sendInitCommandAckEv
0x000105a1 size=   92 STT_FUNC    _ZN17PtptConnMgrThread24initPairedDeviceGuidListEv
0x000105fd size=  164 STT_FUNC    _ZN17PtptConnMgrThreadC1EP19PtptSocketContainerP19PtptCallBackWrapperP12PtptPipeAcsrN14PtptThreadBase11osal_qids_tE
0x000105fd size=  164 STT_FUNC    _ZN17PtptConnMgrThreadC2EP19PtptSocketContainerP19PtptCallBackWrapperP12PtptPipeAcsrN14PtptThreadBase11osal_qids_tE
0x000106a1 size=   58 STT_FUNC    _ZN17PtptConnMgrThread21isAlreadyPairedDeviceE9PTPT_GUID
0x000106db size=   18 STT_FUNC    _ZN17PtptConnMgrThread18isPairingNecessaryEv
0x000106ed size=   20 STT_FUNC    _ZN17PtptConnMgrThread15isPairingModeOnEv
0x00010701 size=  168 STT_FUNC    _ZN17PtptConnMgrThread26sendPairingDeviceDetectionEPh
0x000107a9 size=  164 STT_FUNC    _ZN17PtptConnMgrThread19waitPairingResponseEPhP21PTPT_PAIRING_RESPONSE
0x0001084d size=  210 STT_FUNC    _ZN17PtptConnMgrThread17sendPairingResultEhPh
0x0001091f size=   58 STT_FUNC    _ZN17PtptConnMgrThread33sendResponseForInitCommandRequestEj
0x00010959 size=   20 STT_FUNC    _ZN17PtptConnMgrThread20setPairingDeviceGuidEPKh
0x0001096d size=  558 STT_FUNC    _ZN17PtptConnMgrThread21respondInitCommandAckEv
0x00010b9d size=  220 STT_FUNC    _ZN17PtptConnMgrThread6UtimerC1EyPFvPPvS1_ES1_
0x00010b9d size=  220 STT_FUNC    _ZN17PtptConnMgrThread6UtimerC2EyPFvPPvS1_ES1_
0x00010c79 size=  160 STT_FUNC    _ZN17PtptConnMgrThread11StartThreadEv
0x00010d19 size=  128 STT_FUNC    _ZN17PtptConnMgrThread6UtimerD1Ev
0x00010d19 size=  128 STT_FUNC    _ZN17PtptConnMgrThread6UtimerD2Ev
0x00010d99 size=  136 STT_FUNC    _ZN17PtptConnMgrThread10StopThreadEv
0x00010e21 size=   46 STT_FUNC    _ZN17PtptConnMgrThread6Utimer5startEv
0x00010e51 size=   68 STT_FUNC    _ZN17PtptConnMgrThread6Utimer4stopEv
0x00010e95 size=  204 STT_FUNC    _ZN17PtptConnMgrThread17procWaitInitEventEv
0x00010f61 size=  156 STT_FUNC    _ZN17PtptConnMgrThread19procWaitInitCommandEv
0x0001103d size=  104 STT_FUNC    _ZN17PtptConnMgrThread33writePairedDeviceGuidListToBackupEv
0x000110a5 size=   52 STT_FUNC    _ZN17PtptConnMgrThreadD1Ev
0x000110a5 size=   52 STT_FUNC    _ZN17PtptConnMgrThreadD2Ev
0x000110d9 size=   20 STT_FUNC    _ZN17PtptConnMgrThreadD0Ev
0x00011101 size=  146 STT_FUNC    _ZN17PtptConnMgrThread13CancelPairingEv
0x00011193 size=   44 STT_FUNC    _ZN17PtptConnMgrThread14GetPairingInfoEP17PTPT_PAIRING_INFO
0x000111bf size=  104 STT_FUNC    _ZN17PtptConnMgrThread24RespondForPairingRequestE21PTPT_PAIRING_RESPONSE
0x00011227 size=   32 STT_FUNC    _ZN17PtptConnMgrThread19SetPairingNecessityE22PTPT_PAIRING_NECESSITY
0x00011247 size=   38 STT_FUNC    _ZN17PtptConnMgrThread14SetPairingModeE17PTPT_PAIRING_MODE
0x0001126d size=    0 STT_FUNC    _fini
0x000112c4 size=   17 STT_OBJECT  _ZTS14PtptThreadBase
0x000112d5 size=   17 STT_OBJECT  _ZTS14PtptMainThread
0x0001132a size=   16 STT_OBJECT  _ZTS13PtptEvtThread
0x00011348 size=   15 STT_OBJECT  _ZTS12PtptPipeAcsr
0x000113ae size=   20 STT_OBJECT  _ZTS17PtptConnMgrThread
0x0001b050 size=    8 STT_OBJECT  _ZTI14PtptThreadBase
0x0001b058 size=   60 STT_OBJECT  _ZTV14PtptThreadBase
0x0001b098 size=   60 STT_OBJECT  _ZTV14PtptMainThread
0x0001b0d8 size=   12 STT_OBJECT  _ZTI14PtptMainThread
0x0001b0e4 size=   12 STT_OBJECT  _ZTI13PtptEvtThread
0x0001b0f0 size=   60 STT_OBJECT  _ZTV13PtptEvtThread
0x0001b130 size=   16 STT_OBJECT  _ZTV12PtptPipeAcsr
0x0001b140 size=    8 STT_OBJECT  _ZTI12PtptPipeAcsr
0x0001b160 size=   12 STT_OBJECT  _ZTI17PtptConnMgrThread
0x0001b170 size=   60 STT_OBJECT  _ZTV17PtptConnMgrThread
0x0001b918 size=    0 STT_NOTYPE  __bss_start
0x0001b918 size=    0 STT_NOTYPE  __bss_start__
0x0001b918 size=    0 STT_NOTYPE  _edata
0x0001ba5c size=    0 STT_NOTYPE  __bss_end__
0x0001ba5c size=    0 STT_NOTYPE  __end__
0x0001ba5c size=    0 STT_NOTYPE  _bss_end__
0x0001ba5c size=    0 STT_NOTYPE  _end
```

</details>

### 1.5 `libInfraMtpServer.so`（171,296 B）

- **`DT_NEEDED` (9)**：`libptp.so`, `libUsbControl.so`, `libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1`
- **关键导入**：`Backup_get_datasize`, `Backup_read`, `PTPT_fin`, `PTPT_init`, `PTPT_set_payloadsize`, `PTP_fin`, `PTP_init`, `PTP_send_event`, `ptp_put_str`, `ptp_put_u8/u16/u32/u64`, `ptp_strlen`, `ptp_make_dat_header_packet` 等
- **`.rodata` 相关字符串**：`0x00026240: 'Sony Corporation'`
- **全部 `.dynsym STB_GLOBAL` 导出符号（292 个）**：

<details>
<summary>展开 libInfraMtpServer.so 全部 292 个 STB_GLOBAL 导出符号</summary>

```text
0x00009a3d size=    0 STT_FUNC    _init
0x0000aa75 size=   44 STT_FUNC    MtpServer_Init
0x0000aaa1 size=   12 STT_FUNC    MtpServer_Exit
0x0000ac25 size=  200 STT_FUNC    _ZN9MtpServer16Battery_level_cbEPvS0_
0x0000ae2f size=  196 STT_FUNC    _ZN9MtpServer17MsgId2EventId_MdrEj
0x0000aef5 size=   28 STT_FUNC    _ZN9MtpServer17MsgId2EventId_MtpEj
0x0000af11 size=  160 STT_FUNC    _ZN9MtpServer18MsgId2EventId_UctlEj
0x0000afb1 size=  146 STT_FUNC    _ZN9MtpServer22MsgId2EventId_NetbksrvEj
0x0000b045 size=   36 STT_FUNC    _ZN9MtpServer20MsgId2EventId_RemoteEj
0x0000b069 size=  600 STT_FUNC    _ZN9MtpServer17ExecRemoteProcCmdEPN3MWF6ObjMsgES2_
0x0000b2c1 size=  156 STT_FUNC    _ZN9MtpServer23UsbCtrl_regNotifyTargetEv
0x0000b35d size=  156 STT_FUNC    _ZN9MtpServer25UsbCtrl_unRegNotifyTargetEv
0x0000b3f9 size=   76 STT_FUNC    _ZN9MtpServer24send_msg_for_sync_threadEj
0x0000b445 size=   46 STT_FUNC    _ZN9MtpServer13DispatchEventEPN3MWF6ObjMsgE
0x0000b473 size=   66 STT_FUNC    _ZN9MtpServer10ProcessMsgEjPN3MWF6ObjMsgE
0x0000b4b5 size=  184 STT_FUNC    _ZN9MtpServer10ThreadMainEPv
0x0000b56d size=   12 STT_FUNC    _ZN9MtpServer5EntryEPv
0x0000b579 size=   10 STT_FUNC    _ZN9MtpServer12jobVbusOnEvtEPN3UFW3FsmEiPv
0x0000b583 size=   10 STT_FUNC    _ZN9MtpServer13jobVbusOffEvtEPN3UFW3FsmEiPv
0x0000b58d size=   10 STT_FUNC    _ZN9MtpServer12jobUnLoadEvtEPN3UFW3FsmEiPv
0x0000b597 size=   10 STT_FUNC    _ZN9MtpServer14jobUnLoadIPEvtEPN3UFW3FsmEiPv
0x0000b5a1 size=  128 STT_FUNC    _ZN9MtpServer17jobBatteryLevelCBEPN3UFW3FsmEiPv
0x0000b621 size=  344 STT_FUNC    _ZN9MtpServer17jobStartIPFuncCmdEPN3UFW3FsmEiPv
0x0000b779 size=   88 STT_FUNC    _ZN9MtpServer10jobPTPInitEPN3UFW3FsmEiPv
0x0000b7d1 size=   88 STT_FUNC    _ZN9MtpServer22jobPTPInitwithoutMediaEPN3UFW3FsmEiPv
0x0000b829 size=  268 STT_FUNC    _ZN9MtpServer17jobSendStoreAddedEPN3UFW3FsmEiPv
0x0000b935 size=   40 STT_FUNC    _ZN9MtpServer11jobSicdStopEPN3UFW3FsmEiPv
0x0000b95d size=   18 STT_FUNC    _ZN9MtpServer22EntryWaitConfigureFuncEPN3UFW3FsmEiPv
0x0000b96f size=   18 STT_FUNC    _ZN9MtpServer18EntryWaitStartFuncEPN3UFW3FsmEiPv
0x0000b981 size=   18 STT_FUNC    _ZN9MtpServer18EntryWaitSicdStartEPN3UFW3FsmEiPv
0x0000b993 size=   18 STT_FUNC    _ZN9MtpServer19EntryWaitTcpConnectEPN3UFW3FsmEiPv
0x0000b9a5 size=   18 STT_FUNC    _ZN9MtpServer18EntryActivateMtpIpEPN3UFW3FsmEiPv
0x0000b9b7 size=   18 STT_FUNC    _ZN9MtpServer15EntryWaitStopIpEPN3UFW3FsmEiPv
0x0000b9c9 size=   18 STT_FUNC    _ZN9MtpServer20EntryWaitStartRemoteEPN3UFW3FsmEiPv
0x0000b9db size=   18 STT_FUNC    _ZN9MtpServer19EntryWaitStopRemoteEPN3UFW3FsmEiPv
0x0000b9ed size=   18 STT_FUNC    _ZN9MtpServer22EntryWaitStopGadgetCmpEPN3UFW3FsmEiPv
0x0000b9ff size=   28 STT_FUNC    _ZN9MtpServer16jobStopIPFuncCmdEPN3UFW3FsmEiPv
0x0000ba1b size=   16 STT_FUNC    _ZN9MtpServer23GuardCheckTransportStopEPN3UFW3FsmEiPv
0x0000ba2b size=   24 STT_FUNC    _ZN9MtpServer23GuardCheckGadgetStopCmpEPN3UFW3FsmEiPv
0x0000ba45 size=  324 STT_FUNC    _ZN9MtpServer16jobStopRemoteCmdEPN3UFW3FsmEiPv
0x0000bb89 size=  112 STT_FUNC    _ZN9MtpServer27ParamCheck_PARAMID_FUNCTIONEPN3MWF6ObjMsgE
0x0000bbf9 size=   98 STT_FUNC    _ZN9MtpServer32ParamCheck_PARAMID_MEDIA_ID_LISTEPN3MWF6ObjMsgE
0x0000bc5b size=   76 STT_FUNC    _ZN9MtpServer29ParamCheck_CONFIGURE_FUNC_CMDEPN3MWF6ObjMsgE
0x0000bca9 size=  504 STT_FUNC    _ZN9MtpServer16ConfigureFuncCmdEPN3MWF6ObjMsgE
0x0000bea1 size=   28 STT_FUNC    _ZN9MtpServer23ChangeErrCdUsbCtrlToAPPEi
0x0000bebd size=   54 STT_FUNC    _ZN9MtpServer12SendAsyncCmdEPS_PN3MWF6ObjMsgES3_
0x0000bef3 size=   74 STT_FUNC    _ZN9MtpServer16SndMsgToOwnAsyncEPS_PN3MWF6ObjMsgEj
0x0000bf3d size=  456 STT_FUNC    _ZN9MtpServer20OsalSyncRcvMsgWifiCbEPvS0_
0x0000c105 size=  424 STT_FUNC    MtpServer_Destroy
0x0000c2ad size=  140 STT_FUNC    _ZN9MtpServer17SndMsgToUpperSyncEPS_PN3MWF6ObjMsgEjj
0x0000c339 size=  152 STT_FUNC    _ZN9MtpServer16jobStopRemoteCmpEPN3UFW3FsmEiPv
0x0000c3d1 size=  152 STT_FUNC    _ZN9MtpServer17jobStartRemoteCmpEPN3UFW3FsmEiPv
0x0000c469 size=  152 STT_FUNC    _ZN9MtpServer17jobUnavailableEvtEPN3UFW3FsmEiPv
0x0000c501 size=  152 STT_FUNC    _ZN9MtpServer18jobStopFuncCmp_ErrEPN3UFW3FsmEiPv
0x0000c599 size=  214 STT_FUNC    _ZN9MtpServer14jobStopFuncCmpEPN3UFW3FsmEiPv
0x0000c671 size=  112 STT_FUNC    _ZN9MtpServer20jobSendDeactivateEvtEPN3UFW3FsmEiPv
0x0000c6e1 size=  120 STT_FUNC    _ZN9MtpServer18jobSendActivateEvtEPN3UFW3FsmEiPv
0x0000c759 size=   36 STT_FUNC    _ZN9MtpServer22EntryActivateMtpRemoteEPN3UFW3FsmEiPv
0x0000c77d size=   36 STT_FUNC    _ZN9MtpServer16EntryActivateMtpEPN3UFW3FsmEiPv
0x0000c7a1 size=  152 STT_FUNC    _ZN9MtpServer19jobStartFuncCmp_ErrEPN3UFW3FsmEiPv
0x0000c839 size=  244 STT_FUNC    _ZN9MtpServer15jobStartFuncCmpEPN3UFW3FsmEiPv
0x0000c92d size=   78 STT_FUNC    _ZN9MtpServer15jobReqReconnectEPN3UFW3FsmEiPv
0x0000c97b size=   78 STT_FUNC    _ZN9MtpServer15jobReqChangeMSCEPN3UFW3FsmEiPv
0x0000c9c9 size=  118 STT_FUNC    _ZN9MtpServer13SndObjMsgSyncEPS_PN3MWF6ObjMsgEjj
0x0000ca3f size=   98 STT_FUNC    _ZN9MtpServer16jobStopIPFuncCmpEPN3UFW3FsmEiPv
0x0000caa1 size=  110 STT_FUNC    _ZN9MtpServer25jobNetworkDisconnectedEvtEPN3UFW3FsmEiPv
0x0000cb0f size=  200 STT_FUNC    _ZN9MtpServer24jobBackupFinishNotifyEvtEPN3UFW3FsmEiPv
0x0000cbd7 size=   70 STT_FUNC    _ZN9MtpServer23jobBackupStartNotifyEvtEPN3UFW3FsmEiPv
0x0000cc1d size=  406 STT_FUNC    _ZN9MtpServer22jobBackupTypeNotifyEvtEPN3UFW3FsmEiPv
0x0000cdb5 size=  408 STT_FUNC    _ZN9MtpServer17jobReqMediaRemainEPN3UFW3FsmEiPv
0x0000cf4d size=  128 STT_FUNC    _ZN9MtpServer17SndMsgToLowerSyncEPS_PN3MWF6ObjMsgEj
0x0000cfcd size=  108 STT_FUNC    _ZN9MtpServer14jobStopFuncCmdEPN3UFW3FsmEiPv
0x0000d039 size=  108 STT_FUNC    _ZN9MtpServer15jobStartFuncCmdEPN3UFW3FsmEiPv
0x0000d0a5 size=   60 STT_FUNC    _ZN9MtpServer16ChangeErrCdToAPPEN3MWF5ErrCdE
0x0000d0e1 size= 1004 STT_FUNC    _ZN9MtpServer16OsalSyncRcvMsgCbEPvS0_
0x0000d4cd size=  104 STT_FUNC    _ZN9MtpServer17Get_Pcapp_MediaIDEv
0x0000d751 size=   96 STT_FUNC    _ZN9MtpServerD1Ev
0x0000d751 size=   96 STT_FUNC    _ZN9MtpServerD2Ev
0x0000d7b1 size=   20 STT_FUNC    _ZN9MtpServerD0Ev
0x0000d7c5 size=  700 STT_FUNC    _ZN9MtpServerC1Ev
0x0000d7c5 size=  700 STT_FUNC    _ZN9MtpServerC2Ev
0x0000da81 size=  200 STT_FUNC    MtpServer_Create
0x0000e0e5 size=   84 STT_FUNC    _ZN9MtpServer10Init_m_mapEj
0x0000e139 size=  540 STT_FUNC    _ZN9MtpServer17jobStartRemoteCmdEPN3UFW3FsmEiPv
0x0000e355 size=  124 STT_FUNC    _ZN9MtpServer32GuardCheckPCappMountWithoutMediaEPN3UFW3FsmEiPv
0x0000e3d1 size=  320 STT_FUNC    _ZN9MtpServer20GuardCheckPCappMountEPN3UFW3FsmEiPv
0x0000e511 size=  572 STT_FUNC    _ZN9MtpServer17GuardCheckMediaIDEPN3UFW3FsmEiPv
0x0000e74d size=  360 STT_FUNC    _ZN9MtpServer12jobLoadIPEvtEPN3UFW3FsmEiPv
0x0000e8b5 size=  348 STT_FUNC    _ZN9MtpServer10jobLoadEvtEPN3UFW3FsmEiPv
0x0000ea11 size=  126 STT_FUNC    _ZN9MtpServer20jobMediaUnmountIPEvtEPN3UFW3FsmEiPv
0x0000ea8f size=  126 STT_FUNC    _ZN9MtpServer18jobMediaUnmountEvtEPN3UFW3FsmEiPv
0x0000eb0d size=  190 STT_FUNC    _ZN9MtpServer18jobMediaMountIPEvtEPN3UFW3FsmEiPv
0x0000ebcb size=  190 STT_FUNC    _ZN9MtpServer16jobMediaMountEvtEPN3UFW3FsmEiPv
0x0000ec89 size=  308 STT_FUNC    _ZN9MtpServer20jobPullOutMediaIPEvtEPN3UFW3FsmEiPv
0x0000edbd size=  308 STT_FUNC    _ZN9MtpServer18jobPullOutMediaEvtEPN3UFW3FsmEiPv
0x0000eef1 size=  228 STT_FUNC    _ZN9MtpServer19jobInsertMediaIPEvtEPN3UFW3FsmEiPv
0x0000efd5 size=  228 STT_FUNC    _ZN9MtpServer17jobInsertMediaEvtEPN3UFW3FsmEiPv
0x0000f0b9 size=  116 STT_FUNC    _ZN9MtpServer25jobFileSystemUnmountIPEvtEPN3UFW3FsmEiPv
0x0000f12d size=  116 STT_FUNC    _ZN9MtpServer23jobFileSystemUnmountEvtEPN3UFW3FsmEiPv
0x0000f1a1 size=  190 STT_FUNC    _ZN9MtpServer23jobFileSystemMountIPEvtEPN3UFW3FsmEiPv
0x0000f261 size=  372 STT_FUNC    _ZN9MtpServer21jobFileSystemMountEvtEPN3UFW3FsmEiPv
0x0000f3d5 size=  276 STT_FUNC    _ZN9MtpServer24GuardCheckTransportStartEPN3UFW3FsmEiPv
0x0000f541 size=  160 STT_FUNC    mtpw_cmd_OpenSession
0x0000f5e1 size=  140 STT_FUNC    mtpw_res_OpenSession
0x0000f66d size=    8 STT_FUNC    mtpw_cmd_CloseSession
0x0000f675 size=   92 STT_FUNC    mtpw_res_CloseSession
0x0000f6d1 size=   68 STT_FUNC    mtpw_ssnmgr_OpenSession
0x0000f715 size=   48 STT_FUNC    mtpw_ssnmgr_CloseSession
0x0000f745 size=   16 STT_FUNC    mtpw_ssnmgr_GetSessionID
0x0000f755 size=   36 STT_FUNC    mtpw_ssnmgr_InitManager
0x0000f779 size=   28 STT_FUNC    mtpw_ssnmgr_FinManager
0x0000f795 size=   48 STT_FUNC    mtpw_cmd_GetDeviceInfo
0x0000f7c5 size=  110 STT_FUNC    mtpw_dat_GetDeviceInfo
0x0000f833 size=   26 STT_FUNC    mtpw_res_GetDeviceInfo
0x0000f8c9 size=   72 STT_FUNC    mtpw_devmgr_GetDeviceVersion
0x0000f911 size=   48 STT_FUNC    mtpw_devmgr_check_valid_format
0x0000f941 size=   40 STT_FUNC    mtpw_devmgr_check_valid_device_property
0x0000f969 size=   40 STT_FUNC    read_backup
0x0000f991 size=  308 STT_FUNC    mtpw_devmgr_GetDevicePropValue
0x0000fac5 size=  560 STT_FUNC    mtpw_devmgr_GetDevicePropDesc
0x0000fcf5 size=  168 STT_FUNC    mtpw_devmgr_InitManager
0x0000fd9d size=   68 STT_FUNC    make_mtp_serial
0x0000fde1 size=  408 STT_FUNC    mtpw_devmgr_GetDeviceInfo
0x0000ff79 size=  248 STT_FUNC    mtpw_cmd_GetStorageIDs
0x00010071 size=  120 STT_FUNC    mtpw_dat_GetStorageIDs
0x000100e9 size=   32 STT_FUNC    mtpw_res_GetStorageIDs
0x00010109 size=   32 STT_FUNC    mtpw_cmd_GetStorageInfo
0x00010129 size=  126 STT_FUNC    mtpw_dat_GetStorageInfo
0x000101a7 size=   26 STT_FUNC    mtpw_res_GetStorageInfo
0x000101c1 size=   64 STT_FUNC    mtpw_strgmgr_InitManager
0x00010201 size=  112 STT_FUNC    mtpw_strgmgr_FinManager
0x00010271 size=   60 STT_FUNC    mtpw_strgmgr_GetStorageIDs
0x000102ad size=   96 STT_FUNC    _Z23mtpw_strgmgr_AddStorageiP14PTP_MEDIA_TYPEPj
0x0001030d size=   88 STT_FUNC    mtpw_strgmgr_RemoveStorage
0x00010365 size=   16 STT_FUNC    mtpw_strgmgr_GetStoreState
0x00010375 size=    8 STT_FUNC    mtpw_strgmgr_GetAllStoreState
0x0001037d size=  648 STT_FUNC    mtpw_strgmgr_GetStorageInfo
0x00010605 size=  224 STT_FUNC    mtpw_strgmgr_GetAVIndexID
0x000106e5 size=    8 STT_FUNC    mtpw_cmd_GetNumObjects
0x000106ed size=  284 STT_FUNC    mtpw_res_GetNumObjects
0x00010809 size=  180 STT_FUNC    mtpw_cmd_GetObjectHandles
0x000108bd size=  504 STT_FUNC    mtpw_dat_GetObjectHandles
0x00010ab5 size=   26 STT_FUNC    mtpw_res_GetObjectHandles
0x00010ad1 size=  116 STT_FUNC    mtpw_cmd_SetDevicePropValue
0x00010b45 size=  236 STT_FUNC    mtpw_dat_SetDevicePropValue
0x00010c31 size=   26 STT_FUNC    mtpw_res_SetDevicePropValue
0x00010c4d size=  244 STT_FUNC    mtpw_cmd_GetDevicePropDesc
0x00010d41 size=  110 STT_FUNC    mtpw_dat_GetDevicePropDesc
0x00010daf size=   26 STT_FUNC    mtpw_res_GetDevicePropDesc
0x00010dc9 size=   90 STT_FUNC    mtpw_cmd_GetDevicePropValue
0x00010e23 size=  110 STT_FUNC    mtpw_dat_GetDevicePropValue
0x00010e91 size=   26 STT_FUNC    mtpw_res_GetDevicePropValue
0x00011505 size= 1592 STT_FUNC    mtpw_objmgr_InitManager
0x00011b3d size=  456 STT_FUNC    mtpw_objmgr_FinManager
0x00011d05 size=   52 STT_FUNC    mtpw_objmgr_CancelOperation
0x00011d39 size=  256 STT_FUNC    mtpw_objmgr_GetObjectPropsSupported
0x00011e39 size=   56 STT_FUNC    mtpw_objmgr_ClearPartialObjectInfo
0x00011e71 size=  288 STT_FUNC    mtpw_objmgr_CheckObjectHandle
0x00011f91 size=   32 STT_FUNC    mtpw_objmgr_CheckPartialObjectHandle
0x00011fb1 size=  198 STT_FUNC    mtpw_objmgr_CheckParams
0x00012079 size=  364 STT_FUNC    mtpw_objmgr_check_valid_prop_code
0x00012a89 size= 1376 STT_FUNC    mtpw_objmgr_GetObjectPropDesc
0x00012fe9 size= 1980 STT_FUNC    mtpw_objmgr_GetObjectPropValue
0x000137a9 size=  376 STT_FUNC    mtpw_objmgr_GetNumofElements
0x00013921 size=17256 STT_FUNC    mtpw_objmgr_GetObjectPropList
0x00017c89 size= 4084 STT_FUNC    mtpw_objmgr_GetNumofElements_By_Root
0x00018c7d size= 3240 STT_FUNC    mtpw_objmgr_GetNumofElements_By_Association
0x00019925 size= 1976 STT_FUNC    mtpw_objmgr_GetNumofElements_By_All
0x0001a0e1 size=20548 STT_FUNC    mtpw_objmgr_GetObjectPropList_By_Root
0x0001f129 size= 8004 STT_FUNC    mtpw_objmgr_GetObjectPropList_Calcsize
0x0002106d size= 1952 STT_FUNC    mtpw_objmgr_GetNumObjects
0x0002180d size= 2684 STT_FUNC    mtpw_objmgr_GetSelectedFormatNum
0x00022289 size=  140 STT_FUNC    mtpw_objmgr_GetObjectHandles
0x00022315 size=  140 STT_FUNC    mtpw_objmgr_GetObjectHandles_By_Format
0x000223a1 size= 1972 STT_FUNC    mtpw_objmgr_GetObjectInfo
0x00022b55 size=  312 STT_FUNC    mtpw_objmgr_GetThumbSize_and_ThumbAddr
0x00022c8d size=   82 STT_FUNC    mtpw_objmgr_GetThumb
0x00022ce1 size=  644 STT_FUNC    mtpw_objmgr_GetObjectSize_and_ExtentNum
0x00022f65 size=  834 STT_FUNC    mtpw_objmgr_GetPartialSize_and_ExtentNum
0x000232a9 size=   96 STT_FUNC    mtpw_objmgr_GetBurstShotGroupNum
0x00023309 size=  908 STT_FUNC    mtpw_objmgr_GetBurstShot_OneGroupHandles
0x00023695 size=  136 STT_FUNC    mtpw_objmgr_PutBurstShot_OneGroupHandles
0x0002371d size=   44 STT_FUNC    _Z14GetPhysMemTypem
0x0002383d size= 1772 STT_FUNC    mtpw_objmgr_GetObject
0x00023f29 size= 1656 STT_FUNC    mtpw_objmgr_GetPartialObject
0x000245e1 size=  208 STT_FUNC    mtpw_cmd_GetObjectPropsSupported
0x000246b1 size=  110 STT_FUNC    mtpw_dat_GetObjectPropsSupported
0x0002471f size=   68 STT_FUNC    mtpw_res_GetObjectPropsSupported
0x00024763 size=  130 STT_FUNC    mtpw_cmd_GetObjectPropDesc
0x000247e5 size=  116 STT_FUNC    mtpw_dat_GetObjectPropDesc
0x00024859 size=   26 STT_FUNC    mtpw_res_GetObjectPropDesc
0x00024875 size=  132 STT_FUNC    mtpw_cmd_GetObjectPropValue
0x000248f9 size=  464 STT_FUNC    mtpw_dat_GetObjectPropValue
0x00024ac9 size=   26 STT_FUNC    mtpw_res_GetObjectPropValue
0x00024ae5 size=  184 STT_FUNC    mtpw_cmd_GetObjectPropList
0x00024b9d size=  784 STT_FUNC    mtpw_dat_GetObjectPropList
0x00024ead size=   26 STT_FUNC    mtpw_res_GetObjectPropList
0x00024ec7 size=   64 STT_FUNC    mtpw_cmd_GetObjectInfo
0x00024f07 size=  130 STT_FUNC    mtpw_dat_GetObjectInfo
0x00024f89 size=   26 STT_FUNC    mtpw_res_GetObjectInfo
0x00024fa5 size=  168 STT_FUNC    mtpw_cmd_GetObject
0x0002504d size=  524 STT_FUNC    mtpw_dat_GetObject
0x00025259 size=   26 STT_FUNC    mtpw_res_GetObject
0x00025275 size=  184 STT_FUNC    mtpw_cmd_GetThumb
0x0002532d size=  428 STT_FUNC    mtpw_dat_GetThumb
0x000254d9 size=   26 STT_FUNC    mtpw_res_GetThumb
0x000254f5 size=  168 STT_FUNC    mtpw_cmd_GetPartialObject
0x0002559d size=  640 STT_FUNC    mtpw_dat_GetPartialObject
0x0002581d size=   72 STT_FUNC    mtpw_res_GetPartialObject
0x00025865 size=  136 STT_FUNC    mtpw_cmd_SonyReqReconnect
0x000258ed size=   36 STT_FUNC    mtpw_res_SonyReqReconnect
0x000259c9 size=   40 STT_FUNC    mtpw_cmd_SonyDiExtCmd
0x000259f1 size=   44 STT_FUNC    mtpw_dat_SonyDiExtCmd
0x00025a1d size=   44 STT_FUNC    mtpw_res_SonyDiExtCmd
0x00025a49 size=   92 STT_FUNC    mtpw_cmd_SonyGetAVIndexID
0x00025aa5 size=   60 STT_FUNC    mtpw_dat_SonyGetAVIndexID
0x00025ae1 size=   26 STT_FUNC    mtpw_res_SonyGetAVIndexID
0x00025afb size=    8 STT_FUNC    mtpw_cmd_SonyGetBurstshotGroupNum
0x00025b03 size=  134 STT_FUNC    mtpw_res_SonyGetBurstshotGroupNum
0x00025b89 size=  128 STT_FUNC    mtpw_cmd_SonyGetBurstshotObjectHandles
0x00025c09 size=  260 STT_FUNC    mtpw_dat_SonyGetBurstshotObjectHandles
0x00025d0d size=   26 STT_FUNC    mtpw_res_SonyGetBurstshotObjectHandles
0x00025d31 size=  108 STT_FUNC    mtpw_gpsmgr_GetLogCount
0x00025d9d size=  244 STT_FUNC    mtpw_gpsmgr_GetLogProperties
0x00025e91 size=   72 STT_FUNC    mtpw_gpsmgr_GpsCallback
0x00025f01 size=   40 STT_FUNC    mtpw_brgmgr_InitManager
0x00025f29 size=   44 STT_FUNC    mtpw_brgmgr_FinManager
0x00025f55 size=   36 STT_FUNC    mtpw_brgmgr_RemoteReceiverProc_cmd
0x00025f79 size=   56 STT_FUNC    mtpw_brgmgr_RemoteReceiverProc_dat
0x00025fb1 size=   46 STT_FUNC    mtpw_brgmgr_RemoteReceiverProc_res
0x00025fe1 size=   56 STT_FUNC    mtpw_brgmgr_RemoteReceiverProc_evt
0x00026019 size=   48 STT_FUNC    mtpw_evt_StoreAdded
0x00026049 size=   60 STT_FUNC    mtpw_evt_StoreRemoved
0x00026085 size=   64 STT_FUNC    mtpw_evt_DevicePropChanged
0x000260c5 size=   48 STT_FUNC    wcmn_sem_cre
0x000260f5 size=   40 STT_FUNC    wcmn_sem_del
0x0002611d size=   24 STT_FUNC    wcmn_sem_lock
0x00026135 size=   24 STT_FUNC    wcmn_sem_unlock
0x00026159 size=    0 STT_FUNC    _fini
0x00026230 size=   11 STT_OBJECT  _ZTS9MtpServer
0x00028020 size=    8 STT_OBJECT  _ZTI9MtpServer
0x00028028 size=   16 STT_OBJECT  _ZTV9MtpServer
0x00028038 size=  272 STT_OBJECT  _ZN9MtpServer24evtTbl_wait_start_remoteE
0x00028148 size=  256 STT_OBJECT  _ZN9MtpServer27evtTbl_wait_stop_gadget_cmpE
0x00028248 size=  272 STT_OBJECT  _ZN9MtpServer22evtTbl_wait_start_funcE
0x00028358 size=  256 STT_OBJECT  _ZN9MtpServer23evtTbl_wait_tcp_connectE
0x00028458 size=  256 STT_OBJECT  _ZN9MtpServer26evtTbl_activate_mtp_remoteE
0x00028558 size=  208 STT_OBJECT  _ZN9MtpServer19evtTbl_wait_stop_ipE
0x00028628 size=  352 STT_OBJECT  _ZN9MtpServer22evtTbl_wait_sicd_startE
0x00028788 size=  240 STT_OBJECT  _ZN9MtpServer23evtTbl_wait_stop_remoteE
0x00028878 size=  320 STT_OBJECT  _ZN9MtpServer19evtTbl_activate_mtpE
0x000289b8 size=  448 STT_OBJECT  _ZN9MtpServer26evtTbl_wait_configure_funcE
0x00028b78 size=  304 STT_OBJECT  _ZN9MtpServer22evtTbl_activate_mtp_ipE
0x000293a0 size=   44 STT_OBJECT  _ZN9MtpServer10s_stateTblE
0x000293cc size=   32 STT_OBJECT  mtpw_event_tbl
0x000293ec size=  500 STT_OBJECT  mtpw_operation_tbl
0x000295e0 size=   44 STT_OBJECT  mtp_worker_info
0x0002960c size=   20 STT_OBJECT  mtpw_devm_pfc_table
0x00029790 size=    0 STT_NOTYPE  __bss_start
0x00029790 size=    0 STT_NOTYPE  __bss_start__
0x00029790 size=    0 STT_NOTYPE  _edata
0x00029794 size=    4 STT_OBJECT  g_use_content_type
0x00029798 size=    4 STT_OBJECT  g_load_content_type
0x0002979c size=    4 STT_OBJECT  g_mtp_gps_sync_qid
0x000297a0 size=   76 STT_OBJECT  mtp_pcapp_mediainfo
0x000297ec size=    4 STT_OBJECT  g_IS_DUAL
0x000297f0 size=    1 STT_OBJECT  g_mtp_current_transport
0x000297f8 size=    8 STT_OBJECT  g_mtp_mediasize
0x00029804 size=   76 STT_OBJECT  mediainfo
0x00029850 size=    4 STT_OBJECT  g_mtp_gps_async_qid
0x00029858 size=    8 STT_OBJECT  g_mtp_remainsize
0x00029878 size=    4 STT_OBJECT  grouphdl
0x0002987c size=    4 STT_OBJECT  m_cntListMngr
0x00029880 size=    4 STT_OBJECT  known_folder_no
0x00029884 size=    4 STT_OBJECT  roothdl
0x0002989c size=  132 STT_OBJECT  g_st_objinf
0x00029980 size=    4 STT_OBJECT  fp
0x00029988 size=   16 STT_OBJECT  extinfo
0x000299a0 size=    8 STT_OBJECT  pmbp_mtp_size
0x000299ac size=    4 STT_OBJECT  mtp_register_buf
0x000299b0 size=    4 STT_OBJECT  g_cur_extent_no
0x000299b8 size=   16 STT_OBJECT  objdesc
0x000299cc size=    4 STT_OBJECT  mtp_register_size
0x000299d0 size=    4 STT_OBJECT  g_mtp_register_buf
0x0002bb90 size=    4 STT_OBJECT  filep
0x0002bc40 size=    4 STT_OBJECT  g_WAIT_SESSION_INITIATOR_VERSION_INFO
0x0002bc44 size=    6 STT_OBJECT  devdesc
0x0002bc4c size=    4 STT_OBJECT  f_devmgr_batlevel_changed
0x0002bc50 size=    0 STT_NOTYPE  __bss_end__
0x0002bc50 size=    0 STT_NOTYPE  __end__
0x0002bc50 size=    0 STT_NOTYPE  _bss_end__
0x0002bc50 size=    0 STT_NOTYPE  _end
```

</details>

### 1.6 `libInfraRemote.so`（8,708,516 B）相关符号与字符串摘录

- **`DT_NEEDED` (11)**：`libptp.so`, `dataflowInfraFramework.so`, `libMWF.so`, `libNetCommon.so`, `libpthread.so.0`, `libstdc++.so.6`, `libm.so.6`, `libdl.so.2`, `libgcc_s.so.1`, `libc.so.6`, `librt.so.1`
- **关键导出符号（DeviceInfo / Model / PTP 相关）**：
  - `0x00691775` (`size=512`): `_ZN17MrpwDeviceManager13GetDeviceInfoEPPhj` (`MrpwDeviceManager::GetDeviceInfo(unsigned char**, unsigned int)`)
  - `0x00690d91` (`size=252`): `_ZN17MrpwDeviceManager16GetExtDeviceInfoEPPhj` (`MrpwDeviceManager::GetExtDeviceInfo(unsigned char**, unsigned int)`)
  - `0x006916c5` (`size=40`): `_ZN17MrpwDeviceManager10ReadBackupEmPvi` (`MrpwDeviceManager::ReadBackup(unsigned long, void*, int)`)
  - `0x0069160d` (`size=184`): `_ZN17MrpwDeviceManager16GetDeviceVersionEPc`
  - `0x006916ed` (`size=136`): `_ZN17MrpwDeviceManager13MakeMtpSerialEPhS0_S0_`
  - `0x00695d41` (`size=58`): `_ZN21MrpwDeviceInfoDatasetC1EtjtPKctP13PTPW_OP_TABLEP14PTPW_EVT_TABLEPtS6_S6_S1_S1_S1_S1_`
  - `0x00855f18` (`size=56`, `STT_OBJECT`): `_ZN17MrpwDeviceManager12s_DeviceInfoE`
  - `0x00855c24` (`size=2`, `STT_OBJECT`): `_ZN11InfraRemote9m_ModelIdE`
  - `0x0069fb29` (`size=100`): `_ZN17MrpwBackupManager15ReadModelBackupEPNS_9ModelTypeE`
- **关键导入符号**：
  - `Backup_get_datasize`, `Backup_read`, `Backup_read_4Byte`, `_ZN3UFW6Backup4ReadEmPvi`
  - `_ZN17NetCommonLibrary_14DeviceDescUtil12GetModelNameEPcj`（来自 `libNetCommon.so`）
  - `ptp_put_str`, `ptp_put_strn`, `ptp_put_u8/u16/u32/u64`, `ptp_strlen`, `PTP_init`, `PTP_fin`, `PTP_send_event`
- **关键 `.rodata` 字符串**：
  - `0x007a9463`: `'GetDeviceInfo'`
  - `0x007a9c4b`: `'Sony PTP Extensions'`
  - `0x007a9c5f`: `'Sony Corporation'`
  - `0x007a9dba`: `'GetExtDeviceInfo'`
  - `0x007a6ada`: `'[InfraRemoteUsb]Called %s - modelName: %s'`
  - `0x007a29de`: `'[InfraRemoteUsb]modelid = %x'`
  - `0x007ac40f`: `'[RemotePcWorker]BackupRead Failed!! (Model)'`
  - 无任何 `"ZV-E10"` 字符串常量。

## 二、PTP `GetDeviceInfo` 中 `Model`（`"ZV-E10"`）的构造与读取证据链

### 2.1 排除项验证

1. **非 `.rodata` 常量**：全目录扫描 `nflasha15_unpacked/lib/*.so` 中的 `ZV-E10`（ASCII）及 `Z\0V\0-\0E\01\00\0`（UTF-16LE）命中数为 **0**。
2. **非 `libInfraNetDeviceInfo.so`**：
   - 反汇编 `_Z13getDeviceInfoP27NET_DEVICE_INFO_DEVICE_INFO`（VA `0x00000f41`）：先校验 `Backup_get_datasize(0x01470001) <= 0x10` 并调用 `Backup_read(0x01470001, r4)`；再校验 `Backup_get_datasize(0x00a50000) <= 6` 并调用 `Backup_read(0x00a50000, r4 + 0x10)`（6 字节设备唯一值/MAC）。
   - 反汇编 `_Z11getHostNamePhi`（VA `0x00000c51`）：读取 `0x01470003`（1 字节标志）与 `0x01470004`（主机名）。
   - 未引用 `0x003e0005`，不参与 USB PTP/MTP `GetDeviceInfo`。
3. **`libptp.so` 仅是框架默认兜底**：
   - 反汇编 `ptpw_devmgr_GetDeviceInfo`（VA `0x000066f1`）：`0x000067e8` 加载 `.rodata` `0x000098f4`（`'Sony Corporation'`）作为 `Manufacturer`，`0x00006802` 加载 `0x00009905`（`'Sony Digital Still Camera'`）作为 `Model`，`DeviceVersion` 与 `SerialNumber` 均为 `0x00009885`（`""`）。实际 MTP / PC Remote 模式下会被自定义 Worker 替换。

### 2.2 真正来源：`libbackup.so` 的 Backup 参数 `0x003e0005`

跨库扫描小端立即数 `0x003e0005`（`05 00 3e 00`），所有对外上报机型名的路径均指向同一 Backup ID：

| 共享库 | 命中地址 | 所属函数 | 用途 |
| --- | --- | --- | --- |
| `libInfraRemote.so` | `0x00691954` | `MrpwDeviceManager::GetDeviceInfo(unsigned char**, unsigned int)` | **PC Remote / PTP Remote** `GetDeviceInfo` 的 `Model` 字段 |
| `libInfraMtpServer.so` | `0x0000ff6c` | `mtpw_devmgr_GetDeviceInfo` | **MTP 模式** `GetDeviceInfo` 的 `Model` 字段 |
| `libInfraMtpServer.so` | `0x0000faa4`, `0x0000fcd4` | `mtpw_devmgr_GetDevicePropValue` / `GetDevicePropDesc` | **MTP 模式** 属性 `0xD402`（`DeviceFriendlyName`） |
| `libInfraPtpControl.so` | `0x0001059c` | `PtptConnMgrThread::sendInitCommandAck()` | **PTP/IP** `Init_Command_Ack` 中的设备名 |
| `libNetCommon.so` | `0x00014294`, `0x00013c38` | `NetCommonLibrary_::DeviceDescUtil::GetModelName(char*, unsigned int)` | **UPnP / Wi-Fi** 设备描述 XML 机型名（被 `libInfraRemote.so` 导入） |

#### 证据 1：PC Remote 模式 —— `libInfraRemote.so :: MrpwDeviceManager::GetDeviceInfo`（VA `0x00691775`）

`MrpwDeviceManager::s_DeviceInfo`（VA `0x00855f18`，通过 GOT `0x00854c2c` 加载）对应 `MrpwDeviceInfoDataset`（56 字节）：`+0x28` 为 `Manufacturer`，**`+0x2c` 为 `Model`**，`+0x30` 为 `DeviceVersion`，`+0x34` 为 `SerialNumber`。关键反汇编（`0x0069189e..0x006918d4`）：

```armasm
0x0069189e: add.w   r5, r7, #0x24           ; r5 = 栈缓冲区 model_buf[32]
0x006918a8: movs    r2, #0x20               ; max_len = 32
0x006918aa: mov     r1, r5                  ; buf = model_buf
0x006918ae: ldr     r0, [pc, #0xa4]         ; [0x00691954] = 0x003e0005
0x006918b0: blx     #0x668984               ; PLT -> _ZN17MrpwDeviceManager10ReadBackupEmPvi (GOT @ 0x0084f854)
0x006918b4: cmp.w   r0, #-1
0x006918b8: it      ne
0x006918ba: strne   r5, [r4, #0x2c]         ; 若读取成功，s_DeviceInfo.Model = model_buf
0x006918bc: ldr     r0, [r4, #0x2c]
0x006918be: ldr     r5, [r7, #0x6c]         ; PTP 输出写指针
0x006918c0: blx     #0x660a74               ; PLT -> ptp_strlen (GOT @ 0x0084cf44)
0x006918c4: uxtb    r1, r0                  ; 字符串长度（含 NUL）
0x006918c6: mov     r0, r5
0x006918c8: blx     #0x6514b0               ; PLT -> ptp_put_u8 (GOT @ 0x00848018)
0x006918cc: ldr     r1, [r4, #0x2c]
0x006918d4: blx     #0x657eb4               ; PLT -> ptp_put_str (GOT @ 0x0084a250, 写 UTF-16LE)
```

`MrpwDeviceManager::ReadBackup(unsigned long id, void* buf, int max_len)`（VA `0x006916c5`）内部逻辑：先调用 `Backup_get_datasize(id)`（PLT `0x669550` / GOT `0x84fc18`），若返回值 `<= max_len` 则尾调用 `Backup_read(id, buf)`（Thumb PLT veneer `0x65a89c` -> GOT `0x84afcc`），否则返回 `-1`。

#### 证据 2：MTP 模式 —— `libInfraMtpServer.so :: mtpw_devmgr_GetDeviceInfo`（VA `0x0000fde1`）

使用位于 `0x0002962c` 的静态 56 字节结构体（`+0x28` 指向 `0x00026240` `'Sony Corporation'`，`+0x2c` 默认指向 `0x00026331` `""`），逻辑与 `libInfraRemote.so` 对称：

```armasm
0x0000fec4: add.w   r5, r7, #0x28           ; r5 = 栈缓冲区 model_buf[32]
0x0000fece: movs    r2, #0x20               ; max_len = 32
0x0000fed0: mov     r1, r5                  ; buf = model_buf
0x0000fed4: ldr     r0, [pc, #0x94]         ; [0x0000ff6c] = 0x003e0005
0x0000fed6: blx     #0x9c14                 ; PLT -> read_backup (GOT @ 0x00028e6c)
0x0000feda: cmp.w   r0, #-1
0x0000fede: it      ne
0x0000fee0: strne   r5, [r4, #0x2c]         ; 覆盖 struct+0x2c = model_buf
...
0x0000feea: blx     #0xa814                 ; PLT -> ptp_strlen (GOT @ 0x00029258)
0x0000fef2: blx     #0x9f34                 ; PLT -> ptp_put_u8 (GOT @ 0x00028f70)
0x0000fefe: blx     #0x9a5c                 ; PLT -> ptp_put_str (GOT @ 0x00028ddc)
```

`read_backup`（VA `0x0000f969`）同样调用 `Backup_get_datasize`（PLT `0xa72c` / GOT `0x2920c`）并尾调用 `Backup_read`（Thumb PLT veneer `0x9c44` -> GOT `0x28e7c`）。此外，`mtpw_devmgr_GetDevicePropValue`（`0x0000fa2c..0x0000fa3c`）与 `mtpw_devmgr_GetDevicePropDesc`（`0x0000fbae..0x0000fbe0`）在返回 `0xD402`（`DeviceFriendlyName`）时也调用 `read_backup(0x003e0005, buf, 0x20)`。

## 三、`LD_PRELOAD` / GOT Hook 可拦截出口评估（改写为 `"ZV-1M2"`）

### 3.1 链接可行性前提

- 上述所有库均**无 `PT_GNU_RELRO`、无 `DT_SYMBOLIC`、无 `DT_BIND_NOW`**。
- 即使同库内部调用（如 `GetDeviceInfo` 调同库 `ReadBackup` / `read_backup`），均经过 PLT/GOT 间接跳转，因此 `LD_PRELOAD` 与运行时 `.got.plt` 替换均直接生效。
- `"ZV-E10"`（7 字节含 NUL）与 `"ZV-1M2"`（7 字节含 NUL）**等长**，无需修改 `Backup_get_datasize` 返回值或重算 PTP 字符串长度字节。

### 3.2 候选符号对比与推荐排序

| 优先级 | 精确符号名 | 所在 `.so` | 导出 VA 与关键 GOT 槽 | 函数签名线索（ARM EABI） | 适用范围与权衡 |
| :---: | --- | --- | --- | --- | --- |
| **1（首选：最简零副作用）** | `ptp_put_str` | `libptp.so` | VA `0x00004d03`<br>Remote GOT `0x0084a250`<br>MTP GOT `0x00028ddc` | `uint8_t* ptp_put_str(uint8_t* dst, const char* src)` | **一次覆盖 PC Remote + MTP 的 `GetDeviceInfo` 与 `0xD402`**。因 `"ZV-E10"` 与 `"ZV-1M2"` 等长，前置 `ptp_strlen` 已写入相同长度字节，Hook 内当 `src && strcmp(src, "ZV-E10") == 0` 时改传 `"ZV-1M2"` 即可，不影响任何非 PTP 模块。 |
| **2（首选：PC Remote 精准）** | `_ZN17MrpwDeviceManager10ReadBackupEmPvi` | `libInfraRemote.so` | VA `0x006916c5`<br>Remote GOT `0x0084f854` | `int MrpwDeviceManager::ReadBackup(unsigned long backup_id, void* buf, int max_len)`（静态 3 参，无 `this`） | 仅作用于 PC Remote 的 `MrpwDeviceManager`。当 `backup_id == 0x003e0005` 且 `buf && max_len >= 7` 时写入 `"ZV-1M2\0"` 并返回 `0`，其余透传。符号唯一，无碰撞风险。 |
| **3（MTP 精准）** | `read_backup` | `libInfraMtpServer.so` | VA `0x0000f969`<br>MTP GOT `0x00028e6c` | `int read_backup(unsigned long backup_id, void* buf, int max_len)` | 精准覆盖 MTP 的 `GetDeviceInfo` 和 `0xD402`。注意该符号名较通用，若采用全局 `LD_PRELOAD` 需先确认进程内无其他 `.so` 导出同名不同签名符号，或改为定向替换 `libInfraMtpServer.so` 的 GOT `0x00028e6c`。 |
| **4（全链路底层）** | `Backup_read` | `libbackup.so` | VA `0x00001205`<br>Remote GOT `0x0084afcc`<br>MTP GOT `0x00028e7c`<br>PtpCtrl GOT `0x0001b38c` | `int Backup_read(unsigned long backup_id, void* buf)` | 覆盖 PC Remote、MTP、PTP/IP 与 UPnP；但全局 `LD_PRELOAD` 会波及同进程内所有读取 `0x003e0005` 的模块（Exif/OSD 等）。建议仅对上述 3 个 `.so` 的 GOT 槽做定向 Hook。 |
| **5（Wi-Fi / UPnP 补充）** | `_ZN17NetCommonLibrary_14DeviceDescUtil12GetModelNameEPcj` | `libNetCommon.so` | VA `0x00014245` | `int NetCommonLibrary_::DeviceDescUtil::GetModelName(char* out, unsigned int buf_size)` | 仅影响 UPnP / SSDP / DeviceDescription XML；若客户端在 Wi-Fi 发现阶段同步校验 XML 机型名，可与方案 1 或 2 配合使用。 |

### 3.3 寄存器与调用约定核验

- **`ptp_put_str`**（`libptp.so @ 0x00004d03`，Thumb-2）：`r0 = uint8_t* dst`，`r1 = const char* src`；将 `src` 按字节扩展为 UTF-16LE 写入 `dst`，返回推进后的 `dst`（`r0`）。
- **`MrpwDeviceManager::ReadBackup`**（`libInfraRemote.so @ 0x006916c5`）与 **`read_backup`**（`libInfraMtpServer.so @ 0x0000f969`）：调用点均为 `r0 = 0x003e0005, r1 = stack_buf, r2 = 0x20`（确认无 `this` 指针），返回 `>= 0` 表示成功、`-1` 表示失败。
- **`Backup_read`**（`libbackup.so @ 0x00001205`）：`r0 = unsigned long backup_id`，`r1 = void* buf`，返回 `>= 0` 成功、`< 0` 失败。
