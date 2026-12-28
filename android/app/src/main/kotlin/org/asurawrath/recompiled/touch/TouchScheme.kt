package org.asurawrath.recompiled.touch

import android.content.Context
import android.graphics.Canvas
import android.graphics.RectF
import org.asurawrath.recompiled.launcher.LauncherConfig

/**
 * How touches on the screen become the game's input: one implementation per
 * kind of touch controls (launcher.cfg touch_scheme=; [of] picks it). Every
 * kind feeds the same touch pad in the game ([TouchPadOutput], through
 * GameActivity.nativeTouchPad).
 *
 * TouchControlsView hosts one: it shows and hides it, keeps it clear of the
 * camera cutout, adds Hide and Trace, places its [controls] (touch_layout)
 * and lets the layout editor move, size and fade them.
 */
interface TouchScheme {
    /** launcher.cfg touch_scheme= for it. */
    val id: String
    /** Its controls, placed by the view (and the editor). */
    val controls: List<TouchControlsView.Control>

    /** The controls' art (Controls › Touch controls › Skin). */
    fun useSkin(skin: TouchSkin) {
        for (c in controls) c.useSkin(skin)
    }

    /** Placed: [area] is the screen less the cutout, [dp] a dp at the controls' size. */
    fun placed(area: RectF, dp: Float) {}

    /** Draws its controls (a fade, if any, is the view's). */
    fun draw(canvas: Canvas)

    /** Where [c] answers a touch: centre and radius in [out] (the editor draws it). */
    fun zone(c: TouchControlsView.Control, out: FloatArray)

    /** A finger down, moving, lifted (pointer ids as MotionEvent's). */
    fun down(pointer: Int, x: Float, y: Float)
    fun move(pointer: Int, x: Float, y: Float)
    fun up(pointer: Int)
    /** Every finger lifted (hidden, cancelled, gone). */
    fun releaseAll()

    /** What the game's touch pad reads now. */
    fun read(out: TouchPadOutput)

    companion object {
        /** The default: a controller's buttons and sticks. */
        const val PAD = "pad"

        fun idOf(config: LauncherConfig): String = config["touch_scheme"]?.takeIf { it.isNotEmpty() } ?: PAD

        fun of(id: String, context: Context): TouchScheme = when (id) {
            else -> PadTouchScheme(context)
        }
    }
}

/** The game's touch pad (pad_remap.cpp TouchPadDriver): PadControl bits and the sticks, y up. */
class TouchPadOutput {
    var buttons = 0
    var lx = 0f; var ly = 0f
    var rx = 0f; var ry = 0f

    fun clear() {
        buttons = 0; lx = 0f; ly = 0f; rx = 0f; ry = 0f
    }
}
