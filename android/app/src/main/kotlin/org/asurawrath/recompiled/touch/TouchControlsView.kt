package org.asurawrath.recompiled.touch

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.hardware.input.InputManager
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.view.WindowInsets
import androidx.core.content.ContextCompat
import java.util.Locale
import kotlin.math.hypot
import kotlin.math.min
import org.asurawrath.recompiled.GameActivity
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.input.PadState
import org.asurawrath.recompiled.input.PadStyle
import org.asurawrath.recompiled.launcher.LauncherConfig

/**
 * On-screen controls over the game (GameActivity): a [TouchScheme]'s (by
 * default PadTouchScheme: two sticks, A B X Y, the bumpers and triggers, Back
 * and Start), and Hide between Back and Start (hides
 * the others, for cutscenes; after 1.5 s, shown as a ring running out
 * around it, it goes too; a touch anywhere shows them all again),
 * with Trace under it (a camera: traces the next frame, Report an issue ›
 * Traces; hidden with the others). They feed a pad of their own
 * in the game (pad_remap.cpp TouchPadDriver, through
 * GameActivity.nativeTouchPad), which plays alongside a real controller and
 * goes through the same remap and Turbo.
 *
 * launcher.cfg (Controls › Touch controls):
 *   touch_show            1: shown over the game (default)
 *   touch_hide_with_pad   1: hidden while a controller is connected (default)
 *   touch_layout          moved, resized or see-through ones (TouchLayoutActivity):
 *                         id:x:y:size[:opacity[:zone[:dx:dy]]];... (x, y the centre as
 *                         a fraction of the screen, size percent, 100: buttons
 *                         64 dp, sticks 132 dp; opacity percent, left out at 50;
 *                         zone: how far from it a touch still counts, percent,
 *                         left out at 100; dx, dy: the zone moved off the
 *                         drawn control, percent of its width, + right / down)
 *   touch_size            older launchers: one size and one opacity for all,
 *   touch_opacity         percent; read into each control's, dropped when the
 *                         layout is saved
 *
 * The view takes every touch while shown. In `editing` (TouchLayoutActivity)
 * the controls are dragged instead of pressed, and nothing reaches the game.
 *
 * Button art: a [TouchSkin] (touch_skin=): by default kenney.nl input
 * prompts (CC0), Xbox or PlayStation after the button family;
 * or one the player added (TouchSkins.import).
 */
class TouchControlsView(context: Context, private val editing: Boolean = false) : View(context) {

    /**
     * A control: its launcher.cfg id, PadControl (-1: none), default centre
     * (fraction of the view) and size (dp at 100%: a button's width, a stick's
     * ring across). Its art is the skin's (TouchSkin: by default Kenney's for
     * the button family).
     */
    class Control(val id: String, val pad: Int,
                  val defaultX: Float, val defaultY: Float, val sizeDp: Float,
                  private val context: Context, val stick: Boolean = false) {
        private var skin: TouchSkin? = null
        var bitmap: Bitmap? = null
            private set
        fun useSkin(skin: TouchSkin) {
            if (this.skin === skin) return
            this.skin = skin
            bitmap = skin.bitmap(context, id)
        }
        var fx = defaultX; var fy = defaultY; var scale = 1f
        var opacity = DEFAULT_OPACITY   // percent
        var zone = DEFAULT_ZONE         // its touch zone, percent of the usual
        var zoneDx = 0; var zoneDy = 0  // the zone moved off it, percent of its width
        val rect = RectF()          // where it's drawn (a stick: its ring's bounds)
        var pressed = false
        var x = 0f; var y = 0f      // a stick: -1..1, screen axes (y down)
        var pointer = -1
        val radius get() = rect.width() / 2
        // The centre of its touch zone (a stick: its neutral point too).
        val zoneX get() = rect.centerX() + rect.width() * zoneDx / 100f
        val zoneY get() = rect.centerY() + rect.width() * zoneDy / 100f
    }

    /** The controls' art: touch_skin= and the button family it was loaded for. */
    private var skinKey: String? = null
    /** How touches become the game's input (touch_scheme=). */
    private var scheme: TouchScheme = TouchScheme.of(TouchScheme.PAD, context)
    private val hide = Control("hide", -1, 0.50f, 0.08f, 40f, context)
    private val trace = Control("trace", -1, 0.50f, 0.22f, 40f, context)
    /** Every control: the scheme's, then Hide and Trace. */
    var controls = scheme.controls + hide + trace
        private set
    private val output = TouchPadOutput()
    private val zone = FloatArray(3)  // a touch zone: centre x, y, radius
    /** Trace tapped (GameActivity: the trigger file the game looks for). */
    var onTrace: (() -> Unit)? = null
    private var traceFlashUntil = 0L  // drawn lit a moment after a tap
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFFFFFFF.toInt() }
    private val dark = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF000000.toInt() }
    private val selection = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        color = ContextCompat.getColor(context, R.color.accent)
    }
    private val eye = Path()
    private val zoneRing = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        color = 0x66FFFFFF
    }

    private var shown = true
    private var hideWithPad = true
    private var suspended = false
    /** Hide pressed: only it shows, until pressed again. */
    private var hiddenByUser = false
    /** When Hide was pressed or the screen last touched since (Hide goes after HIDE_FADE_MS). */
    private var hiddenSince = 0L
    /** When Hide was pressed (the others fade out from then). */
    private var hiddenAt = 0L
    /** When they were shown again (they fade back in from then). */
    private var shownAt = 0L
    /** Ease-out fade from 1 to 0 over [ms] since [since]: quick at first, gentle at the end. */
    private fun fadeOut(since: Long, ms: Long): Float {
        val p = ((android.os.SystemClock.uptimeMillis() - since).toFloat() / ms).coerceIn(0f, 1f)
        val eased = 1f - (1f - p) * (1f - p) * (1f - p)
        return 1f - eased
    }
    private val hideRing = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        color = 0xFFE0642E.toInt()
    }

    /**
     * Editing: the control picked. Dragged, it moves; its corner handle sizes
     * it, the dot on its ring its touch zone; the editor's sliders fade it and
     * move its zone.
     */
    var selected: Control? = null
        private set
    var onSelect: ((Control) -> Unit)? = null
    /** Editing: the picked control resized, or its touch zone. */
    var onResize: ((Control) -> Unit)? = null
    private enum class Grip { MOVE, SIZE, ZONE }
    private var grip = Grip.MOVE
    private var gripFrom = 0f   // the handle's distance from the centre when grabbed
    private var gripValue = 0f  // and the size (scale) or zone (percent) then
    private val handle = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFE0642E.toInt() }
    private val handleEdge = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; color = 0xFFFFFFFF.toInt() }
    private val zoneAt = FloatArray(3)  // a zone: centre x, y, radius
    /** Editing: the picked control moved (its bounds, in this view), or let go (null). */
    var onDrag: ((RectF?) -> Unit)? = null
    private var dragDx = 0f
    private var dragDy = 0f

    private val inputManager = context.getSystemService(Context.INPUT_SERVICE) as InputManager
    private val padListener = object : InputManager.InputDeviceListener {
        override fun onInputDeviceAdded(deviceId: Int) = updateVisibility()
        override fun onInputDeviceRemoved(deviceId: Int) = updateVisibility()
        override fun onInputDeviceChanged(deviceId: Int) = updateVisibility()
    }
    // The game menu opening and closing (native), checked a few times a second.
    private val poll = object : Runnable {
        override fun run() {
            val now = try { GameActivity.nativeTouchSuspended() } catch (e: UnsatisfiedLinkError) { false }
            if (now != suspended) {
                suspended = now
                updateVisibility()
            }
            postDelayed(this, 250)
        }
    }

    init {
        isClickable = true
        isFocusable = false
    }

    /** launcher.cfg's touch settings (at start and after the in-game menu). */
    fun reload(config: LauncherConfig) {
        shown = config.bool("touch_show", true)
        hideWithPad = config.bool("touch_hide_with_pad", true)
        TouchScheme.idOf(config).takeIf { it != scheme.id }?.let {
            scheme.releaseAll()
            scheme = TouchScheme.of(it, context)
            skinKey = null  // its controls have no art yet
            controls = scheme.controls + hide + trace
        }
        // The art loaded again only when the skin or the family (its fallback) changed.
        val skinKey = config["touch_skin"].orEmpty() + "|" + PadStyle.of(config).title
        if (skinKey != this.skinKey) {
            this.skinKey = skinKey
            scheme.useSkin(TouchSkins.of(context, config))
        }
        readLayout(config["touch_layout"].orEmpty(), config.int("touch_size", 100).coerceIn(50, 200) / 100f,
            config.int("touch_opacity", DEFAULT_OPACITY).coerceIn(MIN_OPACITY, 100))
        layoutControls(width, height)
        updateVisibility()
        invalidate()
    }

    /**
     * touch_layout, with the older one-for-all touch_size and touch_opacity
     * folded into each control's (an entry's own opacity wins).
     */
    private fun readLayout(text: String, allSize: Float = 1f, allOpacity: Int = DEFAULT_OPACITY) {
        for (c in controls) { c.fx = c.defaultX; c.fy = c.defaultY; c.scale = 1f; c.opacity = allOpacity; c.zone = DEFAULT_ZONE; c.zoneDx = 0; c.zoneDy = 0 }
        for (entry in text.split(';')) {
            val parts = entry.split(':')
            if (parts.size !in 4..8) continue
            val c = controls.firstOrNull { it.id == parts[0].trim() } ?: continue
            c.fx = parts[1].toFloatOrNull()?.coerceIn(0f, 1f) ?: continue
            c.fy = parts[2].toFloatOrNull()?.coerceIn(0f, 1f) ?: continue
            c.scale = (parts[3].toIntOrNull() ?: 100).coerceIn(MIN_SCALE, MAX_SCALE) / 100f
            if (parts.size >= 5) c.opacity = (parts[4].toIntOrNull() ?: allOpacity).coerceIn(MIN_OPACITY, 100)
            if (parts.size >= 6) c.zone = (parts[5].toIntOrNull() ?: DEFAULT_ZONE).coerceIn(MIN_ZONE, MAX_ZONE)
            if (parts.size >= 8) {
                c.zoneDx = (parts[6].toIntOrNull() ?: 0).coerceIn(-MAX_ZONE_OFFSET, MAX_ZONE_OFFSET)
                c.zoneDy = (parts[7].toIntOrNull() ?: 0).coerceIn(-MAX_ZONE_OFFSET, MAX_ZONE_OFFSET)
            }
        }
        if (allSize != 1f) {
            for (c in controls) {
                c.scale = (Math.round(c.scale * allSize * 100).coerceIn(MIN_SCALE, MAX_SCALE)) / 100f
            }
        }
    }

    /** touch_layout for the controls not at their defaults ("" when none is). */
    fun layoutText(): String = controls.filter { c ->
        c.fx != c.defaultX || c.fy != c.defaultY || c.scale != 1f || c.opacity != DEFAULT_OPACITY ||
            c.zone != DEFAULT_ZONE || c.zoneDx != 0 || c.zoneDy != 0
    }.joinToString(";") { c ->
        String.format(Locale.ROOT, "%s:%.4f:%.4f:%d", c.id, c.fx, c.fy, Math.round(c.scale * 100)) +
            when {
                c.zoneDx != 0 || c.zoneDy != 0 -> ":${c.opacity}:${c.zone}:${c.zoneDx}:${c.zoneDy}"
                c.zone != DEFAULT_ZONE -> ":${c.opacity}:${c.zone}"
                c.opacity != DEFAULT_OPACITY -> ":${c.opacity}"
                else -> ""
            }
    }

    /** Editing: the picked control back to its default place, size and opacity. */
    fun resetSelected() {
        val c = selected ?: return
        c.fx = c.defaultX; c.fy = c.defaultY; c.scale = 1f; c.opacity = DEFAULT_OPACITY; c.zone = DEFAULT_ZONE
        c.zoneDx = 0; c.zoneDy = 0
        layoutControls(width, height)
        invalidate()
        onSelect?.invoke(c)
    }

    /** Editing: the picked control's opacity (percent), shown as over the game. */
    fun setSelectedOpacity(percent: Int) {
        val c = selected ?: return
        c.opacity = percent.coerceIn(MIN_OPACITY, 100)
        invalidate()
    }

    /** Editing: the picked control's touch zone moved off it (percent of its width). */
    fun setSelectedZoneOffset(dx: Int, dy: Int) {
        val c = selected ?: return
        c.zoneDx = dx.coerceIn(-MAX_ZONE_OFFSET, MAX_ZONE_OFFSET)
        c.zoneDy = dy.coerceIn(-MAX_ZONE_OFFSET, MAX_ZONE_OFFSET)
        invalidate()
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        if (editing) return
        inputManager.registerInputDeviceListener(padListener, handler)
        post(poll)
    }

    override fun onDetachedFromWindow() {
        if (!editing) {
            inputManager.unregisterInputDeviceListener(padListener)
            removeCallbacks(poll)
            releaseAll()
        }
        super.onDetachedFromWindow()
    }

    /** GameActivity: a controller listed as a keyboard was just used (keyboardPads). */
    fun keyboardPadUsed() = updateVisibility()

    private fun updateVisibility() {
        val show = editing || (!suspended && shown && !(hideWithPad && controllerConnected()))
        if (show == (visibility == VISIBLE)) return
        if (!show) releaseAll()
        visibility = if (show) VISIBLE else GONE
    }

    // The camera cutout's edges (punch holes, notches): kept clear.
    private val area = RectF()
    private var safeLeft = 0; private var safeTop = 0; private var safeRight = 0; private var safeBottom = 0

    override fun onApplyWindowInsets(insets: WindowInsets): WindowInsets {
        val cutout = insets.displayCutout
        val l = cutout?.safeInsetLeft ?: 0; val t = cutout?.safeInsetTop ?: 0
        val r = cutout?.safeInsetRight ?: 0; val b = cutout?.safeInsetBottom ?: 0
        if (l != safeLeft || t != safeTop || r != safeRight || b != safeBottom) {
            safeLeft = l; safeTop = t; safeRight = r; safeBottom = b
            layoutControls(width, height)
            invalidate()
        }
        return super.onApplyWindowInsets(insets)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        layoutControls(w, h)
    }

    private fun layoutControls(w: Int, h: Int) {
        if (w <= 0 || h <= 0) return
        // The controls' area: the view less the cutout (the view's own
        // offset in the window taken off, as the screen padding moves it).
        val at = IntArray(2).also { getLocationInWindow(it) }
        val root = rootView
        val left = maxOf(0, safeLeft - at[0]).toFloat()
        val top = maxOf(0, safeTop - at[1]).toFloat()
        val right = w - maxOf(0, safeRight - (root.width - at[0] - w)).toFloat()
        val bottom = h - maxOf(0, safeBottom - (root.height - at[1] - h)).toFloat()
        val aw = maxOf(1f, right - left)
        val ah = maxOf(1f, bottom - top)
        area.set(left, top, left + aw, top + ah)
        // Sized in dp, but never so large that the default layout overlaps
        // or runs off a small screen (designed on 640x288 dp and up).
        val fit = min(1f, min(aw / (640 * resources.displayMetrics.density), ah / (288 * resources.displayMetrics.density)))
        val dp = resources.displayMetrics.density * fit
        for (c in controls) {
            val half = minOf(c.sizeDp * c.scale * dp / 2, aw / 2, ah / 2)
            // Kept on screen whatever the size.
            val cx = (left + c.fx * aw).coerceIn(left + half, maxOf(left + half, right - half))
            val cy = (top + c.fy * ah).coerceIn(top + half, maxOf(top + half, bottom - half))
            c.rect.set(cx - half, cy - half, cx + half, cy + half)
        }
        scheme.placed(area, dp)
        selection.strokeWidth = 3 * resources.displayMetrics.density
    }

    override fun onDraw(canvas: Canvas) {
        // Hidden a moment ago: the others (and Trace) still fading out.
        // Shown again a moment ago: fading back in (the same ease out).
        val controlsFade = when {
            editing -> 1f
            hiddenByUser -> fadeOut(hiddenAt, CONTROLS_FADE_MS)
            else -> 1f - fadeOut(shownAt, CONTROLS_FADE_MS)
        }
        if (controlsFade > 0f) {
            val layer = if (controlsFade < 1f) canvas.saveLayerAlpha(null, (255 * controlsFade).toInt()) else -1
            scheme.draw(canvas)
            if (hiddenByUser && !editing) drawTrace(canvas, trace.opacity / 100f)
            if (!hiddenByUser && !editing && layer >= 0) {
                // Hide itself fades back in with the others (it may have gone).
                drawHide(canvas, hide.opacity / 100f)
                drawTrace(canvas, trace.opacity / 100f)
            }
            if (layer >= 0) {
                canvas.restoreToCount(layer)
                postInvalidateOnAnimation()
            }
        }
        val hideAlpha = hide.opacity / 100f
        if (hiddenByUser && !editing) {
            // Hidden: Hide alone, dim, with a ring running out over 1.5 s; then nothing.
            val left = HIDE_FADE_MS - (android.os.SystemClock.uptimeMillis() - hiddenSince)
            if (left > 0) {
                // Its last part: Hide and its ring fade out too.
                val fade = if (left < HIDE_LAST_FADE_MS)
                    fadeOut(hiddenSince + HIDE_FADE_MS - HIDE_LAST_FADE_MS, HIDE_LAST_FADE_MS) else 1f
                val layer = if (fade < 1f) canvas.saveLayerAlpha(null, (255 * fade).toInt()) else -1
                drawHide(canvas, min(hideAlpha, 0.35f).coerceAtLeast(0.2f))
                val r = hide.radius + 4 * resources.displayMetrics.density
                hideRing.strokeWidth = 3 * resources.displayMetrics.density
                canvas.drawArc(hide.rect.centerX() - r, hide.rect.centerY() - r,
                    hide.rect.centerX() + r, hide.rect.centerY() + r,
                    -90f, 360f * left / HIDE_FADE_MS, false, hideRing)
                if (layer >= 0) canvas.restoreToCount(layer)
                postInvalidateOnAnimation()
            }
        } else if (controlsFade >= 1f) {
            drawHide(canvas, hideAlpha)
            drawTrace(canvas, trace.opacity / 100f)
        }
        // Editing: each button's press zone, faintly.
        if (editing) {
            zoneRing.strokeWidth = 1.5f * resources.displayMetrics.density
            for (c in controls) {
                zoneOf(c, zone)
                zoneRing.color = if (c === selected) 0xCCE0642E.toInt() else 0x66FFFFFF
                canvas.drawCircle(zone[0], zone[1], zone[2], zoneRing)
            }
        }
        selected?.let { c ->
            val pad = 4 * resources.displayMetrics.density
            canvas.drawRect(c.rect.left - pad, c.rect.top - pad, c.rect.right + pad, c.rect.bottom + pad, selection)
            // Its handles: the corner sizes it, the dot on its ring its touch zone.
            val r = HANDLE_DP * resources.displayMetrics.density
            handleEdge.strokeWidth = 2 * resources.displayMetrics.density
            sizeHandle(c, zone)
            canvas.drawRect(zone[0] - r, zone[1] - r, zone[0] + r, zone[1] + r, handle)
            canvas.drawRect(zone[0] - r, zone[1] - r, zone[0] + r, zone[1] + r, handleEdge)
            zoneHandle(c, zone)
            canvas.drawCircle(zone[0], zone[1], r, handle)
            canvas.drawCircle(zone[0], zone[1], r, handleEdge)
        }
    }

    /** A control's touch zone: centre and radius (Hide's and Trace's a little larger than drawn). */
    private fun zoneOf(c: Control, out: FloatArray) {
        if (c === hide || c === trace) {
            out[0] = c.zoneX; out[1] = c.zoneY; out[2] = c.radius * 1.3f * c.zone / 100f
        } else {
            scheme.zone(c, out)
        }
    }

    /** The size handle: the selection's bottom right corner (top right near the bottom edge). */
    private fun sizeHandle(c: Control, out: FloatArray) {
        val pad = 4 * resources.displayMetrics.density
        val r = HANDLE_DP * resources.displayMetrics.density
        out[0] = (c.rect.right + pad).coerceAtMost(width - r)
        out[1] = if (c.rect.bottom + pad + r > height) c.rect.top - pad else c.rect.bottom + pad
    }

    /** The zone handle: on its ring, toward the middle of the screen (always on it). */
    private fun zoneHandle(c: Control, out: FloatArray) {
        zoneOf(c, zoneAt)
        var dx = width / 2f - zoneAt[0]
        var dy = height / 2f - zoneAt[1]
        val d = hypot(dx, dy)
        if (d < 1f) { dx = 1f; dy = 0f } else { dx /= d; dy /= d }
        out[0] = zoneAt[0] + dx * zoneAt[2]
        out[1] = zoneAt[1] + dy * zoneAt[2]
    }

    // Hide: an eye on a disc (crossed out while the others are hidden).
    private fun drawHide(canvas: Canvas, alpha: Float) {
        val r = hide.radius
        val cx = hide.rect.centerX()
        val cy = hide.rect.centerY()
        fill.alpha = (255 * alpha * if (hide.pressed) 1f else 0.6f).toInt().coerceAtMost(255)
        canvas.drawCircle(cx, cy, r, fill)
        dark.alpha = (255 * min(1f, alpha * 1.6f)).toInt()
        dark.style = Paint.Style.STROKE
        dark.strokeWidth = r * 0.12f
        eye.reset()
        eye.moveTo(cx - r * 0.6f, cy)
        eye.quadTo(cx, cy - r * 0.62f, cx + r * 0.6f, cy)
        eye.quadTo(cx, cy + r * 0.62f, cx - r * 0.6f, cy)
        canvas.drawPath(eye, dark)
        dark.style = Paint.Style.FILL
        canvas.drawCircle(cx, cy, r * 0.17f, dark)
        if (hiddenByUser) {
            dark.style = Paint.Style.STROKE
            canvas.drawLine(cx - r * 0.55f, cy + r * 0.55f, cx + r * 0.55f, cy - r * 0.55f, dark)
        }
    }

    // Trace: a camera on a disc (lit for a moment after a tap).
    private fun drawTrace(canvas: Canvas, alpha: Float) {
        val r = trace.radius
        val cx = trace.rect.centerX()
        val cy = trace.rect.centerY()
        val lit = android.os.SystemClock.uptimeMillis() < traceFlashUntil
        fill.alpha = (255 * alpha * if (trace.pressed || lit) 1f else 0.6f).toInt().coerceAtMost(255)
        canvas.drawCircle(cx, cy, r, fill)
        if (lit) {
            selection.alpha = 255
            canvas.drawCircle(cx, cy, r, selection)
        }
        dark.alpha = (255 * min(1f, alpha * 1.6f)).toInt()
        // The body, the bump on top and the lens.
        dark.style = Paint.Style.FILL
        val bw = r * 1.1f; val bh = r * 0.72f; val top = cy - bh * 0.42f
        canvas.drawRoundRect(cx - bw / 2, top, cx + bw / 2, top + bh, r * 0.12f, r * 0.12f, dark)
        canvas.drawRect(cx - r * 0.2f, top - r * 0.16f, cx + r * 0.2f, top + 1f, dark)
        fill.alpha = (255 * alpha * if (trace.pressed || lit) 1f else 0.6f).toInt().coerceAtMost(255)
        canvas.drawCircle(cx, top + bh / 2, r * 0.24f, fill)
        canvas.drawCircle(cx, top + bh / 2, r * 0.13f, dark)
    }

    private fun showAgain() {
        hiddenByUser = false
        // Still fading out: back in from where it got to.
        val out = fadeOut(hiddenAt, CONTROLS_FADE_MS)
        shownAt = android.os.SystemClock.uptimeMillis() - if (out > 0f) {
            // The fade-in point with the same opacity (solve 1-(1-p)^3 = out).
            val p = 1f - Math.cbrt((1f - out).toDouble()).toFloat()
            (p * CONTROLS_FADE_MS).toLong()
        } else 0L
        invalidate()
    }

    private fun touches(c: Control, x: Float, y: Float): Boolean {
        zoneOf(c, zone)
        return hypot(x - zone[0], y - zone[1]) <= zone[2]
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (editing) return edit(event)
        // Hidden: a touch anywhere shows them all again, fading in (the touch
        // itself only does that; the next one plays).
        if (hiddenByUser && event.actionMasked == MotionEvent.ACTION_DOWN) {
            showAgain()
            return true
        }
        if (hiddenByUser) return true
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val i = event.actionIndex
                down(event.getPointerId(i), event.getX(i), event.getY(i))
            }
            MotionEvent.ACTION_MOVE -> if (!hiddenByUser) for (i in 0 until event.pointerCount) {
                scheme.move(event.getPointerId(i), event.getX(i), event.getY(i))
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> scheme.up(event.getPointerId(event.actionIndex))
            MotionEvent.ACTION_CANCEL -> releaseAll()
        }
        send()
        invalidate()
        return true
    }

    // Editing: a touch picks the control under it and drags it.
    private fun edit(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                // The picked one's handles first.
                val reach = HANDLE_DP * 2.2f * resources.displayMetrics.density
                grip = Grip.MOVE
                selected?.let { c ->
                    sizeHandle(c, zone)
                    if (hypot(event.x - zone[0], event.y - zone[1]) <= reach) {
                        grip = Grip.SIZE
                        gripFrom = hypot(event.x - c.rect.centerX(), event.y - c.rect.centerY()).coerceAtLeast(1f)
                        gripValue = c.scale
                    } else {
                        zoneHandle(c, zone)
                        if (hypot(event.x - zone[0], event.y - zone[1]) <= reach) {
                            grip = Grip.ZONE
                            gripFrom = hypot(event.x - zoneAt[0], event.y - zoneAt[1]).coerceAtLeast(1f)
                            gripValue = c.zone.toFloat()
                        }
                    }
                }
                if (grip != Grip.MOVE) {
                    invalidate()
                    return true
                }
                val c = controlAt(event.x, event.y)
                selected = c
                if (c != null) {
                    dragDx = c.rect.centerX() - event.x
                    dragDy = c.rect.centerY() - event.y
                    onSelect?.invoke(c)
                }
            }
            MotionEvent.ACTION_MOVE -> selected?.let { c ->
                if (grip == Grip.SIZE) {
                    val d = hypot(event.x - c.rect.centerX(), event.y - c.rect.centerY())
                    val pct = Math.round(gripValue * 100 * d / gripFrom / 5f) * 5
                    c.scale = pct.coerceIn(MIN_SCALE, MAX_SCALE) / 100f
                    layoutControls(width, height)
                    onResize?.invoke(c)
                } else if (grip == Grip.ZONE) {
                    zoneOf(c, zoneAt)
                    val d = hypot(event.x - zoneAt[0], event.y - zoneAt[1])
                    c.zone = (Math.round(gripValue * d / gripFrom / 5f) * 5).coerceIn(MIN_ZONE, MAX_ZONE)
                    onResize?.invoke(c)
                } else if (width > 0 && height > 0) {
                    c.fx = ((event.x + dragDx - area.left) / area.width()).coerceIn(0f, 1f)
                    c.fy = ((event.y + dragDy - area.top) / area.height()).coerceIn(0f, 1f)
                    layoutControls(width, height)
                    onDrag?.invoke(c.rect)
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> onDrag?.invoke(null)
        }
        invalidate()
        return true
    }

    private fun controlAt(x: Float, y: Float): Control? = controls.minByOrNull {
        hypot(x - it.rect.centerX(), y - it.rect.centerY()) / it.radius
    }?.takeIf { hypot(x - it.rect.centerX(), y - it.rect.centerY()) <= it.radius * 1.3f }

    private fun down(id: Int, x: Float, y: Float) {
        // Trace: a tap traces the next frame (nothing reaches the game).
        if (!hiddenByUser && touches(trace, x, y)) {
            onTrace?.invoke()
            traceFlashUntil = android.os.SystemClock.uptimeMillis() + 500
            postInvalidateDelayed(550)
            return
        }
        // Hide toggles the others (a tap; nothing reaches the game).
        if (touches(hide, x, y)) {
            hiddenByUser = true
            hiddenSince = android.os.SystemClock.uptimeMillis()
            hiddenAt = hiddenSince
            releaseAll()
            return
        }
        if (hiddenByUser) return
        scheme.down(id, x, y)
    }

    private fun releaseAll() {
        scheme.releaseAll()
        hide.pressed = false
        trace.pressed = false
        send()
        invalidate()
    }

    private fun send() {
        if (editing) return
        scheme.read(output)
        try {
            GameActivity.nativeTouchPad(output.buttons, output.lx, output.ly, output.rx, output.ry)
        } catch (e: UnsatisfiedLinkError) {
        }
    }

    companion object {
        /** Hidden: how long Hide stays (its ring running out) after a touch. */
        const val HIDE_FADE_MS = 1500L
        /** Hide pressed: the others fade out over this (ease out). */
        const val CONTROLS_FADE_MS = 300L
        /** The end of HIDE_FADE_MS, over which Hide itself fades out. */
        const val HIDE_LAST_FADE_MS = 300L
        const val MIN_SCALE = 50
        const val MAX_SCALE = 250
        const val MIN_OPACITY = 10
        const val DEFAULT_OPACITY = 50
        const val MIN_ZONE = 50
        const val MAX_ZONE = 200
        const val MAX_ZONE_OFFSET = 100  // percent of the control's width
        private const val HANDLE_DP = 9f  // the editor's handles, half across
        const val DEFAULT_ZONE = 100
        /** The launcher.cfg keys the layout editor saves (its Reset clears them). */
        val LAYOUT_KEYS = listOf("touch_layout", "touch_size", "touch_opacity")

        /** A controller (not the phone's own buttons) is connected. */
        fun controllerConnected(): Boolean = PadState.connectedPad() != null ||
            keyboardPads.any { InputDevice.getDevice(it) != null }

        /** Controllers Android lists only as keyboards, seen sending gamepad buttons (GameActivity). */
        val keyboardPads = HashSet<Int>()
    }
}
