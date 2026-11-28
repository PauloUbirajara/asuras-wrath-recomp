package org.asurawrath.recompiled

import android.content.Context

/**
 * The controller's buttons by name, Xbox 360 or PlayStation 3 after
 * launcher.cfg button_prompts= (Controls › Controller › Button prompts, as
 * the desktop launcher's names).
 */
object ButtonNames {
    fun playStation(config: LauncherConfig) = config["button_prompts"] == "ps3"

    /** Short names, in PadState order (16: buttons, then the d-pad as words). */
    fun short(context: Context, ps: Boolean): Array<String> {
        val face = if (ps) arrayOf(context.getString(R.string.ps_cross), context.getString(R.string.ps_circle),
            context.getString(R.string.ps_square), context.getString(R.string.ps_triangle),
            "L1", "R1", "L2", "R2", "Select", "Start", "L3", "R3")
        else arrayOf("A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start", "LS", "RS")
        return face + arrayOf(context.getString(R.string.pad_up), context.getString(R.string.pad_down),
            context.getString(R.string.pad_left), context.getString(R.string.pad_right))
    }

    /** Row names, in PadState order (setup_labels; PlayStation: their short names). */
    fun long(context: Context, ps: Boolean): List<String> {
        val labels = context.resources.getStringArray(R.array.setup_labels).take(PadState.COUNT)
        if (!ps) return labels
        val short = short(context, true)
        return labels.mapIndexed { i, s -> if (i < 12 && i != 9) short[i] else s }
    }
}
