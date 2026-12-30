package com.astra.flasher

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.BatteryManager
import androidx.compose.runtime.*
import org.json.JSONArray
import org.json.JSONObject

internal data class WifiCandidate(
    val ip: String,
    val port: Int,
    val latencyMs: Double,
    val source: String,
)

internal data class WbiReminder(
    val isFastboot: Boolean,
    val isRestoreFactory: Boolean,
)

internal data class InternalFileItem(
    val path: String,
    val exists: Boolean,
    val size: Long,
    val sha256: String?,
)

internal fun JSONArray?.strings() = if (this == null) emptyList() else List(length()) { optString(it) }
internal val titles = mapOf(
    "audit" to "镜像体检",
    "probe" to "连接并探测",
    "scanWifi" to "扫描局域网相机",
    "preview" to "零写入预演",
    "flash" to "正式刷写 /usr",
    "backup" to "备份 /usr 和 WBI1",
    "backupAll" to "备份全部分区",
    "logs" to "拉取相机日志",
    "resetFuse" to "重置熔断计数",
    "reboot" to "重启相机",
    "restore" to "恢复原厂 /usr",
    "restoreWbi" to "修复 WBI1",
    "clearWbi" to "清除 WBI1 头",
    "deployAgent" to "部署 Wi-Fi Agent",
    "workspace" to "检查 Jiritsu 工作区",
    "workspaceReset" to "清理 Jiritsu 工作区",
    "picoInject" to "Pico OTG 注入 stage1",
    "injectSo" to "离线 .so 注入镜像",
)
internal val writes = setOf(
    "flash", "restore", "restoreWbi", "clearWbi",
    "resetFuse", "reboot", "deployAgent", "workspaceReset", "picoInject"
)
internal val wbiWrites = setOf("restoreWbi", "clearWbi")

internal object Session {
    var page by mutableIntStateOf(0)
    var step by mutableIntStateOf(0)
    var disclaimerAccepted by mutableStateOf(true)
    var showManual by mutableStateOf(false)
    var hardware by mutableStateOf(false)
    var channel by mutableStateOf("wifi") // "wifi" | "fastboot" | "usb"
    var ip by mutableStateOf("192.168.122.1")
    var port by mutableStateOf("7777")
    var usb by mutableStateOf("")
    var picoDevice by mutableStateOf("")
    var picoDuration by mutableStateOf("15")
    var picoNoReset by mutableStateOf(false)
    var connected by mutableStateOf("")
    var probeMeta by mutableStateOf("")
    var cameraStamp by mutableStateOf("")
    var cameraFw by mutableStateOf("")
    var wifiCandidates by mutableStateOf(emptyList<WifiCandidate>())
    var image by mutableStateOf("")
    var imageName by mutableStateOf("")
    var imageStamp by mutableStateOf("")
    var bootMatchesLeak by mutableStateOf<Boolean?>(null)
    var libobjStock by mutableStateOf<Boolean?>(null)
    var internalFiles by mutableStateOf(emptyList<InternalFileItem>())
    var soName by mutableStateOf("")
    var injectedFile by mutableStateOf("")
    var base by mutableStateOf("")
    var baseName by mutableStateOf("")
    var wbiName by mutableStateOf("")
    var wbiDigest by mutableStateOf("")
    var sha by mutableStateOf("")
    var factory by mutableStateOf(false)
    var diff by mutableStateOf(false)
    var reset by mutableStateOf(false)
    var clearFuse by mutableStateOf(false)
    var enablePreload by mutableStateOf(false)
    var preview by mutableStateOf("")
    var planText by mutableStateOf("")
    var busy by mutableStateOf(false)
    var nativeBusy by mutableStateOf(false)
    var operation by mutableStateOf("")
    var title by mutableStateOf("就绪")
    var message by mutableStateOf("")
    var result by mutableStateOf("")
    var error by mutableStateOf(false)
    var progress by mutableFloatStateOf(0f)
    var speed by mutableFloatStateOf(0f)
    var cells by mutableStateOf(emptyList<String>())
    var history by mutableStateOf("")
    var live by mutableStateOf("")
    var confirm by mutableStateOf("")
    var wbiReminder by mutableStateOf<WbiReminder?>(null)
    var showWbiBanner by mutableStateOf<WbiReminder?>(null)
    var localBackups by mutableStateOf(emptyList<BackupEntry>())
    var storageInfo by mutableStateOf("")
    var deleteTarget by mutableStateOf<String?>(null)
    var pendingSvcRetryOp by mutableStateOf<String?>(null)
    var pending: Task? = null

    val wifi get() = channel == "wifi"
    val isFastboot get() = channel == "fastboot"
    val isUsb get() = channel == "usb"
    val portNum get() = port.trim().toIntOrNull()?.takeIf { it in 1..65535 } ?: 7777
    val endpoint get() = if (wifi) ip.trim() else usb
    val target get() = when (channel) {
        "wifi" -> "Wi-Fi · $endpoint:$portNum"
        "fastboot" -> "Fastboot · $endpoint"
        else -> "USB 开机模式 · $endpoint"
    }
    val online get() = hardware && endpoint.isNotBlank() && connected == target
    val key get() = listOf(target, sha, image, base, diff, reset, clearFuse).joinToString("|")
    val ready get() = preview == key && sha.isNotBlank()

    fun isHighRiskOp(op: String): Boolean =
        op in wbiWrites || op == "workspaceReset" || (op == "deployAgent" && enablePreload)

    fun invalidate() { preview = ""; planText = ""; confirm = "" }
    fun switchChannel(newChannel: String) {
        if (channel == newChannel) return
        channel = newChannel
        connected = ""
        probeMeta = ""
        cameraStamp = ""
        cameraFw = ""
        usb = ""
        invalidate()
    }
    fun offline() {
        hardware = false
        connected = ""
        probeMeta = ""
        cameraStamp = ""
        cameraFw = ""
        usb = ""
        picoDevice = ""
        wifiCandidates = emptyList()
        pendingSvcRetryOp = null
        invalidate()
    }
    fun selectWifiIp(newIp: String) {
        ip = newIp.trim()
        connected = ""
        probeMeta = ""
        cameraStamp = ""
        cameraFw = ""
        invalidate()
    }
    fun updatePort(raw: String) {
        port = raw.filter(Char::isDigit).take(5)
        connected = ""
        probeMeta = ""
        invalidate()
    }
    fun useBackupA5Sha(digest: String) {
        wbiDigest = digest.trim().lowercase().take(64)
        error = false
        title = "已填入 WBI1 摘要"
        result = "已将备份记录中的 nflasha5 SHA-256 填入下方修复校验框，请选择对应的 60 MiB nflasha5.bin 文件。"
    }
    fun log(s: String) {
        history = (history + "\n" + s).takeLast(180000)
    }
    fun failed(s: String) {
        error = true
        busy = false
        nativeBusy = false
        pending = null
        result = s
        message = ""
        log("$title · $s")
    }
    fun alert(s: String) {
        if (!busy) { error = true; result = s; log(s) }
    }

    private fun begin(name: String) {
        title = name
        progress = 0f
        speed = 0f
        cells = emptyList()
        busy = true
        error = false
        message = "准备中"
        result = ""
        live = ""
        log("\n$name · ${java.util.Date()}")
    }

    fun refreshStorage(context: Context) {
        worker.execute {
            val entries = runCatching { Files.listBackups(context) }.getOrDefault(emptyList())
            val info = runCatching { Files.storageSummary(context) }.getOrDefault("")
            ui.post {
                localBackups = entries
                storageInfo = info
            }
        }
    }

    fun local(name: String, context: Context? = null, refreshAfter: Boolean = false, work: () -> String) {
        if (busy) return
        operation = "local"
        begin(name)
        worker.execute {
            val output = runCatching(work)
            val entries = if (refreshAfter && context != null) runCatching { Files.listBackups(context) }.getOrNull() else null
            val info = if (refreshAfter && context != null) runCatching { Files.storageSummary(context) }.getOrNull() else null
            ui.post {
                if (entries != null) localBackups = entries
                if (info != null) storageInfo = info
                output.fold({ busy = false; message = ""; result = it; log(it) },
                    { failed(it.message ?: "文件操作失败") })
            }
        }
    }

    fun clearCache(context: Context) {
        local("清理导入缓存", context, refreshAfter = true) {
            val msg = Files.clearWorkCache(context)
            ui.post {
                image = ""; imageName = ""; imageStamp = ""; sha = ""; factory = false
                bootMatchesLeak = null; libobjStock = null; internalFiles = emptyList()
                soName = ""; injectedFile = ""
                base = ""; baseName = ""; wbiName = ""
                invalidate()
            }
            msg
        }
    }

    fun deleteBackup(context: Context, dirName: String) {
        local("删除备份", context, refreshAfter = true) {
            Files.deleteBackup(context, dirName)
        }
    }

    fun import(context: Context, uri: Uri, slot: String) {
        if (busy) return
        if (slot != "so") invalidate()
        operation = "import"
        begin("导入文件")
        worker.execute {
            val output = runCatching {
                Files.import(context, uri, slot) { pct, desc ->
                    ui.post {
                        if (busy && operation == "import") {
                            progress = pct
                            message = desc
                        }
                    }
                }
            }
            val info = runCatching { Files.storageSummary(context) }.getOrNull()
            ui.post {
                if (info != null) storageInfo = info
                output.fold({ (file, display) ->
                    busy = false
                    message = ""
                    progress = 1f
                    result = "已导入 $display"
                    log(result)
                    when (slot) {
                        "image" -> {
                            image = file; imageName = display; imageStamp = ""
                            sha = ""; factory = false; bootMatchesLeak = null
                            libobjStock = null; internalFiles = emptyList()
                            start(context, "audit")
                        }
                        "base" -> { base = file; baseName = display; diff = true }
                        "wbi" -> { wbiName = display; wbiDigest = "" }
                        "so" -> { soName = display }
                    }
                }, { failed(it.message ?: "导入失败") })
            }
        }
    }

    private fun parseAuditDetails(data: JSONObject) {
        sha = data.optString("sha", sha)
        factory = data.optBoolean("factory", false)
        imageStamp = data.optString("imageStamp", "")
        bootMatchesLeak = if (data.isNull("bootMatchesLeak")) null else data.optBoolean("bootMatchesLeak")
        libobjStock = if (data.isNull("libobjStock")) null else data.optBoolean("libobjStock")
        val arr = data.optJSONArray("internalFiles")
        internalFiles = if (arr == null) emptyList() else List(arr.length()) { i ->
            val o = arr.getJSONObject(i)
            InternalFileItem(
                path = o.optString("path"),
                exists = o.optBoolean("exists"),
                size = o.optLong("size", 0L),
                sha256 = o.optString("sha256", "").takeIf { it.isNotBlank() },
            )
        }
    }

    fun start(context: Context, op: String, approved: Boolean = false, high: Boolean = false) {
        if (busy) return
        val local = op == "audit" || op == "preview" || op == "injectSo"
        if (!local && !hardware) return alert("请先启用硬件模式")
        val skipOnlineCheck = local || op == "probe" || op == "scanWifi" || op == "picoInject"
        if (!skipOnlineCheck && !online) return alert("请先探测当前设备")
        if (op == "scanWifi" && !wifi) return alert("请先切换到 Wi-Fi 通道")
        if (op == "injectSo" && (image.isBlank() || soName.isBlank())) {
            return alert("请先导入 300 MiB 底包镜像与 appFwBoot_real.so")
        }
        val needHigh = isHighRiskOp(op)
        if (op in writes && (!approved || (needHigh && !high))) return alert("需要确认风险")
        if (op == "flash" && !ready) return alert("请先对当前设置执行预演")
        if (op in writes && op != "picoInject") {
            val battery = context.getSystemService(BatteryManager::class.java).getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY)
            if (battery in 0..19) return alert("手机电量不足 20%，请先充电")
        }
        if (op == "probe") { connected = ""; probeMeta = ""; cameraStamp = ""; cameraFw = "" }
        if (op == "audit") {
            sha = ""; factory = false; imageStamp = ""
            bootMatchesLeak = null; libobjStock = null; internalFiles = emptyList()
        }
        if (op in writes || op == "preview" || op == "audit" || op == "injectSo") invalidate()

        val nativeOp = if (op == "workspaceReset") "workspace" else op
        val taskChannel = if (op == "picoInject") "pico" else channel
        val taskEndpoint = if (op == "picoInject") picoDevice else endpoint
        val usbRole = when {
            op == "picoInject" -> UsbRole.PICO
            local -> null
            channel == "fastboot" -> UsbRole.FASTBOOT
            channel == "usb" -> UsbRole.SONY_USB
            else -> null
        }
        val subnet = if (op == "scanWifi") runCatching { wifiSubnetHints(context) }.getOrDefault("192.168.122.1/32") else ""
        val picoDur = picoDuration.trim().toIntOrNull()?.coerceIn(5, 120) ?: 15

        operation = op
        begin(titles.getValue(op))
        val bytes = JSONObject()
            .put("op", nativeOp)
            .put("root", context.filesDir.absolutePath)
            .put("channel", taskChannel)
            .put("endpoint", taskEndpoint)
            .put("port", portNum)
            .put("image", image)
            .put("sha", sha)
            .put("diff", diff)
            .put("base", base)
            .put("reset", reset)
            .put("clearFuse", wifi && clearFuse)
            .put("a5Sha", wbiDigest.trim())
            .put("acknowledged", approved)
            .put("highRisk", high)
            .put("subnet", subnet)
            .put("enablePreload", enablePreload)
            .put("doReset", op == "workspaceReset")
            .put("picoDuration", picoDur)
            .put("picoNoReset", picoNoReset)
            .put("soFile", "boot.so")
            .toString().toByteArray()
        val task = Task(op, taskEndpoint, taskChannel, usbRole, bytes)
        if (local) {
            worker.execute {
                val output = runCatching { invoke(task, null) }
                ui.post { finish(context.applicationContext, task, output) }
            }
        } else {
            pending = task
            runCatching { context.startForegroundService(Intent(context, TransferService::class.java)) }
                .onFailure { failed(it.message ?: "无法启动任务") }
        }
    }

    fun invoke(task: Task, pipe: UsbPipe?): JSONObject {
        ui.post { nativeBusy = true }
        val reply = JSONObject(Core.execute(task.json, pipe).decodeToString())
        reply.put("status", JSONObject(Core.snapshot().decodeToString()))
        return reply
    }

    fun poll(snapshot: JSONObject) {
        progress = (snapshot.optDouble("progress",0.0).toFloat() / 100).coerceIn(0f,1f)
        speed = snapshot.optDouble("speed",0.0).toFloat()
        message = snapshot.optString("message")
        cells = snapshot.optJSONArray("blocks").strings()
        live = snapshot.optJSONArray("logs").strings().joinToString("\n")
    }

    fun finish(context: Context, task: Task, output: Result<JSONObject>) {
        nativeBusy = false
        if (confirm == "cancel") confirm = ""
        val op = task.operation
        val hint = if (op in writes && op != "picoInject") {
            "\n请保持相机供电。已写入的数据不会自动回滚，请先检查日志和设备状态。"
        } else ""
        val data = output.getOrElse {
            if (op != "picoInject") { connected = ""; probeMeta = "" }
            failed((it.message ?: "任务异常终止") + hint)
            return
        }
        poll(data.getJSONObject("status"))
        log(live)
        live = ""
        if (data.has("error")) {
            val errMsg = data.optString("error")
            if (errMsg.startsWith("NEED_SVC_PERMISSION:") && task.channel == "usb") {
                busy = false
                error = false
                message = ""
                result = errMsg.removePrefix("NEED_SVC_PERMISSION:").trim()
                log(result)
                pendingSvcRetryOp = op
                return
            }
            if (op != "audit" && op != "preview" && op != "scanWifi" && op != "injectSo" && op != "picoInject") {
                connected = ""
                probeMeta = ""
            }
            failed(errMsg + hint)
            return
        }
        result = data.optJSONArray("lines").strings().filter { it.isNotBlank() }.joinToString("\n")
        message = ""
        when (op) {
            "audit" -> parseAuditDetails(data)
            "injectSo" -> {
                parseAuditDetails(data)
                val genName = data.optString("injectedFile", "nflasha15_injected.bin")
                injectedFile = genName
                image = "image.bin"
                imageName = genName
                refreshStorage(context)
            }
            "scanWifi" -> {
                val arr = data.optJSONArray("candidates")
                val list = if (arr == null) emptyList() else List(arr.length()) { i ->
                    val o = arr.getJSONObject(i)
                    WifiCandidate(
                        ip = o.optString("ip"),
                        port = o.optInt("port", portNum),
                        latencyMs = o.optDouble("latencyMs", 0.0),
                        source = o.optString("source"),
                    )
                }.filter { it.ip.isNotBlank() }
                wifiCandidates = list
                if (list.size == 1 && !online) {
                    selectWifiIp(list.single().ip)
                }
            }
            "probe" -> {
                if (endpoint.isBlank() || task.endpoint != endpoint) {
                    connected = ""
                    probeMeta = ""
                    failed("探测期间设备发生变化，请重新连接")
                    return
                }
                connected = target
                cameraFw = data.optString("cameraFw", "")
                cameraStamp = data.optString("astraStamp", "")
                val parts = mutableListOf<String>()
                if (cameraFw.isNotBlank()) parts.add("机身固件：$cameraFw")
                if (cameraStamp.isNotBlank()) parts.add("相机版本：$cameraStamp")
                data.optString("failV2", "").takeIf { it.isNotBlank() }?.let { parts.add("熔断计数：$it") }
                if (!data.isNull("wbiPresent")) {
                    val present = data.optBoolean("wbiPresent")
                    val nz = data.optInt("wbiNonzeroBytes", 0)
                    parts.add(if (present) "WBI1 头：存在暖启动快照 ($nz/512 B 非零)" else "WBI1 头：已清零 ($nz/512 B)")
                }
                probeMeta = parts.joinToString("  ·  ")
            }
            "preview" -> { preview = key; planText = result; step = 3 }
            "flash" -> {
                val reminder = WbiReminder(isFastboot = task.channel == "fastboot", isRestoreFactory = false)
                wbiReminder = reminder
                showWbiBanner = reminder
            }
            "restore" -> {
                connected = ""
                probeMeta = ""
                val reminder = WbiReminder(isFastboot = task.channel == "fastboot", isRestoreFactory = true)
                wbiReminder = reminder
                showWbiBanner = reminder
            }
            "clearWbi" -> {
                connected = ""
                probeMeta = ""
                showWbiBanner = null
            }
            "reboot", "restoreWbi" -> {
                connected = ""
                probeMeta = ""
            }
            "backup", "backupAll", "logs" -> refreshStorage(context)
        }
        busy = false
        log(result)
    }
}
