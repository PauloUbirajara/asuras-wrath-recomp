package org.asurawrath.recompiled.storage

import java.io.File
import java.io.IOException
import org.asurawrath.recompiled.game.Dlc
import org.asurawrath.recompiled.game.GameProgress

/**
 * An older Files folder that Scan nearby folders found (FilesScan): what it
 * has that this one doesn't, copied in. The older folder is left as it is.
 *
 *   saves        every save slot (the one in use there is in use here when
 *                this folder had no save; else this folder's stays in use)
 *   add-ons      installed ones (0000000000000000/...), with their headers
 *   shader cache cache/mantra_shaders.mshc, when this one has none or none
 *                that fits, and the older one fits
 *   caches       the rest of cache/ this folder doesn't have yet (GPU
 *                pipelines, achievement icons); not shader dumps or traces
 *
 * The game is never copied: FilesScan's game folder is used where it is.
 */
object OldFiles {
    const val SHADER_CACHE = "cache/mantra_shaders.mshc"
    private const val TITLE = "43430817"
    private const val ROOM = 64L shl 20  // left free after a copy

    class Save(val save: File, val achievements: File?, val active: Boolean)

    class Plan(
        val from: File,
        val saves: List<Save>,
        val dlc: List<Dlc.Entry>,
        val shaders: File?,
        val caches: List<File>,
    ) {
        val empty get() = saves.isEmpty() && dlc.isEmpty() && shaders == null && caches.isEmpty()
        val bytes: Long get() = saves.sumOf { it.save.length() } + dlc.sumOf { it.bytes } +
            (shaders?.length() ?: 0L) + caches.sumOf(::size)
    }

    class Result(val saves: Int, val dlc: Int, val shaders: Boolean, val caches: Int, val errors: List<String>)

    interface Progress {
        val cancelled: Boolean
        fun done(bytes: Long, total: Long)
    }

    /** What [old] has for [files]. [fits]: whether a shader cache file suits this build and its settings. */
    fun plan(old: File, files: File, fits: (File) -> Boolean): Plan {
        // Saves: its slots, else (Xenia's "content", another profile) the one save found.
        val have = SaveSlots.list(files).mapNotNull { s ->
            s.save.takeIf(File::isFile)?.let { runCatching { it.readBytes() }.getOrNull() }
        }
        fun isNew(f: File) = runCatching { f.readBytes() }.getOrNull()?.let { b ->
            GameProgress.readSave(b) != null && have.none { it.contentEquals(b) }
        } == true
        var saves = SaveSlots.list(old).filter { it.save.isFile }
            .map { Save(it.save, it.achievements.takeIf(File::isFile), it.active) }
        if (saves.isEmpty()) {
            FilesScan.saveIn(old)?.let { save -> saves = listOf(Save(save, achievementsFor(old, save), true)) }
        }
        saves = saves.filter { isNew(it.save) }
            .distinctBy { runCatching { it.save.readBytes().contentHashCode() }.getOrDefault(0) }

        val installed = Dlc.scan(files).filter { it.state == Dlc.State.INSTALLED }.map { it.pkg.uppercase() }.toSet()
        val dlc = Dlc.scan(old).filter { it.state == Dlc.State.INSTALLED && it.pkg.uppercase() !in installed }

        val oldShaders = File(old, SHADER_CACHE)
        val shaders = oldShaders.takeIf {
            it.isFile && fits(it) && File(files, SHADER_CACHE).let { mine -> !mine.isFile || !fits(mine) }
        }

        val cacheHere = File(files, "cache")
        val caches = (File(old, "cache").listFiles() ?: emptyArray())
            .filter { f ->
                f.name != "mantra_shaders.mshc" && f.name != "shader_dumps" && !f.name.startsWith("trace") &&
                    !f.name.endsWith(".part") && !f.name.startsWith(".") && !File(cacheHere, f.name).exists()
            }
            .sortedBy { it.name }
        return Plan(old, saves, dlc, shaders, caches)
    }

    /** Copies [plan] into [files]. Each part goes on when another fails; the errors are returned. */
    fun copy(plan: Plan, files: File, progress: Progress): Result {
        val total = plan.bytes.coerceAtLeast(1L)
        var done = 0L
        val errors = ArrayList<String>()
        val buffer = ByteArray(1 shl 20)

        fun copyFile(src: File, dst: File) {
            dst.parentFile?.mkdirs()
            src.inputStream().use { input ->
                dst.outputStream().use { output ->
                    while (true) {
                        if (progress.cancelled) throw IOException("stopped")
                        val n = input.read(buffer)
                        if (n < 0) break
                        output.write(buffer, 0, n)
                        done += n
                        progress.done(done, total)
                    }
                }
            }
            dst.setLastModified(src.lastModified())
        }
        fun copyTree(src: File, dst: File) {
            if (src.isDirectory) {
                dst.mkdirs()
                src.listFiles()?.sortedBy { it.name }?.forEach { copyTree(it, File(dst, it.name)) }
            } else {
                copyFile(src, dst)
            }
        }
        // Into <name>.part beside it, then renamed: a stopped copy leaves no half add-on or cache.
        fun place(src: File, dst: File, what: String): Boolean {
            if (progress.cancelled) return false
            val bytes = size(src)
            dst.parentFile?.mkdirs()
            if ((dst.parentFile ?: files).usableSpace < bytes + ROOM) {
                errors += "$what: no room"
                return false
            }
            val part = File(dst.parentFile, dst.name + ".part")
            return try {
                part.deleteRecursively()
                copyTree(src, part)
                if (dst.exists() && !dst.deleteRecursively()) throw IOException("could not replace $dst")
                if (!part.renameTo(dst)) throw IOException("rename failed: $dst")
                true
            } catch (e: Exception) {
                part.deleteRecursively()
                errors += "$what: ${e.message ?: e}"
                false
            }
        }

        // Saves, the old folder's in-use one last so it ends up in use.
        var saves = 0
        val before = SaveSlots.list(files).firstOrNull { it.active }?.takeIf { it.save.isFile }
        for (s in plan.saves.sortedBy { it.active }) {
            if (progress.cancelled) break
            val bytes = runCatching { s.save.readBytes() }.getOrNull() ?: continue
            val achievements = s.achievements?.let { runCatching { it.readBytes() }.getOrNull() }
            val (error, _) = SaveSlots.add(files, bytes, achievements, plan.from.absolutePath)
            if (error != null) errors += "${s.save}: $error" else saves++
            done += bytes.size
            progress.done(done, total)
        }
        // This folder had a save of its own: it stays the one in use ("first": the save before any slot).
        if (before != null && saves > 0) {
            SaveSlots.use(files, before.id.ifEmpty { "first" })?.let { errors += it }
        }

        var dlc = 0
        for (d in plan.dlc) {
            val src = File(Dlc.folder(plan.from), d.pkg)
            if (!place(src, File(Dlc.folder(files), d.pkg), d.name)) continue
            val header = Dlc.header(plan.from, d.pkg)
            if (header.isFile) {
                runCatching { header.copyTo(Dlc.header(files, d.pkg), overwrite = true) }
                    .onFailure { Dlc.writeHeader(files, d.pkg, d.name) }
            } else {
                Dlc.writeHeader(files, d.pkg, d.name)
            }
            dlc++
        }

        val shaders = plan.shaders?.let { place(it, File(files, SHADER_CACHE), it.name) } == true

        var caches = 0
        val cacheHere = File(files, "cache")
        for (c in plan.caches) {
            if (place(c, File(cacheHere, c.name), "cache/${c.name}")) caches++
        }
        if (progress.cancelled) errors += "stopped"
        return Result(saves, dlc, shaders, caches, errors)
    }

    /** A save's unlocks: <profile>/achievements, else the Files folder's shared ones. */
    private fun achievementsFor(old: File, save: File): File? {
        var profile = save
        while (profile.parentFile != null && profile.parentFile != old) profile = profile.parentFile!!
        return File(profile, "achievements/$TITLE.toml").takeIf(File::isFile)
            ?: File(old, "achievements/$TITLE.toml").takeIf(File::isFile)
    }

    private fun size(f: File): Long = if (f.isDirectory) f.walkTopDown().filter(File::isFile).sumOf(File::length) else f.length()
}
