package org.asurawrath.recompiled.launcher.pages

import android.util.Log
import android.text.format.Formatter
import android.widget.Button
import android.widget.TextView
import androidx.core.view.isVisible
import com.google.android.material.chip.Chip
import com.google.android.material.chip.ChipGroup
import com.google.android.material.materialswitch.MaterialSwitch
import java.io.File
import java.util.Locale
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.storage.AppFolders
import org.asurawrath.recompiled.system.DeviceInfo
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.ReportMode

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Report an issue › Report ----------------------------------------------

internal fun LauncherActivity.setUpReport() {
    fun chips(group: Int, last: Int, all: Int, none: Int, custom: Int, set: (ReportMode) -> Unit, pick: () -> Unit) {
        findViewById<ChipGroup>(group).setOnCheckedStateChangeListener { _, ids ->
            if (binding) return@setOnCheckedStateChangeListener
            set(when {
                all in ids -> ReportMode.ALL
                none in ids -> ReportMode.NONE
                custom in ids -> ReportMode.CUSTOM
                else -> ReportMode.LAST
            })
            refreshReport()
        }
        // Custom: pick the files (again, when already chosen).
        findViewById<Chip>(custom).setOnClickListener { pick() }
    }
    chips(R.id.report_logs_chips, R.id.report_logs_last, R.id.report_logs_all, R.id.report_logs_none,
        R.id.report_logs_custom, { reportLogs = it }) { pickFiles(logFiles(), pickedLogs, R.string.section_logs) }
    chips(R.id.report_traces_chips, R.id.report_traces_last, R.id.report_traces_all, R.id.report_traces_none,
        R.id.report_traces_custom, { reportTraces = it }) { pickFiles(traceFiles(), pickedTraces, R.string.section_traces) }
    findViewById<Button>(R.id.report_make).setOnClickListener { makeReport() }
    findViewById<Button>(R.id.report_share).setOnClickListener {
        reportZip?.let { shareFiles(listOf(it), it.name) }
    }
}

internal fun LauncherActivity.pickFiles(files: List<File>, picked: MutableSet<String>, title: Int) {
    if (files.isEmpty()) {
        toast(getString(R.string.report_none_yet))
        return
    }
    val names = files.map { it.name }
    val checked = BooleanArray(names.size) { names[it] in picked }
    val labels = files.map { "${it.name} · ${Formatter.formatShortFileSize(this, it.length())}" }.toTypedArray()
    dialog()
        .setTitle(title)
        .setMultiChoiceItems(labels, checked) { _, i, on -> checked[i] = on }
        .setPositiveButton(android.R.string.ok) { _, _ ->
            picked.clear()
            names.forEachIndexed { i, name -> if (checked[i]) picked += name }
            refreshReport()
        }
        .setNegativeButton(R.string.cancel, null)
        .show()
}

internal fun LauncherActivity.refreshReport() {
    val was = binding
    binding = true
    try {
        findViewById<MaterialSwitch>(R.id.report_detailed_logs).isChecked = config.bool("detailed_logs", false)
        fun hint(view: Int, mode: ReportMode, last: Int, picked: Set<String>) {
            findViewById<TextView>(view).apply {
                text = mode.hint(this@refreshReport, last, picked)
                isVisible = text.isNotEmpty()
            }
        }
        hint(R.id.report_logs_hint, reportLogs, R.string.report_logs_last, pickedLogs)
        hint(R.id.report_traces_hint, reportTraces, R.string.report_traces_last, pickedTraces)
        findViewById<ChipGroup>(R.id.report_logs_chips).check(listOf(R.id.report_logs_last, R.id.report_logs_all,
            R.id.report_logs_none, R.id.report_logs_custom)[reportLogs.ordinal])
        findViewById<ChipGroup>(R.id.report_traces_chips).check(listOf(R.id.report_traces_last, R.id.report_traces_all,
            R.id.report_traces_none, R.id.report_traces_custom)[reportTraces.ordinal])
    } finally {
        binding = was
    }
    findViewById<Button>(R.id.report_make).isEnabled = !reportRunning
}

internal fun LauncherActivity.chosen(files: List<File>, mode: ReportMode, picked: Set<String>) = mode.chosen(files, picked)

/** As the desktop's Make the report: <Files>/reports/asura_wrath_report_<date>.zip. */
internal fun LauncherActivity.makeReport() {
    val entries = ArrayList<Pair<String, Any>>()  // name in the zip -> File or String
    if (findViewById<MaterialSwitch>(R.id.report_system).isChecked) {
        entries += "system.txt" to DeviceInfo.copyText(this)
        // The last game file check (src/game/game_check.h), from a debug run or an extraction.
        val check = File(folders.files(config), "cache/game_check.txt")
        if (check.isFile) entries += "game_check.txt" to check
    }
    if (findViewById<MaterialSwitch>(R.id.report_settings).isChecked && folders.config.isFile) {
        entries += "launcher.cfg" to folders.config
    }
    // What went in (or why a wanted part didn't) goes under the result,
    // so a report missing its log says where it looked.
    val notes = ArrayList<String>()
    val logs = logFiles()
    if (reportLogs != ReportMode.NONE && logs.isEmpty()) notes += "${logDir().absolutePath}: ${getString(R.string.logs_none)}"
    val traces = traceFiles()
    if (reportTraces != ReportMode.NONE && traces.isEmpty()) notes += "${traceDir().absolutePath}: ${getString(R.string.traces_none)}"
    Log.i(AppFolders.TAG, "report: logs ${reportLogs} of ${logs.size} in ${logDir()}, traces ${reportTraces} of ${traces.size} in ${traceDir()}")
    for (log in chosen(logs, reportLogs, pickedLogs)) entries += "logs/${log.name}" to log
    for (trace in chosen(traces, reportTraces, pickedTraces)) {
        entries += "traces/${trace.name}" to trace
        val picture = File(trace.parentFile, trace.nameWithoutExtension + ".png")
        if (picture.isFile) entries += "traces/${picture.name}" to picture
    }
    if (findViewById<MaterialSwitch>(R.id.report_save).isChecked) {
        for (save in scanSaves()) {
            for (file in save.folder.walkTopDown().filter(File::isFile)) {
                entries += "save/${save.profile}/${save.name}/${file.relativeTo(save.folder).invariantSeparatorsPath}" to file
            }
            if (save.header.isFile) entries += "save/${save.profile}/${save.header.name}" to save.header
        }
    }
    reportRunning = true
    reportZip = null
    findViewById<Button>(R.id.report_share).isVisible = false
    findViewById<Button>(R.id.report_make).isEnabled = false
    findViewById<TextView>(R.id.report_status).setText(R.string.report_writing)
    writeReportZip(entries, notes) { zip, error, packed, allNotes ->
        reportRunning = false
        findViewById<Button>(R.id.report_make).isEnabled = true
        val status = findViewById<TextView>(R.id.report_status)
        if (zip != null) {
            reportZip = zip
            status.text = (listOf(getString(R.string.report_done, zip.absolutePath,
                Formatter.formatShortFileSize(this, zip.length()))) + packed + allNotes).joinToString("\n")
            findViewById<Button>(R.id.report_share).isVisible = true
        } else {
            status.text = getString(R.string.report_failed, error)
        }
    }
}

/**
 * Writes <Files>/reports/asura_wrath_report_<date>.zip on a thread
 * (name in the zip -> File or text); `done` on the UI thread with the zip
 * (null and the error if it failed), what went in and the notes.
 */
internal fun LauncherActivity.writeReportZip(entries: List<Pair<String, Any>>, notes: MutableList<String> = ArrayList(),
                           done: (File?, String?, List<String>, List<String>) -> Unit) {
    val stamp = java.text.SimpleDateFormat("yyyy-MM-dd_HH-mm-ss", Locale.ROOT).format(java.util.Date())
    val zip = File(folders.files(config), "reports/asura_wrath_report_$stamp.zip")
    val packed = ArrayList<String>()
    Thread {
        val error = try {
            zip.parentFile?.mkdirs()
            java.util.zip.ZipOutputStream(zip.outputStream().buffered()).use { out ->
                for ((name, source) in entries) {
                    val entry = java.util.zip.ZipEntry(name)
                    if (source is File) {
                        if (!source.canRead()) {
                            notes += "${source.absolutePath}: not readable"
                            continue
                        }
                        entry.time = source.lastModified()
                        out.putNextEntry(entry)
                        source.inputStream().use { it.copyTo(out) }
                    } else {
                        out.putNextEntry(entry)
                        out.write(source.toString().toByteArray())
                    }
                    out.closeEntry()
                    packed += name
                }
            }
            null
        } catch (e: Exception) {
            zip.delete()
            e.message ?: e.toString()
        }
        Log.i(AppFolders.TAG, "report: ${if (error == null) zip.absolutePath else "failed: $error"}")
        runOnUiThread { done(if (error == null) zip else null, error, packed, notes) }
    }.start()
}
