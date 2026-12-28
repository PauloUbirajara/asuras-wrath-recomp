package org.asurawrath.recompiled.launcher.pages

import android.text.format.DateFormat
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.ContextCompat
import androidx.core.view.isVisible
import com.google.android.material.progressindicator.LinearProgressIndicator
import java.io.File
import kotlin.math.max
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.Achievements
import org.asurawrath.recompiled.storage.SaveSlots
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.themeColor

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Achievements ----------------------------------------------------------

// As LauncherDialog::DrawAchievements (its list view): the count, a
// filter, then icon, name, description, date.
internal fun LauncherActivity.refreshAchievements() {
    val files = folders.files(config)
    // Several saves: whose unlocks (the one in use, or one waiting in the list).
    val slots = SaveSlots.list(files)
    val chosen = slots.firstOrNull { !it.active && it.id == achievementsSlot }
    if (chosen == null) achievementsSlot = ""
    findViewById<ViewGroup>(R.id.achievements_slots).apply {
        isVisible = slots.size > 1
        if (slots.size > 1) slotChooser(this, slots, achievementsSlot) { achievementsSlot = it; refreshAchievements() }
    }
    val all = Achievements.load(files, chosen?.achievements)
    val list = findViewById<LinearLayout>(R.id.achievements_list)
    list.removeAllViews()
    val summary = findViewById<TextView>(R.id.achievements_summary)
    val bar = findViewById<LinearProgressIndicator>(R.id.achievements_bar)
    val filter = findViewById<View>(R.id.achievements_controls)
    if (all.isEmpty()) {
        summary.text = getString(if (!gameFound()) R.string.achievements_no_game else R.string.achievements_missing)
        bar.isVisible = false
        filter.isVisible = false
        return
    }
    bar.isVisible = true
    filter.isVisible = true
    val unlocked = all.filter { it.unlocked }
    summary.text = getString(R.string.achievements_summary, unlocked.size, all.size)
    bar.max = all.size
    bar.progress = unlocked.size
    if (Achievements.cachedLanguage(files) != language()) {
        list.addView(hint(getString(R.string.achievements_language)))
    }
    // All, Unlocked, Locked: a dropdown.
    val filters = listOf(R.string.filter_all, R.string.filter_unlocked, R.string.filter_locked).map(::getString)
    showDropdown(R.id.achievements_filter_select,
        filters.mapIndexed { i, name -> name to { achievementsFilter = i; refreshAchievements() } },
        filters[achievementsFilter])
    val shown = when (achievementsFilter) {
        1 -> unlocked
        2 -> all.filter { !it.unlocked }
        else -> all
    }
    val dp = resources.displayMetrics.density
    val grey = android.graphics.ColorMatrixColorFilter(android.graphics.ColorMatrix().apply { setSaturation(0f) })
    fun icon(a: Achievements.Achievement, size: Int) = ImageView(this).apply {
        setImageBitmap(iconCache.getOrPut(a.icon.path) { android.graphics.BitmapFactory.decodeFile(a.icon.path) })
        if (!a.unlocked) {
            colorFilter = grey
            imageAlpha = 140
        }
        importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        layoutParams = LinearLayout.LayoutParams(size, size)
    }
    if (config["achievements_view"] == "grid") {
        // As the desktop's grid: icon on top, then name, description,
        // date; as many ~160dp columns as fit, each row as tall as its
        // tallest card.
        val gap = (10 * dp).toInt()
        val widthDp = screenWidthDp - 32  // the page's margins
        val columns = maxOf(2, (widthDp + 10) / (160 + 10))
        for (first in shown.indices step columns) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                isBaselineAligned = false
            }
            for (i in first until first + columns) {
                val a = shown.getOrNull(i)
                val lp = LinearLayout.LayoutParams(0, -1, 1f).apply { if (i > first) marginStart = gap }
                if (a == null) {
                    row.addView(android.widget.Space(this), lp)
                    continue
                }
                val card = LinearLayout(this).apply {
                    orientation = LinearLayout.VERTICAL
                    gravity = android.view.Gravity.CENTER_HORIZONTAL
                    background = ContextCompat.getDrawable(context, R.drawable.row_background)
                    setPadding((10 * dp).toInt(), (12 * dp).toInt(), (10 * dp).toInt(), (12 * dp).toInt())
                    if (!a.unlocked) alpha = 0.8f
                }
                card.addView(icon(a, (72 * dp).toInt()).apply {
                    (layoutParams as LinearLayout.LayoutParams).bottomMargin = (8 * dp).toInt()
                })
                card.addView(TextView(this).apply {
                    setTextAppearance(R.style.Text_Paper_RowTitle)
                    gravity = android.view.Gravity.CENTER_HORIZONTAL
                    text = a.name
                    if (!a.unlocked) setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
                })
                card.addView(TextView(this).apply {
                    setTextAppearance(R.style.Text_Paper_Body)
                    gravity = android.view.Gravity.CENTER_HORIZONTAL
                    text = if (a.unlocked) a.description else a.lockedDescription
                    if (!a.unlocked) setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
                })
                a.unlockedMillis?.let { ms ->
                    card.addView(TextView(this).apply {
                        setTextAppearance(R.style.Text_Paper_Hint)
                        gravity = android.view.Gravity.CENTER_HORIZONTAL
                        setPadding(0, (6 * dp).toInt(), 0, 0)
                        text = DateFormat.getDateFormat(context).format(ms)
                    })
                }
                row.addView(card, lp)
            }
            list.addView(row)
        }
        addResetAchievements(list, unlocked.isNotEmpty(), chosen?.achievements)
        LauncherArt.applyFonts(list)
        return
    }
    for (a in shown) {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            background = ContextCompat.getDrawable(context, R.drawable.row_background)
            setPadding((10 * dp).toInt(), (10 * dp).toInt(), (12 * dp).toInt(), (10 * dp).toInt())
        }
        row.addView(icon(a, (56 * dp).toInt()).apply {
            (layoutParams as LinearLayout.LayoutParams).marginEnd = (12 * dp).toInt()
        })
        val text = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, -2, 1f)
        }
        text.addView(TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_RowTitle)
            this.text = a.name
            if (!a.unlocked) setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
        })
        text.addView(TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_Body)
            this.text = if (a.unlocked) a.description else a.lockedDescription
            if (!a.unlocked) setTextColor(themeColor(context, R.attr.lc_panel_text_dim))
        })
        a.unlockedMillis?.let { ms ->
            text.addView(TextView(this).apply {
                setTextAppearance(R.style.Text_Paper_Hint)
                this.text = DateFormat.getDateFormat(context).format(ms)
            })
        }
        row.addView(text)
        if (!a.unlocked) row.alpha = 0.8f
        list.addView(row)
    }
    addResetAchievements(list, unlocked.isNotEmpty(), chosen?.achievements)
    LauncherArt.applyFonts(list)
}

/**
 * Under the list, as the desktop's: Reset achievements... locks them all
 * again in the launcher's record (the save's progress stays). Not over
 * the running game: it keeps its unlocks and would write them back.
 */
internal fun LauncherActivity.addResetAchievements(list: LinearLayout, anyUnlocked: Boolean, slotFile: File?) {
    if (!anyUnlocked) return
    val box = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(0, (8 * resources.displayMetrics.density).toInt(), 0, 0)
    }
    box.addView(Button(this, null, 0, R.style.Widget_Paper_Button).apply {
        setText(R.string.achievements_reset)
        isEnabled = !inGame
        setOnClickListener {
            dialog()
                .setTitle(R.string.achievements_reset_title)
                .setMessage(R.string.achievements_reset_text)
                .setPositiveButton(R.string.reset) { _, _ ->
                    val failed = Achievements.reset(folders.files(config), slotFile)
                    toast(if (failed == null) getString(R.string.achievements_reset_done)
                          else getString(R.string.achievements_reset_failed, failed))
                    refreshAchievements()
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
        }
    }, LinearLayout.LayoutParams(-2, -2))
    box.addView(hint(getString(if (inGame) R.string.achievements_reset_in_game else R.string.achievements_reset_hint)))
    list.addView(box)
}
