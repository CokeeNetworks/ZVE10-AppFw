package com.astra.flasher

import android.content.Context
import android.net.Uri
import android.os.Build
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.security.MessageDigest
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.TimeZone
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

internal data class BackupEntry(
    val dirName: String,
    val label: String,
    val filesCount: Int,
    val totalBytes: Long,
    val a5Sha256: String?,
    val hasA15: Boolean,
    val hasA5: Boolean,
    val transport: String,
)

internal object Files {
    fun formatSize(bytes: Long): String = when {
        bytes >= 1024L * 1024 * 1024 -> "%.2f GiB".format(bytes / (1024.0 * 1024 * 1024))
        bytes >= 1024L * 1024 -> "%.1f MiB".format(bytes / (1024.0 * 1024))
        bytes >= 1024L -> "%.1f KiB".format(bytes / 1024.0)
        else -> "$bytes B"
    }

    private fun hex(bytes: ByteArray): String = bytes.joinToString("") { "%02x".format(it) }

    fun import(
        context: Context,
        uri: Uri,
        slot: String,
        onProgress: (Float, String) -> Unit = { _, _ -> },
    ): Pair<String, String> {
        val resolver = context.contentResolver
        var name: String? = null
        var expectedSize = -1L
        resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)?.use { c ->
            if (c.moveToFirst()) {
                name = c.getString(0)
                if (!c.isNull(1)) expectedSize = c.getLong(1)
            }
        }
        val display = name ?: error("无法获取文件名")
        val ext = display.substringAfterLast('.', "").lowercase()
        when (slot) {
            "so" -> require(ext == "so") { "请选择已编译的 appFwBoot_real.so（.so 文件）" }
            "wbi" -> require(ext == "bin") { "WBI1 只接受 60 MiB 的 nflasha5.bin" }
            else -> require(ext == "bin" || ext == "zip") { "请选择 BIN 或 ZIP 镜像" }
        }
        val destName = if (slot == "so") "boot.so" else "$slot.$ext"
        val dest = File(context.filesDir, destName)
        val temp = File(context.filesDir, "$slot.part")
        val maxLimit = if (slot == "so") 16L * 1024 * 1024 else 512L * 1024 * 1024
        try {
            val stream = resolver.openInputStream(uri) ?: error("无法打开文件")
            val length = stream.use { src ->
                FileOutputStream(temp).use { out ->
                    val buf = ByteArray(256 * 1024)
                    var total = 0L
                    var lastReport = 0L
                    while (true) {
                        val n = src.read(buf)
                        if (n < 0) break
                        total += n
                        require(total <= maxLimit) { "导入文件超过上限 (${formatSize(maxLimit)})" }
                        out.write(buf, 0, n)
                        if (total - lastReport >= 2L * 1024 * 1024) {
                            lastReport = total
                            val pct = if (expectedSize > 0) (total.toFloat() / expectedSize).coerceIn(0f, 0.99f) else 0f
                            val desc = if (expectedSize > 0) {
                                "正在导入 ${formatSize(total)} / ${formatSize(expectedSize)}"
                            } else {
                                "正在导入 ${formatSize(total)}"
                            }
                            onProgress(pct, desc)
                        }
                    }
                    out.fd.sync()
                    onProgress(1f, "导入完成 · ${formatSize(total)}")
                    total
                }
            }
            if (slot == "so") {
                require(length >= 32L * 1024) { ".so 文件过小（< 32 KiB），请选择完整的 appFwBoot_real.so" }
            } else if (ext == "bin") {
                val size = if (slot == "wbi") 60 else 300
                require(length == size.toLong() * 1048576) { "文件应为 $size MiB" }
            }
            if (dest.exists() && !dest.delete()) {
                error("无法覆盖旧文件，请检查存储状态")
            }
            check(temp.renameTo(dest)) { "无法保存文件，请检查存储空间" }
            if (slot != "so") {
                File(context.filesDir, slot + if (ext == "bin") ".zip" else ".bin").delete()
            }
            return dest.name to display
        } finally { temp.delete() }
    }

    private fun parseBackupDir(dir: File, dirName: String, label: String): BackupEntry? {
        val directFiles = dir.listFiles()?.filter { it.isFile && !it.name.endsWith(".part") }.orEmpty()
        if (directFiles.isEmpty()) return null
        val binFiles = directFiles.filter { it.name.endsWith(".bin", ignoreCase = true) }
        val metaFile = File(dir, "backup_metadata.json")
        if (binFiles.isEmpty() && !metaFile.isFile) return null
        var a5Sha: String? = null
        var transport = ""
        if (metaFile.isFile) {
            runCatching {
                val json = JSONObject(metaFile.readText())
                transport = json.optString("transport", "")
                val parts = json.optJSONObject("partitions")
                val a5Obj = parts?.optJSONObject("nflasha5")
                val sha = a5Obj?.optString("sha256", "")?.trim().orEmpty()
                if (sha.matches(Regex("[0-9a-fA-F]{64}"))) a5Sha = sha.lowercase()
            }
        }
        val hasA15 = binFiles.any { it.name.equals("nflasha15.bin", ignoreCase = true) }
        val hasA5 = binFiles.any { it.name.equals("nflasha5.bin", ignoreCase = true) }
        return BackupEntry(
            dirName = dirName,
            label = label,
            filesCount = directFiles.size,
            totalBytes = directFiles.sumOf { it.length() },
            a5Sha256 = a5Sha,
            hasA15 = hasA15,
            hasA5 = hasA5,
            transport = transport,
        )
    }

    fun listBackups(context: Context): List<BackupEntry> {
        val root = File(context.filesDir, "outputs/backups")
        if (!root.isDirectory) return emptyList()
        val list = mutableListOf<BackupEntry>()
        parseBackupDir(root, ".", "默认备份目录")?.let(list::add)
        root.listFiles()
            ?.filter { it.isDirectory }
            ?.sortedByDescending { it.lastModified() }
            ?.forEach { sub ->
                parseBackupDir(sub, sub.name, sub.name)?.let(list::add)
            }
        return list
    }

    fun storageSummary(context: Context): String {
        val root = context.filesDir
        val backupsDir = File(root, "outputs/backups")
        val logsDir = File(root, "outputs/logs")
        val backupBytes = if (backupsDir.isDirectory) backupsDir.walkTopDown().filter { it.isFile }.sumOf { it.length() } else 0L
        val logBytes = if (logsDir.isDirectory) logsDir.walkTopDown().filter { it.isFile }.sumOf { it.length() } else 0L
        val totalBytes = root.walkTopDown().filter { it.isFile }.sumOf { it.length() }
        val cacheBytes = (totalBytes - backupBytes - logBytes).coerceAtLeast(0L)
        return "总占用 ${formatSize(totalBytes)}（备份 ${formatSize(backupBytes)} · 镜像/注入缓存 ${formatSize(cacheBytes)} · 日志 ${formatSize(logBytes)}）"
    }

    fun clearWorkCache(context: Context): String {
        val root = context.filesDir
        var freed = 0L
        val targets = listOf(
            "image.bin", "image.zip", "base.bin", "base.zip", "wbi.bin", "boot.so",
            "image.part", "base.part", "wbi.part", "so.part",
        )
        for (name in targets) {
            val f = File(root, name)
            if (f.isFile) {
                val len = f.length()
                if (f.delete()) freed += len
            }
        }
        for (sub in listOf(".flasher_cache", "outputs/injected")) {
            val dir = File(root, sub)
            if (dir.exists()) {
                freed += dir.walkTopDown().filter { it.isFile }.sumOf { it.length() }
                dir.deleteRecursively()
            }
        }
        return "已清理导入镜像、.so 与注入缓存，释放 ${formatSize(freed)}（已完整保留所有备份）"
    }

    fun deleteBackup(context: Context, dirName: String): String {
        val root = File(context.filesDir, "outputs/backups")
        require(root.isDirectory) { "未找到备份目录" }
        var freed = 0L
        if (dirName == ".") {
            root.listFiles()?.filter { it.isFile }?.forEach { f ->
                val len = f.length()
                if (f.delete()) freed += len
            }
            return "已删除默认备份目录内文件，释放 ${formatSize(freed)}"
        }
        require(!dirName.contains('/') && !dirName.contains('\\') && dirName != "..") { "非法备份目录名" }
        val target = File(root, dirName)
        require(target.isDirectory) { "备份快照不存在：$dirName" }
        freed = target.walkTopDown().filter { it.isFile }.sumOf { it.length() }
        check(target.deleteRecursively()) { "无法删除备份目录：$dirName" }
        return "已删除备份 $dirName，释放 ${formatSize(freed)}"
    }

    private fun digest(input: java.io.InputStream): ByteArray = input.use {
        val hash = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(256 * 1024)
        while (true) {
            val n = it.read(buf)
            if (n < 0) break
            hash.update(buf, 0, n)
        }
        hash.digest()
    }

    fun export(context: Context, tree: Uri, category: String): String {
        val src = File(context.filesDir, "outputs/$category")
        require(src.isDirectory && src.walkTopDown().any { it.isFile && !it.name.endsWith(".part") }) {
            "未找到可导出的文件"
        }
        val cr = context.contentResolver
        val root = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))
        fun create(parent: Uri, type: String, name: String) =
            DocumentsContract.createDocument(cr, parent, type, name) ?: error("无法创建 $name")
        val folder = "Astra-${category}-${System.currentTimeMillis()}"
        var count = 0
        fun copy(dir: File, parent: Uri) {
            for (file in dir.listFiles() ?: error("无法读取本地目录")) {
                if (file.isDirectory) {
                    copy(file, create(parent, DocumentsContract.Document.MIME_TYPE_DIR, file.name))
                } else if (!file.name.endsWith(".part")) {
                    val uri = create(parent, "application/octet-stream", file.name)
                    val out = cr.openOutputStream(uri) ?: error("无法写入 ${file.name}")
                    out.use { stream -> file.inputStream().use { it.copyTo(stream, 256 * 1024) } }
                    val readback = cr.openInputStream(uri) ?: error("无法回读 ${file.name}")
                    check(digest(readback).contentEquals(digest(file.inputStream()))) { "导出校验失败：${file.name}" }
                    count++
                }
            }
        }
        copy(src, create(root, DocumentsContract.Document.MIME_TYPE_DIR, folder))
        return "已导出并回读校验 $count 个文件 · $folder"
    }

    fun logZip(context: Context, uri: Uri, text: String, channel: String, target: String) {
        val out = context.contentResolver.openOutputStream(uri) ?: error("无法写入日志包")
        val sessionBytes = text.toByteArray()
        val filesJson = JSONArray()
        val isoFmt = SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ss'Z'", Locale.US).apply {
            timeZone = TimeZone.getTimeZone("UTC")
        }
        ZipOutputStream(out.buffered()).use { zip ->
            zip.putNextEntry(ZipEntry("session.txt"))
            zip.write(sessionBytes)
            zip.closeEntry()
            filesJson.put(
                JSONObject()
                    .put("name", "session.txt")
                    .put("sizeBytes", sessionBytes.size)
                    .put("sha256", hex(MessageDigest.getInstance("SHA-256").digest(sessionBytes)))
            )

            val logs = File(context.filesDir, "outputs/logs")
            if (logs.exists()) {
                logs.walkTopDown().filter { it.isFile && !it.name.endsWith(".part") }.forEach { file ->
                    val entryName = "camera/" + file.relativeTo(logs).invariantSeparatorsPath
                    zip.putNextEntry(ZipEntry(entryName))
                    val md = MessageDigest.getInstance("SHA-256")
                    val buf = ByteArray(64 * 1024)
                    var size = 0L
                    file.inputStream().use { src ->
                        while (true) {
                            val n = src.read(buf)
                            if (n < 0) break
                            md.update(buf, 0, n)
                            zip.write(buf, 0, n)
                            size += n
                        }
                    }
                    zip.closeEntry()
                    filesJson.put(
                        JSONObject()
                            .put("name", entryName)
                            .put("sizeBytes", size)
                            .put("sha256", hex(md.digest()))
                    )
                }
            }

            val manifest = JSONObject()
                .put("app", "Astra Flasher Android")
                .put("version", BuildConfig.VERSION_NAME)
                .put("versionCode", BuildConfig.VERSION_CODE)
                .put("channel", BuildConfig.BUILD_CHANNEL)
                .put("exportedAtUtc", isoFmt.format(Date()))
                .put("device", "${Build.MANUFACTURER} ${Build.MODEL}")
                .put("androidSdk", Build.VERSION.SDK_INT)
                .put("channel", channel)
                .put("target", target)
                .put("files", filesJson)
                .toString(2)
                .toByteArray()
            zip.putNextEntry(ZipEntry("manifest.json"))
            zip.write(manifest)
            zip.closeEntry()
        }
    }
}
