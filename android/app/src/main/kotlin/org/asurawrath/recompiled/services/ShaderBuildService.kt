package org.asurawrath.recompiled.services

import android.content.Context
import android.content.Intent
import android.os.Build
import android.util.Log
import java.io.File
import org.asurawrath.recompiled.BuildConfig
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.Dlc
import org.asurawrath.recompiled.storage.AppFolders

/**
 * The shader cache build on the phone: mantra_shadergen (the same tool as
 * the desktop launcher's Build), shipped as lib/<abi>/libmantra_shadergen.so
 * with the cross-built DXC next to it, run as a program in the background.
 *
 * A foreground service, so Android keeps the app (and the tool's worker
 * processes) alive while the launcher is in the background or the screen is
 * off; a partial wake lock keeps the CPU going. Stop asks the tool to save
 * its progress (<cache>.stop, as the desktop launcher does); the next build
 * continues from <cache>.partial.
 */
class ShaderBuildService : JobService<ShaderBuildService.Status>() {

    /** What the launcher shows; changed on the tool's reader thread. */
    data class Status(
        override val state: JobState = JobState.IDLE,
        val done: Int = 0,
        val total: Int = 0,
        val read: Int = 0,
        val packages: Int = 0,
        val line: String = "",
    ) : JobStatus

    private var process: Process? = null
    private var out: File? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> requestStop()
            ACTION_START -> if (process == null) {
                start(
                    File(intent.getStringExtra(EXTRA_GAME)!!),
                    File(intent.getStringExtra(EXTRA_OUT)!!),
                    intent.getBooleanExtra(EXTRA_FRESH, false),
                    intent.getBooleanExtra(EXTRA_UPDATE, false),
                    intent.getBooleanExtra(EXTRA_REQUESTED_ONLY, false),
                )
            }
        }
        return START_NOT_STICKY
    }

    private fun start(game: File, out: File, fresh: Boolean, update: Boolean, requestedOnly: Boolean) {
        this.out = out
        out.parentFile?.mkdirs()
        File(out.path + ".stop").delete()
        val libDir = applicationInfo.nativeLibraryDir
        val args = mutableListOf(
            "$libDir/libmantra_shadergen.so",
            "--game", game.absolutePath,
            "--out", out.absolutePath,
            // It stops by itself (saving its progress) if this process dies.
            "--parent", android.os.Process.myPid().toString(),
            // Shaders the game saw while playing (mantra writes them there).
            "--dumps", File(out.parentFile, "shader_dumps").absolutePath,
        )
        if (fresh) args += "--fresh"
        // Keep the cache's shaders, translate only the new ones (added DLC).
        if (update) args += "--update"
        // Only the shaders the game met while playing (the dumps); minutes, not hours.
        if (requestedOnly) args += "--requested-only"
        // Installed downloadable content brings shaders of its own (the cache
        // is <Files>/cache/mantra_shaders.mshc).
        out.parentFile?.parentFile?.let { files ->
            val dlc = Dlc.folder(files)
            if (dlc.isDirectory) args += listOf("--dlc", dlc.absolutePath)
        }
        publish(Status(JobState.RUNNING, line = getString(R.string.shaders_build_starting)))
        goForeground()
        val p = try {
            ProcessBuilder(args).redirectErrorStream(true).apply {
                // libdxcompiler.so and libc++_shared.so are next to it; its
                // work folder goes in $TMPDIR (there is no /tmp).
                environment()["LD_LIBRARY_PATH"] = libDir
                environment()["TMPDIR"] = cacheDir.absolutePath
            }.start()
        } catch (e: Exception) {
            Log.e(AppFolders.TAG, "shader build: cannot start", e)
            finish(Status(JobState.FAILED, line = e.message ?: e.toString()))
            return
        }
        process = p
        Thread({ read(p) }, "shadergen-output").start()
    }

    // As LauncherDialog::ShaderBuild::Start (src/ui/launcher.cpp): the
    // progress lines, the last line, the exit code (5: stopped).
    private fun read(p: Process) {
        var s = status
        val translated = Regex("""^\s*translated (\d+)/(\d+)""")
        val read = Regex("""^\s*read (\d+)/(\d+) packages""")
        p.inputStream.bufferedReader().useLines { lines ->
            for (raw in lines) {
                val line = raw.trim()
                if (line.isEmpty()) continue
                Log.i(AppFolders.TAG, "shadergen: $line")
                translated.find(line)?.let { s = s.copy(done = it.groupValues[1].toInt(), total = it.groupValues[2].toInt()) }
                read.find(line)?.let { s = s.copy(read = it.groupValues[1].toInt(), packages = it.groupValues[2].toInt()) }
                s = s.copy(line = line)
                publish(s)
            }
        }
        val code = p.waitFor()
        val state = when (code) {
            0 -> JobState.DONE
            EXIT_STOPPED -> JobState.STOPPED
            else -> JobState.FAILED
        }
        main.post { finish(s.copy(state = state)) }
    }

    /** A stop was asked for: the build is saving its progress. */
    private var stopping = false

    override fun requestStop() {
        val p = process ?: return
        val o = out ?: return
        stopping = true
        File(o.path + ".stop").writeText("stop\n")
        // It checks a few times a second; saving takes a moment.
        main.postDelayed({ if (process === p) p.destroyForcibly() }, 20_000)
    }

    override val board get() = shared
    override val channel = CHANNEL
    override val channelName = R.string.shaders_build_channel
    override val title = R.string.section_shaders
    override val stopLabel = R.string.shaders_build_stop
    override val notificationId = 1
    override val wakeTag = "shaders"
    override val wakeHours = 6L
    override val busy get() = process != null
    override fun text(s: Status) = statusText(this, s)
    override fun progress(s: Status) = when {
        s.total > 0 -> s.total to s.done
        s.packages > 0 -> s.packages to s.read
        else -> null
    }
    override fun ended() {
        process = null
        out?.let { File(it.path + ".stop").delete() }
    }

    override fun onDestroy() {
        // Not while it saves after a stop (Android's time limit ends the
        // service at once): requestStop's own timer ends it if it hangs.
        if (!stopping) process?.destroyForcibly()
        super.onDestroy()
    }

    companion object {
        private const val ACTION_START = "start"
        private const val ACTION_STOP = "stop"
        private const val EXTRA_GAME = "game"
        private const val EXTRA_OUT = "out"
        private const val EXTRA_FRESH = "fresh"
        private const val EXTRA_UPDATE = "update"
        private const val EXTRA_REQUESTED_ONLY = "requested_only"
        private const val CHANNEL = "shaders"
        private const val EXIT_STOPPED = 5  // mantra_shadergen's kExitStopped

        private val shared = JobBoard(Status())

        /** The job's status, for the launcher (this process only). */
        val status: Status get() = shared.status

        /** Called on the main thread when the status changes. */
        var listener: ((Status) -> Unit)?
            get() = shared.listener
            set(value) { shared.listener = value }

        fun start(context: Context, game: File, out: File, fresh: Boolean, update: Boolean = false,
                  requestedOnly: Boolean = false) {
            context.startForegroundService(
                Intent(context, ShaderBuildService::class.java).setAction(ACTION_START)
                    .putExtra(EXTRA_GAME, game.absolutePath)
                    .putExtra(EXTRA_OUT, out.absolutePath)
                    .putExtra(EXTRA_FRESH, fresh)
                    .putExtra(EXTRA_UPDATE, update)
                    .putExtra(EXTRA_REQUESTED_ONLY, requestedOnly),
            )
        }

        fun stop(context: Context) {
            if (status.state != JobState.RUNNING) return
            context.startService(Intent(context, ShaderBuildService::class.java).setAction(ACTION_STOP))
        }

        /** Shaders done in a stopped build (<cache>.partial's entry count); 0 if none. */
        fun stoppedAt(cache: File): Int {
            val partial = File(cache.path + ".partial")
            if (!partial.isFile) return 0
            val h = ByteArray(12)
            partial.inputStream().use { if (it.read(h) != 12) return 0 }
            if (String(h, 0, 4, Charsets.US_ASCII) != "MSHC") return 0
            fun le(at: Int) = (h[at].toInt() and 0xff) or ((h[at + 1].toInt() and 0xff) shl 8) or
                ((h[at + 2].toInt() and 0xff) shl 16) or ((h[at + 3].toInt() and 0xff) shl 24)
            return if (le(4) == BuildConfig.SHADER_CACHE_VERSION) le(8) else 0
        }

        fun statusText(context: Context, s: Status): String = when {
            s.state == JobState.RUNNING && s.total > 0 ->
                context.getString(R.string.shaders_build_translating, s.done, s.total)
            s.state == JobState.RUNNING && s.packages > 0 ->
                context.getString(R.string.shaders_build_reading, s.read, s.packages)
            s.state == JobState.RUNNING -> s.line
            s.state == JobState.DONE -> context.getString(R.string.shaders_build_done)
            s.state == JobState.STOPPED -> context.getString(R.string.shaders_build_stopped)
            s.state == JobState.FAILED -> context.getString(R.string.shaders_build_failed, s.line)
            else -> ""
        }
    }
}
