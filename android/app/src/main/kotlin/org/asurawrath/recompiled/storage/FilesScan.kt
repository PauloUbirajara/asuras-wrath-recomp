package org.asurawrath.recompiled.storage

import android.os.Environment
import java.io.File
import java.io.RandomAccessFile
import org.asurawrath.recompiled.game.Dlc

/**
 * What a player keeps in the Files folder they pick, as the desktop's
 * ScanBesideLauncher and AddDlcBesideLauncher (src/ui/beside_launcher.cpp,
 * launcher.cpp): the extracted game (a folder with default.xex), a save
 * (this game's Files folder or Xenia's "content", same layout: an older
 * Files folder, whose saves, installed add-ons and caches OldFiles copies) and add-on
 * packages or their zips: inside the folder, then beside it (its parent and
 * the parent's other folders, so picking A/C finds A/B too), up to 3 levels
 * down from each. Inside the picked folder first, and it wins; beside it only
 * for what is still missing. Nothing beside a
 * folder at the top of a storage volume (its parent is the whole of
 * internal storage or an SD card).
 */
object FilesScan {
    class Found(
        val game: File?,
        /** An older Files folder (or Xenia's "content"): its saves, installed add-ons and caches (OldFiles). */
        val oldFiles: File?,
        val dlc: List<File>,
    )

    private const val SAVE = "43430817/00000001/SAVEDATA.DAT"

    /**
     * A save of this game in a Files folder (any profile), as HasSaveData:
     * <profile>/43430817/00000001/SAVEDATA.DAT/SAVEDATA.DAT (the save is a
     * content folder of its own), or that folder's name as a plain file.
     */
    fun saveIn(files: File): File? =
        files.listFiles { f -> f.isDirectory }?.map { File(it, SAVE) }?.firstNotNullOfOrNull { dat ->
            File(dat, "SAVEDATA.DAT").takeIf { it.isFile } ?: dat.takeIf { it.isFile }
        }

    /** Something of this game's in a Files folder: a save, save slots, an installed add-on or the shader cache. */
    fun hasFiles(files: File): Boolean = saveIn(files) != null ||
        File(files, "save_slots/active").isFile ||
        Dlc.scan(files).any { it.state == Dlc.State.INSTALLED } ||
        File(files, OldFiles.SHADER_CACHE).isFile

    /** Folders that are never the player's: trees the game and launcher make themselves. */
    private fun skip(dir: File) = dir.name.startsWith(".") ||
        dir.name in listOf("cache", "logs", "traces", "0000000000000000", "43430817", "save_slots", "Android")

    /** The top of a storage volume (/storage/emulated/0, /sdcard, an SD card's /storage/1A2B-3C4D) or above it. */
    fun isVolumeRoot(dir: File): Boolean {
        val path = runCatching { dir.canonicalPath }.getOrDefault(dir.absolutePath).trimEnd('/')
        val external = runCatching { Environment.getExternalStorageDirectory().canonicalPath }.getOrNull()
        return path.isEmpty() || path == external ||
            Regex("/storage(/[^/]+)?|/storage/emulated/\\d+|/sdcard|/mnt(/[^/]+)*|/data(/media(/\\d+)?)?").matches(path)
    }

    /** Whether scan() would look beside [root] (its parent isn't a storage volume's top). */
    fun looksBeside(root: File): Boolean = root.absoluteFile.parentFile?.let { !isVolumeRoot(it) } ?: false

    /**
     * Inside [root] first; then beside it, only while the game (unless
     * [haveGame]) or a save is still missing. [looking] gets each folder
     * searched from (root, then its parent). Stops as soon as [cancelled].
     */
    fun scan(
        root: File, haveGame: Boolean = false, depth: Int = 3,
        cancelled: () -> Boolean = { false }, looking: (File) -> Unit = {},
    ): Found {
        var game: File? = null
        var oldFiles: File? = null
        val dlc = ArrayList<File>()
        var budget = 0  // per folder searched from: a huge folder (Download, a whole card) stops it
        val here = runCatching { root.canonicalFile }.getOrDefault(root.absoluteFile)
        fun walk(dir: File, left: Int, except: File?) {
            if (game == null && File(dir, "default.xex").isFile) game = dir
            if (oldFiles == null && dir != root && hasFiles(dir) &&
                runCatching { dir.canonicalFile }.getOrDefault(dir.absoluteFile) != here
            ) {
                oldFiles = dir
            }
            val children = dir.listFiles()?.sortedBy { it.name } ?: return
            for (child in children) {
                if (budget-- <= 0 || cancelled()) return
                if (child.isDirectory) {
                    if (left > 0 && !skip(child) && child != except) walk(child, left - 1, except)
                } else if (isDlc(child)) {
                    dlc += child
                }
            }
        }
        if (root.isDirectory) {
            looking(root)
            budget = 5000
            walk(root, depth, null)
            // Beside it: the parent and its other folders (not the picked one again).
            val missing = (game == null && !haveGame) || oldFiles == null
            if (missing && !cancelled() && looksBeside(root)) {
                root.absoluteFile.parentFile?.takeIf { it.canRead() }?.let {
                    looking(it)
                    budget = 5000
                    walk(it, depth, root.absoluteFile)
                }
            }
        }
        return Found(game, oldFiles, dlc)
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
