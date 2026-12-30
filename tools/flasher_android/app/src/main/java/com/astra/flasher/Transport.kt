package com.astra.flasher

import android.app.*
import android.content.*
import android.content.pm.ServiceInfo
import android.hardware.usb.*
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.wifi.WifiManager
import android.os.*
import java.io.Closeable
import java.util.concurrent.Executors

internal object Core {
    init { System.loadLibrary("astra") }
    external fun execute(input: ByteArray, pipe: UsbPipe?): ByteArray
    external fun snapshot(): ByteArray
    external fun cancel()
}

internal fun UsbDevice.key() = "$deviceName · #$deviceId"
internal fun UsbManager.candidates() = deviceList.values.filter { it.vendorId == 0x18D1 && it.productId == 0x4EE0 }

internal class UsbPipe(manager: UsbManager, key: String) : Closeable {
    private val device = manager.candidates().singleOrNull()?.takeIf { it.key() == key }
        ?: error("设备已变更或连接了多台 Fastboot 设备，请重新选择")
    private val intf = (0 until device.interfaceCount).map(device::getInterface)
        .singleOrNull { it.id == 0 && it.alternateSetting == 0 } ?: error("找不到唯一 Fastboot 接口")
    private fun endpoint(direction: Int) = (0 until intf.endpointCount).map(intf::getEndpoint)
        .singleOrNull { it.direction == direction && it.type == UsbConstants.USB_ENDPOINT_XFER_BULK }
        ?: error("USB 批量传输端点异常")
    private val input = endpoint(UsbConstants.USB_DIR_IN)
    private val output = endpoint(UsbConstants.USB_DIR_OUT)
    private val connection = manager.openDevice(device) ?: error("请重新授权访问 USB 设备")
    init {
        if (!connection.claimInterface(intf, true)) {
            connection.close()
            error("USB 接口被占用，请退出其他 USB 应用")
        }
    }
    // Called from bridge.c on the worker thread. Preserve Fastboot packet boundaries.
    fun exchange(read: Boolean, bytes: ByteArray, timeout: Int): Int =
        connection.bulkTransfer(if (read) input else output, bytes, bytes.size, timeout)
    override fun close() {
        try { connection.releaseInterface(intf) } finally { connection.close() }
    }
}

internal data class Task(val operation: String, val endpoint: String, val wifi: Boolean, val json: ByteArray)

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
                    if (task.wifi) {
                        val network = connectivity.allNetworks.singleOrNull {
                            connectivity.getNetworkCapabilities(it)?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true
                        } ?: error("请先连接相机热点或与相机相同的 Wi-Fi，确保只有一个 Wi-Fi 网络")
                        check(connectivity.bindProcessToNetwork(network)) { "无法绑定 Wi-Fi 网络" }
                        bound = true
                        wifiLock.acquire()
                    }
                    val pipe = if (task.wifi) null else UsbPipe(getSystemService(UsbManager::class.java), task.endpoint)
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
                Session.finish(task, result)
            }
        }
        return START_NOT_STICKY
    }
}
