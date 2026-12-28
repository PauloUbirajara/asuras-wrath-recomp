package org.asurawrath.recompiled.game

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import org.asurawrath.recompiled.R

/**
 * Downloadable content (the Xbox 360 add-on packages), installed where the
 * game's content manager looks for them: <Files>/0000000000000000/43430817/
 * 00000002/<package>/ plus a content header in .../Headers/00000002/
 * <package>.header. The same layout and checks as the desktop launcher's
 * (src/ui/dlc.cpp); the package reader follows the SDK's
 * StfsContainerDevice.
 */
object Dlc {
    const val TITLE_ID = 0x43430817
    private const val MARKETPLACE = 0x00000002
    private const val TITLE_UPDATE = 0x000B0000

    class Known(val pkg: String, val name: String, val about: Int)

    /** The add-ons released for the game, in release order. */
    val known = listOf(
        Known("8A6811EC2255FE171FAF9E4372B23B1B0581E4CA43", "Episode 11.5", R.string.dlc_about_115),
        Known("E2AFB00ED67E4B55C63F8DA33C0F8783F88E29B843", "Episode 15.5", R.string.dlc_about_155),
        Known("78E95E38A274CA2033EB0517828152A3038C11C943", "Episode Pack: Part IV", R.string.dlc_about_part4),
        Known("981ED33639F0A6275BA34BDD2E3D276C16F94A6D43", "Lost Episode 1", R.string.dlc_about_lost1),
        Known("F56F8734F04D89EAB07E9003A7F48DE046DA57B743", "Lost Episode 2", R.string.dlc_about_lost2),
    )

    fun folder(files: File): File = File(files, "0000000000000000/%08X/%08X".format(TITLE_ID, MARKETPLACE))
    private fun headers(files: File): File =
        File(files, "0000000000000000/%08X/Headers/%08X".format(TITLE_ID, MARKETPLACE))
    fun header(files: File, pkg: String) = File(headers(files), "$pkg.header")

    /** Marketplace package names: 42 hex digits. */
    fun isPackageName(name: String) = name.length == 42 && name.all { it in '0'..'9' || it in 'A'..'F' || it in 'a'..'f' }

    enum class State { MISSING, PACKAGE, INSTALLED, EMPTY }

    class Entry(val pkg: String, val name: String, val about: Int, val state: State, val bytes: Long)

    /** The known add-ons, then any other package in the DLC folder. */
    fun scan(files: File): List<Entry> {
        val dir = folder(files)
        fun entry(pkg: String, name: String, about: Int): Entry {
            val f = File(dir, pkg)
            return when {
                f.isDirectory -> {
                    val all = f.walkTopDown().filter(File::isFile).toList()
                    Entry(pkg, name, about, if (all.isEmpty()) State.EMPTY else State.INSTALLED, all.sumOf(File::length))
                }
                f.isFile -> Entry(pkg, name, about, State.PACKAGE, f.length())
                else -> Entry(pkg, name, about, State.MISSING, 0)
            }
        }
        val result = known.map { entry(it.pkg, it.name, it.about) }.toMutableList()
        val others = (dir.listFiles() ?: emptyArray())
            .filter { isPackageName(it.name) && known.none { k -> k.pkg.equals(it.name, ignoreCase = true) } }
            .map { entry(it.name, headerName(files, it.name) ?: it.name, 0) }
            .sortedBy { it.name }
        return result + others
    }

    /** When content was last added (the newest header of an extracted package), or 0. */
    fun latestInstall(files: File): Long =
        (headers(files).listFiles() ?: emptyArray())
            .filter { it.name.endsWith(".header") && File(folder(files), it.name.removeSuffix(".header")).isDirectory }
            .maxOfOrNull(File::lastModified) ?: 0L

    fun remove(files: File, pkg: String): Boolean {
        val f = File(folder(files), pkg)
        val ok = if (f.isDirectory) f.deleteRecursively() else !f.exists() || f.delete()
        header(files, pkg).delete()
        return ok
    }

    // --- Package header ---------------------------------------------------------

    class PackageInfo(val displayName: String)

    class NotAPackage(message: String) : IOException(message)

    private fun be32(b: ByteArray, at: Int) =
        ((b[at].toInt() and 0xff) shl 24) or ((b[at + 1].toInt() and 0xff) shl 16) or
            ((b[at + 2].toInt() and 0xff) shl 8) or (b[at + 3].toInt() and 0xff)

    /** As ReadDlcPackageHeader: an add-on package for this game, or NotAPackage with why. */
    fun readHeader(head: ByteArray, messages: Messages): PackageInfo {
        if (head.size < HEADER_READ) throw NotAPackage(messages.notPackage)
        val magic = String(head, 0, 4, Charsets.ISO_8859_1)
        if (magic != "LIVE" && magic != "PIRS" && magic != "CON ") throw NotAPackage(messages.notPackage)
        val title = be32(head, TITLE_ID_OFFSET)
        if (title != TITLE_ID) throw NotAPackage(messages.otherGame("%08X".format(title)))
        val type = be32(head, CONTENT_TYPE_OFFSET)
        if (type != MARKETPLACE) {
            throw NotAPackage(if (type == TITLE_UPDATE) messages.titleUpdate else messages.notAddOn("%08X".format(type)))
        }
        val name = StringBuilder()
        var i = DISPLAY_NAME_OFFSET
        while (i + 1 < DISPLAY_NAME_OFFSET + 0x100) {
            val c = ((head[i].toInt() and 0xff) shl 8) or (head[i + 1].toInt() and 0xff)
            if (c == 0) break
            name.append(c.toChar())
            i += 2
        }
        return PackageInfo(name.toString())
    }

    /**
     * The file names in a zip (paths inside it), read from its central
     * directory (zip64 too) without inflating anything; empty when it can't
     * be read.
     */
    fun zipNames(channel: FileChannel): List<String> = runCatching {
        val size = channel.size()
        fun read(at: Long, n: Int): ByteBuffer {
            val b = ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN)
            var p = at
            while (b.hasRemaining()) { if (channel.read(b, p) <= 0) break; p = at + b.position() }
            b.flip()
            return b
        }
        val tailSize = minOf(size, 65557L).toInt()
        val tail = read(size - tailSize, tailSize)
        var eocd = -1
        for (i in tailSize - 22 downTo 0) if (tail.getInt(i) == 0x06054b50) { eocd = i; break }
        if (eocd < 0) return emptyList()
        var count = (tail.getShort(eocd + 10).toInt() and 0xffff).toLong()
        var cdSize = tail.getInt(eocd + 12).toLong() and 0xffffffffL
        var cdOffset = tail.getInt(eocd + 16).toLong() and 0xffffffffL
        if ((cdOffset == 0xffffffffL || count == 0xffffL) && eocd >= 20 && tail.getInt(eocd - 20) == 0x07064b50) {
            val z = read(tail.getLong(eocd - 20 + 8), 56)
            if (z.getInt(0) == 0x06064b50) {
                count = z.getLong(32); cdSize = z.getLong(40); cdOffset = z.getLong(48)
            }
        }
        if (cdSize <= 0 || cdSize > (64L shl 20) || cdOffset + cdSize > size) return emptyList()
        val cd = read(cdOffset, cdSize.toInt())
        val names = ArrayList<String>()
        var p = 0
        while (names.size < count && p + 46 <= cd.limit() && cd.getInt(p) == 0x02014b50) {
            val nameLen = cd.getShort(p + 28).toInt() and 0xffff
            val extra = cd.getShort(p + 30).toInt() and 0xffff
            val comment = cd.getShort(p + 32).toInt() and 0xffff
            if (p + 46 + nameLen > cd.limit()) break
            val bytes = ByteArray(nameLen)
            cd.position(p + 46); cd.get(bytes)
            names += String(bytes, Charsets.UTF_8)
            p += 46 + nameLen + extra + comment
        }
        names
    }.getOrDefault(emptyList())

    /**
     * The display names of the add-ons already added that these match:
     * each candidate is a package (file / folder) name and, when known, the
     * package's own display name (a renamed download).
     */
    fun alreadyAdded(files: File, candidates: List<Pair<String, String?>>): List<String> {
        val added = scan(files).filter { it.state == State.INSTALLED }
        val found = LinkedHashSet<String>()
        for ((pkg, display) in candidates) {
            added.firstOrNull { it.pkg.equals(pkg, ignoreCase = true) || (display != null && it.name == display) }
                ?.let { found += it.name }
        }
        return found.toList()
    }

    /** The texts readHeader's errors use (string resources, from the caller). */
    interface Messages {
        val notPackage: String
        val titleUpdate: String
        fun otherGame(title: String): String
        fun notAddOn(type: String): String
    }

    /** The display name kept in an installed package's header file. */
    private fun headerName(files: File, pkg: String): String? = runCatching {
        val b = header(files, pkg).readBytes()
        val name = StringBuilder()
        var i = 8
        while (i + 1 < 8 + 0x100) {
            val c = ((b[i].toInt() and 0xff) shl 8) or (b[i + 1].toInt() and 0xff)
            if (c == 0) break
            name.append(c.toChar())
            i += 2
        }
        name.toString().takeIf { it.isNotEmpty() }
    }.getOrNull()

    /**
     * The header the SDK reads for a package (XCONTENT_AGGREGATE_DATA, 0x148
     * bytes, big-endian): device 1 (HDD), content type, display name
     * (UTF-16, 128 characters), file name (42 + padding), xuid 0, title id;
     * then the license mask (all bits: a bought add-on).
     */
    fun writeHeader(files: File, pkg: String, displayName: String) {
        val b = ByteBuffer.allocate(0x148 + 4).order(ByteOrder.BIG_ENDIAN)
        b.putInt(0, 1)
        b.putInt(4, MARKETPLACE)
        displayName.take(127).forEachIndexed { i, c -> b.putChar(8 + i * 2, c) }
        pkg.toByteArray(Charsets.US_ASCII).forEachIndexed { i, c -> if (i < 42) b.put(0x108 + i, c) }
        b.putLong(0x138, 0)
        b.putInt(0x140, TITLE_ID)
        b.putInt(0x148, -1)
        val f = header(files, pkg)
        f.parentFile?.mkdirs()
        f.writeBytes(b.array())
    }

    // --- STFS ---------------------------------------------------------------------

    /** Progress and stopping, for install. */
    interface Progress {
        val cancelled: Boolean
        fun total(bytes: Long)
        fun done(bytes: Long)
    }

    class Stopped : IOException("stopped")

    private class FileEntry(val path: String, val directory: Boolean, val start: Int, val length: Long)

    /** A read-only STFS volume (as the SDK's StfsContainerDevice::ReadSTFS). */
    private class Stfs(private val channel: FileChannel, private val base: Long) {
        private val head = read(0, HEADER_READ)
        private val dataStart: Long
        private val blocksPerHashTable: Int
        private val step0: Long
        private val step1: Long
        private val readOnly: Boolean
        private val rootActive: Boolean
        private val totalBlocks: Long
        private val tableBlocks: Int
        private val tableStart: Int
        private val hashTables = HashMap<Long, ByteArray>()

        init {
            val headerSize = head.getInt(HEADER_SIZE_OFFSET).toLong() and 0xffffffffL
            dataStart = (headerSize + 0xFFF) and 0xFFF.toLong().inv()
            if (head.getInt(VOLUME_TYPE_OFFSET) != 0) throw IOException("not an STFS package")
            val d = VOLUME_OFFSET
            if ((head.get(d).toInt() and 0xff) != 0x24) throw IOException("bad STFS volume descriptor")
            val flags = head.get(d + 2).toInt()
            readOnly = flags and 1 != 0
            rootActive = flags and 2 != 0
            blocksPerHashTable = if (readOnly) 1 else 2
            step0 = L0 + blocksPerHashTable
            step1 = L1 + (L0 + 1) * blocksPerHashTable
            tableBlocks = (head.get(d + 3).toInt() and 0xff) or ((head.get(d + 4).toInt() and 0xff) shl 8)
            tableStart = int24le(head, d + 5)
            totalBlocks = head.getInt(d + 0x1C).toLong() and 0xffffffffL
        }

        private fun read(offset: Long, size: Int): ByteBuffer {
            val buffer = ByteBuffer.allocate(size).order(ByteOrder.BIG_ENDIAN)
            var at = base + offset
            while (buffer.hasRemaining()) {
                val n = channel.read(buffer, at)
                if (n <= 0) throw IOException("the package ends early")
                at += n
            }
            buffer.flip()
            return buffer
        }

        fun blockOffset(index: Long): Long {
            var levelBase = L0
            var block = index
            for (i in 0 until 3) {
                block += ((index + levelBase) / levelBase) * blocksPerHashTable
                if (index < levelBase) break
                levelBase *= L0
            }
            return dataStart + (block shl 12)
        }

        private fun hashBlockNumber(index: Long, level: Int): Long {
            if (level == 0) {
                if (index < L0) return 0
                var block = (index / L0) * step0
                block += ((index / L1) + 1) * blocksPerHashTable
                return if (index < L1) block else block + blocksPerHashTable
            }
            if (level == 1) {
                if (index < L1) return step0
                return (index / L1) * step1 + blocksPerHashTable
            }
            return step1
        }

        private fun hashBlockOffset(index: Long, level: Int) = dataStart + (hashBlockNumber(index, level) shl 12)

        private fun activeIndex(table: ByteArray, record: Long): Boolean =
            (table[(record * 0x18 + 0x14).toInt()].toInt() and 0x40) != 0

        /** The next block of `index`'s chain (its level-0 hash entry). */
        fun nextBlock(index: Long): Int {
            var secondary = if (rootActive) BLOCK.toLong() else 0L
            val lv0 = hashBlockOffset(index, 0)
            val t0 = hashTables[lv0] ?: run {
                if (readOnly) {
                    secondary = 0
                } else if (totalBlocks > L0) {
                    val lv1 = hashBlockOffset(index, 1)
                    val t1 = hashTables[lv1] ?: run {
                        if (totalBlocks > L1) {
                            val lv2 = hashBlockOffset(index, 2)
                            val t2 = hashTables[lv2] ?: read(lv2 + secondary, BLOCK).array().also { hashTables[lv2] = it }
                            secondary = if (activeIndex(t2, (index / L1) % L0)) BLOCK.toLong() else 0L
                        }
                        read(lv1 + secondary, BLOCK).array().also { hashTables[lv1] = it }
                    }
                    secondary = if (activeIndex(t1, (index / L0) % L0)) BLOCK.toLong() else 0L
                }
                read(lv0 + secondary, BLOCK).array().also { hashTables[lv0] = it }
            }
            val at = ((index % L0) * 0x18 + 0x15).toInt()
            return ((t0[at].toInt() and 0xff) shl 16) or ((t0[at + 1].toInt() and 0xff) shl 8) or
                (t0[at + 2].toInt() and 0xff)
        }

        /** Every entry of the file table, paths with '/'. */
        fun entries(): List<FileEntry> {
            val all = ArrayList<FileEntry>()
            var block = tableStart
            for (n in 0 until tableBlocks) {
                val dir = read(blockOffset(block.toLong()), BLOCK)
                for (m in 0 until BLOCK / 0x40) {
                    val p = m * 0x40
                    if (dir.get(p).toInt() == 0) break
                    val flags = dir.get(p + 0x28).toInt() and 0xff
                    val nameLength = flags and 0x3F
                    val name = String(dir.array(), p, minOf(nameLength, 40), Charsets.ISO_8859_1)
                    val parentIndex = dir.getShort(p + 0x32).toInt() and 0xffff
                    val parent = if (parentIndex == 0xFFFF) "" else all.getOrNull(parentIndex)?.path?.plus("/")
                        ?: throw IOException("bad STFS file table")
                    // Names stay inside the folder.
                    if (name.isEmpty() || name == "." || name == ".." || name.contains('/') || name.contains('\\')) {
                        throw IOException("bad STFS entry name")
                    }
                    all += FileEntry(parent + name, flags and 0x80 != 0, int24le(dir, p + 0x2F),
                        dir.getInt(p + 0x34).toLong() and 0xffffffffL)
                }
                block = nextBlock(block.toLong())
                if (block == END_OF_CHAIN) break
            }
            return all
        }

        /** Copies a file's blocks to `out`, reading runs of consecutive blocks at once. */
        fun copy(e: FileEntry, out: FileChannel, buffer: ByteBuffer, progress: Progress, doneBefore: Long): Long {
            var remaining = e.length
            var block = e.start
            var done = doneBefore
            var runStart = -1L
            var runLength = 0
            fun flush() {
                if (runLength == 0) return
                buffer.clear()
                buffer.limit(runLength)
                var at = base + runStart
                while (buffer.hasRemaining()) {
                    val n = channel.read(buffer, at)
                    if (n <= 0) throw IOException("the package ends early (${e.path})")
                    at += n
                }
                buffer.flip()
                while (buffer.hasRemaining()) out.write(buffer)
                done += runLength
                progress.done(done)
                runLength = 0
            }
            while (remaining > 0 && block != END_OF_CHAIN) {
                if (progress.cancelled) throw Stopped()
                val size = minOf(BLOCK.toLong(), remaining).toInt()
                val offset = blockOffset(block.toLong())
                if (runLength > 0 && (offset != runStart + runLength || runLength + size > buffer.capacity())) flush()
                if (runLength == 0) runStart = offset
                runLength += size
                remaining -= size
                if (remaining > 0) block = nextBlock(block.toLong())
            }
            flush()
            if (remaining > 0) throw IOException("the package's block chain ends early (${e.path})")
            return done
        }
    }

    private fun int24le(b: ByteBuffer, at: Int) =
        (b.get(at).toInt() and 0xff) or ((b.get(at + 1).toInt() and 0xff) shl 8) or ((b.get(at + 2).toInt() and 0xff) shl 16)

    /** The first bytes of a package, for readHeader. */
    fun head(channel: FileChannel, base: Long = 0): ByteArray {
        val size = minOf(HEADER_READ.toLong(), channel.size() - base).toInt().coerceAtLeast(0)
        val buffer = ByteBuffer.allocate(size)
        var at = base
        while (buffer.hasRemaining()) {
            val n = channel.read(buffer, at)
            if (n <= 0) break
            at += n
        }
        return buffer.array().copyOf(buffer.position())
    }

    /**
     * Installs one package read from `channel`: extracts it into the DLC
     * folder under `pkg` (through <pkg>.partial, so a stopped install leaves
     * nothing half there), then writes its content header.
     */
    fun install(files: File, pkg: String, channel: FileChannel, info: PackageInfo, progress: Progress) {
        val dir = folder(files)
        dir.mkdirs()
        val partial = File(dir, "$pkg.partial")
        partial.deleteRecursively()
        val stfs = Stfs(channel, 0)
        val entries = stfs.entries()
        progress.total(entries.filter { !it.directory }.sumOf { it.length })
        val buffer = ByteBuffer.allocateDirect(CHUNK)
        var done = 0L
        try {
            for (e in entries) {
                val dest = File(partial, e.path)
                if (e.directory) {
                    dest.mkdirs()
                    continue
                }
                dest.parentFile?.mkdirs()
                FileOutputStream(dest).use { out -> done = stfs.copy(e, out.channel, buffer, progress, done) }
            }
        } catch (e: Exception) {
            partial.deleteRecursively()
            throw e
        }
        val target = File(dir, pkg)
        if (target.isDirectory) target.deleteRecursively() else target.delete()
        if (!partial.renameTo(target)) {
            partial.deleteRecursively()
            throw IOException("can't rename ${partial.name}")
        }
        writeHeader(files, pkg, info.displayName)
    }

    private const val HEADER_READ = 0x971A
    private const val HEADER_SIZE_OFFSET = 0x340
    private const val CONTENT_TYPE_OFFSET = 0x344
    private const val TITLE_ID_OFFSET = 0x360
    private const val VOLUME_OFFSET = 0x379
    private const val VOLUME_TYPE_OFFSET = 0x3A9
    private const val DISPLAY_NAME_OFFSET = 0x411
    private const val BLOCK = 0x1000
    private const val L0 = 170L
    private const val L1 = 28900L
    private const val END_OF_CHAIN = 0xFFFFFF
    private const val CHUNK = 8 shl 20
}
