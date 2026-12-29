package org.asurawrath.recompiled.launcher.pages

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import org.asurawrath.recompiled.BuildConfig
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.system.DeviceInfo
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherArt

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- About -----------------------------------------------------------------

internal fun LauncherActivity.setUpAbout() {
    // Game data › Shaders: the latest release, with the shader cache to download.
    findViewById<TextView>(R.id.shaders_releases).apply {
        paint.isUnderlineText = true
        setOnClickListener {
            runCatching {
                startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(BuildConfig.REPOSITORY_URL + "/releases/latest")))
            }
        }
    }
    findViewById<TextView>(R.id.about_repository).apply {
        text = BuildConfig.REPOSITORY_URL
        paint.isUnderlineText = true
        setOnClickListener {
            runCatching { startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(BuildConfig.REPOSITORY_URL))) }
        }
    }
    val build = findViewById<LinearLayout>(R.id.about_build)
    build.addView(labelled(getString(R.string.about_version_label),
        BuildConfig.GIT_VERSION.ifEmpty { BuildConfig.VERSION_NAME }))
    build.addView(labelled(getString(R.string.about_built), BuildConfig.BUILD_DATE))
    build.addView(labelled(getString(R.string.about_shader_format), BuildConfig.SHADER_CACHE_VERSION.toString()))
    val device = findViewById<LinearLayout>(R.id.about_device)
    for (row in DeviceInfo.rows(this)) device.addView(labelled(getString(row.label), row.value))
    LauncherArt.applyFonts(build)
    LauncherArt.applyFonts(device)
    findViewById<Button>(R.id.about_copy).setOnClickListener {
        val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        clipboard.setPrimaryClip(ClipData.newPlainText(getString(R.string.app_name), DeviceInfo.copyText(this)))
        findViewById<TextView>(R.id.about_copy_note).setText(R.string.about_copied)
    }
}
