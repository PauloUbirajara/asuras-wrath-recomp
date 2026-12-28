package org.asurawrath.recompiled.launcher.pages

import android.Manifest
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.provider.OpenableColumns
import android.widget.Button
import android.widget.TextView
import androidx.core.view.isVisible
import com.google.android.material.progressindicator.LinearProgressIndicator
import java.io.File
import kotlin.math.max
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.services.IsoExtractService
import org.asurawrath.recompiled.services.JobState
import org.asurawrath.recompiled.services.ShaderBuildService
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Section
import org.asurawrath.recompiled.launcher.LauncherActivity.ShaderState

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Disc image ------------------------------------------------------------

/**
 * Extracts the picked .iso into the Files folder, in a folder named after
 * the image (as the desktop launcher does), with IsoExtractService.
 */
internal fun LauncherActivity.extractIso(uri: Uri) {
    if (ShaderBuildService.status.state == JobState.RUNNING) {
        toast(getString(R.string.shaders_building))
        return
    }
    if (Build.VERSION.SDK_INT >= 33 &&
        checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
    ) {
        requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
    }
    val name = runCatching {
        contentResolver.query(uri, arrayOf(android.provider.OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { if (it.moveToFirst()) it.getString(0) else null }
    }.getOrNull()?.substringBeforeLast('.')?.replace('/', '_')?.trim()?.takeIf { it.isNotEmpty() } ?: "game"
    IsoExtractService.start(this, uri, File(folders.files(config), name), File(folders.files(config), "cache"))
    showIsoExtract(IsoExtractService.status)
}

internal fun LauncherActivity.showIsoExtract(s: IsoExtractService.Status) {
    val running = s.state == JobState.RUNNING
    val progress = findViewById<LinearProgressIndicator>(R.id.iso_progress)
    progress.isVisible = running
    if (running && s.totalBytes > 0) {
        progress.isIndeterminate = false
        progress.max = 1000
        progress.progress = (s.doneBytes * 1000 / s.totalBytes).toInt()
    }
    val text = IsoExtractService.statusText(this, s)
    findViewById<TextView>(R.id.iso_status).apply {
        isVisible = text.isNotEmpty()
        this.text = text
    }
    findViewById<Button>(R.id.game_extract_iso).apply {
        setText(if (running) R.string.iso_stop else R.string.iso_extract)
        // The game reads the folder.
        isEnabled = !inGame
    }
    findViewById<Button>(R.id.game_choose).isEnabled = !running
}

/** The build's progress line and buttons (as the desktop launcher's). */
internal fun LauncherActivity.showShaderBuild(s: ShaderBuildService.Status) {
    val running = s.state == JobState.RUNNING
    val progress = findViewById<LinearProgressIndicator>(R.id.shaders_progress)
    progress.isVisible = running
    when {
        s.total > 0 -> { progress.isIndeterminate = false; progress.max = s.total; progress.progress = s.done }
        s.packages > 0 -> { progress.isIndeterminate = false; progress.max = s.packages; progress.progress = s.read }
        else -> if (!progress.isIndeterminate) {
            progress.isVisible = false
            progress.isIndeterminate = true
            progress.isVisible = running
        }
    }
    val text = ShaderBuildService.statusText(this, s)
    findViewById<TextView>(R.id.shaders_build_status).apply {
        isVisible = text.isNotEmpty()
        this.text = text
    }
    val cache = folders.shaderCache(config)
    val stoppedAt = if (running) 0 else ShaderBuildService.stoppedAt(cache)
    val dlcMissing = !running && dlcShadersMissing()
    if (dlcMissing && text.isEmpty()) {
        findViewById<TextView>(R.id.shaders_build_status).apply {
            isVisible = true
            setText(R.string.dlc_shaders_missing)
        }
    }
    val seenMissing = if (running || dlcMissing || inGame) 0 else shadersSeenMissing()
    if (seenMissing > 0 && text.isEmpty()) {
        findViewById<TextView>(R.id.shaders_build_status).apply {
            isVisible = true
            this.text = resources.getQuantityString(R.plurals.shaders_seen_missing, seenMissing, seenMissing)
        }
    }
    findViewById<Button>(R.id.shaders_add_missing).isVisible = seenMissing > 0
    findViewById<Button>(R.id.shaders_build).text = when {
        running -> getString(R.string.shaders_build_stop)
        dlcMissing -> getString(R.string.dlc_shaders_add)
        stoppedAt > 0 -> getString(R.string.shaders_build_continue, stoppedAt)
        shaderState(cache).first == ShaderState.MISSING -> getString(R.string.shaders_build)
        else -> getString(R.string.shaders_rebuild)
    }
    // "Rebuild" starts over by itself; a stopped build can be dropped.
    findViewById<Button>(R.id.shaders_start_over).isVisible = stoppedAt > 0
    findViewById<Button>(R.id.shaders_import).isEnabled = !running && !inGame
    if (inGame) {
        // The game reads the cache; no build or import under it.
        findViewById<Button>(R.id.shaders_build).isEnabled = false
        findViewById<Button>(R.id.shaders_start_over).isEnabled = false
        findViewById<TextView>(R.id.shaders_build_status).apply {
            isVisible = true
            setText(R.string.shaders_in_game)
        }
    }
    summaries[Section.SHADERS]?.text = summary(Section.SHADERS)
}
