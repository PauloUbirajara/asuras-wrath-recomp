package org.asurawrath.recompiled

import java.io.File
import java.io.RandomAccessFile

/**
 * What a player keeps in the Files folder they pick, as the desktop's
 * ScanBesideLauncher and AddDlcBesideLauncher (src/ui/beside_launcher.cpp,
 * launcher.cpp): the extracted game (a folder with default.xex), a save
 * (this game's Files folder or Xenia's "content", same layout) and add-on
 * packages or their zips: inside the folder, then beside it (its parent and
 * the parent's other folders, so picking A/C finds A/B too), up to 3 levels
 * down from each. What is inside the picked folder wins.
 */
object FilesScan {
    class Found(
        val game: File?,
        /** A save in a folder below (the picked one has none of its own), with its achievements. */
        val save: File?,
        val saveAchievements: File?,
        val dlc: List<File>,
    )

    private const val SAVE = "43430817/00000001/SAVEDATA.DAT"

    /** A save of this game in a Files folder (any profile), as HasSaveData. */
    fun saveIn(files: File): File? =
        files.listFiles { f -> f.isDirectory }?.map { File(it, SAVE) }?.firstOrNull { it.isFile }

    /** Folders that are never the player's: trees the game and launcher make themselves. */
    private fun skip(dir: File) = dir.name.startsWith(".") ||
        dir.name in listOf("cache", "logs", "traces", "0000000000000000", "43430817", "save_slots", "Android")

    fun scan(root: File, depth: Int = 3): Found {
        var game: File? = null
        var saves: File? = null  // the folder holding <profile>/43430817/...
        val dlc = ArrayList<File>()
        var budget = 5000  // a huge folder (Download, a whole card): stop looking
        val ownSave = saveIn(root) != null
        fun walk(dir: File, left: Int, except: File?) {
            if (game == null && File(dir, "default.xex").isFile) game = dir
            if (!ownSave && saves == null && dir != root && saveIn(dir) != null) saves = dir
            val children = dir.listFiles()?.sortedBy { it.name } ?: return
            for (child in children) {
                if (budget-- <= 0) return
                if (child.isDirectory) {
                    if (left > 0 && !skip(child) && child != except) walk(child, left - 1, except)
                } else if (isDlc(child)) {
                    dlc += child
                }
            }
        }
        if (root.isDirectory) {
            walk(root, depth, null)
            // Beside it: the parent and its other folders (not the picked one again).
            root.absoluteFile.parentFile?.takeIf { it.canRead() }?.let { walk(it, depth, root.absoluteFile) }
        }
        val save = saves?.let(::saveIn)
        // <profile>/43430817/00000001/SAVEDATA.DAT; the unlocks in <profile>/achievements.
        val achievements = save?.parentFile?.parentFile?.parentFile?.let { File(it, "achievements/43430817.toml") }
        return Found(game, save, achievements?.takeIf { it.isFile }, dlc)
    }

    /** An add-on package of this game, or a zip with one in it. */
    private fun isDlc(file: File): Boolean = runCatching {
        RandomAccessFile(file, "r").use { raf ->
            val channel = raf.channel
            val head = Dlc.head(channel)
            if (head.size >= 2 && head[0] == 'P'.code.toByte() && head[1] == 'K'.code.toByte()) {
                file.name.endsWith(".zip", ignoreCase = true) &&
                    Dlc.zipNames(channel).any { Dlc.isPackageName(it.substringAfterLast('/')) }
            } else {
                Dlc.readHeader(head, quiet)
                true
            }
        }
    }.getOrDefault(false)

    private val quiet = object : Dlc.Messages {
        override val notPackage = ""
        override val titleUpdate = ""
        override fun otherGame(title: String) = ""
        override fun notAddOn(type: String) = ""
    }
}
