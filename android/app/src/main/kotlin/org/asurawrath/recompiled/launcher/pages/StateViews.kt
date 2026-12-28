package org.asurawrath.recompiled.launcher.pages

import android.view.View
import android.widget.Button
import android.widget.CompoundButton
import android.widget.RadioButton
import android.widget.TextView
import androidx.core.view.isVisible
import com.google.android.material.materialswitch.MaterialSwitch
import com.google.android.material.slider.Slider
import com.google.android.material.textfield.MaterialAutoCompleteTextView
import kotlin.math.roundToInt
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.input.PadState
import org.asurawrath.recompiled.services.IsoExtractService
import org.asurawrath.recompiled.services.ShaderBuildService
import org.asurawrath.recompiled.touch.TouchControlsView
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Page
import org.asurawrath.recompiled.launcher.LauncherActivity.ShaderState
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.FPS_UNLIMITED_SLOT
import org.asurawrath.recompiled.launcher.themeColor

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- State -> views --------------------------------------------------------

internal fun LauncherActivity.save() {
    config.save()
    refresh()
}

internal fun LauncherActivity.refresh() {
    binding = true
    try {
        refreshGame()
        refreshShaders()
        refreshFiles()

        findViewById<MaterialAutoCompleteTextView>(R.id.language).setText(languageName(), false)
        // The sliders step 5%: a typed size's % shows rounded.
        findViewById<Slider>(R.id.render_scale).value = ((renderPercentX() + 2) / 5 * 5).coerceIn(5, 400).toFloat()
        findViewById<Slider>(R.id.render_scale_y).value = ((renderPercentY() + 2) / 5 * 5).coerceIn(5, 400).toFloat()
        findViewById<MaterialSwitch>(R.id.render_scale_separate).isChecked = renderSeparate()
        findViewById<MaterialSwitch>(R.id.integer_scaling).isChecked = config.bool("integer_scaling", false)
        showRenderScale()
        findViewById<TextView>(R.id.gpu_driver_value).text = currentDriverLabel()
        showBackAndPrompts()
        showButtonNames()
        val vibration = config.int("vibration", 100).coerceIn(0, 200) / 10 * 10
        findViewById<Slider>(R.id.vibration).value = vibration.toFloat()
        showVibration(vibration)
        findViewById<Slider>(R.id.deadzone_left).value = percent(config.double("deadzone_left")).coerceIn(0, 50).toFloat()
        findViewById<Slider>(R.id.deadzone_right).value = percent(config.double("deadzone_right")).coerceIn(0, 50).toFloat()
        showDeadzones()
        val cap = config.int("fps_cap", 30).coerceIn(0, 999)
        findViewById<Slider>(R.id.fps_cap).value =
            if (cap == 0) FPS_UNLIMITED_SLOT.toFloat() else cap.coerceAtLeast(15).toFloat()
        showFpsCap(cap)
        showSettingDropdowns()
        findViewById<View>(R.id.fps_corner).isVisible = config.bool("show_fps", false)
        findViewById<TextView>(R.id.touch_layout_state).text = touchLayoutSummary()
        showTouchSkin()
        findViewById<View>(R.id.touch_layout_default).isEnabled =
            TouchControlsView.LAYOUT_KEYS.any { !config[it].isNullOrEmpty() }
        remap.show()
        val touchShown = config.bool("touch_show", true)
        findViewById<View>(R.id.touch_hide_with_pad).isEnabled = touchShown
        // With the controller's name: what hides them, if it isn't one.
        findViewById<TextView>(R.id.touch_status).text = PadState.connectedPad()?.let {
            getString(R.string.touch_status_pad) + " (" + it.name + ")"
        } ?: getString(R.string.touch_status_none)
        findViewById<View>(R.id.touch_options).alpha = if (touchShown) 1f else 0.5f
        val padding = config.int("screen_padding", 0).coerceIn(0, 64) / 4 * 4
        // 140% on phones.
        val toastSize = (config.int("toast_size", 140) + 5) / 10 * 10
        findViewById<Slider>(R.id.toast_size).value = toastSize.coerceIn(50, 250).toFloat()
        showToastSize(toastSize.coerceIn(50, 250))
        val toastSeconds = ((config["toast_seconds"]?.toFloatOrNull() ?: 4.5f) * 2).roundToInt() / 2f
        findViewById<Slider>(R.id.toast_seconds).value = toastSeconds.coerceIn(1f, 15f)
        showToastSeconds(toastSeconds.coerceIn(1f, 15f))
        val toastsOn = config.bool("toasts", true)
        findViewById<View>(R.id.toast_options).alpha = if (toastsOn) 1f else 0.5f
        findViewById<Button>(R.id.toast_example).isEnabled = inGame
        findViewById<TextView>(R.id.toast_example_hint).isVisible = !inGame
        findViewById<Slider>(R.id.screen_padding).value = padding.toFloat()
        showScreenPadding(padding)
        val aspect = config["aspect"]?.takeIf { it in aspectRows } ?: "widescreen"
        for ((key, ids) in aspectRows) findViewById<RadioButton>(ids.first).isChecked = key == aspect
        findViewById<View>(R.id.widescreen_options).isVisible = aspect == "widescreen"
        // As launcher.cpp kHudAreas; 16:9 when unset.
        val hudAreas = listOf("auto", "4:3", "16:9", "16:10", "21:9", "32:9")
        fun hudAreaName(key: String) = if (key == "auto") getString(R.string.hud_area_window) else key
        val hudArea = config["hud_area"]?.takeIf { it in hudAreas } ?: "16:9"
        showDropdown(R.id.hud_area_select, hudAreas.map { key ->
            hudAreaName(key) to {
                config["hud_area"] = key
                save()
            }
        }, hudAreaName(hudArea))
        // As launcher.cpp kMovieSides; black when unset.
        val movieSides = listOf(
            "black" to R.string.movie_sides_black,
            "fill" to (if (screenIsWide()) R.string.movie_sides_fill else R.string.movie_sides_fill_tall),
            "stretch" to R.string.aspect_stretch,
            "blur" to R.string.movie_sides_blur,
        )
        val sides = config["movie_sides"]?.takeIf { s -> movieSides.any { it.first == s } } ?: "blur"
        showDropdown(R.id.movie_sides_select, movieSides.map { (key, name) ->
            getString(name) to {
                config["movie_sides"] = key
                save()
            }
        }, getString(movieSides.first { it.first == sides }.second))
        // As launcher.cpp: 50-200 and 0-100, here in steps of 5.
        val fov = (config.int("fov", 100).coerceIn(50, 200) + 2) / 5 * 5
        findViewById<Slider>(R.id.fov).value = fov.toFloat()
        showFov(fov)
        val shake = (config.int("camera_shake", 100).coerceIn(0, 100) + 2) / 5 * 5
        findViewById<Slider>(R.id.camera_shake).value = shake.toFloat()
        showCameraShake(shake)
        for ((id, key) in switches) {
            findViewById<MaterialSwitch>(id).isChecked = config.bool(key, switchDefaults.getValue(key))
        }
        val turbo = turboSet()
        for ((id, name) in turboChips) findViewById<CompoundButton>(id).isChecked = name in turbo
        val shown = section
        when {
            shown == null -> if (page.sections.isNotEmpty()) showList() else if (page == Page.ACHIEVEMENTS) refreshAchievements()
            shown.refreshOnBind -> shown.refresh(this)
        }
    } finally {
        binding = false
    }
}

internal fun LauncherActivity.refreshFiles() {
    findViewById<TextView>(R.id.files_path).text =
        if (filesChosen()) folders.files(config).absolutePath else getString(R.string.game_not_chosen)
    val status = findViewById<TextView>(R.id.files_status)
    status.isVisible = !filesChosen()
    status.text = getString(R.string.files_required)
    status.setTextColor(themeColor(this, R.attr.lc_bad))
    findViewById<Button>(R.id.files_scan).isVisible = filesChosen()
}

internal fun LauncherActivity.refreshGame() {
    val game = gameFolder()
    val path = findViewById<TextView>(R.id.game_path)
    val status = findViewById<TextView>(R.id.game_status)
    path.text = game?.absolutePath ?: getString(R.string.game_not_chosen)
    val found = gameFound()
    status.isVisible = game != null
    status.text = getString(if (found) R.string.game_found else R.string.game_missing)
    status.setTextColor(themeColor(this, if (found) R.attr.lc_good else R.attr.lc_bad))
}

internal fun LauncherActivity.refreshShaders() {
    showShaderBuild(ShaderBuildService.status)
    showIsoExtract(IsoExtractService.status)
    val cache = folders.shaderCache(config)
    val state = shaderState(cache)
    val status = findViewById<TextView>(R.id.shaders_status)
    status.text = shaderText(state)
    status.setTextColor(themeColor(this, if (state.first == ShaderState.READY) R.attr.lc_good else R.attr.lc_bad))
    findViewById<TextView>(R.id.shaders_path).text = cache.absolutePath
    // As the desktop sidebar: what is missing, above Play (and a dot on
    // the menu button when the sidebar is a drawer). Tapping it goes there.
    val text = when {
        !filesChosen() -> getString(R.string.notice_files)
        !gameFound() -> getString(R.string.notice_game)
        state.first != ShaderState.READY -> getString(R.string.notice_shaders)
        else -> null
    }
    val notice = findViewById<TextView>(R.id.play_notice)
    notice.isVisible = text != null && !inGame
    notice.text = text
    findViewById<View>(R.id.menu_notice).isVisible = text != null && drawer != null && !inGame
}
