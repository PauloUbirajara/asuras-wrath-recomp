package org.asurawrath.recompiled.launcher.pages

import android.content.Intent
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.CompoundButton
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.core.content.ContextCompat
import androidx.core.view.isVisible
import com.google.android.material.slider.Slider
import com.google.android.material.textfield.MaterialAutoCompleteTextView
import com.google.android.material.textfield.TextInputLayout
import java.io.File
import kotlin.math.max
import kotlin.math.min
import org.asurawrath.recompiled.R
import org.asurawrath.recompiled.input.PadState
import org.asurawrath.recompiled.input.PadStyle
import org.asurawrath.recompiled.system.GpuDrivers
import org.asurawrath.recompiled.input.ButtonRemap
import org.asurawrath.recompiled.input.ControllerSetup
import org.asurawrath.recompiled.input.PadTestView
import org.asurawrath.recompiled.input.SdlPad
import org.asurawrath.recompiled.touch.TouchControlsView
import org.asurawrath.recompiled.touch.TouchLayoutActivity
import org.asurawrath.recompiled.touch.TouchSkins
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherActivity.Section
import org.asurawrath.recompiled.launcher.LauncherActivity.Page
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.SHOULDER_KEYS
import org.asurawrath.recompiled.launcher.LauncherActivity.Companion.NAV_KEYS
import org.asurawrath.recompiled.launcher.CursorLook
import org.asurawrath.recompiled.launcher.CursorNav
import org.asurawrath.recompiled.launcher.LauncherArt
import org.asurawrath.recompiled.launcher.themeColor

// The launcher's functions for this page, as LauncherActivity extensions;
// the state they use is LauncherActivity's.

// --- Controls --------------------------------------------------------------

/** A dropdown: `choices` (name, what picking it does), `current` shown. */
internal fun LauncherActivity.showDropdown(id: Int, choices: List<Pair<String, () -> Unit>>, current: String) =
    showDropdown(findViewById<MaterialAutoCompleteTextView>(id), choices, current)

@Suppress("UNCHECKED_CAST")
internal fun LauncherActivity.showDropdown(view: MaterialAutoCompleteTextView, choices: List<Pair<String, () -> Unit>>, current: String) {
    // The choices now in its tag (the list is filled again when the names change).
    val before = view.tag as? List<Pair<String, () -> Unit>>
    if (before?.map { it.first } != choices.map { it.first }) {
        view.setDropDownBackgroundDrawable(
            android.graphics.drawable.ColorDrawable(themeColor(this, R.attr.lc_field)),
        )
        view.setAdapter(choiceAdapter(choices.map { it.first }))
        view.setOnItemClickListener { _, _, position, _ ->
            // Not kept focused: a focused field scrolls back into view when
            // its text is set again (any later refresh).
            view.clearFocus()
            if (!binding) (view.tag as? List<Pair<String, () -> Unit>>)?.getOrNull(position)?.second?.invoke()
        }
    }
    view.tag = choices
    dropdowns.add(view)
    if (view.text.toString() != current) view.setText(current, false)
    view.typeface = LauncherArt.regularFont(this)
}

/** A dropdown made here (layout/dropdown_field.xml); its text view is R.id.dropdown_text. */
internal fun LauncherActivity.newDropdown(parent: ViewGroup): View =
    layoutInflater.inflate(R.layout.dropdown_field, parent, false)

/**
 * Menu button and Trace button (as the desktop's): the presets, less the
 * other one's (they'd both happen); one set in the remap shown by name.
 */
internal fun LauncherActivity.showMenuButton() {
    if (!remapReady) return
    val menu = PadState.menuButtons(config)
    val trace = PadState.traceButtons(config)
    fun picked(key: String, mask: Int) {
        if (key == "menu") PadState.setMenuButtons(config, mask) else PadState.setTraceButtons(config, mask)
        config.save()
        remap.show()
        showMenuButton()
    }
    showDropdown(R.id.menu_select,
        PadState.MENU_PRESETS.filter { it == 0 || it != trace }.map { m -> remap.menuLabel(m) to { picked("menu", m) } },
        remap.menuLabel(menu))
    showDropdown(R.id.trace_select,
        PadState.MENU_PRESETS.filter { it == 0 || it != menu }.map { m -> remap.menuLabel(m) to { picked("trace", m) } },
        remap.menuLabel(trace))
}

internal fun LauncherActivity.showBackAndPrompts() {
    val once = getString(R.string.menu_back_once)
    val twice = getString(R.string.menu_back_twice)
    showDropdown(R.id.back_select, listOf(
        once to { config["menu_back"] = "once"; save() },
        twice to { config["menu_back"] = "twice"; save() },
    ), if (config["menu_back"] == "twice") twice else once)
    fun prompts(value: String) {
        config["button_prompts"] = value
        save()
        showButtonNames()
    }
    showDropdown(R.id.prompts_select, listOf(
        "Xbox 360" to { prompts("xbox360") },
        "PlayStation 3" to { prompts("ps3") },
    ), if (config["button_prompts"] == "ps3") "PlayStation 3" else "Xbox 360")
}

internal fun LauncherActivity.closeChooser() {
    chooser?.let { (it.parent as? ViewGroup)?.removeView(it) }
    chooser = null
}

/**
 * [view]'s choices as a list in the launcher's own window, under the
 * field (above it if there is no room): the cursor taps them as any
 * button. A tap outside, or B, closes it.
 */
@Suppress("UNCHECKED_CAST")
internal fun LauncherActivity.showChooser(view: MaterialAutoCompleteTextView) {
    closeChooser()
    // Its adapter's names (every dropdown: showDropdown's, Language, Theme).
    val adapter = view.adapter ?: return
    val choices = (0 until adapter.count).map { adapter.getItem(it).toString() }
    val content = findViewById<FrameLayout>(android.R.id.content)
    val dp = resources.displayMetrics.density
    val list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    for ((i, name) in choices.withIndex()) {
        val item = layoutInflater.inflate(R.layout.dropdown_item, list, false) as TextView
        item.text = name
        item.typeface = LauncherArt.regularFont(this)
        if (name == view.text.toString()) item.setTextColor(ContextCompat.getColor(this, R.color.accent))
        item.setOnClickListener {
            closeChooser()
            // As a pick from its own list: the text, then its listener.
            view.setText(name, false)
            view.onItemClickListener?.onItemClick(null, view, i, i.toLong())
        }
        list.addView(item)
    }
    val scroll = ScrollView(this).apply {
        addView(list)
        background = android.graphics.drawable.GradientDrawable().apply {
            setColor(themeColor(this@showChooser, R.attr.lc_field))
            setStroke((1 * dp).toInt().coerceAtLeast(1), themeColor(this@showChooser, R.attr.lc_panel_text_dim))
        }
        elevation = 8 * dp
    }
    val field = (view.parent?.parent as? View)?.takeIf { it is com.google.android.material.textfield.TextInputLayout } ?: view
    val at = IntArray(2).also { field.getLocationInWindow(it) }
    val base = IntArray(2).also { content.getLocationInWindow(it) }
    val left = at[0] - base[0]
    val top = at[1] - base[1]
    val itemH = (48 * dp).toInt()
    val height = min(choices.size * itemH, (content.height * 0.6f).toInt())
    val below = top + field.height
    val y = if (below + height <= content.height) below else max(0, top - height)
    val shade = FrameLayout(this).apply {
        isClickable = true
        setOnClickListener { closeChooser() }
        addView(scroll, FrameLayout.LayoutParams(max(field.width, (200 * dp).toInt()), height).apply {
            leftMargin = left.coerceIn(0, max(0, content.width - max(field.width, (200 * dp).toInt())))
            topMargin = y
        })
    }
    content.addView(shade, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
    chooser = shade
    nav?.raise()
    // The current choice in view.
    val current = choices.indexOf(view.text.toString())
    if (current > 0) scroll.post { scroll.scrollTo(0, current * itemH - height / 2 + itemH / 2) }
}

/** A dropdown whose list is open: its own window, over the cursor, which can't tap it. */
internal fun LauncherActivity.openDropdown(): MaterialAutoCompleteTextView? =
    dropdowns.firstOrNull { it.isPopupShowing } ?: findOpenDropdown(window.decorView)

/** Any dropdown of the page's (not made by showDropdown: Language, Theme) with its list open. */
internal fun LauncherActivity.findOpenDropdown(v: View): MaterialAutoCompleteTextView? {
    if (v is MaterialAutoCompleteTextView) return v.takeIf { it.isPopupShowing }
    if (v is ViewGroup) for (i in 0 until v.childCount) findOpenDropdown(v.getChildAt(i))?.let { return it }
    return null
}

/**
 * The controller in an open dropdown's list, as focus moves (the
 * cursor hidden): the D-pad and left stick go through its items, A
 * picks one, B closes it. Returns whether the key was its.
 */
internal fun LauncherActivity.padInDropdown(view: MaterialAutoCompleteTextView, event: KeyEvent): Boolean {
    nav?.hide()
    val code = when (event.keyCode) {
        KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN -> event.keyCode
        KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_DPAD_CENTER -> KeyEvent.KEYCODE_DPAD_CENTER
        KeyEvent.KEYCODE_BUTTON_B -> {
            if (event.action == KeyEvent.ACTION_UP) view.dismissDropDown()
            return true
        }
        else -> return KeyEvent.isGamepadButton(event.keyCode) ||
            event.keyCode == KeyEvent.KEYCODE_DPAD_LEFT || event.keyCode == KeyEvent.KEYCODE_DPAD_RIGHT
    }
    // The list's own keys (AutoCompleteTextView passes them to its popup).
    val key = KeyEvent(event.downTime, event.eventTime, event.action, code, event.repeatCount,
        event.metaState, event.deviceId, event.scanCode, event.flags, event.source)
    if (event.action == KeyEvent.ACTION_DOWN) view.onKeyDown(code, key) else view.onKeyUp(code, key)
    return true
}

internal fun LauncherActivity.setUpNav() {
    if (cursorArt == null) cursorArt = CursorLook.gameArt(this)
    val chosen = CursorLook.chosen(config)
    val look = CursorLook.of(chosen, cursorArt)
    val nav = nav?.also { it.setLook(look) } ?: CursorNav(this, CursorLook.speed(config), look).also { nav = it }
    nav.setSpeed(CursorLook.speed(config))
    nav.setSize(CursorLook.size(config))
    val names = listOf(R.string.pad_cursor_game, R.string.pad_cursor_ring, R.string.pad_cursor_arrow).map { getString(it) }
    fun pick(value: String) {
        config["pad_cursor"] = value
        save()
        setUpNav()
    }
    showDropdown(R.id.pad_cursor_select, CursorLook.NAMES.mapIndexed { i, n -> names[i] to { pick(n) } },
        names[CursorLook.NAMES.indexOf(chosen)])
    findViewById<TextView>(R.id.pad_cursor_hint).setText(
        if (chosen == "game" && cursorArt == null) R.string.pad_cursor_hint_no_art else R.string.pad_cursor_hint)
    val speed = findViewById<Slider>(R.id.pad_cursor_speed)
    val speedValue = findViewById<TextView>(R.id.pad_cursor_speed_value)
    speedValue.text = getString(R.string.pad_cursor_speed, CursorLook.speed(config))
    if (speed.tag == null) {
        speed.tag = true
        speed.value = (CursorLook.speed(config) / 5 * 5).toFloat()
        speed.addOnChangeListener { _, value, fromUser ->
            speedValue.text = getString(R.string.pad_cursor_speed, value.toInt())
            if (fromUser) {
                config["pad_cursor_speed"] = value.toInt().toString()
                save()
                this.nav?.setSpeed(value.toInt())
            }
        }
    }
    val size = findViewById<Slider>(R.id.pad_cursor_size)
    val sizeValue = findViewById<TextView>(R.id.pad_cursor_size_value)
    sizeValue.text = getString(R.string.pad_cursor_size, CursorLook.size(config))
    if (size.tag == null) {
        size.tag = true
        size.value = (CursorLook.size(config) / 10 * 10).toFloat()
        size.addOnChangeListener { _, value, fromUser ->
            sizeValue.text = getString(R.string.pad_cursor_size, value.toInt())
            if (fromUser) {
                config["pad_cursor_size"] = value.toInt().toString()
                save()
                this.nav?.setSize(value.toInt())
            }
        }
    }
}

internal fun LauncherActivity.setUpControls() {
    setups = SdlPad.Setups(File(folders.root, "controller_setup_android.txt"))
    pad.setups = setups
    setup = ControllerSetup(this, setups, ControllerSetup.Views(
        findViewById(R.id.setup_pad), findViewById(R.id.setup_start), findViewById(R.id.setup_forget),
        findViewById(R.id.setup_prompt), findViewById(R.id.setup_skip), findViewById(R.id.setup_stop),
        findViewById(R.id.setup_message), findViewById(R.id.setup_rows),
    ), listenOverlay) { pad.reloadSetup() }
    remap = ButtonRemap(this, { config }, pad, findViewById(R.id.remap_prompt), findViewById(R.id.remap_rows),
        listenOverlay) {
        config.save()
        refreshPad()
        remap.show()
        showMenuButton()
    }
    findViewById<Button>(R.id.remap_reset).setOnClickListener { remap.resetAll() }
    // Menu / Trace button presets (PadState.MENU_PRESETS; others from the
    // remap's Menu row), Back, Button prompts: dropdowns (showMenuButton,
    // showBackAndPrompts).
    // Controls › Touch controls › Layout (positions, sizes, opacity).
    findViewById<Button>(R.id.touch_layout_edit).setOnClickListener {
        startActivity(Intent(this, TouchLayoutActivity::class.java))
    }
    findViewById<Button>(R.id.touch_layout_default).setOnClickListener {
        for (key in TouchControlsView.LAYOUT_KEYS) config.remove(key)
        save()
    }
    // Controls › Touch controls › Skin (TouchSkins): a .zip of PNGs.
    findViewById<Button>(R.id.touch_skin_import).setOnClickListener {
        pickTouchSkin.launch(arrayOf("application/zip", "application/x-zip-compressed", "application/octet-stream"))
    }
    findViewById<Button>(R.id.touch_skin_delete).setOnClickListener {
        val skin = TouchSkins.installed(this).firstOrNull { it.id == config["touch_skin"] } ?: return@setOnClickListener
        confirm(R.string.touch_skin_delete_title, getString(R.string.touch_skin_delete_text, skin.name(this)),
            R.string.touch_skin_delete) {
            TouchSkins.delete(skin)
            config.remove("touch_skin")
            save()
        }
    }
    findViewById<PadTestView>(R.id.pad_test).state = pad
    // Controls › Test: the test in its dialog (pad_test_dialog.xml).
    findViewById<Button>(R.id.pad_test_open).setOnClickListener { showPadTest(true) }
    findViewById<Button>(R.id.pad_test_close).setOnClickListener { showPadTest(false) }
    // A tap on the drawing (the cursor's A) gives the controller back to the test.
    findViewById<PadTestView>(R.id.pad_test).setOnClickListener {
        if (padTestShown && !padTestHeld) {
            padTestHeld = true
            nav?.hide()
        }
    }
    showButtonNames()
    findViewById<Slider>(R.id.vibration).addOnChangeListener { _, value, fromUser ->
        showVibration(value.toInt())
        if (fromUser && !binding) {
            config["vibration"] = value.toInt().toString()
            save()
        }
    }
    findViewById<Button>(R.id.vibration_test).setOnClickListener {
        if (!pad.vibrate(config.int("vibration", 100))) toast(getString(R.string.vibration_none))
    }
    for ((id, key) in listOf(R.id.deadzone_left to "deadzone_left", R.id.deadzone_right to "deadzone_right")) {
        findViewById<Slider>(id).addOnChangeListener { _, value, fromUser ->
            showDeadzones()
            if (fromUser && !binding) {
                config[key] = (value.toInt() / 100.0).toString()
                save()
            }
        }
    }
}

/** The buttons' names on the Controller page: Xbox 360 or PlayStation 3 (Button prompts). */
internal fun LauncherActivity.showButtonNames() {
    val style = PadStyle.of(config)
    val short = style.short(this)
    findViewById<PadTestView>(R.id.pad_test).apply {
        labels = short
        this.style = style
        invalidate()
    }
    // Turbo ticks: A B X Y LB RB, PadState's first six.
    turboChips.forEachIndexed { i, (id, _) -> findViewById<CompoundButton>(id).text = short[i] }
    if (remapReady) remap.setStyle(style)
    showMenuButton()
    if (setupReady) setup.setStyle(style)
}

internal fun LauncherActivity.showVibration(value: Int) {
    findViewById<TextView>(R.id.vibration_value).text =
        if (value == 0) getString(R.string.off) else getString(R.string.vibration_value, value)
    findViewById<Button>(R.id.vibration_test).isEnabled = value > 0
}

internal fun LauncherActivity.showDeadzones() {
    val left = findViewById<Slider>(R.id.deadzone_left).value.toInt()
    val right = findViewById<Slider>(R.id.deadzone_right).value.toInt()
    findViewById<TextView>(R.id.deadzone_left_value).text = getString(R.string.percent, left)
    findViewById<TextView>(R.id.deadzone_right_value).text = getString(R.string.percent, right)
    findViewById<PadTestView>(R.id.pad_test).apply {
        deadzoneLeft = left / 100f
        deadzoneRight = right / 100f
        invalidate()
    }
}

internal fun LauncherActivity.refreshPad() {
    val device = pad.device ?: PadState.connectedPad()
    findViewById<TextView>(R.id.pad_name).text =
        device?.let { getString(R.string.pad_connected, it.name) } ?: getString(R.string.pad_none)
    findViewById<PadTestView>(R.id.pad_test).apply {
        map = PadState.map(config)
        invalidate()
    }
    if (section == null && page == Page.CONTROLS) showList()
    if (section == Section.SETUP) setup.refresh()
}

internal fun LauncherActivity.showPadTest(show: Boolean) {
    if (padTestShown == show) return
    padTestShown = show
    padTestHeld = show
    findViewById<View>(R.id.pad_test_dialog).isVisible = show
    if (show) {
        refreshPad()
        findViewById<View>(R.id.pad_test_scroll).scrollTo(0, 0)
        findViewById<View>(R.id.pad_test).requestLayout()  // fits the dialog's height
    }
}

// The dialog itself, whatever the section (it can outlive Test being the one shown).
internal fun LauncherActivity.testing() = padTestShown && padTestHeld

/**
 * A controller moves through the menu as a D-pad would (Android's focus;
 * A presses, B goes back), plus: LB / RB the previous / next page, Start
 * resumes the game. With nothing focused yet (after touching), the first
 * press focuses Resume, or the page's button.
 */
internal fun LauncherActivity.navigateWithPad(event: KeyEvent): Boolean {
    val code = event.keyCode
    if (openDropdown()?.let { padInDropdown(it, event) } == true) return true
    val shoulder = code in SHOULDER_KEYS
    if (!shoulder && code != KeyEvent.KEYCODE_BUTTON_START && code !in NAV_KEYS) return false
    // The D-pad and A: the cursor's (MenuNav.kt).
    if (code in NAV_KEYS) {
        val taken = nav?.onKey(event) == true
        // A dropdown the cursor's tap opened: its list is its own window,
        // which the cursor can't reach; the choices in the launcher's.
        if (taken && event.action == KeyEvent.ACTION_UP &&
            (code == KeyEvent.KEYCODE_BUTTON_A || code == KeyEvent.KEYCODE_DPAD_CENTER)) {
            window.decorView.postDelayed({
                openDropdown()?.let {
                    it.dismissDropDown()
                    showChooser(it)
                }
            }, 80)
        }
        return taken
    }
    if (event.action != KeyEvent.ACTION_DOWN) {
        return shoulder || (code == KeyEvent.KEYCODE_BUTTON_START && inGame)
    }
    if (event.repeatCount > 0) return true
    when (code) {
        KeyEvent.KEYCODE_BUTTON_START -> {
            if (!inGame) return false
            resume()
        }
        // LB / RB / LT / RT: padSteps, from dispatchKeyEvent.
        else -> {}
    }
    return true
}

/**
 * As the desktop's: LB / RB the previous / next section of the page
 * (from its list: the first), stopping at its first and last; LT / RT
 * the previous / next page (as the menu lists them), stopping at the
 * first and last, on its first section. From [pad]'s buttons, newly
 * down: the triggers as keys or as axes (most controllers), after the
 * controller's setup.
 */
internal fun LauncherActivity.padSteps(event: android.view.InputEvent? = null) {
    val now = pad.buttons
    val pressed = if (stepsSeen) now and stepButtons.inv() else 0
    stepButtons = now
    stepsSeen = true
    val steps = pressed and ((1 shl PadState.LB) or (1 shl PadState.RB) or (1 shl PadState.LT) or (1 shl PadState.RT))
    if (steps != 0) logStep(event, steps)
    if (pressed == 0 || openDropdown() != null || chooser != null) return
    fun hit(c: Int) = if (pressed and (1 shl c) != 0) 1 else 0
    val tab = hit(PadState.RB) - hit(PadState.LB)
    val pageStep = hit(PadState.RT) - hit(PadState.LT)
    if (tab != 0) {
        val sections = padSections(page)
        val at = sections.indexOf(section)
        val next = when {
            sections.isEmpty() -> null
            section == null || at < 0 -> sections.first()
            else -> sections[(at + tab).coerceIn(0, sections.size - 1)]
        }
        if (next != null && next != section) showPage(page, next)
    }
    if (pageStep != 0) {
        val pages = Page.entries.filter { findViewById<View>(it.menu).visibility != View.GONE }
        val at = pages.indexOf(page)
        val nextPage = pages.getOrNull((at + pageStep).coerceIn(0, pages.size - 1))
        if (nextPage != null && nextPage != page) showPage(nextPage, padSections(nextPage).firstOrNull())
    }
}

/**
 * Debug: each LB / RB / LT / RT press padSteps takes, with the event and the
 * controller's state, in logs/menu_input.log (the last 200 lines; Report ›
 * Logs › All sends it). For the in-game menu jumping to Controls › Test.
 */
internal fun LauncherActivity.logStep(event: android.view.InputEvent?, steps: Int) {
    try {
        fun names(mask: Int) = PadState.NAMES.indices.filter { mask and (1 shl it) != 0 }.joinToString("+") { PadState.NAMES[it] }
        val d = event?.device
        val what = when (event) {
            is KeyEvent -> "key ${KeyEvent.keyCodeToString(event.keyCode)} ${if (event.action == KeyEvent.ACTION_DOWN) "down" else "up"} scan=${event.scanCode}"
            is android.view.MotionEvent -> "motion " + (d?.motionRanges ?: emptyList()).map { it.axis }.distinct()
                .joinToString(" ") { "%s=%.2f".format(android.view.MotionEvent.axisToString(it).removePrefix("AXIS_"), event.getAxisValue(it)) }
            else -> "no event"
        }
        val line = "%tT %s in %s/%s: %s; held %s lt=%.2f rt=%.2f; \"%s\" %04x:%04x id=%d setup=%s\n".format(
            java.util.Date(), names(steps), if (inGame) "menu" else "launcher", "$page${section?.let { " › $it" } ?: ""}",
            what, names(pad.buttons), pad.lt, pad.rt, d?.name ?: "?", d?.vendorId ?: 0, d?.productId ?: 0, d?.id ?: -1,
            if (d?.let { pad.setups?.fields(it) } != null) "yes" else "no")
        val log = File(logDir(), "menu_input.log")
        logDir().mkdirs()
        val lines = (if (log.isFile) log.readLines().takeLast(199) else emptyList()) + line.trimEnd()
        log.writeText(lines.joinToString("\n", postfix = "\n"))
    } catch (e: Exception) {
        android.util.Log.w("AsurasWrath", "menu_input.log", e)
    }
}

/**
 * The sections L1 / R1 step through: all the page's (Test and Setup
 * too: they take the controller only in the test's dialog and while
 * listening for a control).
 */
internal fun LauncherActivity.padSections(p: Page) = p.sections.filter {
    (it != Section.GPU || GpuDrivers.supported) && it.enabled
}
