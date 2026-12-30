package com.astra.flasher

import android.app.*
import android.content.*
import android.content.pm.ServiceInfo
import android.hardware.usb.*
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.wifi.WifiManager
import android.os.*
import java.io.Closeable
import java.net.Inet4Address
import java.util.concurrent.Executors

internal object Core {
    init { System.loadLibrary("astra") }
    external fun execute(input: ByteArray, pipe: UsbPipe?): ByteArray
    external fun snapshot(): ByteArray
    external fun cancel()
}

internal enum class UsbRole { FASTBOOT, SONY_USB, PICO }

internal fun UsbDevice.key() = "$deviceName · #$deviceId"
internal fun UsbManager.fastbootCandidates() =
    deviceList.values.filter { it.vendorId == 0x18D1 && it.productId == 0x4EE0 }
internal fun UsbManager.sonyUsbCandidates() =
    deviceList.values.filter { it.vendorId == 0x054C && (it.productId == 0x0D95 || it.productId == 0x0336) }
internal fun UsbManager.picoCandidates() =
    deviceList.values.filter { dev ->
        dev.vendorId == 0x2E8A || (0 until dev.interfaceCount).any {
            dev.getInterface(it).interfaceClass == UsbConstants.USB_CLASS_CDC_DATA
        }
    }
internal fun UsbManager.candidatesFor(role: UsbRole): List<UsbDevice> = when (role) {
    UsbRole.FASTBOOT -> fastbootCandidates()
    UsbRole.SONY_USB -> sonyUsbCandidates()
    UsbRole.PICO -> picoCandidates()
}
internal fun UsbManager.candidates() = fastbootCandidates()

private fun ipv4Prefix24(ip: String): String? {
    val parts = ip.trim().split('.')
    if (parts.size != 4 || parts.any { it.toIntOrNull() !in 0..255 }) return null
    return "${parts[0]}.${parts[1]}.${parts[2]}"
}

internal fun selectWifiNetwork(connectivity: ConnectivityManager, targetIp: String): Network? {
    val wifiNetworks = connectivity.allNetworks.filter { net ->
        val caps = connectivity.getNetworkCapabilities(net)
        caps?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true &&
            caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN)
    }
    if (wifiNetworks.isEmpty()) return null
    if (wifiNetworks.size == 1) return wifiNetworks.single()

    val targetPrefix = ipv4Prefix24(targetIp)
    if (targetPrefix != null) {
        val matched = wifiNetworks.firstOrNull { net ->
            val props = connectivity.getLinkProperties(net) ?: return@firstOrNull false
            val addrMatch = props.linkAddresses.any { la ->
                val v4 = la.address as? Inet4Address
                v4 != null && ipv4Prefix24(v4.hostAddress ?: "") == targetPrefix
            }
            val gwMatch = props.routes.any { r ->
                val v4 = r.gateway as? Inet4Address
                v4 != null && ipv4Prefix24(v4.hostAddress ?: "") == targetPrefix
            }
            addrMatch || gwMatch
        }
        if (matched != null) return matched
    }

    val active = connectivity.activeNetwork
    if (active != null && active in wifiNetworks) return active
    return wifiNetworks.firstOrNull { net ->
        connectivity.getLinkProperties(net)?.linkAddresses?.any { it.address is Inet4Address } == true
    } ?: wifiNetworks.first()
}

internal fun detectHotspotGateway(context: Context): String {
    val cm = context.getSystemService(ConnectivityManager::class.java)
    val wifiNetworks = cm.allNetworks.filter { net ->
        val caps = cm.getNetworkCapabilities(net)
        caps?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true &&
            caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN)
    }
    if (wifiNetworks.isEmpty()) error("请先连接相机的 Wi-Fi 热点")
    val gateways = wifiNetworks.flatMap { net ->
        cm.getLinkProperties(net)?.routes.orEmpty()
            .filter { it.isDefaultRoute }
            .mapNotNull { it.gateway as? Inet4Address }
            .filter { it.isSiteLocalAddress || it.isLinkLocalAddress }
            .mapNotNull { it.hostAddress }
    }.distinct()
    if ("192.168.122.1" in gateways) return "192.168.122.1"
    return gateways.singleOrNull() ?: error("未找到唯一的热点网关，请点击「扫描局域网相机」或手动填写相机 IP")
}

internal fun wifiSubnetHints(context: Context): String {
    val cm = context.getSystemService(ConnectivityManager::class.java)
    val specs = linkedSetOf("192.168.122.1/32")
    val wifiNetworks = cm.allNetworks.filter { net ->
        val caps = cm.getNetworkCapabilities(net)
        caps?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true &&
            caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN)
    }
    for (net in wifiNetworks) {
        val props = cm.getLinkProperties(net) ?: continue
        for (route in props.routes) {
            val gw = route.gateway as? Inet4Address ?: continue
            if (gw.isSiteLocalAddress || gw.isLinkLocalAddress) {
                gw.hostAddress?.let { specs.add("$it/32") }
            }
        }
        for (la in props.linkAddresses) {
            val v4 = la.address as? Inet4Address ?: continue
            if (v4.isSiteLocalAddress || v4.isLinkLocalAddress) {
                v4.hostAddress?.let { specs.add("$it/24") }
            }
        }
    }
    return specs.joinToString(",")
}

internal class UsbPipe(private val manager: UsbManager, key: String, private val role: UsbRole) : Closeable {
    private var device: UsbDevice
    private var intf: UsbInterface
    private var commIntf: UsbInterface? = null
    private var input: UsbEndpoint
    private var output: UsbEndpoint
    private var connection: UsbDeviceConnection

    private data class Opened(
        val device: UsbDevice,
        val intf: UsbInterface,
        val commIntf: UsbInterface?,
        val input: UsbEndpoint,
        val output: UsbEndpoint,
        val connection: UsbDeviceConnection,
    )

    private fun openDevice(dev: UsbDevice, forRole: UsbRole): Opened {
        val interfaces = (0 until dev.interfaceCount).map(dev::getInterface)
        val dataIntf = when (forRole) {
            UsbRole.FASTBOOT -> interfaces.singleOrNull { it.id == 0 && it.alternateSetting == 0 }
                ?: error("找不到唯一 Fastboot 接口")
            UsbRole.SONY_USB -> interfaces.firstOrNull { iface ->
                var hasIn = false
                var hasOut = false
                for (i in 0 until iface.endpointCount) {
                    val ep = iface.getEndpoint(i)
                    if (ep.type == UsbConstants.USB_ENDPOINT_XFER_BULK) {
                        if (ep.direction == UsbConstants.USB_DIR_IN) hasIn = true
                        if (ep.direction == UsbConstants.USB_DIR_OUT) hasOut = true
                    }
                }
                hasIn && hasOut
            } ?: error("找不到 Sony USB 批量传输接口")
            UsbRole.PICO -> interfaces.firstOrNull { it.interfaceClass == UsbConstants.USB_CLASS_CDC_DATA }
                ?: interfaces.firstOrNull { iface ->
                    var hasIn = false
                    var hasOut = false
                    for (i in 0 until iface.endpointCount) {
                        val ep = iface.getEndpoint(i)
                        if (ep.type == UsbConstants.USB_ENDPOINT_XFER_BULK) {
                            if (ep.direction == UsbConstants.USB_DIR_IN) hasIn = true
                            if (ep.direction == UsbConstants.USB_DIR_OUT) hasOut = true
                        }
                    }
                    hasIn && hasOut
                } ?: error("找不到 Pico USB 串口数据接口 (CDC-ACM)")
        }
        val extraComm = if (forRole == UsbRole.PICO) {
            interfaces.firstOrNull { it.interfaceClass == UsbConstants.USB_CLASS_COMM && it != dataIntf }
        } else null

        val endpoints = (0 until dataIntf.endpointCount).map(dataIntf::getEndpoint)
        val epIn = endpoints.firstOrNull {
            it.direction == UsbConstants.USB_DIR_IN && it.type == UsbConstants.USB_ENDPOINT_XFER_BULK
        } ?: error("USB Bulk IN 端点异常")
        val epOut = endpoints.firstOrNull {
            it.direction == UsbConstants.USB_DIR_OUT && it.type == UsbConstants.USB_ENDPOINT_XFER_BULK
        } ?: error("USB Bulk OUT 端点异常")

        val conn = manager.openDevice(dev) ?: error("请重新授权访问 USB 设备")
        if (!conn.claimInterface(dataIntf, true)) {
            conn.close()
            error("USB 接口被占用，请退出其他 USB 应用")
        }
        if (extraComm != null) {
            conn.claimInterface(extraComm, true)
        }
        if (forRole == UsbRole.SONY_USB) {
            // CLEAR_FEATURE(ENDPOINT_HALT) 清除残留端点停滞状态
            conn.controlTransfer(0x02, 0x01, 0, epOut.address, null, 0, 1000)
            conn.controlTransfer(0x02, 0x01, 0, epIn.address, null, 0, 1000)
        } else if (forRole == UsbRole.PICO) {
            val commId = extraComm?.id ?: 0
            // CDC-ACM SET_LINE_CODING: 115200 bps (0x0001C200 LE), 1 stop bit, no parity, 8 data bits
            val coding = byteArrayOf(0x00, 0xC2.toByte(), 0x01, 0x00, 0x00, 0x00, 0x08)
            conn.controlTransfer(0x21, 0x20, 0, commId, coding, coding.size, 1500)
            // CDC-ACM SET_CONTROL_LINE_STATE: DTR=1, RTS=1
            conn.controlTransfer(0x21, 0x22, 0x03, commId, null, 0, 1500)
        }
        return Opened(dev, dataIntf, extraComm, epIn, epOut, conn)
    }

    init {
        val dev = manager.candidatesFor(role).singleOrNull()?.takeIf { it.key() == key }
            ?: error("设备已变更或连接了多台候选 USB 设备，请重新选择")
        val opened = openDevice(dev, role)
        device = opened.device
        intf = opened.intf
        commIntf = opened.commIntf
        input = opened.input
        output = opened.output
        connection = opened.connection
    }

    // Called from bridge.c on the worker thread. Chunking/retries are handled in Rust otg.rs (<= 16 KiB).
    fun exchange(read: Boolean, bytes: ByteArray, timeout: Int): Int =
        connection.bulkTransfer(if (read) input else output, bytes, bytes.size, timeout)

    fun control(reqType: Int, req: Int, value: Int, index: Int, bytes: ByteArray?, timeout: Int): Int =
        connection.controlTransfer(reqType, req, value, index, bytes, bytes?.size ?: 0, timeout)

    fun productId(): Int = device.productId

    fun reopenSvc(timeoutMs: Int): Int {
        if (role != UsbRole.SONY_USB) return -1
        releaseCurrent()
        val deadline = SystemClock.elapsedRealtime() + timeoutMs.coerceIn(1000, 60000)
        val started = SystemClock.elapsedRealtime()
        while (SystemClock.elapsedRealtime() < deadline) {
            val svc = manager.deviceList.values.singleOrNull {
                it.vendorId == 0x054C && it.productId == 0x0336
            }
            if (svc != null) {
                if (!manager.hasPermission(svc)) {
                    return -2 // REOPEN_NEED_PERMISSION
                }
                Thread.sleep(600)
                val opened = openDevice(svc, UsbRole.SONY_USB)
                device = opened.device
                intf = opened.intf
                commIntf = opened.commIntf
                input = opened.input
                output = opened.output
                connection = opened.connection
                return svc.productId
            }
            if (SystemClock.elapsedRealtime() - started >= 3500) {
                val sawHid = manager.deviceList.values.any {
                    it.vendorId == 0x054C && it.productId == 0x0994
                }
                if (sawHid) return -3 // REOPEN_FALLBACK_HID
            }
            Thread.sleep(350)
        }
        return -1
    }

    private fun releaseCurrent() {
        runCatching { commIntf?.let(connection::releaseInterface) }
        runCatching { connection.releaseInterface(intf) }
        runCatching { connection.close() }
    }

    override fun close() {
        releaseCurrent()
    }
}

internal data class Task(
    val operation: String,
    val endpoint: String,
    val channel: String,
    val usbRole: UsbRole?,
    val json: ByteArray,
)

internal val worker = Executors.newSingleThreadExecutor()
internal val ui = Handler(Looper.getMainLooper())

class TransferService : Service() {
    override fun onBind(intent: Intent?) = null

    private fun notification(message: String): Notification {
        val pending = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        return Notification.Builder(this, "transfer").setSmallIcon(R.drawable.status)
            .setContentTitle("Astra Flasher · 请保持相机供电").setContentText(message)
            .setContentIntent(pending).setOngoing(true).setOnlyAlertOnce(true).build()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val task = Session.pending ?: run { stopSelf(startId); return START_NOT_STICKY }
        Session.pending = null
        try {
            getSystemService(NotificationManager::class.java).createNotificationChannel(
                NotificationChannel("transfer", "相机任务", NotificationManager.IMPORTANCE_LOW))
            startForeground(42, notification(Session.title), ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        } catch (t: Exception) {
            Session.failed("无法启动前台服务：${t.message}")
            stopSelf(startId)
            return START_NOT_STICKY
        }
        val context = applicationContext
        worker.execute {
            val result = runCatching {
                val power = getSystemService(PowerManager::class.java)
                    .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "Astra:Transfer")
                val connectivity = getSystemService(ConnectivityManager::class.java)
                val wifiLock = context.getSystemService(WifiManager::class.java)
                    .createWifiLock(WifiManager.WIFI_MODE_FULL_HIGH_PERF, "Astra:WiFi")
                var bound = false
                try {
                    power.acquire(4 * 60 * 60 * 1000L)
                    if (task.channel == "wifi") {
                        val network = selectWifiNetwork(connectivity, task.endpoint)
                            ?: error("请先连接相机热点或与相机相同的 Wi-Fi 网络")
                        check(connectivity.bindProcessToNetwork(network)) { "无法绑定 Wi-Fi 网络" }
                        bound = true
                        wifiLock.acquire()
                    }
                    val pipe = task.usbRole?.let { role ->
                        UsbPipe(getSystemService(UsbManager::class.java), task.endpoint, role)
                    }
                    pipe.use { Session.invoke(task, it) }
                } finally {
                    if (bound) connectivity.bindProcessToNetwork(null)
                    if (wifiLock.isHeld) wifiLock.release()
                    if (power.isHeld) power.release()
                }
            }
            ui.post {
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf(startId)
                Session.finish(context, task, result)
            }
        }
        return START_NOT_STICKY
    }
}
