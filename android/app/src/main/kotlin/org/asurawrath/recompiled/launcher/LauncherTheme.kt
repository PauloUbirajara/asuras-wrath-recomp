package org.asurawrath.recompiled.launcher

import android.content.Context
import android.util.TypedValue
import androidx.annotation.AttrRes
import androidx.annotation.ColorInt
import androidx.annotation.StringRes
import androidx.annotation.StyleRes
import androidx.core.content.ContextCompat
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.storage.AppFolders

/**
 * How the launcher looks (Settings › System › Theme, launcher.cfg theme=,
 * shared with the desktop's src/ui/launcher_theme.h, which has Dark and
 * Parchment). One implementation per theme; [LauncherThemes.of] picks it by
 * its config name.
 *
 * Its colours: a Palette.* style (themes.xml) setting the lc_* attributes
 * the layouts and [themeColor] read, applied over the activity's theme.
 */
interface LauncherTheme {
    /** launcher.cfg theme= ("dark", "parchment", "light"). */
    val id: String
    @get:StringRes val name: Int
    @get:StyleRes val palette: Int
    /** The parchment image behind the pages and the menu's band texture; else plain colours. */
    val parchment: Boolean
    /**
     * Before Play, the menu beside the page (activity_launcher_split.xml);
     * else the earlier layout, the menu a drawer behind the menu button
     * (Settings › System › Open the menu at start). In game always the drawer.
     */
    val split: Boolean
    /** The logo (white ink) drawn dark, on a light menu side. */
    val darkLogo: Boolean
}

object DarkTheme : LauncherTheme {
    override val id = "dark"
    override val name = R.string.theme_dark
    override val palette = R.style.Palette_Dark
    override val parchment = false
    override val split = true
    override val darkLogo = false
}

/** The earlier look: the parchment pages, the menu in a drawer. */
object ParchmentTheme : LauncherTheme {
    override val id = "parchment"
    override val name = R.string.theme_parchment
    override val palette = R.style.Palette_Parchment
    override val parchment = true
    override val split = false
    override val darkLogo = false
}

object LightTheme : LauncherTheme {
    override val id = "light"
    override val name = R.string.theme_light
    override val palette = R.style.Palette_Light
    override val parchment = false
    override val split = true
    override val darkLogo = true
}

object LauncherThemes {
    /** Settings' order. */
    val ALL: List<LauncherTheme> = listOf(DarkTheme, LightTheme, ParchmentTheme)

    /** The theme with that config name; Parchment (the default) when unknown. */
    fun of(id: String?): LauncherTheme = ALL.firstOrNull { it.id == id } ?: ParchmentTheme

    /** The saved one (launcher.cfg), for an activity about to set its theme. */
    fun saved(context: Context): LauncherTheme =
        of(try { LauncherConfig.load(AppFolders(context).config)["theme"] } catch (e: Exception) { null })
}

/** A theme colour (R.attr.lc_*) as the context's theme has it. */
@ColorInt
fun themeColor(context: Context, @AttrRes attr: Int): Int {
    val value = TypedValue()
    if (!context.theme.resolveAttribute(attr, value, true)) return 0
    return if (value.resourceId != 0) ContextCompat.getColor(context, value.resourceId) else value.data
}
