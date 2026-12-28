package org.asurawrath.recompiled.launcher.pages

import android.content.Context
import android.util.Log
import android.text.format.Formatter
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.CheckBox
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import androidx.core.content.ContextCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.isVisible
import java.io.File
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.storage.AppFolders
import org.asurawrath.recompiled.system.DeviceInfo
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Frame16x9
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.themeColor

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Debug run -------------------------------------------------------------

internal fun LauncherActivity.startDebugRun() {
    val detailed = config.bool("detailed_logs", false)
    debugPrefs.edit()
        .putBoolean("active", true)
        .putLong("started", System.currentTimeMillis())
        .putBoolean("detailed_before", detailed)
        .putStringSet("traces_before", traceFiles().map { it.name }.toSet())
        .apply()
    if (!detailed) {
        config["detailed_logs"] = "1"  // the game reads it from launcher.cfg
        config.save()
    }
    Log.i(AppFolders.TAG, "debug run: started")
}

internal fun LauncherActivity.gameProcessRunning(): Boolean {
    val am = getSystemService(Context.ACTIVITY_SERVICE) as android.app.ActivityManager
    return am.runningAppProcesses.orEmpty().any { it.processName == "$packageName:game" }
}

/** Back in the launcher after a debug run's game ended: put Detailed logs back, show the summary. */
internal fun LauncherActivity.checkDebugRun() {
    if (inGame || !debugPrefs.getBoolean("active", false) || gameProcessRunning()) return
    val prefs = debugPrefs
    val started = prefs.getLong("started", 0L)
    val before = prefs.getStringSet("traces_before", emptySet()).orEmpty()
    prefs.edit().putBoolean("active", false).apply()
    if (!prefs.getBoolean("detailed_before", false) && config.bool("detailed_logs", false)) {
        config.remove("detailed_logs")
        config.save()
        refresh()
    }
    val logs = logFiles().filter { it.lastModified() >= started - 2000 }
    val traces = traceFiles().filter { it.name !in before }.sortedBy { it.name }
    val ended = (logs.map(File::lastModified) + traces.map(File::lastModified)).maxOrNull() ?: started
    // The fault reporter's and the renderer's last words (a crash, a lost GPU).
    val failed = logs.any { log ->
        runCatching {
            log.useLines { lines -> lines.any { "Unhandled fault" in it || "GPU device lost" in it } }
        }.getOrDefault(false)
    }
    Log.i(AppFolders.TAG, "debug run: ended, ${logs.size} logs, ${traces.size} traces, failed $failed")
    showDebugRunSummary(((ended - started) / 1000).coerceAtLeast(0), failed, logs, traces)
}

/**
 * The debug run's summary: Summary, Logs and Traces tabs (the traces a
 * grid of their pictures, each tapped out of the report or back), the
 * folder, report and Close buttons in one row. A dialog of its own,
 * sized to the screen it's on (most of it; all of a small one) and again
 * whenever that changes (turning the phone doesn't restart the launcher).
 */
internal fun LauncherActivity.showDebugRunSummary(seconds: Long, failed: Boolean, logs: List<File>, traces: List<File>) {
    val dp = resources.displayMetrics.density
    fun px(v: Int) = (v * dp).toInt()
    fun size(f: File) = Formatter.formatShortFileSize(this, f.length())
    fun picture(t: File) = File(t.parentFile, t.nameWithoutExtension + ".png")
    // The theme's page colours, as every launcher dialog.
    val light = themeColor(this, R.attr.lc_panel_text)
    val dim = themeColor(this, R.attr.lc_panel_text_dim)
    val badColor = themeColor(this, R.attr.lc_bad)
    val accent = ContextCompat.getColor(this, R.color.accent)
    val played = getString(R.string.debug_run_time, seconds / 60, seconds % 60)
    val include = BooleanArray(traces.size) { true }
    val pickedText = { getString(R.string.debug_run_picked, include.count { it }, traces.size) }

    val box = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(px(24), px(20), px(24), px(12))
        background = android.graphics.drawable.GradientDrawable().apply {
            setColor(themeColor(this@showDebugRunSummary, R.attr.lc_panel))
            cornerRadius = 24 * dp
        }
    }
    box.addView(TextView(this).apply {
        setText(R.string.debug_run_finished)
        setTextColor(light)
        textSize = 22f
        setPadding(0, 0, 0, px(10))
    })
    val tabs = com.google.android.material.tabs.TabLayout(this).apply {
        setBackgroundColor(themeColor(this@showDebugRunSummary, R.attr.lc_field))
        setTabTextColors(light, accent)
        setSelectedTabIndicatorColor(accent)
    }
    box.addView(tabs)
    // The tab's page: text (Summary, Logs) or the pictures (Traces).
    val pages = android.widget.FrameLayout(this)
    box.addView(pages, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
    val content = TextView(this).apply {
        setTextAppearance(R.style.Text_Paper_Body)
        setTextColor(light)
        setTextIsSelectable(true)
        setPadding(0, px(12), 0, px(4))
    }
    val textPage = ScrollView(this).apply { addView(content) }
    pages.addView(textPage)
    val galleryPage = ScrollView(this).apply { isVisible = false }
    val galleryBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    galleryBox.addView(TextView(this).apply {
        setTextAppearance(R.style.Text_Paper_Hint)
        setTextColor(dim)
        setText(R.string.debug_run_pick)
        setPadding(0, px(8), 0, px(8))
    })
    val grid = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    galleryBox.addView(grid)
    galleryPage.addView(galleryBox)
    pages.addView(galleryPage)
    val status = TextView(this).apply { setTextAppearance(R.style.Text_Paper_Hint); setTextColor(dim) }
    box.addView(status)

    // The pictures, decoded small once (the game's are 1280x720 or more).
    val bitmaps = arrayOfNulls<android.graphics.Bitmap>(traces.size)
    var decoding = false
    var columns = 0
    fun buildGrid(wanted: Int) {
        if (wanted == columns && grid.childCount > 0) return
        columns = wanted
        grid.removeAllViews()
        var row: LinearLayout? = null
        for ((i, _) in traces.withIndex()) {
            if (i % columns == 0) {
                row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; weightSum = columns.toFloat() }
                grid.addView(row, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT).apply { bottomMargin = px(8) })
            }
            val cell = Frame16x9(this).apply { setPadding(px(3), px(3), px(3), px(3)) }
            val image = ImageView(this).apply {
                scaleType = ImageView.ScaleType.CENTER_CROP
                setBackgroundColor(themeColor(this@showDebugRunSummary, R.attr.lc_field))
                bitmaps[i]?.let(::setImageBitmap)
                tag = "thumb$i"
            }
            cell.addView(image, android.widget.FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
            val check = CheckBox(this).apply {
                buttonTintList = android.content.res.ColorStateList.valueOf(accent)
                setBackgroundColor(0x99000000.toInt())
                isClickable = false
            }
            cell.addView(check, android.widget.FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT))
            fun mark() {
                check.isChecked = include[i]
                image.alpha = if (include[i]) 1f else 0.35f
                cell.setBackgroundColor(if (include[i]) accent else 0)
            }
            mark()
            cell.setOnClickListener {
                include[i] = !include[i]
                mark()
            }
            row?.addView(cell, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = if (i % columns < columns - 1) px(8) else 0
            })
        }
        // Empty cells keep the last row's pictures the others' size.
        val rest = (columns - traces.size % columns) % columns
        repeat(rest) { row?.addView(View(this), LinearLayout.LayoutParams(0, 1, 1f)) }
        if (!decoding) {
            decoding = true
            Thread {
                for ((i, trace) in traces.withIndex()) {
                    val bitmap = runCatching {
                        android.graphics.BitmapFactory.decodeFile(picture(trace).absolutePath,
                            android.graphics.BitmapFactory.Options().apply { inSampleSize = 4 })
                    }.getOrNull() ?: continue
                    runOnUiThread {
                        bitmaps[i] = bitmap
                        grid.findViewWithTag<ImageView>("thumb$i")?.setImageBitmap(bitmap)
                    }
                }
            }.start()
        }
    }

    val pageTexts = listOf(
        {
            listOf(
                getString(if (failed) R.string.debug_run_failed else R.string.debug_run_ok, played),
                "",
                getString(R.string.debug_run_logs, logs.size, Formatter.formatShortFileSize(this, logs.sumOf { it.length() })),
                getString(R.string.debug_run_traces, traces.size,
                    Formatter.formatShortFileSize(this, traces.sumOf { it.length() + picture(it).length() })),
            ).joinToString("\n") + if (traces.isEmpty()) "" else "\n" + pickedText()
        },
        { if (logs.isEmpty()) getString(R.string.logs_none) else logs.joinToString("\n") { "${it.name} (${size(it)})" } },
        { getString(R.string.traces_none) },
    )
    for (title in listOf(getString(R.string.debug_run_summary), getString(R.string.section_logs),
            getString(R.string.section_traces))) {
        tabs.addTab(tabs.newTab().setText(title))
    }

    // The report and Close, bottom right.
    fun textButton(text: Int) = Button(this, null, android.R.attr.borderlessButtonStyle).apply {
        setText(text)
        isAllCaps = false
        setTextColor(accent)
    }
    val make = textButton(R.string.debug_run_make)
    val close = textButton(R.string.close)
    box.addView(LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.END or Gravity.CENTER_VERTICAL
        addView(make)
        addView(close)
    }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))

    fun showTab(position: Int) {
        content.text = pageTexts[position]()
        content.setTextColor(if (failed && position == 0) badColor else light)
        val gallery = position == 2 && traces.isNotEmpty()
        galleryPage.isVisible = gallery
        textPage.isVisible = !gallery
    }
    tabs.addOnTabSelectedListener(object : com.google.android.material.tabs.TabLayout.OnTabSelectedListener {
        override fun onTabSelected(tab: com.google.android.material.tabs.TabLayout.Tab) = showTab(tab.position)
        override fun onTabUnselected(tab: com.google.android.material.tabs.TabLayout.Tab) {}
        override fun onTabReselected(tab: com.google.android.material.tabs.TabLayout.Tab) {}
    })
    showTab(0)
    LauncherArt.applyFonts(box)

    val dialog = android.app.Dialog(this)
    dialog.requestWindowFeature(android.view.Window.FEATURE_NO_TITLE)
    // Kept clear of the status and navigation bars and any cutout, in
    // either orientation: the insets the window really gets (none when
    // Android already placed it clear of them) go on top of its padding.
    val basePadding = intArrayOf(box.paddingLeft, box.paddingTop, box.paddingRight, box.paddingBottom)
    androidx.core.view.ViewCompat.setOnApplyWindowInsetsListener(box) { v, insets ->
        val bars = insets.getInsets(androidx.core.view.WindowInsetsCompat.Type.systemBars() or
            androidx.core.view.WindowInsetsCompat.Type.displayCutout())
        v.setPadding(basePadding[0] + bars.left, basePadding[1] + bars.top,
            basePadding[2] + bars.right, basePadding[3] + bars.bottom)
        insets
    }
    dialog.setContentView(box)
    dialog.window?.setBackgroundDrawable(android.graphics.drawable.ColorDrawable(android.graphics.Color.TRANSPARENT))
    // Sized to the launcher's own area now: 75% x 80%, all of it below 800 x 600 dp.
    val screen = findViewById<View>(android.R.id.content)
    fun fit() {
        // The visible part (no status or navigation bar): the dialog's window
        // is kept out of those, so sizing it to the whole screen cut the
        // buttons off at the bottom.
        val visible = android.graphics.Rect()
        screen.getWindowVisibleDisplayFrame(visible)
        val w = visible.width().takeIf { it > 0 } ?: resources.displayMetrics.widthPixels
        val h = visible.height().takeIf { it > 0 } ?: resources.displayMetrics.heightPixels
        val small = w / dp < 800 || h / dp < 600
        val dialogW = if (small) w else (w * 0.75f).toInt()
        val dialogH = if (small) h else (h * 0.8f).toInt()
        if (small) dialog.window?.setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        else dialog.window?.setLayout(dialogW, dialogH)
        if (traces.isNotEmpty()) buildGrid(((dialogW - px(48)) / px(220)).coerceIn(2, 5))
    }
    val onResize = View.OnLayoutChangeListener { _, l, t, r, b, ol, ot, or, ob ->
        if (r - l != or - ol || b - t != ob - ot) screen.post { fit() }
    }
    screen.addOnLayoutChangeListener(onResize)
    dialog.setOnDismissListener { screen.removeOnLayoutChangeListener(onResize) }
    fit()
    dialog.show()

    var zip: File? = null
    close.setOnClickListener { dialog.dismiss() }
    make.setOnClickListener {
        val done = zip
        if (done != null) {
            shareFiles(listOf(done), done.name)
            return@setOnClickListener
        }
        val entries = ArrayList<Pair<String, Any>>()
        entries += "system.txt" to DeviceInfo.copyText(this)
        if (folders.config.isFile) entries += "launcher.cfg" to folders.config
        entries += "debug_run.txt" to "Debug run: $seconds s, ${if (failed) "closed with an error" else "closed"}, " +
            "${logs.size} logs, ${traces.size} traces\n"
        for (log in logs) entries += "logs/${log.name}" to log
        for ((i, trace) in traces.withIndex()) {
            if (!include[i]) continue
            entries += "traces/${trace.name}" to trace
            if (picture(trace).isFile) entries += "traces/${picture(trace).name}" to picture(trace)
        }
        make.isEnabled = false
        status.setText(R.string.report_writing)
        writeReportZip(entries) { written, error, _, _ ->
            make.isEnabled = true
            if (written != null) {
                zip = written
                status.text = getString(R.string.report_done, written.absolutePath,
                    Formatter.formatShortFileSize(this, written.length()))
                make.setText(R.string.log_share)
            } else {
                status.text = getString(R.string.report_failed, error)
            }
        }
    }
}

internal fun LauncherActivity.toast(text: String) = Toast.makeText(this, text, Toast.LENGTH_LONG).show()
