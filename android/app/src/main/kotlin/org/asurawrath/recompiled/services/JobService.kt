package org.asurawrath.recompiled.services

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.util.Log
import java.util.concurrent.TimeUnit
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.storage.AppFolders

/** Where a background job is (the shader build, ISO extract, DLC install, backup). */
enum class JobState { IDLE, RUNNING, DONE, STOPPED, FAILED }

/** What every job's status says; each job adds its own progress. */
interface JobStatus {
    val state: JobState
}

/** A job's status for the launcher (this process only), and who's told when it changes. */
class JobBoard<S : JobStatus>(first: S) {
    @Volatile
    var status: S = first
        internal set

    /** Called on the main thread when the status changes. */
    var listener: ((S) -> Unit)? = null
}

/**
 * A job run as a foreground service, so Android keeps the app alive while the
 * launcher is in the background or the screen is off, with a partial wake
 * lock for the CPU. This holds what the jobs share: the wake lock, the
 * progress notification (with its Stop action, sending [ACTION_STOP]), the
 * status published to the launcher and the end. Each job says what it does
 * and how its progress reads.
 */
abstract class JobService<S : JobStatus> : Service() {

    /** The companion's board the launcher reads. */
    protected abstract val board: JobBoard<S>
    /** The notification channel: its id and name. */
    protected abstract val channel: String
    protected abstract val channelName: Int
    /** The notification's title and its Stop action's name. */
    protected abstract val title: Int
    protected abstract val stopLabel: Int
    /** The running notification's id; the finished one is the next. */
    protected abstract val notificationId: Int
    /** The wake lock's name (AsurasWrath:<tag>) and how long it may be held. */
    protected abstract val wakeTag: String
    protected abstract val wakeHours: Long

    /** A worker (thread or process) is running. */
    protected abstract val busy: Boolean
    /** The status as a line (the notification's, the launcher's). */
    protected abstract fun text(s: S): String
    /** Progress as (max, value); null: under way, no measure yet. */
    protected abstract fun progress(s: S): Pair<Int, Int>?
    /** The job ended: drop the worker (before the final status goes out). */
    protected abstract fun ended()
    /** As the notification's Stop: the worker winds down and then calls [finish]. */
    protected abstract fun requestStop()

    protected val main = Handler(Looper.getMainLooper())
    private var wakeLock: PowerManager.WakeLock? = null
    private var lastNotified = 0L
    /** Android ended the job's foreground time ([onTimeout]). */
    private var timedOut = false

    override fun onBind(intent: Intent?): IBinder? = null

    /** The job is starting: in the foreground, the CPU kept awake. */
    protected fun goForeground() {
        val nm = notificationManager()
        nm.createNotificationChannel(NotificationChannel(channel, getString(channelName), NotificationManager.IMPORTANCE_LOW))
        nm.cancel(notificationId + 1)
        val n = notification(board.status, ongoing = true)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(notificationId, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        } else {
            startForeground(notificationId, n)
        }
        wakeLock = (getSystemService(Context.POWER_SERVICE) as PowerManager)
            .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "AsurasWrath:$wakeTag")
            .apply { acquire(TimeUnit.HOURS.toMillis(wakeHours)) }
    }

    /** A new status: for the launcher at once, the notification at most once a second. */
    protected fun publish(s: S) {
        board.status = s
        main.post {
            board.listener?.invoke(s)
            val now = System.currentTimeMillis()
            if (busy && s.state == JobState.RUNNING && now - lastNotified > 1000) {
                lastNotified = now
                notificationManager().notify(notificationId, notification(s, ongoing = true))
            }
        }
    }

    /** The end (on the main thread): the final status, a notification if done or failed. */
    protected fun finish(final: S) {
        ended()
        releaseWakeLock()
        publish(final)
        stopForeground(STOP_FOREGROUND_REMOVE)
        if (final.state == JobState.DONE || final.state == JobState.FAILED) {
            notificationManager().notify(notificationId + 1, notification(final, ongoing = false))
        } else if (timedOut) {
            notificationManager().notify(notificationId + 1,
                notification(final, ongoing = false, text = getString(R.string.job_time_limit)))
        }
        stopSelf()
    }

    /**
     * Android 15+: the data sync jobs together may run 6 hours a day in the
     * foreground (the shader build's wake lock alone allows 6). Past that the
     * service must stop within seconds or the app is ended (ANR). The worker
     * is asked to stop as by Stop (the shader build saves its progress and
     * carries on next time), and the service leaves the foreground at once;
     * the worker's [finish] still publishes the end.
     */
    override fun onTimeout(startId: Int, fgsType: Int) {
        Log.w(AppFolders.TAG, "${javaClass.simpleName}: Android's foreground time limit reached, stopping")
        timedOut = true
        requestStop()
        releaseWakeLock()
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    override fun onDestroy() {
        releaseWakeLock()
        super.onDestroy()
    }

    private fun releaseWakeLock() {
        wakeLock?.takeIf { it.isHeld }?.release()
        wakeLock = null
    }

    private fun notificationManager() = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager

    private fun notification(s: S, ongoing: Boolean, text: String = text(s)): Notification {
        val open = PendingIntent.getActivity(
            this, 0, LauncherActivity.openIntent(this),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val b = Notification.Builder(this, channel)
            .setSmallIcon(R.mipmap.ic_launcher)
            .setContentIntent(open)
            .setOngoing(ongoing)
            .setOnlyAlertOnce(true)
            .setContentTitle(getString(title))
            .setContentText(text)
            .apply { if (!ongoing && timedOut) style = Notification.BigTextStyle().bigText(text) }
        if (ongoing) {
            val p = progress(s)
            if (p != null) b.setProgress(p.first, p.second, false) else b.setProgress(0, 0, true)
            val stop = PendingIntent.getService(
                this, 1, Intent(this, javaClass).setAction(ACTION_STOP),
                PendingIntent.FLAG_IMMUTABLE,
            )
            b.addAction(Notification.Action.Builder(null, getString(stopLabel), stop).build())
        }
        return b.build()
    }

    companion object {
        const val ACTION_START = "start"
        const val ACTION_STOP = "stop"

        /** Bytes as a progress bar's (max, value), in thousandths. */
        fun byteProgress(done: Long, total: Long): Pair<Int, Int>? =
            if (total > 0) 1000 to (done * 1000 / total).toInt() else null
    }
}
