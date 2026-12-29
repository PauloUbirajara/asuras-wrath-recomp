package org.asurawrath.recompiled.storage

import android.util.Log
import java.io.File

/**
 * Imported settings that stop the launcher from starting (a file from a newer
 * version, say) must not leave the app unusable. As the desktop's
 * KeepSettingsBeforeImport / RestoreSettingsIfImportFailed /
 * StartedWithSettings (src/ui/launcher.h), with the same files:
 *
 *   launcher.cfg.before-import  the settings an import replaced
 *   launcher.cfg.import-check   running with the imported ones, not known to work yet
 *
 * A few seconds of the launcher running drop both (started). A start of the
 * app's process that still finds the check file puts the previous settings
 * back: the run before ended (crashed) too soon.
 */
object ImportGuard {
    private var checked = false  // once per process (not again on rotation or recreate)

    private fun before(config: File) = File(config.path + ".before-import")
    private fun check(config: File) = File(config.path + ".import-check")

    /** Before an import writes [config]. */
    fun keep(config: File) {
        try {
            // An import over one not started with yet: back to the settings before the first.
            if (!check(config).exists()) {
                if (config.isFile) config.copyTo(before(config), overwrite = true) else before(config).delete()
            }
            check(config).writeText("1\n")
        } catch (e: Exception) {
            Log.w(AppFolders.TAG, "keeping the settings before the import failed", e)
        }
    }

    /** At the first start in this process, before [config] is read: true when the previous settings are back. */
    fun restoreIfFailed(config: File): Boolean {
        if (checked) return false
        checked = true
        if (!check(config).exists()) return false
        val ok = runCatching {
            if (before(config).isFile) before(config).copyTo(config, overwrite = true) else config.delete()
        }.isSuccess
        before(config).delete()
        check(config).delete()
        Log.w(AppFolders.TAG, "the imported settings did not start; previous ones back: $ok")
        return ok
    }

    /** The launcher ran a few seconds (or closed) with them: they work. */
    fun started(config: File) {
        if (!check(config).exists()) return
        check(config).delete()
        before(config).delete()
    }
}
