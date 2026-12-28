package org.asurawrath.recompiled.launcher.pages

import android.net.Uri
import android.provider.DocumentsContract
import android.text.format.DateFormat
import android.text.format.Formatter
import android.view.LayoutInflater
import android.view.ViewGroup
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.view.isVisible
import java.io.File
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.Achievements
import org.asurawrath.recompiled.game.GameProgress
import org.asurawrath.recompiled.storage.SaveSlots
import org.asurawrath.recompiled.storage.StorageAccess
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Section
import org.asurawrath.recompiled.launcher.LauncherActivity.Save
import org.asurawrath.recompiled.launcher.LauncherActivity.FoundSave
import org.asurawrath.recompiled.launcher.LauncherArt

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Saves -----------------------------------------------------------------

// As LauncherDialog::ScanSaves: <Files>/<profile xuid>/43430817/00000001/<save>/.
internal fun LauncherActivity.scanSaves(): List<Save> {
    val files = folders.files(config)
    val profiles = files.listFiles { f -> f.isDirectory && f.name.length == 16 && f.name.all { it.isLetterOrDigit() && it.lowercaseChar() in "0123456789abcdef" } }
        ?: return emptyList()
    return profiles.flatMap { profile ->
        val dir = File(profile, "43430817/00000001")
        (dir.listFiles(File::isDirectory) ?: emptyArray()).map { save ->
            val all = save.walkTopDown().filter(File::isFile).toList()
            Save(save.name, profile.name, save, File(profile, "43430817/Headers/00000001/${save.name}.header"),
                all.sumOf(File::length), all.maxOfOrNull(File::lastModified) ?: save.lastModified(),
                (save.listFiles(File::isFile) ?: emptyArray()).sortedBy(File::getName))
        }
    }
}

// As the desktop's Game data › Saves: the list of saves (SaveSlots), the
// one in use first, each with its story and achievements.
internal fun LauncherActivity.refreshSaves() {
    val list = findViewById<LinearLayout>(R.id.saves_list)
    list.removeAllViews()
    val files = folders.files(config)
    val slots = SaveSlots.list(files)
    if (slots.isEmpty()) {
        list.addView(body(getString(R.string.saves_none)))
        list.addView(labelled(getString(R.string.folder), files.absolutePath))
    }
    val achievements = Achievements.load(files).size
    val episodes = episodes()
    for (slot in slots) {
        val card = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        card.addView(TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_Heading)
            text = "${slot.number}. " + getString(if (slot.active) R.string.save_in_use else R.string.save_waiting)
        })
        card.addView(labelled(getString(R.string.save_from), slot.source.ifEmpty { getString(R.string.save_from_device) }))
        val modified = slot.save.takeIf(File::isFile)?.lastModified()
        card.addView(labelled(getString(R.string.save_last), modified?.let {
            DateFormat.getDateFormat(this).format(it) + " " + DateFormat.getTimeFormat(this).format(it)
        } ?: getString(R.string.saves_none_short)))
        if (modified != null) {
            card.addView(labelled(getString(R.string.save_size), Formatter.formatShortFileSize(this, slot.save.length())))
        }
        val progress = slot.save.takeIf(File::isFile)?.let(GameProgress::readSave)
        if (progress != null) {
            val (cleared, total) = episodeCount(progress, episodes)
            if (total > 0) card.addView(labelled(getString(R.string.episodes), getString(R.string.episodes_cleared, cleared, total)))
        }
        if (achievements > 0) {
            card.addView(labelled(getString(R.string.page_achievements), "${SaveSlots.countUnlocked(slot.achievements)} / $achievements"))
        }
        val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        fun button(label: Int, onClick: () -> Unit) =
            (LayoutInflater.from(this).inflate(R.layout.paper_button, buttons, false) as Button).apply {
                (layoutParams as ViewGroup.MarginLayoutParams).marginEnd = (8 * resources.displayMetrics.density).toInt()
                text = getString(label)
                setOnClickListener { onClick() }
                buttons.addView(this)
            }
        if (!slot.active) button(R.string.save_use) { useSlot(slot) }.isEnabled = !inGame
        if (progress != null) button(R.string.section_progress) {
            progressSlot = if (slot.active) "" else slot.id
            showPage(page, Section.PROGRESS)
        }
        button(R.string.save_delete) { deleteSave(slot) }.isEnabled = !(slot.active && inGame)
        card.addView(buttons)
        list.addView(card)
    }
    LauncherArt.applyFonts(list)
    refreshSaveImport()
}

/** "2. Saved game (<last saved>)" (the game's fonts have no '#' or '·'): how a slot is named in the save choosers. */
internal fun LauncherActivity.slotName(slot: SaveSlots.Slot): String {
    val saved = slot.save.takeIf(File::isFile)?.lastModified()?.let {
        DateFormat.getDateFormat(this).format(it) + " " + DateFormat.getTimeFormat(this).format(it)
    } ?: getString(R.string.saves_none_short)
    return "${slot.number}. " + getString(if (slot.active) R.string.save_in_use else R.string.save_waiting) + " ($saved)"
}

/** A dropdown of the slots in `box`; `chosen` is the slot's id, empty for the one in use. */
internal fun LauncherActivity.slotChooser(box: ViewGroup, slots: List<SaveSlots.Slot>, chosen: String, pick: (String) -> Unit) {
    val field = box.getChildAt(0) ?: newDropdown(box).also { box.addView(it) }
    val current = slots.firstOrNull { if (chosen.isEmpty()) it.active else it.id == chosen }
    showDropdown(field.findViewById(R.id.dropdown_text),
        slots.map { slot -> slotName(slot) to { pick(if (slot.active) "" else slot.id) } },
        current?.let(::slotName) ?: "")
}

internal fun LauncherActivity.useSlot(slot: SaveSlots.Slot) {
    val error = SaveSlots.use(folders.files(config), slot.id)
    toast(if (error == null) getString(R.string.save_switched) else getString(R.string.save_import_failed, error))
    refreshSaves()
}

// --- Saves › Missing your save? --------------------------------------------

internal fun LauncherActivity.refreshSaveImport() {
    findViewById<Button>(R.id.save_import).isEnabled = !inGame
    findViewById<TextView>(R.id.save_import_in_game).isVisible = inGame
    val elsewhere = findViewById<LinearLayout>(R.id.saves_elsewhere)
    elsewhere.removeAllViews()
    // The default Files folder, after picking another one, if its save isn't in the list.
    val files = folders.files(config)
    val other = SaveSlots.saveFileIn(folders.defaultFiles)
    if (files == folders.defaultFiles || !other.isFile) return
    val bytes = other.readBytes()
    if (SaveSlots.list(files).any { it.save.isFile && it.save.readBytes().contentEquals(bytes) }) return
    val card = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    card.addView(labelled(getString(R.string.save_elsewhere), other.absolutePath + "\n" +
        DateFormat.getDateFormat(this).format(other.lastModified()) + " " +
        DateFormat.getTimeFormat(this).format(other.lastModified())))
    card.addView((LayoutInflater.from(this).inflate(R.layout.paper_button, card, false) as Button).apply {
        text = getString(R.string.save_add_to_list)
        isEnabled = !inGame
        setOnClickListener {
            val toml = File(folders.defaultFiles, "B13EBABEBABEBABE/achievements/43430817.toml")
            Thread { addSave(bytes, toml.takeIf(File::isFile)?.readBytes(), folders.defaultFiles.absolutePath) }.start()
        }
    })
    elsewhere.addView(card)
    LauncherArt.applyFonts(elsewhere)
}

internal fun LauncherActivity.importSaveFrom(tree: Uri) {
    Thread {
        val found = try { findSaveInTree(tree) } catch (e: Exception) { null }
        val bytes = try {
            found?.let { contentResolver.openInputStream(it.save)?.use { s -> s.readBytes() } }
        } catch (e: Exception) {
            null
        }
        if (found == null || bytes == null) {
            runOnUiThread { toast(getString(R.string.save_import_none)) }
        } else {
            val achievements = try {
                found.achievements?.let { contentResolver.openInputStream(it)?.use { s -> s.readBytes() } }
            } catch (e: Exception) {
                null
            }
            addSave(bytes, achievements, found.path)
        }
    }.start()
}

/**
 * The newest SAVEDATA.DAT that reads as a save, up to 5 folders down the
 * picked one, and its profile's unlocks if there
 * (<profile>/achievements/43430817.toml, or one folder up).
 */
internal fun LauncherActivity.findSaveInTree(tree: Uri): FoundSave? {
    val columns = arrayOf(
        DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
        DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_LAST_MODIFIED,
        DocumentsContract.Document.COLUMN_SIZE,
    )
    var best: Uri? = null
    var bestPath = emptyList<String>()
    var bestTime = Long.MIN_VALUE
    val tomls = HashMap<List<String>, Uri>()  // folder path (names) of each achievements/43430817.toml
    var budget = 5000  // a whole drive: stop looking
    fun walk(id: String, path: List<String>, depth: Int) {
        val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id)
        contentResolver.query(children, columns, null, null, null)?.use { c ->
            while (budget-- > 0 && c.moveToNext()) {
                val child = c.getString(0) ?: continue
                val name = c.getString(1) ?: ""
                if (c.getString(2) == DocumentsContract.Document.MIME_TYPE_DIR) {
                    if (depth > 0 && !name.startsWith(".") && name !in listOf("cache", "logs", "traces", "0000000000000000")) {
                        walk(child, path + name, depth - 1)
                    }
                } else if (name == "43430817.toml" && path.lastOrNull() == "achievements") {
                    tomls[path.dropLast(1)] = DocumentsContract.buildDocumentUriUsingTree(tree, child)
                } else if (name.equals("SAVEDATA.DAT", ignoreCase = true) && c.getLong(4) < (16L shl 20)) {
                    val time = c.getLong(3)
                    val uri = DocumentsContract.buildDocumentUriUsingTree(tree, child)
                    if ((best == null || time > bestTime) &&
                        contentResolver.openInputStream(uri)?.use { GameProgress.readSave(it.readBytes()) } != null
                    ) {
                        best = uri
                        bestPath = path
                        bestTime = time
                    }
                }
            }
        }
    }
    val root = DocumentsContract.getTreeDocumentId(tree)
    walk(root, emptyList(), 5)
    val save = best ?: return null
    // <profile>/43430817/00000001/SAVEDATA.DAT/ holds the file.
    val profile = bestPath.dropLast(3)
    val achievements = tomls[profile] ?: tomls[profile.dropLast(1)]
    // "From": the folder picked.
    return FoundSave(save, achievements, StorageAccess.treePath(tree)?.absolutePath ?: root)
}

/** On a worker thread: adds `bytes` (a save) as a slot and puts it in use. */
internal fun LauncherActivity.addSave(bytes: ByteArray, achievements: ByteArray?, source: String) {
    val result = if (GameProgress.readSave(bytes) == null) {
        getString(R.string.save_import_none)
    } else {
        val (error, listed) = SaveSlots.add(folders.files(config), bytes, achievements, source)
        when {
            error != null -> getString(R.string.save_import_failed, error)
            listed -> getString(R.string.save_import_same)
            else -> getString(R.string.save_imported)
        }
    }
    runOnUiThread {
        if (isFinishing || isDestroyed) return@runOnUiThread
        toast(result)
        refreshSaves()
    }
}

internal fun LauncherActivity.deleteSave(slot: SaveSlots.Slot) {
    dialog()
        .setTitle(R.string.save_delete_title)
        .setMessage(if (slot.active) R.string.save_delete_text else R.string.save_delete_slot_text)
        .setPositiveButton(R.string.save_delete) { _, _ ->
            val ok = if (slot.active) {
                // The save itself (the game starts over); the slot stays, empty.
                val folder = slot.save.parentFile!!
                folder.deleteRecursively().also {
                    if (it) File(folder.parentFile!!.parentFile, "Headers/00000001/${folder.name}.header").delete()
                }
            } else {
                SaveSlots.delete(folders.files(config), slot.id)
            }
            toast(getString(if (ok) R.string.save_deleted else R.string.save_delete_failed))
            refreshSaves()
        }
        .setNegativeButton(R.string.cancel, null)
        .show()
}

internal fun LauncherActivity.body(text: String) = TextView(this).apply {
    setTextAppearance(R.style.Text_Paper_Body)
    this.text = text
}

/** A small label over its value (the desktop's label column, on a phone's width). */
internal fun LauncherActivity.labelled(label: String, value: String) = LinearLayout(this).apply {
    orientation = LinearLayout.VERTICAL
    setPadding(0, (6 * resources.displayMetrics.density).toInt(), 0, 0)
    addView(TextView(context).apply { setTextAppearance(R.style.Text_Paper_Label); text = label })
    addView(TextView(context).apply { setTextAppearance(R.style.Text_Paper_Path); text = value; setTextIsSelectable(true) })
}
