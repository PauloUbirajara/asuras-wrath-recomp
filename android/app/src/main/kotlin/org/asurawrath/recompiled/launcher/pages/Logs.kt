package org.asurawrath.recompiled.launcher.pages

import android.content.Intent
import android.graphics.Typeface
import android.text.format.DateFormat
import android.text.format.Formatter
import android.view.View
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.core.content.FileProvider
import java.io.File
import java.io.RandomAccessFile
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherArt

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Logs ------------------------------------------------------------------

internal fun LauncherActivity.logDir() = File(folders.files(config), "logs")

internal fun LauncherActivity.logFiles(): List<File> =
    (logDir().listFiles { f -> f.isFile && f.name.endsWith(".log") } ?: emptyArray()).sortedByDescending(File::lastModified)

internal fun LauncherActivity.refreshLogs() {
    findViewById<TextView>(R.id.logs_path).text = logDir().absolutePath
    val list = findViewById<LinearLayout>(R.id.logs_list)
    list.removeAllViews()
    val logs = logFiles()
    if (logs.isEmpty()) list.addView(body(getString(R.string.logs_none)))
    for (log in logs) {
        val when_ = DateFormat.getDateFormat(this).format(log.lastModified()) + " " +
            DateFormat.getTimeFormat(this).format(log.lastModified())
        list.addView(row(log.name, "${Formatter.formatShortFileSize(this, log.length())} · $when_",
            share = { shareLog(log) }) { showLog(log) })
    }
    LauncherArt.applyFonts(list)
}

/**
 * Part of a text file in a dialog: a long TextView stutters, so only its
 * last 48 KB (a log: the end is what matters) or first 48 KB (a trace),
 * read off the UI thread. Share sends the whole file (share()).
 */
internal fun LauncherActivity.showLog(log: File, fromStart: Boolean = false, share: () -> Unit = { shareLog(log) }) {
    val limit = 48 * 1024L
    Thread {
        var length = 0L
        val text = try {
            RandomAccessFile(log, "r").use { f ->
                length = f.length()
                val start = if (fromStart) 0L else maxOf(0L, length - limit)
                f.seek(start)
                val bytes = ByteArray(minOf(limit, length - start).toInt())
                f.readFully(bytes)
                val s = String(bytes, Charsets.UTF_8)
                when {
                    length <= limit -> s
                    fromStart -> s.substringBeforeLast('\n') + "\n…"
                    else -> "…\n" + s.substringAfter('\n')
                }
            }
        } catch (e: Exception) {
            e.message ?: e.toString()
        }
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            val dp = resources.displayMetrics.density
            val pad = (16 * dp).toInt()
            // Its views in the dialog's (dark) colours, not the page's.
            val builder = dialog()
            val ui = builder.context
            val content = LinearLayout(ui).apply { orientation = LinearLayout.VERTICAL }
            if (length > limit) {
                val part = Formatter.formatShortFileSize(this, limit)
                val whole = Formatter.formatShortFileSize(this, length)
                content.addView(TextView(ui).apply {
                    setTextAppearance(R.style.Text_Paper_Hint)
                    this.text = getString(if (fromStart) R.string.log_part_start else R.string.log_part_end, part, whole)
                    setPadding(pad, (8 * dp).toInt(), pad, 0)
                })
            }
            content.addView(TextView(ui).apply {
                this.text = text
                typeface = Typeface.MONOSPACE
                textSize = 11f
                setTextIsSelectable(true)
                setPadding(pad, (8 * dp).toInt(), pad, (8 * dp).toInt())
            })
            val scroll = ScrollView(ui).apply { addView(content) }
            builder
                .setTitle(log.name)
                .setView(scroll)
                .setPositiveButton(R.string.log_share) { _, _ -> share() }
                .setNegativeButton(R.string.close, null)
                .show()
            if (!fromStart) scroll.post { scroll.fullScroll(View.FOCUS_DOWN) }
        }
    }.start()
}

internal fun LauncherActivity.shareLog(log: File) {
    try {
        val uri = FileProvider.getUriForFile(this, "$packageName.files", log)
        startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND).apply {
            type = "text/plain"
            putExtra(Intent.EXTRA_STREAM, uri)
            putExtra(Intent.EXTRA_SUBJECT, log.name)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }, log.name))
    } catch (e: Exception) {
        toast(e.message ?: e.toString())
    }
}
