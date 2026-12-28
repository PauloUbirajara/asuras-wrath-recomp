package org.asurawrath.recompiled.game

import java.io.File

/**
 * The Achievements page's list, as the desktop's LoadAchievements: names
 * and icons from the app's cache, listDir (achievements.tsv, <id>.png,
 * written by the game at start from default.xex, in the game's language),
 * unlocks from the profile's <Files>/<xuid>/achievements/43430817.toml
 * (game_assets.h ProfileAchievementFile: deleting the profile resets them).
 */
object Achievements {
    class Achievement(
        val id: Int, val gamerscore: Int, val name: String,
        val description: String, val lockedDescription: String, val icon: File,
    ) {
        var unlockedFiletime = 0L  // 0 = locked, 1 = unlocked at an unknown time
        val unlocked get() = unlockedFiletime != 0L
        /** Unlock time in ms since 1970, or null. */
        val unlockedMillis get() = if (unlockedFiletime > 1) unlockedFiletime / 10_000 - 11_644_473_600_000L else null
    }

    /**
     * Where the game writes the list and icons: the app's own cache
     * (game_assets.cpp AchievementCacheDir, SDL_GetAndroidCachePath), not
     * the Files folder. Set by the launcher at start.
     */
    lateinit var listDir: File

    /** One from before (<Files>/cache/achievements): moved to listDir once. */
    private fun adoptOld(files: File) {
        if (File(listDir, "achievements.tsv").isFile) return
        val old = File(files, "cache/achievements")
        if (!File(old, "achievements.tsv").isFile) return
        try {
            listDir.mkdirs()
            old.listFiles()?.forEach { it.copyTo(File(listDir, it.name), overwrite = true) }
            old.deleteRecursively()
        } catch (e: Exception) {
        }
    }

    /** Each profile's unlock file, else the SDK's shared one (a game not started since the move). */
    private fun unlockFiles(files: File): List<File> {
        val profiles = files.listFiles { f -> f.isDirectory && f.name.length == 16 && f.name.all { it in "0123456789abcdefABCDEF" } }
            ?: emptyArray()
        val found = profiles.map { File(it, "achievements/43430817.toml") }.filter { it.isFile }
        if (found.isNotEmpty()) return found
        return listOf(File(files, "achievements/43430817.toml")).filter { it.isFile }
    }

    /**
     * The launcher's own record next to the SDK's file (game_assets.h
     * LauncherAchievementFile, <title id>.launcher.toml): what the page
     * shows when the game has written it, else the SDK's.
     */
    fun launcherFile(toml: File) = File(toml.parentFile, toml.nameWithoutExtension + ".launcher.toml")
    fun shownFile(toml: File) = launcherFile(toml).takeIf { it.isFile } ?: toml

    /**
     * Reset achievements (as the desktop's): the launcher's record emptied,
     * not removed (the game would copy the SDK's back). The game's own,
     * the save and its progress stay. Null when done, else the file that failed.
     */
    fun reset(files: File, unlocks: File? = null): String? {
        var failed: String? = null
        for (toml in unlocks?.let { listOf(it) } ?: unlockFiles(files)) {
            val own = launcherFile(toml)
            try {
                own.parentFile?.mkdirs()
                val tmp = File(own.path + ".tmp")
                tmp.writeText("# Achievement unlocks as the launcher shows them (Reset achievements\n" +
                    "# clears this file; the game's own are in the .toml next to it)\n\n")
                if (!tmp.renameTo(own)) throw java.io.IOException("rename")
            } catch (e: Exception) {
                failed = own.path
            }
        }
        return failed
    }

    /** The language the list is in (XLanguage), 0 if there is none yet. */
    fun cachedLanguage(files: File): Int {
        adoptOld(files)
        val dir = listDir
        if (!File(dir, "achievements.tsv").isFile) return 0
        return try { File(dir, "language").readText().trim().toInt() } catch (e: Exception) { 0 }
    }

    /** The list, with the unlocks of `unlocks` (a save slot's file) or else the profile's. */
    fun load(files: File, unlocks: File? = null): List<Achievement> {
        adoptOld(files)
        val dir = listDir
        val lines = try { File(dir, "achievements.tsv").readLines() } catch (e: Exception) { return emptyList() }
        if (lines.isEmpty()) return emptyList()
        val header = lines[0].split('\t')
        fun col(name: String) = header.indexOf(name)
        val cId = col("id"); val cGs = col("gamerscore"); val cName = col("name")
        val cDesc = col("description"); val cLocked = col("locked_description")
        val list = lines.drop(1).mapNotNull { line ->
            val f = line.split('\t')
            fun get(c: Int) = if (c >= 0 && c < f.size) f[c] else ""
            val id = get(cId).toIntOrNull() ?: 0
            if (id == 0) return@mapNotNull null
            val description = get(cDesc)
            // The XDBF's locked texts are "<String Placeholder>" for most entries.
            val locked = get(cLocked).takeUnless { it.isEmpty() || it.startsWith("<") } ?: description
            Achievement(id, get(cGs).toIntOrNull() ?: 0, get(cName), description, locked, File(dir, "$id.png"))
        }
        // [unlocked.<id>] / filetime = <FILETIME>, from each profile's file
        // (one in practice; with several, an achievement any unlocked, earliest).
        for (file in (unlocks?.let { listOf(it).filter(File::isFile) } ?: unlockFiles(files)).map(::shownFile)) {
            var current: Achievement? = null
            try {
                file.forEachLine { raw ->
                    val line = raw.trim()
                    val unlocked = Regex("""^\[unlocked\.(\d+)]""").find(line)
                    if (unlocked != null) {
                        val id = unlocked.groupValues[1].toInt()
                        current = list.firstOrNull { it.id == id }?.also { if (it.unlockedFiletime == 0L) it.unlockedFiletime = 1 }
                    } else {
                        Regex("""^filetime\s*=\s*(\d+)""").find(line)?.let { m ->
                            val time = m.groupValues[1].toLongOrNull() ?: 0L
                            current?.let { a ->
                                if (time > 1 && (a.unlockedFiletime <= 1 || time < a.unlockedFiletime)) a.unlockedFiletime = time
                            }
                        }
                    }
                }
            } catch (e: Exception) {
            }
        }
        // Most recent unlocks first (unknown dates after them), then the
        // locked ones in the game's order.
        return list.sortedByDescending { it.unlockedFiletime }
    }
}
