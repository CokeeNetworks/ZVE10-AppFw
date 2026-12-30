package com.astra.flasher

import android.Manifest
import android.app.PendingIntent
import android.content.*
import android.content.pm.PackageManager
import android.hardware.usb.*
import android.os.*
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts.*
import androidx.compose.runtime.*
import kotlinx.coroutines.*
import org.json.JSONObject

private const val PERMISSION = "com.astra.flasher.USB_PERMISSION"
private const val PREFS_NAME = "astra_prefs"
private const val KEY_DISCLAIMER = "disclaimer_v1"

class MainActivity : ComponentActivity() {
    private val manager get() = getSystemService(UsbManager::class.java)
    private val notify = registerForActivityResult(RequestPermission()) {}
    private fun filePicker(slot: String) = registerForActivityResult(OpenDocument()) { uri ->
        if (uri != null) Session.import(applicationContext, uri, slot)
    }
    private val image = filePicker("image")
    private val base = filePicker("base")
    private val wbi = filePicker("wbi")
    private val so = filePicker("so")
    private val backup = registerForActivityResult(OpenDocumentTree()) { uri ->
        if (uri != null) Session.local("导出备份") { Files.export(applicationContext, uri, "backups") }
    }
    private val exportInjected = registerForActivityResult(OpenDocumentTree()) { uri ->
        if (uri != null) Session.local("导出已注入镜像") { Files.export(applicationContext, uri, "injected") }
    }
    private val logs = registerForActivityResult(CreateDocument("application/zip")) { uri ->
        val text = Session.history
        val ch = Session.channel
        val tgt = Session.target
        if (uri != null) Session.local("导出日志") {
            Files.logZip(applicationContext, uri, text, ch, tgt)
            "已保存会话、相机日志及 manifest.json 校验清单"
        }
    }

    private fun requestUsbPermission(device: UsbDevice, purpose: String, retryOp: String = "") {
        val intent = Intent(PERMISSION)
            .setPackage(packageName)
            .putExtra("target", device.key())
            .putExtra("purpose", purpose)
            .putExtra("retryOp", retryOp)
        val request = PendingIntent.getBroadcast(
            this,
            purpose.hashCode() and 0x7FFF,
            intent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        manager.requestPermission(device, request)
    }

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (!Session.hardware) return
            when (intent.action) {
                PERMISSION -> {
                    val expected = intent.getStringExtra("target")
                    val purpose = intent.getStringExtra("purpose") ?: ""
                    val retryOp = intent.getStringExtra("retryOp") ?: ""
                    val role = when (purpose) {
                        "pico" -> UsbRole.PICO
                        "usb", "usb_svc" -> UsbRole.SONY_USB
                        else -> UsbRole.FASTBOOT
                    }
                    val device = manager.candidatesFor(role).firstOrNull { it.key() == expected }
                        ?: manager.candidatesFor(role).singleOrNull()
                    if (expected != null && device != null && expected == device.key() && manager.hasPermission(device)) {
                        when (purpose) {
                            "pico" -> {
                                Session.picoDevice = device.key()
                                Session.confirm = "picoInject"
                            }
                            "usb_svc" -> {
                                Session.usb = device.key()
                                val op = retryOp.ifBlank { "probe" }
                                if (op in writes) {
                                    Session.connected = Session.target
                                    Session.confirm = op
                                } else {
                                    Session.start(applicationContext, op)
                                }
                            }
                            else -> connectUsb(device)
                        }
                    } else {
                        Session.alert("USB 授权未完成或设备变化，请重新连接")
                    }
                }
                UsbManager.ACTION_USB_DEVICE_DETACHED -> {
                    if (Session.isFastboot && manager.fastbootCandidates().none { it.key() == Session.usb }) {
                        Session.connected = ""
                        Session.probeMeta = ""
                        Session.invalidate()
                        Session.usb = ""
                        Session.alert("Fastboot USB 已断开，请重新探测")
                    } else if (Session.isUsb && manager.sonyUsbCandidates().none { it.key() == Session.usb }
                        && Session.pendingSvcRetryOp == null
                    ) {
                        Session.connected = ""
                        Session.probeMeta = ""
                        Session.invalidate()
                        Session.usb = ""
                        Session.alert("Sony USB 设备已断开，请重新探测")
                    }
                }
            }
        }
    }

    private fun connectUsb(device: UsbDevice) {
        if (Session.busy) return
        if (Session.usb != device.key()) Session.invalidate()
        Session.usb = device.key()
        Session.start(applicationContext, "probe")
    }

    private fun detectHotspot() {
        check(Session.hardware && Session.wifi) { "请先启用 Wi-Fi 硬件模式" }
        val address = detectHotspotGateway(applicationContext)
        Session.selectWifiIp(address)
        Session.title = "已获取热点网关"
        Session.error = false
        Session.result = "候选地址 $address:${Session.portNum}。请确认手机直连相机热点，再点连接并探测。使用路由器时可点击「扫描局域网相机」。"
    }

    private fun probe() {
        if (Session.busy || !Session.hardware) return
        if (Session.wifi) {
            Session.start(applicationContext, "probe")
            return
        }
        if (Session.isUsb) {
            val list = manager.sonyUsbCandidates()
            if (list.size != 1) {
                Session.connected = ""
                Session.probeMeta = ""
                Session.usb = ""
                Session.invalidate()
                val sonyOthers = manager.deviceList.values.filter { it.vendorId == 0x054C }
                Session.alert(when {
                    list.size > 1 -> "检测到多台 Sony USB 设备，请只保留目标相机"
                    sonyOthers.any { it.productId == 0x0D96 } -> "检测到 Sony 相机处于 MTP 模式 (054C:0D96)，请在相机菜单将 USB 连接模式设为「大容量存储」后重插 OTG 线。"
                    sonyOthers.any { it.productId == 0x0994 } -> "检测到相机回退为 HID 模式 (054C:0994)，请拔插 OTG 数据线并重启相机后重试。"
                    sonyOthers.isNotEmpty() -> "检测到 Sony 设备（PID 0x${sonyOthers.first().productId.toString(16)}），请在相机菜单将 USB 连接模式设为「大容量存储」。"
                    else -> "未找到 Sony 开机相机 (054C:0D95 / 054C:0336)，请确认相机已开机并开启「大容量存储」及 OTG 数据线正常。"
                })
                return
            }
            val device = list.single()
            if (manager.hasPermission(device)) connectUsb(device)
            else requestUsbPermission(device, "usb")
            return
        }
        // Fastboot OTG
        val list = manager.fastbootCandidates()
        if (list.size != 1) {
            Session.connected = ""
            Session.probeMeta = ""
            Session.usb = ""
            Session.invalidate()
            val sony = manager.deviceList.values.any { it.vendorId == 0x054C }
            Session.alert(when {
                list.size > 1 -> "检测到多台设备，请只保留目标相机"
                sony -> "已发现 Sony USB 开机设备。当前不是 Fastboot 模式 (18D1:4EE0)，如需备份/部署 Wi-Fi Agent 请切到「USB 开机」通道，或先用 Pico 注入 stage1。"
                else -> "未找到 Fastboot 相机 (18D1:4EE0)，请检查手机 OTG、数据线及相机状态"
            })
            return
        }
        val device = list.single()
        if (manager.hasPermission(device)) connectUsb(device)
        else requestUsbPermission(device, "fastboot")
    }

    private fun preparePico() {
        if (Session.busy) return
        if (!Session.hardware) {
            Session.alert("请先启用硬件模式再连接 Pico OTG")
            return
        }
        val list = manager.picoCandidates()
        if (list.size != 1) {
            Session.picoDevice = ""
            Session.alert(when {
                list.size > 1 -> "检测到多个 USB 串口/Pico 设备，请仅保留目标 Pico"
                else -> "未找到 Pico USB 设备 (2E8A:* / CDC-ACM)，请确认已用 OTG 线连接刷有 zve10_uart_od 15 固件的 Pico"
            })
            return
        }
        val device = list.single()
        if (manager.hasPermission(device)) {
            Session.picoDevice = device.key()
            Session.confirm = "picoInject"
        } else {
            requestUsbPermission(device, "pico")
        }
    }

    fun action(name: String) {
        if (Session.busy) return
        runCatching {
            when (name) {
                "acceptDisclaimer" -> {
                    getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putBoolean(KEY_DISCLAIMER, true).apply()
                    Session.disclaimerAccepted = true
                }
                "manual" -> Session.showManual = true
                "enable" -> {
                    if (!Session.disclaimerAccepted) return
                    Session.hardware = true
                    if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                        notify.launch(Manifest.permission.POST_NOTIFICATIONS)
                    }
                }
                "image" -> image.launch(arrayOf("*/*"))
                "base" -> base.launch(arrayOf("*/*"))
                "wbi" -> wbi.launch(arrayOf("*/*"))
                "so" -> so.launch(arrayOf("*/*"))
                "export" -> backup.launch(null)
                "exportInjected" -> exportInjected.launch(null)
                "zip" -> logs.launch("Astra-Logs-${System.currentTimeMillis()}.zip")
                "probe" -> probe()
                "hotspot" -> detectHotspot()
                "scanWifi" -> Session.start(applicationContext, "scanWifi")
                "picoPrepare" -> preparePico()
                "injectSo" -> Session.start(applicationContext, "injectSo")
                "clearCache" -> Session.clearCache(applicationContext)
                "refreshBackups" -> Session.refreshStorage(applicationContext)
                in writes -> Session.confirm = name
                else -> Session.start(applicationContext, name)
            }
        }.onFailure { Session.alert(it.message ?: "无法执行该操作") }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        Session.disclaimerAccepted = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getBoolean(KEY_DISCLAIMER, false)
        Session.refreshStorage(applicationContext)
        val filter = IntentFilter(PERMISSION).apply { addAction(UsbManager.ACTION_USB_DEVICE_DETACHED) }
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(receiver, filter, RECEIVER_NOT_EXPORTED)
        else @Suppress("UnspecifiedRegisterReceiverFlag") registerReceiver(receiver, filter)
        setContent {
            LaunchedEffect(Session.busy) {
                if (Session.busy) window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                else window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            }
            LaunchedEffect(Session.nativeBusy) {
                while (Session.nativeBusy) {
                    delay(350)
                    val snap = withContext(Dispatchers.Default) { runCatching { JSONObject(Core.snapshot().decodeToString()) }.getOrNull() }
                    if (Session.nativeBusy && snap != null) Session.poll(snap)
                }
            }
            LaunchedEffect(Session.pendingSvcRetryOp) {
                val op = Session.pendingSvcRetryOp ?: return@LaunchedEffect
                Session.pendingSvcRetryOp = null
                delay(400)
                val svc = manager.deviceList.values.singleOrNull { it.vendorId == 0x054C && it.productId == 0x0336 }
                if (svc != null) {
                    if (manager.hasPermission(svc)) {
                        Session.usb = svc.key()
                        if (op in writes) {
                            Session.connected = Session.target
                            Session.confirm = op
                        } else {
                            Session.start(applicationContext, op)
                        }
                    } else {
                        requestUsbPermission(svc, "usb_svc", op)
                    }
                } else {
                    Session.alert("未检测到 054C:0336 服务模式设备，请再点一次「连接并探测」")
                }
            }
            AstraApp(::action)
        }
    }

    override fun onDestroy() {
        unregisterReceiver(receiver)
        super.onDestroy()
    }
}
