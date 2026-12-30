package com.astra.flasher

import android.Manifest
import android.app.PendingIntent
import android.content.*
import android.content.pm.PackageManager
import android.hardware.usb.*
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import java.net.Inet4Address
import android.os.*
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts.*
import androidx.compose.runtime.*
import kotlinx.coroutines.*
import java.io.File
import org.json.JSONObject

private const val PERMISSION = "com.astra.flasher.USB_PERMISSION"

class MainActivity : ComponentActivity() {
    private val manager get() = getSystemService(UsbManager::class.java)
    private val notify = registerForActivityResult(RequestPermission()) {}
    private fun filePicker(slot: String) = registerForActivityResult(OpenDocument()) { uri ->
        if (uri != null) Session.import(applicationContext, uri, slot)
    }
    private val image = filePicker("image")
    private val base = filePicker("base")
    private val wbi = filePicker("wbi")
    private val backup = registerForActivityResult(OpenDocumentTree()) { uri ->
        if (uri != null) Session.local("导出备份") { Files.export(applicationContext, uri, "backups") }
    }
    private val logs = registerForActivityResult(CreateDocument("application/zip")) { uri ->
        val text = Session.history
        if (uri != null) Session.local("导出日志") {
            Files.logZip(applicationContext, uri, text)
            "已保存会话及相机日志"
        }
    }
    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (!Session.hardware || Session.wifi) return
            when (intent.action) {
                PERMISSION -> {
                    val expected = intent.getStringExtra("target")
                    val device = manager.candidates().singleOrNull()
                    if (expected != null && device != null && expected == device.key() && manager.hasPermission(device)) {
                        connect(device)
                    } else Session.alert("USB 授权未完成或设备变化，请重新连接")
                }
                UsbManager.ACTION_USB_DEVICE_DETACHED -> {
                    if (manager.candidates().none { it.key() == Session.usb }) {
                        Session.connected = ""
                        Session.invalidate()
                        Session.usb = ""
                        Session.alert("USB 已断开，请重新探测")
                    }
                }
            }
        }
    }

    private fun connect(device: UsbDevice) {
        if (Session.busy) return
        if (Session.usb != device.key()) Session.invalidate()
        Session.usb = device.key()
        Session.start(applicationContext, "probe")
    }

    private fun detectHotspot() {
        check(Session.hardware && Session.wifi) { "请先启用 Wi-Fi 硬件模式" }
        val cm = getSystemService(ConnectivityManager::class.java)
        val network = cm.allNetworks.singleOrNull {
            cm.getNetworkCapabilities(it)?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true
        } ?: error("请先连接相机的 Wi-Fi 热点")
        val props = cm.getLinkProperties(network) ?: error("无法读取 Wi-Fi 地址")
        val gateways = props.routes.filter { it.isDefaultRoute }.mapNotNull { it.gateway as? Inet4Address }
            .filter { it.isSiteLocalAddress || it.isLinkLocalAddress }.distinct()
        val address = gateways.singleOrNull()?.hostAddress ?: error("没有唯一的热点网关，请手动填写相机地址")
        Session.connected = ""
        Session.invalidate()
        Session.ip = address
        Session.title = "已获取热点网关"
        Session.error = false
        Session.result = "候选地址 $address。请确认手机直连相机热点，再点连接并探测。使用路由器时请手动填写相机 IP。"
    }

    private fun probe() {
        if (Session.busy || !Session.hardware) return
        if (Session.wifi) {
            Session.start(applicationContext, "probe")
            return
        }
        val list = manager.candidates()
        if (list.size != 1) {
            Session.connected = ""
            Session.usb = ""
            Session.invalidate()
            val sony = manager.deviceList.values.any { it.vendorId == 0x054c }
            Session.alert(when {
                list.size > 1 -> "检测到多台设备，请只保留目标相机"
                sony -> "已发现 Sony USB 设备。当前不是受支持的 Fastboot 模式，请先在电脑上准备 Fastboot 长会话。"
                else -> "未找到 Fastboot 相机，请检查手机 OTG、数据线及相机状态"
            })
            return
        }
        val device = list.single()
        if (manager.hasPermission(device)) connect(device)
        else {
            val intent = Intent(PERMISSION).setPackage(packageName).putExtra("target",device.key())
            val request = PendingIntent.getBroadcast(this, 1, intent,
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
            manager.requestPermission(device,request)
        }
    }

    fun action(name: String) {
        if (Session.busy) return
        runCatching {
            when (name) {
                "enable" -> {
                    Session.hardware = true
                    if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                        notify.launch(Manifest.permission.POST_NOTIFICATIONS)
                    }
                }
                "image" -> image.launch(arrayOf("*/*"))
                "base" -> base.launch(arrayOf("*/*"))
                "wbi" -> wbi.launch(arrayOf("*/*"))
                "export" -> backup.launch(null)
                "zip" -> logs.launch("Astra-Logs-${System.currentTimeMillis()}.zip")
                "probe" -> probe()
                "hotspot" -> detectHotspot()
                in writes -> Session.confirm = name
                else -> Session.start(applicationContext,name)
            }
        }.onFailure { Session.alert(it.message ?: "无法执行该操作") }
    }

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        enableEdgeToEdge()
        val filter = IntentFilter(PERMISSION).apply { addAction(UsbManager.ACTION_USB_DEVICE_DETACHED) }
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(receiver, filter, RECEIVER_NOT_EXPORTED)
        else @Suppress("UnspecifiedRegisterReceiverFlag") registerReceiver(receiver,filter)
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
            AstraApp(::action)
        }
    }

    override fun onDestroy() {
        unregisterReceiver(receiver)
        super.onDestroy()
    }
}
