package com.astra.flasher

import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.*
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material.icons.Icons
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
    secondaryContainer = Color(0xffcaf4e5), onSecondaryContainer = night, outline = Color(0xff748b83))
private val dark = darkColorScheme(primary = mint, onPrimary = night,
    primaryContainer = Color(0xff194c40), onPrimaryContainer = mint,
    background = Color(0xff0d1715), surface = Color(0xff182623), onSurface = Color(0xffe4f3ee),
    surfaceVariant = Color(0xff223a34), onSurfaceVariant = Color(0xffb5cfc4),
    secondaryContainer = Color(0xff194c40), onSecondaryContainer = mint, outline = Color(0xff78958a))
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
    val subtitle = listOf("确认目标设备和连接方式","从手机中导入 BIN 或 ZIP","检查变更范围与续传状态","确认目标后再开始写入")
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
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            listOf("Wi-Fi","USB OTG").forEachIndexed { i, name ->
                FilterChip(selected = S.wifi == (i==0), enabled = !S.busy, onClick = {
                    S.wifi = i==0; S.connected=""; S.invalidate()
                }, label = { Text(name) }, modifier = Modifier.weight(1f))
            }
        }
        if (S.wifi) {
            OutlinedTextField(S.ip, {
                S.ip=it.filter { c -> c.isDigit() || c=='.' }.take(15)
                S.connected=""; S.invalidate()
            }, full, enabled = !S.busy, singleLine = true, label = { Text("相机 IPv4 地址") },
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
                suffix = { Text(":7777") })
            Hint("请连接可信的相机热点或同一局域网。相机需已运行 Astra Wi-Fi Agent。")
            if (S.hardware) Do("直连相机热点 · 自动填入网关地址") { action("hotspot") }
        } else {
            Hint("连接一台已进入 Astra Fastboot 长会话的相机，使用支持数据传输的 OTG 线并授予 USB 权限。")
        }
        if (S.online) Text("已连接 · ${S.target}",color=palette.primary)
        if (!S.hardware) Do("启用硬件模式", main=true) { action("enable") }
        else Do("连接并探测", main=true) { action("probe") }
    }
}

@Composable
private fun Wizard(action: Action) {
    Hero()
    when (S.step) {
        0 -> {
            Channel(action)
            Do(if (S.online) "下一步 · 选择镜像" else "跳过连接，离线选择镜像") { S.step=1 }
        }
        1 -> {
            CardBlock("目标镜像") {
                Hint(S.imageName.ifEmpty { "选择 300 MiB 的 nflasha15 镜像或对应发布包。导入后自动检查文件结构和摘要。" })
                Do(if (S.imageName.isBlank()) "从手机导入" else "更换镜像", main=S.sha.isEmpty()) { action("image") }
                if (S.sha.isNotEmpty()) {
                    Text(if (S.factory) "已知原厂镜像" else "镜像体检通过",color=palette.primary)
                    Hint("SHA-256")
                    SelectionContainer { Text(S.sha,fontFamily=FontFamily.Monospace,fontSize=12.sp) }
                }
                Tile("差量写入",S.diff) { S.diff=it; S.invalidate() }
                if (S.diff) {
                    Hint(S.baseName.ifEmpty { "选择相机当前使用的完整基准镜像" })
                    Do("导入基准镜像") { action("base") }
                }
            }
            Do("下一步 · 核对计划", S.sha.isNotEmpty() && (!S.diff || S.base.isNotEmpty()), true) { S.step=2 }
        }
        2 -> {
            CardBlock("写入计划") {
                Text("${if(S.diff) "差量" else "全量"}  /  nflasha15  /  300 MiB")
                Hint("${S.target}  ·  256 KiB 分块")
                Tile("忽略旧断点，重新写入",S.reset) { S.reset=it; S.invalidate() }
                if (S.wifi) Tile("写前重置熔断计数",S.clearFuse) { S.clearFuse=it; S.invalidate() }
                Hint("预演只读取本地文件。正式写入前会核对跳过区间，写后强制回读。请预留至少 300 MiB 可用内存。")
                Do("运行零写入预演", main=true) { action("preview") }
            }
        }
        3 -> {
            if (S.ready) CardBlock("预演结果") {
                SelectionContainer { Text(S.planText, fontSize=14.sp) }
                Hint("写入对象 · ${S.target}")
            }
            if (!S.online) {
                Channel(action)
                Hint("请先连接相机。如果目标变化，请返回上一步重新预演。")
            }
            if (!S.ready) Do("重新核对计划") { S.step=2 }
            Do("开始正式刷写",S.online && S.ready,true) { action("flash") }
        }
    }
    if (S.step > 0) TextButton({ S.step-- },enabled=!S.busy) { Text("返回上一步") }
}

@Composable
private fun Maintenance(action: Action) {
    Channel(action)
    CardBlock("备份与导出") {
        Hint("备份先写入应用私有目录。完成后请导出到独立位置，卸载或清除应用数据会删除内部备份。")
        Do("备份 /usr 和 WBI1", S.online,true) { action("backup") }
        Do("备份全部分区", S.online) { action("backupAll") }
        Do("导出并复核所有备份") { action("export") }
    }
    if (S.wifi) CardBlock("无线维护") {
        Do("重置熔断计数",S.online) { action("resetFuse") }
        Do("重启相机",S.online) { action("reboot") }
    } else {
        CardBlock("原厂恢复") {
            Hint(if (S.factory) S.imageName else "请在刷写页导入已知原厂镜像。恢复会先自动预演，再全量写入和回读。")
            Do("恢复原厂 /usr",S.online && S.factory && S.sha.isNotBlank()) { action("restore") }
        }
        CardBlock("WBI1 · 高风险") {
            Hint("只操作 nflasha5 开头 512 字节。清除会禁用暖启动快照，修复需要本机 60 MiB 完整备份和备份时保存的摘要。")
            Do("清除 WBI1 头",S.online) { action("clearWbi") }
            HorizontalDivider()
            Do(S.wbiName.ifBlank { "选择 nflasha5.bin" }) { action("wbi") }
            OutlinedTextField(S.wbiDigest,{ S.wbiDigest=it.trim().take(64) }, full,
                enabled=!S.busy, label={Text("备份时保存的 SHA-256")})
            Do("修复 WBI1",S.online && S.wbiName.isNotBlank() && S.wbiDigest.matches(Regex("[0-9a-fA-F]{64}"))) { action("restoreWbi") }
        }
    }
}

@Composable
private fun Progress() {
    if (!S.busy && S.result.isBlank()) return
    val bg = when { S.error -> palette.errorContainer; S.busy -> palette.surface; else -> palette.primaryContainer }
    val fg = when { S.error -> palette.onErrorContainer; S.busy -> palette.onSurface; else -> palette.onPrimaryContainer }
    Surface(full,color=bg,contentColor=fg,shape=RoundedCornerShape(20.dp)) {
        Column(Modifier.padding(16.dp),verticalArrangement=Arrangement.spacedBy(8.dp)) {
            Text(S.title + if (S.error) " · 未完成" else "", fontWeight=FontWeight.Bold)
            if (S.busy) {
                if (S.progress>0) LinearProgressIndicator(progress={S.progress},modifier=full)
                else LinearProgressIndicator(full)
                Text(S.message,fontSize=13.sp)
                if (S.speed>0) Text("%.1f MiB/s".format(S.speed))
                if (S.nativeBusy && S.operation in setOf("backup","backupAll","preview","flash","restore","logs"))
                    TextButton({S.confirm="cancel"}) { Text("请求中止") }
            } else if (!(S.ready && S.step==3 && S.page==0 && S.operation=="preview" && !S.error))
                SelectionContainer { Text(S.result,fontSize=13.sp,lineHeight=19.sp) }
            if (S.cells.isNotEmpty()) {
                val data=S.cells
                Canvas(full.height(10.dp)) {
                    val w=size.width/data.size
                    data.forEachIndexed { i, state ->
                        val color=when(state) {
                            "Verified" -> Color(0xff16a078)
                            "Written","Active" -> Color(0xff5086e1)
                            "Error" -> Color.Red
                            "Skip" -> Color(0xff77908a)
                            else -> Color(0xffbccac6)
                        }
                        drawRect(color,Offset(w*i,0f),Size(w+.25f,size.height))
                    }
                }
                Text("灰色待写或跳过  ·  蓝色写入  ·  绿色已校验",fontSize=11.sp)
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
    val high = op in wbiWrites
    var backup by remember(op) { mutableStateOf(false) }
    var risk by remember(op) { mutableStateOf(false) }
    var extra by remember(op) { mutableStateOf(false) }
    val checks = if (cancel) emptyList() else listOf(
        "已确认目标并保存本机完整原厂备份" to backup,
        "已了解风险，保持供电和连接" to risk
    ) + if (high) listOf("授权操作 nflasha5 前 512 字节" to extra) else emptyList()
    AlertDialog(onDismissRequest={S.confirm=""},title={Text(if(cancel) "中止当前任务？" else titles.getValue(op))},
        text={ Column(Modifier.verticalScroll(rememberScrollState()),verticalArrangement=Arrangement.spacedBy(10.dp)) {
            Text(S.target)
            if (op=="flash" || op=="restore") {
                Text(S.imageName)
                Text(S.sha,fontFamily=FontFamily.Monospace,fontSize=12.sp)
            }
            if (op=="restoreWbi") Text(S.wbiName + "\n" + S.wbiDigest, fontSize=12.sp)
            Text(when(op) {
                "cancel" -> "中止不会自动回滚已写入内容，可能导致无法开机。请等待安全停止并保持供电。"
                "clearWbi" -> "仅清除 WBI1 头。操作不可自动撤销。"
                "restoreWbi" -> "写回引导头并回读校验。成功后相机会尝试重启。"
                "reboot" -> "请确认没有其他任务正在操作相机。"
                "resetFuse" -> "将重置错误计数并清理 Astra 临时状态。"
                else -> "写入期间不要断开连接、切换网络或强制停止应用。中断可能导致相机无法启动。"
            },color=palette.error)
            checks.forEachIndexed { i, pair ->
                Row(verticalAlignment=Alignment.CenterVertically) {
                    Checkbox(pair.second,{ v -> when(i) { 0->backup=v; 1->risk=v; else->extra=v } })
                    Text(pair.first,fontSize=14.sp)
                }
            }
        }},
        confirmButton={TextButton({
            S.confirm=""
            if(cancel) { if(S.nativeBusy) Core.cancel() }
            else S.start(ctx,op,backup && risk,extra)
        },enabled=cancel || (backup && risk && (!high || extra) && S.online)) {Text("确认执行",color=palette.error)}},
        dismissButton={TextButton({S.confirm=""}) { Text("返回") }})
}

@Composable
internal fun AstraApp(action: Action) {
    MaterialTheme(colorScheme=if(isSystemInDarkTheme()) dark else light) {
        val tabs=listOf("刷写","维护","日志")
        val icons=listOf(Icons.Filled.Home,Icons.Filled.Settings,Icons.Filled.List)
        val scroll=rememberScrollState()
        LaunchedEffect(S.page,S.step,S.busy,S.result) { scroll.scrollTo(0) }
        Scaffold(bottomBar={
            NavigationBar(containerColor=palette.surface) {
                tabs.forEachIndexed { i,name ->
                    NavigationBarItem(S.page==i,{ S.page=i },icon={Icon(icons[i],null)},label={Text(name)})
                }
            }
        }) { padding ->
            Column(Modifier.padding(padding).fillMaxSize().imePadding().verticalScroll(scroll)
                .padding(horizontal=18.dp,vertical=12.dp),verticalArrangement=Arrangement.spacedBy(14.dp)) {
                Row(full,verticalAlignment=Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text("Astra Flasher",fontSize=23.sp,fontWeight=FontWeight.Bold,letterSpacing=(-.6).sp)
                        Text("ANDROID   /   0.1 DEV",fontFamily=FontFamily.Monospace,fontSize=11.sp,color=palette.primary)
                    }
                    FilterChip(S.hardware,{ if(S.hardware) S.offline() else action("enable") },
                        label={Text(if(S.hardware) "硬件模式" else "离线模式")}, enabled=!S.busy)
                }
                Hint("开发测试版 · 尚未通过真机验证")
                Progress()
                when(S.page) {
                    0 -> Wizard(action)
                    1 -> Maintenance(action)
                    else -> {
                        CardBlock("诊断文件") {
                            Hint("导出包可能含设备标识和网络地址，分享前请检查内容。")
                            Do("拉取相机日志",S.online) { action("logs") }
                            Do("导出日志 ZIP",main=true) { action("zip") }
                        }
                        CardBlock("本次会话") {
                            SelectionContainer {
                                Text((S.history+"\n"+S.live).trim().ifEmpty{"暂无操作记录"}.takeLast(24000),
                                    fontFamily=FontFamily.Monospace,fontSize=12.sp,lineHeight=18.sp)
                            }
                        }
                    }
                }
                Spacer(Modifier.height(16.dp))
            }
        }
        Confirm()
    }
}
