package org.asurawrath.recompiled.services

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.StatFs
import android.provider.OpenableColumns
import android.util.Log
import java.io.File
import java.io.FileInputStream
import java.io.IOException
import java.io.RandomAccessFile
import java.util.zip.ZipInputStream
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.Dlc
import org.asurawrath.recompiled.storage.AppFolders

/**
 * Adds downloadable content on the phone, as the desktop launcher's Game data
 * > DLC does: each picked document is an add-on package (the 42-character
 * file) or a .zip holding them (anywhere in it, zips in it too), extracted into
 * the Files folder (Dlc). A package inside a .zip is inflated to a temporary
 * file first: the package format needs random access.
 *
 * A foreground service, so it keeps going with the launcher in the
 * background or the screen off.
 */
class DlcInstallService : JobService<DlcInstallService.Status>() {

    data class Status(
        override val state: JobState = JobState.IDLE,
        val doneBytes: Long = 0,
        val totalBytes: Long = 0,
        val line: String = "",
        val installed: Int = 0,
        val errors: String = "",
    ) : JobStatus

    @Volatile private var cancel = false
    private var worker: Thread? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> cancel = true
            ACTION_START -> if (worker == null) {
                val uris = intent.getStringArrayListExtra(EXTRA_URIS).orEmpty().map(Uri::parse)
                start(uris, File(intent.getStringExtra(EXTRA_FILES)!!))
            }
        }
        return START_NOT_STICKY
    }

    private fun start(uris: List<Uri>, files: File) {
        cancel = false
        publish(Status(JobState.RUNNING, line = getString(R.string.dlc_reading)))
        goForeground()
        worker = Thread({
            val final = try {
                installAll(uris, files)
            } catch (e: Exception) {
                Log.e(AppFolders.TAG, "dlc install", e)
                status.copy(state = JobState.FAILED, errors = e.message ?: e.toString())
            }
            main.post { finish(final) }
        }, "dlc-install").apply { start() }
    }

    private val messages = object : Dlc.Messages {
        override val notPackage get() = getString(R.string.dlc_not_package)
        override val titleUpdate get() = getString(R.string.dlc_title_update)
        override fun otherGame(title: String) = getString(R.string.dlc_other_game, title)
        override fun notAddOn(type: String) = getString(R.string.dlc_not_add_on, type)
    }

    private inner class Tracker : Dlc.Progress {
        override val cancelled get() = cancel
        override fun total(bytes: Long) = publish(status.copy(totalBytes = bytes, doneBytes = 0))
        override fun done(bytes: Long) = publishProgress(bytes)
    }

    private fun displayName(uri: Uri): String = runCatching {
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { if (it.moveToFirst()) it.getString(0) else null }
    }.getOrNull() ?: uri.lastPathSegment?.substringAfterLast('/') ?: "?"

    private fun installAll(uris: List<Uri>, files: File): Status {
        var installed = 0
        val errors = ArrayList<String>()
        for (uri in uris) {
            if (cancel) return status.copy(state = JobState.STOPPED, installed = installed, errors = errors.joinToString("\n"))
            val name = displayName(uri)
            try {
                installed += installDocument(uri, name, files)
            } catch (e: Dlc.Stopped) {
                return status.copy(state = JobState.STOPPED, installed = installed, errors = errors.joinToString("\n"))
            } catch (e: Exception) {
                Log.e(AppFolders.TAG, "dlc install: $name", e)
                errors += "$name: ${e.message ?: e}"
            }
        }
        return status.copy(
            state = if (errors.isEmpty()) JobState.DONE else JobState.FAILED,
            installed = installed, errors = errors.joinToString("\n"),
        )
    }

    /** A package or a .zip of packages; the number installed. */
    private fun installDocument(uri: Uri, name: String, files: File): Int {
        val fd = contentResolver.openFileDescriptor(uri, "r") ?: throw IOException(getString(R.string.dlc_not_package))
        fd.use {
            FileInputStream(fd.fileDescriptor).channel.use { channel ->
                val head = Dlc.head(channel)
                if (head.size >= 4 && head[0] == 'P'.code.toByte() && head[1] == 'K'.code.toByte()) {
                    return installZip(uri, name, files)
                }
                val info = Dlc.readHeader(head, messages)
                val pkg = packageName(name.substringBeforeLast('.').takeIf { Dlc.isPackageName(it) } ?: name, info)
                publish(status.copy(line = info.displayName, doneBytes = 0, totalBytes = 0))
                Dlc.install(files, pkg, channel, info, Tracker())
                return 1
            }
        }
    }

    /**
     * The package's name: the file's own (42 characters), else the known
     * add-on with this display name (a renamed download).
     */
    private fun packageName(fileName: String, info: Dlc.PackageInfo): String {
        if (Dlc.isPackageName(fileName)) return fileName.uppercase()
        return Dlc.known.firstOrNull { it.name.equals(info.displayName, ignoreCase = true) }?.pkg
            ?: throw IOException(getString(R.string.dlc_bad_name))
    }

    private fun installZip(uri: Uri, zipName: String, files: File): Int {
        val dir = Dlc.folder(files)
        dir.mkdirs()
        val input = contentResolver.openInputStream(uri) ?: throw IOException(getString(R.string.dlc_not_package))
        var found = false
        val count = ZipInputStream(input.buffered(1 shl 20)).use { zip ->
            installFromZip(zip, files, dir, depth = 3) { found = true }
        }
        if (!found) throw IOException(getString(R.string.dlc_zip_empty))
        return count
    }

    /**
     * The packages anywhere in a zip: entries that start like one (whatever
     * their name), and zips inside it, read in place.
     */
    private fun installFromZip(zip: ZipInputStream, files: File, dir: File, depth: Int, onFound: () -> Unit): Int {
        var count = 0
        while (true) {
            if (cancel) throw Dlc.Stopped()
            val entry = zip.nextEntry ?: break
            if (entry.isDirectory) continue
            val base = entry.name.substringAfterLast('/').substringAfterLast('\\')
            if (base.endsWith(".zip", ignoreCase = true)) {
                if (depth > 0) {
                    // Not closed: that would close the outer zip.
                    count += installFromZip(ZipInputStream(zip), files, dir, depth - 1, onFound)
                }
                continue
            }
            val magic = ByteArray(4)
            var got = 0
            while (got < 4) {
                val n = zip.read(magic, got, 4 - got)
                if (n < 0) break
                got += n
            }
            val text = String(magic, 0, got, Charsets.ISO_8859_1)
            if (got < 4 || (text != "LIVE" && text != "PIRS" && text != "CON ")) continue
            onFound()
            // The inflated package next to where it goes; twice its size
            // is needed until it is extracted.
            if (entry.size > 0) {
                val free = StatFs(dir.absolutePath).availableBytes
                if (free < entry.size * 2) {
                    throw IOException(getString(R.string.dlc_no_space, (entry.size * 2).toGiB(), free.toGiB()))
                }
            }
            val temp = File(dir.parentFile, "unzip.download")
            try {
                publish(status.copy(line = getString(R.string.dlc_unzipping, base.take(8)), doneBytes = 0,
                    totalBytes = entry.size.coerceAtLeast(0)))
                temp.outputStream().use { out ->
                    out.write(magic)
                    val buffer = ByteArray(1 shl 20)
                    var done = 4L
                    while (true) {
                        if (cancel) throw Dlc.Stopped()
                        val n = zip.read(buffer)
                        if (n < 0) break
                        out.write(buffer, 0, n)
                        done += n
                        publishProgress(done)
                    }
                }
                RandomAccessFile(temp, "r").use { raf ->
                    val channel = raf.channel
                    val info = Dlc.readHeader(Dlc.head(channel), messages)
                    val pkg = packageName(base, info)
                    publish(status.copy(line = info.displayName, doneBytes = 0, totalBytes = 0))
                    Dlc.install(files, pkg, channel, info, Tracker())
                    count++
                }
            } finally {
                temp.delete()
            }
        }
        return count
    }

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
    override val channelName = R.string.dlc_channel
    override val title = R.string.dlc_title
    override val stopLabel = R.string.cancel
    override val notificationId = 21
    override val wakeTag = "dlc"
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
        private const val EXTRA_URIS = "uris"
        private const val EXTRA_FILES = "files"
        private const val CHANNEL = "dlc"

        private val shared = JobBoard(Status())

        /** The job's status, for the launcher (this process only). */
        val status: Status get() = shared.status

        /** Called on the main thread when the status changes. */
        var listener: ((Status) -> Unit)?
            get() = shared.listener
            set(value) { shared.listener = value }

        fun start(context: Context, uris: List<Uri>, files: File) {
            context.startForegroundService(
                Intent(context, DlcInstallService::class.java).setAction(ACTION_START)
                    .putStringArrayListExtra(EXTRA_URIS, ArrayList(uris.map(Uri::toString)))
                    .putExtra(EXTRA_FILES, files.absolutePath),
            )
        }

        fun stop(context: Context) {
            if (status.state != JobState.RUNNING) return
            context.startService(Intent(context, DlcInstallService::class.java).setAction(ACTION_STOP))
        }

        fun statusText(context: Context, s: Status): String = when (s.state) {
            JobState.RUNNING -> if (s.totalBytes > 0) {
                context.getString(R.string.dlc_progress, (s.doneBytes * 100 / s.totalBytes).toInt(), s.line)
            } else {
                s.line
            }
            JobState.DONE -> context.resources.getQuantityString(R.plurals.dlc_added, s.installed, s.installed)
            JobState.STOPPED -> context.getString(R.string.dlc_stopped)
            JobState.FAILED -> context.resources.getQuantityString(R.plurals.dlc_added, s.installed, s.installed) +
                "\n" + s.errors
            JobState.IDLE -> ""
        }
    }
}
