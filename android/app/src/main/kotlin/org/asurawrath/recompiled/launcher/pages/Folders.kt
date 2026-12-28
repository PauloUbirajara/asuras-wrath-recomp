package org.asurawrath.recompiled.launcher.pages

import android.net.Uri
import android.text.format.Formatter
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import com.google.android.material.progressindicator.LinearProgressIndicator
import java.io.File
import kotlin.math.max
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.Dlc
import org.asurawrath.recompiled.services.BackupService
import org.asurawrath.recompiled.services.DlcInstallService
import org.asurawrath.recompiled.services.IsoExtractService
import org.asurawrath.recompiled.services.JobState
import org.asurawrath.recompiled.services.ShaderBuildService
import org.asurawrath.recompiled.storage.FilesScan
import org.asurawrath.recompiled.storage.OldFiles
import org.asurawrath.recompiled.storage.StorageAccess
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Section
import org.asurawrath.recompiled.launcher.LauncherActivity.Page
import org.asurawrath.recompiled.launcher.LauncherActivity.ShaderState
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.askedForFiles
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.pendingPick
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.PICK_ASK_FILES

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Folders ---------------------------------------------------------------

/** The game folder: launcher.cfg's, else extracted/ when the game is there. */
internal fun LauncherActivity.gameFolder(): File? =
    config["game_data"]?.takeIf { it.isNotEmpty() }?.let(::File)
        ?: folders.defaultGame.takeIf { File(it, "default.xex").isFile }

internal fun LauncherActivity.gameFound() = gameFolder()?.let { File(it, "default.xex").isFile } == true

/**
 * A Files folder of the player's own: not the default, inside the app's
 * folder (Android/data/…), which Android deletes with the app, saves and
 * all, and which other apps and the computer can't always reach.
 */
internal fun LauncherActivity.filesChosen(): Boolean {
    val chosen = config["data_folder"]?.takeIf { it.isNotEmpty() } ?: return false
    return !insideAppFolder(File(chosen))
}

internal fun LauncherActivity.insideAppFolder(f: File): Boolean {
    val path = f.absolutePath + "/"
    return path.startsWith(folders.root.absolutePath + "/") || path.startsWith(filesDir.absolutePath + "/")
}

/** True with a Files folder chosen; else asks for one (Play, the disc image, add-ons and the rest wait for it). */
internal fun LauncherActivity.filesReady(): Boolean {
    if (filesChosen()) return true
    askForFiles()
    return false
}

/**
 * Back from the system's "All files access" page (or at start): what
 * waited for it goes on (the Files folder's question, a folder picker);
 * else, with no Files folder yet, the start asks for one.
 */
internal fun LauncherActivity.afterAccess() {
    val pending = pendingPick
    if (pending != null) {
        pendingPick = null
        if (pending == PICK_ASK_FILES) {
            if (!filesChosen()) askForFiles()  // asks for the access again when still missing
        } else if (StorageAccess.granted(this)) {
            pickers().getOrNull(pending)?.launch(null)
        }
        return
    }
    if (!askedForFiles && !filesChosen()) askForFiles()
}

internal fun LauncherActivity.pickers() = listOf(pickFiles, pickGame)

// Access first (the folder can't be used without it), then the Files
// folder's question. Counts as asked only once answered: applying the
// language at start recreates the activity, which closes a dialog shown
// before that.
internal fun LauncherActivity.askForFiles() {
    if (filesDialog?.isShowing == true) return
    if (!StorageAccess.granted(this)) {
        filesDialog = dialog()
            .setTitle(R.string.access_title)
            .setMessage(R.string.access_text)
            .setPositiveButton(R.string.open_settings) { _, _ ->
                pendingPick = PICK_ASK_FILES
                StorageAccess.request(this)
            }
            .setNegativeButton(R.string.cancel) { _, _ -> askedForFiles = true }
            .setOnCancelListener { askedForFiles = true }
            .show()
        return
    }
    filesDialog = dialog()
        .setTitle(R.string.files_choose_title)
        .setMessage(R.string.files_choose_text)
        .setPositiveButton(R.string.choose_folder) { _, _ -> askedForFiles = true; choose(pickFiles) }
        .setNegativeButton(R.string.cancel) { _, _ -> askedForFiles = true }
        .setOnCancelListener { askedForFiles = true }
        .show()
}

internal fun LauncherActivity.choose(picker: androidx.activity.result.ActivityResultLauncher<Uri?>) {
    if (!StorageAccess.granted(this)) {
        dialog()
            .setTitle(R.string.access_title)
            .setMessage(R.string.access_text)
            .setPositiveButton(R.string.open_settings) { _, _ ->
                // Picked once access is given (afterAccess).
                pendingPick = pickers().indexOf(picker).takeIf { it >= 0 }
                StorageAccess.request(this)
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
        return
    }
    picker.launch(null)
}

internal fun LauncherActivity.folderPicked(uri: Uri, files: Boolean) {
    val path = StorageAccess.treePath(uri)
    if (path == null) {
        toast(getString(R.string.folder_unsupported))
        return
    }
    if (files) {
        if (insideAppFolder(path)) {
            toast(getString(R.string.files_in_app_folder))
            return
        }
        if (!path.isDirectory && !path.mkdirs() || !path.canWrite()) {
            toast(getString(R.string.files_not_writable))
            return
        }
        val old = folders.files(config)
        if (old.absoluteFile == path.absoluteFile) return
        config["data_folder"] = path.absolutePath
        save()
        // Looking in and beside it is the player's choice (files_scan): the
        // Folders section shows that button, so that's where the player goes.
        offerMove(old, path) {
            refreshFiles()
            if (!inGame) {
                if (page != Page.GAME || section != Section.FOLDERS) showPage(Page.GAME, Section.FOLDERS)
                findViewById<Button>(R.id.files_scan)?.let { scan ->
                    scan.post { scan.requestFocus(); scan.parent.requestChildFocus(scan, scan) }
                }
            }
        }
        return
    } else {
        config["game_data"] = path.absolutePath
    }
    save()
}

// --- Moving the Files folder -----------------------------------------------

/** After choosing another Files folder: what the old one holds can come along. */
internal fun LauncherActivity.offerMove(old: File, new: File, then: () -> Unit) {
    val entries = old.listFiles()?.filter { it.name != ".nomedia" }.orEmpty()
    if (entries.isEmpty()) return then()
    if (busyWithFiles()) {
        toast(getString(R.string.files_move_later))
        return then()
    }
    var answered = false
    dialog()
        .setTitle(R.string.files_move_title)
        .setMessage(getString(R.string.files_move_text, old.absolutePath))
        .setPositiveButton(R.string.files_move) { _, _ -> answered = true; moveFiles(old, new, then) }
        .setNegativeButton(R.string.files_move_leave) { _, _ -> answered = true; then() }
        .setOnDismissListener { if (!answered) then() }
        .show()
}

/**
 * The Files folder (Scan nearby folders button): what the player keeps in it or below
 * (FilesScan, as the desktop's first start beside the launcher). The
 * game folder when none is set, a save when the folder has none of its
 * own (added as a slot, in use), add-ons not added yet; an older Files
 * folder's saves, installed add-ons and caches (OldFiles), on the player's yes.
 */
internal fun LauncherActivity.scanFiles(dir: File) {
    if (inGame) return
    // While it looks: a dialog (Cancel drops what was found), the folder buttons off.
    val folderButtons = listOf(R.id.files_choose, R.id.files_scan, R.id.game_choose).map { findViewById<Button>(it) }
    folderButtons.forEach { it.isEnabled = false }
    // Beside it too, unless the folder is at the top of a storage volume.
    val beside = FilesScan.looksBeside(dir)
    val where = if (beside) dir.absoluteFile.parent ?: dir.absolutePath else dir.absolutePath
    var lookingAt: TextView? = null  // the folder being searched from
    val cancelled = java.util.concurrent.atomic.AtomicBoolean(false)
    val builder = dialog()
    val shown = builder
        .setTitle(R.string.files_scanning)
        .setView(LinearLayout(builder.context).apply {
            orientation = LinearLayout.VERTICAL
            val pad = (24 * resources.displayMetrics.density).toInt()
            setPadding(pad, pad / 2, pad, 0)
            addView(com.google.android.material.progressindicator.LinearProgressIndicator(context).apply {
                isIndeterminate = true
            })
            // In the dialog's colours (hint() is for the paper pages).
            addView(hint(dir.absolutePath).apply {
                lookingAt = this
                setTextColor(com.google.android.material.color.MaterialColors.getColor(
                    builder.context, com.google.android.material.R.attr.colorOnSurfaceVariant, currentTextColor))
            })
        })
        .setNegativeButton(R.string.cancel) { _, _ ->
            cancelled.set(true)
            folderButtons.forEach { it.isEnabled = true }
        }
        .setCancelable(false)
        .show()
    val haveGame = gameFound()
    Thread {
        val found = FilesScan.scan(dir, haveGame, cancelled = { cancelled.get() }) { from ->
            runOnUiThread { lookingAt?.text = from.absolutePath }
        }
        if (cancelled.get()) return@Thread  // the dialog is gone and the buttons back on
        val plan = found.oldFiles?.let { old ->
            runCatching { OldFiles.plan(old, dir) { shaderState(it).first == ShaderState.READY } }.getOrNull()
        }?.takeIf { !it.empty }
        val dlc = newDlc(found.dlc, dir)
        runOnUiThread {
            if (cancelled.get()) return@runOnUiThread
            shown.dismiss()
            folderButtons.forEach { it.isEnabled = true }
            if (isFinishing || isDestroyed || folders.files(config).absoluteFile != dir.absoluteFile) return@runOnUiThread
            found.game?.let { game ->
                if (!gameFound()) {
                    config["game_data"] = game.absolutePath
                    save()
                    toast(getString(R.string.files_found_game, game.absolutePath))
                }
            }
            when {
                plan != null -> askOldFiles(plan, dir) { Thread { addDlcFound(newDlc(found.dlc, dir)) }.start() }
                dlc.isNotEmpty() -> addDlc(dlc)
                found.game == null -> toast(if (beside) getString(R.string.files_scan_nothing, where)
                                            else getString(R.string.files_scan_nothing_inside, where))
            }
        }
    }.start()
}

/** Add-on packages and zips found, not added yet. Not on the UI thread (they're read). */
internal fun LauncherActivity.newDlc(found: List<File>, files: File): List<Uri> =
    found.map { Uri.fromFile(it) }.filter { Dlc.alreadyAdded(files, dlcCandidates(it)).isEmpty() }

internal fun LauncherActivity.addDlcFound(dlc: List<Uri>) = runOnUiThread {
    if (!isFinishing && !isDestroyed && dlc.isNotEmpty()) addDlc(dlc)
}

/**
 * An older Files folder found by the scan (OldFiles): says what it has
 * that this one doesn't and copies it on Copy. [then] either way.
 */
internal fun LauncherActivity.askOldFiles(plan: OldFiles.Plan, files: File, then: () -> Unit) {
    val lines = ArrayList<String>()
    if (plan.saves.isNotEmpty()) lines += getString(R.string.files_old_saves, plan.saves.size)
    if (plan.dlc.isNotEmpty()) lines += getString(R.string.files_old_dlc, plan.dlc.joinToString(", ") { it.name })
    if (plan.shaders != null) lines += getString(R.string.files_old_shaders)
    if (plan.caches.isNotEmpty()) lines += getString(R.string.files_old_caches)
    var answered = false
    dialog()
        .setTitle(R.string.files_old_title)
        .setMessage(getString(R.string.files_old_text, plan.from.absolutePath, lines.joinToString("\n"),
            Formatter.formatShortFileSize(this, plan.bytes)))
        .setPositiveButton(R.string.files_old_copy) { _, _ -> answered = true; copyOldFiles(plan, files, then) }
        .setNegativeButton(R.string.files_old_skip) { _, _ -> answered = true; then() }
        .setOnDismissListener { if (!answered) then() }
        .show()
}

internal fun LauncherActivity.copyOldFiles(plan: OldFiles.Plan, files: File, then: () -> Unit) {
    if (busyWithFiles()) {
        toast(getString(R.string.files_old_later))
        then()
        return
    }
    val stop = java.util.concurrent.atomic.AtomicBoolean(false)
    val bar = com.google.android.material.progressindicator.LinearProgressIndicator(this).apply {
        max = 1000
        val pad = (24 * resources.displayMetrics.density).toInt()
        setPadding(pad, pad / 2, pad, 0)
    }
    val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; addView(bar) }
    val shown = dialog()
        .setTitle(R.string.files_old_copying)
        .setView(box)
        .setNegativeButton(R.string.cancel) { _, _ -> stop.set(true) }
        .setCancelable(false)
        .show()
    Thread {
        var last = 0L
        val result = OldFiles.copy(plan, files, object : OldFiles.Progress {
            override val cancelled get() = stop.get()
            override fun done(bytes: Long, total: Long) {
                val now = System.currentTimeMillis()
                if (now - last < 250) return
                last = now
                val at = (bytes * 1000 / total).toInt().coerceIn(0, 1000)
                runOnUiThread { bar.setProgressCompat(at, true) }
            }
        })
        runOnUiThread {
            if (shown.isShowing) shown.dismiss()
            if (isFinishing || isDestroyed) return@runOnUiThread
            val copied = ArrayList<String>()
            if (result.saves > 0) copied += getString(R.string.files_old_saves, result.saves)
            if (result.dlc > 0) copied += getString(R.string.files_old_dlc, result.dlc.toString())
            if (result.shaders) copied += getString(R.string.files_old_shaders)
            if (result.caches > 0) copied += getString(R.string.files_old_caches)
            val text = if (result.errors.isEmpty()) getString(R.string.files_old_done)
                       else getString(R.string.files_old_failed, result.errors.joinToString("; "))
            dialog()
                .setTitle(R.string.files_old_title_done)
                .setMessage(if (copied.isEmpty()) text else text + "\n\n" + copied.joinToString("\n"))
                .setPositiveButton(android.R.string.ok, null)
                .setOnDismissListener { then() }
                .show()
            refresh()
            refreshSaves()
            refreshDlc()
        }
    }.start()
}

internal fun LauncherActivity.busyWithFiles() = inGame ||
    ShaderBuildService.status.state == JobState.RUNNING ||
    IsoExtractService.status.state == JobState.RUNNING ||
    DlcInstallService.status.state == JobState.RUNNING ||
    BackupService.status.state == JobState.RUNNING

internal fun LauncherActivity.moveFiles(old: File, new: File, then: () -> Unit) {
    val bar = com.google.android.material.progressindicator.LinearProgressIndicator(this).apply {
        max = 1000
        val pad = (24 * resources.displayMetrics.density).toInt()
        setPadding(pad, pad / 2, pad, 0)
    }
    val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; addView(bar) }
    val shown = dialog()
        .setTitle(R.string.files_moving)
        .setView(box)
        .setCancelable(false)
        .show()
    Thread {
        val total = old.walkTopDown().filter { it.isFile }.sumOf { it.length() }.coerceAtLeast(1L)
        var done = 0L
        var last = 0L
        var failed: String? = null
        fun step(bytes: Long) {
            done += bytes
            val now = System.currentTimeMillis()
            if (now - last < 250) return
            last = now
            val at = (done * 1000 / total).toInt()
            runOnUiThread { bar.setProgressCompat(at, true) }
        }
        // A folder or file is renamed when it can be (same storage), else copied and deleted.
        fun move(src: File, dst: File) {
            if (src.isDirectory) {
                if (!dst.exists() && src.renameTo(dst)) {
                    step(dst.walkTopDown().filter { it.isFile }.sumOf { it.length() })
                    return
                }
                dst.mkdirs()
                src.listFiles()?.forEach { move(it, File(dst, it.name)) }
                src.delete()
            } else {
                val size = src.length()
                if (!(dst.delete() || !dst.exists()) || !src.renameTo(dst)) {
                    val part = File(dst.parentFile, dst.name + ".part")
                    src.inputStream().use { input -> part.outputStream().use { input.copyTo(it) } }
                    if (!part.renameTo(dst)) throw java.io.IOException("rename failed: $dst")
                    src.delete()
                }
                step(size)
            }
        }
        try {
            old.listFiles()?.filter { it.name != ".nomedia" }?.forEach { move(it, File(new, it.name)) }
        } catch (e: Exception) {
            failed = e.message ?: e.toString()
        }
        runOnUiThread {
            shown.dismiss()
            // A game extracted into the old folder (the disc image) moved with it.
            val game = config["game_data"].orEmpty()
            val prefix = old.absolutePath + "/"
            if (game.startsWith(prefix)) {
                val moved = File(new, game.removePrefix(prefix))
                if (File(moved, "default.xex").isFile) config["game_data"] = moved.absolutePath
            }
            save()
            toast(failed?.let { getString(R.string.files_move_failed, it) } ?: getString(R.string.files_moved))
            then()
        }
    }.start()
}
