package com.astra.flasher

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import android.provider.DocumentsContract
import java.io.File
import java.io.FileOutputStream
import java.security.MessageDigest
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

internal object Files {
    fun import(context: Context, uri: Uri, slot: String): Pair<String,String> {
        val resolver = context.contentResolver
        val name = resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { c -> if (c.moveToFirst()) c.getString(0) else null } ?: error("无法获取文件名")
        val ext = name.substringAfterLast('.').lowercase()
        require(ext == "bin" || (ext == "zip" && slot != "wbi")) { "请选择 BIN 或 ZIP 镜像，WBI1 只接受 BIN" }
        val dest = File(context.filesDir, "$slot.$ext")
        val temp = File(context.filesDir, "$slot.part")
        try {
            val stream = resolver.openInputStream(uri) ?: error("无法打开文件")
            val length = stream.use { src ->
                FileOutputStream(temp).use { out ->
                    val buf = ByteArray(256 * 1024)
                    var total = 0L
                    while (true) {
                        val n = src.read(buf)
                        if (n < 0) break
                        total += n
                        require(total <= 512L * 1024 * 1024) { "导入文件超过 512 MiB" }
                        out.write(buf, 0, n)
                    }
                    out.fd.sync()
                    total
                }
            }
            if (ext == "bin") {
                val size = if (slot == "wbi") 60 else 300
                require(length == size.toLong() * 1048576) { "文件应为 $size MiB" }
            }
            check(temp.renameTo(dest)) { "无法保存镜像，请检查存储空间" }
            File(context.filesDir, slot + if (ext == "bin") ".zip" else ".bin").delete()
            return dest.name to name
        } finally { temp.delete() }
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

    fun logZip(context: Context, uri: Uri, text: String) {
        val out = context.contentResolver.openOutputStream(uri) ?: error("无法写入日志包")
        ZipOutputStream(out.buffered()).use { zip ->
            zip.putNextEntry(ZipEntry("session.txt"))
            zip.write(text.toByteArray())
            zip.closeEntry()
            val logs = File(context.filesDir, "outputs/logs")
            if (logs.exists()) logs.walkTopDown().filter { it.isFile && !it.name.endsWith(".part") }.forEach { file ->
                zip.putNextEntry(ZipEntry("camera/" + file.relativeTo(logs).invariantSeparatorsPath))
                file.inputStream().use { it.copyTo(zip) }
                zip.closeEntry()
            }
        }
    }
}
