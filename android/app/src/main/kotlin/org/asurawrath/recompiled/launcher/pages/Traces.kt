package org.asurawrath.recompiled.launcher.pages

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.provider.DocumentsContract
import android.text.format.DateFormat
import android.text.format.Formatter
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.FileProvider
import java.io.File
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherArt

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Report an issue › Traces; Logs' and Traces' folder buttons ------------

internal fun LauncherActivity.traceDir() = File(folders.files(config), "traces")

// MANTRA_TRACE_TRIGGER (asura_wrath_app.h: <Files>/cache/trace.now): the
// game traces the frame after it finds the file, and deletes it.
internal fun LauncherActivity.traceTrigger() = File(folders.files(config), "cache/trace.now")

// <date>_<time>_frame<N>.log, newest first.
internal fun LauncherActivity.traceFiles(): List<File> =
    (traceDir().listFiles { f -> f.isFile && f.name.endsWith(".log") && f.name.contains("_frame") } ?: emptyArray())
        .sortedByDescending { it.name }

internal fun LauncherActivity.setUpFiles() {
    findViewById<Button>(R.id.logs_open).setOnClickListener { openFolder(logDir()) }
    findViewById<Button>(R.id.traces_open).setOnClickListener { openFolder(traceDir()) }
    findViewById<Button>(R.id.logs_delete).setOnClickListener {
        // In game, its own log stays (it is being written).
        val logs = logFiles().let { if (inGame) it.drop(1) else it }
        deleteAll(logs, R.string.delete_logs_title) { refreshLogs() }
    }
    findViewById<Button>(R.id.traces_delete).setOnClickListener {
        val files = traceDir().listFiles { f -> f.isFile } ?: emptyArray()
        deleteAll(files.toList(), R.string.delete_traces_title) { refreshTraces() }
    }
    setUpReport()
}

/** In game: asks for a trace, then resumes (the game traces the frame after). */
internal fun LauncherActivity.traceNextFrame() {
    val trigger = traceTrigger()
    try {
        trigger.parentFile?.mkdirs()
        trigger.writeText("1\n")
    } catch (e: Exception) {
        toast(e.message ?: e.toString())
        return
    }
    toast(getString(R.string.trace_on_resume))
    resume()
}

internal fun LauncherActivity.refreshTraces() {
    findViewById<TextView>(R.id.traces_path).text = traceDir().absolutePath
    val list = findViewById<LinearLayout>(R.id.traces_list)
    list.removeAllViews()
    val traces = traceFiles()
    if (traces.isEmpty()) list.addView(body(getString(R.string.traces_none)))
    for (trace in traces) {
        val frame = trace.nameWithoutExtension.substringAfterLast("_frame")
        val picture = File(trace.parentFile, trace.nameWithoutExtension + ".png")
        val when_ = DateFormat.getDateFormat(this).format(trace.lastModified()) + " " +
            DateFormat.getTimeFormat(this).format(trace.lastModified())
        val details = listOfNotNull(getString(R.string.trace_frame, frame),
            Formatter.formatShortFileSize(this, trace.length()),
            getString(R.string.picture).takeIf { picture.isFile }).joinToString(" · ")
        list.addView(row(when_, details, share = { shareTrace(trace, picture) }) { showTrace(trace, picture) })
    }
    LauncherArt.applyFonts(list)
}

internal fun LauncherActivity.showTrace(trace: File, picture: File) {
    val actions = ArrayList<Pair<String, () -> Unit>>()
    actions += getString(R.string.trace_read) to { showLog(trace, fromStart = true) { shareTrace(trace, picture) } }
    if (picture.isFile) actions += getString(R.string.picture) to { viewFile(picture, "image/png") }
    actions += getString(R.string.log_share) to { shareTrace(trace, picture) }
    actions += getString(R.string.save_delete) to {
        deleteAll(listOfNotNull(trace, picture.takeIf { it.isFile }), R.string.delete_trace_title) { refreshTraces() }
    }
    dialog()
        .setTitle(trace.name)
        .setItems(actions.map { it.first }.toTypedArray()) { _, i -> actions[i].second() }
        .setNegativeButton(R.string.close, null)
        .show()
}

/** A trace and, if it has one, its picture. */
internal fun LauncherActivity.shareTrace(trace: File, picture: File) =
    shareFiles(listOfNotNull(trace, picture.takeIf { it.isFile }), trace.name)

internal fun LauncherActivity.deleteAll(files: List<File>, title: Int, done: () -> Unit) {
    if (files.isEmpty()) {
        toast(getString(R.string.nothing_to_delete))
        return
    }
    dialog()
        .setTitle(title)
        .setMessage(resources.getQuantityString(R.plurals.delete_files, files.size, files.size))
        .setPositiveButton(R.string.save_delete) { _, _ ->
            val failed = files.count { !it.delete() }
            if (failed > 0) toast(getString(R.string.delete_failed, failed))
            done()
        }
        .setNegativeButton(R.string.cancel, null)
        .show()
}

internal fun LauncherActivity.viewFile(file: File, mime: String) {
    try {
        val uri = FileProvider.getUriForFile(this, "$packageName.files", file)
        startActivity(Intent(Intent.ACTION_VIEW).setDataAndType(uri, mime).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION))
    } catch (e: Exception) {
        toast(e.message ?: e.toString())
    }
}

internal fun LauncherActivity.shareFiles(files: List<File>, title: String) {
    try {
        val uris = ArrayList(files.map { FileProvider.getUriForFile(this, "$packageName.files", it) })
        val intent = if (uris.size == 1) {
            Intent(Intent.ACTION_SEND).putExtra(Intent.EXTRA_STREAM, uris[0])
        } else {
            Intent(Intent.ACTION_SEND_MULTIPLE).putParcelableArrayListExtra(Intent.EXTRA_STREAM, uris)
        }
        intent.type = "*/*"
        intent.putExtra(Intent.EXTRA_SUBJECT, title)
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        startActivity(Intent.createChooser(intent, title))
    } catch (e: Exception) {
        toast(e.message ?: e.toString())
    }
}

/**
 * Opens a folder in the phone's file manager. Android keeps other apps
 * out of Android/data, so where none can open it, its path is copied
 * for pasting into one that can (or a computer over USB).
 */
internal fun LauncherActivity.openFolder(dir: File) {
    dir.mkdirs()
    val storage = android.os.Environment.getExternalStorageDirectory().absolutePath
    val inAppData = dir.absolutePath.contains("/Android/data/")
    if (!inAppData && dir.absolutePath.startsWith("$storage/")) {
        val id = "primary:" + dir.absolutePath.removePrefix("$storage/")
        val uri = android.provider.DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", id)
        try {
            startActivity(Intent(Intent.ACTION_VIEW)
                .setDataAndType(uri, android.provider.DocumentsContract.Document.MIME_TYPE_DIR)
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION))
            return
        } catch (e: Exception) {
        }
    }
    val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as android.content.ClipboardManager
    clipboard.setPrimaryClip(android.content.ClipData.newPlainText(dir.name, dir.absolutePath))
    toast(getString(R.string.folder_path_copied, dir.absolutePath))
}
