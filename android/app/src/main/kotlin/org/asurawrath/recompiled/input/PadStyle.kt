package org.asurawrath.recompiled.input

import android.content.Context
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.launcher.LauncherConfig

/**
 * How the launcher and touch controls name and draw the controller's buttons:
 * as on an Xbox 360 controller or a PlayStation 3 one, after launcher.cfg
 * button_prompts= (Controls › Extras › Button prompts, as the desktop
 * launcher's src/ui/pad_style.h). One implementation per family; [of] picks it.
 */
sealed interface PadStyle {
    /** PadTestView draws the PlayStation face buttons as shapes. */
    val playStation: Boolean
    /** The family, as Extras' summary names it. */
    val title: String

    /** Short names, in PadState order (16: buttons, then the d-pad as words). */
    fun short(context: Context): Array<String>

    /** The Guide button's name. */
    fun guide(context: Context): String

    /** Controls › Setup's prompt for each step (setup_prompts, the family's own where it words them). */
    fun setupPrompts(context: Context): List<String>

    /** A touch control's art (TouchControlsView ids), 0 for none. */
    fun touchArt(id: String): Int

    /** The d-pad's art: up, down, left, right. */
    val dpadArt: IntArray
    /** The whole d-pad, nothing pressed (Controls › Test: the pressed arms over it). */
    val dpadNone: Int
    /** The Guide / PS button's art. */
    val guideArt: Int

    /** Controls › Test's art for a PadState control (or PadState.GUIDE), 0 for none. */
    fun testArt(control: Int): Int = when (control) {
        in 0 until TOUCH_IDS.size -> touchArt(TOUCH_IDS[control])
        in PadState.UP..PadState.RIGHT -> dpadArt[control - PadState.UP]
        PadState.GUIDE -> guideArt
        else -> 0
    }

    /** Row names, in PadState order (setup_labels; the family's short names where they differ). */
    fun long(context: Context): List<String> =
        context.resources.getStringArray(R.array.setup_labels).take(PadState.COUNT)

    companion object {
        /** The touch controls' ids, in PadState order (A .. RS). */
        private val TOUCH_IDS = arrayOf("a", "b", "x", "y", "lb", "rb", "lt", "rt", "back", "start", "ls", "rs")
        fun of(config: LauncherConfig): PadStyle = of(config["button_prompts"] == "ps3")
        fun of(playStation: Boolean): PadStyle = if (playStation) PlayStationPadStyle else XboxPadStyle

        private fun directions(context: Context) = arrayOf(
            context.getString(R.string.pad_up), context.getString(R.string.pad_down),
            context.getString(R.string.pad_left), context.getString(R.string.pad_right))
    }

    object XboxPadStyle : PadStyle {
        override val playStation = false
        override val title = "Xbox 360"
        override val dpadArt = intArrayOf(R.drawable.pad_dpad_up, R.drawable.pad_dpad_down,
            R.drawable.pad_dpad_left, R.drawable.pad_dpad_right)
        override val dpadNone = R.drawable.pad_dpad
        override val guideArt = R.drawable.pad_guide
        override fun short(context: Context) =
            arrayOf("A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start", "LS", "RS") + directions(context)
        override fun guide(context: Context): String = context.getString(R.string.menu_guide)
        override fun setupPrompts(context: Context) =
            context.resources.getStringArray(R.array.setup_prompts).toList()
        override fun touchArt(id: String) = when (id) {
            "a" -> R.drawable.touch_button_a
            "b" -> R.drawable.touch_button_b
            "x" -> R.drawable.touch_button_x
            "y" -> R.drawable.touch_button_y
            "lt" -> R.drawable.touch_lt
            "lb" -> R.drawable.touch_lb
            "rb" -> R.drawable.touch_rb
            "rt" -> R.drawable.touch_rt
            "back" -> R.drawable.touch_back
            "start" -> R.drawable.touch_start
            "ls" -> R.drawable.touch_stick_left
            "rs" -> R.drawable.touch_stick_right
            else -> 0
        }
    }

    object PlayStationPadStyle : PadStyle {
        override val playStation = true
        override val title = "PlayStation 3"
        override val dpadArt = intArrayOf(R.drawable.pad_ps_dpad_up, R.drawable.pad_ps_dpad_down,
            R.drawable.pad_ps_dpad_left, R.drawable.pad_ps_dpad_right)
        override val dpadNone = R.drawable.pad_ps_dpad
        /** A plain ring (Kenney's pack has no PS button): PadTestView writes "PS" on it. */
        override val guideArt = R.drawable.pad_ps_home
        override fun short(context: Context) = arrayOf(
            context.getString(R.string.ps_cross), context.getString(R.string.ps_circle),
            context.getString(R.string.ps_square), context.getString(R.string.ps_triangle),
            "L1", "R1", "L2", "R2", "Select", "Start", "L3", "R3") + directions(context)
        override fun guide(context: Context) = "PS"
        override fun setupPrompts(context: Context): List<String> {
            val all = XboxPadStyle.setupPrompts(context).toMutableList()
            context.resources.getStringArray(R.array.setup_prompts_ps).forEachIndexed { i, p -> all[i] = p }
            all[all.size - 1] = context.getString(R.string.setup_prompt_ps_button)  // Guide, the last step
            return all
        }
        override fun long(context: Context): List<String> {
            val short = short(context)
            // The buttons go by what's printed on the pad; Start keeps its row name.
            return super.long(context).mapIndexed { i, s -> if (i < 12 && i != 9) short[i] else s }
        }
        override fun touchArt(id: String) = when (id) {
            "a" -> R.drawable.touch_ps_cross
            "b" -> R.drawable.touch_ps_circle
            "x" -> R.drawable.touch_ps_square
            "y" -> R.drawable.touch_ps_triangle
            "lt" -> R.drawable.touch_ps_l2
            "lb" -> R.drawable.touch_ps_l1
            "rb" -> R.drawable.touch_ps_r1
            "rt" -> R.drawable.touch_ps_r2
            "back" -> R.drawable.touch_ps_select
            "start" -> R.drawable.touch_ps_start
            "ls" -> R.drawable.touch_ps_stick_left
            "rs" -> R.drawable.touch_ps_stick_right
            else -> 0
        }
    }
}
