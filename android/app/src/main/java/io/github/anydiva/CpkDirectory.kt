package io.github.anydiva

import android.content.ContentResolver
import android.content.Intent
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.provider.DocumentsContract.Document
import java.io.IOException

// The system picker is the only UI required by the storage adapter.
internal fun pickCpkDirectory(previous: Uri?): Intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)
    .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)
    .putExtra(DocumentsContract.EXTRA_INITIAL_URI, previous ?:
        DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:DIVA"))

private val packageNames = setOf(
    "diva_main.cpk", "diva_main_region.cpk", "diva_dlc00.cpk", "diva_dlc00_region.cpk"
)

// Document IDs are opaque. Only use the child URIs granted by the selected tree.
internal fun ContentResolver.packages(tree: Uri): Map<String, Uri> {
    val children = DocumentsContract.buildChildDocumentsUriUsingTree(
        tree, DocumentsContract.getTreeDocumentId(tree)
    )
    val columns = arrayOf(Document.COLUMN_DISPLAY_NAME, Document.COLUMN_DOCUMENT_ID, Document.COLUMN_MIME_TYPE)
    val files = linkedMapOf<String, Uri>()
    var loose = false
    val rows = query(children, columns, null, null, null)
        ?: throw IOException("无法列出目录，请检查存储设备是否在线。")
    rows.use {
        while (it.moveToNext()) {
            val name = it.getString(0)?.lowercase() ?: continue
            val directory = it.getString(2) == Document.MIME_TYPE_DIR
            if (name == "pv_db.txt" || (name == "rom" && directory)) loose = true
            if (directory || name !in packageNames) continue
            if (name in files) throw IOException("目录内有重复的 $name，请只保留同一套游戏包。")
            files[name] = DocumentsContract.buildDocumentUriUsingTree(tree, it.getString(1))
        }
        if (it.extras.getBoolean(DocumentsContract.EXTRA_LOADING))
            throw IOException("目录尚未加载完成，请稍后重试或选择本地目录。")
    }
    if ("diva_main.cpk" !in files) {
        if (loose) throw IOException("此目录可能是解包版 ROM。当前版本只支持直接读取 CPK。")
        throw IOException("没有找到 diva_main.cpk，请选择直接包含原包的目录。")
    }
    return files
}

// Callers may borrow the descriptors only until the callback returns.
internal fun <T> ContentResolver.withPackages(
    files: Map<String, Uri>, dlc: Boolean, read: (Array<String>, IntArray) -> T
): T {
    val opened = mutableListOf<ParcelFileDescriptor>()
    try {
        val names = files.keys.toTypedArray()
        val descriptors = IntArray(names.size) { i ->
            val name = names[i]
            if (!dlc && name.startsWith("diva_dlc")) return@IntArray -1
            val file = try {
                openFileDescriptor(files.getValue(name), "r")
            } catch (error: IOException) {
                throw IOException("无法打开 $name，请检查文件是否完整。", error)
            } ?: throw IOException("存储设备未能打开 $name，请重试。")
            opened.add(file)
            file.fd
        }
        return read(names, descriptors)
    } catch (error: IOException) {
        val reason = error.message.orEmpty()
        if ("seekable" in reason || "Illegal seek" in reason)
            throw IOException("无法随机读取原包，请将文件放在本机存储或 SD 卡的普通目录中。", error)
        if ("pv_db.txt" in reason && "diva_main_region.cpk" !in files)
            throw IOException("未读到曲目表。请将同版本的 diva_main_region.cpk 放在主包旁边。", error)
        throw error
    } finally {
        opened.forEach { runCatching { it.close() } }
    }
}
