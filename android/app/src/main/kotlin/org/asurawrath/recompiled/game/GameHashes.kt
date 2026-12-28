package org.asurawrath.recompiled.game

import java.io.File

/**
 * The hashes of the files a disc image extraction wrote, for the game file
 * check: <Files>/cache/game_hashes.txt, as src/game/game_check.cpp
 * (GameHashStore) reads and writes it, so the game's next debug run hashes
 * none of them again.
 */
class GameHashes(gameFolder: File) {
    private val folder = gameFolder.canonicalPath.trimEnd('/')
    private val lines = sortedMapOf<String, String>()

    /** [path]: from the game folder, with '/'; [seconds]: File.lastModified() / 1000. */
    fun set(path: String, size: Long, seconds: Long, sha1: ByteArray) {
        val hex = sha1.joinToString("") { "%02x".format(it) }
        lines[path] = "$hex $size $seconds $path"
    }

    fun save(cache: File) {
        runCatching {
            cache.mkdirs()
            val file = File(cache, "game_hashes.txt")
            val temp = File(cache, "game_hashes.txt.new")
            temp.writeText(buildString {
                append("# game file hashes (src/game/game_check.h): SHA-1, size, modified (s), path\n")
                append("# folder $folder\n")
                for (line in lines.values) append(line).append('\n')
            })
            if (!temp.renameTo(file)) {
                file.delete()
                temp.renameTo(file)
            }
        }
    }
}
