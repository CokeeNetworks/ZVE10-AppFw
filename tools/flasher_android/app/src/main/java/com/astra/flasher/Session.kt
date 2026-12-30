package com.astra.flasher

import android.content.Context
import android.content.Intent
import android.hardware.usb.UsbManager
import android.net.Uri
import android.os.BatteryManager
import androidx.compose.runtime.*
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

internal fun JSONArray?.strings() = if (this == null) emptyList() else List(length()) { optString(it) }
internal val titles = mapOf(
    "audit" to "镜像体检", "probe" to "连接并探测", "preview" to "零写入预演",
    "flash" to "正式刷写 /usr", "backup" to "备份 /usr 和 WBI1", "backupAll" to "备份全部分区",
    "logs" to "拉取相机日志", "resetFuse" to "重置熔断计数", "reboot" to "重启相机",
    "restore" to "恢复原厂 /usr", "restoreWbi" to "修复 WBI1", "clearWbi" to "清除 WBI1 头"
)
internal val writes = setOf("flash", "restore", "restoreWbi", "clearWbi", "resetFuse", "reboot")
internal val wbiWrites = setOf("restoreWbi", "clearWbi")

internal object Session {
    var page by mutableIntStateOf(0)
    var step by mutableIntStateOf(0)
    var hardware by mutableStateOf(false)
    var wifi by mutableStateOf(true)
    var ip by mutableStateOf("192.168.122.1")
    var usb by mutableStateOf("")
    var connected by mutableStateOf("")
    var image by mutableStateOf("")
    var imageName by mutableStateOf("")
    var base by mutableStateOf("")
    var baseName by mutableStateOf("")
    var wbiName by mutableStateOf("")
    var wbiDigest by mutableStateOf("")
    var sha by mutableStateOf("")
    var factory by mutableStateOf(false)
    var diff by mutableStateOf(false)
    var reset by mutableStateOf(false)
    var clearFuse by mutableStateOf(false)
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
    var pending: Task? = null
    val endpoint get() = if (wifi) ip.trim() else usb
    val target get() = if (wifi) "Wi-Fi · $endpoint:7777" else "Fastboot · $endpoint"
    val online get() = hardware && endpoint.isNotBlank() && connected == target
    val key get() = listOf(target, sha, image, base, diff, reset, clearFuse).joinToString("|")
    val ready get() = preview == key && sha.isNotBlank()
    fun invalidate() { preview = ""; planText = ""; confirm = "" }
    fun offline() {
        hardware = false
        connected = ""
        usb = ""
        invalidate()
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

    fun local(name: String, work: () -> String) {
        if (busy) return
        operation = "local"
        begin(name)
        worker.execute {
            val output = runCatching(work)
            ui.post {
                output.fold({ busy = false; message = ""; result = it; log(it) },
                    { failed(it.message ?: "文件操作失败") })
            }
        }
    }

    fun import(context: Context, uri: Uri, slot: String) {
        if (busy) return
        invalidate()
        operation = "import"
        begin("导入文件")
        worker.execute {
            val output = runCatching { Files.import(context, uri, slot) }
            ui.post {
                output.fold({ (file, display) ->
                    busy = false
                    message = ""
                    result = "已导入 $display"
                    log(result)
                    when (slot) {
                        "image" -> {
                            image = file; imageName = display; sha = ""; factory = false
                            start(context, "audit")
                        }
                        "base" -> { base = file; baseName = display; diff = true }
                        "wbi" -> { wbiName = display; wbiDigest = "" }
                    }
                }, { failed(it.message ?: "导入失败") })
            }
        }
    }

    fun start(context: Context, op: String, approved: Boolean = false, high: Boolean = false) {
        if (busy) return
        val local = op == "audit" || op == "preview"
        if (!local && !hardware) return alert("请先启用硬件模式")
        if (!local && op != "probe" && !online) return alert("请先探测当前设备")
        if (op in writes && (!approved || (op in wbiWrites && !high))) return alert("需要确认风险")
        if (op == "flash" && !ready) return alert("请先对当前设置执行预演")
        if (op in writes) {
            val battery = context.getSystemService(BatteryManager::class.java).getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY)
            if (battery in 0..19) return alert("手机电量不足 20%，请先充电")
        }
        if (op == "probe") connected = ""
        if (op == "audit") { sha = ""; factory = false }
        if (op in writes || op == "preview" || op == "audit") invalidate()
        operation = op
        begin(titles.getValue(op))
        val bytes = JSONObject().put("op",op).put("root",context.filesDir.absolutePath)
            .put("channel",if (wifi) "wifi" else "fastboot").put("endpoint",endpoint)
            .put("image",image).put("sha",sha).put("diff",diff).put("base",base)
            .put("reset",reset).put("clearFuse",wifi && clearFuse)
            .put("a5Sha",wbiDigest.trim()).put("acknowledged",approved).put("highRisk",high)
            .toString().toByteArray()
        val task = Task(op, endpoint, wifi, bytes)
        if (local) {
            worker.execute {
                val output = runCatching { invoke(task,null) }
                ui.post { finish(task,output) }
            }
        } else {
            pending = task
            runCatching { context.startForegroundService(Intent(context, TransferService::class.java)) }
                .onFailure { failed(it.message ?: "无法启动任务") }
        }
    }

    fun invoke(task: Task, pipe: UsbPipe?): JSONObject {
        ui.post { nativeBusy = true }
        val reply = JSONObject(Core.execute(task.json,pipe).decodeToString())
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

    fun finish(task: Task, output: Result<JSONObject>) {
        nativeBusy = false
        if (confirm == "cancel") confirm = ""
        val op = task.operation
        val hint = if (op in writes) "\n请保持相机供电。已写入的数据不会自动回滚，请先检查日志和设备状态。" else ""
        val data = output.getOrElse {
            connected = ""
            failed((it.message ?: "任务异常终止") + hint)
            return
        }
        poll(data.getJSONObject("status"))
        log(live)
        live = ""
        if (data.has("error")) {
            if (op != "audit" && op != "preview") connected = ""
            failed(data.optString("error") + hint)
            return
        }
        result = data.optJSONArray("lines").strings().filter { it.isNotBlank() }.joinToString("\n")
        message = ""
        when (op) {
            "audit" -> { sha = data.getString("sha"); factory = data.optBoolean("factory") }
            "probe" -> {
                if (endpoint.isBlank() || task.endpoint != endpoint) {
                    connected = ""
                    failed("探测期间设备发生变化，请重新连接")
                    return
                }
                connected = target
            }
            "preview" -> { preview = key; planText = result; step = 3 }
            "flash", "restore", "reboot", "restoreWbi", "clearWbi" -> connected = ""
        }
        busy = false
        log(result)
    }
}
