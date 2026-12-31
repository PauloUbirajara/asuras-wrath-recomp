package org.asurawrath.recompiled.input

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.os.Build
import android.os.VibrationEffect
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
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.LauncherConfig
import org.asurawrath.recompiled.launcher.themeColor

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

    /**
     * Vibrates the controller at `percent` (100: half power, as a strong
     * rumble from the game): every motor at once (the default vibrator is
     * one of them, on some controllers a weak one or none). The one in use,
     * or else any controller with motors (a controller's buttons and its
     * motors can be different devices).
     */
    fun vibrate(percent: Int): Boolean {
        val pads = (listOfNotNull(device, connectedPad()) +
            InputDevice.getDeviceIds().asSequence().mapNotNull(InputDevice::getDevice).filter(::isPad)).distinctBy { it.id }
        val amplitude = min(255, 128 * percent / 100).coerceAtLeast(1)
        for (d in pads) {
            if (Build.VERSION.SDK_INT >= 31) {
                val manager = d.vibratorManager
                val ids = manager.vibratorIds
                if (ids.isEmpty()) continue
                val strength = if (ids.all { manager.getVibrator(it).hasAmplitudeControl() }) amplitude else VibrationEffect.DEFAULT_AMPLITUDE
                manager.vibrate(android.os.CombinedVibration.createParallel(VibrationEffect.createOneShot(600, strength)))
                return true
            }
            @Suppress("DEPRECATION") val vibrator = d.vibrator
            if (!vibrator.hasVibrator()) continue
            vibrator.vibrate(
                VibrationEffect.createOneShot(600, if (vibrator.hasAmplitudeControl()) amplitude else VibrationEffect.DEFAULT_AMPLITUDE),
            )
            return true
        }
        return false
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

        /** The control (PadControl order, GUIDE for Guide) a gamepad key code is, or -1. */
        fun controlForKey(keyCode: Int): Int = KEYS[keyCode] ?: -1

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
 * Controls › Test: the controller as the game sees it (after the remap),
 * laid out as the desktop's (LauncherDialog::DrawController): on top the
 * d-pad, Back / Guide / Start and the face buttons; under them LB and RB
 * over the triggers, and the sticks between (L3 / R3: the stick lit).
 * Every control is its Kenney art, dimmed while up, on the accent while down.
 */
class PadTestView @JvmOverloads constructor(context: Context, attrs: AttributeSet? = null) : View(context, attrs) {

    var state = PadState()
    var map = IntArray(PadState.COUNT) { it }
    var deadzoneLeft = 0f
    var deadzoneRight = 0f
    /** Labels, in PadState order (where a control has no art). */
    var labels = arrayOf("A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start", "LS", "RS", "Up", "Down", "Left", "Right")
    /** Whose prompts (PlayStation: Guide is PS). */
    var style: PadStyle = PadStyle.XboxPadStyle
        set(value) { field = value; invalidate() }
    private val art = HashMap<Int, android.graphics.drawable.Drawable>()

    private val density = resources.displayMetrics.density
    private val line = themeColor(context, R.attr.lc_panel_text)
    private val accent = ContextCompat.getColor(context, R.color.accent)
    private val field = themeColor(context, R.attr.lc_field)
    private val moved = themeColor(context, R.attr.lc_panel_text_dim)  // a stick's dot, moved
    private val shade = themeColor(context, R.attr.lc_panel_shade)  // a trigger at rest, the deadzone
    private val light = themeColor(context, R.attr.lc_sidebar_text_selected)
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = 1.5f * density }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG)
    private val rect = RectF()

    // The desktop's sizes (its units), times u: a stick's radius, a
    // trigger's width, the gap, a chip's size and gap; the grid's cell.
    private var u = density
    private val radius get() = 46 * u
    private val barW get() = 16 * u
    private val gap get() = 24 * u
    private val chipW get() = 58 * u
    private val chipH get() = 26 * u
    private val chipGap get() = 6 * u
    private val cell get() = (radius * 2 - 2 * chipGap) / 3
    private val step get() = cell + chipGap
    /** Guide / PS: a bit bigger than Back and Start. */
    private val guideH get() = chipH * 1.5f

    init {
        LauncherArt.regularFont(context)?.let { text.typeface = it }
    }

    // In units: the grid's and the sticks' widths, the whole height but the readouts.
    private val gridUnits: Float get() { val c = (92f - 12) / 3; val st = c + 6; return 2 * c + 4 * st + 1.5f * 24 + 3 * 58 + 2 * 6 }
    private val sticksUnits = 2 * 58f + 4 * 46 + 3 * 24
    private val heightUnits: Float get() { val c = (92f - 12) / 3; return 3 * c + 12 + 12 + 26 + 8 + 92 + 4 }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec).toFloat()
        val readout = 30 * density  // the readouts' line under the sticks
        // As wide as it may be, up to twice the desktop's size; and no taller
        // than the page shows at once (a phone in landscape): no scrolling.
        u = min(2 * density, w / max(gridUnits, sticksUnits))
        val room = visibleRoom() - 56 * density  // the title above, the margins
        if (room > readout) u = max(0.5f * density, min(u, (room - readout) / heightUnits))
        text.textSize = min(16 * density, max(11 * density, 13 * u))
        setMeasuredDimension(w.toInt(), (heightUnits * u + text.textSize + 10 * density).toInt())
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

    private fun drawable(id: Int) = art.getOrPut(id) { ContextCompat.getDrawable(context, id)!!.mutate() }

    /**
     * Art fitted in rect (by its shape): dimmed while up; while down, on the
     * accent (backdrop) or itself in the accent (the d-pad's pressed arm,
     * over its picture). False: no art.
     */
    private fun drawArt(canvas: Canvas, id: Int, down: Boolean, backdrop: Boolean = true): Boolean {
        if (id == 0) return false
        val d = drawable(id)
        val iw = d.intrinsicWidth.coerceAtLeast(1).toFloat()
        val ih = d.intrinsicHeight.coerceAtLeast(1).toFloat()
        val k = min(rect.width() / iw, rect.height() / ih)
        val w = iw * k
        val h = ih * k
        val l = rect.centerX() - w / 2
        val t = rect.centerY() - h / 2
        if (down && backdrop) {
            fill.color = accent
            val r = min(w, h) / 2
            canvas.drawRoundRect(l, t, l + w, t + h, r, r, fill)
        }
        d.setBounds(l.toInt(), t.toInt(), (l + w).toInt(), (t + h).toInt())
        d.colorFilter = if (down && !backdrop)
            android.graphics.PorterDuffColorFilter(accent, android.graphics.PorterDuff.Mode.SRC_IN) else null
        d.alpha = if (down) 255 else 150
        d.draw(canvas)
        d.colorFilter = null
        return true
    }

    /** A labelled chip at rect (a control with no art). */
    private fun chip(canvas: Canvas, label: String, down: Boolean) {
        val r = 4 * u
        fill.color = if (down) accent else field
        canvas.drawRoundRect(rect, r, r, fill)
        stroke.color = line
        canvas.drawRoundRect(rect, r, r, stroke)
        label(canvas, label, rect.centerX(), rect.centerY(), rect.width() - 4 * u, if (down) light else line)
    }

    /** Text centred on cx, cy, smaller if wider than room. */
    private fun label(canvas: Canvas, label: String, cx: Float, cy: Float, room: Float, color: Int) {
        val size = text.textSize
        val tw = text.measureText(label)
        if (tw > room && room > 0) text.textSize = size * room / tw
        text.color = color
        canvas.drawText(label, cx - text.measureText(label) / 2, cy + text.textSize * 0.35f, text)
        text.textSize = size
    }

    /** A control centred on cx, cy in a w × h box: its art, else a chip. */
    private fun control(canvas: Canvas, c: Int, cx: Float, cy: Float, w: Float, h: Float,
                        down: Boolean = mappedDown(c), name: String = labels.getOrElse(c) { "" }) {
        rect.set(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2)
        if (!drawArt(canvas, style.testArt(c), down)) chip(canvas, name, down)
    }

    override fun onDraw(canvas: Canvas) {
        val viewW = max(gridUnits, sticksUnits) * u
        val originX = (width - viewW) / 2
        val gridH = 3 * cell + 2 * chipGap
        val shoulderY = gridH + 12 * u
        val top = shoulderY + chipH + 8 * u

        // The triggers (their shoulder button over them, their art under)
        // and the sticks, centred.
        var x = originX + (viewW - sticksUnits * u) / 2
        val colW = max(barW, chipW)
        fun trigger(value: Float, t: Int, shoulder: Int) {
            control(canvas, shoulder, x + colW / 2, shoulderY + chipH / 2, chipW, chipH)
            val bx = x + (colW - barW) / 2
            rect.set(bx, top, bx + barW, top + radius * 2)
            fill.color = field
            canvas.drawRect(rect, fill)
            val h = rect.height() * value.coerceIn(0f, 1f)
            val pressed = value > 30f / 255f
            fill.color = if (pressed) accent else shade
            canvas.drawRect(rect.left, rect.bottom - h, rect.right, rect.bottom, fill)
            stroke.color = line
            canvas.drawRect(rect, stroke)
            val lh = text.textSize * 1.4f
            control(canvas, t, x + colW / 2, top + radius * 2 + 2 * u + lh / 2, lh * 2, lh, pressed)
            x += colW + gap
        }
        fun stick(sx: Float, sy: Float, deadzone: Float, name: String, click: Int) {
            val cx = x + radius
            val cy = top + radius
            val pressed = mappedDown(click)
            fill.color = if (pressed) accent else field  // L3 / R3: the whole stick
            canvas.drawCircle(cx, cy, radius, fill)
            if (deadzone > 0) {
                fill.color = shade
                canvas.drawCircle(cx, cy, radius * deadzone, fill)
            }
            stroke.color = line
            canvas.drawCircle(cx, cy, radius, stroke)
            // Moved (past the deadzone): a lighter tone; orange is L3 / R3's.
            val moving = sqrt(sx * sx + sy * sy) > deadzone && (abs(sx) > 0.01f || abs(sy) > 0.01f)
            fill.color = if (moving && !pressed) moved else line
            canvas.drawCircle(cx + sx.coerceIn(-1f, 1f) * radius, cy - sy.coerceIn(-1f, 1f) * radius, 6 * u, fill)
            label(canvas, String.format("%s  %+.2f %+.2f", name, sx, sy), cx,
                top + radius * 2 + 2 * u + text.textSize * 0.7f, radius * 2 + gap * 0.8f, line)
            x += radius * 2 + gap
        }
        trigger(mappedTrigger(PadState.LT), PadState.LT, PadState.LB)
        stick(state.lx, state.ly, deadzoneLeft, "L", PadState.LS)
        stick(state.rx, state.ry, deadzoneRight, "R", PadState.RS)
        trigger(mappedTrigger(PadState.RT), PadState.RT, PadState.RB)

        // On top: the d-pad, Back / Guide / Start, the face buttons.
        val gridX = originX + (viewW - gridUnits * u) / 2
        val y1 = step + cell / 2  // the middle row
        val dx = gridX + cell / 2 + step  // the d-pad's centre
        val half = step + cell / 2
        rect.set(dx - half, y1 - half, dx + half, y1 + half)
        if (drawArt(canvas, style.dpadNone, false)) {
            for (d in PadState.UP..PadState.RIGHT) {
                if (mappedDown(d)) {
                    rect.set(dx - half, y1 - half, dx + half, y1 + half)
                    drawArt(canvas, style.testArt(d), true, backdrop = false)
                }
            }
        }
        var mx = dx + step + cell / 2 + gap * 0.75f + chipW / 2
        control(canvas, PadState.BACK, mx, y1, chipW, chipH)
        mx += chipW + chipGap
        // Guide never reaches the game: as the controller has it.
        val guideDown = state.down(PadState.GUIDE)
        rect.set(mx - chipW / 2, y1 - guideH / 2, mx + chipW / 2, y1 + guideH / 2)
        if (drawArt(canvas, style.guideArt, guideDown)) {
            if (style.playStation) label(canvas, "PS", mx, y1, guideH * 0.6f,
                if (guideDown) light else (line and 0x00FFFFFF) or (150 shl 24))
        } else {
            chip(canvas, style.guide(context), guideDown)
        }
        mx += chipW + chipGap
        control(canvas, PadState.START, mx, y1, chipW, chipH)
        val fx = mx + chipW / 2 + gap * 0.75f + cell / 2 + step
        for ((c, at) in listOf(PadState.Y to (fx to y1 - step), PadState.X to (fx - step to y1),
                PadState.B to (fx + step to y1), PadState.A to (fx to y1 + step))) {
            control(canvas, c, at.first, at.second, cell, cell)
        }
    }
}
