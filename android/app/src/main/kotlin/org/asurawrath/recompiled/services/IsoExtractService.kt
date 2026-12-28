package org.asurawrath.recompiled.services

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.StatFs
import android.util.Log
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import java.security.MessageDigest
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.GameHashes
import org.asurawrath.recompiled.storage.AppFolders

/**
 * The game disc image (.iso) extracted on the phone, as the desktop
 * launcher does with a dropped .iso (src/ui/launcher.cpp IsoExtract, the
 * SDK's DiscImageDevice): the image's XDVDFS game partition copied into a
 * folder, read straight from the picked document (no storage permission).
 *
 * A foreground service, so it keeps going with the launcher in the
 * background or the screen off. default.xex is written last: a folder with
 * it is a complete extraction.
 */
class IsoExtractService : JobService<IsoExtractService.Status>() {

    data class Status(
        override val state: JobState = JobState.IDLE,
        val doneBytes: Long = 0,
        val totalBytes: Long = 0,
        val line: String = "",
        val out: String = "",
    ) : JobStatus

    @Volatile private var cancel = false
    private var worker: Thread? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> cancel = true
            ACTION_START -> if (worker == null) {
                start(
                    Uri.parse(intent.getStringExtra(EXTRA_ISO)!!), File(intent.getStringExtra(EXTRA_OUT)!!),
                    intent.getStringExtra(EXTRA_CACHE)?.let(::File),
                )
            }
        }
        return START_NOT_STICKY
    }

    private fun start(iso: Uri, out: File, cache: File?) {
        cancel = false
        publish(Status(JobState.RUNNING, line = getString(R.string.iso_reading), out = out.absolutePath))
        goForeground()
        worker = Thread({
            val final = try {
                extract(iso, out, cache)
            } catch (e: Exception) {
                Log.e(AppFolders.TAG, "iso extract", e)
                status.copy(state = JobState.FAILED, line = e.message ?: e.toString())
            }
            main.post { finish(final) }
        }, "iso-extract").apply { start() }
    }

    // --- XDVDFS ----------------------------------------------------------------

    private class Entry(val path: String, val sector: Long, val size: Long, val directory: Boolean)

    private fun extract(iso: Uri, out: File, cache: File?): Status {
        val fd = contentResolver.openFileDescriptor(iso, "r")
            ?: return status.copy(state = JobState.FAILED, line = getString(R.string.iso_not_disc))
        fd.use {
            // Positional reads: a local file's descriptor (the storage
            // providers hand one out), not a pipe.
            FileInputStream(fd.fileDescriptor).channel.use { channel ->
                val hashes = GameHashes(out)
                try {
                    return extract(channel, out, hashes)
                } finally {
                    cache?.let(hashes::save)  // what was written, also when stopped
                }
            }
        }
    }

    private fun read(channel: FileChannel, offset: Long, size: Int): ByteBuffer {
        val buffer = ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN)
        var at = offset
        while (buffer.hasRemaining()) {
            val n = channel.read(buffer, at)
            if (n <= 0) throw IOException("the image ends early")
            at += n
        }
        buffer.flip()
        return buffer
    }

    private fun extract(channel: FileChannel, out: File, hashes: GameHashes): Status {
        // Sector 32 of the game partition holds the volume descriptor; the
        // partition starts at one of these offsets (XISO, XGD1, XGD2, XGD3).
        val size = channel.size()
        val gameOffset = longArrayOf(0L, 0xFB20L, 0x20600L, 0x2080000L, 0xFD90000L, 0x18300000L).firstOrNull { o ->
            o + 33 * SECTOR <= size &&
                String(read(channel, o + 32 * SECTOR, 20).array(), Charsets.US_ASCII) == MAGIC
        } ?: return status.copy(state = JobState.FAILED, line = getString(R.string.iso_not_disc))
        val volume = read(channel, gameOffset + 32 * SECTOR, 28)
        val rootSector = volume.getInt(20).toLong() and 0xffffffffL
        val rootSize = volume.getInt(24).toLong() and 0xffffffffL
        if (rootSize < 13 || rootSize > (32 shl 20)) {
            return status.copy(state = JobState.FAILED, line = getString(R.string.iso_not_disc))
        }

        val entries = ArrayList<Entry>()
        readDirectory(channel, gameOffset, rootSector, rootSize, "", entries, 0)
        val total = entries.filter { !it.directory }.sumOf { it.size }
        if (entries.none { it.path.equals("default.xex", ignoreCase = true) }) {
            return status.copy(state = JobState.FAILED, line = getString(R.string.iso_not_game))
        }
        out.mkdirs()
        // Files already there are overwritten, so only the difference counts.
        val free = StatFs(out.absolutePath).availableBytes + existingBytes(out, entries)
        if (free < total) {
            return status.copy(
                state = JobState.FAILED,
                line = getString(R.string.iso_no_space, total.toGiB(), free.toGiB()),
            )
        }
        // A previous complete extraction's default.xex goes first: until the
        // end this folder is not a game.
        entries.firstOrNull { it.path.equals("default.xex", ignoreCase = true) }?.let { File(out, it.path).delete() }

        var done = 0L
        publish(status.copy(totalBytes = total))
        val ordered = entries.sortedBy { it.path.equals("default.xex", ignoreCase = true) }
        val buffer = ByteBuffer.allocateDirect(CHUNK)
        for (e in ordered) {
            if (cancel) return status.copy(state = JobState.STOPPED)
            val dest = File(out, e.path)
            if (e.directory) {
                dest.mkdirs()
                continue
            }
            dest.parentFile?.mkdirs()
            publish(status.copy(doneBytes = done, line = e.path))
            val sha = MessageDigest.getInstance("SHA-1")
            FileOutputStream(dest).use { stream ->
                val target = stream.channel
                var at = gameOffset + e.sector * SECTOR
                var left = e.size
                while (left > 0) {
                    if (cancel) {
                        stream.close()
                        dest.delete()
                        return status.copy(state = JobState.STOPPED)
                    }
                    buffer.clear()
                    buffer.limit(minOf(CHUNK.toLong(), left).toInt())
                    while (buffer.hasRemaining()) {
                        val n = channel.read(buffer, at + buffer.position())
                        if (n <= 0) throw IOException("the image ends early (${e.path})")
                    }
                    buffer.flip()
                    val n = buffer.remaining()
                    sha.update(buffer.duplicate())
                    while (buffer.hasRemaining()) target.write(buffer)
                    at += n
                    left -= n
                    done += n
                    publishProgress(done)
                }
            }
            hashes.set(e.path, e.size, dest.lastModified() / 1000, sha.digest())
        }
        return status.copy(state = JobState.DONE, doneBytes = total, line = "")
    }

    /** A directory: a binary tree of entries at 4-byte steps (left, right, sector, size, attributes, name). */
    private fun readDirectory(
        channel: FileChannel, gameOffset: Long, sector: Long, size: Long, prefix: String,
        out: MutableList<Entry>, depth: Int,
    ) {
        if (size == 0L || depth > 32) return
        val table = read(channel, gameOffset + sector * SECTOR, size.toInt())
        val seen = HashSet<Int>()
        fun node(ordinal: Int) {
            val p = ordinal * 4
            if (p + 14 > size || !seen.add(ordinal)) return
            val left = table.getShort(p).toInt() and 0xffff
            val right = table.getShort(p + 2).toInt() and 0xffff
            if (left == 0xffff && right == 0xffff) return  // padding
            val entrySector = table.getInt(p + 4).toLong() and 0xffffffffL
            val entrySize = table.getInt(p + 8).toLong() and 0xffffffffL
            val attributes = table.get(p + 12).toInt() and 0xff
            val nameLength = table.get(p + 13).toInt() and 0xff
            if (p + 14 + nameLength > size) return
            val name = String(table.array(), p + 14, nameLength, Charsets.ISO_8859_1)
            if (left != 0) node(left)
            // Names stay inside the folder.
            if (name.isNotEmpty() && name != "." && name != ".." && !name.contains('/') && !name.contains('\\')) {
                val path = prefix + name
                val directory = attributes and ATTRIBUTE_DIRECTORY != 0
                out += Entry(path, entrySector, entrySize, directory)
                if (directory) readDirectory(channel, gameOffset, entrySector, entrySize, "$path/", out, depth + 1)
            }
            if (right != 0) node(right)
        }
        node(0)
    }

    private fun existingBytes(out: File, entries: List<Entry>): Long =
        entries.filter { !it.directory }.sumOf { File(out, it.path).takeIf(File::isFile)?.length() ?: 0L }

    private fun Long.toGiB() = String.format("%.1f GB", this / (1024.0 * 1024.0 * 1024.0))

    // --- Status and notification -------------------------------------------------

    private var lastProgress = 0L

    private fun publishProgress(done: Long) {
        val now = System.currentTimeMillis()
        if (now - lastProgress < 250) return
        lastProgress = now
        publish(status.copy(doneBytes = done))
    }

    override val board get() = shared
    override val channel = CHANNEL
    override val channelName = R.string.iso_channel
    override val title = R.string.iso_title
    override val stopLabel = R.string.iso_stop
    override val notificationId = 11
    override val wakeTag = "iso"
    override val wakeHours = 2L
    override fun requestStop() {
        cancel = true
    }
    override val busy get() = worker != null
    override fun text(s: Status) = statusText(this, s)
    override fun progress(s: Status) = byteProgress(s.doneBytes, s.totalBytes)
    override fun ended() {
        worker = null
    }

    override fun onDestroy() {
        cancel = true
        super.onDestroy()
    }

    companion object {
        private const val ACTION_START = "start"
        private const val ACTION_STOP = "stop"
        private const val EXTRA_ISO = "iso"
        private const val EXTRA_OUT = "out"
        private const val EXTRA_CACHE = "cache"
        private const val CHANNEL = "iso"
        private const val SECTOR = 2048L
        private const val CHUNK = 4 shl 20
        private const val MAGIC = "MICROSOFT*XBOX*MEDIA"
        private const val ATTRIBUTE_DIRECTORY = 0x10

        private val shared = JobBoard(Status())

        /** The job's status, for the launcher (this process only). */
        val status: Status get() = shared.status

        /** Called on the main thread when the status changes. */
        var listener: ((Status) -> Unit)?
            get() = shared.listener
            set(value) { shared.listener = value }

        /** [cache]: the Files folder's cache/, for the game file check's hashes. */
        fun start(context: Context, iso: Uri, out: File, cache: File) {
            context.startForegroundService(
                Intent(context, IsoExtractService::class.java).setAction(ACTION_START)
                    .putExtra(EXTRA_ISO, iso.toString())
                    .putExtra(EXTRA_OUT, out.absolutePath)
                    .putExtra(EXTRA_CACHE, cache.absolutePath),
            )
        }

        fun stop(context: Context) {
            if (status.state != JobState.RUNNING) return
            context.startService(Intent(context, IsoExtractService::class.java).setAction(ACTION_STOP))
        }

        fun statusText(context: Context, s: Status): String = when {
            s.state == JobState.RUNNING && s.totalBytes > 0 -> context.getString(
                R.string.iso_progress, (s.doneBytes * 100 / s.totalBytes).toInt(), s.line,
            )
            s.state == JobState.RUNNING -> s.line
            s.state == JobState.DONE -> context.getString(R.string.iso_done)
            s.state == JobState.STOPPED -> context.getString(R.string.iso_stopped)
            s.state == JobState.FAILED -> context.getString(R.string.iso_failed, s.line)
            else -> ""
        }
    }
}
