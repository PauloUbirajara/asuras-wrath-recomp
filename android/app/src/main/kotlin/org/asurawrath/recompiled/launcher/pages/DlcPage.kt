package org.asurawrath.recompiled.launcher.pages

import android.Manifest
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.provider.OpenableColumns
import android.text.format.Formatter
import android.view.LayoutInflater
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.view.isVisible
import com.google.android.material.progressindicator.LinearProgressIndicator
import java.io.File
import java.io.FileInputStream
import kotlin.math.max
import org.asurawrath.recompiled.BuildConfig
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.Dlc
import org.asurawrath.recompiled.services.DlcInstallService
import org.asurawrath.recompiled.services.JobState
import org.asurawrath.recompiled.services.ShaderBuildService
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Section
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.themeColor

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Downloadable content --------------------------------------------------

/**
 * Shaders the game met while playing that the cache lacks: what it wrote to
 * <cache>/shader_dumps since the cache was written (a cache of the current
 * format: --update keeps it). Those draws are skipped (black) until added.
 */
internal fun LauncherActivity.shadersSeenMissing(): Int {
    val cache = folders.shaderCache(config)
    if (shaderState(cache).second != BuildConfig.SHADER_CACHE_VERSION) return 0
    val built = cache.lastModified()
    return File(cache.parentFile, "shader_dumps").listFiles()
        ?.count { it.name.endsWith(".mc") && it.lastModified() > built } ?: 0
}

/** DLC added after the cache was built (a cache of the current format: --update keeps it). */
internal fun LauncherActivity.dlcShadersMissing(): Boolean {
    val cache = folders.shaderCache(config)
    if (shaderState(cache).second != BuildConfig.SHADER_CACHE_VERSION) return false
    return Dlc.latestInstall(folders.files(config)) > cache.lastModified()
}

internal fun LauncherActivity.addDlc(uris: List<Uri>) {
    if (inGame) return  // the game reads the folder
    if (ShaderBuildService.status.state == JobState.RUNNING) {
        toast(getString(R.string.shaders_building))
        return
    }
    if (Build.VERSION.SDK_INT >= 33 &&
        checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
    ) {
        requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
    }
    // Already added? Say so first: adding again replaces it.
    val files = folders.files(config)
    Thread {
        val names = Dlc.alreadyAdded(files, uris.flatMap { dlcCandidates(it) })
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            if (names.isEmpty()) {
                startDlcInstall(uris, files)
            } else {
                dialog()
                    .setTitle(R.string.dlc_already_title)
                    .setMessage(getString(R.string.dlc_already_text, names.joinToString(", ")))
                    .setPositiveButton(R.string.dlc_extract_again) { _, _ -> startDlcInstall(uris, files) }
                    .setNegativeButton(R.string.cancel, null)
                    .show()
            }
        }
    }.start()
}

internal fun LauncherActivity.startDlcInstall(uris: List<Uri>, files: File) {
    if (inGame) return
    DlcInstallService.start(this, uris, files)
    showDlcInstall(DlcInstallService.status)
}

/** What a picked file may be, for Dlc.alreadyAdded: a package, or the files in a zip. */
internal fun LauncherActivity.dlcCandidates(uri: Uri): List<Pair<String, String?>> = runCatching {
    val fileName = contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
        ?.use { if (it.moveToFirst()) it.getString(0) else null } ?: uri.lastPathSegment?.substringAfterLast('/') ?: ""
    contentResolver.openFileDescriptor(uri, "r")?.use { fd ->
        FileInputStream(fd.fileDescriptor).channel.use { channel ->
            val head = Dlc.head(channel)
            if (head.size >= 2 && head[0] == 'P'.code.toByte() && head[1] == 'K'.code.toByte()) {
                Dlc.zipNames(channel).filter { !it.endsWith("/") }.map { it.substringAfterLast('/') to null }
            } else {
                val display = runCatching { Dlc.readHeader(head, dlcMessages).displayName }.getOrNull()
                listOf(fileName.substringBeforeLast('.').takeIf { Dlc.isPackageName(it) }.orEmpty().ifEmpty { fileName } to display)
            }
        }
    } ?: emptyList()
}.getOrDefault(emptyList())

internal fun LauncherActivity.showDlcInstall(s: DlcInstallService.Status) {
    val running = s.state == JobState.RUNNING
    val progress = findViewById<LinearProgressIndicator>(R.id.dlc_progress)
    progress.isVisible = running
    if (running && s.totalBytes > 0) {
        progress.isIndeterminate = false
        progress.max = 1000
        progress.progress = (s.doneBytes * 1000 / s.totalBytes).toInt()
    }
    val text = DlcInstallService.statusText(this, s)
    findViewById<TextView>(R.id.dlc_status).apply {
        isVisible = text.isNotEmpty()
        this.text = text
    }
    findViewById<Button>(R.id.dlc_add).apply {
        setText(if (running) R.string.cancel else R.string.dlc_add)
        isEnabled = !inGame
    }
    if (running) summaries[Section.DLC]?.text = text
}

internal fun LauncherActivity.refreshDlc() {
    val files = folders.files(config)
    findViewById<TextView>(R.id.dlc_path).text = Dlc.folder(files).absolutePath
    showDlcInstall(DlcInstallService.status)
    val list = findViewById<LinearLayout>(R.id.dlc_list)
    list.removeAllViews()
    val running = DlcInstallService.status.state == JobState.RUNNING
    for (d in Dlc.scan(files)) {
        val card = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        card.addView(TextView(this).apply { setTextAppearance(R.style.Text_Paper_Heading); text = d.name })
        if (d.about != 0) card.addView(hint(getString(d.about)))
        val state = when (d.state) {
            Dlc.State.MISSING -> getString(R.string.dlc_not_added)
            Dlc.State.PACKAGE -> getString(R.string.dlc_not_extracted)
            Dlc.State.EMPTY -> getString(R.string.dlc_empty)
            Dlc.State.INSTALLED -> getString(R.string.dlc_installed, Formatter.formatShortFileSize(this, d.bytes))
        }
        card.addView(body(state).apply {
            if (d.state != Dlc.State.MISSING) {
                setTextColor(themeColor(this@refreshDlc,
                    if (d.state == Dlc.State.INSTALLED) R.attr.lc_good else R.attr.lc_bad))
            }
        })
        if (d.state != Dlc.State.MISSING) {
            val armed = dlcConfirm == d.pkg
            card.addView((LayoutInflater.from(this).inflate(R.layout.paper_button, card, false) as Button).apply {
                text = getString(if (armed) R.string.dlc_remove_confirm else R.string.dlc_remove)
                isEnabled = !running && !inGame
                setOnClickListener {
                    if (dlcConfirm != d.pkg) {
                        dlcConfirm = d.pkg
                    } else {
                        dlcConfirm = null
                        toast(getString(if (Dlc.remove(files, d.pkg)) R.string.dlc_removed else R.string.dlc_remove_failed))
                    }
                    refreshDlc()
                    summaries[Section.DLC]?.text = summary(Section.DLC)
                }
            })
        }
        list.addView(card)
    }
    LauncherArt.applyFonts(list)
}
