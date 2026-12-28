package org.asurawrath.recompiled.launcher

import android.app.Activity
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.ColorMatrixColorFilter
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.os.SystemClock
import android.view.Choreographer
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.game.GameProgress
import org.asurawrath.recompiled.input.PadState

/**
 * How a controller moves through the launcher, as the desktop's
 * (src/ui/launcher_nav.h): a pointer, as a mouse ([CursorNav]).
 * LauncherActivity handles what it shares with the desktop (B, LB / RB
 * sections, LT / RT pages, Start, the Test and Setup sections taking the
 * controller) and gives the rest here. How the pointer looks is a
 * [CursorLook]: [GameCursor] (the game's own menu cursor, by default),
 * [RingCursor] (the desktop's first), [ArrowCursor] (a mouse pointer's).
 * Chosen in Controls › Controller (launcher.cfg pad_cursor=, pad_cursor_speed=,
 * as the desktop's).
 */
interface CursorLook {
    /** Drawn with its tip (or middle) at (0, 0); [size] is a ring's radius in pixels. */
    fun draw(canvas: Canvas, size: Float, pressed: Boolean)

    companion object {
        /** launcher.cfg pad_cursor= names, in the order Controls › Controller lists them. */
        val NAMES = listOf("game", "ring", "arrow")

        fun chosen(config: LauncherConfig) = config["pad_cursor"].takeIf { it in NAMES } ?: "game"

        /** launcher.cfg pad_cursor_speed=, % (25..300). */
        fun speed(config: LauncherConfig) = config.int("pad_cursor_speed", 100).coerceIn(25, 300)

        /** launcher.cfg pad_cursor_size=, % (50..250). */
        fun size(config: LauncherConfig) = config.int("pad_cursor_size", 100).coerceIn(50, 250)

        /** The look by name; the game's without its picture (no game folder yet) is the arrow. */
        fun of(name: String, gameArt: Bitmap?): CursorLook = when {
            name == "ring" -> RingCursor()
            name == "game" && gameArt != null -> GameCursor(gameArt)
            else -> ArrowCursor()
        }

        /**
         * The game's cursor (Buttons_I4E in Startup.xxx, 64 x 64): extracted
         * with Progress's pictures (game_assets.cpp ExtractChapterArt) as
         * cursor_game.rgba ("RGBA", u32 width, u32 height, the pixels).
         */
        fun gameArt(context: Context): Bitmap? = try {
            val bytes = File(GameProgress.picturesDir(context), "cursor_game.rgba").readBytes()
            val head = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            val w = head.getInt(4)
            val h = head.getInt(8)
            if (String(bytes, 0, 4, Charsets.US_ASCII) != "RGBA" || w !in 1..1024 || h !in 1..1024 ||
                bytes.size < 12 + w * h * 4) null
            else {
                // RGBA bytes to ARGB ints, premultiplied as Bitmap wants.
                val pixels = IntArray(w * h) { i ->
                    val o = 12 + i * 4
                    val a = bytes[o + 3].toInt() and 0xFF
                    fun c(k: Int) = (bytes[o + k].toInt() and 0xFF) * a / 255
                    (a shl 24) or (c(0) shl 16) or (c(1) shl 8) or c(2)
                }
                Bitmap.createBitmap(pixels, w, h, Bitmap.Config.ARGB_8888)
            }
        } catch (_: Exception) {
            null
        }
    }
}

/** A ring with a dot (the desktop's RingCursor). */
class RingCursor : CursorLook {
    private val back = Paint(Paint.ANTI_ALIAS_FLAG)
    private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        color = 0xEBFAF6EE.toInt()
    }
    private val dot = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFCC542E.toInt() }

    override fun draw(canvas: Canvas, size: Float, pressed: Boolean) {
        back.color = if (pressed) 0xAA14100E.toInt() else 0x6E14100E
        ring.strokeWidth = max(2f, size / 5)
        canvas.drawCircle(0f, 0f, size, back)
        canvas.drawCircle(0f, 0f, size, ring)
        canvas.drawCircle(0f, 0f, max(2f, size / 4), dot)
    }
}

/** A mouse pointer's arrow, its tip at (0, 0) (the desktop's ArrowCursor). */
class ArrowCursor : CursorLook {
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFF1A1512.toInt()
        style = Paint.Style.STROKE
        strokeJoin = Paint.Join.ROUND
    }
    private val arrow = Path().apply {
        moveTo(0f, 0f)
        lineTo(0f, 22f)
        lineTo(6f, 16.5f)
        lineTo(10f, 25f)
        lineTo(13.5f, 23.5f)
        lineTo(9.5f, 15f)
        lineTo(16.5f, 15f)
        close()
    }

    override fun draw(canvas: Canvas, size: Float, pressed: Boolean) {
        val k = size / 10f
        fill.color = if (pressed) 0xFFD6CEC0.toInt() else 0xFFF5F2EB.toInt()
        edge.strokeWidth = 1.6f
        canvas.save()
        canvas.scale(k, k)
        canvas.drawPath(arrow, fill)
        canvas.drawPath(arrow, edge)
        canvas.restore()
    }
}

/**
 * The game's menu cursor: its diamond (44 of the picture's 64 high) with the
 * tip at (32, 20), tilted as a mouse pointer (30 degrees, the tip up and left).
 */
class GameCursor(private val art: Bitmap) : CursorLook {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
    private val dim = ColorMatrixColorFilter(floatArrayOf(
        0.8f, 0f, 0f, 0f, 0f, 0f, 0.75f, 0f, 0f, 0f, 0f, 0f, 0.7f, 0f, 0f, 0f, 0f, 0f, 1f, 0f))
    private val to = RectF()

    override fun draw(canvas: Canvas, size: Float, pressed: Boolean) {
        val k = 3.4f * size / 44f * 64f / art.height
        paint.colorFilter = if (pressed) dim else null
        to.set(-art.width / 2f * k, -art.height * 20f / 64f * k, art.width / 2f * k, art.height * 44f / 64f * k)
        canvas.save()
        canvas.rotate(-30f)
        canvas.drawBitmap(art, null, to, paint)
        canvas.restore()
    }
}

/**
 * A pointer over the launcher (its own view on top of the content): the
 * left stick moves it ([speed]: 100% crosses the screen in about 2 s, as the
 * desktop's), the D-pad nudges it, A taps where it is (held: drags, for
 * sliders), the right stick scrolls what is under it. Shown when the
 * controller moves it; a touch hides it. Popups and dialogs (their own
 * windows) keep Android's focus: the D-pad and A work there as ever.
 */
class CursorNav(private val activity: Activity, private var speed: Int, look: CursorLook) {
    private val content = activity.findViewById<FrameLayout>(android.R.id.content)
    private val view = PointerView(activity, look).also {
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
    private var dispatching = false

    fun setSpeed(percent: Int) { speed = percent }

    fun setSize(percent: Int) { view.scale = percent / 100f }

    fun setLook(look: CursorLook) { view.look = look }

    /** A controller key (D-pad, A). Returns whether it was taken. */
    fun onKey(event: KeyEvent): Boolean {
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

    /**
     * A controller's sticks, as [PadState] read them (-1..1, up positive):
     * its axes for the right stick (Z/RZ or RX/RY, where Z/RZ are the
     * triggers; a trigger at rest read as a stick scrolled the page up for
     * good) and the controller's setup. Returns whether they were taken.
     */
    fun onMotion(event: MotionEvent, pad: PadState): Boolean {
        if (event.source and InputDevice.SOURCE_JOYSTICK != InputDevice.SOURCE_JOYSTICK ||
            event.action != MotionEvent.ACTION_MOVE) return false
        lx = dead(pad.lx)
        ly = dead(-pad.ly)
        rx = dead(pad.rx)
        ry = dead(-pad.ry)
        // The D-pad as a hat: left to Android (it sends D-pad keys, nudging).
        if (lx != 0f || ly != 0f || rx != 0f || ry != 0f) {
            show()
            start()
        }
        val hat = event.getAxisValue(MotionEvent.AXIS_HAT_X) != 0f || event.getAxisValue(MotionEvent.AXIS_HAT_Y) != 0f
        return !hat
    }

    /** Over views added after it (a dropdown's choices). */
    fun raise() = view.bringToFront()

    /** Hidden until the controller moves it again (a dropdown's list open over it). */
    fun hide() {
        lx = 0f; ly = 0f; rx = 0f; ry = 0f
        view.isVisible(false)
    }

    /** A touch on the screen: the pointer hides (not for its own taps). */
    fun onTouch() {
        if (!dispatching) view.isVisible(false)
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
        // The focus off the buttons; not off a text field the cursor tapped (typing there).
        if (!view.isFocused && activity.currentFocus?.onCheckIsTextEditor() != true) view.requestFocus()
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
            if (rx != 0f || ry != 0f) {
                // As the desktop's wheel: about a screen and a half a second
                // at full tilt (down the page for the stick down).
                val rate = content.height * 1.5f * dt
                scroll(curve(rx) * rate, curve(ry) * rate)
            }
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
        view.pressed(pressDown != 0L)
    }

    /** Scroll left over from a frame (scrollBy takes whole pixels). */
    private var restX = 0f
    private var restY = 0f

    /**
     * The right stick: scrolls what is under the pointer by [h] / [v]
     * pixels, the innermost view there that can scroll that way (a list, the
     * page). Not a mouse wheel's event: ScrollView took those in steps, and
     * not at all in some views.
     */
    private fun scroll(h: Float, v: Float) {
        restX += h; restY += v
        val dx = restX.toInt(); val dy = restY.toInt()
        restX -= dx; restY -= dy
        if (dx == 0 && dy == 0) return
        val at = IntArray(2).also { content.getLocationInWindow(it) }
        val root = activity.window.decorView as? ViewGroup ?: return
        val wx = x + at[0]; val wy = y + at[1]
        val target = viewsAt(root, wx, wy).lastOrNull { view ->
            (dy != 0 && view.canScrollVertically(dy)) || (dx != 0 && view.canScrollHorizontally(dx))
        } ?: return
        target.scrollBy(if (target.canScrollHorizontally(dx)) dx else 0, if (target.canScrollVertically(dy)) dy else 0)
    }

    /** The shown views under a window point, outermost first. */
    private fun viewsAt(root: View, wx: Float, wy: Float): List<View> {
        val found = ArrayList<View>()
        fun walk(v: View) {
            if (!v.isShown || v === view) return
            val r = android.graphics.Rect()
            if (!v.getGlobalVisibleRect(r)) return
            val loc = IntArray(2).also { v.getLocationInWindow(it) }
            // getGlobalVisibleRect is the screen's; the window's offset is the same for all.
            if (wx < loc[0] || wy < loc[1] || wx >= loc[0] + v.width || wy >= loc[1] + v.height) return
            found.add(v)
            if (v is ViewGroup) for (i in v.childCount - 1 downTo 0) {
                val before = found.size
                walk(v.getChildAt(i))
                if (found.size > before) break  // the topmost child there
            }
        }
        walk(root)
        return found
    }
}

/** The cursor, drawn over the launcher in its [look]; it takes no touches. */
private class PointerView(context: Context, look: CursorLook) : View(context) {
    var look: CursorLook = look
        set(value) {
            field = value
            invalidate()
        }
    private var px = 0f
    private var py = 0f
    private var shown = false
    private var down = false
    /** The size chosen (pad_cursor_size=, 1 = 100%). */
    var scale = 1f
        set(value) {
            field = value
            invalidate()
        }

    init {
        isClickable = false
        // It holds the focus while the cursor is in use (show), drawing none:
        // else Android's focus sat on the first button (the menu's ☰), lit,
        // and a page's change moved it into the page, scrolling to it.
        isFocusable = true
        isFocusableInTouchMode = true
        defaultFocusHighlightEnabled = false
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    override fun onTouchEvent(event: MotionEvent) = false

    fun isVisible(show: Boolean) {
        if (shown == show) return
        shown = show
        invalidate()
    }

    fun pressed(on: Boolean) {
        if (down == on) return
        down = on
        invalidate()
    }

    fun at(x: Float, y: Float) {
        px = x
        py = y
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        if (!shown) return
        // As the desktop's: a ring's radius of 1/70 of the short side, at least 9 dp.
        val size = max(9 * resources.displayMetrics.density, min(width, height) / 70f * 1.4f) * scale
        canvas.save()
        canvas.translate(px, py)
        look.draw(canvas, size, down)
        canvas.restore()
    }
}
