package org.asurawrath.recompiled

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.os.StatFs
import android.provider.OpenableColumns
import android.util.Log
import java.io.File
import java.io.FileInputStream
import java.io.IOException
import java.io.RandomAccessFile
import java.util.concurrent.TimeUnit
import java.util.zip.ZipInputStream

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
class DlcInstallService : Service() {

    enum class State { IDLE, RUNNING, DONE, STOPPED, FAILED }

    data class Status(
        val state: State = State.IDLE,
        val doneBytes: Long = 0,
        val totalBytes: Long = 0,
        val line: String = "",
        val installed: Int = 0,
        val errors: String = "",
    )

    @Volatile private var cancel = false
    private var worker: Thread? = null
    private var wakeLock: PowerManager.WakeLock? = null
    private val main = Handler(Looper.getMainLooper())

    override fun onBind(intent: Intent?): IBinder? = null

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
        publish(Status(State.RUNNING, line = getString(R.string.dlc_reading)))
        startForeground()
        wakeLock = (getSystemService(Context.POWER_SERVICE) as PowerManager)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "AsurasWrath:dlc")
            .apply { acquire(TimeUnit.HOURS.toMillis(2)) }
        worker = Thread({
            val final = try {
                installAll(uris, files)
            } catch (e: Exception) {
                Log.e(AppFolders.TAG, "dlc install", e)
                status.copy(state = State.FAILED, errors = e.message ?: e.toString())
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
            if (cancel) return status.copy(state = State.STOPPED, installed = installed, errors = errors.joinToString("\n"))
            val name = displayName(uri)
            try {
                installed += installDocument(uri, name, files)
            } catch (e: Dlc.Stopped) {
                return status.copy(state = State.STOPPED, installed = installed, errors = errors.joinToString("\n"))
            } catch (e: Exception) {
                Log.e(AppFolders.TAG, "dlc install: $name", e)
                errors += "$name: ${e.message ?: e}"
            }
        }
        return status.copy(
            state = if (errors.isEmpty()) State.DONE else State.FAILED,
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

    private fun finish(final: Status) {
        worker = null
        wakeLock?.takeIf { it.isHeld }?.release()
        wakeLock = null
        publish(final)
        stopForeground(STOP_FOREGROUND_REMOVE)
        if (final.state == State.DONE || final.state == State.FAILED) {
            notificationManager().notify(NOTIFICATION_DONE, notification(final, ongoing = false))
        }
        stopSelf()
    }

    override fun onDestroy() {
        cancel = true
        wakeLock?.takeIf { it.isHeld }?.release()
        super.onDestroy()
    }

    private fun notificationManager() = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager

    private fun startForeground() {
        notificationManager().createNotificationChannel(
            NotificationChannel(CHANNEL, getString(R.string.dlc_channel), NotificationManager.IMPORTANCE_LOW),
        )
        notificationManager().cancel(NOTIFICATION_DONE)
        val n = notification(status, ongoing = true)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIFICATION_RUNNING, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        } else {
            startForeground(NOTIFICATION_RUNNING, n)
        }
    }

    private fun notification(s: Status, ongoing: Boolean): Notification {
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, LauncherActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val b = Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.mipmap.ic_launcher)
            .setContentIntent(open)
            .setOngoing(ongoing)
            .setOnlyAlertOnce(true)
            .setContentTitle(getString(R.string.dlc_title))
            .setContentText(statusText(this, s))
        if (ongoing) {
            if (s.totalBytes > 0) {
                b.setProgress(1000, (s.doneBytes * 1000 / s.totalBytes).toInt(), false)
            } else {
                b.setProgress(0, 0, true)
            }
            val stop = PendingIntent.getService(
                this, 1, Intent(this, DlcInstallService::class.java).setAction(ACTION_STOP),
                PendingIntent.FLAG_IMMUTABLE,
            )
            b.addAction(Notification.Action.Builder(null, getString(R.string.cancel), stop).build())
        }
        return b.build()
    }

    private var lastNotified = 0L

    private fun publish(s: Status) {
        status = s
        main.post {
            listener?.invoke(s)
            val now = System.currentTimeMillis()
            if (worker != null && s.state == State.RUNNING && now - lastNotified > 1000) {
                lastNotified = now
                notificationManager().notify(NOTIFICATION_RUNNING, notification(s, ongoing = true))
            }
        }
    }

    companion object {
        private const val ACTION_START = "start"
        private const val ACTION_STOP = "stop"
        private const val EXTRA_URIS = "uris"
        private const val EXTRA_FILES = "files"
        private const val CHANNEL = "dlc"
        private const val NOTIFICATION_RUNNING = 21
        private const val NOTIFICATION_DONE = 22

        @Volatile
        var status = Status()
            private set

        /** Called on the main thread when the status changes. */
        var listener: ((Status) -> Unit)? = null

        fun start(context: Context, uris: List<Uri>, files: File) {
            context.startForegroundService(
                Intent(context, DlcInstallService::class.java).setAction(ACTION_START)
                    .putStringArrayListExtra(EXTRA_URIS, ArrayList(uris.map(Uri::toString)))
                    .putExtra(EXTRA_FILES, files.absolutePath),
            )
        }

        fun stop(context: Context) {
            if (status.state != State.RUNNING) return
            context.startService(Intent(context, DlcInstallService::class.java).setAction(ACTION_STOP))
        }

        fun statusText(context: Context, s: Status): String = when (s.state) {
            State.RUNNING -> if (s.totalBytes > 0) {
                context.getString(R.string.dlc_progress, (s.doneBytes * 100 / s.totalBytes).toInt(), s.line)
            } else {
                s.line
            }
            State.DONE -> context.resources.getQuantityString(R.plurals.dlc_added, s.installed, s.installed)
            State.STOPPED -> context.getString(R.string.dlc_stopped)
            State.FAILED -> context.resources.getQuantityString(R.plurals.dlc_added, s.installed, s.installed) +
                "\n" + s.errors
            State.IDLE -> ""
        }
    }
}
