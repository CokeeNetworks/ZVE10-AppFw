package com.astra.flasher

import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.*
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.List
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.*
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.*
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.*
import com.astra.flasher.Session as S

private typealias Action = (String) -> Unit
private val mint = Color(0xff74e5bf)
private val night = Color(0xff102d29)
private val warm = Color(0xffffad72)
private val light = lightColorScheme(primary = Color(0xff006954), onPrimary = Color.White,
    primaryContainer = Color(0xffbcf4dd), onPrimaryContainer = Color(0xff063f31),
    background = Color(0xfff1f5f3), surface = Color.White, onSurface = Color(0xff132e29),
    surfaceVariant = Color(0xffe3ede8), onSurfaceVariant = Color(0xff46605a),
    secondaryContainer = Color(0xffcaf4e5), onSecondaryContainer = night,
    tertiaryContainer = Color(0xfffff0d6), onTertiaryContainer = Color(0xff4f2c00),
    outline = Color(0xff748b83))
private val dark = darkColorScheme(primary = mint, onPrimary = night,
    primaryContainer = Color(0xff194c40), onPrimaryContainer = mint,
    background = Color(0xff0d1715), surface = Color(0xff182623), onSurface = Color(0xffe4f3ee),
    surfaceVariant = Color(0xff223a34), onSurfaceVariant = Color(0xffb5cfc4),
    secondaryContainer = Color(0xff194c40), onSecondaryContainer = mint,
    tertiaryContainer = Color(0xff452d0a), onTertiaryContainer = Color(0xffffdfa8),
    outline = Color(0xff78958a))
private val palette @Composable get() = MaterialTheme.colorScheme
private val full = Modifier.fillMaxWidth()

@Composable
private fun CardBlock(title: String, content: @Composable ColumnScope.() -> Unit) {
    Surface(full, shape = RoundedCornerShape(22.dp), color = palette.surface) {
        Column(Modifier.padding(18.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Text(title, fontSize = 18.sp, fontWeight = FontWeight.Bold)
            content()
        }
    }
}

@Composable
private fun Hint(text: String) {
    Text(text, color = palette.onSurfaceVariant, fontSize = 13.sp, lineHeight = 20.sp)
}

@Composable
private fun Tile(label: String, selected: Boolean, onChange: (Boolean) -> Unit) {
    Row(full.clickable(enabled = !S.busy) { onChange(!selected) },
        verticalAlignment = Alignment.CenterVertically) {
        Text(label, Modifier.weight(1f), fontSize = 15.sp)
        Switch(checked = selected, onCheckedChange = onChange, enabled = !S.busy)
    }
}

@Composable
private fun Do(label: String, enabled: Boolean = true, main: Boolean = false, onClick: () -> Unit) {
    val mod = full.heightIn(min = 48.dp)
    if (main) Button(onClick, mod, enabled && !S.busy) { Text(label, fontWeight = FontWeight.Bold) }
    else OutlinedButton(onClick, mod, enabled && !S.busy) { Text(label) }
}

@Composable
private fun Hero() {
    val headlines = listOf("连接相机","选择镜像","预演核对","执行刷写")
    val subtitle = listOf("确认目标设备和连接方式","从手机导入镜像或离线 .so 注入","检查变更范围与续传状态","确认目标后再开始写入")
    Surface(full, shape = RoundedCornerShape(24.dp), color = night, contentColor = Color.White) {
        Box {
            Canvas(Modifier.align(Alignment.CenterEnd).size(142.dp)) {
                val c = Offset(size.width * .8f, size.height * .45f)
                for (i in 1..6) {
                    val r = size.width * (.09f + .078f * i)
                    drawCircle(mint.copy(alpha = .13f), r, c, style = Stroke(1.dp.toPx()))
                    drawArc(if (i==4) warm else mint.copy(alpha=.53f), 148f + i*25, 48f,
                        false, c-Offset(r,r), Size(2*r,2*r), style = Stroke(3.dp.toPx(),cap=StrokeCap.Round))
                }
                drawCircle(mint, 5.dp.toPx(), c)
            }
            Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(7.dp)) {
                Text("SONY  ZV-E10    /    0${S.step+1}  OF  04",fontSize=11.sp, color=mint,
                    fontFamily=FontFamily.Monospace,letterSpacing=1.sp)
                Text(headlines[S.step],fontSize=27.sp,fontWeight=FontWeight.Bold)
                Text(subtitle[S.step],fontSize=13.sp,color=Color(0xffcee7e0))
                Spacer(Modifier.height(6.dp))
                Row(full, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    repeat(4) { index ->
                        Box(Modifier.weight(1f).height(4.dp).clip(CircleShape)
                            .background(if(index<=S.step) mint else Color.White.copy(alpha=.2f)))
                    }
                }
            }
        }
    }
}

@Composable
private fun Channel(action: Action) {
    CardBlock("连接方式") {
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            listOf("wifi" to "Wi-Fi", "fastboot" to "Fastboot", "usb" to "USB 开机").forEach { (id, name) ->
                FilterChip(
                    selected = S.channel == id,
                    enabled = !S.busy,
                    onClick = { S.switchChannel(id) },
                    label = { Text(name, fontSize = 13.sp) },
                    modifier = Modifier.weight(1f),
                )
            }
        }
        when (S.channel) {
            "wifi" -> {
                Row(full, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedTextField(
                        S.ip,
                        { S.selectWifiIp(it.filter { c -> c.isDigit() || c == '.' }.take(15)) },
                        Modifier.weight(1.7f),
                        enabled = !S.busy,
                        singleLine = true,
                        label = { Text("相机 IPv4") },
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                    )
                    OutlinedTextField(
                        S.port,
                        { S.updatePort(it) },
                        Modifier.weight(0.9f),
                        enabled = !S.busy,
                        singleLine = true,
                        label = { Text("端口") },
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    )
                }
                Hint("支持自定义 TCP 端口（默认 7777）。请连接可信的相机热点或同一局域网，相机需运行 Astra Wi-Fi Agent。")
                if (S.hardware) {
                    Row(full, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton({ action("scanWifi") }, Modifier.weight(1f).heightIn(min = 46.dp), enabled = !S.busy) {
                            Text("扫描局域网 (${S.portNum})")
                        }
                        OutlinedButton({ action("hotspot") }, Modifier.weight(1f).heightIn(min = 46.dp), enabled = !S.busy) {
                            Text("填热点网关")
                        }
                    }
                    if (S.wifiCandidates.isNotEmpty()) {
                        Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                            Hint("发现的局域网相机（点击选用）：")
                            S.wifiCandidates.forEach { cand ->
                                FilterChip(
                                    selected = S.ip.trim() == cand.ip,
                                    enabled = !S.busy,
                                    onClick = { S.selectWifiIp(cand.ip) },
                                    label = { Text("${cand.ip}:${cand.port}  ·  ${"%.1f".format(cand.latencyMs)} ms  ·  ${cand.source}") },
                                    modifier = full,
                                )
                            }
                        }
                    }
                }
            }
            "fastboot" -> {
                Hint("连接已进入 Fastboot (18D1:4EE0) 的相机（支持刚注入 stage1 自动接管升级至 stage2 或已有 stage2 长会话），使用支持数据的 OTG 线。")
            }
            else -> {
                Hint("手机 OTG 直连正常开机的 ZV-E10（相机菜单 USB 连接设为「大容量存储」），完整兼容 2.02 FileControl 与 2.03 Jiritsu，用于原厂备份、清熔断和一键部署 Wi-Fi Agent。")
            }
        }
        if (S.online) {
            Text("已连接 · ${S.target}", color = palette.primary, fontWeight = FontWeight.Medium)
            if (S.probeMeta.isNotBlank()) Hint(S.probeMeta)
        }
        if (!S.hardware) Do("启用硬件模式", main=true) { action("enable") }
        else Do("连接并探测", main=true) { action("probe") }
    }
}

@Composable
private fun WbiReminderBanner(reminder: WbiReminder, action: Action) {
    Surface(
        full,
        shape = RoundedCornerShape(20.dp),
        color = palette.tertiaryContainer,
        contentColor = palette.onTertiaryContainer,
    ) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text("刷机完成 · 请清除 WBI1 前 512 字节", fontWeight = FontWeight.Bold, fontSize = 15.sp)
            Text(
                if (reminder.isFastboot) {
                    "请务必清除 WBI1 (nflasha5) 分区头前 512 字节，避免旧暖启动快照与新固件不匹配导致异常。清零仅影响偏移 0x0 的 512 字节，可随时用原厂 nflasha5 备份恢复。"
                } else {
                    "Wi-Fi 刷写已完成。建议切入有线 Fastboot 后在「维护 → 清除 WBI1 头」清零前 512 字节，避免旧暖启动快照冲突。"
                },
                fontSize = 13.sp,
                lineHeight = 19.sp,
            )
            Row(full, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                if (reminder.isFastboot && S.online && S.isFastboot) {
                    Button({ action("clearWbi") }, Modifier.weight(1f), enabled = !S.busy) {
                        Text("立即清除 WBI1 头")
                    }
                } else {
                    OutlinedButton({ S.page = 1 }, Modifier.weight(1f), enabled = !S.busy) {
                        Text("前往维护页")
                    }
                }
                TextButton({ S.showWbiBanner = null }, enabled = !S.busy) { Text("稍后") }
            }
        }
    }
}

@Composable
private fun AuditDetailsBlock() {
    var expanded by remember(S.sha) { mutableStateOf(false) }
    if (S.cameraStamp.isNotBlank() && S.imageStamp.isNotBlank()) {
        Surface(full, shape = RoundedCornerShape(14.dp), color = palette.secondaryContainer) {
            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text("版本对比（相机 → 目标镜像）", fontWeight = FontWeight.SemiBold, fontSize = 13.sp)
                Text("相机当前：${S.cameraStamp}", fontFamily = FontFamily.Monospace, fontSize = 12.sp)
                Text("目标镜像：${S.imageStamp}", fontFamily = FontFamily.Monospace, fontSize = 12.sp)
            }
        }
    } else if (S.imageStamp.isNotBlank()) {
        Hint("目标镜像版本戳：${S.imageStamp}")
    }
    val flags = buildList {
        S.bootMatchesLeak?.let { add(if (it) "✓ appFwBoot = LeakTracer" else "⚠ appFwBoot 与 LeakTracer 不一致") }
        S.libobjStock?.let { add(if (it) "✓ 原厂 libObj.so 完好" else "⚠ libObj.so 非原厂哈希") }
    }
    if (flags.isNotEmpty()) {
        Text(flags.joinToString("  ·  "), fontSize = 12.sp, color = palette.primary)
    }
    if (S.internalFiles.isNotEmpty()) {
        TextButton({ expanded = !expanded }) {
            Text(if (expanded) "收起内部文件体检明细 (${S.internalFiles.size})" else "展开内部文件体检明细 (${S.internalFiles.size})")
        }
        if (expanded) {
            Surface(full, shape = RoundedCornerShape(14.dp), color = palette.surfaceVariant) {
                Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    S.internalFiles.forEach { item ->
                        val mark = if (item.exists) "✓" else "✗"
                        val shaShort = item.sha256?.take(16)?.let { " · $it…" } ?: ""
                        Text(
                            "$mark ${item.path} (${Files.formatSize(item.size)}$shaShort)",
                            fontFamily = FontFamily.Monospace,
                            fontSize = 11.sp,
                            lineHeight = 16.sp,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun Wizard(action: Action) {
    Hero()
    when (S.step) {
        0 -> {
            Channel(action)
            if (S.isUsb) {
                Surface(full, shape = RoundedCornerShape(16.dp), color = palette.surfaceVariant) {
                    Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        Hint("USB 开机模式用于原厂备份、清熔断和部署 Wi-Fi Agent，不直接刷写 /usr 分区。正式刷写请切换到「Wi-Fi」或「Fastboot」通道。")
                        OutlinedButton({ S.page = 1 }, full) { Text("前往维护页执行备份 / 部署 Wi-Fi Agent") }
                    }
                }
            } else {
                Do(if (S.online) "下一步 · 选择镜像" else "跳过连接，离线选择镜像") { S.step = 1 }
            }
        }
        1 -> {
            CardBlock("目标镜像") {
                Hint(S.imageName.ifEmpty { "选择 300 MiB 的 nflasha15 镜像或对应发布包。也可在「维护」页将新 appFwBoot_real.so 离线注入到底包。" })
                Do(if (S.imageName.isBlank()) "从手机导入" else "更换镜像", main=S.sha.isEmpty()) { action("image") }
                if (S.sha.isNotEmpty()) {
                    Text(if (S.factory) "已知原厂镜像" else "镜像体检通过", color = palette.primary, fontWeight = FontWeight.Medium)
                    Hint("SHA-256")
                    SelectionContainer { Text(S.sha, fontFamily = FontFamily.Monospace, fontSize = 12.sp) }
                    AuditDetailsBlock()
                }
                Tile("差量写入", S.diff) { S.diff = it; S.invalidate() }
                if (S.diff) {
                    Hint(S.baseName.ifEmpty { "选择相机当前使用的完整基准镜像" })
                    Do("导入基准镜像") { action("base") }
                }
            }
            Do("下一步 · 核对计划", S.sha.isNotEmpty() && (!S.diff || S.base.isNotEmpty()), true) { S.step = 2 }
        }
        2 -> {
            CardBlock("写入计划") {
                Text("${if (S.diff) "差量" else "全量"}  /  nflasha15  /  300 MiB")
                Hint("${S.target}  ·  256 KiB 分块")
                Tile("忽略旧断点，重新写入", S.reset) { S.reset = it; S.invalidate() }
                if (S.wifi) Tile("写前重置熔断计数", S.clearFuse) { S.clearFuse = it; S.invalidate() }
                Hint("预演只读取本地文件。正式写入前会核对跳过区间，写后强制回读。请预留至少 300 MiB 可用内存。")
                Do("运行零写入预演", enabled = !S.isUsb, main = true) { action("preview") }
            }
        }
        3 -> {
            S.showWbiBanner?.let { WbiReminderBanner(it, action) }
            if (S.ready) CardBlock("预演结果") {
                SelectionContainer { Text(S.planText, fontSize = 14.sp) }
                Hint("写入对象 · ${S.target}")
            }
            if (!S.online || S.isUsb) {
                Channel(action)
                Hint("请使用 Wi-Fi 或 Fastboot 连接相机。如果目标或端口变化，请返回上一步重新预演。")
            }
            if (!S.ready) Do("重新核对计划") { S.step = 2 }
            Do("开始正式刷写", S.online && !S.isUsb && S.ready, true) { action("flash") }
        }
    }
    if (S.step > 0) TextButton({ S.step-- }, enabled = !S.busy) { Text("返回上一步") }
}

@Composable
private fun Maintenance(action: Action) {
    Channel(action)
    CardBlock("备份与导出") {
        Hint("备份先写入应用私有目录（支持 Wi-Fi / Fastboot / USB 开机模式）。完成后请导出到独立位置，卸载应用会删除内部数据。")
        Do("备份 /usr 和 WBI1", S.online, true) { action("backup") }
        Do("备份全部分区", S.online) { action("backupAll") }
        Do("导出并复核所有备份") { action("export") }
    }
    when (S.channel) {
        "wifi" -> CardBlock("无线维护") {
            Do("重置熔断计数", S.online) { action("resetFuse") }
            Do("重启相机", S.online) { action("reboot") }
        }
        "fastboot" -> {
            CardBlock("Fastboot 控制与原厂恢复") {
                Do("重启相机 (Fastboot)", S.online) { action("reboot") }
                HorizontalDivider()
                Hint(if (S.factory) "已选原厂镜像：${S.imageName}" else "请在刷写页导入已知原厂镜像。恢复会先自动预演，再全量写入和回读。")
                Do("恢复原厂 /usr", S.online && S.factory && S.sha.isNotBlank()) { action("restore") }
            }
            CardBlock("WBI1 · 高风险") {
                Hint("只操作 nflasha5 开头 512 字节。清除会禁用暖启动快照，修复需要本机 60 MiB 完整备份和备份时保存的摘要。")
                Do("清除 WBI1 头", S.online) { action("clearWbi") }
                HorizontalDivider()
                Do(S.wbiName.ifBlank { "选择 nflasha5.bin" }) { action("wbi") }
                OutlinedTextField(
                    S.wbiDigest,
                    { S.wbiDigest = it.trim().take(64) },
                    full,
                    enabled = !S.busy,
                    label = { Text("备份时保存的 SHA-256") },
                )
                Do(
                    "修复 WBI1",
                    S.online && S.wbiName.isNotBlank() && S.wbiDigest.matches(Regex("[0-9a-fA-F]{64}")),
                ) { action("restoreWbi") }
            }
        }
        else -> {
            CardBlock("USB 开机模式维护（2.02 / 2.03）") {
                Hint("自动适配 2.02 FileControl 与 2.03 Jiritsu（首次从 MSC 切入服务模式 054C:0336 时系统会再次弹出 USB 授权窗口，点允许即可自动继续）。")
                Do("重置熔断计数", S.online) { action("resetFuse") }
                HorizontalDivider()
                Tile("部署时同步写入 /etc/ld.so.preload（开机自启）", S.enablePreload) { S.enablePreload = it }
                Do("一键部署 Wi-Fi Agent", S.online, main = true) { action("deployAgent") }
                HorizontalDivider()
                Hint("2.03 Jiritsu 临时工作区（/tmp/jiritsu）维护：异常中断后可先只读检查，取电池 5 秒冷启动后再执行清理。")
                Row(full, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton({ action("workspace") }, Modifier.weight(1f), enabled = S.online && !S.busy) {
                        Text("检查工作区")
                    }
                    OutlinedButton({ action("workspaceReset") }, Modifier.weight(1f), enabled = S.online && !S.busy) {
                        Text("清理工作区", color = palette.error)
                    }
                }
            }
        }
    }
    CardBlock("Pico OTG 注入 stage1") {
        Hint("手机通过 OTG 连接刷有 zve10_uart_od 15 的 Raspberry Pi Pico，直接向相机注入 Fastboot stage1，无需电脑。完成后 30 秒内换接相机到手机并切至「Fastboot」探测即可自动升级 stage2。")
        Row(full, horizontalArrangement = Arrangement.spacedBy(10.dp), verticalAlignment = Alignment.CenterVertically) {
            OutlinedTextField(
                S.picoDuration,
                { S.picoDuration = it.filter(Char::isDigit).take(3) },
                Modifier.weight(1f),
                enabled = !S.busy,
                singleLine = true,
                label = { Text("注入窗口 (5~120 秒)") },
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
            )
        }
        Tile("跳过 GP27 自动复位（手动上电）", S.picoNoReset) { S.picoNoReset = it }
        Do("探测 Pico 并注入 stage1", S.hardware, main = false) { action("picoPrepare") }
    }
    CardBlock("离线 .so 快速注入镜像（纯 Rust）") {
        Hint("免电脑打包：将已编译的 32 位 ARM appFwBoot_real.so 同步注入 300 MiB 底包的 /lib/appFwBoot.so 与 /tool/LeakTracer.so，自动做 ABI/PT_TLS 门禁和全量离线体检，并设为当前刷写目标。")
        Hint("底包镜像：${S.imageName.ifBlank { "未选择（请先导入 300 MiB 底包 .bin 或 .zip）" }}")
        Hint("垫片 .so：${S.soName.ifBlank { "未选择 appFwBoot_real.so" }}")
        Row(full, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton({ action("image") }, Modifier.weight(1f), enabled = !S.busy) { Text("选底包镜像") }
            OutlinedButton({ action("so") }, Modifier.weight(1f), enabled = !S.busy) { Text("选 .so 文件") }
        }
        Do("纯 Rust 离线注入并体检", S.image.isNotBlank() && S.soName.isNotBlank(), main = true) { action("injectSo") }
        if (S.injectedFile.isNotBlank()) {
            Hint("最近已生成：${S.injectedFile}（已自动载入刷写向导）")
            Row(full, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton({ action("exportInjected") }, Modifier.weight(1f), enabled = !S.busy) { Text("导出新镜像") }
                Button({ S.page = 0; S.step = 2 }, Modifier.weight(1f), enabled = !S.busy) { Text("去预演刷写") }
            }
        }
    }
    CardBlock("本机备份与存储") {
        if (S.storageInfo.isNotBlank()) Hint(S.storageInfo)
        if (S.localBackups.isEmpty()) {
            Hint("应用内暂无备份记录。建议先在上方备份原厂 /usr 与 WBI1。")
        } else {
            S.localBackups.forEach { entry ->
                Surface(full, shape = RoundedCornerShape(14.dp), color = palette.surfaceVariant) {
                    Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        val tags = buildList {
                            if (entry.transport.isNotBlank()) add(entry.transport)
                            if (entry.hasA15) add("nflasha15")
                            if (entry.hasA5) add("nflasha5")
                        }.joinToString(" · ")
                        Text("${entry.label}  (${Files.formatSize(entry.totalBytes)})", fontWeight = FontWeight.SemiBold, fontSize = 14.sp)
                        Hint("${entry.filesCount} 个文件" + if (tags.isNotBlank()) " · $tags" else "")
                        if (!entry.a5Sha256.isNullOrBlank()) {
                            SelectionContainer {
                                Text("nflasha5 SHA-256: ${entry.a5Sha256}", fontFamily = FontFamily.Monospace, fontSize = 11.sp)
                            }
                        }
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            if (!entry.a5Sha256.isNullOrBlank()) {
                                TextButton({ S.useBackupA5Sha(entry.a5Sha256) }, enabled = !S.busy) {
                                    Text("填入 WBI1 修复框")
                                }
                            }
                            TextButton({ S.deleteTarget = entry.dirName }, enabled = !S.busy) {
                                Text("删除", color = palette.error)
                            }
                        }
                    }
                }
            }
        }
        Row(full, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton({ action("refreshBackups") }, Modifier.weight(1f), enabled = !S.busy) {
                Text("刷新列表")
            }
            OutlinedButton({ action("clearCache") }, Modifier.weight(1f), enabled = !S.busy) {
                Text("清理导入缓存")
            }
        }
    }
}

@Composable
private fun Progress() {
    if (!S.busy && S.result.isBlank()) return
    val bg = when { S.error -> palette.errorContainer; S.busy -> palette.surface; else -> palette.primaryContainer }
    val fg = when { S.error -> palette.onErrorContainer; S.busy -> palette.onSurface; else -> palette.onPrimaryContainer }
    Surface(full, color = bg, contentColor = fg, shape = RoundedCornerShape(20.dp)) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(S.title + if (S.error) " · 未完成" else "", fontWeight = FontWeight.Bold)
            if (S.busy) {
                if (S.progress > 0) LinearProgressIndicator(progress = { S.progress }, modifier = full)
                else LinearProgressIndicator(full)
                Text(S.message, fontSize = 13.sp)
                if (S.speed > 0) Text("%.1f MiB/s".format(S.speed))
                if (S.nativeBusy && S.operation in setOf("backup","backupAll","preview","flash","restore","logs","picoInject"))
                    TextButton({ S.confirm = "cancel" }) { Text("请求中止") }
            } else if (!(S.ready && S.step == 3 && S.page == 0 && S.operation == "preview" && !S.error))
                SelectionContainer { Text(S.result, fontSize = 13.sp, lineHeight = 19.sp) }
            if (S.cells.isNotEmpty()) {
                val data = S.cells
                Canvas(full.height(10.dp)) {
                    val w = size.width / data.size
                    data.forEachIndexed { i, state ->
                        val color = when (state) {
                            "Verified" -> Color(0xff16a078)
                            "Written","Active" -> Color(0xff5086e1)
                            "Error" -> Color.Red
                            "Skip" -> Color(0xff77908a)
                            else -> Color(0xffbccac6)
                        }
                        drawRect(color, Offset(w * i, 0f), Size(w + .25f, size.height))
                    }
                }
                Text("灰色待写或跳过  ·  蓝色写入  ·  绿色已校验", fontSize = 11.sp)
            }
        }
    }
}

@Composable
private fun Confirm() {
    val op = S.confirm
    if (op.isBlank()) return
    val ctx = LocalContext.current.applicationContext
    val cancel = op == "cancel"
    val high = S.isHighRiskOp(op)
    var backup by remember(op) { mutableStateOf(false) }
    var risk by remember(op) { mutableStateOf(false) }
    var extra by remember(op) { mutableStateOf(false) }
    val extraLabel = when (op) {
        "deployAgent" -> "确认向相机写入 /etc/ld.so.preload（保留原厂 libefence）"
        "workspaceReset" -> "确认已拔 USB 并取下电池至少 5 秒完成冷启动"
        else -> "授权操作 nflasha5 前 512 字节"
    }
    val checks = if (cancel) emptyList() else listOf(
        (if (op == "picoInject") "已确认 Pico 正确接入相机 UART 且固件为 zve10_uart_od 15" else "已确认目标并保存本机完整原厂备份") to backup,
        "已了解风险，保持供电和连接" to risk
    ) + if (high) listOf(extraLabel to extra) else emptyList()
    val canConfirm = cancel || (backup && risk && (!high || extra) && (op == "picoInject" || S.online))
    AlertDialog(
        onDismissRequest = { S.confirm = "" },
        title = { Text(if (cancel) "中止当前任务？" else titles.getValue(op)) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(if (op == "picoInject") "Pico OTG · ${S.picoDevice}" else S.target)
                if (op == "flash" || op == "restore") {
                    Text(S.imageName)
                    Text(S.sha, fontFamily = FontFamily.Monospace, fontSize = 12.sp)
                }
                if (op == "restoreWbi") Text(S.wbiName + "\n" + S.wbiDigest, fontSize = 12.sp)
                Text(when (op) {
                    "cancel" -> "中止不会自动回滚已写入内容，可能导致无法开机。请等待安全停止并保持供电。"
                    "clearWbi" -> "仅清除 WBI1 头。操作不可自动撤销。"
                    "restoreWbi" -> "写回引导头并回读校验。成功后相机会尝试重启。"
                    "reboot" -> "请确认没有其他任务正在操作相机。"
                    "resetFuse" -> "将重置错误计数并清理 Astra 临时状态。"
                    "deployAgent" -> if (S.enablePreload) {
                        "将推送内置 zve10_agent.so 并修改 /etc/ld.so.preload 以开机自启。2.03 完成后需取电池 5 秒重启。"
                    } else {
                        "将推送内置 zve10_agent.so 并做远端 SHA-256 回读校验（不修改 /etc/ld.so.preload）。"
                    }
                    "workspaceReset" -> "将校验现有 /tmp/jiritsu/libJit.so 摘要后执行清理。请确保已先拔线并取电池至少 5 秒。"
                    "picoInject" -> "将在 ${S.picoDuration.ifBlank { "15" }} 秒窗口内通过 Pico 向相机 UART 持续发送 stage1.bin 记录。退出时自动释放 UART。"
                    else -> "写入期间不要断开连接、切换网络或强制停止应用。中断可能导致相机无法启动。"
                }, color = palette.error)
                checks.forEachIndexed { i, pair ->
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Checkbox(pair.second, { v -> when (i) { 0 -> backup = v; 1 -> risk = v; else -> extra = v } })
                        Text(pair.first, fontSize = 14.sp)
                    }
                }
            }
        },
        confirmButton = {
            TextButton({
                S.confirm = ""
                if (cancel) { if (S.nativeBusy) Core.cancel() }
                else S.start(ctx, op, backup && risk, extra)
            }, enabled = canConfirm) { Text("确认执行", color = palette.error) }
        },
        dismissButton = { TextButton({ S.confirm = "" }) { Text("返回") } },
    )
}

@Composable
private fun WbiReminderModal(action: Action) {
    val reminder = S.wbiReminder ?: return
    val doneTitle = if (reminder.isRestoreFactory) "原厂 /usr 恢复已完成" else "正式刷写 /usr 已完成"
    AlertDialog(
        onDismissRequest = { S.wbiReminder = null },
        title = { Text("刷机完成 · 请清除 WBI1 分区头前 512 字节") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(doneTitle, color = palette.primary, fontWeight = FontWeight.Bold)
                Text(
                    "请务必清除 WBI1（nflasha5）分区头前 512 字节！\n清除后可避免旧版暖启动快照与新固件不匹配导致无法冷启动或系统异常；清零仅影响偏移 0x0 的 512 字节头，后续可随时用原厂 nflasha5 备份恢复。",
                    fontSize = 14.sp,
                    lineHeight = 20.sp,
                )
                if (!reminder.isFastboot) {
                    Hint("提示：当前为 Wi-Fi 刷写，清除 WBI1 需切入有线 Fastboot（18D1:4EE0）后在「维护 → 清除 WBI1 头」执行。")
                } else if (reminder.isRestoreFactory) {
                    Hint("提示：原厂恢复完成后相机可能已重启；请确认相机处于 Fastboot 状态，重新探测后再执行清除 WBI1 头。")
                }
            }
        },
        confirmButton = {
            if (reminder.isFastboot && !reminder.isRestoreFactory && S.online && S.isFastboot) {
                TextButton({
                    S.wbiReminder = null
                    action("clearWbi")
                }) { Text("立即清除 WBI1 头", color = palette.error) }
            } else {
                TextButton({
                    S.wbiReminder = null
                    S.page = 1
                }) { Text("前往维护页") }
            }
        },
        dismissButton = {
            TextButton({ S.wbiReminder = null }) { Text("稍后处理") }
        },
    )
}

@Composable
private fun DeleteBackupModal() {
    val target = S.deleteTarget ?: return
    val ctx = LocalContext.current.applicationContext
    AlertDialog(
        onDismissRequest = { S.deleteTarget = null },
        title = { Text("确认删除本机备份？") },
        text = {
            Text("将永久删除应用私有目录内的备份（$target）。请确保已通过「导出并复核所有备份」保存到安全位置！", color = palette.error)
        },
        confirmButton = {
            TextButton({
                S.deleteTarget = null
                S.deleteBackup(ctx, target)
            }) { Text("确认删除", color = palette.error) }
        },
        dismissButton = {
            TextButton({ S.deleteTarget = null }) { Text("取消") }
        },
    )
}

@Composable
private fun DisclaimerGateModal(action: Action) {
    if (S.disclaimerAccepted) return
    var agreed by remember { mutableStateOf(false) }
    AlertDialog(
        onDismissRequest = {},
        title = { Text("安全红线与免责声明") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("1. 零索尼专有固件：本软件不包含、不下载、不分发任何索尼专有固件镜像，所有镜像与 .so 均由用户自行准备。", fontSize = 13.sp, lineHeight = 19.sp)
                Text("2. 分区安全锁：常规刷写仅允许写入 nflasha15（/usr，精确 300 MiB），严禁改写 /setting/BACKUP.BIN 或在未核验前操作 nflasha5 (WBI1)。", fontSize = 13.sp, lineHeight = 19.sp)
                Text("3. 原厂备份先行：任何刷写前务必先备份并导出本机原厂 nflasha15.bin 与 nflasha5.bin（连同 backup_metadata.json）。", fontSize = 13.sp, lineHeight = 19.sp)
                Text("4. 风险自担：刷写中断、断电或硬件兼容异常可能导致相机无法开机，请保持手机电量 >20%、相机满电供电，切勿在写入中拔线或杀后台。", fontSize = 13.sp, lineHeight = 19.sp)
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(agreed, { agreed = it })
                    Text("我已阅读并同意上述安全须知与免责声明", fontSize = 14.sp, fontWeight = FontWeight.Medium)
                }
            }
        },
        confirmButton = {
            TextButton({ action("acceptDisclaimer") }, enabled = agreed) { Text("同意并继续") }
        },
    )
}

@Composable
private fun ManualModal() {
    if (!S.showManual) return
    AlertDialog(
        onDismissRequest = { S.showManual = false },
        title = { Text("Astra Flasher Android 使用手册") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text("一、三通道分工", fontWeight = FontWeight.Bold)
                Text("• Wi-Fi（默认端口 7777，可自定义）：相机运行 Astra Wi-Fi Agent 后用于日常差量/全量刷写、清熔断、备份、拉日志与重启。支持「扫描局域网」自动发现相机 IP。", fontSize = 13.sp, lineHeight = 19.sp)
                Text("• Fastboot OTG（18D1:4EE0）：支持 Pico 注入 stage1 后自动接管升级 stage2，用于高可靠有线刷写、原厂恢复、重启与 WBI1 维护（清除/修复前 512 字节）。", fontSize = 13.sp, lineHeight = 19.sp)
                Text("• USB 开机模式（054C:0D95 / 0336）：相机开机设为「大容量存储」直连手机 OTG，自动兼容 2.02 / 2.03，用于原厂备份、清熔断与一键部署 Wi-Fi Agent。", fontSize = 13.sp, lineHeight = 19.sp)
                Text("二、全手机免电脑流程", fontWeight = FontWeight.Bold)
                Text("1. 首次使用：用「USB 开机模式」连接相机 → 备份 /usr 和 WBI1 并导出保存 → 一键部署 Wi-Fi Agent。\n2. 手机更新固件：在维护页「离线 .so 快速注入」选 300 MiB 底包 + 新 appFwBoot_real.so 生成新镜像 → Wi-Fi 或 Fastboot 差量预演刷写。\n3. 手机 + Pico 救砖：OTG 插 Pico 执行「注入 stage1」→ 30 秒内改插相机切 Fastboot 探测 → 原厂恢复或清除 WBI1 头。", fontSize = 13.sp, lineHeight = 19.sp)
                Text("三、刷后清除 WBI1 提醒", fontWeight = FontWeight.Bold)
                Text("刷写新固件或恢复原厂后，建议通过 Fastboot 清除 WBI1（nflasha5 前 512 字节），避免旧暖启动快照导致启动异常。", fontSize = 13.sp, lineHeight = 19.sp)
            }
        },
        confirmButton = {
            TextButton({ S.showManual = false }) { Text("知道了") }
        },
    )
}

@Composable
internal fun AstraApp(action: Action) {
    MaterialTheme(colorScheme = if (isSystemInDarkTheme()) dark else light) {
        val tabs = listOf("刷写", "维护", "日志")
        val icons = listOf(Icons.Filled.Home, Icons.Filled.Settings, Icons.AutoMirrored.Filled.List)
        val scroll = rememberScrollState()
        LaunchedEffect(S.page, S.step) { scroll.scrollTo(0) }
        Scaffold(bottomBar = {
            NavigationBar(containerColor = palette.surface) {
                tabs.forEachIndexed { i, name ->
                    NavigationBarItem(S.page == i, { S.page = i }, icon = { Icon(icons[i], null) }, label = { Text(name) })
                }
            }
        }) { padding ->
            Column(
                Modifier.padding(padding).fillMaxSize().imePadding().verticalScroll(scroll)
                    .padding(horizontal = 18.dp, vertical = 12.dp),
                verticalArrangement = Arrangement.spacedBy(14.dp),
            ) {
                Row(full, verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Column(Modifier.weight(1f)) {
                        Text("Astra Flasher", fontSize = 23.sp, fontWeight = FontWeight.Bold, letterSpacing = (-.6).sp)
                        Text(
                            "ANDROID   /   v${BuildConfig.VERSION_NAME}",
                            fontFamily = FontFamily.Monospace,
                            fontSize = 11.sp,
                            color = palette.primary,
                        )
                    }
                    IconButton({ action("manual") }) {
                        Icon(Icons.Filled.Info, contentDescription = "使用手册")
                    }
                    FilterChip(
                        S.hardware,
                        { if (S.hardware) S.offline() else action("enable") },
                        label = { Text(if (S.hardware) "硬件模式" else "离线模式") },
                        enabled = !S.busy && S.disclaimerAccepted,
                    )
                }
                Hint("开发测试版 · 尚未完成真机全量验证")
                Progress()
                when (S.page) {
                    0 -> Wizard(action)
                    1 -> Maintenance(action)
                    else -> {
                        CardBlock("诊断文件") {
                            Hint("导出包内含 session.txt、相机日志与 manifest.json 校验清单，可能含设备标识和局域网地址，分享前请检查。")
                            Do("拉取相机日志", S.online && !S.isUsb) { action("logs") }
                            Do("导出日志 ZIP", main = true) { action("zip") }
                        }
                        CardBlock("本次会话") {
                            SelectionContainer {
                                Text(
                                    (S.history + "\n" + S.live).trim().ifEmpty { "暂无操作记录" }.takeLast(24000),
                                    fontFamily = FontFamily.Monospace,
                                    fontSize = 12.sp,
                                    lineHeight = 18.sp,
                                )
                            }
                        }
                    }
                }
                Spacer(Modifier.height(16.dp))
            }
        }
        Confirm()
        WbiReminderModal(action)
        DeleteBackupModal()
        DisclaimerGateModal(action)
        ManualModal()
    }
}
