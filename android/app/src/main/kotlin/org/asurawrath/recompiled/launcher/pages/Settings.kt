package org.asurawrath.recompiled.launcher.pages

import android.net.Uri
import android.os.Build
import android.view.View
import android.widget.Button
import android.widget.CompoundButton
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.TextView
import androidx.appcompat.widget.TooltipCompat
import androidx.core.view.isVisible
import com.google.android.material.chip.Chip
import com.google.android.material.materialswitch.MaterialSwitch
import com.google.android.material.slider.Slider
import com.google.android.material.textfield.MaterialAutoCompleteTextView
import java.io.File
import java.util.Locale
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.input.PadState
import org.asurawrath.recompiled.input.PadStyle
import org.asurawrath.recompiled.services.BackupService
import org.asurawrath.recompiled.services.JobState
import org.asurawrath.recompiled.system.GpuDrivers
import org.asurawrath.recompiled.touch.KenneyTouchSkin
import org.asurawrath.recompiled.touch.TouchSkins
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.QUALITY_LEVELS
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.FPS_UNLIMITED_SLOT
import org.asurawrath.recompiled.launcher.LauncherConfig
import org.asurawrath.recompiled.launcher.LauncherThemes
import org.asurawrath.recompiled.launcher.Translation
import org.asurawrath.recompiled.launcher.themeColor

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Settings --------------------------------------------------------------

/**
 * This screen's width / height (landscape). Wider than the game's 16:9
 * (most phones): Fit fills the height (bars on the sides) and Fill the
 * width (crops the top and bottom); narrower (tablets): the other way.
 */
internal fun LauncherActivity.screenRatio(): Float {
    // maximumWindowMetrics is Android 11+ (minSdk 29: Android 10 throws).
    val (sw, sh) = if (Build.VERSION.SDK_INT >= 30) {
        windowManager.maximumWindowMetrics.bounds.let { it.width() to it.height() }
    } else {
        val m = android.util.DisplayMetrics()
        @Suppress("DEPRECATION")
        windowManager.defaultDisplay.getRealMetrics(m)
        m.widthPixels to m.heightPixels
    }
    return maxOf(sw, sh).toFloat() / maxOf(1, minOf(sw, sh))
}

internal fun LauncherActivity.screenIsWide() = screenRatio() >= 16f / 9f

internal fun LauncherActivity.aspectName(key: String): Int {
    val wide = screenIsWide()
    return when (key) {
        "fill" -> if (wide) R.string.aspect_fit_width else R.string.aspect_fit_height
        "stretch" -> R.string.aspect_stretch_short
        "widescreen" -> R.string.aspect_widescreen_short
        else -> if (wide) R.string.aspect_fit_height else R.string.aspect_fit_width
    }
}

internal fun LauncherActivity.languageName() = config.int("language", 1).let { id ->
    languages.firstOrNull { it.first == id }?.second?.first ?: "English"
}

// The fan translation's credit under the language (Settings › System).
internal fun LauncherActivity.showLanguageCredit() {
    val credit = Translation.of(config.int("language", 1))?.credit ?: 0
    findViewById<TextView>(R.id.language_credit).apply {
        isVisible = credit != 0
        if (credit != 0) setText(credit)
    }
}

internal fun LauncherActivity.setUpSettings() {
    val language = findViewById<MaterialAutoCompleteTextView>(R.id.language)
    // An adapter that never filters: AutoCompleteTextView filters its list by
    // the text it shows (restored on recreate), which left only "English".
    val names = languages.map { it.second.first }
    language.setDropDownBackgroundDrawable(
        android.graphics.drawable.ColorDrawable(themeColor(this, R.attr.lc_field)),
    )
    language.setAdapter(choiceAdapter(names))
    language.setOnItemClickListener { _, _, position, _ ->
        config["language"] = languages[position].first.toString()
        config.save()
        applyLanguage()
        showLanguageCredit()
    }
    showLanguageCredit()
    // The theme: AppCompat recreates the launcher in the new colours.
    findViewById<MaterialAutoCompleteTextView>(R.id.theme).apply {
        setDropDownBackgroundDrawable(
            android.graphics.drawable.ColorDrawable(themeColor(this@setUpSettings, R.attr.lc_field)),
        )
        setAdapter(choiceAdapter(LauncherThemes.ALL.map { getString(it.name) }))
        setText(getString(launcherTheme.name), false)
        setOnItemClickListener { _, _, position, _ ->
            val picked = LauncherThemes.ALL[position]
            if (picked == launcherTheme) return@setOnItemClickListener
            config["theme"] = picked.id
            config.save()
            // Opened again in its colours (and layout), on this page.
            themeChanging = true
            recreate()
        }
    }
    // The drawer layout's (Parchment's) choice: the menu up at the launcher's start.
    findViewById<CompoundButton>(R.id.menu_at_start).apply {
        isVisible = !launcherTheme.split
        isChecked = menuAtStart()
        setOnCheckedChangeListener { _, on ->
            config["menu_at_start"] = if (on) "1" else "0"
            config.save()
        }
    }

    findViewById<Button>(R.id.gpu_driver_choose).setOnClickListener { chooseDriver() }
    findViewById<Button>(R.id.backup_export).setOnClickListener {
        when {
            BackupService.status.state == JobState.RUNNING -> BackupService.stop(this)
            // Always a .zip, the settings alone too (Import still takes an older version's .cfg).
            else -> exportBackupTo.launch("asura_wrath_backup.zip")
        }
    }
    findViewById<Button>(R.id.backup_import).setOnClickListener {
        importSettingsFrom.launch(arrayOf("*/*"))
    }
    setupEnv()
    findViewById<Button>(R.id.gpu_driver_install).setOnClickListener {
        pickDriver.launch(arrayOf("application/zip", "application/octet-stream", "*/*"))
    }
    // The width's % (both axes' unless Separate width and height), the
    // height's, and the switch: as the desktop launcher's sliders, moving
    // one drops a size typed there (render_size).
    findViewById<Slider>(R.id.render_scale).addOnChangeListener { _, value, fromUser ->
        if (fromUser && !binding) {
            config["render_scale"] = value.toInt().toString()
            config.remove("render_size")
            save()
        }
    }
    findViewById<Slider>(R.id.render_scale_y).addOnChangeListener { _, value, fromUser ->
        if (fromUser && !binding) {
            config["render_scale_y"] = value.toInt().toString()
            config.remove("render_size")
            save()
        }
    }
    findViewById<MaterialSwitch>(R.id.render_scale_separate).setOnCheckedChangeListener { _, checked ->
        if (!binding) {
            config["render_scale_y"] = if (checked) renderPercentX().toString() else "0"
            config.remove("render_size")
            save()
        }
    }
    // Integer scaling: the upscaler and Sharp HUD go unused with it.
    findViewById<MaterialSwitch>(R.id.integer_scaling).setOnCheckedChangeListener { _, checked ->
        if (!binding) {
            config.setBool("integer_scaling", checked)
            save()
            showRenderScale()
        }
    }
    findViewById<Slider>(R.id.sharpness).addOnChangeListener { _, value, fromUser ->
        showSharpness(value.toInt())
        if (fromUser && !binding) {
            config["sharpness"] = value.toInt().toString()
            save()
        }
    }
    // Frame rate limit: the slider (its far end is Unlimited), the chips suggest.
    findViewById<Slider>(R.id.fps_cap).addOnChangeListener { _, value, fromUser ->
        val cap = if (value.toInt() >= FPS_UNLIMITED_SLOT) 0 else value.toInt()
        showFpsCap(cap)
        for ((id, v) in fpsChips) findViewById<Chip>(id).isChecked = v == cap
        if (fromUser && !binding) {
            config["fps_cap"] = cap.toString()
            save()
        }
    }
    // FPS corner, graphics quality, pop-up position, texture
    // resolution: dropdowns (showSettingDropdowns).
    findViewById<Slider>(R.id.toast_size).addOnChangeListener { _, value, fromUser ->
        showToastSize(value.toInt())
        if (fromUser && !binding) {
            config["toast_size"] = value.toInt().toString()
            save()
        }
    }
    findViewById<Slider>(R.id.toast_seconds).addOnChangeListener { _, value, fromUser ->
        showToastSeconds(value)
        if (fromUser && !binding) {
            config["toast_seconds"] = String.format(Locale.ROOT, "%.1f", value)
            save()
        }
    }
    // In game: the game shows one when it comes back (asura_wrath_app.h OnMenuClosed).
    findViewById<Button>(R.id.toast_example).setOnClickListener {
        File(folders.root, ".toast_example").writeText("1\n")
        resume()
    }
    findViewById<Slider>(R.id.screen_padding).addOnChangeListener { _, value, fromUser ->
        showScreenPadding(value.toInt())
        if (fromUser && !binding) {
            config["screen_padding"] = value.toInt().toString()
            save()
        }
    }
    // Field of view and camera shake (game/camera.h): percent of the game's, in game too.
    findViewById<Slider>(R.id.fov).addOnChangeListener { _, value, fromUser ->
        showFov(value.toInt())
        if (fromUser && !binding) {
            config["fov"] = value.toInt().toString()
            save()
        }
    }
    findViewById<Slider>(R.id.camera_shake).addOnChangeListener { _, value, fromUser ->
        showCameraShake(value.toInt())
        if (fromUser && !binding) {
            config["camera_shake"] = value.toInt().toString()
            save()
        }
    }
    // Wide screens: a radio list, each option with its ⓘ (tap: the tooltip).
    for ((key, ids) in aspectRows) {
        findViewById<RadioButton>(ids.first).setOnClickListener {
            config["aspect"] = key
            save()
        }
        findViewById<View>(ids.second).apply {
            TooltipCompat.setTooltipText(this, contentDescription)
            setOnClickListener { performLongClick() }
        }
    }
    for ((id, name) in turboChips) {
        findViewById<CompoundButton>(id).setOnCheckedChangeListener { _, checked ->
            if (binding) return@setOnCheckedChangeListener
            val set = turboSet().toMutableSet()
            if (checked) set.add(name) else set.remove(name)
            // In PadState.NAMES order, as the native launcher writes it.
            config["turbo"] = PadState.NAMES.filter { it in set }.joinToString(",")
            save()
        }
    }
    for ((id, key) in switches) {
        findViewById<MaterialSwitch>(id).setOnCheckedChangeListener { _, checked ->
            if (!binding) {
                config.setBool(key, checked)
                save()
            }
        }
    }
    // This screen's shape, for Wide screens: the names and tooltips follow it.
    val ratio = screenRatio()
    findViewById<TextView>(R.id.aspect_screen).text =
        getString(R.string.aspect_screen, String.format(Locale.ROOT, "%.2f", ratio))
    val wide = ratio >= 16f / 9f
    findViewById<RadioButton>(R.id.aspect_fit).setText(aspectName("fit"))
    findViewById<RadioButton>(R.id.aspect_fill).setText(aspectName("fill"))
    for ((id, text) in listOf(R.id.aspect_fit_info to (if (wide) R.string.aspect_fit else R.string.aspect_fit_tall),
                              R.id.aspect_fill_info to (if (wide) R.string.aspect_fill else R.string.aspect_fill_tall))) {
        findViewById<View>(id).apply {
            contentDescription = getString(text)
            TooltipCompat.setTooltipText(this, contentDescription)
        }
    }
}

internal fun LauncherActivity.turboSet(): Set<String> =
    (config["turbo"] ?: "").split(',').map { it.trim().lowercase() }.filter { it.isNotEmpty() }.toSet()

/** The Touch layout line: as it comes, or how many are moved or resized. */
/** Skin: Kenney's for the family (the default), either family's, then the player's; its art below. */
internal fun LauncherActivity.showTouchSkin() {
    val installed = TouchSkins.installed(this)
    val chosen = config["touch_skin"].orEmpty().takeIf { id ->
        id == TouchSkins.KENNEY_XBOX || id == TouchSkins.KENNEY_PLAYSTATION || installed.any { it.id == id }
    } ?: TouchSkins.AUTO
    fun pick(id: String) {
        if (id == TouchSkins.AUTO) config.remove("touch_skin") else config["touch_skin"] = id
        save()
    }
    val choices = ArrayList<Pair<String, String>>()
    choices += TouchSkins.AUTO to getString(R.string.touch_skin_auto)
    for (style in listOf(PadStyle.XboxPadStyle, PadStyle.PlayStationPadStyle)) {
        KenneyTouchSkin(style).let { choices += it.id to it.name(this) }
    }
    for (skin in installed) choices += skin.id to skin.name(this)
    showDropdown(R.id.touch_skin_select, choices.map { (id, name) -> name to { pick(id) } },
        choices.first { it.first == chosen }.second)
    findViewById<View>(R.id.touch_skin_delete).isVisible = chosen.startsWith(TouchSkins.CUSTOM_PREFIX)
    // Its art (decoded again only when the skin changed).
    val preview = findViewById<LinearLayout>(R.id.touch_skin_preview)
    val key = chosen + "|" + PadStyle.of(config).title
    if (preview.tag != key) {
        preview.tag = key
        preview.removeAllViews()
        val skin = TouchSkins.of(this, config)
        val size = (40 * resources.displayMetrics.density).toInt()
        for (control in TouchSkins.CONTROLS) {
            val art = skin.bitmap(this, control) ?: continue
            preview.addView(ImageView(this).apply {
                setImageBitmap(art)
                scaleType = ImageView.ScaleType.FIT_CENTER
                contentDescription = control
            }, LinearLayout.LayoutParams(size, size).apply { marginEnd = size / 5 })
        }
    }
}

internal fun LauncherActivity.importTouchSkin(uri: Uri) {
    val name = runCatching { displayName(uri) }.getOrNull()
    Thread {
        val result = try {
            Result.success(TouchSkins.import(this, uri, name))
        } catch (e: TouchSkins.ImportError) {
            Result.failure(e)
        } catch (e: Exception) {
            Result.failure(TouchSkins.ImportError(R.string.touch_skin_unreadable))
        }
        runOnUiThread {
            if (isDestroyed) return@runOnUiThread
            result.onSuccess { skin ->
                config["touch_skin"] = skin.id
                save()
                toast(getString(R.string.touch_skin_added, skin.name(this), skin.controls().size, TouchSkins.CONTROLS.size))
            }.onFailure { e ->
                toast(getString((e as? TouchSkins.ImportError)?.reason ?: R.string.touch_skin_unreadable))
            }
        }
    }.start()
}

internal fun LauncherActivity.touchLayoutSummary(): String {
    val n = (config["touch_layout"] ?: "").split(';').count { it.isNotBlank() }
    return if (n == 0) getString(R.string.touch_layout_default)
    else resources.getQuantityString(R.plurals.touch_layout_changed, n, n)
}

/** The Touch controls line: off, always, or hidden with a controller. */
internal fun LauncherActivity.touchSummary() = getString(when {
    !config.bool("touch_show", true) -> R.string.touch_off
    !config.bool("touch_hide_with_pad", true) -> R.string.touch_on
    else -> R.string.touch_auto
})

internal fun LauncherActivity.qualityName(level: String) = getString(when (level) {
    "off" -> R.string.quality_off; "low" -> R.string.quality_low; "medium" -> R.string.quality_medium
    "ultra" -> R.string.quality_ultra; else -> R.string.quality_high
})

internal fun LauncherActivity.quality(c: LauncherConfig, key: String) =
    c["quality_$key"]?.takeIf { it in QUALITY_LEVELS }
        // Dynamic shadows was an effect before Shadow quality had Off.
        ?: if (key == "shadows" && !c.bool("fx_shadows", true)) "off" else "high"

/** The Graphics line: how many settings and effects differ from the game's. */
internal fun LauncherActivity.graphicsSummary(): String {
    val changed = qualities.count { (key, _) -> quality(config, key) != "high" } +
        switches.count { (_, key) -> key.startsWith("fx_") && !config.bool(key, true) }
    return if (changed == 0) getString(R.string.graphics_default)
    else resources.getQuantityString(R.plurals.graphics_changed, changed, changed)
}

internal fun LauncherActivity.textureResolutionName(key: String) = when (key) {
    "auto" -> getString(R.string.texture_resolution_auto)
    "full" -> getString(R.string.texture_resolution_full)
    "half" -> "1/2"; "quarter" -> "1/4"; else -> "1/8"
}

/** Settings' dropdowns, from launcher.cfg (refresh). */
internal fun LauncherActivity.showSettingDropdowns() {
    fun set(key: String, value: String) {
        config[key] = value
        save()
    }
    // FPS: the slider's suggestions (none checked when the cap is none of them).
    val cap = config.int("fps_cap", 30).coerceIn(0, 999)
    for ((id, value) in fpsChips) findViewById<Chip>(id).apply {
        isChecked = value == cap
        setOnClickListener { set("fps_cap", value.toString()); refresh() }
    }
    // Its corner: top left, top right, bottom left, bottom right (the pop-ups' names).
    val corners = listOf(R.string.toast_pos_0, R.string.toast_pos_2, R.string.toast_pos_5, R.string.toast_pos_7).map(::getString)
    showDropdown(R.id.fps_corner_select,
        corners.mapIndexed { i, name -> name to { set("fps_corner", i.toString()) } },
        corners[config.int("fps_corner", 0).coerceIn(0, 3)])
    // The preset: every level at once, each kept in its setting's range, and
    // the effects it turns off (as graphics_effects.h kGraphicsPresets);
    // Custom when the settings match none. Very low: the lowest levels.
    fun presetLevel(levels: List<String>, preset: String) = when {
        preset in levels -> preset
        QUALITY_LEVELS.indexOf(preset) > QUALITY_LEVELS.indexOf(levels.last()) -> levels.last()
        else -> levels.first()
    }
    val presets = listOf("ultra", "high", "medium", "low", "off")
    val effectsOff = mapOf(
        "medium" to setOf("fx_motion_blur", "fx_ambient_occlusion"),
        "low" to setOf("fx_motion_blur", "fx_ambient_occlusion", "fx_depth_of_field",
            "fx_light_shafts", "fx_lens_flares"),
    )
    val effects = switches.map { it.second }.filter { it.startsWith("fx_") }
    fun effectOn(preset: String, key: String) =
        preset != "off" && key !in effectsOff[preset].orEmpty()
    fun presetName(p: String) = if (p == "off") getString(R.string.quality_very_low) else qualityName(p)
    val preset = presets.firstOrNull { p ->
        qualities.all { (key, levels) -> quality(config, key) == presetLevel(levels, p) } &&
            effects.all { config.bool(it, true) == effectOn(p, it) }
    }
    showDropdown(R.id.graphics_preset_select, presets.map { p ->
        presetName(p) to {
            for ((key, levels) in qualities) config["quality_$key"] = presetLevel(levels, p)
            for (key in effects) config.setBool(key, effectOn(p, key))
            config.remove("fx_shadows")
            save()
        }
    } + listOfNotNull((getString(R.string.quality_custom) to {}).takeIf { preset == null }),
        preset?.let(::presetName) ?: getString(R.string.quality_custom))
    for ((key, levels) in qualities) {
        val current = quality(config, key).takeIf { it in levels } ?: "high"
        showDropdown(qualitySelects.getValue(key), levels.map { level ->
            qualityName(level) to {
                config["quality_$key"] = level
                if (key == "shadows") config.remove("fx_shadows")
                save()
            }
        }, qualityName(current))
    }
    // Achievement pop-ups (game_toast.h ToastOptions); as launcher.cpp:
    // toast_position, or the older toast_corner.
    val positions = (0 until 8).map { getString(toastPositionName(it)) }
    val toastPosition = config.int("toast_position", -1).takeIf { it in 0..7 }
        ?: intArrayOf(0, 2, 5, 7)[config.int("toast_corner", 3).coerceIn(0, 3)]
    showDropdown(R.id.toast_position_select,
        positions.mapIndexed { i, name -> name to { set("toast_position", i.toString()) } }, positions[toastPosition])
    // Upscaler and sharpening (below 100%; as launcher.cpp kUpscalers).
    val upscaler = config["upscaler"]?.let { if (it == "lanczos") "bicubic" else it }?.takeIf { it in upscalers } ?: "bilinear"
    showDropdown(R.id.upscaler_select,
        upscalers.map { k -> upscalerName(k) to { set("upscaler", k) } }, upscalerName(upscaler))
    // Sharpening: RCAS after FSR 1, or NIS's own.
    findViewById<View>(R.id.sharpness_group).visibility =
        if (upscaler == "fsr1" || upscaler == "nis") View.VISIBLE else View.GONE
    findViewById<TextView>(R.id.sharpening_hint).setText(
        if (upscaler == "nis") R.string.sharpening_hint_nis else R.string.sharpening_hint)
    val sharpness = config.int("sharpness", 0).coerceIn(0, 100) / 5 * 5
    findViewById<Slider>(R.id.sharpness).value = sharpness.toFloat()
    showSharpness(sharpness)
    // Texture resolution (read when the game starts).
    val texture = config["texture_resolution"]?.takeIf { it in textureResolutions } ?: "auto"
    showDropdown(R.id.texture_resolution_select,
        textureResolutions.map { k -> textureResolutionName(k) to { set("texture_resolution", k) } },
        textureResolutionName(texture))
}

internal fun LauncherActivity.toastPositionName(i: Int) = when (i) {
    0 -> R.string.toast_pos_0; 1 -> R.string.toast_pos_1; 2 -> R.string.toast_pos_2; 3 -> R.string.toast_pos_3
    4 -> R.string.toast_pos_4; 5 -> R.string.toast_pos_5; 6 -> R.string.toast_pos_6; else -> R.string.toast_pos_7
}

internal fun LauncherActivity.showFov(percent: Int) {
    findViewById<TextView>(R.id.fov_value).text = getString(R.string.percent_value, percent)
}

internal fun LauncherActivity.showCameraShake(percent: Int) {
    findViewById<TextView>(R.id.camera_shake_value).text =
        if (percent == 0) getString(R.string.off) else getString(R.string.percent_value, percent)
}

internal fun LauncherActivity.showToastSize(percent: Int) {
    findViewById<TextView>(R.id.toast_size_value).text = getString(R.string.percent_value, percent)
}

internal fun LauncherActivity.showToastSeconds(seconds: Float) {
    findViewById<TextView>(R.id.toast_seconds_value).text =
        getString(R.string.seconds_value, String.format(Locale.getDefault(), "%.1f", seconds))
}

internal fun LauncherActivity.showScreenPadding(dp: Int) {
    findViewById<TextView>(R.id.screen_padding_value).text =
        if (dp == 0) getString(R.string.off) else getString(R.string.screen_padding_value, dp)
}

internal fun LauncherActivity.showFpsCap(cap: Int) {
    findViewById<TextView>(R.id.fps_cap_value).text = when (cap) {
        0 -> getString(R.string.fps_unlimited)
        30 -> getString(R.string.fps_value_game, cap)
        else -> getString(R.string.fps_value, cap)
    }
}

// Settings › Display › GPU driver (GpuDrivers.kt).
internal fun LauncherActivity.driverLabel(d: GpuDrivers.Driver) =
    listOf(d.name, d.version).filter { it.isNotEmpty() }.joinToString(" ")

internal fun LauncherActivity.currentDriverLabel() =
    drivers.find(config["gpu_driver"])?.let(::driverLabel) ?: getString(R.string.gpu_driver_system)

/** The installed drivers and the phone's own: pick one for the next start, or delete one. */
internal fun LauncherActivity.chooseDriver() {
    val installed = drivers.list()
    val current = config["gpu_driver"] ?: ""
    val labels = listOf(getString(R.string.gpu_driver_system)) + installed.map { d ->
        driverLabel(d) + (if (d.author.isNotEmpty()) " · " + d.author else "")
    }
    var picked = installed.indexOfFirst { it.id == current } + 1  // 0: the phone's
    dialog()
        .setTitle(R.string.gpu_driver)
        .setSingleChoiceItems(labels.toTypedArray(), picked) { _, which -> picked = which }
        .setPositiveButton(R.string.gpu_driver_use) { _, _ ->
            config["gpu_driver"] = if (picked == 0) "" else installed[picked - 1].id
            save()
        }
        .setNeutralButton(R.string.gpu_driver_delete) { _, _ ->
            val driver = installed.getOrNull(picked - 1) ?: return@setNeutralButton
            confirm(R.string.gpu_driver_delete_title, driverLabel(driver), R.string.gpu_driver_delete) {
                drivers.delete(driver.id)
                if (current == driver.id) config["gpu_driver"] = ""
                save()
            }
        }
        .setNegativeButton(R.string.cancel, null)
        .show()
}

/** Unpacks a driver .zip (off the UI thread) and picks it. */
internal fun LauncherActivity.installDriver(uri: Uri) {
    val button = findViewById<Button>(R.id.gpu_driver_install)
    button.isEnabled = false
    Thread {
        val result = runCatching { drivers.install(uri) }
        runOnUiThread {
            button.isEnabled = true
            result.onSuccess { d ->
                config["gpu_driver"] = d.id
                save()
                toast(getString(R.string.gpu_driver_installed, driverLabel(d)))
            }.onFailure { e ->
                toast(getString(R.string.gpu_driver_install_failed, e.message ?: ""))
            }
        }
    }.start()
}

internal fun LauncherActivity.upscalerName(key: String): String = when (key) {
    "nearest" -> getString(R.string.upscaler_nearest)
    "sharp_bilinear" -> getString(R.string.upscaler_sharp_bilinear)
    "bicubic" -> getString(R.string.upscaler_bicubic)
    "fsr1" -> "AMD FSR 1"
    "nis" -> "NVIDIA NIS"
    "sgsr" -> "Snapdragon GSR"
    else -> getString(R.string.upscaler_bilinear)
}

internal fun LauncherActivity.showSharpness(percent: Int) {
    findViewById<TextView>(R.id.sharpness_value).text =
        if (percent == 0) getString(R.string.sharpening_off) else "$percent%"
}

// launcher.cfg's render resolution, as launcher.cpp reads it: render_scale
// (the width's %, or both axes'), render_scale_y (the height's, 0 = the
// width's) and render_size (exact pixels typed in the desktop launcher,
// 0x0 = none), which wins over the %s.
internal fun LauncherActivity.renderPercentX() = config.int("render_scale", 100).coerceIn(5, 400)

internal fun LauncherActivity.renderSeparate() = config.int("render_scale_y", 0) > 0

internal fun LauncherActivity.renderPercentY() =
    if (renderSeparate()) config.int("render_scale_y", 0).coerceIn(5, 400) else renderPercentX()

internal fun LauncherActivity.renderPixels(): Pair<Int, Int> {
    val size = config["render_size"]?.trim()?.split('x')?.mapNotNull { it.toIntOrNull() }
    if (size != null && size.size == 2 && size[0] > 0 && size[1] > 0) {
        return size[0].coerceIn(64, 5120) to size[1].coerceIn(36, 2880)
    }
    return (1280 * renderPercentX() + 50) / 100 to (720 * renderPercentY() + 50) / 100
}

/** "50%", or "50% × 75%" with the width and height apart (the summary). */
internal fun LauncherActivity.renderPercentText(): String {
    val (x, y) = renderPercentX() to renderPercentY()
    return if (x == y) "$x%" else "$x% × $y%"
}

internal fun LauncherActivity.showRenderScale() {
    val percent = renderPercentX()
    val percentY = renderPercentY()
    val separate = renderSeparate()
    val (width, height) = renderPixels()
    // The upscaler enlarges a smaller picture to 1280x720 and the frame to
    // the screen: greyed out when the frame is already as large as the
    // screen (the game runs landscape, full screen).
    val metrics = resources.displayMetrics
    val long = maxOf(metrics.widthPixels, metrics.heightPixels)
    val short = minOf(metrics.widthPixels, metrics.heightPixels)
    // Integer scaling (launcher.cpp's): whole multiples, no upscaler, and
    // Sharp HUD off (the launcher.cpp side forces MANTRA_NATIVE_HUD=0).
    val integer = config.bool("integer_scaling", false)
    val canEnlarge = !integer &&
        (width < 1280 || height < 720 || long >= width + width / 16 || short >= height + height / 16)
    val group = findViewById<View>(R.id.upscaler_group)
    group.alpha = if (canEnlarge) 1f else 0.5f
    (findViewById<View>(R.id.upscaler_select).parent.parent as? View)?.isEnabled = canEnlarge
    findViewById<View>(R.id.upscaler_select).isEnabled = canEnlarge
    findViewById<View>(R.id.sharpness).isEnabled = canEnlarge
    findViewById<TextView>(R.id.upscaler_hint).setText(when {
        integer -> R.string.upscaler_integer
        canEnlarge -> R.string.upscaler_hint
        else -> R.string.upscaler_nothing
    })
    findViewById<View>(R.id.native_hud).isEnabled = !integer
    findViewById<TextView>(R.id.native_hud_hint).setText(
        if (integer) R.string.native_hud_integer else R.string.native_hud_hint)
    findViewById<View>(R.id.render_scale_y_group).visibility = if (separate) View.VISIBLE else View.GONE
    findViewById<TextView>(R.id.render_scale_value).text = when {
        separate -> getString(R.string.render_resolution_width, percent, width)
        percent == 100 && width == 1280 && height == 720 -> getString(R.string.render_resolution_game, percent, width, height)
        else -> getString(R.string.render_resolution_value, percent, width, height)
    }
    findViewById<TextView>(R.id.render_scale_y_value).text =
        getString(R.string.render_resolution_height, percentY, height)
}
