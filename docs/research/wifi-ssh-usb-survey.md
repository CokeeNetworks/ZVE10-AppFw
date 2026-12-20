# 四代 ZV-E10（FW 2.03）机内 Wi-Fi / 网络服务 / SSH 组件静态调研报告

> 调研目标目录：`firmware/gen4_fw203/firmware.tar_unpacked/0700_part_image/dev/nflasha15_unpacked/`  
> 调研方式：纯静态只读扫描（目录清单、脚本与配置文件阅读、全量 ELF `DT_NEEDED` 与动态符号表解析）

---

## 1. `nflasha15_unpacked/` 全量扫描：SSH 服务端现状与 `libssh2` 依赖分析

对 `nflasha15_unpacked/` 全目录共 **950 个文件**（覆盖 `bin/` 90、`sbin/` 4、`lib/` 168、`kmod/` 103、`sabin/` 77、`scenario/` 35、`share/` 450、`wifi-scripts/` 12、`tool/` 3、`wlan/` 2、`codec/` 6）及其中全部 **353 个 ELF 文件**执行了静态扫描。

### 1.1 机内 SSH 服务端与配置核查

**结论：四代 ZV-E10 机内完全不存在任何 SSH 服务端组件或相关配置。**

- **可执行程序核查（`bin/`、`sbin/`）**：
  - 未发现 `sshd`、`dropbear`、`openssh`、`sftp-server` 或独立 `ssh` 命令行客户端。
  - 机内现存网络类可执行程序仅包括：
    - `bin/`：`wpa_supplicant`、`openssl`、`dhd`、`wl`、`iperf`、`uuidgen`、`bsa_server`、`netblog.elf`
    - `sbin/`：`dhcpd`、`pump`、`iptables-multi`、`tcpdump`
- **配置文件与密钥核查（`lib/netconf/`、`share/`、`wifi-scripts/`）**：
  - 未发现 `sshd_config`、`dropbear` 配置、SSH 主机密钥（`ssh_host_*_key`）或任何 SSH 守护进程拉起脚本。
  - `lib/ipsec/` 仅包含 `strongSwan` 插件与配置（`libstrongswan-openssl.so`、`libstrongswan-kernel-netlink.so` 等），与 SSH 服务端无关。

### 1.2 `lib/libssh2.so.1.0.1` 依赖链与角色判定

| 属性 | 扫描结果 |
| :--- | :--- |
| 文件路径与大小 | `lib/libssh2.so.1.0.1`（159,952 bytes） |
| `DT_SONAME` | `libssh2.so.1` |
| 自身 `DT_NEEDED` | `libssl.so.3`、`libcrypto.so.3`、`libz.so.1`、`libgcc_s.so.1`、`libc.so.6` |
| 直接依赖者（全分区 353 个 ELF） | **仅 1 个：`lib/libcurl.so.4.8.0`**（`DT_NEEDED: libssh2.so.1`，导入 61 个 `libssh2_*` 符号） |
| 间接上游调用链 | `lib/libInfraHttpClient.so` → `libcurl.so.4` → `libssh2.so.1` |
| 角色判定 | **纯 SSH2 客户端库（Client-Only）** |

**判定依据：**

1. **库自身能力边界**：`libssh2.so.1.0.1` 共导出 **129 个** `libssh2_*` 符号，全部为标准 SSH2 客户端 API（`libssh2_session_handshake`、`libssh2_knownhost_*`、`libssh2_userauth_*`、`libssh2_channel_*`、`libssh2_sftp_*`、`libssh2_scp_*`、`libssh2_agent_*`）。上游 `libssh2` 本身仅实现客户端协议，不具备服务端监听与会话托管能力。
2. **调用方导入特征**：`lib/libcurl.so.4.8.0` 导入的 61 个符号全部用于客户端外连（握手、主机公钥校验 `libssh2_knownhost_checkp` / `libssh2_hostkey_hash`、密码/公钥/键盘交互认证 `libssh2_userauth_*`、SFTP/SCP 读写 `libssh2_sftp_*` / `libssh2_scp_recv2` / `libssh2_scp_send64`）。
3. **实际业务归属**：`lib/libInfraHttpClient.so` 链接 `libcurl.so.4`（内部包含 `https://` 与 TLS 1.3 套件配置），`libssh2` 是随 `libcurl` 编译带入的客户端协议支持（服务于相机主动外发的 FTP/SFTP/HTTPS 上传场景），**无法**用于承接手机端发起的入站 SSH 连接。

---

## 2. `wifi-scripts/` 与 `lib/netconf/` 解析：Wi-Fi AP / P2P GO 启动流程、网卡、IP 与端口

### 2.1 硬件驱动与 `wpa_supplicant` / P2P GO 启动流程

四代 ZV-E10 采用 **Broadcom BCM4339（SDIO 接口）** Wi-Fi 芯片（固件 `wlan/bcm/bcm4339.bin`，分区域功率表位于 `share/network/nvram/`）。结合 `wifi-scripts/`、`lib/netconf/` 与 `lib/libNetService.so` 的运行时路径引用，完整启动链路如下：

1. **GPIO 上电与内核驱动加载（`wifi-scripts/start_dhd.sh`、`set_gpio.sh`）**：
   - 通过 `gpioctrl.elf` 拉高 SDIO 电源（`cam` 机型使用 `GPIO_S_4`）与 `WL_REG_ON`（`MMC_XRST` / `FRC_RTG_OUT2`），配置中断引脚（`irq=144` / `GPIO_S_16` 或 `irq=129` / `GPIO_S_8`）并写入 `/proc/irq/$irq/smp_affinity`，将 `SDIO1`（或 `MMC`）的 `DAT_0..3`、`CLK`、`CMD` 切至功能复用模式。
   - 按序加载内核模块：`compat.ko` → `cfg80211.ko` → `mmc_core.ko` → `mmcioWrapper.ko` → `bcmdhd.ko`（参数：`firmware_path=/usr/bin/bcm4339.bin nvram_path=/usr/bin/bcm4339.txt iface_name=wlan dhd_irq=$irq`）。
2. **运行时目录初始化（`wifi-scripts/run_supplicant.sh`、`run_single_p2p.sh`）**：
   - 挂载 `tmpfs` 至 `/tmp_network`，建立控制套接字目录 `/tmp_network/run`（`ctrl_interface=/tmp_network/run/wpa_supplicant`）与 DHCP 租约文件 `/tmp_network/dhcpd/dhcpd.leases`。
3. **双接口 `wpa_supplicant` 拉起**：
   - 使用 `nl80211` 驱动同进程（`-N`）或分进程启动两个逻辑接口：
     - **BSS（STA 模式）**：`-Dnl80211 -i wlan0 -c /usr/lib/netconf/bss.conf -e /tmp_network/entropy.bin`（配置 `ap_scan=0`、`p2p_disabled=1`、`disable_scan_offload=1`、`wps_cred_processing=1`）。
     - **P2P（Direct / GO 模式）**：`-Dnl80211 -i p2p0 -c /usr/lib/netconf/p2p.conf`（多机互联场景对应 `/usr/lib/netconf/p2p_multi_go.conf`，两份模板内容一致，运行时由 `libNetService.so` 覆写 SSID 后缀、信道与凭据）。
   - `p2p.conf` 核心参数：`p2p_go_intent=10`、`p2p_oper_reg_class=81`（2.4 GHz 动态选信道）、`p2p_listen_reg_class=81`、`p2p_intra_bss=0`、`persistent_reconnect=0`、`max_num_sta=1`、`p2p_ssid_postfix=-WCM`。
4. **P2P GO 建组与 IP/DHCP 分配（`lib/libNetService.so` 驱动）**：
   - **AP / P2P GO 模式（手机连相机）**：`libNetService.so` 通过 `wpa_ctrl`（`/tmp_network/run/wpa_supplicant`）下发 GO 启动命令（`WCMP2PGOStart`），等待 `P2P-GROUP-STARTED` 事件生成组接口后，由 `CIPConnectionWrapper::StartDHCPServer` 将相机侧网关设为 **`192.168.122.1`**，并拉起：
     ```sh
     /usr/sbin/dhcpd -lf /tmp_network/dhcpd/dhcpd.leases -pf /tmp_network/run/dhcpd.pid -cf /usr/lib/netconf/dhcpd.conf <iface>
     ```
   - **STA / Client 模式（相机连外部路由器/热点）**：由 `CIPConnectionWrapper::StartDHCPClient` 拉起 `/usr/sbin/pump -c /usr/lib/netconf/pump.conf`（需 DNS 时用 `pump_dns.conf`），超时则通过 `autoip` 回退至 `169.254.0.0/16`。

### 2.2 网卡名、IP 网段与监听端口汇总

| 维度 | 具体配置与来源 |
| :--- | :--- |
| **活跃无线网卡名** | `wlan0`（BSS/STA）、`p2p0`（P2P 控制/GO）、`p2p-*`（`wpa_supplicant` P2P 建组动态接口）。<br>注：`pump.conf` / `pump_dns.conf` / `wifi-test.sh` 中仍保留旧代 Atheros 遗留接口名 `ath0`、`ath1`。 |
| **GO 模式子网与地址池** | 来源：`lib/netconf/dhcpd.conf` 与 `lib/libNetService.so`<br>• 声明子网：`192.168.0.0/16`（掩码 `255.255.0.0`，广播 `192.168.255.255`）<br>• 相机网关 IP：`192.168.122.1`（`option routers 192.168.122.1`）<br>• DHCP 地址池 1：`192.168.0.1` – `192.168.11.255`<br>• DHCP 地址池 2（直连主池）：`192.168.122.100` – `192.168.122.200`<br>• 租期：`86400s`（24 小时），`ping-timeout 0` |
| **STA 模式回退网段** | `169.254.0.0/16`（`pump.conf` 中 `wlan0` 开启 `autoip`，`libNetService.so` 含 `169.254.` 处理） |
| **测试脚本遗留 IP** | `wifi-test.sh`：`192.168.11.102` / `192.168.11.2`（iperf 测试）与 `192.168.0.100`（STA 测试） |
| **已识别监听端口与服务** | • **`UDP 67`**：`sbin/dhcpd`（P2P GO 模式 DHCP 服务端）<br>• **`UDP 1900`**：UPnP / SSDP 设备发现（对应 `share/network/dlna/DmsDesc.xml`、`DmsRmtDesc.xml`）<br>• **`TCP 10000`（明文 HTTP）**：Sony Scalar Web API（`DmsRmtDesc.xml` 声明 `http://192.168.122.1:10000/sony`，提供 `camera`、`guide`、`system`、`accessControl` 服务）<br>• **`TCP 60152`（明文 HTTP）**：LiveView 实时取景流（`DmsRmtDesc.xml` 声明 `http://192.168.122.1:60152/liveview.JPG?...`）<br>• **DLNA DMS / DigitalImaging HTTP 端口**：提供 `/CdsDesc.xml`、`/CmsDesc.xml`、`/upnp/control/DigitalImaging` 等内容目录与传图接口<br>• **PTP-IP 服务**：`lib/libInfraRemote.so` 内置 `actionStartPtpIp` / `actionStopPtpIp` / `actionRestartPtpIp` / `guardCheckPtpIpStarted` 状态机（用于无线遥控与传图） |
| **明确不存在的监听端口** | **无 `TCP 22`（或任何 SSH 监听端口）**；无面向手机本地接入的 HTTPS/TLS 服务端监听配置。 |

---

## 3. 核心网络库 `DT_NEEDED` 与主要导出符号扫描

### 3.1 `lib/libInfraNetworkServiceInfo.so`（33,696 bytes）

- **`DT_NEEDED`（7 项）**：`libpthread.so.0`、`libstdc++.so.6`、`libm.so.6`、`libdl.so.2`、`libgcc_s.so.1`、`libc.so.6`、`librt.so.1`（仅依赖基础系统库，无 SSL/SSH/NetCommon 依赖）。
- **导出符号总数**：96 个（含标准库模板实例）。
- **核心功能定位**：基于外部扩展命令消息（`__extcmd_svc_msg`）的网络配置信息读写代理，通过 `sndSyncNetService(NetService::ST_MSG_SYNC_REQ*)` 与 `libNetService.so` 同步通信，主要服务于外部工具/USB 通道读写 Wi-Fi AP 配置与直播推流参数。
- **聚焦协议域导出符号**：
  - **SSDP / HTTP / PTP-IP / SSH / TLS**：**无**。
  - **Wi-Fi 凭据与配置读写**：
    - `NetworkServiceInfo::GetWifiAPInfo` / `SetWifiAPInfo`
    - `NetworkServiceInfo::GetMultiWifiAPInfo` / `SetMultiWifiAPInfo`
    - `NetworkServiceInfo::ReadDataFromSupplicantConf`、`checkAndRemoveAllConf`
    - `NetworkServiceInfo::makeLineForInfoIdKey` / `makeLineForInfo`
  - **直播服务信息与外部命令框架**：
    - `GetLiveStreamingServiceInfo` / `SetLiveStreamingServiceInfo`、`GetLiveStreamingSNSInfo` / `SetLiveStreamingSNSInfo`、`GetLiveStreamingLastError`
    - `InfraNetworkServiceInfo_Init` / `Exit`、`GetSupportedCommandIds`、`InitCmd` / `FinalizeCmd` / `StartEvt` / `ReqTransferCmp` / `TransportNotifyEvt`

### 3.2 `lib/libInfraNetConnectionManager.so`（25,116 bytes）

- **`DT_NEEDED`（9 项）**：`libMWF.so`、`libNetCommon.so` + 7 个基础系统库（`libpthread`、`libstdc++`、`libm`、`libdl`、`libgcc_s`、`libc`、`librt`）。
- **导出符号总数**：101 个。
- **核心功能定位**：上层业务模块与底层 `libNetService.so` 之间的连接仲裁与会话调度层（`NetConnectionManager` + `NetServiceArbitrator` + `ObjectRegisterer` + `CommandTracker`），负责多业务对象注册与 Wi-Fi AP/P2P GO 启停请求仲裁。
- **聚焦协议域导出符号**：
  - **SSDP / HTTP / PTP-IP / SSH / TLS**：**无**。
  - **认证 / WPS / P2P GO 凭据仲裁**：
    - `NetServiceArbitrator::procAsyncReqWpsCommands`
    - `NetServiceArbitrator::procSyncReqResetGroupOwnerCredentialInfo`
  - **连接与功能仲裁**：
    - `NetConnectionManager_init` / `exit`、`callbackPoint_func` / `infra` / `through`
    - `NetServiceArbitrator::procAsyncReqStartFunc` / `StopFunc`、`procAsyncReqAPCommands`、`procAsyncReqStartGroupOwner` / `StopGroupOwner` / `StartGOForMulti`、`procAsyncReqStartAutoScanConnectAp` / `StopAutoScanConnectAp`、`procSyncReqInfoCommands`

### 3.3 `lib/libNetService.so`（674,776 bytes）

- **`DT_NEEDED`（11 项）**：`libNetCommon.so`、`libSKDWrapperManager.so`、`libSTMcmdexecute.so`、`libInfraAccessLogWrapper.so` + 7 个基础系统库。
- **导出符号总数**：3,796 个。
- **核心功能定位**：四代机内 Wi-Fi 链路层与网络层主控状态机，内置 `WCM`（Wi-Fi Connection Manager）、`WS`（Wi-Fi Service）、`wpa_ctrl` 客户端封装及 IP/DHCP 管理器，负责驱动 `wpa_supplicant`、`dhcpd`、`pump` 并维护 AP/P2P GO 凭据。
- **聚焦协议域导出符号**：
  - **SSDP / UPnP / DLNA（62 个相关符号，仅限发现与控制桥接）**：
    - P2P 服务发现（UPnP）：`WCMP2PAddServDiscUPnPReq/Resp`、`WCMP2PSendServDiscUPnPReq`、`WSAddUPnPInfo`、`CP2PCliController::CmdAddServiceDisc`
    - UPnP 设备搜索与重连状态表：`funcConnectSearchUpnp`、`funcConnectConnectUpnp`、`NsMainGetBackupUpnpDevice`、`stateEvtTbl_AUTO_SEARCH_UPNP_PROC*`、`stateEvtTbl_CON_UPNP_PROC*`
    - DLNA 联动：`NsApiSendDlnaControlMsg(DefDlnaControl::DlnaControlMsg*)`
  - **Wi-Fi 认证 / 凭据 / WPS / PSK / 哈希派生（核心模块）**：
    - SSID / PSK / Passphrase 动态与出厂凭据管理：`NsMiscMakeDynamicSsid*`、`NsMiscMakeDynamicPassPhrase`、`NsMiscMakePskForPcRemote`、`NsP2PGenerateBackUpCredential*`、`NsP2PGetGoCredentialInfo*`、`NsP2PGoChangeKey`、`NsP2PTakeoverPsk*`
    - WPS 认证：`WCMP2PGOWPSPBCStart`、`WCMP2PGOWPSPINStart`、`WCMBSSWPSPINStart`、`CWPSPinUtil::Generate/CheckPin`、`CCredentialResult`
    - 安全类型解析与 WPA-PSK 密钥派生：`CSecurityParser::GetAuthAlg/GetKeyMgmt/GetPairwise/GetProto`、`SHA1Init/Update/Final`、`hmac_sha1`、`pbkdf2_sha1`
  - **IP / DHCP 控制（20 个相关符号）**：
    - `CIPConnectionManager`、`CIPConnectionWrapper::StartDHCPServer`（调 `dhcpd`）、`StartDHCPClient`（调 `pump`）、`SetStaticIPAddress`、`StartCheckAddressLease`、`ReleaseIPAddress`
  - **HTTP / PTP-IP / SSH / TLS**：**全部为 0**（不承载 HTTP 服务、PTP-IP 协议、SSH 通道或 TLS/X.509 证书处理）。

> 注：经全分区 `DT_NEEDED` 反向扫描，`libNetService.so`、`libInfraNetConnectionManager.so`、`libInfraNetworkServiceInfo.so` 与 `libInfraRemote.so` 在 `nflasha15` 中均无其他 `.so` 直接 `DT_NEEDED` 依赖，符合索尼四代系统通过 OSAL/MWF 动态加载（`dlopen`）并走消息队列通信的插件式服务架构。

---

## 4. 对 Creators' App 本地连接的支撑缺口总结（USB 有线 vs Wi-Fi 无线）

结合本次四代 `nflasha15` 静态梳理结果与项目已有研究（`docs/creators-app-notes.md`），四代机内基础设施对 Creators' App 本地连接的支撑能力在 **USB 有线** 与 **Wi-Fi 无线** 两条路径上存在显著分化：

| 对比维度 | USB 有线直连 | Wi-Fi 无线直连 |
| :--- | :--- | :--- |
| **底层传输基础设施** | **已齐备**：机内具备完整的 USB Gadget 驱动（`usbg_stillimage.ko`）与 PTP/MTP 协议栈（`libInfraMtpServer.so`、`libInfraPtpControl.so`、`libInfraPtpExtCmd.so`、`libInfraRemote.so`）。 | **仅齐备 L2/L3 与传统明文 L7**：具备完整的 BCM4339 + `wpa_supplicant` P2P GO + `dhcpd`（`192.168.122.1`）+ UPnP/SSDP + 明文 HTTP（`10000`/`60152`）+ PTP-IP。 |
| **SSH 安全通道支撑** | **不依赖**（USB 直连走 PTP/MTP 协议，不要求 SSH 服务端）。 | **完全缺失（硬缺口）**：机内无 `sshd`/`dropbear`，无 `TCP 22` 监听；唯一的 `libssh2.so.1.0.1` 仅为 `libcurl` 的 SFTP/SCP 客户端依赖，无法响应 Creators' App 内置 `libssh2`/`libssh_module` 发起的入站 SSH 隧道连接。 |
| **TLS / 证书 / 云认证** | 本地直连不强依赖机内 HTTPS 服务端或云证书。 | 机内 `libssl.so.3` 仅用于客户端（`libcurl`、`wpa_supplicant`、`im.elf` 等），缺少五代 `CertificateManager`、`libInfraCCPF` 及本地加密通信服务端。 |
| **设备发现与准入校验** | 仅卡在应用层白名单：Creators' App 3.4.1 校验 PTP `GetDeviceInfo` 型号（四代原生报 `"ZV-E10"`，不在 `camera_guide.json` 白名单中，需对齐五代机型如 `"ZV-1M2"`）及可能的新增 PTP 扩展属性。 | **多重叠加缺口**：<br>1. **BLE 广播过滤**：四代 `libInfraBluetoothLowEnergy.so` 不广播五代代际码（`mModelCode == "U0"/"U1"`），且 `set_server_info` 跨代结构体不兼容；<br>2. **SSH 服务端缺失**：无法承接五代 `infra_wrapper_ssh_manager` 安全通道；<br>3. **P2P GO 接口与规格**：`libGOConnectionManager.so` 缺失 `GetMacAddress`/`GetBSSID`（已在 `src/g4host_bridge_net.h` 补齐），且默认 `p2p.conf` 仅配置 2.4 GHz 单客户端（`reg_class=81`、`max_num_sta=1`）。 |
| **工程适配优先级** | **高（路径最短）**：无需引入新守护进程，聚焦四代 PTP `GetDeviceInfo` 型号与扩展命令适配即可验证打通。 | **低/中（改造成本高）**：若 Creators' App 在 Wi-Fi 路径强制要求 SSH 安全隧道，仅靠四代原生组件无法支撑，需额外评估引入轻量 SSH 服务端并联动五代 `infra_wrapper_ssh_manager` 与 BLE 广播适配，或验证 App 是否仍对老协议（SSDP + ScalarWebAPI/PTP-IP）留有降级通道。 |
