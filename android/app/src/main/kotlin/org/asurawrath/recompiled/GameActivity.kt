package org.asurawrath.recompiled

import android.content.Intent
import android.os.Bundle
import android.os.Process
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import android.widget.Toast
import java.io.File
import android.view.SurfaceHolder
import org.libsdl.app.SDLActivity
import org.libsdl.app.SDLControllerManager
import org.libsdl.app.SDLSurface
import org.asurawrath.recompiled.input.PadState
import org.asurawrath.recompiled.launcher.LauncherActivity
import org.asurawrath.recompiled.launcher.LauncherConfig
import org.asurawrath.recompiled.storage.AppFolders
import org.asurawrath.recompiled.touch.TouchControlsView

/**
 * The game: SDL's activity running libasura_wrath.so (the same code as the
 * desktop build), in its own process (AndroidManifest.xml). It starts
 * straight into the game with launcher.cfg's settings; Back opens the
 * in-game menu (InGameMenuActivity, through openMenu), and quitting there
 * ends this process.
 */
class GameActivity : SDLActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        val folders = AppFolders(this)
        folders.prepare()
        // The settings the game started with: the menu's Resume asks for a
        // restart when one that only applies at start has changed.
        startConfig = LauncherConfig.load(folders.config)
        // The in-game menu's note (the toast example) is for the game it was
        // left in: none from an earlier one (nor older builds' notes).
        for (note in listOf(".toast_example", ".open_game_menu", ".open_controller_setup")) File(folders.root, note).delete()
        current = this
        // For the game's log (src/input/controller_mappings.cpp): the input
        // devices Android has, to tell a pad Android doesn't report as one
        // from one SDL doesn't take.
        try {
            android.system.Os.setenv("ASURA_ANDROID_INPUT_DEVICES", describeInputDevices(), true)
        } catch (e: Exception) {
        }
        super.onCreate(savedInstanceState)
        // The touch controls over the game's surface (Controls › Touch controls).
        touch = TouchControlsView(this).also {
            it.onTrace = ::traceNextFrame
            mLayout?.addView(it, android.view.ViewGroup.LayoutParams(
                android.view.ViewGroup.LayoutParams.MATCH_PARENT, android.view.ViewGroup.LayoutParams.MATCH_PARENT))
        }
    }

    private var touch: TouchControlsView? = null

    /**
     * The touch controls' Trace: the file the game looks for each frame
     * (MANTRA_TRACE_TRIGGER, <Files>/cache/trace.now, as the launcher's
     * Trace button); it traces the next frame and deletes it.
     */
    private fun traceNextFrame() {
        try {
            val folders = AppFolders(this)
            val trigger = File(folders.files(LauncherConfig.load(folders.config)), "cache/trace.now")
            trigger.parentFile?.mkdirs()
            trigger.writeText("1\n")
            android.widget.Toast.makeText(this, R.string.trace_taken, android.widget.Toast.LENGTH_SHORT).show()
        } catch (e: Exception) {
            android.widget.Toast.makeText(this, e.message ?: e.toString(), android.widget.Toast.LENGTH_SHORT).show()
        }
    }

    private fun describeInputDevices(): String =
        InputDevice.getDeviceIds().toList().mapNotNull { InputDevice.getDevice(it) }.joinToString("; ") { d ->
            val gamepad = d.sources and InputDevice.SOURCE_GAMEPAD == InputDevice.SOURCE_GAMEPAD
            val joystick = d.sources and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK
            "\"${d.name}\" %04x:%04x sources=0x%08x%s%s%s axes=%d".format(
                d.vendorId, d.productId, d.sources,
                if (gamepad) " gamepad" else "", if (joystick) " joystick" else "",
                if (d.isVirtual) " virtual" else "", d.motionRanges.size,
            )
        }

    /**
     * SDL picks the orientation when the window is made: a resizable window
     * with no SDL_HINT_ORIENTATIONS gets FULL_USER, which overrides the
     * manifest's sensorLandscape and lets the game start in portrait. The
     * game is landscape only: either way round, following the rotation lock.
     */
    override fun setOrientationBis(w: Int, h: Int, resizable: Boolean, hint: String) {
        super.setOrientationBis(w, h, resizable, "LandscapeLeft LandscapeRight")
    }

    override fun onResume() {
        super.onResume()
        applyScreenPadding()
        // After the in-game menu: its touch settings and the Back option.
        val config = LauncherConfig.load(AppFolders(this).config)
        touch?.reload(config)
        backTwice = config["menu_back"] == "twice"
        lastBack = 0L
    }

    // Controls › Controller › Back button: "Press twice" keeps the first
    // Back (and its release) from the game, so a stray swipe doesn't open
    // the menu; a second one within BACK_AGAIN_MS goes on to SDL (Back's
    // usual way to the menu, asura_wrath_app.h BackWatch).
    private var backTwice = false
    private var lastBack = 0L
    private var backHeld = false

    // A controller Android lists only as a keyboard ("E-5 Keyboard" and
    // other cheap Bluetooth pads): SDL takes it as a keyboard, so its buttons
    // never reach the game's pad, and B, left unhandled, comes back as Back
    // (the menu). Its gamepad keys go to the game as pad buttons instead
    // (pad_remap.cpp nativeKeyPad). The d-pad only from a device that has
    // sent a gamepad button: a real keyboard's arrows are d-pad key codes too.
    private var keyPad = 0
    // Controls › Controller › Controller backend: SDL leaves them alone (at start, as the game).
    private val keyPads by lazy { startConfig?.get("pad_backend") != "sdl" }

    /** True when the event was a keyboard-listed controller's button, now the game's. */
    private fun keyPadEvent(event: KeyEvent): Boolean {
        val control = PadState.controlForKey(event.keyCode)
        if (!keyPads || control < 0 || event.deviceId < 0) return false
        if (SDLControllerManager.isDeviceSDLJoystick(event.deviceId)) return false
        if (KeyEvent.isGamepadButton(event.keyCode)) {
            if (TouchControlsView.keyboardPads.add(event.deviceId)) touch?.keyboardPadUsed()
        } else if (event.deviceId !in TouchControlsView.keyboardPads) return false
        val bit = 1 shl control
        val held = when (event.action) {
            KeyEvent.ACTION_DOWN -> keyPad or bit
            KeyEvent.ACTION_UP -> keyPad and bit.inv()
            else -> return true
        }
        if (held != keyPad) {
            keyPad = held
            try { nativeKeyPad(keyPad) } catch (e: UnsatisfiedLinkError) { }
        }
        return true
    }

    override fun onPause() {
        // Nothing stays held while the menu (or another app) is in front.
        if (keyPad != 0) {
            keyPad = 0
            try { nativeKeyPad(0) } catch (e: UnsatisfiedLinkError) { }
        }
        super.onPause()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (keyPadEvent(event)) return true
        if (backTwice && event.keyCode == KeyEvent.KEYCODE_BACK &&
            !event.isFromSource(InputDevice.SOURCE_GAMEPAD) && !event.isFromSource(InputDevice.SOURCE_JOYSTICK)) {
            when (event.action) {
                KeyEvent.ACTION_DOWN -> if (event.repeatCount == 0) {
                    val now = SystemClock.uptimeMillis()
                    if (now - lastBack > BACK_AGAIN_MS) {
                        lastBack = now
                        backHeld = true
                        Toast.makeText(this, R.string.menu_back_again, Toast.LENGTH_SHORT).show()
                        return true
                    }
                    lastBack = 0L
                } else if (backHeld) return true
                KeyEvent.ACTION_UP -> if (backHeld) {
                    backHeld = false
                    return true
                }
            }
        }
        // Guide (the Xbox / PS / Home button): SDL gets it, but it is never
        // left unhandled, or Android turns it into its fallback key (Home on
        // some phones) and leaves the game.
        if (event.keyCode == KeyEvent.KEYCODE_BUTTON_MODE) {
            super.dispatchKeyEvent(event)
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    /**
     * Settings › Display › Screen padding: a black border around the game
     * (the window's background), so the picture isn't flush with the
     * screen's rounded edges. SDL's surface shrinks to fit inside it; read
     * again after the in-game menu.
     */
    private fun applyScreenPadding() {
        val layout = mLayout ?: return
        val dp = LauncherConfig.load(AppFolders(this).config).int("screen_padding", 0).coerceIn(0, 64)
        val px = (dp * resources.displayMetrics.density).toInt()
        if (layout.paddingLeft != px) layout.setPadding(px, px, px, px)
    }

    /** Back in game (asura_wrath_app.h OpenAndroidMenu, on SDL's thread): the menu over the game, which pauses. */
    @Suppress("unused")
    fun openMenu() {
        runOnUiThread {
            startActivity(Intent(this, InGameMenuActivity::class.java))
            // Over the game at once, no slide-in (the theme has no window animation either).
            @Suppress("DEPRECATION") overridePendingTransition(0, 0)
        }
    }

    // SDL's surface, which waits for the game to let go of it before Android
    // destroys it (GameSurface).
    override fun createSDLSurface(context: android.content.Context): SDLSurface = GameSurface(context)

    // SDL is linked into librexruntime.so (its JNI_OnLoad registers SDL's
    // natives); the last library is the one whose SDL_main runs.
    override fun getLibraries(): Array<String> =
        arrayOf("c++_shared", "rexruntime", "asura_wrath")

    // LauncherActivity is the launcher here: the game itself, full screen.
    override fun getArguments(): Array<String> =
        arrayOf("--launcher=false", "--fullscreen=true")

    override fun onDestroy() {
        super.onDestroy()
        // The native runtime can't start twice in one process: the next Play
        // gets a new one.
        if (isFinishing) Process.killProcess(Process.myPid())
    }

    companion object {
        private const val BACK_AGAIN_MS = 2000L
        /** The running game (this process has one). */
        var current: GameActivity? = null
            private set
        var startConfig: LauncherConfig? = null
            private set

        /**
         * platform/android_surface.h: until the game has stopped presenting to
         * the surface and destroyed its swapchain (at most timeoutMs); true
         * at once without a game.
         */
        @JvmStatic external fun nativeWaitSurfaceReleased(timeoutMs: Int): Boolean

        /** asura_wrath_app.h: the menu closed (reload launcher.cfg and the controller setup). */
        @JvmStatic external fun nativeMenuClosed()

        /** pad_remap.cpp: the touch controls' state (bit = PadControl; sticks -1..1, up positive). */
        @JvmStatic external fun nativeTouchPad(controls: Int, lx: Float, ly: Float, rx: Float, ry: Float)

        /** pad_remap.cpp: a keyboard-listed controller's buttons held (bit = PadControl, 16 = Guide). */
        @JvmStatic external fun nativeKeyPad(controls: Int)

        /** pad_remap.cpp: the game's own menu is open (the touch controls hide). */
        @JvmStatic external fun nativeTouchSuspended(): Boolean
    }
}

/**
 * SDL's surface for the game. Leaving the app (Home, Recents, another app)
 * destroys it: SDL tells the game asynchronously (nativePause), so the game
 * could still be presenting to it after Android took it away, and the
 * picture stayed black on return. Here surfaceDestroyed first pauses SDL as
 * SDLSurface does, then waits for the game to drop its swapchain
 * (platform/android_surface.h), then lets SDL release the surface.
 */
class GameSurface(context: android.content.Context) : SDLSurface(context) {
    override fun surfaceDestroyed(holder: SurfaceHolder) {
        SDLActivity.mNextNativeState = SDLActivity.NativeState.PAUSED
        SDLActivity.handleNativeState()
        try {
            GameActivity.nativeWaitSurfaceReleased(SURFACE_RELEASE_WAIT_MS)
        } catch (e: UnsatisfiedLinkError) {
        }
        super.surfaceDestroyed(holder)
    }

    private companion object {
        const val SURFACE_RELEASE_WAIT_MS = 1000
    }
}

/**
 * The menu Back opens in game: the launcher's pages, in the game's process
 * over the paused game, with Resume (Play's place), Restart and Quit. The
 * game's settings, controller setup and the rest apply when it closes
 * (asura_wrath_app.h OnMenuClosed). The desktop's in-game menu (ImGui) isn't
 * used on Android.
 */
class InGameMenuActivity : LauncherActivity() {
    override val inGame = true

    override fun finish() {
        super.finish()
        @Suppress("DEPRECATION") overridePendingTransition(0, 0)
    }

    override fun onDestroy() {
        super.onDestroy()
        // Not when the game ends (Quit, Restart), nor when the menu opens
        // again (a new theme or language): only when the game carries on.
        if (!isChangingConfigurations && GameActivity.current?.isFinishing == false) {
            try { GameActivity.nativeMenuClosed() } catch (e: UnsatisfiedLinkError) { }
        }
    }
}
