package org.asurawrath.recompiled

import android.app.Activity
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.os.SystemClock
import android.view.Choreographer
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min

/**
 * How a controller moves through the launcher, as the desktop's
 * (src/ui/launcher_nav.h). LauncherActivity handles what both share (B, LB /
 * RB sections, LT / RT pages, Start, the Test and Setup sections taking the
 * controller) and gives the rest here.
 *   [FocusNav]: Android's focus, item to item (the D-pad and left stick move
 *               it, A presses).
 *   [CursorNav]: a pointer, as a mouse (the left stick moves it, the D-pad
 *               nudges it, A taps, the right stick scrolls).
 * Chosen in Controls › Controller (launcher.cfg pad_nav=, pad_cursor_speed=,
 * shared with the desktop); the cursor by default.
 */
interface MenuNav {
    /** A controller key (D-pad, A). Returns whether it was taken. */
    fun onKey(event: KeyEvent): Boolean
    /** A controller's sticks. Returns whether they were taken. */
    fun onMotion(event: MotionEvent): Boolean
    /** A touch on the screen (not one of the cursor's own). */
    fun onTouch() {}
    /** A new page or section puts the focus on its first item (FocusNav only). */
    val movesFocus: Boolean
    /** Gone: the other one was chosen. */
    fun stop() {}

    companion object {
        /** launcher.cfg pad_nav= (0 focus, 1 cursor: the default). */
        fun cursorChosen(config: LauncherConfig) = config.int("pad_nav", 1) == 1
        /** launcher.cfg pad_cursor_speed=, % (25..300). */
        fun speed(config: LauncherConfig) = config.int("pad_cursor_speed", 100).coerceIn(25, 300)
    }
}

/** Android's own focus navigation; [firstFocus] when nothing has the focus yet (after touching). */
class FocusNav(private val activity: Activity, private val firstFocus: () -> View?) : MenuNav {
    override val movesFocus = true

    override fun onKey(event: KeyEvent): Boolean {
        if (event.action != KeyEvent.ACTION_DOWN || activity.currentFocus != null) return false
        return firstFocus()?.requestFocus() == true
    }

    override fun onMotion(event: MotionEvent) = false  // Android turns the stick into D-pad keys
}

/**
 * A pointer over the launcher (its own view on top of the content): the
 * left stick moves it ([speed]: 100% crosses the screen in about 2 s, as the
 * desktop's), the D-pad nudges it, A taps where it is (held: drags, for
 * sliders), the right stick scrolls what is under it. Shown when the
 * controller moves it; a touch hides it. Popups and dialogs (their own
 * windows) keep Android's focus: the D-pad and A work there as ever.
 */
class CursorNav(private val activity: Activity, private var speed: Int) : MenuNav {
    override val movesFocus = false

    private val content = activity.findViewById<FrameLayout>(android.R.id.content)
    private val view = PointerView(activity).also {
        content.addView(it, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
    }
    private var x = -1f
    private var y = -1f
    private var lx = 0f
    private var ly = 0f
    private var rx = 0f
    private var ry = 0f
    private var lastFrame = 0L
    private var running = false
    private var pressDown = 0L  // A held: its touch's down time (0: not held)
    /** Our own touches, not to hide the pointer. */
    var dispatching = false
        private set

    fun setSpeed(percent: Int) { speed = percent }

    override fun onKey(event: KeyEvent): Boolean {
        val code = event.keyCode
        if (code == KeyEvent.KEYCODE_BUTTON_A || code == KeyEvent.KEYCODE_DPAD_CENTER) {
            show()
            when (event.action) {
                KeyEvent.ACTION_DOWN -> if (event.repeatCount == 0) touch(MotionEvent.ACTION_DOWN)
                KeyEvent.ACTION_UP -> touch(MotionEvent.ACTION_UP)
            }
            return true
        }
        val (dx, dy) = when (code) {
            KeyEvent.KEYCODE_DPAD_LEFT -> -1 to 0
            KeyEvent.KEYCODE_DPAD_RIGHT -> 1 to 0
            KeyEvent.KEYCODE_DPAD_UP -> 0 to -1
            KeyEvent.KEYCODE_DPAD_DOWN -> 0 to 1
            else -> return false
        }
        if (event.action == KeyEvent.ACTION_DOWN) {
            show()
            val step = 12 * activity.resources.displayMetrics.density
            moveTo(x + dx * step, y + dy * step)
        }
        return true
    }

    override fun onMotion(event: MotionEvent): Boolean {
        if (event.source and InputDevice.SOURCE_JOYSTICK != InputDevice.SOURCE_JOYSTICK ||
            event.action != MotionEvent.ACTION_MOVE) return false
        lx = dead(event.getAxisValue(MotionEvent.AXIS_X))
        ly = dead(event.getAxisValue(MotionEvent.AXIS_Y))
        rx = dead(event.getAxisValue(MotionEvent.AXIS_Z))
        ry = dead(event.getAxisValue(MotionEvent.AXIS_RZ))
        // The D-pad as a hat: left to Android (it sends D-pad keys, nudging).
        if (lx != 0f || ly != 0f || rx != 0f || ry != 0f) {
            show()
            start()
        }
        val hat = event.getAxisValue(MotionEvent.AXIS_HAT_X) != 0f || event.getAxisValue(MotionEvent.AXIS_HAT_Y) != 0f
        return !hat
    }

    override fun onTouch() {
        if (!dispatching) view.isVisible(false)
    }

    override fun stop() {
        running = false
        if (pressDown != 0L) touch(MotionEvent.ACTION_CANCEL)
        content.removeView(view)
    }

    private fun dead(v: Float) = if (abs(v) < 0.2f) 0f else (v - 0.2f * Math.signum(v)) / 0.8f

    private fun show() {
        if (x < 0) {
            x = content.width / 2f
            y = content.height / 2f
        }
        view.bringToFront()
        view.isVisible(true)
        view.at(x, y)
    }

    private fun moveTo(nx: Float, ny: Float) {
        x = nx.coerceIn(0f, max(0f, content.width - 1f))
        y = ny.coerceIn(0f, max(0f, content.height - 1f))
        view.at(x, y)
        if (pressDown != 0L) touch(MotionEvent.ACTION_MOVE)
    }

    private fun start() {
        if (running) return
        running = true
        lastFrame = 0L
        Choreographer.getInstance().postFrameCallback(frame)
    }

    private val frame = object : Choreographer.FrameCallback {
        override fun doFrame(now: Long) {
            if (!running) return
            val dt = if (lastFrame == 0L) 1f / 60 else min((now - lastFrame) / 1e9f, 0.1f)
            lastFrame = now
            if (lx == 0f && ly == 0f && rx == 0f && ry == 0f) {
                running = false
                return
            }
            if (lx != 0f || ly != 0f) {
                // Gentle near the middle of the stick, for small targets.
                val across = max(content.width, content.height) * 0.5f * speed / 100f
                moveTo(x + curve(lx) * across * dt, y + curve(ly) * across * dt)
            }
            if (rx != 0f || ry != 0f) scroll(-rx * dt * 12f, -ry * dt * 12f)
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    private fun curve(v: Float) = v * abs(v)

    /** A touch where the pointer is, through the window (as a finger's). */
    private fun touch(action: Int) {
        val now = SystemClock.uptimeMillis()
        if (action == MotionEvent.ACTION_DOWN) pressDown = now
        if (pressDown == 0L) return
        val at = IntArray(2).also { content.getLocationInWindow(it) }
        val event = MotionEvent.obtain(pressDown, now, action, x + at[0], y + at[1], 0)
        event.source = InputDevice.SOURCE_TOUCHSCREEN
        dispatching = true
        try {
            activity.window.decorView.dispatchTouchEvent(event)
        } finally {
            dispatching = false
            event.recycle()
        }
        if (action != MotionEvent.ACTION_DOWN && action != MotionEvent.ACTION_MOVE) pressDown = 0L
    }

    /** The right stick: a mouse wheel's scroll under the pointer. */
    private fun scroll(h: Float, v: Float) {
        val at = IntArray(2).also { content.getLocationInWindow(it) }
        val props = arrayOf(MotionEvent.PointerProperties().apply { id = 0; toolType = MotionEvent.TOOL_TYPE_MOUSE })
        val coords = arrayOf(MotionEvent.PointerCoords().apply {
            this.x = this@CursorNav.x + at[0]
            this.y = this@CursorNav.y + at[1]
            setAxisValue(MotionEvent.AXIS_VSCROLL, v)
            setAxisValue(MotionEvent.AXIS_HSCROLL, -h)
        })
        val now = SystemClock.uptimeMillis()
        val event = MotionEvent.obtain(now, now, MotionEvent.ACTION_SCROLL, 1, props, coords,
            0, 0, 1f, 1f, 0, 0, InputDevice.SOURCE_MOUSE, 0)
        try {
            activity.window.decorView.dispatchGenericMotionEvent(event)
        } finally {
            event.recycle()
        }
    }
}

/** The cursor's arrow, drawn over the launcher; it takes no touches. */
private class PointerView(context: Context) : View(context) {
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFF5F2EB.toInt() }
    private val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFF1A1512.toInt()
        style = Paint.Style.STROKE
        strokeJoin = Paint.Join.ROUND
    }
    private val arrow = Path()
    private var px = 0f
    private var py = 0f
    private var shown = false

    init {
        isClickable = false
        isFocusable = false
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
        val d = resources.displayMetrics.density
        edge.strokeWidth = 1.6f * d
        // A mouse pointer's arrow, its tip at (0, 0).
        arrow.moveTo(0f, 0f)
        arrow.lineTo(0f, 22 * d)
        arrow.lineTo(6 * d, 16.5f * d)
        arrow.lineTo(10 * d, 25 * d)
        arrow.lineTo(13.5f * d, 23.5f * d)
        arrow.lineTo(9.5f * d, 15 * d)
        arrow.lineTo(16.5f * d, 15 * d)
        arrow.close()
    }

    override fun onTouchEvent(event: MotionEvent) = false

    fun isVisible(show: Boolean) {
        if (shown == show) return
        shown = show
        invalidate()
    }

    fun at(x: Float, y: Float) {
        px = x
        py = y
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        if (!shown) return
        canvas.save()
        canvas.translate(px, py)
        canvas.drawPath(arrow, fill)
        canvas.drawPath(arrow, edge)
        canvas.restore()
    }
}
