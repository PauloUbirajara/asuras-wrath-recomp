package org.asurawrath.recompiled.input

import android.app.Activity
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.ContextCompat
import com.google.android.material.progressindicator.LinearProgressIndicator
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.themeColor

/**
 * The dialog shown while Controls › Controller setup or Button remap listens
 * for a control (as the desktop's ControllerSetup::DrawListenDialog): which
 * control to press, by its Xbox and PlayStation names, the time left, and
 * whether the controller must be let go of first.
 *
 * A view over the activity's own content, not a Dialog: a Dialog's window
 * would take the controller's key and motion events the listeners read.
 */
class ListenOverlay(private val activity: Activity) {
    class State(
        val title: String,         // "Step 3 of 25", or the control's name
        val prompt: String,        // "Press A (the bottom face button)"
        val names: String?,        // "Xbox: A    PlayStation: Cross"
        val leftMs: Long,
        val totalMs: Long,
        val letGo: Boolean,        // waiting for everything to be let go first
        val note: String?,         // the answer just given, a chord so far
        val canSkip: Boolean,
        val art: Int = 0,          // the control's art (a drawable), 0 for none
        val direction: Int = -1,   // a stick's direction (ControlArtView), -1 for none
    )

    companion object {
        /** "Xbox: A    PlayStation: Cross" for a button in PadState order (0-11), or Guide (GUIDE_NAMES). */
        const val GUIDE_NAMES = -2
        fun names(context: android.content.Context, button: Int): String? = when {
            button == GUIDE_NAMES -> context.getString(R.string.listen_names,
                context.getString(R.string.listen_xbox_button), context.getString(R.string.listen_ps_button))
            button in 0 until 12 -> context.getString(R.string.listen_names,
                PadStyle.XboxPadStyle.short(context)[button], PadStyle.PlayStationPadStyle.short(context)[button])
            else -> null  // the d-pad and sticks: the prompt says it all
        }
    }

    private var root: FrameLayout? = null
    private lateinit var art: ControlArtView
    private lateinit var title: TextView
    private lateinit var prompt: TextView
    private lateinit var names: TextView
    private lateinit var progress: LinearProgressIndicator
    private lateinit var status: TextView
    private lateinit var note: TextView
    private lateinit var skip: Button
    private var onSkip: () -> Unit = {}
    private var onStop: () -> Unit = {}

    val isShown get() = root?.visibility == View.VISIBLE

    fun show(s: State, onSkip: () -> Unit, onStop: () -> Unit) {
        this.onSkip = onSkip
        this.onStop = onStop
        val r = root ?: build()
        art.visibility = if (s.art != 0) View.VISIBLE else View.GONE
        if (s.art != 0) art.setImageResource(s.art)
        art.direction = s.direction
        title.text = s.title
        prompt.text = s.prompt
        names.text = s.names ?: ""
        names.visibility = if (s.names == null) View.GONE else View.VISIBLE
        progress.max = s.totalMs.toInt()
        progress.setProgressCompat(s.leftMs.coerceIn(0, s.totalMs).toInt(), false)
        val seconds = ((s.leftMs + 999) / 1000).coerceIn(0, s.totalMs / 1000)
        status.text = if (s.letGo) activity.getString(R.string.setup_let_go)
            else activity.getString(R.string.listen_waiting, seconds.toInt())
        status.setTextColor(themeColor(activity, if (s.letGo) R.attr.lc_mark else R.attr.lc_panel_text_dim))
        note.text = s.note ?: ""
        note.visibility = if (s.note == null) View.INVISIBLE else View.VISIBLE
        skip.visibility = if (s.canSkip) View.VISIBLE else View.GONE
        if (r.visibility != View.VISIBLE) {
            r.visibility = View.VISIBLE
            r.bringToFront()
        }
    }

    fun hide() {
        root?.visibility = View.GONE
    }

    private fun build(): FrameLayout {
        val dp = activity.resources.displayMetrics.density
        fun px(v: Int) = (v * dp).toInt()
        val card = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(px(24), px(20), px(24), px(16))
            background = GradientDrawable().apply {
                setColor(themeColor(activity, R.attr.lc_panel))
                cornerRadius = 12 * dp
            }
            elevation = 8 * dp
            isClickable = true  // taps on the card don't fall through to the dim
        }
        // The control's art at the left (as the rows'), the words beside it.
        val head = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        art = ControlArtView(activity).apply {
            scaleType = android.widget.ImageView.ScaleType.FIT_CENTER
            background = ContextCompat.getDrawable(activity, R.drawable.icon_backing)
            setPadding(px(8), px(8), px(8), px(8))
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        head.addView(art, LinearLayout.LayoutParams(px(76), px(76)).apply { marginEnd = px(18) })
        val words = LinearLayout(activity).apply { orientation = LinearLayout.VERTICAL }
        title = TextView(activity).apply { setTextAppearance(R.style.Text_Paper_Hint) }
        words.addView(title)
        prompt = TextView(activity).apply {
            setTextAppearance(R.style.Text_Paper_Heading)
            textSize = 22f
            setPadding(0, px(6), 0, px(4))
        }
        words.addView(prompt)
        names = TextView(activity).apply { setTextAppearance(R.style.Text_Paper_Body) }
        words.addView(names)
        head.addView(words, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        card.addView(head)
        progress = LinearProgressIndicator(activity).apply {
            setIndicatorColor(ContextCompat.getColor(activity, R.color.accent))
            trackColor = themeColor(activity, R.attr.lc_field)
        }
        card.addView(progress, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = px(14) })
        status = TextView(activity).apply {
            setTextAppearance(R.style.Text_Paper_Body)
            setPadding(0, px(6), 0, 0)
        }
        card.addView(status)
        note = TextView(activity).apply {
            setTextAppearance(R.style.Text_Paper_Body)
            setTextColor(themeColor(activity, R.attr.lc_good))
        }
        card.addView(note)
        val buttons = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
        }
        skip = Button(activity, null, 0, R.style.Widget_Paper_Button).apply {
            setText(R.string.setup_skip)
            setOnClickListener { onSkip() }
        }
        buttons.addView(skip)
        buttons.addView(Button(activity, null, 0, R.style.Widget_Paper_Toggle).apply {
            setText(R.string.setup_stop)
            setOnClickListener { onStop() }
        }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = px(8) })
        card.addView(buttons, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = px(12) })
        LauncherArt.applyFonts(card)

        val dim = FrameLayout(activity).apply {
            setBackgroundColor(ContextCompat.getColor(activity, R.color.in_game_dim))
            isClickable = true  // the page under it can't be tapped while listening
            isFocusable = false
            elevation = 16 * dp
        }
        val width = minOf(px(520), (activity.resources.displayMetrics.widthPixels * 0.9f).toInt())
        dim.addView(card, FrameLayout.LayoutParams(width, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER))
        activity.findViewById<FrameLayout>(android.R.id.content).addView(dim,
            FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        root = dim
        return dim
    }
}
