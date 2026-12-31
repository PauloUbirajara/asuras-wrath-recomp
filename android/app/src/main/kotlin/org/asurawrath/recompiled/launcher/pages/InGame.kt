package org.asurawrath.recompiled.launcher.pages

import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import androidx.core.content.ContextCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.core.view.isVisible
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.GameActivity
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Page
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.ENV_PREFIX
import org.asurawrath.recompiled.launcher.LauncherConfig
import org.asurawrath.recompiled.launcher.MenuButton
import org.asurawrath.recompiled.launcher.PanelLayout
import org.asurawrath.recompiled.launcher.themeColor

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- In game (InGameMenuActivity) ------------------------------------------

internal fun LauncherActivity.setOverlay(on: Boolean) {
    overlay = on
    val panel = findViewById<PanelLayout>(R.id.panel)
    panel.setBackgroundColor(if (on) 0 else themeColor(this, R.attr.lc_in_game_panel))
    findViewById<View>(R.id.panel_scroll).visibility = if (on) View.INVISIBLE else View.VISIBLE
    findViewById<View>(R.id.page_title).isVisible = !on
    if (on) {
        findViewById<View>(R.id.crumb_sep).isVisible = false
        findViewById<View>(R.id.section_title).isVisible = false
        for (p in Page.entries) findViewById<MenuButton>(p.menu).current = false
    }
    // Over the dimmed game light, whatever the theme.
    val ink = if (on) getColor(R.color.ink_on_dark) else themeColor(this, R.attr.lc_panel_text)
    ((findViewById<ViewGroup>(R.id.menu_button)).getChildAt(0) as ImageView).imageTintList =
        android.content.res.ColorStateList.valueOf(ink)
    findViewById<Button>(R.id.quit).setTextColor(
        if (on) getColor(R.color.ink_on_dark) else themeColor(this, R.attr.lc_mark))
}

internal fun LauncherActivity.overGame() {
    val dp = resources.displayMetrics.density
    findViewById<View>(R.id.drawer).setBackgroundColor(ContextCompat.getColor(this, R.color.in_game_dim))
    findViewById<View>(R.id.sidebar).setBackgroundColor(themeColor(this, R.attr.lc_in_game_sidebar))
    findViewById<PanelLayout>(R.id.panel).apply {
        plain = true
        setBackgroundColor(themeColor(this@overGame, R.attr.lc_in_game_panel))
        (layoutParams as ViewGroup.MarginLayoutParams).setMargins((16 * dp).toInt(), (12 * dp).toInt(), (16 * dp).toInt(), (12 * dp).toInt())
    }
    hideSystemBars()
}

/**
 * The app's icon on the sidebar's colour, a moment at start. Android's own
 * splash skips the icon when the launch turns the screen (portrait home,
 * landscape launcher): this one shows it whatever the turn.
 */
internal fun LauncherActivity.showSplash() {
    val content = findViewById<ViewGroup>(android.R.id.content)
    val size = (160 * resources.displayMetrics.density).toInt()
    val splash = FrameLayout(this).apply {
        setBackgroundColor(themeColor(this@showSplash, R.attr.lc_sidebar))
        isClickable = true  // nothing under it taps meanwhile
        addView(ImageView(this@showSplash).apply {
            setImageDrawable(ContextCompat.getDrawable(this@showSplash, R.mipmap.ic_launcher))
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }, FrameLayout.LayoutParams(size, size, Gravity.CENTER))
    }
    content.addView(splash, ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
        ViewGroup.LayoutParams.MATCH_PARENT))
    splash.postDelayed({
        splash.animate().alpha(0f).setDuration(250).withEndAction { content.removeView(splash) }.start()
    }, 700)
}

/** In game and before Play: no status or navigation bar, as the game (a swipe shows them). */
internal fun LauncherActivity.hideSystemBars() {
    window.attributes = window.attributes.apply {
        layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
    }
    WindowCompat.setDecorFitsSystemWindows(window, false)
    WindowInsetsControllerCompat(window, window.decorView).apply {
        hide(WindowInsetsCompat.Type.systemBars())
        systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
    }
}

internal fun LauncherActivity.setUpInGame() {
    findViewById<View>(R.id.play).isVisible = false
    findViewById<View>(R.id.debug_run).isVisible = false
    findViewById<View>(R.id.in_game_bar).isVisible = true
    findViewById<View>(R.id.quit).isVisible = true
    findViewById<Button>(R.id.resume).setOnClickListener { resume() }
    findViewById<Button>(R.id.trace).setOnClickListener { traceNextFrame() }
    findViewById<Button>(R.id.restart).setOnClickListener {
        confirm(R.string.restart_title, getString(R.string.progress_lost), R.string.restart) { restartGame() }
    }
    findViewById<Button>(R.id.quit).setOnClickListener {
        confirm(R.string.quit_title, getString(R.string.progress_lost), R.string.quit) { endGame() }
    }
}

internal fun LauncherActivity.confirm(title: Int, text: String, yes: Int, action: () -> Unit) {
    dialog()
        .setTitle(title)
        .setMessage(text)
        .setPositiveButton(yes) { _, _ -> action() }
        .setNegativeButton(R.string.cancel, null)
        .show()
}

// As the desktop's NeedsRestart (no_letterbox included), and the game folder and language the
// game runs with: these apply at the next start.
internal fun LauncherActivity.restartNeeded(): Boolean {
    val start = GameActivity.startConfig ?: return false
    fun fill(c: LauncherConfig) = c["aspect"] == "fill"
    // Sharp HUD as the game uses it: integer scaling turns it off (it applies live itself).
    fun sharpHud(c: LauncherConfig) = c.bool("native_hud", true) && !c.bool("integer_scaling", false)
    return fill(start) != fill(config) ||
        start.int("language", 1) != config.int("language", 1) ||
        (start["game_data"] ?: "") != (config["game_data"] ?: "") ||
        (start["gpu_driver"] ?: "") != (config["gpu_driver"] ?: "") ||
        start.bool("no_letterbox", false) != config.bool("no_letterbox", false) ||
        start.bool("smooth_cutscenes", true) != config.bool("smooth_cutscenes", true) ||
        (start["pad_backend"] == "sdl") != (config["pad_backend"] == "sdl") ||
        start.bool("native_video", true) != config.bool("native_video", true) ||
        sharpHud(start) != sharpHud(config) ||
        start.bool("msaa", true) != config.bool("msaa", true) ||
        start.bool("no_compression", false) != config.bool("no_compression", false) ||
        start.withPrefix(ENV_PREFIX).toMap() != config.withPrefix(ENV_PREFIX).toMap() ||
        switches.any { (_, key) ->
            key.startsWith("fx_") && start.bool(key, true) != config.bool(key, true)
        } ||
        qualities.any { (key, _) -> quality(start, key) != quality(config, key) }
}

/** Back to the game (it reloads launcher.cfg: asura_wrath_app.h OnMenuClosed). */
internal fun LauncherActivity.resume() {
    if (!restartNeeded()) {
        finish()
        return
    }
    dialog()
        .setTitle(R.string.restart_title)
        .setMessage(getString(R.string.restart_needed) + "\n\n" + getString(R.string.progress_lost))
        .setPositiveButton(R.string.restart) { _, _ -> restartGame() }
        .setNegativeButton(R.string.later) { _, _ -> finish() }
        .show()
}

// As platform_android.cpp ReplaceProcess: a note for LauncherActivity,
// which starts the game again once this process ends.
internal fun LauncherActivity.restartGame() {
    folders.restartRequest.writeText("game\n")
    endGame()
}

/**
 * Ends the game's process (this menu's too), back to the launcher. Both
 * activities finish first: Android would otherwise bring the game back
 * (an activity whose process died is recreated when it's on top), and
 * SDL's own finish waits for a game that is paused under this menu.
 */
internal fun LauncherActivity.endGame() {
    GameActivity.current?.finish()
    finish()
    android.os.Process.killProcess(android.os.Process.myPid())
}
