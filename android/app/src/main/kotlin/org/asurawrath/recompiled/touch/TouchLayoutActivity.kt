package org.asurawrath.recompiled.touch

import android.os.Bundle
import android.view.Gravity
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.google.android.material.button.MaterialButton
import com.google.android.material.slider.Slider
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.input.PadStyle
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.LauncherConfig
import org.asurawrath.recompiled.launcher.LauncherThemes
import org.asurawrath.recompiled.launcher.themeColor
import org.asurawrath.recompiled.storage.AppFolders

/**
 * Controls › Touch controls › Edit layout: the touch controls full screen,
 * as over the game (landscape, the screen padding too). Drag one to move it;
 * its corner handle sizes it and the dot on its ring its touch zone; the
 * sliders set its opacity and where that zone sits (moved off the drawn
 * control). The editor's
 * panel moves by its handle, and goes see-through while a control is dragged
 * under it. Saved to launcher.cfg
 * (touch_layout) when leaving (Done or Back); Reset puts the picked one back
 * (Controls › Touch controls › Reset layout, all of them).
 */
class TouchLayoutActivity : AppCompatActivity() {

    private lateinit var config: LauncherConfig
    private lateinit var controls: TouchControlsView

    override fun onCreate(savedInstanceState: Bundle?) {
        theme.applyStyle(LauncherThemes.saved(this).palette, true)  // the launcher theme's colours
        super.onCreate(savedInstanceState)
        val folders = AppFolders(this)
        config = LauncherConfig.load(folders.config)
        val dp = resources.displayMetrics.density

        WindowCompat.setDecorFitsSystemWindows(window, false)
        WindowInsetsControllerCompat(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }

        val root = FrameLayout(this).apply { setBackgroundColor(0xFF1E1A16.toInt()) }
        // As GameActivity.applyScreenPadding: the controls sit inside the padding.
        val padding = (config.int("screen_padding", 0).coerceIn(0, 64) * dp).toInt()
        root.setPadding(padding, padding, padding, padding)
        controls = TouchControlsView(this, editing = true)
        root.addView(controls, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        // The editor's bar, in the middle (where the default layout has none).
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setBackgroundResource(R.drawable.row_background)
            setPadding((14 * dp).toInt(), (10 * dp).toInt(), (14 * dp).toInt(), (10 * dp).toInt())
            // Its own: a touch on it (beside the handle, between sliders) never
            // reaches the controls under it.
            isClickable = true
            setOnTouchListener { _, _ -> true }
        }
        // Its handle: drag it to move the panel out of the way.
        val handle = HandleView(this).apply {
            contentDescription = getString(R.string.touch_layout_move)
        }
        bar.addView(handle, LinearLayout.LayoutParams((56 * dp).toInt(), (22 * dp).toInt()))
        val picked = TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_Body)
            text = getString(R.string.touch_layout_pick)
            gravity = Gravity.CENTER
        }
        bar.addView(picked)
        // The picked one's size and touch zone (set by dragging its handles).
        fun describe(c: TouchControlsView.Control) = getString(R.string.touch_layout_size, name(c), Math.round(c.scale * 100)) +
            "  ·  " + getString(R.string.touch_layout_size, getString(R.string.touch_zone), c.zone)
        val opacityLabel = TextView(this).apply {
            setTextAppearance(R.style.Text_Paper_Body)
            gravity = Gravity.CENTER
        }
        bar.addView(opacityLabel)
        val opacity = Slider(this).apply {
            valueFrom = TouchControlsView.MIN_OPACITY.toFloat()
            valueTo = 100f
            stepSize = 5f
            value = TouchControlsView.DEFAULT_OPACITY.toFloat()
            isEnabled = false
            labelBehavior = com.google.android.material.slider.LabelFormatter.LABEL_GONE
            addOnChangeListener { _, v, fromUser ->
                if (fromUser) controls.setSelectedOpacity(v.toInt())
                opacityLabel.text = getString(R.string.touch_layout_size, getString(R.string.touch_opacity), v.toInt())
            }
        }
        bar.addView(opacity, LinearLayout.LayoutParams((220 * dp).toInt(), ViewGroup.LayoutParams.WRAP_CONTENT))
        opacityLabel.text = getString(R.string.touch_layout_size, getString(R.string.touch_opacity), opacity.value.toInt())
        // The zone moved off the control: drawn where dropped, pressed there.
        val offsetLabels = Array(2) {
            TextView(this).apply { setTextAppearance(R.style.Text_Paper_Body); gravity = Gravity.CENTER }
        }
        val offsetNames = intArrayOf(R.string.touch_zone_x, R.string.touch_zone_y)
        val offsets = Array(2) { axis ->
            Slider(this).apply {
                valueFrom = -TouchControlsView.MAX_ZONE_OFFSET.toFloat()
                valueTo = TouchControlsView.MAX_ZONE_OFFSET.toFloat()
                stepSize = 5f
                value = 0f
                isEnabled = false
                labelBehavior = com.google.android.material.slider.LabelFormatter.LABEL_GONE
            }
        }
        for (axis in 0..1) {
            offsets[axis].addOnChangeListener { _, v, fromUser ->
                if (fromUser) controls.setSelectedZoneOffset(offsets[0].value.toInt(), offsets[1].value.toInt())
                offsetLabels[axis].text = getString(R.string.touch_layout_size, getString(offsetNames[axis]), v.toInt())
            }
            bar.addView(offsetLabels[axis])
            bar.addView(offsets[axis], LinearLayout.LayoutParams((220 * dp).toInt(), ViewGroup.LayoutParams.WRAP_CONTENT))
            offsetLabels[axis].text = getString(R.string.touch_layout_size, getString(offsetNames[axis]), 0)
        }
        val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        fun button(text: Int, onClick: () -> Unit) = MaterialButton(this, null,
            com.google.android.material.R.attr.materialButtonOutlinedStyle).apply {
            setText(text)
            setOnClickListener { onClick() }
        }
        val reset = button(R.string.touch_layout_reset) { controls.resetSelected() }.apply { isEnabled = false }
        buttons.addView(reset)
        buttons.addView(button(R.string.touch_layout_done) { finish() },
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                marginStart = (8 * dp).toInt()
            })
        bar.addView(buttons)
        root.addView(bar, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.CENTER))
        LauncherArt.applyFonts(bar)

        controls.onResize = { c -> picked.text = describe(c) }
        controls.onSelect = { c ->
            picked.text = describe(c)
            opacity.isEnabled = true
            reset.isEnabled = true
            opacity.value = (c.opacity / 5 * 5).toFloat().coerceIn(opacity.valueFrom, opacity.valueTo)
            opacityLabel.text = getString(R.string.touch_layout_size, getString(R.string.touch_opacity), opacity.value.toInt())
            for ((axis, v) in listOf(c.zoneDx, c.zoneDy).withIndex()) {
                offsets[axis].isEnabled = true
                offsets[axis].value = (v / 5 * 5).toFloat().coerceIn(offsets[axis].valueFrom, offsets[axis].valueTo)
                offsetLabels[axis].text = getString(R.string.touch_layout_size, getString(offsetNames[axis]),
                    offsets[axis].value.toInt())
            }
        }
        // A control dragged under the panel: the panel nearly see-through.
        val barBox = android.graphics.RectF()
        controls.onDrag = { r ->
            barBox.set(bar.x - controls.left, bar.y - controls.top,
                bar.x - controls.left + bar.width, bar.y - controls.top + bar.height)
            bar.alpha = if (r != null && android.graphics.RectF.intersects(r, barBox)) 0.15f else 1f
        }
        // The handle drags the panel (kept on screen).
        var grabX = 0f; var grabY = 0f
        handle.setOnTouchListener { v, e ->
            when (e.actionMasked) {
                android.view.MotionEvent.ACTION_DOWN -> {
                    grabX = e.rawX - bar.translationX
                    grabY = e.rawY - bar.translationY
                    v.isPressed = true
                }
                android.view.MotionEvent.ACTION_MOVE -> {
                    // Its untranslated place (centred): the limits are the root's edges.
                    val baseX = bar.left.toFloat(); val baseY = bar.top.toFloat()
                    bar.translationX = (e.rawX - grabX).coerceIn(-baseX, root.width - bar.width - baseX)
                    bar.translationY = (e.rawY - grabY).coerceIn(-baseY, root.height - bar.height - baseY)
                }
                android.view.MotionEvent.ACTION_UP, android.view.MotionEvent.ACTION_CANCEL -> {
                    v.isPressed = false
                    v.performClick()
                }
            }
            true
        }
        setContentView(root)
        controls.reload(config)
    }

    /** Six grip dots (the panel's handle), brighter while held. */
    private class HandleView(context: android.content.Context) : android.view.View(context) {
        private val dot = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG)
        init { isClickable = true }
        override fun onDraw(canvas: android.graphics.Canvas) {
            val d = resources.displayMetrics.density
            dot.color = if (isPressed) 0xFFE0642E.toInt() else themeColor(context, R.attr.lc_panel_text_dim)
            val r = 2.2f * d; val gap = 7f * d
            val cx = width / 2f; val cy = height / 2f
            for (i in -1..1) for (j in 0..1) {
                canvas.drawCircle(cx + i * gap, cy + (j - 0.5f) * gap, r, dot)
            }
        }
        override fun setPressed(pressed: Boolean) {
            super.setPressed(pressed)
            invalidate()
        }
    }

    private fun name(c: TouchControlsView.Control): String = when (c.id) {
        "ls" -> getString(R.string.touch_left_stick)
        "rs" -> getString(R.string.touch_right_stick)
        "hide" -> getString(R.string.touch_hide)
        "trace" -> getString(R.string.touch_trace)
        else -> {
            // PadState order: a b x y lb rb lt rt back start.
            val i = listOf("a", "b", "x", "y", "lb", "rb", "lt", "rt", "back", "start").indexOf(c.id)
            if (i >= 0) PadStyle.of(config).short(this)[i] else c.id.uppercase()
        }
    }

    override fun onPause() {
        super.onPause()
        // Saved as it is when leaving (Done, Back, another app).
        val layout = controls.layoutText()
        config = LauncherConfig.load(AppFolders(this).config)
        if (layout.isEmpty()) config.remove("touch_layout") else config["touch_layout"] = layout
        // The older one-for-all size and opacity are in each control's now.
        config.remove("touch_size")
        config.remove("touch_opacity")
        config.save()
    }
}
