package org.asurawrath.recompiled.launcher.pages

import android.Manifest
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.text.format.Formatter
import java.io.DataInputStream
import java.io.File
import java.io.InputStream
import org.asurawrath.recompiled.BuildConfig
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.services.IsoExtractService
import org.asurawrath.recompiled.services.JobState
import org.asurawrath.recompiled.services.ShaderBuildService
import org.asurawrath.recompiled.storage.StorageAccess
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.ShaderState

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Shader cache ----------------------------------------------------------

/** As ShaderCacheFitFor (src/ui/launcher.cpp), from the file's header. */
internal fun LauncherActivity.shaderState(file: File): Pair<ShaderState, Int> {
    val version = if (file.isFile) file.inputStream().use(::cacheVersion) ?: -1 else 0
    if (version == 0) return ShaderState.MISSING to 0
    if (version < BuildConfig.SHADER_CACHE_MIN_VERSION || version > BuildConfig.SHADER_CACHE_VERSION) {
        return ShaderState.UNKNOWN to version
    }
    // As launcher.cpp ShaderCacheFitFor: a render resolution other than the
    // game's needs format 8 (scaled resolves), unequal width and height 12.
    val (renderW, renderH) = renderPixels()
    val needed = when {
        renderW * 720 != renderH * 1280 -> 12
        renderW != 1280 || renderH != 720 -> 8
        else -> BuildConfig.SHADER_CACHE_MIN_VERSION
    }
    return (if (version < needed) ShaderState.OUTDATED else ShaderState.READY) to version
}

internal fun LauncherActivity.shaderText(state: Pair<ShaderState, Int>): String = when (state.first) {
    ShaderState.READY -> getString(R.string.shaders_ready, Formatter.formatShortFileSize(this, folders.shaderCache(config).length()))
    ShaderState.MISSING -> getString(R.string.shaders_missing)
    ShaderState.OUTDATED -> getString(R.string.shaders_outdated, state.second)
    ShaderState.UNKNOWN -> getString(R.string.shaders_unknown, state.second)
}

/** The version in a cache's header ("MSHC", then a little-endian uint32), or null. */
internal fun LauncherActivity.cacheVersion(input: InputStream): Int? {
    val header = ByteArray(8)
    if (DataInputStream(input).runCatching { readFully(header) }.isFailure) return null
    if (String(header, 0, 4, Charsets.US_ASCII) != "MSHC") return null
    return (header[4].toInt() and 0xff) or ((header[5].toInt() and 0xff) shl 8) or
        ((header[6].toInt() and 0xff) shl 16) or ((header[7].toInt() and 0xff) shl 24)
}

internal fun LauncherActivity.importShaders(uri: Uri) {
    val target = folders.shaderCache(config)
    val version = contentResolver.openInputStream(uri)?.use(::cacheVersion)
    if (version == null || version < BuildConfig.SHADER_CACHE_MIN_VERSION ||
        version > BuildConfig.SHADER_CACHE_VERSION
    ) {
        toast(getString(R.string.shaders_import_failed, uri.lastPathSegment ?: ""))
        return
    }
    try {
        target.parentFile?.mkdirs()
        val temp = File(target.parentFile, target.name + ".import")
        contentResolver.openInputStream(uri)?.use { input ->
            temp.outputStream().use { input.copyTo(it) }
        }
        if (!temp.renameTo(target)) throw IllegalStateException("rename failed")
        toast(getString(R.string.shaders_imported))
    } catch (e: Exception) {
        toast(getString(R.string.shaders_import_failed, e.message ?: ""))
    }
    refresh()
}

/** Starts the build (a stopped one continues unless `fresh`; `update`: only shaders not in the cache). */
internal fun LauncherActivity.buildShaders(fresh: Boolean, update: Boolean = false, requestedOnly: Boolean = false) {
    if (!filesReady()) return
    if (IsoExtractService.status.state == JobState.RUNNING) {
        toast(IsoExtractService.statusText(this, IsoExtractService.status))
        return
    }
    val game = gameFolder()
    if (game == null || !gameFound()) {
        toast(getString(R.string.game_needed))
        return
    }
    if (!game.absolutePath.startsWith(folders.root.absolutePath) && !StorageAccess.granted(this)) {
        choose(pickGame)
        return
    }
    // The progress notification (asked once; the build runs without it too).
    if (Build.VERSION.SDK_INT >= 33 &&
        checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
    ) {
        requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
    }
    ShaderBuildService.start(this, game, folders.shaderCache(config), fresh, update, requestedOnly)
}
