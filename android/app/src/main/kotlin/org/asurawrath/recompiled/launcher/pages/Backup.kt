package org.asurawrath.recompiled.launcher.pages

import android.util.Log
import android.Manifest
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.provider.OpenableColumns
import android.text.format.Formatter
import com.google.android.material.checkbox.MaterialCheckBox
import android.view.View
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.view.isVisible
import com.google.android.material.progressindicator.LinearProgressIndicator
import java.io.File
import java.io.FileInputStream
import kotlin.math.max
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.services.BackupService
import org.asurawrath.recompiled.services.JobState
import org.asurawrath.recompiled.storage.AppFolders
import org.asurawrath.recompiled.storage.ImportGuard
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Section
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.SETTINGS_HEADER
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.DEVICE_KEYS
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.FOLDER_KEYS
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.LauncherConfig

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Settings › Backup -----------------------------------------------------

internal fun LauncherActivity.partName(p: BackupService.Part) = getString(when (p) {
    BackupService.Part.SETTINGS -> R.string.backup_part_settings
    BackupService.Part.SAVES -> R.string.backup_part_saves
    BackupService.Part.CACHE -> R.string.backup_part_cache
    BackupService.Part.GAME -> R.string.backup_part_game
    BackupService.Part.DLC -> R.string.backup_part_dlc
})

internal fun LauncherActivity.partSize(sizes: BackupService.Sizes, p: BackupService.Part): String {
    val files = sizes.files[p] ?: 0L
    if (files == 0L) return getString(R.string.backup_empty)
    val bytes = Formatter.formatShortFileSize(this, sizes.bytes[p] ?: 0L)
    return if (p == BackupService.Part.SETTINGS) bytes
    else resources.getQuantityString(R.plurals.backup_files, files.toInt().coerceAtMost(Int.MAX_VALUE), bytes, files.toInt())
}

internal fun LauncherActivity.total(sizes: BackupService.Sizes, parts: Set<BackupService.Part>) =
    Formatter.formatShortFileSize(this, parts.sumOf { sizes.bytes[it] ?: 0L })

/** Checkboxes for each part, its size beside it; `onChange` after a tap. */
internal fun LauncherActivity.partBoxes(into: LinearLayout, chosen: MutableSet<BackupService.Part>, sizes: BackupService.Sizes?,
                      present: BackupService.Sizes?, enabled: Boolean, onChange: () -> Unit) {
    into.removeAllViews()
    for (p in BackupService.Part.entries) {
        val there = present == null || (present.files[p] ?: 0L) > 0
        val size = when {
            !there -> getString(R.string.backup_not_in_backup)
            sizes == null -> getString(R.string.backup_measuring)
            else -> partSize(sizes, p)
        }
        into.addView(MaterialCheckBox(this).apply {
            text = "${partName(p)} · $size"
            setTextAppearance(R.style.Text_Paper_Body)
            isChecked = there && p in chosen
            isEnabled = enabled && there
            setOnCheckedChangeListener { _, on ->
                if (on) chosen += p else chosen -= p
                onChange()
            }
        })
    }
}

internal fun LauncherActivity.refreshBackup() {
    val files = folders.files(config)
    val game = gameFolder()?.takeIf { it.isDirectory }
    if (backupSizes == null && !backupMeasuring) {
        backupMeasuring = true
        config.save()
        val settings = folders.config
        Thread {
            val sizes = BackupService.measure(files, game, settings)
            runOnUiThread {
                backupMeasuring = false
                backupSizes = sizes
                if (!isFinishing && !isDestroyed && section == Section.BACKUP) refreshBackup()
            }
        }.start()
    }
    val running = BackupService.status.state == JobState.RUNNING
    partBoxes(findViewById(R.id.backup_parts), backupParts, backupSizes, null, !running) { showBackupTotals() }
    showRestore()
    showBackupTotals()
    showBackup(BackupService.status)
    LauncherArt.applyFonts(findViewById(R.id.section_backup))
}

internal fun LauncherActivity.showBackupTotals() {
    findViewById<TextView>(R.id.backup_total).text = getString(R.string.backup_size,
        backupSizes?.let { total(it, backupParts) } ?: getString(R.string.backup_measuring))
    val running = BackupService.status.state == JobState.RUNNING
    findViewById<Button>(R.id.backup_export).isEnabled = running || backupParts.isNotEmpty()
    findViewById<View>(R.id.backup_restore).findViewWithTag<TextView>("restore_total")?.text =
        getString(R.string.backup_to_restore, total(restoreSizes, restoreParts))
    findViewById<View>(R.id.backup_restore).findViewWithTag<Button>("restore_button")?.isEnabled =
        !running && !inGame && restoreParts.any { (restoreSizes.files[it] ?: 0L) > 0 }
}

/** The panel for a picked backup: what it has, what to put back. */
internal fun LauncherActivity.showRestore() {
    val panel = findViewById<LinearLayout>(R.id.backup_restore)
    panel.removeAllViews()
    val uri = restoreUri
    val running = BackupService.status.state == JobState.RUNNING
    panel.isVisible = uri != null && !(running && BackupService.status.restoring)
    if (uri == null) return
    panel.addView(TextView(this).apply {
        setTextAppearance(R.style.Text_Paper_Heading)
        text = getString(R.string.backup_restore_from, displayName(uri))
    })
    val boxes = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    partBoxes(boxes, restoreParts, restoreSizes, restoreSizes, !running) { showBackupTotals() }
    panel.addView(boxes)
    panel.addView(body("").apply { tag = "restore_total" })
    if ((restoreSizes.files[BackupService.Part.GAME] ?: 0L) > 0) {
        panel.addView(hint(getString(R.string.backup_game_to, restoreGameDir().absolutePath)))
    }
    panel.addView(hint(getString(R.string.backup_replaces)))
    panel.addView(Button(this, null, 0, R.style.Widget_Paper_Button).apply {
        tag = "restore_button"
        setText(R.string.backup_restore)
        setOnClickListener { startRestore() }
    })
    panel.addView(Button(this, null, 0, R.style.Widget_Paper_Button).apply {
        setText(R.string.cancel)
        setOnClickListener {
            restoreUri = null
            showRestore()
        }
    })
}

internal fun LauncherActivity.displayName(uri: Uri): String = runCatching {
    contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
        ?.use { if (it.moveToFirst()) it.getString(0) else null }
}.getOrNull() ?: uri.lastPathSegment?.substringAfterLast('/') ?: "?"

internal fun LauncherActivity.showBackup(s: BackupService.Status) {
    if (findViewById<View>(R.id.section_backup) == null) return
    val running = s.state == JobState.RUNNING
    val progress = findViewById<LinearProgressIndicator>(R.id.backup_progress)
    progress.isVisible = running
    if (running && s.totalBytes > 0) {
        progress.isIndeterminate = false
        progress.max = 1000
        progress.progress = (s.doneBytes * 1000 / s.totalBytes).toInt()
    }
    val text = BackupService.statusText(this, s)
    findViewById<TextView>(R.id.backup_status).apply {
        isVisible = text.isNotEmpty()
        this.text = text
    }
    findViewById<Button>(R.id.backup_export).setText(
        if (running && !s.restoring) R.string.cancel else R.string.backup_export)
    findViewById<Button>(R.id.backup_import).isEnabled = !running && !inGame
    if (running && s.restoring) {
        findViewById<View>(R.id.backup_restore).isVisible = false
    }
}

internal fun LauncherActivity.askNotifications() {
    if (Build.VERSION.SDK_INT >= 33 &&
        checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
    ) {
        requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
    }
}

internal fun LauncherActivity.exportBackup(uri: Uri) {
    if (BackupService.status.state == JobState.RUNNING) return
    config.save()
    askNotifications()
    BackupService.export(this, uri, backupParts.toSet(), folders.files(config),
        gameFolder()?.takeIf { it.isDirectory }, folders.config)
    showBackup(BackupService.status)
}

/** A backup .zip (shown to choose from) or a settings file (imported now). */
internal fun LauncherActivity.importPicked(uri: Uri) {
    val head = runCatching {
        contentResolver.openInputStream(uri)?.use { input -> ByteArray(2).also { input.read(it) } }
    }.getOrNull()
    if (head == null || head[0] != 'P'.code.toByte() || head[1] != 'K'.code.toByte()) {
        restoreUri = null
        importSettings(uri)
        return
    }
    val sizes = runCatching {
        contentResolver.openFileDescriptor(uri, "r")?.use { fd ->
            FileInputStream(fd.fileDescriptor).channel.use { BackupService.contents(it) }
        }
    }.getOrNull()
    if (sizes == null) {
        toast(getString(R.string.backup_not_backup))
        return
    }
    restoreUri = uri
    restoreSizes = sizes
    restoreParts.clear()
    restoreParts += BackupService.Part.entries.filter { (sizes.files[it] ?: 0L) > 0 }
    refreshBackup()
}

/** Where a restored game goes: the game folder, else the Files folder's game/ (as on desktop). */
internal fun LauncherActivity.restoreGameDir(): File = gameFolder()?.takeIf { it.isDirectory } ?: File(folders.files(config), "game")

internal fun LauncherActivity.startRestore() {
    val uri = restoreUri ?: return
    if (inGame || BackupService.status.state == JobState.RUNNING) return
    if (!filesReady()) return
    askNotifications()
    val parts = restoreParts.filter { (restoreSizes.files[it] ?: 0L) > 0 }.toSet()
    BackupService.restore(this, uri, parts, folders.files(config), restoreGameDir(),
        File(folders.root, "launcher.cfg.restored"))
    showBackup(BackupService.status)
    showRestore()
}

/** After a restore: the game folder pointed at the game, the settings merged like an import. */
internal fun LauncherActivity.finishRestore(s: BackupService.Status) {
    val settings = File(s.settingsFile)
    if (s.state == JobState.DONE) {
        restoreUri = null
        val game = File(s.gameDir)
        if (BackupService.Part.GAME in s.parts && File(game, "default.xex").isFile &&
            config["game_data"] != game.absolutePath) {
            config["game_data"] = game.absolutePath
            save()
        }
        if (BackupService.Part.SETTINGS in s.parts && settings.isFile) {
            val lines = runCatching { settings.readLines().filter { it.isNotEmpty() } }.getOrNull()
            settings.delete()
            importSettingsLines(lines)  // recreates the activity
            return
        }
    }
    settings.delete()
    refresh()
}

/**
 * A launcher.cfg from this or another device (desktop files are the same
 * format; keys one side doesn't know are ignored there). This device's
 * folders, GPU and window keys stay as they are: another device's would
 * point at folders or a GPU this one doesn't have. Keys the file lacks
 * keep their current values.
 */
internal fun LauncherActivity.importSettings(uri: Uri) {
    val lines = try {
        contentResolver.openInputStream(uri)?.use { it.readBytes() }
            ?.takeIf { it.size < (1 shl 20) }  // not a settings file anyway
            ?.toString(Charsets.UTF_8)?.lines()?.filter { it.isNotEmpty() }
    } catch (e: Exception) {
        Log.e(AppFolders.TAG, "reading the settings failed", e)
        null
    }
    importSettingsLines(lines)
}

internal fun LauncherActivity.importSettingsLines(lines: List<String>?) {
    if (lines == null || lines.firstOrNull()?.startsWith(SETTINGS_HEADER) != true) {
        toast(getString(R.string.backup_not_settings))
        return
    }
    // The file's settings over the current ones: what it doesn't have (a
    // desktop file has no touch layout) stays as it is.
    fun key(line: String) = if (line.startsWith("#")) "" else line.substringBefore('=', "")
    // The folders come along when they exist on this device (a backup of
    // this phone, or the same layout).
    fun folderHere(line: String) =
        key(line) in FOLDER_KEYS && line.substringAfter('=').let { it.isNotEmpty() && File(it).isDirectory }
    val imported = lines.drop(1).filter { key(it).isNotEmpty() && (key(it) !in DEVICE_KEYS || folderHere(it)) }
        .map(::key).toSet()
    val current = folders.config.takeIf { it.isFile }?.readLines()?.filter { it.isNotEmpty() } ?: emptyList()
    val merged = (listOf(SETTINGS_HEADER) +
        current.filter { key(it).isNotEmpty() && key(it) !in imported } +
        lines.drop(1).filter { key(it).isNotEmpty() && key(it) in imported }).toMutableList()
    try {
        ImportGuard.keep(folders.config)
        folders.config.writeText(merged.joinToString("\n", postfix = "\n"))
    } catch (e: Exception) {
        Log.e(AppFolders.TAG, "writing the settings failed", e)
        toast(getString(R.string.backup_failed))
        return
    }
    config = LauncherConfig.load(folders.config)
    toast(getString(R.string.backup_imported))
    applyLanguage()
    recreate()  // every page shows the new values
}
