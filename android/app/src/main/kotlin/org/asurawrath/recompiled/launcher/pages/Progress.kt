package org.asurawrath.recompiled.launcher.pages

import android.util.Log
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.ContextCompat
import com.google.android.material.progressindicator.LinearProgressIndicator
import java.io.File
import kotlin.math.max
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.Dlc
import org.asurawrath.recompiled.game.GameProgress
import org.asurawrath.recompiled.storage.SaveSlots
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Section
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.picturesTried
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.themeColor

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Game data › Progress --------------------------------------------------

internal fun LauncherActivity.language() = config.int("language", 1)

internal fun LauncherActivity.episodes(): List<GameProgress.Episode> =
    gameFolder()?.takeIf { gameFound() }?.let { GameProgress.episodes(it, language()) } ?: emptyList()

/** The progress of the slot chosen in Saves (progressSlot), else the one in use. */
internal fun LauncherActivity.shownProgress(): GameProgress.Summary? {
    val slots = SaveSlots.list(folders.files(config))
    val slot = slots.firstOrNull { if (progressSlot.isEmpty()) it.active else it.id == progressSlot }
        ?: slots.firstOrNull { it.active }.also { progressSlot = "" }
    return slot?.save?.takeIf(File::isFile)?.let(GameProgress::readSave)
}

// The hidden True Episode 18 (18_B) only counts once it is reached.
internal fun LauncherActivity.episodeCount(progress: GameProgress.Summary, episodes: List<GameProgress.Episode>): Pair<Int, Int> {
    var total = 0
    var cleared = 0
    for (e in episodes) {
        val r = progress.stories.firstOrNull { it.id == e.id }
        if (e.number.endsWith("_B") && r?.reached != true) continue
        total++
        if (r?.cleared == true) cleared++
    }
    return cleared to total
}

// As LauncherDialog::DrawStory: the totals, then the episodes reached so
// far (later titles are spoilers) with their best rank per difficulty.
internal fun LauncherActivity.refreshProgress() {
    extractPictures()
    val list = findViewById<LinearLayout>(R.id.progress_list)
    list.removeAllViews()
    // Several saves with a story: which one (the one in use, or one waiting in the list).
    val withStory = SaveSlots.list(folders.files(config)).filter { it.save.isFile && GameProgress.readSave(it.save) != null }
    val progress = shownProgress()
    if (withStory.size > 1) {
        list.addView(android.widget.FrameLayout(this).apply {
            slotChooser(this, withStory, progressSlot) { progressSlot = it; refreshProgress() }
        })
    }
    if (progress == null) {
        list.addView(body(getString(R.string.saves_none)))
        LauncherArt.applyFonts(list)
        return
    }
    val dp = resources.displayMetrics.density
    val episodes = episodes()
    val difficulties = arrayOf(R.string.easy, R.string.normal, R.string.hard)
    val (cleared, total) = episodeCount(progress, episodes)
    if (total > 0) {
        list.addView(labelled(getString(R.string.episodes), getString(R.string.episodes_cleared, cleared, total)))
        list.addView(LinearProgressIndicator(this).apply {
            this.max = total
            this.progress = cleared
            trackThickness = (8 * dp).toInt()
            trackColor = themeColor(context, R.attr.lc_field)
            setIndicatorColor(themeColor(context, R.attr.lc_mark))
            setPadding(0, (6 * dp).toInt(), 0, 0)
        })
    }
    if (progress.difficulty >= 0) {
        list.addView(labelled(getString(R.string.difficulty), getString(difficulties[progress.difficulty])))
    }
    list.addView(labelled(getString(R.string.battle_points), progress.battlePoints.toString()))
    list.addView(labelled(getString(R.string.enemies_defeated), progress.enemiesDefeated.toString()))
    if (episodes.isEmpty()) {
        list.addView(hint(getString(R.string.episodes_no_game)))
        LauncherArt.applyFonts(list)
        return
    }
    fun ranks(r: GameProgress.StoryRecord) = (0 until GameProgress.DIFFICULTIES).joinToString("   ") { d ->
        getString(difficulties[d]) + " " + r.rank[d].ifEmpty { "–" }
    }
    // As the desktop's cards: the episode's round picture on the left
    // (extracted by the game at start; none until then), larger on a wide
    // screen; the number and title, then the rank on each difficulty.
    val files = folders.files(config)
    val wide = screenWidthDp >= 600
    val pictureSize = ((if (wide) 76 else 60) * dp).toInt()
    val pictures = GameProgress.picturesDir(this)
    fun episodeRow(id: Int, number: String, title: String, r: GameProgress.StoryRecord) =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = android.view.Gravity.CENTER_VERTICAL
            background = ContextCompat.getDrawable(context, R.drawable.row_background)
            val pad = ((if (wide) 10 else 8) * dp).toInt()
            setPadding(pad, pad, (14 * dp).toInt(), pad)
            layoutParams = LinearLayout.LayoutParams(-1, -2).apply { topMargin = (8 * dp).toInt() }
            alpha = if (r.cleared) 1f else 0.75f
            GameProgress.picture(pictures, id)?.let { picture ->
                addView(ImageView(context).apply {
                    layoutParams = LinearLayout.LayoutParams(pictureSize, pictureSize).apply {
                        marginEnd = ((if (wide) 14 else 10) * dp).toInt()
                    }
                    scaleType = ImageView.ScaleType.FIT_CENTER
                    setImageBitmap(picture)
                    if (!r.cleared) imageAlpha = 153
                    importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
                })
            }
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(0, -2, 1f)
                addView(TextView(context).apply {
                    setTextAppearance(R.style.Text_Paper_RowTitle)
                    text = if (title.isEmpty()) number else "$number · $title"
                })
                addView(TextView(context).apply { setTextAppearance(R.style.Text_Paper_Hint); text = ranks(r) })
            })
        }
    val roman = arrayOf("", "I", "II", "III", "IV")
    var part = 0
    for (e in episodes) {
        val r = progress.stories.firstOrNull { it.id == e.id } ?: continue
        if (!r.reached) continue
        if (e.part != part) {
            part = e.part
            list.addView(TextView(this).apply {
                setTextAppearance(R.style.Text_Paper_Heading)
                text = getString(R.string.part, roman.getOrElse(part) { "" })
                setPadding(0, (14 * dp).toInt(), 0, 0)
            })
        }
        var number = getString(R.string.episode, e.number.substringBefore('_'))
        if (e.number.endsWith("_B")) number += " (" + getString(R.string.true_episode) + ")"
        list.addView(episodeRow(e.id, number, e.title, r))
    }
    // Episodes that aren't in the main list (downloadable ones), once reached.
    val game = gameFolder()
    val extras = progress.stories.filter { r -> r.reached && episodes.none { it.id == r.id } }
    if (extras.isNotEmpty() && game != null) {
        list.addView(TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_Heading)
            setText(R.string.extra)
            setPadding(0, (14 * dp).toInt(), 0, 0)
        })
        for (r in extras) list.addView(episodeRow(r.id, getString(R.string.extra), GameProgress.title(game, language(), r.id), r))
    }
    LauncherArt.applyFonts(list)
}

/**
 * Progress's round pictures, with the game folder (and the add-ons)
 * known: read off the UI thread, then Progress again. Once per game,
 * Files folder and add-ons in a run (GameProgress.extractPictures says
 * when nothing changed).
 */
internal fun LauncherActivity.extractPictures() {
    val game = gameFolder()?.takeIf { gameFound() } ?: return
    val files = folders.files(config)
    val key = "${game.absolutePath}|${files.absolutePath}|${Dlc.latestInstall(files)}"
    if (key == picturesTried) return
    picturesTried = key
    Thread {
        val result = GameProgress.extractPictures(game, files, GameProgress.picturesDir(this))
        if (result == null) return@Thread
        if (result.isNotEmpty()) Log.w("AsuraLauncher", "Chapter pictures: $result")
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            // The game's cursor came with them (MenuNav.kt CursorLook.gameArt).
            if (cursorArt == null) setUpNav()
            if (section == Section.PROGRESS) refreshProgress()
        }
    }.start()
}
