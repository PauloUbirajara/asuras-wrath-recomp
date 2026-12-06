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
import android.util.Log
import java.io.File
import java.io.FileInputStream
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import java.util.concurrent.TimeUnit
import java.util.zip.Deflater
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

/**
 * Settings › Backup, as the desktop launcher's (src/ui/backup.h): the
 * launcher's settings, saves, cache, game folder and add-ons in one .zip, and
 * back. The same names inside, so a backup moves between phone and computer:
 *
 *   launcher.cfg                 the settings
 *   files/B13EBABEBABEBABE/...   saves (the slot in use), files/save_slots/... (the others)
 *   files/cache/...              the cache
 *   files/0000000000000000/...   the add-ons
 *   game/...                     the game folder
 *
 * A foreground service: a backup with the game in it is gigabytes.
 */
class BackupService : Service() {

    enum class State { IDLE, RUNNING, DONE, STOPPED, FAILED }

    data class Status(
        val state: State = State.IDLE,
        val restoring: Boolean = false,
        val doneBytes: Long = 0,
        val totalBytes: Long = 0,
        val line: String = "",
        val error: String = "",
        /** Restore: the parts put back, and where the game went. */
        val parts: Set<Part> = emptySet(),
        val settingsFile: String = "",
        val gameDir: String = "",
    )

    enum class Part { SETTINGS, SAVES, CACHE, GAME, DLC }

    /** Bytes and files of each part. */
    data class Sizes(val bytes: Map<Part, Long> = emptyMap(), val files: Map<Part, Long> = emptyMap())

    private class Stopped : Exception()

    @Volatile private var cancel = false
    private var worker: Thread? = null
    private var wakeLock: PowerManager.WakeLock? = null
    private val main = Handler(Looper.getMainLooper())

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> cancel = true
            ACTION_EXPORT, ACTION_RESTORE -> if (worker == null) {
                val uri = Uri.parse(intent.getStringExtra(EXTRA_URI)!!)
                val parts = intent.getStringArrayListExtra(EXTRA_PARTS).orEmpty().map(Part::valueOf).toSet()
                val files = File(intent.getStringExtra(EXTRA_FILES)!!)
                val game = intent.getStringExtra(EXTRA_GAME)?.takeIf { it.isNotEmpty() }?.let(::File)
                val settings = File(intent.getStringExtra(EXTRA_SETTINGS)!!)
                start(intent.action == ACTION_RESTORE, uri, parts, files, game, settings)
            }
        }
        return START_NOT_STICKY
    }

    private fun start(restoring: Boolean, uri: Uri, parts: Set<Part>, files: File, game: File?, settings: File) {
        cancel = false
        line = ""
        lastProgress = 0L
        publish(Status(State.RUNNING, restoring = restoring, parts = parts,
            settingsFile = settings.absolutePath, gameDir = game?.absolutePath ?: ""))
        startForeground()
        wakeLock = (getSystemService(Context.POWER_SERVICE) as PowerManager)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "AsurasWrath:backup")
            .apply { acquire(TimeUnit.HOURS.toMillis(4)) }
        worker = Thread({
            val final = try {
                if (restoring) restore(uri, parts, files, game, settings) else export(uri, parts, files, game, settings)
                status.copy(state = State.DONE)
            } catch (e: Stopped) {
                status.copy(state = State.STOPPED)
            } catch (e: Exception) {
                Log.e(AppFolders.TAG, "backup", e)
                status.copy(state = State.FAILED, error = e.message ?: e.toString())
            }
            main.post { finish(final) }
        }, "backup").apply { start() }
    }

    private fun export(uri: Uri, parts: Set<Part>, files: File, game: File?, settings: File) {
        val items = gather(parts, files, game)
        val settingsBytes = if (Part.SETTINGS in parts && settings.isFile) settings.readBytes() else null
        publish(status.copy(totalBytes = items.sumOf { it.second.length() } + (settingsBytes?.size ?: 0)))
        var done = 0L
        val out = contentResolver.openOutputStream(uri, "wt") ?: throw IOException("no stream")
        ZipOutputStream(out.buffered(1 shl 20)).use { zip ->
            if (settingsBytes != null) {
                zip.setLevel(Deflater.DEFAULT_COMPRESSION)
                zip.putNextEntry(ZipEntry("launcher.cfg"))
                zip.write(settingsBytes)
                zip.closeEntry()
                done += settingsBytes.size
            }
            val buffer = ByteArray(1 shl 20)
            for ((name, file) in items) {
                if (cancel) throw Stopped()
                line = name
                publishProgress(done)
                // Large files (game, add-ons) are packed already: no time spent on them.
                zip.setLevel(if (file.length() > DEFLATE_UP_TO) Deflater.NO_COMPRESSION else Deflater.DEFAULT_COMPRESSION)
                zip.putNextEntry(ZipEntry(name).apply { time = file.lastModified() })
                FileInputStream(file).use { input ->
                    while (true) {
                        if (cancel) throw Stopped()
                        val n = input.read(buffer)
                        if (n < 0) break
                        zip.write(buffer, 0, n)
                        done += n
                        publishProgress(done)
                    }
                }
                zip.closeEntry()
            }
        }
        publish(status.copy(doneBytes = done))
    }

    private fun restore(uri: Uri, parts: Set<Part>, files: File, game: File?, settings: File) {
        val sizes = contentResolver.openFileDescriptor(uri, "r")?.use { fd ->
            FileInputStream(fd.fileDescriptor).channel.use { contents(it) }
        } ?: throw IOException(getString(R.string.backup_not_backup))
        publish(status.copy(totalBytes = parts.sumOf { sizes.bytes[it] ?: 0L }))
        var done = 0L
        val input = contentResolver.openInputStream(uri) ?: throw IOException(getString(R.string.backup_not_backup))
        ZipInputStream(input.buffered(1 shl 20)).use { zip ->
            val buffer = ByteArray(1 shl 20)
            while (true) {
                if (cancel) throw Stopped()
                val entry = zip.nextEntry ?: break
                if (entry.isDirectory) continue
                val part = partOf(entry.name) ?: continue
                if (part !in parts) continue
                val out = when (part) {
                    Part.SETTINGS -> settings
                    Part.GAME -> game?.let { safeJoin(it, entry.name.removePrefix("game/")) }
                    else -> safeJoin(files, entry.name.removePrefix("files/"))
                } ?: continue
                line = entry.name
                publishProgress(done)
                out.parentFile?.mkdirs()
                // Through .part: a file cut short never replaces a good one.
                val partial = File(out.path + ".part")
                try {
                    partial.outputStream().use { o ->
                        while (true) {
                            if (cancel) throw Stopped()
                            val n = zip.read(buffer)
                            if (n < 0) break
                            o.write(buffer, 0, n)
                            done += n
                            publishProgress(done)
                        }
                    }
                    out.delete()
                    if (!partial.renameTo(out)) throw IOException("${out.path}: can't write")
                } finally {
                    partial.delete()
                }
            }
        }
        publish(status.copy(doneBytes = done))
    }

    /** A name from the zip under `root`, or null when it would land outside it. */
    private fun safeJoin(root: File, relative: String): File? {
        if (relative.isEmpty() || relative.startsWith("/") || relative.contains('\\')) return null
        if (relative.split('/').any { it == ".." || it == "." || it.isEmpty() }) return null
        return File(root, relative)
    }

    // --- Status and notification -------------------------------------------------

    // At most 4 updates a second: a backup has thousands of small files, and
    // an update per file floods the launcher's main thread (its UI stops).
    private var lastProgress = 0L
    private var line = ""

    private fun publishProgress(done: Long) {
        val now = System.currentTimeMillis()
        if (now - lastProgress < 250) return
        lastProgress = now
        publish(status.copy(doneBytes = done, line = line))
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
            NotificationChannel(CHANNEL, getString(R.string.section_backup), NotificationManager.IMPORTANCE_LOW),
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
            .setContentTitle(getString(R.string.section_backup))
            .setContentText(statusText(this, s))
        if (ongoing) {
            if (s.totalBytes > 0) {
                b.setProgress(1000, (s.doneBytes * 1000 / s.totalBytes).toInt(), false)
            } else {
                b.setProgress(0, 0, true)
            }
            val stop = PendingIntent.getService(
                this, 1, Intent(this, BackupService::class.java).setAction(ACTION_STOP),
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
        private const val ACTION_EXPORT = "export"
        private const val ACTION_RESTORE = "restore"
        private const val ACTION_STOP = "stop"
        private const val EXTRA_URI = "uri"
        private const val EXTRA_PARTS = "parts"
        private const val EXTRA_FILES = "files"
        private const val EXTRA_GAME = "game"
        private const val EXTRA_SETTINGS = "settings"
        private const val CHANNEL = "backup"
        private const val NOTIFICATION_RUNNING = 31
        private const val NOTIFICATION_DONE = 32
        private const val DEFLATE_UP_TO = 1L shl 20

        @Volatile
        var status = Status()
            private set

        /** Called on the main thread when the status changes. */
        var listener: ((Status) -> Unit)? = null

        /**
         * The ended status the launcher has acted on (a restore's game folder
         * and settings), for the process: a restore may end with the launcher
         * in the background or made again.
         */
        var handled: Status? = null

        /** Writes `parts` to `uri`; `settings` is launcher.cfg. */
        fun export(context: Context, uri: Uri, parts: Set<Part>, files: File, game: File?, settings: File) =
            launch(context, ACTION_EXPORT, uri, parts, files, game, settings)

        /** Puts `parts` of the backup back; launcher.cfg goes to `settings` for the launcher to merge. */
        fun restore(context: Context, uri: Uri, parts: Set<Part>, files: File, game: File, settings: File) =
            launch(context, ACTION_RESTORE, uri, parts, files, game, settings)

        private fun launch(context: Context, action: String, uri: Uri, parts: Set<Part>, files: File, game: File?, settings: File) {
            context.startForegroundService(
                Intent(context, BackupService::class.java).setAction(action)
                    .putExtra(EXTRA_URI, uri.toString())
                    .putStringArrayListExtra(EXTRA_PARTS, ArrayList(parts.map { it.name }))
                    .putExtra(EXTRA_FILES, files.absolutePath)
                    .putExtra(EXTRA_GAME, game?.absolutePath ?: "")
                    .putExtra(EXTRA_SETTINGS, settings.absolutePath),
            )
        }

        fun stop(context: Context) {
            if (status.state != State.RUNNING) return
            context.startService(Intent(context, BackupService::class.java).setAction(ACTION_STOP))
        }

        fun statusText(context: Context, s: Status): String = when (s.state) {
            State.RUNNING -> if (s.totalBytes > 0) {
                context.getString(R.string.backup_progress, (s.doneBytes * 100 / s.totalBytes).toInt(), s.line)
            } else {
                s.line
            }
            State.DONE -> context.getString(if (s.restoring) R.string.backup_restored else R.string.backup_written)
            State.STOPPED -> context.getString(R.string.backup_stopped)
            State.FAILED -> context.getString(R.string.backup_failed_because, s.error)
            State.IDLE -> ""
        }

        private fun isHex16(name: String) = name.length == 16 && name.all { it in '0'..'9' || it in 'A'..'F' || it in 'a'..'f' }

        /** Which part a top-level folder of the Files folder is (logs and the rest: none). */
        private fun filesPart(top: String): Part? = when {
            top == "cache" -> Part.CACHE
            top == "0000000000000000" -> Part.DLC
            top == "save_slots" || isHex16(top) -> Part.SAVES
            else -> null
        }

        /** Which part a name inside a backup belongs to. */
        fun partOf(name: String): Part? = when {
            name == "launcher.cfg" -> Part.SETTINGS
            name.startsWith("game/") -> Part.GAME
            name.startsWith("files/") -> name.removePrefix("files/").substringBefore('/', "").let(::filesPart)
            else -> null
        }

        /** The files of the chosen parts, by their names in the zip. */
        private fun gather(parts: Set<Part>, files: File, game: File?): List<Pair<String, File>> {
            val items = ArrayList<Pair<String, File>>()
            files.listFiles()?.sortedBy { it.name }?.forEach { top ->
                val part = filesPart(top.name) ?: return@forEach
                if (part in parts && top.isDirectory) collect(top, "files/${top.name}/", items)
            }
            if (Part.GAME in parts && game != null && game.isDirectory) collect(game, "game/", items)
            return items
        }

        private fun collect(root: File, prefix: String, items: MutableList<Pair<String, File>>) {
            root.walkTopDown().filter { it.isFile }.forEach {
                items += prefix + it.relativeTo(root).invariantSeparatorsPath to it
            }
        }

        /** How much each part holds now (settings: launcher.cfg). Slow for a big game folder: off the UI thread. */
        fun measure(files: File, game: File?, settings: File): Sizes {
            val bytes = HashMap<Part, Long>()
            val count = HashMap<Part, Long>()
            if (settings.isFile) {
                bytes[Part.SETTINGS] = settings.length()
                count[Part.SETTINGS] = 1
            }
            for ((name, file) in gather(Part.entries.toSet(), files, game)) {
                val part = partOf(name) ?: continue
                bytes[part] = (bytes[part] ?: 0L) + file.length()
                count[part] = (count[part] ?: 0L) + 1
            }
            return Sizes(bytes, count)
        }

        /**
         * What a backup zip holds, from its central directory (no reading
         * through gigabytes); null if it isn't a backup.
         */
        fun contents(channel: FileChannel): Sizes? = runCatching {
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
            if (eocd < 0) return null
            var count = (tail.getShort(eocd + 10).toInt() and 0xffff).toLong()
            var cdSize = tail.getInt(eocd + 12).toLong() and 0xffffffffL
            var cdOffset = tail.getInt(eocd + 16).toLong() and 0xffffffffL
            if (eocd >= 20 && tail.getInt(eocd - 20) == 0x07064b50) {
                val z = read(tail.getLong(eocd - 20 + 8), 56)
                if (z.getInt(0) == 0x06064b50) {
                    count = z.getLong(32); cdSize = z.getLong(40); cdOffset = z.getLong(48)
                }
            }
            if (cdSize <= 0 || cdSize > (256L shl 20) || cdOffset + cdSize > size) return null
            val cd = read(cdOffset, cdSize.toInt())
            val bytes = HashMap<Part, Long>()
            val files = HashMap<Part, Long>()
            var p = 0
            var seen = 0L
            while (seen < count && p + 46 <= cd.limit() && cd.getInt(p) == 0x02014b50) {
                var unpacked = cd.getInt(p + 24).toLong() and 0xffffffffL
                val nameLen = cd.getShort(p + 28).toInt() and 0xffff
                val extraLen = cd.getShort(p + 30).toInt() and 0xffff
                val comment = cd.getShort(p + 32).toInt() and 0xffff
                if (p + 46 + nameLen + extraLen > cd.limit()) break
                val name = ByteArray(nameLen)
                cd.position(p + 46); cd.get(name)
                // Zip64: the real size is the extra field's first value.
                if (unpacked == 0xffffffffL) {
                    var q = p + 46 + nameLen
                    val end = q + extraLen
                    while (q + 4 <= end) {
                        val id = cd.getShort(q).toInt() and 0xffff
                        val len = cd.getShort(q + 2).toInt() and 0xffff
                        if (id == 1 && len >= 8) { unpacked = cd.getLong(q + 4); break }
                        q += 4 + len
                    }
                }
                val text = String(name, Charsets.UTF_8)
                if (!text.endsWith("/")) {
                    partOf(text)?.let {
                        bytes[it] = (bytes[it] ?: 0L) + unpacked
                        files[it] = (files[it] ?: 0L) + 1
                    }
                }
                p += 46 + nameLen + extraLen + comment
                seen++
            }
            if (files.isEmpty()) null else Sizes(bytes, files)
        }.getOrNull()
    }
}
