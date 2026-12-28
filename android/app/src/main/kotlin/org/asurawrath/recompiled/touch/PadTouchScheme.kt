package org.asurawrath.recompiled.touch

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import kotlin.math.hypot
import kotlin.math.min

/**
 * The touch controls as a controller (the default): two sticks, A B X Y, the
 * bumpers and triggers, Back and Start, each pressing its own on the game's
 * touch pad. A finger sliding off a button onto another presses that one
 * instead; a stick takes a touch anywhere near it.
 */
class PadTouchScheme(context: Context) : TouchScheme {

    // PadControl (src/input/pad_remap.h): the bit each control sets.
    private object Pad {
        const val A = 0; const val B = 1; const val X = 2; const val Y = 3
        const val LB = 4; const val RB = 5; const val LT = 6; const val RT = 7
        const val BACK = 8; const val START = 9
    }

    override val id = TouchScheme.PAD

    override val controls = listOf(
        TouchControlsView.Control("a", Pad.A, 0.875f, 0.70f, 64f, context),
        TouchControlsView.Control("b", Pad.B, 0.945f, 0.52f, 64f, context),
        TouchControlsView.Control("x", Pad.X, 0.805f, 0.52f, 64f, context),
        TouchControlsView.Control("y", Pad.Y, 0.875f, 0.34f, 64f, context),
        TouchControlsView.Control("lt", Pad.LT, 0.06f, 0.12f, 56f, context),
        TouchControlsView.Control("lb", Pad.LB, 0.16f, 0.12f, 56f, context),
        TouchControlsView.Control("rb", Pad.RB, 0.84f, 0.12f, 56f, context),
        TouchControlsView.Control("rt", Pad.RT, 0.94f, 0.12f, 56f, context),
        TouchControlsView.Control("back", Pad.BACK, 0.42f, 0.08f, 44f, context),
        TouchControlsView.Control("start", Pad.START, 0.58f, 0.08f, 44f, context),
        TouchControlsView.Control("ls", -1, 0.15f, 0.66f, 132f, context, stick = true),
        TouchControlsView.Control("rs", -1, 0.66f, 0.76f, 132f, context, stick = true),
    )
    private val left = controls.first { it.id == "ls" }
    private val right = controls.first { it.id == "rs" }
    private val sticks = listOf(left, right)
    private val buttons = controls.filter { !it.stick }
    private val pointerButton = HashMap<Int, TouchControlsView.Control>()
    private val area = RectF()
    private val zone = FloatArray(3)

    private val art = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
    private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        color = 0xFFFFFFFF.toInt()
    }
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFFFFFFF.toInt() }
    private val knobRect = RectF()

    override fun placed(area: RectF, dp: Float) {
        this.area.set(area)
        ring.strokeWidth = 3 * dp
    }

    override fun draw(canvas: Canvas) {
        for (c in buttons) {
            val bitmap = c.bitmap ?: continue
            val alpha = c.opacity / 100f
            art.alpha = (255 * alpha * if (c.pressed) 1.6f else 1f).toInt().coerceAtMost(255)
            canvas.drawBitmap(bitmap, null, c.rect, art)
        }
        for (s in sticks) {
            val alpha = s.opacity / 100f
            ring.alpha = (255 * alpha * 0.7f).toInt()
            canvas.drawCircle(s.rect.centerX(), s.rect.centerY(), s.radius, ring)
            val kx = s.rect.centerX() + s.x * s.radius
            val ky = s.rect.centerY() + s.y * s.radius
            val knob = s.radius * 0.45f
            fill.alpha = (255 * alpha * if (s.pointer >= 0) 0.5f else 0.3f).toInt()
            canvas.drawCircle(kx, ky, knob, fill)
            s.bitmap?.let {
                art.alpha = (255 * alpha).toInt()
                knobRect.set(kx - knob, ky - knob, kx + knob, ky + knob)
                canvas.drawBitmap(it, null, knobRect, art)
            }
        }
    }

    /**
     * Where a button answers: a circle slightly larger than drawn. A thumb's
     * press lands a little below, and toward the edge it comes from, than the
     * point aimed at, which on the triggers and bumpers (high up, reached
     * from below) missed them: theirs sits lower and toward that edge, and
     * reaches further. A stick: half again its size.
     */
    override fun zone(c: TouchControlsView.Control, out: FloatArray) {
        val w = c.rect.width()
        val k = c.zone / 100f
        when {
            c.stick -> {
                out[0] = c.zoneX; out[1] = c.zoneY; out[2] = c.radius * 1.5f * k
            }
            c.pad == Pad.LB || c.pad == Pad.RB || c.pad == Pad.LT || c.pad == Pad.RT -> {
                val outward = if (c.rect.centerX() < area.centerX()) -1f else 1f
                out[0] = c.zoneX + outward * w * 0.12f
                out[1] = c.zoneY + w * 0.18f
                out[2] = w * 0.8f * k
            }
            else -> {
                out[0] = c.zoneX; out[1] = c.zoneY; out[2] = w * 0.65f * k
            }
        }
    }

    override fun down(pointer: Int, x: Float, y: Float) {
        for (s in sticks) {
            zone(s, zone)
            if (s.pointer < 0 && hypot(x - zone[0], y - zone[1]) <= zone[2]) {
                s.pointer = pointer
                aim(s, x, y)
                return
            }
        }
        buttonAt(x, y)?.let { b ->
            b.pressed = true
            pointerButton[pointer] = b
        }
    }

    // A finger sliding off a button onto another presses that one instead
    // (mashing, moving between A and B).
    override fun move(pointer: Int, x: Float, y: Float) {
        for (s in sticks) {
            if (s.pointer == pointer) {
                aim(s, x, y)
                return
            }
        }
        val now = buttonAt(x, y) ?: return
        val was = pointerButton[pointer]
        if (was === now) return
        was?.let { if (pointerButton.count { (_, b) -> b === it } == 1) it.pressed = false }
        now.pressed = true
        pointerButton[pointer] = now
    }

    override fun up(pointer: Int) {
        for (s in sticks) {
            if (s.pointer == pointer) {
                s.pointer = -1
                s.x = 0f
                s.y = 0f
                return
            }
        }
        val b = pointerButton.remove(pointer) ?: return
        if (pointerButton.values.none { it === b }) b.pressed = false
    }

    override fun releaseAll() {
        for (c in controls) {
            c.pressed = false
            c.pointer = -1
            c.x = 0f
            c.y = 0f
        }
        pointerButton.clear()
    }

    override fun read(out: TouchPadOutput) {
        var bits = 0
        for (b in buttons) if (b.pressed && b.pad >= 0) bits = bits or (1 shl b.pad)
        out.buttons = bits
        // A small dead zone, then the full range past it; y up for the game.
        fun axis(v: Float, other: Float): Float {
            val length = hypot(v, other)
            if (length < DEAD_ZONE) return 0f
            return v * min(1f, (length - DEAD_ZONE) / (1f - DEAD_ZONE)) / length
        }
        out.lx = axis(left.x, left.y); out.ly = -axis(left.y, left.x)
        out.rx = axis(right.x, right.y); out.ry = -axis(right.y, right.x)
    }

    private fun buttonAt(x: Float, y: Float): TouchControlsView.Control? {
        // The nearest (relative to its zone's size) when two zones overlap.
        var best: TouchControlsView.Control? = null
        var bestDistance = Float.MAX_VALUE
        for (b in buttons) {
            zone(b, zone)
            val d = hypot(x - zone[0], y - zone[1]) / zone[2]
            if (d <= 1f && d < bestDistance) {
                best = b
                bestDistance = d
            }
        }
        return best
    }

    private fun aim(s: TouchControlsView.Control, x: Float, y: Float) {
        // From its zone's centre: moved off the stick, that's where it rests.
        var dx = (x - s.zoneX) / s.radius
        var dy = (y - s.zoneY) / s.radius
        val length = hypot(dx, dy)
        if (length > 1f) {
            dx /= length
            dy /= length
        }
        s.x = dx
        s.y = dy
    }

    private companion object {
        const val DEAD_ZONE = 0.12f
    }
}
