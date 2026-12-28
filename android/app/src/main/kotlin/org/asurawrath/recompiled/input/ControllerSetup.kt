package org.asurawrath.recompiled.input

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.core.content.ContextCompat
import kotlin.math.abs
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.LauncherConfig
import org.asurawrath.recompiled.launcher.themeColor

/**
 * A list of controls, each a row (the control's art, its name, its input)
 * that listens when tapped. The art is the button family's (PadStyle.testArt).
 */
private class Rows(private val context: Context, private val list: LinearLayout, labels: List<String>,
                   onTap: (Int) -> Unit, onLongTap: ((Int) -> Unit)? = null) {
    private val values = ArrayList<TextView>()
    private val names = ArrayList<TextView>()
    private val icons = ArrayList<ControlArtView>()

    init {
        val dp = context.resources.displayMetrics.density
        list.removeAllViews()
        for ((i, label) in labels.withIndex()) {
            val row = LinearLayout(context).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                minimumHeight = (44 * dp).toInt()
                setPadding((12 * dp).toInt(), (6 * dp).toInt(), (12 * dp).toInt(), (6 * dp).toInt())
                background = ContextCompat.getDrawable(context, R.drawable.row_background)
                setOnClickListener { onTap(i) }
                onLongTap?.let { f -> setOnLongClickListener { f(i); true } }
            }
            val icon = ControlArtView(context).apply {
                scaleType = ImageView.ScaleType.FIT_CENTER
                background = ContextCompat.getDrawable(context, R.drawable.icon_backing)
                val pad = (3 * dp).toInt()
                setPadding(pad, pad, pad, pad)
                importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
                visibility = View.GONE
            }
            icons += icon
            row.addView(icon, LinearLayout.LayoutParams((ICON_DP * dp).toInt(), (ICON_DP * dp).toInt()).apply {
                marginEnd = (10 * dp).toInt()
            })
            val name = TextView(context).apply {
                setTextAppearance(R.style.Text_Paper_Body)
                text = label
            }
            names += name
            row.addView(name, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            val value = TextView(context).apply {
                setTextAppearance(R.style.Text_Paper_Body)
                gravity = Gravity.END
            }
            row.addView(value, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            values += value
            list.addView(row, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = (4 * dp).toInt() })
        }
        LauncherArt.applyFonts(list)
    }

    fun label(i: Int, text: String) {
        names[i].text = text
    }

    /** Row i's art (a drawable), 0 for none; a stick's [direction] (ControlArtView) as an arrow. */
    fun icon(i: Int, art: Int, direction: Int = -1) {
        icons[i].visibility = if (art != 0) View.VISIBLE else View.INVISIBLE
        if (art != 0) icons[i].setImageResource(art)
        icons[i].direction = direction
    }

    companion object {
        const val ICON_DP = 30f
    }

    fun set(i: Int, text: String, dim: Boolean, listening: Boolean) {
        values[i].text = text
        values[i].setTextColor(when {
            listening -> ContextCompat.getColor(context, R.color.accent)
            dim -> themeColor(context, R.attr.lc_panel_text_dim)
            else -> themeColor(context, R.attr.lc_panel_text)
        })
    }
}

/**
 * Controls › Controller setup (Android's controller_setup.cpp): for a
 * controller the game reads wrongly. Each control is a row with the input
 * SDL gets for it; tapping it listens for the next one (10 s), Start setup
 * goes through them all. Each answer is saved at once (SdlPad.Setups), and
 * the game uses it from when it next comes to the front.
 */
class ControllerSetup(
    private val context: Context,
    private val setups: SdlPad.Setups,
    private val views: Views,
    private val overlay: ListenOverlay,
    private val onSaved: () -> Unit,
) {
    class Views(val pad: TextView, val start: View, val forget: View, val prompt: TextView,
                val skip: View, val stop: View, val message: TextView, val rows: LinearLayout)

    /** What a step listens for: which input counts, and how an axis is written. */
    private enum class Kind {
        BUTTON {
            override fun pick(button: String?, axis: String?, wait: (String) -> String?) = button ?: axis
        },
        STICK {
            override fun pick(button: String?, axis: String?, wait: (String) -> String?) = axis ?: button
        },
        TRIGGER {
            // A trigger resting at one end: the whole axis.
            override fun axisName(i: Int, rest: Float, value: Float) = when {
                rest < -PRESSED -> "a$i"
                rest > PRESSED -> "a$i~"
                else -> super.axisName(i, rest, value)
            }
            // A trigger may also send a button: wait a moment for its axis.
            override fun pick(button: String?, axis: String?, wait: (String) -> String?) = axis ?: button?.let(wait)
        };

        /** Axis i moved from rest to value: a half axis, by the way it went. */
        open fun axisName(i: Int, rest: Float, value: Float) = (if (value > rest) "+a" else "-a") + i
        /** The input got, from the button held and the axis moved most (null: none yet). */
        abstract fun pick(button: String?, axis: String?, wait: (String) -> String?): String?
    }
    private class Step(val field: String, val kind: Kind)

    private val steps = listOf(
        Step("a", Kind.BUTTON), Step("b", Kind.BUTTON), Step("x", Kind.BUTTON), Step("y", Kind.BUTTON),
        Step("leftshoulder", Kind.BUTTON), Step("rightshoulder", Kind.BUTTON),
        Step("lefttrigger", Kind.TRIGGER), Step("righttrigger", Kind.TRIGGER),
        Step("back", Kind.BUTTON), Step("start", Kind.BUTTON),
        Step("leftstick", Kind.BUTTON), Step("rightstick", Kind.BUTTON),
        Step("dpup", Kind.BUTTON), Step("dpdown", Kind.BUTTON), Step("dpleft", Kind.BUTTON), Step("dpright", Kind.BUTTON),
        Step("-lefty", Kind.STICK), Step("+lefty", Kind.STICK), Step("-leftx", Kind.STICK), Step("+leftx", Kind.STICK),
        Step("-righty", Kind.STICK), Step("+righty", Kind.STICK), Step("-rightx", Kind.STICK), Step("+rightx", Kind.STICK),
        // Last: the game has no use for it (Button remap's Menu row can).
        Step("guide", Kind.BUTTON),
    )
    private val labels = context.resources.getStringArray(R.array.setup_labels).toList()
    private val GUIDE = steps.size - 1
    private var prompts = PadStyle.XboxPadStyle.setupPrompts(context)
    private val rows = Rows(context, views.rows, labels, { listen(it, sequence = false) })
    private var names = labels  // the rows' names (PlayStation ones with its prompts)

    /** Whose names (Button prompts): the first rows and the prompts the family words its own way. */
    fun setStyle(style: PadStyle) {
        val long = style.long(context)
        val shown = labels.toMutableList()
        for (i in long.indices) shown[i] = long[i]
        if (style.playStation) shown[GUIDE] = style.guide(context)
        shown.forEachIndexed { i, name -> rows.label(i, name) }
        names = shown
        prompts = style.setupPrompts(context)
        // The control's art: the buttons and D-pad as on the pad, a stick's
        // directions its stick with an arrow (rows and the listen dialog).
        arts = steps.indices.map { i ->
            when {
                i < PadState.COUNT -> style.testArt(i)
                i == GUIDE -> style.guideArt
                steps[i].field.endsWith("leftx") || steps[i].field.endsWith("lefty") -> style.testArt(PadState.LS)
                else -> style.testArt(PadState.RS)
            }
        }
        for (i in steps.indices) rows.icon(i, arts[i], direction(i))
    }

    private var arts: List<Int> = emptyList()

    /** Step i's stick direction (ControlArtView.UP...), -1 for the rest. */
    private fun direction(i: Int): Int {
        val f = steps[i].field
        if (steps[i].kind != Kind.STICK) return -1
        val negative = f[0] == '-'
        return if (f.endsWith("y")) (if (negative) ControlArtView.UP else ControlArtView.DOWN)
            else (if (negative) ControlArtView.LEFT else ControlArtView.RIGHT)
    }

    private val raw = SdlPad.Raw()
    private var device: InputDevice? = null
    private var fields = LinkedHashMap<String, String>()
    private var saved = false

    private var listening = -1
    private var sequence = false
    private var since = 0L
    private var armed = false
    private var rest = FloatArray(0)
    private var pending: String? = null
    private var pendingSince = 0L
    private var lastSet: String? = null  // "A: Button 0", shown in the dialog a moment
    private var lastSetAt = 0L

    private var overlayShown = false

    private val handler = Handler(Looper.getMainLooper())
    private val tick = object : Runnable {
        override fun run() {
            if (listening < 0) return
            check()
            show()
            handler.postDelayed(this, 100)
        }
    }

    init {
        views.start.setOnClickListener { listen(0, sequence = true) }
        views.stop.setOnClickListener { stop() }
        views.skip.setOnClickListener { if (listening + 1 < steps.size) listen(listening + 1, true) else stop() }
        views.forget.setOnClickListener {
            device?.let { setups.remove(it) }
            message(R.string.setup_forgotten)
            load(device)
            onSaved()
        }
    }

    /** The section is shown: the controller connected now. */
    fun refresh() {
        if (listening < 0) load(raw.device ?: PadState.connectedPad())
        show()
    }

    /** Leaving the section: stops listening. */
    fun pause() = stop()

    val isListening get() = listening >= 0

    private fun load(d: InputDevice?) {
        device = d
        val own = d?.let { setups.fields(it) }
        saved = own != null
        fields = own ?: d?.let { SdlPad.parseFields(SdlPad.buildFields(SdlPad.defaultFields(it))) } ?: LinkedHashMap()
    }

    private fun listen(step: Int, sequence: Boolean) {
        val d = raw.device ?: PadState.connectedPad()
        if (d == null) {
            message(R.string.setup_no_pad)
            return
        }
        if (d.id != device?.id) load(d)
        listening = step
        this.sequence = sequence
        since = SystemClock.uptimeMillis()
        armed = false
        pending = null
        rest = raw.axes.copyOf()
        views.message.text = ""
        handler.removeCallbacks(tick)
        handler.post(tick)
        show()
    }

    private fun stop() {
        listening = -1
        sequence = false
        handler.removeCallbacks(tick)
        show()
    }

    private fun message(id: Int) {
        views.message.text = context.getString(id)
    }

    /** A controller's key: true if it was taken (while listening, every one of the controller's). */
    fun onKey(event: KeyEvent): Boolean {
        if (!raw.onKey(event)) return false
        if (listening < 0) return false
        if (raw.device?.id != device?.id) load(raw.device)
        check()
        show()
        return true
    }

    fun onMotion(event: MotionEvent): Boolean {
        if (!raw.onMotion(event)) return false
        if (rest.size != raw.axes.size) rest = raw.axes.copyOf()
        if (listening < 0) return false
        check()
        return true
    }

    private fun released(): Boolean =
        raw.buttons.none { it } && raw.axes.indices.all { abs(raw.axes[it] - rest.getOrElse(it) { 0f }) <= LET_GO }

    private fun check() {
        if (listening < 0) return
        val now = SystemClock.uptimeMillis()
        if (now - since > LISTEN_MS) {
            stop()
            message(R.string.setup_timeout)
            return
        }
        if (!armed) {
            if (released()) {
                armed = true
            } else if (now - since > 1500 && raw.buttons.none { it }) {
                // Axes Android hadn't sent yet (nothing until one moves):
                // what the controller reads now, no button held, is its rest.
                rest = raw.axes.copyOf()
                armed = true
            }
            return
        }
        val kind = steps[listening].kind
        val button = raw.buttons.indexOfFirst { it }.takeIf { it >= 0 }?.let { "b$it" }
        var axis: String? = null
        var best = PRESSED
        for (i in raw.axes.indices) {
            val r = rest.getOrElse(i) { 0f }
            val moved = abs(raw.axes[i] - r)
            if (moved <= best) continue
            best = moved
            axis = kind.axisName(i, r, raw.axes[i])
        }
        val got = kind.pick(button, axis) { b ->
            if (pending == null) { pending = b; pendingSince = now; null }
            else if (now - pendingSince > 200) pending else null
        } ?: return
        set(listening, got)
        if (sequence && listening + 1 < steps.size) {
            listen(listening + 1, true)
        } else {
            if (sequence) message(R.string.setup_done)
            stop()
        }
    }

    // One answer, saved at once; an input another control had is taken from it.
    private fun set(step: Int, input: String) {
        val d = device ?: return
        for (key in fields.keys.toList()) if (fields[key] == input) fields.remove(key)
        fields[steps[step].field] = input
        lastSet = "${names[step]}: ${describe(input)}"
        lastSetAt = SystemClock.uptimeMillis()
        setups.save(d, fields)
        saved = true
        onSaved()
    }

    private fun describe(input: String?): String = when {
        input.isNullOrEmpty() -> context.getString(R.string.setup_not_set)
        input[0] == 'b' -> context.getString(R.string.setup_input_button, input.substring(1))
        input[0] == '+' || input[0] == '-' -> context.getString(R.string.setup_input_axis, "${input.substring(2)} ${input[0]}")
        else -> context.getString(R.string.setup_input_axis, input.substring(1))
    }

    private fun show() {
        val d = device
        views.pad.text = if (d == null) context.getString(R.string.setup_no_pad)
            else context.getString(if (saved) R.string.setup_uses_yours else R.string.setup_uses_default, d.name)
        val on = listening >= 0
        views.start.visibility = if (on || d == null) View.GONE else View.VISIBLE
        views.forget.visibility = if (on || !saved) View.GONE else View.VISIBLE
        // While listening the dialog (ListenOverlay) has the prompt, Skip and Stop.
        views.stop.visibility = View.GONE
        views.skip.visibility = View.GONE
        views.prompt.visibility = if (on) View.VISIBLE else View.GONE
        if (on) {
            views.prompt.text = context.getString(R.string.listen_waiting_short)
            val now = SystemClock.uptimeMillis()
            overlay.show(ListenOverlay.State(
                title = if (sequence) context.getString(R.string.listen_step, listening + 1, steps.size)
                    else names[listening],
                prompt = prompts[listening],
                names = ListenOverlay.names(context, if (listening == GUIDE) ListenOverlay.GUIDE_NAMES else listening),
                art = arts.getOrElse(listening) { 0 },
                direction = direction(listening),
                leftMs = LISTEN_MS - (now - since),
                totalMs = LISTEN_MS,
                letGo = !armed,
                note = lastSet?.takeIf { sequence && now - lastSetAt < 2500 }
                    ?.let { context.getString(R.string.listen_set, it) },
                canSkip = sequence,
            ), onSkip = { if (listening + 1 < steps.size) listen(listening + 1, true) else stop() },
                onStop = { stop() })
            overlayShown = true
        } else if (overlayShown) {
            overlay.hide()
            overlayShown = false
        }
        views.rows.visibility = if (d == null) View.GONE else View.VISIBLE
        for (i in steps.indices) {
            val input = fields[steps[i].field]
            rows.set(i, if (i == listening) "…" else describe(input), input.isNullOrEmpty(), i == listening)
        }
    }

    companion object {
        const val LISTEN_MS = 10_000L
        private const val PRESSED = 0.5f   // an axis this far from rest counts
        private const val LET_GO = 0.25f   // and back within this, let go
    }
}

/**
 * Controls › Controller › Button remap (launcher.cfg pad.<target>=<source>,
 * as the desktop's Controller tab): which of the controller's buttons acts
 * as each of the game's. Tapping a row listens for the button (10 s); two
 * buttons trade places, so each stays reachable. A long tap resets a row.
 */
class ButtonRemap(
    private val context: Context,
    private val config: () -> LauncherConfig,
    private val pad: PadState,
    private val prompt: TextView,
    list: LinearLayout,
    private val overlay: ListenOverlay,
    private val onChanged: () -> Unit,
) {
    private var style: PadStyle = PadStyle.XboxPadStyle
    private var short = style.short(context)
    private var names = style.long(context)
    // The controls, then MENU: the in-game menu's buttons (menu_button=), pressed together.
    private val rows = Rows(context, list, names + context.getString(R.string.menu_row), ::listen) { target ->
        if (target == MENU) setMenu(0) else setSource(target, target)
    }

    /** Whose names (Button prompts). */
    fun setStyle(style: PadStyle) {
        this.style = style
        short = style.short(context)
        names = style.long(context)
        names.forEachIndexed { i, name -> rows.label(i, name) }
        for (t in 0 until PadState.COUNT) rows.icon(t, style.testArt(t))
        rows.icon(MENU, style.guideArt)  // the in-game menu's own button
        show()
    }

    /** The menu button's name: "Back + Start", "Off". */
    fun menuLabel(mask: Int): String {
        if (mask == 0) return context.getString(R.string.menu_off)
        val parts = ArrayList<String>()
        if (mask and (1 shl PadState.GUIDE) != 0) parts += style.guide(context)
        for (c in 0 until PadState.COUNT) if (mask and (1 shl c) != 0) parts += short[c]
        return parts.joinToString(" + ")
    }

    private var chord = 0  // MENU: the buttons pressed so far

    private fun setMenu(mask: Int) {
        PadState.setMenuButtons(config(), mask)
        onChanged()
    }

    private var listening = -1
    private var since = 0L
    private var held = 0
    private var overlayShown = false
    private val handler = Handler(Looper.getMainLooper())
    private val tick = object : Runnable {
        override fun run() {
            if (listening < 0) return
            if (SystemClock.uptimeMillis() - since > ControllerSetup.LISTEN_MS) {
                stop()
                prompt.visibility = View.VISIBLE
                prompt.text = context.getString(R.string.setup_timeout)
                return
            }
            show()
            handler.postDelayed(this, 100)
        }
    }

    val isListening get() = listening >= 0

    private fun listen(target: Int) {
        listening = target
        since = SystemClock.uptimeMillis()
        held = pad.buttons  // held now: wait for a fresh press
        chord = 0
        handler.removeCallbacks(tick)
        handler.post(tick)
        show()
    }

    fun stop() {
        listening = -1
        handler.removeCallbacks(tick)
        show()
    }

    /** After the pad's state changed (PadState fed with an event). True while listening. */
    fun onPad(): Boolean {
        if (listening < 0) return false
        held = held and pad.buttons
        if (listening == MENU) {
            chord = chord or (pad.buttons and held.inv())
            if (chord != 0 && pad.buttons and chord == 0) {
                val mask = chord
                stop()
                setMenu(mask)
            } else {
                show()
            }
            return true
        }
        val fresh = pad.buttons and held.inv() and PadState.CONTROLS
        if (fresh != 0) {
            setSource(listening, Integer.numberOfTrailingZeros(fresh))
            stop()
        }
        return true
    }

    // As LauncherDialog::SetPadSource: the button that had it gets the target's.
    private fun setSource(target: Int, source: Int) {
        val c = config()
        val map = PadState.map(c)
        for (other in 0 until PadState.COUNT) {
            if (other != target && map[other] == source) map[other] = map[target]
        }
        map[target] = source
        for (t in 0 until PadState.COUNT) {
            val key = "pad.${PadState.NAMES[t]}"
            if (map[t] != t) c[key] = PadState.NAMES[map[t]] else c.remove(key)
        }
        onChanged()
    }

    fun resetAll() {
        val c = config()
        for (t in 0 until PadState.COUNT) c.remove("pad.${PadState.NAMES[t]}")
        c.remove("menu_button")
        stop()
        onChanged()
    }

    fun show() {
        val map = PadState.map(config())
        prompt.visibility = if (listening >= 0) View.VISIBLE else View.GONE
        if (listening >= 0) {
            val name = if (listening == MENU) context.getString(R.string.menu_row) else names[listening]
            prompt.text = context.getString(R.string.listen_waiting_short)
            overlay.show(ListenOverlay.State(
                title = name,
                prompt = if (listening == MENU) context.getString(R.string.remap_dialog_menu)
                    else context.getString(R.string.remap_dialog_prompt, name),
                names = if (listening == MENU) null else ListenOverlay.names(context, listening),
                art = if (listening == MENU) style.guideArt else style.testArt(listening),
                leftMs = ControllerSetup.LISTEN_MS - (SystemClock.uptimeMillis() - since),
                totalMs = ControllerSetup.LISTEN_MS,
                letGo = false,
                note = if (listening == MENU && chord != 0) menuLabel(chord) + " …" else null,
                canSkip = false,
            ), onSkip = {}, onStop = { stop() })
            overlayShown = true
        } else if (overlayShown) {
            overlay.hide()
            overlayShown = false
        }
        for (t in 0 until PadState.COUNT) {
            rows.set(t, if (t == listening) "…" else short[map[t]], map[t] == t, t == listening)
        }
        val menu = PadState.menuButtons(config())
        rows.set(MENU, if (listening == MENU) (if (chord != 0) menuLabel(chord) + " …" else "…") else menuLabel(menu),
            menu == 0, listening == MENU)
    }

    companion object {
        const val MENU = PadState.COUNT
    }
}

/**
 * A control's art (an ImageView), and for a stick's direction an orange
 * arrow at that side with the stick drawn smaller beside it, as the
 * desktop's rows (DrawRowArt).
 */
class ControlArtView(context: Context) : androidx.appcompat.widget.AppCompatImageView(context) {
    var direction = -1
        set(value) {
            if (field == value) return
            field = value
            invalidate()
        }
    private val arrow = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply {
        color = ContextCompat.getColor(context, R.color.accent)
    }
    private val path = android.graphics.Path()

    override fun onDraw(canvas: android.graphics.Canvas) {
        val d = direction
        if (d < 0) return super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        val dx = DX[d]
        val dy = DY[d]
        canvas.save()
        // The stick at 0.74, moved away from the arrow.
        canvas.translate(w / 2 - dx * w * 0.11f, h / 2 - dy * h * 0.11f)
        canvas.scale(0.74f, 0.74f)
        canvas.translate(-w / 2, -h / 2)
        super.onDraw(canvas)
        canvas.restore()
        // The arrow: its tip at the edge (inside the padding).
        val pad = paddingLeft.toFloat()
        val size = minOf(w, h) * 0.17f
        val tx = w / 2 + dx * (w / 2 - pad)
        val ty = h / 2 + dy * (h / 2 - pad)
        val bx = tx - dx * size * 1.2f
        val by = ty - dy * size * 1.2f
        path.reset()
        path.moveTo(tx, ty)
        path.lineTo(bx + dy * size, by + dx * size)
        path.lineTo(bx - dy * size, by - dx * size)
        path.close()
        canvas.drawPath(path, arrow)
    }

    companion object {
        const val UP = 0
        const val DOWN = 1
        const val LEFT = 2
        const val RIGHT = 3
        private val DX = floatArrayOf(0f, 0f, -1f, 1f)
        private val DY = floatArrayOf(-1f, 1f, 0f, 0f)
    }
}
