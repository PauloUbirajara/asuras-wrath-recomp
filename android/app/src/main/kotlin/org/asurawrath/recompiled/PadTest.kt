package org.asurawrath.recompiled

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.os.Build
import android.os.VibrationEffect
import android.os.Vibrator
import android.util.AttributeSet
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import androidx.core.content.ContextCompat
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sqrt

/**
 * Controls › Test: the controller as the launcher sees it through Android's
 * input events (the game sees it through SDL, with the same Xbox layout); a
 * controller set up in Controls › Controller setup, through that setup.
 * Controls are numbered as the game's PadControl (src/input/pad_remap.h).
 */
class PadState {
    var buttons = 0          // bit = PadControl (the triggers too, past the threshold)
    var lx = 0f; var ly = 0f // -1..1, up positive
    var rx = 0f; var ry = 0f
    var lt = 0f; var rt = 0f // 0..1
    var device: InputDevice? = null

    fun down(control: Int) = buttons and (1 shl control) != 0

    private fun set(control: Int, on: Boolean) {
        buttons = if (on) buttons or (1 shl control) else buttons and (1 shl control).inv()
    }

    /** Controls › Controller setup's mappings: a controller set up there reads through its own. */
    var setups: SdlPad.Setups? = null
        set(value) { field = value; setupFor = -1 }
    private val raw = SdlPad.Raw()
    private var setupFor = -1
    private var setup: Map<String, String>? = null

    /** The setups changed (Controller setup saved one). */
    fun reloadSetup() { setupFor = -1 }

    private fun setupOf(d: InputDevice?): Map<String, String>? {
        if (d == null) return null
        if (d.id != setupFor) {
            setupFor = d.id
            setup = setups?.fields(d)
        }
        return setup
    }

    // The controls from the raw inputs, through the controller's setup (as the game reads it).
    private fun applySetup(f: Map<String, String>) {
        fun r(field: String) = raw.read(f[field])
        for ((control, field) in SETUP_FIELDS.withIndex()) set(control, r(field) > 0.5f)
        set(GUIDE, r("guide") > 0.5f)
        lt = r("lefttrigger")
        rt = r("righttrigger")
        set(LT, lt > TRIGGER_THRESHOLD)
        set(RT, rt > TRIGGER_THRESHOLD)
        lx = r("+leftx") - r("-leftx")
        ly = r("-lefty") - r("+lefty")
        rx = r("+rightx") - r("-rightx")
        ry = r("-righty") - r("+righty")
    }

    /** A gamepad key: true if it is one of the pad's controls. */
    fun onKey(event: KeyEvent): Boolean {
        if (raw.onKey(event)) {
            setupOf(event.device)?.let {
                device = event.device
                applySetup(it)
                return true
            }
        }
        val control = KEYS[event.keyCode] ?: return false
        if (!isPad(event.device)) return false
        device = event.device
        when (event.action) {
            KeyEvent.ACTION_DOWN -> set(control, true)
            KeyEvent.ACTION_UP -> set(control, false)
        }
        // A digital trigger (no axis) counts as fully pressed.
        if (control == LT && !hasAnalogTrigger(event.device)) lt = if (down(LT)) 1f else 0f
        if (control == RT && !hasAnalogTrigger(event.device)) rt = if (down(RT)) 1f else 0f
        return true
    }

    /** Which of Z/RZ and RX/RY are the triggers (PadAxes, shared with the game's mapping fix). */
    private val axes = PadAxes()

    private fun triggerValue(d: InputDevice?, event: MotionEvent, axis: Int): Float {
        val v = event.getAxisValue(axis)
        val centred = (d?.getMotionRange(axis, InputDevice.SOURCE_JOYSTICK)?.min ?: 0f) < 0f
        return (if (centred) (v + 1f) / 2f else v).coerceIn(0f, 1f)
    }

    private fun hasAnalogTrigger(d: InputDevice?) =
        hasAxis(d, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS) ||
            (d != null && d.id == axes.learnedFor && axes.triggerPairs.isNotEmpty())

    /** A joystick move: sticks, triggers, the d-pad hat. */
    fun onMotion(event: MotionEvent): Boolean {
        if (!event.isFromSource(InputDevice.SOURCE_JOYSTICK) || event.action != MotionEvent.ACTION_MOVE) return false
        val d = event.device
        device = d
        if (raw.onMotion(event)) {
            setupOf(d)?.let {
                applySetup(it)
                return true
            }
        }
        lx = event.getAxisValue(MotionEvent.AXIS_X)
        ly = -event.getAxisValue(MotionEvent.AXIS_Y)
        if (d != null) axes.learn(d, event)
        // The right stick: Z/RZ on most pads, RX/RY on the others (where
        // Z/RZ are the triggers).
        val stick = STICK_PAIRS.firstOrNull { p -> hasAxis(d, p.first) && hasAxis(d, p.second) && p !in axes.triggerPairs }
        if (stick != null) {
            rx = event.getAxisValue(stick.first)
            ry = -event.getAxisValue(stick.second)
        } else {
            rx = 0f; ry = 0f
        }
        val pair = axes.triggerPairs.firstOrNull()
        if (hasAxis(d, MotionEvent.AXIS_LTRIGGER) || hasAxis(d, MotionEvent.AXIS_BRAKE)) {
            lt = max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE))
        } else if (pair != null) {
            lt = triggerValue(d, event, pair.first)
        }
        if (hasAxis(d, MotionEvent.AXIS_RTRIGGER) || hasAxis(d, MotionEvent.AXIS_GAS)) {
            rt = max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS))
        } else if (pair != null) {
            rt = triggerValue(d, event, pair.second)
        }
        if (hasAnalogTrigger(d)) {
            set(LT, lt > TRIGGER_THRESHOLD)
            set(RT, rt > TRIGGER_THRESHOLD)
        }
        if (hasAxis(d, MotionEvent.AXIS_HAT_X)) {
            val hx = event.getAxisValue(MotionEvent.AXIS_HAT_X)
            val hy = event.getAxisValue(MotionEvent.AXIS_HAT_Y)
            set(LEFT, hx < -0.5f); set(RIGHT, hx > 0.5f)
            set(UP, hy < -0.5f); set(DOWN, hy > 0.5f)
        }
        return true
    }

    /** Vibrates the controller at `percent` (100: half power, as a strong rumble from the game). */
    fun vibrate(percent: Int): Boolean {
        val d = device ?: connectedPad() ?: return false
        val vibrator: Vibrator = if (Build.VERSION.SDK_INT >= 31) d.vibratorManager.defaultVibrator
        else @Suppress("DEPRECATION") d.vibrator
        if (!vibrator.hasVibrator()) return false
        val amplitude = min(255, 128 * percent / 100).coerceAtLeast(1)
        vibrator.vibrate(
            VibrationEffect.createOneShot(600, if (vibrator.hasAmplitudeControl()) amplitude else VibrationEffect.DEFAULT_AMPLITUDE),
        )
        return true
    }

    companion object {
        const val A = 0; const val B = 1; const val X = 2; const val Y = 3
        const val LB = 4; const val RB = 5; const val LT = 6; const val RT = 7
        const val BACK = 8; const val START = 9; const val LS = 10; const val RS = 11
        const val UP = 12; const val DOWN = 13; const val LEFT = 14; const val RIGHT = 15
        const val COUNT = 16
        /** launcher.cfg's names (pad.<target>=<source>), as PadControlName. */
        val NAMES = arrayOf("a", "b", "x", "y", "lb", "rb", "lt", "rt", "back", "start", "ls", "rs", "up", "down", "left", "right")
        /** The right stick's candidate axes, in order of preference. */
        val STICK_PAIRS = listOf(
            MotionEvent.AXIS_Z to MotionEvent.AXIS_RZ,
            MotionEvent.AXIS_RX to MotionEvent.AXIS_RY,
        )
        private const val TRIGGER_THRESHOLD = 30f / 255f  // XINPUT_GAMEPAD_TRIGGER_THRESHOLD
        /** SDL's mapping field for each control (PadControl order). */
        private val SETUP_FIELDS = listOf("a", "b", "x", "y", "leftshoulder", "rightshoulder", "lefttrigger",
            "righttrigger", "back", "start", "leftstick", "rightstick", "dpup", "dpdown", "dpleft", "dpright")

        private val KEYS = mapOf(
            KeyEvent.KEYCODE_BUTTON_A to A, KeyEvent.KEYCODE_BUTTON_B to B,
            KeyEvent.KEYCODE_BUTTON_X to X, KeyEvent.KEYCODE_BUTTON_Y to Y,
            KeyEvent.KEYCODE_BUTTON_L1 to LB, KeyEvent.KEYCODE_BUTTON_R1 to RB,
            KeyEvent.KEYCODE_BUTTON_L2 to LT, KeyEvent.KEYCODE_BUTTON_R2 to RT,
            KeyEvent.KEYCODE_BUTTON_SELECT to BACK, KeyEvent.KEYCODE_BUTTON_START to START,
            KeyEvent.KEYCODE_BUTTON_THUMBL to LS, KeyEvent.KEYCODE_BUTTON_THUMBR to RS,
            KeyEvent.KEYCODE_DPAD_UP to UP, KeyEvent.KEYCODE_DPAD_DOWN to DOWN,
            KeyEvent.KEYCODE_DPAD_LEFT to LEFT, KeyEvent.KEYCODE_DPAD_RIGHT to RIGHT,
            KeyEvent.KEYCODE_BUTTON_MODE to GUIDE,
        )

        fun hasAxis(d: InputDevice?, vararg axes: Int) =
            d != null && axes.any { d.getMotionRange(it, InputDevice.SOURCE_JOYSTICK) != null }

        /**
         * A real controller. Phones list built-in inputs as gamepads or
         * joysticks too (Xiaomi's fingerprint readers, uinput-fpc and
         * uinput-goodix; gpio keys; shoulder triggers), which hid the touch
         * controls as if a controller were connected: a controller here also
         * has a stick, a hat or an A button, and isn't one of those by name.
         */
        fun isPad(d: InputDevice?): Boolean {
            if (d == null || d.isVirtual) return false
            if (!d.supportsSource(InputDevice.SOURCE_GAMEPAD) && !d.supportsSource(InputDevice.SOURCE_JOYSTICK)) return false
            val name = d.name.lowercase()
            if (BUILT_IN.any { it in name }) return false
            val stick = (d.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_JOYSTICK) != null &&
                d.getMotionRange(MotionEvent.AXIS_Y, InputDevice.SOURCE_JOYSTICK) != null) ||
                d.getMotionRange(MotionEvent.AXIS_HAT_X, InputDevice.SOURCE_JOYSTICK) != null
            return stick || d.hasKeys(KeyEvent.KEYCODE_BUTTON_A)[0]
        }

        // Names of built-in inputs that claim to be gamepads.
        private val BUILT_IN = listOf("uinput", "fpc", "goodix", "fingerprint", "gpio", "gf_input",
            "silead", "egis", "qwerty", "virtual", "xiaomi-touch", "touchscreen", "pmic", "keypad")

        /** The first controller connected, or null. */
        fun connectedPad(): InputDevice? =
            InputDevice.getDeviceIds().asSequence().mapNotNull(InputDevice::getDevice).firstOrNull(::isPad)

        /** source[target] from launcher.cfg's pad.* keys (as PadMapFrom). */
        /** Guide (Home, PS): not a game control; only the menu button uses it. */
        const val GUIDE = 16
        /** The controls' bits (no Guide). */
        const val CONTROLS = (1 shl COUNT) - 1

        /** Menu button choices before rebinding (pad_remap.h kMenuPresets): none, Guide, Back + Start, LS + RS. */
        val MENU_PRESETS = intArrayOf(0, 1 shl GUIDE, (1 shl 8) or (1 shl 9), (1 shl 10) or (1 shl 11))

        /** launcher.cfg menu_button= ("back+start", "guide"): bit = control, GUIDE for Guide. */
        fun menuButtons(config: LauncherConfig): Int = buttons(config["menu_button"])

        private fun buttons(value: String?): Int {
            var mask = 0
            for (part in (value ?: "").split('+')) {
                if (part == "guide") mask = mask or (1 shl GUIDE)
                else NAMES.indexOf(part).takeIf { it >= 0 }?.let { mask = mask or (1 shl it) }
            }
            return mask
        }

        fun setMenuButtons(config: LauncherConfig, mask: Int) {
            config["menu_button"] = buttonsName(mask).ifEmpty { "off" }
        }

        private fun buttonsName(mask: Int): String {
            val parts = ArrayList<String>()
            if (mask and (1 shl GUIDE) != 0) parts += "guide"
            for (c in 0 until COUNT) if (mask and (1 shl c) != 0) parts += NAMES[c]
            return parts.joinToString("+")
        }

        /** launcher.cfg trace_button= (as menu_button=; empty: none): traces the next frame in game. */
        fun traceButtons(config: LauncherConfig): Int = buttons(config["trace_button"])

        fun setTraceButtons(config: LauncherConfig, mask: Int) {
            config["trace_button"] = buttonsName(mask)
        }

        fun map(config: LauncherConfig): IntArray = IntArray(COUNT) { target ->
            NAMES.indexOf(config["pad.${NAMES[target]}"] ?: "").takeIf { it >= 0 } ?: target
        }
    }
}

/**
 * The live view (as LauncherDialog::DrawController's test): the triggers,
 * the sticks with their deadzones shaded, and the buttons lit as the game
 * sees them after the remap.
 */
/**
 * Controls › Test: the controller as the game sees it (after the remap).
 * On top, the buttons laid out like a controller on a 3 × 11 grid: the
 * d-pad at the left, Select / PS / Start in the middle, the face buttons at
 * the right; then LB / LS / RS / RB; then the triggers and sticks.
 */
class PadTestView @JvmOverloads constructor(context: Context, attrs: AttributeSet? = null) : View(context, attrs) {

    var state = PadState()
    var map = IntArray(PadState.COUNT) { it }
    var deadzoneLeft = 0f
    var deadzoneRight = 0f
    /** Chip labels, in PadState order. */
    var labels = arrayOf("A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start", "LS", "RS", "Up", "Down", "Left", "Right")
    /** Whose prompts (PlayStation: the face buttons as shapes, Guide as PS). */
    var style: PadStyle = PadStyle.XboxPadStyle
        set(value) { field = value; invalidate() }
    private val playStation get() = style.playStation
    private val art = HashMap<Int, android.graphics.drawable.Drawable>()

    private val density = resources.displayMetrics.density
    private val scaled = resources.displayMetrics.scaledDensity
    private val line = ContextCompat.getColor(context, R.color.panel_text)
    private val accent = ContextCompat.getColor(context, R.color.accent)
    private val field = ContextCompat.getColor(context, R.color.field)
    private val light = ContextCompat.getColor(context, R.color.sidebar_text_selected)
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = 1.5f * density }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = 13 * scaled }
    private val rect = RectF()
    private val path = Path()

    // Layout, from the width.
    private var radius = 0f
    private var barW = 0f
    private var gap = 0f
    private var chipH = 0f
    private var chipGap = 0f
    private var cell = 0f

    init {
        LauncherArt.regularFont(context)?.let { text.typeface = it }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec).toFloat()
        barW = 18 * density
        gap = 18 * density
        // LT, L, R, RT across the width; no bigger than 64dp a stick.
        radius = min(64 * density, (w - 2 * barW - 3 * gap) / 4)
        chipH = 34 * density
        chipGap = 6 * density
        cell = min(44 * density, (w - 10 * chipGap) / 11)
        var h = 3 * cell + 2 * chipGap + gap + chipH + gap * 0.5f + radius * 2 + text.textSize + 10 * density
        // No taller than the page shows at once (a phone in landscape): the
        // whole controller on screen, without scrolling.
        val room = visibleRoom() - 48 * density  // the controller's name above, the margins
        val fixed = text.textSize + 10 * density
        if (room > fixed && h > room) {
            val k = max(0.4f, (room - fixed) / (h - fixed))
            radius *= k; cell *= k; chipH *= k; chipGap *= k; gap *= k; barW *= k
            h = 3 * cell + 2 * chipGap + gap + chipH + gap * 0.5f + radius * 2 + fixed
        }
        setMeasuredDimension(w.toInt(), h.toInt())
    }

    /** The height of the scrolling page around this view (else the screen's). */
    private fun visibleRoom(): Float {
        var p = parent
        while (p != null) {
            if (p is androidx.core.widget.NestedScrollView && p.height > 0) return p.height.toFloat()
            p = p.parent
        }
        return resources.displayMetrics.heightPixels * 0.75f
    }

    private fun mappedDown(target: Int): Boolean = state.down(map[target])

    private fun mappedTrigger(target: Int): Float = when (val source = map[target]) {
        PadState.LT -> state.lt
        PadState.RT -> state.rt
        else -> if (state.down(source)) 1f else 0f
    }

    /** A key at rect: filled when down, its label (text) centred, shrunk to fit. */
    private fun key(canvas: Canvas, down: Boolean, label: String?) {
        fill.color = if (down) accent else field
        val r = 4 * density
        canvas.drawRoundRect(rect, r, r, fill)
        stroke.color = line
        canvas.drawRoundRect(rect, r, r, stroke)
        if (label == null) return
        text.color = if (down) light else line
        val size = text.textSize
        val tw = text.measureText(label)
        val room = rect.width() - 6 * density
        if (tw > room) text.textSize = size * room / tw
        canvas.drawText(label, rect.centerX() - text.measureText(label) / 2,
            rect.centerY() + text.textSize * 0.35f, text)
        text.textSize = size
    }

    /**
     * A control's key: its Kenney art (the family's, PadStyle.testArt) on the
     * key, else its label; dimmed while up.
     */
    private fun artKey(canvas: Canvas, down: Boolean, control: Int, label: String?) {
        val id = style.testArt(control)
        val d = if (id == 0) null else art.getOrPut(id) { ContextCompat.getDrawable(context, id)!!.mutate() }
        if (d == null) {
            key(canvas, down, label)
            return
        }
        key(canvas, down, null)
        val size = min(rect.width(), rect.height()) * 0.9f
        val l = (rect.centerX() - size / 2).toInt()
        val t = (rect.centerY() - size / 2).toInt()
        d.setBounds(l, t, l + size.toInt(), t + size.toInt())
        d.alpha = if (down) 255 else 200
        d.draw(canvas)
        if (control == PadState.GUIDE && playStation) {
            // The ring's "PS".
            val old = text.textSize
            text.textSize = size * 0.28f
            text.color = if (down) light else line
            canvas.drawText("PS", rect.centerX() - text.measureText("PS") / 2, rect.centerY() + text.textSize * 0.35f, text)
            text.textSize = old
        }
    }

    /** The symbol of a d-pad direction (an arrow head) or PlayStation face button. */
    private fun symbol(canvas: Canvas, down: Boolean, control: Int) {
        val c = if (down) light else line
        val cx = rect.centerX()
        val cy = rect.centerY()
        val s = rect.width() * 0.22f
        fill.color = c
        stroke.color = c
        path.reset()
        when (control) {
            PadState.UP -> { path.moveTo(cx, cy - s); path.lineTo(cx + s, cy + s * 0.7f); path.lineTo(cx - s, cy + s * 0.7f) }
            PadState.DOWN -> { path.moveTo(cx, cy + s); path.lineTo(cx + s, cy - s * 0.7f); path.lineTo(cx - s, cy - s * 0.7f) }
            PadState.LEFT -> { path.moveTo(cx - s, cy); path.lineTo(cx + s * 0.7f, cy - s); path.lineTo(cx + s * 0.7f, cy + s) }
            PadState.RIGHT -> { path.moveTo(cx + s, cy); path.lineTo(cx - s * 0.7f, cy - s); path.lineTo(cx - s * 0.7f, cy + s) }
            PadState.A -> { // cross
                canvas.drawLine(cx - s, cy - s, cx + s, cy + s, stroke)
                canvas.drawLine(cx - s, cy + s, cx + s, cy - s, stroke)
            }
            PadState.B -> canvas.drawCircle(cx, cy, s, stroke)  // circle
            PadState.X -> canvas.drawRect(cx - s * 0.85f, cy - s * 0.85f, cx + s * 0.85f, cy + s * 0.85f, stroke)  // square
            PadState.Y -> { // triangle
                path.moveTo(cx, cy - s); path.lineTo(cx + s, cy + s * 0.75f); path.lineTo(cx - s, cy + s * 0.75f); path.close()
                canvas.drawPath(path, stroke)
                stroke.color = line
                return
            }
        }
        if (control in PadState.UP..PadState.RIGHT) {
            path.close()
            canvas.drawPath(path, fill)
        }
        stroke.color = line
    }

    override fun onDraw(canvas: Canvas) {
        stroke.color = line
        text.color = line

        // Top to bottom: the controller grid, LB LS RS RB, the triggers and sticks.
        val gridTop = 0f
        val shoulderTop = 3 * cell + 2 * chipGap + gap
        val shoulders = intArrayOf(PadState.LB, PadState.LS, PadState.RS, PadState.RB)
        val shoulderW = (width - 3 * chipGap) / 4
        shoulders.forEachIndexed { i, c ->
            val left = i * (shoulderW + chipGap)
            rect.set(left, shoulderTop, left + shoulderW, shoulderTop + chipH)
            artKey(canvas, mappedDown(c), c, labels[c])
        }

        val sticksW = 2 * barW + 4 * radius + 3 * gap
        var x = (width - sticksW) / 2
        val top = shoulderTop + chipH + gap * 0.5f
        fun trigger(value: Float, label: String) {
            rect.set(x, top, x + barW, top + radius * 2)
            fill.color = field
            canvas.drawRect(rect, fill)
            val h = rect.height() * value.coerceIn(0f, 1f)
            fill.color = if (value > 30f / 255f) accent else 0x28000000
            canvas.drawRect(rect.left, rect.bottom - h, rect.right, rect.bottom, fill)
            canvas.drawRect(rect, stroke)
            text.color = line
            canvas.drawText(label, x, top + radius * 2 + text.textSize + 4 * density, text)
            x += barW + gap
        }
        fun stick(sx: Float, sy: Float, deadzone: Float, label: String) {
            val cx = x + radius
            val cy = top + radius
            fill.color = field
            canvas.drawCircle(cx, cy, radius, fill)
            if (deadzone > 0) {
                fill.color = 0x28000000
                canvas.drawCircle(cx, cy, radius * deadzone, fill)
            }
            canvas.drawCircle(cx, cy, radius, stroke)
            val moving = sqrt(sx * sx + sy * sy) > deadzone && (abs(sx) > 0.01f || abs(sy) > 0.01f)
            fill.color = if (moving) accent else line
            canvas.drawCircle(cx + sx.coerceIn(-1f, 1f) * radius, cy - sy.coerceIn(-1f, 1f) * radius, 7 * density, fill)
            text.color = line
            canvas.drawText(String.format("%s %+.2f %+.2f", label, sx, sy), x, top + radius * 2 + text.textSize + 4 * density, text)
            x += radius * 2 + gap
        }
        trigger(mappedTrigger(PadState.LT), labels[PadState.LT])
        stick(state.lx, state.ly, deadzoneLeft, "L")
        stick(state.rx, state.ry, deadzoneRight, "R")
        trigger(mappedTrigger(PadState.RT), labels[PadState.RT])

        // The 3 × 11 grid, centred, on top.
        val gridLeft = (width - (11 * cell + 10 * chipGap)) / 2
        fun at(row: Int, col: Int) {
            val l = gridLeft + col * (cell + chipGap)
            val t = gridTop + row * (cell + chipGap)
            rect.set(l, t, l + cell, t + cell)
        }
        // D-pad diamond (columns 0-2).
        for ((c, rc) in listOf(PadState.UP to (0 to 1), PadState.LEFT to (1 to 0),
                PadState.RIGHT to (1 to 2), PadState.DOWN to (2 to 1))) {
            at(rc.first, rc.second)
            val down = mappedDown(c)
            if (style.testArt(c) != 0) {
                artKey(canvas, down, c, null)
            } else {
                key(canvas, down, null)
                symbol(canvas, down, c)
            }
        }
        // Select, Guide / PS, Start: the middle row over columns 3-7.
        val midLeft = gridLeft + 3 * (cell + chipGap)
        val midW = 5 * cell + 4 * chipGap
        val midChip = (midW - 2 * chipGap) / 3
        val midTop = gridTop + cell + chipGap
        val middle = listOf(Triple(PadState.BACK, labels[PadState.BACK], mappedDown(PadState.BACK)),
            Triple(PadState.GUIDE, style.guide(context), state.down(PadState.GUIDE)),
            Triple(PadState.START, labels[PadState.START], mappedDown(PadState.START)))
        middle.forEachIndexed { i, (control, label, down) ->
            val l = midLeft + i * (midChip + chipGap)
            rect.set(l, midTop, l + midChip, midTop + cell)
            artKey(canvas, down, control, label)
        }
        // Face diamond (columns 8-10): Y / Triangle top, X / Square left,
        // B / Circle right, A / Cross bottom.
        for ((c, rc) in listOf(PadState.Y to (0 to 9), PadState.X to (1 to 8),
                PadState.B to (1 to 10), PadState.A to (2 to 9))) {
            at(rc.first, rc.second)
            val down = mappedDown(c)
            if (style.testArt(c) == 0 && playStation) {
                key(canvas, down, null)
                symbol(canvas, down, c)
            } else {
                artKey(canvas, down, c, labels[c])
            }
        }
    }
}
