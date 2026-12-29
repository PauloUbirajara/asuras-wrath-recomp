package org.asurawrath.recompiled.storage

import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import org.asurawrath.recompiled.game.Achievements

/**
 * Game data › Saves: a list of saves (slots), one of them in use. A port of
 * src/ui/save_slots.cpp (the desktop's); keep the two in step. The layout:
 *
 *   <Files>/B13EBABEBABEBABE/                  the slot in use (the game's)
 *   <Files>/save_slots/active                  the id of the slot in use
 *   <Files>/save_slots/<id>/slot.txt           source=..., added=...
 *   <Files>/save_slots/<id>/B13EBABEBABEBABE/  a slot not in use
 *
 * Before the first slot is added there is no save_slots: the profile's
 * folder is the one save. Switching renames folders; only an added save is
 * copied.
 */
object SaveSlots {
    private const val PROFILE = "B13EBABEBABEBABE"
    private const val TITLE = "43430817"
    private const val SLOTS = "save_slots"
    private const val FIRST = "first"

    class Slot(
        val id: String,          // folder in save_slots; empty: the save before any slot
        val source: String,      // where it was added from; empty for the first one
        val added: String,       // "yyyy-MM-dd HH:mm:ss"; empty for the first one
        val active: Boolean,
        val save: File,          // its SAVEDATA.DAT (missing: no save yet)
        val achievements: File,  // its unlocks (.toml)
        val number: Int = 1,     // #1, #2...: in the order added (stays when switching)
    )

    fun saveFileIn(root: File) = File(root, "$PROFILE/$TITLE/00000001/SAVEDATA.DAT/SAVEDATA.DAT")
    private fun achievementsIn(root: File) = File(root, "$PROFILE/achievements/$TITLE.toml")
    private fun shared(files: File) = File(files, "achievements/$TITLE.toml")

    private fun activeId(files: File) =
        File(files, "$SLOTS/active").takeIf(File::isFile)?.readText()?.trim().orEmpty()

    /** The first slot: the save that was there, with the SDK's shared unlocks moved in (as the game does at start). */
    private fun ensure(files: File) {
        if (activeId(files).isNotEmpty()) return
        val own = achievementsIn(files)
        if (!own.exists() && shared(files).isFile) {
            own.parentFile?.mkdirs()
            shared(files).renameTo(own)
        }
        File(files, "$SLOTS/$FIRST").mkdirs()
        File(files, "$SLOTS/$FIRST/slot.txt").writeText("added=\n")
        File(files, "$SLOTS/active").writeText(FIRST)
    }

    /** The slot in use first, then the others, newest added first. */
    fun list(files: File): List<Slot> {
        val active = activeId(files)
        if (active.isEmpty()) {
            val save = saveFileIn(files)
            if (!save.exists()) return emptyList()
            val toml = achievementsIn(files).takeIf(File::exists) ?: shared(files)
            return listOf(Slot("", "", "", true, save, toml))
        }
        val dirs = File(files, SLOTS).listFiles(File::isDirectory) ?: emptyArray()
        return dirs.map { dir ->
            val props = File(dir, "slot.txt").takeIf(File::isFile)?.readLines().orEmpty()
            fun prop(key: String) = props.firstOrNull { it.startsWith("$key=") }?.substringAfter('=').orEmpty()
            val inUse = dir.name == active
            val root = if (inUse) files else dir
            Slot(dir.name, prop("source"), prop("added"), inUse, saveFileIn(root), achievementsIn(root))
        }.sortedWith(compareBy<Slot> { it.added }.thenBy { it.id })  // numbered in the order added
            .mapIndexed { i, s -> Slot(s.id, s.source, s.added, s.active, s.save, s.achievements, i + 1) }
            .sortedByDescending { it.active }  // in use first (stable)
    }

    /** Puts slot `id` in use (the one in use goes back to its slot). Null on success, else the error. */
    fun use(files: File, id: String): String? {
        ensure(files)
        val active = activeId(files)
        if (id == active) return null
        val slot = File(files, "$SLOTS/$id")
        if (id.isEmpty() || !slot.isDirectory) return "missing: $id"
        val inUse = File(files, PROFILE)
        val parked = File(files, "$SLOTS/$active/$PROFILE")
        if (inUse.exists()) {
            if (parked.exists()) return "exists: $parked"
            File(files, "$SLOTS/$active").mkdirs()
            if (!inUse.renameTo(parked)) return "move failed: $inUse"
        }
        val incoming = File(slot, PROFILE)
        if (incoming.exists() && !incoming.renameTo(inUse)) {
            parked.renameTo(inUse)  // back as it was
            return "move failed: $incoming"
        }
        File(files, "$SLOTS/active").writeText(id)
        return null
    }

    /**
     * Adds `save` (checked to be one) with its unlocks, if found, as a new slot
     * and puts it in use; one already in the list is put in use instead.
     * Returns (error or null, already listed).
     */
    fun add(files: File, save: ByteArray, achievements: ByteArray?, source: String): Pair<String?, Boolean> {
        ensure(files)
        list(files).firstOrNull { it.save.isFile && it.save.readBytes().contentEquals(save) }?.let {
            return use(files, it.id) to true
        }
        val stamp = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
        var id = stamp
        var n = 2
        while (File(files, "$SLOTS/$id").exists()) id = "$stamp-${n++}"
        val slot = File(files, "$SLOTS/$id")
        return try {
            // The header (the save's dashboard name) isn't taken: one from
            // another profile would point the game elsewhere.
            saveFileIn(slot).parentFile!!.mkdirs()
            saveFileIn(slot).writeBytes(save)
            if (achievements != null) {
                achievementsIn(slot).parentFile!!.mkdirs()
                achievementsIn(slot).writeBytes(achievements)
            }
            val added = SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date())
            File(slot, "slot.txt").writeText("source=$source\nadded=$added\n")
            use(files, id) to false
        } catch (e: Exception) {
            slot.deleteRecursively()
            (e.message ?: e.toString()) to false
        }
    }

    /** Deletes a slot that isn't in use. */
    fun delete(files: File, id: String): Boolean =
        id.isNotEmpty() && id != activeId(files) && File(files, "$SLOTS/$id").deleteRecursively()

    /** Unlocked achievements in a profile's .toml. */
    fun countUnlocked(toml: File): Int = Achievements.shownFile(toml).let { f ->
        if (f.isFile) f.readLines().count { it.startsWith("[unlocked.") } else 0
    }
}
